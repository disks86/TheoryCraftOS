/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host test of the shader program header builder (NvIsaProgramHeader, the fields generated into NvIsaSphFields.hpp) against headers worked out
// by hand from docs/Hardware/Nvidia/ShaderIsa.md 11.1 and ShaderIsa.ProgramHeader.md: version 3 and 4, every stage, the per-patch nibbles,
// the tessellation-coordinate rule, the STORE_REQ range, the mesh geometry header, and every refusal.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSphFields.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

bool words_are(const uint32_t* header, uint32_t count, const uint32_t* expected) {
  bool same = true;
  for (uint32_t i = 0; i < count; ++i) {
    if (header[i] != expected[i]) {
      printf("  word %u: 0x%08x, expected 0x%08x\n", i, header[i], expected[i]);
      same = false;
    }
  }
  return same;
}

void test_generated_fields() {
  // Spot checks of the generator's reading of the tables.
  CHECK(sph::v3_vtg::kWords == 20 && sph::v4_ps::kWords == 32);
  CHECK(sph::v3_vtg::kShaderLocalMemoryLowSize.bit == 32 && sph::v3_vtg::kShaderLocalMemoryLowSize.width == 24);
  CHECK(sph::v3_vtg::kReservedCommonA.bit == 21 && sph::v3_vtg::kReservedCommonA.count == 5);
  CHECK(sph::v3_vtg::kTexImapS.count == 10 && sph::v3_ps::kTexImapQ.bit == 486 && sph::v3_ps::kTexImapQ.stride == 8);
  CHECK(sph::v3_ps::kReserved.bit == 610 && sph::v3_ps::kReserved.count == 30);
  CHECK(sph::v4_ps::kImapSystemValuesCExt.count == 16 && sph::v4_ps::kPaddingC.bit == 872);
  CHECK(sph::v4_vtg::kOutputTopologyTrianglestrip == 7 && sph::v3_ps::kPixelImapScreenLinear == 3);
}

void test_vertex_v3() {
  ProgramHeaderDesc d;
  d.stage = ShaderStage::Vertex;
  CHECK(d.inputs.add_range(attr::generic(0, 0), 4));
  CHECK(d.outputs.add_range(attr::kPosition, 4));
  CHECK(d.outputs.add(attr::generic(1, 0)) && d.outputs.add(attr::generic(1, 1)));
  d.local_memory_bytes = 20;
  d.crs_depth = 20;
  d.isbe_space_sharing = true;
  uint32_t header[32] = {};
  uint32_t words = 0;
  CHECK(build_program_header(gen(0x0f0), d, header, &words) == HeaderError::None && words == 20);
  uint32_t expected[20] = {};
  expected[0] = 0x06020461;   // VTG, version 3, vertex, SASS 1, ISBE sharing, DOES_LOAD_OR_STORE (Kepler with local memory)
  expected[1] = 0x20;         // local memory 20 -> 32 bytes
  expected[3] = 0x400;        // CRS: depth 20 needs 1024 bytes
  expected[4] = 0x000ff000;   // STORE_REQ_START 0xff, END 0: none
  expected[6] = 0xf;          // generic 0 xyzw read
  expected[13] = 0x0030f000;  // position xyzw (428-431) and generic 1 xy (436, 437) written
  CHECK(words_are(header, 20, expected));
  CHECK(header[20] == 0);     // nothing beyond the header

  // The same on Maxwell: no load/store bit for local memory alone (only Kepler needs it).
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::None && words == 20 && header[0] == 0x02020461);
  // Volta keeps version 3 but has no CRS stack.
  CHECK(build_program_header(gen(0x140), d, header, &words) == HeaderError::None && header[3] == 0);
}

