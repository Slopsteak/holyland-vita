// Which upload or copy wrote each block of the GS's memory last (block_owners.h).
#include "block_owners.h"

#include <algorithm>
#include <utility>

#include "gsn_vram.h"

namespace pcr {

namespace {

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
}

// A write's name as its blocks' token (0: not known, 1: never written)
uint32_t token_of(uint64_t name) {
    return std::max(uint32_t(name ^ name >> 32), 2u);
}

// A block's token after a write of a part of it
uint32_t part_token(uint64_t op, uint32_t old) {
    return std::max(uint32_t(mix(mix(op, old), 0x2545F491) >> 16), 2u);
}

// An upload over parts of blocks: its name as what it does to each of them, and its place
uint64_t part_op(uint64_t name) {
    return name | uint64_t(1) << 63;
}

uint32_t place_of(const TransferRegs &regs) {
    return uint32_t(mix(mix(mix(0, regs.bitbltbuf >> 32), regs.trxpos >> 32), regs.trxreg)) | 1u;
}

// What the blocks hold that nothing known by place has written (since tidy): one thing until they are written
constexpr uint64_t kNothingWritten = 0x6A09E667F3BCC909ull;

enum class Shares { none, some, all };

// Whether w has some of q's blocks, or all of them
Shares shares(const BlockOwners::Rect &w, const BlockOwners::Rect &q) {
    bool some = false, all = true;
    size_t j = 0;
    for (const auto &[page, blocks] : q.pages) {
        while (j < w.pages.size() && w.pages[j].first < page) {
            j++;
        }
        const uint32_t has = j < w.pages.size() && w.pages[j].first == page ? w.pages[j].second : 0;
        some |= (has & blocks) != 0;
        all &= (blocks & ~has) == 0;
    }
    return !some ? Shares::none : all ? Shares::all : Shares::some;
}

// Whether the two of them have all of q's blocks between them
bool cover_together(const BlockOwners::Rect &a, const BlockOwners::Rect &b, const BlockOwners::Rect &q) {
    if (std::min(a.lo, b.lo) > q.lo || std::max(a.hi, b.hi) < q.hi) {
        return false;
    }
    size_t i = 0, j = 0;
    for (const auto &[page, blocks] : q.pages) {
        while (i < a.pages.size() && a.pages[i].first < page) {
            i++;
        }
        while (j < b.pages.size() && b.pages[j].first < page) {
            j++;
        }
        const uint32_t has = (i < a.pages.size() && a.pages[i].first == page ? a.pages[i].second : 0) |
                             (j < b.pages.size() && b.pages[j].first == page ? b.pages[j].second : 0);
        if (blocks & ~has) {
            return false;
        }
    }
    return true;
}

} // namespace

BlockOwners::BlockOwners(TextureStore &store, BytesOf bytes_of, bool by_place, bool keep_bytes)
    : store_(store), bytes_of_(bytes_of), by_place_(by_place), keep_bytes_(keep_bytes) {
    token_.fill(1);
}

// ---- The rectangles --------------------------------------------------------------------------------

