// SPDX-License-Identifier: GPL-3.0-or-later
#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <fstream>
#include <memory>
#include <optional>
#include <miniz.h>

#include "core/sp/pak.h"
#include "sp_fixtures.h"
#include "test.h"

using namespace rt_meshtool;

namespace {
	constexpr std::string_view hero_folder = "ArtRes/CharRes/Hero/Susan/Default/Role/Meshes/Combat/";
	constexpr std::string_view body = "SK_SusanDefault_C_Body01";
	enum class storage { stored, full, oodle, zlib };
	enum class encryption { none, index, payload, both };

	// Isolate the fixture from any operator setting, including during missing-key checks.
	class c_pak_keys {
	public:
		explicit c_pak_keys(const std::filesystem::path& work) : m_path(std::filesystem::absolute(work / "rows.txt")) {
			const DWORD size = GetEnvironmentVariableW(variable, nullptr, 0);
			if (size) {
				m_previous.emplace(size, L'\0');
				require_data(GetEnvironmentVariableW(variable, m_previous->data(), size) == size - 1, "cannot save the key file setting");
			} else {
				require_data(GetLastError() == ERROR_ENVVAR_NOT_FOUND, "cannot query the key file setting");
			}
			require_data(SetEnvironmentVariableW(variable, m_path.c_str()) != 0, "cannot set the test key file");
		}
		~c_pak_keys() {
			CHECK(SetEnvironmentVariableW(variable, m_previous ? m_previous->c_str() : nullptr));
		}
		c_pak_keys(const c_pak_keys&) = delete;
		c_pak_keys& operator=(const c_pak_keys&) = delete;

		void write(bool correct = true) const {
			std::ofstream out(m_path, std::ios::binary);
			out.exceptions(std::ios::badbit | std::ios::failbit);
			out << "sample.pak|" << std::string(32, 'a') << '|' << std::string(64, correct ? 'b' : 'c') << '\n';
			out.close();
		}

	private:
		static constexpr auto variable = L"RT_MESHTOOL_SP_KEYS";
		std::filesystem::path m_path;
		std::optional<std::wstring> m_previous;
	};

	struct s_sample {
		byte_buffer m_bytes;
		size_t m_entry = 0;
		size_t m_payload = 0;
		size_t m_directory_field = 0;
		size_t m_encoded = 0;
		size_t m_location = 0;
		size_t m_footer = 0;
	};
}

static void pak_string(c_writer& out, std::string_view text) {
	out.write(static_cast<uint32_t>(text.size() + 1));
	out.add(text);
	out.zeros(1);
}

static byte_buffer compressed(byte_view raw) {
	const auto length = static_cast<mz_ulong>(raw.size());
	auto size = mz_compressBound(length);
	byte_buffer bytes(size);
	require_data(mz_compress(bytes.data(), &size, raw.data(), length) == MZ_OK, "cannot pack the fixture");
	bytes.resize(size);
	return bytes;
}

static void encrypt_fixture(std::span<uint8_t> bytes) {
	std::array<uint8_t, 32> key{};
	key.fill(0xbb);
	BCRYPT_KEY_HANDLE handle = nullptr;
	require_data(BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &handle, nullptr, 0, key.data(), static_cast<ULONG>(key.size()), 0)),
		"cannot create the fixture key");
	const std::unique_ptr<void, decltype(&BCryptDestroyKey)> owner(handle, &BCryptDestroyKey);
	const auto size = static_cast<ULONG>(bytes.size());
	ULONG written = 0;
	require_data(BCRYPT_SUCCESS(BCryptEncrypt(handle, bytes.data(), size, nullptr, nullptr, 0, bytes.data(), size, &written, 0)) && written == size,
		"cannot encrypt the fixture");
}

static void encrypt_index(std::span<uint8_t> bytes, uint8_t* hash) {
	require_data(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), hash, 20)),
		"cannot hash the fixture index");
	encrypt_fixture(bytes);
}

static void pad(c_writer& out, size_t start) {
	while ((out.size() - start) % 16)
		out.write<uint8_t>(0xa5);
}

