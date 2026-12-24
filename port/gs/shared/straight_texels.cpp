// A texture's texels straight from the uploads that hold them (straight_texels.h).
#include "straight_texels.h"

#include <algorithm>
#include <cstring>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include "gsn_vram.h"

namespace pcr {

namespace {

uint32_t field(uint64_t v, int at, int count) {
    return uint32_t((v >> at) & ((uint64_t(1) << count) - 1));
}

// ---- Where an upload has a block's pixels -----------------------------------------------------------

// A format an upload is read in: its pages' and its blocks' sizes in pixels, a pixel's bits, and for each block of a
// page (by its place in memory) the pixel of the page it begins with
struct Format {
    uint32_t psm, page_w, page_h, block_w, block_h, bits;
    std::array<uint8_t, 32> x{}, y{};
};

const Format *format_of(uint32_t psm) {
    static const std::array<Format, 6> formats = [] {
        std::array<Format, 6> all = {{{GSN_PSMCT32, 64, 32, 8, 8, 32, {}, {}},
                                      {GSN_PSMCT24, 64, 32, 8, 8, 24, {}, {}},
                                      {GSN_PSMT8, 128, 64, 16, 16, 8, {}, {}},
                                      {GSN_PSMT4, 128, 128, 32, 16, 4, {}, {}},
                                      {GSN_PSMCT16, 64, 64, 16, 8, 16, {}, {}},
                                      {GSN_PSMCT16S, 64, 64, 16, 8, 16, {}, {}}}};
        for (Format &f : all) {
            for (uint32_t y = 0; y < f.page_h; y += f.block_h) {
                for (uint32_t x = 0; x < f.page_w; x += f.block_w) {
                    const uint32_t at = gsn_vram_offset(f.psm, 0, f.page_w / 64, x, y, nullptr) / 256;
                    f.x[at] = uint8_t(x);
                    f.y[at] = uint8_t(y);
                }
            }
        }
        return all;
    }();
    for (const Format &f : formats) {
        if (f.psm == psm) {
            return &f;
        }
    }
    return nullptr;
}

// An upload's rectangle, for blocks to be found in
struct Sent {
    const Format *format = nullptr; // (null: not one to read from)
    const uint8_t *bytes = nullptr;
    uint32_t dbp = 0, stride = 0; // (pages from a row of them to the next)
    uint32_t x0 = 0, y0 = 0, w = 0, h = 0;
    uint32_t pitch = 0;                           // the bytes of a row
    uint32_t last_page = 0, page_x = 0, page_y = 0; // the page looked at last, and where it is

    explicit Sent(const BlockUploads::Upload &u) {
        const Format *f = format_of(field(u.regs.bitbltbuf, 56, 6));
        if (!f || !u.bytes) {
            return;
        }
        dbp = field(u.regs.bitbltbuf, 32, 14);
        stride = field(u.regs.bitbltbuf, 48, 6) * 64 / f->page_w;
        x0 = field(u.regs.trxpos, 32, 11);
        y0 = field(u.regs.trxpos, 48, 11);
        w = field(u.regs.trxreg, 0, 12);
        h = field(u.regs.trxreg, 32, 12);
        if (w == 0 || h == 0 || x0 + w > 2048 || y0 + h > 2048 || (f->bits == 4 && ((x0 | w) & 1) != 0)) {
            return;
        }
        // (each of its pixels at a place of its own: within the buffer's width and the GS's 512 pages, or in one page)
        const bool one_page = x0 + w <= f->page_w && y0 + h <= f->page_h;
        if (!one_page && (stride == 0 || x0 + w > stride * f->page_w || ((y0 + h - 1) / f->page_h + 1) * stride > 512)) {
            return;
        }
        pitch = w * f->bits / 8;
        if (u.bytes->size() < size_t(pitch) * h) {
            return;
        }
        bytes = u.bytes->data();
        format = f;
    }

