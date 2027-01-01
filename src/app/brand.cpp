// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/brand.h"

#include <wincodec.h>
#include <wrl/client.h>

#include "app/resource.h"

using Microsoft::WRL::ComPtr;

namespace rt_meshtool {
	fgui::image_handle load_brand_image(fgui::c_renderer& renderer) {
		const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(resource_brand), RT_RCDATA);
		const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
		auto* const data = loaded ? static_cast<BYTE*>(LockResource(loaded)) : nullptr;
		const DWORD size = data ? SizeofResource(nullptr, found) : 0;
		if (!size)
			return {};

		ComPtr<IWICImagingFactory> factory;
		ComPtr<IWICStream> stream;
		ComPtr<IWICBitmapDecoder> decoder;
		ComPtr<IWICBitmapFrameDecode> frame;
		if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
			FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(data, size)) ||
			FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
			FAILED(decoder->GetFrame(0, &frame)))
			return {};

		// Filter premultiplied edges, then give FlashGUI straight alpha.
		constexpr UINT side = 52; // 26 logical units at 200%
		ComPtr<IWICBitmapSource> premultiplied;
		ComPtr<IWICBitmapScaler> scaled;
		ComPtr<IWICBitmapSource> rgba;
		BYTE pixels[side * side * 4];
		if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, frame.Get(), &premultiplied)) ||
			FAILED(factory->CreateBitmapScaler(&scaled)) || FAILED(scaled->Initialize(premultiplied.Get(), side, side, WICBitmapInterpolationModeFant)) ||
			FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, scaled.Get(), &rgba)) ||
			FAILED(rgba->CopyPixels(nullptr, side * 4, sizeof(pixels), pixels)))
			return {};
		return renderer.load_image(pixels, side, side);
	}
}
