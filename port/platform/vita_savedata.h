/* The PS Vita's own saved data (port/platform/vita_savedata.c) */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The system's application library (sceAppUtilInit), once: 1 when it is up */
int port_vita_apputil_init(void);
/* The save folder at start with no --saves: the saved data, after the saves of the builds before are copied in and
   import/ read. 0: not there (the data folder's saves/ is used). */
int port_vita_saves_open(void);
/* 1 when `folder` is the saved data's (save_files.c then writes through port_vita_savedata_write) */
int port_vita_savedata_is(const char *folder);
/* Save `index` (its slot) written whole as `name`, with the save it replaces as `backup` (NULL: none). 1 when done. */
int port_vita_savedata_write(int index, const uint8_t *record, const char *name, const void *file, size_t size,
                             const char *backup, const void *old, size_t old_size);
/* The copy of a save in ux0:data/holyland/export/ */
void port_vita_savedata_export(const char *name, const void *file, size_t size);

#ifdef __cplusplus
}
#endif
