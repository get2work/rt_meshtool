// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_source.h"

#include <Windows.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>
#include <utility>

#include "core/build/guard.h"
#include "core/game/hash.h"
#include "core/image/texture.h"
#include "core/json.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"
#include "core/sp/model_image.h"
#include "core/sp/pack_texture.h"

namespace rt_meshtool::sp {
	namespace {
		using kind = s_json::kind;
		using vec2 = std::array<double, 2>;
		using vec4 = std::array<double, 4>;

		constexpr size_t most_text = 32 << 20, most_values = 2000000, most_nodes = 65536, most_bones = 4096;
		constexpr size_t most_parts = 1024, most_vertices = 512 << 10, most_indices = 6 * most_vertices, most_sets = 8;
		constexpr uint64_t largest_picture = 64ull << 20;  // pixels, before it is made smaller
		constexpr uint64_t most_pixels = 128ull << 20;     // of all pictures together as they are kept
		constexpr uint64_t most_compared = 1ull << 30;     // bytes of pictures
		constexpr double largest_value = 1e9;
		constexpr size_t no_node = SIZE_MAX;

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

		[[noreturn]] void refuse(const std::string& why) {
			throw c_data_error(problem_kind::not_supported, why);
		}

		bool given(const s_json& value) { return value.m_kind != kind::nothing; }

		s_json parsed(std::string_view text, const char* why) {
			valid(!text.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0, why);
			auto json = parse_json(text);
			valid(json && json->m_kind == kind::object, why);
			return std::move(*json);
		}

		size_t number(const s_json& value, size_t limit) {
			const auto n = value.whole();
			valid(n && *n < limit, "missing or out-of-range number in the model");
			return static_cast<size_t>(*n);
		}

		size_t number(const s_json& value, size_t limit, size_t fallback) {
			return given(value) ? number(value, limit) : fallback;
		}

		double real(const s_json& value, double fallback) {
			if (!given(value))
				return fallback;
			valid(value.m_kind == kind::number && std::abs(value.m_number) <= largest_value, "invalid number in the model");
			return value.m_number;
		}

		template <size_t count>
		std::array<double, count> reals(const s_json& value, std::array<double, count> fallback) {
			if (!given(value))
				return fallback;
			valid(value.m_list.size() == count, "wrong number of values in the model");
			for (size_t i = 0; i < count; ++i)
				fallback[i] = real(value.m_list[i], 0);
			return fallback;
		}

		// a value is looked up by going through its neighbours, so a long object would cost time in every mesh that uses it
		void check_objects(const s_json& value) {
			supported(value.m_members.size() <= 1024, "the description of the model is too large");
			for (const auto& [name, field] : value.m_members)
				check_objects(field);
			for (const auto& each : value.m_list)
				check_objects(each);
		}

		const s_json& item(const s_json& list, const s_json& index) {
			return list.m_list[number(index, list.m_list.size())];
		}

		s_affine invertible(const s_affine& matrix) {
			const auto size = std::abs(determinant(matrix.m_linear));
			valid(std::isfinite(size) && size > 1e-30, "a bone of the model has no size");
			const auto result = inverse(matrix);
			for (const auto& row : result.m_linear)
				valid(std::isfinite(dot(row, row)), "a bone of the model has no size");
			valid(std::isfinite(dot(result.m_move, result.m_move)), "a bone of the model has no size");
			return result;
		}

		// column major, as stored in glTF
		s_affine affine(const double* m) {
			valid(std::abs(m[3]) + std::abs(m[7]) + std::abs(m[11]) + std::abs(m[15] - 1) < 1e-4, "a matrix of the model is not affine");
			return { { { { m[0], m[4], m[8] }, { m[1], m[5], m[9] }, { m[2], m[6], m[10] } } }, { m[12], m[13], m[14] } };
		}

		struct s_values {
			size_t m_count = 0, m_width = 0;
			std::vector<double> m_values;

			const double* row(size_t i) const { return m_values.data() + i * m_width; }
			template <size_t width> std::array<double, width> take(size_t i) const {
				std::array<double, width> result;
				std::copy_n(row(i), width, result.begin());
				return result;
			}
		};

		struct s_type {
			size_t m_bytes;
			double m_largest; // 0: cannot be normalized
		};

		s_type type_of(size_t code) {
			switch (code) {
			case 5120: return { 1, 127 };
			case 5121: return { 1, 255 };
			case 5122: return { 2, 32767 };
			case 5123: return { 2, 65535 };
			case 5125: return { 4, 0 };
			case 5126: return { 4, 0 };
			default: refuse_data("unknown number format in the model", problem_kind::file_damaged);
			}
		}

		double value_at(const uint8_t* at, size_t code) {
			const auto as = [&]<typename type>(type value) {
				std::memcpy(&value, at, sizeof(value));
				return static_cast<double>(value);
			};
			switch (code) {
			case 5120: return as(int8_t{});
			case 5121: return as(uint8_t{});
			case 5122: return as(int16_t{});
			case 5123: return as(uint16_t{});
			case 5125: return as(uint32_t{});
			default: return as(float{});
			}
		}

