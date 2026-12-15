/* A replacement movie on a PS Vita (port/include/libmpeg.h, port_movie_replace_*; docs/port/VITA.md, "Movies"): a mod's
   movies/<NAME>.mp4 (H.264, any size up to 960 by 544) for the game's <NAME>.PSS, decoded by the Vita's video hardware
   (sceAvcdec) and shown over the whole screen by the renderer (port/gs/vita/vita_gs.cpp, port_vita_movie_frame), in place
   of the game's own pictures.

   The game's player runs as it is: its sound, its pace, its pictures dropped when late, a skip and its end are the
   game's. Each time it puts a picture on the screen (port_movie_replace_showing) the replacement's picture of the same
   number is shown, so the two need the same count of pictures. The game's pictures are still decoded (the player's end
   and its pace come from them) but not turned into colours (libmpeg.c).

   - The MP4 file: its moov box read whole (the samples' sizes, places and the decoder's SPS and PPS from avcC); the
     samples read one at a time as they are decoded, their NAL lengths turned into start codes.
   - A thread of its own decodes in display order into RING pictures in the GPU's memory (RGBA), at most RING - 3 in
     front of the one shown, so that a picture the GPU may still read is never written. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/videodec.h>

#include "libmpeg.h"
#include "port/mods.h"
#include "port/platform.h"
#include "port/settings.h"
#include "vita_movie.h"

int sceAvcdecDecodeFlush(SceAvcdecCtrl *decoder); /* (in the library, not in VitaSDK's header) */

static int in_gpu; /* the renderer has drawn a picture of the ring that it has not yet waited for */
/* A movie's pictures' memory left for the renderer to free once the GPU is done with it (port_vita_movie_released):
   the movie's end, on the game's thread, cannot wait for the renderer, which runs there too */
static pthread_mutex_t left_lock = PTHREAD_MUTEX_INITIALIZER;
static SceUID left_block = -1;
static void *left_ring;

static void free_ring(SceUID block, void *ring) {
    if (ring != NULL) {
        sceGxmUnmapMemory(ring);
    }
    if (block > 0) {
        sceKernelFreeMemBlock(block);
    }
}

void port_vita_movie_drawn(void) {
    __atomic_store_n(&in_gpu, 1, __ATOMIC_RELEASE);
}

void port_vita_movie_released(void) {
    pthread_mutex_lock(&left_lock);
    free_ring(left_block, left_ring);
    left_block = -1;
    left_ring = NULL;
    __atomic_store_n(&in_gpu, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&left_lock);
}

int port_vita_movie_in_gpu(void) {
    return __atomic_load_n(&in_gpu, __ATOMIC_ACQUIRE);
}

#define RING 5
#define MAX_W 960
#define MAX_H 544
#define PITCH 960

typedef struct {
    uint64_t offset;
    uint32_t size;
} Sample;

static struct {
    FILE *file;
    Sample *samples;
    uint32_t count;
    uint32_t width, height;
    uint32_t pitch; /* the pictures' rows, in pixels: the width to 16 */
    uint8_t *headers; /* the SPS and PPS with start codes, before the first sample */
    uint32_t headers_size;
    uint32_t length_size; /* of each NAL's length in a sample */
    uint32_t largest;

    SceAvcdecCtrl decoder;
    SceUID frame_block, es_block, ring_block;
    uint8_t *es;
    uint32_t es_size;
    uint8_t *ring;
    int library_up;

    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t moved;
    int thread_up;
    volatile int stop;
    int number[RING]; /* the picture each of the ring's holds (-1: none) */
    int decoded;      /* pictures out of the decoder */
    int wanted;       /* the picture the game shows */
    int ended;        /* the decoder has given all it will */
    int active;
    uint32_t serial;
    char name[64];
} movie;

/* ---- MP4 ------------------------------------------------------------------------------------------ */
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p) {
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}

/* The box `type` among the boxes from `at` to `end`: its contents (after its header), and their end */
static const uint8_t *find_box(const uint8_t *at, const uint8_t *end, const char *type, const uint8_t **box_end) {
    while (at + 8 <= end) {
        uint64_t size = be32(at);
        uint32_t header = 8;
        if (size == 1 && at + 16 <= end) {
            size = be64(at + 8);
            header = 16;
        } else if (size == 0) {
            size = (uint64_t)(end - at);
        }
        if (size < header || size > (uint64_t)(end - at)) {
            return NULL;
        }
        if (memcmp(at + 4, type, 4) == 0) {
            *box_end = at + size;
            return at + header;
        }
        at += size;
    }
    return NULL;
}

