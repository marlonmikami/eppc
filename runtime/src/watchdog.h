/* Watchdog: notices that a run is stuck, writes a report, exits with a code
 * per verdict (tests). Game-neutral; see docs/WATCHDOG.md.
 *
 *   on by default in scripted runs (EP_PAD_SCRIPT); EP_WATCHDOG=1 / 0 forces it
 *   EP_WATCHDOG_NOFRAMES=s     no display flip for s game seconds (default 10)
 *   EP_WATCHDOG_HOST=s         the EE thread silent for s real seconds (default 10)
 *   EP_WATCHDOG_SCRIPT=s       an anchored script step waiting s game seconds (default 60)
 *   EP_WATCHDOG_GFX=0          do not stop on runaway VU1 programs
 *   EP_WATCHDOG_DUMP="text+s"  s game seconds after a log line containing text,
 *                              write the events since then to watchdog_dump.txt
 *                              (no exit: compare a good run with a stuck one)
 *
 * Verdicts and exit codes: 20 HOST_HUNG, 21 NO_FRAMES, 22 SCRIPT_STALLED,
 * 23 GFX_ERRORS. Report: watchdog_report.txt (current folder).
 *
 * The flight recorder keeps the last events in memory, including ones too
 * frequent to log (kernel calls, interrupts, DMA kicks, GS events, flips,
 * vblanks): the report shows what happened just before. It records whenever
 * the watchdog is on, and crash reports include it too. */
#ifndef WATCHDOG_H
#define WATCHDOG_H

#include <stdint.h>

enum {
    WD_TEXT = 0,        /* a log line */
    WD_SYSCALL,         /* a = number, b = a0, c = guest thread */
    WD_INTC,            /* a = cause (handler run) */
    WD_DMAC,            /* a = channel (handler run) */
    WD_DMA_KICK,        /* a = channel, b = madr, c = tadr */
    WD_GS_EVENT,        /* a = 0 SIGNAL, 1 FINISH, 2 LABEL */
    WD_FLIP,            /* a = flips so far */
    WD_VBLANK,          /* a = vblanks so far */
    WD_HW_READ,         /* a = address, b = value (the last one), c = reads in a row of that address */
};

extern volatile int g_wd_on;
extern volatile uint64_t g_wd_heartbeat;      /* the EE thread is alive (hw_update) */

void wd_init(void);                           /* after config: decides on/off, starts the thread */
void wd_register_thread(const char *name);    /* host threads whose stacks a HOST_HUNG report shows */
void wd_event(int kind, uint32_t a, uint32_t b, uint32_t c);
void wd_text(const char *chan, const char *line);   /* from ep_log */
void wd_poll(void);                           /* EE thread, from hw_update: writes a requested report */
void wd_crash_report(void);                   /* from the crash handler */
void wd_hw_read(uint32_t addr, uint32_t value);  /* EE thread: a hardware register read */

#define WD_EVENT(kind, a, b, c) do { if (g_wd_on) wd_event((kind), (a), (b), (c)); } while (0)

#endif
