juce_add_binary_data(contract_schema NAMESPACE ContractData HEADER_NAME ContractData.h
    SOURCES v1.schema.json)
target_sources(engine PRIVATE CommandBridge.cpp Snapshot.cpp Validation.cpp Json.cpp)
target_include_directories(engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(engine PRIVATE contract_schema)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_test(NAME contract.generated COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/generate.mjs" --check)
    add_test(NAME contract.generator COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/generate.test.mjs")
    add_executable(contract_tests ContractTests.cpp)
    target_link_libraries(contract_tests PRIVATE engine Catch2::Catch2WithMain)
    add_test(NAME contract.bridge COMMAND contract_tests)
endif()
