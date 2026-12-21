find_package(FFMPEG REQUIRED)
find_package(KeyFinder CONFIG REQUIRED)
find_library(ONNXRUNTIME_LIBRARY NAMES onnxruntime REQUIRED)
find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h REQUIRED)
include(../cmake/BeatModel.cmake)

add_library(deejai_media STATIC
    AudioAnalysis.cpp
    BeatAnalysis.cpp
    BeatGrid.cpp
    KeyEnergyAnalysis.cpp
    LogMel.cpp
    ImportJob.cpp
    PlatformFile.cpp
    WavWriter.cpp
    MediaImporter.cpp)

target_include_directories(deejai_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(deejai_media PRIVATE ${FFMPEG_INCLUDE_DIRS} ${ONNXRUNTIME_INCLUDE_DIR})
target_compile_definitions(deejai_media PRIVATE DEEJAI_BEAT_MODEL="${beat_model}")
target_link_directories(deejai_media PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(deejai_media PUBLIC core PRIVATE ${FFMPEG_LIBRARIES} "${ONNXRUNTIME_LIBRARY}" KeyFinder::keyfinder)

if(BUILD_TESTING)
    add_executable(media_tests
        tests/AudioAnalysisTests.cpp
        tests/BeatGridTests.cpp
        tests/BeatAnalysisTests.cpp
        tests/KeyEnergyAnalysisTests.cpp
        tests/BeatComparison.cpp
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
        DEEJAI_BEAT_MODEL="${beat_model}"
        DEEJAI_MEDIA_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
        JUCE_STANDALONE_APPLICATION=0)

    add_test(NAME media.beats COMMAND media_tests "[beats]")
    add_test(NAME media.keyEnergy COMMAND media_tests "[keyEnergy]")
    add_test(NAME media.beatGrid COMMAND media_tests "[beatGrid]")
    add_test(NAME media.analysis COMMAND media_tests "[analysis]")
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME media.analysisPerformance COMMAND media_tests "[analysisPerformance]")
        add_test(NAME media.keyEnergyPerformance COMMAND media_tests "[keyEnergyPerformance]")
        add_test(NAME media.beatPerformance COMMAND media_tests "[beatPerformance]")
    endif()
    add_test(NAME media.formats COMMAND media_tests "[formats]")
    add_test(NAME media.errors COMMAND media_tests "[errors]")
    add_test(NAME media.robustness COMMAND media_tests "[robustness]")
    set_tests_properties(media.formats media.errors media.robustness PROPERTIES TIMEOUT 60)
endif()
