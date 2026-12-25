// FrameProtect Web ffmpeg.wasm版（シングルスレッド @ffmpeg/core、MP4出力）
// - 動画はアップロードせずブラウザ内（MEMFS）だけで処理する。
// - フレーム抽出(rgb24 raw) -> frameprotect.js embedFrame -> libx264再エンコードを
//   チャンク単位で繰り返し、最後にconcat + 音声mux + メタデータ付与する。
//   raw全量を一度に持たないためのチャンク方式（メモリ対策）。
// - 純粋関数（probe解析・チャンク計画・引数生成・RGB変換）はNodeからも読めるよう
//   module.exports する（tools/test-ffmpeg-app.mjs でシステムffmpegにより検証）。
'use strict';

// バージョン固定（UMDのWorkerチャンク名 814.ffmpeg.js は 0.12.10 固有のため
// 上げる場合はチャンク名の確認が必須）
const FFMPEG_VER = '0.12.10';
const UTIL_VER = '0.12.1';
const CORE_VER = '0.12.6';
const CDN = 'https://cdn.jsdelivr.net/npm';
const CHUNK_RAW_LIMIT = 8 * 1024 * 1024; // wasmメモリ上限対策（実機でOOB発生のため縮小） // 1チャンクのraw上限（メモリ対策）

// ---------- 純粋関数 ----------

