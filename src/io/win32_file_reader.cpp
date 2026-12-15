// win32_file_reader.cpp - Windows-native file I/O implementation
#include "win32_file_reader.h"

#ifdef _WIN32

#include <algorithm>
#include <limits>
#include <string>

namespace audio_io {
namespace io {

Win32FileReader::Win32FileReader(std::filesystem::path path)
    : m_path(std::move(path)) {
}

Win32FileReader::~Win32FileReader() {
    closeHandle();
}

void Win32FileReader::closeHandle() {
    if (m_ownsHandle && m_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
        m_ownsHandle = false;
    }
}

Expected<HANDLE, AudioError> Win32FileReader::openHandle() const {
    // CRITICAL FIX: Retry on access denied / sharing violation
    // After a file is written with exclusive access, Windows may need
    // time to release the lock
    int retryCount = 0;
    const int MAX_RETRIES = 5;
    
    while (retryCount < MAX_RETRIES) {
        HANDLE handle = CreateFileW(
            m_path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,  // Allow concurrent access
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );

        if (handle != INVALID_HANDLE_VALUE) {
            return handle;  // Success
        }

        DWORD error = GetLastError();
        
        // DEBUG: Check if error is 223
        if (error == 223 || error == ERROR_FILE_TOO_LARGE) {
            // This is the error! But why does CreateFileW return 223?
            // Add detailed message
            std::string msg = "CreateFileW returned ERROR_FILE_TOO_LARGE (223) - this should not happen! Path: " + 
                            m_path.string() + ", retry " + std::to_string(retryCount);
            if (retryCount < MAX_RETRIES - 1) {
                retryCount++;
                Sleep(50 * retryCount);  // Longer delay
                continue;
            }
            return Unexpected<AudioError>{AudioError{msg, 223}};
        }
        
        // Retry on sharing violation (32) or access denied (5)
        if ((error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED) 
            && retryCount < MAX_RETRIES - 1) {
            retryCount++;
            Sleep(10 * retryCount); // 10ms, 20ms, 30ms, 40ms, 50ms backoff
            continue;
        }
        
        // Other errors or max retries
        return Unexpected<AudioError>{AudioError{
            "Failed to open file (error " + std::to_string(error) + "): " + m_path.string(),
            static_cast<int>(error)
        }};
    }
    
    // Should never reach here
    return Unexpected<AudioError>{AudioError{
        "Failed to open file after retries: " + m_path.string(),
        ERROR_TOO_MANY_OPEN_FILES
    }};
}

Expected<std::vector<uint8_t>, AudioError> Win32FileReader::readEntireFile() {
    auto handleResult = openHandle();
    if (!handleResult) {
        return Unexpected<AudioError>{handleResult.error()};
    }

    HANDLE handle = *handleResult;

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(handle, &fileSize)) {
        DWORD error = GetLastError();
        CloseHandle(handle);
        return Unexpected<AudioError>{AudioError{
            "Failed to get file size: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    if (fileSize.QuadPart == 0) {
        CloseHandle(handle);
        return std::vector<uint8_t>{};
    }

    // Validate against the process address space (important on 32-bit x86)
    const uint64_t maxAllocSize = static_cast<uint64_t>((std::numeric_limits<size_t>::max)());
    if (fileSize.QuadPart < 0 || static_cast<uint64_t>(fileSize.QuadPart) > maxAllocSize) {
        CloseHandle(handle);
        return Unexpected<AudioError>{AudioError{
            "File size out of valid range: " + m_path.string(),
            ERROR_FILE_TOO_LARGE
        }};
    }

    size_t bufferSize = static_cast<size_t>(fileSize.QuadPart);
    std::vector<uint8_t> buffer;
    try {
        buffer.resize(bufferSize);
    } catch (const std::bad_alloc&) {
        CloseHandle(handle);
        return Unexpected<AudioError>{AudioError{
            "Failed to allocate memory for file: " + m_path.string(),
            ERROR_NOT_ENOUGH_MEMORY
        }};
    }

    size_t totalRead = 0;
    constexpr size_t kMaxReadChunk = static_cast<size_t>(0x40000000u); // 1 GiB per ReadFile call
    while (totalRead < bufferSize) {
        const DWORD chunkSize = static_cast<DWORD>(
            (std::min)(bufferSize - totalRead, kMaxReadChunk));
        DWORD bytesRead = 0;
        if (!ReadFile(handle, buffer.data() + totalRead, chunkSize, &bytesRead, nullptr)) {
            DWORD error = GetLastError();
            CloseHandle(handle);
            std::string errorMsg = "ReadFile failed (error " + std::to_string(error) +
                                   ", requested " + std::to_string(chunkSize) +
                                   " bytes, file size " + std::to_string(fileSize.QuadPart) + "): " +
                                   m_path.string();
            return Unexpected<AudioError>{AudioError{errorMsg, static_cast<int>(error)}};
        }
        if (bytesRead == 0) {
            break;
        }
        totalRead += static_cast<size_t>(bytesRead);
    }

    CloseHandle(handle);

    if (totalRead != bufferSize) {
        return Unexpected<AudioError>{AudioError{
            "Incomplete file read: " + m_path.string(),
            ERROR_HANDLE_EOF
        }};
    }

    return buffer;
}

Expected<std::vector<uint8_t>, AudioError> Win32FileReader::readBytes(int64_t offset, size_t count) {
    auto handleResult = openHandle();
    if (!handleResult) {
        return Unexpected<AudioError>{handleResult.error()};
    }

    HANDLE handle = *handleResult;

    LARGE_INTEGER seekPos;
    seekPos.QuadPart = offset;

    if (!SetFilePointerEx(handle, seekPos, nullptr, FILE_BEGIN)) {
        DWORD error = GetLastError();
        CloseHandle(handle);
        return Unexpected<AudioError>{AudioError{
            "Failed to seek in file: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    std::vector<uint8_t> buffer(count);
    size_t totalRead = 0;
    constexpr size_t kMaxReadChunk = static_cast<size_t>(0x40000000u);
    while (totalRead < count) {
        const DWORD chunkSize = static_cast<DWORD>(
            (std::min)(count - totalRead, kMaxReadChunk));
        DWORD bytesRead = 0;
        if (!ReadFile(handle, buffer.data() + totalRead, chunkSize, &bytesRead, nullptr)) {
            DWORD error = GetLastError();
            CloseHandle(handle);
            return Unexpected<AudioError>{AudioError{
                "Failed to read file: " + m_path.string(),
                static_cast<int>(error)
            }};
        }
        if (bytesRead == 0) {
            break;
        }
        totalRead += static_cast<size_t>(bytesRead);
    }

    CloseHandle(handle);

    if (totalRead < count) {
        buffer.resize(totalRead);
    }

    return buffer;
}

bool Win32FileReader::exists() const {
    DWORD attrs = GetFileAttributesW(m_path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

Expected<int64_t, AudioError> Win32FileReader::getFileSize() const {
    WIN32_FILE_ATTRIBUTE_DATA fileInfo;
    
    if (!GetFileAttributesExW(m_path.c_str(), GetFileExInfoStandard, &fileInfo)) {
        DWORD error = GetLastError();
        return Unexpected<AudioError>{AudioError{
            "Failed to get file attributes: " + m_path.string(),
            static_cast<int>(error)
        }};
    }

    LARGE_INTEGER size;
    size.HighPart = fileInfo.nFileSizeHigh;
    size.LowPart = fileInfo.nFileSizeLow;

    return size.QuadPart;
}

Expected<HANDLE, AudioError> Win32FileReader::openForStreaming() {
    if (m_handle != INVALID_HANDLE_VALUE && m_ownsHandle) {
        return m_handle;
    }

    auto handleResult = openHandle();
    if (!handleResult) {
        return Unexpected<AudioError>{handleResult.error()};
    }

    m_handle = *handleResult;
    m_ownsHandle = true;
    return m_handle;
}

} // namespace io
} // namespace audio_io

#endif // _WIN32
