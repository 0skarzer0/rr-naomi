# rr-naomi

Ridge Racer (PlayStation, Namco, 1994) en la **NAOMI 2** (mueble del Crazy Taxi), a partir de la
[descompilación de kazuyette](https://github.com/kazuyette/rr-decomp): las 408 funciones del juego están en C y, al
compilarlas, dan el `PSX.EXE` original byte a byte. El método es el de
[fzerox-naomi](https://github.com/0skarzer0/fzerox-naomi): el juego se compila para el SH-4 contra una KallistiOS
parcheada para NAOMI (`NAOMI_HOST`) y [dc2naomi](https://github.com/0skarzer0/dc2naomi) lo empaqueta como imagen de
NAOMI.

**Estado (2026-12-03):** arranca y se juega **en la placa** (mueble de Crazy Taxi, volante y pedales): título,
demo, menú y carrera, a 30 cuadros/s (como en la PlayStation), con efectos y música. Las caras cercanas se dibujan
enteras con la perspectiva de la PowerVR en lugar de partirlas en trozos. Contador de cuadros por segundo arriba a la
derecha. Mandos: volante, gas y freno; palanca = arriba/abajo (marchas); START + palanca = B/A. Los 12 coches y el negro,
desbloqueados desde el principio; récords y opciones en la VMU (`RIDGERCR.SAV`). Plan y estado en
[docs/plan.md](docs/plan.md).

Uso (en WSL o Ubuntu): `D2N=ruta/a/dc2naomi bash build_rr.sh "CARPETA_DEL_DISCO"` → `build/rr_dc2naomict.bin`.

## Qué hace falta

- Tu disco: **Ridge Racer (Japón), SLPS-00001**. `PSX.EXE` con sha1 `31ec5d3616a0fdb456da27a984fc5b92259ff1f6`.
  En este repositorio no hay nada con copyright: ni el ejecutable, ni datos o música del disco, ni BIOS o imágenes.
- Para la música, ffmpeg (vale el `ffmpeg.exe` de Windows con `FFMPEG=`): las pistas de audio del disco se pasan una
  vez a `MUSIC.BIN`, que va en la imagen y nunca al repositorio. Sin ffmpeg (o con `NOMUSIC=1`) no hay música.
- Ubuntu 22.04 (vale WSL) con el dc-chain de KallistiOS en `/opt/toolchains/dc/sh-elf`, git, binutils-mips-linux-gnu,
  7z y python3 ≥ 3.10 con venv; KallistiOS 9926b70a con el parche `NAOMI_HOST` de
  [dkr-naomi](https://github.com/0skarzer0/dkr-naomi) (`KOS=`, por defecto `~/dkr-build/kos-dkr`) y, para la imagen,
  la KallistiOS `KOS_SUBARCH=naomi` del loader de dc2naomi (`KOS_NAOMI_ENV=`).

## Agradecimientos

- [kazuyette](https://github.com/kazuyette/rr-decomp): la descompilación de Ridge Racer y su runtime nativo
  (`tools/m0`, MIT), referencia del GTE, la GPU y el SPU.
- [splat](https://github.com/ethteck/splat), [maspsx](https://github.com/mkst/maspsx) y
  [decompals/old-gcc](https://github.com/decompals/old-gcc).
- [Neill Corlett](https://github.com/kidoz/ecm) (formato ECM, en el que viene la pista de datos del volcado).
- [KallistiOS](https://github.com/KallistiOS/KallistiOS): también su driver de sonido para la AICA y los streams.
- [Almar's Guides](https://almarsguides.com/retro/walkthroughs/ps1/games/ridgeracer/codebreaker/japan/): su código
  "Have All Cars" de la versión japonesa llevó a la variable del número de coches.
- [vr32x-naomi](https://github.com/0skarzer0/vr32x-naomi): la forma de la música (ADPCM en el disco, un hilo que llena
  un stream en modo directo) y `tools/adpcm.c`.
