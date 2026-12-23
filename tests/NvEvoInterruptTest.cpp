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

// Display interrupts of the NvEvo unit (DisplayEvo.md section 14) against register models with write-one-to-clear status registers: NV04
// vblank and PVIDEO, EVO1 errors, awaken, vblank, supervisor and VBIOS release, EVO2 with the GP102 exception registers, NVDisplay head timing,
// exceptions of every channel kind, CTRL_DISP, and TU102/GB202 under GSP-RM; the exception decode of 5.8; vblank enables; device lost.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInterrupt.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

void decode() {
  const NvEvoException e1 = nv_evo_decode_exception(NvEvoFamily::Evo1, 2, 0x00337884u);
  CHECK(e1.chid == 2 && e1.method == 0x884 && e1.type == NvEvoErrorType::UnresolvableHandle && e1.code == 0x33);
  const NvEvoException e2 = nv_evo_decode_exception(NvEvoFamily::Evo2, 0, 0x00004ffcu);
  CHECK(e2.method == 0xffc && e2.type == NvEvoErrorType::InvalidArgument && e2.code == 0);
  const NvEvoException e3 = nv_evo_decode_exception(NvEvoFamily::NvDisplay, 1, 0x00005802u);   // method >> 2 in bits 11:0
  CHECK(e3.method == 0x2008 && e3.type == NvEvoErrorType::InvalidState);
  CHECK(nv_evo_error_type_name(NvEvoErrorType::Trap)[0] == 't');
}

void nv04() {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0x600100).write_one_to_clear();
  bar.define(0x602100).write_one_to_clear();
  const NvEvoChip c = chip(0x20);
  NvEvoInterruptContext ctx{0x3, false};
  CHECK(nv_evo_set_vblank(bar, c, ctx, 1, true) == NvEvoStatus::Ok);
  CHECK(bar.wrote_in_order({{0x602100, 1}, {0x602140, 1}}));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 2, true) == NvEvoStatus::BadArgument);
  bar.poke(0x602100, 1);
  bar.poke(0x8100, 0x11);
  NvEvoInterruptReport r;
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.any && r.vblank_heads == 0x2 && r.pvideo && bar.peek(0x602100) == 0);
  CHECK(bar.writes_to(0x8100).back() == 0x11);
  // A single-head context does not look at head 1; NV04 itself has no PVIDEO register here.
  bar.poke(0x602100, 1);
  CHECK(nv_evo_service_interrupt(bar, chip(0x04), NvEvoInterruptContext{0x1, false}, r) == NvEvoStatus::Ok && r.vblank_heads == 0 && !r.any);
  bar.set_dead(true);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::DeviceLost);
}

void evo1() {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0x610020).write_one_to_clear();
  bar.define(0x610024).write_one_to_clear();
  const NvEvoChip c = chip(0xa3);
  const NvEvoInterruptContext ctx{0x3, false};
  // Error on channels 1 and 3, awaken on channel 0, vblank head 1, supervisor stage 2, VBIOS release.
  bar.poke(0x610020, 0x000a0001u);
  bar.poke(0x610024, 0x128u);
  bar.poke(0x610088, 0x00011884u);   // chid 1: method 0x884, type 1, code 1
  bar.poke(0x61008c, 0xcafe);
  bar.poke(0x610098, 0x00027880u);   // chid 3: type 7, code 2
  NvEvoInterruptReport r;
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.any && r.exception_count == 2);
  CHECK(r.exceptions[0].chid == 1 && r.exceptions[0].method == 0x884 && r.exceptions[0].type == NvEvoErrorType::PushBuffer && r.exceptions[0].code == 1 &&
        r.exceptions[0].data == 0xcafe);
  CHECK(r.exceptions[1].chid == 3 && r.exceptions[1].type == NvEvoErrorType::UnresolvableHandle && r.exceptions[1].code == 2);
  CHECK(r.awakened(0) && !r.awakened(1));
  CHECK(r.vblank_heads == 0x2 && r.supervisor == 2 && r.vbios_release);
  CHECK(bar.wrote_in_order({{0x610020, 0x20000}, {0x610088, 0x90000000u}, {0x610020, 0x80000}, {0x610098, 0x90000000u}, {0x610020, 1}, {0x610024, 0x128}}));
  CHECK(bar.peek(0x610020) == 0 && bar.peek(0x610024) == 0);
  // Nothing pending: nothing written.
  bar.clear_log();
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok && !r.any && bar.write_count() == 0);
  // Vblank enables (INTR_EN_1 bit 2 + head).
  bar.poke(0x61002c, 0x370);
  CHECK(nv_evo_set_vblank(bar, c, ctx, 1, true) == NvEvoStatus::Ok && bar.peek(0x61002c) == 0x378);
  CHECK(nv_evo_set_vblank(bar, c, ctx, 1, false) == NvEvoStatus::Ok && bar.peek(0x61002c) == 0x370);
  CHECK(nv_evo_set_vblank(bar, c, ctx, 2, true) == NvEvoStatus::BadArgument);
  bar.set_dead(true);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::DeviceLost);
  CHECK(bar.violations().empty());
}

