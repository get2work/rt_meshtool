// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/preview_pictures.h"
#include "core/build/saved_preview.h"

#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <stdexcept>
#include <utility>

using namespace rt_meshtool;
using namespace std::chrono_literals;

#define check(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)

struct s_call {
	uint32_t m_source, m_parent, m_pixels;
	float m_yaw, m_pitch;
	std::stop_token m_cancel;
	size_t m_number;
	std::thread::id m_thread = std::this_thread::get_id();
	bool m_released = false, m_finished = false;
};

struct s_gate {
	std::mutex m_lock;
	std::condition_variable_any m_changed;
	std::vector<s_call> m_calls;
	std::vector<s_problem> m_problems;
	size_t m_wakes = 0, m_hold_cancelled = 0;
	std::atomic_uint32_t m_opens = 0, m_instances = 0;
	bool m_static = false, m_small_only = false;

	s_call started(size_t n) {
		std::unique_lock lock(m_lock);
		check(m_changed.wait_for(lock, 3s, [&] { return m_calls.size() >= n; }));
		return m_calls[n - 1];
	}

	std::pair<s_call, s_call> turn_and_card(size_t first) {
		std::unique_lock lock(m_lock);
		if (!m_changed.wait_for(lock, 3s, [&] { return m_calls.size() >= first + 1; }))
			throw std::runtime_error("expected turn and card to start before either was released");
		auto turn = m_calls[first - 1], card = m_calls[first];
		if (turn.m_pixels == 56)
			std::swap(turn, card);
		check(turn.m_pixels == 180 && card.m_pixels == 56);
		check(!turn.m_finished && !card.m_finished);
		check(turn.m_thread != card.m_thread && turn.m_source != card.m_source);
		return { turn, card };
	}

	void release(size_t n) {
		const std::lock_guard guard(m_lock);
		auto& call = m_calls.at(n - 1);
		check(!call.m_finished);
		call.m_released = true;
		m_changed.notify_all();
	}

	void wake() {
		const std::lock_guard guard(m_lock);
		++m_wakes;
		m_changed.notify_all();
	}

	void completed(size_t n) {
		std::unique_lock lock(m_lock);
		check(m_changed.wait_for(lock, 3s, [&] { return m_wakes >= n; }));
	}
};

static s_gate* current;

class c_slow_source : public c_preview_source {
public:
	explicit c_slow_source(uint32_t parent = 0) : m_parent(parent) {
		if (!parent)
			++current->m_opens;
	}

	s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
		return draw(options, size, 0.f, 0.f, cancel);
	}

	s_preview draw(std::span<const uint32_t>, uint32_t size, float yaw, float pitch, std::stop_token cancel) override {
		std::unique_lock lock(current->m_lock);
		const size_t n = current->m_calls.size() + 1;
		current->m_calls.push_back({ m_id, m_parent, size, yaw, pitch, cancel, n });
		current->m_changed.notify_all();
		const auto wait = current->m_hold_cancelled == n ? std::stop_token{} : cancel;
		current->m_changed.wait_for(lock, wait, 10s, [&] { return current->m_calls[n - 1].m_released; });
		current->m_calls[n - 1].m_finished = true;
		// Even cancelled calls return a picture to test the publication barrier.
		s_preview result;
		if (!current->m_problems.empty()) {
			result.m_problems = current->m_problems;
			return result;
		}
		if (current->m_small_only && size > 320)
			return result;
		result.m_width = result.m_height = size;
		result.m_rgba.assign(size * size * 4, static_cast<uint8_t>(current->m_static ? 1 : n));
		return result;
	}

protected:
	const uint32_t m_id = ++current->m_instances;
	const uint32_t m_parent;
};

class c_warm_source final : public c_slow_source {
public:
	std::unique_ptr<c_preview_source> fork_preview() const override {
		const std::lock_guard guard(current->m_lock);
		bool ready = false;
		for (const auto& call : current->m_calls) {
			if (call.m_source != m_id)
				continue;
			if (!call.m_finished)
				return {};
			if (call.m_pixels == 180 && call.m_released)
				ready = true;
		}
		if (!ready)
			return {};
		return std::make_unique<c_slow_source>(m_id);
	}
};

static std::unique_ptr<c_preview_source> open_source(const std::filesystem::path&, const std::filesystem::path&) {
	return std::make_unique<c_slow_source>();
}

static std::unique_ptr<c_preview_source> open_warm(const std::filesystem::path&, const std::filesystem::path&) {
	return std::make_unique<c_warm_source>();
}

