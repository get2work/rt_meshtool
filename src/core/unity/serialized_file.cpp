// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/unity/serialized_file.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <numeric>

namespace rt_meshtool {
	namespace {
		constexpr uint32_t supported_version = 17;
		constexpr size_t least_data_offset = 4096;

		struct s_file_header {
			uint32_t m_table_size = 0;
			uint32_t m_file_size = 0;
			uint32_t m_version = 0;
			uint32_t m_data_offset = 0;
			uint32_t m_byte_order = 0; // 0: little-endian. the header itself is big-endian in any case
		};
		static_assert(sizeof(s_file_header) == serialized_header_size);

		struct s_object_entry {
			int64_t m_id = 0;
			uint32_t m_offset = 0; // from the start of the data area
			uint32_t m_size = 0;
			uint32_t m_type = 0;
		};
	}

	static size_t round_up(size_t value, size_t to) {
		return (value + to - 1) / to * to;
	}

	static s_file_header swapped(s_file_header header) {
		for (uint32_t* const each : { &header.m_table_size, &header.m_file_size, &header.m_version, &header.m_data_offset })
			*each = _byteswap_ulong(*each);
		return header;
	}

	static s_file_header read_header(c_reader& in) {
		const auto header = swapped(in.read<s_file_header>());
		require_data(header.m_version == supported_version && header.m_byte_order == 0, "a serialized file has another version than 17");
		return header;
	}

