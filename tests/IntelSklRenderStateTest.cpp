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

// Render and compute state of Gen9Skylake.md 11.4 to 11.7: the context setup sequence (command order, the values of every step, the
// Gemini Lake and Vulkan variants, every too-small writer), the sample positions (dwords encoded by hand from the table), the
// PIPELINE_SELECT sequences, object-level preemption, pixel hashing, push-constant commit, the VF cache tracker, the PIPE_CONTROL rule
// emitter, the PMA fix and the GPGPU dispatch with its interface descriptor.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

IntelSklIdentity id_of(uint16_t device) {
  IntelSklIdentity id;
  if (!identify(device, 0x9, &id)) printf("unknown device %04x\n", device);
  return id;
}

constexpr uint32_t kPc = 0x7A000004u;
constexpr uint32_t kLri1 = 0x11000001u;
constexpr uint32_t kFull = 0x1000u | 0x1u | 0x20u | 0x100000u;
constexpr uint32_t kInval = 0x400u | 0x8u | 0x4u | 0x800u;

struct Walked {
  uint32_t header;
  uint32_t offset;
  uint32_t dwords;
};

// The commands of a render-engine stream, by DW0 identity bits.
uint32_t walk(const uint32_t* buf, uint32_t count, Walked* out, uint32_t max) {
  IntelSklCommandWalker walker(ArrayView<const uint32_t>(buf, count), packet::kRender);
  WalkedCommand c;
  uint32_t n = 0;
  uint32_t end = 0;
  while (walker.next(&c)) {
    if (n < max) out[n] = Walked{c.info->header, c.offset, c.dwords};
    ++n;
    end = c.offset + c.dwords;
  }
  CHECK(walker.error() == WalkError::None && end == count);
  return n;
}

void test_sample_pattern() {
  CHECK(standard_sample_positions(1).size() == 1 && standard_sample_positions(16).size() == 16 && standard_sample_positions(3).size() == 0);
  // 11.4's table times 16.
  const float k16[16][2] = {{0.5625f, 0.5625f}, {0.4375f, 0.3125f}, {0.3125f, 0.625f}, {0.75f, 0.4375f}, {0.1875f, 0.375f}, {0.625f, 0.8125f},
                            {0.8125f, 0.6875f}, {0.6875f, 0.1875f}, {0.375f, 0.875f}, {0.5f, 0.0625f}, {0.25f, 0.125f}, {0.125f, 0.75f},
                            {0.0f, 0.5f}, {0.9375f, 0.25f}, {0.875f, 0.9375f}, {0.0625f, 0.0f}};
  ArrayView<const SamplePosition> p16 = standard_sample_positions(16);
  for (uint32_t i = 0; i < 16; ++i) CHECK(p16[i].x == static_cast<uint8_t>(k16[i][0] * 16) && p16[i].y == static_cast<uint8_t>(k16[i][1] * 16));
  uint32_t buf[9] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_sample_pattern(w) == MemStatus::Ok && w.count() == 9);
  CHECK(buf[0] == 0x791C0007u);
  // Each byte: Y offset in bits 3:0, X offset in bits 7:4.
  CHECK(buf[1] == 0xC75A7599u);   // 16x samples 0 to 3
  CHECK(buf[5] == 0xF1BF173Du);   // 8x samples 4 to 7
  CHECK(buf[6] == 0x53D97B95u);   // 8x samples 0 to 3
  CHECK(buf[7] == 0xAE2AE662u);   // 4x
  CHECK(buf[8] == 0x008844CCu);   // 1x in bits 23:16, 2x in 15:0
  for (uint32_t i = 0; i < 16; ++i) {
    const uint32_t byte = (buf[1 + i / 4] >> (8 * (i % 4))) & 0xFF;
    CHECK(byte == (uint32_t{p16[i].x} << 4 | p16[i].y));
  }
  for (uint32_t size = 0; size < 9; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_sample_pattern(small) == MemStatus::NoSpace);
  }
}

RenderSetup base_setup() {
  RenderSetup s;
  s.surface_state_base = 0x100000;
  s.dynamic_state_base = 0x200000;
  s.instruction_base = 0x300000;
  s.scratch_address = 0x8000;
  s.push.kib[kPushVs] = 16;
  s.push.kib[kPushPs] = 16;
  return s;
}

