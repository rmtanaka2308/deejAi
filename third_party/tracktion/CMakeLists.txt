find_package(Git REQUIRED)

# Last commit before Tracktion commit b17c8d41 moved to JUCE develop's readSampleData/ChannelsSlice API,
# which is incompatible with the project's pinned JUCE 9.0.7 (ae9ad0d7).
set(DEEJAI_TRACKTION_COMMIT "7fc40718905c2e98804584831725cb39810681e5")
set(DEEJAI_TRACKTION_SHA256 "428ea858b248d2c696e245b691099eb860c7815836dab439d0c75249243df252")

set(_tracktion_src_dir "${FETCHCONTENT_BASE_DIR}/tracktion-src")
set(_tracktion_bin_dir "${FETCHCONTENT_BASE_DIR}/tracktion-build")
set(_tracktion_sub_dir "${FETCHCONTENT_BASE_DIR}/tracktion-subbuild")

# Keep _deps/tracktion-src pristine so patches can be added, changed or removed cleanly
# and CI caches always store the unmodified upstream source.
# Full-argument FetchContent_Populate avoids CMP0169 while skipping add_subdirectory on the unpatched tree.
deejai_cached_download(_tracktion_url
    "https://codeload.github.com/Tracktion/tracktion_engine/zip/${DEEJAI_TRACKTION_COMMIT}"
    "${DEEJAI_TRACKTION_SHA256}" tracktion.zip)
FetchContent_Populate(tracktion
    URL "${_tracktion_url}"
    URL_HASH "SHA256=${DEEJAI_TRACKTION_SHA256}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_DIR "${_tracktion_src_dir}"
    BINARY_DIR "${_tracktion_bin_dir}"
    SUBBUILD_DIR "${_tracktion_sub_dir}")

option(DEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES
    "Apply experimental Tracktion v3.6 time-stretch/loop patches (F1-14 evaluation only)"
    OFF)

