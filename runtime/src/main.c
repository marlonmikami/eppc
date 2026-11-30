/* Eternal Poison PC: load the game's executable into EE RAM and run the
 * recompiled code from its entry point.
 *
 * usage: eternal-poison.exe [path to SLUS_217.79]   (default: build/disc/SLUS_217.79)
 */
#include <stdlib.h>
#include <xmmintrin.h>
#include <pmmintrin.h>
#include "runtime.h"
#include "hw.h"
#include "iso.h"
void gfx_init(void);

static void load_elf(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) ep_fatal("cannot open %s (extract the disc with tools/extract_disc.py)", path);
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)size);
    if (fread(d, 1, (size_t)size, f) != (size_t)size) ep_fatal("short read on %s", path);
    fclose(f);
    if (memcmp(d, "\x7f" "ELF", 4) != 0) ep_fatal("%s is not an ELF file", path);
    uint32_t entry, phoff;
    uint16_t phnum, phentsize;
    memcpy(&entry, d + 24, 4);
    memcpy(&phoff, d + 28, 4);
    memcpy(&phentsize, d + 42, 2);
    memcpy(&phnum, d + 44, 2);
    if (entry != g_entry_point)
        ep_fatal("%s has entry %08x, but the code was recompiled from an executable with entry %08x",
                 path, entry, g_entry_point);
    for (int k = 0; k < phnum; k++) {
        uint32_t ph[8];
        memcpy(ph, d + phoff + k * phentsize, sizeof ph);
        if (ph[0] != 1) continue;       /* PT_LOAD */
        memcpy(g_ram + (ph[2] & 0x01FFFFFF), d + ph[1], ph[4]);
        memset(g_ram + (ph[2] & 0x01FFFFFF) + ph[4], 0, ph[5] - ph[4]);
        ep_log("boot", "loaded %08x..%08x", ph[2], ph[2] + ph[5]);
    }
    free(d);
}

int main(int argc, char **argv) {
    const char *elf = argc > 1 ? argv[1] : "build/disc/SLUS_217.79";
    /* the EE flushes denormals to zero */
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
    host_seconds();
    ep_log("boot", "Eternal Poison PC, %u recompiled functions", g_function_count);
#ifdef EP_DEBUG_STACK
    {
        extern uint32_t g_ep_break;
        if (getenv("EP_BREAK")) g_ep_break = (uint32_t)strtoul(getenv("EP_BREAK"), NULL, 16);
    }
#endif
    mem_init();
    hw_init();
    iso_init();
    sif_init();
    gfx_init();
    load_elf(elf);
    kernel_init();
    kernel_run_main(g_entry_point);
}
