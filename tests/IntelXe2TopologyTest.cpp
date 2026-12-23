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

// Clocks (Xe2Xe3.md 7.3), topology fuses (7.4), the steering targets (6.3) and the compute slice assignment (7.6).
#include <stdio.h>
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t rpm(uint32_t crystal, uint32_t shift) { return (crystal << 3) | (shift << 1); }

void test_clock() {
  Xe2Clock c = decode_clock(rpm(0, 3));
  CHECK(c.valid && c.crystal_hz == 24'000'000 && c.reference_hz == 24'000'000 && c.timestamp_base_ps == 83'333);
  c = decode_clock(rpm(1, 3));
  CHECK(c.valid && c.crystal_hz == 19'200'000 && c.reference_hz == 19'200'000 && c.timestamp_base_ps == 52'083);
  c = decode_clock(rpm(2, 2));
  CHECK(c.valid && c.crystal_hz == 38'400'000 && c.reference_hz == 19'200'000 && c.timestamp_base_ps == 52'083);
  c = decode_clock(rpm(3, 0));
  CHECK(c.valid && c.crystal_hz == 25'000'000 && c.reference_hz == 3'125'000 && c.timestamp_base_ps == 80'000);
  for (uint32_t code = 4; code < 8; ++code) {
    c = decode_clock(rpm(code, 3));
    CHECK(!c.valid && c.reference_hz == 0);
    CHECK(ticks_to_ns(c, 1000) == 0 && idle_delay_to_ns(c, 10) == 0 && ns_to_idle_delay(c, 5000) == 0);
  }
  // Other bits do not matter.
  CHECK(!decode_clock(0x38).valid);   // crystal code 7
  CHECK(decode_clock(rpm(1, 3) | 0xFFFF0001u).crystal_hz == 19'200'000);

  c = decode_clock(rpm(1, 3));
  CHECK(ticks_to_ns(c, 19'200'000) == 1'000'000'000);
  CHECK(ticks_to_ns(c, 192) == 10'000);
  CHECK(ticks_to_ns(c, ~uint64_t{0}) > 0);   // no overflow trap (UBSan)
  // RING_IDLEDLY: units of 8 timestamp bases. 12 units at 52.083 ns = 4999.968 ns.
  CHECK(idle_delay_to_ns(c, 12) == 4999);
  CHECK(ns_to_idle_delay(c, 5000) == 13);    // rounded up: the delay is never shorter than asked
  CHECK(ns_to_idle_delay(c, 4999) == 12);
  CHECK(ns_to_idle_delay(c, ~uint64_t{0}) == (1u << 21) - 1);
  CHECK(ns_to_idle_delay(c, 0) == 0);

  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x380D00, rpm(0, 3));
  CHECK(read_clock(mmio, Gt::Media).crystal_hz == 24'000'000);
  CHECK(dev.regs.read_count(0x380D00) == 1 && dev.regs.read_count(0xD00) == 0);
}

void test_topology_xe2() {
  Xe2Fuses f;
  f.geometry_dss[0] = 0x0000000F;
  f.geometry_dss[1] = 0x1;
  f.compute_dss[0] = 0x000000F0;
  f.eu_enable = 0xFFFFFF0F;          // bits 7:0 only
  f.mirror_fuse3 = (0x5u << 16) | (0xBu << 4);   // nodes 0 and 2; banks 0, 1, 3 of each
  f.fuse4 = (0x5u << 16) | (1u << 20);           // ccs0, ccs2; mid-thread preemption fused off
  f.l3bank_enable = 0xFFFFFFFF;      // not used on 20
  Xe2Topology t = compute_topology(Gt::Primary, 2004, 2000, f, true);
  CHECK(t.dss_words == 3 && t.dss_count() == 9 && t.has_dss(32) && !t.has_dss(33) && !t.has_dss(1000));
  CHECK(t.eu_mask == 0x0F && t.eu_per_dss() == 4);
  CHECK(t.node_mask == 0x5);
  CHECK(t.l3_banks[0] == 0x00000B0B && t.l3_bank_count() == 6);
  CHECK(t.engines == (engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) |
                      engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs2)));
  CHECK(t.mid_thread_preemption_fused_off);
  uint32_t low = 99;
  CHECK(t.lowest_dss(&low) && low == 0);
  CHECK(t.lowest_l3_bank(&low) && low == 0);
  // Node 15: banks at 60 to 63.
  f.mirror_fuse3 = (0x8000u << 16) | (0x8u << 4);
  t = compute_topology(Gt::Primary, 2001, 1301, f, true);
  CHECK(t.l3_banks[1] == 0x80000000u && t.l3_bank_count() == 1);
  CHECK(t.lowest_l3_bank(&low) && low == 63);
  // A fourth word is ignored before 35.11.
  f.geometry_dss[3] = 0xFF;
  CHECK(compute_topology(Gt::Primary, 2004, 2000, f, true).geometry_dss[3] == 0);
}

void test_topology_xe3_xe3p() {
  Xe2Fuses f;
  f.mirror_fuse3 = (0x3u << 16);
  f.l3bank_enable = 0x0000000C;
  f.fuse4 = 0xFu << 16;
  f.compute_dss[2] = 0x100;
  Xe2Topology t = compute_topology(Gt::Primary, 3000, 3000, f, false);
  CHECK(t.l3_banks[0] == 0xC && t.l3_banks[1] == 0xC && t.l3_bank_count() == 4);
  uint32_t low = 0;
  CHECK(t.lowest_l3_bank(&low) && low == 2);
  CHECK(t.lowest_dss(&low) && low == 72);
  CHECK(!t.mid_thread_preemption_fused_off);
  CHECK(__builtin_popcount(t.engines) == 7);

  // 35.10: the bank mask as read; bcs1 to bcs8 from SERVICE_COPY_ENABLE, bcs0 always.
  f.service_copy_enable = 0xFFFFFF81;   // bits 7:0 = 0x81: bcs1 and bcs8
  t = compute_topology(Gt::Primary, 3510, 3500, f, false);
  CHECK(t.l3_banks[0] == 0xC && t.l3_banks[1] == 0);
  CHECK(t.engines == (engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) |
                      engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs2) |
                      engine_bit(EngineId::Ccs3)));   // bcs1 is not in 35.10's engine list
  // 35.11: four words, no rcs0, no bcs0, bcs1 to bcs8 by fuse.
  f.geometry_dss[3] = 0x2;
  f.service_copy_enable = 0x0F;
  t = compute_topology(Gt::Primary, 3511, 3503, f, false);
  CHECK(t.dss_words == 4 && t.geometry_dss[3] == 2);
  CHECK((t.engines & engine_bit(EngineId::Rcs0)) == 0 && (t.engines & engine_bit(EngineId::Bcs0)) == 0);
  CHECK((t.engines & engine_bit(EngineId::Bcs1)) && (t.engines & engine_bit(EngineId::Bcs4)) && !(t.engines & engine_bit(EngineId::Bcs5)));
  // No fuses at all: no Xe-cores, no banks.
  Xe2Fuses none;
  t = compute_topology(Gt::Primary, 3000, 3000, none, true);
  CHECK(!t.lowest_dss(&low) && !t.lowest_l3_bank(&low) && t.dss_count() == 0);
}

void test_topology_media() {
  Xe2Fuses f;
  f.vebox_vdbox = (0x5u << 16) | 0x83u;   // vecs0, vecs2; vcs0, vcs1, vcs7
  Xe2Topology t = compute_topology(Gt::Media, 2004, 2000, f, true);
  CHECK(t.engines == (engine_bit(EngineId::Vcs0) | engine_bit(EngineId::Vcs1) | engine_bit(EngineId::Vcs7) |
                      engine_bit(EngineId::Vecs0) | engine_bit(EngineId::Vecs2) | engine_bit(EngineId::Gsccs0)));
  CHECK(t.dss_words == 0 && t.l3_bank_count() == 0);
  t = compute_topology(Gt::Media, 2004, 2000, f, false);
  CHECK((t.engines & engine_bit(EngineId::Gsccs0)) == 0);
  // An unknown media version has no engines.
  CHECK(compute_topology(Gt::Media, 2004, 1300, f, true).engines == 0);
}

void test_read_fuses() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x913C, 1);
  dev.regs.poke(0x9150, 2);
  dev.regs.poke(0x9154, 3);
  dev.regs.poke(0x915C, 4);
  dev.regs.poke(0x9144, 5);
  dev.regs.poke(0x9148, 6);
  dev.regs.poke(0x914C, 7);
  dev.regs.poke(0x9160, 8);
  dev.regs.poke(0x9134, 0xFF);
  dev.regs.poke(0x9118, 0x10000);
  dev.regs.poke(0x9130, 0xF);
  dev.regs.poke(0x9114, 0x10000);
  dev.regs.poke(0x9170, 0x3);
  dev.regs.poke(0x389140, 0x10001);
  Xe2Fuses f = read_fuses(mmio, Gt::Primary, 2004);
  CHECK(f.geometry_dss[0] == 1 && f.geometry_dss[1] == 2 && f.geometry_dss[2] == 3 && f.geometry_dss[3] == 0);
  CHECK(f.compute_dss[0] == 5 && f.compute_dss[1] == 6 && f.compute_dss[2] == 7 && f.compute_dss[3] == 0);
  CHECK(f.eu_enable == 0xFF && f.mirror_fuse3 == 0x10000 && f.fuse4 == 0x10000);
  CHECK(f.l3bank_enable == 0 && f.service_copy_enable == 0);   // not read on 20.04
  CHECK(dev.regs.read_count(0x915C) == 0 && dev.regs.read_count(0x9130) == 0 && dev.regs.read_count(0x9170) == 0);
  f = read_fuses(mmio, Gt::Primary, 3511);
  CHECK(f.geometry_dss[3] == 4 && f.compute_dss[3] == 8 && f.l3bank_enable == 0xF && f.service_copy_enable == 3);
  f = read_fuses(mmio, Gt::Media, 2004);
  CHECK(f.vebox_vdbox == 0x10001 && f.geometry_dss[0] == 0);
  dev.regs.clear_log();
  disable_gsc_interrupts(mmio);
  CHECK(dev.regs.wrote_exactly({{0x190044, 0}, {0x1900F4, 0xFFFFFFFFu}}));
}