    // The byte its first pixel in the block is at, the block's first `across` by `down` pixels being all in it; null:
    // they are not
    const uint8_t *find(uint32_t block, uint32_t across, uint32_t down) {
        const uint32_t from = (block - dbp) & 16383, page = from / 32;
        if (page != last_page) {
            if (stride == 0) {
                return nullptr;
            }
            last_page = page;
            page_x = page % stride;
            page_y = page / stride;
        }
        const uint32_t x = page_x * format->page_w + format->x[from % 32], y = page_y * format->page_h + format->y[from % 32];
        if (x < x0 || y < y0 || x + across > x0 + w || y + down > y0 + h) {
            return nullptr;
        }
        return bytes + size_t(y - y0) * pitch + (x - x0) * format->bits / 8;
    }
};

// ---- Rows of texels --------------------------------------------------------------------------------
// Into memory that may be a chip's: not cached, written in order, 64 bytes at a time, as a few large writes cost it what
// as many small ones do. `ahead`: how far on from what is read now to ask for what is read soon

#ifdef __ARM_NEON
// The bytes of a and then b in turn (zip), or those at even places and those at odd ones (apart), by bytes or by twos.
// (GCC makes each of the two halves with an instruction of its own, which has made both)
#ifdef __arm__
#define KF4_BOTH_HALVES(name, op)                                                      \
    inline uint8x16x2_t name(uint8x16_t a, uint8x16_t b) {                              \
        asm(op " %q0, %q1" : "+w"(a), "+w"(b));                                         \
        return {{a, b}};                                                                \
    }
KF4_BOTH_HALVES(zip_8, "vzip.8")
KF4_BOTH_HALVES(zip_16, "vzip.16")
KF4_BOTH_HALVES(apart_8, "vuzp.8")
KF4_BOTH_HALVES(apart_16, "vuzp.16")
#undef KF4_BOTH_HALVES
#else
inline uint8x16x2_t zip_8(uint8x16_t a, uint8x16_t b) {
    return vzipq_u8(a, b);
}
inline uint8x16x2_t zip_16(uint8x16_t a, uint8x16_t b) {
    const uint16x8x2_t r = vzipq_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b));
    return {{vreinterpretq_u8_u16(r.val[0]), vreinterpretq_u8_u16(r.val[1])}};
}
inline uint8x16x2_t apart_8(uint8x16_t a, uint8x16_t b) {
    return vuzpq_u8(a, b);
}
inline uint8x16x2_t apart_16(uint8x16_t a, uint8x16_t b) {
    const uint16x8x2_t r = vuzpq_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b));
    return {{vreinterpretq_u8_u16(r.val[0]), vreinterpretq_u8_u16(r.val[1])}};
}
#endif

inline void store_64(uint8_t *to, const uint8x16x4_t &four) {
#ifdef __arm__
    // (vstmia's registers are to be next to each other: said, as the compiler has the four where it likes)
    register uint8x16_t a asm("q8") = four.val[0];
    register uint8x16_t b asm("q9") = four.val[1];
    register uint8x16_t c asm("q10") = four.val[2];
    register uint8x16_t d asm("q11") = four.val[3];
    asm volatile("vstmia %0, {%q1, %q2, %q3, %q4}" : : "r"(to), "w"(a), "w"(b), "w"(c), "w"(d) : "memory");
#else
    for (int k = 0; k < 4; k++) {
        vst1q_u8(to + k * 16, four.val[k]);
    }
#endif
}
#endif

void put_bytes(uint8_t *to, const uint8_t *from, size_t n, size_t ahead) {
#ifdef __ARM_NEON
    for (; n >= 64; n -= 64, to += 64, from += 64) {
        __builtin_prefetch(from + ahead);
        __builtin_prefetch(from + ahead + 32);
        store_64(to, {{vld1q_u8(from), vld1q_u8(from + 16), vld1q_u8(from + 32), vld1q_u8(from + 48)}});
    }
    for (; n >= 16; n -= 16, to += 16, from += 16) {
        vst1q_u8(to, vld1q_u8(from));
    }
#else
    (void)ahead;
#endif
    if (n) {
        memcpy(to, from, n);
    }
}