static s_sample sample(storage kind, std::string_view stem = body, std::string_view folder = hero_folder, encryption mode = encryption::none) {
	const bool index = mode == encryption::index || mode == encryption::both;
	const bool payload = mode == encryption::payload || mode == encryption::both;
	const uint32_t encrypted_bit = payload ? 1u << 22 : 0;
	s_sample made;
	const auto raw = sp_fixture::zen("/Game/" + std::string(folder) + std::string(stem));
	std::vector<byte_buffer> blocks;
	const auto block_size = static_cast<uint32_t>((raw.size() + 1) / 2);
	if (kind == storage::zlib) {
		blocks.push_back(compressed(byte_view(raw).first(block_size)));
		blocks.push_back(compressed(byte_view(raw).subspan(block_size)));
	} else if (kind == storage::oodle) {
		byte_buffer stored = { 0xcc, 6 }; // one stored Kraken quantum
		stored.insert(stored.end(), raw.begin(), raw.end());
		blocks.push_back(std::move(stored));
	}
	const uint32_t method = kind == storage::zlib ? 2 : kind == storage::oodle ? 1 : 0;
	uint64_t size = method ? 0 : raw.size();
	const auto stored = [payload](size_t bytes) { return payload ? (bytes + 15) / 16 * 16 : bytes; };
	for (const auto& block : blocks)
		size += stored(block.size());
	c_writer file;
	file.zeros(53); // empty non-package, so neither the record nor its directory location starts at zero
	made.m_entry = file.size();
	const auto full_record = [&](c_writer& out, uint64_t offset) {
		out.write(offset);
		out.write(size);
		out.write<uint64_t>(raw.size());
		out.write(method);
		out.zeros(20);
		if (method) {
			out.write(static_cast<uint32_t>(blocks.size()));
			uint64_t start = kind == storage::zlib ? 89 : 73;
			for (const auto& block : blocks) {
				out.write(start);
				out.write(start + block.size());
				start += stored(block.size());
			}
		}
		out.write<uint8_t>(payload ? 1 : 0);
		out.write<uint32_t>(kind == storage::zlib ? block_size : kind == storage::oodle ? static_cast<uint32_t>(raw.size()) : 0);
	};
	full_record(file, 0);
	made.m_payload = file.size();
	if (!method)
		blocks.push_back(raw);
	for (const auto& block : blocks) {
		file.add(block);
		if (payload)
			pad(file, made.m_payload);
	}

	c_writer compact;
	compact.write<uint32_t>(0xe0000000);
	compact.zeros(8);
	const auto record = compact.size();
	if (kind == storage::zlib) {
		compact.write<uint32_t>(0xe10000bf | encrypted_bit); // method 2, two blocks, explicit size, narrow fields
		compact.write(block_size);
		compact.write(static_cast<uint32_t>(made.m_entry));
		compact.write(static_cast<uint32_t>(raw.size()));
		compact.write(static_cast<uint32_t>(size));
		for (const auto& block : blocks)
			compact.write(static_cast<uint32_t>(block.size()));
	} else if (kind != storage::full) {
		compact.write<uint32_t>((method ? 0x00800040 : 0) | encrypted_bit); // wide fields
		compact.write<uint64_t>(made.m_entry);
		compact.write<uint64_t>(raw.size());
		if (method) {
			compact.write(size);
			if (payload)
				compact.write(static_cast<uint32_t>(blocks.front().size()));
		}
	}
	c_writer dirs;
	dirs.write<uint32_t>(2);
	pak_string(dirs, "/");
	dirs.write<uint32_t>(1);
	pak_string(dirs, "Empty.txt");
	dirs.write<int32_t>(0);
	pak_string(dirs, "/" + std::string(folder));
	dirs.write<uint32_t>(1);
	pak_string(dirs, std::string(stem) + ".uasset");
	const auto location_field = dirs.size();
	const auto location = kind == storage::full ? -1 : static_cast<int32_t>(record);
	dirs.write(location);
	if (index)
		pad(dirs, 0);

	const auto primary = file.size();
	pak_string(file, "../../../SilverPalace\\Content/");
	file.write<uint32_t>(2);
	file.zeros(8);
	file.write<uint32_t>(kind == storage::zlib ? 1 : 0);
	const auto hashes_field = file.size();
	if (kind == storage::zlib) {
		file.zeros(8);
		file.write<uint64_t>(32);
		file.zeros(20);
	}
	file.write<uint32_t>(1);
	made.m_directory_field = file.size();
	file.zeros(8);
	file.write<uint64_t>(dirs.size());
	file.zeros(20);
	file.write(static_cast<uint32_t>(compact.size()));
	made.m_encoded = file.size() + record;
	file.add(compact.take());
	file.write<uint32_t>(kind == storage::full ? 1 : 0);
	if (kind == storage::full)
		full_record(file, made.m_entry);
	if (index)
		pad(file, primary);
	const uint64_t secondary = file.size();
	if (kind == storage::zlib) {
		file.write<uint32_t>(2);
		file.zeros(12); // synthetic path hashes are not used for lookup
		file.write<uint64_t>(1);
		file.write(location);
		file.zeros(4);
	}
	const uint64_t directory = file.size();
	made.m_location = file.size() + location_field;
	file.add(dirs.take());
	made.m_footer = file.size();
	for (int i = 0; i < 16; ++i)
		file.write<uint8_t>(0xaa);
	file.write<uint8_t>(index ? 1 : 0);
	file.write<uint32_t>(0x5a6f12e1);
	file.write<uint32_t>(11);
	file.write<uint64_t>(primary);
	file.write<uint64_t>(secondary - primary);
	file.zeros(20);
	file.add("Oodle");
	file.zeros(27);
	file.add("Zlib");
	file.zeros(28 + 3 * 32);
	made.m_bytes = file.take();
	if (kind == storage::zlib)
		std::memcpy(made.m_bytes.data() + hashes_field, &secondary, sizeof(secondary));
	std::memcpy(made.m_bytes.data() + made.m_directory_field, &directory, sizeof(directory));
	const std::span bytes(made.m_bytes);
	if (payload)
		encrypt_fixture(bytes.subspan(made.m_payload, primary - made.m_payload));
	if (index) {
		if (kind == storage::zlib)
			encrypt_index(bytes.subspan(secondary, directory - secondary), bytes.data() + hashes_field + 16);
		encrypt_index(bytes.subspan(directory, made.m_footer - directory), bytes.data() + made.m_directory_field + 16);
		encrypt_index(bytes.subspan(primary, secondary - primary), bytes.data() + made.m_footer + 41);
	}
	return made;
}

