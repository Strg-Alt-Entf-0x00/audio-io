// win32_file_writer.cpp - Windows-native file writing implementation
#include "win32_file_writer.h"

#ifdef _WIN32

namespace audio_io {
namespace io {

Win32FileWriter::Win32FileWriter(std::filesystem::path path)
    : m_path(std::move(path)) {
}

Expected<bool, AudioError> Win32FileWriter::writeEntireFile(std::span<const uint8_t> data) {
    HANDLE handle = CreateFileW(
        m_path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,  // CRITICAL: Allow concurrent reads while writing
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return Unexpected<AudioError>{AudioError{
            "Failed to create file: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    DWORD bytesWritten = 0;
    BOOL success = WriteFile(
        handle,
        data.data(),
        static_cast<DWORD>(data.size()),
        &bytesWritten,
        nullptr
    );

    // CRITICAL: Flush file buffers to disk BEFORE closing
    // Without this, immediate reads can fail with ERROR_FILE_TOO_LARGE (223)
    // because Windows hasn't committed the file metadata yet
    if (success) {
        FlushFileBuffers(handle);
    }

    CloseHandle(handle);

    if (!success || bytesWritten != data.size()) {
        DWORD error = GetLastError();
        return Unexpected<AudioError>{AudioError{
            "Failed to write complete file: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    return true;
}

Expected<bool, AudioError> Win32FileWriter::appendToFile(std::span<const uint8_t> data) {
    HANDLE handle = CreateFileW(
        m_path.c_str(),
        FILE_APPEND_DATA,
        0,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return Unexpected<AudioError>{AudioError{
            "Failed to open file for append: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    DWORD bytesWritten = 0;
    BOOL success = WriteFile(
        handle,
        data.data(),
        static_cast<DWORD>(data.size()),
        &bytesWritten,
        nullptr
    );

    CloseHandle(handle);

    if (!success || bytesWritten != data.size()) {
        DWORD error = GetLastError();
        return Unexpected<AudioError>{AudioError{
            "Failed to append to file: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    return true;
}

} // namespace io
} // namespace audio_io

#endif // _WIN32