// n texels of 4 bits, two to a byte, the low one first
void put_nibbles(uint8_t *to, const uint8_t *from, size_t n, size_t ahead) {
#ifdef __ARM_NEON
    const uint8x16_t low = vdupq_n_u8(15);
    for (; n >= 64; n -= 64, to += 64, from += 32) {
        __builtin_prefetch(from + ahead);
        const uint8x16_t a = vld1q_u8(from), b = vld1q_u8(from + 16);
        const uint8x16x2_t one = zip_8(vandq_u8(a, low), vshrq_n_u8(a, 4));
        const uint8x16x2_t two = zip_8(vandq_u8(b, low), vshrq_n_u8(b, 4));
        store_64(to, {{one.val[0], one.val[1], two.val[0], two.val[1]}});
    }
    for (; n >= 32; n -= 32, to += 32, from += 16) {
        const uint8x16_t a = vld1q_u8(from);
        const uint8x16x2_t one = zip_8(vandq_u8(a, low), vshrq_n_u8(a, 4));
        vst1q_u8(to, one.val[0]);
        vst1q_u8(to + 16, one.val[1]);
    }
#else
    (void)ahead;
#endif
    for (size_t i = 0; i < n; i++) {
        to[i] = uint8_t(from[i / 2] >> (i % 2 * 4) & 15);
    }
}

// n texels of 24 bits: the alpha TEXA's TA0, or with AEM 0 where the colour is black
void put_three(uint8_t *to, const uint8_t *from, size_t n, uint32_t ta0, bool aem, size_t ahead) {
#ifdef __ARM_NEON
    const uint8x16_t alpha = vdupq_n_u8(uint8_t(ta0)), black_too = vdupq_n_u8(aem ? 0 : 0xFF);
    for (; n >= 16; n -= 16, to += 64, from += 48) {
        __builtin_prefetch(from + ahead);
        __builtin_prefetch(from + ahead + 32);
        const uint8x16x3_t c = vld3q_u8(from);
        const uint8x16_t any = vorrq_u8(vorrq_u8(c.val[0], c.val[1]), c.val[2]);
        const uint8x16_t a = vandq_u8(alpha, vorrq_u8(vtstq_u8(any, any), black_too));
        const uint8x16x2_t rg = zip_8(c.val[0], c.val[1]), ba = zip_8(c.val[2], a);
        const uint8x16x2_t one = zip_16(rg.val[0], ba.val[0]), two = zip_16(rg.val[1], ba.val[1]);
        store_64(to, {{one.val[0], one.val[1], two.val[0], two.val[1]}});
    }
#else
    (void)ahead;
#endif
    for (; n > 0; n--, to += 4, from += 3) {
        const uint32_t rgb = from[0] | uint32_t(from[1]) << 8 | uint32_t(from[2]) << 16;
        const uint32_t c = rgb | (aem && rgb == 0 ? 0 : ta0) << 24;
        memcpy(to, &c, 4);
    }
}

// ---- A block of a 32-bit picture read as texels of 8 or 4 bits ----------------------------------------
// A block's four columns, one under the other, are each 64 bytes: two rows of the picture's 8 pixels, two pixels of the
// one and two of the other in turn. Of 8 bits, a column is 4 rows of 16 texels, and byte a of it is the texel whose x
// and y have these bits (0 the lowest):
//   a: bit 0 y1, bit 1 x3, bit 2 x0, bit 3 y0, bit 4 x1, bit 5 x2 (turned over in rows 2 and 3 of an even column, and in
//      rows 0 and 1 of an odd one);
// of 4 bits, 4 rows of 32, and half a of a byte is:
//   a: bit 0 y1, bit 1 x3, bit 2 x4, bit 3 x0, bit 4 y0, bit 5 x1, bit 6 x2 (turned over as well).
// (gsn_vram.c's in_block, which the tests hold this against)

