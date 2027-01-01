// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/archive_cipher.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <memory>
#include <mutex>

#pragma comment(lib, "bcrypt.lib")

namespace rt_meshtool::sp {
	[[noreturn]] static void key_error(const char* detail) {
		refuse_data(detail, problem_kind::not_supported);
	}

	struct s_key_input {
		std::vector<char> m_text;
		std::array<uint8_t, 32> m_candidate{}, m_selected{};

		~s_key_input() {
			if (!m_text.empty())
				SecureZeroMemory(m_text.data(), m_text.size());
			SecureZeroMemory(m_candidate.data(), m_candidate.size());
			SecureZeroMemory(m_selected.data(), m_selected.size());
		}
	};

	namespace {
		std::mutex usual_guard;
		std::wstring usual_file;
	}

	void use_key_file(const std::filesystem::path& file) {
		const std::scoped_lock lock(usual_guard);
		usual_file = file.native();
	}

	static std::wstring key_setting() {
		constexpr auto variable = L"RT_MESHTOOL_SP_KEYS";
		const DWORD size = GetEnvironmentVariableW(variable, nullptr, 0);
		if (size < 2) {
			const std::scoped_lock lock(usual_guard);
			if (usual_file.empty() || GetFileAttributesW(usual_file.c_str()) == INVALID_FILE_ATTRIBUTES)
				key_error("an encrypted archive needs your own key file, archive_keys.txt in the rt_sp folder. See the README");
			return usual_file;
		}
		if (size > 32768)
			key_error("RT_MESHTOOL_SP_KEYS is too long");
		std::wstring value(size, L'\0');
		if (GetEnvironmentVariableW(variable, value.data(), size) != size - 1)
			key_error("cannot read RT_MESHTOOL_SP_KEYS");
		value.pop_back();
		return value;
	}

	static std::filesystem::path key_file() {
		const auto value = key_setting();
		const std::filesystem::path path(value);
		if (!path.is_absolute() || value[1] != L':' || value.find(L':', 2) != value.npos)
			key_error("the archive key file needs an absolute local drive path");
		const auto root = path.root_path();
		const auto drive = GetDriveTypeW(root.c_str());
		if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK)
			key_error("the archive key file must be on a local disk");

		// a local drive can still lead to a share through a directory link
		auto current = root;
		for (const auto& part : path.relative_path()) {
			current /= part;
			const auto flags = GetFileAttributesW(current.c_str());
			if (flags == INVALID_FILE_ATTRIBUTES || (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
				key_error("the archive key file must be available locally without links");
		}
		return path;
	}

	static void read_keys(s_key_input& input) {
		const auto path = key_file();
		const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (opened == INVALID_HANDLE_VALUE)
			key_error("cannot open the archive key file");
		const std::unique_ptr<void, decltype(&CloseHandle)> file(opened, &CloseHandle);
		BY_HANDLE_FILE_INFORMATION info{};
		wchar_t volume[MAX_PATH];
		if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileInformationByHandle(opened, &info) ||
			(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DIRECTORY)) ||
			!GetFinalPathNameByHandleW(opened, volume, MAX_PATH, VOLUME_NAME_GUID | FILE_NAME_OPENED))
			key_error("the archive key file is not a local file");
		if (info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > 1024 * 1024)
			key_error("the archive key file must be nonempty and at most 1 MiB");
		input.m_text.resize(info.nFileSizeLow);
		DWORD read = 0;
		if (!ReadFile(opened, input.m_text.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow)
			key_error("cannot read the archive key file");
	}

	static unsigned hex_digit(char digit) {
		if (digit >= '0' && digit <= '9')
			return digit - '0';
		if (digit >= 'a' && digit <= 'f')
			return digit - 'a' + 10;
		if (digit >= 'A' && digit <= 'F')
			return digit - 'A' + 10;
		key_error("invalid hex in the archive key file");
	}

	static void decode_hex(std::string_view text, std::span<uint8_t> bytes) {
		if (text.size() != bytes.size() * 2)
			key_error("invalid guid or key length in the archive key file");
		for (auto& each : bytes) {
			each = static_cast<uint8_t>(hex_digit(text[0]) * 16 + hex_digit(text[1]));
			text.remove_prefix(2);
		}
	}

