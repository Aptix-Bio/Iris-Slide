# Copyright (c) 2026 Aptix Bio
#
# DecodeGoldens_30 (RTM Testing_05): fetches the decode goldens tests/decode_goldens.cmake pins
# into DEST, each checked against its pinned size and SHA-256. A file already in DEST with its
# pinned hash is kept, so a folder CI restored from its cache costs no download. A download is
# written beside its target and renamed into place once its hash is checked, so an interrupted
# fetch leaves no file that looks complete. Any failure names the file, the URL and what differed.
# A download is bounded in time; its size is checked once it is written, before anything reads it.
# The host's bot protection refuses a client with no User-Agent of its own, so one is sent.
#
# It is the one `file(DOWNLOAD)` in this repository, and it runs as a test, so a
# configure stays offline (PIPELINE.md rule 1 and rule 11).
#
# Usage: cmake -DDEST=<folder> [-DPINS=<pins file>] [-DURL=<base URL>] -P scripts/fetch_decode_goldens.cmake
# PINS and URL replace tests/decode_goldens.cmake's list and host, for the script's own tests
# (tools/tests/test_ci_scripts.py).
cmake_minimum_required(VERSION 3.27)
if(NOT DEST)
    message(FATAL_ERROR "fetch_decode_goldens: DEST, the folder to fetch into, is not set")
endif()
if(NOT PINS)
    set(PINS "${CMAKE_CURRENT_LIST_DIR}/../tests/decode_goldens.cmake")
endif()
include("${PINS}")
if(URL)
    set(DECODE_GOLDENS_URL "${URL}")
endif()

set(errors "")
foreach(entry IN LISTS DECODE_GOLDENS)
    string(REPLACE "|" ";" fields "${entry}")
    list(GET fields 0 path)
    list(GET fields 1 bytes)
    list(GET fields 2 sha256)
    set(target "${DEST}/${path}")
    if(EXISTS "${target}")
        file(SHA256 "${target}" have)
        if(have STREQUAL sha256)
            continue()
        endif()
    endif()
    get_filename_component(folder "${target}" DIRECTORY)
    file(MAKE_DIRECTORY "${folder}")
    set(partial "${target}.partial")
    file(DOWNLOAD "${DECODE_GOLDENS_URL}/${path}" "${partial}"
         STATUS status TLS_VERIFY ON INACTIVITY_TIMEOUT 60 TIMEOUT 600
         HTTPHEADER "User-Agent: Iris-Slide-tests")
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        list(GET status 1 reason)
        list(APPEND errors "${path}: ${DECODE_GOLDENS_URL}/${path} did not download (${reason})")
        file(REMOVE "${partial}")
        continue()
    endif()
    file(SIZE "${partial}" got_bytes)
    file(SHA256 "${partial}" got)
    if(NOT got_bytes EQUAL bytes OR NOT got STREQUAL sha256)
        list(APPEND errors "${path}: ${got_bytes} bytes, SHA-256 ${got}, where ${bytes} bytes and ${sha256} are pinned")
        file(REMOVE "${partial}")
        continue()
    endif()
    file(RENAME "${partial}" "${target}")
    message(STATUS "fetched ${path} (${bytes} bytes)")
endforeach()
if(errors)
    list(JOIN errors "\n  " text)
    message(FATAL_ERROR "fetch_decode_goldens:\n  ${text}")
endif()
