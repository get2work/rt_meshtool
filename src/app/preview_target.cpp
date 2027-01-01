// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/preview_target.h"

#include <flashgui_dx11.h>
#include <algorithm>

#include "core/build/saved_preview.h"

void c_dx11_preview_target::unload() {
	if (m_image) {
		m_renderer.unload_image(m_image);
		m_image = {};
	}
}

void c_dx11_preview_target::reset() {
	unload();
	m_figure.reset();
	m_side = 0;
}

std::shared_ptr<const c_preview_target::s_prepared> c_dx11_preview_target::prepare(const rt_meshtool::s_saved_figure& figure, std::stop_token cancel) {
	auto upload = std::make_shared<s_upload>();
	upload->m_plan = m_figure.prepare(figure.m_drawn, cancel);
	upload->m_can_pose = rt_meshtool::c_figure_gpu::can_pose(upload->m_plan);
	return upload;
}

fgui::image_handle c_dx11_preview_target::draw_prepared(const rt_meshtool::s_saved_figure&, const s_prepared* prepared, const s_preview_camera& camera) {
	const auto* upload = dynamic_cast<const s_upload*>(prepared);
	if (!upload || !upload->m_plan)
		return {};
	return render(upload->m_plan, camera);
}

fgui::image_handle c_dx11_preview_target::draw(const rt_meshtool::s_saved_figure* replacement, const s_preview_camera& camera) {
	if (replacement)
		return draw_prepared(*replacement, prepare(*replacement, {}).get(), camera);
	return render({}, camera);
}

fgui::image_handle c_dx11_preview_target::render(const rt_meshtool::figure_plan& plan, const s_preview_camera& camera) {
	// bound overlap of the old and new 4x color/depth surfaces during resize
	const auto side = (std::min)(camera.m_side, rt_meshtool::preview_side_limit);
	if (!m_side) {
		auto* const device = fgui::dx11_device(m_renderer);
		if (!device || !plan || !m_figure.initialize(device, side))
			return {};
	} else if (m_side != side) {
		unload();
		if (!m_figure.resize(side))
			return {};
	}
	m_side = side;
	if (plan && !m_figure.upload_prepared(plan))
		return {};
	if (!m_figure.draw(camera.m_yaw, camera.m_pitch, camera.m_zoom, camera.m_pan_x, camera.m_pan_y, camera.m_pose))
		return {};
	if (!m_image)
		m_image = fgui::import_dx11_image(m_renderer, m_figure.view());
	return m_image;
}
