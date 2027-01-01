// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>
#include <string>
#include <vector>

#include "core/sp/model_math.h"
#include "core/unity/bytes.h"

// a made character of tubes: as a cooked body package, and as somebody's rigged .glb in another pose with other names
namespace rt_meshtool::sp_fixture {
	using namespace sp; // the operators of vec3

	struct s_joint {
		std::string m_name;
		int m_parent;
		vec3 m_at;
	};

	// both sides and all fingers. in the game's space: x to the left, y to the front, z up, in centimetres
	inline std::vector<s_joint> joints(bool t_pose) {
		std::vector<s_joint> all{ { "pelvis", -1, { 0, 0, 90 } }, { "spine_01", 0, { 0, 0, 98 } }, { "spine_02", 1, { 0, 0, 108 } }, { "spine_03", 2, { 0, 0, 118 } },
			{ "neck_01", 3, { 0, 0, 140 } }, { "head", 4, { 0, 0, 148 } } };
		for (const double x : { 1., -1. }) {
			const std::string side = x > 0 ? "_l" : "_r";
			const auto add = [&](const std::string& name, int parent, const vec3& at) {
				all.push_back({ name + side, parent, { at[0] * x, at[1], at[2] } });
				return static_cast<int>(all.size()) - 1;
			};
			const vec3 down = t_pose ? vec3{ 1, 0, 0 } : vec3{ .6, 0, -.8 }; // of the arm
			const vec3 shoulder{ 15, 0, 135 };
			const auto clavicle = add("clavicle", 3, { 3, 0, 135 }), arm = add("upperarm", clavicle, shoulder), elbow = add("lowerarm", arm, shoulder + down * 26);
			add("lowerarm_twist_01", elbow, shoulder + down * 36);
			const auto hand = add("hand", elbow, shoulder + down * 48);
			const std::pair<const char*, double> fingers[] = { { "thumb", 4 }, { "index", 2 }, { "middle", 0 }, { "ring", -2 }, { "pinky", -4 } };
			for (const auto& [finger, front] : fingers) {
				auto at = hand;
				for (int k = 0; k < 3; ++k)
					at = add(finger + ("_0" + std::to_string(k + 1)), at, shoulder + down * (55 + 2.5 * k) + vec3{ 0, front, 0 });
			}
			const auto thigh = add("thigh", 0, { 9, 0, 88 }), calf = add("calf", thigh, { 9, 0, 48 }), foot = add("foot", calf, { 9, -2, 8 });
			add("ball", foot, { 9, 10, 2 });
		}
		all.push_back({ "dyn_skirt_a_01", 0, { 0, 10, 80 } });
		return all;
	}

	inline int find(const std::vector<s_joint>& all, std::string_view name) {
		return static_cast<int>(std::ranges::find(all, name, &s_joint::m_name) - all.begin());
	}

	struct s_tube {
		std::string m_from, m_to;
		double m_radius;
		uint32_t m_material; // 0 cloth, 1 skin
		std::string m_end; // bone of the far half in the game's body. empty: m_from
	};

	inline std::vector<s_tube> tubes() {
		std::vector<s_tube> all{ { "pelvis", "spine_03", 9, 0, {} }, { "spine_03", "neck_01", 10, 0, {} }, { "neck_01", "head", 4, 1, {} } };
		for (const std::string side : { "_l", "_r" }) {
			all.push_back({ "upperarm" + side, "lowerarm" + side, 4, 0, {} });
			all.push_back({ "lowerarm" + side, "hand" + side, 3, 1, "lowerarm_twist_01" + side });
			all.push_back({ "hand" + side, "middle_01" + side, 2.5, 1, {} });
			all.push_back({ "thigh" + side, "calf" + side, 6, 0, {} });
			all.push_back({ "calf" + side, "foot" + side, 4, 0, {} });
			all.push_back({ "foot" + side, "ball" + side, 3, 0, {} });
		}
		return all;
	}

	struct s_geometry {
		std::vector<vec3> m_positions, m_normals;
		std::vector<std::array<double, 2>> m_uvs;
		std::vector<uint32_t> m_bones; // one for each vertex
		std::vector<std::array<uint32_t, 3>> m_triangles; // clockwise from outside in the game's space, that is the glTF way in the other
	};

