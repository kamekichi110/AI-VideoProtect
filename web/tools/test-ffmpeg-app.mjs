// AI-VideoProtect Web版の純粋関数＋引数生成をシステムffmpegで実パイプライン検証する。
// wasm/ブラウザ/Safari実機自体は検証しない。
// 使い方: node tools/test-ffmpeg-app.mjs （要 ffmpeg/ffprobe、/tmp使用）
import { execFileSync, spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, writeFileSync, rmSync, existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const webDir = join(dirname(fileURLToPath(import.meta.url)), '..');
const require = createRequire(import.meta.url);
const app = require(join(webDir, 'ffmpeg-app.js'));
const core = require(join(webDir, 'frameprotect.js'));
const ctx = {};
vm.runInNewContext(readFileSync(join(webDir, 'perm-tables.js'), 'utf8') +
  ';this.PERM_TABLES = PERM_TABLES;', ctx);
const PERM_TABLES = ctx.PERM_TABLES;

const dir = mkdtempSync(join(tmpdir(), 'aivp-test-'));
const ff = (args, okFail = false) => {
  const r = spawnSync('ffmpeg', args, { encoding: 'buffer', maxBuffer: 1 << 28 });
  if (!okFail && r.status !== 0) throw new Error('ffmpeg失敗: ' + args.join(' ') + '\n' + r.stderr);
  return r;
};
let pass = 0;
const check = (name, cond, extra = '') => {
  console.log(`${cond ? 'OK ' : 'NG '} ${name} ${extra}`);
  if (!cond) process.exitCode = 1; else pass++;
};

try {
  // --- 強度: Python版と同一パラメータ・全強度で復号・単調性 ---
  check('STRENGTHSがPython版と同一',
    JSON.stringify(core.STRENGTHS) ===
    JSON.stringify({ weak: [6, 4.5], normal: [8, 5.5], strong: [10, 7] }));
  let threw = false;
  try { core.normalizeStrength('extreme'); } catch (e) { threw = e instanceof RangeError; }
  check('不正な強度は例外', threw && core.normalizeStrength('STRONG') === 'strong');

  const bits = await core.fixedBits();
  const W0 = 720, H0 = 1280;
  const mkFrame = () => {
    const d = new Uint8ClampedArray(W0 * H0 * 4);
    for (let y = 0; y < H0; y++) for (let x = 0; x < W0; x++) {
      const i = (y * W0 + x) * 4, v = 90 + (x * 60 / W0) + (y * 40 / H0);
      d[i] = d[i + 1] = d[i + 2] = v; d[i + 3] = 255;
    }
    return d;
  };
  const meanAbsDelta = {};
  for (const s of ['weak', 'normal', 'strong']) {
    const orig = mkFrame(), d = mkFrame();
    const { compat } = core.embedFrame(d, W0, H0, bits, s, PERM_TABLES);
    const dec = core.decodeFrame(d, W0, H0, PERM_TABLES);
    const match = dec.bits.reduce((a, b, i) => a + (b === bits[i] ? 1 : 0), 0);
    let sum = 0;
    for (let i = 0; i < d.length; i += 4) sum += Math.abs(d[i] - orig[i]);
    meanAbsDelta[s] = sum / (W0 * H0);
    check(`強度${s}: 埋め込み->復号32/32・互換`, compat && match === 32,
      `${match}/32 平均|Δ|=${meanAbsDelta[s].toFixed(2)}`);
  }
  check('強度で摂動量が単調増加',
    meanAbsDelta.weak < meanAbsDelta.normal && meanAbsDelta.normal < meanAbsDelta.strong,
    JSON.stringify(meanAbsDelta));

  // --- 出力仕様・ファイル名・vendor ---
  check('outputSize 720p縮小/無拡大/偶数切り捨て',
    JSON.stringify(app.outputSize(1080, 1920)) === '{"W":720,"H":1280}' &&
    JSON.stringify(app.outputSize(480, 854)) === '{"W":480,"H":854}' &&
    JSON.stringify(app.outputSize(719, 1279)) === '{"W":718,"H":1278}');
  check('outputFps 30/60のみ',
    app.outputFps(24) === 30 && app.outputFps(30) === 30 &&
    app.outputFps(59.94) === 60 && app.outputFps(120) === 60);
  check('safeDownloadName',
    app.safeDownloadName('a/b\\c:d*e.mp4', 'strong', 'mp4') === 'c_d_e_protected_strong.mp4' &&
    app.safeDownloadName('動画.mov', 'weak', 'mp4') === '動画_protected_weak.mp4' &&
    app.safeDownloadName('', 'normal', 'mp4') === 'video_protected_normal.mp4');
  for (const v of ['ffmpeg.js', 'util.js', '814.ffmpeg.js']) {
    const src = readFileSync(join(webDir, 'vendor', v), 'utf8');
    check(`vendor/${v} は同一オリジン用バンドル（requireなし）`, !/require\(["']\.\//.test(src));
  }
  check('QR vendorは削除済み', !existsSync(join(webDir, 'vendor', 'qrcode.min.js')));

  // --- Safari音声対策の判断ロジック ---
  const enc = app.parseEncoders(
    'Encoders:\n V..... libx264  libx264 H.264\n A..... aac  AAC (Advanced Audio Coding)\n');
  const encMissing = app.parseEncoders(' V..... libx264  libx264 H.264\n');
  check('parseEncoders preflight', enc.aac && enc.libx264 && !encMissing.aac);
  check('isWebKitUA',
    app.isWebKitUA('Mozilla/5.0 (iPhone; CPU iPhone OS 17_0) AppleWebKit/605.1.15 Safari/604.1') &&
    app.isWebKitUA('Mozilla/5.0 (iPhone) AppleWebKit/605 CriOS/120 Safari/604.1') &&
    !app.isWebKitUA('Mozilla/5.0 AppleWebKit/537 Chrome/120 Safari/537'));
  check('WebKitはWAV優先、非WebKitは直接優先',
    app.audioAttemptPlan(true, true, false).map(a => a.mode).join() === 'wav,normal,wav2' &&
    app.audioAttemptPlan(true, false, false).map(a => a.mode).join() === 'normal,wav,wav2' &&
    app.audioAttemptPlan(false, true, false)[0].mode === 'none' &&
    app.audioAttemptPlan(true, true, true).length === 1);
  check('nextAudioAction（無音は確認必須）',
    app.nextAudioAction(true, false, { audio: true, silent: false }, 0, 3) === 'accept' &&
    app.nextAudioAction(true, false, { audio: false, silent: true }, 0, 3) === 'retry' &&
    app.nextAudioAction(true, false, { audio: true, silent: true }, 2, 3) === 'confirm-silent' &&
    app.nextAudioAction(true, true, { audio: true, silent: true }, 0, 1) === 'accept' &&
    app.nextAudioAction(false, false, null, 0, 1) === 'accept');

  // --- 実パイプライン（妨害のみ・尺不変・メタデータ） ---
  const input = join(dir, 'input.mp4');
  ff(['-hide_banner', '-loglevel', 'error',
    '-f', 'lavfi', '-i', 'testsrc2=size=720x1280:rate=30:duration=2',
    '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=48000:duration=2',
    '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-ac', '1', '-ar', '48000',
    '-shortest', '-y', input]);
  const info = app.parseProbe(ff(['-hide_banner', '-i', input], true).stderr.toString());
  check('parseProbe', info.width === 720 && info.height === 1280 && info.fps === 30 &&
    info.audio && info.audioSampleRate === 48000 && info.audioChannels === 1,
    JSON.stringify(info));
  const rot = app.parseProbe(
    'Duration: 00:00:10.00\n Stream #0:0: Video: h264, 721x1281, 30 fps\n rotation of -90.00 degrees\n');
  check('parseProbe 回転+偶数化', rot.width === 1280 && rot.height === 720);

  const { W, H } = app.outputSize(info.width, info.height);
  const fps = app.outputFps(info.fps);
  const totalFrames = Math.round(info.duration * fps);
  const perChunk = app.framesPerChunk(W, H);
  const chunks = app.planChunks(totalFrames, perChunk);
  check('チャンクraw上限8MB', perChunk * W * H * 3 <= app.CHUNK_RAW_LIMIT,
    `perChunk=${perChunk} chunks=${chunks.length}`);

  const segNames = [];
  let actual = 0;
  for (let ci = 0; ci < chunks.length; ci++) {
    const ch = chunks[ci];
    const rawPath = join(dir, 'chunk.raw');
    ff(app.extractArgs(input, ch.startFrame / fps, ch.frames, fps, W, H, rawPath));
    const raw = readFileSync(rawPath);
    const frameBytes = W * H * 3;
    const got = Math.floor(raw.length / frameBytes);
    for (let i = 0; i < got; i++) {
      app.embedRgb24Frame(raw, i * frameBytes, W, H, bits, 'weak', PERM_TABLES, core.embedFrame);
    }
    const segRawPath = join(dir, 'seg.raw');
    writeFileSync(segRawPath, raw.subarray(0, got * frameBytes));
    const segName = `seg${String(ci).padStart(4, '0')}.mp4`;
    ff(app.encodeSegmentArgs(segRawPath, W, H, fps, join(dir, segName)));
    segNames.push(segName); actual += got;
  }
  const listPath = join(dir, 'list.txt');
  writeFileSync(listPath, segNames.map(n => `file '${join(dir, n)}'`).join('\n') + '\n');
  const totalSec = actual / fps;

  // WebKit第一経路: WAV抽出 -> 最終mux（AAC化＋メタデータ）
  const wavPath = join(dir, 'audio.wav');
  ff(app.extractAudioArgs(input, 0, totalSec, wavPath));
  const output = join(dir, 'output.mp4');
  ff(app.finalArgs(listPath, input, true, fps, totalSec, output,
    { audioMode: 'wav', wavFile: wavPath, strength: 'weak' }));

  const probeOut = execFileSync('ffprobe', ['-v', 'error', '-show_entries',
    'stream=codec_type,codec_name,sample_rate,channels,bit_rate',
    '-show_entries', 'format=duration', '-show_entries', 'format_tags',
    '-of', 'default=noprint_wrappers=1', output]).toString();
  console.log(probeOut.trim());
  check('出力 h264+aac 44.1kHz/ステレオ', /codec_name=h264/.test(probeOut) &&
    /codec_name=aac/.test(probeOut) && /sample_rate=44100/.test(probeOut) &&
    /channels=2/.test(probeOut));
  const aBitrate = +(probeOut.match(/codec_name=aac[\s\S]*?bit_rate=(\d+)/) || [])[1];
  check('音声概ね128kbps以下', aBitrate > 0 && aBitrate <= 160000, `${aBitrate}`);
  const outDur = parseFloat(probeOut.match(/duration=([\d.]+)/)[1]);
  check('尺は入力どおり（カード追加なし）', Math.abs(outDur - 2) < 0.25, `${outDur}s`);
  check('メタデータ5項目',
    /ai_training=prohibited/.test(probeOut) &&
    /comment=Do not use this video for AI training\. \/ AI学習利用禁止/.test(probeOut) &&
    /description=Do not use this video for AI training\. \/ AI学習利用禁止/.test(probeOut) &&
    /ai_video_protect=1/.test(probeOut) &&
    /ai_video_protect_strength=weak/.test(probeOut));

  // 弱い強度でも再エンコード後に復号できる
  const framePath = join(dir, 'frame.raw');
  ff(['-hide_banner', '-loglevel', 'error', '-ss', '1.0', '-i', output,
    '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-y', framePath]);
  const fr = readFileSync(framePath);
  const rgba = new Uint8ClampedArray(W * H * 4);
  for (let i = 0; i < W * H; i++) rgba.set([fr[i * 3], fr[i * 3 + 1], fr[i * 3 + 2], 255], i * 4);
  const dec = core.decodeFrame(rgba, W, H, PERM_TABLES);
  const match = dec.bits.reduce((a, b, i) => a + (b === bits[i] ? 1 : 0), 0);
  check('weak再エンコード後復号', match === 32, `${match}/32`);

  // 音声検証・フォールバック経路
  const meanVol = app.parseVolumeLog(ff(app.volumeDetectArgs(output), true).stderr.toString());
  check('volumedetect 音声ありは無音でない', meanVol !== null && meanVol > -90, `${meanVol}dB`);
  check('parseVolumeLog', app.parseVolumeLog('mean_volume: -inf dB') === -Infinity &&
    app.parseVolumeLog('mean_volume: -21.3 dB') === -21.3 &&
    app.parseVolumeLog('none') === null);

  const directOut = join(dir, 'output_direct.mp4');
  ff(app.finalArgs(listPath, input, true, fps, totalSec, directOut, { strength: 'normal' }));
  const directProbe = execFileSync('ffprobe', ['-v', 'error', '-show_entries',
    'stream=codec_name,sample_rate,channels', '-of', 'csv', directOut]).toString();
  check('直接AAC経路も44.1kHz/ステレオ', /aac,44100,2/.test(directProbe));

  const wav2Path = join(dir, 'audio2.wav');
  ff(app.extractAudioArgs(input, 0, totalSec, wav2Path, 'aformat'));
  const wav2Out = join(dir, 'output_wav2.mp4');
  ff(app.finalArgs(listPath, input, true, fps, totalSec, wav2Out,
    { audioMode: 'wav', wavFile: wav2Path, strength: 'strong' }));
  const wav2Probe = execFileSync('ffprobe', ['-v', 'error', '-show_entries',
    'stream=codec_name,sample_rate,channels', '-of', 'csv', wav2Out]).toString();
  check('aformat再抽出経路もAAC 44.1kHz/ステレオ', /aac,44100,2/.test(wav2Probe));

  const silentOut = join(dir, 'output_silent.mp4');
  ff(app.finalArgs(listPath, input, true, fps, totalSec, silentOut,
    { audioMode: 'silent', strength: 'normal' }));
  const silentProbe = app.parseProbe(ff(['-hide_banner', '-i', silentOut], true).stderr.toString());
  const silentVol = app.parseVolumeLog(ff(app.volumeDetectArgs(silentOut), true).stderr.toString());
  check('無音最終手段はAACトラックあり+無音検出可能',
    silentProbe.audio && silentProbe.audioCodec === 'aac' &&
    (silentVol === -Infinity || silentVol < -90), `vol=${silentVol}`);

  console.log(`\n${pass} checks passed.`);
} finally {
  rmSync(dir, { recursive: true, force: true });
}
