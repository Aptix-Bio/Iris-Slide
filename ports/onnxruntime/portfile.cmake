# ModelValidation_32.12, ReadTileCorrected_37.3 (RTM Api_08, Encode_24): ONNX Runtime from Microsoft's NuGet
# package, which runs a slide's model for read_tile's cipher and the encoder's check of a trained
# model (IRIS_SLIDE_ONNX_RUNTIME). The package holds every platform's
# shared library and one set of headers; its SHA-512 equals the packageHash NuGet's catalog
# publishes for 1.32.0 (https://api.nuget.org/v3/registration5-gz-semver2/microsoft.ml.onnxruntime/1.32.0.json,
# published 2026-11-13), the version Iris-Slide validates a slide's model with. Each library is
# installed under the name its loader asks for: macOS's install name @rpath/libonnxruntime.1.dylib,
# Linux's SONAME libonnxruntime.so.1.
vcpkg_download_distfile(archive
    URLS "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${VERSION}/microsoft.ml.onnxruntime.${VERSION}.nupkg"
    FILENAME "microsoft.ml.onnxruntime.${VERSION}.zip"
    SHA512 7e3d8ff6ce68dace4cbf0c1d0e2085e1faf05d425e77580b875c1bd22802527a276ebbdfa07326005b5a8fd6ad8186c17e5710b44dc543acc6bffb3be45404b1
)
vcpkg_extract_source_archive(package ARCHIVE "${archive}" NO_REMOVE_ONE_LEVEL)

# The package's runtimes: osx-arm64, linux-x64, linux-arm64, win-x64 and win-arm64 (read from the
# package, 2026-12-06), so every 64-bit target Iris-Slide builds for but Intel macOS.
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    set(cpu "arm64")
else()
    set(cpu "x64")
endif()
if(VCPKG_TARGET_IS_OSX)
    set(runtime "osx-arm64")
    set(shared "libonnxruntime.dylib")
    set(installed "libonnxruntime.1.dylib")
    set(soname "@rpath/libonnxruntime.1.dylib")
elseif(VCPKG_TARGET_IS_LINUX)
    set(runtime "linux-${cpu}")
    set(shared "libonnxruntime.so")
    set(installed "libonnxruntime.so.1")
    set(soname "libonnxruntime.so.1")
elseif(VCPKG_TARGET_IS_WINDOWS)
    set(runtime "win-${cpu}")
    set(shared "onnxruntime.dll")
    set(installed "onnxruntime.dll")
    set(soname "")
else()
    message(FATAL_ERROR "onnxruntime: no prebuilt library in the package for ${TARGET_TRIPLET}")
endif()

set(native "${package}/runtimes/${runtime}/native")
file(INSTALL "${package}/build/native/include/" DESTINATION "${CURRENT_PACKAGES_DIR}/include/onnxruntime")
foreach(prefix "" "/debug")
    if(VCPKG_TARGET_IS_WINDOWS)
        file(INSTALL "${native}/onnxruntime.lib" DESTINATION "${CURRENT_PACKAGES_DIR}${prefix}/lib")
        file(INSTALL "${native}/${shared}" DESTINATION "${CURRENT_PACKAGES_DIR}${prefix}/bin")
    else()
        file(INSTALL "${native}/${shared}" DESTINATION "${CURRENT_PACKAGES_DIR}${prefix}/lib" RENAME "${installed}")
    endif()
endforeach()

configure_file("${CMAKE_CURRENT_LIST_DIR}/onnxruntime-config.cmake.in" "${CURRENT_PACKAGES_DIR}/share/${PORT}/onnxruntime-config.cmake" @ONLY)
vcpkg_install_copyright(FILE_LIST "${package}/LICENSE" "${package}/ThirdPartyNotices.txt")

# A prebuilt shared library in each triplet, static ones included.
set(VCPKG_POLICY_DLLS_IN_STATIC_LIBRARY enabled)
set(VCPKG_POLICY_SKIP_ARCHITECTURE_CHECK enabled)
set(VCPKG_POLICY_SKIP_CRT_LINKAGE_CHECK enabled)