/* The boxes down a path of types ("trak/mdia/minf/stbl") */
static const uint8_t *find_path(const uint8_t *at, const uint8_t *end, const char *path, const uint8_t **box_end) {
    char type[5] = {0};
    while (*path) {
        memcpy(type, path, 4);
        at = find_box(at, end, type, &end);
        if (at == NULL) {
            return NULL;
        }
        path += path[4] == '/' ? 5 : 4;
    }
    *box_end = end;
    return at;
}

static int read_mp4(void) {
    uint8_t header[16];
    uint64_t at = 0;
    uint8_t *moov = NULL;
    uint64_t moov_size = 0;
    while (fseek(movie.file, (long)at, SEEK_SET) == 0 && fread(header, 1, 8, movie.file) == 8) {
        uint64_t size = be32(header);
        uint32_t head = 8;
        if (size == 1) {
            if (fread(header + 8, 1, 8, movie.file) != 8) {
                break;
            }
            size = be64(header + 8);
            head = 16;
        }
        if (size < head) {
            break;
        }
        if (memcmp(header + 4, "moov", 4) == 0 && size < (32u << 20)) {
            moov_size = size - head;
            moov = malloc(moov_size);
            if (moov == NULL || fread(moov, 1, moov_size, movie.file) != moov_size) {
                free(moov);
                return 0;
            }
            break;
        }
        at += size;
    }
    if (moov == NULL) {
        fprintf(stderr, "[movie] %s: no moov box\n", movie.name);
        return 0;
    }
    const uint8_t *end = moov + moov_size, *trak = moov, *trak_end = NULL, *stbl = NULL, *stbl_end = NULL;
    // (the video track: the one whose stsd has an avc1)
    const uint8_t *entry = NULL, *entry_end = NULL;
    while ((trak = find_box(trak, end, "trak", &trak_end)) != NULL) {
        stbl = find_path(trak, trak_end, "mdia/minf/stbl", &stbl_end);
        const uint8_t *stsd_end, *stsd = stbl ? find_box(stbl, stbl_end, "stsd", &stsd_end) : NULL;
        if (stsd != NULL && stsd + 8 <= stsd_end && (entry = find_box(stsd + 8, stsd_end, "avc1", &entry_end)) != NULL) {
            break;
        }
        trak = trak_end;
    }
    int ok = 0;
    if (trak == NULL || entry == NULL || entry + 78 > entry_end) {
        fprintf(stderr, "[movie] %s: no H.264 track\n", movie.name);
        goto done;
    }
    movie.width = (uint32_t)entry[24] << 8 | entry[25];
    movie.height = (uint32_t)entry[26] << 8 | entry[27];
    const uint8_t *avcc_end, *avcc = find_box(entry + 78, entry_end, "avcC", &avcc_end);
    if (avcc == NULL || avcc + 7 > avcc_end) {
        fprintf(stderr, "[movie] %s: no avcC\n", movie.name);
        goto done;
    }
    movie.length_size = (avcc[4] & 3u) + 1;
    movie.headers = malloc((size_t)(avcc_end - avcc) * 2 + 64);
    if (movie.headers == NULL) {
        goto done;
    }
    {
        const uint8_t *p = avcc + 5;
        for (int set = 0; set < 2 && p < avcc_end; set++) { // (the SPSs, then the PPSs)
            const unsigned n = set == 0 ? (*p++ & 31u) : *p++;
            for (unsigned i = 0; i < n && p + 2 <= avcc_end; i++) {
                const uint32_t len = (uint32_t)p[0] << 8 | p[1];
                p += 2;
                if (p + len > avcc_end) {
                    break;
                }
                static const uint8_t start[4] = {0, 0, 0, 1};
                memcpy(movie.headers + movie.headers_size, start, 4);
                memcpy(movie.headers + movie.headers_size + 4, p, len);
                movie.headers_size += 4 + len;
                p += len;
            }
        }
    }
    const uint8_t *stsz_end, *stsz = find_box(stbl, stbl_end, "stsz", &stsz_end);
    const uint8_t *stsc_end, *stsc = find_box(stbl, stbl_end, "stsc", &stsc_end);
    const uint8_t *stco_end, *stco = find_box(stbl, stbl_end, "stco", &stco_end);
    int wide = 0;
    if (stco == NULL) {
        stco = find_box(stbl, stbl_end, "co64", &stco_end);
        wide = 1;
    }
    if (stsz == NULL || stsc == NULL || stco == NULL || stsz + 12 > stsz_end || stsc + 8 > stsc_end || stco + 8 > stco_end) {
        fprintf(stderr, "[movie] %s: no sample tables\n", movie.name);
        goto done;
    }
    const uint32_t same = be32(stsz + 4);
    movie.count = be32(stsz + 8);
    if (movie.count == 0 || movie.count > 1000000 || (same == 0 && stsz + 12 + 4ull * movie.count > stsz_end)) {
        goto done;
    }
    movie.samples = calloc(movie.count, sizeof(Sample));
    if (movie.samples == NULL) {
        goto done;
    }
    for (uint32_t i = 0; i < movie.count; i++) {
        movie.samples[i].size = same ? same : be32(stsz + 12 + 4 * i);
        if (movie.samples[i].size > movie.largest) {
            movie.largest = movie.samples[i].size;
        }
    }
    {
        const uint32_t chunks = be32(stco + 4), entries = be32(stsc + 4);
        if (stco + 8 + (wide ? 8ull : 4ull) * chunks > stco_end || stsc + 8 + 12ull * entries > stsc_end) {
            goto done;
        }
        uint32_t sample = 0;
        for (uint32_t e = 0; e < entries && sample < movie.count; e++) {
            const uint8_t *r = stsc + 8 + 12 * e;
            const uint32_t first = be32(r), per = be32(r + 4);
            const uint32_t last = e + 1 < entries ? be32(r + 12) - 1 : chunks;
            for (uint32_t c = first; c <= last && c >= 1 && c <= chunks && sample < movie.count; c++) {
                uint64_t offset = wide ? be64(stco + 8 + 8 * (c - 1)) : be32(stco + 8 + 4 * (c - 1));
                for (uint32_t k = 0; k < per && sample < movie.count; k++) {
                    movie.samples[sample].offset = offset;
                    offset += movie.samples[sample].size;
                    sample++;
                }
            }
        }
        if (sample != movie.count) {
            fprintf(stderr, "[movie] %s: the chunks hold %u of %u samples\n", movie.name, sample, movie.count);
            goto done;
        }
    }
    ok = 1;
done:
    free(moov);
    return ok;
}

