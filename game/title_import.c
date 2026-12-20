/* title_import.c: PC-only. The title menu's "IMPORT PS2 SAVES" (port/include/port/title_import.h): its picture.

   The title's choices are pictures of words in a typewriter's capitals (title/title_menu2.tm2 to 5: PSMT8, 256 x 64, a
   palette of greys, black adding nothing to the picture behind). This one is made of their letters as they are read from
   the disc, so that it is of a kind with them; the V and the 2, which no word has, are drawn here. On a disc whose title
   has other pictures (known by their bytes) it is written in the game's font (font.tmr's half-width letters, which every
   disc has), and in the disc's own place among the choices all the same. */
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "gfx/texture.h"
#include "port/import_saves.h"
#include "port/platform.h"
#include "port/title_import.h"

#define W 512
#define H 64
#define WORD_W 256 /* a choice's picture */
#define WORD_TEXELS (WORD_W * H)
#define ROWS 25    /* a letter's, from TOP */
#define TOP 22
#define SPACE 15
#define TEX0_SIZE_MASK (0x3Full << 14 | 0xFFull << 26) /* TBW, TW, TH */

static const char text[] = "IMPORT PS2 SAVES";

static const u8 letter_v[ROWS * 18] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    6,  11,  12,  12,  12,  12,  11,   6,   0,   0,   0,  10,  11,  12,  12,  12,  11,   6,
    62, 122, 128, 128, 128, 128, 125,  77,   6,   0,  10,  98, 125, 128, 128, 128, 125,  85,
    132, 250, 250, 250, 250, 250, 250, 161,  16,   1,  21, 202, 250, 250, 250, 250, 250, 176,
    120, 231, 248, 250, 250, 250, 250, 148,  15,   1,  19, 185, 250, 250, 250, 250, 237, 161,
    12,  25,  51, 243, 250, 250, 178,  30,   0,   0,   2,  26, 120, 250, 250, 112,  32,  15,
    0,   1,  19, 176, 250, 250, 222,  25,   0,   0,   0,  15, 165, 250, 248,  40,   3,   0,
    0,   0,  10, 101, 250, 250, 250,  58,   3,   0,   1,  26, 228, 250, 190,  19,   0,   0,
    0,   0,   2,  38, 245, 250, 250, 117,  10,   0,   5,  70, 250, 250, 117,  10,   0,   0,
    0,   0,   0,  17, 179, 250, 250, 180,  17,   1,  12, 133, 250, 250,  49,   3,   0,   0,
    0,   0,   0,  10, 101, 250, 250, 237,  29,   2,  19, 199, 250, 202,  22,   0,   0,   0,
    0,   0,   0,   2,  38, 246, 250, 250,  73,   7,  41, 250, 250, 134,  12,   0,   0,   0,
    0,   0,   0,   0,  17, 183, 250, 250, 135,  21,  99, 250, 250,  63,   4,   0,   0,   0,
    0,   0,   0,   0,  10, 106, 250, 250, 197,  34, 165, 250, 216,  24,   0,   0,   0,   0,
    0,   0,   0,   0,   2,  40, 247, 250, 248,  61, 229, 250, 150,  14,   0,   0,   0,   0,
    0,   0,   0,   0,   0,  17, 183, 250, 250, 154, 250, 250,  78,   6,   0,   0,   0,   0,
    0,   0,   0,   0,   0,  10, 106, 250, 250, 250, 250, 230,  28,   1,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   2,  41, 249, 250, 250, 250, 163,  15,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,  19, 188, 250, 250, 250,  90,   6,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,  10, 110, 250, 250, 236,  33,   1,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   3,  34, 157, 165, 119,  11,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   3,  15,  15,  11,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
};
static const u8 letter_2[ROWS * 15] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   1,   1,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   2,  10,  19,  23,  24,  21,  13,   3,   0,   0,   0,   0,
    0,   0,   3,  28, 112, 196, 241, 250, 217, 147,  50,  10,   0,   0,   0,
    0,   4,  44, 189, 250, 250, 250, 250, 250, 250, 231,  96,  12,   0,   0,
    0,  26, 188, 250, 250, 239, 181, 166, 217, 250, 250, 241,  72,   6,   0,
    10, 107, 250, 250, 193,  50,  20,  15,  29, 124, 250, 250, 182,  17,   0,
    24, 220, 250, 250,  85,  10,   0,   0,   2,  28, 185, 250, 245,  31,   2,
    23, 217, 250, 245,  57,   4,   0,   0,   0,  14, 154, 250, 250,  38,   3,
    6,  69, 148,  97,  12,   0,   0,   0,   0,  22, 197, 250, 234,  24,   1,
    0,   6,  14,   8,   0,   0,   0,   0,   3,  61, 250, 250, 159,  15,   0,
    0,   0,   0,   0,   0,   0,   0,   0,  17, 155, 250, 250,  67,   4,   0,
    0,   0,   0,   0,   0,   0,   0,  10,  66, 243, 250, 182,  21,   0,   0,
    0,   0,   0,   0,   0,   0,  10,  70, 225, 250, 250,  87,   6,   0,   0,
    0,   0,   0,   0,   0,  13,  79, 230, 250, 250, 156,  20,   0,   0,   0,
    0,   0,   0,   2,  17,  99, 238, 250, 250, 146,  25,   2,   0,   0,   0,
    0,   0,   2,  25, 133, 250, 250, 250, 133,  23,   3,  23,  19,   2,   0,
    0,   1,  25, 164, 250, 250, 246, 116,  20,   3,  24, 230, 196,  19,   0,
    0,  20, 138, 250, 250, 243, 101,  35,  21,  20,  44, 250, 215,  21,   0,
    10,  99, 250, 250, 250, 244, 210, 201, 200, 200, 208, 250, 215,  21,   0,
    13, 122, 250, 250, 250, 250, 250, 250, 250, 250, 250, 250, 209,  21,   0,
    6,  77, 161, 171, 171, 171, 171, 171, 171, 171, 171, 168, 129,  13,   0,
    0,   6,  15,  16,  16,  16,  16,  16,  16,  16,  16,  15,  12,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
};

