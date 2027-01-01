# new files are found by themselves. a test is a TEST(name) of test.h, it needs no other place
file(GLOB own_tests CONFIGURE_DEPENDS *.cpp *.h build/*.cpp build/*.h)
file(GLOB_RECURSE game_tests CONFIGURE_DEPENDS game/*.cpp game/*.h)
file(GLOB_RECURSE mod_tests CONFIGURE_DEPENDS mod/*.cpp mod/*.h)

add_executable(rt_meshtool_tests ${own_tests})
target_include_directories(rt_meshtool_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(rt_meshtool_tests PRIVATE rt_meshtool_session rt_meshtool_pretended miniz LibArchive::LibArchive)
add_test(NAME unit COMMAND rt_meshtool_tests "${CMAKE_CURRENT_BINARY_DIR}/unit_$<CONFIG>")

foreach(part game mod)
    if(${part}_tests)
        add_executable(rt_meshtool_${part}_tests main.cpp test.h ${${part}_tests})
        target_include_directories(rt_meshtool_${part}_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(rt_meshtool_${part}_tests PRIVATE rt_meshtool_${part} rt_meshtool_system)
        add_test(NAME ${part} COMMAND rt_meshtool_${part}_tests "${CMAKE_CURRENT_BINARY_DIR}/${part}_$<CONFIG>")
    endif()
endforeach()

add_test(NAME cli_version COMMAND rt_meshtool_cli --version)
string(REPLACE "." "\\." version_pattern "${PROJECT_VERSION}")
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^rt_meshtool ${version_pattern}[\r\n]+$")

add_test(NAME cli_refuses_unknown_option COMMAND rt_meshtool_cli --convert)
set_tests_properties(cli_refuses_unknown_option PROPERTIES WILL_FAIL ON)

add_test(NAME guard COMMAND powershell -NoProfile -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/guard_test.ps1" "${CMAKE_CURRENT_BINARY_DIR}/guard_$<CONFIG>")

# a test that hangs must not hang everybody
get_property(all_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${all_tests} PROPERTIES TIMEOUT 300)
set_tests_properties(unit PROPERTIES TIMEOUT 600) # with the real games it takes minutes on a busy machine

# Manual only: one hardware window, never a CTest or a default build.
add_executable(rt_meshtool_studio_run WIN32 EXCLUDE_FROM_ALL
    studio_run/main.cpp studio_run/fixtures.h studio_run/metrics.h studio_run/graphics.h
    studio_ops/operations.cpp studio_ops/operations.h)
add_program_resources(rt_meshtool_studio_run "Mesh Tool Studio resource check")
target_include_directories(rt_meshtool_studio_run PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(rt_meshtool_studio_run PRIVATE rt_meshtool_window rt_meshtool_pretended
    d3d11 dxgi dxguid psapi shell32 user32 ole32 dwmapi)
