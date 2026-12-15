// vorbis_encoder.cpp - Native clean-room Xiph Vorbis I encoder
// Part of audio-io
// Produces 100% Vorbis-I-compliant Ogg-Vorbis streams with:
//   - Dual block sizes (256 short / 2048 long) with energy-ratio transient detection
//   - Bark-spaced Floor 1 spectral envelope modeling
//   - Polar square-coupling for stereo streams
//   - 7-stage balanced-ternary cascaded VQ Residue 1 coding with psychoacoustic dead-zone
//   - Streaming Ogg-Vorbis packetization with exact granule positions

#include "audio_io/vorbis.h"
#include "audio_io/ogg.h"
#include "vorbis_mdct.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <queue>
#include <utility>
#include <vector>

namespace audio_io::vorbis {
namespace {

// Normative Vorbis I Floor 1 dB-to-linear lookup table (256 entries).
constexpr float kFloor1FromDbLookup[256] = {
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

// Fast 64-bit LSB-first Vorbis bitstream writer.
class BitWriter {
public:
    BitWriter() {
        bytes_.reserve(1024);
    }

    inline void writeBits(uint32_t value, int bits) {
        if (bits <= 0) return;
        const uint64_t mask = (bits >= 32) ? 0xFFFFFFFFull : ((uint64_t{1} << bits) - 1ull);
        bitBuf_ |= (static_cast<uint64_t>(value) & mask) << bitCount_;
        bitCount_ += bits;
        while (bitCount_ >= 8) {
            bytes_.push_back(static_cast<uint8_t>(bitBuf_ & 0xFFu));
            bitBuf_ >>= 8;
            bitCount_ -= 8;
        }
    }

    void writeBytes(const uint8_t* data, size_t size) {
        if (bitCount_ == 0) {
            bytes_.insert(bytes_.end(), data, data + size);
            return;
        }
        for (size_t i = 0; i < size; ++i) {
            writeBits(data[i], 8);
        }
    }

    std::vector<uint8_t> takeBytes() {
        if (bitCount_ > 0) {
            bytes_.push_back(static_cast<uint8_t>(bitBuf_ & 0xFFu));
            bitBuf_ = 0;
            bitCount_ = 0;
        }
        return std::move(bytes_);
    }

    size_t bitCount() const noexcept {
        return bytes_.size() * 8 + static_cast<size_t>(bitCount_);
    }

private:
    std::vector<uint8_t> bytes_;
    uint64_t bitBuf_ = 0;
    int bitCount_ = 0;
};

int ilog(int v) noexcept {
    int r = 0;
    while (v > 0) {
        ++r;
        v >>= 1;
    }
    return r;
}

// Pack a finite float into Vorbis I 32-bit float format:
//   value = ldexp(sign ? -mantissa : mantissa, exponent - 788)
uint32_t packVorbisFloat32(float val) noexcept {
    if (val == 0.0f) return 0u;
    uint32_t sign = 0;
    double absVal = static_cast<double>(val);
    if (absVal < 0.0) {
        sign = 0x80000000u;
        absVal = -absVal;
    }
    int exp2 = 0;
    double norm = std::frexp(absVal, &exp2); // absVal = norm * 2^exp2, norm in [0.5, 1)
    // Scale mantissa to 21 bits [2^20, 2^21 - 1]:
    int vorbisExp = exp2 - 21 + 788;
    double mantD = std::round(norm * static_cast<double>(1u << 21));
    uint32_t mant = static_cast<uint32_t>(mantD);
    if (mant >= (1u << 21)) {
        mant >>= 1;
        ++vorbisExp;
    }
    if (vorbisExp < 0) return 0u;
    if (vorbisExp > 1023) vorbisExp = 1023;
    return sign | (static_cast<uint32_t>(vorbisExp) << 21) | (mant & 0x1FFFFFu);
}

float unpackVorbisFloat32(uint32_t x) noexcept {
    int32_t mant = static_cast<int32_t>(x & 0x1FFFFFu);
    const uint32_t sign = x & 0x80000000u;
    const uint32_t exp = (x & 0x7FE00000u) >> 21;
    if (sign) mant = -mant;
    return std::ldexp(static_cast<float>(mant), static_cast<int>(exp) - 788);
}

// Build exact length-limited Huffman bit-lengths (all in [1..maxLen], exact Kraft sum == 1)
// using a min-heap Huffman tree + Kraft redistribution if maxLen is exceeded.
std::vector<uint8_t> buildHuffmanLengths(const std::vector<double>& weights, int maxLen = 20) {
    const size_t n = weights.size();
    std::vector<uint8_t> lengths(n, 1);
    if (n <= 1) return lengths;
    if (n == 2) return {1, 1};

    struct Node {
        double weight;
        int left;
        int right;
        int symbol;
    };
    std::vector<Node> nodes;
    nodes.reserve(2 * n);
    struct HeapEntry {
        double w;
        int idx;
        bool operator>(const HeapEntry& o) const { return w > o.w; }
    };
    std::priority_queue<HeapEntry, std::vector<HeapEntry>, std::greater<HeapEntry>> pq;

    for (size_t i = 0; i < n; ++i) {
        const double w = std::max(weights[i], 1e-12);
        nodes.push_back({w, -1, -1, static_cast<int>(i)});
        pq.push({w, static_cast<int>(i)});
    }

    while (pq.size() > 1) {
        auto a = pq.top(); pq.pop();
        auto b = pq.top(); pq.pop();
        const int idx = static_cast<int>(nodes.size());
        nodes.push_back({a.w + b.w, a.idx, b.idx, -1});
        pq.push({a.w + b.w, idx});
    }

    const int root = pq.top().idx;
    std::vector<std::pair<int, int>> stack;
    stack.push_back({root, 0});
    int observedMax = 0;
    while (!stack.empty()) {
        auto [idx, depth] = stack.back();
        stack.pop_back();
        if (nodes[idx].symbol >= 0) {
            lengths[static_cast<size_t>(nodes[idx].symbol)] =
                static_cast<uint8_t>(std::max(1, depth));
            observedMax = std::max(observedMax, depth);
        } else {
            stack.push_back({nodes[idx].left, depth + 1});
            stack.push_back({nodes[idx].right, depth + 1});
        }
    }

    // Clamp to maxLen while preserving exact Kraft sum == 2^maxLen.
    if (observedMax > maxLen) {
        for (uint8_t& l : lengths) {
            if (l > maxLen) l = static_cast<uint8_t>(maxLen);
        }
        const uint64_t target = uint64_t{1} << maxLen;
        auto kraftSum = [&]() {
            uint64_t s = 0;
            for (uint8_t l : lengths) s += (uint64_t{1} << (maxLen - l));
            return s;
        };
        // Excess Kraft sum: lengthen shortest non-maxLen codes.
        while (kraftSum() > target) {
            size_t best = n;
            for (size_t i = 0; i < n; ++i) {
                if (lengths[i] < maxLen) {
                    if (best == n || lengths[i] > lengths[best]) best = i;
                }
            }
            if (best == n) break;
            ++lengths[best];
        }
        // Deficit Kraft sum: shorten longest codes whose halving fits.
        while (kraftSum() < target) {
            const uint64_t rem = target - kraftSum();
            size_t best = n;
            for (size_t i = 0; i < n; ++i) {
                if (lengths[i] > 1) {
                    const uint64_t gain = uint64_t{1} << (maxLen - lengths[i]);
                    if (gain <= rem && (best == n || lengths[i] < lengths[best])) {
                        best = i;
                    }
                }
            }
            if (best == n) break;
            --lengths[best];
        }
    }

    return lengths;
}

// Compute Vorbis I exact LSB-first Huffman codewords from bit-lengths
// (leftmost-non-full binary tree rule, spec section 3.2.1).
// Returns vector of (codeword_lsb_first, bit_length).
struct EncCodebook {
    uint16_t dimensions = 1;
    uint32_t entries = 0;
    uint8_t lookupType = 0;
    float minimumValue = 0.0f;
    float deltaValue = 1.0f;
    uint8_t valueBits = 0;
    std::vector<uint32_t> multiplicands;
    std::vector<uint8_t> lengths;
    std::vector<uint32_t> codewords; // LSB-first bit order ready for BitWriter::writeBits

    bool buildCodes() {
        codewords.assign(entries, 0u);
        std::array<uint32_t, 33> marker{};
        for (uint32_t i = 0; i < entries; ++i) {
            const uint8_t len = lengths[i];
            if (len == 0 || len > 32) return false;
            const uint32_t entry = marker[len];
            // Reverse `len` MSB-first bits into LSB-first order for BitWriter:
            uint32_t lsb = 0;
            for (uint8_t b = 0; b < len; ++b) {
                if ((entry >> (len - 1 - b)) & 1u) {
                    lsb |= (1u << b);
                }
            }
            codewords[i] = lsb;

            // Update marker array (exact normative Vorbis I §3.2.1 algorithm):
            uint32_t cur = entry;
            for (int j = len; j > 0; --j) {
                if (marker[j] & 1u) {
                    if (j == 1) {
                        marker[1]++;
                    } else {
                        marker[j] = marker[j - 1] << 1;
                    }
                    break;
                }
                marker[j]++;
            }
            for (int j = len + 1; j <= 32; ++j) {
                if ((marker[j] >> 1) == cur) {
                    cur = marker[j];
                    marker[j] = marker[j - 1] << 1;
                } else {
                    break;
                }
            }
        }
        return true;
    }

    void writeToSetup(BitWriter& bw) const {
        bw.writeBits(0x564342u, 24);
        bw.writeBits(dimensions, 16);
        bw.writeBits(entries, 24);
        bw.writeBits(0, 1); // ordered = 0
        bw.writeBits(0, 1); // sparse = 0
        for (uint32_t i = 0; i < entries; ++i) {
            bw.writeBits(static_cast<uint32_t>(lengths[i] - 1), 5);
        }
        bw.writeBits(lookupType, 4);
        if (lookupType == 1) {
            bw.writeBits(packVorbisFloat32(minimumValue), 32);
            bw.writeBits(packVorbisFloat32(deltaValue), 32);
            bw.writeBits(static_cast<uint32_t>(valueBits - 1), 4);
            bw.writeBits(0, 1); // sequence_p = 0
            for (uint32_t m : multiplicands) {
                bw.writeBits(m, valueBits);
            }
        }
    }

    void writeSymbol(BitWriter& bw, uint32_t sym) const {
        bw.writeBits(codewords[sym], lengths[sym]);
    }
};

// Exact Vorbis I Floor 1 render_point helper.
int floor1RenderPoint(int x0, int y0, int x1, int y1, int x) noexcept {
    const int dy = y1 - y0;
    const int adx = x1 - x0;
    const int ady = std::abs(dy);
    const int err = ady * (x - x0);
    const int off = err / adx;
    return (dy < 0) ? (y0 - off) : (y0 + off);
}

void floor1RenderLine(int x0, int y0, int x1, int y1, float* out, int n) noexcept {
    const int dy = y1 - y0;
    const int adx = x1 - x0;
    const int ady = std::abs(dy);
    const int base = dy / adx;
    const int sy = (dy < 0) ? (base - 1) : (base + 1);
    const int adyRem = ady - std::abs(base) * adx;
    int err = 0;
    int x = x0;
    int y = y0;
    if (x >= 0 && x < n) out[x] = kFloor1FromDbLookup[std::clamp(y, 0, 255)];
    while (++x < x1) {
        err += adyRem;
        if (err >= adx) {
            err -= adx;
            y += sy;
        } else {
            y += base;
        }
        if (x >= 0 && x < n) out[x] = kFloor1FromDbLookup[std::clamp(y, 0, 255)];
    }
}

int ampToFloorIndex(float amp) noexcept {
    if (amp <= kFloor1FromDbLookup[0]) return 0;
    if (amp >= kFloor1FromDbLookup[255]) return 255;
    const float* it = std::lower_bound(kFloor1FromDbLookup, kFloor1FromDbLookup + 256, amp);
    int idx = static_cast<int>(it - kFloor1FromDbLookup);
    if (idx > 0 && std::abs(amp - kFloor1FromDbLookup[idx - 1]) < std::abs(kFloor1FromDbLookup[idx] - amp)) {
        --idx;
    }
    return std::clamp(idx, 0, 255);
}

// Floor 1 static geometry for a block size (short=256 or long=2048).
struct Floor1Spec {
    int halfN = 0;
    int rangeBits = 0;
    int partitions = 0;
    std::vector<int> partitionClass;
    std::vector<int> classDimensions;
    std::vector<int> xList; // [0] = 0, [1] = halfN, [2..] = anchors
    std::vector<int> lowNeighbor;
    std::vector<int> highNeighbor;
    std::vector<int> sortOrder; // indices sorted by xList[idx]

    void init(int n, const std::vector<int>& anchors) {
        halfN = n / 2;
        rangeBits = ilog(halfN - 1);
        xList.clear();
        xList.push_back(0);
        xList.push_back(halfN);
        for (int x : anchors) {
            if (x > 0 && x < halfN) xList.push_back(x);
        }

        // Group anchors (xList[2..]) into partitions of size 4 (or remainder).
        const int numAnchors = static_cast<int>(xList.size()) - 2;
        partitionClass.clear();
        classDimensions.clear();
        int rem = numAnchors;
        int class4 = -1;
        while (rem >= 4) {
            if (class4 < 0) {
                class4 = static_cast<int>(classDimensions.size());
                classDimensions.push_back(4);
            }
            partitionClass.push_back(class4);
            rem -= 4;
        }
        if (rem > 0) {
            const int cls = static_cast<int>(classDimensions.size());
            classDimensions.push_back(rem);
            partitionClass.push_back(cls);
        }
        partitions = static_cast<int>(partitionClass.size());

        const size_t total = xList.size();
        lowNeighbor.assign(total, 0);
        highNeighbor.assign(total, 1);
        for (size_t i = 2; i < total; ++i) {
            int low = 0;
            int high = 1;
            for (size_t j = 0; j < i; ++j) {
                if (xList[j] < xList[i] && xList[j] > xList[low]) low = static_cast<int>(j);
                if (xList[j] > xList[i] && xList[j] < xList[high]) high = static_cast<int>(j);
            }
            lowNeighbor[i] = low;
            highNeighbor[i] = high;
        }

        sortOrder.resize(total);
        std::iota(sortOrder.begin(), sortOrder.end(), 0);
        std::sort(sortOrder.begin(), sortOrder.end(), [&](int a, int b) {
            return xList[static_cast<size_t>(a)] < xList[static_cast<size_t>(b)];
        });
    }

    void writeToSetup(BitWriter& bw, uint8_t floorBookId) const {
        bw.writeBits(1, 16); // floor_type = 1
        bw.writeBits(static_cast<uint32_t>(partitions), 5);
        for (int pc : partitionClass) {
            bw.writeBits(static_cast<uint32_t>(pc), 4);
        }
        for (int dim : classDimensions) {
            bw.writeBits(static_cast<uint32_t>(dim - 1), 3);
            bw.writeBits(0, 2); // class_subclasses = 0
            bw.writeBits(static_cast<uint32_t>(floorBookId + 1), 8);
        }
        bw.writeBits(0, 2); // floor1_multiplier = 1 (range = 256)
        bw.writeBits(static_cast<uint32_t>(rangeBits), 4);
        for (size_t i = 2; i < xList.size(); ++i) {
            bw.writeBits(static_cast<uint32_t>(xList[i]), rangeBits);
        }
    }
};

// Map SMPTE/WAVE input channel index -> Vorbis channel index.
int smpteToVorbisChannel(int channels, int vorbisCh) noexcept {
    // Returns which SMPTE input channel feeds `vorbisCh`.
    static constexpr int kMap3[3] = {0, 2, 1};
    static constexpr int kMap5[5] = {0, 2, 1, 3, 4};
    static constexpr int kMap6[6] = {0, 2, 1, 4, 5, 3};
    static constexpr int kMap7[7] = {0, 2, 1, 5, 6, 4, 3};
    static constexpr int kMap8[8] = {0, 2, 1, 6, 7, 4, 5, 3};
    switch (channels) {
        case 3: return kMap3[vorbisCh];
        case 5: return kMap5[vorbisCh];
        case 6: return kMap6[vorbisCh];
        case 7: return kMap7[vorbisCh];
        case 8: return kMap8[vorbisCh];
        default: return vorbisCh;
    }
}

// Decompose integer `q` in [-1093..+1093] into 5 mixed-radix balanced digits:
//   d0 in [-1..+1] (mod 3,  step 1)
//   d1 in [-4..+4] (mod 9,  step 3)
//   d2 in [-1..+1] (mod 3,  step 27)
//   d3 in [-1..+1] (mod 3,  step 81)
//   d4 in [-4..+4] (        step 243)
// Satisfies: q == d0 + 3*d1 + 27*d2 + 81*d3 + 243*d4 identically.
// Outputs non-negative codebook indices shifted by half-range (+1 for mod 3, +4 for mod 9).
void encodeMixedRadix(int q, int outIdx[5]) noexcept {
    int x = q;
    // Pass 0: mod 3 -> {-1, 0, +1} shifted to {0, 1, 2}
    int r = x % 3;
    if (r < 0) r += 3;
    int d0 = (r == 2) ? -1 : r;
    x = (x - d0) / 3;
    outIdx[0] = d0 + 1;

    // Pass 1: mod 9 -> {-4..+4} shifted to {0..8}
    r = x % 9;
    if (r < 0) r += 9;
    int d1 = (r > 4) ? (r - 9) : r;
    x = (x - d1) / 9;
    outIdx[1] = d1 + 4;

    // Pass 2: mod 3 -> {-1, 0, +1}
    r = x % 3;
    if (r < 0) r += 3;
    int d2 = (r == 2) ? -1 : r;
    x = (x - d2) / 3;
    outIdx[2] = d2 + 1;

    // Pass 3: mod 3 -> {-1, 0, +1}
    r = x % 3;
    if (r < 0) r += 3;
    int d3 = (r == 2) ? -1 : r;
    x = (x - d3) / 3;
    outIdx[3] = d3 + 1;

    // Pass 4: remaining in {-4..+4}
    outIdx[4] = std::clamp(x, -4, 4) + 4;
}

// Vorbis lookup_type=1 packs dim j via: entry = sum_{j=0}^{dim-1} coord[j] * radix^j.
uint32_t packRadixSymbol(const int* coords, int dim, uint32_t radix) noexcept {
    uint32_t sym = 0;
    uint32_t mul = 1;
    for (int j = 0; j < dim; ++j) {
        sym += static_cast<uint32_t>(coords[j]) * mul;
        mul *= radix;
    }
    return sym;
}

constexpr int kShortN = 256;
constexpr int kLongN = 2048;
constexpr int kShortPartSize = 16;
constexpr int kLongPartSize = 16;
constexpr int kNumResidueClasses = 8; // classes 0..7
constexpr int kNumResiduePasses = 5;  // passes 0..4 (covers [-1093..+1093])
constexpr int kMaxQuantAbs = 1093;

// Multi-alphabet direct-VQ cascade:
//   class 0: max=0    -> 0 passes
//   class 1: max<=1   -> 1 pass  (book 2: dim=4, {-1..+1}, step=1,  81 entries)
//   class 2: max<=2   -> 1 pass  (book 3: dim=4, {-2..+2}, step=1, 625 entries)
//   class 3: max<=4   -> 1 pass  (book 4: dim=2, {-4..+4}, step=1,  81 entries)
//   class 4: max<=13  -> 2 passes (books 5,6: step=1,3)
//   class 5: max<=40  -> 3 passes (books 5,6,7: step=1,3,27)
//   class 6: max<=121 -> 4 passes (books 5,6,7,8: step=1,3,27,81)
//   class 7: max<=1093-> 5 passes (books 5,6,7,8,9: step=1,3,27,81,243)
constexpr uint8_t kClassCascade[kNumResidueClasses] = {
    0x00, 0x01, 0x01, 0x01, 0x03, 0x07, 0x0F, 0x1F
};
constexpr int kClassMaxVal[kNumResidueClasses] = {
    0, 1, 2, 4, 13, 40, 121, 1093
};

// Book IDs in Setup Header:
//   0: Floor 1 Y zigzag scalar book (dim=1, 256 entries)
//   1: Residue classword book (dim=2, 64 entries = 8^2)
//   2..9: Residue VQ books (lookup_type=1)
constexpr uint8_t kFloorBookId = 0;
constexpr uint8_t kClassBookId = 1;
constexpr uint8_t kBookC1P0    = 2; // dim=4, radix=3, step=1
constexpr uint8_t kBookC2P0    = 3; // dim=4, radix=5, step=1
constexpr uint8_t kBookC3P0    = 4; // dim=2, radix=9, step=1
constexpr uint8_t kBookBaseP0  = 5; // dim=2, radix=3, step=1
constexpr uint8_t kBookBaseP1  = 6; // dim=2, radix=9, step=3
constexpr uint8_t kBookBaseP2  = 7; // dim=2, radix=3, step=27
constexpr uint8_t kBookBaseP3  = 8; // dim=2, radix=3, step=81
constexpr uint8_t kBookBaseP4  = 9; // dim=2, radix=9, step=243
constexpr int kTotalCodebooks  = 10;

constexpr uint8_t kClassPassBook[kNumResidueClasses][kNumResiduePasses] = {
    { 0,           0,           0,           0,           0           }, // class 0
    { kBookC1P0,   0,           0,           0,           0           }, // class 1
    { kBookC2P0,   0,           0,           0,           0           }, // class 2
    { kBookC3P0,   0,           0,           0,           0           }, // class 3
    { kBookBaseP0, kBookBaseP1, 0,           0,           0           }, // class 4
    { kBookBaseP0, kBookBaseP1, kBookBaseP2, 0,           0           }, // class 5
    { kBookBaseP0, kBookBaseP1, kBookBaseP2, kBookBaseP3, 0           }, // class 6
    { kBookBaseP0, kBookBaseP1, kBookBaseP2, kBookBaseP3, kBookBaseP4 }, // class 7
};

} // namespace

struct VorbisStreamEncoder::Impl {
    bool open = false;
    int sampleRate = 0;
    int channels = 0;
    VorbisEncodeOptions options;
    bool useCoupling = false;
    float baseDelta = 0.25f;
    float floorScaleBias = 1.0f;
    float deadZone = 0.50f;
    float cutoffRatio = 1.0f;
    float qualityNorm = 0.55f; // [0..1] mapped from quality [-0.1..1.0]
    int shortEndBin = kShortN / 2;
    int longEndBin = kLongN / 2;

