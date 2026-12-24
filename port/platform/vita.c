/* What a PS Vita program needs before and around the host's main (port/include/port/vita.h; docs/port/VITA.md).

   There is no command line on a Vita: the options come from args.txt in the data folder, one or more to a line
   ("--teleport 1900:9:0"), and NAME=value lines set the environment variables the port reads. args.txt is the
   player's and stays; run.txt, in the same form, is one start's (tools/vita_run.sh's tests): it is read in place of
   args.txt and removed, so the next start by hand is the player's again. What the program prints goes to log.txt
   there. */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include "port/stage.h"
#include "../gs/vita/vita_gs.h"
#include "port/platform.h"
#include "port/vita.h"

/* newlib's heap and the first thread's stack, which the SDK's start code reads. Game RAM is a block of its own
   (port/platform/memory.c). With 96 MB of heap, 46 MB of main memory were free with everything opened (2026-12-13). */
int _newlib_heap_size_user = 100 * 1024 * 1024;
#define HOST_STACK (1024u * 1024u)
#define FIBER_STACKS (8u * 1024u * 1024u) /* (the game's main thread 1 MB, the others 256 KB or what they ask for) */
unsigned int sceUserMainThreadStackSize = HOST_STACK + FIBER_STACKS;

#define MAX_ARGS 64

#ifdef KF4_VITA_PROFILE
static void profile_print(void);
#endif
static void stages_print(void);

static char arg_text[4096];
static char *args[MAX_ARGS + 1];

/* run.txt's words, or else args.txt's, split in place; a line NAME=value (a capital first) is an environment variable,
   # a comment */
static int read_args(void) {
    FILE *file = fopen(PORT_VITA_DATA "/run.txt", "r");
    int count = 0, once = file != NULL;
    char *line, *next;

    args[count++] = "kf4";
    if (file == NULL) {
        file = fopen(PORT_VITA_DATA "/args.txt", "r");
    }
    if (file == NULL) {
        return count;
    }
    arg_text[fread(arg_text, 1, sizeof(arg_text) - 1, file)] = 0;
    fclose(file);
    if (once) {
        remove(PORT_VITA_DATA "/run.txt");
    }
    for (line = arg_text; line != NULL && *line; line = next) {
        char *word, *equals;

        next = strpbrk(line, "\r\n");
        if (next != NULL) {
            *next++ = 0;
            next += strspn(next, "\r\n");
        }
        equals = strchr(line, '=');
        if (line[0] >= 'A' && line[0] <= 'Z' && equals != NULL) {
            *equals = 0;
            setenv(line, equals + 1, 1);
            continue;
        }
        if (line[0] == '#') {
            continue;
        }
        for (word = strtok(line, " \t"); word != NULL && count < MAX_ARGS; word = strtok(NULL, " \t")) {
            args[count++] = word;
        }
    }
    return count;
}

#ifdef KF4_BRANCH_COUNTS
/* How often each branch was taken, for the compiler (cmake/vita_branch_profile.cmake; docs/port/VITA.md, "Compiled by what
   runs"): every file's counters, one after the other, as gcov-tool merge-stream reads them */
struct gcov_info;
extern const struct gcov_info *const __start_kf4_gcov[], *const __stop_kf4_gcov[];
void __gcov_info_to_gcda(const struct gcov_info *info, void (*filename)(const char *, void *),
                         void (*dump)(const void *, unsigned, void *), void *(*allocate)(unsigned, void *), void *arg);
void __gcov_filename_to_gcfn(const char *name, void (*dump)(const void *, unsigned, void *), void *arg);

static void counts_write(const void *data, unsigned bytes, void *file) {
    fwrite(data, 1, bytes, file);
}
static void counts_name(const char *name, void *file) {
    __gcov_filename_to_gcfn(name, counts_write, file);
}
static void *counts_allocate(unsigned bytes, void *file) {
    (void)file;
    return malloc(bytes);
}
static void counts_print(void) {
    const struct gcov_info *const *info;
    FILE *file = fopen("ux0:data/holyland/branch_counts.bin", "wb");

    if (file == NULL) {
        return;
    }
    for (info = __start_kf4_gcov; info != __stop_kf4_gcov; info++) {
        __gcov_info_to_gcda(*info, counts_name, counts_write, counts_allocate, file);
    }
    fclose(file);
    fprintf(stderr, "[vita] the branches' counts of %d files written\n", (int)(__stop_kf4_gcov - __start_kf4_gcov));
}
#endif

