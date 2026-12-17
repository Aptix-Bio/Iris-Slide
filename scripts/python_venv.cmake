# Copyright (c) 2026 Aptix Bio
#
# StubsCurrent_15.7 (RTM Bindings_02): the ci-python preset's virtual environment, made with the
# interpreter on PATH (CI pins it with actions/setup-python, PIPELINE.md rule 13) and filled from
# python/requirements-ci.txt.
#
#   cmake -DDEST=build/ci-python-venv -DREQUIREMENTS=python/requirements-ci.txt -P scripts/python_venv.cmake
#
# Needs: python3 (or python) 3.11 or later on PATH, and network access to PyPI. DEST is made if
# absent and filled again if present; a run that cannot make or fill it fails naming the step.
cmake_minimum_required(VERSION 3.27)
foreach(variable DEST REQUIREMENTS)
    if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
        message(FATAL_ERROR "python_venv.cmake needs -D${variable}=")
    endif()
endforeach()
if(NOT EXISTS "${REQUIREMENTS}")
    message(FATAL_ERROR "the requirements file ${REQUIREMENTS} does not exist")
endif()
find_program(PYTHON NAMES python3 python REQUIRED)
execute_process(COMMAND "${PYTHON}" -m venv "${DEST}" RESULT_VARIABLE made)
if(NOT made EQUAL 0)
    message(FATAL_ERROR "${PYTHON} -m venv ${DEST} failed (${made})")
endif()
# A venv's interpreter is bin/python on Linux and macOS and Scripts/python.exe on Windows.
if(CMAKE_HOST_WIN32)
    set(venv_python "${DEST}/Scripts/python.exe")
else()
    set(venv_python "${DEST}/bin/python")
endif()
execute_process(COMMAND "${venv_python}" -m pip install --quiet --disable-pip-version-check --require-hashes -r "${REQUIREMENTS}"
                RESULT_VARIABLE installed)
if(NOT installed EQUAL 0)
    message(FATAL_ERROR "${venv_python} -m pip install -r ${REQUIREMENTS} failed (${installed})")
endif()
message(STATUS "${DEST} holds ${REQUIREMENTS}'s packages")
