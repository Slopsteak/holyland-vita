/* title_import.c: PC-only. The title menu's words the disc has no picture of (port/include/port/title_import.h): IMPORT
   PS2 SAVES, and King's Field - The Ancient City+'s NEW GAME PLUS, NORMAL MODE, SORROW MODE and a note under each mode.
   Also the port's own line over the title's two of copyright, in their letters.

   The title's choices are pictures of words in a typewriter's capitals (title/title_menu2.tm2 to 5: PSMT8, 256 x 64, a
   palette of greys, black adding nothing to the picture behind). These are made of their letters as they are read from
   the disc, so that they are of a kind with them; the V and the 2, which no word has, are drawn here. On a disc whose
   title has other pictures (known by their bytes) they are written in the game's font (font.tmr's half-width letters,
   which every disc has), and in the same places all the same. The notes are in that font on every disc. */
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "gfx/texture.h"
#include "port/platform.h"
#include "port/title_import.h"
#include "release_text.h"

#define W 512
#define H 64
#define WORD_W 256 /* a choice's picture */
#define WORD_TEXELS (WORD_W * H)
#define ROWS 25    /* a letter's, from TOP */
#define TOP 22
#define TEX0_SIZE_MASK (0x3Full << 14 | 0xFFull << 26) /* TBW, TW, TH */
#define TEX0_PALETTE_MASK (0x3FFFull << 37)            /* CBP */
#define PALETTES 0x3B64 /* after the title's own and the game-over screen's, 4 blocks each */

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

/* where the others are: the picture, and the columns. The first set is IMPORT PS2 SAVES's, whose letters stand one apart;
   the second the Ancient City+'s, as its patch has them */
typedef struct {
    char letter;
    u8 picture, from, to;
} Place;

enum { PRESS_START, NEW_GAME, LOAD_GAME, OPTIONS, CONFIGURATION, GAME_OVER_QUIT, PICTURES };

static const Place import_places[] = {
    {'O', OPTIONS, 84, 99},   {'P', OPTIONS, 100, 115},       {'T', OPTIONS, 116, 130},       {'I', OPTIONS, 132, 140},
    {'S', OPTIONS, 176, 190}, {'R', CONFIGURATION, 144, 161}, {'A', CONFIGURATION, 162, 181}, {'M', NEW_GAME, 172, 194},
    {'E', NEW_GAME, 195, 211}, {0, 0, 0, 0},
};
static const Place plus_places[] = {
    {'A', NEW_GAME, 153, 171},   {'D', LOAD_GAME, 107, 126},     {'E', NEW_GAME, 194, 211},  {'G', NEW_GAME, 135, 152},
    {'L', LOAD_GAME, 57, 72},    {'M', NEW_GAME, 171, 194},      {'N', NEW_GAME, 62, 80},    {'O', OPTIONS, 84, 100},
    {'P', OPTIONS, 100, 115},    {'R', PRESS_START, 121, 136},   {'S', OPTIONS, 176, 190},   {'U', GAME_OVER_QUIT, 53, 69},
    {'W', NEW_GAME, 98, 121},    {0, 0, 0, 0},
};
/* the North American disc's */
static const u64 known[PICTURES] = {0xCB75D8B8E4BB5B8Dull, 0xDA6B8E98DCFD5B5Eull, 0xEE295D5EC687D968ull,
                                    0x36540E1462E84B2Aull, 0xFFAD246013D7E135ull, 0x8A1D572819277B4Cull};

static const struct {
    const char *text;
    const Place *places; /* NULL: a note */
    int apart, space;
} words[TITLE_WORD_COUNT] = {
    [TITLE_WORD_IMPORT] = {"IMPORT PS2 SAVES", import_places, 1, 15},
    [TITLE_WORD_NEW_GAME_PLUS] = {"NEW GAME PLUS", plus_places, 0, 14},
    [TITLE_WORD_NORMAL_MODE] = {"NORMAL MODE", plus_places, 0, 14},
    [TITLE_WORD_SORROW_MODE] = {"SORROW MODE", plus_places, 0, 14},
    [TITLE_WORD_NORMAL_NOTE] = {"The original game.", NULL, 0, 0},
    [TITLE_WORD_SORROW_NOTE] = {"The world has been distorted\nfurther by the darkness.", NULL, 0, 0},
    [TITLE_WORD_PORT] = {"Port by Slopsteak, 2026.", NULL, 0, 0},
    [TITLE_WORD_RESUME] = {"RESUME", plus_places, 0, 14},
};

/* The port's line: where its letters are in the North American disc's title/copy.tm2 (512 x 32, two lines of 15 rows): the
   line's first row, the columns. Three it has not are others of it turned round; the P is drawn here. */
