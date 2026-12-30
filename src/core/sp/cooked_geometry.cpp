// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/cooked_geometry.h"

#include <Windows.h>
#include <iterator>
#include <cmath>
#include <set>

#include "core/build/guard.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"

namespace rt_meshtool::sp {
	namespace {
		using point = std::array<float, 3>;
		constexpr uint64_t most_bytes = 64ull << 20;
		constexpr uint32_t most_vertices = 512 << 10, most_triangles = 512 << 10;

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

		// UE 5.4 tagged properties alone don't specify the native material, section and vertex layouts.
		void versions(byte_view header) {
			using guid = std::array<uint32_t, 4>;
			struct s_version { guid m_id; uint32_t m_value; };
			constexpr s_version required[] = {
				{ { 0x375ec13c, 0x06e448fb, 0xb50084f0, 0x262a717e }, 4 }, // core
				{ { 0xe4b068ed, 0xf49442e9, 0xa231da0b, 0x2e46bb41 }, 40 }, // editor
				{ { 0x12f88b9f, 0x88754afc, 0xa67cd90c, 0x383abd29 }, 49 }, // rendering
				{ { 0xd78a4a00, 0xe8584697, 0xbaa819b5, 0x487d46b4 }, 18 }, // skeletal mesh
				{ { 0x5579f886, 0x933a4c1f, 0x83ba087b, 0x6361b92f }, 2 }, // recompute tangent
				{ { 0xaf43a65d, 0x7fd34947, 0x98733e8e, 0xd9c1bb05 }, 15 }, // animation
				{ { 0x601d1886, 0xac644f84, 0xaa16d3de, 0x0deac7d6 }, 135 }, // Fortnite main
				{ { 0x697dd581, 0xe64f41ab, 0xaa4a51ec, 0xbeb7b628 }, 119 }, // UE5 main
				{ { 0xd89b5e42, 0x24bd4d46, 0x8412aca8, 0xdf641779 }, 51 }, // UE5 release
				{ { 0x59da5d52, 0x12324948, 0xb8785978, 0x70b8e98b }, 8 } // UE5 special project
			};
			c_reader in(header);
			supported(in.read<uint32_t>() == 1, "expected a versioned Zen package");
			in.skip(48 + 12); // rest of Zen summary and three version numbers checked by read_zen
			supported(!in.read<uint32_t>(), "unsupported licensee serialization");
			const auto count = in.read<uint32_t>();
			supported(count <= 256, "too many Zen custom versions");
			bool found[std::size(required)]{};
			for (uint32_t i = 0; i < count; ++i) {
				const auto id = in.read<guid>();
				const auto value = in.read<uint32_t>();
				for (size_t j = 0; j < std::size(required); ++j) {
					if (id == required[j].m_id) {
						valid(!found[j], "duplicate skeletal mesh version");
						supported(value == required[j].m_value, "unsupported skeletal mesh version");
						found[j] = true;
					}
				}
			}
			for (bool present : found)
				supported(present, "missing skeletal mesh version");
		}

		bool flag(c_reader& in) {
			const auto value = in.read<uint32_t>();
			valid(value <= 1, "invalid skeletal mesh flag");
			return value != 0;
		}

		struct s_fname {
			uint32_t m_index, m_number;
			bool operator==(const s_fname&) const = default;
		};
		static_assert(sizeof(s_fname) == 8);

		s_fname name(c_reader& in, const s_zen_package& package) {
			const auto id = in.read<s_fname>();
			valid(id.m_index < package.m_names.size() && id.m_number <= INT32_MAX, "invalid skeletal mesh name");
			return id;
		}

		std::string rig_name(s_fname id, const s_zen_package& package, std::set<std::string>& used) {
			auto text = package.m_names[id.m_index];
			if (id.m_number)
				text += "_" + std::to_string(id.m_number - 1);
			const auto folded = lower_case(text);
			supported(!trimmed(text).empty() && folded != "none" && used.insert(folded).second, "missing or ambiguous rig name");
			return text;
		}

