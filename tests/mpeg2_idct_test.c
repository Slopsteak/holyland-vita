/* mpeg2_idct_test.c: the movie decoder's fast inverse DCT (port/sdk/mpeg2.c, idct) against its plain one (idct_any),
   and a block written from its first coefficient alone against the same block through the inverse DCT. The fast one is
   the same sums in fewer multiplies and 32 bits: every sample must be the same, since a movie's pictures are compared
   bit for bit across hosts. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../port/sdk/mpeg2.c" /* (its static functions) */

void port_fatal(const char *file, int line, const char *fmt, ...) {
    va_list args;

    va_start(args, fmt);
    fprintf(stderr, "%s:%d: ", file, line);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    exit(2);
}

static uint32_t seed = 0x2545F491u;

static uint32_t next(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static int failures;

/* One block both ways; `rows` may name rows that have nothing, never fewer than have something. */
static void check(const int16_t *block, int rows, const char *what) {
    int16_t fast[64], plain[64];

    idct(block, rows, fast);
    idct_any(block, plain);
    if (memcmp(fast, plain, sizeof(fast)) != 0) {
        if (failures++ < 5) {
            fprintf(stderr, "the inverse DCTs differ: %s\n", what);
        }
    }
}

static int rows_of(const int16_t *block) {
    int rows = 0;

    for (int i = 0; i < 64; i++) {
        if (block[i] != 0) {
            rows |= 1 << (i >> 3);
        }
    }
    return rows;
}

int main(void) {
    int16_t block[64];
    int n, i;

    /* the extremes: every coefficient at a limit, in the signs that make each sample's sum largest */
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            for (int low = 0; low < 2; low++) {
                for (int u = 0; u < 8; u++) {
                    for (int v = 0; v < 8; v++) {
                        int sign = (idct_basis[u][x] < 0) != (idct_basis[v][y] < 0);

                        block[v * 8 + u] = (int16_t)((sign != low) ? -2048 : 2047);
                    }
                }
                check(block, 0xFF, "every coefficient at a limit");
            }
        }
    }
    /* blocks as a stream has them: a few coefficients, mostly small and at the low frequencies, to all 64 of any size */
    for (n = 0; n < 400000; n++) {
        int count = 1 + (int)(next() % (n % 4 == 0 ? 64 : 8));
        int range = n % 3 == 0 ? 2048 : n % 3 == 1 ? 64 : 4;
        int rows;

        memset(block, 0, sizeof(block));
        for (i = 0; i < count; i++) {
            int at = (int)(next() % (n % 2 == 0 ? 64 : 16));
            int value = (int)(next() % (uint32_t)(2 * range)) - range;

            block[zigzag_scan[at]] = (int16_t)(value > 2047 ? 2047 : value);
        }
        rows = rows_of(block);
        check(block, rows, "a block of a few coefficients");
        check(block, rows | (int)(next() & 0xFF), "the same, with rows named that have nothing");
    }
    /* a first coefficient out of the range (a damaged stream's): the plain one is used, and must be */
    memset(block, 0, sizeof(block));
    block[0] = 32767;
    block[63] = 1;
    check(block, 0x81, "a first coefficient of 32767");
    block[0] = -32768;
    check(block, 0x81, "a first coefficient of -32768");
    /* a block of its first coefficient alone, written at once (write_block) */
    for (n = -2048; n <= 2047; n++) {
        uint8_t flat[64], whole[64];
        int16_t samples[64];

        memset(block, 0, sizeof(block));
        block[0] = (int16_t)n;
        for (int intra = 0; intra < 2; intra++) {
            for (i = 0; i < 64; i++) {
                flat[i] = whole[i] = (uint8_t)(i * 4 + (n & 3));
            }
            write_block(block, 1, intra, flat, 8);
            idct_any(block, samples);
            if (intra) {
                put_block(whole, 8, samples);
            } else {
                add_block(whole, 8, samples);
            }
            if (memcmp(flat, whole, 64) != 0 && failures++ < 5) {
                fprintf(stderr, "a block of the first coefficient %d alone differs (intra %d)\n", n, intra);
            }
        }
    }
    if (failures != 0) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("mpeg2_idct_test: the fast inverse DCT is the plain one's, sample for sample\n");
    return 0;
}
