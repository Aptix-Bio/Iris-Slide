# Copyright (c) 2026 Aptix Bio
#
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
# Where more than one file is allowed, the comment above the entry gives the reason one translation unit cannot hold it.
set(confined
    "ONNX and protobuf~#include *[<\"](onnx/|google/protobuf)~src/IrisSlideModelGraph.cpp"
    # tests/onnx_test_support.cpp: the tests' one unit that reads models through ONNX Runtime, to check the graphs the
    # library writes with the runtime itself, apart from src/IrisSlideOnnx.cpp, which only runs the slide's model.
    "ONNX Runtime~#include *[<\"]onnxruntime~src/IrisSlideOnnx.cpp,tests/onnx_test_support.cpp"
    # tests/aom_support.hpp: av1_decode_test.cpp and tile_read_test.cpp each describe the foreign streams they refuse
    # in libaom's own enumerations (aom_img_fmt_t, the matrix and the range), which are the header's interface, so the
    # header holding the libaom calls is shared, as it is included into both test units.
    "AOM~#include *[<\"]aom/~src/IrisSlideAv1Tiles.cpp,tests/aom_support.hpp"
    # tests/dav1d_support.hpp: av1_tiles_test.cpp, av1_decode_test.cpp and decode_goldens_test.cpp each check what dav1d
    # reports of a stream (its Dav1dSequenceHeader, frame type and pixel layout) field by field, so the decoded plane
    # the header returns is dav1d's types. tests/av1_tiles_test.cpp: it names dav1d's enumerations itself
    # (DAV1D_FRAME_TYPE_KEY, DAV1D_MC_BT601, DAV1D_PIXEL_LAYOUT_I420), the values its checks compare against.
    "dav1d~#include *[<\"]dav1d/~src/IrisSlideAv1Decode.cpp,tests/dav1d_support.hpp,tests/av1_tiles_test.cpp"
    "libyuv~#include *[<\"]libyuv~src/IrisSlideAv1Tiles.cpp"
    # tests/openjpeg_frames_test.cpp and tests/htj2k_openjpeg_test.cpp each write their codestreams with OpenJPEG's
    # encoder (opj_create_compress), which src/IrisSlideOpenJpeg.cpp, a decoder, does not reach.
    "OpenJPEG~#include *[<\"](openjpeg|opj_)~src/IrisSlideOpenJpeg.cpp,tests/openjpeg_frames_test.cpp,tests/htj2k_openjpeg_test.cpp"
    # tests/local_slides_test.cpp: it reads a real instance's attributes and frames through libdicom (dcm_dataset_get,
    # dcm_filehandle_read_frame) to compare with what the encoder's source reads of the same instance.
    "libdicom~#include *[<\"](dicom\\.h|dicom/)~src/IrisSlideDicomSeries.cpp,tests/local_slides_test.cpp"
    # tests/jpeg_frames_test.cpp: it writes its 8- and 12-bit JPEG frames with libjpeg-turbo's encoder (tj3Compress12),
    # which src/IrisSlideJpegFrames.cpp, a decoder, does not reach.
    "libjpeg-turbo~#include *[<\"](turbojpeg|jpeglib|jerror|jconfig|jmorecfg)~src/IrisSlideJpegFrames.cpp,tests/jpeg_frames_test.cpp"
    "libavif~#include *[<\"]avif/~src/IrisSlideContext.cpp"
    "libpng~#include *[<\"]png\\.h~src/IrisSlideContext.cpp"
    # Iris-HTJ2K: src/IrisSlideSource.cpp decodes HTJ2K source frames on the CPU through IrisHtj2k.hpp. RTM Decode_16,
    # Decode_17: src/video-ext/IrisSlideVideoHtj2k.hpp is the adapter on which Iris-HTJ2K's GPU stages record, so its
    # interface is Iris-HTJ2K's device types (BufferDesc, Memory, PipelineDesc, Dispatch), and the frames' decode reaches
    # the stages through it, its own interface carrying Iris-Slide's plain types (ArenaFrame, ArenaPiece). Each test checks one of them against the library itself:
    # tests/video_htj2k_test.cpp the GPU stages on the adapter, tests/htj2k_openjpeg_test.cpp the CPU decode against
    # OpenJPEG.
    "Iris-HTJ2K~#include *[<\"]IrisHtj2k~src/IrisSlideSource.cpp,src/video-ext/IrisSlideVideoHtj2k.hpp,tests/video_htj2k_test.cpp,tests/htj2k_openjpeg_test.cpp"
    # Vulkan: its headers alone, loaded at run time (VK_NO_PROTOTYPES), so no Vulkan library is linked. The library's
    # Vulkan code reaches them through volk and vk-bootstrap (src/video-ext/, ARCHITECTURE D49) alone.
    "Vulkan~#include *[<\"]vulkan/~"
    # RTM Build_13 (VulkanBasePinned_48.9, ARCHITECTURE D49): the open build's Vulkan base, vk-bootstrap with volk and
    # VMA, is reached from src/video-ext/ alone; its interface carries Iris-Slide's plain types. The device's private
    # header holds the base's objects (IrisSlideVideoDevicePriv.hpp), which the device includes, and the conversion's
    # header below, through which every other unit that records Vulkan work reaches them.
    "vk-bootstrap~#include *[<\"]VkBootstrap~src/video-ext/IrisSlideVideoDevicePriv.hpp"
    "volk~#include *[<\"]volk\\.h~src/video-ext/IrisSlideVideoDevicePriv.hpp"
    "VMA~#include *[<\"]vk_mem_alloc~src/video-ext/IrisSlideVideoDevicePriv.hpp"
    "the open build's Vulkan base~#include *[<\"]video-ext/IrisSlideVideoDevicePriv~src/video-ext/IrisSlideVideoDevice.cpp,src/video-ext/IrisSlideVideoNv12.hpp,src/video-ext/IrisSlideVideoFrames.hpp,src/video-ext/IrisSlideVideoHtj2k.hpp"
    # RTM Decode_17: the frames' decode on the device, which brings the base's objects with it as the conversion's header
    # does: its own unit, and the tile encoder whose thread runs it between its tiles.
    "the device's frame decode~#include *[<\"]video-ext/IrisSlideVideoFrames~src/video-ext/IrisSlideVideoFrames.cpp,src/video-ext/IrisSlideVideoAv1Tiles.cpp"
    # RTM Decode_16: the adapter of Iris-HTJ2K's ComputeDevice, which brings the base's objects with it: the frames' decode,
    # which records each batch on it, and the test that holds each stage on it to its CPU kernel, on a device made for
    # compute alone, which has no video encoder and so no frames' decode to drive it.
    "the adapter of Iris-HTJ2K's stages~#include *[<\"]video-ext/IrisSlideVideoHtj2k~src/video-ext/IrisSlideVideoFrames.cpp,tests/video_htj2k_test.cpp"
    # The RGB to NV12 conversion's pipeline (ZeroCopyTiles_48.13), which brings the base's objects with it: its own unit,
    # the tile encoder that records it, and the test that holds it to the CPU's 4:2:0 on a device made for compute alone.
    # One unit cannot hold them: that test must record the conversion on a device that has no video encoder, without the
    # encoder's session, so the conversion is a unit of its own; and its test records commands on the device's objects,
    # which only the private header defines. The libraries' types stop at src/video-ext/: the encoder reaches the tier
    # through IrisSlideVideoAv1Tiles.hpp, whose interface carries Iris-Slide's plain types (ARCHITECTURE D49).
    "the GPU's NV12 conversion~#include *[<\"]video-ext/IrisSlideVideoNv12~src/video-ext/IrisSlideVideoNv12.cpp,src/video-ext/IrisSlideVideoAv1Tiles.cpp,tests/video_nv12_test.cpp")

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
