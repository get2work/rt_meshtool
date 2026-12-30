// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/geometry.h"

#include <Windows.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <set>

#include "core/build/guard.h"
#include "core/json.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"
#include "core/sp/fbx.h"

namespace rt_meshtool::sp {
	namespace {
		using kind = s_json::kind;
		using point = std::array<float, 3>;
		using vec3 = std::array<double, 3>;
		using matrix = std::array<double, 16>; // column major, as stored in glTF
		constexpr matrix identity{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
		constexpr size_t most_nodes = 4096, most_shapes = 256, most_vertices = 512 << 10, most_indices = 3 * most_vertices;
		constexpr uint32_t u8 = 5121, u16 = 5123, u32 = 5125, f32 = 5126;

		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		void valid(bool ok, const char* why) {
			if (!ok)
				refuse_data(why, problem_kind::file_damaged);
		}

		void supported(bool ok, const char* why) {
			if (!ok)
				refuse_data(why, problem_kind::not_supported);
		}

		bool given(const s_json& value) { return value.m_kind != kind::nothing; }

		void check_json(const s_json& value) {
			valid(given(value), "null value in GLB metadata");
			supported(value.m_members.size() <= 128, "too many fields in a GLB object");
			for (const auto& [name, field] : value.m_members) {
				valid(&value[name] == &field, "duplicate GLB field");
				supported(name != "uri", "GLB previews need all data in the binary chunk");
				supported(name != "extensions", "glTF extensions are not supported");
				check_json(field);
			}
			for (const auto& item : value.m_list)
				check_json(item);
		}

		const std::vector<s_json>& list(const s_json& value, size_t limit, bool optional = false) {
			valid((optional && !given(value)) || !value.m_list.empty(), "missing or empty GLB array");
			supported(value.m_list.size() <= limit, "GLB array exceeds preview limits");
			return value.m_list;
		}

		size_t number(const s_json& value, size_t limit) {
			const auto n = value.whole();
			valid(n && *n < limit, "missing or out-of-range GLB number");
			return static_cast<size_t>(*n);
		}

		size_t offset(const s_json& value, size_t limit) {
			return given(value) ? number(value, limit) : 0;
		}

		byte_view chunk(c_reader& file, uint32_t type) {
			valid(file.left() >= 8, "missing GLB chunk");
			const auto size = file.read<uint32_t>();
			valid(file.read<uint32_t>() == type && size && size % 4 == 0 && size <= file.left(), "invalid GLB chunk");
			return file.view(size);
		}

		s_json metadata(c_reader& file, byte_view& bin) {
			const auto size = file.left();
			valid(size >= 12 && file.read<uint32_t>() == 0x46546c67, "not a GLB file");
			supported(file.read<uint32_t>() == 2, "only GLB version 2 is supported");
			valid(file.read<uint32_t>() == size, "wrong GLB length");
			const auto text = chunk(file, 0x4e4f534a);
			bin = chunk(file, 0x004e4942);
			supported(!file.left(), "unexpected extra GLB chunks");
			// Bound the number of DOM values too: a short array can contain a million numbers.
			supported(text.size() <= (2 << 20) && std::ranges::count(text, ',') <= 150000, "too much GLB metadata");
			const std::string_view json(reinterpret_cast<const char*>(text.data()), text.size());
			valid(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, json.data(), static_cast<int>(json.size()), nullptr, 0) > 0, "invalid GLB UTF-8");
			auto parsed = parse_json(json);
			valid(parsed && parsed->m_kind == kind::object, "invalid GLB JSON");
			const auto& root = *parsed;
			check_json(root);
			const auto& asset = root["asset"];
			supported(asset["version"].m_text == "2.0" && (!given(asset["minVersion"]) || asset["minVersion"].m_text == "2.0"), "expected glTF 2.0");
			supported(!given(root["extensionsRequired"]) && !given(root["extensionsUsed"]), "glTF extensions are not supported");
			supported(!given(root["animations"]), "animated GLB files are not supported");
			const auto length = number(list(root["buffers"], 1).front()["byteLength"], bin.size() + 1);
			valid(length && bin.size() - length <= 3 && std::ranges::all_of(bin.subspan(length), [](uint8_t b) { return !b; }), "invalid GLB binary length or padding");
			bin = bin.first(length);
			return std::move(*parsed);
		}

