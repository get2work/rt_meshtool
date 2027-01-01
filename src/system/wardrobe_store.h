// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>

#include "system/library.h"

namespace rt_meshtool {
	// one writer per models folder. the same thread can enter again to build the library
	class c_library_lock {
	public:
		explicit c_library_lock(const std::filesystem::path& models);
		~c_library_lock();
		c_library_lock(const c_library_lock&) = delete;
		c_library_lock& operator=(const c_library_lock&) = delete;
		explicit operator bool() const { return m_mutex != nullptr; }

	private:
		void* m_mutex = nullptr;
		void* m_folder = nullptr;
	};

	/*
	* @brief Waits for another program that is writing models. False: it did not end in time, or this was cancelled.
	*/
	bool wait_for_lock(std::optional<c_library_lock>& lock, const std::filesystem::path& models, std::chrono::milliseconds patience, std::stop_token cancel);

	// missing catalog: no reservations. unreadable or invalid catalog: cannot safely choose a destination
	std::optional<s_wardrobe_catalog> model_wardrobes(const std::filesystem::path& models);
	bool wardrobe_destination(const std::filesystem::path& folder, const s_wardrobe_catalog& catalog);

	struct s_wardrobe_place {
		std::filesystem::path m_work, m_folder; // empty work with replace: retire a reviewed, omitted preset
		bool m_replace = false;
	};

	/*
	* @param places - one work folder per selected preset, followed by any retirements.
	* @brief Places the presets together, returning them to their work folders if publishing the library fails.
	*/
	s_library_result install_wardrobe(const s_library_request& request, std::span<const s_wardrobe_place> places,
		library_function* library, const progress_callback& progress, std::stop_token cancel);
}
