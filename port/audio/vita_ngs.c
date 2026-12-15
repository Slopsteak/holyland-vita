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
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>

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
