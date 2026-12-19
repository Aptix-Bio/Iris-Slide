// Copyright (c) 2026 Aptix Bio
//
// RTM Phantom_02
// ByteOrderIndex_20.2 (ARCHITECTURE D13): a phantom fetches a leaf of tiles whose bytes lie next to
// each other in one range request, so the index must give each tile's neighbors in the file and
// pack them into leaves no wider than one request. The slide is written through
// IFE's Builder in the test, its tiles appended in a shuffled order as a multithreaded encoder
// appends them, and read back through IFE's Parser, so the index is built from the entries a reader
// sees.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <numeric>
#include <random>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IFE_Builder.hpp"
#include "IrisSlideByteOrderIndex.hpp"
#include "encoder_test_support.hpp"

namespace {
constexpr std::uint32_t ACROSS = 8;                  // an 8 x 8 layer: 64 tiles
constexpr std::uint32_t TILES  = ACROSS * ACROSS;
constexpr std::uint32_t LENGTH = 256;
constexpr std::uint32_t NOT_ENCODED_TILE = 9;        // appended as NULL_TILE
constexpr std::uint32_t SEED = 20261206;
constexpr std::size_t   STREAM_BASE = 16;            // stream lengths vary so offsets are uneven
constexpr std::size_t   STREAM_SPREAD = 7;
constexpr Iris::File::BYTE FILLER = 0xA5;
/// A request of a few streams: 16 to 22 bytes each, so leaves hold three or four tiles.
constexpr Iris::File::Size REQUEST = 64;

/// The written slide, and the order its encoded tiles were appended in, which is their file order.
struct Written {
    std::filesystem::path      path;
    std::vector<std::uint32_t> append_order;
};

Written write_shuffled_slide(const std::filesystem::path& folder)
{
    using namespace Iris::File::Serialization;
    Written written {.path = folder / "shuffled.iris"};
    std::vector<std::uint32_t> order(TILES);
    std::iota(order.begin(), order.end(), 0U);
    std::shuffle(order.begin(), order.end(), std::mt19937(SEED));

    auto builder = Iris::File::Builder::create({.filepath = written.path, .tile_frames = false});
    builder.set_tile_table({.encoding = Iris::TILE_ENCODING_JPEG, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = {.width = ACROSS * LENGTH, .height = ACROSS * LENGTH,
                                       .layers = {{.xTiles = ACROSS, .yTiles = ACROSS}}},
                            .planes = {1}, .tileLength = LENGTH});
    for (const std::uint32_t tile : order) {
        if (tile == NOT_ENCODED_TILE) { builder.append_null_tile(0, tile); continue; }
        const std::vector<Iris::File::BYTE> stream(STREAM_BASE + tile % STREAM_SPREAD, FILLER);
        builder.append_tile(0, tile, stream.data(), stream.size(), 0);
        written.append_order.push_back(tile);
    }
    const Iris::File::Offset offsets_at = builder->append(TileOffsetsCreateInfo{.entries = builder.tile_offsets()});
    const Iris::File::Offset extents_at = builder->append(LayerExtentsCreateInfo{
        .entries = {{.X_TILES = ACROSS, .Y_TILES = ACROSS, .SCALE = 1.F, .Z_PLANES = 1}}});
    const Iris::File::Offset table = builder->append(TileTableCreateInfo{
        .ENCODING = Iris::File::constants::TileEncodings::TILE_ENCODING_JPEG,
        .FORMAT = Iris::File::constants::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = offsets_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = ACROSS * LENGTH, .Y_EXTENT = ACROSS * LENGTH, .TILE_LENGTH = LENGTH});
    builder.finalize({.tileTable = table, .metadata = builder->append(MetadataCreateInfo{})});
    return written;
}

/// The slide's tile entries as IFE's Parser reads them, in global tile index order.
std::vector<Iris::File::Abstraction::TileEntry> read_entries(const std::filesystem::path& path)
{
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = path}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    REQUIRE(file->tileTable.layers.size() == 1);
    return file->tileTable.layers[0];
}

} // namespace

TEST_CASE("On a slide written in a shuffled tile order, each tile's neighbors in the byte-order index are its neighbors in the file",
          "[Phantom_02]")
{
    const encoder_test::ScratchFolder folder("byte_order");
    const Written written = write_shuffled_slide(folder.path);
    const auto entries = read_entries(written.path);
    REQUIRE(entries.size() == TILES);

    const IrisSlide::ByteOrderIndex index(entries, REQUEST);
    REQUIRE(index.encoded() == written.append_order.size());

    // The Builder appends one stream after another, so the append order is the file order, and
    // the index must give it back rank by rank.
    std::vector<std::uint32_t> by_rank;
    for (std::uint32_t rank = 0; rank < index.encoded(); ++rank)
        by_rank.push_back(index.tile_at(IrisSlide::ByteRank{rank}));
    CHECK(by_rank == written.append_order);

    // Adjacent ranks are adjacent streams: each ends where the next begins, with no stream between.
    std::size_t apart = 0;
    for (std::uint32_t rank = 0; rank + 1 < index.encoded(); ++rank) {
        const auto& here = entries[index.tile_at(IrisSlide::ByteRank{rank})];
        const auto& next = entries[index.tile_at(IrisSlide::ByteRank{rank + 1})];
        apart += here.offset + here.size != next.offset;
    }
    CHECK(apart == 0);

    // Rank and tile are inverse maps.
    std::size_t mismatched = 0;
    for (std::uint32_t rank = 0; rank < index.encoded(); ++rank)
        mismatched += index.rank_of(index.tile_at(IrisSlide::ByteRank{rank})) != IrisSlide::ByteRank{rank};
    CHECK(mismatched == 0);
}