struct s_case {
	s_gate m_gate;
	fgui::c_renderer m_renderer;
	c_preview_pictures m_pictures;
	fgui::image_handle m_card{};

	explicit s_case(open_preview_function* open = open_source) : m_pictures(m_renderer, open, [&] { m_gate.wake(); }) {
		current = &m_gate;
	}

	fgui::image_handle frame(float angle, bool card = false, int option = 0, float side = 180.f, const char* mod = "a", const char* game = "x", uint32_t serial = 1) {
		m_pictures.begin_frame(mod, game, serial, {});
		const auto image = m_pictures.get({ option }, side, angle, 1.25f).m_image;
		if (card)
			m_card = m_pictures.get({ 1 }, 56.f).m_image;
		m_pictures.end_frame();
		return image;
	}
};

static void drag(open_preview_function* open) {
	s_case scene(open);
	auto& gate = scene.m_gate;
	check(!scene.frame(0.f, true));
	const auto first = gate.started(1);
	check(first.m_pixels == 180);
	for (int i = 1; i <= 90; ++i)
		check(!scene.frame(static_cast<float>(i), true));
	check(!first.m_cancel.stop_requested() && gate.m_opens == 1);
	gate.release(1);
	gate.completed(1);
	const auto previous = scene.frame(90.f, true);
	check(previous && scene.m_renderer.m_live.at(previous) == 1);
	const auto [turn, thumbnail] = gate.turn_and_card(2);
	if (open == open_warm)
		check(gate.m_opens == 1 && thumbnail.m_parent == first.m_source);
	else
		check(gate.m_opens == 2 && !thumbnail.m_parent);
	check(turn.m_source == first.m_source && turn.m_thread == first.m_thread && turn.m_yaw == 90.f);
	for (int i = 91; i <= 140; ++i)
		check(scene.frame(static_cast<float>(i), true) == previous && !scene.m_card);
	check(!turn.m_cancel.stop_requested() && !thumbnail.m_cancel.stop_requested());
	gate.release(turn.m_number);
	const auto latest = gate.started(4);
	check(latest.m_yaw == 140.f && latest.m_source == first.m_source);
	const auto intermediate = scene.frame(140.f, true);
	check(scene.m_renderer.m_live.at(intermediate) == turn.m_number && !scene.m_card);
	gate.release(thumbnail.m_number);
	gate.completed(3);
	check(scene.frame(140.f, true) == intermediate);
	const auto card = scene.m_card;
	check(card && scene.m_renderer.m_live.at(card) == thumbnail.m_number);
	gate.release(4);
	gate.completed(4);
	const auto final_image = scene.frame(140.f, true);
	check(scene.m_renderer.m_live.at(final_image) == 4);
	for (int i = 0; i < 30; ++i)
		check(scene.frame(140.f, true) == final_image && scene.m_card == card);
	check(scene.m_renderer.m_live.size() == 2 && scene.m_renderer.m_loads == 4);
	check(!scene.m_renderer.m_error);
}

static void angles() {
	s_case scene;
	auto& gate = scene.m_gate;
	for (size_t i = 1; i <= 60; ++i) {
		const float angle = static_cast<float>(i) * 0.25f;
		scene.frame(angle);
		const auto call = gate.started(i);
		check(call.m_yaw == angle && call.m_pitch == 1.25f);
		gate.release(i);
		gate.completed(i);
		check(scene.m_renderer.m_live.at(scene.frame(angle)) == i);
		check(scene.m_renderer.m_live.size() == 1);
	}
	check(!scene.m_renderer.m_error);
}

static void unchanged_pixels() {
	s_case scene;
	scene.m_gate.m_static = true;
	scene.frame(0.f);
	scene.m_gate.started(1);
	scene.m_gate.release(1);
	scene.m_gate.completed(1);
	const auto first = scene.frame(0.f);
	check(first);
	scene.frame(30.f);
	scene.m_gate.started(2);
	scene.m_gate.release(2);
	scene.m_gate.completed(2);
	check(scene.frame(30.f) == first && scene.m_renderer.m_loads == 1);
}

static void delayed_angle() {
	s_case scene;
	scene.frame(0.f);
	scene.m_gate.started(1);
	scene.m_gate.release(1);
	scene.m_gate.completed(1);
	check(scene.frame(15.f));
}

