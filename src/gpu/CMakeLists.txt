# SPDX-License-Identifier: GPL-3.0-or-later
find_program(rt_meshtool_fxc NAMES fxc.exe HINTS
    "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    "[HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots;KitsRoot10]/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/10.0.26100.0/x64"
    REQUIRED
)

add_library(rt_meshtool_gpu STATIC figure_gpu.cpp figure_gpu.h)
target_link_libraries(rt_meshtool_gpu PUBLIC rt_meshtool_core PRIVATE d3d11 dxgi)
target_include_directories(rt_meshtool_gpu PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")

function(figure_shader name stage entry)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/figure_${stage}.hlsl.txt")
    set(header "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/${name}.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
        COMMAND "${rt_meshtool_fxc}" /nologo /WX /O3 /T ${stage}_5_0 /E ${entry} ${ARGN} /Vn ${name} /Fh "${header}" "${source}"
        DEPENDS "${source}" "${rt_meshtool_fxc}"
        VERBATIM
    )
    target_sources(rt_meshtool_gpu PRIVATE "${header}")
endfunction()

figure_shader(figure_vs vs main)
figure_shader(figure_ps ps main)
figure_shader(cutout_ps ps main /D CUTOUT=1)
figure_shader(resolve_vs vs resolve)
figure_shader(resolve_ps ps resolve)
