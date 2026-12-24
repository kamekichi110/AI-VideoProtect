package jp.ykr3.frameprotect

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Matrix
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaExtractor
import android.media.MediaFormat
import android.media.MediaMuxer
import android.net.Uri
import java.io.File
import java.nio.ByteBuffer
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

/**
 * MediaExtractor / MediaCodec / MediaMuxer のみで構成するトランスコーダ。
 *
 * 全プラットフォーム共通仕様:
 *  - 解像度: 短辺720（720p）。入力の短辺が720未満なら拡大せず元の解像度のまま。
 *    1080p等は短辺720へ縮小（アスペクト維持、偶数寸法）。
 *  - fps: 30 / 60 のみ（入力fps>30なら60、それ以外30）。フレーム複製/間引きで変換。
 *  - 映像: H.264 (AVC)。音声: AAC-LC 128kbps固定（音声なし入力でも無音AACを付ける）。
 *  - 強度別の不可視AI学習妨害のみ（カード・QR・可視テキストなし）。
 *    尺・音声タイミングは入力どおり。メタデータは Mp4Metadata で後付けする。
 *
 * 映像・音声を一時ファイルへ別々にエンコードし、最後にPTS順でmuxし直す
 * （MediaMuxerのトラック開始タイミング問題を避けるため）。
 */