		bool properties(c_reader& in, const s_zen_package& package) {
			supported(!in.read<uint8_t>(), "extended object serialization is not supported");
			bool colors = false, has_colors_tag = false;
			for (unsigned tags = 0; ; ++tags) {
				supported(tags < 4096, "too many skeletal mesh properties");
				const auto index = in.read<uint32_t>();
				valid(index < package.m_names.size() && !in.read<uint32_t>(), "invalid skeletal mesh property name");
				const auto& key = package.m_names[index];
				if (key == "None")
					break;
				// FPropertyTypeName is a preorder tree, each node declaring its child count.
				uint32_t type = 0, pending = 1;
				for (unsigned nodes = 0; pending; ++nodes) {
					supported(nodes < 64, "skeletal mesh property type too complex");
					const auto id = name(in, package);
					const auto children = in.read<uint32_t>();
					valid(children <= 64, "invalid skeletal mesh property type");
					if (!nodes)
						type = id.m_index;
					pending = pending - 1 + children;
				}
				const auto size = in.read<uint32_t>();
				const auto flags = in.read<uint8_t>();
				supported(!(flags & ~0x18), "unsupported skeletal mesh property flags");
				const bool boolean = package.m_names[type] == "BoolProperty";
				valid(boolean ? !size : !(flags & 0x10), "invalid skeletal mesh property value");
				if (key == "bHasVertexColors") {
					valid(boolean && !has_colors_tag, "invalid vertex color property");
					has_colors_tag = true;
					colors = (flags & 0x10) != 0;
				}
				in.skip(size);
			}
			supported(!flag(in), "object GUIDs are not supported");
			return colors;
		}

		bool class_stripped(c_reader& in) {
			supported(in.read<uint8_t>() == 5, "unsupported cooked mesh strip flags");
			const auto bits = in.read<uint8_t>();
			supported(bits <= 1, "unsupported cooked mesh class strip flags");
			return bits != 0;
		}

		void strip_flags(c_reader& in) {
			supported(!class_stripped(in), "stripped mesh data is not supported");
		}

		uint32_t materials(c_reader& in, const s_zen_package& package, s_rig* rig) {
			strip_flags(in);
			for (int i = 0; i < 7; ++i) {
				const auto value = in.read<double>();
				valid(std::isfinite(value) && (i < 3 || value >= 0), "invalid mesh bounds");
			}
			const auto count = in.read<uint32_t>();
			supported(count && count <= 256, "unsupported skeletal material count");
			std::set<std::string> used;
			if (rig)
				rig->m_slots.reserve(count);
			for (uint32_t i = 0; i < count; ++i) {
				in.skip(4); // material import, never followed
				const auto slot = name(in, package);
				if (rig)
					rig->m_slots.push_back(rig_name(slot, package, used));
				supported(!flag(in), "editor material names are not supported");
				flag(in);
				flag(in);
				in.skip(4 * sizeof(float)); // per-channel UV densities
			}
			return count;
		}

		uint32_t skeleton(c_reader& in, const s_zen_package& package, s_rig* rig) {
			const auto count = in.read<uint32_t>();
			supported(count && count <= 4096, "unsupported reference bone count");
			std::vector<s_fname> names(count);
			std::set<std::string> used;
			if (rig)
				rig->m_bones.reserve(count);
			for (uint32_t i = 0; i < count; ++i) {
				names[i] = name(in, package);
				const auto parent = in.read<int32_t>();
				valid(i ? parent >= 0 && static_cast<uint32_t>(parent) < i : parent == -1, "invalid bone hierarchy");
				if (rig)
					rig->m_bones.push_back({ rig_name(names[i], package, used), parent });
			}
			valid(in.read<uint32_t>() == count, "invalid reference pose count");
			for (uint32_t i = 0; i < count * 10; ++i)
				valid(std::isfinite(in.read<double>()), "nonfinite reference pose");
			valid(in.read<uint32_t>() == count, "invalid bone map size");
			for (uint32_t i = 0; i < count; ++i) {
				const auto key = name(in, package);
				const auto index = in.read<uint32_t>();
				valid(index < count && names[index] == key, "invalid bone map entry");
				names[index].m_index = UINT32_MAX;
			}
			return count;
		}

		uint32_t bone_list(c_reader& in, uint32_t bones) {
			const auto count = in.read<uint32_t>();
			valid(count && count <= bones, "invalid LOD bone count");
			for (uint32_t i = 0; i < count; ++i)
				valid(in.read<uint16_t>() < bones, "invalid LOD bone reference");
			return count;
		}

