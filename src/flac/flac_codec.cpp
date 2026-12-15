#include "audio_io/flac.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <limits>
#include <numbers>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "flac/flac_simd_avx2.h"
#include "flac/flac_simd_neon.h"
#include "audio_io/ogg.h"

#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)) && defined(AUDIO_IO_HAS_AVX2_FMA)
#include <cpuid.h>
#endif
#endif

namespace audio_io::flac::simd {

bool hasAvx2Fma() noexcept {
#if defined(AUDIO_IO_HAS_AVX2_FMA) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    static const bool supported = []() noexcept -> bool {
        uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
#if defined(_MSC_VER)
        int regs[4]{};
        __cpuid(regs, 0);
        if (regs[0] < 7) return false;
        __cpuid(regs, 1);
        eax = static_cast<uint32_t>(regs[0]);
        ebx = static_cast<uint32_t>(regs[1]);
        ecx = static_cast<uint32_t>(regs[2]);
        edx = static_cast<uint32_t>(regs[3]);
        const bool hasOsxsave = (ecx & (1u << 27)) != 0;
        const bool hasAvx = (ecx & (1u << 28)) != 0;
        const bool hasFma = (ecx & (1u << 12)) != 0;
        if (!hasOsxsave || !hasAvx || !hasFma) return false;
        const uint64_t xcr0 = _xgetbv(0);
        if ((xcr0 & 0x6u) != 0x6u) return false;
        __cpuidex(regs, 7, 0);
        ebx = static_cast<uint32_t>(regs[1]);
        (void)eax; (void)edx;
        return (ebx & (1u << 5)) != 0;
#else
        if (__get_cpuid_max(0, nullptr) < 7) return false;
        __cpuid(1, eax, ebx, ecx, edx);
        const bool hasOsxsave = (ecx & (1u << 27)) != 0;
        const bool hasAvx = (ecx & (1u << 28)) != 0;
        const bool hasFma = (ecx & (1u << 12)) != 0;
        if (!hasOsxsave || !hasAvx || !hasFma) return false;
        uint32_t xcrLo = 0, xcrHi = 0;
        __asm__ volatile("xgetbv" : "=a"(xcrLo), "=d"(xcrHi) : "c"(0));
        if ((xcrLo & 0x6u) != 0x6u) return false;
        __cpuid_count(7, 0, eax, ebx, ecx, edx);
        (void)eax; (void)ecx; (void)edx;
        return (ebx & (1u << 5)) != 0;
#endif
    }();
    return supported;
#else
    return false;
#endif
}

bool hasNeon() noexcept {
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    return true;
#else
    return false;
#endif
}

} // namespace audio_io::flac::simd

namespace audio_io::flac {
namespace {

constexpr uint32_t kMaxMetadataLength = 0xFFFFFF;
constexpr uint32_t kMaxVorbisComments = 65536;
constexpr size_t kMaxPreservedMetadataBytes = 64 * 1024 * 1024;
constexpr size_t kMaxPreservedMetadataBlocks = 4096;
constexpr size_t kMaxOggPacketLength = 64 * 1024 * 1024;
constexpr unsigned kMaxEncodeThreads = 32;
constexpr uint64_t kAutoParallelFrameThreshold = 16;
constexpr uint64_t kInitialDecodeReserveFrames = 4 * 1024 * 1024;
static_assert(kFlacMaximumBlockSize == std::numeric_limits<uint16_t>::max());

struct StreamInfo {
    uint16_t minimumBlockSize = 0;
    uint16_t maximumBlockSize = 0;
    uint32_t minimumFrameSize = 0;
    uint32_t maximumFrameSize = 0;
    uint32_t sampleRate = 0;
    uint8_t channels = 0;
    uint8_t bitsPerSample = 0;
    uint64_t totalSamples = 0;
    std::array<uint8_t, 16> md5{};
};

struct ParsedFile {
    StreamInfo streamInfo;
    FlacMetadata metadata;
    size_t audioOffset = 0;
    size_t preservedMetadataBytes = 0;
    size_t preservedMetadataBlockCount = 0;
    bool hasFrontCover = false;
    bool hasSmallFileIcon = false;
    bool hasFileIcon = false;
    bool foundSeekTable = false;
};

FlacError error(std::string message) {
    return FlacError{std::move(message), 0};
}

class MappedFile {
public:
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    MappedFile(MappedFile&& other) noexcept {
        moveFrom(other);
    }

    MappedFile& operator=(MappedFile&& other) noexcept {
        if (this != &other) {
            close();
            moveFrom(other);
        }
        return *this;
    }

    ~MappedFile() {
        close();
    }

    static Expected<MappedFile, FlacError> open(
        const std::filesystem::path& path) {
        MappedFile file;
#if defined(_WIN32)
        file.fileHandle_ = CreateFileW(
            path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.fileHandle_ == INVALID_HANDLE_VALUE) {
            return makeUnexpected(FlacError{
                "Unable to open FLAC file", static_cast<int>(GetLastError())});
        }
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file.fileHandle_, &length)) {
            return makeUnexpected(FlacError{
                "Invalid FLAC file size", static_cast<int>(GetLastError())});
        }
        if (length.QuadPart < 0
            || static_cast<uint64_t>(length.QuadPart)
                > std::numeric_limits<size_t>::max()) {
            return makeUnexpected(error("Invalid FLAC file size"));
        }
        file.size_ = static_cast<size_t>(length.QuadPart);
        if (file.size_ == 0) return file;
        file.mappingHandle_ = CreateFileMappingW(
            file.fileHandle_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (file.mappingHandle_ == nullptr) {
            return makeUnexpected(FlacError{
                "Unable to map FLAC file", static_cast<int>(GetLastError())});
        }
        file.data_ = static_cast<const uint8_t*>(
            MapViewOfFile(file.mappingHandle_, FILE_MAP_READ, 0, 0, 0));
        if (file.data_ == nullptr) {
            return makeUnexpected(FlacError{
                "Unable to read mapped FLAC file", static_cast<int>(GetLastError())});
        }
#else
        file.fileDescriptor_ = ::open(path.c_str(), O_RDONLY);
        if (file.fileDescriptor_ < 0) {
            return makeUnexpected(FlacError{"Unable to open FLAC file", errno});
        }
        struct stat status {};
        if (::fstat(file.fileDescriptor_, &status) != 0) {
            return makeUnexpected(FlacError{"Invalid FLAC file size", errno});
        }
        if (status.st_size < 0
            || static_cast<uint64_t>(status.st_size)
                > std::numeric_limits<size_t>::max()) {
            return makeUnexpected(error("Invalid FLAC file size"));
        }
        file.size_ = static_cast<size_t>(status.st_size);
        if (file.size_ == 0) return file;
        void* mapping = ::mmap(
            nullptr, file.size_, PROT_READ, MAP_PRIVATE, file.fileDescriptor_, 0);
        if (mapping == MAP_FAILED) {
            return makeUnexpected(FlacError{"Unable to map FLAC file", errno});
        }
        file.data_ = static_cast<const uint8_t*>(mapping);
#endif
        return file;
    }

    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }

private:
    void close() noexcept {
#if defined(_WIN32)
        if (data_ != nullptr) UnmapViewOfFile(data_);
        if (mappingHandle_ != nullptr) CloseHandle(mappingHandle_);
        if (fileHandle_ != INVALID_HANDLE_VALUE) CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
        mappingHandle_ = nullptr;
#else
        if (data_ != nullptr) ::munmap(const_cast<uint8_t*>(data_), size_);
        if (fileDescriptor_ >= 0) ::close(fileDescriptor_);
        fileDescriptor_ = -1;
#endif
        data_ = nullptr;
        size_ = 0;
    }

    void moveFrom(MappedFile& other) noexcept {
#if defined(_WIN32)
        fileHandle_ = other.fileHandle_;
        mappingHandle_ = other.mappingHandle_;
        other.fileHandle_ = INVALID_HANDLE_VALUE;
        other.mappingHandle_ = nullptr;
#else
        fileDescriptor_ = other.fileDescriptor_;
        other.fileDescriptor_ = -1;
#endif
        data_ = other.data_;
        size_ = other.size_;
        other.data_ = nullptr;
        other.size_ = 0;
    }

#if defined(_WIN32)
    HANDLE fileHandle_ = INVALID_HANDLE_VALUE;
    HANDLE mappingHandle_ = nullptr;
#else
    int fileDescriptor_ = -1;
#endif
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
};

class Md5Context {
public:
    void update(const uint8_t* data, size_t size) {
        byteCount_ += size;
        if (buffered_ != 0) {
            const size_t take = std::min(size, 64 - buffered_);
            std::memcpy(buffer_.data() + buffered_, data, take);
            buffered_ += take;
            data += take;
            size -= take;
            if (buffered_ == 64) {
                processBlock(buffer_.data());
                buffered_ = 0;
            }
        }
        while (size >= 64) {
            processBlock(data);
            data += 64;
            size -= 64;
        }
        if (size != 0) {
            std::memcpy(buffer_.data(), data, size);
            buffered_ = size;
        }
    }

    std::array<uint8_t, 16> finish() {
        const uint64_t bitCount = byteCount_ * 8;
        std::array<uint8_t, 64> padding{};
        padding[0] = 0x80;
        const size_t paddingLength = buffered_ < 56
            ? 56 - buffered_ : 120 - buffered_;
        update(padding.data(), paddingLength);
        std::array<uint8_t, 8> lengthBytes{};
        for (size_t i = 0; i < lengthBytes.size(); ++i) {
            lengthBytes[i] = static_cast<uint8_t>(bitCount >> (i * 8));
        }
        update(lengthBytes.data(), lengthBytes.size());

        std::array<uint8_t, 16> digest{};
        for (size_t word = 0; word < state_.size(); ++word) {
            digest[word * 4 + 0] = static_cast<uint8_t>(state_[word]);
            digest[word * 4 + 1] = static_cast<uint8_t>(state_[word] >> 8);
            digest[word * 4 + 2] = static_cast<uint8_t>(state_[word] >> 16);
            digest[word * 4 + 3] = static_cast<uint8_t>(state_[word] >> 24);
        }
        return digest;
    }

private:
    static inline uint32_t rotl(uint32_t v, unsigned s) noexcept {
        return (v << s) | (v >> (32u - s));
    }

    void processBlock(const uint8_t* data) noexcept {
        uint32_t m[16];
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
        std::memcpy(m, data, 64);
#else
        for (size_t i = 0; i < 16; ++i) {
            m[i] = static_cast<uint32_t>(data[i * 4])
                | (static_cast<uint32_t>(data[i * 4 + 1]) << 8)
                | (static_cast<uint32_t>(data[i * 4 + 2]) << 16)
                | (static_cast<uint32_t>(data[i * 4 + 3]) << 24);
        }
#endif
        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];

        auto r1 = [](uint32_t& a, uint32_t b, uint32_t c, uint32_t d,
                     uint32_t x, unsigned s, uint32_t t) noexcept {
            a = b + rotl(a + ((b & c) | (~b & d)) + x + t, s);
        };
        auto r2 = [](uint32_t& a, uint32_t b, uint32_t c, uint32_t d,
                     uint32_t x, unsigned s, uint32_t t) noexcept {
            a = b + rotl(a + ((d & b) | (~d & c)) + x + t, s);
        };
        auto r3 = [](uint32_t& a, uint32_t b, uint32_t c, uint32_t d,
                     uint32_t x, unsigned s, uint32_t t) noexcept {
            a = b + rotl(a + (b ^ c ^ d) + x + t, s);
        };
        auto r4 = [](uint32_t& a, uint32_t b, uint32_t c, uint32_t d,
                     uint32_t x, unsigned s, uint32_t t) noexcept {
            a = b + rotl(a + (c ^ (b | ~d)) + x + t, s);
        };

        r1(a, b, c, d, m[ 0],  7, 0xD76AA478u); r1(d, a, b, c, m[ 1], 12, 0xE8C7B756u);
        r1(c, d, a, b, m[ 2], 17, 0x242070DBu); r1(b, c, d, a, m[ 3], 22, 0xC1BDCEEEu);
        r1(a, b, c, d, m[ 4],  7, 0xF57C0FAFu); r1(d, a, b, c, m[ 5], 12, 0x4787C62Au);
        r1(c, d, a, b, m[ 6], 17, 0xA8304613u); r1(b, c, d, a, m[ 7], 22, 0xFD469501u);
        r1(a, b, c, d, m[ 8],  7, 0x698098D8u); r1(d, a, b, c, m[ 9], 12, 0x8B44F7AFu);
        r1(c, d, a, b, m[10], 17, 0xFFFF5BB1u); r1(b, c, d, a, m[11], 22, 0x895CD7BEu);
        r1(a, b, c, d, m[12],  7, 0x6B901122u); r1(d, a, b, c, m[13], 12, 0xFD987193u);
        r1(c, d, a, b, m[14], 17, 0xA679438Eu); r1(b, c, d, a, m[15], 22, 0x49B40821u);

        r2(a, b, c, d, m[ 1],  5, 0xF61E2562u); r2(d, a, b, c, m[ 6],  9, 0xC040B340u);
        r2(c, d, a, b, m[11], 14, 0x265E5A51u); r2(b, c, d, a, m[ 0], 20, 0xE9B6C7AAu);
        r2(a, b, c, d, m[ 5],  5, 0xD62F105Du); r2(d, a, b, c, m[10],  9, 0x02441453u);
        r2(c, d, a, b, m[15], 14, 0xD8A1E681u); r2(b, c, d, a, m[ 4], 20, 0xE7D3FBC8u);
        r2(a, b, c, d, m[ 9],  5, 0x21E1CDE6u); r2(d, a, b, c, m[14],  9, 0xC33707D6u);
        r2(c, d, a, b, m[ 3], 14, 0xF4D50D87u); r2(b, c, d, a, m[ 8], 20, 0x455A14EDu);
        r2(a, b, c, d, m[13],  5, 0xA9E3E905u); r2(d, a, b, c, m[ 2],  9, 0xFCEFA3F8u);
        r2(c, d, a, b, m[ 7], 14, 0x676F02D9u); r2(b, c, d, a, m[12], 20, 0x8D2A4C8Au);

        r3(a, b, c, d, m[ 5],  4, 0xFFFA3942u); r3(d, a, b, c, m[ 8], 11, 0x8771F681u);
        r3(c, d, a, b, m[11], 16, 0x6D9D6122u); r3(b, c, d, a, m[14], 23, 0xFDE5380Cu);
        r3(a, b, c, d, m[ 1],  4, 0xA4BEEA44u); r3(d, a, b, c, m[ 4], 11, 0x4BDECFA9u);
        r3(c, d, a, b, m[ 7], 16, 0xF6BB4B60u); r3(b, c, d, a, m[10], 23, 0xBEBFBC70u);
        r3(a, b, c, d, m[13],  4, 0x289B7EC6u); r3(d, a, b, c, m[ 0], 11, 0xEAA127FAu);
        r3(c, d, a, b, m[ 3], 16, 0xD4EF3085u); r3(b, c, d, a, m[ 6], 23, 0x04881D05u);
        r3(a, b, c, d, m[ 9],  4, 0xD9D4D039u); r3(d, a, b, c, m[12], 11, 0xE6DB99E5u);
        r3(c, d, a, b, m[15], 16, 0x1FA27CF8u); r3(b, c, d, a, m[ 2], 23, 0xC4AC5665u);

        r4(a, b, c, d, m[ 0],  6, 0xF4292244u); r4(d, a, b, c, m[ 7], 10, 0x432AFF97u);
        r4(c, d, a, b, m[14], 15, 0xAB9423A7u); r4(b, c, d, a, m[ 5], 21, 0xFC93A039u);
        r4(a, b, c, d, m[12],  6, 0x655B59C3u); r4(d, a, b, c, m[ 3], 10, 0x8F0CCC92u);
        r4(c, d, a, b, m[10], 15, 0xFFEFF47Du); r4(b, c, d, a, m[ 1], 21, 0x85845DD1u);
        r4(a, b, c, d, m[ 8],  6, 0x6FA87E4Fu); r4(d, a, b, c, m[15], 10, 0xFE2CE6E0u);
        r4(c, d, a, b, m[ 6], 15, 0xA3014314u); r4(b, c, d, a, m[13], 21, 0x4E0811A1u);
        r4(a, b, c, d, m[ 4],  6, 0xF7537E82u); r4(d, a, b, c, m[11], 10, 0xBD3AF235u);
        r4(c, d, a, b, m[ 2], 15, 0x2AD7D2BBu); r4(b, c, d, a, m[ 9], 21, 0xEB86D391u);

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
    }

    std::array<uint32_t, 4> state_{
        0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u
    };
    std::array<uint8_t, 64> buffer_{};
    size_t buffered_ = 0;
    uint64_t byteCount_ = 0;
};

class PcmMd5Writer {
public:
    PcmMd5Writer(Md5Context& digest, unsigned bitDepth)
        : digest_(digest), bytesPerSample_((bitDepth + 7) / 8) {}

    void append(int32_t sample) {
        const uint32_t value = static_cast<uint32_t>(sample);
        if (buffered_ + bytesPerSample_ > buffer_.size()) {
            digest_.update(buffer_.data(), buffered_);
            buffered_ = 0;
        }
        uint8_t* dst = buffer_.data() + buffered_;
        if (bytesPerSample_ == 2) {
            dst[0] = static_cast<uint8_t>(value);
            dst[1] = static_cast<uint8_t>(value >> 8);
            buffered_ += 2;
        } else if (bytesPerSample_ == 3) {
            dst[0] = static_cast<uint8_t>(value);
            dst[1] = static_cast<uint8_t>(value >> 8);
            dst[2] = static_cast<uint8_t>(value >> 16);
            buffered_ += 3;
        } else if (bytesPerSample_ == 1) {
            dst[0] = static_cast<uint8_t>(value);
            buffered_ += 1;
        } else {
            dst[0] = static_cast<uint8_t>(value);
            dst[1] = static_cast<uint8_t>(value >> 8);
            dst[2] = static_cast<uint8_t>(value >> 16);
            dst[3] = static_cast<uint8_t>(value >> 24);
            buffered_ += 4;
        }
    }

    void appendBatch(const int32_t* samples, size_t count) {
        size_t i = 0;
        if (bytesPerSample_ == 2) {
#if defined(AUDIO_IO_HAS_AVX2_FMA)
            const bool useAvx2 = simd::hasAvx2Fma();
#elif defined(AUDIO_IO_HAS_NEON)
            const bool useNeon = simd::hasNeon();
#endif
            while (i < count) {
                const size_t room = (buffer_.size() - buffered_) >> 1;
                if (room == 0) {
                    digest_.update(buffer_.data(), buffered_);
                    buffered_ = 0;
                    continue;
                }
                const size_t n = std::min(count - i, room);
                uint8_t* dst = buffer_.data() + buffered_;
#if defined(AUDIO_IO_HAS_AVX2_FMA)
                if (useAvx2 && n >= 16) {
                    simd::packInt32ToLe16Avx2(samples + i, n, dst);
                } else
#elif defined(AUDIO_IO_HAS_NEON)
                if (useNeon && n >= 8) {
                    simd::packInt32ToLe16Neon(samples + i, n, dst);
                } else
#endif
                {
                    for (size_t k = 0; k < n; ++k) {
                        const uint32_t v = static_cast<uint32_t>(samples[i + k]);
                        dst[k * 2 + 0] = static_cast<uint8_t>(v);
                        dst[k * 2 + 1] = static_cast<uint8_t>(v >> 8);
                    }
                }
                buffered_ += n * 2;
                i += n;
            }
        } else if (bytesPerSample_ == 3) {
            while (i < count) {
                const size_t room = (buffer_.size() - buffered_) / 3;
                if (room == 0) {
                    digest_.update(buffer_.data(), buffered_);
                    buffered_ = 0;
                    continue;
                }
                const size_t n = std::min(count - i, room);
                uint8_t* dst = buffer_.data() + buffered_;
                for (size_t k = 0; k < n; ++k) {
                    const uint32_t v = static_cast<uint32_t>(samples[i + k]);
                    dst[k * 3 + 0] = static_cast<uint8_t>(v);
                    dst[k * 3 + 1] = static_cast<uint8_t>(v >> 8);
                    dst[k * 3 + 2] = static_cast<uint8_t>(v >> 16);
                }
                buffered_ += n * 3;
                i += n;
            }
        } else if (bytesPerSample_ == 4) {
            flush();
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
            digest_.update(reinterpret_cast<const uint8_t*>(samples), count * 4);
#else
            for (size_t k = 0; k < count; ++k) append(samples[k]);
#endif
        } else {
            for (size_t k = 0; k < count; ++k) append(samples[k]);
        }
    }

    void flush() {
        if (buffered_ != 0) {
            digest_.update(buffer_.data(), buffered_);
            buffered_ = 0;
        }
    }

private:
    Md5Context& digest_;
    unsigned bytesPerSample_;
    std::array<uint8_t, 8192> buffer_{};
    size_t buffered_ = 0;
};

void updatePcmMd5(Md5Context& digest, const std::vector<int32_t>& samples,
                  unsigned bitDepth) {
    PcmMd5Writer writer(digest, bitDepth);
    writer.appendBatch(samples.data(), samples.size());
    writer.flush();
}

std::array<uint8_t, 16> pcmMd5(const std::vector<int32_t>& samples,
                               unsigned bitDepth) {
    Md5Context digest;
    updatePcmMd5(digest, samples, bitDepth);
    return digest.finish();
}

bool isValidUtf8(std::string_view text) {
    size_t offset = 0;
    while (offset < text.size()) {
        const uint8_t first = static_cast<uint8_t>(text[offset]);
        if (first <= 0x7F) {
            ++offset;
            continue;
        }

        unsigned continuationCount = 0;
        uint32_t codePoint = 0;
        uint32_t minimum = 0;
        if (first >= 0xC2 && first <= 0xDF) {
            continuationCount = 1;
            codePoint = first & 0x1F;
            minimum = 0x80;
        } else if (first >= 0xE0 && first <= 0xEF) {
            continuationCount = 2;
            codePoint = first & 0x0F;
            minimum = 0x800;
        } else if (first >= 0xF0 && first <= 0xF4) {
            continuationCount = 3;
            codePoint = first & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (text.size() - offset - 1 < continuationCount) return false;
        for (unsigned i = 1; i <= continuationCount; ++i) {
            const uint8_t continuation = static_cast<uint8_t>(text[offset + i]);
            if ((continuation & 0xC0) != 0x80) return false;
            codePoint = (codePoint << 6) | (continuation & 0x3F);
        }
        if (codePoint < minimum || codePoint > 0x10FFFF
            || (codePoint >= 0xD800 && codePoint <= 0xDFFF)) {
            return false;
        }
        offset += continuationCount + 1;
    }
    return true;
}

std::string sanitizeUtf8(std::string_view text) {
    if (isValidUtf8(text)) return std::string(text);

    constexpr std::string_view replacement = "\xEF\xBF\xBD";
    std::string sanitized;
    sanitized.reserve(text.size());
    size_t offset = 0;
    while (offset < text.size()) {
        const uint8_t first = static_cast<uint8_t>(text[offset]);
        if (first <= 0x7F) {
            sanitized.push_back(static_cast<char>(first));
            ++offset;
            continue;
        }

        unsigned sequenceLength = 0;
        if (first >= 0xC2 && first <= 0xDF) sequenceLength = 2;
        else if (first >= 0xE0 && first <= 0xEF) sequenceLength = 3;
        else if (first >= 0xF0 && first <= 0xF4) sequenceLength = 4;

        if (sequenceLength != 0 && sequenceLength <= text.size() - offset
            && isValidUtf8(text.substr(offset, sequenceLength))) {
            sanitized.append(text.substr(offset, sequenceLength));
            offset += sequenceLength;
        } else {
            sanitized.append(replacement);
            ++offset;
        }
    }
    return sanitized;
}

uint32_t readLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

uint32_t readBe32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24)
        | (static_cast<uint32_t>(data[1]) << 16)
        | (static_cast<uint32_t>(data[2]) << 8)
        | static_cast<uint32_t>(data[3]);
}

void appendLe32(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>(value));
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value >> 16));
    output.push_back(static_cast<uint8_t>(value >> 24));
}

void appendLe64(std::vector<uint8_t>& output, uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        output.push_back(static_cast<uint8_t>(value >> shift));
    }
}

void appendBe32(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>(value >> 24));
    output.push_back(static_cast<uint8_t>(value >> 16));
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value));
}

void appendBe64(std::vector<uint8_t>& output, uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        output.push_back(static_cast<uint8_t>(value >> shift));
    }
}

void writeBe64At(std::vector<uint8_t>& output, size_t offset, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) {
        output[offset + i] = static_cast<uint8_t>(value >> (56 - i * 8));
    }
}

uint32_t readBe24(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 16)
        | (static_cast<uint32_t>(data[1]) << 8)
        | static_cast<uint32_t>(data[2]);
}

uint16_t readBe16(const uint8_t* data) {
    return static_cast<uint16_t>(
        (static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

uint64_t readBe64(const uint8_t* data) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) {
        value = (value << 8) | data[i];
    }
    return value;
}

void appendBe24(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>(value >> 16));
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value));
}

void appendBe16(std::vector<uint8_t>& output, uint16_t value) {
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value));
}

constexpr std::array<uint8_t, 256> makeCrc8Table() {
    std::array<uint8_t, 256> table{};
    for (size_t i = 0; i < 256; ++i) {
        uint8_t crc = static_cast<uint8_t>(i);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                               : static_cast<uint8_t>(crc << 1);
        }
        table[i] = crc;
    }
    return table;
}

uint8_t crc8(const uint8_t* data, size_t size) noexcept {
    static constexpr auto table = makeCrc8Table();
    uint8_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc = table[crc ^ data[i]];
    }
    return crc;
}

constexpr std::array<std::array<uint16_t, 256>, 8> makeCrc16Slice8Tables() {
    std::array<std::array<uint16_t, 256>, 8> tables{};
    for (size_t i = 0; i < 256; ++i) {
        uint16_t crc = static_cast<uint16_t>(i << 8);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x8005)
                                 : static_cast<uint16_t>(crc << 1);
        }
        tables[0][i] = crc;
    }
    for (size_t s = 1; s < 8; ++s) {
        for (size_t i = 0; i < 256; ++i) {
            const uint16_t prev = tables[s - 1][i];
            tables[s][i] = static_cast<uint16_t>(
                (prev << 8) ^ tables[0][prev >> 8]);
        }
    }
    return tables;
}

uint16_t crc16(const uint8_t* data, size_t size) noexcept {
    static constexpr auto tables = makeCrc16Slice8Tables();
    uint16_t crc = 0;
    size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        const uint8_t b0 = static_cast<uint8_t>((crc >> 8) ^ data[i]);
        const uint8_t b1 = static_cast<uint8_t>((crc & 0xFF) ^ data[i + 1]);
        crc = static_cast<uint16_t>(
            tables[7][b0] ^ tables[6][b1] ^ tables[5][data[i + 2]] ^ tables[4][data[i + 3]]
            ^ tables[3][data[i + 4]] ^ tables[2][data[i + 5]] ^ tables[1][data[i + 6]] ^ tables[0][data[i + 7]]);
    }
    for (; i < size; ++i) {
        crc = static_cast<uint16_t>(
            (crc << 8) ^ tables[0][static_cast<uint8_t>((crc >> 8) ^ data[i])]);
    }
    return crc;
}

class BitWriter {
public:
    void reserveBytes(size_t n) { bytes_.reserve(n); }
    void clear() { bytes_.clear(); acc_ = 0; used_ = 0; }

    inline void write(uint64_t value, unsigned count) {
        if (count == 0) return;
        if (count < 64) {
            value &= (uint64_t{1} << count) - 1;
        }
        if (used_ + count <= 64) {
            acc_ = (count == 64) ? value : ((acc_ << count) | value);
            used_ += count;
            while (used_ >= 32) flush32();
            return;
        }
        const unsigned room = 64 - used_;
        acc_ = (acc_ << room) | (value >> (count - room));
        flush64();
        const unsigned rem = count - room;
        acc_ = value & ((uint64_t{1} << rem) - 1);
        used_ = rem;
        while (used_ >= 32) flush32();
    }

    inline void writeZeros(uint64_t count) {
        while (count >= 32) {
            write(0, 32);
            count -= 32;
        }
        if (count != 0) write(0, static_cast<unsigned>(count));
    }

    inline void writeRice(uint64_t folded, unsigned param, uint64_t mask) {
        const uint64_t q = folded >> param;
        const uint64_t rem = folded & mask;
        if (q + 1 + param <= 32) {
            const uint64_t code = (uint64_t{1} << param) | rem;
            const unsigned total = static_cast<unsigned>(q) + 1 + param;
            acc_ = (acc_ << total) | code;
            used_ += total;
            while (used_ >= 32) flush32();
        } else {
            writeZeros(q);
            write((uint64_t{1} << param) | rem, 1 + param);
        }
    }

    void align() {
        while (used_ >= 8) {
            used_ -= 8;
            bytes_.push_back(static_cast<uint8_t>(acc_ >> used_));
        }
        if (used_ != 0) {
            bytes_.push_back(static_cast<uint8_t>(acc_ << (8 - used_)));
            used_ = 0;
        }
        acc_ = 0;
    }

    std::vector<uint8_t>& bytes() { return bytes_; }
    const std::vector<uint8_t>& bytes() const { return bytes_; }
    size_t bitCount() const { return bytes_.size() * 8 + used_; }

private:
    inline void flush32() {
        used_ -= 32;
        const uint32_t w = static_cast<uint32_t>(acc_ >> used_);
        const size_t sz = bytes_.size();
        bytes_.resize(sz + 4);
        bytes_[sz + 0] = static_cast<uint8_t>(w >> 24);
        bytes_[sz + 1] = static_cast<uint8_t>(w >> 16);
        bytes_[sz + 2] = static_cast<uint8_t>(w >> 8);
        bytes_[sz + 3] = static_cast<uint8_t>(w);
    }

    inline void flush64() {
        const size_t sz = bytes_.size();
        bytes_.resize(sz + 8);
        bytes_[sz + 0] = static_cast<uint8_t>(acc_ >> 56);
        bytes_[sz + 1] = static_cast<uint8_t>(acc_ >> 48);
        bytes_[sz + 2] = static_cast<uint8_t>(acc_ >> 40);
        bytes_[sz + 3] = static_cast<uint8_t>(acc_ >> 32);
        bytes_[sz + 4] = static_cast<uint8_t>(acc_ >> 24);
        bytes_[sz + 5] = static_cast<uint8_t>(acc_ >> 16);
        bytes_[sz + 6] = static_cast<uint8_t>(acc_ >> 8);
        bytes_[sz + 7] = static_cast<uint8_t>(acc_);
        used_ = 0;
    }