		struct s_view {
			byte_view m_data;
			size_t m_offset, m_stride, m_target;
		};

		std::vector<s_view> read_views(const s_json& root, byte_view bin) {
			std::vector<s_view> views;
			for (const auto& view : list(root["bufferViews"], 4096)) {
				number(view["buffer"], 1);
				const auto start = offset(view["byteOffset"], bin.size()), length = number(view["byteLength"], bin.size() - start + 1);
				const auto stride = offset(view["byteStride"], 253), target = offset(view["target"], 34964);
				valid(length && (!given(view["byteStride"]) || (stride && stride % 4 == 0)), "invalid GLB buffer view");
				valid(!given(view["target"]) || target == 34962 || target == 34963, "invalid GLB buffer target");
				views.push_back({ bin.subspan(start, length), start, stride, target });
			}
			return views;
		}

		struct s_accessor {
			byte_view m_data;
			size_t m_count, m_stride, m_width, m_type, m_bytes;
			bool m_normalized, m_vertex, m_index, m_matrix;

			uint32_t integer(size_t i, size_t c = 0) const {
				uint32_t value = 0;
				std::memcpy(&value, m_data.data() + i * m_stride + c * m_bytes, m_bytes);
				return value;
			}

			double scalar(size_t i, size_t c) const {
				const auto bits = integer(i, c);
				if (m_type != f32)
					return bits / (m_type == u8 ? 255. : 65535.);
				const float value = std::bit_cast<float>(bits);
				valid(std::isfinite(value), "non-finite GLB attribute");
				return value;
			}

			bool fraction() const { return m_type == f32 || m_normalized; }
		};

		std::vector<s_accessor> read_accessors(const s_json& root, byte_view bin) {
			const auto views = read_views(root, bin);
			std::vector<s_accessor> result;
			for (const auto& item : list(root["accessors"], 4096)) {
				supported(!given(item["sparse"]), "sparse GLB accessors are not supported");
				const auto& view = views[number(item["bufferView"], views.size())];
				const auto start = offset(item["byteOffset"], view.m_data.size());
				const auto count = number(item["count"], most_indices + 1), type = number(item["componentType"], 65536);
				const auto& name = item["type"].m_text;
				const size_t width = name == "SCALAR" ? 1 : name == "VEC2" ? 2 : name == "VEC3" ? 3 : name == "VEC4" ? 4 : name == "MAT4" ? 16 : 0;
				supported(width && (type == u8 || type == u16 || type == u32 || type == f32), "unsupported GLB accessor format");
				const auto &low = item["min"], &high = item["max"];
				for (const auto* bound : { &low, &high }) {
					if (!given(*bound))
						continue;
					valid(bound->m_list.size() == width, "wrong GLB accessor bound size");
					for (const auto& value : bound->m_list)
						valid(value.m_kind == kind::number && std::isfinite(value.m_number), "invalid GLB accessor bound");
				}
				if (given(low) && given(high))
					for (size_t k = 0; k < width; ++k)
						valid(low.m_list[k].m_number <= high.m_list[k].m_number, "inverted GLB accessor bounds");
				const auto& normalized = item["normalized"];
				valid(!given(normalized) || (normalized.m_kind == kind::boolean && (!normalized.m_boolean || type == u8 || type == u16)), "invalid normalized GLB accessor");
				const size_t bytes = type == u8 ? 1 : type == u16 ? 2 : 4, element = width * bytes;
				const size_t stride = view.m_stride ? view.m_stride : element, left = view.m_data.size() - start;
				valid(count && start % bytes == 0 && view.m_offset % bytes == 0 && stride >= element && element <= left &&
					count - 1 <= (left - element) / stride, "unaligned or truncated GLB accessor");
				const bool vertex = view.m_target != 34963 && start % 4 == 0 && stride % 4 == 0 && (view.m_offset + start) % 4 == 0;
				result.push_back({ view.m_data.subspan(start), count, stride, width, type, bytes, normalized.m_boolean, vertex,
					!view.m_stride && view.m_target != 34962, !view.m_stride && !view.m_target });
			}
			return result;
		}

