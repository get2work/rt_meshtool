// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/preview_pictures.h"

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
	size_t m_wakes = 0;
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
		current->m_changed.wait_for(lock, cancel, 10s, [&] { return current->m_calls[n - 1].m_released; });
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
	check(draw(2.f).m_retry_after == 0.f);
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
	return failures ? 1 : 0;
}
