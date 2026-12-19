// Copyright (c) 2025 Iris Developers, 2026 Aptix Bio
//
//
//  IrisSlidePriv.hpp
//  Iris
//
//  Created by Ryan Landvater on 1/9/24.
//

#ifndef IrisSlidePriv_h
#define IrisSlidePriv_h
#ifndef IRIS_SLIDE_MAJOR_VERSION
#define IRIS_SLIDE_MAJOR_VERSION 2025
#endif
#ifndef IRIS_SLIDE_MINOR_VERSION
#define IRIS_SLIDE_MINOR_VERSION 3
#endif
#ifndef IRIS_SLIDE_BUILD_NUMBER
#define IRIS_SLIDE_BUILD_NUMBER  2
#endif
#include <iostream>
#include <assert.h>
#include "IrisCore.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncode.hpp"   // Quality and Subsampling, which a tile's compression takes
#include "IrisSlideTiles.hpp"
#include "IrisSlideRemote.hpp"
#include "IrisBuffer.hpp"
#include "IrisQueue.hpp"
#include "IrisAsync.hpp"
#include "IrisFileExtension.hpp"
#include "IrisSlidePrivTypes.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideContext.hpp"
#include "IrisSlideCipher.hpp"
#include "IrisSlide.hpp"

#include <cstdint>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
namespace IrisSlide {
// RTM Phantom_11
/// @p source as every message names it: up to its first `?` or `#`, and without a URL's `user:password@`, since
/// a URL's query or fragment may carry a signed URL's token or a case identifier and its userinfo a credential, and a caller shows these messages (decided 2026-12-10). Here, beside the
/// library's other private helpers, so the Python binding's own refusals name a source the same way.
inline std::string shown_source(std::string_view source)
{
    // A URL's userinfo (user:password@ before the host) is dropped too, since it carries a credential.
    const std::string_view kept = source.substr(0, source.find_first_of("?#"));
    constexpr std::string_view SCHEME_SEPARATOR = "://";
    const std::size_t scheme = kept.find(SCHEME_SEPARATOR);
    if (scheme == std::string_view::npos) return std::string(kept);
    const std::size_t host = scheme + SCHEME_SEPARATOR.size();
    const std::size_t authority_end = std::min(kept.find('/', host), kept.size());
    const std::size_t at = kept.substr(host, authority_end - host).rfind('@');
    if (at == std::string_view::npos) return std::string(kept);
    return std::string(kept.substr(0, host)) + std::string(kept.substr(host + at + 1));
}

// RTM Phantom_10
/// The global index of @p layer's first tile in @p extent: IFE's global tile indexing numbers every tile of a
/// layer before the next layer's. @p layer is at most the extent's layer count.
inline std::uint64_t first_global_tile (const Iris::Extent& extent, std::uint32_t layer) noexcept
{
    std::uint64_t first = 0;
    for (std::uint32_t before = 0; before < layer; ++before)
        first += std::uint64_t {extent.layers[before].xTiles} * extent.layers[before].yTiles;
    return first;
}

// RTM Api_06
/// Every failure the codec reports: its own domain and code, the message
/// naming the offending value, and the caller's file and line (an Iris::Location).
inline Iris::Result codec_failure (SlideError code, std::string message,
                                   Iris::Location where = Iris::Location::here()) noexcept
{
    return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, code, std::move(message), where);
}
// RTM Decode_13
/// @p encoding as a refusal names it: IFE's name for the four values Iris-Slide knows (undefined,
/// the licensed codec's, JPEG and AV1), and "tile encoding <value>" for every other value, each an
/// encoding Iris-Slide does not read (no file stores a GPU block encoding, decided 2026-11-28,
/// ARCHITECTURE D11), so a refusal names what the tile table declared, whatever the pinned
/// specification calls it.
inline std::string tile_encoding_name (Encoding encoding)
{
    switch (encoding) {
        case TILE_ENCODING_UNDEFINED:
        case TILE_ENCODING_IRIS:
        case TILE_ENCODING_JPEG:
        case TILE_ENCODING_AV1:
            return std::string(Iris::File::constants::member_name(static_cast<Iris::File::constants::TileEncodings>(encoding)));
    }
    // A value Iris::Encoding does not declare, 4 and 5 among them (undefined, as IFE defines every
    // value its tile_encodings does not list), is named by its value.
    return "tile encoding " + std::to_string(static_cast<int>(encoding));
}
/// The refusal of a tile in an encoding Iris-Slide does not read: @p refusal names who refused
/// ("decompress_tile refused"), and the message goes on to name the encoding's value.
inline std::string unread_encoding_refused (const std::string& refusal, Encoding encoding)
{
    return refusal + " " + tile_encoding_name(encoding) +
        ", an encoding Iris-Slide does not read or write (it reads and writes JPEG and AV1 tiles)";
}
// RTM Api_06
/// A failed Result from a library Iris-Slide calls (IFE), thrown inside Iris-Slide, carrying the
/// domain, code, message and place of the original, so a boundary that returns a Result returns
/// IFE's FileError as it came (ARCHITECTURE D12, decided 2026-11-26): `read_tile` and
/// `get_tile_read_info` do (D29); open and the image reads return a Slide or a Buffer until
/// CreateForm_12.2 and ReadsReturnResult_12.3, and BoundaryHelper_12.1's one helper will return it. Derived from
/// std::runtime_error so the message is copied without allocating, as an exception's must be,
/// and so a boundary that returns no Result still reads it through what().
class ResultFailure : public std::runtime_error {
public:
    explicit ResultFailure (const Iris::Result& result) :
        std::runtime_error(result.message), _domain(result.domain), _code(result.code), _where(result.where) {}

    [[nodiscard]] Iris::Result result () const noexcept
    {
        Iris::Result failed;   // a default Result is a failure
        failed.domain  = _domain;
        failed.code    = _code;
        failed.message = what();
        failed.where   = _where;
        return failed;
    }

private:
    Iris::Domain         _domain;
    std::uint32_t        _code;
    Iris::Location       _where;
};
/// IFE's read calls return a Result and never throw (IFE R-8, D30). Inside this library a failure
/// is thrown on as a ResultFailure, and the public function's boundary returns it.
inline void throw_if_failed (const Iris::Result& result)
{
    if (result.failed()) throw ResultFailure(result);
}
} // END IRIS SLIDE NAMESPACE

#endif /* IrisSlidePriv_h */
