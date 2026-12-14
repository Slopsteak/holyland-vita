/* An MPEG-2 video decoder for the movies (port/sdk/mpeg2.h). Section and table numbers are ISO/IEC
   13818-2's. */
#include <stdlib.h>
#include <string.h>

#include "mpeg2.h"
#include "port/host.h"

/* NEON where the CPU has it (a PS Vita, an Apple or other ARM computer): the samples' loops, with the same results as
   the C beside each. MPEG2_NO_NEON leaves it out. */
#if defined(__ARM_NEON) && !defined(MPEG2_NO_NEON)
#include <arm_neon.h>
#define MPEG2_NEON 1
#endif

/* ---- Variable-length codes (annex B) ----------------------------------------------------------
   Each table is written as its codes, and looked up by the next `bits` bits of the stream: an entry
   is the code's length << 24 | its value, 0 where no code starts. */
typedef struct {
    const char *code;
    int value;
} Vlc;

typedef struct {
    int bits;
    uint32_t *lookup;
} VlcTable;

/* B.1 macroblock_address_increment */
#define MBA_ESCAPE 34
static const Vlc mba_codes[] = {
    {"1", 1}, {"011", 2}, {"010", 3}, {"0011", 4}, {"0010", 5}, {"00011", 6}, {"00010", 7},
    {"0000111", 8}, {"0000110", 9}, {"00001011", 10}, {"00001010", 11}, {"00001001", 12},
    {"00001000", 13}, {"00000111", 14}, {"00000110", 15}, {"0000010111", 16}, {"0000010110", 17},
    {"0000010101", 18}, {"0000010100", 19}, {"0000010011", 20}, {"0000010010", 21},
    {"00000100011", 22}, {"00000100010", 23}, {"00000100001", 24}, {"00000100000", 25},
    {"00000011111", 26}, {"00000011110", 27}, {"00000011101", 28}, {"00000011100", 29},
    {"00000011011", 30}, {"00000011010", 31}, {"00000011001", 32}, {"00000011000", 33},
    {"00000001000", MBA_ESCAPE}, {NULL, 0}};

/* B.2 to B.4 macroblock_type, as these flags */
#define MB_QUANT 1
#define MB_FORWARD 2
#define MB_BACKWARD 4
#define MB_PATTERN 8
#define MB_INTRA 16
static const Vlc mb_type_i[] = {{"1", MB_INTRA}, {"01", MB_INTRA | MB_QUANT}, {NULL, 0}};
static const Vlc mb_type_p[] = {
    {"1", MB_FORWARD | MB_PATTERN}, {"01", MB_PATTERN}, {"001", MB_FORWARD}, {"00011", MB_INTRA},
    {"00010", MB_QUANT | MB_FORWARD | MB_PATTERN}, {"00001", MB_QUANT | MB_PATTERN},
    {"000001", MB_QUANT | MB_INTRA}, {NULL, 0}};
static const Vlc mb_type_b[] = {
    {"10", MB_FORWARD | MB_BACKWARD}, {"11", MB_FORWARD | MB_BACKWARD | MB_PATTERN},
    {"010", MB_BACKWARD}, {"011", MB_BACKWARD | MB_PATTERN}, {"0010", MB_FORWARD},
    {"0011", MB_FORWARD | MB_PATTERN}, {"00011", MB_INTRA},
    {"00010", MB_QUANT | MB_FORWARD | MB_BACKWARD | MB_PATTERN},
    {"000011", MB_QUANT | MB_FORWARD | MB_PATTERN}, {"000010", MB_QUANT | MB_BACKWARD | MB_PATTERN},
    {"000001", MB_QUANT | MB_INTRA}, {NULL, 0}};

/* B.9 coded_block_pattern */
static const Vlc cbp_codes[] = {
    {"111", 60}, {"1101", 4}, {"1100", 8}, {"1011", 16}, {"1010", 32}, {"10011", 12},
    {"10010", 48}, {"10001", 20}, {"10000", 40}, {"01111", 28}, {"01110", 44}, {"01101", 52},
    {"01100", 56}, {"01011", 1}, {"01010", 61}, {"01001", 2}, {"01000", 62}, {"001111", 24},
    {"001110", 36}, {"001101", 3}, {"001100", 63}, {"0010111", 5}, {"0010110", 9},
    {"0010101", 17}, {"0010100", 33}, {"0010011", 6}, {"0010010", 10}, {"0010001", 18},
    {"0010000", 34}, {"00011111", 7}, {"00011110", 11}, {"00011101", 19}, {"00011100", 35},
    {"00011011", 13}, {"00011010", 49}, {"00011001", 21}, {"00011000", 41}, {"00010111", 14},
    {"00010110", 50}, {"00010101", 22}, {"00010100", 42}, {"00010011", 15}, {"00010010", 51},
    {"00010001", 23}, {"00010000", 43}, {"00001111", 25}, {"00001110", 37}, {"00001101", 26},
    {"00001100", 38}, {"00001011", 29}, {"00001010", 45}, {"00001001", 53}, {"00001000", 57},
    {"00000111", 30}, {"00000110", 46}, {"00000101", 54}, {"00000100", 58}, {"000000111", 31},
    {"000000110", 47}, {"000000101", 55}, {"000000100", 59}, {"000000011", 27},
    {"000000010", 39}, {"000000001", 0}, {NULL, 0}};

/* B.10 motion_code, its magnitude: a sign bit follows all but 0 */
static const Vlc motion_codes[] = {
    {"1", 0}, {"01", 1}, {"001", 2}, {"0001", 3}, {"000011", 4}, {"0000101", 5}, {"0000100", 6},
    {"0000011", 7}, {"000001011", 8}, {"000001010", 9}, {"000001001", 10}, {"0000010001", 11},
    {"0000010000", 12}, {"0000001111", 13}, {"0000001110", 14}, {"0000001101", 15},
    {"0000001100", 16}, {NULL, 0}};

/* B.12 and B.13 dct_dc_size_luminance and _chrominance */
static const Vlc dc_luma_codes[] = {
    {"100", 0}, {"00", 1}, {"01", 2}, {"101", 3}, {"110", 4}, {"1110", 5}, {"11110", 6},
    {"111110", 7}, {"1111110", 8}, {"11111110", 9}, {"111111110", 10}, {"111111111", 11},
    {NULL, 0}};
static const Vlc dc_chroma_codes[] = {
    {"00", 0}, {"01", 1}, {"10", 2}, {"110", 3}, {"1110", 4}, {"11110", 5}, {"111110", 6},
    {"1111110", 7}, {"11111110", 8}, {"111111110", 9}, {"1111111110", 10}, {"1111111111", 11},
    {NULL, 0}};

