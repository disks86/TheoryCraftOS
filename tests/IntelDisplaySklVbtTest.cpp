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

// The VBT (IntelDisplaySklVbt, document 8.6.2-8.6.4 and 8.6.6): validation, the block walk (with the MIPI sequence v3 size rule), the
// child device table with its per-platform DVO, AUX and DDC mappings and BDB-version-gated fields, the defaults without a VBT, and
// truncation at every length and every single-bit flip.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint16_t kHdmi = 0x60D2, kDp = 0x68C6, kEdp = 0x78C6, kDpDualMode = 0x60D6;
constexpr uint8_t kDvoHdmiB = 1, kDvoDpB = 7, kDvoDpC = 8, kDvoDpD = 9, kDvoDpA = 10, kDvoDpF = 13, kDvoDpG = 15, kDvoDpI = 19,
                  kDvoHdmiE = 12, kDvoCrt = 6, kDvoMipiA = 21, kDvoMipiB = 22, kDvoMipiC = 23;

DisplayInfo base(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  return info;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_validation() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12);
  IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
  FakeVbt fake;
  std::vector<uint8_t> good = fake.build();
  CHECK(vbt.take(view(good)) == VbtError::None && vbt.present() && vbt.bdb_version() == 240);
  // A buffer larger than vbt_size (the OpRegion mailbox space) is fine.
  std::vector<uint8_t> padded = good;
  padded.resize(6 * 1024, 0xFF);
  CHECK(vbt.take(view(padded)) == VbtError::None);
  CHECK(vbt.take(view(std::vector<uint8_t>(good.begin(), good.begin() + 47))) == VbtError::TooSmall);
  CHECK(!vbt.present());
  std::vector<uint8_t> bad = good;
  bad[1] = 'X';
  CHECK(vbt.take(view(bad)) == VbtError::BadSignature);
  FakeVbt big = fake;
  big.vbt_size_override = uint16_t(good.size() + 1);
  CHECK(vbt.take(view(big.build())) == VbtError::BadVbtSize);
  FakeVbt far = fake;
  std::vector<uint8_t> far_bytes = far.build();
  FakeVbt::put32(far_bytes, 0x1C, uint32_t(far_bytes.size() - 21));   // the BDB header no longer fits
  CHECK(vbt.take(view(far_bytes)) == VbtError::BdbOutOfRange);
  FakeVbt::put32(far_bytes, 0x1C, 0xFFFFFFF0u);                          // overflow-safe
  CHECK(vbt.take(view(far_bytes)) == VbtError::BdbOutOfRange);
  FakeVbt long_bdb = fake;
  long_bdb.bdb_size_override = uint16_t(good.size());   // BDB size past vbt_size
  CHECK(vbt.take(view(long_bdb.build())) == VbtError::BdbOutOfRange);
  CHECK(vbt_error_name(VbtError::OutOfMemory)[0] != '?');
}

void test_block_walk() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12);
  FakeVbt fake;
  fake.extra_blocks.push_back(FakeVbt::block(27, {1, 2, 3}));
  // Block 53, sequence version 3: the u32 size at data offset 1 counts the data after the 5-byte header.
  fake.extra_blocks.push_back({53, 0x00, 0x00, 3, 4, 0, 0, 0, 0xA, 0xB, 0xC, 0xD});
  fake.extra_blocks.push_back(FakeVbt::block(40, {9}));
  fake.extra_blocks.push_back(FakeVbt::block(27, {7}));   // a second block 27: the first wins
  IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
  CHECK(vbt.take(view(fake.build())) == VbtError::None);
  CHECK(vbt.block(27).size() == 3 && vbt.block(27)[2] == 3);
  const ConstByteView mipi = vbt.block(53);
  // The walk steps 3 + 4 bytes past the header; the view adds the 5-byte sequence header where it still lies inside the BDB.
  CHECK(mipi.size() == 9 && mipi[0] == 3);
  CHECK(vbt.block(40).size() == 0 || vbt.block(40)[0] != 9);   // the walk's step over block 53 does not include the 5 bytes
  CHECK(vbt.block(99).empty());
  // A block that runs past bdb_size stops the walk.
  FakeVbt overrun;
  overrun.extra_blocks.push_back({27, 0xFF, 0x00, 1, 2});
  overrun.extra_blocks.push_back(FakeVbt::block(40, {9}));
  CHECK(vbt.take(view(overrun.build())) == VbtError::None);
  CHECK(vbt.block(27).empty() && vbt.block(40).empty() && vbt.children().size() == 0 + 0);
  // Block 53 with sequence version 1 uses the u16 size.
  FakeVbt old_mipi;
  old_mipi.extra_blocks.push_back(FakeVbt::block(53, {1, 5, 6}));
  old_mipi.extra_blocks.push_back(FakeVbt::block(40, {9}));
  CHECK(vbt.take(view(old_mipi.build())) == VbtError::None);
  CHECK(vbt.block(53).size() == 3 && vbt.block(40).size() == 1 && vbt.block(40)[0] == 9);
  // No VBT taken: no blocks.
  IntelDisplaySklVbt none(arena, tgl, PchType::Tgp);
  CHECK(none.block(2).empty());
}

