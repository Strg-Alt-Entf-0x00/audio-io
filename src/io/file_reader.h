#pragma once

#include "audio_io/expected.h"
#include "audio_io/audio_reader.h"
#include <cstdint>
#include <vector>
#include <memory>
#include <filesystem>

namespace audio_io {
namespace io {

// Abstract base class for file I/O backends
class FileReader {
public:
    virtual ~FileReader() = default;

    // Read entire file into memory
    virtual Expected<std::vector<uint8_t>, AudioError> readEntireFile() = 0;
    
    // Read specific byte range from file
    virtual Expected<std::vector<uint8_t>, AudioError> readBytes(int64_t offset, size_t count) = 0;
    
    // Check if file exists
    virtual bool exists() const = 0;
    
    // Get file size in bytes
    virtual Expected<int64_t, AudioError> getFileSize() const = 0;

    // Factory method: Creates the best available backend for current platform
    static std::unique_ptr<FileReader> create(const std::filesystem::path& path);
};

// Factory functions for convenience
Expected<std::vector<uint8_t>, AudioError> readEntireFile(const std::filesystem::path& path);
Expected<std::vector<uint8_t>, AudioError> readBytes(const std::filesystem::path& path, int64_t offset, size_t count);

} // namespace io
} // namespace audio_io
