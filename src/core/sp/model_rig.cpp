// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_rig.h"

#include <algorithm>
#include <numeric>
#include <set>

#include "core/mod/ini.h"

namespace rt_meshtool::sp {
	namespace {
		using role_map = std::map<std::string, uint32_t, std::less<>>;

		constexpr std::string_view sides[] = { "l", "r" };
		constexpr std::string_view fingers[] = { "thumb", "index", "middle", "ring", "pinky" };
		constexpr std::string_view needed[] = { "upperarm", "lowerarm", "hand", "thigh", "calf", "foot" };
		constexpr std::pair<std::string_view, std::string_view> limbs[] = { { "clavicle", "upperarm" }, { "upperarm", "lowerarm" }, { "lowerarm", "hand" },
			{ "thigh", "calf" }, { "calf", "foot" }, { "foot", "ball" } };

		struct s_words {
			std::string_view m_role, m_words; // with a blank around each word
		};
		constexpr s_words words[] = {
			{ "clavicle", " clavicle collar shoulder collarbone " },
			{ "upperarm", " upperarm uparm arm armupper " },
			{ "lowerarm", " lowerarm forearm elbow loarm armlower " },
			{ "hand", " hand wrist " },
			{ "thigh", " thigh upleg upperleg hip legupper " },
			{ "calf", " calf shin leg lowerleg knee loleg leglower " },
			{ "foot", " foot ankle " },
			{ "ball", " toe toes toebase ball " }
		};
		// bones of controls and helpers, and what is held in a hand
		constexpr std::string_view skipped = " twist roll corrective ik fk pole ctrl control end nub target helper share palm heel fixed socket tip mch vis metacarpal prop weapon out in fwd bck ";
		constexpr std::pair<std::string_view, std::string_view> humanoid[] = { { "UpperArm", "upperarm" }, { "LowerArm", "lowerarm" }, { "Hand", "hand" },
			{ "Shoulder", "clavicle" }, { "UpperLeg", "thigh" }, { "LowerLeg", "calf" }, { "Foot", "foot" }, { "Toes", "ball" } };
		constexpr std::string_view prefixes[] = { "mixamorig", "cc_base", "j_bip", "j_sec", "def", "org", "bip", "valvebiped" }; // some with a number behind

		[[noreturn]] void refuse(const std::string& why) {
			throw c_data_error(problem_kind::not_supported, why);
		}

		bool has_word(std::string_view list, std::string_view word) {
			return !word.empty() && list.find(" " + std::string(word) + " ") != list.npos;
		}

		bool is_digit(char c) { return c >= '0' && c <= '9'; }
		bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
		bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

		std::string with(std::string_view role, std::string_view side) {
			return std::string(role) + "_" + std::string(side);
		}

		std::string_view without_prefix(std::string_view name) {
			for (bool found = true; found;) {
				found = false;
				const auto lower = lower_case(name);
				for (const auto prefix : prefixes) {
					if (!lower.starts_with(prefix))
						continue;
					auto end = prefix.size();
					if (prefix == "mixamorig" || prefix == "bip")
						while (end < lower.size() && is_digit(lower[end]))
							++end;
					const auto rest = (std::min)(lower.find_first_not_of(":_-. ", end), lower.size());
					if (rest > end) {
						name.remove_prefix(rest);
						found = true;
						break;
					}
				}
			}
			return name;
		}

		struct s_meaning {
			char m_side = 0; // l, r or 0
			std::string m_word, m_digits;
		};

