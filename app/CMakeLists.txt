juce_add_gui_app(deejai_app PRODUCT_NAME deejAi NEEDS_WEB_BROWSER TRUE NEEDS_WEBVIEW2 TRUE)
target_sources(deejai_app PRIVATE Main.cpp TimelineBenchmark.cpp)
target_compile_definitions(deejai_app PRIVATE JUCE_WEB_BROWSER=1 JUCE_USE_CURL=0
    JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
target_link_libraries(deejai_app PRIVATE core contract ui_assets juce::juce_gui_extra)
if(BUILD_TESTING)
    add_test(NAME app.webview COMMAND deejai_app --self-test)
    set_tests_properties(app.webview PROPERTIES TIMEOUT 45)
endif()
