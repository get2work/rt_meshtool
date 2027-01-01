// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/ui.h>

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "app/card_pictures.h"
#include "app/text_pictures.h"

namespace rt_meshtool {
	struct s_model_row;
}

/*
* @brief What the page needs beyond FlashGUI: texts in all languages, shortened paths and the pictures of the models. Between
* begin_frame and end_frame it draws through the ui that it was given.
*/
class c_widgets {
public:
	explicit c_widgets(fgui::c_renderer& renderer);
	~c_widgets();

	/*
	* @param percent - UI size: 80, 90, 100, 110 or 125. Other values use 100.
	* @brief Apply between frames. The ui keeps a pointer to this object.
	*/
	void style(fgui::c_ui_context& ui, int percent = 100);
	float scaled(float units) const { return units * m_scale; }

	void begin_frame(fgui::c_ui_context& ui);
	void retry_failed_cards() { m_cards.retry_failed(); }

	/*
	* @param seconds - since the last frame.
	* @brief After the ui's end_frame, for the tooltip that lies above everything.
	* @return Like s_ui_output::m_redraw_after.
	*/
	float end_frame(fgui::c_renderer& renderer, float seconds);

	// First in the body row. A zero width omits that side.
	void studio_panels(float left, float right, float height);
	void source_mesh(float height);
	void wordmark();
	void character_heading(std::string_view text);
	void parts_rule();
	void section_heading(std::string_view text);
	void studio_heading(std::string_view text);
	bool library_card(fgui::c_ui_key key, const rt_meshtool::s_model_row& row, bool selected);

	void label(std::string_view text, const fgui::s_ui_label_desc& desc = {});
	void draw_text(const fgui::s_rectf& bounds, std::string_view text, const fgui::s_ui_label_desc& desc = {}, bool hovered = false);
	// Call while hovered or keyboard-focused, also for names outside FlashGUI's font.
	void tip(const fgui::s_rectf& bounds, std::string_view text);

	/*
	* @brief Looks like a field that cannot be edited. A path that is too long is shortened in the middle, the tooltip has all of it.
	*/
	void path_box(fgui::c_ui_key key, std::string_view path, std::string_view hint);

	/*
	* @return true if the user chose another one.
	*/
	bool choice(fgui::c_ui_key key, int& index, const std::vector<std::string>& items);
	float choice_room() const { return m_choice_room; } // for the text of the last choice

	/*
	* @return true while a text is typed that the field itself can only show as question marks.
	*/
	bool name_field(fgui::c_ui_key key, std::string& value, const fgui::s_ui_text_field_desc& desc);

	/*
	* @return true if it was clicked. The fallback initial opens the viewer too.
	*/
	bool card(fgui::c_ui_key key, const std::filesystem::path& file, const std::string& content, std::string_view name, float side);
	fgui::image_handle card_image(const std::filesystem::path& file, const std::string& content) { return m_cards.large(file, content); }

	void thumbnail(const fgui::s_ui_item& item, fgui::image_handle image, bool waiting, std::string_view why,
		const fgui::s_rectf* crop = nullptr);

	struct s_option_card {
		std::string_view m_name;
		fgui::image_handle m_image{};
		bool m_chosen = false;
		bool m_failed = false;  // the name is all there is
		std::string_view m_why; // of a failure
	};

	/*
	* @param width - the picture is as high, the name below it.
	* @return true if it was picked, by a click, Space or Enter.
	*/
	bool option_card(const fgui::s_ui_item& item, const s_option_card& card, float width);
	float option_card_height(float width) const;

	/*
	* @param waiting - true: it is being drawn. Without image and waiting: why stands in it.
	* @param fitted - at the default zoom and centre, before the GPU applies the camera.
	*/
	void picture_plate(const fgui::s_rectf& bounds, fgui::image_handle image, bool waiting, std::string_view why,
		float zoom, fgui::s_pointf offset, bool fitted);

	std::string shortened(std::string_view path, float room);

private:
	static void paint(fgui::c_ui_context& ui, const fgui::s_ui_paint& paint, void* user);
	fgui::s_text_desc describe(const fgui::s_ui_label_desc& desc) const;
	float width_of(std::string_view text);
	float snapped(float units) const;
	void wrapped(std::string_view text, const fgui::s_ui_label_desc& desc);
	void backdrop(fgui::s_rectf bounds, float opacity);
	void reflection(const fgui::s_rectf& bounds, fgui::s_color color, bool trailing = false);
	void feather(const fgui::s_rectf& bounds, const fgui::s_rectf& frame);
	void plate(const fgui::s_rectf& bounds, fgui::ui_color border, float width, float hover, float press);
	fgui::s_rectf library_portrait(const fgui::s_ui_item& item, const rt_meshtool::s_model_row& row, bool selected);
	void image_in(const fgui::s_rectf& bounds, fgui::image_handle image, float inset, bool enabled);

	fgui::c_renderer& m_renderer;
	c_text_pictures m_texts;
	c_card_pictures m_cards;
	fgui::image_handle m_studio{}, m_brand{};
	fgui::c_ui_context* m_ui = nullptr;
	float m_scale = 1.f;
	uint32_t m_serial = 0; // for the keys of labels

	// from the painter, of the last control
	fgui::s_rectf m_field{}, m_item{};
	bool m_editing = false, m_item_hot = false;

	uint64_t m_typing_name = 0;
	float m_choice_room = 200.f;
	std::unordered_map<std::string, float> m_rooms;       // of wrapped texts in the last frame
	std::unordered_map<std::string, std::string> m_paths; // shortened ones
	bool m_again = false; // something needs one more frame

	struct s_tip {
		std::string m_text;
		fgui::s_rectf m_bounds{};
	};
	s_tip m_tip, m_shown_tip;
	float m_waited = 0.f;
};
