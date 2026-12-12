# RTM Build_10 (OneUnitAbi_45.33): each external library Iris-Slide links is reached from as few translation units as
# can reach it, one where one will do, so its headers, its ABI and the build settings they depend on meet Iris-Slide's
# code in one place (decided 2026-12-12 by the maintainer: a minimal external and ABI surface). Protobuf's generated
# messages showed why: under ThreadSanitizer its headers add a member to every message, so code compiled one way and
# a library compiled the other disagreed on each message's size, and only the translation units that include those
# headers can meet that. This check fails naming any file outside a library's allowed files that includes its headers.
#
# Needs: SOURCE (the repository's root), from tests/CMakeLists.txt.
# The project's floor: without it CMake 3.28 runs a script under its old policies, where IN_LIST is no operator
# (CMP0057).
cmake_minimum_required(VERSION 3.27)
if(NOT DEFINED SOURCE)
    message(FATAL_ERROR "check_external_units.cmake needs SOURCE")
endif()

# Each library, its fields separated by ~ (its regular expression uses |): a name, the regular expression its #include
# lines match, and the files allowed to include it, relative to SOURCE, separated by commas. A library absent here is
# outside the rule: Highway is header-only SIMD with no binary ABI of its own, and each Iris::SIMD kernel file uses it.
set(confined
    "ONNX and protobuf~#include *[<\"](onnx/|google/protobuf)~src/IrisSlideModelGraph.cpp"
    "ONNX Runtime~#include *[<\"]onnxruntime~src/IrisSlideOnnx.cpp,tests/onnx_test_support.cpp"
    "AOM~#include *[<\"]aom/~src/IrisSlideAv1Tiles.cpp,tests/aom_support.hpp"
    "dav1d~#include *[<\"]dav1d/~src/IrisSlideAv1Decode.cpp,tests/dav1d_support.hpp,tests/av1_tiles_test.cpp"
    "libyuv~#include *[<\"]libyuv~src/IrisSlideAv1Tiles.cpp"
    "OpenJPEG~#include *[<\"](openjpeg|opj_)~src/IrisSlideOpenJpeg.cpp,tests/openjpeg_frames_test.cpp,tests/htj2k_openjpeg_test.cpp"
    "libdicom~#include *[<\"](dicom\\.h|dicom/)~src/IrisSlideDicomSeries.cpp,tests/local_slides_test.cpp"
    "libjpeg-turbo~#include *[<\"](turbojpeg|jpeglib|jerror|jconfig|jmorecfg)~src/IrisSlideJpegFrames.cpp,tests/jpeg_frames_test.cpp"
    "libavif~#include *[<\"]avif/~src/IrisSlideContext.cpp"
    "libpng~#include *[<\"]png\\.h~src/IrisSlideContext.cpp")

file(GLOB_RECURSE sources RELATIVE "${SOURCE}"
     "${SOURCE}/src/*.cpp" "${SOURCE}/src/*.hpp" "${SOURCE}/src/*.h" "${SOURCE}/src/*.mm"
     "${SOURCE}/include/*.hpp" "${SOURCE}/include/*.h"
     "${SOURCE}/python/*.cpp" "${SOURCE}/python/*.hpp"
     "${SOURCE}/tests/*.cpp" "${SOURCE}/tests/*.hpp")

set(stray "")
foreach(entry IN LISTS confined)
    string(REPLACE "~" ";" parts "${entry}")
    list(GET parts 0 library)
    list(GET parts 1 pattern)
    list(GET parts 2 allowed)
    string(REPLACE "," ";" allowed "${allowed}")
    foreach(file IN LISTS sources)
        file(STRINGS "${SOURCE}/${file}" includes REGEX "${pattern}")
        if(includes AND NOT file IN_LIST allowed)
            list(JOIN allowed ", " allowed_shown)
            list(APPEND stray "${file} includes ${library}'s headers (allowed: ${allowed_shown})")
        endif()
    endforeach()
endforeach()

list(LENGTH stray stray_count)
if(stray_count GREATER 0)
    list(JOIN stray "\n  " shown)
    message(FATAL_ERROR "${stray_count} file(s) reach an external library outside the translation units allowed it:\n  ${shown}")
endif()
message(STATUS "every confined library is reached only from its allowed files")
