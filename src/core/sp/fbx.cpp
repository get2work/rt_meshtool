// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/fbx.h"

#include <Windows.h>
#include <charconv>
#include <cmath>
#include <map>
#include <miniz.h>
#include <optional>
#include <set>
#include <string_view>

#include "core/build/guard.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"

namespace fs = std::filesystem;

namespace rt_meshtool::sp {
	namespace {
		using namespace std::string_view_literals;
		constexpr auto signature = "Kaydara FBX Binary  \0\x1a\0"sv;
		using point = std::array<float, 3>;

		void check(bool ok, const char* reason = "invalid FBX mesh data") {
			if (!ok)
				refuse_data(reason, problem_kind::file_damaged);
		}

		void supported(bool ok, const char* reason) {
			if (!ok)
				refuse_data(reason, problem_kind::not_supported);
		}

		void checkpoint(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		struct s_mesh {
			std::vector<point> m_positions;
			std::vector<int32_t> m_corners;
		};

		enum class kind { other, mesh, skin, cluster, limb, group };

		struct s_object {
			kind m_kind = kind::other;
			std::string_view m_name;
			int64_t m_parent = -1;
			std::vector<int64_t> m_children;
			bool m_bound = false;
		};

		struct s_bindings {
			std::map<int64_t, s_object> m_objects;
			std::vector<std::pair<int64_t, int64_t>> m_links;
			size_t m_records = 65536, m_limbs = 0;
			bool m_skin = false, m_objects_seen = false, m_connections_seen = false;

			void section(bool objects, bool empty) {
				auto& seen = objects ? m_objects_seen : m_connections_seen;
				check(empty && !seen);
				seen = true;
			}

			void object(int64_t id, std::string_view node, std::string_view name = {}, std::string_view type = {}) {
				check(id > 0 && m_objects.size() < 32768);
				auto [it, added] = m_objects.try_emplace(id);
				check(added);
				auto& obj = it->second;
				if (node == "Geometry" && type == "Mesh")
					obj.m_kind = kind::mesh;
				else if (node == "Deformer" && type == "Skin") {
					check(!m_skin);
					m_skin = true;
					obj.m_kind = kind::skin;
				} else if (node == "Deformer" && type == "Cluster")
					obj.m_kind = kind::cluster;
				else if (node == "Model" && (type == "Null" || type == "Root"))
					obj.m_kind = kind::group;
				else if (node == "Model" && type == "LimbNode") {
					check(++m_limbs <= 4096);
					if (name.ends_with("\0\1Model"sv))
						name.remove_suffix(7);
					else if (name.starts_with("Model::"))
						name.remove_prefix(7);
					check(!name.empty() && name.size() <= 256 && trimmed(name) == name);
					for (const unsigned char c : name)
						check(c >= 32 && c != 127);
					check(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0) > 0);
					obj.m_kind = kind::limb;
					obj.m_name = name;
				}
			}

			// A limb's OO link to its cluster is separate from the link to its model parent.
			void connect(int64_t child, int64_t parent) {
				check(m_objects.contains(child) && (!parent || m_objects.contains(parent)) && child != parent);
				auto& from = m_objects.at(child);
				const auto to = parent ? m_objects.at(parent).m_kind : kind::group;
				if (to == kind::cluster) {
					check(from.m_kind == kind::limb && !from.m_bound);
					from.m_bound = true;
				} else if (from.m_kind == kind::limb || from.m_kind == kind::cluster || from.m_kind == kind::skin) {
					check(from.m_parent == -1);
					from.m_parent = parent;
					if (from.m_kind == kind::limb && to == kind::group)
						return;
					check((from.m_kind == kind::limb && to == kind::limb) ||
						(from.m_kind == kind::cluster && to == kind::skin) ||
						(from.m_kind == kind::skin && to == kind::mesh));
				} else {
					check(to != kind::skin);
					if (from.m_kind == kind::group) {
						check(from.m_parent == -1);
						from.m_parent = parent;
					}
					return;
				}
				m_objects.at(parent).m_children.push_back(child);
			}

			s_rig resolve(std::stop_token cancel) {
				if (!m_skin || !m_limbs)
					return {};
				for (const auto& [child, parent] : m_links) {
					checkpoint(cancel);
					connect(child, parent);
				}
				std::vector<int64_t> order;
				for (const auto& [id, obj] : m_objects) {
					checkpoint(cancel);
					if (obj.m_kind == kind::mesh || obj.m_kind == kind::cluster)
						check(obj.m_children.size() == 1);
					if (obj.m_kind == kind::skin || obj.m_kind == kind::cluster)
						check(obj.m_parent > 0);
					if (obj.m_kind == kind::skin)
						check(!obj.m_children.empty());
					if (obj.m_kind == kind::limb) {
						check(obj.m_bound || !obj.m_children.empty());
						if (obj.m_parent <= 0 || m_objects.at(obj.m_parent).m_kind == kind::group)
							order.push_back(id);
					}
				}
				check(order.size() == 1);
				size_t depth = 0;
				for (auto id = m_objects.at(order.front()).m_parent; id > 0; id = m_objects.at(id).m_parent)
					check(++depth <= 64 && m_objects.at(id).m_kind == kind::group);
				s_rig result;
				result.m_bones.reserve(m_limbs);
				result.m_bones.push_back({ std::string(m_objects.at(order.front()).m_name), -1 });
				std::set<std::string> names;
				for (size_t i = 0; i < order.size(); ++i) {
					checkpoint(cancel);
					const auto& bone = m_objects.at(order[i]);
					auto key = lower_case(bone.m_name);
					check(key != "none" && names.insert(std::move(key)).second);
					for (const auto child : bone.m_children) {
						order.push_back(child);
						result.m_bones.push_back({ std::string(m_objects.at(child).m_name), static_cast<int32_t>(i) });
					}
				}
				check(order.size() == m_limbs); // no disconnected cycles
				return result;
			}
		};