		// how a texture lies on the mesh
		struct s_place {
			size_t m_set = 0;
			vec2 m_offset{}, m_scale{ 1, 1 };
			double m_turn = 0;
			bool operator==(const s_place&) const = default;
		};

		// the pictures of a material, by their number in the file
		struct s_look {
			std::optional<size_t> m_base, m_normal, m_metal_rough, m_occlusion, m_emissive;
			std::array<std::optional<size_t>, 5> pictures() const { return { m_base, m_normal, m_metal_rough, m_occlusion, m_emissive }; }
		};

		struct s_node {
			size_t m_parent = no_node;
			s_affine m_world;
		};

		class c_glb {
		public:
			c_glb(byte_view file, std::stop_token cancel, s_model_options options, size_t most_materials) : m_cancel(cancel) {
				m_model.m_options = std::move(options);
				m_model.m_most_materials = most_materials;
				c_reader in(file);
				valid(in.left() >= 12 && in.read<uint32_t>() == 0x46546c67, "not a glTF 2.0 binary (.glb) file");
				supported(in.read<uint32_t>() == 2, "not a glTF 2.0 binary (.glb) file");
				const auto size = in.read<uint32_t>();
				valid(size >= 12 && size <= file.size(), "the .glb file is not complete");
				in = c_reader(file.first(size), 12);
				bool first = true;
				while (in.left() >= 8) {
					const auto bytes = in.read<uint32_t>(), type = in.read<uint32_t>();
					valid(bytes <= in.left(), "the .glb file is not complete");
					const auto data = in.view(bytes);
					if (first) {
						valid(type == 0x4e4f534a, "the .glb file has no description");
						supported(data.size() <= most_text && static_cast<size_t>(std::ranges::count(data, uint8_t{ ',' })) <= most_values, "the description of the model is too large");
						m_root = parsed({ reinterpret_cast<const char*>(data.data()), data.size() }, "the description in the .glb file is damaged");
					} else if (type == 0x004e4942 && m_binary.empty()) {
						m_binary = data;
					}
					first = false;
				}
				valid(!first, "the .glb file has no description");
				check_objects(m_root);
				check_stop(m_cancel);
			}

			s_model_source read() {
				check_extensions();
				read_nodes();
				read_skins();
				read_humanoid();
				name_materials();
				read_meshes();
				supported(!m_model.m_parts.empty(), "no triangles found that belong to the skeleton");
				if (m_model.m_materials.size() > m_model.m_most_materials)
					join_materials();
				if (m_model.m_materials.size() <= m_model.m_most_materials)
					read_pictures();
				return std::move(m_model);
			}

		private:
			void check_extensions() const {
				for (const auto& needed : m_root["extensionsRequired"].m_list) {
					const auto& name = needed.m_text;
					if (name == "KHR_draco_mesh_compression" || name == "EXT_meshopt_compression" || name == "KHR_meshopt_compression")
						refuse("the file is compressed with " + name + ": export it without mesh compression");
					if (name == "KHR_texture_basisu")
						refuse("a texture is stored in a form that is not supported (KTX2); export PNG or JPEG");
					if (name != "KHR_texture_transform" && name != "KHR_mesh_quantization" && name != "EXT_texture_webp" && name != "VRM" &&
						!name.starts_with("KHR_materials_") && !name.starts_with("VRMC_"))
						refuse("the file needs " + shortened(name) + ", which is not supported");
				}
			}

			byte_view view(const s_json& index, size_t& stride) const {
				const auto& found = item(m_root["bufferViews"], index);
				const auto& buffer = item(m_root["buffers"], found["buffer"]);
				supported(!given(buffer["uri"]) && number(found["buffer"], SIZE_MAX) == 0, "the model keeps its data in other files; export a single .glb");
				const auto start = number(found["byteOffset"], m_binary.size() + 1, 0);
				const auto length = number(found["byteLength"], m_binary.size() - start + 1);
				stride = number(found["byteStride"], 4096, 0);
				return m_binary.subspan(start, length);
			}

			void copy(const s_json& index, const s_json& offset, size_t type, size_t width, size_t count, std::vector<double>& out) const {
				size_t stride = 0;
				const auto data = view(index, stride);
				const auto start = number(offset, data.size() + 1, 0), element = type_of(type).m_bytes * width, bytes = type_of(type).m_bytes;
				if (!stride)
					stride = element;
				valid(stride >= element && (!count || (element <= data.size() - start && count - 1 <= (data.size() - start - element) / stride)), "a list of the model leaves its file");
				out.resize(count * width);
				for (size_t i = 0; i < count; ++i)
					for (size_t c = 0; c < width; ++c)
						out[i * width + c] = value_at(data.data() + start + i * stride + c * bytes, type);
			}

