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

// The PGRAPH interrupt of NVC0Fermi.md section 14.4 with its FECS part (14.2) (NvFermiGrInterrupt) against a register model: the
// exact acknowledge and re-arm order of a trap that touches every unit kind, the 0x1528 software method on both classes, illegal
// methods and classes, DATA_ERROR codes, FECS with each firmware kind, GPC and TPC bits beyond the topology, and a dead device.
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInterrupt.hpp"

#include <string.h>

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

NvFermiGrTopology two_gpcs() {
  NvFermiGrTopology t;   // GPC 0 with 2 TPCs, GPC 1 with 1, 2 ROPs
  t.gpc_nr = 2;
  t.rop_nr = 2;
  t.tpc_nr[0] = 2;
  t.tpc_nr[1] = 1;
  t.tpc_total = 3;
  return t;
}

bool same(const char* a, const char* b) { return strcmp(a, b) == 0; }

void nothing_pending() {
  RegisterModel bar0("bar0", kBar0);
  NvFermiGrReport r;
  CHECK(!nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
  CHECK(bar0.writes().empty());
}

void software_method() {
  for (uint32_t cls : {0x9097u, 0x9297u, 0x90c0u}) {
    for (uint32_t data : {1u, 0u}) {
      RegisterModel bar0("bar0", kBar0);
      bar0.poke(0x400100, kNvfGrIllegalMethod);
      bar0.poke(0x400704, 2u << 16 | 0x1528);
      bar0.poke(0x400708, data);
      bar0.poke(0x404208, 0xff0000 | cls);   // bits above 15 are not the class
      bar0.poke(0x409b00, 0xf0012345);
      NvFermiGrReport r;
      CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
      const uint32_t v = data ? 0xffffffffu : 0u;
      CHECK(bar0.wrote_exactly({{0x419e44, v}, {0x419e4c, v}, {0x400100, 0x10}, {0x400500, 0x00010001}}));
      CHECK(r.software_method && !r.illegal_method && !r.channel_error);
      CHECK(r.class_id == cls && r.subchannel == 2 && r.method == 0x1528 && r.channel_instance == 0x12345000);
    }
  }
  // Another method on the 3D class, and 0x1528 on the 2D class, are errors on the channel.
  const uint32_t cases[][2] = {{0x9097, 0x152c}, {0x902d, 0x1528}};
  for (const auto& c : cases) {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x400100, kNvfGrIllegalMethod);
    bar0.poke(0x400704, c[1]);
    bar0.poke(0x404200, c[0]);
    NvFermiGrReport r;
    CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
    CHECK(r.illegal_method && r.channel_error && !r.software_method);
    CHECK(bar0.wrote_exactly({{0x400100, 0x10}, {0x400500, 0x00010001}}));
  }
}

void errors_and_unknown_bits() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x400100, kNvfGrNotify | kNvfGrIllegalClass | kNvfGrDataError | (1u << 9));
  bar0.poke(0x400110, 0x1c);
  NvFermiGrReport r;
  CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
  CHECK(r.notify && r.illegal_class && r.data_error && r.data_error_code == 0x1c && r.channel_error);
  CHECK(same(nvf_gr_data_error_name(r.data_error_code), "TEXTURE_OVER_LIMIT"));
  CHECK(r.unknown == (1u << 9));
  CHECK(bar0.wrote_exactly({{0x400100, 0x1}, {0x400100, 0x20}, {0x400100, 0x100000}, {0x400100, 0x200}, {0x400500, 0x00010001}}));
}