		struct s_section {
			uint32_t m_first, m_vertices, m_triangles, m_bones;
		};

		struct s_lod {
			std::vector<s_section> m_sections;
			uint32_t m_vertices = 0, m_triangles = 0;
		};

		s_lod sections(c_reader& in, uint32_t slots, uint32_t bones, std::stop_token cancel) {
			strip_flags(in);
			supported(!flag(in) && flag(in), "expected an inline non-stripped skeletal LOD");
			bone_list(in, bones);
			const auto count = in.read<uint32_t>();
			supported(count && count <= 256, "unsupported LOD section count");
			s_lod lod;
			for (uint32_t i = 0; i < count; ++i) {
				check_stop(cancel);
				const bool stripped = class_stripped(in);
				valid(in.read<uint16_t>() < slots && in.read<uint32_t>() == 3 * lod.m_triangles, "invalid mesh section start");
				const auto triangles = in.read<uint32_t>();
				flag(in); // recompute tangents
				valid(in.read<uint8_t>() <= 4, "invalid tangent mask channel");
				flag(in); // cast shadow
				flag(in); // visible in ray tracing
				valid(in.read<uint32_t>() == lod.m_vertices, "noncontiguous section vertices");
				supported(!in.read<uint32_t>(), "cloth mappings are not supported");
				const auto mapped = bone_list(in, bones);
				const auto vertices = in.read<uint32_t>();
				supported(vertices >= 3 && vertices <= most_vertices - lod.m_vertices && triangles && triangles <= most_triangles - lod.m_triangles,
					"skeletal mesh exceeds preview limits or has an empty section");
				const auto influences = in.read<uint32_t>();
				supported(mapped <= 256 && influences && influences <= 4, "unsupported skin influence layout");
				supported(in.read<int16_t>() == -1, "cloth sections are not supported");
				in.skip(16); // clothing asset GUID
				supported(in.read<int32_t>() == -1, "cloth LODs are not supported");
				if (!stripped) {
					const auto duplicates = in.read<uint32_t>();
					valid(duplicates <= in.left() / 4, "invalid duplicate vertex count");
					in.skip(duplicates * 4);
					valid(in.read<uint32_t>() == vertices, "invalid duplicate vertex ranges");
					in.skip(vertices * 8);
				}
				supported(!flag(in), "disabled mesh sections are not supported");
				lod.m_sections.push_back({ lod.m_vertices, vertices, triangles, mapped });
				lod.m_vertices += vertices;
				lod.m_triangles += triangles;
			}
			bone_list(in, bones);
			return lod;
		}

		byte_view bulk(c_reader& in, uint32_t stride, uint32_t count) {
			valid(in.read<uint32_t>() == stride && in.read<uint32_t>() == count, "inconsistent skeletal mesh buffer dimensions");
			return in.view(size_t{ stride } * count);
		}

		float half_uv(c_reader& in) {
			const auto bits = in.read<uint16_t>();
			const int exponent = (bits >> 10) & 31;
			valid(exponent != 31, "nonfinite skeletal mesh UV");
			const int significand = (bits & 1023) + (exponent ? 1024 : 0);
			return std::ldexp(static_cast<float>(bits & 0x8000 ? -significand : significand), exponent ? exponent - 25 : -24);
		}

		point normal(c_reader& tangents) {
			tangents.skip(4); // packed tangent X precedes tangent Z
			const auto x = tangents.read<int8_t>(), y = tangents.read<int8_t>(), z = tangents.read<int8_t>();
			tangents.skip(1);
			const auto length = std::sqrt(static_cast<float>(x * x + y * y + z * z));
			// Packed normals can exceed 129 before normalization (observed squared length 16685).
			valid(length >= 125 && length <= 129.25f, "invalid skeletal mesh normal");
			return { x / length, z / length, y / length };
		}

		bool drawable(const point& a, const point& b, const point& c) {
			double u[3], v[3];
			for (int i = 0; i < 3; ++i) {
				u[i] = static_cast<double>(b[i]) - a[i];
				v[i] = static_cast<double>(c[i]) - a[i];
			}
			return u[1] * v[2] != u[2] * v[1] || u[0] * v[2] != u[2] * v[0] || u[0] * v[1] != u[1] * v[0];
		}

