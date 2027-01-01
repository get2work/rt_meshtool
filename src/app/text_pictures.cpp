// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/text_pictures.h"

#include <dwrite_2.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "system/files.h"

using Microsoft::WRL::ComPtr;

static constexpr size_t most_pictures = 80; // images and fonts have 254 places together
static constexpr int margin = 3;            // pixels, a letter can reach over its box

// chinese and japanese share signs that look different. without a hint windows takes some from a font of each
static const wchar_t* locale_for(std::wstring_view text) {
	return std::any_of(text.begin(), text.end(), [](wchar_t c) { return c >= 0x3040 && c < 0x3100; }) ? L"ja-jp" : L"zh-cn";
}

// their fonts have no semibold, windows takes the bold one, and its strokes run together at this size
static DWRITE_FONT_WEIGHT weight_for(std::wstring_view text, uint16_t wanted) {
	const bool dense = std::any_of(text.begin(), text.end(), [](wchar_t c) { return c >= 0x2e80 && c < 0xd800; });
	return static_cast<DWRITE_FONT_WEIGHT>(dense ? (std::min)(wanted, uint16_t(400)) : wanted);
}

bool is_plain(std::string_view text) {
	for (size_t i = 0; i < text.size(); ++i) {
		const auto lead = static_cast<unsigned char>(text[i]);
		if (lead < 0x80)
			continue;
		if (lead != 0xc2 && lead != 0xc3)
			return false;
		++i;
	}
	return true;
}

namespace {
	// one byte per pixel, how much of it is covered
	struct s_coverage {
		int m_width = 0, m_height = 0;
		std::vector<uint8_t> m_pixels;
	};

	// gets the letters of a layout, each run with the font that windows found for it
	class c_glyph_painter : public IDWriteTextRenderer {
	public:
		c_glyph_painter(IDWriteFactory2* factory, s_coverage& target) : m_factory(factory), m_target(target) {}

		HRESULT __stdcall DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
			// as in FlashGUI's fonts, so that both look alike side by side
			ComPtr<IDWriteGlyphRunAnalysis> analysis;
			HRESULT result = m_factory->CreateGlyphRunAnalysis(run, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
				DWRITE_GRID_FIT_MODE_ENABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, x, y, &analysis);
			RECT bounds{};
			if (SUCCEEDED(result))
				result = analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &bounds);
			if (FAILED(result) || bounds.right <= bounds.left || bounds.bottom <= bounds.top)
				return result;

			const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
			std::vector<uint8_t> letters(static_cast<size_t>(width) * height);
			result = analysis->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &bounds, letters.data(), static_cast<UINT32>(letters.size()));
			if (FAILED(result))
				return result;
			for (int row = (std::max)(0, -static_cast<int>(bounds.top)); row < height && bounds.top + row < m_target.m_height; ++row)
				for (int column = (std::max)(0, -static_cast<int>(bounds.left)); column < width && bounds.left + column < m_target.m_width; ++column) {
					auto& pixel = m_target.m_pixels[static_cast<size_t>(bounds.top + row) * m_target.m_width + bounds.left + column];
					pixel = (std::max)(pixel, letters[static_cast<size_t>(row) * width + column]);
				}
			return S_OK;
		}

		HRESULT __stdcall DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
		HRESULT __stdcall DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
		HRESULT __stdcall DrawInlineObject(void* context, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL sideways, BOOL right_to_left, IUnknown* effect) override {
			return object->Draw(context, this, x, y, sideways, right_to_left, effect); // the dots at the end of a cut text
		}
		HRESULT __stdcall IsPixelSnappingDisabled(void*, BOOL* disabled) override { *disabled = FALSE; return S_OK; }
		HRESULT __stdcall GetCurrentTransform(void*, DWRITE_MATRIX* transform) override { *transform = { 1.f, 0.f, 0.f, 1.f, 0.f, 0.f }; return S_OK; }
		HRESULT __stdcall GetPixelsPerDip(void*, FLOAT* pixels) override { *pixels = 1.f; return S_OK; }

		// lives on the stack for one call
		HRESULT __stdcall QueryInterface(REFIID id, void** object) override {
			const bool known = id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IDWriteTextRenderer);
			*object = known ? this : nullptr;
			return known ? S_OK : E_NOINTERFACE;
		}
		ULONG __stdcall AddRef() override { return 1; }
		ULONG __stdcall Release() override { return 1; }

	private:
		IDWriteFactory2* m_factory;
		s_coverage& m_target;
	};
}

c_text_pictures::c_text_pictures(fgui::c_renderer& renderer) : m_renderer(renderer) {
	ComPtr<IDWriteFactory2> factory;
	if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2), &factory)))
		m_factory = factory;
}

c_text_pictures::~c_text_pictures() {
	for (const auto& [key, entry] : m_entries)
		m_renderer.unload_image(entry.m_picture.m_image);
}