void test_tiger_lake_children() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12);
  FakeVbt fake;
  fake.bdb_version = 240;
  fake.children.push_back(FakeVbtChild().handle(0x0008).type(kEdp).dvo(kDvoDpA).aux(0x40).ddc(0));
  fake.children.push_back(FakeVbtChild().type(kHdmi).dvo(kDvoHdmiB).ddc(2));
  fake.children.push_back(FakeVbtChild().type(kDpDualMode).dvo(kDvoDpD).aux(0x30).ddc(4).u8(0x21, 1));   // TC1, Type-C
  fake.children.push_back(FakeVbtChild());                                                                // empty slot
  fake.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpI).aux(0x90).ddc(9).u8(0x21, 3));            // TC6, Type-C + TBT
  fake.children.push_back(FakeVbtChild().type(kDp).dvo(24));                                              // MIPI D: no DDI
  IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
  CHECK(vbt.take(view(fake.build())) == VbtError::None);
  CHECK(vbt.children().size() == 4 && !vbt.child_table_unusable());
  CHECK(vbt.child_size_mismatch());   // 44 bytes but BDB 240 expects 39: only a warning
  const VbtChild& edp = vbt.children()[0];
  CHECK(edp.port == kPortA && edp.is_edp() && edp.aux_channel == kPortA && edp.handle == kDeviceHandleLfp1 && edp.gmbus_pin == 0);
  const VbtChild& hdmi = vbt.children()[1];
  CHECK(hdmi.port == kPortB && hdmi.is_hdmi() && !hdmi.is_dp() && hdmi.gmbus_pin == 2 && hdmi.aux_channel == kNoPort);
  const VbtChild& tc1 = vbt.children()[2];
  CHECK(tc1.port == 3 && tc1.aux_channel == 3 && tc1.type_c && !tc1.thunderbolt && tc1.gmbus_pin == 9 && tc1.is_hdmi() && tc1.is_dp());
  const VbtChild& tc6 = vbt.children()[3];
  CHECK(tc6.port == 8 && tc6.aux_channel == 8 && tc6.type_c && tc6.thunderbolt && tc6.gmbus_pin == 14);
  CHECK(!vbt.aux_shared(0) && !vbt.aux_shared(9));
}