		double dot(const vec3& a, const vec3& b) {
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		}

		vec3 cross(const vec3& a, const vec3& b) {
			return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
		}

		point unit(const vec3& v) {
			const auto length = std::sqrt(dot(v, v));
			valid(length > 0 && std::isfinite(length), "invalid GLB normal");
			return { static_cast<float>(v[0] / length), static_cast<float>(v[1] / length), static_cast<float>(v[2] / length) };
		}

		vec3 column(const matrix& m, size_t i) {
			return { m[i * 4], m[i * 4 + 1], m[i * 4 + 2] };
		}

		double determinant(const matrix& m) {
			return dot(column(m, 0), cross(column(m, 1), column(m, 2)));
		}

		void check_matrix(const matrix& m) {
			valid(m[3] == 0 && m[7] == 0 && m[11] == 0 && m[15] == 1 &&
				std::ranges::all_of(m, [](double x) { return std::abs(x) <= 1e9; }) && std::abs(determinant(m)) > 1e-18,
				"invalid or singular GLB transform");
		}

		matrix product(const matrix& left, const matrix& right) {
			matrix result{};
			for (size_t i = 0; i < 16; ++i)
				for (size_t k = 0; k < 4; ++k)
					result[i] += left[k * 4 + i % 4] * right[i / 4 * 4 + k];
			check_matrix(result);
			return result;
		}

		template<size_t count>
		std::array<double, count> components(const s_json& field, std::array<double, count> fallback) {
			if (!given(field))
				return fallback;
			valid(field.m_list.size() == count, "wrong GLB transform size");
			for (size_t i = 0; i < count; ++i) {
				const auto& value = field.m_list[i];
				valid(value.m_kind == kind::number && std::abs(value.m_number) <= 1e9, "invalid GLB transform component");
				fallback[i] = value.m_number;
			}
			return fallback;
		}

		matrix local_matrix(const s_json& node) {
			if (given(node["matrix"])) {
				valid(!given(node["translation"]) && !given(node["rotation"]) && !given(node["scale"]), "both matrix and TRS on GLB node");
				const auto m = components(node["matrix"], identity);
				check_matrix(m);
				for (size_t i = 0; i < 3; ++i) {
					const auto a = column(m, i), b = column(m, (i + 1) % 3);
					valid(std::abs(dot(a, b)) <= 1e-5 * std::sqrt(dot(a, a) * dot(b, b)), "sheared GLB node matrix");
				}
				return m;
			}
			const auto t = components<3>(node["translation"], {}), s = components<3>(node["scale"], { 1, 1, 1 });
			const auto [x, y, z, w] = components<4>(node["rotation"], { 0, 0, 0, 1 });
			const double norm = x*x + y*y + z*z + w*w;
			valid(std::abs(norm - 1) < 1e-4, "invalid GLB rotation quaternion");
			const double k = 2 / norm;
			matrix m{
				1 - k*(y*y + z*z), k*(x*y + w*z), k*(x*z - w*y), 0,
				k*(x*y - w*z), 1 - k*(x*x + z*z), k*(y*z + w*x), 0,
				k*(x*z + w*y), k*(y*z - w*x), 1 - k*(x*x + y*y), 0,
				t[0], t[1], t[2], 1
			};
			for (size_t i = 0; i < 12; ++i)
				m[i] *= s[i / 4];
			return m;
		}

		struct s_node {
			matrix m_world{};
			size_t m_parent = most_nodes, m_root = most_nodes;
			bool m_visible = false;
		};