		struct s_scene {
			std::stop_token m_cancel;
			std::optional<s_bindings> m_bindings;
			std::vector<s_mesh> m_meshes;
			// same aggregate limits as saved previews, including triangles added by splitting polygons
			size_t m_vertices = 512 << 10, m_corners = 3 * (512 << 10), m_indices = 3 * (512 << 10);
			size_t m_nodes = 1 << 20;
			double m_metres = .01;
			std::array<size_t, 3> m_axes{ 0, 1, 2 };
			std::array<int, 3> m_signs{ 1, 1, -1 };

			// Unsupported metadata must not invalidate a static preview.
			template <typename fn>
			void metadata(fn read) {
				if (!m_bindings)
					return;
				try {
					read(*m_bindings);
				} catch (const c_data_error&) {
					m_bindings.reset();
				}
			}

			void node(bool connection) {
				checkpoint(m_cancel);
				if (connection) {
					check(m_bindings && m_bindings->m_records != 0);
					--m_bindings->m_records;
					return;
				}
				supported(m_nodes != 0, "too many FBX nodes");
				--m_nodes;
			}

			void mesh() {
				supported(m_meshes.size() < 256, "too many FBX meshes");
				m_meshes.emplace_back();
			}

			void allocate(bool vertices, size_t count) {
				auto& mesh = m_meshes.back();
				if (vertices) {
					check(mesh.m_positions.empty() && count >= 9 && count % 3 == 0);
					supported(count / 3 <= m_vertices, "too many FBX vertices");
					m_vertices -= count / 3;
					mesh.m_positions.resize(count / 3);
				} else {
					check(mesh.m_corners.empty() && count >= 3);
					supported(count <= m_corners, "too many FBX polygon indices");
					m_corners -= count;
					mesh.m_corners.resize(count);
				}
			}

			void coordinate(size_t i, double value) {
				check(std::isfinite(value) && std::abs(value) <= 1e12, "invalid FBX coordinate");
				m_meshes.back().m_positions[i / 3][i % 3] = static_cast<float>(value);
			}

			void setting(std::string_view name, double value) {
				if (name == "UnitScaleFactor") {
					check(value > 0 && value <= 1e8, "invalid FBX units");
					m_metres = value / 100.;
				}
				constexpr std::string_view axes[]{ "CoordAxis", "UpAxis", "FrontAxis" };
				constexpr std::string_view signs[]{ "CoordAxisSign", "UpAxisSign", "FrontAxisSign" };
				for (size_t i = 0; i < 3; ++i) {
					if (name == axes[i]) {
						check(value == 0 || value == 1 || value == 2, "invalid FBX axis");
						m_axes[i] = static_cast<size_t>(value);
					} else if (name == signs[i]) {
						check(value == -1 || value == 1, "invalid FBX axis sign");
						m_signs[i] = static_cast<int>(value);
					}
				}
			}
		};

