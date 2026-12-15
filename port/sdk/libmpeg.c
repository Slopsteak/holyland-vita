/* libmpeg for the PC port: the sceMpeg calls the movie player (gfx/movie.c) makes, on the decoder in
   port/sdk/mpeg2.c instead of the IPU.

   What the game sees is libmpeg's (decomp: src/sce/libmpeg):
   - sceMpegDemuxPssRing splits the PSS file into its streams as libmpeg's demultiplexer does, and
     hands each packet to the stream's callback in the same record.
   - The video stream reaches the decoder the way it reaches the IPU, by DMA channel 4 from the
     player's ring of blocks (port/platform/ipu.c). When the channel has nothing more, the "no data"
     callback runs, which queues the blocks written since; IPU_BP says how far the decoder has read
     when the time stamp callback asks.
   - sceMpegGetPicture decodes until a picture is ready to show, in display order: a B picture at
     once, an I or P picture when the next reference comes, the last one at the sequence end code.
     frameCount, sceMpegIsEnd and sceMpegIsRefBuffEmpty change as libmpeg's do.
   - The picture is converted to RGB32 with the IPU's CSC. The movie player requests row-major
     output for its batched upload. The default still uses the IPU's 16x16 macroblock order.
     The background callback runs at the conversion, where libmpeg runs it during the CSC.

   libmpeg suspends the IPU's input around each conversion (the stop and restart DMA callbacks); the
   decoder here does not use the IPU, so it never calls them, and the stream's DMA only moves as the
   decoder reads. Decoding takes no EE time. The player shows a picture every two fields and can
   drop late pictures when the audio device clock runs ahead.

   A PS Vita has 33 ms for a picture and one of its cores does not do it: a picture's slices and the rows of its
   conversion are shared among MOVIE_THREADS threads there ("Threads", below; KF4_MOVIE_THREADS=N anywhere), and the
   conversion is NEON's where the CPU has it. The pictures are the same either way. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eeregs.h"
#include "libmpeg.h"
#include "mpeg2.h"
#include "port/host.h"
#include "port/platform.h"
#include "port/savestate.h"
#include "port/thread_name.h"

#if defined(__ARM_NEON) && !defined(MPEG2_NO_NEON)
#include <arm_neon.h>
#define MOVIE_NEON 1
#endif

/* the callback types (sceMpegCbType) */
#define CB_ERROR 0
#define CB_NODATA 1
#define CB_BACKGROUND 4
#define CB_TIMESTAMP 5
#define CB_STR 6
#define CB_COUNT 7
#define MAX_STREAM_CALLBACKS 0x40

typedef struct {
    sceMpegCallback func;
    void *data;
} Callback;

/* a stream callback: the 40-bit stream id (the PES stream id, and for a private stream its first four
   payload bytes) it takes, under a mask */
typedef struct {
    int64_t id;
    uint64_t mask;
    sceMpegCallback func;
    void *data;
} StreamCallback;

typedef struct {
    Callback callbacks[CB_COUNT];
    StreamCallback streams[MAX_STREAM_CALLBACKS];
    int stream_count;
    Mpeg2Decoder decoder;
    int is_end;
    int ref_count;  /* pictures decoded since the last flush (libmpeg's refCount) */
    int out_state;  /* a picture has been decoded since the reset */
    int total_frames;
    int pictures;   /* pictures shown since sceMpegCreate */
    int linear_output;
    int64_t pts[3], dts[3]; /* each picture buffer's time stamps */
} MpegState;

/* decoders made and not deleted */
static int decoders;

const char *port_mpeg_state_busy(void) {
    return port_movie_playing() ? "a movie is playing" : NULL;
}

int port_movie_playing(void) {
    return __atomic_load_n(&decoders, __ATOMIC_ACQUIRE) > 0;
}

static MpegState *state_of(sceMpeg *mp) {
    if (mp == NULL || mp->sys == NULL) {
        PORT_FATAL("sceMpeg: a handle sceMpegCreate did not make");
    }
    return mp->sys;
}

static int dispatch(sceMpeg *mp, void *cbdata) {
    MpegState *s = state_of(mp);
    Callback *cb = &s->callbacks[*(int *)cbdata];

    return cb->func != NULL ? cb->func(mp, cbdata, cb->data) : 0;
}

static void dispatch_simple(sceMpeg *mp, int type) {
    sceMpegCbData data;

    memset(&data, 0, sizeof(data));
    data.type = type;
    dispatch(mp, &data);
}

/* ---- Threads ---------------------------------------------------------------------------------------
   Jobs that do not touch each other's memory (a picture's slices, the rows of its conversion), run by the caller and
   by MOVIE_THREADS - 1 threads that wait for them. A thread joins a batch only while the caller holds it open, and
   the caller leaves only when none is in it: a batch's fields are written while no thread reads them. */
#ifdef __vita__
#define MOVIE_THREADS 3 /* (its three cores for a program; the DMA controller's and the sound's threads do little meanwhile) */
#else
#define MOVIE_THREADS 1
#endif

static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake, left;
    void (*job)(void *arg, int index);
    void *arg;
    int count, next;
    int open;       /* the caller is in the batch: a thread that wakes may join */
    int working;    /* threads in the batch */
    unsigned batch; /* counts them */
    int threads;    /* 0: not asked yet */
} pool = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, 0, 0, 0, 0, 0, 0};

