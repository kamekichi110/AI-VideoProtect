package jp.ykr3.frameprotect

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File

class CoreTest {
    private fun tables(): FrameProtectCore.PermTables {
        val f = File("src/main/assets/perm-tables.txt")
        return FrameProtectCore.PermTables.parse(
            if (f.exists()) f.readText()
            else File("app/src/main/assets/perm-tables.txt").readText())
    }

    private fun gradient(w: Int, h: Int): IntArray = IntArray(w * h) { i ->
        val x = i % w; val y = i / w
        val v = 90 + (x * 60 / w) + (y * 40 / h)
        (0xFF shl 24) or (v shl 16) or (v shl 8) or v
    }

    @Test
    fun strengthParamsMatchPython() {
        // Python版 STRENGTHS weak=(6,4.5) normal=(8,5.5) strong=(10,7)
        assertEquals(6.0, FrameProtectCore.Strength.WEAK.targetDiff, 0.0)
        assertEquals(4.5, FrameProtectCore.Strength.WEAK.maxShift, 0.0)
        assertEquals(8.0, FrameProtectCore.Strength.NORMAL.targetDiff, 0.0)
        assertEquals(5.5, FrameProtectCore.Strength.NORMAL.maxShift, 0.0)
        assertEquals(10.0, FrameProtectCore.Strength.STRONG.targetDiff, 0.0)
        assertEquals(7.0, FrameProtectCore.Strength.STRONG.maxShift, 0.0)
        assertEquals(FrameProtectCore.Strength.STRONG,
            FrameProtectCore.Strength.fromKey("STRONG"))
        try {
            FrameProtectCore.Strength.fromKey("extreme"); fail("例外のはず")
        } catch (e: IllegalArgumentException) { /* ok */ }
    }

    @Test
    fun embedDecodeAllStrengths720x1280() {
        val tables = tables()
        val w = 720; val h = 1280
        val bits = FrameProtectCore.fixedBits()
        var prevMeanAbs = -1.0
        for (strength in FrameProtectCore.Strength.values()) {
            val orig = gradient(w, h)
            val pixels = orig.copyOf()
            val compat = FrameProtectCore.embedFrame(pixels, w, h, bits, strength, tables)
            assertTrue("720x1280は互換テーブル内のはず", compat)
            val (decoded, _) = FrameProtectCore.decodeFrame(pixels, w, h, tables)
            assertArrayEquals("強度${strength.key}で復号一致", bits, decoded)
            var sum = 0.0
            for (i in pixels.indices) {
                sum += kotlin.math.abs(((pixels[i] shr 16) and 0xFF) - ((orig[i] shr 16) and 0xFF))
            }
            val meanAbs = sum / pixels.size
            assertTrue("摂動量は強度で単調増加: $meanAbs > $prevMeanAbs", meanAbs > prevMeanAbs)
            prevMeanAbs = meanAbs
        }
    }

    @Test
    fun outputSize() {
        assertEquals(720 to 1280, Transcoder.outputSize(1080, 1920))
        assertEquals(1280 to 720, Transcoder.outputSize(1920, 1080))
        assertEquals(480 to 854, Transcoder.outputSize(480, 854)) // 拡大しない
        assertEquals(720 to 720, Transcoder.outputSize(1080, 1080))
        assertEquals(718 to 1278, Transcoder.outputSize(719, 1279)) // 偶数へ切り捨て
    }

    @Test
    fun metadataTags() {
        val tags = Mp4Metadata.tags("strong").toMap()
        assertEquals("prohibited", tags["ai_training"])
        assertEquals(Mp4Metadata.DECLARATION, tags["comment"])
        assertEquals(Mp4Metadata.DECLARATION, tags["description"])
        assertEquals("1", tags["ai_video_protect"])
        assertEquals("strong", tags["ai_video_protect_strength"])
    }

    @Test
    fun metadataInjectShiftsStco() {
        // 最小MP4: ftyp + moov(trak/mdia/minf/stbl/stco) + mdat
        fun box(type: String, payload: ByteArray): ByteArray {
            val size = 8 + payload.size
            return byteArrayOf(
                (size shr 24).toByte(), (size shr 16).toByte(),
                (size shr 8).toByte(), size.toByte()) +
                type.toByteArray(Charsets.US_ASCII) + payload
        }
        fun u32(v: Long) = byteArrayOf(
            (v shr 24).toByte(), (v shr 16).toByte(), (v shr 8).toByte(), v.toByte())
        val stcoPayload = u32(0) + u32(1) + u32(1000) // version/flags, count, offset
        val moov = box("moov", box("trak", box("mdia", box("minf",
            box("stbl", box("stco", stcoPayload))))))
        val mp4 = box("ftyp", "isom".toByteArray()) + moov + box("mdat", ByteArray(16))
        val out = Mp4Metadata.inject(mp4, Mp4Metadata.tags("weak"))
        val text = String(out, Charsets.UTF_8)
        assertTrue(text.contains("ai_training"))
        assertTrue(text.contains("ai_video_protect_strength"))
        assertTrue(text.contains("weak"))
        // stcoオフセットが挿入分だけずれている
        val delta = out.size - mp4.size
        assertTrue(delta > 0)
        val stcoAt = text.indexOf("stco")
        val offAt = stcoAt + 4 + 8
        val offset = ((out[offAt].toLong() and 0xFF) shl 24) or
            ((out[offAt + 1].toLong() and 0xFF) shl 16) or
            ((out[offAt + 2].toLong() and 0xFF) shl 8) or (out[offAt + 3].toLong() and 0xFF)
        assertEquals(1000L + delta, offset)
    }
}