void test_steering_targets() {
  CHECK(dss_per_group(16, 4) == 4 && dss_per_group(10, 4) == 3 && dss_per_group(0, 4) == 4 && dss_per_group(8, 0) == 4);
  CHECK(dss_per_group(5, 1) == 5);
  Xe2Fuses f;
  f.geometry_dss[0] = 0;
  f.compute_dss[0] = 0x80;              // d = 7
  f.mirror_fuse3 = (0xCu << 16) | (0x2u << 4);   // nodes 2 and 3, bank 1 of each: lowest bank 9
  Xe2Topology t = compute_topology(Gt::Primary, 2004, 2000, f, true);
  Xe2SteerTargets s = compute_steer_targets(t, 2000, 4);
  CHECK(s.of(SteerUnit::Dss).group == 1 && s.of(SteerUnit::Dss).instance == 3);
  CHECK(s.of(SteerUnit::L3Bank).group == 2 && s.of(SteerUnit::L3Bank).instance == 1);
  CHECK(s.of(SteerUnit::Node).group == 1 && s.of(SteerUnit::Node).instance == 0);   // k = 2
  CHECK(s.of(SteerUnit::SqidiPsmi).group == 1 && s.of(SteerUnit::SqidiPsmi).instance == 0);   // s = 2
  CHECK(s.of(SteerUnit::Instance0).group == 0 && s.of(SteerUnit::Instance0).instance == 0);
  CHECK(s.of(SteerUnit::Gam1).group == 1 && s.of(SteerUnit::Gam1).instance == 0);
  s = compute_steer_targets(t, 2000, 3);
  CHECK(s.of(SteerUnit::Dss).group == 2 && s.of(SteerUnit::Dss).instance == 1 && s.dss_per_group == 3);
  CHECK(compute_steer_targets(t, 2000, 0).dss_per_group == 4);

  // Media GT: GPMXMT group 0 when vcs0 or vecs0 exists; from 35.00 also vcs1 or vecs1.
  Xe2Fuses m;
  m.vebox_vdbox = 0x2;   // vcs1 only
  Xe2Topology mt = compute_topology(Gt::Media, 2004, 2000, m, true);
  CHECK(compute_steer_targets(mt, 2000, 4).of(SteerUnit::Gpmxmt).group == 1);
  mt = compute_topology(Gt::Media, 3510, 3500, m, true);
  CHECK(compute_steer_targets(mt, 3500, 4).of(SteerUnit::Gpmxmt).group == 0);
  m.vebox_vdbox = 0x1u << 16;   // vecs0
  mt = compute_topology(Gt::Media, 2004, 2000, m, true);
  CHECK(compute_steer_targets(mt, 2000, 4).of(SteerUnit::Gpmxmt).group == 0);

  CHECK(steer_value({3, 2}, true) == 0x80000302u);
  CHECK(steer_value({3, 2}, false) == 0x00000302u);
  CHECK(steer_value({0xFF, 0xFF}, false) == 0x00001F0Fu);   // fields are bounded
  CHECK(cs_group_instance_select({5, 3}) == ((1u << 30) | (5u << 23) | (3u << 16)));
}

