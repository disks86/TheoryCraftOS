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

// The per-panel VBT data (IntelDisplaySklVbtPanel, document 8.6.7) against VBTs built in the test from the Vbt companion's layouts:
// panel type selection (OpRegion, block 40, PnP ID match), block 41 validation and generated pointers, DTD and generic DTD decoding,
// backlight, eDP, power features, PSR, general features, DSC, swing tables, the MIPI configuration with its pixel clock, and the MIPI
// sequences of versions 1-3 with the element reader and the version 11 fix-up. Every truncation and every single-bit flip of a VBT
// holding all of these blocks.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"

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

// Block data with little-endian puts that grow it.
struct Blk {
  std::vector<uint8_t> d;
  explicit Blk(size_t size = 0) : d(size, 0) {}
  Blk& put(size_t at, uint64_t v, int n) {
    if (d.size() < at + size_t(n)) d.resize(at + size_t(n), 0);
    for (int i = 0; i < n; ++i) d[at + size_t(i)] = i < 8 ? uint8_t(v >> (8 * i)) : 0;
    return *this;
  }
  Blk& u8(size_t at, uint64_t v) { return put(at, v, 1); }
  Blk& u16(size_t at, uint64_t v) { return put(at, v, 2); }
  Blk& u32(size_t at, uint64_t v) { return put(at, v, 4); }
  Blk& u64(size_t at, uint64_t v) { return put(at, v, 8); }
  Blk& bytes(size_t at, const std::vector<uint8_t>& b) {
    if (d.size() < at + b.size()) d.resize(at + b.size(), 0);
    for (size_t i = 0; i < b.size(); ++i) d[at + i] = b[i];
    return *this;
  }
};

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}
const DisplayInfo& tgl() {
  static const DisplayInfo info = info_for(0x9A49, 12);
  return info;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// A 1920x1080 DTD: clock 148.5 MHz, hblank 280, hsync offset 88 width 44, vblank 45, vsync offset 4 width 5, 344 x 194 mm, both
// syncs positive.
std::vector<uint8_t> dtd_1080p() {
  Blk b(18);
  b.u16(0, 14850);
  b.u8(2, 1920 & 0xFF).u8(3, 280 & 0xFF).u8(4, ((1920 >> 8) << 4) | (280 >> 8));
  b.u8(5, 1080 & 0xFF).u8(6, 45).u8(7, ((1080 >> 8) << 4) | 0);
  b.u8(8, 88).u8(9, 44);
  b.u16(0x0A, (4u << 4) | 5u);   // vsync offset lo 4, width lo 5; all high parts 0
  b.u8(0x0C, 344 & 0xFF).u8(0x0D, 194).u8(0x0E, ((344 >> 8) << 4) | 0);
  b.u8(0x11, (1u << 6) | (1u << 5) | (1u << 7));
  return b.d;
}

// The block 42 data: 16 entries of fp_timing (fp bytes, terminator 0xFFFF at its end), DTD, PnP ID; the name table and tail after.
std::vector<uint8_t> lfp_data(uint32_t fp, bool names = true) {
  Blk b;
  const uint32_t stride = fp + 18 + 10;
  for (uint32_t i = 0; i < 16; ++i) {
    const size_t at = size_t(i) * stride;
    b.u16(at, 1000 + i).u16(at + fp - 2, 0xFFFF);
    b.bytes(at + fp, dtd_1080p());
    b.u16(at + fp, 14850 + i);   // a distinct clock per panel
    b.u16(at + fp + 18, 0x4D10).u16(at + fp + 20, 0x1000 + i).u32(at + fp + 22, 0xABCD0000 + i).u8(at + fp + 26, 10 + i).u8(at + fp + 27, 30);
  }
  if (names) {
    const size_t name = size_t(16) * stride;
    for (uint32_t i = 0; i < 16; ++i) b.u8(name + 13 * i, 'A' + i);
    for (uint32_t i = 0; i < 16; ++i) b.u8(name + 0xD2 + i, 40 + i);   // seamless_drrs_min_refresh_rate
    b.u16(name + 0x132, 0);
  }
  return b.d;
}

// Block 41 for block 42 data at `data_offset` in the BDB.
std::vector<uint8_t> lfp_ptrs(uint32_t data_offset, uint32_t fp_pointer_size, uint32_t fp_real, bool names = true) {
  Blk b(0x94);
  b.u8(0, 3);
  const uint32_t stride = fp_real + 18 + 10;
  for (uint32_t i = 0; i < 16; ++i) {
    const size_t at = 1 + 9 * size_t(i);
    b.u16(at, data_offset + stride * i).u8(at + 2, fp_pointer_size);
    b.u16(at + 3, data_offset + stride * i + fp_real).u8(at + 5, 18);
    b.u16(at + 6, data_offset + stride * i + fp_real + 18).u8(at + 8, 10);
  }
  if (names) b.u16(0x91, data_offset + stride * 16).u8(0x93, 13);
  return b.d;
}

// BDB layout of FakeVbt: header 22, block 2 (3 + 5), then the extra blocks in order. Block 42 goes first, so its data is at 33.
constexpr uint32_t kLfpDataOffset = 22 + 8 + 3;

struct VbtBuild {
  FakeVbt fake;
  explicit VbtBuild(uint16_t version) { fake.bdb_version = version; }
  VbtBuild& add(uint8_t id, const std::vector<uint8_t>& data) {
    fake.extra_blocks.push_back(FakeVbt::block(id, data));
    return *this;
  }
  // A MIPI sequence block of version 3: the u16 size is ignored by the walk; version, u32 size, data.
  VbtBuild& add_sequence_v3(const std::vector<uint8_t>& data) {
    Blk b;
    b.u8(0, 3).u32(1, data.size()).bytes(5, data);
    std::vector<uint8_t> raw = {53, uint8_t(b.d.size()), uint8_t(b.d.size() >> 8)};
    raw.insert(raw.end(), b.d.begin(), b.d.end());
    fake.extra_blocks.push_back(raw);
    return *this;
  }
  std::vector<uint8_t> build() const { return fake.build(); }
};

// ---------------------------------------------------------------- tests

void test_pointers_and_timing() {
  DmaArena arena;
  // Valid block 41 with 46-byte fp_timing.
  {
    VbtBuild b(240);
    b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46));
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    LfpDataPointers p;
    CHECK(vbt_lfp_data_pointers(vbt, &p) && !p.generated);
    CHECK(p.fp_timing[0] == 0 && p.dtd[0] == 46 && p.pnp[0] == 64 && p.fp_timing[15] == 15 * 74);
    CHECK(p.fp_timing_size == 46 && p.name_size == 13 && p.name_offset == 16 * 74);
    VbtPanel panel;
    CHECK(vbt_parse_panel(vbt, tgl(), 3, &panel));
    CHECK(panel.has_timing && !panel.timing_from_generic_dtd);
    CHECK(panel.timing.clock_khz == (14850 + 3) * 10u);
    CHECK(panel.timing.hactive == 1920 && panel.timing.hsync_start == 2008 && panel.timing.hsync_end == 2052 && panel.timing.htotal == 2200);
    CHECK(panel.timing.vactive == 1080 && panel.timing.vsync_start == 1084 && panel.timing.vsync_end == 1089 && panel.timing.vtotal == 1125);
    CHECK(panel.timing.hsync_positive && panel.timing.vsync_positive && panel.timing.width_mm == 344 && panel.timing.height_mm == 194);
    CHECK(panel.has_pnp_id && panel.pnp_id[2] == 3 && panel.pnp_id[3] == 0x10);
    CHECK(panel.seamless_drrs_min_refresh == 43);
    CHECK(!vbt_parse_panel(vbt, tgl(), 16, &panel));
  }
  // An fp_timing pointer 6 bytes short of the stride: grown.
  {
    VbtBuild b(240);
    b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 40, 46));
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    LfpDataPointers p;
    CHECK(vbt_lfp_data_pointers(vbt, &p) && p.fp_timing_size == 46);
  }
  // Each validation rule.
  struct Break {
    size_t at;
    uint64_t value;
    int bytes;
  };
  const Break breaks[] = {
      {0, 2, 1},                      // num_entries
      {1 + 2, 31, 1},                 // fp_timing size below 32
      {1 + 5, 17, 1},                 // DTD size
      {1 + 8, 11, 1},                 // PnP size
      {1 + 9 * 5, kLfpDataOffset + 74 * 5 + 2, 2},   // panel 5 off the stride
      {1 + 3, kLfpDataOffset + 47, 2},               // DTD not contiguous in panel 0
      {1, kLfpDataOffset - 1, 2},                    // before block 42's data
      {0x93, 12, 1},                                 // name size
      {1 + 9 * 15, kLfpDataOffset + 74 * 15 + 0x4000, 2},   // outside block 42
  };
  for (const Break& br : breaks) {
    VbtBuild b(240);
    Blk ptrs;
    ptrs.d = lfp_ptrs(kLfpDataOffset, 46, 46);
    ptrs.put(br.at, br.value, br.bytes);
    b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, ptrs.d);
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    LfpDataPointers p;
    CHECK(!vbt_lfp_data_pointers(vbt, &p));
    VbtPanel panel;
    CHECK(vbt_parse_panel(vbt, tgl(), 0, &panel) && !panel.has_timing);
  }
  // A missing terminator.
  {
    Blk data;
    data.d = lfp_data(46);
    data.u16(74 * 9 + 44, 0x1234);
    VbtBuild b(240);
    b.add(kBdbLfpData, data.d).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46));
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    LfpDataPointers p;
    CHECK(!vbt_lfp_data_pointers(vbt, &p));
  }
  // Generated pointers: no block 41, 38-byte fp_timing; the name table when the block is large enough; not before BDB 155.
  {
    VbtBuild b(200);
    b.add(kBdbLfpData, lfp_data(38));
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    LfpDataPointers p;
    CHECK(vbt_lfp_data_pointers(vbt, &p) && p.generated && p.dtd[1] == 66 + 38 && p.name_size == 13 && p.name_offset == 16 * 66);
    VbtPanel panel;
    CHECK(vbt_parse_panel(vbt, tgl(), 1, &panel) && panel.timing.clock_khz == 148510);
    VbtBuild old(154);
    old.add(kBdbLfpData, lfp_data(38));
    const std::vector<uint8_t> old_bytes = old.build();
    CHECK(vbt.take(view(old_bytes)) == VbtError::None);
    CHECK(!vbt_lfp_data_pointers(vbt, &p));
    VbtBuild small(200);
    small.add(kBdbLfpData, std::vector<uint8_t>(16 * 66 - 1, 0));
    const std::vector<uint8_t> small_bytes = small.build();
    CHECK(vbt.take(view(small_bytes)) == VbtError::None);
    CHECK(!vbt_lfp_data_pointers(vbt, &p));
  }
  // Clamping of sync ends beyond the total.
  {
    Blk d;
    d.d = dtd_1080p();
    d.u8(3, 50).u8(4, 0x70);   // hblank 50: hsync end 2052 > htotal 1970
    VbtPanelTiming t;
    CHECK(decode_vbt_dtd(view(d.d), &t) && t.htotal == 1970 && t.hsync_end == 1970);
    CHECK(!decode_vbt_dtd(view(d.d).first(17), &t));
  }
}

