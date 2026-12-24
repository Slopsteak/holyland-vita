// How long the Vita's renderer takes to keep which upload wrote each block of the GS's memory (port/gs/shared/
// block_owners.h), by block and by place, over uploads sent as map 13 sends them: made-up bytes at the places its
// textures have, 120 uploads a game frame and the palettes and textures read between them, all of it the frame
// before's. And how long those uploads take to be named (known_uploads.h), by the Vita's two ways to look.
//
// block_owners_bench [frames]. Not one of ctest's: it tells times, and checks only that the two ways agree. This
// computer has the tables in its nearest cache; a Vita's Cortex-A9 has 32 KB of it, so there the count of blocks (the
// second line) says more than the times.
#include "block_owners.h"
#include "gsn_vram.h"
#include "known_uploads.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace pcr;

namespace {

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
}

struct Upload {
    uint32_t dbp, dbw, psm, w, h;
    uint32_t block; // (its bytes)
};

// An upload, or a texture drawn with (tw, th: the logarithms of its size; cbp: its palette's place)
struct Op {
    bool upload;
    Upload u;
    uint32_t tbp, tbw, psm, tw, th, cbp;
};

std::vector<BlockOwners::Bytes> blocks;
BlockOwners::Bytes bytes_of(uint32_t block) {
    return blocks[block];
}

struct Pattern {
    std::vector<Op> frame;
    // the same place and which of its pictures: the same bytes each time
    std::unordered_map<uint64_t, uint32_t> met;

    void send(uint32_t dbp, uint32_t dbw, uint32_t psm, uint32_t w, uint32_t h, uint32_t which) {
        const uint64_t key = mix(mix(uint64_t(dbp) << 32 | dbw << 8 | psm, uint64_t(w) << 32 | h), which);
        const auto [found, made] = met.try_emplace(key, uint32_t(blocks.size()));
        if (made) {
            std::vector<uint8_t> bytes(size_t(w) * h * uint32_t(gsn_psm_bits(psm)) / 8);
            for (size_t i = 0; i < bytes.size(); i++) {
                bytes[i] = uint8_t(i * 7 + found->second * 31 + (i >> 8));
            }
            blocks.push_back(std::make_shared<const std::vector<uint8_t>>(std::move(bytes)));
        }
        frame.push_back({true, {dbp, dbw, psm, w, h, found->second}, 0, 0, 0, 0, 0, 0});
    }
    void draw(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th, uint32_t cbp) {
        frame.push_back({false, {}, tbp, tbw, psm, tw, th, cbp});
    }
};

// One game frame: the map in two passes, each its two packs and the pack of palettes, textures read all over them (some
// across both); then models, each its texture over the packs' end and its palettes over one another's; then the menu's
Pattern map_like() {
    Pattern p;
    for (uint32_t pass = 0; pass < 2; pass++) {
        p.send(0x2E40, 2, GSN_PSMCT32, 128, 896, pass);
        p.send(0x3540, 2, GSN_PSMCT32, 128, 896, pass);
        p.send(0x3D40, 5, GSN_PSMCT32, 320, 64, pass);
        for (uint32_t n = 0; n < 12; n++) {
            p.draw(0x2E40 + n % 6 * 0x100, 8, GSN_PSMT4, 9, 9, 0x3D40 + n);
            p.draw(0x3040 + n * 0x40, 4, GSN_PSMT8, 8, 7, 0x3D50 + n * 4);
            p.draw(0x33C0, 8, GSN_PSMT4, 9, 9, 0x3D43); // (across the two packs)
        }
    }
    for (uint32_t model = 0; model < 36; model++) {
        const uint32_t which = model / 2 % 9; // (two of each kind: the second one's are there already)
        const uint32_t at = which % 3 == 0 ? 0x3540 : which % 3 == 1 ? 0x3940 : 0x3BC0;
        const uint32_t size = which % 3 == 2 ? 128 : which % 4 == 0 ? 128 : 256;
        p.send(at, size / 64, GSN_PSMT8, size, size == 128 && which % 2 ? 64 : size, which);
        p.send(0x3EA0, 1, GSN_PSMCT32, 16, 16, which);
        p.draw(at, size / 64, GSN_PSMT8, size == 256 ? 8 : 7, size == 128 && which % 2 ? 6 : size == 256 ? 8 : 7, 0x3EA0);
        if (model % 2) {
            p.send(0x3EA4, 1, GSN_PSMCT32, 16, 16, which);
            p.draw(at, size / 64, GSN_PSMT8, size == 256 ? 8 : 7, 6, 0x3EA4);
        }
        if (model % 3 == 2) { // (the map's palettes again, as after each kind of model)
            p.send(0x3D40, 5, GSN_PSMCT32, 320, 64, 1);
            p.send(0x3E80, 1, GSN_PSMCT32, 16, 16, 0);
        }
    }
    return p;
}

struct Tally {
    uint64_t uploads = 0, same = 0, written = 0, read = 0, looked = 0, signatures = 0, epoch = 0;
    uint64_t answers = 0; // (every signature and every "the same", folded: by place and by block alike)
};