	static std::array<uint8_t, 16> decode_guid(std::string_view text) {
		std::array<uint8_t, 16> raw{};
		if (text.size() == 32) {
			decode_hex(text, raw);
			return raw;
		}

		// UE prints four uint32s high digit first, but stores each word little-endian
		const std::string_view format = text.size() == 35 ? "AAAAAAAA-BBBBBBBB-CCCCCCCC-DDDDDDDD" : "AAAAAAAA-BBBB-BBBB-CCCC-CCCCDDDDDDDD";
		if (text.size() != format.size())
			key_error("invalid guid length in the archive key file");
		std::array<char, 32> digits{};
		size_t count = 0;
		for (size_t i = 0; i < format.size(); ++i) {
			if (format[i] != '-')
				digits[count++] = text[i];
			else if (text[i] != '-')
				key_error("invalid guid separator in the archive key file");
		}
		decode_hex({ digits.data(), digits.size() }, raw);
		for (size_t i = 0; i < raw.size(); i += 4)
			std::reverse(raw.begin() + i, raw.begin() + i + 4);
		return raw;
	}

	static bool same_name(const std::wstring& left, const std::wstring& right) {
		return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
	}

	static int name_priority(std::string_view name, const std::filesystem::path& archive, bool legacy) {
		if (name.empty() || name.size() > 1024 || name.find_first_of("/\\:") != name.npos)
			key_error("expected a filename in the archive key file");
		std::wstring wide(name.size(), L'\0');
		const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide.data(), static_cast<int>(wide.size()));
		if (!size)
			key_error("invalid utf-8 filename in the archive key file");
		if (!legacy)
			return 1;
		wide.resize(size);
		if (same_name(wide, archive.native()))
			return 3;
		if (same_name(archive.extension().native(), L".utoc") && same_name(wide, archive.stem().native() + L".pak"))
			return 2;
		return 0;
	}

	static std::string_view trim_field(std::string_view text) {
		const auto first = text.find_first_not_of(" \t");
		if (first == text.npos)
			return {};
		return text.substr(first, text.find_last_not_of(" \t") - first + 1);
	}

	static void select_key(s_key_input& input, const std::filesystem::path& archive, byte_view guid) {
		std::string_view text(input.m_text.data(), input.m_text.size());
		if (text.starts_with("\xef\xbb\xbf"))
			text.remove_prefix(3);
		if (text.find('\0') != text.npos)
			key_error("expected text in the archive key file");
		const bool legacy = std::all_of(guid.begin(), guid.end(), [](uint8_t value) { return value == 0; });
		int best = 0;
		bool conflict = false;
		while (!text.empty()) {
			const auto end = text.find('\n');
			auto row = text.substr(0, end);
			text.remove_prefix(end == text.npos ? text.size() : end + 1);
			if (row.ends_with('\r'))
				row.remove_suffix(1);
			if (row.find_first_not_of(" \t") == row.npos)
				continue;

			const auto split = row.rfind('|');
			if (split == row.npos)
				key_error("expected a guid and key in the archive key file");
			auto key = trim_field(row.substr(split + 1));
			if (key.starts_with("0x") || key.starts_with("0X"))
				key.remove_prefix(2);
			decode_hex(key, input.m_candidate);
			auto id = row.substr(0, split);
			int priority = 1;
			if (const auto bar = id.find('|'); bar != id.npos) {
				priority = name_priority(trim_field(id.substr(0, bar)), archive, legacy);
				id.remove_prefix(bar + 1);
			}
			const auto raw = decode_guid(trim_field(id));
			if (!priority || !std::equal(raw.begin(), raw.end(), guid.begin()))
				continue;
			// a later exact match can supersede ambiguous less-specific rows
			if (priority > best) {
				best = priority;
				input.m_selected = input.m_candidate;
				conflict = false;
			} else if (priority == best && input.m_selected != input.m_candidate) {
				conflict = true;
			}
		}
		if (!best)
			key_error("no matching key for the encrypted archive");
		if (conflict)
			key_error("conflicting keys for the encrypted archive");
	}

	c_archive_cipher::c_archive_cipher(const std::filesystem::path& archive, byte_view guid) {
		if (guid.size() != 16)
			key_error("expected a 16-byte archive key guid");
		s_key_input input;
		read_keys(input);
		select_key(input, archive.filename(), guid);
		auto& key = input.m_selected;
		if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &m_key, nullptr, 0, key.data(), static_cast<ULONG>(key.size()), 0)))
			key_error("windows could not open the archive key");
	}

	c_archive_cipher::~c_archive_cipher() {
		BCryptDestroyKey(m_key);
	}

	void c_archive_cipher::decrypt(std::span<uint8_t> data) const {
		require_data(data.size() % 16 == 0, "incomplete encrypted archive block");
		while (!data.empty()) {
			const auto size = static_cast<ULONG>((std::min)(data.size(), size_t{ 1 } << 30));
			ULONG written = 0;
			if (!BCRYPT_SUCCESS(BCryptDecrypt(m_key, data.data(), size, nullptr, nullptr, 0, data.data(), size, &written, 0)) || written != size)
				refuse_data("windows could not decrypt the archive", problem_kind::internal);
			data = data.subspan(size);
		}
	}
}
