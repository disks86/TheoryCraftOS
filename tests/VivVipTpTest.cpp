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

// Host test of the TP operations (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTp, VipNpu.md 11.7 and 11.8): every field of
// the transpose, detranspose, reshuffle, pad and lookup-table descriptors against the document's tables for square shapes, the core
// counts and splits, the unpacker against the packer, the job starts of a plan, every refusal, and every operation run on the TP model
// of tests/FakeVivVipEngine.hpp (descriptors packed, one run per core) against a CPU reference over many shapes, paddings and core counts,
// square and not.
#include <stdio.h>
#include <string.h>
#include <cmath>
#include <vector>
#include "FakeVivVipEngine.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTp.hpp"

using namespace hardware;
using namespace hardware::viv_vip;
using hardware::viv_gc::VivGcCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

uint32_t g_seed = 0x5EED1234;
uint32_t next_random() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}
uint32_t bits_of(float f) { return __builtin_bit_cast(uint32_t, f); }

constexpr uint32_t kBase = 0x10000000;
constexpr uint32_t kInput = kBase, kOutput = kBase + 0x100000, kTable = kBase + 0x200000, kDescriptors = kBase + 0x210000;

// Packs the plan, runs every descriptor on the model and returns the output bytes (`out_bytes` from kOutput, filled with 0xEE first so
// that an element never written shows).
bool run_plan(const VivVipTpPlan& plan, const std::vector<uint8_t>& input, uint32_t out_bytes, std::vector<uint8_t>* output,
              const std::vector<uint32_t>* table = nullptr, bool bf16 = false, uint64_t* elements = nullptr) {
  vivvipmodel::DeviceMemory memory;
  memory.base = kBase;
  memory.bytes.assign(0x220000, 0);
  memcpy(memory.at(kInput), input.data(), input.size());
  memset(memory.at(kOutput), 0xEE, out_bytes);
  if (table) memcpy(memory.at(kTable), table->data(), table->size() * 4);
  std::vector<uint32_t> words(plan.cores * kTpDescriptorWords);
  if (!pack_tp_plan(plan, ArrayView<uint32_t>(words.data(), words.size())).ok) {
    printf("pack failed\n");
    return false;
  }
  vivvipmodel::TpCore core;
  core.bf16_layout = bf16;
  uint64_t total = 0;
  for (uint32_t j = 0; j < plan.cores; ++j) {
    if (!core.run(words.data() + j * kTpDescriptorWords, kTpDescriptorWords, memory)) {
      printf("model: core %u: %s\n", j, core.error.c_str());
      return false;
    }
    total += core.elements;
  }
  if (elements) *elements = total;
  output->assign(memory.at(kOutput), memory.at(kOutput) + out_bytes);
  return true;
}

std::vector<uint8_t> random_bytes(uint32_t n) {
  std::vector<uint8_t> v(n);
  for (uint8_t& b : v) b = static_cast<uint8_t>(next_random());
  return v;
}

// --- transpose and detranspose

