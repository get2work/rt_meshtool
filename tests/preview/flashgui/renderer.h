// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <thread>

// Only for the standalone preview worker test. Images contain a draw number.
namespace fgui {
	using image_handle = uint32_t;

	class c_renderer {
	public:
		float dpi_scale() const noexcept { return 1.f; }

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
