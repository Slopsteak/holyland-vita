/* A replacement movie on a PS Vita (port/include/libmpeg.h, port_movie_replace_play; docs/port/VITA.md, "Movies"): a
   mod's movies/<NAME>.mp4 played in place of the disc's <NAME>.PSS by the system's movie player (sceAvPlayer), its
   picture and its sound both: H.264 and AAC on the Vita's media hardware, on the player's own clock. The movie ends
   when the file does, or at START where the game lets it be skipped; the game's own player (gfx/movie.c, the MPEG-2
   pictures of port/sdk/libmpeg.c and the PSS's sound) does not run, so a replacement may be any length.

   - The game's Movie_Play calls port_movie_replace_play, which plays the whole of it a vblank at a time (so the
     game's display goes on), and returns 0 when there is no replacement or it could not start: then the game's
     own movie plays as on the PS2.
   - The renderer (port/gs/vita/vita_gs.cpp, movie_over) takes the player's newest picture at each vblank
     (port_vita_movie_frame) and draws it over the whole screen: YUV 4:2:0 in two planes, made colours by the
     GPU's texture unit.
   - The sound: a thread of its own takes the player's and puts it out on a sound port of its own, at the
     player's volume (F1's) and the game's for the movie.
   - The pictures' memory is the GPU's (video memory, else the main memory's physically contiguous): what the
     player lets go while the GPU may still be reading it (the movie's end) is freed by the renderer once it has
     waited for the GPU (port_vita_movie_released). */
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/audioout.h>
#include <psp2/avplayer.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>

#include "libgraph.h"
#include "libmpeg.h"
#include "port/audio.h"
#include "port/host.h"
#include "port/mods.h"
#include "port/platform.h"
#include "port/settings.h"
#include "vita_movie.h"

/* ---- The GPU's memory the player asks for --------------------------------------------------------- */
#define BLOCKS 64
static struct {
    void *at;
    SceUID block;
    int left; /* let go by the player while the GPU may read it: freed by port_vita_movie_released */
} blocks[BLOCKS];
static pthread_mutex_t blocks_lock = PTHREAD_MUTEX_INITIALIZER;
static int in_gpu; /* the renderer has drawn a picture of the player's that it has not yet waited for */

/* A block of `size` to `unit`, its start on a boundary of `unit` too */
static SceUID alloc_block(const char *name, SceKernelMemBlockType type, uint32_t size, uint32_t unit, void **at) {
    size = (size + unit - 1) & ~(unit - 1);
    SceKernelAllocMemBlockOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    opt.attr = 4; /* (SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT) */
    opt.alignment = unit;
    SceUID block = sceKernelAllocMemBlock(name, type, size, &opt);
    if (block < 0) { /* (the main memory's contiguous part takes no alignment option: its blocks are on 1 MB anyway) */
        block = sceKernelAllocMemBlock(name, type, size, NULL);
    }
    if (block >= 0) {
        sceKernelGetMemBlockBase(block, at);
    }
    return block;
}

static void free_block(int i) {
    sceGxmUnmapMemory(blocks[i].at);
    sceKernelFreeMemBlock(blocks[i].block);
    blocks[i].at = NULL;
    blocks[i].block = 0;
    blocks[i].left = 0;
}

static uint32_t gpu_bytes, gpu_most; /* (for the log) */

