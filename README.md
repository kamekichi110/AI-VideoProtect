# AI-VideoProtect

動画に**強度別の不可視AI学習妨害処理**をかけるツール群です。宣言カードやQRコードは付けません。やることは2つだけです。

1. 全フレームへの不可視摂動（弱 / 標準 / 強）
2. AI学習禁止メタデータの付与

> 正直な限界: これはAI学習を技術的に止めることを保証するものではありません。学習データとしての利用を妨げる摂動と、禁止の意思表示メタデータを組み合わせたものです。プラットフォーム側の再エンコードでメタデータは剥がされることがあります。

## 対応環境

| 環境 | 場所 | 形式 |
|---|---|---|
| Android | [`android/`](android/) | APK（JDK / Kotlin + MediaCodec、minSdk 28） |
| Web（Apple WebKit / Safari含む） | [`web/`](web/) | ブラウザ内処理（ffmpeg.wasm、アップロードなし） |
| Windows | [`windows-cpp/`](windows-cpp/) | C++ GUI + CLI（ffmpeg利用） |
| YMM4 | [`ymm4/`](ymm4/) | ゆっくりMovieMaker4 動画出力プラグイン（ffmpeg利用） |

## 共通仕様

詳細は [`core/SPEC.md`](core/SPEC.md)。

- 強度: 弱（D=6.0 / 最大シフト4.5）・標準（D=8.0 / 5.5）・強（D=10.0 / 7.0）
- 出力: 短辺720上限（拡大なし・偶数寸法）、30fps / 60fpsのみ、H.264 + AAC-LC 44.1kHzステレオ128kbps固定、尺は入力どおり
- メタデータ: `ai_training=prohibited`、`comment` / `description`（AI学習利用禁止文）、`ai_video_protect=1`、`ai_video_protect_strength=weak|normal|strong`
- Safari系で多発する音声エンコーダー欠落対策をWeb版に実装（エンコーダー事前確認、WAV経由優先、出力検証と自動再試行、黙って無音化しない）

## ライセンス

本体はMIT（[`LICENSE`](LICENSE)）。同梱・利用するffmpeg（libx264含む）はGPLのため、配布時は各READMEの注意書きを確認してください。
