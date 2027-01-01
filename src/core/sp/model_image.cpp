// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_image.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <string_view>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace rt_meshtool::sp {
	namespace {
		// works on a thread of any kind, also on one that has com already
		class c_com {
		public:
			c_com() : m_result(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
			~c_com() {
				if (SUCCEEDED(m_result))
					CoUninitialize();
			}
			c_com(const c_com&) = delete;
			c_com& operator=(const c_com&) = delete;

		private:
			HRESULT m_result;
		};

		// only these: windows would also take formats that a model has no use for
		const GUID* format_of(byte_view file) {
			const auto starts = [&](size_t at, std::string_view text) {
				return file.size() >= at + text.size() && !std::memcmp(file.data() + at, text.data(), text.size());
			};
			if (starts(0, "\x89PNG\r\n\x1a\n"))
				return &GUID_ContainerFormatPng;
			if (starts(0, "\xff\xd8\xff"))
				return &GUID_ContainerFormatJpeg;
			if (starts(0, "RIFF") && starts(8, "WEBP"))
				return &GUID_ContainerFormatWebp;
			return nullptr;
		}
	}

	s_source_image read_source_image(byte_view file, uint64_t most_pixels) {
		const auto* const format = format_of(file);
		if (!format)
			refuse_data("a texture is neither PNG, JPEG nor WebP", problem_kind::not_supported);
		const auto damaged = [&](HRESULT result) {
			if (FAILED(result))
				refuse_data(*format == GUID_ContainerFormatWebp ? "a WebP texture cannot be read; export PNG or JPEG" : "a texture is damaged", problem_kind::file_damaged);
		};
		if (file.size() > (1u << 30))
			refuse_data("a texture is too large", problem_kind::not_supported);

		const c_com com;
		ComPtr<IWICImagingFactory> factory;
		ComPtr<IWICStream> stream;
		if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
			FAILED(factory->CreateStream(&stream)) ||
			FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size())))) // it only reads
			refuse_data("windows cannot open its picture decoder", problem_kind::internal);

		ComPtr<IWICBitmapDecoder> decoder;
		ComPtr<IWICBitmapFrameDecode> frame;
		ComPtr<IWICFormatConverter> converted;
		UINT width = 0, height = 0;
		damaged(factory->CreateDecoder(*format, nullptr, &decoder));
		damaged(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand));
		damaged(decoder->GetFrame(0, &frame));
		damaged(frame->GetSize(&width, &height));
		if (!width || !height || width > largest_source_side || height > largest_source_side || uint64_t{ width } * height > most_pixels)
			refuse_data("a texture is too large", problem_kind::not_supported);
		damaged(factory->CreateFormatConverter(&converted));
		damaged(converted->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0., WICBitmapPaletteTypeCustom));

		s_source_image image{ width, height, {} };
		image.m_rgba.resize(size_t{ width } * height * 4);
		for (UINT y = 0; y < height; y += 256) { // the count of bytes for one call has only 32 bits
			const WICRect rows{ 0, static_cast<INT>(y), static_cast<INT>(width), static_cast<INT>((std::min)(height - y, 256u)) };
			damaged(converted->CopyPixels(&rows, width * 4, width * 4 * static_cast<UINT>(rows.Height), image.m_rgba.data() + size_t{ y } * width * 4));
		}
		return image;
	}
}