void test_render_setup() {
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelSklLimits limits = limits_of(skl);
  const IntelMemCommands commands(skl.mem_device());
  static uint32_t buf[256];
  memset(buf, 0, sizeof(buf));
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  const RenderSetup s = base_setup();
  CHECK(emit_render_context_setup(commands, w, skl, limits, s) == MemStatus::Ok);
  const uint32_t total = static_cast<uint32_t>(w.count());
  Walked c[32];
  const uint32_t n = walk(buf, total, c, 32);
  const uint32_t expect[] = {packet::PipeControl::kHeader, packet::PipeControl::kHeader, packet::PipelineSelect::kHeader, packet::MiLoadRegisterImm::kHeader,
                             packet::PipeControl::kHeader, packet::StateBaseAddress::kHeader, packet::PipeControl::kHeader,
                             packet::MiLoadRegisterImm::kHeader, packet::MiLoadRegisterImm::kHeader, packet::State3dDrawingRectangle::kHeader,
                             packet::State3dSamplePattern::kHeader, packet::State3dAaLineParameters::kHeader, packet::State3dWmChromakey::kHeader,
                             packet::State3dWmHzOp::kHeader, packet::State3dPolyStippleOffset::kHeader,
                             packet::State3dPushConstantAllocVs::kHeader, packet::State3dPushConstantAllocHs::kHeader,
                             packet::State3dPushConstantAllocDs::kHeader, packet::State3dPushConstantAllocGs::kHeader,
                             packet::State3dPushConstantAllocPs::kHeader};
  CHECK(n == sizeof(expect) / sizeof(expect[0]));
  for (uint32_t i = 0; i < n && i < sizeof(expect) / sizeof(expect[0]); ++i) CHECK(c[i].header == expect[i]);
  // Step 1.
  CHECK(buf[c[0].offset + 1] == kFull && buf[c[1].offset + 1] == kInval && buf[c[2].offset] == 0x69040300u);
  // Step 2.
  CHECK(buf[c[3].offset + 1] == kL3Cntlreg && buf[c[3].offset + 2] == (48u << 1 | 48u << 25));
  // Step 3: the flush with its post-sync write, the bases, the invalidation.
  CHECK(buf[c[4].offset + 1] == (kFull | 0x4000u) && buf[c[4].offset + 2] == 0x8000);
  {
    ArrayView<const uint32_t> sba(buf + c[5].offset, c[5].dwords);
    using S = packet::StateBaseAddress;
    uint64_t v = 0;
    CHECK(packet_get(sba, S::kGeneralStateBaseAddressModifyEnable, &v) && v == 1);
    CHECK(packet_get(sba, S::kGeneralStateBaseAddress, &v) && v == 0);
    CHECK(packet_get(sba, S::kSurfaceStateBaseAddress, &v) && v == 0x100);
    CHECK(packet_get(sba, S::kDynamicStateBaseAddress, &v) && v == 0x200);
    CHECK(packet_get(sba, S::kInstructionBaseAddress, &v) && v == 0x300);
    CHECK(packet_get(sba, S::kIndirectObjectBaseAddressModifyEnable, &v) && v == 1);
    CHECK(packet_get(sba, S::kSurfaceStateMocs, &v) && v == 4);
    CHECK(packet_get(sba, S::kInstructionMocs, &v) && v == 4);
    CHECK(packet_get(sba, S::kStatelessDataPortAccessMocs, &v) && v == 4);
    CHECK(packet_get(sba, S::kDynamicStateBufferSize, &v) && v == 0xFFFFF);
    CHECK(packet_get(sba, S::kInstructionBufferSizeModifyEnable, &v) && v == 1);
    CHECK(packet_get(sba, S::kBindlessSurfaceStateBaseAddressModifyEnable, &v) && v == 0);
  }
  CHECK(buf[c[6].offset + 1] == (0x400u | 0x8u | 0x4u));
  // Steps 4 and 5.
  CHECK(buf[c[7].offset + 1] == kCsDebugMode2 && buf[c[7].offset + 2] == 0x00100010u);
  CHECK(buf[c[8].offset + 1] == kCacheMode1 && buf[c[8].offset + 2] == 0x02120212u);
  // Step 7.
  CHECK(buf[c[9].offset + 1] == 0 && buf[c[9].offset + 2] == 0xFFFFFFFFu && buf[c[9].offset + 3] == 0);
  CHECK(buf[c[15].offset + 1] == 16u && buf[c[19].offset + 1] == (16u << 16 | 16u));

  // Every too-small writer.
  for (uint32_t size = 0; size < total; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_render_context_setup(commands, small, skl, limits, s) == MemStatus::NoSpace);
  }

  // Gemini Lake: the barrier mode after the select. Vulkan bits and a bindless heap and a framebuffer-sized rectangle.
  const IntelSklIdentity glk = id_of(0x3185);
  const IntelMemCommands glk_commands(glk.mem_device());
  RenderSetup v = base_setup();
  v.vulkan_debug_bits = true;
  v.bindless_base = 0x400000;
  v.bindless_pages = 16;
  v.drawing_width = 1920;
  v.drawing_height = 1080;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(emit_render_context_setup(glk_commands, w2, glk, limits_of(glk), v) == MemStatus::Ok);
  const uint32_t n2 = walk(buf, static_cast<uint32_t>(w2.count()), c, 32);
  CHECK(n2 == n + 1);
  CHECK(c[3].header == packet::MiLoadRegisterImm::kHeader && buf[c[3].offset + 1] == kSliceCommonEcoChicken1 && buf[c[3].offset + 2] == 0x00800080u);
  {
    ArrayView<const uint32_t> sba(buf + c[6].offset, c[6].dwords);
    using S = packet::StateBaseAddress;
    uint64_t val = 0;
    CHECK(packet_get(sba, S::kBindlessSurfaceStateBaseAddressModifyEnable, &val) && val == 1);
    CHECK(packet_get(sba, S::kBindlessSurfaceStateBaseAddress, &val) && val == 0x400);
    CHECK(packet_get(sba, S::kBindlessSurfaceStateSize, &val) && val == 16);
  }
  CHECK(buf[c[8].offset] == 0x11000003u && buf[c[8].offset + 1] == kCsDebugMode2 && buf[c[8].offset + 2] == 0x00900090u &&
        buf[c[8].offset + 3] == kCommonSliceChicken2 && buf[c[8].offset + 4] == 0x10001000u);
  CHECK(buf[c[10].offset + 2] == (1079u << 16 | 1919u));

  // Refusals.
  RenderSetup bad = base_setup();
  bad.surface_state_base = 0x100040;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(buf)};
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  bad = base_setup();
  bad.scratch_address = 0x8004;
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  bad = base_setup();
  bad.bindless_base = 0x400000;
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  bad = base_setup();
  bad.drawing_width = 65537;
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  bad = base_setup();
  bad.l3 = L3Config{0, 32, 0, 8, 40};   // a single-bank row
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  bad = base_setup();
  bad.push.kib[kPushGs] = 1;
  CHECK(emit_render_context_setup(commands, w3, skl, limits, bad) == MemStatus::BadArgument);
  CHECK(w3.count() == 0);
}