    std::vector<uint8_t> bytes_;
    uint64_t acc_ = 0;
    unsigned used_ = 0;
};

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size, size_t bitOffset = 0)
        : data_(data), size_(size) {
        const size_t startByte = bitOffset >> 3;
        const unsigned skipBits = static_cast<unsigned>(bitOffset & 7);
        if (startByte < size_) {
            bytePos_ = startByte;
            refill();
            if (skipBits != 0) {
                cache_ <<= skipBits;
                avail_ -= skipBits;
            }
        } else {
            bytePos_ = size_;
            avail_ = 0;
        }
    }

    static inline uint32_t loadBe32Unaligned(const uint8_t* p) noexcept {
        uint32_t w = 0;
        std::memcpy(&w, p, 4);
#if defined(_MSC_VER)
        return _byteswap_ulong(w);
#elif defined(__GNUC__) || defined(__clang__)
        return __builtin_bswap32(w);
#else
        return (static_cast<uint32_t>(p[0]) << 24)
            | (static_cast<uint32_t>(p[1]) << 16)
            | (static_cast<uint32_t>(p[2]) << 8)
            | static_cast<uint32_t>(p[3]);
#endif
    }

    static inline uint64_t loadBe64Unaligned(const uint8_t* p) noexcept {
        uint64_t w = 0;
        std::memcpy(&w, p, 8);
#if defined(_MSC_VER)
        return _byteswap_uint64(w);
#elif defined(__GNUC__) || defined(__clang__)
        return __builtin_bswap64(w);
#else
        return (static_cast<uint64_t>(loadBe32Unaligned(p)) << 32)
            | static_cast<uint64_t>(loadBe32Unaligned(p + 4));
#endif
    }

    inline void refill() noexcept {
        if (avail_ <= 32 && bytePos_ + 4 <= size_) {
            const uint32_t w = loadBe32Unaligned(data_ + bytePos_);
            cache_ |= static_cast<uint64_t>(w) << (32 - avail_);
            avail_ += 32;
            bytePos_ += 4;
            return;
        }
        while (avail_ <= 56 && bytePos_ < size_) {
            cache_ |= static_cast<uint64_t>(data_[bytePos_++]) << (56 - avail_);
            avail_ += 8;
        }
    }

    inline bool read(unsigned count, uint64_t& value) noexcept {
        if (count == 0) { value = 0; return true; }
        if (count > 64) return false;
        if (avail_ < count) {
            refill();
            if (avail_ < count && avail_ <= 56 && bytePos_ < size_) {
                while (avail_ <= 56 && bytePos_ < size_) {
                    cache_ |= static_cast<uint64_t>(data_[bytePos_++]) << (56 - avail_);
                    avail_ += 8;
                }
            }
        }
        if (count <= avail_) {
            value = (count == 64) ? cache_ : (cache_ >> (64 - count));
            cache_ = (count == 64) ? 0 : (cache_ << count);
            avail_ -= count;
            return true;
        }
        /* Split read > 56 bits spanning refill boundary */
        if (count > 56 && avail_ + (size_ - bytePos_) * 8 >= count) {
            const unsigned hiCount = avail_;
            const unsigned loCount = count - hiCount;
            const uint64_t hi = (hiCount == 0) ? 0 : (cache_ >> (64 - hiCount));
            cache_ = 0;
            avail_ = 0;
            refill();
            while (avail_ < loCount && avail_ <= 56 && bytePos_ < size_) {
                cache_ |= static_cast<uint64_t>(data_[bytePos_++]) << (56 - avail_);
                avail_ += 8;
            }
            if (avail_ < loCount) return false;
            const uint64_t lo = cache_ >> (64 - loCount);
            cache_ <<= loCount;
            avail_ -= loCount;
            value = (hi << loCount) | lo;
            return true;
        }
        return false;
    }

    inline bool readUnary(uint64_t maximumZeros, uint64_t& zeroCount) noexcept {
        zeroCount = 0;
        for (;;) {
            if (avail_ == 0) {
                refill();
                if (avail_ == 0) return false;
            }
            const unsigned lz = static_cast<unsigned>(std::countl_zero(cache_));
            if (lz < avail_) {
                if (lz > maximumZeros - zeroCount) return false;
                zeroCount += lz;
                const unsigned consume = lz + 1;
                cache_ = (consume == 64) ? 0 : (cache_ << consume);
                avail_ -= consume;
                return true;
            }
            if (avail_ > maximumZeros - zeroCount) return false;
            zeroCount += avail_;
            cache_ = 0;
            avail_ = 0;
        }
    }

    inline bool readSigned(unsigned count, int64_t& value) noexcept {
        if (count == 0 || count > 33) return false;
        if (avail_ < count) {
            refill();
            while (avail_ < count && avail_ <= 56 && bytePos_ < size_) {
                cache_ |= static_cast<uint64_t>(data_[bytePos_++]) << (56 - avail_);
                avail_ += 8;
            }
        }
        if (avail_ < count) return false;
        value = static_cast<int64_t>(cache_) >> (64 - count);
        cache_ <<= count;
        avail_ -= count;
        return true;
    }

    /* Fast path for decoding an entire Rice partition into out[0..count).
     * Returns 0 on success, 1 on invalid unary, 2 on overflow/truncated,
     * 3 on residual exceeding signed 32-bit range. */
    inline int readRicePartition(int64_t* __restrict out, size_t count,
                                 unsigned param) noexcept {
        const uint8_t* const data = data_;
        const size_t size = size_;
        size_t bitPos = bytePos_ * 8 - avail_;
        const size_t safeBitEnd = size >= 8 ? (size - 8) * 8 : 0;

        auto syncFromBitPos = [&](size_t bp) noexcept {
            bytePos_ = bp >> 3;
            const unsigned skip = static_cast<unsigned>(bp & 7);
            cache_ = 0;
            avail_ = 0;
            if (bytePos_ < size_) {
                refill();
                if (skip != 0) {
                    cache_ <<= skip;
                    avail_ -= skip;
                }
            }
        };

        uint64_t cache = cache_;
        unsigned avail = avail_;
        size_t i = 0;

        if (param == 0) {
            for (; i < count; ++i) {
                if (avail < 32) {
                    if (bitPos <= safeBitEnd) {
                        const unsigned shift = static_cast<unsigned>(bitPos & 7);
                        cache = loadBe64Unaligned(data + (bitPos >> 3)) << shift;
                        avail = 64 - shift;
                    } else {
                        break;
                    }
                }
                const unsigned lz = static_cast<unsigned>(std::countl_zero(cache));
                if (lz < avail) {
                    const unsigned c1 = lz + 1;
                    cache = (c1 == 64) ? 0 : (cache << c1);
                    avail -= c1;
                    bitPos += c1;
                    const uint64_t folded = lz;
                    out[i] = static_cast<int64_t>(folded >> 1)
                        ^ -static_cast<int64_t>(folded & 1);
                } else {
                    syncFromBitPos(bitPos);
                    uint64_t q = 0;
                    if (!readUnary(uint64_t{1} << 40, q)) return 1;
                    if (q > 0xFFFFFFFFULL) return 3;
                    out[i] = static_cast<int64_t>(q >> 1)
                        ^ -static_cast<int64_t>(q & 1);
                    bitPos = bytePos_ * 8 - avail_;
                    cache = cache_;
                    avail = avail_;
                }
            }
        } else if (param <= 25) {
            /* Fast path: when need = lz + 1 + param <= avail <= 64 and param <= 25,
             * (lz << param) | rem is guaranteed < 2^31 <= 0xFFFFFFFFULL (no overflow check needed)
             * and both shifts (lz + 1 <= 63, param <= 25) are strictly < 64. */
            const unsigned shiftRem = 64 - param;
            for (; i < count; ++i) {
                if (avail < 32) {
                    if (bitPos <= safeBitEnd) {
                        const unsigned shift = static_cast<unsigned>(bitPos & 7);
                        cache = loadBe64Unaligned(data + (bitPos >> 3)) << shift;
                        avail = 64 - shift;
                    } else {
                        break;
                    }
                }
                const unsigned lz = static_cast<unsigned>(std::countl_zero(cache));
                const unsigned need = lz + 1 + param;
                if (need <= avail) {
                    cache <<= (lz + 1);
                    const uint64_t rem = cache >> shiftRem;
                    cache <<= param;
                    avail -= need;
                    bitPos += need;
                    const uint64_t folded = (static_cast<uint64_t>(lz) << param) | rem;
                    out[i] = static_cast<int64_t>(folded >> 1)
                        ^ -static_cast<int64_t>(folded & 1);
                } else {
                    syncFromBitPos(bitPos);
                    uint64_t q = 0, rem = 0;
                    if (!readUnary(uint64_t{1} << 40, q)) return 1;
                    if (!read(param, rem)
                        || q > (std::numeric_limits<uint64_t>::max() >> param)) {
                        return 2;
                    }
                    const uint64_t base = q << param;
                    if (rem > std::numeric_limits<uint64_t>::max() - base) return 2;
                    const uint64_t folded = base | rem;
                    if (folded > 0xFFFFFFFFULL) return 3;
                    out[i] = static_cast<int64_t>(folded >> 1)
                        ^ -static_cast<int64_t>(folded & 1);
                    bitPos = bytePos_ * 8 - avail_;
                    cache = cache_;
                    avail = avail_;
                }
            }
        }

        syncFromBitPos(bitPos);

        /* Safe tail / high-param path (param > 25 or within 8 bytes of buffer end). */
        for (; i < count; ++i) {
            uint64_t q = 0, rem = 0;
            if (!readUnary(uint64_t{1} << 40, q)) return 1;
            if (param != 0) {
                if (!read(param, rem)
                    || q > (std::numeric_limits<uint64_t>::max() >> param)) {
                    return 2;
                }
            }
            const uint64_t base = q << param;
            if (rem > std::numeric_limits<uint64_t>::max() - base) return 2;
            const uint64_t folded = base | rem;
            if (folded > 0xFFFFFFFFULL) return 3;
            out[i] = static_cast<int64_t>(folded >> 1)
                ^ -static_cast<int64_t>(folded & 1);
        }
        return 0;
    }

    bool alignZero() noexcept {
        const unsigned rem = static_cast<unsigned>(bitOffset() & 7);
        if (rem == 0) return true;
        const unsigned pad = 8 - rem;
        uint64_t bits = 0;
        return read(pad, bits) && bits == 0;
    }

    size_t bitOffset() const noexcept { return bytePos_ * 8 - avail_; }
    size_t byteOffset() const noexcept { return (bitOffset() + 7) >> 3; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t bytePos_ = 0;
    uint64_t cache_ = 0;
    unsigned avail_ = 0;
};

void appendUtf8Integer(std::vector<uint8_t>& output, uint64_t value) {
    if (value < 0x80) {
        output.push_back(static_cast<uint8_t>(value));
        return;
    }
    unsigned count = 2;
    while (count < 7 && value >= (uint64_t{1} << (5 * count + 1))) {
        ++count;
    }
    output.push_back(static_cast<uint8_t>(((0xFFu << (8 - count)) & 0xFF)
                                          | (value >> (6 * (count - 1)))));
    for (unsigned i = count - 1; i > 0; --i) {
        output.push_back(static_cast<uint8_t>(0x80 | ((value >> (6 * (i - 1))) & 0x3F)));
    }
}

bool readUtf8Integer(BitReader& reader, uint64_t& value) {
    uint64_t first = 0;
    if (!reader.read(8, first)) return false;
    if ((first & 0x80) == 0) {
        value = first;
        return true;
    }

    unsigned length = 0;
    for (uint8_t mask = 0x80; (first & mask) != 0; mask >>= 1) {
        ++length;
    }
    if (length < 2 || length > 7) return false;

    const unsigned payloadBits = 7 - length;
    const uint64_t payloadMask = payloadBits == 0
        ? 0 : (uint64_t{1} << payloadBits) - 1;
    value = first & payloadMask;
    for (unsigned i = 1; i < length; ++i) {
        uint64_t continuation = 0;
        if (!reader.read(8, continuation) || (continuation & 0xC0) != 0x80
            || value > (std::numeric_limits<uint64_t>::max() >> 6)) {
            return false;
        }
        value = (value << 6) | (continuation & 0x3F);
    }

    constexpr std::array<uint64_t, 8> minimumValues{
        0, 0, 0x80, 0x800, 0x10000, 0x200000, 0x4000000, 0x80000000
    };
    return value >= minimumValues[length] && value <= 0xFFFFFFFFFULL;
}

bool appendVorbisComment(std::vector<uint8_t>& block, std::string_view key,
                         std::string_view value) {
    if (block.size() > kMaxMetadataLength - 4) return false;
    const size_t available = kMaxMetadataLength - block.size() - 4;
    if (key.size() >= available || value.size() > available - key.size() - 1) return false;
    const size_t length = key.size() + 1 + value.size();
    appendLe32(block, static_cast<uint32_t>(length));
    block.insert(block.end(), key.begin(), key.end());
    block.push_back('=');
    block.insert(block.end(), value.begin(), value.end());
    return true;
}

bool isValidVorbisCommentName(std::string_view name) {
    return !name.empty() && std::all_of(
        name.begin(), name.end(), [](unsigned char ch) {
            return ch >= 0x20 && ch <= 0x7E && ch != '=';
        });
}

Expected<std::vector<uint8_t>, FlacError> makeVorbisComments(const FlacMetadata& metadata) {
    if (!isValidUtf8(metadata.title) || !isValidUtf8(metadata.artist)
        || !isValidUtf8(metadata.album) || !isValidUtf8(metadata.genre)
        || !isValidUtf8(metadata.comment) || !isValidUtf8(metadata.lyrics)
        || !isValidUtf8(metadata.vorbisVendor)) {
        return makeUnexpected(error("FLAC Vorbis comment values must be valid UTF-8"));
    }
    for (const FlacVorbisComment& comment : metadata.additionalComments) {
        if (!isValidVorbisCommentName(comment.name) || !isValidUtf8(comment.value)) {
            return makeUnexpected(error("Invalid additional FLAC Vorbis comment"));
        }
    }

    std::vector<uint8_t> block;
    if (metadata.vorbisVendor.size() > kMaxMetadataLength - 8) {
        return makeUnexpected(error("FLAC Vorbis vendor string exceeds metadata block limit"));
    }
    appendLe32(block, static_cast<uint32_t>(metadata.vorbisVendor.size()));
    block.insert(
        block.end(), metadata.vorbisVendor.begin(), metadata.vorbisVendor.end());

    size_t count = 0;
    count += !metadata.title.empty();
    count += !metadata.artist.empty();
    count += !metadata.album.empty();
    count += !metadata.genre.empty();
    count += !metadata.comment.empty();
    count += metadata.year > 0;
    count += metadata.trackNumber > 0;
    count += !metadata.lyrics.empty();
    if (metadata.additionalComments.size()
        > std::numeric_limits<uint32_t>::max() - count) {
        return makeUnexpected(error("Too many FLAC Vorbis comments"));
    }
    count += metadata.additionalComments.size();
    if (count > kMaxVorbisComments) {
        return makeUnexpected(error("Too many FLAC Vorbis comments"));
    }
    appendLe32(block, static_cast<uint32_t>(count));
    if (!metadata.title.empty()
        && !appendVorbisComment(block, "TITLE", metadata.title)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (!metadata.artist.empty()
        && !appendVorbisComment(block, "ARTIST", metadata.artist)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (!metadata.album.empty()
        && !appendVorbisComment(block, "ALBUM", metadata.album)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (!metadata.genre.empty()
        && !appendVorbisComment(block, "GENRE", metadata.genre)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (!metadata.comment.empty()
        && !appendVorbisComment(block, "COMMENT", metadata.comment)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (metadata.year > 0
        && !appendVorbisComment(block, "DATE", std::to_string(metadata.year))) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    if (metadata.trackNumber > 0) {
        if (!appendVorbisComment(
                block, "TRACKNUMBER", std::to_string(metadata.trackNumber))) {
            return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
        }
    }
    if (!metadata.lyrics.empty()
        && !appendVorbisComment(block, "LYRICS", metadata.lyrics)) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }
    for (const FlacVorbisComment& comment : metadata.additionalComments) {
        if (!appendVorbisComment(block, comment.name, comment.value)) {
            return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
        }
    }
    return block;
}

bool readSeekTable(const uint8_t* data, size_t size, ParsedFile& parsed,
                   bool preserveSeekPoints) {
    if (parsed.foundSeekTable || size % 18 != 0) return false;
    parsed.foundSeekTable = true;
    const size_t pointCount = size / 18;
    if (preserveSeekPoints) {
        if (parsed.preservedMetadataBlockCount >= kMaxPreservedMetadataBlocks
            || pointCount > (kMaxPreservedMetadataBytes
                - parsed.preservedMetadataBytes) / sizeof(FlacSeekPoint)) {
            return false;
        }
        parsed.metadata.seekPoints.reserve(pointCount);
        parsed.preservedMetadataBytes += pointCount * sizeof(FlacSeekPoint);
        ++parsed.preservedMetadataBlockCount;
    }

    bool foundPlaceholder = false;
    bool foundPrevious = false;
    uint64_t previousSampleNumber = 0;
    for (size_t i = 0; i < pointCount; ++i) {
        const uint8_t* pointData = data + i * 18;
        FlacSeekPoint point{
            readBe64(pointData),
            readBe64(pointData + 8),
            readBe16(pointData + 16)
        };
        if (point.sampleNumber == kFlacSeekPointPlaceholder) {
            foundPlaceholder = true;
        } else if (foundPlaceholder
            || point.sampleNumber > 0xFFFFFFFFFULL
            || point.frameSamples == 0
            || (foundPrevious && point.sampleNumber <= previousSampleNumber)
            || (parsed.streamInfo.totalSamples != 0
                && point.sampleNumber >= parsed.streamInfo.totalSamples)) {
            return false;
        } else {
            foundPrevious = true;
            previousSampleNumber = point.sampleNumber;
        }
        if (preserveSeekPoints) parsed.metadata.seekPoints.push_back(point);
    }
    return true;
}

bool validateCueSheet(const uint8_t* data, size_t size) {
    constexpr size_t headerSize = 396;
    constexpr size_t trackSize = 36;
    constexpr size_t indexSize = 12;
    if (size < headerSize) return false;

    bool catalogEnded = false;
    for (size_t i = 0; i < 128; ++i) {
        const uint8_t character = data[i];
        if (character == 0) {
            catalogEnded = true;
        } else if (catalogEnded || character < 0x20 || character > 0x7E) {
            return false;
        }
    }

    const uint64_t leadIn = readBe64(data + 128);
    const bool isCompactDisc = (data[136] & 0x80) != 0;
    if ((data[136] & 0x7F) != 0
        || std::any_of(data + 137, data + 395, [](uint8_t byte) {
            return byte != 0;
        })
        || (isCompactDisc && leadIn < 88200)) {
        return false;
    }
    if (isCompactDisc && data[0] != 0) {
        for (size_t i = 0; i < 13; ++i) {
            if (data[i] < '0' || data[i] > '9') return false;
        }
        if (std::any_of(data + 13, data + 128, [](uint8_t byte) {
                return byte != 0;
            })) {
            return false;
        }
    }

    const uint8_t trackCount = data[395];
    if (trackCount == 0 || (isCompactDisc && trackCount > 100)) return false;
    size_t offset = headerSize;
    std::array<bool, 256> seenTracks{};
    for (unsigned trackIndex = 0; trackIndex < trackCount; ++trackIndex) {
        if (offset > size || size - offset < trackSize) return false;
        const bool isLeadOut = trackIndex + 1 == trackCount;
        const uint64_t trackOffset = readBe64(data + offset);
        const uint8_t trackNumber = data[offset + 8];
        const uint8_t indexCount = data[offset + 35];
        const uint8_t* isrc = data + offset + 9;
        const bool absentIsrc = std::all_of(isrc, isrc + 12, [](uint8_t byte) {
            return byte == 0;
        });
        const bool validIsrc = std::all_of(isrc, isrc + 12, [](uint8_t byte) {
            return (byte >= '0' && byte <= '9')
                || (byte >= 'A' && byte <= 'Z')
                || (byte >= 'a' && byte <= 'z');
        });
        if (trackNumber == 0 || seenTracks[trackNumber]
            || (!absentIsrc && !validIsrc)
            || (isLeadOut && trackNumber != (isCompactDisc ? 170 : 255))
            || (!isLeadOut && (trackNumber == (isCompactDisc ? 170 : 255)
                || (isCompactDisc && trackNumber > 99)))
            || (isCompactDisc && trackOffset % 588 != 0)
            || (isLeadOut ? indexCount != 0 : indexCount == 0)
            || (isCompactDisc && indexCount > 100)
            || (data[offset + 21] & 0x3F) != 0
            || std::any_of(data + offset + 22, data + offset + 35,
                           [](uint8_t byte) { return byte != 0; })) {
            return false;
        }
        seenTracks[trackNumber] = true;
        offset += trackSize;

        std::array<bool, 256> seenIndices{};
        int previousIndexNumber = -1;
        for (unsigned index = 0; index < indexCount; ++index) {
            if (offset > size || size - offset < indexSize) return false;
            const uint64_t indexOffset = readBe64(data + offset);
            const uint8_t indexNumber = data[offset + 8];
            if (seenIndices[indexNumber]
                || (isCompactDisc && indexOffset % 588 != 0)
                || (isCompactDisc
                    && (index == 0
                        ? indexNumber > 1
                        : indexNumber != previousIndexNumber + 1))
                || std::any_of(data + offset + 9, data + offset + indexSize,
                               [](uint8_t byte) { return byte != 0; })) {
                return false;
            }
            seenIndices[indexNumber] = true;
            previousIndexNumber = indexNumber;
            offset += indexSize;
        }
    }
    return offset == size;
}

bool readPicture(const uint8_t* data, size_t size, FlacMetadata& metadata,
                 bool& hasFrontCover) {
    size_t offset = 0;
    auto readField = [&](uint32_t& value) {
        if (offset > size || size - offset < 4) return false;
        value = readBe32(data + offset);
        offset += 4;
        return true;
    };

    uint32_t pictureType = 0, mimeLength = 0, descriptionLength = 0;
    uint32_t width = 0, height = 0, colorDepth = 0, colorCount = 0;
    uint32_t pictureLength = 0;
    if (!readField(pictureType) || !readField(mimeLength)
        || mimeLength > size - offset) return false;
    if (pictureType > 20) return false;
    std::string mime(reinterpret_cast<const char*>(data + offset), mimeLength);
    offset += mimeLength;
    if (!readField(descriptionLength) || descriptionLength > size - offset) return false;
    const std::string_view description(
        reinterpret_cast<const char*>(data + offset), descriptionLength);
    if (!isValidUtf8(description)) return false;
    offset += descriptionLength;
    if (!readField(width) || !readField(height) || !readField(colorDepth)
        || !readField(colorCount) || !readField(pictureLength)
        || pictureLength > size - offset) return false;
    if (mime.empty() || !std::all_of(mime.begin(), mime.end(), [](unsigned char ch) {
            return ch >= 0x20 && ch <= 0x7E;
        })) {
        return false;
    }

    if (mime != "-->" && ((pictureType == 3 && !hasFrontCover)
                          || (metadata.coverArtData.empty() && !hasFrontCover))) {
        metadata.coverArtMimeType = std::move(mime);
        metadata.coverArtData.assign(data + offset, data + offset + pictureLength);
        hasFrontCover = pictureType == 3;
    }
    offset += pictureLength;
    (void)width;
    (void)height;
    (void)colorDepth;
    (void)colorCount;
    return offset == size;
}

Expected<std::vector<uint8_t>, FlacError> makePictureBlock(const FlacMetadata& metadata) {
    std::vector<uint8_t> block;
    if (metadata.coverArtData.size() > kMaxMetadataLength) {
        return makeUnexpected(error("FLAC cover art exceeds metadata block limit"));
    }
    std::string mime = metadata.coverArtMimeType;
    if (mime.empty()) {
        if (metadata.coverArtData.size() >= 8
            && metadata.coverArtData[0] == 0x89
            && metadata.coverArtData[1] == 'P'
            && metadata.coverArtData[2] == 'N'
            && metadata.coverArtData[3] == 'G') {
            mime = "image/png";
        } else if (metadata.coverArtData.size() >= 3
            && metadata.coverArtData[0] == 0xFF
            && metadata.coverArtData[1] == 0xD8
            && metadata.coverArtData[2] == 0xFF) {
            mime = "image/jpeg";
        } else {
            return makeUnexpected(error("FLAC cover art requires a MIME type"));
        }
    }
    if (mime.size() > kMaxMetadataLength - 32
        || metadata.coverArtData.size() > kMaxMetadataLength - 32 - mime.size()) {
        return makeUnexpected(error("FLAC picture metadata exceeds block limit"));
    }
    if (!std::all_of(mime.begin(), mime.end(), [](unsigned char ch) {
            return ch >= 0x20 && ch <= 0x7E;
        })) {
        return makeUnexpected(error("FLAC cover art MIME type must be printable ASCII"));
    }

    appendBe32(block, 3); // Front cover.
    appendBe32(block, static_cast<uint32_t>(mime.size()));
    block.insert(block.end(), mime.begin(), mime.end());
    appendBe32(block, 0); // Empty description.
    appendBe32(block, 0); // Unknown width.
    appendBe32(block, 0); // Unknown height.
    appendBe32(block, 0); // Unknown color depth.
    appendBe32(block, 0); // No indexed colors.
    appendBe32(block, static_cast<uint32_t>(metadata.coverArtData.size()));
    block.insert(block.end(), metadata.coverArtData.begin(), metadata.coverArtData.end());
    return block;
}

bool readVorbisComments(const uint8_t* data, size_t size, FlacMetadata& metadata) {
    size_t offset = 0;
    auto readString = [&](std::string& value) {
        if (offset > size || size - offset < 4) return false;
        const uint32_t length = readLe32(data + offset);
        offset += 4;
        if (length > size - offset) return false;
        value.assign(reinterpret_cast<const char*>(data + offset), length);
        offset += length;
        return true;
    };

    if (!readString(metadata.vorbisVendor)
        || offset > size || size - offset < 4) return false;
    metadata.vorbisVendor = sanitizeUtf8(metadata.vorbisVendor);
    const uint32_t count = readLe32(data + offset);
    offset += 4;
    if (count > kMaxVorbisComments || count > (size - offset) / 4) return false;

    bool haveTitle = false;
    bool haveArtist = false;
    bool haveAlbum = false;
    bool haveGenre = false;
    bool haveComment = false;
    bool haveYear = false;
    bool haveTrackNumber = false;
    int lyricsPriority = 0;
    for (uint32_t i = 0; i < count; ++i) {
        std::string entry;
        if (!readString(entry)) return false;
        const size_t equals = entry.find('=');
        if (equals == std::string::npos || equals == 0) return false;

        for (size_t keyIndex = 0; keyIndex < equals; ++keyIndex) {
            const unsigned char ch = static_cast<unsigned char>(entry[keyIndex]);
            if (ch < 0x20 || ch > 0x7E) return false;
        }

        std::string name = entry.substr(0, equals);
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) {
            return static_cast<char>(std::toupper(ch));
        });
        const std::string value = sanitizeUtf8(
            std::string_view(entry).substr(equals + 1));
        auto preserveAdditional = [&] {
            metadata.additionalComments.push_back(
                FlacVorbisComment{std::move(name), value});
        };
        if (key == "TITLE") {
            if (haveTitle) preserveAdditional();
            else {
                metadata.title = value;
                haveTitle = true;
            }
        } else if (key == "ARTIST") {
            if (haveArtist) preserveAdditional();
            else {
                metadata.artist = value;
                haveArtist = true;
            }
        } else if (key == "ALBUM") {
            if (haveAlbum) preserveAdditional();
            else {
                metadata.album = value;
                haveAlbum = true;
            }
        } else if (key == "GENRE") {
            if (haveGenre) preserveAdditional();
            else {
                metadata.genre = value;
                haveGenre = true;
            }
        } else if (key == "COMMENT" || key == "DESCRIPTION") {
            if (haveComment) preserveAdditional();
            else {
                metadata.comment = value;
                haveComment = true;
            }
        } else if (key == "DATE" || key == "YEAR") {
            int year = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), year);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()
                && year > 0) {
                if (haveYear) preserveAdditional();
                else {
                    metadata.year = year;
                    haveYear = true;
                }
            } else {
                preserveAdditional();
            }
        } else if (key == "TRACKNUMBER") {
            int track = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), track);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()
                && track > 0) {
                if (haveTrackNumber) preserveAdditional();
                else {
                    metadata.trackNumber = track;
                    haveTrackNumber = true;
                }
            } else {
                preserveAdditional();
            }
        } else if (key == "SYNCEDLYRICS" || key == "LYRICS" || key == "UNSYNCEDLYRICS") {
            const int priority = key == "SYNCEDLYRICS" ? 3 : key == "LYRICS" ? 2 : 1;
            if (priority > lyricsPriority) {
                if (lyricsPriority > 0) preserveAdditional();
                metadata.lyrics = value;
                lyricsPriority = priority;
            } else {
                preserveAdditional();
            }
        } else {
            preserveAdditional();
        }
    }
    return offset == size;
}

FlacFormat toAudioFormat(const StreamInfo& info) {
    FlacFormat format{};
    format.sampleRateHz = static_cast<int>(info.sampleRate);
    format.channelCount = info.channels;
    format.bitDepth = info.bitsPerSample;
    format.totalSampleFrames = info.totalSamples;
    return format;
}

Expected<bool, FlacError> parseMetadataBlock(
    uint8_t type, const uint8_t* data, size_t length, ParsedFile& parsed,
    bool& foundStreamInfo, bool& foundVorbisComments, bool preserveOpaqueBlocks) {
    if (type == 0) {
        if (foundStreamInfo || length != 34) {
            return makeUnexpected(error("Invalid FLAC STREAMINFO block"));
        }
        foundStreamInfo = true;
        parsed.streamInfo.minimumBlockSize =
            static_cast<uint16_t>((data[0] << 8) | data[1]);
        parsed.streamInfo.maximumBlockSize =
            static_cast<uint16_t>((data[2] << 8) | data[3]);
        parsed.streamInfo.minimumFrameSize = readBe24(data + 4);
        parsed.streamInfo.maximumFrameSize = readBe24(data + 7);
        const uint64_t packed = readBe64(data + 10);
        parsed.streamInfo.sampleRate = static_cast<uint32_t>((packed >> 44) & 0xFFFFF);
        parsed.streamInfo.channels = static_cast<uint8_t>(((packed >> 41) & 0x7) + 1);
        parsed.streamInfo.bitsPerSample = static_cast<uint8_t>(((packed >> 36) & 0x1F) + 1);
        parsed.streamInfo.totalSamples = packed & 0xFFFFFFFFF;
        std::copy_n(data + 18, parsed.streamInfo.md5.size(),
                    parsed.streamInfo.md5.begin());
        if (parsed.streamInfo.minimumBlockSize < 16
            || parsed.streamInfo.maximumBlockSize < parsed.streamInfo.minimumBlockSize
            || (parsed.streamInfo.minimumFrameSize != 0
                && parsed.streamInfo.maximumFrameSize != 0
                && parsed.streamInfo.maximumFrameSize < parsed.streamInfo.minimumFrameSize)
            || parsed.streamInfo.sampleRate == 0
            || parsed.streamInfo.bitsPerSample < 4
            || parsed.streamInfo.bitsPerSample > 32) {
            return makeUnexpected(error("Invalid FLAC STREAMINFO audio parameters"));
        }
    } else if (type == 3) {
        if (!readSeekTable(data, length, parsed, preserveOpaqueBlocks)) {
            return makeUnexpected(error("Malformed FLAC SEEKTABLE block"));
        }
    } else if (type == 4) {
        if (foundVorbisComments) {
            return makeUnexpected(error("FLAC stream contains multiple Vorbis comment blocks"));
        }
        foundVorbisComments = true;
        if (!readVorbisComments(data, length, parsed.metadata)) {
            return makeUnexpected(error("Malformed FLAC Vorbis comment block"));
        }
    } else if (type == 6) {
        if (!readPicture(data, length, parsed.metadata, parsed.hasFrontCover)) {
            return makeUnexpected(error("Malformed FLAC picture block"));
        }
        const uint32_t pictureType = readBe32(data);
        if ((pictureType == 1 && parsed.hasSmallFileIcon)
            || (pictureType == 2 && parsed.hasFileIcon)) {
            return makeUnexpected(error("Duplicate FLAC icon picture type"));
        }
        parsed.hasSmallFileIcon |= pictureType == 1;
        parsed.hasFileIcon |= pictureType == 2;
        if (preserveOpaqueBlocks) {
            if (parsed.preservedMetadataBlockCount >= kMaxPreservedMetadataBlocks) {
                return makeUnexpected(error("Too many preserved FLAC metadata blocks"));
            }
            if (length > kMaxPreservedMetadataBytes - parsed.preservedMetadataBytes) {
                return makeUnexpected(error("Preserved FLAC metadata exceeds the 64 MiB limit"));
            }
            FlacMetadataBlock block;
            block.type = type;
            if (length != 0) {
                block.data.assign(data, data + length);
            }
            parsed.metadata.pictureBlocks.push_back(std::move(block));
            parsed.preservedMetadataBytes += length;
            ++parsed.preservedMetadataBlockCount;
        }
    } else if (type == 1 || type == 2 || type == 5 || type >= 7) {
        if (type == 1 && length != 0
            && std::any_of(data, data + length, [](uint8_t byte) {
                return byte != 0;
            })) {
            return makeUnexpected(error("Malformed FLAC PADDING block"));
        }
        if (type == 2 && length < 4) {
            return makeUnexpected(error("Malformed FLAC APPLICATION block"));
        }
        if (type == 5 && !validateCueSheet(data, length)) {
            return makeUnexpected(error("Malformed FLAC CUESHEET block"));
        }
        if (preserveOpaqueBlocks) {
            if (parsed.preservedMetadataBlockCount >= kMaxPreservedMetadataBlocks) {
                return makeUnexpected(error("Too many preserved FLAC metadata blocks"));
            }
            if (length > kMaxPreservedMetadataBytes - parsed.preservedMetadataBytes) {
                return makeUnexpected(error("Preserved FLAC metadata exceeds the 64 MiB limit"));
            }
            FlacMetadataBlock block;
            block.type = type;
            if (length != 0) {
                block.data.assign(data, data + length);
            }
            parsed.metadata.opaqueBlocks.push_back(std::move(block));
            parsed.preservedMetadataBytes += length;
            ++parsed.preservedMetadataBlockCount;
        }
    }
    return true;
}