void test_fragment_v4() {
  ProgramHeaderDesc d;
  d.stage = ShaderStage::Fragment;
  d.pixel_inputs[attr::generic(0, 0) / 4] = PixelInput::Perspective;
  d.pixel_inputs[attr::generic(0, 1) / 4] = PixelInput::Constant;
  d.pixel_inputs[(attr::kPosition + 12) / 4] = PixelInput::Perspective;
  d.pixel_inputs[attr::kFrontFace / 4] = PixelInput::Constant;   // no map bit
  d.color_outputs = 0x3f;
  d.writes_depth = true;
  d.kills_pixels = true;
  d.reads_interlock_ticket = true;
  CHECK(d.pixel_per_vertex.add(attr::generic(0, 1)));
  uint32_t header[32] = {};
  uint32_t words = 0;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && words == 32);
  uint32_t expected[32] = {};
  expected[0] = 0x0002d482;   // PS, version 4, pixel, MRT, kills pixels, SASS 1
  expected[4] = 0x000ff000;
  expected[5] = 0x80000000;   // position w (191)
  expected[6] = 0x6;          // generic 0: x perspective (2), y constant (1)
  expected[18] = 0x3f;        // RT0 RGBA, RT1 RG
  expected[19] = 0x6;         // depth (609), interlock ticket (610)
  expected[21] = 0x2;         // generic 0 y read per vertex (673)
  CHECK(words_are(header, 32, expected));

  // Version 3 refuses the version 4 pixel fields.
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::BadAttribute && words == 0);
  d.reads_interlock_ticket = false;
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::BadAttribute);   // the per-vertex read
  d.pixel_per_vertex = AttributeWords();
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::None && words == 20 && header[0] == 0x0002d462);
  // System values D are 2-bit pixel maps on version 4 only.
  d.pixel_inputs[attr::kBarycentricPerspective / 4] = PixelInput::ScreenLinear;
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::BadAttribute);
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && header[17] == (3u << 26));   // 560 + 2 * 5 = 570
  d.pixel_inputs[attr::kColor / 4] = PixelInput::Perspective;   // fixed-function colours: not handled
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::BadAttribute);
}

void test_tessellation_and_geometry() {
  ProgramHeaderDesc tcs;
  tcs.stage = ShaderStage::TessellationControl;
  tcs.per_patch_words = 0x2a;
  tcs.threads_per_input_primitive = 4;
  uint32_t header[32] = {};
  uint32_t words = 0;
  CHECK(build_program_header(gen(0x118), tcs, header, &words) == HeaderError::None);
  CHECK(header[0] == 0x00020861 && header[1] == 0x2a000000 && header[2] == 0x04000000 && header[3] == 0xa0000000 && header[4] == 0x002ff000);
  tcs.per_patch_words = 0x100;
  CHECK(build_program_header(gen(0x118), tcs, header, &words) == HeaderError::TooLarge && words == 0);

  ProgramHeaderDesc tes;
  tes.stage = ShaderStage::TessellationEvaluation;
  CHECK(build_program_header(gen(0x118), tes, header, &words) == HeaderError::None);
  CHECK(header[0] == 0x00020c61 && header[18] == 0x3000);   // the tessellation coordinate's OMAP bits 588, 589 even though only read

  ProgramHeaderDesc gs;
  gs.stage = ShaderStage::Geometry;
  gs.output_topology = 7;
  gs.max_output_vertices = 4;
  gs.stream_out_mask = 1;
  gs.threads_per_input_primitive = 2;
  gs.geometry_passthrough = true;
  CHECK(build_program_header(gen(0x164), gs, header, &words) == HeaderError::None && words == 32);
  CHECK(header[0] == 0x11021081 && header[2] == 0x02000000 && header[3] == 0x07000000 && header[4] == 0x000ff004);
  gs.output_topology = 2;
  CHECK(build_program_header(gen(0x164), gs, header, &words) == HeaderError::TooLarge);
  gs.output_topology = 1;
  gs.max_output_vertices = 1025;
  CHECK(build_program_header(gen(0x164), gs, header, &words) == HeaderError::TooLarge);

  // STORE_REQ from the attribute stores (outputs read back).
  ProgramHeaderDesc vs;
  CHECK(vs.stores.add(attr::generic(0, 0)) && vs.stores.add(attr::generic(1, 3)));
  CHECK(build_program_header(gen(0x164), vs, header, &words) == HeaderError::None && header[4] == 0x27020000);
  // System values D on version 4 only.
  ProgramHeaderDesc vd;
  CHECK(vd.inputs.add(attr::kViewportMask));
  CHECK(build_program_header(gen(0x118), vd, header, &words) == HeaderError::BadAttribute);
  CHECK(build_program_header(gen(0x164), vd, header, &words) == HeaderError::None && header[12] == (1u << 8));
  ProgramHeaderDesc colour;
  CHECK(colour.outputs.add(attr::kColor));
  CHECK(build_program_header(gen(0x164), colour, header, &words) == HeaderError::BadAttribute);
}

