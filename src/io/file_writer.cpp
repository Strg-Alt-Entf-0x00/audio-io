// file_writer.cpp - Platform-independent file writer factory
#include "file_writer.h"
#include "std_file_writer.h"

#ifdef _WIN32
#include "win32_file_writer.h"
#endif

namespace audio_io {
namespace io {

// Factory method: Select best backend for platform
std::unique_ptr<FileWriter> FileWriter::create(const std::filesystem::path& path) {
#ifdef _WIN32
    // Windows: Use optimized Win32 API
    return std::make_unique<Win32FileWriter>(path);
#else
    // Linux, macOS, other: Use portable std:: implementation
    return std::make_unique<StdFileWriter>(path);
#endif
}

// Convenience function
Expected<bool, AudioError> writeEntireFile(const std::filesystem::path& path, std::span<const uint8_t> data) {
    auto writer = FileWriter::create(path);
    return writer->writeEntireFile(data);
}

} // namespace io
} // namespace audio_io