static void save(const std::filesystem::path& path, const s_sample& made) {
	std::ofstream file(path, std::ios::binary);
	file.exceptions(std::ios::badbit | std::ios::failbit);
	file.write(reinterpret_cast<const char*>(made.m_bytes.data()), static_cast<std::streamsize>(made.m_bytes.size()));
	file.close();
}

static bool rejected(const std::filesystem::path& path, const s_sample& made, problem_kind expected = problem_kind::game_unreadable) {
	save(path, made);
	try {
		const std::array<std::string, 1> stems = { std::string(body) };
		sp::read_pak(path, {}, stems);
	} catch (const c_data_error& error) {
		return error.kind() == expected;
	}
	return false;
}

TEST(sp_pak_v11) {
	const auto pak = work / "sample.pak";
	const std::array<std::string, 1> stems = { "sk_susandefault_C_body01" };
	for (const auto kind : { storage::stored, storage::full, storage::zlib, storage::oodle }) {
		save(pak, sample(kind));
		const auto assets = sp::read_pak(pak, {}, stems);
		CHECK(assets.size() == 1);
		if (assets.size() == 1) {
			CHECK(assets.front().m_path == "SilverPalace/Content/" + std::string(hero_folder) + std::string(body) + ".uasset");
			const auto& package = assets.front().m_package;
			CHECK(package.m_package == "/Game/" + std::string(hero_folder) + std::string(body));
			CHECK(!package.m_exports.empty());
			CHECK(!package.m_imports.empty());
		}
	}
}

TEST(sp_pak_index_and_selection) {
	const auto pak = work / "sample.pak";
	std::stop_source stop;
	stop.request_stop();
	CHECK(sp::read_pak(pak, stop.get_token()).empty()); // not even opened
	for (const auto* name : { "SK_Susan_Skeleton", "M_Cloth", "MI_Cloth" }) {
		save(pak, sample(storage::stored, name));
		CHECK(sp::read_pak(pak, {}).size() == 1);
	}
	save(pak, sample(storage::stored, "T_Cloth"));
	CHECK(sp::read_pak(pak, {}).empty());
	save(pak, sample(storage::stored, body, "ArtRes/CharRes/Heroes/"));
	CHECK(sp::read_pak(pak, {}).empty());
	auto made = sample(storage::stored);
	made.m_bytes[made.m_entry + 8] ^= 1; // only a payload read can see the mismatched local header
	save(pak, made);
	const auto index = sp::read_pak(pak, {});
	CHECK(index.size() == 1);
	if (index.size() == 1) {
		CHECK(index.front().m_package.m_package == "/Game/" + std::string(hero_folder) + std::string(body));
		CHECK(index.front().m_package.m_exports.empty());
	}
	const std::array<std::string, 1> other = { "SK_SusanDefault_C_Body" };
	CHECK(sp::read_pak(pak, {}, other).empty());
	CHECK(rejected(pak, made));
}

TEST(sp_pak_encrypted) {
	const auto pak = work / "sample.pak";
	const c_pak_keys keys(work);
	keys.write();
	const std::array<std::string, 1> stems = { std::string(body) };
	for (const auto mode : { encryption::index, encryption::payload, encryption::both }) {
		for (const auto kind : { storage::stored, storage::full, storage::oodle, storage::zlib }) {
			save(pak, sample(kind, body, hero_folder, mode));
			const auto index = sp::read_pak(pak, {});
			CHECK(index.size() == 1 && index.front().m_package.m_exports.empty());
			const auto assets = sp::read_pak(pak, {}, stems);
			CHECK(assets.size() == 1 && !assets.front().m_package.m_exports.empty());
			if (assets.size() == 1)
				CHECK(assets.front().m_package.m_package == "/Game/" + std::string(hero_folder) + std::string(body));
		}
	}
}