static void pool_take(void) {
    for (;;) {
        int index = __atomic_fetch_add(&pool.next, 1, __ATOMIC_RELAXED);

        if (index >= pool.count) {
            break;
        }
        pool.job(pool.arg, index);
    }
}

static void *pool_thread(void *unused) {
    unsigned seen = 0;

    (void)unused;
    port_name_thread("movie decoder");
    pthread_mutex_lock(&pool.lock);
    for (;;) {
        while (pool.batch == seen || !pool.open) {
            seen = pool.batch;
            pthread_cond_wait(&pool.wake, &pool.lock);
        }
        seen = pool.batch;
        pool.working++;
        pthread_mutex_unlock(&pool.lock);
        pool_take();
        pthread_mutex_lock(&pool.lock);
        if (--pool.working == 0) {
            pthread_cond_signal(&pool.left);
        }
    }
    return NULL;
}

/* The threads a movie's work is shared among, the caller's with them (1: none but the caller's). */
static int pool_threads(void) {
    if (pool.threads == 0) {
        const char *asked = getenv("KF4_MOVIE_THREADS");
        int threads = asked != NULL ? atoi(asked) : MOVIE_THREADS;
        int started = 1;

        threads = threads < 1 ? 1 : threads > 8 ? 8 : threads;
        while (started < threads) {
            pthread_t thread;
            pthread_attr_t attr;
            int failed;

            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 256 * 1024);
            failed = pthread_create(&thread, &attr, pool_thread, NULL);
            pthread_attr_destroy(&attr);
            if (failed) {
                break;
            }
            pthread_detach(thread);
            started++;
        }
        pool.threads = started;
    }
    return pool.threads;
}

/* Runs job(arg, index) for each index below count, and returns when all have run. */
static void pool_run(void *ctx, void (*job)(void *arg, int index), void *arg, int count) {
    (void)ctx;
    if (pool_threads() < 2 || count < 2) {
        int index;

        for (index = 0; index < count; index++) {
            job(arg, index);
        }
        return;
    }
    pthread_mutex_lock(&pool.lock);
    pool.job = job;
    pool.arg = arg;
    pool.count = count;
    __atomic_store_n(&pool.next, 0, __ATOMIC_RELAXED);
    pool.open = 1;
    pool.batch++;
    pthread_cond_broadcast(&pool.wake);
    pthread_mutex_unlock(&pool.lock);
    pool_take();
    pthread_mutex_lock(&pool.lock);
    pool.open = 0; /* (every job is taken by now: none is left to join for) */
    while (pool.working != 0) {
        pthread_cond_wait(&pool.left, &pool.lock);
    }
    pthread_mutex_unlock(&pool.lock);
}

/* KF4_MOVIE_TIMES=1: where a picture's time goes, a line every 30 pictures: the decoder (and how much of that was
   spent fetching the stream), the conversion to RGB, and the time outside sceMpegGetPicture (the game's: its queue of
   pictures, the uploads, the wait for a vblank). */
static struct {
    int on; /* -1: not asked yet */
    uint64_t decode, stream, convert, outside, left_at;
    uint64_t qwords, no_data;
    int pictures;
} movie_times = {-1, 0, 0, 0, 0, 0, 0, 0, 0};

static int movie_timed(void) {
    if (movie_times.on < 0) {
        const char *v = getenv("KF4_MOVIE_TIMES");

        movie_times.on = v != NULL && atoi(v) != 0;
    }
    return movie_times.on;
}

/* The decoder's stream: DMA channel 4, and the "no data" callback until it sends something. */
static void read_qword(void *ctx, uint8_t qword[16]) {
    uint64_t t0 = movie_times.on > 0 ? port_ticks() : 0;

    while (!port_ipu_read_qword(qword)) {
        movie_times.no_data++;
        dispatch_simple(ctx, CB_NODATA);
    }
    if (movie_times.on > 0) {
        movie_times.stream += port_ticks() - t0;
        movie_times.qwords++;
    }
}

/* ---- The handle --------------------------------------------------------------------------------- */
void sceMpegInit(void) {
    *D3_QWC = 0;
    *D4_QWC = 0;
}

int sceMpegCreate(sceMpeg *mp, void *work_area, int size) {
    MpegState *s;

    (void)work_area;
    (void)size;
    /* the state lives on the host; the work area the game gives is left as it is */
    s = calloc(1, sizeof(MpegState));
    if (s == NULL) {
        PORT_FATAL("sceMpegCreate: no memory");
    }
    memset(mp, 0, sizeof(*mp));
    mp->sys = s;
    mp->pts = mp->dts = -1;
    mp->pts2nd = mp->dts2nd = -1;
    mpeg2_init(&s->decoder, read_qword, mp);
    if (pool_threads() > 1) {
        mpeg2_set_runner(&s->decoder, pool_run, NULL);
    }
    __atomic_fetch_add(&decoders, 1, __ATOMIC_RELEASE);
    sceMpegReset(mp);
    port_event("movie: decoder created");
    return 1;
}

int sceMpegDelete(sceMpeg *mp) {
    MpegState *s = state_of(mp);

    port_event("movie: decoder deleted after %d pictures", s->pictures);
    mpeg2_free(&s->decoder);
    __atomic_fetch_sub(&decoders, 1, __ATOMIC_RELEASE);
    free(s);
    mp->sys = NULL;
    return 1;
}

