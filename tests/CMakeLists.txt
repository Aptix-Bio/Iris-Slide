# Copyright (c) 2026 Aptix Bio
#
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
    rans_test.cpp
    cipher_test.cpp
    byte_order_index_test.cpp
    fetch_plan_test.cpp
    remote_header_test.cpp
)
set(test_dependencies ${IrisSlideDependencies})
if (IRIS_BUILD_ENCODER)
    target_sources(IrisSlideTests PRIVATE ${IrisSlideEncoderSources}
                   source_codec_test.cpp openjpeg_frames_test.cpp jpeg_frames_test.cpp
                   local_slides_test.cpp dicom_series_test.cpp
                   retile_test.cpp reduce_test.cpp encoder_rewrite_test.cpp
                   dicom_frames_test.cpp dicom_source_test.cpp av1_tiles_test.cpp av1_decode_test.cpp tile_read_test.cpp memory_pressure_test.cpp
                   decode_goldens_test.cpp encoder_cipher_test.cpp fidelity_test.cpp
                   model_test.cpp codebook_test.cpp phantom_test.cpp simd_tensor_test.cpp encode_header_test.cpp encode_tier_test.cpp
                   # RTM Decode_15: Iris-HTJ2K's kernels, from its package, against OpenJPEG (AgainstOpenJpeg_46.1)
                   htj2k_openjpeg_test.cpp)
    set(test_dependencies ${IrisSlideEncoderDependencies} Iris::Htj2k)
    # RTM Encode_41 (VulkanBasePinned_48.9): the open build's Vulkan video device, where the encoder carries it.
    iris_slide_video_ext_settings(IrisSlideTests)
    if (IRIS_SLIDE_VIDEO_EXT)
        target_sources(IrisSlideTests PRIVATE video_device_test.cpp video_nv12_test.cpp)
        # RTM Decode_17: HTJ2K frames decoded on the vulkan tier's device, where the build carries Iris-HTJ2K's GPU stages.
        if (IRIS_SLIDE_USE_IRIS_HTJ2K)
            target_sources(IrisSlideTests PRIVATE video_frames_test.cpp)
        endif()
    endif()
    # OneUnitAbi_45.33: the one test translation unit that includes ONNX Runtime's headers.
    if (IRIS_SLIDE_ONNX_RUNTIME)
        target_sources(IrisSlideTests PRIVATE onnx_test_support.cpp)
    endif()
endif()
iris_slide_compile_settings(IrisSlideTests)
# The model and codebook without contraction here too, as the encoder compiles them (D40).
iris_slide_model_without_contraction()
iris_slide_optimize_kernels()
target_link_libraries(
    IrisSlideTests
    PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
    PRIVATE ${test_dependencies} Catch2::Catch2WithMain
)
# RTM Testing_01 (EncodeTestsCores_47.26): a case tagged [trains_reference_model] trains the reference model on its
# encode's 4 workers and keeps them busy (alone on Windows x64: 190.6 CPU-seconds in 50.6 s), so ctest is told it takes
# 4 processors. A parallel run then gives each the cores it uses, in place of four such cases on a 4-vCPU runner's 4
# cores, where each took four times as long and passed the 3-minute cap on Linux arm64 (PIPELINE.md rule 14).
catch_discover_tests(IrisSlideTests TEST_SPEC "[trains_reference_model]" PROPERTIES TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT} PROCESSORS 4)
catch_discover_tests(IrisSlideTests TEST_SPEC "~[trains_reference_model]" PROPERTIES TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})