		std::vector<s_figure_shape> geometry(c_reader& in, const s_lod& lod, std::stop_token cancel) {
			strip_flags(in);
			const auto width = in.read<uint8_t>();
			supported(width == 2 || width == 4, "unsupported index width");
			c_reader indices(bulk(in, width, 3 * lod.m_triangles));
			valid(in.read<uint32_t>() == 12 && in.read<uint32_t>() == lod.m_vertices, "invalid position buffer");
			c_reader positions(bulk(in, 12, lod.m_vertices));
			strip_flags(in);
			const auto channels = in.read<uint32_t>();
			supported(channels && channels <= 8, "unsupported skeletal mesh UV count");
			valid(in.read<uint32_t>() == lod.m_vertices, "invalid static vertex count");
			const auto full = flag(in);
			supported(!flag(in), "high precision tangents are not supported");
			c_reader tangents(bulk(in, 8, lod.m_vertices));
			c_reader uvs(bulk(in, full ? 8 : 4, channels * lod.m_vertices));

			// Each section owns a disjoint vertex range. draw_card turns the full shape once per piece.
			std::vector<s_figure_shape> shapes;
			for (const auto& section : lod.m_sections) {
				auto& shape = shapes.emplace_back();
				shape.m_positions.reserve(section.m_vertices);
				shape.m_normals.reserve(section.m_vertices);
				shape.m_uvs.reserve(section.m_vertices);
				for (uint32_t i = 0; i < section.m_vertices; ++i) {
					if (i % 4096 == 0)
						check_stop(cancel);
					const auto p = positions.read<point>();
					for (float value : p)
						valid(std::isfinite(value) && std::abs(value) <= 1000000, "invalid skeletal mesh position");
					// Reference positions are already in mesh space. This character convention faces +Y, with +Z up.
					shape.m_positions.push_back({ p[0] / 100, p[2] / 100, p[1] / 100 });
					shape.m_normals.push_back(normal(tangents));
					for (uint32_t channel = 0; channel < channels; ++channel) {
						std::array<float, 2> uv;
						for (float& value : uv) {
							value = full ? uvs.read<float>() : half_uv(uvs);
							valid(std::isfinite(value) && std::abs(value) <= 65536, "invalid skeletal mesh UV");
						}
						if (!channel)
							shape.m_uvs.push_back(uv);
					}
				}
				auto& faces = shape.m_pieces.emplace_back().m_indices;
				faces.reserve(section.m_triangles * 3);
				bool visible = false;
				for (uint32_t i = 0; i < section.m_triangles; ++i) {
					if (i % 4096 == 0)
						check_stop(cancel);
					uint32_t face[3];
					for (auto& index : face) {
						const auto raw = width == 2 ? indices.read<uint16_t>() : indices.read<uint32_t>();
						valid(raw >= section.m_first && raw - section.m_first < section.m_vertices, "mesh index outside its section");
						index = raw - section.m_first;
					}
					faces.insert(faces.end(), { face[0], face[1], face[2] });
					visible |= drawable(shape.m_positions[face[0]], shape.m_positions[face[1]], shape.m_positions[face[2]]);
				}
				valid(visible, "mesh section has no drawable triangles");
			}
			return shapes;
		}

		void skin(c_reader& in, const s_lod& lod, bool colors, std::stop_token cancel) {
			strip_flags(in);
			supported(!flag(in) && in.read<uint32_t>() == 4, "expected four fixed skin weights per vertex");
			valid(in.read<uint32_t>() == 4 * lod.m_vertices && in.read<uint32_t>() == lod.m_vertices, "invalid skin weight count");
			supported(!flag(in) && !flag(in), "expected byte bone indices and weights");
			c_reader weights(bulk(in, 1, 8 * lod.m_vertices));
			for (const auto& section : lod.m_sections) {
				for (uint32_t i = 0; i < section.m_vertices; ++i) {
					if (i % 4096 == 0)
						check_stop(cancel);
					for (const auto index : weights.view(4))
						valid(index < section.m_bones, "invalid skin bone index");
					const auto w = weights.view(4);
					valid(w[0] + w[1] + w[2] + w[3] == 255, "invalid skin weight sum");
				}
			}
			strip_flags(in);
			valid(!in.read<uint32_t>(), "unexpected skin lookup");
			bulk(in, 4, 0);
			if (colors) {
				strip_flags(in);
				valid(in.read<uint32_t>() == 4 && in.read<uint32_t>() == lod.m_vertices, "invalid color vertex count");
				bulk(in, 4, lod.m_vertices);
			}
			// Empty skin profiles, ray tracing data, compressed morphs and vertex attributes; stripped half edges.
			for (int i = 0; i < 4; ++i)
				supported(!in.read<uint32_t>(), "additional LOD render data is not supported");
			supported(class_stripped(in) && !in.left(), "unexpected LOD render data");
		}

