add_library(mcp STATIC Http.cpp Server.cpp)
target_include_directories(mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mcp PUBLIC contract PRIVATE deejai_juce_base)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_executable(mcp_tests tests/ServerTests.cpp)
    target_link_libraries(mcp_tests PRIVATE mcp deejai_juce_events_headless Catch2::Catch2WithMain)
    target_compile_definitions(mcp_tests PRIVATE
        NODE_EXECUTABLE_PATH="${NODE}"
        MCP_CLIENT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/client.mjs")
    add_test(NAME mcp.server COMMAND mcp_tests)
    set_tests_properties(mcp.server PROPERTIES TIMEOUT 120)
endif()
