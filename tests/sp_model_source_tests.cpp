// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <fstream>
#include <random>

#include "core/build/guard.h"
#include "core/image/card.h"
#include "core/sp/model_body.h"
#include "core/sp/model_image.h"
#include "core/sp/pack_texture.h"
#include "sp_model_fixtures.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;

namespace {
	// what somebody reads when it is refused. empty: it was not
	template <typename fn>
	std::string refusal(const fn& work) {
		try {
			work();
		} catch (const c_data_error& error) {
			CHECK(error.kind() != problem_kind::game_unreadable);
			return error.what();
		}
		return {};
	}

	std::string reading(const byte_buffer& file) {
		return refusal([&] { read_model_source(file, {}); });
	}

	byte_buffer changed(byte_buffer file, std::string_view from, std::string_view to) {
		CHECK(from.size() == to.size());
		const auto at = std::ranges::search(file, from).begin();
		CHECK(at != file.end());
		if (at != file.end())
			std::ranges::copy(to, at);
		return file;
	}

	byte_buffer picture(uint32_t width, uint32_t height, std::array<uint8_t, 4> color) {
		s_image image{ width, height, {} };
		image.m_pixels.assign(size_t{ width } * height, color);
		return write_png(image);
	}

	byte_buffer jpeg(uint32_t side, uint8_t grey) {
		using Microsoft::WRL::ComPtr;
		const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		byte_buffer result(65536);
		{
			ComPtr<IWICImagingFactory> factory;
			ComPtr<IWICStream> stream;
			ComPtr<IWICBitmapEncoder> encoder;
			ComPtr<IWICBitmapFrameEncode> frame;
			auto format = GUID_WICPixelFormat24bppBGR;
			byte_buffer pixels(size_t{ side } * side * 3, grey);
			ULARGE_INTEGER written{};
			CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->CreateStream(&stream)) &&
				SUCCEEDED(stream->InitializeFromMemory(result.data(), static_cast<DWORD>(result.size()))) && SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
				SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
				SUCCEEDED(frame->SetSize(side, side)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
				SUCCEEDED(frame->WritePixels(side, side * 3, static_cast<UINT>(pixels.size()), pixels.data())) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()) &&
				SUCCEEDED(stream->Seek({}, STREAM_SEEK_CUR, &written)));
			result.resize(static_cast<size_t>(written.QuadPart));
		}
		if (SUCCEEDED(com))
			CoUninitialize();
		return result;
	}
}

TEST(sp_model_source_mesh) {
	const auto figure = sp_fixture::figure();
	const auto model = read_model_source(figure.bytes(), {});
	CHECK(model.m_bones.size() == figure.m_joints.size() && model.m_parts.size() == 2 && model.m_notes.empty());
	for (size_t i = 0; i < model.m_bones.size(); ++i) {
		const auto at = figure.m_joints[i].m_at * .01;
		const auto& found = model.m_bones[i].m_bind.m_move;
		CHECK(model.m_bones[i].m_name == figure.m_joints[i].m_name && model.m_bones[i].m_parent == figure.m_joints[i].m_parent);
		CHECK(length(found - vec3{ at[0], at[2], at[1] }) < 1e-6);
	}
	const auto& part = model.m_parts.front();
	CHECK(part.m_positions.size() == figure.m_parts[0].m_positions.size() && part.m_triangles == figure.m_parts[0].m_triangles);
	CHECK(part.m_influences == 4 && part.m_weights[0] == 1 && part.m_weights[1] == 0 && part.m_uvs.size() == 1 && part.m_tangents.empty());
	CHECK(model.m_materials.size() == 2 && model.m_materials[0].m_name == "Coat" && model.m_materials[0].m_two_sided && !model.m_materials[1].m_two_sided);

	s_model_source stopped;
	std::stop_source stop;
	stop.request_stop();
	bool cancelled = false;
	try {
		read_model_source(figure.bytes(), stop.get_token());
	} catch (const s_cancelled&) {
		cancelled = true;
	}
	CHECK(cancelled);
}

