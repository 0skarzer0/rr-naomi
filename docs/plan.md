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

- 2026-12-03 (tarde): **arranca en Flycast** hasta la pantalla de título (bandera ondeando) y la demo, que corre por el
  túnel en 3D. Lo que lo hace posible (`build_rr.sh` pasos 5-6):
  - `tools/psyq2c.py`: las 77 funciones de PsyQ que solo calculan (GTE, primitivas, `AddPrim`, `rsin`…) traducidas de
    MIPS a C con `tools/recomp.py` y el GTE por software (`tools/m0/gte.c`) de rr-decomp; las 57 que tocan hardware
    escritas a mano en `port/` (`port/psyq/handwritten.txt`). Los 61 punteros a PsyQ que hay en los datos apuntan a
    esas funciones o a una trampa que avisa (en el SH-4 una dirección de código de la PlayStation es la ROM de
    arranque: la placa se reiniciaría).
  - `port/rr_cd.c` (la pista de datos en RAM), `port/rr_gpu.c` (la tabla de orden → listas OP/TR de la PVR, VRAM de
    la PlayStation emulada para las texturas de 4/8/16 bits, paletas por frame y, si se acaban, la página ya
    convertida a 16 bits), `port/rr_sys.c` (neGcon desde el mando de Dreamcast que da el residente, sin tarjeta, sin
    sonido).
  - Perfiles `rr` y `rr_dbg` en dc2naomi (`tools/games.py`), mapa de mandos `wheel`. Con `rr`, en Flycast: logo,
    "NOW LOADING" (el Galaxian), título con "PUSH START BUTTON" y la demo entera (coches, túnel, montaña). Con
    `rr_dbg` la pantalla de DIAG del residente sale cada pocos segundos (no es un cuelgue).
  - Fallo encontrado: `CdSearchFile` escribía 24 bytes por `CdlFILE` (son 20) y pisaba la dirección de retorno de la
    función que busca los 8 ficheros → salto a 0 → la BIOS de NAOMI arrancaba de nuevo. Para verlo: el registro del
    port también va a un anillo en RAM (`RRLOG!!`, `tools/ramlog.py`) y al puerto serie, y un Flycast local que avisa
    cuando el código de la RAM salta al área 0.

- 2026-12-03 (noche): **se juega en Flycast** con el mando: START pasa título y menú, cuenta atrás, el acelerador (I)
  lleva el coche a más de 100 km/h, adelanta y pasa el CHECKPOINT. Dos arreglos:
  - Paletas: los 64 bancos de la PVR (16 colores, o 256 en bloques de 16 desde arriba) se reparten de nuevo en cada
    frame, tras `pvr_wait_render_done()`; antes se acababan y casi todo iba a texturas de 16 bits en caché, y la
    carrera parecía parada (era lentísima). Ahora 0 desbordes.
  - Volante: el juego gira `twist - 128` (menos su zona muerta) hasta el máximo de la sensibilidad (25 por defecto,
    `func_8002E778`); el centro del mando (122 en Flycast) ya era girar un 16 % a la izquierda y el coche se iba al
    muro. El recorrido entero del volante se reparte ahora sobre ese máximo, con zona muerta propia; los extremos
    siguen dando izquierda/derecha en los menús.

- 2026-12-03 (placa, .251): arranca, pero sin sonido, a ~10 cuadros/s (el juego va a 30) y **se colgaba al ponerse
  verde el semáforo**. El registro leído en directo (`naomi_live`, `live.py` de naomi-pi-tools) daba un salto a
  `0x8c005245` ("ER" + NUL sobre una dirección de retorno). Con `RR_SSP=1 bash build_rr.sh` (el C del juego con
  `-fstack-protector-all`) salió el culpable: `func_8001D5D4` escribe el título de la canción con `sprintf` desde
  `buf + 20` en un `char buf[32]` y se pasa ("1 RIDGE RACER"); en la PlayStation pisaba huecos del marco, en el SH-4
  la dirección de retorno. Arreglo en `decomp/rr-naomi.patch` (`buf[96]`; se dibuja igual, cortado a 20). Flycast no
  lo veía antes porque su dynarec no comprueba saltos a direcciones impares.
  - Lentitud: las muestras de PC en la placa caen casi todas en el GTE por software (`rtp`, `gte_divide`, `mac123`…)
    y en los accesos a memoria del PsyQ traducido (`LW`/`SW`/`HOST`).