static void discontinuity() {
	s_case scene;
	auto& gate = scene.m_gate;
	scene.frame(0.f);
	const auto original = gate.started(1);
	scene.frame(0.f, false, 1);
	check(original.m_cancel.stop_requested());
	const auto changed = gate.started(2);
	scene.frame(0.f, false, 1, 240.f);
	check(changed.m_cancel.stop_requested());
	const auto resized = gate.started(3);
	scene.frame(0.f, false, 1, 240.f, "b");
	check(resized.m_cancel.stop_requested());
	const auto replaced = gate.started(4);
	check(replaced.m_source != resized.m_source);
	scene.frame(0.f, false, 1, 240.f, "b", "y");
	check(replaced.m_cancel.stop_requested());
	const auto folder = gate.started(5);
	check(folder.m_source != replaced.m_source);
	scene.frame(0.f, false, 1, 240.f, "b", "y", 2);
	check(folder.m_cancel.stop_requested());
	const auto same_path = gate.started(6);
	check(same_path.m_source != folder.m_source);
	gate.release(6);
	gate.completed(1);
	check(!scene.frame(0.f, false, 0, 240.f, "b", "y", 2));
	const auto active = gate.started(7);
	scene.m_pictures.begin_frame("b", "y", 2, {});
	scene.m_pictures.end_frame();
	check(active.m_cancel.stop_requested());
	scene.frame(0.f, false, 0, 240.f, "b", "y", 2);
	const auto resumed = gate.started(8);
	scene.frame(0.f, false, 0, 240.f, "", "y", 2);
	check(resumed.m_cancel.stop_requested());
	check(scene.m_renderer.m_live.empty());
}

static void return_to_displayed() {
	s_case scene;
	auto& gate = scene.m_gate;
	gate.m_hold_cancelled = 2;
	scene.frame(0.f);
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	check(scene.m_pictures.view_due());
	const auto image = scene.frame(0.f);
	check(image && !scene.m_pictures.view_due());
	check(scene.frame(10.f) == image);
	const auto stale = gate.started(2);
	check(scene.frame(0.f) == image);
	check(scene.frame(10.f) == image);
	gate.release(2);
	check(stale.m_cancel.stop_requested());
	check(gate.started(3).m_yaw == 10.f && !scene.m_pictures.view_due());
	check(scene.frame(10.f) == image);
	gate.release(3);
	gate.completed(2);
	check(scene.m_renderer.m_live.at(scene.frame(10.f)) == 3);
}

static void card_limit(bool refused) {
	s_case scene;
	auto& pictures = scene.m_pictures;
	auto& gate = scene.m_gate;
	auto& renderer = scene.m_renderer;
	renderer.m_refuse = refused;
	const auto begin = [&] { pictures.begin_frame("a", "x", 1, {}); };
	const auto card = [&](int option, bool request = true) { return pictures.get({ option }, 56.f, request); };
	begin();
	for (int i = 0; i < 96; ++i) {
		check(!card(i).m_image);
		check(!card(i).m_image);
	}
	pictures.end_frame();
	for (size_t n = 1; n <= 48; ++n) {
		gate.started(n);
		gate.release(n);
	}
	gate.completed(48);
	check(pictures.view_due());
	begin();
	for (int i = 0; i < 48; ++i) {
		const auto shown = card(i);
		check(refused ? shown.m_failed : renderer.m_live.at(shown.m_image) == i + 1);
	}
	for (int i = 48; i < 96; ++i)
		check(!card(i).m_image);
	pictures.end_frame();
	check(!pictures.view_due() && renderer.m_attempts == 48);
	check(renderer.m_live.size() == (refused ? 0u : 48u));
	begin();
	const auto hot = card(0, false);
	check(!pictures.get({ 96 }, 64.f).m_image);
	const auto evicted = card(1, false);
	check(!evicted.m_image && !evicted.m_failed);
	check(refused ? hot.m_failed : renderer.m_live.contains(hot.m_image));
	pictures.end_frame();
	check(gate.started(49).m_pixels == 64);
	gate.release(49);
	gate.completed(49);
	begin();
	const auto added = pictures.get({ 96 }, 64.f);
	check(refused ? added.m_failed : renderer.m_live.at(added.m_image) == 49);
	card(0);
	for (int i = 2; i < 49; ++i)
		card(i);
	check(refused ? pictures.get({ 96 }, 64.f, false).m_failed : renderer.m_live.contains(added.m_image));
	pictures.end_frame();
	check(!renderer.m_error && renderer.m_attempts == 49 && !pictures.view_due());
	begin();
	check(!pictures.get({ 97 }, 72.f).m_image);
	pictures.end_frame();
	check(gate.started(50).m_pixels == 72);
}

