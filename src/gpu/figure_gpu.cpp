// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/figure_gpu.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <numbers>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "core/build/figure.h"
#include "figure_vs.h"
#include "figure_ps.h"
#include "cutout_ps.h"
#include "resolve_vs.h"
#include "resolve_ps.h"

namespace rt_meshtool {
	using Microsoft::WRL::ComPtr;

	namespace {
		using point = std::array<float, 3>;
		using blend = s_surface::blend;
		using texture_view = ComPtr<ID3D11ShaderResourceView>;
		constexpr auto srgb = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
		constexpr UINT samples = 4;
		constexpr std::array arm_angles{ 0.f, -1.22f, -.035f };

		struct s_failure {
			const char* m_what;
			HRESULT m_result = S_OK;
		};

		void check(HRESULT result, const char* what) {
			if (FAILED(result))
				throw s_failure{ what, result };
		}

		template<typename function>
		bool attempt(std::string& error, function run) {
			error.clear();
			try {
				run();
				return true;
			} catch (const s_failure& failure) {
				error = failure.m_what;
				if (FAILED(failure.m_result))
					error += std::format(" (0x{:08X})", static_cast<uint32_t>(failure.m_result));
			} catch (const std::bad_alloc&) {
				error = "Out of memory";
			}
			return false;
		}

		struct s_vertex {
			point m_position, m_normal;
			std::array<float, 2> m_uv;
			std::array<float, 4> m_arm{};
		};

		struct s_camera {
			point m_center;
			float m_scale;
			float m_cy, m_sy, m_cp, m_sp;
			float m_depth_scale;
			float m_pan_x, m_pan_y, m_edge_width;
			float m_arm_angle;
			std::array<float, 3> m_padding{};

			float depth(const point& p) const {
				return p[1] * m_sp + (p[2] * m_cy - p[0] * m_sy) * m_cp;
			}
		};

		struct s_material_data {
			float m_cutoff, m_opacity, m_gain;
			uint32_t m_mode, m_surface, m_color, m_normal, m_unlit;
		};
		static_assert(sizeof(s_vertex) == 48 && sizeof(s_camera) == 64 && sizeof(s_material_data) == 32);
		static_assert(offsetof(s_vertex, m_arm) == 32 && offsetof(s_camera, m_edge_width) == 44 && offsetof(s_camera, m_arm_angle) == 48);
		static_assert(static_cast<int>(blend::sheer) == 2 && static_cast<int>(blend::multiplied) == 3 && static_cast<int>(blend::added) == 4);

		struct s_bounds {
			point m_low{ 1e7f, 1e7f, 1e7f }, m_high{ -1e7f, -1e7f, -1e7f };

			void include(const point& p) {
				for (size_t i = 0; i < 3; ++i) {
					m_low[i] = (std::min)(m_low[i], p[i]);
					m_high[i] = (std::max)(m_high[i], p[i]);
				}
			}

			point center() const {
				return { (m_low[0] + m_high[0]) / 2, (m_low[1] + m_high[1]) / 2, (m_low[2] + m_high[2]) / 2 };
			}

			bool outside(const s_camera& camera) const {
				const auto middle = center();
				const float x = middle[0] - camera.m_center[0], y = middle[1] - camera.m_center[1], z = middle[2] - camera.m_center[2];
				const float u = (x * camera.m_cy + z * camera.m_sy) * camera.m_scale + camera.m_pan_x;
				const float v = (y * camera.m_cp - (z * camera.m_cy - x * camera.m_sy) * camera.m_sp) * camera.m_scale + camera.m_pan_y;
				const float span = (m_high[0] - m_low[0]) + (m_high[1] - m_low[1]) + (m_high[2] - m_low[2]);
				return (std::max)(std::abs(u), std::abs(v)) > 1.01f + span * camera.m_scale;
			}

			s_camera camera(float yaw, float pitch, float zoom, float pan_x, float pan_y, float arm_angle) const {
				if (!std::isfinite(yaw) || !std::isfinite(pitch) || !(zoom > 0.f && zoom <= 64.f) ||
					!(std::abs(pan_x) <= 64.f && std::abs(pan_y) <= 64.f))
					throw s_failure{ "Invalid figure camera" };
				const bool turned = yaw != 0 || pitch != 0 || arm_angle != 0.f;
				const double ya = yaw * std::numbers::pi / 180., pa = std::clamp(pitch, -60.f, 60.f) * std::numbers::pi / 180.;
				const double cp = std::cos(pa), sp = std::sin(pa);
				const float x = m_high[0] - m_low[0], y = m_high[1] - m_low[1], z = m_high[2] - m_low[2];
				const double across = arm_angle != 0.f ? std::hypot(x, z) : (std::max)(x, z);
				const double extent = turned ? (std::max)(across, y * cp + across * std::abs(sp)) : (std::max)(x, y);
				if (extent < 1e-6)
					throw s_failure{ "Empty figure bounds" };
				// widen the fade gradually as the camera leaves the fitted view
				const float edge = (std::min)(.065f, (std::max)(0.f, (zoom - 1.f) * .5f) + (std::max)(std::abs(pan_x), std::abs(pan_y)));
				return { center(), static_cast<float>(1.88 * zoom / extent), static_cast<float>(std::cos(ya)), static_cast<float>(std::sin(ya)),
					static_cast<float>(cp), static_cast<float>(sp), 0.99f / std::sqrt(x * x + y * y + z * z), 2.f * pan_x, -2.f * pan_y, edge, arm_angle };
			}
		};

