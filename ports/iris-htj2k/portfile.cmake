# RTM Build_01, Decode_15: Iris-HTJ2K at a commit, verified by the archive's SHA-512, as Iris-Headers is (its
# port). The commit is main's merge of Aptix-Bio/Iris-HTJ2K#1
# (development/PIPELINE.md, rule 4). Its tests are not built here; its package, IrisHtj2k, says in
# IrisHtj2k_GPU whether it carries the GPU stages, which the gpu feature builds.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-HTJ2K
    REF 36d2be0d11b97f1688131eac9eda3fb58f771b17
    SHA512 8a7b87133f18ccd86c62cb61871e388dda2b027ce3fd60c896d7187b13e069ff083b255c650b707dbffe87c41f51ea689d157af64f318b8731ea2840e61c126a
    HEAD_REF main
)
vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options FEATURES gpu IRIS_HTJ2K_GPU)
# The gpu feature's shaders are compiled by Slang's compiler, slangc, at the release Iris-HTJ2K pins (2025.17.2, its
# cmake/dependencies.cmake): the host's archive from Slang's GitHub release, checked by its SHA-512, so the compiler is
# part of what the port pins (development/PIPELINE.md, rule 4). Each archive's SHA-256 equals Iris-HTJ2K's pin and the
# digest GitHub gives for the asset, and its SHA-512 was computed from the same download (2026-12-16). Iris-HTJ2K's
# build still refuses a slangc of any other version.
if("gpu" IN_LIST FEATURES)
    set(slang_release "2025.17.2")
    cmake_host_system_information(RESULT host_processor QUERY OS_PLATFORM)
    if(VCPKG_HOST_IS_WINDOWS AND host_processor MATCHES "AMD64|x86_64")
        set(slang_platform windows-x86_64)
        set(slang_sha512 7028e2c74aa9f0443efc544d92540c830008d7ddae0fa59d7fcec6792f70c97233a285df62545c5c4d3196f32e8bb7af40c00664ff5caf24c80e98ed22b8a850)
    elseif(VCPKG_HOST_IS_OSX AND host_processor MATCHES "arm64|aarch64")
        set(slang_platform macos-aarch64)
        set(slang_sha512 119bb4fa3fa622f8abd2d9b27aa5f045795cd14466b4c2ad4ed35663b511891ce94f39b238fe866ee234f4097ce86f00c74a9551e4b88eb839b8254748887cb6)
    elseif(VCPKG_HOST_IS_LINUX AND host_processor MATCHES "x86_64|AMD64")
        set(slang_platform linux-x86_64)
        set(slang_sha512 67f4dec85e30283a9422575ad1646797044e388f1fc37989aae5166b3c8f12a25fb88e808a34dd688215990bdcffb4d6dfe662f10b5262cc1a2a9d968bf715b3)
    elseif(VCPKG_HOST_IS_LINUX AND host_processor MATCHES "aarch64|arm64")
        set(slang_platform linux-aarch64)
        set(slang_sha512 a0f80c0a2d21e8b35e9af4baba0ebe6fc6b24e7c809668e8e9af0edcdcb710986c2532ddb46dd0945790c395c692720763a1374d7a67060491f84f3b1a28afd7)
    else()
        message(FATAL_ERROR "iris-htj2k[gpu]: no pinned slangc ${slang_release} for this host (${CMAKE_HOST_SYSTEM_NAME}, ${host_processor})")
    endif()
    vcpkg_download_distfile(slang_archive
        URLS "https://github.com/shader-slang/slang/releases/download/v${slang_release}/slang-${slang_release}-${slang_platform}.tar.gz"
        FILENAME "slang-${slang_release}-${slang_platform}.tar.gz"
        SHA512 ${slang_sha512})
    vcpkg_extract_source_archive(slang_path ARCHIVE "${slang_archive}" NO_REMOVE_ONE_LEVEL)
    list(APPEND feature_options "-DIRIS_HTJ2K_SLANGC=${slang_path}/bin/slangc${VCPKG_HOST_EXECUTABLE_SUFFIX}")
endif()
# Iris-HTJ2K's dependencies are this build's packages (iris-headers, highway), found by find_package. With
# FETCHCONTENT_FULLY_DISCONNECTED a missing one fails this build, in place of a FetchContent download outside the pins
# vcpkg records and checks (development/PIPELINE.md, rules 1 and 4).
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${feature_options} -DIRIS_HTJ2K_BUILD_TESTS=OFF
                      -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHtj2k CONFIG_PATH share/IrisHtj2k)
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