/* B.14 and B.15, the DCT coefficients: run | level << 8 (a sign bit follows), EOB and escape */
#define RL(run, level) ((run) | ((level) << 8))
#define DCT_EOB 0xFFFF
#define DCT_ESCAPE 0xFFFE
/* the codes of 12 bits and more, the same in both tables but for the six B.14 alone has */
#define DCT_LONG_CODES                                                                                 \
    {"000000010001", RL(8, 2)}, {"000000010010", RL(4, 3)}, {"000000010101", RL(7, 2)},              \
    {"000000010110", RL(21, 1)}, {"000000010111", RL(20, 1)}, {"000000011001", RL(19, 1)},           \
    {"000000011010", RL(18, 1)}, {"000000011100", RL(3, 3)}, {"000000011110", RL(6, 2)},             \
    {"000000011111", RL(17, 1)}, {"0000000010000", RL(10, 2)}, {"0000000010001", RL(9, 2)},          \
    {"0000000010010", RL(5, 3)}, {"0000000010011", RL(3, 4)}, {"0000000010100", RL(2, 5)},           \
    {"0000000010101", RL(1, 7)}, {"0000000010110", RL(1, 6)}, {"0000000011011", RL(26, 1)},          \
    {"0000000011100", RL(25, 1)}, {"0000000011101", RL(24, 1)}, {"0000000011110", RL(23, 1)},        \
    {"0000000011111", RL(22, 1)}, {"00000000010000", RL(0, 31)}, {"00000000010001", RL(0, 30)},      \
    {"00000000010010", RL(0, 29)}, {"00000000010011", RL(0, 28)}, {"00000000010100", RL(0, 27)},     \
    {"00000000010101", RL(0, 26)}, {"00000000010110", RL(0, 25)}, {"00000000010111", RL(0, 24)},     \
    {"00000000011000", RL(0, 23)}, {"00000000011001", RL(0, 22)}, {"00000000011010", RL(0, 21)},     \
    {"00000000011011", RL(0, 20)}, {"00000000011100", RL(0, 19)}, {"00000000011101", RL(0, 18)},     \
    {"00000000011110", RL(0, 17)}, {"00000000011111", RL(0, 16)}, {"000000000010000", RL(0, 40)},    \
    {"000000000010001", RL(0, 39)}, {"000000000010010", RL(0, 38)}, {"000000000010011", RL(0, 37)},  \
    {"000000000010100", RL(0, 36)}, {"000000000010101", RL(0, 35)}, {"000000000010110", RL(0, 34)},  \
    {"000000000010111", RL(0, 33)}, {"000000000011000", RL(0, 32)}, {"000000000011001", RL(1, 14)},  \
    {"000000000011010", RL(1, 13)}, {"000000000011011", RL(1, 12)}, {"000000000011100", RL(1, 11)},  \
    {"000000000011101", RL(1, 10)}, {"000000000011110", RL(1, 9)}, {"000000000011111", RL(1, 8)},    \
    {"0000000000010000", RL(1, 18)}, {"0000000000010001", RL(1, 17)},                                \
    {"0000000000010010", RL(1, 16)}, {"0000000000010011", RL(1, 15)},                                \
    {"0000000000010100", RL(6, 3)}, {"0000000000010101", RL(16, 2)},                                 \
    {"0000000000010110", RL(15, 2)}, {"0000000000010111", RL(14, 2)},                                \
    {"0000000000011000", RL(13, 2)}, {"0000000000011001", RL(12, 2)},                                \
    {"0000000000011010", RL(11, 2)}, {"0000000000011011", RL(31, 1)},                                \
    {"0000000000011100", RL(30, 1)}, {"0000000000011101", RL(29, 1)},                                \
    {"0000000000011110", RL(28, 1)}, {"0000000000011111", RL(27, 1)}

/* B.14, without the first coefficient's "1" (decode_block reads that one itself) */
static const Vlc dct_zero_codes[] = {
    {"10", DCT_EOB}, {"11", RL(0, 1)}, {"011", RL(1, 1)}, {"0100", RL(0, 2)}, {"0101", RL(2, 1)},
    {"00101", RL(0, 3)}, {"00111", RL(3, 1)}, {"00110", RL(4, 1)}, {"000110", RL(1, 2)},
    {"000111", RL(5, 1)}, {"000101", RL(6, 1)}, {"000100", RL(7, 1)}, {"0000110", RL(0, 4)},
    {"0000100", RL(2, 2)}, {"0000111", RL(8, 1)}, {"0000101", RL(9, 1)}, {"000001", DCT_ESCAPE},
    {"00100110", RL(0, 5)}, {"00100001", RL(0, 6)}, {"00100101", RL(1, 3)}, {"00100100", RL(3, 2)},
    {"00100111", RL(10, 1)}, {"00100011", RL(11, 1)}, {"00100010", RL(12, 1)},
    {"00100000", RL(13, 1)}, {"0000001010", RL(0, 7)}, {"0000001100", RL(1, 4)},
    {"0000001011", RL(2, 3)}, {"0000001111", RL(4, 2)}, {"0000001001", RL(5, 2)},
    {"0000001110", RL(14, 1)}, {"0000001101", RL(15, 1)}, {"0000001000", RL(16, 1)},
    {"000000011101", RL(0, 8)}, {"000000011000", RL(0, 9)}, {"000000010011", RL(0, 10)},
    {"000000010000", RL(0, 11)}, {"000000011011", RL(1, 5)}, {"000000010100", RL(2, 4)},
    {"0000000011010", RL(0, 12)}, {"0000000011001", RL(0, 13)}, {"0000000011000", RL(0, 14)},
    {"0000000010111", RL(0, 15)}, DCT_LONG_CODES, {NULL, 0}};

/* B.15 (intra_vlc_format 1) */
static const Vlc dct_one_codes[] = {
    {"0110", DCT_EOB}, {"10", RL(0, 1)}, {"010", RL(1, 1)}, {"110", RL(0, 2)}, {"00101", RL(2, 1)},
    {"0111", RL(0, 3)}, {"00111", RL(3, 1)}, {"000110", RL(4, 1)}, {"00110", RL(1, 2)},
    {"000111", RL(5, 1)}, {"0000110", RL(6, 1)}, {"0000100", RL(7, 1)}, {"11100", RL(0, 4)},
    {"0000111", RL(2, 2)}, {"0000101", RL(8, 1)}, {"1111000", RL(9, 1)}, {"000001", DCT_ESCAPE},
    {"11101", RL(0, 5)}, {"000101", RL(0, 6)}, {"1111001", RL(1, 3)}, {"00100110", RL(3, 2)},
    {"1111010", RL(10, 1)}, {"00100001", RL(11, 1)}, {"00100101", RL(12, 1)},
    {"00100100", RL(13, 1)}, {"000100", RL(0, 7)}, {"00100111", RL(1, 4)},
    {"11111100", RL(2, 3)}, {"11111101", RL(4, 2)}, {"000000100", RL(5, 2)},
    {"000000101", RL(14, 1)}, {"000000111", RL(15, 1)}, {"0000001101", RL(16, 1)},
    {"1111011", RL(0, 8)}, {"1111100", RL(0, 9)}, {"00100011", RL(0, 10)}, {"00100010", RL(0, 11)},
    {"00100000", RL(1, 5)}, {"0000001100", RL(2, 4)}, {"11111010", RL(0, 12)},
    {"11111011", RL(0, 13)}, {"11111110", RL(0, 14)}, {"11111111", RL(0, 15)}, DCT_LONG_CODES,
    {NULL, 0}};

static VlcTable mba_table, mb_i_table, mb_p_table, mb_b_table, cbp_table, motion_table;
static VlcTable dc_luma_table, dc_chroma_table;
/* The DCT coefficients' two tables (B.14, B.15), each in two steps: a code of 8 bits or fewer by the next 8 bits, and
   the longer ones, which all begin with six zeros, by the next 16 (so its first 1024 entries are all there is of a
   table of 65536). 5 KB a table: one of 256 KB is looked up all over, by the bits after each short code, and a small
   CPU's cache does not hold it. */
static uint32_t dct_short[2][256];
static uint32_t dct_long[2][1024];