void test_stages_and_refusals() {
  uint32_t header[32] = {};
  uint32_t words = 7;
  ProgramHeaderDesc d;
  d.stage = ShaderStage::Compute;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::NoHeader && words == 0);
  d.stage = ShaderStage::Vertex;
  CHECK(build_program_header(gen(0x050), d, header, &words) == HeaderError::NoHeader);
  d.stage = ShaderStage::Task;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && ((header[0] >> 10) & 0xf) == 1);
  d.stage = ShaderStage::Mesh;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && ((header[0] >> 10) & 0xf) == 1);
  d.mesh_after_task = true;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && ((header[0] >> 10) & 0xf) == 3);
  d = ProgramHeaderDesc();
  d.stage = static_cast<ShaderStage>(9);
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::BadStage);
  d = ProgramHeaderDesc();
  CHECK(build_program_header(gen(0x118), d, ArrayView<uint32_t>(header, 19), &words) == HeaderError::BufferTooSmall);
  CHECK(build_program_header(gen(0x164), d, ArrayView<uint32_t>(header, 31), &words) == HeaderError::BufferTooSmall);
  d.local_memory_bytes = 0xfffff1;   // rounds to 0x1000000: beyond 24 bits
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::TooLarge);
  d.local_memory_bytes = 0xfffff0;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && header[1] == 0xfffff0);
  d.local_memory_bytes = 0;
  d.crs_depth = 65505;   // (65505 + 32) * 16 rounds to 1 MiB + 512
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::TooLarge);
  d.crs_depth = 65504;   // exactly 1 MiB
  CHECK(build_program_header(gen(0x118), d, header, &words) == HeaderError::None && header[3] == 0x100000);
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && header[3] == 0);   // version 4: no CRS field
  d.global_store = true;
  d.fp64 = true;
  d.crs_depth = 0;
  CHECK(build_program_header(gen(0x164), d, header, &words) == HeaderError::None && header[0] == (0x00020481u | (1u << 16) | (1u << 26) | (1u << 27)));

  CHECK(crs_bytes_for_depth(0) == 0 && crs_bytes_for_depth(16) == 0 && crs_bytes_for_depth(17) == 1024 && crs_bytes_for_depth(32) == 1024);
  CHECK(crs_bytes_for_depth(33) == 1536 && crs_bytes_for_depth(100) == 2560);
  CHECK(program_header_bytes(gen(0x118), ShaderStage::Vertex) == 0x50 && program_header_bytes(gen(0x164), ShaderStage::Fragment) == 0x80);
  CHECK(program_header_bytes(gen(0x164), ShaderStage::Compute) == 0 && program_header_bytes(gen(0x050), ShaderStage::Vertex) == 0);

  AttributeWords a;
  CHECK(!a.add(0x400) && !a.add(0x82) && a.empty() && a.add(0x3fc) && a.has(0xff) && !a.has(0x100));
  CHECK(!a.add_range(0x3f8, 3));

  AttributeWords primitive;
  CHECK(primitive.add(attr::kPrimitiveId));
  CHECK(build_mesh_geometry_header(gen(0x164), primitive, header, &words) == HeaderError::None && words == 32);
  CHECK(header[0] == 0x01021081 && header[2] == 0x01000000 && header[3] == 0x01000000 && header[4] == 0x000ff001 && header[13] == (1u << 8));
}

}  // namespace

int main() {
  test_generated_fields();
  test_vertex_v3();
  test_fragment_v4();
  test_tessellation_and_geometry();
  test_stages_and_refusals();
  if (g_failed) {
    printf("NvIsaProgramHeaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaProgramHeaderTest: all passed\n");
  return 0;
}
