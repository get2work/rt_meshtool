// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/convert.h"
#include "session/status.h"

namespace rt_meshtool {
	// Keep the original indices: a hidden layer still owns its choice.
	inline std::vector<size_t> visible_layers(const s_inspection& found, std::span<const int> options, bool appearance) {
		const auto& rows = found.m_variants;
		std::vector<size_t> visible;
		if (options.size() != rows.size())
			return visible;
		visible.reserve(rows.size());
		for (size_t i = 0; i < rows.size(); ++i) {
			const auto& row = rows[i];
			const size_t distance = row.m_parent_distance;
			if (row.m_options.empty() || distance > i)
				continue;
			if (distance) {
				const auto parent = i - distance;
				if (!std::binary_search(visible.begin(), visible.end(), parent) ||
					static_cast<size_t>(options[parent]) >= rows[parent].m_options.size() ||
					!row.applies_to(static_cast<uint32_t>(options[parent])))
					continue;
			}
			visible.push_back(i);
		}
		if (appearance && !visible.empty() && visible.front() == 0)
			visible.erase(visible.begin());
		return visible;
	}

	struct s_preset_group {
		const char* m_id;
		const char* m_title;
	};

	inline constexpr s_preset_group preset_groups[] = {
		{ "everyday", "Normal" },
		{ "combat", "Combat" },
		{ "swimming", "Swimming" },
		{ "honor", "Transformation" }
	};

	// Combat and Normal share the mod's day slots, but not the player's edits.
	struct s_versions {
		int m_first = 0, m_end = 0;
		bool includes(int slot) const { return slot >= m_first && slot < m_end; }
	};
	inline constexpr s_versions state_versions[] = { { 0, 4 }, { 0, 4 }, { 4, 6 }, { 6, 10 } };

	inline int state_for(int slot, int preferred) {
		if (slot >= 6 && slot < 10)
			return 3;
		if (slot >= 4 && slot < 6)
			return 2;
		return preferred == 1 ? 1 : 0;
	}

	inline int compatible_version(const s_inspection& found, size_t part, s_versions versions) {
		if (!part || part >= found.m_variants.size() || found.m_variants[part].m_parent_distance != part)
			return -1;
		for (int i = versions.m_first; i < versions.m_end && static_cast<size_t>(i) < found.m_variants.front().m_options.size(); ++i)
			if (found.m_variants[part].applies_to(static_cast<uint32_t>(i)))
				return i;
		return -1;
	}

	// Only this wardrobe has two mutually exclusive sources for each of these categories.
	inline bool paired_layers(const s_inspection& found) {
		const auto& rows = found.m_variants;
		const auto matches = [&](size_t i, std::string_view name, uint32_t mask) {
			const auto& row = rows[i];
			return row.m_name == name && row.m_parent_distance == i && row.m_parent_mask == mask && row.m_options.size() > 1;
		};
		return rows.size() >= 6 && rows[0].m_name == "Wardrobe" && rows[0].m_options.size() == 10 &&
			matches(1, "Upper", 0x041) && matches(2, "Skirt", 0x041) && matches(3, "Underwear", 0x041) &&
			matches(4, "Sapphire top", 0x124) && matches(5, "Sapphire bottom", 0x124);
	}

	struct s_layer_category {
		size_t m_key, m_part;
		std::string_view m_name;
		bool m_paired = false;

		std::string_view option(std::string_view value) const {
			if (m_key == m_part)
				return value;
			if (value == "On")
				return m_key == 1 ? "Top on" : "Bottom on";
			if (value == "Off")
				return m_key == 1 ? "Top off" : "Bottom off";
			return value;
		}
	};

	// The rail keeps the Custom key. Cards and edits always use the actual variant.
	inline s_layer_category layer_category(const s_inspection& found, size_t index, int slot, s_versions versions) {
		const auto& rows = found.m_variants;
		const bool top = index == 1 || index == 4;
		if ((!top && index != 3 && index != 5) || !paired_layers(found))
			return { index, index, rows[index].m_name };
		const size_t custom = top ? 1 : 3, sapphire = top ? 4 : 5;
		const bool use_sapphire = rows[sapphire].applies_to(static_cast<uint32_t>(slot)) || compatible_version(found, custom, versions) < 0;
		return { custom, use_sapphire ? sapphire : custom, top ? "Top" : "Bottom", true };
	}

	inline std::vector<int> layer_defaults(const s_inspection& found, s_versions versions) {
		std::vector<int> choices;
		choices.reserve(found.m_variants.size());
		for (const auto& part : found.m_variants)
			choices.push_back(static_cast<int>(part.m_default));
		if (!choices.empty() && versions.m_end && !versions.includes(choices.front()))
			choices.front() = versions.m_first;
		return choices;
	}

	struct s_layer_camera {
		float m_yaw, m_pitch, m_x, m_y;
		int m_zoom;
		bool m_playing, m_turned;
	};

	struct s_layer_look {
		std::vector<int> m_original, m_choices;
		std::vector<std::vector<int>> m_undo;
		std::optional<s_layer_camera> m_camera;
		bool m_enabled = false;

		void remember(const std::vector<int>& options) {
			if (m_undo.size() == 32)
				m_undo.erase(m_undo.begin());
			m_undo.push_back(options);
		}

		void undo(std::vector<int>& options) {
			if (!m_undo.empty()) {
				options = std::move(m_undo.back());
				m_undo.pop_back();
			}
		}
	};

	struct s_layer_looks {
		std::array<s_layer_look, 4> m_states;
		int m_state = 0, m_count = 3;
		s_layer_look& current() { return m_states[m_state]; }

		bool enabled(int state) const {
			return state == 0 || (state > 0 && state < m_count && m_states[state].m_enabled);
		}

