// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace rt_meshtool {
	/*
	* @brief For programs without a window. What the runtime or windows would show in a box, a failed assertion for example, goes to
	* the standard error, and the program ends instead of waiting for a click.
	*/
	void open_no_boxes();
}