    detail::VorbisMdctPlan mdctShort;
    detail::VorbisMdctPlan mdctLong;
    std::vector<float> scratchRe;
    std::vector<float> scratchIm;

    Floor1Spec floorShort;
    Floor1Spec floorLong;
    std::vector<EncCodebook> books;
    float actualBaseStep = 0.25f;

    ogg::OggStreamMuxer muxer;

    // Input PCM ring/queue in Vorbis channel order (planar per channel).
    // Logical index 0 corresponds to the very first input sample; we prepend
    // kLongN/2 zeros so frames centered at 0 have clean left context.
    static constexpr int64_t kLeftPad = kLongN / 2;
    std::vector<std::vector<float>> pcm;
    int64_t pcmBaseIndex = -kLeftPad; // global sample index of pcm[ch][0]
    int64_t totalInputFrames = 0;

    // Frame scheduling state (we keep 1 frame of lookahead to know nextBlockFlag!).
    bool hasPrevFrame = false;
    int prevBlockFlag = 1;
    int currBlockFlag = 1;
    int64_t currCenter = 0;
    int64_t granulePos = 0;

    // Reusable scratch buffers for encoding one frame (zero per-frame heap churn).
    std::vector<float> windowed;
    std::vector<std::vector<float>> mdctBins;
    std::vector<std::vector<float>> floorCurves;
    std::vector<std::vector<float>> normResScratch;
    std::vector<std::vector<int>> quantRes;
    std::vector<std::vector<int>> classesScratch;
    std::vector<std::vector<int>> digitsScratch;

