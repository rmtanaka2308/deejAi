juce_add_gui_app(deejai_app PRODUCT_NAME deejAi NEEDS_WEB_BROWSER TRUE NEEDS_WEBVIEW2 TRUE)
target_sources(deejai_app PRIVATE App.cpp benchmark/TimelineBenchmark.cpp)
target_link_libraries(deejai_app PRIVATE core contract deejai_media audio ui_assets deejai_juce_gui)
# The app looks for the model in its own folder. vcpkg puts onnxruntime.dll there too, because the app imports it.
add_custom_command(TARGET deejai_app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:deejai_app>/models"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${beat_model}"
        "$<TARGET_FILE_DIR:deejai_app>/models/beat_this_final0.onnx" VERBATIM)
if(BUILD_TESTING)
    add_test(NAME app.webview COMMAND deejai_app --self-test)
    set_tests_properties(app.webview PROPERTIES TIMEOUT 45)
    add_test(NAME app.analysis COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/analysis.test.mjs"
        "$<TARGET_FILE:deejai_app>" "${beat_model}")
    set_tests_properties(app.analysis PROPERTIES TIMEOUT 150)
endif()