		// the word is empty for bones that only control or help others
		s_meaning meaning(std::string_view name) {
			name = without_prefix(name.substr(name.rfind('|') + 1));
			name = name.substr(name.rfind(':') + 1);
			std::vector<std::string> parts(1);
			for (size_t i = 0; i < name.size(); ++i) {
				const char c = name[i], before = i ? name[i - 1] : 0;
				const bool letter = is_lower(c) || is_upper(c), letter_before = is_lower(before) || is_upper(before);
				if ((is_lower(before) && is_upper(c)) || (letter_before && is_digit(c)) || (is_digit(before) && letter) || !(letter || is_digit(c)))
					parts.emplace_back();
				if (letter || is_digit(c))
					parts.back() += is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c;
			}
			for (size_t i = 0; i < parts.size(); ++i)
				for (const std::string side : { "left", "right" })
					if (parts[i].starts_with(side) && parts[i] != side) { // "leftarm"
						parts.insert(parts.begin() + static_cast<ptrdiff_t>(i) + 1, parts[i].substr(side.size()));
						parts[i] = side;
						break;
					}
			s_meaning result;
			bool helper = false;
			for (const auto& part : parts) {
				if (part == "l" || part == "left" || part == "r" || part == "right") {
					if (!result.m_side)
						result.m_side = part[0];
				} else if (!part.empty() && part != "c") {
					helper |= has_word(skipped, part);
					(is_digit(part[0]) ? result.m_digits : result.m_word) += part;
				}
			}
			if (helper)
				result.m_word.clear();
			return result;
		}

		// a bone and all above it, from the bone up
		std::vector<uint32_t> above(const s_model_source& source, uint32_t bone) {
			std::vector<uint32_t> result;
			for (auto i = static_cast<int32_t>(bone); i >= 0; i = source.m_bones[static_cast<size_t>(i)].m_parent)
				result.push_back(static_cast<uint32_t>(i));
			return result;
		}

		bool holds(const std::vector<uint32_t>& list, uint32_t value) {
			return std::ranges::find(list, value) != list.end();
		}

		void name_by_words(const s_model_source& source, role_map& roles) {
			std::map<std::pair<std::string, char>, std::vector<uint32_t>> found;
			for (uint32_t i = 0; i < source.m_bones.size(); ++i) {
				const auto [side, word, digits] = meaning(source.m_bones[i].m_name);
				if (!side || word.empty())
					continue;
				const auto known = std::ranges::find_if(words, [&](const s_words& each) { return has_word(each.m_words, word); });
				if (known != std::end(words)) {
					roles.emplace(with(known->m_role, { &side, 1 }), i);
				} else if (word == "finger" && !digits.empty()) {
					found[{ std::string(fingers[(std::min)(digits[0] - '0', 4)]), side }].push_back(i);
				} else {
					auto finger = std::ranges::find_if(fingers, [&](std::string_view each) { return word.find(each) != word.npos; });
					if (finger == std::end(fingers) && word.find("little") != word.npos)
						finger = std::end(fingers) - 1;
					if (finger != std::end(fingers))
						found[{ std::string(*finger), side }].push_back(i);
				}
			}
			for (auto& [finger, chain] : found) {
				std::ranges::stable_sort(chain, {}, [&](uint32_t i) { return above(source, i).size(); });
				for (size_t k = 0; k < (std::min)(chain.size(), size_t{ 3 }); ++k)
					roles[finger.first + "_0" + std::to_string(k + 1) + "_" + finger.second] = chain[k];
			}
		}

		bool is_role(const std::string& name) {
			if (name == "pelvis" || name == "head")
				return true;
			for (const auto side : sides) {
				for (const auto& each : words)
					if (name == with(each.m_role, side))
						return true;
				for (const auto finger : fingers)
					for (const char* k : { "_01", "_02", "_03" })
						if (name == with(std::string(finger) + k, side))
							return true;
			}
			return false;
		}

