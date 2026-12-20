/* title_import.h: PC-only. The title menu's fifth choice, "IMPORT PS2 SAVES", there while a PS2 memory card waits in the
   data folder's import/ (port/include/port/import_saves.h). game/title_import.c makes its picture, ui/title.c has the choice, ui/title_menu.c what it does. */
#ifndef GAME_TITLE_IMPORT_H
#define GAME_TITLE_IMPORT_H

#include "gfx/texture.h"

#define TITLE_IMPORT_CHOICE 4  /* after the game's four */
#define TITLE_IMPORT_RESULT 6  /* Title_Run's, when it is chosen */
#define TITLE_IMPORT_TEXTURE 0x0D
#define TITLE_IMPORT_TOP 0x1C  /* five choices: the first one's place, and how far apart */
#define TITLE_IMPORT_STEP 0x1A

/* its picture, 512 x 64, made of the four choices' (a texture file as theirs) */
const TextureHeader *TitleImport_Picture(const TextureHeader *const words[4]);

#endif