void test_generic_dtd() {
  DmaArena arena;
  Blk g;
  g.u16(0, 28);
  for (uint32_t i = 0; i < 4; ++i) {
    const size_t at = 2 + 28 * size_t(i);
    g.u32(at, 241500 + i).u16(at + 4, 2560).u16(at + 6, 160).u16(at + 8, 48).u16(at + 0x0A, 32);
    g.u16(at + 0x0C, 1440).u16(at + 0x0E, 41).u16(at + 0x10, 3).u16(at + 0x12, 5).u16(at + 0x14, 300).u16(at + 0x16, 190);
    g.u8(at + 0x18, 1u << 7).put(at + 0x19, 0, 3);
  }
  VbtBuild b(240);
  b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46)).add(kBdbGenericDtd, g.d);
  const std::vector<uint8_t> bytes = b.build();
  IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  VbtPanel panel;
  CHECK(vbt_parse_panel(vbt, tgl(), 2, &panel) && panel.timing_from_generic_dtd && !panel.generic_dtd_size_unexpected);
  CHECK(panel.timing.clock_khz == 241502 && panel.timing.hactive == 2560 && panel.timing.hsync_start == 2608 && panel.timing.hsync_end == 2640);
  CHECK(panel.timing.htotal == 2720 && panel.timing.vtotal == 1481 && panel.timing.vsync_start == 1443 && panel.timing.vsync_end == 1448);
  CHECK(panel.timing.hsync_positive && !panel.timing.vsync_positive && panel.timing.width_mm == 300);
  // Panel type beyond the entry count: block 42's timing stays.
  CHECK(vbt_parse_panel(vbt, tgl(), 4, &panel) && !panel.timing_from_generic_dtd && panel.timing.hactive == 1920);
  // Before BDB 229: block 58 ignored.
  VbtBuild old(228);
  old.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46)).add(kBdbGenericDtd, g.d);
  const std::vector<uint8_t> old_bytes = old.build();
  CHECK(vbt.take(view(old_bytes)) == VbtError::None);
  CHECK(vbt_parse_panel(vbt, tgl(), 2, &panel) && !panel.timing_from_generic_dtd);
  // Overflowing fields refused.
  Blk bad(28);
  bad.u16(4, 0xFFFF).u16(6, 2);
  VbtPanelTiming t;
  CHECK(!decode_vbt_generic_dtd(view(bad.d), &t));
  CHECK(!decode_vbt_generic_dtd(view(bad.d).first(24), &t));
}

