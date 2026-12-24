/* Finer sign pictures from the mods (port/include/port/signs.h): the pictures the game loaded, known by their
   indices' fingerprint, and each one's signs/mNNNN.png read once, the first time the renderer asks. PNG is read here
   (inflated by miniz, which libchdr brings): 8 bits a channel, grey, RGB, palette, grey and alpha or RGBA, not
   interlaced. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#endif

#include "port/mods.h"
#include "port/signs.h"

/* miniz (third_party/libchdr/deps/miniz-3.1.2), built into libchdr */
size_t tinfl_decompress_mem_to_mem(void *out, size_t out_length, const void *source, size_t source_length, int flags);
#define TINFL_FLAG_PARSE_ZLIB_HEADER 1
#define PNG_MAX_BYTES (64u << 20) /* a sign's PNG: 4096 x 2048 RGBA unpacked is 32 MB */

#define SIGN_W 512
#define SIGN_H 256
#define KNOWN 16 /* pictures kept by fingerprint, the last loaded first */

typedef struct {
    uint64_t fingerprint;
    int id;
    int tried;          /* its PNG looked for */
    uint32_t *rgba;     /* the finer picture, NULL none */
    uint32_t scale;
} Known;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Known known[KNOWN];
static int known_count;

uint64_t port_sign_fingerprint(const uint8_t *indices, size_t count) {
    uint64_t h = 0xCBF29CE484222325ull;
    size_t i;

    for (i = 0; i < count; i++) {
        h = (h ^ indices[i]) * 0x100000001B3ull;
    }
    return h;
}

void port_sign_loaded(int id, const void *file, size_t size) {
    const uint8_t *data = (const uint8_t *)file;
    static uint8_t indices[SIGN_W * SIGN_H];
    uint64_t tex0, fingerprint;
    uint32_t psm, width, height, i;
    int k;

    if (size < 0x20) {
        return;
    }
    memcpy(&tex0, data + 0x10, 8);
    psm = (uint32_t)(tex0 >> 20) & 0x3F;
    width = 1u << ((tex0 >> 26) & 15);
    height = 1u << ((tex0 >> 30) & 15);
    if (width != SIGN_W || height != SIGN_H) {
        return;
    }
    if (psm == 0x14) { /* PSMT4: two a byte, the first in the low four bits */
        if (size < 0x20 + SIGN_W * SIGN_H / 2) {
            return;
        }
        for (i = 0; i < SIGN_W * SIGN_H; i++) {
            uint8_t b = data[0x20 + i / 2];
            indices[i] = (i & 1) ? b >> 4 : b & 15;
        }
    } else if (psm == 0x13) { /* PSMT8 */
        if (size < 0x20 + SIGN_W * SIGN_H) {
            return;
        }
        memcpy(indices, data + 0x20, SIGN_W * SIGN_H);
    } else {
        return;
    }
    fingerprint = port_sign_fingerprint(indices, sizeof indices);
    pthread_mutex_lock(&lock);
    for (k = 0; k < known_count; k++) {
        if (known[k].fingerprint == fingerprint && known[k].id == id) {
            break;
        }
    }
    if (k == known_count) {
        if (known_count == KNOWN) { /* (the oldest let go: its picture kept, as a renderer may still hold it) */
            memmove(&known[0], &known[1], sizeof(Known) * (KNOWN - 1));
            known_count--;
        }
        k = known_count++;
        memset(&known[k], 0, sizeof(Known));
        known[k].fingerprint = fingerprint;
        known[k].id = id;
    }
    pthread_mutex_unlock(&lock);
}

