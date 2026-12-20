/* What the game writes to the memory card while it runs, written by a thread of its own (port/include/port/vita.h,
   "The memory card"; docs/port/VITA.md, "The freeze, found"). The card can take seconds to take a write, half a minute
   at the worst seen: a thread of the game's that writes to it stands still for as long, and the game with it. Here are
   the log (what the program prints: every printf to stderr) and whole small files replaced (the explored maps, the hands). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "port/file_replace.h"
#include "port/vita.h"

#define LOG_BYTES (256u * 1024u)
#define FILES 8
#define SLOW_US 250000

typedef struct {
    char path[256];
    void *data; /* NULL: a free place */
    size_t size;
} Later;

static char ring[LOG_BYTES];
static uint32_t ring_head, ring_tail; /* (under lock: bytes put in and written, counted on) */
static Later files[FILES];            /* (under lock) */
static int working;                   /* (under lock) the thread has taken something and not finished it */
static SceUID lock = -1, wake = -1, log_fd = -1;

static void take_lock(void) {
    sceKernelWaitSema(lock, 1, NULL);
}

static void let_lock_go(void) {
    sceKernelSignalSema(lock, 1);
}

static void put(const char *text, uint32_t n) { /* (with the lock, and room) */
    uint32_t at = ring_head % LOG_BYTES, first = LOG_BYTES - at < n ? LOG_BYTES - at : n;

    memcpy(ring + at, text, first);
    memcpy(ring, text + first, n - first);
    ring_head += n;
}

static void slow_noted(const char *what, uint64_t from) {
    uint64_t us = sceKernelGetProcessTimeWide() - from;
    char line[320];
    int n;

    if (us < SLOW_US) {
        return;
    }
    n = snprintf(line, sizeof(line), "[vita] the memory card took %u ms to write %s\n", (unsigned)(us / 1000), what);
    take_lock();
    if (n > 0 && n < (int)sizeof(line) && LOG_BYTES - (ring_head - ring_tail) >= (uint32_t)n) {
        put(line, (uint32_t)n);
    }
    let_lock_go();
}

static int write_file(const Later *f) {
    char temp[270];
    FILE *out;
    int ok;

    snprintf(temp, sizeof(temp), "%s.part", f->path);
    out = fopen(temp, "wb");
    ok = out != NULL && fwrite(f->data, 1, f->size, out) == f->size;
    if (out != NULL) {
        ok = fclose(out) == 0 && ok;
    }
    ok = ok && port_replace_file(temp, f->path);
    if (!ok) {
        remove(temp);
        fprintf(stderr, "[vita] cannot write %s\n", f->path);
    }
    return ok;
}

static int card_thread(SceSize size, void *data) {
    (void)size;
    (void)data;
    for (;;) {
        uint32_t at, n;
        uint64_t from;
        Later file = {"", NULL, 0};
        int i;

        take_lock();
        at = ring_tail % LOG_BYTES;
        n = ring_head - ring_tail;
        n = n < LOG_BYTES - at ? n : LOG_BYTES - at;
        for (i = 0; n == 0 && i < FILES && file.data == NULL; i++) {
            if (files[i].data != NULL) {
                file = files[i];
                files[i].data = NULL;
            }
        }
        working = n != 0 || file.data != NULL;
        let_lock_go();
        if (n != 0) {
            from = sceKernelGetProcessTimeWide();
            sceIoWrite(log_fd, ring + at, n);
            take_lock();
            ring_tail += n;
            let_lock_go();
            slow_noted("the log", from);
        } else if (file.data != NULL) {
            from = sceKernelGetProcessTimeWide();
            write_file(&file);
            free(file.data);
            slow_noted(file.path, from);
        } else {
            sceKernelWaitSema(wake, 1, NULL);
        }
    }
    return 0;
}

/* stderr's own write: into the ring. Full (a card that takes nothing, or a great deal printed at once): waited for. */
static _READ_WRITE_RETURN_TYPE log_write(struct _reent *r, void *cookie, const char *text, _READ_WRITE_BUFSIZE_TYPE length) {
    uint32_t left = (uint32_t)length;

    (void)r;
    (void)cookie;
    while (left != 0) {
        uint32_t n;

        take_lock();
        n = LOG_BYTES - (ring_head - ring_tail);
        n = n < left ? n : left;
        put(text, n);
        let_lock_go();
        sceKernelSignalSema(wake, 1);
        text += n;
        left -= n;
        if (left != 0) {
            sceKernelDelayThread(1000);
        }
    }
    return (_READ_WRITE_RETURN_TYPE)length;
}

void port_vita_card_start(const char *log) {
    SceUID thread;

    lock = sceKernelCreateSema("kf4-card-lock", 0, 1, 1, NULL);
    wake = sceKernelCreateSema("kf4-card-wake", 0, 0, 0x7FFFFFFF, NULL);
    log_fd = sceIoOpen(log, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    thread = sceKernelCreateThread("kf4-card", card_thread, 0x60, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (lock < 0 || wake < 0 || thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        lock = -1;
        if (log_fd >= 0) {
            sceIoClose(log_fd);
        }
        freopen(log, "w", stderr);
        setvbuf(stderr, NULL, _IONBF, 0);
        return;
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    stderr->_write = log_write;
}

int port_vita_write_later(const char *path, void *data, size_t size) {
    int i, at = -1;

    if (lock < 0 || strlen(path) >= sizeof(files[0].path)) {
        return 0;
    }
    take_lock();
    for (i = 0; i < FILES; i++) {
        if (files[i].data != NULL && strcmp(files[i].path, path) == 0) { /* (not written yet: this one instead) */
            free(files[i].data);
            at = i;
            break;
        }
        if (files[i].data == NULL && at < 0) {
            at = i;
        }
    }
    if (at >= 0) {
        strcpy(files[at].path, path);
        files[at].data = data;
        files[at].size = size;
    }
    let_lock_go();
    sceKernelSignalSema(wake, 1);
    return at >= 0;
}

int port_vita_card_finish(unsigned ms) {
    unsigned waited;

    if (lock < 0) {
        return 1;
    }
    for (waited = 0; waited < ms; waited++) {
        int i, busy;

        take_lock();
        busy = working || ring_head != ring_tail;
        for (i = 0; i < FILES; i++) {
            busy |= files[i].data != NULL;
        }
        let_lock_go();
        if (!busy) {
            return 1;
        }
        sceKernelDelayThread(1000);
    }
    return 0;
}
