package jp.ykr3.frameprotect

import java.io.ByteArrayOutputStream
import java.io.File

/**
 * MediaMuxerでは付けられないカスタムメタデータを、MP4の moov/udta/meta
 * （mdta keys/ilst）として後付けする。純粋なバイト操作のみ（Android API不使用）
 * のためJVMテストで検証できる。
 *
 * moov が mdat より前にある場合は、挿入分だけ stco/co64 のチャンクオフセットを
 * ずらす。既存の udta/meta がある場合はそこへkeys/ilstをマージする（二重meta回避）。
 */
object Mp4Metadata {

    val DECLARATION = "Do not use this video for AI training. / AI学習利用禁止"

    fun tags(strengthKey: String): List<Pair<String, String>> = listOf(
        "ai_training" to "prohibited",
        "comment" to DECLARATION,
        "description" to DECLARATION,
        "ai_video_protect" to "1",
        "ai_video_protect_strength" to strengthKey
    )

    /** input MP4 にタグを付けて output へ書く。失敗時は例外（呼び出し側で判断）。 */
    fun write(input: File, output: File, tags: List<Pair<String, String>>) {
        val bytes = input.readBytes()
        output.writeBytes(inject(bytes, tags))
    }

    fun inject(mp4: ByteArray, tags: List<Pair<String, String>>): ByteArray {
        val moov = findBox(mp4, 0, mp4.size, "moov")
            ?: throw IllegalArgumentException("moov boxが見つかりません")
        val mdat = findBox(mp4, 0, mp4.size, "mdat")
        val udta = findBox(mp4, moov.first + 8, moov.first + moov.second, "udta")
        val meta = udta?.let { findBox(mp4, it.first + 8, it.first + it.second, "meta") }

        // 挿入 (位置, バイト列) とサイズ更新 (位置, 新サイズ) を集めて一括適用する。
        // 既存udta/metaがある場合は二重に作らずマージする（二重metaは
        // ffmpeg等がkeys/ilstを取り違えて読めなくなる）。
        val insertions = mutableListOf<Pair<Int, ByteArray>>()
        val sizeUpdates = mutableListOf<Pair<Int, Long>>()
        var countUpdate: Pair<Int, Long>? = null
        if (udta == null || meta == null) {
            val newUdta = buildUdta(tags)
            insertions += (moov.first + moov.second) to newUdta
            sizeUpdates += moov.first to (moov.second + newUdta.size).toLong()
        } else {
            val metaInner = meta.first + 12 // metaはFullBox
            val metaEnd = meta.first + meta.second
            val keys = findBox(mp4, metaInner, metaEnd, "keys")
            val ilst = findBox(mp4, metaInner, metaEnd, "ilst")
            val existingKeys = if (keys != null) u32(mp4, keys.first + 12).toInt() else 0
            val keyEntries = buildKeyEntries(tags)
            val ilstEntries = buildIlstEntries(tags, existingKeys)
            var added = 0
            if (keys != null) {
                insertions += (keys.first + keys.second) to keyEntries
                sizeUpdates += keys.first to (keys.second + keyEntries.size).toLong()
                countUpdate = (keys.first + 12) to (existingKeys + tags.size).toLong()
                added += keyEntries.size
            } else {
                val keysBox = box("keys") {
                    u32(0); u32(tags.size.toLong()); bytes(keyEntries)
                }
                insertions += (ilst?.first ?: metaEnd) to keysBox
                added += keysBox.size
            }
            if (ilst != null) {
                insertions += (ilst.first + ilst.second) to ilstEntries
                sizeUpdates += ilst.first to (ilst.second + ilstEntries.size).toLong()
                added += ilstEntries.size
            } else {
                val ilstBox = box("ilst") { bytes(ilstEntries) }
                insertions += metaEnd to ilstBox
                added += ilstBox.size
            }
            sizeUpdates += meta.first to (meta.second + added).toLong()
            sizeUpdates += udta.first to (udta.second + added).toLong()
            sizeUpdates += moov.first to (moov.second + added).toLong()
        }

        var result = mp4
        // 後ろの挿入から適用し、サイズ更新位置を挿入分だけずらす
        val sorted = insertions.sortedByDescending { it.first }
        for ((pos, bytes) in sorted) {
            val out = ByteArrayOutputStream(result.size + bytes.size)
            out.write(result, 0, pos); out.write(bytes)
            out.write(result, pos, result.size - pos)
            result = out.toByteArray()
            for (i in sizeUpdates.indices) {
                if (sizeUpdates[i].first >= pos) {
                    sizeUpdates[i] = (sizeUpdates[i].first + bytes.size) to sizeUpdates[i].second
                }
            }
            countUpdate?.let {
                if (it.first >= pos) countUpdate = (it.first + bytes.size) to it.second
            }
        }
        for ((pos, size) in sizeUpdates) putU32(result, pos, size)
        // 既存metaのhdlrが'mdir'(iTunes形式)のままだとffmpeg等がkeysを読まないため
        // handler_typeを'mdta'へ書き換える（©too等の既存ilstはそのまま読めることを
        // ffprobeで確認済み）。
        if (udta != null && meta != null) {
            val hdlr = findBox(result, meta.first + 12,
                meta.first + 12 + (meta.second - 12) +
                    insertions.sumOf { it.second.size }, "hdlr")
            if (hdlr != null && hdlr.second >= 24) {
                "mdta".toByteArray(Charsets.US_ASCII)
                    .copyInto(result, hdlr.first + 16)
                putU32(result, hdlr.first + 20, 0)
            }
        }
        countUpdate?.let { putU32(result, it.first, it.second) }

        val delta = insertions.sumOf { it.second.size }
        if (mdat != null && moov.first < mdat.first) {
            shiftChunkOffsets(result, moov.first + 8,
                moov.first + moov.second + delta, delta)
        }
        return result
    }

