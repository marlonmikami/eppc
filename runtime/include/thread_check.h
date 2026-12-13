/* Thread checker: reports code that runs on a thread it does not belong to.
 * Diagnostic builds only (EP_DEBUG_STACK, tools/build.sh Diag); in other builds
 * every macro here compiles to nothing. See docs/THREADS.md for the thread map.
 *
 * The port runs on several host threads (the EE thread, the graphics feed
 * thread, the software GS workers, audio, ...). Data that one of them owns
 * must not be touched by another without a handover; such an access is a
 * data race, and races show up as rare, timing-dependent faults. There is no
 * ThreadSanitizer for this toolchain (llvm-mingw), so the checks are explicit:
 *
 *   tc_thread(roles, name)   each host thread, at its start: what it is
 *   TC_ON(roles)             this code runs only on a thread with one of the
 *                            roles; any other thread is reported
 *   TC_LOCK(lk) / TC_UNLOCK(lk) / TC_HELD(lk)
 *                            a lock whose holder is tracked (TcLock), and a
 *                            check that the current thread holds it
 *   TC_CHANGED(what)         a value read by a queued call differs from what
 *                            the queuing thread had when it queued the call
 *   tc_borrow(roles) / tc_return(saved)
 *                            a thread takes roles for a while, after making
 *                            the owner idle (the EE thread doing graphics work
 *                            once the feed thread has drained its queue)
 *
 * The first violation at each check is logged (channel "thread"): the check's
 * place, the thread, its roles, the host call stack as exe addresses
 * (tools/thread_report.py names the functions) and, on the EE thread, the
 * guest call stack. Later violations there are only counted; the counts are
 * logged at exit. Runs with EP_THREAD_CHECK=0 skip the checks. */
#ifndef EP_THREAD_CHECK_H
#define EP_THREAD_CHECK_H

#include <stdint.h>

#if defined(EP_DEBUG_STACK) && !defined(EP_THREAD_CHECK)
#define EP_THREAD_CHECK 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* roles: a thread may have several (the EE thread also does the graphics work
 * when the feed thread is off) */
enum {
    TC_EE      = 1u << 0,   /* the game: recompiled EE code, kernel, IOP services, window */
    TC_GFX     = 1u << 1,   /* the graphics work: VIF1, VU1, GIF, GS front end, GPU drawing */
    TC_GSW     = 1u << 2,   /* a software GS worker */
    TC_AUDIO   = 1u << 3,   /* the audio mixer thread */
    TC_TEXMAP  = 1u << 4,   /* EP_TEXMAP's matching thread */
    TC_SHADER  = 1u << 5,   /* a shader preset compile */
    TC_JOB     = 1u << 6,   /* a short background job (PNG writes, RAM saves) */
    TC_WATCH   = 1u << 7,   /* the watchdog and the profiler sampler */
};

/* kept beside a real lock: who holds it (TC_LOCK after acquiring, TC_UNLOCK
 * before releasing) */
typedef struct TcLock { volatile uint32_t holder; } TcLock;   /* thread id, 0 = free */

/* the graphics API's immediate context (Direct3D 11) is not thread-safe: it is
 * used by the thread doing the graphics work (role TC_GFX) or by a thread
 * holding gfx.c's g_gpu_lock, whose holder this tracks */
extern TcLock g_tc_gpu;

#ifdef EP_THREAD_CHECK

typedef struct TcSite {
    const char *what, *file;
    int line;
    volatile long count;    /* violations here */
    struct TcSite *next;    /* reported sites, for the summary at exit */
} TcSite;

extern __thread unsigned t_tc_roles;
extern int g_tc_on;

void tc_thread(unsigned roles, const char *name);
unsigned tc_borrow(unsigned roles);     /* returns the roles before */
void tc_return(unsigned saved);
void tc_violation(TcSite *s, unsigned allowed, const char *why);
void tc_summary(void);                  /* at exit: violation counts per site */
/* how the runtime logs (the GS library has no ep_log); set by the runtime */
extern void (*tc_log_hook)(const char *line);
extern void (*tc_guest_stack_hook)(void);

#define TC_ON(roles) do {                                                           \
        if (g_tc_on && !(t_tc_roles & (roles))) {                                   \
            static TcSite tc_site_ = {#roles, __FILE__, __LINE__, 0, 0};            \
            tc_violation(&tc_site_, (roles), "wrong thread");                       \
        } } while (0)
#define TC_LOCK(lk)   ((lk)->holder = (uint32_t)tc_thread_id())
#define TC_UNLOCK(lk) ((lk)->holder = 0)
#define TC_HELD(lk) do {                                                            \
        if (g_tc_on && (lk)->holder != (uint32_t)tc_thread_id()) {                  \
            static TcSite tc_site_ = {#lk " held", __FILE__, __LINE__, 0, 0};       \
            tc_violation(&tc_site_, 0, "lock not held");                            \
        } } while (0)
/* a value the queuing thread handed over has changed since (it should
 * have been copied into the queued call) */
#define TC_CHANGED(what) do {                                                       \
        if (g_tc_on) {                                                              \
            static TcSite tc_site_ = {what, __FILE__, __LINE__, 0, 0};              \
            tc_violation(&tc_site_, 0, "changed by another thread since queued");   \
        } } while (0)
#define TC_GPU() do {                                                               \
        if (g_tc_on && !(t_tc_roles & TC_GFX) && g_tc_gpu.holder != (uint32_t)tc_thread_id()) { \
            static TcSite tc_site_ = {"GPU context", __FILE__, __LINE__, 0, 0};     \
            tc_violation(&tc_site_, TC_GFX, "GPU context without g_gpu_lock");      \
        } } while (0)
unsigned long tc_thread_id(void);

#else

#define tc_thread(roles, name) ((void)0)
#define tc_borrow(roles) 0u
#define tc_return(saved) ((void)(saved))
#define tc_summary() ((void)0)
#define TC_ON(roles) ((void)0)
#define TC_LOCK(lk) ((void)(lk))
#define TC_UNLOCK(lk) ((void)(lk))
#define TC_HELD(lk) ((void)(lk))
#define TC_GPU() ((void)0)
#define TC_CHANGED(what) ((void)0)

#endif

#ifdef __cplusplus
}
#endif

#endif
