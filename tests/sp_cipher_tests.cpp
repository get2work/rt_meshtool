// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <type_traits>

#include "core/sp/archive_cipher.h"

using namespace rt_meshtool;
using sp::c_archive_cipher;

static_assert(!std::is_copy_constructible_v<c_archive_cipher> && !std::is_copy_assignable_v<c_archive_cipher>);

namespace {
	class c_key_setting {
	public:
		explicit c_key_setting(const wchar_t* path) {
			const DWORD size = GetEnvironmentVariableW(variable, nullptr, 0);
			if (size) {
				m_previous.emplace(size, L'\0');
				if (GetEnvironmentVariableW(variable, m_previous->data(), size) != size - 1)
					throw std::runtime_error("cannot save the key file setting");
			} else if (GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
				throw std::runtime_error("cannot query the key file setting");
			}
			if ((path || m_previous) && !SetEnvironmentVariableW(variable, path))
				throw std::runtime_error("cannot set the test key file");
		}

		~c_key_setting() {
			if (m_previous)
				CHECK(SetEnvironmentVariableW(variable, m_previous->c_str()));
			else
				CHECK(SetEnvironmentVariableW(variable, nullptr) || GetLastError() == ERROR_ENVVAR_NOT_FOUND);
		}
		c_key_setting(const c_key_setting&) = delete;
		c_key_setting& operator=(const c_key_setting&) = delete;

	private:
		static constexpr auto variable = L"RT_MESHTOOL_SP_KEYS";
		std::optional<std::wstring> m_previous;
	};

	constexpr std::array<uint8_t, 16> guid{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

	// FIPS 197, appendix C.3: key bytes 0 through 31
	constexpr std::array<uint8_t, 16> ciphertext{
		0x8e, 0xa2, 0xb7, 0xca, 0x51, 0x67, 0x45, 0xbf, 0xea, 0xfc, 0x49, 0x90, 0x4b, 0x49, 0x60, 0x89
	};
	constexpr std::array<uint8_t, 16> plaintext{
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
	};

	std::string sequence(unsigned count) {
		constexpr std::string_view digits = "01234567" "89abcdef";
		std::string text;
		for (unsigned i = 0; i < count; ++i) {
			text += digits[i >> 4];
			text += digits[i & 15];
		}
		return text;
	}

	void write_rows(const std::filesystem::path& file, const std::string& rows) {
		std::ofstream out(file, std::ios::binary);
		out << rows;
		out.close();
		if (!out)
			throw std::runtime_error("cannot write synthetic key rows");
	}

	bool refused(byte_view id = guid) {
		try {
			const c_archive_cipher cipher(L"sample.utoc", id);
		} catch (const c_data_error& error) {
			return error.kind() == problem_kind::not_supported;
		}
		return false;
	}

	void check_vector(const c_archive_cipher& cipher) {
		byte_buffer data(ciphertext.begin(), ciphertext.end());
		data.insert(data.end(), ciphertext.begin(), ciphertext.end());
		cipher.decrypt(data);
		CHECK(std::equal(plaintext.begin(), plaintext.end(), data.begin()));
		CHECK(std::equal(plaintext.begin(), plaintext.end(), data.begin() + 16));
	}
}

TEST(sp_cipher_vector) {
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	write_rows(file, sequence(16) + "|" + sequence(32));
	const c_archive_cipher cipher(L"sample.pak", guid);
	cipher.decrypt({});
	check_vector(cipher);
	byte_buffer partial(17, 42);
	const auto before = partial;
	try {
		cipher.decrypt(partial);
		CHECK(false);
	} catch (const c_data_error& error) {
		CHECK(error.kind() == problem_kind::game_unreadable);
	}
	CHECK(partial == before);
	check_vector(cipher);
}

TEST(sp_cipher_selection) {
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	const auto id = sequence(16) + "|";
	const auto right = id + "0x" + sequence(32) + "\r\n";
	const auto other = id + std::string(64, '0') + "\n";
	const auto wrong_id = "sample.utoc|" + std::string(32, 'f') + "|" + std::string(64, '0') + "\n";
	const auto legacy = std::string(32, '0') + "|" + sequence(32) + "\n";
	write_rows(file, "else.pak|" + right);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, wrong_id + "else.pak|" + right + legacy);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, wrong_id);
	CHECK(refused());
	write_rows(file, "else.pak|" + std::string(32, 'f') + "|" + sequence(32));
	CHECK(refused());
	write_rows(file, "folder/sample.utoc|" + right);
	CHECK(refused());
	write_rows(file, legacy + "sample.utoc|" + legacy);
	CHECK(refused());
	write_rows(file, right + "else.pak|" + right + "sample.utoc|" + right);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, "else.pak|" + other + "sample.utoc|" + right);
	CHECK(refused());
	write_rows(file, "sample.utoc|" + right + "sample.pak|" + other);
	CHECK(refused());
	write_rows(file, other + "sample.utoc|" + right);
	CHECK(refused());
	write_rows(file, right + other);
	CHECK(refused());
}