void sceMpegReset(sceMpeg *mp) {
    MpegState *s = state_of(mp);

    s->is_end = 0;
    s->ref_count = 0;
    s->out_state = 0;
    s->total_frames = 0;
    mp->frameCount = 0;
    mpeg2_reset(&s->decoder);
}

sceMpegCallback sceMpegAddCallback(sceMpeg *mp, int type, sceMpegCallback func, void *data) {
    MpegState *s = state_of(mp);
    sceMpegCallback old;

    if (type < 0 || type >= CB_COUNT) {
        return NULL;
    }
    old = s->callbacks[type].func;
    s->callbacks[type].func = func;
    s->callbacks[type].data = data;
    return old;
}

void sceMpegSetDecodeMode(sceMpeg *mp, int ni, int np, int nb) {
    (void)mp;
    (void)ni;
    (void)np;
    (void)nb;
    PORT_TODO("sceMpegSetDecodeMode: every picture is decoded");
}

int sceMpegIsEnd(sceMpeg *mp) {
    return state_of(mp)->is_end;
}

int sceMpegIsRefBuffEmpty(sceMpeg *mp) {
    return state_of(mp)->ref_count == 0;
}

void port_mpeg_set_linear_output(sceMpeg *mp, int linear) {
    state_of(mp)->linear_output = linear;
}

/* ---- The demultiplexer (libmpeg's pack.o) ------------------------------------------------------- */
#define PSS_PCM_STREAM 0xBDFFA00000ULL

/* the PSS streams a callback can ask for, by type: the id and the mask of the bits that name it */
static const struct {
    uint64_t id;
    uint64_t mask;
} stream_types[10] = {
    {0xE000000000ULL, 0xFF00000000ULL}, /* 0 MPEG video, channel in the stream id */
    {0xBDFFC00000ULL, 0xFFFFFFFFFFULL}, /* 1 */
    {PSS_PCM_STREAM, 0xFFFFFFFFFFULL},  /* 2 PCM sound */
    {0xBDFFA10000ULL, 0xFFFFFFFFFFULL}, /* 3 */
    {0xBDFF900000ULL, 0xFFFFFFFFFFULL}, /* 4 */
    {0xC000000000ULL, 0xFF00000000ULL}, /* 5 MPEG audio */
    {0xBD80000000ULL, 0xFFFF000000ULL}, /* 6 */
    {0xBDA0000000ULL, 0xFFFF000000ULL}, /* 7 */
    {0xBD88000000ULL, 0xFFFF000000ULL}, /* 8 */
    {0xBD90000000ULL, 0xFFFF000000ULL}, /* 9 */
};

int sceMpegAddStrCallback(sceMpeg *mp, int type, int ch, sceMpegCallback func, void *data) {
    MpegState *s = state_of(mp);
    int64_t id;
    int shift = 0;
    int i;

    if (type < 0 || type >= 10) {
        return 0;
    }
    if (stream_types[type].mask == 0xFFFF000000ULL) {
        shift = 24;
    } else if (stream_types[type].mask == 0xFF00000000ULL) {
        shift = 32;
    }
    id = (int64_t)(stream_types[type].id | ((uint64_t)ch << shift));
    for (i = 0; i < s->stream_count && s->streams[i].id != id; i++) {
    }
    if (i == MAX_STREAM_CALLBACKS) {
        return 0;
    }
    if (i == s->stream_count) {
        s->stream_count++;
    }
    s->streams[i].id = id;
    s->streams[i].mask = stream_types[type].mask;
    s->streams[i].func = func;
    s->streams[i].data = data;
    return 0;
}

/* The bits of the data being demultiplexed, which may wrap around the end of the read ring. */
typedef struct {
    const uint8_t *buf;
    const uint8_t *ring;
    int ring_size; /* -1: no ring */
    uint64_t pos;  /* in bits, from buf */
} PssBits;

static const uint8_t *pss_byte_ptr(const PssBits *b, uint64_t byte) {
    const uint8_t *p = b->buf + byte;

    if (b->ring_size > 0 && p >= b->ring + b->ring_size) {
        p -= b->ring_size;
    }
    return p;
}

static uint32_t pss_next(const PssBits *b, int n) {
    uint64_t value = 0;
    uint64_t byte = b->pos >> 3;
    int have = 0;
    int skip = (int)(b->pos & 7);

    while (have < skip + n) {
        value = value << 8 | *pss_byte_ptr(b, byte++);
        have += 8;
    }
    return (uint32_t)((value >> (have - skip - n)) & ((1ull << n) - 1));
}

/* reads n bits, any number of them, and returns the last 32 at most */
static uint32_t pss_get(PssBits *b, int n) {
    uint32_t value = 0;

    while (n > 0) {
        int chunk = n > 24 ? 24 : n;

        value = (uint32_t)((uint64_t)value << chunk) | pss_next(b, chunk);
        b->pos += (uint64_t)chunk;
        n -= chunk;
    }
    return value;
}

static void pss_pack_header(PssBits *b) {
    uint32_t stuffing;
    uint32_t i;

    pss_get(b, 0x22 + 3 + 1 + 15 + 1 + 15 + 1 + 9 + 0x1E); /* to pack_stuffing_length */
    stuffing = pss_get(b, 3);
    for (i = 0; i < stuffing; i++) {
        pss_get(b, 8);
    }
    if (pss_next(b, 32) == 0x1BB) {
        /* the system header */
        pss_get(b, 0x38);
        pss_get(b, 0x28);
        while (pss_next(b, 1) == 1) {
            pss_get(b, 0x18);
        }
    }
}