Expected<ParsedFile, FlacError> finishMetadata(
    ParsedFile parsed, bool foundStreamInfo, size_t audioOffset) {
    if (!foundStreamInfo) {
        return makeUnexpected(error("FLAC stream has no STREAMINFO block"));
    }
    parsed.audioOffset = audioOffset;
    if (parsed.streamInfo.totalSamples > 0) {
        parsed.metadata.durationMs = static_cast<int64_t>(
            (parsed.streamInfo.totalSamples * 1000) / parsed.streamInfo.sampleRate);
    }
    return parsed;
}

Expected<ParsedFile, FlacError> parseMetadata(
    std::span<const uint8_t> bytes, bool preserveOpaqueBlocks) {
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "fLaC", 4) != 0) {
        return makeUnexpected(error("Not a native FLAC stream (missing fLaC marker)"));
    }

    ParsedFile parsed;
    size_t offset = 4;
    bool foundStreamInfo = false;
    bool foundVorbisComments = false;
    bool lastBlock = false;
    while (!lastBlock) {
        if (offset > bytes.size() || bytes.size() - offset < 4) {
            return makeUnexpected(error("Truncated FLAC metadata header"));
        }
        const uint8_t header = bytes[offset];
        lastBlock = (header & 0x80) != 0;
        const uint8_t type = header & 0x7F;
        if ((offset == 4 && type != 0) || type == 127) {
            return makeUnexpected(error("Invalid FLAC metadata block order or type"));
        }
        const uint32_t length = readBe24(bytes.data() + offset + 1);
        offset += 4;
        if (length > bytes.size() - offset) {
            return makeUnexpected(error("FLAC metadata block exceeds file size"));
        }
        auto blockResult = parseMetadataBlock(
            type, bytes.data() + offset, length, parsed,
            foundStreamInfo, foundVorbisComments, preserveOpaqueBlocks);
        if (!blockResult) {
            return makeUnexpected(blockResult.error());
        }
        offset += length;
    }

    return finishMetadata(std::move(parsed), foundStreamInfo, offset);
}

uint64_t readLe64(const uint8_t* bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(bytes[i]) << (i * 8);
    }
    return value;
}

uint32_t oggCrc(std::span<const uint8_t> page) {
    uint32_t crc = 0;
    for (size_t i = 0; i < page.size(); ++i) {
        const uint8_t byte = i >= 22 && i < 26 ? 0 : page[i];
        crc ^= static_cast<uint32_t>(byte) << 24;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80000000U) != 0
                ? (crc << 1) ^ 0x04C11DB7U : crc << 1;
        }
    }
    return crc;
}

bool hasFlacFrameSync(std::span<const uint8_t> packet) {
    return packet.size() >= 2 && packet[0] == 0xFF
        && (packet[1] & 0xFE) == 0xF8;
}

bool hasOggCapturePattern(std::span<const uint8_t> bytes) {
    return bytes.size() >= 4
        && std::memcmp(bytes.data(), "OggS", 4) == 0;
}

Expected<uint32_t, FlacError> readOggFlacFrameBlockSize(
    std::span<const uint8_t> packet) {
    BitReader bits(packet.data(), packet.size(), 0);
    uint64_t value = 0;
    if (!bits.read(14, value) || value != 0x3FFE
        || !bits.read(2, value) || !bits.read(4, value)) {
        return makeUnexpected(error("Invalid FLAC frame packet in Ogg stream"));
    }
    const uint64_t blockCode = value;
    if (!bits.read(4, value) || !bits.read(4, value)
        || !bits.read(3, value) || !bits.read(1, value)) {
        return makeUnexpected(error("Truncated FLAC frame packet in Ogg stream"));
    }
    uint64_t codedNumber = 0;
    if (!readUtf8Integer(bits, codedNumber)) {
        return makeUnexpected(error("Invalid FLAC coded number in Ogg stream"));
    }

    uint64_t blockSize = 0;
    if (blockCode == 1) {
        blockSize = 192;
    } else if (blockCode >= 2 && blockCode <= 5) {
        blockSize = 576ULL << (blockCode - 2);
    } else if (blockCode == 6) {
        if (!bits.read(8, blockSize)) {
            return makeUnexpected(error("Truncated FLAC block size in Ogg stream"));
        }
        ++blockSize;
    } else if (blockCode == 7) {
        if (!bits.read(16, blockSize)) {
            return makeUnexpected(error("Truncated FLAC block size in Ogg stream"));
        }
        ++blockSize;
    } else if (blockCode >= 8) {
        blockSize = 256ULL << (blockCode - 8);
    } else {
        return makeUnexpected(error("Reserved FLAC block size in Ogg stream"));
    }
    if (blockSize == 0 || blockSize > kFlacMaximumBlockSize) {
        return makeUnexpected(error("Invalid FLAC block size in Ogg stream"));
    }
    return static_cast<uint32_t>(blockSize);
}

Expected<std::vector<uint8_t>, FlacError> demuxOggFlac(
    std::span<const uint8_t> oggBytes,
    uint64_t* totalSampleCount = nullptr) try {
    std::vector<uint8_t> nativeBytes;
    std::vector<std::vector<uint8_t>> metadataPackets;
    std::vector<uint8_t> partialPacket;
    uint32_t streamSerial = 0;
    uint32_t expectedSequence = 0;
    uint16_t remainingHeaderPackets = 0;
    bool firstPage = true;
    bool knownHeaderPacketCount = false;
    bool haveFirstPacket = false;
    bool headersFinalized = false;
    bool audioStarted = false;
    bool sawEndOfStream = false;
    uint64_t totalAudioSamples = 0;
    uint64_t granuleBase = 0;
    bool haveGranuleBase = false;

    auto appendMetadataPacket = [&](std::span<const uint8_t> packet)
        -> Expected<bool, FlacError> {
        if (packet.size() < 4
            || packet.size() > kMaxMetadataLength + size_t{4}
            || (packet[0] & 0x7F) == 127
            || readBe24(packet.data() + 1) != packet.size() - 4) {
            return makeUnexpected(error("Malformed Ogg-FLAC metadata packet"));
        }
        size_t storedMetadataBytes = packet.size();
        for (const auto& metadata : metadataPackets) {
            if (metadata.size() > kMaxPreservedMetadataBytes - storedMetadataBytes) {
                return makeUnexpected(error("Ogg-FLAC metadata exceeds the 64 MiB limit"));
            }
            storedMetadataBytes += metadata.size();
        }
        if (storedMetadataBytes > kMaxPreservedMetadataBytes
            || metadataPackets.size() >= kMaxPreservedMetadataBlocks) {
            return makeUnexpected(error("Ogg-FLAC metadata exceeds configured limits"));
        }
        metadataPackets.emplace_back(packet.begin(), packet.end());
        return true;
    };

    auto finalizeHeaders = [&]() -> Expected<bool, FlacError> {
        if (headersFinalized || metadataPackets.empty()) {
            return makeUnexpected(error("Ogg-FLAC stream has no metadata headers"));
        }
        nativeBytes = {'f', 'L', 'a', 'C'};
        for (size_t i = 0; i < metadataPackets.size(); ++i) {
            std::vector<uint8_t>& metadata = metadataPackets[i];
            metadata[0] = static_cast<uint8_t>((metadata[0] & 0x7F)
                | (i + 1 == metadataPackets.size() ? 0x80 : 0));
            nativeBytes.insert(nativeBytes.end(), metadata.begin(), metadata.end());
        }
        headersFinalized = true;
        return true;
    };

    auto consumePacket = [&](std::span<const uint8_t> packet, uint32_t pageSequence,
                             bool& pageHasAudioPacket,
                             bool& pageHasHeaderPacket) -> Expected<bool, FlacError> {
        if (packet.empty()) {
            return makeUnexpected(error("Empty packet in Ogg-FLAC stream"));
        }
        if (!haveFirstPacket) {
            static constexpr std::array<uint8_t, 5> marker{
                0x7F, 'F', 'L', 'A', 'C'
            };
            if (pageSequence != 0 || packet.size() != 51
                || !std::equal(marker.begin(), marker.end(), packet.begin())
                || packet[5] != 1 || packet[6] != 0
                || std::memcmp(packet.data() + 9, "fLaC", 4) != 0
                || (packet[13] & 0x7F) != 0
                || readBe24(packet.data() + 14) != 34) {
                return makeUnexpected(error("Invalid Ogg-FLAC identification packet"));
            }
            remainingHeaderPackets = readBe16(packet.data() + 7);
            knownHeaderPacketCount = remainingHeaderPackets != 0;
            metadataPackets.emplace_back(packet.begin() + 13, packet.end());
            haveFirstPacket = true;
            pageHasHeaderPacket = true;
            return true;
        }

        if (!headersFinalized) {
            const bool isAudio = hasFlacFrameSync(packet);
            if (remainingHeaderPackets != 0 || (!knownHeaderPacketCount && !isAudio)) {
                auto result = appendMetadataPacket(packet);
                if (!result) return makeUnexpected(result.error());
                if (remainingHeaderPackets != 0) --remainingHeaderPackets;
                pageHasHeaderPacket = true;
                return true;
            }
            auto result = finalizeHeaders();
            if (!result) return makeUnexpected(result.error());
        }

        if (!hasFlacFrameSync(packet)) {
            return makeUnexpected(error("Invalid FLAC audio packet in Ogg stream"));
        }
        auto blockSize = readOggFlacFrameBlockSize(packet);
        if (!blockSize) return makeUnexpected(blockSize.error());
        if (totalAudioSamples
            > std::numeric_limits<uint64_t>::max() - blockSize.value()) {
            return makeUnexpected(error("Ogg-FLAC sample count overflows"));
        }
        totalAudioSamples += blockSize.value();
        nativeBytes.insert(nativeBytes.end(), packet.begin(), packet.end());
        audioStarted = true;
        pageHasAudioPacket = true;
        return true;
    };

    size_t offset = 0;
    while (offset < oggBytes.size()) {
        if (oggBytes.size() - offset < 27
            || std::memcmp(oggBytes.data() + offset, "OggS", 4) != 0
            || oggBytes[offset + 4] != 0) {
            return makeUnexpected(error("Invalid Ogg page header"));
        }
        const uint8_t pageFlags = oggBytes[offset + 5];
        if ((pageFlags & 0xF8) != 0) {
            return makeUnexpected(error("Reserved Ogg page flags are set"));
        }
        const uint32_t serial = readLe32(oggBytes.data() + offset + 14);
        const uint32_t sequence = readLe32(oggBytes.data() + offset + 18);
        const uint32_t pageChecksum = readLe32(oggBytes.data() + offset + 22);
        const uint8_t segmentCount = oggBytes[offset + 26];
        const size_t segmentTable = offset + 27;
        if (segmentCount > oggBytes.size() - segmentTable) {
            return makeUnexpected(error("Truncated Ogg segment table"));
        }
        size_t bodyLength = 0;
        for (size_t segment = 0; segment < segmentCount; ++segment) {
            bodyLength += oggBytes[segmentTable + segment];
        }
        const size_t pageLength = 27 + segmentCount + bodyLength;
        if (pageLength > oggBytes.size() - offset) {
            return makeUnexpected(error("Truncated Ogg page body"));
        }
        const std::span<const uint8_t> page(
            oggBytes.data() + offset, pageLength);
        if (oggCrc(page) != pageChecksum) {
            return makeUnexpected(error("Ogg page CRC mismatch"));
        }
        if (firstPage) {
            if ((pageFlags & 0x02) == 0 || (pageFlags & 0x01) != 0
                || sequence != 0 || segmentCount != 1
                || oggBytes[segmentTable] >= 255
                || readLe64(oggBytes.data() + offset + 6) != 0) {
                return makeUnexpected(error("Invalid first Ogg-FLAC page"));
            }
            streamSerial = serial;
        } else if ((pageFlags & 0x02) != 0 || serial != streamSerial
                   || sequence != expectedSequence
                   || ((pageFlags & 0x01) != 0) != !partialPacket.empty()) {
            return makeUnexpected(error("Invalid Ogg-FLAC page sequence"));
        }
        if (sawEndOfStream) {
            return makeUnexpected(error("Trailing data after Ogg-FLAC end-of-stream"));
        }
        expectedSequence = sequence + 1;
        const uint64_t granulePosition = readLe64(oggBytes.data() + offset + 6);
        const size_t bodyStart = segmentTable + segmentCount;
        size_t bodyOffset = bodyStart;
        bool pageHasAudioPacket = false;
        bool pageHasHeaderPacket = false;
        for (size_t segment = 0; segment < segmentCount; ++segment) {
            const size_t segmentLength = oggBytes[segmentTable + segment];
            if (segmentLength > kMaxOggPacketLength - partialPacket.size()) {
                return makeUnexpected(error("Ogg-FLAC packet exceeds safety limit"));
            }
            partialPacket.insert(
                partialPacket.end(), oggBytes.begin()
                    + static_cast<std::ptrdiff_t>(bodyOffset),
                oggBytes.begin()
                    + static_cast<std::ptrdiff_t>(bodyOffset + segmentLength));
            bodyOffset += segmentLength;
            if (!audioStarted && hasFlacFrameSync(partialPacket)) {
                if (pageHasHeaderPacket) {
                    return makeUnexpected(
                        error("Ogg-FLAC audio packet shares a page with metadata"));
                }
                if (headersFinalized) audioStarted = true;
            }
            if (segmentLength < 255) {
                auto result = consumePacket(
                    partialPacket, sequence, pageHasAudioPacket,
                    pageHasHeaderPacket);
                if (!result) return makeUnexpected(result.error());
                partialPacket.clear();
            }
        }
        if (firstPage && (!haveFirstPacket || !partialPacket.empty())) {
            return makeUnexpected(error("Incomplete Ogg-FLAC identification packet"));
        }
        if (pageHasAudioPacket) {
            if (granulePosition == std::numeric_limits<uint64_t>::max()
                || totalAudioSamples == 0) {
                return makeUnexpected(error("Invalid Ogg-FLAC audio granule position"));
            }
            if (!haveGranuleBase) {
                if (granulePosition == std::numeric_limits<uint64_t>::max()
                    || granulePosition + 1 < totalAudioSamples) {
                    return makeUnexpected(error("Invalid first Ogg-FLAC audio granule"));
                }
                granuleBase = granulePosition + 1 - totalAudioSamples;
                haveGranuleBase = true;
            } else if (granuleBase
                    > std::numeric_limits<uint64_t>::max() - totalAudioSamples
                || granulePosition != granuleBase + totalAudioSamples - 1) {
                return makeUnexpected(error("Ogg-FLAC granule position is not sequential"));
            }
        } else if (audioStarted || !partialPacket.empty()) {
            if (granulePosition != std::numeric_limits<uint64_t>::max()) {
                return makeUnexpected(error("Invalid incomplete Ogg-FLAC page granule"));
            }
        } else if (granulePosition != 0) {
            return makeUnexpected(error("Ogg-FLAC header page has a non-zero granule"));
        }
        sawEndOfStream = (pageFlags & 0x04) != 0;
        offset += pageLength;
        firstPage = false;
    }
    if (!sawEndOfStream || !partialPacket.empty() || !audioStarted
        || !headersFinalized) {
        return makeUnexpected(error("Incomplete Ogg-FLAC logical bitstream"));
    }
    auto parsedNative = parseMetadata(nativeBytes, false);
    if (!parsedNative) return makeUnexpected(parsedNative.error());
    if (parsedNative.value().streamInfo.totalSamples != 0
        && parsedNative.value().streamInfo.totalSamples != totalAudioSamples) {
        return makeUnexpected(error("Ogg-FLAC sample count disagrees with STREAMINFO"));
    }
    if (totalSampleCount) *totalSampleCount = totalAudioSamples;
    return nativeBytes;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while demuxing Ogg-FLAC"));
} catch (const std::length_error&) {
    return makeUnexpected(error("Ogg-FLAC input exceeds container limits"));
}

Expected<std::vector<uint8_t>, FlacError> muxOggFlac(
    std::span<const uint8_t> nativeBytes,
    std::span<const uint32_t> frameSizes,
    uint64_t totalSamples,
    uint32_t blockSize) {
    auto parsedResult = parseMetadata(nativeBytes, false);
    if (!parsedResult) return makeUnexpected(parsedResult.error());
    const ParsedFile& parsed = parsedResult.value();
    if (frameSizes.empty()
        || (parsed.streamInfo.totalSamples != 0
            && parsed.streamInfo.totalSamples != totalSamples)) {
        return makeUnexpected(error("Invalid native FLAC frame layout for Ogg output"));
    }

    std::vector<std::vector<uint8_t>> metadataPackets;
    size_t metadataOffset = 4;
    while (metadataOffset < parsed.audioOffset) {
        const uint32_t payloadSize = readBe24(nativeBytes.data() + metadataOffset + 1);
        const size_t packetSize = size_t{4} + payloadSize;
        metadataPackets.emplace_back(
            nativeBytes.begin() + static_cast<std::ptrdiff_t>(metadataOffset),
            nativeBytes.begin()
                + static_cast<std::ptrdiff_t>(metadataOffset + packetSize));
        metadataOffset += packetSize;
    }
    if (metadataPackets.empty()) {
        return makeUnexpected(error("Ogg-FLAC output is missing STREAMINFO"));
    }
    const bool hasVorbisComments = std::any_of(
        metadataPackets.begin() + 1, metadataPackets.end(),
        [](const std::vector<uint8_t>& packet) {
            return (packet[0] & 0x7F) == 4;
        });
    if (!hasVorbisComments) {
        FlacMetadata defaultMetadata;
        auto commentsResult = makeVorbisComments(defaultMetadata);
        if (!commentsResult) return makeUnexpected(commentsResult.error());
        std::vector<uint8_t> commentBlock{
            0x04,
            static_cast<uint8_t>(commentsResult.value().size() >> 16),
            static_cast<uint8_t>(commentsResult.value().size() >> 8),
            static_cast<uint8_t>(commentsResult.value().size())
        };
        commentBlock.insert(
            commentBlock.end(), commentsResult.value().begin(),
            commentsResult.value().end());
        metadataPackets.insert(
            metadataPackets.begin() + 1, std::move(commentBlock));
    }
    for (std::vector<uint8_t>& packet : metadataPackets) {
        packet[0] &= 0x7F;
    }
    metadataPackets.back()[0] |= 0x80;
    if (metadataPackets.size() - 1
        > std::numeric_limits<uint16_t>::max()) {
        return makeUnexpected(error("Ogg-FLAC header packet count exceeds format limits"));
    }

    std::vector<uint8_t> identificationPacket{
        0x7F, 'F', 'L', 'A', 'C', 1, 0
    };
    appendBe16(
        identificationPacket,
        static_cast<uint16_t>(metadataPackets.size() - 1));
    identificationPacket.insert(
        identificationPacket.end(), {'f', 'L', 'a', 'C'});
    identificationPacket.insert(
        identificationPacket.end(), metadataPackets.front().begin(),
        metadataPackets.front().end());

    std::vector<uint8_t> oggBytes;
    uint32_t pageSequence = 0;
    const uint32_t streamSerial = readLe32(nativeBytes.data() + 26);
    auto appendPage = [&](uint8_t flags, uint64_t granulePosition,
                          std::span<const uint8_t> lacing,
                          std::span<const uint8_t> body) -> bool {
        if (lacing.size() > 255 || body.size() > 255 * 255) return false;
        const size_t pageOffset = oggBytes.size();
        oggBytes.insert(oggBytes.end(), {'O', 'g', 'g', 'S', 0, flags});
        appendLe64(oggBytes, granulePosition);
        appendLe32(oggBytes, streamSerial);
        appendLe32(oggBytes, pageSequence++);
        appendLe32(oggBytes, 0);
        oggBytes.push_back(static_cast<uint8_t>(lacing.size()));
        oggBytes.insert(oggBytes.end(), lacing.begin(), lacing.end());
        oggBytes.insert(oggBytes.end(), body.begin(), body.end());
        const uint32_t checksum = oggCrc(std::span<const uint8_t>(
            oggBytes.data() + pageOffset, oggBytes.size() - pageOffset));
        for (unsigned byte = 0; byte < 4; ++byte) {
            oggBytes[pageOffset + 22 + byte] =
                static_cast<uint8_t>(checksum >> (byte * 8));
        }
        return true;
    };

    auto appendPacket = [&](std::span<const uint8_t> packet,
                            uint64_t completedGranule, bool bos, bool eos)
        -> Expected<bool, FlacError> {
        if (packet.empty() || packet.size() > kMaxOggPacketLength) {
            return makeUnexpected(error("Ogg-FLAC packet exceeds container limits"));
        }
        size_t packetOffset = 0;
        bool firstPage = true;
        bool packetComplete = false;
        do {
            std::vector<uint8_t> lacing;
            std::vector<uint8_t> body;
            while (lacing.size() < 255 && packetOffset < packet.size()) {
                const size_t segmentSize = std::min<size_t>(
                    255, packet.size() - packetOffset);
                lacing.push_back(static_cast<uint8_t>(segmentSize));
                body.insert(
                    body.end(),
                    packet.begin() + static_cast<std::ptrdiff_t>(packetOffset),
                    packet.begin()
                        + static_cast<std::ptrdiff_t>(packetOffset + segmentSize));
                packetOffset += segmentSize;
            }
            if (packetOffset == packet.size()
                && (lacing.empty() || lacing.back() == 255)) {
                if (lacing.size() < 255) {
                    lacing.push_back(0);
                    packetComplete = true;
                }
            } else {
                packetComplete = packetOffset == packet.size();
            }
            uint8_t pageFlags = firstPage ? 0 : 0x01;
            if (firstPage && bos) pageFlags |= 0x02;
            if (packetComplete && eos) pageFlags |= 0x04;
            const uint64_t granule = packetComplete
                ? completedGranule : std::numeric_limits<uint64_t>::max();
            if (!appendPage(pageFlags, granule, lacing, body)) {
                return makeUnexpected(error("Unable to create Ogg-FLAC page"));
            }
            firstPage = false;
        } while (!packetComplete);
        return true;
    };

    auto identificationResult = appendPacket(
        identificationPacket, 0, true, false);
    if (!identificationResult) {
        return makeUnexpected(identificationResult.error());
    }
    for (size_t i = 1; i < metadataPackets.size(); ++i) {
        auto metadataResult = appendPacket(metadataPackets[i], 0, false, false);
        if (!metadataResult) return makeUnexpected(metadataResult.error());
    }

    size_t frameOffset = parsed.audioOffset;
    uint64_t samplesRemaining = totalSamples;
    uint64_t completedSamples = 0;
    for (size_t frameIndex = 0; frameIndex < frameSizes.size(); ++frameIndex) {
        const uint32_t frameSize = frameSizes[frameIndex];
        if (frameSize > nativeBytes.size() - frameOffset) {
            return makeUnexpected(error("Encoded FLAC frame exceeds native stream"));
        }
        const std::span<const uint8_t> frame(
            nativeBytes.data() + frameOffset, frameSize);
        auto decodedBlockSize = readOggFlacFrameBlockSize(frame);
        if (!decodedBlockSize) {
            return makeUnexpected(decodedBlockSize.error());
        }
        const uint64_t expectedBlockSize =
            std::min<uint64_t>(blockSize, samplesRemaining);
        if (decodedBlockSize.value() != expectedBlockSize
            || expectedBlockSize == 0) {
            return makeUnexpected(error("Encoded FLAC frame size disagrees with PCM input"));
        }
        samplesRemaining -= expectedBlockSize;
        completedSamples += expectedBlockSize;
        frameOffset += frameSize;
        auto frameResult = appendPacket(
            frame, completedSamples - 1, false,
            frameIndex + 1 == frameSizes.size());
        if (!frameResult) return makeUnexpected(frameResult.error());
    }
    if (frameOffset != nativeBytes.size() || samplesRemaining != 0) {
        return makeUnexpected(error("Encoded FLAC frames do not cover the PCM input"));
    }
    return oggBytes;
}

template <unsigned Order>
inline bool restoreLpcOrder(
    int64_t* __restrict s, size_t blockSize,
    const int64_t* __restrict c, int shift,
    int64_t minVal, uint64_t range) noexcept {
    uint64_t sumAbsCoef = 0;
    for (unsigned k = 0; k < Order; ++k) {
        sumAbsCoef += static_cast<uint64_t>(c[k] < 0 ? -c[k] : c[k]);
    }
    const uint64_t maxAbsSample = static_cast<uint64_t>(-minVal);
    const uint64_t oobMask = ~range;
    uint64_t oob = 0;

    if (maxAbsSample <= 65536ULL && sumAbsCoef * maxAbsSample < 0x7FFF0000ULL) {
        uint32_t c32[Order];
        uint32_t h[Order];
        for (unsigned k = 0; k < Order; ++k) {
            c32[k] = static_cast<uint32_t>(static_cast<int32_t>(c[k]));
            h[k] = static_cast<uint32_t>(static_cast<int32_t>(s[Order - 1 - k]));
        }
        size_t i = Order;
        if constexpr (Order >= 4 && Order <= 8) {
            for (; i + 3 < blockSize; i += 4) {
                uint32_t sum0 = 0, sum1 = 0, sum2 = 0, sum3 = 0;
                for (unsigned k = 0; k < Order - 3; ++k) {
                    const uint32_t hk = h[k];
                    sum0 += c32[k]     * hk;
                    sum1 += c32[k + 1] * hk;
                    sum2 += c32[k + 2] * hk;
                    sum3 += c32[k + 3] * hk;
                }
                {
                    const uint32_t ha = h[Order - 3];
                    const uint32_t hb = h[Order - 2];
                    const uint32_t hc = h[Order - 1];
                    sum0 += c32[Order - 3] * ha + c32[Order - 2] * hb + c32[Order - 1] * hc;
                    sum1 += c32[Order - 2] * ha + c32[Order - 1] * hb;
                    sum2 += c32[Order - 1] * ha;
                }
                const int64_t v0 = static_cast<int64_t>(static_cast<int32_t>(sum0) >> shift) + s[i + 0];
                const uint32_t u0 = static_cast<uint32_t>(v0);
                sum1 += c32[0] * u0;
                const int64_t v1 = static_cast<int64_t>(static_cast<int32_t>(sum1) >> shift) + s[i + 1];
                const uint32_t u1 = static_cast<uint32_t>(v1);
                sum2 += c32[1] * u0 + c32[0] * u1;
                const int64_t v2 = static_cast<int64_t>(static_cast<int32_t>(sum2) >> shift) + s[i + 2];
                const uint32_t u2 = static_cast<uint32_t>(v2);
                sum3 += c32[2] * u0 + c32[1] * u1 + c32[0] * u2;
                const int64_t v3 = static_cast<int64_t>(static_cast<int32_t>(sum3) >> shift) + s[i + 3];
                const uint32_t u3 = static_cast<uint32_t>(v3);

                oob |= static_cast<uint64_t>(v0 - minVal)
                     | static_cast<uint64_t>(v1 - minVal)
                     | static_cast<uint64_t>(v2 - minVal)
                     | static_cast<uint64_t>(v3 - minVal);
                s[i + 0] = v0;
                s[i + 1] = v1;
                s[i + 2] = v2;
                s[i + 3] = v3;

                if constexpr (Order > 4) {
                    for (unsigned k = Order - 1; k >= 4; --k) {
                        h[k] = h[k - 4];
                    }
                }
                h[3] = u0;
                h[2] = u1;
                h[1] = u2;
                h[0] = u3;
            }
            for (; i < blockSize; ++i) {
                uint32_t sum = 0;
                for (unsigned k = 0; k < Order; ++k) {
                    sum += c32[k] * h[k];
                }
                const int64_t v = static_cast<int64_t>(static_cast<int32_t>(sum) >> shift) + s[i];
                oob |= static_cast<uint64_t>(v - minVal);
                s[i] = v;
                for (unsigned k = Order - 1; k > 0; --k) {
                    h[k] = h[k - 1];
                }
                h[0] = static_cast<uint32_t>(v);
            }
        } else if constexpr (Order > 8) {
            uint32_t h0 = h[0];
            uint32_t h1 = h[1];
            for (; i + 1 < blockSize; i += 2) {
                uint32_t sum0 = c32[0] * h0 + c32[1] * h1 + c32[Order - 1] * static_cast<uint32_t>(s[i - Order]);
                uint32_t sum1 = c32[1] * h0 + c32[2] * h1;
                for (unsigned k = 2; k + 1 < Order; ++k) {
                    const uint32_t hk = static_cast<uint32_t>(s[i - 1 - k]);
                    sum0 += c32[k]     * hk;
                    sum1 += c32[k + 1] * hk;
                }
                const int64_t v0 = static_cast<int64_t>(static_cast<int32_t>(sum0) >> shift) + s[i + 0];
                const uint32_t u0 = static_cast<uint32_t>(v0);
                sum1 += c32[0] * u0;
                const int64_t v1 = static_cast<int64_t>(static_cast<int32_t>(sum1) >> shift) + s[i + 1];
                const uint32_t u1 = static_cast<uint32_t>(v1);
                oob |= static_cast<uint64_t>(v0 - minVal) | static_cast<uint64_t>(v1 - minVal);
                s[i + 0] = v0;
                s[i + 1] = v1;
                h1 = u0;
                h0 = u1;
            }
            for (; i < blockSize; ++i) {
                uint32_t sum = 0;
                for (unsigned k = 0; k < Order; ++k) {
                    sum += c32[k] * static_cast<uint32_t>(s[i - 1 - k]);
                }
                const int64_t v = static_cast<int64_t>(static_cast<int32_t>(sum) >> shift) + s[i];
                oob |= static_cast<uint64_t>(v - minVal);
                s[i] = v;
            }
        } else {
            for (; i < blockSize; ++i) {
                uint32_t sum = 0;
                for (unsigned k = 0; k < Order; ++k) {
                    sum += c32[k] * h[k];
                }
                const int64_t v = static_cast<int64_t>(static_cast<int32_t>(sum) >> shift) + s[i];
                oob |= static_cast<uint64_t>(v - minVal);
                s[i] = v;
                for (unsigned k = Order - 1; k > 0; --k) {
                    h[k] = h[k - 1];
                }
                h[0] = static_cast<uint32_t>(v);
            }
        }
        return (oob & oobMask) == 0;
    }

    uint64_t coef[Order];
    uint64_t h[Order];
    for (unsigned k = 0; k < Order; ++k) {
        coef[k] = static_cast<uint64_t>(c[k]);
        h[k] = static_cast<uint64_t>(s[Order - 1 - k]);
    }
    size_t i = Order;
    if constexpr (Order >= 4) {
        for (; i + 3 < blockSize; i += 4) {
            uint64_t sum0 = 0, sum1 = 0, sum2 = 0, sum3 = 0;
            for (unsigned k = 0; k < Order - 3; ++k) {
                const uint64_t hk = h[k];
                sum0 += coef[k]     * hk;
                sum1 += coef[k + 1] * hk;
                sum2 += coef[k + 2] * hk;
                sum3 += coef[k + 3] * hk;
            }
            {
                const uint64_t ha = h[Order - 3];
                const uint64_t hb = h[Order - 2];
                const uint64_t hc = h[Order - 1];
                sum0 += coef[Order - 3] * ha + coef[Order - 2] * hb + coef[Order - 1] * hc;
                sum1 += coef[Order - 2] * ha + coef[Order - 1] * hb;
                sum2 += coef[Order - 1] * ha;
            }
            const int64_t v0 = (static_cast<int64_t>(sum0) >> shift) + s[i + 0];
            const uint64_t u0 = static_cast<uint64_t>(v0);
            sum1 += coef[0] * u0;
            const int64_t v1 = (static_cast<int64_t>(sum1) >> shift) + s[i + 1];
            const uint64_t u1 = static_cast<uint64_t>(v1);
            sum2 += coef[1] * u0 + coef[0] * u1;
            const int64_t v2 = (static_cast<int64_t>(sum2) >> shift) + s[i + 2];
            const uint64_t u2 = static_cast<uint64_t>(v2);
            sum3 += coef[2] * u0 + coef[1] * u1 + coef[0] * u2;
            const int64_t v3 = (static_cast<int64_t>(sum3) >> shift) + s[i + 3];
            const uint64_t u3 = static_cast<uint64_t>(v3);

            oob |= static_cast<uint64_t>(v0 - minVal)
                 | static_cast<uint64_t>(v1 - minVal)
                 | static_cast<uint64_t>(v2 - minVal)
                 | static_cast<uint64_t>(v3 - minVal);
            s[i + 0] = v0;
            s[i + 1] = v1;
            s[i + 2] = v2;
            s[i + 3] = v3;

            if constexpr (Order > 4) {
                for (unsigned k = Order - 1; k >= 4; --k) {
                    h[k] = h[k - 4];
                }
            }
            h[3] = u0;
            h[2] = u1;
            h[1] = u2;
            h[0] = u3;
        }
    }
    for (; i < blockSize; ++i) {
        uint64_t sum = 0;
        for (unsigned k = 0; k < Order; ++k) {
            sum += coef[k] * h[k];
        }
        const int64_t v = (static_cast<int64_t>(sum) >> shift) + s[i];
        oob |= static_cast<uint64_t>(v - minVal);
        s[i] = v;
        for (unsigned k = Order - 1; k > 0; --k) {
            h[k] = h[k - 1];
        }
        h[0] = static_cast<uint64_t>(v);
    }
    return (oob & oobMask) == 0;
}

