cmake_minimum_required(VERSION 4.2) # the first one that knows visual studio 2026

include(cmake/vcpkg.cmake) # before project(), which reads the toolchain

project(rt_meshtool VERSION 0.1.8 LANGUAGES C CXX RC)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "rt_meshtool needs msvc and x64, see README.md")
endif()

set(FLASHGUI_DIR "external/flashgui" CACHE STRING "Source folder of FlashGUI. A relative path counts from the root of this repository")

# static, so that nobody has to install a redistributable. flashgui is built with the same one, a mix does not link
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# release gets a pdb too. the default is for flashgui, which asks for an older cmake
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase)
set(CMAKE_POLICY_DEFAULT_CMP0141 NEW)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT rt_meshtool)

add_compile_options(/MP)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF) # there are none, and the scan reads every file twice

cmake_path(ABSOLUTE_PATH FLASHGUI_DIR BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE flashgui_source)
if(NOT EXISTS "${flashgui_source}/CMakeLists.txt")
    message(FATAL_ERROR "FlashGUI is not in ${flashgui_source}. Run: git submodule update --init")
endif()
add_subdirectory("${flashgui_source}" "${CMAKE_BINARY_DIR}/flashgui" EXCLUDE_FROM_ALL SYSTEM)
set_target_properties(flashgui PROPERTIES FOLDER external)

# what all targets of this repository share
add_library(rt_meshtool_options INTERFACE)
target_compile_features(rt_meshtool_options INTERFACE cxx_std_20)
target_compile_definitions(rt_meshtool_options INTERFACE NOMINMAX UNICODE _UNICODE
    # files of strangers are read here: an index out of range ends the program in a release build too, it reads nothing it should not
    _MSVC_STL_HARDENING=1
)
target_compile_options(rt_meshtool_options INTERFACE /W4 /sdl /permissive- /utf-8)
target_link_options(rt_meshtool_options INTERFACE
    # the exe names its pdb without the folder of whoever built it. not %_PDB%: the generator multiplies the percent signs
    /PDBALTPATH:$<TARGET_PDB_FILE_NAME:$<TARGET_PROPERTY:NAME>>
    $<$<CONFIG:Release>:/DEBUG>
    $<$<CONFIG:Release>:/INCREMENTAL:NO>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

add_subdirectory(external/miniz)
add_subdirectory(src/core)
add_subdirectory(src/gpu)
add_subdirectory(src/system)
add_subdirectory(src/session)
add_subdirectory(src/app)
add_subdirectory(src/demo)
add_subdirectory(src/cli)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
    add_subdirectory(tests/gpu_proof)
endif()
