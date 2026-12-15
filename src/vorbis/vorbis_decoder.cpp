// vorbis_decoder.cpp - Clean-room Xiph Vorbis I specification-compliant decoder
// Part of audio-io
// Implements Vorbis I spec: ID/Comment/Setup headers, Huffman + VQ codebooks,
// Floor 0 & Floor 1, Residue 0/1/2, square-polar channel coupling, O(N log N)
// IMDCT, Vorbis windowing, overlap-add, and standard speaker channel mapping.

#include "audio_io/vorbis.h"
#include "audio_io/ogg.h"
#include "io/file_reader.h"
#include "vorbis/vorbis_mdct.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>

namespace audio_io::vorbis {
namespace {

// Normative Floor 1 inverse dB lookup table (Vorbis I Spec section 7.2.4)
constexpr std::array<float, 256> kFloor1FromDbLookup = {
    1.0649863e-07f, 1.1341951e-07f, 1.2079015e-07f, 1.2863978e-07f,
    1.3699951e-07f, 1.4590251e-07f, 1.5538408e-07f, 1.6548181e-07f,
    1.7623575e-07f, 1.8768855e-07f, 1.9988561e-07f, 2.1287530e-07f,
    2.2670913e-07f, 2.4144197e-07f, 2.5713223e-07f, 2.7384213e-07f,
    2.9163793e-07f, 3.1059021e-07f, 3.3077411e-07f, 3.5226968e-07f,
    3.7516214e-07f, 3.9954229e-07f, 4.2550680e-07f, 4.5315863e-07f,
    4.8260743e-07f, 5.1396998e-07f, 5.4737065e-07f, 5.8294187e-07f,
    6.2082472e-07f, 6.6116941e-07f, 7.0413592e-07f, 7.4989464e-07f,
    7.9862701e-07f, 8.5052630e-07f, 9.0579828e-07f, 9.6466216e-07f,
    1.0273513e-06f, 1.0941144e-06f, 1.1652161e-06f, 1.2409384e-06f,
    1.3215816e-06f, 1.4074654e-06f, 1.4989305e-06f, 1.5963394e-06f,
    1.7000785e-06f, 1.8105592e-06f, 1.9282195e-06f, 2.0535261e-06f,
    2.1869758e-06f, 2.3290978e-06f, 2.4804557e-06f, 2.6416497e-06f,
    2.8133190e-06f, 2.9961443e-06f, 3.1908506e-06f, 3.3982101e-06f,
    3.6190449e-06f, 3.8542308e-06f, 4.1047004e-06f, 4.3714470e-06f,
    4.6555282e-06f, 4.9580707e-06f, 5.2802740e-06f, 5.6234160e-06f,
    5.9888572e-06f, 6.3780469e-06f, 6.7925283e-06f, 7.2339451e-06f,
    7.7040476e-06f, 8.2047000e-06f, 8.7378876e-06f, 9.3057248e-06f,
    9.9104632e-06f, 1.0554501e-05f, 1.1240392e-05f, 1.1970856e-05f,
    1.2748789e-05f, 1.3577278e-05f, 1.4459606e-05f, 1.5399272e-05f,
    1.6400004e-05f, 1.7465768e-05f, 1.8600792e-05f, 1.9809576e-05f,
    2.1096914e-05f, 2.2467911e-05f, 2.3928002e-05f, 2.5482978e-05f,
    2.7139006e-05f, 2.8902651e-05f, 3.0780908e-05f, 3.2781225e-05f,
    3.4911534e-05f, 3.7180282e-05f, 3.9596466e-05f, 4.2169667e-05f,
    4.4910090e-05f, 4.7828601e-05f, 5.0936773e-05f, 5.4246931e-05f,
    5.7772202e-05f, 6.1526565e-05f, 6.5524908e-05f, 6.9783085e-05f,
    7.4317983e-05f, 7.9147585e-05f, 8.4291040e-05f, 8.9768747e-05f,
    9.5602426e-05f, 1.0181521e-04f, 1.0843174e-04f, 1.1547824e-04f,
    1.2298267e-04f, 1.3097477e-04f, 1.3948625e-04f, 1.4855085e-04f,
    1.5820453e-04f, 1.6848555e-04f, 1.7943469e-04f, 1.9109536e-04f,
    2.0351382e-04f, 2.1673929e-04f, 2.3082423e-04f, 2.4582449e-04f,
    2.6179955e-04f, 2.7881276e-04f, 2.9693158e-04f, 3.1622787e-04f,
    3.3677814e-04f, 3.5866388e-04f, 3.8197188e-04f, 4.0679456e-04f,
    4.3323036e-04f, 4.6138411e-04f, 4.9136745e-04f, 5.2329927e-04f,
    5.5730621e-04f, 5.9352311e-04f, 6.3209358e-04f, 6.7317058e-04f,
    7.1691700e-04f, 7.6350630e-04f, 8.1312324e-04f, 8.6596457e-04f,
    9.2223983e-04f, 9.8217216e-04f, 1.0459992e-03f, 1.1139742e-03f,
    1.1863665e-03f, 1.2634633e-03f, 1.3455702e-03f, 1.4330129e-03f,
    1.5261382e-03f, 1.6253153e-03f, 1.7309374e-03f, 1.8434235e-03f,
    1.9632195e-03f, 2.0908006e-03f, 2.2266726e-03f, 2.3713743e-03f,
    2.5254795e-03f, 2.6895994e-03f, 2.8643847e-03f, 3.0505286e-03f,
    3.2487691e-03f, 3.4598925e-03f, 3.6847358e-03f, 3.9241906e-03f,
    4.1792066e-03f, 4.4507950e-03f, 4.7400328e-03f, 5.0480668e-03f,
    5.3761186e-03f, 5.7254891e-03f, 6.0975636e-03f, 6.4938176e-03f,
    6.9158225e-03f, 7.3652516e-03f, 7.8438871e-03f, 8.3536271e-03f,
    8.8964928e-03f, 9.4746370e-03f, 1.0090352e-02f, 1.0746080e-02f,
    1.1444421e-02f, 1.2188144e-02f, 1.2980198e-02f, 1.3823725e-02f,
    1.4722068e-02f, 1.5678791e-02f, 1.6697687e-02f, 1.7782797e-02f,
    1.8938423e-02f, 2.0169149e-02f, 2.1479854e-02f, 2.2875735e-02f,
    2.4362330e-02f, 2.5945531e-02f, 2.7631618e-02f, 2.9427276e-02f,
    3.1339626e-02f, 3.3376252e-02f, 3.5545228e-02f, 3.7855157e-02f,
    4.0315199e-02f, 4.2935108e-02f, 4.5725273e-02f, 4.8696758e-02f,
    5.1861348e-02f, 5.5231591e-02f, 5.8820850e-02f, 6.2643361e-02f,
    6.6714279e-02f, 7.1049749e-02f, 7.5666962e-02f, 8.0584227e-02f,
    8.5821044e-02f, 9.1398179e-02f, 9.7337747e-02f, 1.0366330e-01f,
    1.1039993e-01f, 1.1757434e-01f, 1.2521498e-01f, 1.3335215e-01f,
    1.4201813e-01f, 1.5124727e-01f, 1.6107617e-01f, 1.7154380e-01f,
    1.8269168e-01f, 1.9456402e-01f, 2.0720788e-01f, 2.2067342e-01f,
    2.3501402e-01f, 2.5028656e-01f, 2.6655159e-01f, 2.8387361e-01f,
    3.0232132e-01f, 3.2196786e-01f, 3.4289114e-01f, 3.6517414e-01f,
    3.8890521e-01f, 4.1417847e-01f, 4.4109412e-01f, 4.6975890e-01f,
    5.0028648e-01f, 5.3279791e-01f, 5.6742212e-01f, 6.0429640e-01f,
    6.4356699e-01f, 6.8538959e-01f, 7.2993007e-01f, 7.7736504e-01f,
    8.2788260e-01f, 8.8168307e-01f, 9.3897980e-01f, 1.0000000e+00f
};

// LSB-first bit reader (Vorbis I Spec section 2.1)
class LsbBitReader {
public:
    LsbBitReader(const uint8_t* data, size_t size) noexcept
        : data_(data), size_(size) {}

    bool eof() const noexcept { return eof_; }

    uint64_t remainingBits() const noexcept {
        if (bytePos_ >= size_) return 0;
        return static_cast<uint64_t>(size_ - bytePos_) * 8u - bitPos_;
    }

    uint32_t readBits(int count) noexcept {
        if (count <= 0) return 0;
        if (count > 32) { eof_ = true; return 0; }
        uint32_t result = 0;
        int shift = 0;
        while (count > 0) {
            if (bytePos_ >= size_) {
                eof_ = true;
                return result;
            }
            const int avail = 8 - bitPos_;
            const int take = count < avail ? count : avail;
            const uint32_t mask = (1u << take) - 1u;
            const uint32_t bits = (static_cast<uint32_t>(data_[bytePos_]) >> bitPos_) & mask;
            result |= bits << shift;
            bitPos_ += take;
            if (bitPos_ == 8) {
                bitPos_ = 0;
                ++bytePos_;
            }
            shift += take;
            count -= take;
        }
        return result;
    }

    int readBit() noexcept {
        if (bytePos_ >= size_) {
            eof_ = true;
            return -1;
        }
        const int bit = (data_[bytePos_] >> bitPos_) & 1;
        if (++bitPos_ == 8) {
            bitPos_ = 0;
            ++bytePos_;
        }
        return bit;
    }