void test_ccs_mode() {
  const EngineMask all = engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3);
  CcsModeResult r = compute_ccs_mode(all, 1);
  CHECK(r.ok && r.cslices == 4 && r.ccs_mode == 0x000 && r.exposed == engine_bit(EngineId::Ccs0));
  r = compute_ccs_mode(all, 2);
  // cslice 0 -> ccs0, 1 -> ccs1, 2 -> ccs0, 3 -> ccs1.
  CHECK(r.ok && r.ccs_mode == ((1u << 3) | (0u << 6) | (1u << 9)));
  CHECK(r.exposed == (engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1)));
  r = compute_ccs_mode(all, 4);
  CHECK(r.ok && r.ccs_mode == ((1u << 3) | (2u << 6) | (3u << 9)));
  CHECK(!compute_ccs_mode(all, 3).ok && !compute_ccs_mode(all, 0).ok && !compute_ccs_mode(all, 5).ok);
  // Fused ccs1 and ccs3: their cslices go to ccs1; cslices 0 and 2 stay unassigned (7).
  const EngineMask odd = engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs3);
  r = compute_ccs_mode(odd | engine_bit(EngineId::Rcs0), 1);
  CHECK(r.ok && r.cslices == 2 && r.ccs_mode == (7u | (1u << 3) | (7u << 6) | (1u << 9)));
  CHECK(r.exposed == engine_bit(EngineId::Ccs1));
  CHECK(!compute_ccs_mode(engine_bit(EngineId::Rcs0), 1).ok);

  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  r = compute_ccs_mode(all, 2);
  CHECK(program_ccs_mode(mmio, r, 2004));
  CHECK(dev.regs.wrote_exactly({{0x14804, r.ccs_mode}, {0x14800, 0x00020002u}}));
  dev.regs.clear_log();
  CHECK(program_ccs_mode(mmio, r, 3510));
  CHECK(dev.regs.wrote_exactly({{0x14804, r.ccs_mode}}));
  dev.regs.clear_log();
  CHECK(!program_ccs_mode(mmio, compute_ccs_mode(all, 3), 2004));
  CHECK(dev.regs.write_count() == 0);
}

}  // namespace

int main() {
  test_clock();
  test_topology_xe2();
  test_topology_xe3_xe3p();
  test_topology_media();
  test_read_fuses();
  test_steering_targets();
  test_ccs_mode();
  if (g_failed) {
    printf("IntelXe2TopologyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2TopologyTest: all passed\n");
  return 0;
}
