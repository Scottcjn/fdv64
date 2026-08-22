/* SPDX-License-Identifier: MPL-2.0
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026 Scott Jarrett / Elyan Labs.
 */
/* fdv64.c — the FDV1 player.
 *
 * Extracted from the reference implementation in feverdream-n64/fmv, where it
 * was measured end to end on a 98-second clip: 1,175 of 1,175 frames
 * presented, 12.04 fps sustained against a 12 fps target, 84 ms worst-case A/V
 * drift, decode 5.83 ms and blit 4.20 ms against an 83 ms budget. Every design
 * note below that says "measured" means measured there; FINDINGS.md separates
 * what was re-measured after extraction from what is inherited.
 */

#include "fdv64.h"

#include <libdragon.h>
#include <stdlib.h>
#include <string.h>

#define FDV_MAGIC   "FDV1"
#define FDV_MAX_W   640
#define FDV_MAX_H   480
#define FDV_MAX_FR  65535

struct fdv_player_s {
    /* format */
    int w, h, fps, nframes, tile, tx, ty;
    uint32_t base;               /* byte offset of frame 0's payload      */
    uint16_t pal[256];           /* RGBA5551, straight from the file      */
    uint32_t *off;               /* nframes+1 payload offsets             */

    /* io + decode */
    int      fh;
    uint8_t *idx;                /* w*h index plane, the decoded frame    */
    uint8_t *buf;                /* one compressed frame                  */
    uint32_t bufcap;

    /* playback */
    int   next;                  /* next frame to decode                  */
    bool  finished, loop, stopped;
    int   presented, skipped;
    uint32_t bytes_read;
    uint32_t last_dec, last_blit;
    int32_t  worst_drift_ms;

