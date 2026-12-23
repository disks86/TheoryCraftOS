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

// The OpRegion and the VBT (DisplayLegacy.md section 8; formats in DisplaySkylakeAndLater.md 8.6 and DisplaySkylakeAndLater.Vbt.md).
// VBT images are written byte by byte at offsets taken by hand from the companion tables: header validation in the document's order,
// the block walk (first block wins, a block past the BDB fails, block 53 version 3 size), general features with the per-generation SSC
// frequency, the trusted-CRT rule, child devices (sizes, unusable tables, SDVO mapping, port A TMDS on DDI), driver features (integrated
// LVDS before and after Ironlake), the LFP data pointers (validation, the 6-byte stride, generation from BDB 155, PnP matching), the
// DTD decode with clamping, block 58, the backlight block (entry size, type, BDB 191 and 234 fields), the eDP block. Then truncation of
// a full VBT at every length and random bit flips (no read outside the image under ASan). OpRegion: header and signature, mailbox 4
// size, the RVDA cases of 2.0 and 2.1, copying and trimming, the ACPI mailbox device lists, ASLE readiness and the backlight request.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "FakeIntelDisplayLegacyGmbus.hpp"
#include "FakeIntelDisplayLegacyPci.hpp"
#include "FakeIntelDisplayLegacyVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

static Chip chip_of(Platform platform, Pch pch = Pch::None) {
  Chip chip;
  chip.platform = platform;
  chip.pch = pch;
  return chip;
}

// ---- Block builders (offsets from DisplaySkylakeAndLater.Vbt.md) -----------------------------------------------------------------

static VbtBlock general_features(bool ssc, bool ssc_alt, bool clock_mode, bool fdi_inverted, bool rotate, bool crt, bool tv) {
  VbtBlock b{1, {}};
  b.grow(7);
  b.put8(1, (ssc ? 0x02 : 0) | (ssc_alt ? 0x04 : 0) | (clock_mode ? 0x40 : 0));   // bits 9, 10, 14
  b.put8(2, (rotate ? 0x04 : 0) | (fdi_inverted ? 0x08 : 0));                      // bits 18, 19
  b.put8(4, (crt ? 0x01 : 0) | (tv ? 0x02 : 0));
  return b;
}

struct ChildSpec {
  uint16_t handle, type;
  uint8_t dvo_port, ddc_pin, target = 0, i2c_pin = 0, wiring = 0, aux = 0, level_shift = 0;
  bool lane_reversal = false;
};

static VbtBlock general_definitions(uint8_t crt_pin, uint8_t child_size, const std::vector<ChildSpec>& children) {
  VbtBlock b{2, {}};
  b.put8(0, crt_pin);
  b.put8(4, child_size);
  b.grow(5);
  for (size_t i = 0; i < children.size(); ++i) {
    const size_t at = 5 + i * child_size;
    const ChildSpec& c = children[i];
    b.grow(at + child_size);
    b.put16(at + 0x00, c.handle);
    b.put16(at + 0x02, c.type);
    if (child_size > 0x07) b.put8(at + 0x07, c.level_shift & 0x1F);
    if (child_size > 0x13) {
      b.put8(at + 0x10, c.dvo_port);
      b.put8(at + 0x11, c.i2c_pin);
      b.put8(at + 0x12, c.target);
      b.put8(at + 0x13, c.ddc_pin);
    }
    if (child_size > 0x17) b.put8(at + 0x17, c.lane_reversal ? 0x02 : 0);
    if (child_size > 0x19) b.put8(at + 0x19, c.aux);
    if (child_size > 0x1C) b.put8(at + 0x1C, c.wiring);
  }
  return b;
}

static VbtBlock driver_features(uint8_t lvds_config) {
  VbtBlock b{12, {}};
  b.grow(19);
  b.put8(8, static_cast<uint32_t>(lvds_config) << 3);   // u16 at 0x07 bits 12:11 = byte 8 bits 4:3
  return b;
}

static VbtBlock lfp_options(uint8_t panel_type, bool dither, uint32_t drrs_bits) {
  VbtBlock b{40, {}};
  b.grow(34);
  b.put8(0, panel_type);
  b.put8(2, dither ? 0x20 : 0);
  b.put32(0x10, drrs_bits);
  return b;
}

// An 18-byte DTD: 1280x800, hblank 160, hsync offset 48 width 32, vblank 23, vsync offset 3 width 6, 71 MHz, +hsync -vsync, 261x163 mm.
static void put_dtd(VbtBlock& b, size_t at, uint32_t clock_10khz = 7100, uint32_t hactive = 1280, uint32_t hsync_width = 32) {
  b.put16(at + 0, clock_10khz);
  b.put8(at + 2, hactive & 0xFF);
  b.put8(at + 3, 160);
  b.put8(at + 4, ((hactive >> 8) << 4) | 0);
  b.put8(at + 5, 800 & 0xFF);
  b.put8(at + 6, 23);
  b.put8(at + 7, (800 >> 8) << 4);
  b.put8(at + 8, 48);
  b.put8(at + 9, hsync_width & 0xFF);
  b.put8(at + 0x0A, (3 << 4) | 6);
  b.put8(at + 0x0B, ((hsync_width >> 8) & 3) << 4);
  b.put8(at + 0x0C, 261 & 0xFF);
  b.put8(at + 0x0D, 163);
  b.put8(at + 0x0E, (261 >> 8) << 4);
  b.put8(at + 0x11, 0x40);
}

struct LfpImage {
  VbtBlock ptrs{41, {}};
  VbtBlock data{42, {}};
};

// Blocks 41 and 42 for 16 panels, `fp_table` bytes of fp_timing listed in block 41 and `hole` unlisted bytes after it (0 or 6), with
// panel `mode_panel` holding the DTD and an fp_timing of 1280x800 with LVDS value `lvds`. `data_start` is the BDB offset of block
// 42's data (the pointers are BDB-relative).
static LfpImage lfp_tables(uint32_t data_start, uint32_t fp_table, uint32_t hole, uint32_t mode_panel, uint32_t lvds) {
  LfpImage img;
  const uint32_t fp = fp_table + hole;
  const uint32_t stride = fp + 18 + 10;
  img.data.grow(stride * 16 + 13 * 16);
  img.ptrs.put8(0, 3);
  for (uint32_t i = 0; i < 16; ++i) {
    const size_t at = 1 + 9 * i;
    const uint32_t base = i * stride;
    img.ptrs.put16(at + 0, data_start + base);
    img.ptrs.put8(at + 2, fp_table);
    img.ptrs.put16(at + 3, data_start + base + fp);
    img.ptrs.put8(at + 5, 18);
    img.ptrs.put16(at + 6, data_start + base + fp + 18);
    img.ptrs.put8(at + 8, 10);
    // The terminator ends the fp_timing table (inside the 6-byte hole when there is one).
    img.data.put16(base + fp - 2, 0xFFFF);
    // PnP ID: manufacturer 0x1234 + i, product 0x5678, serial 1000 + i, week 10, year 20.
    img.data.put16(base + fp + 18 + 0, 0x1234 + i);
    img.data.put16(base + fp + 18 + 2, 0x5678);
    img.data.put32(base + fp + 18 + 4, 1000 + i);
    img.data.put8(base + fp + 18 + 8, 10);
    img.data.put8(base + fp + 18 + 9, 20);
  }
  img.ptrs.put16(0x91, data_start + stride * 16);
  img.ptrs.put8(0x93, 13);
  img.ptrs.grow(148);
  const uint32_t base = mode_panel * stride;
  img.data.put16(base + 0, 1280);
  img.data.put16(base + 2, 800);
  img.data.put32(base + 8, lvds);
  put_dtd(img.data, base + fp);
  return img;
}