/* ---- Decoding ------------------------------------------------------------------------------------- */
/* A block of `size` to `unit`, its start on a boundary of `unit` too */
static SceUID alloc_block(const char *name, SceKernelMemBlockType type, uint32_t size, uint32_t unit, void **at) {
    size = (size + unit - 1) & ~(unit - 1);
    SceKernelAllocMemBlockOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    opt.attr = 4; // (SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT)
    opt.alignment = unit;
    SceUID block = sceKernelAllocMemBlock(name, type, size, &opt);
    if (block < 0) {
        block = sceKernelAllocMemBlock(name, type, size, NULL);
    }
    if (block >= 0) {
        sceKernelGetMemBlockBase(block, at);
    }
    return block;
}

/* Sample `i` read into the decoder's input with start codes (the SPS and PPS before the first). Its size, or 0. */
static uint32_t read_sample(uint32_t i) {
    const Sample *s = &movie.samples[i];
    uint32_t at = 0;
    if (i == 0) {
        memcpy(movie.es, movie.headers, movie.headers_size);
        at = movie.headers_size;
    }
    if (fseek(movie.file, (long)s->offset, SEEK_SET) != 0 || fread(movie.es + at, 1, s->size, movie.file) != s->size) {
        return 0;
    }
    for (uint32_t p = at; p + movie.length_size <= at + s->size;) { // (each NAL's length become a start code)
        uint32_t len = 0;
        for (uint32_t b = 0; b < movie.length_size; b++) {
            len = len << 8 | movie.es[p + b];
        }
        if (movie.length_size == 4) {
            movie.es[p] = movie.es[p + 1] = movie.es[p + 2] = 0;
            movie.es[p + 3] = 1;
        } else {
            return 0; // (only 4-byte lengths, which every encoder writes)
        }
        p += 4 + len;
    }
    return at + s->size;
}

