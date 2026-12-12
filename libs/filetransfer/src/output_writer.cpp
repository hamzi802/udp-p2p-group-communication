#include "filetransfer/output_writer.hpp"

#include <system_error>

namespace cn::filetransfer {

bool isSafeFileName(const std::string& name) {
    if (name.empty() || name.size() > 255) return false;
    if (name == "." || name == "..") return false;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == '\0') return false;
    }
    return true;
}

OutputWriter::OutputWriter(std::filesystem::path directory, std::string fileName,
                           std::uint64_t fileSize)
    : directory_(std::move(directory)),
      fileName_(std::move(fileName)),
      fileSize_(fileSize),
      chunkCount_(static_cast<std::size_t>((fileSize + kChunkSize - 1) / kChunkSize)),
      written_(chunkCount_, false) {}

std::size_t OutputWriter::expectedSize(std::uint32_t index) const {
    const std::uint64_t start = static_cast<std::uint64_t>(index) * kChunkSize;
    const std::uint64_t remaining = fileSize_ - start;
    return static_cast<std::size_t>(remaining < kChunkSize ? remaining : kChunkSize);
}

WriteResult OutputWriter::open() {
    if (!isSafeFileName(fileName_)) return WriteResult::BadName;

    std::error_code ec;
    std::filesystem::create_directories(directory_, ec);
    if (ec) return WriteResult::OpenFailed;

    // Create (or empty) the file, then reopen it for reading and writing.
    {
        std::ofstream create(path(), std::ios::binary | std::ios::trunc);
        if (!create) return WriteResult::OpenFailed;
    }
    file_.open(path(), std::ios::binary | std::ios::in | std::ios::out);
    if (!file_) return WriteResult::OpenFailed;

    open_ = true;
    return WriteResult::Ok;
}

WriteResult OutputWriter::writeChunk(std::uint32_t index,
                                     const std::vector<std::uint8_t>& bytes) {
    if (!open_) return WriteResult::NotOpen;
    if (index >= chunkCount_) return WriteResult::BadIndex;
    if (bytes.size() != expectedSize(index)) return WriteResult::BadSize;

    const auto offset = static_cast<std::streamoff>(
        static_cast<std::uint64_t>(index) * kChunkSize);
    file_.clear();
    file_.seekp(offset);
    file_.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    file_.flush();
    if (!file_) return WriteResult::WriteFailed;

    if (!written_[index]) {  // rewriting the same chunk is harmless
        written_[index] = true;
        ++writtenCount_;
    }
    return WriteResult::Ok;
}

void OutputWriter::close() {
    if (open_) {
        file_.close();
        open_ = false;
    }
}

bool OutputWriter::complete() const {
    return chunkCount_ != 0 && writtenCount_ == chunkCount_;
}

}  // namespace cn::filetransfer