void test_panel_type() {
  DmaArena arena;
  Blk options(0x22);
  options.u8(0, 5).u8(1, 9);
  VbtBuild b(240);
  b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46)).add(kBdbLfpOptions, options.d);
  std::vector<uint8_t> bytes = b.build();
  IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  PanelTypeInputs in;
  PanelTypeResult r = select_panel_type(vbt, in);
  CHECK(r.type == 5 && r.source == PanelTypeSource::Vbt);
  in.second_panel = true;
  CHECK(select_panel_type(vbt, in).type == 9);
  in.opregion_type = 11;
  CHECK(select_panel_type(vbt, in).type == 9);   // not trusted
  in.opregion_trusted = true;
  r = select_panel_type(vbt, in);
  CHECK(r.type == 11 && r.source == PanelTypeSource::OpRegion);
  in.opregion_type = 16;
  CHECK(select_panel_type(vbt, in).source == PanelTypeSource::Vbt);
  // panel_type2 only from BDB 212.
  b.fake.bdb_version = 211;
  bytes = b.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  in = PanelTypeInputs();
  in.second_panel = true;
  CHECK(select_panel_type(vbt, in).type == 5);
  // 0xFF: by PnP ID.
  Blk by_pnp(0x22);
  by_pnp.u8(0, 0xFF);
  VbtBuild c(240);
  c.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46)).add(kBdbLfpOptions, by_pnp.d);
  bytes = c.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  in = PanelTypeInputs();
  CHECK(select_panel_type(vbt, in).source == PanelTypeSource::NeedEdid);
  std::vector<uint8_t> edid(128, 0);
  Blk e;
  e.d = edid;
  e.u16(8, 0x4D10).u16(10, 0x1007).u32(12, 0xABCD0007).u8(16, 17).u8(17, 30);
  in.edid = view(e.d);
  r = select_panel_type(vbt, in);
  CHECK(r.type == 7 && r.source == PanelTypeSource::PnpId);
  e.u8(16, 99);   // week differs: matched in the second pass
  r = select_panel_type(vbt, in);
  CHECK(r.type == 7 && r.source == PanelTypeSource::PnpId);
  e.u16(10, 0x2000);   // no panel
  r = select_panel_type(vbt, in);
  CHECK(r.type == 0 && r.source == PanelTypeSource::Fallback);
  // No block 40.
  VbtBuild d(240);
  bytes = d.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  r = select_panel_type(vbt, PanelTypeInputs());
  CHECK(r.type == 0 && r.source == PanelTypeSource::Fallback);
}