static void build_table(VlcTable *table, const Vlc *codes, int bits) {
    int i;

    table->bits = bits;
    table->lookup = calloc((size_t)1 << bits, sizeof(uint32_t));
    if (table->lookup == NULL) {
        PORT_FATAL("movie: no memory for the decoder's tables");
    }
    for (i = 0; codes[i].code != NULL; i++) {
        int length = (int)strlen(codes[i].code);
        uint32_t prefix = 0;
        uint32_t fill;
        int j;

        for (j = 0; j < length; j++) {
            prefix = prefix << 1 | (uint32_t)(codes[i].code[j] - '0');
        }
        for (fill = 0; fill < (1u << (bits - length)); fill++) {
            uint32_t *entry = &table->lookup[prefix << (bits - length) | fill];

            if (*entry != 0) {
                PORT_FATAL("movie: the code %s is a prefix of another", codes[i].code);
            }
            *entry = (uint32_t)length << 24 | (uint32_t)codes[i].value;
        }
    }
}

static void build_dct_table(int which, const Vlc *codes) {
    VlcTable whole;
    uint32_t i;

    build_table(&whole, codes, 16);
    for (i = 0; i < 256; i++) {
        uint32_t entry = whole.lookup[i << 8];

        if (i >= 4 && (entry >> 24) > 8) {
            PORT_FATAL("movie: a DCT code of over 8 bits that does not begin with six zeros");
        }
        dct_short[which][i] = (entry >> 24) <= 8 ? entry : 0;
    }
    memcpy(dct_long[which], whole.lookup, sizeof(dct_long[which]));
    free(whole.lookup);
}

static void build_tables(void) {
    static int built;

    if (built) {
        return;
    }
    built = 1;
    build_table(&mba_table, mba_codes, 11);
    build_table(&mb_i_table, mb_type_i, 2);
    build_table(&mb_p_table, mb_type_p, 6);
    build_table(&mb_b_table, mb_type_b, 6);
    build_table(&cbp_table, cbp_codes, 9);
    build_table(&motion_table, motion_codes, 10);
    build_table(&dc_luma_table, dc_luma_codes, 9);
    build_table(&dc_chroma_table, dc_chroma_codes, 10);
    build_dct_table(0, dct_zero_codes);
    build_dct_table(1, dct_one_codes);
}

/* ---- Tables of the standard ----------------------------------------------------------------- */
/* 7.3 the zigzag and alternate scans: scan position -> raster index */
static const uint8_t zigzag_scan[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
static const uint8_t alternate_scan[64] = {
    0,  8,  16, 24, 1,  9,  2,  10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3,  11,
    4,  12, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5,  13, 6,  14, 21, 29, 36, 44,
    52, 60, 37, 45, 53, 61, 22, 30, 7,  15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63};
/* 6.3.11 the default intra matrix, in raster order */
static const uint8_t default_intra_matrix[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34,
    34, 38, 22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32,
    35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};
/* 7.4.2.2 quantiser_scale for q_scale_type 1 */
static const uint8_t non_linear_scale[32] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 18, 20,  22,
    24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};

/* The inverse DCT's basis: c(u)/2 * cos((2x+1)u pi/16), c(0) = 1/sqrt(2), times 8192 and rounded
   (row u, column x). */
static const int32_t idct_basis[8][8] = {
    {2896, 2896, 2896, 2896, 2896, 2896, 2896, 2896},
    {4017, 3406, 2276, 799, -799, -2276, -3406, -4017},
    {3784, 1567, -1567, -3784, -3784, -1567, 1567, 3784},
    {3406, -799, -4017, -2276, 2276, 4017, 799, -3406},
    {2896, -2896, -2896, 2896, 2896, -2896, -2896, 2896},
    {2276, -4017, 799, 3406, -3406, -799, 4017, -2276},
    {1567, -3784, 3784, -1567, -1567, 3784, -3784, 1567},
    {799, -2276, 3406, -4017, 4017, -3406, 2276, -799},
};

/* ---- The bit reader --------------------------------------------------------------------------- */
/* The stream's own, a byte at a time from the quadwords DMA channel 4 gives: the headers, and a picture's slices as
   they are gathered (mpeg2_decode_picture). */
static void fill(Mpeg2Decoder *d, int n) {
    while (d->bits < n) {
        if (d->qword_pos == 16) {
            d->read_qword(d->read_ctx, d->qword);
            d->qword_pos = 0;
        }
        d->cache |= (uint64_t)d->qword[d->qword_pos++] << (56 - d->bits);
        d->bits += 8;
    }
}

/* the next n bits (1 to 32), not used */
static uint32_t peek(Mpeg2Decoder *d, int n) {
    fill(d, n);
    return (uint32_t)(d->cache >> (64 - n));
}

static void skip(Mpeg2Decoder *d, int n) {
    if (n == 0) {
        return;
    }
    fill(d, n);
    d->cache <<= n;
    d->bits -= n;
}

static uint32_t get(Mpeg2Decoder *d, int n) {
    uint32_t value;

    if (n == 0) {
        return 0;
    }
    value = peek(d, n);
    d->cache <<= n;
    d->bits -= n;
    return value;
}

/* 5.2.3 next_start_code: to a byte boundary, then over the zero bytes before the next 00 00 01. */
static void next_start_code(Mpeg2Decoder *d) {
    skip(d, d->bits & 7);
    while (peek(d, 24) != 1) {
        skip(d, 8);
    }
}

int mpeg2_unused_bits(const Mpeg2Decoder *d) {
    return d->bits + (16 - d->qword_pos) * 8;
}

/* A slice's: its bytes are in memory by then, with SLICE_PAD zero bytes after them (a slice that reads past its end
   reads zeros, which are no code of any table: it ends there). */
#define SLICE_PAD 64
#define SLICE_MAX (512 * 1024) /* (a slice's bytes kept: a row of the biggest picture is a tenth of this) */
#define SLICES_MAX 4096        /* (a picture's slices kept) */

typedef struct {
    const uint8_t *data;
    uint32_t pos; /* in bits */
} Bits;

/* The next 32 bits from the reader's place, of which the first 25 at least are the stream's. */
static inline uint32_t bits_window(const Bits *b) {
    const uint8_t *p = b->data + (b->pos >> 3);
    uint32_t word = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];

    return word << (b->pos & 7);
}

/* the next n bits (1 to 25), not used */
static inline uint32_t bits_peek(const Bits *b, int n) {
    return bits_window(b) >> (32 - n);
}

static inline uint32_t bits_get(Bits *b, int n) {
    uint32_t value;

    if (n == 0) {
        return 0;
    }
    value = bits_peek(b, n);
    b->pos += (uint32_t)n;
    return value;
}

/* A code of the table; -1 where none starts. */
static inline int bits_vlc(Bits *b, const VlcTable *table) {
    uint32_t entry = table->lookup[bits_peek(b, table->bits)];

    if (entry == 0) {
        return -1;
    }
    b->pos += entry >> 24;
    return (int)(entry & 0xFFFFFF);
}

/* ---- Set-up -------------------------------------------------------------------------------- */
void mpeg2_init(Mpeg2Decoder *d, Mpeg2ReadQword read_qword, void *ctx) {
    int i;

    build_tables();
    memset(d, 0, sizeof(*d));
    d->read_qword = read_qword;
    d->read_ctx = ctx;
    for (i = 0; i < 3; i++) {
        d->frames[i] = calloc(1, sizeof(Mpeg2Frame));
        if (d->frames[i] == NULL) {
            PORT_FATAL("movie: no memory for the decoder's pictures");
        }
    }
    mpeg2_reset(d);
}

void mpeg2_free(Mpeg2Decoder *d) {
    int i;

    for (i = 0; i < 3; i++) {
        free(d->frames[i]);
        d->frames[i] = NULL;
    }
    free(d->picture);
    free(d->slices);
    d->picture = NULL;
    d->slices = NULL;
    d->picture_size = d->picture_used = 0;
    d->slices_size = d->slice_count = 0;
}

