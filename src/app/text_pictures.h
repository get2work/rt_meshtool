// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

/*
* @return Whether FlashGUI can draw all of the text itself. It has the letters from U+0020 to U+00FF.
*/
bool is_plain(std::string_view text);

struct s_text_picture {
	fgui::image_handle m_image{};
	fgui::s_pointf m_size{};    // of the picture, logical units
	float m_left = 0.f;         // from its edge to where the text begins
	float m_width = 0.f;        // of the text
	float m_height = 0.f;
	bool m_cut = false;         // it was longer than the room
};

/*
* @brief Texts with other letters, drawn by DirectWrite with whatever fonts have them. White, so that the draw can tint them.
* Belongs to one renderer and ends before it.
*/
class c_text_pictures {
public:
	explicit c_text_pictures(fgui::c_renderer& renderer);
	~c_text_pictures();
	c_text_pictures(const c_text_pictures&) = delete;
	c_text_pictures& operator=(const c_text_pictures&) = delete;

	void begin_frame() { ++m_frame; }

	/*
	* @param desc - family, size and weight as FlashGUI takes them.
	* @param room - logical units. A longer text gets several lines with wrap, else it is cut.
	* @return Without an image if DirectWrite failed. Good for this frame.
	*/
	const s_text_picture& get(std::string_view text, const fgui::s_text_desc& desc, float room, bool wrap);

	// zero allows any number of lines; positive limits trim the last line with an ellipsis
	const s_text_picture& get_lines(std::string_view text, const fgui::s_text_desc& desc, float room, int max_lines);

private:
	struct s_entry {
		s_text_picture m_picture;
		uint32_t m_frame = 0;
	};

	s_text_picture draw(std::wstring_view text, const fgui::s_text_desc& desc, float size, float width, int max_lines);
	void drop_old();

	fgui::c_renderer& m_renderer;
	Microsoft::WRL::ComPtr<IDWriteFactory> m_factory;
	std::unordered_map<std::string, s_entry> m_entries;
	uint32_t m_frame = 0;
};
