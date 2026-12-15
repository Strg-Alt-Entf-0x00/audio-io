// win32_file_writer.h - Windows-native file writing using Win32 API
#pragma once

#include "file_writer.h"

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

class Win32FileWriter : public FileWriter {
public:
    explicit Win32FileWriter(std::filesystem::path path);
    ~Win32FileWriter() override = default;

    Expected<bool, AudioError> writeEntireFile(std::span<const uint8_t> data) override;
    Expected<bool, AudioError> appendToFile(std::span<const uint8_t> data) override;

private:
    std::filesystem::path m_path;
};

} // namespace io
} // namespace audio_io

#endif // _WIN32
