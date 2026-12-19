// Mutation fuzz: random byte flips / truncations on sample files must never crash (run under ASan/UBSan).
#include "../src/prefetch.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>
#include <cstring>

int main(int argc, char** argv) {
    int iters = atoi(argv[1]);
    std::mt19937 rng(getenv("SEED") ? atoi(getenv("SEED")) : 1234); // SEED=n gives a different run
    long parsed = 0;
    for (int a = 2; a < argc; a++) {
        std::ifstream f(argv[a], std::ios::binary);
        std::vector<uint8_t> orig((std::istreambuf_iterator<char>(f)), {});
        // Also fuzz the decompressed image so the parser itself sees damage, not just the decoder.
        std::vector<uint8_t> plain; std::string err;
        pf::Unwrap(orig, plain, err);
        for (auto* base : {&orig, &plain}) {
            if (base->empty()) continue;
            for (int i = 0; i < iters; i++) {
                std::vector<uint8_t> b = *base;
                int muts = 1 + rng() % 8;
                for (int m = 0; m < muts; m++) {
                    size_t pos = rng() % b.size();
                    switch (rng() % 4) {
                        case 0: b[pos] = uint8_t(rng()); break;
                        case 1: b[pos] ^= uint8_t(1 << (rng() % 8)); break;
                        case 2: b.resize(pos + 1); break;
                        case 3: if (pos + 4 <= b.size()) { uint32_t v = rng(); memcpy(&b[pos], &v, 4); } break;
                    }
                    if (b.empty()) break;
                }
                pf::PrefetchFile p;
                if (pf::Parse(b, p, err)) parsed++;
            }
        }
    }
    printf("fuzz done, parsed ok: %ld\n", parsed);
}
