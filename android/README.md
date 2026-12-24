# AI-VideoProtect Android版

強度別の不可視AI学習妨害処理＋メタデータ付与だけを行うAndroidアプリ。
宣言カード・QRコード・可視テキストは付けず、尺・音声タイミングは入力どおり。
`MediaExtractor` / `MediaCodec` / `MediaMuxer` の標準APIのみ（AndroidX・外部依存なし）。

> これはAI学習を止めることを保証するものではありません。
> 学習データとしての利用を妨げるための不可視の輝度摂動＋メタデータ宣言です。

## 強度

| 強度 | 目標輝度差D | 最大シフト | 目安 |
|---|---|---|---|
| 弱い `weak` | 6 | 4.5 | 画質影響小・妨害弱 |
| 標準 `normal`（既定） | 8 | 5.5 | バランス |
| 強い `strong` | 10 | 7 | 妨害強・平坦部で目立つ場合あり |

方式: 20pxブロック（短辺360px未満は10px）隣接ペアの平均輝度差を目標値±Dへ寄せる
適応強度（平坦部は弱く）。妨害パターンは固定シード
（`sha256("ai-videoprotect|default")` 先頭32bit、Web版と同一）。
ビット割当は `app/src/main/assets/perm-tables.txt`
（numpy `default_rng(7).permutation(N)%32` 事前計算、Web版 `perm-tables.js` と同一）。
テーブル外のスロット数では決定的シャッフルにフォールバックし他版復号と互換にならないが、
妨害自体は有効。互換でない場合は画面に警告表示。

## 出力仕様（全プラットフォーム共通）

- 解像度: **720p（短辺720）**。1080p等は短辺720へ縮小（アスペクト維持、偶数へ切り捨て）。
  **720pより小さい動画は拡大せず元の解像度のまま**（例: 480x854 → 480x854）。
- fps: **30 / 60 のみ**（入力fps>30なら60、それ以外30）。フレーム複製/間引きで変換。
- 映像: H.264 (AVC) VBR。音声: **AAC-LC 128kbps固定**（音声なし入力でも無音AACを付ける）。
  尺は入力どおり（遅延・無音追加なし）。
- メタデータ（MP4 `moov/udta/meta` の mdta keys/ilst へ後付け）:
  - `ai_training=prohibited`
  - `comment` / `description` = `Do not use this video for AI training. / AI学習利用禁止`
  - `ai_video_protect=1`
  - `ai_video_protect_strength=weak|normal|strong`

  MediaMuxerにはカスタムメタデータAPIが無いため `Mp4Metadata.kt` がMP4へ直接書き込む。
  既存udta/metaがある場合はマージし（hdlrを `mdta` へ書き換え）、moovがmdatより
  前にある場合はstco/co64オフセットを補正する。書き込みに失敗した場合は
  メタデータなしで出力し、画面にその旨を表示する（黙って成功扱いにしない）。

## 構成

```
android/
  settings.gradle.kts / build.gradle.kts   (AGP 8.5.2 / Kotlin 2.0.20)
  app/
    build.gradle.kts                       (minSdk 28 / compileSdk・targetSdk 34)
    src/main/
      AndroidManifest.xml
      assets/perm-tables.txt
      java/jp/ykr3/frameprotect/
        MainActivity.kt       UI（動画選択・強度・進捗・保存）
        Transcoder.kt         MediaCodecトランスコード本体
        FrameProtectCore.kt   妨害パターン中核
        Mp4Metadata.kt        MP4メタデータ後付け（純粋バイト操作）
    src/test/.../CoreTest.kt  強度別埋め込み/復号・出力寸法・メタデータのユニットテスト
```

## ビルド手順

JDK 17 と Android SDK（platform 34 / build-tools 34）が要る。

```bash
cd android
gradle :app:assembleDebug        # APK: app/build/outputs/apk/debug/app-debug.apk
gradle :app:testDebugUnitTest    # ユニットテスト
```

Android Studioで `android/` を開いてもよい。署名はデバッグ鍵（サイドロード用）。
リリース配布時は正式な署名鍵で `assembleRelease` すること。

2026-12-25検証: この環境ではGradleデーモンが起動できないため、
Kotlinコンパイラ＋aapt2/d8/zipalign/apksignerの手動ビルドで
`AI-VideoProtect-debug.apk`（672KB、versionCode 2 / 0.3.0、デバッグ署名）を構築し
署名検証まで確認。実機インストール・処理は未確認。

## 制限

- コーデック依存: 入力は端末のMediaCodecデコーダが対応する形式のみ。
  出力H.264エンコーダの品質・上限解像度も端末依存。
- フレーム処理はYUV→RGB→YUVをCPUで行うため、長尺・高fps動画は時間がかかる。
  音声PCMはメモリ上に全量保持するため、長尺ではメモリ使用量に注意（数分程度を想定）。
- 回転メタデータは焼き込む。HDR・10bit入力は8bit SDRへ落ちる。
- 音声は最大48kHz・2chへ変換（線形補間）。5.1ch等はステレオ化。
  サンプルレート/チャンネルは入力依存（Web版のような44.1kHzステレオ正規化はしない）。
- 可変フレームレート入力はPTS基準で30/60fpsへ整形する。
- メタデータは投稿先プラットフォームの再エンコードで剥がされる場合がある。
