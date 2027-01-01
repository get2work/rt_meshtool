# SPDX-License-Identifier: GPL-3.0-or-later
# Manual only: opens a real window and needs a saved model.
add_executable(rt_meshtool_gpu_proof WIN32 main.cpp measurements.h)
target_link_libraries(rt_meshtool_gpu_proof PRIVATE rt_meshtool_gpu flashgui::flashgui d3d11 dxgi psapi shell32 user32 dwmapi)
