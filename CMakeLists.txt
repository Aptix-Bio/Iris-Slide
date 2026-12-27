# 2025 Copyright Ryan Landvater
# Created 3/3/2025

cmake_minimum_required(VERSION 3.27)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(IRIS_BUILD_SHARED "Build IrisSlide Shared Library" ON)
option(IRIS_BUILD_STATIC "Build IrisSlide Static Library" ON)
option(IRIS_BUILD_ENCODER "Build the IrisSlide Encoder executable" ON)
option(IRIS_BUILD_PYTHON "Build IrisSlide Python modules" OFF)
option(IRIS_SYSTEM_DEPENDENCIES "Find the third-party libraries installed on the system instead of through vcpkg" OFF)
option(IRIS_SLIDE_BUILD_TESTS "Build the Catch2 tests in tests/ (vcpkg.json's tests feature)" OFF)
# RTM Api_08, Encode_24 (ReadTileCorrected_37.3, ModelValidation_32.12): ONNX Runtime runs a slide's model:
# read_tile corrects each tile with the slide's cipher by default, and the encoder checks a trained
# model before it embeds it when a caller asks (EncoderCipher::validate). On by default where
# Iris-Slide is the project built (decided 2026-12-06), so the open Iris-Slide applies a slide's cipher
# with open tools; off where a parent project builds it, such as one that runs a slide's model itself
# or the WASM module (javascript/), which may turn it on. Off on Intel macOS too, the one 64-bit
# target ONNX Runtime's package holds no library for (ports/onnxruntime).
# Before project() the host's processor is not yet set, so the platform is asked for here.
cmake_host_system_information(RESULT iris_slide_host_platform QUERY OS_PLATFORM)
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR
    AND NOT (CMAKE_HOST_APPLE AND iris_slide_host_platform STREQUAL "x86_64" AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64"))
    set(iris_slide_onnx_default ON)
else()
    set(iris_slide_onnx_default OFF)
endif()
option(IRIS_SLIDE_ONNX_RUNTIME "Run a slide's model through ONNX Runtime: read_tile's cipher and the encoder's check (vcpkg.json's onnxruntime feature)" ${iris_slide_onnx_default})
# RTM Testing_01 (TestsCapped_45.30): the most any test runs, in seconds. A test that hangs fails by this timeout
# instead of holding a run for ctest's default of 1,500 seconds; iris_slide_cap_tests gives every test of a folder
# this TIMEOUT, and tests/check_test_timeouts.cmake checks it. 180 by default, since an encode is held to 3 minutes a
# slide (decided 2026-12-12 by the maintainer); a sanitizer's tree, whose tests run many times slower, sets it higher.
set(IRIS_SLIDE_TEST_TIMEOUT 180 CACHE STRING "The most any test runs, in seconds (a sanitizer's tree sets it higher)")
function(iris_slide_cap_tests)
    get_property(tests DIRECTORY PROPERTY TESTS)
    if(tests)
        set_tests_properties(${tests} PROPERTIES TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
    endif()
endfunction()
# RTM Build_12, Encode_29 (DeviceHooks_45.4, ARCHITECTURE D42 amended 2026-12-11): one setting names a parent build's
# device, IRIS_SLIDE_DEVICE_CMAKE, a CMake file of the parent's that defines the library of the device hooks
# (src/IrisSlideDeviceHooks.hpp) and names it in IRIS_SLIDE_DEVICE_HOOKS_LIBRARY; it is included once the encoder's
# targets are made, and the encoder then trains, infers and holds its tiles through those hooks (IRIS_CORE_DEVICE_ACTIVE,
# derived from it). The parent brings its library's own dependencies. Without one, the encoder's model infers through
# ONNX Runtime and its tiles are made on the CPU.
set(IRIS_SLIDE_DEVICE_CMAKE "" CACHE FILEPATH "A parent build's CMake file defining the library of its device hooks")
set(IRIS_CORE_DEVICE_ACTIVE OFF)
if (IRIS_SLIDE_DEVICE_CMAKE AND IRIS_BUILD_ENCODER)
    set(IRIS_CORE_DEVICE_ACTIVE ON)
endif()

# VcpkgCaching_2 (RTM Build_01, Build_05): every dependency, first-party and third-party, comes
# from vcpkg.json through cmake/toolchains/vcpkg.cmake, prebuilt from vcpkg's binary cache,
# unless another toolchain is named or IRIS_SYSTEM_DEPENDENCIES is on. Nothing is fetched at
# configure. The manifest's features follow the options, and are read when project() loads the
# toolchain, so they are set before it.
if (NOT DEFINED CMAKE_TOOLCHAIN_FILE AND NOT IRIS_SYSTEM_DEPENDENCIES)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/vcpkg.cmake")
endif()
set(VCPKG_MANIFEST_FEATURES library)
if (IRIS_BUILD_ENCODER)
    list(APPEND VCPKG_MANIFEST_FEATURES encoder)
endif()
if (IRIS_BUILD_PYTHON)
    list(APPEND VCPKG_MANIFEST_FEATURES python)
endif()
if (IRIS_SLIDE_BUILD_TESTS)
    list(APPEND VCPKG_MANIFEST_FEATURES tests)
endif()
if (IRIS_SLIDE_ONNX_RUNTIME)
    list(APPEND VCPKG_MANIFEST_FEATURES onnxruntime)
endif()
# RTM Build_13 (VulkanBasePinned_48.9, ARCHITECTURE D49): the open build's AV1 encode through Vulkan video, in
# src/video-ext/ on a device vk-bootstrap makes (vcpkg.json's open-gpu feature), on by default; left out where a parent
# build's device is named (cmake/OpenGpu.cmake).
option(IRIS_SLIDE_OPEN_GPU "The open build's AV1 encode through Vulkan video (src/video-ext/, vcpkg.json's open-gpu feature)" ON)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/OpenGpu.cmake)
iris_slide_video_ext(IRIS_SLIDE_VIDEO_EXT)
if (IRIS_SLIDE_VIDEO_EXT)
    list(APPEND VCPKG_MANIFEST_FEATURES open-gpu)
endif()
# RTM Decode_15, Decode_16, Decode_17: Iris-HTJ2K, from its port (ports/iris-htj2k), decodes HTJ2K source frames on the
# CPU, OpenJPEG decoding any frame it refuses and every JPEG 2000 frame. Its GPU stages are built where the video extension
# is (src/video-ext/IrisSlideVideoFrames.cpp runs them on the vulkan tier's device, OpenGpuVulkan_48.8, ARCHITECTURE D49),
# where IRIS_SLIDE_GPU_TESTS's tests hold them to their CPU kernels (tests/video_htj2k_test.cpp, ByovTestDevice_48.16),
# and where a parent build's device runs them (IRIS_SLIDE_DEVICE_CMAKE).
option(IRIS_SLIDE_USE_IRIS_HTJ2K "Decode HTJ2K source frames with Iris-HTJ2K (vcpkg.json's iris-htj2k feature)" OFF)
option(IRIS_SLIDE_GPU_TESTS "With the video extension: the tests that need a Vulkan driver, among them Iris-HTJ2K's GPU stages held to their CPU kernels" ON)
if (IRIS_BUILD_ENCODER AND IRIS_SLIDE_USE_IRIS_HTJ2K)
    if (IRIS_SLIDE_VIDEO_EXT OR IRIS_SLIDE_DEVICE_CMAKE)
        list(APPEND VCPKG_MANIFEST_FEATURES iris-htj2k-gpu)
    else()
        list(APPEND VCPKG_MANIFEST_FEATURES iris-htj2k)
    endif()
endif()

function(get_codec_version)
    set(slide_priv_header "${CMAKE_CURRENT_SOURCE_DIR}/src/IrisSlidePriv.hpp")
    if (NOT EXISTS ${slide_priv_header})
        message(FATAL_ERROR "Could NOT locate Iris Slide Private Header (IrisSlidePriv.hpp)")
    endif()

    file(READ ${slide_priv_header} header)

    if (header MATCHES "#define IRIS_SLIDE_MAJOR_VERSION[ ]*([0-9]+)")
        set(MAJOR_VERSION "${CMAKE_MATCH_1}")
    else () 
        message(FATAL_ERROR "Couldn't parse the Iris Slide major version")
    endif()

    if (header MATCHES "#define IRIS_SLIDE_MINOR_VERSION[ ]*([0-9]+)")
        set(MINOR_VERSION "${CMAKE_MATCH_1}")
    else () 
        message(FATAL_ERROR "Couldn't parse the Iris Slide minor version")
    endif()

    if (header MATCHES "#define IRIS_SLIDE_BUILD_NUMBER[ ]*([0-9]+)")
        set(BUILD_NUMBER "${CMAKE_MATCH_1}")
    else () 
        message(FATAL_ERROR "Couldn't parse the Iris Slide build iteration")
    endif()

    set(IRIS_SLIDE_VERSION_STRING "${MAJOR_VERSION}.${MINOR_VERSION}.${BUILD_NUMBER}" PARENT_SCOPE)
endfunction()

get_codec_version()
message(STATUS "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~")
message(STATUS "BUILDING IRIS SLIDE COMMUNITY MODULE VERSION v" ${IRIS_SLIDE_VERSION_STRING})
message(STATUS "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~")
if (IRIS_BUILD_PYTHON)
    message(STATUS "Iris Slide is configured to build Python Module")
endif()
if (NOT IRIS_BUILD_ENCODER)
    message(WARNING "Iris Slide is configured with IRIS_BUILD_ENCODER=OFF and will build the DECODER ONLY.")
endif()

PROJECT (
    IrisSlide
    LANGUAGES CXX
    VERSION ${IRIS_SLIDE_VERSION_STRING}
)

# RTM Build_11 (ReleaseByDefault_47.2): no build type given, a single-config generator builds Release; a parent
# project that adds Iris-Slide keeps its own choice.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(cmake/DefaultBuildType.cmake)
    iris_slide_default_build_type()
endif()

# The install layout (lib/, include/, bin/), which Iris-Headers' FetchContent used to bring in.
include(GNUInstallDirs)

# Iris-Headers and Iris-File-Extension (ports/, each pinned by commit and SHA-512). Iris-Slide
# compiles some of Iris-Headers' sources and private headers into its own binaries; the port
# installs them beside its config (ports/iris-headers).
# RTM Build_09
# A parent project that builds Iris-Headers and IFE from their sources (ParentBuild_34.4) defines
# irisheaders_SOURCE_DIR and the targets Iris::IrisHeaders and IrisFileExtensionStatic before it
# adds this directory, as IFE accepts a parent's Iris-Headers (its CMakeLists.txt): one copy of each
# then reaches that build, where a second, from these ports, could differ from the parent's.
if(NOT DEFINED irisheaders_SOURCE_DIR)
    find_package(IrisHeaders CONFIG REQUIRED)
    set(irisheaders_SOURCE_DIR "${IrisHeaders_DIR}/source")
endif()
if(NOT TARGET IrisFileExtensionStatic)
    find_package(IrisFileExtension CONFIG REQUIRED)
endif()
foreach(target IN ITEMS Iris::IrisHeaders IrisFileExtensionStatic)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "Iris-Slide needs the target ${target}: from its vcpkg port, or defined by the parent project that sets irisheaders_SOURCE_DIR")
    endif()