    // Gentle per-frequency psychoacoustic floor multiplier: flat up to 5 kHz,
    // smoothly follows upper-frequency auditory masking sensitivity.
    float perceptualFloorMultiplier(float freqHz) const noexcept {
        if (freqHz <= 5000.0f) return 1.0f;
        const float relaxation = 1.0f - 0.78f * qualityNorm;
        const float fKhz = freqHz * 0.001f;
        float boostDb = 0.0f;
        if (fKhz <= 12.0f) {
            boostDb = (fKhz - 5.0f) * 0.35f * relaxation;
        } else {
            boostDb = (2.45f + (fKhz - 12.0f) * 0.75f) * relaxation;
        }
        return std::pow(10.0f, boostDb * 0.05f);
    }

    // Terhardt ATH amplitude floor scaled to Vorbis 1/N-normalized MDCT bins.
    float athFloorAmplitude(float freqHz, int halfN) const noexcept {
        const float fKhz = std::clamp(freqHz * 0.001f, 0.04f, 20.0f);
        const float fc = std::min(fKhz, 12.0f);
        float athDb = 3.64f * std::pow(fc, -0.8f)
                    - 6.5f * std::exp(-0.6f * (fc - 3.3f) * (fc - 3.3f))
                    + 0.001f * fc * fc * fc * fc;
        if (fKhz > 12.0f) athDb += 2.2f * (fKhz - 12.0f);
        const float refSpl = 78.0f + 24.0f * qualityNorm;
        const float dbFs = athDb - refSpl;
        const float lin = std::pow(10.0f, dbFs * 0.05f);
        const float mdctScale = 1.0f / std::sqrt(static_cast<float>(halfN) * 2.0f);
        return lin * mdctScale;
    }

