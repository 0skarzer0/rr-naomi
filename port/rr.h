/* rr.h - what the parts of the port (compiled with KallistiOS's headers) share. */
#ifndef RR_H
#define RR_H
#include <stdint.h>

extern uint8_t psx_ram[0x200000];
extern uint8_t rr_spad[1024];
extern uint32_t g_sp;

/* An address the game or the translated PsyQ code hands over (SH-4 pointer, or a PlayStation address from a
 * constant of the original code) as an SH-4 pointer. */
static inline void *rr_ptr(uint32_t a)
{
    uint32_t top = a >> 24;
    if (top == 0x8C || top == 0x8D || top == 0x0C || top == 0x0D || top == 0xAC || top == 0xAD)
        return (void *) (uintptr_t) a;
    if ((a & 0x1FFFFFFF) < 0x200000)
        return psx_ram + (a & 0x1FFFFF);
    if ((a & 0x1FFFFC00) == 0x1F800000)
        return rr_spad + (a & 0x3FF);
    return 0;
}

void rr_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rr_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

/* psx_rt.c */
int psx_load_exe(const void *exe, uint32_t size);
void rr_check(const char *where);

/* rr_cd.c: the data track, in RAM */
int rr_cd_init(const char *iso_path);

/* rr_gpu.c */
void rr_gpu_init(void);
extern volatile uint32_t rr_vblank_count;

/* rr_pad.c: called on every vblank */
void rr_pad_poll(void);

/* The game's entry point (src/fn/main.c, renamed by the build so it does not clash with ours). */
void rr_game_main(void);

#endif