TEST(sp_model_source_materials) {
	auto figure = sp_fixture::figure();
	figure.m_images = { picture(4, 2, { 200, 100, 50, 128 }), picture(2, 2, { 192, 128, 255, 255 }), jpeg(16, 90) };
	figure.m_more = R"("textures":[{"source":0},{"source":1},{"source":2}])";
	figure.m_materials[0] = R"({"name":"Coat","alphaMode":"MASK","alphaCutoff":0.25,"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"baseColorFactor":[1,0.5,0.25,1],
		"metallicFactor":0.5,"metallicRoughnessTexture":{"index":2}},"normalTexture":{"index":1,"scale":0},"occlusionTexture":{"index":2,"strength":0.5},
		"emissiveFactor":[1,0,0.5],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}}})";
	figure.m_materials[1] = R"({"name":"Coat","extensions":{"KHR_materials_unlit":{}},"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},
		"emissiveTexture":{"index":2,"extensions":{"KHR_texture_transform":{"scale":[2,2]}}}})";
	const auto model = read_model_source(figure.bytes(), {});
	const auto& coat = model.m_materials[0];
	CHECK(coat.m_base && coat.m_base->m_width == 4 && coat.m_base->m_height == 2 && coat.m_base->m_rgba.size() == 32);
	CHECK(coat.m_base && coat.m_base->m_rgba[0] == 200 && coat.m_base->m_rgba[1] == 100 && coat.m_base->m_rgba[2] == 50 && coat.m_base->m_rgba[3] == 128);
	CHECK(coat.m_cutout && coat.m_cutoff == .25f && coat.m_base_factor[1] == .5f && coat.m_metallic == .5f && coat.m_roughness == 1);
	CHECK(coat.m_normal && coat.m_normal->m_rgba[0] == 192 && coat.m_normal_scale == 0);
	CHECK(normal_levels(coat)->at(0).m_pixels[0][0] == 128); // no relief is left
	CHECK(coat.m_metal_rough && std::abs(coat.m_metal_rough->m_rgba[0] - 90) <= 2 && coat.m_metal_rough->m_rgba[3] == 255);
	CHECK(coat.m_occlusion && coat.m_occlusion == coat.m_metal_rough && coat.m_occlusion_strength == .5f);
	CHECK(std::abs(mask_levels(coat, false).m_levels[0].m_pixels[0][2] - 173) <= 2); // half as strong
	CHECK(coat.m_emissive_factor[0] == 4 && coat.m_emissive_factor[2] == 2);

	const auto& second = model.m_materials[1];
	CHECK(second.m_name != coat.m_name && second.m_metallic == 0 && !second.m_cutout);
	CHECK(second.m_base == coat.m_base); // unpacked once
	CHECK(!second.m_emissive && model.m_notes.size() == 1 && model.m_notes[0].find("emission map uses other UVs") != std::string::npos);

	// the worked example of KHR_texture_transform: the lower left quarter of the picture, turned
	figure.m_materials[0] = R"({"emissiveTexture":{"index":0,"extensions":{"KHR_texture_transform":{"offset":[0,1],"rotation":1.5707963,"scale":[0.5,0.5]}}}})";
	const auto turned = read_model_source(figure.bytes(), {});
	for (const auto& uv : turned.m_parts[0].m_uvs[0])
		CHECK(uv[0] > -1e-6 && uv[0] < .500001 && uv[1] > .499999 && uv[1] < 1.000001);
}

TEST(sp_model_source_shared_pictures) {
	auto figure = sp_fixture::figure();
	figure.m_images = { picture(4096, 4096, { 192, 128, 255, 255 }) };
	figure.m_more = R"("textures":[{"source":0}])";
	const auto look = [](const std::string& name, int scale) {
		return R"({"name":")" + name + R"(","normalTexture":{"index":0,"scale":)" + std::to_string(scale) + R"(},"occlusionTexture":{"index":0,"strength":0.5}})";
	};
	figure.m_materials = { look("A", 2), look("B", 3) };
	const auto two = read_model_source(figure.bytes(), {});
	const auto &a = two.m_materials[0], &b = two.m_materials[1];
	CHECK(a.m_normal && a.m_normal == b.m_normal && a.m_normal == a.m_occlusion && a.m_normal->m_width == 2048 && a.m_normal->m_height == 2048); // one copy, no larger than the game's
	CHECK(a.m_normal_scale == 2 && b.m_normal_scale == 3);

	// too many materials: nobody unpacks their pictures, here a damaged one
	figure.m_images = { { 'G', 'I', 'F', '8', '9', 'a' } };
	const auto part = figure.m_parts[0];
	figure.m_materials.clear();
	figure.m_parts.clear();
	for (int i = 0; i < 6; ++i) {
		figure.m_materials.push_back(look("M" + std::to_string(i), i + 2));
		figure.m_parts.push_back(part);
	}
	const auto many = read_model_source(figure.bytes(), {}, {}, 5);
	CHECK(many.m_materials.size() == 6 && !many.m_materials[0].m_normal);
	CHECK(refusal([&] { check_body(many, {}, {}); }).find("6 materials, the body has 5 slots") != std::string::npos);
}

