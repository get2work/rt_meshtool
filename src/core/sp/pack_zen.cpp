// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_zen.h"

#include <Windows.h>
#include <algorithm>

#include "core/sp/pack_hash.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint64_t hash_algorithm = 0xc1640000;
		constexpr uint32_t package_tag = 0x9e2a83c1;
		constexpr size_t longest_name = 1023; // as the reader takes them
		constexpr uint8_t has_index = 1, has_guid = 2, native = 8, is_true = 16;
		constexpr int deepest = 16;

		bool is_ascii(std::string_view text) {
			return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
		}

		std::string numbered(const std::string& name, uint32_t number) {
			return number ? name + "_" + std::to_string(number - 1) : name;
		}

		void write_names(c_writer& out, std::span<const std::string> names) {
			out.write(static_cast<uint32_t>(names.size()));
			if (names.empty())
				return;
			c_writer lengths, text;
			for (const auto& name : names) {
				// wide ones are not aligned in this version
				const bool wide = !is_ascii(name);
				std::wstring letters(wide ? name.size() : 0, L'\0');
				if (wide)
					letters.resize(MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), letters.data(), static_cast<int>(letters.size())));
				const size_t length = wide ? letters.size() : name.size();
				require_data(length && length <= longest_name, "a name for a package is empty or too long");
				lengths.write(static_cast<uint8_t>(length >> 8 | (wide ? 0x80 : 0)));
				lengths.write(static_cast<uint8_t>(length));
				if (wide)
					text.list<wchar_t>(letters);
				else
					text.add(name);
			}
			out.write(static_cast<uint32_t>(text.size()));
			out.write(hash_algorithm);
			for (const auto& name : names)
				out.write(name_hash(name));
			out.add(lengths.take());
			out.add(text.take());
		}

		template <typename type>
		std::vector<type> table(byte_view file, uint32_t first, uint32_t end) {
			return c_reader(file.subspan(first, end - first)).list<type>((end - first) / sizeof(type));
		}
	}

	c_zen_parts::c_zen_parts(byte_view file) : c_zen_parts(file, true) {}

	c_zen_parts::c_zen_parts(byte_view file, bool exact) {
		// checks every offset, count and index that is used below
		auto package = read_zen(file, true);
		c_reader in(file);
		m_summary = in.read<s_zen_summary>();
		const auto& s = m_summary;
		if (s.m_versioned) {
			const size_t start = in.position();
			in.skip(16);
			in.skip(size_t{ in.read<uint32_t>() } * 20);
			const auto versions = file.subspan(start, in.position() - start);
			m_versions.assign(versions.begin(), versions.end());
		}
		m_names = std::move(package.m_names);
		m_bulk = table<s_zen_bulk>(file, s.m_hashes - package.m_bulk_count * static_cast<uint32_t>(sizeof(s_zen_bulk)), s.m_hashes);
		m_hashes = table<uint64_t>(file, s.m_hashes, s.m_imports);
		m_imports = table<uint64_t>(file, s.m_imports, s.m_exports);
		m_exports = table<s_zen_export>(file, s.m_exports, s.m_commands);
		m_commands = table<uint8_t>(file, s.m_commands, s.m_dependencies);
		m_dependencies = table<s_zen_dependencies>(file, s.m_dependencies, s.m_entries);
		m_entries = table<int32_t>(file, s.m_entries, s.m_packages);

		const auto& imports = package.m_imports;
		const auto numbers = table<uint32_t>(file, s.m_header - static_cast<uint32_t>(imports.size() * sizeof(uint32_t)), s.m_header);
		for (size_t i = 0; i < imports.size(); ++i) {
			const size_t added = numbers[i] ? std::to_string(numbers[i] - 1).size() + 1 : 0;
			m_packages.emplace_back(imports[i].substr(0, imports[i].size() - added), numbers[i]);
		}
		for (const auto& each : m_exports) {
			const auto data = file.subspan(static_cast<size_t>(s.m_header + each.m_offset), static_cast<size_t>(each.m_size));
			m_data.emplace_back(data.begin(), data.end());
		}
		if (!exact)
			return;
		// what this does not know would be lost in the new file without a word
		const auto again = bytes();
		if (!std::ranges::equal(again, file))
			refuse_data("a package of the game has parts that cannot be written back", problem_kind::not_supported);
	}

	byte_buffer c_zen_parts::bytes() {
		require_data(m_data.size() == m_exports.size() && m_dependencies.size() == m_exports.size(), "a package has lost an export");
		c_writer out;
		const auto here = [&out] { return static_cast<uint32_t>(out.size()); };
		auto summary = m_summary;
		out.zeros(sizeof(summary));
		out.add(m_versions);
		write_names(out, m_names);
		const uint64_t gap = (8 - out.size() % 8) % 8;
		out.write(gap);
		out.zeros(gap);
		out.write(uint64_t{ m_bulk.size() * sizeof(s_zen_bulk) });
		out.list<s_zen_bulk>(m_bulk);
		summary.m_hashes = here();
		out.list<uint64_t>(m_hashes);
		summary.m_imports = here();
		out.list<uint64_t>(m_imports);
		summary.m_exports = here();
		uint64_t offset = 0;
		for (size_t i = 0; i < m_exports.size(); ++i) {
			m_exports[i].m_offset = offset;
			m_exports[i].m_size = m_data[i].size();
			offset += m_data[i].size();
		}
		out.list<s_zen_export>(m_exports);
		summary.m_commands = here();
		out.add(m_commands);
		summary.m_dependencies = here();
		out.list<s_zen_dependencies>(m_dependencies);
		summary.m_entries = here();
		out.list<int32_t>(m_entries);
		summary.m_packages = here();
		std::vector<std::string> packages;
		for (const auto& each : m_packages)
			packages.push_back(each.first);
		write_names(out, packages);
		for (const auto& each : m_packages)
			out.write(each.second);
		summary.m_header = here();
		out.reserve(out.size() + static_cast<size_t>(offset) + sizeof(package_tag));
		for (const auto& data : m_data)
			out.add(data);
		out.write(package_tag);
		auto file = out.take();
		std::memcpy(file.data(), &summary, sizeof(summary));
		m_summary = summary;
		return file;
	}

	std::string c_zen_parts::text(s_mapped_name name) const {
		require_data(name.m_index < m_names.size(), "a name is not in the table of its package");
		return numbered(m_names[name.m_index], name.m_number);
	}

	std::string c_zen_parts::imported(size_t i) const {
		require_data(i < m_packages.size(), "a package imports from one that it does not name");
		return numbered(m_packages[i].first, m_packages[i].second);
	}

	uint32_t c_zen_parts::add_name(std::string_view name) {
		require_data(is_ascii(name), "a new name for a package has letters that are not ascii");
		const auto found = std::ranges::find(m_names, name);
		const auto place = static_cast<uint32_t>(found - m_names.begin());
		if (found == m_names.end())
			m_names.emplace_back(name);
		return place;
	}

	void c_zen_parts::rename(const std::string& package) {
		const auto last_part = [](const std::string& path) { return path.substr(path.rfind('/') + 1); };
		const auto old = last_part(this->package()), leaf = last_part(package);
		const auto main = std::ranges::find_if(m_exports, [&](const s_zen_export& each) { return text(each.m_name) == old; });
		require_data(main != m_exports.end() && main->m_hash == package_id(old), "a package has no export with its own name");
		m_summary.m_name = { add_name(package), 0 };
		main->m_name = { add_name(leaf), 0 };
		main->m_hash = package_id(leaf);
	}

	static bool is_struct(const s_property& property, const c_zen_parts& package) {
		return !(property.m_flags & native) && package.text(property.m_type.at(0).first) == "StructProperty";
	}

	static bool is_struct_list(const s_property& property, const c_zen_parts& package) {
		return !(property.m_flags & native) && property.m_type.size() > 1 && package.text(property.m_type[0].first) == "ArrayProperty" &&
			package.text(property.m_type[1].first) == "StructProperty";
	}

	static property_list read_block(c_reader& in, const c_zen_parts& package, int depth) {
		require_data(depth < deepest, "properties lie too deep in each other");
		property_list result;
		for (;;) {
			s_property property;
			property.m_name = in.read<s_mapped_name>();
			if (package.text(property.m_name) == "None")
				return result;
			for (int64_t left = 1; left > 0;) {
				const auto part = in.read<s_mapped_name>();
				const auto inner = in.read<int32_t>();
				require_data(inner >= 0 && inner <= 64 && property.m_type.size() < 64, "the type of a property is not valid");
				package.text(part);
				property.m_type.emplace_back(part, inner);
				left += inner - 1;
			}
			const auto size = in.read<uint32_t>();
			property.m_flags = in.read<uint8_t>();
			if (property.m_flags & ~(has_index | has_guid | native | is_true))
				refuse_data("a property is stored in a form that is not supported", problem_kind::not_supported);
			if (property.m_flags & has_index)
				property.m_index = in.read<int32_t>();
			if (property.m_flags & has_guid)
				property.m_guid = in.read<std::array<uint8_t, 16>>();

			const auto value = in.view(size);
			if (is_struct(property, package)) {
				c_reader inside(value);
				property.m_blocks.push_back(read_block(inside, package, depth + 1));
				require_data(!inside.left(), "a struct is longer than its properties");
			} else if (is_struct_list(property, package)) {
				c_reader inside(value);
				const auto count = inside.read<uint32_t>();
				require_data(count <= inside.left() / sizeof(s_mapped_name), "a list of structs is longer than its property");
				for (uint32_t i = 0; i < count; ++i)
					property.m_blocks.push_back(read_block(inside, package, depth + 1));
				require_data(!inside.left(), "a list of structs is shorter than its property");
			} else {
				property.m_value.assign(value.begin(), value.end());
			}
			result.push_back(std::move(property));
		}
	}

	property_list read_properties(c_reader& in, const c_zen_parts& package) {
		return read_block(in, package, 0);
	}

	void write_properties(c_writer& out, const property_list& properties, const c_zen_parts& package) {
		for (const auto& property : properties) {
			out.write(property.m_name);
			for (const auto& [part, inner] : property.m_type) {
				out.write(part);
				out.write(inner);
			}
			c_writer value;
			if (is_struct_list(property, package))
				value.write(static_cast<uint32_t>(property.m_blocks.size()));
			for (const auto& block : property.m_blocks)
				write_properties(value, block, package);
			value.add(property.m_value);
			out.write(static_cast<uint32_t>(value.size()));
			out.write(property.m_flags);
			if (property.m_flags & has_index)
				out.write(property.m_index);
			if (property.m_flags & has_guid)
				out.write(property.m_guid);
			out.add(value.take());
		}
		const auto end = std::ranges::find(package.m_names, "None");
		require_data(end != package.m_names.end(), "a package has no name for the end of its properties");
		out.write(s_mapped_name{ static_cast<uint32_t>(end - package.m_names.begin()), 0 });
	}

	s_property* find_property(property_list& properties, std::string_view name, const c_zen_parts& package) {
		const auto found = std::ranges::find_if(properties, [&](const s_property& each) { return package.text(each.m_name) == name; });
		return found == properties.end() ? nullptr : &*found;
	}

	s_property& need_property(property_list& properties, std::string_view name, const c_zen_parts& package) {
		auto* const found = find_property(properties, name, package);
		require_data(found != nullptr, "a package of the game lacks an expected property");
		return *found;
	}
}
