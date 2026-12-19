option(DEEJAI_TEST_TRACKTION "Build the F0-4 Tracktion experiment" OFF)

add_executable(audio_probe AudioProbe.cpp Observe.cpp)
target_link_libraries(audio_probe PRIVATE juce::juce_audio_formats juce::juce_audio_devices)
target_compile_definitions(audio_probe PRIVATE JUCE_USE_CURL=0)
add_test(NAME audio.offline COMMAND audio_probe)

if(DEEJAI_TEST_TRACKTION)
    # Last commit before Tracktion commit b17c8d41 moved to JUCE develop's readSampleData/ChannelsSlice API,
    # which is incompatible with the project's pinned JUCE 9.0.7 (ae9ad0d7).
    FetchContent_Declare(tracktion
        URL https://codeload.github.com/Tracktion/tracktion_engine/zip/7fc40718905c2e98804584831725cb39810681e5
        URL_HASH SHA256=428ea858b248d2c696e245b691099eb860c7815836dab439d0c75249243df252
        SOURCE_SUBDIR modules)
    FetchContent_MakeAvailable(tracktion)
    add_executable(tracktion_probe TracktionProbe.cpp Observe.cpp)
    target_link_libraries(tracktion_probe PRIVATE tracktion::tracktion_engine)
    add_executable(load_probe LoadProbe.cpp Observe.cpp)
    target_link_libraries(load_probe PRIVATE tracktion::tracktion_engine)
    foreach(probe tracktion_probe load_probe)
        target_compile_definitions(${probe} PRIVATE
            JUCE_USE_CURL=0
            JUCE_WEB_BROWSER=0
            JUCE_MODAL_LOOPS_PERMITTED=1
            TRACKTION_ENABLE_TIMESTRETCH_SOUNDTOUCH=1)
        if(MSVC)
            target_compile_options(${probe} PRIVATE /bigobj)
        endif()
    endforeach()
endif()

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
        -Wl,--wrap=malloc
        -Wl,--wrap=calloc
        -Wl,--wrap=realloc
        -Wl,--wrap=posix_memalign)
    target_link_options(audio_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    if(TARGET tracktion_probe)
        target_link_options(tracktion_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
        target_link_options(load_probe PRIVATE ${DEEJAI_PROBE_WRAPS})
    endif()
endif()
