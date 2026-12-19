# Copyright (c) 2026 Aptix Bio
#
# StubsCurrent_15.7 (RTM Bindings_02): the committed stubs under python/Iris/ are what the
# python_stubs target generates from the installed modules today, byte for byte, so a binding
# changed without its stubs, or a stub edited by hand, fails as the python_stubs_current test.
#
#   cmake -DPYTHON=<interpreter> -DSOURCE=<repository>/python -DOUT=<scratch folder>
#         -DREQUIREMENTS=<repository>/python/requirements-ci.txt -P scripts/check_python_stubs.cmake
#
# Needs: the modules installed into PYTHON's environment (cmake --install first) and
# pybind11-stubgen at REQUIREMENTS' pinned version, since another version writes other text.
cmake_minimum_required(VERSION 3.27)
foreach(variable PYTHON SOURCE OUT REQUIREMENTS)
    if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
        message(FATAL_ERROR "check_python_stubs.cmake needs -D${variable}=")
    endif()
endforeach()

# The generator's version first: a mismatch would show as a diff of every stub instead of its cause.
file(STRINGS "${REQUIREMENTS}" pin REGEX "^pybind11-stubgen==")
string(REGEX MATCH "==([0-9A-Za-z.]+)" matched "${pin}")
set(pinned "${CMAKE_MATCH_1}")
if(pinned STREQUAL "")
    message(FATAL_ERROR "${REQUIREMENTS} pins no pybind11-stubgen version")
endif()
execute_process(COMMAND "${PYTHON}" -I -c "import importlib.metadata as m; print(m.version('pybind11-stubgen'))"
                OUTPUT_VARIABLE found OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE asked)
if(NOT asked EQUAL 0 OR NOT found STREQUAL pinned)
    message(FATAL_ERROR "pybind11-stubgen in ${PYTHON}'s environment is '${found}'; ${REQUIREMENTS} pins ${pinned}")
endif()

# The modules python_stubs generates (CMakeLists.txt), into a clean folder.
file(REMOVE_RECURSE "${OUT}")
foreach(module Iris.Encoder.encoder Iris.iris_core Iris.Slide)
    execute_process(COMMAND "${PYTHON}" -m pybind11_stubgen ${module} -o "${OUT}"
                    RESULT_VARIABLE generated OUTPUT_QUIET ERROR_VARIABLE diagnostics)
    if(NOT generated EQUAL 0)
        message(FATAL_ERROR "pybind11-stubgen ${module} failed (${generated}); is the module installed?\n${diagnostics}")
    endif()
endforeach()
file(GLOB_RECURSE stubs RELATIVE "${OUT}" "${OUT}/*.pyi")
if(NOT stubs)
    message(FATAL_ERROR "pybind11-stubgen wrote no stubs into ${OUT}")
endif()
set(stale "")
foreach(stub IN LISTS stubs)
    if(NOT EXISTS "${SOURCE}/${stub}")
        list(APPEND stale "python/${stub} (not committed)")
        continue()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}/${stub}" "${SOURCE}/${stub}" RESULT_VARIABLE differs)
    if(NOT differs EQUAL 0)
        list(APPEND stale "python/${stub}")
    endif()
endforeach()
if(stale)
    list(JOIN stale "\n  " named)
    message(FATAL_ERROR "the committed stubs differ from the installed modules':\n  ${named}\n"
                        "Regenerate them: cmake --install <build>, then cmake --build <build> --target python_stubs")
endif()
list(LENGTH stubs count)
message(STATUS "${count} stubs match the installed modules")
