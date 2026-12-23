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

// Host test of SM error reporting (NvIsaSmErrors) against a strict register model of one TPC laid out as docs/Hardware/Nvidia/ShaderIsa.md
// section 14 describes it: the exact enable sequence of every scheme, the disable and nvgpu variants, servicing a trap on each generation (which
// registers are read, what is written to clear them), unknown exception bits, a dead device, and TPCs outside the space.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSmErrors.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_isa;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar0 = 0x1000000;   // 16 MiB, as BAR0

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

// A strict model of every register of TPC(gpc, tpc) the unit may touch, global ESRs write-one-to-clear.
void define_tpc(RegisterModel& m, uint32_t gpc, uint32_t tpc) {
  const uint32_t b = tpc_base(gpc, tpc);
  for (const uint32_t offset : {smreg::kPoly, smreg::kTex, smreg::kMpc, smreg::kL1c, smreg::kTpcException, smreg::kTpcExceptionEnable,
                                smreg::kWarpReportMask, smreg::kWarpEsr, smreg::kGlobalReportMask, smreg::kWarpEsrPc, smreg::kVoltaEsrSmSelect,
                                smreg::kVoltaUnnamed610})
    m.define(b + offset);
  m.define(b + smreg::kGlobalEsr).write_one_to_clear();
  for (uint32_t sm = 0; sm < 2; ++sm) {
    const uint32_t s = b + sm * smreg::kVoltaSmStride;
    for (const uint32_t offset : {smreg::kVoltaWarpReportMask, smreg::kVoltaGlobalReportMask, smreg::kVoltaWarpEsr, smreg::kVoltaWarpEsrPc,
                                  smreg::kVoltaWarpEsrPcHigh})
      m.define(s + offset);
    m.define(s + smreg::kVoltaGlobalEsr).write_one_to_clear();
  }
}

void test_enable_sequences() {
  struct Case {
    uint32_t chipset;
    uint32_t warp_mask, global_mask;
  };
  static constexpr Case kCases[] = {
      {0x0c0, 0x001ffffe, 0x0f}, {0x0e4, 0x001ffffe, 0x0f}, {0x0f0, 0x001ffffe, 0x0f}, {0x0ea, 0x001ffffe, 0x0f},   // Fermi, Kepler, GK20A
      {0x117, 0x00dffffe, 0x05}, {0x12b, 0x00dffffe, 0x05},                                                       // Maxwell, GM20B
      {0x134, 0x00dffffe, 0x105}, {0x13b, 0x00dffffe, 0x105},                                                     // Pascal, GP10B
  };
  for (const Case& c : kCases) {
    RegisterModel m("bar0", kBar0, nullptr, true);
    define_tpc(m, 1, 2);
    const uint32_t b = tpc_base(1, 2);
    CHECK(b == 0x504000 + 0x8000 + 0x1000);
    CHECK(program_sm_error_reporting(m, gen(c.chipset), 1, 2));
    CHECK(m.wrote_exactly({{b + 0x508, 0xffffffff}, {b + 0x50c, 0xffffffff}, {b + 0x084, 0xc0000000}, {b + 0x644, c.warp_mask}, {b + 0x64c, c.global_mask}}));
    CHECK(m.violations().empty());
  }
  // Volta and later: 0x610 = 1, then the global mask of both SMs; the warp mask is left at its reset value as Linux does.
  for (const uint32_t chipset : {0x140u, 0x164u, 0x172u}) {
    RegisterModel m("bar0", kBar0, nullptr, true);
    define_tpc(m, 0, 0);
    CHECK(program_sm_error_reporting(m, gen(chipset), 0, 0));
    CHECK(m.wrote_exactly({{0x504508, 0xffffffff}, {0x50450c, 0xffffffff}, {0x504084, 0xc0000000}, {0x504610, 1}, {0x50472c, 4}, {0x5047ac, 4}}));
    CHECK(m.violations().empty());
  }
  // nvgpu's Volta warp mask on request.
  const uint32_t nvgpu = nvgpu_volta_warp_report_mask();
  CHECK(nvgpu == ((1u << 1) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 11) | (1u << 13) | (1u << 14) |
                  (1u << 15) | (1u << 16) | (1u << 18) | (1u << 22) | (1u << 23) | (1u << 26)));
  {
    RegisterModel m("bar0", kBar0, nullptr, true);
    define_tpc(m, 0, 0);
    SmErrorOptions options;
    options.nvgpu_volta_warp_mask = true;
    CHECK(program_sm_error_reporting(m, gen(0x164), 0, 0, options));
    CHECK(m.wrote_in_order({{0x504610, 1}, {0x504728, nvgpu}, {0x50472c, 4}, {0x5047a8, nvgpu}, {0x5047ac, 4}}));
  }
  // SET_SHADER_EXCEPTIONS off: both masks 0.
  {
    RegisterModel m("bar0", kBar0, nullptr, true);
    define_tpc(m, 0, 0);
    SmErrorOptions off;
    off.report = false;
    CHECK(program_sm_error_reporting(m, gen(0x164), 0, 0, off));
    CHECK(m.wrote_in_order({{0x504728, 0}, {0x50472c, 0}, {0x5047a8, 0}, {0x5047ac, 0}}));
    RegisterModel p("bar0", kBar0, nullptr, true);
    define_tpc(p, 0, 0);
    CHECK(program_sm_error_reporting(p, gen(0x134), 0, 0, off));
    CHECK(p.wrote_in_order({{0x504644, 0}, {0x50464c, 0}}));
  }
  // Refusals: NV50, a TPC whose registers leave the space, a TPC index beyond the GPC stride. Nothing written.
  RegisterModel m("bar0", kBar0, nullptr, true);
  CHECK(!program_sm_error_reporting(m, gen(0x050), 0, 0));
  CHECK(!program_sm_error_reporting(m, gen(0x164), 0x100, 0));
  CHECK(!program_sm_error_reporting(m, gen(0x164), 0, 16));
  RegisterModel tiny("bar0", 0x504000, nullptr, true);
  CHECK(!program_sm_error_reporting(tiny, gen(0x164), 0, 0));
  CHECK(m.writes().empty() && tiny.writes().empty());
  SmErrorScheme scheme;
  CHECK(sm_error_scheme(gen(0x1b0), &scheme) && scheme == SmErrorScheme::Volta && sm_error_sms(scheme) == 2);
  CHECK(sm_error_scheme(gen(0x0c0), &scheme) && scheme == SmErrorScheme::FermiKepler && sm_error_sms(scheme) == 1);
}

