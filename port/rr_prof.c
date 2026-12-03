/*
 * rr_prof.c - sampling profile on the board (RR_PROF=1 bash build_rr.sh).
 *
 * The PC samples of the live block are taken at the vertical blank, and the game's frame starts on one: with frames
 * of a whole number of blanks the samples fall on the same places of the frame every time (that profile said rtp
 * was 43% of the time; making it several times faster changed nothing). Here the watchdog timer, as an interval
 * timer at a period unrelated to the video (1013 us), keeps the interrupted PC of the game's work in rr_prof_ring,
 * a ring of RR_PROF_N words: only during the game's own part of the frame (rr_prof_on, set by rr_gpu.c), and
 * nothing while the CPU waits. Read from the Raspberry with pk.py IP <rr_prof_ring>:N, then addr2line.
 */
#include <kos.h>
#include <dc/wdt.h>
#include "rr.h"

#ifdef RR_PROF
#define RR_PROF_N 2048
uint32_t rr_prof_ring[RR_PROF_N];
volatile uint32_t rr_prof_pos;
volatile int rr_prof_on;

static void sample(void *data)
{
    irq_context_t *c = irq_get_context();
    (void) data;
    if (rr_prof_on && c) {
        rr_prof_ring[rr_prof_pos % RR_PROF_N] = c->pc;
        rr_prof_pos++;
    }
}

void rr_prof_init(void)
{
    wdt_enable_timer(0, 1013, 15, sample, NULL);
    rr_log("rr: profile ring at %p, %d samples\n", (void *) rr_prof_ring, RR_PROF_N);
}
#else
void rr_prof_init(void) { }
#endif