void test_platform_port_maps() {
  bool dsi = false;
  // Rocket Lake / DG1: DVO C and D are TC1 and TC2.
  const DisplayInfo rkl = base(0x4C8A, 12);
  CHECK(vbt_dvo_to_port(rkl, kDvoDpC, &dsi) == 3 && vbt_dvo_to_port(rkl, kDvoDpD, &dsi) == 4 && vbt_dvo_to_port(rkl, kDvoHdmiE, &dsi) == kNoPort);
  CHECK(vbt_aux_to_channel(rkl, 0x20) == 3 && vbt_aux_to_channel(rkl, 0x50) == kNoPort);
  CHECK(vbt_dvo_to_port(rkl, kDvoCrt, &dsi) == kNoPort);
  // Alder Lake-S: DVO B..E are TC1..TC4.
  const DisplayInfo adls = base(0x4680, 12);
  CHECK(vbt_dvo_to_port(adls, kDvoDpB, &dsi) == 3 && vbt_dvo_to_port(adls, kDvoHdmiE, &dsi) == 6 && vbt_dvo_to_port(adls, kDvoDpF, &dsi) == kNoPort);
  CHECK(vbt_aux_to_channel(adls, 0x10) == 3 && vbt_aux_to_channel(adls, 0x50) == 6);
  // Version 13+: F..I are TC1..TC4; D and E the XELPD ports.
  const DisplayInfo adlp = base(0x46A0, 13);
  CHECK(vbt_dvo_to_port(adlp, kDvoDpF, &dsi) == 3 && vbt_dvo_to_port(adlp, kDvoDpI, &dsi) == 6);
  CHECK(vbt_dvo_to_port(adlp, kDvoDpD, &dsi) == kNoPort);   // ADL-P has no D_XELPD
  const DisplayInfo dg2 = base(0x56A0, 13);
  CHECK(vbt_dvo_to_port(dg2, kDvoDpD, &dsi) == kPortDXelpd && vbt_dvo_to_port(dg2, kDvoDpF, &dsi) == 3);
  CHECK(vbt_aux_to_channel(dg2, 0x30) == kPortDXelpd && vbt_aux_to_channel(dg2, 0x50) == kPortEXelpd && vbt_aux_to_channel(dg2, 0x60) == 3);
  // Skylake: direct, CRT is E.
  const DisplayInfo skl = base(0x1916, 9);
  CHECK(vbt_dvo_to_port(skl, kDvoCrt, &dsi) == kPortE && vbt_dvo_to_port(skl, kDvoDpG, &dsi) == kNoPort);
  CHECK(vbt_aux_to_channel(skl, 0x40) == kPortA && vbt_aux_to_channel(skl, 0x11) == kNoPort && vbt_aux_to_channel(skl, 0) == kNoPort);
  // Ice Lake without port F drops DVO F.
  CHECK(vbt_dvo_to_port(base(0x8A51, 11), kDvoDpF, &dsi) == kNoPort);
  CHECK(vbt_dvo_to_port(base(0x8A52, 11), kDvoDpF, &dsi) == kPortF);
  // MIPI: version 11+ MIPI C is port B; below 11 port C. MIPI B is no port.
  const DisplayInfo icl = base(0x8A52, 11);
  CHECK(vbt_dvo_to_port(icl, kDvoMipiA, &dsi) == kPortA && dsi);
  CHECK(vbt_dvo_to_port(icl, kDvoMipiC, &dsi) == kPortB && dsi);
  CHECK(vbt_dvo_to_port(base(0x3184, 10), kDvoMipiC, &dsi) == kPortC && dsi);
  CHECK(vbt_dvo_to_port(icl, kDvoMipiB, &dsi) == kNoPort);
  CHECK(vbt_dvo_to_port(icl, 200, &dsi) == kNoPort && !dsi);
}

void test_ddc_pins() {
  const DisplayInfo skl = base(0x1916, 9), cml = base(0x9BC8, 9), icl = base(0x8A52, 11), rkl = base(0x4C8A, 12), adls = base(0x4680, 12),
                    adlp = base(0x46A0, 13), dg2 = base(0x56A0, 13), mtl = base(0x7D55, 14), glk = base(0x3184, 10);
  CHECK(vbt_ddc_to_gmbus_pin(skl, PchType::Spt, 5) == 5);
  CHECK(vbt_ddc_to_gmbus_pin(glk, PchType::None, 3) == 3);
  CHECK(vbt_ddc_to_gmbus_pin(cml, PchType::Cnp, 3) == 4 && vbt_ddc_to_gmbus_pin(cml, PchType::Cnp, 4) == 3 && vbt_ddc_to_gmbus_pin(cml, PchType::Cnp, 5) == 0);
  CHECK(vbt_ddc_to_gmbus_pin(cml, PchType::Tgp, 1) == 2 && vbt_ddc_to_gmbus_pin(cml, PchType::Tgp, 3) == 10);
  CHECK(vbt_ddc_to_gmbus_pin(icl, PchType::Icp, 9) == 14 && vbt_ddc_to_gmbus_pin(icl, PchType::Icp, 10) == 0 && vbt_ddc_to_gmbus_pin(icl, PchType::Icp, 0) == 0);
  CHECK(vbt_ddc_to_gmbus_pin(rkl, PchType::Tgp, 3) == 9);
  CHECK(vbt_ddc_to_gmbus_pin(rkl, PchType::Cnp, 3) == 4);   // Rocket Lake on a Cannon Point PCH
  CHECK(vbt_ddc_to_gmbus_pin(adls, PchType::Adp, 2) == 9 && vbt_ddc_to_gmbus_pin(adls, PchType::Adp, 5) == 12);
  CHECK(vbt_ddc_to_gmbus_pin(adlp, PchType::Adp, 2) == 2 && vbt_ddc_to_gmbus_pin(adlp, PchType::Adp, 6) == 12);
  CHECK(vbt_ddc_to_gmbus_pin(mtl, PchType::Mtl, 3) == 9);
  CHECK(vbt_ddc_to_gmbus_pin(dg2, PchType::Dg2, 3) == 3);
}