TEST(sp_pak_encrypted_catalog) {
	const c_pak_keys keys(work);
	keys.write();
	const auto folder = work / "Content" / "Paks";
	std::filesystem::create_directories(folder);
	save(folder / "sample.pak", sample(storage::oodle, body, hero_folder, encryption::both));
	const std::array<std::string, 1> stems = { std::string(body) };
	const auto assets = sp::scan_game(work, {}, stems);
	CHECK(assets.size() == 1 && !assets.front().m_package.m_skeletal_meshes.empty());
}

TEST(sp_pak_key_required_only_for_selected_data) {
	const auto pak = work / "sample.pak";
	const c_pak_keys keys(work);
	const auto payload = sample(storage::oodle, body, hero_folder, encryption::payload);
	save(pak, payload);
	CHECK(sp::read_pak(pak, {}).size() == 1);
	const std::array<std::string, 1> other = { "SK_Unrelated" };
	CHECK(sp::read_pak(pak, {}, other).empty());
	CHECK(rejected(pak, payload, problem_kind::not_supported));
	const auto index = sample(storage::stored, body, hero_folder, encryption::index);
	CHECK(rejected(pak, index, problem_kind::not_supported));
	keys.write(false);
	CHECK(rejected(pak, index));
	CHECK(rejected(pak, payload));
	keys.write();
	auto changed = index;
	changed.m_bytes[changed.m_footer] ^= 1;
	CHECK(rejected(pak, changed, problem_kind::not_supported));
}

TEST(sp_pak_encrypted_bad_layout) {
	const auto pak = work / "sample.pak";
	const c_pak_keys keys(work);
	keys.write();
	const auto good = sample(storage::zlib, body, hero_folder, encryption::both);
	for (const auto field : { good.m_footer + 33, good.m_footer + 41, good.m_footer - 1, good.m_entry + 68, good.m_payload }) {
		auto made = good;
		made.m_bytes[field] ^= 1;
		CHECK(rejected(pak, made));
	}
	auto short_entry = sample(storage::oodle, body, hero_folder, encryption::payload);
	const auto size = c_reader(short_entry.m_bytes, short_entry.m_encoded + 20).read<uint64_t>() - 1;
	std::memcpy(short_entry.m_bytes.data() + short_entry.m_encoded + 20, &size, sizeof(size));
	save(pak, short_entry);
	try {
		sp::read_pak(pak, {}); // index alone must account for the last AES block
		CHECK(false);
	} catch (const c_data_error& error) {
		CHECK(error.kind() == problem_kind::game_unreadable);
	}
	const auto plain = sample(storage::zlib);
	for (const auto field : { plain.m_footer + 16, plain.m_encoded + 2, plain.m_payload - 5 }) {
		auto made = plain;
		made.m_bytes[field] |= static_cast<uint8_t>(field == plain.m_encoded + 2 ? 0x40 : 1);
		CHECK(rejected(pak, made));
	}
}

TEST(sp_pak_refuses_unsupported) {
	const auto pak = work / "sample.pak";
	const auto good = sample(storage::zlib);
	for (const auto field : { good.m_footer + 21, good.m_footer + 61 + 32, good.m_directory_field - 4 }) {
		auto made = good;
		made.m_bytes[field] ^= 1;
		CHECK(rejected(pak, made, problem_kind::not_supported));
	}
}

TEST(sp_pak_bad_ranges) {
	const auto pak = work / "sample.pak";
	const auto good = sample(storage::zlib);
	for (const auto field : { good.m_footer + 17, good.m_footer + 32, good.m_directory_field + 7, good.m_directory_field + 15,
		good.m_location, good.m_encoded + 8, good.m_encoded + 20, good.m_entry + 52, good.m_payload }) {
		auto made = good;
		made.m_bytes[field] ^= 0x80;
		CHECK(rejected(pak, made));
	}
	auto made = good;
	std::fill_n(made.m_bytes.begin() + made.m_encoded + 4, 4, uint8_t{ 0 });
	CHECK(rejected(pak, made));
	made = good;
	made.m_bytes[made.m_location] = 1; // inside the first record
	CHECK(rejected(pak, made));
	made = sample(storage::full);
	made.m_bytes[made.m_location] = 0xfe;
	CHECK(rejected(pak, made));
	made = sample(storage::stored, body, "ArtRes/CharRes/Hero/../");
	CHECK(rejected(pak, made));
	made.m_bytes.resize(220);
	CHECK(rejected(pak, made));
}
