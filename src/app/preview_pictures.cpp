// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/preview_pictures.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace rt_meshtool;

static constexpr size_t most_images = 48; // of one mod. images and fonts share 254 places

c_preview_pictures::c_preview_pictures(fgui::c_renderer& renderer, open_preview_function* open, std::function<void()> wake)
		: m_renderer(renderer), m_open(open), m_wake(std::move(wake)) {}

c_preview_pictures::~c_preview_pictures() {
	// stop both queues before joining either draw
	m_main.m_thread.request_stop();
	m_cards.m_thread.request_stop();
	{
		const std::lock_guard guard(m_lock);
		m_main.m_stop_drawing.request_stop();
		m_cards.m_stop_drawing.request_stop();
	}
	if (m_main.m_thread.joinable())
		m_main.m_thread.join();
	if (m_cards.m_thread.joinable())
		m_cards.m_thread.join();
	forget_all();
}

void c_preview_pictures::forget_all() {
	for (const auto& [key, entry] : m_entries)
		if (entry.m_image)
			m_renderer.unload_image(entry.m_image);
	m_entries.clear();
	forget_large();
}

void c_preview_pictures::forget_large() {
	if (m_large.m_image)
		m_renderer.unload_image(m_large.m_image);
	m_large = {};
	m_pixels = {};
	m_last.reset();
	m_retry.reset();
}

void c_preview_pictures::begin_frame(const std::filesystem::path& mod, const std::filesystem::path& game, uint32_t serial, std::shared_ptr<void> keep,
		const c_preview_pictures* linked) {
	const auto open = m_open && linked && linked->available() ? linked->m_wanted.m_open : m_open;
	begin_source(open, mod, game, serial, std::move(keep));
}

void c_preview_pictures::begin_source(open_preview_function* open, const std::filesystem::path& mod, const std::filesystem::path& game,
		uint32_t serial, std::shared_ptr<void> keep) {
	++m_frame;
	m_asked.clear();
	m_turn.reset();
	if (serial != m_serial || mod != m_mod || game != m_game || open != m_wanted.m_open) {
		m_serial = serial;
		m_mod = mod;
		m_game = game;
		forget_all();
		s_wanted previous; // release any unclaimed fork and its files outside the lock
		const std::lock_guard guard(m_lock);
		previous = std::move(m_wanted);
		m_wanted = { mod, game, previous.m_revision + 1, open, !open || mod.empty() ? nullptr : std::move(keep), {}, {} };
		m_done.clear();
		m_ready.reset();
		for (auto* worker : { &m_main, &m_cards }) {
			worker->m_stop_drawing.request_stop();
			worker->m_changed.notify_one();
		}
	}
	take_done();
}

static bool has_pixels(const s_preview& preview) {
	return preview.m_width && preview.m_height && preview.m_rgba.size() == size_t{ preview.m_width } * preview.m_height * 4;
}

c_preview_pictures::s_shown c_preview_pictures::upload(const s_preview& preview) {
	s_shown shown;
	if (has_pixels(preview))
		shown.m_image = m_renderer.load_image(preview.m_rgba.data(), preview.m_width, preview.m_height);
	shown.m_failed = !shown.m_image;
	if (shown.m_failed) {
		const auto problem = std::ranges::find(preview.m_problems, true, &s_problem::m_blocks);
		if (problem != preview.m_problems.end())
			shown.m_text = problem->m_text.empty() ? problem->m_detail : problem->m_text;
		if (shown.m_text.empty())
			shown.m_text = "There is no picture of this.";
	} else {
		shown.m_text = preview.m_partial_warning;
	}
	return shown;
}

const std::vector<s_problem>* c_preview_pictures::failure() const {
	return m_large.m_failed && m_retry && !has_pixels(m_retry->m_preview) ? &m_retry->m_preview.m_problems : nullptr;
}

void c_preview_pictures::take_done() {
	std::vector<s_done> done;
	{
		const std::lock_guard guard(m_lock);
		done.swap(m_done);
	}
	for (auto& each : done) {
		auto& entry = m_entries[each.m_job.m_key];
		auto shown = upload(each.m_preview);
		entry = { shown.m_image, shown.m_failed, std::move(shown.m_text), m_frame };
	}

	// the oldest that were not shown in the last frame go first
	while (std::count_if(m_entries.begin(), m_entries.end(), [](const auto& entry) { return entry.second.m_image != fgui::image_handle{}; }) > static_cast<ptrdiff_t>(most_images)) {
		auto oldest = m_entries.end();
		for (auto entry = m_entries.begin(); entry != m_entries.end(); ++entry)
			if (entry->second.m_image && entry->second.m_frame + 1 < m_frame && (oldest == m_entries.end() || entry->second.m_frame < oldest->second.m_frame))
				oldest = entry;
		if (oldest == m_entries.end())
			break;
		m_renderer.unload_image(oldest->second.m_image);
		m_entries.erase(oldest);
	}
}

