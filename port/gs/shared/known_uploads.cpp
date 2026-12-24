// Texture uploads known by where they come from (known_uploads.h).
#include "port/render.h"
#include "known_uploads.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

__attribute__((weak)) int rd_heap_tight; // (port/include/port/render.h; in port/render/render.cpp too, for what links one)

#ifdef __vita__
// (port/include/port/platform.h's, a C header: where the disc's reads were written)
extern "C" int port_disc_wrote_over(uint32_t since, const void *start, size_t bytes, uint32_t *now);
#endif

namespace pcr {

namespace {

// A GIF tag's low half: NLOOP, EOP, FLG 0 (PACKED), NREG 1; its high half: REGS, one A+D
uint64_t ad_tag_low(uint32_t nloop, bool eop) {
    return uint64_t(nloop & 0x7FFF) | (eop ? uint64_t(1) << 15 : 0) | uint64_t(1) << 60;
}
constexpr uint64_t ad_tag_high = 0xE;

void put_qword(std::vector<uint8_t> &out, uint64_t low, uint64_t high) {
    const size_t at = out.size();
    out.resize(at + 16);
    std::memcpy(out.data() + at, &low, 8);
    std::memcpy(out.data() + at + 8, &high, 8);
}

// memcmp() == 0, for bytes that are nearly always the same and in neither cache: what comes next asked for ahead, and
// one answer at the end (a Cortex-A9 waits some 20 cycles to have a NEON register's word)
bool same_memory(const uint8_t *a, const uint8_t *b, size_t bytes) {
#if defined(__ARM_NEON)
    uint8x16_t other = vdupq_n_u8(0);
    size_t i = 0;
    for (; i + 32 <= bytes; i += 32) {
        __builtin_prefetch(a + i + 128);
        __builtin_prefetch(b + i + 128);
        other = vorrq_u8(other, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
        other = vorrq_u8(other, veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16)));
    }
    const uint64x2_t words = vreinterpretq_u64_u8(other);
    return (vgetq_lane_u64(words, 0) | vgetq_lane_u64(words, 1)) == 0 && std::memcmp(a + i, b + i, bytes - i) == 0;
#else
    return std::memcmp(a, b, bytes) == 0;
#endif
}

// A copy of bytes that are in neither cache, into memory that is not either: 1 KB at a time, the next 1 KB of both asked
// for meanwhile. The C library's took a Vita 10 ms for the menu's 1 MB, the time of a wait for each line of 32 bytes.
// (The reads are there to go no faster than the lines come: a Cortex-A9 has room for four asked for.)
// KF4_VITA_NAME_COPY=0: the C library's copy, and its memcmp for a block compared whole, as until 2026-12-24
bool copy_ahead() {
    static const bool ahead = !(getenv("KF4_VITA_NAME_COPY") && atoi(getenv("KF4_VITA_NAME_COPY")) == 0);
    return ahead;
}
KnownBlocks::Bytes kept_copy(std::span<const uint8_t> data) {
    constexpr size_t part = 1024, line = 32;
    if (data.size() < 2 * part || !copy_ahead()) {
        return std::make_shared<const std::vector<uint8_t>>(data.begin(), data.end());
    }
    auto copy = std::make_shared<std::vector<uint8_t>>();
    copy->reserve(data.size());
    const uint8_t *from = data.data(), *to = copy->data();
    for (size_t at = 0; at < data.size(); at += part) {
        const size_t n = std::min(part, data.size() - at);
        uint32_t read = 0;
        for (size_t i = at; i < at + n; i += line) {
            __builtin_prefetch(from + i + part);
            __builtin_prefetch(to + i + part);
            read += from[i];
        }
        asm volatile("" : : "r"(read));
        copy->insert(copy->end(), from + at, from + at + n);
    }
    return copy;
}

// Where a block of 4 KB or more is looked at (same_bytes): 16 bytes at each of 16 places spread over it
constexpr size_t PLACES = 16, PLACED = 4096;
size_t place_step(size_t bytes) {
    return (bytes - 16) / (PLACES - 1);
}

} // namespace

void KnownBlocks::add(uint32_t id, Bytes bytes) {
    std::lock_guard<std::mutex> hold(lock_);
    blocks_[id] = std::move(bytes);
}

KnownBlocks::Bytes KnownBlocks::find(uint32_t id) const {
    std::lock_guard<std::mutex> hold(lock_);
    auto found = blocks_.find(id);
    return found == blocks_.end() ? nullptr : found->second;
}

void KnownBlocks::forget(uint32_t id) {
    std::lock_guard<std::mutex> hold(lock_);
    blocks_.erase(id);
}

