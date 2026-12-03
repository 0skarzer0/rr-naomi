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
#include <dc/perfctr.h>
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

/* The SH-4's second performance counter (the first is KallistiOS's clock), counting during the game's part of the
 * frame only: one event per window of 128 frames, in turn (rr_prof_report, from rr_gpu.c's us/frame line). */
static const struct { perf_cntr_event_t ev; const char *name; } pmc[] = {
    { PMCR_ELAPSED_TIME_MODE, "cycles" },
    { PMCR_INSTRUCTION_ISSUED_MODE, "instructions" },
    { PMCR_PIPELINE_FREEZE_BY_ICACHE_MISS_MODE, "icache-stall" },
    { PMCR_PIPELINE_FREEZE_BY_DCACHE_MISS_MODE, "dcache-stall" },
    { PMCR_INSTRUCTION_CACHE_MISS_MODE, "icache-miss" },
    { PMCR_OPERAND_CACHE_MISS_MODE, "dcache-miss" },
};
static unsigned pmc_i;

void rr_prof_set(int on)
{
    if (on == rr_prof_on)
        return;
    rr_prof_on = on;
    if (on)
        perf_cntr_resume(PRFC1);
    else
        perf_cntr_stop(PRFC1);
}

void rr_prof_report(unsigned frames)
{
    rr_log("rr: pmc %s %lu per frame\n", pmc[pmc_i].name, (unsigned long) (perf_cntr_count(PRFC1) / frames));
    pmc_i = (pmc_i + 1) % (sizeof pmc / sizeof pmc[0]);
    perf_cntr_stop(PRFC1);
    perf_cntr_clear(PRFC1);
    perf_cntr_start(PRFC1, pmc[pmc_i].ev, PMCR_COUNT_CPU_CYCLES);
    if (!rr_prof_on)
        perf_cntr_stop(PRFC1);
}

void rr_prof_init(void)
{
    perf_cntr_clear(PRFC1);
    perf_cntr_start(PRFC1, pmc[0].ev, PMCR_COUNT_CPU_CYCLES);
    perf_cntr_stop(PRFC1);
    wdt_enable_timer(0, 1013, 15, sample, NULL);
    rr_log("rr: profile ring at %p, %d samples\n", (void *) rr_prof_ring, RR_PROF_N);
}
#else
void rr_prof_init(void) { }
#endif
