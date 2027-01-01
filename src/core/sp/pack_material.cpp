// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_material.h"

#include <algorithm>
#include <set>

#include "core/sp/pack_hash.h"
#include "core/sp/pack_zen.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint64_t package_import = 2;
		constexpr size_t longest_tail = 100; // with a shader map it has kilobytes

		bool is_package_import(uint64_t object) { return object >> 62 == package_import; }

		std::string last_part(std::string_view path) {
			return std::string(path.substr(path.rfind('/') + 1));
		}

		class c_material {
		public:
			explicit c_material(byte_view sample) : m_parts(sample) {
				require_data(m_parts.m_data.size() == 1, "a material package of the game has more than one export");
				c_reader in(m_parts.m_data[0]);
				m_control = in.read<uint8_t>();
				m_properties = read_properties(in, m_parts);
				const auto tail = in.view(in.left());
				if (tail.size() > longest_tail)
					refuse_data("a material of the game that serves as a sample has shaders of its own", problem_kind::not_supported);
				m_tail.assign(tail.begin(), tail.end());
			}

			s_cooked_package make(const s_new_material& wanted) {
				choose_textures(wanted);
				link(wanted);
				set_numbers(wanted);
				set_streaming(wanted);
				m_parts.rename(wanted.m_package);
				c_writer out;
				out.write(m_control);
				write_properties(out, m_properties, m_parts);
				out.add(m_tail);
				m_parts.m_data[0] = out.take();
				return { wanted.m_package, m_parts.bytes(), {} };
			}

		private:
			// the name in one entry of a list of parameters
			std::string parameter(property_list& entry) const {
				auto& info = need_property(entry, "ParameterInfo", m_parts);
				require_data(info.m_blocks.size() == 1, "a parameter of a material has no name");
				return m_parts.text(property_value<s_mapped_name>(need_property(info.m_blocks[0], "Name", m_parts)));
			}

			s_property& value(property_list& entry) const { return need_property(entry, "ParameterValue", m_parts); }

			void choose_textures(const s_new_material& wanted) {
				auto& list = need_property(m_properties, "TextureParameterValues", m_parts).m_blocks;
				std::set<std::string> found;
				std::erase_if(list, [&](property_list& entry) {
					const auto name = parameter(entry);
					return std::ranges::find(wanted.m_textures, name, &s_material_texture::m_parameter) == wanted.m_textures.end() || !found.insert(name).second;
				});
				if (found.size() != wanted.m_textures.size())
					refuse_data("a material of the game that serves as a sample lacks a texture that the new one needs", problem_kind::not_supported);
			}

			// the parent stays where it is, the new textures take places of the old ones, and what is left refers to nothing
			void link(const s_new_material& wanted) {
				auto& imports = m_parts.m_imports;
				const auto parent_index = property_value<int32_t>(need_property(m_properties, "Parent", m_parts));
				const auto parent_place = static_cast<size_t>(-(static_cast<int64_t>(parent_index) + 1));
				require_data(parent_index < 0 && parent_place < imports.size() && is_package_import(imports[parent_place]), "a material of the game has no parent in another package");
				const auto parent = m_parts.imported(static_cast<size_t>(imports[parent_place] >> 32 & 0x3fffffff));
				const auto hash = static_cast<uint32_t>(imports[parent_place]);
				require_data(hash < m_parts.m_hashes.size() && m_parts.m_hashes[hash] == package_id(last_part(parent)), "a material of the game has a parent with another name than its package");

				// the game lists them by their id
				std::vector<std::string> packages{ parent };
				for (const auto& texture : wanted.m_textures)
					if (std::ranges::find(packages, texture.m_package) == packages.end())
						packages.push_back(texture.m_package);
				const auto in_order = [&] {
					auto sorted = packages;
					std::ranges::sort(sorted, {}, [](const std::string& each) { return package_id(each); });
					return sorted;
				}();
				std::vector<size_t> places{ parent_place }; // in the order of packages
				for (size_t i = 0; i < imports.size() && places.size() < packages.size(); ++i)
					if (is_package_import(imports[i]) && i != parent_place)
						places.push_back(i);
				if (places.size() != packages.size())
					refuse_data("a material of the game that serves as a sample has too few textures", problem_kind::not_supported);
				for (auto& each : imports)
					if (is_package_import(each))
						each = no_object;
				m_parts.m_hashes.clear();
				m_parts.m_packages.clear();
				for (const auto& each : in_order) {
					m_parts.m_hashes.push_back(package_id(last_part(each)));
					m_parts.m_packages.emplace_back(each, 0);
				}
				const s_zen_dependencies usual{ 0, { 0, 0, static_cast<uint32_t>(m_parts.m_entries.size()), 0 } };
				require_data(m_parts.m_dependencies.size() == 1 && m_parts.m_dependencies[0] == usual, "a material of the game waits for its imports in an unknown way");
				m_parts.m_entries.clear();
				const auto reference = [&](size_t i) { return -static_cast<int32_t>(places[i]) - 1; };
				for (size_t i = 0; i < packages.size(); ++i) {
					const auto number = static_cast<uint64_t>(std::ranges::find(in_order, packages[i]) - in_order.begin());
					imports[places[i]] = package_import << 62 | number << 32 | number;
					m_parts.m_entries.push_back(reference(i));
				}
				m_parts.m_dependencies[0].m_counts[2] = static_cast<uint32_t>(m_parts.m_entries.size());
				for (auto& entry : need_property(m_properties, "TextureParameterValues", m_parts).m_blocks) {
					const auto texture = std::ranges::find(wanted.m_textures, parameter(entry), &s_material_texture::m_parameter);
					set_property(value(entry), reference(static_cast<size_t>(std::ranges::find(packages, texture->m_package) - packages.begin())));
				}
			}

			void set_numbers(const s_new_material& wanted) {
				constexpr std::string_view glow = "Emissive Color";
				auto* const colors = find_property(m_properties, "VectorParameterValues", m_parts);
				// one that glows in its parent's own colour does not list it. an entry is the same for every parameter but for name and value
				if (wanted.m_glow && colors && !colors->m_blocks.empty() && std::ranges::none_of(colors->m_blocks, [&](property_list& entry) { return parameter(entry) == glow; })) {
					auto entry = colors->m_blocks.front();
					set_property(need_property(need_property(entry, "ParameterInfo", m_parts).m_blocks.at(0), "Name", m_parts), s_mapped_name{ m_parts.add_name(glow), 0 });
					if (auto* const id = find_property(entry, "ExpressionGUID", m_parts)) // for the editor, and this is that of another parameter
						set_property(*id, std::array<uint8_t, 16>{});
					colors->m_blocks.push_back(std::move(entry));
				}
				if (!wanted.m_keep_numbers) {
					// a bias for glass, which every material of the game sets
					if (auto* const scalars = find_property(m_properties, "ScalarParameterValues", m_parts))
						std::erase_if(scalars->m_blocks, [&](property_list& entry) { return parameter(entry) != "RefractionDepthBias"; });
					if (colors)
						std::erase_if(colors->m_blocks, [&](property_list& entry) { return !wanted.m_glow || parameter(entry) != glow; });
				}
				if (!wanted.m_glow)
					return;
				const auto& color = *wanted.m_glow;
				bool set = false;
				if (colors)
					for (auto& entry : colors->m_blocks)
						if (!set && parameter(entry) == glow) {
							set_property(value(entry), std::array{ color[0], color[1], color[2], 1.f });
							set = true;
						}
				if (!set)
					refuse_data("a material of the game that serves as a sample does not glow", problem_kind::not_supported);
			}

			// one entry for each texture, which tells the game how large to load it
			void set_streaming(const s_new_material& wanted) {
				auto* const streaming = find_property(m_properties, "TextureStreamingData", m_parts);
				if (!streaming)
					return;
				require_data(!streaming->m_blocks.empty(), "a material of the game has an empty list of streamed textures");
				const auto sample = streaming->m_blocks[0];
				streaming->m_blocks.clear();
				std::set<std::string> names;
				for (const auto& texture : wanted.m_textures)
					names.insert(last_part(texture.m_package));
				for (const auto& name : names) {
					auto& entry = streaming->m_blocks.emplace_back(sample);
					set_property(need_property(entry, "TextureName", m_parts), s_mapped_name{ m_parts.add_name(name), 0 });
				}
			}

			c_zen_parts m_parts;
			uint8_t m_control = 0;
			property_list m_properties;
			byte_buffer m_tail;
		};
	}

	s_cooked_package make_material(byte_view sample, const s_new_material& wanted) {
		return c_material(sample).make(wanted);
	}
}
