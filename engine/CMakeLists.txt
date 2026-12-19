add_library(engine
    Version.cpp
    ProjectModel.cpp
    CommandExecutor.cpp
    CommandBus.cpp
    JobManager.cpp)
target_include_directories(engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(engine PRIVATE juce::juce_data_structures)
target_compile_definitions(engine PRIVATE APP_MAJOR=${PROJECT_VERSION_MAJOR}
    APP_MINOR=${PROJECT_VERSION_MINOR} APP_PATCH=${PROJECT_VERSION_PATCH} JUCE_USE_CURL=0)
if(BUILD_TESTING)
    add_executable(engine_tests
        VersionTests.cpp
        CommandBusTests.cpp
        CommandBusPropertyTests.cpp
        JobManagerTests.cpp)
    target_link_libraries(engine_tests PRIVATE engine Catch2::Catch2WithMain)
    target_compile_definitions(engine_tests PRIVATE EXPECTED_VERSION="${PROJECT_VERSION}")
    add_test(NAME engine.version COMMAND engine_tests "~[command_bus]~[jobs]")
    add_test(NAME engine.command_bus COMMAND engine_tests "[command_bus]")
    add_test(NAME engine.jobs COMMAND engine_tests "[jobs]")
    # A body that ignores the shutdown would hang instead of failing.
    set_tests_properties(engine.jobs PROPERTIES TIMEOUT 60)
endif()
