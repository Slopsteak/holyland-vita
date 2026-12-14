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

#include "port/platform.h"
#include "port/vita.h"

/* newlib's heap and the first thread's stack, which the SDK's start code reads. Game RAM is a block of its own
   (port/platform/memory.c). With 96 MB of heap, 46 MB of main memory were free with everything opened (2026-12-13). */
int _newlib_heap_size_user = 112 * 1024 * 1024;
#define HOST_STACK (1024u * 1024u)
#define FIBER_STACKS (8u * 1024u * 1024u) /* (the game's main thread 1 MB, the others 256 KB or what they ask for) */
unsigned int sceUserMainThreadStackSize = HOST_STACK + FIBER_STACKS;

#define MAX_ARGS 64

#ifdef KF4_VITA_PROFILE
static void profile_print(void);
#endif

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

/* (the last line of log.txt: tools/vita_run.sh waits for it) */
static void print_end(void) {
#ifdef KF4_VITA_PROFILE
    profile_print();
#endif
    port_vita_print_memory("at the end");
    fprintf(stderr, "[vita] end\n");
    /* The process ends here, before exit() gets to the C++ objects' destructors: the DMA thread still runs and uses
       them, and its meeting a freed one was a crash dump and an error message on the screen at the end of most
       runs. Every atexit function has run by now (this one was registered first); the open files are written. */
    fflush(NULL);
    sceKernelExitProcess(0);
}

void port_vita_start(int *argc, char ***argv) {
    mkdir("ux0:data", 0777);
    mkdir(PORT_VITA_DATA, 0777);
    freopen(PORT_VITA_DATA "/log.txt", "w", stderr);
    setvbuf(stderr, NULL, _IONBF, 0);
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
    /* the fastest clocks a program may ask for */
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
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

void port_vita_stay_awake(void) {
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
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
