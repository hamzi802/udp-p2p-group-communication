#include "filetransfer/output_writer.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

using namespace cn::filetransfer;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) {                                                \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; \
            ++failures;                                               \
        }                                                             \
    } while (0)

using Bytes = std::vector<std::uint8_t>;

static fs::path freshDir(const char* name) {
    fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    return dir;
}

static Bytes readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void unsafeNamesRejected() {
    CHECK(!isSafeFileName(""));
    CHECK(!isSafeFileName(".."));
    CHECK(!isSafeFileName("."));
    CHECK(!isSafeFileName("../x"));
    CHECK(!isSafeFileName("a/b"));
    CHECK(!isSafeFileName("/etc/passwd"));
    CHECK(!isSafeFileName("a\\b"));
    CHECK(isSafeFileName("movie.bin"));

    OutputWriter w(freshDir("cn_ow_bad"), "../evil", 100);
    CHECK(w.open() == WriteResult::BadName);
}

static void chunksWrittenOutOfOrderLandAtRightOffsets() {
    fs::path dir = freshDir("cn_ow_order");
    // 2.5 chunks: two full chunks and a short last chunk of 8192 bytes.
    const std::uint64_t size = 16384 * 2 + 8192;
    OutputWriter w(dir, "out.bin", size);
    CHECK(w.open() == WriteResult::Ok);
    CHECK(w.chunkCount() == 3);

    CHECK(w.writeChunk(2, Bytes(8192, 'c')) == WriteResult::Ok);
    CHECK(w.writeChunk(0, Bytes(16384, 'a')) == WriteResult::Ok);
    CHECK(!w.complete());
    CHECK(w.writeChunk(1, Bytes(16384, 'b')) == WriteResult::Ok);
    CHECK(w.complete());
    w.close();

    Bytes d = readAll(w.path());
    CHECK(d.size() == size);
    CHECK(d[0] == 'a' && d[16383] == 'a');
    CHECK(d[16384] == 'b' && d[32767] == 'b');
    CHECK(d[32768] == 'c' && d[size - 1] == 'c');
}

static void badIndexAndSizeRejected() {
    OutputWriter w(freshDir("cn_ow_reject"), "out.bin", 16384 + 100);
    CHECK(w.writeChunk(0, Bytes(16384, 'a')) == WriteResult::NotOpen);
    CHECK(w.open() == WriteResult::Ok);
    CHECK(w.writeChunk(2, Bytes(100, 'x')) == WriteResult::BadIndex);
    CHECK(w.writeChunk(0, Bytes(100, 'x')) == WriteResult::BadSize);    // too short
    CHECK(w.writeChunk(1, Bytes(16384, 'x')) == WriteResult::BadSize);  // too long
    CHECK(w.written() == 0);
}

static void rewritingSameChunkIsNotDoubleCounted() {
    OutputWriter w(freshDir("cn_ow_rewrite"), "out.bin", 16384);
    CHECK(w.open() == WriteResult::Ok);
    CHECK(w.writeChunk(0, Bytes(16384, 'a')) == WriteResult::Ok);
    CHECK(w.writeChunk(0, Bytes(16384, 'a')) == WriteResult::Ok);
    CHECK(w.written() == 1);
    CHECK(w.complete());
}

static void openFailureIsReported() {
    // A regular file blocks creating a directory with the same path.
    fs::path blocker = freshDir("cn_ow_blocker");
    { std::ofstream f(blocker); f << "x"; }
    OutputWriter w(blocker / "sub", "out.bin", 100);
    CHECK(w.open() == WriteResult::OpenFailed);
    fs::remove(blocker);
}

int main() {
    unsafeNamesRejected();
    chunksWrittenOutOfOrderLandAtRightOffsets();
    badIndexAndSizeRejected();
    rewritingSameChunkIsNotDoubleCounted();
    openFailureIsReported();
    if (failures == 0) std::cout << "output writer tests passed\n";
    return failures == 0 ? 0 : 1;
}
