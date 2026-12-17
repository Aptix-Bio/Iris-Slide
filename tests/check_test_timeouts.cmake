# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_01 (TestsCapped_45.30): every test this build registers stops within LIMIT seconds, so a test that hangs
# fails by its timeout in minutes instead of holding a run for ctest's default of 1,500 seconds (decided 2026-12-12 by
# the maintainer: 3 minutes a test). It lists the tests with ctest's own JSON (`--show-only=json-v1`), the Catch2 cases
# it discovered included, and fails naming each test with no TIMEOUT or one above LIMIT.
#
# Needs: CTEST (the ctest program), BUILD (the build folder) and LIMIT (seconds), from tests/CMakeLists.txt.
foreach(variable CTEST BUILD LIMIT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "check_test_timeouts.cmake needs ${variable}")
    endif()
endforeach()

execute_process(COMMAND "${CTEST}" --test-dir "${BUILD}" --show-only=json-v1
                OUTPUT_VARIABLE listing RESULT_VARIABLE listed ERROR_VARIABLE listing_error)
if(NOT listed EQUAL 0)
    message(FATAL_ERROR "ctest could not list the tests (${listed}): ${listing_error}")
endif()

# The TIMEOUT test number `index` of the listing sets, into `out`; empty where it sets none.
function(test_timeout index out)
    set(timeout "")
    string(JSON property_count ERROR_VARIABLE no_properties LENGTH "${listing}" tests ${index} properties)
    if(no_properties OR property_count EQUAL 0)
        set(${out} "" PARENT_SCOPE)
        return()
    endif()
    math(EXPR last_property "${property_count} - 1")
    foreach(property RANGE ${last_property})
        string(JSON property_name GET "${listing}" tests ${index} properties ${property} name)
        if(property_name STREQUAL "TIMEOUT")
            string(JSON timeout GET "${listing}" tests ${index} properties ${property} value)
        endif()
    endforeach()
    set(${out} "${timeout}" PARENT_SCOPE)
endfunction()

string(JSON test_count LENGTH "${listing}" tests)
set(uncapped "")
math(EXPR last "${test_count} - 1")
foreach(index RANGE ${last})
    string(JSON name GET "${listing}" tests ${index} name)
    test_timeout(${index} timeout)
    if(timeout STREQUAL "" OR timeout GREATER LIMIT)
        list(APPEND uncapped "${name} (timeout ${timeout})")
    endif()
endforeach()

list(LENGTH uncapped uncapped_count)
if(uncapped_count GREATER 0)
    list(JOIN uncapped "\n  " shown)
    message(FATAL_ERROR "${uncapped_count} of ${test_count} tests have no timeout of at most ${LIMIT} seconds:\n  ${shown}")
endif()
message(STATUS "all ${test_count} tests stop within ${LIMIT} seconds")