TEST(sp_model_source_joins_materials) {
	auto figure = sp_fixture::figure();
	figure.m_images = { picture(4, 4, { 9, 9, 9, 255 }), picture(4, 4, { 9, 9, 9, 255 }), picture(4, 4, { 8, 9, 9, 255 }) };
	figure.m_more = R"("textures":[{"source":0},{"source":1},{"source":2}])";
	const auto part = figure.m_parts[0];
	const auto look = [](const std::string& name, int picture) { return R"({"name":")" + name + R"(","pbrMetallicRoughness":{"baseColorTexture":{"index":)" + std::to_string(picture) + "}}}"; };
	figure.m_materials = { look("Coat", 0), look("Belt", 1), look("Boots", 0), look("Hat", 2), look("Arm Skin", 0), look("Leg Skin", 0), look("Bag", 1) };
	figure.m_parts.assign(figure.m_materials.size(), part);
	const auto file = figure.bytes();
	CHECK(read_model_source(file, {}, {}, 7).m_materials.size() == 7); // it fits as it is
	const auto joined = read_model_source(file, {}, {}, 5);
	CHECK(joined.m_materials.size() == 3 && joined.m_parts.size() == 7); // the picture twice in the file is one, and skin stays skin
	if (joined.m_materials.size() == 3) {
		CHECK(joined.m_materials[0].m_name == "Coat" && joined.m_materials[1].m_name == "Hat" && joined.m_materials[2].m_name == "Arm Skin");
		CHECK(joined.m_parts[1].m_material == 0 && joined.m_parts[3].m_material == 1 && joined.m_parts[5].m_material == 2 && joined.m_parts[6].m_material == 0);
		CHECK(joined.m_materials[0].m_base && joined.m_materials[1].m_base && joined.m_materials[0].m_base != joined.m_materials[1].m_base);
	}
	CHECK(joined.m_notes.size() == 2 && joined.m_notes[0].find("became one: Coat, Belt, Boots and Bag") != std::string::npos);
	// one that the user gives a slot is not joined
	CHECK(read_model_source(file, {}, read_model_options(R"({"materials":{"Belt":1}})"), 5).m_materials.size() == 4);
}

TEST(sp_model_source_images) {
	CHECK(refusal([] { read_source_image(byte_buffer{ 'G', 'I', 'F', '8', '9', 'a' }, 1 << 20); }).find("neither PNG") != std::string::npos);
	const auto good = picture(64, 32, { 1, 2, 3, 255 });
	CHECK(read_source_image(good, 64 * 32).m_rgba.size() == 64 * 32 * 4);
	CHECK(refusal([&] { read_source_image(good, 64 * 32 - 1); }).find("too large") != std::string::npos);
	CHECK(!refusal([&] { read_source_image(byte_view(good).first(40), 1 << 20); }).empty());
}

TEST(sp_model_source_options) {
	const auto options = read_model_options("\xef\xbb\xbf{\"bones\":{\"upperarm_l\":\"A\"},\"materials\":{\"Coat\":3},\"skin\":[\"Face\"],\"head\":\"keep\",\"lods\":[1,0.5]}");
	CHECK(options.m_bones.at("upperarm_l") == "A" && options.m_materials.at("Coat") == 3 && options.m_keep_head);
	CHECK(!options.m_guess_skin && options.m_skin == std::vector<std::string>{ "Face" } && options.m_lods == (std::vector<double>{ 1, .5 }));
	for (const auto wrong : { "", "[]", "{", R"({"bone":{}})", R"({"bones":[]})", R"({"bones":{"a":1}})", R"({"materials":{"a":-1}})", R"({"head":"off"})", R"({"lods":[]})", R"({"lods":[0]})",
		R"({"lods":[2]})", R"({"lods":["a"]})" })
		CHECK(!refusal([&] { read_model_options(wrong); }).empty());
}

