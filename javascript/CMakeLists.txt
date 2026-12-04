# 2025 Copyright Ryan Landvater
# Created 2025-08-09

cmake_minimum_required(VERSION 3.27)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# if(NOT DEFINED EMSCRIPTEN)
#     message(FATAL_ERROR "This is a JavaScript build ONLY. It must be built with Emscripten.")
# endif()

function(get_codec_version)
    set(slide_priv_header "${CMAKE_CURRENT_SOURCE_DIR}/../src/IrisSlidePriv.hpp")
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
message(STATUS "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~")
message(STATUS "BUILDING IRIS SLIDE JS COMMUNITY MODULE VERSION v" ${IRIS_SLIDE_VERSION_STRING})
message(STATUS "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~")

# RTM Entropy_05
# CoderInWasm_36.5: the coder of the CIPHER block's index streams (src/IrisSlideRans.*, ARCHITECTURE
# D32) is decoded in a browser, where size_t is 32 bits, so its tests are built for wasm32 too and run
# under the Node the Emscripten SDK carries. Catch2 comes from vcpkg.json's tests feature, read when
# PROJECT() loads the toolchain, so it is chosen here, before it.
option(IRIS_SLIDE_BUILD_TESTS "Build the coder's Catch2 tests for wasm32 (vcpkg.json's tests feature)" OFF)
if (IRIS_SLIDE_BUILD_TESTS)
    set(VCPKG_MANIFEST_FEATURES tests)
endif()

PROJECT (
    IrisSlideJS
    LANGUAGES CXX
    VERSION ${IRIS_SLIDE_VERSION_STRING}
)

# Iris-Headers and Iris-File-Extension, built for wasm32-emscripten from the repository's one
# vcpkg.json (javascript/CMakePresets.json; VcpkgCaching_2, WasmThroughVcpkg_2.9).
find_package(IrisHeaders CONFIG REQUIRED)
find_package(IrisFileExtension CONFIG REQUIRED)

# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# Iris Slide Universal Object Build
# ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
add_executable(
    iris-slide
    IrisSlideJavascript.cpp
)
target_include_directories (
    iris-slide PRIVATE
    ${IrisHeaders_DIR}/source/priv
)
target_link_libraries(iris-slide PRIVATE Iris::IrisHeaders IrisFileExtensionStatic)
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_link_options(
        iris-slide PRIVATE
        -sASYNCIFY
        -sEXPORT_ES6=1
        -sMODULARIZE=1
        --emit-tsd iris-slide.d.ts
        --bind
        -O0
        -gsource-map 
        -sALLOW_MEMORY_GROWTH=1
        -sASSERTIONS=2
        -sSAFE_HEAP=1
        -sSTACK_OVERFLOW_CHECK=2
    )
else () 
    target_link_options(
        iris-slide PRIVATE
        -sASYNCIFY
        -sEXPORT_ES6=1
        -sMODULARIZE=1
        --emit-tsd iris-slide.d.ts
        --bind
        -O3
    )
endif()
install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/iris-slide.js"
        "${CMAKE_CURRENT_BINARY_DIR}/iris-slide.wasm"
        "${CMAKE_CURRENT_BINARY_DIR}/iris-slide.d.ts"
    DESTINATION
        "."
)

# RTM Entropy_05
# CoderInWasm_36.5: the coder's tests as wasm32, the same file the native cells run. C++ exceptions
# are compiled in (-fexceptions), since Emscripten leaves them out by default and every refusal the
# tests check is a throw; EXIT_RUNTIME hands Catch2's exit code to ctest. The case tagged [threads]
# is left out here, because std::thread needs every library built with -pthread, which the
# wasm32-emscripten triplet does not; it runs on every native cell.
if (IRIS_SLIDE_BUILD_TESTS)
    find_package(Catch2 3 CONFIG REQUIRED)
    enable_testing()
    add_executable(IrisSlideWasmTests ../tests/rans_test.cpp ../src/IrisSlideRans.cpp)
    target_include_directories(IrisSlideWasmTests PRIVATE ../src)
    target_compile_options(IrisSlideWasmTests PRIVATE -fexceptions)
    target_link_options(IrisSlideWasmTests PRIVATE -fexceptions -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1)
    # IFE's generated header names the coder's parameters (IrisSlideRans.hpp).
    target_link_libraries(IrisSlideWasmTests PRIVATE Catch2::Catch2WithMain IrisFileExtensionStatic)
    # Run through CMAKE_CROSSCOMPILING_EMULATOR, the SDK's Node, which Emscripten's toolchain sets.
    add_test(NAME rans_wasm COMMAND IrisSlideWasmTests
             "[Entropy_01],[Entropy_02],[Entropy_03],[Entropy_04],[Entropy_05]~[threads]")
endif()
