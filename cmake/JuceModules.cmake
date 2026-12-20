# JUCE passes sources through INTERFACE_SOURCES. Give shared modules a single
# owner, retaining their original header, platform and link requirements.
# Libraries without GUI depend only on deejai_juce_base (headers for juce_events);
# each executable chooses the headless or GUI variant of juce_events.
#
# juce_data_structures (in deejai_juce_base) calls into juce_events, while
# juce_events calls into juce_core (also in deejai_juce_base) and, in the GUI
# variant, into juce_gui_extra. Force-loading the single juce_events archive via
# WHOLE_ARCHIVE ahead of its dependencies keeps GNU ld resolution independent of
# consumer link order, including transitive links through Tracktion.
function(deejai_juce_library target)
    add_library(${target} STATIC)
    foreach(module IN LISTS ARGN)
        get_target_property(sources ${module} INTERFACE_SOURCES)
        set_property(TARGET ${module} PROPERTY INTERFACE_SOURCES "")
        target_sources(${target} PRIVATE ${sources})
        target_link_libraries(${target} PUBLIC juce::${module})
    endforeach()
endfunction()

get_target_property(_deejai_juce_events_sources juce_events INTERFACE_SOURCES)
set_property(TARGET juce_events PROPERTY INTERFACE_SOURCES "")

deejai_juce_library(deejai_juce_base juce_core juce_data_structures)
target_link_libraries(deejai_juce_base PUBLIC juce::juce_events)
target_compile_definitions(deejai_juce_base PUBLIC JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)

add_library(deejai_juce_events_headless_lib STATIC ${_deejai_juce_events_sources})
target_link_libraries(deejai_juce_events_headless_lib PUBLIC deejai_juce_base)
add_library(deejai_juce_events_headless INTERFACE)
target_link_libraries(deejai_juce_events_headless INTERFACE
    $<LINK_LIBRARY:WHOLE_ARCHIVE,deejai_juce_events_headless_lib>
    deejai_juce_base)

deejai_juce_library(deejai_juce_gui_modules juce_graphics juce_gui_basics juce_gui_extra)
target_link_libraries(deejai_juce_gui_modules PUBLIC deejai_juce_base)
target_compile_definitions(deejai_juce_gui_modules PUBLIC
    JUCE_WEB_BROWSER=1 JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
set_target_properties(deejai_juce_gui_modules PROPERTIES JUCE_NEEDS_WEB_BROWSER TRUE JUCE_NEEDS_WEBVIEW2 TRUE)
_juce_link_optional_libraries(deejai_juce_gui_modules)

add_library(deejai_juce_events_gui STATIC ${_deejai_juce_events_sources})
target_link_libraries(deejai_juce_events_gui PUBLIC deejai_juce_gui_modules)
add_library(deejai_juce_gui INTERFACE)
target_link_libraries(deejai_juce_gui INTERFACE
    $<LINK_LIBRARY:WHOLE_ARCHIVE,deejai_juce_events_gui>
    deejai_juce_gui_modules)
