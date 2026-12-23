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

# Listening program of F1-18. Disposable: see Splice.h.
find_package(FFMPEG REQUIRED)
include(../cmake/BeatModel.cmake)
add_executable(splice_probe SpliceProbe.cpp Splice.cpp)
target_link_libraries(splice_probe PRIVATE mix audio deejai_tracktion)
target_compile_definitions(splice_probe PRIVATE DEEJAI_BEAT_MODEL="${beat_model}")
add_executable(splice_tests SpliceTests.cpp Splice.cpp ../media/tests/TestFixtures.cpp)
target_include_directories(splice_tests PRIVATE ../media/tests ${FFMPEG_INCLUDE_DIRS})
target_link_directories(splice_tests PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(splice_tests PRIVATE mix audio deejai_tracktion ${FFMPEG_LIBRARIES} Catch2::Catch2WithMain)
target_compile_definitions(splice_tests PRIVATE
    DEEJAI_BEAT_MODEL="${beat_model}"
    DEEJAI_MEDIA_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/media/testdata")
# One test each, because analyzing two songs in debug takes long.
foreach(suite IN ITEMS meter joined double clicks fades refused files)
    add_test(NAME mix.splice_${suite} COMMAND splice_tests "[${suite}]")
    set_tests_properties(mix.splice_${suite} PROPERTIES TIMEOUT 120)
endforeach()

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
    target_link_options(audio_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(tracktion_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(load_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    target_link_options(stretch_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
endif()
