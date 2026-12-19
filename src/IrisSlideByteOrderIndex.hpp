// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideByteOrderIndex.hpp
//  Iris
//
//  A remote slide's tiles in the order their bytes lie in the file (ARCHITECTURE D13,
//  ByteOrderIndex_20.2). IFE's tile offsets array is ordered by global tile index, and the encoder
//  writes tile streams in any order, so tiles that are neighbors on the slide need not be
//  neighbors in the file. The index also packs the sorted tiles into leaves when the phantom opens:
//  runs of tiles whose bytes lie next to each other, each spanning at most the bytes one request may span.
//  A fetch is planned over the sorted order itself (IrisSlideFetchPlan.hpp), so it takes parts of
//  leaves and crosses their boundaries.
//
#ifndef IrisSlideByteOrderIndex_hpp
#define IrisSlideByteOrderIndex_hpp
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "IrisFileExtension.hpp"

namespace IrisSlide {
/// A tile's position among the slide's encoded tiles in ascending file offset: rank 0 is the tile
/// whose bytes come first. Its own type, so a rank is never passed where a tile index belongs.
enum class ByteRank : std::uint32_t {};
/// A leaf's position among the slide's leaves, which lie in ascending file offset.
enum class LeafIndex : std::uint32_t {};

/// A run of ranks and the file bytes they span, from the first byte of its first tile's stream to
/// the last byte of its last: a leaf, or the span one planned fetch requests (IrisSlideFetchPlan.hpp).
struct RankSpan {
    ByteRank                first {};   ///< its first tile's rank
    ByteRank                end {};     ///< one past its last tile's rank
    Iris::File::Offset      offset = 0; ///< the file offset of its first byte
    Iris::File::Size        size = 0;   ///< its span in bytes
};

// RTM Phantom_02
/// The slide's encoded tiles sorted by file offset and packed into leaves, built once when a
/// phantom opens and immutable afterwards, so every thread reads it with no synchronization. A tile
/// IFE records as not encoded (`NULL_TILE`) has no bytes to fetch, no rank and no leaf.
class ByteOrderIndex {
public:
    /// The rank of a tile that is not encoded.
    static constexpr ByteRank NOT_ENCODED {std::numeric_limits<std::uint32_t>::max()};

    /// Sorts @p tiles, IFE's tile entries in global tile index order (entry i is tile i), by file
    /// offset, and packs them into leaves. Two entries at one offset, which IFE forbids, sort by tile
    /// index, so the same entries always give the same index. Leaves are packed from the first byte
    /// up: a tile joins the current leaf while the leaf's span stays within @p request_bytes, and
    /// starts the next leaf otherwise, so a tile longer than  request_bytes has a leaf of its own.
    ByteOrderIndex(std::span<const Iris::File::Abstraction::TileEntry> tiles, Iris::File::Size request_bytes);

    /// The number of encoded tiles: one past the greatest rank.
    [[nodiscard]] std::uint32_t encoded() const noexcept;
    /// The tile at @p rank, which is below `encoded()`.
    [[nodiscard]] Iris::TileIndex tile_at(ByteRank rank) const noexcept;
    /// The rank of @p tile, IFE's global tile index (Global Tile Indexing), which is below the
    /// entry count given at construction; `NOT_ENCODED` for a tile with no stream.
    [[nodiscard]] ByteRank rank_of(Iris::TileIndex tile) const noexcept;

    /// The number of leaves.
    [[nodiscard]] std::uint32_t leaves() const noexcept;
    /// Leaf @p at, which is below `leaves()`.
    [[nodiscard]] const RankSpan& leaf(LeafIndex at) const noexcept;
    /// The leaf holding the tile at @p rank, which is below `encoded()`.
    [[nodiscard]] LeafIndex leaf_of(ByteRank rank) const noexcept;

private:
    const std::vector<Iris::TileIndex> _by_offset;   ///< rank to tile
    const std::vector<ByteRank>  _rank;        ///< tile to rank
    const std::vector<RankSpan>  _leaves;      ///< in ascending rank and file offset
};
} // namespace IrisSlide
#endif /* IrisSlideByteOrderIndex_hpp */
