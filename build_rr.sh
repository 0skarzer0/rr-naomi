#!/bin/bash
# build_rr.sh DISC_DIR -- Ridge Racer (SLPS-00001) for NAOMI, from the user's own disc.
#   DISC_DIR: the folder with the .cue and the tracks (track 1 as .bin, .bin.ecm or a .7z with either inside).
# Everything taken from the disc goes to $WORK (default ./work), never into the repository.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
DISC=${1:?usage: build_rr.sh DISC_DIR}
WORK=${WORK:-$HERE/work}
SHBIN=${SHBIN:-/opt/toolchains/dc/sh-elf/bin}
DECOMP_URL=https://github.com/kazuyette/rr-decomp.git
DECOMP_REV=3b42b36
EXE_SHA1=31ec5d3616a0fdb456da27a984fc5b92259ff1f6
mkdir -p "$WORK"

# 1. Data track -> PSX.EXE and the game's files.
if [ ! -f "$WORK/disc/PSX.EXE" ]; then
  mkdir -p "$WORK/disc"
  t1=$(ls "$DISC"/*"Track 01"* "$DISC"/*"Track 1)"* 2>/dev/null | head -1 || true)
  [ -n "$t1" ] || { echo "no track 1 in $DISC"; exit 1; }
  case "$t1" in
    *.7z) (cd "$WORK/disc" && 7z x -y "$t1" >/dev/null); t1=$(ls "$WORK"/disc/*.bin* | head -1) ;;
  esac
  case "$t1" in
    *.ecm) python3 -I "$HERE/tools/unecm.py" "$t1" "$WORK/disc/track01.bin"; t1="$WORK/disc/track01.bin" ;;
  esac
  python3 -I "$HERE/tools/bin2iso.py" "$t1" "$WORK/disc/data.iso" "$WORK/disc" >/dev/null
fi
echo "$EXE_SHA1  $WORK/disc/PSX.EXE" | sha1sum -c --quiet || { echo "PSX.EXE is not SLPS-00001"; exit 1; }

# 2. The decompilation, at the commit this port was made against, with our patch.
if [ ! -d "$WORK/rr-decomp/.git" ]; then
  git clone -q "$DECOMP_URL" "$WORK/rr-decomp"
fi
git -C "$WORK/rr-decomp" checkout -q -f "$DECOMP_REV"
git -C "$WORK/rr-decomp" clean -qfd src
git -C "$WORK/rr-decomp" apply "$HERE/decomp/rr-naomi.patch"
cp "$WORK/disc/PSX.EXE" "$WORK/rr-decomp/"
if [ ! -d "$WORK/rr-decomp/asm" ]; then
  python3 -m venv "$WORK/venv"
  (cd "$WORK/rr-decomp" && "$WORK/venv/bin/python3" tools/setup.py)
fi

# 3. The game's C for the SH-4.
OBJ=$WORK/obj/game; rm -rf "$OBJ" "$WORK/src"; mkdir -p "$OBJ"
python3 "$HERE/tools/fixsrc.py" "$WORK/rr-decomp/src/fn" "$WORK/src"
CFLAGS="-O2 -m4-single -ml -std=gnu89 -fno-strict-aliasing -fwrapv -w -I$WORK/rr-decomp/include -include $HERE/port/include/rr_port.h"
# include_asm.h assembles include/labels.inc by a relative path
(cd "$WORK/rr-decomp" && ls "$WORK"/src/*.c | xargs -P "$(nproc)" -I{} sh -c '"$0"/sh-elf-gcc '"$CFLAGS"' -c -o "$1"/$(basename {} .c).o {}' "$SHBIN" "$OBJ")
"$SHBIN"/sh-elf-ld -EL -m shlelf -r -o "$WORK/obj/game.o" "$OBJ"/*.o
"$SHBIN"/sh-elf-nm -u "$WORK/obj/game.o" | awk '{print $2}' | sed 's/^_//' > "$WORK/obj/undef.txt"

# 4. Data symbols and pointer relocations, from this PSX.EXE.
python3 "$HERE/tools/psxsyms.py" "$WORK/disc/PSX.EXE" "$WORK/rr-decomp" "$WORK/obj/undef.txt" "$WORK/gen"
grep -v '^D_' "$WORK/obj/undef.txt" > "$WORK/gen/psyq_needed.txt" || true
echo "game.o: $("$SHBIN"/sh-elf-size "$WORK/obj/game.o" | tail -1 | awk '{print $1}') bytes of code;" \
     "$(wc -l < "$WORK/gen/psyq_needed.txt") library functions still to provide (work/gen/psyq_needed.txt)"
# 5. (to do) port/: PsyQ on KallistiOS, link, disc image with dc2naomi.