static void hidden_cards() {
	s_case scene;
	auto& pictures = scene.m_pictures;
	auto& gate = scene.m_gate;
	gate.m_hold_cancelled = 2;
	const auto frame = [&](bool request) {
		pictures.begin_frame("a", "x", 1, {});
		for (int i = 0; i < 3; ++i)
			check(!pictures.get({ i }, 56.f, request).m_image);
		pictures.end_frame();
	};
	frame(true);
	gate.started(1);
	gate.release(1);
	const auto stale = gate.started(2);
	check(pictures.view_due());
	frame(false);
	check(!pictures.view_due() && scene.m_renderer.m_attempts == 0);
	frame(true);
	gate.release(2);
	check(stale.m_cancel.stop_requested());
	gate.started(3);
	check(!pictures.view_due());
	gate.release(3);
	gate.completed(2);
	pictures.begin_frame("a", "x", 1, {});
	check(scene.m_renderer.m_live.at(pictures.get({ 0 }, 56.f).m_image) == 3);
	check(!pictures.get({ 1 }, 56.f, false).m_image);
	pictures.end_frame();
	check(!pictures.view_due() && scene.m_renderer.m_loads == 1);
}

static void shutdown() {
	s_gate fixture;
	current = &fixture;
	fgui::c_renderer renderer;
	std::stop_token in_progress;
	{
		c_preview_pictures pictures(renderer, open_source, [&] { fixture.wake(); });
		pictures.begin_frame("a", "x", 1, {});
		pictures.get({}, 180.f, 1.f, 0.f);
		pictures.end_frame();
		in_progress = fixture.started(1).m_cancel;
	}
	check(in_progress.stop_requested() && fixture.m_wakes == 0 && renderer.m_live.empty());
}

static void switch_and_shutdown(open_preview_function* open) {
	s_gate gate;
	current = &gate;
	fgui::c_renderer renderer;
	std::stop_token turning, thumbnail;
	{
		c_preview_pictures pictures(renderer, open, [&] { gate.wake(); });
		const auto frame = [&](uint32_t serial, float yaw, bool card) {
			pictures.begin_frame("a", "x", serial, {});
			const auto image = pictures.get({ 0 }, 180.f, yaw, 0.f).m_image;
			if (card)
				check(!pictures.get({ 1 }, 56.f).m_image);
			pictures.end_frame();
			return image;
		};
		check(!frame(1, 0.f, open == open_warm));
		gate.started(1);
		gate.release(1);
		gate.completed(1);
		check(renderer.m_live.at(frame(1, 1.f, true)) == 1);
		const auto [old_turn, old_card] = gate.turn_and_card(2);
		// The same requests on the next revision must still cancel both old draws.
		check(!frame(2, 1.f, true) && renderer.m_live.empty());
		check(old_turn.m_cancel.stop_requested() && old_card.m_cancel.stop_requested());
		check(gate.started(4).m_pixels == 180);
		gate.release(4);
		gate.completed(2);
		const auto image = frame(2, 2.f, true);
		check(renderer.m_live.at(image) == 4);
		const auto [turn, card] = gate.turn_and_card(5);
		check(turn.m_source != old_turn.m_source && card.m_source != old_card.m_source);
		if (open == open_warm) {
			check(old_card.m_parent == old_turn.m_source && card.m_parent == turn.m_source);
			check(gate.m_opens == 2);
		}
		check(frame(2, 2.f, true) == image && renderer.m_live.size() == 1);
		turning = turn.m_cancel;
		thumbnail = card.m_cancel;
		check(!turning.stop_requested() && !thumbnail.stop_requested());
	}
	check(turning.stop_requested() && thumbnail.stop_requested());
	check(gate.m_wakes == 2 && renderer.m_loads == 2 && renderer.m_live.empty() && !renderer.m_error);
}

static void failure_details() {
	s_case scene;
	auto& gate = scene.m_gate;
	gate.m_problems = {
		{ problem_kind::internal, {}, 0, "optional texture", false, "Texture missing." },
		{ problem_kind::internal, "mesh.ini", 7, "missing vertices", true, {} }
	};
	auto& pictures = scene.m_pictures;
	const auto frame = [&](uint32_t serial, int option) {
		pictures.begin_frame("a", "x", serial, {});
		const auto shown = pictures.get({ option }, 180.f, 0.f, 0.f);
		pictures.end_frame();
		return shown;
	};
	check(!frame(1, 0).m_failed);
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	const auto shown = frame(1, 0);
	check(shown.m_failed && !shown.m_image && shown.m_text == "missing vertices");
	const auto* problems = pictures.failure();
	check(problems && problems->size() == 2);
	check(!problems->front().m_blocks && problems->front().m_detail == "optional texture");
	const auto& blocker = problems->back();
	check(blocker.m_blocks && blocker.m_subject == "mesh.ini" && blocker.m_line == 7 && blocker.m_detail == shown.m_text);
	check(!frame(1, 1).m_failed && !pictures.failure());
	gate.started(2);
	gate.release(2);
	gate.completed(2);
	check(frame(1, 1).m_failed && pictures.failure());
	check(!frame(2, 1).m_failed && !pictures.failure());
}

