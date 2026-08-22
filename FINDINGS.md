# FINDINGS — extracting fdv64 from a working ROM

fdv64 is not new code. It is the player from
`feverdream-n64/fmv/leap.c`, which put a 98-second music video on a cartridge,
pulled out and given an API. This file records what changed on the way out,
which numbers were **re-measured** afterwards and which are **inherited**, and
what is still not known.

House rule this repo keeps: a number is either measured here, or attributed to
where it was measured, or absent.

## F1 — what changed in extraction

| in the ROM | in the library | why |
|---|---|---|
| static arrays sized by `#define` | `malloc` sized from the file header | a library cannot assume the clip's dimensions at compile time, and a game has its own memory budget |
| decode buffer of a fixed 48 KB | sized to the largest frame **in this file**, computed from the offset table at open | the offset table already knows; guessing wasted up to 40 KB |
| the ROM owned display, audio, mixer, the loop | the **host** owns all of it; fdv64 owns a file handle, three buffers and one named mixer channel | it has to live inside somebody else's game loop |
| blit to a hardcoded pillarbox offset | `fdv_poll(v, surface, x, y)`, clipped against the destination | callers will draw it anywhere, including partly off-screen |
| 32-bit paired stores, always | paired when both source and destination x are even, 16-bit otherwise | the ROM controlled its own x; a library does not |
| stereo `.wav64` → RSP halt | `fdv_open()` refuses it, `FDV_ERR_AUDIO_CHANNELS` | see F3 |
| `while(1)` player | `fdv_poll` / `fdv_finished` / `fdv_stop` / `fdv_rewind`, host-driven | it is a guest now |

Not changed, deliberately: the wire format (byte-identical files play on both),
the decode inner loop, and the audio-derived clock.

## F2 — what is measured here vs inherited

**Re-measured after extraction**, on the bundled 320×240 example clip, ares
headless, one full pass:

```
fdv64: 320x240 12 fps, 121 frames
FDVCRC frame=0   fnv=58ec8842
FDVCRC frame=60  fnv=b5b648ef
FDVCRC frame=120 fnv=3ed49460
FDVSYNC frames=121 fps=12 samples=220640 hz=22050
FDVSTAT presented=121 skipped=0 drift_ms=83 bytes=4286810
```

and graded by the independent host decoder:

```
frame 0:   MATCH 58ec8842
frame 60:  MATCH b5b648ef
frame 120: MATCH 3ed49460
-> 3/3 match
A/V sync: video 10.083 s, audio 10.006 s, drift 77 ms (one frame period = 83 ms)
-> within one frame period of the audio: healthy
```

So after extraction: **121/121 frames presented, none skipped, 3/3 decoded
frames bit-identical to a decoder that shares no code with the player, and
drift inside one frame period.** That is the same shape the ROM produced, on a
different clip, at a different resolution, through the new API.

**Inherited from the reference ROM** (`feverdream-n64/fmv/FINDINGS.md`), not
re-measured here: the 98-second figures — 1,175/1,175 frames, 12.04 fps
average, 84 ms drift, 5.83 ms decode, 4.20 ms blit, 88 % CPU idle — and the
grain/churn numbers (85.6 % → 48.8 %). The README labels them as coming from
the reference clip. They are the same code doing the same work, but the honest
statement is that the long run was done before extraction, not after.

## F3 — the stereo guard, and what it is not

The single most valuable thing this library does for a newcomer is refuse a
stereo `.wav64`.

Measured in the reference lane: a 2-channel VADPCM asset halts the RSP inside
the first `mixer_poll()` with `RSP ASSERTION FAILED (0xff01) - Invalid overlay
/ Overlay 0x1 not registered`. The identical pipeline with `-ac 1` works. One
bit of the asset header separates the two.

What makes it worth a guard rail rather than a footnote is the **symptom**: the
ROM prints its init line, decodes and presents one frame, and then goes silent.
That reads as "my video decoder is too slow", and an afternoon disappears into
the decoder. `fdv_open()` reads the wav64 header, counts channels, and returns
an error whose text names the fix.

**What is NOT established:** whether the fault is in libdragon's mixer, in
`audioconv64`'s stereo output, or in the asset. The experiment isolated the
variable to one bit and stopped. Nobody should repeat "libdragon can't do
stereo VADPCM" on the strength of this — what is known is that *that*
toolchain, on *that* asset, could not, twice, reproducibly.

`rspq_init()` and `timer_init()` were added while hunting it and are **not**
the fix; the failure is identical with and without them. They are documented as
required because they genuinely are required for the mixer — this is simply the
first player that had to ask for them explicitly, having no `rdpq_init()` to
bring rspq up as a side effect.

## F4 — the encoder now tells you the thing you would not guess

The grain finding was the expensive discovery of the original lane: a first
encode spent 28.1 KB/frame with 85.6 % of tiles changing every frame, and the
cause was film grain flipping palette indices, not the subject moving.

Productising it meant putting the number in front of the user rather than in a
document they will not read. `fdvenc.py` prints churn on every run and says
what to do:

```
CHURN 85.6% of tiles per frame
  ^ HIGH. That is almost certainly grain, not motion. Try --denoise heavy
    before lowering --fps.
```

The bundled example clip reports 44.7 % and gets told it is healthy. That is
the whole feature: the non-obvious knowledge is now impossible to miss.

## F5 — honest gaps

- **No silicon.** Every number in this repo, and every number inherited from
  the reference lane, is ares. A flashcart's PI timing is not an emulator's,
  and streaming megabytes off a real cart is exactly what an emulator can be
  optimistic about. **This is the figure most likely to move**, and if it does,
  the lever is frame rate.
- **Nobody has watched the library's output on a television.** The example ROM
  was verified by checksums, not by eye. The CRC receipts make the host PNGs a
  byte-exact stand-in for what the console put in RDRAM, which is the strongest
  claim available without a screen, and it is not the same claim.
- **Mono only**, and forced by F3 rather than chosen. A stereo mix is a real
  loss on produced music.
- **One libdragon version.** Developed against the toolchain at
  `/home/scott/n64-toolchain/mips64-toolchain`. The example guards the
  `controller.h` / `joypad.h` split with `__has_include`, but nothing else has
  been tested across libdragon versions, and `wav64_t`'s layout is assumed
  stable enough to read a channel count out of the file rather than the struct
  (fdv64 reads the file, deliberately, for that reason).
- **The budget table is measured at two points and scaled between them.**
  136×240 and 320×240 are real; 160×120 and 256×192 are area-scaled at ~50 %
  churn and should be treated as estimates, because churn is content-dependent
  and that is the whole point of F4.
- **No seeking**, by construction (FORMAT.md explains why). If you need it,
  decode forward from a keyframe.
- **Not tested with a game running alongside it.** The library is written to
  be a guest — no globals, no handlers, one named channel — but every
  measurement so far has been of a ROM that does nothing else. The first real
  integration will find something.
