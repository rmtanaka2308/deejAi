find_program(NPM NAMES npm.cmd npm REQUIRED)
set(frontend "${CMAKE_CURRENT_BINARY_DIR}")
configure_file(../docs/design/tokens.css ../docs/design/tokens.css COPYONLY)
list(APPEND inputs "${frontend}/../docs/design/tokens.css")
set(bundle "${frontend}/bundle")
set(assets "${bundle}/index.html" "${bundle}/app.js" "${bundle}/app.css")
foreach(source IN ITEMS package.json package-lock.json tsconfig.json vite.config.ts index.html
                        contract.generated.ts commands.ts commands.test.ts jobs.test.ts commandTransport.ts
                        main.tsx Status.tsx bridge.ts bridge.test.ts Status.test.tsx app.css
                        arrangement.ts player.ts PlayerScreen.tsx PlayerScreen.test.tsx
                        timelineCoords.ts timelineCoords.test.ts timelineData.ts timelineData.test.ts
                        timelineRenderer.ts timelineBenchmark.ts timelineBenchmark.test.ts
                        TimelineBenchmarkApp.tsx
                        scenes.html room/state.ts room/rules.ts room/texts.ts room/scenes.ts
                        room/Room.tsx room/Header.tsx room/Player.tsx room/Queue.tsx room/Notices.tsx
                        room/Action.tsx room/useMove.ts room/useKeptFocus.ts room/room.css room/gallery.tsx room/gallery.css
                        room/testing.tsx room/Room.test.tsx room/Suggestion.tsx room/Editor.tsx
                        room/Editing.test.tsx)
    configure_file("${source}" "${frontend}/${source}" COPYONLY)
    list(APPEND inputs "${frontend}/${source}")
endforeach()
set(installed "${frontend}/npm-ci.stamp")
add_custom_command(OUTPUT "${installed}"
    COMMAND "${NPM}" ci --no-audit --no-fund
    COMMAND "${CMAKE_COMMAND}" -E touch "${installed}"
    WORKING_DIRECTORY "${frontend}"
    DEPENDS "${frontend}/package.json" "${frontend}/package-lock.json"
    VERBATIM)
add_custom_command(OUTPUT ${assets}
    COMMAND "${NPM}" run build -- --outDir "${bundle}" --emptyOutDir
    WORKING_DIRECTORY "${frontend}"
    DEPENDS ${inputs} "${installed}"
    VERBATIM)
juce_add_binary_data(ui_assets SOURCES ${assets})
if(BUILD_TESTING)
    add_test(NAME ui.bridge COMMAND "${NPM}" test WORKING_DIRECTORY "${frontend}")
endif()
