#include "filetransfer/chunk_messages.hpp"

#include <iostream>

using namespace cn::filetransfer;

static int failures = 0;
#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) {                                                \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; \
            ++failures;                                               \
        }                                                             \
    } while (0)

static FileIdBytes sampleFile() {
    FileIdBytes f{};
    for (std::size_t i = 0; i < f.size(); ++i) f[i] = static_cast<std::uint8_t>(i);
    return f;
}

static void requestRoundTripAndBytes() {
    ChunkRequestMsg m;
    m.file = sampleFile();
    m.requestId = 0x0102030405060708ULL;
    m.chunk = 10;
    WireBytes b = encodeChunkRequest(m);
    CHECK(b.size() == 44);
    CHECK(b[31] == 31);                    // last byte of the file id
    CHECK(b[32] == 1 && b[39] == 8);       // request id, big-endian
    CHECK(b[40] == 0 && b[41] == 0 && b[42] == 0 && b[43] == 10);  // chunk index
    auto d = decodeChunkRequest(b);
    CHECK(d.has_value());
    CHECK(d->file == m.file && d->requestId == m.requestId && d->chunk == 10);
}

static void dataRoundTripFullBlock() {
    ChunkDataMsg m;
    m.file = sampleFile();
    m.requestId = 77;
    m.chunk = 5;
    m.blockIndex = 15;
    m.blockCount = 16;
    m.data = WireBytes(1024, 0x5A);
    WireBytes b = encodeChunkData(m);
    CHECK(b.size() == 48 + 1024);
    CHECK(b.size() <= kChunkMaxPayload);
    CHECK(b[44] == 0 && b[45] == 15 && b[46] == 0 && b[47] == 16);
    auto d = decodeChunkData(b);
    CHECK(d.has_value());
    CHECK(d->blockIndex == 15 && d->blockCount == 16 && d->data == m.data);
    CHECK(d->requestId == 77 && d->chunk == 5);
}

static void dataRoundTripShortBlock() {
    ChunkDataMsg m;
    m.blockIndex = 0;
    m.blockCount = 1;
    m.data = WireBytes(10, 0x11);
    auto d = decodeChunkData(encodeChunkData(m));
    CHECK(d.has_value() && d->data.size() == 10);
}

static void errorRoundTrip() {
    ChunkErrorMsg m;
    m.file = sampleFile();
    m.requestId = 9;
    m.chunk = 3;
    m.code = ChunkErrorCode::Busy;
    WireBytes b = encodeChunkError(m);
    CHECK(b.size() == 45);
    auto d = decodeChunkError(b);
    CHECK(d.has_value() && d->code == ChunkErrorCode::Busy && d->requestId == 9);
}

static void malformedRequestRejected() {
    WireBytes b = encodeChunkRequest(ChunkRequestMsg{});
    WireBytes shorter(b.begin(), b.end() - 1);
    WireBytes longer = b;
    longer.push_back(0);
    CHECK(!decodeChunkRequest(shorter).has_value());
    CHECK(!decodeChunkRequest(longer).has_value());
    CHECK(!decodeChunkRequest(WireBytes{}).has_value());
}

static void malformedDataRejected() {
    ChunkDataMsg good;
    good.blockIndex = 0;
    good.blockCount = 2;
    good.data = WireBytes(100, 1);
    WireBytes b = encodeChunkData(good);
    CHECK(!b.empty());

    WireBytes noData(b.begin(), b.begin() + 48);
    CHECK(!decodeChunkData(noData).has_value());       // header only
    WireBytes tooBig = b;
    tooBig.resize(48 + 1025, 0);
    CHECK(!decodeChunkData(tooBig).has_value());       // block over 1024

    WireBytes badIndex = b;
    badIndex[45] = 2;                                  // index 2 of count 2
    CHECK(!decodeChunkData(badIndex).has_value());
    WireBytes zeroCount = b;
    zeroCount[47] = 0;
    CHECK(!decodeChunkData(zeroCount).has_value());
    WireBytes hugeCount = b;
    hugeCount[47] = 17;
    CHECK(!decodeChunkData(hugeCount).has_value());
}

static void invalidDataIsNotEncoded() {
    ChunkDataMsg m;
    m.blockCount = 2;
    CHECK(encodeChunkData(m).empty());                 // no data
    m.data = WireBytes(1025, 1);
    CHECK(encodeChunkData(m).empty());                 // too big
    m.data = WireBytes(10, 1);
    m.blockIndex = 2;
    CHECK(encodeChunkData(m).empty());                 // index >= count
    m.blockIndex = 0;
    m.blockCount = 0;
    CHECK(encodeChunkData(m).empty());                 // zero count
}

static void unknownErrorCodeRejected() {
    WireBytes b = encodeChunkError(ChunkErrorMsg{});
    b[44] = 0;
    CHECK(!decodeChunkError(b).has_value());
    b[44] = 4;
    CHECK(!decodeChunkError(b).has_value());
    CHECK(!decodeChunkError(WireBytes(44, 0)).has_value());
}

int main() {
    requestRoundTripAndBytes();
    dataRoundTripFullBlock();
    dataRoundTripShortBlock();
    errorRoundTrip();
    malformedRequestRejected();
    malformedDataRejected();
    invalidDataIsNotEncoded();
    unknownErrorCodeRejected();
    if (failures == 0) std::cout << "chunk message tests passed\n";
    return failures == 0 ? 0 : 1;
}
