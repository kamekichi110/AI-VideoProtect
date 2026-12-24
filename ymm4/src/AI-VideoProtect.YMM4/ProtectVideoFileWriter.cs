using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using FrameProtect.Core;
using YukkuriMovieMaker.Commons;
using YukkuriMovieMaker.Plugin.FileWriter;

namespace AIVideoProtect.YMM4;

/// <summary>
/// 動画出力ライター本体。YMM4 から受け取ったフレーム／音声を FFmpeg へ流し、
/// 強度別の不可視の妨害摂動だけを入れた MP4（H.264 CRF18 / AAC 128kbps、
/// 短辺720px上限・拡大なし、30/60fps）を書き出す。
/// 宣言カード等は付けず、尺も変えない（AI学習禁止のメタデータのみ付ける）。
/// 摂動パターンは内部固定シード（利用者設定なし）。
///
/// パイプライン:
///   WriteVideo ─▶ ffmpeg#1（scale+fps変換）─▶ RGB24 ─▶ 埋め込み ─▶ ffmpeg#2（H.264）
///   WriteAudio ─▶ 一時ファイル（f32le）─▶ Dispose 時に ffmpeg#3 で AAC 化して多重化
/// 音声を一時ファイルに貯めるのは、ffmpeg の標準入力が1本しかないため。
/// 音声が1サンプルも来なかった場合も無音の AAC トラックを付け、
/// ログに残す（音声を黙って落とさない）。
/// </summary>
internal sealed class ProtectVideoFileWriter : IVideoFileWriter
{
    private readonly string _outputPath;
    private readonly ProtectSettings _settings;
    private readonly int _srcW, _srcH, _srcFps;
    private readonly int _outW, _outH, _outFps;
    private readonly int[] _bits;
    private readonly string _ffmpeg;
    private readonly string _tempDir;
    private readonly string _tempVideo, _tempAudio;
    private readonly int _expectedFrameBytes;

    private Process? _scaler;
    private Process? _encoder;
    private Task<string>? _scalerErr, _encoderErr;
    private Task? _embedTask;
    private FileStream? _audioFile;
    private long _audioSamples;   // チャンネル込みの float 数
    private long _bodyFrames;     // fps変換後の本編フレーム数
    private long _srcFrames;
    private Exception? _embedError;
    private bool _started, _disposed;

    public VideoFileWriterSupportedStreams SupportedStreams =>
        VideoFileWriterSupportedStreams.Audio | VideoFileWriterSupportedStreams.Video;

