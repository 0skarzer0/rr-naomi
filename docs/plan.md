# Plan de rr-naomi

## Punto de partida (2026-12-03)

- Disco del usuario: `ridgeracer/Ridge Racer (J) [SLPS-00001]` en su carpeta de juegos. Pista 1 en `.7z` con `.ecm`
  dentro (MODE2/2352, 1559 sectores); pistas 2-13 de audio en `.ape` (Monkey's Audio), ~300 MB comprimidas, ~520 MB
  en PCM.
- Ficheros de la pista de datos (ISO9660, volumen `RIDGERACER`): `PSX.EXE` (425 984), `MAP.RRM`, `OBJ.RRO`,
  `TEX0..4.TMS`, `RR.VH`/`RR.VB` (banco de sonido), `IDX.HED`. Unos 3 MB en total.
- `rr-decomp` @ `3b42b36`: `tools/setup.py` + `build.py` con GCC 2.5.7 dan `build/PSX.EXE` con el sha1 original
  (408/408 funciones en C, sin ensamblador en `src/`).

## Lo que hay que resolver

1. **Compilar el C del juego con sh-elf-gcc.** Son ficheros de una función, con tipos y `extern` propios (estilo
   m2c). Mismo orden de bytes que el SH-4 (little-endian) y punteros de 32 bits.
2. **La scratchpad** de la PlayStation (`0x1F800000`, 1 KB): unos 140 usos como dirección literal en el C. Se
   sustituyen por un array (`SCRATCH`) con un parche mecánico.
3. **Datos y bss:** `asm/data/*.s` (sintaxis de splat) pasan a datos enlazables para el SH-4. Punteros dentro de los
   datos: 195 ya simbolizados por splat y ~147 palabras crudas `0x800xxxxx` que hay que relocalizar.
4. **PsyQ** (unas 120 funciones llamadas desde el juego, muchas sin nombre: `m0_symbol_addrs.txt` y
   `RENDERER_NOTES.md` de rr-decomp dan nombres):
   - libgpu (`AddPrim`, `SetPolyFT4`, `SetSprt`, `GetTPage`, `SetDrawMode`…): tabla de orden (OT) → PVR.
   - libgte (`rsin`/`rcos`, `RotTransPers`, `RDG_*`, `FlipRotMatrixX`…): GTE por software (referencia:
     `tools/m0/gte.c` de rr-decomp).
   - libsnd (`Ss*`, `RR.VH`/`RR.VB`) → AICA; libcd (`CdRead`, `CdControl`, `CdGetToc2`…) → ficheros de la imagen;
     música CD-DA → ADPCM en streaming; libpad (`InitPAD`) → volante y pedales como un neGcon.
5. **Imagen de NAOMI:** perfil en `tools/games.py` de dc2naomi, como `fzerox`.

## Diario

- 2026-12-03: repo creado; inventario de PsyQ y de punteros.
