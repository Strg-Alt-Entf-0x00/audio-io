// win32_file_reader.h - Optimized Windows file I/O using native Win32 API
// High-performance implementation using CreateFileW, ReadFile, etc.
#pragma once

#include "file_reader.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace audio_io {
namespace io {

// Windows-optimized file reader using native Win32 API
class Win32FileReader : public FileReader {
public:
    explicit Win32FileReader(std::filesystem::path path);
    ~Win32FileReader() override;

    Expected<std::vector<uint8_t>, AudioError> readEntireFile() override;
    Expected<std::vector<uint8_t>, AudioError> readBytes(int64_t offset, size_t count) override;
    bool exists() const override;
    Expected<int64_t, AudioError> getFileSize() const override;

    // Win32-specific: Get handle for streaming operations
    Expected<HANDLE, AudioError> openForStreaming();

private:
    std::filesystem::path m_path;
    HANDLE m_handle = INVALID_HANDLE_VALUE;
    bool m_ownsHandle = false;

    void closeHandle();
    Expected<HANDLE, AudioError> openHandle() const;
};

} // namespace io
} // namespace audio_io

#endif // _WIN32