			/*
			* @param width - numbers of each value. 0: as in the file.
			*/
			s_values values(const s_json& index, size_t width, size_t most) const {
				const auto& found = item(m_root["accessors"], index);
				const auto& name = found["type"].m_text;
				const size_t own = name == "SCALAR" ? 1 : name == "VEC2" ? 2 : name == "VEC3" ? 3 : name == "VEC4" ? 4 : name == "MAT4" ? 16 : 0;
				valid(own && (!width || own == width), "a list of the model has the wrong kind of values");
				const auto type = number(found["componentType"], 65536);
				const auto count = found["count"].whole();
				valid(count.has_value(), "a list of the model has no length");
				supported(*count <= most, "the model has too many vertices or triangles");
				s_values result{ static_cast<size_t>(*count), own, {} };
				if (given(found["bufferView"]))
					copy(found["bufferView"], found["byteOffset"], type, own, result.m_count, result.m_values);
				else
					result.m_values.resize(result.m_count * own);
				if (const auto& sparse = found["sparse"]; given(sparse)) {
					const auto changed = number(sparse["count"], result.m_count + 1);
					std::vector<double> where, what;
					copy(sparse["indices"]["bufferView"], sparse["indices"]["byteOffset"], number(sparse["indices"]["componentType"], 65536), 1, changed, where);
					copy(sparse["values"]["bufferView"], sparse["values"]["byteOffset"], type, own, changed, what);
					for (size_t i = 0; i < changed; ++i) {
						valid(where[i] >= 0 && where[i] < static_cast<double>(result.m_count), "a list of the model has an invalid index");
						std::copy_n(what.begin() + i * own, own, result.m_values.begin() + static_cast<size_t>(where[i]) * own);
					}
				}
				if (found["normalized"].m_boolean) {
					const auto largest = type_of(type).m_largest;
					valid(largest > 0, "a list of the model has the wrong kind of values");
					for (auto& value : result.m_values)
						value = (std::max)(value / largest, -1.);
				}
				return result;
			}

			static s_affine local_matrix(const s_json& node) {
				if (given(node["matrix"]))
					return affine(reals<16>(node["matrix"], {}).data());
				const auto turn = reals<4>(node["rotation"], { 0, 0, 0, 1 });
				const auto scale = reals<3>(node["scale"], { 1, 1, 1 });
				valid(std::abs(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2] + turn[3] * turn[3] - 1) < 1e-2, "a bone of the model has an invalid rotation");
				s_affine result{ turned_by(turn), reals<3>(node["translation"], {}) };
				for (auto& row : result.m_linear)
					for (size_t c = 0; c < 3; ++c)
						row[c] *= scale[c];
				return result;
			}

			void read_nodes() {
				const auto& nodes = m_root["nodes"].m_list;
				supported(nodes.size() <= most_nodes, "the model has too many objects");
				m_nodes.resize(nodes.size());
				for (size_t i = 0; i < nodes.size(); ++i)
					for (const auto& child : nodes[i]["children"].m_list) {
						auto& parent = m_nodes[number(child, nodes.size())].m_parent;
						valid(parent == no_node, "an object of the model hangs in two places");
						parent = i;
					}
				std::vector<size_t> order;
				for (size_t i = 0; i < nodes.size(); ++i)
					if (m_nodes[i].m_parent == no_node)
						order.push_back(i);
				for (size_t i = 0; i < order.size(); ++i) {
					auto& node = m_nodes[order[i]];
					node.m_world = local_matrix(nodes[order[i]]);
					if (node.m_parent != no_node)
						node.m_world = m_nodes[node.m_parent].m_world * node.m_world;
					for (const auto& child : nodes[order[i]]["children"].m_list)
						order.push_back(number(child, nodes.size()));
				}
				valid(order.size() == nodes.size(), "the objects of the model hang in a circle");
			}

			uint32_t joint_above(size_t node) const {
				while (node != no_node && m_joints[node] == no_joint)
					node = m_nodes[node].m_parent;
				return node == no_node ? no_joint : m_joints[node];
			}

			void read_skins() {
				const auto& skins = m_root["skins"].m_list;
				supported(!skins.empty(), "the model has no skeleton (skin); it must be rigged");
				supported(skins.size() <= 256, "the model has too many skeletons");
				m_joints.assign(m_nodes.size(), no_joint);
				std::vector<size_t> nodes; // of each bone
				size_t remaining = 8 * most_bones;
				for (const auto& skin : skins) {
					const auto& joints = skin["joints"].m_list;
					valid(!joints.empty(), "a skeleton of the model has no bones");
					supported(joints.size() <= remaining, "the model has too many bones");
					remaining -= joints.size();
					std::vector<s_affine> inverses;
					if (given(skin["inverseBindMatrices"])) {
						const auto list = values(skin["inverseBindMatrices"], 16, most_bones);
						valid(list.m_count >= joints.size(), "a skeleton of the model has too few bind poses");
						for (size_t i = 0; i < joints.size(); ++i)
							inverses.push_back(affine(list.row(i)));
					} else {
						for (const auto& joint : joints)
							inverses.push_back(invertible(m_nodes[number(joint, m_nodes.size())].m_world));
					}

					// All skins share one space, that of the first one. What ties them together is a bone in both.
					s_affine to_first;
					if (!nodes.empty()) {
						const auto shared = std::ranges::find_if(joints, [&](const s_json& joint) { return m_joints[number(joint, m_nodes.size())] != no_joint; });
						supported(shared != joints.end(), "the model has several separate skeletons");
						to_first = m_model.m_bones[m_joints[number(*shared, m_nodes.size())]].m_bind * inverses[static_cast<size_t>(shared - joints.begin())];
					}
					m_spaces.push_back(to_first);
					for (size_t i = 0; i < joints.size(); ++i) {
						const auto node = number(joints[i], m_nodes.size());
						if (m_joints[node] != no_joint)
							continue;
						supported(nodes.size() < most_bones, "the model has too many bones");
						m_joints[node] = static_cast<uint32_t>(nodes.size());
						nodes.push_back(node);
						const auto& name = m_root["nodes"].m_list[node]["name"];
						m_model.m_bones.push_back({ given(name) ? name.m_text : "node" + std::to_string(node), -1, to_first * invertible(inverses[i]) });
					}
				}
				for (size_t i = 0; i < nodes.size(); ++i) {
					const auto parent = joint_above(m_nodes[nodes[i]].m_parent);
					m_model.m_bones[i].m_parent = parent == no_joint ? -1 : static_cast<int32_t>(parent);
				}
				m_bone_nodes = std::move(nodes);
			}

