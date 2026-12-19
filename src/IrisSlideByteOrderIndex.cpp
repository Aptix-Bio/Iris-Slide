// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideByteOrderIndex.cpp
//  Iris
//
//  A remote slide's tiles sorted by file offset (ByteOrderIndex_20.2, ARCHITECTURE D13).
//
#include "IrisSlideByteOrderIndex.hpp"

#include <algorithm>

namespace IrisSlide {
namespace {
// RTM Phantom_02
/// The encoded tiles in ascending file offset. Collected in tile index order and sorted stably, so
/// two entries at one offset keep their tile index order and the result depends on the entries
/// alone.
std::vector<Iris::TileIndex> sorted_by_offset(std::span<const Iris::File::Abstraction::TileEntry> tiles)
{
    std::vector<Iris::TileIndex> order;
    order.reserve(tiles.size());
    for (std::uint32_t tile = 0; tile < tiles.size(); ++tile)
        if (tiles[tile].offset != Iris::File::constants::NULL_TILE) order.push_back(tile);
    std::ranges::stable_sort(order, {}, [tiles](Iris::TileIndex tile) { return tiles[tile].offset; });
    return order;
}

// RTM Phantom_02
/// The sorted tiles packed into leaves from the first byte up: a tile joins the current leaf while
/// the span from the leaf's first byte to the tile's last stays within @p request_bytes, and opens
/// the next leaf otherwise. Packed once, in one pass, so every leaf is as full as the request's bytes allow
/// given where the one before it ended.
std::vector<RankSpan> leaves_of(const std::vector<Iris::TileIndex>& by_offset,
                            std::span<const Iris::File::Abstraction::TileEntry> tiles, Iris::File::Size request_bytes)
{
    std::vector<RankSpan> leaves;
    for (std::uint32_t at = 0; at < by_offset.size(); ++at) {
        const auto& entry = tiles[by_offset[at]];
        const Iris::File::Offset last = entry.offset + entry.size;
        if (!leaves.empty() && last - leaves.back().offset <= request_bytes) {
            leaves.back().end  = ByteRank{at + 1};
            leaves.back().size = last - leaves.back().offset;
            continue;
        }
        leaves.push_back({.first = ByteRank{at}, .end = ByteRank{at + 1}, .offset = entry.offset, .size = entry.size});
    }
    return leaves;
}

std::vector<ByteRank> ranks_of(const std::vector<Iris::TileIndex>& by_offset, std::size_t tiles)
{
    std::vector<ByteRank> rank(tiles, ByteOrderIndex::NOT_ENCODED);
    for (std::uint32_t at = 0; at < by_offset.size(); ++at)
        rank[by_offset[at]] = ByteRank{at};
    return rank;
}
} // namespace

ByteOrderIndex::ByteOrderIndex(std::span<const Iris::File::Abstraction::TileEntry> tiles, Iris::File::Size request_bytes)
    : _by_offset(sorted_by_offset(tiles)), _rank(ranks_of(_by_offset, tiles.size())),
      _leaves(leaves_of(_by_offset, tiles, request_bytes))
{
}

std::uint32_t ByteOrderIndex::encoded() const noexcept { return static_cast<std::uint32_t>(_by_offset.size()); }

Iris::TileIndex ByteOrderIndex::tile_at(ByteRank rank) const noexcept
{
    return _by_offset[static_cast<std::uint32_t>(rank)];
}

ByteRank ByteOrderIndex::rank_of(Iris::TileIndex tile) const noexcept
{
    return _rank[tile];
}

std::uint32_t ByteOrderIndex::leaves() const noexcept { return static_cast<std::uint32_t>(_leaves.size()); }

const RankSpan& ByteOrderIndex::leaf(LeafIndex at) const noexcept { return _leaves[static_cast<std::uint32_t>(at)]; }

LeafIndex ByteOrderIndex::leaf_of(ByteRank rank) const noexcept
{
    // The leaves partition the ranks in order, so the holder is the last leaf starting at or before it.
    const auto after = std::ranges::upper_bound(_leaves, rank, {}, &RankSpan::first);
    return LeafIndex{static_cast<std::uint32_t>(after - _leaves.begin()) - 1};
}
} // namespace IrisSlide
