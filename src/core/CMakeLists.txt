execute_process(
    COMMAND git rev-parse --short=10 --verify HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE commit
    ERROR_QUIET # a source archive has none
    OUTPUT_STRIP_TRAILING_WHITESPACE
)

# new files are found by themselves, nobody has to name them here
file(GLOB_RECURSE game_sources CONFIGURE_DEPENDS game/*.cpp game/*.h unity/*.cpp unity/*.h)
file(GLOB_RECURSE mod_sources CONFIGURE_DEPENDS mod/*.cpp mod/*.h image/*.cpp image/*.h)
file(GLOB build_sources CONFIGURE_DEPENDS *.cpp *.h build/*.cpp build/*.h sp/*.cpp sp/*.h)

# one library for each part, so that each can be built and tested without the others
function(add_core_library name)
    set(units ${ARGN})
    list(FILTER units INCLUDE REGEX "\\.cpp$")
    if(units)
        add_library(${name} STATIC ${ARGN})
        set(scope PUBLIC)
    else()
        add_library(${name} INTERFACE) # nothing to compile yet
        set(scope INTERFACE)
    endif()
    target_include_directories(${name} ${scope} "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(${name} ${scope} rt_meshtool_options)
endfunction()

add_core_library(rt_meshtool_game ${game_sources})
add_core_library(rt_meshtool_mod ${mod_sources})
if(mod_sources)
    get_target_property(type rt_meshtool_mod TYPE)
    if(NOT type STREQUAL INTERFACE_LIBRARY)
        target_link_libraries(rt_meshtool_mod PUBLIC rt_meshtool_game)
    endif()
endif()

add_core_library(rt_meshtool_core ${build_sources})
target_compile_definitions(rt_meshtool_core PRIVATE RT_MESHTOOL_VERSION="${PROJECT_VERSION}" RT_MESHTOOL_COMMIT="${commit}")
target_link_libraries(rt_meshtool_core PUBLIC rt_meshtool_mod rt_meshtool_game PRIVATE miniz)