static VbtBlock backlight_block(uint8_t entry_size, uint32_t panel, uint8_t type, bool active_low, uint16_t hz, uint8_t min, uint8_t controller) {
  VbtBlock b{43, {}};
  b.grow(305);
  b.put8(0, entry_size);
  b.put8(1 + 6 * panel, type | (active_low ? 0x04 : 0));
  b.put16(1 + 6 * panel + 1, hz);
  b.put8(1 + 6 * panel + 3, min);
  b.put8(0x71 + panel, (controller << 4) | 2);
  return b;
}

static VbtBlock edp_block(uint32_t panel) {
  VbtBlock b{27, {}};
  b.grow(0xD4);
  b.put16(10 * panel + 0, 2100);
  b.put16(10 * panel + 2, 500);
  b.put16(10 * panel + 4, 600);
  b.put16(10 * panel + 6, 5000);
  b.put16(10 * panel + 8, 5100);
  b.put32(0xA0, 1u << (2 * panel));                                 // 24 bpp
  b.put16(0xA4 + 2 * panel, 1 | (3 << 4) | (2 << 8) | (1 << 12));   // HBR, 4 lanes, pre-emphasis 2, swing 1
  b.put32(0xC4, 3u << (2 * panel));
  // edp_vswing_preemph: panel `panel` 0 (low swing), all others 1.
  uint64_t table = 0x1111111111111111ull & ~(0xFull << (4 * panel));
  b.put32(0xCC, static_cast<uint32_t>(table));
  b.put32(0xD0, static_cast<uint32_t>(table >> 32));
  return b;
}

// A complete GM45 VBT (BDB 165) with every block parsed.
static std::vector<uint8_t> full_vbt(uint16_t version = 165, uint8_t panel_type = 2) {
  std::vector<VbtBlock> blocks;
  blocks.push_back(general_features(true, true, true, true, true, false, true));
  blocks.push_back(general_definitions(3, 33,
                                       {{0x0004, 0x60D2, vbt::kDevicePortDvob, 5, 0x70, 3, vbt::kDeviceWireDvob, 0, 6},
                                        {0x0040, 0x68C6, vbt::kDvoPortDpc, 4, 0, 0, 0, vbt::kDpAuxC, 0},
                                        {0x0000, 0x0000, 0, 0, 0, 0, 0, 0, 0},   // empty slot, skipped
                                        {0x0008, 0x1022, vbt::kDvoPortLvds, 3, 0, 0, 0, 0, 0}}));
  blocks.push_back(driver_features(vbt::kBdbDriverFeatureIntLvds));
  blocks.push_back(lfp_options(panel_type, true, 2u << (2 * 2)));
  blocks.push_back(backlight_block(6, 2, 2, true, 210, 15, 1));
  blocks.push_back(edp_block(2));
  // Block 41 then 42: block 42's data offset inside the BDB is known once the blocks before it are laid out.
  uint32_t offset = 22;
  for (const VbtBlock& b : blocks) offset += 3 + static_cast<uint32_t>(b.data.size());
  const uint32_t ptrs_size = 148;
  const uint32_t data_start = offset + 3 + ptrs_size + 3;
  LfpImage lfp = lfp_tables(data_start, 40, 6, 2, 0x80300300u);
  blocks.push_back(lfp.ptrs);
  blocks.push_back(lfp.data);
  return build_vbt(version, blocks);
}

// ---- Tests -----------------------------------------------------------------------------------------------------------------------

static void test_fields() {
  const uint8_t bytes[6] = {0x34, 0x12, 0xF0, 0x0F, 0xAA, 0x55};
  const ConstByteView v(bytes, 6);
  CHECK(vbt_field(v, vbt::VbtField{0, 0, 16, 1, 2, 0, 0}) == 0x1234);
  CHECK(vbt_field(v, vbt::VbtField{2, 4, 8, 1, 0, 0, 0}) == 0xFF);   // crosses into the next byte
  CHECK(vbt_field(v, vbt::VbtField{4, 0, 16, 1, 2, 0, 0}) == 0x55AA);
  CHECK(vbt_field(v, vbt::VbtField{5, 0, 16, 1, 2, 0, 0}) == 0x0055);   // the byte past the end reads 0
  CHECK(vbt_field(v, vbt::VbtField{8, 0, 32, 1, 4, 0, 0}) == 0);
  CHECK(vbt_field(v, vbt::VbtField{0, 0, 8, 3, 2, 0, 0}, 2) == 0xAA);    // element 2 of stride 2
  CHECK(vbt_field(v, vbt::VbtField{0, 0, 8, 3, 2, 0, 0}, 3) == 0);       // past the count
  CHECK(vbt_field(v, vbt::VbtField{0, 0, 0, 1, 16, 0, 0}) == 0);         // aggregate: no value
  CHECK(vbt_field_bytes(v, vbt::VbtField{4, 0, 0, 2, 4, 0, 0}, 0).size() == 2);   // clipped
  CHECK(vbt_field_bytes(v, vbt::VbtField{4, 0, 0, 2, 4, 0, 0}, 1).empty());
  CHECK(vbt_panel_bits(0xE4, 0, 2) == 0 && vbt_panel_bits(0xE4, 1, 2) == 1 && vbt_panel_bits(0xE4, 3, 2) == 3);
  CHECK(vbt_panel_bits(0xF000000000000000ull, 15, 4) == 0xF);
}

static void test_headers() {
  std::vector<uint8_t> vbt = build_vbt(165, {general_features(false, false, false, false, false, false, false)});
  Vbt v;
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  CHECK(v.version() == 165);
  CHECK(Vbt::open(ConstByteView(vbt.data(), 47), &v) == VbtStatus::TooSmall);
  {
    std::vector<uint8_t> bad = vbt;
    bad[1] = 'X';
    CHECK(Vbt::open(view(bad), &v) == VbtStatus::BadSignature);
  }
  {
    std::vector<uint8_t> bad = vbt;
    bad[0x18] = static_cast<uint8_t>(bad.size() + 1);
    bad[0x19] = static_cast<uint8_t>((bad.size() + 1) >> 8);
    CHECK(Vbt::open(view(bad), &v) == VbtStatus::BadSize);
  }
  {
    // bdb_offset + 22 > vbt_size; and a huge bdb_offset that would wrap a 32-bit sum.
    std::vector<uint8_t> bad = vbt;
    bad[0x1C] = static_cast<uint8_t>(bad.size() - 21);
    bad[0x1D] = static_cast<uint8_t>((bad.size() - 21) >> 8);
    CHECK(Vbt::open(view(bad), &v) == VbtStatus::BadBdb);
    bad[0x1C] = 0xF0;
    bad[0x1D] = 0xFF;
    bad[0x1E] = 0xFF;
    bad[0x1F] = 0xFF;
    CHECK(Vbt::open(view(bad), &v) == VbtStatus::BadBdb);
  }
  {
    std::vector<uint8_t> bad = vbt;
    bad[48 + 0x14] = static_cast<uint8_t>(bad.size());   // bdb_size larger than what follows the BDB offset
    bad[48 + 0x15] = static_cast<uint8_t>(bad.size() >> 8);
    CHECK(Vbt::open(view(bad), &v) == VbtStatus::BadBdb);
  }
  {
    // vbt_size smaller than the buffer: only vbt_size counts (the trailing bytes are ignored).
    std::vector<uint8_t> longer = vbt;
    longer.resize(vbt.size() + 100, 0xEE);
    CHECK(Vbt::open(view(longer), &v) == VbtStatus::Ok);
    CHECK(v.bdb().size() == vbt.size() - 48);
  }
}