typedef struct {
    int64_t id;
    int64_t pts, dts;
    uint64_t header_pos, data_pos; /* in bits */
    int data_len;
} PesPacket;

static int64_t pss_time_stamp(PssBits *b) {
    uint32_t high, mid, low;

    pss_get(b, 4);
    high = pss_get(b, 3);
    pss_get(b, 1);
    mid = pss_get(b, 15);
    pss_get(b, 1);
    low = pss_get(b, 15);
    pss_get(b, 1);
    return (int64_t)((uint64_t)((high >> 2) & 1) << 32 | (uint32_t)(high << 30 | mid << 15 | low));
}

/* the bits each combination of the four flags ahead of the extension flag adds to a PES header */
static const uint8_t pes_flag_bits[16] = {0, 16, 8, 24, 8, 24, 16, 32, 24, 40, 32, 48, 32, 48, 40, 56};

static void pss_pes_packet(PssBits *b, PesPacket *pkt) {
    int64_t sid;
    int length;

    pkt->header_pos = b->pos;
    pss_get(b, 24);
    sid = pss_get(b, 8);
    pkt->id = sid << 32;
    length = (int)pss_get(b, 16);
    pkt->pts = pkt->dts = -1;
    pkt->data_pos = b->pos;
    pkt->data_len = 0;
    if (sid == 0xBE) {
        b->pos += (uint64_t)length * 8;
    } else if (sid == 0xBC || sid == 0xBF || sid == 0xF0 || sid == 0xF1 || sid == 0xFF || sid == 0xF2 ||
               sid == 0xF8) {
        if (sid == 0xBF) {
            length -= 4;
            pkt->id |= pss_get(b, 32);
        }
        b->pos += (uint64_t)length * 8;
    } else {
        int pts_dts, escr, flags, extension, header_length;
        uint64_t base;
        int rest;

        pss_get(b, 2);
        pss_get(b, 2); /* PES_scrambling_control */
        pss_get(b, 4);
        pts_dts = (int)pss_get(b, 2);
        escr = (int)pss_get(b, 1);
        flags = (int)pss_get(b, 4);
        extension = (int)pss_get(b, 1);
        header_length = (int)pss_get(b, 8);
        base = b->pos;
        if (pts_dts & 2) {
            pkt->pts = pss_time_stamp(b);
        }
        if (pts_dts == 3) {
            pkt->dts = pss_time_stamp(b);
        }
        if (escr) {
            pss_get(b, 0x30);
        }
        if (flags) {
            pss_get(b, pes_flag_bits[flags]);
        }
        if (extension) {
            int private_data = (int)pss_get(b, 1);
            int pack_field = (int)pss_get(b, 1);
            int sequence_counter = (int)pss_get(b, 1);
            int pstd = (int)pss_get(b, 1);
            int extension2;

            pss_get(b, 3);
            extension2 = (int)pss_get(b, 1);
            if (private_data) {
                pss_get(b, 0x80);
            }
            if (pack_field) {
                port_event("movie: a PES pack_header_field_flag, which PSS does not have");
                return;
            }
            if (sequence_counter) {
                pss_get(b, 16);
            }
            if (pstd) {
                pss_get(b, 16);
            }
            if (extension2) {
                uint32_t count, i;

                pss_get(b, 1);
                count = pss_get(b, 7);
                for (i = 0; i < count; i++) {
                    pss_get(b, 8);
                }
            }
        }
        rest = header_length - (int)((b->pos - base) >> 3);
        b->pos += (uint64_t)(int64_t)rest * 8;
        pkt->data_len = length - header_length - 3;
        pkt->data_pos = b->pos;
        rest = pkt->data_len;
        if (pkt->id == 0xBD00000000LL) {
            /* a private stream: its first four bytes say which */
            pkt->id |= pss_get(b, 32);
            rest -= 4;
        }
        b->pos += (uint64_t)(int64_t)rest * 8;
    }
}

/* 1 if the bytes at b->pos, all four of them in the `size` bytes there are, start no packet or pack: a sector the
   disc could not read, given as zeros (port_disc_read). PSS packs are whole sectors, so the next one starts one. */
static int pss_starts_nothing(const PssBits *b, int size) {
    return b->pos + 32 <= (uint64_t)size * 8 && pss_next(b, 24) != 1;
}

/* Bytes that start nothing skipped, to the next start code (or the last three bytes, which may begin one). Without
   it the demultiplexing stopped at them having used nothing, and the movie's reader (gfx/movie.c) gave the same
   bytes again for ever: a black screen with the movie's sound going on. Returns 1 if any were skipped. */
static int pss_skip_unreadable(PssBits *b, int size) {
    uint64_t from = b->pos;

    while (pss_starts_nothing(b, size)) {
        b->pos += 8;
    }
    if (b->pos == from) {
        return 0;
    }
    port_event("movie: %llu bytes that start no packet skipped (a sector that could not be read?)",
               (unsigned long long)((b->pos - from) >> 3));
    return 1;
}

