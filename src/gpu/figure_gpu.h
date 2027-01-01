// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

namespace rt_meshtool {
	inline constexpr uint32_t preview_side_limit = 2160;

	struct s_figure_shape;
	struct s_figure_plan;
	using figure_plan = std::shared_ptr<const s_figure_plan>;

	struct s_figure_upload {
		struct s_count {
			uint32_t m_created = 0, m_reused = 0;
		};
		s_count m_vertices, m_indices, m_materials, m_textures;
		uint32_t m_compressed = 0;
		uint64_t m_uploaded_bytes = 0, m_serial = 0;
	};

	// on the window thread, outside a UI frame. unload the UI image before reinitializing or destroying its owner
	class c_figure_gpu {
	public:
		c_figure_gpu();
		~c_figure_gpu();
		void reset();

		/*
		* @param device - the window's D3D11 device. retained until reinitialization or destruction.
		* @param side - width and height in pixels, 1 to 4096.
		*/
		bool initialize(ID3D11Device* device, uint32_t side);

		/* @brief Only replaces targets on a size change. Unload the old UI image and import the new view after drawing. */
		bool resize(uint32_t side);

		/* @brief CPU only, safe on a worker during drawing or reset. Borrows inputs for this call. Null on failure or cancellation. */
		figure_plan prepare(std::span<const s_figure_shape* const> shapes, std::stop_token cancel) const;
		static bool can_pose(const figure_plan& plan);

		/* @brief Replaces the model, retaining only matching immutable resources. Pass a plan prepared on this renderer for reuse. */
		bool upload_prepared(figure_plan plan);
		s_figure_upload last_upload() const; // unique resources, not draw calls

		/* @brief Synchronous prepare and upload for callers without a worker. */
		bool upload(std::span<const s_figure_shape* const> shapes);

		/*
		* @param pose - 0: original, 1: relaxed arms, 2: arms out. Defaults to original without weights for both arms.
		* @brief Yaw and pitch in degrees as in draw_shapes. Zoom about the center, then pan in view fractions (+right, +down).
		*/
		bool draw(float yaw, float pitch, float zoom = 1.f, float pan_x = 0.f, float pan_y = 0.f, int pose = 0);

		/* @return Borrowed premultiplied sRGB bytes in an RGBA8 UNORM view for import_dx11_image, null until a successful draw of the current model and size. Failed resize leaves the previous targets intact. */
		ID3D11ShaderResourceView* view() const;
		uint64_t bytes() const; // buffer and texture payload, including samples and mips, without driver overhead
		std::string error() const;

	private:
		struct s_state;
		std::unique_ptr<s_state> m_state;
		std::atomic<figure_plan> m_previous;
		std::string m_error;
	};
}
