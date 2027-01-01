// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_mesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>

#include "core/sp/cooked_geometry.h"
#include "core/sp/zen.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint16_t plain = 5;            // strip flags: nothing left out but what is for the editor
		constexpr uint16_t no_half_edges = 0x105; // and a class of data of its own
		constexpr size_t row_size = 72, place_in_tail = 10;
		constexpr double least_area = 1e-8;

		void supported(bool ok, const char* why) {
			if (!ok)
				refuse_data(why, problem_kind::not_supported);
		}

		uint16_t half_bits(double value) {
			const double size = (std::min)(std::abs(value), 65504.);
			const uint16_t sign = std::signbit(value) ? 0x8000 : 0;
			if (size < 0x1p-14)
				return static_cast<uint16_t>(sign | static_cast<int>(std::nearbyint(size * 0x1p24)));
			const int exponent = std::ilogb(size);
			return static_cast<uint16_t>(sign | (((exponent + 15) << 10) + static_cast<int>(std::nearbyint(std::ldexp(size, 10 - exponent))) - 1024));
		}

		float half_value(uint16_t bits) {
			const int exponent = bits >> 10 & 31, digits = (bits & 1023) + (exponent ? 1024 : 0);
			require_data(exponent != 31, "nonfinite UV in the game's body");
			return std::ldexp(static_cast<float>(bits & 0x8000 ? -digits : digits), exponent ? exponent - 25 : -24);
		}

		template <typename type>
		std::vector<type> read_bulk(c_reader& in, size_t count) {
			require_data(in.read<uint32_t>() == sizeof(type) && in.read<uint32_t>() == count, "inconsistent buffer in the game's body");
			return in.list<type>(count);
		}

		template <typename type>
		void write_list(c_writer& out, const std::vector<type>& values) {
			out.write(static_cast<uint32_t>(values.size()));
			out.list(std::span(values));
		}

		template <typename type>
		void write_bulk(c_writer& out, const std::vector<type>& values) {
			out.write(static_cast<uint32_t>(sizeof(type)));
			write_list(out, values);
		}

		void expect(c_reader& in, uint32_t value, const char* why) {
			supported(in.read<uint32_t>() == value, why);
		}

		vec3 wide(const std::array<float, 3>& v) { return { v[0], v[1], v[2] }; }

		// a sum like numpy makes it, so that the result is the same as that of the converter's python model
		double sum_of(const double* values, size_t count) {
			if (count < 8)
				return std::accumulate(values, values + count, 0.);
			if (count <= 128) {
				double r[8];
				std::copy_n(values, 8, r);
				size_t i = 8;
				for (; i < count - count % 8; i += 8)
					for (size_t k = 0; k < 8; ++k)
						r[k] += values[i + k];
				double result = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
				for (; i < count; ++i)
					result += values[i];
				return result;
			}
			const size_t half = count / 2 - count / 2 % 8;
			return sum_of(values, half) + sum_of(values + half, count - half);
		}

		struct s_sampler {
			std::vector<float> m_chances;
			std::vector<int32_t> m_others;
			float m_total = 0;
		};

		// FWeightedRandomSampler: Vose's alias method over the areas of triangles, in the same order of steps as the engine
		s_sampler area_sampler(const std::vector<float>& areas) {
			s_sampler result;
			for (const auto area : areas)
				result.m_total += area;
			const auto count = static_cast<int32_t>(areas.size());
			const float scale = result.m_total != 0 ? static_cast<float>(count) / result.m_total : 0.f;
			std::vector<float> left;
			for (const auto area : areas)
				left.push_back(area * scale);
			result.m_chances.assign(areas.size(), 1.f);
			result.m_others.resize(areas.size());
			std::iota(result.m_others.begin(), result.m_others.end(), 0);
			std::vector<int32_t> small, large;
			for (auto i = count; i-- > 0;)
				(left[static_cast<size_t>(i)] < 1 ? small : large).push_back(i);
			while (!small.empty() && !large.empty()) {
				const auto i = static_cast<size_t>(small.back()), j = static_cast<size_t>(large.back());
				small.pop_back();
				large.pop_back();
				result.m_chances[i] = left[i];
				result.m_others[i] = static_cast<int32_t>(j);
				left[j] = left[j] + left[i] - 1.f;
				(left[j] < 1 ? small : large).push_back(static_cast<int32_t>(j));
			}
			return result;
		}

		// where the bulk map of a checked zen package has its entries
		size_t bulk_map(byte_view package) {
			c_reader in(package, 52);
			if (c_reader(package).read<uint32_t>()) {
				in.skip(16);
				in.skip(size_t{ in.read<uint32_t>() } * 20);
			}
			if (const size_t count = in.read<uint32_t>()) {
				const size_t bytes = in.read<uint32_t>();
				in.skip(8 + count * 10 + bytes);
			}
			in.skip(8);
			in.align(8);
			supported(in.read<uint64_t>() == 32, "the game's body has more than one piece of bulk data");
			return in.position();
		}
	}

	float stored_uv(double value, bool full) {
		return full ? static_cast<float>(value) : half_value(half_bits(value));
	}

	c_cooked_mesh::c_cooked_mesh(byte_view package) {
		auto zen = read_zen(package, true);
		const auto rig = read_cooked_rig(package, zen); // checks the versions of the format too
		m_package = zen.m_package;
		m_names = std::move(zen.m_names);

		c_reader summary(package, 28);
		const auto imports = summary.read<uint32_t>(), exports = summary.read<uint32_t>(), end = summary.read<uint32_t>();
		const auto [offset, size] = zen.m_skeletal_ranges.front();
		for (m_export_row = exports; m_export_row < end; m_export_row += row_size)
			if (c_reader row(package, m_export_row); row.read<uint64_t>() == offset && row.read<uint64_t>() == size)
				break;
		require_data(m_export_row < end, "the game's body has no export");
		const auto start = zen.m_header_size + static_cast<size_t>(offset);
		m_size = size;
		m_before.assign(package.begin(), package.begin() + static_cast<ptrdiff_t>(start));
		m_after.assign(package.begin() + static_cast<ptrdiff_t>(start + size), package.end());
		m_bulk_entry = bulk_map(package);

		c_reader in(package.subspan(start, size));
		in.skip(1);
		m_properties = read_properties(in);
		expect(in, 0, "object GUIDs are not supported");
		in.skip(2);
		m_bounds = in.read<std::array<double, 7>>();
		read_slots(in, package, imports, zen.m_imports);
		const auto bones = in.position();
		std::vector<std::string> names;
		for (const auto& bone : rig.m_bones)
			names.push_back(bone.m_name);
		read_skeleton(in, names);
		expect(in, 1, "expected cooked skeletal render data");
		const auto raw = package.subspan(start + bones, in.position() - bones);
		m_bones.assign(raw.begin(), raw.end());

		const auto colors = std::ranges::find(m_properties.m_items, "bHasVertexColors", [&](const s_property& each) { return text(each); });
		m_colors = colors != m_properties.m_items.end() && (colors->m_flags & 0x10);
		const auto count = in.read<uint32_t>();
		supported(count && count <= 8, "unsupported number of LODs in the game's body");
		for (uint32_t i = 0; i < count; ++i)
			m_lods.push_back(read_lod(in));

		// nanite without content, then how many LODs are inline. one entry of the bulk map points into it
		m_bulk_place = in.position() + place_in_tail;
		const auto tail = in.view(in.left());
		m_tail.assign(tail.begin(), tail.end());
		c_reader nanite(tail, place_in_tail);
		for (int i = 0; i < 6; ++i)
			expect(nanite, 0, "a body with Nanite data is not supported");
		c_reader entry(package, m_bulk_entry);
		require_data(entry.read<uint64_t>() == m_bulk_place, "the bulk data of the game's body lies in an unexpected place");
		entry.skip(8);
		require_data(!entry.read<uint64_t>(), "the bulk data of the game's body is not empty");
	}

	c_cooked_mesh::s_properties c_cooked_mesh::read_properties(c_reader& in) const {
		s_properties result;
		for (;;) {
			const auto name = in.read<std::array<uint32_t, 2>>();
			require_data(name[0] < m_names.size(), "invalid property name in the game's body");
			if (m_names[name[0]] == "None" && !name[1]) {
				result.m_end = name;
				return result;
			}
			supported(result.m_items.size() < 4096, "too many properties in the game's body");
			auto& item = result.m_items.emplace_back();
			item.m_name = name;
			for (uint32_t pending = 1; pending;) {
				supported(item.m_type.size() < 64, "a property of the game's body is too complex");
				const auto& node = item.m_type.emplace_back(in.read<std::array<uint32_t, 3>>());
				require_data(node[0] < m_names.size() && node[2] <= 64, "invalid property type in the game's body");
				pending = pending - 1 + node[2];
			}
			const auto size = in.read<uint32_t>();
			item.m_flags = in.read<uint8_t>();
			supported(!(item.m_flags & ~0x1b), "unsupported property flags in the game's body");
			const auto more = in.view((item.m_flags & 1 ? 4 : 0) + (item.m_flags & 2 ? 16 : 0));
			item.m_more.assign(more.begin(), more.end());
			const auto value = in.view(size);
			item.m_value.assign(value.begin(), value.end());
		}
	}

	void c_cooked_mesh::write_properties(c_writer& out, const s_properties& properties) {
		for (const auto& item : properties.m_items) {
			out.write(item.m_name);
			out.list(std::span(item.m_type));
			out.write(static_cast<uint32_t>(item.m_value.size()));
			out.write(item.m_flags);
			out.add(item.m_more);
			out.add(item.m_value);
		}
		out.write(properties.m_end);
	}

	// an array of structures
	std::vector<c_cooked_mesh::s_properties> c_cooked_mesh::read_list(byte_view value) const {
		c_reader in(value);
		const size_t count = in.read<uint32_t>();
		require_data(count <= in.left() / 8, "invalid list in the properties of the game's body");
		std::vector<s_properties> result;
		for (size_t i = 0; i < count; ++i)
			result.push_back(read_properties(in));
		require_data(!in.left(), "invalid list in the properties of the game's body");
		return result;
	}

	byte_buffer c_cooked_mesh::written_list(const std::vector<s_properties>& list) {
		c_writer out;
		out.write(static_cast<uint32_t>(list.size()));
		for (const auto& each : list)
			write_properties(out, each);
		return out.take();
	}

	c_cooked_mesh::s_property* c_cooked_mesh::find(s_properties& properties, std::string_view name) const {
		const auto found = std::ranges::find(properties.m_items, name, [&](const s_property& each) -> const std::string& { return text(each); });
		return found == properties.m_items.end() ? nullptr : &*found;
	}

	void c_cooked_mesh::read_slots(c_reader& in, byte_view package, uint32_t imports, const std::vector<std::string>& packages) {
		const auto count = in.read<uint32_t>();
		supported(count && count <= 256, "unsupported number of materials in the game's body");
		for (uint32_t i = 0; i < count; ++i) {
			auto& slot = m_slots.emplace_back();
			slot.m_object = in.read<int32_t>();
			slot.m_name = in.read<std::array<uint32_t, 2>>();
			slot.m_flags = in.read<std::array<uint32_t, 3>>();
			slot.m_density = in.read<std::array<float, 4>>();
			require_data(slot.m_name[0] < m_names.size(), "invalid material slot in the game's body");
			slot.m_text = m_names[slot.m_name[0]];
			if (slot.m_name[1])
				slot.m_text += "_" + std::to_string(slot.m_name[1] - 1);
			if (slot.m_object < 0) {
				const auto import = c_reader(package, imports + 8 * static_cast<size_t>(-(slot.m_object + 1))).read<uint64_t>();
				if (const auto index = static_cast<size_t>(import >> 32 & 0x3fffffff); import >> 62 == 2 && index < packages.size())
					slot.m_package = packages[index];
			}
		}
	}

	void c_cooked_mesh::read_skeleton(c_reader& in, const std::vector<std::string>& names) {
		m_skeleton.m_names = names;
		const auto count = in.read<uint32_t>();
		require_data(count == names.size(), "inconsistent bones in the game's body");
		for (uint32_t i = 0; i < count; ++i) {
			in.skip(8);
			m_skeleton.m_parents.push_back(in.read<int32_t>());
		}
		in.skip(4);
		std::vector<s_affine> world;
		for (uint32_t i = 0; i < count; ++i) {
			const auto pose = in.read<std::array<double, 10>>();
			s_affine bone{ turned_by({ pose[0], pose[1], pose[2], pose[3] }), { pose[4], pose[5], pose[6] } };
			for (auto& row : bone.m_linear)
				for (size_t c = 0; c < 3; ++c)
					row[c] *= pose[7 + c];
			const auto parent = m_skeleton.m_parents[i]; // checked by read_cooked_rig
			world.push_back(parent < 0 ? bone : world[static_cast<size_t>(parent)] * bone);
			m_skeleton.m_joints.push_back(world.back().m_move);
		}
		in.skip(4 + size_t{ count } * 12);
	}

	s_mesh_lod c_cooked_mesh::read_lod(c_reader& in) const {
		const auto strip = [&](uint16_t expected = plain) { supported(in.read<uint16_t>() == expected, "unsupported strip flags in the game's body"); };
		const auto bones = [&] {
			auto list = in.counted_list<uint16_t>();
			for (const auto bone : list)
				require_data(bone < m_skeleton.m_names.size(), "invalid bone in the game's body");
			return list;
		};
		s_mesh_lod lod;
		strip();
		expect(in, 0, "a LOD of the game's body is left out");
		expect(in, 1, "a LOD of the game's body is streamed");
		lod.m_needed_bones = bones();
		const auto sections = in.read<uint32_t>();
		supported(sections && sections <= 256, "unsupported number of sections in the game's body");
		size_t vertices = 0, triangles = 0;
		for (uint32_t i = 0; i < sections; ++i) {
			auto& section = lod.m_sections.emplace_back();
			section.m_strip = in.read<std::array<uint8_t, 2>>();
			section.m_slot = in.read<uint16_t>();
			section.m_first_index = in.read<uint32_t>();
			section.m_triangles = in.read<uint32_t>();
			section.m_drawing = in.read<std::array<uint8_t, 13>>();
			section.m_first_vertex = in.read<uint32_t>();
			expect(in, 0, "a body with cloth is not supported");
			section.m_bones = bones();
			section.m_vertices = in.read<uint32_t>();
			section.m_influences = in.read<uint32_t>();
			section.m_cloth = in.read<std::array<uint8_t, 22>>();
			supported(section.m_cloth[0] == 0xff && section.m_cloth[1] == 0xff, "a body with cloth is not supported");
			if (!(section.m_strip[1] & 1)) {
				section.m_twins = in.counted_list<uint32_t>();
				section.m_twin_ranges = in.counted_list<std::array<uint32_t, 2>>();
			}
			expect(in, 0, "a section of the game's body is switched off");
			require_data(section.m_slot < m_slots.size() && section.m_first_vertex == vertices && section.m_first_index == 3 * triangles, "inconsistent sections in the game's body");
			vertices += section.m_vertices;
			triangles += section.m_triangles;
			supported(vertices <= (1 << 22) && triangles <= (1 << 22), "the game's body is too large");
		}
		lod.m_used_bones = bones();

		const auto size = in.read<uint32_t>();
		const auto start = in.position();
		strip();
		const auto width = in.read<uint8_t>();
		supported(width == 2 || width == 4, "unsupported indices in the game's body");
		if (width == 2) {
			const auto narrow = read_bulk<uint16_t>(in, 3 * triangles);
			lod.m_indices.assign(narrow.begin(), narrow.end());
		} else {
			lod.m_indices = read_bulk<uint32_t>(in, 3 * triangles);
		}
		for (const auto index : lod.m_indices)
			require_data(index < vertices, "invalid index in the game's body");
		const auto count = static_cast<uint32_t>(vertices);
		expect(in, 12, "unsupported positions in the game's body");
		expect(in, count, "inconsistent buffer in the game's body");
		lod.m_positions = read_bulk<std::array<float, 3>>(in, vertices);
		for (const auto& p : lod.m_positions)
			require_data(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]), "invalid position in the game's body");
		strip();
		lod.m_channels = in.read<uint32_t>();
		supported(lod.m_channels && lod.m_channels <= 4, "unsupported number of UV channels in the game's body");
		expect(in, count, "inconsistent buffer in the game's body");
		const auto full = in.read<uint32_t>();
		supported(full <= 1, "unsupported UVs in the game's body");
		lod.m_full_uvs = full != 0;
		expect(in, 0, "high precision tangents are not supported");
		lod.m_tangents = read_bulk<std::array<int8_t, 8>>(in, vertices);
		if (full) {
			lod.m_uvs = read_bulk<std::array<float, 2>>(in, vertices * lod.m_channels);
		} else {
			for (const auto& uv : read_bulk<std::array<uint16_t, 2>>(in, vertices * lod.m_channels))
				lod.m_uvs.push_back({ half_value(uv[0]), half_value(uv[1]) });
		}
		strip();
		constexpr auto four = "the game's body does not store four byte weights for each vertex";
		expect(in, 0, four);
		expect(in, 4, four);
		expect(in, 4 * count, four);
		expect(in, count, four);
		expect(in, 0, four);
		expect(in, 0, four);
		expect(in, 1, four);
		expect(in, 8 * count, four);
		lod.m_weights = in.list<std::array<uint8_t, 8>>(vertices);
		for (const auto& section : lod.m_sections)
			for (size_t i = section.m_first_vertex; i < size_t{ section.m_first_vertex } + section.m_vertices; ++i)
				for (size_t k = 0; k < 4; ++k)
					require_data(!lod.m_weights[i][4 + k] || lod.m_weights[i][k] < section.m_bones.size(), "invalid bone in the game's body");
		strip();
		expect(in, 0, four);
		read_bulk<uint32_t>(in, 0);
		if (m_colors) {
			strip();
			expect(in, 4, "unsupported colours in the game's body");
			expect(in, count, "unsupported colours in the game's body");
			lod.m_colors = read_bulk<std::array<uint8_t, 4>>(in, vertices);
		}
		// weight profiles, ray tracing, morph targets and vertex attributes
		for (int i = 0; i < 4; ++i)
			expect(in, 0, "the game's body has morph targets or other data that the converter cannot write");
		strip(no_half_edges);
		require_data(in.position() - start == size, "wrong LOD size in the game's body");
		return lod;
	}

	void c_cooked_mesh::write_lod(c_writer& out, const s_mesh_lod& lod) const {
		const auto count = static_cast<uint32_t>(lod.m_positions.size());
		const auto word = [&](uint32_t value) { out.write(value); };
		out.write(plain);
		word(0);
		word(1);
		write_list(out, lod.m_needed_bones);
		word(static_cast<uint32_t>(lod.m_sections.size()));
		for (const auto& section : lod.m_sections) {
			out.write(section.m_strip);
			out.write(section.m_slot);
			word(section.m_first_index);
			word(section.m_triangles);
			out.write(section.m_drawing);
			word(section.m_first_vertex);
			word(0);
			write_list(out, section.m_bones);
			word(section.m_vertices);
			word(section.m_influences);
			out.write(section.m_cloth);
			if (!(section.m_strip[1] & 1)) {
				write_list(out, section.m_twins);
				write_list(out, section.m_twin_ranges);
			}
			word(0);
		}
		write_list(out, lod.m_used_bones);

		c_writer buffers;
		buffers.write(plain);
		if (count < 65535) {
			buffers.write<uint8_t>(2);
			write_bulk(buffers, std::vector<uint16_t>(lod.m_indices.begin(), lod.m_indices.end()));
		} else {
			buffers.write<uint8_t>(4);
			write_bulk(buffers, lod.m_indices);
		}
		buffers.write<uint32_t>(12);
		buffers.write(count);
		write_bulk(buffers, lod.m_positions);
		buffers.write(plain);
		buffers.write(lod.m_channels);
		buffers.write(count);
		buffers.write<uint32_t>(lod.m_full_uvs);
		buffers.write<uint32_t>(0);
		write_bulk(buffers, lod.m_tangents);
		if (lod.m_full_uvs) {
			write_bulk(buffers, lod.m_uvs);
		} else {
			std::vector<std::array<uint16_t, 2>> halves;
			halves.reserve(lod.m_uvs.size());
			for (const auto& uv : lod.m_uvs)
				halves.push_back({ half_bits(uv[0]), half_bits(uv[1]) });
			write_bulk(buffers, halves);
		}
		buffers.write(plain);
		for (const uint32_t value : { 0u, 4u, 4 * count, count, 0u, 0u, 1u, 8 * count })
			buffers.write(value);
		buffers.list(std::span(lod.m_weights));
		buffers.write(plain);
		buffers.write<uint32_t>(0);
		write_bulk(buffers, std::vector<uint32_t>());
		if (m_colors) {
			buffers.write(plain);
			buffers.write<uint32_t>(4);
			buffers.write(count);
			write_bulk(buffers, lod.m_colors);
		}
		buffers.zeros(16);
		buffers.write(no_half_edges);
		word(static_cast<uint32_t>(buffers.size()));
		out.add(buffers.take());
	}

	// LODCenterPoints, which the stock engine does not have: for each LOD and section the box of its vertices
	void c_cooked_mesh::update_centers() {
		auto* const property = find(m_properties, "LODCenterPoints");
		if (!property)
			return;
		constexpr auto wrong = "unexpected LODCenterPoints in the game's body";
		auto levels = read_list(property->m_value);
		supported(levels.size() >= m_lods.size(), wrong);
		for (size_t i = 0; i < m_lods.size(); ++i) {
			const auto& lod = m_lods[i];
			supported(!levels[i].m_items.empty(), wrong);
			auto& value = levels[i].m_items.front().m_value;
			auto entries = read_list(value);
			supported(!entries.empty() && entries.front().m_items.size() == 2, wrong);
			entries = std::vector(lod.m_sections.size(), entries.front());
			for (size_t k = 0; k < entries.size(); ++k) {
				const auto& section = lod.m_sections[k];
				const auto points = std::span(lod.m_positions).subspan(section.m_first_vertex, section.m_vertices);
				if (points.empty())
					continue;
				auto low = points.front(), high = low;
				for (const auto& p : points)
					for (size_t c = 0; c < 3; ++c) {
						low[c] = (std::min)(low[c], p[c]);
						high[c] = (std::max)(high[c], p[c]);
					}
				std::array<float, 3> center, half;
				for (size_t c = 0; c < 3; ++c) {
					center[c] = (low[c] + high[c]) / 2;
					half[c] = (high[c] - low[c]) / 2;
				}
				for (size_t c = 0; c < 2; ++c) {
					auto& bytes = entries[k].m_items[c].m_value;
					supported(bytes.size() == sizeof(center), wrong);
					std::memcpy(bytes.data(), (c ? half : center).data(), sizeof(center));
				}
			}
			value = written_list(entries);
		}
		property->m_value = written_list(levels);
	}

	// where particles start on the body: for each region all triangles of some materials, with their areas
	void c_cooked_mesh::update_samples() {
		auto* const property = find(m_properties, "SamplingInfo");
		if (!property)
			return;
		const auto opened = [&](s_property* from) {
			c_reader in(from->m_value);
			return read_properties(in);
		};
		const auto closed = [](s_property* to, const s_properties& properties) {
			c_writer out;
			write_properties(out, properties);
			to->m_value = out.take();
		};
		auto info = opened(property);
		auto* const regions = find(info, "Regions");
		auto* const built = find(info, "BuiltData");
		if (!regions || !built)
			return;
		auto data = opened(built);
		auto* const results = find(data, "RegionBuiltData");
		if (!results)
			return;
		auto wanted = read_list(regions->m_value);
		c_reader in(results->m_value);
		c_writer out;
		const auto count = in.read<uint32_t>();
		supported(count == wanted.size(), "unexpected sampling regions in the game's body");
		out.write(count);
		for (auto& region : wanted)
			update_region(region, in, out);
		require_data(!in.left(), "unexpected sampling regions in the game's body");
		results->m_value = out.take();
		closed(built, data);
		closed(property, info);
	}

	void c_cooked_mesh::update_region(s_properties& region, c_reader& in, c_writer& out) const {
		constexpr auto wrong = "unexpected sampling regions in the game's body";
		in.counted_list<int32_t>(); // triangles
		const auto bones = in.counted_list<int32_t>();
		const bool sampled = !in.counted_list<float>().empty();
		in.counted_list<int32_t>();
		const auto old_total = in.read<float>();
		in.counted_list<int32_t>(); // vertices

		const auto* const filter = find(region, "BoneFilters");
		supported(!filter || read_list(filter->m_value).empty(), "a sampling region of the game's body is chosen by bones");
		const auto* const level = find(region, "LODIndex");
		const auto* const materials = find(region, "MaterialFilters");
		supported(level && materials && level->m_value.size() == 4, wrong);
		const auto index = c_reader(level->m_value).read<int32_t>();
		const auto& lod = m_lods[index < 0 ? m_lods.size() - 1 : (std::min)(static_cast<size_t>(index), m_lods.size() - 1)];
		std::vector<std::array<uint32_t, 2>> names;
		for (const auto& each : read_list(materials->m_value)) {
			supported(!each.m_items.empty() && each.m_items.front().m_value.size() == 8, wrong);
			names.push_back(c_reader(each.m_items.front().m_value).read<std::array<uint32_t, 2>>());
		}

		std::vector<int32_t> triangles, vertices;
		std::vector<float> areas;
		std::vector<bool> seen(lod.m_positions.size());
		for (const auto& section : lod.m_sections) {
			if (std::ranges::find(names, m_slots[section.m_slot].m_name) == names.end())
				continue;
			for (size_t i = section.m_first_index; i < section.m_first_index + size_t{ section.m_triangles } * 3; i += 3) {
				triangles.push_back(static_cast<int32_t>(i));
				for (size_t k = 0; k < 3; ++k)
					if (const auto v = lod.m_indices[i + k]; !seen[v]) {
						seen[v] = true;
						vertices.push_back(static_cast<int32_t>(v));
					}
				const auto a = wide(lod.m_positions[lod.m_indices[i]]);
				areas.push_back(static_cast<float>(length(cross(wide(lod.m_positions[lod.m_indices[i + 1]]) - a, wide(lod.m_positions[lod.m_indices[i + 2]]) - a)) * .5));
			}
		}
		const auto sampler = sampled || !triangles.empty() ? area_sampler(areas) : s_sampler{ {}, {}, old_total };
		write_list(out, triangles);
		write_list(out, bones);
		write_list(out, sampler.m_chances);
		write_list(out, sampler.m_others);
		out.write(sampler.m_total);
		write_list(out, vertices);
	}

	// FUVDensityAccumulator of the engine: without the tenth of the triangles with the finest and that with the coarsest texture
	void c_cooked_mesh::update_densities() {
		struct s_triangle {
			double m_size, m_weight;
		};
		std::map<std::pair<size_t, size_t>, std::array<double, 2>> sums;
		for (const auto& lod : m_lods)
			for (const auto& section : lod.m_sections)
				for (size_t channel = 0; channel < lod.m_channels; ++channel) {
					std::vector<s_triangle> triangles;
					for (size_t i = section.m_first_index; i < section.m_first_index + size_t{ section.m_triangles } * 3; i += 3) {
						const auto *corner = lod.m_indices.data() + i;
						const auto p = wide(lod.m_positions[corner[0]]);
						const double area = length(cross(wide(lod.m_positions[corner[1]]) - p, wide(lod.m_positions[corner[2]]) - p));
						const auto uv = [&](size_t k, size_t c) { return static_cast<double>(lod.m_uvs[corner[k] * size_t{ lod.m_channels } + channel][c]); };
						const double flat = std::abs((uv(1, 0) - uv(0, 0)) * (uv(2, 1) - uv(0, 1)) - (uv(1, 1) - uv(0, 1)) * (uv(2, 0) - uv(0, 0)));
						if (area > least_area && flat > least_area)
							triangles.push_back({ std::sqrt(area / flat), std::sqrt(area) });
					}
					std::ranges::stable_sort(triangles, {}, &s_triangle::m_size);
					const auto cut = static_cast<size_t>(0.1 * static_cast<double>(triangles.size()));
					std::vector<double> sizes, weights;
					for (size_t i = cut; i < triangles.size() - cut; ++i) {
						sizes.push_back(triangles[i].m_weight * triangles[i].m_size);
						weights.push_back(triangles[i].m_weight);
					}
					auto& sum = sums[{ section.m_slot, channel }];
					sum[0] += sum_of(sizes.data(), sizes.size());
					sum[1] += sum_of(weights.data(), weights.size());
				}
		for (const auto& [place, sum] : sums)
			m_slots[place.first].m_density[place.second] = sum[1] > 0 ? static_cast<float>(sum[0] / sum[1]) : 0.f;
	}

	byte_buffer c_cooked_mesh::to_package() {
		auto low = wide(m_lods.front().m_positions.front()), high = low;
		for (const auto& p : m_lods.front().m_positions)
			for (size_t c = 0; c < 3; ++c) {
				low[c] = (std::min)(low[c], double{ p[c] });
				high[c] = (std::max)(high[c], double{ p[c] });
			}
		vec3 center, half;
		for (size_t c = 0; c < 3; ++c) {
			center[c] = (low[c] + high[c]) / 2;
			half[c] = (high[c] - low[c]) / 2;
		}
		double radius = 0;
		for (const auto& p : m_lods.front().m_positions)
			radius = (std::max)(radius, length(wide(p) - center));
		m_bounds = { center[0], center[1], center[2], half[0], half[1], half[2], radius };
		update_centers();
		update_samples();
		update_densities();

		c_writer out;
		out.write<uint8_t>(0);
		write_properties(out, m_properties);
		out.write<uint32_t>(0);
		out.write(plain);
		out.write(m_bounds);
		out.write(static_cast<uint32_t>(m_slots.size()));
		for (const auto& slot : m_slots) {
			out.write(slot.m_object);
			out.write(slot.m_name);
			out.write(slot.m_flags);
			out.write(slot.m_density);
		}
		out.add(m_bones);
		out.write(static_cast<uint32_t>(m_lods.size()));
		for (const auto& lod : m_lods)
			write_lod(out, lod);
		const uint64_t place = out.size() + place_in_tail;
		out.add(m_tail);

		// The header keeps its length: only the size of this export, the start of those behind it and one place in it change.
		auto header = m_before;
		const auto get = [&](size_t at) { return c_reader(header, at).read<uint64_t>(); };
		const auto set = [&](size_t at, uint64_t value) { std::memcpy(header.data() + at, &value, sizeof(value)); };
		const uint64_t size = out.size(), own = get(m_export_row);
		c_reader summary(header, 32);
		const auto exports = summary.read<uint32_t>(), end = summary.read<uint32_t>();
		for (size_t row = exports; row < end; row += row_size)
			if (row != m_export_row && get(row) >= own + m_size)
				set(row, get(row) - m_size + size);
		set(m_export_row + 8, size);
		set(m_bulk_entry, place);
		c_writer package;
		package.reserve(header.size() + out.size() + m_after.size());
		package.add(header);
		package.add(out.take());
		package.add(m_after);
		return package.take();
	}
}
