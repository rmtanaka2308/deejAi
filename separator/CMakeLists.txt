add_library(deejai_separation STATIC Checkpoint.cpp)
target_include_directories(deejai_separation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_separation PRIVATE deejai_media)

if(BUILD_TESTING)
    add_executable(separator_tests tests/CheckpointTests.cpp)
    target_link_libraries(separator_tests PRIVATE deejai_separation deejai_media Catch2::Catch2WithMain)

    foreach(case IN ITEMS checkpoint)
        add_test(NAME separator.${case} COMMAND separator_tests "[${case}]")
        set_tests_properties(separator.${case} PROPERTIES TIMEOUT 120)
    endforeach()
endif()