		struct s_targets {
			ComPtr<ID3D11RenderTargetView> m_scene, m_output;
			ComPtr<ID3D11DepthStencilView> m_depth;
			texture_view m_samples, m_view;
			uint32_t m_side = 0;
		};

		struct s_part_info {
			UINT m_count = 0;
			blend m_blend = blend::closed;
			bool m_one_sided = false;
			std::array<point, arm_angles.size()> m_centers{};
		};

		struct s_part : s_part_info {
			ComPtr<ID3D11Buffer> m_vertices, m_indices, m_material;
			texture_view m_picture, m_normal;
		};

		// the projected triangle fits inside its projected area plus a pixel-wide border for sample rounding
		struct s_coverage {
			std::array<double, 3> m_area{};
			double m_border = 0.;

			void add(const point& a, const point& b, const point& c) {
				double diagonal = 0.;
				for (size_t i = 0; i < 3; ++i) {
					const size_t j = (i + 1) % 3, k = (i + 2) % 3;
					const double u = double(b[j]) - a[j], v = double(b[k]) - a[k];
					m_area[i] += 0.5 * std::abs(u * (double(c[k]) - a[k]) - v * (double(c[j]) - a[j]));
					const auto [lo, hi] = std::minmax({ a[i], b[i], c[i] });
					diagonal += (double(hi) - lo) * (double(hi) - lo);
				}
				m_border += 4. * std::sqrt(diagonal);
			}

			double pixels(const s_camera& camera, uint32_t side) const {
				const double area = m_area[0] * std::abs(camera.m_sy * camera.m_cp) + m_area[1] * std::abs(camera.m_sp) +
					m_area[2] * std::abs(camera.m_cy * camera.m_cp);
				const double scale = 0.5 * camera.m_scale * side;
				return area * scale * scale + m_border * scale;
			}
		};

		struct s_payload {
			UINT m_kind, m_width, m_height; // bind flag for buffers, DXGI format for textures
			std::string m_data;
		};
		using payload = std::shared_ptr<const s_payload>;

		struct s_planned_part : s_part_info {
			payload m_vertices, m_indices, m_material, m_picture, m_normal;
		};

		template<typename resource>
		struct s_cache {
			std::map<payload, resource> m_items;

			template<typename create>
			resource acquire(const s_cache& previous, const payload& key, s_figure_upload::s_count& count, uint64_t& uploaded, create make) {
				if (!key)
					return {};
				auto [entry, inserted] = m_items.try_emplace(key);
				if (inserted) {
					if (const auto old = previous.m_items.find(key); old != previous.m_items.end()) {
						entry->second = old->second;
						++count.m_reused;
					} else {
						entry->second = make(*key);
						++count.m_created;
						uploaded += key->m_data.size();
					}
				}
				return entry->second;
			}
		};

		struct s_model {
			figure_plan m_plan;
			std::vector<s_part> m_parts;
			std::vector<size_t> m_sheer;
			s_cache<ComPtr<ID3D11Buffer>> m_buffers;
			s_cache<texture_view> m_textures;
			s_figure_upload m_upload;
		};

		struct s_region {
			s_bounds m_bounds;
			s_coverage m_coverage;
		};

		struct s_geometry {
			s_bounds m_bounds;
			s_coverage m_coverage;
			std::vector<s_region> m_regions;

			bool fits(const s_camera& camera, uint32_t side, size_t triangles) const {
				const double budget = (16 << 20) + 32. * side * side - 4. * static_cast<double>(triangles);
				if (m_coverage.pixels(camera, side) <= budget)
					return true;
				// at high zoom much of the model is clipped; only charge regions that can reach the viewport
				double pixels = 0.;
				for (const auto& region : m_regions) {
					if (!region.m_bounds.outside(camera))
						pixels += region.m_coverage.pixels(camera, side);
					if (pixels > budget)
						return false;
				}
				return true;
			}
		};

		ComPtr<ID3D11Buffer> buffer(ID3D11Device* device, UINT bind, UINT size, const void* data) {
			D3D11_BUFFER_DESC desc{};
			desc.BindFlags = bind;
			desc.ByteWidth = size;
			desc.Usage = data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
			const D3D11_SUBRESOURCE_DATA initial{ data, 0, 0 };
			ComPtr<ID3D11Buffer> result;
			check(device->CreateBuffer(&desc, data ? &initial : nullptr, &result), "Cannot create figure buffer");
			return result;
		}

		ComPtr<ID3D11BlendState> blending(ID3D11Device* device, D3D11_BLEND source, D3D11_BLEND destination, bool keep_alpha) {
			D3D11_BLEND_DESC desc{};
			desc.RenderTarget[0] = { TRUE, source, destination, D3D11_BLEND_OP_ADD, keep_alpha ? D3D11_BLEND_ZERO : D3D11_BLEND_ONE,
				keep_alpha ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
			ComPtr<ID3D11BlendState> state;
			check(device->CreateBlendState(&desc, &state), "Cannot create figure blend state");
			return state;
		}
	}

