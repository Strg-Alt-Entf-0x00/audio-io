// std_file_reader.cpp - Portable file I/O implementation
#include "std_file_reader.h"
#include <fstream>
#include <system_error>

namespace audio_io {
namespace io {

StdFileReader::StdFileReader(std::filesystem::path path)
    : m_path(std::move(path)) {
}

Expected<std::vector<uint8_t>, AudioError> StdFileReader::readEntireFile() {
    std::error_code ec;
    
    if (!std::filesystem::exists(m_path, ec)) {
        return Unexpected<AudioError>{AudioError{
            "File does not exist: " + m_path.string(),
            ec.value()
        }};
    }

    auto sizeResult = getFileSize();
    if (!sizeResult) {
        return Unexpected<AudioError>{sizeResult.error()};
    }

    const int64_t fileSize = *sizeResult;
    if (fileSize == 0) {
        return std::vector<uint8_t>{};
    }

    std::ifstream file(m_path, std::ios::binary);
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to open file: " + m_path.string(),
            errno
        }};
    }

    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    file.read(reinterpret_cast<char*>(buffer.data()), fileSize);

    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to read file: " + m_path.string(),
            errno
        }};
    }

    return buffer;
}

Expected<std::vector<uint8_t>, AudioError> StdFileReader::readBytes(int64_t offset, size_t count) {
    std::ifstream file(m_path, std::ios::binary);
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to open file: " + m_path.string(),
            errno
        }};
    }

    file.seekg(offset, std::ios::beg);
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to seek in file: " + m_path.string(),
            errno
        }};
    }

    std::vector<uint8_t> buffer(count);
    file.read(reinterpret_cast<char*>(buffer.data()), count);

    if (file.gcount() != static_cast<std::streamsize>(count)) {
        buffer.resize(static_cast<size_t>(file.gcount()));
    }

    return buffer;
}

bool StdFileReader::exists() const {
    std::error_code ec;
    return std::filesystem::exists(m_path, ec);
}

Expected<int64_t, AudioError> StdFileReader::getFileSize() const {
    std::error_code ec;
    auto size = std::filesystem::file_size(m_path, ec);
    
    if (ec) {
        return Unexpected<AudioError>{AudioError{
            "Failed to get file size: " + m_path.string(),
            ec.value()
        }};
    }

    return static_cast<int64_t>(size);
}

} // namespace io
} // namespace audio_io
