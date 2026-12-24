// Which upload or copy wrote each 256-byte block of the GS's memory last, for the Vita's renderer.
//
// The game sends the textures a frame draws with again each frame, many to the same place in turn: a map's packs of
// 458 KB, each model's, then the map's again, 120 uploads a game frame at map 13 and nearly all of them the frame
// before's. The texture store (pcr_textures.h) is far too slow for that, so it is given an upload only when a texture
// not met before needs it (flush). Until then an upload is a name (its bytes' and its place's) and the blocks it wrote,
// each block has the token of what wrote it last, and a texture or a palette is known by its blocks' tokens
// (signature): the same signature, the same texels.
//
// What was slow in that is the count of blocks: a pack has 1792, each written into three tables of 64 KB, and a texture
// read in one is as many again to go through. By place (`by_place`), an upload that changes something is only noted
// where it goes: a rectangle written keeps the name and the number of its last write, and the list of the other
// rectangles written that share a block with it is made once, when it is first met. Then
// - an upload is the same as what is there when its rectangle's last write has its name, and no rectangle that shares
//   a block with it was written since: one look at some ten numbers, whatever its size;
// - what a texture's blocks hold follows from the last write that covers all of them and those since that touch some,
//   in their order (a key of one name, nearly always). The signature that came of a key is kept with the texture's
//   rectangle; a key not met there has the blocks looked at.
// The tables by block are written (settle) for the rectangles that something about to look at them reads: a key not met,
// a copy's or a palette's parts of blocks (whose token is what the block held with that done to it), the store given
// the uploads. Whatever the order they are settled in, a block keeps the write of the highest number, so the tables,
// the tokens and the signatures are those that writing each block at each upload made; by_place false does that.
//
// One thread at a time (the renderer's).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "pcr_textures.h"

namespace pcr {

// The uploads some blocks are of, with their bytes, and which of them each block is of (BlockOwners::uploads_of)
struct BlockUploads {
    struct Upload {
        uint32_t id = 0;
        TransferRegs regs;
        std::shared_ptr<const std::vector<uint8_t>> bytes;
    };
    std::vector<Upload> uploads;
    std::vector<uint8_t> of;
};

class BlockOwners {
public:
    static constexpr uint32_t kBlocks = 16384;
    static constexpr uint32_t kNoBlock = 0xFFFFFFFFu; // (an upload that is not a known block's)
    using Bytes = std::shared_ptr<const std::vector<uint8_t>>;
    // A known block's bytes by its id (known_uploads.h): an upload named by one is only looked up when it is settled.
    // So the caller has settle_all called before a block is forgotten
    using BytesOf = Bytes (*)(uint32_t block);

    // A rectangle of a buffer, met before (rect): the blocks its pixels are in
    struct Rect {
        // what was written here last (by_place): its name, 0 none; settled into the tables or not yet; and the numbers
        // of the rectangles written that share a block with this: this one's own first when it is written itself, then
        // those that cover it (`covers` in all), then those that touch it; and of those, the pairs that cover it together
        // (a map's textures lie across its two packs)
        uint64_t name = 0;
        int32_t writer = -1;
        uint32_t covers = 0;
        std::vector<uint16_t> over;
        std::vector<std::pair<uint16_t, uint16_t>> pairs;
        bool whole = false; // whole blocks, no part of one
        uint16_t lo = 0, hi = 0; // the lowest and the highest of the blocks
        // signatures by their keys, the last ones made (a palette's place has a dozen palettes in turn), and where the
        // one last asked for is
        static constexpr uint32_t KEPT = 16;
        uint16_t kept_next = 0, kept_last = 0;
        std::array<uint64_t, KEPT> keys{}, signatures{};
        std::vector<uint16_t> at; // the blocks, in the order of their pixels
        // (what is not settled)
        uint32_t block = kNoBlock;
        size_t size = 0;
        TransferRegs regs;
        Bytes bytes;
        std::vector<std::pair<uint16_t, uint32_t>> pages; // each page the blocks are in, and which of its 32
    };

    struct Counts {
        uint64_t keys_kept = 0, keys_new = 0; // signatures: by a key met before, by looking at the blocks
        uint64_t settled = 0, settled_blocks = 0; // writes put into the tables, and the blocks they wrote
        uint64_t never_settled = 0; // ... and those written over whole before anything asked
        uint64_t fresh_tokens = 0;  // blocks written with no name, named when first read
        uint64_t uploads_applied = 0, copies_applied = 0; // given to the store
        uint64_t lost = 0; // uploads whose bytes were gone when they were settled (none should be)
    };

    // keep_bytes: the bytes of an upload the store was given stay known, for uploads_of (the store's, shared)
    BlockOwners(TextureStore &store, BytesOf bytes_of, bool by_place, bool keep_bytes = false);

