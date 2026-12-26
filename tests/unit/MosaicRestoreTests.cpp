// Mosaic restoration wire format and frame matching (source/MosaicRestore.h).
//
// The restoration sidecar is shared with ffplay-fsr1 and its stream is produced by
// Python's struct("<4sIiidi"), so the header layout here is a contract with another
// program: getting an offset wrong does not fail to build, it silently desynchronises
// the pipe. These cases hold the parser to bytes written out by hand in that layout.
//
// The matcher is the other half. Restored frames do not arrive in timestamp order, and
// a queue scan that assumed they did is what once made the mosaic area flicker between
// restored and original with fifty frames buffered, so the out-of-order and
// generation-change cases below are regression cover, not illustration.
#include "veyra/source/MosaicRestore.h"

#include <cstring>
#include <iostream>
#include <vector>

using veyra::source::mosaic_wire::bestMatch;
using veyra::source::mosaic_wire::Candidate;
using veyra::source::mosaic_wire::Header;
using veyra::source::mosaic_wire::headerIsCorrupt;
using veyra::source::mosaic_wire::isStale;
using veyra::source::mosaic_wire::kHeaderBytes;
using veyra::source::mosaic_wire::parseHeader;

namespace {
unsigned checks = 0, failures = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) { ++failures; std::cout << "FAIL " << why << '\n'; }
}

// Exactly what the sidecar writes: little-endian, packed, no padding anywhere.
std::vector<uint8_t> packed(uint32_t generation, int32_t width, int32_t height,
                            double pts, int32_t length) {
    std::vector<uint8_t> bytes(kHeaderBytes);
    std::memcpy(bytes.data(), "LADA", 4);
    std::memcpy(bytes.data() + 4, &generation, 4);
    std::memcpy(bytes.data() + 8, &width, 4);
    std::memcpy(bytes.data() + 12, &height, 4);
    std::memcpy(bytes.data() + 16, &pts, 8);
    std::memcpy(bytes.data() + 24, &length, 4);
    return bytes;
}
} // namespace

int main() {
    // --- the wire ----------------------------------------------------------
    check(kHeaderBytes == 28, "the header is the 28 bytes struct(\"<4sIiidi\") produces");

    Header header;
    auto bytes = packed(7, 1920, 1080, 123.456, 1920 * 1080 * 3);
    check(parseHeader(bytes.data(), header), "a well-formed header parses");
    check(header.generation == 7, "generation");
    check(header.width == 1920 && header.height == 1080, "extent");
    check(header.pts > 123.4559 && header.pts < 123.4561, "timestamp");
    check(header.length == 1920 * 1080 * 3, "payload length");
    check(!headerIsCorrupt(header), "a full RGB24 picture is not corrupt");

    // Lost sync: anything that is not the magic must stop the reader rather than be
    // read as a frame, because the next bytes are then at an unknown offset.
    bytes = packed(1, 16, 16, 0.0, 16 * 16 * 3);
    bytes[2] = 'X';
    check(!parseHeader(bytes.data(), header), "a wrong magic is rejected");

    // READY (-1) and INFO (-2) carry the detection model name, not a picture.
    bytes = packed(0, -1, -1, 0.0, 9);
    check(parseHeader(bytes.data(), header) && header.width == -1, "READY");
    check(!headerIsCorrupt(header), "READY is not judged as a picture");
    bytes = packed(0, -2, -1, 0.0, 9);
    check(parseHeader(bytes.data(), header) && header.width == -2, "INFO");
    check(!headerIsCorrupt(header), "INFO is not judged as a picture");

    // length == 0 ends a generation; it is a marker, not a damaged frame.
    bytes = packed(3, 0, 0, 0.0, 0);
    check(parseHeader(bytes.data(), header) && !headerIsCorrupt(header), "end of generation");

    // A length that does not describe width*height*3 means the stream is not what it
    // claims; reading it would consume the wrong number of bytes.
    bytes = packed(1, 64, 64, 0.0, 64 * 64 * 3 - 1);
    check(parseHeader(bytes.data(), header) && headerIsCorrupt(header), "short payload is corrupt");
    bytes = packed(1, 64, -4, 0.0, 64 * 4 * 3);
    check(parseHeader(bytes.data(), header) && headerIsCorrupt(header), "negative height is corrupt");

    // Negative timestamps survive the round trip: a container can start before zero.
    bytes = packed(1, 8, 8, -0.5, 8 * 8 * 3);
    check(parseHeader(bytes.data(), header) && header.pts < 0.0, "negative timestamp");

    // --- staleness ---------------------------------------------------------
    constexpr double tolerance = 0.016;
    check(isStale({2, 10.0}, 3, 10.0, tolerance), "a frame from a replaced pass is stale");
    check(isStale({3, 9.0}, 3, 10.0, tolerance), "a frame the display passed is stale");
    check(!isStale({3, 10.0}, 3, 10.0, tolerance), "the frame we want is not stale");
    check(!isStale({3, 30.0}, 3, 10.0, tolerance), "a frame ahead is kept, not dropped");
    // The boundary belongs to the frame: at exactly -tolerance it still matches, so
    // dropping it there would discard the picture the next lookup asks for.
    check(!isStale({3, 10.0 - tolerance}, 3, 10.0, tolerance), "the lower edge is kept");

    // --- matching ----------------------------------------------------------
    // Measured arrival order from a 59.94 fps source: the engine emits in batches of
    // three and shuffles inside a batch, so the frame the display wants can sit last.
    const std::vector<Candidate> shuffled{
        {1, 1.0 / 59.94 * 2}, {1, 1.0 / 59.94 * 3}, {1, 1.0 / 59.94 * 1},
        {1, 1.0 / 59.94 * 5}, {1, 1.0 / 59.94 * 6}, {1, 1.0 / 59.94 * 4}};
    const double wanted = 1.0 / 59.94 * 4;
    const size_t found = bestMatch(shuffled.data(), shuffled.size(), wanted, 0.008);
    check(found == 5, "the match is found at the back of the queue, not only at its front");

    // Nothing within tolerance: the caller shows the original rather than a wrong frame.
    check(bestMatch(shuffled.data(), shuffled.size(), 30.0, 0.008) == shuffled.size(),
          "no match when the queue does not reach the position");
    check(bestMatch(nullptr, 0, 1.0, 0.008) == 0, "an empty queue matches nothing");

    // Two frames inside the tolerance: the closer one wins, so a 30 fps timeline does
    // not latch onto the neighbour and drift by a frame.
    const std::vector<Candidate> close{{1, 1.000}, {1, 1.010}, {1, 1.020}};
    check(bestMatch(close.data(), close.size(), 1.011, 0.020) == 1, "the closest frame wins");
    check(bestMatch(close.data(), close.size(), 1.019, 0.020) == 2, "the closest frame wins, later");

    std::cout << (failures ? "FAILED " : "OK ") << checks - failures << '/' << checks << '\n';
    return failures ? 1 : 0;
}
