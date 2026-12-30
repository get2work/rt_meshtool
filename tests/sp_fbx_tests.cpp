// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <cstring>
#include <fstream>
#include <miniz.h>
#include <string>
#include <string_view>

#include "core/build/guard.h"
#include "core/sp/fbx.h"
#include "core/sp/geometry.h"

using namespace rt_meshtool;

namespace {
	using namespace std::string_view_literals;

	byte_buffer array(char type, uint32_t count, byte_buffer bytes, bool compressed) {
		if (compressed) {
			const auto size = static_cast<mz_ulong>(bytes.size());
			mz_ulong written = mz_compressBound(size);
			byte_buffer packed(written);
			CHECK(mz_compress(packed.data(), &written, bytes.data(), size) == MZ_OK);
			packed.resize(written);
			bytes = std::move(packed);
		}
		c_writer out;
		out.write(type);
		out.write(count);
		out.write(uint32_t{ compressed });
		out.write(static_cast<uint32_t>(bytes.size()));
		out.add(bytes);
		return out.take();
	}

	enum class binding { none, linked, missing, ambiguous };

	template <typename offset>
	byte_buffer binary(bool compressed, binding rig = binding::none) {
		c_writer out;
		out.add("Kaydara FBX Binary  \0\x1a\0"sv);
		out.write<uint32_t>(sizeof(offset) == 4 ? 7400 : 7500);
		const auto node = [&](std::string_view name, offset count, byte_view properties) {
			const auto at = out.size();
			out.zeros(sizeof(offset));
			out.write(count);
			out.write(static_cast<offset>(properties.size()));
			out.write(static_cast<uint8_t>(name.size()));
			out.add(name);
			out.add(properties);
			return at;
		};
		const auto objects = node("Objects", 0, {});
		const auto text = [](c_writer& props, std::string_view value) {
			props.write('S');
			props.write(static_cast<uint32_t>(value.size()));
			props.add(value);
		};
		const auto object = [&](std::string_view kind, int64_t id, std::string_view name, std::string_view type) {
			c_writer props;
			props.write('L');
			props.write(id);
			text(props, name);
			text(props, type);
			return node(kind, 3, props.take());
		};
		const auto geometry = object("Geometry", 1, "Geometry::Quad", "Mesh");
		c_writer points, corners;
		for (const auto coordinate : { 0, 0, 0, 100, 0, 0, 100, 200, 0, 0, 200, 0 })
			points.write(static_cast<double>(coordinate));
		for (const auto index : { 0, 1, 2, -4 })
			corners.write<int32_t>(index);
		const auto vertices = node("Vertices", 1, array('d', 12, points.take(), compressed));
		const auto indices = node("PolygonVertexIndex", 1, array('i', 4, corners.take(), compressed));
		const auto indices_end = out.size();
		constexpr size_t terminator = 3 * sizeof(offset) + 1;
		out.zeros(terminator);
		std::vector<std::pair<size_t, size_t>> ends;
		const auto finish_here = [&](size_t at) { ends.emplace_back(at, out.size()); };
		if (rig != binding::none) {
			finish_here(object("Model", 5, "Tip\0\1Model"sv, "LimbNode"));
			finish_here(object("Deformer", 2, "", "Skin"));
			finish_here(object("Model", 4, "Root\0\1Model"sv, "LimbNode"));
			finish_here(object("Deformer", 3, "", "Cluster"));
		}
		out.zeros(terminator);
		finish_here(objects);
		if (rig != binding::none) {
			const auto connections = node("Connections", 0, {});
			const auto link = [&](int32_t child, int64_t parent) {
				c_writer props;
				text(props, "OO");
				props.write('I');
				props.write(child);
				props.write('L');
				props.write(parent);
				finish_here(node("C", 3, props.take()));
			};
			link(5, 4);
			link(4, 0);
			link(2, 1);
			link(3, 2);
			if (rig != binding::missing)
				link(5, 3);
			if (rig == binding::ambiguous)
				link(4, 3);
			out.zeros(terminator);
			finish_here(connections);
		}
		out.zeros(terminator);
		auto bytes = out.take();
		const auto finish = [&](size_t at, size_t end) {
			const auto value = static_cast<offset>(end);
			std::memcpy(bytes.data() + at, &value, sizeof(value));
		};
		for (const auto& [at, end] : ends)
			finish(at, end);
		finish(geometry, indices_end + terminator);
		finish(vertices, indices);
		finish(indices, indices_end);
		return bytes;
	}

	void save(const std::filesystem::path& path, byte_view bytes) {
		std::ofstream file(path, std::ios::binary);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
		CHECK(file.good());
	}

