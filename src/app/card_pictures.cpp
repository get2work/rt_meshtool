// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/card_pictures.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "system/files.h"

using Microsoft::WRL::ComPtr;

static constexpr size_t most_images = 48; // beside two preview stores, text, fonts and one full view
static constexpr size_t batch_size = 3;
static constexpr size_t largest_file = 16 * 1024 * 1024;
static constexpr UINT largest_side = 4096;

c_card_pictures::c_card_pictures(fgui::c_renderer& renderer) : m_renderer(renderer) {
	m_images.reserve(most_images);
	m_jobs.reserve(most_images + 1);
	m_asked.reserve(most_images + 1);
	m_ready.reserve(batch_size);
	m_done.reserve(batch_size);
}

c_card_pictures::~c_card_pictures() {
	if (m_thread.joinable()) {
		m_thread.request_stop();
		{
			const std::lock_guard guard(m_lock);
			m_cancel = true;
		}
		m_thread.join();
	}
	for (auto& entry : m_images)
		release(entry);
	release(m_large);
}

void c_card_pictures::release(s_entry& entry) {
	if (entry.m_image)
		m_renderer.unload_image(entry.m_image);
	entry = {};
}

void c_card_pictures::retry_failed() {
	std::erase_if(m_images, [](const s_entry& entry) { return !entry.m_pending && !entry.m_image; });
	if (!m_large.m_pending && !m_large.m_image)
		m_large = {};
}

void c_card_pictures::begin_frame() {
	m_previous = m_serial;
}

fgui::image_handle c_card_pictures::large(const std::filesystem::path& file, const std::string& content) {
	const auto& known = m_large.m_request;
	if (!known || known->m_file != file || known->m_content != content) {
		release(m_large);
		if (file.empty() || content.empty())
			return {};
		m_large.m_request = std::make_shared<s_request>(file, content, 0u);
	}
	m_large.m_used = ++m_serial;
	return m_large.m_image;
}

fgui::image_handle c_card_pictures::get(const std::filesystem::path& file, const std::string& content, float side) {
	const float extent = side * m_renderer.dpi_scale();
	if (file.empty() || content.empty() || !std::isfinite(extent) || extent <= 0.f)
		return {};
	const auto pixels = static_cast<uint32_t>(std::clamp(std::round(extent), 1.f, 384.f));
	for (auto& entry : m_images) {
		const auto& known = *entry.m_request;
		if (known.m_pixels == pixels && known.m_content == content && known.m_file == file) {
			entry.m_used = ++m_serial;
			return entry.m_image;
		}
	}
	if (m_images.size() >= most_images) {
		const auto oldest = std::ranges::min_element(m_images, {}, &s_entry::m_used);
		if (oldest->m_used > m_previous)
			return {}; // don't evict another visible card
		release(*oldest);
		m_images.erase(oldest);
	}
	m_images.push_back({ std::make_shared<s_request>(file, content, pixels), ++m_serial });
	return {};
}

bool c_card_pictures::can_decode() const {
	// A large upload takes a batch of its own.
	return !m_jobs.empty() && (m_done.empty() ||
		(m_done.size() < batch_size && m_done.front().m_request->m_pixels && m_jobs.back()->m_pixels));
}

void c_card_pictures::schedule() {
	m_asked.clear();
	for (const auto& entry : m_images)
		if (entry.m_pending)
			m_asked.push_back(entry.m_request);
	if (loading_large())
		m_asked.push_back(m_large.m_request); // taken first
	if (!m_thread.joinable()) {
		if (m_asked.empty())
			return;
		m_thread = std::jthread([this](std::stop_token stop) { work(stop); });
	}

	const auto unwanted = [&](const request& job) { return std::ranges::find(m_asked, job) == m_asked.end(); };
	const auto stale = [&](const s_result& result) { return unwanted(result.m_request); };
	std::erase_if(m_ready, stale);
	const std::lock_guard guard(m_lock);
	if (m_active && unwanted(m_active))
		m_cancel = true;
	const bool asleep = !m_active && !can_decode();
	std::erase_if(m_done, stale);
	if (m_ready.empty())
		m_done.swap(m_ready);
	// A completion can arrive while the page draws. Don't ask for it again.
	std::erase_if(m_asked, [&](const request& job) {
		return job == m_active || std::ranges::find(m_ready, job, &s_result::m_request) != m_ready.end() ||
			std::ranges::find(m_done, job, &s_result::m_request) != m_done.end();
	});
	m_jobs.swap(m_asked);
	if (asleep && can_decode())
		m_changed.notify_one();
}

