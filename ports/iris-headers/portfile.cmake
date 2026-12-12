# VcpkgCaching_2 (FirstPartyPorts_2.7; RTM Build_01): Iris-Headers at a commit, verified by the
# archive's SHA-512, in place of FetchContent at the tip of a branch. The commit is the head of
# Iris-Headers' paired branch feature/VisibleFirst_43 (EncoderTuningInSlide_5.14: EncoderDesc leaves the
# encoder its tuning, CommandDefaults_45.34), pinned until that branch merges, then main's merge; it sits on
# main's merge of Aptix-Bio/Iris-Headers#24 (PortMoved_46.2) (development/PIPELINE.md, rule 4).
set(VCPKG_BUILD_TYPE release)   # headers and sources only: nothing is compiled here
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-Headers
    REF 51e2919d0671ac3b6329ae67908604f93d0faa4b
    SHA512 26023280b23221b503c204d5454d5840516391150ae898a42cb9421f14f33659350cf3a07442656e2513da1cbe2565a99158e4c6c898652aa1e2df18ae1af055
    HEAD_REF feature/VisibleFirst_43
)
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS -DIRIS_HEADERS_CHECK_STANDALONE=OFF)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME IrisHeaders CONFIG_PATH lib/cmake/Iris)
# Iris-Headers' install carries its public headers only. Iris-Slide and Iris-File-Extension
# also compile its private headers and sources (priv/, src/) into their own binaries, so the
# source tree goes beside the package's config, where both find it: ${IrisHeaders_DIR}/source.
file(INSTALL "${SOURCE_PATH}/" DESTINATION "${CURRENT_PACKAGES_DIR}/share/IrisHeaders/source"
     PATTERN ".git" EXCLUDE PATTERN ".github" EXCLUDE)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/lib")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