void test_field_versions() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12);
  FakeVbtChild c;
  c.type(kDp).dvo(kDvoDpB).aux(0x10);
  c.u8(0x05, uint8_t(0x0A | (3u << 5)));    // level shifter 10, HDMI max rate code 3 (594 MHz)
  c.set_bits(0x0A, (1u << 1) | (1u << 2) | (5u << 8));   // compression enable, CPS, structure 5
  c.set_bits(0x17, (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (2u << 6));
  c.u8(0x21, 1 | 2 | 8);
  c.set_bits(0x25, 1u | (2u << 4) | (3u << 8));   // dp iboost code 1, hdmi code 2, max rate code 3
  c.set_bits(0x28, 0x0F0);
  {
    FakeVbt fake;
    fake.bdb_version = 150;
    fake.children.push_back(c);
    IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
    CHECK(vbt.take(view(fake.build())) == VbtError::None);
    const VbtChild& x = vbt.children()[0];
    CHECK(x.hdmi_level_shifter == 0 && x.hdmi_max_tmds_khz == 0 && !x.lane_reversal && !x.iboost && x.dp_max_lanes == 4 &&
          x.dp_max_link_rate_khz == 0 && !x.type_c && x.edp_rate_override == 0 && !x.compression_enable);
  }
  {
    FakeVbt fake;
    fake.bdb_version = 220;
    fake.children.push_back(c);
    IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
    CHECK(vbt.take(view(fake.build())) == VbtError::None);
    const VbtChild& x = vbt.children()[0];
    CHECK(x.hdmi_level_shifter == 10 && x.hdmi_max_tmds_khz == 594000 && x.compression_enable && x.compression_method_cps &&
          x.compression_structure_index == 5);
    CHECK(x.lane_reversal && x.lspcon && x.iboost && x.hpd_invert && x.use_vbt_vswing && x.dp_iboost == 3 && x.hdmi_iboost == 7);
    CHECK(x.type_c && x.thunderbolt && !x.dyn_port_over_tc && x.dp_max_lanes == 4);
    CHECK(x.dp_max_link_rate_khz == 162000);   // BDB 216-229: code 3 = RBR
  }
  {
    FakeVbt fake;
    fake.bdb_version = 264;
    fake.children.push_back(c);
    IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
    CHECK(vbt.take(view(fake.build())) == VbtError::None);
    const VbtChild& x = vbt.children()[0];
    CHECK(x.dp_max_link_rate_khz == 540000);   // BDB 230+: code 3 = HBR2
    CHECK(x.dp_max_lanes == 3 && x.edp_rate_override == 0x0F0);
    CHECK(x.type_c && x.dyn_port_over_tc && !x.dedicated_external);
  }
  {
    FakeVbtChild d = c;
    d.set_bits(0x21, 4);              // dedicated external: Type-C, TBT and dynamic flags ignored
    d.set_bits(0x28, 0xFFF);          // all rates forbidden = no restriction
    d.u8(0x25, uint8_t(3u | (15u << 4)));   // unknown iboost codes
    FakeVbt fake;
    fake.bdb_version = 270;
    fake.children.push_back(d);
    IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
    CHECK(vbt.take(view(fake.build())) == VbtError::None);
    const VbtChild& x = vbt.children()[0];
    CHECK(x.dedicated_external && !x.type_c && !x.thunderbolt && !x.dyn_port_over_tc && x.edp_rate_override == 0);
    CHECK(x.dp_iboost == 0 && x.hdmi_iboost == 0);
  }
}

void test_child_sizes_and_fixes() {
  DmaArena arena;
  CHECK(vbt_expected_child_size(100) == 22 && vbt_expected_child_size(110) == 27 && vbt_expected_child_size(194) == 33 &&
        vbt_expected_child_size(195) == 37 && vbt_expected_child_size(215) == 38 && vbt_expected_child_size(255) == 39 &&
        vbt_expected_child_size(262) == 40 && vbt_expected_child_size(264) == 44 && vbt_expected_child_size(300) == 44);
  const DisplayInfo skl = base(0x1916, 9);
  // Below 33 bytes the table is unusable.
  FakeVbt small;
  small.bdb_version = 108;
  small.child_size = 27;
  small.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpB));
  IntelDisplaySklVbt vbt(arena, skl, PchType::Spt);
  CHECK(vbt.take(view(small.build())) == VbtError::None);
  CHECK(vbt.child_table_unusable() && vbt.children().size() == 0);
  // No block 2 at all.
  FakeVbt none;
  none.with_child_table = false;
  CHECK(vbt.take(view(none.build())) == VbtError::None && vbt.child_table_unusable());
  // 33-byte entries (BDB 190): the fields past 33 bytes read 0.
  FakeVbt legacy;
  legacy.bdb_version = 190;
  legacy.child_size = 33;
  legacy.children.push_back(FakeVbtChild().type(kHdmi).dvo(kDvoDpA).aux(0x40));   // port A claims TMDS on version 9
  legacy.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpC).aux(0x20).u8(0x21, 1));
  CHECK(vbt.take(view(legacy.build())) == VbtError::None);
  CHECK(!vbt.child_size_mismatch() && vbt.children().size() == 2);
  CHECK(!vbt.children()[0].is_tmds() && (vbt.children()[0].device_type & kDeviceTypeNotHdmi));
  CHECK(vbt.children()[1].raw[0x21] == 0);   // beyond the 33 bytes copied
  // Entries larger than 44 bytes: the first 44 are used.
  FakeVbt wide;
  wide.bdb_version = 300;
  wide.child_size = 50;
  wide.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpB).aux(0x10));
  wide.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpC).aux(0x10));   // shares AUX B
  CHECK(vbt.take(view(wide.build())) == VbtError::None);
  CHECK(vbt.children().size() == 2 && vbt.children()[1].port == kPortC && vbt.aux_shared(0) && vbt.aux_shared(1));
  // At most kMaxChildDevices children are kept.
  FakeVbt many;
  for (int i = 0; i < 20; ++i) many.children.push_back(FakeVbtChild().type(kDp).dvo(kDvoDpB));
  CHECK(vbt.take(view(many.build())) == VbtError::None && vbt.children().size() == kMaxChildDevices);
}