size_t KnownBlocks::count() const {
    std::lock_guard<std::mutex> hold(lock_);
    return blocks_.size();
}

KnownBlocks &process_known_blocks() {
    static KnownBlocks blocks;
    return blocks;
}

KnownUploads::KnownUploads(KnownBlocks &blocks, size_t kept_bytes_cap, uint32_t min_qwords, Look look)
    : blocks_(blocks), cap_(kept_bytes_cap), min_qwords_(min_qwords), look_(look) {}

std::span<const uint8_t> KnownUploads::rewrite(std::span<const uint8_t> feed, uint32_t ee_address,
                                               std::span<const PcrImageRun> runs, std::span<const uint8_t> image) {
    const size_t qwords = feed.size() / 16;
    size_t copied_to = 0; // (the feed's qwords already in out_)
    bool named_any = false;
    for (const PcrImageRun &run : runs) {
        const size_t data_at = size_t(run.tag_qword) + 1;
        if (run.qwords < min_qwords_ || data_at < copied_to || data_at + run.qwords > qwords) {
            continue; // (too small to be worth a block, or not whole in the feed: as it came)
        }
        if (!named_any) {
            out_.clear();
            named_any = true;
        }
        const std::span<const uint8_t> data = (image.empty() ? feed : image).subspan(data_at * 16, size_t(run.qwords) * 16);
        const uint64_t key = uint64_t(ee_address + uint32_t(data_at * 16)) << 32 | run.qwords;
        const uint32_t id = name(key, data);
        out_.insert(out_.end(), feed.begin() + std::ptrdiff_t(copied_to * 16),
                    feed.begin() + std::ptrdiff_t(size_t(run.tag_qword) * 16));
        put_qword(out_, ad_tag_low(uint32_t(1 + forgets_.size()), run.eop != 0), ad_tag_high);
        put_qword(out_, id, PCR_KNOWN_UPLOAD_REG);
        for (uint32_t forgotten : forgets_) {
            put_qword(out_, uint64_t(forgotten) | PCR_KNOWN_UPLOAD_FORGET, PCR_KNOWN_UPLOAD_REG);
        }
        forgets_.clear();
        copied_to = data_at + run.qwords;
        counts_.named++;
        counts_.named_bytes += data.size();
    }
    if (!named_any) {
        return feed;
    }
    out_.insert(out_.end(), feed.begin() + std::ptrdiff_t(copied_to * 16), feed.begin() + std::ptrdiff_t(qwords * 16));
    return out_;
}

// Whether the data is the block's kept copy
bool KnownUploads::same_bytes(Block &b, std::span<const uint8_t> data) {
    if (look_ == Look::whole) {
        return std::memcmp(b.bytes->data(), data.data(), data.size()) == 0;
    }
    // A Vita compares the 10 MB a frame of a full map far too slowly to do it at each send (a third of a frame's
    // time; even a few bytes at 64 places of each block cost a tenth, in cache misses). The game builds its upload
    // packets once, when a texture table is loaded, so there a block is looked at once in 128 names (about a frame
    // at a full map): 16 bytes at each of 16 places spread over it, and every 8th look the next 4 KB of it whole (the
    // blocks' 8ths apart, by their ids). It was the whole block every 64th look, and as a map's blocks are first named
    // together they were all compared whole in one frame: 35 to 55 ms, every two seconds. A change to a texture's pixels
    // is seen up to a frame late where a place has it, some seconds (64 KB: four) where none does.
    // NOT exact, unlike every other host.
    //
    // The places' bytes are a cache line each, in the game's memory and in the kept copy: 32 misses one after another.
    // So the kept copy's are kept side by side as well, and the game's are all asked for before the first is read.
    const bool apart = look_ == Look::places_apart;
    if (data.size() >= PLACED) {
        if (serial_ - b.last_checked < 128) {
            return true;
        }
        b.last_checked = serial_;
        const size_t step = place_step(data.size());
        if (!apart) {
            for (size_t i = 0; i < PLACES; i++) {
                __builtin_prefetch(data.data() + i * step);
            }
        }
        for (size_t i = 0; i < PLACES; i++) {
            if (std::memcmp(apart ? b.bytes->data() + i * step : b.places.data() + i * 16, data.data() + i * step, 16) != 0) {
                return false;
            }
        }
        if ((b.named_times++ + b.id) % 8 != 0) {
            return true;
        }
        const size_t from = b.next_part < data.size() ? b.next_part : 0, part = std::min<size_t>(4096, data.size() - from);
        b.next_part = from + part;
        return apart ? std::memcmp(b.bytes->data() + from, data.data() + from, part) == 0
                     : same_memory(b.bytes->data() + from, data.data() + from, part);
    }
    return apart ? std::memcmp(b.bytes->data(), data.data(), data.size()) == 0
                 : same_memory(b.bytes->data(), data.data(), data.size());
}