void test_features() {
  DmaArena arena;
  // Block 40 DRRS bits, block 44 power features, block 43 backlight, block 27 eDP, block 9 PSR, block 1 general.
  Blk options(0x22);
  options.u32(0x10, (2u << 2) | (0u << 4) | (1u << 6));   // panel 1 seamless, panel 2 static, panel 3 none
  Blk power(0x88);
  power.u16(0x18, 1u << 1).u16(0x1A, (1u << 1) | (1u << 2)).u16(0x20, 1u << 3).u16(0x36, 1u << 1).u16(0x38, 1u << 1);
  Blk light(0x131);
  light.u8(0, 6);
  for (uint32_t i = 0; i < 16; ++i) light.u8(1 + 6 * i, 2 | (i == 1 ? 4 : 0)).u16(2 + 6 * i, 200 + i).u8(4 + 6 * i, 7);
  light.u8(1 + 6 * 4, 1);   // panel 4: not PWM
  light.u8(0x71 + 1, 0x21);
  light.u16(0x81 + 4 * 1, 0xFFFF).u16(0xC1 + 4 * 1, 0x2000).u8(0x101 + 1, 16).u16(0x111 + 2 * 1, 250);
  Blk edp(0x352);
  edp.u16(10, 2000).u16(12, 10).u16(14, 20).u16(16, 500).u16(18, 5000);
  edp.u32(0xA0, 2u << 2);
  edp.u16(0xA4 + 2, 1 | (3 << 4) | (2 << 8) | (1 << 12));
  edp.u32(0xC4, 3u << 2);
  edp.u64(0xCC, 0xFFFFFFFFFFFFFF0Full);   // panel 1: 0 -> low vswing
  edp.u16(0x2EC + 2, 40500);
  edp.u16(0x30C + 2, 27000);
  edp.u16(0x32C, 1u << 1).u16(0x350, 1u << 1);
  Blk psr(0x64);
  psr.u16(6, 1 | 2 | (5 << 8)).u16(8, 1).u16(10, 2);
  psr.u32(0x60, 3u << 2);
  Blk general(7);
  general.u32(0, (1u << 9) | (1u << 10) | (1u << 18));
  general.u8(6, 2);
  VbtBuild b(261);
  b.add(kBdbLfpOptions, options.d).add(kBdbLfpPower, power.d).add(kBdbLfpBacklight, light.d).add(kBdbEdp, edp.d).add(kBdbPsr, psr.d);
  b.add(kBdbGeneralFeatures, general.d);
  std::vector<uint8_t> bytes = b.build();
  IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  VbtPanel p;
  CHECK(vbt_parse_panel(vbt, tgl(), 1, &p));
  CHECK(p.drrs == VbtDrrs::Seamless && p.psr_enabled && p.hobl && p.vrr);
  CHECK(p.backlight_present && p.backlight_active_low && p.backlight_pwm_hz == 201 && p.backlight_control_type == 1 && p.backlight_controller == 2);
  CHECK(p.backlight_precision_bits == 16 && p.backlight_level == 0xFFFF && p.backlight_min_brightness == 0x2000 / 255 && p.hdr_dpcd_refresh_timeout_ms == 3);
  CHECK(p.has_edp && p.t1_t3 == 2000 && p.t8 == 10 && p.t9 == 20 && p.t10 == 500 && p.t11_t12 == 5000 && p.edp_bpp == 30);
  CHECK(p.fast_link_rate_khz == 810000 && p.fast_link_lanes == 4 && p.fast_link_preemphasis == 2 && p.fast_link_vswing == 1);
  CHECK(p.sdrrs_msa_timing_delay == 3 && p.low_vswing && p.edp_max_link_rate_khz == 540000 && p.edp_dsc_disable && p.pipe_joiner);
  CHECK(p.has_psr && p.psr_full_link && p.psr_require_aux_wakeup && p.psr_idle_frames == 5);
  CHECK(p.psr_tp1_wakeup_us == 100 && p.psr_tp2_tp3_wakeup_us == 2500 && p.psr2_tp2_tp3_wakeup_us == 50);
  CHECK(p.ssc_enabled && p.ssc_khz == 100000 && p.rotate_180 && p.afc_startup == 7);
  CHECK(vbt_parse_panel(vbt, tgl(), 2, &p) && p.drrs == VbtDrrs::Static && !p.psr_enabled && !p.low_vswing);
  CHECK(vbt_parse_panel(vbt, tgl(), 3, &p) && p.drrs == VbtDrrs::Static);   // block 44 DRRS clear, DMRRS set: static
  CHECK(vbt_parse_panel(vbt, tgl(), 4, &p) && !p.backlight_present);
  // Panel 0: block 44 drrs bit clear and dmrrs clear -> none.
  CHECK(vbt_parse_panel(vbt, tgl(), 0, &p) && p.drrs == VbtDrrs::None);
  // Older VBT: block 12 features, PSR times x 100 µs, byte backlight level, fast link rate code.
  Blk driver(0x13);
  driver.u16(0x11, (1u << 9) | (1u << 12));   // psr on, drrs off, dmrrs on
  VbtBuild o(200);
  o.add(kBdbLfpOptions, options.d).add(kBdbDriverFeatures, driver.d).add(kBdbLfpBacklight, light.d).add(kBdbEdp, edp.d).add(kBdbPsr, psr.d);
  o.add(kBdbGeneralFeatures, general.d);
  bytes = o.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  CHECK(vbt_parse_panel(vbt, tgl(), 1, &p));
  CHECK(p.psr_enabled && p.drrs == VbtDrrs::Static && !p.hobl);
  CHECK(p.backlight_min_brightness == 7 && p.backlight_precision_bits == 8);
  CHECK(p.fast_link_rate_khz == 270000 && p.edp_max_link_rate_khz == 0 && !p.pipe_joiner);
  CHECK(p.psr_tp1_wakeup_us == 100 && p.psr_tp2_tp3_wakeup_us == 200 && p.psr2_tp2_tp3_wakeup_us == 200);
  CHECK(p.rotate_180 && p.afc_startup == -1);
  // Broxton: times x 100 µs even on BDB 205+.
  VbtBuild x(210);
  x.add(kBdbPsr, psr.d);
  bytes = x.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  const DisplayInfo bxt = info_for(0x5A84, 9);
  CHECK(vbt_parse_panel(vbt, bxt, 1, &p) && p.psr_tp1_wakeup_us == 100 && p.psr_tp2_tp3_wakeup_us == 200);
  CHECK(vbt_parse_panel(vbt, tgl(), 1, &p) && p.psr_tp1_wakeup_us == 100 && p.psr_tp2_tp3_wakeup_us == 2500);
  // BDB 234-235: a level above 255 means 16-bit precision.
  Blk light2(0x131);
  light2.u8(0, 6).u8(1, 2).u16(0x81, 1000).u16(0xC1, 510);
  VbtBuild y(234);
  y.add(kBdbLfpBacklight, light2.d);
  bytes = y.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  CHECK(vbt_parse_panel(vbt, tgl(), 0, &p) && p.backlight_precision_bits == 16 && p.backlight_min_brightness == 2);
  // An entry size other than 6: no backlight.
  light2.u8(0, 5);
  VbtBuild z(240);
  z.add(kBdbLfpBacklight, light2.d);
  bytes = z.build();
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  CHECK(vbt_parse_panel(vbt, tgl(), 0, &p) && !p.backlight_present);
}

