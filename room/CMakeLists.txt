add_library(room STATIC AutoOrder.cpp Changes.cpp Mashups.cpp QueueChanges.cpp QueueEdits.cpp Room.cpp ShuffleOrder.cpp
                        SongSound.cpp Suggestions.cpp Timeline.cpp TransitionPreview.cpp)
target_include_directories(room PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(room PUBLIC core mix)

if(BUILD_TESTING)
    add_executable(shuffle_tests ShuffleOrderTests.cpp)
    target_link_libraries(shuffle_tests PRIVATE room deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME session.room.shuffle COMMAND shuffle_tests)

    add_executable(mashups_tests MashupsTests.cpp)
    target_link_libraries(mashups_tests PRIVATE room deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME session.room.mashups COMMAND mashups_tests)
endif()