#ifdef __vita__
// Whether the data is the block's kept copy, for a block of name_data's that is in a steady run (sent a moment ago,
// no read of the disc written over it since): 16 bytes at each of 64 places spread over it, and 4 KB of it whole,
// the next 4 KB each time. What could still be another picture is one the game's own code wrote there between two
// sends, alike at every place looked at: seen as the whole parts come round.
static bool steady_bytes(const std::vector<uint8_t> &kept, std::span<const uint8_t> data, size_t &next_part) {
    constexpr size_t places = 64, part = 4096;
    if (data.size() != kept.size() || data.size() < 2 * part) {
        return data.size() == kept.size() && std::memcmp(kept.data(), data.data(), data.size()) == 0;
    }
    const size_t step = (data.size() - 16) / (places - 1);
    for (size_t i = 0; i < places; i++) {
        if (std::memcmp(kept.data() + i * step, data.data() + i * step, 16) != 0) {
            return false;
        }
    }
    if (next_part + part > data.size()) {
        next_part = 0;
    }
    const bool same = std::memcmp(kept.data() + next_part, data.data() + next_part, part) == 0;
    next_part += part;
    return same;
}
#endif

uint32_t KnownUploads::name(uint64_t key, std::span<const uint8_t> data, bool steady) {
    serial_++;
    auto found = by_place_.find(key);
    if (found != by_place_.end()) {
        Block &b = found->second;
#ifdef __vita__
        if (steady ? steady_bytes(*b.bytes, data, b.next_part)
                   : key >> 31 & 1 ? b.bytes->size() == data.size() &&
                                         (copy_ahead() ? same_memory(b.bytes->data(), data.data(), data.size())
                                                       : std::memcmp(b.bytes->data(), data.data(), data.size()) == 0)
                                   : same_bytes(b, data)) {
#else
        (void)steady;
        if (same_bytes(b, data)) {
#endif
            b.last_named = serial_;
            return b.id;
        }
        counts_.changed++;
        forgets_.push_back(b.id);
        counts_.forgotten++;
        counts_.kept_bytes -= b.bytes->size();
        by_place_.erase(found);
    }
    return add(key, data);
}

uint32_t KnownUploads::add(uint64_t key, std::span<const uint8_t> data) {
    Block b;
    b.id = next_id_++;
    b.bytes = kept_copy(data);
    b.last_named = serial_;
    if (look_ == Look::places && data.size() >= PLACED) {
        for (size_t i = 0; i < PLACES; i++) {
            std::memcpy(b.places.data() + i * 16, data.data() + i * place_step(data.size()), 16);
        }
    }
    // (added before any feed names it: the renderer's thread finds it as it meets the name)
    blocks_.add(b.id, b.bytes);
    counts_.added++;
    counts_.kept_bytes += data.size();
    const uint32_t id = b.id;
    by_place_.emplace(key, std::move(b));
    let_go_past_cap(key);
    return id;
}

// The least recently named blocks let go while the kept bytes are past the cap (never keep_key's, just named)
void KnownUploads::let_go_past_cap(uint64_t keep_key) {
    // (8 MB at most while a Vita's heap is nearly full: port/include/port/render.h, rd_heap_tight)
    const size_t cap = __atomic_load_n(&rd_heap_tight, __ATOMIC_RELAXED) ? std::min(cap_, size_t(8) << 20) : cap_;
    if (counts_.kept_bytes <= cap || by_place_.size() <= 1) {
        return;
    }
    // (an eighth of the cap at once: the blocks are all looked through for it, which at each new block past the cap took
    // a Vita 50 ms in the frames a map's new pictures came in)
    std::vector<std::pair<uint64_t, uint64_t>> by_age; // (last named, key)
    by_age.reserve(by_place_.size());
    for (const auto &[key, block] : by_place_) {
        if (key != keep_key) {
            by_age.emplace_back(block.last_named, key);
        }
    }
    std::sort(by_age.begin(), by_age.end());
    for (const auto &[named, key] : by_age) {
        if (counts_.kept_bytes <= cap - cap / 8) {
            break;
        }
        auto oldest = by_place_.find(key);
        forgets_.push_back(oldest->second.id);
        counts_.forgotten++;
        counts_.kept_bytes -= oldest->second.bytes->size();
        by_place_.erase(oldest);
    }
}

#ifdef __vita__
// A picture sent with the SDK's sceGsExecLoadImage: the title screen sends its pictures so every vblank, 2 MB of
// them from the files it read once, and the renderer named each by a hash of its bytes, 17 ms a vblank of the
// 16.7 there are. Here it is a block as rewrite()'s are (the key's bit 31 keeps the two kinds apart), compared
// whole when first met, when it was last sent more than half a second ago (a picture sent once is not the one a
// file read later to the same place holds), and when the disc wrote over it since (port_disc_wrote_over); in a
// steady run, at steady_bytes' places only.
std::span<const uint64_t> KnownUploads::name_data(std::span<const uint8_t> data, uint32_t ee_address) {
    const uint64_t key = uint64_t(ee_address) << 32 | uint64_t(1) << 31 | uint64_t(data.size() / 16);
    const uint64_t now_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count());
    bool steady = false;
    uint32_t writes = 0;
    auto found = by_place_.find(key);
    if (found != by_place_.end()) {
        const Block &b = found->second;
        steady = !port_disc_wrote_over(b.writes_seen, data.data(), data.size(), &writes) && now_us - b.named_us < 500000;
    } else {
        port_disc_wrote_over(0, data.data(), 0, &writes);
    }
    const uint32_t id = name(key, data, steady);
    Block &b = by_place_.find(key)->second;
    b.writes_seen = writes;
    b.named_us = now_us;
    counts_.named++;
    counts_.named_bytes += data.size();
    values_.clear();
    values_.push_back(id);
    for (uint32_t forgotten : forgets_) {
        values_.push_back(uint64_t(forgotten) | PCR_KNOWN_UPLOAD_FORGET);
    }
    forgets_.clear();
    return values_;
}
#endif

} // namespace pcr

