add_library(bridge_host STATIC
    BridgeProcess.cpp
    BundledBridge.cpp
    ProcessTree.cpp)
target_include_directories(bridge_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bridge_host PUBLIC deejai_juce_base)

if(BUILD_TESTING)
    # With the Node that goes with the app, not the one of this computer.
    add_test(NAME bridge.acceptance
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/acceptance.test.ts")
    set_tests_properties(bridge.acceptance PROPERTIES TIMEOUT 30)
    add_test(NAME bridge.errors
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/errors.test.ts")
    set_tests_properties(bridge.errors PROPERTIES TIMEOUT 30)

    # Run by app.bridge, from a copy of the folder of the app.
    add_executable(bundled_bridge_probe tests/BundledBridgeProbe.cpp)
    target_link_libraries(bundled_bridge_probe PRIVATE bridge_host deejai_juce_events_headless)

    add_executable(bridge_host_tests
        tests/BridgeCrashTests.cpp
        tests/BridgeOpenTests.cpp
        tests/BridgeShutdownTests.cpp)
    target_link_libraries(bridge_host_tests PRIVATE
        bridge_host
        audio
        deejai_tracktion
        Catch2::Catch2WithMain)
    target_compile_definitions(bridge_host_tests PRIVATE
        NODE_EXECUTABLE_PATH="${node_program}"
        BRIDGE_PROCESS_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/process.ts"
        STUCK_BRIDGE_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeStuckBridge.mjs"
        SILENT_BRIDGE_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeSilentBridge.mjs"
        PAUSED_BRIDGE_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakePausedBridge.mjs"
        FAKE_AGENT_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeClaude.mjs")
    add_test(NAME bridge.crash COMMAND bridge_host_tests "~[shutdown]~[send]~[open]~[ping]")
    add_test(NAME bridge.open COMMAND bridge_host_tests "[open]")
    add_test(NAME bridge.ping COMMAND bridge_host_tests "[ping]")
    add_test(NAME bridge.shutdown COMMAND bridge_host_tests "[shutdown]")
    add_test(NAME bridge.send COMMAND bridge_host_tests "[send]")
    set_tests_properties(bridge.crash bridge.ping bridge.send PROPERTIES TIMEOUT 30)
    # Open several Node processes, one app at a time.
    set_tests_properties(bridge.open bridge.shutdown PROPERTIES TIMEOUT 60)
    # Alone, because they measure how long the app takes to answer, open, ping, or leave.
    set_tests_properties(bridge.acceptance bridge.crash bridge.open bridge.ping bridge.shutdown bridge.send PROPERTIES RUN_SERIAL TRUE)
endif()