BlockOwners::Rect &BlockOwners::rect(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x0, uint32_t y0, uint32_t w,
                                     uint32_t h) {
    // (each number in bits of its own, and hashed before the size is put in: with the corner laid over the buffer, 64
    // pixels along in one buffer was the start of the one 64 blocks from it)
    const uint64_t key = mix(mix(0, uint64_t(bp) | uint64_t(bw) << 14 | uint64_t(psm) << 20 | uint64_t(x0) << 26 | uint64_t(y0) << 37),
                             uint64_t(w) | uint64_t(h) << 16);
    Recent &recent = recent_[uint32_t(key ^ key >> 40) & (recent_.size() - 1)];
    if (by_place_ && recent.rect && recent.key == key) {
        return *recent.rect;
    }
    const auto [found, made] = rects_.try_emplace(key);
    Rect &r = found->second;
    recent = {key, &r};
    if (!made) {
        return r;
    }
    if (gsn_psm_valid(int(psm)) && w != 0 && h != 0) {
        // (a block's pixels in each format)
        const uint32_t cw = psm == 0x14 ? 32 : psm == 0x13 || psm == 0x02 || psm == 0x0A || psm == 0x32 || psm == 0x3A ? 16 : 8;
        const uint32_t ch = psm == 0x13 || psm == 0x14 ? 16 : 8;
        r.whole = x0 % cw == 0 && y0 % ch == 0 && w % cw == 0 && h % ch == 0;
        for (uint32_t y = y0 & ~(ch - 1); y < y0 + h; y += ch) {
            for (uint32_t x = x0 & ~(cw - 1); x < x0 + w; x += cw) {
                // (a transfer's coordinates wrap at 2048)
                r.at.push_back(uint16_t(gsn_vram_offset(psm, bp, std::max(bw, 1u), x % 2048, y % 2048, nullptr) / 256 % kBlocks));
            }
        }
    }
    all_.push_back(&r);
    uint32_t lo = 0xFFFF, hi = 0; // (none: no span meets it)
    if (!r.at.empty()) {
        const auto ends = std::minmax_element(r.at.begin(), r.at.end());
        r.lo = *ends.first;
        r.hi = *ends.second;
        lo = r.lo;
        hi = r.hi;
    }
    spans_.push_back(lo | hi << 16);
    if (!by_place_) {
        return r;
    }
    std::array<uint32_t, kBlocks / 32> has{};
    for (uint16_t at : r.at) {
        has[at / 32] |= 1u << (at % 32);
    }
    for (uint32_t page = lo / 32; page <= hi / 32 && lo <= hi; page++) {
        if (has[page]) {
            r.pages.emplace_back(uint16_t(page), has[page]);
        }
    }
    for (size_t i = 0; i < writers_.size(); i++) {
        if (writers_[i]->lo <= hi && writers_[i]->hi >= lo) {
            add_writer(r, uint16_t(i));
        }
    }
    return r;
}

// A rectangle written, in the list of r if it has any of its blocks
void BlockOwners::add_writer(Rect &r, uint16_t index) {
    const Rect &w = *writers_[index];
    const Shares s = &r == &w ? Shares::all : shares(w, r);
    if (s == Shares::all) {
        // (its own first: holds() begins after it)
        r.over.insert(r.over.begin() + (&r == &w ? 0 : std::ptrdiff_t(r.covers)), index);
        r.covers++;
    } else if (s == Shares::some) {
        for (size_t i = r.covers; i < r.over.size() && r.pairs.size() < 8; i++) {
            if (cover_together(w, *writers_[r.over[i]], r)) {
                r.pairs.emplace_back(index, r.over[i]);
            }
        }
        r.over.push_back(index);
    }
}

// Written for the first time: every rectangle that shares a block with it has it in its list
void BlockOwners::make_writer(Rect &w) {
    const uint16_t index = uint16_t(writers_.size());
    w.writer = index;
    writers_.push_back(&w);
    written_.push_back(0);
    layer_.push_back(0);
    pending_at_.push_back(-1);
    for (size_t i = 0; i < all_.size(); i++) {
        if ((spans_[i] & 0xFFFF) <= w.hi && spans_[i] >> 16 >= w.lo) {
            add_writer(*all_[i], index);
        }
    }
}

void BlockOwners::tidy(size_t most) {
    if (!by_place_ || all_.size() <= most) {
        return;
    }
    settle_all();
    recent_.fill(Recent{});
    all_.clear();
    spans_.clear();
    writers_.clear();
    written_.clear();
    layer_.clear();
    pending_at_.clear();
    rects_.clear();
    generation_++;
}

// ---- What the blocks hold -------------------------------------------------------------------------

