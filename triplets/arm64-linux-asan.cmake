# Presets_1.2 (RTM Testing_02): the `asan` preset's triplet on Linux arm64, arm64-linux (triplets/arm64-linux.cmake)
# with AddressSanitizer on the ports whose inline code Iris-Slide's sanitized code shares, as
# triplets/arm64-osx-asan.cmake does on macOS. The flags are written here, in the triplet itself, since vcpkg hashes
# a triplet's text and a change to them then rebuilds the packages.
# - abseil, protobuf, utf8-range and onnx: protobuf's containers (RepeatedField) mark their unused capacity for
#   AddressSanitizer when ABSL_HAVE_ADDRESS_SANITIZER is set, and their inline templates are compiled into both the
#   library and Iris-Slide's code, where the linker keeps one copy of each. Compiled one way only, a container grown
#   by uninstrumented code and read by instrumented code is reported as a container overflow that is no fault.
# - iris-headers and iris-file-extension: the buffers, the queue and the parser every decode passes through, so an
#   access past one of their allocations is reported where it happens.
# Every port is compiled by Clang (toolchains/linux-clang.cmake), as the `asan` preset compiles Iris-Slide, so one
# sanitizer runtime is linked. Every other port stays uninstrumented, for speed.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/toolchains/linux-clang.cmake")
if(PORT MATCHES "^(abseil|protobuf|utf8-range|onnx|iris-headers|iris-file-extension)$")
    set(VCPKG_C_FLAGS "-fsanitize=address -fno-omit-frame-pointer")
    set(VCPKG_CXX_FLAGS "-fsanitize=address -fno-omit-frame-pointer")
    set(VCPKG_LINKER_FLAGS "-fsanitize=address")
endif()