    void configureQuality() {
        float q = std::clamp(options.quality, -0.1f, 1.0f);
        if (options.targetBitrateKbps > 0) {
            // Map stereo-equivalent nominal bitrate to quality scale [-0.1..1.0].
            const float perCh = static_cast<float>(options.targetBitrateKbps) /
                                static_cast<float>(std::max(1, channels));
            if (perCh <= 32.0f) {
                q = -0.1f + 0.1f * std::clamp((perCh - 20.0f) / 12.0f, 0.0f, 1.0f);
            } else if (perCh <= 96.0f) {
                q = 0.6f * ((perCh - 32.0f) / 64.0f);
            } else {
                q = 0.6f + 0.4f * std::clamp((perCh - 96.0f) / 154.0f, 0.0f, 1.0f);
            }
            q = std::clamp(q, -0.1f, 1.0f);
        }

        // Calibrated for Xiph Vorbis VBR quality curve (~90-105 kbps @ q=0.3,
        // ~125-145 kbps @ q=0.5, ~165-190 kbps @ q=0.7, transparent @ q=1.0).
        const float t = std::clamp((q + 0.1f) / 1.1f, 0.0f, 1.0f);
        qualityNorm = t;
        baseDelta = static_cast<float>(1.65 * std::pow(0.088, static_cast<double>(t)));
        deadZone = 0.62f - 0.16f * t; // 0.62 at low q -> 0.46 at high q

        // Quality-scaled bandwidth cutoff (Hz) aligned to Nyquist.
        const float nyquist = 0.5f * static_cast<float>(std::max(8000, sampleRate));
        float targetCutoffHz = nyquist;
        if (q < 0.75f) {
            const float u = std::clamp((q + 0.1f) / 0.85f, 0.0f, 1.0f);
            targetCutoffHz = 15800.0f + 5400.0f * u; // 15.8 kHz @ q=-0.1 -> 19.6 kHz @ q=0.5 -> 21.2 kHz @ q=0.75
        }
        cutoffRatio = std::clamp(targetCutoffHz / nyquist, 0.65f, 1.0f);

        auto alignPart = [](int bins, int partSize, int maxBins) {
            int aligned = ((bins + partSize - 1) / partSize) * partSize;
            return std::clamp(aligned, partSize, maxBins);
        };
        shortEndBin = alignPart(
            static_cast<int>(std::round(static_cast<float>(kShortN / 2) * cutoffRatio)),
            kShortPartSize, kShortN / 2);
        longEndBin = alignPart(
            static_cast<int>(std::round(static_cast<float>(kLongN / 2) * cutoffRatio)),
            kLongPartSize, kLongN / 2);
        floorScaleBias = 1.10f - 0.15f * t;
    }

    void buildCodebooks() {
        books.clear();
        books.resize(static_cast<size_t>(kTotalCodebooks));

        // Book 0: Floor 1 zigzag Y-value scalar book (256 entries).
        {
            EncCodebook& b = books[kFloorBookId];
            b.dimensions = 1;
            b.entries = 256;
            b.lookupType = 0;
            std::vector<double> w(256);
            for (int i = 0; i < 256; ++i) {
                w[static_cast<size_t>(i)] = std::exp(-0.22 * static_cast<double>(i)) + 1e-5;
            }
            b.lengths = buildHuffmanLengths(w, 16);
            b.buildCodes();
        }

        // Book 1: Residue classword book (dim=2, 64 entries = 8 * 8).
        {
            EncCodebook& b = books[kClassBookId];
            b.dimensions = 2;
            b.entries = 64;
            b.lookupType = 0;
            constexpr double kClassProb[8] = {
                0.42, 0.24, 0.16, 0.10, 0.055, 0.017, 0.006, 0.002
            };
            std::vector<double> w(64);
            for (int c0 = 0; c0 < 8; ++c0) {
                for (int c1 = 0; c1 < 8; ++c1) {
                    double p = kClassProb[c0] * kClassProb[c1];
                    if (c0 == c1) p *= 1.85;
                    w[static_cast<size_t>(c0 * 8 + c1)] = p;
                }
            }
            b.lengths = buildHuffmanLengths(w, 14);
            b.buildCodes();
        }

        // Helper to build a symmetric lookup_type=1 VQ codebook for {-halfR..+halfR}^dim.
        // Because halfR is always a power of 2 (1, 2, or 4), -halfR * step has the exact
        // same 21-bit mantissa as step, so minimumValue + halfR * deltaValue == 0.0f bit-exact.
        actualBaseStep = unpackVorbisFloat32(packVorbisFloat32(baseDelta));

        auto buildVqBook = [&](uint8_t id, int dim, int halfR, float stepScale,
                               const std::vector<double>& absProbs, int maxLen) {
            EncCodebook& b = books[id];
            const uint32_t radix = static_cast<uint32_t>(2 * halfR + 1);
            uint32_t entries = 1;
            for (int d = 0; d < dim; ++d) entries *= radix;
            const float step = unpackVorbisFloat32(packVorbisFloat32(actualBaseStep * stepScale));

            b.dimensions = static_cast<uint16_t>(dim);
            b.entries = entries;
            b.lookupType = 1;
            b.minimumValue = -static_cast<float>(halfR) * step;
            b.deltaValue = step;
            b.valueBits = static_cast<uint8_t>(std::max(1, ilog(static_cast<int>(radix - 1))));
            b.multiplicands.resize(radix);
            for (uint32_t m = 0; m < radix; ++m) b.multiplicands[m] = m;

            std::vector<double> w(entries);
            for (uint32_t e = 0; e < entries; ++e) {
                double prob = 1.0;
                uint32_t tmp = e;
                for (int d = 0; d < dim; ++d) {
                    const int val = static_cast<int>(tmp % radix) - halfR;
                    tmp /= radix;
                    const int aval = std::abs(val);
                    prob *= (aval == 0) ? absProbs[0] : (0.5 * absProbs[static_cast<size_t>(aval)]);
                }
                w[e] = prob;
            }
            b.lengths = buildHuffmanLengths(w, maxLen);
            b.buildCodes();
        };

        // Direct single-pass VQ books for the 3 dominant classes (1, 2, 3):
        buildVqBook(kBookC1P0,   4, 1,   1.0f, {0.72, 0.28}, 15);
        buildVqBook(kBookC2P0,   4, 2,   1.0f, {0.56, 0.30, 0.14}, 18);
        buildVqBook(kBookC3P0,   2, 4,   1.0f, {0.42, 0.27, 0.16, 0.09, 0.06}, 14);

        // Multi-pass mixed-radix VQ books for high-dynamic-range classes (4..7):
        buildVqBook(kBookBaseP0, 2, 1,   1.0f, {0.48, 0.52}, 10);
        buildVqBook(kBookBaseP1, 2, 4,   3.0f, {0.54, 0.24, 0.11, 0.065, 0.045}, 14);
        buildVqBook(kBookBaseP2, 2, 1,  27.0f, {0.82, 0.18}, 10);
        buildVqBook(kBookBaseP3, 2, 1,  81.0f, {0.90, 0.10}, 10);
        buildVqBook(kBookBaseP4, 2, 4, 243.0f, {0.86, 0.07, 0.035, 0.02, 0.015}, 14);
    }

    void buildFloors() {
        // Bark-spaced anchor points in strictly valid (0, N/2) range.
        // Short block (N=256, halfN=128): 16 anchors (4 partitions of 4).
        floorShort.init(kShortN, {
            2, 4, 6, 9,
            13, 18, 24, 32,
            42, 54, 68, 82,
            96, 108, 118, 124
        });

        // Long block (N=2048, halfN=1024): 32 anchors (8 partitions of 4).
        // Dense resolution in bass/midrange (critical Bark bands), smooth in treble.
        floorLong.init(kLongN, {
            4, 8, 12, 17,
            23, 30, 38, 48,
            60, 74, 90, 110,
            132, 158, 188, 222,
            260, 304, 352, 406,
            464, 526, 592, 660,
            730, 800, 868, 926,
            968, 996, 1012, 1020
        });
    }

    std::vector<uint8_t> buildIdHeaderPacket() const {
        BitWriter bw;
        bw.writeBits(1, 8);
        bw.writeBytes(reinterpret_cast<const uint8_t*>("vorbis"), 6);
        bw.writeBits(0, 32); // vorbis_version
        bw.writeBits(static_cast<uint32_t>(channels), 8);
        bw.writeBits(static_cast<uint32_t>(sampleRate), 32);
        bw.writeBits(0, 32); // bitrate_maximum
        int nominalBps = options.targetBitrateKbps > 0
            ? options.targetBitrateKbps * 1000
            : static_cast<int>(std::clamp(
                  (64.0f + std::clamp(options.quality, 0.0f, 1.0f) * 256.0f) *
                  (static_cast<float>(channels) * 0.5f),
                  32.0f, 500.0f) * 1000.0f);
        bw.writeBits(static_cast<uint32_t>(nominalBps), 32);
        bw.writeBits(0, 32); // bitrate_minimum
        bw.writeBits(8, 4);  // log2(256)
        bw.writeBits(11, 4); // log2(2048)
        bw.writeBits(1, 1);  // framing_flag
        return bw.takeBytes();
    }

