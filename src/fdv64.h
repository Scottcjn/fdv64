/* SPDX-License-Identifier: MPL-2.0
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026 Scott Jarrett / Elyan Labs.
 */
/* fdv64 — full-motion video for libdragon N64 games.
 *
 * A small, dependency-free player for FDV1: a delta-tile video format built
 * for the N64's actual constraints rather than adapted to them. Palette
 * indices into a 16-bit RGBA5551 table, 8x8 tiles, only the tiles that
 * changed, no entropy coding — playback is a cart read, a memcpy per tile,
 * and a table lookup per pixel.
 *
 * ── WHAT YOU OWN, WHAT fdv64 OWNS ───────────────────────────────────────────
 * fdv64 is a guest in YOUR game loop. It allocates nothing global, installs no
 * interrupt handlers, and never calls display_show(). You keep control.
 *
 *   YOU own, and must initialise before fdv_open():
 *       display_init(...)      the framebuffer fdv draws into
 *       dfs_init(...)          fdv reads its file through DragonFS
 *       rspq_init()            REQUIRED if you use audio (see below)
 *       timer_init()           REQUIRED if you use audio
 *       audio_init(hz, bufs)   the sample rate must match your .wav64
 *       mixer_init(nchannels)  fdv uses ONE channel, which you name
 *
 *   fdv64 owns:
 *       its DFS file handle, its decode buffers, its palette,
 *       and the single mixer channel you hand it in fdv_config_t.
 *
 * If you already call rdpq_init(), rspq is up as a side effect and you can
 * skip it. A pure-CPU game that never touches the RDP must call rspq_init()
 * itself — libdragon's mixer runs on the RSP, and without it the first
 * mixer_poll() halts the RSP with "Overlay 0x1 not registered".
 *
 * ── THE LOOP ────────────────────────────────────────────────────────────────
 *   fdv_player_t *v;
 *   fdv_config_t cfg = fdv_config_default();
 *   cfg.video_path = "rom:/clip.fdv";
 *   cfg.audio_path = "rom:/clip.wav64";
 *   if (fdv_open(&v, &cfg) != FDV_OK) { ...fdv_strerror()... }
 *
 *   while (!fdv_finished(v)) {
 *       surface_t *fb = display_get();
 *       fdv_poll(v, fb, x, y);        // decodes if due, draws if it decoded
 *       ...your HUD, your sprites...
 *       display_show(fb);             // YOU present
 *       fdv_audio_pump(v);            // feed the mixer
 *   }
 *   fdv_close(v);
 *
 * ── VIDEO IS CLOCKED OFF THE AUDIO ──────────────────────────────────────────
 * When audio is playing, the frame to show is derived from the mixer's sample
 * position, not from vblanks. A player that advances one frame per N fields
 * runs at whatever rate the machine happens to achieve and walks away from the
 * music over the length of the clip. Measured on a 98-second reference clip,
 * this design holds 84 ms — one frame period at 12 fps, the floor of the
 * measurement — end to end.
 *
 * Falling behind costs PRESENTED frames and never DECODED ones: every frame is
 * a delta against the one before it, so a skipped decode corrupts everything
 * after it. fdv_poll() catches up by decoding, and draws only the newest.
 *
 * MIT licensed. Elyan Labs.
 */
#ifndef FDV64_H
#define FDV64_H

#include <stdint.h>
#include <stdbool.h>
#include <surface.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fdv_player_s fdv_player_t;

typedef enum {
    FDV_OK = 0,
    FDV_ERR_VIDEO_OPEN,      /* the .fdv is not in the filesystem            */
    FDV_ERR_MAGIC,           /* not an FDV1 file, or a newer version         */
    FDV_ERR_DIMS,            /* dimensions or frame count out of range       */
    FDV_ERR_MEM,             /* malloc failed                                */
    FDV_ERR_AUDIO_OPEN,      /* the .wav64 is not in the filesystem          */
    FDV_ERR_AUDIO_CHANNELS,  /* see the note on this one — it matters        */
} fdv_result_t;

typedef struct {
    const char *video_path;   /* "rom:/clip.fdv"; required                   */
    const char *audio_path;   /* "rom:/clip.wav64"; NULL for a silent clip   */
    int   audio_channel;      /* mixer channel fdv may use; default 0        */
    float audio_volume;       /* 0..1; default 0.85                          */
    bool  loop;               /* restart at the end instead of finishing     */
} fdv_config_t;

typedef struct {
    int width, height, fps, frames_total;
    int frames_decoded, frames_presented, frames_skipped;
    int32_t  drift_ms;             /* |video time - audio time|, worst so far */
    uint32_t last_decode_cycles;   /* VR4300 cycles, not CP0 counts           */
    uint32_t last_blit_cycles;
    uint32_t bytes_read;
} fdv_stats_t;

/** Sensible defaults: channel 0, volume 0.85, no loop. */
fdv_config_t fdv_config_default(void);

/**
 * Open a clip. On success *out is a player you own until fdv_close().
 *
 * IF YOU PASS A STEREO .wav64 THIS FAILS ON PURPOSE, with
 * FDV_ERR_AUDIO_CHANNELS, and it is the most important thing this library
 * does for you. A 2-channel VADPCM wav64 halts the RSP inside the first
 * mixer_poll() with "RSP ASSERTION FAILED (0xff01) - Invalid overlay /
 * Overlay 0x1 not registered", and the symptom is that your ROM prints its
 * init line, draws one frame, and then goes silent forever — which looks
 * exactly like a slow video decoder and is not. One bit of the asset header
 * separates working from RSP-down. Encode with `-ac 1` (tools/fdvenc.py does).
 */
fdv_result_t fdv_open(fdv_player_t **out, const fdv_config_t *cfg);

/** Free everything the player owns. Safe on NULL. */
void fdv_close(fdv_player_t *p);

/**
 * Advance the clip and draw it at (x, y) in dst.
 *
 * Decodes every frame that is due — possibly several, if the last frame took
 * a while — and blits only the newest. Returns true if it drew, false if the
 * clip is ahead of the clock (nothing to do) or finished. Never blocks and
 * never presents; display_show() stays yours.
 */
bool fdv_poll(fdv_player_t *p, surface_t *dst, int x, int y);

/**
 * Feed the mixer. Call at least once per frame, and ideally more often if
 * your frame is long: at 12 fps a frame is 83 ms while the audio buffer is a
 * few ms, so a slow game must pump per vblank's worth of samples rather than
 * once per rendered frame. No-op for a silent clip.
 */
void fdv_audio_pump(fdv_player_t *p);

/** True once the last frame has been decoded (never true when looping). */
bool fdv_finished(const fdv_player_t *p);

/** Stop playback and silence the channel. The player stays valid. */
void fdv_stop(fdv_player_t *p);

/** Restart from frame 0. */
void fdv_rewind(fdv_player_t *p);

void        fdv_get_stats(const fdv_player_t *p, fdv_stats_t *out);
const char *fdv_strerror(fdv_result_t r);

/**
 * FNV-1a over the decoded index plane — the same value tools/check_fdv.py
 * computes on the host. This is the receipt: it hashes what was DECODED, so a
 * player that reads the file correctly and decodes it wrongly fails it, where
 * a checksum of the file would pass.
 */
uint32_t fdv_frame_crc(const fdv_player_t *p);

#ifdef __cplusplus
}
#endif
#endif /* FDV64_H */
