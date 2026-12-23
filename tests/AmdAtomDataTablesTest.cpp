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

// Host test of the data-table readers (docs/Hardware/AMD/AtomBios.md 9.1-9.4, 12.11 PLL limits, 15.1): FirmwareInfo 1.1-2.2 and 3.1-3.5 with
// every revision-specific field, the 12.11 defaults, the atomfirmware reference clocks, the firmware VRAM blocks, memory width/type from each
// source (the VRAM_Info module walk with its module id rules), ECC per umc_info revision, the UMA carve-out options; every declared-size
// prefix of each table (a short table reads the missing fields as absent, never past itself) and every single-bit flip of whole images.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A table body (the bytes after the 4-byte common header) written by structure offset, as the document's tables give them.
struct Body {
  std::vector<uint8_t> bytes;
  explicit Body(uint32_t structure_size) : bytes(structure_size - 4, 0) {}
  void u8(uint32_t offset, uint8_t v) { bytes.at(offset - 4) = v; }
  void u16(uint32_t offset, uint16_t v) { u8(offset, lo(v)); u8(offset + 1, hi(v)); }
  void u32(uint32_t offset, uint32_t v) { u16(offset, v & 0xFFFF); u16(offset + 2, v >> 16); }
  void text(uint32_t offset, const char* s) { for (uint32_t i = 0; s[i]; ++i) u8(offset + i, static_cast<uint8_t>(s[i])); }
};

struct Opened {
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
};

// An image with the given data tables (index, body, frev, crev). `atomfirmware` sets ROM header 2.1.
struct Table {
  uint8_t index;
  std::vector<uint8_t> body;
  uint8_t frev, crev;
};
bool open_image(const std::vector<Table>& tables, bool atomfirmware, Opened& out) {
  ImageBuilder b;
  if (atomfirmware) b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  for (const Table& t : tables) (void)b.data(t.index, t.body, t.frev, t.crev);
  out.bytes = b.build();
  return out.image.open(ConstByteView(out.bytes.data(), out.bytes.size())) == AtomError::None;
}

