#!/bin/bash
# build_rr.sh DISC_DIR -- Ridge Racer (SLPS-00001) for NAOMI, from the user's own disc.
#   DISC_DIR: the folder with the .cue and the tracks (track 1 as .bin, .bin.ecm or a .7z with either inside).
# Everything taken from the disc goes to $WORK (default ./work), never into the repository.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
DISC=${1:?usage: build_rr.sh DISC_DIR}
SRC=$(realpath "$DISC")
WORK=${WORK:-$HERE/work}
SHBIN=${SHBIN:-/opt/toolchains/dc/sh-elf/bin}
KOS=${KOS:-$HOME/dkr-build/kos-dkr}                  # KallistiOS 9926b70a + NAOMI_HOST (as in dkr-naomi / fzerox-naomi)
KOS_NAOMI_ENV=${KOS_NAOMI_ENV:-/opt/toolchains/dc/kos-naomi/environ.sh}  # KOS_SUBARCH=naomi, for the dc2naomi loader
# D2N: a dc2naomi clone; if given, step 6 also makes the NAOMI image ($OUT, profile $PROFILE, default rr)
# FFMPEG: an ffmpeg (a Windows ffmpeg.exe works from WSL; default: the one on the PATH) for the music: tracks 2-13 to
#   $WORK/MUSIC.BIN once (tools/music.py, ~54 MB), put on the disc. NOMUSIC=1 leaves it off (quicker to send).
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
CFLAGS="-O2 -m4-single -ml -std=gnu89 -fno-strict-aliasing -fwrapv -ffunction-sections -w -I$WORK/rr-decomp/include -include $HERE/port/include/rr_port.h"
SSP=""; [ -n "${RR_SSP:-}" ] && SSP="-fstack-protector-all -DRR_SSP" && CFLAGS="$CFLAGS $SSP"   # stack overrun check
# include_asm.h assembles include/labels.inc by a relative path
(cd "$WORK/rr-decomp" && ls "$WORK"/src/*.c | xargs -P "$(nproc)" -I{} sh -c '"$0"/sh-elf-gcc '"$CFLAGS"' -c -o "$1"/$(basename {} .c).o {}' "$SHBIN" "$OBJ")
"$SHBIN"/sh-elf-ld -EL -m shlelf -r -o "$WORK/obj/game.o" "$OBJ"/*.o
"$SHBIN"/sh-elf-nm -u "$WORK/obj/game.o" | awk '{print $2}' | sed 's/^_//' > "$WORK/obj/undef.txt"

# 4. Data symbols and pointer relocations, from this PSX.EXE.
python3 "$HERE/tools/psxsyms.py" "$WORK/disc/PSX.EXE" "$WORK/rr-decomp" "$WORK/obj/undef.txt" "$WORK/gen"
grep -v '^D_' "$WORK/obj/undef.txt" > "$WORK/gen/psyq_needed.txt" || true
echo "game.o: $("$SHBIN"/sh-elf-size "$WORK/obj/game.o" | tail -1 | awk '{print $1}') bytes of code;" \
     "$(wc -l < "$WORK/gen/psyq_needed.txt") library functions still to provide (work/gen/psyq_needed.txt)"

# 5. PsyQ: the libraries that only compute, translated from the MIPS (psyq2c, with rr-decomp's recompiler and
#    GTE); the ones that touch the hardware, by hand in port/. Then KallistiOS, the link and 1ST_READ.BIN.
set +u; source "$KOS/environ.sh"; set -u
G=$WORK/gen; B=$WORK/obj/port; rm -rf "$B"; mkdir -p "$B"
rm -f "$G/gte.c"; python3 "$HERE/tools/gteinline.py" "$WORK/rr-decomp/tools/m0" "$G"
(cd "$WORK/rr-decomp" && "$WORK/venv/bin/python3" "$HERE/tools/psyq2c.py" "$WORK/rr-decomp" "$G/psyq_needed.txt" \
    "$HERE/port/psyq/handwritten.txt" "$G/psyq.c" --ptrs "$G/psyq_ptrs.txt")
CC=$KOS_CC_BASE/bin/$KOS_CC_PREFIX-gcc
OC=$KOS_CC_BASE/bin/$KOS_CC_PREFIX-objcopy
GENFLAGS="$KOS_CFLAGS ${RR_ALIGNCHK:+-DRR_ALIGNCHK} ${RR_NOMMU:+-DRR_NOMMU} ${RR_PROF:+-DRR_PROF} ${RR_SUBCHK:+-DRR_SUBCHK} ${RR_GENOPT:--Os} -ffunction-sections -w -fno-strict-aliasing -fwrapv -I$HERE/port/psyq -I$G"
for f in psyq psx_relocs; do $CC $GENFLAGS -c "$G/$f.c" -o "$B/$f.o"; done
for f in "$HERE"/port/*.c; do $CC $KOS_CFLAGS $SSP ${RR_CHECK:+-DRR_CHECK} ${RR_PROF:+-DRR_PROF} ${RR_PROF_CONV:+-DRR_PROF_CONV} ${RR_NOMMU:+-DRR_NOMMU} ${RR_LOGOUT:+-DRR_LOGOUT} ${RR_PORTDEFS:-} -O2 -Wall -Wno-unused -I"$HERE/port" -c "$f" -o "$B/$(basename "$f" .c).o"; done
# the game's main (and its __main) become rr_game_main: KallistiOS's main is ours
$OC --redefine-sym _main=_rr_game_main --redefine-sym ___main=_rr_game___main "$WORK/obj/game.o" "$B/game.o"
# the hot functions together (port/hot.txt)
HOT=$(grep -v '^#' "$HERE/port/hot.txt" | awk 'NF{printf " --rename-section .text.%s=.text.hot.%02d", $1, NR}')
for o in "$B/game.o" "$B/psyq.o"; do $OC $HOT "$o"; done
# at a fixed place in the cache's 8 KB (0x11C0, where it fell in the best layout measured on the board, 2026-12-03):
# it no longer moves with the size of the code before it (a change anywhere else used to move it, and the game's
# time by up to 6 ms; at 0 it is 6 ms slower)
printf 'SECTIONS { .text.hot ALIGN(8192) + 0x11C0 : { *(SORT(.text.hot.*)) } } INSERT AFTER .text;
' > "$G/hot.ld"   # KallistiOS's script has no .text.hot
$CC $KOS_LDFLAGS -o "$WORK/rr.elf" "$B"/*.o "$G/psx_syms.ld" -Wl,-T,"$G/hot.ld" $KOS_LIBS -lm 2> "$WORK/link.log" ||
  { grep -m60 "undefined reference\|error" "$WORK/link.log" | sed 's/.*undefined reference to/  missing/' | sort -u; exit 1; }
"$KOS_CC_BASE/bin/$KOS_CC_PREFIX-nm" "$WORK/rr.elf" | awk '/ _end$| _psx_ram$/{print "  " $3 " = 0x" $1}'

# 6. The disc as files (dc2naomi's "rebuild" layout) and the NAOMI image.
DISC=$WORK/naomi-disc; rm -rf "$DISC"; mkdir -p "$DISC"
[ -x "$KOS/utils/makeip/makeip" ] || make -C "$KOS/utils/makeip"
"$KOS/utils/makeip/makeip" "$HERE/ip.txt" "$DISC/IP.BIN" >/dev/null
$OC -O binary -R .stack "$WORK/rr.elf" "$DISC/1ST_READ.BIN"
cp "$WORK/disc/PSX.EXE" "$DISC/"; cp "$WORK/disc/data.iso" "$DISC/DATA.ISO"
if [ -z "${NOMUSIC:-}" ]; then
  if [ ! -s "$WORK/MUSIC.BIN" ] && { [ -n "${FFMPEG:-}" ] || command -v ffmpeg >/dev/null; }; then
    python3 -I "$HERE/tools/music.py" "$SRC" "$WORK/MUSIC.BIN"
  fi
  if [ -s "$WORK/MUSIC.BIN" ]; then cp "$WORK/MUSIC.BIN" "$DISC/"; else echo "no MUSIC.BIN (no ffmpeg: set FFMPEG): no music"; fi
fi
ls -la "$DISC"
if [ -n "${D2N:-}" ]; then
  OUT=$(realpath -m "${OUT:-$HERE/build/${PROFILE:-rr}_dc2naomict.bin}"); mkdir -p "$(dirname "$OUT")"
  (cd "$D2N" && set +u && source "$KOS_NAOMI_ENV" && REBUILD=1 ./build.sh "${PROFILE:-rr}" "$DISC" "$OUT")
fi
