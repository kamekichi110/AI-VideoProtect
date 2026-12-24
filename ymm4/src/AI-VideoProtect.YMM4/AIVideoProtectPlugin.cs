using System.Windows;
using YukkuriMovieMaker.Commons;
using YukkuriMovieMaker.Plugin.FileWriter;
using YukkuriMovieMaker.Project;

namespace AIVideoProtect.YMM4;

/// <summary>
/// AI-VideoProtect: YMM4 動画出力プラグイン。
/// メンバー構成は公式サンプル SampleVideoFileWriterPlugin と同じ
/// （RESEARCH.md 参照）。出力形式として選択すると、強度別の不可視の
/// 妨害摂動だけを入れた MP4 を FFmpeg 経由で書き出す。
/// </summary>
public class AIVideoProtectPlugin : IVideoFileWriterPlugin
{
    public string Name => "AI-VideoProtect（AI学習妨害）";

    public VideoFileWriterOutputPath OutputPathMode =>
        VideoFileWriterOutputPath.File;

    public IVideoFileWriter CreateVideoFileWriter(string path, VideoInfo videoInfo)
    {
        ProtectSettings settings = SettingsStore.Load();
        settings.Validate();
        // ffmpeg が無い場合は出力開始前に分かるよう、ここで解決だけ試す
        _ = FfmpegLocator.Resolve(settings);
        return new ProtectVideoFileWriter(path, videoInfo, settings);
    }

    // 公式サンプルの綴りのまま（GetFileExtention）
    public string GetFileExtention() => ".mp4";

    public UIElement GetVideoConfigView(string projectName,
        VideoInfo videoInfo, int length)
        => new ConfigView(projectName, length);

    public bool NeedDownloadResources() => false;

    public Task DownloadResources(ProgressMessage progress, CancellationToken token)
        => Task.CompletedTask;
}
