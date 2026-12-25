add_library(mcp STATIC Http.cpp RoomTools.cpp Server.cpp)
target_include_directories(mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mcp PUBLIC contract room PRIVATE deejai_juce_base)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_executable(mcp_tests tests/RoomToolsTests.cpp tests/ServerTests.cpp)
    target_link_libraries(mcp_tests PRIVATE mcp deejai_juce_events_headless Catch2::Catch2WithMain)
    target_compile_definitions(mcp_tests PRIVATE
        NODE_EXECUTABLE_PATH="${NODE}"
        MCP_CLIENT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/client.mjs")
    add_test(NAME mcp.server COMMAND mcp_tests "[mcp]")
    add_test(NAME mcp.room COMMAND mcp_tests "[tools]")
    set_tests_properties(mcp.server mcp.room PROPERTIES TIMEOUT 120)
    # Alone, because it checks that each tool answers within 50 ms.
    set_tests_properties(mcp.room PROPERTIES RUN_SERIAL TRUE)
endif()