endforeach()

# Threading
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# The third-party libraries (vcpkg.json), each as its imported target. Highway's floor (1.1:
# Iris-Headers' SIMD kernels use SumsOf2 / SumsOf4 / RepartitionToWideX2) is vcpkg.json's.
find_package(hwy CONFIG REQUIRED)
find_package(libjpeg-turbo CONFIG REQUIRED)
find_package(libavif CONFIG REQUIRED)
find_package(PNG REQUIRED)
# RTM Decode_09: dav1d decodes AV1 tiles (ARCHITECTURE D28), through the CMake config its overlay
# port adds (ports/dav1d).
find_package(unofficial-dav1d CONFIG REQUIRED)
# Iris-Headers' Vulkan types (priv/IrisCoreVulkan.hpp, included by IrisSlideContext.cpp): headers only.
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
set (
    IrisSlideDependencies
    Vulkan::Headers
    GPUOpen::VulkanMemoryAllocator
    glm::glm-header-only
    hwy::hwy
    $<IF:$<TARGET_EXISTS:libjpeg-turbo::turbojpeg-static>,libjpeg-turbo::turbojpeg-static,libjpeg-turbo::turbojpeg>
    avif
    PNG::PNG
    unofficial::dav1d::dav1d
)
# RTM Api_08, Encode_24: ONNX Runtime for read_tile's cipher and the encoder's check of a trained model.
if (IRIS_SLIDE_ONNX_RUNTIME)
    find_package(onnxruntime CONFIG REQUIRED)
    list(APPEND IrisSlideDependencies onnxruntime::onnxruntime)
