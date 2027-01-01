// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>

namespace rt_meshtool {
	/*
	* @brief Load the embedded logo once per renderer. Needs COM on the calling thread.
	* @return Empty on failure. Unload the image before the renderer goes away.
	*/
	fgui::image_handle load_brand_image(fgui::c_renderer& renderer);
}