		std::vector<s_node> read_nodes(const s_json& root) {
			const auto& nodes = list(root["nodes"], most_nodes, true);
			std::vector<s_node> result(nodes.size());
			for (size_t i = 0; i < nodes.size(); ++i) {
				valid(nodes[i].m_kind == kind::object, "invalid GLB node");
				supported(!given(nodes[i]["weights"]), "GLB morph weights are not supported");
				for (const auto& child : list(nodes[i]["children"], nodes.size(), true)) {
					auto& node = result[number(child, nodes.size())];
					valid(node.m_parent == most_nodes, "repeated GLB child");
					node.m_parent = i;
				}
			}

			const auto& scenes = list(root["scenes"], 256, true);
			const auto active = offset(root["scene"], scenes.size());
			for (size_t i = 0; i < scenes.size(); ++i) {
				std::set<size_t> roots;
				for (const auto& index : list(scenes[i]["nodes"], nodes.size())) {
					const auto n = number(index, nodes.size());
					valid(result[n].m_parent == most_nodes && roots.insert(n).second, "invalid GLB scene root");
					if (i == active)
						result[n].m_visible = true;
				}
			}

			// Every node has at most one parent. Any component not reached from a root has a cycle.
			std::vector<size_t> order;
			for (size_t i = 0; i < nodes.size(); ++i)
				if (result[i].m_parent == most_nodes)
					order.push_back(i);
			for (size_t i = 0; i < order.size(); ++i) {
				const auto n = order[i];
				auto& node = result[n];
				const bool top = node.m_parent == most_nodes;
				node.m_root = top ? n : result[node.m_parent].m_root;
				node.m_visible = scenes.empty() || result[node.m_root].m_visible;
				node.m_world = product(top ? identity : result[node.m_parent].m_world, local_matrix(nodes[n]));
				for (const auto& child : nodes[n]["children"].m_list)
					order.push_back(number(child, nodes.size()));
			}
			valid(order.size() == nodes.size(), "cycle in GLB nodes");
			return result;
		}

		struct s_skin {
			std::vector<matrix> m_joints;
			bool m_visible = false;
		};

		std::vector<s_skin> read_skins(const s_json& root, std::span<const s_node> nodes, std::span<const s_accessor> accessors) {
			std::vector<s_skin> skins;
			size_t remaining = 8192;
			for (const auto& skin : list(root["skins"], 256, true)) {
				const auto& joints = list(skin["joints"], (std::min)(remaining, size_t{ 1024 }));
				remaining -= joints.size();
				const auto& index = skin["inverseBindMatrices"];
				const auto* bind = given(index) ? &accessors[number(index, accessors.size())] : nullptr;
				valid(!bind || (bind->m_matrix && bind->m_type == f32 && bind->m_width == 16 && bind->m_count == joints.size()), "invalid GLB inverse bind accessor");
				const auto first = number(joints.front(), nodes.size());
				const auto ancestor = given(skin["skeleton"]) ? number(skin["skeleton"], nodes.size()) : nodes[first].m_root;
				auto& out = skins.emplace_back();
				out.m_visible = nodes[first].m_visible;
				std::set<size_t> used;
				for (size_t i = 0; i < joints.size(); ++i) {
					const auto n = number(joints[i], nodes.size());
					valid(used.insert(n).second, "repeated GLB joint");
					auto at = n;
					while (at != most_nodes && at != ancestor)
						at = nodes[at].m_parent;
					valid(at == ancestor, "GLB joint outside the skeleton");
					matrix inverse = identity;
					if (bind) {
						for (size_t k = 0; k < 16; ++k)
							inverse[k] = bind->scalar(i, k);
						check_matrix(inverse);
					}
					out.m_joints.push_back(product(nodes[n].m_world, inverse));
				}
			}
			return skins;
		}

		matrix blended(const s_skin& skin, const s_accessor& joints, const s_accessor& weights, size_t i) {
			matrix m{};
			double sum = 0;
			for (size_t c = 0; c < 4; ++c) {
				const auto j = joints.integer(i, c);
				const double w = weights.scalar(i, c);
				valid(j < skin.m_joints.size() && w >= 0 && w <= 1, "invalid GLB joint or weight");
				if (!w)
					continue;
				for (size_t k = 0; k < c; ++k)
					valid(j != joints.integer(i, k) || !weights.scalar(i, k), "repeated GLB influence");
				for (size_t k = 0; k < 16; ++k)
					m[k] += w * skin.m_joints[j][k];
				sum += w;
			}
			valid(std::abs(sum - 1) < (weights.m_type == f32 ? 1e-4 : 1e-8), "GLB weights must sum to one");
			for (auto& x : m)
				x /= sum;
			check_matrix(m);
			return m;
		}