#ifdef __ARM_NEON
// (x2 turned over: the fours of each eight bytes change places)
inline uint8x16_t turned(uint8x16_t v) {
    return vreinterpretq_u8_u32(vrev64q_u32(vreinterpretq_u32_u8(v)));
}
#else
// Each texel's place in a column, by its row and x (the high half of the byte: bit 0 of a 4-bit one)
struct ColumnPlaces {
    uint8_t eight[2][4][16], four[2][4][32];
    ColumnPlaces() {
        for (uint32_t odd = 0; odd < 2; odd++) {
            for (uint32_t y = 0; y < 4; y++) {
                const uint32_t y0 = y & 1, y1 = y >> 1;
                for (uint32_t x = 0; x < 32; x++) {
                    const uint32_t x0 = x & 1, x1 = x >> 1 & 1, x2 = (x >> 2 & 1) ^ y1 ^ odd, x3 = x >> 3 & 1, x4 = x >> 4;
                    if (x < 16) {
                        eight[odd][y][x] = uint8_t(y1 | x3 << 1 | x0 << 2 | y0 << 3 | x1 << 4 | x2 << 5);
                    }
                    four[odd][y][x] = uint8_t(y1 | x3 << 1 | x4 << 2 | x0 << 3 | y0 << 4 | x1 << 5 | x2 << 6);
                }
            }
        }
    }
};
#endif

// at: the block's first pixel in the picture, rows `pitch` bytes apart; next: the block to be read after it
void put_block(const uint8_t *at, uint32_t pitch, bool four, const uint8_t *next, uint32_t next_pitch, uint8_t *to, size_t stride) {
    for (uint32_t c = 0; c < 4; c++, at += pitch * 2, next += next_pitch * 2, to += stride * 4) {
        const uint8_t *below = at + pitch;
#ifdef __ARM_NEON
        __builtin_prefetch(next);
        __builtin_prefetch(next + 31);
        __builtin_prefetch(next + next_pitch);
        __builtin_prefetch(next + next_pitch + 31);
        const uint8x16_t a0 = vld1q_u8(at), a1 = vld1q_u8(at + 16), b0 = vld1q_u8(below), b1 = vld1q_u8(below + 16);
        const uint8x16_t m0 = vcombine_u8(vget_low_u8(a0), vget_low_u8(b0)), m1 = vcombine_u8(vget_high_u8(a0), vget_high_u8(b0));
        const uint8x16_t m2 = vcombine_u8(vget_low_u8(a1), vget_low_u8(b1)), m3 = vcombine_u8(vget_high_u8(a1), vget_high_u8(b1));
        // (each step takes the lowest bit of the place out: its two halves are the two that come of it)
        const uint8x16x2_t u0 = apart_8(m0, m1), u1 = apart_8(m2, m3);
        const uint8x16x2_t v0 = apart_8(u0.val[0], u1.val[0]), v1 = apart_8(u0.val[1], u1.val[1]);
        if (!four) {
            // (v0: rows 0 and 1, v1: rows 2 and 3, each's two the x under 8 and the x from 8)
            const uint8x16x2_t top = apart_16(v0.val[0], v0.val[1]), under = apart_16(v1.val[0], v1.val[1]);
            const bool odd = c & 1;
            vst1q_u8(to, odd ? turned(top.val[0]) : top.val[0]);
            vst1q_u8(to + stride, odd ? turned(top.val[1]) : top.val[1]);
            vst1q_u8(to + stride * 2, odd ? under.val[0] : turned(under.val[0]));
            vst1q_u8(to + stride * 3, odd ? under.val[1] : turned(under.val[1]));
        } else {
            // (v0: the x with bit 3 clear, v1: with it set, each's two by bit 4; a byte's low half is of row 0 or 1, its
            // high half two rows under)
            const uint8x16x2_t left = apart_16(v0.val[0], v1.val[0]), right = apart_16(v0.val[1], v1.val[1]);
            const uint8x16_t low = vdupq_n_u8(15);
            for (uint32_t y = 0; y < 2; y++) {
                uint8x16_t l = vandq_u8(left.val[y], low), r = vandq_u8(right.val[y], low);
                uint8x16_t l2 = vshrq_n_u8(left.val[y], 4), r2 = vshrq_n_u8(right.val[y], 4);
                if (c & 1) {
                    l = turned(l);
                    r = turned(r);
                } else {
                    l2 = turned(l2);
                    r2 = turned(r2);
                }
                vst1q_u8(to + stride * y, l);
                vst1q_u8(to + stride * y + 16, r);
                vst1q_u8(to + stride * (y + 2), l2);
                vst1q_u8(to + stride * (y + 2) + 16, r2);
            }
        }
#else
        static const ColumnPlaces places;
        uint8_t column[64];
        for (uint32_t k = 0; k < 4; k++) {
            memcpy(column + k * 16, at + k * 8, 8);
            memcpy(column + k * 16 + 8, below + k * 8, 8);
        }
        for (uint32_t y = 0; y < 4; y++) {
            for (uint32_t x = 0; x < (four ? 32u : 16u); x++) {
                const uint32_t place = four ? places.four[c & 1][y][x] : places.eight[c & 1][y][x];
                to[stride * y + x] = four ? uint8_t(column[place / 2] >> (place % 2 * 4) & 15) : column[place];
            }
        }
#endif
    }
}