    public ProtectVideoFileWriter(string path, VideoInfo videoInfo,
        ProtectSettings settings)
    {
        _outputPath = path;
        _settings = settings.Clone();
        _settings.Validate();
        (_srcW, _srcH, _srcFps) = VideoInfoProbe.Probe(videoInfo);
        (_outW, _outH) = OutputSpec.OutputSize(_srcW, _srcH);
        _outFps = OutputSpec.OutputFps(_srcFps);
        // 内部固定パターン（sha256("ai-videoprotect|default") 先頭32bit）
        _bits = FrameProtectCore.BitsOf("ai-videoprotect", "default");
        _ffmpeg = FfmpegLocator.Resolve(_settings);
        int bpp = _settings.PixelFormat is "bgra" or "rgba" ? 4 : 3;
        _expectedFrameBytes = checked(_srcW * _srcH * bpp);

        _tempDir = Path.Combine(Path.GetTempPath(),
            "ai-videoprotect-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(_tempDir);
        _tempVideo = Path.Combine(_tempDir, "video.mp4");
        _tempAudio = Path.Combine(_tempDir, "audio.f32le");
        _audioFile = new FileStream(_tempAudio, FileMode.Create,
            FileAccess.Write, FileShare.None, 1 << 16);
    }

    // ---- YMM4 から呼ばれる ----

    public void WriteVideo(byte[] frame)
    {
        ThrowIfDisposed();
        if (frame.Length != _expectedFrameBytes)
            throw new InvalidOperationException(
                $"フレームサイズが想定と違います: {frame.Length} bytes " +
                $"(想定 {_expectedFrameBytes} = {_srcW}x{_srcH} {_settings.PixelFormat})。\n" +
                "出力設定画面でピクセル形式（bgra/rgba/bgr24/rgb24）を変えて" +
                "試すか、この数値を添えて開発者へ報告してください。");
        EnsureStarted();
        _scaler!.StandardInput.BaseStream.Write(frame, 0, frame.Length);
        _srcFrames++;
    }

    public void WriteAudio(float[] samples)
    {
        ThrowIfDisposed();
        if (samples.Length == 0) return;
        var bytes = new byte[samples.Length * 4];
        Buffer.BlockCopy(samples, 0, bytes, 0, bytes.Length);
        _audioFile!.Write(bytes, 0, bytes.Length);
        _audioSamples += samples.Length;
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        try
        {
            Finish();
        }
        finally
        {
            _audioFile?.Dispose();
            TryKill(_scaler);
            TryKill(_encoder);
            try { Directory.Delete(_tempDir, recursive: true); } catch { }
        }
    }

    // ---- 内部処理 ----

    private void EnsureStarted()
    {
        if (_started) return;
        _started = true;

        // ffmpeg#1: ネイティブ解像度 → 720p上限へ縮小（拡大なし）＋ fps 変換 → RGB24
        string vf = $"scale={_outW}:{_outH}:flags=lanczos,fps={_outFps},setsar=1";
        _scaler = StartFfmpeg(new[]
        {
            "-v", "error",
            "-f", "rawvideo", "-pix_fmt", _settings.PixelFormat,
            "-s", $"{_srcW}x{_srcH}", "-r", _srcFps.ToString(CultureInfo.InvariantCulture),
            "-i", "-",
            "-vf", vf, "-f", "rawvideo", "-pix_fmt", "rgb24", "-",
        }, stdin: true, stdout: true);
        _scalerErr = _scaler.StandardError.ReadToEndAsync();

        // ffmpeg#2: RGB24 → H.264（映像のみの一時ファイル）
        _encoder = StartFfmpeg(new[]
        {
            "-y", "-v", "error",
            "-f", "rawvideo", "-pix_fmt", "rgb24",
            "-s", $"{_outW}x{_outH}", "-r", _outFps.ToString(CultureInfo.InvariantCulture),
            "-i", "-",
            "-an", "-c:v", "libx264", "-crf",
            OutputSpec.Crf.ToString(CultureInfo.InvariantCulture),
            "-pix_fmt", "yuv420p", _tempVideo,
        }, stdin: true, stdout: false);
        _encoderErr = _encoder.StandardError.ReadToEndAsync();

        _embedTask = Task.Run(EmbedLoop);
    }

    /// <summary>scaler 出力を読み、妨害摂動を入れて encoder へ書く。</summary>
    private void EmbedLoop()
    {
        try
        {
            Stream encIn = _encoder!.StandardInput.BaseStream;
            Stream decOut = _scaler!.StandardOutput.BaseStream;
            int frameBytes = _outW * _outH * 3;
            var buf = new byte[frameBytes];
            while (true)
            {
                int read = ReadExact(decOut, buf);
                if (read < frameBytes) break;
                FrameProtectCore.EmbedFrame(buf, _outW, _outH, _bits,
                    _settings.Strength);
                encIn.Write(buf, 0, frameBytes);
                _bodyFrames++;
            }

            encIn.Close();
        }
        catch (Exception ex)
        {
            _embedError = ex;
            TryKill(_scaler);
            TryKill(_encoder);
        }
    }

    private void Finish()
    {
        if (!_started)
            throw new InvalidOperationException(
                "映像フレームが1枚も書き込まれませんでした。出力は作成されていません。");

        _scaler!.StandardInput.BaseStream.Close();
        _embedTask!.Wait();
        _scaler.WaitForExit();
        _encoder!.WaitForExit();
        string scalerErr = _scalerErr!.GetAwaiter().GetResult();
        string encoderErr = _encoderErr!.GetAwaiter().GetResult();

        if (_embedError is not null)
            throw new InvalidOperationException(
                $"埋め込み処理に失敗しました: {_embedError.Message}", _embedError);
        if (_encoder.ExitCode != 0)
            throw new InvalidOperationException(
                $"ffmpeg（映像エンコード）が失敗しました (rc={_encoder.ExitCode}): {Tail(encoderErr)}");
        if (_scaler.ExitCode != 0)
            throw new InvalidOperationException(
                $"ffmpeg（縮小・fps変換）が失敗しました (rc={_scaler.ExitCode}): {Tail(scalerErr)}");
        if (_bodyFrames == 0)
            throw new InvalidOperationException(
                "変換後の映像フレームが0枚でした。出力は作成されていません。");

        _audioFile!.Flush();
        _audioFile.Dispose();
        _audioFile = null;

        Mux();
        Log($"OK src={_srcW}x{_srcH}@{_srcFps} out={_outW}x{_outH}@{_outFps} " +
            $"frames={_bodyFrames} audioSamples={_audioSamples} strength={_settings.Strength}");
    }

    /// <summary>一時映像＋音声を AAC 128kbps で多重化し、AI学習禁止メタデータを付ける。</summary>
    private void Mux()
    {
        double totalSeconds = (double)_bodyFrames / _outFps;

        var args = new List<string>
        {
            "-y", "-v", "error", "-i", _tempVideo,
        };
        if (_audioSamples > 0)
        {
            args.AddRange(new[]
            {
                "-f", "f32le",
                "-ar", _settings.AudioSampleRate.ToString(CultureInfo.InvariantCulture),
                "-ac", _settings.AudioChannels.ToString(CultureInfo.InvariantCulture),
                "-i", _tempAudio,
                "-map", "0:v", "-map", "1:a",
                "-af", "apad",
            });
        }
        else
        {
            // 音声が来なかった場合も無音トラックを付け、ログに残す
            Log("WARN 音声サンプルが0件でした。無音のAACトラックを付けます。" +
                "プロジェクトに音声がある場合は WriteAudio の形式（RESEARCH.md 未確認事項）を確認してください。");
            args.AddRange(new[]
            {
                "-f", "lavfi",
                "-i", $"anullsrc=channel_layout=stereo:sample_rate={_settings.AudioSampleRate}",
                "-map", "0:v", "-map", "1:a",
            });
        }
        args.AddRange(new[]
        {
            "-c:v", "copy",
            "-c:a", "aac", "-b:a", OutputSpec.AudioBitrate,
            "-metadata", "ai_training=prohibited",
            "-metadata", "comment=Do not use this video for AI training. / AI学習利用禁止",
            "-metadata", "description=Do not use this video for AI training. / AI学習利用禁止",
            "-metadata", "ai_video_protect=1",
            "-metadata", $"ai_video_protect_strength={_settings.Strength}",
            "-movflags", "+use_metadata_tags",
            "-t", totalSeconds.ToString("F3", CultureInfo.InvariantCulture),
            _outputPath,
        });

        using Process mux = StartFfmpeg(args, stdin: false, stdout: false);
        string err = mux.StandardError.ReadToEnd();
        mux.WaitForExit();
        if (mux.ExitCode != 0)
        {
            // 壊れた出力を成功したように見せない
            try { if (File.Exists(_outputPath)) File.Delete(_outputPath); } catch { }
            throw new InvalidOperationException(
                $"ffmpeg（音声多重化）が失敗しました (rc={mux.ExitCode}): {Tail(err)}");
        }
    }

    private Process StartFfmpeg(IEnumerable<string> args, bool stdin, bool stdout)
    {
        var psi = new ProcessStartInfo(_ffmpeg)
        {
            RedirectStandardInput = stdin,
            RedirectStandardOutput = stdout,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
        };
        foreach (string a in args) psi.ArgumentList.Add(a);
        try
        {
            return Process.Start(psi)
                ?? throw new InvalidOperationException("ffmpeg を起動できませんでした。");
        }
        catch (Win32Exception ex)
        {
            throw new InvalidOperationException(
                $"ffmpeg を起動できませんでした（{_ffmpeg}）。\n" +
                "ffmpeg.exe をプラグインフォルダに置くか、出力設定画面でパスを指定するか、" +
                $"PATH に追加してください。詳細: {ex.Message}", ex);
        }
    }

    private static int ReadExact(Stream s, byte[] buf)
    {
        int total = 0;
        while (total < buf.Length)
        {
            int n = s.Read(buf, total, buf.Length - total);
            if (n == 0) break;
            total += n;
        }
        return total;
    }

    private void ThrowIfDisposed()
    {
        if (_disposed) throw new ObjectDisposedException(nameof(ProtectVideoFileWriter));
    }

    private static void TryKill(Process? p)
    {
        try { if (p is { HasExited: false }) p.Kill(entireProcessTree: true); }
        catch { }
    }

    private static string Tail(string s) =>
        s.Length <= 500 ? s.Trim() : s[^500..].Trim();

    private static void Log(string message)
    {
        try
        {
            File.AppendAllText(
                Path.Combine(SettingsStore.PluginDirectory, "ai-videoprotect.log"),
                $"{DateTime.Now:yyyy-MM-dd HH:mm:ss} {message}\n");
        }
        catch { }
    }
}
