// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/manifest.h"

// the converted models: <models>\<character>\<model>\manifest.json and the files it names. everything else in there, also a folder
// whose name begins with _, belongs to somebody else and is left alone. nothing here deletes a folder with what is in it
namespace rt_meshtool {
	struct s_model {
		std::filesystem::path m_folder;
		s_manifest m_manifest;
		uint64_t m_bytes = 0;
		bool m_damaged = false; // a file other than the optional preview is missing or has another size. contents are not compared
	};

	std::vector<s_model> list_models(const std::filesystem::path& models); // by character, then by name

	enum class store_result : uint8_t { done, in_use, no_access, refused };

	constexpr std::chrono::milliseconds usual_patience{ 2000 }; // the script opens files only for a moment

	/*
	* @param folder - of a model from list_models.
	* @param patience - how long to try again while a file is in use.
	* @brief Deletes the files that the manifest names, all or none of them, then the manifest, then the folder if nothing else is in it.
	* @return refused: it is not a model of ours any more, or a link leads out of the folder.
	*/
	store_result remove_model(const std::filesystem::path& models, const std::filesystem::path& folder, std::chrono::milliseconds patience = usual_patience, game_id id = game_id::genshin);

	struct s_model_place {
		std::filesystem::path m_folder;
		bool m_taken = false; // by a model with the same visible name
	};

	/*
	* @brief Where a model of this name belongs. Folder names have only a-z, 0-9 and _, the script can open no others.
	*/
	s_model_place find_place(const std::filesystem::path& models, std::string_view character_id, std::string_view name, game_id id = game_id::genshin);

	std::filesystem::path make_work_folder(const std::filesystem::path& models); // empty and new. an empty path: not possible

	/*
	* @brief Deletes a work folder with the files directly in it, for a conversion that did not end well.
	*/
	void drop_work_folder(const std::filesystem::path& work);

	// Only a verified Silver Palace set or an empty work directory. Leave unknown files alone.
	void drop_sp_work_folder(const std::filesystem::path& work);

	/*
	* @param work - a complete model from make_work_folder. It stays where it is unless the result is done.
	* @param replace - if false, leave both folders intact when the place is taken.
	* @brief Moves it to its place. A model that is there already is only removed after that worked.
	*/
	store_result place_model(const std::filesystem::path& models, const std::filesystem::path& work, const std::filesystem::path& place, std::chrono::milliseconds patience = usual_patience, game_id id = game_id::genshin, bool replace = true);

	/*
	* @brief Clears up after a program that was ended in the middle: puts a model back that was about to be replaced, or removes it if
	* the new one is there, and drops work folders of this title: identified ones older than a day, and those without a manifest in which
	* only Genshin model files lie (Genshin only). Does nothing while another program writes models.
	*/
	void tidy_models(const std::filesystem::path& models, game_id id = game_id::genshin);

	/*
	* @param old - where an earlier version put them, on the same drive.
	* @brief Moves the complete models of this title from there to models. One stays if its place is taken, if it is open, or if anything that
	* its manifest does not name lies with it. Other files are not touched, and old goes only when it is empty.
	* @return How many of this title are still there.
	*/
	size_t move_models(const std::filesystem::path& old, const std::filesystem::path& models, game_id id);
}
