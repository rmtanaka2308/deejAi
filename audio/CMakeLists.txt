add_library(audio STATIC AudioVersion.cpp Equalizer.cpp MasterLimiter.cpp PlaybackEngine.cpp AudioOutput.cpp CueOutput.cpp PlaybackSession.cpp)
target_include_directories(audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(audio PUBLIC core PRIVATE deejai_tracktion)

if(BUILD_TESTING)
    add_executable(audio_tests AudioVersionTests.cpp)
    target_link_libraries(audio_tests PRIVATE audio Catch2::Catch2WithMain)
    add_test(NAME audio.version COMMAND audio_tests)

    add_executable(playback_tests PlaybackTests.cpp AutomationTests.cpp EqualizerTests.cpp LimiterTests.cpp
        StretchedTests.cpp ../probes/Observe.cpp)
    target_include_directories(playback_tests PRIVATE ../probes)
    target_link_libraries(playback_tests PRIVATE audio storage deejai_tracktion Catch2::Catch2WithMain)
    foreach(suite IN ITEMS hosted render sync syncSequences media lifetime volume eq eqMoves limiter limiter_edges stretched
                         stretchedSteps stretchedLive stretchedNext stretchedFiles stretchedRest slowGraph goneOriginal goneFile)
        add_test(NAME audio.${suite} COMMAND playback_tests "[${suite}]")
        set_tests_properties(audio.${suite} PROPERTIES TIMEOUT 60)
    endforeach()
    # Alone, because they already use most of their time limit without sharing the processor.
    set_tests_properties(audio.syncSequences audio.limiter PROPERTIES RUN_SERIAL TRUE)

    add_executable(audio_output_tests AudioOutputTests.cpp ../probes/Observe.cpp)
    target_include_directories(audio_output_tests PRIVATE ../probes)
    target_link_libraries(audio_output_tests PRIVATE audio deejai_tracktion Catch2::Catch2WithMain)
    foreach(suite IN ITEMS outputVolume sessionVolume)
        add_test(NAME audio.${suite} COMMAND audio_output_tests "[${suite}]")
        set_tests_properties(audio.${suite} PROPERTIES TIMEOUT 60)
    endforeach()

    add_executable(cue_output_tests CueOutputTests.cpp ../probes/Observe.cpp)
    target_include_directories(cue_output_tests PRIVATE ../probes)
    target_link_libraries(cue_output_tests PRIVATE audio deejai_tracktion Catch2::Catch2WithMain)
    foreach(suite IN ITEMS cueTap cueDevices cueMirror cueSlice cueSession)
        add_test(NAME audio.${suite} COMMAND cue_output_tests "[${suite}]")
        set_tests_properties(audio.${suite} PROPERTIES TIMEOUT 60)
    endforeach()
endif()