		void add_trunk(const s_model_source& source, role_map& roles) {
			const auto common = [&](std::string_view role) -> std::optional<uint32_t> {
				const auto other = above(source, roles.at(with(role, "r")));
				for (const auto bone : above(source, roles.at(with(role, "l"))))
					if (holds(other, bone))
						return bone;
				return std::nullopt;
			};
			const auto hips = common("thigh"), chest = common("upperarm");
			if (!hips || !chest || !holds(above(source, *chest), *hips))
				refuse("the legs and arms do not hang on one spine");

			std::optional<uint32_t> head;
			if (const auto known = roles.find("head"); known != roles.end())
				head = known->second;
			else if (const auto named = source.m_humanoid.find("head"); named != source.m_humanoid.end())
				head = named->second;
			size_t deepest = 0;
			bool named = head.has_value();
			for (uint32_t i = 0; i < source.m_bones.size() && !named; ++i) {
				const auto path = above(source, i);
				if (!holds(path, *chest))
					continue;
				const auto lower = lower_case(source.m_bones[i].m_name);
				if (meaning(source.m_bones[i].m_name).m_word == "head") {
					head = i;
					named = true;
				} else if (i != *chest && path.size() > deepest && (lower.find("spine") != lower.npos || lower.find("neck") != lower.npos)) {
					head = i;
					deepest = path.size();
				}
			}
			if (!head)
				refuse("no head or neck bone above the chest");

			const auto path = above(source, *head), trunk = above(source, *chest);
			const auto at = std::ranges::find(path, *chest);
			if (at == path.end())
				refuse("the head does not hang on the chest");
			for (auto i = at - path.begin() - 1, k = ptrdiff_t{ 0 }; i > 0; --i, ++k)
				roles["neck:" + std::to_string(k)] = path[static_cast<size_t>(i)];
			for (auto i = std::ranges::find(trunk, *hips) - trunk.begin() - 1, k = ptrdiff_t{ 0 }; i >= 0; --i, ++k)
				roles["spine:" + std::to_string(k)] = trunk[static_cast<size_t>(i)];
			roles.emplace("pelvis", *hips);
			roles["head"] = *head;
		}

		// the shortest way to turn one direction into another
		mat3 arc(const vec3& from, const vec3& to) {
			const auto a = unit(from), b = unit(to), v = cross(a, b);
			const double c = dot(a, b);
			if (c < -0.9999)
				refuse("a limb points exactly the opposite way; the bind pose cannot be used");
			const mat3 k{ { { 0, -v[2], v[1] }, { v[2], 0, -v[0] }, { -v[1], v[0], 0 } } };
			const auto kk = k * k;
			mat3 result = no_turn;
			for (size_t i = 0; i < 3; ++i)
				result[i] = result[i] + k[i] + kk[i] * (1 / (1 + c));
			return result;
		}

		vec3 turned(const vec3& axis, double angle, const vec3& v) {
			const auto across = cross(axis, v);
			return v + across * std::sin(angle) + cross(axis, across) * (1 - std::cos(angle));
		}

		// makes a length along one direction longer
		mat3 stretched(const vec3& along, double factor) {
			mat3 result = no_turn;
			for (size_t i = 0; i < 3; ++i)
				result[i] = result[i] + along * ((factor - 1) * along[i]);
			return result;
		}

		// eigenvectors of a symmetric matrix as rows, the largest first
		mat3 main_directions(mat3 m) {
			mat3 v = no_turn;
			for (int round = 0; round < 50; ++round) {
				size_t p = 0, q = 1;
				for (const auto& [i, j] : { std::pair<size_t, size_t>{ 0, 2 }, { 1, 2 } })
					if (std::abs(m[i][j]) > std::abs(m[p][q]))
						p = i, q = j;
				if (std::abs(m[p][q]) < 1e-300)
					break;
				const double t = (m[q][q] - m[p][p]) / (2 * m[p][q]);
				const double tangent = (t < 0 ? -1 : 1) / (std::abs(t) + std::sqrt(t * t + 1));
				const double c = 1 / std::sqrt(tangent * tangent + 1), s = tangent * c;
				mat3 turn = no_turn;
				turn[p][p] = turn[q][q] = c;
				turn[p][q] = -s;
				turn[q][p] = s;
				m = turn * m * transposed(turn);
				v = turn * v;
			}
			std::array<size_t, 3> order{ 0, 1, 2 };
			std::ranges::sort(order, std::greater{}, [&](size_t i) { return m[i][i]; });
			return { v[order[0]], v[order[1]], v[order[2]] };
		}

