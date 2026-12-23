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

// The register side of the supervisor of the NvEvo unit (DisplayEvo.md 12.3.2 and 12.3.6) against a register model: stage numbers, the
// per-head flags of each generation (stage 1's extra EVO1 bit, the write of 0 after use), the release, the armed and assembly head state
// and the OR state of every generation, the link masks of the SOR protocols, and the failure cases.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"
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

void stages() {
  CHECK(nv_evo_super_stage(0) == 0 && nv_evo_super_stage(1) == 1 && nv_evo_super_stage(2) == 2 && nv_evo_super_stage(4) == 3);
  CHECK(nv_evo_super_stage(6) == 2 && nv_evo_super_stage(0x8) == 0);
}

void heads_evo1() {
  RegisterModel bar("bar0", 0x1000000);
  const NvEvoChip c = chip(0x50);
  NvEvoSuperHeads h;
  bar.poke(0x610030, 0x20u | (0x200u << 1) | (0x80u << 1));   // head 0: stage-1 bit only; head 1: changing, clock change
  CHECK(nv_evo_super_heads(bar, c, 1, 0x3, h) == NvEvoStatus::Ok && h.affected == 0x3 && h.clock_change == 0x2);
  CHECK(nv_evo_super_heads(bar, c, 2, 0x3, h) == NvEvoStatus::Ok && h.affected == 0x2 && h.clock_change == 0x2);
  CHECK(nv_evo_super_heads(bar, c, 2, 0x1, h) == NvEvoStatus::Ok && h.affected == 0 && h.clock_change == 0);
  CHECK(bar.write_count() == 0);   // EVO1 flags are not cleared by the driver
  nv_evo_super_release(bar, c);
  CHECK(bar.writes_to(0x610030) == std::vector<uint64_t>{0x80000000u});
  CHECK(nv_evo_super_heads(bar, c, 0, 0x3, h) == NvEvoStatus::BadArgument && nv_evo_super_heads(bar, c, 4, 0x3, h) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_super_heads(bar, chip(0x20), 1, 0x3, h) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(nv_evo_super_heads(bar, c, 1, 0x3, h) == NvEvoStatus::DeviceLost);
}

void heads_later(uint32_t chipset, uint32_t reg0, uint32_t stride, uint32_t release) {
  RegisterModel bar("bar0", 0x1000000);
  const NvEvoChip c = chip(chipset);
  NvEvoSuperHeads h;
  bar.poke(reg0, 0x1000);
  bar.poke(reg0 + 2 * stride, 0x11000);
  bar.poke(reg0 + 3 * stride, 0x11000);   // head 3 not in the mask: untouched
  CHECK(nv_evo_super_heads(bar, c, 2, 0x7, h) == NvEvoStatus::Ok && h.affected == 0x5 && h.clock_change == 0x4);
  CHECK(bar.peek(reg0) == 0 && bar.peek(reg0 + 2 * stride) == 0 && bar.peek(reg0 + 3 * stride) == 0x11000);
  CHECK(bar.writes_to(reg0 + stride).size() == 1);   // every head of the mask is cleared
  nv_evo_super_release(bar, c);
  CHECK(bar.writes_to(release) == std::vector<uint64_t>{0x80000000u});
  bar.set_dead(true);
  CHECK(nv_evo_super_heads(bar, c, 3, 0x1, h) == NvEvoStatus::DeviceLost);
}

void head_state() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoHeadState s;
  // EVO1, head 1, armed: words at 0x610ae8 + 0x540 + 4.
  const uint32_t b1 = 0x610ae8 + 0x540 + 4;
  bar.poke(b1 + 0x00, (45u << 16) | 280);
  bar.poke(b1 + 0x08, (1125u << 16) | 2200);
  bar.poke(b1 + 0x10, (1125u << 16) | 2200);
  bar.poke(b1 + 0x18, (5u << 16) | 44);
  bar.poke(0x610ad0 + 0x540 + 4, 148500);
  CHECK(nv_evo_read_head_state(bar, chip(0x94), 1, true, s) == NvEvoStatus::Ok);
  CHECK(s.pixel_clock_hz == 148500000u && s.h_total == 2200 && s.v_total == 1125 && s.h_sync_end == 44 && s.v_sync_end == 5 && s.h_blank_end == 280 &&
        s.v_blank_end == 45);
  CHECK(nv_evo_read_head_state(bar, chip(0x94), 1, false, s) == NvEvoStatus::Ok && s.pixel_clock_hz == 0);
  CHECK(nv_evo_read_head_state(bar, chip(0x94), 2, true, s) == NvEvoStatus::BadArgument);
  // EVO2, head 2 assembly at 0x660000 + 0x600.
  const uint32_t b2 = 0x660000 + 2 * 0x300;
  bar.poke(b2 + 0x404, 5u << 6);
  bar.poke(b2 + 0x414, (806u << 16) | 1344);
  bar.poke(b2 + 0x420, (771u << 16) | 1184);
  bar.poke(b2 + 0x450, 65000000);
  CHECK(nv_evo_read_head_state(bar, chip(0xe4), 2, false, s) == NvEvoStatus::Ok);
  CHECK(s.pixel_clock_hz == 65000000 && s.depth == 5 && s.h_total == 1344 && s.v_blank_start == 771);
  // NVDisplay: head 1 armed at 0x682000 + 0x400 + 0x8000; GB202 stride 0x800 and the 1000/1001 bit.
  const uint32_t b3 = 0x682000 + 0x400 + 0x8000;
  bar.poke(b3 + 0x004, 4u << 4);
  bar.poke(b3 + 0x00c, 594000000);
  bar.poke(b3 + 0x064, (2250u << 16) | 4400);
  CHECK(nv_evo_read_head_state(bar, chip(0x140), 1, true, s) == NvEvoStatus::Ok);
  CHECK(s.pixel_clock_hz == 594000000 && s.depth == 4 && s.h_total == 4400 && s.v_total == 2250 && !s.clock_1000_1001);
  const uint32_t b4 = 0x682000 + 0x800;
  bar.poke(b4 + 0x00c, 0x80000000u | 148500000u);
  CHECK(nv_evo_read_head_state(bar, chip(0x1a2), 1, false, s) == NvEvoStatus::Ok && s.pixel_clock_hz == 148500000u && s.clock_1000_1001);
  CHECK(nv_evo_read_head_state(bar, chip(0x140), 8, false, s) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_read_head_state(bar, chip(0x20), 0, false, s) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(nv_evo_read_head_state(bar, chip(0xe4), 0, true, s) == NvEvoStatus::DeviceLost);
}

void or_state() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoOrState o;
  // NV50 SOR 1 armed at 0x610b70 + 8 + 4; G94 SOR 3 assembly at 0x610794 + 24; GT200 keeps the NV50 address.
  bar.poke(0x610b70 + 8 + 4, (5u << 16) | (0x5u << 8) | 0x2u);
  CHECK(nv_evo_read_or_state(bar, chip(0x50), NvEvoOrType::Sor, 1, true, o) == NvEvoStatus::Ok);
  CHECK(o.head_mask == 2 && o.protocol == sor_protocol::kTmdsDual && o.depth == 5 && o.link_mask == 3);
  CHECK(nv_evo_read_or_state(bar, chip(0xa0), NvEvoOrType::Sor, 1, true, o) == NvEvoStatus::Ok && o.protocol == 5);
  CHECK(nv_evo_read_or_state(bar, chip(0x50), NvEvoOrType::Sor, 2, true, o) == NvEvoStatus::BadArgument);
  bar.poke(0x610794 + 24, (0x9u << 8) | 0x1u);
  CHECK(nv_evo_read_or_state(bar, chip(0x94), NvEvoOrType::Sor, 3, false, o) == NvEvoStatus::Ok && o.protocol == sor_protocol::kDpB && o.link_mask == 2);
  bar.poke(0x610b58 + 16 + 4, 0x00050101u);
  CHECK(nv_evo_read_or_state(bar, chip(0x94), NvEvoOrType::Dac, 2, true, o) == NvEvoStatus::Ok && o.head_mask == 1 && o.depth == 0 && o.link_mask == 1);
  bar.poke(0x610b80 + 8, 0x00020102u);
  CHECK(nv_evo_read_or_state(bar, chip(0x94), NvEvoOrType::Pior, 1, false, o) == NvEvoStatus::Ok && o.head_mask == 2 && o.depth == 2);
  CHECK(nv_evo_read_or_state(bar, chip(0x94), NvEvoOrType::Pior, 3, false, o) == NvEvoStatus::BadArgument);
  // EVO2: armed at 0x640200, assembly + 0x20000; head mask 3:0.
  bar.poke(0x640200 + 7 * 0x20, 0x0000080cu);
  bar.poke(0x660200 + 7 * 0x20, 0x00000101u);
  CHECK(nv_evo_read_or_state(bar, chip(0x126), NvEvoOrType::Sor, 7, true, o) == NvEvoStatus::Ok && o.head_mask == 0xc && o.protocol == sor_protocol::kDpA);
  CHECK(nv_evo_read_or_state(bar, chip(0x126), NvEvoOrType::Sor, 7, false, o) == NvEvoStatus::Ok && o.head_mask == 1 && o.protocol == 1);
  bar.poke(0x640180 + 3 * 0x20, 0x00000004u);
  CHECK(nv_evo_read_or_state(bar, chip(0xd9), NvEvoOrType::Dac, 3, true, o) == NvEvoStatus::Ok && o.head_mask == 4 && o.protocol == 0);
  CHECK(nv_evo_read_or_state(bar, chip(0xd9), NvEvoOrType::Pior, 0, true, o) == NvEvoStatus::BadArgument);
  // NVDisplay: SOR only, armed + 0x8000, head mask 7:0.
  bar.poke(0x688300 + 2 * 0x20, 0x00000880u);
  CHECK(nv_evo_read_or_state(bar, chip(0x172), NvEvoOrType::Sor, 2, true, o) == NvEvoStatus::Ok && o.head_mask == 0x80 && o.protocol == 8);
  CHECK(nv_evo_read_or_state(bar, chip(0x172), NvEvoOrType::Dac, 0, true, o) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_read_or_state(bar, chip(0x172), NvEvoOrType::Sor, 8, true, o) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_read_or_state(bar, chip(0x10), NvEvoOrType::Dac, 0, true, o) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(nv_evo_read_or_state(bar, chip(0x172), NvEvoOrType::Sor, 0, true, o) == NvEvoStatus::DeviceLost);
  // Link masks.
  CHECK(nv_evo_sor_link_mask(sor_protocol::kTmdsA) == 1 && nv_evo_sor_link_mask(sor_protocol::kTmdsB) == 2 && nv_evo_sor_link_mask(sor_protocol::kDpA) == 1 &&
        nv_evo_sor_link_mask(sor_protocol::kLvdsCustom) == 1 && nv_evo_sor_link_mask(sor_protocol::kCustom) == 1);
}

}  // namespace

int main() {
  stages();
  heads_evo1();
  heads_later(0xd9, 0x6101d4, 0x800, 0x6101d0);
  heads_later(0x164, 0x6107ac, 4, 0x6107a8);
  head_state();
  or_state();
  if (g_failed) {
    printf("NvEvoSupervisorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoSupervisorTest: all passed\n");
  return 0;
}
