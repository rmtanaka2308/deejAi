# Check the actual include paths, including private ones, without parsing localized diagnostics.
add_library(tracktion_isolation OBJECT EXCLUDE_FROM_ALL TracktionIsolation.cpp)
foreach(target IN ITEMS core contract storage deejai_media bridge_host deejai_app deejai_project_saver core_tests
                        contract_tests storage_tests storage_crash_writer audio_tests media_tests mix mix_tests room mcp
                        mcp_tests chat chat_tests)
    target_include_directories(tracktion_isolation PRIVATE "$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>")
endforeach()
add_test(NAME build.tracktion_isolation
    COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config "$<CONFIG>" --target tracktion_isolation)

add_test(NAME build.node COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/nodeDownload.test.mjs"
    "${CMAKE_COMMAND}" "${PROJECT_SOURCE_DIR}/cmake/Node.cmake")
set_tests_properties(build.node PROPERTIES TIMEOUT 60)

if(CMAKE_GENERATOR STREQUAL "Ninja")
    get_property(directories DIRECTORY "${PROJECT_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
    foreach(directory IN LISTS directories)
        get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(kind "${target}" TYPE)
            if(kind STREQUAL "EXECUTABLE")
                list(APPEND executables "${target}")
            endif()
        endforeach()
    endforeach()
    add_test(NAME build.juce_unique COMMAND "${CMAKE_COMMAND}"
        "-DNINJA=${CMAKE_MAKE_PROGRAM}" "-DEXECUTABLES=${executables}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/JuceUnique.cmake"
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()

# The session as the app assembles it: bridge, import jobs and playback on a simulated device.
add_executable(session_tests SessionTests.cpp StretchedSongTests.cpp)
target_link_libraries(session_tests PRIVATE contract room mix deejai_media audio deejai_project_saver deejai_tracktion
    Catch2::Catch2WithMain)
target_include_directories(session_tests PRIVATE "${PROJECT_SOURCE_DIR}/media/tests")
target_compile_definitions(session_tests PRIVATE DEEJAI_FALSE_SEPARATOR="$<TARGET_FILE:false_separator>")
add_dependencies(session_tests false_separator)
add_test(NAME session.acceptance COMMAND session_tests "[session]")
set_tests_properties(session.acceptance PROPERTIES TIMEOUT 90)
add_test(NAME session.prepared COMMAND session_tests "[prepared]")
set_tests_properties(session.prepared PROPERTIES TIMEOUT 180)
add_test(NAME session.sala COMMAND session_tests "[sala]")
add_test(NAME session.stretched COMMAND session_tests "[stretched]")
set_tests_properties(session.sala session.stretched PROPERTIES TIMEOUT 60)
add_test(NAME session.save COMMAND session_tests "[save]")
add_test(NAME session.backup COMMAND session_tests "[backup]")
add_test(NAME session.close COMMAND session_tests "[close]")
add_test(NAME session.longPath COMMAND session_tests "[longPath]")
add_test(NAME session.open COMMAND session_tests "[open]~[version]")
add_test(NAME session.openVersion COMMAND session_tests "[version]")
add_test(NAME session.rhythm COMMAND session_tests "[rhythm]")
add_test(NAME session.gaveWay COMMAND session_tests "[gaveWay]")
add_test(NAME session.reopened COMMAND session_tests "[reopened]")
add_test(NAME session.stems COMMAND session_tests "[stems]")
add_test(NAME session.mashup COMMAND session_tests "[mashup]~[mashupStops]")
add_test(NAME session.mashupStops COMMAND session_tests "[mashupStops]")
add_test(NAME session.bridge COMMAND session_tests "[bridge]")
set_tests_properties(session.save session.backup session.close session.longPath session.open session.openVersion
    session.reopened session.stems
    PROPERTIES TIMEOUT 120)
# They render whole mixes, which takes long in Debug.
set_tests_properties(session.rhythm session.gaveWay PROPERTIES TIMEOUT 300)
# They make many sounds of 24 s, and on a busy machine each one takes long.
set_tests_properties(session.mashup session.mashupStops session.bridge PROPERTIES TIMEOUT 600)

# The Sala on top of the same session: files from the disk in, sound of a simulated device out.
add_executable(room_tests RoomTests.cpp RoomChoiceTests.cpp RoomEditorTests.cpp RoomEditorSuggestionTests.cpp
               RoomBridgeTests.cpp RoomMashupTests.cpp RoomRandomTests.cpp RoomReopenedTests.cpp RoomShuffleTests.cpp
               RoomSuggestionTests.cpp RoomTimelineTests.cpp RoomWindowTests.cpp)
target_link_libraries(room_tests PRIVATE room mix storage deejai_media audio deejai_tracktion Catch2::Catch2WithMain)
# One test for each case, because they play whole songs and the whole set takes long.
foreach(case IN ITEMS bars ten volume broken edit next heard short soon tail order again unread reading played jump
             project limit end wait timeline keeps rhythm unready ready
             travels leaves returns cut pick bar held request refusal history historyLate random randomBeat
             arrange arrangeEdit arrangeHold arrangeSound choice editor editorSuggestion bridgeEditor mashupPlace randomOrder randomLate shuffled shuffledBroken shuffledSound shuffledFixed shuffledNear requeueShuffled
             suggestions window windowUnmount windowFeatures randomWindow randomWindowOrder
             windowSame windowTransition windowRequest windowListen windowShuffle windowSound windowSpeeds
             reopenedUndo reopenedBack reopenedBackJump reopenedLate reopenedLateSound reopenedOrder
             reopenedOrderPlaying reopenedOrderKeeps reopenedAnalysis)
    add_test(NAME session.room.${case} COMMAND room_tests "[${case}]")
    set_tests_properties(session.room.${case} PROPERTIES TIMEOUT 120)
endforeach()

# The requests to the AI on a project that a person edits through the contract. Without the engine, which never hears of
# a draft.
add_executable(draft_session_tests DraftSessionTests.cpp)
target_link_libraries(draft_session_tests PRIVATE storage contract deejai_juce_events_headless Catch2::Catch2WithMain)
add_test(NAME session.draft COMMAND draft_session_tests)
set_tests_properties(session.draft PROPERTIES TIMEOUT 60)

# The model that separates songs, from the notice to the stems, through the contract (#483). With the Node of the app, a
# false server in this computer and a false separator.
add_executable(stem_model_tests StemModelTests.cpp)
target_include_directories(stem_model_tests PRIVATE "${PROJECT_SOURCE_DIR}/media/tests")
target_link_libraries(stem_model_tests PRIVATE contract deejai_media deejai_preferences deejai_juce_events_headless
    Catch2::Catch2WithMain)
target_compile_definitions(stem_model_tests PRIVATE
    DEEJAI_FALSE_SEPARATOR="$<TARGET_FILE:false_separator>"
    DEEJAI_NODE="${node_program}"
    DEEJAI_DOWNLOAD_SCRIPT="${PROJECT_SOURCE_DIR}/media/download.mjs")
add_dependencies(stem_model_tests false_separator)
add_test(NAME session.stemModel COMMAND stem_model_tests)
set_tests_properties(session.stemModel PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

# Simulated long-run (soak) tests for the Sala (RNF-01, RNF-13, #32).
add_executable(soak_session_tests SoakSessionTests.cpp)
target_link_libraries(soak_session_tests PRIVATE room mix deejai_media audio deejai_tracktion Catch2::Catch2WithMain)
# 10 min of music take 17 s in Release and more than 200 s in Debug, which made the CI some 6 min longer.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_test(NAME session.soak_short COMMAND soak_session_tests "[soak_short]")
    set_tests_properties(session.soak_short PROPERTIES TIMEOUT 420)
endif()

# Going back to the song before (#211). With the real engine, as room_tests.
add_executable(room_previous_tests RoomPreviousTests.cpp)
target_link_libraries(room_previous_tests PRIVATE room mix deejai_media audio deejai_tracktion Catch2::Catch2WithMain)
# Apart, because each one renders the whole mix to compare with it, which takes long in Debug.
foreach(case IN ITEMS previous previousChange previousPaused)
    add_test(NAME session.room.${case} COMMAND room_previous_tests "[${case}]")
    set_tests_properties(session.room.${case} PROPERTIES TIMEOUT 120)
endforeach()

# What gets ready first when the queue changes (#538). Without the engine: each analysis and each file ends when the
# test says so.
add_executable(room_ready_tests RoomReadyTests.cpp)
target_link_libraries(room_ready_tests PRIVATE room mix deejai_media deejai_juce_events_headless Catch2::Catch2WithMain)
foreach(case IN ITEMS readyAnalysis readyFile readyOrder readyOnce readyKeeps
             readyMovingAnalysis readyMovingFile readyAsked readyManual)
    add_test(NAME session.room.${case} COMMAND room_ready_tests "[${case}]")
    set_tests_properties(session.room.${case} PROPERTIES TIMEOUT 120)
endforeach()

# A song that played goes back to the queue (#285). The clock is simulated, and the engine renders what is heard.
add_executable(room_requeue_tests RoomRequeueTests.cpp)
target_link_libraries(room_requeue_tests PRIVATE room mix storage audio deejai_tracktion Catch2::Catch2WithMain)
foreach(case IN ITEMS requeueEnd requeueAfter requeueQueue requeueSaved)
    add_test(NAME session.room.${case} COMMAND room_requeue_tests "[${case}]")
    set_tests_properties(session.room.${case} PROPERTIES TIMEOUT 120)
endforeach()

# Choosing the transition on an immediate song change (#465). Renders through PlaybackEngine from RoomTools calls.
add_executable(room_immediate_tests RoomImmediateTests.cpp)
target_link_libraries(room_immediate_tests PRIVATE mcp room mix storage deejai_media audio deejai_tracktion
    Catch2::Catch2WithMain)
add_test(NAME session.room.immediate COMMAND room_immediate_tests "[immediate_render]")
set_tests_properties(session.room.immediate PROPERTIES TIMEOUT 180)
