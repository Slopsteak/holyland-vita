/* Myu's Ring (port/include/port/plus_ring.h), after kf4-plus's ps2_patch_ring.py */
#include "port/plus_ring.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/disc_release.h"
#include "port/platform.h"

#define RING 354
#define FIRST_WORN_ITEM 220        /* param/item_pct.prm's first row */
#define ROW 64                     /* bytes, of param/item_nam.prm and item_pct.prm */
#define NAME_BYTES 46
#define FIRST_DESCRIPTION 501      /* font.txc: the message of item 0's */
#define BONUS_KIND 0x1F            /* LevelRecordDef.bonus_kinds, bonus_amounts */
#define BONUS_AMOUNT 0x21
#define MP_RISES 5                 /* 1 MP every 150 / amount frames */
#define MODEL 7004                 /* its model's number, in the menus and in the world */
#define PATTERN 7002               /* a ring that lies in the Treasury */
#define SIZE 0.8                   /* the world's rings against the menus' */
#define FINER 4                    /* (whole units are too coarse for its notches) */
#define BLOCK_VERTICES 30          /* at most */
#define PIXELS 0x8000              /* 256 x 128 of 8 bits, then 0x400 of colours */
#define TEXTURE_BYTES 0x8520
#define MAX_STRIPS 256
#define MAX_VERTICES 2048

static const char ring_name[] = "Myu's Ring";
static const char description[] = /* 27 letters a line fit */
    "A powerful ring that the\nDark Folk tried to conceal.\nSlowly regenerates magic\npoints.";