static void first_upload_retry() {
	s_case scene;
	auto& gate = scene.m_gate;
	const auto draw = [&](float angle) {
		scene.m_pictures.begin_frame("saved", {}, 3, {});
		const auto shown = scene.m_pictures.get({}, 320.f, angle, 0.f);
		scene.m_pictures.end_frame();
		return shown;
	};
	check(!draw(1.f).m_image);
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	scene.m_renderer.m_refuse = true;
	const auto earlier = draw(2.f);
	check(!earlier.m_failed && !earlier.m_image);
	gate.started(2);
	gate.release(2);
	gate.completed(2);
	check(draw(2.f).m_retry_after == 0.f && scene.m_pictures.view_due());
	scene.m_renderer.m_refuse = false;
	check(draw(2.f).m_image && scene.m_renderer.m_attempts == 3);
}

static void same_angle_retry() {
	s_case scene;
	auto& gate = scene.m_gate;
	scene.frame(0.f);
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	const auto original = scene.frame(42.f);
	check(original && gate.started(2).m_yaw == 42.f);
	gate.release(2);
	gate.completed(2);
	scene.m_renderer.m_refuse = true;
	check(scene.frame(42.f) == original && scene.m_renderer.m_attempts == 2);
	scene.m_renderer.m_refuse = false;
	const auto recovered = scene.frame(42.f);
	check(recovered != original && scene.m_renderer.m_live.at(recovered) == 2);
	check(scene.m_renderer.m_live.size() == 1 && !scene.m_renderer.m_error);
}

static void upload_backoff() {
	s_case scene;
	const auto frame = [&](std::chrono::milliseconds elapsed, bool active = true) {
		scene.m_pictures.begin_frame("a", "x", 1, {});
		const auto result = scene.m_pictures.get({ 0 }, 180.f, 42.f, 1.25f, active, std::chrono::steady_clock::time_point{} + elapsed);
		scene.m_pictures.end_frame();
		return result;
	};
	scene.frame(0.f);
	scene.m_gate.started(1);
	scene.m_gate.release(1);
	scene.m_gate.completed(1);
	const auto original = frame(0ms).m_image;
	check(original && scene.m_gate.started(2).m_yaw == 42.f);
	scene.m_gate.release(2);
	scene.m_gate.completed(2);
	scene.m_renderer.m_refuse = true;
	check(frame(1ms).m_retry_after == 0.f);
	check(frame(2ms).m_retry_after == .25f);
	for (int ms = 3; ms < 252; ++ms)
		check(frame(std::chrono::milliseconds(ms)).m_image == original);
	check(scene.m_renderer.m_attempts == 3);
	check(frame(252ms).m_retry_after == .25f);
	scene.m_renderer.m_refuse = false;
	check(frame(502ms, false).m_retry_after < 0.f && scene.m_renderer.m_attempts == 4);
	const auto recovered = frame(503ms);
	check(recovered.m_retry_after < 0.f && scene.m_renderer.m_live.at(recovered.m_image) == 2);
	check(scene.m_renderer.m_attempts == 5 && !scene.m_renderer.m_error);
}

static void publication() {
	s_case scene;
	auto& gate = scene.m_gate;
	scene.frame(0.f);
	const auto first = gate.started(1);
	scene.frame(10.f);
	check(!first.m_cancel.stop_requested());
	gate.release(1);
	gate.started(2);
	gate.release(2);
	gate.completed(2);
	const auto latest = scene.frame(20.f);
	check(latest && scene.m_renderer.m_live.at(latest) == 2 && scene.m_renderer.m_loads == 1);
	gate.started(3);
	gate.release(3);
	gate.completed(3);
	scene.m_renderer.m_refuse = true;
	check(scene.frame(30.f) == latest);
	check(scene.m_renderer.m_live.size() == 1);
	gate.started(4);
	scene.m_renderer.m_refuse = false;
	gate.release(4);
	gate.completed(4);
	check(scene.m_renderer.m_live.at(scene.frame(30.f)) == 4);
	check(!scene.frame(30.f, false, 1));
	check(!scene.m_renderer.m_error);
}

