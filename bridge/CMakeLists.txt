if(BUILD_TESTING)
    find_program(NODE node REQUIRED)
    add_test(NAME bridge.acceptance
        COMMAND "${NODE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/acceptance.test.ts")
    set_tests_properties(bridge.acceptance PROPERTIES TIMEOUT 30)
endif()
