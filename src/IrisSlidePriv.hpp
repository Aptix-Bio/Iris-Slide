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
#include "IrisSlideTiles.hpp"
#include "IrisBuffer.hpp"
#include "IrisQueue.hpp"
#include "IrisAsync.hpp"
#include "IrisFileExtension.hpp"
#include "IrisSlidePrivTypes.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideBlockDecode.hpp"
#include "IrisSlideContext.hpp"
#include "IrisSlide.hpp"

#include <cstdint>
#include <source_location>
#include <stdexcept>
#include <string>
#include <utility>
namespace IrisSlide {
/// Every failure the codec reports: its own domain and code, the message
/// naming the offending value, and the caller's location.
inline Iris::Result codec_failure (SlideError code, std::string message,
                                   std::source_location where = std::source_location::current()) noexcept
{
    return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, code, std::move(message), where);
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
    std::source_location _where;
};
/// IFE's read calls return a Result and never throw (IFE R-8, D30). Inside this library a failure
/// is thrown on as a ResultFailure, and the public function's boundary returns it.
inline void throw_if_failed (const Iris::Result& result)
{
    if (result.failed()) throw ResultFailure(result);
}
} // END IRIS SLIDE NAMESPACE

#endif /* IrisSlidePriv_h */