static void test_block_walk() {
  VbtBlock a{7, {1, 2, 3}};
  VbtBlock b{7, {9}};
  VbtBlock c{8, {4, 5}};
  std::vector<uint8_t> vbt = build_vbt(165, {a, b, c});
  Vbt v;
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  ConstByteView block;
  CHECK(v.find_block(7, &block) && block.size() == 3 && block[0] == 1);   // the first wins
  CHECK(v.find_block(8, &block) && block.size() == 2 && block[1] == 5);
  CHECK(v.find_block(9, &block) && block.empty());                         // absent: empty, no error
  // A block whose size runs past the BDB: blocks before it are found, it and anything after are a failure.
  std::vector<uint8_t> bad = vbt;
  const size_t c_header = 48 + 22 + 3 + 3 + 3 + 1;
  bad[c_header + 1] = 50;
  CHECK(Vbt::open(view(bad), &v) == VbtStatus::Ok);
  CHECK(v.find_block(7, &block) && block.size() == 3);
  CHECK(!v.find_block(8, &block));
  CHECK(!v.find_block(9, &block));
  // Block 53 version 3: the 32-bit size counts the data after the 5-byte header.
  VbtBlock seq{53, {3, 4, 0, 0, 0, 0xA, 0xB, 0xC, 0xD}};
  std::vector<uint8_t> mipi = build_vbt(200, {seq});
  CHECK(Vbt::open(view(mipi), &v) == VbtStatus::Ok);
  CHECK(v.find_block(53, &block) && block.size() == 9 && block[8] == 0xD);
  VbtBlock seq_bad{53, {3, 9, 0, 0, 0, 0xA}};
  std::vector<uint8_t> mipi_bad = build_vbt(200, {seq_bad});
  CHECK(Vbt::open(view(mipi_bad), &v) == VbtStatus::Ok);
  CHECK(!v.find_block(53, &block));
  // Version 1/2 sequences use the 16-bit size.
  VbtBlock seq_v1{53, {1, 0xFF, 0xFF, 0xFF, 0xFF, 1}};
  std::vector<uint8_t> mipi_v1 = build_vbt(180, {seq_v1});
  CHECK(Vbt::open(view(mipi_v1), &v) == VbtStatus::Ok);
  CHECK(v.find_block(53, &block) && block.size() == 6);
  // A header_size past the BDB: no blocks.
  std::vector<uint8_t> hs = vbt;
  hs[48 + 0x12] = 0xFF;
  hs[48 + 0x13] = 0xFF;
  CHECK(Vbt::open(view(hs), &v) == VbtStatus::Ok);
  CHECK(v.find_block(7, &block) && block.empty());
}

static void test_general_features() {
  Vbt v;
  VbtInfo info;
  // Gen2: alternate 66667, normal 48000; Gen3/Gen4 100000/96000; PCH and later 100000/120000.
  CHECK(vbt_ssc_frequency_khz(Platform::I830, true) == 66667 && vbt_ssc_frequency_khz(Platform::I85x, false) == 48000);
  CHECK(vbt_ssc_frequency_khz(Platform::I945GM, true) == 100000 && vbt_ssc_frequency_khz(Platform::GM45, false) == 96000);
  CHECK(vbt_ssc_frequency_khz(Platform::SandyBridge, false) == 120000 && vbt_ssc_frequency_khz(Platform::Valleyview, true) == 100000);
  // Defaults: GMCH alternate, PCH normal; everything supported.
  CHECK(vbt_defaults(Platform::GM45).lvds_ssc_khz == 100000);
  CHECK(vbt_defaults(Platform::Ironlake).lvds_ssc_khz == 120000);
  CHECK(vbt_defaults(Platform::I830).lvds_ssc_khz == 66667);
  const VbtInfo d = vbt_defaults(Platform::IvyBridge);
  CHECK(d.int_tv_support && d.int_crt_support && d.int_lvds_support && d.lvds_use_ssc && d.backlight.present && d.crt_ddc_pin == 2);
  CHECK(!d.from_vbt && d.child_count == 0);

  std::vector<uint8_t> vbt = build_vbt(165, {general_features(true, false, true, true, true, false, false)});
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Ironlake, Pch::IbexPeak), {}, &info) == VbtStatus::Ok);
  CHECK(info.from_vbt && info.bdb_version == 165);
  CHECK(info.lvds_use_ssc && info.lvds_ssc_khz == 120000);
  CHECK(info.display_clock_mode && info.fdi_rx_polarity_inverted && !info.rotate_180);   // rotation from BDB 181
  {
    std::vector<uint8_t> v181 = build_vbt(181, {general_features(true, false, false, false, true, false, false)});
    Vbt r;
    VbtInfo ri;
    CHECK(Vbt::open(view(v181), &r) == VbtStatus::Ok && r.parse(chip_of(Platform::Haswell), {}, &ri) == VbtStatus::Ok);
    CHECK(ri.rotate_180 && !ri.display_clock_mode && !ri.fdi_rx_polarity_inverted);
  }
  CHECK(!info.int_tv_support);
  CHECK(info.int_crt_support);   // the CRT bit is not trusted on Ironlake
  CHECK(v.parse(chip_of(Platform::Haswell, Pch::LynxPointH), {}, &info) == VbtStatus::Ok);
  CHECK(!info.int_crt_support);  // trusted on Haswell from BDB 155
  CHECK(v.parse(chip_of(Platform::Valleyview), {}, &info) == VbtStatus::Ok);
  CHECK(!info.int_crt_support && info.lvds_ssc_khz == 120000);
  CHECK(v.parse(chip_of(Platform::Cherryview), {}, &info) == VbtStatus::Ok);
  CHECK(info.int_crt_support);   // Valleyview only, not Cherryview
  // Before BDB 155 the CRT bit is never trusted; before 181 there is no rotation.
  std::vector<uint8_t> old = build_vbt(150, {general_features(false, true, false, false, true, false, true)});
  CHECK(Vbt::open(view(old), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Haswell, Pch::LynxPointH), {}, &info) == VbtStatus::Ok);
  CHECK(info.int_crt_support && !info.rotate_180 && !info.lvds_use_ssc && info.lvds_ssc_khz == 100000 && info.int_tv_support);
}