	bool rejected(const std::filesystem::path& path) {
		try {
			sp::read_fbx(path, {});
		} catch (const c_data_error& error) {
			return error.kind() == problem_kind::file_damaged || error.kind() == problem_kind::not_supported;
		}
		return false;
	}

	void hierarchy(const sp::s_rig& rig) {
		CHECK(rig.m_slots.empty());
		CHECK(rig.m_bones.size() == 2);
		if (rig.m_bones.size() == 2) {
			CHECK(rig.m_bones[0].m_name == "Root" && rig.m_bones[0].m_parent == -1);
			CHECK(rig.m_bones[1].m_name == "Tip" && rig.m_bones[1].m_parent == 0);
		}
	}

	void quad(const std::vector<s_figure_shape>& shapes) {
		CHECK(shapes.size() == 1);
		const auto& shape = shapes.at(0);
		CHECK(shape.m_positions.size() == 4);
		CHECK(shape.m_positions.at(2)[0] == 1.f && shape.m_positions.at(2)[1] == 2.f);
		CHECK(shape.m_normals.size() == 4 && shape.m_normals.at(0)[2] == 1.f);
		CHECK(shape.m_pieces.size() == 1 && !shape.m_pieces.at(0).m_picture);
		CHECK(shape.m_pieces.at(0).m_indices == std::vector<uint32_t>({ 0, 1, 2, 0, 2, 3 }));
	}
}

TEST(sp_fbx_binary) {
	const auto path = work / "quad.fbx";
	save(path, binary<uint32_t>(false));
	quad(sp::read_fbx(path, {}));
	save(path, binary<uint64_t>(true));
	quad(sp::read_geometry(path, {}));
}

TEST(sp_fbx_binary_rig) {
	const auto path = work / "rig.fbx";
	sp::s_rig rig;
	save(path, binary<uint64_t>(true, binding::linked));
	quad(sp::read_geometry(path, {}, &rig));
	hierarchy(rig);
	save(path, binary<uint32_t>(false, binding::linked));
	quad(sp::read_fbx(path, {}, &rig));
	hierarchy(rig);
	auto broken = binary<uint32_t>(false, binding::linked);
	broken.pop_back();
	save(path, broken);
	try {
		sp::read_fbx(path, {}, &rig);
		CHECK(false);
	} catch (const c_data_error& error) {
		CHECK(error.kind() == problem_kind::file_damaged);
	}
	CHECK(rig.m_bones.empty() && rig.m_slots.empty());
	for (const auto variant : { binding::missing, binding::ambiguous, binding::none }) {
		save(path, binary<uint64_t>(false, variant));
		rig.m_slots.push_back("stale");
		quad(sp::read_fbx(path, {}, &rig));
		CHECK(rig.m_bones.empty() && rig.m_slots.empty());
	}
}

TEST(sp_fbx_binary_damage) {
	const auto path = work / "broken.fbx";
	auto bytes = binary<uint64_t>(true);
	bytes[bytes.size() - 3 * 25 - 1] ^= 1; // corrupt the last zlib checksum
	save(path, bytes);
	CHECK(rejected(path));
	bytes = binary<uint32_t>(false);
	bytes.pop_back();
	save(path, bytes);
	CHECK(rejected(path));
	bytes = binary<uint64_t>(false);
	bytes[27 + 7] = 1; // absolute end outside the file
	save(path, bytes);
	CHECK(rejected(path));
}

TEST(sp_fbx_ascii) {
	const auto path = work / "quad.FBX";
	std::ofstream(path) << R"(; FBX 7.4.0
		GlobalSettings: { Properties70: { P: "UnitScaleFactor", "double", "Number", "",100 } }
		Objects: {
			Video: 1,"Video::ignored","Clip" { Filename: "missing.png" }
			Geometry: 2,"Geometry::Quad","Mesh" {
				Vertices: *12 { a: 0,0,0, 1,0,0,
					1,2,0, 0,2,0 }
				Edges: *4 { a: 0,1,2,3 }
				PolygonVertexIndex: *4 { a: 0,1,2,-4 }
			}
		})";
	quad(sp::read_fbx(path, {}));
	std::stop_source stop;
	stop.request_stop();
	try {
		sp::read_fbx(path, stop.get_token());
		CHECK(false);
	} catch (const s_cancelled&) {}
}