void fecs() {
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x400100, kNvfGrFecs);
    bar0.poke(0x409c18, 0x00080005);
    bar0.poke(0x409814, kNvfFecsBadFirmwareMethod);
    bar0.poke(0x409808, 0x9097);
    bar0.poke(0x40980c, 1u << 16 | 0x0abc);
    bar0.poke(0x409810, 7);
    NvFermiGrReport r;
    CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
    const NvFermiFecsReport& f = r.fecs_report;
    CHECK(r.fecs && f.firmware_error && f.bad_firmware_method && f.watchdog && f.other == 4);
    CHECK(f.method_class == 0x9097 && f.method == 0x0abc && f.method_subchannel == 1 && f.method_data == 7);
    CHECK(!r.channel_error);   // FECS errors are logged; a stuck switch is caught by PFIFO's CTXSW timeout (14.2)
    CHECK(bar0.wrote_exactly({{0x409c20, 0x00080005}, {0x400100, 0x80000}, {0x400500, 0x00010001}}));
  }
  {
    // Another firmware error code: no method record read.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x400100, kNvfGrFecs);
    bar0.poke(0x409c18, 1);
    bar0.poke(0x409814, 5);
    NvFermiGrReport r;
    CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
    CHECK(r.fecs_report.firmware_error && !r.fecs_report.bad_firmware_method && r.fecs_report.error_code == 5);
    CHECK(bar0.read_count(0x40980c) == 0);
  }
  {
    // NVIDIA's firmware: every bit is "other", the error code is not read.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x400100, kNvfGrFecs);
    bar0.poke(0x409c18, 0x00080001);
    NvFermiGrReport r;
    CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::Nvidia, &r));
    CHECK(!r.fecs_report.firmware_error && !r.fecs_report.watchdog && r.fecs_report.other == 0x00080001);
    CHECK(bar0.read_count(0x409814) == 0);
    CHECK(bar0.writes_to(0x409c20) == std::vector<uint64_t>{0x00080001});
  }
}

void traps() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x400100, kNvfGrTrap);
  bar0.poke(0x400108, kNvfTrapDispatch | kNvfTrapShader | kNvfTrapMacro | kNvfTrapGpc | kNvfTrapRop | kNvfTrapSked | (1u << 9));
  bar0.poke(0x404000, 0xc0000002);
  bar0.poke(0x405840, 0x05001234);
  bar0.poke(0x404490, 0xe0000008);
  bar0.poke(0x404494, 0x10000123);
  bar0.poke(0x40449c, 0xdeadbeef);
  bar0.poke(0x400118, 0x5);                        // GPC 0 and GPC 2 (beyond the two GPCs)
  bar0.poke(0x502c90, 0x1 | 0x8 | 0x20000 | 0x80000);   // PROP, ESETUP, TPC 1, TPC 3 (beyond the two TPCs)
  bar0.poke(0x500420, 0xc0000012);
  bar0.poke(0x500434, 0x00200010);
  bar0.poke(0x500438, 0x2a00);
  bar0.poke(0x50043c, 0x1fe);
  bar0.poke(0x500824, 0x3);
  bar0.poke(0x504d08, 0x2 | 0x8);                  // TPC 1: MP and L1C
  bar0.poke(0x504e48, 0xabcd000e);
  bar0.poke(0x504e50, 0x80000004);
  bar0.poke(0x504c8c, 0x9);
  bar0.poke(0x410070, 0x11);
  bar0.poke(0x410544, 0x22);
  NvFermiGrReport r;
  CHECK(nvf_gr_interrupt(bar0, two_gpcs(), NvFermiFirmwareKind::BuiltIn, &r));
  CHECK(bar0.wrote_exactly({
      {0x404000, 0xc0000000}, {0x400108, 0x1},                                // DISPATCH
      {0x405840, 0xc0000000}, {0x400108, 0x10},                               // SHADER
      {0x404490, 0xc0000000}, {0x400108, 0x80},                               // MACRO
      {0x500420, 0xc0000000}, {0x502c90, 0x1},                                // GPC 0 PROP
      {0x500824, 0xc0000000}, {0x502c90, 0x8},                                // GPC 0 ESETUP
      {0x504e48, 0}, {0x504e50, 0x80000004}, {0x504c8c, 0xc0000000},         // TPC 1: MP, L1C
      {0x502c90, 0x20000}, {0x502c90, 0x80000},                               // the TPC bit, then the unknown one
      {0x400118, 0x1}, {0x400118, 0x4}, {0x400108, 0x01000000},               // GPC 0, the GPC beyond, the summary
      {0x410070, 0xc0000000}, {0x410144, 0xc0000000}, {0x410470, 0xc0000000}, {0x410544, 0xc0000000}, {0x400108, 0x02000000},
      {0x400108, 0x300},                                                      // SKED and bit 9: unknown on Fermi
      {0x400100, 0x200000}, {0x400500, 0x00010001},
  }));
  const NvFermiGrTrapReport& t = r.traps;
  CHECK(r.trap && r.channel_error);
  CHECK(t.dispatch == 2 && same(nvf_gr_trap_bit_name(NvFermiTrapUnit::Dispatch, 1), "CLASS_SUBCH_MISMATCH"));
  CHECK(t.shader_header == 0x1234 && t.shader_stage == 5);
  CHECK(t.macro == 8 && t.macro_pc_valid && t.macro_pc == 0x123 && t.macro_opcode == 0xdeadbeef);
  CHECK(same(nvf_gr_trap_bit_name(NvFermiTrapUnit::Macro, 3), "DOUBLE_BRANCH"));
  CHECK(t.gpc_mask == 5 && t.gpc_beyond == 4);
  const NvFermiGpcTrap& g = t.gpc[0];
  CHECK(g.prop == 0x12 && g.prop_x == 0x10 && g.prop_y == 0x20 && g.prop_format == 0x2a && g.prop_storage_type == 0xfe);
  CHECK(same(nvf_gr_trap_bit_name(NvFermiTrapUnit::Prop, 4), "RT_WIDTH_OVERRUN"));
  CHECK(g.esetup == 3 && g.tpc_mask == 2 && g.unknown == 0x80000);
  CHECK(g.tpc[1].mp && g.tpc[1].mp_warp_error == 0x000e && g.tpc[1].mp_global_error == 0x80000004 && g.tpc[1].l1c == 9);
  CHECK(same(nvf_gr_warp_error_name(g.tpc[1].mp_warp_error), "OOR_ADDR"));
  CHECK(same(nvf_gr_global_error_name(31), "TIMEOUT") && same(nvf_gr_global_error_name(2), "MULTIPLE_WARP_ERRORS"));
  CHECK(t.rop_count == 2 && t.rop[0].zrop == 0x11 && t.rop[1].crop == 0x22);
  CHECK(t.unknown == 0x300);
  CHECK(bar0.read_count(0x407020) == 0);   // no SKED unit on Fermi
}

