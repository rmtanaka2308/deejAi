juce_add_binary_data(contract_schema NAMESPACE ContractData HEADER_NAME ContractData.h
    SOURCES v1.schema.json)
add_library(contract CommandBridge.cpp Snapshot.cpp Validation.cpp Json.cpp)
target_include_directories(contract PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(contract PUBLIC core PRIVATE contract_schema deejai_juce_base)

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_test(NAME contract.generated COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/generate.mjs" --check)
    add_test(NAME contract.generator COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/generate.test.mjs")
    add_executable(contract_tests ContractTests.cpp ChangeEventTests.cpp RoomContractTests.cpp
        ChatContractTests.cpp)
    target_link_libraries(contract_tests PRIVATE contract deejai_juce_events_headless Catch2::Catch2WithMain)
    add_test(NAME contract.bridge COMMAND contract_tests)
endif()