Expected<bool, FlacError> decodeSubframe(
    BitReader& bits, size_t blockSize, unsigned sampleBits,
    std::vector<int64_t>& samples) {
    uint64_t header = 0;
    if (!bits.read(8, header)) {
        return makeUnexpected(error("Truncated FLAC subframe header"));
    }
    if ((header & 0x80) != 0) {
        return makeUnexpected(error("Invalid FLAC subframe padding bit: "
                                    + std::to_string(header)));
    }

    const unsigned type = static_cast<unsigned>((header >> 1) & 0x3F);
    const bool hasWastedBits = (header & 1) != 0;
    unsigned wastedBits = 0;
    if (hasWastedBits) {
        uint64_t bit = 0;
        do {
            if (!bits.read(1, bit)) {
                return makeUnexpected(error("Truncated FLAC wasted-bits field"));
            }
            if (bit == 0) ++wastedBits;
            if (wastedBits >= sampleBits) {
                return makeUnexpected(error("Invalid FLAC wasted-bits count"));
            }
        } while (bit == 0);
        ++wastedBits;
        if (wastedBits >= sampleBits) {
            return makeUnexpected(error("Invalid FLAC wasted-bits count"));
        }
    }
    const unsigned effectiveBits = sampleBits - wastedBits;
    if (effectiveBits == 0 || effectiveBits > 63) {
        return makeUnexpected(error("Invalid FLAC effective bit depth"));
    }
    const int64_t effectiveMinimum = -(int64_t{1} << (effectiveBits - 1));
    const int64_t effectiveMaximum = (int64_t{1} << (effectiveBits - 1)) - 1;
    const uint64_t effectiveRange =
        static_cast<uint64_t>(effectiveMaximum - effectiveMinimum);
    samples.resize(blockSize);
    int64_t* __restrict s = samples.data();

    if (type == 0) {
        int64_t value = 0;
        if (!bits.readSigned(effectiveBits, value)) {
            return makeUnexpected(error("Truncated FLAC constant subframe"));
        }
        if (static_cast<uint64_t>(value - effectiveMinimum) > effectiveRange) {
            return makeUnexpected(error("Decoded FLAC sample exceeds subframe bit depth"));
        }
        if (wastedBits != 0) value *= int64_t{1} << wastedBits;
        std::fill_n(s, blockSize, value);
        return true;
    } else if (type == 1) {
        for (size_t i = 0; i < blockSize; ++i) {
            int64_t v = 0;
            if (!bits.readSigned(effectiveBits, v)) {
                return makeUnexpected(error("Truncated FLAC verbatim subframe"));
            }
            if (static_cast<uint64_t>(v - effectiveMinimum) > effectiveRange) {
                return makeUnexpected(error("Decoded FLAC sample exceeds subframe bit depth"));
            }
            s[i] = wastedBits != 0 ? (v * (int64_t{1} << wastedBits)) : v;
        }
        return true;
    }

    const bool fixed = type >= 8 && type <= 12;
    const bool lpc = type >= 32;
    if (!fixed && !lpc) {
        return makeUnexpected(error("Reserved FLAC subframe type"));
    }
    const unsigned order = fixed ? type - 8 : type - 31;
    if (order > blockSize) {
        return makeUnexpected(error("FLAC predictor order exceeds block size"));
    }
    for (unsigned i = 0; i < order; ++i) {
        if (!bits.readSigned(effectiveBits, s[i])) {
            return makeUnexpected(error("Truncated FLAC predictor warm-up"));
        }
        if (static_cast<uint64_t>(s[i] - effectiveMinimum) > effectiveRange) {
            return makeUnexpected(error("Decoded FLAC sample exceeds subframe bit depth"));
        }
    }

    unsigned precision = 0;
    int shift = 0;
    int64_t coefficients[32]{};
    if (lpc) {
        uint64_t rawPrecision = 0;
        int64_t rawShift = 0;
        if (!bits.read(4, rawPrecision) || rawPrecision == 15
            || !bits.readSigned(5, rawShift) || rawShift < 0) {
            return makeUnexpected(error("Invalid FLAC LPC parameters"));
        }
        precision = static_cast<unsigned>(rawPrecision) + 1;
        shift = static_cast<int>(rawShift);
        for (unsigned k = 0; k < order; ++k) {
            if (!bits.readSigned(precision, coefficients[k])) {
                return makeUnexpected(error("Truncated FLAC LPC coefficients"));
            }
        }
    }

    uint64_t method = 0, partitionOrder = 0;
    if (!bits.read(2, method) || method > 1 || !bits.read(4, partitionOrder)) {
        return makeUnexpected(error("Invalid FLAC residual coding method"));
    }
    const uint64_t partitionCount = uint64_t{1} << partitionOrder;
    if (partitionCount > blockSize || blockSize % partitionCount != 0) {
        return makeUnexpected(error("Invalid FLAC residual partition order"));
    }
    const uint64_t partitionSize = blockSize / partitionCount;
    if (partitionSize < order) {
        return makeUnexpected(error("FLAC residual partition is smaller than predictor order"));
    }
    const unsigned riceBits = method == 0 ? 4 : 5;
    const uint64_t escape = (uint64_t{1} << riceBits) - 1;
    size_t writePos = order;
    for (uint64_t partition = 0; partition < partitionCount; ++partition) {
        const size_t residualCount = static_cast<size_t>(
            partitionSize - (partition == 0 ? order : 0));
        uint64_t parameter = 0;
        if (!bits.read(riceBits, parameter)) {
            return makeUnexpected(error("Truncated FLAC Rice parameter"));
        }
        if (parameter == escape) {
            uint64_t width = 0;
            if (!bits.read(5, width)) {
                return makeUnexpected(error("Truncated FLAC escape width"));
            }
            const unsigned rawWidth = static_cast<unsigned>(width);
            if (rawWidth == 0) {
                std::fill_n(s + writePos, residualCount, int64_t{0});
            } else {
                for (size_t n = 0; n < residualCount; ++n) {
                    if (!bits.readSigned(rawWidth, s[writePos + n])) {
                        return makeUnexpected(error("Truncated FLAC escaped residual"));
                    }
                }
            }
        } else {
            const int status = bits.readRicePartition(
                s + writePos, residualCount, static_cast<unsigned>(parameter));
            if (status != 0) {
                if (status == 1) {
                    return makeUnexpected(error("Invalid FLAC Rice unary code"));
                }
                if (status == 3) {
                    return makeUnexpected(error("FLAC residual exceeds signed 32-bit range"));
                }
                return makeUnexpected(error("Invalid or overflowing FLAC Rice residual"));
            }
        }
        writePos += residualCount;
    }

    bool ok = true;
    if (fixed) {
        const uint64_t oobMask = ~effectiveRange;
        uint64_t oob = 0;
        if (order == 0) {
            for (size_t i = 0; i < blockSize; ++i) {
                oob |= static_cast<uint64_t>(s[i] - effectiveMinimum);
            }
        } else if (order == 1) {
            int64_t s1 = s[0];
            for (size_t i = 1; i < blockSize; ++i) {
                s1 = static_cast<int64_t>(static_cast<uint64_t>(s1) + static_cast<uint64_t>(s[i]));
                oob |= static_cast<uint64_t>(s1 - effectiveMinimum);
                s[i] = s1;
            }
        } else if (order == 2) {
            uint64_t s2 = static_cast<uint64_t>(s[0]);
            uint64_t s1 = static_cast<uint64_t>(s[1]);
            for (size_t i = 2; i < blockSize; ++i) {
                const uint64_t vu = (s1 << 1) - s2 + static_cast<uint64_t>(s[i]);
                const int64_t v = static_cast<int64_t>(vu);
                oob |= static_cast<uint64_t>(v - effectiveMinimum);
                s[i] = v; s2 = s1; s1 = vu;
            }
        } else if (order == 3) {
            uint64_t s3 = static_cast<uint64_t>(s[0]);
            uint64_t s2 = static_cast<uint64_t>(s[1]);
            uint64_t s1 = static_cast<uint64_t>(s[2]);
            for (size_t i = 3; i < blockSize; ++i) {
                const uint64_t vu = 3 * (s1 - s2) + s3 + static_cast<uint64_t>(s[i]);
                const int64_t v = static_cast<int64_t>(vu);
                oob |= static_cast<uint64_t>(v - effectiveMinimum);
                s[i] = v; s3 = s2; s2 = s1; s1 = vu;
            }
        } else if (order == 4) {
            uint64_t s4 = static_cast<uint64_t>(s[0]);
            uint64_t s3 = static_cast<uint64_t>(s[1]);
            uint64_t s2 = static_cast<uint64_t>(s[2]);
            uint64_t s1 = static_cast<uint64_t>(s[3]);
            for (size_t i = 4; i < blockSize; ++i) {
                const uint64_t vu = 4 * (s1 + s3) - 6 * s2 - s4 + static_cast<uint64_t>(s[i]);
                const int64_t v = static_cast<int64_t>(vu);
                oob |= static_cast<uint64_t>(v - effectiveMinimum);
                s[i] = v; s4 = s3; s3 = s2; s2 = s1; s1 = vu;
            }
        }
        ok = (oob & oobMask) == 0;
    } else {
        switch (order) {
        case 1:  ok = restoreLpcOrder<1>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 2:  ok = restoreLpcOrder<2>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 3:  ok = restoreLpcOrder<3>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 4:  ok = restoreLpcOrder<4>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 5:  ok = restoreLpcOrder<5>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 6:  ok = restoreLpcOrder<6>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 7:  ok = restoreLpcOrder<7>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 8:  ok = restoreLpcOrder<8>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 9:  ok = restoreLpcOrder<9>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 10: ok = restoreLpcOrder<10>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 11: ok = restoreLpcOrder<11>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 12: ok = restoreLpcOrder<12>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 13: ok = restoreLpcOrder<13>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 14: ok = restoreLpcOrder<14>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 15: ok = restoreLpcOrder<15>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        case 16: ok = restoreLpcOrder<16>(s, blockSize, coefficients, shift, effectiveMinimum, effectiveRange); break;
        default: {
            for (size_t i = order; i < blockSize; ++i) {
                int64_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
                unsigned k = 0;
                for (; k + 3 < order; k += 4) {
                    p0 += coefficients[k]     * s[i - 1 - k];
                    p1 += coefficients[k + 1] * s[i - 2 - k];
                    p2 += coefficients[k + 2] * s[i - 3 - k];
                    p3 += coefficients[k + 3] * s[i - 4 - k];
                }
                for (; k < order; ++k) {
                    p0 += coefficients[k] * s[i - 1 - k];
                }
                const int64_t v = ((p0 + p1 + p2 + p3) >> shift) + s[i];
                if (static_cast<uint64_t>(v - effectiveMinimum) > effectiveRange) {
                    ok = false; break;
                }
                s[i] = v;
            }
            break;
        }
        }
    }

    if (!ok) {
        return makeUnexpected(error("Decoded FLAC sample exceeds subframe bit depth"));
    }

    if (wastedBits != 0) {
        const int64_t scale = int64_t{1} << wastedBits;
        for (size_t i = 0; i < blockSize; ++i) {
            s[i] *= scale;
        }
    }
    return true;
}

inline uint64_t foldSigned(int64_t value) noexcept {
    return (static_cast<uint64_t>(value) << 1)
        ^ static_cast<uint64_t>(value >> 63);
}

inline unsigned signedBitWidth(int64_t value) noexcept {
    if (value == 0) return 0;
    const uint64_t magnitude = value < 0
        ? static_cast<uint64_t>(~value)
        : static_cast<uint64_t>(value);
    return static_cast<unsigned>(std::bit_width(magnitude)) + 1;
}

constexpr unsigned kMaxFastPartitionOrder = 6;
constexpr size_t kMaxFastPartitions = size_t{1} << kMaxFastPartitionOrder;

struct RicePlan {
    unsigned method = 0;
    unsigned partitionOrder = 0;
    uint64_t bitCost = std::numeric_limits<uint64_t>::max();
    std::array<uint8_t, kMaxFastPartitions> params{};
    std::array<uint8_t, kMaxFastPartitions> rawWidths{};
};

enum class SubframeKind : uint8_t {
    Verbatim = 0,
    Constant = 1,
    Fixed = 2,
    Lpc = 3
};

struct SubframePlan {
    SubframeKind kind = SubframeKind::Verbatim;
    unsigned order = 0;
    unsigned wastedBits = 0;
    unsigned effBitDepth = 0;
    unsigned precision = 0;
    int shift = 0;
    int64_t constantSample = 0;
    std::array<int64_t, 32> coeffs{};
    RicePlan rice{};
    uint64_t totalBits = std::numeric_limits<uint64_t>::max();
    std::vector<int64_t> residuals;
};

struct FrameScratch {
    std::array<std::vector<int64_t>, 8> channelSamples;
    std::vector<int64_t> mid;
    std::vector<int64_t> side;
    std::vector<int64_t> shifted;
    std::vector<int32_t> samples32;
    std::vector<double> windowed;
    std::vector<int64_t> residuals;
    std::vector<uint64_t> folded;
    std::vector<int32_t> residuals32;
    std::vector<uint32_t> folded32;
    std::array<SubframePlan, 4> stereoPlans;
    std::array<bool, 4> stereoReady{};
    std::array<SubframePlan, 8> multiPlans;
    std::vector<uint8_t> frameBytes;
    BitWriter writer;
};

template <typename ResT, typename FoldT>
inline uint64_t evalRicePartitionExact(
    const FoldT* __restrict folded, const ResT* __restrict res,
    size_t start, size_t count, uint64_t sum, uint64_t orAll,
    unsigned maxK, unsigned hdrBits, unsigned escapeParam,
    bool useAvx2,
    uint8_t& outParam, uint8_t& outRawWidth) noexcept {
    if (count == 0) {
        outParam = 0;
        outRawWidth = 0;
        return hdrBits;
    }
    const bool riceOk = (orAll <= 0xFFFFFFFFULL);
    uint64_t bestCost = std::numeric_limits<uint64_t>::max();
    unsigned bestParam = escapeParam;
    unsigned bestRawWidth = 0;

    if (riceOk) {
        if (sum == 0) {
            outParam = 0;
            outRawWidth = 0;
            return hdrBits + count;
        }
        /* Estimate optimal Rice k from mean folded value. */
        const uint64_t mean = sum / count;
        unsigned kEst = mean == 0 ? 0u : static_cast<unsigned>(std::bit_width(mean) - 1);
        if (kEst > maxK) kEst = maxK;

        const unsigned kLo = kEst > 0 ? kEst - 1 : 0;
        const unsigned kHi = kEst < maxK ? kEst + 1 : maxK;

        if (kLo + 2 == kHi) {
            uint64_t q0 = 0, q1 = 0, q2 = 0;
            const unsigned s0 = kLo, s1 = kLo + 1, s2 = kLo + 2;
#if defined(AUDIO_IO_HAS_NEON)
            if constexpr (std::is_same_v<FoldT, uint32_t>) {
                if (useAvx2 && count >= 8) {
                    simd::evalRiceSums3_32Neon(folded + start, count, s0, q0, q1, q2);
                } else {
                    for (size_t i = start; i < start + count; ++i) {
                        const uint64_t f = folded[i];
                        q0 += f >> s0;
                        q1 += f >> s1;
                        q2 += f >> s2;
                    }
                }
            } else if (useAvx2 && count >= 8) {
                simd::evalRiceSums3Neon(folded + start, count, s0, q0, q1, q2);
            } else {
                for (size_t i = start; i < start + count; ++i) {
                    const uint64_t f = folded[i];
                    q0 += f >> s0;
                    q1 += f >> s1;
                    q2 += f >> s2;
                }
            }
#elif defined(AUDIO_IO_HAS_AVX2_FMA)
            if constexpr (std::is_same_v<FoldT, uint64_t>) {
                if (useAvx2 && count >= 8) {
                    simd::evalRiceSums3Avx2(folded + start, count, s0, q0, q1, q2);
                } else {
                    for (size_t i = start; i < start + count; ++i) {
                        const uint64_t f = folded[i];
                        q0 += f >> s0;
                        q1 += f >> s1;
                        q2 += f >> s2;
                    }
                }
            } else {
                for (size_t i = start; i < start + count; ++i) {
                    const uint64_t f = folded[i];
                    q0 += f >> s0;
                    q1 += f >> s1;
                    q2 += f >> s2;
                }
            }
#else
            (void)useAvx2;
            {
                for (size_t i = start; i < start + count; ++i) {
                    const uint64_t f = folded[i];
                    q0 += f >> s0;
                    q1 += f >> s1;
                    q2 += f >> s2;
                }
            }
#endif
            const uint64_t c0 = hdrBits + q0 + count * (s0 + 1);
            const uint64_t c1 = hdrBits + q1 + count * (s1 + 1);
            const uint64_t c2 = hdrBits + q2 + count * (s2 + 1);
            bestCost = c0; bestParam = s0;
            if (c1 < bestCost) { bestCost = c1; bestParam = s1; }
            if (c2 < bestCost) { bestCost = c2; bestParam = s2; }
        } else {
            for (unsigned k = kLo; k <= kHi; ++k) {
                uint64_t q = 0;
                for (size_t i = start; i < start + count; ++i) {
                    q += static_cast<uint64_t>(folded[i]) >> k;
                }
                const uint64_t c = hdrBits + q + count * (k + 1);
                if (c < bestCost) {
                    bestCost = c;
                    bestParam = k;
                }
            }
        }
    }

    /* Check raw escaped encoding if it could possibly beat Rice or if Rice isn't representable. */
    const unsigned rawBound = orAll == 0 ? 0u : static_cast<unsigned>(std::bit_width(orAll));
    if (!riceOk || (rawBound <= 31 && hdrBits + 5 + count * rawBound < bestCost + count)) {
        unsigned rawWidth = 0;
        for (size_t i = start; i < start + count; ++i) {
            const unsigned w = signedBitWidth(static_cast<int64_t>(res[i]));
            if (w > rawWidth) rawWidth = w;
        }
        if (rawWidth <= 31) {
            const uint64_t escCost = hdrBits + 5 + count * rawWidth;
            if (escCost < bestCost) {
                bestCost = escCost;
                bestParam = escapeParam;
                bestRawWidth = rawWidth;
            }
        }
    }

    outParam = static_cast<uint8_t>(bestParam);
    outRawWidth = static_cast<uint8_t>(bestRawWidth);
    return bestCost;
}

template <typename ResT, typename FoldT>
bool chooseRicePlanFast(
    const ResT* __restrict res, size_t blockSize, unsigned predictorOrder,
    uint64_t maxAllowedBits, unsigned maxPartOrderCap, unsigned maxExactCands,
    bool useAvx2,
    std::vector<FoldT>& foldedBuf,
    RicePlan& outPlan) noexcept {
    const size_t residualCount = blockSize - predictorOrder;
    foldedBuf.resize(residualCount);
    FoldT* __restrict folded = foldedBuf.data();

    unsigned maxP = std::min<unsigned>(
        std::min<unsigned>(kMaxFastPartitionOrder, maxPartOrderCap),
        static_cast<unsigned>(std::countr_zero(blockSize)));
    while (maxP > 0 && (blockSize >> maxP) < predictorOrder) {
        --maxP;
    }

    const size_t leafCount = size_t{1} << maxP;
    const size_t leafBlockSize = blockSize >> maxP;

    std::array<uint64_t, kMaxFastPartitions> leafSum{};
    std::array<uint64_t, kMaxFastPartitions> leafOr{};

    /* Single pass: fold residuals and aggregate sum + OR per leaf partition. */
    size_t pos = 0;
    for (size_t leaf = 0; leaf < leafCount; ++leaf) {
        const size_t cnt = leafBlockSize - (leaf == 0 ? predictorOrder : 0);
        uint64_t sum = 0;
        uint64_t orv = 0;
#if defined(AUDIO_IO_HAS_NEON)
        if constexpr (std::is_same_v<FoldT, uint32_t>) {
            if (useAvx2 && cnt >= 8) {
                simd::foldAndSumResiduals32Neon(res + pos, cnt, folded + pos, sum, orv);
            } else {
                for (size_t i = 0; i < cnt; ++i) {
                    const uint32_t f = static_cast<uint32_t>(foldSigned(res[pos + i]));
                    folded[pos + i] = f;
                    sum += f;
                    orv |= f;
                }
            }
        } else if (useAvx2 && cnt >= 8) {
            simd::foldAndSumResidualsNeon(res + pos, cnt, folded + pos, sum, orv);
        } else {
            for (size_t i = 0; i < cnt; ++i) {
                const uint64_t f = foldSigned(res[pos + i]);
                folded[pos + i] = f;
                sum += f;
                orv |= f;
            }
        }
#elif defined(AUDIO_IO_HAS_AVX2_FMA)
        if constexpr (std::is_same_v<FoldT, uint64_t>) {
            if (useAvx2 && cnt >= 8) {
                simd::foldAndSumResidualsAvx2(res + pos, cnt, folded + pos, sum, orv);
            } else {
                for (size_t i = 0; i < cnt; ++i) {
                    const uint64_t f = foldSigned(res[pos + i]);
                    folded[pos + i] = f;
                    sum += f;
                    orv |= f;
                }
            }
        } else {
            for (size_t i = 0; i < cnt; ++i) {
                const FoldT f = static_cast<FoldT>(foldSigned(res[pos + i]));
                folded[pos + i] = f;
                sum += f;
                orv |= f;
            }
        }
#else
        {
            for (size_t i = 0; i < cnt; ++i) {
                const FoldT f = static_cast<FoldT>(foldSigned(res[pos + i]));
                folded[pos + i] = f;
                sum += f;
                orv |= f;
            }
        }
#endif
        leafSum[leaf] = sum;
        leafOr[leaf] = orv;
        pos += cnt;
    }

    /* Bottom-up estimation across partition orders maxP..0 to select best (method, order). */
    std::array<uint64_t, kMaxFastPartitions> curSum = leafSum;
    std::array<uint64_t, kMaxFastPartitions> curOr = leafOr;

    std::array<uint64_t, kMaxFastPartitionOrder + 1> estCost0{};
    std::array<uint64_t, kMaxFastPartitionOrder + 1> estCost1{};
    estCost0.fill(std::numeric_limits<uint64_t>::max());
    estCost1.fill(std::numeric_limits<uint64_t>::max());

    for (int p = static_cast<int>(maxP); p >= 0; --p) {
        const size_t partCount = size_t{1} << p;
        const size_t partBlock = blockSize >> p;
        uint64_t c0 = 6, c1 = 6;
        bool ok0 = true, ok1 = true;
        for (size_t j = 0; j < partCount; ++j) {
            const size_t cnt = partBlock - (j == 0 ? predictorOrder : 0);
            const uint64_t sum = curSum[j];
            const uint64_t orv = curOr[j];
            if (cnt == 0) {
                c0 += 4; c1 += 5;
                continue;
            }
            const bool riceOk = (orv <= 0xFFFFFFFFULL);
            const unsigned rawEst = orv == 0 ? 0u : static_cast<unsigned>(std::bit_width(orv));
            uint64_t best0 = std::numeric_limits<uint64_t>::max();
            uint64_t best1 = std::numeric_limits<uint64_t>::max();
            if (rawEst <= 31) {
                best0 = 9 + cnt * rawEst;
                best1 = 10 + cnt * rawEst;
            }
            if (riceOk) {
                if (sum == 0) {
                    best0 = std::min<uint64_t>(best0, 4 + cnt);
                    best1 = std::min<uint64_t>(best1, 5 + cnt);
                } else {
                    const uint64_t mean = sum / cnt;
                    const unsigned k1 = std::min<unsigned>(
                        30, mean == 0 ? 0u : static_cast<unsigned>(std::bit_width(mean) - 1));
                    const unsigned k0 = std::min<unsigned>(14, k1);

                    auto approxRice = [&](unsigned k, unsigned hdr) -> uint64_t {
                        const uint64_t remHalf = (cnt * ((uint64_t{1} << k) - 1)) >> 1;
                        const uint64_t qEst = sum > remHalf ? ((sum - remHalf) >> k) : 0;
                        return hdr + cnt * (k + 1) + qEst;
                    };
                    best0 = std::min(best0, approxRice(k0, 4));
                    best1 = std::min(best1, approxRice(k1, 5));
                }
            }
            if (best0 == std::numeric_limits<uint64_t>::max()) ok0 = false;
            else c0 += best0;
            if (best1 == std::numeric_limits<uint64_t>::max()) ok1 = false;
            else c1 += best1;
        }
        if (ok0) estCost0[static_cast<size_t>(p)] = c0;
        if (ok1) estCost1[static_cast<size_t>(p)] = c1;

        if (p > 0) {
            const size_t nextCount = partCount >> 1;
            for (size_t j = 0; j < nextCount; ++j) {
                curSum[j] = curSum[2 * j] + curSum[2 * j + 1];
                curOr[j] = curOr[2 * j] | curOr[2 * j + 1];
            }
        }
    }

    /* Pick the best estimated (method, p) and refine with exact cost (plus 2nd best if close). */
    unsigned bestEstP = 0, bestEstM = 0;
    uint64_t bestEstCost = std::numeric_limits<uint64_t>::max();
    unsigned secondEstP = 0, secondEstM = 0;
    uint64_t secondEstCost = std::numeric_limits<uint64_t>::max();

    for (unsigned p = 0; p <= maxP; ++p) {
        if (estCost0[p] < bestEstCost) {
            secondEstCost = bestEstCost; secondEstP = bestEstP; secondEstM = bestEstM;
            bestEstCost = estCost0[p]; bestEstP = p; bestEstM = 0;
        } else if (estCost0[p] < secondEstCost) {
            secondEstCost = estCost0[p]; secondEstP = p; secondEstM = 0;
        }
        if (estCost1[p] < bestEstCost) {
            secondEstCost = bestEstCost; secondEstP = bestEstP; secondEstM = bestEstM;
            bestEstCost = estCost1[p]; bestEstP = p; bestEstM = 1;
        } else if (estCost1[p] < secondEstCost) {
            secondEstCost = estCost1[p]; secondEstP = p; secondEstM = 1;
        }
    }
    if (bestEstCost == std::numeric_limits<uint64_t>::max()) return false;
    /* Fast rejection if even estimated cost is far above budget (~3% safety slack). */
    if (bestEstCost > maxAllowedBits + (residualCount >> 5) + 128) return false;

    auto evaluateExact = [&](unsigned p, unsigned method, RicePlan& plan) -> bool {
        const size_t partCount = size_t{1} << p;
        const size_t partBlock = blockSize >> p;
        const size_t leavesPerPart = leafCount >> p;
        const unsigned maxK = method == 0 ? 14u : 30u;
        const unsigned hdrBits = method == 0 ? 4u : 5u;
        const unsigned escapeParam = method == 0 ? 15u : 31u;

        plan.method = method;
        plan.partitionOrder = p;
        uint64_t total = 6;
        size_t start = 0;
        for (size_t j = 0; j < partCount; ++j) {
            const size_t cnt = partBlock - (j == 0 ? predictorOrder : 0);
            uint64_t pSum = 0, pOr = 0;
            const size_t lBase = j * leavesPerPart;
            for (size_t l = 0; l < leavesPerPart; ++l) {
                pSum += leafSum[lBase + l];
                pOr |= leafOr[lBase + l];
            }
            const uint64_t c = evalRicePartitionExact(
                folded, res, start, cnt, pSum, pOr, maxK, hdrBits, escapeParam,
                useAvx2, plan.params[j], plan.rawWidths[j]);
            if (c == std::numeric_limits<uint64_t>::max()) return false;
            total += c;
            if (total >= maxAllowedBits) return false;
            start += cnt;
        }
        plan.bitCost = total;
        return true;
    };

    RicePlan cand0{};
    bool hasWinner = false;
    if (evaluateExact(bestEstP, bestEstM, cand0)) {
        outPlan = cand0;
        hasWinner = true;
        maxAllowedBits = std::min(maxAllowedBits, outPlan.bitCost);
    }
    if (maxExactCands >= 2 && secondEstCost < std::numeric_limits<uint64_t>::max()
        && secondEstCost <= bestEstCost + 16) {
        RicePlan cand1{};
        if (evaluateExact(secondEstP, secondEstM, cand1)) {
            if (!hasWinner || cand1.bitCost < outPlan.bitCost) {
                outPlan = cand1;
                hasWinner = true;
            }
        }
    }
    return hasWinner;
}