# RTM Encode_29 (DeviceHooks_45.4): the encoder as a parent build that defines the device hook compiles it, the
# hook defined by the test (device_hooks_test.cpp) as a device whose inference completes from its own threads.
if (IRIS_BUILD_ENCODER)
    add_executable(IrisSlideDeviceHookTests $<TARGET_OBJECTS:IrisSlideLib> ${IrisSlideEncoderSources} device_hooks_test.cpp)
    iris_slide_compile_settings(IrisSlideDeviceHookTests)
    target_compile_definitions(IrisSlideDeviceHookTests PRIVATE IRIS_CORE_DEVICE_ACTIVE=1)
    iris_slide_video_ext_settings(IrisSlideDeviceHookTests)
    target_link_libraries(IrisSlideDeviceHookTests
        PRIVATE Iris::IrisHeaders IrisFileExtensionStatic
        PRIVATE ${IrisSlideEncoderDependencies} Catch2::Catch2WithMain)
    catch_discover_tests(IrisSlideDeviceHookTests PROPERTIES TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
endif()
# RTM Decode_16: the tests' Vulkan device (gpu_test_device.cpp) and Iris-HTJ2K's GPU stages on it, each held to its CPU
# kernel, under the Khronos validation layer: the Vulkan SDK's, added to the loader's search where VULKAN_SDK names one.
# The library makes no GPU device (ARCHITECTURE D48), so the device is built here alone.
if (IRIS_BUILD_ENCODER AND IRIS_SLIDE_GPU_TESTS AND IRIS_SLIDE_USE_IRIS_HTJ2K)
    add_executable(IrisSlideGpuDeviceTests gpu_test_device.cpp gpu_device_test.cpp)
    iris_slide_compile_settings(IrisSlideGpuDeviceTests)
    target_link_libraries(IrisSlideGpuDeviceTests PRIVATE Iris::Htj2k Iris::IrisHeaders Vulkan::Headers Catch2::Catch2WithMain)
    set(gpu_test_environment "")
    if (DEFINED ENV{VULKAN_SDK})
        file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" vulkan_sdk)
        set(gpu_test_environment "VK_ADD_LAYER_PATH=$<IF:$<PLATFORM_ID:Windows>,${vulkan_sdk}/Bin,${vulkan_sdk}/share/vulkan/explicit_layer.d>")
    endif()
    catch_discover_tests(IrisSlideGpuDeviceTests PROPERTIES ENVIRONMENT "${gpu_test_environment}" TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
    # The case with no driver, hidden from discovery, run with the loader pointed at a driver manifest that does not exist.
    set(no_driver "${CMAKE_CURRENT_BINARY_DIR}/no_such_driver.json")
    add_test(NAME "With no Vulkan driver the device is not made and a warning says why"
             COMMAND IrisSlideGpuDeviceTests "With no Vulkan driver the device is not made and a warning says why")
    set_tests_properties("With no Vulkan driver the device is not made and a warning says why" PROPERTIES
        ENVIRONMENT "VK_DRIVER_FILES=${no_driver};VK_ICD_FILENAMES=${no_driver}" TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
endif()
# RTM Encode_41 (VulkanBasePinned_48.9): the video device's refusal with no driver, the case hidden from discovery and
# run with the loader pointed at a driver manifest that does not exist, as the tests' device's case above is.
if (IRIS_SLIDE_VIDEO_EXT)
    set(no_video_driver "${CMAKE_CURRENT_BINARY_DIR}/no_such_driver.json")
    add_test(NAME "With no Vulkan driver the video device is refused naming why"
             COMMAND IrisSlideTests "With no Vulkan driver the video device is refused naming why")
    set_tests_properties("With no Vulkan driver the video device is refused naming why" PROPERTIES
        ENVIRONMENT "VK_DRIVER_FILES=${no_video_driver};VK_ICD_FILENAMES=${no_video_driver}" LABELS Encode_41)
    # RTM Encode_42 (ZeroCopyTiles_48.13): the GPU's RGB to NV12 against the CPU's, on a device made for compute alone,
    # where IRIS_SLIDE_GPU_TESTS asks for the tests that need a Vulkan driver.
    if (IRIS_SLIDE_GPU_TESTS)
        add_test(NAME "The GPU's NV12 of a tile read in place is the CPU's 4:2:0"
                 COMMAND IrisSlideTests "The GPU's NV12 of a tile read in place is the CPU's 4:2:0")
        set_tests_properties("The GPU's NV12 of a tile read in place is the CPU's 4:2:0" PROPERTIES
            LABELS Encode_42 TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
        # RTM Encode_40 (GpuEncodeTestsPlaced_48.12): the vulkan tier's stream, where a driver offers AV1 encode; the label
        # gpu-encode names the case a software driver cannot run.
        add_test(NAME "Vulkan video encodes a tile in D22's one-plane form at av1_qindex and the same bytes each run"
                 COMMAND IrisSlideTests "Vulkan video encodes a tile in D22's one-plane form at av1_qindex and the same bytes each run")
        set_tests_properties("Vulkan video encodes a tile in D22's one-plane form at av1_qindex and the same bytes each run"
            PROPERTIES LABELS "Encode_40;gpu-encode" TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
        # RTM Encode_45: the tier's reconstruction of a tile, against dav1d's decode of its stream.
        add_test(NAME "The vulkan tier's reconstruction of a tile is dav1d's decode of its stream"
                 COMMAND IrisSlideTests "The vulkan tier's reconstruction of a tile is dav1d's decode of its stream")
        set_tests_properties("The vulkan tier's reconstruction of a tile is dav1d's decode of its stream"
            PROPERTIES LABELS "Encode_45;gpu-encode" TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
        # RTM Decode_17 (OpenGpuVulkan_48.8): the golden source's HTJ2K frames on the vulkan tier's device, against the CPU's
        # decode and through an encode, where the build carries Iris-HTJ2K's GPU stages.
        if (IRIS_SLIDE_USE_IRIS_HTJ2K)
            foreach(case "Every golden source frame decoded on the vulkan tier's device is the CPU's decode byte for byte"
                         "An encode of HTJ2K frames on the vulkan tier decodes them on its device and its log names how many")
                add_test(NAME "${case}" COMMAND IrisSlideTests "${case}")
                set_tests_properties("${case}" PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS "Decode_17;gpu-encode"
                                     TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
            endforeach()
            # RTM Encode_42 (D49 amended 2026-12-18): a tile the device decoded is read from the arena's device copy.
            set(case "A tile the device decoded is encoded from the arena's device copy alone")
            add_test(NAME "${case}" COMMAND IrisSlideTests "${case}")
            set_tests_properties("${case}" PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS "Encode_42;gpu-encode"
                                 TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
        endif()
    endif()
endif()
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
        "jpeg_effort_refused|-s,absent.dcm,-e,jpeg,--effort,3|1|effort 3 is refused for TILE_ENCODING_JPEG"
        "write_order_unknown|-s,absent.dcm,--write-order,sideways|2|write order \"sideways\" is not row or completion"
        "argument_unknown|-s,absent.dcm,--color,red|2|unknown argument \"--color\""
        "source_missing|-q,90|2|a source slide is needed"
        "source_absent|-s,absent.dcm|1|absent.dcm is not a file"
        "model_unknown|-s,absent.dcm,--model,mlp|2|model \"mlp\" is not reference or none"
        "lambda_negative|-s,absent.dcm,--lambda,-1|2|lambda \"-1\" is not a number at least 0"
        "codebook_one|-s,absent.dcm,--codebook,1|1|a codebook of 1 entries"
        "validate_unknown|-s,absent.dcm,--validate,yes|2|validate \"yes\" is not on or off"
        "ssim_unknown|-s,absent.dcm,--ssim,yes|2|ssim \"yes\" is not on or off"
        # RTM Identity_07 (I2sOnCommandLine_32.19): a slide's I2S pairs from the command line, as Python takes them.
        "i2s_no_equals|-s,absent.dcm,--i2s,Manufacturer|2|--i2s takes KEY=VALUE, given \"Manufacturer\""
        "i2s_no_version|-s,absent.dcm,--i2s,Manufacturer=TEST|2|--i2s needs --i2s-version"
        "i2s_version_malformed|-s,absent.dcm,--i2s-version,one|2|--i2s-version takes MAJOR.MINOR, given \"one\""
        "i2s_taken|-s,absent.dcm,--i2s,Manufacturer=TEST,--i2s-version,0.1|1|absent.dcm is not a file")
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
    # RTM Encode_18
    # CipherStreamWriter_32.8: IrisSlideCipher refuses its arguments by name, as the encoder does.
    set(cipher_cli_cases
        "help|--help|0|appends a codec cipher"
        "model_missing|-s,absent.iris|2|a model is needed"
        "lanes_zero|-s,absent.iris,-m,absent.onnx,-l,0|2|lanes \"0\" is not 1 to 255"
        "slide_absent|-s,absent.iris,-m,absent.onnx|1|absent.iris could not be read")
    foreach(case IN LISTS cipher_cli_cases)
        string(REPLACE "|" ";" fields "${case}")
        list(GET fields 0 name)
        list(GET fields 1 arguments)
        list(GET fields 2 code)
        list(GET fields 3 expected)
        add_test(NAME cipher_cli_${name}
                 COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideCipher> -DARGUMENTS=${arguments}
                         -DCODE=${code} -DEXPECT=${expected} -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_case.cmake)
    endforeach()
endif()
# RTM Testing_01
# LocalSlidesOptIn_22.10 (decided 2026-11-27): the tests on the maintainer's own slides decode and
# encode whole real slides (a minute or more), so they are hidden from the default run ([.local])
# and run together as one test labeled "local": ctest --preset local.
if (IRIS_BUILD_ENCODER)
    add_test(NAME local_slides COMMAND IrisSlideTests "[local]")
    set_tests_properties(local_slides PROPERTIES LABELS local)
endif()
# RTM Testing_05, Encode_12
# DecodeGoldens_30: the hosted decode goldens (decode_goldens.cmake), fetched into the build folder
# by the `decode_goldens_fetch` test, which every test reading them needs (FIXTURES_REQUIRED), so a
# plain `ctest` fetches first and a folder CI restored from its cache costs no download. The
# `decode_golden_*` tests read every golden ([.goldens], hidden from the discovered tests, as
# [.local] is); `encode_goldens` compares this build's JPEG encodes of the goldens' sources with
# their pins, and `encode_goldens_full` (label `full`) the four AV1 encodes.
if (IRIS_BUILD_ENCODER)
    set(IRIS_SLIDE_GOLDENS "${CMAKE_BINARY_DIR}/goldens")
    target_compile_definitions(IrisSlideTests PRIVATE IRIS_SLIDE_GOLDENS="${IRIS_SLIDE_GOLDENS}")
    # The decoded-pixel pins, generated from decode_goldens_pins.cmake so they are written once.
    include(${CMAKE_CURRENT_SOURCE_DIR}/decode_goldens_pins.cmake)
    set(pin_header "// Generated from tests/decode_goldens_pins.cmake; edit that file.\n#pragma once\n#include <array>\n#include <string_view>\n")
    foreach(list DECODE_GOLDEN_PIXELS DECODE_GOLDEN_TILE_ENCODES DECODE_GOLDEN_CIPHER_SCORES)
        set(rows "")
        list(LENGTH ${list} count)
        foreach(pin IN LISTS ${list})
            string(APPEND rows "    \"${pin}\",\n")
        endforeach()
        string(APPEND pin_header "inline constexpr std::array<std::string_view, ${count}> ${list} {\n${rows}};\n")
    endforeach()
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/decode_goldens_pins.hpp CONTENT "${pin_header}")
    set(IRIS_SLIDE_PLATFORM "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}-${CMAKE_CXX_COMPILER_ID}")
    target_compile_definitions(IrisSlideTests PRIVATE IRIS_SLIDE_PLATFORM="${IRIS_SLIDE_PLATFORM}")
    target_include_directories(IrisSlideTests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    # RTM Build_09
    # ParentBuild_34.4: a parent project that defines irisheaders_SOURCE_DIR and makes IFE's
    # target, but not Iris-Headers', has its configure refused, naming the target it lacks.
    add_test(NAME parent_build_names_its_target
             COMMAND ${CMAKE_COMMAND} -S ${CMAKE_CURRENT_SOURCE_DIR}/parent_build -B ${CMAKE_CURRENT_BINARY_DIR}/parent_build
                     -DIRIS_SLIDE_SOURCE=${PROJECT_SOURCE_DIR})
    set_tests_properties(parent_build_names_its_target PROPERTIES
        PASS_REGULAR_EXPRESSION "Iris-Slide needs the target Iris::IrisHeaders" LABELS Build_09)
    add_test(NAME decode_goldens_fetch
             COMMAND ${CMAKE_COMMAND} -DDEST=${IRIS_SLIDE_GOLDENS} -P ${PROJECT_SOURCE_DIR}/scripts/fetch_decode_goldens.cmake)
    # decode_goldens_fetch and python_goldens_fetch write the same folder, so they never run at once
    # (a parallel ctest raced them on Windows, 2026-12-06: one's rename found the other's file gone).
    set_tests_properties(decode_goldens_fetch PROPERTIES FIXTURES_SETUP decode_goldens RESOURCE_LOCK goldens_folder)
    # One test per check, so a parallel ctest runs them side by side.
    foreach(check source_single source_z5 jpeg_s2 av1_s2 z5_s2 jpeg_s4 av1_s4 z5_s4 av1_tiles z5_tiles cipher cipher_trip_av1 cipher_trip_jpeg cipher_trip_uint8 cipher_trip_z5)
        add_test(NAME decode_golden_${check} COMMAND IrisSlideTests "[golden_${check}]")
        set_tests_properties(decode_golden_${check} PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS Testing_05)
    endforeach()
    set_tests_properties(decode_golden_av1_tiles decode_golden_z5_tiles PROPERTIES LABELS Encode_12)
    # RTM Decode_15
    # FramesThroughSimd_46.3: the golden sources' frames through Iris-HTJ2K against OpenJPEG, where the build has Iris-HTJ2K.
    if (TARGET IrisSlideHtj2k)
        add_test(NAME decode_golden_htj2k_frames COMMAND IrisSlideTests "[golden_htj2k_frames]")
        set_tests_properties(decode_golden_htj2k_frames PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS Decode_15)
    endif()
    # The whole files: JPEG on every run, AV1 (real encoding time) on request, label `full`
    # (`ctest --preset goldens-full`); the sampled tiles above keep the AV1 encoder checked between.
    foreach(encodes jpeg av1)
        set(name encode_goldens)
        if(encodes STREQUAL av1)
            set(name encode_goldens_full)
        endif()
        add_test(NAME ${name}
                 COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideEncoder> -DGOLDENS=${IRIS_SLIDE_GOLDENS}
                         -DOUT=${CMAKE_CURRENT_BINARY_DIR}/${name} -DPLATFORM=${IRIS_SLIDE_PLATFORM}
                         -DENCODES=${encodes} -P ${CMAKE_CURRENT_SOURCE_DIR}/encode_goldens_case.cmake)
        set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS Encode_12)
    endforeach()
    set_tests_properties(encode_goldens_full PROPERTIES LABELS "Encode_12;full")
    # RTM Encode_30 (CommandDefaults_45.34): a source alone encodes AV1 at quality 80 with the slide's cipher.
    add_test(NAME cli_defaults_av1_quality_80_cipher
             COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideEncoder> -DGOLDENS=${IRIS_SLIDE_GOLDENS}
                     -DOUT=${CMAKE_CURRENT_BINARY_DIR}/cli_defaults -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_defaults.cmake)
    set_tests_properties(cli_defaults_av1_quality_80_cipher PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS Encode_30)
    # RTM Testing_01 (EncodeTestsCores_47.26): the cipher's round trips and the command's default encode train the
    # reference model on every core, the encoder's default concurrency, so ctest is told each takes every core.
    cmake_host_system_information(RESULT host_cores QUERY NUMBER_OF_LOGICAL_CORES)
    set_tests_properties(decode_golden_cipher_trip_av1 decode_golden_cipher_trip_jpeg decode_golden_cipher_trip_uint8
                         decode_golden_cipher_trip_z5 cli_defaults_av1_quality_80_cipher PROPERTIES PROCESSORS ${host_cores})
    # RTM Encode_31 (EncodeProgressPrint_45.35): the command prints what it encodes, its progress and its time.
    add_test(NAME cli_progress_and_time
             COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:IrisSlideEncoder> -DGOLDENS=${IRIS_SLIDE_GOLDENS}
                     -DOUT=${CMAKE_CURRENT_BINARY_DIR}/cli_progress -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_progress.cmake)
    set_tests_properties(cli_progress_and_time PROPERTIES FIXTURES_REQUIRED decode_goldens LABELS Encode_31)
    # RTM Api_09
    # CipherAppendPublic_32.14: Iris-Slide's public headers as a consumer sees them. This executable
    # takes IrisSlideStatic's include directories alone (include/, Iris-Headers' and IFE's), with none
    # of src/, as a parent build (ARCHITECTURE D31) or an installed package does, so a call declared
    # only in a private header does not compile here. It appends a cipher to a copy of a decode golden.
    # A static library's consumer imports nothing from a DLL, so both export macros are blank, as
    # iris_slide_compile_settings leaves IFE's.
    if (TARGET IrisSlideStatic)
        add_executable(IrisSlidePublicTests cipher_append_public_test.cpp)
        target_compile_definitions(IrisSlidePublicTests PRIVATE IRIS_EXPORT= IFE_EXPORT= IRIS_SLIDE_GOLDENS="${IRIS_SLIDE_GOLDENS}")
        target_link_libraries(IrisSlidePublicTests PRIVATE IrisSlideStatic Catch2::Catch2WithMain)
        catch_discover_tests(IrisSlidePublicTests PROPERTIES FIXTURES_REQUIRED decode_goldens TIMEOUT ${IRIS_SLIDE_TEST_TIMEOUT})
    endif()
endif()
# RTM Testing_01
# LocalSlideInputs_22.6: the folder of the maintainer's own slides the local-slide
# tests read, decided 2026-11-27. No slide enters the repository; unset, those tests fail by name.
set(IRIS_SLIDE_TEST_SLIDES "" CACHE PATH "Folder of DICOM slides the local-slide tests read")
if (IRIS_SLIDE_TEST_SLIDES)
    target_compile_definitions(IrisSlideTests PRIVATE IRIS_SLIDE_TEST_SLIDES="${IRIS_SLIDE_TEST_SLIDES}")
endif()
# RTM Testing_01 (TestsCapped_45.30): every test stops within IRIS_SLIDE_TEST_TIMEOUT seconds, the Catch2 cases through
# catch_discover_tests' PROPERTIES above and the rest here; this test checks it over all of them.
# RTM Build_10 (OneUnitAbi_45.33): each confined external library is reached only from its allowed translation units.
add_test(NAME external_libraries_in_their_units
         COMMAND ${CMAKE_COMMAND} -DSOURCE=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_external_units.cmake)
set_tests_properties(external_libraries_in_their_units PROPERTIES LABELS Build_10)
# RTM Build_11 (ReleaseByDefault_47.2): a configure with no build type builds Release under a single-config
# generator; one given is kept; a multi-config generator is left to choose at build time. Ninja is the single-config
# generator, as every platform's tree has it (Windows has no Unix Makefiles), and Ninja Multi-Config the multi.
foreach(case IN ITEMS "release|Ninja||Release" "kept|Ninja|-DCMAKE_BUILD_TYPE=Debug|Debug"
                      "multi_config|Ninja Multi-Config||")
    string(REPLACE "|" ";" case "${case}")
    list(GET case 0 name)
    list(GET case 1 generator)
    list(GET case 2 option)
    list(GET case 3 expected)
    add_test(NAME default_build_type_${name}
             COMMAND ${CMAKE_COMMAND} --fresh -G "${generator}" ${option} -S ${CMAKE_CURRENT_SOURCE_DIR}/default_build_type
                     -B ${CMAKE_CURRENT_BINARY_DIR}/default_build_type_${name} -DIRIS_SLIDE_SOURCE=${PROJECT_SOURCE_DIR})
    set_tests_properties(default_build_type_${name} PROPERTIES
        PASS_REGULAR_EXPRESSION "Iris-Slide's build type: '${expected}'" ENVIRONMENT "CMAKE_BUILD_TYPE=" LABELS Build_11)
endforeach()
# RTM Build_13 (VulkanBasePinned_48.9, ARCHITECTURE D49): the encoder carries src/video-ext/ where IRIS_SLIDE_OPEN_GPU is
# on, and leaves it out where the option is off or a parent build's device is named, so one Vulkan base is linked.
foreach(case IN ITEMS "on||Iris-Slide's video extension: ON" "off|-DIRIS_SLIDE_OPEN_GPU=OFF|Iris-Slide's video extension: OFF"
                      "parent_device|-DIRIS_SLIDE_DEVICE_CMAKE=${CMAKE_CURRENT_SOURCE_DIR}/open_gpu/CMakeLists.txt|left out although IRIS_SLIDE_OPEN_GPU is on.*Iris-Slide's video extension: OFF")
    string(REPLACE "|" ";" case "${case}")
    list(GET case 0 name)
    list(GET case 1 option)
    list(GET case 2 expected)
    add_test(NAME open_gpu_${name}
             COMMAND ${CMAKE_COMMAND} --fresh ${option} -S ${CMAKE_CURRENT_SOURCE_DIR}/open_gpu
                     -B ${CMAKE_CURRENT_BINARY_DIR}/open_gpu_${name} -DIRIS_SLIDE_SOURCE=${PROJECT_SOURCE_DIR})
    set_tests_properties(open_gpu_${name} PROPERTIES
        PASS_REGULAR_EXPRESSION "${expected}" LABELS Build_13)
endforeach()
add_test(NAME every_test_is_capped
         COMMAND ${CMAKE_COMMAND} -DCTEST=${CMAKE_CTEST_COMMAND} -DBUILD=${PROJECT_BINARY_DIR} -DLIMIT=${IRIS_SLIDE_TEST_TIMEOUT}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_test_timeouts.cmake)
set_tests_properties(every_test_is_capped PROPERTIES LABELS Testing_01)
iris_slide_cap_tests()
