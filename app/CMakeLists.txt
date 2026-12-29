# What the app and its test programs have in common, compiled once.
add_library(deejai_web_page STATIC WebPage.cpp)
target_include_directories(deejai_web_page PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_web_page PUBLIC deejai_juce_gui)
# Alone, so its tests do not link the engine.
add_library(deejai_song_files STATIC SongFiles.cpp)
target_include_directories(deejai_song_files PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_song_files PUBLIC deejai_juce_gui)
# Without the window, so the session tests save like the app.
add_library(deejai_project_saver STATIC ProjectSaver.cpp)
target_include_directories(deejai_project_saver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_project_saver PUBLIC core storage)
# Alone, so its tests do not open the window.
add_library(deejai_preferences STATIC Preferences.cpp)
target_include_directories(deejai_preferences PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_preferences PUBLIC chat contract deejai_juce_base PRIVATE core)
# Without the window nor a real agent, so its tests need neither.
add_library(deejai_chat_host STATIC ChatHost.cpp)
target_include_directories(deejai_chat_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(deejai_chat_host PUBLIC bridge_host chat contract core mcp room)
add_library(deejai_app_session STATIC App.cpp PreviewPlayer.cpp)
target_link_libraries(deejai_app_session PUBLIC core contract storage room deejai_media audio deejai_web_page
    deejai_song_files deejai_project_saver deejai_preferences deejai_chat_host)

# The app looks for the model of the beats and for the separator in its own folder. vcpkg puts onnxruntime.dll there too,
# because the app imports it. The separator needs that one: elsewhere, Windows would give it an older one of its own.
function(deejai_add_app target name source page)
    juce_add_gui_app(${target} PRODUCT_NAME ${name} NEEDS_WEB_BROWSER TRUE NEEDS_WEBVIEW2 TRUE)
    target_sources(${target} PRIVATE ${source})
    target_link_libraries(${target} PRIVATE deejai_app_session ${page})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/models"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${beat_model}"
            "$<TARGET_FILE_DIR:${target}>/models/beat_this_final0.onnx" VERBATIM)
    # Apart from linking the app, so that changing only the separator also arrives there.
    set(folder "${CMAKE_CURRENT_BINARY_DIR}/${target}_artefacts/$<CONFIG>")
    set(files "${PROJECT_SOURCE_DIR}/separator/model/LICENSE-demucs.txt" "${PROJECT_SOURCE_DIR}/media/download.mjs")
    add_custom_command(OUTPUT "${folder}/deejai_separator${CMAKE_EXECUTABLE_SUFFIX}"
            "${folder}/separator/LICENSE-demucs.txt" "${folder}/separator/download.mjs"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${folder}/separator"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:deejai_separator>" "${folder}"
        COMMAND "${CMAKE_COMMAND}" -E copy ${files} "${folder}/separator"
        DEPENDS deejai_separator ${files} VERBATIM)
    add_custom_target(${target}_separator DEPENDS "${folder}/deejai_separator${CMAKE_EXECUTABLE_SUFFIX}")
    add_dependencies(${target} ${target}_separator)
endfunction()

deejai_add_app(deejai_app deejAi Main.cpp ui_assets)

