/* title_import.h: PC-only. The title menu's choices beyond the game's four, and the words of them the disc has no picture
   of (game/title_import.c makes them; ui/title.c has the choices, ui/title_menu.c what they do):
   - IMPORT PS2 SAVES, there while a PS2 memory card waits in the data folder's import/ (port/include/port/import_saves.h);
   - NEW GAME PLUS, there once a cleared game's save is seen, and the screen a new game goes through to its mode
     (port/include/port/plus.h);
   - the port's own line, "Port by Slopsteak", where the PS2 patch of the Ancient City+ has its line;
   - RESUME, first while a suspended game waits (port/include/port/suspend.h). */
#ifndef GAME_TITLE_IMPORT_H
#define GAME_TITLE_IMPORT_H

#include "gfx/texture.h"

typedef enum {
    TITLE_WORD_IMPORT,
    TITLE_WORD_NEW_GAME_PLUS,
    TITLE_WORD_NORMAL_MODE,
    TITLE_WORD_SORROW_MODE,
    TITLE_WORD_NORMAL_NOTE, /* two lines at most, under the modes */
    TITLE_WORD_SORROW_NOTE,
    TITLE_WORD_PORT, /* the port's line, over the two of copyright */
    TITLE_WORD_RESUME, /* a suspended game's, first (port/include/port/suspend.h) */
    TITLE_WORD_COUNT
} TitleWord;

#define TITLE_WORD_TEXTURE 0x18 /* the first one's in title_textures */
#define TITLE_IMPORT_RESULT 6   /* Title_Run's, when it is chosen */
#define TITLE_RESUME_RESULT 8   /* RESUME's, never Title_Run's: the suspended game is loaded from the title */

/* a word's picture, 512 x 64 (a texture file as the choices'), made of PRESS START's and the four choices' */
const TextureHeader *TitleWord_Picture(TitleWord word, const TextureHeader *press_start, const TextureHeader *const choices[4]);

#endif
