/* PS2 memory cards put in <data folder>/import/ (port/platform/import_saves.c): a card is any file there that begins as a
   PS2 memory card does, whatever its name (.ps2 of PCSX2, .mcd of a MemCard PRO or PSxMemCard Gen2, .mc2, .bin), or a
   PCSX2 folder card. While one is there the title's menu has "IMPORT PS2 SAVES" (game/title_import.c). An import never
   replaces a save: each goes to a free place, and one that is already here, the same to the byte, is left. A card whose
   saves are all in is renamed <name>.imported, and is not offered again. */
#ifndef PORT_IMPORT_SAVES_H
#define PORT_IMPORT_SAVES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 when a card waits in import/ (its first bytes are read, not its saves); the folder is made if it is missing */
int port_import_waiting(void);
/* Every card's saves imported; what came of it in `message`, for the player, in the language played. The number of
   saves imported. */
int port_import_run(char *message, size_t room);
/* The title's choice: the import, with the system's boxes on a Vita. On the game's thread; returns when they are gone. */
void port_import_screen(void);

#ifdef __cplusplus
}
#endif

#endif