// ---- Which entries a row uses ------------------------------------------------------------------------

// The first of n texels, a byte each, that is one of the entries; -1: none
int first_of(const uint8_t *p, size_t n, const PaletteEntries &entries) {
#ifdef __ARM_NEON
    static const uint8_t one_bit[8] = {1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x8x4_t set = {{vld1_u8(entries.bits.data()), vld1_u8(entries.bits.data() + 8), vld1_u8(entries.bits.data() + 16),
                              vld1_u8(entries.bits.data() + 24)}};
    const uint8x8_t bit = vld1_u8(one_bit), seven = vdup_n_u8(7);
    uint8x8_t met = vdup_n_u8(0);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const uint8x8_t v = vld1_u8(p + i);
        met = vorr_u8(met, vand_u8(vtbl4_u8(set, vshr_n_u8(v, 3)), vtbl1_u8(bit, vand_u8(v, seven))));
    }
    if (vget_lane_u64(vreinterpret_u64_u8(met), 0) == 0) {
        p += i;
        n -= i;
    }
#endif
    for (size_t k = 0; k < n; k++) {
        if (entries.has(p[k])) {
            return p[k];
        }
    }
    return -1;
}

// The same of n texels of 4 bits, two to a byte
int first_of_nibbles(const uint8_t *p, size_t n, const PaletteEntries &entries) {
#ifdef __ARM_NEON
    uint8_t of[16];
    for (uint32_t i = 0; i < 16; i++) {
        of[i] = entries.has(i) ? 0xFF : 0;
    }
    const uint8x8x2_t set = {{vld1_u8(of), vld1_u8(of + 8)}};
    const uint8x8_t low = vdup_n_u8(15);
    uint8x8_t met = vdup_n_u8(0);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const uint8x8_t v = vld1_u8(p + i / 2);
        met = vorr_u8(met, vorr_u8(vtbl2_u8(set, vand_u8(v, low)), vtbl2_u8(set, vshr_n_u8(v, 4))));
    }
    if (vget_lane_u64(vreinterpret_u64_u8(met), 0) == 0) {
        p += i / 2;
        n -= i;
    }
#endif
    for (size_t k = 0; k < n; k++) {
        const uint32_t v = p[k / 2] >> (k % 2 * 4) & 15;
        if (entries.has(v)) {
            return int(v);
        }
    }
    return -1;
}

// Whether one of n colours has an alpha under 0x80
bool thin_alpha(const uint8_t *p, size_t n) {
    uint32_t all = 0xFFFFFFFFu;
#ifdef __ARM_NEON
    uint8x16_t kept = vdupq_n_u8(0xFF);
    for (; n >= 4; n -= 4, p += 16) {
        kept = vandq_u8(kept, vld1q_u8(p));
    }
    const uint32x4_t words = vreinterpretq_u32_u8(kept);
    const uint32x2_t two = vand_u32(vget_low_u32(words), vget_high_u32(words));
    all = vget_lane_u32(two, 0) & vget_lane_u32(two, 1);
#endif
    for (; n > 0; n--, p += 4) {
        uint32_t c;
        memcpy(&c, p, 4);
        all &= c;
    }
    return all >> 31 == 0;
}

} // namespace

