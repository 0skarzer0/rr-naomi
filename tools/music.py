#!/usr/bin/env python3
"""music.py DISC_DIR OUT.BIN : the CD audio of Ridge Racer for the NAOMI port (port/rr_music.c).

DISC_DIR is the user's disc (the same folder build_rr.sh takes): tracks 2-13 are the music, as files whose name says
"(Track NN)" (.ape, .wav, .flac, .bin... anything ffmpeg reads; a .bin is taken as raw CD audio). Each is decoded with
ffmpeg ($FFMPEG, or ffmpeg on the PATH; a Windows ffmpeg.exe works from WSL) to 22050 Hz stereo, then compressed to
IMA ADPCM with tools/adpcm.c (one byte per stereo frame: 22 KB a second).

OUT.BIN: "RRMU", u32 count, then count entries of 4 x u32 (CD track number, data offset, frames, 0), then the data.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

RATE = 22050


def winpath(p):
    """ffmpeg.exe run from WSL wants a Windows path"""
    try:
        return subprocess.check_output(["wslpath", "-w", p]).decode().strip()
    except (OSError, subprocess.CalledProcessError):
        return p


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    disc, out = sys.argv[1:]
    ffmpeg = os.environ.get("FFMPEG") or shutil.which("ffmpeg")
    if not ffmpeg:
        sys.exit("music.py: no ffmpeg (set FFMPEG)")
    win = ffmpeg.lower().endswith(".exe")
    tracks = {}
    for f in sorted(os.listdir(disc)):
        m = re.search(r"\(Track (\d+)\)", f)
        if m and int(m.group(1)) >= 2 and not f.endswith((".cue", ".7z", ".ecm")):
            tracks[int(m.group(1))] = os.path.join(disc, f)
    if not tracks:
        sys.exit("music.py: no audio tracks in " + disc)
    tmp = tempfile.mkdtemp()
    enc = os.path.join(tmp, "adpcm")
    subprocess.check_call(["gcc", "-O2", "-Wall", "-o", enc, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                                          "adpcm.c")])
    entries, data = [], bytearray()
    for t in sorted(tracks):
        src = tracks[t]
        raw, adp = os.path.join(tmp, "t.raw"), os.path.join(tmp, "t.adp")
        inp = ["-f", "s16le", "-ar", "44100", "-ac", "2"] if src.lower().endswith(".bin") else []
        cmd = [ffmpeg, "-v", "error", "-y"] + inp + ["-i", winpath(src) if win else src,
                                                    "-f", "s16le", "-ar", str(RATE), "-ac", "2", "-"]
        with open(raw, "wb") as o:
            subprocess.check_call(cmd, stdout=o)
        subprocess.check_output([enc, raw, adp, "-1"])
        a = open(adp, "rb").read()
        entries.append((t, len(data), len(a)))
        data += a
        print("track %2d: %6.1f s" % (t, len(a) / RATE), flush=True)
    hdr = b"RRMU" + struct.pack("<I", len(entries))
    base = len(hdr) + 16 * len(entries)
    for t, off, n in entries:
        hdr += struct.pack("<IIII", t, base + off, n, 0)
    open(out, "wb").write(hdr + data)
    shutil.rmtree(tmp)
    print(out, len(hdr) + len(data), "bytes")


if __name__ == "__main__":
    main()
