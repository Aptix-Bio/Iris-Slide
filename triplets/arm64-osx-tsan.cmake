# Copyright (c) 2026 Aptix Bio
#
# Presets_1.2 (RTM Testing_02): the `tsan` preset's triplet, arm64-osx (triplets/arm64-osx.cmake) with ThreadSanitizer
# on the ports whose layout or races matter to it.
# - abseil, protobuf, utf8-range and onnx: under ThreadSanitizer protobuf's headers add a member to every generated
#   message (google/protobuf/port_def.inc, PROTOBUF_TSAN_DECLARE_MEMBER), so a message compiled into Iris-Slide's
#   sanitized code is larger than the same message compiled into an uninstrumented ONNX library, and the linker keeps
#   one of the two allocators: code built one way then writes past an allocation the other made. Compiled the same
#   way, both sides agree.
# - iris-headers and iris-file-extension: the queue, the thread pool and the parser that Iris-Slide's threads share,
#   so a race inside them is reported.
# - volk and vk-bootstrap: the Vulkan loader's function pointers, which each library keeps for the process and the
#   video device's threads share (src/video-ext/, ARCHITECTURE D49), so a race on them is reported.
# Every other port stays uninstrumented, since its races cannot reach Iris-Slide's state and its speed keeps the
# encodes in the tests within their timeout.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
if(PORT MATCHES "^(abseil|protobuf|utf8-range|onnx|iris-headers|iris-file-extension|volk|vk-bootstrap)$")
    set(VCPKG_C_FLAGS "-fsanitize=thread")
    set(VCPKG_CXX_FLAGS "-fsanitize=thread")
    set(VCPKG_LINKER_FLAGS "-fsanitize=thread")
endif()
