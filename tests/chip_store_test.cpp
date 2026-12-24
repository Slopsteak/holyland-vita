// chip_store_test: pieces taken and given back in any order never lie over each other, their sum is what is said to be
// used, and all given back is one gap again (port/gs/vita/chip_store.h).
#include "../port/gs/vita/chip_store.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

struct Piece {
    uint8_t *at;
    uint32_t bytes, made;
};

static int fail(unsigned seed, const char *what) {
    fprintf(stderr, "seed %u: %s\n", seed, what);
    return 1;
}

int main(int argc, char **argv) {
    const unsigned first = argc > 1 ? unsigned(atoi(argv[1])) : 1, last = argc > 2 ? unsigned(atoi(argv[2])) : first + 40;
    constexpr uint32_t SIZE = 1 << 20;
    alignas(256) static uint8_t memory[SIZE];
    static uint8_t taken[SIZE / 16];
    for (unsigned seed = first; seed < last; seed++) {
        std::mt19937 any(seed);
        ChipStore store;
        store.open(memory, SIZE);
        std::vector<Piece> pieces;
        std::fill(std::begin(taken), std::end(taken), 0);
        uint32_t sum = 0;
        for (uint32_t step = 0; step < 20000; step++) {
            const bool fill = (step / 2000) & 1 ? sum < SIZE / 2 : sum < SIZE * 9 / 10;
            if (fill && any() % 4) {
                const uint32_t bytes = any() % 16 == 0 ? 1 + any() % 60000 : 1 + any() % 900, align = any() % 8 ? 16 : 64;
                uint8_t *p = static_cast<uint8_t *>(store.take(bytes, align));
                if (!p) {
                    continue;
                }
                const uint32_t lines = (bytes + 15) / 16, from = uint32_t(p - memory) / 16;
                if (p < memory || p + bytes > memory + SIZE || uint32_t(p - memory) % align) {
                    return fail(seed, "a piece outside, or not aligned");
                }
                for (uint32_t i = 0; i < lines; i++) {
                    if (taken[from + i]++) {
                        return fail(seed, "a piece over another");
                    }
                }
                pieces.push_back({p, bytes, step});
                sum += lines * 16;
            } else if (!pieces.empty()) {
                const size_t which = any() % 3 ? any() % (1 + pieces.size() / 4) : any() % pieces.size();
                const Piece p = pieces[which];
                pieces.erase(pieces.begin() + long(which));
                for (uint32_t i = 0; i < (p.bytes + 15) / 16; i++) {
                    taken[(p.at - memory) / 16 + i]--;
                }
                store.give(p.at, p.bytes);
                sum -= (p.bytes + 15) / 16 * 16;
            }
            if (store.used != sum || store.left_in_gaps() != SIZE - sum) {
                return fail(seed, "what is used and what is left are not the whole");
            }
        }
        for (const Piece &p : pieces) {
            store.give(p.at, p.bytes);
        }
        if (store.used != 0 || store.left_in_gaps() != SIZE || store.gaps() > 1 || !store.take(SIZE - 1024, 16)) {
            // (one gap, or two when the one being given out was used up to its end)
            return fail(seed, "all given back is not one gap");
        }
    }
    printf("chip_store_test: seeds %u to %u\n", first, last - 1);
    return 0;
}
