# RTM Build_01, Decode_15: Iris-HTJ2K at a commit, verified by the archive's SHA-512, as Iris-Headers is (its
# port). The commit is the head of Iris-HTJ2K's paired branch feature/VisibleFirst_43, pinned until it merges, then
# main's merge (development/PIPELINE.md, rule 4). Its tests are not built here; its package, IrisHtj2k, says in
# IrisHtj2k_GPU whether it carries the GPU stages, which the gpu feature builds.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-HTJ2K
    REF 018237edf1d91739bb3e7604908cce56d6373d03
    SHA512 41238a7ccd0dabcfa20f4bab13bfb75d4fd777cd99d02baff8001f94e893f752e0b978adc48b9274ede08a1dbc9f504667483d6ea6912883b08d3b29022cb64f
    HEAD_REF feature/VisibleFirst_43
)
vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options FEATURES gpu IRIS_HTJ2K_GPU)
# Iris-HTJ2K's dependencies are this build's packages (iris-headers, highway), found, never fetched.
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${feature_options} -DIRIS_HTJ2K_BUILD_TESTS=OFF
                      -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHtj2k CONFIG_PATH share/IrisHtj2k)
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
