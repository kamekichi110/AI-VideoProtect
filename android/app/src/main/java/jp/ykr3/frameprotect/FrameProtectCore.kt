package jp.ykr3.frameprotect

import java.security.MessageDigest
import kotlin.math.roundToInt
import kotlin.math.min

/**
 * FrameProtect 中核ロジックのKotlin移植（Python版 frameprotect_core.py / Web版 frameprotect.js と互換）。
 *
 * - ID: sha256("creator|platform") の先頭32bit（カナリアID）
 * - 埋め込み: 20pxブロック(短辺360px未満は10px)の隣接ペア(横・縦)の平均輝度差を
 *   目標値 ±D に寄せる。適応強度(平坦部は弱く)。輝度はRGB平均（Python版と同じ）。
 * - ビット割当: numpy default_rng(7).permutation(N)%32 の事前計算テーブル
 *   （assets/perm-tables.txt、Web版 perm-tables.js と同一データ）。
 *   テーブルにないスロット数では決定的シャッフルにフォールバックし、
 *   その場合は Python版復号と互換にならない（compat=false を返す）。
 *   なお出力は720p固定のため、通常解像度（720x1280等）はテーブル内にある。
 */
object FrameProtectCore {
    const val NBITS = 32
    // 妨害パターンは固定シード（作成者/投稿先UIは持たない）。Web版と同一。
    const val PATTERN_SEED_CREATOR = "ai-videoprotect"
    const val PATTERN_SEED_PLATFORM = "default"
    fun fixedBits(): IntArray = bitsOf(PATTERN_SEED_CREATOR, PATTERN_SEED_PLATFORM)

    // Python版 STRENGTHS と同一: (目標輝度差D, 最大シフト)
    enum class Strength(val key: String, val targetDiff: Double, val maxShift: Double) {
        WEAK("weak", 6.0, 4.5), NORMAL("normal", 8.0, 5.5), STRONG("strong", 10.0, 7.0);
        companion object {
            fun fromKey(key: String): Strength =
                values().firstOrNull { it.key == key.lowercase() }
                    ?: throw IllegalArgumentException("強度は weak/normal/strong のいずれかです: $key")
        }
    }

    fun bitsOf(creator: String, platform: String): IntArray {
        val h = MessageDigest.getInstance("SHA-256")
            .digest("$creator|$platform".toByteArray(Charsets.UTF_8))
        return IntArray(NBITS) { i -> (h[i / 8].toInt() shr (7 - i % 8)) and 1 }
    }

    fun blockSize(w: Int, h: Int): Int = if (min(w, h) >= 360) 20 else 10

    /** スロット数 -> ビット割当（base32文字列）。assets から読み込んで渡す。 */
    class PermTables(private val map: Map<Int, String>) {
        fun assign(nPairs: Int): Pair<IntArray, Boolean> {
            val t = map[nPairs]
            if (t != null && t.length == nPairs) {
                return IntArray(nPairs) { Character.digit(t[it], 32) } to true
            }
            // フォールバック: mulberry32(seed=7) シャッフル（Web版と同一、Python版とは非互換）
            var s = 7L
            fun rnd(): Double {
                s = (s + 0x6D2B79F5L) and 0xFFFFFFFFL
                var z = s
                z = ((z xor (z shr 15)) * (z or 1L)) and 0xFFFFFFFFL
                z = z xor ((z + (((z xor (z shr 7)) * (z or 61L)) and 0xFFFFFFFFL)) and 0xFFFFFFFFL)
                return ((z xor (z shr 14)) and 0xFFFFFFFFL).toDouble() / 4294967296.0
            }
            val idx = IntArray(nPairs) { it }
            for (i in nPairs - 1 downTo 1) {
                val j = (rnd() * (i + 1)).toInt()
                val tmp = idx[i]; idx[i] = idx[j]; idx[j] = tmp
            }
            return IntArray(nPairs) { idx[it] % NBITS } to false
        }

        companion object {
            fun parse(text: String): PermTables {
                val m = HashMap<Int, String>()
                for (line in text.lineSequence()) {
                    val eq = line.indexOf('=')
                    if (eq > 0) line.substring(0, eq).toIntOrNull()
                        ?.let { m[it] = line.substring(eq + 1).trim() }
                }
                return PermTables(m)
            }
        }
    }

    private class Grid(val mean: DoubleArray, val std: DoubleArray, val rows: Int, val cols: Int)

