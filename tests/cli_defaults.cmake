# Copyright (c) 2026 Aptix Bio
#
# RTM Encode_30 (CommandDefaults_45.34): IrisSlideEncoder (EXE) given a source alone encodes AV1 tiles at quality 80
# and writes the slide's cipher, the trained reference model (decided 2026-12-12 by the maintainer). It encodes the
# decode goldens' 8 x 8 source (GOLDENS) into OUT and reads the three facts back from the encode's log, which names
# the encoding and the quality, and scores the network only when a model was trained and written in the cipher.
#
# Usage: cmake -DEXE=<IrisSlideEncoder> -DGOLDENS=<folder> -DOUT=<folder> -P tests/cli_defaults.cmake
foreach(variable EXE GOLDENS OUT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "cli_defaults.cmake needs ${variable}")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${EXE}" -s "${GOLDENS}/src/grid_8x8/grid_8x8.dcm" -o "${OUT}"
                RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "IrisSlideEncoder with a source alone exited ${code}:\n${out}${err}")
endif()
file(GLOB logs "${OUT}/*.log")
list(LENGTH logs log_count)
if(NOT log_count EQUAL 1)
    file(GLOB written "${OUT}/*")
    message(FATAL_ERROR "IrisSlideEncoder wrote ${log_count} logs where one is expected: ${written}")
endif()
file(READ "${logs}" log)
set(missing "")
foreach(line "encoding = av1" "quality = 80" "network_psnr_db = ")
    string(FIND "${log}" "${line}" at)
    if(at EQUAL -1)
        list(APPEND missing "\"${line}\"")
    endif()
endforeach()
if(missing)
    list(JOIN missing ", " shown)
    message(FATAL_ERROR "the encode's log (${logs}) has no ${shown}:\n${log}")
endif()
message(STATUS "a source alone encodes AV1 at quality 80 with the slide's cipher")
