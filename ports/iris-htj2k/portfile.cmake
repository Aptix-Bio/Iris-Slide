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
# Iris-HTJ2K's dependencies are this build's packages (iris-headers, highway), found by find_package. With
# FETCHCONTENT_FULLY_DISCONNECTED a missing one fails this build, in place of a FetchContent download outside the pins
# vcpkg records and checks (development/PIPELINE.md, rules 1 and 4).
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${feature_options} -DIRIS_HTJ2K_BUILD_TESTS=OFF
                      -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHtj2k CONFIG_PATH share/IrisHtj2k)
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