		point position(const s_accessor& positions, size_t i, const matrix& m) {
			const auto x = positions.scalar(i, 0), y = positions.scalar(i, 1), z = positions.scalar(i, 2);
			point p;
			for (size_t k = 0; k < 3; ++k) {
				const double v = x * m[k] + y * m[k + 4] + z * m[k + 8] + m[k + 12];
				valid(std::abs(v) <= 10000, "GLB position outside preview limits");
				p[k] = static_cast<float>(v);
			}
			return p;
		}

		point normal(const s_accessor& normals, size_t i, const matrix& m) {
			const vec3 n{ normals.scalar(i, 0), normals.scalar(i, 1), normals.scalar(i, 2) };
			valid(std::abs(dot(n, n) - 1) < .002, "invalid GLB vertex normal");
			// Inverse transpose, including reflections. Normalization cancels the determinant's magnitude.
			const auto x = column(m, 0), y = column(m, 1), z = column(m, 2);
			const auto a = cross(y, z), b = cross(z, x), c = cross(x, y);
			const double sign = dot(x, a) < 0 ? -1. : 1.;
			vec3 v;
			for (size_t k = 0; k < 3; ++k)
				v[k] = sign * (n[0] * a[k] + n[1] * b[k] + n[2] * c[k]);
			return unit(v);
		}

		struct s_channels {
			const s_accessor *m_positions, *m_normals = nullptr, *m_uv = nullptr, *m_joints = nullptr, *m_weights = nullptr;
		};

		s_channels channels(const s_json& attributes, std::span<const s_accessor> accessors, bool skinned, std::stop_token cancel) {
			s_channels out{ &accessors[number(attributes["POSITION"], accessors.size())] };
			const auto count = out.m_positions->m_count;
			for (const auto& [name, index] : attributes.m_members) {
				const auto& a = accessors[number(index, accessors.size())];
				valid(a.m_vertex && a.m_count == count, "misaligned or mismatched GLB attributes");
				if (name == "POSITION" || name == "NORMAL") {
					valid(a.m_type == f32 && a.m_width == 3, "GLB positions and normals must be float VEC3");
					if (name == "NORMAL")
						out.m_normals = &a;
				} else if (name == "JOINTS_0") {
					valid(!a.m_normalized && (a.m_type == u8 || a.m_type == u16) && a.m_width == 4, "invalid GLB joints accessor");
					out.m_joints = &a;
				} else if (name == "WEIGHTS_0") {
					valid(a.fraction() && a.m_width == 4, "invalid GLB weights accessor");
					out.m_weights = &a;
				} else if (name == "TEXCOORD_0") {
					valid(a.fraction() && a.m_width == 2, "invalid GLB texture coordinates");
					out.m_uv = &a;
				} else {
					// Common extra channels, checked but not used for the grey preview.
					if (name == "TANGENT")
						valid(a.m_type == f32 && a.m_width == 4, "invalid GLB tangent");
					else if (name == "COLOR_0")
						valid(a.fraction() && (a.m_width == 3 || a.m_width == 4), "invalid GLB color");
					else if (name == "TEXCOORD_1")
						valid(given(attributes["TEXCOORD_0"]) && a.fraction() && a.m_width == 2, "invalid second GLB UV set");
					else
						refuse_data("unsupported GLB attribute or more than four influences", problem_kind::not_supported);
					for (size_t i = 0; i < count; ++i) {
						if (i % 4096 == 0)
							check_stop(cancel);
						if (name == "TANGENT") {
							const vec3 t{ a.scalar(i, 0), a.scalar(i, 1), a.scalar(i, 2) };
							valid(std::abs(dot(t, t) - 1) < .002 && std::abs(a.scalar(i, 3)) == 1, "invalid GLB tangent value");
						} else {
							for (size_t c = 0; c < a.m_width; ++c) {
								const auto v = a.scalar(i, c);
								if (name == "COLOR_0")
									valid(v >= 0 && v <= 1, "invalid GLB color value");
							}
						}
					}
				}
			}
			valid(skinned == (out.m_joints != nullptr) && skinned == (out.m_weights != nullptr), "GLB skin and influences do not match");
			return out;
		}

