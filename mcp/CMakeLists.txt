add_library(mcp STATIC Http.cpp RoomTools.cpp Server.cpp)
target_include_directories(mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mcp PUBLIC contract room PRIVATE deejai_juce_base)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_executable(mcp_tests tests/ImmediateTransitionTests.cpp tests/MashupToolsTests.cpp tests/RoomToolsTests.cpp
        tests/ServerTests.cpp tests/SetTransitionTests.cpp)
    # For the desks of the tests of the Sala.
    target_include_directories(mcp_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests")
    target_link_libraries(mcp_tests PRIVATE mcp mix deejai_juce_events_headless Catch2::Catch2WithMain)
    target_compile_definitions(mcp_tests PRIVATE
        NODE_EXECUTABLE_PATH="${NODE}"
        MCP_CLIENT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/client.mjs")
    add_test(NAME mcp.server COMMAND mcp_tests "[mcp]")
    add_test(NAME mcp.room COMMAND mcp_tests "[tools]")
    add_test(NAME mcp.transition COMMAND mcp_tests "[set_transition]")
    add_test(NAME mcp.immediate COMMAND mcp_tests "[immediate_transition]")
    add_test(NAME mcp.mashup COMMAND mcp_tests "[mashup_tools]")
    set_tests_properties(mcp.server mcp.room mcp.transition mcp.immediate mcp.mashup PROPERTIES TIMEOUT 120)
    # Alone, because they check that each tool answers within 50 ms.
    set_tests_properties(mcp.room mcp.transition mcp.immediate mcp.mashup PROPERTIES RUN_SERIAL TRUE)
endif()