			void read_humanoid() {
				const auto add = [&](const std::string& part, const s_json& node) {
					const auto n = node.whole();
					if (n && *n < m_joints.size() && m_joints[static_cast<size_t>(*n)] != no_joint)
						m_model.m_humanoid[part] = m_joints[static_cast<size_t>(*n)];
				};
				const auto& extensions = m_root["extensions"];
				for (const auto& [part, bone] : extensions["VRMC_vrm"]["humanoid"]["humanBones"].m_members)
					add(part, bone["node"]);
				for (const auto& bone : extensions["VRM"]["humanoid"]["humanBones"].m_list)
					add(bone["bone"].m_text, bone["node"]);
			}

			void name_materials() {
				std::set<std::string> taken;
				const auto& materials = m_root["materials"].m_list;
				supported(materials.size() <= 4096, "the model has too many materials");
				for (size_t i = 0; i <= materials.size(); ++i) { // the last one is for triangles without any
					const auto& own = i < materials.size() ? materials[i]["name"].m_text : std::string("material");
					auto name = own.empty() ? "material" + std::to_string(i) : own;
					while (!taken.insert(name).second)
						name += "#" + std::to_string(i);
					m_names.push_back(std::move(name));
				}
				m_used.assign(m_names.size(), no_joint);
				m_places.resize(m_names.size());
			}

			size_t image(const s_json& texture) const {
				const auto& found = item(m_root["textures"], texture);
				const auto& webp = found["extensions"]["EXT_texture_webp"]["source"];
				const auto& source = given(webp) ? webp : found["source"];
				supported(given(source), "a texture is stored in a form that is not supported (KTX2); export PNG or JPEG");
				const auto index = number(source, m_root["images"].m_list.size());
				supported(given(m_root["images"].m_list[index]["bufferView"]), "the model keeps its images in other files; export a single .glb");
				return index;
			}

			byte_view image_file(size_t index) const {
				size_t stride = 0;
				return view(m_root["images"].m_list[index]["bufferView"], stride);
			}

			// The game's textures are smaller than many of these, so a large one is only kept in its later size.
			std::shared_ptr<const s_source_image> picture_of(const std::optional<size_t>& index, bool srgb) {
				if (!index)
					return nullptr;
				auto& kept = m_images[{ *index, srgb }];
				if (!kept)
					if (const auto other = m_images.find({ *index, !srgb }); other != m_images.end() && other->second && !m_smaller.contains(*index))
						kept = other->second;
				if (!kept) {
					check_stop(m_cancel);
					auto image = read_source_image(image_file(*index), largest_picture);
					if (const uint32_t width = texture_side(image.m_width), height = texture_side(image.m_height); width < image.m_width || height < image.m_height) {
						s_image whole{ image.m_width, image.m_height, std::vector<std::array<uint8_t, 4>>(image.m_rgba.size() / 4) };
						std::memcpy(whole.m_pixels.data(), image.m_rgba.data(), image.m_rgba.size());
						image = {};
						const auto reduced = resized(whole, width, height, srgb);
						image = { width, height, std::vector<uint8_t>(4 * reduced.m_pixels.size()) };
						std::memcpy(image.m_rgba.data(), reduced.m_pixels.data(), image.m_rgba.size());
						m_smaller.insert(*index);
					}
					const auto pixels = uint64_t{ image.m_width } * image.m_height;
					supported(pixels <= m_pixels_left, "the pictures of the model are too many and too large together; use fewer or smaller ones");
					m_pixels_left -= pixels;
					kept = std::make_shared<const s_source_image>(std::move(image));
				}
				return kept;
			}

			void read_pictures() {
				for (size_t i = 0; i < m_looks.size(); ++i) {
					auto& material = m_model.m_materials[i];
					const auto& [base, normal, metal_rough, occlusion, emissive] = m_looks[i];
					material.m_base = picture_of(base, true);
					material.m_normal = picture_of(normal, false);
					material.m_metal_rough = picture_of(metal_rough, false);
					material.m_occlusion = picture_of(occlusion, false);
					material.m_emissive = picture_of(emissive, true);
				}
			}

