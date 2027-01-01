// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <vector>

#include "session/status.h"

/*
* @brief One picture of the window that is hard to get by hand, like a full disk.
*/
struct s_demo_state {
	const char* m_name;
	void (*m_set)(rt_meshtool::s_status& status, rt_meshtool::s_form& form);
};

/*
* @brief All states of the page. Each starts from ready_state.
*/
const std::vector<s_demo_state>& demo_states();
std::vector<rt_meshtool::s_model> demo_models();

enum class sample_view { one, library, long_name, chinese, missing, converting, error, empty, fifty };

/*
* @param models - at least one saved model, all for the same game.
*/
void sample_state(rt_meshtool::s_status& status, rt_meshtool::s_form& form, const std::vector<rt_meshtool::s_model>& models, sample_view view);

/*
* @param models - what to show in the list.
*/
void ready_state(rt_meshtool::s_status& status, rt_meshtool::s_form& form, const std::vector<rt_meshtool::s_model>& models);