		// the rotation that lays directions onto others with the least squares (Kabsch)
		mat3 best_rotation(const std::vector<vec3>& from, const std::vector<vec3>& to) {
			mat3 sum{};
			for (size_t i = 0; i < from.size(); ++i)
				for (size_t r = 0; r < 3; ++r)
					sum[r] = sum[r] + to[i] * from[i][r];
			const auto right = main_directions(transposed(sum) * sum);
			const auto a = sum * right[0];
			auto b = sum * right[1];
			if (length(a) < 1e-9 || length(b) < 1e-6 * length(a))
				return arc(from.front(), to.front()); // all in one line
			const auto x = unit(a);
			b = unit(b - x * dot(b, x));
			return transposed(mat3{ right[0], right[1], cross(right[0], right[1]) }) * mat3{ x, b, cross(x, b) };
		}

		vec3 on_line(const std::vector<vec3>& points, const std::vector<double>& way, double at) {
			size_t i = 0;
			while (i + 2 < way.size() && way[i + 1] <= at)
				++i;
			const double size = way[i + 1] - way[i];
			return size > 0 ? points[i] + (points[i + 1] - points[i]) * ((at - way[i]) / size) : points[i];
		}

		bool hangs_loose(const std::string& bone) {
			const auto name = lower_case(bone);
			for (const auto word : { "skirt", "dress", "cloth", "coat", "cape", "robe" })
				if (name.find(word) != name.npos)
					return true;
			for (auto at = name.find("hem"); at != name.npos; at = name.find("hem", at + 1))
				if (at + 3 == name.size() || !is_lower(name[at + 3]))
					return true;
			return false;
		}
	}

	std::optional<uint32_t> s_game_skeleton::find(std::string_view name) const {
		const auto found = std::ranges::find(m_names, name);
		return found == m_names.end() ? std::nullopt : std::optional(static_cast<uint32_t>(found - m_names.begin()));
	}

	uint32_t s_game_skeleton::at(std::string_view name) const {
		const auto found = find(name);
		if (!found)
			refuse("the game's body has no bone " + std::string(name) + ", so this character cannot be replaced");
		return *found;
	}

	role_map find_roles(const s_model_source& source) {
		role_map roles;
		name_by_words(source, roles);
		for (const auto& [name, role] : humanoid)
			for (const std::string side : { "left", "right" })
				if (const auto found = source.m_humanoid.find(side + std::string(name)); found != source.m_humanoid.end())
					roles[with(role, { side.data(), 1 })] = found->second;
		for (const auto& [role, bone] : source.m_options.m_bones) {
			if (!is_role(role))
				refuse("the bone table names " + shortened(role) + ", which is no bone it can set");
			const auto found = std::ranges::find(source.m_bones, bone, &s_source_bone::m_name);
			if (found == source.m_bones.end())
				refuse("the bone table names " + shortened(bone) + ", which the model does not have");
			roles[role] = static_cast<uint32_t>(found - source.m_bones.begin());
		}

		std::string missing;
		for (const auto role : needed)
			for (const auto side : sides)
				if (!roles.contains(with(role, side)))
					missing += (missing.empty() ? "" : ", ") + with(role, side);
		if (!missing.empty())
			refuse("these bones were not recognised: " + missing + ". Name them in the bone table");
		for (const auto& [upper, lower] : limbs)
			for (const auto side : sides) {
				const auto a = roles.find(with(upper, side)), b = roles.find(with(lower, side));
				if (a == roles.end() || b == roles.end() || holds(above(source, b->second), a->second))
					continue;
				if (std::ranges::find(needed, upper) != std::end(needed) && std::ranges::find(needed, lower) != std::end(needed))
					refuse(shortened(source.m_bones[b->second].m_name) + " was taken for " + b->first + " but does not hang below " +
						shortened(source.m_bones[a->second].m_name) + " (" + a->first + ")");
				roles.erase(lower == "ball" ? b : a);
			}
		add_trunk(source, roles);
		return roles;
	}

