add_library(mix STATIC Transition.cpp)
target_include_directories(mix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mix PUBLIC deejai_media)

if(BUILD_TESTING)
    add_executable(mix_tests TransitionTests.cpp)
    target_link_libraries(mix_tests PRIVATE mix deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME mix.transition COMMAND mix_tests "[transition]")
endif()