// What the renderer asks for each upload, palette and texture (vita_gs.cpp's uploaded, texture_written, bind)
Tally play(BlockOwners &owners, const std::vector<Op> &frame, uint32_t frames) {
    Tally t;
    for (uint32_t f = 0; f < frames; f++) {
        for (const Op &op : frame) {
            if (op.upload) {
                const Upload &u = op.u;
                const TransferRegs regs = {uint64_t(u.dbp) << 32 | uint64_t(u.dbw) << 48 | uint64_t(u.psm) << 56, 0,
                                           uint64_t(u.w) | uint64_t(u.h) << 32};
                BlockOwners::Rect &r = owners.rect(u.dbp, u.dbw, u.psm, 0, 0, u.w, u.h);
                const uint64_t name = mix(mix(u.block, regs.bitbltbuf >> 32), regs.trxreg);
                t.uploads++;
                t.looked += r.over.size();
                const bool same = owners.holds(r, name);
                t.answers = mix(t.answers, same);
                if (same) {
                    t.same++;
                    continue;
                }
                t.written += r.at.size();
                owners.upload(r, regs, name, u.block, blocks[u.block]->size(), nullptr);
            } else {
                BlockOwners::Rect &palette = owners.rect(op.cbp, 1, GSN_PSMCT32, 0, 0, op.psm == GSN_PSMT8 ? 16 : 8,
                                                         op.psm == GSN_PSMT8 ? 16 : 2);
                BlockOwners::Rect &texture = owners.rect(op.tbp, op.tbw, op.psm, 0, 0, 1u << op.tw, 1u << op.th);
                t.answers = mix(mix(t.answers, owners.signature(palette)), owners.signature(texture));
                t.signatures += 2;
                t.read += palette.at.size() + texture.at.size();
                t.looked += palette.over.size() + texture.over.size();
            }
        }
    }
    return t;
}

double ms_since(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

} // namespace

int main(int argc, char **argv) {
    const uint32_t frames = argc > 1 ? uint32_t(std::max(1, atoi(argv[1]))) : 3000;
    const Pattern pattern = map_like();
    uint64_t answers[2] = {};
    for (const bool by_place : {false, true}) {
        TextureStoreLimits limits;
        limits.decoded_bytes = size_t(8) << 20;
        TextureStore store(limits);
        BlockOwners owners(store, bytes_of, by_place);
        play(owners, pattern.frame, 4); // (every rectangle met, every signature made)
        const BlockOwners::Counts before = owners.counts();
        double best = 1e9;
        Tally t;
        for (int run = 0; run < 5; run++) {
            const auto from = std::chrono::steady_clock::now();
            t = play(owners, pattern.frame, frames);
            best = std::min(best, ms_since(from));
        }
        const BlockOwners::Counts &after = owners.counts();
        answers[by_place] = t.answers;
        const double n = double(frames);
        printf("%s: %.2f us a game frame (%.0f uploads, %.0f of them the same as what was there, %.0f signatures)\n",
               by_place ? "by place" : "by block", best * 1000 / n, double(t.uploads) / n, double(t.same) / n, double(t.signatures) / n);
        if (by_place) {
            printf("          %.0f rectangles' numbers looked at; %.1f blocks put into the tables, %.2f signatures made from them\n",
                   double(t.looked) / n, double(after.settled_blocks - before.settled_blocks) / (n * 5),
                   double(after.keys_new - before.keys_new) / (n * 5));
        } else {
            printf("          %.0f blocks written in three tables, %.0f read\n", double(t.written) / n, double(t.read) / n);
        }
    }

    // The names: the uploads' packets where the game built them, each somewhere else in 8 MB and more
    std::vector<std::vector<uint8_t>> packets;
    for (const BlockOwners::Bytes &b : blocks) {
        packets.emplace_back(96 + b->size());
        std::memcpy(packets.back().data() + 96, b->data(), b->size());
    }
    for (const KnownUploads::Look look : {KnownUploads::Look::places_apart, KnownUploads::Look::places}) {
        KnownBlocks known;
        KnownUploads uploads(known, size_t(20) << 20, 8, look);
        double best = 1e9;
        for (int run = 0; run < 5; run++) {
            const auto from = std::chrono::steady_clock::now();
            for (uint32_t f = 0; f < frames; f++) {
                for (const Op &op : pattern.frame) {
                    if (op.upload) {
                        const std::vector<uint8_t> &p = packets[op.u.block];
                        const PcrImageRun image = {5, uint32_t(p.size() / 16 - 6), 1};
                        uploads.rewrite(p, 0x100000 * (op.u.block + 1), {&image, 1});
                    }
                }
            }
            best = std::min(best, ms_since(from));
        }
        printf("names, %s: %.2f us a game frame\n",
               look == KnownUploads::Look::places ? "the places kept side by side" : "the places in the kept copies", best * 1000 / frames);
        if (uploads.counts().added != blocks.size()) {
            printf("block_owners_bench: %llu blocks named for %zu\n", (unsigned long long)uploads.counts().added, blocks.size());
            return 1;
        }
    }
    if (answers[0] != answers[1]) {
        printf("block_owners_bench: other answers by place than by block\n");
        return 1;
    }
    return 0;
}
