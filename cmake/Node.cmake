# Downloads an official Node and keeps in the folder only the program and its licence, which already holds
# the licences of what Node includes. Does nothing if they are already there.
function(deejai_get_node url hash folder)
    if(WIN32)
        set(program node.exe)
        set(program_in_archive node.exe)
    else()
        set(program node)
        set(program_in_archive bin/node)
    endif()
    # Written last, so an interrupted download starts over.
    set(ready "${folder}/${hash}.ready")
    if(EXISTS "${ready}")
        return()
    endif()

    file(REMOVE_RECURSE "${folder}")
    set(archive "${folder}/download")
    message(STATUS "Downloading Node from ${url}")
    file(DOWNLOAD "${url}" "${archive}" STATUS status INACTIVITY_TIMEOUT 60 TLS_VERIFY ON)
    list(POP_FRONT status code reason)
    if(NOT code EQUAL 0)
        file(REMOVE_RECURSE "${folder}")
        message(FATAL_ERROR "Could not download Node from ${url}: ${reason}")
    endif()
    file(SHA256 "${archive}" actual_hash)
    if(NOT actual_hash STREQUAL hash)
        file(REMOVE_RECURSE "${folder}")
        message(FATAL_ERROR "The Node downloaded from ${url} is not the expected one, so it was deleted.\n"
            "  Expected SHA-256: ${hash}\n"
            "  Received SHA-256: ${actual_hash}")
    endif()

    # Everything in the archive is inside a folder with its name.
    cmake_path(GET url FILENAME root)
    string(REGEX REPLACE "\\.(zip|tar\\.xz)$" "" root "${root}")
    set(extracted "${folder}/extracted")
    # TOUCH, or a version with older dates would not replace the copy in the folder of the app.
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${extracted}"
        PATTERNS "${root}/${program_in_archive}" "${root}/LICENSE" TOUCH)
    file(RENAME "${extracted}/${root}/${program_in_archive}" "${folder}/${program}")
    file(RENAME "${extracted}/${root}/LICENSE" "${folder}/LICENSE")
    file(REMOVE_RECURSE "${extracted}" "${archive}")
    file(TOUCH "${ready}")
endfunction()