    uint32_t peekBits(int count) const noexcept {
        if (count <= 0 || count > 32) return 0;
        size_t bp = bytePos_;
        int bitp = bitPos_;
        uint32_t result = 0;
        int shift = 0;
        while (count > 0 && bp < size_) {
            const int avail = 8 - bitp;
            const int take = count < avail ? count : avail;
            const uint32_t mask = (1u << take) - 1u;
            result |= ((static_cast<uint32_t>(data_[bp]) >> bitp) & mask) << shift;
            bitp += take;
            if (bitp == 8) { bitp = 0; ++bp; }
            shift += take;
            count -= take;
        }
        return result;
    }

    void skipBits(int count) noexcept {
        while (count > 0 && bytePos_ < size_) {
            const int avail = 8 - bitPos_;
            const int take = count < avail ? count : avail;
            bitPos_ += take;
            if (bitPos_ == 8) { bitPos_ = 0; ++bytePos_; }
            count -= take;
        }
        if (count > 0) eof_ = true;
    }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t bytePos_ = 0;
    int bitPos_ = 0;
    bool eof_ = false;
};

int ilog(int32_t x) noexcept {
    if (x <= 0) return 0;
    int r = 0;
    while (x > 0) { ++r; x >>= 1; }
    return r;
}

float float32Unpack(uint32_t x) noexcept {
    const double mantissa = static_cast<double>(x & 0x1FFFFFu);
    const bool sign = (x & 0x80000000u) != 0;
    const int exponent = static_cast<int>((x & 0x7FE00000u) >> 21);
    const double val = sign ? -mantissa : mantissa;
    return static_cast<float>(std::ldexp(val, exponent - 788));
}

uint32_t lookup1Values(uint32_t entries, uint32_t dimensions) noexcept {
    if (dimensions == 0) return 0;
    uint32_t r = static_cast<uint32_t>(
        std::floor(std::pow(static_cast<double>(entries), 1.0 / static_cast<double>(dimensions))));
    auto powCheck = [&](uint32_t base) -> bool {
        uint64_t acc = 1;
        for (uint32_t i = 0; i < dimensions; ++i) {
            if (acc > entries / (base > 0 ? base : 1)) return false;
            acc *= base;
        }
        return acc <= entries;
    };
    while (powCheck(r + 1)) ++r;
    while (r > 0 && !powCheck(r)) --r;
    return r;
}

// Huffman binary trie + 10-bit fast O(1) LUT
struct HuffNode {
    int32_t child[2] = {-1, -1};
    int32_t symbol = -1;
    bool full = false;
};

struct HuffLutEntry {
    int32_t symbol = -1;
    uint8_t bits = 0;
};

struct Codebook {
    uint32_t dimensions = 0;
    uint32_t entries = 0;
    uint8_t lookupType = 0;
    float minValue = 0.0f;
    float deltaValue = 0.0f;
    bool sequenceP = false;
    uint32_t lookupValues = 0;
    std::vector<uint16_t> multiplicands;
    bool precomputedVq = false;
    std::vector<float> vqTable; // dense entries * dimensions when small

    std::vector<HuffNode> tree;
    static constexpr int kLutBits = 10;
    static constexpr size_t kLutSize = size_t{1} << kLutBits;
    std::array<HuffLutEntry, kLutSize> lut{};
    bool singleSymbol = false;
    int32_t singleSymbolVal = -1;
    int singleSymbolBits = 0;

    bool buildTree(const std::vector<uint8_t>& lengths) {
        tree.clear();
        tree.push_back(HuffNode{}); // root = 0
        lut.fill(HuffLutEntry{-1, 0});

        uint32_t usedCount = 0;
        int32_t lastUsedSym = -1;
        uint8_t lastUsedLen = 0;
        for (uint32_t i = 0; i < lengths.size(); ++i) {
            if (lengths[i] > 0) {
                ++usedCount;
                lastUsedSym = static_cast<int32_t>(i);
                lastUsedLen = lengths[i];
            }
        }
        if (usedCount == 0) {
            return true; // Unused codebook is allowed by Vorbis spec
        }
        if (usedCount == 1 && lastUsedLen == 1) {
            singleSymbol = true;
            singleSymbolVal = lastUsedSym;
            singleSymbolBits = 1;
            return true;
        }

        // Normative Vorbis I §3.2.1 canonical codeword assignment (marker[1..32])
        std::array<uint32_t, 33> marker{};
        for (uint32_t sym = 0; sym < lengths.size(); ++sym) {
            const uint8_t len = lengths[sym];
            if (len == 0) continue;
            if (len > 32) return false;

            const uint32_t codeword = marker[len];
            if (len < 32 && (codeword >> len) != 0) {
                return false; // Overspecified tree
            }

            // Update marker array for next codewords (normative Vorbis I §3.2.1)
            uint32_t entry = codeword;
            for (int j = len; j > 0; --j) {
                if (marker[j] & 1u) {
                    if (j == 1) {
                        ++marker[1];
                    } else {
                        marker[j] = marker[j - 1] << 1;
                    }
                    break;
                }
                ++marker[j];
            }
            for (int j = len + 1; j <= 32; ++j) {
                if ((marker[j] >> 1) == entry) {
                    entry = marker[j];
                    marker[j] = marker[j - 1] << 1;
                } else {
                    break;
                }
            }

            // Insert symbol into binary trie using bitstream bit order
            // (MSB of `codeword` is read first from Vorbis LSB bitstream -> bit `len - 1 - d`).
            int32_t node = 0;
            uint32_t lsbCode = 0;
            for (uint8_t d = 0; d < len; ++d) {
                const int bit = static_cast<int>((codeword >> (len - 1 - d)) & 1u);
                if (bit) lsbCode |= (uint32_t{1} << d);
                int32_t next = tree[static_cast<size_t>(node)].child[bit];
                if (next == -1) {
                    next = static_cast<int32_t>(tree.size());
                    tree[static_cast<size_t>(node)].child[bit] = next;
                    tree.push_back(HuffNode{});
                }
                node = next;
            }
            if (tree[static_cast<size_t>(node)].symbol != -1 ||
                tree[static_cast<size_t>(node)].child[0] != -1 ||
                tree[static_cast<size_t>(node)].child[1] != -1) {
                return false;
            }
            tree[static_cast<size_t>(node)].symbol = static_cast<int32_t>(sym);

            // Populate fast 10-bit LSB LUT
            if (len <= kLutBits) {
                const uint32_t step = uint32_t{1} << len;
                for (uint32_t idx = lsbCode; idx < kLutSize; idx += step) {
                    lut[idx] = HuffLutEntry{static_cast<int32_t>(sym), len};
                }
            }
        }
        return true;
    }

    int32_t decodeScalar(LsbBitReader& br) const noexcept {
        if (singleSymbol) {
            const int b = br.readBit();
            return b < 0 ? -1 : singleSymbolVal;
        }
        if (tree.empty()) return -1;
        const uint64_t rem = br.remainingBits();
        if (rem == 0) {
            (void)br.readBit(); // sets eof
            return -1;
        }
        const uint32_t peek = br.peekBits(kLutBits);
        const HuffLutEntry e = lut[peek];
        if (e.bits > 0 && static_cast<uint64_t>(e.bits) <= rem) {
            br.skipBits(e.bits);
            return e.symbol;
        }
        int32_t node = 0;
        while (node >= 0) {
            if (tree[static_cast<size_t>(node)].symbol >= 0) {
                return tree[static_cast<size_t>(node)].symbol;
            }
            const int bit = br.readBit();
            if (bit < 0) return -1;
            node = tree[static_cast<size_t>(node)].child[bit];
        }
        return -1;
    }