int sceMpegDemuxPssRing(sceMpeg *mp, void *buf, int size, void *ring, int ring_size) {
    MpegState *s = state_of(mp);
    PssBits b;
    PesPacket pkt;
    sceMpegCallback other = NULL;
    void *other_data = NULL;
    int consumed = 0;
    int go_on = 1;
    int i;

    b.buf = buf;
    b.ring = ring;
    b.ring_size = ring_size;
    b.pos = 0;
    /* a callback for "every other stream", if one was given */
    for (i = 0; i < s->stream_count; i++) {
        if (s->streams[i].id == 0xBDFF000000LL) {
            other = s->streams[i].func;
            other_data = s->streams[i].data;
            break;
        }
    }
    do {
        if (go_on && pss_skip_unreadable(&b, size)) {
            consumed = (int)(b.pos >> 3);
        }
        if (pss_next(&b, 32) == 0x1BA) {
            pss_pack_header(&b);
        }
        while (pss_next(&b, 24) == 1 && pss_next(&b, 32) != 0x1BA && pss_next(&b, 32) != 0x1B9 &&
               b.pos < (uint64_t)size * 8 && go_on) {
            sceMpegCbDataStr record;

            pss_pes_packet(&b, &pkt);
            if (b.pos > (uint64_t)size * 8) {
                continue; /* the packet is not all there yet */
            }
            record.type = CB_STR;
            record.header = (unsigned char *)pss_byte_ptr(&b, pkt.header_pos >> 3);
            record.data = (unsigned char *)pss_byte_ptr(&b, pkt.data_pos >> 3);
            record.len = (unsigned int)pkt.data_len;
            record.pts = pkt.pts;
            record.dts = pkt.dts;
            for (i = 0; i < s->stream_count; i++) {
                if (s->streams[i].id == (int64_t)((uint64_t)pkt.id & s->streams[i].mask)) {
                    go_on = s->streams[i].func(mp, &record, s->streams[i].data);
                    break;
                }
            }
            if (i == s->stream_count && other != NULL) {
                go_on = other(mp, &record, other_data);
            }
            if (go_on) {
                consumed = (int)(b.pos >> 3);
            }
        }
        if (b.pos > (uint64_t)size * 8) {
            break;
        }
    } while (pss_next(&b, 32) == 0x1BA || (go_on && pss_starts_nothing(&b, size)));
    return consumed;
}

/* ---- PCM read-ahead for disc movies -------------------------------------------------------------- */
typedef struct {
    uint8_t header[40]; /* SShd (including its 24-byte body), then SSbd and the PCM byte count */
    uint32_t header_size;
    uint8_t *data;
    uint32_t size;
    uint32_t used;
} PssPcm;

static uint32_t pcm_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int pss_append_pcm(PssPcm *pcm, const uint8_t *data, uint32_t bytes, uint32_t file_size) {
    if (pcm->data == NULL) {
        uint32_t needed = sizeof(pcm->header) - pcm->header_size;
        uint32_t take = bytes < needed ? bytes : needed;
        const uint8_t *h = pcm->header;

        memcpy(pcm->header + pcm->header_size, data, take);
        pcm->header_size += take;
        if (pcm->header_size < sizeof(pcm->header)) {
            return 1;
        }
        if (memcmp(h, "SShd", 4) != 0 || pcm_le32(h + 4) != 24 || pcm_le32(h + 8) != 1 ||
            pcm_le32(h + 12) != 48000 || pcm_le32(h + 16) != 2 || pcm_le32(h + 20) != 512 ||
            memcmp(h + 32, "SSbd", 4) != 0) {
            return 0;
        }
        pcm->size = pcm_le32(h + 36);
        if (pcm->size == 0 || pcm->size > file_size || pcm->size % 1024 != 0) {
            return 0;
        }
        pcm->data = malloc(pcm->size);
        if (pcm->data == NULL) {
            return 0;
        }
        data += take;
        bytes -= take;
    }
    if (bytes > pcm->size - pcm->used) {
        bytes = pcm->size - pcm->used;
    }
    memcpy(pcm->data + pcm->used, data, bytes);
    pcm->used += bytes;
    return 1;
}

/* The movie's file read for its sound on a thread of its own while the movie plays (port_mpeg_stream_pcm). */
typedef struct {
    uint32_t lsn, file_size;
    PssPcm pcm;
    uint32_t have;          /* (atomic) the bytes of pcm.data read so far */
    const uint32_t *played; /* the bytes the sound has taken */
    int state;              /* (atomic) 0: no sound found yet; 1: pcm.data and pcm.size are set; -1: the file has none */
    int stop;               /* (atomic) the movie is over */
    int running;
    pthread_t thread;
} PcmStream;

static PcmStream pcm_stream;

/* Read the packetized stream in disc order, retaining only PCM. A complete packet and the next disc
   read fit in the buffer even when a packet crosses a read boundary. 1 when all of the PCM is read. With `stream`,
   what is read is told as it goes, and the reading waits while it is PCM_AHEAD in front of the sound. */