void test_pipeline_select() {
  const IntelSklIdentity glk = id_of(0x3185);
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t buf[64] = {};
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_pipeline_select(commands, w, glk, Pipeline::ThreeD, Pipeline::Gpgpu, 0) == MemStatus::Ok);
    CHECK(w.count() == 2 + 6 + 6 + 1 + 3);
    CHECK(buf[0] == 0x780E0000u && buf[1] == 0);
    CHECK(buf[2] == kPc && buf[3] == kFull);
    CHECK(buf[8] == kPc && buf[9] == kInval);
    CHECK(buf[14] == 0x69040302u);
    CHECK(buf[15] == kLri1 && buf[16] == kSliceCommonEcoChicken1 && buf[17] == 0x00800000u);
    CHECK(pipeline_switch_needs_curbe(Pipeline::ThreeD, Pipeline::Gpgpu) && !pipeline_switch_needs_curbe(Pipeline::Gpgpu, Pipeline::ThreeD));
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_pipeline_select(commands, w, skl, Pipeline::Gpgpu, Pipeline::ThreeD, 167) == MemStatus::Ok);
    CHECK(w.count() == 6 + 6 + 9 + 1);
    CHECK(buf[1] == (0x20u | 0x100000u));               // DC flush and CS stall only
    CHECK(buf[7] == (kInval | 0x100000u));              // texture invalidation with CS stall
    CHECK(buf[12] == 0x70000007u && buf[15] == (167u << 16 | 2u << 8) && buf[17] == (2u << 16));
    CHECK(buf[21] == 0x69040300u);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_pipeline_select(commands, w, skl, Pipeline::ThreeD, Pipeline::ThreeD, 0) == MemStatus::Ok && w.count() == 0);
    CHECK(emit_pipeline_select(commands, w, skl, Pipeline::ThreeD, Pipeline::Media, 0) == MemStatus::Ok && buf[12] == 0x69040301u);
    CHECK(emit_pipeline_select(commands, w, skl, Pipeline::Media, Pipeline::ThreeD, 0x10000) == MemStatus::BadArgument);
  }
  CHECK(pipeline_select_dword(Pipeline::Gpgpu) == 0x69040302u);
  for (uint32_t size = 0; size < 18; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_pipeline_select(commands, small, glk, Pipeline::ThreeD, Pipeline::Gpgpu, 0) == MemStatus::NoSpace);
  }
}