/* One sample decoded, or the decoder flushed (`i` past the end): 1 when a picture came out */
static int decode(uint32_t i, int slot) {
    SceAvcdecPicture picture;
    memset(&picture, 0, sizeof(picture));
    picture.size = sizeof(picture);
    picture.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_RGBA8888;
    picture.frame.framePitch = movie.pitch;
    picture.frame.frameWidth = movie.pitch;
    picture.frame.frameHeight = (movie.height + 15) & ~15u;
    picture.frame.opt.rgba.alpha = 0xFF;
    picture.frame.pPicture[0] = movie.ring + (size_t)slot * PITCH * MAX_H * 4;
    SceAvcdecPicture *pictures[1] = {&picture};
    SceAvcdecArrayPicture out;
    memset(&out, 0, sizeof(out));
    out.numOfElm = 1;
    out.pPicture = pictures;
    SceAvcdecAu au;
    memset(&au, 0, sizeof(au));
    au.pts.upper = au.pts.lower = au.dts.upper = au.dts.lower = 0xFFFFFFFFu;
    if (i < movie.count) {
        au.es.pBuf = movie.es;
        au.es.size = read_sample(i);
        if (au.es.size == 0) {
            fprintf(stderr, "[movie] %s: sample %u not read\n", movie.name, i);
            return -1;
        }
        au.pts.lower = au.dts.lower = i;
    }
    const int err = sceAvcdecDecode(&movie.decoder, &au, &out);
    if (err < 0) {
        fprintf(stderr, "[movie] %s: sample %u: sceAvcdecDecode 0x%08x\n", movie.name, i, (unsigned)err);
        return -1;
    }
    return out.numOfOutput > 0;
}

static void *decode_thread(void *unused) {
    (void)unused;
    uint32_t i = 0;
    int flushed = 0;
    while (!movie.stop) {
        pthread_mutex_lock(&movie.lock);
        // (a picture not yet shown, or the GPU's of the last few, is never written)
        while (!movie.stop && movie.decoded > movie.wanted + RING - 3) {
            pthread_cond_wait(&movie.moved, &movie.lock);
        }
        const int slot = movie.decoded % RING;
        movie.number[slot] = -1;
        pthread_mutex_unlock(&movie.lock);
        if (movie.stop) {
            break;
        }
        int got;
        if (i < movie.count) {
            got = decode(i++, slot);
        } else {
            if (!flushed) {
                flushed = 1;
                sceAvcdecDecodeFlush(&movie.decoder);
            }
            got = decode(movie.count, slot);
            if (got <= 0) {
                break;
            }
        }
        if (got < 0) {
            break;
        }
        // (KF4_VITA_MOVIE_DUMP=N, a test: picture N as decoded, RGBA, to movie_<NAME>_N.raw in the data folder)
        static const char *dump = NULL;
        if (got && (dump = getenv("KF4_VITA_MOVIE_DUMP")) != NULL && atoi(dump) == movie.decoded) {
            char path[512];
            snprintf(path, sizeof(path), "%s/movie_%s_%d.raw", port_data_dir(), movie.name, movie.decoded);
            FILE *f = fopen(path, "wb");
            if (f != NULL) {
                fwrite(movie.ring + (size_t)slot * PITCH * MAX_H * 4, 4, (size_t)movie.pitch * movie.height, f);
                fclose(f);
            }
        }
        if (got) {
            pthread_mutex_lock(&movie.lock);
            movie.number[slot] = movie.decoded++;
            pthread_mutex_unlock(&movie.lock);
        }
    }
    pthread_mutex_lock(&movie.lock);
    movie.ended = 1;
    pthread_mutex_unlock(&movie.lock);
    fprintf(stderr, "[movie] %s: %d pictures decoded of %u\n", movie.name, movie.decoded, movie.count);
    return NULL;
}

