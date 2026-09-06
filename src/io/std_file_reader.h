// std_file_reader.h - Portable file I/O using std::filesystem and std::fstream
// Compatible with Windows, Linux, macOS, and any C++17+ platform
#pragma once

#include "file_reader.h"
#include <filesystem>
#include <fstream>

namespace audio_io {
namespace io {

// Portable file reader using standard library
class StdFileReader : public FileReader {
public:
    explicit StdFileReader(std::filesystem::path path);
    ~StdFileReader() override = default;

    Expected<std::vector<uint8_t>, AudioError> readEntireFile() override;
    Expected<std::vector<uint8_t>, AudioError> readBytes(int64_t offset, size_t count) override;
    bool exists() const override;
    Expected<int64_t, AudioError> getFileSize() const override;

private:
    std::filesystem::path m_path;
};

} // namespace io
} // namespace audio_io