		enum class scope { root, objects, geometry, connections, settings, properties, other };

		scope children(scope parent, std::string_view name) {
			if (parent == scope::root && name == "Objects")
				return scope::objects;
			if (parent == scope::root && name == "Connections")
				return scope::connections;
			if (parent == scope::root && name == "GlobalSettings")
				return scope::settings;
			if (parent == scope::settings && name == "Properties70")
				return scope::properties;
			return scope::other;
		}

		scope geometry(s_scene& scene, std::string_view type) {
			if (type == "Shape") // blend target, not a second mesh
				return scope::other;
			supported(type == "Mesh", "only polygon mesh FBX geometry is supported");
			scene.mesh();
			return scope::geometry;
		}

		std::string_view text(byte_view bytes) {
			return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
		}

		std::string_view string_property(c_reader& in) {
			check(in.read<char>() == 'S');
			return text(in.view(in.read<uint32_t>()));
		}

		void binary_array(s_scene& scene, c_reader& in, bool vertices) {
			const char type = in.read<char>();
			supported(vertices ? type == 'd' || type == 'f' : type == 'i', "unsupported FBX array type");
			const auto count = in.read<uint32_t>(), encoding = in.read<uint32_t>();
			auto data = in.view(in.read<uint32_t>());
			check(!in.left());
			scene.allocate(vertices, count);
			const size_t bytes = size_t{ count } * (type == 'd' ? 8 : 4);
			byte_buffer decoded;
			if (encoding == 1) {
				// one bounded zlib stream, including its checksum and no trailing payload
				check(!data.empty() && data.size() <= 2 * bytes + 65536);
				decoded.resize(bytes);
				auto used = static_cast<mz_ulong>(data.size()), written = static_cast<mz_ulong>(bytes);
				check(mz_uncompress2(decoded.data(), &written, data.data(), &used) == MZ_OK &&
					written == bytes && used == data.size(), "invalid compressed FBX array");
				data = decoded;
			} else {
				supported(encoding == 0, "unsupported FBX array encoding");
				check(data.size() == bytes);
			}
			c_reader values(data);
			for (size_t i = 0; i < count; ++i) {
				if (!(i % 4096))
					checkpoint(scene.m_cancel);
				if (vertices)
					scene.coordinate(i, type == 'd' ? values.read<double>() : values.read<float>());
				else
					scene.m_meshes.back().m_corners[i] = values.read<int32_t>();
			}
		}

		int64_t binary_id(c_reader& props) {
			const auto type = props.read<char>();
			check(type == 'I' || type == 'L');
			return type == 'I' ? props.read<int32_t>() : props.read<int64_t>();
		}

		// All offsets are absolute, even for nested nodes.
		void binary_nodes(s_scene& scene, byte_view file, size_t start, bool wide, scope parent) {
			c_reader in(file, start);
			const auto number = [&]() { return wide ? in.read<uint64_t>() : in.read<uint32_t>(); };
			while (in.left()) {
				scene.node(parent == scope::connections);
				const auto end = number(), count = number(), size = number();
				const auto name = text(in.view(in.read<uint8_t>()));
				if (!end) {
					check(!count && !size && name.empty() && (parent == scope::root || !in.left()));
					return; // the root terminator may be followed by an opaque footer
				}
				check(!name.empty() && end <= file.size() && end >= in.position() && size <= end - in.position() && count <= size);
				c_reader props(in.view(size));
				auto next = children(parent, name);
				if (next == scope::objects || next == scope::connections)
					scene.metadata([&](s_bindings& graph) { graph.section(next == scope::objects, !count && !size); });
				if (parent == scope::objects && name == "Geometry") {
					check(count == 3);
					const auto id = binary_id(props);
					const auto label = string_property(props), type = string_property(props);
					next = geometry(scene, type);
					check(!props.left());
					scene.metadata([&](s_bindings& graph) { graph.object(id, name, label, type); });
				} else if (parent == scope::objects) {
					scene.metadata([&](s_bindings& graph) {
						check(count > 0);
						const auto id = binary_id(props);
						if (name == "Model" || name == "Deformer") {
							const auto label = string_property(props), type = string_property(props);
							check(count == 3 && !props.left());
							graph.object(id, name, label, type);
						} else
							graph.object(id, name);
					});
				} else if (parent == scope::connections) {
					check(name == "C" && count >= 3 && in.position() == end);
					if (string_property(props) == "OO") {
						const auto child = binary_id(props), owner = binary_id(props);
						check(count == 3 && !props.left());
						scene.m_bindings->m_links.emplace_back(child, owner);
					}
				} else if (parent == scope::geometry && (name == "Vertices" || name == "PolygonVertexIndex")) {
					check(count == 1 && in.position() == end);
					binary_array(scene, props, name == "Vertices");
				} else if (parent == scope::properties && name == "P" && count == 5) {
					const auto key = string_property(props);
					for (int i = 0; i < 3; ++i)
						string_property(props);
					const char type = props.read<char>();
					if (type == 'I' || type == 'D' || type == 'F') {
						const double value = type == 'I' ? props.read<int32_t>() : (type == 'D' ? props.read<double>() : props.read<float>());
						check(!props.left());
						scene.setting(key, value);
					}
				}
				if (next == scope::connections) {
					scene.metadata([&](s_bindings&) {
						binary_nodes(scene, file.first(end), in.position(), wide, next);
					});
				} else if (next != scope::other && in.position() < end)
					binary_nodes(scene, file.first(end), in.position(), wide, next);
				in.skip(end - in.position());
			}
			check(false, "missing FBX node terminator");
		}

