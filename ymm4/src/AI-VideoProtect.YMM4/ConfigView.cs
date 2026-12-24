using System.Windows;
using System.Windows.Controls;

namespace AIVideoProtect.YMM4;

/// <summary>
/// 出力設定画面（GetVideoConfigView で返す WPF UserControl、コードのみで構築）。
/// 設定は強度のみ（＋動作に必要な ffmpeg パス等の技術設定）。
/// 変更のたびにプラグインフォルダの JSON へ保存する。
/// </summary>
internal sealed class ConfigView : UserControl
{
    private readonly ProtectSettings _settings = SettingsStore.Load();

    public ConfigView(string projectName, int lengthFrames)
    {
        var panel = new StackPanel { Margin = new Thickness(12) };

        panel.Children.Add(new TextBlock
        {
            Text = "AI-VideoProtect（AI学習妨害）",
            FontSize = 16, FontWeight = FontWeights.Bold,
            Margin = new Thickness(0, 0, 0, 4),
        });
        panel.Children.Add(new TextBlock
        {
            Text = $"プロジェクト: {projectName} / {lengthFrames} フレーム\n" +
                   "不可視の妨害摂動とAI学習禁止メタデータだけを入れます（宣言カードは付けません。尺も変わりません）。" +
                   "短辺720px上限・拡大なし、30/60fps、H.264 + AAC 128kbps で出力します。",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 12),
        });

        var strength = new ComboBox { Width = 220, HorizontalAlignment = HorizontalAlignment.Left };
        strength.Items.Add(new ComboBoxItem { Content = "弱 (weak)", Tag = "weak" });
        strength.Items.Add(new ComboBoxItem { Content = "標準 (normal)", Tag = "normal" });
        strength.Items.Add(new ComboBoxItem { Content = "強 (strong)", Tag = "strong" });
        strength.SelectedIndex = _settings.Strength switch
        { "weak" => 0, "strong" => 2, _ => 1 };
        strength.SelectionChanged += (_, _) =>
        {
            _settings.Strength = (string)((ComboBoxItem)strength.SelectedItem).Tag;
            Save();
        };
        AddRow(panel, "強度", strength);

        AddRow(panel, "ffmpeg.exe のパス（空欄=自動検出）",
            TextBox(_settings.FfmpegPath, v => _settings.FfmpegPath = v.Trim()));

        var pix = new ComboBox { Width = 220, HorizontalAlignment = HorizontalAlignment.Left };
        foreach (string f in new[] { "bgra", "rgba", "bgr24", "rgb24" })
            pix.Items.Add(f);
        pix.SelectedItem = _settings.PixelFormat;
        if (pix.SelectedIndex < 0) pix.SelectedIndex = 0;
        pix.SelectionChanged += (_, _) =>
        {
            _settings.PixelFormat = (string)pix.SelectedItem;
            Save();
        };
        AddRow(panel, "入力ピクセル形式（色が入れ替わる場合に変更）", pix);

        AddRow(panel, "音声サンプリングレート (Hz)",
            TextBox(_settings.AudioSampleRate.ToString(), v =>
            {
                if (int.TryParse(v, out int hz) && hz > 0)
                    _settings.AudioSampleRate = hz;
            }));

        panel.Children.Add(new TextBlock
        {
            Text = "※ AI学習を確実に止めるものではありません。" +
                   "学習データとしての利用を妨げるための摂動であり、効果は保証されません。",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 12, 0, 0),
        });

        Content = new ScrollViewer { Content = panel };
    }

    private TextBox TextBox(string initial, Action<string> onChange)
    {
        var tb = new TextBox
        {
            Text = initial, Width = 360,
            HorizontalAlignment = HorizontalAlignment.Left,
        };
        tb.TextChanged += (_, _) => { onChange(tb.Text); Save(); };
        return tb;
    }

    private static void AddRow(Panel panel, string label, UIElement control)
    {
        panel.Children.Add(new TextBlock
        {
            Text = label, Margin = new Thickness(0, 6, 0, 2),
        });
        panel.Children.Add(control);
    }

    private void Save() => SettingsStore.Save(_settings);
}
