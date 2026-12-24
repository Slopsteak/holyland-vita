// The PC renderer's textures from their uploads (port/gs/shared/pcr_textures.cpp) against VRAM as gsn_vram.c
// has it: the same uploads written into a 4 MB VRAM in order, the same draws (random pixels) and copies,
// and a CLUT buffer loaded from that VRAM as the GS loads it (gsn.cpp's clut_load, clut_read_entries and
// clut_colours, written again here from gsn_vram.c's functions).
//
// Random uploads of every texture format to random places, overlapping and partial, rectangles that wrap
// at 2048 and at the end of VRAM, transfers cut short. After each, random textures (some mipmapped, some
// read in another format of the same layout) and CLUT loads; where the store says a texture or a CLUT is
// the uploads', every texel and colour read must be what that VRAM gives. A store that answers nothing
// would pass that, so each kind of answer must also have been met.
//
// Every call goes to a second store too that keeps no resolve's answer (every resolve walks): each answer must be
// that store's, and each watched stretch's reads too.
//
// Then the Vita's table of which upload wrote each block last (port/gs/shared/block_owners.h) over such a store: frames
// of uploads sent again and again, as the game sends them (packs that overlap, textures and palettes over them, palettes
// of a part of a block, copies between, pictures with no name), with what each texture's signature stood for when it
// was first read compared with that VRAM each time the same signature comes again; by place and by block at once, which
// must also say the same of every upload and every signature.
//
// And the Vita's textures and palettes straight from the uploads (port/gs/shared/straight_texels.h): in the same frames a
// third store is given nothing for a texture read so and must answer as the others; and random uploads of every format,
// whole and in parts, over each other, with every texel, palette and look at the texels compared with that VRAM.
//
// Built twice: as it is, and with no NEON (pcr_textures_plain_test), for the plain C beside it.
//
// pcr_textures_test [seed...]: the seeds to run (by default 1-6, and some that failed once: main).
#include "block_owners.h"
#include "pcr_textures.h"
#include "straight_texels.h"

#include <random>
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

#include "gsn_vram.h"

namespace {

using pcr::TextureSource;

struct Rng {
    uint64_t state;
    uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    uint32_t below(uint32_t n) {
        return n ? uint32_t(next() % n) : 0;
    }
    bool one_in(uint32_t n) {
        return below(n) == 0;
    }
};

uint32_t field(uint64_t v, int at, int count) {
    return uint32_t((v >> at) & ((uint64_t(1) << count) - 1));
}

const uint32_t kTextureFormats[] = {GSN_PSMCT32, GSN_PSMCT24, GSN_PSMCT16, GSN_PSMCT16S, GSN_PSMT8,
                                    GSN_PSMT4,   GSN_PSMT8H,  GSN_PSMT4HL, GSN_PSMT4HH};
// (the formats of the 32-bit layout: an upload in one read as another)
const uint32_t kWordFormats[] = {GSN_PSMCT32, GSN_PSMCT24, GSN_PSMT8H, GSN_PSMT4HL, GSN_PSMT4HH};

bool is_word_format(uint32_t psm) {
    for (uint32_t f : kWordFormats) {
        if (f == psm) {
            return true;
        }
    }
    return false;
}

bool is_palette(uint32_t psm) {
    return psm == GSN_PSMT8 || psm == GSN_PSMT4 || psm == GSN_PSMT8H || psm == GSN_PSMT4HL || psm == GSN_PSMT4HH;
}

bool is_16bit(uint32_t psm) {
    return psm == GSN_PSMCT16 || psm == GSN_PSMCT16S;
}

// A page of a format, in pixels (the GS's manual, its memory model)
uint32_t page_width_px(uint32_t psm) {
    return psm == GSN_PSMT8 || psm == GSN_PSMT4 ? 128 : 64;
}

uint32_t page_height_px(uint32_t psm) {
    return psm == GSN_PSMT4 ? 128 : psm == GSN_PSMT8 || is_16bit(psm) ? 64 : 32;
}

// The texels of one side a texture keeps: all of them with mipmaps or REGION_REPEAT, else those read
// rounded up to whole pages
uint32_t part_read(uint32_t size, uint32_t read, uint32_t page, uint32_t levels, uint32_t clamp_mode) {
    if (levels != 1 || clamp_mode == 3) {
        return size;
    }
    read = std::clamp(read, 1u, size);
    return std::min(size, (read + page - 1) / page * page);
}

uint64_t bitbltbuf_of(uint32_t bp, uint32_t bw, uint32_t psm) {
    return uint64_t(bp) << 32 | uint64_t(bw) << 48 | uint64_t(psm) << 56;
}

uint64_t tex0_of(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th) {
    return uint64_t(tbp) | uint64_t(tbw) << 14 | uint64_t(psm) << 20 | uint64_t(tw) << 26 | uint64_t(th) << 30;
}

// ---- The reference: the GS's VRAM and CLUT buffer --------------------------------------------------
struct ReferenceGs {
    std::vector<uint8_t> vram = std::vector<uint8_t>(GSN_VRAM_BYTES);
    std::array<uint16_t, 512> clut{};
    std::array<uint32_t, 2> clut_cbp = {UINT32_MAX, UINT32_MAX};

    void upload(const pcr::TransferRegs &regs, const std::vector<uint8_t> &bytes) {
        GsnUpload u;
        gsn_upload_begin(&u, regs.bitbltbuf, regs.trxpos, regs.trxreg);
        gsn_upload_data(&u, vram.data(), bytes.data(), bytes.size(), nullptr, nullptr);
    }

    // A draw: random pixels over the rectangle
    void draw(const pcr::VramRect &r, Rng &rng) {
        for (uint32_t y = 0; y < r.height_px; y++) {
            for (uint32_t x = 0; x < r.width_px; x++) {
                gsn_vram_write(vram.data(), r.psm, r.bp, r.bw, (r.x + x) % 2048, (r.y + y) % 2048, uint32_t(rng.next()));
            }
        }
    }

    // A texel as the store gives it (pcr_textures.h, DecodedTexture)
    uint32_t texel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const {
        uint32_t v = gsn_vram_read(vram.data(), psm, bp, bw, x, y);
        if (is_palette(psm)) {
            return v;
        }
        if (is_16bit(psm)) {
            return (v & 0x1F) << 3 | ((v >> 5) & 0x1F) << 11 | ((v >> 10) & 0x1F) << 19 | ((v & 0x8000) ? 0xFFu << 24 : 0);
        }
        return psm == GSN_PSMCT24 ? v & 0xFFFFFF : v;
    }

    // gsn.cpp's clut_read_entries
    std::array<uint32_t, 256> clut_entries(uint64_t tex0, uint64_t texclut) const {
        uint32_t psm = field(tex0, 20, 6), cbp = field(tex0, 37, 14), cpsm = field(tex0, 51, 4);
        bool eight = psm == GSN_PSMT8 || psm == GSN_PSMT8H;
        uint32_t entries = eight ? 256 : 16;
        uint32_t gpsm = cpsm == 0 ? GSN_PSMCT32 : cpsm == 2 ? GSN_PSMCT16 : GSN_PSMCT16S;
        std::array<uint32_t, 256> values{};
        if (field(tex0, 55, 1)) {
            for (uint32_t i = 0; i < entries; i++) {
                values[i] = gsn_vram_read(vram.data(), gpsm, cbp, field(texclut, 0, 6), field(texclut, 6, 6) * 16 + i,
                                          field(texclut, 12, 10));
            }
            return values;
        }
        uint32_t w = eight ? 16 : 8;
        for (uint32_t i = 0; i < entries; i++) {
            uint32_t k = eight ? ((i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1)) : i;
            values[i] = gsn_vram_read(vram.data(), gpsm, cbp, 1, k % w, k / w);
        }
        return values;
    }

    // gsn.cpp's clut_load, without its memos
    void load_clut(uint64_t tex0, uint64_t texclut) {
        uint32_t psm = field(tex0, 20, 6), cbp = field(tex0, 37, 14), cpsm = field(tex0, 51, 4);
        uint32_t csa = field(tex0, 56, 5), cld = field(tex0, 61, 3);
        if (!is_palette(psm)) {
            return;
        }
        if (cld == 0 || cld > 5) {
            return;
        }
        if (cld == 2 || cld == 3) {
            clut_cbp[cld - 2] = cbp;
        }
        if (cld == 4 || cld == 5) {
            if (clut_cbp[cld - 4] == cbp) {
                return;
            }
            clut_cbp[cld - 4] = cbp;
        }
        bool eight = psm == GSN_PSMT8 || psm == GSN_PSMT8H;
        std::array<uint32_t, 256> values = clut_entries(tex0, texclut);
        for (uint32_t i = 0; i < (eight ? 256u : 16u); i++) {
            if (cpsm == 0) {
                uint32_t at = eight ? i : (csa * 16 + i) & 0xFF;
                clut[at] = uint16_t(values[i]);
                clut[256 + at] = uint16_t(values[i] >> 16);
            } else {
                clut[eight ? i : (csa * 16 + i) & 0x1FF] = uint16_t(values[i]);
            }
        }
    }

    // gsn.cpp's clut_colours
    std::array<uint32_t, 256> clut_colours(uint64_t tex0, uint64_t texa) const {
        uint32_t psm = field(tex0, 20, 6), cpsm = field(tex0, 51, 4), csa = field(tex0, 56, 5);
        bool eight = psm == GSN_PSMT8 || psm == GSN_PSMT8H;
        std::array<uint32_t, 256> out{};
        for (uint32_t i = 0; i < (eight ? 256u : 16u); i++) {
            if (cpsm == 0) {
                uint32_t at = eight ? i : ((csa & 15) * 16 + i) & 0xFF;
                out[i] = uint32_t(clut[at]) | (uint32_t(clut[256 + at]) << 16);
                continue;
            }
            uint32_t v = clut[eight ? i : (csa * 16 + i) & 0x1FF];
            uint32_t r = (v & 0x1F) << 3, g = ((v >> 5) & 0x1F) << 3, b = ((v >> 10) & 0x1F) << 3;
            uint32_t a = (v & 0x8000) ? field(texa, 32, 8) : (field(texa, 15, 1) && (v & 0x7FFF) == 0) ? 0 : field(texa, 0, 8);
            out[i] = r | (g << 8) | (b << 16) | (a << 24);
        }
        return out;
    }
};

// ---- What a run met ---------------------------------------------------------------------------------
struct Tally {
    uint64_t uploads = 0, sent_again = 0, made_again = 0, draws = 0, copies = 0, copies_checked = 0, read_backs = 0, forgets = 0;
    uint64_t answers[3] = {};
    uint64_t texels = 0, mipmapped = 0, other_format = 0, clut_compared = 0, clut_csm2 = 0, clut_16 = 0;
    uint64_t stretches = 0; // (watched stretches compared with the walking store's)
    uint64_t failures = 0;
};

bool fail(Tally &tally, const char *what) {
    if (tally.failures++ < 20) {
        fprintf(stderr, "pcr_textures_test: %s\n", what);
    }
    return false;
}

// A texture the test made: where its levels were uploaded
struct Placed {
    uint32_t psm, tw, th, levels;
    std::array<uint32_t, 7> tbp, tbw;
};

pcr::TextureStoreLimits walking(pcr::TextureStoreLimits limits) {
    limits.answers_kept = 0;
    return limits;
}

bool same_reads(const pcr::PagesRead &a, const pcr::PagesRead &b) {
    for (uint32_t p = 0; p < 513; p++) {
        if (a.pages[p] != b.pages[p] || (a.pages[p] && a.signatures[p] != b.signatures[p])) {
            return false;
        }
    }
    return true;
}

struct Run {
    Rng rng;
    pcr::TextureStore store;
    pcr::TextureStore walker; // (the same calls, no answer kept: every resolve walks)
    bool watching = false;
    ReferenceGs gs;
    Tally tally;
    std::vector<Placed> placed;
    struct Sent {
        pcr::TransferRegs regs;
        std::vector<uint8_t> bytes;
        uint64_t chunk; // (the store's, 0 if it refused it)
    };
    std::vector<Sent> recent; // (uploads to send again)

    Run(uint64_t seed, pcr::TextureStoreLimits limits)
        : rng{seed * 0x9E3779B97F4A7C15ull + 1}, store(limits), walker(walking(limits)) {}

    void upload(const pcr::TransferRegs &regs, const std::vector<uint8_t> &bytes) {
        bool taken = store.upload(regs, bytes);
        walker.upload(regs, bytes);
        gs.upload(regs, bytes);
        tally.uploads++;
        recent.push_back({regs, bytes, taken ? store.last_chunk() : 0});
        if (recent.size() > 48) {
            recent.erase(recent.begin());
        }
    }

    // One of the recent uploads sent again, the same bytes to the same place (as the game sends a texture
    // every frame): the same chunk, the newest owner again
    void upload_again() {
        if (recent.empty()) {
            return;
        }
        Sent sent = recent[rng.below(uint32_t(recent.size()))];
        tally.sent_again++;
        // (half of them made again from their chunk, as a picture between asks: the VRAM as if the bytes came)
        if (sent.chunk != 0 && rng.one_in(2) && store.upload_again(sent.chunk)) {
            if (!walker.upload_again(sent.chunk)) {
                fail(tally, "a chunk made again by the store is let go by the walking store");
            }
            gs.upload(sent.regs, sent.bytes);
            tally.made_again++;
            return;
        }
        upload(sent.regs, sent.bytes);
    }

    std::vector<uint8_t> random_bytes(size_t n) {
        std::vector<uint8_t> bytes(n);
        for (uint8_t &b : bytes) {
            b = uint8_t(rng.next() >> 24);
        }
        return bytes;
    }

    // The bytes a w x h rectangle of psm takes, now and then cut short or run long
    std::vector<uint8_t> bytes_for(uint32_t psm, uint32_t w, uint32_t h) {
        size_t n = (size_t(w) * h * gsn_psm_bits(psm) + 7) / 8;
        if (rng.one_in(8)) {
            n = rng.below(uint32_t(n) + 1);
        } else if (rng.one_in(8)) {
            n += rng.below(64);
        }
        return random_bytes(n);
    }

    // An upload anywhere near the others: random format, place, size; some wrap at 2048 or 4 MB
    void random_upload() {
        uint32_t psm = kTextureFormats[rng.below(9)];
        uint32_t bp = rng.one_in(16) ? 16384 - 1 - rng.below(64) : rng.below(2048);
        uint32_t bw = 1 + rng.below(8);
        uint32_t x = rng.one_in(8) ? 2048 - 1 - rng.below(32) : rng.below(96);
        uint32_t y = rng.one_in(8) ? 2048 - 1 - rng.below(32) : rng.below(96);
        uint32_t w = 1 + rng.below(rng.one_in(2) ? 24 : 160), h = 1 + rng.below(rng.one_in(2) ? 24 : 160);
        pcr::TransferRegs regs{bitbltbuf_of(bp, bw, psm), uint64_t(x) << 32 | uint64_t(y) << 48,
                               uint64_t(w) | uint64_t(h) << 32};
        upload(regs, bytes_for(psm, w, h));
    }