		class c_ascii {
		public:
			c_ascii(s_scene& scene, std::string_view file) : m_scene(scene), m_left(file) {
				if (m_left.starts_with("\xef\xbb\xbf"))
					m_left.remove_prefix(3);
				next();
			}

			void nodes(scope parent) {
				while (!m_token.empty() && m_token != "}") {
					m_scene.node(parent == scope::connections);
					const auto name = take();
					expect(":");
					if (parent == scope::geometry && (name == "Vertices" || name == "PolygonVertexIndex")) {
						array(name == "Vertices");
						continue;
					}
					if (accept("*")) {
						check(parent != scope::connections);
						if (parent == scope::objects || (parent == scope::root && (name == "Connections" || name == "Objects")))
							m_scene.m_bindings.reset();
						number<uint32_t>(take());
						expect("{");
						skip_block();
						continue;
					}
					std::array<std::string_view, 5> props{};
					size_t count = 0;
					if (m_token != "{" && m_token != "}" && !m_token.empty()) {
						do {
							if (parent == scope::connections)
								check(m_token != "}" && m_token != "{");
							const auto value = take();
							if (count < props.size())
								props[count] = value;
							++count;
						} while (accept(","));
					}
					auto child = children(parent, name);
					if (child == scope::objects || child == scope::connections)
						m_scene.metadata([&](s_bindings& graph) { graph.section(child == scope::objects, !count && m_token == "{"); });
					if (parent == scope::objects) {
						if (name == "Geometry") {
							check(count == 3 && m_token == "{");
							child = geometry(m_scene, unquote(props[2]));
						}
						m_scene.metadata([&](s_bindings& graph) {
							const auto id = number<int64_t>(props[0]);
							if (name == "Geometry" || name == "Model" || name == "Deformer") {
								check(count == 3);
								graph.object(id, name, unquote(props[1]), unquote(props[2]));
							} else
								graph.object(id, name);
						});
					} else if (parent == scope::connections) {
						check(name == "C" && count >= 3 && m_token != "{");
						if (unquote(props[0]) == "OO") {
							check(count == 3);
							m_scene.m_bindings->m_links.emplace_back(number<int64_t>(props[1]), number<int64_t>(props[2]));
						}
					} else if (parent == scope::properties && name == "P" && count == 5 && !props[4].starts_with('"')) {
						m_scene.setting(unquote(props[0]), number<double>(props[4]));
					}
					if (accept("{")) {
						if (child == scope::connections) {
							// Keep the original cursor for the usual skip on unsupported records.
							m_scene.metadata([&](s_bindings&) {
								auto records = *this;
								records.nodes(child);
								m_left = records.m_left;
								m_token = records.m_token;
							});
							if (!m_scene.m_bindings)
								skip_block();
						} else if (child == scope::other)
							skip_block();
						else
							nodes(child);
					}
				}
				if (parent == scope::root)
					check(m_token.empty());
				else
					expect("}");
			}

		private:
			s_scene& m_scene;
			std::string_view m_left, m_token;

			char pop() {
				if (!(m_left.size() % 16384))
					checkpoint(m_scene.m_cancel);
				check(!m_left.empty() && m_left.front() != '\0', "invalid FBX text");
				const char value = m_left.front();
				m_left.remove_prefix(1);
				return value;
			}