void test_defaults() {
  DmaArena arena;
  IntelDisplaySklVbt skl(arena, base(0x1916, 9), PchType::Spt);
  skl.use_defaults();
  CHECK(!skl.present() && skl.bdb_version() == kDefaultBdbVersion);
  CHECK(skl.children().size() == 4);   // A-D; port E gets none
  CHECK(skl.children()[0].port == kPortA && skl.children()[0].is_edp() && !skl.children()[0].is_tmds());
  CHECK(skl.children()[1].port == kPortB && skl.children()[1].is_hdmi() && skl.children()[1].is_dp() && skl.children()[1].dvo_port == 1);
  IntelDisplaySklVbt tgl(arena, base(0x9A60, 12), PchType::Tgp);
  tgl.use_defaults();
  CHECK(tgl.children().size() == 2);   // Type-C ports get no default child
  IntelDisplaySklVbt dg2(arena, base(0x56A0, 13), PchType::Dg2);
  dg2.use_defaults();
  CHECK(dg2.children().size() == 5 && dg2.children()[4].port == kPortDXelpd && dg2.children()[4].dvo_port == 3);
  CHECK(dg2.children()[3].port == kPortTc1 && dg2.children()[3].dvo_port == 14);   // TC1 is letter F on version 13+
  // A failed take() leaves nothing; defaults can follow.
  IntelDisplaySklVbt failed(arena, base(0x1916, 9), PchType::Spt);
  const std::vector<uint8_t> junk(100, 0);
  CHECK(failed.take(view(junk)) == VbtError::BadSignature && failed.children().size() == 0);
}

void test_truncation_and_bit_flips() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12);
  FakeVbt fake;
  fake.children.push_back(FakeVbtChild().type(kEdp).dvo(kDvoDpA).aux(0x40));
  fake.children.push_back(FakeVbtChild().type(kHdmi).dvo(kDvoHdmiB).ddc(2));
  fake.extra_blocks.push_back({53, 0x00, 0x00, 3, 4, 0, 0, 0, 0xA, 0xB, 0xC, 0xD});
  fake.extra_blocks.push_back(FakeVbt::block(27, {1, 2, 3}));
  const std::vector<uint8_t> file = fake.build();
  IntelDisplaySklVbt vbt(arena, tgl, PchType::Tgp);
  for (size_t length = 0; length < file.size(); ++length) {
    const std::vector<uint8_t> cut(file.begin(), file.begin() + long(length));
    CHECK(vbt.take(view(cut)) != VbtError::None);   // vbt_size is the full size
  }
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] = uint8_t(flipped[bit / 8] ^ (1u << (bit % 8)));
    if (vbt.take(view(flipped)) != VbtError::None) continue;
    ++accepted;
    for (uint8_t id : {2, 27, 40, 53}) (void)vbt.block(id);
    CHECK(vbt.children().size() <= kMaxChildDevices);
    for (const VbtChild& c : vbt.children()) CHECK(c.port != kNoPort && tgl.has_port(c.port));
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_validation();
  test_block_walk();
  test_tiger_lake_children();
  test_platform_port_maps();
  test_ddc_pins();
  test_field_versions();
  test_child_sizes_and_fixes();
  test_defaults();
  test_truncation_and_bit_flips();
  if (g_failed) {
    printf("IntelDisplaySklVbtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklVbtTest: all passed\n");
  return 0;
}