void writeRicePlan(BitWriter& writer, const int64_t* __restrict res,
                   size_t blockSize, unsigned predictorOrder,
                   const RicePlan& plan) {
    const unsigned parameterBits = plan.method == 0 ? 4 : 5;
    const unsigned escapeParameter = (1u << parameterBits) - 1;
    writer.write(plan.method, 2);
    writer.write(plan.partitionOrder, 4);
    const size_t partCount = size_t{1} << plan.partitionOrder;
    const size_t partBlock = blockSize >> plan.partitionOrder;
    size_t start = 0;
    for (size_t j = 0; j < partCount; ++j) {
        const size_t cnt = partBlock - (j == 0 ? predictorOrder : 0);
        const unsigned param = plan.params[j];
        if (param == escapeParameter) {
            const unsigned rw = plan.rawWidths[j];
            writer.write(escapeParameter, parameterBits);
            writer.write(rw, 5);
            if (rw != 0) {
                for (size_t i = start; i < start + cnt; ++i) {
                    writer.write(static_cast<uint64_t>(res[i]), rw);
                }
            }
        } else {
            writer.write(param, parameterBits);
            const uint64_t mask = param == 0 ? 0 : (uint64_t{1} << param) - 1;
            for (size_t i = start; i < start + cnt; ++i) {
                writer.writeRice(foldSigned(res[i]), param, mask);
            }
        }
        start += cnt;
    }
}

bool calculateVerbatimSubframeBits(
    size_t sampleCount, unsigned bitDepth, uint64_t& bitCount) noexcept {
    if (bitDepth == 0) return false;
    const uint64_t count = static_cast<uint64_t>(sampleCount);
    const uint64_t maximum = std::numeric_limits<uint64_t>::max();
    if (count > (maximum - 8) / bitDepth) return false;
    bitCount = 8 + count * bitDepth;
    return true;
}

/* Single-pass Fixed 0..4 L1 estimator: returns estimated best bit cost AND best fixed order. */
uint64_t estimateFixedOrdersFast(
    const int64_t* __restrict samples, size_t n, unsigned bitDepth,
    unsigned& bestFixedOrder) noexcept {
    bestFixedOrder = 0;
    if (n == 0) return 8;

    bool isConst = true;
    uint64_t orAll = 0;
    std::array<uint64_t, 5> sumAbs{};

#if defined(AUDIO_IO_HAS_NEON)
    if (bitDepth <= 26 && n >= 16 && simd::hasNeon()) {
        std::array<uint64_t, 5> rawSumAbs{};
        simd::estimateFixedOrders32Neon(samples, n, isConst, orAll, rawSumAbs.data());
        if (isConst) return 8 + bitDepth;
        unsigned wasted = 0;
        if (orAll != 0) {
            wasted = static_cast<unsigned>(std::countr_zero(orAll));
            if (wasted >= bitDepth) wasted = bitDepth - 1;
        }
        for (size_t k = 0; k < 5; ++k) {
            sumAbs[k] = rawSumAbs[k] >> wasted;
        }
        const unsigned effBits = bitDepth - wasted;
        uint64_t best = 8 + wasted + static_cast<uint64_t>(n) * effBits;

        uint64_t bestOrderBits = std::numeric_limits<uint64_t>::max();
        for (unsigned order = 0; order <= 4 && order <= n; ++order) {
            const size_t cnt = n - order;
            uint64_t est = 8 + wasted + static_cast<uint64_t>(order) * effBits + 10;
            if (cnt > 0 && sumAbs[order] > 0) {
                const uint64_t sFolded = sumAbs[order] * 2;
                const uint64_t mean = sFolded / cnt;
                const unsigned k = mean == 0 ? 0u : static_cast<unsigned>(std::bit_width(mean) - 1);
                const uint64_t remHalf = (cnt * ((uint64_t{1} << std::min(k, 30u)) - 1)) >> 1;
                const uint64_t qEst = sFolded > remHalf ? ((sFolded - remHalf) >> std::min(k, 30u)) : 0;
                est += cnt * (k + 1) + qEst;
            } else {
                est += cnt;
            }
            if (est < bestOrderBits) {
                bestOrderBits = est;
                bestFixedOrder = order;
            }
            if (est < best) best = est;
        }
        return best;
    }
#endif

    const int64_t first = samples[0];
    for (size_t i = 0; i < n; ++i) {
        if (samples[i] != first) isConst = false;
        orAll |= static_cast<uint64_t>(samples[i]);
    }
    if (isConst) return 8 + bitDepth;

    unsigned wasted = 0;
    if (orAll != 0) {
        wasted = static_cast<unsigned>(std::countr_zero(orAll));
        if (wasted >= bitDepth) wasted = bitDepth - 1;
    }
    const unsigned effBits = bitDepth - wasted;
    uint64_t best = 8 + wasted + static_cast<uint64_t>(n) * effBits;

    int64_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    for (size_t i = 0; i < n; ++i) {
        const int64_t d0 = samples[i] >> wasted;
        sumAbs[0] += static_cast<uint64_t>(d0 < 0 ? -d0 : d0);
        if (i >= 1) {
            const int64_t d1 = d0 - p0;
            sumAbs[1] += static_cast<uint64_t>(d1 < 0 ? -d1 : d1);
            if (i >= 2) {
                const int64_t d2 = d1 - p1;
                sumAbs[2] += static_cast<uint64_t>(d2 < 0 ? -d2 : d2);
                if (i >= 3) {
                    const int64_t d3 = d2 - p2;
                    sumAbs[3] += static_cast<uint64_t>(d3 < 0 ? -d3 : d3);
                    if (i >= 4) {
                        const int64_t d4 = d3 - p3;
                        sumAbs[4] += static_cast<uint64_t>(d4 < 0 ? -d4 : d4);
                    }
                    p3 = d3;
                }
                p2 = d2;
            }
            p1 = d1;
        }
        p0 = d0;
    }

    uint64_t bestOrderBits = std::numeric_limits<uint64_t>::max();
    for (unsigned order = 0; order <= 4 && order <= n; ++order) {
        const size_t cnt = n - order;
        uint64_t est = 8 + wasted + static_cast<uint64_t>(order) * effBits + 10;
        if (cnt > 0 && sumAbs[order] > 0) {
            const uint64_t sFolded = sumAbs[order] * 2;
            const uint64_t mean = sFolded / cnt;
            const unsigned k = mean == 0 ? 0u : static_cast<unsigned>(std::bit_width(mean) - 1);
            const uint64_t remHalf = (cnt * ((uint64_t{1} << std::min(k, 30u)) - 1)) >> 1;
            const uint64_t qEst = sFolded > remHalf ? ((sFolded - remHalf) >> std::min(k, 30u)) : 0;
            est += cnt * (k + 1) + qEst;
        } else {
            est += cnt;
        }
        if (est < bestOrderBits) {
            bestOrderBits = est;
            bestFixedOrder = order;
        }
        if (est < best) best = est;
    }
    return best;
}

void computeFixedResiduals(
    const int64_t* __restrict s, size_t n, unsigned order,
    std::vector<int64_t>& out) {
    out.resize(n - order);
    int64_t* __restrict r = out.data();
    if (order == 0) {
        std::memcpy(r, s, n * sizeof(int64_t));
    } else if (order == 1) {
        for (size_t i = 1; i < n; ++i) r[i - 1] = s[i] - s[i - 1];
    } else if (order == 2) {
        for (size_t i = 2; i < n; ++i) r[i - 2] = s[i] - 2 * s[i - 1] + s[i - 2];
    } else if (order == 3) {
        for (size_t i = 3; i < n; ++i) {
            r[i - 3] = s[i] - 3 * (s[i - 1] - s[i - 2]) - s[i - 3];
        }
    } else {
        for (size_t i = 4; i < n; ++i) {
            r[i - 4] = s[i] - 4 * (s[i - 1] + s[i - 3]) + 6 * s[i - 2] + s[i - 4];
        }
    }
}

void computeLpcResiduals(
    const int64_t* __restrict s, const int32_t* __restrict s32,
    size_t n, unsigned effBitDepth,
    const int64_t* __restrict q, unsigned order, int shift,
    bool useAvx2,
    std::vector<int64_t>& out) {
    out.resize(n - order);
    int64_t* __restrict r = out.data();
#if defined(AUDIO_IO_HAS_AVX2_FMA)
    if (useAvx2 && s32 != nullptr && order > 0) {
        uint64_t sumAbsQ = 0;
        for (unsigned c = 0; c < order; ++c) {
            sumAbsQ += static_cast<uint64_t>(q[c] < 0 ? -q[c] : q[c]);
        }
        const uint64_t maxAbsSample = effBitDepth <= 31
            ? (uint64_t{1} << (effBitDepth - 1)) : uint64_t{0x80000000ULL};
        const bool safe32 = (effBitDepth <= 20)
            && (sumAbsQ * maxAbsSample < 0x7FFF0000ULL);
        simd::computeLpcResidualsAvx2(s, s32, n, q, order, shift, safe32, r);
        return;
    }
#elif defined(AUDIO_IO_HAS_NEON)
    if (useAvx2 && s32 != nullptr && order > 0) {
        uint64_t sumAbsQ = 0;
        for (unsigned c = 0; c < order; ++c) {
            sumAbsQ += static_cast<uint64_t>(q[c] < 0 ? -q[c] : q[c]);
        }
        const uint64_t maxAbsSample = effBitDepth <= 31
            ? (uint64_t{1} << (effBitDepth - 1)) : uint64_t{0x80000000ULL};
        const bool safe32 = (effBitDepth <= 20)
            && (sumAbsQ * maxAbsSample < 0x7FFF0000ULL);
        simd::computeLpcResidualsNeon(s, s32, n, q, order, shift, safe32, r);
        return;
    }
#else
    (void)s32;
    (void)effBitDepth;
    (void)useAvx2;
#endif
    size_t i = order;
    for (; i + 3 < n; i += 4) {
        int64_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
        for (unsigned c = 0; c < order; ++c) {
            const int64_t qc = q[c];
            p0 += qc * s[i - 1 - c];
            p1 += qc * s[i     - c];
            p2 += qc * s[i + 1 - c];
            p3 += qc * s[i + 2 - c];
        }
        r[i - order + 0] = s[i + 0] - (p0 >> shift);
        r[i - order + 1] = s[i + 1] - (p1 >> shift);
        r[i - order + 2] = s[i + 2] - (p2 >> shift);
        r[i - order + 3] = s[i + 3] - (p3 >> shift);
    }
    for (; i < n; ++i) {
        int64_t p = 0;
        for (unsigned c = 0; c < order; ++c) {
            p += q[c] * s[i - 1 - c];
        }
        r[i - order] = s[i] - (p >> shift);
    }
}

void calculateAutocorrelationFast(
    const int64_t* __restrict samples, const int32_t* __restrict samples32,
    size_t n, unsigned maxOrder,
    const std::vector<double>* window, bool useAvx2,
    std::vector<double>& windowedSamples,
    double* __restrict ac) noexcept {
    windowedSamples.resize(n);
    double* __restrict w = windowedSamples.data();
#if defined(AUDIO_IO_HAS_AVX2_FMA)
    if (useAvx2) {
        simd::autocorrelationAvx2Fma(
            samples, samples32, n, maxOrder,
            window != nullptr ? window->data() : nullptr,
            w, ac);
        return;
    }
#elif defined(AUDIO_IO_HAS_NEON)
    if (useAvx2) {
        simd::autocorrelationNeon(
            samples, samples32, n, maxOrder,
            window != nullptr ? window->data() : nullptr,
            w, ac);
        return;
    }
#else
    (void)samples32;
    (void)useAvx2;
#endif
    if (window != nullptr) {
        const double* __restrict win = window->data();
        for (size_t i = 0; i < n; ++i) {
            w[i] = static_cast<double>(samples[i]) * win[i];
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            w[i] = static_cast<double>(samples[i]);
        }
    }

    unsigned lag = 0;
    for (; lag + 3 <= maxOrder; lag += 4) {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        const size_t start = lag + 3;
        if (lag < n) s0 += w[lag] * w[0];
        if (lag + 1 < n) {
            s0 += w[lag + 1] * w[1];
            s1 += w[lag + 1] * w[0];
        }
        if (lag + 2 < n) {
            s0 += w[lag + 2] * w[2];
            s1 += w[lag + 2] * w[1];
            s2 += w[lag + 2] * w[0];
        }
        for (size_t i = start; i < n; ++i) {
            const double x = w[i];
            s0 += x * w[i - lag];
            s1 += x * w[i - lag - 1];
            s2 += x * w[i - lag - 2];
            s3 += x * w[i - lag - 3];
        }
        ac[lag + 0] = s0;
        ac[lag + 1] = s1;
        ac[lag + 2] = s2;
        ac[lag + 3] = s3;
    }
    for (; lag <= maxOrder; ++lag) {
        double s = 0.0;
        for (size_t i = lag; i < n; ++i) {
            s += w[i] * w[i - lag];
        }
        ac[lag] = s;
    }
}

constexpr std::array<double, 3> kLpcTukeyAlphas{
    0.5, 1.0, 0.25
};
using LpcWindowBank =
    std::array<std::vector<double>, kLpcTukeyAlphas.size()>;

struct FlacLevelProfile {
    unsigned windowCount = 0;
    std::array<unsigned, 3> windowMaxOrder{0, 0, 0};
    unsigned topMdlOrders = 1;
    double mdlTolFactor = 0.005;
    bool tryExtraQlpPrecision = false;
    unsigned maxRicePartOrder = 6;
    unsigned maxExactRiceCands = 2;
    unsigned stereoMaxPairs = 2;
    unsigned stereoTolDivisor = 100; // tol = est / divisor
};

constexpr FlacLevelProfile profileForLevel(int level) noexcept {
    switch (level) {
    case 0: return {0, {0,  0,  0}, 0, 0.000, false, 3, 1, 1, 100};
    case 1: return {0, {0,  0,  0}, 0, 0.000, false, 4, 1, 2,  35};
    case 2: return {1, {4,  0,  0}, 1, 0.000, false, 4, 1, 1, 100};
    case 3: return {1, {6,  0,  0}, 1, 0.000, false, 4, 1, 1, 100};
    case 4: return {1, {8,  0,  0}, 1, 0.000, false, 5, 1, 1, 100};
    case 5: return {1, {10, 0,  0}, 1, 0.005, false, 5, 2, 2, 120};
    case 6: return {1, {12, 0,  0}, 2, 0.005, false, 6, 2, 2,  80};
    case 7: return {2, {12, 16, 0}, 2, 0.006, false, 6, 2, 3,  45};
    default: // level 8
            return {3, {12, 16, 16}, 2, 0.010, true,  6, 2, 4,  25};
    }
}

LpcWindowBank makeLpcWindowBank(size_t sampleCount, unsigned windowCount) {
    LpcWindowBank windows;
    if (sampleCount <= 2 || windowCount == 0) return windows;

    const size_t count = std::min<size_t>(windowCount, kLpcTukeyAlphas.size());
    const double lastIndex = static_cast<double>(sampleCount - 1);
    for (size_t windowIndex = 0; windowIndex < count; ++windowIndex) {
        const double taperWidth =
            lastIndex * kLpcTukeyAlphas[windowIndex] * 0.5;
        if (taperWidth < 1.0) continue;

        std::vector<double>& window = windows[windowIndex];
        window.resize(sampleCount);
        for (size_t i = 0; i < sampleCount; ++i) {
            const double index = static_cast<double>(i);
            if (index < taperWidth) {
                window[i] = 0.5 - 0.5 * std::cos(
                    std::numbers::pi * index / taperWidth);
            } else if (index > lastIndex - taperWidth) {
                window[i] = 0.5 - 0.5 * std::cos(
                    std::numbers::pi * (lastIndex - index) / taperWidth);
            } else {
                window[i] = 1.0;
            }
        }
    }
    return windows;
}

bool tryLpcCandidate(
    const int64_t* __restrict samples, const int32_t* __restrict samples32,
    size_t n,
    unsigned effBitDepth, unsigned wastedBits,
    const double* __restrict coefficients, unsigned order, unsigned precision,
    const FlacLevelProfile& profile, bool useAvx2,
    FrameScratch& scratch, SubframePlan& best) {
    const double coeffMin = -static_cast<double>(int64_t{1} << (precision - 1));
    const double coeffMax = static_cast<double>((int64_t{1} << (precision - 1)) - 1);

    std::array<int64_t, 32> quantized{};
    int shift = 15;
    bool representable = false;
    for (; shift >= 0; --shift) {
        const double scale = std::ldexp(1.0, shift);
        double qErr = 0.0;
        representable = true;
        for (unsigned i = 0; i < order; ++i) {
            const double scaled = std::round(coefficients[i] * scale + qErr);
            if (!std::isfinite(scaled) || scaled < coeffMin || scaled > coeffMax) {
                representable = false;
                break;
            }
            quantized[i] = static_cast<int64_t>(scaled);
            qErr += coefficients[i] * scale - static_cast<double>(quantized[i]);
        }
        if (representable) break;
    }
    if (!representable) return false;

    const uint64_t headerBits = 8 + wastedBits
        + static_cast<uint64_t>(order) * effBitDepth
        + 9 + static_cast<uint64_t>(order) * precision;
    if (headerBits >= best.totalBits) return false;

    RicePlan rice{};
#if defined(AUDIO_IO_HAS_NEON)
    bool usedFast32 = false;
    if (useAvx2 && samples32 != nullptr && order > 0 && effBitDepth <= 20) {
        uint64_t sumAbsQ = 0;
        for (unsigned c = 0; c < order; ++c) {
            sumAbsQ += static_cast<uint64_t>(quantized[c] < 0 ? -quantized[c] : quantized[c]);
        }
        const uint64_t maxAbsSample = uint64_t{1} << (effBitDepth - 1);
        if (sumAbsQ * maxAbsSample < 0x7FFF0000ULL
            && ((sumAbsQ * maxAbsSample) >> shift) + maxAbsSample < 0x3FFF0000ULL) {
            usedFast32 = true;
            scratch.residuals32.resize(n - order);
            simd::computeLpcResiduals32Neon(
                samples32, n, quantized.data(), order, shift, scratch.residuals32.data());
            if (!chooseRicePlanFast(
                    scratch.residuals32.data(), n, order,
                    best.totalBits - headerBits,
                    profile.maxRicePartOrder, profile.maxExactRiceCands,
                    useAvx2, scratch.folded32, rice)) {
                return false;
            }
            const uint64_t totalBits = headerBits + rice.bitCost;
            if (totalBits < best.totalBits) {
                best.kind = SubframeKind::Lpc;
                best.order = order;
                best.wastedBits = wastedBits;
                best.effBitDepth = effBitDepth;
                best.precision = precision;
                best.shift = shift;
                best.coeffs = quantized;
                best.rice = rice;
                best.totalBits = totalBits;
                best.residuals.resize(n - order);
                const int32_t* __restrict r32 = scratch.residuals32.data();
                int64_t* __restrict r64 = best.residuals.data();
                for (size_t i = 0; i < n - order; ++i) r64[i] = r32[i];
                return true;
            }
            return false;
        }
    }
    if (!usedFast32)
#endif
    {
        computeLpcResiduals(
            samples, samples32, n, effBitDepth,
            quantized.data(), order, shift, useAvx2, scratch.residuals);
        if (!chooseRicePlanFast(
                scratch.residuals.data(), n, order,
                best.totalBits - headerBits,
                profile.maxRicePartOrder, profile.maxExactRiceCands,
                useAvx2, scratch.folded, rice)) {
            return false;
        }
        const uint64_t totalBits = headerBits + rice.bitCost;
        if (totalBits < best.totalBits) {
            best.kind = SubframeKind::Lpc;
            best.order = order;
            best.wastedBits = wastedBits;
            best.effBitDepth = effBitDepth;
            best.precision = precision;
            best.shift = shift;
            best.coeffs = quantized;
            best.rice = rice;
            best.totalBits = totalBits;
            best.residuals.swap(scratch.residuals);
            return true;
        }
    }
    return false;
}

void planSubframe(
    const std::vector<int64_t>& rawSamples, unsigned bitDepth,
    const LpcWindowBank& windows, const FlacLevelProfile& profile,
    bool useAvx2, FrameScratch& scratch,
    SubframePlan& best, int precomputedFixedOrder = -1) {
    const size_t n = rawSamples.size();
    const int64_t* raw = rawSamples.data();

    /* Single scan: check constant + wasted trailing zero bits. */
    const int64_t first = raw[0];
    bool isConst = true;
    uint64_t orAll = 0;
    for (size_t i = 0; i < n; ++i) {
        if (raw[i] != first) isConst = false;
        orAll |= static_cast<uint64_t>(raw[i]);
    }

    best.kind = SubframeKind::Verbatim;
    best.order = 0;
    best.wastedBits = 0;
    best.effBitDepth = bitDepth;
    best.totalBits = std::numeric_limits<uint64_t>::max();
    uint64_t verbatimBits = 0;
    if (calculateVerbatimSubframeBits(n, bitDepth, verbatimBits)) {
        best.totalBits = verbatimBits;
    }

    if (isConst) {
        const uint64_t constBits = 8 + bitDepth;
        if (constBits < best.totalBits) {
            best.kind = SubframeKind::Constant;
            best.wastedBits = 0;
            best.effBitDepth = bitDepth;
            best.constantSample = first;
            best.totalBits = constBits;
        }
        return;
    }

    unsigned wastedBits = 0;
    if (orAll != 0) {
        wastedBits = static_cast<unsigned>(std::countr_zero(orAll));
        if (wastedBits >= bitDepth) wastedBits = bitDepth - 1;
    }
    const unsigned effBitDepth = bitDepth - wastedBits;
    const int64_t* samples = raw;
    if (wastedBits != 0) {
        scratch.shifted.resize(n);
        int64_t* dst = scratch.shifted.data();
        for (size_t i = 0; i < n; ++i) {
            dst[i] = raw[i] >> wastedBits;
        }
        samples = dst;
        uint64_t wVerb = 0;
        if (calculateVerbatimSubframeBits(n, effBitDepth, wVerb)
            && wVerb + wastedBits < best.totalBits) {
            best.kind = SubframeKind::Verbatim;
            best.wastedBits = wastedBits;
            best.effBitDepth = effBitDepth;
            best.totalBits = wVerb + wastedBits;
        }
    }

    /* Evaluate best Fixed predictor order (reusing stereo pre-estimate when available). */
    unsigned bestFixedOrder = 0;
    if (wastedBits == 0 && precomputedFixedOrder >= 0) {
        bestFixedOrder = static_cast<unsigned>(precomputedFixedOrder);
    } else {
        estimateFixedOrdersFast(samples, n, effBitDepth, bestFixedOrder);
    }
    auto tryFixed = [&](unsigned order) {
        if (order > n) return;
        const uint64_t headerBits = 8 + wastedBits
            + static_cast<uint64_t>(order) * effBitDepth;
        if (headerBits >= best.totalBits) return;
        computeFixedResiduals(samples, n, order, scratch.residuals);
        RicePlan rice{};
        if (chooseRicePlanFast(
                scratch.residuals.data(), n, order,
                best.totalBits - headerBits,
                profile.maxRicePartOrder, profile.maxExactRiceCands,
                useAvx2, scratch.folded, rice)) {
            const uint64_t totalBits = headerBits + rice.bitCost;
            if (totalBits < best.totalBits) {
                best.kind = SubframeKind::Fixed;
                best.order = order;
                best.wastedBits = wastedBits;
                best.effBitDepth = effBitDepth;
                best.rice = rice;
                best.totalBits = totalBits;
                best.residuals.swap(scratch.residuals);
            }
        }
    };
    tryFixed(bestFixedOrder);

    /* LPC search configured by compression level profile. */
    if (n > 4 && profile.windowCount > 0) {
        const int32_t* samples32 = nullptr;
        if (useAvx2 && effBitDepth <= 31) {
            scratch.samples32.resize(n);
            int32_t* __restrict dst32 = scratch.samples32.data();
#if defined(AUDIO_IO_HAS_NEON)
            simd::narrowInt64ToInt32Neon(samples, n, dst32);
#else
            for (size_t i = 0; i < n; ++i) {
                dst32[i] = static_cast<int32_t>(samples[i]);
            }
#endif
            samples32 = dst32;
        }

        const unsigned basePrecision = (effBitDepth <= 16) ? 12u : 15u;
        const double halfN = 0.5 * static_cast<double>(n);
        const double invN = 1.0 / static_cast<double>(n);
        const double bitsPerOrder = static_cast<double>(effBitDepth + basePrecision);

        std::array<double, 32> bestLpcFloatCoeffs{};
        unsigned bestLpcOrder = 0;

        for (size_t winIdx = 0; winIdx < profile.windowCount; ++winIdx) {
            const unsigned capOrder = profile.windowMaxOrder[winIdx];
            if (capOrder == 0) continue;
            const unsigned maxOrder = std::min<unsigned>(
                capOrder, static_cast<unsigned>(n - 1));
            const std::vector<double>* window =
                windows[winIdx].empty() ? nullptr : &windows[winIdx];

            double ac[33]{};
            calculateAutocorrelationFast(
                samples, samples32, n, maxOrder, window, useAvx2, scratch.windowed, ac);
            if (ac[0] <= 0.0 || !std::isfinite(ac[0])) continue;

            std::array<std::array<double, 33>, 33> allCoeffs{};
            std::array<double, 33> coeffs{};
            std::array<double, 33> prev{};
            double predErr = ac[0];

            std::array<unsigned, 3> candOrders{0, 0, 0};
            std::array<double, 3> candScores{
                std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity()
            };

            for (unsigned order = 1; order <= maxOrder; ++order) {
                double num = ac[order];
                for (unsigned i = 1; i < order; ++i) {
                    num -= coeffs[i] * ac[order - i];
                }
                const double refl = num / predErr;
                if (!std::isfinite(refl) || std::abs(refl) >= 0.999999) break;
                prev = coeffs;
                for (unsigned i = 1; i < order; ++i) {
                    coeffs[i] = prev[i] - refl * prev[order - i];
                }
                coeffs[order] = refl;
                predErr *= (1.0 - refl * refl);
                allCoeffs[order] = coeffs;

                const double variance = std::max(predErr * invN, 1.0e-12);
                const double score =
                    static_cast<double>(order) * bitsPerOrder
                    + halfN * std::log2(variance);
                if (score < candScores[0]) {
                    candScores[2] = candScores[1]; candOrders[2] = candOrders[1];
                    candScores[1] = candScores[0]; candOrders[1] = candOrders[0];
                    candScores[0] = score; candOrders[0] = order;
                } else if (score < candScores[1]) {
                    candScores[2] = candScores[1]; candOrders[2] = candOrders[1];
                    candScores[1] = score; candOrders[1] = order;
                } else if (score < candScores[2]) {
                    candScores[2] = score; candOrders[2] = order;
                }
                if (predErr <= ac[0] * 1.0e-12) break;
            }

            /* On secondary apodization windows, evaluate the top MDL order (and
             * 2nd only when tightly tied) to avoid redundant residual/Rice passes. */
            const unsigned evalOrders = std::min<unsigned>(
                (winIdx == 0) ? profile.topMdlOrders : std::min<unsigned>(profile.topMdlOrders, 2u),
                3u);
            for (unsigned ci = 0; ci < evalOrders; ++ci) {
                const unsigned ord = candOrders[ci];
                if (ord == 0) break;
                const double tol = (winIdx == 0)
                    ? profile.mdlTolFactor
                    : (profile.mdlTolFactor * 0.5);
                if (ci > 0 && candScores[ci] > candScores[0] + tol * static_cast<double>(n)) {
                    break;
                }
                if (tryLpcCandidate(
                        samples, samples32, n, effBitDepth, wastedBits,
                        allCoeffs[ord].data() + 1, ord, basePrecision,
                        profile, useAvx2, scratch, best)) {
                    bestLpcOrder = ord;
                    std::copy_n(allCoeffs[ord].data() + 1, ord, bestLpcFloatCoeffs.begin());
                }
            }
        }

        /* Refine ONLY the winning LPC predictor with 14-bit QLP precision at L8
         * instead of re-evaluating 14-bit precision across every losing candidate! */
        if (profile.tryExtraQlpPrecision && effBitDepth <= 16
            && best.kind == SubframeKind::Lpc && bestLpcOrder >= 4) {
            tryLpcCandidate(
                samples, samples32, n, effBitDepth, wastedBits,
                bestLpcFloatCoeffs.data(), bestLpcOrder, 14u,
                profile, useAvx2, scratch, best);
        }
    }
}

void writeSubframePlan(
    BitWriter& writer, const std::vector<int64_t>& rawSamples,
    const SubframePlan& plan) {
    const size_t n = rawSamples.size();
    const uint64_t wastedFlag = plan.wastedBits != 0 ? 1ULL : 0ULL;
    uint64_t typeCode = 0;
    if (plan.kind == SubframeKind::Constant) typeCode = 0;
    else if (plan.kind == SubframeKind::Verbatim) typeCode = 1;
    else if (plan.kind == SubframeKind::Fixed) typeCode = 8 + plan.order;
    else typeCode = 31 + plan.order;

    writer.write((typeCode << 1) | wastedFlag, 8);
    if (plan.wastedBits != 0) {
        writer.writeZeros(plan.wastedBits - 1);
        writer.write(1, 1);
    }

    const unsigned effBits = plan.effBitDepth;
    if (plan.kind == SubframeKind::Constant) {
        writer.write(static_cast<uint64_t>(plan.constantSample), effBits);
        return;
    }
    if (plan.kind == SubframeKind::Verbatim) {
        if (plan.wastedBits == 0) {
            for (size_t i = 0; i < n; ++i) {
                writer.write(static_cast<uint64_t>(rawSamples[i]), effBits);
            }
        } else {
            for (size_t i = 0; i < n; ++i) {
                writer.write(
                    static_cast<uint64_t>(rawSamples[i] >> plan.wastedBits), effBits);
            }
        }
        return;
    }

    for (unsigned i = 0; i < plan.order; ++i) {
        const int64_t v = plan.wastedBits == 0
            ? rawSamples[i] : (rawSamples[i] >> plan.wastedBits);
        writer.write(static_cast<uint64_t>(v), effBits);
    }
    if (plan.kind == SubframeKind::Lpc) {
        writer.write(plan.precision - 1, 4);
        writer.write(static_cast<uint64_t>(plan.shift), 5);
        for (unsigned i = 0; i < plan.order; ++i) {
            writer.write(static_cast<uint64_t>(plan.coeffs[i]), plan.precision);
        }
    }
    writeRicePlan(writer, plan.residuals.data(), n, plan.order, plan.rice);
}

} // namespace