    // A texture's levels uploaded whole, each at its own place (levels > 1: mipmapped), to be resolved
    void place_texture() {
        Placed p{};
        p.psm = kTextureFormats[rng.below(9)];
        p.tw = rng.below(8);
        p.th = rng.below(8);
        p.levels = rng.one_in(3) ? 2 + rng.below(4) : 1;
        uint32_t bits = gsn_psm_bits(p.psm);
        for (uint32_t l = 0; l < p.levels; l++) {
            uint32_t w = std::max(1u, (1u << p.tw) >> l), h = std::max(1u, (1u << p.th) >> l);
            p.tbw[l] = std::max(1u, (w + 63) / 64) + rng.below(2);
            if ((p.psm == GSN_PSMT8 || p.psm == GSN_PSMT4) && (p.tbw[l] & 1)) {
                p.tbw[l]++;
            }
            p.tbp[l] = rng.below(2048);
            pcr::TransferRegs regs{bitbltbuf_of(p.tbp[l], p.tbw[l], p.psm), 0, uint64_t(w) | uint64_t(h) << 32};
            upload(regs, random_bytes((size_t(w) * h * bits + 7) / 8));
        }
        placed.push_back(p);
        // just uploaded, all of it is the uploads'
        pcr::TextureRegs regs;
        regs.tex0 = tex0_of(p.tbp[0], p.tbw[0], p.psm, p.tw, p.th);
        regs.tex1 = uint64_t(p.levels - 1) << 2 | uint64_t(4) << 6;
        for (uint32_t l = 1; l < p.levels; l++) {
            (l <= 3 ? regs.miptbp1 : regs.miptbp2) |= (uint64_t(p.tbp[l]) | uint64_t(p.tbw[l]) << 14) << ((l - 1) % 3 * 20);
        }
        if (check(regs, 1u << p.tw, 1u << p.th) != TextureSource::FromUploads) {
            fail(tally, "a texture just uploaded whole is not the uploads'");
        }
        if (placed.size() > 64) {
            placed.erase(placed.begin());
        }
    }

    // A draw into a surface: random pixels in the reference, drawn in the store
    void random_draw() {
        static const uint32_t formats[] = {GSN_PSMCT32, GSN_PSMCT24, GSN_PSMCT16, GSN_PSMCT16S, GSN_PSMT8};
        pcr::VramRect r{rng.below(2048), 1 + rng.below(4), formats[rng.below(5)], rng.below(64), rng.below(64),
                        1 + rng.below(64), 1 + rng.below(32)};
        gs.draw(r, rng);
        store.drawn(r);
        walker.drawn(r);
        tally.draws++;
    }

    // A placed texture's rows moved within it or to a place of their own, in its own format (as the game scrolls a
    // texture: rows copied round), then the texture asked for, which is the copy's then
    void scroll_copy() {
        if (placed.empty()) {
            return;
        }
        const Placed &p = placed[rng.below(uint32_t(placed.size()))];
        uint32_t w = 1u << p.tw, h = 1u << p.th, rows = 1 + rng.below(h), from = rng.below(h - rows + 1);
        bool elsewhere = rng.one_in(2);
        uint32_t dbp = elsewhere ? rng.below(2048) * 8 : p.tbp[0];
        uint32_t to = elsewhere ? 0 : rng.below(h - rows + 1);
        pcr::TransferRegs regs{bitbltbuf_of(dbp, p.tbw[0], p.psm) | (bitbltbuf_of(p.tbp[0], p.tbw[0], p.psm) >> 32),
                               uint64_t(from) << 16 | uint64_t(to) << 48, uint64_t(w) | uint64_t(rows) << 32};
        gsn_vram_copy(gs.vram.data(), regs.bitbltbuf, regs.trxpos, regs.trxreg);
        store.copied(regs);
        walker.copied(regs);
        tally.copies++;
        pcr::TextureRegs t;
        t.tex0 = tex0_of(dbp, p.tbw[0], p.psm, p.tw, p.th);
        if (check(t, w, h) == TextureSource::FromUploads) {
            tally.copies_checked++;
        }
    }

    // A placed texture's part read back (local to host), in its own format or as 32-bit words, against the GS's
    void read_back_round() {
        if (placed.empty()) {
            return;
        }
        const Placed &p = placed[rng.below(uint32_t(placed.size()))];
        uint32_t psm = rng.one_in(3) ? uint32_t(GSN_PSMCT32) : p.psm;
        uint32_t w = 1 + rng.below(1u << p.tw), h = 1 + rng.below(1u << p.th);
        pcr::TransferRegs regs{bitbltbuf_of(p.tbp[0], p.tbw[0], psm) >> 32,
                               uint64_t(rng.below(8)) | uint64_t(rng.below(8)) << 16, uint64_t(w) | uint64_t(h) << 32};
        std::vector<uint8_t> mine, walked;
        bool had = walker.read_back(regs, walked);
        if (store.read_back(regs, mine) != had) {
            fail(tally, "a read-back is not the walking store's");
        }
        if (!had) {
            return;
        }
        std::vector<uint8_t> want(mine.size());
        gsn_vram_read_image(gs.vram.data(), regs.bitbltbuf, regs.trxpos, regs.trxreg, want.data(), want.size() / 16);
        tally.read_backs++;
        if (mine != want) {
            fail(tally, "a read-back is not the GS's");
        }
    }

    void random_copy() {
        if (rng.one_in(3)) {
            read_back_round();
            return;
        }
        if (rng.one_in(2)) {
            scroll_copy();
            return;
        }
        uint32_t psm = kWordFormats[rng.below(2)];
        pcr::TransferRegs regs{uint64_t(rng.below(2048)) | uint64_t(1 + rng.below(4)) << 16 | uint64_t(psm) << 24 |
                                   bitbltbuf_of(rng.below(2048), 1 + rng.below(4), psm),
                               uint64_t(rng.below(64)) | uint64_t(rng.below(64)) << 16 | uint64_t(rng.below(64)) << 32 |
                                   uint64_t(rng.below(64)) << 48,
                               uint64_t(1 + rng.below(48)) | uint64_t(1 + rng.below(48)) << 32};
        gsn_vram_copy(gs.vram.data(), regs.bitbltbuf, regs.trxpos, regs.trxreg);
        store.copied(regs);
        walker.copied(regs);
        tally.copies++;
    }

    // The texture's answer checked: every texel of every level of the part read against the reference
    // The answer of both stores: the same source, key and missing block
    pcr::TextureAnswer resolve_both(const pcr::TextureRegs &regs, uint32_t cols_read, uint32_t rows_read) {
        pcr::TextureAnswer a = store.resolve(regs, cols_read, rows_read);
        pcr::TextureAnswer w = walker.resolve(regs, cols_read, rows_read);
        if (a.source != w.source || !(a.key == w.key) || a.missing.level != w.missing.level ||
            a.missing.block != w.missing.block) {
            fail(tally, "a resolve's answer is not the walking store's");
        }
        return a;
    }

    TextureSource check(const pcr::TextureRegs &regs, uint32_t cols_read, uint32_t rows_read) {
        pcr::TextureAnswer a = resolve_both(regs, cols_read, rows_read);
        tally.answers[int(a.source)]++;
        if (a.source != TextureSource::FromUploads) {
            return a.source;
        }
        uint32_t psm = field(regs.tex0, 20, 6), tw = std::min(field(regs.tex0, 26, 4), 10u);
        uint32_t th = std::min(field(regs.tex0, 30, 4), 10u);
        const pcr::DecodedTexture *t = a.texture.get();
        if (!t || t->width_px != 1u << tw || t->height_px != 1u << th || t->levels != a.key.levels ||
            (t->kind == pcr::TexelKind::Index8) != is_palette(psm)) {
            fail(tally, "a texture's shape is not its TEX0's");
            return a.source;
        }
        if (t->read_cols != part_read(t->width_px, cols_read, page_width_px(psm), t->levels, field(regs.clamp, 0, 2)) ||
            t->read_rows != part_read(t->height_px, rows_read, page_height_px(psm), t->levels, field(regs.clamp, 2, 2))) {
            fail(tally, "a texture's part read is not the texels asked for in whole pages");
            return a.source;
        }
        for (uint32_t l = 0; l < t->levels; l++) {
            uint32_t tbp = l == 0 ? field(regs.tex0, 0, 14) : field(l <= 3 ? regs.miptbp1 : regs.miptbp2, int((l - 1) % 3) * 20, 14);
            uint32_t tbw = l == 0 ? field(regs.tex0, 14, 6) : field(l <= 3 ? regs.miptbp1 : regs.miptbp2, int((l - 1) % 3) * 20 + 14, 6);
            uint32_t cols = std::max(1u, t->read_cols >> l), rows = std::max(1u, t->read_rows >> l);
            for (uint32_t y = 0; y < rows; y++) {
                for (uint32_t x = 0; x < cols; x++) {
                    size_t at = t->level_start[l] + size_t(y) * t->level_width(l) + x;
                    uint32_t got = t->kind == pcr::TexelKind::Index8 ? t->indices[at] : t->rgba[at];
                    uint32_t want = gs.texel(psm, tbp, tbw, x, y);
                    tally.texels++;
                    if (got != want) {
                        char what[200];
                        snprintf(what, sizeof(what), "psm %02x tbp %x tbw %u level %u (%u, %u): store %08x, VRAM %08x", psm,
                                 tbp, tbw, l, x, y, got, want);
                        fail(tally, what);
                        return a.source;
                    }
                }
            }
        }
        // asked again, the same key and the same texels (kept or decoded again)
        pcr::TextureAnswer again = resolve_both(regs, cols_read, rows_read);
        if (again.source != TextureSource::FromUploads || !(again.key == a.key) ||
            again.texture->rgba != t->rgba || again.texture->indices != t->indices) {
            fail(tally, "a texture asked for again is not the same");
        }
        return a.source;
    }

    // One of the placed textures, sometimes read in another format of its layout, sometimes with the levels
    void resolve_placed() {
        if (placed.empty()) {
            return;
        }
        const Placed &p = placed[rng.below(uint32_t(placed.size()))];
        uint32_t psm = p.psm;
        if (is_word_format(psm) && rng.one_in(2)) {
            psm = kWordFormats[rng.below(5)];
            tally.other_format += psm != p.psm;
        }
        uint32_t tw = p.tw - (p.tw && rng.one_in(4) ? 1 : 0), th = p.th;
        pcr::TextureRegs regs;
        regs.tex0 = tex0_of(p.tbp[0], p.tbw[0], psm, tw, th);
        if (p.levels > 1 && !rng.one_in(4)) {
            regs.tex1 = uint64_t(p.levels - 1) << 2 | uint64_t(2 + rng.below(4)) << 6;
            for (uint32_t l = 1; l < p.levels; l++) {
                uint64_t &m = l <= 3 ? regs.miptbp1 : regs.miptbp2;
                m |= (uint64_t(p.tbp[l]) | uint64_t(p.tbw[l]) << 14) << ((l - 1) % 3 * 20);
            }
            tally.mipmapped++;
        }
        regs.clamp = rng.below(16);
        check(regs, 1 + rng.below(1u << tw), 1 + rng.below(1u << th));
    }

    // A texture anywhere: mostly not the uploads'
    void resolve_anywhere() {
        pcr::TextureRegs regs;
        regs.tex0 = tex0_of(rng.below(2048), 1 + rng.below(4), kTextureFormats[rng.below(9)], rng.below(7), rng.below(7));
        regs.clamp = rng.below(16);
        check(regs, 1 + rng.below(64), 1 + rng.below(64));
    }

    // A CLUT uploaded where a load will read it, sometimes; then a load (CLD 0-5) and the colours compared
    void clut_round() {
        uint32_t psm = kTextureFormats[4 + rng.below(5)];
        bool eight = psm == GSN_PSMT8 || psm == GSN_PSMT8H;
        static const uint32_t cpsms[] = {0, 2, 10};
        uint32_t cpsm = cpsms[rng.below(3)], csm = rng.below(2), csa = rng.below(32), cld = rng.below(6);
        uint32_t gpsm = cpsm == 0 ? GSN_PSMCT32 : cpsm == 2 ? GSN_PSMCT16 : GSN_PSMCT16S;
        uint32_t cbp = rng.below(12) * 40; // (a few places: CLD 4 and 5 meet the CBP they have)
        uint64_t texclut = uint64_t(1 + rng.below(4)) | uint64_t(rng.below(8)) << 6 | uint64_t(rng.below(32)) << 12;
        if (!rng.one_in(4)) {
            // the CLUT's upload: CSM1's rectangle, or TEXCLUT's line
            uint32_t w = csm ? (eight ? 256 : 16) : eight ? 16 : 8, h = csm ? 1 : eight ? 16 : 2;
            uint32_t bw = csm ? field(texclut, 0, 6) : 1;
            uint32_t x = csm ? field(texclut, 6, 6) * 16 : 0, y = csm ? field(texclut, 12, 10) : 0;
            pcr::TransferRegs regs{bitbltbuf_of(cbp, bw, gpsm), uint64_t(x) << 32 | uint64_t(y) << 48,
                                   uint64_t(w) | uint64_t(h) << 32};
            upload(regs, random_bytes(size_t(w) * h * gsn_psm_bits(gpsm) / 8));
        }
        uint64_t tex0 = tex0_of(0, 1, psm, 4, 4) | uint64_t(cbp) << 37 | uint64_t(cpsm) << 51 | uint64_t(csm) << 55 |
                        uint64_t(csa) << 56 | uint64_t(cld) << 61;
        if (store.load_clut(tex0, texclut) != walker.load_clut(tex0, texclut)) {
            fail(tally, "a CLUT load is not the walking store's");
        }
        gs.load_clut(tex0, texclut);
        uint64_t texa = uint64_t(rng.below(256)) | uint64_t(rng.below(2)) << 15 | uint64_t(rng.below(256)) << 32;
        // the colours of this TEX0, and of another CSA's over the same buffer
        for (uint64_t read : {tex0, (tex0 & ~(uint64_t(31) << 56)) | uint64_t(rng.below(32)) << 56}) {
            pcr::ClutColours mine = store.clut_colours(read, texa);
            pcr::ClutColours walked = walker.clut_colours(read, texa);
            if (mine.rgba != walked.rgba || mine.from_uploads != walked.from_uploads) {
                fail(tally, "a CLUT's colours are not the walking store's");
            }
            if (!mine.from_uploads) {
                continue;
            }
            tally.clut_compared++;
            tally.clut_csm2 += csm;
            tally.clut_16 += !eight;
            if (mine.rgba != gs.clut_colours(read, texa)) {
                fail(tally, "a CLUT's colours are not the GS's");
            }
        }
    }

