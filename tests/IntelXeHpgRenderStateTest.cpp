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

// Host test of docs/Hardware/Intel/XeHPG.md sections 11.2 to 11.4 and the 3DSTATE_BTD of 11.5 (IntelXeHpgRenderState.cpp). Every
// expected dword below is worked out by hand from the field tables of XeHPG.Commands.md, XeHPG.Commands3D.md and XeHPG.Structures.md
// (not from the generated header), so a generator or encoder mistake shows up as a difference:
//  - the SLM codes, the execution mask and the CFE thread count;
//  - CFE_STATE, COMPUTE_WALKER (with its interface descriptor, post sync and inline data), the indirect group counts, STATE_BASE_ADDRESS
//    with the binding table pool and both flushes, 3DSTATE_BTD, PIPELINE_SELECT with the flushes of a switch;
//  - the context initialization batches of 11.2 for render, compute, copy and video engines of DG2, ATS-M, Meteor Lake and Arrow Lake H,
//    command by command;
//  - every refusal: each argument out of its field or against a rule, systolic mode where there is none, and the batch cut at every
//    length (nothing half-built is left looking valid).
#include <stdio.h>
#include <vector>

#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRenderState.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity discrete(uint16_t id = 0x56A0) {
  XeHpgIdentity out;
  if (identify(id, 8, nullptr, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgIdentity integrated(uint16_t device, uint32_t release, uint32_t revision) {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(release, revision);
  XeHpgIdentity out;
  if (identify(device, 0, &bar0.regs, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

struct Batch {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Batch(uint32_t dwords) : space(dwords, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), dwords)) {}
  uint32_t operator[](uint32_t i) const { return space[i]; }
  uint32_t count() const { return static_cast<uint32_t>(w.count()); }
};

// The length of the command whose header is `h` (for walking a batch): type 3 has DWord Length + 2 except PIPELINE_SELECT (1 dword);
// MI_LOAD_REGISTER_IMM and MI_LOAD_REGISTER_MEM have DWord Length + 2; MI_BATCH_BUFFER_END is one dword.
uint32_t command_length(uint32_t h) {
  if ((h >> 29) == 3) return (h & 0xFFFF0000u) == 0x69040000u ? 1u : (h & 0xFFu) + 2u;
  if ((h >> 29) == 0) {
    const uint32_t opcode = (h >> 23) & 0x3F;
    if (opcode == 0x0A) return 1;   // MI_BATCH_BUFFER_END
    return (h & 0xFFu) + 2u;
  }
  return 0;
}

struct Command {
  uint32_t at, header, length;
};
std::vector<Command> walk(const Batch& b) {
  std::vector<Command> out;
  uint32_t i = 0;
  while (i < b.count()) {
    const uint32_t n = command_length(b[i]);
    if (n == 0 || i + n > b.count()) {
      out.push_back({i, b[i], 0});
      break;
    }
    out.push_back({i, b[i], n});
    i += n;
  }
  return out;
}
// The headers of the batch (DWord Length included) in order.
std::vector<uint32_t> headers(const Batch& b) {
  std::vector<uint32_t> out;
  for (const Command& c : walk(b)) out.push_back(c.header);
  return out;
}
const Command* find(const Batch& b, uint32_t header, uint32_t nth = 0) {
  static std::vector<Command> commands;
  commands = walk(b);
  for (const Command& c : commands)
    if (c.header == header && nth-- == 0) return &c;
  return nullptr;
}

XeHpgStateBase heaps() {
  XeHpgStateBase s;
  s.general = {0x0000'0001'0000'0000ull, 0xFFFFF, 1};
  s.surface = {0x2000'0000ull, 0x20, 1};
  s.dynamic = {0x3000'0000ull, 0x10, 1};
  s.indirect_object = {0, 0, 0};
  s.instruction = {0x4000'0000ull, 0x100, 1};
  s.bindless_surface = {0x5000'0000ull, 0, 1};
  s.bindless_surface_entries = 256;
  s.bindless_sampler = {0, 0, 0};
  s.stateless_mocs_index = 1;
  return s;
}

// --------------------------------------------------------------------------------------------- helpers

void test_helpers() {
  uint32_t code = 99;
  CHECK(slm_size_code(0, &code) && code == 0);
  CHECK(slm_size_code(1, &code) && code == 1);
  CHECK(slm_size_code(1024, &code) && code == 1);
  CHECK(slm_size_code(1025, &code) && code == 2);
  CHECK(slm_size_code(3000, &code) && code == 3);
  CHECK(slm_size_code(16 * 1024, &code) && code == 5);
  CHECK(slm_size_code(64 * 1024, &code) && code == 7);
  CHECK(!slm_size_code(64 * 1024 + 1, &code));
  CHECK(preferred_slm_code(0, &code) && code == 8);
  CHECK(preferred_slm_code(1, &code) && code == 9);
  CHECK(preferred_slm_code(16 * 1024, &code) && code == 9);
  CHECK(preferred_slm_code(16 * 1024 + 1, &code) && code == 10);
  CHECK(preferred_slm_code(96 * 1024, &code) && code == 12);
  CHECK(preferred_slm_code(100 * 1024, &code) && code == 13);
  CHECK(preferred_slm_code(256 * 1024, &code) && code == 15);
  CHECK(!preferred_slm_code(256 * 1024 + 1, &code));
  CHECK(walker_execution_mask(64, 16) == 0xFFFF);
  CHECK(walker_execution_mask(65, 16) == 0x1);
  CHECK(walker_execution_mask(7, 8) == 0x7F);
  CHECK(walker_execution_mask(32, 32) == 0xFFFFFFFFu);
  CHECK(walker_execution_mask(24, 32) == 0xFFFFFF);
  XeHpgTopology t;
  t.dss_count = 16;
  CHECK(cfe_maximum_threads(t) == 1792);
  // The register values of 11.2 step 3, from the bit tables of XeHPG.Structures.md "Registers".
  const XeHpgInitRegisters r = init_register_values();
  CHECK(r.cs_chicken1 == 0x00070002);
  CHECK(r.ff_mode2 == 0xE004E000);
  CHECK(r.chicken_raster1 == 0x00200020);
  CHECK(r.chicken_raster2 == 0x00320032);
  CHECK(r.common_slice_chicken3 == 0x20002000);
  CHECK(r.l3sqcreg5 == 0x00E0007F);
}

// --------------------------------------------------------------------------------------------- CFE_STATE

void test_cfe_state() {
  Batch b(8);
  XeHpgCfeState s;
  s.maximum_threads = 1792;
  s.scratch_surface_offset = 0x1000;
  s.over_dispatch = 2;
  CHECK(emit_cfe_state(b.w, s) == XeHpgStatus::Ok && b.count() == 6);
  CHECK(b[0] == 0x72000004 && b[1] == 0x00010000 && b[2] == 0 && b[3] == (0x07000000u | (2u << 14)) && b[4] == 0 && b[5] == 0);
  XeHpgCfeState bad = s;
  bad.maximum_threads = 0;
  Batch c(8);
  CHECK(emit_cfe_state(c.w, bad) == XeHpgStatus::BadArgument && c.count() == 0);
  bad = s;
  bad.maximum_threads = 65536;
  CHECK(emit_cfe_state(c.w, bad) == XeHpgStatus::BadArgument && c.count() == 0);
  bad = s;
  bad.scratch_surface_offset = 0x1010;
  CHECK(emit_cfe_state(c.w, bad) == XeHpgStatus::BadArgument && c.count() == 0);
  bad = s;
  bad.over_dispatch = 4;
  CHECK(emit_cfe_state(c.w, bad) == XeHpgStatus::BadArgument && c.count() == 0);
  Batch small(5);
  CHECK(emit_cfe_state(small.w, s) == XeHpgStatus::NoSpace && small.count() == 0);
}

// --------------------------------------------------------------------------------------------- COMPUTE_WALKER

XeHpgDispatch dispatch() {
  XeHpgDispatch d;
  d.simd = 16;
  d.local_size[0] = 64;
  d.group_count[0] = 4;
  d.group_count[1] = 2;
  d.group_start[0] = 1;
  d.generate_local_id = true;
  d.emit_local = 1;
  d.emit_inline = true;
  for (uint32_t i = 0; i < 8; ++i) d.inline_data[i] = 0x100 + i;
  d.indirect_data_offset = 0x80;
  d.indirect_data_length = 64;
  d.kernel.kernel_start = 0x1000;
  d.kernel.sampler_state_pointer = 0x200;
  d.kernel.samplers = 5;
  d.kernel.binding_table_pointer = 0x40;
  d.kernel.binding_table_entries = 3;
  d.kernel.slm_bytes = 3000;
  d.kernel.preferred_slm_bytes = 32 * 1024;
  d.kernel.barriers = true;
  d.post_sync.operation = XeHpgPostSyncOp::WriteTimestamp;
  d.post_sync.address = 0x100000;
  d.post_sync.mocs_index = 2;
  return d;
}

void test_compute_walker() {
  const XeHpgIdentity g10 = discrete();
  Batch b(64);
  CHECK(emit_compute_walker(g10, b.w, dispatch()) == XeHpgStatus::Ok && b.count() == 39);
  CHECK(b[0] == 0x72080025);
  CHECK(b[1] == 0);                       // body dword 0
  CHECK(b[2] == 64);                      // indirect data length
  CHECK(b[3] == 0x80);                    // indirect data start
  CHECK(b[4] == 0x66020000);              // message SIMD16, SIMD16, inline, emit X, generate local ID
  CHECK(b[5] == 0xFFFF);                  // 64 % 16 = 0: all 16 channels
  CHECK(b[6] == 63 && b[7] == 4 && b[8] == 2 && b[9] == 1 && b[10] == 1 && b[11] == 0 && b[12] == 0);
  for (uint32_t i = 13; i <= 17; ++i) CHECK(b[i] == 0);
  CHECK(b[18] == 0x1000 && b[19] == 0 && b[20] == 0);
  CHECK(b[21] == 0x208);                  // 5 samplers: code 2 in bits 4:2, pointer 0x200
  CHECK(b[22] == 0x43);                   // 3 entries, pointer 0x40
  CHECK(b[23] == 0x10030004);             // 4 threads, SLM 4 KiB (3), one barrier
  CHECK(b[24] == 10 && b[25] == 0);       // preferred 32 KiB
  CHECK(b[26] == 0x43);                   // timestamp, MOCS 2 << 1 in bits 10:4
  CHECK(b[27] == 0x100000 && b[28] == 0 && b[29] == 0 && b[30] == 0);
  for (uint32_t i = 0; i < 8; ++i) CHECK(b[31 + i] == 0x100 + i);

  // SIMD32 with a remainder: 24 invocations in one thread, mask 0xFFFFFF; SIMD8 codes 0.
  XeHpgDispatch d = dispatch();
  d.simd = 32;
  d.local_size[0] = 8;
  d.local_size[1] = 3;
  d.emit_inline = false;
  Batch c(64);
  CHECK(emit_compute_walker(g10, c.w, d) == XeHpgStatus::Ok);
  CHECK(((c[4] >> 17) & 3) == 2 && (c[4] >> 30) == 2 && ((c[4] >> 25) & 1) == 0 && c[5] == 0xFFFFFF && c[6] == (7u | (2u << 10)));
  CHECK((c[23] & 0x3FF) == 1);
  for (uint32_t i = 31; i < 39; ++i) CHECK(c[i] == 0);   // no inline data

  // Indirect: bit 10, the group counts left to the registers.
  d = dispatch();
  d.indirect = true;
  d.group_count[0] = d.group_count[1] = d.group_count[2] = 0;
  d.predicate = true;
  Batch e(64);
  CHECK(emit_compute_walker(g10, e.w, d) == XeHpgStatus::Ok && e[0] == (0x72080025u | (1u << 10) | (1u << 8)));
  CHECK(e[7] == 0 && e[8] == 0 && e[9] == 0);

  // Systolic: DG2, ATS-M and Arrow Lake H only.
  d = dispatch();
  d.systolic = true;
  Batch f(64);
  CHECK(emit_compute_walker(g10, f.w, d) == XeHpgStatus::Ok && (f[0] & (1u << 14)) != 0);
  Batch f2(64);
  CHECK(emit_compute_walker(discrete(0x56C0), f2.w, d) == XeHpgStatus::Ok);
  Batch f3(64);
  CHECK(emit_compute_walker(integrated(0x7D51, 74, 0), f3.w, d) == XeHpgStatus::Ok);
  Batch f4(64);
  CHECK(emit_compute_walker(integrated(0x7D55, 70, 4), f4.w, d) == XeHpgStatus::Unsupported && f4.count() == 0);

  // Refusals, nothing written.
  struct Bad {
    void (*change)(XeHpgDispatch&);
  };
  const Bad bad[] = {
      {[](XeHpgDispatch& x) { x.simd = 12; }},
      {[](XeHpgDispatch& x) { x.local_size[1] = 0; }},
      {[](XeHpgDispatch& x) { x.local_size[0] = 1025; }},
      {[](XeHpgDispatch& x) { x.local_size[0] = 64; x.local_size[1] = 32; }},   // 2048 invocations
      {[](XeHpgDispatch& x) { x.emit_local = 2; }},
      {[](XeHpgDispatch& x) { x.walk_order = 6; }},
      {[](XeHpgDispatch& x) { x.tile_layout = 4; }},
      {[](XeHpgDispatch& x) { x.group_count[2] = 0; }},
      {[](XeHpgDispatch& x) { x.kernel.samplers = 17; }},
      {[](XeHpgDispatch& x) { x.kernel.binding_table_entries = 32; }},
      {[](XeHpgDispatch& x) { x.kernel.binding_table_pointer = 0x200000; }},
      {[](XeHpgDispatch& x) { x.kernel.binding_table_pointer = 0x44; }},
      {[](XeHpgDispatch& x) { x.kernel.slm_bytes = 65 * 1024; }},
      {[](XeHpgDispatch& x) { x.kernel.preferred_slm_bytes = 300 * 1024; }},
      {[](XeHpgDispatch& x) { x.kernel.kernel_start = 0x1010; }},
      {[](XeHpgDispatch& x) { x.kernel.sampler_state_pointer = 0x210; }},
      {[](XeHpgDispatch& x) { x.indirect_data_offset = 0x90; }},
      {[](XeHpgDispatch& x) { x.indirect_data_length = 1u << 17; }},
      {[](XeHpgDispatch& x) { x.post_sync.address = 0x100004; }},
      {[](XeHpgDispatch& x) { x.post_sync.address = 0; }},
      {[](XeHpgDispatch& x) { x.post_sync.address = uint64_t{1} << 48; }},
      {[](XeHpgDispatch& x) { x.post_sync.operation = static_cast<XeHpgPostSyncOp>(2); }},
      {[](XeHpgDispatch& x) { x.post_sync.mocs_index = 64; }},
  };
  for (const Bad& item : bad) {
    XeHpgDispatch x = dispatch();
    item.change(x);
    Batch z(64);
    CHECK(emit_compute_walker(g10, z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  }
  Batch full(38);
  CHECK(emit_compute_walker(g10, full.w, dispatch()) == XeHpgStatus::NoSpace && full.count() == 0);
  CHECK(emit_compute_walker(XeHpgIdentity{}, full.w, dispatch()) == XeHpgStatus::BadArgument);

  // The group counts of an indirect dispatch: three MI_LOAD_REGISTER_MEM (GGTT bit 22 when asked).
  Batch l(16);
  CHECK(emit_indirect_dispatch_dims(l.w, 0x12'3456'7000ull, false) == XeHpgStatus::Ok && l.count() == 12);
  CHECK(l[0] == 0x14800002 && l[1] == 0x2500 && l[2] == 0x34567000 && l[3] == 0x12);
  CHECK(l[4] == 0x14800002 && l[5] == 0x2504 && l[6] == 0x34567004);
  CHECK(l[8] == 0x14800002 && l[9] == 0x2508 && l[10] == 0x34567008);
  Batch g(16);
  CHECK(emit_indirect_dispatch_dims(g.w, 0x1000, true) == XeHpgStatus::Ok && g[0] == 0x14C00002);
  Batch m(16);
  CHECK(emit_indirect_dispatch_dims(m.w, 0x1002, true) == XeHpgStatus::BadArgument && m.count() == 0);
  CHECK(emit_indirect_dispatch_dims(m.w, uint64_t{1} << 48, true) == XeHpgStatus::BadArgument && m.count() == 0);
  Batch n(11);
  CHECK(emit_indirect_dispatch_dims(n.w, 0x1000, true) == XeHpgStatus::NoSpace && n.count() == 0);
}

// --------------------------------------------------------------------------------------------- STATE_BASE_ADDRESS

void check_sba_sequence(const Batch& b, uint32_t at, uint32_t invalidate) {
  CHECK(b[at + 0] == 0x7a000004 && b[at + 1] == 0x00101000);   // CS stall, render-target cache flush
  const uint32_t s = at + 6;
  CHECK(b[s + 0] == 0x61010014);
  CHECK(b[s + 1] == 0x21 && b[s + 2] == 0x1);                   // general 4 GiB, MOCS 1
  CHECK(b[s + 3] == 0x01020000);                                // stateless MOCS 1, L1 write-back
  CHECK(b[s + 4] == 0x20000021 && b[s + 5] == 0);
  CHECK(b[s + 6] == 0x30000021 && b[s + 7] == 0);
  CHECK(b[s + 8] == 0x1 && b[s + 9] == 0);                      // indirect object 0 (modify enable only)
  CHECK(b[s + 10] == 0x40000021 && b[s + 11] == 0);
  CHECK(b[s + 12] == 0xFFFFF001 && b[s + 13] == 0x10001 && b[s + 14] == 0x1 && b[s + 15] == 0x100001);
  CHECK(b[s + 16] == 0x50000021 && b[s + 17] == 0 && b[s + 18] == 255);
  CHECK(b[s + 19] == 0x1 && b[s + 20] == 0 && b[s + 21] == 0);
  const uint32_t p = s + 22;
  CHECK(b[p + 0] == 0x79190002 && b[p + 1] == 0x20000002 && b[p + 2] == 0 && b[p + 3] == 0x20000);   // pool = surface heap
  CHECK(b[p + 4] == 0x7a000004 && b[p + 5] == invalidate);
}

void test_state_base_address() {
  Batch b(64);
  CHECK(emit_state_base_address(discrete(), b.w, heaps()) == XeHpgStatus::Ok && b.count() == kStateBaseAddressSequenceDwords);
  check_sba_sequence(b, 0, 0x40C);                              // texture, constant, state invalidation
  Batch g11(64);
  CHECK(emit_state_base_address(discrete(0x5690 + 0x3), g11.w, heaps()) == XeHpgStatus::Ok);
  // DG2-G11 (and the ATS-M75, a G11) also invalidates the instruction cache (Wa_16013000631).
  const XeHpgIdentity eleven = discrete(0x56A5);
  if (eleven.die() == Die::G11) {
    Batch h(64);
    CHECK(emit_state_base_address(eleven, h.w, heaps()) == XeHpgStatus::Ok);
    check_sba_sequence(h, 0, 0xC0C);
  } else {
    CHECK(!"0x56A5 is a G11");
  }
  Batch ats(64);
  CHECK(emit_state_base_address(discrete(0x56C1), ats.w, heaps()) == XeHpgStatus::Ok && ats[33] == 0xC0C);

  // An explicit pool, a canonical high address and the other L1 controls.
  XeHpgStateBase s = heaps();
  s.binding_table_pool = {0x6000'0000ull, 4, 2};
  s.dynamic.address = 0xFFFF'8000'0000'0000ull;
  s.l1_cache_control = 1;
  Batch e(64);
  CHECK(emit_state_base_address(discrete(), e.w, s) == XeHpgStatus::Ok);
  CHECK(e[6 + 6] == 0x00000021 && e[6 + 7] == 0xFFFF8000 && e[6 + 3] == 0x00820000);
  CHECK(e[28 + 1] == 0x60000004 && e[28 + 3] == 0x4000);

  struct Bad {
    void (*change)(XeHpgStateBase&);
  };
  const Bad bad[] = {
      {[](XeHpgStateBase& x) { x.surface.address = 0x2000'0800; }},
      {[](XeHpgStateBase& x) { x.general.address = 0x0001'0000'0000'0000ull; }},   // bit 48 without bit 47: not canonical
      {[](XeHpgStateBase& x) { x.instruction.pages = 0x100000; }},
      {[](XeHpgStateBase& x) { x.bindless_sampler.pages = 0x100000; }},
      {[](XeHpgStateBase& x) { x.dynamic.mocs_index = 64; }},
      {[](XeHpgStateBase& x) { x.stateless_mocs_index = 64; }},
      {[](XeHpgStateBase& x) { x.l1_cache_control = 5; }},
      {[](XeHpgStateBase& x) { x.binding_table_pool = {0x6000'0010ull, 1, 0}; }},
      {[](XeHpgStateBase& x) { x.binding_table_pool = {0x6000'0000ull, 0x100000, 0}; }},
  };
  for (const Bad& item : bad) {
    XeHpgStateBase x = heaps();
    item.change(x);
    Batch z(64);
    CHECK(emit_state_base_address(discrete(), z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  }
  Batch full(kStateBaseAddressSequenceDwords - 1);
  CHECK(emit_state_base_address(discrete(), full.w, heaps()) == XeHpgStatus::NoSpace && full.count() == 0);
}

// --------------------------------------------------------------------------------------------- 3DSTATE_BTD

void test_btd() {
  XeHpgBtdState s;
  s.buffer_address = 0x10'0000;
  s.scratch_surface_offset = 0x400;
  Batch b(8);
  CHECK(emit_btd_state(b.w, s) == XeHpgStatus::Ok && b.count() == 6);
  CHECK(b[0] == 0x61060004 && b[1] == 0 && b[2] == 0x100006 && b[3] == 0 && b[4] == 0x4000 && b[5] == 0);
  s.dispatch_timeout_clocks = 2048;   // v = 15: counter 3, extension 3
  s.per_dss_bytes = 2048;
  Batch c(8);
  CHECK(emit_btd_state(c.w, s) == XeHpgStatus::Ok && c[1] == 0x63 && c[2] == 0x100000);
  s.dispatch_timeout_clocks = 300;    // ceil(300 / 128) - 1 = 2
  s.per_dss_bytes = 16 * 1024;
  Batch d(8);
  CHECK(emit_btd_state(d.w, s) == XeHpgStatus::Ok && d[1] == 0x2 && d[2] == 0x100003);
  s.dispatch_timeout_clocks = 640;    // 4: counter 0, extension 1
  Batch e(8);
  CHECK(emit_btd_state(e.w, s) == XeHpgStatus::Ok && e[1] == 0x20);

  const uint32_t bad_sizes[] = {0, 1024, 3000, 256 * 1024};
  for (uint32_t size : bad_sizes) {
    XeHpgBtdState x;
    x.buffer_address = 0x10'0000;
    x.per_dss_bytes = size;
    Batch z(8);
    CHECK(emit_btd_state(z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  }
  const uint64_t bad_addresses[] = {0, 0x10'0200, uint64_t{1} << 48};
  for (uint64_t address : bad_addresses) {
    XeHpgBtdState x;
    x.buffer_address = address;
    Batch z(8);
    CHECK(emit_btd_state(z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  }
  const uint32_t bad_timeouts[] = {127, 2049};
  for (uint32_t clocks : bad_timeouts) {
    XeHpgBtdState x;
    x.buffer_address = 0x10'0000;
    x.dispatch_timeout_clocks = clocks;
    Batch z(8);
    CHECK(emit_btd_state(z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  }
  XeHpgBtdState x;
  x.buffer_address = 0x10'0000;
  x.scratch_surface_offset = 0x410;
  Batch z(8);
  CHECK(emit_btd_state(z.w, x) == XeHpgStatus::BadArgument && z.count() == 0);
  Batch small(5);
  CHECK(emit_btd_state(small.w, s) == XeHpgStatus::NoSpace && small.count() == 0);

  XeHpgTopology t;
  t.geometry_dss = 0xF0;
  CHECK(btd_buffer_bytes(t, 128 * 1024) == 8ull * 128 * 1024);   // DSS 7 is the highest: bound 8
  t.geometry_dss = 0;
  CHECK(btd_buffer_bytes(t, 128 * 1024) == 0);
}

// --------------------------------------------------------------------------------------------- PIPELINE_SELECT

void test_pipeline_select() {
  Batch b(16);
  CHECK(emit_pipeline_select(discrete(), b.w, XeHpgPipeline::ThreeD, false, true) == XeHpgStatus::Ok && b.count() == 13);
  CHECK(b[0] == 0x7a000a04 && b[1] == 0x00101001);              // HDC + untyped flush; CS stall, RT and depth flush
  CHECK(b[6] == 0x7a000004 && b[7] == 0x4);                     // Wa_16013063087: state cache invalidation
  CHECK(b[12] == 0x69049310);                                   // 3D, DOP clock gating, masks of bits 1:0, 4 and 7
  Batch c(16);
  CHECK(emit_pipeline_select(integrated(0x7D55, 70, 4), c.w, XeHpgPipeline::Gpgpu, false, false) == XeHpgStatus::Ok && c.count() == 1);
  CHECK(c[0] == 0x69049312);
  Batch d(16);
  CHECK(emit_pipeline_select(discrete(), d.w, XeHpgPipeline::Gpgpu, true, false) == XeHpgStatus::Ok && d[6] == 0x69049392);
  Batch e(16);
  CHECK(emit_pipeline_select(integrated(0x7D55, 70, 4), e.w, XeHpgPipeline::Gpgpu, true, false) == XeHpgStatus::Unsupported &&
        e.count() == 0);
  CHECK(emit_pipeline_select(discrete(), e.w, static_cast<XeHpgPipeline>(1), false, false) == XeHpgStatus::BadArgument && e.count() == 0);
  Batch f(12);
  CHECK(emit_pipeline_select(discrete(), f.w, XeHpgPipeline::ThreeD, false, true) == XeHpgStatus::NoSpace && f.count() == 0);
}

// --------------------------------------------------------------------------------------------- 11.2

XeHpgContextInit init_for(EngineClass c, uint32_t dss = 16) {
  XeHpgContextInit init;
  init.engine_class = c;
  init.dss_count = dss;
  init.state_base = heaps();
  init.aux_table_root = 0x12'3400'8000ull;
  return init;
}

void check_render_state(const Batch& b) {
  const Command* dr = find(b, 0x79000002);
  CHECK(dr && b[dr->at + 1] == 0 && b[dr->at + 2] == 0xFFFFFFFF && b[dr->at + 3] == 0);
  const Command* raster = find(b, 0x78500003);
  CHECK(raster && b[raster->at + 1] == 0x00800000);             // API mode DX10.1+ (bits 23:22 = 2)
  const Command* sp = find(b, 0x791c0007);
  CHECK(sp && b[sp->at + 1] == 0 && b[sp->at + 4] == 0);          // 16x zero
  CHECK(sp && b[sp->at + 5] == 0xF1BF173D && b[sp->at + 6] == 0x53D97B95 && b[sp->at + 7] == 0xAE2AE662 && b[sp->at + 8] == 0x008844CC);
  const Command* cp = find(b, 0x78830006);
  CHECK(cp && b[cp->at + 1] == 0xE0000000);                     // SURFTYPE_NULL
  const Command* cfe = find(b, 0x72000004);
  CHECK(cfe && b[cfe->at + 3] == 0x07000000);                   // 112 * 16
}

void test_render_batch() {
  const XeHpgIdentity g10 = discrete();
  Batch b(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(g10, b.w, init_for(EngineClass::Render)) == XeHpgStatus::Ok && b.w.ok());
  const std::vector<uint32_t> expect = {
      0x69049310, 0x790a0001, 0x79000002, 0x784c0000, 0x78500003, 0x780d0000, 0x78520004, 0x791c0007,
      0x11000009,                                   // CS_CHICKEN1, FF_MODE2, CHICKEN_RASTER_1/2, L3SQCREG5
      0x7a000004, 0x61010014, 0x79190002, 0x7a000004,
      0x78260000, 0x78270000, 0x78280000, 0x78290000, 0x782a0000,
      0x78830006, 0x61050000, 0x78770001, 0x787c0001, 0x72000004, 0x05000000};
  CHECK(headers(b) == expect);
  const Command* lri = find(b, 0x11000009);
  CHECK(lri && b[lri->at + 1] == 0x2580 && b[lri->at + 2] == 0x00070002 && b[lri->at + 3] == 0x6604 && b[lri->at + 4] == 0xE004E000);
  CHECK(lri && b[lri->at + 5] == 0x6204 && b[lri->at + 6] == 0x00200020 && b[lri->at + 7] == 0x6208 && b[lri->at + 8] == 0x00320032);
  CHECK(lri && b[lri->at + 9] == 0xb158 && b[lri->at + 10] == 0x00E0007F);
  const Command* sba = find(b, 0x7a000004);
  if (sba) check_sba_sequence(b, sba->at, 0x40C);
  const Command* scm = find(b, 0x61050000);
  CHECK(scm && b[scm->at + 1] == 0x03870000);                   // both limits with their 3-bit masks; no throttle on DG2
  check_render_state(b);

  // Shared border colours: COMMON_SLICE_CHICKEN3 as a sixth register. Ray tracing: 3DSTATE_BTD after the base-address sequence.
  XeHpgContextInit init = init_for(EngineClass::Render);
  init.shared_border_colors = true;
  init.ray_tracing = true;
  init.btd.buffer_address = 0x10'0000;
  Batch c(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(g10, c.w, init) == XeHpgStatus::Ok);
  const Command* six = find(c, 0x1100000B);
  CHECK(six && c[six->at + 11] == 0x7304 && c[six->at + 12] == 0x20002000);
  std::vector<uint32_t> h = headers(c);
  CHECK(h.size() == expect.size() + 1 && h[13] == 0x61060004 && h[12] == 0x7a000004 && h[14] == 0x78260000);

  // Meteor Lake: the aux table base of the render and compute pairs after the registers; the async throttle in STATE_COMPUTE_MODE.
  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  Batch m(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(mtl, m.w, init_for(EngineClass::Render)) == XeHpgStatus::Ok);
  h = headers(m);
  CHECK(h.size() == expect.size() + 1 && h[8] == 0x11000009 && h[9] == 0x11000007 && h.back() == 0x05000000);
  const Command* aux = find(m, 0x11000007);
  CHECK(aux && m[aux->at + 1] == 0x4200 && m[aux->at + 2] == 0x34008000 && m[aux->at + 3] == 0x4204 && m[aux->at + 4] == 0x12);
  CHECK(aux && m[aux->at + 5] == 0x42c0 && m[aux->at + 6] == 0x34008000 && m[aux->at + 7] == 0x42c4 && m[aux->at + 8] == 0x12);
  const Command* mscm = find(m, 0x61050000);
  CHECK(mscm && m[mscm->at + 1] == 0x039F0000);
  check_render_state(m);
  XeHpgContextInit no_root = init_for(EngineClass::Render);
  no_root.aux_table_root = 0;
  Batch n(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(mtl, n.w, no_root) == XeHpgStatus::BadArgument && !n.w.ok());
  no_root.aux_table_root = 0x12'3400'1000ull;   // not 32 KiB aligned
  Batch n2(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(mtl, n2.w, no_root) == XeHpgStatus::BadArgument && !n2.w.ok());

  // Arrow Lake H: 3DSTATE_3D_MODE with RCC RHWO optimization disabled and its mask (Wa_14024015672), last before the end.
  Batch a(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(integrated(0x7D51, 74, 0), a.w, init_for(EngineClass::Render)) == XeHpgStatus::Ok);
  h = headers(a);
  CHECK(h.size() == expect.size() + 2 && h[h.size() - 2] == 0x791e0003);
  const Command* mode = find(a, 0x791e0003);
  CHECK(mode && a[mode->at + 1] == 0 && a[mode->at + 2] == 0 && a[mode->at + 3] == 0x80008000 && a[mode->at + 4] == 0);
  Batch u(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(integrated(0x7D41, 74, 0), u.w, init_for(EngineClass::Render)) == XeHpgStatus::Ok);
  CHECK(headers(u).size() == expect.size() + 1);   // Arrow Lake U: no 3D_MODE
}

void test_compute_batch() {
  uint32_t ccs_base = 0;
  CHECK(engine_base(EngineClass::Compute, 0, &ccs_base));
  uint32_t ccs2_base = 0;
  CHECK(engine_base(EngineClass::Compute, 2, &ccs2_base));
  const XeHpgIdentity g10 = discrete();
  Batch b(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(g10, b.w, init_for(EngineClass::Compute)) == XeHpgStatus::Ok);
  const std::vector<uint32_t> expect = {0x69049312, 0x7a000a04, 0x61050000, 0x11000001, 0x7a000004, 0x61010014,
                                        0x79190002, 0x7a000004, 0x11000001, 0x72000004, 0x05000000};
  CHECK(headers(b) == expect);
  CHECK(b[2] == 0x00100000);                                    // Wa_14015782607: CS stall (dword 0 has the HDC and untyped flushes)
  const Command* l3 = find(b, 0x11000001);
  CHECK(l3 && b[l3->at + 1] == 0xb158 && b[l3->at + 2] == 0x00E0007F);
  const Command* chicken = find(b, 0x11000001, 1);
  CHECK(chicken && b[chicken->at + 1] == ccs_base + 0x580 && b[chicken->at + 2] == 0x00070002);
  const Command* sba = find(b, 0x7a000004);
  if (sba) check_sba_sequence(b, sba->at, 0x40C);
  const Command* cfe = find(b, 0x72000004);
  CHECK(cfe && b[cfe->at + 3] == 0x07000000);

  // ATS-M: the workaround PIPE_CONTROL also invalidates state, constant, texture and instruction caches.
  Batch a(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(discrete(0x56C0), a.w, init_for(EngineClass::Compute)) == XeHpgStatus::Ok);
  CHECK(a[1] == 0x7a000a04 && a[2] == 0x00100C0C);
  // Another compute engine: CS_CHICKEN1 at its own base.
  XeHpgContextInit second = init_for(EngineClass::Compute);
  second.instance = 2;
  Batch s(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(g10, s.w, second) == XeHpgStatus::Ok);
  const Command* chicken2 = find(s, 0x11000001, 1);
  CHECK(chicken2 && s[chicken2->at + 1] == ccs2_base + 0x580);
  // Meteor Lake: the aux base right after PIPELINE_SELECT, no DG2 workaround PIPE_CONTROL; with ray tracing the BTD after the bases.
  XeHpgContextInit rt = init_for(EngineClass::Compute, 8);
  rt.ray_tracing = true;
  rt.btd.buffer_address = 0x20'0000;
  Batch m(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(integrated(0x7D55, 70, 4), m.w, rt) == XeHpgStatus::Ok);
  const std::vector<uint32_t> mexpect = {0x69049312, 0x11000007, 0x61050000, 0x11000001, 0x7a000004, 0x61010014, 0x79190002,
                                         0x7a000004, 0x61060004, 0x11000001, 0x72000004, 0x05000000};
  CHECK(headers(m) == mexpect);
  const Command* mcfe = find(m, 0x72000004);
  CHECK(mcfe && m[mcfe->at + 3] == (896u << 16));
}

void test_other_batches() {
  // DG2 copy and video engines: nothing to load (flat CCS), the batch is its end alone.
  const EngineClass plain[] = {EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance};
  for (EngineClass c : plain) {
    Batch b(16);
    CHECK(build_context_init_batch(discrete(), b.w, init_for(c, 0)) == XeHpgStatus::Ok && b.count() == 1 && b[0] == 0x05000000);
  }
  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  Batch copy(16);
  CHECK(build_context_init_batch(mtl, copy.w, init_for(EngineClass::Copy, 0)) == XeHpgStatus::Ok && copy.count() == 6);
  CHECK(copy[0] == 0x11000003 && copy[1] == 0x4240 && copy[2] == 0x34008000 && copy[3] == 0x4244 && copy[4] == 0x12 && copy[5] == 0x05000000);
  Batch video(16);
  CHECK(build_context_init_batch(mtl, video.w, init_for(EngineClass::Video, 0)) == XeHpgStatus::Ok && video.count() == 10);
  CHECK(video[0] == 0x11000007 && video[1] == 0x4210 && video[5] == 0x4290 && video[9] == 0x05000000);
  Batch enhance(16);
  CHECK(build_context_init_batch(mtl, enhance.w, init_for(EngineClass::VideoEnhance, 0)) == XeHpgStatus::Ok && enhance.count() == 6);

  // Refusals: the OTHER class, no DSS count, a bad instance, a bad base-address argument, an invalid identity.
  Batch o(64);
  CHECK(build_context_init_batch(discrete(), o.w, init_for(EngineClass::Other)) == XeHpgStatus::Unsupported && !o.w.ok());
  Batch z(64);
  CHECK(build_context_init_batch(discrete(), z.w, init_for(EngineClass::Render, 0)) == XeHpgStatus::BadArgument && !z.w.ok() && z.count() == 0);
  XeHpgContextInit wrong = init_for(EngineClass::Compute);
  wrong.instance = 9;
  Batch y(64);
  CHECK(build_context_init_batch(discrete(), y.w, wrong) == XeHpgStatus::BadArgument && !y.w.ok());
  XeHpgContextInit sba = init_for(EngineClass::Render);
  sba.state_base.l1_cache_control = 7;
  Batch x(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(discrete(), x.w, sba) == XeHpgStatus::BadArgument && !x.w.ok());
  XeHpgContextInit btd = init_for(EngineClass::Render);
  btd.ray_tracing = true;   // no buffer
  Batch v(kContextInitBatchMaxDwords);
  CHECK(build_context_init_batch(discrete(), v.w, btd) == XeHpgStatus::BadArgument && !v.w.ok());
  Batch q(64);
  CHECK(build_context_init_batch(XeHpgIdentity{}, q.w, init_for(EngineClass::Render)) == XeHpgStatus::BadArgument && !q.w.ok());
}

// The batch cut at every length: each shorter writer fails with NoSpace and is left failed, and never ends with a batch end.
void test_truncation() {
  struct Case {
    XeHpgIdentity identity;
    EngineClass engine_class;
  };
  const Case cases[] = {{discrete(), EngineClass::Render}, {discrete(), EngineClass::Compute},
                        {integrated(0x7D55, 70, 4), EngineClass::Render}, {integrated(0x7D51, 74, 0), EngineClass::Compute},
                        {integrated(0x7D55, 70, 4), EngineClass::Video}};
  for (const Case& c : cases) {
    XeHpgContextInit init = init_for(c.engine_class);
    init.shared_border_colors = true;
    init.ray_tracing = true;
    init.btd.buffer_address = 0x10'0000;
    Batch full(kContextInitBatchMaxDwords);
    CHECK(build_context_init_batch(c.identity, full.w, init) == XeHpgStatus::Ok);
    const uint32_t length = full.count();
    CHECK(length > 1 && length <= kContextInitBatchMaxDwords && full[length - 1] == 0x05000000);
    for (uint32_t n = 0; n < length; ++n) {
      Batch cut(n);
      const XeHpgStatus s = build_context_init_batch(c.identity, cut.w, init);
      CHECK(s == XeHpgStatus::NoSpace && !cut.w.ok());
      CHECK(cut.count() == 0 || cut[cut.count() - 1] != 0x05000000);
    }
  }
}

}  // namespace

int main() {
  test_helpers();
  test_cfe_state();
  test_compute_walker();
  test_state_base_address();
  test_btd();
  test_pipeline_select();
  test_render_batch();
  test_compute_batch();
  test_other_batches();
  test_truncation();
  if (g_failed) {
    printf("IntelXeHpgRenderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgRenderStateTest: all passed\n");
  return 0;
}
