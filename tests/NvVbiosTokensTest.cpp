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

// NvVbiosTokens: the small BIT tokens, the init table (BIT 'I' and BMP +75) and the embedded EDID search
// (docs/Hardware/Nvidia/VideoBios.md section 6), with every truncation and bit flip of the tokens' data.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VbiosBuilder token_rom() {
  VbiosBuilder b(0x1000);
  b.image(0, 8, kImageTypePcAt, true);
  b.bit(0x100, {{'i', 0, 15, 0x200},
                {'A', 0, 3, 0x220},
                {'C', 2, 4, 0x230},
                {'D', 0, 4, 0x240},
                {'L', 0, 2, 0x250},
                {'T', 0, 3, 0x260},   // not exactly 2 bytes: ignored
                {'U', 1, 5, 0x270},
                {'d', 1, 2, 0x280},
                {'p', 2, 4, 0x290},
                {'x', 1, 8, 0x2a0},
                {'I', 1, 0x22, 0x300}});
  b.bytes(0x200, {0x01, 0x02, 0x03, 0x70, 0x00, 0x10});
  b.u16(0x200 + 13, 0x0a00);
  b.u16(0x220, 0x0a10);
  b.u8(0x222, 1);
  b.u32(0x230, 0x12345);
  b.u16(0x242, 0x0b00);
  b.u16(0x250, 0x0b10);
  b.u16(0x260, 0x0b20);
  b.u16(0x270, 0x0c00);
  b.u8(0x272, 0x42);
  b.u16(0x273, 0x0c10);
  b.u16(0x280, 0x0d00);
  b.u32(0x290, 0x10000);
  b.bytes(0x2a0, {0x30, 0x02, 0x35, 0x07});
  b.u16(0x2a4, 0x0e00);
  b.u16(0x2a6, 0x0e10);
  for (uint32_t i = 0; i < 0x11; ++i) b.u16(0x300 + 2 * i, static_cast<uint16_t>(0x800 + i));
  return b;
}

void test_tokens() {
  VbiosBuilder b = token_rom();
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  NvVbiosBit bit;
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok);
  NvVbiosVersion v;
  CHECK(read_version(rom, &bit, nullptr, &v) && v.major == 0x70);
  NvVbiosTokenInfo t;
  read_token_info(bit, v, &t);
  CHECK(t.feature.present && t.feature.value == 0x10 && t.mobile);
  CHECK(t.dac_load_table_i.present && t.dac_load_table_i.value == 0x0a00);
  CHECK(t.dac_load_table_a.present && t.dac_load_table_a.value == 0x0a10 && t.dac_sleep);
  CHECK(t.pll_limits_table.present && t.pll_limits_table.value == 0x12345);
  CHECK(t.fp_mode_table.present && t.fp_mode_table.value == 0x0b00 && t.lvds_table.value == 0x0b10 && !t.tmds_table.present);
  CHECK(t.display_table.value == 0x0c00 && t.sli_table.present && t.sli_table.value == 0x0c10 && t.display_flags_raw.value == 0x42);
  CHECK(t.display_flags.no_display && t.display_flags.dp_detect_by_dpcd && !t.display_flags.fpga && !t.display_flags.white_overscan);
  CHECK(t.dp_table.present && t.dp_table.value == 0x0d00 && t.falcon_table.present && t.falcon_table.value == 0x10000);
  CHECK(t.has_mxm_token && t.mxm.version_major() == 3 && t.mxm.version_minor() == 0 && t.mxm.form_factor == 2);
  CHECK(t.mxm.required && !t.mxm.validation_failed && t.mxm.dcb_modification == 1 && t.mxm.package == 3);
  CHECK(t.mxm.dp_drive_scale.value == 7 && t.mxm.sor_map.value == 0x0e00 && t.mxm.ddc_map.value == 0x0e10);

  // 'A' only from VBIOS major 0x60; 'C' version 1 at +8; short tokens leave fields absent.
  v.major = 0x5f;
  read_token_info(bit, v, &t);
  CHECK(!t.dac_load_table_a.present && !t.dac_sleep);
  b.bit(0x100, {{'i', 0, 5, 0x200}, {'C', 1, 10, 0x230}, {'U', 1, 2, 0x270}, {'x', 1, 5, 0x2a0}, {'p', 2, 3, 0x290}, {'D', 0, 5, 0x240}});
  b.u16(0x238, 0x0f00);
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok);
  read_token_info(bit, v, &t);
  CHECK(!t.feature.present && !t.mobile && !t.dac_load_table_i.present);
  CHECK(t.pll_limits_table.present && t.pll_limits_table.value == 0x0f00);
  CHECK(t.display_table.present && !t.display_flags_raw.present && !t.sli_table.present);
  CHECK(t.has_mxm_token && t.mxm.dp_drive_scale.present && !t.mxm.sor_map.present && !t.mxm.ddc_map.present);
  CHECK(!t.falcon_table.present && !t.fp_mode_table.present);
}