#define LINE_ROWS 18
#define LINE_SPACE 5
enum { AS_IT_IS, MIRRORED, TURNED_DOWN, TURNED_UP }; /* (turned: half round, its foot put back on its row) */
static const struct {
    char letter;
    u8 top;
    u16 from, to;
    u8 way;
} line_places[] = {
    {'0', 0, 156, 166, AS_IT_IS},  {'2', 0, 147, 156, AS_IT_IS},  {'6', 15, 112, 121, TURNED_UP}, {'S', 15, 221, 230, AS_IT_IS},
    {'a', 15, 259, 266, AS_IT_IS}, {'b', 0, 375, 383, MIRRORED},  {'e', 0, 332, 341, AS_IT_IS},   {'l', 0, 274, 277, AS_IT_IS},
    {'o', 15, 230, 238, AS_IT_IS}, {'p', 0, 375, 383, TURNED_DOWN}, {'r', 0, 285, 290, AS_IT_IS}, {'s', 0, 315, 322, AS_IT_IS},
    {'t', 0, 310, 315, AS_IT_IS},  {',', 0, 234, 237, AS_IT_IS},  {'.', 0, 256, 261, AS_IT_IS},   {0, 0, 0, 0, 0},
};
static const u64 line_known = 0x613A92888B4B8D4Eull;
static const struct {
    char letter;
    u8 top, rows, width;
    const char *shades; /* " .:-=+*#%@", 28 each */
} line_drawn[] = {
    {'P', 2, 13, 11, ".======-.  :@@@@@@@*. :@*:::-%@= :@=    :@# :@=     @% :@=    :@# :@+:::-%@= :@@@@@@@*. :@*====-.  "
                     ":@=        :@=        :@=        .=:        "},
    {'k', 2, 13, 8, ".=:     :@=     :@=     :@=  .=-:@= .%@::@=:%@- :@%@@:  :@@%@*  :@%.+@- :@= .%@.:@=  =@*:@=  .%@.=:   :="},
    {'y', 5, 13, 7, ".=: .=:*@. =@-=@- *@..@+ %%  %%.@*  *@=@=  =@%@.  :@@%   @@*    %@-   =@@   +@@+   ==-    "},
    {0, 0, 0, 0, NULL},
};

typedef struct {
    _Alignas(16) TextureHeader header;
    u8 texels[W * H];
    u32 palette[256];
} Picture;

static Picture made[TITLE_WORD_COUNT];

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

static void put(Picture *out, int x, int y, int grey) {
    if (x >= 0 && x < W && y >= 0 && y < H && grey > out->texels[y * W + x]) {
        out->texels[y * W + x] = (u8)grey;
    }
}

/* one letter at x (out NULL: only measured); its width */
static int letter(Picture *out, const TextureHeader *const pictures[PICTURES], const Place *places, char c, int x) {
    const u8 *own = c == 'V' ? letter_v : letter_2;
    int width = c == 'V' ? 18 : 15, from = 0, row, column;
    const u8 *texels = NULL;
    const u32 *palette = NULL;

    for (; places->letter != 0; places++) {
        if (places->letter == c) {
            texels = (const u8 *)(pictures[places->picture] + 1);
            palette = (const u32 *)(texels + WORD_TEXELS);
            from = places->from;
            width = places->to - from;
        }
    }
    for (row = 0; out != NULL && row < ROWS; row++) {
        for (column = 0; column < width; column++) {
            put(out, x + column, TOP + row,
                texels == NULL ? own[row * width + column]
                               : (int)(palette[swizzled(texels[(TOP + row) * WORD_W + from + column])] & 0xFF));
        }
    }
    return width;
}

static int write_word(Picture *out, const TextureHeader *const pictures[PICTURES], TitleWord word, int x) {
    const int start = x;
    const char *c;

    for (c = words[word].text; *c != '\0'; c++) {
        if (*c == ' ') {
            x += words[word].space;
        } else { /* (A and V lean into the next) */
            x += letter(out, pictures, words[word].places, *c, x) + (*c != 'A' && *c != 'V' ? words[word].apart : 0);
        }
    }
    return x - start;
}