TEST_CASE("A tile IFE records as not encoded has no rank in the byte-order index", "[Phantom_02]")
{
    const encoder_test::ScratchFolder folder("byte_order_null");
    const Written written = write_shuffled_slide(folder.path);
    const auto entries = read_entries(written.path);
    REQUIRE(entries[NOT_ENCODED_TILE].offset == Iris::File::constants::NULL_TILE);

    const IrisSlide::ByteOrderIndex index(entries, REQUEST);
    CHECK(index.rank_of(NOT_ENCODED_TILE) == IrisSlide::ByteOrderIndex::NOT_ENCODED);
    CHECK(index.encoded() == TILES - 1);
}

TEST_CASE("Two entries at one offset rank by tile index, so the same entries always give the same index",
          "[Phantom_02]")
{
    // Built directly: IFE's Builder never writes two tiles at one offset, and its validator refuses it.
    const std::vector<Iris::File::Abstraction::TileEntry> entries {
        {.offset = 300, .size = 4}, {.offset = 100, .size = 4}, {.offset = 100, .size = 4}, {.offset = 200, .size = 4}};
    const IrisSlide::ByteOrderIndex index(entries, REQUEST);
    REQUIRE(index.encoded() == entries.size());
    CHECK(index.tile_at(IrisSlide::ByteRank{0}) == 1);
    CHECK(index.tile_at(IrisSlide::ByteRank{1}) == 2);
    CHECK(index.tile_at(IrisSlide::ByteRank{2}) == 3);
    CHECK(index.tile_at(IrisSlide::ByteRank{3}) == 0);
}

TEST_CASE("Leaves are packed at open: tiles next to each other in the file share a leaf while its span stays within the request",
          "[Phantom_02]")
{
    const encoder_test::ScratchFolder folder("byte_order_leaves");
    const Written written = write_shuffled_slide(folder.path);
    const auto entries = read_entries(written.path);
    const IrisSlide::ByteOrderIndex index(entries, REQUEST);
    REQUIRE(index.leaves() > 0);

    const auto entry_at = [&entries, &index](std::uint32_t rank) -> const Iris::File::Abstraction::TileEntry& {
        return entries[index.tile_at(IrisSlide::ByteRank{rank})];
    };
    std::uint32_t next_rank = 0;
    std::size_t too_wide = 0, not_full = 0, wrong_span = 0, wrong_holder = 0;
    for (std::uint32_t at = 0; at < index.leaves(); ++at) {
        const IrisSlide::RankSpan& leaf = index.leaf(IrisSlide::LeafIndex{at});
        const auto first = static_cast<std::uint32_t>(leaf.first);
        const auto end   = static_cast<std::uint32_t>(leaf.end);
        REQUIRE(first == next_rank);   // the leaves partition the ranks, in order
        REQUIRE(end > first);
        next_rank = end;

        const auto& head = entry_at(first);
        const auto& tail = entry_at(end - 1);
        wrong_span += leaf.offset != head.offset || leaf.size != tail.offset + tail.size - head.offset;
        too_wide += leaf.size > REQUEST && end - first > 1;   // only a lone tile may exceed the request
        if (end < index.encoded()) {                          // the next tile would not have fitted
            const auto& after = entry_at(end);
            not_full += after.offset + after.size - leaf.offset <= REQUEST;
        }
        for (std::uint32_t rank = first; rank < end; ++rank)
            wrong_holder += index.leaf_of(IrisSlide::ByteRank{rank}) != IrisSlide::LeafIndex{at};
    }
    CHECK(next_rank == index.encoded());
    CHECK(wrong_span == 0);
    CHECK(too_wide == 0);
    CHECK(not_full == 0);
    CHECK(wrong_holder == 0);
    CHECK(index.leaves() < index.encoded());   // the request holds more than one of these streams
}

TEST_CASE("A tile longer than the request is a leaf of its own, and the leaves either side of it are unaffected",
          "[Phantom_02]")
{
    // Built directly: four streams back to back, the second longer than the request.
    const std::vector<Iris::File::Abstraction::TileEntry> entries {
        {.offset = 100, .size = 20}, {.offset = 120, .size = 100}, {.offset = 220, .size = 20}, {.offset = 240, .size = 20}};
    const IrisSlide::ByteOrderIndex index(entries, REQUEST);
    REQUIRE(index.leaves() == 3);
    CHECK(index.leaf(IrisSlide::LeafIndex{0}).size == 20);
    CHECK(index.leaf(IrisSlide::LeafIndex{1}).offset == 120);
    CHECK(index.leaf(IrisSlide::LeafIndex{1}).size == 100);
    CHECK(index.leaf(IrisSlide::LeafIndex{2}).offset == 220);
    CHECK(index.leaf(IrisSlide::LeafIndex{2}).size == 40);
}