    // The edges: transfers off VRAM, empty, of no format; textures and CLUTs past the ends
    void edges() {
        const pcr::TransferRegs transfers[] = {
            {bitbltbuf_of(0, 1, GSN_PSMCT32), 0, 0},                                    // no pixels
            {bitbltbuf_of(0, 1, GSN_PSMCT32), 0, uint64_t(16)},                          // no rows
            {bitbltbuf_of(0, 1, 0x05), 0, uint64_t(8) | uint64_t(8) << 32},              // no format the GS has
            {bitbltbuf_of(16383, 63, GSN_PSMCT32), uint64_t(2047) << 32 | uint64_t(2047) << 48,
             uint64_t(4095) | uint64_t(4095) << 32},                                     // all off the end, cut short
            {bitbltbuf_of(16380, 2, GSN_PSMT4), uint64_t(2040) << 32 | uint64_t(5) << 48,
             uint64_t(33) | uint64_t(7) << 32},                                          // odd rows of 4 bits, wrapping
            {bitbltbuf_of(16376, 1, GSN_PSMCT24), uint64_t(2044) << 32, uint64_t(11) | uint64_t(9) << 32},
            {bitbltbuf_of(16383, 1, GSN_PSMT4HH), uint64_t(2047) << 48, uint64_t(64) | uint64_t(64) << 32},
        };
        const size_t sizes[] = {64, 64, 256, 4096, 116, 296, 2048};
        for (size_t i = 0; i < std::size(transfers); i++) {
            std::vector<uint8_t> bytes = random_bytes(sizes[i]);
            upload(transfers[i], bytes);
            upload(transfers[i], {}); // (no bytes)
        }
        store.drawn({0x7FFFFFFF, 0xFFFF, 0x3F, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 3});
        walker.drawn({0x7FFFFFFF, 0xFFFF, 0x3F, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 3});
        store.copied({~uint64_t(0), ~uint64_t(0), ~uint64_t(0)});
        walker.copied({~uint64_t(0), ~uint64_t(0), ~uint64_t(0)});
        pcr::TextureRegs regs;
        regs.tex0 = ~uint64_t(0) >> 3; // (TW and TH 15, psm 0x3F: no format)
        check(regs, 0, 0);
        regs.tex0 = tex0_of(16383, 63, GSN_PSMT4, 15, 15);
        regs.tex1 = uint64_t(7) << 2 | uint64_t(4) << 6;
        regs.miptbp1 = regs.miptbp2 = ~uint64_t(0);
        regs.clamp = 0xF;
        check(regs, 1u << 31, 1u << 31);
        regs.tex0 = tex0_of(16380, 2, GSN_PSMT4, 3, 3); // (over the 4-bit wrap above)
        regs.tex1 = 0;
        check(regs, 8, 8);
        uint64_t clut0 = tex0_of(0, 1, GSN_PSMT8, 4, 4) | uint64_t(16383) << 37 | uint64_t(1) << 55 | uint64_t(1) << 61;
        store.load_clut(clut0, 0x3FFFFF);
        walker.load_clut(clut0, 0x3FFFFF);
        gs.load_clut(clut0, 0x3FFFFF);
        store.clut_colours(~uint64_t(0), ~uint64_t(0));
        walker.clut_colours(~uint64_t(0), ~uint64_t(0));
    }

    // A stretch's reads watched in both stores, from now or until now: the same pages with the same signatures
    void watch_round() {
        if (!watching) {
            store.watch_reads();
            walker.watch_reads();
            watching = true;
            return;
        }
        if (!same_reads(store.reads_watched(), walker.reads_watched())) {
            fail(tally, "a stretch's reads are not the walking store's");
        }
        watching = false;
        tally.stretches++;
    }

