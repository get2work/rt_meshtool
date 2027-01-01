// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "core/sp/pack_hash.h"
#include "core/sp/zen.h"
#include "core/unity/bytes.h"

// small zen packages with made up content, put together without the writer that they test
namespace rt_meshtool::sp_fixture {
	struct s_made_package {
		std::vector<std::string> m_names; // 0: None, 1: of the package
		std::vector<std::pair<std::string, uint32_t>> m_packages;
		std::vector<uint64_t> m_imports, m_hashes;
		std::vector<int32_t> m_entries;
		std::vector<std::array<int64_t, 4>> m_bulk; // offset, duplicate, size, flags
		byte_buffer m_data;
		std::string m_export; // empty: called like the package

		uint32_t name(std::string_view text) {
			for (uint32_t i = 0; i < m_names.size(); ++i)
				if (m_names[i] == text)
					return i;
			m_names.emplace_back(text);
			return static_cast<uint32_t>(m_names.size() - 1);
		}
	};

	inline void hashed_names(c_writer& out, const std::vector<std::string>& names) {
		out.write(static_cast<uint32_t>(names.size()));
		if (names.empty())
			return;
		c_writer lengths, text;
		for (const auto& name : names) {
			// of the wide ones only what has two bytes in utf-8
			std::vector<uint16_t> wide;
			bool plain = true;
			for (size_t i = 0; i < name.size(); ++i) {
				const auto byte = static_cast<uint8_t>(name[i]);
				plain = plain && byte < 0x80;
				wide.push_back(byte < 0x80 ? byte : static_cast<uint16_t>((byte & 0x1f) << 6 | (static_cast<uint8_t>(name[i + 1]) & 0x3f)));
				i += byte >= 0x80;
			}
			lengths.write(static_cast<uint8_t>(wide.size() >> 8 | (plain ? 0 : 0x80)));
			lengths.write(static_cast<uint8_t>(wide.size()));
			if (plain)
				text.add(name);
			else
				text.list<uint16_t>(wide);
		}
		out.write(static_cast<uint32_t>(text.size()));
		out.write<uint64_t>(0xc1640000);
		for (const auto& name : names)
			out.write(sp::name_hash(name));
		out.add(lengths.take());
		out.add(text.take());
	}

	inline byte_buffer package_file(s_made_package made) {
		const auto leaf = made.m_export.empty() ? made.m_names.at(1).substr(made.m_names.at(1).rfind('/') + 1) : made.m_export;
		const uint32_t leaf_index = made.name(leaf);
		c_writer out;
		out.zeros(52);
		for (const uint32_t each : { 3u, 522u, 1012u, 0u, 1u })
			out.write(each);
		out.zeros(20); // one custom version
		hashed_names(out, made.m_names);
		out.write<uint64_t>((8 - out.size() % 8) % 8);
		out.align(8);
		out.write<uint64_t>(32 * made.m_bulk.size());
		for (const auto& [offset, duplicate, size, flags] : made.m_bulk) {
			out.write(offset);
			out.write(duplicate);
			out.write(size);
			out.write(static_cast<uint64_t>(flags));
		}
		std::vector<uint32_t> summary{ 1, 0, 1, 0, 0x80000200, 1000 };
		const auto section = [&] { summary.push_back(static_cast<uint32_t>(out.size())); };
		section();
		out.list<uint64_t>(made.m_hashes);
		section();
		out.list<uint64_t>(made.m_imports);
		section();
		out.zeros(8);
		out.write<uint64_t>(made.m_data.size());
		out.write(leaf_index);
		out.zeros(4);
		out.write(UINT64_MAX);
		out.write<uint64_t>(0x4000000000000001); // a class that nobody looks at
		out.write(UINT64_MAX);
		out.write(UINT64_MAX);
		out.write(sp::package_id(leaf));
		out.write<uint32_t>(11);
		out.zeros(4);
		section();
		out.zeros(12);
		out.write<uint32_t>(1);
		section();
		out.zeros(12);
		out.write(static_cast<uint32_t>(made.m_entries.size()));
		out.zeros(4);
		section();
		out.list<int32_t>(made.m_entries);
		section();
		std::vector<std::string> packages;
		for (const auto& each : made.m_packages)
			packages.push_back(each.first);
		hashed_names(out, packages);
		for (const auto& each : made.m_packages)
			out.write(each.second);
		summary[1] = static_cast<uint32_t>(out.size());
		out.add(made.m_data);
		out.write<uint32_t>(0x9e2a83c1);
		auto file = out.take();
		std::memcpy(file.data(), summary.data(), 52);
		return file;
	}

	// writes tagged properties
	class c_made_properties {
	public:
		explicit c_made_properties(s_made_package& package) : m_package(package) {}

		void add(std::string_view name, std::initializer_list<std::pair<std::string_view, int32_t>> type, uint8_t flags, byte_view value) {
			put_name(name);
			for (const auto& [part, inner] : type) {
				put_name(part);
				m_out.write(inner);
			}
			m_out.write(static_cast<uint32_t>(value.size()));
			m_out.write(flags);
			m_out.add(value);
		}

		template <typename type> void number(std::string_view name, std::string_view kind, const type& value) {
			add(name, { { kind, 0 } }, 0, { reinterpret_cast<const uint8_t*>(&value), sizeof(value) });
		}