    // The rectangle of w by h pixels at x, y of the buffer at bp (bw 64s of pixels across), the same one for the same
    // numbers. It stays where it is until tidy() lets all go (generation() moves)
    Rect &rect(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    uint32_t generation() const { return generation_; }
    // (between the frames, by place: the rectangles let go when there are more than `most`: a map's stay in the lists
    // when the next one's come. What the blocks hold stays known, by block; an upload already there may be taken for
    // another once more, and changes nothing)
    void tidy(size_t most);

    // What the rectangle's blocks hold, as one number, never 0. A block written with no name (write_unnamed) takes a
    // name of its own here, which stands for whatever that was until it is written again: so nothing read twice is
    // unknown the second time
    uint64_t signature(Rect &r);
    // Moves with each write that changes what the blocks hold
    uint64_t epoch() const { return epoch_; }

    // An upload's name: of its bytes' (a known block's id, or a hash of them), its place and its size
    static uint64_t upload_name(uint64_t bytes, const TransferRegs &regs);
    // Whether an upload of this name to r would change nothing: its blocks hold it
    bool holds(Rect &r, uint64_t name);
    // An upload that does (not `holds`). block: the known block its bytes are, looked up when they are needed; or
    // kNoBlock, and the bytes. size: the bytes the transfer takes. Over parts of blocks each block holds what it held
    // with this written into it; where the last write of a part was to this same place, what it held before that one
    void upload(Rect &r, const TransferRegs &regs, uint64_t name, uint32_t block, size_t size, Bytes bytes);

    // A copy inside the GS's memory: named by what it reads and its registers; over whole blocks they hold nothing of
    // what they held, over parts each block holds what it held with that done to it. copy_name's 0: no blocks
    uint64_t copy_name(Rect &from, Rect &to, const TransferRegs &regs);
    // (many copies that read copies wait for the store: it is to be given them, flush, before another)
    bool copies_full() const { return copies_waiting_ >= 256; }
    void copy(Rect &from, Rect &to, const TransferRegs &regs, uint64_t name);

    // Written by something with no name (a picture into a frame, what the store was given at once)
    void write_unnamed(Rect &r);

    // The upload that wrote each of the rectangle's blocks last, or a part of it (the blocks in r.at's order); false
    // when one is not an upload's (a copy's, a picture's with no name, never written), or its bytes are not known.
    // Nothing is given to the store for it
    bool uploads_of(Rect &r, BlockUploads &out);

    // The uploads and copies the store has not had yet given to it, in their order
    void flush();
    bool anything_to_flush() const { return unapplied_ != 0 || !pending_.empty(); }
    // Every write put into the tables by block
    void settle_all();

    const Counts &counts() const { return counts_; }
    size_t rects() const { return all_.size(); }
    size_t uploads_held() const { return sent_.size(); }
    size_t bytes_held() const; // (the bytes waiting for the store)
    unsigned waiting() const { return unsigned(unapplied_ + pending_.size()); }

private:
    // An upload or a copy that still owns blocks: what the store is given when a texture needs it
    struct Sent {
        uint32_t live = 0, block = kNoBlock;
        bool applied = false; // the store has it
        // (a copy: no bytes. The entries it reads stay for it though they own no block any more, `held` counting
        // those that wait for this one)
        bool copy = false;
        uint32_t held = 0;
        uint32_t rect = 0; // (an upload over parts of blocks: its place)
        std::vector<uint32_t> needs;
        TransferRegs regs;
        Bytes bytes; // (until applied; and after it when they are kept: keep_bytes)
        size_t size = 0;
    };

    void make_writer(Rect &r);
    void add_writer(Rect &r, uint16_t index);
    void settle(Rect &r);
    uint32_t last_cover(const Rect &r, int32_t &cover) const;
    void settle_over(Rect &r, uint32_t since);
    void settle_for(Rect &r);
    uint64_t walk(const Rect &r);
    uint32_t take_blocks(const Rect &r, uint32_t id, uint32_t token, uint64_t op = 0, uint32_t rect = 0);
    void let_go(uint32_t id);
    void let_go_needs(const std::vector<uint32_t> &needs);
    void written(Rect &r, uint32_t id, uint64_t name, uint64_t layer);
    void not_pending(int32_t writer);

    TextureStore &store_;
    BytesOf bytes_of_;
    const bool by_place_, keep_bytes_;
    uint32_t generation_ = 1;
    uint64_t epoch_ = 1;
    uint32_t serial_ = 0; // the writes' numbers
    uint32_t fresh_serial_ = 0;
    uint32_t unapplied_ = 0, copies_waiting_ = 0; // (of sent_)

    // the rectangles, by what asks; the last ones asked for by a few of the key's bits (a find in the map divides, and
    // follows a chain); and each one's lowest and highest block, side by side
    std::unordered_map<uint64_t, Rect> rects_;
    struct Recent {
        uint64_t key = 0;
        Rect *rect = nullptr;
    };
    std::array<Recent, 256> recent_{};
    std::vector<Rect *> all_;
    std::vector<uint32_t> spans_;
    // the rectangles written (Rect::writer): each one's last write's number, what tells what its blocks held after it,
    // and where it is among those not settled (-1: it is settled)
    std::vector<Rect *> writers_;
    std::vector<uint32_t> written_;
    std::vector<uint64_t> layer_;
    std::vector<int32_t> pending_at_;
    std::vector<uint16_t> pending_;

    // by block: the upload that owns it (its number in sent_, 0 none), its token (0 not known, 1 never written), the
    // place of the upload that last wrote a part of it (0 when none has since a whole write) and its token before the
    // first upload to that place
    std::array<uint32_t, kBlocks> owner_{}, token_, part_{}, base_{};
    std::map<uint32_t, Sent> sent_; // in their order
    Counts counts_;
};

} // namespace pcr