c_preview_pictures::s_job c_preview_pictures::job_for(const std::vector<int>& options, float side) const {
	s_job job;
	job.m_pixels = static_cast<uint32_t>(std::clamp(std::lround(side * m_renderer.dpi_scale()), 16l, 1024l));
	job.m_options.reserve(options.size());
	for (const int option : options)
		job.m_options.push_back(static_cast<uint32_t>((std::max)(option, 0)));
	return job;
}

c_preview_pictures::s_shown c_preview_pictures::get(const std::vector<int>& options, float side, bool request) {
	if (!available())
		return {};
	auto card = job_for(options, side);
	for (const int option : options)
		card.m_key += std::to_string(option) + ',';
	card.m_key += '@' + std::to_string(card.m_pixels);
	if (const auto known = m_entries.find(card.m_key); known != m_entries.end()) {
		known->second.m_frame = m_frame;
		return { known->second.m_image, known->second.m_failed, known->second.m_text };
	}
	if (request && std::none_of(m_asked.begin(), m_asked.end(), [&](const s_job& job) { return job.m_key == card.m_key; }))
		m_asked.push_back(std::move(card));
	return {};
}

c_preview_pictures::s_shown c_preview_pictures::get(const std::vector<int>& options, float side, float yaw, float pitch, bool request,
	std::chrono::steady_clock::time_point now) {
	if (!available())
		return {};
	auto turn = job_for(options, side);
	turn.m_yaw = yaw;
	turn.m_pitch = pitch;
	if ((m_last && m_last->m_options != turn.m_options) || (m_retry && m_retry->m_job.m_options != turn.m_options))
		forget_large();
	if (m_retry && m_retry->m_job != turn) {
		m_retry.reset();
		if (!m_large.m_image)
			m_large = {};
	}
	m_large.m_retry_after = -1.f;
	if (!request)
		return m_large;
	m_turn = std::move(turn);
	std::optional<s_done> ready;
	{
		const std::lock_guard guard(m_lock);
		ready.swap(m_ready);
	}
	if (m_retry) {
		if (!has_pixels(m_retry->m_preview))
			return m_large; // a source error, not a refused upload
		if (now < m_retry_at) {
			m_large.m_retry_after = std::chrono::duration<float>(m_retry_at - now).count();
			return m_large;
		}
	}
	// An older angle is useful unless we have already returned to the one on screen.
	auto& completed = m_retry ? m_retry : ready;
	if (!completed || !completed->m_job.same_view(*m_turn) || m_turn == m_last)
		return m_large;
	auto& preview = completed->m_preview;
	const bool unchanged = m_large.m_image && preview.m_width == m_pixels.m_width && preview.m_height == m_pixels.m_height && preview.m_rgba == m_pixels.m_rgba;
	if (!unchanged) {
		auto shown = upload(preview);
		if (!shown.m_image) {
			// An older angle can explain a missing picture, but must not become a cached failure for another view.
			if (completed->m_job != *m_turn)
				return m_large.m_image || has_pixels(preview) ? m_large : shown;
			if (!has_pixels(preview) && m_large.m_image)
				forget_large();
			if (!m_large.m_image)
				m_large = std::move(shown);
			// Queued unloads may free a slot next frame. Then back off without redrawing.
			if (has_pixels(preview)) {
				const auto delay = std::chrono::milliseconds(m_retry ? 250 : 0);
				m_retry_at = now + delay;
				m_large.m_retry_after = std::chrono::duration<float>(delay).count();
			}
			if (!m_retry)
				m_retry = std::move(ready);
			return m_large;
		}
		if (m_large.m_image)
			m_renderer.unload_image(m_large.m_image);
		m_large = std::move(shown);
		m_pixels = std::move(preview);
	} else {
		m_large.m_text = std::move(preview.m_partial_warning);
	}
	m_last = std::move(completed->m_job);
	m_retry.reset();
	return m_large;
}

void c_preview_pictures::end_frame() {
	if (!available())
		return;
	const std::lock_guard guard(m_lock);
	const auto asked = [&](const s_job& job) {
		return std::any_of(m_asked.begin(), m_asked.end(), [&](const s_job& card) { return card.m_key == job.m_key; });
	};
	if (m_main.active() && (!m_turn || !m_main.m_drawing->same_view(*m_turn)))
		m_main.m_stop_drawing.request_stop();
	if (m_cards.active() && !asked(*m_cards.m_drawing))
		m_cards.m_stop_drawing.request_stop();

	// Either worker can have finished another picture since get().
	if (m_ready && (!m_turn || !m_ready->m_job.same_view(*m_turn)))
		m_ready.reset();
	m_wanted.m_latest.reset();
	if (m_turn && !m_retry && m_turn != m_last && !(m_main.active() && m_main.m_drawing == m_turn) && (!m_ready || m_ready->m_job != *m_turn))
		m_wanted.m_latest = std::move(m_turn);

	m_wanted.m_cards.clear();
	for (auto card = m_asked.rbegin(); card != m_asked.rend(); ++card)
		if (!(m_cards.active() && m_cards.m_drawing == *card) && std::none_of(m_done.begin(), m_done.end(), [&](const s_done& done) { return done.m_job.m_key == card->m_key; }))
			m_wanted.m_cards.push_back(std::move(*card));
	if (m_wanted.m_latest || m_wanted.needs_fork())
		schedule(m_main);
	if (!m_wanted.m_cards.empty())
		schedule(m_cards);
}

