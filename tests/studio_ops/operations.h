// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <filesystem>
#include <memory>

class c_operations {
public:
	/*
	* @param work - absent operations child of a private, local studio_qa_* directory. One harness at a time.
	*/
	explicit c_operations(const std::filesystem::path& work);
	~c_operations();

	void start();
	bool poll(); // true when the round and all its workers have ended; throws on failure
	std::size_t leftovers() const; // while idle: extra files and directories compared to the initial fixture
	void finish(); // cancels any running round, joins and removes the fixture

private:
	struct s_state;
	std::unique_ptr<s_state> m_state;
};
