# everything but the entry point, the demo has another one
add_library(rt_meshtool_window STATIC
    brand.cpp
    brand.h
    card_pictures.cpp
    card_pictures.h
    choices.cpp
    dialogs.cpp
    layers.h
    page.cpp
    page.h
    preview_target.cpp
    preview_target.h
    preview_pictures.cpp
    preview_pictures.h
    resource.h
    shell.cpp
    shell.h
    studio.cpp
    text_pictures.cpp
    text_pictures.h
    widgets.cpp
    widgets.h
    window.cpp
    window.h
)
target_link_libraries(rt_meshtool_window PUBLIC rt_meshtool_session flashgui::flashgui)
target_link_libraries(rt_meshtool_window PRIVATE rt_meshtool_gpu ole32 shell32 user32 windowscodecs)

# a resource in a library would be left out by the linker
function(add_program_resources target title)
    target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/app/program.rc" "${PROJECT_SOURCE_DIR}/src/app/texts.rc")
    string(REPLACE "." "," numbers "${PROJECT_VERSION}")
    set_property(SOURCE "${PROJECT_SOURCE_DIR}/src/app/program.rc" TARGET_DIRECTORY ${target} PROPERTY COMPILE_DEFINITIONS
        "RT_MESHTOOL_NUMBERS=${numbers}" "RT_MESHTOOL_TEXT=\"${PROJECT_VERSION}\"" "RT_MESHTOOL_NAME=\"${target}\"" "RT_MESHTOOL_TITLE=\"${title}\"")
    set_property(SOURCE "${PROJECT_SOURCE_DIR}/src/app/program.rc" TARGET_DIRECTORY ${target} APPEND PROPERTY OBJECT_DEPENDS
        "${PROJECT_SOURCE_DIR}/assets/rt_meshtool.ico" "${PROJECT_SOURCE_DIR}/assets/rt_meshtool.png")
endfunction()

add_executable(rt_meshtool WIN32 winmain.cpp)
add_program_resources(rt_meshtool "rt_meshtool")
target_include_directories(rt_meshtool PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(rt_meshtool PRIVATE rt_meshtool_window)