void dead_device() {
  RegisterModel bar0("bar0", kBar0);
  bar0.set_dead(true);
  NvFermiGrTopology full = two_gpcs();
  full.gpc_nr = 31;   // a topology beyond the report: bounded by kNvfMaxGpcs
  full.rop_nr = 31;
  for (uint8_t& n : full.tpc_nr) n = 31;
  NvFermiGrReport r;
  CHECK(nvf_gr_interrupt(bar0, full, NvFermiFirmwareKind::BuiltIn, &r));
  CHECK(r.traps.gpc_beyond == 0xfffffff0u && r.traps.rop_count == kNvfMaxRops);
  CHECK(r.subchannel == 7 && bar0.violations().empty());
}

void names() {
  CHECK(same(nvf_gr_data_error_name(0x03), "INVALID_OPERATION") && same(nvf_gr_data_error_name(0x48), "SEMANTIC_PTSZ_OVER_LIMIT"));
  CHECK(same(nvf_gr_data_error_name(0x06), "") && same(nvf_gr_data_error_name(0x103), ""));
  CHECK(same(nvf_gr_warp_error_name(0x01), "STACK_ERROR") && same(nvf_gr_warp_error_name(0x15), "WARP_EXIT"));
  CHECK(same(nvf_gr_warp_error_name(0), "") && same(nvf_gr_warp_error_name(0x16), ""));
  CHECK(same(nvf_gr_global_error_name(7), "") && same(nvf_gr_trap_bit_name(NvFermiTrapUnit::Unk6, 0), "TEMP_TOO_SMALL"));
  CHECK(same(nvf_gr_trap_bit_name(NvFermiTrapUnit::M2mf, 1), "PUSH_NOT_ENOUGH_DATA"));
  CHECK(same(nvf_gr_trap_bit_name(NvFermiTrapUnit::Ccache, 1), "LDCONST_OOB"));
}

}  // namespace

int main() {
  nothing_pending();
  software_method();
  errors_and_unknown_bits();
  fecs();
  traps();
  dead_device();
  names();
  return nvfermitest::report("NvFermiGrInterruptTest");
}