void test_preemption() {
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  CHECK(draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kTrilist, false, 1}));
  CHECK(!draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kTrifan, false, 1}));
  CHECK(!draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kLineloop, false, 1}));
  CHECK(!draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kLinestripAdj, true, 1}));
  CHECK(draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kLinestripAdj, false, 1}));
  CHECK(!draw_allows_object_preemption(DrawShape{enums::PrimTopoType3d::kTrilist, false, 2}));
  uint32_t buf[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_object_preemption(commands, w, false, 0x9000, false) == MemStatus::Ok && w.count() == 9);
  CHECK(buf[1] == (0x1000u | 0x100000u | 0x4000u) && buf[2] == 0x9000 && buf[7] == kCsChicken1 && buf[8] == 0x00010000u);
  CHECK(emit_object_preemption(commands, w, true, 0x9004, false) == MemStatus::BadArgument);

  ObjectPreemptionTracker t;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(t.before_draw(commands, w2, DrawShape{4, false, 1}, 0x9000, true) == MemStatus::Ok && t.on() && w2.count() == 9 && buf[8] == 0x00010001u);
  CHECK(buf[1] == (0x1000u | 0x100000u | 0x4000u | 1u << 24));
  CHECK(t.before_draw(commands, w2, DrawShape{5, false, 1}, 0x9000, true) == MemStatus::Ok && w2.count() == 9);
  CHECK(t.before_draw(commands, w2, DrawShape{enums::PrimTopoType3d::kTrifan, false, 1}, 0x9000, true) == MemStatus::Ok && !t.on() &&
        w2.count() == 18 && buf[17] == 0x00010000u);
  CHECK(t.before_draw(commands, w2, DrawShape{4, false, 3}, 0x9000, true) == MemStatus::Ok && w2.count() == 18);
  uint32_t tiny[4] = {};
  IntelMemCommandWriter w3{ArrayView<uint32_t>(tiny)};
  CHECK(t.before_draw(commands, w3, DrawShape{4, false, 1}, 0x9000, true) == MemStatus::NoSpace && !t.on());
}

void test_pixel_hashing() {
  CHECK(gt_mode_hashing_value(kHash16x4, kSliceHash32x32, true) == 0x1B001900u);
  CHECK(gt_mode_hashing_value(kHash8x4, kSliceHashNormal, true) == 0x1B000200u);
  CHECK(gt_mode_hashing_value(kHash16x4, kSliceHash32x32, false) == 0x03000100u);
  CHECK((gt_mode_hashing_value(kHash16x16, kSliceHash32x32, true) & 0x0000003Fu) == 0 &&
        (gt_mode_hashing_value(kHash16x16, kSliceHash32x32, true) & 0x003F0000u) == 0);   // IZ hashing bits and masks untouched
  const IntelSklIdentity gt3 = id_of(0x1926);
  const IntelMemCommands commands(gt3.mem_device());
  PixelHashTracker t(true);
  uint32_t buf[32] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(t.set(commands, w, true, 8, 4) == MemStatus::Ok && w.count() == 0 && !t.programmed());
  CHECK(t.set(commands, w, false, 16, 4) == MemStatus::Ok && w.count() == 0);
  CHECK(t.set(commands, w, false, 100, 100) == MemStatus::Ok && w.count() == 9 && t.programmed() && !t.downscaled());
  CHECK(buf[1] == (0x2u | 0x100000u) && buf[7] == kGtMode && buf[8] == 0x1B001900u);
  CHECK(t.set(commands, w, false, 100, 100) == MemStatus::Ok && w.count() == 9);
  CHECK(t.set(commands, w, true, 100, 100) == MemStatus::Ok && w.count() == 18 && t.downscaled() && buf[17] == 0x1B000200u);
  CHECK(t.set(commands, w, false, 16, 4) == MemStatus::Ok && w.count() == 18 && t.downscaled());   // fits the block: left as it is
}

