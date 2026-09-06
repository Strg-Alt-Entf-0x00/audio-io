// std_file_writer.cpp - Portable file writing implementation
#include "std_file_writer.h"
#include <fstream>

namespace audio_io {
namespace io {

StdFileWriter::StdFileWriter(std::filesystem::path path)
    : m_path(std::move(path)) {
}

Expected<bool, AudioError> StdFileWriter::writeEntireFile(std::span<const uint8_t> data) {
    std::ofstream file(m_path, std::ios::binary | std::ios::trunc);
    
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to open file for writing: " + m_path.string(),
            errno
        }};
    }

    file.write(reinterpret_cast<const char*>(data.data()), data.size());
    
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to write to file: " + m_path.string(),
            errno
        }};
    }

    return true;
}

Expected<bool, AudioError> StdFileWriter::appendToFile(std::span<const uint8_t> data) {
    std::ofstream file(m_path, std::ios::binary | std::ios::app);
    
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to open file for appending: " + m_path.string(),
            errno
        }};
    }

    file.write(reinterpret_cast<const char*>(data.data()), data.size());
    
    if (!file) {
        return Unexpected<AudioError>{AudioError{
            "Failed to append to file: " + m_path.string(),
            errno
        }};
    }

    return true;
}

} // namespace io
} // namespace audio_io
