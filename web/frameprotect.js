// FrameProtect Web core - Python版 frameprotect_core.py のJS移植
// 方式: 20pxブロック(短辺360px未満は10px)隣接ペアの平均輝度差に32bit IDを符号化。
// ビット割当は perm-tables.js（numpy default_rng(7).permutation(N)%32 の事前計算）
// によりPython版と互換。テーブルにないスロット数では決定的シャッフルに
// フォールバックし、その場合はPython版復号と互換にならない（compat=false）。
'use strict';
const NBITS = 32;
// Python版 STRENGTHS と同一: [目標輝度差D, 最大シフト]
const STRENGTHS = { weak: [6.0, 4.5], normal: [8.0, 5.5], strong: [10.0, 7.0] };
const STRENGTH_KEYS = Object.keys(STRENGTHS);
function normalizeStrength(strength) {
  const k = String(strength || 'normal').toLowerCase();
  if (!STRENGTHS[k]) throw new RangeError(
    `強度は ${STRENGTH_KEYS.join('/')} のいずれかです: ${strength}`);
  return k;
}

function blockSize(W, H) { return Math.min(W, H) >= 360 ? 20 : 10; }

function slots(rows, cols) {
  const pairs = [];
  for (let r = 0; r < rows; r++) for (let c = 0; c < cols - 1; c += 2) pairs.push([r, c, r, c + 1]);
  for (let r = 0; r < rows - 1; r += 2) for (let c = 0; c < cols; c++) pairs.push([r, c, r + 1, c]);
  return pairs;
}

function bitAssign(nPairs, tables) {
  const t = tables && tables[nPairs];
  if (t) {
    const a = new Uint8Array(nPairs);
    for (let i = 0; i < nPairs; i++) a[i] = parseInt(t[i], 32);
    return { assign: a, compat: true };
  }
  // フォールバック: mulberry32(seed=7) シャッフル（Web版同士では互換、Python版とは非互換）
  let s = 7 >>> 0;
  const rnd = () => { s = (s + 0x6D2B79F5) >>> 0; let z = s; z = Math.imul(z ^ (z >>> 15), z | 1); z ^= z + Math.imul(z ^ (z >>> 7), z | 61); return ((z ^ (z >>> 14)) >>> 0) / 4294967296; };
  const idx = Array.from({ length: nPairs }, (_, i) => i);
  for (let i = nPairs - 1; i > 0; i--) { const j = Math.floor(rnd() * (i + 1)); [idx[i], idx[j]] = [idx[j], idx[i]]; }
  return { assign: Uint8Array.from(idx, v => v % NBITS), compat: false };
}

// data: Uint8ClampedArray RGBA, W,H。in-placeで埋め込む。戻り値 {compat}
function embedFrame(data, W, H, bits, strength, tables) {
  const [D, ms] = STRENGTHS[normalizeStrength(strength)];
  const S = blockSize(W, H), rows = Math.floor(H / S), cols = Math.floor(W / S);
  const mean = new Float64Array(rows * cols), std = new Float64Array(rows * cols);
  for (let r = 0; r < rows; r++) for (let c = 0; c < cols; c++) {
    let sum = 0, sq = 0;
    for (let y = 0; y < S; y++) for (let x = 0; x < S; x++) {
      const i = ((r * S + y) * W + c * S + x) * 4;
      const lum = (data[i] + data[i + 1] + data[i + 2]) / 3;
      sum += lum; sq += lum * lum;
    }
    const m = sum / (S * S);
    mean[r * cols + c] = m;
    std[r * cols + c] = Math.sqrt(Math.max(0, sq / (S * S) - m * m));
  }
  const pairs = slots(rows, cols);
  const { assign, compat } = bitAssign(pairs.length, tables);
  const delta = new Float64Array(rows * cols);
  for (let iter = 0; iter < 2; iter++) {
    const step = new Float64Array(rows * cols);
    for (let k = 0; k < pairs.length; k++) {
      const [r1, c1, r2, c2] = pairs[k];
      const a = r1 * cols + c1, b = r2 * cols + c2;
      const target = bits[assign[k]] ? D : -D;
      const lim = ms * (0.35 + 0.65 * Math.min(1, (std[a] + std[b]) / 50));
      let adj = (target - ((mean[a] + delta[a]) - (mean[b] + delta[b]))) / 2;
      adj = Math.max(-lim, Math.min(lim, adj));
      step[a] += adj; step[b] -= adj;
    }
    for (let i = 0; i < delta.length; i++) delta[i] += step[i] / 2;
  }
  for (let r = 0; r < rows; r++) for (let c = 0; c < cols; c++) {
    const d = delta[r * cols + c];
    if (!d) continue;
    for (let y = 0; y < S; y++) for (let x = 0; x < S; x++) {
      const i = ((r * S + y) * W + c * S + x) * 4;
      data[i] += d; data[i + 1] += d; data[i + 2] += d;
    }
  }
  return { compat };
}

function decodeFrame(data, W, H, tables) {
  const S = blockSize(W, H), rows = Math.floor(H / S), cols = Math.floor(W / S);
  const mean = new Float64Array(rows * cols);
  for (let r = 0; r < rows; r++) for (let c = 0; c < cols; c++) {
    let sum = 0;
    for (let y = 0; y < S; y++) for (let x = 0; x < S; x++) {
      const i = ((r * S + y) * W + c * S + x) * 4;
      sum += (data[i] + data[i + 1] + data[i + 2]) / 3;
    }
    mean[r * cols + c] = sum / (S * S);
  }
  const pairs = slots(rows, cols);
  const { assign, compat } = bitAssign(pairs.length, tables);
  const score = new Float64Array(NBITS);
  for (let k = 0; k < pairs.length; k++) {
    const [r1, c1, r2, c2] = pairs[k];
    score[assign[k]] += mean[r1 * cols + c1] - mean[r2 * cols + c2];
  }
  return { bits: Uint8Array.from(score, v => v > 0 ? 1 : 0), score, compat };
}

// 妨害パターンは固定シード（作成者/投稿先UIは持たない）。Android版と同一。
const PATTERN_SEED = ['ai-videoprotect', 'default'];
async function fixedBits() { return (await bitsOf(PATTERN_SEED[0], PATTERN_SEED[1])).bits; }

async function bitsOf(creator, platform) {
  const buf = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(`${creator}|${platform}`));
  const h = new Uint8Array(buf);
  const bits = new Uint8Array(NBITS);
  for (let i = 0; i < NBITS; i++) bits[i] = (h[i >> 3] >> (7 - (i % 8))) & 1;
  const hex = [...h.slice(0, 4)].map(b => b.toString(16).padStart(2, '0')).join('');
  return { bits, hex };
}


if (typeof module !== 'undefined') module.exports = { NBITS, STRENGTHS, STRENGTH_KEYS, normalizeStrength, blockSize, slots, bitAssign, embedFrame, decodeFrame, bitsOf, PATTERN_SEED, fixedBits };