/* (the last line of log.txt: tools/vita_run.sh waits for it) */
static void print_end(void) {
#ifdef KF4_BRANCH_COUNTS
    counts_print();
#endif
#ifdef KF4_VITA_PROFILE
    profile_print();
#endif
    stages_print();
    port_vita_print_memory("at the end");
    vita_gs_print_ahead();
    fprintf(stderr, "[vita] end\n");
    /* The process ends here, before exit() gets to the C++ objects' destructors: the DMA thread still runs and uses
       them, and its meeting a freed one was a crash dump and an error message on the screen at the end of most
       runs. Every atexit function has run by now (this one was registered first); the open files are written. */
    fflush(NULL);
    port_vita_card_finish(60000);
    sceKernelExitProcess(0);
}

/* The fastest clocks a program may ask for. The system puts its own back when the Vita wakes from its sleep (the
   processor's 333 MHz, the GPU's 111), so they are looked at again every second (port_vita_stay_awake). */
static void set_clocks(void) {
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
}

volatile uint32_t port_vita_flips, port_vita_pad_reads, port_vita_scenes;

/* The freeze watch (docs/port/VITA.md, "A freeze"): a thread of its own looks every second at the pictures given to
   the screen and the game's vblanks. When no picture has been shown for FREEZE_SECONDS, it writes into log.txt what
   it sees and the memory left, and then, unless KF4_VITA_FREEZE_DUMP=0, stops the program with a fault of its own,
   so that the system writes a crash dump of every thread where it stood (tools/vita_dump.py): the place of the
   freeze. A game that reads the pad all the while and draws nothing is waiting for the player (START pauses it with
   its last picture left on the screen): left alone, but for a line in log.txt. A suspended program's threads all
   stand still, this one too, so the time it was away is not counted. And every 5 minutes it writes the memory left,
   which a leak would show going down. */
#define FREEZE_SECONDS 20

static int freeze_watch(SceSize size, void *data) {
    uint32_t flips = port_vita_flips, still = 0, seconds = 0, pads = port_vita_pad_reads, scenes = port_vita_scenes, waited = 0;
    uint64_t vblanks = port_vblank_count();
    const char *dump = getenv("KF4_VITA_FREEZE_DUMP");

    (void)size;
    (void)data;
    for (;;) {
        sceKernelDelayThread(1000000);
        seconds++;
        if (seconds % 300 == 0) {
            char when[64];

            snprintf(when, sizeof(when), "after %u minutes", (unsigned)(seconds / 60));
            port_vita_print_memory(when);
        }
        if (port_vita_flips != flips) {
            flips = port_vita_flips;
            vblanks = port_vblank_count();
            pads = port_vita_pad_reads;
            scenes = port_vita_scenes;
            still = waited = 0;
            continue;
        }
        if (port_vita_pad_reads != pads && port_vita_scenes == scenes) {
            pads = port_vita_pad_reads; /* (each second looked at by itself: the pad read since the last look) */
            still = 0;
            if (++waited == FREEZE_SECONDS) {
                fprintf(stderr, "[vita] no picture drawn for %u s while the game reads the buttons: paused, or waiting\n", (unsigned)waited);
            }
            continue;
        }
        pads = port_vita_pad_reads;
        scenes = port_vita_scenes;
        if (++still < FREEZE_SECONDS) {
            continue;
        }
        fprintf(stderr,
                "[vita] FREEZE: no picture shown for %u s (%u shown before it, %u s after the start); the game's vblanks %s "
                "(%llu then, %llu now)\n",
                (unsigned)still, (unsigned)flips, (unsigned)seconds,
                port_vblank_count() != vblanks ? "went on" : "stopped too", (unsigned long long)vblanks,
                (unsigned long long)port_vblank_count());
        port_vita_print_memory("at the freeze");
        fflush(NULL);
        if (dump == NULL || atoi(dump) != 0) {
            /* (the lines above not written after 5 s: the memory card takes nothing, and the game, its disc read from
               the same card, waits for it and goes on when it does. Stopped then, the game was lost for nothing, and
               the dump had nowhere to go) */
            if (port_vita_card_finish(5000)) {
                fprintf(stderr, "[vita] FREEZE: stopping with a crash dump of every thread (tools/vita_dump.py)\n");
                port_vita_card_finish(5000);
                *(volatile int *)8 = 0; /* (a fault of this thread's: the system's dump has every thread's place) */
            }
            fprintf(stderr, "[vita] the memory card took nothing for 5 s: waited for, not a freeze of the game's\n");
        }
        still = 0; /* (KF4_VITA_FREEZE_DUMP=0: once each FREEZE_SECONDS while it lasts) */
    }
    return 0;
}

