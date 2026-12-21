# Check the actual include paths, including private ones, without parsing localized diagnostics.
add_library(tracktion_isolation OBJECT EXCLUDE_FROM_ALL TracktionIsolation.cpp)
foreach(target IN ITEMS core contract storage deejai_media bridge_host deejai_app core_tests contract_tests storage_tests
                        storage_crash_writer audio_tests media_tests)
    target_include_directories(tracktion_isolation PRIVATE "$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>")
endforeach()
add_test(NAME build.tracktion_isolation
    COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config "$<CONFIG>" --target tracktion_isolation)

if(CMAKE_GENERATOR STREQUAL "Ninja")
    get_property(directories DIRECTORY "${PROJECT_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
    foreach(directory IN LISTS directories)
        get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(kind "${target}" TYPE)
            if(kind STREQUAL "EXECUTABLE")
                list(APPEND executables "${target}")
            endif()
        endforeach()
    endforeach()
    add_test(NAME build.juce_unique COMMAND "${CMAKE_COMMAND}"
        "-DNINJA=${CMAKE_MAKE_PROGRAM}" "-DEXECUTABLES=${executables}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/JuceUnique.cmake"
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
