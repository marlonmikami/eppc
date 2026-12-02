/* Frame profiler: where each frame's time goes, per component, on the thread
 * that runs the game. Portable: needs only a cycle counter (rdtsc), the host
 * clock for the time window, and a log function (frame_prof.c top).
 *
 *   EP_FRAME_PROFILE=from,to      game seconds (whole run: 0,1e9)
 *   -> frameprof.csv              one line per frame: ms per category
 *   -> a summary in the log       all frames vs slow frames (over the budget)
 *
 * Use:
 *   frame_prof_init();                          once
 *   static int c_vu1 = -1; if (c_vu1 < 0) c_vu1 = frame_prof_category("vu1");
 *   FP_PUSH(c_vu1); ... FP_POP();               around a component's work
 *   frame_prof_frame();                         once per frame (at vsync)
 *
 * Zones nest and count exclusively: a zone's time excludes the zones opened
 * inside it, and time outside any zone counts as the base category (category
 * 0, named by frame_prof_init's caller: here the game's own code, "ee"). So
 * the categories add up to the frame's wall time. Only the thread that calls
 * frame_prof_frame is measured; FP_PUSH/FP_POP on other threads are ignored.
 * Off (the default), FP_PUSH/FP_POP cost one predictable branch.
 * Details: docs/FRAME_PROFILER.md. */
#ifndef FRAME_PROF_H
#define FRAME_PROF_H

#include <stdint.h>

extern volatile int g_frame_prof_on;      /* inside the time window */

void frame_prof_init(const char *base_name);      /* reads EP_FRAME_PROFILE */
int frame_prof_category(const char *name);        /* registers a category (up to 15) */
void frame_prof_push(int cat);
void frame_prof_pop(void);
/* measures the calling thread too (a worker beside the frame's owner): its
 * zones become columns "<name>.<category>", time outside them counts as
 * base_name (e.g. "idle"). Up to 3 extra threads. */
void frame_prof_thread(const char *name, const char *base_name);
void frame_prof_frame(void);                      /* ends the current frame */
void frame_prof_finish(void);                     /* writes the summary (also at exit) */

#define FP_PUSH(cat) do { if (g_frame_prof_on) frame_prof_push(cat); } while (0)
#define FP_POP() do { if (g_frame_prof_on) frame_prof_pop(); } while (0)

#endif
