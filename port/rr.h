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
    uint32_t p = a & 0x1FFFFFFF;            /* as HOST() in psyq/rt.h */
    if (p < 0x200000)
        return psx_ram + p;
    if (p - 0x0C000000u < 0x02000000u)
        return (void *) (uintptr_t) a;
    if (p - 0x1F800000u < 0x400u)
        return rr_spad + (p & 0x3FF);
    return 0;
}

void rr_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rr_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

/* psx_rt.c */
int psx_load_exe(const void *exe, uint32_t size);
void rr_mmu_init(void);
#ifdef RR_CHECK
void rr_check(const char *where);   /* RR_CHECK=1 bash build_rr.sh: was a tenth of a frame's time, so off by default */
#else
#define rr_check(where) ((void) 0)
#endif

/* rr_cd.c: the data track, in RAM */
int rr_cd_init(const char *iso_path);
void rr_music_init(void);
void rr_music_play(int track);
void rr_music_pause(int on);
void rr_music_stop(void);
void rr_save_frame(void);          /* rr_save.c: unlocks, and the save in the VMU */
void rr_music_mix(int ll, int lr, int rr, int rl);
int rr_music_ended(void);

/* rr_gpu.c */
void rr_gpu_init(void);
extern volatile uint32_t rr_vblank_count;

/* rr_prof.c: sampling profile of the game's part of the frame (RR_PROF=1 builds only) */
void rr_prof_init(void);
#ifdef RR_PROF
extern volatile int rr_prof_on;
void rr_prof_set(int on);
void rr_prof_report(unsigned frames);
#ifdef RR_PROF_CONV                 /* RR_PROF_CONV=1: the samples and counters cover DrawOTag's walk of the OT instead */
#define RR_PROF_ON(v) ((void) 0)
#define RR_PROF_CONV_ON(v) rr_prof_set(v)
#else
#define RR_PROF_ON(v) rr_prof_set(v)
#define RR_PROF_CONV_ON(v) ((void) 0)
#endif
#else
#define RR_PROF_ON(v) ((void) 0)
#define RR_PROF_CONV_ON(v) ((void) 0)
#endif

/* rr_pad.c: called on every vblank */
void rr_pad_poll(void);

/* The game's entry point (src/fn/main.c, renamed by the build so it does not clash with ours). */
void rr_game_main(void);

#endif