static void *alloc_gpu(void *unused, uint32_t alignment, uint32_t size) {
    (void)unused;
    (void)alignment; /* (the blocks' 256 KB or 1 MB is more than it asks) */
    void *at = NULL;
    uint32_t unit = 256 * 1024;
    SceUID block = alloc_block("kf4-movie", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, size, unit, &at);
    if (block < 0) { /* (with pictures between and 4x multisampling, the renderer has most of the video memory) */
        unit = 1024 * 1024;
        block = alloc_block("kf4-movie", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, size, unit, &at);
    }
    if (block < 0) {
        SceKernelFreeMemorySizeInfo free_now;
        memset(&free_now, 0, sizeof(free_now));
        free_now.size = sizeof(free_now);
        sceKernelGetFreeMemorySize(&free_now);
        fprintf(stderr, "[movie] no memory for %u bytes of pictures: 0x%08x (free: %d KB main, %d KB video, %d KB contiguous)\n",
                (unsigned)size, (unsigned)block, free_now.size_user / 1024, free_now.size_cdram / 1024, free_now.size_phycont / 1024);
        return NULL;
    }
    const uint32_t whole = (size + unit - 1) & ~(unit - 1);
    pthread_mutex_lock(&blocks_lock);
    int i = 0;
    while (i < BLOCKS && blocks[i].at != NULL) {
        i++;
    }
    if (i == BLOCKS) {
        pthread_mutex_unlock(&blocks_lock);
        sceKernelFreeMemBlock(block);
        return NULL;
    }
    sceGxmMapMemory(at, whole, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    blocks[i].at = at;
    blocks[i].block = block;
    blocks[i].left = 0;
    gpu_bytes += whole;
    gpu_most = gpu_bytes > gpu_most ? gpu_bytes : gpu_most;
    pthread_mutex_unlock(&blocks_lock);
    return at;
}

static void free_gpu(void *unused, void *at) {
    (void)unused;
    pthread_mutex_lock(&blocks_lock);
    for (int i = 0; i < BLOCKS; i++) {
        if (blocks[i].at == at) {
            SceKernelMemBlockInfo info;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (sceKernelGetMemBlockInfoByAddr(at, &info) >= 0) {
                gpu_bytes -= info.mappedSize;
            }
            if (__atomic_load_n(&in_gpu, __ATOMIC_ACQUIRE)) {
                blocks[i].left = 1;
            } else {
                free_block(i);
            }
            break;
        }
    }
    pthread_mutex_unlock(&blocks_lock);
}

static void *alloc_main(void *unused, uint32_t alignment, uint32_t size) {
    (void)unused;
    return memalign(alignment < 16 ? 16 : alignment, size);
}

static void free_main(void *unused, void *at) {
    (void)unused;
    free(at);
}

void port_vita_movie_drawn(void) {
    __atomic_store_n(&in_gpu, 1, __ATOMIC_RELEASE);
}

void port_vita_movie_released(void) {
    pthread_mutex_lock(&blocks_lock);
    for (int i = 0; i < BLOCKS; i++) {
        if (blocks[i].at != NULL && blocks[i].left) {
            free_block(i);
        }
    }
    __atomic_store_n(&in_gpu, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&blocks_lock);
}

int port_vita_movie_in_gpu(void) {
    return __atomic_load_n(&in_gpu, __ATOMIC_ACQUIRE);
}

/* ---- The MP4's display size --------------------------------------------------------------------- */
/* The player gives its pictures padded to whole macroblocks (726 wide as 736, 540 high as 544) and says no more;
   the size to show is the video track's header's (tkhd), its width and height as shown */
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* The box of `type` from `at` to `end` (the boxes at that level), or NULL; its contents from *inside to *box_end */
static const uint8_t *find_box(const uint8_t *at, const uint8_t *end, const char *type, const uint8_t **inside,
                               const uint8_t **box_end) {
    while (end - at >= 8) {
        uint64_t size = be32(at);
        size_t head = 8;
        if (size == 1 && end - at >= 16) {
            size = (uint64_t)be32(at + 8) << 32 | be32(at + 12);
            head = 16;
        } else if (size == 0) {
            size = (uint64_t)(end - at);
        }
        if (size < head || size > (uint64_t)(end - at)) {
            return NULL;
        }
        if (memcmp(at + 4, type, 4) == 0) {
            *inside = at + head;
            *box_end = at + size;
            return at;
        }
        at += size;
    }
    return NULL;
}

static int display_size(const char *path, uint32_t *width, uint32_t *height) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    /* (the top level read a box header at a time, to moov, which is read whole) */
    uint8_t head[16];
    long at = 0;
    uint8_t *moov = NULL;
    size_t moov_size = 0;
    while (moov == NULL && fseek(f, at, SEEK_SET) == 0 && fread(head, 1, 16, f) >= 8) {
        uint64_t size = be32(head);
        if (size == 1) {
            size = (uint64_t)be32(head + 8) << 32 | be32(head + 12);
        }
        if (size < 8) {
            break;
        }
        if (memcmp(head + 4, "moov", 4) == 0 && size < 64 * 1024 * 1024) {
            moov_size = (size_t)size;
            moov = malloc(moov_size);
            if (moov == NULL || fseek(f, at, SEEK_SET) != 0 || fread(moov, 1, moov_size, f) != moov_size) {
                free(moov);
                moov = NULL;
                break;
            }
        }
        at += (long)size;
    }
    fclose(f);
    if (moov == NULL) {
        return 0;
    }
    int found = 0;
    const uint8_t *trak = moov + 8, *moov_end = moov + moov_size, *trak_in, *trak_end;
    while (!found && find_box(trak, moov_end, "trak", &trak_in, &trak_end) != NULL) {
        const uint8_t *tkhd_in, *tkhd_end, *mdia_in, *mdia_end, *hdlr_in, *hdlr_end;
        if (find_box(trak_in, trak_end, "tkhd", &tkhd_in, &tkhd_end) != NULL &&
            find_box(trak_in, trak_end, "mdia", &mdia_in, &mdia_end) != NULL &&
            find_box(mdia_in, mdia_end, "hdlr", &hdlr_in, &hdlr_end) != NULL && hdlr_end - hdlr_in >= 12 &&
            memcmp(hdlr_in + 8, "vide", 4) == 0) {
            const size_t where = tkhd_in[0] == 1 ? 88 : 76; /* (the version's sizes of its times) */
            if ((size_t)(tkhd_end - tkhd_in) >= where + 8) {
                *width = be32(tkhd_in + where) >> 16;
                *height = be32(tkhd_in + where + 4) >> 16;
                found = *width != 0 && *height != 0;
            }
        }
        trak = trak_end;
    }
    free(moov);
    return found;
}