void evo2(uint32_t chipset) {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0x61008c).write_one_to_clear();
  bar.define(0x61009c).write_one_to_clear();
  bar.define(0x6100ac).write_one_to_clear();
  bar.define(0x6100bc + 2 * 0x800).write_one_to_clear();
  const NvEvoChip c = chip(chipset);
  const uint32_t exc = c.gp102_push_registers ? 0x6111f0u : 0x6101f0u;
  const NvEvoInterruptContext ctx{0xf, false};
  bar.poke(0x610088, 0x04100003u);   // awaken, exception, supervisor, head 2
  bar.poke(0x61008c, 0x22);
  bar.poke(0x61009c, (1u << 0) | (1u << 13));
  bar.poke(exc, 0x00003084u);
  bar.poke(exc + 4, 0x11);
  bar.poke(exc + 8, 0x22);
  bar.poke(exc + 13 * 12, 0x00005ffcu);
  bar.poke(0x6100ac, 0x104);
  bar.poke(0x6100bc + 2 * 0x800, 0x1);
  NvEvoInterruptReport r;
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.awakened(1) && r.awakened(5) && !r.awakened(0));
  CHECK(r.exception_count == 2 && r.exceptions[0].chid == 0 && r.exceptions[0].method == 0x84 && r.exceptions[0].type == NvEvoErrorType::ReservedMethod &&
        r.exceptions[0].data == 0x11 && r.exceptions[0].code == 0x22);
  CHECK(r.exceptions[1].chid == 13 && r.exceptions[1].method == 0xffc && r.exceptions[1].type == NvEvoErrorType::InvalidState);
  CHECK(r.supervisor == 4 && r.vbios_release && r.vblank_heads == 0x4);
  CHECK(bar.wrote_in_order({{0x61008c, 0x22}, {0x61009c, 1}, {exc, 0x90000000u}, {0x61009c, 1u << 13}, {exc + 13 * 12, 0x90000000u}, {0x6100ac, 0x104},
                            {0x6100bc + 2 * 0x800, 1}}));
  CHECK(bar.read_count(0x6100c0 + 2 * 0x800) == 1);
  CHECK(bar.peek(0x61009c) == 0 && bar.peek(0x6100ac) == 0);
  // A head bit for a head the context does not have is ignored.
  bar.poke(0x610088, 0x08000000u);
  bar.clear_log();
  CHECK(nv_evo_service_interrupt(bar, c, NvEvoInterruptContext{0x7, false}, r) == NvEvoStatus::Ok && r.vblank_heads == 0 && bar.write_count() == 0);
  CHECK(nv_evo_set_vblank(bar, c, ctx, 3, true) == NvEvoStatus::Ok && (bar.peek(0x6100c0 + 3 * 0x800) & 1));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 3, false) == NvEvoStatus::Ok && !(bar.peek(0x6100c0 + 3 * 0x800) & 1));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 4, false) == NvEvoStatus::BadArgument);
  bar.set_dead(true);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::DeviceLost);
}