static void clocks_kept(void) {
    static unsigned vblanks;
    int arm, bus, gpu;

    if (++vblanks % 60 != 0) {
        return;
    }
    arm = scePowerGetArmClockFrequency();
    bus = scePowerGetBusClockFrequency();
    gpu = scePowerGetGpuClockFrequency();
    if (arm < 444 || bus < 222 || gpu < 222) {
        fprintf(stderr, "[vita] the clocks were lowered (CPU %d MHz, bus %d, GPU %d; the Vita woke?): set again\n", arm, bus, gpu);
        set_clocks();
    }
}

void port_vita_start(int *argc, char ***argv) {
    mkdir("ux0:data", 0777);
    mkdir(PORT_VITA_DATA, 0777);
    /* (the run before's log is kept beside it: after a freeze or a crash the player starts the game again, and what
       it wrote would otherwise be gone) */
    remove(PORT_VITA_DATA "/log_before.txt");
    rename(PORT_VITA_DATA "/log.txt", PORT_VITA_DATA "/log_before.txt");
    port_vita_card_start(PORT_VITA_DATA "/log.txt");
    setenv("KF4_DATA_DIR", PORT_VITA_DATA, 0);
    setenv("KF4_DISC", PORT_VITA_DATA "/kf4.iso", 0);
    atexit(print_end); /* (first, so that it runs last) */
    port_host_float_begin(); /* (a Vita thread starts with denormals flushed and default NaNs, unlike other hosts') */
    *argc = read_args();
    *argv = args;
    if (getenv("KF4_VITA_WAIT") != NULL) {
        /* Between two test runs (tools/vita_run.sh): nothing is drawn, so the screen stays black (an OLED's pixels
           off, where the home screen's still picture would stay lit for as long), and the Vita is kept from its
           standby, which would lock it. Ended by the script's "quit". */
        fprintf(stderr, "[vita] waiting on a black screen\n");
        for (;;) {
            sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
            sceKernelDelayThread(1000000);
        }
    }
    set_clocks();
    {
        SceUID watch = sceKernelCreateThread("kf4-freeze-watch", freeze_watch, 0xA0, 0x2000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);

        if (watch < 0 || sceKernelStartThread(watch, 0, NULL) < 0) {
            fprintf(stderr, "[vita] no freeze watch: 0x%08X\n", (unsigned)watch);
        }
    }
    fprintf(stderr, "[vita] CPU %d MHz, bus %d MHz\n", scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency());
    port_vita_print_memory("at the start");
}

#ifdef KF4_VITA_PROFILE
/* The profiling build (docs/port/VITA.md): the compiler calls these as each of the game's functions starts and returns,
   and a thread on another core counts which one is running. After a return it is the caller: the address after the call. */
volatile uintptr_t port_profile_now; /* (0xF0000000 and a line: a stage of the SPU2, cmake/ico_audio_edits.cmake) */
#define PROFILE_SLOTS 8192u
static struct {
    uintptr_t address;
    unsigned count;
} profile_slots[PROFILE_SLOTS];
static unsigned profile_total, profile_vblank, profile_from, profile_first_vblank;
static volatile int profile_on;

__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void *function, void *site) {
    (void)site;
    port_profile_now = (uintptr_t)function;
}

__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void *function, void *site) {
    (void)function;
    port_profile_now = (uintptr_t)site;
}

