// 出典: windows/FrameProtect.Windows/Core/ からコピー（AI-VideoProtect リポジトリ内）。
// アルゴリズムは Python版 frameprotect_core.py と互換。
namespace FrameProtect.Core;

/// <summary>
/// 全プラットフォーム共通の出力仕様。
///   - 解像度: 短辺720px（720p）。アスペクト維持。
///     720pより小さい動画は拡大せず元の解像度のまま、1080p等は720pへ縮小。
///     例: 1920x1080 → 1280x720、1080x1920 → 720x1280、640x360 → 640x360。
///   - fps: 30 / 60 のみ。入力fps &gt; 30 なら60、それ以外は30。
///   - 映像: H.264 (libx264, CRF18, yuv420p)
///   - 音声: AAC 128kbps 固定
/// </summary>
public static class OutputSpec
{
    public const int ShortSide = 720;
    public const int Crf = 18;
    public const string AudioBitrate = "128k";

    public static int OutputFps(double inputFps) => inputFps > 30 ? 60 : 30;

    /// <summary>
    /// 出力寸法。短辺が720を超える場合のみ縮小し、拡大はしない。
    /// yuv420p のため両辺とも偶数に丸める（奇数の場合は1px減らす。
    /// 縮小時の長辺は最近接の偶数）。
    /// </summary>
    public static (int Width, int Height) OutputSize(int width, int height)
    {
        int shortSide = Math.Min(width, height);
        if (shortSide <= ShortSide)
            return (EvenDown(width), EvenDown(height));

        double scale = (double)ShortSide / shortSide;
        int w = EvenRound(width * scale);
        int h = EvenRound(height * scale);
        return (Math.Max(2, w), Math.Max(2, h));
    }

    private static int EvenDown(int v) => Math.Max(2, v - (v % 2));

    private static int EvenRound(double v)
    {
        int r = (int)Math.Round(v);
        if (r % 2 != 0) r += v >= r ? 1 : -1;
        return r;
    }
}
