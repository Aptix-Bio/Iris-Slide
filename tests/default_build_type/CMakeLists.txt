# Copyright (c) 2026 Aptix Bio
#
# RTM Build_11 (ReleaseByDefault_47.2): a project of no source configured through
# cmake/DefaultBuildType.cmake, printing the build type it ends with; the default_build_type_* tests in
# tests/CMakeLists.txt configure it fresh with and without a build type and with a multi-config
# generator. Run as:
#   cmake --fresh -S tests/default_build_type -B <dir> -DIRIS_SLIDE_SOURCE=<this repository>
cmake_minimum_required(VERSION 3.27)
project(IrisSlideDefaultBuildType LANGUAGES NONE)
include("${IRIS_SLIDE_SOURCE}/cmake/DefaultBuildType.cmake")
iris_slide_default_build_type()
message(STATUS "Iris-Slide's build type: '${CMAKE_BUILD_TYPE}'")
