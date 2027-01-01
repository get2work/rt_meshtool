add_library(rt_meshtool_pretended STATIC
    pretend.cpp
    pretend.h
)
target_link_libraries(rt_meshtool_pretended PUBLIC rt_meshtool_session)

add_executable(rt_meshtool_demo WIN32
    states.cpp
    states.h
    winmain.cpp
)
add_program_resources(rt_meshtool_demo "rt_meshtool demo")
target_include_directories(rt_meshtool_demo PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(rt_meshtool_demo PRIVATE rt_meshtool_window rt_meshtool_pretended shell32)

# The same card reader as the real library, without creating a library at run time.
function(demo_card folder picture)
    set(destination "$<TARGET_FILE_DIR:rt_meshtool_demo>/demo_cards/${folder}")
    add_custom_command(TARGET rt_meshtool_demo POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/assets/preview_${picture}.png" "${destination}/card.png"
        VERBATIM)
endfunction()
demo_card(frost shenhe)
demo_card(ember aether)
demo_card(rose shenhe)
demo_card(dawn aether)
demo_card(tide shenhe)