- 2026-12-03 (placa, .251, sin el usuario delante): **velocidad, efectos y música**.
  - GTE por software (`port/psyq/gte_fast.c`, metido en `gte_impl.c` por `tools/gteinline.py`): `rtp`/`rtpt` con un
    camino rápido en 32 bits cuando la matriz, la traslación y el offset lo permiten (se decide al escribirlos con
    CTC2, no en cada vértice), división con tabla `clz`, rotación con `mac.w`; `mat_vec` (MVMVA, la luz) igual. Lo que
    no cabe va al GTE exacto de siempre; una prueba en x86 (3 millones de casos) da 0 diferencias. Orden de funciones
    (`port/hot.txt`) con `rtpt` primero. Placa: juego 17-25 ms y conversión 4-6 ms por cuadro, **24-30 cuadros/s**
    (al empezar el día, ~10). Lo que queda está repartido (rtp ~50 %, `interp_far` 12 %, el subdivisor 10 %).
  - Efectos (`port/rr_snd.c`): el juego usa las voces sueltas de libsnd (`SsUtKeyOn`/`KeyOff`/`ChangePitch`/
    `SetVVol`). El banco (`RR.VH`/`RR.VB`) se pasa de PS-ADPCM a PCM16 en la RAM de sonido por encima de 2 MB (la de
    la NAOMI tiene 8; KallistiOS solo usa 2) y cada voz es un canal de la AICA del driver de KallistiOS
    (`AICA_CMD_CHAN`). Leído de vuelta en la placa: 0 palabras distintas.
  - Música (`port/rr_music.c`, `tools/music.py`): las pistas de audio del CD (2-13) en `MUSIC.BIN` (IMA ADPCM,
    22 050 Hz estéreo, 54 MB) hecho una vez con ffmpeg por `build_rr.sh` (`FFMPEG=`; `NOMUSIC=1` lo deja fuera). Un
    hilo propio lee por delante y llena un stream de KallistiOS en modo directo, como en vr32x-naomi. El juego pide
    pista con CdlSeekP + CdlPlay, pausa, para, funde con CdMix y espera el final con CdReady (CdlDataEnd). Placa: la
    demo pone la pista 8, 0 cortes, mismos tiempos por cuadro. La imagen pasa a 48 MB comprimida (28 s de envío).
  - Falta que alguien lo oiga: el registro dice que suena, nadie lo ha escuchado todavía.

- 2026-12-03 (placa, .251; el usuario: "la música funciona perfectamente"): **30 cuadros/s**, mandos y contador.
  - Mandos: mapa `wheelud` del residente (elección del usuario): palanca = arriba/abajo, que con el neGcon son las
    marchas (configuración 0 del juego, tabla `D_800742D8`: abajo sube de marcha, arriba baja); START + palanca = B/A
    (lo que antes hacía la palanca), START + freno/gas = R/L.
  - Contador de cuadros por segundo arriba a la derecha (`RR_FPS=0` lo quita): verde a 29 o más, amarillo desde 20.
  - Caché de instrucciones: el grupo de `hot.txt` iba detrás de todo el código, y cualquier cambio en otro fichero lo
    movía dentro de los 8 KB de la caché: hasta 6 ms más por cuadro sin tocar el GTE. Ahora va en un sitio fijo
    (`ALIGN(8192) + 0x11C0`, donde caía en la mejor disposición medida) y las medidas vuelven a ser comparables.
  - **La subdivisión** (`func_80044098`, en ensamblador, traducida): el juego parte cada cara cercana en hasta 16x16
    trozos (INTPL y RTPT de cada esquina) porque la GPU de la PlayStation pega las texturas sin perspectiva. Medido en
    placa sin ella: el juego de 17,8-25,5 a 10,6-16,2 ms. Ahora `psyq2c` manda las llamadas del juego a `rr_subdiv`
    (`port/psyq/gte_fast.c`): proyecta las cuatro esquinas y, si todas están delante de la cámara sin saturar, escribe
    un solo POLY_FT4 como lo escribiría la rutina sin subdividir (`RR_SUBCHK=1` los compara con ella: 0 diferencias en
    la demo; las esquinas van v0, v2, v1, v3) y guarda las cuatro SZ en una tabla; el índice viaja en los 5 bits que
    la GPU no lee encima de cada X e Y. `rr_gpu.c` da a esas esquinas z = 1/SZ y la PowerVR pega la textura con
    perspectiva (mejor que los trozos). Para que z quede libre, todos los polígonos van a la lista translúcida en el
    orden de la OT (autosort de KallistiOS apagado) y sin prueba de profundidad: el orden del pintor, exacto. El 98 %
    de las caras van enteras; las que cruzan el plano de la cámara siguen por la rutina.
  - Placa, demo: juego 10,9-17,4 ms, conversión 2,7-4,1 ms (antes 17,8-25,5 y 4,2-6,2): **30,0 cuadros/s en todas
    las ventanas de carrera** (medido con el reloj de la música; 60 en menús). Flycast: carrera, menús, marcador y
    pausa se ven bien.