// ffmpeg -i のログから解像度・fps・長さ・音声有無・回転を取り出す
function parseProbe(log) {
  const info = { audio: false, rotation: 0 };
  const dur = log.match(/Duration:\s*(\d+):(\d+):([\d.]+)/);
  if (dur) info.duration = (+dur[1]) * 3600 + (+dur[2]) * 60 + parseFloat(dur[3]);
  for (const line of log.split('\n')) {
    if (/Stream #.*: Audio:/.test(line) && !info.audio) {
      info.audio = true;
      const ac = line.match(/Audio:\s*([a-z0-9_]+)/i);
      if (ac) info.audioCodec = ac[1];
      const sr = line.match(/(\d+)\s*Hz/);
      if (sr) info.audioSampleRate = +sr[1];
      if (/stereo/i.test(line)) info.audioChannels = 2;
      else if (/mono/i.test(line)) info.audioChannels = 1;
      else { const ch = line.match(/(\d+)\s*channels/i); if (ch) info.audioChannels = +ch[1]; }
    }
    if (/Stream #.*: Video:/.test(line) && !info.width) {
      const dim = line.match(/,\s*(\d{2,5})x(\d{2,5})[\s,\[]/);
      if (dim) { info.width = +dim[1]; info.height = +dim[2]; }
      const fps = line.match(/([\d.]+)\s*fps/) || line.match(/([\d.]+)\s*tbr/);
      if (fps) info.fps = parseFloat(fps[1]);
    }
    const rot = line.match(/rotation of\s*(-?[\d.]+)\s*degrees/);
    if (rot) info.rotation = Math.abs(parseFloat(rot[1])) % 360;
  }
  if (!info.fps || !isFinite(info.fps) || info.fps <= 0) info.fps = 30;
  // ffmpegはデフォルトでautorotateするため、90/270度回転は出力寸法が入れ替わる
  if ((info.rotation === 90 || info.rotation === 270) && info.width) {
    [info.width, info.height] = [info.height, info.width];
  }
  // yuv420p/libx264用に偶数へ切り捨て（抽出時にscaleで合わせる）
  if (info.width) { info.width -= info.width % 2; info.height -= info.height % 2; }
  return info;
}

function framesPerChunk(W, H) {
  const frameBytes = W * H * 3;
  return Math.max(2, Math.min(60, Math.floor(CHUNK_RAW_LIMIT / frameBytes)));
}

// 総フレーム数をチャンク分割する。戻り値 [{startFrame, frames}]
function planChunks(totalFrames, perChunk) {
  const chunks = [];
  for (let s = 0; s < totalFrames; s += perChunk) {
    chunks.push({ startFrame: s, frames: Math.min(perChunk, totalFrames - s) });
  }
  return chunks;
}

// rgb24バッファの1フレーム分をRGBA化してembedFrameし、rgb24へ書き戻す
function embedRgb24Frame(raw, offset, W, H, bits, strength, tables, embedFrame) {
  const px = W * H;
  const rgba = new Uint8ClampedArray(px * 4);
  for (let i = 0, j = offset; i < px; i++, j += 3) {
    const k = i * 4;
    rgba[k] = raw[j]; rgba[k + 1] = raw[j + 1]; rgba[k + 2] = raw[j + 2]; rgba[k + 3] = 255;
  }
  const r = embedFrame(rgba, W, H, bits, strength, tables);
  for (let i = 0, j = offset; i < px; i++, j += 3) {
    const k = i * 4;
    raw[j] = rgba[k]; raw[j + 1] = rgba[k + 1]; raw[j + 2] = rgba[k + 2];
  }
  return r.compat;
}

// RGBA ImageData相当 -> rgb24 Uint8Array
function rgbaToRgb24(data, W, H) {
  const out = new Uint8Array(W * H * 3);
  for (let i = 0, j = 0; i < W * H; i++, j += 3) {
    out[j] = data[i * 4]; out[j + 1] = data[i * 4 + 1]; out[j + 2] = data[i * 4 + 2];
  }
  return out;
}

function extractArgs(input, startSec, frames, fps, W, H, outRaw) {
  return ['-hide_banner', '-loglevel', 'error',
    '-ss', startSec.toFixed(3), '-i', input,
    '-frames:v', String(frames), '-r', String(fps),
    '-vf', `scale=${W}:${H}`, '-an',
    '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-y', outRaw];
}

// 出力寸法/fps（Python版 protect.py・Android版と同一規則）:
// 短辺720へ縮小のみ（無拡大）、偶数へ切り捨て。fpsは入力>30なら60、それ以外30。
function outputSize(W, H) {
  const scale = Math.min(1, 720 / Math.min(W, H));
  return { W: Math.max(2, Math.round(W * scale) & ~1),
           H: Math.max(2, Math.round(H * scale) & ~1) };
}
function outputFps(fps) { return fps > 30 ? 60 : 30; }

// ダウンロード名: パス/制御文字/Windows禁止文字を除去し、強度を付ける。
// iOS Safariは a[download] を無視する場合があるため、名前はあくまで希望値。
function safeDownloadName(original, strength, ext) {
  const base = String(original || 'video').split(/[\\/]/).pop()
    .replace(/\.[^.]*$/, '')
    .replace(/[\u0000-\u001f\u007f<>:"|?*]/g, '_')
    .replace(/\s+/g, ' ').trim().slice(0, 80) || 'video';
  return `${base}_protected_${strength}.${ext}`;
}

function encodeSegmentArgs(raw, W, H, fps, outMp4) {
  return ['-hide_banner', '-loglevel', 'error',
    '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', `${W}x${H}`, '-r', String(fps),
    '-i', raw, '-an',
    '-c:v', 'libx264', '-preset', 'ultrafast', '-crf', '18', '-pix_fmt', 'yuv420p',
    '-video_track_timescale', String(Math.round(fps * 1000)),
    '-y', outMp4];
}

// Safari系で音声が欠落/無音化する主な原因への対策:
// 入力音声のサンプルレート・チャンネル数・コーデックがまちまち（48kHz/モノラル/
// 空間音声/Opus等）だと、ブラウザ側プレーヤや一部muxで音声トラックが
// 認識されないことがある。出力は常に AAC-LC 44.1kHz/ステレオ/128kbps に
// 明示的に正規化し、async補正でタイムスタンプずれも吸収する。
const normalizeStrengthLocal = (typeof normalizeStrength !== 'undefined')
  ? normalizeStrength
  : (s => { const k = String(s || 'normal').toLowerCase();
      if (!['weak','normal','strong'].includes(k)) throw new RangeError('強度不正: ' + s);
      return k; });
const AUDIO_SAMPLE_RATE = 44100;
const AUDIO_CHANNELS = 2;
const AUDIO_BITRATE = '128k';

function audioFilterChain(delayMs, totalSec) {
  return `aresample=${AUDIO_SAMPLE_RATE}:async=1000:first_pts=0,` +
    `adelay=${delayMs}:all=1,apad,atrim=0:${totalSec.toFixed(3)}`;
}

function aacEncodeArgs() {
  return ['-c:a', 'aac', '-profile:a', 'aac_low',
    '-b:a', AUDIO_BITRATE, '-ar', String(AUDIO_SAMPLE_RATE),
    '-ac', String(AUDIO_CHANNELS)];
}

// 音声だけを先にWAVへ正規化抽出する（最終muxで音声が落ちる場合の再試行用）。
// 遅延・無音パディング・長さ調整まで済ませるので、最終段は単純muxでよい。
function extractAudioArgs(input, delayMs, totalSec, outWav, variant) {
  // variant='aformat': 形式を先に固定してから再サンプルする別チェーン（再試行用）
  const chain = variant === 'aformat'
    ? `aformat=sample_fmts=s16:channel_layouts=stereo,` +
      audioFilterChain(delayMs, totalSec)
    : audioFilterChain(delayMs, totalSec);
  return ['-hide_banner', '-loglevel', 'error', '-i', input,
    '-map', '0:a:0', '-vn',
    '-af', chain,
    '-ar', String(AUDIO_SAMPLE_RATE), '-ac', String(AUDIO_CHANNELS),
    '-c:a', 'pcm_s16le', '-t', totalSec.toFixed(3), '-y', outWav];
}

// opts.audioMode: 'normal'（入力音声を直接変換）/ 'wav'（抽出済みWAVをmux）/
// 'silent'（無音AACトラックを生成。音声欠落を明示警告した上での最終手段）/
// 'none'（入力に音声なし）。省略時は hasAudio から normal/none を選ぶ。
function finalArgs(listFile, input, hasAudio, fps, totalSec, outMp4, opts) {
  const mode = (opts && opts.audioMode) || (hasAudio ? 'normal' : 'none');
  const args = ['-hide_banner', '-loglevel', 'error',
    '-f', 'concat', '-safe', '0', '-i', listFile, '-i', input];
  if (mode === 'wav') args.push('-i', opts.wavFile || 'audio.wav');
  if (mode === 'silent') {
    args.push('-f', 'lavfi', '-i',
      `anullsrc=channel_layout=stereo:sample_rate=${AUDIO_SAMPLE_RATE}`);
  }
  args.push('-map', '0:v');
  if (mode === 'simple') {
    args.push('-map', '1:a:0', ...aacEncodeArgs());
  } else if (mode === 'normal') {
    args.push('-map', '1:a:0', '-af', audioFilterChain(0, totalSec),
      ...aacEncodeArgs());
  } else if (mode === 'wav') {
    args.push('-map', '2:a:0', '-af',
      `aresample=${AUDIO_SAMPLE_RATE}:async=1000:first_pts=0,apad,atrim=0:${totalSec.toFixed(3)}`,
      ...aacEncodeArgs());
  } else if (mode === 'silent') {
    args.push('-map', '2:a:0', '-af', `atrim=0:${totalSec.toFixed(3)}`,
      ...aacEncodeArgs());
  }
  // 尺は入力どおり（カード追加・音声遅延なし）。メタデータのみ付与する。
  const decl = 'Do not use this video for AI training. / AI学習利用禁止';
  args.push('-c:v', 'copy',
    '-metadata', 'ai_training=prohibited',
    '-metadata', `comment=${decl}`,
    '-metadata', `description=${decl}`,
    '-metadata', 'ai_video_protect=1',
    '-metadata', `ai_video_protect_strength=${normalizeStrengthLocal(opts && opts.strength)}`,
    '-t', totalSec.toFixed(3),
    // use_metadata_tags がないと mp4 muxer が未知キーを落とす
    '-movflags', '+faststart+use_metadata_tags', '-y', outMp4);
  return args;
}

// volumedetectログから平均音量を取り出す（無音検出用）。無音は -Infinity。
function parseVolumeLog(log) {
  const m = log.match(/mean_volume:\s*(-?[\d.]+|-inf)\s*dB/i);
  if (!m) return null;
  return /-inf/i.test(m[1]) ? -Infinity : parseFloat(m[1]);
}

function volumeDetectArgs(file) {
  return ['-hide_banner', '-i', file, '-map', '0:a:0', '-vn',
    '-af', 'volumedetect', '-f', 'null', '-'];
}

// --- Safari/WebKit音声エンコーダー欠落対策（判断ロジックは純粋関数） ---
// ffmpeg -encoders ログから必須エンコーダの有無を読む（preflight用）。
function parseEncoders(log) {
  const has = name => new RegExp(`^\\s*[A-Z.]{6}\\s+${name}\\s`, 'm').test(log);
  return { aac: has('aac'), libx264: has('libx264') };
}
function encodersArgs() { return ['-hide_banner', '-encoders']; }

// WebKit判定（iOS上のChrome/Firefoxも中身はWebKit）。
function isWebKitUA(ua) {
  return /AppleWebKit/i.test(ua || '') &&
    !/Chrome|Chromium|Edg\//i.test(ua || '') || /CriOS|FxiOS/i.test(ua || '');
}

// 音声合成の試行順。WebKitでは「先にPCM WAVへ正規化抽出 -> 最終muxでAAC化」を
// 第一経路にする（入力コーデック/サンプルレート/チャンネル依存の欠落を
// 最終段へ持ち込まない）。無音出力は計画に含めず、利用者の明示確認後のみ。
function audioAttemptPlan(hasAudio, webkit, inputSilent) {
  if (!hasAudio) return [{ mode: 'none', label: '音声なし入力' }];
  if (inputSilent) return [{ mode: 'wav', label: '音声をWAVへ正規化してから合成（元動画が無音）' }];
  const wav = { mode: 'wav', label: '音声をWAVへ正規化してから合成' };
  const direct = { mode: 'normal', label: '音声を直接AAC変換' };
  const wav2 = { mode: 'wav2', label: 'aformat固定チェーンで音声を再抽出して合成' };
  const simple = { mode: 'simple', label: 'フィルタなし最小構成で音声をAAC変換' };
  return webkit ? [wav, direct, wav2, simple] : [direct, wav, wav2, simple];
}

// 各試行後の次アクション。verified={audio:bool,silent:bool}
// 戻り値: accept / retry / confirm-silent（無音でよいか利用者確認）/ fail
function nextAudioAction(hasAudio, inputSilent, verified, attemptIndex, planLength) {
  if (!hasAudio) return 'accept';
  if (verified && verified.audio && !verified.silent) return 'accept';
  if (inputSilent && verified && verified.audio) return 'accept'; // 元が無音なら正常
  if (attemptIndex < planLength - 1) return 'retry';
  return 'confirm-silent';
}

if (typeof module !== 'undefined') {
  module.exports = {
    FFMPEG_VER, UTIL_VER, CORE_VER,
    parseProbe, framesPerChunk, planChunks, embedRgb24Frame, rgbaToRgb24,
    extractArgs, encodeSegmentArgs, finalArgs,
    AUDIO_SAMPLE_RATE, AUDIO_CHANNELS, AUDIO_BITRATE,
    audioFilterChain, aacEncodeArgs, extractAudioArgs,
    parseVolumeLog, volumeDetectArgs,
    outputSize, outputFps, safeDownloadName,
    parseEncoders, encodersArgs, isWebKitUA, audioAttemptPlan, nextAudioAction,
    CHUNK_RAW_LIMIT,
  };
}

// ---------- ブラウザ側 ----------
if (typeof document !== 'undefined') {
  const $ = id => document.getElementById(id);
  let ffmpeg = null, cancelled = false, coreURLs = null, preflightDone = false, loadAttemptOrder = null;

  function log(m) { $('log').textContent += m + '\n'; $('log').scrollTop = 1e9; }
  function setProgress(pct, label) {
    $('bar').style.width = Math.max(0, Math.min(100, pct)) + '%';
    if (label) $('phase').textContent = label;
  }

  // ffmpeg.wasmはexecを繰り返すとwasmメモリが解放されず増え続け、
  // 18秒級でもOut of boundsで落ちる（実機確認）。そのためバッチごとに
  // インスタンスを作り直す（forceNew）。コアのblob URLは再利用する。
  async function loadFfmpeg(forceNew) {
    if (ffmpeg && ffmpeg.loaded && !forceNew) return ffmpeg;
    if (ffmpeg) { try { ffmpeg.terminate(); } catch (_) {} ffmpeg = null; }
    if (!window.FFmpegWASM || !window.FFmpegUtil) {
      throw new Error('ffmpeg.wasmライブラリをCDNから読み込めませんでした（ネット接続を確認してください）');
    }
    const { FFmpeg } = window.FFmpegWASM;
    const { toBlobURL } = window.FFmpegUtil;
    const coreBase = `${CDN}/@ffmpeg/core@${CORE_VER}/dist/umd`;
    log(`ffmpeg.wasmコア（約31MB、シングルスレッド版）をダウンロード中…`);
    setProgress(2, 'コアをダウンロード中（約31MB）');
    if (!coreURLs) {
      coreURLs = {
        coreURL: await toBlobURL(`${coreBase}/ffmpeg-core.js`, 'text/javascript'),
        wasmURL: await toBlobURL(`${coreBase}/ffmpeg-core.wasm`, 'application/wasm'),
      };
    }
    const { coreURL, wasmURL } = coreURLs;
    // @ffmpeg/ffmpeg はWorkerを生成するためCDN直読み不可（公式ドキュメント）。
    // Workerチャンクをblob化して同一オリジン扱いにする回避策をまず試し、
    // ハング/失敗したら classWorkerURL なしでも試す。
    // 確実にするなら ffmpeg.js + 814.ffmpeg.js（計約7KB）を同一オリジンに
    // 同梱するのが推奨（README参照）。
    // Workerチャンクは同一オリジン同梱（vendor/814.ffmpeg.js）を直接指定するのが
    // 第一候補。blob化・指定なしはフォールバック。
    const workerURL = new URL('vendor/814.ffmpeg.js', location.href).href;
    const attempts = [
      { coreURL, wasmURL, classWorkerURL: workerURL },
      { coreURL, wasmURL, classWorkerURL: await toBlobURL(
        'vendor/814.ffmpeg.js', 'text/javascript') },
      { coreURL, wasmURL },
    ];
    let lastErr = null;
    const order = loadAttemptOrder || attempts.map((_, i) => i);
    for (const ai of order) {
      const opts = attempts[ai];
      ffmpeg = new FFmpeg();
      try {
        await Promise.race([
          ffmpeg.load(opts),
          new Promise((_, rej) => setTimeout(
            () => rej(new Error('コア読込タイムアウト（60秒）')), 60000)),
        ]);
        lastErr = null;
        loadAttemptOrder = [ai, ...order.filter(i => i !== ai)];
        break;
      } catch (e) {
        lastErr = e;
        log('コア読込に失敗、別方式で再試行します: ' + (e && e.message ? e.message : e));
        try { ffmpeg.terminate(); } catch (_) {}
        ffmpeg = null;
      }
    }
    if (lastErr) {
      throw new Error('ffmpeg.wasmコアを読み込めませんでした: ' +
        (lastErr.message || lastErr) +
        '（CDN/Worker制約の可能性。READMEの同梱手順を参照してください）');
    }
    log('コア読込完了（SharedArrayBuffer/COOP/COEP不要のためSafariでも動作する構成です）');
    if (!preflightDone) { await preflightEncoders(); preflightDone = true; }
    return ffmpeg;
  }

  async function execChecked(args, what) {
    const rc = await ffmpeg.exec(args);
    if (cancelled) throw new Error('キャンセルされました');
    if (rc !== 0) throw new Error(`${what}に失敗しました（ffmpeg終了コード ${rc}）`);
  }

  // 長い処理の前に必須エンコーダを確認する。Safari/WebKit系で報告される
  // 「音声エンコーダーが無く無音になる」事故を、黙って無音出力せず止めるため。
  async function preflightEncoders() {
    let encLog = '';
    const onLog = ({ message }) => { encLog += message + '\n'; };
    ffmpeg.on('log', onLog);
    try { await ffmpeg.exec(encodersArgs()); }
    finally { ffmpeg.off('log', onLog); }
    const enc = parseEncoders(encLog);
    log(`エンコーダ確認: libx264=${enc.libx264 ? 'あり' : 'なし'} AAC=${enc.aac ? 'あり' : 'なし'}`);
    if (!enc.libx264 || !enc.aac) {
      throw new Error('必須エンコーダが不足しています（' +
        [!enc.libx264 && 'libx264', !enc.aac && 'AAC'].filter(Boolean).join('・') +
        '）。無音・映像なしの出力を避けるため処理を中止しました。' +
        'ページを再読込するか、Canvas版/Python版/Android版を使ってください。');
    }
  }

  // MEMFS上のファイルをprobeして parseProbe 結果を返す
  async function probeFile(name) {
    let probeLog = '';
    const onLog = ({ message }) => { probeLog += message + '\n'; };
    ffmpeg.on('log', onLog);
    try { await ffmpeg.exec(['-hide_banner', '-i', name]);
      await new Promise(r => setTimeout(r, 300)); }
    finally { ffmpeg.off('log', onLog); }
    return parseProbe(probeLog);
  }

  // 出力の音声トラック有無を検証する。ffmpegのログはexec解決後に遅れて
  // 届く場合がありprobeが空になる（実機で確認）ため、MP4バイト列の
  // mp4a（AACサンプルエントリ）走査を主とし、volumedetectは補助にする。
  async function verifyOutputAudio(name) {
    let audio = false, duration = null;
    try {
      const data = await ffmpeg.readFile(name);
      const bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
      for (let i = 0; i + 4 <= bytes.length; i++) {
        if (bytes[i] === 0x6d && bytes[i+1] === 0x70 && bytes[i+2] === 0x34 && bytes[i+3] === 0x61) {
          audio = true; break;
        }
      }
      // mvhdから尺（version 0/1）
      for (let i = 0; i + 32 <= bytes.length; i++) {
        if (bytes[i] === 0x6d && bytes[i+1] === 0x76 && bytes[i+2] === 0x68 && bytes[i+3] === 0x64) {
          const v = bytes[i+4];
          const u32 = o => (bytes[o]*16777216 + bytes[o+1]*65536 + bytes[o+2]*256 + bytes[o+3]);
          if (v === 1) {
            const scale = u32(i+24);
            const dur = u32(i+28) * 4294967296 + u32(i+32);
            if (scale) duration = dur / scale;
          } else {
            const scale = u32(i+16), dur = u32(i+20);
            if (scale) duration = dur / scale;
          }
          break;
        }
      }
    } catch (e) { /* 読めなければ音声なし扱い */ }
    let meanVolume = null;
    if (audio) {
      let volLog = '';
      const onLog = ({ message }) => { volLog += message + '\n'; };
      ffmpeg.on('log', onLog);
      try { await ffmpeg.exec(volumeDetectArgs(name));
        await new Promise(r => setTimeout(r, 300)); }
      catch (e) {}
      finally { ffmpeg.off('log', onLog); }
      meanVolume = parseVolumeLog(volLog);
    }
    const info = { audio, duration, audioSampleRate: 44100, audioChannels: 2 };
    return { info, meanVolume,
      silent: !audio || meanVolume === -Infinity ||
        (meanVolume !== null && meanVolume < -90) };
  }

  async function run() {
    const f = $('file').files[0];
    if (!f) { log('動画ファイルを選んでください'); return; }
    const strength = normalizeStrength($('strength').value);
    cancelled = false;
    $('run').disabled = true; $('cancel').disabled = false;
    $('dl').style.display = 'none';
    const segNames = [];
    try {
      const bits = await fixedBits();
      log(`強度=${strength} D=${STRENGTHS[strength][0]} 最大シフト=${STRENGTHS[strength][1]}`);
      await loadFfmpeg();
      const { fetchFile } = window.FFmpegUtil;
      const ext = (f.name.match(/\.([a-z0-9]+)$/i) || [, 'mp4'])[1].toLowerCase();
      const input = 'input.' + ext;
      setProgress(5, '動画を読み込み中');
      await ffmpeg.writeFile(input, await fetchFile(f));

      // probe: -i のみ実行しログを解析（終了コードは非0で正常）
      let probeLog = '';
      const onLog = ({ message }) => { probeLog += message + '\n'; };
      ffmpeg.on('log', onLog);
      await ffmpeg.exec(['-hide_banner', '-i', input]);
      ffmpeg.off('log', onLog);
      const info = parseProbe(probeLog);
      if (!info.width || !info.duration) {
        throw new Error('動画情報を取得できませんでした。対応形式（mp4/mov/webm等）か確認してください');
      }
      // 出力仕様: 720p（短辺720、アスペクト維持）/ 30fps・60fpsのみ
      const { W, H } = outputSize(info.width, info.height); // 短辺720・無拡大・偶数
      const fps = outputFps(info.fps);
      const totalFrames = Math.max(1, Math.round(info.duration * fps));
      log(`入力: ${W}x${H} ${fps}fps ${info.duration.toFixed(1)}秒 音声:` +
        (info.audio ? `あり（${info.audioCodec || '?'} ${info.audioSampleRate || '?'}Hz ` +
          `${info.audioChannels || '?'}ch -> AAC 44.1kHz/ステレオ/128kbpsへ正規化）` : 'なし') +
        (info.rotation ? ` 回転:${info.rotation}度` : ''));
      if (info.duration > 180) {
        log('注意: 3分超の動画はメモリ不足・長時間処理の可能性があります。短い動画推奨です。');
      }

      const perChunk = framesPerChunk(W, H);
      const chunks = planChunks(totalFrames, perChunk);
      // wasmメモリはexecごとに増えるため、約2秒ごとにインスタンスを作り直し、
      // バッチ成果物はJS側へ読み出してMEMFSを捨てる。
      const BATCH_FRAMES = 60;
      const batches = [];
      for (let s0 = 0; s0 < totalFrames; s0 += BATCH_FRAMES) {
        batches.push(chunks.filter(c => c.startFrame >= s0 && c.startFrame < s0 + BATCH_FRAMES));
      }
      log(`処理計画: 全${totalFrames}フレーム / ${chunks.length}チャンク` +
        `（1チャンク最大${perChunk}フレーム、${batches.length}バッチでメモリをリセット）`);
      const inputBytes = await fetchFile(f);
      let doneFrames = 0, actualFrames = 0, compat = true;

      for (let bi = 0; bi < batches.length; bi++) {
        if (cancelled) throw new Error('キャンセルされました');
        if (bi > 0) {
          await loadFfmpeg(true);
          await ffmpeg.writeFile(input, inputBytes.slice());
        }
        const localSegs = [];
        for (const ch of batches[bi]) {
          if (cancelled) throw new Error('キャンセルされました');
          setProgress(5 + 85 * doneFrames / totalFrames,
            `フレーム処理中 ${doneFrames}/${totalFrames}（バッチ ${bi + 1}/${batches.length}）`);
          await execChecked(
            extractArgs(input, ch.startFrame / fps, ch.frames, fps, W, H, 'chunk.raw'),
            `フレーム抽出（${ch.startFrame}フレーム目）`);
          const raw = await ffmpeg.readFile('chunk.raw');
          await ffmpeg.deleteFile('chunk.raw').catch(() => {});
          const frameBytes = W * H * 3;
          const got = Math.floor(raw.length / frameBytes);
          if (got === 0) throw new Error(`フレームを取得できませんでした（${ch.startFrame}フレーム目）`);
          for (let i = 0; i < got; i++) {
            if (!embedRgb24Frame(raw, i * frameBytes, W, H, bits, strength, PERM_TABLES, embedFrame))
              compat = false;
          }
          await ffmpeg.writeFile('seg.raw', raw.subarray(0, got * frameBytes));
          const segName = `seg${String(localSegs.length).padStart(4, '0')}.mp4`;
          await execChecked(encodeSegmentArgs('seg.raw', W, H, fps, segName),
            `エンコード（${ch.startFrame}フレーム目）`);
          await ffmpeg.deleteFile('seg.raw').catch(() => {});
          localSegs.push(segName);
          doneFrames += ch.frames; actualFrames += got;
        }
        // バッチ内セグメントを1本に結合してJS側へ読み出す
        let batchName = localSegs[0];
        if (localSegs.length > 1) {
          const blist = localSegs.map(n => `file '${n}'`).join('\n') + '\n';
          await ffmpeg.writeFile('blist.txt', new TextEncoder().encode(blist));
          await execChecked(['-hide_banner', '-loglevel', 'error',
            '-f', 'concat', '-safe', '0', '-i', 'blist.txt',
            '-c', 'copy', '-y', 'batch.mp4'], `バッチ${bi + 1}の結合`);
          batchName = 'batch.mp4';
        }
        segNames.push(await ffmpeg.readFile(batchName));
        log(`バッチ ${bi + 1}/${batches.length} 完了（${doneFrames}/${totalFrames}フレーム）`);
      }

      // 最終結合も新しいインスタンスで（音声用に入力とバッチ成果物を書き戻す）
      await loadFfmpeg(true);
      await ffmpeg.writeFile(input, inputBytes.slice());
      const finalSegNames = [];
      for (let i = 0; i < segNames.length; i++) {
        const n = `batch${String(i).padStart(4, '0')}.mp4`;
        await ffmpeg.writeFile(n, segNames[i]);
        finalSegNames.push(n);
      }
      segNames.length = 0;
      segNames.push(...finalSegNames);

      log(compat ? '妨害パターン割当: 互換テーブル内'
        : '注意: この解像度はテーブル外のため他版復号と非互換（妨害自体は有効）');
      setProgress(92, '結合・音声合成中');
      const list = segNames.map(n => `file '${n}'`).join('\n') + '\n';
      await ffmpeg.writeFile('list.txt', new TextEncoder().encode(list));
      const totalSec = actualFrames / fps;
      const delayMs = 0; // 音声遅延なし（尺は入力どおり）

      // 音声欠落対策（Safari/WebKit必須）:
      // WebKitではWAV(PCM)へ先に正規化抽出する経路を第一にし、各試行後に
      // 出力の音声トラック有無＋volumedetectで無音でないか検証する。
      // 全経路失敗時は利用者の明示確認なしに無音出力を渡さない。
      const webkit = isWebKitUA(navigator.userAgent);
      let inputSilent = false;
      if (info.audio) {
        let inVolLog = '';
        const onVol = ({ message }) => { inVolLog += message + '\n'; };
        ffmpeg.on('log', onVol);
        try { await ffmpeg.exec(volumeDetectArgs(input)); }
        finally { ffmpeg.off('log', onVol); }
        const inVol = parseVolumeLog(inVolLog);
        inputSilent = inVol === -Infinity || (inVol !== null && inVol < -90);
        if (inputSilent) log('元動画の音声は無音と判定しました（無音出力でも正常として扱います）');
      }
      const attempts = audioAttemptPlan(info.audio, webkit, inputSilent);
      log(`音声合成経路: ${attempts.map(a => a.label).join(' -> ')}` +
        (webkit ? '（WebKit検出のためWAV優先）' : ''));
      let audioWarning = '';
      let verified = null;
      const tryAttempt = async (att) => {
        if (att.mode === 'wav' || att.mode === 'wav2') {
          await execChecked(extractAudioArgs(input, delayMs, totalSec, 'audio.wav',
            att.mode === 'wav2' ? 'aformat' : undefined), '音声のWAV抽出');
        }
        await execChecked(
          finalArgs('list.txt', input, info.audio, fps, totalSec,
            'output.mp4', { audioMode: att.mode === 'wav2' ? 'wav' : att.mode,
              wavFile: 'audio.wav', strength }),
          `最終結合（${att.label}）`);
        return verifyOutputAudio('output.mp4');
      };
      for (let ai = 0; ai < attempts.length; ai++) {
        const att = attempts[ai];
        let action;
        try {
          verified = await tryAttempt(att);
        log(`音声検証詳細（${att.label}）: 音声トラック=${verified.info.audio ? 'あり' : 'なし'}` +
          ` 平均音量=${verified.meanVolume === null ? '不明' : verified.meanVolume + 'dB'}` +
          ` 尺=${verified.info.duration || '?'}秒`);
          action = nextAudioAction(info.audio, inputSilent,
            { audio: verified.info.audio, silent: verified.silent }, ai, attempts.length);
        } catch (e) {
          if (cancelled) throw e;
          log(`警告: ${att.label}に失敗しました（${e.message}）`);
          verified = null;
          action = ai < attempts.length - 1 ? 'retry' : 'confirm-silent';
        }
        if (action === 'accept') {
          if (info.audio && verified) log(`音声検証OK: AAC音声トラックあり` +
            `（${verified.info.audioSampleRate || '?'}Hz ${verified.info.audioChannels || '?'}ch` +
            (verified.meanVolume !== null && isFinite(verified.meanVolume)
              ? ` 平均音量${verified.meanVolume.toFixed(1)}dB` : '') + '）');
          if (inputSilent) audioWarning = '⚠️ 元動画が無音のため出力も無音です。';
          break;
        }
        if (action === 'retry') {
          log('警告: 出力の音声が欠落/無音です。次の経路で再試行します。');
          continue;
        }
        // confirm-silent: 明示確認なしに無音を渡さない
        const okSilent = confirm(
          '音声を合成できませんでした。このまま無音で出力しますか？\n' +
          'キャンセルするとダウンロードは提供されません。' +
          'Python版/Android版での処理を推奨します。');
        if (!okSilent) {
          throw new Error('音声合成に失敗したため、無音出力を提供せず中止しました。' +
            'Python版/Android版で処理し直してください。');
        }
        verified = await tryAttempt({ mode: 'silent', label: '無音トラックで出力（確認済み）' });
        audioWarning = '⚠️ 音声を合成できず、確認の上で無音出力しました。';
        log(audioWarning);
        break;
      }
      // セグメントを先に消してから出力を読み出す（MEMFSのピーク削減）
      for (const n of [...segNames, 'list.txt', 'audio.wav', input]) {
        await ffmpeg.deleteFile(n).catch(() => {});
      }
      const data = await ffmpeg.readFile('output.mp4');
      const blob = new Blob([data.buffer], { type: 'video/mp4' });
      const a = $('dl');
      if (a.href && a.href.startsWith('blob:')) URL.revokeObjectURL(a.href);
      a.href = URL.createObjectURL(blob);
      a.download = safeDownloadName(f.name, strength, 'mp4');
      a.style.display = 'inline';
      a.textContent = `ダウンロード（${(blob.size / 1048576).toFixed(1)}MB MP4` +
        (audioWarning ? '・⚠️無音' : '') + '）';
      setProgress(100, audioWarning ? '完了（⚠️音声なし）' : '完了');
      log(`完了: ${actualFrames}フレーム -> MP4 ${totalSec.toFixed(1)}秒（尺は入力どおり）。`);
      await ffmpeg.deleteFile('output.mp4').catch(() => {});
    } catch (e) {
      setProgress(0, 'エラー');
      log('エラー: ' + (e && e.message ? e.message : e));
      if (/memory|abort|out of bounds/i.test(String(e && e.message))) {
        log('メモリ不足の可能性があります。短い・低解像度の動画で試すか、Canvas版/Python版を使ってください。');
      }
    } finally {
      $('run').disabled = false; $('cancel').disabled = true;
    }
  }

  document.addEventListener('DOMContentLoaded', () => {
    $('run').onclick = run;
    $('cancel').onclick = () => {
      cancelled = true;
      if (ffmpeg) { try { ffmpeg.terminate(); } catch (e) {} ffmpeg = null; }
      log('キャンセルしました（次回実行時にコアを再読込します）');
      setProgress(0, 'キャンセル');
      $('run').disabled = false; $('cancel').disabled = true;
    };
  });
}