	static std::vector<s_object_type> read_types(c_reader& in) {
		in.text_to_zero(); // unity's version
		in.skip(sizeof(int32_t));
		require_data(in.read<uint8_t>() == 0, "a serialized file describes its types");

		std::vector<s_object_type> types;
		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			const int32_t id = c_reader(in).read<int32_t>();
			const auto raw = in.view(id == class_id::script ? 39 : 23);
			types.push_back({ id, { raw.begin(), raw.end() } });
		}
		return types;
	}

	static std::vector<s_object_entry> read_entries(c_reader& in, size_t types) {
		std::vector<s_object_entry> entries;
		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			in.align(4);
			s_object_entry entry;
			entry.m_id = in.read<int64_t>();
			entry.m_offset = in.read<uint32_t>();
			entry.m_size = in.read<uint32_t>();
			entry.m_type = in.read<uint32_t>();
			require_data(entry.m_type < types, "an object has no type");
			entries.push_back(entry);
		}
		return entries;
	}

	static std::vector<s_script_reference> read_scripts(c_reader& in) {
		std::vector<s_script_reference> scripts;
		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			const auto file = in.read<int32_t>();
			in.align(4);
			scripts.push_back({ file, in.read<int64_t>() });
		}
		return scripts;
	}

	static std::vector<s_external_file> read_externals(c_reader& in) {
		std::vector<s_external_file> externals;
		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			s_external_file external;
			external.m_asset = in.text_to_zero();
			external.m_guid = in.read<std::array<uint8_t, 16>>();
			external.m_kind = in.read<int32_t>();
			external.m_path = in.text_to_zero();
			externals.push_back(std::move(external));
		}
		return externals;
	}

	std::string cab_name(std::string_view path) {
		std::string name(path.substr(path.rfind('/') + 1));
		for (char& each : name)
			if (each >= 'A' && each <= 'Z')
				each += 'a' - 'A';
		return name;
	}

	const s_object* s_serialized_file::find(int64_t id) const {
		const auto found = std::find_if(m_objects.begin(), m_objects.end(), [id](const s_object& each) { return each.m_id == id; });
		return found == m_objects.end() ? nullptr : &*found;
	}

	s_object* s_serialized_file::find(int64_t id) {
		return const_cast<s_object*>(std::as_const(*this).find(id));
	}

	const s_object* s_serialized_file::first_of(int32_t wanted_class) const {
		const auto found = std::find_if(m_objects.begin(), m_objects.end(), [&](const s_object& each) { return class_of(each) == wanted_class; });
		return found == m_objects.end() ? nullptr : &*found;
	}

	s_serialized_file parse_serialized_file(byte_view data) {
		c_reader in(data);
		const auto header = read_header(in);
		require_data(header.m_file_size == data.size(), "a serialized file has another size than it says");

		s_serialized_file file;
		c_reader start = in;
		file.m_unity = start.text_to_zero();
		file.m_platform = start.read<int32_t>();
		file.m_types = read_types(in);
		const auto entries = read_entries(in, file.m_types.size());
		file.m_scripts = read_scripts(in);
		file.m_externals = read_externals(in);
		file.m_user = in.text_to_zero();

		// from here on everything has to be where build_serialized_file would put it
		require_data(in.position() == serialized_header_size + header.m_table_size, "the table of a serialized file does not end where it says");
		require_data(header.m_data_offset == (std::max)(least_data_offset, round_up(in.position(), 16)), "the objects of a serialized file begin at an unknown place");
		in.align(header.m_data_offset);

		std::vector<uint32_t> places(entries.size());
		std::iota(places.begin(), places.end(), 0);
		std::stable_sort(places.begin(), places.end(), [&](uint32_t a, uint32_t b) {
			return std::pair(entries[a].m_offset, entries[a].m_size) < std::pair(entries[b].m_offset, entries[b].m_size);
		});
		file.m_objects.resize(entries.size());
		const size_t objects = in.position();
		for (uint32_t place = 0; place < places.size(); ++place) {
			const auto& entry = entries[places[place]];
			in.skip((8 - (in.position() - objects) % 8) % 8);
			require_data(in.position() == objects + entry.m_offset, "the objects of a serialized file do not follow each other");
			const auto content = in.view(entry.m_size);
			file.m_objects[places[place]] = { entry.m_id, entry.m_type, place, { content.begin(), content.end() } };
		}
		require_data(in.left() == 0, "a serialized file goes on behind its last object");

		// the zeros between the objects
		size_t end = objects;
		for (const uint32_t each : places) {
			c_reader(data.first(objects + entries[each].m_offset), end).align(8);
			end = objects + entries[each].m_offset + entries[each].m_size;
		}
		return file;
	}

	byte_buffer build_serialized_file(const s_serialized_file& file) {
		std::vector<const s_object*> placed;
		for (const auto& each : file.m_objects)
			placed.push_back(&each);
		std::stable_sort(placed.begin(), placed.end(), [](const s_object* a, const s_object* b) { return a->m_place < b->m_place; });

		std::vector<size_t> offsets(file.m_objects.size());
		size_t content = 0;
		for (const auto* const each : placed) {
			content = round_up(content, 8);
			offsets[each - file.m_objects.data()] = content;
			content += each->m_data.size();
		}
		if (content > (std::numeric_limits<int32_t>::max)())
			refuse_data("the objects are too large for one file", problem_kind::not_supported);

		c_writer out;
		out.write(s_file_header{}); // filled in at the end
		out.add(file.m_unity);
		out.zeros(1);
		out.write(file.m_platform);
		out.zeros(1); // no type trees
		out.write(static_cast<uint32_t>(file.m_types.size()));
		for (const auto& each : file.m_types)
			out.add(each.m_raw);
		out.write(static_cast<uint32_t>(file.m_objects.size()));
		for (size_t i = 0; i < file.m_objects.size(); ++i) {
			const auto& object = file.m_objects[i];
			out.align(4);
			out.write(object.m_id);
			out.write(static_cast<uint32_t>(offsets[i]));
			out.write(static_cast<uint32_t>(object.m_data.size()));
			out.write(object.m_type);
		}
		out.write(static_cast<uint32_t>(file.m_scripts.size()));
		for (const auto& each : file.m_scripts) {
			out.write(each.m_file);
			out.align(4);
			out.write(each.m_id);
		}
		out.write(static_cast<uint32_t>(file.m_externals.size()));
		for (const auto& each : file.m_externals) {
			out.add(each.m_asset);
			out.zeros(1);
			out.write(each.m_guid);
			out.write(each.m_kind);
			out.add(each.m_path);
			out.zeros(1);
		}
		out.add(file.m_user);
		out.zeros(1);

		s_file_header header;
		header.m_table_size = static_cast<uint32_t>(out.size() - serialized_header_size);
		header.m_version = supported_version;
		const size_t objects = (std::max)(least_data_offset, round_up(out.size(), 16));
		header.m_data_offset = static_cast<uint32_t>(objects);
		header.m_file_size = static_cast<uint32_t>(objects + content);
		header = swapped(header);

		out.reserve(objects + content);
		out.zeros(objects - out.size());
		for (const auto* const each : placed) {
			out.align(8); // the objects begin at a multiple of 16
			out.add(each->m_data);
		}
		auto built = out.take();
		std::memcpy(built.data(), &header, sizeof(header));
		return built;
	}

	const s_object_place* s_object_table::find(int64_t id) const {
		const auto found = std::find_if(m_objects.begin(), m_objects.end(), [id](const s_object_place& each) { return each.m_id == id; });
		return found == m_objects.end() ? nullptr : &*found;
	}

	size_t object_table_size(byte_view header) {
		c_reader in(header);
		return serialized_header_size + read_header(in).m_table_size;
	}

	s_object_table parse_object_table(byte_view start) {
		c_reader in(start);
		const auto header = read_header(in);
		const auto types = read_types(in);

		s_object_table table;
		for (const auto& each : read_entries(in, types.size())) {
			require_data(each.m_offset <= (std::numeric_limits<uint32_t>::max)() - header.m_data_offset, "an object is behind the end of its file");
			table.m_objects.push_back({ each.m_id, types[each.m_type].m_class, header.m_data_offset + each.m_offset, each.m_size });
		}
		read_scripts(in);
		table.m_externals = read_externals(in);
		return table;
	}
}
