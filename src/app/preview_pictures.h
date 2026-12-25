// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/convert.h"

/*
* @brief Pictures of the mod that is open, with any of its options, drawn on a thread of their own in the order the page asks for them
* in a frame. What the page no longer asks for is dropped, a picture that is drawn already stays until the next mod. Belongs to one
* renderer and ends before it.
*/
class c_preview_pictures {
public:
	/*
	* @param open - null: there are no pictures.
	* @param wake - from the worker, when a picture is done.
	*/
	c_preview_pictures(fgui::c_renderer& renderer, rt_meshtool::open_preview_function* open, std::function<void()> wake);
	~c_preview_pictures();
	c_preview_pictures(const c_preview_pictures&) = delete;
	c_preview_pictures& operator=(const c_preview_pictures&) = delete;

	/*
	* @param mod - empty: none. Another serial is another mod, also in the same folder.
	* @param keep - held as long as pictures of this mod are drawn.
	*/
	void begin_frame(const std::filesystem::path& mod, const std::filesystem::path& game, uint32_t serial, std::shared_ptr<void> keep);

	struct s_shown {
		fgui::image_handle m_image{}; // empty: not yet, or m_failed
		bool m_failed = false;
		std::string m_text;           // why it failed, for the user
	};

	/*
	* @param side - logical units of the square.
	* @brief Asks for it in this frame. The first asked is drawn first.
	*/
	s_shown get(const std::vector<int>& options, float side);
	s_shown get(const std::vector<int>& options, float side, float yaw, float pitch); // degrees, quantized to 3

	void end_frame(); // hands what was asked for to the worker
	bool available() const { return m_open != nullptr; }

private:
	struct s_job {
		std::string m_key;
		std::vector<uint32_t> m_options;
		uint32_t m_pixels = 0;
		float m_yaw = 0.f, m_pitch = 0.f;
	};
	struct s_done {
		uint32_t m_serial = 0;
		std::string m_key;
		rt_meshtool::s_preview m_preview;
	};
	struct s_entry {
		fgui::image_handle m_image{};
		bool m_failed = false;
		std::string m_text;
		uint32_t m_frame = 0;
	};

	void work(std::stop_token stop);
	void take_done();
	void forget_all();

	fgui::c_renderer& m_renderer;
	rt_meshtool::open_preview_function* const m_open;
	const std::function<void()> m_wake;

	// the thread of the window
	std::unordered_map<std::string, s_entry> m_entries;
	std::vector<s_job> m_asked, m_sent;
	uint32_t m_serial = 0, m_frame = 0;
	std::filesystem::path m_mod;

	// shared with the worker
	std::mutex m_lock;
	std::condition_variable_any m_changed;
	struct s_wanted {
		std::filesystem::path m_mod, m_game;
		uint32_t m_serial = 0;
		std::shared_ptr<void> m_keep;
		std::vector<s_job> m_jobs;
	} m_wanted;
	std::vector<s_done> m_done;
	uint32_t m_forget = 0;        // one more when an entry was evicted: the worker may draw its key again
	std::string m_drawing;          // key of the picture on the worker
	std::stop_source m_stop_drawing;

	std::jthread m_thread; // the last member
};