		struct s_mesh_header {
			bool m_colors;
			uint32_t m_slots, m_bones, m_lods;
		};

		s_mesh_header mesh_header(c_reader& in, const s_zen_package& package, s_rig* rig) {
			supported(package.m_package_flags == 0x80000200 && !package.m_external_bulk && package.m_skeletal_ranges.size() == 1,
				"expected one self-contained tagged skeletal mesh");
			versions(in.view(package.m_header_size));
			const auto [offset, size] = package.m_skeletal_ranges.front();
			in.skip(offset);
			in = c_reader(in.view(size));
			const bool colors = properties(in, package);
			const auto slots = materials(in, package, rig);
			const auto bones = skeleton(in, package, rig);
			supported(flag(in), "expected cooked skeletal render data");
			const auto count = in.read<uint32_t>();
			supported(count && count <= 8, "unsupported skeletal mesh LOD count");
			return { colors, slots, bones, count };
		}

		std::vector<s_figure_shape> preview(byte_view bytes, std::stop_token cancel) {
			const auto package = read_zen(bytes, true);
			check_stop(cancel);
			c_reader in(bytes);
			const auto [colors, slots, bones, count] = mesh_header(in, package, nullptr);
			std::vector<s_figure_shape> result;
			for (uint32_t i = 0; i < count; ++i) {
				const auto lod = sections(in, slots, bones, cancel);
				const auto length = in.read<uint32_t>();
				valid(length && length <= in.left(), "invalid LOD buffer size");
				c_reader stream(in.view(length));
				if (!i) {
					result = geometry(stream, lod, cancel);
					skin(stream, lod, colors, cancel);
				}
			}
			// Later streams and post-LOD resources are not needed to preview LOD0.
			check_stop(cancel);
			return result;
		}
	}

	s_rig read_cooked_rig(byte_view bytes, const s_zen_package& package) {
		c_reader in(bytes);
		s_rig rig;
		mesh_header(in, package, &rig);
		return rig;
	}

	std::vector<s_figure_shape> read_cooked_geometry(const std::filesystem::path& path, std::stop_token cancel) {
		check_stop(cancel);
		const auto root = path.root_name().native();
		const auto extension = lower_case(mod_files::shown(path.extension()));
		supported((root.empty() || (root.size() == 2 && root[1] == L':' && path.is_absolute())) &&
			path.native().find(L'\0') == std::wstring::npos && path.relative_path().native().find(L':') == std::wstring::npos &&
			(extension == ".uasset" || extension == ".zen"), "expected a local cooked .uasset or .zen file");
		std::error_code error;
		const auto file = std::filesystem::absolute(path, error).lexically_normal();
		supported(!error && file.root_name().native().size() == 2, "expected a local cooked mesh path");
		const auto drive = GetDriveTypeW(file.root_path().c_str());
		supported(drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK, "cooked mesh must be on a local drive");
		s_problem problem;
		const auto data = mod_files::read(file.root_path(), file.relative_path(), most_bytes, problem);
		if (!data)
			refuse_data("cannot read a regular cooked mesh file of at most 64 MB", problem.m_kind);
		return read_cooked_geometry(*data, cancel);
	}

	std::vector<s_figure_shape> read_cooked_geometry(byte_view bytes, std::stop_token cancel) {
		check_stop(cancel);
		supported(bytes.size() <= most_bytes, "cooked mesh exceeds the 64 MB preview limit");
		try {
			return preview(bytes, cancel);
		} catch (const c_data_error& failure) {
			if (failure.kind() == problem_kind::game_unreadable)
				refuse_data("truncated or invalid Zen skeletal mesh", problem_kind::file_damaged);
			throw;
		}
	}
}
