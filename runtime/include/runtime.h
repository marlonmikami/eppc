/* Host-side runtime shared by the runtime's own modules. */
#ifndef EP_RUNTIME_H
#define EP_RUNTIME_H

#include <stdarg.h>
#include <stdio.h>
#include "ps2cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FnEntry {
    uint32_t addr;
    GuestFn fn;
} FnEntry;

extern const FnEntry g_functions[];
extern const unsigned g_function_count;
extern const uint32_t g_entry_point;

GuestFn lookup_function(uint32_t addr);

/* logging: EP_LOG goes to stderr and ep.log */
void ep_log(const char *chan, const char *fmt, ...);
_Noreturn void ep_fatal(const char *fmt, ...);
void ep_error_box(const char *text);   /* a message box (not in scripted runs): there is no console */
void ep_log_stack(Cpu *c);   /* the guest call stack, in EP_DEBUG_STACK builds */
extern int g_log_io;          /* log unhandled hardware register access */

/* host time */
/* user settings (eternal-poison.ini, config.c) */
void config_init(void);
const char *config_str(const char *section, const char *key);
int config_bool(const char *section, const char *key);
double config_num(const char *section, const char *key, double lo, double hi);
void config_set(const char *section, const char *key, const char *value);   /* also writes game.ini */
int config_generation(void);   /* changes with every config_set: re-read cached settings */
int config_count(void);
void config_info(int k, const char **section, const char **key, const char **def, const char **help);

/* called with every log line (pad scripts wait for log messages) */
extern void (*ep_log_hook)(const char *chan, const char *line);
double host_seconds(void);        /* game clock (see clock_set_speed) */
double clock_speed(void);
void clock_pause(int on);          /* the settings menu: game time stands still */
void clock_set_speed(double speed);
/* lockstep (log.c): a virtual game clock moved only by emulated work and events,
 * paced to real time x speed: runs that repeat exactly (recordings, replays) */
#define LOCKSTEP_SLICE_SECONDS 0.001   /* per slice of work (kernel.c SLICE); steady play uses 1-2 a frame */
void clock_lockstep_start(void);
int clock_lockstep(void);
void clock_work(double dt);           /* a slice of work done (EE thread) */
void clock_wait(double next);         /* every game thread waits until `next` (EE thread) */
int fast_forward_active(void);     /* the fast-forward key is on */
void fast_forward_toggle(void);
void title_reached(void);

/* code patches (code_patches.c; the tables are generated from config/code_patches.txt) */
typedef struct { int set; uint32_t addr, orig, patched; } CodePatchData;
extern const char *const g_code_patch_names[];
extern const CodePatchData g_code_patch_data[];
int code_patch_set(const char *name, int on);   /* 0: no such set in this build */
int code_patch_on(const char *name);
int picture_wide(void);            /* show the picture at 16:9 (widescreen.c) */          /* the title music started (logs "title reached" once) */

/* memory and hardware */
void mem_init(void);
void hw_init(void);
uint32_t hw_read32(uint32_t a);
void hw_write32(uint32_t a, uint32_t v);
uint64_t hw_read64(uint32_t a);
void hw_write64(uint32_t a, uint64_t v);
void hw_write128(uint32_t a, U128 v);
U128 hw_read128(uint32_t a);
void hw_update(void);         /* advance timers; raise vblank */

/* the EE kernel */
void kernel_init(void);
_Noreturn void kernel_run_main(uint32_t entry);
void kernel_raise_intc(int cause);
void kernel_raise_dmac(int channel);
void kernel_poll(Cpu *c);     /* deliver pending interrupts, maybe reschedule */
Cpu *kernel_current_cpu(void);
void kernel_wakeup_thread(int id);

/* guest address of a host pointer into RAM, and back */
static inline void *gptr(uint32_t a) { return g_ram + (a & 0x01FFFFFFu); }

#ifdef __cplusplus
}
#endif
#endif