TEST(sp_fbx_ascii_rig) {
	const auto path = work / "rig.fbx";
	const auto geometry_id = std::to_string((1ULL << 32) + 1);
	const auto write = [&](std::string_view links, std::string_view extra = {}, std::string_view tip = "Tip") {
		std::ofstream(path) << "Connections: { " << links << R"( }
			Objects: {
				Geometry: )" << geometry_id << R"(,"Geometry::Root","Mesh" {
					Vertices: *12 { a: 0,0,0, 100,0,0, 100,200,0, 0,200,0 }
					PolygonVertexIndex: *4 { a: 0,1,2,-4 }
				}
				Deformer: 2,"Deformer::Skin","Skin" {}
				Deformer: 3,"SubDeformer::Tip","Cluster" {}
				Model: 5,"Model::)" << tip << R"(","LimbNode" {}
				Model: 4,"Model::Root","LimbNode" {}
				Model: 6,"Model::Group","Null" {}
				Video: 7,"Video::ignored","Clip" { Filename: "missing.png" }
			)" << extra << " }";
	};
	const std::string links = R"(C: "OO",5,4 C: "OO",5,3 C: "OO",3,2 C: "OO",2,)" + geometry_id + " ";
	sp::s_rig rig;
	write(links + R"(C: "OO",4,6 C: "OO",6,0 C: "OO",8,2 C: "OO",4,8)", R"(Deformer: 8,"","Cluster" {})");
	quad(sp::read_fbx(path, {}, &rig));
	hierarchy(rig);
	const auto unknown = [&] {
		quad(sp::read_fbx(path, {}, &rig));
		CHECK(rig.m_bones.empty() && rig.m_slots.empty());
	};
	const std::string incomplete_links[] = {
		R"(C: "OO",5,4)",
		R"(C: "OO",5,4 C: "OO",5,3 C: "OO",3,2)",
		R"(C: "OO",5,4 C: "OO",5,3 C: "OO",3,2 C: "OO",2,1)",
		R"(C: "OO",5,4 C: "OO",5,3 C: "OP",3,2,"Skin" C: "OO",2,)" + geometry_id,
		R"(C: "OO",5,4 C: "OO",3,5 C: "OO",2,3 C: "OO",)" + geometry_id + ",2"
	};
	for (const auto& incomplete : incomplete_links) {
		write(incomplete);
		unknown();
	}
	for (const auto ambiguous : { R"(C: "OO",4,5)", R"(C: "OO",5,6)", R"(C: "OO",4,3)", R"(C: "OO",3,2)", R"(C: "OO",4,invalid)" }) {
		write(links + ambiguous);
		unknown();
	}
	for (const auto extra : { R"(Model: 3,"Model::Duplicate","LimbNode" {})", R"(Model: 8,"Model::Detached","LimbNode" {})",
		R"(Deformer: 8,"","Skin" {})" }) {
		write(links, extra);
		unknown();
	}
	for (const auto name : { "", "ROOT", "None" }) {
		write(links, {}, name);
		unknown();
	}
	write(links, {}, std::string(257, 'a'));
	unknown();
	write(links);
	quad(sp::read_fbx(path, {}, &rig));
	hierarchy(rig);
	std::stop_source stop;
	stop.request_stop();
	try {
		sp::read_fbx(path, stop.get_token(), &rig);
		CHECK(false);
	} catch (const s_cancelled&) {}
	CHECK(rig.m_bones.empty() && rig.m_slots.empty());
}

TEST(sp_fbx_ascii_damage) {
	const auto path = work / "broken.fbx";
	for (const auto data : {
		"Vertices: *9 { a: 0,0,0,1,0,0,0,1,0 } PolygonVertexIndex: *3 { a: 0,1,-4 }",
		"Vertices: *9 { a: 0,0,0,1,0,0,0,1,0 } PolygonVertexIndex: *3 { a: 0,1,2 }",
		"Vertices: *9 { a: 0,0,0,1,0,0,0,1,nan } PolygonVertexIndex: *3 { a: 0,1,-3 }",
		"Vertices: *9 { a: 0,0,0,1,0,0,0,1 } PolygonVertexIndex: *3 { a: 0,1,-3 }",
		"Vertices: *9999999 { a: 0 } PolygonVertexIndex: *3 { a: 0,1,-3 }" }) {
		std::ofstream(path) << "Objects: { Geometry: 1,\"g\",\"Mesh\" { " << data << " } }";
		CHECK(rejected(path));
	}
	std::ofstream(path) << "Extra: " << std::string(65, '{') << std::string(65, '}') <<
		" Objects: { Geometry: 1,\"g\",\"Mesh\" { Vertices: *9 { a: 0,0,0,1,0,0,0,1,0 } PolygonVertexIndex: *3 { a: 0,1,-3 } } }";
	CHECK(rejected(path));
	CHECK(rejected("file:remote.fbx"));
}
