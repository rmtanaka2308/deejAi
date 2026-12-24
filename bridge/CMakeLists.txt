add_library(bridge_host STATIC
    BridgeProcess.cpp)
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
        tests/BridgeCrashTests.cpp)
    target_link_libraries(bridge_host_tests PRIVATE
        bridge_host
        audio
        deejai_tracktion
        Catch2::Catch2WithMain)
    target_compile_definitions(bridge_host_tests PRIVATE
        NODE_EXECUTABLE_PATH="${NODE}"
        BRIDGE_PROCESS_SCRIPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/process.ts")
    add_test(NAME bridge.crash COMMAND bridge_host_tests)
    set_tests_properties(bridge.crash PROPERTIES TIMEOUT 30)
endif()
