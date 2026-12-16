# Presets_1.2 (RTM Testing_02): the `asan` preset's triplet, arm64-osx (triplets/arm64-osx.cmake) with AddressSanitizer
# on the ports whose inline code Iris-Slide's sanitized code shares.
# - abseil, protobuf, utf8-range and onnx: protobuf's containers (RepeatedField) mark their unused capacity for
#   AddressSanitizer when ABSL_HAVE_ADDRESS_SANITIZER is set, and their inline templates are compiled into both the
#   library and Iris-Slide's code, where the linker keeps one copy of each. Compiled one way only, a container grown
#   by uninstrumented code and read by instrumented code is reported as a container overflow that is no fault.
#   Compiled the same way, both sides mark the same capacity.
# - iris-headers and iris-file-extension: the buffers, the queue and the parser every decode passes through, so an
#   access past one of their allocations is reported where it happens.
# Every other port stays uninstrumented, for speed: their reads and writes into Iris-Slide's buffers are still
# checked at the buffers' bounds, which Iris-Slide's sanitized allocator places.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
if(PORT MATCHES "^(abseil|protobuf|utf8-range|onnx|iris-headers|iris-file-extension)$")
    set(VCPKG_C_FLAGS "-fsanitize=address -fno-omit-frame-pointer")
    set(VCPKG_CXX_FLAGS "-fsanitize=address -fno-omit-frame-pointer")
    set(VCPKG_LINKER_FLAGS "-fsanitize=address")
endif()
