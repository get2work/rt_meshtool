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
		constexpr size_t most_json = size_t{ 1 } << 20;
		constexpr size_t most_sums = size_t{ 64 } << 10;
		constexpr size_t most_exe = size_t{ 64 } << 20;

		char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; }

		// https, no userinfo, no port but 443. the host in small letters, empty when any of that fails
		std::string url_host(std::string_view url) {
			constexpr std::string_view prefix = "https://";
			if (url.size() < prefix.size())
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

		bool write_all(const fs::path& target, std::string_view data) {
			const HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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
		if (!json)
			return {};
		s_release release;
		release.m_tag = (*json)["tag_name"].m_text;
		for (const auto& asset : (*json)["assets"].m_list) {
			const auto name = asset["name"].m_text;
			if (name == "rt_meshtool.exe")
				release.m_exe = asset["browser_download_url"].m_text;
			else if (name == "SHA256SUMS.txt")
				release.m_sums = asset["browser_download_url"].m_text;
		}
		if (release.m_tag.empty() || release.m_exe.empty() || release.m_sums.empty())
			return {};
		return release;
	}

	bool allowed_url(std::string_view url) {
		const auto host = url_host(url);
		return host == "github.com" || host == "objects.githubusercontent.com";
	}

	bool api_url(std::string_view url) {
		return url_host(url) == "api.github.com";
	}

	std::optional<std::string> http_get(std::string_view url, size_t most, std::stop_token cancel, bool api) {
		using handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
		const std::wstring agent = from_utf8("rt_meshtool/" + std::string(version()));
		handle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), &WinHttpCloseHandle);
		if (!session)
			return {};
		WinHttpSetTimeouts(session.get(), 2000, 2000, 4000, 4000); // resolve, connect, send, receive
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
		WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

		std::string next(url);
		for (int hop = 0; hop < 6; ++hop) {
			if (cancel.stop_requested() || !(hop == 0 && api ? api_url(next) : allowed_url(next)))
				return {};
			const std::wstring wide = from_utf8(next);
			URL_COMPONENTS parts{ sizeof(parts) };
			wchar_t name[256] = {}, path[4096] = {};
			parts.lpszHostName = name;
			parts.dwHostNameLength = static_cast<DWORD>(std::size(name));
			parts.lpszUrlPath = path;
			parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
			if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts))
				return {};
			handle connection(WinHttpConnect(session.get(), name, parts.nPort, 0), &WinHttpCloseHandle);
			if (!connection)
				return {};
			handle request(WinHttpOpenRequest(connection.get(), L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), &WinHttpCloseHandle);
			if (!request)
				return {};
			DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; // every hop is checked here, not by windows
			WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
			if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
				!WinHttpReceiveResponse(request.get(), nullptr))
				return {};
			DWORD status = 0, length = sizeof(status);
			if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX))
				return {};
			if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
				wchar_t location[4096] = {};
				DWORD size = sizeof(location);
				if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &size, WINHTTP_NO_HEADER_INDEX))
					return {};
				next = to_utf8(location);
				continue;
			}
			if (status != 200)
				return {};
			std::string data;
			for (;;) {
				if (cancel.stop_requested())
					return {};
				DWORD available = 0;
				if (!WinHttpQueryDataAvailable(request.get(), &available))
					return {};
				if (!available)
					break;
				if (data.size() + available > most)
					return {};
				const size_t at = data.size();
				data.resize(at + available);
				DWORD read = 0;
				if (!WinHttpReadData(request.get(), data.data() + at, available, &read) || read != available)
					return {};
			}
			return data;
		}
		return {};
	}

	std::string sums_hash(std::string_view sums, std::string_view name) {
		if (sums.starts_with("\xEF\xBB\xBF")) // a UTF-8 BOM would otherwise hide the first hash
			sums.remove_prefix(3);
		static constexpr std::string_view hex = "0123456" // in two parts, tools/guard.ps1 refuses long numbers
			"789abcdefABCDEF";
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
			std::string hash(line.substr(0, 64));
			for (char& c : hash)
				c = lower(c);
			return hash;
		}
		return {};
	}

	bool update_matches(std::string_view bytes, std::string_view sums) {
		const auto hash = sums_hash(sums, "rt_meshtool.exe");
		return !hash.empty() && sha256(byte_view(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())) == hash;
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

	bool swap_program(const fs::path& exe) {
		const auto fresh = new_program(exe), old = old_program(exe);
		std::error_code ignored;
		if (exe.empty() || !fs::is_regular_file(fresh, ignored))
			return false;
		DeleteFileW(old.c_str()); // a leftover of an earlier update
		if (!MoveFileExW(exe.c_str(), old.c_str(), 0)) // renaming the running exe is allowed, writing over it is not
			return false;
		if (!MoveFileExW(fresh.c_str(), exe.c_str(), 0)) {
			MoveFileExW(old.c_str(), exe.c_str(), 0); // put it back
			return false;
		}
		return true;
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

	std::optional<s_update> fetch_update(const fs::path& exe, std::string_view current, std::stop_token cancel) {
		const auto json = http_get(latest_release, most_json, cancel, true);
		if (!json)
			return {};
		const auto release = parse_release(*json);
		if (!release || !newer_version(release->m_tag, current) || !allowed_url(release->m_exe) || !allowed_url(release->m_sums))
			return {};
		const auto sums = http_get(release->m_sums, most_sums, cancel);
		if (!sums)
			return {};
		const auto bytes = http_get(release->m_exe, most_exe, cancel);
		if (!bytes || !update_matches(*bytes, *sums) || cancel.stop_requested())
			return {};
		const auto target = new_program(exe);
		if (!write_all(target, *bytes))
			return {};
		return s_update{ release->m_tag, target };
	}
}