void test_binding_tables() {
  uint32_t buf[4] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_binding_table_pointers(w, kPushVs, 0x40) == MemStatus::Ok && buf[0] == 0x78260000u && buf[1] == 0x40);
  CHECK(emit_binding_table_pointers(w, kPushPs, 0xFFE0) == MemStatus::Ok && buf[2] == 0x782A0000u && buf[3] == 0xFFE0);
  uint32_t b2[8] = {};
  IntelMemCommandWriter w2{ArrayView<uint32_t>(b2)};
  CHECK(emit_binding_table_pointers(w2, kPushGs, 0x41) == MemStatus::BadArgument);
  IntelMemCommandWriter w3{ArrayView<uint32_t>(b2)};
  CHECK(emit_binding_table_pointers(w3, kPushHs, 0x10000) == MemStatus::BadArgument);
  IntelMemCommandWriter w4{ArrayView<uint32_t>(b2)};
  CHECK(emit_binding_table_pointers(w4, kPushStageCount, 0) == MemStatus::BadArgument && w4.count() == 0);
  CHECK(emit_binding_table_pointers(w4, kPushDs, 0x20) == MemStatus::Ok && b2[0] == 0x78280000u);
}

void test_vf_cache() {
  VfCacheTracker t;
  CHECK(!t.bind(0, 0x1000, 0x100));
  t.drawn(1);
  CHECK(t.bind(0, 0x100001000ull, 0x100));
  t.invalidated();
  CHECK(!t.bind(0, 0x100001000ull, 0x100));
  // Exactly 4 GiB is not more than 4 GiB.
  CHECK(!t.bind(1, 0, 64));
  t.drawn(2);
  CHECK(!t.bind(1, 0xFFFFFFC0ull, 64));
  CHECK(t.bind(1, 0x100000000ull, 64));
  // A slot not drawn from has no dirty range.
  CHECK(!t.bind(2, 0, 64));
  CHECK(!t.bind(2, 0x500000000ull, 64));
  // Unaligned ranges are widened to 64 bytes: [0x30, 0x40) is [0, 0x40).
  CHECK(!t.bind(3, 0x30, 0x10));
  t.drawn(8);
  CHECK(t.bind(3, 0x100000001ull, 1));   // [0x100000000, 0x100000040) with [0, 0x40): 4 GiB + 64
  // Index buffer slot, empty bindings, a bad slot, the top of the address space.
  CHECK(!t.bind(kVfIndexSlot, 0x2000, 0));
  CHECK(!t.bind(kVfSlots, 0, 64) && t.bad_slot());
  CHECK(!t.bind(4, ~uint64_t{0} - 10, 100));
  t.drawn(~uint64_t{0});
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t buf[12] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_vf_invalidate(commands, w, 0x9000, false) == MemStatus::Ok && w.count() == 12);
  CHECK(buf[0] == kPc && buf[1] == 0 && buf[6] == kPc && buf[7] == (0x10u | 0x100000u | 0x4000u) && buf[8] == 0x9000);
  CHECK(emit_vf_invalidate(commands, w, 0x9001, false) == MemStatus::BadArgument);
}

