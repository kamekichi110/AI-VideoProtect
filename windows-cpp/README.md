# AI-VideoProtect（Windows C++版）

動画に**強度別の不可視のAI学習妨害処理**だけを行う、Windows向けC++17実装です。
宣言カードやQRコードは付けません。やることは次の2つだけです。

1. 全フレームへ、目に見えにくい輝度摂動パターンを埋め込む
2. 禁止メタデータを付ける（`ai_training=prohibited` など）

尺は変わりません（冒頭・末尾へのカード追加なし、音声の遅延なし）。

**これはAI学習を技術的に止めるものではありません。**
学習パイプラインが宣言やメタデータを尊重する保証はなく、摂動も
「学習を妨害する可能性を上げる」程度のものです。限界は後述します。

## 仕組み

- 20pxブロック（短辺360px未満は10px）の隣接ペア（横・縦）の
  平均輝度差を、目標値 ±D へ寄せます。平坦な部分では弱くする
  適応強度で、見た目の変化を抑えます。
- パターンは32bit固定です（作成者名などの個人化はしません）。
  ビット列は `sha256("ai-videoprotect|default")` の先頭32bit
  （ID: `e8b3cb27`）で、他実装でも同じパターンを再現・検証できます。
- スロットへのビット割当は NumPy `default_rng(7).permutation(n)` と
  ビット単位で互換です（SeedSequence + PCG64 をC++で再現。
  `--selftest` で照合値を検証します）。参照実装（Python版）と
  復号互換です。

### 強度

| 強度 | 目標差D | 最大シフト | 向き |
|---|---|---|---|
| weak（弱） | 6 | 4.5 | 画質優先 |
| normal（標準・既定） | 8 | 5.5 | 推奨 |
| strong（強） | 10 | 7.0 | 耐性優先（平坦部で格子状の明暗が見える場合あり） |

## 出力仕様

| 項目 | 仕様 |
|---|---|
| 解像度 | 短辺720px上限、アスペクト維持。**小さい動画は拡大しない**（例: 1920x1080→1280x720、1080x1920→720x1280、640x360→640x360）。yuv420pのため両辺偶数 |
| fps | 30 / 60 のみ（入力 > 30fps なら60、それ以外は30） |
| 映像 | H.264（libx264、CRF18、yuv420p） |
| 音声 | AAC-LC 44.1kHz ステレオ 128kbps に明示正規化。入力に音声がなければ無音AACトラックを追加（常に出力に音声トラックがある） |
| 尺 | 入力と同じ（カード追加・音声遅延なし） |
| メタデータ | `comment` / `description` = `Do not use this video for AI training. / AI学習利用禁止`、`ai_training=prohibited`、`ai_video_protect=1`、`ai_video_protect_strength=weak\|normal\|strong`（`-movflags +use_metadata_tags`）。入力側の既存メタデータは引き継がない |

回転メタデータ付き動画（スマホ撮影等）は表示向きに合わせて処理します。

## 使い方

### GUI

`AI-VideoProtect.exe` を起動し、動画をドラッグ＆ドロップするか
「入力動画」を選択、強度（弱／標準／強）を選んで「処理開始」。
出力は既定で `元ファイル名_protected.mp4`（元ファイルは上書きしません）。

### CLI

```bat
aivideoprotect.exe input.mp4 output.mp4
aivideoprotect.exe input.mp4 output.mp4 --strength strong
aivideoprotect.exe --selftest
```

スクリプトからはコンソール版 `aivideoprotect.exe` を使ってください
（GUI版 `AI-VideoProtect.exe` も引数を受け付けますが、GUIサブシステムの
ためシェルが終了を待ちません）。

## ffmpeg の入手と配置

本ツールは ffmpeg / ffprobe を**別プロセスとして実行**します（リンクしません）。
同梱されていない場合は、次のいずれかで用意してください。

