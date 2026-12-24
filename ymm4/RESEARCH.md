# YMM4 プラグイン API 調査記録

調査日: 2026-12-25。API 名は推測で作らず、以下で確認できたものだけを使っている。

## 一次資料

1. 公式「プラグインを作成する」（饅頭遣いのおもちゃ箱）
   https://manjubox.net/ymm4/faq/plugin/how_to_make/
   - .NET 10 のクラスライブラリ、`TargetFramework` は
     `net10.0-windows10.0.19041.0`、`<UseWPF>true</UseWPF>`
   - 参照は YMM4 フォルダ内の `YukkuriMovieMaker.Plugin.dll` と
     `YukkuriMovieMaker.Controls.dll`
   - `.ymme` は「プラグインを zip で圧縮し、拡張子を .ymme に変更」するだけ
   - プラグイン種類（トピック）: 音声/映像/画像読み込み、立ち絵、
     **動画出力（ymm4-video-writer）**、音声/映像エフェクト、音声合成、
     AIテキスト補完 など

2. 公式サンプル集 manju-summoner/YukkuriMovieMaker4PluginSamples
   https://github.com/manju-summoner/YukkuriMovieMaker4PluginSamples
   （master、2026-12-25 時点でテキスト閲覧のみ確認。実行・ビルドはしていない）
   - YMM v4.47.0.0 で .NET 10 へ移行（README 明記）
   - ビルド後 `YMM4フォルダ\user\plugin\` へ DLL がコピーされ、
     `設定→プラグイン→プラグイン一覧` に表示される
   - `Directory.Build.props` の `$(YMM4DirPath)` で参照先を指定し、
     PostBuild でプラグインフォルダへコピーする方式
   - プラグイン種類一覧: エフェクト（音声/映像）、ファイル読み込み
     （音声/映像/画像/立ち絵）、**ファイル書き出し**、波形、図形、
     テキスト補完、場面切り替え、音声合成、その他（多言語/エディタ）
   - **ツールプラグイン（IToolPlugin）のサンプルは公式サンプル集に無い**

3. 公式サンプル `FileWriter/SampleVideoFileWriterPlugin.cs` /
   `SampleVideoFileWriter.cs`（同リポジトリ内）
   - `IVideoFileWriterPlugin`（`YukkuriMovieMaker.Plugin.FileWriter`）のメンバー:
     `Name`、`OutputPathMode`（`VideoFileWriterOutputPath.File` 等）、
     `CreateVideoFileWriter(string path, VideoInfo videoInfo)`、
     `GetFileExtention()`（綴りは公式のまま）、
     `GetVideoConfigView(string projectName, VideoInfo videoInfo, int length)`
     → `System.Windows.UIElement`、`NeedDownloadResources()`、
     `DownloadResources(ProgressMessage, CancellationToken)`
   - `IVideoFileWriter` のメンバー:
     `SupportedStreams`（`VideoFileWriterSupportedStreams.Audio | Video`）、
     `WriteAudio(float[] samples)`、`WriteVideo(byte[] frame)`、`Dispose()`
   - `VideoInfo.FPS`（int）はサンプル複数箇所で確認
     （例: `desc.VideoInfo.FPS`）

## 二次資料（参考。設計の根拠にはしていない）

- YMM API Docs（非公式の生成ドキュメント）
  https://ymm-api-docs.vercel.app/reference/yukkuri-movie-maker/plugin/file-writer/i-video-file-writer-plugin
  `IVideoFileWriterPlugin : IPlugin`、新しい `IVideoFileWriter2/3`
  （Direct2D ビットマップ）もある旨。公式サンプルは無印のみのため無印を採用。
- いぬいぬ「YMM4の音声合成プラグインのつくりかた」
  https://zenn.dev/inuinu/articles/how2build-ymm4-synthesis-plugin
  公式ページ・サンプル集への入口として確認。
- いぬいぬ「YMM4 Plugin 制作メモ」
  https://zenn.dev/inuinu/scraps/287c1d83e7f67c
  `IToolPlugin` でツールメニューから呼べるツールが作れる旨。
  ただし公式サンプルに無く、メンバー構成を一次資料で確認できなかった。

## 設計判断: 動画出力プラグイン方式（a）を採用

- 公式サンプルで全メンバーを確認できたのは動画出力プラグイン
  （`IVideoFileWriterPlugin`）のみ。フレーム（byte[]）と音声（float[]）を
  直接受け取れるため、FFmpeg へパイプして摂動を入れる用途にそのまま合う。
- ツールプラグインで書き出し済み MP4 を後処理する方式（b）は、
  `IToolPlugin` の正確なメンバーを一次資料で確認できず、API 名の推測が
  必要になるため採用しなかった。
- 映像エフェクト方式は Direct2D シェーダー前提で、FFmpeg パイプや
  ブロック単位の摂動には不向きなため不採用。

## 未確認事項（実機で要確認）

1. `WriteVideo(byte[])` のピクセル形式（BGRA と仮定。設定で
   rgba/bgr24/rgb24 に変更可能。フレーム長が想定と違う場合は
   数値を添えてエラーになる）
2. `WriteAudio(float[])` のサンプリングレートとチャンネル数
   （48000Hz ステレオ・インターリーブと仮定。設定で変更可能）
3. `VideoInfo` の解像度メンバー名（FPS のみ確認済み。解像度は
   リフレクションで Width/Height・ScreenSize・Size を探し、
   見つからなければ公開プロパティ一覧を添えてエラーにする）
4. `ProgressMessage` の名前空間（公式サンプルの using 3件をそのまま記載）
5. キャンセル時の挙動（Dispose が呼ばれる前提。進捗通知 API は
   サンプルに無いため、YMM4 本体の出力進捗表示に任せる）
6. YMM4 本体の .NET バージョン（公式は .NET 10。一部プラグインの
   README には v4.58 系で .NET 11 との記載もあり、本体更新時は
   csproj の TargetFramework 追随が必要）
7. 実際の YMM4 での読み込み・出力（この環境に YMM4 / dotnet が無く未実施）

## 設定の保存について

公式サンプルには `SettingsBase<T>`（`YukkuriMovieMaker.Plugin`）の例があるが、
`SettingsCategory` の全値（動画出力用カテゴリの有無）を確認できなかったため、
設定はプラグイン DLL の隣の JSON ファイルに保存する自己完結方式にした。