static int profile_thread(SceSize size, void *data) {
    (void)size;
    (void)data;
    for (;;) {
        uintptr_t address = port_profile_now;
        unsigned slot = (unsigned)(address >> 1) * 2654435761u >> 19, tries;

        for (tries = 0; tries < PROFILE_SLOTS; tries++, slot = (slot + 1) % PROFILE_SLOTS) {
            if (profile_slots[slot].address == address || profile_slots[slot].address == 0) {
                profile_slots[slot].address = address;
                profile_slots[slot].count++;
                break;
            }
        }
        profile_total++;
        sceKernelDelayThread(97);
    }
    return 0;
}

/* (tools/vita_profile.py reads these lines) */
static void profile_print(void) {
    uintptr_t start = 0, end = 0;
    unsigned i;

    if (!profile_on) {
        return;
    }
    port_vita_segment(0, &start, &end);
    fprintf(stderr, "[profile] %u samples of %u vblanks, code at 0x%08X\n", profile_total,
            profile_vblank - profile_first_vblank, (unsigned)start);
    for (i = 0; i < PROFILE_SLOTS; i++) {
        if (profile_slots[i].count) {
            if (profile_slots[i].address >= 0xF0000000u) {
                fprintf(stderr, "[profile] spu2.c:%u %u\n", (unsigned)(profile_slots[i].address - 0xF0000000u),
                        profile_slots[i].count);
                continue;
            }
            fprintf(stderr, "[profile] 0x%08X %u\n", (unsigned)(profile_slots[i].address - start), profile_slots[i].count);
        }
    }
}

static void profile_vblank_passed(void) { /* KF4_PROFILE_FROM=N: from that vblank to the end */
    if (profile_vblank++ == 0) {
        const char *from = getenv("KF4_PROFILE_FROM");

        profile_from = from != NULL ? (unsigned)strtoul(from, NULL, 0) : 1;
    }
    if (!profile_on && profile_vblank >= profile_from) {
        SceUID thread = sceKernelCreateThread("kf4-profile", profile_thread, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);

        profile_first_vblank = profile_vblank;
        profile_on = thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
    }
}
#endif

/* KF4_VITA_STAGES=<from vblank> (port/stage.h): a thread on the third core reads what the DMA thread and the game's
   thread are at every 0.1 ms, and the end of the run prints each part's share and its ms a vblank. */
volatile unsigned char port_stage_dma, port_stage_game;
int port_hud;
uint32_t port_vita_screen_waited_us;
int port_vita_late_us;

void port_vita_spun(unsigned turns) {
    static __thread unsigned spun;
    static int never = -1; /* KF4_VITA_SPIN=1, a test: never asleep, as it was */

    if (++spun < turns) {
        return;
    }
    spun = 0;
    if (never < 0) {
        never = getenv("KF4_VITA_SPIN") != NULL;
    }
    if (!never) {
        sceKernelDelayThread(50);
    }
}

int port_vita_lets_go(void) {
    static int lets = -1;

    if (lets < 0) {
        lets = getenv("KF4_VITA_LATE") == NULL;
    }
    return lets;
}

volatile uint32_t port_hud_game_idle_us, port_hud_dma_work_us, port_vita_due_us;

uint32_t port_hud_us(void) {
    return (uint32_t)sceKernelGetProcessTimeWide();
}
static const char *const dma_stage_names[ST_COUNT] = {
    "waiting for work", "the DMA controller", "VIF1", "VU1", "the GIF's paths", "naming uploads", "the renderer's packet reader",
    "native: record and matrices", "native: meshes found", "native: out-of-view tests", "native: register writes",
    "native: set-up from the registers", "native: set-up given to the chip", "native: uniforms", "native: the draw call",
    "skinned models, the rest", "primitives", "uploads and copies", "scenes begun and ended", "the GS's vsync",
    "native: the record fetched", "native: the texture found", "native: the texture found again after an upload",
    "native: a mesh out of view's registers", "TEX0 written: its palette named", "native: the view's planes",
    "the buffer drawn into, found", "a picture between drawn",
    "uploads: hashed by their bytes", "uploads: the texture store given them",
    "a new texture: read out of its uploads", "a new texture: put into the chip's memory", "the reflection's water"};