static int pcm_load(uint32_t lsn, uint32_t file_size, PssPcm *pcm, PcmStream *stream) {
    enum { READ_BYTES = 64 * 1024, MAX_PACKET_BYTES = 6 + 65535, PCM_AHEAD = 10 * 192000 };
    uint8_t *buffer = malloc(READ_BYTES + MAX_PACKET_BYTES);
    uint32_t buffered = 0;
    int complete = 0;

    if (buffer == NULL) {
        return 0;
    }
    for (uint32_t offset = 0; offset < file_size && !complete;) {
        uint32_t take = file_size - offset < READ_BYTES ? file_size - offset : READ_BYTES;
        uint32_t sectors = (take + DISC_SECTOR_SIZE - 1) / DISC_SECTOR_SIZE;
        uint32_t pos = 0;

        if (stream != NULL) {
            while (!__atomic_load_n(&stream->stop, __ATOMIC_ACQUIRE) &&
                   (int64_t)pcm->used - (int64_t)__atomic_load_n(stream->played, __ATOMIC_RELAXED) > PCM_AHEAD) {
                port_sleep(0.02);
            }
            if (__atomic_load_n(&stream->stop, __ATOMIC_ACQUIRE)) {
                break;
            }
        }
        if (!port_disc_read(lsn + offset / DISC_SECTOR_SIZE, sectors, buffer + buffered)) {
            break;
        }
        offset += take;
        buffered += take;
        while (buffered - pos >= 6) {
            const uint8_t *p = buffer + pos;
            uint32_t available = buffered - pos;
            uint32_t packet_size;

            if (p[0] != 0 || p[1] != 0 || p[2] != 1 || p[3] == 0xb9) {
                goto done;
            }
            if (p[3] == 0xba) {
                if (available < 14) {
                    break;
                }
                packet_size = 14 + (p[13] & 7);
            } else {
                packet_size = 6 + ((uint32_t)p[4] << 8 | p[5]);
            }
            if (available < packet_size) {
                break;
            }
            if (p[3] == (PSS_PCM_STREAM >> 32) && packet_size >= 13) {
                uint32_t payload = 9 + p[8];

                if (payload + 4 <= packet_size && pcm_le32(p + payload) == 0x0000a0ff) {
                    if (!pss_append_pcm(pcm, p + payload + 4, packet_size - payload - 4, file_size)) {
                        goto done;
                    }
                    if (pcm->data != NULL && pcm->used == pcm->size) {
                        complete = 1;
                        break;
                    }
                }
            }
            pos += packet_size;
        }
        buffered -= pos;
        memmove(buffer, buffer + pos, buffered);
        if (stream != NULL && pcm->data != NULL) {
            __atomic_store_n(&stream->have, pcm->used, __ATOMIC_RELEASE);
            __atomic_store_n(&stream->state, 1, __ATOMIC_RELEASE);
        }
    }

done:
    free(buffer);
    return complete;
}

uint8_t *port_mpeg_load_pcm(uint32_t lsn, uint32_t file_size, uint32_t *pcm_size) {
    PssPcm pcm = {0};

    if (pcm_load(lsn, file_size, &pcm, NULL)) {
        *pcm_size = pcm.size;
        return pcm.data;
    }
    free(pcm.data);
    return NULL;
}

static void *pcm_stream_thread(void *arg) {
    PcmStream *stream = arg;

    port_name_thread("movie sound reader");
    if (!pcm_load(stream->lsn, stream->file_size, &stream->pcm, stream) && stream->pcm.data != NULL) {
        /* (the movie ended before its file was read, or the file's end is damaged) silence for the rest */
        memset(stream->pcm.data + stream->pcm.used, 0, stream->pcm.size - stream->pcm.used);
    }
    if (stream->pcm.data != NULL) {
        __atomic_store_n(&stream->have, stream->pcm.size, __ATOMIC_RELEASE);
        __atomic_store_n(&stream->state, 1, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&stream->state, -1, __ATOMIC_RELEASE);
    }
    return NULL;
}

uint8_t *port_mpeg_stream_pcm(uint32_t lsn, uint32_t file_size, uint32_t *pcm_size, const uint32_t **have,
                              const uint32_t *played) {
    enum { FIRST = 192000 }; /* a second of it before the movie starts */
    PcmStream *stream = &pcm_stream;

    port_mpeg_stream_pcm_end();
    memset(stream, 0, sizeof(*stream));
    stream->lsn = lsn;
    stream->file_size = file_size;
    stream->played = played;
    if (pthread_create(&stream->thread, NULL, pcm_stream_thread, stream) != 0) {
        return NULL;
    }
    stream->running = 1;
    for (;;) {
        int state = __atomic_load_n(&stream->state, __ATOMIC_ACQUIRE);

        if (state < 0) {
            port_mpeg_stream_pcm_end();
            return NULL;
        }
        if (state > 0) {
            uint32_t read = __atomic_load_n(&stream->have, __ATOMIC_ACQUIRE);

            if (read >= FIRST || read >= stream->pcm.size) {
                break;
            }
        }
        port_sleep(0.002);
    }
    *pcm_size = stream->pcm.size;
    *have = &stream->have;
    return stream->pcm.data;
}

void port_mpeg_stream_pcm_end(void) {
    PcmStream *stream = &pcm_stream;

    if (stream->running) {
        __atomic_store_n(&stream->stop, 1, __ATOMIC_RELEASE);
        pthread_join(stream->thread, NULL);
        stream->running = 0;
    }
}

