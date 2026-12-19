find_program(NPM NAMES npm.cmd npm REQUIRED)
set(frontend "${CMAKE_CURRENT_BINARY_DIR}")
set(bundle "${frontend}/bundle")
set(assets "${bundle}/index.html" "${bundle}/app.js" "${bundle}/app.css")
foreach(source IN ITEMS package.json package-lock.json tsconfig.json vite.config.ts index.html
                        main.tsx Status.tsx bridge.ts bridge.test.ts Status.test.tsx app.css)
    configure_file("${source}" "${frontend}/${source}" COPYONLY)
    list(APPEND inputs "${frontend}/${source}")
endforeach()
add_custom_command(OUTPUT ${assets}
    COMMAND "${NPM}" ci --no-audit --no-fund
    COMMAND "${NPM}" run build -- --outDir "${bundle}" --emptyOutDir
    WORKING_DIRECTORY "${frontend}"
    DEPENDS ${inputs}
    VERBATIM)
juce_add_binary_data(ui_assets SOURCES ${assets})
if(BUILD_TESTING)
    add_test(NAME ui.bridge COMMAND "${NPM}" test WORKING_DIRECTORY "${frontend}")
endif()