/* ---- PNG ------------------------------------------------------------------------------------------------------ */
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* The PNG at path as RGBA (r in the low byte, the GS's alpha), *w x *h, a base_w x base_h picture 1 to 8 times as
   fine; NULL if it cannot be read or is another size */
static uint32_t *read_png(const char *path, uint32_t base_w, uint32_t base_h, uint32_t *w, uint32_t *h) {
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    struct stat info;
    /* (only a plain file: opening a pipe would wait for ever) */
    FILE *f = stat(path, &info) == 0 && (info.st_mode & S_IFMT) == S_IFREG ? fopen(path, "rb") : NULL;
    uint8_t *file = NULL, *idat = NULL, *raw = NULL, palette[256 * 4];
    size_t length = 0, idat_length = 0, raw_length = 0, at;
    long file_length;
    uint32_t width = 0, height = 0, depth = 0, colour = 0, interlace = 0, channels, stride, x, y;
    uint32_t *out = NULL;
    int i;

    for (i = 0; i < 256; i++) {
        palette[i * 4] = palette[i * 4 + 1] = palette[i * 4 + 2] = 0;
        palette[i * 4 + 3] = 255;
    }
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (file_length = ftell(f)) < 8 || (unsigned long)file_length > PNG_MAX_BYTES ||
        fseek(f, 0, SEEK_SET) != 0) {
        goto done;
    }
    length = (size_t)file_length;
    file = malloc(length);
    if (file == NULL || fread(file, 1, length, f) != length || memcmp(file, magic, 8) != 0) {
        goto done;
    }
    idat = malloc(length);
    if (idat == NULL) {
        goto done;
    }
    for (at = 8; at + 12 <= length;) {
        uint32_t size = be32(file + at);
        const uint8_t *type = file + at + 4, *body = file + at + 8;

        if (at + 12 + (size_t)size > length) {
            goto done;
        }
        if (memcmp(type, "IHDR", 4) == 0 && size >= 13) {
            width = be32(body), height = be32(body + 4);
            depth = body[8], colour = body[9], interlace = body[12];
        } else if (memcmp(type, "PLTE", 4) == 0) {
            for (i = 0; i < 256 && (uint32_t)i * 3 + 2 < size; i++) {
                memcpy(palette + i * 4, body + i * 3, 3);
            }
        } else if (memcmp(type, "tRNS", 4) == 0 && colour == 3) {
            for (i = 0; i < 256 && (uint32_t)i < size; i++) {
                palette[i * 4 + 3] = body[i];
            }
        } else if (memcmp(type, "IDAT", 4) == 0) {
            memcpy(idat + idat_length, body, size);
            idat_length += size;
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        at += 12 + size;
    }
    channels = colour == 0 ? 1 : colour == 2 ? 3 : colour == 3 ? 1 : colour == 4 ? 2 : colour == 6 ? 4 : 0;
    if (depth != 8 || channels == 0 || interlace != 0) {
        fprintf(stderr, "[signs] %s: not an 8-bit, not interlaced PNG\n", path);
        goto done;
    }
    /* the sizes it can be (a sign's, the buttons' sheet's), known before anything is unpacked */
    if (width % base_w != 0 || width / base_w < 1 || width / base_w > 8 || height != width / base_w * base_h) {
        fprintf(stderr, "[signs] %s: %ux%u is not %u x %u times 1 to 8\n", path, width, height, base_w, base_h);
        goto done;
    }
    stride = width * channels;
    raw_length = (size_t)(stride + 1) * height;
    raw = malloc(raw_length);
    if (raw == NULL || tinfl_decompress_mem_to_mem(raw, raw_length, idat, idat_length, TINFL_FLAG_PARSE_ZLIB_HEADER) !=
                           raw_length) {
        fprintf(stderr, "[signs] %s: its picture data cannot be read\n", path);
        goto done;
    }
    /* the rows' filters undone in place (each row: its filter byte, then the row) */
    for (y = 0; y < height; y++) {
        uint8_t *row = raw + (size_t)y * (stride + 1), filter = row[0], *p = row + 1;
        const uint8_t *up = y > 0 ? raw + (size_t)(y - 1) * (stride + 1) + 1 : NULL;

        for (x = 0; x < stride; x++) {
            int a = x >= channels ? p[x - channels] : 0, b = up ? up[x] : 0, c = up && x >= channels ? up[x - channels] : 0;

            switch (filter) {
            case 1: p[x] = (uint8_t)(p[x] + a); break;
            case 2: p[x] = (uint8_t)(p[x] + b); break;
            case 3: p[x] = (uint8_t)(p[x] + (a + b) / 2); break;
            case 4: p[x] = (uint8_t)(p[x] + paeth(a, b, c)); break;
            default: break;
            }
        }
    }
    out = malloc((size_t)width * height * 4);
    for (y = 0; y < height && out != NULL; y++) {
        const uint8_t *p = raw + (size_t)y * (stride + 1) + 1;

        for (x = 0; x < width; x++, p += channels) {
            uint32_t r, g, b, a;

            switch (colour) {
            case 0: r = g = b = p[0], a = 255; break;
            case 2: r = p[0], g = p[1], b = p[2], a = 255; break;
            case 3: r = palette[p[0] * 4], g = palette[p[0] * 4 + 1], b = palette[p[0] * 4 + 2], a = palette[p[0] * 4 + 3]; break;
            case 4: r = g = b = p[0], a = p[1]; break;
            default: r = p[0], g = p[1], b = p[2], a = p[3]; break;
            }
            a = (a * 128 + 127) / 255; /* (the GS's alpha: 0x80 opaque) */
            out[(size_t)y * width + x] = r | g << 8 | b << 16 | a << 24;
        }
    }
    *w = width;
    *h = height;
done:
    free(raw);
    free(idat);
    free(file);
    fclose(f);
    return out;
}

uint32_t *port_png_read(const char *path, uint32_t width, uint32_t height) {
    uint32_t w = 0, h = 0, *picture = read_png(path, width, height, &w, &h);

    if (picture != NULL && w != width) {
        fprintf(stderr, "[signs] %s: %ux%u, not %ux%u\n", path, w, h, width, height);
        free(picture);
        return NULL;
    }
    return picture;
}

int port_sign_finer(uint64_t fingerprint, const uint32_t **rgba, uint32_t *scale) {
    int k, found = 0;

    pthread_mutex_lock(&lock);
    for (k = known_count - 1; k >= 0; k--) {
        if (known[k].fingerprint == fingerprint) {
            break;
        }
    }
    if (k >= 0 && !known[k].tried) {
        char name[32], member[32];
        const char *path;

        known[k].tried = 1;
        snprintf(name, sizeof name, "signs/m%04d.png", known[k].id);
        snprintf(member, sizeof member, "msg/m%04d.tm2", known[k].id);
        path = port_mods_find_with(name, member); /* (the one made with the picture in use) */
        if (path != NULL) {
            uint32_t w = 0, h = 0, *picture = read_png(path, SIGN_W, SIGN_H, &w, &h);

            if (picture != NULL && w % SIGN_W == 0 && h == w / 2 && w / SIGN_W >= 1 && w / SIGN_W <= 8) {
                known[k].rgba = picture;
                known[k].scale = w / SIGN_W;
                fprintf(stderr, "[signs] %s: %ux%u, %u times as fine\n", path, w, h, known[k].scale);
            } else {
                if (picture != NULL) {
                    fprintf(stderr, "[signs] %s: %ux%u is not 512 x 256 times 1 to 8\n", path, w, h);
                }
                free(picture);
            }
        }
    }
    if (k >= 0 && known[k].rgba != NULL) {
        *rgba = known[k].rgba;
        *scale = known[k].scale;
        found = 1;
    }
    pthread_mutex_unlock(&lock);
    return found;
}

#ifdef __vita__
/* A picture moved out of the C heap into a block of its own, which the renderer can have the chip read where it is
   (vita_gs.cpp's bind): the hints' is 4 MB, and copied for the chip as the first menu opened it was 50 ms of that frame */
static uint32_t *chip_block(uint32_t *picture, uint32_t bytes) {
    void *base = NULL;
    SceUID block = sceKernelAllocMemBlock("kf4_buttons", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (bytes + 4095) & ~4095u, NULL);

    if (block < 0 || sceKernelGetMemBlockBase(block, &base) < 0) {
        return picture;
    }
    memcpy(base, picture, bytes);
    free(picture);
    return base;
}
#endif

/* The controller's buttons the menus show, finer (port/include/port/signs.h): the game's pictures of them in
   menu/menu.tmx, known by the FNV-1a of their indices as port/gs/shared/button_pictures_data.h lists them (the hints'
   only the English discs': their words are drawn in it), or the sheet by its colours as the shortcuts' HUD sends it */
typedef struct {
    const char *file;
    uint32_t width, height;
    uint64_t hashes[2];
    int tried;
    uint32_t *picture, scale;
    char *path; /* (found already, for the thread that reads it: port_mods_find_with's is one for all) */
} ButtonPicture;

static ButtonPicture button_pictures[] = {
    {"buttons/sheet.png", 128, 64, {0x8a6cfb7851a3a950ull, 0x9926de7dce105186ull}, 0, NULL, 0, NULL},
    {"buttons/hints.png", 512, 512, {0x09a9bef688af7d86ull, 0x64829617dad7e710ull}, 0, NULL, 0, NULL},
};
static uint64_t sheet_colours_hash;

static void buttons_load(ButtonPicture *b) { /* (with the lock) */
    const char *path;

    if (b->tried) {
        return;
    }
    b->tried = 1;
#ifdef __vita__ /* (the other renderers draw the game's pictures, or their own buttons: Glyphs) */
    path = b->path != NULL ? b->path : port_mods_find_with(b->file, "menu/menu.tmx");
#else
    path = NULL;
#endif
    if (path != NULL) {
        uint32_t w = 0, h = 0, *p = read_png(path, b->width, b->height, &w, &h);

        if (p != NULL) {
#ifdef __vita__
            p = chip_block(p, w * h * 4);
#endif
            b->picture = p;
            b->scale = w / b->width;
            fprintf(stderr, "[buttons] %s: %ux%u, %u times as fine\n", path, w, h, b->scale);
        }
    }
}

#ifdef __vita__
static int buttons_thread(SceSize size, void *unused) {
    size_t k;

    (void)size, (void)unused;
    for (k = 0; k < sizeof(button_pictures) / sizeof(button_pictures[0]); k++) {
        pthread_mutex_lock(&lock);
        if (button_pictures[k].path != NULL) {
            buttons_load(&button_pictures[k]);
        }
        pthread_mutex_unlock(&lock);
    }
    return sceKernelExitDeleteThread(0);
}

void port_buttons_start(void) {
    size_t k;
    SceUID thread;

    for (k = 0; k < sizeof(button_pictures) / sizeof(button_pictures[0]); k++) {
        const char *path = port_mods_find_with(button_pictures[k].file, "menu/menu.tmx");

        if (path != NULL) {
            button_pictures[k].path = strdup(path);
        } else {
            button_pictures[k].tried = 1; /* (none: nothing to look for) */
        }
    }
    thread = sceKernelCreateThread("kf4-buttons", buttons_thread, 0xB0, 0x8000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);

    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
}
#endif

void port_buttons_sheet_sent(const uint32_t *rgba) {
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;

    for (i = 0; i < 128 * 64; i++) {
        h = (h ^ rgba[i]) * 0x100000001b3ull;
    }
    pthread_mutex_lock(&lock);
    sheet_colours_hash = h;
    pthread_mutex_unlock(&lock);
}

int port_buttons_has_select(void) {
    int has;

    pthread_mutex_lock(&lock);
    buttons_load(&button_pictures[0]);
    has = button_pictures[0].picture != NULL;
    pthread_mutex_unlock(&lock);
    return has;
}

/* Which of the pictures is of that size (their count: none) */
#define BUTTON_PICTURES (sizeof(button_pictures) / sizeof(button_pictures[0]))
static size_t button_picture_of(uint32_t width, uint32_t height) {
    size_t k;

    for (k = 0; k < BUTTON_PICTURES; k++) {
        if (button_pictures[k].width == width && button_pictures[k].height == height) {
            break;
        }
    }
    return k;
}

int port_buttons_any(uint32_t width, uint32_t height) {
    const size_t k = button_picture_of(width, height);
    int any;

    if (k == BUTTON_PICTURES) {
        return 0;
    }
    if (pthread_mutex_trylock(&lock) != 0) {
        return 1; /* (being read) */
    }
    any = !button_pictures[k].tried || button_pictures[k].picture != NULL;
    pthread_mutex_unlock(&lock);
    return any;
}

/* The picture, if a mod has it (with the lock) */
static int button_picture_finer(ButtonPicture *b, const uint32_t **rgba, uint32_t *scale) {
    buttons_load(b);
    if (b->picture == NULL) {
        return 0;
    }
    *rgba = b->picture;
    *scale = b->scale;
    return 1;
}

int port_buttons_finer_known(uint64_t fingerprint, uint32_t width, uint32_t height, const uint32_t **rgba, uint32_t *scale) {
    const size_t k = button_picture_of(width, height);
    int found = 0;

    if (k < BUTTON_PICTURES && (fingerprint == button_pictures[k].hashes[0] || fingerprint == button_pictures[k].hashes[1])) {
        pthread_mutex_lock(&lock);
        found = button_picture_finer(&button_pictures[k], rgba, scale);
        pthread_mutex_unlock(&lock);
    }
    return found;
}

int port_buttons_finer(const void *texels, uint32_t unit, uint32_t width, uint32_t height, const uint32_t **rgba,
                       uint32_t *scale) {
    uint64_t h = 0xcbf29ce484222325ull;
    const size_t k = button_picture_of(width, height);
    size_t i;
    int found = 0;

    if (k == BUTTON_PICTURES || (unit != 1 && unit != 4) || (unit == 4 && k != 0)) {
        return 0;
    }
    /* (the hints' picture is blank at its top: any other of its size, a wall's, is known not to be it by a few texels.
       Its quarter of a million hashed took a Vita 6 ms, for each first seen while walking) */
    for (i = 1; k == 1 && i < 256; i++) {
        if (((const uint8_t *)texels)[i] != ((const uint8_t *)texels)[0]) {
            return 0;
        }
    }
    for (i = 0; i < (size_t)width * height; i++) {
        h = (h ^ (unit == 1 ? ((const uint8_t *)texels)[i] : ((const uint32_t *)texels)[i])) * 0x100000001b3ull;
    }
    pthread_mutex_lock(&lock);
    if (unit == 1 ? h == button_pictures[k].hashes[0] || h == button_pictures[k].hashes[1]
                  : sheet_colours_hash != 0 && h == sheet_colours_hash) {
        found = button_picture_finer(&button_pictures[k], rgba, scale);
    }
    pthread_mutex_unlock(&lock);
    return found;
}