Expected<std::vector<uint8_t>, FlacError> FlacCodec::encode(
    const FlacAudio& audio, int bitDepth, const FlacMetadata* metadata,
    FlacEncodeOptions options) const try {
    if (bitDepth < 4 || bitDepth > 32) {
        return makeUnexpected(error("FLAC bit depth must be between 4 and 32"));
    }
    const int64_t scale = int64_t{1} << (bitDepth - 1);
    FlacPcmAudio pcm{};
    pcm.format = audio.format;
    pcm.format.bitDepth = bitDepth;
    pcm.samples.resize(audio.samples.size());
#if defined(AUDIO_IO_HAS_NEON)
    if (bitDepth <= 24 && simd::hasNeon()) {
        if (!simd::scaleFloatToInt32Neon(
                audio.samples.data(), audio.samples.size(),
                static_cast<float>(scale),
                static_cast<int32_t>(-scale),
                static_cast<int32_t>(scale - 1),
                pcm.samples.data())) {
            return makeUnexpected(error("FLAC input contains a non-finite sample"));
        }
    } else
#endif
    {
        for (size_t i = 0; i < audio.samples.size(); ++i) {
            const float sample = audio.samples[i];
            if (!std::isfinite(sample)) {
                return makeUnexpected(error("FLAC input contains a non-finite sample"));
            }
            const double scaled = std::round(static_cast<double>(sample) * scale);
            pcm.samples[i] = static_cast<int32_t>(std::clamp(
                scaled, static_cast<double>(-scale),
                static_cast<double>(scale - 1)));
        }
    }
    return encodePcm(pcm, metadata, options);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while encoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC encode input exceeds container limits"));
}

Expected<std::vector<uint8_t>, FlacError> FlacCodec::encodePcm(
    const FlacPcmAudio& audio, const FlacMetadata* metadata,
    FlacEncodeOptions options) const try {
    const int bitDepth = audio.format.bitDepth;
    if (bitDepth < 4 || bitDepth > 32) {
        return makeUnexpected(error("FLAC bit depth must be between 4 and 32"));
    }
    const int channels = audio.format.channelCount;
    const int sampleRate = audio.format.sampleRateHz;
    if (channels < 1 || channels > 8 || sampleRate < 1 || sampleRate > 0xFFFFF) {
        return makeUnexpected(error("FLAC requires 1-8 channels and a valid sample rate"));
    }
    if (audio.samples.size() % static_cast<size_t>(channels) != 0) {
        return makeUnexpected(error("Audio sample count is not divisible by channel count"));
    }
    const int64_t scale = int64_t{1} << (bitDepth - 1);
    const int64_t minimumSample = -scale;
    const int64_t maximumSample = scale - 1;
    const uint64_t frameCount = audio.samples.size() / static_cast<size_t>(channels);
    if (frameCount == 0 || frameCount > 0xFFFFFFFFF) {
        return makeUnexpected(error("FLAC encoder requires 1 to 2^36-1 sample frames"));
    }
    if (options.threadCount > kMaxEncodeThreads) {
        return makeUnexpected(error("FLAC encoder supports at most 32 threads"));
    }
    if (options.container != FlacContainer::Native
        && options.container != FlacContainer::Ogg) {
        return makeUnexpected(error("Unsupported FLAC output container"));
    }
    if (options.blockSize < kFlacMinimumBlockSize
        || options.blockSize > kFlacMaximumBlockSize) {
        return makeUnexpected(error(
            "FLAC encoder block size must be between 16 and 65535 samples"));
    }
    if (options.compressionLevel < kFlacMinCompressionLevel
        || options.compressionLevel > kFlacMaxCompressionLevel) {
        return makeUnexpected(error(
            "FLAC compression level must be between 0 and 8"));
    }
    const FlacLevelProfile levelProfile = profileForLevel(options.compressionLevel);
    const bool useAvx2 = simd::hasAvx2Fma() || simd::hasNeon();
    const uint32_t blockSizePerFrame = options.blockSize;
    if (bitDepth < 32) {
        const uint64_t sampleMask = ~static_cast<uint64_t>(maximumSample - minimumSample);
        uint64_t oob = 0;
        const int32_t* __restrict src = audio.samples.data();
        const size_t nSamples = audio.samples.size();
        for (size_t i = 0; i < nSamples; ++i) {
            oob |= static_cast<uint64_t>(static_cast<int64_t>(src[i]) - minimumSample);
        }
        if ((oob & sampleMask) != 0) {
            return makeUnexpected(error("FLAC PCM sample exceeds the declared bit depth"));
        }
    }

    uint8_t sampleRateCode = 0;
    uint16_t sampleRateExtra = 0;
    if (sampleRate == 88200) sampleRateCode = 1;
    else if (sampleRate == 176400) sampleRateCode = 2;
    else if (sampleRate == 192000) sampleRateCode = 3;
    else if (sampleRate == 8000) sampleRateCode = 4;
    else if (sampleRate == 16000) sampleRateCode = 5;
    else if (sampleRate == 22050) sampleRateCode = 6;
    else if (sampleRate == 24000) sampleRateCode = 7;
    else if (sampleRate == 32000) sampleRateCode = 8;
    else if (sampleRate == 44100) sampleRateCode = 9;
    else if (sampleRate == 48000) sampleRateCode = 10;
    else if (sampleRate == 96000) sampleRateCode = 11;
    else if (sampleRate % 1000 == 0 && sampleRate / 1000 <= 255) {
        sampleRateCode = 12;
        sampleRateExtra = static_cast<uint16_t>(sampleRate / 1000);
    } else if (sampleRate <= 65535) {
        sampleRateCode = 13;
        sampleRateExtra = static_cast<uint16_t>(sampleRate);
    } else if (sampleRate % 10 == 0 && sampleRate / 10 <= 65535) {
        sampleRateCode = 14;
        sampleRateExtra = static_cast<uint16_t>(sampleRate / 10);
    }
    const uint8_t sampleSizeCode = bitDepth == 8 ? 1
        : bitDepth == 12 ? 2
        : bitDepth == 16 ? 4
        : bitDepth == 20 ? 5
        : bitDepth == 24 ? 6
        : 0;

    std::vector<uint8_t> output{'f', 'L', 'a', 'C'};
    std::vector<uint8_t> comments;
    bool hasComments = false;
    std::vector<uint8_t> picture;
    bool hasPicture = false;
    std::vector<uint8_t> seekTable;
    std::vector<uint64_t> seekFrameNumbers;
    std::vector<std::pair<uint8_t, const std::vector<uint8_t>*>> followingMetadata;
    if (metadata) {
        auto commentsResult = makeVorbisComments(*metadata);
        if (!commentsResult) return makeUnexpected(commentsResult.error());
        comments = std::move(commentsResult.value());
        hasComments = !metadata->title.empty() || !metadata->artist.empty()
            || !metadata->album.empty() || !metadata->genre.empty()
            || !metadata->comment.empty() || !metadata->lyrics.empty() || metadata->year > 0
            || metadata->trackNumber > 0
            || !metadata->additionalComments.empty() || !metadata->lyrics.empty()
            || metadata->vorbisVendor != "audio-io FLAC";
        hasPicture = metadata->pictureBlocks.empty()
            && !metadata->coverArtData.empty();
        if (hasPicture) {
            auto pictureResult = makePictureBlock(*metadata);
            if (!pictureResult) return makeUnexpected(pictureResult.error());
            picture = std::move(pictureResult.value());
        }
        if (metadata->seekPoints.size() > kMaxMetadataLength / 18) {
            return makeUnexpected(error("FLAC SEEKTABLE exceeds metadata block limit"));
        }
        bool foundPlaceholder = false;
        bool foundPrevious = false;
        uint64_t previousSampleNumber = 0;
        uint64_t previousFrameNumber = kFlacSeekPointPlaceholder;
        for (const FlacSeekPoint& point : metadata->seekPoints) {
            if (point.sampleNumber == kFlacSeekPointPlaceholder) {
                foundPlaceholder = true;
                appendBe64(seekTable, kFlacSeekPointPlaceholder);
                appendBe64(seekTable, 0);
                appendBe16(seekTable, 0);
                seekFrameNumbers.push_back(kFlacSeekPointPlaceholder);
                continue;
            }
            if (foundPlaceholder || point.sampleNumber >= frameCount
                || (foundPrevious && point.sampleNumber <= previousSampleNumber)) {
                return makeUnexpected(error("Invalid FLAC seek point ordering or sample number"));
            }
            const uint64_t frameNumber =
                point.sampleNumber / blockSizePerFrame;
            const uint64_t frameSampleNumber =
                frameNumber * blockSizePerFrame;
            foundPrevious = true;
            previousSampleNumber = point.sampleNumber;
            if (frameNumber == previousFrameNumber) continue;
            previousFrameNumber = frameNumber;
            appendBe64(seekTable, frameSampleNumber);
            appendBe64(seekTable, 0);
            appendBe16(seekTable, 0);
            seekFrameNumbers.push_back(frameNumber);
        }
        if (hasComments) {
            followingMetadata.emplace_back(static_cast<uint8_t>(4), &comments);
        }
        if (!seekTable.empty()) {
            followingMetadata.emplace_back(static_cast<uint8_t>(3), &seekTable);
        }
        if (hasPicture) {
            followingMetadata.emplace_back(static_cast<uint8_t>(6), &picture);
        }
        const bool hasSeekTable = !seekTable.empty();
        if (metadata->opaqueBlocks.size() > kMaxPreservedMetadataBlocks
            || metadata->pictureBlocks.size()
                > kMaxPreservedMetadataBlocks - metadata->opaqueBlocks.size()
            || static_cast<size_t>(hasPicture) + static_cast<size_t>(hasSeekTable)
                > kMaxPreservedMetadataBlocks - metadata->opaqueBlocks.size()
                    - metadata->pictureBlocks.size()) {
            return makeUnexpected(error("Too many preserved FLAC metadata blocks"));
        }
        size_t preservedMetadataBytes = picture.size() + seekTable.size();
        bool hasSmallFileIcon = false;
        bool hasFileIcon = false;
        for (const FlacMetadataBlock& block : metadata->pictureBlocks) {
            FlacMetadata parsedPicture;
            bool hasFrontCover = false;
            if (block.type != 6
                || block.data.size() > kMaxMetadataLength
                || !readPicture(block.data.data(), block.data.size(),
                                parsedPicture, hasFrontCover)) {
                return makeUnexpected(error("Malformed FLAC picture block"));
            }
            const uint32_t pictureType = readBe32(block.data.data());
            if ((pictureType == 1 && hasSmallFileIcon)
                || (pictureType == 2 && hasFileIcon)) {
                return makeUnexpected(error("Duplicate FLAC icon picture type"));
            }
            hasSmallFileIcon |= pictureType == 1;
            hasFileIcon |= pictureType == 2;
            if (block.data.size()
                > kMaxPreservedMetadataBytes - preservedMetadataBytes) {
                return makeUnexpected(error("Preserved FLAC metadata exceeds the 64 MiB limit"));
            }
            preservedMetadataBytes += block.data.size();
            followingMetadata.emplace_back(block.type, &block.data);
        }
        for (const FlacMetadataBlock& block : metadata->opaqueBlocks) {
            if (block.type != 1 && block.type != 2 && block.type != 5
                && (block.type < 7 || block.type > 126)) {
                return makeUnexpected(error(
                    "Opaque FLAC metadata block type must be 1, 2, 5, or between 7 and 126"));
            }
            if (block.type == 1
                && std::any_of(block.data.begin(), block.data.end(), [](uint8_t byte) {
                    return byte != 0;
                })) {
                return makeUnexpected(error("Malformed FLAC PADDING block"));
            }
            if (block.type == 2 && block.data.size() < 4) {
                return makeUnexpected(error("Malformed FLAC APPLICATION block"));
            }
            if (block.type == 5
                && !validateCueSheet(block.data.data(), block.data.size())) {
                return makeUnexpected(error("Malformed FLAC CUESHEET block"));
            }
            if (block.data.size() > kMaxMetadataLength) {
                return makeUnexpected(error("Additional FLAC metadata block exceeds the block limit"));
            }
            if (block.data.size() > kMaxPreservedMetadataBytes - preservedMetadataBytes) {
                return makeUnexpected(error("Additional FLAC metadata exceeds the 64 MiB limit"));
            }
            preservedMetadataBytes += block.data.size();
            followingMetadata.emplace_back(block.type, &block.data);
        }
    }
    if (comments.size() > kMaxMetadataLength) {
        return makeUnexpected(error("FLAC Vorbis comments exceed metadata block limit"));
    }

    const uint32_t streamInfoBlockSize = static_cast<uint32_t>(
        std::max<uint64_t>(
            16, std::min<uint64_t>(frameCount, blockSizePerFrame)));
    const bool hasFollowingMetadata = !followingMetadata.empty();
    output.push_back(static_cast<uint8_t>(hasFollowingMetadata ? 0x00 : 0x80));
    appendBe24(output, 34);
    appendBe16(output, static_cast<uint16_t>(streamInfoBlockSize));
    appendBe16(output, static_cast<uint16_t>(streamInfoBlockSize));
    output.insert(output.end(), 6, 0); // Unknown minimum and maximum frame sizes.
    const uint64_t streamFields = (static_cast<uint64_t>(sampleRate) << 44)
        | (static_cast<uint64_t>(channels - 1) << 41)
        | (static_cast<uint64_t>(bitDepth - 1) << 36)
        | frameCount;
    for (int shift = 56; shift >= 0; shift -= 8) {
        output.push_back(static_cast<uint8_t>(streamFields >> shift));
    }
    const size_t streamInfoMd5Offset = output.size();
    output.insert(output.end(), 16, 0); // Patched with PCM MD5 below.

    size_t seekTableDataOffset = 0;
    for (size_t i = 0; i < followingMetadata.size(); ++i) {
        const auto& [type, block] = followingMetadata[i];
        const bool isLast = i + 1 == followingMetadata.size();
        if (type == 3) seekTableDataOffset = output.size() + 4;
        output.push_back(static_cast<uint8_t>(type | (isLast ? 0x80 : 0)));
        appendBe24(output, static_cast<uint32_t>(block->size()));
        output.insert(output.end(), block->begin(), block->end());
    }

    const uint64_t frameCountInStream =
        (frameCount + blockSizePerFrame - 1) / blockSizePerFrame;
    const bool needsSeekOffsets = std::any_of(
        seekFrameNumbers.begin(), seekFrameNumbers.end(),
        [](uint64_t frameNumber) {
            return frameNumber != kFlacSeekPointPlaceholder;
        });
    const bool collectFrameSizes =
        needsSeekOffsets || options.container == FlacContainer::Ogg;
    if (collectFrameSizes
        && frameCountInStream
            > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return makeUnexpected(error("FLAC frame count exceeds addressable limits"));
    }
    std::vector<uint32_t> frameSizes;
    if (collectFrameSizes) {
        frameSizes.resize(static_cast<size_t>(frameCountInStream));
    }
    const uint32_t firstBlockSize = static_cast<uint32_t>(
        std::min<uint64_t>(frameCount, blockSizePerFrame));
    const uint64_t lastFrameStart =
        (frameCountInStream - 1) * blockSizePerFrame;
    const uint32_t lastBlockSize = static_cast<uint32_t>(
        frameCount - lastFrameStart);
    const LpcWindowBank firstFrameLpcWindows =
        makeLpcWindowBank(firstBlockSize, levelProfile.windowCount);
    const LpcWindowBank lastFrameLpcWindows = lastBlockSize == firstBlockSize
        ? firstFrameLpcWindows
        : makeLpcWindowBank(lastBlockSize, levelProfile.windowCount);

    const size_t approxRawBytes = static_cast<size_t>(
        std::min<uint64_t>(
            frameCount * static_cast<uint64_t>(channels)
                * static_cast<uint64_t>((bitDepth + 7) / 8),
            size_t{256} * 1024 * 1024));
    output.reserve(output.size() + approxRawBytes);

    auto encodeFrameInto = [&](uint64_t frameNumber, FrameScratch& scratch,
                               std::vector<uint8_t>& dest) {
        const uint64_t firstFrame = frameNumber * blockSizePerFrame;
        const uint32_t blockSize = static_cast<uint32_t>(
            std::min<uint64_t>(blockSizePerFrame, frameCount - firstFrame));
        const LpcWindowBank& lpcWindows = blockSize == firstBlockSize
            ? firstFrameLpcWindows : lastFrameLpcWindows;
        const uint8_t independentAssignment = static_cast<uint8_t>(channels - 1);
        uint8_t channelAssignment = independentAssignment;

        const int32_t* srcBase = audio.samples.data()
            + static_cast<size_t>(firstFrame) * static_cast<size_t>(channels);
        for (int ch = 0; ch < channels; ++ch) {
            scratch.channelSamples[static_cast<size_t>(ch)].resize(blockSize);
        }
        if (channels == 2) {
            int64_t* __restrict c0 = scratch.channelSamples[0].data();
            int64_t* __restrict c1 = scratch.channelSamples[1].data();
            scratch.side.resize(blockSize);
            scratch.mid.resize(blockSize);
            int64_t* __restrict sidePtr = scratch.side.data();
            int64_t* __restrict midPtr = scratch.mid.data();
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
            uint32_t si = 0;
            for (; si + 3 < blockSize; si += 4) {
                const int32x4x2_t lr = vld2q_s32(srcBase + si * 2);
                const int32x4_t l32 = lr.val[0];
                const int32x4_t r32 = lr.val[1];
                const int32x4_t mid32 = vhaddq_s32(l32, r32);
                vst1q_s64(c0 + si + 0, vmovl_s32(vget_low_s32(l32)));
                vst1q_s64(c0 + si + 2, vmovl_s32(vget_high_s32(l32)));
                vst1q_s64(c1 + si + 0, vmovl_s32(vget_low_s32(r32)));
                vst1q_s64(c1 + si + 2, vmovl_s32(vget_high_s32(r32)));
                vst1q_s64(midPtr + si + 0, vmovl_s32(vget_low_s32(mid32)));
                vst1q_s64(midPtr + si + 2, vmovl_s32(vget_high_s32(mid32)));
                vst1q_s64(sidePtr + si + 0, vsubl_s32(vget_low_s32(l32), vget_low_s32(r32)));
                vst1q_s64(sidePtr + si + 2, vsubl_s32(vget_high_s32(l32), vget_high_s32(r32)));
            }
            for (; si < blockSize; ++si) {
                const int64_t l = srcBase[si * 2];
                const int64_t r = srcBase[si * 2 + 1];
                c0[si] = l;
                c1[si] = r;
                sidePtr[si] = l - r;
                midPtr[si] = (l + r) >> 1;
            }
#else
            for (uint32_t i = 0; i < blockSize; ++i) {
                const int64_t l = srcBase[i * 2];
                const int64_t r = srcBase[i * 2 + 1];
                c0[i] = l;
                c1[i] = r;
                sidePtr[i] = l - r;
                midPtr[i] = (l + r) >> 1;
            }
#endif
        } else if (channels == 1) {
            int64_t* __restrict c0 = scratch.channelSamples[0].data();
            for (uint32_t i = 0; i < blockSize; ++i) {
                c0[i] = srcBase[i];
            }
        } else {
            for (uint32_t i = 0; i < blockSize; ++i) {
                for (int ch = 0; ch < channels; ++ch) {
                    scratch.channelSamples[static_cast<size_t>(ch)][i] =
                        srcBase[static_cast<size_t>(i) * channels + ch];
                }
            }
        }

        const unsigned uBitDepth = static_cast<unsigned>(bitDepth);
        std::array<const std::vector<int64_t>*, 2> stereoOutBufs{};
        std::array<const SubframePlan*, 2> stereoOutPlans{};

        if (channels == 2) {
            const int64_t* __restrict leftPtr = scratch.channelSamples[0].data();
            const int64_t* __restrict rightPtr = scratch.channelSamples[1].data();
            const int64_t* __restrict sidePtr = scratch.side.data();
            const int64_t* __restrict midPtr = scratch.mid.data();

            /* Estimate each of the 4 unique channels ONCE (L=0, R=1, M=2, S=3)
             * and cache their optimal fixed predictor orders for planSubframe. */
            std::array<unsigned, 4> slotFixedOrders{};
            const uint64_t estL = estimateFixedOrdersFast(leftPtr, blockSize, uBitDepth, slotFixedOrders[0]);
            const uint64_t estR = estimateFixedOrdersFast(rightPtr, blockSize, uBitDepth, slotFixedOrders[1]);
            const uint64_t estM = estimateFixedOrdersFast(midPtr, blockSize, uBitDepth, slotFixedOrders[2]);
            const uint64_t estS = estimateFixedOrdersFast(sidePtr, blockSize, uBitDepth + 1, slotFixedOrders[3]);

            const std::array<uint64_t, 4> estimatedBits{
                estL + estR, estL + estS, estS + estR, estM + estS
            };
            constexpr std::array<std::pair<unsigned, unsigned>, 4> pairSlots{{
                {0, 1}, {0, 3}, {3, 1}, {2, 3}
            }};
            constexpr std::array<uint8_t, 4> assignments{
                1, 8, 9, 10
            };
            const std::array<const std::vector<int64_t>*, 4> slotBufs{
                &scratch.channelSamples[0], &scratch.channelSamples[1],
                &scratch.mid, &scratch.side
            };
            const std::array<unsigned, 4> slotDepths{
                uBitDepth, uBitDepth, uBitDepth, uBitDepth + 1
            };

            std::array<unsigned, 4> order{0, 1, 2, 3};
            std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
                return estimatedBits[a] < estimatedBits[b];
            });

            scratch.stereoReady.fill(false);
            auto ensureSlot = [&](unsigned slot) -> const SubframePlan& {
                if (!scratch.stereoReady[slot]) {
                    planSubframe(*slotBufs[slot], slotDepths[slot], lpcWindows,
                                 levelProfile, useAvx2, scratch,
                                 scratch.stereoPlans[slot],
                                 static_cast<int>(slotFixedOrders[slot]));
                    scratch.stereoReady[slot] = true;
                }
                return scratch.stereoPlans[slot];
            };

            unsigned evalCount = 1;
            if (levelProfile.stereoMaxPairs > 1) {
                const uint64_t tolerance = std::max<uint64_t>(
                    128, estimatedBits[order[0]] / levelProfile.stereoTolDivisor);
                for (unsigned idx = 1; idx < levelProfile.stereoMaxPairs; ++idx) {
                    if (estimatedBits[order[idx]] <= estimatedBits[order[0]] + tolerance) {
                        evalCount = idx + 1;
                    } else {
                        break;
                    }
                }
            }

            uint64_t bestPairBits = std::numeric_limits<uint64_t>::max();
            unsigned bestCand = order[0];
            for (unsigned idx = 0; idx < evalCount; ++idx) {
                const unsigned cand = order[idx];
                const auto [s0, s1] = pairSlots[cand];
                const SubframePlan& p0 = ensureSlot(s0);
                const SubframePlan& p1 = ensureSlot(s1);
                const uint64_t bits = p0.totalBits + p1.totalBits;
                if (bits < bestPairBits) {
                    bestPairBits = bits;
                    bestCand = cand;
                }
            }
            channelAssignment = assignments[bestCand];
            const auto [w0, w1] = pairSlots[bestCand];
            stereoOutBufs[0] = slotBufs[w0];
            stereoOutBufs[1] = slotBufs[w1];
            stereoOutPlans[0] = &scratch.stereoPlans[w0];
            stereoOutPlans[1] = &scratch.stereoPlans[w1];
        } else {
            for (int ch = 0; ch < channels; ++ch) {
                planSubframe(
                    scratch.channelSamples[static_cast<size_t>(ch)], uBitDepth,
                    lpcWindows, levelProfile, useAvx2, scratch,
                    scratch.multiPlans[static_cast<size_t>(ch)]);
            }
        }

        const size_t frameStart = dest.size();
        dest.push_back(0xFF);
        dest.push_back(0xF8);
        dest.push_back(static_cast<uint8_t>((7u << 4) | sampleRateCode));
        dest.push_back(static_cast<uint8_t>((channelAssignment << 4) | (sampleSizeCode << 1)));
        appendUtf8Integer(dest, frameNumber);
        appendBe16(dest, static_cast<uint16_t>(blockSize - 1));
        if (sampleRateCode == 12) {
            dest.push_back(static_cast<uint8_t>(sampleRateExtra));
        } else if (sampleRateCode == 13 || sampleRateCode == 14) {
            appendBe16(dest, sampleRateExtra);
        }
        dest.push_back(crc8(dest.data() + frameStart, dest.size() - frameStart));

        scratch.writer.clear();
        if (channels == 2) {
            writeSubframePlan(scratch.writer, *stereoOutBufs[0], *stereoOutPlans[0]);
            writeSubframePlan(scratch.writer, *stereoOutBufs[1], *stereoOutPlans[1]);
        } else {
            for (int ch = 0; ch < channels; ++ch) {
                writeSubframePlan(
                    scratch.writer,
                    scratch.channelSamples[static_cast<size_t>(ch)],
                    scratch.multiPlans[static_cast<size_t>(ch)]);
            }
        }
        scratch.writer.align();
        const auto& encodedSubframes = scratch.writer.bytes();
        dest.insert(dest.end(), encodedSubframes.begin(), encodedSubframes.end());
        appendBe16(dest, crc16(dest.data() + frameStart, dest.size() - frameStart));
        if (collectFrameSizes) {
            frameSizes[static_cast<size_t>(frameNumber)] =
                static_cast<uint32_t>(dest.size() - frameStart);
        }
    };

    unsigned workerCount = options.threadCount;
    if (workerCount == 0) {
        workerCount = std::thread::hardware_concurrency();
        if (workerCount == 0) workerCount = 1;
        workerCount = std::min(workerCount, kMaxEncodeThreads);
        if (frameCountInStream < kAutoParallelFrameThreshold) workerCount = 1;
    }
    workerCount = static_cast<unsigned>(
        std::min<uint64_t>(workerCount, frameCountInStream));

    if (workerCount == 1) {
        const std::array<uint8_t, 16> pcmDigest = pcmMd5(audio.samples, bitDepth);
        std::memcpy(output.data() + streamInfoMd5Offset, pcmDigest.data(), 16);
        FrameScratch scratch;
        scratch.writer.reserveBytes(static_cast<size_t>(firstBlockSize) * channels * 4 + 64);
        for (uint64_t frameNumber = 0; frameNumber < frameCountInStream;
             ++frameNumber) {
            encodeFrameInto(frameNumber, scratch, output);
        }
    } else {
        auto md5Future = std::async(std::launch::async, [&] {
            return pcmMd5(audio.samples, bitDepth);
        });
        const uint64_t framesPerWorker =
            (frameCountInStream + workerCount - 1) / workerCount;
        std::vector<std::future<std::vector<uint8_t>>> tasks;
        tasks.reserve(workerCount);
        for (unsigned worker = 0; worker < workerCount; ++worker) {
            const uint64_t firstFrame = worker * framesPerWorker;
            if (firstFrame >= frameCountInStream) break;
            const uint64_t endFrame = std::min(
                frameCountInStream, firstFrame + framesPerWorker);
            tasks.push_back(std::async(std::launch::async,
                [&, firstFrame, endFrame] {
                    FrameScratch scratch;
                    scratch.writer.reserveBytes(
                        static_cast<size_t>(firstBlockSize) * channels * 4 + 64);
                    std::vector<uint8_t> frames;
                    frames.reserve(static_cast<size_t>(endFrame - firstFrame)
                        * static_cast<size_t>(firstBlockSize) * channels
                        * static_cast<size_t>((bitDepth + 7) / 8));
                    for (uint64_t frameNumber = firstFrame;
                         frameNumber < endFrame; ++frameNumber) {
                        encodeFrameInto(frameNumber, scratch, frames);
                    }
                    return frames;
                }));
        }
        for (auto& task : tasks) {
            std::vector<uint8_t> frames = task.get();
            output.insert(output.end(), frames.begin(), frames.end());
        }
        const std::array<uint8_t, 16> pcmDigest = md5Future.get();
        std::memcpy(output.data() + streamInfoMd5Offset, pcmDigest.data(), 16);
    }
    if (needsSeekOffsets) {
        uint64_t frameOffset = 0;
        size_t currentFrame = 0;
        for (size_t i = 0; i < seekFrameNumbers.size(); ++i) {
            const uint64_t targetFrame = seekFrameNumbers[i];
            if (targetFrame == kFlacSeekPointPlaceholder) continue;
            while (currentFrame < targetFrame) {
                frameOffset += frameSizes[currentFrame];
                ++currentFrame;
            }
            const size_t pointOffset = seekTableDataOffset + i * 18;
            writeBe64At(output, pointOffset + 8, frameOffset);
            const uint64_t sampleStart = targetFrame * blockSizePerFrame;
            const uint16_t samplesInFrame = static_cast<uint16_t>(
                std::min<uint64_t>(blockSizePerFrame, frameCount - sampleStart));
            output[pointOffset + 16] =
                static_cast<uint8_t>(samplesInFrame >> 8);
            output[pointOffset + 17] = static_cast<uint8_t>(samplesInFrame);
        }
    }
    if (options.container == FlacContainer::Ogg) {
        return muxOggFlac(output, frameSizes, frameCount, blockSizePerFrame);
    }
    return output;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while encoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC encode output exceeds container limits"));
} catch (const std::system_error& exception) {
    return makeUnexpected(error(
        "Unable to start FLAC encoder worker: " + std::string(exception.what())));
}

