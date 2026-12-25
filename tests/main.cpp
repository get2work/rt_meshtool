// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <string>

#include "system/no_boxes.h"
#include "test.h"

static int failures = 0, skipped = 0;
static const char* running = "";

// a function: entries are made before main, in no fixed order of the files
static std::map<std::string, s_test_entry::function*>& entries() {
	static std::map<std::string, s_test_entry::function*> all;
	return all;
}

s_test_entry::s_test_entry(const char* name, function* run) {
	if (!entries().emplace(name, run).second) {
		std::printf("two tests are called %s\n", name);
		std::abort();
	}
}

void check(bool passed, const char* expression, const char* file, int line) {
	if (passed)
		return;
	++failures;
	std::printf("%s(%d): %s failed: %s\n", file, line, running, expression);
}

std::optional<std::filesystem::path> path_from_environment(const char* variable) {
	wchar_t* value = nullptr;
	size_t length = 0;
	std::optional<std::filesystem::path> path;
	if (!_wdupenv_s(&value, &length, std::filesystem::path(variable).c_str()) && value && *value)
		path = value;
	std::free(value);
	if (!path) {
		++skipped;
		std::printf("%s: skipped, %s is not set\n", running, variable);
	}
	return path;
}

int wmain(int argc, wchar_t** argv) {
	rt_meshtool::open_no_boxes(); // nobody is there to close one
	if (argc != 2 && argc != 3) {
		std::puts("usage: rt_meshtool_tests <folder for temporary files> [<start of the names to run>]");
		return 2;
	}
	try {
		const std::filesystem::path work = argv[1];
		const auto wanted = argc == 3 ? std::filesystem::path(argv[2]).string() : std::string();
		std::filesystem::remove_all(work);
		int count = 0;
		for (const auto& [name, run] : entries()) {
			if (!name.starts_with(wanted))
				continue;
			running = name.c_str();
			std::printf("%s\n", running);
			std::fflush(stdout); // a failed assertion ends the program without telling the test
			std::filesystem::create_directories(work / name);
			run(work / name);
			++count;
		}
		if (!count) {
			std::puts("no test has this name");
			return 2;
		}
		std::printf("%d tests, %d failed checks, %d skipped\n", count, failures, skipped);
	} catch (const std::exception& error) {
		std::printf("%s: stopped by an exception: %s\n", running, error.what());
		return 1;
	}
	return failures ? 1 : 0;
}