			// Many programs write a material for each piece of a model. Only called if there are too many: else a name can still say where it belongs.
			void join_materials() {
				std::map<size_t, std::string> contents; // of a picture, by its number in the file
				uint64_t left = most_compared;
				const auto content = [&](const std::optional<size_t>& index) -> std::string {
					if (!index)
						return {};
					const auto [place, fresh] = contents.try_emplace(*index);
					if (fresh) {
						check_stop(m_cancel);
						const auto file = image_file(*index);
						place->second = file.size() <= left ? sha256(file) : std::to_string(*index);
						left -= (std::min)(left, uint64_t{ file.size() });
					}
					return place->second;
				};
				using look = std::pair<s_source_material, std::array<std::string, 5>>;
				const auto& [bones, slots, skin, guess, keep_head, lods] = m_model.m_options;
				auto& all = m_model.m_materials;
				std::vector<look> kept;
				std::vector<std::vector<std::string>> names;
				std::vector<uint32_t> number;
				std::vector<s_look> looks;
				std::vector<s_source_material> materials;
				for (size_t i = 0; i < all.size(); ++i) {
					const auto& name = all[i].m_name;
					look own{ all[i], {} };
					std::ranges::transform(m_looks[i].pictures(), own.second.begin(), content);
					// what the user names stays alone, and skin gets another shading than the rest
					const bool named = slots.contains(name) || std::ranges::find(skin, name) != skin.end();
					own.first.m_name = named ? "=" + name : guess && named_skin(name) ? "skin" : "";
					const auto same = static_cast<size_t>(std::ranges::find(kept, own) - kept.begin());
					number.push_back(static_cast<uint32_t>(same));
					if (same == kept.size()) {
						kept.push_back(std::move(own));
						names.emplace_back();
						looks.push_back(m_looks[i]);
						materials.push_back(all[i]);
					}
					names[same].push_back(name);
				}
				for (const auto& group : names) {
					if (group.size() == 1)
						continue;
					constexpr size_t most_names = 6;
					std::string text = shortened(group[0], 40);
					for (size_t i = 1; i < (std::min)(group.size(), most_names); ++i)
						text += (i + 1 == group.size() ? " and " : ", ") + shortened(group[i], 40);
					if (group.size() > most_names)
						text += " and " + std::to_string(group.size() - most_names) + " more";
					m_model.m_notes.push_back("these materials have the same pictures and settings and became one: " + text);
				}
				for (auto& part : m_model.m_parts)
					part.m_material = number[part.m_material];
				all = std::move(materials);
				m_looks = std::move(looks);
			}

			// a texture that lies on the mesh in another way than the first one cannot be kept: the game has one set of UVs
			std::optional<size_t> picture(const s_json& info, const char* what, const std::string& material, std::optional<s_place>& place) {
				if (!given(info))
					return std::nullopt;
				const auto& moved = info["extensions"]["KHR_texture_transform"];
				const s_place own{ number(given(moved["texCoord"]) ? moved["texCoord"] : info["texCoord"], most_sets, 0),
					reals<2>(moved["offset"], {}), reals<2>(moved["scale"], { 1, 1 }), real(moved["rotation"], 0) };
				if (place && own != *place) {
					m_model.m_notes.push_back(shortened(material) + ": the " + what + " uses other UVs than the first texture and is left out");
					return std::nullopt;
				}
				place = own;
				return image(info["index"]);
			}

			s_source_material look(size_t index) {
				s_source_material out;
				out.m_name = m_names[index];
				auto& pictures = m_looks.emplace_back();
				std::optional<s_place> place;
				if (index == m_root["materials"].m_list.size()) {
					out.m_metallic = 0;
					out.m_roughness = 0.7f;
					return out;
				}
				const auto& m = m_root["materials"].m_list[index];
				const auto& surface = m["pbrMetallicRoughness"];
				const auto& more = m["extensions"];
				const auto single = [](double value) { return static_cast<float>(value); };
				std::ranges::transform(reals<4>(surface["baseColorFactor"], { 1, 1, 1, 1 }), out.m_base_factor.begin(), single);
				pictures.m_base = picture(surface["baseColorTexture"], "base colour", out.m_name, place);
				pictures.m_normal = picture(m["normalTexture"], "normal map", out.m_name, place);
				pictures.m_metal_rough = picture(surface["metallicRoughnessTexture"], "metal and roughness map", out.m_name, place);
				pictures.m_occlusion = picture(m["occlusionTexture"], "occlusion map", out.m_name, place);
				pictures.m_emissive = picture(m["emissiveTexture"], "emission map", out.m_name, place);
				out.m_normal_scale = pictures.m_normal ? single(real(m["normalTexture"]["scale"], 1)) : 1.f;
				out.m_occlusion_strength = pictures.m_occlusion ? single(std::clamp(real(m["occlusionTexture"]["strength"], 1), 0., 1.)) : 1.f;

				// drawn by hand: these materials say nothing about metal, and a missing value would mean metal
				const bool painted = given(more["KHR_materials_unlit"]) || given(more["VRMC_materials_mtoon"]);
				out.m_metallic = painted ? 0.f : single(std::clamp(real(surface["metallicFactor"], 1), 0., 1.));
				out.m_roughness = painted ? 0.8f : single(std::clamp(real(surface["roughnessFactor"], 1), 0., 1.));
				const auto glow = real(more["KHR_materials_emissive_strength"]["emissiveStrength"], 1);
				std::ranges::transform(reals<3>(m["emissiveFactor"], {}), out.m_emissive_factor.begin(), [&](double value) { return single(value * glow); });
				const auto& alpha = m["alphaMode"].m_text;
				out.m_cutout = alpha == "MASK" || alpha == "BLEND";
				out.m_cutoff = alpha == "MASK" ? single(std::clamp(real(m["alphaCutoff"], .5), 0., 1.)) : .5f;
				if (alpha == "BLEND")
					m_model.m_notes.push_back(shortened(out.m_name) + ": half-transparent parts are cut out, the game's body material cannot blend");
				out.m_two_sided = m["doubleSided"].m_boolean;
				m_places[index] = place.value_or(s_place{});
				return out;
			}