		// The session owns the active options. Inactive looks exist only in this editor.
		void sync(const std::vector<int>& options, int state, bool transforms = false) {
			m_count = transforms ? 4 : 3;
			m_state = state >= 0 && state < m_count ? state : 0;
			auto& look = current();
			look.m_enabled = true;
			if (look.m_choices.empty())
				look.m_original = options;
			else if (look.m_choices != options)
				look.remember(look.m_choices);
			look.m_choices = options;
		}

		// Seed only an unopened Normal tab, without carrying history across the edit boundary.
		void seed_normal(const s_layer_looks& before) {
			auto& normal = m_states[0];
			const auto& source = before.m_states[0].m_choices;
			if (!m_state || !normal.m_choices.empty() || source.empty() || source.size() != current().m_choices.size())
				return;
			normal.m_original = normal.m_choices = source;
		}

		// The tab is where the look is worn. Only the source slot determines its versions.
		s_versions versions(int slot) const {
			if (slot < 0 || slot >= state_versions[m_count - 1].m_end)
				return state_versions[m_state];
			return state_versions[state_for(slot, 0)];
		}

		bool fits(const s_inspection& found, std::span<const uint32_t> assigned) const {
			if (assigned.empty() || assigned.size() != found.m_variants.size() ||
				assigned.front() >= static_cast<uint32_t>(state_versions[m_count - 1].m_end))
				return false;
			for (size_t i = 0; i < assigned.size(); ++i)
				if (assigned[i] >= found.m_variants[i].m_options.size())
					return false;
			return true;
		}

		void prepare(int state, const s_inspection& found, std::span<const uint32_t> assigned = {}) {
			if (state < 0 || state >= m_count || !m_states[state].m_choices.empty())
				return;
			auto& look = m_states[state];
			const auto range = state_versions[state];
			if (fits(found, assigned)) {
				look.m_choices.assign(assigned.begin(), assigned.end());
				look.m_enabled = true;
			} else {
				look.m_choices = layer_defaults(found, range);
			}
			look.m_original = look.m_choices;
		}

		const s_preset_choice* assigned_preset(const s_inspection& found, const s_wardrobe_plan& plan, const std::string& context) const {
			const auto pinned = plan.m_defaults.find(context);
			if (pinned != plan.m_defaults.end() && pinned->second == "@original")
				return nullptr;
			const s_preset_choice* first = nullptr;
			for (const auto& preset : plan.m_presets) {
				if (!preset.m_selected || !preset.has_context(context) || (m_count < 4 && preset.has_context("honor")) ||
					!fits(found, preset.m_options))
					continue;
				if (pinned != plan.m_defaults.end() && preset.m_id == pinned->second)
					return &preset;
				if (!first)
					first = &preset;
			}
			return context == "honor" ? nullptr : first;
		}

		void sync_wardrobe(const s_inspection& found, const s_form& form, bool transforms, const s_layer_looks* before = nullptr) {
			sync(form.m_options, form.m_wardrobe_state, transforms);
			for (int i = 0; i < m_count; ++i) {
				if (!m_states[i].m_choices.empty())
					continue;
				if (const auto* preset = assigned_preset(found, form.m_wardrobe, preset_groups[i].m_id)) {
					prepare(i, found, preset->m_options);
				} else {
					if (!i && before)
						seed_normal(*before);
					prepare(i, found);
				}
			}
		}

		void select(int state, std::vector<int>& options) {
			if (m_state == state || !enabled(state) || m_states[state].m_choices.size() != options.size())
				return;
			current().m_choices = options;
			m_state = state;
			options = current().m_choices;
		}

		void enable(int state, bool on, std::vector<int>& options) {
			if (state <= 0 || state >= m_count || m_states[state].m_choices.empty())
				return;
			if (!on && state == m_state)
				select(0, options);
			m_states[state].m_enabled = on;
			if (on)
				select(state, options);
		}

		int normal_version(int target) const {
			const auto& normal = m_states[0].m_choices;
			if (!m_state || !enabled(m_state) || normal.empty() || !state_versions[0].includes(normal.front()))
				return -1;
			const int slot = normal.front();
			const auto range = versions(target);
			if (range.m_first == state_versions[2].m_first)
				return slot == 1 || slot == 2 ? slot + 3 : -1;
			return range.m_first + slot;
		}

		bool copy_normal(const s_inspection& found, std::vector<int>& options) {
			const int slot = options.empty() ? -1 : normal_version(options.front());
			const auto& normal = m_states[0].m_choices;
			if (slot < 0 || normal.size() != options.size() || normal.size() != found.m_variants.size() ||
				static_cast<size_t>(slot) >= found.m_variants.front().m_options.size())
				return false;
			// Test both parent chains with the copied choices, not the previous destination version.
			auto mapped = normal;
			mapped.front() = slot;
			const auto target = visible_layers(found, mapped, true);
			auto next = options;
			next.front() = slot;
			for (const auto i : visible_layers(found, normal, true)) {
				if (!std::binary_search(target.begin(), target.end(), i))
					continue;
				if (static_cast<size_t>(normal[i]) >= found.m_variants[i].m_options.size())
					return false;
				next[i] = normal[i];
			}
			if (next == options)
				return false;
			current().remember(options);
			options = std::move(next);
			return true;
		}
	};

	// Zero follows the selection through resizes. Browsing pins a one-based option instead.
	inline size_t layer_page(size_t count, size_t capacity, int selected, size_t first) {
		if (!capacity || !count)
			return 0;
		const auto anchor = first && first <= count ? first - 1 : static_cast<size_t>(selected);
		return anchor < count ? anchor / capacity * capacity : 0;
	}
}