void test_trap_pre_volta() {
  RegisterModel m("bar0", kBar0, nullptr, true);
  define_tpc(m, 2, 1);
  const uint32_t b = tpc_base(2, 1);
  m.poke(b + 0x508, kTpcExceptionTex | kTpcExceptionSm | kTpcExceptionMpc | (1u << 9));
  m.poke(b + 0x224, 0x80000012);
  m.poke(b + 0x430, 0x40000001);
  m.poke(b + 0x648, (1u << 24) | (5u << 25) | 0x0e);   // Pascal: address valid, type 5, address out of range
  m.poke(b + 0x650, kGlobalMultipleWarpErrors | kGlobalTimeout);
  m.poke(b + 0x654, 0x1230);
  TpcTrap trap;
  CHECK(service_tpc_trap(m, gen(0x134), 2, 1, &trap));
  CHECK(trap.exception == 0x213 && trap.unknown == (1u << 9) && trap.tex == 0x80000012 && trap.mpc == 0x40000001 && trap.poly == 0 && trap.l1c == 0);
  CHECK(trap.sm[0].present && !trap.sm[1].present && trap.sm[0].code == 0x0e && trap.sm[0].address_valid && trap.sm[0].address_type == 5);
  CHECK(trap.sm[0].global_esr == (kGlobalMultipleWarpErrors | kGlobalTimeout) && trap.sm[0].pc == 0x1230);
  CHECK(warp_error_name(trap.sm[0].code)[0] == 'a');   // "address out of range"
  CHECK(m.wrote_exactly({{b + 0x224, 0xc0000000}, {b + 0x648, 0}, {b + 0x650, kGlobalMultipleWarpErrors | kGlobalTimeout}, {b + 0x430, 0xc0000000}}));
  CHECK(m.peek(b + 0x648) == 0 && m.peek(b + 0x650) == 0);   // cleared
  CHECK(m.violations().empty());

  // Maxwell: no address fields; POLY and L1C.
  RegisterModel x("bar0", kBar0, nullptr, true);
  define_tpc(x, 0, 0);
  x.poke(0x504508, kTpcExceptionSm | kTpcExceptionPoly | kTpcExceptionL1c);
  x.poke(0x504648, (1u << 24) | 0x09);
  x.poke(0x504084, 0x80000001);
  x.poke(0x50448c, 0x80000002);
  CHECK(service_tpc_trap(x, gen(0x124), 0, 0, &trap));
  CHECK(trap.sm[0].code == 0x09 && !trap.sm[0].address_valid && trap.sm[0].address_type == 0 && trap.poly == 0x80000001 && trap.l1c == 0x80000002);
  CHECK(x.wrote_exactly({{0x504648, 0}, {0x504650, 0}, {0x504084, 0xc0000000}, {0x50448c, 0xc0000000}}));
}