void mpeg2_reset(Mpeg2Decoder *d) {
    d->cache = 0;
    d->bits = 0;
    d->qword_pos = 16;
    d->have_sequence = 0;
    d->forward = -1;
    d->backward = -1;
    d->current = 0;
}

/* ---- Headers (6.2) --------------------------------------------------------------------------- */
static void read_matrix(Mpeg2Decoder *d, uint8_t *matrix) {
    int i;

    for (i = 0; i < 64; i++) {
        matrix[zigzag_scan[i]] = (uint8_t)get(d, 8);
    }
}

static void sequence_header(Mpeg2Decoder *d) {
    int i;

    d->width = (int)get(d, 12);
    d->height = (int)get(d, 12);
    skip(d, 4 + 4);       /* aspect_ratio_information, frame_rate_code */
    skip(d, 18 + 1 + 10); /* bit_rate_value, marker_bit, vbv_buffer_size_value */
    skip(d, 1);           /* constrained_parameters_flag */
    if (get(d, 1)) {
        read_matrix(d, d->intra_matrix);
    } else {
        memcpy(d->intra_matrix, default_intra_matrix, 64);
    }
    if (get(d, 1)) {
        read_matrix(d, d->non_intra_matrix);
    } else {
        for (i = 0; i < 64; i++) {
            d->non_intra_matrix[i] = 16;
        }
    }
    if (d->width > MPEG2_MAX_WIDTH || d->height > MPEG2_MAX_HEIGHT || d->width <= 0 || d->height <= 0) {
        PORT_FATAL("movie: a %dx%d picture is too big for the decoder", d->width, d->height);
    }
    d->mb_width = (d->width + 15) / 16;
    d->mb_height = (d->height + 15) / 16;
    d->have_sequence = 1;
}

static void extension(Mpeg2Decoder *d) {
    int id = (int)get(d, 4);

    switch (id) {
    case 1: /* sequence extension */
        skip(d, 8);
        if (!get(d, 1)) {
            PORT_FATAL("movie: an interlaced sequence (the decoder has frame pictures only)");
        }
        if (get(d, 2) != 1) {
            PORT_FATAL("movie: not 4:2:0");
        }
        break;
    case 3: /* quant matrix extension */
        if (get(d, 1)) {
            read_matrix(d, d->intra_matrix);
        }
        if (get(d, 1)) {
            read_matrix(d, d->non_intra_matrix);
        }
        break;
    case 8: /* picture coding extension */
        d->f_code[0][0] = (int)get(d, 4);
        d->f_code[0][1] = (int)get(d, 4);
        d->f_code[1][0] = (int)get(d, 4);
        d->f_code[1][1] = (int)get(d, 4);
        d->intra_dc_precision = (int)get(d, 2);
        d->picture_structure = (int)get(d, 2);
        skip(d, 1); /* top_field_first */
        d->frame_pred_frame_dct = (int)get(d, 1);
        d->concealment_vectors = (int)get(d, 1);
        d->q_scale_type = (int)get(d, 1);
        d->intra_vlc_format = (int)get(d, 1);
        d->alternate_scan = (int)get(d, 1);
        if (d->picture_structure != 3 || !d->frame_pred_frame_dct) {
            PORT_FATAL("movie: field pictures or field prediction (picture_structure %d, frame_pred_frame_dct %d)",
                       d->picture_structure, d->frame_pred_frame_dct);
        }
        break;
    default: /* the display extensions and the rest: nothing the picture needs */
        break;
    }
}

static void picture_header(Mpeg2Decoder *d) {
    skip(d, 10); /* temporal_reference */
    d->type = (int)get(d, 3);
    skip(d, 16); /* vbv_delay */
    if (d->type == MPEG2_P || d->type == MPEG2_B) {
        skip(d, 4); /* full_pel_forward_vector, forward_f_code: 7 in MPEG-2 */
    }
    if (d->type == MPEG2_B) {
        skip(d, 4);
    }
    while (get(d, 1)) { /* extra_bit_picture, extra_information_picture */
        skip(d, 8);
    }
    /* an MPEG-1 picture keeps these; MPEG-2's picture coding extension sets them */
    d->picture_structure = 3;
    d->frame_pred_frame_dct = 1;
}

int mpeg2_next_picture(Mpeg2Decoder *d) {
    int in_picture = 0;

    for (;;) {
        uint32_t code;

        next_start_code(d);
        code = peek(d, 32) & 0xFF;
        if (in_picture && code >= 0x01 && code <= 0xAF) {
            return d->type; /* the first slice: left for mpeg2_decode_picture */
        }
        skip(d, 32);
        switch (code) {
        case 0x00:
            picture_header(d);
            in_picture = d->have_sequence && d->type >= MPEG2_I && d->type <= MPEG2_B;
            break;
        case 0xB3:
            sequence_header(d);
            break;
        case 0xB5:
            extension(d);
            break;
        case 0xB7:
            return 0;
        default: /* group of pictures, user data, a slice of a picture skipped */
            break;
        }
    }
}

/* ---- Blocks (7.2 to 7.5) ------------------------------------------------------------------ */
/* What a slice keeps as it goes: a picture's slices are decoded each on its own, on several threads where the host
   gives them (mpeg2_set_runner). */
typedef struct {
    const Mpeg2Decoder *d;
    Bits bits;
    int scale_code; /* quantiser_scale_code: d->quant's row */
    int dc_pred[3];
    int pmv[2][2]; /* [s forward/backward][t x/y] (a frame prediction's second vector is its first) */
    int last_mb_flags;
    int16_t blocks[6][64]; /* a macroblock's coefficients */
    int rows[6];           /* and for each block, a bit for each row that may have one */
} Slice;

/* The inverse DCT of a block of coefficients, rounded to integers (7.5): each sample is the sum of its 64 products
   with the basis, rounded once after the rows (to 1/8192ths times 8) and once after the columns. This is the plain
   form, 64-bit in the columns, which holds for any 16-bit coefficients. */
static void idct_any(const int16_t *block, int16_t *out) {
    int32_t rows[64];
    int nonzero_rows = 0;
    int u, v, x, y;

    for (y = 0; y < 8; y++) {
        const int16_t *in = block + y * 8;
        int32_t *row = rows + y * 8;

        if ((in[0] | in[1] | in[2] | in[3] | in[4] | in[5] | in[6] | in[7]) == 0) {
            continue;
        }
        nonzero_rows |= 1 << y;
        for (x = 0; x < 8; x++) {
            int32_t sum = 0;

            for (u = 0; u < 8; u++) {
                sum += in[u] * idct_basis[u][x];
            }
            row[x] = (sum + (1 << 9)) >> 10;
        }
    }
    for (x = 0; x < 8; x++) {
        for (y = 0; y < 8; y++) {
            int64_t sum = 0;

            for (v = 0; v < 8; v++) {
                if (nonzero_rows & (1 << v)) {
                    sum += (int64_t)rows[v * 8 + x] * idct_basis[v][y];
                }
            }
            out[y * 8 + x] = (int16_t)((sum + (1 << 15)) >> 16);
        }
    }
}

/* The basis's eight numbers: row 0 and 4 are C4 with signs, 2 and 6 are C2 and C6, the odd rows C1 C3 C5 C7. A row
   of the basis read backwards is itself (even rows) or its negative (odd rows), so a sample and its mirror are the
   even rows' sum plus and minus the odd rows': the same sums as idct_any's, in 22 multiplies for 64. */
