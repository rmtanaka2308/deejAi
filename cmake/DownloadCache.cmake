# Keeps what CMake and vcpkg download in one folder for all the worktrees of this machine, so a new worktree does not
# download the same files again. DEEJAI_DOWNLOADS (environment) picks another folder; "off" turns it off.
# CI does not use it, because it saves the extracted files in its own cache.
include_guard(GLOBAL)

set(deejai_downloads "$ENV{DEEJAI_DOWNLOADS}")
if(deejai_downloads STREQUAL "" AND NOT DEFINED ENV{CI})
    if(CMAKE_HOST_WIN32)
        set(_deejai_cache_root "$ENV{LOCALAPPDATA}")
    elseif(NOT "$ENV{XDG_CACHE_HOME}" STREQUAL "")
        set(_deejai_cache_root "$ENV{XDG_CACHE_HOME}")
    elseif(NOT "$ENV{HOME}" STREQUAL "")
        set(_deejai_cache_root "$ENV{HOME}/.cache")
    endif()
    if(_deejai_cache_root)
        set(deejai_downloads "${_deejai_cache_root}/deejai-build/downloads")
    endif()
elseif(deejai_downloads STREQUAL "off")
    set(deejai_downloads "")
endif()
if(deejai_downloads)
    cmake_path(SET deejai_downloads NORMALIZE "${deejai_downloads}")
    # Each dependency is configured from its own folder, where a relative path would mean another place.
    if(NOT IS_ABSOLUTE "${deejai_downloads}")
        message(FATAL_ERROR "DEEJAI_DOWNLOADS precisa ser um caminho completo: ${deejai_downloads}")
    endif()
    file(MAKE_DIRECTORY "${deejai_downloads}")
endif()

# Sets `result` to the file in the cache, downloading it if needed, or to `url` itself when there is no cache.
# The hash is checked on every use, so a damaged file is downloaded again and never used.
function(deejai_cached_download result url sha256 name)
    if(NOT deejai_downloads)
        set(${result} "${url}" PARENT_SCOPE)
        return()
    endif()
    string(SUBSTRING "${sha256}" 0 16 short)
    set(file "${deejai_downloads}/${short}-${name}")
    # Two worktrees may start at the same time. The second waits and finds the file ready.
    file(LOCK "${file}.lock" GUARD FUNCTION TIMEOUT 900)
    set(actual "")
    if(EXISTS "${file}")
        file(SHA256 "${file}" actual)
    endif()
    if(NOT actual STREQUAL sha256)
        message(STATUS "Downloading ${name} to ${deejai_downloads}")
        # A download cut in the middle never takes the final name.
        file(DOWNLOAD "${url}" "${file}.part" EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
        file(RENAME "${file}.part" "${file}")
    endif()
    set(${result} "${file}" PARENT_SCOPE)
endfunction()
