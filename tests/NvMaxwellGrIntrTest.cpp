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

// PGRAPH interrupts of the Maxwell/Pascal unit against docs/Hardware/Nvidia/MaxwellPascal.md 14.2 and 11.6 and the trap / FECS tables of
// NVE0Kepler.md 14.4: the values read on entry, SET_SHADER_EXCEPTIONS on and off, other illegal methods given to the software objects,
// the FECS status with nouveau's error codes and the bad-method read-out, every single-register trap unit, the GPC / TPC / SM traps
// limited to the topology, the ROP traps, the exact clears and their order, an unknown bit masked off, the final 0x400500 write, and a
// dead GPU.
#include <string.h>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;

namespace {

struct Events final : INvMaxwellGrEvents {
  bool take = false;
  int calls = 0;
  uint32_t klass = 0, method = 0, data = 0;
  bool software_method(uint64_t, uint32_t k, uint32_t, uint32_t m, uint32_t d) override {
    ++calls;
    klass = k;
    method = m;
    data = d;
    return take;
  }
};

NvMaxwellGrTopology topology() {
  NvMaxwellGrTopology t;
  t.gpc_nr = 2;
  t.rop_nr = 2;
  t.tpc_nr[0] = 3;
  t.tpc_nr[1] = 2;
  return t;
}

void define(nvmaxtest::Bar0& bar0) {
  bar0.define(0x400100).write_one_to_clear();
  bar0.define(0x400108).write_one_to_clear();
  bar0.define(0x400118).write_one_to_clear();
  bar0.poke(0x40013c, 0xffffffff);
}

void test_methods() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  const NvMaxwellGrTopology topo = topology();
  Events ev;
  {
    nvmaxtest::Bar0 bar0;
    define(bar0);
    bar0.poke(0x400100, kGrIntrIllegalMethod | kGrIntrNotify);
    bar0.poke(0x409b00, 0x80001234);
    bar0.poke(0x400704, (2u << 16) | kSetShaderExceptions);
    bar0.poke(0x400708, 1);
    bar0.poke(0x404200 + 8, 0xb197);
    NvMaxwellGrReport r;
    nvmaxwell_gr_intr(chip, topo, false, bar0, &ev, &r);
    CHECK(r.shader_exceptions);
    CHECK_EQ(r.instance, 0x1234000ull);
    CHECK_EQ(r.subchannel, 2u);
    CHECK_EQ(r.klass, 0xb197u);
    CHECK_EQ(ev.calls, 0);
    CHECK(bar0.wrote_exactly({{0x400100, kGrIntrNotify},
                              {0x419e44, 0xffffffff},
                              {0x419e4c, 0xffffffff},
                              {0x400100, kGrIntrIllegalMethod},
                              {0x400500, 0x00010001}}));
    // Off on the compute class.
    nvmaxtest::Bar0 off;
    define(off);
    off.poke(0x400100, kGrIntrIllegalMethod);
    off.poke(0x400704, kSetShaderExceptions);
    off.poke(0x404200, 0xc1c0);
    nvmaxwell_gr_intr(chip, topo, false, off, &ev, &r);
    CHECK(r.shader_exceptions);
    CHECK_EQ(off.writes_to(0x419e44).back(), 0u);
    CHECK_EQ(off.writes_to(0x419e4c).back(), 0u);
  }
  {
    // The same method on the 2D class, and another method: the software objects; taken or only reported.
    nvmaxtest::Bar0 bar0;
    define(bar0);
    bar0.poke(0x400100, kGrIntrIllegalMethod);
    bar0.poke(0x400704, (1u << 16) | 0x0400);
    bar0.poke(0x400708, 0x55);
    bar0.poke(0x404204, 0x902d);
    NvMaxwellGrReport r;
    nvmaxwell_gr_intr(chip, topo, false, bar0, &ev, &r);
    CHECK(r.illegal_method && !r.software_method);
    CHECK(ev.calls == 1 && ev.klass == 0x902d && ev.method == 0x400 && ev.data == 0x55);
    ev.take = true;
    bar0.poke(0x400100, kGrIntrIllegalMethod);
    nvmaxwell_gr_intr(chip, topo, false, bar0, &ev, &r);
    CHECK(r.software_method && !r.illegal_method);
    CHECK(bar0.writes_to(0x419e44).empty());
    nvmaxwell_gr_intr(chip, topo, false, bar0, nullptr, &r);   // no software objects
  }
}

