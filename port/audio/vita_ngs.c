/* The PS Vita's own sound library, NGS (port/audio/vita_ngs.h). For now a test, KF4_VITA_NGS_TEST: a sound file
   played through NGS's reverb, the reverb alone written to files, each of NGS's own reverb settings and a few rooms
   of I3DL2's (the reverb's settings are I3DL2's: levels in millibels, times in seconds), to be heard beside the
   SPU2's reverb (docs/port/VITA.md, "Sound"). Nothing is played: NGS's master buss is read back, not sent to the
   sound output.

   NGS is not in the SDK's headers (only psp2/ngs_internal.h, without its structures): what is used of it is
   declared here, as vita-headers' psp2/ngs.h (upstream), the Minecraft PE port's and Vita3K's
   (ngs/modules/reverb.h) lay it out. */
#include "vita_ngs.h"

#include <malloc.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>

#include "spu2.h"

/* ---- NGS, as much of it as is used --------------------------------------------------------------------------- */
typedef uint32_t NgsHandle; /* a system, rack, voice or patch */

typedef struct {
    void *data;
    uint32_t size;
} NgsBuffer;

typedef struct {
    int32_t max_racks, max_voices, granularity, sample_rate, max_modules;
} NgsSystemParams;

typedef struct {
    const void *voice_definition;
    int32_t voices, channels_per_voice, max_patches_per_input, patches_per_output;
    void *user_data;
} NgsRack;

typedef struct {
    NgsHandle source;
    int32_t source_output, source_output_slot; /* (-1: the first free) */
    NgsHandle destination;
    int32_t destination_input;
} NgsPatchSetup;

typedef struct {
    float m[2][2];
} NgsVolumes;

typedef struct {
    uint32_t id, size;
} NgsParamsHeader;

typedef struct {
    const void *buffer;
    int32_t bytes;
    int16_t loops, next;
} NgsPlayerBuffer;

typedef struct {
    NgsParamsHeader header;
    NgsPlayerBuffer buffers[4];
    float frequency, scalar;
    int32_t lead_in, limit, start_byte;
    int8_t channels, channel_map[2], type, reserved, start_buffer, pad[2];
} NgsPlayerParams;

typedef struct {
    NgsParamsHeader header;
    float room, room_hf, decay_time, decay_hf_ratio, reflections, reflections_delay, reverb, reverb_delay, diffusion,
        density, hf_reference;
    int32_t early_pattern[2];
    float early_scalar, lf_reference, room_lf, dry_mb;
} NgsReverbParams;

#define NGS_PARAMS_ID(module, index, version) (((module) & 0xFFFF) | ((version) & 0xFF) << 16 | ((index) & 0xFF) << 24)
#define NGS_PLAYER_MODULE 0x5CE6
#define NGS_REVERB_MODULE 0x5CE7
#define NGS_PLAYER_PARAMS NGS_PARAMS_ID(NGS_PLAYER_MODULE, 1, 1)
#define NGS_REVERB_PARAMS 0x01015CE7
#define NGS_SIMPLE_VOICE_PLAYER 0 /* the simple voice's modules */
#define NGS_REVERB_BUSS_REVERB 1  /* the reverb buss's: 0 its input's mixer */
#define NGS_MASTER_BUSS_OUTPUT 1

int sceNgsSystemGetRequiredMemorySize(const NgsSystemParams *params, uint32_t *size);
int sceNgsSystemInit(void *memory, uint32_t size, const NgsSystemParams *params, NgsHandle *system);
int sceNgsSystemUpdate(NgsHandle system);
int sceNgsSystemRelease(NgsHandle system);
int sceNgsRackGetRequiredMemorySize(NgsHandle system, const NgsRack *rack, uint32_t *size);
int sceNgsRackInit(NgsHandle system, NgsBuffer *memory, const NgsRack *rack, NgsHandle *handle);
int sceNgsRackGetVoiceHandle(NgsHandle rack, uint32_t index, NgsHandle *voice);
int sceNgsRackRelease(NgsHandle rack, void *callback);
int sceNgsVoiceInit(NgsHandle voice, const void *preset, uint32_t flags);
int sceNgsVoicePlay(NgsHandle voice);
int sceNgsVoiceKill(NgsHandle voice);
int sceNgsVoiceLockParams(NgsHandle voice, uint32_t module, uint32_t params_id, NgsBuffer *params);
int sceNgsVoiceUnlockParams(NgsHandle voice, uint32_t module);
int sceNgsVoiceGetStateData(NgsHandle voice, uint32_t module, void *memory, uint32_t size);
int sceNgsPatchCreateRouting(const NgsPatchSetup *setup, NgsHandle *patch);
int sceNgsVoicePatchSetVolumesMatrix(NgsHandle patch, const NgsVolumes *volumes);
int sceNgsModuleGetNumPresets(NgsHandle system, uint32_t module, uint32_t *count);
int sceNgsModuleGetPreset(NgsHandle system, uint32_t module, uint32_t index, NgsBuffer *params);
const void *sceNgsVoiceDefGetSimpleVoice(void);
const void *sceNgsVoiceDefGetReverbBuss(void);
const void *sceNgsVoiceDefGetMasterBuss(void);

