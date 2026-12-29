// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/update.h"

#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "core/game/hash.h"
#include "core/json.h"
#include "core/version.h"
#include "system/files.h"

#pragma comment(lib, "winhttp.lib")

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr std::string_view latest_release = "https://api.github.com/repos/get2work/rt_meshtool/releases/latest";
		constexpr std::string_view download = "https://github.com/get2work/rt_meshtool/releases/download/";
		constexpr size_t most_url = 16384;
		constexpr size_t most_json = size_t{ 1 } << 20;
		constexpr size_t most_sums = size_t{ 64 } << 10;
		constexpr size_t most_exe = size_t{ 64 } << 20;

		char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; }

		// https, no userinfo, no port but 443. the host in small letters, empty when any of that fails
		std::string url_host(std::string_view url) {
			constexpr std::string_view prefix = "https://";
			if (url.size() < prefix.size() || url.size() > most_url || url.find_first_of("#\\") != url.npos ||
				std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= ' ' || c >= 127; }))
				return {};
			for (size_t i = 0; i < prefix.size(); ++i)
				if (lower(url[i]) != prefix[i])
					return {};
			url.remove_prefix(prefix.size());
			url = url.substr(0, url.find_first_of("/?#"));
			if (url.empty() || url.find('@') != std::string_view::npos)
				return {};
			std::string host(url);
			if (const auto colon = host.rfind(':'); colon != std::string::npos) {
				if (host.substr(colon + 1) != "443")
					return {};
				host.resize(colon);
			}
			for (char& c : host)
				c = lower(c);
			return host;
		}

		// three numbers, an optional v before them. anything else is not a version to act on
		std::optional<std::array<uint32_t, 3>> version_numbers(std::string_view text) {
			if (!text.empty() && (text.front() == 'v' || text.front() == 'V'))
				text.remove_prefix(1);
			std::array<uint32_t, 3> numbers{};
			for (size_t i = 0; i < numbers.size(); ++i) {
				uint64_t value = 0;
				size_t digits = 0;
				while (!text.empty() && text.front() >= '0' && text.front() <= '9') {
					value = value * 10 + static_cast<uint64_t>(text.front() - '0');
					if (value > UINT32_MAX)
						return {};
					text.remove_prefix(1);
					++digits;
				}
				if (!digits)
					return {};
				numbers[i] = static_cast<uint32_t>(value);
				if (i + 1 < numbers.size()) {
					if (text.empty() || text.front() != '.')
						return {};
					text.remove_prefix(1);
				}
			}
			return text.empty() ? std::optional(numbers) : std::nullopt; // no fourth number and no suffix like -beta
		}

		bool release_asset(std::string_view url) {
			if (!url.starts_with(download))
				return false;
			url.remove_prefix(download.size());
			const auto slash = url.find('/');
			return slash != url.npos && version_numbers(url.substr(0, slash)) &&
				(url.substr(slash) == "/rt_meshtool.exe" || url.substr(slash) == "/SHA256SUMS.txt");
		}

		bool storage_host(std::string_view host) {
			return host == "release-assets.githubusercontent.com" || host == "objects.githubusercontent.com";
		}

		// a word as the command line of windows wants it again
		std::wstring quoted(std::wstring_view word) {
			if (!word.empty() && word.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
				return std::wstring(word);
			std::wstring result = L"\"";
			size_t slashes = 0;
			for (const wchar_t c : word) {
				if (c == L'\\') {
					++slashes;
					continue;
				}
				result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
				slashes = 0;
				result += c;
			}
			result.append(slashes * 2, L'\\'); // before the closing quote they are doubled
			result += L'"';
			return result;
		}

		bool write_all(const fs::path& target, std::string_view data, DWORD creation = CREATE_ALWAYS) {
			const HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return false;
			DWORD error = 0;
			for (size_t done = 0; done < data.size() && !error;) {
				const auto count = static_cast<DWORD>((std::min)(size_t{ 1 } << 24, data.size() - done));
				DWORD written = 0;
				if (!WriteFile(file, data.data() + done, count, &written, nullptr))
					error = GetLastError();
				else if (written != count)
					error = ERROR_DISK_FULL;
				done += written;
			}
			if (!error && !FlushFileBuffers(file))
				error = GetLastError();
			if (!CloseHandle(file) && !error)
				error = GetLastError();
			if (error)
				DeleteFileW(target.c_str());
			return !error;
		}
	}

	bool newer_version(std::string_view tag, std::string_view current) {
		const auto a = version_numbers(tag), b = version_numbers(current);
		return a && b && *a > *b;
	}

	std::optional<s_release> parse_release(std::string_view text) {
		const auto json = parse_json(text);
		if (!json || (*json)["draft"].m_boolean || (*json)["prerelease"].m_boolean)
			return {};
		s_release release;
		release.m_tag = (*json)["tag_name"].m_text;
		if (!version_numbers(release.m_tag))
			return {};
		const auto folder = std::string(download) + release.m_tag + "/";
		for (const auto& asset : (*json)["assets"].m_list) {
			const auto& name = asset["name"].m_text;
			if (name != "rt_meshtool.exe" && name != "SHA256SUMS.txt")
				continue;
			auto& target = name == "rt_meshtool.exe" ? release.m_exe : release.m_sums;
			if (!target.empty() || asset["browser_download_url"].m_text != folder + name)
				return {};
			target = asset["browser_download_url"].m_text;
		}
		if (release.m_exe.empty() || release.m_sums.empty())
			return {};
		return release;
	}

	bool allowed_url(std::string_view url) {
		const auto host = url_host(url);
		return host == "github.com" || storage_host(host);
	}

	bool api_url(std::string_view url) {
		return url_host(url) == "api.github.com";
	}

	std::optional<std::string> http_get(std::string_view url, size_t most, std::stop_token cancel, bool api) {
		if (cancel.stop_requested() || url.size() > most_url || (api ? url != latest_release : !release_asset(url)))
			return {};
		using handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
		const std::wstring agent = from_utf8("rt_meshtool/" + std::string(version()));
		handle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), &WinHttpCloseHandle);
		if (!session || !WinHttpSetTimeouts(session.get(), 2000, 2000, 4000, 4000))
			return {};
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
		if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
			protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
			if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
				return {};
		}

		std::string next(url);
		for (int hop = 0; hop < 6; ++hop) {
			const auto host = url_host(next);
			if (cancel.stop_requested() || host.empty() || (hop && !storage_host(host)))
				return {};
			const std::wstring wide = from_utf8(next);
			URL_COMPONENTS parts{ sizeof(parts) };
			parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
			if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS ||
				parts.nPort != INTERNET_DEFAULT_HTTPS_PORT || !parts.dwHostNameLength || !parts.dwUrlPathLength)
				return {};
			const std::wstring name(parts.lpszHostName, parts.dwHostNameLength);
			if (_wcsicmp(name.c_str(), from_utf8(host).c_str()) != 0)
				return {};
			std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
			if (parts.dwExtraInfoLength) // the signed query is part of the request, already escaped
				path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
			handle connection(WinHttpConnect(session.get(), name.c_str(), parts.nPort, 0), &WinHttpCloseHandle);
			if (!connection)
				return {};
			handle request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
				WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY), &WinHttpCloseHandle);
			if (!request)
				return {};
			DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; // every hop is checked here, not by windows
			if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) || cancel.stop_requested() ||
				!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
				cancel.stop_requested() || !WinHttpReceiveResponse(request.get(), nullptr))
				return {};
			DWORD status = 0, length = sizeof(status);
			if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX))
				return {};
			if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
				if (api)
					return {};
				wchar_t location[most_url + 1] = {};
				DWORD size = sizeof(location);
				if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &size, WINHTTP_NO_HEADER_INDEX))
					return {};
				next = to_utf8(std::wstring_view(location, size / sizeof(wchar_t)));
				continue;
			}
			if (status != 200)
				return {};
			std::string data;
			std::array<char, 64 << 10> buffer;
			while (!cancel.stop_requested()) {
				DWORD read = 0;
				if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read) ||
					cancel.stop_requested() || read > most - data.size())
					return {};
				if (!read)
					return data;
				data.append(buffer.data(), read);
			}
			return {};
		}
		return {};
	}

	std::string sums_hash(std::string_view sums, std::string_view name) {
		if (sums.starts_with("\xEF\xBB\xBF")) // a UTF-8 BOM would otherwise hide the first hash
			sums.remove_prefix(3);
		static constexpr std::string_view hex = "0123456" // in two parts, tools/guard.ps1 refuses long numbers
			"789abcdefABCDEF";
		std::string hash;
		for (size_t at = 0; at < sums.size();) {
			const auto end = sums.find('\n', at);
			auto line = sums.substr(at, end == std::string_view::npos ? end : end - at);
			at = end == std::string_view::npos ? sums.size() : end + 1;
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);
			if (line.size() < 66 || line.substr(0, 64).find_first_not_of(hex) != std::string_view::npos)
				continue;
			auto rest = line.substr(64);
			if (rest.front() != ' ' && rest.front() != '\t')
				continue;
			const auto name_at = rest.find_first_not_of(" \t");
			if (name_at == std::string_view::npos)
				continue;
			rest.remove_prefix(name_at);
			if (!rest.empty() && rest.front() == '*')
				rest.remove_prefix(1); // sha256sum marks a binary file with a star
			if (rest != name)
				continue;
			if (!hash.empty())
				return {};
			hash = line.substr(0, 64);
			for (char& c : hash)
				c = lower(c);
		}
		return hash;
	}

	static bool hash_matches(std::string_view bytes, std::string_view hash) {
		return !bytes.empty() && !hash.empty() && sha256(byte_view(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())) == hash;
	}

	bool update_matches(std::string_view bytes, std::string_view sums) {
		return hash_matches(bytes, sums_hash(sums, "rt_meshtool.exe"));
	}

	bool update_enabled(const fs::path& scripts) {
		const auto text = scripts.empty() ? std::nullopt : read_file(scripts / L"rt_meshtool.cfg", 256);
		if (!text)
			return true;
		std::string_view trimmed = *text;
		const auto space = " \t\r\n";
		trimmed.remove_prefix((std::min)(trimmed.find_first_not_of(space), trimmed.size()));
		if (!trimmed.empty())
			trimmed.remove_suffix(trimmed.size() - trimmed.find_last_not_of(space) - 1);
		return trimmed != "update=0";
	}

	void set_update_enabled(const fs::path& scripts, bool on) {
		if (!scripts.empty())
			write_all(scripts / L"rt_meshtool.cfg", on ? "update=1\n" : "update=0\n");
	}

	fs::path old_program(const fs::path& exe) { return exe.native() + L".old"; }
	fs::path new_program(const fs::path& exe) { return exe.native() + L".new"; }

	void tidy_program(const fs::path& exe) {
		if (exe.empty())
			return;
		DeleteFileW(old_program(exe).c_str()); // one that is still in use goes at a later start
		DeleteFileW(new_program(exe).c_str());
	}

	static bool swap_program(const fs::path& exe, const fs::path& fresh, const fs::path& old, bool& restore_failed) {
		std::error_code ignored;
		if (exe.empty() || !fs::is_regular_file(fresh, ignored))
			return false;
		DeleteFileW(old.c_str()); // a leftover of an earlier update
		if (!MoveFileExW(exe.c_str(), old.c_str(), 0)) // renaming the running exe is allowed, writing over it is not
			return false;
		if (!MoveFileExW(fresh.c_str(), exe.c_str(), 0)) {
			restore_failed = !MoveFileExW(old.c_str(), exe.c_str(), 0);
			return false;
		}
		return true;
	}

	bool swap_program(const fs::path& exe) {
		bool restore_failed = false;
		return swap_program(exe, new_program(exe), old_program(exe), restore_failed);
	}

	std::wstring relaunch_arguments(std::wstring_view command_line) {
		int count = 0;
		wchar_t** const words = CommandLineToArgvW(std::wstring(command_line).c_str(), &count);
		if (!words)
			return {};
		std::wstring result;
		for (int i = 1; i < count; ++i) {
			const std::wstring_view word = words[i];
			if (word == L"--updated") { // the notice is for one start only
				++i;
				continue;
			}
			if (!result.empty())
				result += L' ';
			result += quoted(word);
		}
		LocalFree(words);
		return result;
	}

	bool relaunch(const fs::path& exe, std::wstring_view args) {
		std::wstring command = L"\"" + exe.native() + L"\"";
		if (!args.empty())
			command += L" " + std::wstring(args);
		std::vector<wchar_t> writable(command.begin(), command.end());
		writable.push_back(L'\0'); // CreateProcessW writes into it
		STARTUPINFOW start{ sizeof(start) };
		PROCESS_INFORMATION info{};
		const auto folder = exe.parent_path();
		if (!CreateProcessW(exe.c_str(), writable.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.empty() ? nullptr : folder.c_str(), &start, &info))
			return false;
		CloseHandle(info.hThread);
		CloseHandle(info.hProcess);
		return true;
	}

	s_update fetch_update(const fs::path& exe, std::string_view current, std::stop_token cancel) {
		if (exe.empty() || !version_numbers(current) || cancel.stop_requested())
			return {};
		const auto json = http_get(latest_release, most_json, cancel, true);
		if (!json || cancel.stop_requested())
			return {};
		const auto release = parse_release(*json);
		if (!release)
			return {};
		if (!newer_version(release->m_tag, current))
			return { update_state::current };
		const auto sums = http_get(release->m_sums, most_sums, cancel);
		const auto hash = sums ? sums_hash(*sums, "rt_meshtool.exe") : std::string();
		if (hash.empty() || cancel.stop_requested())
			return { update_state::download_failed };
		const auto bytes = http_get(release->m_exe, most_exe, cancel);
		if (!bytes || cancel.stop_requested() || !hash_matches(*bytes, hash) || cancel.stop_requested())
			return { update_state::download_failed };
		s_update result{ update_state::ready, release->m_tag, new_program(exe), hash };
		if (!write_all(result.m_file, *bytes, CREATE_NEW))
			return { update_state::download_failed };
		if (cancel.stop_requested()) {
			DeleteFileW(result.m_file.c_str());
			return {};
		}
		return result;
	}

	install_result install_update(const fs::path& exe, const s_update& update, std::wstring_view args) {
		if (exe.empty() || update.m_state != update_state::ready || update.m_file != new_program(exe))
			return install_result::failed;
		const auto old = old_program(exe);
		// keep writes out during verification and rename; pin the same file at its new name before launch
		using handle = std::unique_ptr<void, decltype(&CloseHandle)>;
		const auto open = [](const fs::path& path, DWORD share) {
			const auto file = CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			return handle(file == INVALID_HANDLE_VALUE ? nullptr : file, &CloseHandle);
		};
		auto staged = open(update.m_file, FILE_SHARE_READ | FILE_SHARE_DELETE);
		BY_HANDLE_FILE_INFORMATION before{};
		if (!staged || !GetFileInformationByHandle(staged.get(), &before) || (before.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
			before.nFileSizeHigh || !before.nFileSizeLow || before.nFileSizeLow > most_exe)
			return install_result::failed;
		std::string bytes(before.nFileSizeLow, '\0');
		DWORD read = 0;
		if (!ReadFile(staged.get(), bytes.data(), before.nFileSizeLow, &read, nullptr) || read != bytes.size() || !hash_matches(bytes, update.m_hash))
			return install_result::failed;

		bool restore_failed = false;
		if (!swap_program(exe, update.m_file, old, restore_failed))
			return restore_failed ? install_result::restore_failed : install_result::failed;
		try {
			const auto installed = open(exe, FILE_SHARE_READ);
			BY_HANDLE_FILE_INFORMATION after{};
			if (installed && GetFileInformationByHandle(installed.get(), &after) && !(after.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
				before.dwVolumeSerialNumber == after.dwVolumeSerialNumber && before.nFileIndexHigh == after.nFileIndexHigh &&
				before.nFileIndexLow == after.nFileIndexLow && relaunch(exe, args))
				return install_result::launched;
		} catch (...) {
			// even a failure to build the command line must put the old exe back
		}
		staged.reset();
		return MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING) ? install_result::failed : install_result::restore_failed;
	}
}