void test_fecs_and_errors() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x117);
  const NvMaxwellGrTopology topo = topology();
  nvmaxtest::Bar0 bar0;
  define(bar0);
  bar0.poke(0x400100, kGrIntrFecs | kGrIntrDataError | kGrIntrIllegalClass | (1u << 2));
  bar0.poke(0x400110, 0x1d);
  bar0.poke(0x409c18, 0x00080001);
  bar0.poke(0x409814, 3);
  bar0.poke(0x409808, 0xa097);
  bar0.poke(0x40980c, 0x00030040);
  bar0.poke(0x409810, 0x77);
  NvMaxwellGrReport r;
  nvmaxwell_gr_intr(chip, topo, true, bar0, nullptr, &r);
  CHECK_EQ(r.data_error, 0x1du);
  CHECK_EQ(r.fecs_status, 0x00080001u);
  CHECK_EQ(r.fecs_code, 3u);
  CHECK(r.fecs_method_class == 0xa097 && r.fecs_method == 0x00030040 && r.fecs_method_data == 0x77);
  CHECK(strcmp(nvmaxwell_fecs_error_name(r.fecs_code), "BAD_FIRMWARE_METHOD") == 0);
  CHECK_EQ(r.unknown, 1u << 2);
  CHECK(bar0.wrote_exactly({{0x400100, kGrIntrIllegalClass},
                            {0x409c20, 0x00080001},
                            {0x400100, kGrIntrFecs},
                            {0x400100, kGrIntrDataError},
                            {0x400100, 1u << 2},
                            {0x40013c, 0xfffffffb},
                            {0x400500, 0x00010001}}));
  // NVIDIA's firmware: the status is only acknowledged.
  nvmaxtest::Bar0 nv;
  define(nv);
  nv.poke(0x400100, kGrIntrFecs);
  nv.poke(0x409c18, 0x1);
  nvmaxwell_gr_intr(nvmaxtest::chip(0x134), topo, false, nv, nullptr, &r);
  CHECK_EQ(r.fecs_code, 0u);
  CHECK_EQ(nv.read_count(0x409814), 0u);
  // Dead.
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  nvmaxwell_gr_intr(chip, topo, true, dead, nullptr, &r);
  CHECK(r.read == NvMaxwellStatus::DeviceLost);
  CHECK(dead.writes().empty());
  CHECK(strcmp(nvmaxwell_sm_warp_error_name(0x15), "WARP_EXIT") == 0);
  CHECK(strcmp(nvmaxwell_sm_warp_error_name(0), "UNKNOWN") == 0);
  CHECK(strcmp(nvmaxwell_sm_global_error_name(31), "TIMEOUT") == 0);
  CHECK(strcmp(nvmaxwell_gr_intr_name(21), "TRAP") == 0);
}

void test_traps() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x134);
  const NvMaxwellGrTopology topo = topology();
  nvmaxtest::Bar0 bar0;
  define(bar0);
  bar0.poke(0x400100, kGrIntrTrap);
  bar0.poke(0x400108, kGrTrapDispatch | kGrTrapMacro | kGrTrapSked | kGrTrapGpc | kGrTrapRop);
  bar0.poke(0x404000, 0x80000011);
  bar0.poke(0x404490, 0x80000002);
  bar0.poke(0x404494, 0x1234);
  bar0.poke(0x40449c, 0xabcd);
  bar0.poke(0x407020, 0x40000004);
  bar0.poke(0x400118, 0x2 | 0x4);                                   // GPC 1 and a GPC 2 the topology does not have
  bar0.poke(reg::gpc_unit(1, 0x2c90), 0x1 | (1u << 17) | (1u << 18));  // GPC ROP, TPC 1, TPC 2 (beyond tpc_nr[1] = 2)
  bar0.poke(reg::tpc_unit(1, 1, 0x508), 0x2 | 0x1);                 // SM and TEX
  bar0.poke(reg::tpc_unit(1, 1, 0x648), 0x000f);
  bar0.poke(reg::tpc_unit(1, 1, 0x650), 0x80000010);
  bar0.poke(reg::rop_unit(1, 0x070), 0x80000001);
  NvMaxwellGrReport r;
  nvmaxwell_gr_intr(chip, topo, false, bar0, nullptr, &r);
  CHECK_EQ(r.trap_status[0], 0x80000011u);
  CHECK_EQ(r.trap_status[5], 0x80000002u);
  CHECK_EQ(r.trap_status[7], 0x1234u);
  CHECK_EQ(r.trap_status[8], 0xabcdu);
  CHECK_EQ(r.trap_status[6], 0x40000004u);
  CHECK_EQ(r.gpc_traps, 0x6u);
  CHECK_EQ(r.sm_count, 1u);
  CHECK(r.sm[0].gpc == 1 && r.sm[0].tpc == 1 && r.sm[0].warp == 0xf && r.sm[0].global == 0x80000010);
  CHECK(strcmp(nvmaxwell_sm_warp_error_name(r.sm[0].warp), "MISALIGNED_ADDR") == 0);
  CHECK_EQ(r.rop_status[0], 0x80000001u);
  CHECK(bar0.wrote_exactly({{0x404000, 0xc0000000},
                            {0x400108, kGrTrapDispatch},
                            {0x404490, 0xc0000000},
                            {0x400108, kGrTrapMacro},
                            {0x407020, 0x40000000},
                            {0x400108, kGrTrapSked},
                            {reg::gpc_unit(1, 0x420), 0xc0000000},
                            {reg::tpc_unit(1, 1, 0x224), 0xc0000000},
                            {reg::tpc_unit(1, 1, 0x648), 0},
                            {reg::tpc_unit(1, 1, 0x650), 0x80000010},
                            {reg::gpc_unit(1, 0x2c90), 0x1 | (1u << 17) | (1u << 18)},
                            {0x400118, 0x2},
                            {0x400108, kGrTrapGpc},
                            {reg::rop_unit(0, 0x070), 0xc0000000},
                            {reg::rop_unit(0, 0x144), 0xc0000000},
                            {reg::rop_unit(1, 0x070), 0xc0000000},
                            {reg::rop_unit(1, 0x144), 0xc0000000},
                            {0x400108, kGrTrapRop},
                            {0x400100, kGrIntrTrap},
                            {0x400500, 0x00010001}}));
  CHECK_EQ(bar0.read_count(reg::tpc_unit(1, 2, 0x508)), 0u);   // past the GPC's TPCs
  CHECK_EQ(bar0.read_count(reg::gpc_unit(2, 0x2c90)), 0u);     // past the chip's GPCs
  CHECK_EQ(bar0.read_count(reg::gpc_unit(1, 0x434)), 1u);
}

}  // namespace

int main() {
  test_methods();
  test_fecs_and_errors();
  test_traps();
  return nvmaxtest::report("NvMaxwellGrIntrTest");
}
