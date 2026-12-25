// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/preview_pictures.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

using namespace rt_meshtool;

static constexpr size_t most_images = 48; // of one mod. images and fonts share 254 places

c_preview_pictures::c_preview_pictures(fgui::c_renderer& renderer, open_preview_function* open, std::function<void()> wake)
	: m_renderer(renderer), m_open(open), m_wake(std::move(wake)) {
	if (m_open)
		m_thread = std::jthread([this](std::stop_token stop) { work(stop); });
}

c_preview_pictures::~c_preview_pictures() {
	// in this order: the worker looks at the first under the lock before it starts a picture
	m_thread.request_stop();
	{
		const std::lock_guard guard(m_lock);
		m_stop_drawing.request_stop();
	}
	if (m_thread.joinable())
		m_thread.join();
	forget_all();
}

void c_preview_pictures::forget_all() {
	for (const auto& [key, entry] : m_entries)
		if (entry.m_image)
			m_renderer.unload_image(entry.m_image);
	m_entries.clear();
	m_sent.clear();
}

void c_preview_pictures::begin_frame(const std::filesystem::path& mod, const std::filesystem::path& game, uint32_t serial, std::shared_ptr<void> keep) {
	++m_frame;
	m_asked.clear();
	if (!m_open)
		return;
	if (serial != m_serial || mod != m_mod) {
		m_serial = serial;
		m_mod = mod;
		forget_all();
		const std::lock_guard guard(m_lock);
		m_wanted = { mod, game, serial, mod.empty() ? nullptr : std::move(keep), {} };
		m_done.clear();
		m_stop_drawing.request_stop();
		m_changed.notify_all();
	}
	take_done();
}

void c_preview_pictures::take_done() {
	std::vector<s_done> done;
	{
		const std::lock_guard guard(m_lock);
		done.swap(m_done);
	}
	for (auto& each : done) {
		if (each.m_serial != m_serial)
			continue;
		auto& entry = m_entries[each.m_key];
		entry.m_frame = m_frame;
		const auto& preview = each.m_preview;
		if (preview.m_width && preview.m_rgba.size() == size_t{ preview.m_width } * preview.m_height * 4)
			entry.m_image = m_renderer.load_image(preview.m_rgba.data(), preview.m_width, preview.m_height);
		entry.m_failed = !entry.m_image;
		if (entry.m_failed)
			entry.m_text = preview.m_problems.empty() || preview.m_problems[0].m_text.empty() ? "There is no picture of this." : preview.m_problems[0].m_text;
	}

	// the oldest that were not shown in the last frame go first
	bool evicted = false;
	while (std::count_if(m_entries.begin(), m_entries.end(), [](const auto& entry) { return entry.second.m_image != fgui::image_handle{}; }) > static_cast<ptrdiff_t>(most_images)) {
		auto oldest = m_entries.end();
		for (auto entry = m_entries.begin(); entry != m_entries.end(); ++entry)
			if (entry->second.m_image && entry->second.m_frame + 1 < m_frame && (oldest == m_entries.end() || entry->second.m_frame < oldest->second.m_frame))
				oldest = entry;
		if (oldest == m_entries.end())
			break;
		m_renderer.unload_image(oldest->second.m_image);
		m_entries.erase(oldest);
		evicted = true;
	}
	if (evicted) {
		const std::lock_guard guard(m_lock);
		++m_forget; // its key is gone here, the worker must not keep it as finished
	}
}

c_preview_pictures::s_shown c_preview_pictures::get(const std::vector<int>& options, float side) {
	return get(options, side, 0.f, 0.f);
}

