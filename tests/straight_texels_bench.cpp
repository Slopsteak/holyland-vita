// How long the Vita's renderer takes to have a texture in the chip's memory once its uploads are there, by the texture
// store and straight from the uploads (port/gs/shared/straight_texels.h), for the four large ones of the menu's first
// frames. Made-up pixels, in uploads as the game sends them. And a copy of the menu's uploads as they are named
// (known_uploads.h).
//
// straight_texels_bench [runs]. Not one of ctest's: it tells times, and checks only that both ways made the same texels.
// This computer's caches hold all of it and its memory is many times as fast; a Vita's Cortex-A9 has 32 KB beside it and
// 2 MB behind that, and waits over 100 cycles for a line of 32 bytes in neither. So the bytes gone through are counted
// too: each pass over the uploads, over the vectors between and into the chip's memory.
#include "block_owners.h"
#include "gsn_vram.h"
#include "known_uploads.h"
#include "pcr_textures.h"
#include "straight_texels.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace pcr;

namespace {

struct Upload {
    uint32_t dbp, dbw, psm, y, w, h;
};
struct Case {
    const char *name;
    uint32_t tbp, tbw, psm, tw, th;
    std::vector<Upload> uploads;
    bool asked; // (its texels hashed by port_buttons_finer: 512x512 and one value at its top)
};

BlockOwners::Bytes no_bytes(uint32_t) {
    return nullptr;
}

double ms_since(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

// (vita_gs.cpp's bind, as it is with KF4_VITA_STRAIGHT=0, from the uploads given to the store to the look at the texels)
uint64_t by_store(BlockOwners &owners, TextureStore &store, const Case &c, uint64_t tex0, uint64_t texa, std::vector<uint8_t> &chip,
                  bool &met, uint64_t &bytes) {
    const uint32_t w = 1u << c.tw, h = 1u << c.th;
    uint64_t sent = 0, hash = 0xcbf29ce484222325ull;
    for (const Upload &u : c.uploads) {
        sent += uint64_t(u.w) * u.h * uint32_t(gsn_psm_bits(u.psm)) / 8;
    }
    owners.flush();
    const TextureAnswer a = store.resolve({tex0, 0, 0, 0, 0}, w, h);
    if (a.source != TextureSource::FromUploads || !a.texture) {
        return 0;
    }
    const DecodedTexture &t = *a.texture;
    if (t.kind == TexelKind::Index8) {
        const size_t n = size_t(w) * h;
        bytes = sent * 1 + n * 1;                  // the uploads read, the indices written
        if (c.asked) {
            for (size_t i = 0; i < n; i++) {
                hash = (hash ^ t.indices[i]) * 0x100000001b3ull;
            }
            bytes += n;
        }
        std::memcpy(chip.data(), t.indices.data(), n);
        uint8_t seen[256] = {};
        for (size_t i = 0; i < n; i++) {
            seen[t.indices[i]] = 1;
        }
        met = seen[3] != 0;
        bytes += n * 3;                            // read and written to the chip, and read again
    } else {
        const std::vector<uint32_t> coloured = colour_texels(t, c.psm, ClutColours(), texa);
        std::memcpy(chip.data(), coloured.data(), coloured.size() * 4);
        met = true;
        bytes = sent + coloured.size() * 4 * 5;    // the texels written, read, coloured, read, written to the chip
    }
    return hash;
}

uint64_t straight(BlockOwners &owners, StraightTexels &texels, BlockUploads &from, const Case &c, uint64_t texa,
                  std::vector<uint8_t> &chip, bool &met, uint64_t &bytes) {
    const uint32_t w = 1u << c.tw, h = 1u << c.th;
    BlockOwners::Rect &r = owners.rect(c.tbp, c.tbw, c.psm, 0, 0, w, h);
    if (!owners.uploads_of(r, from) || !texels.plan(c.psm, w, h, r.at, from)) {
        return 0;
    }
    uint64_t hash = 1;
    const uint64_t before = texels.bytes_read();
    StraightTexels::Look look;
    look.entries.add(3);
    if (c.asked && c.psm == GSN_PSMT8 && !texels.begins_mixed(256)) {
        hash = texels.picture_hash();
        bytes = size_t(w) * h;
    } else {
        bytes = 0;
    }
    texels.write(chip.data(), size_t(w) * (texels.indexed() ? 1 : 4), texa, texels.indexed() ? &look : nullptr);
    met = !texels.indexed() || look.met >= 0;
    bytes += texels.bytes_read() - before + size_t(w) * h * (texels.indexed() ? 1 : 4);
    return hash | 1;
}

} // namespace

int main(int argc, char **argv) {
    const int runs = argc > 1 ? std::max(1, atoi(argv[1])) : 200;
    const std::vector<Case> cases = {
        {"PSMT8 512x512 of two uploads of its own format", 0x2D40, 8, GSN_PSMT8, 9, 9,
         {{0x2D40, 8, GSN_PSMT8, 0, 512, 256}, {0x2D40, 8, GSN_PSMT8, 256, 512, 256}}, true},
        {"PSMCT24 512x256 of one", 0x2F40, 8, GSN_PSMCT24, 9, 8, {{0x2F40, 8, GSN_PSMCT24, 0, 512, 256}}, false},
        {"PSMT4 512x512 of one", 0x3B40, 8, GSN_PSMT4, 9, 9, {{0x3B40, 8, GSN_PSMT4, 0, 512, 512}}, true},
        {"PSMT4 512x512 of a PSMCT32 128x896", 0x2E40, 8, GSN_PSMT4, 9, 9, {{0x2E40, 2, GSN_PSMCT32, 0, 128, 896}}, false},
    };
    int wrong = 0;
    double sum[2] = {};
    for (const Case &c : cases) {
        const uint32_t w = 1u << c.tw, h = 1u << c.th;
        const uint64_t tex0 = c.tbp | uint64_t(c.tbw) << 14 | uint64_t(c.psm) << 20 | uint64_t(c.tw) << 26 | uint64_t(c.th) << 30;
        const uint64_t texa = 0x80;
        std::vector<uint8_t> chip[2];
        double best[2] = {1e9, 1e9};
        uint64_t bytes[2] = {};
        bool met[2] = {};
        for (int way = 0; way < 2; way++) {
            chip[way].assign(size_t(w) * h * 4, 0);
            StraightTexels texels;
            BlockUploads from;
            for (int run = 0; run < runs; run++) {
                TextureStore store;
                BlockOwners owners(store, no_bytes, true, way == 1);
                uint64_t name = 0;
                for (const Upload &u : c.uploads) {
                    std::vector<uint8_t> pixels(size_t(u.w) * u.h * uint32_t(gsn_psm_bits(u.psm)) / 8);
                    for (size_t i = 2048; i < pixels.size(); i++) { // (the first rows blank, as the hints' and the letters' are)
                        pixels[i] = uint8_t(((i * 0x9E3779B1u) >> 13) | 4);
                    }
                    const TransferRegs regs = {uint64_t(u.dbp) << 32 | uint64_t(u.dbw) << 48 | uint64_t(u.psm) << 56,
                                               uint64_t(u.y) << 48, uint64_t(u.w) | uint64_t(u.h) << 32};
                    owners.upload(owners.rect(u.dbp, u.dbw, u.psm, 0, u.y, u.w, u.h), regs, ++name, BlockOwners::kNoBlock, pixels.size(),
                                  std::make_shared<const std::vector<uint8_t>>(std::move(pixels)));
                }
                owners.rect(c.tbp, c.tbw, c.psm, 0, 0, w, h); // (met before either is timed: bind asks for its signature)
                const auto began = std::chrono::steady_clock::now();
                const uint64_t made = way ? straight(owners, texels, from, c, texa, chip[1], met[1], bytes[1])
                                          : by_store(owners, store, c, tex0, texa, chip[0], met[0], bytes[0]);
                best[way] = std::min(best[way], ms_since(began));
                wrong += made == 0;
            }
            sum[way] += best[way];
        }
        const bool same = chip[0] == chip[1] && met[0] == met[1];
        wrong += !same;
        printf("%-48s by the store %.3f ms, %4llu KB gone through; straight %.3f ms, %4llu KB: %.1f and %.1f times less%s\n", c.name,
               best[0], (unsigned long long)bytes[0] / 1024, best[1], (unsigned long long)bytes[1] / 1024, best[0] / best[1],
               double(bytes[0]) / double(bytes[1]), same ? "" : " (NOT the same texels)");
    }
    printf("%-48s by the store %.3f ms; straight %.3f ms: %.1f times less\n", "all four", sum[0], sum[1], sum[0] / sum[1]);

    // The naming: 84 blocks, 1 MB, met for the first time
    {
        std::vector<uint8_t> memory(16 << 20, 0x5A);
        double best = 1e9;
        for (int run = 0; run < runs; run++) {
            KnownBlocks known;
            KnownUploads uploads(known, size_t(20) << 20, 8, KnownUploads::Look::places);
            const auto began = std::chrono::steady_clock::now();
            for (uint32_t i = 0; i < 84; i++) {
                const uint32_t qwords = 12096 / 16;
                const PcrImageRun image = {5, qwords, 1};
                uploads.rewrite({memory.data() + i * 32768, (qwords + 6) * 16}, 0x100000 + i * 32768, {&image, 1});
            }
            best = std::min(best, ms_since(began));
        }
        printf("84 uploads, 1 MB, named for the first time: %.3f ms (KF4_VITA_NAME_COPY=0 in the environment: as it was)\n", best);
    }
    if (wrong) {
        printf("straight_texels_bench: %d wrong\n", wrong);
        return 1;
    }
    return 0;
}
