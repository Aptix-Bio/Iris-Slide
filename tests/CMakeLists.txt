# The library's tests (TestHarness_1; RTM Testing_01). The test executable compiles the
# library's objects with the library's own settings, so a test reaches the private codec
# context (src/IrisSlideContext.hpp) that every tile decode goes through. With the encoder
# built, it compiles the encoder's sources too, so a test runs an encode end to end.
find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)

add_executable(
    IrisSlideTests
    $<TARGET_OBJECTS:IrisSlideLib>
    tile_encoding_test.cpp
    ife_read_results_test.cpp
)
set(test_dependencies ${IrisSlideDependencies})
if (IRIS_BUILD_ENCODER)
    target_sources(IrisSlideTests PRIVATE ${IrisSlideEncoderSources}
                   source_codec_test.cpp openjpeg_frames_test.cpp jpeg_frames_test.cpp
                   local_slides_test.cpp dicom_series_test.cpp
                   retile_test.cpp reduce_test.cpp encoder_rewrite_test.cpp
                   dicom_frames_test.cpp dicom_source_test.cpp av1_tiles_test.cpp memory_pressure_test.cpp
                   decode_goldens_test.cpp)
    # RTM Encode_13: dav1d decodes the encoder's AV1 tiles back (ARCHITECTURE D22), through the
    # CMake config its overlay port adds (ports/dav1d).
    find_package(unofficial-dav1d CONFIG REQUIRED)
    set(test_dependencies ${IrisSlideEncoderDependencies} unofficial::dav1d::dav1d)
endif()
iris_slide_compile_settings(IrisSlideTests)
iris_slide_optimise_kernels()
target_link_libraries(
    IrisSlideTests
    PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
    PRIVATE ${test_dependencies} Catch2::Catch2WithMain
)
catch_discover_tests(IrisSlideTests)
# RTM Encode_09
# CommandLine_24.13: the command line refuses what it cannot convert by name, before any encode:
# exit code 2 for an argument, 1 for an encode that fails, 0 for --help; each case checks the
# code and the message (cli_case.cmake).
if (IRIS_BUILD_ENCODER)
    set(cli_cases
        "help|--help|0|encodes a whole-slide image"
        "quality_too_large|-s,absent.dcm,-q,65626|2|quality 65626 is above 65535"
        "budget_not_a_number|-s,absent.dcm,--memory-budget,2abc|2|memory budget \"2abc\""
        "budget_too_large|-s,absent.dcm,--memory-budget,1e30|2|is above 2\\^64 bytes"
        "subsampling_unknown|-s,absent.dcm,--subsampling,411|2|subsampling \"411\""
        "encoding_unknown|-s,absent.dcm,--encoding,webp|2|encoding \"webp\""
        "av1_chroma_refused|-s,absent.dcm,-e,av1,--subsampling,444|1|AV1 tiles are 4:2:0"
        "av1_default_chroma|-s,absent.dcm,-e,av1|1|absent.dcm is not a file"
        "effort_out_of_range|-s,absent.dcm,-e,av1,--effort,7|1|effort 7 is outside 0-6"
        "jpeg_effort_refused|-s,absent.dcm,--effort,3|1|effort 3 is refused for TILE_ENCODING_JPEG"
        "argument_unknown|-s,absent.dcm,--colour,red|2|unknown argument \"--colour\""
        "source_missing|-q,90|2|a source slide is needed"
        "source_absent|-s,absent.dcm|1|absent.dcm is not a file")
    foreach(case IN LISTS cli_cases)
        string(REPLACE "|" ";" fields "${case}")
        list(GET fields 0 name)
        list(GET fields 1 arguments)
        list(GET fields 2 code)
        list(GET fields 3 expected)
        add_test(NAME cli_${name}
                 COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideEncoder> -DARGUMENTS=${arguments}
                         -DCODE=${code} -DEXPECT=${expected} -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_case.cmake)
    endforeach()