    void unpackVector(uint32_t entry, float* out) const noexcept {
        if (precomputedVq) {
            std::memcpy(out, vqTable.data() + static_cast<size_t>(entry) * dimensions,
                        dimensions * sizeof(float));
            return;
        }
        float last = 0.0f;
        if (lookupType == 1) {
            uint32_t indexDivisor = 1;
            for (uint32_t j = 0; j < dimensions; ++j) {
                const uint32_t off = (entry / indexDivisor) % lookupValues;
                const float val = static_cast<float>(multiplicands[off]) * deltaValue + minValue + last;
                out[j] = val;
                if (sequenceP) last = val;
                indexDivisor *= lookupValues;
            }
        } else if (lookupType == 2) {
            size_t off = static_cast<size_t>(entry) * dimensions;
            for (uint32_t j = 0; j < dimensions; ++j) {
                const float val = static_cast<float>(multiplicands[off + j]) * deltaValue + minValue + last;
                out[j] = val;
                if (sequenceP) last = val;
            }
        }
    }
};

struct Floor0Config {
    uint8_t order = 0;
    uint16_t rate = 0;
    uint16_t barkMapSize = 0;
    uint8_t amplitudeBits = 0;
    uint8_t amplitudeOffset = 0;
    std::vector<uint8_t> bookList;
};

struct Floor1Config {
    uint8_t partitions = 0;
    std::array<uint8_t, 32> partitionClassList{};
    std::array<uint8_t, 16> classDimensions{};
    std::array<uint8_t, 16> classSubclasses{};
    std::array<uint8_t, 16> classMasterbooks{};
    std::array<std::array<int16_t, 8>, 16> subclassBooks{};
    uint8_t multiplier = 1;
    uint8_t rangeBits = 0;
    std::vector<uint16_t> xList;
    std::vector<uint16_t> sortedOrder; // indices into xList sorted ascending
    std::vector<uint16_t> lowNeighbor;
    std::vector<uint16_t> highNeighbor;
};

struct FloorConfig {
    uint16_t type = 0;
    Floor0Config f0;
    Floor1Config f1;
};

struct ResidueConfig {
    uint16_t type = 0;
    uint32_t begin = 0;
    uint32_t end = 0;
    uint32_t partitionSize = 0;
    uint8_t classifications = 0;
    uint8_t classbook = 0;
    std::array<uint8_t, 64> cascade{};
    std::array<std::array<int16_t, 8>, 64> books{};
};

struct MappingConfig {
    uint8_t submaps = 1;
    std::vector<uint8_t> couplingMag;
    std::vector<uint8_t> couplingAng;
    std::vector<uint8_t> mux;
    std::vector<uint8_t> submapFloor;
    std::vector<uint8_t> submapResidue;
};

struct ModeConfig {
    bool blockFlag = false;
    uint8_t mapping = 0;
};

// Floor 1 helper functions (Vorbis I Spec section 7.2.4)
int32_t renderPoint(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x) noexcept {
    const int32_t dy = y1 - y0;
    const int32_t adx = x1 - x0;
    const int32_t ady = dy < 0 ? -dy : dy;
    const int32_t err = ady * (x - x0);
    const int32_t off = adx > 0 ? (err / adx) : 0;
    return dy < 0 ? (y0 - off) : (y0 + off);
}

void renderLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, float* out, int32_t n) noexcept {
    const int32_t dy = y1 - y0;
    const int32_t adx = x1 - x0;
    const int32_t ady = dy < 0 ? -dy : dy;
    if (adx <= 0) return;
    const int32_t base = dy / adx;
    const int32_t sy = dy < 0 ? (base - 1) : (base + 1);
    const int32_t adyRem = ady - (base < 0 ? -base : base) * adx;
    int32_t err = 0;
    int32_t y = y0;
    if (x0 >= 0 && x0 < n) {
        out[x0] = kFloor1FromDbLookup[static_cast<size_t>(std::clamp(y, 0, 255))];
    }
    const int32_t limit = x1 < n ? x1 : n;
    for (int32_t x = x0 + 1; x < limit; ++x) {
        err += adyRem;
        if (err >= adx) {
            err -= adx;
            y += sy;
        } else {
            y += base;
        }
        if (x >= 0) {
            out[x] = kFloor1FromDbLookup[static_cast<size_t>(std::clamp(y, 0, 255))];
        }
    }
}

double bark(double f) noexcept {
    return 13.1 * std::atan(0.00074 * f) + 2.24 * std::atan(1.85e-8 * f * f) + 1.0e-4 * f;
}

uint32_t standardChannelMask(int channels) noexcept {
    switch (channels) {
        case 1: return 0x00000004u; // FC
        case 2: return 0x00000003u; // FL | FR
        case 3: return 0x00000007u; // FL | FR | FC
        case 4: return 0x00000033u; // FL | FR | BL | BR
        case 5: return 0x00000037u; // FL | FR | FC | BL | BR
        case 6: return 0x0000003Fu; // 5.1
        case 7: return 0x0000070Fu; // 6.1
        case 8: return 0x0000063Fu; // 7.1
        default: return 0u;
    }
}

// Maps output standard channel index `outCh` -> Vorbis internal channel index.
int vorbisChannelIndexForStandard(int totalChannels, int outCh) noexcept {
    static constexpr int kMap3[3] = {0, 2, 1};
    static constexpr int kMap5[5] = {0, 2, 1, 3, 4};
    static constexpr int kMap6[6] = {0, 2, 1, 5, 3, 4};
    static constexpr int kMap7[7] = {0, 2, 1, 6, 5, 3, 4};
    static constexpr int kMap8[8] = {0, 2, 1, 7, 5, 6, 3, 4};
    switch (totalChannels) {
        case 3: return kMap3[outCh];
        case 5: return kMap5[outCh];
        case 6: return kMap6[outCh];
        case 7: return kMap7[outCh];
        case 8: return kMap8[outCh];
        default: return outCh;
    }
}

} // namespace

struct VorbisPacketDecoder::Impl {
    int headerStage = 0; // 0 = need ID, 1 = need Comment, 2 = need Setup, 3 = ready
    AudioFormat format{};
    AudioMetadata metadata{};

    size_t blockSize0 = 0;
    size_t blockSize1 = 0;
    detail::VorbisMdctPlan mdct0;
    detail::VorbisMdctPlan mdct1;

    std::vector<Codebook> codebooks;
    std::vector<FloorConfig> floors;
    std::vector<ResidueConfig> residues;
    std::vector<MappingConfig> mappings;
    std::vector<ModeConfig> modes;

    // Overlap-add synthesis state
    bool hasPreviousBlock = false;
    size_t prevBlockSize = 0;
    std::vector<std::vector<float>> prevRightHalf; // [channels][blockSize1 / 2]

    // Scratch buffers (reused across packets to avoid per-frame heap churn)
    std::vector<std::vector<float>> floorBufs;
    std::vector<std::vector<float>> spectrumBufs;
    std::vector<float> imdctOut;
    std::vector<float> fftRe;
    std::vector<float> fftIm;

    Expected<bool, AudioError> parseIdentification(std::span<const uint8_t> pkt) {
        if (pkt.size() != 30 || pkt[0] != 0x01 || std::memcmp(pkt.data() + 1, "vorbis", 6) != 0) {
            return makeUnexpected(AudioError{"Invalid Vorbis identification header", 0});
        }
        LsbBitReader br(pkt.data() + 7, pkt.size() - 7);
        const uint32_t version = br.readBits(32);
        const uint32_t channels = br.readBits(8);
        const uint32_t sampleRate = br.readBits(32);
        (void)br.readBits(32); // bitrate_maximum
        const int32_t bitrateNominal = static_cast<int32_t>(br.readBits(32));
        (void)br.readBits(32); // bitrate_minimum
        const uint32_t bs0Exp = br.readBits(4);
        const uint32_t bs1Exp = br.readBits(4);
        const uint32_t framing = br.readBits(1);

        if (version != 0 || channels == 0 || channels > 16 || sampleRate == 0 ||
            bs0Exp < 6 || bs0Exp > 13 || bs1Exp < 6 || bs1Exp > 13 ||
            bs0Exp > bs1Exp || framing != 1) {
            return makeUnexpected(AudioError{"Unsupported or invalid Vorbis stream parameters", 0});
        }

        blockSize0 = size_t{1} << bs0Exp;
        blockSize1 = size_t{1} << bs1Exp;
        mdct0.init(blockSize0);
        mdct1.init(blockSize1);

        format = AudioFormat{};
        format.sampleRateHz = static_cast<int>(sampleRate);
        format.channelCount = static_cast<int>(channels);
        format.sampleFormat = SampleFormat::Float32;
        format.fileFormat = FileFormat::OggVorbis;
        format.containerFormat = ContainerFormat::Ogg;
        format.codecId = CodecId::Vorbis;
        format.bitDepth = 32;
        format.bitrateKbps = bitrateNominal > 0 ? bitrateNominal / 1000 : 0;
        format.isVbr = true;
        format.channelMask = standardChannelMask(static_cast<int>(channels));

        headerStage = 1;
        return true;
    }

    Expected<bool, AudioError> parseComment(std::span<const uint8_t> pkt) {
        auto parsed = ogg::parseVorbisCommentPacket(pkt, ogg::VorbisCommentFraming::Vorbis);
        if (!parsed) return makeUnexpected(parsed.error());
        metadata = std::move(parsed->metadata);
        headerStage = 2;
        return true;
    }