#define C1 4017
#define C2 3784
#define C3 3406
#define C4 2896
#define C5 2276
#define C6 1567
#define C7 799

/* The same samples as idct_any gives, for coefficients within -2048 to 2047 (all but a first one of a damaged
   stream): the rows' sums are then under 2^26 and the columns' under 2^30, so 32 bits hold them. `rows_coded` has a
   bit for each row of the block that may have a coefficient. */
static void idct(const int16_t *block, int rows_coded, int16_t *out) {
    int32_t rows[64];
    int x, y;

    if (block[0] < -2048 || block[0] > 2047) {
        idct_any(block, out);
        return;
    }
    for (y = 0; y < 8; y++) {
        const int16_t *in = block + y * 8;
        int32_t *row = rows + y * 8;

        if (!(rows_coded & (1 << y))) {
            row[0] = row[1] = row[2] = row[3] = row[4] = row[5] = row[6] = row[7] = 0;
        } else if ((in[1] | in[2] | in[3] | in[4] | in[5] | in[6] | in[7]) == 0) {
            row[0] = row[1] = row[2] = row[3] = row[4] = row[5] = row[6] = row[7] = (in[0] * C4 + (1 << 9)) >> 10;
        } else {
            int32_t a0 = C4 * (in[0] + in[4]), a1 = C4 * (in[0] - in[4]);
            int32_t b0 = C2 * in[2] + C6 * in[6], b1 = C6 * in[2] - C2 * in[6];
            int32_t e0 = a0 + b0 + (1 << 9), e1 = a1 + b1 + (1 << 9), e2 = a1 - b1 + (1 << 9), e3 = a0 - b0 + (1 << 9);
            int32_t o0 = C1 * in[1] + C3 * in[3] + C5 * in[5] + C7 * in[7];
            int32_t o1 = C3 * in[1] - C7 * in[3] - C1 * in[5] - C5 * in[7];
            int32_t o2 = C5 * in[1] - C1 * in[3] + C7 * in[5] + C3 * in[7];
            int32_t o3 = C7 * in[1] - C5 * in[3] + C3 * in[5] - C1 * in[7];

            row[0] = (e0 + o0) >> 10;
            row[7] = (e0 - o0) >> 10;
            row[1] = (e1 + o1) >> 10;
            row[6] = (e1 - o1) >> 10;
            row[2] = (e2 + o2) >> 10;
            row[5] = (e2 - o2) >> 10;
            row[3] = (e3 + o3) >> 10;
            row[4] = (e3 - o3) >> 10;
        }
    }
    if ((rows_coded & 0xFE) == 0) {
        /* the first row alone: a column is one number */
        for (x = 0; x < 8; x++) {
            int16_t value = (int16_t)((rows[x] * C4 + (1 << 15)) >> 16);

            for (y = 0; y < 8; y++) {
                out[y * 8 + x] = value;
            }
        }
        return;
    }
    for (x = 0; x < 8; x++) {
        const int32_t *in = rows + x;
        int32_t a0 = C4 * (in[0] + in[32]), a1 = C4 * (in[0] - in[32]);
        int32_t b0 = C2 * in[16] + C6 * in[48], b1 = C6 * in[16] - C2 * in[48];
        int32_t e0 = a0 + b0 + (1 << 15), e1 = a1 + b1 + (1 << 15), e2 = a1 - b1 + (1 << 15), e3 = a0 - b0 + (1 << 15);
        int32_t o0 = C1 * in[8] + C3 * in[24] + C5 * in[40] + C7 * in[56];
        int32_t o1 = C3 * in[8] - C7 * in[24] - C1 * in[40] - C5 * in[56];
        int32_t o2 = C5 * in[8] - C1 * in[24] + C7 * in[40] + C3 * in[56];
        int32_t o3 = C7 * in[8] - C5 * in[24] + C3 * in[40] - C1 * in[56];

        out[x] = (int16_t)((e0 + o0) >> 16);
        out[56 + x] = (int16_t)((e0 - o0) >> 16);
        out[8 + x] = (int16_t)((e1 + o1) >> 16);
        out[48 + x] = (int16_t)((e1 - o1) >> 16);
        out[16 + x] = (int16_t)((e2 + o2) >> 16);
        out[40 + x] = (int16_t)((e2 - o2) >> 16);
        out[24 + x] = (int16_t)((e3 + o3) >> 16);
        out[32 + x] = (int16_t)((e3 - o3) >> 16);
    }
}

/* Reads and inverse-quantises one block's coefficients into `block` (7.2 to 7.4); 0 on a bad code. `rows_coded`
   gets a bit for each row of the block a coefficient was written in. */
static int decode_block(Slice *s, int intra, int component, int16_t *block, int *rows_coded) {
    const Mpeg2Decoder *d = s->d;
    int which = (intra && d->intra_vlc_format) ? 1 : 0;
    const uint32_t *short_codes = dct_short[which], *long_codes = dct_long[which];
    const uint16_t *quant = d->quant[intra ? 0 : 1][s->scale_code]; /* by scan position: the matrix times the scale */
    const uint8_t *scan = d->alternate_scan ? alternate_scan : zigzag_scan;
    Bits bits = s->bits;
    int rows = 0;
    int sum = 0;
    int i = 0;

    memset(block, 0, 64 * sizeof(int16_t));
    if (intra) {
        int size = bits_vlc(&bits, component == 0 ? &dc_luma_table : &dc_chroma_table);
        int diff = 0;

        if (size < 0) {
            return 0;
        }
        if (size > 0) {
            diff = (int)bits_get(&bits, size);
            if (diff < (1 << (size - 1))) {
                diff -= (1 << size) - 1;
            }
        }
        s->dc_pred[component] += diff;
        block[0] = (int16_t)(s->dc_pred[component] << (3 - d->intra_dc_precision));
        sum = block[0];
        rows = 1;
        i = 1;
    } else if (bits_peek(&bits, 1)) {
        /* the first coefficient's code "1s": run 0, level 1 (not held to 12 bits, as the others are) */
        int value = (3 * quant[0]) >> 5;

        if (bits_peek(&bits, 2) & 1) {
            value = -value;
        }
        bits.pos += 2;
        block[scan[0]] = (int16_t)value;
        sum = value;
        rows = 1 << (scan[0] >> 3);
        i = 1;
    }
    for (;;) {
        uint32_t window = bits_window(&bits);
        uint32_t index = window >> 16;
        uint32_t entry = index < 1024 ? long_codes[index] : short_codes[index >> 8];
        uint32_t length = entry >> 24;
        uint32_t code = entry & 0xFFFF;
        int run, level, value, position, negative;

        if (entry == 0) {
            return 0;
        }
        bits.pos += length;
        if (code >= DCT_ESCAPE) {
            if (code == DCT_EOB) {
                break;
            }
            window = bits_window(&bits);
            bits.pos += 18;
            run = (int)(window >> 26);
            level = (int)((window >> 14) & 0xFFF);
            negative = level & 0x800;
            if (negative) {
                level = 0x1000 - level;
            }
            if (level == 0 || level == 2048) {
                return 0;
            }
        } else {
            run = (int)(code & 0xFF);
            level = (int)(code >> 8);
            negative = (int)((window << length) >> 31); /* the sign's bit follows the code */
            bits.pos += 1;
        }
        i += run;
        if (i > 63) {
            return 0;
        }
        position = scan[i];
        /* (a division by 32 towards zero, as the standard's: the size divided, then the sign) */
        value = ((intra ? 2 * level : 2 * level + 1) * quant[i]) >> 5;
        if (negative) {
            value = value > 2048 ? -2048 : -value;
        } else if (value > 2047) {
            value = 2047;
        }
        block[position] = (int16_t)value;
        sum += value;
        rows |= 1 << (position >> 3);
        i++;
    }
    /* 7.4.4 mismatch control */
    if ((sum & 1) == 0) {
        block[63] ^= 1;
        rows |= 0x80;
    }
    s->bits = bits;
    *rows_coded = rows;
    return 1;
}