    std::vector<uint8_t> buildSetupHeaderPacket() const {
        BitWriter bw;
        bw.writeBits(5, 8);
        bw.writeBytes(reinterpret_cast<const uint8_t*>("vorbis"), 6);

        // Codebooks
        bw.writeBits(static_cast<uint32_t>(books.size() - 1), 8);
        for (const auto& b : books) {
            b.writeToSetup(bw);
        }

        // Time domain transforms (1 placeholder)
        bw.writeBits(0, 6);
        bw.writeBits(0, 16);

        // Floors (2: short, long)
        bw.writeBits(1, 6);
        floorShort.writeToSetup(bw, kFloorBookId);
        floorLong.writeToSetup(bw, kFloorBookId);

        // Residues (2: short=type 1, long=type 1)
        bw.writeBits(1, 6);
        auto writeResidue = [&](int endBin, int partSize) {
            bw.writeBits(1, 16); // residue_type = 1
            bw.writeBits(0, 24); // begin
            bw.writeBits(static_cast<uint32_t>(endBin), 24);
            bw.writeBits(static_cast<uint32_t>(partSize - 1), 24);
            bw.writeBits(static_cast<uint32_t>(kNumResidueClasses - 1), 6);
            bw.writeBits(kClassBookId, 8);
            for (int c = 0; c < kNumResidueClasses; ++c) {
                const uint8_t casc = kClassCascade[c];
                bw.writeBits(casc & 7u, 3);
                const uint8_t hi = casc >> 3;
                bw.writeBits(hi ? 1u : 0u, 1);
                if (hi) bw.writeBits(hi, 5);
            }
            for (int c = 0; c < kNumResidueClasses; ++c) {
                for (int p = 0; p < 8; ++p) {
                    if (kClassCascade[c] & (1u << p)) {
                        bw.writeBits(static_cast<uint32_t>(kClassPassBook[c][p]), 8);
                    }
                }
            }
        };
        writeResidue(shortEndBin, kShortPartSize);
        writeResidue(longEndBin, kLongPartSize);

        // Mappings (2: short, long)
        bw.writeBits(1, 6);
        for (int m = 0; m < 2; ++m) {
            bw.writeBits(0, 16); // mapping_type = 0
            bw.writeBits(0, 1);  // submaps = 1
            if (useCoupling) {
                bw.writeBits(1, 1); // coupling present
                bw.writeBits(0, 8); // 1 coupling step
                const int chBits = ilog(channels - 1);
                bw.writeBits(0, chBits); // magnitude = ch 0
                bw.writeBits(1, chBits); // angle = ch 1
            } else {
                bw.writeBits(0, 1);
            }
            bw.writeBits(0, 2); // reserved
            // 1 submap: time=0, floor=m, residue=m
            bw.writeBits(0, 8);
            bw.writeBits(static_cast<uint32_t>(m), 8);
            bw.writeBits(static_cast<uint32_t>(m), 8);
        }

        // Modes (2: 0=short, 1=long)
        bw.writeBits(1, 6);
        // Mode 0: short block
        bw.writeBits(0, 1);
        bw.writeBits(0, 16);
        bw.writeBits(0, 16);
        bw.writeBits(0, 8);
        // Mode 1: long block
        bw.writeBits(1, 1);
        bw.writeBits(0, 16);
        bw.writeBits(0, 16);
        bw.writeBits(1, 8);

        bw.writeBits(1, 1); // framing_flag
        return bw.takeBytes();
    }

    float sampleAt(int ch, int64_t globalIdx) const noexcept {
        if (globalIdx < pcmBaseIndex) return 0.0f;
        const int64_t local = globalIdx - pcmBaseIndex;
        const auto& v = pcm[static_cast<size_t>(ch)];
        if (local < 0 || static_cast<size_t>(local) >= v.size()) return 0.0f;
        return v[static_cast<size_t>(local)];
    }

    // Simple energy-attack transient detector over a 2048-sample candidate region.
    // Returns 0 (short block) if a sharp transient is present, else 1 (long block).
    int decideBlockFlag(int64_t centerPos) const noexcept {
        // Divide [centerPos - 512, centerPos + 512) into 8 sub-blocks of 128 samples.
        // If peak-to-previous sub-block energy ratio exceeds threshold (sharp percussion),
        // switch to short blocks to prevent pre-echo.
        constexpr int kSubs = 8;
        constexpr int kSubLen = 128;
        float maxRatio = 0.0f;
        float prevEnergy = 1e-6f;
        for (int s = 0; s < kSubs; ++s) {
            float e = 0.0f;
            const int64_t start = centerPos - 512 + s * kSubLen;
            for (int i = 0; i < kSubLen; ++i) {
                for (int ch = 0; ch < channels; ++ch) {
                    const float x = sampleAt(ch, start + i);
                    e += x * x;
                }
            }
            if (s > 0 && e > 1e-4f) {
                const float ratio = e / (prevEnergy + 1e-5f);
                if (ratio > maxRatio) maxRatio = ratio;
            }
            prevEnergy = 0.65f * e + 0.35f * prevEnergy;
        }
        return (maxRatio > 18.0f) ? 0 : 1;
    }

    // Apply exact Vorbis I analysis window for (blockFlag, prevFlag, nextFlag).
    void applyWindow(int ch, int64_t centerPos, int blockFlag, int prevFlag, int nextFlag, float* out) const {
        const int n = blockFlag ? kLongN : kShortN;
        const int n2 = n / 2;
        const int64_t startIdx = centerPos - n2;

        for (int i = 0; i < n; ++i) {
            out[i] = sampleAt(ch, startIdx + i);
        }

        const auto& wShort = mdctShort.slopeWindow();
        const auto& wLong = mdctLong.slopeWindow();

        if (!blockFlag) {
            for (int i = 0; i < n2; ++i) {
                out[i] *= wShort[static_cast<size_t>(i)];
                out[n - 1 - i] *= wShort[static_cast<size_t>(i)];
            }
            return;
        }

        // Long block left half:
        if (!prevFlag) {
            const int leftStart = kLongN / 4 - kShortN / 4;
            const int leftEnd = kLongN / 4 + kShortN / 4;
            for (int i = 0; i < leftStart; ++i) out[i] = 0.0f;
            for (int i = 0; i < kShortN / 2; ++i) {
                out[leftStart + i] *= wShort[static_cast<size_t>(i)];
            }
            (void)leftEnd; // [leftEnd .. n2) has gain 1.0
        } else {
            for (int i = 0; i < n2; ++i) {
                out[i] *= wLong[static_cast<size_t>(i)];
            }
        }

        // Long block right half:
        if (!nextFlag) {
            const int rightStart = 3 * kLongN / 4 - kShortN / 4;
            const int rightEnd = 3 * kLongN / 4 + kShortN / 4;
            for (int i = 0; i < kShortN / 2; ++i) {
                out[rightStart + i] *= wShort[static_cast<size_t>(kShortN / 2 - 1 - i)];
            }
            for (int i = rightEnd; i < n; ++i) out[i] = 0.0f;
        } else {
            for (int i = 0; i < n2; ++i) {
                out[n - 1 - i] *= wLong[static_cast<size_t>(i)];
            }
        }
    }

    // Fit and bitstream-encode Floor 1 for one channel, outputting the EXACT decoded
    // floor curve in `outFloor[0..halfN-1]` so residue division matches the decoder bit-for-bit.
    // Returns false if the channel is completely silent (nonzero flag = 0).
    bool encodeFloor1(BitWriter& bw, const Floor1Spec& spec, const float* spectrum,
                      float* outFloor) const {
        const int halfN = spec.halfN;
        const size_t numPts = spec.xList.size();

        // Check channel energy.
        float maxSpec = 0.0f;
        for (int i = 0; i < halfN; ++i) {
            maxSpec = std::max(maxSpec, std::abs(spectrum[i]));
        }
        if (maxSpec < 1e-7f) {
            bw.writeBits(0, 1); // nonzero = 0
            std::fill(outFloor, outFloor + halfN, 0.0f);
            return false;
        }

        bw.writeBits(1, 1); // nonzero = 1

        // Estimate smooth target amplitude at each anchor X_list[i] via geometric/RMS
        // blend, then apply Bark-domain upward & broadband simultaneous masking so
        // inaudible -65 dB HF noise floors are masked rather than wasting bits.
        std::vector<float> anchorEnv(numPts, 0.0f);
        std::vector<float> anchorFreq(numPts, 0.0f);
        float maxAnchorRms = 0.0f;
        for (size_t sIdx = 0; sIdx < numPts; ++sIdx) {
            const int idx = spec.sortOrder[sIdx];
            const int x = spec.xList[static_cast<size_t>(idx)];
            const int xPrev = (sIdx > 0)
                ? spec.xList[static_cast<size_t>(spec.sortOrder[sIdx - 1])]
                : 0;
            const int xNext = (sIdx + 1 < numPts)
                ? spec.xList[static_cast<size_t>(spec.sortOrder[sIdx + 1])]
                : halfN;

            const int lo = std::clamp((xPrev + x) / 2, 0, halfN - 1);
            const int hi = std::clamp((x + xNext + 1) / 2, lo + 1, halfN);

            double sumSq = 0.0;
            double sumLog = 0.0;
            const int count = hi - lo;
            for (int k = lo; k < hi; ++k) {
                const float a = std::abs(spectrum[k]);
                sumSq += static_cast<double>(a) * static_cast<double>(a);
            }
            const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(count)));
            if (rms > maxAnchorRms) maxAnchorRms = rms;
            const float logFloor = std::max(rms * 0.08f, 1e-8f);
            for (int k = lo; k < hi; ++k) {
                const float a = std::max(std::abs(spectrum[k]), logFloor);
                sumLog += std::log(static_cast<double>(a));
            }
            const float geom = static_cast<float>(std::exp(sumLog / static_cast<double>(count)));
            anchorEnv[sIdx] = std::sqrt(geom * rms);
            anchorFreq[sIdx] = (static_cast<float>(x) + 0.5f) *
                               (0.5f * static_cast<float>(sampleRate) / static_cast<float>(halfN));
        }