static const char *const game_stage_names[GST_COUNT] = {"the game's code", "waiting for the DMA thread", "asleep until a vblank",
                                                        "the sound chip", "native: a part's meshes found",
                                                        "native: a mesh made"};
static unsigned stage_counts[GST_COUNT][ST_COUNT], stage_vblank, stage_from, stage_first_vblank;
static uint64_t stage_first_us;
static volatile int stages_on;
static double stage_slow_ms; /* KF4_VITA_STAGES_SLOW=MS: each vblank over that long, and what it went to */

static int stage_thread(SceSize size, void *data) {
    (void)size;
    (void)data;
    for (;;) {
        unsigned dma = port_stage_dma, game = port_stage_game;

        stage_counts[game < GST_COUNT ? game : 0][dma < ST_COUNT ? dma : 0]++;
        sceKernelDelayThread(97);
    }
    return 0;
}

static void stages_print(void) {
    unsigned total = 0, by_dma[ST_COUNT] = {0}, by_game[GST_COUNT] = {0}, vblanks = stage_vblank - stage_first_vblank, g, d;
    double ms;

    if (!stages_on || vblanks == 0) {
        return;
    }
    for (g = 0; g < GST_COUNT; g++) {
        for (d = 0; d < ST_COUNT; d++) {
            total += stage_counts[g][d];
            by_dma[d] += stage_counts[g][d];
            by_game[g] += stage_counts[g][d];
        }
    }
    ms = (double)(sceKernelGetProcessTimeWide() - stage_first_us) / 1000.0 / vblanks;
    fprintf(stderr, "[stages] %u samples of %u vblanks, %.2f ms a vblank\n", total, vblanks, ms);
    for (d = 0; d < ST_COUNT && total; d++) {
        fprintf(stderr, "[stages] DMA thread  %5.1f%% %6.2f ms  %s\n", 100.0 * by_dma[d] / total, ms * by_dma[d] / total,
                dma_stage_names[d]);
    }
    for (g = 0; g < GST_COUNT && total; g++) {
        fprintf(stderr, "[stages] game thread %5.1f%% %6.2f ms  %s (the DMA thread waiting for work for %.2f ms of it)\n",
                100.0 * by_game[g] / total, ms * by_game[g] / total, game_stage_names[g], ms * stage_counts[g][ST_IDLE] / total);
    }
}

static void stage_slow_print(void) {
    static unsigned was[ST_COUNT], was_game[GST_COUNT];
    static uint64_t was_us;
    uint64_t now = sceKernelGetProcessTimeWide();
    unsigned dma[ST_COUNT] = {0}, game[GST_COUNT] = {0}, total = 0, g, d;
    double ms = (double)(now - was_us) / 1000.0;

    for (g = 0; g < GST_COUNT; g++) {
        for (d = 0; d < ST_COUNT; d++) {
            dma[d] += stage_counts[g][d];
            game[g] += stage_counts[g][d];
        }
    }
    for (d = 0; d < ST_COUNT; d++) {
        total += dma[d] - was[d];
    }
    if (was_us != 0 && ms > stage_slow_ms && total != 0) {
        fprintf(stderr, "[slow] vblank %u: %.1f ms; DMA thread:", stage_vblank, ms);
        for (d = 0; d < ST_COUNT; d++) {
            double part = ms * (dma[d] - was[d]) / total;

            if (part >= 0.7) {
                fprintf(stderr, " %.1f %s,", part, dma_stage_names[d]);
            }
        }
        fprintf(stderr, " game:");
        for (g = 0; g < GST_COUNT; g++) {
            fprintf(stderr, " %.1f %s,", ms * (game[g] - was_game[g]) / total, game_stage_names[g]);
        }
        fprintf(stderr, "\n");
    }
    memcpy(was, dma, sizeof was);
    memcpy(was_game, game, sizeof was_game);
    was_us = now;
}

