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
