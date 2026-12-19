# Copyright (c) 2026 Aptix Bio
#
# RTM Encode_12, Testing_05
# DecodeGoldens_30, Av1CrossArchitecture_27.6: the command-line encoder (EXE) encodes the decode
# goldens' two sources (GOLDENS, the fetch test's folder) into OUT as the goldens were made, on every
# core (a file does not depend on its worker count, D24), and each file's SHA-256 is compared with
# what tests/decode_goldens_pins.cmake pins for this build and CPU path (PLATFORM,
# <system>-<processor>-<compiler>). A cell with no pins fails naming every hash its encode gave, so
# a new cell's pins come from a run. ENCODES selects the goldens encoded: `jpeg` the two JPEG files
# (a fraction of a second), `av1` the four AV1 files (27 s of one core, run on request).
#
# Usage: cmake -DEXE=<IrisSlideEncoder> -DGOLDENS=<folder> -DOUT=<folder> -DPLATFORM=<id> -DENCODES=<jpeg|av1> -P tests/encode_goldens_case.cmake
cmake_minimum_required(VERSION 3.27)
include("${CMAKE_CURRENT_LIST_DIR}/decode_goldens_pins.cmake")
foreach(variable EXE GOLDENS OUT PLATFORM ENCODES)
    if(NOT ${variable})
        message(FATAL_ERROR "encode_goldens_case: ${variable} is not set")
    endif()
endforeach()

# <golden path>|<source>|<encoding>|<layer step>, as the goldens were made.
set(encodes
    "iris/grid_8x8.jpeg.iris|src/grid_8x8/grid_8x8.dcm|jpeg|2"
    "iris/grid_8x8.av1.iris|src/grid_8x8/grid_8x8.dcm|av1|2"
    "iris/grid_8x8_z5.av1.iris|src/grid_8x8_z5/grid_8x8_z5.dcm|av1|2"
    "iris/step4/grid_8x8.jpeg.iris|src/grid_8x8/grid_8x8.dcm|jpeg|4"
    "iris/step4/grid_8x8.av1.iris|src/grid_8x8/grid_8x8.dcm|av1|4"
    "iris/step4/grid_8x8_z5.av1.iris|src/grid_8x8_z5/grid_8x8_z5.dcm|av1|4")

# The SHA-256 DECODE_GOLDEN_ENCODES pins for @golden on PLATFORM, into @out; empty when none is pinned.
function(pinned_hash golden out)
    set(prefix "${PLATFORM}|${golden}|")
    string(LENGTH "${prefix}" length)
    foreach(pin IN LISTS DECODE_GOLDEN_ENCODES)
        string(FIND "${pin}" "${prefix}" at)
        if(at EQUAL 0)
            string(SUBSTRING "${pin}" ${length} -1 hash)
            set(${out} "${hash}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${out} "" PARENT_SCOPE)
endfunction()

if(NOT ENCODES STREQUAL "jpeg" AND NOT ENCODES STREQUAL "av1")
    message(FATAL_ERROR "encode_goldens_case: ENCODES is \"${ENCODES}\"; it takes jpeg or av1")
endif()
set(chosen "")
set(got "")
set(differ "")
set(pinned 0)
foreach(entry IN LISTS encodes)
    string(REPLACE "|" ";" fields "${entry}")
    list(GET fields 0 golden)
    list(GET fields 1 source)
    list(GET fields 2 encoding)
    list(GET fields 3 step)
    if(NOT encoding STREQUAL ENCODES)
        continue()
    endif()
    list(APPEND chosen "${entry}")
    get_filename_component(folder "${OUT}/${golden}" DIRECTORY)
    file(REMOVE "${OUT}/${golden}")
    file(MAKE_DIRECTORY "${folder}")
    # The goldens carry no cipher (EncoderTakesNetwork_32.5): their bytes are the tiles' alone, as
    # pinned. Their quality is named, 90, so the command's own default (80 since CommandDefaults_45.34) leaves them
    # as pinned.
    execute_process(COMMAND "${EXE}" -s "${GOLDENS}/${source}" -o "${folder}" -e ${encoding} -q 90 --layer-step ${step} --model none --tier cpu
                    RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT code EQUAL 0 OR NOT EXISTS "${OUT}/${golden}")
        message(FATAL_ERROR "IrisSlideEncoder did not write ${golden} (exit ${code}):\n${out}${err}")
    endif()
    file(SHA256 "${OUT}/${golden}" sha256)
    string(APPEND got "\n    \"${PLATFORM}|${golden}|${sha256}\"")
    pinned_hash("${golden}" pin)
    if(pin)
        math(EXPR pinned "${pinned} + 1")
    endif()
    if(pin AND NOT pin STREQUAL sha256)
        string(APPEND differ "\n  ${golden}: ${sha256}, where ${pin} is pinned")
    endif()
endforeach()
list(LENGTH chosen count)
if(NOT pinned EQUAL count)
    message(FATAL_ERROR "encode_goldens_case: ${PLATFORM} has ${pinned} of ${count} encodes pinned in "
                        "tests/decode_goldens_pins.cmake; this build's encodes are:${got}")
endif()
if(differ)
    message(FATAL_ERROR "encode_goldens_case: ${PLATFORM}'s encodes differ from their pins:${differ}")
endif()
message(STATUS "encode_goldens_case: ${PLATFORM}, ${count} encodes equal their pins")