    Expected<bool, AudioError> parseSetup(std::span<const uint8_t> pkt) {
        if (pkt.size() < 8 || pkt[0] != 0x05 || std::memcmp(pkt.data() + 1, "vorbis", 6) != 0) {
            return makeUnexpected(AudioError{"Invalid Vorbis setup header", 0});
        }
        LsbBitReader br(pkt.data() + 7, pkt.size() - 7);

        // 1. Codebooks
        const uint32_t cbCount = br.readBits(8) + 1;
        codebooks.clear();
        codebooks.resize(cbCount);
        for (uint32_t i = 0; i < cbCount; ++i) {
            Codebook& cb = codebooks[i];
            if (br.readBits(24) != 0x564342u) {
                return makeUnexpected(AudioError{"Invalid Vorbis codebook sync pattern", 0});
            }
            cb.dimensions = br.readBits(16);
            cb.entries = br.readBits(24);
            if (br.eof() || cb.entries > 1u << 20) {
                return makeUnexpected(AudioError{"Vorbis codebook size out of range", 0});
            }

            std::vector<uint8_t> lengths(cb.entries, 0);
            const uint32_t ordered = br.readBits(1);
            if (!ordered) {
                const uint32_t sparse = br.readBits(1);
                for (uint32_t e = 0; e < cb.entries; ++e) {
                    if (sparse) {
                        if (br.readBits(1)) {
                            lengths[e] = static_cast<uint8_t>(br.readBits(5) + 1);
                        }
                    } else {
                        lengths[e] = static_cast<uint8_t>(br.readBits(5) + 1);
                    }
                }
            } else {
                uint32_t curEntry = 0;
                uint32_t curLen = br.readBits(5) + 1;
                while (curEntry < cb.entries) {
                    const int bits = ilog(static_cast<int32_t>(cb.entries - curEntry));
                    const uint32_t num = br.readBits(bits);
                    if (br.eof() || curEntry + num > cb.entries || curLen > 32) {
                        return makeUnexpected(AudioError{"Malformed ordered Vorbis codebook", 0});
                    }
                    for (uint32_t k = 0; k < num; ++k) {
                        lengths[curEntry++] = static_cast<uint8_t>(curLen);
                    }
                    ++curLen;
                }
            }

            if (br.eof() || !cb.buildTree(lengths)) {
                return makeUnexpected(AudioError{"Failed to build Vorbis Huffman codebook", 0});
            }

            cb.lookupType = static_cast<uint8_t>(br.readBits(4));
            if (cb.lookupType > 2) {
                return makeUnexpected(AudioError{"Unsupported Vorbis codebook lookup type", 0});
            }
            if (cb.lookupType == 1 || cb.lookupType == 2) {
                cb.minValue = float32Unpack(br.readBits(32));
                cb.deltaValue = float32Unpack(br.readBits(32));
                const int valBits = static_cast<int>(br.readBits(4) + 1);
                cb.sequenceP = br.readBits(1) != 0;
                cb.lookupValues = (cb.lookupType == 1)
                    ? lookup1Values(cb.entries, cb.dimensions)
                    : cb.entries * cb.dimensions;
                if (cb.lookupValues > 1u << 22) {
                    return makeUnexpected(AudioError{"Vorbis VQ table exceeds safety limit", 0});
                }
                cb.multiplicands.resize(cb.lookupValues);
                for (uint32_t k = 0; k < cb.lookupValues; ++k) {
                    cb.multiplicands[k] = static_cast<uint16_t>(br.readBits(valBits));
                }
                if (br.eof()) {
                    return makeUnexpected(AudioError{"Truncated Vorbis VQ multiplicands", 0});
                }
                // Precompute dense VQ vectors for hot codebooks (<= 256K floats = 1 MB)
                const uint64_t totalFloats = static_cast<uint64_t>(cb.entries) * cb.dimensions;
                if (cb.dimensions > 0 && totalFloats <= 262144u) {
                    cb.vqTable.resize(static_cast<size_t>(totalFloats));
                    for (uint32_t e = 0; e < cb.entries; ++e) {
                        cb.unpackVector(e, cb.vqTable.data() + static_cast<size_t>(e) * cb.dimensions);
                    }
                    cb.precomputedVq = true;
                }
            }
        }

        // 2. Time domain transforms (placeholder zeros)
        const uint32_t timeCount = br.readBits(6) + 1;
        for (uint32_t i = 0; i < timeCount; ++i) {
            if (br.readBits(16) != 0) {
                return makeUnexpected(AudioError{"Invalid Vorbis time domain transform", 0});
            }
        }

        // 3. Floors
        const uint32_t floorCount = br.readBits(6) + 1;
        floors.clear();
        floors.resize(floorCount);
        for (uint32_t i = 0; i < floorCount; ++i) {
            FloorConfig& fl = floors[i];
            fl.type = static_cast<uint16_t>(br.readBits(16));
            if (fl.type == 0) {
                fl.f0.order = static_cast<uint8_t>(br.readBits(8));
                fl.f0.rate = static_cast<uint16_t>(br.readBits(16));
                fl.f0.barkMapSize = static_cast<uint16_t>(br.readBits(16));
                fl.f0.amplitudeBits = static_cast<uint8_t>(br.readBits(6));
                fl.f0.amplitudeOffset = static_cast<uint8_t>(br.readBits(8));
                const uint32_t nBooks = br.readBits(4) + 1;
                fl.f0.bookList.resize(nBooks);
                for (uint32_t b = 0; b < nBooks; ++b) {
                    const uint32_t bk = br.readBits(8);
                    if (bk >= cbCount) {
                        return makeUnexpected(AudioError{"Vorbis Floor0 codebook index out of range", 0});
                    }
                    fl.f0.bookList[b] = static_cast<uint8_t>(bk);
                }
            } else if (fl.type == 1) {
                Floor1Config& f1 = fl.f1;
                f1.partitions = static_cast<uint8_t>(br.readBits(5));
                int maxClass = -1;
                for (uint8_t p = 0; p < f1.partitions; ++p) {
                    f1.partitionClassList[p] = static_cast<uint8_t>(br.readBits(4));
                    if (f1.partitionClassList[p] > maxClass) maxClass = f1.partitionClassList[p];
                }
                for (int c = 0; c <= maxClass; ++c) {
                    f1.classDimensions[c] = static_cast<uint8_t>(br.readBits(3) + 1);
                    f1.classSubclasses[c] = static_cast<uint8_t>(br.readBits(2));
                    if (f1.classSubclasses[c] > 0) {
                        const uint32_t mb = br.readBits(8);
                        if (mb >= cbCount) {
                            return makeUnexpected(AudioError{"Vorbis Floor1 masterbook out of range", 0});
                        }
                        f1.classMasterbooks[c] = static_cast<uint8_t>(mb);
                    }
                    const int subCount = 1 << f1.classSubclasses[c];
                    for (int s = 0; s < subCount; ++s) {
                        const int16_t sb = static_cast<int16_t>(static_cast<int32_t>(br.readBits(8)) - 1);
                        if (sb >= static_cast<int16_t>(cbCount)) {
                            return makeUnexpected(AudioError{"Vorbis Floor1 subclass book out of range", 0});
                        }
                        f1.subclassBooks[c][s] = sb;
                    }
                }
                f1.multiplier = static_cast<uint8_t>(br.readBits(2) + 1);
                f1.rangeBits = static_cast<uint8_t>(br.readBits(4));
                f1.xList.clear();
                f1.xList.push_back(0);
                f1.xList.push_back(static_cast<uint16_t>(1u << f1.rangeBits));
                for (uint8_t p = 0; p < f1.partitions; ++p) {
                    const uint8_t cls = f1.partitionClassList[p];
                    for (uint8_t j = 0; j < f1.classDimensions[cls]; ++j) {
                        if (f1.xList.size() >= 65) {
                            return makeUnexpected(AudioError{"Vorbis Floor1 exceeds 65 X values", 0});
                        }
                        f1.xList.push_back(static_cast<uint16_t>(br.readBits(f1.rangeBits)));
                    }
                }
                // Precompute sorted X indices & low/high neighbors
                const size_t values = f1.xList.size();
                f1.sortedOrder.resize(values);
                std::iota(f1.sortedOrder.begin(), f1.sortedOrder.end(), uint16_t{0});
                std::sort(f1.sortedOrder.begin(), f1.sortedOrder.end(),
                    [&](uint16_t a, uint16_t b) { return f1.xList[a] < f1.xList[b]; });
                // Reject duplicate X entries per Vorbis spec
                for (size_t k = 1; k < values; ++k) {
                    if (f1.xList[f1.sortedOrder[k]] == f1.xList[f1.sortedOrder[k - 1]]) {
                        return makeUnexpected(AudioError{"Duplicate X value in Vorbis Floor1", 0});
                    }
                }
                f1.lowNeighbor.resize(values, 0);
                f1.highNeighbor.resize(values, 0);
                for (size_t k = 2; k < values; ++k) {
                    int32_t bestLow = -1;
                    int32_t bestLowIdx = 0;
                    int32_t bestHigh = 0x7FFFFFFF;
                    int32_t bestHighIdx = 1;
                    const int32_t xk = f1.xList[k];
                    for (size_t j = 0; j < k; ++j) {
                        const int32_t xj = f1.xList[j];
                        if (xj < xk && xj > bestLow) { bestLow = xj; bestLowIdx = static_cast<int32_t>(j); }
                        if (xj > xk && xj < bestHigh) { bestHigh = xj; bestHighIdx = static_cast<int32_t>(j); }
                    }
                    f1.lowNeighbor[k] = static_cast<uint16_t>(bestLowIdx);
                    f1.highNeighbor[k] = static_cast<uint16_t>(bestHighIdx);
                }
            } else {
                return makeUnexpected(AudioError{"Unsupported Vorbis floor type", 0});
            }
        }

        // 4. Residues
        const uint32_t resCount = br.readBits(6) + 1;
        residues.clear();
        residues.resize(resCount);
        for (uint32_t i = 0; i < resCount; ++i) {
            ResidueConfig& r = residues[i];
            r.type = static_cast<uint16_t>(br.readBits(16));
            if (r.type > 2) {
                return makeUnexpected(AudioError{"Unsupported Vorbis residue type", 0});
            }
            r.begin = br.readBits(24);
            r.end = br.readBits(24);
            r.partitionSize = br.readBits(24) + 1;
            r.classifications = static_cast<uint8_t>(br.readBits(6) + 1);
            r.classbook = static_cast<uint8_t>(br.readBits(8));
            if (r.classbook >= cbCount) {
                return makeUnexpected(AudioError{"Vorbis residue classbook out of range", 0});
            }
            for (uint8_t c = 0; c < r.classifications; ++c) {
                const uint8_t low = static_cast<uint8_t>(br.readBits(3));
                const uint8_t high = br.readBits(1) ? static_cast<uint8_t>(br.readBits(5)) : 0;
                r.cascade[c] = static_cast<uint8_t>((high << 3) | low);
            }
            for (uint8_t c = 0; c < r.classifications; ++c) {
                for (int pass = 0; pass < 8; ++pass) {
                    if ((r.cascade[c] & (1u << pass)) != 0) {
                        const uint32_t bk = br.readBits(8);
                        if (bk >= cbCount) {
                            return makeUnexpected(AudioError{"Vorbis residue pass book out of range", 0});
                        }
                        r.books[c][pass] = static_cast<int16_t>(bk);
                    } else {
                        r.books[c][pass] = -1;
                    }
                }
            }
        }

        // 5. Mappings
        const uint32_t mapCount = br.readBits(6) + 1;
        mappings.clear();
        mappings.resize(mapCount);
        const int ch = format.channelCount;
        const int chBits = ilog(ch - 1);
        for (uint32_t i = 0; i < mapCount; ++i) {
            MappingConfig& m = mappings[i];
            if (br.readBits(16) != 0) {
                return makeUnexpected(AudioError{"Unsupported Vorbis mapping type", 0});
            }
            m.submaps = br.readBits(1) ? static_cast<uint8_t>(br.readBits(4) + 1) : 1;
            if (br.readBits(1)) {
                const uint32_t steps = br.readBits(8) + 1;
                m.couplingMag.resize(steps);
                m.couplingAng.resize(steps);
                for (uint32_t s = 0; s < steps; ++s) {
                    const uint32_t mag = br.readBits(chBits);
                    const uint32_t ang = br.readBits(chBits);
                    if (mag == ang || mag >= static_cast<uint32_t>(ch) || ang >= static_cast<uint32_t>(ch)) {
                        return makeUnexpected(AudioError{"Invalid Vorbis channel coupling pair", 0});
                    }
                    m.couplingMag[s] = static_cast<uint8_t>(mag);
                    m.couplingAng[s] = static_cast<uint8_t>(ang);
                }
            }
            if (br.readBits(2) != 0) {
                return makeUnexpected(AudioError{"Non-zero Vorbis mapping reserved bits", 0});
            }
            m.mux.assign(static_cast<size_t>(ch), 0);
            if (m.submaps > 1) {
                for (int c = 0; c < ch; ++c) {
                    m.mux[static_cast<size_t>(c)] = static_cast<uint8_t>(br.readBits(4));
                    if (m.mux[static_cast<size_t>(c)] >= m.submaps) {
                        return makeUnexpected(AudioError{"Vorbis mapping mux out of range", 0});
                    }
                }
            }
            m.submapFloor.resize(m.submaps);
            m.submapResidue.resize(m.submaps);
            for (uint8_t s = 0; s < m.submaps; ++s) {
                (void)br.readBits(8); // unused time config
                const uint32_t fl = br.readBits(8);
                const uint32_t rs = br.readBits(8);
                if (fl >= floorCount || rs >= resCount) {
                    return makeUnexpected(AudioError{"Vorbis submap floor/residue out of range", 0});
                }
                m.submapFloor[s] = static_cast<uint8_t>(fl);
                m.submapResidue[s] = static_cast<uint8_t>(rs);
            }
        }

        // 6. Modes
        const uint32_t modeCount = br.readBits(6) + 1;
        modes.clear();
        modes.resize(modeCount);
        for (uint32_t i = 0; i < modeCount; ++i) {
            modes[i].blockFlag = br.readBits(1) != 0;
            const uint32_t winType = br.readBits(16);
            const uint32_t txType = br.readBits(16);
            const uint32_t mapping = br.readBits(8);
            if (winType != 0 || txType != 0 || mapping >= mapCount) {
                return makeUnexpected(AudioError{"Invalid Vorbis mode configuration", 0});
            }
            modes[i].mapping = static_cast<uint8_t>(mapping);
        }

        if (br.readBits(1) != 1 || br.eof()) {
            return makeUnexpected(AudioError{"Invalid Vorbis setup framing bit", 0});
        }

        // Allocate reusable synthesis buffers
        prevRightHalf.assign(static_cast<size_t>(ch), std::vector<float>(blockSize1 / 2, 0.0f));
        floorBufs.assign(static_cast<size_t>(ch), std::vector<float>(blockSize1 / 2, 0.0f));
        spectrumBufs.assign(static_cast<size_t>(ch), std::vector<float>(blockSize1 / 2, 0.0f));
        imdctOut.resize(blockSize1, 0.0f);
        hasPreviousBlock = false;
        prevBlockSize = 0;

        headerStage = 3;
        return true;
    }