Expected<FlacFormat, FlacError> FlacCodec::decodePcmFrames(
    const std::filesystem::path& filePath,
    const FlacPcmFrameCallback& callback) const try {
    auto fileResult = MappedFile::open(filePath);
    if (!fileResult) return makeUnexpected(fileResult.error());
    MappedFile mappedFile = std::move(fileResult.value());
    const std::span<const uint8_t> bytes(mappedFile.data(), mappedFile.size());
    return decodePcmFrames(bytes, callback);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

namespace {

struct ProbedFlacFrame {
    size_t offset = 0;
    size_t endOffset = 0;
    uint64_t firstSample = 0;
    uint64_t blockSize = 0;
    bool variableBlocking = false;
};

bool verifyFlacFrameAt(
    std::span<const uint8_t> bytes,
    size_t offset,
    const StreamInfo& info,
    uint64_t fixedBlockSize,
    std::array<std::vector<int64_t>, 8>& scratchChannels,
    ProbedFlacFrame& out) {
    if (offset + 6 > bytes.size()) return false;
    if (bytes[offset] != 0xFF || (bytes[offset + 1] & 0xFE) != 0xF8) return false;

    BitReader bits(bytes.data(), bytes.size(), offset * 8);
    uint64_t sync = 0;
    uint64_t reservedFirst = 0, reservedLast = 0, blockingStrategy = 0, blockCode = 0;
    uint64_t sampleRateCode = 0, channelAssignment = 0, sampleSizeCode = 0;
    if (!bits.read(14, sync) || sync != 0x3FFE
        || !bits.read(1, reservedFirst) || !bits.read(1, blockingStrategy)
        || !bits.read(4, blockCode) || !bits.read(4, sampleRateCode)
        || !bits.read(4, channelAssignment) || !bits.read(3, sampleSizeCode)
        || !bits.read(1, reservedLast) || reservedFirst != 0 || reservedLast != 0) {
        return false;
    }
    if (blockCode == 0 || sampleRateCode == 15 || channelAssignment > 10) return false;

    uint64_t codedNumber = 0;
    if (!readUtf8Integer(bits, codedNumber)) return false;

    uint64_t blockSize = 0;
    if (blockCode == 1) blockSize = 192;
    else if (blockCode >= 2 && blockCode <= 5) blockSize = 576ULL << (blockCode - 2);
    else if (blockCode == 6) {
        if (!bits.read(8, blockSize)) return false;
        ++blockSize;
    } else if (blockCode == 7) {
        if (!bits.read(16, blockSize)) return false;
        ++blockSize;
    } else {
        blockSize = 256ULL << (blockCode - 8);
    }

    uint64_t sampleRate = info.sampleRate;
    if (sampleRateCode == 12) {
        if (!bits.read(8, sampleRate)) return false;
        sampleRate *= 1000;
    } else if (sampleRateCode == 13 || sampleRateCode == 14) {
        if (!bits.read(16, sampleRate)) return false;
        if (sampleRateCode == 14) sampleRate *= 10;
    } else if (sampleRateCode != 0) {
        constexpr std::array<uint32_t, 12> rates{
            0, 88200, 176400, 192000, 8000, 16000,
            22050, 24000, 32000, 44100, 48000, 96000
        };
        if (sampleRateCode >= rates.size()) return false;
        sampleRate = rates[sampleRateCode];
    }
    const unsigned bitDepth = sampleSizeCode == 0 ? info.bitsPerSample
        : sampleSizeCode == 1 ? 8 : sampleSizeCode == 2 ? 12
        : sampleSizeCode == 4 ? 16 : sampleSizeCode == 5 ? 20
        : sampleSizeCode == 6 ? 24 : sampleSizeCode == 7 ? 32 : 0;
    const uint64_t frameChannels = channelAssignment <= 7 ? channelAssignment + 1 : 2;
    if (blockSize == 0 || blockSize > 65535 || blockSize > info.maximumBlockSize
        || frameChannels != info.channels
        || sampleRate != info.sampleRate
        || bitDepth != info.bitsPerSample) {
        return false;
    }

    const size_t crcByte = bits.byteOffset();
    if (crcByte >= bytes.size() || crc8(bytes.data() + offset, crcByte - offset) != bytes[crcByte]) {
        return false;
    }

    const bool variableBlocking = blockingStrategy != 0;
    uint64_t firstSample = 0;
    if (variableBlocking) {
        firstSample = codedNumber;
    } else {
        const uint64_t fbs = fixedBlockSize != 0 ? fixedBlockSize
            : (info.minimumBlockSize == info.maximumBlockSize ? info.minimumBlockSize : 0);
        if (fbs == 0) return false;
        if (codedNumber > std::numeric_limits<uint64_t>::max() / fbs) return false;
        firstSample = codedNumber * fbs;
    }
    if (info.totalSamples != 0 && firstSample >= info.totalSamples) return false;

    // Decode subframes + verify full-frame CRC-16 to eliminate any false sync match.
    bits = BitReader(bytes.data(), bytes.size(), (crcByte + 1) * 8);
    for (uint8_t channel = 0; channel < info.channels; ++channel) {
        const bool sideChannel = (channelAssignment == 8 && channel == 1)
            || (channelAssignment == 9 && channel == 0)
            || (channelAssignment == 10 && channel == 1);
        auto decoded = decodeSubframe(
            bits, static_cast<size_t>(blockSize),
            bitDepth + (sideChannel ? 1U : 0U), scratchChannels[channel]);
        if (!decoded) return false;
    }
    if (!bits.alignZero()) return false;
    const size_t crcEnd = bits.byteOffset();
    uint64_t storedCrc = 0;
    if (!bits.read(16, storedCrc) || crcEnd < offset
        || crc16(bytes.data() + offset, crcEnd - offset) != storedCrc) {
        return false;
    }
    const size_t endOffset = bits.byteOffset();
    const size_t frameByteSize = endOffset - offset;
    if (info.maximumFrameSize != 0 && frameByteSize > info.maximumFrameSize) return false;
    if (info.minimumFrameSize != 0 && frameByteSize < info.minimumFrameSize) return false;

    out.offset = offset;
    out.endOffset = endOffset;
    out.firstSample = firstSample;
    out.blockSize = blockSize;
    out.variableBlocking = variableBlocking;
    return true;
}

bool findVerifiedFlacFrameForward(
    std::span<const uint8_t> bytes,
    size_t startOffset,
    size_t endOffset,
    const StreamInfo& info,
    uint64_t fixedBlockSize,
    std::array<std::vector<int64_t>, 8>& scratchChannels,
    ProbedFlacFrame& out) {
    const size_t limit = std::min(endOffset, bytes.size());
    size_t pos = startOffset;
    while (pos + 6 <= limit) {
        const void* found = std::memchr(bytes.data() + pos, 0xFF, limit - pos);
        if (!found) return false;
        pos = static_cast<size_t>(static_cast<const uint8_t*>(found) - bytes.data());
        if (pos + 6 > limit) return false;
        if ((bytes[pos + 1] & 0xFE) == 0xF8) {
            if (verifyFlacFrameAt(bytes, pos, info, fixedBlockSize, scratchChannels, out)) {
                return true;
            }
        }
        ++pos;
    }
    return false;
}

std::pair<size_t, uint64_t> locateFlacSeekStart(
    std::span<const uint8_t> bytes,
    const ParsedFile& parsed,
    uint64_t targetSample,
    std::array<std::vector<int64_t>, 8>& scratchChannels) {
    if (targetSample == 0 || parsed.audioOffset >= bytes.size()) {
        return {parsed.audioOffset, 0};
    }

    // Probe frame 0 to discover fixed block size (even when min != max due to short final frame).
    uint64_t fixedBlockSize = (parsed.streamInfo.minimumBlockSize == parsed.streamInfo.maximumBlockSize)
        ? parsed.streamInfo.minimumBlockSize : 0;
    {
        ProbedFlacFrame frame0{};
        const uint64_t probeFixed = fixedBlockSize != 0 ? fixedBlockSize : 1;
        if (verifyFlacFrameAt(bytes, parsed.audioOffset, parsed.streamInfo, probeFixed, scratchChannels, frame0)) {
            if (!frame0.variableBlocking) {
                fixedBlockSize = frame0.blockSize;
            }
            if (targetSample < frame0.blockSize) {
                return {parsed.audioOffset, 0};
            }
        }
    }

    size_t lowByte = parsed.audioOffset;
    uint64_t lowSample = 0;
    size_t highByte = bytes.size();
    uint64_t highSample = parsed.streamInfo.totalSamples;

    // Step 1: Narrow [lowByte, highByte] via SEEKTABLE when available.
    if (!parsed.metadata.seekPoints.empty()) {
        const FlacSeekPoint* bestBefore = nullptr;
        const FlacSeekPoint* firstAfter = nullptr;
        for (const FlacSeekPoint& sp : parsed.metadata.seekPoints) {
            if (sp.sampleNumber == kFlacSeekPointPlaceholder || sp.frameSamples == 0) continue;
            if (sp.streamOffset > bytes.size() - parsed.audioOffset) continue;
            if (sp.sampleNumber <= targetSample) {
                bestBefore = &sp;
            } else {
                firstAfter = &sp;
                break;
            }
        }
        if (bestBefore != nullptr) {
            const size_t candOffset = parsed.audioOffset + static_cast<size_t>(bestBefore->streamOffset);
            ProbedFlacFrame spFrame{};
            if (verifyFlacFrameAt(bytes, candOffset, parsed.streamInfo, fixedBlockSize, scratchChannels, spFrame)
                && spFrame.firstSample <= targetSample) {
                lowByte = spFrame.offset;
                lowSample = spFrame.firstSample;
                if (spFrame.firstSample + spFrame.blockSize > targetSample) {
                    return {lowByte, lowSample};
                }
            }
        }
        if (firstAfter != nullptr) {
            const size_t candHigh = parsed.audioOffset + static_cast<size_t>(firstAfter->streamOffset);
            if (candHigh > lowByte && candHigh <= bytes.size()) {
                highByte = candHigh;
                highSample = firstAfter->sampleNumber;
            }
        }
    }

    const uint64_t nearThreshold = std::max<uint64_t>(fixedBlockSize, 4608) * 2;
    if (targetSample - lowSample <= nearThreshold) {
        return {lowByte, lowSample};
    }

    // Step 2: Bounded interpolation + binary search in [lowByte, highByte].
    const size_t minWindowBytes = std::max<size_t>(
        parsed.streamInfo.maximumFrameSize != 0 ? parsed.streamInfo.maximumFrameSize : 16384,
        16384);
    for (int iter = 0; iter < 28; ++iter) {
        if (highByte <= lowByte || highByte - lowByte <= minWindowBytes) break;
        if (targetSample - lowSample <= nearThreshold) break;

        size_t midByte = lowByte + (highByte - lowByte) / 2;
        if (highSample > lowSample && targetSample > lowSample && targetSample < highSample) {
            const double frac = static_cast<double>(targetSample - lowSample)
                / static_cast<double>(highSample - lowSample);
            const size_t span = highByte - lowByte;
            const size_t clampedLo = lowByte + span / 8;
            const size_t clampedHi = highByte - span / 8;
            const size_t interp = lowByte + static_cast<size_t>(frac * static_cast<double>(span));
            midByte = std::clamp(interp, clampedLo, clampedHi);
        }

        ProbedFlacFrame probed{};
        if (!findVerifiedFlacFrameForward(
                bytes, midByte, highByte, parsed.streamInfo, fixedBlockSize, scratchChannels, probed)) {
            highByte = midByte;
            continue;
        }
        if (probed.firstSample <= targetSample) {
            if (probed.offset <= lowByte) break;
            lowByte = probed.offset;
            lowSample = probed.firstSample;
            if (probed.firstSample + probed.blockSize > targetSample) {
                return {lowByte, lowSample};
            }
        } else {
            if (probed.offset >= highByte) {
                highByte = midByte;
            } else {
                highByte = probed.offset;
                highSample = probed.firstSample;
            }
        }
    }

    return {lowByte, lowSample};
}

Expected<FlacFormat, FlacError> decodeFlacPcmFramesInternal(
    std::span<const uint8_t> bytes,
    const FlacPcmFrameCallback& callback,
    bool allowArbitraryStartFrame,
    uint64_t startSampleFrame = 0,
    uint64_t* outFirstFrameSample = nullptr) {
    if (outFirstFrameSample) *outFirstFrameSample = 0;
    if (hasOggCapturePattern(bytes)) {
        auto nativeBytes = demuxOggFlac(bytes);
        if (!nativeBytes) return makeUnexpected(nativeBytes.error());
        return decodeFlacPcmFramesInternal(
            std::span<const uint8_t>(nativeBytes.value()), callback,
            allowArbitraryStartFrame, startSampleFrame, outFirstFrameSample);
    }
    const bool wantSeek = startSampleFrame > 0;
    auto parsedResult = parseMetadata(bytes, wantSeek);
    if (!parsedResult) return makeUnexpected(parsedResult.error());
    const ParsedFile& parsed = parsedResult.value();

    FlacFormat format = toAudioFormat(parsed.streamInfo);
    std::array<std::vector<int64_t>, 8> channels{};
    FlacPcmAudio chunk{};
    chunk.format = format;

    size_t offset = parsed.audioOffset;
    uint64_t decodedFrames = 0;
    uint64_t framesDecodedThisRun = 0;
    bool startedMidStream = false;
    if (wantSeek) {
        const auto [seekByteOffset, seekSample] =
            locateFlacSeekStart(bytes, parsed, startSampleFrame, channels);
        if (seekByteOffset > parsed.audioOffset) {
            offset = seekByteOffset;
            decodedFrames = seekSample;
            allowArbitraryStartFrame = true;
            startedMidStream = true;
            if (outFirstFrameSample) *outFirstFrameSample = seekSample;
        }
    }

    const bool hasMd5 = !startedMidStream && std::any_of(
        parsed.streamInfo.md5.begin(), parsed.streamInfo.md5.end(),
        [](uint8_t byte) { return byte != 0; });
    Md5Context pcmDigest;
    PcmMd5Writer pcmDigestWriter(pcmDigest, format.bitDepth);

    uint64_t expectedFrameNumber = 0;
    uint64_t initialSampleOffset = 0;
    uint64_t previousBlockSize = 0;
    uint64_t fixedBlockSize =
        (parsed.streamInfo.minimumBlockSize == parsed.streamInfo.maximumBlockSize)
            ? parsed.streamInfo.minimumBlockSize : 0;
    uint64_t streamBlockingStrategy = 0;
    bool legacyVariableBlocking = false;
    bool haveBlockingStrategy = false;
    while (offset < bytes.size()
        && (parsed.streamInfo.totalSamples == 0
            || decodedFrames < parsed.streamInfo.totalSamples)) {
        const size_t frameStart = offset;
        BitReader bits(bytes.data(), bytes.size(), offset * 8);
        uint64_t value = 0;
        if (!bits.read(14, value) || value != 0x3FFE) {
            return makeUnexpected(error("Invalid FLAC frame sync code"));
        }
        uint64_t reservedFirst = 0, reservedLast = 0, blockingStrategy = 0, blockCode = 0;
        uint64_t sampleRateCode = 0, channelAssignment = 0, sampleSizeCode = 0;
        if (!bits.read(1, reservedFirst) || !bits.read(1, blockingStrategy)
            || !bits.read(4, blockCode) || !bits.read(4, sampleRateCode)
            || !bits.read(4, channelAssignment) || !bits.read(3, sampleSizeCode)
            || !bits.read(1, reservedLast) || reservedFirst != 0 || reservedLast != 0) {
            return makeUnexpected(error("Malformed FLAC frame header"));
        }
        if (blockCode == 0 || sampleRateCode == 15) {
            return makeUnexpected(error("Reserved FLAC frame header code"));
        }
        if (haveBlockingStrategy && blockingStrategy != streamBlockingStrategy) {
            return makeUnexpected(error("FLAC blocking strategy changed within the stream"));
        }
        const bool isFirstDecodedFrame = !haveBlockingStrategy;
        streamBlockingStrategy = blockingStrategy;
        haveBlockingStrategy = true;

        uint64_t codedNumber = 0;
        if (!readUtf8Integer(bits, codedNumber)) {
            return makeUnexpected(error("Invalid FLAC frame number"));
        }
        bool variableBlocking = blockingStrategy != 0 || legacyVariableBlocking;
        if (allowArbitraryStartFrame && isFirstDecodedFrame) {
            if (variableBlocking) {
                initialSampleOffset = codedNumber;
            } else {
                expectedFrameNumber = codedNumber;
            }
        }
        if (!variableBlocking && blockingStrategy == 0
            && (blockCode == 6 || blockCode == 7)
            && codedNumber != expectedFrameNumber
            && codedNumber == initialSampleOffset + framesDecodedThisRun) {
            legacyVariableBlocking = true;
            variableBlocking = true;
        }
        if ((!variableBlocking && codedNumber != expectedFrameNumber)
            || (variableBlocking && codedNumber != initialSampleOffset + framesDecodedThisRun)) {
            return makeUnexpected(error("FLAC frame number is not sequential"));
        }

        uint64_t blockSize = 0;
        if (blockCode == 1) blockSize = 192;
        else if (blockCode >= 2 && blockCode <= 5) blockSize = 576ULL << (blockCode - 2);
        else if (blockCode == 6) {
            if (!bits.read(8, blockSize)) return makeUnexpected(error("Truncated FLAC block size"));
            ++blockSize;
        } else if (blockCode == 7) {
            if (!bits.read(16, blockSize)) return makeUnexpected(error("Truncated FLAC block size"));
            ++blockSize;
        } else if (blockCode >= 8) blockSize = 256ULL << (blockCode - 8);

        uint64_t sampleRate = parsed.streamInfo.sampleRate;
        if (sampleRateCode == 12) {
            if (!bits.read(8, sampleRate)) return makeUnexpected(error("Truncated FLAC sample rate"));
            sampleRate *= 1000;
        } else if (sampleRateCode == 13 || sampleRateCode == 14) {
            if (!bits.read(16, sampleRate)) return makeUnexpected(error("Truncated FLAC sample rate"));
            if (sampleRateCode == 14) sampleRate *= 10;
        } else if (sampleRateCode != 0) {
            constexpr std::array<uint32_t, 12> rates{
                0, 88200, 176400, 192000, 8000, 16000,
                22050, 24000, 32000, 44100, 48000, 96000
            };
            if (sampleRateCode >= rates.size()) {
                return makeUnexpected(error("Reserved FLAC sample rate code"));
            }
            sampleRate = rates[sampleRateCode];
        }
        const unsigned bitDepth = sampleSizeCode == 0 ? parsed.streamInfo.bitsPerSample
            : sampleSizeCode == 1 ? 8 : sampleSizeCode == 2 ? 12
            : sampleSizeCode == 4 ? 16 : sampleSizeCode == 5 ? 20
            : sampleSizeCode == 6 ? 24 : sampleSizeCode == 7 ? 32 : 0;
        const uint64_t frameChannels = channelAssignment <= 7
            ? channelAssignment + 1 : 2;
        if (blockSize == 0 || blockSize > 65535
            || channelAssignment > 10 || frameChannels != parsed.streamInfo.channels
            || sampleRate != parsed.streamInfo.sampleRate
            || bitDepth != parsed.streamInfo.bitsPerSample) {
            return makeUnexpected(error("Unsupported or inconsistent FLAC frame parameters"));
        }
        if (blockSize > parsed.streamInfo.maximumBlockSize) {
            return makeUnexpected(error("FLAC frame exceeds STREAMINFO maximum block size"));
        }
        if (previousBlockSize != 0) {
            if (previousBlockSize < parsed.streamInfo.minimumBlockSize) {
                return makeUnexpected(
                    error("Non-final FLAC frame is smaller than STREAMINFO minimum"));
            }
            if (!variableBlocking && previousBlockSize != fixedBlockSize) {
                return makeUnexpected(error("Fixed-blocking FLAC stream changed block size"));
            }
        }

        const uint64_t remainingFrames = parsed.streamInfo.totalSamples == 0
            ? 0 : parsed.streamInfo.totalSamples - decodedFrames;
        const bool isFinalFrame = parsed.streamInfo.totalSamples != 0
            && blockSize == remainingFrames;
        if (parsed.streamInfo.totalSamples != 0
            && (decodedFrames >= parsed.streamInfo.totalSamples || blockSize > remainingFrames)) {
            return makeUnexpected(error("FLAC frame exceeds STREAMINFO sample count"));
        }
        if (parsed.streamInfo.totalSamples != 0 && !isFinalFrame
            && blockSize < parsed.streamInfo.minimumBlockSize) {
            return makeUnexpected(error("Non-final FLAC frame is smaller than STREAMINFO minimum"));
        }
        if (!variableBlocking && fixedBlockSize == 0) fixedBlockSize = blockSize;

        const size_t crcByte = bits.byteOffset();
        if (crcByte >= bytes.size() || crc8(bytes.data() + frameStart, crcByte - frameStart)
            != bytes[crcByte]) {
            return makeUnexpected(error("FLAC frame header CRC-8 mismatch"));
        }
        bits = BitReader(bytes.data(), bytes.size(), (crcByte + 1) * 8);
        const uint8_t numCh = parsed.streamInfo.channels;
        for (uint8_t channel = 0; channel < numCh; ++channel) {
            const bool sideChannel = (channelAssignment == 8 && channel == 1)
                || (channelAssignment == 9 && channel == 0)
                || (channelAssignment == 10 && channel == 1);
            auto decoded = decodeSubframe(
                bits, static_cast<size_t>(blockSize),
                bitDepth + (sideChannel ? 1U : 0U), channels[channel]);
            if (!decoded) return makeUnexpected(decoded.error());
        }
        if (!bits.alignZero()) {
            return makeUnexpected(error("Non-zero FLAC frame padding bits"));
        }
        const size_t crcEnd = bits.byteOffset();
        uint64_t storedCrc = 0;
        if (!bits.read(16, storedCrc)
            || crcEnd < frameStart
            || crc16(bytes.data() + frameStart, crcEnd - frameStart) != storedCrc) {
            return makeUnexpected(error("FLAC frame CRC-16 mismatch"));
        }
        offset = bits.byteOffset();
        const size_t frameByteSize = offset - frameStart;
        if (parsed.streamInfo.maximumFrameSize != 0
            && frameByteSize > parsed.streamInfo.maximumFrameSize) {
            return makeUnexpected(error("FLAC frame exceeds STREAMINFO maximum frame size"));
        }
        if (parsed.streamInfo.minimumFrameSize != 0
            && frameByteSize < parsed.streamInfo.minimumFrameSize) {
            return makeUnexpected(error("FLAC frame is smaller than STREAMINFO minimum frame size"));
        }

        const size_t nBlock = static_cast<size_t>(blockSize);
        const int64_t minimumSample = -(int64_t{1} << (bitDepth - 1));
        const int64_t maximumSample = (int64_t{1} << (bitDepth - 1)) - 1;
        const uint64_t sampleRange = static_cast<uint64_t>(maximumSample - minimumSample);
        const uint64_t sampleOobMask = ~sampleRange;
        if (decodedFrames > std::numeric_limits<uint64_t>::max() - blockSize) {
            return makeUnexpected(error("FLAC decoded sample count overflows"));
        }

        const size_t totalChunkSamples = nBlock * numCh;
        chunk.samples.resize(totalChunkSamples);
        int32_t* __restrict dst = chunk.samples.data();
        uint64_t sampleOob = 0;

        if (numCh == 2) {
            const int64_t* __restrict c0 = channels[0].data();
            const int64_t* __restrict c1 = channels[1].data();
#if defined(AUDIO_IO_HAS_NEON)
            if (bitDepth <= 24 && simd::hasNeon()) {
                if (!simd::stereoUndecorrelateNeon(
                        c0, c1, nBlock, channelAssignment,
                        static_cast<int32_t>(minimumSample),
                        static_cast<int32_t>(maximumSample),
                        dst)) {
                    return makeUnexpected(
                        error("Decoded FLAC channel sample exceeds STREAMINFO bit depth"));
                }
            } else
#endif
            if (channelAssignment == 8) {
                for (size_t i = 0; i < nBlock; ++i) {
                    const int64_t s0 = c0[i];
                    const int64_t s1 = s0 - c1[i];
                    sampleOob |= static_cast<uint64_t>(s0 - minimumSample)
                               | static_cast<uint64_t>(s1 - minimumSample);
                    dst[i * 2] = static_cast<int32_t>(s0);
                    dst[i * 2 + 1] = static_cast<int32_t>(s1);
                }
            } else if (channelAssignment == 9) {
                for (size_t i = 0; i < nBlock; ++i) {
                    const int64_t s1 = c1[i];
                    const int64_t s0 = c0[i] + s1;
                    sampleOob |= static_cast<uint64_t>(s0 - minimumSample)
                               | static_cast<uint64_t>(s1 - minimumSample);
                    dst[i * 2] = static_cast<int32_t>(s0);
                    dst[i * 2 + 1] = static_cast<int32_t>(s1);
                }
            } else if (channelAssignment == 10) {
                for (size_t i = 0; i < nBlock; ++i) {
                    const int64_t mid = c0[i];
                    const int64_t side = c1[i];
                    const int64_t halfSide = side >> 1;
                    const int64_t s0 = mid + halfSide + (side & 1);
                    const int64_t s1 = mid - halfSide;
                    sampleOob |= static_cast<uint64_t>(s0 - minimumSample)
                               | static_cast<uint64_t>(s1 - minimumSample);
                    dst[i * 2] = static_cast<int32_t>(s0);
                    dst[i * 2 + 1] = static_cast<int32_t>(s1);
                }
            } else {
                for (size_t i = 0; i < nBlock; ++i) {
                    const int64_t s0 = c0[i];
                    const int64_t s1 = c1[i];
                    sampleOob |= static_cast<uint64_t>(s0 - minimumSample)
                               | static_cast<uint64_t>(s1 - minimumSample);
                    dst[i * 2] = static_cast<int32_t>(s0);
                    dst[i * 2 + 1] = static_cast<int32_t>(s1);
                }
            }
        } else if (numCh == 1) {
            const int64_t* __restrict c0 = channels[0].data();
            for (size_t i = 0; i < nBlock; ++i) {
                const int64_t s0 = c0[i];
                sampleOob |= static_cast<uint64_t>(s0 - minimumSample);
                dst[i] = static_cast<int32_t>(s0);
            }
        } else if (numCh == 6) {
            const int64_t* __restrict c0 = channels[0].data();
            const int64_t* __restrict c1 = channels[1].data();
            const int64_t* __restrict c2 = channels[2].data();
            const int64_t* __restrict c3 = channels[3].data();
            const int64_t* __restrict c4 = channels[4].data();
            const int64_t* __restrict c5 = channels[5].data();
            for (size_t i = 0; i < nBlock; ++i) {
                const int64_t s0 = c0[i], s1 = c1[i], s2 = c2[i];
                const int64_t s3 = c3[i], s4 = c4[i], s5 = c5[i];
                sampleOob |= static_cast<uint64_t>(s0 - minimumSample)
                           | static_cast<uint64_t>(s1 - minimumSample)
                           | static_cast<uint64_t>(s2 - minimumSample)
                           | static_cast<uint64_t>(s3 - minimumSample)
                           | static_cast<uint64_t>(s4 - minimumSample)
                           | static_cast<uint64_t>(s5 - minimumSample);
                int32_t* const out6 = dst + i * 6;
                out6[0] = static_cast<int32_t>(s0);
                out6[1] = static_cast<int32_t>(s1);
                out6[2] = static_cast<int32_t>(s2);
                out6[3] = static_cast<int32_t>(s3);
                out6[4] = static_cast<int32_t>(s4);
                out6[5] = static_cast<int32_t>(s5);
            }
        } else {
            const int64_t* ptrs[8]{};
            for (uint8_t ch = 0; ch < numCh; ++ch) ptrs[ch] = channels[ch].data();
            size_t outIdx = 0;
            for (size_t i = 0; i < nBlock; ++i) {
                for (uint8_t ch = 0; ch < numCh; ++ch) {
                    const int64_t sample = ptrs[ch][i];
                    sampleOob |= static_cast<uint64_t>(sample - minimumSample);
                    dst[outIdx++] = static_cast<int32_t>(sample);
                }
            }
        }
        if ((sampleOob & sampleOobMask) != 0) {
            return makeUnexpected(
                error("Decoded FLAC channel sample exceeds STREAMINFO bit depth"));
        }
        if (hasMd5) {
            pcmDigestWriter.appendBatch(dst, totalChunkSamples);
        }
        if (callback) {
            auto callbackResult = callback(chunk);
            if (!callbackResult) {
                return makeUnexpected(callbackResult.error());
            }
            if (!callbackResult.value()) {
                return makeUnexpected(error("FLAC frame callback stopped decoding"));
            }
        }
        decodedFrames += blockSize;
        framesDecodedThisRun += blockSize;
        previousBlockSize = blockSize;
        if (!variableBlocking) ++expectedFrameNumber;
    }

    if (parsed.streamInfo.totalSamples != 0
        && decodedFrames != parsed.streamInfo.totalSamples) {
        return makeUnexpected(error("FLAC stream ended before all samples were decoded"));
    }
    if (parsed.streamInfo.totalSamples != 0 && bytes.size() - offset >= 2
        && bytes[offset] == 0xFF && (bytes[offset + 1] & 0xFE) == 0xF8) {
        return makeUnexpected(error("FLAC contains audio frames beyond STREAMINFO sample count"));
    }
    if (hasMd5) {
        pcmDigestWriter.flush();
        if (pcmDigest.finish() != parsed.streamInfo.md5) {
            return makeUnexpected(error("FLAC PCM MD5 signature mismatch"));
        }
    }
    format.totalSampleFrames = decodedFrames;
    return format;
}

} // namespace

Expected<FlacFormat, FlacError> FlacCodec::decodePcmFrames(
    std::span<const uint8_t> bytes,
    const FlacPcmFrameCallback& callback) const try {
    return decodeFlacPcmFramesInternal(bytes, callback, false, 0, nullptr);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacFormat, FlacError> FlacCodec::decodePcmFramesFromSample(
    const std::filesystem::path& filePath,
    uint64_t startSampleFrame,
    const FlacPcmFrameCallback& callback,
    uint64_t* outFirstFrameSample) const try {
    auto fileResult = MappedFile::open(filePath);
    if (!fileResult) return makeUnexpected(fileResult.error());
    MappedFile mappedFile = std::move(fileResult.value());
    const std::span<const uint8_t> bytes(mappedFile.data(), mappedFile.size());
    return decodePcmFramesFromSample(bytes, startSampleFrame, callback, outFirstFrameSample);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacFormat, FlacError> FlacCodec::decodePcmFramesFromSample(
    std::span<const uint8_t> bytes,
    uint64_t startSampleFrame,
    const FlacPcmFrameCallback& callback,
    uint64_t* outFirstFrameSample) const try {
    return decodeFlacPcmFramesInternal(
        bytes, callback, false, startSampleFrame, outFirstFrameSample);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacPcmAudio, FlacError> FlacCodec::decodePcm(
    const std::filesystem::path& filePath) const try {
    auto fileResult = MappedFile::open(filePath);
    if (!fileResult) return makeUnexpected(fileResult.error());
    MappedFile mappedFile = std::move(fileResult.value());
    return decodePcm(std::span<const uint8_t>(mappedFile.data(), mappedFile.size()));
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacPcmAudio, FlacError> FlacCodec::decodePcm(
    std::span<const uint8_t> flacBytes) const try {
    FlacPcmAudio audio{};
    bool reserved = false;
    const uint64_t maxSafeReserveFrames = std::max<uint64_t>(
        kInitialDecodeReserveFrames,
        std::min<uint64_t>(uint64_t{64} * 1024 * 1024,
                           static_cast<uint64_t>(flacBytes.size()) * 2));
    auto formatResult = decodePcmFrames(
        flacBytes, [&audio, &reserved, maxSafeReserveFrames](const FlacPcmAudio& chunk)
            -> Expected<bool, FlacError> {
            if (!reserved) {
                const uint64_t reserveFrames = chunk.format.totalSampleFrames == 0
                    ? kInitialDecodeReserveFrames
                    : std::min(chunk.format.totalSampleFrames, maxSafeReserveFrames);
                audio.samples.reserve(
                    static_cast<size_t>(reserveFrames) * chunk.format.channelCount);
                reserved = true;
            }
            audio.samples.insert(
                audio.samples.end(), chunk.samples.begin(), chunk.samples.end());
            return true;
        });
    if (!formatResult) return makeUnexpected(formatResult.error());
    audio.format = formatResult.value();
    return audio;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacAudio, FlacError> FlacCodec::decode(
    const std::filesystem::path& filePath) const try {
    auto pcmResult = decodePcm(filePath);
    if (!pcmResult) return makeUnexpected(pcmResult.error());
    const FlacPcmAudio& pcm = pcmResult.value();
    FlacAudio audio{};
    audio.format = pcm.format;
    const size_t n = pcm.samples.size();
    audio.samples.resize(n);
    const double invScale = 1.0 / static_cast<double>(
        uint64_t{1} << (pcm.format.bitDepth - 1));
    const int32_t* __restrict src = pcm.samples.data();
    float* __restrict dst = audio.samples.data();
#if defined(AUDIO_IO_HAS_NEON)
    if (pcm.format.bitDepth <= 24 && simd::hasNeon()) {
        simd::scaleInt32ToFloatNeon(src, n, static_cast<float>(invScale), dst);
    } else
#endif
    {
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<float>(static_cast<double>(src[i]) * invScale);
        }
    }
    return audio;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacAudio, FlacError> FlacCodec::decode(
    std::span<const uint8_t> flacBytes) const try {
    auto pcmResult = decodePcm(flacBytes);
    if (!pcmResult) return makeUnexpected(pcmResult.error());
    const FlacPcmAudio& pcm = pcmResult.value();
    FlacAudio audio{};
    audio.format = pcm.format;
    const size_t n = pcm.samples.size();
    audio.samples.resize(n);
    const double invScale = 1.0 / static_cast<double>(
        uint64_t{1} << (pcm.format.bitDepth - 1));
    const int32_t* __restrict src = pcm.samples.data();
    float* __restrict dst = audio.samples.data();
#if defined(AUDIO_IO_HAS_NEON)
    if (pcm.format.bitDepth <= 24 && simd::hasNeon()) {
        simd::scaleInt32ToFloatNeon(src, n, static_cast<float>(invScale), dst);
    } else
#endif
    {
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<float>(static_cast<double>(src[i]) * invScale);
        }
    }
    return audio;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacAudio, FlacError> FlacCodec::decodeLiveFrames(
    std::span<const uint8_t> streamInfoPrefix,
    std::span<const uint8_t> frameBytes) const try {
    if (streamInfoPrefix.size() < 42 || frameBytes.empty()) {
        return makeUnexpected(error("Invalid live FLAC header or empty frame payload"));
    }
    std::vector<uint8_t> synth;
    synth.reserve(streamInfoPrefix.size() + frameBytes.size());
    synth.insert(synth.end(), streamInfoPrefix.begin(), streamInfoPrefix.end());
    synth.insert(synth.end(), frameBytes.begin(), frameBytes.end());

    FlacAudio audio{};
    auto fmtRes = decodeFlacPcmFramesInternal(
        std::span<const uint8_t>(synth),
        [&](const FlacPcmAudio& chunk) -> Expected<bool, FlacError> {
            const double invScale = 1.0 / static_cast<double>(
                uint64_t{1} << (chunk.format.bitDepth - 1));
            const size_t oldSz = audio.samples.size();
            audio.samples.resize(oldSz + chunk.samples.size());
            const int32_t* __restrict src = chunk.samples.data();
            float* __restrict dst = audio.samples.data() + oldSz;
            for (size_t i = 0; i < chunk.samples.size(); ++i) {
                dst[i] = static_cast<float>(static_cast<double>(src[i]) * invScale);
            }
            return true;
        },
        true);
    if (!fmtRes) return makeUnexpected(fmtRes.error());
    audio.format = *fmtRes;
    return audio;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding live FLAC frames"));
} catch (const std::length_error&) {
    return makeUnexpected(error("Live FLAC decode output exceeds container limits"));
}

Expected<FlacFormat, FlacError> FlacCodec::readFormat(
    const std::filesystem::path& filePath) const try {
    auto fileResult = MappedFile::open(filePath);
    if (!fileResult) return makeUnexpected(fileResult.error());
    MappedFile mappedFile = std::move(fileResult.value());
    return readFormat(std::span<const uint8_t>(
        mappedFile.data(), mappedFile.size()));
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while reading FLAC format"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC metadata exceeds container limits"));
}

Expected<FlacMetadata, FlacError> FlacCodec::readMetadata(
    const std::filesystem::path& filePath) const try {
    auto fileResult = MappedFile::open(filePath);
    if (!fileResult) return makeUnexpected(fileResult.error());
    MappedFile mappedFile = std::move(fileResult.value());
    return readMetadata(std::span<const uint8_t>(
        mappedFile.data(), mappedFile.size()));
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while reading FLAC metadata"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC metadata exceeds container limits"));
}

Expected<FlacFormat, FlacError> FlacCodec::readFormat(
    std::span<const uint8_t> flacBytes) const try {
    if (hasOggCapturePattern(flacBytes)) {
        uint64_t totalSamples = 0;
        auto nativeBytes = demuxOggFlac(flacBytes, &totalSamples);
        if (!nativeBytes) return makeUnexpected(nativeBytes.error());
        auto format = readFormat(std::span<const uint8_t>(nativeBytes.value()));
        if (!format) return makeUnexpected(format.error());
        if (format->totalSampleFrames == 0) {
            format->totalSampleFrames = totalSamples;
        }
        return format;
    }
    auto parsed = parseMetadata(flacBytes, false);
    if (!parsed) return makeUnexpected(parsed.error());
    return toAudioFormat(parsed.value().streamInfo);
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while reading FLAC format"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC metadata exceeds container limits"));
}

