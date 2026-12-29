// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/card_pictures.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "system/files.h"

using Microsoft::WRL::ComPtr;

static constexpr size_t most_images = 100; // of the 254 places that images and fonts share
static constexpr size_t largest_file = 16 * 1024 * 1024;
static constexpr UINT largest_side = 4096;

c_card_pictures::~c_card_pictures() {
	for (const auto& [key, image] : m_images)
		if (image)
			m_renderer.unload_image(image);
	if (m_large)
		m_renderer.unload_image(m_large);
}

void c_card_pictures::retry_failed() {
	std::erase_if(m_images, [](const auto& entry) { return !entry.second; });
	if (!m_large) {
		m_file.clear();
		m_content.clear();
	}
}

fgui::image_handle c_card_pictures::large(const std::filesystem::path& file, const std::string& content) {
	if (file != m_file || content != m_content) {
		if (m_large)
			m_renderer.unload_image(m_large);
		m_large = {};
		m_file = file;
		m_content = content;
		if (!content.empty())
			m_large = load(file, 0);
	}
	return m_large;
}

fgui::image_handle c_card_pictures::get(const std::filesystem::path& file, const std::string& content, float side) {
	const auto pixels = static_cast<uint32_t>(std::lround(side * m_renderer.dpi_scale()));
	const auto key = rt_meshtool::to_text(file) + ' ' + content + ' ' + std::to_string(pixels);
	const auto known = m_images.find(key);
	if (known != m_images.end())
		return known->second;
	if (m_images.size() >= most_images)
		return {};
	return m_images[key] = load(file, pixels); // also a failure, or it would be read again in every frame
}

fgui::image_handle c_card_pictures::load(const std::filesystem::path& file, uint32_t pixels) {
	auto content = rt_meshtool::read_file(file, largest_file);
	if (!content || content->empty())
		return {};
	if (!m_factory && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_factory))))
		return {};

	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapDecoder> decoder;
	ComPtr<IWICBitmapFrameDecode> frame;
	ComPtr<IWICBitmapScaler> scaled;
	ComPtr<IWICFormatConverter> converted;
	UINT width = 0, height = 0;
	if (FAILED(m_factory->CreateStream(&stream)) ||
		FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(content->data()), static_cast<DWORD>(content->size()))) ||
		FAILED(m_factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
		FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height || width > largest_side || height > largest_side)
		return {};
	if (!pixels)
		pixels = (std::min)(width, 1024u);
	if (FAILED(m_factory->CreateBitmapScaler(&scaled)) || FAILED(scaled->Initialize(frame.Get(), pixels, pixels, WICBitmapInterpolationModeFant)) ||
		FAILED(m_factory->CreateFormatConverter(&converted)) ||
		FAILED(converted->Initialize(scaled.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0., WICBitmapPaletteTypeCustom)))
		return {};

	std::vector<uint8_t> image(static_cast<size_t>(pixels) * pixels * 4);
	if (FAILED(converted->CopyPixels(nullptr, pixels * 4, static_cast<UINT>(image.size()), image.data())))
		return {};
	return m_renderer.load_image(image.data(), pixels, pixels);
}
