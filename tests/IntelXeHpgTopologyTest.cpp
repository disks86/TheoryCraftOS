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

// Host test of docs/Hardware/Intel/XeHPG.md 6.3, 7.4 and 7.5 (IntelXeHpgTopology.cpp): engine lists from the fuses of DG2 and of both
// Meteor Lake GTs, DSS / EU / L3-bank masks, compute engines per quadrant, the MCR replication types and steering targets, the batch
// steering value, the reference clock, and reading the fuses through the memory-and-submission unit's uncore (forcewake and the media GT
// offset) with its failure paths.
#include <stdio.h>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(drivertest::FakeDriverTime& time, xehpgtest::FakeXeHpgBar0& bar0) {
  (void)time;
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

void test_dg2_topology() {
  const XeHpgIdentity id = dg2();
  FuseRegisters f;
  f.vebox_vdbox = 0x000F00FF | 0xFFF0FF00;   // bits outside the masks are ignored
  f.geometry_dss = 0x0000FFFF;
  f.compute_dss = 0x00FF0000;                // quadrants 0, 1 (geometry) and 2 (compute)
  f.eu_enable = 0x0F;                        // four pairs
  f.mirror_fuse3 = 0x5;                      // memory slices 0 and 2
  XeHpgTopology t;
  CHECK(decode_topology(id, GtKind::Primary, f, false, &t) == XeHpgStatus::Ok);
  CHECK(t.engines.render == 1 && t.engines.copy == 1);
  CHECK(t.engines.video == 0xFF && t.engines.video_enhance == 0x0F);
  CHECK(t.engines.compute == 0x7);           // CCS3's quadrant is empty
  CHECK(!t.engines.gsc);
  CHECK(t.dss_mask() == 0x00FFFFFF && t.dss_count == 24);
  CHECK(t.eus_per_dss == 8 && t.eu_mask == 0x00FF);
  CHECK(t.l3_bank_mask == 0x00FF'00FFull);
  // A media GT does not exist on DG2.
  CHECK(decode_topology(id, GtKind::Media, f, false, &t) == XeHpgStatus::BadArgument);
  // No DSS at all.
  FuseRegisters none;
  CHECK(decode_topology(id, GtKind::Primary, none, false, &t) == XeHpgStatus::Invalid);
  // An identity that was never filled.
  CHECK(decode_topology(XeHpgIdentity{}, GtKind::Primary, f, false, &t) == XeHpgStatus::BadArgument);
}

void test_mtl_topology() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity id = mtl(time, bar0);
  FuseRegisters f;
  f.vebox_vdbox = 0x000F00FF;    // the primary GT has no media engines whatever the register says
  f.geometry_dss = 0xFF;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = 0x3;
  f.fuse4 = 0x5u << 4;           // exclusion bits 0 and 2
  XeHpgTopology t;
  CHECK(decode_topology(id, GtKind::Primary, f, true, &t) == XeHpgStatus::Ok);
  CHECK(t.engines.video == 0 && t.engines.video_enhance == 0 && !t.engines.gsc);
  CHECK(t.engines.compute == 1);
  CHECK(t.eus_per_dss == 16 && t.eu_mask == 0xFFFF);
  CHECK(t.l3_exclusion == 5);
  // Pattern 0b110011 placed at 4i for slices 0 and 1.
  CHECK(t.l3_bank_mask == (0x33ull | (0x33ull << 4)));
  // The media GT: VCS0, VCS2, VECS0 at most; GSCCS only with its firmware.
  FuseRegisters m;
  m.vebox_vdbox = 0x000F00FF;
  CHECK(decode_topology(id, GtKind::Media, m, true, &t) == XeHpgStatus::Ok);
  CHECK(t.gt == GtKind::Media && t.engines.video == 0x5 && t.engines.video_enhance == 0x1 && t.engines.gsc);
  CHECK(t.engines.render == 0 && t.engines.compute == 0);
  m.vebox_vdbox = 0x00000004;
  CHECK(decode_topology(id, GtKind::Media, m, false, &t) == XeHpgStatus::Ok);
  CHECK(t.engines.video == 0x4 && t.engines.video_enhance == 0 && !t.engines.gsc);
}