    bool decodeFloor(LsbBitReader& br, const FloorConfig& cfg, size_t n2, float* floorOut) {
        if (cfg.type == 1) {
            const Floor1Config& f1 = cfg.f1;
            const int nonzero = br.readBit();
            if (nonzero <= 0) return false;

            static constexpr int32_t kRanges[4] = {256, 128, 86, 64};
            const int32_t range = kRanges[f1.multiplier - 1];
            const int rangeBits = ilog(range - 1);

            std::array<int32_t, 65> y{};
            y[0] = static_cast<int32_t>(br.readBits(rangeBits));
            y[1] = static_cast<int32_t>(br.readBits(rangeBits));
            size_t offset = 2;

            for (uint8_t p = 0; p < f1.partitions; ++p) {
                const uint8_t cls = f1.partitionClassList[p];
                const uint8_t cdim = f1.classDimensions[cls];
                const uint8_t cbits = f1.classSubclasses[cls];
                const uint32_t csub = (1u << cbits) - 1u;
                uint32_t cval = 0;
                if (cbits > 0) {
                    const int32_t sym = codebooks[f1.classMasterbooks[cls]].decodeScalar(br);
                    if (sym < 0) return false;
                    cval = static_cast<uint32_t>(sym);
                }
                for (uint8_t j = 0; j < cdim; ++j) {
                    const int16_t book = f1.subclassBooks[cls][cval & csub];
                    cval >>= cbits;
                    if (book >= 0) {
                        const int32_t sym = codebooks[static_cast<size_t>(book)].decodeScalar(br);
                        if (sym < 0) return false;
                        y[offset + j] = sym;
                    } else {
                        y[offset + j] = 0;
                    }
                }
                offset += cdim;
            }
            if (br.eof()) return false;

            // Step 2: Amplitude value synthesis (Vorbis I Spec §7.2.3)
            const size_t values = f1.xList.size();
            std::array<bool, 65> step2Flag{};
            std::array<int32_t, 65> finalY{};
            step2Flag[0] = true;
            step2Flag[1] = true;
            finalY[0] = y[0];
            finalY[1] = y[1];

            for (size_t i = 2; i < values; ++i) {
                const uint16_t lowIdx = f1.lowNeighbor[i];
                const uint16_t highIdx = f1.highNeighbor[i];
                const int32_t predicted = renderPoint(
                    f1.xList[lowIdx], finalY[lowIdx],
                    f1.xList[highIdx], finalY[highIdx],
                    f1.xList[i]);
                const int32_t val = y[i];
                const int32_t highRoom = range - predicted;
                const int32_t lowRoom = predicted;
                const int32_t room = (highRoom < lowRoom ? highRoom : lowRoom) * 2;
                if (val != 0) {
                    step2Flag[lowIdx] = true;
                    step2Flag[highIdx] = true;
                    step2Flag[i] = true;
                    if (val >= room) {
                        finalY[i] = (highRoom > lowRoom)
                            ? (val - lowRoom + predicted)
                            : (predicted - val + highRoom - 1);
                    } else {
                        finalY[i] = (val & 1)
                            ? (predicted - ((val + 1) >> 1))
                            : (predicted + (val >> 1));
                    }
                } else {
                    step2Flag[i] = false;
                    finalY[i] = predicted;
                }
            }

            // Step 3: Curve synthesis (Vorbis I Spec §7.2.4)
            int32_t hx = 0;
            int32_t hy = finalY[0] * f1.multiplier;
            int32_t lx = 0;
            int32_t ly = hy;
            for (size_t k = 1; k < values; ++k) {
                const uint16_t idx = f1.sortedOrder[k];
                if (step2Flag[idx]) {
                    hx = f1.xList[idx];
                    hy = finalY[idx] * f1.multiplier;
                    renderLine(lx, ly, hx, hy, floorOut, static_cast<int32_t>(n2));
                    lx = hx;
                    ly = hy;
                }
            }
            if (hx < static_cast<int32_t>(n2)) {
                const float tailVal = kFloor1FromDbLookup[static_cast<size_t>(std::clamp(hy, 0, 255))];
                for (size_t i = static_cast<size_t>(hx); i < n2; ++i) {
                    floorOut[i] = tailVal;
                }
            }
            return true;
        }

        // Floor 0 (Vorbis I Spec §6.2)
        const Floor0Config& f0 = cfg.f0;
        const uint32_t amplitude = br.readBits(f0.amplitudeBits);
        if (amplitude == 0 || br.eof()) return false;

        const uint32_t bookIdx = br.readBits(ilog(static_cast<int32_t>(f0.bookList.size())));
        if (bookIdx >= f0.bookList.size() || br.eof()) return false;

        const Codebook& cb = codebooks[f0.bookList[bookIdx]];
        std::vector<float> coeffs;
        coeffs.reserve(f0.order + cb.dimensions);
        float last = 0.0f;
        std::vector<float> vec(cb.dimensions);
        while (coeffs.size() < f0.order) {
            const int32_t sym = cb.decodeScalar(br);
            if (sym < 0) return false;
            cb.unpackVector(static_cast<uint32_t>(sym), vec.data());
            for (float v : vec) coeffs.push_back(v + last);
            if (!coeffs.empty()) last = coeffs.back();
        }

        // Floor 0 LSP curve synthesis
        const double ampScale = (static_cast<double>(amplitude) * f0.amplitudeOffset) /
            (static_cast<double>((uint64_t{1} << f0.amplitudeBits) - 1) * 1.0);
        const double barkMax = bark(0.5 * static_cast<double>(f0.rate));
        const double barkScale = barkMax > 0.0 ? (static_cast<double>(f0.barkMapSize) / barkMax) : 0.0;

        for (size_t i = 0; i < n2; ++i) {
            const double freq = (0.5 * static_cast<double>(f0.rate) * static_cast<double>(i)) /
                                static_cast<double>(n2);
            int mapVal = static_cast<int>(std::floor(bark(freq) * barkScale));
            if (mapVal >= static_cast<int>(f0.barkMapSize)) mapVal = static_cast<int>(f0.barkMapSize) - 1;
            const double omega = detail::kPi * static_cast<double>(mapVal) /
                                 static_cast<double>(f0.barkMapSize);
            const double cosOmega = std::cos(omega);
            double p = 1.0;
            double q = 1.0;
            for (size_t j = 0; j + 1 < f0.order; j += 2) {
                const double c0 = std::cos(coeffs[j]);
                const double c1 = std::cos(coeffs[j + 1]);
                p *= 4.0 * (c1 - cosOmega) * (c1 - cosOmega);
                q *= 4.0 * (c0 - cosOmega) * (c0 - cosOmega);
            }
            if (f0.order & 1u) {
                const double cLast = std::cos(coeffs[f0.order - 1]);
                q *= 4.0 * (cLast - cosOmega) * (cLast - cosOmega);
                p *= 2.0 * (1.0 - cosOmega * cosOmega);
                q *= 2.0;
            } else {
                p *= 2.0 * (1.0 - cosOmega);
                q *= 2.0 * (1.0 + cosOmega);
            }
            const double linearFloor = std::exp(
                0.11512925 * (ampScale / std::sqrt(p + q) - static_cast<double>(f0.amplitudeOffset)));
            floorOut[i] = static_cast<float>(linearFloor);
        }
        return true;
    }