void test_dsc_and_vswing() {
  DmaArena arena;
  Blk dsc;
  dsc.u16(0, 13);
  const size_t e = 2 + 13 * 2;
  dsc.u8(e, 0x21).u8(e + 1, 2).u8(e + 2, 5).u32(e + 3, 0x6).u8(e + 7, 4).u8(e + 8, 1).u8(e + 9, 9).u8(e + 0x0A, 0x6).u16(e + 0x0B, 108);
  dsc.put(2 + 13 * 3, 0, 13);
  Blk vs;
  vs.u8(0, 3).u8(1, 3);
  for (uint32_t i = 0; i < 3 * 16 * 3; ++i) vs.u32(2 + 4 * size_t(i), 1000 + i);
  VbtBuild b(240);
  b.add(kBdbCompressionParameters, dsc.d).add(kBdbVswingOverride, vs.d);
  const std::vector<uint8_t> bytes = b.build();
  IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  VbtChild child;
  child.dsi = true;
  child.compression_enable = true;
  child.compression_structure_index = 2;
  VbtDscParams d;
  CHECK(vbt_dsc_params(vbt, child, &d));
  CHECK(d.version_major == 1 && d.version_minor == 2 && d.rc_buffer_bytes == 1024u * 6 * 16 && d.slices_per_line == 4);
  CHECK(d.line_buffer_depth == 12 && d.block_prediction && d.max_bpp_code == 9 && d.max_bpc == 10 && d.slice_height == 108);
  CHECK(d.compressed_bpp(30) == 24 && d.compressed_bpp(18) == 18);
  child.compression_structure_index = 4;
  CHECK(!vbt_dsc_params(vbt, child, &d));
  child.compression_structure_index = 2;
  child.compression_method_cps = true;
  CHECK(!vbt_dsc_params(vbt, child, &d));
  // Swing tables: rows 10 below version 14, 16 from 14.
  VbtVswingTable t;
  CHECK(vbt_vswing_table(vbt, tgl(), 2, &t) && t.rows == 10 && t.columns == 3 && t.value(0, 0) == 1000 + 2 * 30 && t.value(9, 2) == 1000 + 2 * 30 + 29);
  CHECK(t.value(10, 0) == 0);
  DisplayInfo mtl;
  mtl.version = 14;
  CHECK(vbt_vswing_table(vbt, mtl, 1, &t) && t.rows == 16 && t.value(0, 0) == 1000 + 48);
  CHECK(vbt_vswing_table(vbt, mtl, 2, &t) && t.value(15, 2) == 1000 + 143);
  CHECK(!vbt_vswing_table(vbt, mtl, 3, &t));
  {
    // One value short of the third 16-row table: refused there, still usable as 10-row tables.
    Blk short_vs;
    short_vs.d = vs.d;
    short_vs.d.resize(short_vs.d.size() - 1);
    VbtBuild s(240);
    s.add(kBdbVswingOverride, short_vs.d);
    const std::vector<uint8_t> short_bytes = s.build();
    IntelDisplaySklVbt other(arena, tgl(), PchType::Tgp);
    CHECK(other.take(view(short_bytes)) == VbtError::None);
    CHECK(!vbt_vswing_table(other, mtl, 2, &t) && vbt_vswing_table(other, mtl, 1, &t) && vbt_vswing_table(other, tgl(), 2, &t));
  }
  CHECK(!vbt_vswing_table(vbt, tgl(), 3, &t));
  // Table index rules.
  CHECK(vbt_vswing_table_index(VswingPhy::C20, false, false, 810000, false) == 4);
  CHECK(vbt_vswing_table_index(VswingPhy::C20, false, false, 1000000, true) == 5);
  CHECK(vbt_vswing_table_index(VswingPhy::C10, true, false, 810000, false) == 3);
  CHECK(vbt_vswing_table_index(VswingPhy::C10, true, false, 540000, false) == 2);
  CHECK(vbt_vswing_table_index(VswingPhy::C10, false, false, 540000, false) == 1);
  CHECK(vbt_vswing_table_index(VswingPhy::C10, false, false, 270000, false) == 0);
  CHECK(vbt_vswing_table_index(VswingPhy::ElkhartLakeCombo, true, true, 810000, false) == 2);
  CHECK(vbt_vswing_table_index(VswingPhy::ElkhartLakeCombo, true, true, 540000, false) == 1);
  CHECK(vbt_vswing_table_index(VswingPhy::ElkhartLakeCombo, false, false, 540000, false) == 1);
  CHECK(vbt_vswing_table_index(VswingPhy::JasperLakeCombo, true, true, 810000, false) == 0);
  CHECK(vbt_vswing_table_index(VswingPhy::JasperLakeCombo, true, true, 540000, false) == 2);
  CHECK(vbt_vswing_table_index(VswingPhy::JasperLakeCombo, true, true, 270000, false) == 1);
  CHECK(vbt_vswing_table_index(VswingPhy::JasperLakeCombo, false, false, 810000, false) == 0);
  // Before BDB 218: no swing tables.
  VbtBuild old(217);
  old.add(kBdbVswingOverride, vs.d);
  const std::vector<uint8_t> old_bytes = old.build();
  CHECK(vbt.take(view(old_bytes)) == VbtError::None && !vbt_vswing_table(vbt, tgl(), 0, &t));
}