			void next() {
				constexpr auto spaces = " \t\r\n"sv, delimiters = " \t\r\n:,*;{}\""sv;
				while (!m_left.empty()) {
					if (m_left.front() == ';') {
						while (!m_left.empty() && pop() != '\n') {}
					} else if (spaces.find(m_left.front()) != spaces.npos)
						pop();
					else
						break;
				}
				m_token = m_left;
				if (m_left.empty())
					return;
				const char first = pop();
				if (first == '"') {
					while (pop() != '"') {}
				} else if (delimiters.find(first) == delimiters.npos) {
					while (!m_left.empty() && delimiters.find(m_left.front()) == delimiters.npos)
						pop();
				}
				m_token = m_token.substr(0, m_token.size() - m_left.size());
			}

			std::string_view take() {
				check(!m_token.empty(), "truncated ASCII FBX");
				const auto token = m_token;
				next();
				return token;
			}

			bool accept(std::string_view token) {
				if (m_token != token)
					return false;
				next();
				return true;
			}

			void expect(std::string_view token) { check(accept(token), "invalid ASCII FBX syntax"); }

			static std::string_view unquote(std::string_view value) {
				check(value.size() >= 2 && value.front() == '"' && value.back() == '"');
				return value.substr(1, value.size() - 2);
			}

			template <typename type>
			static type number(std::string_view token) {
				check(!token.empty() && token.size() <= 64, "invalid ASCII FBX number");
				type result{};
				const auto end = token.data() + token.size();
				const auto parsed = std::from_chars(token.data(), end, result);
				check(parsed.ec == std::errc{} && parsed.ptr == end, "invalid ASCII FBX number");
				return result;
			}

			void skip_block() {
				int depth = 1;
				while (depth) {
					const auto token = take();
					if (token == "{")
						supported(++depth <= 64, "FBX nesting is too deep");
					else if (token == "}")
						--depth;
				}
			}

			void array(bool vertices) {
				expect("*");
				const auto count = number<uint32_t>(take());
				m_scene.allocate(vertices, count);
				expect("{");
				expect("a");
				expect(":");
				for (size_t i = 0; i < count; ++i) {
					if (i)
						expect(",");
					if (vertices)
						m_scene.coordinate(i, number<double>(take()));
					else
						m_scene.m_meshes.back().m_corners[i] = number<int32_t>(take());
				}
				expect("}");
			}
		};

		using vector3 = std::array<double, 3>;