// By their tokens, a block at a time
uint64_t BlockOwners::walk(const Rect &r) {
    uint32_t a = 0x9E3779B9u, b = uint32_t(r.at.size());
    for (uint16_t at : r.at) {
        uint32_t token = token_[at];
        if (token == 0) {
            token = token_[at] = 0xC0000000u | (++fresh_serial_ & 0x3FFFFFFFu);
            counts_.fresh_tokens++;
        }
        a = (a ^ token) * 0x85EBCA6Bu;
        b = (b + token) * 0xC2B2AE35u;
        b ^= b >> 15;
    }
    const uint64_t h = uint64_t(a) << 32 | b;
    return h ? h : 1;
}

uint64_t BlockOwners::signature(Rect &r) {
    if (!by_place_) {
        return walk(r);
    }
    // the last write that covers it (or the older of two that do together), and those since that touch it, in their
    // order: each block of it holds what the last of them over it wrote, and each of them has a `layer` that says what
    // that is. (The same key, the same tokens; not the other way round: two writes apart from each other, in another
    // order, are another key)
    constexpr size_t MOST = 24;
    std::array<std::pair<uint32_t, uint16_t>, MOST> since;
    size_t n = 0;
    int32_t cover = -1;
    const uint32_t last = last_cover(r, cover);
    uint64_t key = cover >= 0 ? layer_[size_t(cover)] : kNothingWritten;
    const uint16_t *over = r.over.data();
    const size_t count = r.over.size();
    for (size_t i = r.covers; i < count; i++) {
        const uint32_t at = written_[over[i]];
        if (at >= last && at != 0) {
            if (n == MOST) {
                counts_.keys_new++;
                settle_over(r, last);
                return walk(r);
            }
            size_t to = n++;
            for (; to > 0 && since[to - 1].first > at; to--) {
                since[to] = since[to - 1];
            }
            since[to] = {at, over[i]};
        }
    }
    for (size_t k = 0; k < n; k++) {
        key = mix(mix(key, since[k].second + 1u), layer_[since[k].second]);
    }
    for (uint32_t i = 0, k = r.kept_last; i < Rect::KEPT; i++, k = (k + Rect::KEPT - 1) % Rect::KEPT) {
        if (r.keys[k] == key && r.signatures[k] != 0) {
            counts_.keys_kept++;
            r.kept_last = uint16_t(k);
            return r.signatures[k];
        }
    }
    counts_.keys_new++;
    settle_over(r, last);
    const uint64_t signature = walk(r);
    r.keys[r.kept_next] = key;
    r.signatures[r.kept_next] = signature;
    r.kept_last = r.kept_next;
    r.kept_next = uint16_t((r.kept_next + 1) % Rect::KEPT);
    return signature;
}

// (the bytes' name hashed before the place is put in: a known block's id is a small number, and laid over the place 64
// blocks on, with the id that differs by 64, it gave two uploads that share blocks one name)
uint64_t BlockOwners::upload_name(uint64_t bytes, const TransferRegs &regs) {
    return mix(mix(mix(mix(0, bytes), regs.bitbltbuf >> 32), regs.trxpos >> 32), regs.trxreg);
}

bool BlockOwners::holds(Rect &r, uint64_t name) {
    if (by_place_) {
        if (r.writer < 0 || r.name != name || name == 0) {
            return false;
        }
        const uint32_t mine = written_[size_t(r.writer)];
        for (size_t i = 1; i < r.over.size(); i++) {
            if (written_[r.over[i]] > mine) {
                return false;
            }
        }
        return true;
    }
    if (r.whole) {
        const uint32_t token = token_of(name);
        return std::all_of(r.at.begin(), r.at.end(), [&](uint16_t at) { return token_[at] == token; });
    }
    const uint64_t op = part_op(name);
    return r.name != 0 && std::all_of(r.at.begin(), r.at.end(), [&](uint16_t at) {
        return part_[at] == uint32_t(r.name) && token_[at] == part_token(op, base_[at]);
    });
}

// ---- Writes ---------------------------------------------------------------------------------------

void BlockOwners::written(Rect &r, uint32_t id, uint64_t name, uint64_t layer) {
    epoch_++;
    if (!by_place_) {
        return;
    }
    if (r.writer < 0) {
        make_writer(r);
    }
    r.name = name;
    written_[size_t(r.writer)] = id;
    layer_[size_t(r.writer)] = layer;
}

