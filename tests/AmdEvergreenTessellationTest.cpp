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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.12: VGT_TF_PARAM (with the clockwise inversion), the LDS layout with and without a
// hull shader, VGT_LS_HS_CONFIG, SQ_LDS_ALLOC and its wavefronts, the LDS-info constant buffer, the per-draw register writes and the
// refusals. Expected values were worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTessellation.hpp"

using namespace hardware::amd_evergreen;
using namespace hardware::amd_evergreen::tessellation;
using hardware::amd_radeon::Family;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

Patch hull_patch() {
  Patch p;
  p.input_control_points = 3;
  p.ls_outputs = 2;
  p.hull_shader = true;
  p.output_control_points = 4;
  p.hs_vertex_outputs = 3;
  p.hs_patch_outputs = 2;
  return p;
}

void tf_params() {
  CHECK(tf_param(Domain::Triangles, Partitioning::FractionalOdd, false, false) == 0x49);   // TRIANGLE_CW for the default order
  CHECK(tf_param(Domain::Triangles, Partitioning::FractionalOdd, false, true) == 0x69);    // clockwise -> TRIANGLE_CCW
  CHECK(tf_param(Domain::Isolines, Partitioning::Integer, false, true) == 0x20);           // lines
  CHECK(tf_param(Domain::Quads, Partitioning::PowerOfTwo, true, false) == 0x06);           // point mode
  CHECK(tf_param(Domain::Quads, Partitioning::FractionalEven, false, false) == 0x4E);
}

void layouts() {
  LdsLayout l;
  CHECK(lds_layout(hull_patch(), &l) == Error::Ok);
  CHECK(l.input_vertex_size == 32 && l.input_patch_size == 96 && l.input_control_points == 3 && l.output_control_points == 4);
  CHECK(l.output_vertex_size == 48 && l.output_patch_size == 224 && l.output_patch0_offset == 96 && l.patch_data_offset == 288);
  CHECK(l.lds_size == 320);
  CHECK(ls_hs_config(l, 1) == 0x10301);

  Patch two = hull_patch();
  two.patches = 2;
  CHECK(lds_layout(two, &l) == Error::Ok);
  CHECK(l.output_patch0_offset == 192 && l.patch_data_offset == 384 && l.lds_size == 192 + 448);

  // Without a hull shader the inputs pass through and the per-patch part holds the two level vectors.
  Patch pass;
  pass.input_control_points = 4;
  pass.ls_outputs = 3;
  pass.output_control_points = 9;   // ignored
  CHECK(lds_layout(pass, &l) == Error::Ok);
  CHECK(l.output_control_points == 4 && l.output_vertex_size == 48 && l.output_patch_size == 224);
  CHECK(l.output_patch0_offset == 0 && l.patch_data_offset == 192 && l.lds_size == 224);
  CHECK(ls_hs_config(l, 1) == (1u | (4u << 8) | (4u << 14)));

  LdsLayout untouched;
  untouched.lds_size = 77;
  Patch p = hull_patch();
  p.input_control_points = 0;
  CHECK(lds_layout(p, &untouched) == Error::BadControlPoints);
  p = hull_patch();
  p.output_control_points = 33;
  CHECK(lds_layout(p, &untouched) == Error::BadControlPoints);
  p = hull_patch();
  p.patches = 0;
  CHECK(lds_layout(p, &untouched) == Error::BadPatches);
  p.patches = 256;
  CHECK(lds_layout(p, &untouched) == Error::BadPatches);
  p = hull_patch();
  p.ls_outputs = 33;
  CHECK(lds_layout(p, &untouched) == Error::BadOutputs);
  p = hull_patch();
  p.input_control_points = 32, p.ls_outputs = 32;   // 16 KiB of inputs alone: past SQ_LDS_ALLOC's 14 bits
  CHECK(lds_layout(p, &untouched) == Error::LdsTooLarge);
  CHECK(untouched.lds_size == 77);
}