TEST(sp_model_source_refuses) {
	const auto figure = sp_fixture::figure();
	const auto good = figure.bytes();
	CHECK(reading(good).empty());
	CHECK(reading({}).find("not a glTF") != std::string::npos);
	CHECK(!reading(byte_buffer(good.begin(), good.begin() + 200)).empty());
	CHECK(reading(changed(good, R"("skins")", R"("skims")")).find("must be rigged") != std::string::npos);
	CHECK(reading(changed(good, R"("JOINTS_0")", R"("JOINTS_X")")).find("has no bone weights") != std::string::npos);
	CHECK(reading(changed(good, R"("POSITION")", R"("POSITIOM")")).find("missing or out-of-range") != std::string::npos);
	CHECK(reading(changed(good, R"("VEC3")", R"("VEC2")")).find("wrong kind of values") != std::string::npos);
	CHECK(reading(changed(good, R"("componentType":5126)", R"("componentType":5130)")).find("unknown number format") != std::string::npos);

	auto other = figure;
	other.m_more = R"("extensionsRequired":["KHR_draco_mesh_compression"])";
	CHECK(reading(other.bytes()).find("without mesh compression") != std::string::npos);
	other.m_more = R"("extensionsRequired":["EXT_something_new"])";
	CHECK(reading(other.bytes()).find("EXT_something_new") != std::string::npos);
	other = figure;
	other.m_materials[0] = R"({"normalTexture":{"index":0}})";
	other.m_more = R"("textures":[{"source":0}],"images":[{"uri":"a.png"}])";
	CHECK(reading(other.bytes()).find("export a single .glb") != std::string::npos);
	other.m_more = R"("textures":[{"extensions":{"KHR_texture_basisu":{"source":0}}}])";
	CHECK(reading(other.bytes()).find("KTX2") != std::string::npos);
	other = figure;
	other.m_parts[0].m_triangles[5][1] = 1000000;
	CHECK(reading(other.bytes()).find("invalid corner") != std::string::npos);
	other = figure;
	other.m_parts[0].m_bones[7] = 500;
	CHECK(reading(other.bytes()).find("a bone that is not there") != std::string::npos);
	other = figure;
	other.m_parts[0].m_positions[3][0] = NAN;
	CHECK(reading(other.bytes()).find("out of range") != std::string::npos);
	other = figure;
	other.m_joints[2].m_parent = 3; // and 3 hangs on 2
	CHECK(!reading(other.bytes()).empty());
}

// no file may do more than be refused. an index out of range would end the program, the standard library checks them here
TEST(sp_model_source_fuzz) {
	auto figure = sp_fixture::figure();
	figure.m_images = { picture(4, 4, { 9, 9, 9, 255 }) };
	figure.m_more = R"("textures":[{"source":0}])";
	figure.m_materials[0] = R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})";
	const auto good = figure.bytes(), body = sp_fixture::body();
	const size_t text = 20 + size_t{ c_reader(good, 12).read<uint32_t>() };
	std::mt19937 random(7);
	const auto below = [&](size_t count) { return static_cast<size_t>(random() % count); };
	constexpr std::string_view signs = "01234:56789-.,[]{}\"e";
	int read = 0, built = 0;
	for (int i = 0; i < 4000; ++i) {
		auto file = good;
		for (size_t k = below(3) + 1; k-- > 0;) {
			if (const auto way = below(4); way == 0)
				file[below(28)] = static_cast<uint8_t>(random());
			else if (way == 1)
				file[text + 8 + below(file.size() - text - 8)] = static_cast<uint8_t>(random());
			else
				file[20 + below(text - 20)] = static_cast<uint8_t>(signs[below(signs.size())]);
		}
		if (!below(20))
			file.resize(below(file.size()));
		refusal([&] {
			const auto model = read_model_source(file, {});
			++read;
			if (i % 4)
				return;
			build_body(model, body, {});
			++built;
		});
	}
	CHECK(read > 100 && built > 20); // else it only tested the first line of the reader
}

TEST(sp_model_source_files) {
	const auto good = sp_fixture::figure().bytes();
	const auto save = [](const std::filesystem::path& path, byte_view bytes) {
		std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	};
	constexpr std::string_view text = R"({"head":"keep"})";
	save(work / "model.glb", good);
	save(work / "model.json", byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
	CHECK(read_model_source(work / "model.glb", work / "model.json", {}).m_options.m_keep_head);
	CHECK(!read_model_source(work / "model.glb", {}, {}).m_options.m_keep_head);
	CHECK(!refusal([&] { read_model_source(work / "none.glb", {}, {}); }).empty());
}