		void finish_faces(s_figure_shape& shape, bool reflected, std::stop_token cancel) {
			auto& indices = shape.m_pieces.front().m_indices;
			// Without NORMAL, glTF calls for flat shading even across a shared edge.
			const bool flat = shape.m_normals.empty();
			s_figure_shape faces;
			if (flat) {
				faces.m_positions.reserve(indices.size());
				faces.m_normals.reserve(indices.size());
				if (!shape.m_uvs.empty())
					faces.m_uvs.reserve(indices.size());
			}
			bool drawable = false;
			for (size_t i = 0; i < indices.size(); i += 3) {
				if (i % 3072 == 0)
					check_stop(cancel);
				if (reflected)
					std::swap(indices[i + 1], indices[i + 2]);
				const auto &a = shape.m_positions[indices[i]], &b = shape.m_positions[indices[i + 1]], &c = shape.m_positions[indices[i + 2]];
				vec3 ab, ac;
				for (size_t k = 0; k < 3; ++k) {
					ab[k] = b[k] - a[k];
					ac[k] = c[k] - a[k];
				}
				const auto n = cross(ab, ac);
				if (dot(n, n) > 0)
					drawable = true;
				if (flat) {
					const auto face = dot(n, n) > 0 ? unit(n) : point{ 0, 0, 1 };
					for (size_t k = i; k < i + 3; ++k) {
						faces.m_positions.push_back(shape.m_positions[indices[k]]);
						faces.m_normals.push_back(face);
						if (!shape.m_uvs.empty())
							faces.m_uvs.push_back(shape.m_uvs[indices[k]]);
						indices[k] = static_cast<uint32_t>(k);
					}
				}
			}
			valid(drawable, "GLB primitive has no drawable triangles");
			if (flat) {
				faces.m_pieces = std::move(shape.m_pieces);
				shape = std::move(faces);
			}
		}

		struct s_budget {
			size_t m_vertices = most_vertices, m_indices = most_indices;
		};

		s_figure_shape primitive(const s_json& item, std::span<const s_accessor> accessors, const matrix& world,
			const s_skin* skin, s_budget& budget, std::stop_token cancel) {
			check_stop(cancel);
			supported(!given(item["mode"]) || item["mode"].whole() == 4, "only GLB triangle lists are supported");
			supported(!given(item["targets"]), "GLB morph targets are not supported");
			const auto& attrs = item["attributes"];
			const auto vertices = accessors[number(attrs["POSITION"], accessors.size())].m_count;
			const auto* index = given(item["indices"]) ? &accessors[number(item["indices"], accessors.size())] : nullptr;
			valid(!index || (index->m_index && index->m_width == 1 && index->m_type != f32 && !index->m_normalized), "invalid GLB index format");
			const size_t count = index ? index->m_count : vertices;
			valid(count % 3 == 0, "incomplete GLB triangle");
			const auto required = given(attrs["NORMAL"]) ? vertices : (std::max)(vertices, count);
			supported(required <= budget.m_vertices && count <= budget.m_indices, "too many GLB vertices or triangles");
			budget.m_vertices -= required;
			budget.m_indices -= count;

			const auto a = channels(attrs, accessors, skin != nullptr, cancel);
			s_figure_shape shape;
			auto& indices = shape.m_pieces.emplace_back().m_indices;
			indices.reserve(count);
			for (size_t i = 0; i < count; ++i) {
				if (i % 4096 == 0)
					check_stop(cancel);
				const auto n = index ? index->integer(i) : static_cast<uint32_t>(i);
				valid(n < vertices && (!index || ((index->m_type != u8 || n != 255) && (index->m_type != u16 || n != 65535))), "invalid GLB vertex index");
				indices.push_back(n);
			}

			shape.m_positions.reserve(vertices);
			if (a.m_normals)
				shape.m_normals.reserve(vertices);
			if (a.m_uv)
				shape.m_uvs.reserve(vertices);
			bool reflected = false;
			for (size_t i = 0; i < vertices; ++i) {
				if (i % 1024 == 0)
					check_stop(cancel);
				// For a skin the joint matrices are already in world space. Do not apply the mesh transform again.
				const auto m = skin ? blended(*skin, *a.m_joints, *a.m_weights, i) : world;
				const bool negative = determinant(m) < 0;
				supported(!i || reflected == negative, "GLB skin changes handedness within a primitive");
				reflected = negative;
				shape.m_positions.push_back(position(*a.m_positions, i, m));
				if (a.m_normals)
					shape.m_normals.push_back(normal(*a.m_normals, i, m));
				if (a.m_uv) {
					const double u = a.m_uv->scalar(i, 0), v = a.m_uv->scalar(i, 1);
					valid(std::abs(u) <= 65536 && std::abs(v) <= 65536, "GLB texture coordinates outside preview limits");
					shape.m_uvs.push_back({ static_cast<float>(u), static_cast<float>(v) });
				}
			}
			finish_faces(shape, reflected, cancel);
			return shape;
		}