std::vector<uint8_t> mipi_config_block() {
  Blk m(822);
  const size_t c = 122 * 1;   // panel type 1
  m.u32(c + 2, (1u << 5 * 0) * 0 | (3u << 6) | (4u << 10) | (2u << 14) | (1u << 16));   // video burst, RGB888, 180 degrees, BTA off
  m.u16(c + 6, 1 | (3 << 2) | (2 << 4) | (1 << 7) | (2 << 8) | (1 << 10));            // front/back, 4 lanes, overlap 2, BGR
  m.u32(c + 0x0B, 1000000);
  m.u8(c + 0x17, 2);
  m.u16(c + 0x18, (1 << 1) | (1 << 2) | (1 << 3) | (1 << 4));
  m.u32(c + 0x1A, 11).u32(c + 0x1E, 12).u32(c + 0x22, 13).u32(c + 0x26, 14).u32(c + 0x2A, 15).u32(c + 0x2E, 16).u32(c + 0x32, 17);
  m.u32(c + 0x36, 0x05 | (0x22 << 8) | (0x0A << 16) | (0x11 << 24));
  m.u32(c + 0x3A, 18).u32(c + 0x3E, 19);
  m.u8(c + 0x5A, 1).u8(c + 0x5B, 2).u8(c + 0x5D, 3).u8(c + 0x5E, 4).u8(c + 0x5F, 5).u8(c + 0x60, 6).u8(c + 0x61, 7).u16(c + 0x62, 300);
  m.u8(c + 0x65, 8).u8(c + 0x66, 9).u8(c + 0x67, 10).u8(c + 0x68, 11).u16(c + 0x69, 400).u8(c + 0x6C, 12).u8(c + 0x6D, 13).u8(c + 0x6E, 14);
  m.u8(c + 0x6F, 15).u8(c + 0x70, 16);
  m.u16(0x2DC + 10, 100).u16(0x2DC + 12, 200).u16(0x2DC + 14, 300).u16(0x2DC + 16, 400).u16(0x2DC + 18, 500);
  return m.d;
}

void test_mipi_config() {
  DmaArena arena;
  VbtBuild b(240);
  b.add(kBdbMipiConfig, mipi_config_block());
  const std::vector<uint8_t> bytes = b.build();
  IntelDisplaySklVbt vbt(arena, tgl(), PchType::Tgp);
  CHECK(vbt.take(view(bytes)) == VbtError::None);
  VbtMipiConfig m;
  CHECK(vbt_mipi_config(vbt, 1, &m));
  CHECK(!m.command_mode && m.video_mode == DsiVideoMode::Burst && m.pixel_format == DsiPixelFormat::Rgb888 && m.rotation_degrees == 180);
  CHECK(m.bta_disabled && m.dual_link == 1 && m.lane_count == 4 && m.pixel_overlap == 2 && m.bgr);
  CHECK(m.dl_dcs_cabc_ports == 2 && m.dl_dcs_backlight_ports == 1 && m.target_burst_khz == 1000000 && m.escape_clock_divider == 2);
  CHECK(m.eot_disabled && m.clock_stop && m.blanking_during_bllp && m.lp_clock_during_lpm);
  CHECK(m.hs_tx_timeout == 11 && m.lp_rx_timeout == 12 && m.turn_around_timeout == 13 && m.device_reset_timer == 14);
  CHECK(m.master_init_timer == 15 && m.dbi_bw_timer == 16 && m.lp_byte_clk == 17);
  CHECK(m.prepare_cnt == 5 && m.clk_zero_cnt == 0x22 && m.trail_cnt == 0x0A && m.exit_zero_cnt == 0x11);
  CHECK(m.clk_lane_switch_cnt == 18 && m.hl_switch_cnt == 19 && m.tclk_miss == 1 && m.tclk_post == 2 && m.tclk_pre == 3);
  CHECK(m.tclk_prepare == 4 && m.tclk_settle == 5 && m.tclk_term_enable == 6 && m.tclk_trail == 7 && m.tclk_prepare_clkzero == 300);
  CHECK(m.td_term_enable == 8 && m.teot == 9 && m.ths_exit == 10 && m.ths_prepare == 11 && m.ths_prepare_hszero == 400);
  CHECK(m.ths_settle == 12 && m.ths_skip == 13 && m.ths_trail == 14 && m.tinit == 15 && m.tlpx == 16);
  CHECK(m.has_pps && m.panel_on_delay == 100 && m.bl_enable_delay == 200 && m.bl_disable_delay == 300 && m.panel_off_delay == 400);
  CHECK(m.panel_power_cycle_delay == 500 && m.bits_per_pixel() == 24);
  CHECK(!vbt_mipi_config(vbt, 6, &m));
  // Pixel clock: 148500 halved, plus ceil(1125 x 2 x 60 / 1000) = 135; burst ratio ceil(1e6 x 100 / (74385 x 24 / 4)) = 225.
  VbtMipiConfig cfg;
  CHECK(vbt_mipi_config(vbt, 1, &cfg));
  uint32_t pclk = 0;
  CHECK(vbt_dsi_pixel_clock(cfg, 148500, 1125, &pclk));
  const uint64_t base = 74250 + 135, rate = base * 24 / 4, ratio = (uint64_t{1000000} * 100 + rate - 1) / rate;
  CHECK(pclk == uint32_t((base * ratio + 99) / 100));
  cfg.target_burst_khz = 400000;   // below the bit rate
  CHECK(!vbt_dsi_pixel_clock(cfg, 148500, 1125, &pclk));
  cfg.video_mode = DsiVideoMode::NonBurstSyncEvents;
  cfg.dual_link = 2;
  CHECK(vbt_dsi_pixel_clock(cfg, 148500, 1125, &pclk) && pclk == 74250);
  cfg.pixel_format = DsiPixelFormat::Unknown;
  CHECK(!vbt_dsi_pixel_clock(cfg, 148500, 1125, &pclk));
}

// Panel entries of a sequence block: (id, data) pairs with the version's header.
std::vector<uint8_t> sequence_panels(uint8_t version, const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& panels) {
  Blk b;
  size_t at = 0;
  for (const auto& p : panels) {
    b.u8(at, p.first);
    if (version >= 3) b.u32(at + 1, p.second.size()), at += 5;
    else b.u16(at + 1, p.second.size()), at += 3;
    b.bytes(at, p.second);
    at += p.second.size();
  }
  return b.d;
}