endif()
set (IrisSlideEncoderDependencies ${IrisSlideDependencies} Threads::Threads)
if (IRIS_BUILD_ENCODER)
    find_package(unofficial-libdicom CONFIG REQUIRED)
    list(APPEND IrisSlideEncoderDependencies unofficial::libdicom::dicom)
    # RTM Dicom_05: OpenJPEG decodes JPEG 2000 and HTJ2K source frames (ARCHITECTURE D17).
    find_package(OpenJPEG CONFIG REQUIRED)
    list(APPEND IrisSlideEncoderDependencies openjp2)
    # The tests hold Iris-HTJ2K's kernels to OpenJPEG whether or not the encoder decodes with them (RTM Decode_15).
    if (IRIS_SLIDE_USE_IRIS_HTJ2K OR IRIS_SLIDE_BUILD_TESTS)
        find_package(IrisHtj2k CONFIG REQUIRED)
    endif()
    if (IRIS_SLIDE_USE_IRIS_HTJ2K)
        add_library(IrisSlideHtj2k INTERFACE)
        target_link_libraries(IrisSlideHtj2k INTERFACE Iris::Htj2k)
        target_compile_definitions(IrisSlideHtj2k INTERFACE IRIS_SLIDE_IRIS_HTJ2K=1)
        list(APPEND IrisSlideEncoderDependencies IrisSlideHtj2k)
        if (IRIS_SLIDE_VIDEO_EXT AND NOT IrisHtj2k_GPU)
            message(FATAL_ERROR "The video extension needs Iris-HTJ2K's GPU stages, which the IrisHtj2k "
                                "package found (${IrisHtj2k_DIR}) does not carry: its port's gpu feature builds them")
        endif()
    endif()
    # RTM Encode_13: libaom encodes AV1 tiles (ARCHITECTURE D22).
    find_package(AOM CONFIG REQUIRED)
    list(APPEND IrisSlideEncoderDependencies AOM::aom)
    # RTM Encode_19, Encode_20 (OnnxThroughOnnx_45.20): ONNX's library writes the slide's model as its own ModelProto,
    # generated from onnx.proto, at IR 10 and the same bytes every run (src/IrisSlideModelGraph.cpp); ONNX Runtime reads,
    # checks and runs every model.
    find_package(ONNX CONFIG REQUIRED)
    find_package(protobuf CONFIG REQUIRED)
    list(APPEND IrisSlideEncoderDependencies ONNX::onnx ONNX::onnx_proto protobuf::libprotobuf)
    # RTM Build_13 (VulkanBasePinned_48.9, ARCHITECTURE D49): vk-bootstrap and volk, for src/video-ext/ alone; volk loads
    # the Vulkan loader at run time, so no target links it.
    if (IRIS_SLIDE_VIDEO_EXT)
        find_package(vk-bootstrap CONFIG REQUIRED)
        find_package(volk CONFIG REQUIRED)
        list(APPEND IrisSlideEncoderDependencies vk-bootstrap::vk-bootstrap volk::volk)
        # RTM Encode_42 (ZeroCopyTiles_48.13): the tile's RGB to NV12 shader, GLSL compiled to SPIR-V by vcpkg's glslang,
        # a host tool linked into nothing, and embedded in a generated header (cmake/embed_spirv.cmake).
        # vcpkg's pinned compiler alone (PIPELINE.md rule 1), so the embedded SPIR-V comes from the pinned glslang; a build
        # with IRIS_SYSTEM_DEPENDENCIES takes the host's.
        if (IRIS_SYSTEM_DEPENDENCIES)
            find_program(IRIS_SLIDE_GLSLANG glslangValidator REQUIRED)
        else()
            find_program(IRIS_SLIDE_GLSLANG glslangValidator
                PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/glslang" NO_DEFAULT_PATH REQUIRED)
        endif()
        set(IrisSlideShaderDir "${PROJECT_BINARY_DIR}/generated/video-ext")
        set(IrisSlideNv12Spirv "${IrisSlideShaderDir}/rgb_to_nv12.spv")
        set(IrisSlideNv12Header "${IrisSlideShaderDir}/IrisSlideShaderRgbToNv12.hpp")
        add_custom_command(
            OUTPUT "${IrisSlideNv12Header}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${IrisSlideShaderDir}"
            COMMAND "${IRIS_SLIDE_GLSLANG}" -V --target-env vulkan1.3 -o "${IrisSlideNv12Spirv}" "${PROJECT_SOURCE_DIR}/src/video-ext/rgb_to_nv12.comp"
            COMMAND "${CMAKE_COMMAND}" -DSPIRV=${IrisSlideNv12Spirv} -DHEADER=${IrisSlideNv12Header} -DNAME=RGB_TO_NV12
                -P "${PROJECT_SOURCE_DIR}/cmake/embed_spirv.cmake"
            DEPENDS "${PROJECT_SOURCE_DIR}/src/video-ext/rgb_to_nv12.comp" "${PROJECT_SOURCE_DIR}/cmake/embed_spirv.cmake"
            COMMENT "Compiling src/video-ext/rgb_to_nv12.comp to SPIR-V"
            VERBATIM)
        add_custom_target(IrisSlideVideoShaders DEPENDS "${IrisSlideNv12Header}")
    endif()
endif()

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Iris Slide Universal Object Build
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
set(SLIDE_SOURCE_DIR ${PROJECT_SOURCE_DIR}/src)
set (
    IrisSlideSources
    ${irisheaders_SOURCE_DIR}/src/IrisSIMD.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideContext.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideCache.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlide.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideJpegFrames.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideAv1Decode.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideRans.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideCipher.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideCipherAppend.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideByteOrderIndex.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlidePhantom.cpp
    # RTM Encode_19, Encode_25, Encode_29 (TensorSimd_45.21): the model's tensor packed and unpacked, and drawn values
    # scored, as Highway kernels; read_tile's cipher and the encoder both use them.
    ${SLIDE_SOURCE_DIR}/IrisSIMDTensor.cpp
)
# The Highway kernels and the reduction are optimized in every build type: at -O0 each vector
# intrinsic is an out-of-line call, which makes a debug encode tens of times slower without making
# it easier to debug, since the scalar reference beside each kernel is what a test compares against.
# Source properties are scoped to a directory, so each directory that compiles them calls this.
function(iris_slide_optimize_kernels)
    set_source_files_properties(
        ${PROJECT_SOURCE_DIR}/src/IrisSlideReduce.cpp
        ${PROJECT_SOURCE_DIR}/src/IrisSlideRetile.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<AND:$<CONFIG:Debug>,$<NOT:$<CXX_COMPILER_ID:MSVC>>>:-O2>")   # MSVC refuses /O2 with its debug /RTC1
endfunction()
iris_slide_optimize_kernels()
# RTM Encode_19, Encode_23 (AcrossPlatforms_32.11, ARCHITECTURE D40): the model and the codebook fit to the same bits on every
# platform only if no product is fused into an add, so their files are compiled without contraction:
# Clang and GCC contract by default, MSVC's /fp:precise does not since Visual Studio 2022; clang-cl
# reads MSVC's flags and ignores -ffp-contract=off as an unknown one, so Clang's flag reaches it
# through /clang:. A source
# file's properties hold only for the targets of the directory that sets them, so every directory
# compiling these files calls this: tests/ too, whose Release trainer otherwise fused them and fitted
# other weights than the encoder's (QuantizedModel_32.28, 2026-12-06).
function(iris_slide_model_without_contraction)
    set_source_files_properties(
        ${PROJECT_SOURCE_DIR}/src/IrisSlideModel.cpp
        ${PROJECT_SOURCE_DIR}/src/IrisSlideCodebook.cpp
        PROPERTIES COMPILE_OPTIONS
            "$<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,$<IF:$<STREQUAL:${CMAKE_CXX_COMPILER_FRONTEND_VARIANT},MSVC>,/clang:-ffp-contract=off,-ffp-contract=off>>")
    # TensorSimd_45.21: the drawn values' kernel multiplies then adds in double, as Model::drawn_value does, so it is
    # compiled without contraction too, and optimized in every build type as the other kernels are.
    set_source_files_properties(
        ${PROJECT_SOURCE_DIR}/src/IrisSIMDTensor.cpp
        PROPERTIES COMPILE_OPTIONS
            "$<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,$<IF:$<STREQUAL:${CMAKE_CXX_COMPILER_FRONTEND_VARIANT},MSVC>,/clang:-ffp-contract=off,-ffp-contract=off>>;$<$<AND:$<CONFIG:Debug>,$<NOT:$<CXX_COMPILER_ID:MSVC>>>:-O2>")
endfunction()
iris_slide_model_without_contraction()
set (
    IrisSlideEncoderSources
    ${irisheaders_SOURCE_DIR}/src/IrisAsync.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideEncoder.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideOpenJpeg.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideDicomSeries.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideRetile.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideDicomSource.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideDicomFrames.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideSource.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideReduce.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideAv1Tiles.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideMemoryPressure.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideClinical.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideEncoderFit.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideFidelity.cpp
    # The slide's model and codebook are fitted by the encoder alone, their passes on Iris-Headers'
    # thread pool (IrisAsync.cpp, above) and their held-out scores by the encode's one PSNR routine
    # (IrisSlideFidelity.cpp); a reader compiles neither and takes the cell edge, cells_of and the
    # contract's outputs from IrisSlideCell.hpp, which brings neither (CodebookFit_32.9).
    ${SLIDE_SOURCE_DIR}/IrisSlideModel.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideModelGraph.cpp
    ${SLIDE_SOURCE_DIR}/IrisSlideCodebook.cpp
)
if (IRIS_SLIDE_VIDEO_EXT)
    list(APPEND IrisSlideEncoderSources ${SLIDE_SOURCE_DIR}/video-ext/IrisSlideVideoDevice.cpp
                                        ${SLIDE_SOURCE_DIR}/video-ext/IrisSlideVideoAv1Tiles.cpp
                                        ${SLIDE_SOURCE_DIR}/video-ext/IrisSlideVideoNv12.cpp)
    # RTM Decode_17: HTJ2K source frames decoded on the vulkan tier's device, through Iris-HTJ2K's GPU stages.
    if (IRIS_SLIDE_USE_IRIS_HTJ2K)
        list(APPEND IrisSlideEncoderSources ${SLIDE_SOURCE_DIR}/video-ext/IrisSlideVideoFrames.cpp)
    endif()
endif()
if (IRIS_SLIDE_ONNX_RUNTIME)
    list(APPEND IrisSlideEncoderSources ${SLIDE_SOURCE_DIR}/IrisSlideModelValidation.cpp)
    list(APPEND IrisSlideSources ${SLIDE_SOURCE_DIR}/IrisSlideOnnx.cpp)
endif()
set (
    IrisSlideInclude
    ${PROJECT_SOURCE_DIR}/include
    ${SLIDE_SOURCE_DIR}
    ${irisheaders_SOURCE_DIR}/priv
)
# The compile settings every target that compiles Iris-Slide's sources takes, on the
# target (B7): the include paths; IFE_EXPORT blank, since IFE's static library is linked into
# these binaries and none imports IFE from a DLL.
function(iris_slide_compile_settings target)
    target_include_directories(${target} PRIVATE ${IrisSlideInclude})
    target_compile_definitions(${target} PRIVATE
        IRIS_EXPORT_API=true
        IFE_EXPORT=
        IRIS_SLIDE_ONNX_RUNTIME=$<BOOL:${IRIS_SLIDE_ONNX_RUNTIME}>)   # RTM Api_08, Encode_24: 1 when ONNX Runtime is linked
    # MSVC reads a source file in the system code page unless told otherwise; the sources are UTF-8
    # (a u8"" literal written in the system code page arrives with different bytes). MSVC is set for
    # cl and for clang-cl, which takes the same option (WindowsCompilers_17.9; RTM Build_08).
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
    # Presets_1.2 (RTM Testing_02): under ThreadSanitizer on Linux arm64, Highway's SVE targets are left out of every
    # Iris::SIMD kernel, since Clang 18's ThreadSanitizer pass stops with "Invalid size request on a scalable vector" on
    # their loads and stores (src/IrisSIMDTensor.cpp, Ubuntu 24.04's Clang 18.1.3, 2026-12-12). The NEON targets stay,
    # so the kernels are still compiled, run and checked for races. Every target that compiles a kernel takes these
    # settings, so each of its translation units sees one set of Highway targets.
    if(IRIS_SLIDE_SANITIZER STREQUAL "tsan" AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        target_compile_definitions(${target} PRIVATE "HWY_DISABLED_TARGETS=(HWY_SVE|HWY_SVE2|HWY_SVE_256|HWY_SVE2_128)")
    endif()
endfunction()
# RTM Encode_29: the settings a target compiling the encoder's sources takes beside those: whether it calls
# the device hooks (IRIS_CORE_DEVICE_ACTIVE, set where IRIS_SLIDE_DEVICE_CMAKE names the parent's file, which defines them).
function(iris_slide_encoder_settings target)
    target_compile_definitions(${target} PRIVATE IRIS_CORE_DEVICE_ACTIVE=$<BOOL:${IRIS_CORE_DEVICE_ACTIVE}>)
    iris_slide_video_ext_settings(${target})
endfunction()
# RTM Build_13 (ARCHITECTURE D49): whether a target compiling the encoder's sources carries the open build's Vulkan video
# tier, and the generated header its shader is embedded in, built before it.
function(iris_slide_video_ext_settings target)
    target_compile_definitions(${target} PRIVATE IRIS_SLIDE_VIDEO_EXT=$<BOOL:${IRIS_SLIDE_VIDEO_EXT}>)
    if (IRIS_SLIDE_VIDEO_EXT)
        target_include_directories(${target} PRIVATE "${PROJECT_BINARY_DIR}/generated")
        add_dependencies(${target} IrisSlideVideoShaders)
    endif()
endfunction()
add_library(
    IrisSlideLib OBJECT
    ${IrisSlideSources}
)
iris_slide_compile_settings(IrisSlideLib)
# RTM Api_04, Api_09, Phantom_01: Iris-Slide's own public headers, installed beside Iris-Headers'.
target_sources(IrisSlideLib PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include
               FILES ${PROJECT_SOURCE_DIR}/include/IrisSlideTiles.hpp ${PROJECT_SOURCE_DIR}/include/IrisSlideEncode.hpp ${PROJECT_SOURCE_DIR}/include/IrisSlideEncoderCipher.hpp
                     ${PROJECT_SOURCE_DIR}/include/IrisSlideCipherAppend.hpp ${PROJECT_SOURCE_DIR}/include/IrisSlideRemote.hpp)
set_target_properties(
    IrisSlideLib 
    PROPERTIES CXX_VISIBILITY_PRESET hidden
)
target_link_libraries (
    IrisSlideLib
    PUBLIC Iris::IrisHeaders
    PRIVATE ${IrisSlideDependencies} IrisFileExtensionStatic
)

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Iris Slide Targets (ie what we are installing)
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
set (
    IrisSlideTargets
    IrisSlideLib
)
if (IRIS_BUILD_SHARED)
    add_library(
        IrisSlide SHARED 
        $<TARGET_OBJECTS:IrisSlideLib>
    )
    target_link_libraries(
        IrisSlide
        PRIVATE ${IrisSlideDependencies} IrisFileExtensionStatic
    )
    set(IrisSlideTargets ${IrisSlideTargets} IrisSlide)
endif()

if (IRIS_BUILD_STATIC)
    add_library(
        IrisSlideStatic STATIC 
        $<TARGET_OBJECTS:IrisSlideLib>
    )
    target_link_libraries(
        IrisSlideStatic
        PRIVATE ${IrisSlideDependencies} IrisFileExtensionStatic
    )
    # RTM Build_09
    # A parent project that builds this directory (ParentBuild_34.4) links the static library and
    # includes its public headers from the source tree: include/ and the Iris-Headers they name
    # (IrisSlideCore.hpp), and the Iris File Extension's, whose generated IFE_Blocks.hpp declares the
    # cipher enumerations IrisSlideTiles.hpp names. An install through vcpkg has IFE's headers from its
    # port, beside Iris-Slide's; none reaches the exported target, so an install of its own adds them.
    target_include_directories(IrisSlideStatic INTERFACE $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:$<TARGET_PROPERTY:IrisFileExtensionStatic,INTERFACE_INCLUDE_DIRECTORIES>>)
    target_link_libraries(IrisSlideStatic INTERFACE $<BUILD_INTERFACE:Iris::IrisHeaders>)
    set(IrisSlideTargets ${IrisSlideTargets} IrisSlideStatic)
endif(IRIS_BUILD_STATIC)

if (IRIS_BUILD_ENCODER AND (IRIS_BUILD_SHARED OR IRIS_BUILD_STATIC))
    add_executable (
        IrisSlideEncoder
        $<TARGET_OBJECTS:IrisSlideLib>
        ${IrisSlideEncoderSources}
        ${SLIDE_SOURCE_DIR}/EncoderMain.cpp
    )
    iris_slide_compile_settings(IrisSlideEncoder)
    iris_slide_encoder_settings(IrisSlideEncoder)
    target_link_libraries (
        IrisSlideEncoder
        PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
        PRIVATE ${IrisSlideEncoderDependencies}
    )
    if (IRIS_CORE_DEVICE_ACTIVE)
        include(${IRIS_SLIDE_DEVICE_CMAKE})   # the parent's device library, named in IRIS_SLIDE_DEVICE_HOOKS_LIBRARY
        if (NOT IRIS_SLIDE_DEVICE_HOOKS_LIBRARY)
            message(FATAL_ERROR "IRIS_SLIDE_DEVICE_CMAKE (${IRIS_SLIDE_DEVICE_CMAKE}) set no IRIS_SLIDE_DEVICE_HOOKS_LIBRARY: the encoder needs the parent's library that defines the hooks")
        endif()
        target_link_libraries(IrisSlideEncoder PRIVATE ${IRIS_SLIDE_DEVICE_HOOKS_LIBRARY})
    endif()
    set(IrisSlideTargets ${IrisSlideTargets} IrisSlideEncoder)
    # ClinicalStreamAppend_6.9: a slide's clinical stream appended to a copy of it.
    add_executable (
        IrisSlideClinical
        ${SLIDE_SOURCE_DIR}/IrisSlideClinical.cpp
        ${SLIDE_SOURCE_DIR}/ClinicalMain.cpp
    )
    iris_slide_compile_settings(IrisSlideClinical)
    target_link_libraries (IrisSlideClinical PRIVATE Iris::IrisHeaders IrisFileExtensionStatic)
    set(IrisSlideTargets ${IrisSlideTargets} IrisSlideClinical)
    # CipherStreamWriter_32.8: a slide's codec cipher appended to it in place.
    add_executable (
        IrisSlideCipher
        $<TARGET_OBJECTS:IrisSlideLib>
        ${SLIDE_SOURCE_DIR}/CipherMain.cpp
    )
    iris_slide_compile_settings(IrisSlideCipher)
    target_link_libraries (IrisSlideCipher PRIVATE Iris::IrisHeaders IrisFileExtensionStatic ${IrisSlideDependencies})
    set(IrisSlideTargets ${IrisSlideTargets} IrisSlideCipher)
endif()

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Installation
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

if (${PROJECT_IS_TOP_LEVEL} AND (IRIS_BUILD_SHARED OR IRIS_BUILD_STATIC))
    install(
        TARGETS ${IrisSlideTargets}
        EXPORT IrisSlideConfig
        FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/Iris
    )
    install(
        EXPORT IrisSlideConfig
        FILE IrisSlideConfig.cmake
        NAMESPACE "IrisSlide::"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Iris
    )
endif(${PROJECT_IS_TOP_LEVEL} AND (IRIS_BUILD_SHARED OR IRIS_BUILD_STATIC))

# RTM Api_08 (ReadTileCorrected_37.3): ONNX Runtime is a shared library, so an install carries it
# beside what loads it, with Microsoft's license and third-party notices (the port's copyright file),
# and each binary looks for it there: the library beside itself, the tools in ../lib. Windows
# finds a DLL in the directory of the executable, so the tools' bin/ holds it there.
# @p target, when it exists in a build with ONNX Runtime, finds ONNX Runtime's library at its own
# folder followed by @p relative once installed.
function(iris_slide_onnx_rpath target relative)
    if (NOT IRIS_SLIDE_ONNX_RUNTIME OR NOT TARGET ${target})
        return()
    endif()
    if (APPLE)
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "@loader_path${relative}")
    else()
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "$ORIGIN${relative}")
    endif()
endfunction()
# ONNX Runtime's library, and with @p notices its license and notices, installed into @p destination,
# in a build with ONNX Runtime.
function(iris_slide_onnx_install destination notices)
    if (NOT IRIS_SLIDE_ONNX_RUNTIME)
        return()
    endif()
    install(IMPORTED_RUNTIME_ARTIFACTS onnxruntime::onnxruntime LIBRARY DESTINATION ${destination} RUNTIME DESTINATION ${destination})
    if (notices)
        install(FILES "${onnxruntime_DIR}/copyright" DESTINATION ${destination} RENAME ONNXRUNTIME_NOTICES.txt)
    endif()
endfunction()
if (IRIS_SLIDE_ONNX_RUNTIME AND ${PROJECT_IS_TOP_LEVEL} AND (IRIS_BUILD_SHARED OR IRIS_BUILD_STATIC))
    install(IMPORTED_RUNTIME_ARTIFACTS onnxruntime::onnxruntime)
    install(FILES "${onnxruntime_DIR}/copyright" DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/IrisSlide RENAME ONNXRUNTIME_NOTICES.txt)
endif()
iris_slide_onnx_rpath(IrisSlide "")
iris_slide_onnx_rpath(IrisSlideEncoder "/../${CMAKE_INSTALL_LIBDIR}")
iris_slide_onnx_rpath(IrisSlideCipher "/../${CMAKE_INSTALL_LIBDIR}")

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Python support (including installation)
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

if(IRIS_BUILD_PYTHON)
    # pybind11 from vcpkg (ports/pybind11: headers and CMake files, no CPython); the modules
    # compile against the interpreter running the build.
    set(PYBIND11_FINDPYTHON ON)
    find_package(pybind11 CONFIG REQUIRED)
    if (NOT CMAKE_INSTALL_PYTHON_LIBDIR)
        set(CMAKE_INSTALL_PYTHON_LIBDIR
        "${CMAKE_INSTALL_LIBDIR}/python${Python_VERSION_MAJOR}.${Python_VERSION_MINOR}/site-packages")
    endif ()
    string (REPLACE "\\" "/" IRIS_INSTALL_PYTHON_LIBDIR ${CMAKE_INSTALL_PYTHON_LIBDIR})
    message(STATUS "Installing python modules at: ${IRIS_INSTALL_PYTHON_LIBDIR}")

    # Copy install the python source files
    install(
        DIRECTORY ${PROJECT_SOURCE_DIR}/python/Iris 
        DESTINATION ${IRIS_INSTALL_PYTHON_LIBDIR}
        PATTERN "Encoder" EXCLUDE
    )
    # Then build the Python module
    pybind11_add_module(
        IrisSlidePython
        $<TARGET_OBJECTS:IrisSlideLib>
        ${PROJECT_SOURCE_DIR}/python/IrisSlidePython.cpp
    )
    iris_slide_compile_settings(IrisSlidePython)
    set_property(
        TARGET IrisSlidePython
        PROPERTY OUTPUT_NAME iris_core
    )
    target_link_libraries (
        IrisSlidePython
        PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
        PRIVATE ${IrisSlideDependencies}
    )
    install(
        TARGETS IrisSlidePython
        DESTINATION ${IRIS_INSTALL_PYTHON_LIBDIR}/Iris
    )
    # RTM Api_08 (ReadTileCorrected_37.3): the package carries ONNX Runtime beside its modules, found
    # through their rpath (Iris/Encoder's one level up); Windows loads a module's DLLs from its own
    # directory, so the encoder's directory holds a copy there. A wheel's repair step (auditwheel,
    # delocate) finds it through the same rpath.
    iris_slide_onnx_rpath(IrisSlidePython "")
    iris_slide_onnx_install(${IRIS_INSTALL_PYTHON_LIBDIR}/Iris TRUE)
    if (IRIS_BUILD_ENCODER)
        install(
            DIRECTORY ${PROJECT_SOURCE_DIR}/python/Iris/Encoder
            DESTINATION ${IRIS_INSTALL_PYTHON_LIBDIR}/Iris/
        )
        pybind11_add_module(
            IrisSlideEncoderPython
                $<TARGET_OBJECTS:IrisSlideLib>
            ${IrisSlideEncoderSources}
            ${PROJECT_SOURCE_DIR}/python/IrisEncoderPython.cpp
        )
        iris_slide_compile_settings(IrisSlideEncoderPython)
        iris_slide_encoder_settings(IrisSlideEncoderPython)
        set_property(
            TARGET IrisSlideEncoderPython
            PROPERTY OUTPUT_NAME encoder
        )
        target_link_libraries (
            IrisSlideEncoderPython
            PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
            PRIVATE ${IrisSlideEncoderDependencies}
        )
        install(
            TARGETS IrisSlideEncoderPython
            DESTINATION ${IRIS_INSTALL_PYTHON_LIBDIR}/Iris/Encoder
        )
        iris_slide_onnx_rpath(IrisSlideEncoderPython "/..")
        if (WIN32)
            iris_slide_onnx_install(${IRIS_INSTALL_PYTHON_LIBDIR}/Iris/Encoder FALSE)
        endif()
        # RTM Bindings_02
        # EncoderStubs_25.2 (toward RTM Bindings_02, which also needs mypy --strict over the stubs):
        # python/Iris/Encoder/encoder.pyi is generated from the installed module, so it states what
        # the binding declares; this target overwrites any edit to it (cmake --install, then
        # cmake --build <dir> --target python_stubs;
        # needs pybind11-stubgen in the interpreter's environment). StubsGenerated_15.4, in part: the
        # reader's stubs too, python/Iris/iris_core/ (the extension and its Slide submodule) and
        # python/Iris/Slide.pyi (the module re-exporting that submodule).
        add_custom_target(python_stubs
            COMMAND ${Python_EXECUTABLE} -m pybind11_stubgen Iris.Encoder.encoder -o ${PROJECT_SOURCE_DIR}/python
            COMMAND ${Python_EXECUTABLE} -m pybind11_stubgen Iris.iris_core -o ${PROJECT_SOURCE_DIR}/python
            COMMAND ${Python_EXECUTABLE} -m pybind11_stubgen Iris.Slide -o ${PROJECT_SOURCE_DIR}/python
            COMMENT "Generating python/Iris/Encoder/encoder.pyi, python/Iris/iris_core/ and python/Iris/Slide.pyi from the installed modules"
            VERBATIM)
        # RTM Bindings_01
        # EncoderBindings_25.1: the binding's tests, against the installed
        # module (cmake --install first), with the interpreter the module was built for.
        enable_testing()
        add_test(NAME python_encoder
                 COMMAND ${Python_EXECUTABLE} -I -m unittest discover -s ${PROJECT_SOURCE_DIR}/python/tests -v)
        # RTM Api_04: the tile reads read the hosted decode goldens (tests/decode_goldens.cmake),
        # fetched into this build folder as the C++ tests fetch them (PIPELINE.md rule 11).
        add_test(NAME python_goldens_fetch
                 COMMAND ${CMAKE_COMMAND} -DDEST=${CMAKE_BINARY_DIR}/goldens -P ${PROJECT_SOURCE_DIR}/scripts/fetch_decode_goldens.cmake)
        set_tests_properties(python_goldens_fetch PROPERTIES FIXTURES_SETUP python_goldens RESOURCE_LOCK goldens_folder)   # shares its folder with decode_goldens_fetch
        # StubsCurrent_15.7 (RTM Bindings_02): the committed stubs are what python_stubs writes from
        # the installed modules, byte for byte (scripts/check_python_stubs.cmake).
        add_test(NAME python_stubs_current
                 COMMAND ${CMAKE_COMMAND} -DPYTHON=${Python_EXECUTABLE} -DSOURCE=${PROJECT_SOURCE_DIR}/python
                         -DOUT=${CMAKE_BINARY_DIR}/stubs -DREQUIREMENTS=${PROJECT_SOURCE_DIR}/python/requirements-ci.txt
                         -P ${PROJECT_SOURCE_DIR}/scripts/check_python_stubs.cmake)
        # RTM Phantom_01: IRIS_SLIDE_REMOTE is the pinned set's own address, where the remote slides' tests read them.
        include(${PROJECT_SOURCE_DIR}/tests/decode_goldens.cmake)
        # RTM Api_10: IRIS_SLIDE_CLINICAL names the IrisSlideClinical command, which appends the
        # clinical stream the tests read back, since the Python module writes none of its own.
        set_tests_properties(python_encoder PROPERTIES FIXTURES_REQUIRED python_goldens
                             ENVIRONMENT "IRIS_SLIDE_GOLDENS=${CMAKE_BINARY_DIR}/goldens;IRIS_SLIDE_REMOTE=${DECODE_GOLDENS_URL};IRIS_SLIDE_CLINICAL=$<TARGET_FILE:IrisSlideClinical>")
        iris_slide_cap_tests()
    endif()
endif()

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Tests (TestTarget_1.1, begun by TileEncodingAv1Refused_3.6)
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
if (IRIS_SLIDE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
