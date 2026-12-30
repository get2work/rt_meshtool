// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <fstream>
#include <set>

#include "system/files.h"
#include "system/sp_package.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	std::set<fs::path> entries(const fs::path& root) {
		std::set<fs::path> paths;
		for (const auto& entry : fs::recursive_directory_iterator(root))
			paths.insert(entry.path());
		return paths;
	}

	void check_result(convert_status status, const std::vector<s_problem>& problems, bool cancelled) {
		if (cancelled) {
			CHECK(status == convert_status::cancelled && problems.empty());
			return;
		}
		CHECK(status == convert_status::failed && problems.size() == 1);
		if (!problems.empty()) {
			const auto& problem = problems.front();
			CHECK(problem.m_blocks && problem.m_kind == problem_kind::not_supported);
			CHECK(!problem.m_detail.empty() && problem.m_text.find("Silver Palace") != std::string::npos);
		}
	}
}

TEST(sp_package_no_output) {
	s_library_request library;
	library.m_scripts = work / "scripts";
	library.m_game = work / "game";
	library.m_bundle_of = [](uint64_t) { CHECK(false); return std::nullopt; };
	const auto models = library.m_scripts / "rt_sp" / "models";
	const auto sentinel = models / "_live" / "library.json";
	s_convert_request request;
	request.m_game = library.m_game;
	request.m_mod = work / "mod";
	request.m_output = models / "sample";
	const auto progress = [](const s_progress&) { CHECK(false); };
	const auto exercise = [&] {
		const auto before = entries(work);
		const auto unchanged = [&] {
			CHECK(entries(work) == before);
			if (before.contains(sentinel))
				CHECK(read_file(sentinel, 32) == "keep");
		};
		std::stop_source stop;
		for (bool cancelled : { false, true }) {
			if (cancelled)
				stop.request_stop();
			const auto converted = sp::convert(request, progress, stop.get_token());
			check_result(converted.m_status, converted.m_problems, cancelled);
			unchanged();
			const auto packaged = sp::package_library(library, progress, stop.get_token());
			check_result(packaged.m_status, packaged.m_problems, cancelled);
			CHECK(!packaged.m_changed && !packaged.m_restart && packaged.m_file.empty() && !packaged.m_bytes);
			unchanged();
		}
	};
	exercise();
	fs::create_directories(sentinel.parent_path());
	std::ofstream(sentinel) << "keep";
	CHECK(read_file(sentinel, 32) == "keep");
	exercise();
}
