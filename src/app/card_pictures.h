// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

/*
* @brief The small pictures in the list of models, scaled down by windows' own decoder. Needs COM on the calling thread.
* Belongs to one renderer and ends before it.
*/
class c_card_pictures {
public:
	explicit c_card_pictures(fgui::c_renderer& renderer) : m_renderer(renderer) {}
	~c_card_pictures();
	c_card_pictures(const c_card_pictures&) = delete;
	c_card_pictures& operator=(const c_card_pictures&) = delete;

	/*
	* @param content - what tells this picture from an earlier one of the same name, like its hash.
	* @param side - logical units.
	* @return Empty if there is none or it cannot be read.
	*/
	fgui::image_handle get(const std::filesystem::path& file, const std::string& content, float side);

	// one full view, independent of the thumbnail budget and of the zoom level
	fgui::image_handle large(const std::filesystem::path& file, const std::string& content);

	void retry_failed(); // on refocus, a missing file may have been restored

private:
	fgui::image_handle load(const std::filesystem::path& file, uint32_t pixels);

	fgui::c_renderer& m_renderer;
	Microsoft::WRL::ComPtr<IWICImagingFactory> m_factory;
	std::unordered_map<std::string, fgui::image_handle> m_images;
	std::filesystem::path m_file;
	std::string m_content;
	fgui::image_handle m_large{};
};
