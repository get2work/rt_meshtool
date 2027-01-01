// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <semaphore>
#include <thread>

// Only for the standalone preview worker test. Images contain a draw number.
namespace fgui {
	using image_handle = uint32_t;

	class c_renderer {
	public:
		struct s_resource_stats {
			uint32_t m_capacity = 254, m_live_images = 0, m_live_fonts = 0, m_live_targets = 0, m_exhausted_slots = 0, m_pending_releases = 0;
		};
		s_resource_stats get_resource_stats() const noexcept {
			auto stats = m_stats;
			stats.m_live_images += static_cast<uint32_t>(m_live.size());
			return stats;
		}
		void wake() noexcept { m_wakes.release(); }
		float dpi_scale() const noexcept { return m_scale; }

		std::counting_semaphore<> m_wakes{ 0 };
		s_resource_stats m_stats;
		float m_scale = 1.f;

		image_handle load_image(const uint8_t* pixels, uint32_t, uint32_t) {
			if (m_thread != std::this_thread::get_id())
				m_error = true;
			++m_attempts;
			if (m_refuse)
				return {};
			m_live.emplace(++m_loads, pixels[0]);
			return m_loads;
		}

		void unload_image(image_handle image) {
			if (m_thread != std::this_thread::get_id() || m_live.erase(image) != 1)
				m_error = true;
		}

		std::thread::id m_thread = std::this_thread::get_id();
		std::map<image_handle, uint8_t> m_live;
		uint32_t m_loads = 0, m_attempts = 0;
		bool m_refuse = false, m_error = false;
	};
}
