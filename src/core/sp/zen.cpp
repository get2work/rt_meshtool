// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/zen.h"

#include <Windows.h>
#include <algorithm>
#include <initializer_list>

#include "core/mod/ini.h"
#include "core/sp/cooked_geometry.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint32_t cooked = 0x200;
		// FPackageObjectIndex: (1 << 62) | low 62 bits of CityHash64(UTF-16LE "/script/engine/<lowercase class>")
		constexpr uint64_t skeletal_mesh = 0x42d93e6acfce1861;
		constexpr uint64_t skeleton = 0x6300bfd362d4e28b;
		constexpr uint64_t material_interface = 0x4fe1d87d7e8a0413;
		constexpr uint64_t material = 0x7d87c25136227324;
		constexpr uint64_t material_instance = 0x469e8b2b82e83574;
		constexpr uint64_t material_instance_constant = 0x7f7253ab5570e48f;
		constexpr uint64_t material_instance_dynamic = 0x6802bf52897b282d;
		constexpr size_t max_header = 32 * 1024 * 1024;
		constexpr size_t max_names = 262144;
		constexpr size_t max_exports = 65536;

		struct s_mapped_name {
			uint32_t m_index;
			uint32_t m_number;
		};

		struct s_summary {
			uint32_t m_versioned;
			uint32_t m_header;
			s_mapped_name m_name;
			uint32_t m_flags;
			uint32_t m_cooked_header;
			uint32_t m_hashes;
			uint32_t m_imports;
			uint32_t m_exports;
			uint32_t m_commands;
			uint32_t m_dependencies;
			uint32_t m_entries;
			uint32_t m_packages;
		};
		static_assert(sizeof(s_summary) == 52);

		struct s_export {
			uint64_t m_offset;
			uint64_t m_size;
			s_mapped_name m_name;
			uint64_t m_outer;
			uint64_t m_class;
			uint64_t m_super;
			uint64_t m_template;
			uint64_t m_hash;
			uint32_t m_flags;
			uint8_t m_filter;
			uint8_t m_padding[3];
		};
		static_assert(sizeof(s_export) == 72);

		struct s_names {
			byte_view m_lengths;
			byte_view m_text;
			size_t count() const { return m_lengths.size() / 2; }
			int length(size_t i) const { return (m_lengths[2 * i] & 0x7f) * 256 + m_lengths[2 * i + 1]; }
			bool wide(size_t i) const { return (m_lengths[2 * i] & 0x80) != 0; }
		};
	}

	static size_t rows(uint32_t first, uint32_t end, size_t stride) {
		require_data(first <= end && (end - first) % stride == 0, "invalid Zen table offsets");
		return (end - first) / stride;
	}

	static s_names name_batch(c_reader& in) {
		const size_t count = in.read<uint32_t>();
		if (!count)
			return {};
		const size_t bytes = in.read<uint32_t>();
		require_data(count <= max_names && count <= in.left() / 10, "too many Zen names");
		in.skip(8 + count * 8); // hash version and cached name hashes
		const s_names names{ in.view(count * 2), in.view(bytes) };
		size_t used = 0;
		for (size_t i = 0; i < count; ++i) {
			const int length = names.length(i);
			require_data(length && length < 1024, "invalid Zen name length");
			used += length * (names.wide(i) ? 2 : 1);
		}
		require_data(used == bytes, "inconsistent Zen name batch size");
		return names;
	}

	static std::vector<std::string> decode_names(const s_names& batch) {
		std::vector<std::string> names;
		names.reserve(batch.count());
		c_reader text(batch.m_text);
		for (size_t i = 0; i < batch.count(); ++i) {
			const int length = batch.length(i);
			if (batch.wide(i)) {
				// UTF-16 strings in a name batch need not be aligned
				wchar_t wide[1024];
				const auto raw = text.view(sizeof(wchar_t) * length);
				std::memcpy(wide, raw.data(), raw.size());
				char utf8[3072];
				const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, length, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
				require_data(bytes > 0, "invalid UTF-16 in a Zen name");
				names.emplace_back(utf8, static_cast<size_t>(bytes));
			} else {
				const auto raw = text.view(length);
				const auto* chars = reinterpret_cast<const char*>(raw.data());
				require_data(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, chars, length, nullptr, 0) > 0, "invalid UTF-8 in a Zen name");
				names.emplace_back(chars, static_cast<size_t>(length));
			}
			require_data(names.back().find('\0') == std::string::npos, "embedded zero in a Zen name");
		}
		return names;
	}

	static void number_name(std::string& name, uint32_t number) {
		require_data(number <= INT32_MAX, "invalid Zen name number");
		if (number)
			name += "_" + std::to_string(number - 1);
	}

	static void check_path(std::string_view path) {
		require_data(path.starts_with('/') && !path.ends_with('/') && path.find("//") == path.npos &&
			path.find_first_of(".\\:*?\"<>| ") == path.npos && !std::ranges::any_of(path, [](unsigned char c) { return c < 32 || c == 127; }),
			"invalid Zen package name");
	}

	static void read_bulk(c_reader& in, size_t payload, s_zen_package& result) {
		const auto padding = in.read<uint64_t>();
		require_data(padding == (8 - in.position() % 8) % 8, "invalid Zen bulk alignment");
		in.align(8);
		const auto bytes = in.read<uint64_t>();
		require_data(bytes == in.left() && bytes % 32 == 0, "invalid Zen bulk map size");
		result.m_bulk_count = static_cast<uint32_t>(bytes / 32);
		while (in.left()) {
			const auto offset = in.read<int64_t>();
			const auto duplicate = in.read<int64_t>();
			const auto size = in.read<int64_t>();
			const auto flags = in.read<uint32_t>();
			in.skip(4); // cooked index and padding
			require_data(size >= 0 && offset >= -1 && duplicate >= -1, "invalid Zen bulk range");
			if (!size)
				continue;
			require_data(offset >= 0 && offset <= INT64_MAX - size && duplicate <= INT64_MAX - size, "invalid Zen bulk offset");
			// separate file, optional, memory mapped or duplicated non-optional payload
			if (flags & (0x100 | 0x800 | 0x1000 | 0x4000))
				result.m_external_bulk = true;
			else
				require_data(static_cast<uint64_t>(offset + size) <= payload, "Zen bulk goes past the package");
		}
	}

	static void check_dependencies(byte_view header, const s_summary& summary, size_t exports, size_t imports) {
		const size_t count = rows(summary.m_entries, summary.m_packages, 4);
		c_reader bundles(header, summary.m_dependencies);
		size_t used = 0;
		for (size_t i = 0; i < exports; ++i) {
			const auto first = bundles.read<uint32_t>();
			uint64_t length = 0;
			for (int j = 0; j < 4; ++j)
				length += bundles.read<uint32_t>();
			require_data((first == used || (!length && first == UINT32_MAX)) && length <= count - used, "invalid Zen dependency range");
			used += length;
		}
		require_data(used == count, "wrong number of Zen dependencies");
		for (size_t i = 0; i < count; ++i) {
			const int64_t index = bundles.read<int32_t>();
			require_data(index && index >= -static_cast<int64_t>(imports) && index <= static_cast<int64_t>(exports), "invalid Zen dependency index");
		}
	}

	static void check_commands(byte_view header, const s_summary& summary, size_t exports) {
		std::vector<uint8_t> next(exports);
		c_reader commands(header, summary.m_commands);
		for (size_t i = 0; i < exports * 2; ++i) {
			const auto index = commands.read<uint32_t>();
			const auto command = commands.read<uint32_t>();
			require_data(index < exports && command < 2 && command == next[index], "invalid Zen export command");
			++next[index];
		}
	}

	static void check_object(uint64_t index, size_t exports, size_t packages, size_t hashes) {
		const auto type = index >> 62;
		if (type == 2) {
			require_data(((index >> 32) & 0x3fffffff) < packages && static_cast<uint32_t>(index) < hashes, "invalid Zen package import");
		} else {
			require_data(index < exports || type == 1 || index == UINT64_MAX, "invalid Zen object index");
		}
	}

	static bool skeleton_stem(std::string_view folded) {
		return folded.ends_with("_skeleton") || folded.starts_with("skel_");
	}

	static bool material_stem(std::string_view folded) {
		return folded.starts_with("mi_") || folded.starts_with("m_") || folded.starts_with("mic_");
	}

	static void classify_imports(const std::vector<bool>& referenced, s_zen_package& result) {
		for (size_t i = 0; i < result.m_imports.size(); ++i) {
			if (!referenced[i])
				continue;
			const auto& path = result.m_imports[i];
			const auto name = lower_case(std::string_view(path).substr(path.rfind('/') + 1));
			if (skeleton_stem(name))
				result.m_skeletons.push_back(path);
			else if (material_stem(name))
				result.m_materials.push_back(path);
		}
	}

	bool hero_asset_stem(std::string_view stem) {
		const auto name = lower_case(stem);
		return name.starts_with("sk_") || name.starts_with("skm_") || skeleton_stem(name) || material_stem(name);
	}

	size_t zen_metadata_size(const s_zen_package& package) {
		size_t size = package.m_package.capacity() + package.m_skeletal_ranges.capacity() * sizeof(std::pair<uint64_t, uint64_t>);
		for (const auto* names : { &package.m_exports, &package.m_imports, &package.m_materials, &package.m_skeletons, &package.m_skeletal_meshes,
			&package.m_skeleton_exports, &package.m_material_exports, &package.m_names, &package.m_rig.m_slots }) {
			size += names->capacity() * sizeof(std::string);
			for (const auto& name : *names)
				size += name.capacity();
		}
		size += package.m_rig.m_bones.capacity() * sizeof(s_bone);
		for (const auto& bone : package.m_rig.m_bones)
			size += bone.m_name.capacity();
		return size;
	}

	s_zen_package read_zen(byte_view bytes, bool keep_layout) {
		const auto summary = c_reader(bytes).read<s_summary>();
		require_data(summary.m_versioned <= 1 && (summary.m_flags & cooked) && summary.m_cooked_header, "not a cooked Zen package");
		require_data(summary.m_header <= bytes.size() && summary.m_header <= max_header && summary.m_hashes >= sizeof(summary) &&
			summary.m_packages <= summary.m_header, "invalid Zen header size");
		const auto hashes = rows(summary.m_hashes, summary.m_imports, 8);
		const auto imports = rows(summary.m_imports, summary.m_exports, 8);
		const auto exports = rows(summary.m_exports, summary.m_commands, sizeof(s_export));
		require_data(exports <= max_exports && rows(summary.m_commands, summary.m_dependencies, 16) == exports &&
			rows(summary.m_dependencies, summary.m_entries, 20) == exports && summary.m_entries <= summary.m_packages, "inconsistent Zen bundles");

		s_zen_package result;
		result.m_header_size = summary.m_header;
		result.m_package_flags = summary.m_flags;
		// CookedHeaderSize belongs to the original package, not to this Zen byte stream
		result.m_cooked_header_size = summary.m_cooked_header;
		const auto header = bytes.first(summary.m_header);
		const size_t payload = bytes.size() - header.size();
		c_reader prefix(header.first(summary.m_hashes), sizeof(summary));
		if (summary.m_versioned) {
			require_data(prefix.read<uint32_t>() == 3 && prefix.read<uint32_t>() == 522 && prefix.read<uint32_t>() == 1012,
				"unsupported Zen package version");
			prefix.skip(4); // licensee version
			const size_t custom = prefix.read<uint32_t>();
			require_data(custom <= prefix.left() / 20, "invalid Zen custom versions");
			prefix.skip(custom * 20);
		}
		const auto names = name_batch(prefix);
		require_data(summary.m_name.m_index < names.count(), "invalid Zen package name index");
		read_bulk(prefix, payload, result);
		c_reader suffix(header, summary.m_packages);
		const auto packages = name_batch(suffix);
		require_data(packages.count() * 4 == suffix.left(), "invalid Zen package name numbers");
		check_dependencies(header, summary, exports, imports);

		c_reader objects(header, summary.m_imports);
		for (size_t i = 0; i < imports; ++i)
			check_object(objects.read<uint64_t>(), 0, packages.count(), hashes);
		for (size_t i = 0; i < exports; ++i) {
			const auto entry = objects.read<s_export>();
			require_data(entry.m_offset <= payload && entry.m_size <= payload - entry.m_offset, "Zen export goes past the package");
			require_data(entry.m_name.m_index < names.count() && entry.m_filter <= 2, "invalid Zen export");
			for (const auto index : { entry.m_outer, entry.m_class, entry.m_super, entry.m_template })
				check_object(index, exports, packages.count(), hashes);
		}
		check_commands(header, summary, exports);

		result.m_names = decode_names(names);
		result.m_package = result.m_names[summary.m_name.m_index];
		number_name(result.m_package, summary.m_name.m_number);
		check_path(result.m_package);
		require_data(result.m_package.starts_with("/Game/"), "not a Game package");
		result.m_imports = decode_names(packages);
		for (auto& path : result.m_imports) {
			number_name(path, suffix.read<uint32_t>());
			check_path(path);
		}

		std::vector<bool> referenced(packages.count());
		const auto reference = [&](uint64_t index) {
			if ((index >> 62) == 2)
				referenced[(index >> 32) & 0x3fffffff] = true;
		};
		objects = c_reader(header, summary.m_imports);
		for (size_t i = 0; i < imports; ++i)
			reference(objects.read<uint64_t>());
		std::vector<std::pair<uint64_t, uint64_t>> ranges;
		size_t name_bytes = 0;
		for (size_t i = 0; i < exports; ++i) {
			const auto entry = objects.read<s_export>();
			if (entry.m_size)
				ranges.emplace_back(entry.m_offset, entry.m_offset + entry.m_size);
			for (const auto index : { entry.m_outer, entry.m_class, entry.m_super, entry.m_template })
				reference(index);
			const auto& base = result.m_names[entry.m_name.m_index];
			name_bytes += base.size();
			require_data(name_bytes <= max_header, "Zen export names are too large");
			auto& name = result.m_exports.emplace_back(base);
			number_name(name, entry.m_name.m_number);
			if (entry.m_class == skeletal_mesh) {
				result.m_skeletal_meshes.push_back(name);
				if (keep_layout || result.m_skeletal_meshes.size() == 1)
					result.m_skeletal_ranges.emplace_back(entry.m_offset, entry.m_size);
			} else if (entry.m_class == skeleton) {
				result.m_skeleton_exports.push_back(name);
			} else if (entry.m_class == material_interface || entry.m_class == material || entry.m_class == material_instance ||
				entry.m_class == material_instance_constant || entry.m_class == material_instance_dynamic) {
				result.m_material_exports.push_back(name);
			}
		}
		std::sort(ranges.begin(), ranges.end());
		for (size_t i = 1; i < ranges.size(); ++i)
			require_data(ranges[i].first >= ranges[i - 1].second, "overlapping Zen exports");
		classify_imports(referenced, result);
		if (result.m_skeletal_meshes.size() == 1) {
			try {
				result.m_rig = read_cooked_rig(bytes, result);
			} catch (const c_data_error&) {
				// The validated tables are still usable without the optional native mesh data.
			}
		}
		if (!keep_layout) {
			result.m_names = decltype(result.m_names){};
			result.m_skeletal_ranges = decltype(result.m_skeletal_ranges){};
		}
		return result;
	}
}
