/* SPDX-License-Identifier: MPL-2.0
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026 Scott Jarrett / Elyan Labs.
 */
/* fdv64 example — the smallest ROM that plays a clip.
 *
 * This is deliberately the whole thing: if you can read this file you can put
 * video in your game. Everything fdv64 needs from you is in main() before the
 * loop, and the loop itself is four lines.
 *
 * The clip is the Elyan Labs logo animation, Scott's own and freely
 * shareable — see ../README.md.
 */

#include <libdragon.h>
#include <stdio.h>
#include "../src/fdv64.h"

/* libdragon replaced controller.h's API with joypad.h partway through its
 * life, and homebrew toolchains in the wild are on both sides of that line.
 * fdv64 itself touches neither; this is only the example's START toggle. */
#if __has_include(<joypad.h>)
  #define FDV_EX_NEWPAD 1
#else
  #define FDV_EX_NEWPAD 0
#endif

static void pad_init(void)
{
#if FDV_EX_NEWPAD
    pad_init();
#else
    controller_init();
#endif
}

static bool pad_start_pressed(void)
{
#if FDV_EX_NEWPAD
    joypad_poll();
    return joypad_get_buttons_pressed(JOYPAD_PORT_1).start;
#else
    controller_scan();
    return get_keys_down().c[0].start;
#endif
}

int main(void)
{
    /* --- what YOUR game owns ------------------------------------------- */
    display_init(RESOLUTION_320x240, DEPTH_16_BPP, 2, GAMMA_NONE, FILTERS_RESAMPLE);
    debug_init_isviewer();   /* so libdragon's own asserts are visible; a
                              * silent hang is the worst way to learn this */
    dfs_init(DFS_DEFAULT_LOCATION);
    timer_init();
    rspq_init();             /* REQUIRED for audio: the mixer runs on the RSP.
                              * If your game calls rdpq_init() you get this
                              * for free and can drop the line. */
    audio_init(22050, 4);    /* must match the .wav64's rate */
    mixer_init(2);
    pad_init();

    /* --- what fdv64 owns ------------------------------------------------ */
    fdv_config_t cfg = fdv_config_default();
    cfg.video_path = "rom:/elyan.fdv";
    cfg.audio_path = "rom:/elyan.wav64";
#ifdef FDV_EX_SELFTEST
    cfg.loop       = false;      /* play once, then report */
#else
    cfg.loop       = true;
#endif

    fdv_player_t *v = NULL;
    fdv_result_t r = fdv_open(&v, &cfg);
    if (r != FDV_OK) {
        /* fdv_strerror() on FDV_ERR_AUDIO_CHANNELS tells you exactly what to
         * do about the stereo trap, which is the one failure that otherwise
         * presents as an unexplained freeze. */
        console_init();
        console_set_render_mode(RENDER_MANUAL);
        while (1) {
            console_clear();
            printf("\nfdv64 example\n\n%s\n", fdv_strerror(r));
            console_render();
        }
    }

    fdv_stats_t st;
    fdv_get_stats(v, &st);
    debugf("fdv64: %dx%d %d fps, %d frames\n", st.width, st.height, st.fps, st.frames_total);

    /* Centre it, whatever size the clip turned out to be. */
    const int x = (320 - st.width) / 2, y = (240 - st.height) / 2;

    /* --- selftest mode --------------------------------------------------
     * `make check` builds with -DFDV_EX_SELFTEST, which plays the clip once,
     * prints the receipts tools/check_fdv.py grades, and halts. The same
     * three lines in your own game give you the same verification. */
#ifdef FDV_EX_SELFTEST
    {
        int crc_at[3] = { 0, st.frames_total / 2, st.frames_total - 1 };
        int ci = 0;
        fdv_config_t once = cfg; (void)once;
        fdv_rewind(v);
        while (!fdv_finished(v)) {
            surface_t *fb = display_get();
            bool drew = fdv_poll(v, fb, x, y);
            display_show(fb);
            fdv_audio_pump(v);
            if (drew) {
                fdv_get_stats(v, &st);
                while (ci < 3 && st.frames_decoded - 1 == crc_at[ci]) {
                    debugf("FDVCRC frame=%d fnv=%08lx\n", crc_at[ci],
                           (unsigned long)fdv_frame_crc(v));
                    ci++;
                }
            }
        }
        fdv_get_stats(v, &st);
        debugf("FDVSYNC frames=%d fps=%d samples=%d hz=%d\n",
               st.frames_decoded, st.fps,
               (int)(mixer_ch_get_pos(cfg.audio_channel)), 22050);
        debugf("FDVSTAT presented=%d skipped=%d drift_ms=%ld bytes=%lu\n",
               st.frames_presented, st.frames_skipped, (long)st.drift_ms,
               (unsigned long)st.bytes_read);
        debugf("FDV_SELFTEST_DONE\n");
        while (1) {}
    }
#endif

    bool hud = false;
    while (1) {
        if (pad_start_pressed()) hud = !hud;

        surface_t *fb = display_get();

        /* --- the entire integration ------------------------------------ */
        fdv_poll(v, fb, x, y);

        if (hud) {
            fdv_get_stats(v, &st);
            char line[64];
            graphics_set_color(0xFFFFFFFF, 0x00000000);
            sprintf(line, "fdv64 %dx%d %dfps", st.width, st.height, st.fps);
            graphics_draw_text(fb, 8, 8, line);
            sprintf(line, "frame %d/%d skipped %d", st.frames_decoded,
                    st.frames_total, st.frames_skipped);
            graphics_draw_text(fb, 8, 18, line);
            sprintf(line, "drift %ldms", (long)st.drift_ms);
            graphics_draw_text(fb, 8, 28, line);
            sprintf(line, "dec %luus blit %luus",
                    (unsigned long)(st.last_decode_cycles / 93),
                    (unsigned long)(st.last_blit_cycles / 93));
            graphics_draw_text(fb, 8, 38, line);
        }

        display_show(fb);        /* YOU present */
        fdv_audio_pump(v);       /* feed the mixer */
    }
}
