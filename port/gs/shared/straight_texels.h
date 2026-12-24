// A texture's texels straight from the uploads that hold them to where they are wanted, for the Vita's renderer.
//
// The texture store (pcr_textures.h) makes a texture by being given every upload made until then, writing those the
// texture is in into 4 MB laid out as the GS's memory is, and reading the texels back: into a vector, which the renderer
// copied into the chip's memory. A menu opened for the first time sent 95 uploads, 1 MB, for ten textures, and that
// frame took 38 ms of a Vita's DMA thread. But a texture is nearly always whole blocks of one upload or a few, sent in
// the texture's own format (its rows are then the upload's) or as a 32-bit picture (a block of which is 256 bytes in a
// known order). Which upload each block is of, BlockOwners knows (block_owners.h, uploads_of). So the rows are made here
// from the uploads' bytes, one after another in the order of the memory they go to, and nothing is given to the store.
//
// What is not of those kinds is refused (plan, straight_palette), and is the store's as before: a block a copy or a
// picture with no name wrote, or an upload in another format, or not whole; an upload whose own pixels overlap.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "block_owners.h"

namespace pcr {

// Some of a palette's 256 entries
struct PaletteEntries {
    std::array<uint8_t, 32> bits{};
    bool has(uint32_t i) const { return bits[i / 8] >> (i % 8) & 1; }
    void add(uint32_t i) { bits[i / 8] = uint8_t(bits[i / 8] | 1u << (i % 8)); }
    bool any() const;
    // those of this that are not in other; whether the two share one
    PaletteEntries but(const PaletteEntries &other) const;
    bool meets(const PaletteEntries &other) const;
    void add(const PaletteEntries &other);
};

class StraightTexels {
public:
    // The texture of w by h texels in psm whose blocks (in the order of their pixels) are `blocks`, each of the upload
    // from.uploads[from.of[i]]. False when it is not one that can be read here. The uploads' bytes are read by the
    // calls below: `from` is to stay as it is until the last of them
    bool plan(uint32_t psm, uint32_t w, uint32_t h, std::span<const uint16_t> blocks, const BlockUploads &from);
    // whether its texels are palette entries, a byte each (PSMT8 and T4); else RGBA8 (CT32, CT24)
    bool indexed() const { return indexed_; }

    // Whether some texel uses one of `entries` (met: which), or, of a 32-bit texture, has an alpha under 0x80 (met 0);
    // none: met -1. Looked at until the first is met
    struct Look {
        PaletteEntries entries;
        int met = -1;
    };
    // The texels into `to`, rows `stride` bytes apart, written in the order of the memory and never read: it may be a
    // chip's, uncached. PSMCT24's alpha is by TEXA, as the GS has it. look: looked at as they go by
    void write(uint8_t *to, size_t stride, uint64_t texa, Look *look = nullptr);
    void look(Look &at);

    // (of a texture in 8 bits, all of it sent so; else false, 0) Whether its first n texels are not one and the same; and
    // its texels hashed, as fast as that goes: only ever compared with a value this function gave
    bool begins_mixed(uint32_t n) const;
    uint64_t picture_hash() const;

    uint64_t bytes_read() const { return bytes_read_; } // (write's and look's so far, of the uploads)

private:
    struct Block {
        const uint8_t *at; // its first texel's byte in the upload
        uint32_t pitch;    // the upload's bytes from a row to the next
        uint32_t words;    // 1: of a 32-bit picture, to be put in order
    };
    void rows(uint32_t row_of_blocks, uint8_t *to, size_t stride, uint64_t texa, Look *look);
    void strip(const Block *row, uint32_t rows);

    std::vector<Block> blocks_;
    std::vector<uint8_t> strip_; // (a row of blocks' texels, when some are to be put in order)
    uint32_t psm_ = 0, w_ = 0, h_ = 0, across_ = 0, block_w_ = 0, block_h_ = 0;
    bool indexed_ = false, as_sent_ = false;
    uint64_t bytes_read_ = 0;
};

// The 16 by 16 pixels (or 8 by 2) a palette is loaded from in CSM1, in cpsm (TEX0's: 0 PSMCT32, 2 PSMCT16, 10
// PSMCT16S), as TextureStore::load_clut_pixels takes them. blocks, from: as StraightTexels::plan's, of that rectangle
bool straight_palette(uint32_t cpsm, bool all, std::span<const uint16_t> blocks, const BlockUploads &from,
                      std::array<uint32_t, 256> &pixels);

} // namespace pcr