		std::string name_key(std::string_view name) {
			if (trimmed(name) != name || std::ranges::any_of(name, [](unsigned char c) { return c < 32 || c == 127; }))
				return {};
			auto key = lower_case(name);
			if (key == "none")
				return {};
			return key;
		}

		s_rig named_rig(const s_json& root, std::span<const s_node> nodes, size_t skin) {
			const auto& joints = root["skins"].m_list[skin]["joints"].m_list;
			const auto& source = root["nodes"].m_list;
			std::vector<int32_t> indices(nodes.size(), -1);
			std::set<std::string> names;
			s_rig result;
			result.m_bones.reserve(joints.size());
			for (const auto& joint : joints) {
				const auto n = number(joint, nodes.size());
				const auto& name = source[n]["name"].m_text;
				auto key = name_key(name);
				if (key.empty() || !names.insert(std::move(key)).second)
					return {};
				indices[n] = static_cast<int32_t>(result.m_bones.size());
				result.m_bones.push_back({ name });
			}
			// Joints may precede their parents and have non-joint nodes between them.
			bool rooted = false;
			for (size_t i = 0; i < joints.size(); ++i) {
				auto parent = nodes[number(joints[i], nodes.size())].m_parent;
				while (parent != most_nodes && indices[parent] < 0)
					parent = nodes[parent].m_parent;
				if (parent != most_nodes)
					result.m_bones[i].m_parent = indices[parent];
				else if (rooted)
					return {};
				else
					rooted = true;
			}
			return result;
		}

		std::vector<s_figure_shape> read_glb(byte_view data, std::stop_token cancel, s_rig* rig) {
			c_reader file(data);
			byte_view bin;
			const auto root = metadata(file, bin);
			check_stop(cancel);
			const auto accessors = read_accessors(root, bin);
			const auto nodes = read_nodes(root);
			const auto skins = read_skins(root, nodes, accessors);
			const auto& meshes = list(root["meshes"], most_shapes);
			std::vector<s_figure_shape> shapes;
			std::set<size_t> referenced;
			std::vector<std::string> slots;
			s_budget budget;
			const auto add = [&](const s_json& mesh, const matrix& world, const s_skin* skin) {
				supported(!given(mesh["weights"]), "GLB morph weights are not supported");
				for (const auto& part : list(mesh["primitives"], most_shapes - shapes.size())) {
					if (given(part["material"])) {
						const auto& materials = root["materials"].m_list;
						const auto index = number(part["material"], materials.size());
						if (rig) {
							const auto& name = materials[index]["name"].m_text;
							// One material can be instanced by every primitive.
							if (name.size() <= 1024 && !name_key(name).empty())
								slots.push_back(name);
						}
					}
					shapes.push_back(primitive(part, accessors, world, skin, budget, cancel));
				}
			};
			if (nodes.empty())
				for (const auto& mesh : meshes)
					add(mesh, identity, nullptr);
			for (size_t i = 0; i < nodes.size(); ++i) {
				const auto& node = root["nodes"].m_list[i];
				if (!given(node["mesh"])) {
					valid(!given(node["skin"]), "GLB skin without a mesh");
					continue;
				}
				const auto& mesh = meshes[number(node["mesh"], meshes.size())];
				const auto skin = given(node["skin"]) ? number(node["skin"], skins.size()) : skins.size();
				if (nodes[i].m_visible) {
					valid(skin == skins.size() || skins[skin].m_visible, "GLB skin outside the selected scene");
					if (rig && skin != skins.size())
						referenced.insert(skin);
					add(mesh, nodes[i].m_world, skin == skins.size() ? nullptr : &skins[skin]);
				}
			}
			check_stop(cancel);
			valid(!shapes.empty(), "no GLB mesh in the selected scene");
			if (rig && referenced.size() == 1) {
				auto result = named_rig(root, nodes, *referenced.begin());
				if (!result.m_bones.empty() && slots.size() == shapes.size())
					result.m_slots = std::move(slots);
				check_stop(cancel);
				*rig = std::move(result);
			}
			return shapes;
		}