// ---- Palettes' entries ------------------------------------------------------------------------------

bool PaletteEntries::any() const {
    return std::any_of(bits.begin(), bits.end(), [](uint8_t b) { return b != 0; });
}

PaletteEntries PaletteEntries::but(const PaletteEntries &other) const {
    PaletteEntries r;
    for (size_t i = 0; i < bits.size(); i++) {
        r.bits[i] = uint8_t(bits[i] & ~other.bits[i]);
    }
    return r;
}

bool PaletteEntries::meets(const PaletteEntries &other) const {
    uint32_t both = 0;
    for (size_t i = 0; i < bits.size(); i++) {
        both |= bits[i] & other.bits[i];
    }
    return both != 0;
}

void PaletteEntries::add(const PaletteEntries &other) {
    for (size_t i = 0; i < bits.size(); i++) {
        bits[i] = uint8_t(bits[i] | other.bits[i]);
    }
}

// ---- A texture --------------------------------------------------------------------------------------

bool StraightTexels::plan(uint32_t psm, uint32_t w, uint32_t h, std::span<const uint16_t> blocks, const BlockUploads &from) {
    blocks_.clear();
    bytes_read_ = 0;
    const Format *f = format_of(psm);
    if (!f || f->bits == 16 || w == 0 || h == 0 || w > 1024 || h > 1024 || from.of.size() != blocks.size()) {
        return false;
    }
    psm_ = psm;
    w_ = w;
    h_ = h;
    block_w_ = f->block_w;
    block_h_ = f->block_h;
    indexed_ = f->bits <= 8;
    across_ = (w + block_w_ - 1) / block_w_;
    if (blocks.size() != size_t(across_) * ((h + block_h_ - 1) / block_h_)) {
        return false;
    }
    std::vector<Sent> sent;
    sent.reserve(from.uploads.size());
    for (const BlockUploads::Upload &u : from.uploads) {
        sent.emplace_back(u);
        // (in the texture's own format; or a 32-bit picture's blocks, read as texels of 8 or 4 bits)
        const Format *other = sent.back().format;
        if (!other || !(other->psm == psm || (other->psm == GSN_PSMCT32 && indexed_))) {
            return false;
        }
    }
    blocks_.reserve(blocks.size());
    as_sent_ = true;
    size_t i = 0;
    for (uint32_t y = 0; y < h; y += block_h_) {
        const uint32_t down = std::min(block_h_, h - y);
        for (uint32_t x = 0; x < w; x += block_w_, i++) {
            Sent &s = sent[from.of[i]];
            const bool words = s.format->psm != psm;
            const uint8_t *at = s.find(blocks[i], words ? 8 : std::min(block_w_, w - x), words ? 8 : down);
            if (!at) {
                blocks_.clear();
                return false;
            }
            as_sent_ &= !words;
            blocks_.push_back({at, s.pitch, words});
        }
    }
    return true;
}

// A row of blocks' texels, put in order side by side (across_ blocks wide)
void StraightTexels::strip(const Block *row, uint32_t rows) {
    const size_t stride = size_t(across_) * block_w_;
    strip_.resize(stride * block_h_);
    const bool four = block_w_ == 32;
    for (uint32_t i = 0; i < across_; i++) {
        const Block &b = row[i];
        uint8_t *to = strip_.data() + size_t(i) * block_w_;
        if (b.words) {
            const Block &next = &b + 1 != blocks_.data() + blocks_.size() && row[i + 1].words ? row[i + 1] : b;
            put_block(b.at, b.pitch, four, next.at, next.pitch, to, stride);
            bytes_read_ += 256;
            continue;
        }
        const uint32_t n = std::min(block_w_, w_ - i * block_w_); // (what was found in the upload)
        for (uint32_t y = 0; y < rows; y++) {
            if (four) {
                put_nibbles(to + y * stride, b.at + size_t(y) * b.pitch, n, 256);
            } else {
                put_bytes(to + y * stride, b.at + size_t(y) * b.pitch, n, 256);
            }
        }
        bytes_read_ += size_t(four ? n / 2 : n) * rows;
    }
}

