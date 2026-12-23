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

// NvVbiosPstate: building P-states (docs/Hardware/Nvidia/VideoBios.PerfTables.md section 2, "Building P-states") from a version 0x40
// perf table, the boost table (core domains clamped, no percentage), the cstep table (clock states from the highest index down, the
// unreachable ones dropped by the vmap minimum against the regulator maximum) and the vpstate base / boost clocks. The expected clocks
// are worked out by hand below; the tables are also parsed after every truncation and every single-bit flip.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPstate.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPerf = 0x1000, kCstep = 0x1100, kBoost = 0x1200, kVpstate = 0x1300, kVmap = 0x1400;
constexpr uint32_t kStride = 0x0c + 5 * 2;

VbiosBuilder pstate_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 0x10, kImageTypePcAt, true);
  // Perf 0x40: header 7, entries of 0x0c bytes, five 2-byte domain sub-entries, three entries.
  b.bytes(kPerf, {0x40, 7, 0x0c, 2, 5, 3, 0});
  const uint32_t e0 = kPerf + 7;
  b.u8(e0, 0x0f);
  b.u8(e0 + 2, 0x30);
  b.u8(e0 + 0x0b, 2);
  const uint16_t mhz0[5] = {1500, 800, 600, 3505, 400};
  for (uint32_t d = 0; d < 5; ++d) b.u16(e0 + 0x0c + 2 * d, mhz0[d]);
  b.u8(e0 + kStride, 0xff);
  const uint32_t e2 = e0 + 2 * kStride;
  b.u8(e2, 0x07);
  b.u8(e2 + 2, 0x10);
  const uint16_t mhz2[5] = {1600, 700, 500, 810, 300};
  for (uint32_t d = 0; d < 5; ++d) b.u16(e2 + 0x0c + 2 * d, mhz2[d]);
  // Cstep: one entry (P-state 0x0f, highest extra 2), four 5-byte extra entries.
  b.bytes(kCstep, {0x10, 6, 4, 1, 5, 4});
  b.bytes(kCstep + 6, {0xe0, 0x01, 0, 2});
  const uint32_t x = kCstep + 6 + 4;
  b.u16(x, 500);
  b.u8(x + 4, 50);
  b.u16(x + 5, 1000);
  b.u8(x + 5 + 4, 150);
  b.u16(x + 10, 1300);
  b.u8(x + 10 + 4, 90);
  b.u16(x + 15, 1400);
  b.u8(x + 15 + 4, 60);
  // Boost: P-state 0x0f limited to 300 - 1200 MHz; domain 1 at 90 % within 900 - 1100 MHz.
  b.bytes(kBoost, {0x11, 6, 6, 6, 1, 1});
  b.bytes(kBoost + 6, {0xe0, 0x01});
  b.u16(kBoost + 8, 300);
  b.u16(kBoost + 10, 1200);
  b.bytes(kBoost + 12, {1, 90});
  b.u16(kBoost + 14, 900);
  b.u16(kBoost + 16, 1100);
  // Vpstate: header 0x12 (boost index 1 at +0x10, base index 0 at +0x11, nouveau's base 1 at +0x0f), two entries of 5 + 2 bytes.
  b.bytes(kVpstate, {0x10, 0x12, 5, 2, 1, 2});
  b.u8(kVpstate + 0x0f, 1);
  b.u8(kVpstate + 0x10, 1);
  b.u8(kVpstate + 0x11, 0);
  b.u8(kVpstate + 0x12, 0x0f);
  b.u16(kVpstate + 0x12 + 5, 1000);
  b.u8(kVpstate + 0x12 + 7, 0x0f);
  b.u16(kVpstate + 0x12 + 7 + 5, 1500);
  // Vmap 0x10: header 5, 51 entries of 0x14 bytes; entry 50 has min 700 mV.
  b.bytes(kVmap, {0x10, 5, 0x14, 51, 0});
  b.u32(kVmap + 5 + 50 * 0x14, 700000);
  b.u32(kVmap + 5 + 50 * 0x14 + 4, 900000);
  return b;
}

NvVbiosRom open_rom(const VbiosBuilder& b) {
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  return rom;
}

struct Tables {
  NvVbiosPerfHeader perf;
  NvVbiosCstepHeader cstep;
  NvVbiosBoostHeader boost;
  NvVbiosVpstateHeader vpstate;
  NvVbiosVmapTable vmap;
};

Tables tables(const NvVbiosRom& rom) {
  Tables t;
  CHECK(parse_perf_header(rom, kPerf, false, &t.perf) == NvVbiosTableStatus::Ok);
  CHECK(parse_cstep_header(rom, kCstep, &t.cstep) == NvVbiosTableStatus::Ok);
  CHECK(parse_boost_header(rom, kBoost, &t.boost) == NvVbiosTableStatus::Ok);
  CHECK(parse_vpstate_header(rom, kVpstate, &t.vpstate) == NvVbiosTableStatus::Ok);
  CHECK(parse_vmap_table(rom, kVmap, &t.vmap) == NvVbiosTableStatus::Ok);
  return t;
}

