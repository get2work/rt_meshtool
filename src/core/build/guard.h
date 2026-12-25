// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <new>
#include <optional>
#include <string>
#include <system_error>

#include "core/convert.h"
#include "core/unity/bytes.h"

namespace rt_meshtool {
	// thrown from anywhere in converting or drawing a preview, caught by guarded. it never leaves core/build
	struct s_refused {
		s_problem m_problem;
	};
	struct s_cancelled {};

	/*
	* @brief Nothing but std::bad_alloc and s_cancelled gets out.
	* @return Why work did not come to its end.
	*/
	template <typename fn>
	std::optional<s_problem> guarded(fn&& work) {
		try {
			work();
			return std::nullopt;
		} catch (const s_refused& refused) {
			auto problem = refused.m_problem;
			problem.m_blocks = true;
			return problem;
		} catch (const c_data_error& error) {
			return s_problem{ error.kind(), {}, 0, error.what() };
		} catch (const std::bad_alloc&) {
			throw;
		} catch (const s_cancelled&) {
			throw;
		} catch (const std::system_error& error) {
			return s_problem{ problem_kind::internal, {}, 0, "windows error " + std::to_string(error.code().value()) }; // its text can hold a path
		} catch (const std::exception& error) {
			return s_problem{ problem_kind::internal, {}, 0, error.what() };
		}
	}

	/*
	* @brief Fills s_problem::m_text where it is empty: one sentence for somebody who does not know how mods work.
	*/
	void explain(s_problem& problem);
	void explain(std::vector<s_problem>& problems);

	/*
	* @param mod - the folder of the mod, also one that a zip was unpacked into.
	* @return A name for the model: the folder's, else that of the folder above or of the ini, with blanks for _.
	*/
	std::string proposed_name(const std::filesystem::path& mod, const std::filesystem::path& ini = {});
}