class Transcoder(
    private val context: Context,
    private val tables: FrameProtectCore.PermTables
) {
    data class Options(
        val strength: FrameProtectCore.Strength = FrameProtectCore.Strength.NORMAL
    )

    data class Result(
        val outWidth: Int, val outHeight: Int, val outFps: Int,
        val compat: Boolean, val metadataWritten: Boolean
    )

    @Volatile var cancelled = false

    fun transcode(
        input: Uri, output: File, options: Options,
        onProgress: (Float, String) -> Unit
    ): Result {
        val probe = probe(input)
        val (outW, outH) = outputSize(probe.displayWidth, probe.displayHeight)
        val outFps = if (probe.fps > 30.0) 60 else 30
        val bits = FrameProtectCore.fixedBits()
        val tmpDir = File(context.cacheDir, "frameprotect").apply { mkdirs() }
        val tmpVideo = File(tmpDir, "video.mp4")
        val tmpAudio = File(tmpDir, "audio.m4a")
        try {
            val compat = encodeVideo(input, probe, tmpVideo, outW, outH, outFps, bits, options) { p ->
                onProgress(p * 0.8f, "映像処理中")
            }
            check(!cancelled) { "キャンセルされました" }
            encodeAudio(input, probe, tmpAudio) { p ->
                onProgress(0.8f + p * 0.15f, "音声処理中")
            }
            check(!cancelled) { "キャンセルされました" }
            val tmpMuxed = File(tmpDir, "muxed.mp4")
            muxCopy(tmpVideo, tmpAudio, tmpMuxed)
            // カスタムメタデータはMediaMuxerで付けられないためMP4へ後付けする。
            // 失敗しても映像自体は使えるので、付けられなかったことを結果で返す。
            val metadataWritten = try {
                Mp4Metadata.write(tmpMuxed, output, Mp4Metadata.tags(options.strength.key))
                true
            } catch (e: Exception) {
                tmpMuxed.copyTo(output, overwrite = true)
                false
            } finally {
                tmpMuxed.delete()
            }
            onProgress(1f, "完了")
            return Result(outW, outH, outFps, compat, metadataWritten)
        } finally {
            tmpVideo.delete(); tmpAudio.delete()
        }
    }

    // ---------- probe ----------

    private class Probe(
        val videoTrack: Int, val audioTrack: Int,
        val displayWidth: Int, val displayHeight: Int, val rotation: Int,
        val fps: Double, val durationUs: Long
    )

    private fun probe(input: Uri): Probe {
        val ex = MediaExtractor()
        try {
            ex.setDataSource(context, input, null)
            var video = -1; var audio = -1
            var w = 0; var h = 0; var rotation = 0; var fps = 30.0; var duration = 0L
            for (i in 0 until ex.trackCount) {
                val f = ex.getTrackFormat(i)
                val mime = f.getString(MediaFormat.KEY_MIME) ?: continue
                if (mime.startsWith("video/") && video < 0) {
                    video = i
                    w = f.getInteger(MediaFormat.KEY_WIDTH)
                    h = f.getInteger(MediaFormat.KEY_HEIGHT)
                    if (f.containsKey(MediaFormat.KEY_ROTATION))
                        rotation = f.getInteger(MediaFormat.KEY_ROTATION)
                    if (f.containsKey(MediaFormat.KEY_FRAME_RATE))
                        fps = f.getInteger(MediaFormat.KEY_FRAME_RATE).toDouble()
                    if (f.containsKey(MediaFormat.KEY_DURATION))
                        duration = max(duration, f.getLong(MediaFormat.KEY_DURATION))
                } else if (mime.startsWith("audio/") && audio < 0) {
                    audio = i
                    if (f.containsKey(MediaFormat.KEY_DURATION))
                        duration = max(duration, f.getLong(MediaFormat.KEY_DURATION))
                }
            }
            require(video >= 0) { "映像トラックが見つかりません" }
            val swap = rotation == 90 || rotation == 270
            return Probe(video, audio, if (swap) h else w, if (swap) w else h, rotation, fps, duration)
        } finally {
            ex.release()
        }
    }

    companion object {
        /** 短辺720へ縮小。短辺720未満は拡大せず原寸（偶数化のみ）。 */
        fun outputSize(w: Int, h: Int): Pair<Int, Int> {
            val short = min(w, h)
            val scale = if (short > 720) 720.0 / short else 1.0
            // Python版/Web版と同一: roundしてから偶数へ切り捨て（719->718、拡大しない）
            fun even(v: Double) = max(2, v.roundToInt() / 2 * 2)
            return even(w * scale) to even(h * scale)
        }
    }

    // ---------- video ----------

    private fun encodeVideo(
        input: Uri, probe: Probe, outFile: File, outW: Int, outH: Int, outFps: Int,
        bits: IntArray, options: Options, onProgress: (Float) -> Unit
    ): Boolean {
        val extractor = MediaExtractor()
        extractor.setDataSource(context, input, null)
        extractor.selectTrack(probe.videoTrack)
        val inFormat = extractor.getTrackFormat(probe.videoTrack)
        val decoder = MediaCodec.createDecoderByType(inFormat.getString(MediaFormat.KEY_MIME)!!)
        decoder.configure(inFormat, null, null, 0)
        decoder.start()

        val bitrate = (outW.toLong() * outH * outFps * 0.15).toInt().coerceIn(1_000_000, 12_000_000)
        val encFormat = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, outW, outH).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT,
                MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, outFps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(MediaFormat.KEY_BITRATE_MODE,
                MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)
        }
        val encoder = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        encoder.configure(encFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        encoder.start()

        val muxer = MediaMuxer(outFile.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        var muxTrack = -1; var muxStarted = false
        val encInfo = MediaCodec.BufferInfo()
        fun drainEncoder(endOfStream: Boolean) {
            while (true) {
                val idx = encoder.dequeueOutputBuffer(encInfo, if (endOfStream) 10_000 else 0)
                when {
                    idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        muxTrack = muxer.addTrack(encoder.outputFormat)
                        muxer.start(); muxStarted = true
                    }
                    idx >= 0 -> {
                        val buf = encoder.getOutputBuffer(idx)!!
                        if (encInfo.size > 0 && muxStarted &&
                            encInfo.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0
                        ) {
                            buf.position(encInfo.offset); buf.limit(encInfo.offset + encInfo.size)
                            muxer.writeSampleData(muxTrack, buf, encInfo)
                        }
                        encoder.releaseOutputBuffer(idx, false)
                        if (encInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
                    }
                    else -> return
                }
            }
        }

        var compat = true
        val frameDurUs = 1_000_000L / outFps
        var outIndex = 0L
        fun emit(bmp: Bitmap) {
            val pixels = IntArray(outW * outH)
            bmp.getPixels(pixels, 0, outW, 0, 0, outW, outH)
            if (!FrameProtectCore.embedFrame(pixels, outW, outH, bits, options.strength, tables))
                compat = false
            var idx = encoder.dequeueInputBuffer(10_000)
            while (idx < 0) { drainEncoder(false); idx = encoder.dequeueInputBuffer(10_000) }
            val image = encoder.getInputImage(idx)
                ?: throw IllegalStateException("エンコーダ入力Imageを取得できません")
            writeYuv420(image, pixels, outW, outH)
            encoder.queueInputBuffer(idx, 0, 0, outIndex * frameDurUs, 0)
            outIndex++
            drainEncoder(false)
        }

        try {

            val decInfo = MediaCodec.BufferInfo()
            var inputDone = false; var outputDone = false
            var lastBmp: Bitmap? = null
            var nextSlotPtsUs = 0L // 本編スロット（冒頭カード分は含まない）
            val halfDur = frameDurUs / 2
            while (!outputDone) {
                check(!cancelled) { "キャンセルされました" }
                if (!inputDone) {
                    val idx = decoder.dequeueInputBuffer(10_000)
                    if (idx >= 0) {
                        val buf = decoder.getInputBuffer(idx)!!
                        val size = extractor.readSampleData(buf, 0)
                        if (size < 0) {
                            decoder.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                            inputDone = true
                        } else {
                            decoder.queueInputBuffer(idx, 0, size, extractor.sampleTime, 0)
                            extractor.advance()
                        }
                    }
                }
                val outIdx = decoder.dequeueOutputBuffer(decInfo, 10_000)
                if (outIdx >= 0) {
                    if (decInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) {
                        outputDone = true
                    } else if (decInfo.size > 0 || true) {
                        val image = decoder.getOutputImage(outIdx)
                        if (image != null) {
                            val bmp = imageToBitmap(image, probe.rotation, outW, outH)
                            val pts = decInfo.presentationTimeUs
                            // このフレームより前のスロットは前フレームで埋める（複製/間引き）
                            while (lastBmp != null && nextSlotPtsUs < pts - halfDur) {
                                emit(lastBmp!!); nextSlotPtsUs += frameDurUs
                            }
                            if (nextSlotPtsUs <= pts + halfDur) {
                                emit(bmp); nextSlotPtsUs += frameDurUs
                            }
                            lastBmp?.recycle(); lastBmp = bmp
                            if (probe.durationUs > 0)
                                onProgress((pts.toFloat() / probe.durationUs).coerceIn(0f, 1f))
                        }
                    }
                    decoder.releaseOutputBuffer(outIdx, false)
                }
            }
            // 末尾まで前フレームで埋める
            while (lastBmp != null && probe.durationUs > 0 && nextSlotPtsUs < probe.durationUs - halfDur) {
                emit(lastBmp!!); nextSlotPtsUs += frameDurUs
            }
            lastBmp?.recycle()

            val idx = encoder.dequeueInputBuffer(10_000)
            if (idx >= 0) encoder.queueInputBuffer(
                idx, 0, 0, outIndex * frameDurUs, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
            drainEncoder(true)
        } finally {
            runCatching { decoder.stop() }; decoder.release()
            runCatching { encoder.stop() }; encoder.release()
            if (muxStarted) runCatching { muxer.stop() }
            muxer.release(); extractor.release()
        }
        return compat
    }

    /** YUV420 Image -> 回転・スケール済みBitmap。 */
    private fun imageToBitmap(image: android.media.Image, rotation: Int, outW: Int, outH: Int): Bitmap {
        val w = image.width; val h = image.height
        val pixels = IntArray(w * h)
        val yPlane = image.planes[0]; val uPlane = image.planes[1]; val vPlane = image.planes[2]
        val yBuf = yPlane.buffer; val uBuf = uPlane.buffer; val vBuf = vPlane.buffer
        for (y in 0 until h) {
            val yRow = y * yPlane.rowStride
            val cRow = (y / 2) * uPlane.rowStride
            val cRowV = (y / 2) * vPlane.rowStride
            for (x in 0 until w) {
                val yy = (yBuf.get(yRow + x * yPlane.pixelStride).toInt() and 0xFF) - 16
                val uu = (uBuf.get(cRow + (x / 2) * uPlane.pixelStride).toInt() and 0xFF) - 128
                val vv = (vBuf.get(cRowV + (x / 2) * vPlane.pixelStride).toInt() and 0xFF) - 128
                // BT.601 limited range
                val r = (1.164 * yy + 1.596 * vv).roundToInt().coerceIn(0, 255)
                val g = (1.164 * yy - 0.813 * vv - 0.391 * uu).roundToInt().coerceIn(0, 255)
                val b = (1.164 * yy + 2.018 * uu).roundToInt().coerceIn(0, 255)
                pixels[y * w + x] = (0xFF shl 24) or (r shl 16) or (g shl 8) or b
            }
        }
        var bmp = Bitmap.createBitmap(pixels, w, h, Bitmap.Config.ARGB_8888)
        if (rotation != 0) {
            val m = Matrix().apply { postRotate(rotation.toFloat()) }
            val rotated = Bitmap.createBitmap(bmp, 0, 0, w, h, m, true)
            if (rotated !== bmp) bmp.recycle()
            bmp = rotated
        }
        if (bmp.width != outW || bmp.height != outH) {
            val scaled = Bitmap.createScaledBitmap(bmp, outW, outH, true)
            if (scaled !== bmp) bmp.recycle()
            bmp = scaled
        }
        return bmp
    }

    /** ARGBピクセル -> エンコーダ入力YUV420 Image（BT.601 limited range）。 */
    private fun writeYuv420(image: android.media.Image, pixels: IntArray, w: Int, h: Int) {
        val yPlane = image.planes[0]; val uPlane = image.planes[1]; val vPlane = image.planes[2]
        val yBuf = yPlane.buffer; val uBuf = uPlane.buffer; val vBuf = vPlane.buffer
        for (y in 0 until h) {
            val yRow = y * yPlane.rowStride
            for (x in 0 until w) {
                val p = pixels[y * w + x]
                val r = (p shr 16) and 0xFF; val g = (p shr 8) and 0xFF; val b = p and 0xFF
                val yy = (0.257 * r + 0.504 * g + 0.098 * b + 16).roundToInt().coerceIn(16, 235)
                yBuf.put(yRow + x * yPlane.pixelStride, yy.toByte())
            }
        }
        for (y in 0 until h / 2) {
            val uRow = y * uPlane.rowStride; val vRow = y * vPlane.rowStride
            for (x in 0 until w / 2) {
                // 2x2平均
                var r = 0; var g = 0; var b = 0
                for (dy in 0..1) for (dx in 0..1) {
                    val p = pixels[(y * 2 + dy) * w + x * 2 + dx]
                    r += (p shr 16) and 0xFF; g += (p shr 8) and 0xFF; b += p and 0xFF
                }
                r /= 4; g /= 4; b /= 4
                val uu = (-0.148 * r - 0.291 * g + 0.439 * b + 128).roundToInt().coerceIn(16, 240)
                val vv = (0.439 * r - 0.368 * g - 0.071 * b + 128).roundToInt().coerceIn(16, 240)
                uBuf.put(uRow + x * uPlane.pixelStride, uu.toByte())
                vBuf.put(vRow + x * vPlane.pixelStride, vv.toByte())
            }
        }
    }

    // ---------- audio ----------

    private fun encodeAudio(
        input: Uri, probe: Probe, outFile: File,
        onProgress: (Float) -> Unit
    ) {
        // PCM収集（48kHz上限・最大2chへ変換）
        var sampleRate = 48000; var channels = 2
        var pcm = ByteArray(0)
        if (probe.audioTrack >= 0) {
            val decoded = decodeAudioToPcm(input, probe.audioTrack)
            sampleRate = min(decoded.first, 48000)
            channels = min(decoded.second, 2)
            pcm = convertPcm(decoded.third, decoded.first, decoded.second, sampleRate, channels)
        }
        val bytesPerSec = sampleRate * channels * 2
        // 尺・タイミングは入力どおり（遅延・無音追加なし）
        val body = if (pcm.isEmpty()) {
            ByteArray(max(0L, probe.durationUs * bytesPerSec / 1_000_000).toInt() / 2 * 2)
        } else pcm

        val format = MediaFormat.createAudioFormat(
            MediaFormat.MIMETYPE_AUDIO_AAC, sampleRate, channels).apply {
            setInteger(MediaFormat.KEY_AAC_PROFILE,
                MediaCodecInfo.CodecProfileLevel.AACObjectLC)
            setInteger(MediaFormat.KEY_BIT_RATE, 128_000) // AAC 128kbps固定
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 64 * 1024)
        }
        val encoder = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
        encoder.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        encoder.start()
        val muxer = MediaMuxer(outFile.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        var muxTrack = -1; var muxStarted = false
        val info = MediaCodec.BufferInfo()
        fun drain(end: Boolean): Boolean {
            while (true) {
                val idx = encoder.dequeueOutputBuffer(info, if (end) 10_000 else 0)
                when {
                    idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        muxTrack = muxer.addTrack(encoder.outputFormat)
                        muxer.start(); muxStarted = true
                    }
                    idx >= 0 -> {
                        val buf = encoder.getOutputBuffer(idx)!!
                        if (info.size > 0 && muxStarted &&
                            info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0
                        ) {
                            buf.position(info.offset); buf.limit(info.offset + info.size)
                            muxer.writeSampleData(muxTrack, buf, info)
                        }
                        encoder.releaseOutputBuffer(idx, false)
                        if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return true
                    }
                    else -> return false
                }
            }
        }
        try {
            var offset = 0
            while (offset < body.size) {
                check(!cancelled) { "キャンセルされました" }
                val idx = encoder.dequeueInputBuffer(10_000)
                if (idx < 0) { drain(false); continue }
                val buf = encoder.getInputBuffer(idx)!!
                val chunk = min(buf.remaining(), min(16 * 1024, body.size - offset))
                buf.clear(); buf.put(body, offset, chunk)
                val ptsUs = offset.toLong() * 1_000_000 / bytesPerSec
                encoder.queueInputBuffer(idx, 0, chunk, ptsUs, 0)
                offset += chunk
                onProgress(offset.toFloat() / max(1, body.size))
                drain(false)
            }
            var idx = encoder.dequeueInputBuffer(10_000)
            while (idx < 0) { drain(false); idx = encoder.dequeueInputBuffer(10_000) }
            encoder.queueInputBuffer(idx, 0, 0,
                body.size.toLong() * 1_000_000 / bytesPerSec, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
            while (!drain(true)) { /* EOSまで */ }
        } finally {
            runCatching { encoder.stop() }; encoder.release()
            if (muxStarted) runCatching { muxer.stop() }
            muxer.release()
        }
    }

    /** 音声トラックをPCM16へデコード。Triple(サンプルレート, チャンネル数, PCM)。 */
    private fun decodeAudioToPcm(input: Uri, track: Int): Triple<Int, Int, ByteArray> {
        val extractor = MediaExtractor()
        extractor.setDataSource(context, input, null)
        extractor.selectTrack(track)
        val format = extractor.getTrackFormat(track)
        val decoder = MediaCodec.createDecoderByType(format.getString(MediaFormat.KEY_MIME)!!)
        decoder.configure(format, null, null, 0)
        decoder.start()
        var sampleRate = format.getInteger(MediaFormat.KEY_SAMPLE_RATE)
        var channels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
        val out = java.io.ByteArrayOutputStream()
        val info = MediaCodec.BufferInfo()
        var inputDone = false; var outputDone = false
        try {
            while (!outputDone) {
                check(!cancelled) { "キャンセルされました" }
                if (!inputDone) {
                    val idx = decoder.dequeueInputBuffer(10_000)
                    if (idx >= 0) {
                        val buf = decoder.getInputBuffer(idx)!!
                        val size = extractor.readSampleData(buf, 0)
                        if (size < 0) {
                            decoder.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                            inputDone = true
                        } else {
                            decoder.queueInputBuffer(idx, 0, size, extractor.sampleTime, 0)
                            extractor.advance()
                        }
                    }
                }
                val outIdx = decoder.dequeueOutputBuffer(info, 10_000)
                when {
                    outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        val f = decoder.outputFormat
                        if (f.containsKey(MediaFormat.KEY_SAMPLE_RATE))
                            sampleRate = f.getInteger(MediaFormat.KEY_SAMPLE_RATE)
                        if (f.containsKey(MediaFormat.KEY_CHANNEL_COUNT))
                            channels = f.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
                    }
                    outIdx >= 0 -> {
                        if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) outputDone = true
                        if (info.size > 0) {
                            val buf = decoder.getOutputBuffer(outIdx)!!
                            val bytes = ByteArray(info.size)
                            buf.position(info.offset); buf.get(bytes)
                            out.write(bytes)
                        }
                        decoder.releaseOutputBuffer(outIdx, false)
                    }
                }
            }
        } finally {
            runCatching { decoder.stop() }; decoder.release(); extractor.release()
        }
        return Triple(sampleRate, channels, out.toByteArray())
    }

    /** PCM16のチャンネル数・サンプルレート変換（線形補間、簡易）。 */
    private fun convertPcm(
        pcm: ByteArray, inRate: Int, inCh: Int, outRate: Int, outCh: Int
    ): ByteArray {
        if (inRate == outRate && inCh == outCh) return pcm
        val inFrames = pcm.size / (2 * inCh)
        val outFrames = (inFrames.toLong() * outRate / inRate).toInt()
        val out = ByteArray(outFrames * outCh * 2)
        fun sample(frame: Int, ch: Int): Int {
            val c = min(ch, inCh - 1)
            val o = (frame * inCh + c) * 2
            return (pcm[o].toInt() and 0xFF) or (pcm[o + 1].toInt() shl 8)
        }
        for (i in 0 until outFrames) {
            val src = i.toDouble() * inRate / outRate
            val f0 = src.toInt().coerceAtMost(max(0, inFrames - 1))
            val f1 = min(f0 + 1, max(0, inFrames - 1))
            val frac = src - f0
            for (ch in 0 until outCh) {
                val v = (sample(f0, ch) * (1 - frac) + sample(f1, ch) * frac).roundToInt()
                    .coerceIn(-32768, 32767)
                val o = (i * outCh + ch) * 2
                out[o] = (v and 0xFF).toByte(); out[o + 1] = (v shr 8).toByte()
            }
        }
        return out
    }

    // ---------- mux ----------

    private fun muxCopy(videoFile: File, audioFile: File, output: File) {
        val vEx = MediaExtractor().apply { setDataSource(videoFile.absolutePath) }
        val aEx = MediaExtractor().apply { setDataSource(audioFile.absolutePath) }
        val muxer = MediaMuxer(output.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        try {
            vEx.selectTrack(0); aEx.selectTrack(0)
            val vTrack = muxer.addTrack(vEx.getTrackFormat(0))
            val aTrack = muxer.addTrack(aEx.getTrackFormat(0))
            muxer.start()
            val buffer = ByteBuffer.allocate(1024 * 1024)
            val info = MediaCodec.BufferInfo()
            var vDone = false; var aDone = false
            while (!vDone || !aDone) {
                val vPts = if (vDone) Long.MAX_VALUE else vEx.sampleTime
                val aPts = if (aDone) Long.MAX_VALUE else aEx.sampleTime
                if (vPts <= aPts) {
                    buffer.clear()
                    val size = vEx.readSampleData(buffer, 0)
                    if (size < 0) vDone = true else {
                        info.set(0, size, vEx.sampleTime, vEx.sampleFlags)
                        muxer.writeSampleData(vTrack, buffer, info)
                        vEx.advance()
                    }
                } else {
                    buffer.clear()
                    val size = aEx.readSampleData(buffer, 0)
                    if (size < 0) aDone = true else {
                        info.set(0, size, aEx.sampleTime, aEx.sampleFlags)
                        muxer.writeSampleData(aTrack, buffer, info)
                        aEx.advance()
                    }
                }
            }
            muxer.stop()
        } finally {
            muxer.release(); vEx.release(); aEx.release()
        }
    }
}