        // Simultaneous masking spread across sorted Bark anchors:
        //   - Upward masking: -14 dB/anchor at low q -> -24 dB/anchor at high q
        //   - Broadband masking: -38 dB below frame peak band at low q -> -64 dB at high q
        const float upwardMask = std::pow(10.0f, -(14.0f + 10.0f * qualityNorm) * 0.05f);
        const float broadMaskBase = std::pow(10.0f, -(38.0f + 26.0f * qualityNorm) * 0.05f);
        std::vector<int> yTarget(numPts, 0);
        float spreadMask = 0.0f;
        for (size_t sIdx = 0; sIdx < numPts; ++sIdx) {
            const int idx = spec.sortOrder[sIdx];
            const float freqHz = anchorFreq[sIdx];
            const float hfMult = perceptualFloorMultiplier(freqHz);
            const float athAmp = athFloorAmplitude(freqHz, halfN);
            const float broadMask = maxAnchorRms * broadMaskBase * hfMult;
            const float maskedAmp = std::max({
                anchorEnv[sIdx] * floorScaleBias * hfMult,
                spreadMask,
                broadMask,
                athAmp
            });
            spreadMask = std::max(spreadMask * upwardMask, anchorEnv[sIdx] * upwardMask);
            yTarget[static_cast<size_t>(idx)] = ampToFloorIndex(maskedAmp);
        }

        // Write Y[0] and Y[1] (8 bits each since range = 256).
        bw.writeBits(static_cast<uint32_t>(yTarget[0]), 8);
        bw.writeBits(static_cast<uint32_t>(yTarget[1]), 8);

        // Encode anchors 2..numPts-1 in definition order, tracking exact decoder state!
        std::vector<int> finalY(numPts, 0);
        std::vector<bool> step2(numPts, false);
        finalY[0] = yTarget[0];
        finalY[1] = yTarget[1];
        step2[0] = true;
        step2[1] = true;

        const EncCodebook& fb = books[kFloorBookId];
        constexpr int kRange = 256;
        for (size_t i = 2; i < numPts; ++i) {
            const int lo = spec.lowNeighbor[i];
            const int hi = spec.highNeighbor[i];
            const int pred = floor1RenderPoint(
                spec.xList[static_cast<size_t>(lo)], finalY[static_cast<size_t>(lo)],
                spec.xList[static_cast<size_t>(hi)], finalY[static_cast<size_t>(hi)],
                spec.xList[i]);
            const int highroom = kRange - pred;
            const int lowroom = pred;
            const int room = std::min(highroom, lowroom) * 2;

            const int diff = yTarget[i] - pred;
            int sym = 0;
            if (diff == 0) {
                sym = 0;
            } else if (diff > 0) {
                sym = (2 * diff < room) ? (2 * diff) : (diff + lowroom);
            } else {
                const int adiff = -diff;
                sym = (2 * adiff - 1 < room) ? (2 * adiff - 1) : (adiff + highroom - 1);
            }
            sym = std::clamp(sym, 0, kRange - 1);
            fb.writeSymbol(bw, static_cast<uint32_t>(sym));

            if (sym == 0) {
                step2[i] = false;
                finalY[i] = pred;
            } else {
                step2[static_cast<size_t>(lo)] = true;
                step2[static_cast<size_t>(hi)] = true;
                step2[i] = true;
                if (sym >= room) {
                    finalY[i] = (highroom > lowroom)
                        ? (sym - lowroom + pred)
                        : (pred - sym + highroom - 1);
                } else {
                    finalY[i] = (sym & 1)
                        ? (pred - ((sym + 1) >> 1))
                        : (pred + (sym >> 1));
                }
            }
        }

        // Synthesize the EXACT decoded floor curve (identical to vorbis_decoder.cpp).
        int hx = 0;
        int hy = finalY[0];
        for (size_t sIdx = 1; sIdx < numPts; ++sIdx) {
            const int idx = spec.sortOrder[sIdx];
            if (step2[static_cast<size_t>(idx)]) {
                const int x = spec.xList[static_cast<size_t>(idx)];
                const int y = finalY[static_cast<size_t>(idx)];
                floor1RenderLine(hx, hy, x, y, outFloor, halfN);
                hx = x;
                hy = y;
            }
        }
        if (hx < halfN) {
            const float v = kFloor1FromDbLookup[std::clamp(hy, 0, 255)];
            for (int x = hx; x < halfN; ++x) outFloor[x] = v;
        }
        return true;
    }