void allocation() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const uint32_t pipes = cypress.config().max_pipes;
  CHECK(pipes != 0);
  CHECK(hs_wavefronts(cypress, 1, 4) == 1);
  CHECK(hs_wavefronts(cypress, 1, 16 * pipes + 1) == 2 || 16 * pipes + 1 > 32);
  CHECK(hs_wavefronts(cypress, 255, 32) == (255u * 32 + 16 * pipes - 1) / (16 * pipes));
  LdsLayout l;
  CHECK(lds_layout(hull_patch(), &l) == Error::Ok);
  uint32_t value = 0;
  CHECK(sq_lds_alloc(cypress, l, 1, &value) == Error::Ok && value == (320u | (1u << 14)));
  CHECK(sq_lds_alloc(cypress, l, 0, &value) == Error::BadPatches);
  l.lds_size = 1u << 14;
  CHECK(sq_lds_alloc(cypress, l, 1, &value) == Error::LdsTooLarge);
}

void lds_info() {
  CHECK(modulo_reciprocal(3) == 0x55555556u);
  CHECK(modulo_reciprocal(0xFFFFFFFFu) == 0);
  CHECK(modulo_reciprocal(0) == 0);
  LdsLayout l;
  CHECK(lds_layout(hull_patch(), &l) == Error::Ok);
  VertexInfo v;
  v.vertex_id_base = 5, v.instance_base = 6, v.vertex_base = 7, v.draw_id = 8, v.primitive_id_modulo = 3;
  uint32_t out[kLdsInfoDwords] = {};
  CHECK(build_lds_info(l, v, ArrayView<uint32_t>(out, kLdsInfoDwords)));
  const uint32_t want[kLdsInfoDwords] = {96, 32, 3, 4, 224, 48, 96, 288, 5, 6, 7, 8, 3, 0x55555556u};
  bool same = true;
  for (uint32_t i = 0; i < kLdsInfoDwords; ++i) same &= out[i] == want[i];
  CHECK(same);
  CHECK(!build_lds_info(l, v, ArrayView<uint32_t>(out, kLdsInfoDwords - 1)));
}

void draws() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  Draw d;
  d.patch = hull_patch();
  d.domain = Domain::Triangles;
  d.partitioning = Partitioning::FractionalOdd;
  StateWrites w;
  LdsLayout l;
  CHECK(build_draw_state(cypress, d, &l, &w) == Error::Ok);
  CHECK(w.count() == 5 && l.lds_size == 320);
  uint32_t value = 0;
  CHECK(w.find(0x28B54, &value) && value == 0x45);   // LS on, HS on, VS = domain shader
  CHECK(w.find(0x28AB8, &value) && value == 1);
  CHECK(w.find(0x28B6C, &value) && value == 0x49);
  CHECK(w.find(0x28B58, &value) && value == 0x10301);
  CHECK(w.find(0x288E8, &value) && value == 0x4140);

  d.geometry_shader = true;
  StateWrites g;
  CHECK(build_draw_state(cypress, d, &l, &g) == Error::Ok);
  CHECK(g.find(0x28B54, &value) && value == (1u | 4u | (1u << 3) | (1u << 5) | (2u << 6)));   // ES = domain shader, GS, copy VS

  Draw bad = d;
  bad.patch.input_control_points = 0;
  StateWrites none;
  LdsLayout kept;
  kept.lds_size = 9;
  CHECK(build_draw_state(cypress, bad, &kept, &none) == Error::BadControlPoints);
  bad = d;
  bad.domain = static_cast<Domain>(3);
  CHECK(build_draw_state(cypress, bad, &kept, &none) == Error::BadShape);
  CHECK(none.count() == 0 && kept.lds_size == 9);

  StateWrites plain;
  CHECK(build_plain_draw_state(false, &plain));
  CHECK(plain.find(0x28B54, &value) && value == 0);
  CHECK(plain.find(0x28AB8, &value) && value == 0);
  CHECK(plain.find(0x288E8, &value) && value == 0);
  StateWrites gs;
  CHECK(build_plain_draw_state(true, &gs));
  CHECK(gs.find(0x28B54, &value) && value == 0xB0);
  CHECK(gs.find(0x28AB8, &value) && value == 1);

  StateWrites full;
  for (uint32_t i = 0; i < StateWrites::kCapacity - 2; ++i) full.add(0x28000, 0);
  CHECK(build_draw_state(cypress, d, &l, &full) == Error::NoRoom);
}

}  // namespace

int main() {
  tf_params();
  layouts();
  allocation();
  lds_info();
  draws();
  if (g_failed != 0) {
    printf("AmdEvergreenTessellationTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenTessellationTest: all checks passed\n");
  return 0;
}
