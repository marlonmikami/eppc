/* The sound health check (docs/EZMIDI.md "Sound health check").
 *
 * Every sound request the game makes that the port cannot carry out is reported here:
 * a problem (a sound the player should hear and does not, or a command whose effect is
 * unknown) is logged as "sound] PROBLEM: ..." the first time each distinct message occurs,
 * and tools/parallel_runs.py marks such a run "SOUND". A known gap (something the port
 * does not model yet, listed in EZMIDI.md) is only counted. A summary line
 * "sound] check: ..." is written at exit. */
#ifndef SOUND_CHECK_H
#define SOUND_CHECK_H

void snd_problem(const char *fmt, ...);

/* SE_LEVEL: an SE volume change, played without the driver's per-sound factor (EZMIDI.md) */
enum { SND_GAP_SE_LEVEL, SND_GAP_REVERB, SND_GAP_COUNT };
void snd_check_start(void);   /* at start: the summary line at exit even when all is well */
void snd_gap(int gap);

#endif
