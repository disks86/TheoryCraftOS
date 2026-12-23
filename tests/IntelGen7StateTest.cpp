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

// PIPELINE_SELECT, STATE_BASE_ADDRESS and the context start-up state (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11): the
// command words of each sequence on the three chips, the Ivy Bridge / Bay Trail dummy primitive, the re-emission flags, the
// every-fourth PIPE_CONTROL count carried across calls, and the all-or-nothing behaviour when the stream has no room.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kTlbScratch = 0x00100080;
constexpr ScratchTarget kScratch{0x00200040, true};

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

bool same(const uint32_t* got, uint64_t count, const uint32_t* expected, uint32_t expected_count) {
  if (count != expected_count) {
    printf("  count %llu, expected %u\n", static_cast<unsigned long long>(count), expected_count);
    return false;
  }
  for (uint32_t i = 0; i < expected_count; ++i)
    if (got[i] != expected[i]) {
      printf("  dword %u: %08x, expected %08x\n", i, got[i], expected[i]);
      return false;
    }
  return true;
}

void test_pipeline_select() {
  uint32_t space[128] = {};
  // Ivy Bridge, 3D: flush, invalidate, select, then the CS-stall write and the empty point list.
  {
    IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(e.pipeline() == Pipeline::Unknown);
    CHECK(e.pipeline_select(w, Pipeline::ThreeD) == MemStatus::Ok);
    const uint32_t expected[] = {0x7a000002, 0x00101021, 0, 0, 0x7a000002, 0x00100c0e, 0, 0, 0x69040000,
                                 0x7a000002, 0x01104000, 0x00200040, 0,
                                 0x7b000005, 0x00000001, 0, 0, 1, 0, 0};
    CHECK(same(space, w.count(), expected, 20));
    CHECK(e.pipeline() == Pipeline::ThreeD);
    // Already selected: nothing.
    CHECK(e.pipeline_select(w, Pipeline::ThreeD) == MemStatus::Ok && w.count() == 20);
    // GPGPU: no dummy primitive.
    CHECK(e.pipeline_select(w, Pipeline::Gpgpu) == MemStatus::Ok && w.count() == 29 && space[28] == 0x69040002);
    CHECK(e.pipeline_select(w, Pipeline::Media) == MemStatus::Ok && w.count() == 38 && space[37] == 0x69040001);
    CHECK(e.pipeline_select(w, Pipeline::Unknown) == MemStatus::BadArgument && w.count() == 38);
    // A new stream forgets the selection.
    e.restart();
    CHECK(e.pipeline() == Pipeline::Unknown);
    CHECK(e.pipeline_select(w, Pipeline::Media) == MemStatus::Ok && w.count() == 47);
  }
  // Bay Trail does the same as Ivy Bridge; Haswell has no dummy primitive.
  {
    IntelGen7StateEmitter e(variant(0x0155), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(e.pipeline_select(w, Pipeline::ThreeD) == MemStatus::Ok && w.count() == 20 && space[13] == 0x7b000005);
  }
  {
    IntelGen7StateEmitter e(variant(0x0412), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(e.pipeline_select(w, Pipeline::ThreeD) == MemStatus::Ok && w.count() == 9 && space[8] == 0x69040000);
  }
  // No room: nothing, selection unchanged.
  for (uint32_t room = 0; room < 20; ++room) {
    IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space, room)};
    CHECK(e.pipeline_select(w, Pipeline::ThreeD) == MemStatus::NoSpace && w.count() == 0 && e.pipeline() == Pipeline::Unknown);
    CHECK(e.pipe_control().since_cs_stall() == 0);
  }
}

void test_every_fourth_carried() {
  // Ivy Bridge counts PIPE_CONTROLs without CS stall across calls: after three plain flushes in the stream the next one gets CS stall.
  uint32_t space[64] = {};
  IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
  e.pipe_control().observe(0);
  e.pipe_control().observe(0);
  e.pipe_control().observe(0);
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  // The first PIPE_CONTROL of the select sequence already has CS stall; the count is reset by it.
  CHECK(e.pipeline_select(w, Pipeline::Gpgpu) == MemStatus::Ok);
  CHECK(e.pipe_control().since_cs_stall() == 0);
}

