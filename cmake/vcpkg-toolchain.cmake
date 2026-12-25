# Bootstraps vcpkg at a pinned commit inside the build tree (out/vcpkg) and
# chains into vcpkg's CMake toolchain. Nothing is installed outside out/,
# the vcpkg binary cache or the download cache (DownloadCache.cmake).

set(_deejai_vcpkg_commit "9818f30a97c7d9a6e00fc86708cd065773d16ec8")
set(_deejai_vcpkg_repo "https://github.com/microsoft/vcpkg.git")

get_filename_component(_deejai_repo_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_deejai_vcpkg_root "${_deejai_repo_root}/out/vcpkg")
set(_deejai_vcpkg_stamp "${_deejai_vcpkg_root}/.deejai-vcpkg-commit")
set(_deejai_vcpkg_toolchain "${_deejai_vcpkg_root}/scripts/buildsystems/vcpkg.cmake")

if(CMAKE_HOST_WIN32)
    set(_deejai_vcpkg_exe "${_deejai_vcpkg_root}/vcpkg.exe")
else()
    set(_deejai_vcpkg_exe "${_deejai_vcpkg_root}/vcpkg")
endif()

set(ENV{VCPKG_DISABLE_METRICS} "1")

include("${CMAKE_CURRENT_LIST_DIR}/DownloadCache.cmake")
if(deejai_downloads AND NOT DEFINED ENV{VCPKG_DOWNLOADS})
    set(ENV{VCPKG_DOWNLOADS} "${deejai_downloads}/vcpkg")
endif()

set(_deejai_needs_bootstrap TRUE)
if(EXISTS "${_deejai_vcpkg_stamp}" AND EXISTS "${_deejai_vcpkg_toolchain}" AND EXISTS "${_deejai_vcpkg_exe}")
    file(READ "${_deejai_vcpkg_stamp}" _deejai_stamped_commit)
    string(STRIP "${_deejai_stamped_commit}" _deejai_stamped_commit)
    if(_deejai_stamped_commit STREQUAL _deejai_vcpkg_commit)
        set(_deejai_needs_bootstrap FALSE)
    endif()
endif()

if(_deejai_needs_bootstrap)
    find_program(_deejai_git NAMES git REQUIRED)

    file(MAKE_DIRECTORY "${_deejai_vcpkg_root}")

    if(NOT EXISTS "${_deejai_vcpkg_root}/.git")
        message(STATUS "Initializing vcpkg repository in ${_deejai_vcpkg_root}")
        execute_process(
            COMMAND "${_deejai_git}" init --quiet
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "Failed to initialize vcpkg repository (exit ${_rc})")
        endif()

        execute_process(
            COMMAND "${_deejai_git}" remote add origin "${_deejai_vcpkg_repo}"
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "Failed to add vcpkg git remote (exit ${_rc})")
        endif()
    endif()

    execute_process(
        COMMAND "${_deejai_git}" rev-parse --verify HEAD
        WORKING_DIRECTORY "${_deejai_vcpkg_root}"
        OUTPUT_VARIABLE _deejai_current_head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _head_rc
    )

    if(NOT _head_rc EQUAL 0 OR NOT _deejai_current_head STREQUAL _deejai_vcpkg_commit)
        message(STATUS "Fetching pinned vcpkg commit ${_deejai_vcpkg_commit}")
        execute_process(
            COMMAND "${_deejai_git}" fetch --depth 1 origin "${_deejai_vcpkg_commit}"
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "Failed to fetch vcpkg commit ${_deejai_vcpkg_commit} (exit ${_rc})")
        endif()

        execute_process(
            COMMAND "${_deejai_git}" checkout --force FETCH_HEAD
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "Failed to checkout vcpkg commit ${_deejai_vcpkg_commit} (exit ${_rc})")
        endif()
    endif()

    message(STATUS "Bootstrapping vcpkg in ${_deejai_vcpkg_root}")
    if(CMAKE_HOST_WIN32)
        # Full path: Windows may be configured not to search the current directory.
        file(TO_NATIVE_PATH "${_deejai_vcpkg_root}/bootstrap-vcpkg.bat" _deejai_bootstrap)
        execute_process(
            COMMAND cmd /c call "${_deejai_bootstrap}" -disableMetrics
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
    else()
        execute_process(
            COMMAND sh "${_deejai_vcpkg_root}/bootstrap-vcpkg.sh" -disableMetrics
            WORKING_DIRECTORY "${_deejai_vcpkg_root}"
            RESULT_VARIABLE _rc
        )
    endif()
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "Failed to bootstrap vcpkg (exit ${_rc})")
    endif()

    if(NOT EXISTS "${_deejai_vcpkg_toolchain}" OR NOT EXISTS "${_deejai_vcpkg_exe}")
        message(FATAL_ERROR "vcpkg bootstrap completed without producing expected toolchain or executable")
    endif()

    file(WRITE "${_deejai_vcpkg_stamp}" "${_deejai_vcpkg_commit}\n")
endif()

include("${_deejai_vcpkg_toolchain}")
