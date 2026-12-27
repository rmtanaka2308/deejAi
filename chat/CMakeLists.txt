add_library(chat STATIC Agents.cpp AiRequest.cpp Chat.cpp ModelChoices.cpp Preview.cpp)
target_include_directories(chat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat PUBLIC bridge_host core mcp room)

if(BUILD_TESTING)
    add_executable(chat_tests tests/AiRequestTests.cpp tests/ChatAgentsTests.cpp
        tests/ChatModelsTests.cpp tests/ChatTests.cpp tests/ShuffleRequestTests.cpp)
    target_link_libraries(chat_tests PRIVATE chat mix deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME session.ai_request COMMAND chat_tests "[ai_request]")
    add_test(NAME session.chat COMMAND chat_tests "[chat]")
    add_test(NAME session.chat_agents COMMAND chat_tests "[chat_agents]")
    add_test(NAME session.chat_models COMMAND chat_tests "[chat_models]")
    add_test(NAME session.chat_shuffle COMMAND chat_tests "[shuffle_request]")
    set_tests_properties(session.ai_request session.chat session.chat_agents session.chat_models session.chat_shuffle
        PROPERTIES TIMEOUT 60)
endif()