namespace {

pcr::KnownUploads &process_known_uploads() {
#ifdef __vita__
    // (a Vita's heap is 100 MB for everything: the copies kept of the game's upload blocks stay small. A map's are 2
    // to 4 MB; the textures' store shares them.)
    // (KF4_VITA_NAME_PLACES=0: each place read from the kept copy itself: the same looks, more of them in no cache)
    using Look = pcr::KnownUploads::Look;
    static const char *places = getenv("KF4_VITA_NAME_PLACES");
    static pcr::KnownUploads uploads(pcr::process_known_blocks(), size_t(20) << 20, 8,
                                     places && atoi(places) == 0 ? Look::places_apart : Look::places);
#else
    static pcr::KnownUploads uploads(pcr::process_known_blocks());
#endif
    return uploads;
}

} // namespace

extern "C" const void *pcr_known_uploads_rewrite(const void *feed, size_t bytes, uint32_t ee_address,
                                                 const PcrImageRun *runs, size_t run_count, size_t *out_bytes) {
    const std::span<const uint8_t> out = process_known_uploads().rewrite(
        std::span<const uint8_t>(static_cast<const uint8_t *>(feed), bytes), ee_address,
        std::span<const PcrImageRun>(runs, run_count));
    *out_bytes = out.size();
    return out.data();
}

extern "C" const void *pcr_known_uploads_rewrite_from(const void *feed, const void *image, size_t bytes, uint32_t ee_address,
                                                      const PcrImageRun *runs, size_t run_count, size_t *out_bytes) {
    const std::span<const uint8_t> out = process_known_uploads().rewrite(
        std::span<const uint8_t>(static_cast<const uint8_t *>(feed), bytes), ee_address,
        std::span<const PcrImageRun>(runs, run_count), std::span<const uint8_t>(static_cast<const uint8_t *>(image), bytes));
    *out_bytes = out.size();
    return out.data();
}

#ifdef __vita__
extern "C" const uint64_t *pcr_known_uploads_name_data(const void *data, size_t bytes, uint32_t ee_address, size_t *count) {
    const std::span<const uint64_t> values =
        process_known_uploads().name_data(std::span<const uint8_t>(static_cast<const uint8_t *>(data), bytes), ee_address);
    *count = values.size();
    return values.data();
}
#endif

extern "C" uint32_t pcr_known_uploads_min_qwords(void) {
    return process_known_uploads().min_qwords();
}

extern "C" void pcr_known_uploads_print(FILE *out) {
    const pcr::KnownUploadsCounts &c = process_known_uploads().counts();
    fprintf(out,
            "[stats] known uploads: %llu named (%.1f MB not sent), %llu blocks kept (%llu changed), %llu let go, "
            "%.1f MB kept\n",
            (unsigned long long)c.named, double(c.named_bytes) / 1e6, (unsigned long long)c.added,
            (unsigned long long)c.changed, (unsigned long long)c.forgotten, double(c.kept_bytes) / 1e6);
}
