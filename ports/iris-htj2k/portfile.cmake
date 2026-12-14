# RTM Build_01, Decode_15: Iris-HTJ2K at a commit, verified by the archive's SHA-512, as Iris-Headers is (its
# port). The commit is the head of Iris-HTJ2K's paired branch feature/VisibleFirst_43, pinned until it merges, then
# main's merge (development/PIPELINE.md, rule 4). Its tests are not built here; its package, IrisHtj2k, says in
# IrisHtj2k_GPU whether it carries the GPU stages, which the gpu feature builds.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-HTJ2K
    REF 88be33057dad20f8a167ad3699afcc1ad13aaa24
    SHA512 55b1ba7612521763b1a84a99f29ad52758b89779bec26036c180922e434057eb27f84b8433679bcce20bb97b2501c65cb35ad51a0943fbf7d312e7b5085bd78a
    HEAD_REF feature/VisibleFirst_43
)
vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options FEATURES gpu IRIS_HTJ2K_GPU)
# Iris-HTJ2K's dependencies are this build's packages (iris-headers, highway), found, never fetched.
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${feature_options} -DIRIS_HTJ2K_BUILD_TESTS=OFF
                      -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHtj2k CONFIG_PATH share/IrisHtj2k)
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