			uint32_t material(const s_json& index) {
				const auto last = m_names.size() - 1, i = number(index, last, last);
				if (m_used[i] == no_joint) {
					m_used[i] = static_cast<uint32_t>(m_model.m_materials.size());
					m_model.m_materials.push_back(look(i));
				}
				return m_used[i];
			}

			static void move(s_source_part& part, const s_affine& by) {
				const auto turned = transposed(invertible(by).m_linear);
				for (auto& p : part.m_positions) {
					p = by(p);
					valid(std::abs(p[0]) <= largest_value && std::abs(p[1]) <= largest_value && std::abs(p[2]) <= largest_value, "a vertex of the model is out of range");
				}
				for (auto& n : part.m_normals)
					n = unit(turned * n);
				for (auto& t : part.m_tangents) {
					const auto along = unit(by.m_linear * vec3{ t[0], t[1], t[2] });
					std::ranges::copy(along, t.begin());
				}
				if (determinant(by.m_linear) < 0) {
					for (auto& t : part.m_triangles)
						std::swap(t[0], t[2]);
					for (auto& t : part.m_tangents)
						t[3] = -t[3];
				}
			}

			static vec3 direction(const double* v) {
				const vec3 d{ v[0], v[1], v[2] };
				return std::isfinite(dot(d, d)) ? d : vec3{}; // a zero one is made anew later
			}

			s_source_part geometry(const s_json& primitive) {
				const auto& attributes = primitive["attributes"];
				s_source_part part;
				const auto positions = values(attributes["POSITION"], 3, m_vertices_left);
				const auto count = positions.m_count;
				m_vertices_left -= count;
				const auto same = [&](s_values list) {
					valid(list.m_count == count, "the vertices of the model do not fit together");
					return list;
				};
				part.m_positions.resize(count);
				for (size_t i = 0; i < count; ++i) {
					part.m_positions[i] = positions.take<3>(i);
					valid(std::isfinite(dot(part.m_positions[i], part.m_positions[i])), "a vertex of the model is out of range");
				}

				std::vector<double> indices;
				if (given(primitive["indices"])) {
					indices = values(primitive["indices"], 1, m_indices_left).m_values;
				} else {
					supported(count <= m_indices_left, "the model has too many vertices or triangles");
					indices.resize(count);
					for (size_t i = 0; i < count; ++i)
						indices[i] = static_cast<double>(i);
				}
				m_indices_left -= indices.size();
				part.m_triangles.resize(indices.size() / 3);
				for (size_t i = 0; i < part.m_triangles.size() * 3; ++i) {
					valid(indices[i] >= 0 && indices[i] < static_cast<double>(count), "a triangle of the model has an invalid corner");
					part.m_triangles[i / 3][i % 3] = static_cast<uint32_t>(indices[i]);
				}

				if (given(attributes["NORMAL"])) {
					const auto list = same(values(attributes["NORMAL"], 3, count));
					part.m_normals.resize(count);
					for (size_t i = 0; i < count; ++i)
						part.m_normals[i] = direction(list.row(i));
					if (given(attributes["TANGENT"])) {
						const auto tangents = same(values(attributes["TANGENT"], 4, count));
						part.m_tangents.resize(count);
						for (size_t i = 0; i < count; ++i) {
							const auto t = direction(tangents.row(i));
							part.m_tangents[i] = { t[0], t[1], t[2], tangents.row(i)[3] < 0 ? -1. : 1. };
						}
					}
				}
				for (size_t k = 0; k < most_sets; ++k) {
					const auto& set = attributes["TEXCOORD_" + std::to_string(k)];
					if (!given(set))
						continue;
					const auto list = same(values(set, 2, count));
					auto& uvs = part.m_uvs.emplace_back(count);
					for (size_t i = 0; i < count; ++i) {
						uvs[i] = list.take<2>(i);
						valid(std::abs(uvs[i][0]) <= 65000 && std::abs(uvs[i][1]) <= 65000, "a texture coordinate of the model is out of range");
					}
				}
				if (given(attributes["COLOR_0"])) {
					const auto list = same(values(attributes["COLOR_0"], 0, count));
					if (list.m_width == 4) {
						part.m_colors.resize(count);
						for (size_t i = 0; i < count; ++i)
							for (size_t c = 0; c < 4; ++c)
								part.m_colors[i][c] = static_cast<uint8_t>(std::nearbyint(std::clamp(list.row(i)[c], 0., 1.) * 255));
					}
				}
				return part;
			}

