find_package(FFMPEG REQUIRED)

add_library(deejai_media STATIC
    ImportJob.cpp
    PlatformFile.cpp
    WavWriter.cpp
    MediaImporter.cpp)

target_include_directories(deejai_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(deejai_media PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(deejai_media PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(deejai_media PUBLIC core PRIVATE ${FFMPEG_LIBRARIES})

if(BUILD_TESTING)
    add_executable(media_tests
        tests/BeatAnalysisTests.cpp
        tests/TestFixtures.cpp
        tests/ImportJobTests.cpp
        tests/MediaImporterTests.cpp
        tests/MediaRobustnessTests.cpp)

    target_include_directories(media_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        ${FFMPEG_INCLUDE_DIRS})
    target_link_directories(media_tests PRIVATE ${FFMPEG_LIBRARY_DIRS})
    target_link_libraries(media_tests PRIVATE
        deejai_media
        contract
        ${FFMPEG_LIBRARIES}
        juce::juce_audio_formats
        deejai_juce_events_headless
        Catch2::Catch2WithMain)
    if(WIN32)
        target_link_libraries(media_tests PRIVATE psapi)
    endif()
    target_compile_definitions(media_tests PRIVATE
        DEEJAI_MEDIA_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
        JUCE_STANDALONE_APPLICATION=0)

    add_test(NAME media.beats COMMAND media_tests "[beats]")
    add_test(NAME media.beatPerformance COMMAND media_tests "[beatPerformance]" CONFIGURATIONS Release)
    add_test(NAME media.formats COMMAND media_tests "[formats]")
    add_test(NAME media.errors COMMAND media_tests "[errors]")
    add_test(NAME media.robustness COMMAND media_tests "[robustness]")
    set_tests_properties(media.formats media.errors media.robustness PROPERTIES TIMEOUT 60)
endif()