/* ---- Pictures ----------------------------------------------------------------------------------- */
static uint8_t clamp_color(int value) {
    return (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
}

/* The IPU's CSC: ITU-R BT.601 with its 8-bit coefficients (in 128ths: 1.164 0x95, 1.596 0xCC,
   0.813 0x68, 0.391 0x32, 2.016 0x102), alpha 0x80. Two adjacent pixels share chroma. */
static void convert_line_c(uint8_t *restrict out, const uint8_t *luma, const uint8_t *cb, const uint8_t *cr,
                           int width) {
    for (int x = 0; x < width; x += 2) {
        int blue = cb[x / 2] - 128;
        int red = cr[x / 2] - 128;
        int r = 0xCC * red + 64;
        int g = -0x68 * red - 0x32 * blue + 64;
        int b = 0x102 * blue + 64;

        for (int i = 0; i < 2; i++) {
            int y = luma[x + i];
            int lum = 0x95 * (y > 16 ? y - 16 : 0);

            out[0] = clamp_color((lum + r) >> 7);
            out[1] = clamp_color((lum + g) >> 7);
            out[2] = clamp_color((lum + b) >> 7);
            out[3] = 0x80;
            out += 4;
        }
    }
}

#ifdef MOVIE_NEON
/* One colour of 16 pixels: the luma's part plus the chroma's (each of its 8 for two pixels), a 128th of the
   sum held to a byte, as convert_line_c's. */
static inline uint8x16_t convert_color(uint16x8_t lum_low, uint16x8_t lum_high, int32x4_t chroma_low,
                                       int32x4_t chroma_high) {
    int32x4x2_t low = vzipq_s32(chroma_low, chroma_low);     /* pixels 0..7's */
    int32x4x2_t high = vzipq_s32(chroma_high, chroma_high);  /* pixels 8..15's */
    uint16x4_t p0 = vqshrun_n_s32(vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(lum_low))), low.val[0]), 7);
    uint16x4_t p1 = vqshrun_n_s32(vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(lum_low))), low.val[1]), 7);
    uint16x4_t p2 = vqshrun_n_s32(vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(lum_high))), high.val[0]), 7);
    uint16x4_t p3 = vqshrun_n_s32(vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(lum_high))), high.val[1]), 7);

    return vcombine_u8(vqmovn_u16(vcombine_u16(p0, p1)), vqmovn_u16(vcombine_u16(p2, p3)));
}

static void convert_line(uint8_t *restrict out, const uint8_t *luma, const uint8_t *cb, const uint8_t *cr, int width) {
    int x = 0;

    for (; x + 16 <= width; x += 16, out += 64) {
        uint8x16_t y = vqsubq_u8(vld1q_u8(luma + x), vdupq_n_u8(16));
        uint16x8_t lum_low = vmull_u8(vget_low_u8(y), vdup_n_u8(0x95));
        uint16x8_t lum_high = vmull_u8(vget_high_u8(y), vdup_n_u8(0x95));
        int16x8_t blue = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(cb + x / 2), vdup_n_u8(128)));
        int16x8_t red = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(cr + x / 2), vdup_n_u8(128)));
        int16x4_t blue_low = vget_low_s16(blue), blue_high = vget_high_s16(blue);
        int16x4_t red_low = vget_low_s16(red), red_high = vget_high_s16(red);
        int32x4_t half = vdupq_n_s32(64);
        uint8x16x4_t pixels;

        pixels.val[0] = convert_color(lum_low, lum_high, vmlal_n_s16(half, red_low, 0xCC), vmlal_n_s16(half, red_high, 0xCC));
        pixels.val[1] = convert_color(lum_low, lum_high,
                                      vmlsl_n_s16(vmlsl_n_s16(half, red_low, 0x68), blue_low, 0x32),
                                      vmlsl_n_s16(vmlsl_n_s16(half, red_high, 0x68), blue_high, 0x32));
        pixels.val[2] = convert_color(lum_low, lum_high, vmlal_n_s16(half, blue_low, 0x102),
                                      vmlal_n_s16(half, blue_high, 0x102));
        pixels.val[3] = vdupq_n_u8(0x80);
        vst4q_u8(out, pixels);
    }
    if (x < width) {
        convert_line_c(out, luma + x, cb + x / 2, cr + x / 2, width - x);
    }
}
#else
#define convert_line convert_line_c
#endif

/* (a job of the threads') one row of macroblocks of a picture converted in rows */
typedef struct {
    const Mpeg2Frame *frame;
    uint8_t *rgb32;
    int width;
} ConvertRows;

static void convert_rows(void *arg, int index) {
    const ConvertRows *c = arg;

    for (int y = index * 16; y < index * 16 + 16; y++) {
        size_t chroma = (size_t)(y / 2) * (c->width / 2);
        size_t luma = (size_t)y * c->width;

        convert_line(c->rgb32 + luma * 4, c->frame->y + luma, c->frame->cb + chroma, c->frame->cr + chroma, c->width);
    }
}

static void convert_picture(MpegState *s, const Mpeg2Frame *frame, uint8_t *rgb32, int mb_limit) {
    const Mpeg2Decoder *d = &s->decoder;
    int width = d->mb_width * 16;
    int n = 0;

    if (s->linear_output && mb_limit >= d->mb_width * d->mb_height) {
        ConvertRows rows = {frame, rgb32, width};

        pool_run(NULL, convert_rows, &rows, d->mb_height);
        return;
    }

    /* The IPU's macroblocks go down each column, then across. */
    for (int mb_x = 0; mb_x < d->mb_width; mb_x++) {
        for (int mb_y = 0; mb_y < d->mb_height; mb_y++) {
            uint8_t *out = rgb32 + (size_t)n * 0x400;

            if (n++ >= mb_limit) {
                return;
            }
            for (int y = 0; y < 16; y++) {
                int py = mb_y * 16 + y;
                const uint8_t *luma = frame->y + py * width + mb_x * 16;
                const uint8_t *cb = frame->cb + (py >> 1) * (width / 2) + mb_x * 8;
                const uint8_t *cr = frame->cr + (py >> 1) * (width / 2) + mb_x * 8;

                convert_line(out + y * 64, luma, cb, cr, 16);
            }
        }
    }
}