void BlockOwners::not_pending(int32_t writer) {
    const int32_t at = pending_at_[size_t(writer)];
    const uint16_t last = pending_.back();
    pending_[size_t(at)] = last;
    pending_at_[last] = at;
    pending_.pop_back();
    pending_at_[size_t(writer)] = -1;
}

// The blocks are another write's from here on, but for those written after it: the uploads that owned them hold one
// block less each, and one that holds none is let go (the store never needed it). How many it took.
// (op: a write of a part of each block, which then holds what it held with that done to it; rect: an upload's place,
// and what the block held before an upload to that same place is what it held before the first such)
uint32_t BlockOwners::take_blocks(const Rect &r, uint32_t id, uint32_t token, uint64_t op, uint32_t rect) {
    uint32_t last = 0, taken = 0;
    Sent *owner = nullptr;
    for (uint16_t at : r.at) {
        const uint32_t old = owner_[at];
        if (id != 0 && old >= id) {
            continue;
        }
        if (old != 0) {
            if (old != last) {
                last = old;
                owner = &sent_.find(old)->second;
            }
            if (--owner->live == 0) {
                if (owner->held == 0) {
                    let_go(old);
                }
                last = 0;
            }
        }
        owner_[at] = id;
        if (op) {
            uint32_t before = token_[at];
            if (rect && part_[at] == rect) {
                before = base_[at];
            } else if (rect) {
                base_[at] = before;
            }
            part_[at] = rect;
            token_[at] = part_token(op, before);
        } else {
            part_[at] = 0;
            token_[at] = token;
        }
        taken++;
    }
    if (id != 0) {
        sent_.find(id)->second.live = taken;
    }
    return taken;
}

// An entry that owns no block and that no copy waits for: gone, and with it its hold on what it read
void BlockOwners::let_go(uint32_t id) {
    auto it = sent_.find(id);
    const std::vector<uint32_t> needs = std::move(it->second.needs);
    unapplied_ -= !it->second.applied;
    copies_waiting_ -= it->second.copy && !it->second.applied;
    sent_.erase(it);
    let_go_needs(needs);
}

void BlockOwners::let_go_needs(const std::vector<uint32_t> &needs) {
    for (uint32_t n : needs) {
        auto d = sent_.find(n);
        if (d != sent_.end() && --d->second.held == 0 && d->second.live == 0) {
            let_go(n);
        }
    }
}

// A rectangle's last write put into the tables, where nothing was written after it
void BlockOwners::settle(Rect &r) {
    not_pending(r.writer);
    const uint32_t id = written_[size_t(r.writer)];
    Sent &sent = sent_[id];
    unapplied_++;
    const uint32_t taken = take_blocks(r, id, token_of(r.name));
    counts_.settled_blocks += taken;
    if (taken == 0) {
        sent_.erase(id);
        unapplied_--;
        counts_.never_settled++;
        r.bytes.reset();
        return;
    }
    counts_.settled++;
    sent.block = r.block;
    sent.regs = r.regs;
    sent.size = r.size;
    sent.bytes = r.block != kNoBlock ? bytes_of_(r.block) : std::move(r.bytes);
    r.bytes.reset();
}

// The number of the last write since which all of its blocks were written: the last that covers it, `cover`, or the
// older of two that do together (cover -1). 0: none
uint32_t BlockOwners::last_cover(const Rect &r, int32_t &cover) const {
    uint32_t last = 0;
    for (uint32_t i = 0; i < r.covers; i++) {
        const uint32_t at = written_[r.over[i]];
        if (at > last) {
            last = at;
            cover = r.over[i];
        }
    }
    for (const auto &[a, b] : r.pairs) {
        const uint32_t both = std::min(written_[a], written_[b]);
        if (both > last) {
            last = both;
            cover = -1;
        }
    }
    return last;
}

