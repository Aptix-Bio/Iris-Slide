# RTM Build_01, Decode_15: Iris-HTJ2K at a commit, verified by the archive's SHA-512, as Iris-Headers is (its
# port). The commit is the head of Iris-HTJ2K's paired branch feature/VisibleFirst_43, pinned until it merges, then
# main's merge (development/PIPELINE.md, rule 4). Its tests are not built here; its package, IrisHtj2k, says in
# IrisHtj2k_GPU whether it carries the GPU stages, which the gpu feature builds.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-HTJ2K
    REF ef929422883c444a808cc541c23d24669fa920c0
    SHA512 bae8253a2cfa56a7e996251a3b2bcb7ffefab80fa3327677f3c7c7f8f187e7f68edaa20c96631a22b0ad1d3fe653324fd26d5f023662dabed51d64a7d2156222
    HEAD_REF feature/VisibleFirst_43
)
vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options FEATURES gpu IRIS_HTJ2K_GPU)
# Iris-HTJ2K's dependencies are this build's packages (iris-headers, highway), found, never fetched.
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${feature_options} -DIRIS_HTJ2K_BUILD_TESTS=OFF
                      -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHtj2k CONFIG_PATH share/IrisHtj2k)
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
