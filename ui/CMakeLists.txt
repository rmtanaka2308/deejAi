find_program(NPM NAMES npm.cmd npm REQUIRED)
set(copy "${CMAKE_CURRENT_BINARY_DIR}/copy")
set(stamps "${CMAKE_CURRENT_BINARY_DIR}/stamps")
file(MAKE_DIRECTORY "${stamps}")
configure_file(../docs/design/tokens.css docs/design/tokens.css COPYONLY)

# Runs on every build, and what comes after runs only if a file changed.
add_custom_target(ui_copy
    COMMAND "${CMAKE_COMMAND}" "-DFROM=${CMAKE_CURRENT_SOURCE_DIR}" "-DTO=${copy}" "-DSTAMP=${stamps}/files"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/Mirror.cmake"
    BYPRODUCTS "${stamps}/files" "${copy}/package.json" "${copy}/package-lock.json"
    VERBATIM)
add_custom_command(OUTPUT "${stamps}/npm-ci"
    COMMAND "${NPM}" ci --no-audit --no-fund
    COMMAND "${CMAKE_COMMAND}" -E touch "${stamps}/npm-ci"
    WORKING_DIRECTORY "${copy}"
    DEPENDS ui_copy "${copy}/package.json" "${copy}/package-lock.json"
    VERBATIM)
add_custom_command(OUTPUT "${stamps}/types"
    COMMAND "${NPM}" exec -- tsc --noEmit
    COMMAND "${CMAKE_COMMAND}" -E touch "${stamps}/types"
    WORKING_DIRECTORY "${copy}"
    DEPENDS ui_copy "${stamps}/files" "${stamps}/npm-ci"
    VERBATIM)

# Each program embeds a page of its own, so the app never carries what only tests or measures.
# The mode picks the page; see vite.config.ts.
function(deejai_add_page target mode)
    set(bundle "${CMAKE_CURRENT_BINARY_DIR}/${target}")
    set(files "${bundle}/index.html" "${bundle}/app.js" "${bundle}/app.css")
    add_custom_command(OUTPUT ${files}
        COMMAND "${NPM}" exec -- vite build --mode "${mode}" --outDir "${bundle}" --emptyOutDir
        WORKING_DIRECTORY "${copy}"
        DEPENDS "${stamps}/types" "${CMAKE_CURRENT_BINARY_DIR}/docs/design/tokens.css"
        VERBATIM)
    juce_add_binary_data(${target} SOURCES ${files})
    set_target_properties(${target} PROPERTIES DEEJAI_BUNDLE "${bundle}")
endfunction()

deejai_add_page(ui_assets production)
if(BUILD_TESTING)
    deejai_add_page(ui_self_test_assets selfTest)
    deejai_add_page(ui_benchmark_assets benchmark)
    add_test(NAME ui.bridge COMMAND "${NPM}" test WORKING_DIRECTORY "${copy}")
endif()