- exe の隣に `ffmpeg\ffmpeg.exe` と `ffmpeg\ffprobe.exe` を置く（推奨）
- `vendor\ffmpeg\` に置く、または exe と同じフォルダに置く
- PATH の通った場所にインストールする
- 環境変数 `AIVIDEOPROTECT_FFMPEG_DIR` でフォルダを指定する

解決順: 環境変数 → `ffmpeg\` → `vendor\ffmpeg\` → exe隣 → PATH。

入手先の例: [BtbN/FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds) の
Windows x64 **GPLビルド**（`ffmpeg-master-latest-win64-gpl.zip` 等）。
H.264エンコードに libx264 を使うため、LGPLビルドでは足りません。
nonfreeビルドは再配布できないので使わないでください。

### ライセンス

- AI-VideoProtect 本体のコードは MIT ライセンスです（リポジトリルートの LICENSE）。
- 同梱する ffmpeg バイナリは libx264 等のGPLライブラリを含むため
  **GPL（v3）として配布**されます。同梱して配布する場合は次を必ず含めてください。
  - ffmpeg 同梱物の `LICENSE.txt` 等（消さないこと）
  - 取得元URLとSHA256を記録したファイル（例: `FFMPEG-BUILD-INFO.txt`。
    リリース時は取得ビルドを日付付きURLで固定すること）
  - 対応ソースへの案内: FFmpeg <https://ffmpeg.org/download.html>、
    ビルドスクリプト <https://github.com/BtbN/FFmpeg-Builds>
- 本体は ffmpeg を別プロセス実行するだけでリンクしていないため、
  同梱 ffmpeg の GPL が本体コードのライセンスを直ちに決めるものでは
  ありませんが、配布物全体としては上記の表記・案内を維持してください。

## ビルド方法（Windows）

前提: Visual Studio 2022（C++ワークロード）+ CMake 3.20+

```bat
build-windows.bat
```

`dist\AI-VideoProtect.exe`（GUI）と `dist\aivideoprotect.exe`（CLI）が
でき、最後に `--selftest` が走ります。CRTは静的リンクするので
VC++再頒布可能パッケージは不要です。署名なしのため初回起動時に
SmartScreen警告が出る場合があります（「詳細情報」→「実行」）。

手動でやる場合:

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
build\Release\aivideoprotect.exe --selftest
```

Linuxでも同じソースがCLIとしてビルドできます（GUIとWin32プロセス層を
除く同一コードパスの検証用）:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/aivideoprotect --selftest
```

## 検証結果（開発環境 Linux、g++ 13.3 / CMake 3.28 / ffmpeg 9.1）

- `--selftest` 全項目合格: SHA-256既知ベクトル、NumPy
  SeedSequence/PCG64/permutation照合値（permutation(20)、
  permutation(2304)先頭、permutation(50000)の全単射）、出力仕様、
  強度パラメータ、合成フレーム埋め込み→復号
  （720x1280 / 1280x720 / 640x360 / 320x240 × 弱・標準・強すべて32/32）。
- 埋め込み結果は参照Python実装と最大1階調差（浮動小数の丸め差のみ）。
- 合成動画（testsrc2）実処理:
  - 1080x1920/60fps/音声なし → 720x1280/60fps、無音AAC追加、尺1.5秒維持。
    弱・標準・強とも、出力フレームをPython版で復号して **32/32**。
    標準はさらに CRF28再エンコード＋0.75倍リサイズ→原寸復元後も32/32。
  - 1920x1080/30fps/48kHzモノラル音声 → 1280x720/30fps、
    AAC-LC 44.1kHzステレオへ正規化、尺2.0秒維持、メタデータ全項目を
    ffprobeで確認（強度別に `ai_video_protect_strength` も一致）。
  - 640x360/24fps → 640x360/30fps（拡大なし）。
- 未確認: Windows実機でのMSVCビルド・GUI操作・同梱ffmpegのパス解決・
  SmartScreenの出方・回転メタデータ付き実ファイルでの向き判定。
  `build-windows.bat` をWindows実機（またはCI）で実行して確認してください。

## 限界（正直な報告）

- **AI学習を技術的に止めるものではありません。** メタデータは
  プラットフォームで剥がされることが多く、宣言を読んで止まる
  門番は学習パイプラインにいません。
- 摂動パターンの復号は素材依存です。大きな平坦色面など、ブロック間の
  本来の輝度差が大きい素材では、シフト上限のためパターンが十分に
  形成されない場合があります（横長testsrc2を1080pから縮小した素材では
  単フレーム復号が標準で24/32程度でした。参照Python実装でも同一結果で、
  方式自体の限界です）。縦長720x1280素材では弱でも32/32でした。
- クロップ・左右反転・回転されるとブロック格子の同期が崩れ、復号できません。
- 平坦な画面では薄い格子状の明暗が見えることがあります（特に strong）。
  画質優先なら weak を使ってください。
- 出力は再エンコード（CRF18）されるため、元動画とは画質・容量が変わります。

## 構成

```
windows-cpp/
├─ README.md
├─ CMakeLists.txt
├─ build-windows.bat
└─ src/
   ├─ core.hpp/.cpp              摂動の埋め込み・復号、強度、出力仕様
   ├─ numpy_permutation.hpp/.cpp NumPy default_rng(7).permutation 再現
   ├─ sha256.hpp/.cpp            固定パターン生成用SHA-256（依存なし）
   ├─ process.hpp/.cpp           ffmpeg子プロセス（Win32/POSIX、パイプ）
   ├─ ffmpeg_runner.hpp/.cpp     ffprobe判定→デコード→埋め込み→エンコード
   ├─ selftest.hpp/.cpp          --selftest（照合値検証）
   ├─ main.cpp                   GUI/CLI入口
   └─ gui_win32.hpp/.cpp         Win32 GUI（強度ラジオ・進捗・キャンセル）
```