void test_mcr_types() {
  const XeHpgIdentity d = dg2();
  CHECK(mcr_type(d, GtKind::Primary, 0x2000) == McrType::None);
  CHECK(mcr_type(d, GtKind::Primary, 0x4910) == McrType::Implicit);
  CHECK(mcr_type(d, GtKind::Primary, 0xb020) == McrType::Lncf);
  CHECK(mcr_type(d, GtKind::Primary, 0xb0ff) == McrType::Lncf);
  CHECK(mcr_type(d, GtKind::Primary, 0xb100) == McrType::L3Bank);
  CHECK(mcr_type(d, GtKind::Primary, 0x8c80) == McrType::L3Bank);
  CHECK(mcr_type(d, GtKind::Primary, 0xe900) == McrType::Mslice);
  CHECK(mcr_type(d, GtKind::Primary, 0xf000) == McrType::Implicit);   // overlap: implicit wins
  CHECK(mcr_type(d, GtKind::Primary, 0xe8ff) == McrType::Dss);
  CHECK(mcr_type(d, GtKind::Primary, 0x7000) == McrType::Dss);
  CHECK(mcr_type(d, GtKind::Primary, 0x24a7c) == McrType::Dss);
  CHECK(mcr_type(d, GtKind::Primary, 0x24a80) == McrType::None);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(time, bar0);
  CHECK(mcr_type(m, GtKind::Primary, 0xb020) == McrType::Instance0);
  CHECK(mcr_type(m, GtKind::Primary, 0x48fc) == McrType::Instance0);
  CHECK(mcr_type(m, GtKind::Primary, 0x4910) == McrType::None);
  CHECK(mcr_type(m, GtKind::Primary, 0x4900) == McrType::None);      // 0x4900-0x4aff is DG2's range; Meteor Lake's ends at 0x48ff
  CHECK(mcr_type(m, GtKind::Primary, 0x5400) == McrType::None);      // DSS from 0x5500 on Meteor Lake
  CHECK(mcr_type(m, GtKind::Primary, 0x5500) == McrType::Dss);
  CHECK(mcr_type(m, GtKind::Primary, 0xb200) == McrType::L3Bank);
  CHECK(mcr_type(m, GtKind::Media, 0x13200) == McrType::Oaddrm);
  CHECK(mcr_type(m, GtKind::Media, 0x393400) == McrType::Oaddrm);
  CHECK(mcr_type(m, GtKind::Media, 0x13240) == McrType::None);
  CHECK(mcr_type(XeHpgIdentity{}, GtKind::Primary, 0xb020) == McrType::None);
  for (McrType t : {McrType::None, McrType::Implicit, McrType::Instance0, McrType::L3Bank, McrType::Mslice, McrType::Lncf, McrType::Dss,
                    McrType::Oaddrm}) {
    CHECK(mcr_type_name(t)[0] != '?');
  }
}