void test_mipi_sequences() {
  DmaArena arena;
  const DisplayInfo icl = info_for(0x8A52, 11);
  const DisplayInfo skl = info_for(0x1916, 9);
  // Version 2: power on {send packet (HS, VC 1, port 1, DCS long write 0x39, 3 bytes), delay 120 ms, GPIO 3 = 1 (source 1),
  // I2C bus 4 addr 0x2C reg 0x10 two bytes}, display on {delay}, end.
  std::vector<uint8_t> v2 = {
      10,
      1, 0x01 | (1 << 1) | (1 << 3), 0x39, 3, 0, 0xAA, 0xBB, 0xCC,
      2, 0xC0, 0xD4, 0x01, 0x00,
      3, 3, 0x01 | (1 << 1),
      4, 0, 0, 4, 0x2C, 0x00, 0x10, 2, 0x55, 0x66,
      0,
      3, 2, 0x10, 0, 0, 0, 0,
      0};
  {
    Blk block;
    block.u8(0, 2).bytes(1, sequence_panels(2, {{0, {0}}, {1, v2}}));
    VbtBuild b(240);
    b.add(kBdbMipiSequence, block.d);
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, icl, PchType::Icp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    VbtMipiSequences s;
    CHECK(vbt_mipi_sequences(vbt, icl, 1, &s) && s.version == 2);
    // No init OTP but a display-on: swapped on version 11.
    CHECK(s.swapped_init_otp && s.sequence[uint32_t(MipiSequence::DisplayOn)].empty() && !s.sequence[uint32_t(MipiSequence::InitOtp)].empty());
    MipiElementReader r(s.sequence[uint32_t(MipiSequence::PowerOn)], s.version);
    MipiElement e;
    CHECK(r.next(&e) && e.opcode == 1 && e.hs_mode && e.virtual_channel == 1 && e.port == 1 && e.data_type == 0x39 && e.payload.size() == 3 && e.payload[2] == 0xCC);
    CHECK(r.next(&e) && e.opcode == 2 && e.delay_us == 120000);
    CHECK(r.next(&e) && e.opcode == 3 && e.gpio_number == 3 && e.gpio_level && e.gpio_source == 1);
    CHECK(r.next(&e) && e.opcode == 4 && e.i2c_bus == 4 && e.i2c_address == 0x2C && e.i2c_register == 0x10 && e.payload.size() == 2 && e.payload[1] == 0x66);
    CHECK(!r.next(&e) && !r.failed());
    MipiElementReader on(s.sequence[uint32_t(MipiSequence::InitOtp)], s.version);
    CHECK(on.next(&e) && e.opcode == 2 && e.delay_us == 0x10 && !on.next(&e) && !on.failed());
    // Version 9: no fix-up. Panel 0 has no sequences; panel 2 is not there.
    CHECK(vbt_mipi_sequences(vbt, skl, 1, &s) && !s.swapped_init_otp && !s.sequence[uint32_t(MipiSequence::DisplayOn)].empty());
    CHECK(vbt_mipi_sequences(vbt, icl, 0, &s) && s.sequence[uint32_t(MipiSequence::PowerOn)].empty());
    CHECK(!vbt_mipi_sequences(vbt, icl, 2, &s));
  }
  // Version 3: sizes on every sequence and element; an unknown opcode skipped; GPIO with index; PMIC.
  {
    Blk seq;
    seq.u8(0, 2);   // init OTP
    std::vector<uint8_t> elements = {
        1, 6, 0x00, 0x05, 2, 0, 0x29, 0x00,                 // send packet: LP, DCS short write, 2 bytes
        3, 3, 7, 9, 0x01,                                   // GPIO index 7, number 9, high
        9, 2, 0xEE, 0xEE,                                   // unknown opcode 9: skipped
        6, 15, 0, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12, 1, 0, 0, 0, 0xFF, 0, 0, 0,   // PMIC
        0};
    seq.u32(1, elements.size()).bytes(5, elements);
    seq.u8(5 + elements.size(), 0);   // end of the sequence list
    VbtBuild b(240);
    b.add_sequence_v3(sequence_panels(3, {{1, seq.d}}));
    const std::vector<uint8_t> bytes = b.build();
    IntelDisplaySklVbt vbt(arena, icl, PchType::Icp);
    CHECK(vbt.take(view(bytes)) == VbtError::None);
    VbtMipiSequences s;
    CHECK(vbt_mipi_sequences(vbt, icl, 1, &s) && s.version == 3 && !s.swapped_init_otp);
    MipiElementReader r(s.sequence[uint32_t(MipiSequence::InitOtp)], 3);
    MipiElement e;
    CHECK(r.next(&e) && e.opcode == 1 && !e.hs_mode && e.data_type == 0x05 && e.payload.size() == 2 && e.payload[0] == 0x29);
    CHECK(r.next(&e) && e.opcode == 3 && e.gpio_index == 7 && e.gpio_number == 9 && e.gpio_level);
    CHECK(r.next(&e) && e.opcode == 9 && e.payload.size() == 2);
    CHECK(r.next(&e) && e.opcode == 6 && e.pmic_address == 0x1234 && e.pmic_register == 0x12345678 && e.pmic_value == 1 && e.pmic_mask == 0xFF);
    CHECK(!r.next(&e) && !r.failed());
  }
  // Malformed: version 4, an unknown sequence id, an unknown element on version 2, a truncated packet, a v3 end not last.
  {
    auto expect_fail = [&](std::vector<uint8_t> block, bool v3) {
      VbtBuild b(240);
      if (v3) b.add_sequence_v3(block);
      else b.add(kBdbMipiSequence, block);
      const std::vector<uint8_t> bytes = b.build();
      IntelDisplaySklVbt vbt(arena, icl, PchType::Icp);
      CHECK(vbt.take(view(bytes)) == VbtError::None);
      VbtMipiSequences s;
      CHECK(!vbt_mipi_sequences(vbt, icl, 1, &s));
    };
    Blk v4;
    v4.u8(0, 4).bytes(1, sequence_panels(2, {{1, {0}}}));
    expect_fail(v4.d, false);
    Blk unknown_seq;
    unknown_seq.u8(0, 2).bytes(1, sequence_panels(2, {{1, {12, 0, 0}}}));
    expect_fail(unknown_seq.d, false);
    Blk unknown_element;
    unknown_element.u8(0, 2).bytes(1, sequence_panels(2, {{1, {10, 7, 0, 0}}}));
    expect_fail(unknown_element.d, false);
    Blk truncated;
    truncated.u8(0, 2).bytes(1, sequence_panels(2, {{1, {10, 1, 0, 0x39, 50, 0, 1, 2}}}));
    expect_fail(truncated.d, false);
    Blk early_end;
    early_end.u8(0, 3).u32(1, 9).bytes(5, {2, 0, 0, 0, 0, 0, 0});   // sequence size 4 but end at its first byte
    std::vector<uint8_t> panel = {3, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0};
    expect_fail(sequence_panels(3, {{1, panel}}), true);
    Blk missing_end;
    missing_end.u8(0, 2).bytes(1, sequence_panels(2, {{1, {10, 2, 1, 0, 0, 0}}}));
    expect_fail(missing_end.d, false);
  }
}

