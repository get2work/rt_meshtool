// SPDX-License-Identifier: GPL-3.0-or-later
#include "operations.h"

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <fstream>
#include <map>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "demo/pretend.h"
#include "session/session.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr auto patience = std::chrono::seconds(15);

	void require(bool ok, const char* reason) {
		if (!ok)
			throw std::runtime_error(reason);
	}

	void create_workspace(const fs::path& work) {
		const auto parent = work.parent_path();
		const auto name = parent.filename().native();
		constexpr std::wstring_view prefix = LR"(\Device\)";
		wchar_t device[1024];
		require(work.is_absolute() && work.root_name().native().size() == 2 && work.filename() == L"operations" &&
			name.starts_with(L"studio_qa_") && name.size() > std::wstring_view(L"studio_qa_").size() &&
			QueryDosDeviceW(work.root_name().c_str(), device, 1024) && std::wstring_view(device).starts_with(prefix) &&
			std::wstring_view(device).find(L'\\', prefix.size()) == prefix.npos && GetDriveTypeW(work.root_path().c_str()) == DRIVE_FIXED &&
			check_directory(parent) == folder_state::good && check_directory(work) == folder_state::gone && !find_scripts_folder(parent),
			"Expected a new operations directory under an isolated studio_qa_ folder");
		require(fs::create_directory(work), "Operations directory already exists");
	}

	using inventory = std::map<fs::path, uintmax_t>;

	inventory contents(const fs::path& work) {
		require(check_directory(work) == folder_state::good, "Operations directory changed");
		inventory result;
		for (const auto& entry : fs::recursive_directory_iterator(work)) {
			const auto attributes = GetFileAttributesW(entry.path().c_str());
			require(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT), "Unsafe operations entry");
			const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			require(directory || (entry.is_regular_file() && entry.hard_link_count() == 1), "Unexpected link in operations directory");
			result.emplace(entry.path(), directory ? UINTMAX_MAX : entry.file_size());
		}
		return result;
	}

	// Unlike read_game, find_games opens this launcher file directly. Do not follow redirected profiles.
	void check_launcher_location() {
		std::wstring data(GetEnvironmentVariableW(L"APPDATA", nullptr, 0), L'\0');
		if (data.empty())
			return;
		const auto length = GetEnvironmentVariableW(L"APPDATA", data.data(), static_cast<DWORD>(data.size()));
		require(length && length < data.size(), "Launcher location changed");
		data.resize(length);
		const auto folder = fs::path(data) / "SilverPalaceLauncherGlobal";
		const auto kind = check_directory(folder);
		if (kind == folder_state::gone)
			return;
		require(kind == folder_state::good, "Launcher discovery needs local application data");
		const auto file = folder / "game_install_binding.conf.dat";
		const auto attributes = GetFileAttributesW(file.c_str());
		require(attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() == ERROR_FILE_NOT_FOUND :
			!(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)), "Unsafe launcher location");
	}

	s_converter controlled_converter() {
		auto demo = pretended_converter(false);
		static const auto pretend = demo.m_convert;
		demo.m_convert = [](const s_convert_request& request, const progress_callback& report, std::stop_token stop) {
			if (request.m_name != "Discard")
				return pretend(request, report, stop);

			// Hold the first nonzero progress report until the real session requests cancellation.
			return pretend(request, [&](const s_progress& progress) {
				if (progress.m_fraction == 0.f)
					return;
				std::binary_semaphore resume(0);
				const std::stop_callback cancelled(stop, [&] { resume.release(); });
				report(progress);
				require(resume.try_acquire_for(patience), "Cancellation did not reach the converter");
			}, stop);
		};
		return demo;
	}
}

struct c_operations::s_state {
	fs::path m_work;
	s_pretended_world m_world;
	inventory m_baseline;
	s_converter m_converter = controlled_converter();
	std::unique_ptr<void, decltype(&CloseHandle)> m_pin{ nullptr, &CloseHandle };
	std::unique_ptr<c_worker> m_round = std::make_unique<c_worker>();

	explicit s_state(const fs::path& work) : m_work(work) {
		create_workspace(work);
	}