static int reverb_open(int frames, int lag);
static void run_job(void);
#define MODE_PASS 10

/* ---- The test ---------------------------------------------------------------------------------------------------
   (where it is, for the watchdog: a hang inside NGS is reported with the call it is in) */
static const char *volatile stage = "start";
static volatile uint32_t stage_count;

static int watchdog(SceSize args, void *argp) {
    uint32_t last = 0;
    int still = 0;

    (void)args, (void)argp;
    for (;;) {
        sceKernelDelayThread(1000000);
        if (stage_count != last) {
            last = stage_count, still = 0;
        } else if (++still == 3) {
            fprintf(stderr, "[ngs] stuck for 3 s in %s (step %u)\n", stage, (unsigned)last);
        }
    }
    return 0;
}
#define STAGE(name) (stage = (name), stage_count++)
#define GRANULE 512 /* frames an update */
#define RATE 48000

/* A room of I3DL2's (DirectSound's DSFX_I3DL2_ENVIRONMENT_PRESET_*): room and room HF (mB), decay (s), its HF ratio,
   reflections (mB) and their delay (s), reverb (mB) and its delay (s), diffusion and density (%), HF reference (Hz) */
typedef struct {
    const char *name;
    float values[11];
} Room;

static const Room rooms[] = {
    {"room", {-1000, -454, 0.40f, 0.83f, -1646, 0.002f, 53, 0.003f, 100, 100, 5000}},
    {"stoneroom", {-1000, -300, 2.31f, 0.64f, -711, 0.012f, 83, 0.017f, 100, 100, 5000}},
    {"mediumhall", {-1000, -600, 1.80f, 0.70f, -1300, 0.015f, -800, 0.030f, 100, 100, 5000}},
    {"largehall", {-1000, -600, 1.80f, 0.70f, -2000, 0.030f, -1400, 0.060f, 100, 100, 5000}},
    {"concerthall", {-1000, -500, 3.92f, 0.70f, -1230, 0.020f, -2, 0.029f, 100, 100, 5000}},
    {"auditorium", {-1000, -476, 4.32f, 0.59f, -789, 0.020f, -289, 0.030f, 100, 100, 5000}},
    {"cave", {-1000, 0, 2.91f, 1.30f, -602, 0.015f, -302, 0.022f, 100, 100, 5000}},
    {"hangar", {-1000, -1000, 10.05f, 0.23f, -602, 0.020f, 198, 0.030f, 100, 100, 5000}},
};

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* a 48 kHz 16-bit stereo WAV's samples, in a new allocation */
static int16_t *read_wav(const char *path, uint32_t *frames) {
    FILE *f = fopen(path, "rb");
    uint8_t header[12], chunk[8];
    int16_t *samples = NULL;

    *frames = 0;
    if (f == NULL || fread(header, 1, 12, f) != 12 || memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
        if (f) {
            fclose(f);
        }
        return NULL;
    }
    while (fread(chunk, 1, 8, f) == 8) {
        uint32_t size = le32(chunk + 4);

        if (memcmp(chunk, "data", 4) == 0) {
            samples = memalign(16, size);
            if (samples && fread(samples, 1, size, f) == size) {
                *frames = size / 4;
            }
            break;
        }
        fseek(f, (long)((size + 1) & ~1u), SEEK_CUR);
    }
    fclose(f);
    return samples;
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

static int write_wav(const char *path, const int16_t *samples, uint32_t frames) {
    uint8_t header[44];
    FILE *f = fopen(path, "wb");

    if (f == NULL) {
        return 0;
    }
    memcpy(header, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\0\0\0\0\0\0\0\0\x04\0\x10\0data\0\0\0\0", 44);
    put32(header + 4, 36 + frames * 4);
    put32(header + 24, RATE);
    put32(header + 28, RATE * 4);
    put32(header + 40, frames * 4);
    fwrite(header, 1, 44, f);
    fwrite(samples, 4, frames, f);
    fclose(f);
    return 1;
}

static void *alloc_rack(NgsHandle system, const NgsRack *rack, NgsHandle *handle) {
    NgsBuffer memory = {NULL, 0};
    int r = sceNgsRackGetRequiredMemorySize(system, rack, &memory.size);

    if (r < 0 || (memory.data = memalign(256, memory.size)) == NULL) {
        fprintf(stderr, "[ngs] a rack's size: 0x%08x\n", (unsigned)r);
        return NULL;
    }
    if ((r = sceNgsRackInit(system, &memory, rack, handle)) < 0) {
        fprintf(stderr, "[ngs] sceNgsRackInit: 0x%08x\n", (unsigned)r);
        free(memory.data);
        return NULL;
    }
    return memory.data;
}

static void patch(NgsHandle from, NgsHandle to, float volume) {
    NgsPatchSetup setup = {from, 0, -1, to, 0};
    NgsVolumes volumes = {{{volume, 0}, {0, volume}}};
    NgsHandle p;
    int r = sceNgsPatchCreateRouting(&setup, &p);

    if (r < 0) {
        fprintf(stderr, "[ngs] sceNgsPatchCreateRouting: 0x%08x\n", (unsigned)r);
        return;
    }
    sceNgsVoicePatchSetVolumesMatrix(p, &volumes);
}

/* the time this thread has run, in microseconds (not the time it waited) */
static uint64_t run_us(void) {
    SceKernelThreadInfo info;

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0) {
        return 0;
    }
    return (uint64_t)info.runClocks;
}

static void print_reverb(const char *name, const NgsReverbParams *p) {
    fprintf(stderr,
            "[ngs] %s: room %.0f, HF %.0f, decay %.2f s (HF ratio %.2f), reflections %.0f after %.3f s, reverb %.0f "
            "after %.3f s, diffusion %.0f, density %.0f, HF at %.0f, early pattern %d %d x %.2f, LF at %.0f %.0f, dry %.0f\n",
            name, p->room, p->room_hf, p->decay_time, p->decay_hf_ratio, p->reflections, p->reflections_delay, p->reverb,
            p->reverb_delay, p->diffusion, p->density, p->hf_reference, (int)p->early_pattern[0], (int)p->early_pattern[1],
            p->early_scalar, p->lf_reference, p->room_lf, p->dry_mb);
}

/* One rendering: the clip through the reverb set as `settings`, its output (the reverb alone) to `path` */
static void render(NgsHandle system, NgsHandle player, NgsHandle reverb, NgsHandle master, const int16_t *clip,
                   uint32_t frames, const NgsReverbParams *settings, const char *path) {
    NgsBuffer params;
    int16_t *out = memalign(16, (size_t)(frames + GRANULE) * 4);
    uint32_t done = 0, updates = 0;
    uint64_t busy = 0, longest = 0, ran_from = run_us(), wall_from = sceKernelGetProcessTimeWide();
    int r;

    if (out == NULL) {
        return;
    }
    STAGE("kill player");
    sceNgsVoiceKill(player);
    STAGE("kill reverb");
    sceNgsVoiceKill(reverb);
    STAGE("init reverb");
    sceNgsVoiceInit(reverb, NULL, 0);
    STAGE("lock reverb");
    if ((r = sceNgsVoiceLockParams(reverb, NGS_REVERB_BUSS_REVERB, NGS_REVERB_PARAMS, &params)) < 0) {
        fprintf(stderr, "[ngs] the reverb's settings: 0x%08x\n", (unsigned)r);
        free(out);
        return;
    }
    memcpy(params.data, settings, sizeof(*settings) < params.size ? sizeof(*settings) : params.size);
    ((NgsReverbParams *)params.data)->header.id = NGS_REVERB_PARAMS;
    ((NgsReverbParams *)params.data)->header.size = sizeof(NgsReverbParams);
    STAGE("unlock reverb");
    if ((r = sceNgsVoiceUnlockParams(reverb, NGS_REVERB_BUSS_REVERB)) < 0) {
        fprintf(stderr, "[ngs] the reverb's settings refused: 0x%08x\n", (unsigned)r);
    }
    STAGE("init player");
    sceNgsVoiceInit(player, NULL, 0);
    STAGE("lock player");
    if (sceNgsVoiceLockParams(player, NGS_SIMPLE_VOICE_PLAYER, NGS_PLAYER_PARAMS, &params) >= 0) {
        NgsPlayerParams *p = params.data;

        memset(p, 0, sizeof(*p));
        p->header.id = NGS_PLAYER_PARAMS;
        p->header.size = sizeof(*p);
        p->buffers[0].buffer = clip;
        p->buffers[0].bytes = (int32_t)(frames * 4);
        p->buffers[0].next = -1;
        p->frequency = RATE;
        p->scalar = 1.0f;
        p->channels = 2;
        p->channel_map[0] = 0;
        p->channel_map[1] = 1;
        p->type = 0; /* PCM */
        STAGE("unlock player");
        if ((r = sceNgsVoiceUnlockParams(player, NGS_SIMPLE_VOICE_PLAYER)) < 0) {
            fprintf(stderr, "[ngs] the player's settings refused: 0x%08x\n", (unsigned)r);
        }
    }
    STAGE("play");
    sceNgsVoicePlay(reverb);
    sceNgsVoicePlay(player);
    while (done < frames) {
        uint64_t from = sceKernelGetProcessTimeWide(), took;

        STAGE("update");
        sceNgsSystemUpdate(system);
        STAGE("get output");
        took = sceKernelGetProcessTimeWide() - from;
        busy += took;
        longest = took > longest ? took : longest;
        updates++;
        sceNgsVoiceGetStateData(master, NGS_MASTER_BUSS_OUTPUT, out + (size_t)done * 2, GRANULE * 4);
        done += GRANULE;
    }
    {
        const uint64_t ran = run_us() - ran_from, wall = sceKernelGetProcessTimeWide() - wall_from;

        fprintf(stderr, "[ngs] %s: %u updates of %d frames, %.0f ms in them for %.2f s of sound (%.0f us an update, the "
                        "longest %.0f us); this thread ran %.0f ms of the %.0f ms\n",
                path, (unsigned)updates, GRANULE, busy / 1e3, frames / (double)RATE, (double)busy / updates,
                (double)longest, ran / 1e3, wall / 1e3);
    }
    write_wav(path, out, frames);
    free(out);
}

/* ---- In the game: the SPU2's reverbs made by NGS --------------------------------------------------------------------
   Each SPU2 core whose reverb mode NGS can match gives its reverb's input to a tap (cmake/ico_audio_edits.cmake), not to
   its own reverb. A buffer's input is played by a voice of NGS's through a reverb buss while the next buffer is made,
   on a thread here; what comes out is added to that next buffer. So the reverb is a buffer late, and each setting's
   first echo is a buffer sooner than the PS2 mode's. The voices play a ring of four granules, each written just before
   NGS's update plays it. */
#define RING 4

typedef struct {
    float decay, hf_ratio, first; /* ring time (s), its high pitches' share, first echo (s): the PS2's, measured */
    float level;                  /* the PS2's level against NGS's, on the game's music (KF4_VITA_NGS_COMPARE=1) */
} Mode;

/* by libsd's mode: 0 off, room, studio A, B, C, hall, space, echo, delay, pipe; a decay of 0: not NGS's (studio A's
   first echo, 6 ms, is sooner than a buffer). Space rings longer than the PS2's 3.9 s, so that its highs, which NGS
   keeps no longer than the middle, last as long (heard: the shorter one sounded shorter and duller). Measured
   2026-12-14 at maps 26, 107, 33, 9 and 37. */
static const Mode modes[10] = {
    {0}, {0.80f, 0.86f, 0.035f, 1.05f}, {0}, {0.95f, 0.88f, 0.035f, 1.39f}, {2.25f, 0.85f, 0.037f, 1.98f},
    {2.05f, 1.00f, 0.039f, 2.15f}, {4.50f, 1.00f, 0.047f, 2.67f}, {0}, {0}, {0},
};
/* (MODE_PASS, 10: the test's, the input as it is, no reverb) */

static struct {
    int on, frames, lag; /* lag: the frames by which the output is late (0 in the test, a buffer in the game) */
    NgsHandle system, player[2], reverb[2], master, out_patch[2];
    int16_t ring[2][RING][GRANULE * 2] __attribute__((aligned(16)));
    int16_t *in[2], *out;
    int mode[2], set[2]; /* asked for, and what the reverb voice has */
    float gain[2][2];
    uint32_t updates;
    SceUID go, done;
    int job; /* a job given and not waited for */
} R;

static void set_mode(int core, int mode) {
    NgsBuffer params;
    NgsReverbParams *p;
    const Mode *m = &modes[mode < MODE_PASS ? mode : 0];

    if (sceNgsVoiceLockParams(R.reverb[core], NGS_REVERB_BUSS_REVERB, NGS_REVERB_PARAMS, &params) < 0) {
        return;
    }
    p = params.data;
    memset(p, 0, sizeof(*p));
    p->header.id = NGS_REVERB_PARAMS;
    p->header.size = sizeof(*p);
    p->room = mode == MODE_PASS ? -10000.0f : 0.0f;
    p->decay_time = m->decay > 0 ? m->decay : 1.0f;
    p->decay_hf_ratio = m->decay > 0 ? m->hf_ratio : 1.0f;
    p->reflections = -1000.0f;
    p->reflections_delay = m->first - (float)R.lag / RATE;
    if (p->reflections_delay < 0) {
        p->reflections_delay = 0;
    }
    p->reverb_delay = 0.004f;
    p->diffusion = p->density = 100.0f;
    p->hf_reference = 5000.0f;
    p->early_pattern[1] = 1;
    p->early_scalar = 100.0f;
    p->lf_reference = 80.0f;
    p->dry_mb = mode == MODE_PASS ? 0.0f : -10000.0f;
    sceNgsVoiceUnlockParams(R.reverb[core], NGS_REVERB_BUSS_REVERB);
    R.set[core] = mode;
}

/* one buffer: R.in's two cores through their reverbs into R.out */
static void run_job(void) {
    int at, core;

    for (core = 0; core < 2; core++) {
        if (R.mode[core] != R.set[core] && R.mode[core] != 0) {
            set_mode(core, R.mode[core]);
        }
    }
    for (at = 0; at < R.frames; at += GRANULE) {
        for (core = 0; core < 2; core++) {
            NgsVolumes v = {{{R.gain[core][0], 0}, {0, R.gain[core][1]}}};

            memcpy(R.ring[core][R.updates % RING], R.in[core] + at * 2, GRANULE * 4);
            sceNgsVoicePatchSetVolumesMatrix(R.out_patch[core], &v);
        }
        sceNgsSystemUpdate(R.system);
        sceNgsVoiceGetStateData(R.master, NGS_MASTER_BUSS_OUTPUT, R.out + at * 2, GRANULE * 4);
        R.updates++;
    }
}

static int reverb_thread(SceSize args, void *argp) {
    (void)args, (void)argp;
    for (;;) {
        if (sceKernelWaitSema(R.go, 1, NULL) < 0) {
            return 0;
        }
        run_job();
        sceKernelSignalSema(R.done, 1);
    }
}

static int reverb_open(int frames, int lag) {
    NgsSystemParams sp = {4, 8, GRANULE, RATE, 14};
    uint32_t size = 0;
    void *memory;
    NgsHandle masters, reverbs, players;
    int r, core, i;

    if (frames % GRANULE != 0) {
        return -1;
    }
    memset(&R, 0, sizeof(R));
    R.frames = frames;
    R.lag = lag;
    if ((r = sceSysmoduleLoadModule(SCE_SYSMODULE_NGS)) < 0 || (r = sceNgsSystemGetRequiredMemorySize(&sp, &size)) < 0 ||
        (memory = memalign(256, size)) == NULL || (r = sceNgsSystemInit(memory, size, &sp, &R.system)) < 0) {
        fprintf(stderr, "[ngs] NGS did not start (%08x): the SPU2's own reverb\n", (unsigned)r);
        return -1;
    }
    {
        NgsRack master_rack = {sceNgsVoiceDefGetMasterBuss(), 1, 2, 2, 0, NULL};
        NgsRack reverb_rack = {sceNgsVoiceDefGetReverbBuss(), 2, 2, 1, 1, NULL};
        NgsRack player_rack = {sceNgsVoiceDefGetSimpleVoice(), 2, 2, 0, 1, NULL};

        if (!alloc_rack(R.system, &master_rack, &masters) || !alloc_rack(R.system, &reverb_rack, &reverbs) ||
            !alloc_rack(R.system, &player_rack, &players)) {
            return -1;
        }
    }
    sceNgsRackGetVoiceHandle(masters, 0, &R.master);
    sceNgsVoicePlay(R.master);
    for (core = 0; core < 2; core++) {
        NgsBuffer params;
        NgsPatchSetup setup;

        sceNgsRackGetVoiceHandle(reverbs, (uint32_t)core, &R.reverb[core]);
        sceNgsRackGetVoiceHandle(players, (uint32_t)core, &R.player[core]);
        patch(R.player[core], R.reverb[core], 1.0f);
        setup = (NgsPatchSetup){R.reverb[core], 0, -1, R.master, 0};
        if ((r = sceNgsPatchCreateRouting(&setup, &R.out_patch[core])) < 0) {
            fprintf(stderr, "[ngs] the reverb's way out: %08x\n", (unsigned)r);
            return -1;
        }
        set_mode(core, 5);
        sceNgsVoicePlay(R.reverb[core]);
        if (sceNgsVoiceLockParams(R.player[core], NGS_SIMPLE_VOICE_PLAYER, NGS_PLAYER_PARAMS, &params) < 0) {
            return -1;
        }
        {
            NgsPlayerParams *p = params.data;

            memset(p, 0, sizeof(*p));
            p->header.id = NGS_PLAYER_PARAMS;
            p->header.size = sizeof(*p);
            for (i = 0; i < RING; i++) {
                p->buffers[i].buffer = R.ring[core][i];
                p->buffers[i].bytes = GRANULE * 4;
                p->buffers[i].loops = 0;
                p->buffers[i].next = (int16_t)((i + 1) % RING);
            }
            p->frequency = RATE;
            p->scalar = 1.0f;
            p->channels = 2;
            p->channel_map[1] = 1;
        }
        if ((r = sceNgsVoiceUnlockParams(R.player[core], NGS_SIMPLE_VOICE_PLAYER)) < 0) {
            fprintf(stderr, "[ngs] the player's settings refused: %08x\n", (unsigned)r);
            return -1;
        }
        sceNgsVoicePlay(R.player[core]);
    }
    R.in[0] = memalign(16, (size_t)frames * 4);
    R.in[1] = memalign(16, (size_t)frames * 4);
    R.out = memalign(16, (size_t)frames * 4);
    R.go = sceKernelCreateSema("ngs reverb go", 0, 0, 1, NULL);
    R.done = sceKernelCreateSema("ngs reverb done", 0, 0, 1, NULL);
    if (R.in[0] == NULL || R.in[1] == NULL || R.out == NULL || R.go < 0 || R.done < 0) {
        return -1;
    }
    memset(R.in[0], 0, (size_t)frames * 4);
    memset(R.in[1], 0, (size_t)frames * 4);
    memset(R.out, 0, (size_t)frames * 4);
    R.on = 1;
    return 0;
}

/* ---- the sound thread's side (port/audio/output.c) ---- */
extern int16_t *volatile spu2_reverb_tap[2];
extern int16_t *volatile spu2_reverb_tap_out[2];
static int16_t taps[2][2048 * 2] __attribute__((aligned(16)));
/* KF4_VITA_NGS_COMPARE=1, a test: the SPU2's own reverb heard as ever, and core 0's also made by NGS (at the mode's
   level 1) and not heard: how loud each is, every 5 s and in all, to find the modes' levels */
static int compare;
static int16_t taps_out[2048 * 2] __attribute__((aligned(16)));
static double compare_ps2, compare_ngs, compare_ps2_all, compare_ngs_all;
static uint64_t compare_last_first;
static volatile int core_mode[2]; /* libsd's mode, as the game last set it */

int port_vita_ngs_reverb_start(int frames) {
    SceUID t;
    const char *e = getenv("KF4_VITA_NGS_REVERB");

    if (e != NULL && atoi(e) == 0) {
        fprintf(stderr, "[ngs] the SPU2's own reverb (KF4_VITA_NGS_REVERB=0)\n");
        return -1;
    }
    compare = getenv("KF4_VITA_NGS_COMPARE") != NULL;
    if (reverb_open(frames, frames) < 0) {
        fprintf(stderr, "[ngs] NGS's reverb did not start: the SPU2's own reverb\n");
        R.on = 0;
        return -1;
    }
    /* above the sound thread (159: output.c), so that a job is done while that thread makes the next buffer; it waits
       for NGS most of the time */
    t = sceKernelCreateThread("ngs reverb", reverb_thread, 158, 0x4000, 0, 0, NULL);
    if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) {
        fprintf(stderr, "[ngs] its thread did not start (%08x): the SPU2's own reverb\n", (unsigned)t);
        R.on = 0;
        return -1;
    }
    port_vita_ngs_reverb_mode(0, core_mode[0]);
    port_vita_ngs_reverb_mode(1, core_mode[1]);
    fprintf(stderr, "[ngs] the SPU2's reverbs made by NGS\n");
    return 0;
}

