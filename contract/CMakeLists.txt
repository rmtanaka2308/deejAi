juce_add_binary_data(contract_schema NAMESPACE ContractData HEADER_NAME ContractData.h
    SOURCES v1.schema.json)
add_library(contract CommandBridge.cpp Snapshot.cpp Validation.cpp Json.cpp)
target_include_directories(contract PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(contract PUBLIC core PRIVATE contract_schema)

# Json.cpp uses CommandExecutor.h. Reuse JUCE headers without compiling its modules again.
target_include_directories(contract PRIVATE "$<TARGET_PROPERTY:juce::juce_data_structures,INTERFACE_INCLUDE_DIRECTORIES>")
target_compile_definitions(contract PRIVATE JUCE_USE_CURL=0
    "$<TARGET_PROPERTY:juce::juce_data_structures,INTERFACE_COMPILE_DEFINITIONS>")

if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_test(NAME contract.generated COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/generate.mjs" --check)
    add_test(NAME contract.generator COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/generate.test.mjs")
    add_executable(contract_tests ContractTests.cpp)
    target_link_libraries(contract_tests PRIVATE contract Catch2::Catch2WithMain)
    add_test(NAME contract.bridge COMMAND contract_tests)
endif()