void c_preview_pictures::schedule(s_worker& worker) {
	if (!worker.m_thread.joinable())
		worker.m_thread = std::jthread([this, &worker](std::stop_token stop) { work(worker, stop); });
	else
		worker.m_changed.notify_one();
}

void c_preview_pictures::prepare_cards(const c_preview_source& source, uint64_t revision, std::stop_token stop) {
	std::unique_ptr<c_preview_source> fork;
	try {
		fork = source.fork_preview();
	} catch (...) {
		// A fork is optional. A null handoff uses the ordinary opener.
	}
	const std::lock_guard guard(m_lock);
	if (stop.stop_requested() || revision != m_wanted.m_revision || !m_wanted.needs_fork())
		return;
	m_wanted.m_fork = std::move(fork);
	m_wanted.m_cards_started = true;
	m_cards.m_changed.notify_one();
}

void c_preview_pictures::work(s_worker& worker, std::stop_token stop) {
	// Each source caches one assembled figure. Cards must not replace the one being turned.
	const bool card = &worker == &m_cards;
	std::shared_ptr<void> keep;
	std::unique_ptr<c_preview_source> source;
	uint64_t revision = 0;
	while (!stop.stop_requested()) {
		std::filesystem::path mod, game;
		std::stop_token cancel;
		open_preview_function* open = nullptr;
		{
			std::unique_lock lock(m_lock);
			auto& cards = m_wanted.m_cards;
			auto& latest = m_wanted.m_latest;
			const auto pending = [&] {
				if (revision != m_wanted.m_revision)
					return true;
				if (!card)
					return latest.has_value() || m_wanted.needs_fork();
				return !cards.empty() && !m_wanted.needs_fork() && (m_wanted.m_first_turn_done || (!latest && !m_main.active()));
			};
			// Only the extra source expires. Keep a thumbnail-only viewer warm.
			worker.m_changed.wait(lock, stop, [&] { return pending() || (card && source && m_wanted.m_first_turn_done); });
			const bool expired = !pending() && !worker.m_changed.wait_for(lock, stop, std::chrono::seconds(2), pending);
			if (stop.stop_requested())
				return;
			if (expired || revision != m_wanted.m_revision) {
				if (expired)
					m_wanted.m_cards_started = false;
				revision = m_wanted.m_revision;
				lock.unlock();
				source.reset();
				keep.reset();
				continue;
			}
			// Publish the main picture first, then fork before starting another angle.
			if (!card && m_wanted.needs_fork()) {
				lock.unlock();
				prepare_cards(*source, revision, stop);
				continue;
			}
			if (card) {
				m_wanted.m_cards_started = true;
				if (m_wanted.m_fork) {
					keep = m_wanted.m_keep;
					source = std::move(m_wanted.m_fork);
				}
				worker.m_drawing = std::move(cards.back());
				cards.pop_back();
			} else {
				worker.m_drawing = std::move(latest);
				latest.reset();
			}
			if (!source) {
				mod = m_wanted.m_mod;
				game = m_wanted.m_game;
				open = m_wanted.m_open;
				keep = m_wanted.m_keep;
			}
			worker.m_stop_drawing = {};
			cancel = worker.m_stop_drawing.get_token();
		}

		s_preview result;
		try {
			if (!source)
				source = open(mod, game);
			const auto& job = *worker.m_drawing;
			result = source->draw(job.m_options, job.m_pixels, job.m_yaw, job.m_pitch, cancel);
			// A large preview can exceed the source's drawing budget.
			if (job.m_key.empty() && job.m_pixels > 320 && !cancel.stop_requested() && !has_pixels(result))
				result = source->draw(job.m_options, 320, job.m_yaw, job.m_pitch, cancel);
		} catch (const std::exception&) {
			result = {};
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "the preview stopped with an exception", true, "The preview stopped with an exception." });
		}

		{
			const std::lock_guard guard(m_lock);
			auto job = std::move(*worker.m_drawing);
			worker.m_drawing.reset();
			if (stop.stop_requested() || revision != m_wanted.m_revision)
				continue;
			if (!card) {
				const bool warm = !cancel.stop_requested() && has_pixels(result);
				if (!warm && m_wanted.needs_fork())
					m_cards.m_changed.notify_one();
				m_wanted.m_can_fork = warm;
			}
			if (cancel.stop_requested())
				continue;
			if (card) {
				m_done.push_back({ std::move(job), std::move(result) });
			} else {
				m_ready = s_done{ std::move(job), std::move(result) };
				if (!m_wanted.m_first_turn_done) {
					m_wanted.m_first_turn_done = true;
					m_cards.m_changed.notify_one();
				}
			}
		}
		if (m_wake) {
			const std::lock_guard guard(m_wake_lock);
			m_wake();
		}
	}
}