    void decodeResidue(LsbBitReader& br,
                       const ResidueConfig& r,
                       size_t n2,
                       const std::vector<int>& submapChannels,
                       const std::vector<bool>& doNotDecode) {
        const size_t chCount = submapChannels.size();
        if (chCount == 0) return;

        // Zero destination spectra first
        for (int ch : submapChannels) {
            std::fill(spectrumBufs[static_cast<size_t>(ch)].begin(),
                      spectrumBufs[static_cast<size_t>(ch)].begin() + static_cast<std::ptrdiff_t>(n2),
                      0.0f);
        }

        if (r.type == 2) {
            bool anyDecode = false;
            for (size_t i = 0; i < chCount; ++i) {
                if (!doNotDecode[i]) { anyDecode = true; break; }
            }
            if (!anyDecode) return;

            const size_t totalLen = n2 * chCount;
            const size_t actualBegin = std::min<size_t>(r.begin, totalLen);
            const size_t actualEnd = std::min<size_t>(r.end, totalLen);
            if (actualEnd <= actualBegin) return;

            const size_t nToRead = actualEnd - actualBegin;
            const size_t partSize = r.partitionSize;
            const size_t partsToRead = nToRead / partSize;
            const Codebook& classCb = codebooks[r.classbook];
            const size_t classwordsPerCodeword = classCb.dimensions;
            if (classwordsPerCodeword == 0) return;

            std::vector<uint8_t> classifications(partsToRead + classwordsPerCodeword, 0);
            std::vector<float> flat(totalLen, 0.0f);
            std::vector<float> vqScratch;

            for (int pass = 0; pass < 8; ++pass) {
                size_t pCount = 0;
                while (pCount < partsToRead) {
                    if (pass == 0) {
                        int32_t temp = classCb.decodeScalar(br);
                        if (temp < 0 || br.eof()) goto finish_type2;
                        for (int i = static_cast<int>(classwordsPerCodeword) - 1; i >= 0; --i) {
                            classifications[pCount + static_cast<size_t>(i)] =
                                static_cast<uint8_t>(temp % r.classifications);
                            temp /= r.classifications;
                        }
                    }
                    for (size_t i = 0; i < classwordsPerCodeword && pCount < partsToRead; ++i, ++pCount) {
                        const uint8_t cls = classifications[pCount];
                        const int16_t bookIdx = r.books[cls][pass];
                        if (bookIdx < 0) continue;
                        const Codebook& cb = codebooks[static_cast<size_t>(bookIdx)];
                        if (cb.dimensions == 0) continue;
                        vqScratch.resize(cb.dimensions);
                        const size_t offset = actualBegin + pCount * partSize;
                        for (size_t k = 0; k < partSize; k += cb.dimensions) {
                            const int32_t sym = cb.decodeScalar(br);
                            if (sym < 0 || br.eof()) goto finish_type2;
                            cb.unpackVector(static_cast<uint32_t>(sym), vqScratch.data());
                            for (size_t d = 0; d < cb.dimensions && offset + k + d < totalLen; ++d) {
                                flat[offset + k + d] += vqScratch[d];
                            }
                        }
                    }
                }
            }
        finish_type2:
            for (size_t i = 0; i < n2; ++i) {
                for (size_t c = 0; c < chCount; ++c) {
                    spectrumBufs[static_cast<size_t>(submapChannels[c])][i] = flat[i * chCount + c];
                }
            }
            return;
        }

        // Residue Type 0 and Type 1
        const size_t actualBegin = std::min<size_t>(r.begin, n2);
        const size_t actualEnd = std::min<size_t>(r.end, n2);
        if (actualEnd <= actualBegin) return;

        const size_t nToRead = actualEnd - actualBegin;
        const size_t partSize = r.partitionSize;
        const size_t partsToRead = nToRead / partSize;
        const Codebook& classCb = codebooks[r.classbook];
        const size_t classwordsPerCodeword = classCb.dimensions;
        if (classwordsPerCodeword == 0) return;

        std::vector<std::vector<uint8_t>> classifications(
            chCount, std::vector<uint8_t>(partsToRead + classwordsPerCodeword, 0));
        std::vector<float> vqScratch;

        for (int pass = 0; pass < 8; ++pass) {
            size_t pCount = 0;
            while (pCount < partsToRead) {
                if (pass == 0) {
                    for (size_t c = 0; c < chCount; ++c) {
                        if (doNotDecode[c]) continue;
                        int32_t temp = classCb.decodeScalar(br);
                        if (temp < 0 || br.eof()) return;
                        for (int i = static_cast<int>(classwordsPerCodeword) - 1; i >= 0; --i) {
                            classifications[c][pCount + static_cast<size_t>(i)] =
                                static_cast<uint8_t>(temp % r.classifications);
                            temp /= r.classifications;
                        }
                    }
                }
                for (size_t i = 0; i < classwordsPerCodeword && pCount < partsToRead; ++i, ++pCount) {
                    for (size_t c = 0; c < chCount; ++c) {
                        if (doNotDecode[c]) continue;
                        const uint8_t cls = classifications[c][pCount];
                        const int16_t bookIdx = r.books[cls][pass];
                        if (bookIdx < 0) continue;
                        const Codebook& cb = codebooks[static_cast<size_t>(bookIdx)];
                        if (cb.dimensions == 0) continue;
                        vqScratch.resize(cb.dimensions);
                        float* dst = spectrumBufs[static_cast<size_t>(submapChannels[c])].data();
                        const size_t offset = actualBegin + pCount * partSize;
                        if (r.type == 0) {
                            const size_t step = partSize / cb.dimensions;
                            for (size_t s = 0; s < step; ++s) {
                                const int32_t sym = cb.decodeScalar(br);
                                if (sym < 0 || br.eof()) return;
                                cb.unpackVector(static_cast<uint32_t>(sym), vqScratch.data());
                                for (size_t d = 0; d < cb.dimensions; ++d) {
                                    const size_t idx = offset + s + d * step;
                                    if (idx < n2) dst[idx] += vqScratch[d];
                                }
                            }
                        } else {
                            // Type 1
                            for (size_t k = 0; k < partSize; k += cb.dimensions) {
                                const int32_t sym = cb.decodeScalar(br);
                                if (sym < 0 || br.eof()) return;
                                cb.unpackVector(static_cast<uint32_t>(sym), vqScratch.data());
                                for (size_t d = 0; d < cb.dimensions && offset + k + d < n2; ++d) {
                                    dst[offset + k + d] += vqScratch[d];
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Expected<std::vector<float>, AudioError> decodeAudio(std::span<const uint8_t> pkt) {
        if (headerStage < 3) {
            return makeUnexpected(AudioError{"Vorbis decoder headers not complete", 0});
        }
        if (pkt.empty()) return std::vector<float>{};

        LsbBitReader br(pkt.data(), pkt.size());
        if (br.readBits(1) != 0) {
            return makeUnexpected(AudioError{"Non-audio packet passed to Vorbis audio decoder", 0});
        }
        const int modeBits = ilog(static_cast<int32_t>(modes.size()) - 1);
        const uint32_t modeIdx = br.readBits(modeBits);
        if (br.eof() || modeIdx >= modes.size()) {
            return makeUnexpected(AudioError{"Invalid Vorbis mode index", 0});
        }

        const ModeConfig& mode = modes[modeIdx];
        const size_t n = mode.blockFlag ? blockSize1 : blockSize0;
        const size_t n2 = n / 2;
        const size_t n4 = n / 4;
        bool prevWinFlag = false;
        bool nextWinFlag = false;
        if (mode.blockFlag) {
            prevWinFlag = br.readBits(1) != 0;
            nextWinFlag = br.readBits(1) != 0;
        }

        const MappingConfig& map = mappings[mode.mapping];
        const int chCount = format.channelCount;

        // 1. Floor curve decode
        std::vector<bool> noResidue(static_cast<size_t>(chCount), false);
        for (int c = 0; c < chCount; ++c) {
            const uint8_t submap = map.mux[static_cast<size_t>(c)];
            const FloorConfig& fl = floors[map.submapFloor[submap]];
            const bool active = decodeFloor(br, fl, n2, floorBufs[static_cast<size_t>(c)].data());
            noResidue[static_cast<size_t>(c)] = !active;
        }

        // 2. Nonzero vector propagate across coupling pairs
        for (size_t s = 0; s < map.couplingMag.size(); ++s) {
            const uint8_t mag = map.couplingMag[s];
            const uint8_t ang = map.couplingAng[s];
            if (!noResidue[mag] || !noResidue[ang]) {
                noResidue[mag] = false;
                noResidue[ang] = false;
            }
        }

        // 3. Residue decode per submap
        for (uint8_t s = 0; s < map.submaps; ++s) {
            std::vector<int> subCh;
            std::vector<bool> dnd;
            for (int c = 0; c < chCount; ++c) {
                if (map.mux[static_cast<size_t>(c)] == s) {
                    subCh.push_back(c);
                    dnd.push_back(noResidue[static_cast<size_t>(c)]);
                }
            }
            decodeResidue(br, residues[map.submapResidue[s]], n2, subCh, dnd);
        }

        // 4. Inverse square-polar channel coupling (reverse order!)
        for (size_t s = map.couplingMag.size(); s > 0; --s) {
            float* mag = spectrumBufs[map.couplingMag[s - 1]].data();
            float* ang = spectrumBufs[map.couplingAng[s - 1]].data();
            for (size_t i = 0; i < n2; ++i) {
                const float m = mag[i];
                const float a = ang[i];
                if (m > 0.0f) {
                    if (a > 0.0f) {
                        ang[i] = m - a;
                    } else {
                        mag[i] = m + a;
                        ang[i] = m;
                    }
                } else {
                    if (a > 0.0f) {
                        ang[i] = m + a;
                    } else {
                        mag[i] = m - a;
                        ang[i] = m;
                    }
                }
            }
        }

        // 5. Dot product (residue * floor), IMDCT, Vorbis windowing, overlap-add
        const size_t leftWinStart = (mode.blockFlag && !prevWinFlag) ? (n4 - blockSize0 / 4) : 0;
        const size_t leftWinEnd   = (mode.blockFlag && !prevWinFlag) ? (n4 + blockSize0 / 4) : n2;
        const size_t rightWinStart = (mode.blockFlag && !nextWinFlag) ? (3 * n4 - blockSize0 / 4) : n2;
        const size_t rightWinEnd   = (mode.blockFlag && !nextWinFlag) ? (3 * n4 + blockSize0 / 4) : n;

        const std::vector<float>& leftSlope =
            (mode.blockFlag && prevWinFlag) ? mdct1.slopeWindow() : mdct0.slopeWindow();
        const std::vector<float>& rightSlope =
            (mode.blockFlag && nextWinFlag) ? mdct1.slopeWindow() : mdct0.slopeWindow();
        const detail::VorbisMdctPlan& plan = mode.blockFlag ? mdct1 : mdct0;

        // Overlap length emitted from this frame (0 on very first audio packet)
        const size_t outFrames = hasPreviousBlock ? (prevBlockSize / 4 + n4) : 0;
        std::vector<float> pcm(outFrames * static_cast<size_t>(chCount), 0.0f);

        // Channel-by-channel synthesis + overlap-add
        std::vector<std::vector<float>> channelOut(
            static_cast<size_t>(chCount), std::vector<float>(outFrames, 0.0f));

        for (int c = 0; c < chCount; ++c) {
            float* spec = spectrumBufs[static_cast<size_t>(c)].data();
            const float* fl = floorBufs[static_cast<size_t>(c)].data();
            if (noResidue[static_cast<size_t>(c)]) {
                std::fill(imdctOut.begin(), imdctOut.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
            } else {
                for (size_t i = 0; i < n2; ++i) spec[i] *= fl[i];
                plan.inverse(spec, imdctOut.data(), fftRe, fftIm);
            }

            // Apply Vorbis window
            for (size_t i = 0; i < leftWinStart; ++i) imdctOut[i] = 0.0f;
            const size_t leftLen = leftWinEnd - leftWinStart;
            for (size_t i = 0; i < leftLen; ++i) {
                imdctOut[leftWinStart + i] *= leftSlope[i];
            }
            const size_t rightLen = rightWinEnd - rightWinStart;
            for (size_t i = 0; i < rightLen; ++i) {
                imdctOut[rightWinStart + i] *= rightSlope[rightLen - 1 - i];
            }
            for (size_t i = rightWinEnd; i < n; ++i) imdctOut[i] = 0.0f;

            // Overlap-add previous right half with current left half
            if (hasPreviousBlock) {
                const size_t prevHalf = prevBlockSize / 2;
                float* dst = channelOut[static_cast<size_t>(c)].data();
                const float* prevR = prevRightHalf[static_cast<size_t>(c)].data();

                if (prevBlockSize == n) {
                    // Identical block sizes: exact N/2 overlap
                    for (size_t i = 0; i < n2; ++i) {
                        dst[i] = prevR[i] + imdctOut[i];
                    }
                } else if (prevBlockSize < n) {
                    // Short -> Long transition:
                    // Output length = prevN/4 + currN/4.
                    // Left edge of curr is zero for [0, currN/4 - prevN/4),
                    // overlap occurs over [currN/4 - prevN/4, currN/4 + prevN/4) with prevR[0..prevN/2).
                    // Output samples correspond to curr indices [currN/4 - prevN/4, currN/2):
                    const size_t currStart = n4 - prevBlockSize / 4;
                    for (size_t i = 0; i < prevHalf; ++i) {
                        dst[i] = prevR[i] + imdctOut[currStart + i];
                    }
                    for (size_t i = prevHalf; i < outFrames; ++i) {
                        dst[i] = imdctOut[currStart + i];
                    }
                } else {
                    // Long -> Short transition:
                    // Output length = prevN/4 + currN/4.
                    // First (prevN/4 - currN/4) samples come directly from prevR,
                    // then currN/2 overlap with prevR[prevN/4 - currN/4 .. prevN/4 + currN/4).
                    const size_t lead = prevBlockSize / 4 - n4;
                    for (size_t i = 0; i < lead; ++i) {
                        dst[i] = prevR[i];
                    }
                    for (size_t i = 0; i < n2; ++i) {
                        dst[lead + i] = prevR[lead + i] + imdctOut[i];
                    }
                }
            }

            // Save right half [n/2 .. n) for next packet
            std::memcpy(prevRightHalf[static_cast<size_t>(c)].data(),
                        imdctOut.data() + n2, n2 * sizeof(float));
        }

        // Interleave into standard SMPTE/WAVE speaker order
        if (outFrames > 0) {
            std::array<int, 16> chMap{};
            for (int outCh = 0; outCh < chCount; ++outCh) {
                chMap[static_cast<size_t>(outCh)] = vorbisChannelIndexForStandard(chCount, outCh);
            }
            for (size_t f = 0; f < outFrames; ++f) {
                float* dst = pcm.data() + f * static_cast<size_t>(chCount);
                for (int outCh = 0; outCh < chCount; ++outCh) {
                    dst[outCh] = channelOut[static_cast<size_t>(chMap[static_cast<size_t>(outCh)])][f];
                }
            }
        }

        hasPreviousBlock = true;
        prevBlockSize = n;
        return pcm;
    }
};

// ============================================================================
// VorbisPacketDecoder public methods
// ============================================================================

VorbisPacketDecoder::VorbisPacketDecoder() : impl_(std::make_unique<Impl>()) {}
VorbisPacketDecoder::~VorbisPacketDecoder() = default;
VorbisPacketDecoder::VorbisPacketDecoder(VorbisPacketDecoder&&) noexcept = default;
VorbisPacketDecoder& VorbisPacketDecoder::operator=(VorbisPacketDecoder&&) noexcept = default;

Expected<bool, AudioError> VorbisPacketDecoder::decodeHeaderPacket(std::span<const uint8_t> packet) {
    if (impl_->headerStage == 0) return impl_->parseIdentification(packet);
    if (impl_->headerStage == 1) return impl_->parseComment(packet);
    if (impl_->headerStage == 2) return impl_->parseSetup(packet);
    return makeUnexpected(AudioError{"Vorbis headers already complete", 0});
}

bool VorbisPacketDecoder::headersComplete() const noexcept {
    return impl_ && impl_->headerStage >= 3;
}

Expected<std::vector<float>, AudioError> VorbisPacketDecoder::decodeAudioPacket(
    std::span<const uint8_t> packet)
{
    return impl_->decodeAudio(packet);
}

void VorbisPacketDecoder::resetSynthesis() {
    if (!impl_) return;
    impl_->hasPreviousBlock = false;
    impl_->prevBlockSize = 0;
    for (auto& v : impl_->prevRightHalf) std::fill(v.begin(), v.end(), 0.0f);
}

void VorbisPacketDecoder::resetAll() {
    if (!impl_) return;
    impl_ = std::make_unique<Impl>();
}

const AudioFormat& VorbisPacketDecoder::format() const noexcept {
    return impl_->format;
}

const AudioMetadata& VorbisPacketDecoder::metadata() const noexcept {
    return impl_->metadata;
}

// ============================================================================
// VorbisCodec high-level decode / format / metadata
// ============================================================================

Expected<AudioData, AudioError> VorbisCodec::decode(std::span<const uint8_t> oggBytes) const {
    ogg::OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(oggBytes);
    if (!fed) return makeUnexpected(fed.error());

    VorbisPacketDecoder decoder;
    AudioData out{};
    bool initialized = false;
    uint32_t activeSerial = 0;
    uint64_t totalEmittedFrames = 0;

    ogg::OggPacket pkt;
    while (demuxer.popPacket(pkt)) {
        if (pkt.isBos) {
            if (pkt.codec != CodecId::Vorbis) {
                if (!initialized) {
                    return makeUnexpected(AudioError{"Ogg stream is not Ogg Vorbis", 0});
                }
                continue;
            }
            if (initialized) {
                // Chained stream in a single file: decode sequentially if format matches
                decoder.resetAll();
                activeSerial = pkt.serialNumber;
                totalEmittedFrames = 0;
            } else {
                activeSerial = pkt.serialNumber;
            }
        }
        if (pkt.serialNumber != activeSerial) continue;

        if (!decoder.headersComplete()) {
            auto hr = decoder.decodeHeaderPacket(pkt.data);
            if (!hr) return makeUnexpected(hr.error());
            if (decoder.headersComplete() && !initialized) {
                out.format = decoder.format();
                initialized = true;
            }
            continue;
        }

        auto chunk = decoder.decodeAudioPacket(pkt.data);
        if (!chunk) return makeUnexpected(chunk.error());
        const size_t ch = static_cast<size_t>(decoder.format().channelCount);
        size_t chunkFrames = ch > 0 ? chunk->size() / ch : 0;

        // Trim EOS packet according to Ogg granulePosition per Vorbis I spec
        if (pkt.isEos && pkt.granulePosition != ~uint64_t{0} &&
            totalEmittedFrames + chunkFrames > pkt.granulePosition) {
            const uint64_t keep = pkt.granulePosition > totalEmittedFrames
                ? (pkt.granulePosition - totalEmittedFrames) : 0;
            chunkFrames = static_cast<size_t>(keep);
            chunk->resize(chunkFrames * ch);
        }

        if (!chunk->empty()) {
            out.samples.insert(out.samples.end(), chunk->begin(), chunk->end());
            totalEmittedFrames += chunkFrames;
        }
    }

    if (!initialized) {
        return makeUnexpected(AudioError{"No valid Ogg Vorbis stream found", 0});
    }
    const size_t ch = static_cast<size_t>(out.format.channelCount);
    out.format.totalSampleFrames = ch > 0
        ? static_cast<int64_t>(out.samples.size() / ch)
        : 0;
    return out;
}

Expected<AudioData, AudioError> VorbisCodec::decode(const std::filesystem::path& filePath) const {
    auto bytes = io::readEntireFile(filePath);
    if (!bytes) return makeUnexpected(bytes.error());
    return decode(std::span<const uint8_t>(*bytes));
}

Expected<AudioFormat, AudioError> VorbisCodec::readFormat(std::span<const uint8_t> oggBytes) const {
    ogg::OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(oggBytes);
    if (!fed) return makeUnexpected(fed.error());

    VorbisPacketDecoder decoder;
    uint32_t serial = 0;
    bool haveId = false;
    uint64_t lastGranule = 0;

    ogg::OggPacket pkt;
    while (demuxer.popPacket(pkt)) {
        if (!haveId) {
            if (pkt.isBos && pkt.codec == CodecId::Vorbis) {
                auto hr = decoder.decodeHeaderPacket(pkt.data);
                if (!hr) return makeUnexpected(hr.error());
                serial = pkt.serialNumber;
                haveId = true;
            }
            continue;
        }
        if (pkt.serialNumber == serial && pkt.granulePosition != ~uint64_t{0}) {
            lastGranule = pkt.granulePosition;
        }
    }
    if (!haveId) {
        return makeUnexpected(AudioError{"Invalid or missing Ogg Vorbis identification header", 0});
    }
    AudioFormat fmt = decoder.format();
    fmt.totalSampleFrames = static_cast<int64_t>(lastGranule);
    return fmt;
}

namespace {

uint32_t readOggLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t readOggLe64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(readOggLe32(p)) |
           (static_cast<uint64_t>(readOggLe32(p + 4)) << 32);
}

bool findLastOggGranuleInTail(
    std::ifstream& file,
    uint64_t fileSize,
    uint32_t serial,
    uint64_t& outGranule)
{
    constexpr std::array<uint64_t, 2> kTailWindows = {65536u, 262144u};
    for (const uint64_t windowCap : kTailWindows) {
        const uint64_t windowSize = std::min(fileSize, windowCap);
        const uint64_t startOffset = fileSize - windowSize;
        if (startOffset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
            return false;
        }
        std::vector<uint8_t> tail(static_cast<size_t>(windowSize));
        file.clear();
        file.seekg(static_cast<std::streamoff>(startOffset), std::ios::beg);
        if (!file) return false;
        file.read(reinterpret_cast<char*>(tail.data()),
                  static_cast<std::streamsize>(tail.size()));
        const size_t got = static_cast<size_t>(file.gcount());
        if (got < 27) return false;

        bool found = false;
        uint64_t bestGranule = 0;
        size_t pos = 0;
        while (pos + 27 <= got) {
            if (std::memcmp(tail.data() + pos, "OggS", 4) != 0 || tail[pos + 4] != 0) {
                ++pos;
                continue;
            }
            const uint8_t segCount = tail[pos + 26];
            if (pos + 27 + segCount > got) break;
            size_t bodyLen = 0;
            for (size_t s = 0; s < segCount; ++s) bodyLen += tail[pos + 27 + s];
            const size_t pageLen = 27 + segCount + bodyLen;
            if (pos + pageLen > got) break;

            const uint32_t expectedCrc = readOggLe32(tail.data() + pos + 22);
            if (ogg::computePageCrc(std::span<const uint8_t>(tail.data() + pos, pageLen))
                == expectedCrc) {
                const uint32_t pageSerial = readOggLe32(tail.data() + pos + 14);
                const uint64_t granule = readOggLe64(tail.data() + pos + 6);
                if (pageSerial == serial && granule != ~uint64_t{0}) {
                    bestGranule = granule;
                    found = true;
                }
                pos += pageLen;
                continue;
            }
            ++pos;
        }
        if (found) {
            outGranule = bestGranule;
            return true;
        }
        if (windowSize == fileSize) break;
    }
    return false;
}

struct StreamedVorbisHeaderResult {
    VorbisPacketDecoder decoder;
    uint32_t serial = 0;
    uint64_t lastGranule = 0;
};

Expected<StreamedVorbisHeaderResult, AudioError> scanVorbisFileHeadersAndDuration(
    const std::filesystem::path& filePath,
    bool needComments)
{
    errno = 0;
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file) {
        return makeUnexpected(AudioError{"Failed to open Ogg Vorbis file", errno});
    }
    const std::streampos endPos = file.tellg();
    if (endPos < 0) {
        return makeUnexpected(AudioError{"Failed to determine Ogg Vorbis file size", errno});
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    file.seekg(0, std::ios::beg);

    ogg::OggStreamDemuxer demuxer;
    StreamedVorbisHeaderResult res;
    bool haveId = false;
    bool haveComments = false;
    std::array<uint8_t, 16384> buf{};

    while (true) {
        file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const size_t got = static_cast<size_t>(file.gcount());
        if (got == 0) {
            if (file.bad()) {
                return makeUnexpected(AudioError{"Failed to read Ogg Vorbis file", errno});
            }
            break;
        }
        auto fed = demuxer.feed(std::span<const uint8_t>(buf.data(), got));
        if (!fed) return makeUnexpected(fed.error());

        ogg::OggPacket pkt;
        while (demuxer.popPacket(pkt)) {
            if (!haveId) {
                if (pkt.isBos && pkt.codec == CodecId::Vorbis) {
                    auto hr = res.decoder.decodeHeaderPacket(pkt.data);
                    if (!hr) return makeUnexpected(hr.error());
                    res.serial = pkt.serialNumber;
                    haveId = true;
                }
                continue;
            }
            if (pkt.serialNumber != res.serial) continue;
            if (needComments && !haveComments) {
                auto hr = res.decoder.decodeHeaderPacket(pkt.data);
                if (!hr) return makeUnexpected(hr.error());
                haveComments = true;
                continue;
            }
            if (pkt.granulePosition != ~uint64_t{0}) {
                res.lastGranule = pkt.granulePosition;
            }
        }

        if (haveId && (!needComments || haveComments)) {
            if (fileSize > 65536u) {
                uint64_t tailGranule = 0;
                if (findLastOggGranuleInTail(file, fileSize, res.serial, tailGranule)) {
                    res.lastGranule = tailGranule;
                    break;
                }
                // Rare fallback: >256 KiB trailing non-serial data; continue streaming O(1) RAM.
            }
        }
    }

    if (!haveId) {
        return makeUnexpected(AudioError{
            needComments ? "No valid Ogg Vorbis metadata found"
                         : "Invalid or missing Ogg Vorbis identification header", 0});
    }
    return res;
}

} // namespace

Expected<AudioFormat, AudioError> VorbisCodec::readFormat(const std::filesystem::path& filePath) const {
    auto scanned = scanVorbisFileHeadersAndDuration(filePath, false);
    if (!scanned) return makeUnexpected(scanned.error());
    AudioFormat fmt = scanned->decoder.format();
    fmt.totalSampleFrames = static_cast<int64_t>(scanned->lastGranule);
    return fmt;
}

Expected<AudioMetadata, AudioError> VorbisCodec::readMetadata(std::span<const uint8_t> oggBytes) const {
    ogg::OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(oggBytes);
    if (!fed) return makeUnexpected(fed.error());

    VorbisPacketDecoder decoder;
    uint32_t serial = 0;
    bool haveId = false;
    bool haveComments = false;
    uint64_t lastGranule = 0;

    ogg::OggPacket pkt;
    while (demuxer.popPacket(pkt)) {
        if (!haveId) {
            if (pkt.isBos && pkt.codec == CodecId::Vorbis) {
                auto hr = decoder.decodeHeaderPacket(pkt.data);
                if (!hr) return makeUnexpected(hr.error());
                serial = pkt.serialNumber;
                haveId = true;
            }
            continue;
        }
        if (pkt.serialNumber != serial) continue;
        if (!haveComments) {
            auto hr = decoder.decodeHeaderPacket(pkt.data);
            if (!hr) return makeUnexpected(hr.error());
            haveComments = true;
            continue;
        }
        if (pkt.granulePosition != ~uint64_t{0}) {
            lastGranule = pkt.granulePosition;
        }
    }
    if (!haveId) {
        return makeUnexpected(AudioError{"No valid Ogg Vorbis metadata found", 0});
    }
    AudioMetadata meta = decoder.metadata();
    if (meta.durationMs == 0 && decoder.format().sampleRateHz > 0 && lastGranule > 0) {
        meta.durationMs = static_cast<int>(
            (static_cast<double>(lastGranule) / decoder.format().sampleRateHz) * 1000.0);
    }
    return meta;
}

Expected<AudioMetadata, AudioError> VorbisCodec::readMetadata(const std::filesystem::path& filePath) const {
    auto scanned = scanVorbisFileHeadersAndDuration(filePath, true);
    if (!scanned) return makeUnexpected(scanned.error());
    AudioMetadata meta = scanned->decoder.metadata();
    if (meta.durationMs == 0 && scanned->decoder.format().sampleRateHz > 0 && scanned->lastGranule > 0) {
        meta.durationMs = static_cast<int>(
            (static_cast<double>(scanned->lastGranule) / scanned->decoder.format().sampleRateHz) * 1000.0);
    }
    return meta;
}

} // namespace audio_io::vorbis