    void step() {
        if (rng.one_in(40)) {
            watch_round();
        }
        uint32_t what = rng.below(100);
        if (what < 22) {
            random_upload();
        } else if (what < 30) {
            upload_again();
        } else if (what < 45) {
            place_texture();
        } else if (what < 75) {
            resolve_placed();
        } else if (what < 82) {
            resolve_anywhere();
        } else if (what < 92) {
            clut_round();
        } else if (what < 97) {
            random_draw();
        } else if (what < 99) {
            random_copy();
        } else if (rng.one_in(10)) {
            store.forget();
            walker.forget();
            gs.clut_cbp = {UINT32_MAX, UINT32_MAX}; // (a state loaded: CLD 4 and 5 load again, as the store does)
            tally.forgets++;
        }
    }
};

// Uploads only: the store's VRAM image is the reference's whole; restored into a new store, its textures are too
bool vram_round_trip(uint64_t seed) {
    Run run(seed, pcr::TextureStoreLimits{});
    for (int i = 0; i < 400; i++) {
        run.random_upload();
    }
    std::vector<uint8_t> image = run.store.vram_image();
    if (image != run.gs.vram) {
        size_t at = 0;
        while (at < image.size() && image[at] == run.gs.vram[at]) {
            at++;
        }
        printf("pcr_textures_test: seed %llu: the VRAM image differs from the GS's at byte %zu\n",
               (unsigned long long)seed, at);
        return false;
    }
    pcr::TextureStore restored, restored_walker(walking({}));
    restored.restore_vram(image);
    restored_walker.restore_vram(image);
    std::swap(run.store, restored);
    std::swap(run.walker, restored_walker);
    uint64_t failures = run.tally.failures;
    for (int i = 0; i < 300; i++) {
        run.resolve_placed();
    }
    if (run.tally.failures != failures) {
        printf("pcr_textures_test: seed %llu: a texture of the restored VRAM is not the GS's\n", (unsigned long long)seed);
        return false;
    }
    return true;
}

bool run_seed(uint64_t seed) {
    // (every other seed with small limits: chunks owning nothing and decodes let go often)
    pcr::TextureStoreLimits limits;
    if (seed % 2 == 0) {
        limits.decoded_bytes = 64 << 10;
        limits.unowned_chunk_bytes = 16 << 10;
    }
    Run run(seed, limits);
    run.edges();
    for (int i = 0; i < 6000; i++) {
        run.step();
    }
    run.edges();
    const Tally &t = run.tally;
    pcr::TextureStoreCounts c = run.store.counts();
    printf("seed %llu: %llu uploads (%llu sent again, %llu from their chunk), %llu draws, %llu copies (%llu read back as uploads), %llu read-backs, %llu forgets; textures %llu from uploads, %llu drawn, "
           "%llu not uploaded (%llu mipmapped, %llu in another format); %llu texels compared; CLUTs %llu compared (%llu "
           "CSM2, %llu of 16); store: %llu chunks kept, %llu decodes, %llu hits, %llu answered kept, %llu CLUT decodes, %llu refused; "
           "%llu stretches compared; %llu decodes of one upload as it is\n",
           (unsigned long long)seed, (unsigned long long)t.uploads, (unsigned long long)t.sent_again, (unsigned long long)t.made_again,
           (unsigned long long)t.draws,
           (unsigned long long)t.copies, (unsigned long long)t.copies_checked, (unsigned long long)t.read_backs, (unsigned long long)t.forgets, (unsigned long long)t.answers[0],
           (unsigned long long)t.answers[1], (unsigned long long)t.answers[2], (unsigned long long)t.mipmapped,
           (unsigned long long)t.other_format, (unsigned long long)t.texels, (unsigned long long)t.clut_compared,
           (unsigned long long)t.clut_csm2, (unsigned long long)t.clut_16, (unsigned long long)c.chunks_kept,
           (unsigned long long)c.decodes, (unsigned long long)c.decode_hits, (unsigned long long)c.resolves_kept,
           (unsigned long long)c.clut_decodes, (unsigned long long)c.uploads_refused, (unsigned long long)t.stretches,
           (unsigned long long)c.decodes_straight);
    Tally check = t;
    bool met_all = t.answers[0] > 100 && c.resolves_kept > 100 && t.stretches > 20 && t.answers[1] > 0 && t.answers[2] > 0 && t.mipmapped > 0 && t.other_format > 0 &&
                   t.clut_compared > 50 && t.sent_again > 0 && c.decodes_straight > 0 && t.clut_csm2 > 0 && t.clut_16 > 0 && c.uploads_refused > 0;
    if (!met_all) {
        fail(check, "a kind of answer was not met: the test tests too little");
    }
    return check.failures == 0;
}

// colour_texels: each format's TEXA and the CLUT, against the shader's rules written out by hand
bool colour_texels_rules() {
    bool ok = true;
    auto expect = [&](const char *what, uint32_t got, uint32_t want) {
        if (got != want) {
            printf("pcr_textures_test: colour_texels, %s: %08x, not %08x\n", what, got, want);
            ok = false;
        }
    };
    pcr::DecodedTexture t;
    t.kind = pcr::TexelKind::Rgba8;
    t.width_px = 4;
    t.height_px = 1;
    t.levels = 1;
    t.rgba = {0x00000000u, 0x00102030u, 0xFF000000u, 0xFF102030u};
    pcr::ClutColours none;
    const uint64_t ta0 = 0x40, ta1 = uint64_t(0x90) << 32, aem = 1u << 15;
    std::vector<uint32_t> c32 = pcr::colour_texels(t, 0x00, none, ta0 | ta1 | aem);
    expect("CT32 as it is", c32[3], 0xFF102030u);
    std::vector<uint32_t> c24 = pcr::colour_texels(t, 0x01, none, ta0 | ta1);
    expect("CT24 black, no AEM", c24[0], 0x40000000u);
    expect("CT24 colour", c24[3], 0x40102030u);
    std::vector<uint32_t> c24a = pcr::colour_texels(t, 0x31, none, ta0 | ta1 | aem);
    expect("Z24 black with AEM", c24a[0], 0x00000000u);
    expect("Z24 colour with AEM", c24a[1], 0x40102030u);
    std::vector<uint32_t> c16 = pcr::colour_texels(t, 0x02, none, ta0 | ta1 | aem);
    expect("CT16 black, bit 15 clear, AEM", c16[0], 0x00000000u);
    expect("CT16 colour, bit 15 clear", c16[1], 0x40102030u);
    expect("CT16 black, bit 15 set, AEM", c16[2], 0x90000000u);
    expect("CT16S colour, bit 15 set", pcr::colour_texels(t, 0x0A, none, ta0 | ta1)[3], 0x90102030u);
    pcr::DecodedTexture p;
    p.kind = pcr::TexelKind::Index8;
    p.width_px = 2;
    p.height_px = 2;
    p.levels = 2;
    p.level_start = {0, 4};
    p.indices = {0, 1, 255, 7, 3};
    pcr::ClutColours clut;
    for (uint32_t i = 0; i < 256; i++) {
        clut.rgba[i] = i * 0x01010101u ^ 0x80000000u;
    }
    std::vector<uint32_t> pal = pcr::colour_texels(p, 0x13, clut, ta0);
    if (pal.size() != 5) {
        printf("pcr_textures_test: colour_texels, palette: %zu texels, not 5\n", pal.size());
        return false;
    }
    expect("palette 255", pal[2], clut.rgba[255]);
    expect("palette, level 1", pal[4], clut.rgba[3]);
    return ok;
}

// pages_of against every pixel's address as gsn_vram.c has it: random rectangles of every format (the Z formats too),
// bases on a page's start and not, widths odd and 0, rectangles that wrap at 2048 and at the end of VRAM
bool pages_of_rules(uint64_t seed) {
    const uint32_t formats[] = {GSN_PSMCT32, GSN_PSMCT24, GSN_PSMCT16, GSN_PSMCT16S, GSN_PSMT8,  GSN_PSMT4,
                                GSN_PSMT8H,  GSN_PSMT4HL, GSN_PSMT4HH, GSN_PSMZ32,   GSN_PSMZ24, GSN_PSMZ16,
                                GSN_PSMZ16S};
    Rng rng{seed * 0x9E3779B97F4A7C15ull + 7};
    pcr::TextureStore store;
    for (int round = 0; round < 3000; round++) {
        pcr::VramRect r;
        r.psm = formats[rng.below(std::size(formats))];
        r.bp = rng.one_in(3) ? rng.below(0x4000) : rng.below(512) * 32;
        r.bw = rng.one_in(8) ? rng.below(64) : 1 + rng.below(16);
        r.x = rng.one_in(4) ? 2048 - rng.below(200) : rng.below(1024);
        r.y = rng.one_in(4) ? 2048 - rng.below(200) : rng.below(1024);
        r.width_px = rng.one_in(10) ? 0 : 1 + rng.below(rng.one_in(8) ? 2048 : 300);
        r.height_px = 1 + rng.below(rng.one_in(8) ? 40 : 300);
        std::bitset<512> want;
        for (uint32_t y = 0; y < r.height_px; y++) {
            for (uint32_t x = 0; x < r.width_px; x++) {
                uint32_t at = gsn_vram_offset(r.psm, r.bp, r.bw, (r.x + x) % 2048, (r.y + y) % 2048, nullptr);
                want.set(at / 8192 % 512);
            }
        }
        std::bitset<512> got = pcr::pages_of(r);
        // Alternate colour/depth-like rectangles to exercise both retained mappings. The pixel-address
        // oracle above covers formats, unaligned bases, zero widths and coordinate/VRAM wrapping.
        pcr::VramRect other = r;
        other.bp ^= 0x1000;
        auto drawn = store.drawn(r);
        store.drawn(other);
        auto drawn_again = store.drawn(r);
        if (got != want || drawn != want || drawn_again != want) {
            printf("pcr_textures_test: pages_of, seed %llu round %d: psm 0x%x bp 0x%x bw %u (%u, %u) %ux%u: %zu pages, "
                   "not %zu\n",
                   (unsigned long long)seed, round, r.psm, r.bp, r.bw, r.x, r.y, r.width_px, r.height_px, got.count(),
                   want.count());
            return false;
        }
    }
    return true;
}

// ---- The signatures and the watch of a stretch's reads ------------------------------------------
bool expect_true(bool held, const char *what) {
    if (!held) {
        printf("pcr_textures_test: %s\n", what);
    }
    return held;
}

std::vector<uint8_t> bytes_from(Rng &rng, size_t n) {
    std::vector<uint8_t> bytes(n);
    for (uint8_t &b : bytes) {
        b = uint8_t(rng.next() >> 24);
    }
    return bytes;
}

// A w x h rectangle at bp (bw 1 for a page's worth of 64 x 32 32-bit pixels) as an upload's registers
pcr::TransferRegs upload_regs(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h) {
    return {bitbltbuf_of(bp, bw, psm), 0, uint64_t(w) | uint64_t(h) << 32};
}

// Every page's signature (512 the CLUT buffer)
std::vector<uint64_t> signatures_of(const pcr::TextureStore &store) {
    std::vector<uint64_t> signatures;
    for (uint32_t p = 0; p <= 512; p++) {
        signatures.push_back(store.page_signature(p));
    }
    return signatures;
}

// The pages (512 the CLUT buffer) whose signatures differ
std::bitset<513> pages_changed(const std::vector<uint64_t> &before, const std::vector<uint64_t> &after) {
    std::bitset<513> changed;
    for (size_t p = 0; p < before.size(); p++) {
        if (before[p] != after[p]) {
            changed.set(p);
        }
    }
    return changed;
}

std::bitset<513> pages_of_list(std::initializer_list<uint32_t> list) {
    std::bitset<513> pages;
    for (uint32_t p : list) {
        pages.set(p);
    }
    return pages;
}

// An upload changes the signatures of the pages it covers only; upload again of the current owner, and draws over
// it, leave a page as it was; a different upload changes it; forget returns every page to the empty store's answer
bool signatures_of_uploads() {
    Rng rng{21};
    pcr::TextureStore store;
    const uint32_t psm = GSN_PSMCT32;
    std::vector<uint64_t> start = signatures_of(store);
    store.upload(upload_regs(5 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // page 5
    std::vector<uint64_t> uploaded = signatures_of(store);
    bool ok = expect_true(pages_changed(start, uploaded) == pages_of_list({5}), "an upload did not change exactly its pages");
    pcr::VramRect page5{5 * 32, 1, psm, 0, 0, 64, 32};
    ok = expect_true(pcr::pages_of(page5) == std::bitset<512>().set(5), "the test's rectangle is not page 5") && ok;

    store.upload_again(store.last_chunk());
    ok = expect_true(pages_changed(uploaded, signatures_of(store)).none(), "an upload again of the current owner changed a signature") && ok;

    store.drawn(page5);
    uint64_t drawn_first = store.page_signature(5);
    ok = expect_true(drawn_first != uploaded[5], "a draw over an owner did not change its page's signature") && ok;
    store.upload_again(store.last_chunk());
    ok = expect_true(store.page_signature(5) != drawn_first, "an upload again over a drawn owner did not clear the draw") && ok;
    store.drawn(page5);
    ok = expect_true(store.page_signature(5) == drawn_first, "a draw over the owner again changed its page's signature") && ok;

    store.upload(upload_regs(5 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // a different upload
    ok = expect_true(store.page_signature(5) != drawn_first, "a different upload did not change its page's signature") && ok;

    pcr::TextureStore empty;
    store.forget();
    bool as_empty = true;
    for (uint32_t p = 0; p <= 512; p++) {
        as_empty = as_empty && store.page_signature(p) == empty.page_signature(p);
    }
    return expect_true(as_empty, "forget did not return every page to the empty store's answer, the CLUT buffer included") && ok;
}

// Reusing the colour/depth address mappings must not reuse their invalidation result. Uploads between
// identical draws still become drawn surfaces, and CT24 must leave the aliased high-byte texture intact.
bool cached_draw_invalidation() {
    Rng rng{29};
    pcr::TextureStore store;
    const uint32_t bp = 5 * 32;
    const pcr::VramRect colour{bp, 1, GSN_PSMCT24, 0, 0, 64, 32};
    const pcr::VramRect depth{40 * 32, 1, GSN_PSMZ24, 0, 0, 64, 32};
    pcr::TextureRegs low, high;
    low.tex0 = tex0_of(bp, 1, GSN_PSMCT24, 6, 5);
    high.tex0 = tex0_of(bp, 1, GSN_PSMT8H, 6, 5);
    bool ok = true;
    // A rectangle covering all 512 pages fills the bounded index array exactly, including on a cache hit.
    const pcr::VramRect all_pages{0, 16, GSN_PSMCT32, 0, 0, 1024, 1024};
    ok = expect_true(store.drawn(all_pages).all() && store.drawn(all_pages).all(),
                     "full-VRAM cached draw did not cover every page") && ok;
    store.forget();
    auto bytes = bytes_from(rng, 8192);
    for (int pass = 0; pass < 4; pass++) {
        if (pass == 2) {
            // Evict both mappings, then rebuild them, without changing any pixels.
            store.drawn({1, 1, GSN_PSMCT32, 0, 0, 0, 0});
            store.drawn({2, 1, GSN_PSMCT32, 0, 0, 0, 0});
        }
        if (pass == 3) {
            store.forget();
        }
        store.upload(upload_regs(bp, 1, GSN_PSMCT32, 64, 32), bytes);
        ok = expect_true(store.resolve(low, 64, 32).source == TextureSource::FromUploads,
                         "upload between cached draws did not restore low bits") && ok;
        const auto before = signatures_of(store);
        store.drawn(colour);
        store.drawn(depth);
        store.drawn(colour);
        const auto changed = pages_changed(before, signatures_of(store));
        ok = expect_true(changed[5] && (changed & ~pages_of_list({5, 40})).none(),
                         "cached draw invalidated the wrong pages") && ok;
        ok = expect_true(store.resolve(low, 64, 32).source == TextureSource::DrawnSurface,
                         "cached draw left a stale uploaded texture") && ok;
        ok = expect_true(store.resolve(high, 64, 32).source == TextureSource::FromUploads,
                         "cached CT24 draw overwrote the high-byte alias") && ok;
    }
    // Unknown formats use the full CT32 word, including the high-byte alias.
    store.drawn({bp, 1, 0x3f, 0, 0, 64, 32});
    ok = expect_true(store.resolve(high, 64, 32).source == TextureSource::DrawnSurface,
                     "unknown draw format did not invalidate the full word") && ok;
    return ok;
}

// A stretch's reads: a resolve over two uploaded pages reads exactly those, with their signatures then; an upload
// elsewhere leaves them unchanged, an upload over one of them does not
bool watched_reads() {
    Rng rng{22};
    pcr::TextureStore store;
    const uint32_t psm = GSN_PSMCT32;
    store.upload(upload_regs(40 * 32, 1, psm, 64, 64), bytes_from(rng, 16384)); // pages 40 and 41
    store.upload(upload_regs(300 * 32, 1, psm, 64, 32), bytes_from(rng, 8192));
    std::vector<uint64_t> before = signatures_of(store);
    store.watch_reads();
    pcr::TextureRegs regs;
    regs.tex0 = tex0_of(40 * 32, 1, psm, 6, 6);
    pcr::TextureAnswer answer = store.resolve(regs, 64, 64);
    pcr::PagesRead read = store.reads_watched();
    bool ok = expect_true(answer.source == TextureSource::FromUploads, "a texture over two uploaded pages is not the uploads'");
    ok = expect_true(read.pages == pages_of_list({40, 41}), "the reads watched are not the texture's two pages") && ok;
    ok = expect_true(read.signatures[40] == before[40] && read.signatures[41] == before[41], "the reads' signatures are not then") && ok;

    store.upload(upload_regs(500 * 32, 1, psm, 64, 32), bytes_from(rng, 8192));
    ok = expect_true(store.unchanged(read), "an upload elsewhere changed the reads") && ok;
    store.upload(upload_regs(41 * 32, 1, psm, 64, 32), bytes_from(rng, 8192));
    ok = expect_true(!store.unchanged(read), "an upload over a page read left the reads unchanged") && ok;
    return ok;
}

// Reads before writes: a page written in the stretch and then read is no read of it; a page read and then written
// is one
bool read_before_write() {
    Rng rng{23};
    pcr::TextureStore store;
    const uint32_t psm = GSN_PSMCT32;
    store.upload(upload_regs(60 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // page 60, before the stretch
    uint64_t page60_then = store.page_signature(60);
    store.watch_reads();
    store.upload(upload_regs(50 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // page 50, written first
    pcr::TextureRegs over50;
    over50.tex0 = tex0_of(50 * 32, 1, psm, 6, 5);
    bool ok = expect_true(store.resolve(over50, 64, 32).source == TextureSource::FromUploads, "page 50 is not the uploads'");
    pcr::TextureRegs over60;
    over60.tex0 = tex0_of(60 * 32, 1, psm, 6, 5);
    store.resolve(over60, 64, 32);
    store.upload(upload_regs(60 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // page 60, read first, then written
    pcr::PagesRead read = store.reads_watched();
    ok = expect_true(!read.pages[50], "a page written in the stretch and then read is among its reads") && ok;
    ok = expect_true(read.pages[60] && read.signatures[60] == page60_then, "a page read and then written is not among the reads") && ok;
    ok = expect_true(!store.unchanged(read), "the write over page 60 left the reads unchanged") && ok;
    return ok;
}

// The CLUT buffer (page 512): a load that changes the mirror changes its signature, a reload that changes nothing does
// not; the colours read inside a stretch are among its reads
bool clut_signatures() {
    Rng rng{24};
    pcr::TextureStore store;
    const uint32_t cbp = 100; // (a CT32 16 x 16 CLUT at block 100)
    const uint64_t tex0 = tex0_of(0, 1, GSN_PSMT8, 4, 4) | uint64_t(cbp) << 37 | uint64_t(1) << 61; // (CLD 1)
    store.upload(upload_regs(cbp, 1, GSN_PSMCT32, 16, 16), bytes_from(rng, 1024));
    uint64_t start = store.page_signature(512);
    store.load_clut(tex0, 0);
    uint64_t loaded = store.page_signature(512);
    bool ok = expect_true(loaded != start, "a load that changed the CLUT did not change the CLUT buffer's signature");
    store.load_clut(tex0, 0);
    ok = expect_true(store.page_signature(512) == loaded, "a reload that changed nothing changed the CLUT buffer's signature") && ok;
    store.upload(upload_regs(cbp, 1, GSN_PSMCT32, 16, 16), bytes_from(rng, 1024));
    store.load_clut(tex0, 0);
    ok = expect_true(store.page_signature(512) != loaded, "a load of different entries did not change the CLUT buffer's signature") && ok;
    store.watch_reads();
    store.clut_colours(tex0, 0);
    pcr::PagesRead read = store.reads_watched();
    return expect_true(read.pages[512], "colours read in a stretch are not among its reads") && ok;
}

// A stretch that re-uploads the same chunk over owned blocks, then reads them, is unchanged right after; and the walk
// that reads a page drawn over by the last walk, re-uploads its owner and draws over it again, is unchanged too
bool reupload_in_stretch() {
    Rng rng{26};
    pcr::TextureStore store;
    const uint32_t psm = GSN_PSMCT32, page = 80;
    store.upload(upload_regs(page * 32, 1, psm, 64, 32), bytes_from(rng, 8192));
    uint64_t chunk = store.last_chunk();
    store.watch_reads();
    store.upload_again(chunk);
    pcr::TextureRegs regs;
    regs.tex0 = tex0_of(page * 32, 1, psm, 6, 5);
    bool ok = expect_true(store.resolve(regs, 64, 32).source == TextureSource::FromUploads, "the re-uploaded page is not the uploads'");
    pcr::PagesRead read = store.reads_watched();
    ok = expect_true(read.pages[page] && store.unchanged(read), "a re-upload of the same chunk over owned blocks changed the reads") && ok;

    store.drawn(pcr::VramRect{page * 32, 1, psm, 0, 0, 64, 32}); // (the last walk drew over it)
    store.watch_reads();
    store.resolve(regs, 64, 32);
    store.upload_again(chunk);
    store.drawn(pcr::VramRect{page * 32, 1, psm, 0, 0, 64, 32});
    pcr::PagesRead walk = store.reads_watched();
    return expect_true(walk.pages[page] && store.unchanged(walk), "a walk's re-upload and draw over a drawn page changed its reads") && ok;
}

// A w x h rectangle at (x, y) of a buffer at bp (bw 1: a page's 64 x 32 32-bit pixels is one page of its own)
pcr::TransferRegs upload_regs_at(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return {bitbltbuf_of(bp, bw, psm), uint64_t(x) << 32 | uint64_t(y) << 48, uint64_t(w) | uint64_t(h) << 32};
}

// The reads are per block: a page part-written in a stretch is still read by a resolve of its other blocks, and an
// upload of a block the stretch's own writes owned before is read as the blocks it owned
bool partly_written_page() {
    Rng rng{25};
    pcr::TextureStore store;
    const uint32_t psm = GSN_PSMCT32, page = 70;
    store.upload(upload_regs(page * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); // the whole page, before the stretch
    store.watch_reads();
    store.upload(upload_regs_at(page * 32, 1, psm, 0, 16, 64, 16), bytes_from(rng, 4096)); // its bottom half, written
    pcr::TextureRegs top;
    top.tex0 = tex0_of(page * 32, 1, psm, 6, 4); // its top half, the earlier upload's
    bool ok = expect_true(store.resolve(top, 64, 16).source == TextureSource::FromUploads, "the top half is not the uploads'");
    pcr::PagesRead read = store.reads_watched();
    ok = expect_true(read.pages == pages_of_list({page}), "a page part-written, read in its other blocks, is not among the reads") && ok;
    // (not unchanged yet: the stretch's own upload over the bottom half is a change to what its owners read)
    store.upload(upload_regs_at(page * 32, 1, psm, 0, 0, 64, 16), bytes_from(rng, 4096)); // outside: the top half
    ok = expect_true(!store.unchanged(read), "an upload over the top half left the reads unchanged") && ok;

    // an upload over blocks with owners reads them first: the page is among the stretch's reads, though nothing else is read
    store.watch_reads();
    store.upload(upload_regs_at(page * 32, 1, psm, 0, 0, 64, 16), bytes_from(rng, 4096));
    pcr::PagesRead written_over = store.reads_watched();
    return expect_true(written_over.pages[page], "an upload over owned blocks did not read them first") && ok;
}

// ---- Resolve's answers kept ---------------------------------------------------------------------
// The same question again is answered kept while its pages answer the same, and walked once one changed: the answer
// every time the walking store's
bool kept_answers() {
    Rng rng{27};
    pcr::TextureStore store, walker(walking({}));
    const uint32_t psm = GSN_PSMCT32, page = 90;
    bool ok = true;
    auto both = [&](auto &&call) {
        call(store);
        call(walker);
    };
    auto ask = [&](const pcr::TextureRegs &regs, const char *what) {
        pcr::TextureAnswer a = store.resolve(regs, 64, 32), w = walker.resolve(regs, 64, 32);
        ok = expect_true(a.source == w.source && a.key == w.key && a.missing.block == w.missing.block, what) && ok;
        return a.source;
    };
    auto kept_since = [&](uint64_t before) {
        return store.counts().resolves_kept - before;
    };
    std::vector<uint8_t> bytes = bytes_from(rng, 8192);
    both([&](pcr::TextureStore &s) { s.upload(upload_regs(page * 32, 1, psm, 64, 32), bytes); });
    uint64_t chunk = store.last_chunk();
    pcr::TextureRegs regs;
    regs.tex0 = tex0_of(page * 32, 1, psm, 6, 5);

    uint64_t kept = store.counts().resolves_kept;
    ok = expect_true(ask(regs, "the first answer is not the walk's") == TextureSource::FromUploads, "an uploaded page is not the uploads'") && ok;
    ask(regs, "the same question again is not the walk's answer");
    ok = expect_true(kept_since(kept) == 1, "the same question again was not answered kept") && ok;

    kept = store.counts().resolves_kept;
    both([&](pcr::TextureStore &s) { s.upload(upload_regs(400 * 32, 1, psm, 64, 32), bytes_from(rng, 8192)); });
    ask(regs, "after an upload elsewhere, not the walk's answer");
    ok = expect_true(kept_since(kept) == 1, "an upload elsewhere turned the kept answer away") && ok;

    kept = store.counts().resolves_kept;
    both([&](pcr::TextureStore &s) { s.upload_again(chunk); });
    ask(regs, "after the same chunk again over itself, not the walk's answer");
    ok = expect_true(kept_since(kept) == 1, "the same chunk again over itself turned the kept answer away") && ok;

    kept = store.counts().resolves_kept;
    std::vector<uint8_t> other = bytes_from(rng, 4096);
    both([&](pcr::TextureStore &s) { s.upload(upload_regs_at(page * 32, 1, psm, 0, 16, 64, 16), other); });
    ask(regs, "after a different upload into the page, not the walk's answer");
    ok = expect_true(kept_since(kept) == 0, "a different upload into the page read was answered kept") && ok;

    kept = store.counts().resolves_kept;
    both([&](pcr::TextureStore &s) { s.drawn(pcr::VramRect{page * 32, 1, psm, 0, 0, 64, 32}); });
    ok = expect_true(ask(regs, "after a draw over the page, not the walk's answer") == TextureSource::DrawnSurface,
                     "a page drawn over is not DrawnSurface") && ok;
    ok = expect_true(kept_since(kept) == 0, "a draw over the page read was answered kept") && ok;
    ask(regs, "a DrawnSurface answer asked again is not the walk's");
    ok = expect_true(kept_since(kept) == 1, "a DrawnSurface answer asked again was not kept") && ok;

    kept = store.counts().resolves_kept;
    both([&](pcr::TextureStore &s) { s.upload(upload_regs(page * 32, 1, psm, 64, 32), bytes); });
    ok = expect_true(ask(regs, "after the page uploaded again, not the walk's answer") == TextureSource::FromUploads,
                     "a drawn page uploaded whole again is not the uploads'") && ok;
    ok = expect_true(kept_since(kept) == 0, "the page uploaded again over a draw was answered kept") && ok;

    // a page no upload owns: NotUploaded, then drawn into, DrawnSurface (its owners did not change, its draw marks did)
    pcr::TextureRegs empty;
    empty.tex0 = tex0_of(200 * 32, 1, psm, 6, 5);
    ok = expect_true(ask(empty, "a page never uploaded is not the walk's answer") == TextureSource::NotUploaded,
                     "a page never uploaded is not NotUploaded") && ok;
    both([&](pcr::TextureStore &s) { s.drawn(pcr::VramRect{200 * 32, 1, psm, 0, 0, 64, 32}); });
    ok = expect_true(ask(empty, "a page drawn into is not the walk's answer") == TextureSource::DrawnSurface,
                     "a page no upload owns, drawn into, is not DrawnSurface") && ok;

    // watched: a kept answer notes the blocks the walk read
    both([&](pcr::TextureStore &s) { s.watch_reads(); });
    kept = store.counts().resolves_kept;
    ask(regs, "a kept answer while watched is not the walk's");
    ok = expect_true(kept_since(kept) == 1, "the answer while watched was not kept") && ok;
    ok = expect_true(same_reads(store.reads_watched(), walker.reads_watched()), "a kept answer's reads are not the walk's") && ok;

    // forget: nothing kept
    both([&](pcr::TextureStore &s) { s.forget(); });
    kept = store.counts().resolves_kept;
    ask(regs, "after forget, not the walk's answer");
    return expect_true(kept_since(kept) == 0, "an answer kept from before forget was used") && ok;
}

// ---- A read-back part drawn over (issue 245) ------------------------------------------------------
// The effects' area as King's Field IV has it: uploaded whole (the effects' textures sent each frame), a picture copied
// over all of it (a map change's), then sfx.tmx's textures uploaded into most of it, but not all; then read back
// whole, as Effect_CaptureTextures reads it. read_back refuses it (part is the draw's); read_back_uploads gives the
// textures uploaded since the draw as the GS has them, and zeroes where only the draw is.
bool read_back_part_drawn() {
    Rng rng{31};
    pcr::TextureStore store;
    const uint32_t bp = 0x2E40, bw = 2, psm = GSN_PSMCT32, w = 128, h = 64; // (8 KB pages: 2 wide, 2 high)
    const uint32_t textures_h = 48;                                         // the textures: the top 48 rows of 64
    bool ok = true;
    store.upload(upload_regs(bp, bw, psm, w, h), bytes_from(rng, size_t(w) * h * 4));
    store.drawn(pcr::VramRect{bp, bw, psm, 0, 0, w, h});
    std::vector<uint8_t> textures = bytes_from(rng, size_t(w) * textures_h * 4);
    store.upload(upload_regs(bp, bw, psm, w, textures_h), textures);

    const pcr::TransferRegs whole{bitbltbuf_of(bp, bw, psm) >> 32, 0, uint64_t(w) | uint64_t(h) << 32};
    std::vector<uint8_t> out;
    ok = expect_true(!store.read_back(whole, out), "a read-back part drawn over was answered whole") && ok;
    ok = expect_true(store.read_back_uploads(whole, out), "a read-back part drawn over had no answer from its uploads") && ok;
    ok = expect_true(out.size() == size_t(w) * h * 4, "the read-back's answer is not the rectangle's size") && ok;
    if (out.size() != size_t(w) * h * 4) {
        return false;
    }
    // (PSMCT32 read back row by row, as it was uploaded)
    ok = expect_true(std::equal(textures.begin(), textures.end(), out.begin()),
                     "the textures uploaded since the draw are not what was read back") && ok;
    ok = expect_true(std::all_of(out.begin() + textures.size(), out.end(), [](uint8_t b) { return b == 0; }),
                     "where only the draw is, the read-back is not zeroes") && ok;
    ok = expect_true(store.counts().read_backs_uploads == 1, "read_back_uploads' answer not counted") && ok;

    // nothing of it the uploads': no answer
    store.drawn(pcr::VramRect{bp, bw, psm, 0, 0, w, h});
    return expect_true(!store.read_back_uploads(whole, out) && out.empty(), "a read-back all drawn over was answered") &&
           ok;
}

} // namespace

// upload_known answers as upload does: two stores given the same uploads, one by upload and one by upload_known (a
// block's id always the same bytes, its place sometimes moved), with draws over them and chunks let go (a small cap on
// the unowned), have the same VRAM and resolve the same textures
bool known_uploads_same(uint64_t seed) {
    Rng rng{seed * 7919 + 3};
    pcr::TextureStoreLimits limits;
    limits.unowned_chunk_bytes = 64 * 1024; // (chunks let go: upload_known's fallback)
    pcr::TextureStore plain(limits), known(limits);
    struct Block {
        std::vector<uint8_t> bytes;
        uint32_t w = 0, h = 0, psm = 0;
    };
    std::vector<Block> blocks;
    const uint32_t psms[] = {GSN_PSMCT32, GSN_PSMT8, GSN_PSMT4, GSN_PSMCT16};
    for (int b = 0; b < 12; b++) {
        Block k;
        k.psm = psms[rng.below(4)];
        k.w = 16u << rng.below(3);
        k.h = 8u << rng.below(3);
        k.bytes = bytes_from(rng, k.w * k.h * uint32_t(gsn_psm_bits(k.psm)) / 8);
        blocks.push_back(std::move(k));
    }
    bool ok = true;
    for (int step = 0; step < 400 && ok; step++) {
        const uint32_t id = rng.below(uint32_t(blocks.size()));
        const Block &k = blocks[id];
        const uint32_t page = 20 + rng.below(6) * 4; // (a few places, overlapping as blocks move between them)
        const pcr::TransferRegs regs = upload_regs(page * 32, 2, k.psm, k.w, k.h);
        ok = expect_true(plain.upload(regs, k.bytes) == known.upload_known(regs, k.bytes, id + 1),
                         "upload_known took an upload upload did not") && ok;
        if (rng.one_in(9)) {
            const pcr::VramRect over{(20 + rng.below(24)) * 32, 1, GSN_PSMCT32, 0, 0, 64, 32};
            plain.drawn(over);
            known.drawn(over);
        }
        pcr::TextureRegs t;
        t.tex0 = tex0_of(page * 32, 2, k.psm, 4 + rng.below(3), 3 + rng.below(3));
        const pcr::TextureAnswer a = plain.resolve(t, 0, 0), b = known.resolve(t, 0, 0);
        ok = expect_true(a.source == b.source, "upload_known resolved another source") && ok;
        if (a.texture && b.texture) {
            ok = expect_true(a.texture->rgba == b.texture->rgba && a.texture->indices == b.texture->indices,
                             "upload_known resolved other texels") && ok;
        }
        if (step % 50 == 49) {
            ok = expect_true(plain.vram_image() == known.vram_image(), "upload_known made another VRAM") && ok;
        }
    }
    const pcr::TextureStoreCounts c = known.counts();
    ok = expect_true(c.uploads_known == 400 && c.uploads_known_again > 0 && c.uploads_known_again < 400,
                     "upload_known never made an upload again from its chunk, or never fell back") && ok;
    return ok;
}

// Uploads given together, each with the blocks still its own (BlocksHeld), are the same uploads given whole: two stores,
// some uploads over whole blocks at a few overlapping places, draws between the lots
bool held_blocks_same(uint64_t seed) {
    Rng rng{seed * 104729 + 11};
    pcr::TextureStoreLimits limits;
    limits.unowned_chunk_bytes = 64 * 1024;
    pcr::TextureStore plain(limits), held(limits);
    const uint32_t psms[] = {GSN_PSMCT32, GSN_PSMT8, GSN_PSMT4, GSN_PSMCT16};
    std::vector<uint32_t> owner(16384, 0);
    uint32_t id = 0;
    bool ok = true;
    for (int lot = 0; lot < 60 && ok; lot++) {
        struct Waiting {
            pcr::TransferRegs regs;
            std::vector<uint8_t> bytes;
            uint32_t id = 0;
            bool any = false;
        };
        std::vector<Waiting> waiting;
        for (uint32_t n = 1 + rng.below(8); n > 0; n--) {
            const uint32_t psm = psms[rng.below(4)], w = 32u << rng.below(3), h = 16u << rng.below(3);
            Waiting one;
            one.regs = upload_regs((20 + rng.below(6)) * 32, 2, psm, w, h);
            one.bytes = bytes_from(rng, w * h * uint32_t(gsn_psm_bits(psm)) / 8);
            one.id = ++id;
            for (uint32_t y = 0; y < h; y += 8) {
                for (uint32_t x = 0; x < w; x += 8) {
                    owner[gsn_vram_offset(psm, uint32_t(one.regs.bitbltbuf >> 32 & 0x3FFF), 2, x, y, nullptr) / 256 % 16384] = id;
                }
            }
            waiting.push_back(std::move(one));
        }
        for (const Waiting &w : waiting) {
            plain.upload(w.regs, w.bytes);
            if (std::find(owner.begin(), owner.end(), w.id) != owner.end()) { // (one that holds none is not given at all)
                const pcr::BlocksHeld mine = {owner.data(), w.id};
                held.upload_known(w.regs, w.bytes, w.id, nullptr, &mine);
            }
        }
        if (rng.one_in(4)) {
            const pcr::VramRect over{(20 + rng.below(8)) * 32, 1, GSN_PSMCT32, 0, 0, 64, 32};
            plain.drawn(over);
            held.drawn(over);
        }
        for (int t = 0; t < 6; t++) {
            pcr::TextureRegs r;
            r.tex0 = tex0_of((20 + rng.below(6)) * 32, 2, psms[rng.below(4)], 4 + rng.below(3), 3 + rng.below(3));
            const pcr::TextureAnswer a = plain.resolve(r, 0, 0), b = held.resolve(r, 0, 0);
            ok = expect_true(a.source == b.source, "uploads with the blocks they hold resolved another source") && ok;
            if (a.texture && b.texture) {
                ok = expect_true(a.texture->rgba == b.texture->rgba && a.texture->indices == b.texture->indices,
                                 "uploads with the blocks they hold resolved other texels") && ok;
            }
        }
        ok = expect_true(plain.vram_image() == held.vram_image(), "uploads with the blocks they hold made another VRAM") && ok;
    }
    return ok;
}

// Whole blocks read and written at once (gsn_vram_read_indices_rect, gsn_vram_write_blocks) as texel by texel
bool whole_blocks_same(uint64_t seed) {
    std::mt19937_64 rng(seed * 77 + 5);
    std::vector<uint8_t> vram(GSN_VRAM_BYTES), data(256 * 256 * 4);
    for (uint8_t &b : vram) {
        b = uint8_t(rng());
    }
    for (uint8_t &b : data) {
        b = uint8_t(rng());
    }
    for (int n = 0; n < 60; n++) {
        static const uint32_t psms[] = {GSN_PSMT8, GSN_PSMT4, GSN_PSMT8, GSN_PSMT4, GSN_PSMT8H};
        const uint32_t psm = psms[rng() % 5], bp = uint32_t(rng() % 16384), bw = uint32_t(1 + rng() % 12);
        const uint32_t w = 1u << (3 + rng() % 7), h = 1u << (3 + rng() % 7);
        std::vector<uint8_t> got(size_t(w) * h, 0xEE);
        gsn_vram_read_indices_rect(vram.data(), psm, bp, bw, w, h, got.data());
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                if (got[size_t(y) * w + x] != uint8_t(gsn_vram_read(vram.data(), psm, bp, bw, x, y))) {
                    printf("PSM 0x%x BP %u BW %u %ux%u: texel %u,%u read as another\n", psm, bp, bw, w, h, x, y);
                    return false;
                }
            }
        }
    }
    for (int n = 0; n < 60; n++) {
        static const uint32_t psms[] = {GSN_PSMCT32, GSN_PSMCT32, GSN_PSMZ32, GSN_PSMCT24, GSN_PSMT8};
        const uint32_t psm = psms[rng() % 5], bp = uint32_t(rng() % 16384), bw = uint32_t(1 + rng() % 8);
        const uint32_t step = rng() % 4 ? 8 : 1, w = uint32_t(1 + rng() % (bw * 64 / 8)) * 8 / step, h = uint32_t(1 + rng() % 200);
        const uint32_t x0 = uint32_t(rng() % 4) * step, y0 = uint32_t(rng() % 9) * step;
        const uint64_t bitbltbuf = uint64_t(bp) << 32 | uint64_t(bw) << 48 | uint64_t(psm) << 56;
        const uint64_t trxpos = uint64_t(x0) << 32 | uint64_t(y0) << 48, trxreg = uint64_t(w) | uint64_t(h) << 32;
        const size_t whole = (size_t(w) * h * uint32_t(gsn_psm_bits(psm)) + 7) / 8;
        const size_t bytes = std::min<size_t>(rng() % 3 ? whole : 1 + rng() % whole, data.size());
        std::vector<uint32_t> blocks(16384 / 32);
        for (uint32_t &b : blocks) {
            b = uint32_t(rng());
        }
        std::vector<uint8_t> want = vram, got = vram;
        // (as they are sent, one pixel after another; then the blocks not asked for as they were)
        GsnUpload u;
        gsn_upload_begin(&u, bitbltbuf, trxpos, trxreg);
        const size_t pixels = bytes * 8 / uint32_t(gsn_psm_bits(psm));
        gsn_upload_data(&u, want.data(), data.data(), (pixels * uint32_t(gsn_psm_bits(psm)) + 7) / 8, nullptr, nullptr);
        for (uint32_t b = 0; b < 16384; b++) {
            if (!(blocks[b / 32] >> (b % 32) & 1)) {
                memcpy(&want[size_t(b) * 256], &vram[size_t(b) * 256], 256);
            }
        }
        gsn_vram_write_blocks(got.data(), bitbltbuf, trxpos, trxreg, data.data(), bytes, blocks.data());
        if (got != want) {
            printf("PSM 0x%x BP %u BW %u at %u,%u %ux%u, %zu bytes: written otherwise\n", psm, bp, bw, x0, y0, w, h, bytes);
            return false;
        }
    }
    return true;
}

// ---- Which upload wrote each block last (block_owners.h) --------------------------------------------
std::vector<pcr::BlockOwners::Bytes> owners_blocks; // (the known blocks' bytes by id; null: forgotten)
pcr::BlockOwners::Bytes owners_bytes_of(uint32_t block) {
    return block < owners_blocks.size() ? owners_blocks[block] : nullptr;
}

pcr::BlockOwners::Rect &rect_written(pcr::BlockOwners &o, const pcr::TransferRegs &t) {
    return o.rect(field(t.bitbltbuf, 32, 14), field(t.bitbltbuf, 48, 6), field(t.bitbltbuf, 56, 6), field(t.trxpos, 32, 11),
                  field(t.trxpos, 48, 11), field(t.trxreg, 0, 12), field(t.trxreg, 32, 12));
}

pcr::BlockOwners::Rect &rect_copied(pcr::BlockOwners &o, const pcr::TransferRegs &t) {
    return o.rect(field(t.bitbltbuf, 0, 14), field(t.bitbltbuf, 16, 6), field(t.bitbltbuf, 24, 6), field(t.trxpos, 0, 11),
                  field(t.trxpos, 16, 11), field(t.trxreg, 0, 12), field(t.trxreg, 32, 12));
}

// A store behind its table, used as the Vita's renderer uses the two (vita_gs.cpp's uploaded, local_copied, bind)
struct OwnedStore {
    pcr::TextureStore store;
    pcr::BlockOwners owners;
    // what a texture or a palette was when its signature was first met: its texels, or none (not the uploads')
    std::map<std::array<uint64_t, 3>, std::pair<bool, std::vector<uint32_t>>> seen;
    uint64_t met_again = 0, resolved = 0;
    // (textures and palettes read straight from the uploads where they can be, the store given nothing for them)
    const bool straight;
    uint64_t straight_textures = 0, straight_palettes = 0;
    pcr::BlockUploads from;
    pcr::StraightTexels texels;

    explicit OwnedStore(bool by_place, bool straight = false)
        : owners(store, owners_bytes_of, by_place, straight), straight(straight) {}

    // (true: the blocks held it already)
    bool upload(const pcr::TransferRegs &t, const std::vector<uint8_t> &bytes, uint32_t block, uint64_t bytes_name) {
        pcr::BlockOwners::Rect &r = rect_written(owners, t);
        const uint64_t name = pcr::BlockOwners::upload_name(bytes_name, t);
        if (owners.holds(r, name)) {
            return true;
        }
        owners.upload(r, t, name, block, bytes.size(),
                      block != pcr::BlockOwners::kNoBlock ? nullptr : std::make_shared<const std::vector<uint8_t>>(bytes));
        return false;
    }
    bool copy(const pcr::TransferRegs &t) {
        pcr::BlockOwners::Rect &from = rect_copied(owners, t), &to = rect_written(owners, t);
        const uint64_t name = owners.copy_name(from, to, t);
        if (to.whole && owners.holds(to, name)) {
            return true;
        }
        if (owners.copies_full()) {
            owners.flush();
        }
        owners.copy(from, to, t, name);
        return false;
    }
    void upload_unnamed(const pcr::TransferRegs &t, const std::vector<uint8_t> &bytes) {
        owners.flush();
        store.upload(t, bytes);
        owners.write_unnamed(rect_written(owners, t));
    }
    // The texture's texels (first: none, not the uploads'), and its signature
    std::pair<bool, std::vector<uint32_t>> &texture(uint64_t tex0, uint64_t &signature) {
        const uint32_t w = 1u << field(tex0, 26, 4), h = 1u << field(tex0, 30, 4);
        signature = owners.signature(owners.rect(field(tex0, 0, 14), field(tex0, 14, 6), field(tex0, 20, 6), 0, 0, w, h));
        const auto [found, made] = seen.try_emplace({tex0, 0, signature});
        if (!made) {
            met_again++;
            return found->second;
        }
        resolved++;
        pcr::BlockOwners::Rect &r = owners.rect(field(tex0, 0, 14), field(tex0, 14, 6), field(tex0, 20, 6), 0, 0, w, h);
        if (straight && owners.uploads_of(r, from) && texels.plan(field(tex0, 20, 6), w, h, r.at, from)) {
            straight_textures++;
            const size_t unit = texels.indexed() ? 1 : 4, stride = w * unit + 24;
            std::vector<uint8_t> out(stride * h);
            texels.write(out.data(), stride, 0);
            found->second.first = true;
            for (uint32_t i = 0; i < w * h; i++) {
                uint32_t v = 0;
                memcpy(&v, &out[i / w * stride + i % w * unit], unit);
                found->second.second.push_back(v);
            }
            return found->second;
        }
        owners.flush();
        pcr::TextureRegs regs;
        regs.tex0 = tex0;
        const pcr::TextureAnswer a = store.resolve(regs, w, h);
        found->second.first = a.source == TextureSource::FromUploads && a.texture;
        if (found->second.first) {
            found->second.second = a.texture->kind == pcr::TexelKind::Rgba8
                                       ? a.texture->rgba
                                       : std::vector<uint32_t>(a.texture->indices.begin(), a.texture->indices.end());
        }
        return found->second;
    }
    std::pair<bool, std::vector<uint32_t>> &palette(uint64_t tex0, uint64_t &signature) {
        const bool all = field(tex0, 20, 6) == GSN_PSMT8;
        signature = owners.signature(owners.rect(field(tex0, 37, 14), 1, field(tex0, 51, 4), 0, 0, all ? 16 : 8, all ? 16 : 2));
        const auto [found, made] = seen.try_emplace({tex0, 1, signature});
        if (!made) {
            met_again++;
            return found->second;
        }
        resolved++;
        pcr::BlockOwners::Rect &r = owners.rect(field(tex0, 37, 14), 1, field(tex0, 51, 4), 0, 0, all ? 16 : 8, all ? 16 : 2);
        std::array<uint32_t, 256> pixels{};
        if (straight && owners.uploads_of(r, from) && pcr::straight_palette(field(tex0, 51, 4), all, r.at, from, pixels)) {
            straight_palettes++;
            store.load_clut_pixels(tex0, pixels);
        } else {
            owners.flush();
            store.load_clut(tex0, 0);
        }
        const pcr::ClutColours c = store.clut_colours(tex0, 0x8000000080ull);
        found->second.first = c.from_uploads;
        if (c.from_uploads) {
            found->second.second.assign(c.rgba.begin(), c.rgba.end());
        }
        return found->second;
    }
};

// What by place is for, over all the seeds: most keys met before, fewer blocks written. (One run alone may have more
// keys new than kept, or as many blocks written as by block)
struct OwnersTotal {
    uint64_t keys_kept = 0, keys_new = 0, blocks_by_place = 0, blocks_by_block = 0;
} owners_total;

bool block_owners_same(uint64_t seed, bool everything_uploaded) {
    Rng rng{seed * 15485863 + 7};
    constexpr uint32_t FIRST = 100 * 32, PAGES = 40; // (the memory they are all in)
    OwnedStore place(true), block(false), direct(true, true);
    Rng rng_direct{seed * 15485863 + 11}; // (its own, so that a seed plays the same with the third store as without)
    ReferenceGs gs;
    owners_blocks.assign(1, nullptr);
    struct Content {
        std::vector<uint8_t> bytes;
        uint32_t id; // (known, or kNoBlock)
        uint64_t name;
    };
    struct Target {
        pcr::TransferRegs regs;
        std::vector<Content> contents;
    };
    std::vector<Target> targets;
    uint64_t names = 0;
    auto content = [&](size_t n, bool known) {
        Content c{bytes_from(rng, n), pcr::BlockOwners::kNoBlock, 0};
        if (known) {
            c.id = uint32_t(owners_blocks.size());
            owners_blocks.push_back(std::make_shared<const std::vector<uint8_t>>(c.bytes));
            c.name = c.id;
        } else {
            c.name = ++names | uint64_t(1) << 63;
        }
        return c;
    };
    auto target = [&](uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool known) {
        Target t;
        t.regs = upload_regs_at(bp, bw, psm, x, y, w, h);
        for (uint32_t n = 1 + rng.below(3); n > 0; n--) {
            t.contents.push_back(content(size_t(w) * h * uint32_t(gsn_psm_bits(psm)) / 8, known));
        }
        targets.push_back(std::move(t));
    };
    // packs, two at one place and others over their edges
    target(FIRST, 2, GSN_PSMCT32, 0, 0, 128, 320, true);
    target(FIRST + 20 * 32, 2, GSN_PSMCT32, 0, 0, 128, 320, true);
    target(FIRST + rng.below(24) * 32, 2, GSN_PSMCT32, 0, 0, 128, 32 + 32 * rng.below(6), true);
    target(FIRST + rng.below(24 * 32), 1, GSN_PSMCT32, 0, 0, 64, 8 + 8 * rng.below(12), true);
    // models' textures, whole blocks of their formats
    for (int n = 0; n < 8; n++) {
        const uint32_t psm = rng.one_in(3) ? GSN_PSMT4 : rng.one_in(4) ? GSN_PSMCT16 : GSN_PSMT8;
        target(FIRST + rng.below(28) * 32 + (rng.one_in(3) ? rng.below(32) : 0), 2, psm, 0, 0, 32u << rng.below(3),
               32u << rng.below(3), !rng.one_in(5));
    }
    // palettes: of 256 colours side by side, and of 16, four to a block and over one of those
    const uint32_t cluts = FIRST + 38 * 32;
    for (uint32_t n = 0; n < 6; n++) {
        target(cluts + n * 4, 1, GSN_PSMCT32, 0, 0, 16, 16, true);
    }
    for (uint32_t n = 0; n < 6; n++) {
        target(cluts + 16 + rng.below(8), 1, GSN_PSMCT32, 0, 2 * rng.below(4), 8, 2, rng.one_in(2));
    }
    // a texture in the middle of a buffer, off its blocks
    target(FIRST + rng.below(20) * 32, 2, GSN_PSMT8, 1 + rng.below(30), 1 + rng.below(30), 20 + rng.below(40), 20 + rng.below(40), false);
    // four pages written in halves, and in three parts: a texture over all four is across what two of them wrote, or
    // has a third's in the middle
    const uint32_t across = FIRST + 32 * 32;
    for (const auto &[page, pages] : {std::pair{0u, 2u}, {2u, 2u}, {0u, 1u}, {1u, 2u}, {3u, 1u}}) {
        for (int twice = 0; twice < 2; twice++) {
            target(across + page * 32, 1, GSN_PSMCT32, 0, 0, 64, 32 * pages, true);
        }
    }

    // what is read
    std::vector<uint64_t> textures, palettes;
    for (int n = 0; n < 4; n++) { // (and across the two packs)
        textures.push_back(tex0_of(across, 2, GSN_PSMT8, 7, 8));
        textures.push_back(tex0_of(FIRST + 18 * 32, 2, GSN_PSMT8, 7, 8));
    }
    for (int n = 0; n < 24; n++) {
        const Target &t = targets[rng.below(12)];
        const uint32_t dbp = field(t.regs.bitbltbuf, 32, 14), psm = field(t.regs.bitbltbuf, 56, 6);
        const uint32_t read = psm == GSN_PSMCT32 && rng.one_in(2) ? uint32_t(GSN_PSMT8) : psm;
        textures.push_back(tex0_of(dbp + (rng.one_in(2) ? rng.below(6) * 32 : 0), 2, read, 4 + rng.below(4), 4 + rng.below(4)));
    }
    for (uint32_t n = 0; n < 6; n++) {
        palettes.push_back(uint64_t(GSN_PSMT8) << 20 | uint64_t(cluts + n * 4) << 37 | uint64_t(1) << 61);
        palettes.push_back(uint64_t(GSN_PSMT4) << 20 | uint64_t(cluts + 16 + rng.below(8)) << 37 | uint64_t(1) << 61);
    }

    bool ok = true;
    uint64_t same = 0, uploads = 0, copies = 0, copies_same = 0, unnamed = 0, compared = 0, forgotten = 0;
    // (the rectangles let go now and then, in the last scenes: by place what is there already may then be taken for
    // something else, never the other way round)
    bool tidied = false;
    uint64_t blocks_by_place = 0, blocks_by_block = 0; // (written until then: letting go costs by place some again)
    auto agree = [&](bool a, bool b) { return a == b || (tidied && b && !a); };
    std::map<std::array<uint64_t, 3>, uint64_t> to_block, to_place; // (a signature by place, the one by block)
    auto send = [&](const pcr::TransferRegs &regs, const Content &c) {
        uploads++;
        const bool a = place.upload(regs, c.bytes, c.id, c.name), b = block.upload(regs, c.bytes, c.id, c.name);
        ok = expect_true(agree(direct.upload(regs, c.bytes, c.id, c.name), b), "block_owners: an upload the same as what was there, straight") && ok;
        ok = expect_true(agree(a, b), "block_owners: an upload the same as what was there by place, not by block (or the other way)") && ok;
        same += a;
        gs.upload(regs, c.bytes);
    };
    if (everything_uploaded) {
        const pcr::TransferRegs all = upload_regs(FIRST, 2, GSN_PSMCT32, 128, PAGES / 2 * 32);
        send(all, content(size_t(PAGES) * 8192, true));
    }
    struct Op {
        uint32_t kind, a, b;
        pcr::TransferRegs regs;
    };
    auto random_op = [&] {
        Op op{rng.below(100), 0, 0, {}};
        if (op.kind < 40) {
            op.a = rng.below(uint32_t(targets.size()));
            op.b = rng.below(uint32_t(targets[op.a].contents.size()));
        } else if (op.kind < 78) {
            op.a = rng.below(uint32_t(textures.size()));
        } else if (op.kind < 87) {
            op.a = rng.below(uint32_t(palettes.size()));
        } else if (op.kind < 99) {
            // (a water's texture copied to a spare place and back a pixel further: whole blocks and not)
            const uint32_t from = FIRST + rng.below(20) * 32, to = FIRST + rng.below(20) * 32;
            const uint32_t off = rng.one_in(2) ? 0 : 1 + rng.below(9);
            op.regs.bitbltbuf = uint64_t(from) | uint64_t(2) << 16 | uint64_t(GSN_PSMT8) << 24 | bitbltbuf_of(to, 2, GSN_PSMT8);
            op.regs.trxpos = uint64_t(off) << 32 | uint64_t(rng.one_in(3) ? 16 : 0);
            op.regs.trxreg = uint64_t(64) | uint64_t(16u << rng.below(3)) << 32;
        }
        return op;
    };
    for (int scene = 0; scene < 5 && ok; scene++) {
        if (scene == 3) {
            blocks_by_place = place.owners.counts().settled_blocks;
            blocks_by_block = block.owners.counts().settled_blocks;
        }
        std::vector<Op> frame;
        for (int n = 0; n < 40; n++) {
            frame.push_back(random_op());
        }
        // (each kind met in every run: a copy and a picture with no name in the first scene; none of either in the last)
        for (uint32_t kind : {87u, 99u}) {
            Op op = random_op();
            while (op.kind < 87 || (op.kind == 99) != (kind == 99)) {
                op = random_op();
            }
            if (scene == 0) {
                frame[rng.below(uint32_t(frame.size()))] = op;
            }
        }
        if (scene == 4) {
            std::erase_if(frame, [](const Op &op) { return op.kind >= 87; });
        }
        for (int again = 0; again < 7 && ok; again++) {
            if (again >= 4) { // (the first ones the same; then a thing or two different each time)
                frame[rng.below(uint32_t(frame.size()))] = random_op();
            }
            for (const Op &op : frame) {
                if (op.kind < 40) {
                    send(targets[op.a].regs, targets[op.a].contents[op.b]);
                } else if (op.kind < 87) {
                    const bool colours = op.kind >= 78;
                    const uint64_t tex0 = colours ? palettes[op.a] : textures[op.a];
                    uint64_t sa = 0, sb = 0;
                    const auto &a = colours ? place.palette(tex0, sa) : place.texture(tex0, sa);
                    const auto &b = colours ? block.palette(tex0, sb) : block.texture(tex0, sb);
                    ok = expect_true(sa != 0 && sb != 0, "block_owners: a signature of 0") && ok;
                    ok = expect_true(to_block.try_emplace({tex0, colours, sa}, sb).first->second == sb &&
                                         to_place.try_emplace({tex0, colours, sb}, sa).first->second == sa,
                                     "block_owners: two signatures by place for one by block, or one for two") && ok;
                    // (with rectangles let go, an upload there already is given to the store once more by place: that has it
                    // again after a copy as below, by block it stays drawn over)
                    ok = expect_true(a == b || (a.first && !b.first && tidied && !everything_uploaded),
                                     "block_owners: other texels by place than by block") && ok;
                    uint64_t sd = 0;
                    const auto &d = colours ? direct.palette(tex0, sd) : direct.texture(tex0, sd);
                    ok = expect_true(sd == sa || tidied, "block_owners: another signature with the textures read straight") && ok;
                    // (a copy of what was never uploaded: the store takes the whole 8 KB page it writes to as drawn over,
                    // and has no texture for an upload in the page's other blocks. Read straight, that is the GS's
                    // memory's: held against it below)
                    ok = expect_true(a == d || (!a.first && d.first && !everything_uploaded),
                                     "block_owners: other texels straight from the uploads") && ok;
                    if (!d.first) {
                        ok = expect_true(!everything_uploaded, "block_owners: a texture over uploads that is not theirs") && ok;
                        continue;
                    }
                    compared++;
                    if (colours) {
                        gs.load_clut(tex0, 0);
                        const auto want = gs.clut_colours(tex0, 0x8000000080ull);
                        ok = expect_true(std::equal(want.begin(), want.end(), d.second.begin(), d.second.end()),
                                         "block_owners: a palette's signature stands for other colours") && ok;
                        continue;
                    }
                    const uint32_t psm = field(tex0, 20, 6), w = 1u << field(tex0, 26, 4), h = 1u << field(tex0, 30, 4);
                    bool right = d.second.size() == size_t(w) * h;
                    for (uint32_t y = 0; y < h && right; y++) {
                        for (uint32_t x = 0; x < w && right; x++) {
                            right = d.second[size_t(y) * w + x] == gs.texel(psm, field(tex0, 0, 14), field(tex0, 14, 6), x, y);
                        }
                    }
                    ok = expect_true(right, "block_owners: a texture's signature stands for other texels") && ok;
                } else if (op.kind < 99) {
                    copies++;
                    const bool a = place.copy(op.regs), b = block.copy(op.regs);
                    direct.copy(op.regs);
                    ok = expect_true(agree(a, b), "block_owners: a copy the same as what was there by place, not by block") && ok;
                    copies_same += a;
                    gsn_vram_copy(gs.vram.data(), op.regs.bitbltbuf, op.regs.trxpos, op.regs.trxreg);
                } else {
                    unnamed++;
                    const Target &t = targets[4 + op.a % 8];
                    const std::vector<uint8_t> bytes = bytes_from(rng, t.contents[0].bytes.size());
                    place.upload_unnamed(t.regs, bytes);
                    block.upload_unnamed(t.regs, bytes);
                    direct.upload_unnamed(t.regs, bytes);
                    gs.upload(t.regs, bytes);
                }
            }
            const bool first = scene == 3 && again == 0;
            if (first || (scene >= 3 && rng.one_in(3))) {
                const uint32_t generation = place.owners.generation();
                place.owners.tidy(first ? 0 : rng.below(60));
                block.owners.tidy(0);
                direct.owners.tidy(first ? 0 : rng_direct.below(60));
                tidied = tidied || place.owners.generation() != generation;
            }
            // a block let go, as when the game loads another file over it: settled first, then no longer there
            if (rng.one_in(3)) {
                Target &t = targets[rng.below(uint32_t(targets.size()))];
                Content &c = t.contents[rng.below(uint32_t(t.contents.size()))];
                if (c.id != pcr::BlockOwners::kNoBlock) {
                    place.owners.settle_all();
                    block.owners.settle_all();
                    direct.owners.settle_all();
                    owners_blocks[c.id] = nullptr;
                    c = content(c.bytes.size(), true);
                    forgotten++;
                }
            }
        }
    }
    place.owners.flush();
    block.owners.flush();
    direct.owners.flush();
    const std::vector<uint8_t> image = place.store.vram_image();
    ok = expect_true(image == block.store.vram_image(), "block_owners: another VRAM by place than by block") && ok;
    ok = expect_true(!everything_uploaded || image == direct.store.vram_image(), "block_owners: another VRAM with the textures read straight") && ok;
    ok = expect_true(direct.straight_textures + direct.straight_palettes > 0 && direct.owners.counts().lost == 0,
                     "block_owners: nothing read straight, or an upload's bytes gone") && ok;
    if (everything_uploaded) {
        ok = expect_true(image == gs.vram, "block_owners: the store given the uploads has another VRAM") && ok;
    }
    const pcr::BlockOwners::Counts &c = place.owners.counts();
    ok = expect_true(c.lost == 0 && block.owners.counts().lost == 0, "block_owners: an upload's bytes gone") && ok;
    ok = expect_true(same > 0 && same < uploads && copies > 0 && unnamed > 0 && forgotten > 0 && place.met_again > place.resolved &&
                         c.keys_kept > 0 && c.keys_new > 0 && c.never_settled > 0 && blocks_by_place <= blocks_by_block && tidied,
                     "block_owners: a run that did not meet everything") && ok;
    owners_total.keys_kept += c.keys_kept;
    owners_total.keys_new += c.keys_new;
    owners_total.blocks_by_place += blocks_by_place;
    owners_total.blocks_by_block += blocks_by_block;
    ok = expect_true(place.resolved == block.resolved, "block_owners: more textures resolved by place than by block") && ok;
    if (!ok || getenv("KF4_TEST_TALLY")) {
        printf("seed %llu: block owners: %llu uploads (%llu the same), %llu copies (%llu the same), %llu with no name; %llu textures "
               "compared, %llu met again, %llu resolved; keys %llu kept %llu new; blocks written %llu by place, %llu by block in three "
               "scenes; %llu textures and %llu palettes straight, uploads given to the store %llu, %llu without\n",
               (unsigned long long)seed, (unsigned long long)uploads, (unsigned long long)same, (unsigned long long)copies,
               (unsigned long long)copies_same, (unsigned long long)unnamed, (unsigned long long)compared,
               (unsigned long long)place.met_again, (unsigned long long)place.resolved, (unsigned long long)c.keys_kept,
               (unsigned long long)c.keys_new, (unsigned long long)blocks_by_place, (unsigned long long)blocks_by_block,
               (unsigned long long)direct.straight_textures, (unsigned long long)direct.straight_palettes,
               (unsigned long long)direct.owners.counts().uploads_applied, (unsigned long long)c.uploads_applied);
    }
    return ok;
}

// A copy of what a place held a while ago and holds again (nothing looks at its blocks then: they are known), and
// another picture sent over the place before the store is given either: the copy is of the first
bool block_owners_copy_same() {
    Rng rng{4242};
    bool ok = true;
    for (const bool by_place : {true, false}) {
        OwnedStore s(by_place);
        ReferenceGs gs;
        const uint32_t at = 3200, to = 3264;
        const pcr::TransferRegs regs = upload_regs(at, 1, GSN_PSMCT32, 64, 32);
        const std::vector<uint8_t> one = bytes_from(rng, 8192), two = bytes_from(rng, 8192);
        owners_blocks = {nullptr, std::make_shared<const std::vector<uint8_t>>(one), std::make_shared<const std::vector<uint8_t>>(two)};
        const uint64_t source = tex0_of(at, 1, GSN_PSMCT32, 6, 5), copied = tex0_of(to, 1, GSN_PSMCT32, 6, 5);
        uint64_t signature = 0;
        s.upload(regs, one, 1, 1);
        s.texture(source, signature);
        s.upload(regs, two, 2, 2);
        s.texture(source, signature);
        s.upload(regs, one, 1, 1);
        gs.upload(regs, one);
        pcr::TransferRegs copy;
        copy.bitbltbuf = uint64_t(at) | uint64_t(1) << 16 | bitbltbuf_of(to, 1, GSN_PSMCT32);
        copy.trxreg = regs.trxreg;
        s.copy(copy);
        gsn_vram_copy(gs.vram.data(), copy.bitbltbuf, copy.trxpos, copy.trxreg);
        s.upload(regs, two, 2, 2);
        gs.upload(regs, two);
        for (const uint64_t tex0 : {copied, source}) {
            const auto &t = s.texture(tex0, signature);
            bool right = t.first && t.second.size() == 64 * 32;
            for (uint32_t i = 0; i < 64 * 32 && right; i++) {
                right = t.second[i] == gs.texel(GSN_PSMCT32, field(tex0, 0, 14), 1, i % 64, i / 64);
            }
            ok = expect_true(right, by_place ? "block_owners: a copy of what is there again, by place"
                                             : "block_owners: a copy of what is there again, by block") && ok;
        }
    }
    return ok;
}

// Two places whose numbers are the same with the corner laid over the buffer (64 pixels along, and 64 blocks before): each
// is its own, and so is a part of a block written at each of two such places
bool block_owners_places_apart() {
    Rng rng{99};
    bool ok = true;
    for (const bool by_place : {true, false}) {
        OwnedStore s(by_place);
        ReferenceGs gs;
        owners_blocks.assign(1, nullptr);
        uint64_t name = 0, signature = 0;
        auto send = [&](const pcr::TransferRegs &regs, size_t n) {
            const std::vector<uint8_t> bytes = bytes_from(rng, n);
            s.upload(regs, bytes, pcr::BlockOwners::kNoBlock, ++name | uint64_t(1) << 63);
            gs.upload(regs, bytes);
        };
        auto right = [&](uint64_t tex0, const char *what) {
            const auto &t = s.texture(tex0, signature);
            const uint32_t w = 1u << field(tex0, 26, 4), h = 1u << field(tex0, 30, 4);
            bool same = t.first && t.second.size() == size_t(w) * h;
            for (uint32_t i = 0; i < w * h && same; i++) {
                same = t.second[i] == gs.texel(field(tex0, 20, 6), field(tex0, 0, 14), field(tex0, 14, 6), i % w, i / w);
            }
            ok = expect_true(same, what) && ok;
        };
        send(upload_regs(0x820, 2, GSN_PSMCT32, 128, 64), 128 * 64 * 4);
        send(upload_regs_at(0x860, 2, GSN_PSMT8, 64, 0, 64, 64), 64 * 64);
        right(tex0_of(0x820, 2, GSN_PSMT8, 6, 6), "block_owners: a place taken for the one 64 blocks from it");
        send(upload_regs_at(0x820, 2, GSN_PSMT8, 0, 0, 64, 64), 64 * 64);
        right(tex0_of(0x820, 2, GSN_PSMT8, 6, 6), "block_owners: a place written, taken for the one 64 blocks from it");
        // (both in block 0xC88)
        send(upload_regs(0xC80, 1, GSN_PSMCT32, 64, 32), 64 * 32 * 4);
        for (int n = 0; n < 3; n++) {
            send(upload_regs_at(0xC88, 1, GSN_PSMCT32, 0, 0, 1, 2), 8);
            if (n != 1) {
                send(upload_regs_at(0xC87, 1, GSN_PSMCT32, 15, 0, 1, 2), 8);
            }
            right(tex0_of(0xC88, 1, GSN_PSMCT32, 3, 3), "block_owners: a part of a block taken for another part of it");
        }
        const pcr::TransferRegs last = upload_regs_at(0xC87, 1, GSN_PSMCT32, 15, 0, 1, 2);
        const std::vector<uint8_t> once = bytes_from(rng, 8);
        for (int n = 0; n < 2; n++) { // (the same last part over another first one)
            send(upload_regs_at(0xC88, 1, GSN_PSMCT32, 0, 0, 1, 2), 8);
            s.upload(last, once, pcr::BlockOwners::kNoBlock, 77);
            gs.upload(last, once);
            right(tex0_of(0xC88, 1, GSN_PSMCT32, 3, 3), "block_owners: a part of a block forgotten under another part of it");
        }
        // (known blocks: two uploads that share blocks, 64 blocks apart, whose ids differ by 64)
        owners_blocks.assign(200, nullptr);
        for (const auto &[bp, id] : {std::pair{0x1000u, 1u}, {0x1040u, 1u ^ 0x40u}, {0x1000u, 2u}}) {
            const pcr::TransferRegs regs = upload_regs(bp, 2, GSN_PSMT8, 128, 256);
            const std::vector<uint8_t> all = bytes_from(rng, 128 * 256);
            owners_blocks[id] = std::make_shared<const std::vector<uint8_t>>(all);
            s.upload(regs, all, id, id);
            gs.upload(regs, all);
            right(tex0_of(0x1040, 2, GSN_PSMT8, 7, 7), "block_owners: two known uploads that share blocks under one name");
        }
    }
    return ok;
}

// ---- Texels straight from the uploads (straight_texels.h) ---------------------------------------------
struct Straight {
    pcr::TextureStore store; // (given nothing)
    pcr::BlockOwners owners{store, owners_bytes_of, true, true};
    ReferenceGs gs;
    pcr::BlockUploads from;
    pcr::StraightTexels texels;
    uint64_t names = 0;

    void upload(const pcr::TransferRegs &t, const std::vector<uint8_t> &bytes) {
        owners.upload(rect_written(owners, t), t, ++names, pcr::BlockOwners::kNoBlock, bytes.size(),
                      std::make_shared<const std::vector<uint8_t>>(bytes));
        gs.upload(t, bytes);
    }
    bool plan(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t w, uint32_t h) {
        pcr::BlockOwners::Rect &r = owners.rect(bp, bw, psm, 0, 0, w, h);
        return owners.uploads_of(r, from) && texels.plan(psm, w, h, r.at, from);
    }
    // The planned texture as the GS's memory has it, and what is looked for in it; nothing written past its rows
    bool right(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t w, uint32_t h, Rng &rng) {
        const bool indexed = is_palette(psm);
        const uint32_t unit = indexed ? 1 : 4;
        const size_t stride = size_t(w) * unit + 8 * rng.below(4);
        const uint64_t texa = rng.next() & 0x000000FF000080FFull;
        std::vector<uint8_t> out(stride * h + 64, 0xEE);
        std::array<bool, 256> used{};
        bool thin = false, same = texels.indexed() == indexed;
        pcr::StraightTexels::Look during, after;
        for (uint32_t n = rng.one_in(8) ? 0 : 1 + rng.below(indexed && psm == GSN_PSMT8 ? 6 : 2); n > 0; n--) {
            during.entries.add(rng.below(psm == GSN_PSMT4 ? 16 : 256));
        }
        after.entries = during.entries;
        texels.write(out.data(), stride, texa, &during);
        texels.look(after);
        for (uint32_t y = 0; y < h && same; y++) {
            for (uint32_t x = 0; x < w && same; x++) {
                uint32_t v = 0, want = gs.texel(psm, bp, bw, x, y);
                memcpy(&v, &out[y * stride + x * unit], unit);
                if (psm == GSN_PSMCT24) {
                    want |= (field(texa, 15, 1) && want == 0 ? 0 : field(texa, 0, 8)) << 24;
                }
                same = v == want;
                if (indexed) {
                    used[v] = true;
                } else {
                    thin = thin || v >> 24 < 0x80;
                }
                if (!same) {
                    printf("straight: PSM 0x%x TBP 0x%x TBW %u %ux%u: texel %u,%u is 0x%x, not 0x%x\n", psm, bp, bw, w, h, x, y, v, want);
                }
            }
            for (size_t i = y * stride + size_t(w) * unit; i < (y + 1) * stride && same; i++) {
                same = out[i] == 0xEE;
            }
        }
        same = same && std::all_of(out.begin() + std::ptrdiff_t(stride * h), out.end(), [](uint8_t b) { return b == 0xEE; });
        if (psm != GSN_PSMCT24) {
            bool some = !indexed && thin;
            for (uint32_t i = 0; i < 256 && indexed; i++) {
                some = some || (used[i] && during.entries.has(i));
            }
            for (const pcr::StraightTexels::Look &l : {during, after}) {
                same = same && (l.met >= 0) == some && (l.met < 0 || !indexed || (used[size_t(l.met)] && l.entries.has(uint32_t(l.met))));
            }
        }
        return same;
    }
};

bool straight_from_uploads(uint64_t seed) {
    Rng rng{seed * 86028121 + 3};
    Straight s;
    bool ok = true;
    // what the menus and the maps send, which must be read so: a sheet in two halves, one in 24 bits, one in 4 bits, a
    // pack in 32 bits with textures of 4 and of 8 bits in it, off the pack's start, and a palette of each size
    const auto whole = [&](uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        s.upload(upload_regs_at(bp, bw, psm, x, y, w, h), bytes_from(rng, (size_t(w) * h * uint32_t(gsn_psm_bits(psm)) + 7) / 8));
    };
    const auto must = [&](uint32_t psm, uint32_t bp, uint32_t bw, uint32_t w, uint32_t h, const char *what) {
        ok = expect_true(s.plan(psm, bp, bw, w, h) && s.right(psm, bp, bw, w, h, rng), what) && ok;
    };
    whole(0x2d40, 8, GSN_PSMT8, 0, 0, 512, 256);
    whole(0x2d40, 8, GSN_PSMT8, 0, 256, 512, 256);
    must(GSN_PSMT8, 0x2d40, 8, 512, 512, "straight: 8 bits from two uploads");
    const uint64_t hash = s.texels.picture_hash();
    ok = expect_true(hash != 0 && s.texels.begins_mixed(256), "straight: a picture with no hash, or blank") && ok;
    whole(0x2f40, 8, GSN_PSMCT24, 0, 0, 512, 256);
    must(GSN_PSMCT24, 0x2f40, 8, 512, 256, "straight: 24 bits from one upload");
    whole(0x3140, 8, GSN_PSMT4, 0, 0, 512, 512);
    must(GSN_PSMT4, 0x3140, 8, 512, 512, "straight: 4 bits from one upload");
    whole(0x2e40, 2, GSN_PSMCT32, 0, 0, 128, 896);
    must(GSN_PSMT4, 0x2e40, 8, 512, 512, "straight: 4 bits in a picture of 32");
    must(GSN_PSMT4, 0x3040 + 7, 2, 128, 128, "straight: 4 bits in a picture of 32, off a page");
    must(GSN_PSMT8, 0x3080, 4, 256, 256, "straight: 8 bits in a picture of 32");
    whole(0x3000, 2, GSN_PSMT8, 0, 0, 128, 64);
    must(GSN_PSMT8, 0x3000 - 32, 2, 128, 256, "straight: 8 bits in a picture of 32 and in one of its own over it");
    must(GSN_PSMCT32, 0x3000 + 32, 2, 64, 64, "straight: 32 bits");
    // the same picture sent in another cut has the same hash; one texel of it another, another
    std::vector<uint8_t> picture = bytes_from(rng, 256 * 128);
    std::fill(picture.begin(), picture.begin() + 300, uint8_t(7));
    uint64_t hashes[3] = {};
    for (int n = 0; n < 3; n++) {
        for (uint32_t cut = 0; cut < (n == 1 ? 4u : 1u); cut++) {
            const uint32_t across = n == 1 ? 128 : 256, down = n == 1 ? 64 : 128, x0 = cut % 2 * 128, y0 = cut / 2 * 64;
            std::vector<uint8_t> part;
            for (uint32_t y = 0; y < down; y++) {
                const auto row = picture.begin() + std::ptrdiff_t((y0 + y) * 256 + x0);
                part.insert(part.end(), row, row + across);
            }
            part[part.size() - 1] = uint8_t(part.back() + (n == 2));
            s.upload(upload_regs_at(0x1000, 4, GSN_PSMT8, x0, y0, across, down), part);
        }
        must(GSN_PSMT8, 0x1000, 4, 256, 128, "straight: a picture in one cut and in another");
        hashes[n] = s.texels.picture_hash();
        ok = expect_true(!s.texels.begins_mixed(256), "straight: a blank picture that is not") && ok;
    }
    ok = expect_true(hashes[0] == hashes[1] && hashes[0] != hashes[2] && hashes[0] != 0, "straight: a picture's hash") && ok;
    // (the renderer knows the menus' hints by this hash: the same number on every CPU, with NEON and without)
    for (size_t i = 0; i < picture.size(); i++) {
        picture[i] = uint8_t((i * 0x9E3779B1u) >> 13);
    }
    s.upload(upload_regs_at(0x1000, 4, GSN_PSMT8, 0, 0, 256, 128), picture);
    must(GSN_PSMT8, 0x1000, 4, 256, 128, "straight: a picture made up");
    ok = expect_true(s.texels.picture_hash() == 0x8c052cacec83b71eull, "straight: a picture's hash is another number than it was") && ok;

    // anything over anything, in a small part of the memory
    constexpr uint32_t FIRST = 200 * 32, PAGES = 24;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> read; // (the textures read, by format and by whether the last upload was cut)
    uint64_t refused = 0, palettes = 0, palettes_refused = 0;
    const auto met = [&] {
        bool all = refused > 0 && palettes > 0 && palettes_refused > 0;
        for (const uint32_t psm : {GSN_PSMT8, GSN_PSMT4, GSN_PSMCT32, GSN_PSMCT24}) {
            all = all && read[{psm, 0}] > 0 && (psm == GSN_PSMCT24 || read[{psm, 1}] > 0);
        }
        return all;
    };
    whole(FIRST, 2, GSN_PSMCT32, 0, 0, 128, 32 * PAGES / 2);
    // (longer where something was not met yet: 5 seeds of 4000 had no 32 bits read after a cut upload in 600)
    for (int n = 0; (n < 600 || (n < 6000 && !met())) && ok; n++) {
        static const uint32_t sent[] = {GSN_PSMCT32, GSN_PSMCT32, GSN_PSMCT32, GSN_PSMT8, GSN_PSMT8, GSN_PSMT4, GSN_PSMT4,
                                        GSN_PSMCT24, GSN_PSMCT24, GSN_PSMCT16, GSN_PSMCT16S, GSN_PSMT8H, GSN_PSMT4HL};
        const uint32_t psm = rng.one_in(12) ? uint32_t(GSN_PSMT4HH) : sent[rng.below(uint32_t(std::size(sent)))];
        const uint32_t pages = 1 + rng.below(3), bw = pages * page_width_px(psm) / 64;
        const uint32_t bp = FIRST + rng.below(PAGES - 4) * 32 + (rng.one_in(3) ? rng.below(32) : 0);
        const bool cut = rng.one_in(3);
        const uint32_t step = cut ? 1 : page_width_px(psm) / 2;
        uint32_t x = cut ? rng.below(40) : 0, y = cut ? rng.below(40) : 0;
        uint32_t w = step * (1 + rng.below(pages * page_width_px(psm) / step)), h = cut ? 1 + rng.below(100) : 32 * (1 + rng.below(6));
        if (rng.one_in(30)) { // (over its own places, or past the buffer's edge)
            x = rng.below(2048);
            w += 200;
        }
        std::vector<uint8_t> bytes = bytes_from(rng, (size_t(w) * h * uint32_t(gsn_psm_bits(psm)) + 7) / 8);
        if (rng.one_in(6)) {
            std::fill(bytes.begin(), bytes.end(), uint8_t(psm == GSN_PSMCT24 ? 0 : 0x91)); // (black; and few entries used)
        }
        if (rng.one_in(25)) {
            bytes.resize(1 + rng.below(uint32_t(bytes.size()))); // (cut short)
        }
        s.upload(upload_regs_at(bp, bw, psm, x, y, w, h), bytes);
        if (rng.one_in(10)) { // (some of it with no name, or the store given them all: read straight as well)
            const pcr::TransferRegs t = upload_regs(FIRST + rng.below(PAGES) * 32, 1, GSN_PSMCT32, 64, 32);
            const std::vector<uint8_t> other = bytes_from(rng, 8192);
            s.gs.upload(t, other);
            s.owners.flush();
            if (rng.one_in(2)) {
                s.owners.write_unnamed(rect_written(s.owners, t));
            } else {
                s.upload(t, other);
            }
        }
        for (int k = 0; k < 6 && ok; k++) {
            static const uint32_t formats[] = {GSN_PSMT8, GSN_PSMT4, GSN_PSMCT32, GSN_PSMCT24, GSN_PSMT8, GSN_PSMT4, GSN_PSMCT16, GSN_PSMT8H};
            const bool its_own = rng.one_in(2); // (the upload just sent, or a part of it)
            const uint32_t p = its_own ? (psm == GSN_PSMCT32 && rng.one_in(2) ? formats[rng.below(2)] : psm) : formats[rng.below(uint32_t(std::size(formats)))];
            const uint32_t tbw = its_own ? std::max(bw, 1u) : 1 + rng.below(4);
            const uint32_t tbp = its_own ? bp + (rng.one_in(3) ? rng.below(64) : 0) : FIRST + rng.below(PAGES * 32);
            const uint32_t tw = 1u << (3 + rng.below(6)), th = 1u << (3 + rng.below(6));
            if (!s.plan(p, tbp, tbw, tw, th)) {
                refused++;
                continue;
            }
            read[{p, cut}]++;
            ok = expect_true(s.right(p, tbp, tbw, tw, th, rng), "straight: a texture of uploads over each other") && ok;
        }
        // palettes, in uploads of their own and over what is there
        static const uint32_t cpsms[] = {GSN_PSMCT32, GSN_PSMCT32, GSN_PSMCT16, GSN_PSMCT16S};
        const uint32_t cpsm = cpsms[rng.below(4)], cbp = FIRST + rng.below(PAGES * 32);
        if (rng.one_in(2)) {
            const bool small = rng.one_in(2);
            whole(cbp, 1, cpsm, 0, 0, small ? 8 + 8 * rng.below(2) : 16, small ? 2 + rng.below(2) : 16);
        }
        for (const bool all : {false, true}) {
            pcr::BlockOwners::Rect &r = s.owners.rect(cbp, 1, cpsm, 0, 0, all ? 16 : 8, all ? 16 : 2);
            std::array<uint32_t, 256> pixels{};
            if (!s.owners.uploads_of(r, s.from) || !pcr::straight_palette(cpsm, all, r.at, s.from, pixels)) {
                palettes_refused++;
                continue;
            }
            palettes++;
            const uint64_t tex0 = uint64_t(all ? GSN_PSMT8 : GSN_PSMT4) << 20 | uint64_t(cbp) << 37 | uint64_t(cpsm) << 51 |
                                  uint64_t(all ? 0 : rng.below(16)) << 56 | uint64_t(1) << 61;
            const uint64_t texa = rng.next();
            s.gs.load_clut(tex0, 0);
            s.store.load_clut_pixels(tex0, pixels);
            const pcr::ClutColours c = s.store.clut_colours(tex0, texa);
            ok = expect_true(c.from_uploads && c.rgba == s.gs.clut_colours(tex0, texa), "straight: a palette's colours") && ok;
        }
    }
    ok = expect_true(met(), "straight: a run that did not meet everything") && ok;
    if (!ok || getenv("KF4_TEST_TALLY")) {
        printf("seed %llu: straight: %u+%u in 8 bits, %u+%u in 4, %u+%u in 32, %u+%u in 24 (after a whole upload + a cut one), "
               "%llu refused; %llu palettes, %llu refused\n",
               (unsigned long long)seed, read[{GSN_PSMT8, 0}], read[{GSN_PSMT8, 1}], read[{GSN_PSMT4, 0}], read[{GSN_PSMT4, 1}],
               read[{GSN_PSMCT32, 0}], read[{GSN_PSMCT32, 1}], read[{GSN_PSMCT24, 0}], read[{GSN_PSMCT24, 1}],
               (unsigned long long)refused, (unsigned long long)palettes, (unsigned long long)palettes_refused);
    }
    return ok;
}

int main(int argc, char **argv) {
    std::vector<uint64_t> seeds;
    for (int i = 1; i < argc; i++) {
        seeds.push_back(strtoull(argv[i], nullptr, 0));
    }
    if (seeds.empty()) {
        // (98: a place in the memory taken for another, 11e2d3a0; the others the test's own: 144 more keys new than kept,
        // 5431 as many blocks written by place, 521 no 32 bits after a cut upload, 1420 an upload the store had by place only)
        seeds = {1, 2, 3, 4, 5, 6, 98, 144, 521, 1420, 5431};
    }
    bool ok = colour_texels_rules();
    ok = cached_draw_invalidation() && ok;
    ok = signatures_of_uploads() && ok;
    ok = watched_reads() && ok;
    ok = read_before_write() && ok;
    ok = clut_signatures() && ok;
    ok = reupload_in_stretch() && ok;
    ok = partly_written_page() && ok;
    ok = kept_answers() && ok;
    ok = read_back_part_drawn() && ok;
    ok = block_owners_copy_same() && ok;
    ok = block_owners_places_apart() && ok;
    for (uint64_t seed : seeds) {
        ok = run_seed(seed) && ok;
        ok = vram_round_trip(seed) && ok;
        ok = whole_blocks_same(seed) && ok;
        ok = pages_of_rules(seed) && ok;
        ok = known_uploads_same(seed) && ok;
        ok = held_blocks_same(seed) && ok;
        ok = block_owners_same(seed, true) && ok;
        ok = block_owners_same(seed, false) && ok;
        ok = straight_from_uploads(seed) && ok;
    }
    if (argc < 2) {
        ok = expect_true(owners_total.keys_kept > owners_total.keys_new && owners_total.blocks_by_place < owners_total.blocks_by_block,
                         "block_owners: by place no less to do than by block") && ok;
    }
    printf("pcr_textures_test: %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