void test_trap_volta() {
  RegisterModel m("bar0", kBar0, nullptr, true);
  define_tpc(m, 0, 3);
  const uint32_t b = tpc_base(0, 3);
  m.poke(b + 0x508, kTpcExceptionSm);
  m.poke(b + 0x60c, 2);   // SM 1 only
  m.poke(b + 0x80 + 0x730, (0xau << 24) | (0x1fu << 16) | 0x17);   // MMU fault, warp 31, address type 10
  m.poke(b + 0x80 + 0x734, kGlobalErrorInTrap);
  m.poke(b + 0x80 + 0x738, 0x89abcdef);
  m.poke(b + 0x80 + 0x73c, 0x01);
  TpcTrap trap;
  CHECK(service_tpc_trap(m, gen(0x164), 0, 3, &trap));
  CHECK(trap.sm_select == 2 && !trap.sm[0].present && trap.sm[1].present);
  CHECK(trap.sm[1].code == 0x17 && trap.sm[1].warp_id == 0x1f && trap.sm[1].address_type == 0xa && trap.sm[1].pc == 0x189abcdefull);
  CHECK(trap.sm[1].global_esr == kGlobalErrorInTrap);
  CHECK(m.wrote_exactly({{b + 0x80 + 0x730, 0}, {b + 0x80 + 0x734, kGlobalErrorInTrap}}));
  CHECK(m.violations().empty());
  // SM_SEL reading 0 with the SM bit set: both SMs are read.
  RegisterModel z("bar0", kBar0, nullptr, true);
  define_tpc(z, 0, 0);
  z.poke(0x504508, kTpcExceptionSm);
  z.poke(0x504730, 0x20);
  CHECK(service_tpc_trap(z, gen(0x1b0), 0, 0, &trap));
  CHECK(trap.sm[0].present && trap.sm[1].present && trap.sm[0].code == 0x20 && trap.sm[1].code == 0);
  CHECK(warp_error_name(0x20)[0] == 'M' && warp_error_name(0x1f)[0] == 'u');
  // Nothing pending: nothing written.
  RegisterModel quiet("bar0", kBar0, nullptr, true);
  define_tpc(quiet, 0, 0);
  CHECK(service_tpc_trap(quiet, gen(0x164), 0, 0, &trap) && trap.exception == 0 && quiet.writes().empty());
}

void test_dead_and_refused() {
  RegisterModel m("bar0", kBar0, nullptr, true);
  define_tpc(m, 0, 0);
  m.set_dead(true);
  TpcTrap trap;
  CHECK(service_tpc_trap(m, gen(0x164), 0, 0, &trap));
  CHECK(trap.exception == 0xffffffff && trap.unknown == 0xffffffe0 && trap.sm_select == 0xffffffff && trap.sm[0].present && trap.sm[1].present);
  CHECK(trap.sm[0].code == 0xffff && trap.sm[0].pc == 0xffffffffffffffffull);
  CHECK(warp_error_name(trap.sm[0].code)[0] == 'u');
  CHECK(m.violations().empty());
  RegisterModel r("bar0", kBar0, nullptr, true);
  trap.exception = 5;
  CHECK(!service_tpc_trap(r, gen(0x050), 0, 0, &trap) && trap.exception == 0);
  CHECK(!service_tpc_trap(r, gen(0x164), 0, 16, &trap));
  CHECK(r.accesses().empty());
  CHECK(global_error_name(31)[0] == 't' && global_error_name(8)[0] == 'e' && global_error_name(7)[0] == 'u');
  const SmArch arch = decode_sm_arch(0x07510340);
  CHECK(arch.warps == 0x40 && arch.spa_version == 0x103 && arch.sm_version == 0x075);
  CHECK(decode_sm_cfg(0xabcd1234) == 0x1234);
}

}  // namespace

int main() {
  test_enable_sequences();
  test_trap_pre_volta();
  test_trap_volta();
  test_dead_and_refused();
  if (g_failed) {
    printf("NvIsaSmErrorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSmErrorsTest: all passed\n");
  return 0;
}
