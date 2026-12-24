// 出典: windows/FrameProtect.Windows/Core/ からコピー（AI-VideoProtect リポジトリ内）。
// アルゴリズムは Python版 frameprotect_core.py と互換。
using System.Security.Cryptography;
using System.Text;

namespace FrameProtect.Core;

/// <summary>
/// FrameProtect 中核ロジック。Python版 frameprotect_core.py の C# 移植。
///
/// 仕様（全プラットフォーム共通）:
///   - ID: sha256("creator|platform") の先頭32bit（カナリアID）
///   - 埋め込み: 20pxブロック(短辺360px未満は10px)の隣接ペア(横・縦)の
///     平均輝度差を目標値 ±D に寄せる。適応強度(平坦部は弱く)。
///   - 復号: ペア差をビットごとにソフト投票。符号のみ使うため
///     YUV limited-range変換・圧縮・リサイズに強い。
///   - ビット割当: seed=7 のシャッフル（NumpyPermutation で NumPy と互換）。
/// フレームは RGB24（W*H*3 バイト、行優先）で受け渡す。
/// </summary>
public static class FrameProtectCore
{
    public const int NBits = 32;

    /// <summary>強度名 → (目標差D, 最大シフト)。Python版 STRENGTHS と同値。</summary>
    public static readonly IReadOnlyDictionary<string, (double D, double MaxShift)> Strengths =
        new Dictionary<string, (double, double)>
        {
            ["weak"] = (6.0, 4.5),
            ["normal"] = (8.0, 5.5),
            ["strong"] = (10.0, 7.0),
        };

    public static int[] BitsOf(string creator, string platform)
    {
        byte[] h = SHA256.HashData(Encoding.UTF8.GetBytes($"{creator}|{platform}"));
        var bits = new int[NBits];
        for (int i = 0; i < NBits; i++)
            bits[i] = (h[i / 8] >> (7 - i % 8)) & 1;
        return bits;
    }

    public static string IdHex(string creator, string platform)
    {
        byte[] h = SHA256.HashData(Encoding.UTF8.GetBytes($"{creator}|{platform}"));
        return Convert.ToHexString(h, 0, 4).ToLowerInvariant();
    }

    public static int BlockSize(int width, int height) =>
        Math.Min(width, height) >= 360 ? 20 : 10;

    private static (double[] Mean, double[] Std, int Rows, int Cols) Grid(
        ReadOnlySpan<byte> rgb, int width, int height, int s, bool needStd)
    {
        if (width <= 0 || height <= 0 || rgb.Length < (long)width * height * 3)
            throw new ArgumentException(
                $"RGB24バッファ不足: {rgb.Length} bytes for {width}x{height}", nameof(rgb));
        int rows = height / s, cols = width / s;
        var mean = new double[rows * cols];
        var std = needStd ? new double[rows * cols] : Array.Empty<double>();
        for (int r = 0; r < rows; r++)
        {
            for (int c = 0; c < cols; c++)
            {
                double sum = 0, sq = 0;
                for (int y = 0; y < s; y++)
                {
                    int rowStart = ((r * s + y) * width + c * s) * 3;
                    for (int x = 0; x < s; x++)
                    {
                        int i = rowStart + x * 3;
                        double lum = (rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3.0;
                        sum += lum;
                        if (needStd) sq += lum * lum;
                    }
                }
                double m = sum / (s * s);
                mean[r * cols + c] = m;
                if (needStd)
                {
                    double var = sq / (s * s) - m * m;
                    std[r * cols + c] = Math.Sqrt(Math.Max(0, var));
                }
            }
        }
        return (mean, std, rows, cols);
    }

    private static List<(int R1, int C1, int R2, int C2)> Slots(int rows, int cols)
    {
        var pairs = new List<(int, int, int, int)>();
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols - 1; c += 2)
                pairs.Add((r, c, r, c + 1));
        for (int r = 0; r < rows - 1; r += 2)
            for (int c = 0; c < cols; c++)
                pairs.Add((r, c, r + 1, c));
        return pairs;
    }

    /// <summary>RGB24 フレームへ in-place で埋め込む。</summary>
    public static void EmbedFrame(Span<byte> rgb, int width, int height,
        int[] bits, string strength = "normal")
    {
        if (!Strengths.TryGetValue(strength, out var st))
            throw new ArgumentException($"unknown strength: {strength}", nameof(strength));
        double d = st.D, ms = st.MaxShift;
        int s = BlockSize(width, height);
        var (mean, std, rows, cols) = Grid(rgb, width, height, s, needStd: true);
        var pairs = Slots(rows, cols);
        int[] perm = NumpyPermutation.Permutation(pairs.Count);
        var delta = new double[rows * cols];

        for (int iter = 0; iter < 2; iter++) // 横・縦ペアの干渉を2周で均す
        {
            var step = new double[rows * cols];
            for (int k = 0; k < pairs.Count; k++)
            {
                var (r1, c1, r2, c2) = pairs[k];
                int a = r1 * cols + c1, b = r2 * cols + c2;
                double target = bits[perm[k] % NBits] != 0 ? d : -d;
                double lim = ms * (0.35 + 0.65 * Math.Min(1.0, (std[a] + std[b]) / 50.0));
                double adj = Math.Clamp(
                    (target - ((mean[a] + delta[a]) - (mean[b] + delta[b]))) / 2,
                    -lim, lim);
                step[a] += adj;
                step[b] -= adj;
            }
            // 1ブロックが複数ペアに参加するので平均化して適用
            for (int i = 0; i < delta.Length; i++) delta[i] += step[i] / 2.0;
        }

        for (int r = 0; r < rows; r++)
        {
            for (int c = 0; c < cols; c++)
            {
                double dv = delta[r * cols + c];
                if (dv == 0) continue;
                for (int y = 0; y < s; y++)
                {
                    int rowStart = ((r * s + y) * width + c * s) * 3;
                    for (int x = 0; x < s; x++)
                    {
                        int i = rowStart + x * 3;
                        // Python版は clip 後に uint8 化（小数部切り捨て）
                        rgb[i] = ClampTrunc(rgb[i] + dv);
                        rgb[i + 1] = ClampTrunc(rgb[i + 1] + dv);
                        rgb[i + 2] = ClampTrunc(rgb[i + 2] + dv);
                    }
                }
            }
        }
    }

    private static byte ClampTrunc(double v) =>
        (byte)Math.Clamp((int)v, 0, 255);

    /// <summary>RGB24 フレームから復号する。戻り値は (ビット列, スコア)。</summary>
    public static (int[] Bits, double[] Score) DecodeFrame(
        ReadOnlySpan<byte> rgb, int width, int height)
    {
        int s = BlockSize(width, height);
        var (mean, _, rows, cols) = Grid(rgb, width, height, s, needStd: false);
        var pairs = Slots(rows, cols);
        int[] perm = NumpyPermutation.Permutation(pairs.Count);
        var score = new double[NBits];
        for (int k = 0; k < pairs.Count; k++)
        {
            var (r1, c1, r2, c2) = pairs[k];
            score[perm[k] % NBits] += mean[r1 * cols + c1] - mean[r2 * cols + c2];
        }
        var bits = new int[NBits];
        for (int i = 0; i < NBits; i++) bits[i] = score[i] > 0 ? 1 : 0;
        return (bits, score);
    }
}
