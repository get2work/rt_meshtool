# finds vcpkg, so that "cmake --preset release" works in any prompt: VCPKG_ROOT, else the copy inside visual studio
set(VCPKG_TARGET_TRIPLET "x64-windows-static" CACHE STRING "")

if(DEFINED CMAKE_TOOLCHAIN_FILE)
    return()
endif()

set(toolchain "")
if(DEFINED ENV{VCPKG_ROOT})
    cmake_path(SET toolchain NORMALIZE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
endif()

if(NOT EXISTS "${toolchain}")
    set(program_files "ProgramFiles(x86)") # $ENV{} does not take the brackets directly
    set(vswhere "$ENV{${program_files}}/Microsoft Visual Studio/Installer/vswhere.exe")
    if(EXISTS "${vswhere}")
        execute_process(
            COMMAND "${vswhere}" -latest -prerelease -products * -utf8 -find "VC\\vcpkg\\scripts\\buildsystems\\vcpkg.cmake"
            OUTPUT_VARIABLE toolchain
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        cmake_path(SET toolchain NORMALIZE "${toolchain}")
    endif()
endif()

if(NOT EXISTS "${toolchain}")
    message(FATAL_ERROR "vcpkg was not found. Add \"vcpkg package manager\" in the Visual Studio Installer, or set VCPKG_ROOT")
endif()
set(CMAKE_TOOLCHAIN_FILE "${toolchain}" CACHE FILEPATH "")
