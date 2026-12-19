# Copyright (c) 2026 Aptix Bio
#
# RTM Encode_31 (EncodeProgressPrint_45.35): IrisSlideEncoder (EXE) prints what it encodes, its progress with the time
# elapsed and remaining, and the time the whole encode took (decided 2026-12-12 by the maintainer, as Iris-Codec's
# command printed them). Its output here is a pipe, as in CI or a log: the progress is printed as whole lines, with
# no terminal control. It encodes the decode goldens' 8 x 8 source (GOLDENS) into OUT, JPEG tiles and no model, so
# the encode is quick.
#
# Usage: cmake -DEXE=<IrisSlideEncoder> -DGOLDENS=<folder> -DOUT=<folder> -P tests/cli_progress.cmake
cmake_minimum_required(VERSION 3.27)
foreach(variable EXE GOLDENS OUT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "cli_progress.cmake needs ${variable}")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${EXE}" -s "${GOLDENS}/src/grid_8x8/grid_8x8.dcm" -o "${OUT}" -e jpeg --model none
                RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "IrisSlideEncoder exited ${code}:\n${out}${err}")
endif()
set(missing "")
# Each line the output must hold, as a regular expression: what is encoded, a progress line, and the time taken.
foreach(expected "Encoding [^\n]*grid_8x8\\.dcm to [^\n]*grid_8x8\\.jpeg\\.iris"
                 "\\] +[0-9]+\\.[0-9]% +[0-9]+:[0-9][0-9] elapsed, ([0-9]+:[0-9][0-9]|--:--) remaining"
                 "Wrote [^\n]*grid_8x8\\.jpeg\\.iris in [0-9]+:[0-9][0-9] \\([0-9]+\\.[0-9] s\\)")
    if(NOT out MATCHES "${expected}")
        string(APPEND missing "\n  ${expected}")
    endif()
endforeach()
string(ASCII 27 escape)   # the first byte of a terminal control sequence
string(FIND "${out}" "${escape}" escape_at)
if(NOT escape_at EQUAL -1)
    string(APPEND missing "\n  no terminal control in a pipe's output")
endif()
if(missing)
    message(FATAL_ERROR "IrisSlideEncoder's output has no match for:${missing}\nIt printed:\n${out}")
endif()
message(STATUS "the encode printed what it encodes, its progress and its time")