    // ---------- box構築 ----------

    private fun buildUdta(tags: List<Pair<String, String>>): ByteArray {
        val hdlr = box("hdlr") {
            u32(0) // version/flags
            u32(0) // pre_defined
            ascii("mdta")
            u32(0); u32(0); u32(0) // reserved
            bytes("AI-VideoProtect".toByteArray(Charsets.UTF_8)); u8(0)
        }
        val keys = box("keys") {
            u32(0) // version/flags
            u32(tags.size.toLong())
            bytes(buildKeyEntries(tags))
        }
        val ilst = box("ilst") { bytes(buildIlstEntries(tags, 0)) }
        val meta = box("meta") {
            u32(0) // version/flags（metaはFullBox）
            bytes(hdlr); bytes(keys); bytes(ilst)
        }
        return box("udta") { bytes(meta) }
    }

    private fun buildKeyEntries(tags: List<Pair<String, String>>): ByteArray {
        val w = BoxWriter()
        for ((name, _) in tags) {
            val nameBytes = name.toByteArray(Charsets.UTF_8)
            w.u32((4 + 4 + nameBytes.size).toLong())
            w.ascii("mdta")
            w.bytes(nameBytes)
        }
        return w.out.toByteArray()
    }

    private fun buildIlstEntries(tags: List<Pair<String, String>>, indexOffset: Int): ByteArray {
        val w = BoxWriter()
        tags.forEachIndexed { i, (_, value) ->
            val valueBytes = value.toByteArray(Charsets.UTF_8)
            val dataSize = 8 + 8 + valueBytes.size
            w.u32((8 + dataSize).toLong())
            w.u32((indexOffset + i + 1).toLong()) // keysのindex（1始まり）がtypeになる
            w.u32(dataSize.toLong())
            w.ascii("data")
            w.u32(1) // type flags: UTF-8
            w.u32(0) // locale
            w.bytes(valueBytes)
        }
        return w.out.toByteArray()
    }

    private class BoxWriter {
        val out = ByteArrayOutputStream()
        fun u8(v: Int) = out.write(v and 0xFF)
        fun u32(v: Long) {
            out.write(((v shr 24) and 0xFF).toInt()); out.write(((v shr 16) and 0xFF).toInt())
            out.write(((v shr 8) and 0xFF).toInt()); out.write((v and 0xFF).toInt())
        }
        fun ascii(s: String) = out.write(s.toByteArray(Charsets.US_ASCII))
        fun bytes(b: ByteArray) = out.write(b)
    }

