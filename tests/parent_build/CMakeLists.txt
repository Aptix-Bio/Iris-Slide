# Copyright (c) 2026 Aptix Bio
#
# RTM Build_09
# ParentBuild_34.4: a parent project that adds Iris-Slide after defining irisheaders_SOURCE_DIR and
# making IFE's target IrisFileExtensionStatic, as one that builds both from source does, but without
# making Iris::IrisHeaders. Iris-Slide takes the parent's Iris-Headers and IFE in place of its ports,
# so its configure fails naming the target it lacks (the parent_build_names_its_target test in
# tests/CMakeLists.txt expects that message). Run as:
#   cmake -S tests/parent_build -B <dir> -DIRIS_SLIDE_SOURCE=<this repository>
cmake_minimum_required(VERSION 3.27)
project(IrisSlideParentBuild LANGUAGES CXX)
set(irisheaders_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}")
add_library(IrisFileExtensionStatic INTERFACE)
set(IRIS_BUILD_SHARED OFF)
set(IRIS_BUILD_ENCODER OFF)
add_subdirectory("${IRIS_SLIDE_SOURCE}" iris-slide)
