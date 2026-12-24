# AI-VideoProtect 共通仕様

全プラットフォーム（Android / Web / Windows C++ / YMM4プラグイン）共通の仕様です。

## 処理内容

強度別の不可視AI学習妨害摂動＋メタデータ付与のみ。宣言カード・QRコード・可視テキストは付けない。動画の尺と音声タイミングは入力どおり。

## 摂動アルゴリズム

- 20pxブロック（短辺360px未満は10px）の隣接ペア（横・縦）の平均輝度差を目標値 ±D に寄せる。平坦部は弱くする適応強度。
- ビット列は固定パターン `sha256("ai-videoprotect|default")` の先頭32bit（ID: `e8b3cb27`）。個人化はしない。
- ビット割当は seed=7 のシャッフル（NumPy `default_rng(7).permutation` 互換）でスロット→ビットを対応付ける。
- 復号はペア差の符号によるソフト投票。YUV変換・圧縮・リサイズに比較的強いが、素材によっては単フレーム復号率が下がる。

## 強度

| 強度 | キー | 目標差D | 最大シフト | 用途 |
|---|---|---|---|---|
| 弱 | `weak` | 6.0 | 4.5 | 画質優先 |
| 標準 | `normal` | 8.0 | 5.5 | 既定 |
| 強 | `strong` | 10.0 | 7.0 | 再エンコード耐性優先 |

## 出力仕様

- 解像度: 短辺720上限、アスペクト維持、拡大なし、偶数寸法（切り捨て）
- fps: 入力30以下は30、30超は60
- 映像: H.264（libx264、CRF18、yuv420p）※AndroidはMediaCodecのH.264
- 音声: AAC-LC 44.1kHz / ステレオ / 128kbps固定。入力音声はこの形式へ正規化する。音声なし入力には無音AACトラックを付ける（Web Canvas版を除く）
- コンテナ: MP4

## メタデータ

| キー | 値 |
|---|---|
| `ai_training` | `prohibited` |
| `comment` | `Do not use this video for AI training. / AI学習利用禁止` |
| `description` | 同上 |
| `ai_video_protect` | `1` |
| `ai_video_protect_strength` | `weak` / `normal` / `strong` |

ffmpeg経由では `-movflags +use_metadata_tags` を付け、カスタムタグが落ちないようにする。AndroidはMP4の `moov/udta/meta` へ後付けする。Web Canvas（MediaRecorder）版はメタデータを付けられないため、ffmpeg.wasm版への誘導を表示する。

## Safari / Apple WebKit 音声対策（Web版）

- ffmpeg.wasmコア読込直後にエンコーダー（libx264 / AAC）の有無を事前確認し、欠けていれば処理前に中止して理由を表示する
- WebKitでは入力音声をWAV（PCM 44.1kHz/ステレオ）へ先に正規化抽出し、最終muxでAAC化する経路を第一候補にする
- 各試行後に出力の音声トラック有無と無音を検証し、欠落時は別経路で自動再試行する
- 全経路失敗時は、明示的に確認した場合のみ無音出力する。黙って無音化しない

## 限界

AI学習を技術的に止める保証はない。メタデータはプラットフォームの再エンコードで剥がされることがある。摂動の効果は学習側の前処理・モデルに依存し、検証可能なのは再エンコード後のパターン残存までである。
