# Pinned downloads. CI keys its dependency cache on this file, so keep only versions here:
# changing anything else in the build must not throw the cache away.
# Tracktion's pin lives in third_party/tracktion/CMakeLists.txt, next to its patches. Libraries that come
# already compiled, such as Catch2, are pinned in vcpkg.json and cmake/ports.
include(FetchContent)
include("${CMAKE_CURRENT_LIST_DIR}/DownloadCache.cmake")
if(WIN32)
    set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${CMAKE_BINARY_DIR}/sdk" CACHE PATH "WebView2 SDK parent")
    deejai_cached_download(_deejai_webview2_url
        https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4402.50/microsoft.web.webview2.1.0.4402.50.nupkg
        ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b webview2.zip)
    FetchContent_Declare(webview2
        URL "${_deejai_webview2_url}"
        URL_HASH SHA256=ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b
        SOURCE_DIR "${JUCE_WEBVIEW2_PACKAGE_LOCATION}/Microsoft.Web.WebView2")
endif()
# Goes with the app, to run the agent bridge. The hashes are in SHASUMS256.txt, in the folder of the version.
set(node_version 26.15.1)
if(WIN32)
    set(node_url "https://nodejs.org/dist/v${node_version}/node-v${node_version}-win-x64.zip")
    set(node_hash d2547f11d5f9b9d227c73ae32ce7c47ea9acfdf1fe77421268909c5e0c37de1e)
else()
    set(node_url "https://nodejs.org/dist/v${node_version}/node-v${node_version}-linux-x64.tar.xz")
    set(node_hash 382e7f8a496c242fcfa2063d23d7904cb5b0629a6cb059e26548f047511e41ae)
endif()
deejai_cached_download(_deejai_juce_url
    https://codeload.github.com/juce-framework/JUCE/zip/ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a
    1d4d25999df0afe26eceb2f7c2b66847efe64f88bbf95258acc306b8dca4f84a juce.zip)
FetchContent_Declare(juce
    URL "${_deejai_juce_url}"
    URL_HASH SHA256=1d4d25999df0afe26eceb2f7c2b66847efe64f88bbf95258acc306b8dca4f84a)