static int start_decoder(void) {
    SceVideodecQueryInitInfoHwAvcdec init;
    memset(&init, 0, sizeof(init));
    init.size = sizeof(init);
    init.horizontal = MAX_W;
    init.vertical = MAX_H;
    init.numOfStreams = 1;
    // (the most reference pictures the library takes: 16, the most H.264 has, is refused; an x264 encode has 5 at
    // its slow presets)
    static const uint32_t refs[] = {16, 8, 6, 5, 4};
    int err = -1;
    for (unsigned r = 0; r < sizeof(refs) / sizeof(refs[0]) && err < 0; r++) {
        init.numOfRefFrames = refs[r];
        err = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    }
    if (err < 0) {
        fprintf(stderr, "[movie] sceVideodecInitLibrary: 0x%08x\n", (unsigned)err);
        return 0;
    }
    movie.library_up = 1;
    SceAvcdecQueryDecoderInfo query;
    memset(&query, 0, sizeof(query));
    query.horizontal = MAX_W;
    query.vertical = MAX_H;
    query.numOfRefFrames = init.numOfRefFrames;
    SceAvcdecDecoderInfo info;
    memset(&info, 0, sizeof(info));
    err = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &query, &info);
    if (err < 0) {
        fprintf(stderr, "[movie] sceAvcdecQueryDecoderMemSize: 0x%08x\n", (unsigned)err);
        return 0;
    }
    // (the decoder's memory: the main memory's physically contiguous, else video memory, which the renderer needs more
    // of with pictures between; on a 1 MB boundary, which
    // it seems to need: at a 256 KB one it was refused, 0x80620009)
    static const SceKernelMemBlockType kinds[2] = {SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                                                   SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW};
    const uint32_t frame_size = (info.frameMemSize + 1024 * 1024 - 1) & ~(1024u * 1024 - 1);
    err = -1;
    for (int k = 0; k < 2 && err < 0; k++) {
        void *frames = NULL;
        movie.frame_block = alloc_block("kf4-movie-decoder", kinds[k], frame_size, 1024 * 1024, &frames);
        if (movie.frame_block < 0) {
            continue;
        }
        movie.decoder.frameBuf.pBuf = frames;
        movie.decoder.frameBuf.size = frame_size;
        err = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &movie.decoder, &query);
        if (err < 0) {
            fprintf(stderr, "[movie] sceAvcdecCreateDecoder: 0x%08x (its memory at %p, %s)\n", (unsigned)err, frames,
                    k == 0 ? "main memory" : "video memory");
            sceKernelFreeMemBlock(movie.frame_block);
            movie.frame_block = -1;
        }
    }
    if (err < 0) {
        movie.decoder.handle = 0;
        return 0;
    }
    movie.es_size = movie.largest + movie.headers_size + 64;
    movie.es_block = alloc_block("kf4-movie-input", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, movie.es_size, 1024 * 1024,
                                 (void **)&movie.es);
    const uint32_t ring = PITCH * MAX_H * 4 * RING;
    movie.ring_block = alloc_block("kf4-movie-pictures", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ring, 256 * 1024, (void **)&movie.ring);
    if (movie.ring_block < 0) { // (the main memory's, which the GPU reads too)
        movie.ring_block = alloc_block("kf4-movie-pictures", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, ring, 1024 * 1024,
                                       (void **)&movie.ring);
    }
    if (movie.es_block < 0 || movie.ring_block < 0 ||
        sceGxmMapMemory(movie.ring, (ring + 256 * 1024 - 1) & ~(256u * 1024 - 1), SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) < 0) {
        fprintf(stderr, "[movie] no memory for the pictures\n");
        return 0;
    }
    memset(movie.ring, 0, ring);
    fprintf(stderr, "[movie] %s: %ux%u, %u pictures, %u reference pictures, the decoder's memory %u KB\n", movie.name, movie.width,
            movie.height, movie.count, (unsigned)init.numOfRefFrames, (unsigned)info.frameMemSize / 1024);
    return 1;
}

