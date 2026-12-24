# AI-VideoProtect — YMM4 プラグイン

ゆっくりMovieMaker4（YMM4）の**動画出力プラグイン**です。
出力時に FFmpeg 経由で、強度別の**不可視のAI学習妨害摂動**と
**AI学習禁止メタデータ**だけを入れます。
宣言カード・QRコード等は付けません。尺も変わりません。

置き場所: https://github.com/kamekichi110/AI-VideoProtect の `ymm4/`

## 処理内容

- 摂動: 20pxブロック（短辺360px未満は10px）の隣接ペア平均輝度差を
  目標値 ±D に寄せる適応強度処理。パターンは内部固定（設定なし）
  - 弱 (weak): D=6.0 / 最大シフト4.5
  - 標準 (normal): D=8.0 / 最大シフト5.5
  - 強 (strong): D=10.0 / 最大シフト7.0
- メタデータ（FFmpeg `-movflags +use_metadata_tags`）:
  - `ai_training=prohibited`
  - `comment` / `description` = `Do not use this video for AI training. / AI学習利用禁止`
  - `ai_video_protect=1`
  - `ai_video_protect_strength=weak|normal|strong`
- 出力仕様: 短辺720px上限（拡大なし）、30/60fps、H.264 CRF18 yuv420p、
  AAC 128kbps。音声が来なかった場合も無音AACトラックを付けログに残す
  （音声を黙って落とさない）

## 正直な限界

- **AI学習を確実に止めるものではありません。** 学習データとしての利用を
  妨げるための摂動であり、効果は保証されません。強い圧縮・リサイズ・
  再撮影等で弱まりますし、メタデータは容易に除去できます。
- 強度を上げるほど画質への影響（ブロック境界の明暗差）が見えやすくなります。
- 小さい解像度（640x360等）では摂動パターンの保持が弱くなります
  （検証では 29/32 ビット一致。720p では 32/32）。

## 使い方

1. ffmpeg.exe を用意する（プラグインフォルダに置くか、PATH に追加するか、
   出力設定画面でパスを指定）
2. プラグインをインストールする（`.ymme` をダブルクリック、または
   DLL を `YMM4フォルダ\user\plugin\AI-VideoProtect\` へ配置）
3. YMM4 の動画出力で出力形式「AI-VideoProtect（AI学習妨害）」を選ぶ
4. 設定画面で強度（弱/標準/強）を選んで出力する

設定はプラグイン DLL の隣の `ai-videoprotect-settings.json` に保存されます。
ログは同じ場所の `ai-videoprotect.log` です。

## ビルド

前提: .NET 10 SDK、YMM4 本体（参照用 DLL。**同梱・再配布はしません**）

```powershell
$env:YMM4_PATH = "C:\YMM4\"   # 末尾の \ 必須
.\build.ps1                   # ビルドして user\plugin へ配置
.\package-ymme.ps1            # dist\AI-VideoProtect.YMM4.ymme を作成
# ffmpeg 同梱版: .\package-ymme.ps1 -FfmpegPath C:\ffmpeg\bin\ffmpeg.exe
#   （配布時は FFmpeg のライセンス表記を必ず添えること）
```

## 構成

```
ymm4/
  README.md / RESEARCH.md     # 本書 / API調査記録（出典・未確認事項）
  build.ps1 / package-ymme.ps1
  src/AI-VideoProtect.YMM4/
    AIVideoProtectPlugin.cs   # IVideoFileWriterPlugin（公式サンプル準拠）
    ProtectVideoFileWriter.cs # FFmpeg 3段パイプライン本体
    ConfigView.cs             # 出力設定画面（強度など）
    Settings.cs               # 設定JSON保存
    FfmpegLocator.cs          # ffmpeg 解決（設定→プラグインフォルダ→PATH）
    VideoInfoProbe.cs         # VideoInfo 解像度/FPS 取得
    Core/                     # 摂動コア（windows版からコピー、Python版と互換）
  tests/test_pipeline.py      # FFmpegパイプライン再現検証
```

## 検証状況

- `tests/test_pipeline.py`: YMM4/dotnet 無しで、C#版と同じ FFmpeg
  構成を合成データ（1920x1080 BGRA + 48kHzステレオ音声）で再現。
  強度3種とも 1280x720 / H.264 / AAC / 尺2.0秒維持 / メタデータ5件 /
  摂動パターン復号 32/32 を確認。640x360 入力は拡大なし・29/32。
- **未確認**: 実際の YMM4 での読み込み・出力、C# のコンパイル
  （開発環境に YMM4 / dotnet が無いため）。フレームのピクセル形式や
  音声レート等の仮定は RESEARCH.md の「未確認事項」を参照。
  実機で色が入れ替わる場合は設定画面のピクセル形式を変更してください。

## ライセンス

MIT（リポジトリの LICENSE 参照）。FFmpeg は別途そのライセンスに従います。
YMM4 本体の DLL は含みません。
