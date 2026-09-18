#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026 Scott Jarrett / Elyan Labs.
"""check_fdv — an independent host decoder, and the referee for your encodes.

Two jobs:

  1. VERIFY AN ENCODE without a console:
         ./check_fdv.py clip.fdv --png out_%d.png --frames 0,60,119
     decodes the file from scratch and writes PNGs of exactly what the ROM
     would put in RDRAM.

  2. GRADE A ROM RUN:
         ./check_fdv.py clip.fdv --receipts run_log.txt
     compares this decoder's per-frame FNV-1a against the hashes the ROM
     printed with fdv_frame_crc(). Two independent implementations of the
     format agreeing is the receipt; a checksum of the file would only prove
     the player can read bytes, not that it decodes them correctly.

It shares no code with src/fdv64.c on purpose.

Your ROM should print lines this can parse:
    FDVCRC frame=<n> fnv=<8 hex digits>
and, if you want the sync checked:
    FDVSYNC frames=<n> fps=<n> samples=<n> hz=<n>
"""
import argparse, re, struct, sys


def load(path):
    b = open(path, "rb").read()
    if b[:4] != b"FDV1":
        sys.exit(f"{path}: not an FDV1 file")
    w, h, fps, n, tw, th, tx, ty = struct.unpack(">HHHHHHHH", b[4:20])
    pal = struct.unpack(f">256H", b[20:532])
    off = struct.unpack(f">{n+1}I", b[532:532 + 4 * (n + 1)])
    return dict(b=b, w=w, h=h, fps=fps, n=n, t=tw, tx=tx, ty=ty, pal=pal,
                off=off, base=532 + 4 * (n + 1))


def decode_all(v, want, png=None, png_frames=None):
    """Replay the whole clip, hashing the frames asked for."""
    w, h, T, TX = v["w"], v["h"], v["t"], v["tx"]
    idx = bytearray(w * h)
    out = {}
    for i in range(v["n"]):
        p = v["base"] + v["off"][i]
        (nt,) = struct.unpack_from(">H", v["b"], p); p += 2
        for _ in range(nt):
            (ti,) = struct.unpack_from(">H", v["b"], p); p += 2
            y0, x0 = (ti // TX) * T, (ti % TX) * T
            for r in range(T):
                row = y0 + r
                idx[row * w + x0: row * w + x0 + T] = v["b"][p: p + T]
                p += T
        if i in want:
            hsh = 2166136261
            for byte in idx:
                hsh = ((hsh ^ byte) * 16777619) & 0xFFFFFFFF
            out[i] = hsh
            if png and (png_frames is None or i in png_frames):
                write_png(png.replace("%d", str(i)), v, idx)
    return out


def write_png(path, v, idx):
    try:
        from PIL import Image
    except ImportError:
        sys.exit("--png needs pillow: pip install pillow")
    lut = []
    for c in v["pal"]:
        r, g, b = (c >> 11) & 31, (c >> 6) & 31, (c >> 1) & 31
        lut += [(r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2)]
    im = Image.frombytes("P", (v["w"], v["h"]), bytes(idx))
    im.putpalette(lut)
    im.convert("RGB").save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("fdv")
    ap.add_argument("--frames", default="", help="comma list; default: first, middle, last")
    ap.add_argument("--png", default="", help="write PNGs, %%d becomes the frame number")
    ap.add_argument("--receipts", default="", help="a ROM log with FDVCRC/FDVSYNC lines")
    a = ap.parse_args()

    v = load(a.fdv)
    print(f"{a.fdv}: {v['w']}x{v['h']} {v['fps']} fps, {v['n']} frames, "
          f"{v['tx']}x{v['ty']} tiles of {v['t']}px, {v['n']/v['fps']:.2f} s")

    rom = {}
    sync = None
    if a.receipts:
        txt = open(a.receipts, errors="replace").read()
        for m in re.finditer(r"FDVCRC\s+frame=(\d+)\s+fnv=([0-9a-fA-F]{8})", txt):
            rom[int(m.group(1))] = int(m.group(2), 16)
        if not rom:
            ap.error(f"{a.receipts}: no FDVCRC frame checksums found; cannot grade a ROM run")
        m = re.search(r"FDVSYNC\s+frames=(\d+)\s+fps=(\d+)\s+samples=(\d+)\s+hz=(\d+)", txt)
        if m:
            sync = tuple(int(g) for g in m.groups())

    if a.frames:
        want = sorted(int(x) for x in a.frames.split(",") if x != "")
    elif rom:
        want = sorted(rom)
    else:
        want = sorted({0, v["n"] // 2, v["n"] - 1})

    # --frames selects the displayed/exported frames, not which logged ROM
    # checksums count. Every receipt must be compared before the run can pass.
    required = set(want) | set(rom)
    invalid = sorted(i for i in required if not 0 <= i < v["n"])
    if invalid:
        ap.error(f"frame indices out of range 0..{v['n'] - 1}: {invalid}")
    host = decode_all(v, required, a.png or None, png_frames=set(want))
    for i in want:
        print(f"HOST frame={i} fnv={host[i]:08x}")

    rc = 0
    if rom:
        ok = bad = 0
        print("\ndecoded-frame CRC, ROM vs this decoder:")
        for f in sorted(rom):
            hh = host.get(f)
            if hh is None:
                bad += 1
                print(f"  frame {f}: ROM={rom[f]:08x}  HOST=(not decoded)"); continue
            if hh == rom[f]:
                ok += 1;  print(f"  frame {f}: MATCH    {hh:08x}")
            else:
                bad += 1; print(f"  frame {f}: MISMATCH ROM={rom[f]:08x} HOST={hh:08x}")
        print(f"  -> {ok}/{ok + bad} match")
        if bad or not ok: rc = 1

    if sync:
        frames, fps, samples, hz = sync
        vid_s, aud_s = frames / fps, samples / hz
        drift_ms = abs(vid_s - aud_s) * 1000.0
        floor_ms = 1000.0 / fps
        print(f"\nA/V sync: video {vid_s:.3f} s, audio {aud_s:.3f} s, "
              f"drift {drift_ms:.0f} ms (one frame period = {floor_ms:.0f} ms)")
        # One frame period is the FLOOR of this measurement, not a residual:
        # video time only advances in whole frames.
        if drift_ms > 2 * floor_ms:
            print("  -> DRIFTING: more than two frame periods. Is the video "
                  "clocked off mixer_ch_get_pos() and not off vblanks?")
            rc = 1
        else:
            print("  -> within one frame period of the audio: healthy")

    sys.exit(rc)


if __name__ == "__main__":
    main()