// A row of blocks: into `to` (null: only looked at)
void StraightTexels::rows(uint32_t row_of_blocks, uint8_t *to, size_t stride, uint64_t texa, Look *look) {
    const Block *row = blocks_.data() + size_t(row_of_blocks) * across_;
    const uint32_t down = std::min(block_h_, h_ - row_of_blocks * block_h_);
    if (std::any_of(row, row + across_, [](const Block &b) { return b.words != 0; })) {
        strip(row, down);
        const size_t wide = size_t(across_) * block_w_;
        for (uint32_t y = 0; y < down; y++) {
            const uint8_t *from = strip_.data() + y * wide;
            if (to) {
                put_bytes(to + y * stride, from, w_, 256);
            }
            if (look && look->met < 0) {
                look->met = first_of(from, w_, look->entries);
            }
        }
        return;
    }
    // as sent: the blocks side by side in their upload, together
    const uint32_t bits = psm_ == GSN_PSMCT32 ? 32 : psm_ == GSN_PSMCT24 ? 24 : psm_ == GSN_PSMT8 ? 8 : 4;
    struct Part {
        const uint8_t *at;
        uint32_t pitch, x, n;
        size_t ahead;
    };
    std::array<Part, 128> parts;
    size_t count = 0;
    for (uint32_t i = 0; i < across_; i++) {
        const uint32_t x = i * block_w_, n = std::min(block_w_, w_ - x);
        if (count > 0 && parts[count - 1].pitch == row[i].pitch &&
            parts[count - 1].at + parts[count - 1].n * bits / 8 == row[i].at) {
            parts[count - 1].n += n;
        } else {
            parts[count++] = {row[i].at, row[i].pitch, x, n, 0};
        }
    }
    for (size_t k = 0; k < count; k++) {
        // (what is read soon: further on in the row, if the rows are one after another, else some rows on)
        const uint32_t bytes = parts[k].n * bits / 8;
        parts[k].ahead = bytes == parts[k].pitch ? 256 : size_t(parts[k].pitch) * ((255 + bytes) / std::max(bytes, 1u));
        bytes_read_ += size_t(bytes) * down;
    }
    for (uint32_t y = 0; y < down; y++) {
        for (size_t k = 0; k < count; k++) {
            const Part &p = parts[k];
            const uint8_t *from = p.at + size_t(y) * p.pitch;
            if (to) {
                uint8_t *out = to + y * stride + size_t(p.x) * (indexed_ ? 1 : 4);
                switch (bits) {
                case 32: put_bytes(out, from, size_t(p.n) * 4, p.ahead); break;
                case 24: put_three(out, from, p.n, field(texa, 0, 8), field(texa, 15, 1), p.ahead); break;
                case 8: put_bytes(out, from, p.n, p.ahead); break;
                default: put_nibbles(out, from, p.n, p.ahead); break;
                }
            }
            if (look && look->met < 0) {
                switch (bits) {
                case 32: look->met = thin_alpha(from, p.n) ? 0 : -1; break;
                case 24: break;
                case 8: look->met = first_of(from, p.n, look->entries); break;
                default: look->met = first_of_nibbles(from, p.n, look->entries); break;
                }
            }
        }
    }
}

void StraightTexels::write(uint8_t *to, size_t stride, uint64_t texa, Look *look) {
    for (uint32_t y = 0; y < h_; y += block_h_) {
        rows(y / block_h_, to + y * stride, stride, texa, look);
    }
}

void StraightTexels::look(Look &at) {
    for (uint32_t y = 0; y < h_ && at.met < 0; y += block_h_) {
        rows(y / block_h_, nullptr, 0, 0, &at);
    }
}

bool StraightTexels::begins_mixed(uint32_t n) const {
    if (psm_ != GSN_PSMT8 || !as_sent_ || blocks_.empty() || n > w_) {
        return false;
    }
    for (uint32_t x = 1; x < n; x++) {
        if (blocks_[x / 16].at[x % 16] != blocks_[0].at[0]) {
            return true;
        }
    }
    return false;
}