	inline constexpr int tube_rings = 9, tube_sides = 8;

	// all tubes of one material
	inline s_geometry geometry(const std::vector<s_joint>& all, uint32_t material, bool helpers) {
		s_geometry result;
		for (const auto& tube : tubes()) {
			if (tube.m_material != material)
				continue;
			const auto a = all[find(all, tube.m_from)].m_at, b = all[find(all, tube.m_to)].m_at;
			const auto along = sp::unit(b - a), side = sp::unit(cross(along, std::abs(along[1]) < .9 ? vec3{ 0, 1, 0 } : vec3{ 1, 0, 0 })), up = cross(along, side);
			const auto first = static_cast<uint32_t>(result.m_positions.size());
			for (int ring = 0; ring < tube_rings; ++ring)
				for (int k = 0; k < tube_sides; ++k) {
					const double angle = 2 * std::numbers::pi * k / tube_sides, t = double(ring) / (tube_rings - 1);
					const auto out = side * std::cos(angle) + up * std::sin(angle);
					result.m_positions.push_back(a + (b - a) * t + out * tube.m_radius);
					result.m_normals.push_back(out);
					result.m_uvs.push_back({ double(k) / tube_sides, t });
					result.m_bones.push_back(static_cast<uint32_t>(find(all, helpers && t > .5 && !tube.m_end.empty() ? tube.m_end : tube.m_from)));
				}
			for (uint32_t ring = 0; ring + 1 < tube_rings; ++ring)
				for (uint32_t k = 0; k < tube_sides; ++k) {
					const auto p = first + ring * tube_sides + k, q = first + ring * tube_sides + (k + 1) % tube_sides;
					result.m_triangles.push_back({ p, p + tube_sides, q });
					result.m_triangles.push_back({ q, p + tube_sides, q + tube_sides });
				}
		}
		return result;
	}

