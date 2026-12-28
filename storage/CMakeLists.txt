add_library(storage
    PathUtils.cpp
    AtomicFile.cpp
    FolderLock.cpp
    ProjectCodec.cpp
    Autosave.cpp
    ProjectSession.cpp
    SessionFolder.cpp)
target_include_directories(storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(storage PUBLIC core contract)

if(BUILD_TESTING)
    add_executable(storage_crash_writer
        CrashWriterMain.cpp)
    target_link_libraries(storage_crash_writer PRIVATE storage deejai_juce_events_headless)

    add_executable(storage_project_holder
        ProjectHolderMain.cpp)
    target_link_libraries(storage_project_holder PRIVATE storage deejai_juce_events_headless)

    add_executable(storage_tests
        StorageTests.cpp
        CrashRecoveryTests.cpp
        ProjectInUseTests.cpp
        QueueReplacesTests.cpp
        RecoveryBaseTests.cpp
        RegressionTests.cpp
        SavedStemsTests.cpp
        SessionFolderTests.cpp
        UnsavedRecoveryTests.cpp)
    target_link_libraries(storage_tests PRIVATE storage deejai_juce_events_headless Catch2::Catch2WithMain)
    target_compile_definitions(storage_tests PRIVATE
        STORAGE_CRASH_WRITER_PATH="$<TARGET_FILE:storage_crash_writer>"
        STORAGE_PROJECT_HOLDER_PATH="$<TARGET_FILE:storage_project_holder>")
    # Only their paths reach the tests, so nothing else says they must be built too.
    add_dependencies(storage_tests storage_crash_writer storage_project_holder)
    add_test(NAME storage.persistence COMMAND storage_tests)
    # Alone, because it checks that 800 buses are validated in under 150 ms.
    set_tests_properties(storage.persistence PROPERTIES RUN_SERIAL TRUE)
endif()
