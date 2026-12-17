# Copyright (c) 2026 Aptix Bio
#
# RTM Build_13 (VulkanBasePinned_48.9, ARCHITECTURE D49): whether the encoder carries src/video-ext/, the open build's
# AV1 encode through Vulkan video on a device vk-bootstrap makes. IRIS_SLIDE_OPEN_GPU asks for it, on by default. A
# build that names a parent build's device (IRIS_SLIDE_DEVICE_CMAKE) leaves it out and says why, so the open Vulkan base
# and the parent's are never linked into one binary (decided 2026-12-17 by the maintainer). CMakeLists.txt calls this
# before project(), since the manifest's open-gpu feature follows it.
function(iris_slide_video_ext result)
    set(${result} OFF PARENT_SCOPE)
    if(NOT IRIS_SLIDE_OPEN_GPU OR NOT IRIS_BUILD_ENCODER)
        return()
    endif()
    if(IRIS_SLIDE_DEVICE_CMAKE)
        message(STATUS "Iris-Slide: src/video-ext/ left out although IRIS_SLIDE_OPEN_GPU is on: IRIS_SLIDE_DEVICE_CMAKE "
                       "names a parent build's device (${IRIS_SLIDE_DEVICE_CMAKE}), and one Vulkan base is linked in a binary")
        return()
    endif()
    set(${result} ON PARENT_SCOPE)
endfunction()