NvVbiosPstateInputs inputs_of(const Tables& t) {
  NvVbiosPstateInputs in;
  in.perf = &t.perf;
  in.chipset = 0xe4;
  in.core_domains = core_domain_mask(in.chipset);
  in.boost = &t.boost;
  in.cstep = &t.cstep;
  in.regulator_max_uv = 1000000;
  return in;
}

void test_pstates() {
  CHECK(core_domain_mask(0xe4) == 0x17 && core_domain_mask(0x134) == 0x17 && core_domain_mask(0xc0) == 0 && core_domain_mask(0xa3) == 0);
  VbiosBuilder b = pstate_rom();
  NvVbiosRom rom = open_rom(b);
  const Tables t = tables(rom);
  const NvVbiosPstateInputs in = inputs_of(t);
  NvVbiosPstate p;
  CHECK(build_pstate(rom, in, 0, &p) == NvVbiosTableStatus::Ok && p.entry.pstate == 0x0f && p.entry.voltage_id == 0x30);
  CHECK(p.entry.pcie == NvVbiosPcieSpeed::Gen3 && p.domain_count == 5 && p.boost_applied && p.has_cstep && p.cstep_highest == 2);
  // d0 1500 -> 1200 (entry max); d1 800 -> 900 (sub min, no percentage when building); d2 600 inside; d3 not core; d4 400 inside.
  CHECK(p.domain_khz[0] == 1200000 && p.domain_khz[1] == 900000 && p.domain_khz[2] == 600000 && p.domain_khz[3] == 3505000);
  CHECK(p.domain_khz[4] == 400000 && p.entry.domain_khz[0] == 1500000);
  CHECK(build_pstate(rom, in, 1, &p) == NvVbiosTableStatus::Absent);
  CHECK(build_pstate(rom, in, 3, &p) == NvVbiosTableStatus::Absent);
  // P-state 7: no boost entry, no cstep entry.
  CHECK(build_pstate(rom, in, 2, &p) == NvVbiosTableStatus::Ok && p.entry.pstate == 0x07 && !p.boost_applied && !p.has_cstep);
  CHECK(p.domain_khz[0] == 1600000 && p.domain_khz[3] == 810000);
  NvVbiosClockState storage[8];
  NvVbiosClockStateList list;
  CHECK(build_clock_states(rom, in, p, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Absent && list.count == 0);
  // Without a boost table nothing is clamped; on a GF100 nothing is a core domain.
  NvVbiosPstateInputs plain = in;
  plain.boost = nullptr;
  CHECK(build_pstate(rom, plain, 0, &p) == NvVbiosTableStatus::Ok && p.domain_khz[0] == 1500000 && !p.boost_applied);
  plain = in;
  plain.core_domains = core_domain_mask(0xc0);
  CHECK(build_pstate(rom, plain, 0, &p) == NvVbiosTableStatus::Ok && p.domain_khz[0] == 1500000 && !p.boost_applied);
  NvVbiosPstateInputs none;
  CHECK(build_pstate(rom, none, 0, &p) == NvVbiosTableStatus::Invalid);
}

void test_clock_states() {
  VbiosBuilder b = pstate_rom();
  NvVbiosRom rom = open_rom(b);
  const Tables t = tables(rom);
  NvVbiosPstateInputs in = inputs_of(t);
  NvVbiosPstate p;
  CHECK(build_pstate(rom, in, 0, &p) == NvVbiosTableStatus::Ok);
  NvVbiosClockState storage[8];
  NvVbiosClockStateList list;
  // Extras 2, 1, 0 (3 is beyond the P-state's highest); extra 1 needs 1.5 V (id 150 x 10 mV) and is dropped.
  CHECK(build_clock_states(rom, in, p, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Ok);
  CHECK(list.count == 2 && list.dropped_unreachable == 1 && list.dropped_unknown_voltage == 0);
  const NvVbiosClockState& s0 = storage[0];
  CHECK(s0.cstep_index == 2 && s0.voltage_id == 90 && s0.min_uv == 900000 && s0.cstep_khz == 1300000);
  // Core domains take 1300 MHz clamped (1200; domain 1 also by its sub-entry: 1100); domain 3 keeps the P-state's memory clock.
  CHECK(s0.domain_khz[0] == 1200000 && s0.domain_khz[1] == 1100000 && s0.domain_khz[2] == 1200000 && s0.domain_khz[3] == 3505000);
  CHECK(s0.domain_khz[4] == 1200000);
  const NvVbiosClockState& s1 = storage[1];
  CHECK(s1.cstep_index == 0 && s1.voltage_id == 50 && s1.cstep_khz == 500000 && s1.domain_khz[0] == 500000 && s1.domain_khz[1] == 900000);
  CHECK(s1.domain_khz[3] == 3505000);
  // No regulator maximum: nothing dropped.
  NvVbiosPstateInputs open = in;
  open.regulator_max_uv = 0;
  CHECK(build_clock_states(rom, open, p, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Ok && list.count == 3);
  CHECK(storage[1].cstep_index == 1 && storage[1].min_uv == 1500000);
  // Too little storage.
  CHECK(build_clock_states(rom, open, p, ArrayView<NvVbiosClockState>(storage, 2), &list) == NvVbiosTableStatus::Invalid);
  // A vmap that only knows ids 0 - 50: ids 90 and 150 cannot be evaluated, id 50 gives 700 mV.
  NvVbiosPstateInputs mapped = in;
  mapped.vmap = &t.vmap;
  CHECK(build_clock_states(rom, mapped, p, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Ok);
  CHECK(list.count == 1 && list.dropped_unknown_voltage == 2 && storage[0].cstep_index == 0 && storage[0].min_uv == 700000);
  // A highest index past the extras.
  NvVbiosPstate bad = p;
  bad.cstep_highest = 4;
  CHECK(build_clock_states(rom, in, bad, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Invalid);
  // Not a 0x40 P-state.
  bad = p;
  bad.domain_count = 0;
  CHECK(build_clock_states(rom, in, bad, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Absent);
  NvVbiosPstateInputs nocstep = in;
  nocstep.cstep = nullptr;
  CHECK(build_clock_states(rom, nocstep, p, ArrayView<NvVbiosClockState>(storage, 8), &list) == NvVbiosTableStatus::Absent);
}

void test_limits() {
  VbiosBuilder b = pstate_rom();
  NvVbiosRom rom = open_rom(b);
  Tables t = tables(rom);
  NvVbiosGraphicsClockLimits l;
  CHECK(graphics_clock_limits(rom, t.vpstate, &l) == NvVbiosTableStatus::Ok && l.has_base && l.base_khz == 1000000);
  CHECK(l.has_boost && l.boost_khz == 1500000 && l.cap(1600000) == 1500000 && l.cap(1400000) == 1400000);
  t.vpstate.boost_index = 0xff;
  CHECK(graphics_clock_limits(rom, t.vpstate, &l) == NvVbiosTableStatus::Ok && l.has_base && !l.has_boost && l.cap(1600000) == 1600000);
  t.vpstate.base_index = 2;
  CHECK(graphics_clock_limits(rom, t.vpstate, &l) == NvVbiosTableStatus::Invalid);
}

void parse_all(const NvVbiosRom& rom) {
  Tables t;
  NvVbiosPstateInputs in;
  if (parse_perf_header(rom, kPerf, false, &t.perf) != NvVbiosTableStatus::Ok) return;
  in.perf = &t.perf;
  in.chipset = 0xe4;
  in.core_domains = kCoreDomainsGk104;
  in.regulator_max_uv = 1000000;
  if (parse_cstep_header(rom, kCstep, &t.cstep) == NvVbiosTableStatus::Ok) in.cstep = &t.cstep;
  if (parse_boost_header(rom, kBoost, &t.boost) == NvVbiosTableStatus::Ok) in.boost = &t.boost;
  if (parse_vmap_table(rom, kVmap, &t.vmap) == NvVbiosTableStatus::Ok) in.vmap = &t.vmap;
  NvVbiosClockState storage[256];
  for (uint32_t i = 0; i < 4; ++i) {
    NvVbiosPstate p;
    if (build_pstate(rom, in, i, &p) != NvVbiosTableStatus::Ok) continue;
    NvVbiosClockStateList list;
    if (build_clock_states(rom, in, p, ArrayView<NvVbiosClockState>(storage, 256), &list) == NvVbiosTableStatus::Ok) CHECK(list.count <= 256);
  }
  NvVbiosGraphicsClockLimits l;
  if (parse_vpstate_header(rom, kVpstate, &t.vpstate) == NvVbiosTableStatus::Ok) (void)graphics_clock_limits(rom, t.vpstate, &l);
}

void test_truncation_and_flips() {
  const VbiosBuilder b = pstate_rom();
  const std::vector<uint8_t> good = b.rom;
  for (size_t length = kPerf; length <= good.size(); ++length) {
    NvVbiosRom rom;
    if (rom.open(ConstByteView(good.data(), length)) == NvVbiosRomStatus::Ok) parse_all(rom);
  }
  std::vector<uint8_t> copy = good;
  for (size_t at = kPerf; at < kVmap + 5; ++at) {
    if (good[at] == 0 && (at & 0xff) > 0x50) continue;
    for (int bitno = 0; bitno < 8; ++bitno) {
      copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
      NvVbiosRom rom;
      if (rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok) parse_all(rom);
      copy[at] = good[at];
    }
  }
}

}  // namespace

int main() {
  test_pstates();
  test_clock_states();
  test_limits();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosPstateTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosPstateTest: all passed\n");
  return 0;
}