static void stage_vblank_passed(void) {
    if (stage_vblank++ == 0) {
        const char *from = getenv("KF4_VITA_STAGES");

        const char *slow = getenv("KF4_VITA_STAGES_SLOW");

        stage_from = from != NULL ? (unsigned)strtoul(from, NULL, 0) : 0;
        stage_slow_ms = slow != NULL ? atof(slow) : 0.0;
    }
    if (stages_on && stage_slow_ms > 0.0) {
        stage_slow_print();
    }
    if (stage_from != 0 && !stages_on && stage_vblank >= stage_from) {
        SceUID thread = sceKernelCreateThread("kf4-stages", stage_thread, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);

        stage_first_vblank = stage_vblank;
        stage_first_us = sceKernelGetProcessTimeWide();
        stages_on = thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
    }
}

void port_vita_stay_awake(void) {
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
    clocks_kept();
    stage_vblank_passed();
#ifdef KF4_VITA_PROFILE
    profile_vblank_passed();
#endif
}

int port_vita_mhz(void) {
    return scePowerGetArmClockFrequency();
}

void port_vita_print_memory(const char *when) {
    SceKernelFreeMemorySizeInfo info;

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) >= 0) {
        fprintf(stderr, "[vita] free memory %s: %d KB main, %d KB video, %d KB contiguous\n", when, info.size_user >> 10,
                info.size_cdram >> 10, info.size_phycont >> 10);
    }
    fprintf(stderr, "[vita] C heap: %d KB used, %d KB taken of %d KB\n", (int)(mallinfo().uordblks >> 10),
            (int)(mallinfo().arena >> 10), _newlib_heap_size_user >> 10);
}

void *port_vita_alloc(const char *name, size_t size, size_t alignment) {
    SceKernelAllocMemBlockOpt options;
    void *base = NULL;
    SceUID block;

    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    options.alignment = alignment;
    size = (size + 0xFFF) & ~(size_t)0xFFF;
    block = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, &options);
    if (block < 0 || sceKernelGetMemBlockBase(block, &base) < 0) {
        fprintf(stderr, "[vita] no memory for %s (%u KB): 0x%08X\n", name, (unsigned)(size >> 10), (unsigned)block);
        return NULL;
    }
    memset(base, 0, size);
    return base;
}

unsigned char *port_vita_fiber_stacks(size_t *size) {
    SceKernelThreadInfo info;

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0 || info.stackSize < (int)(HOST_STACK + FIBER_STACKS)) {
        return NULL;
    }
    *size = FIBER_STACKS;
    return (unsigned char *)(((uintptr_t)info.stack + 63) & ~(uintptr_t)63);
}

int port_vita_segment(int index, uintptr_t *start, uintptr_t *end) {
    static SceKernelModuleInfo info;

    if (info.size == 0) {
        SceUID module = sceKernelGetModuleIdByAddr((void *)port_vita_segment);

        info.size = sizeof(info);
        if (module < 0 || sceKernelGetModuleInfo(module, &info) < 0) {
            memset(&info, 0, sizeof(info));
            return 0;
        }
    }
    if (index >= (int)(sizeof(info.segments) / sizeof(info.segments[0])) || info.segments[index].vaddr == NULL) {
        return 0;
    }
    *start = (uintptr_t)info.segments[index].vaddr;
    *end = *start + info.segments[index].memsz;
    return 1;
}

/* Two threads opening a file at once. The C library takes a FILE for fopen from a table of its own (__sfp), between a
   lock and an unlock that its build for the Vita has as nothing at all: two threads there together were given the same
   FILE, and each read the other's file or closed it under the other's feet. It stopped the game once, a shader's file
   being read while a save was, and the run after found the save "not a quick save". This is called in its place (the
   linker's --wrap, CMakeLists.txt), one thread at a time. */
#include <stdatomic.h>

struct _reent;
FILE *__real___sfp(struct _reent *r);
FILE *__wrap___sfp(struct _reent *r);

FILE *__wrap___sfp(struct _reent *r) {
    static atomic_flag taken = ATOMIC_FLAG_INIT;
    FILE *file;

    while (atomic_flag_test_and_set_explicit(&taken, memory_order_acquire)) {
        sceKernelDelayThread(50);
    }
    file = __real___sfp(r);
    atomic_flag_clear_explicit(&taken, memory_order_release);
    return file;
}