// Offset of data table `index` inside an image built by ImageBuilder.
uint32_t table_offset(const std::vector<uint8_t>& bytes, uint8_t index) {
  const uint32_t at = ImageBuilder::kMasterData + 4 + 2 * index;
  return bytes[at] | (bytes[at + 1] << 8);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

Body legacy_firmware_body(uint32_t size) {
  Body b(size);
  b.u32(0x04, 0x01020304);   // revision
  b.u32(0x08, 50000);        // default engine clock
  b.u32(0x0C, 80000);        // default memory clock
  b.u32(0x18, 110000);       // max engine PLL out
  b.u32(0x1C, 120000);       // max memory PLL out
  b.u32(0x20, 130000);       // max pixel PLL out
  b.u32(0x24, 70000);        // ASIC max engine (1.x)
  b.u32(0x28, 90000);        // ASIC max memory (1.x) / default display clock (2.x)
  b.u8(0x2C, 95);            // ASIC max temperature (1.x)
  b.u8(0x2D, 7);             // min backlight (1.2+)
  b.u16(0x2E, 1150);         // boot VDDC (1.4+)
  b.u16(0x30, 30);           // LCD min pixel PLL out, MHz (1.4+)
  b.u16(0x32, 900);          // LCD max
  b.u32(0x38, 50000);        // min pixel PLL out (1.2+)
  b.u16(0x3C, 1000);         // engine PLL in min
  b.u16(0x3E, 3000);         // engine PLL in max
  b.u16(0x40, 0);            // engine PLL out min: default
  b.u16(0x42, 1100);         // memory PLL in min
  b.u16(0x44, 3100);         // memory PLL in max
  b.u16(0x46, 40000);        // memory PLL out min
  b.u16(0x48, 0);            // max pixel clock: default
  b.u16(0x4A, 2000);         // pixel PLL in min
  b.u16(0x4C, 4000);         // pixel PLL in max
  b.u16(0x50, 0x1234);       // capability
  b.u16(0x52, 2700);         // reference / core reference
  b.u16(0x54, 2600);         // PM RTS location (1.x) / memory reference (2.x)
  b.u16(0x56, 0x5555);       // stream size + design id (1.x) / DP ext clock (2.x)
  b.u8(0x58, 3);             // memory module id
  return b;
}

void test_legacy_firmware_info() {
  struct Rev { uint8_t frev, crev; uint32_t size; };
  for (Rev rev : {Rev{1, 1, 89}, Rev{1, 2, 89}, Rev{1, 3, 89}, Rev{1, 4, 89}, Rev{2, 1, 92}}) {
    Opened o;
    CHECK(open_image({{data::kFirmwareInfo, legacy_firmware_body(rev.size).bytes, rev.frev, rev.crev}}, false, o));
    AtomFirmwareInfo info;
    CHECK(read_firmware_info(o.image, &info) == AtomError::None);
    CHECK(!info.atomfirmware && !info.truncated && info.frev == rev.frev && info.crev == rev.crev);
    CHECK(info.firmware_revision == 0x01020304 && info.boot_values_present);
    CHECK(info.boot_sclk_10khz == 50000 && info.boot_mclk_10khz == 80000 && info.capability == 0x1234 && info.memory_module_id == 3);
    const bool v12 = rev.frev == 2 || rev.crev >= 2, v14 = rev.frev == 2 || rev.crev >= 4;
    CHECK(info.boot_vddc_mv == (v14 ? 1150 : 0));
    CHECK(info.legacy.min_allowed_backlight == (v12 ? 7 : 0));
    CHECK(info.legacy.asic_max_engine_clock == (rev.frev == 1 ? 70000u : 0u));
    CHECK(info.legacy.asic_max_temperature == (rev.frev == 1 ? 95 : 0));
    CHECK(info.legacy.design_id == (rev.frev == 1 ? 0x55 : 0));
    CHECK(info.legacy.memory_reference_clock == (rev.frev == 2 ? 2600 : 0));
    CHECK(info.legacy.dp_external_clock == (rev.frev == 2 ? 0x5555 : 0));

    AtomLegacyClocks c;
    CHECK(legacy_clocks(info, &c) == AtomError::None);
    CHECK(c.pixel.reference == 2700 && c.pixel.max_output == 130000 && c.pixel.min_input == 2000 && c.pixel.max_input == 4000);
    CHECK(c.pixel.min_output == (v12 ? 50000u : kDefaultMinPllOutput));
    CHECK(c.pixel.lcd_min_output == (v14 ? 3000u : c.pixel.min_output));
    CHECK(c.pixel.lcd_max_output == (v14 ? 90000u : 130000u));
    CHECK(c.pixel.min_post_div == 2 && c.pixel.max_post_div == 0x7F && c.pixel.max_ref_div == 0x3FF && c.pixel.max_feedback_div == 0xFFF &&
          c.pixel.max_frac_feedback_div == 9);
    CHECK(c.engine.reference == 2700 && c.engine.min_output == kDefaultMinPllOutput && c.engine.max_output == 110000 && c.engine.min_input == 1000 &&
          c.engine.max_input == 3000 && c.engine.min_post_div == 1 && c.engine.max_post_div == 1 && c.engine.max_ref_div == 0xFF &&
          c.engine.max_feedback_div == 0xFF);
    CHECK(c.memory.reference == (rev.frev == 2 ? 2600u : 2700u) && c.memory.min_output == 40000 && c.memory.max_output == 120000);
    CHECK(c.max_pixel_clock == kDefaultMaxPixelClock);
    if (rev.frev == 2) {
      CHECK(c.default_display_clock_raw == 90000 && c.default_display_clock == 90000 && c.dp_external_clock == 0x5555);
    } else {
      CHECK(c.default_display_clock == 0 && c.dp_external_clock == 0);
    }
  }
  // 2.1's display clock adjustments.
  for (auto [raw, want] : {std::pair<uint32_t, uint32_t>{0, 60000}, {53899, 60000}, {53900, 62500}, {60000, 62500}, {60001, 60001}}) {
    Body b = legacy_firmware_body(92);
    b.u32(0x28, raw);
    Opened o;
    CHECK(open_image({{data::kFirmwareInfo, b.bytes, 2, 1}}, false, o));
    AtomFirmwareInfo info;
    AtomLegacyClocks c;
    CHECK(read_firmware_info(o.image, &info) == AtomError::None && legacy_clocks(info, &c) == AtomError::None);
    CHECK(c.default_display_clock == want && c.default_display_clock_raw == raw);
  }
  // 2.2: engine/memory PLL limits are gone; the 2.2 voltages and outputs are read.
  {
    Body b(108);
    b.u32(0x08, 30000);
    b.u32(0x10, 111);   // SPLL output
    b.u32(0x14, 222);   // GPUPLL output
    b.u32(0x18, 0xDEAD); b.u16(0x3C, 0x0B0A);   // reserved / remote display config: must not become PLL limits
    b.u16(0x2E, 900);
    b.u16(0x4E, 950);   // VDDCI
    b.u16(0x52, 10000);
    b.u16(0x54, 10100);
    b.u8(0x59, 4);      // cooling
    b.u8(0x5A, 0x31);   // branding
    b.u16(0x5C, 1500);  // MVDDC
    b.u16(0x5E, 800);   // VDDGFX
    Opened o;
    CHECK(open_image({{data::kFirmwareInfo, b.bytes, 2, 2}}, false, o));
    AtomFirmwareInfo info;
    CHECK(read_firmware_info(o.image, &info) == AtomError::None);
    CHECK(info.boot_vddc_mv == 900 && info.boot_vddci_mv == 950 && info.boot_mvddc_mv == 1500 && info.boot_vddgfx_mv == 800);
    CHECK(info.cooling_solution_id == 4 && info.legacy.product_branding == 0x31 && info.legacy.remote_display_config == 0x0A);
    CHECK(info.legacy.spll_output == 111 && info.legacy.gpupll_output == 222);
    CHECK(info.legacy.max_engine_pll_output == 0 && info.legacy.min_engine_pll_input == 0);
    AtomLegacyClocks c;
    CHECK(legacy_clocks(info, &c) == AtomError::None);
    CHECK(c.engine.reference == 10000 && c.memory.reference == 10100 && c.engine.min_output == kDefaultMinPllOutput);
  }
  // Revisions that do not exist.
  for (auto [frev, crev] : {std::pair<uint8_t, uint8_t>{1, 0}, {1, 5}, {2, 3}, {3, 0}, {3, 6}, {4, 1}}) {
    Opened o;
    CHECK(open_image({{data::kFirmwareInfo, Body(120).bytes, frev, crev}}, false, o));
    AtomFirmwareInfo info;
    CHECK(read_firmware_info(o.image, &info) == AtomError::BadRevision);
  }
  {
    Opened o;
    CHECK(open_image({}, false, o));
    AtomFirmwareInfo info;
    CHECK(read_firmware_info(o.image, &info) == AtomError::TableMissing);
    AmdAtomImage closed;
    CHECK(read_firmware_info(closed, &info) == AtomError::NotOpen);
  }
}

Body atomfirmware_body(uint8_t crev) {
  const uint32_t size = crev <= 3 ? 72 : crev == 4 ? 108 : 172;
  Body b(size);
  b.u32(0x04, 0x00110022);
  b.u32(0x08, 120000);       // boot sclk (3.1-3.4)
  b.u32(0x0C, 87500);        // boot mclk
  b.u32(0x10, 0x0201);       // capability: posted + SRAM ECC
  b.u32(0x14, 4096);         // main parser entry (3.1-3.4) / fw protect region KB (3.5)
  b.u32(0x18, 0x3400);       // scratch base
  b.u16(0x1C, 900); b.u16(0x1E, 850); b.u16(0x20, 1350); b.u16(0x22, 750);
  b.u8(0x24, 2); b.u8(0x25, 1); b.u8(0x26, 6);
  b.u32(0x28, 0x8); b.u32(0x2C, 0x40000000);
  if (crev >= 2) {
    b.u8(0x30, 0x11); b.u8(0x31, 0x22); b.u8(0x32, 0x33); b.u8(0x33, 0xA8);
    b.u16(0x34, 1250); b.u16(0x36, 2500);
    b.u32(0x38, 0x77);
  }
  if (crev >= 3) b.u32(0x3C, 0x5150);
  if (crev >= 4) {
    b.u32(0x40, 0x1111);
    b.u16(0x44, 700); b.u16(0x46, 710); b.u16(0x48, 720); b.u16(0x4A, 730);
    b.u32(0x4C, 5000); b.u32(0x50, 7500);
    b.u32(0x54, 512);
    b.u32(0x58, 0x2000); b.u32(0x5C, 0xFF); b.u32(0x60, 100);
  }
  if (crev == 5) {
    b.u32(0x64, 0x1000000);
    b.u16(0x68, 0x0F0F);
    b.u16(0x6A, 64);
  }
  return b;
}

void test_atomfirmware_info() {
  for (uint8_t crev = 1; crev <= 5; ++crev) {
    Opened o;
    CHECK(open_image({{data::kFirmwareInfo, atomfirmware_body(crev).bytes, 3, crev}}, true, o));
    AtomFirmwareInfo info;
    CHECK(read_firmware_info(o.image, &info) == AtomError::None);
    CHECK(info.atomfirmware && !info.truncated);
    CHECK(info.firmware_revision == 0x00110022 && info.capability == 0x0201 && info.sram_ecc() && info.scratch_base == 0x3400);
    CHECK(info.memory_module_id == 2 && info.cooling_solution_id == 1 && info.mc_base_address == 0x0000000840000000ull);
    CHECK(info.boot_values_present == (crev <= 4));
    CHECK(info.boot_sclk_10khz == (crev <= 4 ? 120000u : 0u) && info.boot_vddgfx_mv == (crev <= 4 ? 750 : 0));
    CHECK(info.board_i2c_feature_slave_addr == (crev >= 2 ? 0x33 : 0));
    CHECK(info.boot_mvpp_mv == (crev >= 2 && crev <= 4 ? 2500 : 0) && info.zfb_start_16mb == (crev >= 2 && crev <= 4 ? 0x77u : 0u));
    CHECK(info.pptable_id == (crev >= 3 ? 0x5150u : 0u));
    CHECK(info.ras_eeprom_i2c_address == (crev >= 4 ? 0xA8 : 0) && info.has_ras_eeprom() == (crev >= 4));
    CHECK(info.fw_reserved_kb == (crev >= 4 ? 512u : 0u) && info.usb_power_limit_mw == (crev >= 4 ? 7500u : 0u));
    CHECK(info.hw_boot_vddci_mv == (crev == 4 ? 730 : 0) && info.pspbl_init_done_timeout == (crev == 4 ? 100u : 0u) &&
          info.mvdd_ratio == (crev == 4 ? 0x1111u : 0u));
    CHECK(info.fw_protect_region_kb == (crev == 5 ? 4096u : 0u) && info.spi_rom_size == (crev == 5 ? 0x1000000u : 0u) &&
          info.hw_blt_mode == (crev == 5 ? 6 : 0) && info.display_phy_tuning_size == (crev == 5 ? 64 : 0));
    AtomLegacyClocks c;
    CHECK(legacy_clocks(info, &c) == AtomError::BadRevision);
    AtomFirmwareVram vram;
    CHECK(read_firmware_vram(o.image, &vram) == AtomError::None);
    CHECK(vram.top_reserved_bytes == (crev >= 4 ? 512u * 1024 : 0u) && !vram.vbios_block_present);
  }
  // Every declared size shorter than the structure: no error, the fields beyond it read as 0, the truncated flag set.
  const Body full = atomfirmware_body(4);
  uint32_t truncated_reads = 0;
  for (uint32_t keep = 0; keep < full.bytes.size(); ++keep) {
    Opened o;
    std::vector<uint8_t> body(full.bytes.begin(), full.bytes.begin() + keep);
    body.resize(full.bytes.size() + 16, 0xEE);   // bytes after the table: must never be read as fields
    ImageBuilder b;
    b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
    const uint32_t at = b.data(data::kFirmwareInfo, body, 3, 4);
    put16(b.bytes(), at, 4 + keep);
    o.bytes = b.build();
    CHECK(o.image.open(ConstByteView(o.bytes.data(), o.bytes.size())) == AtomError::None);
    AtomFirmwareInfo info;
    const AtomError e = read_firmware_info(o.image, &info);
    if (e != AtomError::None) continue;   // too short to be a table at all
    ++truncated_reads;
    CHECK(info.truncated);
    CHECK(info.fw_reserved_kb == (keep >= 0x58 - 4 ? 512u : 0u));
    CHECK(info.scratch_base == (keep >= 0x1C - 4 ? 0x3400u : 0u));
    CHECK(info.pspbl_init_done_timeout == (keep >= 0x64 - 4 ? 100u : 0u));
  }
  CHECK(truncated_reads >= full.bytes.size() - 4);   // every size from the bare header up is a readable table
}

void test_reference_clocks_and_vram() {
  Body smu(fw::atom_smu_info_v3_1::kSize);
  smu.u32(0x10, 10000);
  Body umc(fw::atom_umc_info_v3_3::kSize);
  umc.u32(0x1C, 2500);
  Body gfx(fw::atom_gfx_info_v2_2::kSize);
  gfx.u32(0x28, 100000);
  {
    Opened o;
    CHECK(open_image({{data::ksmu_info, smu.bytes, 3, 1}, {data::kumc_info, umc.bytes, 3, 3}, {data::kgfx_info, gfx.bytes, 2, 2}}, true, o));
    uint32_t v = 0;
    CHECK(core_reference_clock(o.image, &v) == AtomError::None && v == 10000);
    CHECK(memory_reference_clock(o.image, &v) == AtomError::None && v == 2500);
    CHECK(gpu_timer_reference_clock(o.image, &v) == AtomError::None && v == 100000);
  }
  {
    Opened o;
    CHECK(open_image({{data::ksmu_info, smu.bytes, 4, 0}, {data::kgfx_info, gfx.bytes, 3, 0}}, true, o));
    uint32_t v = 0;
    CHECK(core_reference_clock(o.image, &v) == AtomError::None && v == 10000);
    CHECK(gpu_timer_reference_clock(o.image, &v) == AtomError::None && v == 100000);
    CHECK(memory_reference_clock(o.image, &v) == AtomError::TableMissing);
  }
  {
    Opened o;
    CHECK(open_image({{data::ksmu_info, smu.bytes, 2, 1}, {data::kgfx_info, gfx.bytes, 2, 1}, {data::kumc_info, std::vector<uint8_t>(8), 3, 1}}, true, o));
    uint32_t v = 0;
    CHECK(core_reference_clock(o.image, &v) == AtomError::BadRevision);
    CHECK(gpu_timer_reference_clock(o.image, &v) == AtomError::BadRevision);
    CHECK(memory_reference_clock(o.image, &v) == AtomError::TableMalformed);   // 12 bytes: no room for 0x1C
  }
  // 9.1 legacy and 2.1 VBIOS blocks.
  {
    Body usage(legacy::ATOM_VRAM_USAGE_BY_FIRMWARE::kSize);
    usage.u32(4, (1u << 30) | 0x3F000);   // flags 1, at 0x3F000 KB
    usage.u16(8, 256);
    Opened o;
    CHECK(open_image({{data::kVRAM_UsageByFirmware, usage.bytes, 1, 1}}, false, o));
    AtomFirmwareVram vram;
    CHECK(read_firmware_vram(o.image, &vram) == AtomError::None);
    CHECK(vram.vbios_block_present && vram.vbios_block_flags == 1 && vram.vbios_block_offset == (0x3F000ull << 10) && vram.vbios_block_bytes == 256u * 1024);
    CHECK(vram.top_reserved_bytes == 0);
  }
  {
    Body usage(fw::vram_usagebyfirmware_v2_1::kSize);
    usage.u32(4, 0x100000);
    usage.u16(8, 64);
    usage.u16(0xA, 20);
    Body info = atomfirmware_body(5);
    info.u32(0x54, 1024);
    Opened o;
    CHECK(open_image({{data::kVRAM_UsageByFirmware, usage.bytes, 2, 1}, {data::kFirmwareInfo, info.bytes, 3, 5}}, true, o));
    AtomFirmwareVram vram;
    CHECK(read_firmware_vram(o.image, &vram) == AtomError::None);
    CHECK(vram.vbios_block_present && vram.vbios_block_offset == (0x100000ull << 10) && vram.vbios_block_bytes == 64u * 1024);
    CHECK(vram.top_reserved_bytes == 1024u * 1024);
  }
  {
    Body usage(fw::vram_usagebyfirmware_v2_2::kSize);
    Opened o;
    CHECK(open_image({{data::kVRAM_UsageByFirmware, usage.bytes, 2, 2}}, true, o));
    AtomFirmwareVram vram;
    CHECK(read_firmware_vram(o.image, &vram) == AtomError::None && !vram.vbios_block_present);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

std::vector<uint8_t> module_bytes(uint32_t size, uint32_t size_at, uint32_t type_at, uint8_t type, uint8_t channels, uint8_t log2_width,
                                  uint32_t vendor_at, uint8_t vendor) {
  std::vector<uint8_t> m(size, 0);
  m[size_at] = lo(size);
  m[size_at + 1] = hi(size);
  m[type_at] = type;
  m[type_at + 1] = channels;
  m[type_at + 2] = log2_width;
  m[vendor_at] = vendor;
  return m;
}

void test_memory_info() {
  // Legacy APU.
  {
    Body b(legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_8::kSize);
    b.u8(0x5A, 24);
    b.u8(0x5B, 2);
    Opened o;
    CHECK(open_image({{data::kIntegratedSystemInfo, b.bytes, 1, 8}}, false, o));
    AtomMemoryInfo m;
    CHECK(memory_from_legacy_integrated_info(o.image, &m) == AtomError::None);
    CHECK(m.width_bits == 128 && m.type == 24 && m.codes == AtomMemoryCodes::Dmi17 && memory_kind(m) == AtomMemoryKind::Ddr3);
    CHECK(memory_from_integrated_info(o.image, &m) == AtomError::BadRevision);
  }
  // atomfirmware APU: 1.11 (0x2A) and 2.x (0x1A); 0 channels means 1; LPDDR5 channels are 32 bits.
  struct Igp { uint8_t frev, crev; uint32_t at; uint8_t type, channels; uint32_t width; AtomMemoryKind kind; };
  for (Igp g : {Igp{1, 11, 0x2A, 26, 2, 128, AtomMemoryKind::Ddr4}, Igp{1, 12, 0x2A, 30, 0, 64, AtomMemoryKind::Lpddr4},
                Igp{2, 1, 0x1A, 35, 4, 128, AtomMemoryKind::Lpddr5}, Igp{2, 2, 0x1A, 34, 2, 128, AtomMemoryKind::Ddr5},
                Igp{2, 3, 0x1A, 36, 8, 512, AtomMemoryKind::Unknown}}) {
    Body b(1024);
    b.u8(g.at, g.type);
    b.u8(g.at + 1, g.channels);
    Opened o;
    CHECK(open_image({{data::kintegratedsysteminfo, b.bytes, g.frev, g.crev}}, true, o));
    AtomMemoryInfo m;
    CHECK(memory_from_integrated_info(o.image, &m) == AtomError::None);
    CHECK(m.width_bits == g.width && m.type == g.type && memory_kind(m) == g.kind);
  }
  // umc_info 4.0.
  {
    Body b(fw::atom_umc_info_v4_0::kSize);
    b.u8(0x1A, 0x70);
    b.u8(0x40, 8);
    b.u8(0x41, 4);   // 16-bit channels
    Opened o;
    CHECK(open_image({{data::kumc_info, b.bytes, 4, 0}}, true, o));
    AtomMemoryInfo m;
    CHECK(memory_from_umc_info(o.image, 0x00030009, &m) == AtomError::None);
    CHECK(m.width_bits == 128 && m.vendor == 9 && memory_kind(m) == AtomMemoryKind::Gddr6);
    b.u8(0x41, 40);
    CHECK(open_image({{data::kumc_info, b.bytes, 4, 0}}, true, o));
    CHECK(memory_from_umc_info(o.image, 0, &m) == AtomError::TableMalformed);
    CHECK(open_image({{data::kumc_info, b.bytes, 3, 3}}, true, o));
    CHECK(memory_from_umc_info(o.image, 0, &m) == AtomError::BadRevision);
  }
  // vram_info 2.x: three modules of each layout; the module id from S4 bits 23:16 selects one, walking by vram_module_size.
  struct Layout { uint8_t crev; uint32_t module_size, size_at, type_at, vendor_at; };
  for (Layout l : {Layout{3, 52, 0x14, 0x17, 0x1C}, Layout{6, 52, 0x14, 0x17, 0x1C}, Layout{4, 60, 0x14, 0x17, 0x1C}, Layout{5, 84, 0xA, 0xD, 0x1A}}) {
    std::vector<uint8_t> body(0x18 - 4, 0);
    body[0x14 - 4] = 3;   // vram_module_num
    const uint8_t types[3] = {0x50, 0x70, 0x60};
    for (uint8_t i = 0; i < 3; ++i) {
      // Module 1 is 8 bytes longer than its layout: the walk must use vram_module_size, not the layout size.
      const uint32_t size = l.module_size + (i == 1 ? 8 : 0);
      const std::vector<uint8_t> m = module_bytes(size, l.size_at, l.type_at, types[i], static_cast<uint8_t>(2 + i), 5, l.vendor_at,
                                                  static_cast<uint8_t>(0xA0 | i));
      body.insert(body.end(), m.begin(), m.end());
    }
    Opened o;
    CHECK(open_image({{data::kvram_info, body, 2, l.crev}}, true, o));
    for (uint32_t id : {0u, 1u, 2u}) {
      AtomMemoryInfo m;
      CHECK(memory_from_vram_info(o.image, (id << 16) | 0x7, &m) == AtomError::None);
      CHECK(m.module_index == id && m.type == types[id] && m.channels == 2 + id && m.width_bits == (2 + id) * 32u && m.vendor == id);
    }
    AtomMemoryInfo m;
    CHECK(memory_from_vram_info(o.image, 4u << 16, &m) == AtomError::None && m.module_index == 0);   // greater than the count: module 0
    CHECK(memory_from_vram_info(o.image, 3u << 16, &m) == AtomError::TableMalformed);                // equal: one past the last, outside
  }
  // vram_info 3.0.
  {
    Body b(fw::atom_vram_info_header_v3_0::kSize);
    b.u8(0x18, 0x61);
    b.u8(0x19, 16);
    b.u8(0x1A, 7);       // channel_width: not used by 3.0 (width = channel_num x 16)
    b.u8(0x40 + 3, 0x26);
    Opened o;
    CHECK(open_image({{data::kvram_info, b.bytes, 3, 0}}, true, o));
    AtomMemoryInfo m;
    CHECK(memory_from_vram_info(o.image, 0, &m) == AtomError::None);
    CHECK(m.width_bits == 256 && m.vendor == 6 && memory_kind(m) == AtomMemoryKind::Hbm2e);
    CHECK(open_image({{data::kvram_info, b.bytes, 2, 2}}, true, o));
    CHECK(memory_from_vram_info(o.image, 0, &m) == AtomError::BadRevision);
  }
  // HBM3/HBM3E/HBM2/GDDR5 codes and an unknown one.
  AtomMemoryInfo k;
  k.codes = AtomMemoryCodes::Dgpu;
  for (auto [code, kind] : {std::pair<uint8_t, AtomMemoryKind>{0x50, AtomMemoryKind::Gddr5}, {0x60, AtomMemoryKind::Hbm2}, {0x80, AtomMemoryKind::Hbm3},
                            {0x81, AtomMemoryKind::Hbm3e}, {0x55, AtomMemoryKind::Unknown}}) {
    k.type = code;
    CHECK(memory_kind(k) == kind);
  }
  k.codes = AtomMemoryCodes::Dmi17;
  for (auto [code, kind] : {std::pair<uint8_t, AtomMemoryKind>{19, AtomMemoryKind::Ddr2}, {28, AtomMemoryKind::Ddr2}, {29, AtomMemoryKind::Ddr3}}) {
    k.type = code;
    CHECK(memory_kind(k) == kind);
  }
}

void test_ecc_and_uma() {
  struct Case { uint8_t frev, crev; uint8_t config; uint32_t config1; bool capable, default_on; };
  for (Case c : {Case{3, 1, 0x2, 0, true, true}, Case{3, 2, 0x0, 0x10000, false, false}, Case{3, 3, 0x0, 0x10000, true, false},
                 Case{3, 3, 0x2, 0, true, true}, Case{4, 0, 0x2, 0, false, true}, Case{4, 0, 0x0, 0x10000, true, false}}) {
    Body b(fw::atom_umc_info_v4_0::kSize);
    b.u8(0x1B, c.config);
    b.u32(0x34, c.config1);
    Opened o;
    CHECK(open_image({{data::kumc_info, b.bytes, c.frev, c.crev}}, true, o));
    AtomEccInfo ecc;
    CHECK(ecc_from_umc_info(o.image, &ecc) == AtomError::None);
    CHECK(ecc.capable == c.capable && ecc.default_on == c.default_on);
  }
  {
    Opened o;
    CHECK(open_image({{data::kumc_info, Body(fw::atom_umc_info_v4_0::kSize).bytes, 3, 4}}, true, o));
    AtomEccInfo ecc;
    CHECK(ecc_from_umc_info(o.image, &ecc) == AtomError::BadRevision);
  }

  Body b(fw::atom_integrated_system_info_v2_3::kSize);
  b.u8(0x10C, 1);
  b.u8(0x10D, 3);
  b.u8(0x10E, 1);
  b.u8(0x10F, 2);
  b.u8(0x110, 0);
  b.u8(0x111, 1);
  const char* names[3] = {"Minimum", "Medium", "A name that fills all 29 byte"};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t at = 0x112 + i * 32;
    b.text(at, names[i]);
    b.u8(at + 0x1D, static_cast<uint8_t>(i * 4));
    b.u8(at + 0x1E, static_cast<uint8_t>(30 - i));
    b.u8(at + 0x1F, static_cast<uint8_t>(i));
  }
  Opened o;
  CHECK(open_image({{data::kintegratedsysteminfo, b.bytes, 2, 3}}, true, o));
  AtomUmaOptions u;
  CHECK(read_uma_options(o.image, &u) == AtomError::None);
  CHECK(u.version == 1 && u.count == 3 && u.default_type == 1 && u.default_index == 2 && u.current_type == 0 && u.current_index == 1);
  CHECK(u.options[0].bytes == (512ull << 20) && u.options[1].bytes == (4ull << 30) && u.options[2].bytes == (8ull << 30));
  CHECK(strcmp(u.options[0].name, "Minimum") == 0 && strcmp(u.options[2].name, "A name that fills all 29 byte") == 0);
  CHECK(u.options[1].remaining_gb == 29 && u.options[2].flags == 2);
  b.u8(0x10D, 21);
  CHECK(open_image({{data::kintegratedsysteminfo, b.bytes, 2, 3}}, true, o));
  CHECK(read_uma_options(o.image, &u) == AtomError::BadArgument);
  CHECK(open_image({{data::kintegratedsysteminfo, b.bytes, 2, 2}}, true, o));
  CHECK(read_uma_options(o.image, &u) == AtomError::BadRevision);
  // An option list longer than the declared size.
  b.u8(0x10D, 20);
  ImageBuilder short_builder;
  const uint32_t at = short_builder.data(data::kintegratedsysteminfo, b.bytes, 2, 3);
  put16(short_builder.bytes(), at, 0x112 + 5 * 32);
  o.bytes = short_builder.build();
  CHECK(o.image.open(ConstByteView(o.bytes.data(), o.bytes.size())) == AtomError::None);
  CHECK(read_uma_options(o.image, &u) == AtomError::TableMalformed);
}

// Every reader over every single-bit flip of an image holding all the tables: no crash, no read outside (ASan), and results stay in range.
void test_bit_flips() {
  std::vector<uint8_t> vram(0x18 - 4, 0);
  vram[0x14 - 4] = 2;
  for (int i = 0; i < 2; ++i) {
    const std::vector<uint8_t> m = module_bytes(52, 0x14, 0x17, 0x70, 4, 5, 0x1C, 1);
    vram.insert(vram.end(), m.begin(), m.end());
  }
  Body umc(fw::atom_umc_info_v4_0::kSize);
  umc.u8(0x40, 4);
  umc.u8(0x41, 4);
  Body igp(fw::atom_integrated_system_info_v2_3::kSize);
  igp.u8(0x10D, 2);
  Body smu(fw::atom_smu_info_v3_1::kSize);
  Body usage(fw::vram_usagebyfirmware_v2_1::kSize);
  Opened base;
  CHECK(open_image({{data::kFirmwareInfo, atomfirmware_body(4).bytes, 3, 4}, {data::kvram_info, vram, 2, 3}, {data::kumc_info, umc.bytes, 4, 0},
                    {data::kintegratedsysteminfo, igp.bytes, 2, 3}, {data::ksmu_info, smu.bytes, 3, 1}, {data::kVRAM_UsageByFirmware, usage.bytes, 2, 1}},
                   true, base));
  const uint32_t from = table_offset(base.bytes, data::kFirmwareInfo) - 0x100;   // the master data table and every table after it
  uint32_t opened = 0;
  for (uint64_t bit = uint64_t{from} * 8; bit < base.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = base.bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage image;
    if (image.open(ConstByteView(flipped.data(), flipped.size())) != AtomError::None) continue;
    ++opened;
    AtomFirmwareInfo info;
    AtomLegacyClocks clocks;
    if (read_firmware_info(image, &info) == AtomError::None) (void)legacy_clocks(info, &clocks);
    AtomFirmwareVram fv;
    (void)read_firmware_vram(image, &fv);
    AtomMemoryInfo m;
    if (memory_from_vram_info(image, 1u << 16, &m) == AtomError::None) CHECK(m.module_index <= 2);
    (void)memory_from_umc_info(image, 0, &m);
    (void)memory_from_integrated_info(image, &m);
    AtomEccInfo ecc;
    (void)ecc_from_umc_info(image, &ecc);
    AtomUmaOptions uma;
    if (read_uma_options(image, &uma) == AtomError::None) CHECK(uma.count <= kMaxUmaOptions);
    uint32_t v = 0;
    (void)core_reference_clock(image, &v);
    (void)memory_reference_clock(image, &v);
  }
  CHECK(opened > 1000);
}

}  // namespace

int main() {
  test_legacy_firmware_info();
  test_atomfirmware_info();
  test_reference_clocks_and_vram();
  test_memory_info();
  test_ecc_and_uma();
  test_bit_flips();
  if (g_failed) {
    printf("AmdAtomDataTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomDataTablesTest: all passed\n");
  return 0;
}
