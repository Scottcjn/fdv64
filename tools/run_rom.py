#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026 Scott Jarrett / Elyan Labs.
"""Run a ROM under ares headless and capture what it prints over IS-Viewer.

Used by `make check` in example/. Timestamps every line with the host clock.

Lifted, deliberately, from ~/legend-of-elya-n64/scripts/ares_rate_run.py: the
operating notes below were paid for by that port and there is no reason to
rediscover them here.

  * a pty, not a pipe.  ares writes the IS-Viewer text to stdout with the C
    library's default buffering; redirected to a pipe that is BLOCK buffered,
    so nothing appears until exit and every line lands with the same apparent
    timestamp.  A pty makes it line buffered.
  * flatpak CANNOT see /tmp -- the ROM must live under $HOME.
  * ares loses stdout on SIGTERM.  Send SIGINT.
  * ares validates the IPL2 checksum, so the ROM must be a stock libdragon
    build (n64.mk's chksum64 step handles it).
  * only ever kill OUR process group.  A bare `pkill -x ares` kills every
    emulator on the box, including sibling agents' runs.

That host timestamp is the third clock:
    CP0 COUNT   emulated CPU cycles/2   (printed by the ROM)
    VI vblank   emulated field rate     (printed by the ROM)
    host clock  real seconds            (added here)

Usage:  run_rom.py <rom.z64> <logfile> [marker] [timeout_s]
"""
import os
import pty
import select
import signal
import subprocess
import sys
import time

ARES = ["flatpak", "run", "dev.ares.ares", "--system", "Nintendo 64",
        "--no-file-prompt",
        "--setting", "Video/Driver=None",
        "--setting", "Audio/Driver=None"]


def main() -> int:
    rom = os.path.abspath(sys.argv[1])
    logpath = os.path.abspath(sys.argv[2])
    marker = sys.argv[3] if len(sys.argv) > 3 else "FDV_SELFTEST_DONE"
    timeout = float(sys.argv[4]) if len(sys.argv) > 4 else 900.0

    if not rom.startswith(os.path.expanduser("~")):
        print(f"REFUSING: ROM must live under $HOME, flatpak cannot see {rom}")
        return 2

    master, slave = pty.openpty()
    proc = subprocess.Popen(
        ["xvfb-run", "-a"] + ARES + [rom],
        stdout=slave, stderr=slave, stdin=subprocess.DEVNULL,
        close_fds=True, start_new_session=True)
    os.close(slave)

    t0 = time.time()
    buf = b""
    lines = []
    # Flush every line to disk as it arrives.  The inherited runner accumulated
    # everything in memory and wrote the log once, at the end -- fine for a
    # two-minute probe, useless for a 98-second video ROM where the question
    # during the run is "is it playing or is it wedged?" and the answer arrives
    # only after the timeout either way.
    live = open(logpath, "w", buffering=1)
    saw = False
    try:
        while True:
            if time.time() - t0 > timeout:
                lines.append((time.time() - t0, "HOST TIMEOUT"))
                break
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(master, 65536)
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    text = raw.decode("utf-8", "replace").rstrip("\r")
                    lines.append((time.time() - t0, text))
                    live.write(f"{time.time() - t0:10.3f}  {text}\n")
                    if marker in text:
                        saw = True
                if saw:
                    break
            elif proc.poll() is not None:
                break
    finally:
        for sig in (signal.SIGINT, signal.SIGKILL):
            if proc.poll() is not None:
                break
            try:
                os.killpg(os.getpgid(proc.pid), sig)
            except ProcessLookupError:
                break
            for _ in range(30):
                if proc.poll() is not None:
                    break
                time.sleep(0.1)
        try:
            os.close(master)
        except OSError:
            pass

    live.close()
    with open(logpath, "w") as fh:
        for dt, text in lines:
            fh.write(f"{dt:10.3f}  {text}\n")
    with open(logpath) as fh:
        sys.stdout.write(fh.read())
    return 0 if saw else 1


if __name__ == "__main__":
    sys.exit(main())
