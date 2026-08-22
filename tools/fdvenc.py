#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026 Scott Jarrett / Elyan Labs.
"""fdvenc — turn any video into an FDV1 clip plus its mono wav64 soundtrack.

    ./fdvenc.py input.mp4 out/clip --width 160 --fps 12

writes out/clip.fdv and out/clip.wav64, and prints the one statistic that
decides whether your encode is any good.

──────────────────────────────────────────────────────────────────────────────
THE THING NOBODY EXPECTS: GRAIN IS WHAT COSTS, NOT MOTION
──────────────────────────────────────────────────────────────────────────────
FDV1 only stores 8x8 tiles that CHANGED since the previous frame, so a
fixed-camera shot should be nearly free. In practice the first encode of a real
video usually reports 80-90 % of tiles changing every frame — a delta codec
doing nothing at all.

That is almost never the subject moving. It is film grain, sensor noise, or
compression mosquito noise: after quantisation to 256 colours, a pixel that
wobbles by one level flips its palette index, and a tile counts as changed if
ONE of its 64 pixels differs.

So the two knobs that matter are not about motion:

  --denoise   temporal denoising BEFORE quantisation. On grainy sources this
              is worth a third of the file on its own. It is not a quality
              filter that happens to help; on this codec it IS the compression.
  --thresh    how many of a tile's 64 pixels must change before the tile is
              re-sent. A few pixels of residual wobble are invisible at these
              resolutions and expensive to transmit.

Read the churn number this prints. Under ~50 % is healthy. Over ~70 % means
turn the denoise up before you reach for a lower frame rate — dropping fps
costs motion, and denoising costs grain you did not want anyway.
"""
import argparse, json, os, shutil, struct, subprocess, sys

try:
    import numpy as np
    from PIL import Image
except ImportError:
    sys.exit("fdvenc needs numpy and pillow:  pip install numpy pillow")


def need(tool):
    if shutil.which(tool) is None:
        sys.exit(f"fdvenc needs {tool} on PATH")


def rgb_to_5551(a):
    r = (a[..., 0].astype(np.uint16) >> 3) & 31
    g = (a[..., 1].astype(np.uint16) >> 3) & 31
    b = (a[..., 2].astype(np.uint16) >> 3) & 31
    return (r << 11) | (g << 6) | (b << 1) | 1


DENOISE = {
    "none":   "",
    "light":  "hqdn3d=2:1:4:4",
    "medium": "hqdn3d=4:3:8:8",
    "heavy":  "hqdn3d=6:5:12:12",
}