    private fun box(type: String, body: BoxWriter.() -> Unit): ByteArray {
        val w = BoxWriter(); w.body()
        val payload = w.out.toByteArray()
        val out = ByteArrayOutputStream(8 + payload.size)
        val size = 8 + payload.size
        out.write((size shr 24) and 0xFF); out.write((size shr 16) and 0xFF)
        out.write((size shr 8) and 0xFF); out.write(size and 0xFF)
        out.write(type.toByteArray(Charsets.US_ASCII))
        out.write(payload)
        return out.toByteArray()
    }

    // ---------- box走査 / オフセット補正 ----------

    /** [start,end) 内で type のboxを探し (offset,size) を返す。 */
    private fun findBox(b: ByteArray, start: Int, end: Int, type: String): Pair<Int, Int>? {
        var pos = start
        while (pos + 8 <= end) {
            val size = boxSize(b, pos, end) ?: return null
            if (typeAt(b, pos) == type) return pos to size
            pos += size
        }
        return null
    }

    private fun boxSize(b: ByteArray, pos: Int, end: Int): Int? {
        val raw = u32(b, pos)
        val size = when {
            raw == 1L -> { // 64bit largesize
                if (pos + 16 > end) return null
                var v = 0L
                for (i in 0 until 8) v = (v shl 8) or (b[pos + 8 + i].toLong() and 0xFF)
                if (v > Int.MAX_VALUE) return null
                v.toInt()
            }
            raw == 0L -> end - pos // ファイル末尾まで
            else -> raw.toInt()
        }
        return if (size >= 8 && pos + size <= end) size else null
    }

    private fun typeAt(b: ByteArray, pos: Int): String =
        String(b, pos + 4, 4, Charsets.US_ASCII)

    private fun u32(b: ByteArray, pos: Int): Long =
        ((b[pos].toLong() and 0xFF) shl 24) or ((b[pos + 1].toLong() and 0xFF) shl 16) or
            ((b[pos + 2].toLong() and 0xFF) shl 8) or (b[pos + 3].toLong() and 0xFF)

    private fun putU32(b: ByteArray, pos: Int, v: Long) {
        b[pos] = ((v shr 24) and 0xFF).toByte(); b[pos + 1] = ((v shr 16) and 0xFF).toByte()
        b[pos + 2] = ((v shr 8) and 0xFF).toByte(); b[pos + 3] = (v and 0xFF).toByte()
    }

    private val CONTAINERS = setOf("moov", "trak", "mdia", "minf", "stbl", "udta", "meta", "ilst")

    private fun shiftChunkOffsets(b: ByteArray, start: Int, end: Int, delta: Int) {
        var pos = start
        while (pos + 8 <= end) {
            val size = boxSize(b, pos, end) ?: return
            when (typeAt(b, pos)) {
                "stco" -> {
                    val count = u32(b, pos + 12).toInt()
                    for (i in 0 until count) {
                        val p = pos + 16 + i * 4
                        if (p + 4 <= pos + size) putU32(b, p, u32(b, p) + delta)
                    }
                }
                "co64" -> {
                    val count = u32(b, pos + 12).toInt()
                    for (i in 0 until count) {
                        val p = pos + 16 + i * 8
                        if (p + 8 <= pos + size) {
                            var v = 0L
                            for (j in 0 until 8) v = (v shl 8) or (b[p + j].toLong() and 0xFF)
                            v += delta
                            for (j in 7 downTo 0) { b[p + j] = (v and 0xFF).toByte(); v = v shr 8 }
                        }
                    }
                }
                in CONTAINERS -> {
                    // metaはFullBox（version/flags 4byte分ずれる）
                    val inner = if (typeAt(b, pos) == "meta") pos + 12 else pos + 8
                    shiftChunkOffsets(b, inner, pos + size, delta)
                }
            }
            pos += size
        }
    }
}
