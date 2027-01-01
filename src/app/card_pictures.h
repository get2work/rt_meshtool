// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/*
* @brief Visible model cards. Only the decoder runs in the background. End before the renderer.
*/
class c_card_pictures {
public:
	explicit c_card_pictures(fgui::c_renderer& renderer);
	~c_card_pictures();
	c_card_pictures(const c_card_pictures&) = delete;
	c_card_pictures& operator=(const c_card_pictures&) = delete;

	void begin_frame();
	bool end_frame(); // true if an upload or failure needs another frame

	/*
	* @param content - what tells this picture from an earlier one of the same name, like its hash.
	* @param side - logical units.
	* @return Empty while loading or if the picture cannot be read.
	*/
	fgui::image_handle get(const std::filesystem::path& file, const std::string& content, float side);

	// one full view, independent of the thumbnail budget and of the zoom level
	fgui::image_handle large(const std::filesystem::path& file, const std::string& content);
	bool loading_large() const { return m_large.m_used > m_previous && m_large.m_pending; }

	void retry_failed(); // on refocus, a missing file may have been restored

private:
	struct s_request {
		std::filesystem::path m_file;
		std::string m_content;
		uint32_t m_pixels = 0; // zero: full view
	};
	using request = std::shared_ptr<const s_request>;
	struct s_entry {
		request m_request;
		uint64_t m_used = 0;
		fgui::image_handle m_image{};
		bool m_pending = true;
	};
	struct s_result {
		request m_request;
		uint32_t m_side = 0;
		std::vector<uint8_t> m_pixels;
		bool m_retried = false;
	};

	void work(std::stop_token stop);
	bool can_decode() const;
	void schedule();
	void release(s_entry& entry);

	fgui::c_renderer& m_renderer;
	uint64_t m_serial = 0, m_previous = 0;
	std::vector<s_entry> m_images;
	s_entry m_large;
	std::vector<s_result> m_ready;
	std::vector<request> m_asked;

	std::mutex m_lock;
	std::condition_variable_any m_changed;
	std::vector<request> m_jobs;
	std::vector<s_result> m_done;
	request m_active;
	std::atomic_bool m_cancel = false;
	std::jthread m_thread;
};