void test_steering_targets() {
  const XeHpgIdentity d = dg2();
  XeHpgTopology t;
  FuseRegisters f;
  f.geometry_dss = 0x00000030;   // first DSS is 4: group 1, instance 0
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = 0x4;          // first memory slice is 2
  CHECK(decode_topology(d, GtKind::Primary, f, false, &t) == XeHpgStatus::Ok);
  SteerTarget s;
  CHECK(steer_target(d, t, McrType::Dss, &s) && s.group == 1 && s.instance == 0);
  // L3 bank of DG2: bank 16 (slice 2) gives group 4, instance 0.
  CHECK(steer_target(d, t, McrType::L3Bank, &s) && s.group == 4 && s.instance == 0);
  CHECK(steer_target(d, t, McrType::Mslice, &s) && s.group == 2 && s.instance == 0);
  CHECK(steer_target(d, t, McrType::Lncf, &s) && s.group == 4 && s.instance == 0);
  CHECK(!steer_target(d, t, McrType::None, &s));
  CHECK(!steer_target(d, t, McrType::Implicit, &s));
  CHECK(steer_target(d, t, McrType::Instance0, &s) && s.group == 0 && s.instance == 0);
  // hwconfig: 16 subslices in 2 slices: 8 DSS per group.
  f.geometry_dss = 0x00000200;   // DSS 9
  CHECK(decode_topology(d, GtKind::Primary, f, false, &t) == XeHpgStatus::Ok);
  set_dss_per_group(&t, 16, 2);
  CHECK(t.dss_per_group == 8);
  CHECK(steer_target(d, t, McrType::Dss, &s) && s.group == 1 && s.instance == 1);
  set_dss_per_group(&t, 15, 2);   // remainder: ignored
  CHECK(t.dss_per_group == 8);
  set_dss_per_group(&t, 0, 2);
  set_dss_per_group(&t, 128, 1);  // too many
  CHECK(t.dss_per_group == 8);
  // Meteor Lake L3 bank: group = memory slice, instance 0 when exclusion bit 0, else 2.
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(time, bar0);
  FuseRegisters mf;
  mf.geometry_dss = 0xFF;
  mf.mirror_fuse3 = 0x2;
  mf.fuse4 = 0x2u << 4;
  CHECK(decode_topology(m, GtKind::Primary, mf, false, &t) == XeHpgStatus::Ok);
  CHECK(steer_target(m, t, McrType::L3Bank, &s) && s.group == 1 && s.instance == 2);
  mf.fuse4 = 0x1u << 4;
  CHECK(decode_topology(m, GtKind::Primary, mf, false, &t) == XeHpgStatus::Ok);
  CHECK(steer_target(m, t, McrType::L3Bank, &s) && s.group == 1 && s.instance == 0);
  // OADDRM on the media GT: group 0 when VCS0 or VECS0 exists, else 1.
  FuseRegisters media;
  media.vebox_vdbox = 0x4;
  CHECK(decode_topology(m, GtKind::Media, media, false, &t) == XeHpgStatus::Ok);
  CHECK(steer_target(m, t, McrType::Oaddrm, &s) && s.group == 1);
  media.vebox_vdbox = 0x10000;
  CHECK(decode_topology(m, GtKind::Media, media, false, &t) == XeHpgStatus::Ok);
  CHECK(steer_target(m, t, McrType::Oaddrm, &s) && s.group == 0);
  // No live instance.
  XeHpgTopology empty;
  CHECK(!steer_target(d, empty, McrType::Dss, &s));
  CHECK(!steer_target(d, empty, McrType::Lncf, &s));
  // The batch steering value: bit 30, group 29:23, instance 22:16.
  CHECK(cs_steering_value(SteerTarget{3, 1}) == ((1u << 30) | (3u << 23) | (1u << 16)));
  // What IntelMemMcr is given.
  t.geometry_dss = 0xF0;
  t.meml3 = 3;
  t.l3_exclusion = 5;
  t.dss_per_group = 4;
  const hardware::intel_mem::SteerTopology st = steer_topology(t, true);
  CHECK(st.dss_mask == 0xF0 && st.mirror_fuse3 == 3 && st.fuse4 == (5u << 4) && st.dss_per_group == 4 && st.media_slice0_has_engine);
}

