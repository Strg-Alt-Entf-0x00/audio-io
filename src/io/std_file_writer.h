// std_file_writer.h - Portable file writing using std::ofstream
#pragma once

#include "file_writer.h"

namespace audio_io {
namespace io {

class StdFileWriter : public FileWriter {
public:
    explicit StdFileWriter(std::filesystem::path path);
    ~StdFileWriter() override = default;

    Expected<bool, AudioError> writeEntireFile(std::span<const uint8_t> data) override;
    Expected<bool, AudioError> appendToFile(std::span<const uint8_t> data) override;

private:
    std::filesystem::path m_path;
};

} // namespace io
} // namespace audio_io
