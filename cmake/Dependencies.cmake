# Pinned downloads. CI keys its dependency cache on this file, so keep only versions here:
# changing anything else in the build must not throw the cache away.
# Tracktion's pin lives in third_party/tracktion/CMakeLists.txt, next to its patches.
include(FetchContent)
if(WIN32)
    set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${CMAKE_BINARY_DIR}/sdk" CACHE PATH "WebView2 SDK parent")
    FetchContent_Declare(webview2
        URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4402.50/microsoft.web.webview2.1.0.4402.50.nupkg
        URL_HASH SHA256=ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b
        SOURCE_DIR "${JUCE_WEBVIEW2_PACKAGE_LOCATION}/Microsoft.Web.WebView2")
endif()
FetchContent_Declare(juce
    URL https://codeload.github.com/juce-framework/JUCE/zip/ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a
    URL_HASH SHA256=1d4d25999df0afe26eceb2f7c2b66847efe64f88bbf95258acc306b8dca4f84a)
FetchContent_Declare(catch2
    URL https://codeload.github.com/catchorg/Catch2/zip/refs/tags/v3.8.1
    URL_HASH SHA256=11e422a9d5a0a1732b3845ebb374c2d17e9d04337f3e717b21210be4ec2ec45b)
