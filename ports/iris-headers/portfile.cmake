# VcpkgCaching_2 (FirstPartyPorts_2.7; RTM Build_01): Iris-Headers at a commit, verified by the
# archive's SHA-512, in place of FetchContent at the tip of a branch. The commit is the head of
# Iris-Headers' paired branch feature/VisibleFirst_43: EncoderTuningInSlide_5.14, TileWriteOrder_5.15, and
# EncoderApiMoved_3.8 with KernelsRemoved_10.10 (the encoder's API now Iris-Slide's, include/IrisSlideEncode.hpp; the
# HTJ2K kernels Iris-HTJ2K's), pinned until it merges, then main's merge; it sits on main's merge of
# Aptix-Bio/Iris-Headers#24 (PortMoved_46.2) (development/PIPELINE.md, rule 4).
set(VCPKG_BUILD_TYPE release)   # headers and sources only: nothing is compiled here
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Aptix-Bio/Iris-Headers
    REF 6d8f54d4cf01e9d619eb7f6e18f975e6f666b00e
    SHA512 66aa9fc45b728c6f8b82433d6d1aaf9dcd66c7bb82c500c8002a16795f3ee102fdac5fdabc88f84d135d244974724f70438b072dc35752ff423abb393dee9579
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
