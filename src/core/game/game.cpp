// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/game.h"

#include <algorithm>
#include <array>
#include <system_error>
#include <utility>

#include "core/game/hash.h"
#include "core/game/input_file.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr uint32_t index_block = 31049740;
		constexpr uint64_t largest_index = 1 << 30;

		struct s_link {
			uint32_t m_linked = 0;
			uint32_t m_owner = 0;
		};
	}

	static fs::path block_name(uint32_t folder, uint32_t block) {
		const auto padded = [](uint32_t number, size_t digits) {
			const auto text = std::to_string(number);
			return std::string(digits - (std::min)(digits, text.size()), '0') + text;
		};
		return fs::path("AssetBundles") / "blocks" / padded(folder, 2) / (padded(block, 8) + ".blk");
	}

	// what was downloaded after the installation wins
	static std::optional<fs::path> find_block(const fs::path& data, uint32_t folder, uint32_t block) {
		std::error_code ignored;
		for (const auto* const place : { "Persistent", "StreamingAssets" })
			if (auto path = data / place / block_name(folder, block); fs::is_regular_file(path, ignored))
				return path;
		return std::nullopt;
	}

	static fs::path find_data(const fs::path& folder) {
		const auto holds_blocks = [](const fs::path& data) {
			std::error_code ignored;
			return fs::is_directory(data / "StreamingAssets" / "AssetBundles" / "blocks", ignored);
		};
		if (holds_blocks(folder))
			return folder;
		for (const auto* const name : { "GenshinImpact_Data", "YuanShen_Data" })
			if (holds_blocks(folder / name))
				return folder / name;
		refuse_data("there is no game in this folder", problem_kind::game_unknown);
	}

	static std::string read_version(const fs::path& folder) {
		static constexpr std::string_view name = "game_version=";
		std::error_code missing;
		if (!fs::is_regular_file(folder / "config.ini", missing))
			return {};
		const c_input_file file(folder / "config.ini");
		const auto content = file.read(0, static_cast<size_t>((std::min)(file.size(), uint64_t{ 64 * 1024 })));
		const std::string text(content.begin(), content.end());
		const size_t line = text.starts_with(name) ? 0 : text.find("\n" + std::string(name));
		if (line == std::string::npos)
			return {};
		const size_t start = text.find('=', line) + 1;
		const size_t end = text.find_first_not_of("0123456" "789.", start);
		return text.substr(start, (std::min)(end - start, size_t{ 16 }));
	}

	// stable. the index has millions of entries, a sort by comparing takes several times as long
	template <typename type, typename function> static void sort_by_number(std::vector<type>& values, const function& key_of) {
		static constexpr uint32_t digit_bits = 11;
		std::vector<type> sorted(values.size());
		for (uint32_t shift = 0; shift < 32; shift += digit_bits) {
			std::array<size_t, 1 << digit_bits> places{};
			for (const type& each : values)
				++places[key_of(each) >> shift & (places.size() - 1)];
			size_t place = 0;
			for (size_t& each : places)
				place += std::exchange(each, place);
			for (const type& each : values)
				sorted[places[key_of(each) >> shift & (places.size() - 1)]++] = each;
			values.swap(sorted);
		}
	}

	// all values with this key, in values that are sorted by it
	template <typename type, typename function> static std::span<const type> range_of(const std::vector<type>& values, uint64_t key, const function& key_of) {
		const auto first = std::partition_point(values.begin(), values.end(), [&](const type& each) { return key_of(each) < key; });
		const auto last = std::find_if(first, values.end(), [&](const type& each) { return key_of(each) != key; });
		return { values.data() + (first - values.begin()), static_cast<size_t>(last - first) };
	}

	std::span<const uint32_t> c_game::s_links::of(uint32_t bundle) const {
		const auto found = std::lower_bound(m_bundles.begin(), m_bundles.end(), bundle);
		if (found == m_bundles.end() || *found != bundle)
			return {};
		const size_t index = found - m_bundles.begin();
		return std::span(m_linked).subspan(m_starts[index], m_starts[index + 1] - m_starts[index]);
	}

	c_game::c_game(const fs::path& folder) : m_data(find_data(folder)) {
		const auto path = find_block(m_data, 0, index_block);
		if (!path)
			refuse_data("the asset index of the game is missing");
		const c_input_file file(*path);
		require_data(file.size() <= largest_index, "the asset index of the game is larger than expected");
		const auto content = file.read(0, static_cast<size_t>(file.size()));
		m_index_sha256 = rt_meshtool::sha256(content);
		m_version = read_version(m_data.parent_path());

		const auto bundle = read_bundle(content);
		require_data(!bundle.m_files.empty(), "the asset index of the game is empty");
		const auto serialized = parse_serialized_file(bundle.m_files[0].m_data);
		const auto* const object = serialized.first_of(class_id::binary_data);
		require_data(object != nullptr, "the asset index of the game holds no index");
		c_reader in(object->m_data);
		require_data(in.read<uint32_t>() == in.left(), "the asset index of the game has another size than it says");
		parse_index(in.view(in.left()));
	}

	void c_game::parse_index(byte_view index) {
		c_reader in(index);
		const auto read_bundle_id = [&] {
			const auto id = in.read<int32_t>();
			require_data(id >= 0, "a bundle in the asset index has a negative number");
			return static_cast<uint32_t>(id);
		};

		for (uint32_t left = in.read<uint32_t>(); left; --left) // pairs of a type and its kind
			for (int i = 0; i < 2; ++i)
				in.skip(in.read<uint32_t>());

		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			const auto path_hash = in.read<uint64_t>();
			for (uint8_t places = in.read<uint8_t>(); places; --places) {
				in.skip(1); // region
				m_names.push_back({ path_hash, read_bundle_id() });
			}
		}

		const auto owners = in.read<uint32_t>();
		const auto linked = in.read<uint32_t>();
		in.skip(sizeof(uint32_t));
		m_dependencies.m_starts.push_back(0);
		for (uint32_t i = 0; i < owners; ++i) {
			const uint32_t bundle = read_bundle_id();
			require_data(m_dependencies.m_bundles.empty() || m_dependencies.m_bundles.back() < bundle, "the dependencies in the asset index are out of order");
			m_dependencies.m_bundles.push_back(bundle);
			for (uint32_t left = in.read<uint32_t>(); left; --left)
				m_dependencies.m_linked.push_back(read_bundle_id());
			m_dependencies.m_starts.push_back(static_cast<uint32_t>(m_dependencies.m_linked.size()));
		}
		require_data(m_dependencies.m_linked.size() == linked, "the dependencies in the asset index do not add up");

		for (int i = 0; i < 2; ++i) // two lists of blocks
			in.skip(size_t{ in.read<uint32_t>() } * sizeof(uint32_t));

		for (uint32_t folders = in.read<uint32_t>(); folders; --folders) {
			const auto folder = in.read<uint32_t>();
			for (uint32_t left = in.read<uint32_t>(); left; --left) {
				m_folders.push_back({ in.read<uint32_t>(), folder });
				in.skip(2); // location and section
			}
		}

		for (uint32_t blocks = in.read<uint32_t>(); blocks; --blocks) {
			const auto block = in.read<uint32_t>();
			for (uint32_t left = in.read<uint32_t>(); left; --left) {
				const uint32_t bundle = read_bundle_id();
				const auto offset = in.read<uint32_t>();
				m_rows.push_back({ bundle, block, offset, in.read<uint32_t>() });
			}
		}
		in.skip(size_t{ in.read<uint32_t>() } * sizeof(uint32_t)); // a number for each block
		if (in.left())
			refuse_data("the asset index goes on behind its last table", problem_kind::game_unknown);

		sort_by_number(m_rows, [](const s_bundle_row& each) { return each.m_bundle; });
		require_data(std::adjacent_find(m_rows.begin(), m_rows.end(), [](const s_bundle_row& a, const s_bundle_row& b) { return a.m_bundle == b.m_bundle; }) == m_rows.end(), "a bundle is in two blocks");
		sort_by_number(m_folders, [](const s_block_folder& each) { return each.m_block; });
		m_names_by_bundle = m_names;
		sort_by_number(m_names_by_bundle, [](const s_named_bundle& each) { return each.m_bundle; });
		std::stable_sort(m_names.begin(), m_names.end(), [](const s_named_bundle& a, const s_named_bundle& b) { return a.m_path_hash < b.m_path_hash; });

		// the same links from the other side. the owners are in order already
		std::vector<s_link> links;
		links.reserve(m_dependencies.m_linked.size());
		for (size_t i = 0; i < m_dependencies.m_bundles.size(); ++i)
			for (uint32_t j = m_dependencies.m_starts[i]; j < m_dependencies.m_starts[i + 1]; ++j)
				links.push_back({ m_dependencies.m_linked[j], m_dependencies.m_bundles[i] });
		sort_by_number(links, [](const s_link& each) { return each.m_linked; });
		m_dependents.m_linked.reserve(links.size());
		for (const auto& each : links) {
			if (m_dependents.m_bundles.empty() || m_dependents.m_bundles.back() != each.m_linked) {
				m_dependents.m_bundles.push_back(each.m_linked);
				m_dependents.m_starts.push_back(static_cast<uint32_t>(m_dependents.m_linked.size()));
			}
			m_dependents.m_linked.push_back(each.m_owner);
		}
		m_dependents.m_starts.push_back(static_cast<uint32_t>(m_dependents.m_linked.size()));
	}

	const s_bundle_row* c_game::row(uint32_t bundle) const {
		const auto found = range_of(m_rows, bundle, [](const s_bundle_row& each) { return uint64_t{ each.m_bundle }; });
		return found.empty() ? nullptr : found.data();
	}

	const s_bundle_row& c_game::known_row(uint32_t bundle) const {
		const auto* const found = row(bundle);
		require_data(found != nullptr, "a bundle is not in the asset index");
		return *found;
	}

	std::optional<uint32_t> c_game::bundle_of(uint64_t path_hash) const {
		const auto found = range_of(m_names, path_hash, [](const s_named_bundle& each) { return each.m_path_hash; });
		return found.empty() ? std::nullopt : std::optional(found[0].m_bundle);
	}

	std::vector<uint64_t> c_game::path_hashes(uint32_t bundle) const {
		std::vector<uint64_t> hashes;
		for (const auto& each : range_of(m_names_by_bundle, bundle, [](const s_named_bundle& named) { return uint64_t{ named.m_bundle }; }))
			hashes.push_back(each.m_path_hash);
		return hashes;
	}

	std::span<const uint32_t> c_game::dependencies(uint32_t bundle) const {
		return m_dependencies.of(bundle);
	}

	std::span<const uint32_t> c_game::dependents(uint32_t bundle) const {
		return m_dependents.of(bundle);
	}

	fs::path c_game::block_file(uint32_t block) const {
		return block_path(block);
	}

	fs::path c_game::block_path(uint32_t block) const {
		const auto folder = range_of(m_folders, block, [](const s_block_folder& each) { return uint64_t{ each.m_block }; });
		require_data(!folder.empty(), "a block is not in the asset index");
		const auto path = find_block(m_data, folder.back().m_folder, block);
		if (!path)
			refuse_data(("block " + std::to_string(block) + " is not installed").c_str());
		return *path;
	}

	static s_container read_container(const c_input_file& file, uint32_t offset) {
		require_data(offset < file.size(), "a bundle begins behind the end of its block");
		const uint64_t left = file.size() - offset;
		auto head = file.read(offset, static_cast<size_t>((std::min)(left, uint64_t{ 1024 }))); // enough for most
		const size_t size = container_head_size(head, static_cast<size_t>(left));
		if (size > head.size())
			head = file.read(offset, size);
		return parse_container(byte_view(head).first(size));
	}

	s_container c_game::container(uint32_t bundle) const {
		const auto& place = known_row(bundle);
		return read_container(c_input_file(block_path(place.m_block)), place.m_offset);
	}

	s_bundle c_game::load(uint32_t bundle) const {
		const auto& place = known_row(bundle);
		const c_input_file file(block_path(place.m_block));
		const auto container = read_container(file, place.m_offset);
		return read_bundle(file.read(place.m_offset, container.size()));
	}

	byte_buffer c_game::read(uint32_t bundle, size_t offset, size_t size) const {
		const auto& place = known_row(bundle);
		const c_input_file file(block_path(place.m_block));
		const auto container = read_container(file, place.m_offset);
		require_data(offset <= container.content_size() && size <= container.content_size() - offset, "a part of a bundle is outside of it");
		if (!size)
			return {};
		const size_t first = offset >> container.m_block_shift;
		const size_t last = (offset + size - 1) >> container.m_block_shift;
		const size_t begin = first ? container.m_blocks[first - 1].m_end : 0;
		auto stored = file.read(place.m_offset + container.data_offset() + begin, container.m_blocks[last].m_end - begin);
		auto content = unpack_blocks(container, first, last - first + 1, stored);
		content.erase(content.begin(), content.begin() + (offset - (first << container.m_block_shift)));
		content.resize(size);
		return content;
	}

	s_object_table c_game::objects(uint32_t bundle) const {
		return parse_object_table(read(bundle, 0, object_table_size(read(bundle, 0, serialized_header_size))));
	}

	std::string c_game::cab(uint32_t bundle) const {
		{
			const std::lock_guard lock(m_cab_lock);
			if (const auto known = m_cabs.find(bundle); known != m_cabs.end())
				return known->second;
		}
		const auto files = container(bundle).m_files;
		require_data(!files.empty(), "a bundle is empty");
		auto name = cab_name(files[0].m_name);
		const std::lock_guard lock(m_cab_lock);
		return m_cabs.emplace(bundle, std::move(name)).first->second;
	}
}