// A VBT with every block of 8.6.7; then every truncation and every single-bit flip through every parser here.
std::vector<uint8_t> full_vbt() {
  Blk options(0x22);
  options.u8(0, 1).u32(0x10, 0xFFFFFFFF);
  Blk power(0x88);
  power.u16(0x18, 0xFFFF).u16(0x1A, 0);
  Blk light(0x131);
  light.u8(0, 6);
  for (uint32_t i = 0; i < 16; ++i) light.u8(1 + 6 * i, 2).u16(2 + 6 * i, 200);
  Blk edp(0x352);
  edp.u16(10, 2000).u32(0xA0, 0xFFFFFFFF);
  Blk psr(0x64);
  psr.u16(6, 3).u32(0x60, 0xFFFFFFFF);
  Blk general(7);
  general.u32(0, 0xFFFFFF).u8(6, 1);
  Blk g;
  g.u16(0, 28).u32(2 + 28, 100000).u16(2 + 28 + 4, 800).u16(2 + 28 + 0x0C, 600).u8(2 + 28 * 2 - 1, 0);
  Blk dsc;
  dsc.u16(0, 13).put(2, 0x0F0F0F0F0F, 5).put(2 + 13, 0xFF, 1);
  Blk vs;
  vs.u8(0, 1).u8(1, 3).put(2, 0, 10 * 3 * 4);
  VbtBuild b(250);
  b.add(kBdbLfpData, lfp_data(46)).add(kBdbLfpDataPointers, lfp_ptrs(kLfpDataOffset, 46, 46)).add(kBdbLfpOptions, options.d);
  b.add(kBdbLfpPower, power.d).add(kBdbLfpBacklight, light.d).add(kBdbEdp, edp.d).add(kBdbPsr, psr.d).add(kBdbGeneralFeatures, general.d);
  b.add(kBdbGenericDtd, g.d).add(kBdbCompressionParameters, dsc.d).add(kBdbVswingOverride, vs.d).add(kBdbMipiConfig, mipi_config_block());
  std::vector<uint8_t> elements = {2, 4, 0x10, 0, 0, 0, 0};
  Blk sequence;
  sequence.u8(0, 2).u32(1, elements.size()).bytes(5, elements).u8(5 + elements.size(), 0);
  b.add_sequence_v3(sequence_panels(3, {{1, sequence.d}}));
  return b.build();
}

void exercise(IntelDisplaySklVbt& vbt, const DisplayInfo& info) {
  std::vector<uint8_t> edid(128, 0);
  PanelTypeInputs in;
  in.edid = view(edid);
  (void)select_panel_type(vbt, in);
  for (uint8_t type : {uint8_t(0), uint8_t(1), uint8_t(15)}) {
    VbtPanel p;
    (void)vbt_parse_panel(vbt, info, type, &p);
    VbtMipiConfig m;
    if (vbt_mipi_config(vbt, type, &m)) {
      uint32_t pclk = 0;
      (void)vbt_dsi_pixel_clock(m, p.timing.clock_khz, p.timing.vtotal, &pclk);
    }
    VbtMipiSequences s;
    if (vbt_mipi_sequences(vbt, info, type, &s)) {
      for (const ConstByteView& stream : s.sequence) {
        MipiElementReader r(stream, s.version);
        MipiElement e;
        uint32_t guard = 0;
        while (r.next(&e) && ++guard < 100000) {
        }
      }
    }
  }
  VbtChild child;
  child.dsi = child.compression_enable = true;
  VbtDscParams d;
  (void)vbt_dsc_params(vbt, child, &d);
  VbtVswingTable t;
  if (vbt_vswing_table(vbt, info, 0, &t)) (void)t.value(t.rows - 1, t.columns - 1);
}

void test_full_vbt_mutations() {
  DmaArena arena;
  const DisplayInfo icl = info_for(0x8A52, 11);
  const std::vector<uint8_t> good = full_vbt();
  IntelDisplaySklVbt vbt(arena, icl, PchType::Icp);
  CHECK(vbt.take(view(good)) == VbtError::None);
  VbtPanel p;
  CHECK(vbt_parse_panel(vbt, icl, 1, &p) && p.has_timing && p.timing_from_generic_dtd && p.backlight_present && p.has_edp && p.has_psr);
  VbtMipiSequences s;
  CHECK(vbt_mipi_sequences(vbt, icl, 1, &s) && !s.sequence[uint32_t(MipiSequence::InitOtp)].empty());
  exercise(vbt, icl);
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + long(length));
    if (vbt.take(view(cut)) == VbtError::None) exercise(vbt, icl);
  }
  for (size_t at = 0; at < good.size(); ++at) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = good;
      flipped[at] ^= uint8_t(1u << bit);
      if (vbt.take(view(flipped)) == VbtError::None) exercise(vbt, icl);
    }
  }
}

}  // namespace

int main() {
  test_pointers_and_timing();
  test_generic_dtd();
  test_panel_type();
  test_features();
  test_dsc_and_vswing();
  test_mipi_config();
  test_mipi_sequences();
  test_full_vbt_mutations();
  if (g_failed) {
    printf("IntelDisplaySklVbtPanelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklVbtPanelTest: all passed\n");
  return 0;
}
