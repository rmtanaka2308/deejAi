add_library(deejai_separation STATIC Pending.cpp)
target_include_directories(deejai_separation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_separation PRIVATE deejai_media)

# Apart from the app, so that its memory and its faults stay out of the sound (ADR 0015).
add_executable(deejai_separator Main.cpp)
target_link_libraries(deejai_separator PRIVATE deejai_separation)

if(BUILD_TESTING)
    # It has its own main, because the tests also start it as the program, with a false model.
    add_executable(separator_tests
        tests/CheckpointTests.cpp
        tests/ProgramTests.cpp
        tests/ReferenceTests.cpp
        tests/SeparationTests.cpp
        tests/SpectrumTests.cpp
        tests/TestMain.cpp
        tests/TestSupport.cpp)
    target_link_libraries(separator_tests PRIVATE deejai_separation deejai_media deejai_juce_events_headless
        Catch2::Catch2)
    target_compile_definitions(separator_tests PRIVATE
        DEEJAI_SEPARATOR_PROGRAM="$<TARGET_FILE:deejai_separator>"
        JUCE_STANDALONE_APPLICATION=0)
    add_dependencies(separator_tests deejai_separator)

    foreach(case IN ITEMS checkpoint spectrum segments program reference)
        add_test(NAME separator.${case} COMMAND separator_tests "[${case}]")
        set_tests_properties(separator.${case} PROPERTIES TIMEOUT 120)
    endforeach()
    # Four threads and 2.5 GB, and only where the weights are: they never go to the repository nor to CI. Elsewhere
    # Catch2 answers 4, and it shows up as skipped.
    set_tests_properties(separator.reference PROPERTIES SKIP_RETURN_CODE 4 RUN_SERIAL TRUE TIMEOUT 600)
endif()