	c_rig_fit::c_rig_fit(const s_model_source& source, const s_game_skeleton& skeleton, double ground) : m_source(source) {
		plant_tree(find_roles(source));
		align(skeleton);
		for (const auto& role : m_roles)
			m_from.push_back(m_align(source.m_bones[role.m_bone].m_bind.m_move));
		set_targets(skeleton);
		share_weights();
		solve(skeleton, ground);
	}

	std::optional<uint32_t> c_rig_fit::role(std::string_view name) const {
		const auto found = std::ranges::find(m_roles, name, &s_role::m_name);
		return found == m_roles.end() ? std::nullopt : std::optional(static_cast<uint32_t>(found - m_roles.begin()));
	}

	// from the pelvis outwards
	void c_rig_fit::plant_tree(const role_map& roles) {
		const auto add = [&](const std::string& name, int32_t parent) {
			const auto found = roles.find(name);
			if (found == roles.end())
				return parent;
			const auto index = static_cast<int32_t>(m_roles.size());
			const auto game = name.starts_with("neck:") ? "neck_01" : name.starts_with("spine:") ? "spine_03" : name;
			m_roles.push_back({ name, game, parent, found->second, {} });
			if (parent >= 0)
				m_roles[static_cast<size_t>(parent)].m_children.push_back(static_cast<uint32_t>(index));
			return index;
		};
		const auto row = [&](const std::string& name, int32_t parent) {
			for (size_t k = 0; roles.contains(name + std::to_string(k)); ++k)
				parent = add(name + std::to_string(k), parent);
			return parent;
		};
		const auto chest = row("spine:", add("pelvis", -1));
		add("head", row("neck:", chest));
		for (const auto side : sides) {
			auto at = chest;
			for (const auto name : { "clavicle", "upperarm", "lowerarm", "hand" })
				at = add(with(name, side), at);
			const auto hand = at;
			at = 0;
			for (const auto name : { "thigh", "calf", "foot", "ball" })
				at = add(with(name, side), at);
			for (const auto finger : fingers) {
				at = hand;
				for (const char* k : { "_01", "_02", "_03" })
					at = add(with(std::string(finger) + k, side), at);
			}
		}

		// every bone belongs to the nearest role above it, or to the pelvis
		const auto& bones = m_source.m_bones;
		std::vector<uint32_t> own(bones.size(), UINT32_MAX);
		for (uint32_t i = 0; i < m_roles.size(); ++i)
			own[m_roles[i].m_bone] = i;
		for (uint32_t i = 0; i < bones.size(); ++i) {
			uint32_t owner = 0;
			for (const auto bone : above(m_source, i))
				if (own[bone] != UINT32_MAX) {
					owner = own[bone];
					break;
				}
			m_owners.push_back(owner);
			m_loose.push_back(!owner && hangs_loose(bones[i].m_name));
		}
	}

	// axes and size: up and left are read off the skeleton, the size from the length of its limbs
	void c_rig_fit::align(const s_game_skeleton& skeleton) {
		const auto joint = [&](const std::string& name) { return m_source.m_bones[m_roles[role(name).value()].m_bone].m_bind.m_move; };
		const auto hips = (joint("thigh_l") + joint("thigh_r")) * .5;
		const auto up = unit(joint("head") - hips);
		auto left = joint("thigh_l") - joint("thigh_r") + joint("upperarm_l") - joint("upperarm_r");
		left = unit(left - up * dot(left, up));
		mat3 rows{ left, cross(left, up), up }; // the game's space is a mirror image of glTF's

		mat3 straight{};
		double agreement = 0;
		for (size_t r = 0; r < 3; ++r) {
			size_t k = 0;
			for (size_t c = 1; c < 3; ++c)
				if (std::abs(rows[r][c]) > std::abs(rows[r][k]))
					k = c;
			straight[r][k] = rows[r][k] < 0 ? -1 : 1;
			agreement += std::abs(rows[r][k]);
		}
		if (std::abs(determinant(straight)) > .5 && agreement > 2.8) // a model that leans keeps leaning
			rows = straight;

		vec3 toes{};
		for (const auto side : sides)
			if (role(with("ball", side)))
				toes = toes + joint(with("ball", side)) - joint(with("foot", side));
		if (dot(toes - up * dot(toes, up), rows[1]) < 0)
			refuse("left and right are swapped in the bone names (the feet point backwards)");

		double own = 0, game = 0;
		const auto measure = [&](const std::string& a, const std::string& b) {
			const auto& there = skeleton.m_joints;
			own += length(joint(a) - joint(b));
			game += length(there[skeleton.at(a)] - there[skeleton.at(b)]);
		};
		for (const auto& [a, b] : std::span(limbs).subspan(1, 4))
			for (const auto side : sides)
				measure(with(a, side), with(b, side));
		measure("pelvis", "head");
		if (!(own > 1e-9) || !std::isfinite(game / own))
			refuse("the skeleton of the model has no size");
		m_scale = game / own;
		for (size_t r = 0; r < 3; ++r)
			m_align.m_linear[r] = rows[r] * m_scale;
		const auto there = (skeleton.m_joints[skeleton.at("thigh_l")] + skeleton.m_joints[skeleton.at("thigh_r")]) * .5;
		m_align.m_move = there - m_align.m_linear * hips;
	}

