/*
 * main.c - start-up: the PlayStation's RAM from PSX.EXE, the data track, video, then the game's own main().
 * The disc (build_rr.sh) holds 1ST_READ.BIN (this program), PSX.EXE and DATA.ISO (the data track, 2048-byte
 * sectors), both from the user's own Ridge Racer.
 */
#include <kos.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "rr.h"

KOS_INIT_FLAGS(INIT_DEFAULT);

/* The log also goes to a ring in RAM ("RRLOG" + write position + text), to be read from a memory dump (Flycast
 * DUMP=1, tools/ramlog.py) or from the board with pk.py: the screen console of dc2naomi shows only the last lines. */
#define LOGSZ 0x10000
struct rr_logring { char magic[8]; uint32_t pos; char text[LOGSZ]; };
struct rr_logring rr_logring = { "RRLOG!!", 0, { 0 } };

/* Only rr_fatal's message, and every line in RR_LOGOUT=1 builds, also goes to stdout (the serial port): written
 * there by polling, a line took some 7 ms, a frame's hitch every time the statistics were logged. */
static void log_v(const char *fmt, va_list ap, int out)
{
    char line[256];
    int n = vsnprintf(line, sizeof line, fmt, ap), i;

    if (n > (int) sizeof line - 1)
        n = sizeof line - 1;
    for (i = 0; i < n; i++)
        rr_logring.text[rr_logring.pos++ % LOGSZ] = line[i];
#ifndef RR_LOGOUT
    if (out)
#endif
        fputs(line, stdout);
}

void rr_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_v(fmt, ap, 0);
    va_end(ap);
}

void rr_fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_v(fmt, ap, 1);
    va_end(ap);
    for (;;)
        thd_sleep(1000);
}

#ifdef RR_SSP
/* RR_SSP=1 bash build_rr.sh: the game's C built with -fstack-protector-all. A function that writes past its locals
 * says where it is (the return address points into it) instead of returning to rubbish. */
uintptr_t __stack_chk_guard = 0x5A3C0FF1;
void __stack_chk_fail(void)
{
    rr_fatal("rr: stack smashed, in the function at %08lX\n", (unsigned long) __builtin_return_address(0));
}
#endif

static void *load_whole(const char *path, uint32_t *size)
{
    file_t f = fs_open(path, O_RDONLY);
    void *buf;
    ssize_t n;

    if (f < 0)
        rr_fatal("rr: missing %s\n", path);
    *size = (uint32_t) fs_total(f);
    buf = malloc(*size);
    if (buf == NULL)
        rr_fatal("rr: no memory for %s (%lu bytes)\n", path, (unsigned long) *size);
    n = fs_read(f, buf, *size);
    fs_close(f);
    if (n != (ssize_t) *size)
        rr_fatal("rr: short read of %s\n", path);
    return buf;
}

int main(int argc, char **argv)
{
    uint32_t size;
    void *exe;
    int r;

    (void) argc;
    (void) argv;
    if (getenv("RR_NOSCIF") == NULL) dbgio_dev_select("scif");   /* (debug) KallistiOS messages, e.g. an exception, on the serial port */
    rr_log("rr: Ridge Racer (rr-naomi), start\n");
    exe = load_whole("/cd/PSX.EXE", &size);
    if ((r = psx_load_exe(exe, size)) != 0)
        rr_fatal("rr: PSX.EXE is not SLPS-00001 (%d)\n", r);
    free(exe);
    if (rr_cd_init("/cd/DATA.ISO") != 0)
        rr_fatal("rr: bad DATA.ISO\n");
    rr_music_init();
    rr_gpu_init();
    rr_prof_init();
    rr_mmu_init();
    rr_log("rr: into the game\n");
    rr_game_main();
    rr_fatal("rr: the game returned\n");
}