BaseAddresses bases() {
  BaseAddresses b;
  b.general = {0x00000000, 2, true};
  b.surface = {0x00100000, 2, true};
  b.dynamic = {0x00200000, 2, true};
  b.indirect = {0x00000000, 0, true};
  b.instruction = {0x00300000, 2, true};
  b.general_bound = {0xfffff000, true};
  b.dynamic_bound = {0xfffff000, true};
  b.indirect_bound = {0xfffff000, true};
  b.instruction_bound = {0xfffff000, true};
  b.stateless_mocs = 2;
  return b;
}

void test_state_base_address() {
  uint32_t space[64] = {};
  IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(e.state_base_address(w, bases()) == MemStatus::Ok);
  const uint32_t expected[] = {0x7a000002, 0x01105021, 0x00200040, 0,
                               0x61010008, 0x00000221, 0x00100201, 0x00200201, 0x00000001, 0x00300201,
                               0xfffff001, 0xfffff001, 0xfffff001, 0xfffff001,
                               0x7a000002, 0x01104c0c, 0x00200040, 0};
  CHECK(same(space, w.count(), expected, 18));
  CHECK(e.dirty() == (dirty::kBindingTables | dirty::kDynamicPointers));
  e.clean(dirty::kBindingTables | dirty::kDynamicPointers);
  // Only the instruction base: no pointers to re-emit; unmodified bases and bounds carry only their address bits.
  BaseAddresses only = {};
  only.instruction = {0x00400000, 0, true};
  CHECK(e.state_base_address(w, only) == MemStatus::Ok && e.dirty() == 0);
  CHECK(space[18 + 4] == 0x61010008 && space[18 + 5] == 0 && space[18 + 9] == 0x00400001 && space[18 + 10] == 0);
  // Rejections, nothing written.
  const uint64_t before = w.count();
  BaseAddresses bad = bases();
  bad.surface.address = 0x00100800;
  CHECK(e.state_base_address(w, bad) == MemStatus::BadArgument);
  bad = bases();
  bad.dynamic_bound.bound = 0x1234;
  CHECK(e.state_base_address(w, bad) == MemStatus::BadArgument);
  bad = bases();
  bad.dynamic.mocs = 16;
  CHECK(e.state_base_address(w, bad) == MemStatus::BadArgument);
  bad = bases();
  bad.stateless_mocs = 16;
  CHECK(e.state_base_address(w, bad) == MemStatus::BadArgument);
  CHECK(w.count() == before && e.dirty() == 0);
  for (uint32_t room = 0; room < 18; ++room) {
    IntelGen7StateEmitter f(variant(0x0412), kTlbScratch, kScratch);
    IntelMemCommandWriter s{ArrayView<uint32_t>(space, room)};
    CHECK(f.state_base_address(s, bases()) == MemStatus::NoSpace && s.count() == 0 && f.dirty() == 0);
  }
}