	// extra or missing bones of spine and neck share the way by length
	void c_rig_fit::set_targets(const s_game_skeleton& skeleton) {
		const auto game = [&](std::string_view name) { return skeleton.m_joints[skeleton.at(name)]; };
		std::vector<uint32_t> trunk{ 0 }, neck;
		m_to.resize(m_roles.size());
		for (uint32_t i = 0; i < m_roles.size(); ++i) {
			const auto& name = m_roles[i].m_name;
			if (name.starts_with("spine:"))
				trunk.push_back(i);
			else if (name.starts_with("neck:"))
				neck.push_back(i);
			else
				m_to[i] = game(name);
		}
		const auto head = role("head").value();
		if (!neck.empty())
			m_to[neck.front()] = game("neck_01");
		trunk.push_back(neck.empty() ? head : neck.front());
		neck.push_back(head);
		const auto spread = [&](const std::vector<uint32_t>& chain, const std::vector<vec3>& line) {
			if (chain.size() < 3)
				return;
			std::vector<double> own{ 0 }, way{ 0 };
			for (size_t i = 1; i < chain.size(); ++i)
				own.push_back(own.back() + length(m_from[chain[i]] - m_from[chain[i - 1]]));
			for (size_t i = 1; i < line.size(); ++i)
				way.push_back(way.back() + length(line[i] - line[i - 1]));
			if (!(own.back() > 1e-9))
				refuse("the spine of the model has no length");
			for (size_t i = 1; i + 1 < chain.size(); ++i)
				m_to[chain[i]] = on_line(line, way, own[i] / own.back() * way.back());
		};
		spread(trunk, { game("pelvis"), game("spine_01"), game("spine_02"), game("spine_03"), game(neck.size() > 1 ? "neck_01" : "head") });
		spread(neck, { game("neck_01"), game("head") });
	}

	void c_rig_fit::share_weights() {
		const auto count = m_roles.size();
		for (const auto& part : m_source.m_parts) {
			auto& points = m_points.emplace_back();
			points.reserve(part.m_positions.size());
			for (const auto& p : part.m_positions)
				points.push_back(m_align(p));
			auto& weights = m_weights.emplace_back(points.size() * count);
			for (size_t i = 0; i < points.size(); ++i) {
				auto* row = weights.data() + i * count;
				for (size_t k = i * part.m_influences; k < (i + 1) * part.m_influences; ++k)
					row[m_owners[part.m_joints[k]]] += part.m_weights[k];
				const double total = std::accumulate(row, row + count, 0.);
				if (total > 0)
					std::for_each(row, row + count, [&](double& w) { w /= total; });
				else
					row[0] = 1; // stays on the pelvis
			}
		}
	}

