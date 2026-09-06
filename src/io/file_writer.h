// file_writer.h - Platform-independent file writer abstraction
#pragma once

#include "audio_io/expected.h"
#include "audio_io/audio_reader.h"
#include <cstdint>
#include <vector>
#include <memory>
#include <filesystem>
#include <span>

namespace audio_io {
namespace io {

// Abstract base class for file writing backends
class FileWriter {
public:
    virtual ~FileWriter() = default;

    // Write entire buffer to file (creates or overwrites)
    virtual Expected<bool, AudioError> writeEntireFile(std::span<const uint8_t> data) = 0;
    
    // Append data to file
    virtual Expected<bool, AudioError> appendToFile(std::span<const uint8_t> data) = 0;

    // Factory method: Creates the best available backend for current platform
    static std::unique_ptr<FileWriter> create(const std::filesystem::path& path);
};

// Factory functions for convenience
Expected<bool, AudioError> writeEntireFile(const std::filesystem::path& path, std::span<const uint8_t> data);

} // namespace io
} // namespace audio_io
