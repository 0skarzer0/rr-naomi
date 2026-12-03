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

- 2026-12-03: repo creado. `build_rr.sh DISCO` hace los pasos 1-3 de abajo y se ha probado con el disco del usuario
  (en WSL, desde un clon con LF):
  - pista de datos (`.7z` → `.ecm` → `.bin` → ISO) con `tools/unecm.py` y `tools/bin2iso.py`; comprueba el sha1 de
    `PSX.EXE`;
  - rr-decomp en `3b42b36` + `decomp/rr-naomi.patch` + `tools/fixsrc.py` (34 `((T *)p)++` y 143 direcciones de la
    scratchpad): **los 407 ficheros del juego compilan con sh-elf-gcc 15** (`-fwrapv -fno-strict-aliasing`), 127 KB
    de código SH-4;
  - el parche: asignaciones anidadas que solo estaban para casar con GCC 2.5.7 (`m = i + (m = m + 1)`), y los
    `return` que faltan en 4 funciones (el valor que dejaba `$v0`, leído del ensamblador original);
  - `tools/psxsyms.py`: los datos se quedan en un array `psx_ram` de 2 MB que imita la RAM de la PlayStation
    (`D_80xxxxxx = psx_ram + offset` en `work/gen/psx_syms.ld`), y al arrancar se copian del `PSX.EXE` y se
    corrigen 254 punteros a RAM y 48 a funciones del juego (`work/gen/psx_relocs.c`). Los 18 punteros que splat ve
    y este no son falsos (`0x0000FFFF`). 61 punteros a funciones de PsyQ (tablas internas de sus bibliotecas) no
    hacen falta si PsyQ se sustituye entera.
  - Quedan **125 funciones de biblioteca** por dar (`work/gen/psyq_needed.txt`): las de PsyQ y unas pocas de libc.

## Siguiente

Paso 4: `port/` con PsyQ sobre KallistiOS hasta que arranque en Flycast. Orden: arranque (`psx_ram`, copiar y
relocalizar, llamar a `main`), CD (ficheros de la imagen), libgpu → PVR (primero solo la tabla de orden y los
polígonos planos), libgte, mando; el sonido y la música después.
