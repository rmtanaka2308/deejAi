find_package(FFMPEG REQUIRED)
find_package(FFTW3 CONFIG REQUIRED)
find_package(KeyFinder CONFIG REQUIRED)
find_library(ONNXRUNTIME_LIBRARY NAMES onnxruntime REQUIRED)
find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h REQUIRED)

add_library(deejai_media STATIC
    AnalysisCache.cpp
    AudioAnalysis.cpp
    BeatAnalysis.cpp
    BeatAttacks.cpp
    BeatGrid.cpp
    CacheFiles.cpp
    ChildProgram.cpp
    ChordAnalysis.cpp
    CoverArt.cpp
    FlacWriter.cpp
    KeyEnergyAnalysis.cpp
    LogMel.cpp
    Loudness.cpp
    ImportJob.cpp
    Mashup.cpp
    MashupJob.cpp
    PlatformFile.cpp
    Sha256.cpp
    SeparatorProgram.cpp
    StemCache.cpp
    StemMix.cpp
    StemModel.cpp
    StretchCache.cpp
    TimeStretch.cpp
    WavReader.cpp
    WavWriter.cpp
    MediaImporter.cpp
    ProjectAnalyses.cpp
    ProjectSpectra.cpp
    ProjectStems.cpp
    ProjectStretches.cpp
    Resampler.cpp
    Spectrum.cpp)

target_include_directories(deejai_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(deejai_media PRIVATE ${FFMPEG_INCLUDE_DIRS} ${ONNXRUNTIME_INCLUDE_DIR})
target_link_directories(deejai_media PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(deejai_media PUBLIC core PRIVATE deejai_signalsmith ${FFMPEG_LIBRARIES} "${ONNXRUNTIME_LIBRARY}" KeyFinder::keyfinder FFTW3::fftw3)
# Names the model in the cache of analyses, so another model never reuses them.
target_compile_definitions(deejai_media PRIVATE DEEJAI_BEAT_MODEL_SHA256="${beat_hash}")

# Unoptimized, the stretcher makes Debug tests take minutes longer. This only changes how these files are compiled:
# iterator checks and the runtime library stay the same, so they still link with the rest. See also TimeStretch.cpp.
set_source_files_properties(TimeStretch.cpp Resampler.cpp PROPERTIES COMPILE_OPTIONS
    "$<$<CONFIG:Debug>:$<IF:$<CXX_COMPILER_ID:MSVC>,/Ob2,-O2>>")

if(BUILD_TESTING)
    # In the place of deejai_separator, which needs the weights and takes minutes.
    add_executable(false_separator tests/FalseSeparator.cpp)
    target_link_libraries(false_separator PRIVATE deejai_media deejai_juce_events_headless)

    add_executable(media_tests
        tests/AnalysisCacheTests.cpp
        tests/AnalysisJobTests.cpp
        tests/AudioAnalysisTests.cpp
        tests/BeatGridTests.cpp
        tests/BeatAnalysisTests.cpp
        tests/BeatAttacksTests.cpp
        tests/KeyEnergyAnalysisTests.cpp
        tests/LoudnessTests.cpp
        tests/BeatComparison.cpp
        tests/TestFixtures.cpp
        tests/ImportJobTests.cpp
        tests/MashupTests.cpp
        tests/MediaImporterTests.cpp
        tests/MediaRobustnessTests.cpp
        tests/ReadyStemsTests.cpp
        tests/SeparatorProgramTests.cpp
        tests/StemMixTests.cpp
        tests/StemTests.cpp
        tests/StretchCacheTests.cpp
        tests/StretchJobTests.cpp
        tests/TimeStretchTests.cpp)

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
        DEEJAI_FALSE_SEPARATOR="$<TARGET_FILE:false_separator>"
        DEEJAI_MEDIA_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
        JUCE_STANDALONE_APPLICATION=0)

    add_test(NAME media.beats COMMAND media_tests "[beats]")
    add_test(NAME media.beatPosition COMMAND media_tests "[beatPosition]")
    add_test(NAME media.beatAttacks COMMAND media_tests "[beatAttacks]")
    add_test(NAME media.keyEnergy COMMAND media_tests "[keyEnergy]")
    add_test(NAME media.loudness COMMAND media_tests "[loudness]")
    add_test(NAME media.beatGrid COMMAND media_tests "[beatGrid]")
    add_test(NAME media.analysis COMMAND media_tests "[analysis]")
    add_test(NAME media.analysisJobs COMMAND media_tests "[analysisJobs]")
    add_test(NAME media.spectrum COMMAND media_tests "[spectrum]")
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        # A process of its own, because it compares the memory peak of the whole process.
        add_test(NAME media.analysisPerformance COMMAND media_tests "[analysisPerformance]")
        add_test(NAME media.keyEnergyPerformance COMMAND media_tests "[keyEnergyPerformance]")
        add_test(NAME media.beatPerformance COMMAND media_tests "[beatPerformance]")
        add_test(NAME media.stretchPerformance COMMAND media_tests "[stretchPerformance]")
        # Alone, because they measure time.
        set_tests_properties(media.analysisPerformance media.keyEnergyPerformance media.beatPerformance
            media.stretchPerformance PROPERTIES RUN_SERIAL TRUE)
    endif()
    add_test(NAME media.stretch COMMAND media_tests "[stretch]")
    add_test(NAME media.stretchPitch COMMAND media_tests "[stretchPitch]")
    add_test(NAME media.stretchCache COMMAND media_tests "[stretchCache]")
    add_test(NAME media.stemMix COMMAND media_tests "[stemMix]")
    add_test(NAME media.stretchJobs COMMAND media_tests "[stretchJobs]")
    add_dependencies(media_tests false_separator)
    add_test(NAME media.separatorProgram COMMAND media_tests "[separatorProgram]")
    # Alone, because it measures how long the program takes to end.
    set_tests_properties(media.separatorProgram PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME media.stems COMMAND media_tests "[stems]")
    add_test(NAME media.download
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/download.test.mjs")
    set_tests_properties(media.download PROPERTIES TIMEOUT 60)
    add_test(NAME media.mashup COMMAND media_tests "[mashup]")
    # Each in a process of its own, so memory freed by other tests cannot hide what this one uses.
    add_test(NAME media.stretchMemory COMMAND media_tests "[stretchMemory]")
    add_test(NAME media.stretchPitchMemory COMMAND media_tests "[stretchPitchMemory]")
    add_test(NAME media.mashupMemory COMMAND media_tests "[mashupMemory]")
    add_test(NAME media.formats COMMAND media_tests "[formats]")
    add_test(NAME media.errors COMMAND media_tests "[errors]")
    add_test(NAME media.robustness COMMAND media_tests "[robustness]")
    # Alone, because it checks that a cancellation answers within 100 ms.
    set_tests_properties(media.robustness PROPERTIES RUN_SERIAL TRUE)
    # First, because it is by far the longest and would otherwise finish alone.
    set_tests_properties(media.analysis PROPERTIES COST 1000)
    # The beat model starts four threads by itself (BeatAnalysis.cpp), so these run with no other test.
    set_tests_properties(media.beats media.beatPosition media.analysisJobs PROPERTIES PROCESSORS 4)
    # These wait, with a deadline, for jobs on low-priority threads, which Windows barely runs while other tests keep
    # every core busy.
    set_tests_properties(media.spectrum media.stretchJobs media.stems PROPERTIES PROCESSORS 4)
    set_tests_properties(media.formats media.errors media.robustness PROPERTIES TIMEOUT 60)
endif()