uint64_t StraightTexels::picture_hash() const {
    if (psm_ != GSN_PSMT8 || !as_sent_ || blocks_.empty() || w_ % 64 != 0) {
        return 0;
    }
    // 16 sums of 32 bits side by side, each of every 64th byte's four, and those then into one
    constexpr uint32_t BY = 0x9E3779B1u;
    std::array<uint32_t, 16> sums;
    for (uint32_t i = 0; i < 16; i++) {
        sums[i] = (i + 1) * 0x85EBCA77u;
    }
    uint8_t line[1024];
    for (uint32_t y = 0; y < h_; y++) {
        const Block *row = blocks_.data() + size_t(y / 16) * across_;
        const uint8_t *from = row[0].at + size_t(y % 16) * row[0].pitch;
        bool together = true;
        for (uint32_t i = 1; i < across_ && together; i++) {
            together = row[i].at == row[0].at + i * 16 && row[i].pitch == row[0].pitch;
        }
        if (!together) {
            for (uint32_t i = 0; i < across_; i++) {
                memcpy(line + i * 16, row[i].at + size_t(y % 16) * row[i].pitch, 16);
            }
            from = line;
        }
#ifdef __ARM_NEON
        uint32x4_t s[4] = {vld1q_u32(&sums[0]), vld1q_u32(&sums[4]), vld1q_u32(&sums[8]), vld1q_u32(&sums[12])};
        for (uint32_t x = 0; x < w_; x += 64) {
            __builtin_prefetch(from + x + 256);
            __builtin_prefetch(from + x + 288);
            for (uint32_t k = 0; k < 4; k++) {
                s[k] = vmulq_n_u32(veorq_u32(s[k], vreinterpretq_u32_u8(vld1q_u8(from + x + k * 16))), BY);
                s[k] = veorq_u32(s[k], vshrq_n_u32(s[k], 15));
            }
        }
        for (uint32_t k = 0; k < 4; k++) {
            vst1q_u32(&sums[k * 4], s[k]);
        }
#else
        for (uint32_t x = 0; x < w_; x += 4) {
            uint32_t v;
            memcpy(&v, from + x, 4);
            uint32_t &s = sums[x / 4 % 16];
            s = (s ^ v) * BY;
            s ^= s >> 15;
        }
#endif
    }
    uint64_t hash = uint64_t(w_) << 32 | h_;
    for (uint32_t s : sums) {
        hash = (hash ^ s) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 32;
    }
    return hash;
}

// ---- A palette --------------------------------------------------------------------------------------

bool straight_palette(uint32_t cpsm, bool all, std::span<const uint16_t> blocks, const BlockUploads &from,
                      std::array<uint32_t, 256> &pixels) {
    const Format *f = cpsm == GSN_PSMCT32 || cpsm == GSN_PSMCT16 || cpsm == GSN_PSMCT16S ? format_of(cpsm) : nullptr;
    const uint32_t w = all ? 16 : 8, h = all ? 16 : 2;
    if (!f || from.of.size() != blocks.size() ||
        blocks.size() != size_t((w + f->block_w - 1) / f->block_w) * ((h + f->block_h - 1) / f->block_h)) {
        return false;
    }
    size_t i = 0;
    for (uint32_t y = 0; y < h; y += f->block_h) {
        for (uint32_t x = 0; x < w; x += f->block_w, i++) {
            Sent s(from.uploads[from.of[i]]);
            const uint32_t across = std::min(f->block_w, w - x), down = std::min(f->block_h, h - y);
            const uint8_t *at = s.format == f ? s.find(blocks[i], across, down) : nullptr;
            if (!at) {
                return false;
            }
            for (uint32_t r = 0; r < down; r++, at += s.pitch) {
                for (uint32_t c = 0; c < across; c++) {
                    uint32_t v = 0;
                    if (f->bits == 32) {
                        memcpy(&v, at + c * 4, 4);
                    } else {
                        v = at[c * 2] | uint32_t(at[c * 2 + 1]) << 8;
                    }
                    pixels[(y + r) * w + x + c] = v;
                }
            }
        }
    }
    return true;
}

} // namespace pcr
