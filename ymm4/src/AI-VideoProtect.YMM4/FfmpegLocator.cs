using System.IO;

namespace AIVideoProtect.YMM4;

/// <summary>
/// ffmpeg.exe の解決。優先順:
///   1. 設定で明示されたパス（存在しなければエラー。黙って別物を使わない）
///   2. プラグインフォルダの ffmpeg\ffmpeg.exe
///   3. プラグインフォルダ直下の ffmpeg.exe
///   4. 環境変数 FRAMEPROTECT_FFMPEG_DIR
///   5. PATH 上の ffmpeg
/// </summary>
public static class FfmpegLocator
{
    public static string Resolve(ProtectSettings settings)
    {
        if (!string.IsNullOrWhiteSpace(settings.FfmpegPath))
        {
            if (File.Exists(settings.FfmpegPath)) return settings.FfmpegPath;
            throw new FileNotFoundException(
                $"設定された ffmpeg が見つかりません: {settings.FfmpegPath}\n" +
                "出力設定画面でパスを直すか、空欄にして自動検出に戻してください。");
        }

        string dir = SettingsStore.PluginDirectory;
        foreach (string candidate in new[]
        {
            Path.Combine(dir, "ffmpeg", "ffmpeg.exe"),
            Path.Combine(dir, "ffmpeg.exe"),
        })
        {
            if (File.Exists(candidate)) return candidate;
        }

        string? env = Environment.GetEnvironmentVariable("FRAMEPROTECT_FFMPEG_DIR");
        if (!string.IsNullOrEmpty(env))
        {
            string p = Path.Combine(env, "ffmpeg.exe");
            if (File.Exists(p)) return p;
        }

        // PATH 解決は Process.Start に任せる。見つからなければ起動時に
        // Win32Exception になるので、呼び出し側で案内付きエラーに変換する。
        return "ffmpeg";
    }
}