void test_startup() {
  uint32_t space[256] = {};
  // Ivy Bridge GT2, 3D, L3 configuration 0, default push constants, drawing rectangle.
  {
    IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    StartupOptions o;
    o.push = default_push_constants(variant(0x0162));
    o.drawing_rectangle = true;
    CHECK(e.context_startup(w, o) == MemStatus::Ok);
    CHECK(w.count() == 69);
    CHECK(space[8] == 0x69040000 && space[13] == 0x7b000005);       // 1. select 3D with the dummy primitive
    CHECK(space[20] == 0x61020000 && space[21] == 0);                // 2. STATE_SIP 0
    CHECK(space[22] == 0x7a000002 && space[23] == 0x00100020);       // 3. L3: the first DC flush
    CHECK(space[34] == 0x11000001 && space[35] == 0xb010 && space[36] == 0x01730000);
    CHECK(space[40] == 0x11000001 && space[41] == 0xb024 && space[42] == 0);
    CHECK(space[43] == 0x11000001 && space[44] == 0x20c0 && space[45] == 0x00400040);   // 4. INSTPM bit 6
    CHECK(space[46] == 0x790a0001 && space[47] == 0 && space[48] == 0);                 // 5. AA line
    CHECK(space[49] == 0x79060000 && space[50] == 0);                                   //    stipple offset
    CHECK(space[51] == 0x79120000 && space[52] == 3 && space[59] == 0x79160000 && space[60] == 0x000c0004);   // 6. push
    CHECK(space[61] == 0x7a000002 && space[62] == 0x01104000);                          //    the Ivy Bridge CS stall
    CHECK(space[65] == 0x79000002 && space[66] == 0 && space[67] == 0xffffffff && space[68] == 0);   // 7. rectangle
    CHECK(e.pipeline() == Pipeline::ThreeD && e.dirty() == dirty::kConstants);
  }
  // Haswell: no dummy primitive, no INSTPM, no push PIPE_CONTROL, the atomics registers in the L3 part; no rectangle.
  {
    IntelGen7StateEmitter e(variant(0x0412), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    StartupOptions o;
    o.push = default_push_constants(variant(0x0412));
    CHECK(e.context_startup(w, o) == MemStatus::Ok);
    CHECK(w.count() == 9 + 2 + 27 + 5 + 10);
    CHECK(space[9] == 0x61020000 && space[11 + 21] == 0x11000001 && space[11 + 22] == 0xb038 && space[11 + 23] == 0x08000000);
    CHECK(space[38] == 0x790a0001 && space[43] == 0x79120000 && space[52] == 0x000c0004);
  }
  // Compute only on Bay Trail: select GPGPU and the L3 configuration, nothing else.
  {
    IntelGen7StateEmitter e(variant(0x0155), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    StartupOptions o;
    o.compute_only = true;
    o.l3_config = 5;
    CHECK(e.context_startup(w, o) == MemStatus::Ok);
    CHECK(w.count() == 9 + 21 && space[8] == 0x69040002 && space[9 + 14] == 0x00d30000 && space[9 + 17] == 0x02040001);
    CHECK(e.pipeline() == Pipeline::Gpgpu && e.dirty() == 0);
  }
  // A known selection is selected again at start-up (a new context).
  {
    IntelGen7StateEmitter e(variant(0x0412), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(e.pipeline_select(w, Pipeline::Gpgpu) == MemStatus::Ok);
    StartupOptions o;
    o.compute_only = true;
    const uint64_t before = w.count();
    CHECK(e.context_startup(w, o) == MemStatus::Ok && w.count() == before + 9 + 27);
  }
  // Rejections and no room: nothing written, the emitter unchanged.
  {
    IntelGen7StateEmitter e(variant(0x0162), kTlbScratch, kScratch);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    StartupOptions o;
    o.push = default_push_constants(variant(0x0162));
    o.l3_config = 14;
    CHECK(e.context_startup(w, o) == MemStatus::BadArgument && w.count() == 0);
    o.l3_config = 0;
    o.push.offset_kib[kPushHs] = 1;
    CHECK(e.context_startup(w, o) == MemStatus::BadArgument && w.count() == 0);
    CHECK(e.l3_config(w, 14) == MemStatus::BadArgument && w.count() == 0);
    o.push = default_push_constants(variant(0x0162));
    for (uint32_t room = 0; room < 65; ++room) {
      IntelGen7StateEmitter f(variant(0x0162), kTlbScratch, kScratch);
      IntelMemCommandWriter s{ArrayView<uint32_t>(space, room)};
      CHECK(f.context_startup(s, o) == MemStatus::NoSpace && s.count() == 0);
      CHECK(f.pipeline() == Pipeline::Unknown && f.dirty() == 0 && f.pipe_control().since_cs_stall() == 0);
    }
    // The single-step forms.
    CHECK(e.l3_config(w, 2) == MemStatus::Ok && w.count() == 21);
    CHECK(e.push_constants(w, o.push) == MemStatus::Ok && w.count() == 35 && e.dirty() == dirty::kConstants);
  }
}

}  // namespace

int main() {
  test_pipeline_select();
  test_every_fourth_carried();
  test_state_base_address();
  test_startup();
  if (g_failed) {
    printf("IntelGen7StateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7StateTest: all passed\n");
  return 0;
}