TEST(sp_cipher_zero_guid) {
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	constexpr std::array<uint8_t, 16> zero{};
	const auto id = std::string(32, '0') + "|";
	const auto right = id + "0x" + sequence(32) + "\r\n";
	const auto other = id + std::string(64, '0') + "\n";
	write_rows(file, "\xef\xbb\xbf" + other + "Sample.PAK|" + right + "unrelated.pak|" + other);
	check_vector(c_archive_cipher(L"folder/sample.utoc", zero));
	write_rows(file, other + right + "sample.pak|" + other + "sample.utoc|" + right + "sample.utoc|" + right + other);
	check_vector(c_archive_cipher(L"sample.utoc", zero));
	write_rows(file, "else.pak|" + other + right);
	check_vector(c_archive_cipher(L"sample.utoc", zero));
	write_rows(file, "sample.utoc|" + right + "sample.utoc|" + other + right);
	CHECK(refused(zero));
	write_rows(file, "sample.pak|" + right + "Sample.PAK|" + other + right);
	CHECK(refused(zero));
	write_rows(file, right + other);
	CHECK(refused(zero));
	write_rows(file, "else.pak|" + right + "sample.utoc|" + sequence(16) + "|" + sequence(32));
	CHECK(refused(zero));
}

TEST(sp_cipher_ue_guid) {
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	const auto key = "|" + sequence(32) + "\n";
	const auto dashed = "03020100-0706-0504-0B0A-09080F0E0D0C" + key;
	const auto words = "03020100-07060504-0b0a0908-0f0e0d0c" + key;
	write_rows(file, dashed);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, "else.pak|" + words);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, dashed + words + sequence(16) + key);
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, dashed + "sample.utoc|" + sequence(16) + "|" + std::string(64, '0'));
	CHECK(refused());
	auto compact = words;
	std::erase(compact, '-');
	write_rows(file, compact);
	CHECK(refused());
	write_rows(file, "00010203-0405-0607-0809-0a0b0c0d0e0f" + key);
	CHECK(refused());
	write_rows(file, dashed + "03020100-0706-0504-0b0a_09080f0e0d0c" + key);
	CHECK(refused());
	write_rows(file, dashed + "03020100-07060504-0b0a090-80f0e0d0c" + key);
	CHECK(refused());
}

TEST(sp_cipher_field_spacing) {
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	const auto id = "\t " + sequence(16) + " \t|\t ";
	const auto key = sequence(32);
	const auto named = " \tsample.utoc\t |" + id + "0x" + key + " \t\r\n";
	write_rows(file, " \t\r\n" + named + "\t \n");
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, id + key + " \t");
	check_vector(c_archive_cipher(L"sample.utoc", guid));
	write_rows(file, named + "sample.utoc|" + sequence(16) + "|" + std::string(64, '0'));
	CHECK(refused());
	write_rows(file, id + "0x " + key);
	CHECK(refused());
	write_rows(file, id + key.substr(0, 32) + "\t" + key.substr(32));
	CHECK(refused());
	write_rows(file, sequence(8) + " " + sequence(16).substr(16) + "|" + key);
	CHECK(refused());
}

// for the window, where nobody sets environment variables
TEST(sp_cipher_usual_file) {
	const auto usual = std::filesystem::absolute(work / "usual.txt"), other = std::filesystem::absolute(work / "other.txt");
	struct s_reset {
		~s_reset() { sp::use_key_file({}); }
	} reset;
	{
		const c_key_setting unset(nullptr);
		sp::use_key_file(usual);
		CHECK(refused()); // not there yet
		write_rows(usual, sequence(16) + "|" + sequence(32));
		check_vector(c_archive_cipher(L"sample.utoc", guid));
		sp::use_key_file(L"usual.txt");
		CHECK(refused());
		sp::use_key_file({});
		CHECK(refused());
	}
	sp::use_key_file(usual);
	write_rows(other, sequence(16) + "|" + std::string(63, '0'));
	const c_key_setting setting(other.c_str()); // the variable wins, also with a file that is wrong
	CHECK(refused());
	write_rows(usual, "damaged");
	write_rows(other, sequence(16) + "|" + sequence(32));
	check_vector(c_archive_cipher(L"sample.utoc", guid));
}

TEST(sp_cipher_missing_and_invalid) {
	{
		const c_key_setting unset(nullptr);
		CHECK(refused());
	}
	const auto file = std::filesystem::absolute(work / "rows.txt");
	const c_key_setting setting(file.c_str());
	CHECK(refused());
	const auto id = sequence(16) + "|";
	write_rows(file, id + sequence(32));
	CHECK(!refused());
	const auto relative = file.lexically_relative(std::filesystem::current_path());
	if (!relative.empty()) {
		const c_key_setting local(relative.c_str());
		CHECK(refused());
	}
	CHECK(!refused());
	CHECK(refused(byte_view(guid).first(15)));
	CHECK(refused(std::array<uint8_t, 17>{}));
	auto wrong = guid;
	std::swap(wrong[0], wrong[1]);
	CHECK(refused(wrong));
	write_rows(file, id + sequence(31));
	CHECK(refused());
	write_rows(file, id + sequence(33));
	CHECK(refused());
	write_rows(file, id + sequence(31) + "gg");
	CHECK(refused());
	write_rows(file, sequence(15) + "|" + sequence(32));
	CHECK(refused());
	write_rows(file, id + sequence(32) + std::string(1024 * 1024, '\n'));
	CHECK(refused());
}