	// the package of a cooked body with two slots, "Cloth" and "Skin01", two LODs, a skirt bone and the properties that hang on the geometry
	inline byte_buffer body(const std::array<uint32_t, 2>& channels = { 2, 2 }, const std::string& package_name = "/Game/Hero/Unit/SK_UnitDefault_C_Body01") {
		std::vector<std::string> names{ package_name.substr(package_name.rfind('/') + 1), package_name };
		c_writer out;
		const auto word = [&](uint32_t value) { out.write(value); };
		const auto fname = [&](c_writer& to, const std::string& name) {
			auto at = std::ranges::find(names, name);
			if (at == names.end())
				at = names.insert(names.end(), name);
			to.write(static_cast<uint32_t>(at - names.begin()));
			to.write<uint32_t>(0);
		};
		using types = std::vector<std::pair<const char*, uint32_t>>;
		const auto property = [&](c_writer& to, const char* name, const types& type, const std::function<void(c_writer&)>& fill, uint8_t flags = 0) {
			fname(to, name);
			for (const auto& [kind, children] : type) {
				fname(to, kind);
				to.write(children);
			}
			c_writer value;
			fill(value);
			to.write(static_cast<uint32_t>(value.size()));
			to.write(flags);
			to.add(value.take());
		};
		const auto end = [&](c_writer& to) { fname(to, "None"); };
		const auto box = [&](c_writer& to) {
			for (const auto name : { "Center", "HalfExtent" })
				property(to, name, { { "StructProperty", 1 }, { "Vector3f", 1 }, { "/Script/CoreUObject", 0 } }, [](c_writer& value) { value.zeros(12); }, 8);
			end(to);
		};

		const auto skeleton = joints(false);
		out.write<uint8_t>(0);
		property(out, "LODCenterPoints", { { "ArrayProperty", 1 }, { "StructProperty", 0 } }, [&](c_writer& levels) {
			levels.write<uint32_t>(2);
			for (int i = 0; i < 2; ++i) {
				property(levels, "Sections", { { "ArrayProperty", 1 }, { "StructProperty", 0 } }, [&](c_writer& sections) {
					sections.write<uint32_t>(2);
					box(sections);
					box(sections);
				});
				end(levels);
			}
		});
		property(out, "SamplingInfo", { { "StructProperty", 0 } }, [&](c_writer& info) {
			property(info, "Regions", { { "ArrayProperty", 1 }, { "StructProperty", 0 } }, [&](c_writer& regions) {
				regions.write<uint32_t>(1);
				property(regions, "LODIndex", { { "IntProperty", 0 } }, [](c_writer& value) { value.write<int32_t>(1); });
				property(regions, "MaterialFilters", { { "ArrayProperty", 1 }, { "StructProperty", 0 } }, [&](c_writer& filters) {
					filters.write<uint32_t>(1);
					property(filters, "MaterialName", { { "NameProperty", 0 } }, [&](c_writer& value) { fname(value, "Skin01"); });
					end(filters);
				});
				end(regions);
			});
			property(info, "BuiltData", { { "StructProperty", 0 } }, [&](c_writer& built) {
				property(built, "RegionBuiltData", { { "ArrayProperty", 1 }, { "StructProperty", 0 } }, [](c_writer& value) {
					value.write<uint32_t>(1);
					value.zeros(24);
				}, 8);
				end(built);
			});
			end(info);
		});
		property(out, "bHasVertexColors", { { "BoolProperty", 0 } }, [](c_writer&) {}, 16);
		end(out);
		word(0);
		out.write<uint16_t>(5);
		out.write(std::array<double, 7>{ 0, 0, 80, 60, 20, 80, 100 });
		word(2);
		for (const auto slot : { "Cloth", "Skin01" }) {
			out.write<int32_t>(std::string_view(slot) == "Cloth" ? -2 : -3);
			fname(out, slot);
			word(0); word(1); word(0);
			out.zeros(16);
		}
		word(static_cast<uint32_t>(skeleton.size()));
		for (const auto& joint : skeleton) {
			fname(out, joint.m_name);
			out.write<int32_t>(joint.m_parent);
		}
		word(static_cast<uint32_t>(skeleton.size()));
		for (const auto& joint : skeleton) {
			const auto at = joint.m_parent < 0 ? joint.m_at : joint.m_at - skeleton[joint.m_parent].m_at;
			out.write(std::array<double, 10>{ 0, 0, 0, 1, at[0], at[1], at[2], 1, 1, 1 });
		}
		word(static_cast<uint32_t>(skeleton.size()));
		for (uint32_t i = 0; i < skeleton.size(); ++i) {
			fname(out, skeleton[i].m_name);
			word(i);
		}
		word(1);
		word(2);
		for (int level = 0; level < 2; ++level) {
			out.write<uint16_t>(5);
			word(0); word(1);
			const auto all_bones = [&] {
				word(static_cast<uint32_t>(skeleton.size()));
				for (uint16_t i = 0; i < skeleton.size(); ++i)
					out.write(i);
			};
			all_bones();
			word(2);
			uint32_t vertices = 0, indices = 0;
			c_writer index_data, positions, tangents, uvs, weights, colors;
			for (uint16_t slot = 0; slot < 2; ++slot) {
				const auto shape = geometry(skeleton, slot, true);
				const auto count = static_cast<uint32_t>(shape.m_positions.size());
				out.write<uint16_t>(5);
				out.write(slot);
				word(indices); word(static_cast<uint32_t>(shape.m_triangles.size()));
				word(0); out.write<uint8_t>(0); word(1); word(1);
				word(vertices); word(0);
				all_bones();
				word(count); word(1);
				out.write<int16_t>(-1); out.zeros(16); word(UINT32_MAX);
				word(1); word(0);
				word(count); out.zeros(8 * count);
				word(0);
				for (const auto& t : shape.m_triangles)
					for (const auto v : t)
						index_data.write(static_cast<uint16_t>(v + vertices));
				for (uint32_t i = 0; i < count; ++i) {
					const auto &p = shape.m_positions[i], &n = shape.m_normals[i];
					positions.write(std::array<float, 3>{ static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]) });
					const auto packed = [](double v) { return static_cast<int8_t>(std::lround(v * 127)); };
					tangents.write(std::array<int8_t, 8>{ 127, 0, 0, 127, packed(n[0]), packed(n[1]), packed(n[2]), 127 });
					uvs.zeros(4 * channels[level]);
					weights.write(std::array<uint8_t, 8>{ static_cast<uint8_t>(shape.m_bones[i]), 0, 0, 0, 255, 0, 0, 0 });
					colors.zeros(4);
				}
				vertices += count;
				indices += static_cast<uint32_t>(shape.m_triangles.size() * 3);
			}
			all_bones();
			c_writer buffers;
			const auto number = [&](uint32_t value) { buffers.write(value); };
			const auto add = [&](uint32_t width, uint32_t count, c_writer& data) { number(width); number(count); buffers.add(data.take()); };
			buffers.write<uint16_t>(5);
			buffers.write<uint8_t>(2);
			add(2, indices, index_data);
			number(12); number(vertices);
			add(12, vertices, positions);
			buffers.write<uint16_t>(5);
			number(channels[level]); number(vertices); number(0); number(0);
			add(8, vertices, tangents);
			add(4, channels[level] * vertices, uvs);
			buffers.write<uint16_t>(5);
			for (const uint32_t value : { 0u, 4u, 4 * vertices, vertices, 0u, 0u })
				number(value);
			add(1, 8 * vertices, weights);
			buffers.write<uint16_t>(5);
			number(0); number(4); number(0);
			buffers.write<uint16_t>(5);
			number(4); number(vertices);
			add(4, vertices, colors);
			buffers.zeros(16);
			buffers.write<uint16_t>(0x105);
			word(static_cast<uint32_t>(buffers.size()));
			out.add(buffers.take());
		}
		out.write<uint16_t>(5);
		word(0); word(0);
		const uint64_t place = out.size();
		out.zeros(24 + 28);
		out.write<uint16_t>(0x202);
		word(0);
		const auto content = out.take();

		c_writer package;
		package.zeros(52);
		for (const uint32_t value : { 3u, 522u, 1012u, 0u })
			package.write(value);
		const uint32_t versions[][5] = {
			{ 0x12f88b9f, 0x88754afc, 0xa67cd90c, 0x383abd29, 49 }, { 0x375ec13c, 0x06e448fb, 0xb50084f0, 0x262a717e, 4 },
			{ 0x5579f886, 0x933a4c1f, 0x83ba087b, 0x6361b92f, 2 }, { 0x59da5d52, 0x12324948, 0xb8785978, 0x70b8e98b, 8 },
			{ 0x601d1886, 0xac644f84, 0xaa16d3de, 0x0deac7d6, 135 }, { 0x697dd581, 0xe64f41ab, 0xaa4a51ec, 0xbeb7b628, 119 },
			{ 0xaf43a65d, 0x7fd34947, 0x98733e8e, 0xd9c1bb05, 15 }, { 0xd78a4a00, 0xe8584697, 0xbaa819b5, 0x487d46b4, 18 },
			{ 0xd89b5e42, 0x24bd4d46, 0x8412aca8, 0xdf641779, 51 }, { 0xe4b068ed, 0xf49442e9, 0xa231da0b, 0x2e46bb41, 40 }
		};
		package.write<uint32_t>(10);
		package.write(versions);
		const auto batch = [&](const std::vector<std::string>& texts) {
			uint32_t bytes = 0;
			for (const auto& text : texts)
				bytes += static_cast<uint32_t>(text.size());
			package.write(static_cast<uint32_t>(texts.size()));
			package.write(bytes);
			package.zeros(8 + 8 * texts.size());
			for (const auto& text : texts) {
				package.write(static_cast<uint8_t>(text.size() >> 8));
				package.write(static_cast<uint8_t>(text.size()));
			}
			for (const auto& text : texts)
				package.add(text);
		};
		batch(names);
		package.write<uint64_t>((8 - package.size() % 8) % 8);
		package.align(8);
		package.write<uint64_t>(32);
		package.write(place);
		package.write<int64_t>(-1);
		package.zeros(16);
		const auto offset = [&] { return static_cast<uint32_t>(package.size()); };
		const auto hashes = offset();
		package.write<uint64_t>(1);
		package.write<uint64_t>(2);
		const auto imports = offset();
		constexpr uint64_t mesh_class = 0x42d93e6acfce1861; // /Script/Engine.SkeletalMesh
		package.write(mesh_class);
		package.write<uint64_t>(0x8000000000000000);
		package.write<uint64_t>(0x8000000100000001);
		const auto exports = offset();
		package.write<uint64_t>(0);
		package.write<uint64_t>(content.size());
		package.zeros(8);
		for (const uint64_t value : { UINT64_MAX, mesh_class, UINT64_MAX, UINT64_MAX, uint64_t{ 3 } })
			package.write(value);
		package.write<uint32_t>(11);
		package.zeros(4);
		const auto commands = offset();
		package.zeros(12);
		package.write<uint32_t>(1);
		const auto dependencies = offset();
		package.zeros(12);
		package.write<uint32_t>(2);
		package.zeros(4);
		const auto entries = offset();
		package.write<int32_t>(-2);
		package.write<int32_t>(-3);
		const auto packages = offset();
		batch({ "/Game/Hero/Unit/MI_Cloth", "/Game/Hero/Unit/MI_Skin" });
		package.zeros(8);
		const auto header = offset();
		package.add(content);
		package.write<uint32_t>(0x9e2a83c1);
		const uint32_t summary[] = { 1, header, 1, 0, 0x80000200, header, hashes, imports, exports, commands, dependencies, entries, packages };
		auto bytes = package.take();
		std::memcpy(bytes.data(), summary, sizeof(summary));
		return bytes;
	}

	// what can be changed in the .glb. every text goes into its json as it is
	struct s_glb {
		std::vector<s_joint> m_joints;
		std::vector<s_geometry> m_parts; // the bones of the vertices are numbers in m_joints
		std::vector<std::string> m_materials{ R"({"name":"Coat","doubleSided":true})", R"({"name":"Body Skin"})" };
		std::string m_more; // members of the root
		std::vector<byte_buffer> m_images;
		bool m_normals = true;

		byte_buffer bytes() const {
			c_writer data;
			std::string views, accessors, primitives, nodes, children, joint_list, images, materials;
			const auto join = [](std::string& list, const std::string& item) { list += (list.empty() ? "" : ",") + item; };
			size_t count = 0;
			const auto view = [&](size_t size) {
				join(views, R"({"buffer":0,"byteOffset":)" + std::to_string(data.size() - size) + R"(,"byteLength":)" + std::to_string(size) + "}");
				return std::to_string(std::ranges::count(views, '{') - 1);
			};
			const auto put = [&]<typename type>(const std::vector<type>& values, int component, const char* kind) {
				data.align(4);
				data.list(std::span(values));
				join(accessors, R"({"bufferView":)" + view(values.size() * sizeof(type)) + R"(,"componentType":)" + std::to_string(component) + R"(,"count":)" +
					std::to_string(values.size()) + R"(,"type":")" + kind + R"("})");
				return std::to_string(count++);
			};
			const auto turned = [](const std::vector<vec3>& from, double scale) { // metres, y up
				std::vector<std::array<float, 3>> result;
				for (const auto& v : from)
					result.push_back({ static_cast<float>(v[0] * scale), static_cast<float>(v[2] * scale), static_cast<float>(v[1] * scale) });
				return result;
			};
			for (size_t i = 0; i < m_parts.size(); ++i) {
				const auto& part = m_parts[i];
				std::vector<std::array<uint16_t, 4>> bones;
				for (const auto bone : part.m_bones)
					bones.push_back({ static_cast<uint16_t>(bone), 0, 0, 0 });
				std::vector<std::array<float, 2>> uvs;
				for (const auto& uv : part.m_uvs)
					uvs.push_back({ static_cast<float>(uv[0]), static_cast<float>(uv[1]) });
				std::vector<uint32_t> indices;
				for (const auto& t : part.m_triangles)
					indices.insert(indices.end(), t.begin(), t.end());
				join(primitives, R"({"attributes":{"POSITION":)" + put(turned(part.m_positions, .01), 5126, "VEC3") +
					(m_normals ? R"(,"NORMAL":)" + put(turned(part.m_normals, 1), 5126, "VEC3") : "") + R"(,"TEXCOORD_0":)" + put(uvs, 5126, "VEC2") +
					R"(,"JOINTS_0":)" + put(bones, 5123, "VEC4") + R"(,"WEIGHTS_0":)" + put(std::vector(bones.size(), std::array<float, 4>{ 1 }), 5126, "VEC4") +
					R"(},"indices":)" + put(indices, 5125, "SCALAR") + R"(,"material":)" + std::to_string(i) + "}");
			}
			std::vector<std::array<float, 16>> binds;
			for (size_t i = 0; i < m_joints.size(); ++i) {
				const auto& joint = m_joints[i];
				const auto at = joint.m_at * .01, from = joint.m_parent < 0 ? vec3{} : m_joints[joint.m_parent].m_at * .01;
				binds.push_back({ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, static_cast<float>(-at[0]), static_cast<float>(-at[2]), static_cast<float>(-at[1]), 1 });
				std::string below;
				for (size_t k = 0; k < m_joints.size(); ++k)
					if (m_joints[k].m_parent == static_cast<int>(i))
						join(below, std::to_string(k));
				join(nodes, R"({"name":")" + joint.m_name + R"(","translation":[)" + std::to_string(at[0] - from[0]) + "," + std::to_string(at[2] - from[2]) + "," +
					std::to_string(at[1] - from[1]) + "]" + (below.empty() ? "" : R"(,"children":[)" + below + "]") + "}");
				join(joint_list, std::to_string(i));
			}
			join(nodes, R"({"mesh":0,"skin":0})");
			const auto inverse = put(binds, 5126, "MAT4");
			for (const auto& image : m_images) {
				data.align(4);
				data.add(image);
				join(images, R"({"bufferView":)" + view(image.size()) + "}");
			}
			for (const auto& material : m_materials)
				join(materials, material);
			data.align(4);
			auto json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(data.size()) + R"(}],"bufferViews":[)" + views + R"(],"accessors":[)" +
				accessors + R"(],"meshes":[{"name":"figure","primitives":[)" + primitives + R"(]}],"nodes":[)" + nodes + R"(],"skins":[{"joints":[)" + joint_list +
				R"(],"inverseBindMatrices":)" + inverse + R"(}],"materials":[)" + materials + "]" + (images.empty() ? "" : R"(,"images":[)" + images + "]") +
				(m_more.empty() ? "" : "," + m_more) + "}";
			json.resize((json.size() + 3) / 4 * 4, ' ');
			c_writer file;
			for (const uint32_t value : { 0x46546c67u, 2u, static_cast<uint32_t>(28 + json.size() + data.size()), static_cast<uint32_t>(json.size()), 0x4e4f534au })
				file.write(value);
			file.add(json);
			file.write(static_cast<uint32_t>(data.size()));
			file.write<uint32_t>(0x004e4942);
			file.add(data.take());
			return file.take();
		}
	};

	// in T-pose, with the names of a well known auto-rigger and without the game's helper bones
	inline s_glb figure() {
		static const std::map<std::string, std::string> words{ { "clavicle", "Shoulder" }, { "upperarm", "Arm" }, { "lowerarm", "ForeArm" }, { "hand", "Hand" },
			{ "thigh", "UpLeg" }, { "calf", "Leg" }, { "foot", "Foot" }, { "ball", "ToeBase" } };
		s_glb result;
		result.m_joints = joints(true);
		for (uint32_t i = 0; i < 2; ++i)
			result.m_parts.push_back(geometry(result.m_joints, i, false));
		for (auto& joint : result.m_joints) {
			auto& name = joint.m_name;
			if (!name.ends_with("_l") && !name.ends_with("_r")) {
				name = name.starts_with("dyn") ? "Tail" : name == "pelvis" ? "Hips" : name == "neck_01" ? "Neck" : name == "head" ? "Head" : "Spine" + name.substr(7);
			} else {
				const std::string side = name.back() == 'l' ? "Left" : "Right";
				auto base = name.substr(0, name.size() - 2);
				if (const auto known = words.find(base); known != words.end())
					name = side + known->second;
				else if (base.find("twist") != base.npos)
					name = side + "ForeArmRoll";
				else
					name = side + "Hand" + static_cast<char>(base[0] - 'a' + 'A') + base.substr(1, base.size() - 4) + base.back();
			}
			name = "mixamorig:" + name;
		}
		return result;
	}
}