c_preview_pictures::s_shown c_preview_pictures::get(const std::vector<int>& options, float side, float yaw, float pitch) {
	if (!m_open || m_mod.empty())
		return {};
	const auto pixels = static_cast<uint32_t>(std::clamp(std::lround(side * m_renderer.dpi_scale()), 16l, 1024l));
	const int yaw_step = static_cast<int>(std::lround(yaw / 3.f)), pitch_step = static_cast<int>(std::lround(pitch / 3.f));
	std::string key;
	std::vector<uint32_t> chosen;
	for (const int option : options) {
		key += std::to_string(option) + ',';
		chosen.push_back(static_cast<uint32_t>((std::max)(option, 0)));
	}
	key += '@' + std::to_string(pixels);
	if (yaw_step || pitch_step)
		key += ';' + std::to_string(yaw_step) + ',' + std::to_string(pitch_step);

	if (const auto known = m_entries.find(key); known != m_entries.end()) {
		known->second.m_frame = m_frame;
		return { known->second.m_image, known->second.m_failed, known->second.m_text };
	}
	if (std::none_of(m_asked.begin(), m_asked.end(), [&](const s_job& job) { return job.m_key == key; }))
		m_asked.push_back({ key, std::move(chosen), pixels, yaw_step * 3.f, pitch_step * 3.f });
	return {};
}

void c_preview_pictures::end_frame() {
	if (!m_open)
		return;
	const auto same = [](const s_job& a, const s_job& b) { return a.m_key == b.m_key; };
	if (std::equal(m_asked.begin(), m_asked.end(), m_sent.begin(), m_sent.end(), same))
		return;
	m_sent = m_asked;
	const std::lock_guard guard(m_lock);
	m_wanted.m_jobs = m_asked;
	if (!m_drawing.empty() && std::none_of(m_asked.begin(), m_asked.end(), [&](const s_job& job) { return job.m_key == m_drawing; }))
		m_stop_drawing.request_stop(); // a choice was changed meanwhile
	m_changed.notify_all();
}

void c_preview_pictures::work(std::stop_token stop) {
	std::unique_ptr<c_preview_source> source;
	uint32_t source_serial = 0;
	std::unordered_set<std::string> finished;
	uint32_t finished_serial = 0;
	uint32_t seen_forget = 0;
	for (;;) {
		s_job job;
		std::filesystem::path mod, game;
		uint32_t serial = 0;
		std::shared_ptr<void> keep;
		std::stop_token cancel;
		{
			std::unique_lock lock(m_lock);
			const auto next = [&] {
				if (m_wanted.m_serial != finished_serial) {
					finished.clear();
					finished_serial = m_wanted.m_serial;
				}
				if (m_forget != seen_forget) {
					finished.clear();
					seen_forget = m_forget;
				}
				return std::find_if(m_wanted.m_jobs.begin(), m_wanted.m_jobs.end(), [&](const s_job& each) { return !finished.contains(each.m_key); });
			};
			// with work left the wait returns true also after a stop
			if (!m_changed.wait(lock, stop, [&] { return next() != m_wanted.m_jobs.end(); }) || stop.stop_requested())
				return;
			job = *next();
			mod = m_wanted.m_mod;
			game = m_wanted.m_game;
			serial = m_wanted.m_serial;
			keep = m_wanted.m_keep;
			m_drawing = job.m_key;
			m_stop_drawing = {};
			cancel = m_stop_drawing.get_token();
		}

		s_preview result;
		try {
			if (!source || serial != source_serial) {
				source.reset(); // what it read of the mod before can be much
				source = m_open(mod, game);
				source_serial = serial;
			}
			result = source->draw(job.m_options, job.m_pixels, job.m_yaw, job.m_pitch, cancel);
		} catch (const std::exception&) {
			result = {};
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "the preview stopped with an exception", true, "There is no picture of this." });
		}

		const bool dropped = cancel.stop_requested() || stop.stop_requested();
		{
			const std::lock_guard guard(m_lock);
			m_drawing.clear();
			if (!dropped && serial == m_wanted.m_serial) {
				finished.insert(job.m_key);
				m_done.push_back({ serial, std::move(job.m_key), std::move(result) });
			}
		}
		if (!dropped && m_wake)
			m_wake();
	}
}