def main():
    ap = argparse.ArgumentParser(
        description="Encode a video to FDV1 + mono wav64 for fdv64/libdragon.",
        epilog="Read the CHURN line it prints; see the module docstring for why.")
    ap.add_argument("src")
    ap.add_argument("out", help="output basename; writes <out>.fdv and <out>.wav64")
    ap.add_argument("--width", type=int, default=0,
                    help="target width; default: fit the height into 240 and keep aspect")
    ap.add_argument("--height", type=int, default=0, help="target height; default 240 or source-fit")
    ap.add_argument("--fps", type=int, default=12)
    ap.add_argument("--tile", type=int, default=8)
    ap.add_argument("--key", type=int, default=48, help="force a full frame every N")
    ap.add_argument("--thresh", type=int, default=10,
                    help="pixels of a 64-pixel tile that must change before it is re-sent")
    ap.add_argument("--denoise", default="medium", choices=sorted(DENOISE),
                    help="temporal denoise strength; see the docstring, this is the compression")
    ap.add_argument("--colors", type=int, default=256)
    ap.add_argument("--limit", type=int, default=0, help="stop after N frames (for trials)")
    ap.add_argument("--audio-hz", type=int, default=22050)
    ap.add_argument("--no-audio", action="store_true")
    ap.add_argument("--audioconv64", default=os.environ.get("AUDIOCONV64", "audioconv64"))
    a = ap.parse_args()

    need("ffmpeg")
    os.makedirs(os.path.dirname(os.path.abspath(a.out)) or ".", exist_ok=True)

    # ---- pick a size that keeps the aspect and divides by the tile ----------
    probe = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
         "stream=width,height", "-of", "csv=p=0", a.src],
        capture_output=True, text=True, check=True).stdout.strip().split(",")
    sw, sh = int(probe[0]), int(probe[1])
    h = a.height or min(240, sh)
    w = a.width or int(round(sw * h / sh))
    T = a.tile
    w = max(T, (w // T) * T)
    h = max(T, (h // T) * T)
    print(f"source {sw}x{sh} -> {w}x{h} @ {a.fps} fps  (tile {T}, aspect kept, "
          f"{'letterbox' if w < 320 else 'full width'} it yourself at draw time)",
          file=sys.stderr)

    vf = f"scale={w}:{h}:flags=lanczos,fps={a.fps}"
    if DENOISE[a.denoise]:
        vf = DENOISE[a.denoise] + "," + vf
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", a.src, "-vf", vf,
                          "-pix_fmt", "rgb24", "-f", "rawvideo", "-"],
                         capture_output=True, check=True).stdout
    fsz = w * h * 3
    n = len(raw) // fsz
    if a.limit: n = min(n, a.limit)
    if n == 0: sys.exit("fdvenc: ffmpeg produced no frames")
    frames = np.frombuffer(raw[: n * fsz], dtype=np.uint8).reshape(n, h, w, 3)

    # ---- one global palette, sampled evenly, dithering OFF ------------------
    # Dithering makes flat areas churn between frames and turns a static
    # background into changed tiles, which is the opposite of what we want.
    step = max(1, n // 64)
    sample = Image.fromarray(np.concatenate(list(frames[::step]), axis=0))
    palimg = sample.quantize(colors=a.colors, method=Image.MEDIANCUT, dither=Image.NONE)
    pal = np.array(palimg.getpalette()[: a.colors * 3], dtype=np.uint8).reshape(-1, 3)
    if len(pal) < 256:
        pal = np.vstack([pal, np.zeros((256 - len(pal), 3), np.uint8)])
    pal5 = rgb_to_5551(pal)

    ref = Image.new("P", (1, 1)); ref.putpalette(pal.flatten().tolist())
    idx = np.empty((n, h, w), dtype=np.uint8)
    for i in range(n):
        idx[i] = np.array(Image.fromarray(frames[i]).quantize(palette=ref, dither=Image.NONE))

    # ---- delta ------------------------------------------------------------
    tx, ty = w // T, h // T
    ntiles = tx * ty
    prev = np.full((h, w), 255, dtype=np.uint8)
    tile_ix = np.arange(ntiles)
    blobs, offs, churn = [], [], []
    total = 0
    for i in range(n):
        cur = idx[i].copy()
        cv = cur.reshape(ty, T, tx, T).transpose(0, 2, 1, 3).reshape(ntiles, -1)
        pv = prev.reshape(ty, T, tx, T).transpose(0, 2, 1, 3).reshape(ntiles, -1)
        if i % a.key == 0:
            sel = tile_ix
        else:
            sel = tile_ix[(cv != pv).sum(axis=1) > a.thresh]
            # Tiles we do not send must keep the DECODER's old pixels, so the
            # encoder's reference has to keep them too or the two drift apart.
            keep = np.ones(ntiles, bool); keep[sel] = False
            cv[keep] = pv[keep]
            cur = cv.reshape(ty, tx, T, T).transpose(0, 2, 1, 3).reshape(h, w)
        parts = [struct.pack(">H", len(sel))]
        for t in sel:
            parts.append(struct.pack(">H", int(t))); parts.append(cv[t].tobytes())
        blob = b"".join(parts)
        offs.append(total); total += len(blob); blobs.append(blob)
        churn.append(len(sel)); prev = cur
    offs.append(total)

    fdv = a.out + ".fdv"
    hdr = b"FDV1" + struct.pack(">HHHHHHHH", w, h, a.fps, n, T, T, tx, ty)
    hdr += pal5.astype(">u2").tobytes() + np.array(offs, dtype=">u4").tobytes()
    with open(fdv, "wb") as f:
        f.write(hdr); [f.write(b) for b in blobs]
    vbytes = os.path.getsize(fdv)

    # ---- audio: MONO, always, and not negotiable ---------------------------
    # A stereo VADPCM wav64 halts the RSP inside libdragon's mixer with
    # "Overlay 0x1 not registered". fdv64's open() refuses stereo for that
    # reason; this encoder simply never produces it.
    abytes = 0
    wav64 = a.out + ".wav64"
    if not a.no_audio:
        tmp = a.out + ".tmp.wav"
        r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", a.src, "-vn",
                            "-ac", "1", "-ar", str(a.audio_hz),
                            "-c:a", "pcm_s16le", tmp], capture_output=True)
        if r.returncode != 0:
            print("fdvenc: no audio stream found; writing video only", file=sys.stderr)
        else:
            if shutil.which(a.audioconv64) is None:
                print(f"fdvenc: {a.audioconv64} not found; leaving {tmp} for you to convert "
                      f"(audioconv64 --wav-compress 1 -o <dir> {tmp})", file=sys.stderr)
            else:
                outdir = os.path.dirname(os.path.abspath(a.out)) or "."
                subprocess.run([a.audioconv64, "--wav-compress", "1", "-o", outdir, tmp],
                               capture_output=True, check=True)
                made = os.path.join(outdir, os.path.basename(tmp).replace(".wav", ".wav64"))
                if os.path.exists(made):
                    os.replace(made, wav64)
                    abytes = os.path.getsize(wav64)
                os.remove(tmp)

    pct = 100.0 * float(np.mean(churn)) / ntiles
    man = dict(width=w, height=h, fps=a.fps, frames=n, tile=T, tiles_per_frame=ntiles,
               keyframe_every=a.key, thresh=a.thresh, denoise=a.denoise, colors=a.colors,
               video_bytes=vbytes, audio_bytes=abytes, total_bytes=vbytes + abytes,
               kb_per_frame=round(vbytes / n / 1024, 2), churn_pct=round(pct, 1),
               churn_max_pct=round(100.0 * max(churn) / ntiles, 1),
               seconds=round(n / a.fps, 2))
    json.dump(man, open(fdv + ".json", "w"), indent=2)

    print(json.dumps(man, indent=2))
    print(f"\nCHURN {pct:.1f}% of tiles per frame", file=sys.stderr)
    if pct > 70:
        print("  ^ HIGH. That is almost certainly grain, not motion. Try "
              f"--denoise {'heavy' if a.denoise != 'heavy' else 'heavy --thresh 16'}"
              " before lowering --fps.", file=sys.stderr)
    elif pct > 50:
        print("  ^ workable, but --denoise heavy or --thresh 16 will likely "
              "shrink this further at no visible cost.", file=sys.stderr)
    else:
        print("  ^ healthy: the delta coder is doing its job.", file=sys.stderr)
    print(f"TOTAL {(vbytes + abytes) / 1048576:.2f} MB for {n / a.fps:.1f} s "
          f"({vbytes / n / 1024:.1f} KB/frame video)", file=sys.stderr)


if __name__ == "__main__":
    main()