void port_vita_ngs_reverb_mode(int core, int mode) {
    core &= 1;
    core_mode[core] = mode;
    if (!R.on) {
        return;
    }
    /* (the tap on or off with the mode: a mode NGS has no match for stays the SPU2's) */
    spu2_reverb_tap[core] = mode > 0 && mode < MODE_PASS && modes[mode].decay > 0 ? taps[core] : NULL;
    if (compare) {
        spu2_reverb_tap[1] = NULL;
        spu2_reverb_tap_out[0] = spu2_reverb_tap[0] != NULL ? taps_out : NULL;
    }
}

static int16_t reg(int core, unsigned r) {
    return (int16_t)spu2_read_reg(core, r);
}

void port_vita_ngs_reverb_buffer(int16_t *out, uint64_t first_frame) {
    static unsigned log_every = 1, logged;
    int core, i, ch;

    if (log_every == 1) {
        log_every = getenv("KF4_VITA_NGS_LOG") != NULL ? 234 : 0;
    }

    if (!R.on) {
        return;
    }
    if (R.job && compare) { /* NGS's reverb of the last buffer, against the SPU2's (in this one's frames) */
        sceKernelWaitSema(R.done, 1, NULL);
        R.job = 0;
        if (spu2_reverb_tap_out[0] != NULL) {
            for (i = 0; i < R.frames; i++) {
                const int16_t *t = taps_out + ((compare_last_first + (uint64_t)i) & 2047) * 2;

                compare_ps2 += (double)t[0] * t[0] + (double)t[1] * t[1];
                compare_ngs += (double)R.out[i * 2] * R.out[i * 2] + (double)R.out[i * 2 + 1] * R.out[i * 2 + 1];
            }
        }
        if (++logged % 234 == 0 && compare_ngs > 0) {
            compare_ps2_all += compare_ps2, compare_ngs_all += compare_ngs;
            fprintf(stderr, "[ngs] core 0, mode %d: the SPU2's reverb %.0f, NGS's %.0f: %.3f (in all %.3f)\n", core_mode[0],
                    sqrt(compare_ps2 / 234 / R.frames / 2), sqrt(compare_ngs / 234 / R.frames / 2),
                    sqrt(compare_ps2 / compare_ngs), sqrt(compare_ps2_all / compare_ngs_all));
            compare_ps2 = compare_ngs = 0;
        }
    } else if (R.job) { /* the last buffer's reverb, into this one */
        sceKernelWaitSema(R.done, 1, NULL);
        R.job = 0;
        for (i = 0; i < R.frames * 2; i++) {
            int32_t v = out[i] + R.out[i];

            out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
    for (core = 0; core < 2; core++) {
        int mode = core_mode[core];
        int tapped = spu2_reverb_tap[core] != NULL;
        int writing = (spu2_read_reg(core, SPU2_R_ATTR) & SPU2_ATTR_EFFECT) != 0;

        R.mode[core] = tapped ? mode : 0;
        for (ch = 0; ch < 2; ch++) {
            /* what the SPU2 does to the reverb's output: EVOL, the core's master volume, and for core 0 the way
               through core 1 (its input's volume, AVOL, if it goes on dry, and core 1's master volume) */
            float g = reg(core, SPU2_R_EVOLL + 2 * (unsigned)ch) / 32768.0f * reg(core, SPU2_R_MVOLXL + 2 * (unsigned)ch) / 32768.0f;

            if (core == 0) {
                int dry = (spu2_read_reg(1, SPU2_R_MMIX) & (ch ? SPU2_MMIX_SIN_DRY_R : SPU2_MMIX_SIN_DRY_L)) != 0;

                g *= dry ? reg(1, SPU2_R_AVOLL + 2 * (unsigned)ch) / 32768.0f * reg(1, SPU2_R_MVOLXL + 2 * (unsigned)ch) / 32768.0f : 0;
            }
            R.gain[core][ch] = tapped && writing ? g * modes[mode].level : 0.0f;
            if (compare) {
                R.gain[core][ch] = core == 0 && tapped ? 1.0f : 0.0f;
            }
        }
        if (tapped && writing) {
            for (i = 0; i < R.frames; i++) {
                const int16_t *t = taps[core] + ((first_frame + (uint64_t)i) & 2047) * 2;

                R.in[core][i * 2] = t[0];
                R.in[core][i * 2 + 1] = t[1];
            }
        } else {
            memset(R.in[core], 0, (size_t)R.frames * 4);
        }
    }
    if (log_every != 0 && ++logged % log_every == 0) { /* (KF4_VITA_NGS_LOG=1: what it works with, every 5 s) */
        double e_in = 0, e_out = 0;

        for (i = 0; i < R.frames * 2; i++) {
            e_in += (double)R.in[1][i] * R.in[1][i] + (double)R.in[0][i] * R.in[0][i];
            e_out += (double)R.out[i] * R.out[i];
        }
        fprintf(stderr, "[ngs] modes %d %d (set %d %d), gains %.3f %.3f / %.3f %.3f, EVOL %d %d / %d %d, MVOLX %d / %d, "
                        "AVOL %d, MMIX %04x, ATTR %04x %04x, input %.0f, output %.0f\n",
                R.mode[0], R.mode[1], R.set[0], R.set[1], R.gain[0][0], R.gain[0][1], R.gain[1][0], R.gain[1][1],
                reg(0, SPU2_R_EVOLL), reg(0, SPU2_R_EVOLR), reg(1, SPU2_R_EVOLL), reg(1, SPU2_R_EVOLR),
                reg(0, SPU2_R_MVOLXL), reg(1, SPU2_R_MVOLXL), reg(1, SPU2_R_AVOLL), spu2_read_reg(1, SPU2_R_MMIX),
                spu2_read_reg(0, SPU2_R_ATTR), spu2_read_reg(1, SPU2_R_ATTR), sqrt(e_in / R.frames / 2), sqrt(e_out / R.frames / 2));
    }
    compare_last_first = first_frame;
    R.job = 1;
    sceKernelSignalSema(R.go, 1);
}

int port_vita_ngs_test(const char *spec) {
    char in[256], prefix[256], list[256] = "";
    const char *comma = strchr(spec, ','), *comma2;
    NgsSystemParams sp = {4, 8, GRANULE, RATE, 14};
    uint32_t size = 0, frames = 0, presets = 0, i;
    NgsHandle system, players, reverbs, masters, player, reverb, master;
    void *memory;
    int16_t *clip;
    int r;

    if (comma == NULL || (size_t)(comma - spec) >= sizeof(in)) {
        fprintf(stderr, "[ngs] KF4_VITA_NGS_TEST=<a 48 kHz stereo WAV>,<the outputs' path and start of name>\n");
        return 1;
    }
    memcpy(in, spec, (size_t)(comma - spec));
    in[comma - spec] = 0;
    snprintf(prefix, sizeof(prefix), "%s", comma + 1);
    if ((comma2 = strchr(comma + 1, ',')) != NULL) { /* a third part: a file of settings, one a line, to use instead */
        prefix[comma2 - comma - 1] = 0;
        snprintf(list, sizeof(list), "%s", comma2 + 1);
    }
    if ((clip = read_wav(in, &frames)) == NULL || frames == 0) {
        fprintf(stderr, "[ngs] could not read %s\n", in);
        return 1;
    }
    {
        SceUID t = sceKernelCreateThread("ngs watchdog", watchdog, 0x10000100, 0x4000, 0, 0, NULL);

        if (t >= 0) {
            sceKernelStartThread(t, 0, NULL);
        }
    }
    if (strncmp(list, "stream", 6) == 0) { /* the game's way: the clip a buffer at a time through the ring */
        int mode = list[6] ? atoi(list + 6) : MODE_PASS, at;
        int16_t *out = memalign(16, (size_t)frames * 4);
        char path[320];

        if (out == NULL || reverb_open(1024, 0) < 0) {
            return 1;
        }
        R.mode[0] = mode;
        R.gain[0][0] = R.gain[0][1] = 1.0f;
        for (at = 0; at + 1024 <= (int)frames; at += 1024) {
            memcpy(R.in[0], clip + at * 2, 1024 * 4);
            run_job();
            memcpy(out + at * 2, R.out, 1024 * 4);
        }
        snprintf(path, sizeof(path), "%s_stream%d.wav", prefix, mode);
        write_wav(path, out, (uint32_t)at);
        fprintf(stderr, "[ngs] %s: %u updates\n", path, (unsigned)R.updates);
        return 0;
    }
    if ((r = sceSysmoduleLoadModule(SCE_SYSMODULE_NGS)) < 0) {
        fprintf(stderr, "[ngs] the NGS module did not load: 0x%08x\n", (unsigned)r);
        return 1;
    }
    if ((r = sceNgsSystemGetRequiredMemorySize(&sp, &size)) < 0 || (memory = memalign(256, size)) == NULL ||
        (r = sceNgsSystemInit(memory, size, &sp, &system)) < 0) {
        fprintf(stderr, "[ngs] the system did not start: 0x%08x\n", (unsigned)r);
        return 1;
    }
    fprintf(stderr, "[ngs] up: %u KB for the system, %u frames of %s (%.1f s)\n", (unsigned)(size / 1024), (unsigned)frames, in,
            frames / (double)RATE);
    {
        NgsRack master_rack = {sceNgsVoiceDefGetMasterBuss(), 1, 2, 2, 0, NULL};
        NgsRack reverb_rack = {sceNgsVoiceDefGetReverbBuss(), 1, 2, 1, 1, NULL};
        NgsRack player_rack = {sceNgsVoiceDefGetSimpleVoice(), 1, 2, 0, 1, NULL};

        if (!alloc_rack(system, &master_rack, &masters) || !alloc_rack(system, &reverb_rack, &reverbs) ||
            !alloc_rack(system, &player_rack, &players)) {
            return 1;
        }
    }
    sceNgsRackGetVoiceHandle(masters, 0, &master);
    sceNgsRackGetVoiceHandle(reverbs, 0, &reverb);
    sceNgsRackGetVoiceHandle(players, 0, &player);
    patch(player, reverb, 1.0f);
    patch(reverb, master, 1.0f);
    sceNgsVoicePlay(master);
    if (list[0] != 0) {
        /* each line: a name, then room, room HF, decay, its HF ratio, reflections, their delay, reverb, its delay,
           diffusion, density, HF reference, and optionally the early reflections' scalar, the LF reference, room LF */
        FILE *f = fopen(list, "r");
        char line[512];

        while (f != NULL && fgets(line, sizeof(line), f) != NULL) {
            NgsReverbParams settings;
            char name[64], path[320];
            float *v = &settings.room;

            memset(&settings, 0, sizeof(settings));
            settings.early_pattern[1] = 1;
            settings.early_scalar = 100.0f;
            settings.lf_reference = 80.0f;
            if (sscanf(line, "%63s %f %f %f %f %f %f %f %f %f %f %f %f %f %f", name, &v[0], &v[1], &v[2], &v[3], &v[4],
                       &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &settings.early_scalar, &settings.lf_reference,
                       &settings.room_lf) < 12 || name[0] == '#') {
                continue;
            }
            settings.dry_mb = -10000.0f;
            print_reverb(name, &settings);
            snprintf(path, sizeof(path), "%s_%s.wav", prefix, name);
            render(system, player, reverb, master, clip, frames, &settings, path);
        }
        if (f != NULL) {
            fclose(f);
        }
        fprintf(stderr, "[ngs] done\n");
        return 0;
    }
    /* NGS's own reverb settings first, then the rooms */
    sceNgsModuleGetNumPresets(system, NGS_REVERB_MODULE, &presets);
    fprintf(stderr, "[ngs] the reverb has %u settings of its own\n", (unsigned)presets);
    for (i = 0; i < presets; i++) {
        static uint8_t space[512] __attribute__((aligned(16)));
        NgsBuffer preset = {space, sizeof(space)};
        NgsReverbParams settings;
        char name[32], path[320];

        memset(space, 0, sizeof(space));
        if ((r = sceNgsModuleGetPreset(system, NGS_REVERB_MODULE, i, &preset)) < 0) {
            fprintf(stderr, "[ngs] the reverb's setting %u: 0x%08x\n", (unsigned)i, (unsigned)r);
            continue;
        }
        memset(&settings, 0, sizeof(settings));
        memcpy(&settings, preset.data, preset.size < sizeof(settings) ? preset.size : sizeof(settings));
        snprintf(name, sizeof(name), "ngs%02u", (unsigned)i);
        print_reverb(name, &settings);
        settings.dry_mb = -10000.0f; /* (the reverb alone) */
        snprintf(path, sizeof(path), "%s_%s.wav", prefix, name);
        render(system, player, reverb, master, clip, frames, &settings, path);
    }
    for (i = 0; i < sizeof(rooms) / sizeof(rooms[0]); i++) {
        NgsReverbParams settings;
        char path[320];

        memset(&settings, 0, sizeof(settings));
        memcpy(&settings.room, rooms[i].values, sizeof(rooms[i].values));
        settings.early_pattern[0] = 0; /* ROOM1 left and right */
        settings.early_pattern[1] = 1;
        settings.early_scalar = 1.0f;
        settings.lf_reference = 250.0f;
        settings.room_lf = 0.0f;
        settings.dry_mb = -10000.0f;
        print_reverb(rooms[i].name, &settings);
        snprintf(path, sizeof(path), "%s_%s.wav", prefix, rooms[i].name);
        render(system, player, reverb, master, clip, frames, &settings, path);
    }
    fprintf(stderr, "[ngs] done\n");
    return 0;
}
