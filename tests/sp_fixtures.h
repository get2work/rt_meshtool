// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <fstream>
#include <initializer_list>

#include "core/unity/bytes.h"

namespace rt_meshtool::sp_fixture {
	inline byte_buffer fake_pe(uint32_t timestamp, uint32_t checksum) {
		// PE32+ with a single zero-filled data section and no entry point.
		c_writer pe;
		pe.add("MZ");
		pe.zeros(0x3c - pe.size());
		pe.write<uint32_t>(0x80);
		pe.zeros(0x80 - pe.size());
		pe.add("PE");
		pe.zeros(2);
		pe.write<uint16_t>(0x8664); // AMD64
		pe.write<uint16_t>(1);
		pe.write(timestamp);
		pe.zeros(8);
		pe.write<uint16_t>(0xf0);
		pe.write<uint16_t>(0x22);
		pe.write<uint16_t>(0x20b);
		pe.zeros(0xa4 - pe.size());
		pe.write<uint32_t>(0x200); // uninitialized data
		pe.zeros(8);
		pe.write<uint64_t>(0x140000000);
		pe.write<uint32_t>(0x1000); // section alignment
		pe.write<uint32_t>(0x200); // file alignment
		pe.write<uint16_t>(6);
		pe.zeros(6);
		pe.write<uint16_t>(6);
		pe.zeros(6);
		pe.write<uint32_t>(0x2000); // image size
		pe.write<uint32_t>(0x200); // headers
		pe.write(checksum);
		pe.write<uint16_t>(2);
		pe.zeros(0x104 - pe.size());
		pe.write<uint32_t>(16);
		pe.zeros(0x188 - pe.size());
		pe.add(".bss");
		pe.zeros(4);
		pe.write<uint32_t>(0x200);
		pe.write<uint32_t>(0x1000);
		pe.zeros(20);
		pe.write<uint32_t>(0xc0000080);
		pe.align(0x200);
		return pe.take();
	}

	inline void game(const std::filesystem::path& root) {
		const auto binaries = root / "Binaries" / "Win64";
		std::filesystem::create_directories(binaries);
		std::filesystem::create_directories(root / "Saved" / "PersistentDownloadDir" / "Paks");
		const auto bytes = fake_pe(0x12345678, 0xabcdef01);
		std::ofstream file(binaries / "SilverPalaceClient-Win64-Shipping.exe", std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
	}

	inline void names(c_writer& out, std::initializer_list<std::string_view> texts) {
		uint32_t bytes = 0;
		for (const auto text : texts) {
			require_data(text.size() < 1024, "a fixture name is too long");
			bytes += static_cast<uint32_t>(text.size());
		}
		out.write(static_cast<uint32_t>(texts.size()));
		out.write(bytes);
		out.zeros(8 + 8 * texts.size()); // synthetic names have no cached hashes
		for (const auto text : texts) {
			out.write(static_cast<uint8_t>(text.size() >> 8));
			out.write(static_cast<uint8_t>(text.size()));
		}
		for (const auto text : texts)
			out.add(text);
	}

	inline byte_buffer zen(std::string_view package) {
		constexpr uint64_t mesh_class = 0x42d93e6acfce1861; // /Script/Engine.SkeletalMesh
		c_writer out;
		out.zeros(52);
		out.write<uint32_t>(3);
		out.write<uint32_t>(522);
		out.write<uint32_t>(1012);
		out.zeros(8); // licensee and custom versions
		names(out, { package.substr(package.rfind('/') + 1), package });
		out.write<uint64_t>((8 - out.size() % 8) % 8);
		out.align(8);
		out.write<uint64_t>(32);
		out.write<int64_t>(0);
		out.write<int64_t>(-1);
		out.zeros(16); // empty inline bulk

		const auto offset = [&] { return static_cast<uint32_t>(out.size()); };
		const auto hashes = offset();
		out.write<uint64_t>(1);
		out.write<uint64_t>(2);
		const auto imports = offset();
		out.write(mesh_class);
		out.write<uint64_t>(0x8000000000000000);
		out.write<uint64_t>(0x8000000100000001);
		const auto exports = offset();
		out.write<uint64_t>(0);
		out.write<uint64_t>(4);
		out.zeros(8); // mapped name 0
		out.write<uint64_t>(UINT64_MAX);
		out.write(mesh_class);
		out.write<uint64_t>(UINT64_MAX);
		out.write<uint64_t>(UINT64_MAX);
		out.write<uint64_t>(3);
		out.write<uint32_t>(11);
		out.zeros(4);
		const auto bundles = offset();
		out.zeros(12);
		out.write<uint32_t>(1);
		const auto dependencies = offset();
		out.zeros(12);
		out.write<uint32_t>(2);
		out.zeros(4);
		const auto entries = offset();
		out.write<int32_t>(-2);
		out.write<int32_t>(-3);
		const auto packages = offset();
		names(out, { "/Game/Test/MI_Cloth", "/Game/Test/Unit_Skeleton" });
		out.zeros(8);
		const auto header = offset();
		out.zeros(4); // opaque export payload
		const uint32_t summary[] = { 1, header, 1, 0, 0x80000200, header + 16, hashes, imports, exports, bundles, dependencies, entries, packages };
		static_assert(sizeof(summary) == 52);
		auto bytes = out.take();
		std::memcpy(bytes.data(), summary, sizeof(summary));
		return bytes;
	}
}
