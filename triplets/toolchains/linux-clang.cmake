# Presets_1.2 (RTM Testing_02): the compiler of every port in a Linux sanitizer triplet (triplets/*-linux-tsan.cmake,
# *-linux-asan.cmake), Clang, then vcpkg's own Linux toolchain. The `tsan` and `asan` presets compile Iris-Slide with
# Clang too, so the ports and Iris-Slide link one sanitizer runtime, Clang's: a port compiled by GCC would bring GCC's,
# and the two runtimes do not mix. Naming the compiler here makes vcpkg detect it, so the packages' hash follows the
# Clang binary. vcpkg lists a triplet folder's files without recursing, so this folder is not read as triplets.
find_program(iris_slide_clang clang)
find_program(iris_slide_clangxx clang++)
if(NOT iris_slide_clang OR NOT iris_slide_clangxx)
    message(FATAL_ERROR "a Linux sanitizer triplet's ports are compiled by Clang, and PATH has "
                        "clang at \"${iris_slide_clang}\" and clang++ at \"${iris_slide_clangxx}\": install Clang")
endif()
set(CMAKE_C_COMPILER "${iris_slide_clang}")
set(CMAKE_CXX_COMPILER "${iris_slide_clangxx}")
# vcpkg's scripts/buildsystems/vcpkg.cmake includes this file in compiler detection, in the port's configure and in
# each try_compile, so the including file locates vcpkg's scripts folder two levels up (as
# toolchains/x64-windows-clang-cl.cmake does).
if(NOT CMAKE_PARENT_LIST_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$")
    message(FATAL_ERROR "linux-clang.cmake is chainloaded by vcpkg's scripts/buildsystems/vcpkg.cmake; "
                        "it was included by \"${CMAKE_PARENT_LIST_FILE}\"")
endif()
get_filename_component(vcpkg_scripts_dir "${CMAKE_PARENT_LIST_FILE}" DIRECTORY)
get_filename_component(vcpkg_scripts_dir "${vcpkg_scripts_dir}" DIRECTORY)
include("${vcpkg_scripts_dir}/toolchains/linux.cmake")