	struct s_figure_plan {
		bool m_can_pose = false;
		std::array<s_geometry, arm_angles.size()> m_poses;
		uint64_t m_bytes = 0;
		size_t m_triangles = 0;
		std::vector<s_planned_part> m_parts;
		// each view points into its own immutable value, never a caller's snapshot
		using key = std::tuple<UINT, UINT, UINT, std::string_view>;
		std::map<key, payload> m_data;
		uint32_t m_compressed = 0;
	};

	namespace {
		DXGI_FORMAT block_format(uint32_t format, bool colors) {
			switch (format) {
			case 1: return colors ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
			case 2: return colors ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
			case 3: return colors ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
			case 4: return colors ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_BC4_UNORM;
			case 5: return colors ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_BC5_UNORM;
			case 7: return colors ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
			default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		constexpr UINT compressed_levels(UINT w, UINT h, DXGI_FORMAT format, size_t bytes, auto emit) {
			const UINT block = format == DXGI_FORMAT_BC1_UNORM_SRGB || format == DXGI_FORMAT_BC1_UNORM || format == DXGI_FORMAT_BC4_UNORM ? 8u : 16u;
			UINT count = 0;
			size_t offset = 0;
			for (;;) {
				const UINT pitch = ((w + 3) / 4) * block, size = ((h + 3) / 4) * pitch;
				if (size > bytes - offset || count >= D3D11_REQ_MIP_LEVELS)
					throw s_failure{ "Invalid figure mip chain" };
				emit(count++, offset, pitch, size);
				offset += size;
				if (w == 1 && h == 1)
					break;
				w = (std::max)(w / 2, 1u);
				h = (std::max)(h / 2, 1u);
			}
			if (offset != bytes)
				throw s_failure{ "Invalid figure mip chain" };
			return count;
		}

		static_assert([] {
			std::array<UINT, D3D11_REQ_MIP_LEVELS> pitches{};
			const auto record = [&](UINT level, size_t, UINT pitch, UINT) { pitches[level] = pitch; };
			return compressed_levels(6144, 2048, DXGI_FORMAT_BC7_UNORM_SRGB, 16777264, record) == 13 &&
				pitches[0] == 24576 && pitches[10] == 32 && pitches[11] == 16 && pitches[12] == 16 &&
				compressed_levels(4096, 2048, DXGI_FORMAT_BC7_UNORM_SRGB, 11184848, record) == 13 &&
				compressed_levels(4, 4, DXGI_FORMAT_BC1_UNORM_SRGB, 24, record) == 3 && pitches[2] == 8;
		}());

		struct s_builder {
			s_figure_plan& m_model;
			figure_plan m_previous;
			std::stop_token m_cancel;
			size_t m_remaining_detail = 32 << 20;

			void check_cancel() const {
				if (m_cancel.stop_requested())
					throw s_failure{ "Cancelled figure preparation" };
			}

			payload acquire(UINT kind, UINT width, UINT height, const void* data, size_t size, uint64_t cost, bool detail = false) {
				const std::string_view bytes(static_cast<const char*>(data), size);
				const s_figure_plan::key key{ kind, width, height, bytes };
				if (const auto found = m_model.m_data.find(key); found != m_model.m_data.end())
					return found->second;
				// charge unique detail per plan, including resources reused from the last plan
				if (detail) {
					if (size > m_remaining_detail)
						return {};
					m_remaining_detail -= size;
				}
				payload item;
				if (m_previous) {
					if (const auto old = m_previous->m_data.find(key); old != m_previous->m_data.end())
						item = old->second;
				}
				if (!item)
					item = std::make_shared<const s_payload>(s_payload{ kind, width, height, std::string(bytes) });
				m_model.m_data.emplace(s_figure_plan::key{ kind, width, height, item->m_data }, item);
				m_model.m_bytes += cost;
				if (width && kind != srgb && kind != rgba)
					++m_model.m_compressed;
				return item;
			}

			payload texture_of(const s_image& image, DXGI_FORMAT format) {
				if (const auto& detail = image.m_detail; format == srgb && detail && valid_preview_detail(*detail)) {
					const auto compressed = block_format(detail->m_format, true);
					const auto& blocks = detail->m_blocks;
					if (auto item = acquire(compressed, detail->m_width, detail->m_height, blocks.data(), blocks.size(), blocks.size(), true))
						return item;
				}
				UINT w = image.m_width, h = image.m_height;
				if (!w || !h || w > 512 || h > 512 || image.m_pixels.size() != size_t{ w } * h)
					throw s_failure{ "Invalid saved texture" };
				if (const auto& bc = image.m_bc; bc && bc->m_width == w && bc->m_height == h && valid_bc_chain(*bc)) {
					const auto compressed = block_format(bc->m_format, format == srgb);
					if (compressed != DXGI_FORMAT_UNKNOWN)
						return acquire(compressed, w, h, bc->m_blocks.data(), bc->m_blocks.size(), bc->m_blocks.size());
				}
				uint64_t cost = 0;
				for (;;) {
					cost += uint64_t{ w } * h * 4;
					if (w == 1 && h == 1)
						break;
					w = (std::max)(w / 2, 1u);
					h = (std::max)(h / 2, 1u);
				}
				return acquire(format, image.m_width, image.m_height, image.m_pixels.data(), image.m_pixels.size() * 4, cost);
			}

			bool supported(std::span<const s_figure_shape* const> shapes) const {
				bool left = false, right = false;
				size_t remaining = 512 << 10, indices = 3 * (512 << 10), pieces = 4096;
				for (const auto* shape : shapes) {
					check_cancel();
					if (!shape || shape->m_positions.size() > remaining || shape->m_pieces.size() > pieces)
						return false;
					remaining -= shape->m_positions.size();
					pieces -= shape->m_pieces.size();
					const auto& arms = shape->m_arms;
					if (arms.empty())
						continue;
					if (arms.size() != shape->m_positions.size())
						return false;
					for (const auto& [x, y, weight, angle] : arms)
						if (!(std::abs(x) <= 1e6f && std::abs(y) <= 1e6f && weight >= 0 && weight <= 1 && std::abs(angle) <= 2 * std::numbers::pi) || (weight > 0 && x == 0))
							return false;
					for (const auto& piece : shape->m_pieces) {
						if (piece.m_indices.size() > indices)
							return false;
						indices -= piece.m_indices.size();
						if (left && right)
							continue;
						for (const auto index : piece.m_indices) {
							if (index >= arms.size())
								return false;
							if (arms[index][2] > 0)
								(arms[index][0] > 0 ? left : right) = true;
						}
					}
				}
				return left && right;
			}

			point include(s_geometry& geometry, const std::vector<point>& positions, const std::vector<uint32_t>& indices) const {
				s_bounds bounds;
				for (size_t i = 0; i < indices.size(); i += 3) {
					if (i % (3 * 4096) == 0)
						check_cancel();
					if (i % (3 * 64) == 0)
						geometry.m_regions.emplace_back();
					auto& region = geometry.m_regions.back();
					for (size_t j = i; j < i + 3; ++j) {
						if (indices[j] >= positions.size())
							throw s_failure{ "Invalid figure index" };
						region.m_bounds.include(positions[indices[j]]);
					}
					const auto& p = positions;
					region.m_coverage.add(p[indices[i]], p[indices[i + 1]], p[indices[i + 2]]);
					if ((i + 3) % (3 * 64) == 0 || i + 3 == indices.size()) {
						bounds.include(region.m_bounds.m_low);
						bounds.include(region.m_bounds.m_high);
						for (size_t axis = 0; axis < 3; ++axis)
							geometry.m_coverage.m_area[axis] += region.m_coverage.m_area[axis];
						geometry.m_coverage.m_border += region.m_coverage.m_border;
					}
				}
				geometry.m_bounds.include(bounds.m_low);
				geometry.m_bounds.include(bounds.m_high);
				return bounds.center();
			}

			using pose_positions = std::array<std::vector<point>, arm_angles.size() - 1>;

			payload vertices_of(const s_figure_shape& shape, pose_positions& posed) {
				check_cancel();
				const auto count = shape.m_positions.size();
				if (!count || (!shape.m_normals.empty() && shape.m_normals.size() != count) || (!shape.m_uvs.empty() && shape.m_uvs.size() != count))
					throw s_failure{ "Invalid figure channels" };
				const auto usable = [](float x) { return std::abs(x) <= 1e6f; };
				std::vector<s_vertex> vertices(count);
				const bool pose = m_model.m_can_pose && !shape.m_arms.empty();
				if (pose)
					for (auto& positions : posed)
						positions.reserve(count);
				for (size_t i = 0; i < count; ++i) {
					if (i % 4096 == 0)
						check_cancel();
					auto& vertex = vertices[i];
					vertex.m_position = shape.m_positions[i];
					if (!shape.m_normals.empty())
						vertex.m_normal = shape.m_normals[i];
					if (!shape.m_uvs.empty())
						vertex.m_uv = shape.m_uvs[i];
					if (!std::ranges::all_of(vertex.m_position, usable) || !std::ranges::all_of(vertex.m_normal, usable) || !std::ranges::all_of(vertex.m_uv, usable))
						throw s_failure{ "Invalid figure vertex" };
					if (pose) {
						vertex.m_arm = shape.m_arms[i];
						const auto [x, y, weight, rest] = vertex.m_arm;
						for (size_t j = 0; j < posed.size(); ++j) {
							auto p = vertex.m_position;
							if (weight > 0) {
								const float angle = (x > 0 ? 1.f : -1.f) * (arm_angles[j + 1] - rest);
								const float c = std::cos(angle), s = std::sin(angle), u = p[0] - x, v = p[1] - y;
								p[0] += weight * (x + (c * u - s * v) - p[0]);
								p[1] += weight * (y + (s * u + c * v) - p[1]);
							}
							posed[j].push_back(p);
						}
					}
				}
				const auto size = static_cast<UINT>(count * sizeof(s_vertex));
				return acquire(D3D11_BIND_VERTEX_BUFFER, 0, 0, vertices.data(), size, size);
			}

			void build(std::span<const s_figure_shape* const> shapes) {
				if (shapes.empty() || shapes.size() > 256)
					throw s_failure{ "Invalid saved shape count" };
				m_model.m_can_pose = supported(shapes);
				size_t remaining_pixels = 16 << 20; // saved limit of 8M pixels in each of the two sampling formats
				std::map<const s_image*, payload> colors, normals;
				const auto texture = [&](const s_image* image, DXGI_FORMAT format) -> payload {
					if (!image)
						return {};
					auto& cache = format == srgb ? colors : normals;
					auto& entry = cache[image];
					if (!entry) {
						if (cache.size() > 128 || image->m_pixels.size() > remaining_pixels)
							throw s_failure{ "Too many saved textures" };
						remaining_pixels -= image->m_pixels.size();
						entry = texture_of(*image, format);
					}
					return entry;
				};

				size_t remaining = 512 << 10;
				for (const auto* shape : shapes) {
					if (!shape || shape->m_positions.size() > remaining || shape->m_pieces.size() > 4096 - m_model.m_parts.size() || shape->m_pieces.empty())
						throw s_failure{ "Invalid saved shape" };
					remaining -= shape->m_positions.size();
					pose_positions posed;
					const auto vertices = vertices_of(*shape, posed);
					for (const auto& piece : shape->m_pieces) {
						check_cancel();
						const auto& indices = piece.m_indices;
						if (indices.empty() || indices.size() % 3 || indices.size() / 3 > (512 << 10) - m_model.m_triangles)
							throw s_failure{ "Invalid triangle count" };
						m_model.m_triangles += indices.size() / 3;
						const auto surface = piece.m_surface.value_or(s_surface{});
						if (surface.m_blend > blend::added || !(surface.m_cutoff >= 0 && surface.m_cutoff <= 1 && surface.m_opacity >= 0 &&
							surface.m_opacity <= 1 && surface.m_gain >= 0 && surface.m_gain <= 4))
							throw s_failure{ "Invalid saved material" };
						auto& part = m_model.m_parts.emplace_back();
						part.m_centers[0] = include(m_model.m_poses[0], shape->m_positions, indices);
						if (m_model.m_can_pose) {
							for (size_t pose = 1; pose < arm_angles.size(); ++pose) {
								const auto& positions = shape->m_arms.empty() ? shape->m_positions : posed[pose - 1];
								part.m_centers[pose] = include(m_model.m_poses[pose], positions, indices);
							}
						}
						part.m_blend = surface.m_blend;
						part.m_one_sided = surface.m_one_sided;
						part.m_vertices = vertices;
						part.m_count = static_cast<UINT>(indices.size());
						part.m_indices = acquire(D3D11_BIND_INDEX_BUFFER, 0, 0, indices.data(), part.m_count * 4, part.m_count * 4);
						if (!shape->m_uvs.empty()) {
							part.m_picture = texture(piece.m_picture, srgb);
							part.m_normal = texture(surface.m_normal, rgba);
						}
						const s_material_data material{ surface.m_cutoff, surface.m_opacity, surface.m_gain, static_cast<uint32_t>(surface.m_blend),
							piece.m_surface.has_value(), part.m_picture != nullptr, part.m_normal != nullptr, surface.m_unlit };
						part.m_material = acquire(D3D11_BIND_CONSTANT_BUFFER, 0, 0, &material, sizeof(material), sizeof(material));
					}
				}
				check_cancel();
			}
		};

		figure_plan build_plan(std::span<const s_figure_shape* const> shapes, figure_plan previous, std::stop_token cancel) {
			auto plan = std::make_shared<s_figure_plan>();
			s_builder{ *plan, std::move(previous), cancel }.build(shapes);
			return plan;
		}
	}

	struct c_figure_gpu::s_state {
		ComPtr<ID3D11Device> m_device;
		ComPtr<ID3D11DeviceContext> m_immediate, m_commands;
		texture_view m_empty;
		ComPtr<ID3D11VertexShader> m_vs, m_resolve_vs;
		ComPtr<ID3D11PixelShader> m_ps, m_cutout, m_resolve_ps;
		ComPtr<ID3D11InputLayout> m_layout;
		ComPtr<ID3D11RasterizerState> m_both, m_front;
		ComPtr<ID3D11DepthStencilState> m_read_only;
		ComPtr<ID3D11BlendState> m_sheer, m_multiplied, m_added;
		ComPtr<ID3D11SamplerState> m_sampler;
		ComPtr<ID3D11Buffer> m_camera;
		s_targets m_targets;
		s_model m_model;
		bool m_ready = false;

		void resize(uint32_t side) {
			if (!side || side > 4096)
				throw s_failure{ "Invalid figure size" };
			if (side == m_targets.m_side)
				return;
			s_targets next;
			next.m_side = side;
			D3D11_TEXTURE2D_DESC target{};
			target.Width = target.Height = side;
			target.ArraySize = target.MipLevels = 1;
			target.Format = srgb;
			target.SampleDesc.Count = samples;
			target.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			ComPtr<ID3D11Texture2D> texture;
			check(m_device->CreateTexture2D(&target, nullptr, &texture), "Cannot create 4x sRGB target");
			check(m_device->CreateRenderTargetView(texture.Get(), nullptr, &next.m_scene), "Cannot render into scene");
			check(m_device->CreateShaderResourceView(texture.Get(), nullptr, &next.m_samples), "Cannot sample scene");
			target.Format = rgba;
			target.SampleDesc.Count = 1;
			check(m_device->CreateTexture2D(&target, nullptr, texture.ReleaseAndGetAddressOf()), "Cannot create UI texture");
			check(m_device->CreateRenderTargetView(texture.Get(), nullptr, &next.m_output), "Cannot resolve into UI texture");
			check(m_device->CreateShaderResourceView(texture.Get(), nullptr, &next.m_view), "Cannot sample UI texture");
			target.Format = DXGI_FORMAT_D32_FLOAT;
			target.SampleDesc.Count = samples;
			target.BindFlags = D3D11_BIND_DEPTH_STENCIL;
			check(m_device->CreateTexture2D(&target, nullptr, texture.ReleaseAndGetAddressOf()), "Cannot create 4x depth buffer");
			check(m_device->CreateDepthStencilView(texture.Get(), nullptr, &next.m_depth), "Cannot bind depth buffer");

			check(m_device->GetDeviceRemovedReason(), "Device lost resizing figure");
			m_targets = std::move(next);
			m_ready = false;
		}

		void initialize(ID3D11Device* device, uint32_t side) {
			if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
				throw s_failure{ "Invalid D3D11 device" };
			m_device = device;
			device->GetImmediateContext(&m_immediate);
			check(device->CreateDeferredContext(0, &m_commands), "Cannot isolate figure drawing");

			resize(side);

			ComPtr<ID3D11Texture2D> texture;
			D3D11_TEXTURE2D_DESC target{};
			target.ArraySize = target.MipLevels = 1;
			// keep both sample slots bound even for parts without pictures or normals
			target.Width = target.Height = target.SampleDesc.Count = 1;
			target.Format = rgba;
			target.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			target.Usage = D3D11_USAGE_IMMUTABLE;
			constexpr uint32_t pixel = 0;
			const D3D11_SUBRESOURCE_DATA data{ &pixel, sizeof(pixel), 0 };
			check(device->CreateTexture2D(&target, &data, texture.ReleaseAndGetAddressOf()), "Cannot create empty texture");
			check(device->CreateShaderResourceView(texture.Get(), nullptr, &m_empty), "Cannot sample empty texture");

			check(device->CreateVertexShader(figure_vs, sizeof(figure_vs), nullptr, &m_vs), "Cannot create figure VS");
			check(device->CreatePixelShader(figure_ps, sizeof(figure_ps), nullptr, &m_ps), "Cannot create figure PS");
			check(device->CreatePixelShader(cutout_ps, sizeof(cutout_ps), nullptr, &m_cutout), "Cannot create cutout PS");
			check(device->CreateVertexShader(resolve_vs, sizeof(resolve_vs), nullptr, &m_resolve_vs), "Cannot create resolve VS");
			check(device->CreatePixelShader(resolve_ps, sizeof(resolve_ps), nullptr, &m_resolve_ps), "Cannot create resolve PS");
			const D3D11_INPUT_ELEMENT_DESC layout[]{
				{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 }
			};
			check(device->CreateInputLayout(layout, 4, figure_vs, sizeof(figure_vs), &m_layout), "Cannot create figure layout");
			m_camera = buffer(device, D3D11_BIND_CONSTANT_BUFFER, sizeof(s_camera), nullptr);

			D3D11_RASTERIZER_DESC raster{};
			raster.FillMode = D3D11_FILL_SOLID;
			raster.FrontCounterClockwise = raster.DepthClipEnable = raster.MultisampleEnable = TRUE;
			raster.CullMode = D3D11_CULL_NONE;
			check(device->CreateRasterizerState(&raster, &m_both), "Cannot draw two-sided surfaces");
			raster.CullMode = D3D11_CULL_BACK;
			check(device->CreateRasterizerState(&raster, &m_front), "Cannot cull back faces");
			D3D11_DEPTH_STENCIL_DESC depth{};
			depth.DepthEnable = TRUE;
			depth.DepthFunc = D3D11_COMPARISON_LESS;
			depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
			check(device->CreateDepthStencilState(&depth, &m_read_only), "Cannot read depth for transparency");
			m_sheer = blending(device, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, false);
			m_multiplied = blending(device, D3D11_BLEND_ZERO, D3D11_BLEND_SRC_COLOR, true);
			m_added = blending(device, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_ONE, true);

			D3D11_SAMPLER_DESC sampler{};
			sampler.Filter = D3D11_FILTER_ANISOTROPIC;
			sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			sampler.MaxAnisotropy = 16;
			sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
			sampler.MaxLOD = D3D11_FLOAT32_MAX;
			check(device->CreateSamplerState(&sampler, &m_sampler), "Cannot create figure sampler");
		}

		texture_view texture_of(const s_payload& image) const {
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = image.m_width;
			desc.Height = image.m_height;
			desc.Format = static_cast<DXGI_FORMAT>(image.m_kind);
			desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const bool compressed = desc.Format != srgb && desc.Format != rgba;
			std::array<D3D11_SUBRESOURCE_DATA, D3D11_REQ_MIP_LEVELS> levels{};
			if (compressed) {
				desc.Usage = D3D11_USAGE_IMMUTABLE;
				desc.MipLevels = compressed_levels(desc.Width, desc.Height, desc.Format, image.m_data.size(),
					[&](UINT level, size_t offset, UINT pitch, UINT size) {
						levels[level] = { image.m_data.data() + offset, pitch, size };
					});
			} else {
				desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
				desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
			}
			ComPtr<ID3D11Texture2D> texture;
			texture_view view;
			check(m_device->CreateTexture2D(&desc, compressed ? levels.data() : nullptr, &texture), "Cannot create figure texture");
			check(m_device->CreateShaderResourceView(texture.Get(), nullptr, &view), "Cannot sample figure texture");
			if (!compressed) {
				m_immediate->UpdateSubresource(texture.Get(), 0, nullptr, image.m_data.data(), desc.Width * 4, 0);
				if (desc.Width > 1 || desc.Height > 1)
					m_immediate->GenerateMips(view.Get());
			}
			return view;
		}

		void upload(figure_plan plan) {
			if (!plan)
				throw s_failure{ "No prepared figure" };
			s_model next;
			next.m_plan = std::move(plan);
			auto& stats = next.m_upload;
			stats.m_serial = m_model.m_upload.m_serial + 1;
			stats.m_compressed = next.m_plan->m_compressed;
			const auto immutable = [&](const payload& data, s_figure_upload::s_count& count) {
				return next.m_buffers.acquire(m_model.m_buffers, data, count, stats.m_uploaded_bytes, [&](const s_payload& item) {
					return buffer(m_device.Get(), item.m_kind, static_cast<UINT>(item.m_data.size()), item.m_data.data());
				});
			};
			const auto texture = [&](const payload& image) {
				return next.m_textures.acquire(m_model.m_textures, image, stats.m_textures, stats.m_uploaded_bytes,
					[&](const s_payload& item) { return texture_of(item); });
			};
			next.m_parts.reserve(next.m_plan->m_parts.size());
			for (const auto& source : next.m_plan->m_parts) {
				if (source.m_blend == blend::sheer)
					next.m_sheer.push_back(next.m_parts.size());
				auto& part = next.m_parts.emplace_back();
				static_cast<s_part_info&>(part) = source;
				part.m_vertices = immutable(source.m_vertices, stats.m_vertices);
				part.m_indices = immutable(source.m_indices, stats.m_indices);
				part.m_material = immutable(source.m_material, stats.m_materials);
				part.m_picture = texture(source.m_picture);
				part.m_normal = texture(source.m_normal);
			}
			check(m_device->GetDeviceRemovedReason(), "Device lost during figure upload");
			m_model = std::move(next);
		}

		void draw_part(const s_part& part) const {
			constexpr UINT stride = sizeof(s_vertex), offset = 0;
			m_commands->IASetVertexBuffers(0, 1, part.m_vertices.GetAddressOf(), &stride, &offset);
			m_commands->IASetIndexBuffer(part.m_indices.Get(), DXGI_FORMAT_R32_UINT, 0);
			m_commands->RSSetState(part.m_one_sided ? m_front.Get() : m_both.Get());
			m_commands->PSSetShader(part.m_blend == blend::cutout ? m_cutout.Get() : m_ps.Get(), nullptr, 0);
			m_commands->PSSetConstantBuffers(0, 1, part.m_material.GetAddressOf());
			ID3D11ShaderResourceView* const views[]{ part.m_picture ? part.m_picture.Get() : m_empty.Get(), part.m_normal ? part.m_normal.Get() : m_empty.Get() };
			m_commands->PSSetShaderResources(0, 2, views);
			m_commands->DrawIndexed(part.m_count, 0, 0);
		}

		void draw(float yaw, float pitch, float zoom, float pan_x, float pan_y, int requested_pose) {
			if (m_model.m_parts.empty() || !m_commands)
				throw s_failure{ "No figure ready to draw" };
			const auto& plan = *m_model.m_plan;
			const auto requested = static_cast<size_t>(requested_pose);
			const size_t pose = plan.m_can_pose && requested < arm_angles.size() ? requested : 0;
			const auto& geometry = plan.m_poses[pose];
			const auto camera = geometry.m_bounds.camera(yaw, pitch, zoom, pan_x, pan_y, arm_angles[pose]);
			if (!geometry.fits(camera, m_targets.m_side, plan.m_triangles))
				throw s_failure{ "Figure outside drawing limits" };
			std::ranges::sort(m_model.m_sheer, [&](size_t a, size_t b) {
				const float left = camera.depth(m_model.m_parts[a].m_centers[pose]), right = camera.depth(m_model.m_parts[b].m_centers[pose]);
				return left == right ? a < b : left < right;
			});

			auto* const ctx = m_commands.Get();
			const float side = static_cast<float>(m_targets.m_side);
			const D3D11_VIEWPORT viewport{ 0, 0, side, side, 0, 1 };
			constexpr float clear[4]{};
			ctx->RSSetViewports(1, &viewport);
			ctx->OMSetRenderTargets(1, m_targets.m_scene.GetAddressOf(), m_targets.m_depth.Get());
			ctx->ClearRenderTargetView(m_targets.m_scene.Get(), clear);
			ctx->ClearDepthStencilView(m_targets.m_depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->IASetInputLayout(m_layout.Get());
			ctx->VSSetShader(m_vs.Get(), nullptr, 0);
			ctx->UpdateSubresource(m_camera.Get(), 0, nullptr, &camera, 0, 0);
			ctx->VSSetConstantBuffers(0, 1, m_camera.GetAddressOf());
			ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
			for (const auto& part : m_model.m_parts)
				if (part.m_blend == blend::closed || part.m_blend == blend::cutout)
					draw_part(part);

			ctx->OMSetDepthStencilState(m_read_only.Get(), 0);
			ctx->OMSetBlendState(m_sheer.Get(), nullptr, UINT_MAX);
			for (const auto index : m_model.m_sheer)
				draw_part(m_model.m_parts[index]);
			for (const auto& part : m_model.m_parts) {
				if (!part.m_picture || (part.m_blend != blend::multiplied && part.m_blend != blend::added))
					continue;
				ctx->OMSetBlendState(part.m_blend == blend::multiplied ? m_multiplied.Get() : m_added.Get(), nullptr, UINT_MAX);
				draw_part(part);
			}

			ctx->OMSetRenderTargets(1, m_targets.m_output.GetAddressOf(), nullptr);
			ctx->OMSetBlendState(nullptr, nullptr, UINT_MAX);
			ctx->RSSetState(m_both.Get());
			ctx->IASetInputLayout(nullptr);
			ctx->VSSetShader(m_resolve_vs.Get(), nullptr, 0);
			ctx->PSSetShader(m_resolve_ps.Get(), nullptr, 0);
			ctx->PSSetConstantBuffers(1, 1, m_camera.GetAddressOf());
			ctx->PSSetShaderResources(2, 1, m_targets.m_samples.GetAddressOf());
			ctx->Draw(3, 0);
			ctx->OMSetRenderTargets(0, nullptr, nullptr);
			ID3D11ShaderResourceView* const empty[3]{};
			ctx->PSSetShaderResources(0, 3, empty);

			ComPtr<ID3D11CommandList> list;
			const HRESULT result = ctx->FinishCommandList(FALSE, &list);
			if (FAILED(result)) {
				m_commands.Reset();
				throw s_failure{ "Cannot finish figure commands", result };
			}
			m_immediate->ExecuteCommandList(list.Get(), TRUE);
			check(m_device->GetDeviceRemovedReason(), "Device lost drawing figure");
		}
	};

	c_figure_gpu::c_figure_gpu() = default;
	c_figure_gpu::~c_figure_gpu() = default;

	void c_figure_gpu::reset() {
		m_previous.store({});
		m_state.reset();
		m_error.clear();
	}

	bool c_figure_gpu::initialize(ID3D11Device* device, uint32_t side) {
		reset();
		return attempt(m_error, [&] {
			auto state = std::make_unique<s_state>();
			state->initialize(device, side);
			m_state = std::move(state);
		});
	}

	bool c_figure_gpu::resize(uint32_t side) {
		if (!m_state || !m_state->m_commands) {
			m_error = "Figure renderer needs initialization";
			return false;
		}
		return attempt(m_error, [&] { m_state->resize(side); });
	}

	figure_plan c_figure_gpu::prepare(std::span<const s_figure_shape* const> shapes, std::stop_token cancel) const {
		try {
			return build_plan(shapes, m_previous.load(), cancel);
		} catch (const s_failure&) {
			return {};
		} catch (const std::bad_alloc&) {
			return {};
		}
	}

	bool c_figure_gpu::can_pose(const figure_plan& plan) {
		return plan && plan->m_can_pose;
	}

	bool c_figure_gpu::upload_prepared(figure_plan plan) {
		if (!m_state || !m_state->m_commands) {
			m_error = "Figure renderer needs initialization";
			return false;
		}
		m_state->m_ready = false;
		if (!attempt(m_error, [&] { m_state->upload(std::move(plan)); })) {
			m_previous.store({});
			m_state->m_model = {};
			return false;
		}
		m_previous.store(m_state->m_model.m_plan);
		return true;
	}

	bool c_figure_gpu::upload(std::span<const s_figure_shape* const> shapes) {
		if (!m_state || !m_state->m_commands)
			return upload_prepared({});
		figure_plan plan;
		if (!attempt(m_error, [&] { plan = build_plan(shapes, m_previous.load(), {}); })) {
			m_state->m_ready = false;
			m_previous.store({});
			m_state->m_model = {};
			return false;
		}
		return upload_prepared(std::move(plan));
	}

	s_figure_upload c_figure_gpu::last_upload() const {
		return m_state ? m_state->m_model.m_upload : s_figure_upload{};
	}

	bool c_figure_gpu::draw(float yaw, float pitch, float zoom, float pan_x, float pan_y, int requested_pose) {
		if (!m_state) {
			m_error = "Figure renderer needs initialization";
			return false;
		}
		m_state->m_ready = attempt(m_error, [&] { m_state->draw(yaw, pitch, zoom, pan_x, pan_y, requested_pose); });
		return m_state->m_ready;
	}

	ID3D11ShaderResourceView* c_figure_gpu::view() const {
		return m_state && m_state->m_ready ? m_state->m_targets.m_view.Get() : nullptr;
	}

	uint64_t c_figure_gpu::bytes() const {
		if (!m_state)
			return 0;
		const uint64_t pixels = uint64_t{ m_state->m_targets.m_side } * m_state->m_targets.m_side;
		return pixels * (samples * 8 + 4) + sizeof(s_camera) + sizeof(uint32_t) + (m_state->m_model.m_plan ? m_state->m_model.m_plan->m_bytes : 0);
	}

	std::string c_figure_gpu::error() const {
		return m_error;
	}
}
