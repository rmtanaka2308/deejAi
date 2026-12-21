cmake_minimum_required(VERSION 3.25)
project(deejAi VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/utf-8)
endif()

include(FetchContent)
if(WIN32)
    set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${CMAKE_BINARY_DIR}/sdk" CACHE PATH "WebView2 SDK parent")
    FetchContent_Declare(webview2
        URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4402.50/microsoft.web.webview2.1.0.4402.50.nupkg
        URL_HASH SHA256=ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b
        SOURCE_DIR "${JUCE_WEBVIEW2_PACKAGE_LOCATION}/Microsoft.Web.WebView2")
    FetchContent_MakeAvailable(webview2)
endif()
FetchContent_Declare(juce
    URL https://codeload.github.com/juce-framework/JUCE/zip/ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a
    URL_HASH SHA256=1d4d25999df0afe26eceb2f7c2b66847efe64f88bbf95258acc306b8dca4f84a)
FetchContent_MakeAvailable(juce)
include(cmake/JuceModules.cmake)
add_subdirectory(third_party/tracktion)
include(CTest)
if(BUILD_TESTING)
    FetchContent_Declare(catch2
        URL https://codeload.github.com/catchorg/Catch2/zip/refs/tags/v3.8.1
        URL_HASH SHA256=11e422a9d5a0a1732b3845ebb374c2d17e9d04337f3e717b21210be4ec2ec45b)
    FetchContent_MakeAvailable(catch2)
endif()
add_subdirectory(core)
add_subdirectory(audio)
add_subdirectory(contract)
add_subdirectory(storage)
add_subdirectory(media)
add_subdirectory(bridge)
add_subdirectory(ui)
add_subdirectory(app)
if(BUILD_TESTING)
    add_subdirectory(probes)
    add_subdirectory(tests)
endif()