void test_transpose_fields() {
  // 11.7's table, H = W = 5, C = 3.
  VivVipTpPlan plan;
  CHECK(plan_transpose(5, 5, 3, 17, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 1);
  CHECK(!plan.marks_unk03950);
  const VivVipTpDescriptor& d = plan.descriptors[0];
  CHECK_EQ(d.in_x_size, 3); CHECK_EQ(d.in_y_size, 5); CHECK_EQ(d.in_z_size, 5);
  CHECK_EQ(d.in_stride, 3); CHECK_EQ(d.in_slice, 15);
  CHECK_EQ(d.in_window_x_start, 0); CHECK_EQ(d.in_window_y_start, 0);
  CHECK_EQ(d.in_window_x_end, 2); CHECK_EQ(d.in_window_y_end, 4);
  CHECK_EQ(d.in_tile_x_size, 1); CHECK_EQ(d.in_tile_x_inc, 1);
  CHECK_EQ(d.in_tile_y_size, 5); CHECK_EQ(d.in_tile_y_inc, 5);
  CHECK_EQ(d.out_loop_count[0], 5); CHECK_EQ(d.out_loop_inc[0], 1);
  CHECK_EQ(d.out_loop_count[1], 3); CHECK_EQ(d.out_loop_inc[1], 25);
  CHECK_EQ(d.out_loop_count[2], 5); CHECK_EQ(d.out_loop_inc[2], 5);
  CHECK_EQ(d.out_loop_count[3], 1); CHECK_EQ(d.out_loop_count[4], 1); CHECK_EQ(d.out_loop_count[5], 1);
  CHECK_EQ(d.out_loop_inc[6], 0);
  CHECK_EQ(d.in_zp, 17); CHECK_EQ(d.out_zp, 17);
  // The 11.7 defaults.
  CHECK(d.in_image_global_mem && d.alu_i2f && d.alu_f2i && d.out_image_global_mem && d.last);
  CHECK_EQ(d.flat_rounding_mode, 1); CHECK_EQ(d.integer_rounding_mode, 1);
  CHECK_EQ(d.in_circular_end, kNoCircularBufferEnd); CHECK_EQ(d.out_circular_end, kNoCircularBufferEnd);
  CHECK(!d.no_flush);
  CHECK_EQ(d.in_address, kInput); CHECK_EQ(d.out_address, kOutput);
}

void test_detranspose_fields() {
  // 11.7's table, H = W = 4, C = 6 (Mesa's values; this unit's roles agree for square images).
  VivVipTpPlan plan;
  CHECK(plan_detranspose(4, 4, 6, 9, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 1);
  const VivVipTpDescriptor& d = plan.descriptors[0];
  CHECK_EQ(d.in_x_size, 4); CHECK_EQ(d.in_y_size, 4); CHECK_EQ(d.in_z_size, 6);
  CHECK_EQ(d.in_stride, 4); CHECK_EQ(d.in_slice, 16);
  CHECK_EQ(d.in_window_x_end, 3); CHECK_EQ(d.in_window_y_end, 3);
  CHECK_EQ(d.in_tile_y_size, 1); CHECK_EQ(d.in_tile_y_inc, 1);
  CHECK_EQ(d.out_loop_count[0], 4); CHECK_EQ(d.out_loop_inc[0], 6);
  CHECK_EQ(d.out_loop_count[1], 1); CHECK_EQ(d.out_loop_inc[1], 0);
  CHECK_EQ(d.out_loop_count[2], 4); CHECK_EQ(d.out_loop_inc[2], 24);
  CHECK_EQ(d.out_loop_count[3], 6); CHECK_EQ(d.out_loop_inc[3], 1);
  CHECK_EQ(d.out_loop_inc[4], 96);
  CHECK_EQ(d.in_zp, 9); CHECK_EQ(d.out_zp, 9);
}

void test_transpose_model() {
  uint32_t runs = 0;
  static constexpr uint32_t kShapes[][3] = {{1, 1, 1}, {4, 4, 3}, {6, 4, 3}, {4, 6, 3}, {7, 3, 5}, {3, 9, 1}, {1, 17, 8}, {13, 2, 2},
                                            {16, 16, 16}, {5, 11, 70}};
  for (const auto& shape : kShapes) {
    const uint32_t h = shape[0], w = shape[1], c = shape[2], n = h * w * c;
    const std::vector<uint8_t> nhwc = random_bytes(n);
    VivVipTpPlan plan;
    CHECK(plan_transpose(h, w, c, 128, kInput, kOutput, &plan) == TpError::None);
    std::vector<uint8_t> planar;
    if (!run_plan(plan, nhwc, n, &planar)) { ++g_failed; continue; }
    bool same = true;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x)
        for (uint32_t z = 0; z < c; ++z) same = same && planar[(z * h + y) * w + x] == nhwc[(y * w + x) * c + z];
    CHECK(same);
    // And back.
    CHECK(plan_detranspose(h, w, c, 128, kInput, kOutput, &plan) == TpError::None);
    std::vector<uint8_t> back;
    if (!run_plan(plan, planar, n, &back)) { ++g_failed; continue; }
    CHECK(back == nhwc);
    ++runs;
  }
  CHECK_EQ(runs, sizeof(kShapes) / sizeof(kShapes[0]));
}

// --- reshuffle

uint8_t reshuffle_reference(const VivVipReshuffle& s, const std::vector<uint8_t>& in, uint8_t zp, uint32_t plane, uint32_t oy, uint32_t ox) {
  const uint32_t c = plane / 4, px = plane & 1, py = (plane >> 1) & 1;
  const int64_t y = 2 * static_cast<int64_t>(oy) + py - s.pad_y, x = 2 * static_cast<int64_t>(ox) + px - s.pad_x;
  if (y < 0 || x < 0 || y >= s.y || x >= s.x) return zp;
  return in[(c * s.y + y) * s.x + x];
}

void test_reshuffle_rules() {
  // Core counts (11.7).
  VivVipReshuffle s;
  s.x = 224, s.y = 224, s.channels = 3;
  CHECK_EQ(reshuffle_core_count(s, 4), 1);
  s.x = 320;
  CHECK_EQ(reshuffle_core_count(s, 4), 1);
  s.x = 300;
  CHECK_EQ(reshuffle_core_count(s, 4), 4);
  s.x = 8, s.channels = 1;
  CHECK_EQ(reshuffle_core_count(s, 4), 1);
  s.x = 9;
  CHECK_EQ(reshuffle_core_count(s, 4), 4);
  s.x = 4, s.channels = 2;
  CHECK_EQ(reshuffle_core_count(s, 4), 4);
  // Split dimensions: C < X' splits X; otherwise the largest of X', Y', C.
  s.out_x = 10, s.out_y = 20, s.channels = 4;
  CHECK_EQ(reshuffle_split_dimension(s), 0);
  s.channels = 10;
  CHECK_EQ(reshuffle_split_dimension(s), 1);
  s.channels = 30;
  CHECK_EQ(reshuffle_split_dimension(s), 2);
  s.out_y = 5, s.channels = 10;
  CHECK_EQ(reshuffle_split_dimension(s), 0);
  // Mesa's extents and pads.
  uint32_t extent = 0, pad = 0;
  reshuffle_extent(10, 3, true, &extent, &pad);
  CHECK_EQ(extent, 6); CHECK_EQ(pad, 0);
  reshuffle_extent(11, 3, true, &extent, &pad);
  CHECK_EQ(extent, 7); CHECK_EQ(pad, 1);
  reshuffle_extent(11, 5, true, &extent, &pad);
  CHECK_EQ(extent, 8); CHECK_EQ(pad, 2);
  reshuffle_extent(11, 3, false, &extent, &pad);
  CHECK_EQ(extent, 6); CHECK_EQ(pad, 0);
}

void test_reshuffle_fields() {
  // X = Y = 11, C = 2, 3x3 "same": X' = Y' = 7, pad 1; C < X' splits X over 3 cores: outputs 3, 2, 2; inputs 5, 4, 2.
  VivVipReshuffle s;
  s.x = s.y = 11, s.channels = 2;
  reshuffle_extent(11, 3, true, &s.out_x, &s.pad_x);
  reshuffle_extent(11, 3, true, &s.out_y, &s.pad_y);
  VivVipTpPlan plan;
  CHECK(plan_reshuffle(s, 5, 3, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 3);
  CHECK(!plan.marks_unk03950);
  static constexpr uint32_t kOut[3] = {3, 2, 2}, kIn[3] = {5, 4, 2}, kInBase[3] = {0, 5, 9}, kOutBase[3] = {0, 3, 5};
  for (uint32_t j = 0; j < 3; ++j) {
    const VivVipTpDescriptor& d = plan.descriptors[j];
    CHECK_EQ(d.in_x_size, kIn[j]); CHECK_EQ(d.in_y_size, 11); CHECK_EQ(d.in_z_size, 2);
    CHECK_EQ(d.in_stride, 11); CHECK_EQ(d.in_slice, 121);
    CHECK_EQ(static_cast<uint32_t>(d.in_window_x_start), j == 0 ? 0xFFFFFFFFu : 0);
    CHECK_EQ(d.in_window_y_start, -1);
    CHECK_EQ(d.in_window_x_end, 2 * kOut[j] - 1 - (j == 0));
    CHECK_EQ(d.in_window_y_end, 12);
    CHECK_EQ(d.in_tile_x_size, 2 * kOut[j]); CHECK_EQ(d.in_tile_x_inc, 2 * kOut[j]);
    CHECK_EQ(d.in_tile_y_size, 14); CHECK_EQ(d.in_tile_y_inc, 14);
    CHECK_EQ(d.out_loop_count[0], 2); CHECK_EQ(d.out_loop_inc[0], 49);
    CHECK_EQ(d.out_loop_count[1], kOut[j]); CHECK_EQ(d.out_loop_inc[1], 1);
    CHECK_EQ(d.out_loop_count[2], 2); CHECK_EQ(d.out_loop_inc[2], 98);
    CHECK_EQ(d.out_loop_count[3], 7); CHECK_EQ(d.out_loop_inc[3], 7);
    CHECK_EQ(d.out_loop_inc[6], 196);
    CHECK(d.out_loop_1_reset && d.out_loop_3_reset && !d.out_loop_2_reset);
    CHECK_EQ(d.in_address, kInput + kInBase[j]);
    CHECK_EQ(d.out_address, kOutput + kOutBase[j]);
    CHECK_EQ(d.no_flush, j < 2);
  }
}

void test_reshuffle_model() {
  uint32_t runs = 0, split_seen[3] = {0, 0, 0}, multi = 0;
  for (uint32_t trial = 0; trial < 400; ++trial) {
    VivVipReshuffle s;
    s.x = 1 + next_random() % 24;
    s.y = 1 + next_random() % 24;
    s.channels = 1 + next_random() % 12;
    const uint32_t kernel = 1 + next_random() % 5;
    const bool same = next_random() & 1;
    reshuffle_extent(s.x, kernel, same, &s.out_x, &s.pad_x);
    reshuffle_extent(s.y, kernel, same, &s.out_y, &s.pad_y);
    const uint32_t tp_cores = 1 + next_random() % 6;
    const uint8_t zp = static_cast<uint8_t>(next_random());
    const std::vector<uint8_t> in = random_bytes(s.x * s.y * s.channels);
    VivVipTpPlan plan;
    const TpError e = plan_reshuffle(s, zp, tp_cores, kInput, kOutput, &plan);
    if (e != TpError::None) {
      printf("reshuffle %ux%ux%u k%u: %s\n", s.x, s.y, s.channels, kernel, tp_error_name(e));
      ++g_failed;
      continue;
    }
    ++split_seen[reshuffle_split_dimension(s)];
    multi += plan.cores > 1;
    const uint32_t out_bytes = 4 * s.channels * s.out_x * s.out_y;
    std::vector<uint8_t> out;
    uint64_t elements = 0;
    if (!run_plan(plan, in, out_bytes, &out, nullptr, false, &elements)) { ++g_failed; continue; }
    bool same_bytes = true;
    for (uint32_t p = 0; p < 4 * s.channels; ++p)
      for (uint32_t oy = 0; oy < s.out_y; ++oy)
        for (uint32_t ox = 0; ox < s.out_x; ++ox)
          same_bytes = same_bytes && out[(p * s.out_y + oy) * s.out_x + ox] == reshuffle_reference(s, in, zp, p, oy, ox);
    if (!same_bytes) printf("reshuffle %ux%ux%u k%u same %d cores %u: wrong output\n", s.x, s.y, s.channels, kernel, same, plan.cores);
    CHECK(same_bytes);
    // Every output element written exactly once.
    CHECK_EQ(elements, out_bytes);
    ++runs;
  }
  printf("  reshuffle: %u runs, splits X %u Y %u C %u, %u on several cores\n", runs, split_seen[0], split_seen[1], split_seen[2], multi);
  CHECK(split_seen[0] && split_seen[1] && split_seen[2] && multi);
}

// --- pad

void test_pad_fields() {
  // Planar 6 x 6 x 8 (X = W, Y = H, Z = C) on 3 cores, padding 1/2 on H, 2/1 on W, 1/3 on C.
  VivVipPadding p;
  p.top = 1, p.bottom = 2, p.left = 2, p.right = 1, p.front = 1, p.back = 3;
  VivVipTpPlan plan;
  CHECK(plan_pad(TpLayout::Planar, 6, 6, 8, p, 3, 4, 3, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 3);
  CHECK(plan.marks_unk03950);
  static constexpr uint32_t kPlanes[3] = {3, 3, 2};
  const uint32_t plane_out = 9 * 9;
  static constexpr uint32_t kOutBase[3] = {0, 4 * 81, 7 * 81};
  for (uint32_t j = 0; j < 3; ++j) {
    const VivVipTpDescriptor& d = plan.descriptors[j];
    CHECK_EQ(d.in_x_size, 6); CHECK_EQ(d.in_y_size, 6); CHECK_EQ(d.in_z_size, kPlanes[j]);
    CHECK_EQ(d.in_stride, 6); CHECK_EQ(d.in_slice, 36);
    CHECK_EQ(d.in_window_x_start, -2); CHECK_EQ(d.in_window_y_start, -1);
    CHECK_EQ(d.in_window_x_end, 6); CHECK_EQ(d.in_window_y_end, 7);
    CHECK_EQ(d.in_window_z_start_overfetch, j == 0 ? 1 : 0);
    CHECK_EQ(d.in_window_z_end_overfetch, j == 2 ? 3 : 0);
    CHECK_EQ(d.in_tile_x_size, 9); CHECK_EQ(d.in_tile_x_inc, 9); CHECK_EQ(d.in_tile_y_size, 9); CHECK_EQ(d.in_tile_y_inc, 9);
    CHECK_EQ(d.out_loop_count[0], 1); CHECK_EQ(d.out_loop_inc[0], 0);
    CHECK_EQ(d.out_loop_count[1], 9); CHECK_EQ(d.out_loop_inc[1], 1);
    CHECK_EQ(d.out_loop_count[2], 9); CHECK_EQ(d.out_loop_inc[2], 9);
    CHECK_EQ(d.out_loop_count[3], 1); CHECK_EQ(d.out_loop_inc[3], 0);
    CHECK_EQ(d.out_loop_inc[6], plane_out);
    CHECK_EQ(d.in_zp, 3); CHECK_EQ(d.out_zp, 4); CHECK_EQ(d.border_const, 0);
    CHECK_EQ(d.no_flush, j < 2);
    CHECK_EQ(d.in_address, kInput + 36 * (j * 3));
    CHECK_EQ(d.out_address, kOutput + kOutBase[j]);
  }
  // 1 wide (TensorFlow Lite H = 1): one core.
  CHECK(plan_pad(TpLayout::Planar, 1, 6, 8, VivVipPadding{}, 0, 0, 4, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 1);
  // Never more cores than planes.
  CHECK(plan_pad(TpLayout::Planar, 5, 6, 2, VivVipPadding{}, 0, 0, 4, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 2);
}

void test_pad_model() {
  uint32_t runs = 0;
  for (uint32_t trial = 0; trial < 300; ++trial) {
    const TpLayout layout = (trial & 1) ? TpLayout::Nhwc : TpLayout::Planar;
    const uint32_t h = 1 + next_random() % 9, w = 1 + next_random() % 9, c = 1 + next_random() % 9;
    VivVipPadding p;
    p.top = next_random() % 4, p.bottom = next_random() % 4, p.left = next_random() % 4, p.right = next_random() % 4;
    p.front = next_random() % 4, p.back = next_random() % 4;
    const uint32_t tp_cores = 1 + next_random() % 6;
    const uint8_t zp = static_cast<uint8_t>(next_random());
    const std::vector<uint8_t> in = random_bytes(h * w * c);
    VivVipTpPlan plan;
    const TpError e = plan_pad(layout, h, w, c, p, zp, zp, tp_cores, kInput, kOutput, &plan);
    if (e != TpError::None) { printf("pad: %s\n", tp_error_name(e)); ++g_failed; continue; }
    const uint32_t oh = h + p.top + p.bottom, ow = w + p.left + p.right, oc = c + p.front + p.back;
    std::vector<uint8_t> out;
    if (!run_plan(plan, in, oh * ow * oc, &out)) { ++g_failed; continue; }
    bool same = true;
    for (uint32_t y = 0; y < oh; ++y)
      for (uint32_t x = 0; x < ow; ++x)
        for (uint32_t z = 0; z < oc; ++z) {
          const int64_t iy = static_cast<int64_t>(y) - p.top, ix = static_cast<int64_t>(x) - p.left, iz = static_cast<int64_t>(z) - p.front;
          const bool inside = iy >= 0 && ix >= 0 && iz >= 0 && iy < h && ix < w && iz < c;
          uint8_t expected = zp;
          if (inside) expected = layout == TpLayout::Planar ? in[(iz * h + iy) * w + ix] : in[(iy * w + ix) * c + iz];
          const uint32_t at = layout == TpLayout::Planar ? (z * oh + y) * ow + x : (y * ow + x) * oc + z;
          same = same && out[at] == expected;
        }
    if (!same) printf("pad %s %ux%ux%u cores %u: wrong output\n", layout == TpLayout::Planar ? "planar" : "nhwc", h, w, c, plan.cores);
    CHECK(same);
    ++runs;
  }
  CHECK_EQ(runs, 300);
  // Zero points that differ: the interior moves by out - in, the border is the output zero point.
  VivVipTpPlan plan;
  VivVipPadding p;
  p.left = 1;
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 1, p, 10, 20, 1, kInput, kOutput, &plan) == TpError::None);
  std::vector<uint8_t> out;
  CHECK(run_plan(plan, {10, 11, 250, 0}, 6, &out));
  const std::vector<uint8_t> expected = {20, 20, 21, 20, 255, 10};
  CHECK(out == expected);
}

// --- lookup-table operations

double reference_lut(LutKind kind, int32_t q, double in_scale) {
  const double real = in_scale * q;
  switch (kind) {
    case LutKind::Relu: return real > 0 ? real : 0;
    case LutKind::Absolute: return real < 0 ? -real : real;
    case LutKind::Logistic: return 1.0 / (1.0 + std::exp(-real));
  }
  return 0;
}

void test_lut_fields() {
  // H = 8, W = 20, C = 70 on 3 cores: planes 3, 3, 2.
  VivVipTpPlan plan;
  NpuQuantization in{bits_of(0.05f), 100}, out{bits_of(0.1f), 3};
  CHECK(plan_lut(LutKind::Relu, 8, 20, 70, in, out, 3, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 3);
  CHECK(plan.marks_unk03950);
  TpOutputScale scale;
  CHECK(tp_output_scale(LutKind::Relu, in.scale_bits, out.scale_bits, &scale));
  static constexpr uint32_t kPlanes[3] = {3, 3, 2};
  for (uint32_t j = 0; j < 3; ++j) {
    const VivVipTpDescriptor& d = plan.descriptors[j];
    CHECK_EQ(d.in_x_size, 70); CHECK_EQ(d.in_y_size, 20); CHECK_EQ(d.in_z_size, kPlanes[j]);
    CHECK_EQ(d.in_stride, 70); CHECK_EQ(d.in_slice, 1400);
    CHECK_EQ(d.in_window_x_end, 69); CHECK_EQ(d.in_window_y_end, 19);
    CHECK_EQ(d.in_tile_x_size, 64); CHECK_EQ(d.in_tile_x_inc, 64); CHECK_EQ(d.in_tile_y_size, 16); CHECK_EQ(d.in_tile_y_inc, 16);
    CHECK(d.alu_pwl && d.alu_load_pwl_lut && d.alu_load_pwl_lut_global_mem && d.alu_pwl_sign_support);
    CHECK_EQ(d.alu_load_pwl_lut_address, kTable);
    CHECK_EQ(d.out_loop_count[0], 1); CHECK_EQ(d.out_loop_inc[0], 0);
    CHECK_EQ(d.out_loop_count[1], 0); CHECK_EQ(d.out_loop_inc[1], 1);
    CHECK_EQ(d.out_loop_count[2], 0); CHECK_EQ(d.out_loop_inc[2], 70);
    CHECK_EQ(d.out_loop_count[3], 2); CHECK_EQ(d.out_loop_inc[3], 64);
    CHECK_EQ(d.out_loop_count[4], 2); CHECK_EQ(d.out_loop_inc[4], 70 * 16);
    CHECK_EQ(d.out_loop_inc[6], 1400);
    CHECK(d.out_loop_1_reset && d.out_loop_2_reset && !d.out_loop_3_reset);
    CHECK_EQ(d.in_zp, 100); CHECK_EQ(d.out_zp, 3);
    CHECK_EQ(d.alu_output_post_multiplier, scale.multiplier);
    CHECK_EQ(d.alu_output_postshift, scale.shift);
    CHECK_EQ(d.in_address, kInput + 1400 * 3 * j);
    CHECK_EQ(d.out_address, kOutput + 1400 * 3 * j);
    CHECK_EQ(d.no_flush, j < 2);
  }
  // Narrower than 6: one core for ReLU and logistic, not for absolute value.
  CHECK(plan_lut(LutKind::Relu, 5, 20, 70, in, out, 3, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 1);
  CHECK(plan_lut(LutKind::Logistic, 5, 20, 70, in, out, 3, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 1);
  CHECK(plan_lut(LutKind::Absolute, 5, 20, 70, in, out, 3, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 3);
  CHECK(plan_lut(LutKind::Absolute, 2, 20, 70, in, out, 3, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 2);
  // Table sizes.
  VivVipChip chip;
  chip.tp_bfloat16 = true;
  CHECK_EQ(lut_words(LutKind::Logistic, chip), kLutBf16Words);
  CHECK_EQ(lut_words(LutKind::Relu, chip), kLutEntries);
  chip.tp_bfloat16 = false;
  CHECK_EQ(lut_words(LutKind::Logistic, chip), kLutEntries);
}

void test_lut_model() {
  static constexpr LutKind kKinds[3] = {LutKind::Relu, LutKind::Absolute, LutKind::Logistic};
  uint32_t runs = 0, off_by_one = 0, values = 0;
  for (uint32_t trial = 0; trial < 90; ++trial) {
    const LutKind kind = kKinds[trial % 3];
    const bool bf16 = kind == LutKind::Logistic && (trial / 3) % 2;
    const uint32_t h = 1 + next_random() % 9, w = 1 + next_random() % 40, c = 1 + next_random() % 140;
    const float in_scale = 0.01f + (next_random() % 1000) / 4000.0f;
    // Logistic around the usual 1/256 (1 / out_scale near 256: a negative shift), the others from in / out = 4 to 1/3.
    const float out_scale = kind == LutKind::Logistic ? 1.0f / 256.0f + (next_random() % 100) / 25600.0f
                                                      : in_scale * (0.25f + (next_random() % 100) / 36.0f);
    NpuQuantization in{bits_of(in_scale), static_cast<uint8_t>(next_random())};
    NpuQuantization out{bits_of(out_scale), static_cast<uint8_t>(kind == LutKind::Logistic ? 0 : next_random() % 64)};
    std::vector<uint32_t> table(bf16 ? kLutBf16Words : kLutEntries);
    CHECK(build_lut(kind, in.scale_bits, bf16, ArrayView<uint32_t>(table.data(), table.size())));
    const uint32_t tp_cores = 1 + next_random() % 6;
    VivVipTpPlan plan;
    const TpError e = plan_lut(kind, h, w, c, in, out, tp_cores, kTable, kInput, kOutput, &plan);
    if (e != TpError::None) { printf("lut: %s\n", tp_error_name(e)); ++g_failed; continue; }
    const std::vector<uint8_t> input = random_bytes(h * w * c);
    std::vector<uint8_t> output;
    uint64_t elements = 0;
    if (!run_plan(plan, input, h * w * c, &output, &table, bf16, &elements)) { ++g_failed; continue; }
    CHECK_EQ(elements, h * w * c);
    bool within = true;
    for (uint32_t i = 0; i < input.size(); ++i) {
      const double real = reference_lut(kind, static_cast<int32_t>(input[i]) - in.zero_point, in_scale);
      const double q = real / out_scale + out.zero_point;
      const int64_t expected = std::max<int64_t>(0, std::min<int64_t>(255, static_cast<int64_t>(std::floor(q + 0.5))));
      const int64_t diff = static_cast<int64_t>(output[i]) - expected;
      off_by_one += diff != 0;
      ++values;
      if (diff < -1 || diff > 1) {
        if (within) printf("lut kind %d: value %u -> %u, expected %lld\n", static_cast<int>(kind), input[i], output[i], static_cast<long long>(expected));
        within = false;
      }
    }
    CHECK(within);
    ++runs;
  }
  printf("  lookup tables: %u runs, %u of %u values one step away\n", runs, off_by_one, values);
  CHECK_EQ(runs, 90);
}

// --- packing, the job starts, the unpacker

void test_unpack_round_trip() {
  for (uint32_t trial = 0; trial < 200; ++trial) {
    VivVipTpDescriptor d;
    d.in_x_size = next_random() & 0xFFFF;
    d.in_y_size = next_random() & 0xFFFF;
    d.in_z_size = next_random() & 0xFFFF;
    d.in_stride = next_random() & 0xFFFF;
    d.in_slice = next_random() * 977u;
    d.in_window_x_start = static_cast<int32_t>(next_random() % 65536) - 32768;
    d.in_window_y_start = static_cast<int32_t>(next_random() % 65536) - 32768;
    d.in_window_x_end = static_cast<int32_t>(next_random() % 65536) - 32768;
    d.in_window_y_end = static_cast<int32_t>(next_random() % 65536) - 32768;
    d.in_tile_sequence = next_random() & 3;
    d.alu_pwl = next_random() & 1;
    d.alu_horz_proc_count = next_random() & 0x3F;
    d.in_tile_x_size = next_random() & 0xFFFF;
    d.in_tile_y_inc = next_random() & 0xFFFF;
    d.in_address = next_random() * 131u;
    d.out_address = next_random() * 257u;
    d.alu_load_pwl_lut_address = next_random() * 61u;
    d.out_loop_1_reset = next_random() & 1;
    d.out_loop_3_reset = next_random() & 1;
    d.in_window_z_start_overfetch = next_random() & 3;
    d.in_window_z_end_overfetch = next_random() & 3;
    d.alu_pwl_sign_support = next_random() & 1;
    d.no_flush = next_random() & 1;
    d.last = next_random() & 1;
    for (uint32_t i = 0; i < 7; ++i) d.out_loop_inc[i] = next_random() * 7u;
    for (uint32_t i = 0; i < 6; ++i) d.out_loop_count[i] = next_random() & 0xFFFF;
    d.alu_output_postshift = next_random() & 0x7F;
    d.alu_output_post_multiplier = next_random() & 0x7FFF;
    d.in_zp = static_cast<uint8_t>(next_random());
    d.out_zp = static_cast<uint8_t>(next_random());
    d.border_const = next_random() & 0xFFFF;
    uint32_t words[kTpDescriptorWords], again[kTpDescriptorWords];
    CHECK(pack_tp_descriptor(d, ArrayView<uint32_t>(words)).ok);
    VivVipTpDescriptor back;
    CHECK(unpack_tp_descriptor(ArrayView<const uint32_t>(words), &back));
    CHECK(pack_tp_descriptor(back, ArrayView<uint32_t>(again)).ok);
    CHECK(memcmp(words, again, sizeof(words)) == 0);
    CHECK_EQ(back.in_window_x_start, d.in_window_x_start);
    CHECK_EQ(back.alu_output_postshift, d.alu_output_postshift);
  }
  uint32_t short_view[kTpDescriptorWords - 1] = {};
  VivVipTpDescriptor d;
  CHECK(!unpack_tp_descriptor(ArrayView<const uint32_t>(short_view), &d));
}

void test_plan_stream() {
  VivVipTpPlan plan;
  VivVipPadding p;
  p.top = 1;
  CHECK(plan_pad(TpLayout::Planar, 4, 4, 3, p, 0, 0, 3, kInput, kOutput, &plan) == TpError::None);
  CHECK_EQ(plan.cores, 3);
  uint32_t words[3 * kTpDescriptorWords];
  CHECK(pack_tp_plan(plan, ArrayView<uint32_t>(words)).ok);
  CHECK(kTpLast.take(words[12]) == 1 && kTpNoFlush.take(words[12]) == 1);
  CHECK(kTpNoFlush.take(words[2 * kTpDescriptorWords + 12]) == 0);
  // A view one descriptor short.
  CHECK(!pack_tp_plan(plan, ArrayView<uint32_t>(words, 2 * kTpDescriptorWords)).ok);
  uint32_t stream[128];
  VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
  append_tp_plan(writer, plan, 0x20000000, JobOptions{});
  CHECK(writer.ok());
  // Each start: OCB start, OCB end, GL_TP_CONFIG, GL_UNK03950, PS_TP_INST_ADDR; PS_UNK10A4 after the last.
  ArrayView<uint32_t> written = writer.written();
  CHECK_EQ(written.size(), (3 * 5 + 1) * 2);
  static constexpr uint32_t kAddress[3] = {0x20000001, 0x20000081, 0x20000100};
  static constexpr uint32_t kUnk[3] = {8, 8, 0};
  for (uint32_t j = 0; j < 3; ++j) {
    CHECK_EQ(written[j * 10 + 7], kUnk[j]);
    CHECK_EQ(written[j * 10 + 9], kAddress[j]);
  }
  // The transpose does not mark GL_UNK03950 (one core anyway); a misaligned buffer fails the writer.
  CHECK(plan_transpose(2, 2, 2, 0, kInput, kOutput, &plan) == TpError::None);
  VivGcCommandWriter bad{ArrayView<uint32_t>(stream)};
  append_tp_plan(bad, plan, 0x20000020, JobOptions{});
  CHECK(!bad.ok());
  VivVipTpPlan empty;
  VivGcCommandWriter none{ArrayView<uint32_t>(stream)};
  append_tp_plan(none, empty, 0x20000000, JobOptions{});
  CHECK(!none.ok());
  CHECK(!pack_tp_plan(empty, ArrayView<uint32_t>(words)).ok);
}

void test_refusals() {
  VivVipTpPlan plan;
  NpuQuantization q{bits_of(0.1f), 0};
  // Zero extents and a null plan.
  CHECK(plan_transpose(0, 2, 2, 0, kInput, kOutput, &plan) == TpError::BadDescription);
  CHECK(plan_detranspose(2, 0, 2, 0, kInput, kOutput, &plan) == TpError::BadDescription);
  CHECK(plan_transpose(2, 2, 2, 0, kInput, kOutput, nullptr) == TpError::BadDescription);
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 0, VivVipPadding{}, 0, 0, 1, kInput, kOutput, &plan) == TpError::BadDescription);
  CHECK(plan_lut(LutKind::Relu, 2, 0, 2, q, q, 1, kTable, kInput, kOutput, &plan) == TpError::BadDescription);
  // No TP cores, or more than a plan holds.
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 2, VivVipPadding{}, 0, 0, 0, kInput, kOutput, &plan) == TpError::NoTpCores);
  CHECK(plan_lut(LutKind::Relu, 2, 2, 2, q, q, kMaxTpCores + 1, kTable, kInput, kOutput, &plan) == TpError::NoTpCores);
  VivVipReshuffle s;
  s.x = s.y = 4, s.channels = 1, s.out_x = s.out_y = 2;
  CHECK(plan_reshuffle(s, 0, 0, kInput, kOutput, &plan) == TpError::NoTpCores);
  // Reshuffles that read nothing or have no output.
  VivVipReshuffle r = s;
  r.out_x = 0;
  CHECK(plan_reshuffle(r, 0, 1, kInput, kOutput, &plan) == TpError::BadDescription);
  r = s;
  r.pad_x = 4;
  CHECK(plan_reshuffle(r, 0, 1, kInput, kOutput, &plan) == TpError::BadDescription);
  // Sizes beyond the 16-bit fields and the signed window.
  CHECK(plan_transpose(2, 2, 0x10000, 0, kInput, kOutput, &plan) == TpError::ImageSize);
  CHECK(plan_transpose(1, 1, 0x8001, 0, kInput, kOutput, &plan) == TpError::ImageSize);   // window end 32768
  CHECK(plan_detranspose(1, 0x9000, 1, 0, kInput, kOutput, &plan) == TpError::ImageSize);
  CHECK(plan_lut(LutKind::Absolute, 1, 1, 0x8001, q, q, 1, kTable, kInput, kOutput, &plan) == TpError::ImageSize);
  VivVipPadding wide;
  wide.left = 0x8000;
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 2, wide, 0, 0, 1, kInput, kOutput, &plan) == TpError::ImageSize);
  // Z padding beyond the 2-bit overfetch fields.
  VivVipPadding deep;
  deep.front = 4;
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 2, deep, 0, 0, 1, kInput, kOutput, &plan) == TpError::Padding);
  deep.front = 0, deep.bottom = 4;
  CHECK(plan_pad(TpLayout::Nhwc, 2, 2, 2, deep, 0, 0, 1, kInput, kOutput, &plan) == TpError::Padding);
  deep.bottom = 4;
  CHECK(plan_pad(TpLayout::Planar, 2, 2, 2, deep, 0, 0, 1, kInput, kOutput, &plan) == TpError::None);   // H is Y when planar
  // Scales: in / out of 2^65 and more passes the signed shift; a zero or negative scale.
  NpuQuantization big{bits_of(4.0f), 0}, one{bits_of(1.0f), 0}, zero{0, 0}, negative{bits_of(-1.0f), 0}, tiny{bits_of(0x1p-63f), 0};
  CHECK(plan_lut(LutKind::Relu, 2, 2, 2, big, tiny, 1, kTable, kInput, kOutput, &plan) == TpError::Scale);
  CHECK(plan_lut(LutKind::Relu, 2, 2, 2, big, one, 1, kTable, kInput, kOutput, &plan) == TpError::None);
  CHECK(plan_lut(LutKind::Relu, 2, 2, 2, zero, one, 1, kTable, kInput, kOutput, &plan) == TpError::Scale);
  CHECK(plan_lut(LutKind::Logistic, 2, 2, 2, one, negative, 1, kTable, kInput, kOutput, &plan) == TpError::Scale);
  CHECK(plan_lut(LutKind::Logistic, 2, 2, 2, big, one, 1, kTable, kInput, kOutput, &plan) == TpError::None);   // 1 / out only
  // Buffers past the 32-bit address space.
  CHECK(plan_transpose(16, 16, 16, 0, 0xFFFFF000u, kOutput, &plan) == TpError::Address);
  CHECK(plan_detranspose(16, 16, 16, 0, kInput, 0xFFFFF000u, &plan) == TpError::Address);
  CHECK(plan_pad(TpLayout::Planar, 16, 16, 16, VivVipPadding{}, 0, 0, 1, kInput, 0xFFFFF000u, &plan) == TpError::Address);
  CHECK(plan_lut(LutKind::Relu, 2, 2, 2, q, q, 1, 0xFFFFFF00u, kInput, kOutput, &plan) == TpError::Address);
  CHECK(plan_reshuffle(s, 0, 1, 0xFFFFFFF8u, kOutput, &plan) == TpError::Address);
  // Every error has a name.
  for (uint32_t e = 0; e <= static_cast<uint32_t>(TpError::Address); ++e) CHECK(strcmp(tp_error_name(static_cast<TpError>(e)), "?") != 0);
}

}  // namespace

int main() {
  test_transpose_fields();
  test_detranspose_fields();
  test_transpose_model();
  test_reshuffle_rules();
  test_reshuffle_fields();
  test_reshuffle_model();
  test_pad_fields();
  test_pad_model();
  test_lut_fields();
  test_lut_model();
  test_unpack_round_trip();
  test_plan_stream();
  test_refusals();
  if (g_failed) {
    printf("VivVipTpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipTpTest: all passed\n");
  return 0;
}
