// chip_store.h: memory of the chip's that is given out and given back in any order (vita_gs.cpp: the models' and the
// textures'). What is asked for comes from one gap until that is used up, then from the largest there is, so that what is
// made together lies together and is one gap again once it is let go. Whoever gives a piece back sees to it that the chip
// is done with it. Pieces are whole lines of 16 bytes: nothing is lost between two.
#ifndef KF4_CHIP_STORE_H
#define KF4_CHIP_STORE_H

#include <cstdint>
#include <iterator>
#include <map>

struct ChipStore {
    uint8_t *base = nullptr;
    uint32_t size = 0, used = 0; // (used: the bytes given out)

    void open(uint8_t *memory, uint32_t bytes) {
        base = memory;
        size = memory ? bytes : 0;
        empty();
    }
    void empty() {
        used = at_ = 0;
        end_ = size;
        gaps_.clear();
    }
    bool holds(const void *p) const { return base && p >= base && p < base + size; }

    // Null: no gap is large enough. align: a power of 2
    void *take(uint32_t bytes, uint32_t align) {
        bytes = whole(bytes);
        align = align < LINE ? LINE : align;
        for (int tries = 0; tries < 2; tries++) {
            const uint32_t from = (at_ + align - 1) & ~(align - 1);
            if (from <= end_ && bytes <= end_ - from) {
                if (from > at_) {
                    gap(at_, from - at_);
                }
                at_ = from + bytes;
                used += bytes;
                return base + from;
            }
            auto largest = gaps_.end();
            for (auto i = gaps_.begin(); i != gaps_.end(); ++i) {
                if (largest == gaps_.end() || i->second > largest->second) {
                    largest = i;
                }
            }
            if (largest == gaps_.end() || largest->second < bytes + (align - LINE)) {
                return nullptr;
            }
            const uint32_t next = largest->first, next_end = next + largest->second, rest = at_, rest_end = end_;
            gaps_.erase(largest);
            at_ = next;
            end_ = next_end;
            if (rest_end > rest) {
                gap(rest, rest_end - rest);
            }
        }
        return nullptr;
    }
    // bytes: as they were asked for
    void give(const void *p, uint32_t bytes) {
        bytes = whole(bytes);
        used -= bytes;
        gap(uint32_t(static_cast<const uint8_t *>(p) - base), bytes);
    }
    size_t gaps() const { return gaps_.size(); }
    uint32_t left_in_gaps() const {
        uint32_t sum = end_ - at_;
        for (const auto &g : gaps_) {
            sum += g.second;
        }
        return sum;
    }

private:
    static constexpr uint32_t LINE = 16;
    static uint32_t whole(uint32_t bytes) { return (bytes + LINE - 1) & ~(LINE - 1); }

    void gap(uint32_t from, uint32_t bytes) {
        if (bytes == 0) {
            return;
        }
        auto after = gaps_.lower_bound(from);
        if (after != gaps_.end() && from + bytes == after->first) {
            bytes += after->second;
            after = gaps_.erase(after);
        }
        if (after != gaps_.begin()) {
            auto before = std::prev(after);
            if (before->first + before->second == from) {
                from = before->first;
                bytes += before->second;
                gaps_.erase(before);
            }
        }
        if (from + bytes == at_ && end_ > at_) { // (next to the one being given out)
            at_ = from;
        } else if (from == end_ && end_ > at_) {
            end_ = from + bytes;
        } else {
            gaps_[from] = bytes;
        }
    }

    uint32_t at_ = 0, end_ = 0;           // the gap being given out
    std::map<uint32_t, uint32_t> gaps_;   // the others: where, how long
};

#endif