/* a file of the archive's, whole; NULL when it is not there or of another size */
static u8 *read_member(const char *name, uint32_t least, uint32_t most) {
    uint32_t lsn, size;
    u8 *file;

    if (!port_disc_find_member(name, &lsn, &size) || size < least || size > most) {
        return NULL;
    }
    size = (size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE;
    file = malloc((size_t)size * DISC_SECTOR_SIZE);
    if (file != NULL && !port_disc_read(lsn, size, file)) {
        free(file);
        file = NULL;
    }
    return file;
}

/* font.tmr: one sheet of 512 x 512 in 4 bits from 0xB0, its ASCII 10 x 20 texels each, 50 a row, in the upper two
   bits, black on white */
static void write_in_font(Picture *out, const char *text, int apart, int top) {
    u8 *file = read_member("font.tmr", 0xB0 + 0x20000, 0x40000);
    int length, i, x, y;

    while (file != NULL && *text != '\0') {
        length = (int)strcspn(text, "\n");
        for (i = 0; i < length; i++) {
            const int cell = ReleaseText_MenuHalfWidthFirstCell() + text[i] - ' ';
            const int left = cell % 50 * 10, row = cell / 50 * 20;

            for (y = 0; y < 20 && row + y < 512; y++) {
                for (x = 0; x < 10; x++) {
                    const int at = (row + y) * 512 + left + x;
                    const int value = file[0xB0 + at / 2] >> ((at & 1) * 4 + 2) & 3;

                    put(out, (W - length * apart) / 2 + i * apart + x, top + y, 255 - value * 85);
                }
            }
        }
        top += 24;
        text += length + (text[length] == '\n');
    }
    free(file);
}

/* one letter of the port's line at x (out NULL: only measured); its width with what is kept after it */
static int line_letter(Picture *out, const u8 *texels, char c, int x) {
    static const char shades[] = " .:-=+*#%@";
    const u32 *palette = (const u32 *)(texels + W * 32);
    int i, row, column;

    for (i = 0; line_drawn[i].letter != 0; i++) {
        if (line_drawn[i].letter == c) {
            const int width = line_drawn[i].width;

            for (row = 0; out != NULL && row < line_drawn[i].rows; row++) {
                for (column = 0; column < width; column++) {
                    const char *shade = strchr(shades, line_drawn[i].shades[row * width + column]);

                    put(out, x + column, line_drawn[i].top + row, shade != NULL ? (int)(shade - shades) * 28 : 0);
                }
            }
            return width;
        }
    }
    for (i = 0; line_places[i].letter != 0; i++) {
        if (line_places[i].letter == c) {
            const int width = line_places[i].to - line_places[i].from, way = line_places[i].way;

            for (row = 0; out != NULL && row < LINE_ROWS; row++) {
                const int from = way == TURNED_DOWN ? 19 - row : way == TURNED_UP ? 16 - row : row;

                for (column = 0; from >= 1 && from <= 15 && column < width; column++) {
                    const int at = line_places[i].from + (way == AS_IT_IS ? column : width - 1 - column);

                    put(out, x + column, row, (int)(palette[swizzled(texels[(line_places[i].top + from) * W + at])] & 0xFF));
                }
            }
            return width + (c == 'l'); /* (a round letter after it would touch) */
        }
    }
    return LINE_SPACE;
}

static void write_line(Picture *out, const char *text) {
    u8 *file = read_member("title/copy.tm2", sizeof(TextureHeader) + W * 32 + 1024, 0x8000);
    const u8 *texels = file + sizeof(TextureHeader);
    const char *c;
    int x = 0;

    if (file == NULL || hash_of(texels, W * 32 + 1024) != line_known) {
        write_in_font(out, text, 10, 0); /* (another disc's) */
    } else {
        for (c = text; *c != '\0'; c++) {
            x += line_letter(NULL, texels, *c, 0);
        }
        x = (W - x) / 2;
        for (c = text; *c != '\0'; c++) {
            x += line_letter(out, texels, *c, x);
        }
    }
    free(file);
}

/* whether a word's letters are where the places say */
static int letters_known(const TextureHeader *const pictures[PICTURES], const Place *places) {
    for (; places->letter != 0; places++) {
        const TextureHeader *picture = pictures[places->picture];

        if (picture == NULL || hash_of((const u8 *)(picture + 1), WORD_TEXELS + 1024) != known[places->picture]) {
            return 0;
        }
    }
    return 1;
}

const TextureHeader *TitleWord_Picture(TitleWord word, const TextureHeader *press_start, const TextureHeader *const choices[4]) {
    const TextureHeader *pictures[PICTURES] = {press_start, choices[0], choices[1], choices[2], choices[3], NULL};
    Picture *out = &made[word];
    u8 *quit = NULL;
    int i;

    if (out->header.tex0 != 0) {
        return &out->header;
    }
    if (word == TITLE_WORD_PORT) {
        write_line(out, words[word].text);
    } else if (words[word].places == NULL) {
        write_in_font(out, words[word].text, 10, 4);
    } else {
        if (words[word].places == plus_places) { /* (the U is the game-over screen's, not loaded with the title) */
            quit = read_member("title/gameover_quit.tm2", sizeof(TextureHeader) + WORD_TEXELS + 1024, 0x8000);
            pictures[GAME_OVER_QUIT] = (const TextureHeader *)quit;
        }
        if (letters_known(pictures, words[word].places)) {
            write_word(out, pictures, word, (W - write_word(NULL, pictures, word, 0)) / 2);
        } else {
            write_in_font(out, words[word].text, 13, TOP);
        }
        free(quit);
    }
    for (i = 0; i < 256; i++) {
        out->palette[swizzled(i)] = 0x80000000u | (u32)i * 0x010101u;
    }
    out->header = *choices[0];
    out->header.image_size = W * H;
    /* The texels where the first choice's are: each is sent just before it is drawn. The palette at a place of its own, as
       these pictures load one only when its place is another than the last one's (CLD 4) */
    out->header.tex0 = (choices[0]->tex0 & ~(TEX0_SIZE_MASK | TEX0_PALETTE_MASK)) | (u64)(W / 64) << 14 | (u64)9 << 26 |
                       (u64)6 << 30 | (u64)(PALETTES + 4 * word) << 37;
    return &out->header;
}