// Those not settled yet that share a block with it, from the write of number `since` on. From its last cover on: its
// blocks' tokens and owners are then what they are, the older ones having none of them any more
void BlockOwners::settle_over(Rect &r, uint32_t since) {
    if (pending_.empty()) {
        return;
    }
    for (uint16_t w : r.over) {
        if (pending_at_[w] >= 0 && written_[w] >= since) {
            settle(*writers_[w]);
        }
    }
}

void BlockOwners::settle_for(Rect &r) {
    int32_t cover = -1;
    settle_over(r, last_cover(r, cover));
}

void BlockOwners::settle_all() {
    while (!pending_.empty()) {
        settle(*writers_[pending_.back()]);
    }
}

void BlockOwners::upload(Rect &r, const TransferRegs &regs, uint64_t name, uint32_t block, size_t size, Bytes bytes) {
    const uint32_t id = ++serial_;
    if (r.whole) {
        if (by_place_) {
            written(r, id, name, name);
            if (pending_at_[size_t(r.writer)] < 0) {
                pending_at_[size_t(r.writer)] = int32_t(pending_.size());
                pending_.push_back(uint16_t(r.writer));
            } else {
                counts_.never_settled++; // (the one before to this same place)
            }
            r.block = block;
            r.size = size;
            r.regs = regs;
            r.bytes = std::move(bytes);
            return;
        }
        Sent &sent = sent_[id];
        sent.block = block;
        sent.regs = regs;
        sent.size = size;
        sent.bytes = block != kNoBlock ? bytes_of_(block) : std::move(bytes);
        unapplied_++;
        counts_.settled++;
        counts_.settled_blocks += take_blocks(r, id, token_of(name));
        written(r, id, name, name);
        return;
    }
    // over parts of blocks: what they hold is asked for first
    settle_for(r);
    walk(r);
    const uint32_t rect = place_of(regs);
    Sent &sent = sent_[id];
    sent.block = block;
    sent.regs = regs;
    sent.size = size;
    sent.bytes = block != kNoBlock ? bytes_of_(block) : std::move(bytes);
    // what the store must have had first: the blocks' owners, or for one that is an upload to this same place (all of
    // it written over), what that one waited for
    sent.rect = rect;
    auto need = [&](uint32_t owner) {
        if (std::find(sent.needs.begin(), sent.needs.end(), owner) == sent.needs.end()) {
            sent_.find(owner)->second.held++;
            sent.needs.push_back(owner);
        }
    };
    for (uint16_t at : r.at) {
        const uint32_t owner = owner_[at];
        if (owner == 0) {
            continue;
        }
        const Sent &before = sent_.find(owner)->second;
        if (before.applied) {
            continue;
        }
        if (part_[at] == rect && before.rect == rect) {
            for (uint32_t n : before.needs) {
                need(n);
            }
        } else {
            need(owner);
        }
    }
    unapplied_++;
    take_blocks(r, id, 0, part_op(name), rect);
    written(r, id, name, by_place_ ? walk(r) : 0);
    if (!by_place_) {
        r.name = rect; // (holds: the place its blocks have if it wrote them last)
    }
}

uint64_t BlockOwners::copy_name(Rect &from, Rect &to, const TransferRegs &regs) {
    if (from.at.empty() || to.at.empty()) {
        return 0;
    }
    const uint64_t reads = signature(from);
    if (!to.whole) {
        signature(to); // (each of its blocks has a name)
    }
    return mix(mix(mix(reads, regs.bitbltbuf), regs.trxpos), regs.trxreg) | uint64_t(1) << 63;
}

