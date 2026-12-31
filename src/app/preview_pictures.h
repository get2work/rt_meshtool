// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/renderer.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/convert.h"

/*
* @brief One rotating picture and a cache of option cards, each with its own lazy worker.
* Belongs to one renderer and ends before it.
*/
class c_preview_pictures {
public:
	/*
	* @param open - null: there are no pictures.
	* @param wake - from either worker, one call at a time, when a picture is done.
	*/
	c_preview_pictures(fgui::c_renderer& renderer, rt_meshtool::open_preview_function* open, std::function<void()> wake);
	~c_preview_pictures();
	c_preview_pictures(const c_preview_pictures&) = delete;
	c_preview_pictures& operator=(const c_preview_pictures&) = delete;

	/*
	* @param mod - empty: none. Another serial is another mod, also in the same folder.
	* @param keep - held as long as pictures of this mod are drawn.
	* @param linked - use the loaded mod's opener instead of the saved model's. Only the function pointer is copied.
	*/
	void begin_frame(const std::filesystem::path& mod, const std::filesystem::path& game, uint32_t serial, std::shared_ptr<void> keep,
		const c_preview_pictures* linked = nullptr);

	/*
	* @brief Begin a frame with the selected game's opener. Null clears any previous source.
	*/
	void begin_source(rt_meshtool::open_preview_function* open, const std::filesystem::path& mod, const std::filesystem::path& game,
		uint32_t serial, std::shared_ptr<void> keep);

	struct s_shown {
		fgui::image_handle m_image{}; // empty: not yet, or m_failed
		bool m_failed = false;
		std::string m_text;           // failure reason or partial preview warning
		float m_retry_after = -1.f;   // seconds to retry an upload, negative: none
	};

	/*
	* @param side - logical units of the square.
	* @param request - false: only show a picture already here.
	* @brief The cards, and once a frame the large picture with angles in degrees.
	* Keeps the latest picture for the same options across angle and resolution changes.
	*/
	s_shown get(const std::vector<int>& options, float side, bool request = true);
	s_shown get(const std::vector<int>& options, float side, float yaw, float pitch, bool request = true,
		std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

	// The current main source failure, until the next begin or main get. Never an upload retry.
	const std::vector<rt_meshtool::s_problem>* failure() const;

	void end_frame(); // hands what was asked for to the workers
	bool available() const { return m_wanted.m_open && !m_mod.empty(); }

private:
	struct s_job {
		std::string m_key; // empty for the rotating picture
		std::vector<uint32_t> m_options;
		uint32_t m_pixels = 0;
		float m_yaw = 0.f, m_pitch = 0.f;

		bool same_view(const s_job& other) const { return m_pixels == other.m_pixels && m_options == other.m_options; }
		bool operator==(const s_job&) const = default;
	};
	struct s_done {
		s_job m_job;
		rt_meshtool::s_preview m_preview;
	};
	struct s_entry {
		fgui::image_handle m_image{};
		bool m_failed = false;
		std::string m_text;
		uint32_t m_frame = 0;
	};

	s_job job_for(const std::vector<int>& options, float side) const;
	s_shown upload(const rt_meshtool::s_preview& preview);
	struct s_worker {
		std::optional<s_job> m_drawing;
		std::stop_source m_stop_drawing{ std::nostopstate };
		std::condition_variable_any m_changed;
		std::jthread m_thread;

		bool active() const { return m_drawing && !m_stop_drawing.stop_requested(); }
	};
	void schedule(s_worker& worker);
	void prepare_cards(const rt_meshtool::c_preview_source& source, uint64_t revision, std::stop_token stop);
	void work(s_worker& worker, std::stop_token stop);
	void take_done();
	void forget_large();
	void forget_all();

	fgui::c_renderer& m_renderer;
	rt_meshtool::open_preview_function* const m_open;
	const std::function<void()> m_wake;

	// the thread of the window
	std::unordered_map<std::string, s_entry> m_entries;
	std::vector<s_job> m_asked;
	std::optional<s_job> m_turn, m_last;
	s_shown m_large;
	std::optional<s_done> m_retry;
	std::chrono::steady_clock::time_point m_retry_at;
	rt_meshtool::s_preview m_pixels; // some sources return the same picture for every angle
	uint32_t m_serial = 0, m_frame = 0;
	std::filesystem::path m_mod, m_game;

	// shared with the workers
	std::mutex m_lock, m_wake_lock;
	struct s_wanted {
		std::filesystem::path m_mod, m_game;
		uint64_t m_revision = 0;
		rt_meshtool::open_preview_function* m_open = nullptr;
		std::shared_ptr<void> m_keep;
		std::vector<s_job> m_cards;
		std::optional<s_job> m_latest;
		bool m_first_turn_done = false;
		bool m_can_fork = false, m_cards_started = false;
		std::unique_ptr<rt_meshtool::c_preview_source> m_fork;

		bool needs_fork() const { return m_can_fork && !m_cards_started && !m_cards.empty(); }
	} m_wanted;
	std::vector<s_done> m_done;
	std::optional<s_done> m_ready;
	s_worker m_main, m_cards;
};
