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

// GT frequency (Xe2Xe3.md 15.1): the ratio conversion for every 9-bit ratio, the capability and actual-frequency registers of both
// GTs, a dead device, the ring-frequency table against the pcode model (every entry, the stop at the first error, a mailbox that
// never finishes, an empty range), the 1200 MHz floor per platform and GT, the start-up clamps and the GGTT-restore caps.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Frequency.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

void test_conversion() {
  for (uint32_t r = 0; r < 512; ++r) {
    const double exact = r * 50.0 / 3.0;
    const uint32_t want = static_cast<uint32_t>(exact + 0.5);
    CHECK(frequency_ratio_to_mhz(r) == want);
  }
}

void test_caps() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  // Primary: RP0 ratio 168 (2800 MHz), RPn 24 (400 MHz), RPe 60 (1000), RPa 90 (1500); other bits set around the fields.
  dev.regs.poke(0x138000, 0xFE00'0000u | (24u << 16) | 168u | (0x7Fu << 9));
  dev.regs.poke(0x13800C, 0xFFFF'FE00u | 60u);
  dev.regs.poke(0x138008, 0xFFFF'FE00u | 90u);
  dev.regs.poke(0x0C60, (3u << 9) | 150u);
  // Media: RP0 81 (1350), RPn 18 (300), RPe 27 (450), RPa 54 (900).
  dev.regs.poke(0x138020, (18u << 16) | 81u);
  dev.regs.poke(0x13802C, 27u);
  dev.regs.poke(0x138028, 54u);
  dev.regs.poke(0x380C60, 0x1FF);
  const Xe2FrequencyCaps p = read_frequency_caps(mmio, Gt::Primary);
  CHECK(!p.dead && p.rp0_mhz == 2800 && p.rpn_mhz == 400 && p.rpe_mhz == 1000 && p.rpa_mhz == 1500);
  const Xe2FrequencyCaps m = read_frequency_caps(mmio, Gt::Media);
  CHECK(!m.dead && m.rp0_mhz == 1350 && m.rpn_mhz == 300 && m.rpe_mhz == 450 && m.rpa_mhz == 900);
  CHECK(read_actual_frequency_mhz(mmio, Gt::Primary) == 2500 && read_actual_frequency_mhz(mmio, Gt::Media) == 8517);
  // Nothing written.
  CHECK(dev.regs.write_count() == 0);
  dev.regs.set_dead(true);
  CHECK(read_frequency_caps(mmio, Gt::Primary).dead && read_frequency_caps(mmio, Gt::Media).rp0_mhz == 0);
}

void test_ring_table() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Pcode pcode(mmio, time);
  std::vector<FakeIntelXe2Device::PcodeRequest> seen;
  uint32_t fail_at = 0;   // 1-based command that answers error 0x10 (0: none)
  dev.set_pcode_handler([&](const FakeIntelXe2Device::PcodeRequest& r) {
    seen.push_back(r);
    FakeIntelXe2Device::PcodeAnswer a;
    if (seen.size() == fail_at) a.error = 0x10;
    return a;
  });
  Xe2FrequencyCaps caps;
  caps.rpn_mhz = 400;
  caps.rp0_mhz = 2800;
  RingTableResult r = send_ring_frequency_table(pcode, caps);
  CHECK(r.status == PcodeStatus::Ok && !r.skipped && r.entries == 49 && seen.size() == 49);
  for (uint32_t i = 0; i < seen.size(); ++i) {
    const uint32_t f = 8 + i;
    CHECK(seen[i].command == 0x08 && seen[i].param1 == 0 && seen[i].param2 == 0 && seen[i].data0 == ((f << 16) | f) && seen[i].data1 == 0);
  }
  // Rounding of the ends: 417 MHz (25 ratio) rounds to 8, 2783 MHz (167) to 56.
  seen.clear();
  caps.rpn_mhz = 417;
  caps.rp0_mhz = 2783;
  r = send_ring_frequency_table(pcode, caps);
  CHECK(r.entries == 49 && seen.front().data0 == ((8u << 16) | 8u) && seen.back().data0 == ((56u << 16) | 56u));
  // The first error stops the table.
  seen.clear();
  fail_at = 3;
  r = send_ring_frequency_table(pcode, caps);
  CHECK(r.status == PcodeStatus::FrequencyOutOfRange && r.entries == 2 && seen.size() == 3);
  fail_at = 0;
  // No range: nothing sent.
  seen.clear();
  caps.rpn_mhz = caps.rp0_mhz = 1200;
  r = send_ring_frequency_table(pcode, caps);
  CHECK(r.skipped && r.entries == 0 && seen.empty());
  caps.rpn_mhz = 1300;
  caps.rp0_mhz = 1200;
  CHECK(send_ring_frequency_table(pcode, caps).skipped && seen.empty());
  // A mailbox that never finishes: the time-out of the first entry.
  caps.rpn_mhz = 400;
  caps.rp0_mhz = 500;
  dev.set_pcode_never_done(true);
  r = send_ring_frequency_table(pcode, caps);
  CHECK(r.status == PcodeStatus::Timeout && r.entries == 0);
  dev.set_pcode_never_done(false);
  // A dead device.
  dev.regs.set_dead(true);
  CHECK(send_ring_frequency_table(pcode, caps).status != PcodeStatus::Ok);
}

void test_rules() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  const Xe2Identity bmg = identity_of(0xE220, 2001, 1301);
  const Xe2Identity g21 = identity_of(0xE20B, 2001, 1301);
  const Xe2Identity ptl = identity_of(0xB080, 3000, 3000);
  const Xe2Identity cri = identity_of(0x674C, 3511, 3503);
  CHECK(minimum_frequency_floor_mhz(lnl, Gt::Primary) == 0 && minimum_frequency_floor_mhz(lnl, Gt::Media) == 0);
  CHECK(minimum_frequency_floor_mhz(ptl, Gt::Primary) == 0);
  CHECK(minimum_frequency_floor_mhz(bmg, Gt::Primary) == 1200 && minimum_frequency_floor_mhz(bmg, Gt::Media) == 0);
  CHECK(minimum_frequency_floor_mhz(g21, Gt::Primary) == 1200 && minimum_frequency_floor_mhz(g21, Gt::Media) == 1200);
  CHECK(minimum_frequency_floor_mhz(cri, Gt::Primary) == 1200 && minimum_frequency_floor_mhz(cri, Gt::Media) == 0);

  Xe2FrequencyCaps caps;
  caps.rp0_mhz = 2800;
  caps.rpn_mhz = 400;
  caps.rpe_mhz = 1000;
  Xe2FrequencyLimits l = start_limits(caps, {}, 0);
  CHECK(l.min_mhz == 400 && l.max_mhz == 2800);
  l = start_limits(caps, {0, 3000}, 0);   // above RP0: clamped
  CHECK(l.max_mhz == 2800);
  l = start_limits(caps, {3000, 0}, 0);
  CHECK(l.min_mhz == 2800);
  l = start_limits(caps, {500, 2000}, 1200);   // the floor raises the minimum
  CHECK(l.min_mhz == 1200 && l.max_mhz == 2000);
  l = start_limits(caps, {1500, 0}, 1200);
  CHECK(l.min_mhz == 1500);
  caps.rp0_mhz = 1000;   // a floor above RP0 stops at RP0
  l = start_limits(caps, {}, 1200);
  CHECK(l.min_mhz == 1000 && l.max_mhz == 1000);

  caps.rp0_mhz = 2800;
  const Xe2FrequencyLimits current{500, 2600};
  l = ggtt_restore_limits(caps, Gt::Primary, false, current);
  CHECK(l.min_mhz == 500 && l.max_mhz == 2600);
  l = ggtt_restore_limits(caps, Gt::Primary, true, current);
  CHECK(l.min_mhz == 1000 && l.max_mhz == 2133);
  l = ggtt_restore_limits(caps, Gt::Media, true, current);
  CHECK(l.min_mhz == 800 && l.max_mhz == 800);
  caps.rp0_mhz = 700;
  caps.rpe_mhz = 600;
  l = ggtt_restore_limits(caps, Gt::Media, true, current);
  CHECK(l.min_mhz == 600 && l.max_mhz == 700);
}

}  // namespace

int main() {
  test_conversion();
  test_caps();
  test_ring_table();
  test_rules();
  if (g_failed != 0) {
    printf("IntelXe2FrequencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2FrequencyTest: all passed\n");
  return 0;
}