	void prepare() {
		const auto pin = CreateFileW(m_work.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
			OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		require(pin != INVALID_HANDLE_VALUE, "Cannot hold operations directory");
		std::unique_ptr<void, decltype(&CloseHandle)> held(pin, &CloseHandle);
		require(contents(m_work).empty(), "Expected empty operations directory");
		m_pin = std::move(held);
		m_world = make_pretended_world(m_work);
		const auto game = m_work / "game";
		fs::create_directories(game / "GenshinImpact_Data");
		require(bool(std::ofstream(game / "GenshinImpact.exe") << "invented"), "Cannot create game marker");
		require(bool(std::ofstream(game / "config.ini") << "game_version=7.3.0\n"), "Cannot create version marker");
		m_baseline = contents(m_work);
	}

	size_t leftovers() const {
		const auto now = contents(m_work);
		for (const auto& [path, size] : m_baseline) {
			const auto found = now.find(path);
			require(found != now.end() && found->second == size, "Operations fixture removed or resized");
		}
		return now.size() - m_baseline.size();
	}

	void run(std::stop_token stop) const {
		require(!leftovers(), "Unexpected files before conversion");
		const auto game = m_work / "game", source = m_world.m_mods / "plain";
		const auto model = models_folder(m_world.m_scripts) / "shenhe" / "plain";
		std::counting_semaphore<> wake(0);
		const std::stop_callback closing(stop, [&] { wake.release(); });
		// Construction and choose_game read launcher settings and installation metadata. Never discover scripts from the executable.
		check_launcher_location();
		c_session session(m_converter, fs::path{}, false);
		session.set_wake([&] { wake.release(); });
		const auto& status = session.status();
		session.choose_game(game);
		require(status.m_game_state == game_state::found && status.m_game >= 0 && static_cast<size_t>(status.m_game) < status.m_games.size() &&
			status.m_games[status.m_game].m_id == game_id::genshin && status.m_games[status.m_game].m_folder == game, "Synthetic game not selected");
		require(find_scripts_folder(m_world.m_scripts, game_id::genshin) == m_world.m_scripts, "Synthetic scripts missing");
		session.choose_scripts(m_world.m_scripts);
		require(status.m_scripts.m_state == folder_state::good && status.m_scripts.m_path == m_world.m_scripts &&
			status.m_models.size() == 4, "Synthetic library not selected");

		const auto settle = [&](bool cancel = false) {
			while (session.busy()) {
				require(wake.try_acquire_for(patience), "Session worker did not wake");
				require(!stop.stop_requested(), "Operations stopped");
				session.update();
				if (cancel && status.m_progress.m_fraction > 0.f && status.m_convert_state == convert_state::running) {
					session.cancel();
					require(status.m_convert_state == convert_state::stopping, "Session did not accept cancel");
					cancel = false;
				}
			}
			require(!cancel, "Conversion finished before cancellation");
		};

		session.open_mod(source);
		settle();
		require(status.m_mod_state == mod_state::ready && status.m_mod_folder == source && status.m_convert_off.empty(), "Synthetic mod not ready");
		session.form().m_name = "Discard";
		session.convert();
		settle(true);
		require(status.m_convert_state == convert_state::cancelled && status.m_models.size() == 4 && !leftovers(), "Cancelled conversion left work behind");

		session.form().m_name = "Plain";
		session.convert();
		settle();
		require(status.m_convert_state == convert_state::done && status.m_models.size() == 5, "Synthetic conversion failed");
		const auto row = std::ranges::find_if(status.m_models, [&](const s_model_row& each) { return each.m_model.m_folder == model; });
		require(row != status.m_models.end() && row->m_has_source && !row->m_model.m_damaged && row->m_model.m_manifest.m_name == "Plain" &&
			check_directory(model) == folder_state::good && fs::is_regular_file(model / "model.blk"), "Missing synthetic model");
		session.remove(static_cast<int>(row - status.m_models.begin()));
		settle();
		require(!status.m_remove_blocked && status.m_models.size() == 4 && !fs::exists(model), "Synthetic removal failed");
	}
};

c_operations::c_operations(const fs::path& work) : m_state(std::make_unique<s_state>(work)) {
	try {
		m_state->prepare();
	} catch (...) {
		finish();
		throw;
	}
}

c_operations::~c_operations() {
	try {
		finish();
	} catch (...) {
		// Explicit finish reports cleanup errors; do not mask the original exception during unwinding.
	}
}

void c_operations::start() {
	require(m_state && m_state->m_round && !m_state->m_round->busy(), "Operations already started or closed");
	m_state->m_round->start([state = m_state.get()](std::stop_token stop) -> c_worker::finish {
		try {
			state->run(stop);
		} catch (...) {
			return [error = std::current_exception()] { std::rethrow_exception(error); };
		}
		return {};
	}, [] { throw std::runtime_error("Operations worker failed"); });
}

bool c_operations::poll() {
	return !m_state || !m_state->m_round || !m_state->m_round->busy() || m_state->m_round->poll();
}

size_t c_operations::leftovers() const {
	require(!m_state || !m_state->m_round || !m_state->m_round->busy(), "Operations still running");
	return m_state ? m_state->leftovers() : 0;
}

void c_operations::finish() {
	if (!m_state)
		return;
	auto state = std::move(m_state);
	state->m_round.reset(); // request stop and join before inspecting or removing any file
	if (state->m_pin) {
		const auto entries = contents(state->m_work);
		for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry)
			require(fs::remove(entry->first), "Could not remove operations entry");
		state->m_pin.reset();
	}
	require(check_directory(state->m_work) == folder_state::good && RemoveDirectoryW(state->m_work.c_str()), "Could not remove operations directory");
}
