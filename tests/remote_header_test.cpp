// Copyright (c) 2026 Aptix Bio
//
// RTM Phantom_01
// RemoteHeaderSelfContained_42.8: the remote slides' public header compiles first in a translation unit,
// before any other header, so a consumer includes it alone. At 09c9d79 it named IFE's Iris::File::Size and
// Offset without including their header, and a consumer had to include IFE's first. This file includes it
// first: an include it loses again stops the test build on every cell.
#include "IrisSlideRemote.hpp"

#include <type_traits>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("The remote slides' header compiles first in a translation unit, its sizes the library's own", "[Phantom_01]") {
    static_assert(std::is_same_v<decltype(IrisSlide::ByteRange::size), IrisSlide::Size>);
    static_assert(std::is_same_v<decltype(IrisSlide::RemoteSlideDesc::capacity), IrisSlide::Size>);
    const IrisSlide::RemoteSlideDesc desc{};
    CHECK(desc.capacity == 0);  // 0 keeps as many tiles as the file holds
    CHECK_FALSE(desc.keep_retrieved_tile_indices);
}