static std::unique_ptr<c_preview_source> unexpected_source(const std::filesystem::path&, const std::filesystem::path&) {
	throw std::runtime_error("linked view used the saved opener");
}

static void refinement() {
	s_case scene;
	auto& gate = scene.m_gate;
	gate.m_small_only = true;
	const auto draw = [&](float side) { return scene.frame(1.f, false, 0, side); };
	check(!draw(320.f));
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	const auto moving = draw(320.f);
	check(moving && draw(768.f) == moving);
	check(gate.started(2).m_pixels == 768);
	gate.release(2);
	check(gate.started(3).m_pixels == 320);
	check(draw(768.f) == moving);
	gate.release(3);
	gate.completed(2);
	const auto fallback = draw(768.f);
	check(fallback && scene.m_renderer.m_live.at(fallback) == 3);
	check(draw(768.f) == fallback && scene.m_renderer.m_live.size() == 1);
	check(!scene.frame(1.f, false, 1, 768.f));
}

static void linked_source() {
	s_case scene;
	auto& gate = scene.m_gate;
	scene.frame(0.f);
	gate.started(1);
	gate.release(1);
	gate.completed(1);
	const auto front = scene.frame(0.f);
	check(front);
	c_preview_pictures viewer(scene.m_renderer, unexpected_source, [&] { gate.wake(); });
	const auto draw = [&](const c_preview_pictures* linked) {
		viewer.begin_frame("a", "x", 1, {}, linked);
		const auto shown = viewer.get({ 1 }, 360.f, 15.f, 0.f);
		viewer.end_frame();
		return shown;
	};
	check(!draw(&scene.m_pictures).m_image);
	const auto linked = gate.started(2);
	check(linked.m_pixels == 360 && linked.m_yaw == 15.f);
	gate.release(2);
	gate.completed(2);
	const auto image = draw(&scene.m_pictures).m_image;
	check(image && image != front && scene.frame(0.f) == front);
	check(draw(&scene.m_pictures).m_image == image);
	// Switching the opener alone invalidates the source and the uploaded picture.
	check(!draw(nullptr).m_image);
	gate.completed(3);
	check(draw(nullptr).m_failed && scene.frame(0.f) == front);
	check(scene.m_renderer.m_live.size() == 1 && !scene.m_renderer.m_error);
}

class c_scene_source final : public c_slow_source {
public:
	std::shared_ptr<const s_saved_figure> figure(std::span<const uint32_t> options, std::stop_token cancel, s_preview& report) override {
		// Use the gate even for cancelled scenes, as for the CPU workers above.
		draw(options, 1, cancel);
		report.m_partial_warning = std::to_string(options.front());
		return std::make_shared<s_saved_figure>();
	}
};

static std::unique_ptr<c_preview_source> open_scene(const std::filesystem::path&, const std::filesystem::path&) {
	return std::make_unique<c_scene_source>();
}

class c_test_target : public c_preview_target {
public:
	explicit c_test_target(fgui::c_renderer& renderer) : m_renderer(renderer) {}
	~c_test_target() override { reset(); }

	void reset() override {
		if (m_image)
			m_renderer.unload_image(std::exchange(m_image, 0u));
	}

	fgui::image_handle draw(const s_saved_figure* replacement, const s_preview_camera& camera) override {
		check(std::this_thread::get_id() == m_renderer.m_thread);
		if (replacement)
			++m_uploads;
		if (!m_image) {
			check(replacement);
			const uint8_t pixel = 1;
			m_image = m_renderer.load_image(&pixel, 1, 1);
		}
		m_views.push_back(camera);
		return m_fail ? 0u : m_image;
	}

	fgui::c_renderer& m_renderer;
	fgui::image_handle m_image{};
	std::vector<s_preview_camera> m_views;
	int m_uploads = 0;
	bool m_fail = false;
};

class c_preparing_target final : public c_test_target {
	struct s_plan final : s_prepared {
		const s_saved_figure* m_scene = nullptr;
		uint8_t m_call = 0;
	};
public:
	using c_test_target::c_test_target;

	std::shared_ptr<const s_prepared> prepare(const s_saved_figure& figure, std::stop_token cancel) override {
		const auto result = c_slow_source(1).draw({}, 2, cancel);
		auto plan = std::make_shared<s_plan>();
		plan->m_scene = &figure;
		plan->m_call = result.m_rgba.front();
		plan->m_can_pose = true;
		return plan;
	}

