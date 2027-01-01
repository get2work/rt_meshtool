// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "app/preview_pictures.h"
#include "gpu/figure_gpu.h"

class c_dx11_preview_target final : public c_preview_target {
public:
	explicit c_dx11_preview_target(fgui::c_renderer& renderer) : m_renderer(renderer) {}
	~c_dx11_preview_target() override { reset(); }
	void reset() override;
	std::shared_ptr<const s_prepared> prepare(const rt_meshtool::s_saved_figure& figure, std::stop_token cancel) override;
	fgui::image_handle draw_prepared(const rt_meshtool::s_saved_figure& replacement, const s_prepared* prepared, const s_preview_camera& camera) override;
	fgui::image_handle draw(const rt_meshtool::s_saved_figure* replacement, const s_preview_camera& camera) override;

private:
	struct s_upload final : s_prepared {
		rt_meshtool::figure_plan m_plan;
	};
	void unload();
	fgui::image_handle render(const rt_meshtool::figure_plan& plan, const s_preview_camera& camera);

	fgui::c_renderer& m_renderer;
	rt_meshtool::c_figure_gpu m_figure;
	fgui::image_handle m_image{};
	uint32_t m_side = 0;
};
