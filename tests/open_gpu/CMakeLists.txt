# Copyright (c) 2026 Aptix Bio
#
# RTM Build_13 (VulkanBasePinned_48.9): a project of no source configured through cmake/OpenGpu.cmake, printing whether
# the encoder carries src/video-ext/; the open_gpu_* tests in tests/CMakeLists.txt configure it fresh with the option
# on, off, and on beside a parent build's device. Run as:
#   cmake --fresh -S tests/open_gpu -B <dir> -DIRIS_SLIDE_SOURCE=<this repository> [-DIRIS_SLIDE_OPEN_GPU=OFF]
#         [-DIRIS_SLIDE_DEVICE_CMAKE=<a file>]
cmake_minimum_required(VERSION 3.27)
project(IrisSlideOpenGpu LANGUAGES NONE)
set(IRIS_BUILD_ENCODER ON)
option(IRIS_SLIDE_OPEN_GPU "The open build's Vulkan video AV1 encode (src/video-ext/)" ON)
include("${IRIS_SLIDE_SOURCE}/cmake/OpenGpu.cmake")
iris_slide_video_ext(video_ext)
message(STATUS "Iris-Slide's video extension: ${video_ext}")
