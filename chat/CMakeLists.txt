add_library(chat STATIC Accounts.cpp Agents.cpp AiRequest.cpp AutoMode.cpp Chat.cpp ModelChoices.cpp Preview.cpp)
target_include_directories(chat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat PUBLIC bridge_host core mcp mix room)

if(BUILD_TESTING)
    add_executable(chat_tests tests/AiRequestTests.cpp tests/AutoModeTests.cpp tests/ChatAgentsTests.cpp
        tests/ChatModelsTests.cpp tests/ChatOpenRouterTests.cpp tests/ChatTests.cpp tests/MashupRequestTests.cpp tests/ShuffleRequestTests.cpp)
    # For the desk of the mashups.
    target_include_directories(chat_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests")
    target_link_libraries(chat_tests PRIVATE chat mix deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME session.ai_request COMMAND chat_tests "[ai_request]")
    add_test(NAME session.chat COMMAND chat_tests "[chat]")
    add_test(NAME session.chat_agents COMMAND chat_tests "[chat_agents]")
    add_test(NAME session.chat_models COMMAND chat_tests "[chat_models]")
    add_test(NAME session.chat_shuffle COMMAND chat_tests "[shuffle_request]")
    add_test(NAME session.chat_mashup COMMAND chat_tests "[mashup_request]")
    add_test(NAME session.chat_auto_mode COMMAND chat_tests "[auto_mode]")
    set_tests_properties(session.ai_request session.chat session.chat_agents session.chat_models session.chat_shuffle
        session.chat_mashup session.chat_auto_mode PROPERTIES TIMEOUT 60)
endif()
