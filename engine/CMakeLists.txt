add_library(engine Version.cpp)
target_include_directories(engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(engine PRIVATE APP_MAJOR=${PROJECT_VERSION_MAJOR}
    APP_MINOR=${PROJECT_VERSION_MINOR} APP_PATCH=${PROJECT_VERSION_PATCH})
if(BUILD_TESTING)
    add_executable(engine_tests VersionTests.cpp)
    target_link_libraries(engine_tests PRIVATE engine Catch2::Catch2WithMain)
    add_test(NAME engine.version COMMAND engine_tests)
endif()
