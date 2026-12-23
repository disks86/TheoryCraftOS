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

// Host test of the A4xx compute dispatch (AdrenoA4xxCompute; docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Compute"): the program registers of
// steps 1-9 in their order and values, the inline-load limit, the NDRANGE registers and CP_EXEC_CS, the indirect form with its cache flush and
// packed local size, the empty dispatch, and every refusal appending nothing.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA4xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
namespace r = hardware::adreno_a4xx::reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Stream {
  drivertest::DmaArena arena{1ull << 20};
  List<uint32_t> list{arena};
  StreamWriter out{Generation::A4xx, list};
  FakeAdrenoA4xxStream run() const { return FakeAdrenoA4xxStream::from(list); }
};

template <class F>
bool refused(F&& emit) {
  Stream t;
  emit(t.out);
  return !t.out.ok() && t.list.count() == 0;
}

ComputeProgram program() {
  ComputeProgram p;
  p.address = 0x100000;
  p.units = 3;
  p.half_footprint = 2;
  p.full_footprint = 5;
  p.constlen = 9;
  p.uses_storage = true;
  p.workgroup_id_const = 16;
  p.work_dim_const = 17;
  p.local_size_const = 20;
  p.num_groups_const = 24;
  p.base_group_const = 28;
  p.local_id_regid = 0;
  p.private_per_item = 1024;
  p.private_address = 0x400000;
  p.private_bytes = 0x10000;
  return p;
}

void test_program() {
  Stream s;
  emit_compute_program(s.out, program());
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  const uint32_t expected[][2] = {
      {r::kSpSpCtrlReg, 0x00860010u},
      {r::kHlsqControl0Reg, 0x800001a0u},
      {r::kSpCsCtrlReg0, (1u << 21) | (2u << 4) | (5u << 10)},
      {r::kHlsqCsControlReg, (1u << 16) | (1u << 24) | (1u << 15) | 3u},
      {r::kHlsqClControl0, 16u | (17u << 12) | (0u << 24)},
      {r::kHlsqClControl1, 28u | (20u << 12)},
      {r::kHlsqClKernelConst, 28u | (24u << 12)},
      {r::kHlsqClWgOffset, 28u},
      {r::kHlsqModeControl, 3},
      {r::kSpCsObjStart, 0x100000},
      {r::kSpCsLengthReg, 3},
      {r::kSpCsPvtMemParam, 2},
      {r::kSpCsPvtMemAddr, 0x400000},
      {r::kSpCsPvtMemSize, 0x40},
  };
  int last = -1;
  for (const auto& e : expected) {
    CHECK(m.reg(e[0]) == e[1]);
    CHECK(m.first_write(e[0]) > last);
    last = m.first_write(e[0]);
  }
  CHECK(m.writes_of(r::kHlsqUpdateControl) == 2 && m.reg(r::kHlsqUpdateControl) == 0);
  CHECK(m.writes()[3].reg == r::kHlsqUpdateControl && m.writes()[3].value == 0x38);
  CHECK(m.loads().size() == 1 && m.loads()[0].block == 13 && m.loads()[0].units == 3 && m.loads()[0].source == 2 && m.loads()[0].ext_address == 0x100000);

  // Four quads; a long shader runs from memory; no private memory.
  ComputeProgram big = program();
  big.units = 33;
  big.four_quads = true;
  big.private_per_item = 0;
  big.private_address = 0;
  big.private_bytes = 0;
  Stream t;
  emit_compute_program(t.out, big);
  FakeAdrenoA4xxStream mt = t.run();
  CHECK(t.out.ok() && mt.loads().empty() && ((mt.reg(r::kSpCsCtrlReg0) >> 20) & 1) == 1 && mt.reg(r::kSpCsPvtMemParam) == 0 &&
        mt.reg(r::kSpCsLengthReg) == 33);

  ComputeProgram bad = program();
  bad.address = 0x100040;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.units = 0;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.full_footprint = 64;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.num_groups_const = 4096;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.private_per_item = 1000;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.private_address = 0;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
  bad = program();
  bad.constlen = 1025;
  CHECK(refused([&](StreamWriter& o) { emit_compute_program(o, bad); }));
}

void test_dispatch() {
  Dispatch d;
  d.local[0] = 64;
  d.local[1] = 2;
  d.local[2] = 1;
  d.groups[0] = 10;
  d.groups[1] = 3;
  d.groups[2] = 7;
  Stream s;
  emit_dispatch(s.out, d);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.reg(r::kHlsqClNdrange0) == (3u | (63u << 2) | (1u << 12) | (0u << 22)));
  CHECK(m.reg(r::kHlsqClNdrange1) == 640 && m.reg(r::kHlsqClNdrange2) == 0 && m.reg(r::kHlsqClNdrange3) == 6 && m.reg(r::kHlsqClNdrange4) == 0 &&
        m.reg(r::kHlsqClNdrange5) == 7 && m.reg(r::kHlsqClNdrange6) == 0 && m.type0_packets() == 1);
  const auto exec = m.commands_of(0x33);
  CHECK(exec.size() == 1 && exec[0].payload.size() == 4 && exec[0].payload[0] == 0 && exec[0].payload[1] == 10 && exec[0].payload[2] == 3 &&
        exec[0].payload[3] == 7);

  Dispatch none = d;
  none.groups[1] = 0;
  Stream e;
  emit_dispatch(e.out, none);
  CHECK(e.out.ok() && e.list.count() == 0);

  Dispatch bad = d;
  bad.local[2] = 0;
  CHECK(refused([&](StreamWriter& o) { emit_dispatch(o, bad); }));
  bad = d;
  bad.local[0] = 1025;
  CHECK(refused([&](StreamWriter& o) { emit_dispatch(o, bad); }));
  bad = d;
  bad.groups[0] = 0x4000000;   // 64 x 2^26 = 2^32
  CHECK(refused([&](StreamWriter& o) { emit_dispatch(o, bad); }));
  bad = d;
  bad.dimensions = 0;
  CHECK(refused([&](StreamWriter& o) { emit_dispatch(o, bad); }));

  const uint32_t local[3] = {8, 8, 4};
  Stream i;
  emit_dispatch_indirect(i.out, local, 2, 0x8000);
  CHECK(i.out.ok());
  FakeAdrenoA4xxStream mi = i.run();
  const auto& c = mi.commands();
  CHECK(mi.reg(r::kHlsqClNdrange0) == (2u | (7u << 2) | (7u << 12) | (3u << 22)) && !mi.has(r::kHlsqClNdrange1));
  CHECK(c.size() == 3 && c[0].opcode == 0x46 && c[0].payload[0] == 6 && c[1].opcode == 0x26 && c[2].opcode == 0x41 && c[2].payload.size() == 3 &&
        c[2].payload[0] == 0 && c[2].payload[1] == 0x8000 && c[2].payload[2] == ((7u << 2) | (7u << 12) | (3u << 22)));
  CHECK(c[0].write_index == 1);
  CHECK(refused([&](StreamWriter& o) { emit_dispatch_indirect(o, local, 2, 0x8002); }));
  CHECK(refused([&](StreamWriter& o) { emit_dispatch_indirect(o, local, 4, 0x8000); }));
}

}  // namespace

int main() {
  test_program();
  test_dispatch();
  if (g_failed) {
    printf("AdrenoA4xxComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxComputeTest: all passed\n");
  return 0;
}