	std::vector<double> c_rig_fit::loose_weights(size_t index) const {
		const auto& part = m_source.m_parts[index];
		std::vector<double> result(part.m_positions.size());
		for (size_t i = 0; i < result.size(); ++i) {
			double total = 0;
			for (size_t k = i * part.m_influences; k < (i + 1) * part.m_influences; ++k) {
				total += part.m_weights[k];
				if (m_loose[part.m_joints[k]])
					result[i] += part.m_weights[k];
			}
			result[i] /= (std::max)(total, 1e-12);
		}
		return result;
	}

	// of the vertices that a role holds
	std::optional<vec3> c_rig_fit::middle(uint32_t role) const {
		vec3 sum{};
		double total = 0;
		for (size_t part = 0; part < m_points.size(); ++part)
			for (size_t i = 0; i < m_points[part].size(); ++i) {
				const double w = m_weights[part][i * m_roles.size() + role];
				sum = sum + m_points[part][i] * w;
				total += w;
			}
		return total > 0 ? std::optional(sum * (1 / total)) : std::nullopt;
	}

	void c_rig_fit::solve(const s_game_skeleton& skeleton, double ground) {
		m_bends.resize(m_roles.size());
		for (uint32_t i = 1; i < m_roles.size(); ++i) { // the pelvis stays as it is
			const auto& [name, game, parent, bone, children] = m_roles[i];
			const auto base = m_bends[static_cast<size_t>(parent)].m_turn;
			auto& bend = m_bends[i];
			if (name.starts_with("foot")) {
				solve_foot(i, ground);
			} else if (name.starts_with("hand")) {
				solve_hand(i, base, skeleton);
			} else if (children.empty()) {
				bend.m_turn = base;
			} else {
				auto along = children.front();
				for (const auto child : children)
					if (m_roles[child].m_name.starts_with("spine:") || m_roles[child].m_name.starts_with("neck:") || m_roles[child].m_name == "head") {
						along = child;
						break;
					}
				const auto was = m_from[along] - m_from[i], now = m_to[along] - m_to[i];
				if (length(was) < 1e-6)
					refuse("the bones " + name + " and " + m_roles[along].m_name + " of the model lie in one place");
				bend.m_turn = arc(base * was, now) * base;
				bend.m_stretch = stretched(unit(was), length(now) / length(was));
			}
		}
		for (const auto side : sides) { // what the hand is turned about the forearm is spread along the forearm
			const auto low = role(with("lowerarm", side)).value(), hand = role(with("hand", side)).value();
			auto& bend = m_bends[low];
			bend.m_twists = true;
			bend.m_length = length(m_to[hand] - m_to[low]);
			bend.m_axis = unit(m_to[hand] - m_to[low]);
			if (m_roles[hand].m_children.size() < 3)
				continue;
			const auto extra = m_bends[hand].m_turn * transposed(bend.m_turn);
			const vec3 v{ extra[2][1] - extra[1][2], extra[0][2] - extra[2][0], extra[1][0] - extra[0][1] };
			bend.m_twist = 2 * std::atan2(dot(v, bend.m_axis) / 2, 1 + extra[0][0] + extra[1][1] + extra[2][2]);
		}
		for (uint32_t i = 0; i < m_roles.size(); ++i)
			for (const auto child : m_roles[i].m_children)
				m_bends[i].m_offsets.push_back(m_to[child] - moved(i, m_from[child], false));
	}

	void c_rig_fit::solve_hand(uint32_t index, const mat3& base, const s_game_skeleton& skeleton) {
		const auto& hand = m_roles[index];
		auto& turn = m_bends[index].m_turn;
		if (hand.m_children.size() >= 3) {
			std::vector<vec3> from, to;
			for (const auto child : hand.m_children)
				if (!m_roles[child].m_name.starts_with("thumb")) {
					from.push_back(unit(m_from[child] - m_from[index]));
					to.push_back(unit(m_to[child] - m_to[index]));
				}
			turn = best_rotation(from, to);
			return;
		}
		const auto palm = middle(index); // no fingers: where its vertices are
		const auto knuckle = skeleton.m_joints[skeleton.at(with("middle_01", hand.m_name.substr(hand.m_name.size() - 1)))];
		turn = palm ? arc(base * (*palm - m_from[index]), knuckle - m_to[index]) * base : base;
	}