void nvd() {
  RegisterModel bar("bar0", 0x1000000);
  for (uint32_t h = 0; h < 8; ++h) bar.define(0x611800 + h * 4).write_one_to_clear();
  for (uint32_t reg : {0x611848u, 0x61184cu, 0x611850u, 0x611854u, 0x611858u, 0x61185cu, 0x611860u}) bar.define(reg).write_one_to_clear();
  bar.define(0x611c30).on_read([&](uint64_t) { return (bar.peek(0x611860) & 7) | (bar.peek(0x611848) ? 0x80u : 0u) | 0x108u; });
  const NvEvoChip c = chip(0x140);
  const NvEvoInterruptContext ctx{0x3, false};
  bar.poke(0x611ec0, 0x1e03u);   // heads 0, 1; window, window-imm, other, control
  bar.poke(0x611800, 0x5);        // vblank + load-v
  bar.poke(0x611804, 0x2);        // last data only
  bar.poke(0x61184c, 0x4);        // window 2: chid 3
  bar.poke(0x611850, 0x1);        // window-imm 0: chid 33
  bar.poke(0x611854, 0x00020001u);   // core and cursor 1 (chid 74)
  bar.poke(0x611020 + 3 * 12, 0x00002802u);
  bar.poke(0x611024 + 3 * 12, 0xaa);
  bar.poke(0x611028 + 3 * 12, 0xbb);
  bar.poke(0x611020 + 74 * 12, 0x00007082u);
  bar.poke(0x611024 + 74 * 12, 0xdead);   // channels above 32 have no data or code
  bar.poke(0x611860, 0x2);
  bar.poke(0x611848, 0x10001u);
  bar.poke(0x611858, 0x5);
  bar.poke(0x61185c, 0x1);
  NvEvoInterruptReport r;
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.vblank_heads == 0x1);
  CHECK(bar.peek(0x611800) == 0 && bar.peek(0x611804) == 0);
  CHECK(r.exception_count == 4);
  CHECK(r.exceptions[0].chid == 3 && r.exceptions[0].method == 0x2008 && r.exceptions[0].type == NvEvoErrorType::Trap && r.exceptions[0].data == 0xaa &&
        r.exceptions[0].code == 0xbb);
  CHECK(r.exceptions[1].chid == 33);
  CHECK(r.exceptions[2].chid == 0);
  CHECK(r.exceptions[3].chid == 74 && r.exceptions[3].type == NvEvoErrorType::UnresolvableHandle && r.exceptions[3].data == 0 &&
        r.exceptions[3].method == 0x208);
  CHECK(bar.read_count(0x611024 + 74 * 12) == 0);
  CHECK(bar.writes_to(0x611020 + 74 * 12).back() == 0x90000000u && bar.writes_to(0x611020).back() == 0x90000000u);
  CHECK(r.supervisor == 2 && r.vbios_release && r.error_disp == 0x10001u);
  CHECK(r.awakened(0) && r.awakened(1) && r.awakened(3) && !r.awakened(2));
  CHECK(bar.peek(0x61184c) == 0 && bar.peek(0x611850) == 0 && bar.peek(0x611854) == 0 && bar.peek(0x611848) == 0 && bar.peek(0x611858) == 0 &&
        bar.peek(0x61185c) == 0 && bar.peek(0x611860) == 0);
  // More exceptions than the report keeps: all acknowledged, the rest counted.
  bar.poke(0x611ec0, 0x200u);
  bar.poke(0x61184c, 0xfffffu);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.exception_count == NvEvoInterruptReport::kMaxExceptions && r.exceptions_dropped == 4);
  CHECK(bar.writes_to(0x611020 + 20 * 12).back() == 0x90000000u);
  // Vblank enables.
  CHECK(nv_evo_set_vblank(bar, c, ctx, 5, true) == NvEvoStatus::Ok && (bar.peek(0x611d80 + 20) & 4));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 5, false) == NvEvoStatus::Ok && !(bar.peek(0x611d80 + 20) & 4));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 8, true) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_set_vblank(bar, c, NvEvoInterruptContext{0x3, true}, 0, true) == NvEvoStatus::BadArgument);   // GV100 has no GSP-RM
  CHECK(nv_evo_service_interrupt(bar, c, NvEvoInterruptContext{0x3, true}, r) == NvEvoStatus::BadArgument);
  bar.set_dead(true);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::DeviceLost);
}

void gsp(uint32_t chipset) {
  RegisterModel bar("bar0", 0x1000000);
  const NvEvoChip c = chip(chipset);
  const bool gb202 = c.display == NvEvoDisplayImpl::Gb202;
  const NvEvoInterruptContext ctx{0x5, true};
  bar.poke(0x611c00, 0x2);
  bar.poke(0x611c04, 0x2);   // head 1 does not exist in this context
  bar.poke(0x611c08, 0x0);
  NvEvoInterruptReport r;
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::Ok);
  CHECK(r.vblank_heads == 0x1 && r.any);
  CHECK(bar.writes_to(0x611800) == std::vector<uint64_t>{2} && bar.writes_to(0x611804).empty() && bar.writes_to(0x611808).empty());
  CHECK(bar.writes_to(0x611f34).size() == (gb202 ? 1u : 0u));
  CHECK(bar.read_count(0x611ec0) == 0);   // the rest is GSP-RM's
  const uint32_t en = gb202 ? 0x611ef0u + 8 : 0x611d80u + 8;
  bar.clear_log();
  CHECK(nv_evo_set_vblank(bar, c, ctx, 2, true) == NvEvoStatus::Ok);
  CHECK(bar.wrote_in_order({{0x611808, 2}, {en, 2}}));
  CHECK(nv_evo_set_vblank(bar, c, ctx, 2, false) == NvEvoStatus::Ok && (bar.peek(en) & 2) == 0);
  if (c.gsp == NvEvoGsp::Required) {
    CHECK(nv_evo_service_interrupt(bar, c, NvEvoInterruptContext{0x5, false}, r) == NvEvoStatus::Unsupported);
    CHECK(nv_evo_set_vblank(bar, c, NvEvoInterruptContext{0x5, false}, 0, true) == NvEvoStatus::Unsupported);
  }
  bar.set_dead(true);
  CHECK(nv_evo_service_interrupt(bar, c, ctx, r) == NvEvoStatus::DeviceLost);
}

}  // namespace

int main() {
  decode();
  nv04();
  evo1();
  evo2(0xe4);
  evo2(0x134);
  nvd();
  gsp(0x162);
  gsp(0x172);
  gsp(0x1a2);
  NvEvoInterruptReport r;
  RegisterModel bar("bar0", 0x1000000);
  CHECK(nv_evo_service_interrupt(bar, chip(0x170), NvEvoInterruptContext{}, r) == NvEvoStatus::Unsupported);
  if (g_failed) {
    printf("NvEvoInterruptTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoInterruptTest: all passed\n");
  return 0;
}