void test_pipe_control_rules() {
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t buf[24] = {};
  PipeControlContext c;
  c.scratch = 0x9000;
  auto run = [&](const PipeControlContext& ctx, uint32_t flags, uint64_t address, uint32_t* count) {
    memset(buf, 0, sizeof(buf));
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    const MemStatus st = emit_pipe_control_checked(commands, w, ctx, flags, address, 0, false);
    *count = static_cast<uint32_t>(w.count());
    return st;
  };
  uint32_t n = 0;
  CHECK(run(c, 0x1000, 0, &n) == MemStatus::Ok && n == 6 && buf[1] == 0x1000u);
  CHECK(run(c, 0x2000 | 0x1000, 0, &n) == MemStatus::BadArgument && n == 0);   // depth stall with render target flush
  CHECK(run(c, 0x2000 | 0x2, 0, &n) == MemStatus::BadArgument && n == 0);      // depth stall with stall at scoreboard
  CHECK(run(c, 0x2000 | 0x1, 0, &n) == MemStatus::Ok && buf[1] == 0x2001u);
  CHECK(run(c, 0x40000, 0, &n) == MemStatus::Ok && buf[1] == (0x40000u | 0x100000u));    // TLB invalidate
  CHECK(run(c, 0x10000, 0, &n) == MemStatus::Ok && buf[1] == (0x10000u | 0x100000u));    // media state clear
  CHECK(run(c, 0x200, 0, &n) == MemStatus::Ok && buf[1] == (0x200u | 0x100000u));        // indirect state pointers disable
  CHECK(run(c, 0x400, 0, &n) == MemStatus::Ok && buf[1] == 0x400u);                      // texture invalidate in 3D
  CHECK(run(c, 0x10, 0, &n) == MemStatus::Ok && n == 12 && buf[1] == 0 && buf[7] == (0x10u | 0x4000u) && buf[8] == 0x9000);
  CHECK(run(c, 0x800000, 0, &n) == MemStatus::Ok && n == 6 && buf[1] == (0x800000u | 0x4000u));   // LRI post-sync gets a write
  CHECK(run(c, 1u << 26, 0, &n) == MemStatus::Ok && buf[1] == ((1u << 26) | 0x4000u));             // flush LLC
  CHECK(run(c, 0xC000, 0xA000, &n) == MemStatus::Ok && buf[1] == 0xC000u && buf[2] == 0xA000);      // timestamp, not GT4
  PipeControlContext gt4 = c;
  gt4.skylake_gt4 = true;
  CHECK(run(gt4, 0xC000, 0xA000, &n) == MemStatus::Ok && buf[1] == (0xC000u | 0x100000u));
  CHECK(run(gt4, 0x8000, 0xA000, &n) == MemStatus::Ok && buf[1] == (0x8000u | 0x100000u));
  CHECK(run(gt4, 0x4000, 0xA000, &n) == MemStatus::Ok && buf[1] == 0x4000u);   // write-immediate is not a query
  PipeControlContext gp = c;
  gp.mode = Pipeline::Gpgpu;
  CHECK(run(gp, 0x400, 0, &n) == MemStatus::Ok && n == 6 && buf[1] == (0x400u | 0x100000u));
  CHECK(run(gp, 0x4000, 0xA000, &n) == MemStatus::Ok && n == 12 && buf[1] == 0x100000u && buf[7] == 0x4000u && buf[8] == 0xA000);
  CHECK(run(gp, 0x10, 0, &n) == MemStatus::Ok && n == 18 && buf[1] == 0x100000u && buf[7] == 0 && buf[13] == (0x10u | 0x4000u));
  PipeControlContext bad = c;
  bad.scratch = 0x9002;
  CHECK(run(bad, 0x10, 0, &n) == MemStatus::BadArgument && n == 0);
  CHECK(run(bad, 0x1000, 0, &n) == MemStatus::Ok);   // the scratch is not needed
  CHECK(run(c, 0x4000, 0xA004, &n) == MemStatus::BadArgument);
}