		void structs(std::string_view name, std::string_view kind, std::initializer_list<byte_buffer> items) {
			c_writer list;
			list.write(static_cast<uint32_t>(items.size()));
			for (const auto& each : items)
				list.add(each);
			add(name, { { "ArrayProperty", 1 }, { "StructProperty", 1 }, { kind, 0 } }, 0, list.take());
		}

		byte_buffer done() {
			put_name("None");
			return m_out.take();
		}

	private:
		void put_name(std::string_view name) {
			m_out.write(m_package.name(name));
			m_out.zeros(4);
		}

		s_made_package& m_package;
		c_writer m_out;
	};

	// 4 x 4 pixels, one level
	inline s_made_package texture_sample(std::string_view format) {
		s_made_package made;
		made.m_names = { "None", "/Game/Made/T_Sample" };
		made.m_packages = { { "/Game/Made/Other", 5 } };
		made.m_hashes = { 7 };
		made.m_imports = { 0x8000000000000000 };
		made.m_entries = { -1 };
		c_made_properties properties(made);
		const std::array<uint32_t, 2> size{ 4, 4 };
		const std::array<uint64_t, 2> id{ 1, 2 };
		properties.add("ImportedSize", { { "StructProperty", 1 }, { "IntPoint", 0 } }, 8, { reinterpret_cast<const uint8_t*>(&size), 8 });
		properties.add("LightingGuid", { { "StructProperty", 1 }, { "Guid", 0 } }, 8, { reinterpret_cast<const uint8_t*>(&id), 16 });
		properties.add("SRGB", { { "BoolProperty", 0 } }, 16, {});
		const auto format_index = made.name(format);
		c_writer out;
		out.zeros(1);
		out.add(properties.done());
		out.zeros(4);
		out.write<uint32_t>(0x50005);
		out.write<uint32_t>(1);
		out.write<uint32_t>(1);
		out.write(format_index);
		out.zeros(4);
		const auto start = out.size();
		out.zeros(24);
		out.write(size);
		out.write<uint32_t>(1);
		out.write(static_cast<int32_t>(format.size() + 1));
		out.add(format);
		out.zeros(5);
		out.write<uint32_t>(1);
		out.zeros(4);
		made.m_bulk = { { static_cast<int64_t>(out.size()), -1, 16, 0x48 } };
		out.zeros(16);
		out.write(size);
		out.write<uint32_t>(1);
		out.zeros(4);
		const uint64_t skip = out.size() - start;
		out.zeros(8);
		made.m_data = out.take();
		std::memcpy(made.m_data.data() + start, &skip, 8);
		return made;
	}

	inline s_made_package material_sample() {
		s_made_package made;
		made.m_names = { "None", "/Game/Made/MI_Sample" };
		made.m_packages = { { "/Game/Made/M_Parent", 0 }, { "/Game/Made/T_1", 0 }, { "/Game/Made/T_2", 0 }, { "/Game/Made/T_3", 0 } };
		for (const auto& each : made.m_packages)
			made.m_hashes.push_back(sp::package_id(each.first.substr(each.first.rfind('/') + 1)));
		constexpr uint64_t imported = 0x8000000000000000, both = 0x100000001;
		made.m_imports = { imported + both, imported, 0x4000000000000002, imported + 2 * both, imported + 3 * both };
		made.m_entries = { -2, -1, -4, -5 };
		const auto entry = [&](std::string_view parameter, std::string_view kind, const auto& value) {
			c_made_properties info(made);
			info.number("Name", "NameProperty", std::array<uint32_t, 2>{ made.name(parameter), 0 });
			c_made_properties all(made);
			all.add("ParameterInfo", { { "StructProperty", 1 }, { "MaterialParameterInfo", 0 } }, 0, info.done());
			if constexpr (sizeof(value) == 16)
				all.add("ParameterValue", { { "StructProperty", 1 }, { "LinearColor", 0 } }, 8, { reinterpret_cast<const uint8_t*>(&value), 16 });
			else
				all.number("ParameterValue", kind, value);
			return all.done();
		};
		c_made_properties streamed(made);
		streamed.number("SamplingScale", "FloatProperty", 1.f);
		streamed.number("TextureName", "NameProperty", std::array<uint32_t, 2>{ made.name("T_1"), 0 });
		const auto streaming = streamed.done();
		c_made_properties properties(made);
		properties.number("Parent", "ObjectProperty", int32_t{ -2 });
		properties.structs("ScalarParameterValues", "ScalarParameterValue", { entry("Shine", "FloatProperty", 1.f), entry("RefractionDepthBias", "FloatProperty", 0.f) });
		properties.structs("VectorParameterValues", "VectorParameterValue", { entry("Tint", "", std::array{ 1.f, 1.f, 1.f, 1.f }), entry("Emissive Color", "", std::array{ 0.f, 0.f, 0.f, 1.f }) });
		properties.structs("TextureParameterValues", "TextureParameterValue", { entry("NormalMap", "ObjectProperty", int32_t{ -1 }), entry("Mask", "ObjectProperty", int32_t{ -4 }), entry("BaseMap", "ObjectProperty", int32_t{ -5 }) });
		properties.structs("TextureStreamingData", "MaterialTextureInfo", { streaming });
		c_writer out;
		out.zeros(1);
		out.add(properties.done());
		out.add("behind"); // what the engine has after the properties
		made.m_data = out.take();
		return made;
	}
}