void c_text_pictures::drop_old() {
	// all that the last frame did not need
	for (auto entry = m_entries.begin(); entry != m_entries.end();) {
		if (m_frame - entry->second.m_frame < 2) {
			++entry;
			continue;
		}
		m_renderer.unload_image(entry->second.m_picture.m_image);
		entry = m_entries.erase(entry);
	}
}

const s_text_picture& c_text_pictures::get(std::string_view text, const fgui::s_text_desc& desc, float room, bool wrap) {
	return get_lines(text, desc, room, wrap ? 0 : 1);
}

const s_text_picture& c_text_pictures::get_lines(std::string_view text, const fgui::s_text_desc& desc, float room, int max_lines) {
	const float scale = m_renderer.dpi_scale();
	const int size = static_cast<int>(std::floor(static_cast<double>(desc.m_size) * scale + 0.5));
	const int width = (std::max)(static_cast<int>(std::floor(static_cast<double>(room) * scale)), 1);
	// Equal pixel sizes can have different logical extents after a monitor and UI size change.
	std::string key(text);
	(key += '\n') += std::to_string(scale);
	for (const int part : { size, static_cast<int>(desc.m_weight), width, max_lines })
		(key += '\n') += std::to_string(part);

	const auto known = m_entries.find(key);
	if (known != m_entries.end()) {
		known->second.m_frame = m_frame;
		return known->second.m_picture;
	}
	if (m_entries.size() >= most_pictures)
		drop_old();
	auto& entry = m_entries[key];
	entry.m_frame = m_frame;
	entry.m_picture = draw(rt_meshtool::from_utf8(text), desc, static_cast<float>(size), static_cast<float>(width), max_lines);
	return entry.m_picture;
}

s_text_picture c_text_pictures::draw(std::wstring_view text, const fgui::s_text_desc& desc, float size, float width, int max_lines) {
	const float scale = m_renderer.dpi_scale();
	fgui::s_text_metrics line;
	ComPtr<IDWriteFactory2> factory;
	ComPtr<IDWriteTextFormat> format;
	ComPtr<IDWriteTextLayout> layout;
	if (!m_factory || FAILED(m_factory.As(&factory)) || !m_renderer.get_text_metrics(desc, line) ||
		FAILED(factory->CreateTextFormat(desc.m_family, nullptr, weight_for(text, desc.m_weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, locale_for(text), &format)))
		return {};

	// every line as high as FlashGUI's, whatever font the letters come from
	const float pitch = std::round(line.m_line_height * scale);
	format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, pitch, std::round(line.m_ascent * scale));
	format->SetWordWrapping(max_lines == 1 ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
	if (FAILED(factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), width, 16384.f, &layout)))
		return {};

	DWRITE_TEXT_METRICS metrics{};
	if (FAILED(layout->GetMetrics(&metrics)))
		return {};
	s_text_picture picture;
	const float limit = pitch * static_cast<float>(max_lines);
	if (max_lines > 0 && (metrics.height > limit || metrics.widthIncludingTrailingWhitespace > width)) {
		ComPtr<IDWriteInlineObject> dots;
		const DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
		if (SUCCEEDED(factory->CreateEllipsisTrimmingSign(format.Get(), &dots)))
			layout->SetTrimming(&trimming, dots.Get());
		if (FAILED(layout->SetMaxHeight(limit)) || FAILED(layout->GetMetrics(&metrics)))
			return {};
		metrics.height = (std::min)(metrics.height, limit);
		picture.m_cut = true;
	}

	s_coverage coverage;
	coverage.m_width = static_cast<int>(std::ceil((std::min)(metrics.width, width))) + 2 * margin;
	coverage.m_height = static_cast<int>(std::ceil(metrics.height)) + 2 * margin;
	coverage.m_pixels.resize(static_cast<size_t>(coverage.m_width) * coverage.m_height);
	c_glyph_painter painter(factory.Get(), coverage);
	if (FAILED(layout->Draw(nullptr, &painter, static_cast<float>(margin), static_cast<float>(margin))))
		return {};

	std::vector<uint8_t> image(coverage.m_pixels.size() * 4, 255);
	for (size_t i = 0; i < coverage.m_pixels.size(); ++i)
		image[i * 4 + 3] = coverage.m_pixels[i];
	picture.m_image = m_renderer.load_image(image.data(), static_cast<uint32_t>(coverage.m_width), static_cast<uint32_t>(coverage.m_height));
	picture.m_size = { static_cast<float>(coverage.m_width) / scale, static_cast<float>(coverage.m_height) / scale };
	picture.m_left = static_cast<float>(margin) / scale;
	picture.m_width = static_cast<float>(coverage.m_width - 2 * margin) / scale;
	picture.m_height = metrics.height / scale;
	return picture;
}