static void test_children() {
  Vbt v;
  VbtInfo info;
  std::vector<uint8_t> vbt = full_vbt();
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok);
  CHECK(info.crt_ddc_pin == 3);
  CHECK(info.child_count == 3);   // the empty slot is skipped
  const VbtChild& sdvo = info.children[0];
  CHECK(sdvo.handle == 0x0004 && sdvo.device_type == 0x60D2 && sdvo.dvo_port == vbt::kDevicePortDvob);
  CHECK(sdvo.ddc_pin == 5 && sdvo.target_addr == 0x70 && sdvo.i2c_pin == 3 && sdvo.dvo_wiring == vbt::kDeviceWireDvob);
  CHECK(sdvo.hdmi_level_shift == 6 && sdvo.is_tmds() && sdvo.is_hdmi() && !sdvo.is_dp());
  const VbtChild& dp = info.children[1];
  CHECK(dp.is_dp() && !dp.is_edp() && dp.aux_port() == 2 && dp.dvo_port == vbt::kDvoPortDpc);
  const VbtChild& lvds = info.children[2];
  CHECK(lvds.handle == vbt::kDeviceHandleLfp1 && lvds.dvo_port == vbt::kDvoPortLvds && lvds.aux_port() == kVbtNoValue);
  // SDVO mapping on port B; nothing on C.
  CHECK(info.sdvo[0].valid && info.sdvo[0].target_addr == 0x70 && info.sdvo[0].ddc_pin == 5 && info.sdvo[0].i2c_pin == 3);
  CHECK(!info.sdvo[1].valid);
  // Gen2 has no SDVO mapping.
  CHECK(v.parse(chip_of(Platform::I85x), {}, &info) == VbtStatus::Ok);
  CHECK(!info.sdvo[0].valid && info.child_count == 3);

  // Two SDVO children on port C (the first wins), one with a non-SDVO address, one on a wrong port.
  std::vector<uint8_t> two = build_vbt(140, {general_definitions(9, 33,
      {{0x40, 0x60D2, vbt::kDevicePortDvoc, 4, 0x72, 1, 2, 0, 0},
       {0x20, 0x60D2, vbt::kDevicePortDvoc, 6, 0x70, 1, 3, 0, 0},
       {0x10, 0x60D2, vbt::kDevicePortDvob, 6, 0x74, 1, 3, 0, 0},
       {0x10, 0x60D2, vbt::kDevicePortDvoa, 6, 0x70, 1, 3, 0, 0}})});
  CHECK(Vbt::open(view(two), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::I945GM), {}, &info) == VbtStatus::Ok);
  CHECK(info.sdvo[1].valid && info.sdvo[1].target_addr == 0x72 && info.sdvo[1].ddc_pin == 4 && info.sdvo[1].dvo_wiring == 2);
  CHECK(!info.sdvo[0].valid);
  CHECK(info.crt_ddc_pin == 2);              // pin 9 is not a GMBUS pin: the default stays
  CHECK(info.children[0].hdmi_level_shift == kVbtNoValue);   // BDB 140: no level shifter field

  // Pin 6 does not exist on Lynx Point LP.
  std::vector<uint8_t> pin6 = build_vbt(180, {general_definitions(6, 33, {})});
  CHECK(Vbt::open(view(pin6), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Haswell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok && info.crt_ddc_pin == 2);
  CHECK(v.parse(chip_of(Platform::Haswell, Pch::LynxPointH), {}, &info) == VbtStatus::Ok && info.crt_ddc_pin == 6);

  // A child table with entries of 22 bytes is unusable; one of 38 bytes is read through its first 38 (lane reversal at 0x17).
  std::vector<uint8_t> small = build_vbt(100, {general_definitions(2, 22, {{0x04, 0x60D2, 1, 5, 0x70}})});
  CHECK(Vbt::open(view(small), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::I915GM), {}, &info) == VbtStatus::Ok);
  CHECK(info.child_table_unusable && info.child_count == 0);
  std::vector<uint8_t> big = build_vbt(196, {general_definitions(2, 38, {{0x04, 0x68C6, vbt::kDvoPortDpb, 5, 0, 0, 0, vbt::kDpAuxB, 0, true}})});
  CHECK(Vbt::open(view(big), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok);
  CHECK(info.child_count == 1 && info.children[0].lane_reversal && info.children[0].aux_port() == 1);

  // A DDI port A child claiming TMDS becomes DP-only (not HDMI); on Ivy Bridge it is left as it is.
  std::vector<uint8_t> port_a = build_vbt(180, {general_definitions(2, 33, {{0x08, 0x78D6, vbt::kDvoPortDpa, 0, 0, 0, 0, vbt::kDpAuxA, 0}})});
  CHECK(Vbt::open(view(port_a), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Haswell, Pch::LynxPointH), {}, &info) == VbtStatus::Ok);
  CHECK(info.children[0].is_edp() && !info.children[0].is_tmds() && !info.children[0].is_hdmi() &&
        (info.children[0].device_type & vbt::kDeviceTypeNotHdmiOutput) != 0);
  CHECK(v.parse(chip_of(Platform::IvyBridge, Pch::CougarPoint), {}, &info) == VbtStatus::Ok);
  CHECK(info.children[0].is_tmds());

  // More than 16 children: the rest are dropped and reported.
  std::vector<ChildSpec> many(20, ChildSpec{0x04, 0x60D2, 1, 5});
  std::vector<uint8_t> lots = build_vbt(165, {general_definitions(2, 33, many)});
  CHECK(Vbt::open(view(lots), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::G45), {}, &info) == VbtStatus::Ok);
  CHECK(info.child_count == kVbtMaxChildren && info.children_dropped);
}

static void test_driver_features() {
  Vbt v;
  VbtInfo info;
  struct Case {
    Platform platform;
    uint16_t version;
    uint8_t config;
    bool lvds;
  };
  const Case cases[] = {
      {Platform::Ironlake, 165, vbt::kBdbDriverFeatureIntLvds, true},
      {Platform::Ironlake, 165, vbt::kBdbDriverFeatureIntSdvoLvds, false},   // eDP on Ironlake and later
      {Platform::SandyBridge, 120, vbt::kBdbDriverFeatureNoLvds, false},
      {Platform::GM45, 140, vbt::kBdbDriverFeatureIntSdvoLvds, true},
      {Platform::GM45, 140, vbt::kBdbDriverFeatureNoLvds, false},
      {Platform::I85x, 108, vbt::kBdbDriverFeatureNoLvds, true},              // before BDB 134 the bits are not trusted
      {Platform::I945GM, 134, vbt::kBdbDriverFeatureSdvoLvds, false},
  };
  for (const Case& c : cases) {
    std::vector<uint8_t> vbt = build_vbt(c.version, {driver_features(c.config)});
    CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
    CHECK(v.parse(chip_of(c.platform), {}, &info) == VbtStatus::Ok);
    CHECK(info.int_lvds_support == c.lvds);
  }
}

