vcpkg_check_linkage(ONLY_STATIC_LIBRARY)
vcpkg_download_distfile(archive
    URLS "https://codeload.github.com/catchorg/Catch2/zip/refs/tags/v${VERSION}"
    FILENAME "catch2-${VERSION}.zip"
    SHA512 6eb806474f7c0c4a207aa7dcda88c1355c409c0fc5989732dcfc1c4947098ffd52913bf5d39ba47b0918d75416db4e26663d7c5926971f1a8171cacd930e3cd9)
vcpkg_extract_source_archive(source ARCHIVE "${archive}")
# Catch2 picks its string conversions from the C++ standard, so build it with the one the project uses.
vcpkg_cmake_configure(
    SOURCE_PATH "${source}"
    OPTIONS -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF
        -DCATCH_INSTALL_DOCS=OFF -DCATCH_INSTALL_EXTRAS=OFF)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/Catch2)
file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share"
    "${CURRENT_PACKAGES_DIR}/share/pkgconfig"
    # Empty folders, which vcpkg warns about.
    "${CURRENT_PACKAGES_DIR}/include/catch2/benchmark/internal"
    "${CURRENT_PACKAGES_DIR}/include/catch2/generators/internal")
vcpkg_install_copyright(FILE_LIST "${source}/LICENSE.txt")