/* ---- The player --------------------------------------------------------------------------------- */
/* (the player's events, as the PS4's: 1 stopped, 2 ready, 3 playing, 4 paused, 5 buffering; 0x20 on, warnings
   and errors) */
enum { EVENT_STOP = 1, EVENT_PLAY = 3, EVENT_WARNING = 0x20 };

static struct {
    SceAvPlayerHandle player;
    volatile int active;  /* the renderer may take its pictures */
    volatile int stopped; /* the player said it stopped (the file's end) */
    volatile int playing; /* the player said it plays */
    volatile int sound_on;
    pthread_t sound_thread;
    int sound_up;
    uint32_t sound_frames, sound_rate; /* (for the log) */
    unsigned volume; /* the game's, 0 to 0x3FFF */
    uint32_t shown_w, shown_h; /* the MP4's display size, or 0 */
    PortVitaMovieFrame frame;
    int have_frame;
    char name[32];
} movie;

static void on_event(void *unused, int32_t id, int32_t source, void *data) {
    (void)unused;
    (void)data;
    if (id == EVENT_STOP) {
        movie.stopped = 1;
    } else if (id == EVENT_PLAY) {
        movie.playing = 1;
    }
    port_event("movie: %s, the player's event 0x%x (stream %d)", movie.name, (unsigned)id, (int)source);
}

/* The sound: the player's, put out as it comes on a port of its own (the output's pace is the player's clock's) */
static void *sound_main(void *unused) {
    (void)unused;
    enum { GRAIN = 1024 }; /* (an AAC frame's samples) */
    const int out = port_options.no_audio ? -1
                                          : sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, GRAIN, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    if (!port_options.no_audio && out < 0) {
        fprintf(stderr, "[movie] no sound output: sceAudioOutOpenPort gave 0x%08x\n", (unsigned)out);
    }
    int rate = 48000, channels = 2, gain = -1;
    while (movie.sound_on) {
        SceAvPlayerFrameInfo f;
        memset(&f, 0, sizeof(f));
        if (!sceAvPlayerGetAudioData(movie.player, &f) || f.pData == NULL) {
            sceKernelDelayThread(2000);
            continue;
        }
        movie.sound_frames++;
        movie.sound_rate = f.details.audio.sampleRate;
        if (out < 0) {
            continue;
        }
        const int new_gain = (int)((long long)port_audio_device_gain() * SCE_AUDIO_OUT_MAX_VOL / 0x10000 * movie.volume / 0x3FFF);
        if (new_gain != gain) {
            gain = new_gain;
            int both[2] = {gain, gain};
            sceAudioOutSetVolume(out, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, both);
        }
        if ((int)f.details.audio.sampleRate != rate || f.details.audio.channelCount != channels) {
            rate = (int)f.details.audio.sampleRate;
            channels = f.details.audio.channelCount;
            sceAudioOutSetConfig(out, GRAIN, rate, channels == 1 ? SCE_AUDIO_OUT_MODE_MONO : SCE_AUDIO_OUT_MODE_STEREO);
        }
        sceAudioOutOutput(out, f.pData);
    }
    if (out >= 0) {
        sceAudioOutOutput(out, NULL); /* (what is queued plays out) */
        sceAudioOutReleasePort(out);
    }
    return NULL;
}

