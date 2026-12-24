# AI-VideoProtect Web版

動画をアップロードせずブラウザ内だけで、強度別の不可視AI学習妨害処理を行う。
宣言カード・QRコード・可視テキストは付けず、尺・音声タイミングは入力どおり。
ffmpeg.wasm版はメタデータも付与する。

> これはAI学習を止めることを保証するものではありません。
> 学習データとしての利用を妨げるための不可視の輝度摂動＋メタデータ宣言です。

| 版 | ファイル | 出力 | メタデータ | 備考 |
|---|---|---|---|---|
| ffmpeg.wasm版 | `ffmpeg.html` + `ffmpeg-app.js` | **MP4**（H.264+AAC） | あり | 初回コア約31MB。Safari系の本命 |
| Canvas版 | `index.html` | WebM（SafariはMP4の場合あり） | **なし**（MediaRecorder仕様） | 実時間再生方式。軽い |

## 強度

| 強度 | 目標輝度差D | 最大シフト | 目安 |
|---|---|---|---|
| 弱い `weak` | 6 | 4.5 | 画質影響小・妨害弱 |
| 標準 `normal`（既定） | 8 | 5.5 | バランス |
| 強い `strong` | 10 | 7 | 妨害強・平坦部で目立つ場合あり |

方式: 20pxブロック（短辺360px未満は10px）隣接ペアの平均輝度差を目標値±Dへ寄せる
適応強度（平坦部は弱く）。妨害パターンは固定シード
（`sha256("ai-videoprotect|default")` 先頭32bit、Android版と同一）。
ビット割当は `perm-tables.js` の事前計算テーブル
（numpy `default_rng(7).permutation(N)%32`、生成: `tools/gen_perm_tables.py`）。
テーブル外解像度では決定的シャッフルにフォールバックし他版復号と非互換になるが
妨害自体は有効（画面ログに警告）。

## 出力仕様

- 解像度: **720p（短辺720）**へ縮小のみ・無拡大、偶数へ切り捨て。
- fps: **30 / 60 のみ**（入力>30なら60、それ以外30）。
  Canvas版は実時間再生のため30fps固定で、コーデックもブラウザ任せ。
- 映像 H.264 + 音声 **AAC-LC 44.1kHz/ステレオ/128kbps**（ffmpeg.wasm版）。
- メタデータ（ffmpeg.wasm版のみ、`-movflags +use_metadata_tags`）:
  `ai_training=prohibited`、
  `comment`/`description`=`Do not use this video for AI training. / AI学習利用禁止`、
  `ai_video_protect=1`、`ai_video_protect_strength=weak|normal|strong`。
  Canvas版はMediaRecorderにメタデータAPIが無いため付けられない。
- ダウンロード名: `<元名>_protected_<強度>.mp4`（iOS Safariは名前を無視する場合あり）。

## Safari/WebKitの音声エンコーダー欠落対策（必須対応）

Safari系（iOS上の他ブラウザも中身はWebKit）では、音声エンコーダーが無い・
入力形式（48kHz/モノラル/空間音声/Opus等）依存で音声トラックが消える・
無音化する事例が多い。黙って無音出力しないことを原則に対策している。

### ffmpeg.wasm版
1. **preflight**: コア読込直後に `ffmpeg -encoders` で `libx264` と `aac` の
   有無を確認し、無ければ長い処理に入る前に中止して理由と代替手段を表示する。
2. **WebKitではWAV優先**: 入力音声を先にPCM WAV（44.1kHz/ステレオ）へ
   正規化抽出してから最終muxでAAC化する経路を第一にする
   （非WebKitは直接AAC変換が第一）。入力が元々無音かも `volumedetect` で判定し、
   その場合は無音出力を正常として扱う。
3. **出力検証と再試行**: 各試行後に出力を再probeし、音声トラック有無と
   `volumedetect` 平均音量を検証する。欠落/無音なら
   直接変換 → WAV経由 → `aformat`固定チェーンで再抽出、の順に自動再試行する。
4. **無音は明示確認後のみ**: 全経路失敗時は確認ダイアログで了承した場合だけ
   無音AACトラックで出力し、画面・ダウンロードボタンに「⚠️無音」と表示する。
   キャンセルした場合はダウンロードを提供しない。

### Canvas版
- Safariは `HTMLMediaElement.captureStream` 非対応のため、WebAudio
  （`createMediaElementSource` → `MediaStreamDestination`、スピーカーはgain=0、
  ユーザージェスチャ内で `AudioContext.resume()`、sampleRateをログ表示）で音声を分岐する。
- `isTypeSupported('video/mp4')` がtrueでも音声が無い場合があるため、
  候補MIMEで短いダミー録画をして実際にデータが出る候補を選ぶ。
- 音声トラックの `ended`/`mute` を監視し、録画後はblobを読み戻して
  尺と音声有無（`audioTracks` / `webkitAudioDecodedByteCount`）を可能な範囲で検証する。
  音声を確認できない場合は警告し、ffmpeg.wasm版への誘導を表示する。
- それでも不安定なため、**Safari系で音声が重要な場合はffmpeg.wasm版を推奨**。

## Worker / vendor（同一オリジン）

- `@ffmpeg/ffmpeg@0.12.10` / `@ffmpeg/util@0.12.1` のUMDとWorkerチャンク
  `814.ffmpeg.js` は `vendor/` に同梱し同一オリジンから読む
  （Workerはクロスオリジン不可のため。直接指定→blob化→指定なしの順に試行）。
  バージョンを上げる場合はWorkerチャンク名の変更確認が必須。
- コア（`@ffmpeg/core@0.12.6` シングルスレッド、約31MB）は初回にCDN（jsDelivr）から
  取得し `toBlobURL` で同一オリジン化する。動画自体は外部送信されない。
  シングルスレッドのためSharedArrayBuffer/COOP/COEP不要でGitHub Pages・Safariでも
  動作する構成（マルチスレッド版はCOOP/COEP必須のため不採用）。
- QRライブラリは使わない（旧vendorはCommonJSソースでブラウザで動かず削除済み）。

## メモリ・速度

- フレーム抽出（rgb24 raw）→埋め込み→libx264再エンコードを
  raw最大8MB/チャンクで繰り返す。入力・セグメント・出力はMEMFS上に載るため
  **短い動画推奨（目安3分以内）**。iOS Safariはメモリ回収が厳しくタブが落ちる場合がある。
- `https` 推奨（`crypto.subtle` がセキュアコンテキスト必須）。
- ファイル選択は `accept="video/*,.mp4,.mov,.m4v,.webm,.mkv"`（iOSのファイル選択対策）。

## 検証

- `node tools/test-ffmpeg-app.mjs`（要ffmpeg/ffprobe）:
  強度3種の埋め込み/復号32/32と摂動量の単調性、出力仕様・ファイル名・vendor、
  Safari音声対策の判断ロジック（preflight解析・WAV優先計画・無音確認必須）、
  システムffmpegでの実パイプライン（WAV優先経路・直接経路・aformat再抽出・
  無音最終手段、尺不変、メタデータ5項目、weak再エンコード後復号）まで。
  2026-12-25実測: **30項目全通過**。
- 未確認: 実ブラウザでのwasm読込、**Safari/iOS実機**（音声対策の実効性含む）、
  長尺動画のメモリ挙動、回転・VFR動画の実ファイル。
