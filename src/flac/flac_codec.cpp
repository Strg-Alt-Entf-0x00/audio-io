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

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace audio_io::flac {
namespace {

constexpr uint32_t kMaxMetadataLength = 0xFFFFFF;
constexpr uint32_t kMaxVorbisComments = 65536;
constexpr size_t kMaxPreservedMetadataBytes = 64 * 1024 * 1024;
constexpr size_t kMaxPreservedMetadataBlocks = 4096;
constexpr size_t kMaxOggPacketLength = 64 * 1024 * 1024;
constexpr unsigned kMaxEncodeThreads = 32;
constexpr uint64_t kAutoParallelFrameThreshold = 32;
constexpr uint64_t kInitialDecodeReserveFrames = 65536;
static_assert(kFlacMaximumBlockSize == std::numeric_limits<uint16_t>::max());

struct StreamInfo {
    uint16_t minimumBlockSize = 0;
    uint16_t maximumBlockSize = 0;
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
        while (size != 0) {
            const size_t count = std::min(size, buffer_.size() - buffered_);
            std::copy_n(data, count, buffer_.begin() + buffered_);
            buffered_ += count;
            data += count;
            size -= count;
            if (buffered_ == buffer_.size()) {
                processBlock(buffer_.data());
                buffered_ = 0;
            }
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
            for (size_t byte = 0; byte < 4; ++byte) {
                digest[word * 4 + byte] =
                    static_cast<uint8_t>(state_[word] >> (byte * 8));
            }
        }
        return digest;
    }

private:
    static uint32_t rotateLeft(uint32_t value, unsigned shift) {
        return (value << shift) | (value >> (32 - shift));
    }

    void processBlock(const uint8_t* data) {
        static const std::array<uint32_t, 64> constants = [] {
            std::array<uint32_t, 64> values{};
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = static_cast<uint32_t>(
                    std::floor(std::abs(std::sin(static_cast<double>(i + 1)))
                               * 4294967296.0));
            }
            return values;
        }();
        constexpr std::array<std::array<unsigned, 16>, 4> shifts{{
            {{7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22}},
            {{5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20}},
            {{4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23}},
            {{6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21}}
        }};

        std::array<uint32_t, 16> words{};
        for (size_t i = 0; i < words.size(); ++i) {
            words[i] = static_cast<uint32_t>(data[i * 4])
                | (static_cast<uint32_t>(data[i * 4 + 1]) << 8)
                | (static_cast<uint32_t>(data[i * 4 + 2]) << 16)
                | (static_cast<uint32_t>(data[i * 4 + 3]) << 24);
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        for (unsigned i = 0; i < 64; ++i) {
            uint32_t function = 0;
            unsigned wordIndex = 0;
            unsigned round = 0;
            if (i < 16) {
                function = (b & c) | (~b & d);
                wordIndex = i;
                round = 0;
            } else if (i < 32) {
                function = (d & b) | (~d & c);
                wordIndex = (5 * i + 1) & 15;
                round = 1;
            } else if (i < 48) {
                function = b ^ c ^ d;
                wordIndex = (3 * i + 5) & 15;
                round = 2;
            } else {
                function = c ^ (b | ~d);
                wordIndex = (7 * i) & 15;
                round = 3;
            }
            const uint32_t previousD = d;
            d = c;
            c = b;
            b += rotateLeft(a + function + constants[i] + words[wordIndex],
                            shifts[round][i & 15]);
            a = previousD;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
    }

    std::array<uint32_t, 4> state_{
        0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476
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
        for (unsigned byte = 0; byte < bytesPerSample_; ++byte) {
            buffer_[buffered_++] = static_cast<uint8_t>(value >> (byte * 8));
            if (buffered_ == buffer_.size()) {
                digest_.update(buffer_.data(), buffered_);
                buffered_ = 0;
            }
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
    std::array<uint8_t, 4096> buffer_{};
    size_t buffered_ = 0;
};

void updatePcmMd5(Md5Context& digest, const std::vector<int32_t>& samples,
                  unsigned bitDepth) {
    PcmMd5Writer writer(digest, bitDepth);
    for (int32_t sample : samples) {
        writer.append(sample);
    }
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

uint8_t crc8(const uint8_t* data, size_t size) {
    uint8_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                               : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

constexpr std::array<uint16_t, 256> makeCrc16Table() {
    std::array<uint16_t, 256> table{};
    for (size_t i = 0; i < table.size(); ++i) {
        uint16_t crc = static_cast<uint16_t>(i << 8);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x8005)
                                 : static_cast<uint16_t>(crc << 1);
        }
        table[i] = crc;
    }
    return table;
}

uint16_t crc16(const uint8_t* data, size_t size) {
    static constexpr auto table = makeCrc16Table();
    uint16_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t index = static_cast<uint8_t>((crc >> 8) ^ data[i]);
        crc = static_cast<uint16_t>((crc << 8) ^ table[index]);
    }
    return crc;
}

class BitWriter {
public:
    void write(uint64_t value, unsigned count) {
        while (count != 0) {
            const unsigned take = std::min(count, 8 - used_);
            const unsigned shift = count - take;
            const uint8_t mask = static_cast<uint8_t>((1u << take) - 1);
            const uint8_t chunk = static_cast<uint8_t>((value >> shift) & mask);
            current_ = static_cast<uint8_t>((current_ << take) | chunk);
            used_ += take;
            count -= take;
            if (used_ == 8) {
                bytes_.push_back(current_);
                current_ = 0;
                used_ = 0;
            }
        }
    }

    void writeZeros(uint64_t count) {
        while (count != 0) {
            const unsigned take = static_cast<unsigned>(
                std::min<uint64_t>(count, 8 - used_));
            current_ = static_cast<uint8_t>(current_ << take);
            used_ += take;
            count -= take;
            if (used_ == 8) {
                bytes_.push_back(current_);
                current_ = 0;
                used_ = 0;
            }
        }
    }

    void align() {
        if (used_ != 0) {
            current_ = static_cast<uint8_t>(current_ << (8 - used_));
            bytes_.push_back(current_);
            current_ = 0;
            used_ = 0;
        }
    }

    std::vector<uint8_t>& bytes() { return bytes_; }
    size_t bitCount() const { return bytes_.size() * 8 + used_; }

    void append(const BitWriter& other) {
        const size_t count = other.bitCount();
        const size_t fullByteBits = other.bytes_.size() * 8;
        size_t offset = 0;
        while (offset < count) {
            const unsigned destinationRoom = 8 - used_;
            size_t sourceRoom = 0;
            uint8_t sourceByte = 0;
            unsigned sourceShift = 0;
            if (offset < fullByteBits) {
                const size_t bitInByte = offset & 7;
                sourceByte = other.bytes_[offset >> 3];
                sourceRoom = 8 - bitInByte;
                sourceShift = static_cast<unsigned>(8 - bitInByte);
            } else {
                const size_t partialOffset = offset - fullByteBits;
                sourceByte = other.current_;
                sourceRoom = other.used_ - partialOffset;
                sourceShift = other.used_ - static_cast<unsigned>(partialOffset);
            }

            const unsigned take = static_cast<unsigned>(std::min<size_t>(
                std::min<size_t>(count - offset, sourceRoom), destinationRoom));
            const unsigned shift = sourceShift - take;
            const uint8_t mask = static_cast<uint8_t>((1u << take) - 1);
            write((sourceByte >> shift) & mask, take);
            offset += take;
        }
    }

private:
    std::vector<uint8_t> bytes_;
    uint8_t current_ = 0;
    unsigned used_ = 0;
};

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size, size_t bitOffset = 0)
        : data_(data), size_(size), bitOffset_(bitOffset) {}

    bool read(unsigned count, uint64_t& value) {
        if (count > 64 || bitOffset_ > size_ * 8 || count > size_ * 8 - bitOffset_) {
            return false;
        }
        value = 0;
        if (count == 0) return true;
        const unsigned bitInByte = static_cast<unsigned>(bitOffset_ & 7);
        if (count <= 8 - bitInByte) {
            const unsigned shift = 8 - bitInByte - count;
            const uint64_t mask = (uint64_t{1} << count) - 1;
            value = (data_[bitOffset_ >> 3] >> shift) & mask;
            bitOffset_ += count;
            return true;
        }
        while (count != 0) {
            const size_t byte = bitOffset_ >> 3;
            const unsigned available = 8 - static_cast<unsigned>(bitOffset_ & 7);
            const unsigned take = std::min(count, available);
            const unsigned shift = available - take;
            const uint64_t mask = (uint64_t{1} << take) - 1;
            value = (value << take) | ((data_[byte] >> shift) & mask);
            bitOffset_ += take;
            count -= take;
        }
        return true;
    }

    bool readUnary(uint64_t maximumZeros, uint64_t& zeroCount) {
        zeroCount = 0;
        while (bitOffset_ < size_ * 8) {
            const size_t byte = bitOffset_ >> 3;
            const unsigned bitInByte = static_cast<unsigned>(bitOffset_ & 7);
            const unsigned available = 8 - bitInByte;
            const uint8_t remaining = static_cast<uint8_t>(
                data_[byte] << bitInByte);
            const unsigned zeros = std::min<unsigned>(
                std::countl_zero(remaining), available);
            if (zeros > maximumZeros - zeroCount) return false;
            zeroCount += zeros;
            bitOffset_ += zeros;
            if (zeros < available) {
                ++bitOffset_;
                return true;
            }
        }
        return false;
    }

    bool readSigned(unsigned count, int64_t& value) {
        uint64_t raw = 0;
        if (count == 0 || count > 33 || !read(count, raw)) {
            return false;
        }
        const uint64_t sign = uint64_t{1} << (count - 1);
        value = (raw & sign) ? static_cast<int64_t>(raw) - (int64_t{1} << count)
                             : static_cast<int64_t>(raw);
        return true;
    }

    bool alignZero() {
        while ((bitOffset_ & 7) != 0) {
            uint64_t bit = 0;
            if (!read(1, bit) || bit != 0) return false;
        }
        return true;
    }

    size_t byteOffset() const { return (bitOffset_ + 7) >> 3; }
    size_t bitOffset() const { return bitOffset_; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t bitOffset_;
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
        || !isValidUtf8(metadata.comment) || !isValidUtf8(metadata.vorbisVendor)) {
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
    if (isCompactDisc) {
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

    if (!readString(metadata.vorbisVendor) || !isValidUtf8(metadata.vorbisVendor)
        || offset > size || size - offset < 4) return false;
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
        const std::string value = entry.substr(equals + 1);
        if (!isValidUtf8(value)) return false;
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
        const uint64_t packed = readBe64(data + 10);
        parsed.streamInfo.sampleRate = static_cast<uint32_t>((packed >> 44) & 0xFFFFF);
        parsed.streamInfo.channels = static_cast<uint8_t>(((packed >> 41) & 0x7) + 1);
        parsed.streamInfo.bitsPerSample = static_cast<uint8_t>(((packed >> 36) & 0x1F) + 1);
        parsed.streamInfo.totalSamples = packed & 0xFFFFFFFFF;
        std::copy_n(data + 18, parsed.streamInfo.md5.size(),
                    parsed.streamInfo.md5.begin());
        if (parsed.streamInfo.minimumBlockSize < 16
            || parsed.streamInfo.maximumBlockSize < parsed.streamInfo.minimumBlockSize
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

Expected<std::vector<int64_t>, FlacError> decodeSubframe(
    BitReader& bits, size_t blockSize, unsigned sampleBits) {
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
    std::vector<int64_t> samples(blockSize);

    if (type == 0) {
        int64_t value = 0;
        if (!bits.readSigned(effectiveBits, value)) {
            return makeUnexpected(error("Truncated FLAC constant subframe"));
        }
        std::fill(samples.begin(), samples.end(), value);
    } else if (type == 1) {
        for (int64_t& sample : samples) {
            if (!bits.readSigned(effectiveBits, sample)) {
                return makeUnexpected(error("Truncated FLAC verbatim subframe"));
            }
        }
    } else {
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
            if (!bits.readSigned(effectiveBits, samples[i])) {
                return makeUnexpected(error("Truncated FLAC predictor warm-up"));
            }
        }

        unsigned precision = 0;
        int shift = 0;
        std::vector<int64_t> coefficients;
        if (lpc) {
            uint64_t rawPrecision = 0;
            int64_t rawShift = 0;
            if (!bits.read(4, rawPrecision) || rawPrecision == 15
                || !bits.readSigned(5, rawShift) || rawShift < 0) {
                return makeUnexpected(error("Invalid FLAC LPC parameters"));
            }
            precision = static_cast<unsigned>(rawPrecision) + 1;
            shift = static_cast<int>(rawShift);
            coefficients.resize(order);
            for (int64_t& coefficient : coefficients) {
                if (!bits.readSigned(precision, coefficient)) {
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
        for (uint64_t partition = 0; partition < partitionCount; ++partition) {
            const uint64_t residualCount = partitionSize
                - (partition == 0 ? order : 0);
            uint64_t parameter = 0;
            if (!bits.read(riceBits, parameter)) {
                return makeUnexpected(error("Truncated FLAC Rice parameter"));
            }
            const uint64_t escape = (uint64_t{1} << riceBits) - 1;
            unsigned rawWidth = 0;
            if (parameter == escape) {
                uint64_t width = 0;
                if (!bits.read(5, width)) {
                    return makeUnexpected(error("Truncated FLAC escape width"));
                }
                rawWidth = static_cast<unsigned>(width);
            }

            for (uint64_t n = 0; n < residualCount; ++n) {
                int64_t residual = 0;
                if (parameter == escape) {
                    if (rawWidth != 0 && !bits.readSigned(rawWidth, residual)) {
                        return makeUnexpected(error("Truncated FLAC escaped residual"));
                    }
                } else {
                    uint64_t quotient = 0, remainder = 0;
                    if (!bits.readUnary(uint64_t{1} << 40, quotient)) {
                        return makeUnexpected(error("Invalid FLAC Rice unary code"));
                    }
                    if (!bits.read(static_cast<unsigned>(parameter), remainder)
                        || quotient > (std::numeric_limits<uint64_t>::max() >> parameter)) {
                        return makeUnexpected(error("Invalid or overflowing FLAC Rice residual"));
                    }
                    const uint64_t base = quotient << parameter;
                    if (remainder > std::numeric_limits<uint64_t>::max() - base) {
                        return makeUnexpected(error("FLAC Rice residual overflows"));
                    }
                    const uint64_t folded = base | remainder;
                    if (folded > 0xFFFFFFFFULL) {
                        return makeUnexpected(error("FLAC residual exceeds signed 32-bit range"));
                    }
                    residual = (folded & 1)
                        ? -static_cast<int64_t>((folded >> 1) + 1)
                        : static_cast<int64_t>(folded >> 1);
                }

                const size_t index = static_cast<size_t>(
                    partition * partitionSize + (partition == 0 ? order : 0) + n);
                int64_t prediction = 0;
                if (fixed) {
                    if (order == 1) prediction = samples[index - 1];
                    else if (order == 2) {
                        prediction = 2 * samples[index - 1] - samples[index - 2];
                    } else if (order == 3) {
                        prediction = 3 * samples[index - 1] - 3 * samples[index - 2]
                            + samples[index - 3];
                    } else if (order == 4) {
                        prediction = 4 * samples[index - 1] - 6 * samples[index - 2]
                            + 4 * samples[index - 3] - samples[index - 4];
                    }
                } else if (lpc) {
                    int64_t partial0 = 0, partial1 = 0;
                    int64_t partial2 = 0, partial3 = 0;
                    unsigned coefficient = 0;
                    for (; coefficient + 3 < order; coefficient += 4) {
                        partial0 += coefficients[coefficient]
                            * samples[index - 1 - coefficient];
                        partial1 += coefficients[coefficient + 1]
                            * samples[index - 2 - coefficient];
                        partial2 += coefficients[coefficient + 2]
                            * samples[index - 3 - coefficient];
                        partial3 += coefficients[coefficient + 3]
                            * samples[index - 4 - coefficient];
                    }
                    for (; coefficient < order; ++coefficient) {
                        partial0 += coefficients[coefficient]
                            * samples[index - 1 - coefficient];
                    }
                    prediction = partial0 + partial1 + partial2 + partial3;
                    prediction >>= shift;
                }
                const int64_t reconstructed = prediction + residual;
                if (reconstructed < effectiveMinimum
                    || reconstructed > effectiveMaximum) {
                    return makeUnexpected(
                        error("Decoded FLAC sample exceeds subframe bit depth"));
                }
                samples[index] = reconstructed;
            }
        }
    }

    for (int64_t& sample : samples) {
        if (sample < effectiveMinimum || sample > effectiveMaximum) {
            return makeUnexpected(error("Decoded FLAC sample exceeds subframe bit depth"));
        }
        if (wastedBits != 0) sample *= int64_t{1} << wastedBits;
    }
    return samples;
}

uint64_t foldSigned(int64_t value) {
    return value < 0
        ? (static_cast<uint64_t>(-(value + 1)) << 1) | 1
        : static_cast<uint64_t>(value) << 1;
}

unsigned signedBitWidth(int64_t value) {
    if (value == 0) return 0;
    const uint64_t magnitude = value < 0
        ? static_cast<uint64_t>(~value)
        : static_cast<uint64_t>(value);
    return std::bit_width(magnitude) + 1;
}

struct RicePartition {
    size_t start = 0;
    size_t count = 0;
    unsigned parameter = 0;
    unsigned rawWidth = 0;
};

struct RiceEncoding {
    unsigned method = 0;
    unsigned partitionOrder = 0;
    uint64_t bitCost = std::numeric_limits<uint64_t>::max();
    std::vector<RicePartition> partitions;
};

std::optional<RiceEncoding> chooseRiceEncoding(
    const std::vector<int64_t>& residuals, size_t blockSize,
    unsigned predictorOrder) {
    constexpr unsigned kMaximumRiceParameter = 30;
    constexpr uint64_t kMaximumFoldedResidual = 0xFFFFFFFFULL;
    using Prefix = std::array<uint16_t, 32>;

    bool riceValuesRepresentable = true;
    for (int64_t residual : residuals) {
        if (foldSigned(residual) > kMaximumFoldedResidual) {
            riceValuesRepresentable = false;
        }
    }

    const unsigned maximumPartitionOrder = std::min<unsigned>(
        8, static_cast<unsigned>(std::bit_width(blockSize) - 1));
    std::vector<Prefix> prefix;
    std::vector<uint16_t> prefixIndex;
    if (riceValuesRepresentable) {
        std::vector<uint8_t> isPrefixBoundary(residuals.size() + 1, 0);
        isPrefixBoundary[0] = 1;
        for (unsigned partitionOrder = 0;
             partitionOrder <= maximumPartitionOrder; ++partitionOrder) {
            const size_t partitionCount = size_t{1} << partitionOrder;
            const size_t partitionSize = blockSize / partitionCount;
            if (blockSize % partitionCount != 0
                || partitionSize < predictorOrder) {
                continue;
            }
            size_t residualStart = 0;
            for (size_t partition = 0; partition < partitionCount; ++partition) {
                residualStart += partitionSize
                    - (partition == 0 ? predictorOrder : 0);
                isPrefixBoundary[residualStart] = 1;
            }
        }

        prefixIndex.assign(residuals.size() + 1,
                           std::numeric_limits<uint16_t>::max());
        prefix.reserve(std::count(isPrefixBoundary.begin(),
                                  isPrefixBoundary.end(), uint8_t{1}));
        Prefix cumulative{};
        prefixIndex[0] = 0;
        prefix.push_back(cumulative);
        for (size_t i = 0; i < residuals.size(); ++i) {
            uint64_t value = foldSigned(residuals[i]);
            while (value != 0) {
                const unsigned bit = std::countr_zero(value);
                ++cumulative[bit];
                value &= value - 1;
            }
            if (isPrefixBoundary[i + 1]) {
                prefixIndex[i + 1] = static_cast<uint16_t>(prefix.size());
                prefix.push_back(cumulative);
            }
        }
    }

    RiceEncoding best;
    for (unsigned partitionOrder = 0;
         partitionOrder <= maximumPartitionOrder; ++partitionOrder) {
        const size_t partitionCount = size_t{1} << partitionOrder;
        const size_t partitionSize = blockSize / partitionCount;
        if (blockSize % partitionCount != 0 || partitionSize < predictorOrder) {
            continue;
        }

        std::array<RiceEncoding, 2> candidates;
        std::array<bool, 2> valid{true, true};
        for (unsigned method = 0; method < candidates.size(); ++method) {
            candidates[method].method = method;
            candidates[method].partitionOrder = partitionOrder;
            candidates[method].bitCost = 6;
            candidates[method].partitions.reserve(partitionCount);
        }

        size_t residualStart = 0;
        for (size_t partition = 0; partition < partitionCount; ++partition) {
            const size_t residualCount = partitionSize
                - (partition == 0 ? predictorOrder : 0);
            const size_t residualEnd = residualStart + residualCount;
            unsigned rawWidth = 0;
            for (size_t i = residualStart; i < residualEnd; ++i) {
                rawWidth = std::max(rawWidth, signedBitWidth(residuals[i]));
            }

            std::array<uint64_t, kMaximumRiceParameter + 1> quotientSums{};
            if (riceValuesRepresentable) {
                const Prefix& startPrefix = prefix[prefixIndex[residualStart]];
                const Prefix& endPrefix = prefix[prefixIndex[residualEnd]];
                uint64_t quotientSum = 0;
                for (int bit = 31; bit >= 0; --bit) {
                    const uint64_t bitCount =
                        endPrefix[static_cast<size_t>(bit)]
                        - startPrefix[static_cast<size_t>(bit)];
                    quotientSum = bitCount + 2 * quotientSum;
                    if (bit <= static_cast<int>(kMaximumRiceParameter)) {
                        quotientSums[static_cast<size_t>(bit)] = quotientSum;
                    }
                }
            }

            std::array<uint64_t, 2> bestPartitionCosts{
                std::numeric_limits<uint64_t>::max(),
                std::numeric_limits<uint64_t>::max()
            };
            std::array<unsigned, 2> bestParameters{15, 31};
            if (rawWidth <= 31) {
                bestPartitionCosts[0] = 4 + 5
                    + static_cast<uint64_t>(residualCount) * rawWidth;
                bestPartitionCosts[1] = 5 + 5
                    + static_cast<uint64_t>(residualCount) * rawWidth;
            }
            if (riceValuesRepresentable) {
                for (unsigned parameter = 0;
                     parameter <= kMaximumRiceParameter; ++parameter) {
                    const uint64_t quotientCost = quotientSums[parameter]
                        + static_cast<uint64_t>(residualCount) * (parameter + 1);
                    if (parameter <= 14 && quotientCost + 4 < bestPartitionCosts[0]) {
                        bestPartitionCosts[0] = quotientCost + 4;
                        bestParameters[0] = parameter;
                    }
                    if (quotientCost + 5 < bestPartitionCosts[1]) {
                        bestPartitionCosts[1] = quotientCost + 5;
                        bestParameters[1] = parameter;
                    }
                }
            }
            for (unsigned method = 0; method < candidates.size(); ++method) {
                if (bestPartitionCosts[method]
                    == std::numeric_limits<uint64_t>::max()) {
                    valid[method] = false;
                    continue;
                }
                const unsigned escapeParameter = method == 0 ? 15 : 31;
                candidates[method].bitCost += bestPartitionCosts[method];
                candidates[method].partitions.push_back(
                    {residualStart, residualCount, bestParameters[method],
                     bestParameters[method] == escapeParameter ? rawWidth : 0});
            }
            residualStart = residualEnd;

            const bool method0CannotWin = !valid[0]
                || candidates[0].bitCost >= best.bitCost;
            const bool method1CannotWin = !valid[1]
                || candidates[1].bitCost >= best.bitCost;
            if (method0CannotWin && method1CannotWin) {
                valid = {false, false};
                break;
            }
        }
        if (residualStart == residuals.size()) {
            for (unsigned method = 0; method < candidates.size(); ++method) {
                if (valid[method] && candidates[method].partitions.size() == partitionCount
                    && candidates[method].bitCost < best.bitCost) {
                    best = std::move(candidates[method]);
                }
            }
        }
    }
    if (best.bitCost == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    return best;
}

void writeRiceEncoding(BitWriter& writer, const std::vector<int64_t>& residuals,
                       const RiceEncoding& encoding) {
    const unsigned parameterBits = encoding.method == 0 ? 4 : 5;
    const unsigned escapeParameter = (1u << parameterBits) - 1;
    writer.write(encoding.method, 2);
    writer.write(encoding.partitionOrder, 4);
    for (const RicePartition& partition : encoding.partitions) {
        if (partition.parameter == escapeParameter) {
            writer.write(escapeParameter, parameterBits);
            writer.write(partition.rawWidth, 5);
            for (size_t i = partition.start;
                 i < partition.start + partition.count; ++i) {
                writer.write(static_cast<uint64_t>(residuals[i]), partition.rawWidth);
            }
            continue;
        }
        writer.write(partition.parameter, parameterBits);
        const uint64_t mask = partition.parameter == 0
            ? 0 : (uint64_t{1} << partition.parameter) - 1;
        for (size_t i = partition.start;
             i < partition.start + partition.count; ++i) {
            const uint64_t value = foldSigned(residuals[i]);
            const uint64_t quotient = value >> partition.parameter;
            writer.writeZeros(quotient);
            writer.write(1, 1);
            writer.write(value & mask, partition.parameter);
        }
    }
}

int64_t fixedPrediction(const std::vector<int64_t>& samples, size_t index,
                        unsigned order) {
    if (order == 0) return 0;
    if (order == 1) return samples[index - 1];
    if (order == 2) return 2 * samples[index - 1] - samples[index - 2];
    if (order == 3) {
        return 3 * samples[index - 1] - 3 * samples[index - 2] + samples[index - 3];
    }
    return 4 * samples[index - 1] - 6 * samples[index - 2]
        + 4 * samples[index - 3] - samples[index - 4];
}

BitWriter makeVerbatimSubframe(const std::vector<int64_t>& samples,
                               unsigned bitDepth) {
    BitWriter writer;
    writer.write(0x02, 8);
    for (int64_t sample : samples) {
        writer.write(static_cast<uint64_t>(sample), bitDepth);
    }
    return writer;
}

BitWriter makeConstantSubframe(int64_t sample, unsigned bitDepth) {
    BitWriter writer;
    writer.write(0x00, 8);
    writer.write(static_cast<uint64_t>(sample), bitDepth);
    return writer;
}

bool calculateVerbatimSubframeBits(
    size_t sampleCount, unsigned bitDepth, uint64_t& bitCount) {
    if (bitDepth == 0) return false;
    const uint64_t count = static_cast<uint64_t>(sampleCount);
    const uint64_t maximum = std::numeric_limits<uint64_t>::max();
    if (count > (maximum - 8) / bitDepth) return false;
    bitCount = 8 + count * bitDepth;
    return true;
}

std::optional<BitWriter> makeFixedSubframe(const std::vector<int64_t>& samples,
                                           unsigned bitDepth, unsigned order) {
    if (order > samples.size()) return std::nullopt;
    uint64_t verbatimBits = 0;
    if (!calculateVerbatimSubframeBits(
            samples.size(), bitDepth, verbatimBits)) {
        return std::nullopt;
    }

    std::vector<int64_t> residuals;
    residuals.reserve(samples.size() - order);
    for (size_t i = order; i < samples.size(); ++i) {
        residuals.push_back(samples[i] - fixedPrediction(samples, i, order));
    }
    auto rice = chooseRiceEncoding(residuals, samples.size(), order);
    const uint64_t fixedBits =
        8 + static_cast<uint64_t>(order) * bitDepth;
    if (!rice || rice->bitCost > verbatimBits ||
        fixedBits > verbatimBits - rice->bitCost) {
        return std::nullopt;
    }

    BitWriter writer;
    writer.write((uint64_t{8} + order) << 1, 8);
    for (unsigned i = 0; i < order; ++i) writer.write(
        static_cast<uint64_t>(samples[i]), bitDepth);
    writeRiceEncoding(writer, residuals, *rice);
    return writer;
}

void calculateAutocorrelation(
    const std::vector<int64_t>& samples, unsigned maximumOrder,
    const std::vector<double>* window, std::vector<double>& windowedSamples,
    std::vector<double>& autocorrelation) {
    windowedSamples.resize(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        double sample = static_cast<double>(samples[i]);
        if (window != nullptr) sample *= (*window)[i];
        windowedSamples[i] = sample;
    }

    autocorrelation.assign(maximumOrder + 1, 0.0);
    for (unsigned lag = 0; lag <= maximumOrder; ++lag) {
        double sum = 0;
        for (size_t i = lag; i < windowedSamples.size(); ++i) {
            sum += windowedSamples[i] * windowedSamples[i - lag];
        }
        autocorrelation[lag] = sum;
    }
}

constexpr std::array<double, 3> kLpcTukeyAlphas{
    0.0, 0.5, 1.0
};
constexpr unsigned kLpcCoefficientPrecision = 14;
using LpcWindowBank =
    std::array<std::vector<double>, kLpcTukeyAlphas.size()>;

LpcWindowBank makeLpcWindowBank(size_t sampleCount) {
    LpcWindowBank windows;
    if (sampleCount <= 2) return windows;

    const double lastIndex = static_cast<double>(sampleCount - 1);
    for (size_t windowIndex = 1; windowIndex < kLpcTukeyAlphas.size();
         ++windowIndex) {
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

std::optional<BitWriter> makeLpcSubframe(
    const std::vector<int64_t>& samples, unsigned bitDepth,
    std::span<const double> coefficients, unsigned precision,
    std::vector<int64_t>& quantized, std::vector<int64_t>& residuals) {
    const unsigned order = static_cast<unsigned>(coefficients.size());
    const double coefficientMinimum =
        -static_cast<double>(int64_t{1} << (precision - 1));
    const double coefficientMaximum =
        static_cast<double>((int64_t{1} << (precision - 1)) - 1);
    quantized.resize(order);
    int shift = 15;
    bool representable = false;
    for (; shift >= 0; --shift) {
        const double scale = std::ldexp(1.0, shift);
        double quantizationError = 0.0;
        representable = true;
        for (unsigned i = 0; i < order; ++i) {
            const double scaled = std::round(
                coefficients[i] * scale + quantizationError);
            if (!std::isfinite(scaled) || scaled < coefficientMinimum
                || scaled > coefficientMaximum) {
                representable = false;
                break;
            }
            quantized[i] = static_cast<int64_t>(scaled);
            quantizationError += coefficients[i] * scale
                - static_cast<double>(quantized[i]);
        }
        if (representable) break;
    }
    if (!representable) return std::nullopt;

    uint64_t verbatimBits = 0;
    if (!calculateVerbatimSubframeBits(
            samples.size(), bitDepth, verbatimBits)) {
        return std::nullopt;
    }
    residuals.clear();
    for (size_t i = order; i < samples.size(); ++i) {
        int64_t prediction = 0;
        for (unsigned coefficient = 0; coefficient < order; ++coefficient) {
            prediction += quantized[coefficient] * samples[i - 1 - coefficient];
        }
        residuals.push_back(samples[i] - (prediction >> shift));
    }
    auto rice = chooseRiceEncoding(residuals, samples.size(), order);
    const uint64_t fixedBits = 8 + static_cast<uint64_t>(order) * bitDepth
        + 4 + 5 + static_cast<uint64_t>(order) * precision;
    if (!rice || rice->bitCost > verbatimBits ||
        fixedBits > verbatimBits - rice->bitCost) {
        return std::nullopt;
    }

    BitWriter writer;
    writer.write((uint64_t{31} + order) << 1, 8);
    for (unsigned i = 0; i < order; ++i) {
        writer.write(static_cast<uint64_t>(samples[i]), bitDepth);
    }
    writer.write(precision - 1, 4);
    writer.write(static_cast<uint64_t>(shift), 5);
    for (int64_t coefficient : quantized) {
        writer.write(static_cast<uint64_t>(coefficient), precision);
    }
    writeRiceEncoding(writer, residuals, *rice);
    return writer;
}

uint64_t estimateSubframeBits(const std::vector<int64_t>& samples,
                              unsigned bitDepth) {
    uint64_t best = 0;
    if (!calculateVerbatimSubframeBits(samples.size(), bitDepth, best)) {
        return std::numeric_limits<uint64_t>::max();
    }
    if (std::all_of(samples.begin(), samples.end(), [&](int64_t sample) {
            return sample == samples.front();
        })) {
        return std::min<uint64_t>(best, 8 + bitDepth);
    }

    for (unsigned order = 0; order <= 4 && order <= samples.size(); ++order) {
        std::vector<uint64_t> folded;
        folded.reserve(samples.size() - order);
        uint64_t foldedSum = 0;
        unsigned rawWidth = 0;
        bool riceValuesRepresentable = true;
        for (size_t i = order; i < samples.size(); ++i) {
            const int64_t residual = samples[i] - fixedPrediction(samples, i, order);
            const uint64_t value = foldSigned(residual);
            folded.push_back(value);
            foldedSum += value;
            rawWidth = std::max(rawWidth, signedBitWidth(residual));
            if (value > 0xFFFFFFFFULL) riceValuesRepresentable = false;
        }

        const uint64_t residualCount = folded.size();
        uint64_t residualCost = std::numeric_limits<uint64_t>::max();
        if (riceValuesRepresentable) {
            const uint64_t average = residualCount == 0 ? 0 : foldedSum / residualCount;
            const unsigned parameter = average == 0
                ? 0 : std::min<unsigned>(14, std::bit_width(average) - 1);
            uint64_t quotientSum = 0;
            for (uint64_t value : folded) quotientSum += value >> parameter;
            residualCost = 10 + quotientSum
                + residualCount * (parameter + 1);
        }
        if (rawWidth <= 31) {
            residualCost = std::min(
                residualCost, uint64_t{15} + residualCount * rawWidth);
        }
        if (residualCost != std::numeric_limits<uint64_t>::max()) {
            best = std::min(best, 8 + static_cast<uint64_t>(order) * bitDepth
                + residualCost);
        }
    }
    return best;
}

BitWriter encodeSubframe(const std::vector<int64_t>& samples, unsigned bitDepth,
                         const LpcWindowBank& windows) {
    BitWriter best = makeVerbatimSubframe(samples, bitDepth);
    if (std::all_of(samples.begin(), samples.end(), [&](int64_t sample) {
            return sample == samples.front();
        })) {
        BitWriter constant = makeConstantSubframe(samples.front(), bitDepth);
        if (constant.bitCount() < best.bitCount()) best = std::move(constant);
    }

    for (unsigned order = 0; order <= 4 && order <= samples.size(); ++order) {
        auto fixed = makeFixedSubframe(samples, bitDepth, order);
        if (fixed && fixed->bitCount() < best.bitCount()) {
            best = std::move(*fixed);
        }
    }

    if (samples.size() > 1) {
        constexpr unsigned kMaximumLpcOrder = 32;
        std::vector<double> windowedSamples;
        std::vector<double> autocorrelation;
        std::vector<int64_t> quantized;
        std::vector<int64_t> residuals;
        windowedSamples.reserve(samples.size());
        autocorrelation.reserve(kMaximumLpcOrder + 1);
        quantized.reserve(kMaximumLpcOrder);
        residuals.reserve(samples.size() - 1);
        for (size_t windowIndex = 0; windowIndex < windows.size();
             ++windowIndex) {
            const unsigned maximumOrder = std::min<unsigned>(
                windowIndex == 0 ? 8
                    : windowIndex == 1 ? 12 : kMaximumLpcOrder,
                static_cast<unsigned>(samples.size() - 1));
            const std::vector<double>* window = windowIndex == 0
                || windows[windowIndex].empty()
                ? nullptr : &windows[windowIndex];
            calculateAutocorrelation(
                samples, maximumOrder, window, windowedSamples, autocorrelation);
            if (autocorrelation[0] <= 0 || !std::isfinite(autocorrelation[0])) {
                continue;
            }
            std::array<double, 33> coefficients{};
            std::array<double, 33> previous{};
            double predictionError = autocorrelation[0];
            for (unsigned order = 1; order <= maximumOrder; ++order) {
                double numerator = autocorrelation[order];
                for (unsigned i = 1; i < order; ++i) {
                    numerator -= coefficients[i] * autocorrelation[order - i];
                }
                const double reflection = numerator / predictionError;
                if (!std::isfinite(reflection) || std::abs(reflection) >= 1.0) break;
                previous = coefficients;
                for (unsigned i = 1; i < order; ++i) {
                    coefficients[i] = previous[i] - reflection * previous[order - i];
                }
                coefficients[order] = reflection;
                predictionError *= 1.0 - reflection * reflection;

                if (order == 4 || order == 8 || order == 12
                    || order == maximumOrder) {
                    auto lpc = makeLpcSubframe(
                        samples, bitDepth,
                        std::span<const double>(coefficients.data() + 1, order),
                        kLpcCoefficientPrecision, quantized, residuals);
                    if (lpc && lpc->bitCount() < best.bitCount()) {
                        best = std::move(*lpc);
                    }
                }
                if (predictionError <= autocorrelation[0] * 1.0e-12) break;
            }
        }
    }
    return best;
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
    pcm.samples.reserve(audio.samples.size());
    for (float sample : audio.samples) {
        if (!std::isfinite(sample)) {
            return makeUnexpected(error("FLAC input contains a non-finite sample"));
        }
        const double scaled = std::round(static_cast<double>(sample) * scale);
        pcm.samples.push_back(static_cast<int32_t>(std::clamp(
            scaled, static_cast<double>(-scale),
            static_cast<double>(scale - 1))));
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
    const uint32_t blockSizePerFrame = options.blockSize;
    for (int32_t sample : audio.samples) {
        if (sample < minimumSample || sample > maximumSample) {
            return makeUnexpected(error("FLAC PCM sample exceeds the declared bit depth"));
        }
    }
    const std::array<uint8_t, 16> pcmDigest = pcmMd5(audio.samples, bitDepth);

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
            || !metadata->comment.empty() || metadata->year > 0
            || metadata->trackNumber > 0
            || !metadata->additionalComments.empty()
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
    output.insert(output.end(), pcmDigest.begin(), pcmDigest.end());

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
        makeLpcWindowBank(firstBlockSize);
    const LpcWindowBank lastFrameLpcWindows = lastBlockSize == firstBlockSize
        ? firstFrameLpcWindows : makeLpcWindowBank(lastBlockSize);
    auto encodeFrame = [&](uint64_t frameNumber) {
        const uint64_t firstFrame = frameNumber * blockSizePerFrame;
        const uint32_t blockSize = static_cast<uint32_t>(
            std::min<uint64_t>(blockSizePerFrame, frameCount - firstFrame));
        const LpcWindowBank& lpcWindows = blockSize == firstBlockSize
            ? firstFrameLpcWindows : lastFrameLpcWindows;
        std::vector<uint8_t> frame;
        BitWriter header;
        const uint8_t independentAssignment = static_cast<uint8_t>(channels - 1);
        uint8_t channelAssignment = independentAssignment;
        std::vector<std::vector<int64_t>> channelSamples(
            static_cast<size_t>(channels), std::vector<int64_t>(blockSize));
        for (uint32_t i = 0; i < blockSize; ++i) {
            for (int channel = 0; channel < channels; ++channel) {
                const int32_t sample = audio.samples[
                    (static_cast<size_t>(firstFrame + i) * channels) + channel];
                channelSamples[channel][i] = sample;
            }
        }

        std::vector<BitWriter> chosenSubframes;
        if (channels == 2) {
            std::vector<int64_t> side(blockSize);
            std::vector<int64_t> mid(blockSize);
            for (uint32_t i = 0; i < blockSize; ++i) {
                const int64_t left = channelSamples[0][i];
                const int64_t right = channelSamples[1][i];
                const int64_t sum = left + right;
                side[i] = left - right;
                mid[i] = sum >= 0 ? sum / 2 : (sum - 1) / 2;
            }

            const std::array<const std::vector<int64_t>*, 4> firstChannels{
                &channelSamples[0], &channelSamples[0], &side, &mid
            };
            const std::array<const std::vector<int64_t>*, 4> secondChannels{
                &channelSamples[1], &side, &channelSamples[1], &side
            };
            const std::array<unsigned, 4> firstBitDepths{
                static_cast<unsigned>(bitDepth), static_cast<unsigned>(bitDepth),
                static_cast<unsigned>(bitDepth + 1), static_cast<unsigned>(bitDepth)
            };
            const std::array<unsigned, 4> secondBitDepths{
                static_cast<unsigned>(bitDepth), static_cast<unsigned>(bitDepth + 1),
                static_cast<unsigned>(bitDepth), static_cast<unsigned>(bitDepth + 1)
            };
            const std::array<uint8_t, 4> assignments{
                independentAssignment, 8, 9, 10
            };
            std::array<uint64_t, 4> estimatedBits{};
            std::array<unsigned, 4> candidateOrder{0, 1, 2, 3};
            for (unsigned candidate = 0; candidate < candidateOrder.size(); ++candidate) {
                estimatedBits[candidate] =
                    estimateSubframeBits(*firstChannels[candidate],
                                         firstBitDepths[candidate])
                    + estimateSubframeBits(*secondChannels[candidate],
                                           secondBitDepths[candidate]);
            }
            std::sort(candidateOrder.begin(), candidateOrder.end(),
                [&](unsigned left, unsigned right) {
                    return estimatedBits[left] < estimatedBits[right];
                });

            std::array<BitWriter, 2> selected;
            uint64_t selectedBits = std::numeric_limits<uint64_t>::max();
            uint8_t selectedAssignment = independentAssignment;
            const uint64_t tolerance = std::max<uint64_t>(
                64, estimatedBits[candidateOrder[0]] / 200);
            const unsigned candidateCount =
                estimatedBits[candidateOrder[1]]
                    <= estimatedBits[candidateOrder[0]] + tolerance ? 2 : 1;
            for (unsigned index = 0; index < candidateCount; ++index) {
                const unsigned candidate = candidateOrder[index];
                std::array<BitWriter, 2> encoded{
                    encodeSubframe(*firstChannels[candidate],
                                   firstBitDepths[candidate], lpcWindows),
                    encodeSubframe(*secondChannels[candidate],
                                   secondBitDepths[candidate], lpcWindows)
                };
                const uint64_t encodedBits =
                    encoded[0].bitCount() + encoded[1].bitCount();
                if (encodedBits < selectedBits) {
                    selectedBits = encodedBits;
                    selectedAssignment = assignments[candidate];
                    selected = std::move(encoded);
                }
            }
            channelAssignment = selectedAssignment;
            chosenSubframes.push_back(std::move(selected[0]));
            chosenSubframes.push_back(std::move(selected[1]));
        } else {
            for (const auto& channel : channelSamples) {
                chosenSubframes.push_back(encodeSubframe(
                    channel, static_cast<unsigned>(bitDepth), lpcWindows));
            }
        }

        header.write(0x3FFE, 14);
        header.write(0, 1); // Reserved.
        header.write(0, 1); // Fixed-blocking strategy.
        header.write(7, 4); // Explicit 16-bit block size follows.
        header.write(sampleRateCode, 4);
        header.write(channelAssignment, 4);
        header.write(sampleSizeCode, 3);
        header.write(0, 1); // Reserved.
        header.align();
        frame = std::move(header.bytes());
        appendUtf8Integer(frame, frameNumber);
        appendBe16(frame, static_cast<uint16_t>(blockSize - 1));
        if (sampleRateCode == 12) {
            frame.push_back(static_cast<uint8_t>(sampleRateExtra));
        } else if (sampleRateCode == 13 || sampleRateCode == 14) {
            appendBe16(frame, sampleRateExtra);
        }
        frame.push_back(crc8(frame.data(), frame.size()));

        BitWriter subframes;
        for (const auto& encodedSubframe : chosenSubframes) {
            subframes.append(encodedSubframe);
        }
        subframes.align();
        const auto& encodedSubframes = subframes.bytes();
        frame.insert(frame.end(), encodedSubframes.begin(), encodedSubframes.end());
        appendBe16(frame, crc16(frame.data(), frame.size()));
        return frame;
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
        for (uint64_t frameNumber = 0; frameNumber < frameCountInStream;
             ++frameNumber) {
            std::vector<uint8_t> frame = encodeFrame(frameNumber);
            if (collectFrameSizes) {
                frameSizes[static_cast<size_t>(frameNumber)] =
                    static_cast<uint32_t>(frame.size());
            }
            output.insert(output.end(), frame.begin(), frame.end());
        }
    } else {
        const uint64_t framesPerWorker =
            (frameCountInStream + workerCount - 1) / workerCount;
        std::vector<std::future<std::vector<uint8_t>>> tasks;
        for (unsigned worker = 0; worker < workerCount; ++worker) {
            const uint64_t firstFrame = worker * framesPerWorker;
            if (firstFrame >= frameCountInStream) break;
            const uint64_t endFrame = std::min(
                frameCountInStream, firstFrame + framesPerWorker);
            tasks.push_back(std::async(std::launch::async,
                [&, firstFrame, endFrame] {
                    std::vector<uint8_t> frames;
                    for (uint64_t frameNumber = firstFrame;
                         frameNumber < endFrame; ++frameNumber) {
                        std::vector<uint8_t> frame = encodeFrame(frameNumber);
                        if (collectFrameSizes) {
                            frameSizes[static_cast<size_t>(frameNumber)] =
                                static_cast<uint32_t>(frame.size());
                        }
                        frames.insert(frames.end(), frame.begin(), frame.end());
                    }
                    return frames;
                }));
        }
        for (auto& task : tasks) {
            std::vector<uint8_t> frames = task.get();
            output.insert(output.end(), frames.begin(), frames.end());
        }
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

Expected<FlacFormat, FlacError> FlacCodec::decodePcmFrames(
    std::span<const uint8_t> bytes,
    const FlacPcmFrameCallback& callback) const try {
    if (hasOggCapturePattern(bytes)) {
        auto nativeBytes = demuxOggFlac(bytes);
        if (!nativeBytes) return makeUnexpected(nativeBytes.error());
        return decodePcmFrames(
            std::span<const uint8_t>(nativeBytes.value()), callback);
    }
    auto parsedResult = parseMetadata(bytes, false);
    if (!parsedResult) return makeUnexpected(parsedResult.error());
    const ParsedFile& parsed = parsedResult.value();

    FlacFormat format = toAudioFormat(parsed.streamInfo);
    Md5Context pcmDigest;
    PcmMd5Writer pcmDigestWriter(pcmDigest, format.bitDepth);

    size_t offset = parsed.audioOffset;
    uint64_t decodedFrames = 0;
    uint64_t expectedFrameNumber = 0;
    uint64_t previousBlockSize = 0;
    uint64_t fixedBlockSize = 0;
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
        streamBlockingStrategy = blockingStrategy;
        haveBlockingStrategy = true;

        uint64_t codedNumber = 0;
        if (!readUtf8Integer(bits, codedNumber)) {
            return makeUnexpected(error("Invalid FLAC frame number"));
        }
        bool variableBlocking = blockingStrategy != 0 || legacyVariableBlocking;
        if (!variableBlocking && blockingStrategy == 0
            && (blockCode == 6 || blockCode == 7)
            && codedNumber != expectedFrameNumber
            && codedNumber == decodedFrames) {
            legacyVariableBlocking = true;
            variableBlocking = true;
        }
        if ((!variableBlocking && codedNumber != expectedFrameNumber)
            || (variableBlocking && codedNumber != decodedFrames)) {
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
        std::vector<std::vector<int64_t>> channels(parsed.streamInfo.channels);
        for (uint8_t channel = 0; channel < parsed.streamInfo.channels; ++channel) {
            const bool sideChannel = (channelAssignment == 8 && channel == 1)
                || (channelAssignment == 9 && channel == 0)
                || (channelAssignment == 10 && channel == 1);
            auto decoded = decodeSubframe(
                bits, static_cast<size_t>(blockSize),
                bitDepth + (sideChannel ? 1U : 0U));
            if (!decoded) return makeUnexpected(decoded.error());
            channels[channel] = std::move(decoded.value());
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

        if (channelAssignment == 8) {
            for (size_t i = 0; i < static_cast<size_t>(blockSize); ++i) {
                channels[1][i] = channels[0][i] - channels[1][i];
            }
        } else if (channelAssignment == 9) {
            for (size_t i = 0; i < static_cast<size_t>(blockSize); ++i) {
                channels[0][i] += channels[1][i];
            }
        } else if (channelAssignment == 10) {
            for (size_t i = 0; i < static_cast<size_t>(blockSize); ++i) {
                const int64_t mid = channels[0][i];
                const int64_t side = channels[1][i];
                channels[0][i] = mid + (side >> 1) + (side & 1);
                channels[1][i] = mid - (side >> 1);
            }
        }

        const int64_t minimumSample = -(int64_t{1} << (bitDepth - 1));
        const int64_t maximumSample = (int64_t{1} << (bitDepth - 1)) - 1;
        if (decodedFrames > std::numeric_limits<uint64_t>::max() - blockSize) {
            return makeUnexpected(error("FLAC decoded sample count overflows"));
        }
        FlacPcmAudio chunk{};
        if (callback) {
            chunk.format = format;
            chunk.samples.reserve(
                static_cast<size_t>(blockSize) * parsed.streamInfo.channels);
        }
        for (size_t i = 0; i < static_cast<size_t>(blockSize); ++i) {
            for (uint8_t channel = 0; channel < parsed.streamInfo.channels; ++channel) {
                const int64_t sample = channels[channel][i];
                if (sample < minimumSample || sample > maximumSample) {
                    return makeUnexpected(
                        error("Decoded FLAC channel sample exceeds STREAMINFO bit depth"));
                }
                const int32_t pcmSample = static_cast<int32_t>(sample);
                pcmDigestWriter.append(pcmSample);
                if (callback) chunk.samples.push_back(pcmSample);
            }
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
    const bool hasMd5 = std::any_of(
        parsed.streamInfo.md5.begin(), parsed.streamInfo.md5.end(),
        [](uint8_t byte) { return byte != 0; });
    pcmDigestWriter.flush();
    if (hasMd5 && pcmDigest.finish() != parsed.streamInfo.md5) {
        return makeUnexpected(error("FLAC PCM MD5 signature mismatch"));
    }
    format.totalSampleFrames = decodedFrames;
    return format;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
}

Expected<FlacPcmAudio, FlacError> FlacCodec::decodePcm(
    const std::filesystem::path& filePath) const try {
    FlacPcmAudio audio{};
    bool reserved = false;
    auto formatResult = decodePcmFrames(
        filePath, [&audio, &reserved](const FlacPcmAudio& chunk)
            -> Expected<bool, FlacError> {
            if (!reserved) {
                const uint64_t reserveFrames = chunk.format.totalSampleFrames == 0
                    ? kInitialDecodeReserveFrames
                    : std::min(chunk.format.totalSampleFrames,
                               kInitialDecodeReserveFrames);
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

Expected<FlacPcmAudio, FlacError> FlacCodec::decodePcm(
    std::span<const uint8_t> flacBytes) const try {
    FlacPcmAudio audio{};
    bool reserved = false;
    auto formatResult = decodePcmFrames(
        flacBytes, [&audio, &reserved](const FlacPcmAudio& chunk)
            -> Expected<bool, FlacError> {
            if (!reserved) {
                const uint64_t reserveFrames = chunk.format.totalSampleFrames == 0
                    ? kInitialDecodeReserveFrames
                    : std::min(chunk.format.totalSampleFrames,
                               kInitialDecodeReserveFrames);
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
    audio.samples.reserve(pcm.samples.size());
    const double scale = static_cast<double>(
        uint64_t{1} << (pcm.format.bitDepth - 1));
    for (int32_t sample : pcm.samples) {
        audio.samples.push_back(static_cast<float>(static_cast<double>(sample) / scale));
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
    audio.samples.reserve(pcm.samples.size());
    const double scale = static_cast<double>(
        uint64_t{1} << (pcm.format.bitDepth - 1));
    for (int32_t sample : pcm.samples) {
        audio.samples.push_back(static_cast<float>(static_cast<double>(sample) / scale));
    }
    return audio;
} catch (const std::bad_alloc&) {
    return makeUnexpected(error("Insufficient memory while decoding FLAC audio"));
} catch (const std::length_error&) {
    return makeUnexpected(error("FLAC decode output exceeds container limits"));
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

} // namespace audio_io::flac