Expected<FlacMetadata, FlacError> FlacCodec::readMetadata(
    std::span<const uint8_t> flacBytes) const try {
    if (hasOggCapturePattern(flacBytes)) {
        auto nativeBytes = demuxOggFlac(flacBytes);
        if (!nativeBytes) return makeUnexpected(nativeBytes.error());
        return readMetadata(std::span<const uint8_t>(nativeBytes.value()));
    }
    auto parsed = parseMetadata(flacBytes, true);
    if (!parsed) return makeUnexpected(parsed.error());
    return parsed.value().metadata;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while reading FLAC metadata"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC metadata exceeds container limits"));
}

Expected<bool, FlacError> FlacCodec::writeFile(
    const std::filesystem::path& filePath,
    const std::vector<uint8_t>& bytes) const try {
    std::ofstream output(filePath, std::ios::binary | std::ios::trunc);
    if (!output) return makeUnexpected(error("Unable to create FLAC file"));
    if (!bytes.empty()) {
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
    }
    if (!output) return makeUnexpected(error("Failed writing FLAC file"));
    return true;
} catch (const std::filesystem::filesystem_error& exception) {
    return makeUnexpected(error(
        "FLAC file operation failed: " + std::string(exception.what())));
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while writing FLAC file"));
}

// ============================================================================
// FlacStreamEncoder: O(1)-RAM incremental Native & Ogg-FLAC encoder
// ============================================================================

struct FlacStreamEncoder::Impl {
    bool open = false;
    int sampleRate = 0;
    int channels = 0;
    int bitDepth = 16;
    uint32_t blockSize = kFlacDefaultBlockSize;
    FlacContainer container = FlacContainer::Native;
    FlacLevelProfile levelProfile{};
    bool useAvx2 = false;
    uint8_t sampleRateCode = 0;
    uint16_t sampleRateExtra = 0;
    uint8_t sampleSizeCode = 0;

    LpcWindowBank regularWindows;
    FrameScratch scratch;
    Md5Context md5;
    std::unique_ptr<PcmMd5Writer> md5Writer;

    std::vector<int32_t> pendingPcm;
    uint64_t frameNumber = 0;
    uint64_t totalFrames = 0;
    uint32_t minBlockSize = 0xFFFFu;
    uint32_t maxBlockSize = 0;
    uint32_t minFrameSize = 0xFFFFFFu;
    uint32_t maxFrameSize = 0;
    std::array<uint8_t, 34> finalStreamInfo{};

    audio_io::ogg::OggStreamMuxer oggMuxer{0x464C4143u}; // "FLAC"

    void encodeOneBlock(const int32_t* interleaved, uint32_t blockFrames,
                        bool isEos, std::vector<uint8_t>& outBytes) {
        md5Writer->appendBatch(interleaved, static_cast<size_t>(blockFrames) * static_cast<size_t>(channels));

        const LpcWindowBank localWindows = (blockFrames == blockSize)
            ? LpcWindowBank{}
            : makeLpcWindowBank(blockFrames, levelProfile.windowCount);
        const LpcWindowBank& lpcWindows = (blockFrames == blockSize)
            ? regularWindows : localWindows;

        for (int ch = 0; ch < channels; ++ch) {
            scratch.channelSamples[static_cast<size_t>(ch)].resize(blockFrames);
        }
        if (channels == 2) {
            int64_t* c0 = scratch.channelSamples[0].data();
            int64_t* c1 = scratch.channelSamples[1].data();
            scratch.side.resize(blockFrames);
            scratch.mid.resize(blockFrames);
            int64_t* sidePtr = scratch.side.data();
            int64_t* midPtr = scratch.mid.data();
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
            uint32_t si = 0;
            for (; si + 3 < blockFrames; si += 4) {
                const int32x4x2_t lr = vld2q_s32(interleaved + si * 2);
                const int32x4_t l32 = lr.val[0];
                const int32x4_t r32 = lr.val[1];
                const int32x4_t mid32 = vhaddq_s32(l32, r32);
                vst1q_s64(c0 + si + 0, vmovl_s32(vget_low_s32(l32)));
                vst1q_s64(c0 + si + 2, vmovl_s32(vget_high_s32(l32)));
                vst1q_s64(c1 + si + 0, vmovl_s32(vget_low_s32(r32)));
                vst1q_s64(c1 + si + 2, vmovl_s32(vget_high_s32(r32)));
                vst1q_s64(midPtr + si + 0, vmovl_s32(vget_low_s32(mid32)));
                vst1q_s64(midPtr + si + 2, vmovl_s32(vget_high_s32(mid32)));
                vst1q_s64(sidePtr + si + 0, vsubl_s32(vget_low_s32(l32), vget_low_s32(r32)));
                vst1q_s64(sidePtr + si + 2, vsubl_s32(vget_high_s32(l32), vget_high_s32(r32)));
            }
            for (; si < blockFrames; ++si) {
                const int64_t l = interleaved[si * 2];
                const int64_t r = interleaved[si * 2 + 1];
                c0[si] = l;
                c1[si] = r;
                sidePtr[si] = l - r;
                midPtr[si] = (l + r) >> 1;
            }
#else
            for (uint32_t i = 0; i < blockFrames; ++i) {
                const int64_t l = interleaved[i * 2];
                const int64_t r = interleaved[i * 2 + 1];
                c0[i] = l;
                c1[i] = r;
                sidePtr[i] = l - r;
                midPtr[i] = (l + r) >> 1;
            }
#endif
        } else if (channels == 1) {
            int64_t* c0 = scratch.channelSamples[0].data();
            for (uint32_t i = 0; i < blockFrames; ++i) {
                c0[i] = interleaved[i];
            }
        } else {
            for (uint32_t i = 0; i < blockFrames; ++i) {
                for (int ch = 0; ch < channels; ++ch) {
                    scratch.channelSamples[static_cast<size_t>(ch)][i] =
                        interleaved[static_cast<size_t>(i) * static_cast<size_t>(channels) + static_cast<size_t>(ch)];
                }
            }
        }

        const unsigned uBitDepth = static_cast<unsigned>(bitDepth);
        uint8_t channelAssignment = static_cast<uint8_t>(channels - 1);
        std::array<const std::vector<int64_t>*, 2> stereoOutBufs{};
        std::array<const SubframePlan*, 2> stereoOutPlans{};

        if (channels == 2) {
            const int64_t* leftPtr = scratch.channelSamples[0].data();
            const int64_t* rightPtr = scratch.channelSamples[1].data();
            const int64_t* sidePtr = scratch.side.data();
            const int64_t* midPtr = scratch.mid.data();
            std::array<unsigned, 4> slotFixedOrders{};
            const uint64_t estL = estimateFixedOrdersFast(leftPtr, blockFrames, uBitDepth, slotFixedOrders[0]);
            const uint64_t estR = estimateFixedOrdersFast(rightPtr, blockFrames, uBitDepth, slotFixedOrders[1]);
            const uint64_t estM = estimateFixedOrdersFast(midPtr, blockFrames, uBitDepth, slotFixedOrders[2]);
            const uint64_t estS = estimateFixedOrdersFast(sidePtr, blockFrames, uBitDepth + 1, slotFixedOrders[3]);
            const std::array<uint64_t, 4> estimatedBits{
                estL + estR, estL + estS, estS + estR, estM + estS
            };
            constexpr std::array<std::pair<unsigned, unsigned>, 4> pairSlots{{
                {0, 1}, {0, 3}, {3, 1}, {2, 3}
            }};
            constexpr std::array<uint8_t, 4> assignments{1, 8, 9, 10};
            const std::array<const std::vector<int64_t>*, 4> slotBufs{
                &scratch.channelSamples[0], &scratch.channelSamples[1],
                &scratch.mid, &scratch.side
            };
            const std::array<unsigned, 4> slotDepths{
                uBitDepth, uBitDepth, uBitDepth, uBitDepth + 1
            };

            std::array<unsigned, 4> order{0, 1, 2, 3};
            std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
                return estimatedBits[a] < estimatedBits[b];
            });
            scratch.stereoReady.fill(false);
            auto ensureSlot = [&](unsigned slot) -> const SubframePlan& {
                if (!scratch.stereoReady[slot]) {
                    planSubframe(*slotBufs[slot], slotDepths[slot], lpcWindows,
                                 levelProfile, useAvx2, scratch,
                                 scratch.stereoPlans[slot],
                                 static_cast<int>(slotFixedOrders[slot]));
                    scratch.stereoReady[slot] = true;
                }
                return scratch.stereoPlans[slot];
            };

            unsigned evalCount = 1;
            if (levelProfile.stereoMaxPairs > 1) {
                const uint64_t tolerance = std::max<uint64_t>(
                    128, estimatedBits[order[0]] / levelProfile.stereoTolDivisor);
                for (unsigned idx = 1; idx < levelProfile.stereoMaxPairs; ++idx) {
                    if (estimatedBits[order[idx]] <= estimatedBits[order[0]] + tolerance) {
                        evalCount = idx + 1;
                    } else {
                        break;
                    }
                }
            }
            uint64_t bestPairBits = std::numeric_limits<uint64_t>::max();
            unsigned bestCand = order[0];
            for (unsigned idx = 0; idx < evalCount; ++idx) {
                const unsigned cand = order[idx];
                const auto [s0, s1] = pairSlots[cand];
                const uint64_t bits = ensureSlot(s0).totalBits + ensureSlot(s1).totalBits;
                if (bits < bestPairBits) {
                    bestPairBits = bits;
                    bestCand = cand;
                }
            }
            channelAssignment = assignments[bestCand];
            const auto [w0, w1] = pairSlots[bestCand];
            stereoOutBufs[0] = slotBufs[w0];
            stereoOutBufs[1] = slotBufs[w1];
            stereoOutPlans[0] = &scratch.stereoPlans[w0];
            stereoOutPlans[1] = &scratch.stereoPlans[w1];
        } else {
            for (int ch = 0; ch < channels; ++ch) {
                planSubframe(scratch.channelSamples[static_cast<size_t>(ch)], uBitDepth,
                             lpcWindows, levelProfile, useAvx2, scratch,
                             scratch.multiPlans[static_cast<size_t>(ch)]);
            }
        }

        std::vector<uint8_t> frameBuf;
        frameBuf.reserve(static_cast<size_t>(blockFrames) * static_cast<size_t>(channels) * 2 + 64);
        frameBuf.push_back(0xFF);
        frameBuf.push_back(0xF8);
        frameBuf.push_back(static_cast<uint8_t>((7u << 4) | sampleRateCode));
        frameBuf.push_back(static_cast<uint8_t>((channelAssignment << 4) | (sampleSizeCode << 1)));
        appendUtf8Integer(frameBuf, frameNumber);
        appendBe16(frameBuf, static_cast<uint16_t>(blockFrames - 1));
        if (sampleRateCode == 12) {
            frameBuf.push_back(static_cast<uint8_t>(sampleRateExtra));
        } else if (sampleRateCode == 13 || sampleRateCode == 14) {
            appendBe16(frameBuf, sampleRateExtra);
        }
        frameBuf.push_back(crc8(frameBuf.data(), frameBuf.size()));

        scratch.writer.clear();
        if (channels == 2) {
            writeSubframePlan(scratch.writer, *stereoOutBufs[0], *stereoOutPlans[0]);
            writeSubframePlan(scratch.writer, *stereoOutBufs[1], *stereoOutPlans[1]);
        } else {
            for (int ch = 0; ch < channels; ++ch) {
                writeSubframePlan(scratch.writer,
                                  scratch.channelSamples[static_cast<size_t>(ch)],
                                  scratch.multiPlans[static_cast<size_t>(ch)]);
            }
        }
        scratch.writer.align();
        const auto& encodedSubframes = scratch.writer.bytes();
        frameBuf.insert(frameBuf.end(), encodedSubframes.begin(), encodedSubframes.end());
        appendBe16(frameBuf, crc16(frameBuf.data(), frameBuf.size()));

        const uint32_t fsz = static_cast<uint32_t>(frameBuf.size());
        minFrameSize = std::min(minFrameSize, fsz);
        maxFrameSize = std::max(maxFrameSize, fsz);
        minBlockSize = std::min(minBlockSize, blockFrames);
        maxBlockSize = std::max(maxBlockSize, blockFrames);
        ++frameNumber;
        totalFrames += blockFrames;

        if (container == FlacContainer::Ogg) {
            (void)oggMuxer.writePacket(frameBuf, totalFrames, false, isEos, outBytes);
        } else {
            outBytes.insert(outBytes.end(), frameBuf.begin(), frameBuf.end());
        }
    }

    std::array<uint8_t, 34> buildStreamInfoPayload(
        uint32_t minBs, uint32_t maxBs, uint32_t minFs, uint32_t maxFs,
        uint64_t totalSampleCount, const std::array<uint8_t, 16>& digest) const noexcept {
        std::array<uint8_t, 34> si{};
        si[0] = static_cast<uint8_t>(minBs >> 8);
        si[1] = static_cast<uint8_t>(minBs);
        si[2] = static_cast<uint8_t>(maxBs >> 8);
        si[3] = static_cast<uint8_t>(maxBs);
        si[4] = static_cast<uint8_t>(minFs >> 16);
        si[5] = static_cast<uint8_t>(minFs >> 8);
        si[6] = static_cast<uint8_t>(minFs);
        si[7] = static_cast<uint8_t>(maxFs >> 16);
        si[8] = static_cast<uint8_t>(maxFs >> 8);
        si[9] = static_cast<uint8_t>(maxFs);
        const uint64_t fields =
            (static_cast<uint64_t>(sampleRate) << 44) |
            (static_cast<uint64_t>(channels - 1) << 41) |
            (static_cast<uint64_t>(bitDepth - 1) << 36) |
            (totalSampleCount & 0xFFFFFFFFFull);
        for (int i = 0; i < 8; ++i) {
            si[10 + static_cast<size_t>(i)] = static_cast<uint8_t>(fields >> (56 - i * 8));
        }
        std::memcpy(si.data() + 18, digest.data(), 16);
        return si;
    }
};

FlacStreamEncoder::FlacStreamEncoder() : impl_(std::make_unique<Impl>()) {}
FlacStreamEncoder::~FlacStreamEncoder() = default;
FlacStreamEncoder::FlacStreamEncoder(FlacStreamEncoder&&) noexcept = default;
FlacStreamEncoder& FlacStreamEncoder::operator=(FlacStreamEncoder&&) noexcept = default;

Expected<std::vector<uint8_t>, FlacError> FlacStreamEncoder::open(
    int sampleRateHz,
    int channelCount,
    int bitDepth,
    const FlacMetadata* metadata,
    FlacEncodeOptions options) {
    if (bitDepth < 4 || bitDepth > 32) {
        return makeUnexpected(error("FLAC bit depth must be between 4 and 32"));
    }
    if (channelCount < 1 || channelCount > 8 || sampleRateHz < 1 || sampleRateHz > 0xFFFFF) {
        return makeUnexpected(error("FLAC requires 1-8 channels and a valid sample rate"));
    }
    if (options.blockSize < kFlacMinimumBlockSize || options.blockSize > kFlacMaximumBlockSize) {
        return makeUnexpected(error("FLAC encoder block size must be between 16 and 65535"));
    }
    if (options.compressionLevel < kFlacMinCompressionLevel ||
        options.compressionLevel > kFlacMaxCompressionLevel) {
        return makeUnexpected(error("FLAC compression level must be between 0 and 8"));
    }

    reset();
    impl_->sampleRate = sampleRateHz;
    impl_->channels = channelCount;
    impl_->bitDepth = bitDepth;
    impl_->blockSize = options.blockSize;
    impl_->container = options.container;
    impl_->levelProfile = profileForLevel(options.compressionLevel);
    impl_->useAvx2 = simd::hasAvx2Fma() || simd::hasNeon();

    impl_->sampleRateCode = 0;
    impl_->sampleRateExtra = 0;
    if (sampleRateHz == 88200) impl_->sampleRateCode = 1;
    else if (sampleRateHz == 176400) impl_->sampleRateCode = 2;
    else if (sampleRateHz == 192000) impl_->sampleRateCode = 3;
    else if (sampleRateHz == 8000) impl_->sampleRateCode = 4;
    else if (sampleRateHz == 16000) impl_->sampleRateCode = 5;
    else if (sampleRateHz == 22050) impl_->sampleRateCode = 6;
    else if (sampleRateHz == 24000) impl_->sampleRateCode = 7;
    else if (sampleRateHz == 32000) impl_->sampleRateCode = 8;
    else if (sampleRateHz == 44100) impl_->sampleRateCode = 9;
    else if (sampleRateHz == 48000) impl_->sampleRateCode = 10;
    else if (sampleRateHz == 96000) impl_->sampleRateCode = 11;
    else if (sampleRateHz % 1000 == 0 && sampleRateHz / 1000 <= 255) {
        impl_->sampleRateCode = 12;
        impl_->sampleRateExtra = static_cast<uint16_t>(sampleRateHz / 1000);
    } else if (sampleRateHz <= 65535) {
        impl_->sampleRateCode = 13;
        impl_->sampleRateExtra = static_cast<uint16_t>(sampleRateHz);
    } else if (sampleRateHz % 10 == 0 && sampleRateHz / 10 <= 65535) {
        impl_->sampleRateCode = 14;
        impl_->sampleRateExtra = static_cast<uint16_t>(sampleRateHz / 10);
    }

    impl_->sampleSizeCode = bitDepth == 8 ? 1
        : bitDepth == 12 ? 2
        : bitDepth == 16 ? 4
        : bitDepth == 20 ? 5
        : bitDepth == 24 ? 6
        : 0;

    impl_->regularWindows = makeLpcWindowBank(impl_->blockSize, impl_->levelProfile.windowCount);
    impl_->scratch.writer.reserveBytes(static_cast<size_t>(impl_->blockSize) * static_cast<size_t>(channelCount) * 4 + 64);
    impl_->md5 = Md5Context{};
    impl_->md5Writer = std::make_unique<PcmMd5Writer>(impl_->md5, static_cast<unsigned>(bitDepth));
    impl_->pendingPcm.clear();
    impl_->pendingPcm.reserve(static_cast<size_t>(impl_->blockSize) * static_cast<size_t>(channelCount) * 2);
    impl_->frameNumber = 0;
    impl_->totalFrames = 0;
    impl_->minBlockSize = 0xFFFFu;
    impl_->maxBlockSize = 0;
    impl_->minFrameSize = 0xFFFFFFu;
    impl_->maxFrameSize = 0;
    impl_->open = true;

    std::vector<uint8_t> comments;
    bool hasComments = false;
    std::vector<uint8_t> picture;
    bool hasPicture = false;
    if (metadata) {
        auto cr = makeVorbisComments(*metadata);
        if (!cr) return makeUnexpected(cr.error());
        comments = std::move(*cr);
        hasComments = !metadata->title.empty() || !metadata->artist.empty() ||
                      !metadata->album.empty() || !metadata->genre.empty() ||
                      !metadata->comment.empty() || !metadata->lyrics.empty() ||
                      metadata->year > 0 || metadata->trackNumber > 0 ||
                      !metadata->additionalComments.empty();
        if (!metadata->coverArtData.empty()) {
            auto pr = makePictureBlock(*metadata);
            if (!pr) return makeUnexpected(pr.error());
            picture = std::move(*pr);
            hasPicture = true;
        }
    }

    const std::array<uint8_t, 16> zeroMd5{};
    const auto placeholderSi = impl_->buildStreamInfoPayload(
        impl_->blockSize, impl_->blockSize, 0, 0, 0, zeroMd5);
    impl_->finalStreamInfo = placeholderSi;

    std::vector<uint8_t> headerBytes;
    if (impl_->container == FlacContainer::Ogg) {
        impl_->oggMuxer.beginStream(0x464C4143u);
        // Ogg-FLAC requires at least one metadata header packet (Vorbis comment) after BOS.
        if (!hasComments) {
            FlacMetadata defaultMeta;
            auto cr = makeVorbisComments(defaultMeta);
            if (!cr) return makeUnexpected(cr.error());
            comments = std::move(*cr);
            hasComments = true;
        }
        const uint16_t extraPackets = static_cast<uint16_t>(1 + (hasPicture ? 1 : 0));
        std::vector<uint8_t> bosPkt;
        bosPkt.push_back(0x7Fu);
        bosPkt.insert(bosPkt.end(), {'F', 'L', 'A', 'C', 0x01, 0x00});
        appendBe16(bosPkt, extraPackets);
        bosPkt.insert(bosPkt.end(), {'f', 'L', 'a', 'C'});
        bosPkt.push_back(0x00u); // not last
        appendBe24(bosPkt, 34);
        bosPkt.insert(bosPkt.end(), placeholderSi.begin(), placeholderSi.end());
        (void)impl_->oggMuxer.writePacket(bosPkt, 0, true, false, headerBytes);

        std::vector<uint8_t> commentPkt;
        commentPkt.push_back(static_cast<uint8_t>(4u | (hasPicture ? 0x00u : 0x80u)));
        appendBe24(commentPkt, static_cast<uint32_t>(comments.size()));
        commentPkt.insert(commentPkt.end(), comments.begin(), comments.end());
        (void)impl_->oggMuxer.writePacket(commentPkt, 0, false, false, headerBytes);

        if (hasPicture) {
            std::vector<uint8_t> picPkt;
            picPkt.push_back(static_cast<uint8_t>(6u | 0x80u));
            appendBe24(picPkt, static_cast<uint32_t>(picture.size()));
            picPkt.insert(picPkt.end(), picture.begin(), picture.end());
            (void)impl_->oggMuxer.writePacket(picPkt, 0, false, false, headerBytes);
        }
    } else {
        headerBytes.insert(headerBytes.end(), {'f', 'L', 'a', 'C'});
        const bool hasFollow = hasComments || hasPicture;
        headerBytes.push_back(static_cast<uint8_t>(hasFollow ? 0x00u : 0x80u));
        appendBe24(headerBytes, 34);
        headerBytes.insert(headerBytes.end(), placeholderSi.begin(), placeholderSi.end());
        if (hasComments) {
            headerBytes.push_back(static_cast<uint8_t>(4u | (hasPicture ? 0x00u : 0x80u)));
            appendBe24(headerBytes, static_cast<uint32_t>(comments.size()));
            headerBytes.insert(headerBytes.end(), comments.begin(), comments.end());
        }
        if (hasPicture) {
            headerBytes.push_back(static_cast<uint8_t>(6u | 0x80u));
            appendBe24(headerBytes, static_cast<uint32_t>(picture.size()));
            headerBytes.insert(headerBytes.end(), picture.begin(), picture.end());
        }
    }
    return headerBytes;
}

Expected<std::vector<uint8_t>, FlacError> FlacStreamEncoder::encodeFloatChunk(
    const float* interleavedPcm,
    size_t sampleFrameCount) {
    if (!impl_->open) {
        return makeUnexpected(error("FlacStreamEncoder is not open"));
    }
    if (sampleFrameCount == 0) return std::vector<uint8_t>{};
    if (!interleavedPcm) {
        return makeUnexpected(error("Null PCM pointer passed to FlacStreamEncoder"));
    }

    const int64_t scale = int64_t{1} << (impl_->bitDepth - 1);
    const double minVal = static_cast<double>(-scale);
    const double maxVal = static_cast<double>(scale - 1);
    const size_t totalSamples = sampleFrameCount * static_cast<size_t>(impl_->channels);

    std::vector<int32_t> quantized(totalSamples);
    for (size_t i = 0; i < totalSamples; ++i) {
        const float s = interleavedPcm[i];
        if (!std::isfinite(s)) {
            return makeUnexpected(error("FLAC input contains a non-finite sample"));
        }
        const double scaled = std::round(static_cast<double>(s) * static_cast<double>(scale));
        quantized[i] = static_cast<int32_t>(std::clamp(scaled, minVal, maxVal));
    }
    return encodePcmChunk(quantized.data(), sampleFrameCount);
}

Expected<std::vector<uint8_t>, FlacError> FlacStreamEncoder::encodePcmChunk(
    const int32_t* interleavedPcm,
    size_t sampleFrameCount) {
    if (!impl_->open) {
        return makeUnexpected(error("FlacStreamEncoder is not open"));
    }
    if (sampleFrameCount == 0) return std::vector<uint8_t>{};
    if (!interleavedPcm) {
        return makeUnexpected(error("Null PCM pointer passed to FlacStreamEncoder"));
    }

    const size_t ch = static_cast<size_t>(impl_->channels);
    const size_t blockSamples = static_cast<size_t>(impl_->blockSize) * ch;
    impl_->pendingPcm.insert(impl_->pendingPcm.end(),
                             interleavedPcm,
                             interleavedPcm + sampleFrameCount * ch);

    std::vector<uint8_t> outBytes;
    size_t offset = 0;
    while (impl_->pendingPcm.size() - offset >= blockSamples) {
        impl_->encodeOneBlock(impl_->pendingPcm.data() + offset,
                              impl_->blockSize, false, outBytes);
        offset += blockSamples;
    }
    if (offset > 0) {
        impl_->pendingPcm.erase(impl_->pendingPcm.begin(),
                                impl_->pendingPcm.begin() + static_cast<std::ptrdiff_t>(offset));
    }
    return outBytes;
}

Expected<std::vector<uint8_t>, FlacError> FlacStreamEncoder::finish() {
    if (!impl_->open) {
        return makeUnexpected(error("FlacStreamEncoder is not open"));
    }

    std::vector<uint8_t> outBytes;
    const size_t ch = static_cast<size_t>(impl_->channels);
    const uint32_t remFrames = static_cast<uint32_t>(impl_->pendingPcm.size() / ch);
    if (remFrames > 0) {
        // FLAC allows any final block size >= 16; if remFrames < 16 and totalFrames == 0,
        // pad with silence to 16 so the stream remains spec-valid, otherwise emit exact remFrames
        // (FLAC spec permits a trailing last frame with blocksize < 16).
        if (remFrames < 16 && impl_->totalFrames == 0) {
            impl_->pendingPcm.resize(16 * ch, 0);
            impl_->encodeOneBlock(impl_->pendingPcm.data(), 16, true, outBytes);
        } else {
            impl_->encodeOneBlock(impl_->pendingPcm.data(), remFrames, true, outBytes);
        }
        impl_->pendingPcm.clear();
    } else if (impl_->container == FlacContainer::Ogg) {
        // Emit empty EOS page to close Ogg logical bitstream cleanly.
        (void)impl_->oggMuxer.writePacket({}, impl_->totalFrames, false, true, outBytes);
    }

    impl_->md5Writer->flush();
    const auto digest = impl_->md5.finish();
    const uint32_t finalMinBs = (impl_->minBlockSize <= impl_->maxBlockSize) ? impl_->minBlockSize : impl_->blockSize;
    const uint32_t finalMaxBs = (impl_->maxBlockSize > 0) ? impl_->maxBlockSize : impl_->blockSize;
    const uint32_t finalMinFs = (impl_->minFrameSize <= impl_->maxFrameSize) ? impl_->minFrameSize : 0;
    const uint32_t finalMaxFs = impl_->maxFrameSize;
    impl_->finalStreamInfo = impl_->buildStreamInfoPayload(
        finalMinBs, finalMaxBs, finalMinFs, finalMaxFs, impl_->totalFrames, digest);

    impl_->open = false;
    return outBytes;
}

std::array<uint8_t, 34> FlacStreamEncoder::patchedStreamInfo() const noexcept {
    return impl_->finalStreamInfo;
}

uint64_t FlacStreamEncoder::totalSampleFrames() const noexcept {
    return impl_->totalFrames;
}

bool FlacStreamEncoder::isOpen() const noexcept {
    return impl_->open;
}

void FlacStreamEncoder::reset() {
    impl_->open = false;
    impl_->pendingPcm.clear();
    impl_->totalFrames = 0;
    impl_->frameNumber = 0;
}

} // namespace audio_io::flac