/* ---- What the game calls ------------------------------------------------------------------------- */
void port_movie_replace_close(void) {
    if (movie.thread_up) {
        pthread_mutex_lock(&movie.lock);
        movie.stop = 1;
        pthread_cond_broadcast(&movie.moved);
        pthread_mutex_unlock(&movie.lock);
        pthread_join(movie.thread, NULL);
        pthread_mutex_destroy(&movie.lock);
        pthread_cond_destroy(&movie.moved);
    }
    __atomic_store_n(&movie.active, 0, __ATOMIC_RELEASE);
    // (the renderer may still be drawing a picture of the ring: then it frees it at its next vblank, after the GPU)
    pthread_mutex_lock(&left_lock);
    if (__atomic_load_n(&in_gpu, __ATOMIC_ACQUIRE) && movie.ring != NULL) {
        free_ring(left_block, left_ring); // (an older one's, never drawn since: done long ago)
        left_block = movie.ring_block;
        left_ring = movie.ring;
        movie.ring_block = -1;
        movie.ring = NULL;
    }
    pthread_mutex_unlock(&left_lock);
    if (movie.decoder.handle != 0) {
        sceAvcdecDeleteDecoder(&movie.decoder);
    }
    if (movie.library_up) {
        sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
    }
    free_ring(movie.ring_block, movie.ring);
    SceUID blocks[2] = {movie.frame_block, movie.es_block};
    for (int i = 0; i < 2; i++) {
        if (blocks[i] > 0) {
            sceKernelFreeMemBlock(blocks[i]);
        }
    }
    if (movie.file != NULL) {
        fclose(movie.file);
    }
    free(movie.samples);
    free(movie.headers);
    memset(&movie, 0, sizeof(movie));
}

void port_movie_replace_open(const char *path) {
    port_movie_replace_close();
    // <NAME>.PSS's name: after the last \, / or :, to the dot
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '\\' || *p == '/' || *p == ':') {
            base = p + 1;
        }
    }
    size_t n = 0;
    while (base[n] && base[n] != '.' && base[n] != ';' && n + 1 < sizeof(movie.name)) {
        movie.name[n] = base[n];
        n++;
    }
    movie.name[n] = '\0';
    char file[96];
    snprintf(file, sizeof(file), "movies/%s.mp4", movie.name);
    const char *found = port_mods_find(file);
    if (found == NULL) {
        return; // (the game's own pictures)
    }
    movie.file = fopen(found, "rb");
    movie.frame_block = movie.es_block = movie.ring_block = -1;
    if (movie.file == NULL || !read_mp4() || movie.width == 0 || movie.height == 0 || movie.width > MAX_W ||
        movie.height > MAX_H || (movie.pitch = (movie.width + 15) & ~15u, !start_decoder())) {
        fprintf(stderr, "[movie] %s: the replacement %s is not played; the game's own pictures are\n", movie.name, found);
        port_movie_replace_close();
        return;
    }
    for (int i = 0; i < RING; i++) {
        movie.number[i] = -1;
    }
    pthread_mutex_init(&movie.lock, NULL);
    pthread_cond_init(&movie.moved, NULL);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    movie.thread_up = pthread_create(&movie.thread, &attr, decode_thread, NULL) == 0;
    pthread_attr_destroy(&attr);
    if (!movie.thread_up) {
        port_movie_replace_close();
        return;
    }
    __atomic_store_n(&movie.active, 1, __ATOMIC_RELEASE);
    port_event("movie: %s replaced by %s (the Vita's video hardware)", movie.name, found);
}

int port_movie_replace_active(void) {
    return __atomic_load_n(&movie.active, __ATOMIC_ACQUIRE);
}

void port_movie_replace_showing(const void *picture) {
    if (!port_movie_replace_active()) {
        return;
    }
    const int number = port_mpeg_picture_number(picture);
    if (number < 0) {
        return;
    }
    pthread_mutex_lock(&movie.lock);
    if (number > movie.wanted) {
        movie.wanted = number;
        pthread_cond_broadcast(&movie.moved);
    }
    pthread_mutex_unlock(&movie.lock);
}

int port_vita_movie_frame(PortVitaMovieFrame *frame) {
    if (!port_movie_replace_active()) {
        return 0;
    }
    pthread_mutex_lock(&movie.lock);
    // the wanted picture, or the latest before it when the decoder is behind
    int best = -1;
    for (int i = 0; i < RING; i++) {
        if (movie.number[i] >= 0 && movie.number[i] <= movie.wanted && (best < 0 || movie.number[i] > movie.number[best])) {
            best = i;
        }
    }
    if (best >= 0) {
        frame->pixels = movie.ring + (size_t)best * PITCH * MAX_H * 4;
        frame->width = movie.width;
        frame->height = movie.height;
        frame->pitch = movie.pitch;
        frame->number = (uint32_t)movie.number[best];
    }
    pthread_mutex_unlock(&movie.lock);
    return best >= 0;
}
