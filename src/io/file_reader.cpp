// file_reader.cpp - Platform-independent file I/O factory
#include "file_reader.h"
#include "std_file_reader.h"

#ifdef _WIN32
#include "win32_file_reader.h"
#endif

namespace audio_io {
namespace io {

// Factory method: Select best backend for platform
std::unique_ptr<FileReader> FileReader::create(const std::filesystem::path& path) {
#ifdef _WIN32
    // Windows: Use optimized Win32 API
    return std::make_unique<Win32FileReader>(path);
#else
    // Linux, macOS, other: Use portable std:: implementation
    return std::make_unique<StdFileReader>(path);
#endif
}

// Convenience functions
Expected<std::vector<uint8_t>, AudioError> readEntireFile(const std::filesystem::path& path) {
    auto reader = FileReader::create(path);
    return reader->readEntireFile();
}

Expected<std::vector<uint8_t>, AudioError> readBytes(const std::filesystem::path& path, int64_t offset, size_t count) {
    auto reader = FileReader::create(path);
    return reader->readBytes(offset, count);
}

} // namespace io
} // namespace audio_io