static void close_player(void) {
    __atomic_store_n(&movie.active, 0, __ATOMIC_RELEASE);
    if (movie.sound_up) {
        movie.sound_on = 0;
        pthread_join(movie.sound_thread, NULL);
        movie.sound_up = 0;
    }
    if (movie.player != 0) {
        sceAvPlayerStop(movie.player);
        sceAvPlayerClose(movie.player);
    }
    movie.player = 0;
    movie.have_frame = 0;
}

static int module_up;

static int load_module(void) {
    if (!module_up) {
        int err = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
        if (err < 0) {
            SceKernelFreeMemorySizeInfo free_now;
            memset(&free_now, 0, sizeof(free_now));
            free_now.size = sizeof(free_now);
            sceKernelGetFreeMemorySize(&free_now);
            fprintf(stderr, "[movie] the system's movie player did not load: 0x%08x (free: %d KB main, %d KB video, %d KB contiguous)\n",
                    (unsigned)err, free_now.size_user / 1024, free_now.size_cdram / 1024, free_now.size_phycont / 1024);
            return 0;
        }
        module_up = 1;
    }
    return 1;
}

/* Starts the player on `file`: 1 when it plays */
static int open_player(const char *file) {
    if (!load_module()) {
        return 0;
    }
    SceAvPlayerInitData init;
    memset(&init, 0, sizeof(init));
    init.memoryReplacement.allocate = alloc_main;
    init.memoryReplacement.deallocate = free_main;
    init.memoryReplacement.allocateTexture = alloc_gpu;
    init.memoryReplacement.deallocateTexture = free_gpu;
    init.eventReplacement.eventCallback = on_event;
    init.basePriority = 0xA0;
    init.numOutputVideoFrameBuffers = 4; /* (the one on the screen, one the GPU may still read, and the player's) */
    init.autoStart = SCE_TRUE;
    init.debugLevel = 0;
    gpu_most = gpu_bytes = 0;
    movie.player = sceAvPlayerInit(&init);
    if (movie.player == 0 || ((uint32_t)movie.player >> 16) == 0x806A) { /* (a handle is an address: an error is 0x806Axxxx) */
        fprintf(stderr, "[movie] sceAvPlayerInit: 0x%08x\n", (unsigned)movie.player);
        movie.player = 0;
        return 0;
    }
    int err = sceAvPlayerAddSource(movie.player, file);
    if (err < 0) {
        fprintf(stderr, "[movie] sceAvPlayerAddSource: 0x%08x\n", (unsigned)err);
        close_player();
        return 0;
    }
    /* (up to 3 s for it to start: the file read, its streams found) */
    for (int waited = 0; !movie.playing && !sceAvPlayerIsActive(movie.player); waited++) {
        if (movie.stopped || waited >= 300) {
            fprintf(stderr, "[movie] the player did not start (%s)\n", movie.stopped ? "it stopped" : "in 3 s");
            close_player();
            return 0;
        }
        sceKernelDelayThread(10000);
    }
    movie.sound_on = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 32 * 1024);
    movie.sound_up = pthread_create(&movie.sound_thread, &attr, sound_main, NULL) == 0;
    pthread_attr_destroy(&attr);
    __atomic_store_n(&movie.active, 1, __ATOMIC_RELEASE);
    return 1;
}

