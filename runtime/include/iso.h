/* The user's disc image (ISO 9660). */
#ifndef EP_ISO_H
#define EP_ISO_H

#include <stdint.h>

#define ISO_SECTOR 2048

typedef struct IsoFile {
    uint32_t lsn;       /* first sector */
    uint32_t size;      /* bytes */
    int is_dir;
} IsoFile;

void iso_init(void);
/* 1 when there is game data (a data folder or a disc image); reads are
 * thread-safe */
int iso_ready(void);
/* path like "cdrom0:\DATA\SUBDIR.HED;1" or "/data/root.hed"; case-insensitive */
int iso_find(const char *path, IsoFile *out);
int iso_read_sectors(uint32_t lsn, uint32_t count, void *dst);
int iso_read(uint32_t lsn, uint32_t offset, uint32_t size, void *dst);

#endif