static void test_panel() {
  Vbt v;
  VbtInfo info;
  std::vector<uint8_t> vbt = full_vbt();
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok);
  CHECK(info.panel.type == 2 && !info.panel.type_from_pnp && info.panel.dither && info.panel.drrs == 2);
  CHECK(info.panel.has_mode);
  const DisplayMode& m = info.panel.fixed_mode;
  CHECK(m.clock_khz == 71000 && m.hdisplay == 1280 && m.hsync_start == 1328 && m.hsync_end == 1360 && m.htotal == 1440);
  CHECK(m.vdisplay == 800 && m.vsync_start == 803 && m.vsync_end == 809 && m.vtotal == 823);
  CHECK(m.hsync_positive && !m.vsync_positive && !m.interlace);
  CHECK(info.panel.width_mm == 261 && info.panel.height_mm == 163);
  CHECK(info.panel.has_lvds_value && info.panel.lvds_value == 0x80300300u);

  // Panel type 0xFF: matched by the EDID PnP ID, exact first, then with week and year ignored.
  std::vector<uint8_t> pnp_vbt = full_vbt(165, 0xFF);
  CHECK(Vbt::open(view(pnp_vbt), &v) == VbtStatus::Ok);
  uint8_t pnp[10] = {0x34 + 2, 0x12, 0x78, 0x56, 0xEA, 0x03, 0, 0, 10, 20};   // panel 2: 0x1236, 0x5678, 1002
  CHECK(v.parse(chip_of(Platform::GM45), ConstByteView(pnp, 10), &info) == VbtStatus::Ok);
  CHECK(info.panel.type == 2 && info.panel.type_from_pnp && info.panel.has_mode);
  pnp[8] = 11;   // another week: the second pass still finds panel 2
  CHECK(v.parse(chip_of(Platform::GM45), ConstByteView(pnp, 10), &info) == VbtStatus::Ok);
  CHECK(info.panel.type == 2 && info.panel.type_from_pnp);
  pnp[4] = 0;    // another serial: no match, panel 0
  CHECK(v.parse(chip_of(Platform::GM45), ConstByteView(pnp, 10), &info) == VbtStatus::Ok);
  CHECK(info.panel.type == 0 && !info.panel.type_from_pnp && !info.panel.has_mode);
  CHECK(v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok);   // no EDID yet: panel 0
  CHECK(info.panel.type == 0 && !info.panel.type_from_pnp);
  CHECK(v.parse(chip_of(Platform::GM45), ConstByteView(pnp, 9), &info) == VbtStatus::Ok && info.panel.type == 0);
}

// A VBT holding only blocks 40, 41 and 42 with a given pointer layout; `mutate` changes block 41 before it is written.
template <class Mutate>
static VbtStatus parse_lfp(uint32_t fp_table, uint32_t hole, Mutate mutate, VbtInfo* info, uint16_t version = 165) {
  const uint32_t data_start = 22 + (3 + 34) + (3 + 148) + 3;
  LfpImage lfp = lfp_tables(data_start, fp_table, hole, 0, 0x300);
  mutate(lfp);
  static std::vector<uint8_t> image;
  image = build_vbt(version, {lfp_options(0, false, 0), lfp.ptrs, lfp.data});
  Vbt v;
  if (Vbt::open(view(image), &v) != VbtStatus::Ok) return VbtStatus::BadBdb;
  return v.parse(chip_of(Platform::GM45), {}, info);
}

static void test_lfp_pointers() {
  VbtInfo info;
  auto none = [](LfpImage&) {};
  CHECK(parse_lfp(46, 0, none, &info) == VbtStatus::Ok && info.panel.has_mode && info.panel.lvds_value == 0x300);
  CHECK(parse_lfp(32, 0, none, &info) == VbtStatus::Ok && info.panel.has_mode);
  CHECK(parse_lfp(38, 6, none, &info) == VbtStatus::Ok && info.panel.has_mode);   // the usual 6-byte hole
  // fp_timing below 32 bytes, a DTD size other than 18, a PnP size other than 10, a name size other than 0/13, 2 entries.
  CHECK(parse_lfp(30, 0, none, &info) == VbtStatus::Ok && !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(5, 17); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(8, 11); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(0x93, 12); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(0x93, 0); }, &info) == VbtStatus::Ok && info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(0, 2); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // A stride that is neither the sum nor the sum + 6 (an unlisted hole of 4 bytes).
  CHECK(parse_lfp(42, 4, none, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // A panel out of step, a panel with another table size.
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put16(1 + 9 * 7 + 3, 1 + l.ptrs.data[1 + 9 * 7 + 3]); }, &info) == VbtStatus::Ok &&
        !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put8(1 + 9 * 9 + 2, 45); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // A pointer before block 42 (BDB-relative offset smaller than the data start).
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.ptrs.put16(1 + 9 * 3 + 6, 4); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // Panel 0 not at the start of block 42 (everything shifted by 2).
  CHECK(parse_lfp(46, 0, [](LfpImage& l) {
          for (uint32_t i = 0; i < 16; ++i)
            for (uint32_t t = 0; t < 3; ++t) {
              const size_t at = 1 + 9 * i + 3 * t;
              l.ptrs.put16(at, (l.ptrs.data[at] | l.ptrs.data[at + 1] << 8) + 2);
            }
          l.data.grow(l.data.data.size() + 2);
        }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // A missing terminator in one panel.
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.data.put16(5 * (46 + 28) + 44, 0x1234); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  // Tables past the end of block 42.
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.data.data.resize(16 * (46 + 28) - 1); }, &info) == VbtStatus::Ok && !info.panel.has_mode);
  CHECK(parse_lfp(46, 0, [](LfpImage& l) { l.data.data.resize(16 * (46 + 28) + 10); }, &info) == VbtStatus::Ok && !info.panel.has_mode);

  // No block 41: generated from BDB 155 (38 + 18 + 10 per panel), not before.
  auto generated = [](uint16_t version, VbtInfo* out) {
    VbtBlock data{42, {}};
    data.grow(16 * 66);
    data.put16(0, 1280);
    data.put16(2, 800);
    data.put32(8, 0x4444);
    put_dtd(data, 38);
    static std::vector<uint8_t> image;
    image = build_vbt(version, {lfp_options(0, false, 0), data});
    Vbt v;
    if (Vbt::open(view(image), &v) != VbtStatus::Ok) return VbtStatus::BadBdb;
    return v.parse(chip_of(Platform::GM45), {}, out);
  };
  CHECK(generated(155, &info) == VbtStatus::Ok && info.panel.has_mode && info.panel.fixed_mode.hdisplay == 1280 && info.panel.lvds_value == 0x4444);
  CHECK(generated(154, &info) == VbtStatus::Ok && !info.panel.has_mode);
}