endif()
# RTM Testing_01
# LocalSlidesOptIn_22.10 (decided 2026-11-27): the tests on the maintainer's own slides decode and
# encode whole real slides (a minute or more), so they are hidden from the default run ([.local])
# and run together as one test labelled "local": ctest --preset local.
if (IRIS_BUILD_ENCODER)
    add_test(NAME local_slides COMMAND IrisSlideTests "[local]")
    set_tests_properties(local_slides PROPERTIES LABELS local)
endif()
# RTM Testing_05, Encode_12
# DecodeGoldens_30: the hosted decode goldens (decode_goldens.cmake), fetched into the build folder
# by the `decode_goldens_fetch` test, which the two tests reading them need (FIXTURES_REQUIRED), so
# a plain `ctest` fetches first and a folder CI restored from its cache costs no download. The
# decode test reads every golden ([.goldens], hidden from the discovered tests, as [.local] is); the
# encode test compares this build's encodes of the goldens' sources with their pins.
if (IRIS_BUILD_ENCODER)
    set(IRIS_SLIDE_GOLDENS "${CMAKE_BINARY_DIR}/goldens")
    target_compile_definitions(IrisSlideTests PRIVATE IRIS_SLIDE_GOLDENS="${IRIS_SLIDE_GOLDENS}")
    # The decoded-pixel pins, generated from decode_goldens_pins.cmake so they are written once.
    include(${CMAKE_CURRENT_SOURCE_DIR}/decode_goldens_pins.cmake)
    set(pins "")
    list(LENGTH DECODE_GOLDEN_PIXELS pin_count)
    foreach(pin IN LISTS DECODE_GOLDEN_PIXELS)
        string(APPEND pins "    \"${pin}\",\n")
    endforeach()
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/decode_goldens_pins.hpp
         CONTENT "// Generated from tests/decode_goldens_pins.cmake's DECODE_GOLDEN_PIXELS; edit that file.\n#pragma once\n#include <array>\n#include <string_view>\ninline constexpr std::array<std::string_view, ${pin_count}> DECODE_GOLDEN_PIXELS {\n${pins}};\n")
    target_include_directories(IrisSlideTests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME decode_goldens_fetch
             COMMAND ${CMAKE_COMMAND} -DDEST=${IRIS_SLIDE_GOLDENS} -P ${PROJECT_SOURCE_DIR}/scripts/fetch_decode_goldens.cmake)
    set_tests_properties(decode_goldens_fetch PROPERTIES FIXTURES_SETUP decode_goldens)
    add_test(NAME decode_goldens COMMAND IrisSlideTests "[goldens]")
    add_test(NAME encode_goldens
             COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideEncoder> -DGOLDENS=${IRIS_SLIDE_GOLDENS}
                     -DOUT=${CMAKE_CURRENT_BINARY_DIR}/encode_goldens
                     -DPLATFORM=${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}-${CMAKE_CXX_COMPILER_ID}
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/encode_goldens_case.cmake)
    set_tests_properties(decode_goldens encode_goldens PROPERTIES FIXTURES_REQUIRED decode_goldens)
    set_tests_properties(decode_goldens_fetch decode_goldens PROPERTIES LABELS Testing_05)
    set_tests_properties(encode_goldens PROPERTIES LABELS Encode_12)
endif()
# RTM Testing_01
# LocalSlideInputs_22.6: the folder of the maintainer's own slides the local-slide
# tests read, decided 2026-11-27. No slide enters the repository; unset, those tests fail by name.
set(IRIS_SLIDE_TEST_SLIDES "" CACHE PATH "Folder of DICOM slides the local-slide tests read")
if (IRIS_SLIDE_TEST_SLIDES)
    target_compile_definitions(IrisSlideTests PRIVATE IRIS_SLIDE_TEST_SLIDES="${IRIS_SLIDE_TEST_SLIDES}")
endif()