file(GLOB _tracktion_patches CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/patches/*.patch")
list(SORT _tracktion_patches)
if(DEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES)
    file(GLOB _tracktion_v36_patches CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/experimental/v3.6/*.patch")
    list(SORT _tracktion_v36_patches)
    list(APPEND _tracktion_patches ${_tracktion_v36_patches})
endif()

set(_tracktion_base_stamp "commit=${DEEJAI_TRACKTION_COMMIT}\nsha256=${DEEJAI_TRACKTION_SHA256}\n")
set(_tracktion_stamp "${_tracktion_base_stamp}experimental_v36=${DEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES}\n")
foreach(_patch IN LISTS _tracktion_patches)
    get_filename_component(_patch_name "${_patch}" NAME)
    if(NOT _patch_name MATCHES "^[0-9][0-9][0-9][0-9]-.+\\.patch$")
        message(FATAL_ERROR "Tracktion patch filename must match NNNN-name.patch: ${_patch_name}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_patch}")
    file(SHA256 "${_patch}" _patch_hash)
    string(APPEND _tracktion_stamp "${_patch_name}=${_patch_hash}\n")
endforeach()

set(_tracktion_patched_dir "${CMAKE_BINARY_DIR}/tracktion_patched")
set(_tracktion_stamp_file "${CMAKE_BINARY_DIR}/tracktion_patched.stamp")
set(_tracktion_needs_patch TRUE)
set(_tracktion_prev_files "")
set(_tracktion_commit_changed FALSE)

if(EXISTS "${_tracktion_stamp_file}")
    file(STRINGS "${_tracktion_stamp_file}" _existing_lines)
    set(_existing_input_stamp "")
    foreach(_line IN LISTS _existing_lines)
        if(_line MATCHES "^patched_file=(.+)$")
            list(APPEND _tracktion_prev_files "${CMAKE_MATCH_1}")
        else()
            string(APPEND _existing_input_stamp "${_line}\n")
        endif()
    endforeach()
    if(EXISTS "${_tracktion_patched_dir}/modules/CMakeLists.txt" AND _existing_input_stamp STREQUAL _tracktion_stamp)
        set(_tracktion_needs_patch FALSE)
    elseif(NOT _existing_input_stamp MATCHES "^commit=${DEEJAI_TRACKTION_COMMIT}\nsha256=${DEEJAI_TRACKTION_SHA256}\n")
        set(_tracktion_commit_changed TRUE)
    endif()
endif()

function(_deejai_normalize_file_to_lf file_path out_path)
    file(READ "${file_path}" _content)
    string(REPLACE "\r\n" "\n" _content "${_content}")
    file(WRITE "${out_path}" "${_content}")
endfunction()

function(_deejai_normalize_patch_targets patch_path target_root out_rel_paths)
    file(STRINGS "${patch_path}" _lines)
    set(_rel_paths "")
    foreach(_line IN LISTS _lines)
        if(_line MATCHES "^(---|\\+\\+\\+) [ab]/([^\t]+)")
            set(_rel "${CMAKE_MATCH_2}")
            if(NOT _rel STREQUAL "/dev/null")
                list(APPEND _rel_paths "${_rel}")
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _rel_paths)
    foreach(_rel IN LISTS _rel_paths)
        set(_abs "${target_root}/${_rel}")
        if(EXISTS "${_abs}" AND NOT IS_DIRECTORY "${_abs}")
            _deejai_normalize_file_to_lf("${_abs}" "${_abs}")
        endif()
    endforeach()
    set(${out_rel_paths} "${_rel_paths}" PARENT_SCOPE)
endfunction()

if(_tracktion_needs_patch)
    file(REMOVE_RECURSE "${_tracktion_patched_dir}")
    file(MAKE_DIRECTORY "${_tracktion_patched_dir}")
    file(COPY "${_tracktion_src_dir}/." DESTINATION "${_tracktion_patched_dir}")
    if(_tracktion_commit_changed)
        file(REMOVE_RECURSE "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/deejai_tracktion.dir")
    endif()

    set(_tracktion_new_files "")
    set(_tmp_patch "${CMAKE_BINARY_DIR}/_tracktion_apply.patch")
    foreach(_patch IN LISTS _tracktion_patches)
        get_filename_component(_patch_name "${_patch}" NAME)
        message(STATUS "Applying Tracktion patch: ${_patch_name}")

        _deejai_normalize_file_to_lf("${_patch}" "${_tmp_patch}")
        _deejai_normalize_patch_targets("${_tmp_patch}" "${_tracktion_patched_dir}" _patch_targets)
        list(APPEND _tracktion_new_files ${_patch_targets})

        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${GIT_EXECUTABLE}" -c core.autocrlf=false apply --whitespace=nowarn "${_tmp_patch}"
            WORKING_DIRECTORY "${_tracktion_patched_dir}"
            RESULT_VARIABLE _apply_result
            OUTPUT_VARIABLE _apply_stdout
            ERROR_VARIABLE _apply_stderr)
        if(NOT _apply_result EQUAL 0)
            file(REMOVE "${_tmp_patch}")
            set(_failed_files ${_tracktion_prev_files} ${_tracktion_new_files})
            set(_failed_stamp "${_tracktion_base_stamp}status=FAILED\n")
            if(_failed_files)
                list(REMOVE_DUPLICATES _failed_files)
                foreach(_rel IN LISTS _failed_files)
                    string(APPEND _failed_stamp "patched_file=${_rel}\n")
                endforeach()
            endif()
            file(WRITE "${_tracktion_stamp_file}" "${_failed_stamp}")
            message(FATAL_ERROR
                "Failed to apply Tracktion patch '${_patch_name}' (exit ${_apply_result}):\n"
                "${_apply_stdout}${_apply_stderr}")
        endif()
    endforeach()
    file(REMOVE "${_tmp_patch}")

    # file(COPY) preserves older source timestamps; touch previously and newly patched files
    # so Ninja always recompiles when a patch is added, edited, or removed.
    set(_all_touched ${_tracktion_prev_files} ${_tracktion_new_files})
    if(_all_touched)
        list(REMOVE_DUPLICATES _all_touched)
        foreach(_rel IN LISTS _all_touched)
            set(_abs "${_tracktion_patched_dir}/${_rel}")
            if(EXISTS "${_abs}" AND NOT IS_DIRECTORY "${_abs}")
                file(TOUCH_NOCREATE "${_abs}")
            endif()
        endforeach()
    endif()

    # Keep every file ever patched in this build tree: configuring twice without
    # building in between must not forget that an unpatched file needs recompiling.
    set(_stamp_to_write "${_tracktion_stamp}")
    foreach(_rel IN LISTS _all_touched)
        string(APPEND _stamp_to_write "patched_file=${_rel}\n")
    endforeach()
    file(WRITE "${_tracktion_stamp_file}" "${_stamp_to_write}")
endif()

add_subdirectory("${_tracktion_patched_dir}/modules" "${CMAKE_CURRENT_BINARY_DIR}/tracktion_modules")

# Only the headers of Signalsmith Stretch, for code outside the engine, which must not see Tracktion.
add_library(deejai_signalsmith INTERFACE)
target_include_directories(deejai_signalsmith SYSTEM INTERFACE
    "${_tracktion_patched_dir}/modules/tracktion_engine/3rd_party/signalsmith-stretch")

# JUCE/Tracktion module targets attach their .cpp files via INTERFACE_SOURCES.
# Linking tracktion::tracktion_engine PRIVATE to a single STATIC library compiles
# the engine once instead of once per executable, while forwarding only header/config
# properties to consumers.
function(_deejai_collect_module_deps root_target out_var)
    set(_queue "${root_target}")
    set(_visited "")
    while(_queue)
        list(POP_FRONT _queue _curr)
        if(NOT TARGET "${_curr}")
            continue()
        endif()
        get_target_property(_alias "${_curr}" ALIASED_TARGET)
        if(_alias)
            set(_curr "${_alias}")
        endif()
        if(_curr IN_LIST _visited)
            continue()
        endif()
        list(APPEND _visited "${_curr}")
        get_target_property(_type "${_curr}" TYPE)
        if(NOT _type STREQUAL "INTERFACE_LIBRARY")
            continue()
        endif()
        get_target_property(_deps "${_curr}" INTERFACE_LINK_LIBRARIES)
        if(_deps)
            foreach(_dep IN LISTS _deps)
                if(TARGET "${_dep}")
                    list(APPEND _queue "${_dep}")
                endif()
            endforeach()
        endif()
    endwhile()
    set(${out_var} "${_visited}" PARENT_SCOPE)
endfunction()

if(DEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES)
    set(_deejai_v36_patches_def 1)
else()
    set(_deejai_v36_patches_def 0)
endif()

add_library(deejai_tracktion STATIC)
target_link_libraries(deejai_tracktion PRIVATE tracktion::tracktion_engine PUBLIC deejai_juce_gui)
target_compile_definitions(deejai_tracktion PUBLIC
    TRACKTION_ENABLE_TIMESTRETCH_SOUNDTOUCH=1
    TRACKTION_ENABLE_TIMESTRETCH_SIGNALSMITH=1
    DEEJAI_TRACKTION_V36_PATCHES=${_deejai_v36_patches_def})
if(MSVC)
    target_compile_options(deejai_tracktion PRIVATE /bigobj)
endif()

_deejai_collect_module_deps(tracktion::tracktion_engine _tracktion_deps)
set(_fwd_includes "")
set(_fwd_defs "")
set(_fwd_features "")
foreach(_dep IN LISTS _tracktion_deps)
    get_target_property(_inc "${_dep}" INTERFACE_INCLUDE_DIRECTORIES)
    if(_inc)
        list(APPEND _fwd_includes ${_inc})
    endif()
    get_target_property(_def "${_dep}" INTERFACE_COMPILE_DEFINITIONS)
    if(_def)
        list(APPEND _fwd_defs ${_def})
    endif()
    get_target_property(_feat "${_dep}" INTERFACE_COMPILE_FEATURES)
    if(_feat)
        list(APPEND _fwd_features ${_feat})
    endif()
endforeach()
if(_fwd_includes)
    list(REMOVE_DUPLICATES _fwd_includes)
    target_include_directories(deejai_tracktion INTERFACE ${_fwd_includes})
endif()
if(_fwd_defs)
    list(REMOVE_DUPLICATES _fwd_defs)
    target_compile_definitions(deejai_tracktion INTERFACE ${_fwd_defs})
endif()
if(_fwd_features)
    list(REMOVE_DUPLICATES _fwd_features)
    target_compile_features(deejai_tracktion INTERFACE ${_fwd_features})
endif()