static void test_dtd_and_generic() {
  // Clamping: a sync pulse running past the total ends at the total; the high bits of the sync width.
  VbtBlock b{0, {}};
  b.grow(18);
  put_dtd(b, 0, 7100, 1280, 0x100);
  uint16_t w = 0, h = 0;
  Optional<DisplayMode> mode = vbt_decode_dtd(ConstByteView(b.data.data(), 18), &w, &h);
  CHECK(mode.has_value() && mode.value().hsync_end == 1440 && mode.value().htotal == 1440);
  CHECK(!vbt_decode_dtd(ConstByteView(b.data.data(), 1), nullptr, nullptr).has_value());   // truncated: clock only, no size
  VbtBlock zero{0, {}};
  zero.grow(18);
  put_dtd(zero, 0, 0);
  CHECK(!vbt_decode_dtd(ConstByteView(zero.data.data(), 18), nullptr, nullptr).has_value());

  // Block 58 (BDB 229+) replaces the block 42 mode: entry size 28, panel 1.
  VbtBlock g{58, {}};
  g.put16(0, 28);
  const size_t e = 2 + 28;
  g.grow(2 + 28 * 2);
  g.put32(e + 0x00, 148500);
  g.put16(e + 0x04, 1920);
  g.put16(e + 0x06, 280);
  g.put16(e + 0x08, 88);
  g.put16(e + 0x0A, 44);
  g.put16(e + 0x0C, 1080);
  g.put16(e + 0x0E, 45);
  g.put16(e + 0x10, 4);
  g.put16(e + 0x12, 5);
  g.put16(e + 0x14, 344);
  g.put16(e + 0x16, 194);
  g.put8(e + 0x18, 0xC0);
  std::vector<uint8_t> image = build_vbt(229, {lfp_options(1, false, 0), g});
  Vbt v;
  VbtInfo info;
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok);
  const DisplayMode& m = info.panel.fixed_mode;
  CHECK(info.panel.has_mode && m.clock_khz == 148500 && m.hdisplay == 1920 && m.hsync_start == 2008 && m.hsync_end == 2052 && m.htotal == 2200);
  CHECK(m.vdisplay == 1080 && m.vsync_start == 1084 && m.vsync_end == 1089 && m.vtotal == 1125 && m.hsync_positive && m.vsync_positive);
  CHECK(info.panel.width_mm == 344 && info.panel.height_mm == 194);
  // The panel type must be below the entry count; before BDB 229 the block is not read.
  std::vector<uint8_t> few = build_vbt(229, {lfp_options(2, false, 0), g});
  CHECK(Vbt::open(view(few), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok && !info.panel.has_mode);
  std::vector<uint8_t> older = build_vbt(228, {lfp_options(1, false, 0), g});
  CHECK(Vbt::open(view(older), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok && !info.panel.has_mode);
}

// The SDVO LVDS panel (blocks 22 and 23): block 22's panel type picks one of block 23's four DTDs; a type past them, a block 23 cut
// short before the chosen DTD, a missing block 22 or an empty DTD give no mode.
static void test_sdvo_panel() {
  VbtBlock options{22, {}};
  options.grow(22);
  options.put8(2, 2);
  VbtBlock dtds{23, {}};
  dtds.grow(72);
  for (uint32_t i = 0; i < 4; ++i) put_dtd(dtds, 18 * i, 7100 + 100 * i, 1024 + 128 * i);
  const Chip chip = chip_of(Platform::I945GM, Pch::None);
  Vbt v;
  VbtInfo info;
  std::vector<uint8_t> image = build_vbt(160, {options, dtds});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok);
  CHECK(info.sdvo_panel.panel_type == 2 && info.sdvo_panel.has_mode);
  CHECK(info.sdvo_panel.fixed_mode.hdisplay == 1280 && info.sdvo_panel.fixed_mode.clock_khz == 73000 &&
        info.sdvo_panel.fixed_mode.vdisplay == 800);
  // Panel type 3: the last DTD.
  options.put8(2, 3);
  image = build_vbt(160, {options, dtds});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok);
  CHECK(info.sdvo_panel.has_mode && info.sdvo_panel.fixed_mode.hdisplay == 1408);
  // A type past the four DTDs.
  options.put8(2, 4);
  image = build_vbt(160, {options, dtds});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok);
  CHECK(info.sdvo_panel.panel_type == 4 && !info.sdvo_panel.has_mode);
  // Block 23 cut in the middle of the chosen DTD.
  options.put8(2, 2);
  VbtBlock short_dtds = dtds;
  short_dtds.data.resize(18 * 2 + 10);
  image = build_vbt(160, {options, short_dtds});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok && !info.sdvo_panel.has_mode);
  // Without block 22, and with an empty DTD.
  image = build_vbt(160, {dtds});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok && !info.sdvo_panel.has_mode);
  VbtBlock blank{23, {}};
  blank.grow(72);
  image = build_vbt(160, {options, blank});
  CHECK(Vbt::open(view(image), &v) == VbtStatus::Ok && v.parse(chip, {}, &info) == VbtStatus::Ok && !info.sdvo_panel.has_mode);
  // Every single-bit flip of the two blocks parses without a fault (the DTD may change, never past the block).
  image = build_vbt(160, {options, dtds});
  const size_t start = image.size() - (3 + 72) - (3 + 22);
  for (size_t at = start; at < image.size(); ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = image;
      flipped[at] = static_cast<uint8_t>(flipped[at] ^ (1u << bit));
      Vbt fv;
      VbtInfo fi;
      if (Vbt::open(view(flipped), &fv) == VbtStatus::Ok) (void)fv.parse(chip, {}, &fi);
    }
  }
}

static void test_backlight_and_edp() {
  Vbt v;
  VbtInfo info;
  std::vector<uint8_t> vbt = full_vbt();
  CHECK(Vbt::open(view(vbt), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok);
  CHECK(info.backlight.present && info.backlight.active_low && info.backlight.pwm_hz == 210 && info.backlight.min_level == 15);
  CHECK(info.backlight.controller == 0 && info.backlight.control_type == 0);   // BDB 165: no control method
  const VbtEdp& edp = info.edp;
  CHECK(edp.present && edp.pps.power_up == 2100 && edp.pps.backlight_on == 500 && edp.pps.backlight_off == 600 &&
        edp.pps.power_down == 5000 && edp.pps.power_cycle == 5100);
  CHECK(edp.bpp == 24 && edp.link_rate_khz == 270000 && edp.lanes == 4 && edp.preemphasis == 2 && edp.vswing == 1);
  CHECK(!edp.low_vswing);           // BDB 165 has no table selection
  CHECK(edp.msa_timing_delay == 3);
  // BDB 191: control method; 173: the vswing selection.
  std::vector<uint8_t> newer = full_vbt(191);
  CHECK(Vbt::open(view(newer), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell, Pch::LynxPointLp), {}, &info) == VbtStatus::Ok);
  CHECK(info.backlight.controller == 1 && info.backlight.control_type == 2 && info.edp.low_vswing);

  // Entry size other than 6: the defaults stay (present, no frequency); a type other than PWM: not present.
  std::vector<uint8_t> size5 = build_vbt(165, {lfp_options(0, false, 0), backlight_block(5, 0, 2, true, 300, 4, 0)});
  CHECK(Vbt::open(view(size5), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Ironlake), {}, &info) == VbtStatus::Ok);
  CHECK(info.backlight.present && info.backlight.pwm_hz == 0 && !info.backlight.active_low);
  std::vector<uint8_t> none = build_vbt(165, {lfp_options(0, false, 0), backlight_block(6, 0, 0, true, 300, 4, 0)});
  CHECK(Vbt::open(view(none), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Ironlake), {}, &info) == VbtStatus::Ok && !info.backlight.present && info.backlight.pwm_hz == 0);
  // BDB 234+: 16-bit minimum, scaled by 255 when the level is above 255 (234-235) or the precision is 16 bits (236+).
  VbtBlock bl = backlight_block(6, 0, 2, false, 200, 99, 0);
  bl.put16(0x81, 0x1000);   // brightness_level[0]
  bl.put16(0xC1, 2550);     // brightness_min_level[0]
  std::vector<uint8_t> v234 = build_vbt(234, {lfp_options(0, false, 0), bl});
  CHECK(Vbt::open(view(v234), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell), {}, &info) == VbtStatus::Ok && info.backlight.min_level == 10);
  bl.put8(0x101, 8);        // 236+: precision 8 bits, the minimum unscaled (and clamped to 255)
  std::vector<uint8_t> v236 = build_vbt(236, {lfp_options(0, false, 0), bl});
  CHECK(Vbt::open(view(v236), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell), {}, &info) == VbtStatus::Ok && info.backlight.min_level == 255);
  // eDP BDB 224+: the training rate in 20 kHz units; lane code 2 is not a lane count; a short block reads zeros.
  VbtBlock e = edp_block(0);
  e.grow(0x2EC + 32);
  e.put16(0x2EC, 8100);
  e.put16(0xA4, 0 | (2 << 4));
  std::vector<uint8_t> v224 = build_vbt(224, {lfp_options(0, false, 0), e});
  CHECK(Vbt::open(view(v224), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::Broadwell), {}, &info) == VbtStatus::Ok);
  CHECK(info.edp.link_rate_khz == 162000 && info.edp.lanes == 0);
  VbtBlock short_edp{27, {}};
  short_edp.put16(0, 1234);
  std::vector<uint8_t> vs = build_vbt(165, {lfp_options(0, false, 0), short_edp});
  CHECK(Vbt::open(view(vs), &v) == VbtStatus::Ok);
  CHECK(v.parse(chip_of(Platform::SandyBridge), {}, &info) == VbtStatus::Ok);
  CHECK(info.edp.present && info.edp.pps.power_up == 1234 && info.edp.pps.power_cycle == 0 && info.edp.bpp == 18 && info.edp.lanes == 1);
}