    /* audio (optional) */
    bool     has_audio;
    wav64_t  wav;
    int      ch;
    float    vol;
    int      audio_hz;
};

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t rd32(const uint8_t *p)
{ return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline uint32_t cp0_count(void)
{ uint32_t v; asm volatile("mfc0 %0, $9" : "=r"(v)); return v; }

fdv_config_t fdv_config_default(void)
{
    fdv_config_t c;
    c.video_path = NULL;
    c.audio_path = NULL;
    c.audio_channel = 0;
    c.audio_volume = 0.85f;
    c.loop = false;
    return c;
}

const char *fdv_strerror(fdv_result_t r)
{
    switch (r) {
    case FDV_OK:                return "ok";
    case FDV_ERR_VIDEO_OPEN:    return "fdv64: cannot open the .fdv (is it in your DFS?)";
    case FDV_ERR_MAGIC:         return "fdv64: not an FDV1 file";
    case FDV_ERR_DIMS:          return "fdv64: dimensions or frame count out of range";
    case FDV_ERR_MEM:           return "fdv64: out of memory";
    case FDV_ERR_AUDIO_OPEN:    return "fdv64: cannot open the .wav64";
    case FDV_ERR_AUDIO_CHANNELS:
        return "fdv64: the .wav64 is STEREO and libdragon's mixer will halt the RSP "
               "on it (\"Overlay 0x1 not registered\") at the first mixer_poll. "
               "Re-encode mono: ffmpeg -ac 1, or use tools/fdvenc.py which does.";
    }
    return "fdv64: unknown error";
}

/* wav64's on-disk header. Only the channel count is load-bearing here, and it
 * is checked BEFORE wav64_open() gets a chance to hand a stereo waveform to
 * the mixer — the failure it prevents is an RSP halt, not a bad sound. */
typedef struct __attribute__((packed)) {
    char    id[4];
    int8_t  version, format, channels, nbits;
    int32_t freq, len, loop_len, start_offset;
} fdv_wav64_head_t;

static bool wav64_is_mono(const char *dfs_path, int *chan_out, int *hz_out)
{
    /* "rom:/x.wav64" -> "/x.wav64" for the DFS API. */
    const char *p = strstr(dfs_path, ":/");
    const char *dfs = p ? p + 1 : dfs_path;
    int fd = dfs_open(dfs);
    if (fd < 0) { *chan_out = -1; return false; }
    fdv_wav64_head_t h;
    memset(&h, 0, sizeof h);
    dfs_read(&h, 1, sizeof h, fd);
    dfs_close(fd);
    *chan_out = h.channels;
    if (hz_out) *hz_out = (int)h.freq;
    return h.channels == 1;
}

fdv_result_t fdv_open(fdv_player_t **out, const fdv_config_t *cfg)
{
    if (!out || !cfg || !cfg->video_path) return FDV_ERR_VIDEO_OPEN;
    *out = NULL;

    fdv_player_t *p = calloc(1, sizeof *p);
    if (!p) return FDV_ERR_MEM;
    p->fh = -1;

    const char *vp = strstr(cfg->video_path, ":/");
    p->fh = dfs_open(vp ? vp + 1 : cfg->video_path);
    if (p->fh < 0) { fdv_close(p); return FDV_ERR_VIDEO_OPEN; }

    uint8_t hdr[20];
    if (dfs_read(hdr, 1, 20, p->fh) != 20 || memcmp(hdr, FDV_MAGIC, 4) != 0) {
        fdv_close(p); return FDV_ERR_MAGIC;
    }
    p->w    = rd16(hdr + 4);  p->h  = rd16(hdr + 6);
    p->fps  = rd16(hdr + 8);  p->nframes = rd16(hdr + 10);
    p->tile = rd16(hdr + 12);
    p->tx   = rd16(hdr + 16); p->ty = rd16(hdr + 18);
    if (p->w <= 0 || p->h <= 0 || p->w > FDV_MAX_W || p->h > FDV_MAX_H ||
        p->nframes <= 0 || p->nframes > FDV_MAX_FR || p->tile <= 0 ||
        p->tx * p->tile != p->w || p->ty * p->tile != p->h) {
        fdv_close(p); return FDV_ERR_DIMS;
    }

    for (int i = 0; i < 256; i++) { uint8_t b[2]; dfs_read(b, 1, 2, p->fh); p->pal[i] = rd16(b); }

    p->off = malloc(sizeof(uint32_t) * (p->nframes + 1));
    p->idx = calloc(1, (size_t)p->w * p->h);
    if (!p->off || !p->idx) { fdv_close(p); return FDV_ERR_MEM; }
    for (int i = 0; i <= p->nframes; i++) { uint8_t b[4]; dfs_read(b, 1, 4, p->fh); p->off[i] = rd32(b); }
    p->base = 20 + 512 + 4u * (uint32_t)(p->nframes + 1);

    /* One decode buffer, sized to the largest frame in THIS file rather than
     * to a guess: the offset table already says how big that is. */
    uint32_t maxf = 0;
    for (int i = 0; i < p->nframes; i++) {
        uint32_t s = p->off[i + 1] - p->off[i];
        if (s > maxf) maxf = s;
    }
    p->bufcap = maxf ? maxf : 64;
    p->buf = malloc(p->bufcap);
    if (!p->buf) { fdv_close(p); return FDV_ERR_MEM; }

    p->loop = cfg->loop;
    p->ch   = cfg->audio_channel;
    p->vol  = cfg->audio_volume;

    if (cfg->audio_path) {
        int chan = 0, hz = 0;
        if (!wav64_is_mono(cfg->audio_path, &chan, &hz)) {
            fdv_close(p);
            /* Distinguish "no file" from "stereo file": the second one is the
             * trap this library exists to stop, and the caller's error message
             * should say which happened. */
            return (chan < 0) ? FDV_ERR_AUDIO_OPEN : FDV_ERR_AUDIO_CHANNELS;
        }
        p->audio_hz = hz > 0 ? hz : audio_get_frequency();
        wav64_open(&p->wav, cfg->audio_path);
        wav64_play(&p->wav, p->ch);
        mixer_ch_set_vol(p->ch, p->vol, p->vol);
        p->has_audio = true;
    }

    *out = p;
    return FDV_OK;
}

void fdv_close(fdv_player_t *p)
{
    if (!p) return;
    if (p->has_audio) mixer_ch_stop(p->ch);
    if (p->fh >= 0) dfs_close(p->fh);
    free(p->off); free(p->idx); free(p->buf);
    free(p);
}

/* Decode one frame into the index plane. Every frame passes through here in
 * order; only PRESENTATION is droppable, because each frame is a delta. */
static void decode_next(fdv_player_t *p)
{
    int i = p->next;
    uint32_t sz = p->off[i + 1] - p->off[i];
    if (sz > p->bufcap) sz = p->bufcap;
    dfs_seek(p->fh, (int)(p->base + p->off[i]), SEEK_SET);
    dfs_read(p->buf, 1, (int)sz, p->fh);
    p->bytes_read += sz;

    const uint8_t *q = p->buf;
    int ntiles = rd16(q); q += 2;
    const int T = p->tile, TX = p->tx, W = p->w;
    for (int t = 0; t < ntiles; t++) {
        int ti = rd16(q); q += 2;
        uint8_t *dst = p->idx + (size_t)(ti / TX) * T * W + (size_t)(ti % TX) * T;
        for (int r = 0; r < T; r++) { memcpy(dst, q, T); q += T; dst += W; }
    }
    p->next++;
}

/* Expand the index plane into the framebuffer. Two pixels per 32-bit store:
 * libdragon hands back an UNCACHED framebuffer (measured: 0xa0…), so every
 * store goes straight to RDRAM and halving their number is the whole
 * optimisation available. Clipped against the destination surface, so a caller
 * that asks for an off-screen position gets a partial draw rather than memory
 * corruption. */
static void blit(fdv_player_t *p, surface_t *dst, int x0, int y0)
{
    const int dw = dst->width, dh = dst->height, stride = dst->stride;
    uint8_t *base = (uint8_t *)dst->buffer;

    int sy0 = 0, sh = p->h;
    if (y0 < 0) { sy0 = -y0; sh += y0; y0 = 0; }
    if (y0 + sh > dh) sh = dh - y0;
    int sx0 = 0, sw = p->w;
    if (x0 < 0) { sx0 = -x0; sw += x0; x0 = 0; }
    if (x0 + sw > dw) sw = dw - x0;
    if (sw <= 0 || sh <= 0) return;

    const bool pair = ((x0 & 1) == 0) && ((sx0 & 1) == 0);
    for (int y = 0; y < sh; y++) {
        const uint8_t *src = p->idx + (size_t)(sy0 + y) * p->w + sx0;
        uint8_t *drow = base + (size_t)(y0 + y) * stride + (size_t)x0 * 2;
        int x = 0;
        if (pair) {
            uint32_t *d32 = (uint32_t *)drow;
            for (; x + 1 < sw; x += 2)
                *d32++ = ((uint32_t)p->pal[src[x]] << 16) | p->pal[src[x + 1]];
            drow = (uint8_t *)d32;
        }
        uint16_t *d16 = (uint16_t *)drow;
        for (; x < sw; x++) *d16++ = p->pal[src[x]];
    }

    if (((uintptr_t)dst->buffer & 0xE0000000u) != 0xA0000000u)
        data_cache_hit_writeback(dst->buffer, (uint32_t)(stride * dh));
}

bool fdv_poll(fdv_player_t *p, surface_t *dst, int x, int y)
{
    if (!p || p->stopped || (p->finished && !p->loop)) return false;

    int target;
    if (p->has_audio) {
        /* THE CLOCK: samples actually played. Not vblanks. */
        float pos = mixer_ch_get_pos(p->ch);
        target = (int)(pos * (float)p->fps / (float)p->audio_hz);
    } else {
        /* No audio to follow, so the field rate is the only clock there is.
         * Documented as the weaker mode: it drifts against nothing, because
         * there is nothing to drift against. */
        target = p->next;
    }
    if (target >= p->nframes) target = p->nframes - 1;

    int did = 0;
    uint32_t td = cp0_count();
    while (p->next <= target && p->next < p->nframes) { decode_next(p); did++; }
    p->last_dec = (cp0_count() - td) * 2;      /* CP0 ticks once per 2 cycles */
    if (did == 0) return false;
    if (did > 1) p->skipped += did - 1;

    uint32_t t0 = cp0_count();
    if (dst) blit(p, dst, x, y);
    p->last_blit = (cp0_count() - t0) * 2;
    p->presented++;

    if (p->has_audio) {
        int32_t vid_ms = (int32_t)(((int64_t)p->next * 1000) / p->fps);
        int32_t aud_ms = (int32_t)((mixer_ch_get_pos(p->ch) * 1000.0f) / p->audio_hz);
        int32_t d = vid_ms - aud_ms; if (d < 0) d = -d;
        if (d > p->worst_drift_ms) p->worst_drift_ms = d;
    }

    if (p->next >= p->nframes) {
        if (p->loop) fdv_rewind(p);
        else p->finished = true;
    }
    return true;
}

void fdv_audio_pump(fdv_player_t *p)
{
    if (!p || !p->has_audio) return;
    while (audio_can_write()) {
        short *b = audio_write_begin();
        mixer_poll(b, audio_get_buffer_length());
        audio_write_end();
    }
}

bool fdv_finished(const fdv_player_t *p) { return p ? p->finished : true; }

void fdv_stop(fdv_player_t *p)
{
    if (!p) return;
    p->stopped = true;
    if (p->has_audio) mixer_ch_stop(p->ch);
}

void fdv_rewind(fdv_player_t *p)
{
    if (!p) return;
    p->next = 0; p->finished = false; p->stopped = false;
    memset(p->idx, 0, (size_t)p->w * p->h);
    if (p->has_audio) { wav64_play(&p->wav, p->ch); mixer_ch_set_vol(p->ch, p->vol, p->vol); }
}

void fdv_get_stats(const fdv_player_t *p, fdv_stats_t *o)
{
    if (!p || !o) return;
    o->width = p->w; o->height = p->h; o->fps = p->fps;
    o->frames_total = p->nframes; o->frames_decoded = p->next;
    o->frames_presented = p->presented; o->frames_skipped = p->skipped;
    o->drift_ms = p->worst_drift_ms;
    o->last_decode_cycles = p->last_dec; o->last_blit_cycles = p->last_blit;
    o->bytes_read = p->bytes_read;
}

uint32_t fdv_frame_crc(const fdv_player_t *p)
{
    if (!p) return 0;
    uint32_t h = 2166136261u;
    int n = p->w * p->h;
    for (int i = 0; i < n; i++) h = (h ^ p->idx[i]) * 16777619u;
    return h;
}