void BlockOwners::copy(Rect &from, Rect &to, const TransferRegs &regs, uint64_t name) {
    settle_for(from);
    if (!to.whole) {
        settle_for(to);
    } else if (to.writer >= 0 && by_place_ && pending_at_[size_t(to.writer)] >= 0) {
        not_pending(to.writer); // (all of it written over, and nothing that reads it is left)
        to.bytes.reset();
        counts_.never_settled++;
    }
    const uint32_t id = ++serial_;
    Sent &sent = sent_[id];
    sent.copy = true;
    sent.regs = regs;
    // what it reads that the store has not had: the source's owners and, over parts of blocks, the destination's
    auto need = [&](const Rect &r) {
        for (uint16_t at : r.at) {
            const uint32_t owner = owner_[at];
            if (owner == 0 || std::find(sent.needs.begin(), sent.needs.end(), owner) != sent.needs.end()) {
                continue;
            }
            Sent &read = sent_.find(owner)->second;
            if (!read.applied) {
                read.held++;
                sent.needs.push_back(owner);
            }
        }
    };
    need(from);
    if (!to.whole) {
        need(to);
    }
    unapplied_++;
    copies_waiting_++;
    take_blocks(to, id, token_of(name), to.whole ? 0 : name);
    written(to, id, name, to.whole || !by_place_ ? name : walk(to));
}

void BlockOwners::write_unnamed(Rect &r) {
    settle_over(r, 0); // (all: a block with no owner has no number to go by)
    take_blocks(r, 0, 0);
    const uint32_t id = ++serial_;
    written(r, id, 0, mix(0x510E527FADE682D1ull, id));
}

// ---- The store ------------------------------------------------------------------------------------

bool BlockOwners::uploads_of(Rect &r, BlockUploads &out) {
    out.uploads.clear();
    out.of.clear();
    settle_for(r);
    uint32_t last = 0;
    size_t at = 0; // (last's place among them)
    for (uint16_t block : r.at) {
        const uint32_t id = owner_[block];
        if (id == 0) {
            return false;
        }
        if (id != last) {
            last = id;
            for (at = 0; at < out.uploads.size() && out.uploads[at].id != id; at++) {
            }
            if (at == out.uploads.size()) {
                const Sent &sent = sent_.find(id)->second;
                if (sent.copy || !sent.bytes || at == 256) {
                    return false;
                }
                out.uploads.push_back({id, sent.regs, sent.bytes});
            }
        }
        out.of.push_back(uint8_t(at));
    }
    return !r.at.empty();
}

void BlockOwners::flush() {
    settle_all();
    if (unapplied_ == 0) {
        return;
    }
    std::vector<uint32_t> copies; // (and uploads over parts of blocks: all that kept others for themselves)
    for (auto &[id, sent] : sent_) {
        if (sent.applied) {
            continue;
        }
        if (!sent.needs.empty()) {
            copies.push_back(id);
        }
        if (sent.copy) {
            store_.copied(sent.regs);
            counts_.copies_applied++;
        } else if (!sent.bytes || sent.bytes->size() < sent.size) {
            counts_.lost++;
        } else {
            const std::span<const uint8_t> bytes(sent.bytes->data(), sent.size);
            // (a map's packs are sent to the same places in turn, 10 MB a frame into 4: most of what each wrote is
            // another's by now. But all of one that a copy, or an upload over parts of its blocks, waits for)
            const BlocksHeld still = {owner_.data(), id};
            const BlocksHeld *held = sent.held == 0 ? &still : nullptr;
            const bool taken = sent.block == kNoBlock ? store_.upload(sent.regs, bytes, &sent.bytes, held)
                                                      : store_.upload_known(sent.regs, bytes, sent.block, &sent.bytes, held);
            // (the store's copy, which it has while a block is this one's: not two of them)
            sent.bytes = keep_bytes_ && taken ? store_.chunk_bytes(store_.last_chunk()) : nullptr;
            counts_.uploads_applied++;
        }
        sent.applied = true;
    }
    unapplied_ = 0;
    copies_waiting_ = 0;
    // (the store has what the copies read: nothing is kept for them)
    for (uint32_t id : copies) {
        auto it = sent_.find(id);
        if (it != sent_.end()) {
            const std::vector<uint32_t> needs = std::move(it->second.needs);
            it->second.needs.clear();
            let_go_needs(needs);
        }
    }
}

size_t BlockOwners::bytes_held() const {
    size_t n = 0;
    for (const auto &[id, sent] : sent_) {
        n += sent.bytes && !sent.applied ? sent.bytes->size() : 0;
    }
    return n;
}

} // namespace pcr