static void test_truncation_and_flips() {
  const std::vector<uint8_t> vbt = full_vbt(191);
  uint32_t ok = 0;
  for (size_t length = 0; length <= vbt.size(); ++length) {
    std::vector<uint8_t> cut(vbt.begin(), vbt.begin() + static_cast<long>(length));   // an exact-size copy: ASan sees any overread
    // The header still says the full size: up to the full length this must fail validation.
    Vbt v;
    const VbtStatus status = Vbt::open(view(cut), &v);
    CHECK((status == VbtStatus::Ok) == (length == vbt.size()));
    // The same prefix with vbt_size and bdb_size adjusted: blocks are cut, the parse must not read outside.
    if (length >= 48 + 22) {
      cut[0x18] = static_cast<uint8_t>(length);
      cut[0x19] = static_cast<uint8_t>(length >> 8);
      cut[48 + 0x14] = static_cast<uint8_t>(length - 48);
      cut[48 + 0x15] = static_cast<uint8_t>((length - 48) >> 8);
      CHECK(Vbt::open(view(cut), &v) == VbtStatus::Ok);
      VbtInfo info;
      if (v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok) ++ok;
    }
  }
  CHECK(ok > 0);
  srand(1234);
  uint32_t parsed = 0;
  for (int round = 0; round < 3000; ++round) {
    std::vector<uint8_t> flipped = vbt;
    const int flips = 1 + rand() % 4;
    for (int f = 0; f < flips; ++f) {
      const size_t at = static_cast<size_t>(rand()) % flipped.size();
      flipped[at] ^= static_cast<uint8_t>(1u << (rand() % 8));
    }
    Vbt v;
    if (Vbt::open(view(flipped), &v) != VbtStatus::Ok) continue;
    VbtInfo info;
    uint8_t pnp[10] = {0x36, 0x12, 0x78, 0x56, 0xEA, 0x03, 0, 0, 10, 20};
    if (v.parse(chip_of(Platform::GM45), ConstByteView(pnp, 10), &info) == VbtStatus::Ok) {
      ++parsed;
      CHECK(info.child_count <= kVbtMaxChildren && info.panel.type < kVbtPanels);
    }
  }
  CHECK(parsed > 100);
}

// ---- OpRegion --------------------------------------------------------------------------------------------------------------------

static void make_opregion(FakeMemorySpace& m, uint32_t version, uint32_t mboxes) {
  const char* signature = "IntelGraphicsMem";
  for (int i = 0; i < 16; ++i) m.put8(i, static_cast<uint8_t>(signature[i]));
  m.put32(0x10, 8);
  m.put32(0x14, version);
  m.put32(0x58, mboxes);
}

class TestBacklight final : public IAsleBacklight {
 public:
  bool set_backlight_fraction(uint32_t level) override {
    last = static_cast<int>(level);
    ++calls;
    return works;
  }
  bool native_backlight() const override { return native; }
  int last = -1, calls = 0;
  bool works = true, native = false;
};

