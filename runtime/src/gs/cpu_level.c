/* The processor level this library was built for (cpu_check.h; docs/CPU_LEVELS.md): the game
 * compares it with the PC's before running anything else from here. */
extern const int g_build_cpu_level;
#ifdef __AVX2__
const int g_build_cpu_level = 3;
#else
const int g_build_cpu_level = 2;
#endif
