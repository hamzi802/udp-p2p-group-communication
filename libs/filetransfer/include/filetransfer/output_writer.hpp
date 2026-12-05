#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace cn::filetransfer {

enum class WriteResult {
    Ok,
    BadName,      // unsafe or empty file name
    OpenFailed,   // could not create the output file
    NotOpen,      // writeChunk called before open()
    BadIndex,     // chunk index outside the file
    BadSize,      // wrong number of bytes for this chunk
    WriteFailed,  // disk full or other write error
};

// True only for a plain file name: no folders, no "..", no NUL bytes.
bool isSafeFileName(const std::string& name);

// Writes verified chunks at their correct offsets in one output file.
class OutputWriter {
public:
    static constexpr std::size_t kChunkSize = 16 * 1024;

    OutputWriter(std::filesystem::path directory, std::string fileName,
                 std::uint64_t fileSize);

    WriteResult open();
    WriteResult writeChunk(std::uint32_t index, const std::vector<std::uint8_t>& bytes);
    void close();

    bool complete() const;
    std::size_t chunkCount() const { return chunkCount_; }
    std::size_t written() const { return writtenCount_; }
    std::filesystem::path path() const { return directory_ / fileName_; }

private:
    std::size_t expectedSize(std::uint32_t index) const;

    std::filesystem::path directory_;
    std::string fileName_;
    std::uint64_t fileSize_;
    std::size_t chunkCount_;
    std::size_t writtenCount_ = 0;
    std::vector<bool> written_;
    std::fstream file_;
    bool open_ = false;
};

}  // namespace cn::filetransfer
