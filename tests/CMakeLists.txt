# Check the actual include paths, including private ones, without parsing localized diagnostics.
add_library(tracktion_isolation OBJECT EXCLUDE_FROM_ALL TracktionIsolation.cpp)
foreach(target IN ITEMS core contract storage deejai_media deejai_app core_tests contract_tests storage_tests
                        storage_crash_writer audio_tests media_tests)
    target_include_directories(tracktion_isolation PRIVATE "$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>")
endforeach()
add_test(NAME build.tracktion_isolation
    COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config "$<CONFIG>" --target tracktion_isolation)