# Node and the bridge go beside the app, where bridge/BundledBridge.cpp looks for them. Apart from linking the
# app, so that changing only the bridge also arrives there, and Node is copied only when its version changes.
file(GLOB bridge_files CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/bridge/*.ts" "${PROJECT_SOURCE_DIR}/bridge/package.json")
list(FILTER bridge_files EXCLUDE REGEX "\\.d\\.ts$")
set(app_folder "${CMAKE_CURRENT_BINARY_DIR}/deejai_app_artefacts/$<CONFIG>")
cmake_path(GET node_program FILENAME node_name)
add_custom_command(OUTPUT "${app_folder}/node/${node_name}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${app_folder}/node"
    COMMAND "${CMAKE_COMMAND}" -E copy "${node_program}" "${node_folder}/LICENSE" "${app_folder}/node"
    DEPENDS "${node_program}" VERBATIM)
# From scratch, so that a file that left the bridge also leaves the app.
add_custom_command(OUTPUT "${app_folder}/bridge/process.ts"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${app_folder}/bridge"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${app_folder}/bridge"
    COMMAND "${CMAKE_COMMAND}" -E copy ${bridge_files} "${app_folder}/bridge"
    COMMAND "${CMAKE_COMMAND}" -E touch "${app_folder}/bridge/process.ts"
    DEPENDS ${bridge_files} VERBATIM)
add_custom_target(deejai_app_bridge DEPENDS "${app_folder}/node/${node_name}" "${app_folder}/bridge/process.ts")
add_dependencies(deejai_app deejai_app_bridge)

if(BUILD_TESTING)
    add_executable(song_files_tests tests/SongFilesTests.cpp)
    target_link_libraries(song_files_tests PRIVATE deejai_song_files Catch2::Catch2WithMain)
    target_compile_definitions(song_files_tests PRIVATE JUCE_STANDALONE_APPLICATION=0)
    add_test(NAME app.songFiles COMMAND song_files_tests "[songFiles]")
    add_test(NAME app.songDrag COMMAND song_files_tests "[songDrag]")
    set_tests_properties(app.songFiles app.songDrag PROPERTIES TIMEOUT 60)

    add_executable(web_page_tests tests/WebPageTests.cpp)
    target_link_libraries(web_page_tests PRIVATE deejai_web_page Catch2::Catch2WithMain)
    target_compile_definitions(web_page_tests PRIVATE JUCE_STANDALONE_APPLICATION=0)
    add_test(NAME app.webPage COMMAND web_page_tests "[web_page]")
    set_tests_properties(app.webPage PROPERTIES TIMEOUT 60)

    add_executable(preferences_tests tests/PreferencesTests.cpp)
    target_link_libraries(preferences_tests PRIVATE deejai_preferences audio deejai_tracktion Catch2::Catch2WithMain)
    add_test(NAME app.preferences COMMAND preferences_tests)
    set_tests_properties(app.preferences PROPERTIES TIMEOUT 60)

    add_executable(chat_host_tests tests/ChatHostTests.cpp)
    # The false agent of the tests of the chat, and the client of the ones of the server.
    target_include_directories(chat_host_tests PRIVATE "${PROJECT_SOURCE_DIR}/chat/tests"
        "${PROJECT_SOURCE_DIR}/mcp/tests")
    target_link_libraries(chat_host_tests PRIVATE deejai_chat_host mix deejai_juce_events_headless
        Catch2::Catch2WithMain)
    add_test(NAME app.chat COMMAND chat_host_tests "[chat_host]")
    set_tests_properties(app.chat PROPERTIES TIMEOUT 60)

    add_executable(recovery_saver_tests tests/RecoverySaverTests.cpp)
    target_link_libraries(recovery_saver_tests PRIVATE deejai_project_saver deejai_juce_events_headless
        Catch2::Catch2WithMain)
    add_test(NAME app.recovery COMMAND recovery_saver_tests "[recovery]")
    set_tests_properties(app.recovery PROPERTIES TIMEOUT 60)

    add_executable(missing_media_tests tests/MissingMediaTests.cpp)
    target_link_libraries(missing_media_tests PRIVATE deejai_project_saver contract audio deejai_tracktion
        Catch2::Catch2WithMain)
    add_test(NAME app.missing COMMAND missing_media_tests "[missing]")
    set_tests_properties(app.missing PROPERTIES TIMEOUT 60)

    # The same app, with a page that tests it.
    deejai_add_app(deejai_self_test deejAi-self-test tests/SelfTest.cpp ui_self_test_assets)
    # The false separator of the session tests.
    target_include_directories(deejai_self_test PRIVATE "${PROJECT_SOURCE_DIR}/tests")
    # In seven parts, because a slow machine could not test the whole screen in time.
    add_test(NAME app.webview COMMAND deejai_self_test --self-test)
    add_test(NAME app.webviewControls COMMAND deejai_self_test --self-test-controls)
    add_test(NAME app.webviewPlayer COMMAND deejai_self_test --self-test-player)
    add_test(NAME app.webviewChange COMMAND deejai_self_test --self-test-change)
    add_test(NAME app.webviewEditor COMMAND deejai_self_test --self-test-editor)
    add_test(NAME app.webviewChat COMMAND deejai_self_test --self-test-chat)
    add_test(NAME app.webviewSetup COMMAND deejai_self_test --self-test-setup)
    add_test(NAME app.order COMMAND deejai_self_test --self-test-order)
    add_test(NAME app.stems COMMAND deejai_self_test --self-test-stems)
    # Alone, because they open a real window and other programs would slow its page down.
    set_tests_properties(app.webview app.webviewControls app.webviewPlayer app.webviewChange app.webviewEditor
        app.webviewChat app.webviewSetup app.order app.stems PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
    add_test(NAME app.analysis COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/analysis.test.mjs"
        "$<TARGET_FILE:deejai_self_test>" "${beat_model}")
    # Runs the beat model, which starts four threads by itself.
    set_tests_properties(app.analysis PROPERTIES TIMEOUT 150 PROCESSORS 4)

    # Measures the interface alone, so it does not link the engine.
    juce_add_gui_app(deejai_benchmark PRODUCT_NAME deejAi-benchmark NEEDS_WEB_BROWSER TRUE NEEDS_WEBVIEW2 TRUE)
    target_sources(deejai_benchmark PRIVATE benchmark/Main.cpp benchmark/TimelineBenchmark.cpp)
    target_link_libraries(deejai_benchmark PRIVATE core deejai_web_page ui_benchmark_assets)

    add_test(NAME app.shipped COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/shipped.test.mjs" "${beat_model}"
        "$<TARGET_FILE:deejai_app>" "$<TARGET_PROPERTY:ui_assets,DEEJAI_BUNDLE>"
        "$<TARGET_FILE:deejai_self_test>" "$<TARGET_PROPERTY:ui_self_test_assets,DEEJAI_BUNDLE>"
        "$<TARGET_FILE:deejai_benchmark>" "$<TARGET_PROPERTY:ui_benchmark_assets,DEEJAI_BUNDLE>")
    set_tests_properties(app.shipped PROPERTIES TIMEOUT 60)
    add_test(NAME app.bridge COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundledBridge.test.mjs"
        "$<TARGET_FILE:deejai_app>" "$<TARGET_FILE:bundled_bridge_probe>" "${PROJECT_SOURCE_DIR}/bridge"
        "${PROJECT_SOURCE_DIR}/THIRD_PARTY.md")
    set_tests_properties(app.bridge PROPERTIES TIMEOUT 60)
endif()
