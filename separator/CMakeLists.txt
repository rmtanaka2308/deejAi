find_package(FFTW3 CONFIG REQUIRED)

add_library(deejai_separation STATIC
    SegmentSpectrum.cpp
    Separation.cpp)
target_include_directories(deejai_separation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_separation PRIVATE FFTW3::fftw3)

if(BUILD_TESTING)
    add_executable(separator_tests
        tests/SeparationTests.cpp
        tests/SpectrumTests.cpp)
    target_link_libraries(separator_tests PRIVATE deejai_separation Catch2::Catch2WithMain)

    foreach(case IN ITEMS spectrum segments)
        add_test(NAME separator.${case} COMMAND separator_tests "[${case}]")
        set_tests_properties(separator.${case} PROPERTIES TIMEOUT 120)
    endforeach()
endif()