		vector3 normal(const point& a, const point& b, const point& c) {
			vector3 u{}, v{};
			for (size_t i = 0; i < 3; ++i) {
				u[i] = static_cast<double>(b[i]) - a[i];
				v[i] = static_cast<double>(c[i]) - a[i];
			}
			return { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
		}

		double dot(const vector3& a, const vector3& b) {
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		}

		void polygon(s_figure_shape& shape, std::span<const uint32_t> face) {
			const auto& p = shape.m_positions;
			const auto axis = normal(p[face[0]], p[face[1]], p[face[2]]);
			check(dot(axis, axis) > 0, "degenerate FBX polygon");
			// A fan is safe only when every other corner lies inside each projected edge.
			if (face.size() > 3) {
				for (size_t i = 0; i < face.size(); ++i) {
					const size_t next = (i + 1) % face.size();
					for (size_t j = 0; j < face.size(); ++j)
						if (j != i && j != next)
							supported(dot(axis, normal(p[face[i]], p[face[next]], p[face[j]])) > 0, "FBX polygons must be strictly convex");
				}
			}
			auto& indices = shape.m_pieces.front().m_indices;
			for (size_t i = 2; i < face.size(); ++i) {
				const std::array triangle{ face[0], face[i - 1], face[i] };
				const auto n = normal(p[triangle[0]], p[triangle[1]], p[triangle[2]]);
				for (const auto vertex : triangle) {
					indices.push_back(vertex);
					for (size_t k = 0; k < 3; ++k)
						shape.m_normals[vertex][k] += static_cast<float>(n[k]);
				}
			}
		}

		s_figure_shape triangulate(s_scene& scene, s_mesh& mesh) {
			check(!mesh.m_positions.empty() && !mesh.m_corners.empty(), "missing FBX mesh arrays");
			s_figure_shape result;
			result.m_positions = std::move(mesh.m_positions);
			result.m_normals.resize(result.m_positions.size());
			result.m_pieces.emplace_back().m_indices.reserve(mesh.m_corners.size());
			for (size_t vertex = 0; vertex < result.m_positions.size(); ++vertex) {
				if (!(vertex % 4096))
					checkpoint(scene.m_cancel);
				auto& position = result.m_positions[vertex];
				const auto source = position;
				for (size_t i = 0; i < 3; ++i) {
					const double value = source[scene.m_axes[i]] * scene.m_metres * scene.m_signs[i] * (i == 2 ? -1 : 1);
					supported(std::abs(value) <= 10000, "FBX positions exceed preview bounds");
					position[i] = static_cast<float>(value);
				}
			}
			std::array<uint32_t, 32> face{};
			size_t count = 0;
			for (const auto raw : mesh.m_corners) {
				if (!count)
					checkpoint(scene.m_cancel);
				supported(count < face.size(), "too many corners in one FBX polygon");
				const auto index = static_cast<uint32_t>(raw < 0 ? ~raw : raw);
				check(index < result.m_positions.size(), "FBX vertex index out of range");
				face[count++] = index;
				if (raw < 0) {
					check(count >= 3, "short FBX polygon");
					const size_t added = (count - 2) * 3;
					supported(added <= scene.m_indices, "too many FBX triangles");
					scene.m_indices -= added;
					polygon(result, std::span(face).first(count));
					count = 0;
				}
			}
			check(!count, "unterminated FBX polygon");
			for (size_t vertex = 0; vertex < result.m_normals.size(); ++vertex) {
				if (!(vertex % 4096))
					checkpoint(scene.m_cancel);
				auto& n = result.m_normals[vertex];
				const double length = std::hypot(double(n[0]), double(n[1]), double(n[2]));
				if (length > 0)
					for (auto& component : n)
						component = static_cast<float>(component / length);
			}
			return result;
		}
	}

	std::vector<s_figure_shape> read_fbx(const fs::path& path, std::stop_token cancel, s_rig* rig) {
		if (rig)
			*rig = {};
		checkpoint(cancel);
		const auto root = path.root_name().native();
		supported((root.empty() || (root.size() == 2 && root[1] == L':' && path.is_absolute())) &&
			path.native().find(L'\0') == std::wstring::npos && path.relative_path().native().find(L':') == std::wstring::npos &&
			lower_case(mod_files::shown(path.extension())) == ".fbx", "expected a local FBX file");
		std::error_code error;
		const auto file = fs::absolute(path, error).lexically_normal();
		supported(!error && file.root_name().native().size() == 2, "expected a local FBX path");
		const auto drive = GetDriveTypeW(file.root_path().c_str());
		supported(drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK, "FBX must be on a local drive");
		s_problem problem;
		const auto data = mod_files::read(file.root_path(), file.relative_path(), 64ull << 20, problem);
		if (!data)
			refuse_data("cannot read a regular FBX file of at most 64 MB", problem.m_kind);
		checkpoint(cancel);
		check(!data->empty(), "empty FBX file");
		s_scene scene{ cancel };
		if (rig)
			scene.m_bindings.emplace();
		try {
			if (text(*data).starts_with(signature)) {
				c_reader header(*data, signature.size());
				const auto version = header.read<uint32_t>();
				supported(version >= 7000 && version < 8000, "expected binary FBX 7.x");
				binary_nodes(scene, *data, header.position(), version >= 7500, scope::root);
			} else {
				c_ascii(scene, text(*data)).nodes(scope::root);
			}
		} catch (const c_data_error& failure) {
			if (failure.kind() == problem_kind::game_unreadable)
				refuse_data("truncated FBX record", problem_kind::file_damaged);
			throw;
		}
		supported(!scene.m_meshes.empty(), "no polygon meshes in FBX");
		const auto& axes = scene.m_axes;
		check(axes[0] != axes[1] && axes[0] != axes[2] && axes[1] != axes[2], "duplicate FBX axes");
		std::vector<s_figure_shape> shapes;
		for (auto& mesh : scene.m_meshes)
			shapes.push_back(triangulate(scene, mesh));
		s_rig result;
		scene.metadata([&](s_bindings& graph) { result = graph.resolve(cancel); });
		checkpoint(cancel);
		if (rig)
			*rig = std::move(result);
		return shapes;
	}
}
