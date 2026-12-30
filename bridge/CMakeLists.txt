add_library(bridge_host STATIC
    BridgeAgentLink.cpp
    BridgeProcess.cpp
    BundledBridge.cpp
    ProcessTree.cpp)
target_include_directories(bridge_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bridge_host PUBLIC deejai_juce_base)

if(BUILD_TESTING)
    add_test(NAME bridge.openRouter
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/openRouter.test.ts")
    set_tests_properties(bridge.openRouter PROPERTIES TIMEOUT 30)
    # With the Node that goes with the app, not the one of this computer.
    add_test(NAME bridge.acceptance
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/acceptance.test.ts")
    set_tests_properties(bridge.acceptance PROPERTIES TIMEOUT 30)
    add_test(NAME bridge.accounts
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/accounts.test.ts")
    set_tests_properties(bridge.accounts PROPERTIES TIMEOUT 30)
    add_test(NAME bridge.errors
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/errors.test.ts")
    set_tests_properties(bridge.errors PROPERTIES TIMEOUT 30)

    add_test(NAME bridge.models
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/models.test.ts")
    set_tests_properties(bridge.models PROPERTIES TIMEOUT 30)

    add_test(NAME bridge.session
        COMMAND "${node_program}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/session.test.ts")
    set_tests_properties(bridge.session PROPERTIES TIMEOUT 30)

    # Run by app.bridge, from a copy of the folder of the app.
    add_executable(bundled_bridge_probe tests/BundledBridgeProbe.cpp)
    target_link_libraries(bundled_bridge_probe PRIVATE bridge_host deejai_juce_events_headless)

    add_executable(bridge_host_tests
        tests/AgentLinkTests.cpp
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
        SCRIPTED_BRIDGE_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeScriptedBridge.mjs"
        FAKE_MCP_SERVER_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/runFakeMcpServer.ts"
        FAKE_AGENT_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fakeClaude.mjs")
    add_test(NAME bridge.crash COMMAND bridge_host_tests "~[shutdown]~[send]~[open]~[ping]~[link]")
    add_test(NAME bridge.open COMMAND bridge_host_tests "[open]")
    add_test(NAME bridge.ping COMMAND bridge_host_tests "[ping]")
    add_test(NAME bridge.shutdown COMMAND bridge_host_tests "[shutdown]")
    add_test(NAME bridge.send COMMAND bridge_host_tests "[send]")
    add_test(NAME bridge.link COMMAND bridge_host_tests "[link][api]")
    add_test(NAME bridge.link_order COMMAND bridge_host_tests "[link][order]")
    add_test(NAME bridge.link_limits COMMAND bridge_host_tests "[link][limit]")
    add_test(NAME bridge.link_loss COMMAND bridge_host_tests "[link][loss]")
    set_tests_properties(bridge.crash bridge.ping bridge.send PROPERTIES TIMEOUT 30)
    # Open several Node processes, one app at a time.
    set_tests_properties(bridge.open bridge.shutdown bridge.link bridge.link_order
        bridge.link_limits bridge.link_loss PROPERTIES TIMEOUT 60)
    # Alone, because they measure how long the app takes to answer, open, ping, or leave.
    set_tests_properties(bridge.acceptance bridge.crash bridge.open bridge.ping bridge.shutdown bridge.send
        bridge.link bridge.link_order bridge.link_limits bridge.link_loss PROPERTIES RUN_SERIAL TRUE)
endif()
