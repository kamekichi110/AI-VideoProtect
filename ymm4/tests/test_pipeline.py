"""YMM4プラグインのFFmpegパイプラインをPythonで再現して検証する。

C#版 ProtectVideoFileWriter と同じ構成:
  ffmpeg#1 scale+fps -> RGB24 -> 妨害摂動(embed_frame) -> ffmpeg#2 H.264
  音声 f32le 一時ファイル -> ffmpeg#3 AAC 128k 多重化 + メタデータ
入力は YMM4 の WriteVideo/WriteAudio 相当の合成データ
（BGRA フレーム列 + ステレオ float 音声）。
dotnet / YMM4 が無い環境でもパイプラインとアルゴリズムを検証できる。
"""
import json, subprocess, sys, tempfile
from pathlib import Path
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "app" / "frameprotect"))
from frameprotect_core import embed_frame, decode_frame, bits_of

BITS = bits_of("ai-videoprotect", "default")  # C#版の内部固定パターンと同じ

def out_size(w, h):
    s = min(w, h)
    if s <= 720:
        return w - w % 2, h - h % 2
    scale = 720 / s
    r = lambda v: int(round(v)) + (1 if int(round(v)) % 2 else 0)
    return r(w * scale), r(h * scale)

def run_pipeline(strength, src_w=1920, src_h=1080, fps=30, seconds=2, tmp=None):
    out_w, out_h = out_size(src_w, src_h)
    out_fps = 60 if fps > 30 else 30
    n = fps * seconds
    # 合成BGRAフレーム（グラデーション＋移動する矩形）
    yy, xx = np.mgrid[0:src_h, 0:src_w]
    base = np.stack([(xx * 255 // src_w), (yy * 255 // src_h),
                     np.full_like(xx, 128)], -1).astype(np.uint8)  # B,G,R
    scaler = subprocess.Popen(
        ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "bgra",
         "-s", f"{src_w}x{src_h}", "-r", str(fps), "-i", "-",
         "-vf", f"scale={out_w}:{out_h}:flags=lanczos,fps={out_fps},setsar=1",
         "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    tmp_video = str(Path(tmp) / f"video_{strength}.mp4")
    encoder = subprocess.Popen(
        ["ffmpeg", "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
         "-s", f"{out_w}x{out_h}", "-r", str(out_fps), "-i", "-",
         "-an", "-c:v", "libx264", "-crf", "18", "-pix_fmt", "yuv420p", tmp_video],
        stdin=subprocess.PIPE)
    import threading
    body = [0]
    def embed_loop():
        fb = out_w * out_h * 3
        while True:
            buf = scaler.stdout.read(fb)
            if len(buf) < fb:
                break
            frame = np.frombuffer(buf, np.uint8).reshape(out_h, out_w, 3)
            encoder.stdin.write(embed_frame(frame, BITS, strength).tobytes())
            body[0] += 1
        encoder.stdin.close()
    th = threading.Thread(target=embed_loop); th.start()
    for i in range(n):
        f = base.copy()
        x0 = (i * 20) % (src_w - 200)
        f[200:500, x0:x0+200] = (30, 200, 240)
        bgra = np.dstack([f, np.full((src_h, src_w), 255, np.uint8)])
        scaler.stdin.write(bgra.tobytes())
    scaler.stdin.close(); th.join(); scaler.wait(); encoder.wait()
    assert scaler.returncode == 0 and encoder.returncode == 0

    # 音声: 440Hz ステレオ float 48kHz
    rate = 48000
    t = np.arange(rate * seconds) / rate
    audio = np.stack([0.3*np.sin(2*np.pi*440*t)]*2, -1).astype(np.float32)
    tmp_audio = str(Path(tmp) / f"audio_{strength}.f32le")
    audio.tofile(tmp_audio)

    out = str(Path(tmp) / f"out_{strength}.mp4")
    total = body[0] / out_fps
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", tmp_video,
         "-f", "f32le", "-ar", str(rate), "-ac", "2", "-i", tmp_audio,
         "-map", "0:v", "-map", "1:a", "-af", "apad",
         "-c:v", "copy", "-c:a", "aac", "-b:a", "128k",
         "-metadata", "ai_training=prohibited",
         "-metadata", "comment=Do not use this video for AI training. / AI学習利用禁止",
         "-metadata", "description=Do not use this video for AI training. / AI学習利用禁止",
         "-metadata", "ai_video_protect=1",
         "-metadata", f"ai_video_protect_strength={strength}",
         "-movflags", "+use_metadata_tags",
         "-t", f"{total:.3f}", out], check=True)
    return out, out_w, out_h, out_fps, body[0]

def probe(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-show_streams",
                        "-show_format", "-of", "json", path],
                       capture_output=True, text=True, check=True)
    return json.loads(r.stdout)

def decode_mid(path, w, h):
    r = subprocess.run(["ffmpeg", "-v", "error", "-ss", "1", "-i", path,
                        "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                       capture_output=True, check=True)
    frame = np.frombuffer(r.stdout, np.uint8).reshape(h, w, 3)
    bits, _ = decode_frame(frame)
    return int((bits == BITS).sum())

def main():
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        for strength in ("weak", "normal", "strong"):
            out, w, h, fps, frames = run_pipeline(strength, tmp=tmp)
            info = probe(out)
            streams = {s["codec_type"]: s for s in info["streams"]}
            tags = {k.lower(): v for k, v in info["format"].get("tags", {}).items()}
            match = decode_mid(out, w, h)
            dur = float(info["format"]["duration"])
            row = dict(strength=strength, size=f"{w}x{h}", fps=fps, frames=frames,
                       duration=round(dur, 3),
                       video=streams["video"]["codec_name"],
                       audio=streams["audio"]["codec_name"],
                       audio_rate=streams["audio"]["sample_rate"],
                       bits_match=f"{match}/32", tags=tags)
            results.append(row)
            assert (w, h) == (1280, 720), row
            assert streams["video"]["codec_name"] == "h264"
            assert streams["audio"]["codec_name"] == "aac"
            assert abs(dur - 2.0) < 0.15, dur  # 尺が変わっていない
            assert match >= 30, row  # 摂動パターンが復号できる
            assert tags.get("ai_training") == "prohibited", tags
            assert tags.get("ai_video_protect") == "1", tags
            assert tags.get("ai_video_protect_strength") == strength, tags
            assert "AI学習利用禁止" in tags.get("comment", ""), tags
        # 720p未満は拡大しない
        out, w, h, fps, frames = run_pipeline("normal", 640, 360, tmp=tmp)
        assert (w, h) == (640, 360)
        results.append(dict(strength="normal(640x360入力)", size=f"{w}x{h}",
                            frames=frames, bits_match=f"{decode_mid(out,w,h)}/32"))
    for r in results:
        print(r)
    print("ALL OK")

if __name__ == "__main__":
    main()
