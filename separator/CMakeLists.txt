find_package(FFTW3 CONFIG REQUIRED)

add_library(deejai_separation STATIC
    Checkpoint.cpp
    SegmentSpectrum.cpp
    Separation.cpp)
target_include_directories(deejai_separation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_separation PRIVATE deejai_media FFTW3::fftw3)

if(BUILD_TESTING)
    add_executable(separator_tests
        tests/CheckpointTests.cpp
        tests/SeparationTests.cpp
        tests/SpectrumTests.cpp)
    target_link_libraries(separator_tests PRIVATE deejai_separation deejai_media Catch2::Catch2WithMain)

    foreach(case IN ITEMS checkpoint spectrum segments)
        add_test(NAME separator.${case} COMMAND separator_tests "[${case}]")
        set_tests_properties(separator.${case} PROPERTIES TIMEOUT 120)
    endforeach()
endif()