	fgui::image_handle draw_prepared(const s_saved_figure& replacement, const s_prepared* prepared, const s_preview_camera& camera) override {
		const auto* plan = dynamic_cast<const s_plan*>(prepared);
		check(plan && plan->m_scene == &replacement && plan->m_call == 4);
		return draw(&replacement, camera);
	}
};

static void prepared_pose() {
	s_gate gate;
	current = &gate;
	gate.m_hold_cancelled = 2;
	fgui::c_renderer renderer;
	{
		auto target = std::make_unique<c_preparing_target>(renderer);
		auto& pass = *target;
		c_preview_pictures pictures(renderer, open_scene, [&] { gate.wake(); }, std::move(target));
		const auto frame = [&](int option, int pose) {
			pictures.prepare_view();
			pictures.begin_frame("a", "x", 1, {});
			const auto shown = pictures.get_view({ option }, 180.f, 13.f, 2.f, 1.f, 0.f, 0.f, true, pose);
			pictures.end_frame();
			return shown;
		};
		check(!frame(0, 0).m_image);
		const auto first = gate.started(1);
		gate.release(1);
		const auto stale = gate.started(2);
		check(!frame(1, 0).m_image && !frame(0, 0).m_image);
		gate.release(2);
		check(stale.m_cancel.stop_requested() && stale.m_thread == first.m_thread && stale.m_thread != renderer.m_thread);
		check(gate.started(3).m_pixels == 1 && !pictures.view_due());
		gate.release(3);
		check(gate.started(4).m_pixels == 2);
		gate.release(4);
		gate.completed(1);
		check(pictures.view_due());
		const auto original = frame(0, 0);
		check(original.m_gpu && original.m_can_pose && !pictures.view_due());
		check(frame(0, 2).m_image == original.m_image && pictures.view_due());
		check(frame(0, 2).m_can_pose && !pictures.view_due());
		check(pass.m_uploads == 1 && pass.m_views.size() == 2 && pass.m_views.back().m_pose == 2);
		pass.m_fail = true;
		check(frame(0, 1).m_can_pose && pictures.view_due());
		const auto fallback = frame(0, 1);
		check(!fallback.m_gpu && !fallback.m_can_pose && !fallback.m_fallback.empty());
		check(gate.started(5).m_pixels == 180);
	}
	check(renderer.m_live.empty() && !renderer.m_error && gate.m_wakes == 1);
}

static void model_pass() {
	s_gate gate;
	current = &gate;
	fgui::c_renderer renderer;
	{
		auto target = std::make_unique<c_test_target>(renderer);
		auto& pass = *target;
		c_preview_pictures pictures(renderer, open_scene, [&] { gate.wake(); }, std::move(target));
		const auto frame = [&](int option, float yaw, float side = 1480.f) {
			pictures.prepare_view();
			pictures.begin_frame("a", "x", 1, {});
			const auto shown = pictures.get_view({ option }, side, yaw, 4.f, 2.f, -.25f, .1f, true);
			pictures.end_frame();
			return shown;
		};
		check(!frame(0, 0.f).m_image);
		const auto first = gate.started(1);
		check(first.m_thread != renderer.m_thread && !frame(0, 17.f).m_image && !first.m_cancel.stop_requested());
		gate.release(1);
		gate.completed(1);
		check(pictures.view_due() && pass.m_views.empty());
		const auto initial = frame(0, 17.f);
		check(initial.m_gpu && initial.m_image && initial.m_text == "0" && initial.m_fallback.empty());
		const s_preview_camera expected{ 1480, 17.f, 4.f, 2.f, -.25f, .1f };
		check(pass.m_views.size() == 1 && pass.m_views.front() == expected && !pictures.view_due());
		check(frame(0, 45.f, 1800.f).m_image == initial.m_image && pictures.view_due() && pass.m_views.size() == 1);
		check(frame(0, 45.f, 1800.f).m_image == initial.m_image && !pictures.view_due());
		check(pass.m_views.size() == 2 && pass.m_views.back().m_side == 1800 && pass.m_views.back().m_yaw == 45.f && pass.m_uploads == 1);
		check(frame(1, 50.f).m_image == initial.m_image);
		const auto replaced = gate.started(2);
		check(frame(2, 60.f).m_image == initial.m_image && replaced.m_cancel.stop_requested());
		gate.started(3);
		gate.release(3);
		gate.completed(2);
		const auto latest = frame(2, 60.f);
		check(latest.m_gpu && latest.m_text == "2" && pass.m_uploads == 2 && pass.m_views.size() == 3);
		check(renderer.m_loads == 1 && renderer.m_live.size() == 1);
	}
	check(renderer.m_live.empty() && !renderer.m_error && gate.m_calls.size() == 3);
}