static uint32_t u32_at(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t u16_at(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static float f32_at(const uint8_t *p) {
    uint32_t bits = u32_at(p);
    float value;

    memcpy(&value, &bits, 4);
    return value;
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_u16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_f32(uint8_t *p, double v) {
    float value = (float)v;
    uint32_t bits;

    memcpy(&bits, &value, 4);
    put_u32(p, bits);
}

/* `size` bytes of a member from its byte `at`, malloc'd; NULL when they are not there */
static uint8_t *read_part(const char *name, uint32_t at, uint32_t size) {
    uint32_t lsn, whole, first = at / DISC_SECTOR_SIZE, count;
    uint8_t *data;

    if (!port_disc_find_member(name, &lsn, &whole) || size == 0 || at > whole || size > whole - at) {
        return NULL;
    }
    count = (at + size + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE - first;
    data = malloc((size_t)count * DISC_SECTOR_SIZE);
    if (data != NULL && !port_disc_read(lsn + first, count, data)) {
        free(data);
        return NULL;
    }
    if (data != NULL) {
        memmove(data, data + at % DISC_SECTOR_SIZE, size);
    }
    return data;
}

static uint8_t *read_whole(const char *name, uint32_t *size) {
    return port_disc_find_member(name, NULL, size) ? read_part(name, 0, *size) : NULL;
}

/* text as the game's files have it; its bytes */
static uint32_t coded(const char *text, uint8_t *out) {
    uint32_t n = 0;

    for (; *text != '\0'; text++, n += 2) {
        put_u16(out + n, *text == '\n' ? 0x8000u : 0x800u | (uint32_t)(*text - ' '));
    }
    return n;
}

/* ---- The model ---- */
typedef struct {
    int first, count; /* of its vertices in the menus' model's list */
    int block;
} Strip;

/* the menus' model's strips, the longest first; how many */
static int read_strips(const uint8_t *model, uint32_t size, Strip *strips, const uint8_t **vertices) {
    const uint32_t count = u32_at(model + 0x50);
    uint32_t at = 16 + u32_at(model + 0x54);
    int total = 0;
    uint32_t i, k;

    if (count == 0 || count > MAX_STRIPS) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        Strip strip = {total, 0, -1};

        if (at + 32 > size) {
            return 0;
        }
        strip.count = (int)u16_at(model + at);
        if (strip.count < 3 || strip.count > BLOCK_VERTICES || total + strip.count > MAX_VERTICES ||
            at + 32 + 32 * (uint32_t)strip.count > size) {
            return 0;
        }
        for (k = 0; k < (uint32_t)strip.count; k++) {
            vertices[total++] = model + at + 32 + 32 * k;
        }
        at += 32 + 32 * (uint32_t)strip.count;
        for (k = i; k > 0 && strips[k - 1].count < strip.count; k--) {
            strips[k] = strips[k - 1];
        }
        strips[k] = strip;
    }
    return (int)count;
}

/* The strips as a model of the world's (PosedModelFile), with the packets' heads of another (`pattern`, pattern_size
   bytes); its size */
static uint32_t world_model(const uint8_t *model, uint32_t size, const uint8_t *pattern, uint32_t pattern_size, uint8_t *out,
                            uint32_t room) {
    static const uint8_t *vertices[MAX_VERTICES];
    static Strip strips[MAX_STRIPS];
    const uint32_t places = u32_at(model + 0x58), places_at = 16 + u32_at(model + 0x5C);
    const uint32_t normals = u32_at(model + 0x60), normals_at = 16 + u32_at(model + 0x64);
    const int strip_count = read_strips(model, size, strips, vertices);
    int in_block[MAX_STRIPS] = {0};
    int blocks = 0, total = 0, i, k, b;
    uint32_t at = 0x40;

    if (strip_count == 0 || pattern_size < 0xD0 + 16 || places > 0x10000 || normals > 0x10000 ||
        places_at + 16 * places > size || normals_at + 16 * normals > size) {
        return 0;
    }
    for (i = 0; i < strip_count; i++) {
        for (b = 0; b < blocks && in_block[b] + strips[i].count > BLOCK_VERTICES; b++) {
        }
        blocks += b == blocks;
        in_block[b] += strips[i].count;
        strips[i].block = b;
        total += strips[i].count;
    }
    if (0x40 + (uint32_t)blocks * (0x90 + 16) + 32 * (uint32_t)total + 16 > room) {
        return 0;
    }
    memset(out, 0, 0x40);
    for (b = 0; b < blocks; b++) {
        uint8_t *head = out + at;
        int first = 1;

        memcpy(head, pattern + 0x40, 0x90);
        put_u16(head, (uint32_t)in_block[b] * 2 + 9);
        put_u32(head + 0x70, (uint32_t)in_block[b] | 0x8000);
        head[0x8E] = (uint8_t)(in_block[b] * 4);
        at += 0x90;
        for (i = 0; i < strip_count; i++) {
            if (strips[i].block != b) {
                continue;
            }
            for (k = 0; k < strips[i].count; k++, at += 32) {
                const uint8_t *from = vertices[strips[i].first + k];
                const uint32_t place = u16_at(from), normal = u16_at(from + 2);
                uint8_t *to = out + at;
                int axis;

                if (place >= places || normal >= normals) {
                    return 0;
                }
                for (axis = 0; axis < 3; axis++) {
                    const double p = f32_at(model + places_at + 16 * place + 4 * (uint32_t)axis);
                    const double n = f32_at(model + normals_at + 16 * normal + 4 * (uint32_t)axis);

                    put_u16(to + 2 * axis, (uint32_t)(int32_t)rint(p * SIZE * FINER));
                    put_u16(to + 8 + 2 * axis, (uint32_t)(int32_t)rint(n * 4096 * FINER));
                }
                put_u16(to + 6, 1);
                put_u16(to + 14, k < 2 && !first ? 0x8000u : 0); /* (a strip begins) */
                put_u16(to + 16, (uint32_t)(int32_t)rint((double)f32_at(from + 8) * 4096));
                put_u16(to + 18, (uint32_t)(int32_t)rint((double)f32_at(from + 12) * 4096));
                put_u16(to + 20, 4096);
                put_u16(to + 22, 0);
                for (axis = 0; axis < 4; axis++) {
                    put_u16(to + 24 + 2 * axis, 128);
                }
            }
            first = 0;
        }
        memset(out + at, 0, 12);
        put_u32(out + at + 12, b > 0 ? 0x17000000u : 0x14000000u); /* VIF: start VU1's program, or go on */
        at += 16;
    }
    memcpy(out + at, pattern + pattern_size - 16, 16);
    at += 16;
    put_u32(out, at);
    put_u16(out + 4, 1);
    put_u16(out + 6, (uint32_t)(total - 2 * blocks));
    put_u32(out + 8, (uint32_t)total);
    put_f32(out + 0x10 + 4, -5.0);              /* where and how it lies: down a little, and flat */
    put_f32(out + 0x10 + 12, 3.14159265358979323846 / 2);
    for (i = 0; i < 3; i++) {
        put_f32(out + 0x28 + 4 * i, 1.0 / FINER);
    }
    put_u32(out + 0x34, 0x40);
    put_u16(out + 0x38, (uint32_t)blocks);
    return at;
}

/* The Treasury's map with one more kind of item in its list: the list's last texture is followed, as far as the game
   goes by its size, by the new model at the file's end. 1 when it was done */
static int add_to_map(const char *map) {
    uint32_t size, model_size, texture_size = 0, pattern_size = 0, at, kinds_at, last = 0, part, skip, made;
    uint8_t *head = NULL, *kinds = NULL, *pattern = NULL, *texture = NULL, *model = NULL, *tail = NULL;
    const uint8_t *picture;
    int i, done = 0, count = 0;

    if (!port_disc_find_member(map, NULL, &size) || size < 0x17C0 || (head = read_part(map, 0, 0x100)) == NULL) {
        goto out;
    }
    at = u32_at(head + 0x20);
    kinds_at = 0x17C0 + u16_at(head + 0x3C) * 0x80 + u16_at(head + 0x3E) * 0x40 + 0x200 + u16_at(head + 0x40) * 0x80 +
               u16_at(head + 0x42) * 0x60 + u16_at(head + 0x44) * 0x40;
    if ((kinds = read_part(map, kinds_at, 64)) == NULL) {
        goto out;
    }
    while (count < 32 && !(kinds[2 * count + 1] & 0x80)) {
        uint32_t kind = u16_at(kinds + 2 * count), sizes[2];

        for (i = 0; i < 2; i++) { /* its model, then its texture: each begins with its size */
            uint8_t *word = read_part(map, at, 4);

            if (word == NULL) {
                goto out;
            }
            sizes[i] = u32_at(word);
            free(word);
            if (sizes[i] < 4 || sizes[i] > size - at || (kind == MODEL)) {
                goto out; /* (not a list, or it has the ring) */
            }
            if (kind == PATTERN) {
                uint8_t **into = i == 0 ? &pattern : &texture;

                free(*into);
                *into = read_part(map, at, sizes[i]);
                *(i == 0 ? &pattern_size : &texture_size) = sizes[i];
            }
            last = at;
            at += sizes[i];
        }
        count++;
    }
    model = read_whole("menu/select/i7004.mod", &model_size);
    if (count == 0 || count >= 31 || pattern == NULL || texture == NULL || texture_size != TEXTURE_BYTES || model == NULL ||
        model_size < 0x68 || u32_at(model + 12) > model_size - 32 || model_size - u32_at(model + 12) - 32 < PIXELS + 0x400 ||
        u32_at(model + u32_at(model + 12) + 4) != PIXELS) {
        goto out;
    }
    picture = model + u32_at(model + 12) + 32;
    memcpy(texture + 0xB0, picture, PIXELS);
    memcpy(texture + 0x8120, picture + PIXELS, 0x400);
    skip = (0u - size) & 15;
    part = 0x20000;
    if ((tail = calloc(part, 1)) == NULL || (made = world_model(model, model_size, pattern, pattern_size, tail + skip,
                                                                part - skip - TEXTURE_BYTES - 16)) == 0) {
        goto out;
    }
    memcpy(tail + skip + made, texture, TEXTURE_BYTES);
    part = skip + made + TEXTURE_BYTES;
    part += (0u - (size + part)) & 15;
    {
        const PortDiscChange changes[] = {
            {0, 4, size + part},                             /* the file's size */
            {last, 4, size + skip - last},                   /* the last texture's: to the ring's model */
            {kinds_at + 2 * (uint32_t)count, 2, MODEL},
        };

        done = port_disc_extend_member(map, changes, 3, tail, part);
    }
out:
    free(head);
    free(kinds);
    free(pattern);
    free(texture);
    free(model);
    free(tail);
    return done;
}

void port_plus_ring_apply(void) {
    const int japanese = port_disc_info()->language == DISC_LANGUAGE_JAPANESE; /* (it has its name there) */
    uint32_t size;
    uint8_t *data;
    int named = 0, worn = 0, told = 0, placed;

    data = read_whole("param/item_nam.prm", &size);
    if (data != NULL && size >= (RING + 1) * ROW) {
        uint8_t *name = data + RING * ROW;

        if (!japanese) {
            memset(name, 0xFF, NAME_BYTES);
            coded(ring_name, name);
        }
        named = japanese || port_disc_replace_member("param/item_nam.prm", data, size);
    }
    free(data);
    data = read_whole("param/item_pct.prm", &size);
    if (data != NULL && size >= (RING - FIRST_WORN_ITEM + 1) * ROW) {
        uint8_t *row = data + (RING - FIRST_WORN_ITEM) * ROW;

        row[BONUS_KIND] = MP_RISES;
        row[BONUS_AMOUNT] = 1;
        worn = port_disc_replace_member("param/item_pct.prm", data, size);
    }
    free(data);
    data = read_part("font.txc", 0, 4 * (FIRST_DESCRIPTION + RING + 1));
    if (data != NULL && port_disc_find_member("font.txc", NULL, &size)) {
        uint8_t text[2 * sizeof(description)];
        const uint32_t bytes = coded(description, text);
        const PortDiscChange change = {4 * (FIRST_DESCRIPTION + RING), 4, size};

        put_u16(text + bytes, 0xFFFF);
        told = port_disc_extend_member("font.txc", &change, 1, text, bytes + 2);
    }
    free(data);
    placed = add_to_map("116.map");
    if (!named || !worn || !told || !placed) {
        fprintf(stderr, "[plus] Myu's Ring: not all of it could be made (name %d, effect %d, description %d, place %d)\n", named,
                worn, told, placed);
    }
}

void port_plus_logo_apply(const char *folder) {
    static const char *const halves[2] = {"title_logo1.tm2", "title_logo2.tm2"};
    const uint32_t bytes = 32 + 256 * 256 * 4; /* what the North American disc's are */
    uint8_t *data[2] = {NULL, NULL};
    char name[512];
    int i, whole = 0;

    for (i = 0; i < 2; i++) {
        uint32_t size = 0;
        FILE *f;

        snprintf(name, sizeof(name), "title/%s", halves[i]);
        if (!port_disc_find_member(name, NULL, &size) || size != bytes) {
            break; /* (the other discs' titles are King's Field IV) */
        }
        snprintf(name, sizeof(name), "%s/%s", folder, halves[i]);
        if ((f = fopen(name, "rb")) == NULL) {
            break;
        }
        data[i] = malloc(bytes);
        whole += data[i] != NULL && fread(data[i], 1, bytes, f) == bytes;
        fclose(f);
    }
    for (i = 0; i < 2 && whole == 2; i++) {
        snprintf(name, sizeof(name), "title/%s", halves[i]);
        port_disc_replace_member(name, data[i], bytes);
    }
    free(data[0]);
    free(data[1]);
}