    private fun grid(pixels: IntArray, w: Int, h: Int, s: Int): Grid {
        val rows = h / s; val cols = w / s
        val sum = DoubleArray(rows * cols); val sum2 = DoubleArray(rows * cols)
        for (y in 0 until rows * s) {
            val r = y / s; var idx = y * w
            for (x in 0 until cols * s) {
                val p = pixels[idx++]
                val lum = (((p shr 16) and 0xFF) + ((p shr 8) and 0xFF) + (p and 0xFF)) / 3.0
                val k = r * cols + x / s
                sum[k] += lum; sum2[k] += lum * lum
            }
        }
        val n = (s * s).toDouble()
        val mean = DoubleArray(rows * cols) { sum[it] / n }
        val std = DoubleArray(rows * cols) {
            val v = sum2[it] / n - mean[it] * mean[it]
            if (v > 0) kotlin.math.sqrt(v) else 0.0
        }
        return Grid(mean, std, rows, cols)
    }

    /** ペア一覧（ブロックindexの組）。横ペア→縦ペアの順（Python版と同一）。 */
    private fun pairs(rows: Int, cols: Int): IntArray {
        val list = ArrayList<Int>()
        for (r in 0 until rows) for (c in 0 until cols - 1 step 2) {
            list.add(r * cols + c); list.add(r * cols + c + 1)
        }
        for (r in 0 until rows - 1 step 2) for (c in 0 until cols) {
            list.add(r * cols + c); list.add((r + 1) * cols + c)
        }
        return list.toIntArray()
    }

    /**
     * ARGBピクセル配列に in-place で埋め込む。戻り値は互換テーブルを使えたか。
     * pixels は w*h 個、alpha は保持する。
     */
    fun embedFrame(
        pixels: IntArray, w: Int, h: Int, bits: IntArray,
        strength: Strength, tables: PermTables
    ): Boolean {
        val s = blockSize(w, h)
        val g = grid(pixels, w, h, s)
        val pairs = pairs(g.rows, g.cols)
        val nPairs = pairs.size / 2
        val (assign, compat) = tables.assign(nPairs)
        val delta = DoubleArray(g.rows * g.cols)
        repeat(2) { // 横・縦ペアの干渉を2周で均す
            val step = DoubleArray(g.rows * g.cols)
            for (k in 0 until nPairs) {
                val a = pairs[k * 2]; val b = pairs[k * 2 + 1]
                val target = if (bits[assign[k]] == 1) strength.targetDiff else -strength.targetDiff
                val lim = strength.maxShift *
                    (0.35 + 0.65 * min(1.0, (g.std[a] + g.std[b]) / 50.0))
                val cur = (g.mean[a] + delta[a]) - (g.mean[b] + delta[b])
                val adj = ((target - cur) / 2).coerceIn(-lim, lim)
                step[a] += adj; step[b] -= adj
            }
            for (i in delta.indices) delta[i] += step[i] / 2.0
        }
        for (y in 0 until g.rows * s) {
            val r = y / s; var idx = y * w
            for (x in 0 until g.cols * s) {
                val d = delta[r * g.cols + x / s]
                if (d != 0.0) {
                    // 小さいdeltaも捨てず四捨五入する（弱い強度・平坦部で効く。
                    // 旧実装は|d|<0.5を捨て切り捨てていたため他版より弱かった）
                    val p = pixels[idx]
                    val nr = (((p shr 16) and 0xFF) + d).roundToInt().coerceIn(0, 255)
                    val ng = (((p shr 8) and 0xFF) + d).roundToInt().coerceIn(0, 255)
                    val nb = ((p and 0xFF) + d).roundToInt().coerceIn(0, 255)
                    pixels[idx] = (p and 0xFF000000.toInt()) or (nr shl 16) or (ng shl 8) or nb
                }
                idx++
            }
        }
        return compat
    }

    /** 復号（検証用）。ビット配列とスコアを返す。 */
    fun decodeFrame(pixels: IntArray, w: Int, h: Int, tables: PermTables): Pair<IntArray, DoubleArray> {
        val s = blockSize(w, h)
        val g = grid(pixels, w, h, s)
        val pairs = pairs(g.rows, g.cols)
        val (assign, _) = tables.assign(pairs.size / 2)
        val score = DoubleArray(NBITS)
        for (k in 0 until pairs.size / 2) {
            score[assign[k]] += g.mean[pairs[k * 2]] - g.mean[pairs[k * 2 + 1]]
        }
        return IntArray(NBITS) { if (score[it] > 0) 1 else 0 } to score
    }
}