/* The pictures put into the player's slots, by slot: port_mpeg_picture_number (a replacement's picture for the one
   the player shows) */
#define NUMBERED 8
static struct {
    const void *slot;
    int number;
} numbered[NUMBERED];
static int numbered_next;

int port_mpeg_picture_number(const void *rgb32) {
    int i;

    for (i = 0; i < NUMBERED; i++) {
        if (numbered[i].slot == rgb32) {
            return numbered[i].number;
        }
    }
    return -1;
}

#ifndef __vita__
/* (a replacement movie plays on a PS Vita only: port/platform/vita_movie.c) */
void port_movie_replace_open(const char *path) {
    (void)path;
}
void port_movie_replace_close(void) {
}
void port_movie_replace_showing(const void *picture) {
    (void)picture;
}
int port_movie_replace_active(void) {
    return 0;
}
#endif

static void output_picture(sceMpeg *mp, int index, void *rgb32, int mb_limit) {
    MpegState *s = state_of(mp);
    int i;

    mp->width = s->decoder.width;
    mp->height = s->decoder.height;
    mp->pts = s->pts[index];
    mp->dts = s->dts[index];
    s->pictures++;
    for (i = 0; i < NUMBERED; i++) { /* (a slot is the latest picture put in it) */
        if (numbered[i].slot == rgb32) {
            numbered[i].slot = NULL;
        }
    }
    numbered[numbered_next].slot = rgb32;
    numbered[numbered_next].number = s->pictures - 1;
    numbered_next = (numbered_next + 1) % NUMBERED;
    dispatch_simple(mp, CB_BACKGROUND);
    if (port_movie_replace_active()) {
        return; /* (the replacement's picture is shown in its place: these colours would not be seen) */
    }
    {
        /* (a Vita's known uploads take a picture sent from the same place a moment ago for the same one, looked at
           in a few places only, unless told its memory was written: port/gs/shared/known_uploads.cpp) */
        int mbs = s->decoder.mb_width * s->decoder.mb_height;
        size_t bytes = (size_t)(mb_limit < mbs ? mb_limit : mbs) * 0x400;

        uint64_t t0 = movie_timed() ? port_ticks() : 0;

        port_disc_note_write(rgb32, bytes);
        convert_picture(s, s->decoder.frames[index], rgb32, mb_limit);
        port_disc_note_write(rgb32, bytes);
        movie_times.convert += movie_timed() ? port_ticks() - t0 : 0;
    }
}

static void movie_times_out(void) {
    if (movie_timed()) {
        movie_times.left_at = port_ticks();
        if (++movie_times.pictures % 30 == 0) {
            double ms = 1e3 / port_ticks_per_second() / 30.0;

            fprintf(stderr, "[movie] picture %d: of a picture, %.1f ms decoding (%.1f of them fetching the stream, %llu "
                            "qwords and %llu waits for more), %.1f ms to RGB, %.1f ms outside the decoder\n",
                    movie_times.pictures, (double)movie_times.decode * ms, (double)movie_times.stream * ms,
                    (unsigned long long)movie_times.qwords / 30, (unsigned long long)movie_times.no_data / 30,
                    (double)movie_times.convert * ms, (double)movie_times.outside * ms);
            movie_times.decode = movie_times.stream = movie_times.convert = movie_times.outside = 0;
            movie_times.qwords = movie_times.no_data = 0;
        }
    }
}

int sceMpegGetPicture(sceMpeg *mp, void *rgb32, int mbcount) {
    MpegState *s = state_of(mp);
    Mpeg2Decoder *d = &s->decoder;

    if (movie_timed() && movie_times.left_at != 0) {
        movie_times.outside += port_ticks() - movie_times.left_at;
    }
    s->is_end = 0;
    for (;;) {
        int type = mpeg2_next_picture(d);
        int shown;

        if (type == 0) {
            /* the sequence end code: the reference picture still held is the last one shown */
            s->is_end = 1;
            if (s->ref_count != 0 && s->out_state && d->backward >= 0) {
                mp->frameCount = s->total_frames;
                s->ref_count = 0;
                output_picture(mp, d->backward, rgb32, mbcount);
            }
            return 1;
        }
        s->out_state = 1;
        shown = type == MPEG2_B ? -1 : d->backward;
        {
            sceMpegCbDataTimeStamp stamp;

            memset(&stamp, 0, sizeof(stamp));
            stamp.type = CB_TIMESTAMP;
            stamp.pts = stamp.dts = -1;
            port_ipu_set_bp(mpeg2_unused_bits(d));
            dispatch(mp, &stamp);
            {
                uint64_t t0 = movie_timed() ? port_ticks() : 0;

                mpeg2_decode_picture(d);
                movie_times.decode += movie_timed() ? port_ticks() - t0 : 0;
            }
            s->pts[d->current] = stamp.pts;
            s->dts[d->current] = stamp.dts;
        }
        if (type == MPEG2_B) {
            shown = d->current;
        }
        mp->frameCount = s->total_frames;
        s->total_frames++;
        s->ref_count++;
        if (shown >= 0) {
            output_picture(mp, shown, rgb32, mbcount);
            movie_times_out();
            return 1;
        }
    }
}