	// soles stay flat: it turns about the vertical only, and grows so that the sole reaches the ground
	void c_rig_fit::solve_foot(uint32_t index, double ground) {
		const auto &from = m_from[index], &to = m_to[index];
		auto& bend = m_bends[index];
		if (!m_roles[index].m_children.empty()) {
			const auto ball = m_roles[index].m_children.front();
			auto was = m_from[ball] - from, now = m_to[ball] - to;
			was[2] = now[2] = 0;
			if (length(was) > 1e-6) {
				bend.m_turn = arc(was, now);
				bend.m_stretch = stretched(unit(was), std::clamp(length(now) / length(was), .7, 1.4));
			}
		}
		double sole = HUGE_VAL;
		for (size_t part = 0; part < m_points.size(); ++part)
			for (size_t i = 0; i < m_points[part].size(); ++i)
				if (m_weights[part][i * m_roles.size() + index] > .5)
					sole = (std::min)(sole, m_points[part][i][2]);
		if (sole != HUGE_VAL)
			bend.m_stretch[2] = bend.m_stretch[2] * std::clamp((to[2] - ground) / (std::max)(from[2] - sole, 1e-3), .4, 2.5);
	}

	// turned and stretched about the joint of one role, then pulled so that the joints of its children get to their places
	vec3 c_rig_fit::moved(uint32_t index, const vec3& point, bool warp) const {
		const auto& bend = m_bends[index];
		auto out = bend.m_turn * (bend.m_stretch * (point - m_from[index]));
		if (warp && bend.m_twists)
			out = turned(bend.m_axis, bend.m_twist * std::clamp(dot(out, bend.m_axis) / bend.m_length, 0., 1.), out);
		out = out + m_to[index];
		const auto& children = m_roles[index].m_children;
		if (!warp || children.empty())
			return out;
		const auto nearness = [&](uint32_t role) {
			const auto d = point - m_from[role];
			return 1 / (dot(d, d) + 1e-6);
		};
		double total = nearness(index);
		for (const auto child : children)
			total += nearness(child);
		for (size_t k = 0; k < children.size(); ++k)
			out = out + bend.m_offsets[k] * (nearness(children[k]) / total);
		return out;
	}

	void c_rig_fit::place(size_t index, size_t first, size_t count, s_placed& out) const {
		const auto& part = m_source.m_parts[index];
		mat3 axes;
		for (size_t r = 0; r < 3; ++r)
			axes[r] = m_align.m_linear[r] * (1 / m_scale);
		std::vector<mat3> along, across; // for tangents and for normals
		for (const auto& bend : m_bends) {
			along.push_back(bend.m_turn * bend.m_stretch);
			across.push_back(transposed(inverse(along.back())));
		}
		for (size_t i = first; i < first + count; ++i) {
			const auto* weights = m_weights[index].data() + i * m_roles.size();
			const auto normal = axes * part.m_normals[i];
			const bool tangents = !part.m_tangents.empty();
			const auto tangent = tangents ? axes * vec3{ part.m_tangents[i][0], part.m_tangents[i][1], part.m_tangents[i][2] } : vec3{};
			vec3 p{}, n{}, t{};
			for (uint32_t k = 0; k < m_roles.size(); ++k) {
				if (!(weights[k] > 0))
					continue;
				p = p + moved(k, m_points[index][i], true) * weights[k];
				n = n + across[k] * normal * weights[k];
				t = t + along[k] * tangent * weights[k];
			}
			n = n * (1 / (std::max)(length(n), 1e-9));
			out.m_positions[i] = p;
			out.m_normals[i] = n;
			if (tangents) {
				t = t - n * dot(t, n);
				t = t * (1 / (std::max)(length(t), 1e-9));
				out.m_tangents[i] = { t[0], t[1], t[2], part.m_tangents[i][3] };
			}
		}
	}
}