- 2026-12-03, fallos que el usuario fotografió en el mueble (comparados con un vídeo de la PlayStation):
  - **Negro detrás del coche en la cámara de salida**: el juego hace un "letterbox" que se abre desde el centro
    estrechando el área de dibujo dentro de la OT (GP0 E3/E4). `rr_gpu.c` movía la imagen al origen de esa área (la
    escena salía arriba y el resto negro). Ahora E3/E4 solo recortan: la posición sale siempre del DrawEnv del cuadro,
    y lo dibujado con el recorte estrechado se tapa luego por fuera con negro (la PowerVR no recorta al píxel).
  - **Gradas, edificios rosas o blancos**: la ventana de texturas (GP0 E2), que se ignoraba. El juego repite con ella
    un trozo de una página (128x32, 32x32...) por polígonos grandes. Cada trozo, con su CLUT aplicada, es ahora una
    textura de su tamaño (caché de 32) que la PowerVR repite: u y v se dividen por el tamaño del trozo. Flycast: las
    gradas salen con público, como en la PlayStation.
  - **Líneas azules en la carretera**: no salen en Flycast. Lo probable: grietas donde una cara entera toca una que el
    juego trocea (sus esquinas van redondeadas al píxel, hasta medio píxel fuera del borde recto). Las caras enteras
    opacas crecen un píxel de pantalla por cada lado.
  - `RR_PORTDEFS="-DRR_GPULOG"` (en `build_rr.sh`) registra cada estado nuevo de dibujo (DrawEnv, DispEnv, E2-E5,
    órdenes desconocidas) una sola vez.
  - Placa, demo: sigue a 30 cuadros/s (en carrera sobra de 1,5 a 8 ms por cuadro esperando el VSync).

- 2026-12-03, segunda ronda de fotos (el usuario: "todo arreglado menos las líneas azules ... y el rectángulo gris y
  verde del cielo"):
  - **El rectángulo del cielo** solo sale en placa (en Flycast la misma toma está limpia): ocupa justo las dos filas
    de tiles de arriba y cuatro tiles de ancho. El juego deja muchos polígonos muy por encima de la pantalla (y hasta
    -2000) y a los lados; en la PowerVR llenaban las listas de los tiles de arriba. Ahora los que caen del todo fuera
    no se mandan (también ahorra trabajo), y la lista translúcida tiene bins de 32 con 8 bloques de reserva.
  - **Líneas azules**: a doble resolución se ven grietas de menos de un píxel de la PlayStation entre polígonos (el
    cielo detrás). Todos los polígonos opacos crecen un píxel de pantalla, no solo las caras enteras.
  - La GPU de la PlayStation descarta triángulos de más de 1023x511; ahora también aquí (no las caras enteras de
    `rr_subdiv`: la PlayStation las recibía troceadas, y sin esa excepción se abrían agujeros en la carretera).
  - Placa: 30 cuadros/s (en la peor ventana sobra 1 ms).
- 2026-12-04, **desbloqueos y VMU** (`port/rr_save.c`), lo que pidió el usuario:
  - Coches: el selector va del coche `-D_801D77D8` a `D_80173300 - 1` (`func_8001E470`). `D_80173300` vale 12 si se
    limpió el Galaxian de la carga (`D_801D35C8`) y 4 si no (`func_8001F0FC`); `D_801D77D8 = 1` es el coche negro,
    premio de la Contrarreloj (`func_8001483C`). Cada cuadro: 4 pasa a 12 y `D_801D77D8 = 1`. Flycast (con el coche
    forzado a -1, `RR_PORTDEFS=-DRR_TESTCAR=-1`): el negro sale en el selector y corre.
  - Partida: los 232 bytes que la versión de PlayStation guarda en la tarjeta (`func_800314BC` los llena,
    `func_80031668` los aplica: récords, mejores vueltas, circuitos ganados, opciones, el Galaxian, el negro) van a
    `RIDGERCR.SAV` de la VMU emulada. Se lee en el primer cuadro (`main` ya puso los valores de fábrica) y un hilo
    la escribe 2 s después del último cambio (sin contar lo último elegido, que cambia con la demo).
  - Placa: "save: written to the VMU", y el vigilante de la Pi la pasó a `dc-rr_dc2naomict.vmu`. 30 cuadros/s.

## Siguiente

2026-12-04: circuitos extra abiertos también (`D_801733C0 |= 0xF` cada cuadro), a petición del usuario.

1. **El rectángulo del cielo sigue en placa** (el usuario, 2026-12-04, con el descarte de polígonos fuera de pantalla
   y los bins de 32 ya puestos): no era (solo) eso. Siguientes pruebas, en placa, en la demo tras el puente colgante
   (coche rojo y amarillo juntos, cielo al fondo): (a) `pvr_get_stats` / tamaño usado del vertex buffer por cuadro
   (1 MB; ¿se llena?); (b) recortar en el SH-4 los polígonos que se salen mucho de la pantalla (vértices hasta ±2046 o
   y = -1126: la PowerVR real puede rasterizar mal coordenadas tan grandes; Flycast no); (c) descartar el polígono de
   cielo sospechoso con `RR_GPULOG` (`gl top`) y ver si desaparece. Pista: ocupa las dos filas de tiles de arriba.
2. **Las líneas azules siguen** con todos los opacos crecidos un píxel. Mirar si las grietas son entre polígonos
   semitransparentes o con textura de ventana (no crecen), o si es la rasterización de la PowerVR con vértices con
   decimales (probar redondear x/y a 1/16 de píxel antes de mandarlos).
3. Que el usuario confirme el coche negro y que los récords siguen tras apagar.