bool c_card_pictures::end_frame() {
	std::erase_if(m_images, [&](const s_entry& entry) { return entry.m_pending && entry.m_used <= m_previous; });
	if (m_large.m_used <= m_previous && m_large.m_pending)
		m_large = {};
	schedule();
	if (m_ready.empty() && m_images.empty() && !m_large.m_image)
		return false;

	// Queued releases still occupy physical slots until the renderer finishes this frame.
	const auto stats = m_renderer.get_resource_stats();
	const auto used = stats.m_live_images + stats.m_live_fonts + stats.m_live_targets + stats.m_exhausted_slots;
	constexpr uint32_t reserve = 8;
	const auto uploads = std::ranges::count_if(m_ready, [](const s_result& result) { return !result.m_pixels.empty(); });
	auto needed = used + reserve + static_cast<uint32_t>(uploads);
	while (needed > stats.m_capacity) {
		const auto oldest = std::ranges::min_element(m_images, {}, &s_entry::m_used);
		if (m_large.m_image && m_large.m_used <= m_previous && (oldest == m_images.end() || m_large.m_used < oldest->m_used)) {
			release(m_large);
			--needed;
		} else if (oldest != m_images.end() && oldest->m_used <= m_previous) {
			if (oldest->m_image)
				--needed;
			release(*oldest);
			m_images.erase(oldest);
		} else {
			break;
		}
	}
	if (m_ready.empty())
		return false;
	auto occupied = used + stats.m_pending_releases;
	for (auto& result : m_ready) {
		auto& entry = result.m_request->m_pixels ? *std::ranges::find(m_images, result.m_request, &s_entry::m_request) : m_large;
		if (!result.m_pixels.empty()) {
			if (occupied + reserve < stats.m_capacity)
				entry.m_image = m_renderer.load_image(result.m_pixels.data(), result.m_side, result.m_side);
			if (entry.m_image)
				++occupied;
			else if (!std::exchange(result.m_retried, true))
				continue;
		}
		entry.m_pending = false;
		result.m_request.reset();
	}
	std::erase_if(m_ready, [](const s_result& result) { return !result.m_request; });
	return true;
}

static std::vector<uint8_t> decode(ComPtr<IWICImagingFactory>& factory, const std::filesystem::path& file,
	uint32_t& pixels, const std::atomic_bool& cancel) {
	if (cancel)
		return {};
	auto content = rt_meshtool::read_file(file, largest_file);
	if (!content || content->empty() || cancel)
		return {};
	if (!factory && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
		return {};

	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapDecoder> decoder;
	ComPtr<IWICBitmapFrameDecode> frame;
	ComPtr<IWICBitmapScaler> scaled;
	ComPtr<IWICFormatConverter> converted;
	UINT width = 0, height = 0;
	if (FAILED(factory->CreateStream(&stream)) ||
		FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(content->data()), static_cast<DWORD>(content->size()))) ||
		FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
		FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height || width > largest_side || height > largest_side || cancel)
		return {};
	if (!pixels)
		pixels = (std::min)(width, 1024u);
	if (FAILED(factory->CreateBitmapScaler(&scaled)) || FAILED(scaled->Initialize(frame.Get(), pixels, pixels, WICBitmapInterpolationModeFant)) ||
		FAILED(factory->CreateFormatConverter(&converted)) ||
		FAILED(converted->Initialize(scaled.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0., WICBitmapPaletteTypeCustom)) || cancel)
		return {};

	std::vector<uint8_t> image(static_cast<size_t>(pixels) * pixels * 4);
	if (FAILED(converted->CopyPixels(nullptr, pixels * 4, static_cast<UINT>(image.size()), image.data())))
		return {};
	return image;
}

void c_card_pictures::work(std::stop_token stop) {
	const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	ComPtr<IWICImagingFactory> factory;
	std::unique_lock lock(m_lock);
	while (!stop.stop_requested()) {
		m_changed.wait(lock, stop, [this] { return can_decode(); });
		if (stop.stop_requested())
			break;
		m_cancel = false;
		m_active = std::move(m_jobs.back());
		m_jobs.pop_back();
		s_result result{ m_active, m_active->m_pixels, {} };
		lock.unlock();
		try {
			if (SUCCEEDED(com))
				result.m_pixels = decode(factory, result.m_request->m_file, result.m_side, m_cancel);
		} catch (...) {
			result.m_pixels.clear();
		}
		lock.lock();
		m_active.reset();
		if (!m_cancel && !stop.stop_requested()) {
			m_done.push_back(std::move(result));
			if (m_done.size() == 1)
				m_renderer.wake();
		}
	}
	lock.unlock();
	factory.Reset();
	if (SUCCEEDED(com))
		CoUninitialize();
}
