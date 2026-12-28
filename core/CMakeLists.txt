add_library(core
    Version.cpp
    ProjectModel.cpp
    ProjectFolder.cpp
    CommandExecutor.cpp
    ChangeNotes.cpp
    CommandBus.cpp
    DraftConflicts.cpp
    Draft.cpp
    DraftSession.cpp
    JobManager.cpp
    ThreadPriority.cpp)
target_include_directories(core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(core PRIVATE deejai_juce_base)
target_compile_definitions(core PRIVATE APP_MAJOR=${PROJECT_VERSION_MAJOR}
    APP_MINOR=${PROJECT_VERSION_MINOR} APP_PATCH=${PROJECT_VERSION_PATCH})
if(BUILD_TESTING)
    add_executable(core_tests
        VersionTests.cpp
        ClipFadesTests.cpp
        CommandBusTests.cpp
        CommandBusHistoryTests.cpp
        CommandBusPropertyTests.cpp
        DraftConflictsTests.cpp
        DraftTests.cpp
        QueueTests.cpp
        QueueReplacesTests.cpp
        MashupRecipeTests.cpp
        JobManagerTests.cpp)
    target_link_libraries(core_tests PRIVATE core deejai_juce_events_headless Catch2::Catch2WithMain)
    target_compile_definitions(core_tests PRIVATE EXPECTED_VERSION="${PROJECT_VERSION}")
    add_test(NAME core.version COMMAND core_tests "~[command_bus]~[jobs]~[fades]~[draft]")
    add_test(NAME core.fades COMMAND core_tests "[fades]")
    add_test(NAME core.command_bus COMMAND core_tests "[command_bus]")
    add_test(NAME core.draft COMMAND core_tests "[draft]")
    add_test(NAME core.jobs COMMAND core_tests "[jobs]")
    # A body that ignores the shutdown would hang instead of failing.
    set_tests_properties(core.jobs PROPERTIES TIMEOUT 60)
endif()