void test_pma() {
  PmaState s;
  s.hiz_enabled = s.pixel_shader = s.stencil_write = s.ps_may_kill = true;
  CHECK(pma_fix_wanted(s));
  PmaState t = s;
  t.hiz_enabled = false;
  CHECK(!pma_fix_wanted(t));
  t = s, t.pixel_shader = false;
  CHECK(!pma_fix_wanted(t));
  t = s, t.ps_forces_early_tests = true;
  CHECK(!pma_fix_wanted(t));
  t = s, t.stencil_write = false;
  CHECK(!pma_fix_wanted(t));
  t.stencil_test = true;
  CHECK(!pma_fix_wanted(t));
  t.ps_computes_stencil = true;
  CHECK(pma_fix_wanted(t));
  t = s, t.ps_may_kill = false;
  CHECK(!pma_fix_wanted(t));
  t.ps_computes_depth = true;
  CHECK(pma_fix_wanted(t));
  t = s, t.depth_operation = true;
  CHECK(!pma_fix_wanted(t));

  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t buf[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_pma_fix(commands, w, true) == MemStatus::Ok && w.count() == 15);
  CHECK(buf[1] == (0x1u | 0x1000u | 0x100000u) && buf[7] == kCacheMode0 && buf[8] == 0x00200020u && buf[10] == 0x2001u);
  PmaFixTracker tr;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(tr.update(commands, w2, PmaState{}) == MemStatus::Ok && w2.count() == 15 && buf[8] == 0x00200000u && !tr.on());
  CHECK(tr.update(commands, w2, PmaState{}) == MemStatus::Ok && w2.count() == 15);
  CHECK(tr.update(commands, w2, s) == MemStatus::Ok && w2.count() == 30 && tr.on() && buf[23] == 0x00200020u);
  CHECK(tr.update(commands, w2, s) == MemStatus::Ok && w2.count() == 30);
  uint32_t tiny[8] = {};
  IntelMemCommandWriter w3{ArrayView<uint32_t>(tiny)};
  CHECK(tr.update(commands, w3, PmaState{}) == MemStatus::NoSpace && tr.on());
}

