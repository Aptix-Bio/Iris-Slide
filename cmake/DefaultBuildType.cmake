# Copyright (c) 2026 Aptix Bio
#
# RTM Build_11 (ReleaseByDefault_47.2): a configure that names no build type builds Release under a
# single-config generator, so a plain `cmake -B build` is fully optimized (decided 2026-12-12 by the
# maintainer). With Unix Makefiles or Ninja and no CMAKE_BUILD_TYPE, CMake adds no optimization flag and
# `cmake --build --config Release` does not change that, so the encoder ran at -O0, 4.8x slower on a whole
# slide. A multi-config generator (Xcode, Visual Studio, Ninja Multi-Config) picks its configuration at
# build time and is left alone, as is a build type given on the command line, in a preset or in the
# CMAKE_BUILD_TYPE environment variable. CMakeLists.txt calls this at the top level only, after project(),
# so a parent project that adds Iris-Slide keeps its own choice.
function(iris_slide_default_build_type)
    get_property(is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(is_multi_config OR CMAKE_BUILD_TYPE)
        return()
    endif()
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, RelWithDebInfo or MinSizeRel; Release when none is given" FORCE)
    message(STATUS "Iris-Slide: no CMAKE_BUILD_TYPE given, so building Release, fully optimized; -DCMAKE_BUILD_TYPE=Debug for a debug build")
endfunction()
