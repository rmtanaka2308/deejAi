add_library(bridge_host STATIC
    BridgeProcess.cpp
    ProcessTree.cpp)
target_include_directories(bridge_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bridge_host PUBLIC deejai_juce_base)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_test(NAME bridge.acceptance
        COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/acceptance.test.ts")
    set_tests_properties(bridge.acceptance PROPERTIES TIMEOUT 30)
    add_test(NAME bridge.errors
        COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/errors.test.ts")
    set_tests_properties(bridge.errors PROPERTIES TIMEOUT 30)

    add_executable(bridge_host_tests
        tests/BridgeCrashTests.cpp
        tests/BridgeShutdownTests.cpp)
    target_link_libraries(bridge_host_tests PRIVATE
        bridge_host
        audio
        deejai_tracktion
        Catch2::Catch2WithMain)
    target_compile_definitions(bridge_host_tests PRIVATE
        NODE_EXECUTABLE_PATH="${NODE}"
        BRIDGE_PROCESS_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/process.ts"
        STUCK_BRIDGE_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeStuckBridge.mjs"
        FAKE_AGENT_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeClaude.mjs")
    add_test(NAME bridge.crash COMMAND bridge_host_tests "~[shutdown]")
    add_test(NAME bridge.shutdown COMMAND bridge_host_tests "[shutdown]")
    set_tests_properties(bridge.crash PROPERTIES TIMEOUT 30)
    # Opens several Node processes, one app at a time, and measures how long each takes to stop.
    set_tests_properties(bridge.shutdown PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()
