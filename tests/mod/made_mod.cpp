// SPDX-License-Identifier: GPL-3.0-or-later
#include "mod/made_mod.h"

#include <cstring>
#include <fstream>

#include "test.h"

using namespace rt_meshtool;

namespace made {
	uint8_t c_random::byte() {
		m_state = m_state * 0x5851f42d4c957f2du + 0x14057b7ef767814fu;
		return static_cast<uint8_t>(m_state >> 56);
	}

	uint32_t c_random::next(uint32_t below) {
		uint32_t value = 0;
		for (int i = 0; i < 4; ++i)
			value = value << 8 | byte();
		return value % below;
	}

	std::vector<uint8_t> bytes(size_t count, uint64_t seed) {
		c_random random(seed);
		std::vector<uint8_t> result(count);
		for (auto& each : result)
			each = random.byte();
		return result;
	}

	void write(const std::filesystem::path& file, std::span<const uint8_t> content) {
		std::filesystem::create_directories(file.parent_path());
		std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size()));
	}

	void write(const std::filesystem::path& file, std::string_view content) {
		write(file, std::span(reinterpret_cast<const uint8_t*>(content.data()), content.size()));
	}

	std::string replaced(std::string text, std::string_view from, std::string_view to) {
		const size_t at = text.find(from);
		CHECK(at != text.npos);
		return at == text.npos ? text : text.replace(at, from.size(), to);
	}

	std::string ini() {
		return R"([Constants]
global persist $jacket = 1
global $active

[KeyJacket]
condition = $active == 1
key = 6
type = cycle
$jacket = 0,1

[TextureOverrideMadePosition]
hash = 11111111
vb0 = ResourceMadePosition
$active = 1

[TextureOverrideMadeBlend]
hash = 22222222
handling = skip
vb1 = ResourceMadeBlend
draw = 8, 0

[TextureOverrideMadeTexcoord]
hash = 33333333
vb1 = ResourceMadeTexcoord

[TextureOverrideMadeIB]
hash = abcdef01
handling = skip

[TextureOverrideMadeHead]
hash = abcdef01
match_first_index = 0
ib = ResourceMadeHeadIB
Resource\GIMI\Diffuse = ref ResourceMadeHeadDiffuse
Resource\GIMI\LightMap = ref ResourceMadeHeadLightMap
run = CommandList\GIMI\SetTextures
drawindexed = 6, 0, 0

[TextureOverrideMadeBody]
hash = abcdef01
match_first_index = 6
ib = ResourceMadeBodyIB
ps-t0 = ResourceMadeBodyDiffuse
ps-t1 = ResourceMadeBodyLightMap
run = CommandList\global\ORFix\NNFix
drawindexed = 3, 0, 4
if $jacket == 1
	; Jacket (3)
	drawindexed = 3, 3, 4
endif

[ResourceMadePosition]
type = Buffer
stride = 40
filename = Position.buf
[ResourceMadeBlend]
type = Buffer
stride = 32
filename = Blend.buf
[ResourceMadeTexcoord]
type = Buffer
stride = 20
filename = Texcoord.buf
[ResourceMadeHeadIB]
type = Buffer
format = DXGI_FORMAT_R32_UINT
filename = Head.ib
[ResourceMadeBodyIB]
type = Buffer
format = DXGI_FORMAT_R16_UINT
filename = parts\Body.ib
[ResourceMadeHeadDiffuse]
filename = HeadDiffuse.dds
[ResourceMadeHeadLightMap]
filename = HeadLightMap.dds
[ResourceMadeBodyDiffuse]
filename = BodyDiffuse.dds
[ResourceMadeBodyLightMap]
filename = BodyLightMap.dds
)";
	}

	void write_files(const std::filesystem::path& folder) {
		std::vector<s_position_vertex> positions;
		std::vector<s_blend_vertex> blends;
		std::vector<float> texcoords;
		for (uint32_t i = 0; i < vertices; ++i) {
			const float x = static_cast<float>(i % 2), y = static_cast<float>(i / 2);
			positions.push_back({ { x, y, i < 4 ? 0.f : .5f }, { 0.f, 0.f, i == 5 ? 0.f : 1.f }, { 1.f, 0.f, 0.f, 1.f } }); // vertex 5 has no normal
			blends.push_back({ { .75f, .25f, 0.f, 0.f }, { 1, 2, 0, 0 } });
			texcoords.insert(texcoords.end(), { 0.f, x, y / 4.f, x / 2.f, y / 8.f });
		}
		auto texcoord_bytes = std::vector<uint8_t>(view(texcoords).begin(), view(texcoords).end());
		for (size_t i = 0; i < vertices; ++i) {
			const uint8_t color[4]{ 10, 20, 30, static_cast<uint8_t>(i) };
			std::memcpy(texcoord_bytes.data() + i * 20, color, 4);
		}
		write(folder / "Position.buf", view(positions));
		write(folder / "Blend.buf", view(blends));
		write(folder / "Texcoord.buf", texcoord_bytes);
		write(folder / "Head.ib", view(std::vector<uint32_t>{ 0, 1, 2, 1, 3, 2 }));
		write(folder / "parts" / "Body.ib", view(std::vector<uint16_t>{ 0, 1, 2, 1, 3, 2 }));
		for (const char* const name : { "Head", "Body" }) {
			write(folder / (std::string(name) + "Diffuse.dds"), dds(4, 4, 99, bytes(16, 1)));
			write(folder / (std::string(name) + "LightMap.dds"), dds(4, 4, 98, bytes(16, 2)));
		}
	}

	std::vector<uint8_t> dds(uint32_t width, uint32_t height, uint32_t dxgi, std::span<const uint8_t> pixels, uint32_t levels) {
		std::vector<uint32_t> header(37);
		header[0] = 0x20534444;
		header[1] = 124;
		header[2] = 0x81007;
		header[3] = height;
		header[4] = width;
		header[7] = levels;
		header[19] = 32;
		header[20] = 4;
		header[21] = 0x30315844;
		header[27] = 0x1000;
		header[32] = dxgi;
		header[33] = 3;
		header[35] = 1;
		std::vector<uint8_t> file(view(header).begin(), view(header).end());
		file.insert(file.end(), pixels.begin(), pixels.end());
		return file;
	}
}