/* ---- Samples -------------------------------------------------------------------------------- */
/* A block's 64 samples written: an intra block's are the inverse DCT's, held to 0..255. */
static void put_block(uint8_t *dest, int stride, const int16_t *samples) {
    int j;

    for (j = 0; j < 8; j++, dest += stride, samples += 8) {
#ifdef MPEG2_NEON
        vst1_u8(dest, vqmovun_s16(vld1q_s16(samples)));
#else
        int i;

        for (i = 0; i < 8; i++) {
            int value = samples[i];

            dest[i] = (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
        }
#endif
    }
}

/* A predicted block's: the inverse DCT's samples, held to -256..255, added to the prediction there. */
static void add_block(uint8_t *dest, int stride, const int16_t *samples) {
    int j;

    for (j = 0; j < 8; j++, dest += stride, samples += 8) {
#ifdef MPEG2_NEON
        int16x8_t r = vmaxq_s16(vminq_s16(vld1q_s16(samples), vdupq_n_s16(255)), vdupq_n_s16(-256));

        vst1_u8(dest, vqmovun_s16(vaddq_s16(r, vreinterpretq_s16_u16(vmovl_u8(vld1_u8(dest))))));
#else
        int i;

        for (i = 0; i < 8; i++) {
            int r = samples[i];
            int value = dest[i] + (r < -256 ? -256 : r > 255 ? 255 : r);

            dest[i] = (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
        }
#endif
    }
}

/* (a block whose inverse DCT is one number: its first coefficient alone, which most blocks of a quiet picture are) */
static void put_flat(uint8_t *dest, int stride, int value) {
    int j;

    value = value < 0 ? 0 : value > 255 ? 255 : value;
    for (j = 0; j < 8; j++, dest += stride) {
        memset(dest, value, 8);
    }
}

static void add_flat(uint8_t *dest, int stride, int r) {
    int j;

    r = r < -256 ? -256 : r > 255 ? 255 : r;
    if (r == 0) {
        return;
    }
    for (j = 0; j < 8; j++, dest += stride) {
#ifdef MPEG2_NEON
        vst1_u8(dest, vqmovun_s16(vaddq_s16(vdupq_n_s16((int16_t)r), vreinterpretq_s16_u16(vmovl_u8(vld1_u8(dest))))));
#else
        int i;

        for (i = 0; i < 8; i++) {
            int value = dest[i] + r;

            dest[i] = (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
        }
#endif
    }
}

/* ---- Motion compensation (7.6) ------------------------------------------------------------- */
/* One prediction of a size x size block (16 or 8) at (x, y) of a plane, with a vector in half samples; into `out`,
   or averaged with what is there (the second of a bidirectional prediction). A half sample is the mean of its two or
   four neighbours, rounded up. */
static void predict_block(const uint8_t *plane, int stride, int plane_width, int plane_height, int x, int y,
                          int vector_x, int vector_y, int size, uint8_t *out, int out_stride, int average) {
    int ix = x + (vector_x >> 1);
    int iy = y + (vector_y >> 1);
    int half_x = vector_x & 1;
    int half_y = vector_y & 1;
    const uint8_t *a, *b;
    int i, j;

    /* a vector that points out of the picture is an error in the stream: keep to the picture */
    if (ix < 0) {
        ix = 0;
    } else if (ix > plane_width - size - half_x) {
        ix = plane_width - size - half_x;
    }
    if (iy < 0) {
        iy = 0;
    } else if (iy > plane_height - size - half_y) {
        iy = plane_height - size - half_y;
    }
    a = plane + iy * stride + ix;
    b = a + half_y * stride;
#ifdef MPEG2_NEON
    if (size == 16) {
        for (j = 0; j < 16; j++, a += stride, b += stride, out += out_stride) {
            uint8x16_t value;

            if (half_x && half_y) {
                uint8x16_t a0 = vld1q_u8(a), a1 = vld1q_u8(a + 1), b0 = vld1q_u8(b), b1 = vld1q_u8(b + 1);
                uint16x8_t low = vaddq_u16(vaddl_u8(vget_low_u8(a0), vget_low_u8(a1)),
                                           vaddl_u8(vget_low_u8(b0), vget_low_u8(b1)));
                uint16x8_t high = vaddq_u16(vaddl_u8(vget_high_u8(a0), vget_high_u8(a1)),
                                            vaddl_u8(vget_high_u8(b0), vget_high_u8(b1)));

                value = vcombine_u8(vrshrn_n_u16(low, 2), vrshrn_n_u16(high, 2));
            } else if (half_x) {
                value = vrhaddq_u8(vld1q_u8(a), vld1q_u8(a + 1));
            } else if (half_y) {
                value = vrhaddq_u8(vld1q_u8(a), vld1q_u8(b));
            } else {
                value = vld1q_u8(a);
            }
            if (average) {
                value = vrhaddq_u8(vld1q_u8(out), value);
            }
            vst1q_u8(out, value);
        }
        return;
    }
    if (size == 8) {
        for (j = 0; j < 8; j++, a += stride, b += stride, out += out_stride) {
            uint8x8_t value;

            if (half_x && half_y) {
                value = vrshrn_n_u16(vaddq_u16(vaddl_u8(vld1_u8(a), vld1_u8(a + 1)), vaddl_u8(vld1_u8(b), vld1_u8(b + 1))),
                                     2);
            } else if (half_x) {
                value = vrhadd_u8(vld1_u8(a), vld1_u8(a + 1));
            } else if (half_y) {
                value = vrhadd_u8(vld1_u8(a), vld1_u8(b));
            } else {
                value = vld1_u8(a);
            }
            if (average) {
                value = vrhadd_u8(vld1_u8(out), value);
            }
            vst1_u8(out, value);
        }
        return;
    }
#endif
    for (j = 0; j < size; j++, a += stride, b += stride, out += out_stride) {
        if (half_x && half_y) {
            for (i = 0; i < size; i++) {
                int value = (a[i] + a[i + 1] + b[i] + b[i + 1] + 2) >> 2;

                out[i] = (uint8_t)(average ? (out[i] + value + 1) >> 1 : value);
            }
        } else if (half_x) {
            for (i = 0; i < size; i++) {
                int value = (a[i] + a[i + 1] + 1) >> 1;

                out[i] = (uint8_t)(average ? (out[i] + value + 1) >> 1 : value);
            }
        } else if (half_y) {
            for (i = 0; i < size; i++) {
                int value = (a[i] + b[i] + 1) >> 1;

                out[i] = (uint8_t)(average ? (out[i] + value + 1) >> 1 : value);
            }
        } else if (average) {
            for (i = 0; i < size; i++) {
                out[i] = (uint8_t)((out[i] + a[i] + 1) >> 1);
            }
        } else {
            memcpy(out, a, (size_t)size);
        }
    }
}

/* A macroblock's prediction from one reference picture, luma and both chroma blocks, into the three places given
   (rows of 16 and of 8 samples, `stride` and half of it apart). */
static void predict_macroblock(const Mpeg2Decoder *d, const Mpeg2Frame *ref, int mb_x, int mb_y, const int *vector,
                               uint8_t *luma, uint8_t *cb, uint8_t *cr, int stride, int average) {
    int width = d->mb_width * 16;
    int height = d->mb_height * 16;
    /* 7.6.3.7: the chroma vector is half the luma one, truncated toward zero */
    int chroma_x = vector[0] / 2;
    int chroma_y = vector[1] / 2;

    predict_block(ref->y, width, width, height, mb_x * 16, mb_y * 16, vector[0], vector[1], 16, luma, stride, average);
    predict_block(ref->cb, width / 2, width / 2, height / 2, mb_x * 8, mb_y * 8, chroma_x, chroma_y, 8, cb, stride / 2,
                  average);
    predict_block(ref->cr, width / 2, width / 2, height / 2, mb_x * 8, mb_y * 8, chroma_x, chroma_y, 8, cr, stride / 2,
                  average);
}

/* 7.6.3.1: one motion vector component, from its prediction */
static int motion_component(Slice *s, int f_code, int prediction) {
    int r_size = f_code - 1;
    int f = 1 << r_size;
    int code = bits_vlc(&s->bits, &motion_table);
    int delta;
    int vector;

    if (code < 0) {
        return prediction;
    }
    if (code != 0 && bits_get(&s->bits, 1)) {
        code = -code;
    }
    if (f == 1 || code == 0) {
        delta = code;
    } else {
        int residual = (int)bits_get(&s->bits, r_size);

        delta = ((code < 0 ? -code : code) - 1) * f + residual + 1;
        if (code < 0) {
            delta = -delta;
        }
    }
    vector = prediction + delta;
    if (vector < -16 * f) {
        vector += 32 * f;
    } else if (vector > 16 * f - 1) {
        vector -= 32 * f;
    }
    return vector;
}

/* A frame prediction's one vector (s: 0 forward, 1 backward). */
static void motion_vector(Slice *s, int direction) {
    int t;

    for (t = 0; t < 2; t++) {
        s->pmv[direction][t] = motion_component(s, s->d->f_code[direction][t], s->pmv[direction][t]);
    }
}

static void reset_dc(Slice *s) {
    s->dc_pred[0] = s->dc_pred[1] = s->dc_pred[2] = 1 << (7 + s->d->intra_dc_precision);
}

/* One block's samples from its coefficients, put (intra) or added to the prediction there. */
static void write_block(const int16_t *block, int rows, int intra, uint8_t *dest, int stride) {
    int16_t samples[64];

    if (rows == 1 && (block[1] | block[2] | block[3] | block[4] | block[5] | block[6] | block[7]) == 0) {
        /* the first coefficient alone: every sample is its two roundings */
        int value = ((((block[0] * C4 + (1 << 9)) >> 10) * C4) + (1 << 15)) >> 16;

        if (intra) {
            put_flat(dest, stride, value);
        } else {
            add_flat(dest, stride, value);
        }
        return;
    }
    idct(block, rows, samples);
    if (intra) {
        put_block(dest, stride, samples);
    } else {
        add_block(dest, stride, samples);
    }
}

/* Writes a macroblock: its prediction (none when intra) plus the blocks coded. 0 when a block's code is bad: the
   blocks before that one are written, that one and those after it are left as they were. */
static int reconstruct(Slice *s, int mb_x, int mb_y, int flags, int pattern) {
    const Mpeg2Decoder *d = s->d;
    Mpeg2Frame *frame = d->frames[d->current];
    int width = d->mb_width * 16;
    uint8_t *luma = frame->y + mb_y * 16 * width + mb_x * 16;
    uint8_t *cb = frame->cb + mb_y * 8 * (width / 2) + mb_x * 8;
    uint8_t *cr = frame->cr + mb_y * 8 * (width / 2) + mb_x * 8;
    const int zero[2] = {0, 0};
    int intra = flags & MB_INTRA;
    int first = -1, second = -1; /* the pictures predicted from */
    int good = 6;                /* the blocks to write: all, or those before a bad one */
    int b;

    for (b = 0; b < 6; b++) {
        if (((pattern >> (5 - b)) & 1) && !decode_block(s, intra, b < 4 ? 0 : b - 3, s->blocks[b], &s->rows[b])) {
            good = b;
            break;
        }
    }
    if (!intra) {
        if (flags & MB_FORWARD || !(flags & MB_BACKWARD)) {
            first = d->type == MPEG2_B ? d->forward : d->backward;
            if (first < 0) {
                first = d->backward >= 0 ? d->backward : d->current;
            }
        }
        if (flags & MB_BACKWARD) {
            second = d->backward >= 0 ? d->backward : d->current;
        }
        if (good < 6 || first == d->current || second == d->current) {
            /* Predicted aside, then copied: a macroblock with a bad block, whose last blocks keep what they had, and
               one predicted from the picture being written (a stream that begins without its reference pictures),
               which is read whole before any of it is written. */
            uint8_t l[256], u[64], v[64];
            int j;

            if (first >= 0) {
                predict_macroblock(d, d->frames[first], mb_x, mb_y, (flags & MB_FORWARD) ? s->pmv[0] : zero, l, u, v, 16,
                                   0);
            }
            if (second >= 0) {
                predict_macroblock(d, d->frames[second], mb_x, mb_y, s->pmv[1], l, u, v, 16, first >= 0);
            }
            for (b = 0; b < good && b < 4; b++) {
                for (j = 0; j < 8; j++) {
                    memcpy(luma + ((b >> 1) * 8 + j) * width + (b & 1) * 8, l + ((b >> 1) * 8 + j) * 16 + (b & 1) * 8, 8);
                }
            }
            for (j = 0; j < 8; j++) {
                if (good > 4) {
                    memcpy(cb + j * (width / 2), u + j * 8, 8);
                }
                if (good > 5) {
                    memcpy(cr + j * (width / 2), v + j * 8, 8);
                }
            }
        } else {
            if (first >= 0) {
                predict_macroblock(d, d->frames[first], mb_x, mb_y, (flags & MB_FORWARD) ? s->pmv[0] : zero, luma, cb,
                                   cr, width, 0);
            }
            if (second >= 0) {
                predict_macroblock(d, d->frames[second], mb_x, mb_y, s->pmv[1], luma, cb, cr, width, first >= 0);
            }
        }
    }
    for (b = 0; b < good; b++) {
        if (!((pattern >> (5 - b)) & 1)) {
            continue;
        }
        if (b < 4) {
            write_block(s->blocks[b], s->rows[b], intra, luma + (b >> 1) * 8 * width + (b & 1) * 8, width);
        } else {
            write_block(s->blocks[b], s->rows[b], intra, b == 4 ? cb : cr, width / 2);
        }
    }
    return good == 6;
}

/* 6.2.4 slice: its macroblocks, to its end. All of them are in the one row (6.1.2: "the first and last macroblock of
   a slice shall be in the same horizontal row"); a slice that goes on past it is cut there, since another thread may
   be writing the next row. */
static void decode_slice(Slice *s, int row) {
    const Mpeg2Decoder *d = s->d;
    const VlcTable *type_table = d->type == MPEG2_I ? &mb_i_table : d->type == MPEG2_P ? &mb_p_table : &mb_b_table;
    int row_end = (row + 1) * d->mb_width;
    int address;
    int first = 1;

    s->scale_code = (int)bits_get(&s->bits, 5);
    if (bits_get(&s->bits, 1)) { /* intra_slice_flag, intra_slice, reserved_bits, then extra_bit_slice */
        s->bits.pos += 8;
        while (bits_get(&s->bits, 1)) {
            s->bits.pos += 8;
        }
    }
    reset_dc(s);
    memset(s->pmv, 0, sizeof(s->pmv));
    address = row * d->mb_width - 1;
    s->last_mb_flags = 0;
    for (;;) {
        int increment = 0;
        int flags, pattern;

        for (;;) {
            int code = bits_vlc(&s->bits, &mba_table);

            if (code < 0) {
                return;
            }
            if (code != MBA_ESCAPE) {
                increment += code;
                break;
            }
            increment += 33;
            if (increment > row_end) {
                return;
            }
        }
        if (!first) {
            /* 7.6.6 skipped macroblocks */
            int skipped;

            for (skipped = 1; skipped < increment; skipped++) {
                int at = address + skipped;

                if (at >= row_end) {
                    return;
                }
                reset_dc(s);
                if (d->type == MPEG2_P) {
                    memset(s->pmv, 0, sizeof(s->pmv));
                    reconstruct(s, at % d->mb_width, at / d->mb_width, MB_FORWARD, 0);
                } else {
                    reconstruct(s, at % d->mb_width, at / d->mb_width, s->last_mb_flags & (MB_FORWARD | MB_BACKWARD),
                                0);
                }
            }
        }
        address += increment;
        first = 0;
        if (address >= row_end) {
            return;
        }
        flags = bits_vlc(&s->bits, type_table);
        if (flags < 0) {
            return;
        }
        if (flags & MB_QUANT) {
            s->scale_code = (int)bits_get(&s->bits, 5);
        }
        if ((flags & MB_FORWARD) || ((flags & MB_INTRA) && d->concealment_vectors)) {
            motion_vector(s, 0);
        }
        if (flags & MB_BACKWARD) {
            motion_vector(s, 1);
        }
        if ((flags & MB_INTRA) && d->concealment_vectors) {
            s->bits.pos += 1; /* marker_bit */
        }
        if (flags & MB_INTRA) {
            pattern = 63;
            if (!d->concealment_vectors) {
                memset(s->pmv, 0, sizeof(s->pmv));
            }
        } else {
            reset_dc(s);
            pattern = 0;
            if (flags & MB_PATTERN) {
                pattern = bits_vlc(&s->bits, &cbp_table);
                if (pattern < 0) {
                    return;
                }
            }
            if (d->type == MPEG2_P && !(flags & MB_FORWARD)) {
                memset(s->pmv, 0, sizeof(s->pmv));
            }
        }
        if (!reconstruct(s, address % d->mb_width, address / d->mb_width, flags, pattern)) {
            return;
        }
        s->last_mb_flags = flags;
        if (bits_peek(&s->bits, 23) == 0) {
            return;
        }
    }
}

/* ---- A picture ------------------------------------------------------------------------------ */
/* One of the picture's slices, from the bytes gathered: on any thread. */
static void slice_job(void *arg, int index) {
    const Mpeg2Decoder *d = arg;
    Slice s;

    s.d = d;
    s.bits.data = d->picture + d->slices[index].offset;
    s.bits.pos = 0;
    decode_slice(&s, d->slices[index].row);
}

void mpeg2_set_runner(Mpeg2Decoder *d, Mpeg2RunJobs run, void *ctx) {
    d->run_jobs = run;
    d->run_ctx = ctx;
}

/* The stream's next byte, at a byte's boundary. */
static int take_byte(Mpeg2Decoder *d) {
    if (d->bits != 0) {
        return (int)get(d, 8);
    }
    if (d->qword_pos == 16) {
        d->read_qword(d->read_ctx, d->qword);
        d->qword_pos = 0;
    }
    return d->qword[d->qword_pos++];
}

static void picture_room(Mpeg2Decoder *d, size_t more) {
    if (d->picture_used + more > d->picture_size) {
        size_t size = d->picture_size ? d->picture_size * 2 : 256 * 1024;
        uint8_t *bytes;

        while (size < d->picture_used + more) {
            size *= 2;
        }
        bytes = realloc(d->picture, size);
        if (bytes == NULL) {
            PORT_FATAL("movie: no memory for a picture's slices");
        }
        d->picture = bytes;
        d->picture_size = size;
    }
}

/* The matrices times each quantiser scale, in the scan's order (decode_block). */
static void scale_matrices(Mpeg2Decoder *d) {
    const uint8_t *scan = d->alternate_scan ? alternate_scan : zigzag_scan;
    int code, i;

    for (code = 0; code < 32; code++) {
        int scale = d->q_scale_type ? non_linear_scale[code] : code * 2;

        for (i = 0; i < 64; i++) {
            d->quant[0][code][i] = (uint16_t)(d->intra_matrix[scan[i]] * scale);
            d->quant[1][code][i] = (uint16_t)(d->non_intra_matrix[scan[i]] * scale);
        }
    }
}

void mpeg2_decode_picture(Mpeg2Decoder *d) {
    uint32_t code;
    int i;

    /* the picture goes into the buffer neither reference is in */
    for (i = 0; i < 3; i++) {
        if (i != d->forward && i != d->backward) {
            d->current = i;
            break;
        }
    }
    /* The picture's slices are gathered first, each to the start code after it, and decoded then: every slice begins
       at a start code and at a row's first macroblocks' predictions, so they can be decoded in any order and at once.
       (No start code is found inside a slice: the standard keeps 23 zero bits out of one.) */
    d->picture_used = 0;
    d->slice_count = 0;
    next_start_code(d);
    code = peek(d, 32) & 0xFF;
    if (code >= 0x01 && code <= 0xAF) {
        skip(d, 32);
        for (;;) {
            int kept = (int)code <= d->mb_height && d->slice_count < SLICES_MAX;
            size_t start = d->picture_used;
            int zeros = 0;

            for (;;) {
                int byte = take_byte(d);

                if (byte == 1 && zeros >= 2) {
                    break;
                }
                zeros = byte == 0 ? zeros + 1 : 0;
                if (kept && d->picture_used - start < SLICE_MAX) {
                    picture_room(d, 1);
                    d->picture[d->picture_used++] = (uint8_t)byte;
                }
            }
            if (kept) {
                if (d->slice_count == d->slices_size) {
                    int size = d->slices_size ? d->slices_size * 2 : 64;
                    Mpeg2Slice *slices = realloc(d->slices, (size_t)size * sizeof(*slices));

                    if (slices == NULL) {
                        PORT_FATAL("movie: no memory for a picture's slices");
                    }
                    d->slices = slices;
                    d->slices_size = size;
                }
                picture_room(d, SLICE_PAD);
                memset(d->picture + d->picture_used, 0, SLICE_PAD);
                d->picture_used += SLICE_PAD;
                d->slices[d->slice_count].offset = (uint32_t)start;
                d->slices[d->slice_count].row = (int)code - 1;
                d->slice_count++;
            }
            code = (uint32_t)take_byte(d);
            if (code < 0x01 || code > 0xAF) {
                /* not a slice's: the picture's end. The start code is left in the stream, as it was peeked */
                d->cache = (d->cache >> 32) | (uint64_t)(0x00000100u | code) << 32;
                d->bits += 32;
                break;
            }
        }
    }
    scale_matrices(d);
    if (d->run_jobs != NULL && d->slice_count > 1) {
        d->run_jobs(d->run_ctx, slice_job, d, d->slice_count);
    } else {
        for (i = 0; i < d->slice_count; i++) {
            slice_job(d, i);
        }
    }
    if (d->type != MPEG2_B) {
        d->forward = d->backward;
        d->backward = d->current;
    }
}