    // Quantize normalized residue and encode via Residue 1.
    void encodeResidue1(BitWriter& bw, int halfN, int endBin, int partSize,
                        const std::vector<bool>& channelActive) {
        int activeCh[8];
        int chCount = 0;
        for (int ch = 0; ch < channels && chCount < 8; ++ch) {
            if (channelActive[static_cast<size_t>(ch)]) activeCh[chCount++] = ch;
        }
        if (chCount == 0) return;

        const int numParts = endBin / partSize;
        const int cutoffBin = std::clamp(
            static_cast<int>(std::round(static_cast<float>(halfN) * cutoffRatio)),
            partSize, endBin);
        const float invStep = 1.0f / actualBaseStep;
        const float hzPerBin = 0.5f * static_cast<float>(sampleRate) / static_cast<float>(halfN);

        // 1. Normalize spectrum by Floor 1 curve per active channel.
        normResScratch.resize(static_cast<size_t>(chCount));
        for (int ci = 0; ci < chCount; ++ci) {
            const int ch = activeCh[ci];
            const auto& spec = mdctBins[static_cast<size_t>(ch)];
            const auto& fl = floorCurves[static_cast<size_t>(ch)];
            auto& nr = normResScratch[static_cast<size_t>(ci)];
            nr.assign(static_cast<size_t>(endBin), 0.0f);
            for (int k = 0; k < cutoffBin; ++k) {
                const float f = fl[static_cast<size_t>(k)];
                if (f > 1e-12f) {
                    nr[static_cast<size_t>(k)] = spec[static_cast<size_t>(k)] / f;
                }
            }
        }

        // 1b. Forward square-polar stereo coupling in the NORMALIZED residue domain
        //     (exact inverse of Vorbis I spec §4.3.4, which uncouples BEFORE dot-product with Floor 1!).
        const bool coupledPair = (useCoupling && chCount == 2 && activeCh[0] == 0 && activeCh[1] == 1);
        if (coupledPair) {
            auto& L = normResScratch[0];
            auto& R = normResScratch[1];
            for (int k = 0; k < cutoffBin; ++k) {
                const float l = L[static_cast<size_t>(k)];
                const float r = R[static_cast<size_t>(k)];
                float m = 0.0f;
                float a = 0.0f;
                if (std::abs(l) >= std::abs(r)) {
                    m = l;
                    a = (l > 0.0f) ? (l - r) : (r - l);
                } else {
                    m = r;
                    a = (r > 0.0f) ? (l - r) : (r - l);
                }
                L[static_cast<size_t>(k)] = m;
                R[static_cast<size_t>(k)] = a;
            }
        }

        // 1c. Unbiased dead-zone quantization: [-dz, +dz) -> 0, otherwise nearest integer.
        quantRes.resize(static_cast<size_t>(chCount));
        classesScratch.resize(static_cast<size_t>(chCount));

        for (int ci = 0; ci < chCount; ++ci) {
            auto& qv = quantRes[static_cast<size_t>(ci)];
            qv.assign(static_cast<size_t>(endBin), 0);
            classesScratch[static_cast<size_t>(ci)].assign(static_cast<size_t>(numParts), 0);
            const auto& nr = normResScratch[static_cast<size_t>(ci)];
            const bool isAngleCh = (coupledPair && ci == 1);
            const float angleRelax = 1.0f - 0.78f * qualityNorm;

            const float maxQuantF = static_cast<float>(kMaxQuantAbs);
            for (int k = 0; k < cutoffBin; ++k) {
                const float scaled = nr[static_cast<size_t>(k)] * invStep;
                const float absS = std::abs(scaled);
                float dz = deadZone;
                if (isAngleCh) {
                    const float fHz = (static_cast<float>(k) + 0.5f) * hzPerBin;
                    if (fHz > 5000.0f) {
                        const float hf = std::min((fHz - 5000.0f) / 10000.0f, 1.0f);
                        dz = std::min(0.90f, deadZone + 0.22f * hf * angleRelax);
                    }
                }
                int q = 0;
                if (std::isfinite(absS) && absS >= dz) {
                    const float rounded = std::min(std::max(1.0f, std::floor(absS + 0.5f)), maxQuantF);
                    q = static_cast<int>(rounded);
                    if (scaled < 0.0f) q = -q;
                }
                qv[static_cast<size_t>(k)] = std::clamp(q, -kMaxQuantAbs, kMaxQuantAbs);
            }
        }

        // Enforce exact square-polar coupling geometric invariant:
        // Since |L| <= |M| and |R| <= |M|, |A| = |L - R| <= 2*|M|.
        if (coupledPair) {
            auto& qM = quantRes[0];
            auto& qA = quantRes[1];
            for (int k = 0; k < cutoffBin; ++k) {
                const int m = qM[static_cast<size_t>(k)];
                if (m == 0) {
                    qA[static_cast<size_t>(k)] = 0;
                } else {
                    const int limit = 2 * std::abs(m);
                    qA[static_cast<size_t>(k)] = std::clamp(qA[static_cast<size_t>(k)], -limit, limit);
                }
            }
        }

        // Partition class selection + lazy mixed-radix decomposition ONLY for classes >= 4.
        bool hasHighClass = false;
        for (int ci = 0; ci < chCount; ++ci) {
            const auto& qv = quantRes[static_cast<size_t>(ci)];
            for (int p = 0; p < numParts; ++p) {
                const int base = p * partSize;
                int maxAbs = 0;
                for (int i = 0; i < partSize; ++i) {
                    const int a = std::abs(qv[static_cast<size_t>(base + i)]);
                    if (a > maxAbs) maxAbs = a;
                }
                int cls = 0;
                while (cls < kNumResidueClasses - 1 && maxAbs > kClassMaxVal[cls]) {
                    ++cls;
                }
                if (cls >= 4) hasHighClass = true;
                classesScratch[static_cast<size_t>(ci)][static_cast<size_t>(p)] = cls;
            }
        }

        if (hasHighClass) {
            digitsScratch.resize(static_cast<size_t>(chCount));
            for (int ci = 0; ci < chCount; ++ci) {
                auto& chDig = digitsScratch[static_cast<size_t>(ci)];
                chDig.resize(static_cast<size_t>(endBin) * kNumResiduePasses);
                const auto& qv = quantRes[static_cast<size_t>(ci)];
                for (int p = 0; p < numParts; ++p) {
                    if (classesScratch[static_cast<size_t>(ci)][static_cast<size_t>(p)] < 4) continue;
                    const int base = p * partSize;
                    for (int i = 0; i < partSize; ++i) {
                        encodeMixedRadix(
                            qv[static_cast<size_t>(base + i)],
                            &chDig[static_cast<size_t>(base + i) * kNumResiduePasses]);
                    }
                }
            }
        }

        // 2. Write Residue 1 passes (spec section 8.6.2):
        const EncCodebook& classBook = books[kClassBookId];
        constexpr int kCpw = 2;
        const int maxPasses = hasHighClass ? kNumResiduePasses : 1;

        for (int pass = 0; pass < maxPasses; ++pass) {
            int p = 0;
            while (p < numParts) {
                if (pass == 0) {
                    for (int ci = 0; ci < chCount; ++ci) {
                        const int c0 = classesScratch[static_cast<size_t>(ci)][static_cast<size_t>(p)];
                        const int c1 = (p + 1 < numParts)
                            ? classesScratch[static_cast<size_t>(ci)][static_cast<size_t>(p + 1)]
                            : 0;
                        const uint32_t cw = static_cast<uint32_t>(c0 * kNumResidueClasses + c1);
                        classBook.writeSymbol(bw, cw);
                    }
                }

                for (int k = 0; k < kCpw && p < numParts; ++k, ++p) {
                    for (int ci = 0; ci < chCount; ++ci) {
                        const int cls = classesScratch[static_cast<size_t>(ci)][static_cast<size_t>(p)];
                        if ((kClassCascade[cls] & (1u << pass)) == 0) continue;

                        const uint8_t bookId = kClassPassBook[cls][pass];
                        const EncCodebook& vq = books[bookId];
                        const int dim = static_cast<int>(vq.dimensions);
                        const uint32_t radix = static_cast<uint32_t>(vq.multiplicands.size());
                        const int base = p * partSize;

                        if (cls <= 3) {
                            // Direct single-pass VQ (pass == 0): shift q by halfR directly!
                            const int halfR = static_cast<int>(radix >> 1);
                            const auto& qv = quantRes[static_cast<size_t>(ci)];
                            for (int offset = 0; offset < partSize; offset += dim) {
                                int coords[4];
                                for (int d = 0; d < dim; ++d) {
                                    coords[d] = qv[static_cast<size_t>(base + offset + d)] + halfR;
                                }
                                vq.writeSymbol(bw, packRadixSymbol(coords, dim, radix));
                            }
                        } else {
                            // Multi-pass mixed-radix VQ for high-dynamic-range partitions (cls 4..7).
                            const auto& chDig = digitsScratch[static_cast<size_t>(ci)];
                            for (int offset = 0; offset < partSize; offset += dim) {
                                int coords[2];
                                for (int d = 0; d < dim; ++d) {
                                    coords[d] = chDig[static_cast<size_t>(base + offset + d) * kNumResiduePasses + pass];
                                }
                                vq.writeSymbol(bw, packRadixSymbol(coords, dim, radix));
                            }
                        }
                    }
                }
            }
        }
    }

    // Encode one Vorbis audio packet at `centerPos` with `(blockFlag, prevFlag, nextFlag)`.
    std::vector<uint8_t> encodeAudioPacket(int64_t centerPos, int blockFlag,
                                           int prevFlag, int nextFlag) {
        const int n = blockFlag ? kLongN : kShortN;
        const int halfN = n / 2;
        const int partSize = blockFlag ? kLongPartSize : kShortPartSize;
        const Floor1Spec& floorSpec = blockFlag ? floorLong : floorShort;
        const detail::VorbisMdctPlan& mdct = blockFlag ? mdctLong : mdctShort;

        windowed.resize(static_cast<size_t>(n));
        mdctBins.resize(static_cast<size_t>(channels));
        floorCurves.resize(static_cast<size_t>(channels));

        // 1. Window + Forward MDCT per channel.
        for (int ch = 0; ch < channels; ++ch) {
            applyWindow(ch, centerPos, blockFlag, prevFlag, nextFlag, windowed.data());
            mdctBins[static_cast<size_t>(ch)].resize(static_cast<size_t>(halfN));
            floorCurves[static_cast<size_t>(ch)].resize(static_cast<size_t>(halfN));
            mdct.forward(windowed.data(), mdctBins[static_cast<size_t>(ch)].data(),
                         scratchRe, scratchIm);
        }

        // 2. Bitstream packet header:
        //    packet_type = 0 (1 bit)
        //    mode_number (1 bit: 0=short, 1=long)
        //    if long: prev_window_flag (1 bit), next_window_flag (1 bit)
        BitWriter bw;
        bw.writeBits(0, 1);
        bw.writeBits(static_cast<uint32_t>(blockFlag), 1);
        if (blockFlag) {
            bw.writeBits(static_cast<uint32_t>(prevFlag), 1);
            bw.writeBits(static_cast<uint32_t>(nextFlag), 1);
        }

        // 4. Encode Floor 1 per channel.
        std::vector<bool> chActive(static_cast<size_t>(channels), false);
        for (int ch = 0; ch < channels; ++ch) {
            chActive[static_cast<size_t>(ch)] = encodeFloor1(
                bw, floorSpec,
                mdctBins[static_cast<size_t>(ch)].data(),
                floorCurves[static_cast<size_t>(ch)].data());
        }

        // Vorbis I spec: if coupled channels have one active and one inactive,
        // both channels are considered active during residue coding!
        if (useCoupling && (chActive[0] || chActive[1])) {
            chActive[0] = true;
            chActive[1] = true;
        }

        // 5. Encode Residue 1 for all active channels.
        const int endBin = blockFlag ? longEndBin : shortEndBin;
        encodeResidue1(bw, halfN, endBin, partSize, chActive);

        return bw.takeBytes();
    }

    void trimConsumedPcm() {
        // Keep at least kLongN samples behind currCenter; compact in batches
        // to avoid frequent front-erases on large buffers.
        const int64_t keepFrom = currCenter - kLongN;
        if (keepFrom >= pcmBaseIndex + kLongN * 2) {
            const size_t drop = static_cast<size_t>(keepFrom - pcmBaseIndex);
            for (int ch = 0; ch < channels; ++ch) {
                auto& v = pcm[static_cast<size_t>(ch)];
                if (drop < v.size()) {
                    v.erase(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(drop));
                } else {
                    v.clear();
                }
            }
            pcmBaseIndex += static_cast<int64_t>(drop);
        }
    }