/* where the others are: the choice's picture, and the columns */
static const struct {
    char letter;
    u8 word, from, to;
} places[] = {
    {'O', 2, 84, 99},   {'P', 2, 100, 115}, {'T', 2, 116, 130}, {'I', 2, 132, 140}, {'S', 2, 176, 190},
    {'R', 3, 144, 161}, {'A', 3, 162, 181}, {'M', 0, 172, 194}, {'E', 0, 195, 211},
};
static const struct {
    int word;
    u64 hash;
} known[] = {{0, 0xDA6B8E98DCFD5B5Eull}, {2, 0x36540E1462E84B2Aull}, {3, 0xFFAD246013D7E135ull}}; /* NEW GAME, OPTIONS, CONFIGURATION */

static struct {
    _Alignas(16) TextureHeader header;
    u8 texels[W * H];
    u32 palette[256];
} made;

static u64 hash_of(const u8 *at, size_t size) {
    u64 h = 0xCBF29CE484222325ull;
    size_t i;

    for (i = 0; i < size; i++) {
        h = (h ^ at[i]) * 0x100000001B3ull;
    }
    return h;
}

/* a palette's rows as the GS has them in memory (CSM1) */
static int swizzled(int index) {
    return (index & ~0x18) | (index & 8) << 1 | (index & 0x10) >> 1;
}

static void put(int x, int y, int grey) {
    if (x >= 0 && x < W && y >= 0 && y < H && grey > made.texels[y * W + x]) {
        made.texels[y * W + x] = (u8)grey;
    }
}

/* one letter at x (drawn: 0, only measured); its width */
static int letter(const TextureHeader *const words[4], char c, int x, int drawn) {
    const u8 *own = c == 'V' ? letter_v : letter_2;
    int width = c == 'V' ? 18 : 15, from = 0, i, row, column;
    const u8 *word = NULL;
    const u32 *palette = NULL;

    for (i = 0; i < (int)(sizeof(places) / sizeof(places[0])); i++) {
        if (places[i].letter == c) {
            word = (const u8 *)(words[places[i].word] + 1);
            palette = (const u32 *)(word + WORD_TEXELS);
            from = places[i].from;
            width = places[i].to - from;
        }
    }
    for (row = 0; drawn && row < ROWS; row++) {
        for (column = 0; column < width; column++) {
            put(x + column, TOP + row,
                word == NULL ? own[row * width + column]
                             : (int)(palette[swizzled(word[(TOP + row) * WORD_W + from + column])] & 0xFF));
        }
    }
    return width + (c != 'A' && c != 'V'); /* (those two lean into the next) */
}

static int write_word(const TextureHeader *const words[4], int x, int drawn) {
    const int start = x;
    const char *c;

    for (c = text; *c != '\0'; c++) {
        x += *c == ' ' ? SPACE : letter(words, *c, x, drawn);
    }
    return x - start;
}

/* font.tmr: one sheet of 512 x 512 in 4 bits from 0x90, its ASCII 10 x 20 texels each, 50 a row from row 460 */
static void write_in_font(void) {
    uint32_t lsn, size;
    u8 *file;
    int i, x, y;

    if (!port_disc_find_member("font.tmr", &lsn, &size) || size < 0x90 + 0x20000 || size > 0x40000) {
        return;
    }
    file = malloc((size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE * DISC_SECTOR_SIZE);
    if (file != NULL && port_disc_read(lsn, (size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE, file)) {
        for (i = 0; text[i] != '\0'; i++) {
            const int glyph = text[i] - ' ', left = glyph % 50 * 10, top = 460 + glyph / 50 * 20;

            for (y = 0; y < 20 && top + y < 512; y++) {
                for (x = 0; x < 10; x++) {
                    const int at = (top + y) * 512 + left + x;
                    const int value = file[0x90 + at / 2] >> (at & 1) * 4 & 15;

                    put((W - (int)strlen(text) * 13) / 2 + i * 13 + x, TOP + y, value * 17);
                }
            }
        }
    }
    free(file);
}

const TextureHeader *TitleImport_Picture(const TextureHeader *const words[4]) {
    int i, same = 1;

    if (made.header.tex0 != 0) {
        return &made.header;
    }
    for (i = 0; i < 3; i++) {
        same = same && hash_of((const u8 *)(words[known[i].word] + 1), WORD_TEXELS + 1024) == known[i].hash;
    }
    if (same) {
        write_word(words, (W - write_word(words, 0, 0)) / 2, 1);
    } else {
        write_in_font();
    }
    for (i = 0; i < 256; i++) {
        made.palette[swizzled(i)] = 0x80000000u | (u32)i * 0x010101u;
    }
    made.header = *words[0];
    made.header.image_size = W * H;
    /* (where the first choice's is: each is sent just before it is drawn) */
    made.header.tex0 = (words[0]->tex0 & ~TEX0_SIZE_MASK) | (u64)(W / 64) << 14 | (u64)9 << 26 | (u64)6 << 30;
    return &made.header;
}
