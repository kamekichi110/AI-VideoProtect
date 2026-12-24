using System.IO;
using System.Text.Json;

namespace AIVideoProtect.YMM4;

/// <summary>
/// プラグイン設定。YMM4 の SettingsBase はカテゴリ列挙の全値が未確認のため使わず、
/// プラグイン DLL の隣に JSON で保存する（自己完結・手編集可能）。
/// </summary>
public sealed class ProtectSettings
{
    public string Strength { get; set; } = "normal"; // weak | normal | strong

    /// <summary>ffmpeg.exe の明示パス。空ならプラグインフォルダ→PATH の順で探す。</summary>
    public string FfmpegPath { get; set; } = "";

    /// <summary>
    /// WriteVideo(byte[]) のピクセル形式（未確認事項。RESEARCH.md 参照）。
    /// Direct2D 系の既定として bgra を仮定し、実機で色が入れ替わる場合は
    /// rgba / bgr24 / rgb24 に変更できるようにしてある。
    /// </summary>
    public string PixelFormat { get; set; } = "bgra";

    /// <summary>
    /// WriteAudio(float[]) のサンプリングレート（未確認事項。RESEARCH.md 参照）。
    /// ステレオ・インターリーブ float を仮定する。
    /// </summary>
    public int AudioSampleRate { get; set; } = 48000;
    public int AudioChannels { get; set; } = 2;

    public ProtectSettings Clone() =>
        JsonSerializer.Deserialize<ProtectSettings>(JsonSerializer.Serialize(this))!;

    public void Validate()
    {
        if (Strength is not ("weak" or "normal" or "strong"))
            throw new InvalidOperationException($"強度が不正です: {Strength}");
        if (PixelFormat is not ("bgra" or "rgba" or "bgr24" or "rgb24"))
            throw new InvalidOperationException($"ピクセル形式が不正です: {PixelFormat}");
        if (AudioSampleRate <= 0 || AudioChannels is < 1 or > 8)
            throw new InvalidOperationException("音声設定が不正です。");
    }
}

public static class SettingsStore
{
    private static readonly object Gate = new();

    public static string PluginDirectory =>
        Path.GetDirectoryName(typeof(SettingsStore).Assembly.Location)
        ?? AppContext.BaseDirectory;

    public static string SettingsPath =>
        Path.Combine(PluginDirectory, "ai-videoprotect-settings.json");

    public static ProtectSettings Load()
    {
        lock (Gate)
        {
            try
            {
                if (File.Exists(SettingsPath))
                {
                    var s = JsonSerializer.Deserialize<ProtectSettings>(
                        File.ReadAllText(SettingsPath));
                    if (s is not null) return s;
                }
            }
            catch
            {
                // 壊れた設定ファイルでプラグイン全体を落とさない。既定値で続行し、
                // 次回保存で上書きする。
            }
            return new ProtectSettings();
        }
    }

    public static void Save(ProtectSettings settings)
    {
        lock (Gate)
        {
            var json = JsonSerializer.Serialize(settings,
                new JsonSerializerOptions { WriteIndented = true });
            File.WriteAllText(SettingsPath, json);
        }
    }
}