    Expected<bool, AudioError> pumpFrames(bool flushing, std::vector<uint8_t>& outBytes) {
        // We need enough lookahead past currCenter to window the current frame
        // AND inspect the next candidate center for transient detection.
        while (true) {
            const int currN = currBlockFlag ? kLongN : kShortN;
            const int64_t neededEnd = currCenter + kLongN + 512;
            if (!flushing && totalInputFrames < neededEnd) {
                break;
            }
            if (flushing && hasPrevFrame && granulePos >= totalInputFrames) {
                break;
            }

            // Decide next block flag via transient lookahead.
            const int64_t nextProbeCenter = currCenter + currN / 4 + kLongN / 4;
            int nextFlag = 1;
            if (!flushing || nextProbeCenter < totalInputFrames) {
                nextFlag = decideBlockFlag(nextProbeCenter);
            }

            const int prevFlagToWrite = hasPrevFrame ? prevBlockFlag : currBlockFlag;
            const int hop = hasPrevFrame
                ? ((prevBlockFlag ? kLongN : kShortN) / 4 + currN / 4)
                : 0;
            const int64_t nextGranule = granulePos + hop;
            const bool isFinalEos = flushing && (nextGranule >= totalInputFrames);
            const uint64_t pageGranule = isFinalEos
                ? static_cast<uint64_t>(std::max<int64_t>(0, totalInputFrames))
                : static_cast<uint64_t>(nextGranule);

            auto packet = encodeAudioPacket(currCenter, currBlockFlag, prevFlagToWrite, nextFlag);
            auto wr = muxer.writePacket(packet, pageGranule, false, isFinalEos, outBytes);
            if (!wr) return Unexpected(wr.error());

            granulePos = nextGranule;
            hasPrevFrame = true;
            prevBlockFlag = currBlockFlag;
            currBlockFlag = nextFlag;
            const int nextN = currBlockFlag ? kLongN : kShortN;
            currCenter += currN / 4 + nextN / 4;

            trimConsumedPcm();
            if (isFinalEos) break;
        }
        return true;
    }
};

VorbisStreamEncoder::VorbisStreamEncoder() : impl_(std::make_unique<Impl>()) {}
VorbisStreamEncoder::~VorbisStreamEncoder() = default;
VorbisStreamEncoder::VorbisStreamEncoder(VorbisStreamEncoder&&) noexcept = default;
VorbisStreamEncoder& VorbisStreamEncoder::operator=(VorbisStreamEncoder&&) noexcept = default;

Expected<std::vector<uint8_t>, AudioError> VorbisStreamEncoder::open(
    int sampleRateHz,
    int channelCount,
    const VorbisEncodeOptions& options,
    const AudioMetadata* metadata) {
    if (sampleRateHz < 8000 || sampleRateHz > 192000) {
        return makeUnexpected(AudioError{
            "Vorbis encoder requires sampleRateHz in [8000, 192000]", 0});
    }
    if (channelCount < 1 || channelCount > 8) {
        return makeUnexpected(AudioError{
            "Vorbis encoder supports 1 to 8 channels", 0});
    }

    reset();
    impl_->sampleRate = sampleRateHz;
    impl_->channels = channelCount;
    impl_->options = options;
    impl_->useCoupling = (channelCount == 2 && options.enableCoupling);
    impl_->configureQuality();
    impl_->mdctShort.init(kShortN);
    impl_->mdctLong.init(kLongN);
    impl_->buildFloors();
    impl_->buildCodebooks();

    const uint32_t serial = options.serialNumber != 0 ? options.serialNumber : 0x564F5242u;
    impl_->muxer.beginStream(serial);

    impl_->pcm.assign(static_cast<size_t>(channelCount),
                      std::vector<float>(static_cast<size_t>(Impl::kLeftPad), 0.0f));
    impl_->pcmBaseIndex = -Impl::kLeftPad;
    impl_->totalInputFrames = 0;
    impl_->hasPrevFrame = false;
    impl_->prevBlockFlag = 1;
    impl_->currBlockFlag = 1;
    impl_->currCenter = 0;
    impl_->granulePos = 0;
    impl_->open = true;

    std::vector<uint8_t> headerPages;
    // Packet 0: ID header on its own BOS Ogg page (RFC 3533 requirement).
    auto idPacket = impl_->buildIdHeaderPacket();
    auto w0 = impl_->muxer.writePacket(idPacket, 0, true, false, headerPages);
    if (!w0) return Unexpected(w0.error());

    // Packet 1: Vorbis Comment header.
    AudioMetadata emptyMeta;
    auto commentRes = ogg::buildVorbisCommentPacket(
        metadata ? *metadata : emptyMeta,
        ogg::VorbisCommentFraming::Vorbis,
        "audio-io Vorbis 1.0");
    if (!commentRes) return Unexpected(commentRes.error());
    auto w1 = impl_->muxer.writePacket(*commentRes, 0, false, false, headerPages);
    if (!w1) return Unexpected(w1.error());

    // Packet 2: Setup header (granulePos = 0, completes header pages).
    auto setupPacket = impl_->buildSetupHeaderPacket();
    auto w2 = impl_->muxer.writePacket(setupPacket, 0, false, false, headerPages);
    if (!w2) return Unexpected(w2.error());

    return headerPages;
}

Expected<std::vector<uint8_t>, AudioError> VorbisStreamEncoder::encodeChunk(
    const float* interleavedPcm,
    size_t sampleFrameCount) {
    if (!impl_->open) {
        return makeUnexpected(AudioError{
            "VorbisStreamEncoder is not open", 0});
    }
    if (sampleFrameCount == 0) {
        return std::vector<uint8_t>{};
    }
    if (!interleavedPcm) {
        return makeUnexpected(AudioError{
            "Null PCM pointer passed to VorbisStreamEncoder::encodeChunk", 0});
    }

    const int chCount = impl_->channels;
    std::vector<uint8_t> outBytes;
    constexpr size_t kMaxSliceFrames = 16384;
    size_t offset = 0;
    while (offset < sampleFrameCount) {
        const size_t slice = std::min(kMaxSliceFrames, sampleFrameCount - offset);
        const float* slicePtr = interleavedPcm + offset * static_cast<size_t>(chCount);
        for (int vch = 0; vch < chCount; ++vch) {
            auto& dst = impl_->pcm[static_cast<size_t>(vch)];
            const size_t oldSize = dst.size();
            dst.resize(oldSize + slice);
            const int srcCh = smpteToVorbisChannel(chCount, vch);
            for (size_t f = 0; f < slice; ++f) {
                const float s = slicePtr[f * static_cast<size_t>(chCount) + static_cast<size_t>(srcCh)];
                dst[oldSize + f] = std::isfinite(s) ? std::clamp(s, -16.0f, 16.0f) : 0.0f;
            }
        }
        impl_->totalInputFrames += static_cast<int64_t>(slice);
        auto res = impl_->pumpFrames(false, outBytes);
        if (!res) return Unexpected(res.error());
        offset += slice;
    }
    return outBytes;
}

Expected<std::vector<uint8_t>, AudioError> VorbisStreamEncoder::finish() {
    if (!impl_->open) {
        return makeUnexpected(AudioError{
            "VorbisStreamEncoder is not open", 0});
    }

    std::vector<uint8_t> outBytes;
    // Handle empty audio gracefully: emit one zero-granule EOS frame.
    if (impl_->totalInputFrames == 0) {
        auto pkt = impl_->encodeAudioPacket(0, 0, 0, 0);
        auto wr = impl_->muxer.writePacket(pkt, 0, false, true, outBytes);
        if (!wr) return Unexpected(wr.error());
        impl_->open = false;
        return outBytes;
    }

    auto res = impl_->pumpFrames(true, outBytes);
    if (!res) return Unexpected(res.error());
    impl_->open = false;
    return outBytes;
}

void VorbisStreamEncoder::reset() {
    impl_->open = false;
    impl_->pcm.clear();
    impl_->totalInputFrames = 0;
    impl_->hasPrevFrame = false;
    impl_->granulePos = 0;
}

bool VorbisStreamEncoder::isOpen() const noexcept {
    return impl_->open;
}

Expected<std::vector<uint8_t>, AudioError> VorbisCodec::encode(
    const float* interleavedPcm,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    const VorbisEncodeOptions& options,
    const AudioMetadata* metadata) const {
    if (sampleFrameCount < 0) {
        return makeUnexpected(AudioError{
            "Negative sampleFrameCount passed to VorbisCodec::encode", 0});
    }
    VorbisStreamEncoder enc;
    auto hdr = enc.open(sampleRateHz, channelCount, options, metadata);
    if (!hdr) return Unexpected(hdr.error());

    std::vector<uint8_t> output = std::move(*hdr);
    if (sampleFrameCount > 0) {
        auto body = enc.encodeChunk(interleavedPcm, static_cast<size_t>(sampleFrameCount));
        if (!body) return Unexpected(body.error());
        output.insert(output.end(), body->begin(), body->end());
    }
    auto tail = enc.finish();
    if (!tail) return Unexpected(tail.error());
    output.insert(output.end(), tail->begin(), tail->end());
    return output;
}

} // namespace audio_io::vorbis
