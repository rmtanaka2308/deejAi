add_library(mix STATIC Curves.cpp KeyShift.cpp MashupSuggestions.cpp Passage.cpp QueueOrder.cpp Transition.cpp
    TransitionBuild.cpp TransitionChoices.cpp)
target_include_directories(mix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mix PUBLIC deejai_media)
# Why is in the file itself.
set_source_files_properties(MashupSuggestions.cpp PROPERTIES COMPILE_OPTIONS
    "$<$<CONFIG:Debug>:$<IF:$<CXX_COMPILER_ID:MSVC>,/Ob2,-O2>>")

if(BUILD_TESTING)
    add_executable(mix_tests MashupSoundTests.cpp MashupSuggestionsTests.cpp QueueOrderTests.cpp
        TransitionBuildTests.cpp TransitionChoicesTests.cpp TransitionTests.cpp)
    target_link_libraries(mix_tests PRIVATE mix deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME mix.transition COMMAND mix_tests "[transition]")
    add_test(NAME mix.queueOrder COMMAND mix_tests "[queueOrder]")
    add_test(NAME mix.mashups COMMAND mix_tests "[mashups]")
    add_test(NAME mix.mashupSound COMMAND mix_tests "[mashupSound]")
    add_test(NAME mix.transitionChoices COMMAND mix_tests "[transitionChoices]")
    add_test(NAME mix.build COMMAND mix_tests "[build]")
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME mix.queueOrderPerformance COMMAND mix_tests "[queueOrderPerformance]")
        add_test(NAME mix.mashupPerformance COMMAND mix_tests "[mashupPerformance]")
        # Alone, because it measures time.
        set_tests_properties(mix.queueOrderPerformance mix.mashupPerformance PROPERTIES RUN_SERIAL TRUE)
    endif()

    # With the engine and the stretcher of the app, which the library itself does not know.
    add_executable(mix_sound_tests TransitionSoundTests.cpp)
    target_link_libraries(mix_sound_tests PRIVATE mix audio deejai_tracktion Catch2::Catch2WithMain)
    foreach(case IN ITEMS close double crossfade distant distantEnd unsteady early tempo)
        add_test(NAME mix.sound.${case} COMMAND mix_sound_tests "[${case}]")
        set_tests_properties(mix.sound.${case} PROPERTIES TIMEOUT 120)
    endforeach()
endif()