			void influences(const s_json& attributes, const std::vector<s_json>& joints, s_source_part& part) const {
				const auto count = part.m_positions.size();
				std::vector<s_values> bones, weights;
				for (size_t k = 0; k < 4; ++k) {
					const auto &a = attributes["JOINTS_" + std::to_string(k)], &b = attributes["WEIGHTS_" + std::to_string(k)];
					if (!given(a) || !given(b))
						break;
					bones.push_back(values(a, 4, count));
					weights.push_back(values(b, 4, count));
					valid(bones.back().m_count == count && weights.back().m_count == count, "the vertices of the model do not fit together");
				}
				if (bones.empty())
					refuse("mesh " + shortened(part.m_name) + " has no bone weights");
				part.m_influences = static_cast<uint32_t>(4 * bones.size());
				part.m_joints.resize(count * part.m_influences);
				part.m_weights.resize(count * part.m_influences);
				for (size_t i = 0; i < count; ++i)
					for (size_t k = 0; k < part.m_influences; ++k) {
						auto weight = weights[k / 4].row(i)[k % 4];
						if (!(weight > 0) || !std::isfinite(weight))
							continue;
						const auto joint = bones[k / 4].row(i)[k % 4];
						valid(joint >= 0 && joint < static_cast<double>(joints.size()), "a vertex of the model hangs on a bone that is not there");
						part.m_joints[i * part.m_influences + k] = static_cast<uint16_t>(m_joints[number(joints[static_cast<size_t>(joint)], m_nodes.size())]);
						part.m_weights[i * part.m_influences + k] = (std::min)(weight, largest_value);
					}
			}

			void lay_textures(s_source_part& part, const s_place& place) const {
				if (part.m_uvs.empty())
					return;
				const auto used = part.m_uvs.begin() + static_cast<ptrdiff_t>((std::min)(place.m_set, part.m_uvs.size() - 1));
				std::rotate(part.m_uvs.begin(), used, used + 1);
				// counter-clockwise with v running down. the worked example of KHR_texture_transform needs this, its GLSL lines turn the other way
				const double c = std::cos(place.m_turn), s = std::sin(place.m_turn);
				for (auto& uv : part.m_uvs.front()) {
					const double u = uv[0] * place.m_scale[0], v = uv[1] * place.m_scale[1];
					uv = { u * c + v * s + place.m_offset[0], v * c - u * s + place.m_offset[1] };
					valid(std::abs(uv[0]) <= 65000 && std::abs(uv[1]) <= 65000, "a texture coordinate of the model is out of range");
				}
			}

			void read_meshes() {
				const auto& nodes = m_root["nodes"].m_list;
				for (size_t i = 0; i < nodes.size(); ++i) {
					if (!given(nodes[i]["mesh"]))
						continue;
					const auto& mesh = item(m_root["meshes"], nodes[i]["mesh"]);
					const auto& skin = nodes[i]["skin"];
					const auto& name = mesh["name"].m_text;
					const auto holder = joint_above(i);
					if (!given(skin) && holder == no_joint) {
						m_model.m_notes.push_back("mesh " + shortened(name) + " hangs on no bone and is left out");
						continue;
					}
					for (const auto& primitive : mesh["primitives"].m_list) {
						check_stop(m_cancel);
						supported(m_parts_left, "the model has too many parts");
						--m_parts_left;
						if (number(primitive["mode"], 7, 4) != 4)
							continue;
						auto part = geometry(primitive);
						if (part.m_triangles.empty())
							continue;
						part.m_name = name;
						if (given(skin)) {
							influences(primitive["attributes"], item(m_root["skins"], skin)["joints"].m_list, part);
							move(part, m_spaces[number(skin, m_spaces.size())]);
						} else { // a stiff piece on a bone
							move(part, m_model.m_bones[holder].m_bind * invertible(m_nodes[m_bone_nodes[holder]].m_world) * m_nodes[i].m_world);
							part.m_influences = 1;
							part.m_joints.assign(part.m_positions.size(), static_cast<uint16_t>(holder));
							part.m_weights.assign(part.m_positions.size(), 1.);
						}
						part.m_material = material(primitive["material"]);
						const auto place = static_cast<size_t>(std::ranges::find(m_used, part.m_material) - m_used.begin());
						lay_textures(part, m_places[place]);
						m_model.m_parts.push_back(std::move(part));
					}
				}
			}

			static constexpr uint32_t no_joint = UINT32_MAX;

