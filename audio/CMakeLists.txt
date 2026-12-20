add_library(audio STATIC AudioVersion.cpp)
target_include_directories(audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(audio PRIVATE deejai_tracktion)

if(BUILD_TESTING)
    add_executable(audio_tests AudioVersionTests.cpp)
    target_link_libraries(audio_tests PRIVATE audio Catch2::Catch2WithMain)
    add_test(NAME audio.version COMMAND audio_tests)
endif()
