add_executable(audio_probe AudioProbe.cpp Observe.cpp)
target_link_libraries(audio_probe PRIVATE deejai_juce_events_headless juce::juce_audio_formats juce::juce_audio_devices)
add_test(NAME audio.offline COMMAND audio_probe)

add_executable(output_probe OutputProbe.cpp)
target_link_libraries(output_probe PRIVATE audio deejai_tracktion)

add_executable(tracktion_probe TracktionProbe.cpp Observe.cpp)
target_link_libraries(tracktion_probe PRIVATE deejai_tracktion)

add_executable(load_probe LoadProbe.cpp Observe.cpp)
target_link_libraries(load_probe PRIVATE deejai_tracktion)

add_executable(stretch_probe StretchProbe.cpp Observe.cpp)
target_link_libraries(stretch_probe PRIVATE deejai_tracktion)
add_test(NAME stretch.control COMMAND stretch_probe --selftest)

add_executable(tracktion_patch_tests TracktionPatchTests.cpp)
target_link_libraries(tracktion_patch_tests PRIVATE deejai_tracktion Catch2::Catch2WithMain)
add_test(NAME tracktion.patches COMMAND tracktion_patch_tests)

# Named "audio." so the filter for the audio engine in AGENTS.md also runs it.
set(DEEJAI_BLOCK_PROBE_SOURCES BlockMeter.cpp BlockProbe.cpp Observe.cpp PacedDevice.cpp ThreadCpu.cpp)
add_executable(block_probe BlockProbeMain.cpp ${DEEJAI_BLOCK_PROBE_SOURCES})
target_link_libraries(block_probe PRIVATE deejai_tracktion)

add_executable(block_probe_tests BlockProbeTests.cpp ${DEEJAI_BLOCK_PROBE_SOURCES})
target_link_libraries(block_probe_tests PRIVATE deejai_tracktion Catch2::Catch2WithMain)
add_test(NAME audio.block_probe COMMAND block_probe_tests)
set_tests_properties(audio.block_probe PROPERTIES TIMEOUT 120)

set(DEEJAI_SOAK_SOURCES BlockMeter.cpp Observe.cpp PacedDevice.cpp SoakRunner.cpp ThreadCpu.cpp)
add_executable(deejai_soak SoakMain.cpp ${DEEJAI_SOAK_SOURCES})
target_link_libraries(deejai_soak PRIVATE room mix deejai_media audio deejai_tracktion)

add_executable(deejai_soak_tests SoakTests.cpp ${DEEJAI_SOAK_SOURCES})
target_link_libraries(deejai_soak_tests PRIVATE room mix deejai_media audio deejai_tracktion Catch2::Catch2WithMain)
if(WIN32)
    target_link_libraries(deejai_soak PRIVATE psapi)
    target_link_libraries(deejai_soak_tests PRIVATE psapi)
endif()
add_test(NAME audio.soak COMMAND deejai_soak_tests)
set_tests_properties(audio.soak PROPERTIES TIMEOUT 120)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(DEEJAI_PROBE_WRAPS
        -Wl,--wrap=pthread_mutex_lock
        -Wl,--wrap=pthread_mutex_trylock
        -Wl,--wrap=pthread_rwlock_rdlock
        -Wl,--wrap=pthread_rwlock_wrlock
        -Wl,--wrap=pthread_rwlock_tryrdlock
        -Wl,--wrap=pthread_rwlock_trywrlock
        -Wl,--wrap=pthread_cond_wait
        -Wl,--wrap=pthread_cond_timedwait
        -Wl,--wrap=sem_wait
        -Wl,--wrap=sem_trywait
        -Wl,--wrap=free
        -Wl,--wrap=malloc
        -Wl,--wrap=calloc
        -Wl,--wrap=realloc
        -Wl,--wrap=posix_memalign)
    target_link_options(playback_tests PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(audio_output_tests PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(audio_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(tracktion_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(load_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(stretch_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(block_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(block_probe_tests PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(deejai_soak PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(deejai_soak_tests PRIVATE ${DEEJAI_PROBE_WRAPS})
endif()