			std::stop_token m_cancel;
			s_json m_root;
			byte_view m_binary;
			s_model_source m_model;
			std::vector<s_node> m_nodes;
			std::vector<uint32_t> m_joints;    // node -> bone
			std::vector<size_t> m_bone_nodes;  // and back
			std::vector<s_affine> m_spaces;    // of each skin, into that of the first
			std::vector<std::string> m_names;  // of the materials
			std::vector<uint32_t> m_used;      // material of the file -> s_model_source::m_materials
			std::vector<s_place> m_places;
			std::vector<s_look> m_looks;       // for each of s_model_source::m_materials
			std::map<std::pair<size_t, bool>, std::shared_ptr<const s_source_image>> m_images; // number in the file, srgb
			std::set<size_t> m_smaller;        // of them, those that are not as in the file
			uint64_t m_pixels_left = most_pixels;
			size_t m_vertices_left = most_vertices, m_indices_left = most_indices, m_parts_left = most_parts;
		};

		byte_buffer local_file(const std::filesystem::path& path, uint64_t largest) {
			const auto drive_name = path.root_name().native();
			supported((drive_name.empty() || (drive_name.size() == 2 && drive_name[1] == L':' && path.is_absolute())) &&
				path.native().find(L'\0') == std::wstring::npos && path.relative_path().native().find(L':') == std::wstring::npos, "expected a local file");
			std::error_code error;
			const auto file = std::filesystem::absolute(path, error).lexically_normal();
			supported(!error && file.root_name().native().size() == 2, "expected a local file");
			s_problem problem;
			auto data = mod_files::read(file.root_path(), file.relative_path(), largest, problem);
			if (!data)
				refuse_data("cannot read the model's file", problem.m_kind);
			return std::move(*data);
		}
	}

	bool named_skin(const std::string& name) { return lower_case(name).find("skin") != std::string::npos; }

	void refuse_materials(const s_model_source& source, size_t slots) {
		constexpr size_t most_names = 6;
		std::vector<size_t> sizes(source.m_materials.size()), all(sizes.size());
		for (const auto& part : source.m_parts)
			sizes.at(part.m_material) += part.m_triangles.size();
		std::iota(all.begin(), all.end(), size_t{ 0 });
		std::ranges::stable_sort(all, {}, [&](size_t i) { return sizes[i]; });
		std::string smallest;
		for (size_t i = 0; i < (std::min)(all.size(), most_names); ++i)
			smallest += (i ? ", " : "") + shortened(source.m_materials[all[i]].m_name, 40);
		refuse("the model has " + std::to_string(sizes.size()) + " materials, the body has " + std::to_string(slots) + " slots: join some of " + smallest + " (smallest first)");
	}

	s_model_options read_model_options(std::string_view json) {
		constexpr auto wrong = "the options file is not valid json";
		if (json.starts_with("\xef\xbb\xbf"))
			json.remove_prefix(3);
		supported(json.size() <= (1 << 20), "the options file is too large");
		const auto root = parsed(json, wrong);
		s_model_options out;
		for (const auto& [name, value] : root.m_members) {
			if (name == "bones") {
				valid(value.m_kind == kind::object, "\"bones\" in the options file has to be a list of names");
				for (const auto& [role, bone] : value.m_members) {
					valid(bone.m_kind == kind::text, "\"bones\" in the options file has to be a list of names");
					out.m_bones[role] = bone.m_text;
				}
			} else if (name == "materials") {
				for (const auto& [material, slot] : value.m_members) {
					valid(slot.whole() && *slot.whole() < 256, "\"materials\" in the options file has to give each material a slot number");
					out.m_materials[material] = static_cast<uint32_t>(*slot.whole());
				}
			} else if (name == "skin") {
				out.m_guess_skin = false;
				for (const auto& material : value.m_list)
					out.m_skin.push_back(material.m_text);
			} else if (name == "head") {
				valid(value.m_text == "keep" || value.m_text == "drop", "\"head\" in the options file is \"keep\" or \"drop\"");
				out.m_keep_head = value.m_text == "keep";
			} else if (name == "lods") {
				out.m_lods.clear();
				for (const auto& share : value.m_list)
					out.m_lods.push_back(share.m_number);
				valid(!out.m_lods.empty() && out.m_lods.size() <= 16 && std::ranges::all_of(out.m_lods, [](double share) { return share > 0 && share <= 1; }),
					"\"lods\" in the options file are numbers above 0 and up to 1");
			} else {
				refuse("the options file has an unknown entry: " + shortened(name));
			}
		}
		return out;
	}

	s_model_source read_model_source(byte_view glb, std::stop_token cancel, s_model_options options, size_t most_materials) {
		check_stop(cancel);
		try {
			return c_glb(glb, cancel, std::move(options), most_materials).read();
		} catch (const c_data_error& error) {
			if (error.kind() == problem_kind::game_unreadable) // from c_reader, which mostly reads files of the game
				refuse_data("the .glb file is damaged", problem_kind::file_damaged);
			throw;
		}
	}

	s_model_source read_model_source(const std::filesystem::path& glb, const std::filesystem::path& options, std::stop_token cancel, size_t most_materials) {
		s_model_options chosen;
		if (!options.empty()) {
			const auto text = local_file(options, 1 << 20);
			chosen = read_model_options({ reinterpret_cast<const char*>(text.data()), text.size() });
		}
		check_stop(cancel);
		const auto data = local_file(glb, mod_files::largest_file);
		return read_model_source(byte_view(data), cancel, std::move(chosen), most_materials);
	}
}
