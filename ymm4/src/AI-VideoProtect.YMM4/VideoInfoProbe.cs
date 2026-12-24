using System.Reflection;
using YukkuriMovieMaker.Commons;

namespace AIVideoProtect.YMM4;

/// <summary>
/// VideoInfo から解像度と FPS を取り出す。
///
/// FPS プロパティ（int）は公式サンプルで確認済み
/// （desc.VideoInfo.FPS）。一方、解像度メンバーの名前は一次資料で
/// 確認できなかったため、コンパイル時に決め打ちせずリフレクションで
/// 候補（Width/Height、ScreenSize、Size）を順に探す。見つからない場合は
/// 実際のプロパティ一覧を添えてエラーにし、黙って誤った寸法で出力しない。
/// 詳細は RESEARCH.md。
/// </summary>
public static class VideoInfoProbe
{
    public static (int Width, int Height, int Fps) Probe(VideoInfo info)
    {
        int fps = info.FPS;
        if (fps <= 0)
            throw new InvalidOperationException($"VideoInfo.FPS が不正です: {fps}");

        Type t = info.GetType();

        // 候補1: Width / Height（int）
        if (TryGetInt(t, info, "Width", out int w) &&
            TryGetInt(t, info, "Height", out int h) && w > 0 && h > 0)
            return (w, h, fps);

        // 候補2: ScreenSize / Size（Width・Height を持つ構造体）
        foreach (string name in new[] { "ScreenSize", "Size" })
        {
            object? size = t.GetProperty(name)?.GetValue(info);
            if (size is null) continue;
            Type st = size.GetType();
            if (TryGetInt(st, size, "Width", out w) &&
                TryGetInt(st, size, "Height", out h) && w > 0 && h > 0)
                return (w, h, fps);
        }

        string members = string.Join(", ",
            t.GetProperties(BindingFlags.Public | BindingFlags.Instance)
             .Select(p => $"{p.PropertyType.Name} {p.Name}"));
        throw new InvalidOperationException(
            "VideoInfo から解像度を取得できませんでした。" +
            $"公開プロパティ: {members}\n" +
            "この一覧を添えて開発者へ報告してください（RESEARCH.md の未確認事項）。");
    }

    private static bool TryGetInt(Type t, object obj, string name, out int value)
    {
        value = 0;
        object? v = t.GetProperty(name)?.GetValue(obj);
        switch (v)
        {
            case int i: value = i; return true;
            case long l when l is > 0 and <= int.MaxValue: value = (int)l; return true;
            case double d when d > 0: value = (int)Math.Round(d); return true;
            default: return false;
        }
    }
}