		byte_buffer glb_bytes(const std::filesystem::path& path, std::stop_token cancel) {
			const auto drive_name = path.root_name().native();
			supported((drive_name.empty() || (drive_name.size() == 2 && drive_name[1] == L':' && path.is_absolute())) &&
				path.native().find(L'\0') == std::wstring::npos && path.relative_path().native().find(L':') == std::wstring::npos,
				"expected a local GLB file");
			std::error_code error;
			const auto absolute = std::filesystem::absolute(path, error).lexically_normal();
			const auto root = absolute.root_path();
			supported(!error && root.native().size() == 3 && root.native()[1] == L':', "expected a local GLB path");
			const auto drive = GetDriveTypeW(root.c_str());
			supported(drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK, "GLB must be on a local drive");

			// Keep each parent open without delete sharing until its child has been opened and checked.
			using handle = std::unique_ptr<void, decltype(&CloseHandle)>;
			std::vector<handle> files;
			auto at = root;
			BY_HANDLE_FILE_INFORMATION info{};
			for (const auto& part : absolute.relative_path()) {
				check_stop(cancel);
				supported(files.size() < 128, "GLB path is too deep");
				at /= part;
				const bool parent = at != absolute;
				const HANDLE opened = CreateFileW(at.c_str(), parent ? FILE_READ_ATTRIBUTES : GENERIC_READ,
					parent ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
					FILE_FLAG_OPEN_REPARSE_POINT | (parent ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN), nullptr);
				if (opened == INVALID_HANDLE_VALUE) {
					const DWORD code = GetLastError();
					refuse_data("cannot open GLB path", code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? problem_kind::file_missing : problem_kind::no_access);
				}
				handle file(opened, &CloseHandle);
				supported(GetFileType(opened) == FILE_TYPE_DISK && GetFileInformationByHandle(opened, &info) &&
					!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == parent,
					"expected a regular GLB file without links");
				files.push_back(std::move(file));
			}
			supported(!files.empty() && !info.nFileSizeHigh && info.nFileSizeLow <= (64u << 20), "GLB exceeds the 64 MB preview limit");
			byte_buffer bytes(info.nFileSizeLow);
			for (size_t pos = 0; pos < bytes.size();) {
				check_stop(cancel);
				const auto count = static_cast<DWORD>((std::min)(size_t{ 1 } << 20, bytes.size() - pos));
				DWORD done = 0;
				valid(ReadFile(files.back().get(), bytes.data() + pos, count, &done, nullptr) && done == count, "cannot read GLB file");
				pos += count;
			}
			return bytes;
		}
	}

	std::vector<s_figure_shape> read_geometry(const std::filesystem::path& path, std::stop_token cancel, s_rig* rig) {
		if (rig)
			*rig = {};
		check_stop(cancel);
		const auto extension = lower_case(mod_files::shown(path.extension()));
		if (extension == ".fbx")
			return read_fbx(path, cancel, rig);
		supported(extension == ".glb", "expected a GLB or FBX model");
		const auto bytes = glb_bytes(path, cancel);
		check_stop(cancel);
		return read_glb(bytes, cancel, rig);
	}
}