void test_reference_clock() {
  ReferenceClock c;
  // 24 MHz, shift 3: 24 MHz.
  CHECK(decode_reference_clock((0u << 3) | (3u << 1), &c) == XeHpgStatus::Ok);
  CHECK(c.crystal_hz == 24'000'000 && c.timestamp_hz == 24'000'000);
  // 19.2 MHz, shift 1: 4.8 MHz.
  CHECK(decode_reference_clock((1u << 3) | (1u << 1), &c) == XeHpgStatus::Ok);
  CHECK(c.timestamp_hz == 4'800'000);
  // 38.4 MHz, shift 2: 19.2 MHz; 25 MHz, shift 0: 3.125 MHz.
  CHECK(decode_reference_clock((2u << 3) | (2u << 1), &c) == XeHpgStatus::Ok && c.timestamp_hz == 19'200'000);
  CHECK(decode_reference_clock((3u << 3) | (0u << 1), &c) == XeHpgStatus::Ok && c.timestamp_hz == 3'125'000);
  // Reserved crystal codes.
  CHECK(decode_reference_clock(4u << 3, &c) == XeHpgStatus::Invalid);
  CHECK(decode_reference_clock(7u << 3, &c) == XeHpgStatus::Invalid);
  CHECK(c.timestamp_hz == 0 && c.ticks_to_ns(100) == 0 && c.ns_to_ticks(100) == 0);
  // Conversions without overflow for large values.
  CHECK(decode_reference_clock((1u << 3) | (3u << 1), &c) == XeHpgStatus::Ok);   // 19.2 MHz
  CHECK(c.ticks_to_ns(19'200'000) == 1'000'000'000ull);
  CHECK(c.ticks_to_ns(192) == 10'000);
  CHECK(c.ns_to_ticks(1'000'000'000ull) == 19'200'000);
  const uint64_t big = 1ull << 50;   // (about 1.9 years of ticks; ticks_to_ns holds up to 2^64 ns)
  CHECK(c.ns_to_ticks(c.ticks_to_ns(big)) <= big && big - c.ns_to_ticks(c.ticks_to_ns(big)) < 2);
}

void test_read_fuses() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  {
    xehpgtest::GtRig rig(bar0, time, d, false, {});
    FuseRegisters f;
    CHECK(read_fuses(rig.uncore, GtKind::Primary, &f) == XeHpgStatus::Ok);
    CHECK(f.vebox_vdbox == 0x00030005 && f.geometry_dss == 0xFFFFFFFF && f.eu_enable == 0xFF && f.mirror_fuse3 == 0xF);
    XeHpgTopology t;
    CHECK(decode_topology(d, GtKind::Primary, f, false, &t) == XeHpgStatus::Ok);
    CHECK(t.engines.video == 0x5 && t.engines.video_enhance == 0x3 && t.engines.compute == 0xF && t.dss_count == 32);
    // A dead device.
    bar0.regs.set_dead(true);
    CHECK(read_fuses(rig.uncore, GtKind::Primary, &f) != XeHpgStatus::Ok);
    bar0.regs.set_dead(false);
  }
  // The media GT of Meteor Lake reads 0x389140.
  xehpgtest::FakeXeHpgBar0 m(time);
  const XeHpgIdentity mi = mtl(time, m);
  xehpgtest::GtRig media(m, time, mi, true, {}, {0x05, 0x01});
  FuseRegisters f;
  CHECK(read_fuses(media.uncore, GtKind::Media, &f) == XeHpgStatus::Ok);
  CHECK(f.vebox_vdbox == 0x00010005 && f.geometry_dss == 0);
  XeHpgTopology t;
  CHECK(decode_topology(mi, GtKind::Media, f, true, &t) == XeHpgStatus::Ok);
  CHECK(t.engines.video == 0x5 && t.engines.video_enhance == 0x1 && t.engines.gsc);
  m.regs.poke(xehpgtest::kMedia + 0x9140, 0xFFFFFFFF);
  CHECK(read_fuses(media.uncore, GtKind::Media, &f) == XeHpgStatus::Dead);
}

// D5: IntelMemMcr's choices against 6.3 / D3 on DG2 and both Meteor Lake GTs, and the unit's own steered read.
void test_steering_check() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  FuseRegisters f;
  f.geometry_dss = 0x00000030;   // first DSS 4
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = 0x4;          // first memory slice 2
  XeHpgTopology t;
  CHECK(decode_topology(d, GtKind::Primary, f, false, &t) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, d, false, steer_topology(t, true));
  XeHpgSteeringCheck c;
  CHECK(check_steering(d, GtKind::Primary, t, rig.mcr, &c) == XeHpgStatus::Ok);
  // 23 ranges, three probes each. The one difference: 0xf000-0xffff, which 6.3 makes implicit (never terminated) where it overlaps
  // MSLICE, and which IntelMemMcr steers to the MSLICE instance (integration request 15). Its probes: 0xf000, 0xf7ff, 0xffff of the
  // implicit row, and 0xf47f, 0xffff of the MSLICE row 0xe900-0xffff (its first probe 0xe900 lies below 0xf000 and agrees).
  CHECK(c.checked == 69 && c.mismatches == 5 && c.no_instance == 0);
  const uint32_t offsets[5] = {0xf000, 0xf7ff, 0xffff, 0xf47f, 0xffff};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(c.kept[i].offset == offsets[i] && c.kept[i].type == McrType::Implicit && !c.kept[i].expected_steered);
    CHECK(c.kept[i].got_steered && c.kept[i].got.group == 2 && c.kept[i].got.instance == 0);
  }
  // The unit's read: an L3 bank register steered to bank 16 (group 4, instance 0) through 0xfdc; an implicit one read plainly (the
  // selector left as it was).
  std::vector<uint32_t> selectors;
  bar0.regs.poke(0xfdc, 0x80000000u);
  bar0.regs.define(0xfdc).on_write([&selectors](uint64_t v) { selectors.push_back(static_cast<uint32_t>(v)); });
  bar0.regs.poke(0xb158, 0x1234);
  uint32_t value = 0;
  CHECK(read_mcr(d, GtKind::Primary, t, rig.uncore, rig.mcr, 0xb158, &value) == XeHpgStatus::Ok && value == 0x1234);
  // Steered to group 4 (bits 30:27), instance 0 (26:24) with the multicast bit kept, then restored.
  CHECK(selectors.size() == 2 && selectors[0] == (0x80000000u | (4u << 27)) && selectors[1] == 0x80000000u);
  selectors.clear();
  bar0.regs.poke(0xf100, 0x55);
  CHECK(read_mcr(d, GtKind::Primary, t, rig.uncore, rig.mcr, 0xf100, &value) == XeHpgStatus::Ok && value == 0x55);
  CHECK(selectors.empty());   // implicit: no steering
  bar0.regs.poke(0x2358, 0x77);   // plain
  CHECK(read_mcr(d, GtKind::Primary, t, rig.uncore, rig.mcr, 0x2358, &value) == XeHpgStatus::Ok && value == 0x77);
  // No live memory slice: L3BANK / MSLICE / LNCF have no instance on either side (IntelMemMcr refuses them as well).
  XeHpgTopology none = t;
  none.meml3 = 0;
  xehpgtest::GtRig bare(bar0, time, d, false, steer_topology(none, true));
  CHECK(check_steering(d, GtKind::Primary, none, bare.mcr, &c) == XeHpgStatus::Ok);
  // 16 probes: L3BANK and LNCF 2 x 3 each, MSLICE 0xdd00-0xddff (3) and 0xe900 (the rest of its row is implicit). The 0xf000 range
  // agrees now: IntelMemMcr has no MSLICE instance to steer it to either.
  CHECK(c.no_instance == 16 && c.mismatches == 0);
  CHECK(read_mcr(d, GtKind::Primary, none, bare.uncore, bare.mcr, 0xb158, &value) == XeHpgStatus::Invalid);
  CHECK(check_steering(XeHpgIdentity{}, GtKind::Primary, t, rig.mcr, &c) == XeHpgStatus::BadArgument);
  CHECK(read_mcr(XeHpgIdentity{}, GtKind::Primary, t, rig.uncore, rig.mcr, 0xb158, &value) == XeHpgStatus::BadArgument);

  // Meteor Lake: both GTs agree everywhere (17 + 2 ranges).
  xehpgtest::FakeXeHpgBar0 m(time);
  const XeHpgIdentity mi = mtl(time, m);
  FuseRegisters mf;
  mf.geometry_dss = 0xF0;
  mf.mirror_fuse3 = 0x2;
  mf.fuse4 = 0x2u << 4;
  CHECK(decode_topology(mi, GtKind::Primary, mf, false, &t) == XeHpgStatus::Ok);
  xehpgtest::GtRig primary(m, time, mi, false, steer_topology(t, true));
  CHECK(check_steering(mi, GtKind::Primary, t, primary.mcr, &c) == XeHpgStatus::Ok);
  CHECK(c.checked == 51 && c.mismatches == 0 && c.no_instance == 0);
  FuseRegisters media;
  media.vebox_vdbox = 0x4;
  CHECK(decode_topology(mi, GtKind::Media, media, false, &t) == XeHpgStatus::Ok);
  xehpgtest::GtRig mg(m, time, mi, true, steer_topology(t, false), {0x04, 0x00});
  CHECK(check_steering(mi, GtKind::Media, t, mg.mcr, &c) == XeHpgStatus::Ok);
  CHECK(c.checked == 6 && c.mismatches == 0);
  // A difference on the media GT shows: IntelMemMcr told VCS0 exists while the fuses say it does not.
  xehpgtest::GtRig wrong(m, time, mi, true, steer_topology(t, true), {0x04, 0x00});
  CHECK(check_steering(mi, GtKind::Media, t, wrong.mcr, &c) == XeHpgStatus::Ok);
  CHECK(c.mismatches == 6 && c.kept[0].offset == 0x13200 && c.kept[0].type == McrType::Oaddrm && c.kept[0].expected.group == 1 &&
        c.kept[0].got.group == 0);
}

}  // namespace

int main() {
  test_dg2_topology();
  test_mtl_topology();
  test_mcr_types();
  test_steering_targets();
  test_reference_clock();
  test_read_fuses();
  test_steering_check();
  if (g_failed) {
    printf("IntelXeHpgTopologyTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgTopologyTest: all passed\n");
  return 0;
}
