# FDV1 — wire format

Everything is **big-endian**, which is the VR4300's native order, so the player
reads fields without swapping.

```
offset  size            field
------  --------------  ----------------------------------------------------
0       4               magic, ASCII "FDV1"
4       2               width  in pixels
6       2               height in pixels
8       2               frames per second
10      2               frame count N
12      2               tile width   (8 in every encoder output so far)
14      2               tile height  (equal to tile width)
16      2               tiles across  = width  / tile width
18      2               tiles down    = height / tile height
20      512             palette: 256 entries, uint16 RGBA5551
532     4*(N+1)         payload offsets, uint32, relative to the payload base
532+4*(N+1)             PAYLOAD BASE — frame i lives at base + offset[i],
                        and is offset[i+1] - offset[i] bytes long
```

The trailing offset (`offset[N]`) is the total payload size, so every frame's
length is a subtraction and the reader never needs a length field.

## A frame

```
offset  size            field
------  --------------  ----------------------------------------------------
0       2               T, the number of tiles in this frame
2       T * (2 + tw*th) T records, each:
                            2 bytes  tile index, row-major, 0..(tx*ty - 1)
                            tw*th    palette indices, row-major within the tile
```

A frame contains **only the tiles that changed** since the previous frame.
Tiles that are absent keep whatever the decoder already had, so **frames must
be decoded in order** — see *Seeking*.

A **keyframe** is simply a frame that happens to contain every tile. The
encoder emits one every 48 frames by default; nothing in the format marks
them, because nothing in the player needs to know.

## Colour

Palette entries are the N64 framebuffer's own 16-bit format:

```
bit  15..11  red    (5)
bit  10..6   green  (5)
bit   5..1   blue   (5)
bit      0   alpha  (1, always 1 in encoder output)
```

Storing the palette in the destination format is the point: playback is a
lookup and a store, with no colour conversion per pixel.

## Seeking

There isn't any, and that is deliberate. Every frame is a delta against the
one before it, so arriving at frame *n* means decoding frames 0..*n*. The
player exploits this rather than fighting it: when it falls behind the audio
clock it **decodes** the frames it missed and **presents** only the newest.

If you need real seeking, decode forward from the nearest keyframe. The
encoder's `--key` controls how far that can be.

## Alignment

None required. The player reads each frame into a heap buffer with
`dfs_read()` and walks it bytewise; tile payloads are not aligned and are
copied with `memcpy`. The only alignment that matters is on the *destination*:
`fdv64.c` writes two pixels per 32-bit store when both the destination x and
the source x are even, and falls back to 16-bit stores otherwise, so an
odd-x draw position is correct but slightly slower.

## Limits

| field | limit | why |
|---|---|---|
| width, height | 640 x 480 | sanity check in `fdv_open`; the real ceiling is your framebuffer |
| frame count | 65,535 | it is a `uint16` in the header |
| palette | 256 entries | indices are one byte |
| tile size | must divide width and height exactly | the header carries `tx`/`ty` and `fdv_open` rejects a mismatch |

## What the format deliberately does not have

- **No entropy coding.** The player has to keep up with a cart read in real
  time; a `memcpy` beats a bit reader, and if the file is too big the honest
  levers are frame rate and resolution, both of which are measurable.
- **No inter-tile prediction, no motion vectors.** Both would move work from
  the encoder to the console, which is the wrong direction on a 93.75 MHz CPU.
- **No audio.** The soundtrack is an ordinary libdragon `.wav64` alongside the
  `.fdv`; fdv64 opens it, plays it on a channel you name, and uses the mixer's
  sample position as the clock.
