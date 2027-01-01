// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/saved_preview.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <optional>
#include <utility>

#include "core/build/guard.h"
#include "core/game/hash.h"
#include "core/image/texture.h"
#include "core/manifest.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		// v1, little endian: magic, version, counted pictures (width, height, RGBA8), counted shapes.
		// each shape: counted positions, normals, UVs, then counted pieces (picture number, counted indices).
		// v2 has an s_saved_surface before the indices of each piece. it is written only if a piece has a surface
		// v3: magic, 3, base version (1 or 2), base body, counted s_saved_detail records each followed by its blocks
		constexpr uint32_t magic = 0x56505452, format = 1, surface_format = 2, detail_format = 3; // RTPV
		constexpr size_t most_bytes = 64 << 20, most_manifest = 1 << 20;
		constexpr size_t most_shapes = 256, most_pictures = 128, most_pixels = 8 << 20;
		constexpr uint32_t picture_side = 512, normal_side = 256;
		using point = std::array<float, 3>;
		using uv = std::array<float, 2>;
		using pixel = std::array<uint8_t, 4>;
		static_assert(sizeof(point) == 12 && sizeof(uv) == 8 && sizeof(pixel) == 4);

		struct s_saved_surface {
			uint32_t m_known = 0; // 0: the piece has none
			uint32_t m_blend = 0, m_one_sided = 0, m_unlit = 0;
			float m_cutoff = 0.f, m_opacity = 1.f, m_gain = 1.f;
			uint32_t m_normal = 0; // number of its picture
		};
		static_assert(sizeof(s_saved_surface) == 32);

		struct s_saved_detail {
			uint32_t m_picture, m_format, m_width, m_height, m_bytes;
		};
		static_assert(sizeof(s_saved_detail) == 20);

		bool matches_detail(const s_bc_chain& chain, const s_image& image) {
			if (!image.m_width || !image.m_height || !valid_preview_detail(chain))
				return false;
			auto w = chain.m_width, h = chain.m_height;
			if (w <= image.m_width && h <= image.m_height)
				return false;
			while (w > image.m_width || h > image.m_height) {
				w = (std::max)(1u, w / 2);
				h = (std::max)(1u, h / 2);
			}
			if (w != image.m_width || h != image.m_height)
				return false;
			// An authored small chain, unlike filtered pixels, must be the exact tail.
			const auto& bc = image.m_bc;
			return !bc || (bc->m_format == chain.m_format && bc->m_width == w && bc->m_height == h && valid_bc_chain(*bc) &&
				bc->m_blocks.size() <= chain.m_blocks.size() && std::equal(bc->m_blocks.rbegin(), bc->m_blocks.rend(), chain.m_blocks.rbegin()));
		}

		bool diffuse_only(std::span<const s_figure_shape* const> shapes, const s_image* image) {
			bool used = false;
			for (const auto* shape : shapes) {
				for (const auto& piece : shape->m_pieces) {
					if (piece.m_surface && piece.m_surface->m_normal == image)
						return false;
					used = used || piece.m_picture == image;
				}
			}
			return used;
		}

		struct s_limits {
			size_t m_vertices = 512 << 10, m_pieces = 4096, m_indices = 3 * (512 << 10), m_turned = 2 << 20;

			bool shape(size_t vertices, size_t pieces) {
				// draw_card turns the whole vertex array once per piece
				if (!vertices || !pieces || vertices > m_vertices || pieces > m_pieces || vertices > m_turned / pieces)
					return false;
				m_vertices -= vertices;
				m_pieces -= pieces;
				m_turned -= vertices * pieces;
				return true;
			}

			bool indices(size_t count) {
				if (!count || count % 3 || count > m_indices)
					return false;
				m_indices -= count;
				return true;
			}
		};

		template <typename type>
		bool usable(const std::vector<type>& values, size_t vertices, float limit) {
			if (!values.empty() && values.size() != vertices)
				return false;
			for (const auto& value : values)
				for (float each : value)
					if (!std::isfinite(each) || std::abs(each) > limit)
						return false;
			return true;
		}

		bool usable(const s_figure_shape& shape) {
			const size_t count = shape.m_positions.size();
			return usable(shape.m_positions, count, 10000.f) && usable(shape.m_normals, count, 16.f) && usable(shape.m_uvs, count, 65536.f);
		}

		bool in_range(const std::vector<uint32_t>& indices, size_t vertices) {
			return std::ranges::all_of(indices, [&](uint32_t i) { return i < vertices; });
		}

		template <typename type>
		void write_list(c_writer& out, const std::vector<type>& values) {
			out.write(static_cast<uint32_t>(values.size()));
			out.list<type>(values);
		}

		const s_image* picture_of(const s_figure_shape::s_piece& piece) {
			return piece.m_picture && !piece.m_picture->m_pixels.empty() ? piece.m_picture : nullptr;
		}

		const s_image* normal_of(const s_figure_shape::s_piece& piece) {
			const auto* const normal = piece.m_surface ? piece.m_surface->m_normal : nullptr;
			return normal && !normal->m_pixels.empty() ? normal : nullptr;
		}
	}

	byte_buffer encode_preview(std::span<const s_figure_shape* const> shapes, std::stop_token cancel) {
		s_limits limits;
		uint32_t count = 0;
		std::vector<const s_image*> pictures{ nullptr }; // number zero draws grey
		std::vector<const s_image*> normals; // those of them that hold no colours
		bool surfaces = false;
		if (shapes.size() > most_shapes)
			return {};
		for (const auto* shape : shapes) {
			if (cancel.stop_requested() || !shape)
				return {};
			if (shape->m_pieces.empty())
				continue;
			++count;
			if (!limits.shape(shape->m_positions.size(), shape->m_pieces.size()) || !usable(*shape))
				return {};
			for (const auto& piece : shape->m_pieces) {
				if (!limits.indices(piece.m_indices.size()) || !in_range(piece.m_indices, shape->m_positions.size()))
					return {};
				const auto* picture = picture_of(piece);
				if (std::ranges::find(pictures, picture) == pictures.end())
					pictures.push_back(picture);
				surfaces = surfaces || piece.m_surface.has_value();
				if (const auto* normal = normal_of(piece); std::ranges::find(pictures, normal) == pictures.end()) {
					pictures.push_back(normal);
					normals.push_back(normal);
				}
			}
		}
		if (!count || pictures.size() - 1 > most_pictures)
			return {};

		c_writer out;
		out.write(magic);
		out.write(surfaces ? surface_format : format);
		out.write(static_cast<uint32_t>(pictures.size() - 1));
		std::vector<uint32_t> candidates;
		size_t pixels = 0, source_pixels = 0;
		for (size_t i = 1; i < pictures.size(); ++i) {
			const auto* image = pictures[i];
			if (cancel.stop_requested() || size_t{ image->m_width } * image->m_height != image->m_pixels.size() ||
				image->m_pixels.size() > (64 << 20) - source_pixels)
				return {};
			source_pixels += image->m_pixels.size();
			s_image reduced;
			const bool colors = std::ranges::find(normals, image) == normals.end();
			while ((std::max)(image->m_width, image->m_height) > (colors ? picture_side : normal_side)) {
				reduced = halved(*image, colors);
				image = &reduced;
				if (cancel.stop_requested())
					return {};
			}
			pixels += image->m_pixels.size();
			if (pixels > most_pixels)
				return {};
			out.write(image->m_width);
			out.write(image->m_height);
			out.list<pixel>(image->m_pixels);
			if (const auto& chain = pictures[i]->m_detail; chain && colors && matches_detail(*chain, *image) && diffuse_only(shapes, pictures[i]))
				candidates.push_back(static_cast<uint32_t>(i));
		}
		out.write(count);
		for (const auto* shape : shapes) {
			if (cancel.stop_requested())
				return {};
			if (shape->m_pieces.empty())
				continue;
			write_list(out, shape->m_positions);
			write_list(out, shape->m_normals);
			write_list(out, shape->m_uvs);
			out.write(static_cast<uint32_t>(shape->m_pieces.size()));
			for (const auto& piece : shape->m_pieces) {
				const auto number = [&](const s_image* picture) { return static_cast<uint32_t>(std::ranges::find(pictures, picture) - pictures.begin()); };
				out.write(number(picture_of(piece)));
				if (surfaces) {
					s_saved_surface saved;
					if (const auto& surface = piece.m_surface)
						saved = { 1, static_cast<uint32_t>(surface->m_blend), surface->m_one_sided, surface->m_unlit, surface->m_cutoff, surface->m_opacity, surface->m_gain, number(normal_of(piece)) };
					out.write(saved);
				}
				write_list(out, piece.m_indices);
			}
		}
		if (out.size() > most_bytes || cancel.stop_requested())
			return {};

		size_t total = out.size() + sizeof(detail_format) + sizeof(uint32_t), remaining = preview_detail_budget;
		std::vector<s_saved_detail> details;
		for (const auto number : candidates) {
			const auto& chain = *pictures[number]->m_detail;
			const auto bytes = chain.m_blocks.size();
			if (bytes > remaining || total + sizeof(s_saved_detail) + bytes > most_bytes)
				continue;
			details.push_back({ number, chain.m_format, chain.m_width, chain.m_height, static_cast<uint32_t>(bytes) });
			remaining -= bytes;
			total += sizeof(s_saved_detail) + bytes;
		}
		if (details.empty())
			return out.take();

		c_writer extended;
		extended.reserve(total);
		extended.write(magic);
		extended.write(detail_format);
		extended.add(byte_view(out.take()).subspan(sizeof(magic)));
		extended.write(static_cast<uint32_t>(details.size()));
		for (const auto& detail : details) {
			if (cancel.stop_requested())
				return {};
			extended.write(detail);
			extended.add(pictures[detail.m_picture]->m_detail->m_blocks);
		}
		return extended.take();
	}

	namespace {
		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		byte_buffer read_saved(const fs::path& file, size_t limit, std::stop_token cancel) {
			check_stop(cancel);
			const HANDLE opened = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
			if (opened == INVALID_HANDLE_VALUE)
				throw s_refused{ { problem_kind::no_access, {}, 0, "cannot open a saved preview file", true, "The saved preview could not be opened." } };
			const std::unique_ptr<void, decltype(&CloseHandle)> handle(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			require_data(GetFileType(opened) == FILE_TYPE_DISK && GetFileInformationByHandle(opened, &info) &&
				!(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
				!info.nFileSizeHigh && info.nFileSizeLow && info.nFileSizeLow <= limit, "invalid preview file or size");
			byte_buffer data(info.nFileSizeLow);
			for (size_t at = 0; at < data.size();) {
				check_stop(cancel);
				const auto bytes = static_cast<DWORD>((std::min)(size_t{ 1 } << 20, data.size() - at));
				DWORD read = 0;
				require_data(ReadFile(opened, data.data() + at, bytes, &read, nullptr) && read == bytes, "cannot read saved preview");
				at += bytes;
			}
			return data;
		}

		// a short list can still cover the whole picture thousands of times. bound the raster by the
		// triangles' box diagonals, which bound both sides of their projections at every angle.
		struct s_work {
			point m_low{ 10000.f, 10000.f, 10000.f }, m_high{ -10000.f, -10000.f, -10000.f };
			double m_squared = 0.;
			size_t m_triangles = 0;

			void add(const std::vector<point>& positions, const std::vector<uint32_t>& indices) {
				for (size_t i = 0; i < indices.size(); i += 3) {
					const auto &a = positions[indices[i]], &b = positions[indices[i + 1]], &c = positions[indices[i + 2]];
					for (size_t axis = 0; axis < 3; ++axis) {
						const auto [low, high] = std::minmax({ a[axis], b[axis], c[axis] });
						m_low[axis] = (std::min)(m_low[axis], low);
						m_high[axis] = (std::max)(m_high[axis], high);
						const double length = high - low;
						m_squared += length * length;
					}
					++m_triangles;
				}
			}

			bool fits(uint32_t size, float yaw, float pitch) const {
				const double x = m_high[0] - m_low[0], y = m_high[1] - m_low[1], z = m_high[2] - m_low[2];
				const double across = (std::max)(x, z), angle = std::abs(pitch) * std::numbers::pi / 180.;
				const double extent = yaw == 0.f && pitch == 0.f ? (std::max)(x, y) : (std::max)(across, y * std::cos(angle) + across * std::sin(angle));
				if (extent < 1e-6)
					return false;
				// four samples per side and up to two extra samples per triangle side for rounding
				const double cost = std::sqrt(m_squared) * (4. * size / extent) + 2. * std::sqrt(static_cast<double>(m_triangles));
				return cost * cost <= (192 << 20);
			}
		};

		struct s_scene : s_saved_figure {
			s_work m_work;
		};

		template <typename type>
		std::vector<type> channel(c_reader& in, size_t vertices) {
			const auto count = in.read<uint32_t>();
			require_data(!count || count == vertices, "invalid vertex channel");
			return in.list<type>(count);
		}

		bool usable_surface(uint32_t blend, float cutoff, float opacity, float gain) {
			const auto within = [](float value, float most) { return value >= 0.f && value <= most; };
			return blend <= static_cast<uint32_t>(s_surface::blend::added) && within(cutoff, 1.f) && within(opacity, 1.f) && within(gain, 4.f);
		}

		std::optional<s_surface> read_surface(c_reader& in, const std::vector<s_image>& pictures) {
			const auto saved = in.read<s_saved_surface>();
			if (!saved.m_known)
				return std::nullopt;
			require_data(saved.m_known == 1 && saved.m_one_sided <= 1 && saved.m_unlit <= 1 && saved.m_normal <= pictures.size() &&
				usable_surface(saved.m_blend, saved.m_cutoff, saved.m_opacity, saved.m_gain), "invalid preview surface");
			return s_surface{ static_cast<s_surface::blend>(saved.m_blend), saved.m_cutoff, saved.m_opacity, saved.m_one_sided != 0, saved.m_gain, saved.m_unlit != 0,
				saved.m_normal ? &pictures[saved.m_normal - 1] : nullptr };
		}

		void read_details(c_reader& in, s_scene& scene, std::stop_token cancel) {
			const auto count = in.read<uint32_t>();
			require_data(count && count <= scene.m_pictures.size(), "invalid preview detail count");
			size_t remaining = preview_detail_budget;
			for (uint32_t i = 0; i < count; ++i) {
				check_stop(cancel);
				const auto detail = in.read<s_saved_detail>();
				require_data(detail.m_picture && detail.m_picture <= scene.m_pictures.size() && detail.m_bytes <= remaining, "invalid preview detail size or index");
				auto& image = scene.m_pictures[detail.m_picture - 1];
				require_data(!image.m_detail && diffuse_only(scene.m_drawn, &image), "invalid preview detail target");
				s_bc_chain chain{ detail.m_format, detail.m_width, detail.m_height, in.list<uint8_t>(detail.m_bytes) };
				require_data(matches_detail(chain, image), "invalid preview detail mip chain");
				remaining -= detail.m_bytes;
				image.m_detail = std::make_shared<const s_bc_chain>(std::move(chain));
			}
		}

		std::unique_ptr<s_scene> decode_scene(byte_view data, std::stop_token cancel) {
			require_data(data.size() <= most_bytes, "invalid preview size");
			c_reader in(data);
			require_data(in.read<uint32_t>() == magic, "unknown preview format");
			const auto saved = in.read<uint32_t>();
			const auto version = saved == detail_format ? in.read<uint32_t>() : saved;
			require_data(version == format || version == surface_format, "unknown preview format");
			const auto pictures = in.read<uint32_t>();
			require_data(pictures <= most_pictures, "too many preview pictures");
			auto scene = std::make_unique<s_scene>();
			scene->m_pictures.resize(pictures);
			size_t pixels = 0;
			for (auto& image : scene->m_pictures) {
				check_stop(cancel);
				image.m_width = in.read<uint32_t>();
				image.m_height = in.read<uint32_t>();
				require_data(image.m_width && image.m_width <= picture_side && image.m_height && image.m_height <= picture_side, "invalid preview picture");
				const size_t count = size_t{ image.m_width } * image.m_height;
				pixels += count;
				require_data(pixels <= most_pixels, "preview pictures too large");
				image.m_pixels = in.list<pixel>(count);
			}

			s_limits limits;
			const auto shapes = in.read<uint32_t>();
			require_data(shapes && shapes <= most_shapes, "invalid preview shape count");
			scene->m_shapes.resize(shapes);
			for (auto& shape : scene->m_shapes) {
				check_stop(cancel);
				const auto vertices = in.read<uint32_t>();
				require_data(vertices && vertices <= limits.m_vertices, "invalid preview vertex count");
				shape.m_positions = in.list<point>(vertices);
				shape.m_normals = channel<point>(in, vertices);
				shape.m_uvs = channel<uv>(in, vertices);
				const auto pieces = in.read<uint32_t>();
				require_data(limits.shape(vertices, pieces) && usable(shape), "invalid preview shape");
				shape.m_pieces.resize(pieces);
				for (auto& piece : shape.m_pieces) {
					check_stop(cancel);
					const auto picture = in.read<uint32_t>();
					if (version == surface_format)
						piece.m_surface = read_surface(in, scene->m_pictures);
					const auto indices = in.read<uint32_t>();
					require_data(picture <= pictures && limits.indices(indices), "invalid preview piece");
					if (picture)
						piece.m_picture = &scene->m_pictures[picture - 1];
					piece.m_indices = in.list<uint32_t>(indices);
					require_data(in_range(piece.m_indices, vertices), "invalid preview index");
					scene->m_work.add(shape.m_positions, piece.m_indices);
				}
				scene->m_drawn.push_back(&shape);
			}
			if (saved == detail_format)
				read_details(in, *scene, cancel);
			require_data(!in.left(), "extra preview data");
			return scene;
		}

		std::unique_ptr<s_scene> load_scene(const fs::path& folder, std::stop_token cancel) {
			const auto text = read_saved(folder / manifest_name, most_manifest, cancel);
			const auto manifest = parse_manifest({ reinterpret_cast<const char*>(text.data()), text.size() });
			require_data(manifest.has_value(), "invalid manifest");
			const auto file = std::ranges::find(manifest->m_files, saved_preview_name, &s_manifest_file::m_name);
			if (file == manifest->m_files.end())
				throw s_refused{ { problem_kind::file_missing, {}, 0, "no preview in manifest", true, "Only a front picture was saved. Convert the model again to turn it." } };
			require_data(file->m_bytes && file->m_bytes <= most_bytes, "invalid preview size");
			const auto data = read_saved(folder / saved_preview_name, file->m_bytes, cancel);
			require_data(data.size() == file->m_bytes && sha256(data) == file->m_sha256, "preview does not match manifest");
			check_stop(cancel);
			return decode_scene(data, cancel);
		}

		class c_saved_preview final : public c_preview_source {
		public:
			explicit c_saved_preview(fs::path folder) : m_folder(std::move(folder)) {}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
				return draw(options, size, 0.f, 0.f, cancel);
			}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel) override {
				return with_scene(options, yaw, pitch, cancel, [&](s_preview& result) {
					size = std::clamp(size, 16u, 1024u);
					pitch = std::clamp(pitch, -60.f, 60.f);
					if (!m_scene->m_work.fits(size, yaw, pitch))
						throw s_refused{ { problem_kind::not_supported, {}, 0, "preview outside drawing limits", true, "This model cannot be drawn at this size and angle." } };
					const auto image = draw_shapes(m_scene->m_drawn, size, yaw, pitch);
					check_stop(cancel);
					result.m_width = image.m_width;
					result.m_height = image.m_height;
					result.m_rgba.resize(image.m_pixels.size() * sizeof(pixel));
					std::memcpy(result.m_rgba.data(), image.m_pixels.data(), result.m_rgba.size());
				});
			}

			std::shared_ptr<const s_saved_figure> figure(std::span<const uint32_t> options, std::stop_token cancel, s_preview& report) override {
				std::shared_ptr<const s_saved_figure> scene;
				report = with_scene(options, 0.f, 0.f, cancel, [&](s_preview&) { scene = m_scene; });
				return cancel.stop_requested() ? nullptr : scene;
			}

		private:
			s_preview with_scene(std::span<const uint32_t> options, float yaw, float pitch, std::stop_token cancel, auto&& use) {
				s_preview result;
				try {
					if (auto failure = guarded([&] {
						check_stop(cancel);
						if (!options.empty() || !std::isfinite(yaw) || !std::isfinite(pitch))
							throw s_refused{ { problem_kind::not_supported, {}, 0, "invalid pose or options", true, "This view is not available for a saved model." } };
						if (!m_scene)
							m_scene = std::static_pointer_cast<const s_scene>(load_saved_figure(m_folder, cancel)); // load_scene retains the CPU work bound
						check_stop(cancel);
						use(result);
					})) {
						if (failure->m_text.empty()) {
							failure->m_kind = problem_kind::file_damaged;
							failure->m_text = "The saved preview is damaged or from another version. Convert the model again to replace it.";
						}
						result.m_problems.push_back(std::move(*failure));
					}
				} catch (const s_cancelled&) {
					return {};
				}
				if (cancel.stop_requested())
					return {};
				return result;
			}

			const fs::path m_folder;
			std::shared_ptr<const s_scene> m_scene;
		};
	}

	std::shared_ptr<const s_saved_figure> load_saved_figure(const fs::path& folder, std::stop_token cancel) {
		auto scene = load_scene(folder, cancel);
		check_stop(cancel);
		return scene;
	}

	std::shared_ptr<const s_saved_figure> snapshot_figure(std::span<const s_figure_shape* const> shapes, std::stop_token cancel) {
		check_stop(cancel);
		if (shapes.empty() || shapes.size() > most_shapes)
			return {};
		s_limits limits;
		limits.m_turned = SIZE_MAX; // only the CPU raster turns the whole shape for each piece
		auto scene = std::make_shared<s_saved_figure>();
		scene->m_shapes.reserve(shapes.size());
		scene->m_pictures.reserve(most_pictures); // pointers are bound as each piece is copied
		std::vector<std::pair<const s_image*, bool>> originals;
		size_t remaining = most_pixels, detail_left = preview_detail_budget;
		const auto bind = [&](const s_image*& picture, bool colors) {
			if (!picture || picture->m_pixels.empty()) {
				picture = nullptr;
				return true;
			}
			const auto w = picture->m_width, h = picture->m_height;
			const bool shrink = w > picture_side || h > picture_side;
			const auto key = std::pair{ picture, colors && (shrink || picture->m_detail) }; // no diffuse detail on linear maps
			const auto found = std::ranges::find(originals, key);
			if (found != originals.end()) {
				picture = &scene->m_pictures[static_cast<size_t>(found - originals.begin())];
				return true;
			}
			if (originals.size() == most_pictures || w > picture_side * 2 || h > picture_side * 2 || size_t{ w } * h != picture->m_pixels.size())
				return false;
			const size_t count = shrink ? size_t{ (std::max)(1u, w / 2) } * (std::max)(1u, h / 2) : picture->m_pixels.size();
			if (count > remaining)
				return false;
			remaining -= count;
			originals.push_back(key);
			if (shrink)
				scene->m_pictures.push_back(halved(*picture, colors));
			else {
				auto& copy = scene->m_pictures.emplace_back(*picture);
				if (const auto& bc = copy.m_bc; bc && (bc->m_width != w || bc->m_height != h || !valid_bc_chain(*bc)))
					copy.m_bc.reset();
				if (const auto& detail = copy.m_detail) {
					if (colors && detail->m_blocks.size() <= detail_left && matches_detail(*detail, *picture))
						detail_left -= detail->m_blocks.size();
					else
						copy.m_detail.reset();
				}
			}
			picture = &scene->m_pictures.back();
			return true;
		};
		for (const auto* shape : shapes) {
			check_stop(cancel);
			if (!shape)
				return {};
			if (shape->m_pieces.empty())
				continue;
			if (!limits.shape(shape->m_positions.size(), shape->m_pieces.size()) || !usable(*shape))
				return {};
			for (const auto& piece : shape->m_pieces) {
				check_stop(cancel);
				if (!limits.indices(piece.m_indices.size()) || !in_range(piece.m_indices, shape->m_positions.size()))
					return {};
				if (const auto& surface = piece.m_surface; surface && !usable_surface(static_cast<uint32_t>(surface->m_blend), surface->m_cutoff, surface->m_opacity, surface->m_gain))
					return {};
			}
			auto& copy = scene->m_shapes.emplace_back(*shape);
			for (auto& piece : copy.m_pieces) {
				check_stop(cancel);
				if (!bind(piece.m_picture, true) || (piece.m_surface && !bind(piece.m_surface->m_normal, false)))
					return {};
			}
			scene->m_drawn.push_back(&copy);
		}
		check_stop(cancel);
		return scene->m_drawn.empty() ? nullptr : scene;
	}

	bool preview_drawable(byte_view data, std::stop_token cancel) {
		bool drawable = false;
		const auto error = guarded([&] {
			check_stop(cancel);
			const auto scene = decode_scene(data, cancel);
			// the viewer retries a large picture at 320 pixels
			drawable = scene->m_work.fits(320, -20.f, 0.f);
		});
		return !error && drawable;
	}

	std::unique_ptr<c_preview_source> open_saved_preview(const fs::path& folder, const fs::path&) {
		return std::make_unique<c_saved_preview>(folder);
	}
}