void test_compute() {
  ComputeDispatch d;
  d.simd = 16;
  d.group_size[0] = 64;
  CHECK(compute_threads_per_group(d) == 4 && compute_right_mask(d) == 0xFFFF);
  d.group_size[0] = 20;
  CHECK(compute_threads_per_group(d) == 2 && compute_right_mask(d) == 0xF);
  d.simd = 32;
  d.group_size[0] = 32;
  CHECK(compute_threads_per_group(d) == 1 && compute_right_mask(d) == 0xFFFFFFFFu);
  d.simd = 8;
  d.group_size[0] = 8;
  d.group_size[1] = 8;
  CHECK(compute_threads_per_group(d) == 8 && compute_right_mask(d) == 0xFF);
  uint32_t code = 99;
  CHECK(slm_size_code(0, &code) && code == 0);
  CHECK(slm_size_code(1, &code) && code == 1);
  CHECK(slm_size_code(1024, &code) && code == 1);
  CHECK(slm_size_code(1025, &code) && code == 2);
  CHECK(slm_size_code(4096, &code) && code == 3);
  CHECK(slm_size_code(65536, &code) && code == 7);
  CHECK(!slm_size_code(65537, &code) && !slm_size_code(1, nullptr));

  // Interface descriptor.
  const IntelSklLimits limits = limits_of(id_of(0x1912));
  const L3Config& slm_row = l3_configs(limits)[5];
  ComputeDispatch c;
  c.simd = 16;
  c.group_size[0] = 64;
  c.slm_bytes = 4096;
  InterfaceDescriptor desc;
  desc.kernel_offset = 0x1000;
  desc.sampler_offset = 0x40;
  desc.sampler_count = 3;
  desc.binding_table_offset = 0x80;
  desc.binding_table_entries = 5;
  desc.constant_read_length = 2;
  desc.cross_thread_read_length = 1;
  desc.barrier = true;
  uint32_t idd[8] = {};
  CHECK(build_interface_descriptor(c, desc, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::Ok);
  CHECK(idd[0] == 0x1000 && idd[1] == 0 && idd[2] == 0 && idd[3] == (0x40u | 1u << 2) && idd[4] == (0x80u | 5u) && idd[5] == (2u << 16) &&
        idd[6] == (4u | 3u << 16 | 1u << 21) && idd[7] == 1);
  CHECK(build_interface_descriptor(c, desc, default_l3_config(limits), ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);
  InterfaceDescriptor bad = desc;
  bad.kernel_offset = 0x1010;
  CHECK(build_interface_descriptor(c, bad, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);
  bad = desc, bad.sampler_count = 17;
  CHECK(build_interface_descriptor(c, bad, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);
  bad = desc, bad.binding_table_entries = 32;
  CHECK(build_interface_descriptor(c, bad, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);
  bad = desc, bad.cross_thread_read_length = 256;
  CHECK(build_interface_descriptor(c, bad, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);
  CHECK(build_interface_descriptor(c, desc, slm_row, ArrayView<uint32_t>(idd, 7)) == MemStatus::BadArgument);
  ComputeDispatch big = c;
  big.simd = 8;
  big.group_size[0] = 520;   // 65 threads
  CHECK(build_interface_descriptor(big, desc, slm_row, ArrayView<uint32_t>(idd)) == MemStatus::BadArgument);

  // Direct dispatch.
  const IntelSklIdentity skl = id_of(0x1912);
  const IntelMemCommands commands(skl.mem_device());
  ComputeDispatch g;
  g.simd = 16;
  g.group_size[0] = 20;
  g.groups[0] = 4;
  g.groups[1] = 2;
  g.curbe_offset = 0x100;
  g.curbe_bytes = 64;
  g.descriptor_offset = 0x200;
  g.curbe_allocation = 4;
  static uint32_t buf[128];
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_compute_dispatch(commands, w, g, 167) == MemStatus::Ok && w.count() == 40);
  Walked cmds[8];
  CHECK(walk(buf, 40, cmds, 8) == 6);
  CHECK(cmds[0].header == packet::PipeControl::kHeader && buf[1] == 0x100000u);
  CHECK(cmds[1].header == packet::MediaVfeState::kHeader && buf[cmds[1].offset + 3] == (167u << 16 | 2u << 8) &&
        buf[cmds[1].offset + 5] == (2u << 16 | 4u));
  CHECK(cmds[2].header == packet::MediaCurbeLoad::kHeader && buf[cmds[2].offset + 2] == 64 && buf[cmds[2].offset + 3] == 0x100);
  CHECK(cmds[3].header == packet::MediaInterfaceDescriptorLoad::kHeader && buf[cmds[3].offset + 2] == 32 && buf[cmds[3].offset + 3] == 0x200);
  const uint32_t* walker = buf + cmds[4].offset;
  CHECK(cmds[4].header == packet::GpgpuWalker::kHeader && walker[0] == 0x7105000Du && walker[1] == 0 && walker[4] == (1u | 1u << 30));
  CHECK(walker[7] == 4 && walker[10] == 2 && walker[12] == 1 && walker[13] == 0xF && walker[14] == 0xFFFFFFFFu);
  CHECK(cmds[5].header == packet::MediaStateFlush::kHeader && buf[cmds[5].offset + 1] == 0);
  for (uint32_t size = 0; size < 40; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_compute_dispatch(commands, small, g, 167) == MemStatus::NoSpace);
  }

  // Indirect, no VFE change, no CURBE, scratch.
  ComputeDispatch ind = g;
  ind.indirect = true;
  ind.indirect_address = 0x5000;
  ind.vfe_changed = false;
  ind.curbe_bytes = 0;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(emit_compute_dispatch(commands, w2, ind, 167) == MemStatus::Ok && w2.count() == 4 + 12 + 15 + 2);
  CHECK(buf[5] == kGpgpuDispatchDimX && buf[6] == 0x5000 && buf[9] == kGpgpuDispatchDimY && buf[10] == 0x5004 && buf[13] == kGpgpuDispatchDimZ &&
        buf[14] == 0x5008);
  CHECK((buf[4] & (1u << 22)) == 0);   // PPGTT
  CHECK(buf[16] == (0x7105000Du | 1u << 10) && buf[23] == 0 && buf[26] == 0 && buf[28] == 0);
  ComputeDispatch scr = g;
  scr.scratch_base = 0x40000;
  scr.per_thread_scratch = 3;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(buf)};
  CHECK(emit_compute_dispatch(commands, w3, scr, 167) == MemStatus::Ok && buf[7] == (0x40000u | 3u));

  // Refusals.
  IntelMemCommandWriter w4{ArrayView<uint32_t>(buf)};
  ComputeDispatch e = g;
  e.simd = 12;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.group_size[1] = 0;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.groups[2] = 0;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.curbe_offset = 0x120;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.curbe_bytes = 33;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.descriptor_offset = 0x210;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = ind, e.indirect_address = 0x5002;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  e = g, e.scratch_base = 0x200;
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
  CHECK(w4.count() == 0);
  e = g, e.urb_entries = 256;   // 8-bit field
  CHECK(emit_compute_dispatch(commands, w4, e, 1) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_sample_pattern();
  test_render_setup();
  test_pipeline_select();
  test_preemption();
  test_pixel_hashing();
  test_binding_tables();
  test_vf_cache();
  test_pipe_control_rules();
  test_pma();
  test_compute();
  if (g_failed) {
    printf("IntelSklRenderStateTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklRenderStateTest: all passed\n");
  return 0;
}
