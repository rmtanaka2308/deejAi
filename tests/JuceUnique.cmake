cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS audio_tests deejai_app audio_probe tracktion_probe)
    if(NOT required IN_LIST EXECUTABLES)
        message(FATAL_ERROR "Missing expected executable ${required}")
    endif()
endforeach()

# Inspect transitive object inputs, even if the linker would silently skip a duplicate.
foreach(target IN LISTS EXECUTABLES)
    execute_process(COMMAND "${NINJA}" -t inputs "${target}"
        OUTPUT_VARIABLE inputs COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\\" "/" inputs "${inputs}")
    string(REGEX MATCHALL "/juce_[a-zA-Z0-9_]+[.](cpp|c)[.](obj|o)" objects "${inputs}")
    if(target STREQUAL "audio_tests" AND NOT "/juce_events.cpp.obj" IN_LIST objects
       AND NOT "/juce_events.cpp.o" IN_LIST objects)
        message(FATAL_ERROR "Missing JUCE objects in ${target}")
    endif()
    set(seen "")
    foreach(object IN LISTS objects)
        if(object IN_LIST seen)
            message(SEND_ERROR "${target} links multiple copies of ${object}")
        endif()
        list(APPEND seen "${object}")
    endforeach()
endforeach()