void test_init_table() {
  VbiosBuilder b = token_rom();
  NvVbiosRom rom;
  NvVbiosBit bit;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok);
  NvVbiosInitTable it;
  CHECK(read_init_table(rom, &bit, nullptr, &it) && it.source == NvVbiosInitTable::Source::BitI && it.has_pmu_images);
  CHECK(it.script_table.value == 0x800 && it.xlat_table.value == 0x808 && it.devinit_image.value == 0x80a && it.boot_scripts_size.value == 0x80d);
  CHECK(it.non_gc6_boot_scripts_size.present && it.non_gc6_boot_scripts_size.value == 0x810);
  // A 16-byte 'I': the private boot script is the last field; no PMU images.
  b.bit(0x100, {{'I', 1, 0x10, 0x300}});
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok);
  CHECK(read_init_table(rom, &bit, nullptr, &it) && it.private_boot_script.present && !it.xlat_table.present && !it.has_pmu_images);
  b.bit(0x100, {{'I', 1, 0x0e, 0x300}});
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok);
  CHECK(read_init_table(rom, &bit, nullptr, &it) && it.function_table.present && !it.private_boot_script.present);
  // 'I' version 2 is not an init table; nor is anything without BIT or BMP 5.10.
  b.bit(0x100, {{'I', 2, 0x22, 0x300}});
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bit.open(rom) == NvVbiosBitStatus::Ok && !read_init_table(rom, &bit, nullptr, &it));
  CHECK(!read_init_table(rom, nullptr, nullptr, &it));
  // BMP 5.10 and later: the 14 bytes at BMP +75.
  VbiosBuilder m(0x1000);
  m.image(0, 8, kImageTypePcAt, true);
  m.bmp(0x200, 5, 0x10);
  for (uint32_t i = 0; i < 8; ++i) m.u16(0x200 + 75 + 2 * i, static_cast<uint16_t>(0x900 + i));
  m.bmp(0x200, 5, 0x10);   // refresh the checksum
  NvVbiosRom romm;
  NvVbiosBmp bmp;
  CHECK(romm.open(m.view()) == NvVbiosRomStatus::Ok && bmp.open(romm) == NvVbiosBmpStatus::Ok);
  CHECK(read_init_table(romm, nullptr, &bmp, &it) && it.source == NvVbiosInitTable::Source::Bmp && it.length == 14);
  CHECK(it.script_table.value == 0x900 && it.function_table.present && it.function_table.value == 0x906 && !it.private_boot_script.present);
  m.bmp(0x200, 5, 0x06);
  CHECK(romm.open(m.view()) == NvVbiosRomStatus::Ok && bmp.open(romm) == NvVbiosBmpStatus::Ok && !read_init_table(romm, nullptr, &bmp, &it));
}

void test_edid() {
  VbiosBuilder b(0x1000);
  b.image(0, 8, kImageTypePcAt, true);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  // A header whose block does not sum to 0 is passed over.
  for (uint32_t i = 0; i < 8; ++i) b.u8(0x300 + i, header[i]);
  b.u8(0x300 + 20, 1);
  for (uint32_t i = 0; i < 8; ++i) b.u8(0x500 + i, header[i]);
  b.u8(0x500 + 9, 0x22);
  b.u8(0x500 + 127, static_cast<uint8_t>(0x100 - ((0xff * 6 + 0x22) & 0xff)));
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  uint32_t at = 0;
  CHECK(find_embedded_edid(rom, &at) && at == 0x500);
  // Near the end, a header without room for its block.
  VbiosBuilder e(0x1000);
  e.image(0, 8, kImageTypePcAt, true);
  for (uint32_t i = 0; i < 8; ++i) e.u8(0xfc0 + i, header[i]);
  CHECK(rom.open(e.view()) == NvVbiosRomStatus::Ok && !find_embedded_edid(rom, &at));
}

void parse_all(ConstByteView bytes) {
  NvVbiosRom rom;
  if (rom.open(bytes) != NvVbiosRomStatus::Ok) return;
  NvVbiosBit bit;
  NvVbiosBmp bmp;
  const bool has_bit = bit.open(rom) == NvVbiosBitStatus::Ok;
  const bool has_bmp = bmp.open(rom) == NvVbiosBmpStatus::Ok;
  NvVbiosVersion v;
  if (!read_version(rom, has_bit ? &bit : nullptr, has_bmp ? &bmp : nullptr, &v)) v = NvVbiosVersion();
  NvVbiosTokenInfo t;
  if (has_bit) read_token_info(bit, v, &t);
  NvVbiosInitTable it;
  (void)read_init_table(rom, has_bit ? &bit : nullptr, has_bmp ? &bmp : nullptr, &it);
  uint32_t at = 0;
  (void)find_embedded_edid(rom, &at);
}

void test_truncation_and_flips() {
  VbiosBuilder b = token_rom();
  const std::vector<uint8_t> good = b.rom;
  for (size_t length = 0x100; length <= 0x340; ++length) parse_all(ConstByteView(good.data(), length));
  std::vector<uint8_t> copy = good;
  for (size_t at = 0x100; at < 0x330; ++at) {
    for (int bitno = 0; bitno < 8; ++bitno) {
      copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
      parse_all(ConstByteView(copy.data(), copy.size()));
      copy[at] = good[at];
    }
  }
}

}  // namespace

int main() {
  test_tokens();
  test_init_table();
  test_edid();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosTokensTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosTokensTest: all passed\n");
  return 0;
}