/* ---- What the game calls ------------------------------------------------------------------------- */
int port_movie_replace_play(const char *path, int (*skip_requested)(void), unsigned volume) {
    memset(&movie, 0, sizeof(movie));
    /* <NAME>.PSS's name: after the last \, / or :, to the dot */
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
    /* (a 4:3 picture's own file, <NAME>-4x3.mp4, when the picture is 4:3, and the other when there is only one) */
    char wide[96], narrow[96];
    snprintf(wide, sizeof(wide), "movies/%s.mp4", movie.name);
    snprintf(narrow, sizeof(narrow), "movies/%s-4x3.mp4", movie.name);
    const char *found = port_mods_find(port_widescreen() ? wide : narrow);
    if (found == NULL) {
        found = port_mods_find(port_widescreen() ? narrow : wide);
    }
    if (found == NULL) {
        return 0; /* (the game's own movie) */
    }
    movie.volume = volume > 0x3FFF ? 0x3FFF : volume;
    if (!display_size(found, &movie.shown_w, &movie.shown_h)) {
        movie.shown_w = movie.shown_h = 0;
    }
    if (!open_player(found)) {
        fprintf(stderr, "[movie] %s: the replacement %s is not played; the game's own movie is\n", movie.name, found);
        return 0;
    }
    port_event("movie: %s replaced by %s (the Vita's movie player)", movie.name, found);
    /* A vblank at a time to the file's end (the game's display goes on, and the renderer shows the pictures); START
       ends it where the game lets it, from the start (the game's player waits for its eleventh picture, which it has
       decoded a moment after it starts; the game reads START as a press, so one held from the menu does not count) */
    int skipped = 0;
    uint32_t vblanks = 0;
    while (!movie.stopped && sceAvPlayerIsActive(movie.player)) {
        if (movie.frame.number == 0 && vblanks >= 120) { /* (2 s with no picture: it could not play it) */
            break;
        }
        if (skip_requested != NULL && skip_requested()) {
            skipped = 1;
            break;
        }
        sceGsSyncV(0);
        vblanks++;
    }
    close_player();
    if (movie.frame.number == 0 && !skipped) {
        fprintf(stderr, "[movie] %s: the replacement %s showed nothing; the game's own movie plays\n", movie.name, found);
        return 0;
    }
    fprintf(stderr, "[movie] %s: %u pictures shown in %u vblanks and %u sound frames of %u Hz, %s; the player's video memory at "
                    "most %u KB\n",
            movie.name, (unsigned)movie.frame.number, (unsigned)vblanks, (unsigned)movie.sound_frames, (unsigned)movie.sound_rate,
            skipped ? "skipped" : "to its end", (unsigned)(gpu_most / 1024));
    return 1;
}

/* The renderer, at each vblank: the player's newest picture */
int port_vita_movie_frame(PortVitaMovieFrame *frame) {
    if (!__atomic_load_n(&movie.active, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    SceAvPlayerFrameInfo f;
    memset(&f, 0, sizeof(f));
    if (sceAvPlayerGetVideoData(movie.player, &f) && f.pData != NULL) {
        const uint32_t w = f.details.video.width, h = f.details.video.height;
        movie.frame.pixels = f.pData;
        movie.frame.pitch = (w + 15) & ~15u;
        movie.frame.rows = (h + 15) & ~15u;
        /* (the display size, where it is the picture less its padding; else, as an anamorphic picture's, only its
           shape) */
        const int cropped = movie.shown_w <= w && movie.shown_w + 16 > w && movie.shown_h <= h && movie.shown_h + 16 > h;
        movie.frame.width = cropped ? movie.shown_w : w;
        movie.frame.height = cropped ? movie.shown_h : h;
        movie.frame.shape = movie.shown_w != 0 ? (float)movie.shown_w / (float)movie.shown_h : (float)w / (float)h;
        movie.frame.number++;
        movie.have_frame = 1;
        /* (KF4_VITA_MOVIE_DUMP=N, a test: picture N as the player gave it, YUV 4:2:0, to movie_<NAME>_N.yuv in the
           data folder; copied first, as a file is not written from video memory) */
        const char *dump = getenv("KF4_VITA_MOVIE_DUMP");
        if (dump != NULL && (uint32_t)atoi(dump) == movie.frame.number) {
            char path[512];
            snprintf(path, sizeof(path), "%s/movie_%s_%u.yuv", port_data_dir(), movie.name, (unsigned)movie.frame.number);
            const size_t size = (size_t)movie.frame.pitch * movie.frame.rows * 3 / 2;
            uint8_t *copy = malloc(size);
            FILE *d = copy != NULL ? fopen(path, "wb") : NULL;
            if (d != NULL) {
                memcpy(copy, f.pData, size);
                fwrite(copy, 1, size, d);
                fclose(d);
            }
            free(copy);
            fprintf(stderr, "[movie] picture %u: %ux%u (%ux%u in memory, shown %.3f wide to high), at %llu ms\n",
                    (unsigned)movie.frame.number, (unsigned)movie.frame.width, (unsigned)movie.frame.height, (unsigned)w,
                    (unsigned)h, (double)movie.frame.shape, (unsigned long long)f.timeStamp);
        }
    }
    if (!movie.have_frame) {
        return 0;
    }
    *frame = movie.frame;
    return 1;
}