static void model_fallback(bool unsupported) {
	s_gate gate;
	current = &gate;
	fgui::c_renderer renderer;
	{
		auto target = std::make_unique<c_test_target>(renderer);
		auto& pass = *target;
		pass.m_fail = true;
		c_preview_pictures pictures(renderer, unsupported ? open_source : open_scene, [&] { gate.wake(); }, std::move(target));
		const auto frame = [&] {
			pictures.prepare_view();
			pictures.begin_frame("a", "x", 1, {});
			const auto shown = pictures.get_view({ 0 }, 1600.f, 12.f, 0.f, 1.f, 0.f, 0.f, true);
			pictures.end_frame();
			return shown;
		};
		check(!frame().m_image);
		if (!unsupported) {
			gate.started(1);
			gate.release(1);
		}
		gate.completed(1);
		check(!frame().m_fallback.empty() && renderer.m_live.empty());
		const size_t n = unsupported ? 1 : 2;
		const auto cpu = gate.started(n);
		check(cpu.m_pixels == 768 && cpu.m_yaw == 12.f);
		gate.release(n);
		gate.completed(2);
		const auto shown = frame();
		check(shown.m_image && !shown.m_gpu && !shown.m_fallback.empty());
		if (unsupported) {
			check(shown.m_retry_after < 0.f && frame().m_image == shown.m_image && pass.m_uploads == 0);
		} else {
			check(shown.m_retry_after >= 0.f && shown.m_retry_after <= 1.f && pass.m_uploads == 1);
			if (shown.m_retry_after > .1f)
				check(!pictures.view_due());
			pass.m_fail = false;
			// Wait only for the advertised retry deadline, never for worker progress.
			std::this_thread::sleep_for(std::chrono::duration<float>(shown.m_retry_after) + 1ms);
			check(pictures.view_due());
			const auto pending = frame();
			check(pending.m_image == shown.m_image && !pending.m_fallback.empty());
			const auto retry = gate.started(3);
			check(retry.m_pixels == 1 && !pictures.view_due());
			for (int i = 0; i < 10; ++i)
				check(frame().m_image == shown.m_image && !retry.m_cancel.stop_requested());
			gate.release(3);
			gate.completed(3);
			const auto recovered = frame();
			check(recovered.m_gpu && recovered.m_image != shown.m_image && recovered.m_fallback.empty());
			check(pass.m_uploads == 2 && pass.m_views.back().m_yaw == 12.f && !pictures.view_due());
			check(renderer.m_live.size() == 1 && !renderer.m_live.contains(shown.m_image));
		}
	}
	check(renderer.m_live.empty() && !renderer.m_error);
}

int main() {
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	std::signal(SIGABRT, [](int) { std::_Exit(4); });
	int failures = 0;
	const auto run = [&](const char* name, void (*test)()) {
		try {
			test();
			std::printf("PASS %s\n", name);
		} catch (const std::exception& error) {
			std::printf("FAIL %s: %s\n", name, error.what());
			++failures;
		}
	};
	run("drag", [] { drag(open_source); });
	run("angles", angles);
	run("delayed_angle", delayed_angle);
	run("unchanged_pixels", unchanged_pixels);
	run("discontinuity", discontinuity);
	run("return_to_displayed", return_to_displayed);
	run("card_limit", [] { card_limit(false); });
	run("failed_card_limit", [] { card_limit(true); });
	run("hidden_cards", hidden_cards);
	run("shutdown", shutdown);
	run("switch_and_shutdown", [] { switch_and_shutdown(open_source); });
	run("warm_drag", [] { drag(open_warm); });
	run("warm_switch_and_shutdown", [] { switch_and_shutdown(open_warm); });
	run("linked_source", linked_source);
	run("refinement", refinement);
	run("publication", publication);
	run("failure_details", failure_details);
	run("first_upload_retry", first_upload_retry);
	run("same_angle_retry", same_angle_retry);
	run("upload_backoff", upload_backoff);
	run("prepared_pose", prepared_pose);
	run("model_pass", model_pass);
	run("model_unavailable", [] { model_fallback(true); });
	run("model_draw_failure", [] { model_fallback(false); });
	return failures ? 1 : 0;
}