static void test_opregion() {
  HostAllocator heap;
  // ASLS from 0:2.0.
  FakePci pci;
  pci.add(0, 2, 0, 0x8086, 0x2A42, 0x03, 0x00);
  pci.set_config(0, 2, 0, kAslsOffset, 0x7F6E0018);
  CHECK(opregion_address(pci, PciAddress{0, 2, 0}) == 0x7F6E0018);

  FakeMemorySpace region(kOpRegionSize);
  OpRegion op(region);
  OpRegionHeader header;
  CHECK(op.read_header(&header) == OpRegionStatus::BadSignature);
  FakeMemorySpace tiny(0x1000);
  CHECK(OpRegion(tiny).read_header(&header) == OpRegionStatus::NoOpRegion);

  // Version 2.0 (major in byte 3), mailboxes 1, 3 and 5; ASLE rvda/rvds at 0x3BA/0x3C2 (unaligned).
  make_opregion(region, 0x02000000, 0x15);
  region.put64(0x300 + 0xBA, 0x12345000);
  region.put32(0x300 + 0xC2, 0x2400);
  region.put32(0x60, 1u << 13);
  CHECK(op.read_header(&header) == OpRegionStatus::Ok);
  CHECK(header.major == 2 && header.minor == 0 && header.mboxes == 0x15 && header.rvda == 0x12345000 && header.rvds == 0x2400);
  CHECK(!header.headless);   // the headless bit counts from 2.3
  Optional<VbtLocation> raw = raw_vbt(header, 0x7F6E0000);
  CHECK(raw.has_value() && !raw.value().in_opregion && raw.value().physical == 0x12345000 && raw.value().bytes == 0x2400);
  const VbtLocation mb4 = mailbox4_vbt(header);
  CHECK(mb4.in_opregion && mb4.offset == 0x400 && mb4.bytes == 0x1800);   // mailbox 5 present: up to 0x1C00
  OpRegionHeader no_ext = header;
  no_ext.mboxes = 0x5;
  CHECK(mailbox4_vbt(no_ext).bytes == 0x1C00);
  // 2.1+: an offset from the OpRegion, at least 8 KiB.
  OpRegionHeader v21 = header;
  v21.minor = 1;
  v21.rvda = 0x2000;
  raw = raw_vbt(v21, 0x7F6E0000);
  CHECK(raw.has_value() && raw.value().physical == 0x7F6E2000);
  v21.rvda = 0x1000;
  CHECK(!raw_vbt(v21, 0x7F6E0000).has_value());
  v21.rvda = 0x2000;
  CHECK(!raw_vbt(v21, UINT64_MAX - 0x1000).has_value());   // would wrap
  OpRegionHeader old = header;
  old.major = 1;
  CHECK(!raw_vbt(old, 0).has_value());
  OpRegionHeader no_asle = header;
  no_asle.mboxes = 0x1;
  CHECK(!raw_vbt(no_asle, 0).has_value());
  OpRegionHeader zero = header;
  zero.rvds = 0;
  CHECK(!raw_vbt(zero, 0).has_value());
  // 2.3 headless.
  make_opregion(region, 0x02030000, 0x15);
  CHECK(op.read_header(&header) == OpRegionStatus::Ok && header.headless && header.minor == 3);

  // Copy from mailbox 4 and trim to vbt_size; a corrupt VBT; a range outside the window.
  const std::vector<uint8_t> image = full_vbt();
  for (size_t i = 0; i < image.size(); ++i) region.put8(0x400 + i, image[i]);
  ByteBuffer copy(heap);
  const VbtLocation loc = mailbox4_vbt(header);
  CHECK(OpRegion::copy_vbt(region, loc.offset, loc.bytes, &copy) == OpRegionStatus::Ok);
  CHECK(copy.size() == image.size());
  Vbt v;
  VbtInfo info;
  CHECK(Vbt::open(copy.view(), &v) == VbtStatus::Ok && v.parse(chip_of(Platform::GM45), {}, &info) == VbtStatus::Ok && info.child_count == 3);
  CHECK(OpRegion::copy_vbt(region, 0x401, 0x1000, &copy) == OpRegionStatus::BadVbt && copy.size() == 0);   // unaligned, no "$VBT"
  CHECK(OpRegion::copy_vbt(region, 0x1C00, 0x800, &copy) == OpRegionStatus::BadVbtLocation);
  CHECK(OpRegion::copy_vbt(region, UINT64_MAX - 4, 0x10, &copy) == OpRegionStatus::BadVbtLocation);
  // An unaligned RVDA-style copy from another space.
  FakeMemorySpace rvda(0x3000);
  for (size_t i = 0; i < image.size(); ++i) rvda.put8(0x3 + i, image[i]);
  CHECK(OpRegion::copy_vbt(rvda, 3, 0x2000, &copy) == OpRegionStatus::Ok && copy.size() == image.size());

  // Mailbox 1: chpd, didl/cadl with per-type indices and the terminator, csts, drdy.
  const AcpiOutputType outputs[] = {AcpiOutputType::Vga, AcpiOutputType::InternalDigital, AcpiOutputType::ExternalDigital,
                                    AcpiOutputType::ExternalDigital, AcpiOutputType::Tv};
  region.put32(0x100 + 0x04, 7);
  CHECK(op.driver_ready(header, ArrayView<const AcpiOutputType>(outputs, 5)));
  CHECK(region.get32(0x100 + 0xA8) == 1 && region.get32(0x100 + 0x04) == 0 && region.get32(0x100) == 1);
  const uint32_t expect[] = {0x100, 0x400, 0x300, 0x301, 0x200, 0};
  for (int i = 0; i < 6; ++i) {
    CHECK(region.get32(0x100 + 0x20 + 4 * i) == expect[i]);
    CHECK(region.get32(0x100 + 0x60 + 4 * i) == expect[i]);
  }
  // 12 outputs: 8 in didl, 4 in did2 and its terminator; cadl holds the first 8 without a terminator.
  std::vector<AcpiOutputType> many(12, AcpiOutputType::ExternalDigital);
  region.put32(0x100 + 0x80, 0xDEAD);   // nadl, just after cadl, stays
  CHECK(op.driver_ready(header, ArrayView<const AcpiOutputType>(many.data(), many.size())));
  CHECK(region.get32(0x100 + 0x20 + 4 * 7) == 0x307 && region.get32(0x100 + 0xC4) == 0x308 && region.get32(0x100 + 0xC4 + 12) == 0x30B);
  CHECK(region.get32(0x100 + 0xC4 + 16) == 0 && region.get32(0x100 + 0x80) == 0xDEAD);
  // 20 outputs: 15 written, none terminated; the index is 4 bits.
  std::vector<AcpiOutputType> lots(20, AcpiOutputType::Other);
  region.put32(0x100 + 0xE0, 0xBEEF);   // cpd2, after did2
  CHECK(op.driver_ready(header, ArrayView<const AcpiOutputType>(lots.data(), lots.size())));
  CHECK(region.get32(0x100 + 0xC4 + 24) == 0x00E && region.get32(0x100 + 0xE0) == 0xBEEF);
  OpRegionHeader no_acpi = header;
  no_acpi.mboxes = 0x4;
  CHECK(!op.driver_ready(no_acpi, ArrayView<const AcpiOutputType>(outputs, 5)));

  // ASLE: ready, then backlight requests.
  CHECK(op.asle_ready(header));
  CHECK(region.get32(0x300) == 1 && region.get32(0x308) == 2);
  TestBacklight bl;
  region.put32(0x304, 0);
  CHECK(op.handle_asle(header, bl) == 0 && bl.calls == 0 && region.get32(0x304) == 0);   // no request
  region.put32(0x304, 0x2);
  region.put32(0x310, 0x80000000u | 128);
  CHECK(op.handle_asle(header, bl) == 0 && bl.last == 128);
  CHECK(region.get32(0x318) == (0x80000000u | 51) && region.get32(0x304) == 0);   // ceil(128 * 100 / 255) = 51
  region.put32(0x304, 0x2);
  region.put32(0x310, 255 | 0x80000000u);
  CHECK(op.handle_asle(header, bl) == 0 && region.get32(0x318) == (0x80000000u | 100));
  region.put32(0x304, 0x2);
  region.put32(0x310, 100);   // not valid
  CHECK(op.handle_asle(header, bl) == (1u << 12) && region.get32(0x304) == (1u << 12));
  region.put32(0x304, 0x2);
  region.put32(0x310, 0x80000000u | 256);   // above 255
  CHECK(op.handle_asle(header, bl) == (1u << 12));
  bl.works = false;
  region.put32(0x304, 0x2 | 0x1 | 0x100);
  region.put32(0x310, 0x80000000u | 10);
  CHECK(op.handle_asle(header, bl) == (1u << 12));   // the others accepted
  bl.works = true;
  bl.native = true;
  const int calls = bl.calls;
  region.put32(0x304, 0x2);
  CHECK(op.handle_asle(header, bl) == 0 && bl.calls == calls);   // native: ignored, accepted
  region.put32(0x304, 0x1FC);
  CHECK(op.handle_asle(header, bl) == 0);
  CHECK(op.asle_ready(no_acpi));   // mailbox 3 without mailbox 1
  OpRegionHeader none = header;
  none.mboxes = 0;
  CHECK(!op.asle_ready(none) && op.handle_asle(none, bl) == 0);
  op.driver_suspend(header);
  CHECK(region.get32(0x100) == 0 && region.get32(0x300) == 0);
}

int main() {
  test_fields();
  test_headers();
  test_block_walk();
  test_general_features();
  test_children();
  test_driver_features();
  test_panel();
  test_lfp_pointers();
  test_dtd_and_generic();
  test_backlight_and_edp();
  test_sdvo_panel();
  test_truncation_and_flips();
  test_opregion();
  if (g_failed) {
    printf("IntelDisplayLegacyVbtTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyVbtTest: all passed\n");
  return 0;
}
