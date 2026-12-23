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

// Host test of the graphics block configuration (docs/Hardware/AMD/SouthernSeaIslands.md section 7.6, tile modes of 9.8 and the TileModes
// companion). Tile words are checked against encodings worked out here by hand from the field table of 9.8; the render-backend and
// shader-array discovery runs against a register model whose banked registers answer per GRBM_GFX_INDEX selection; the whole configuration
// is checked for the values and order of 7.6 on a GFX6 and a GFX7 chip.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// MC_ARB_RAMCFG with NOOFCOLS (bits 7:6) = n: rows of 1, 2, 4, 4 KiB.
constexpr uint32_t ramcfg(uint32_t columns) { return columns << 6; }

void test_tile_tables() {
  // Cape Verde index 0 (companion 1.1): 2D_TILED_THIN1 (4 << 2), DEPTH (2), P4_8x16 (4 << 6), 64B, bank width 1, height 4 (2 << 16),
  // aspect 4 (2 << 18), 16 banks (3 << 20).
  const tables::TileModeTable& verde = tile_mode_table(Chip::CapeVerde);
  CHECK_EQ(verde.modes[0], 0x10 | 2 | 0x100 | 0x20000 | 0x80000 | 0x300000);
  // Index 8: LINEAR_ALIGNED only. Index 31: not listed, 0.
  CHECK_EQ(verde.modes[8], 1u << 2);
  CHECK_EQ(verde.modes[31], 0);
  CHECK(!verde.has_macro);
  // ROW entries of 1.1: 3, 17, 19, 20.
  CHECK_EQ(verde.row_split, (1u << 3) | (1u << 17) | (1u << 19) | (1u << 20));
  for (uint32_t i = 0; i < 32; ++i) {
    if ((verde.row_split >> i) & 1) CHECK_EQ((verde.modes[i] >> 11) & 7, 0);
  }
  // Row size 1, 2, 4 KiB = TILE_SPLIT 4, 5, 6 in the ROW entries; the others untouched.
  const uint32_t expected_split[4] = {4, 5, 6, 6};
  for (uint32_t c = 0; c < 4; ++c) {
    const TileModes t = resolve_tile_modes(verde, ramcfg(c));
    CHECK_EQ((t.modes[3] >> 11) & 7, expected_split[c]);
    CHECK_EQ(t.modes[3] & ~(7u << 11), verde.modes[3]);
    CHECK_EQ(t.modes[2], verde.modes[2]);
    CHECK_EQ(row_tile_split_code(ramcfg(c)), expected_split[c]);
  }
  // Bonaire (2.1): index 0 = 2D_TILED_THIN1, MICRO_TILE_MODE_NEW DEPTH (2 << 22), P4_16x16 (5 << 6), 64B. Macro 0: width 1, height 4
  // (2 << 2), aspect 4 (2 << 4), 16 banks (3 << 6).
  const tables::TileModeTable& bonaire = tile_mode_table(Chip::Bonaire);
  CHECK_EQ(bonaire.modes[0], 0x10 | (2u << 22) | (5u << 6));
  CHECK(bonaire.has_macro);
  CHECK_EQ(bonaire.macro[0], (2u << 2) | (2u << 4) | (3u << 6));
  CHECK_EQ(bonaire.macro[7], 0);   // not listed in 2.1
  // Index 7 of 2.1 has only a ROW split: the word is 0 and the bit is set.
  CHECK_EQ(bonaire.modes[7], 0);
  CHECK((bonaire.row_split >> 7) & 1);
  // The shared tables.
  CHECK(&tile_mode_table(Chip::Tahiti) == &tile_mode_table(Chip::Pitcairn));
  CHECK(&tile_mode_table(Chip::Kaveri) == &tile_mode_table(Chip::Kabini));
  CHECK(&tile_mode_table(Chip::Kaveri) == &tile_mode_table(Chip::Mullins));
  CHECK(&tile_mode_table(Chip::Hawaii) != &tile_mode_table(Chip::Bonaire));
  // GFX6 tables never use the GFX7-only fields, GFX7 tables never the GFX6-only ones.
  for (const Chip chip : {Chip::Tahiti, Chip::CapeVerde, Chip::Oland, Chip::Hainan}) {
    for (const uint32_t w : tile_mode_table(chip).modes) CHECK_EQ(w & 0x07C00000u, 0);
  }
  for (const Chip chip : {Chip::Bonaire, Chip::Hawaii, Chip::Kaveri}) {
    for (const uint32_t w : tile_mode_table(chip).modes) CHECK_EQ(w & 0x003FC003u, 0);
  }
  // The radeon 4-pipe table with fewer RBs shares its macro table with the 4-RB one (companion 3.3 / 3.4).
  CHECK(tables::kRadeonGfx7Pipes4Rb4.has_macro);
  CHECK(memcmp(tables::kRadeonGfx7Pipes4Rb4.macro, tables::kRadeonGfx7Pipes4.macro, sizeof(tables::kRadeonGfx7Pipes4.macro)) == 0);
}

void test_rb_algorithm() {
  // Field decode: the CC value only counts when its valid bit is set; the user value always.
  const ChipInfo& tahiti = chip_info(Chip::Tahiti);
  CHECK_EQ(rb_disabled_bits(tahiti, 0x00010000, 0), 0);          // not valid
  CHECK_EQ(rb_disabled_bits(tahiti, 0x00010001, 0), 1);
  CHECK_EQ(rb_disabled_bits(tahiti, 0x00FC0001, 0), 0);          // beyond the 2 bits per SH
  CHECK_EQ(rb_disabled_bits(tahiti, 0, 0x00020000), 2);
  // Tahiti, all enabled: 8 RBs, pairs of 3 -> RB_MAP 2 at 2 * (se * 2 + sh).
  uint32_t none[kMaxShaderEngines][kMaxShPerSe] = {};
  RbConfig r = compute_rb_config(tahiti, none);
  CHECK_EQ(r.disabled_mask, 0);
  CHECK_EQ(r.enabled_mask, 0xFF);
  CHECK_EQ(r.raster_config[0], 2u | 2u << 2);
  CHECK_EQ(r.raster_config[1], 2u << 4 | 2u << 6);
  // Tahiti with RB 0 of SE 0 / SH 0 and both of SE 1 / SH 1 off: pair 2 -> 3, empty pair -> 2 on GFX6.
  uint32_t some[kMaxShaderEngines][kMaxShPerSe] = {{1, 0}, {0, 3}};
  r = compute_rb_config(tahiti, some);
  CHECK_EQ(r.disabled_mask, 0x01 | 0xC0);
  CHECK_EQ(r.enabled_mask, 0x3E);
  CHECK_EQ(r.raster_config[0], 3u | 2u << 2);
  CHECK_EQ(r.raster_config[1], 2u << 4 | 2u << 6);
  // Bonaire (GFX7, 2 SEs of 1 SH, 2 RBs): an empty pair sets PKR_MAP 3 for the first SH.
  const ChipInfo& bonaire = chip_info(Chip::Bonaire);
  uint32_t b[kMaxShaderEngines][kMaxShPerSe] = {{0, 0}, {3, 0}};
  r = compute_rb_config(bonaire, b);
  CHECK_EQ(r.disabled_mask, 3u << 2);
  CHECK_EQ(r.enabled_mask, 0x3);
  CHECK_EQ(r.raster_config[0], 2u);
  CHECK_EQ(r.raster_config[1], 3u << 8);
  // Hawaii: 4 bits per SH in 4-bit slots, 16 RBs; still consumed two bits per SH.
  const ChipInfo& hawaii = chip_info(Chip::Hawaii);
  CHECK_EQ(rb_bits_per_sh(hawaii), 4);
  uint32_t h[kMaxShaderEngines][kMaxShPerSe] = {{0, 0}, {0xF, 0}, {0, 0}, {0, 0}};
  r = compute_rb_config(hawaii, h);
  CHECK_EQ(r.disabled_mask, 0xF0);
  CHECK_EQ(r.enabled_mask, 0xFF0F);
  CHECK_EQ(r.raster_config[0], 2u);             // enabled & 3 = 3
  CHECK_EQ(r.raster_config[1], 2u << 2);        // (enabled >> 2) & 3 = 3
  CHECK_EQ(r.raster_config[2], 3u << 8);        // (enabled >> 4) & 3 = 0: PKR_MAP 3
  CHECK_EQ(r.raster_config[3], 3u << 8);        // (enabled >> 6) & 3 = 0
  // Hainan and Kabini: one RB per SE.
  CHECK_EQ(rb_bits_per_sh(chip_info(Chip::Hainan)), 1);
  CHECK_EQ(compute_rb_config(chip_info(Chip::Kabini), none).enabled_mask, 1);
}

void test_cu_helpers() {
  const ChipInfo& verde = chip_info(Chip::CapeVerde);   // 5 CUs per SH
  CHECK_EQ(active_cu_bitmap(verde, 0, 0), 0x1F);
  CHECK_EQ(active_cu_bitmap(verde, 0x00040000, 0x00010000), 0x1A);
  CHECK_EQ(active_cu_bitmap(verde, 0xFFFF0000, 0), 0);
  CHECK_EQ(spi_static_thread_bit(0x1F), 1u << 0);
  CHECK_EQ(spi_static_thread_bit(0x1E), 1u << 1);
  CHECK_EQ(spi_static_thread_bit(0x1C), 1u << 3);   // bit 2 is not one of the tried positions
  CHECK_EQ(spi_static_thread_bit(0x04), 0);
  CHECK_EQ(spi_static_thread_bit(0x40), 1u << 6);
  CHECK_EQ(spi_static_thread_bit(0x8000), 1u << 15);
  CHECK_EQ(spi_static_thread_bit(0x0400), 1u << 10);
  CHECK_EQ(spi_static_thread_bit(0x10000), 0);
}

// A GPU whose banked registers answer for the SE / SH selected in GRBM_GFX_INDEX.
struct Banked {
  FakeAmdSiGpu gpu;
  uint32_t index_reg;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> values;   // register -> (se << 8 | sh) -> value
  std::vector<std::pair<uint32_t, uint32_t>> spi_writes;     // (se << 8 | sh, value)
  explicit Banked(Gen gen) : gpu(gen), index_reg(gen == Gen::Gfx6 ? 0x802C : 0x30800) {
    for (const uint32_t reg : {0x98F4u, 0x9B7Cu, 0x89BCu, 0x89C0u}) {
      gpu.bar.define(reg).on_read([this, reg](uint64_t) -> uint64_t {
        const auto& m = values[reg];
        const auto it = m.find(selected());
        return it == m.end() ? 0 : it->second;
      });
    }
    gpu.bar.define(0x90E8).on_read([this](uint64_t) -> uint64_t {
      const auto it = values[0x90E8].find(selected());
      return it == values[0x90E8].end() ? 0xFFFFFFFFu : it->second;
    }).on_write([this](uint64_t v) { spi_writes.push_back({selected(), static_cast<uint32_t>(v)}); });
  }
  uint32_t selected() const {
    const uint32_t v = static_cast<uint32_t>(gpu.bar.peek(index_reg));
    return ((v >> 16) & 0xFF) << 8 | ((v >> 8) & 0xFF);
  }
};

void test_discovery_gfx6() {
  Banked m(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(m.gpu.bar, Generation::Gfx6, time);
  // Tahiti: SE 1 / SH 0 has RB 1 fused off (CC valid), SE 0 / SH 1 has RB 0 disabled by the user register. CUs: SE 0 / SH 0 lacks CU 0
  // and CU 1 (bit 0 and 1 inactive), so position 3 is the first active of 0, 1, 3.
  m.values[0x98F4][1 << 8 | 0] = 0x00020001;
  m.values[0x9B7C][0 << 8 | 1] = 0x00010000;
  m.values[0x89BC][0 << 8 | 0] = 0x00030000;
  m.values[0x89C0][1 << 8 | 1] = 0xFFFF0000;   // SE 1 / SH 1: every CU off, no SPI write
  AmdSiGfx gfx(access, Chip::Tahiti);
  const RbConfig rb = gfx.setup_render_backends();
  CHECK_EQ(rb.disabled_mask, (1u << 2) | (2u << 4));
  CHECK_EQ(rb.enabled_mask, 0xFF & ~((1u << 2) | (2u << 4)));
  // PA_SC_RASTER_CONFIG written once per SE with that SE selected and SH broadcast, then broadcast again.
  const std::vector<uint64_t> raster = m.gpu.bar.writes_to(0x28350);
  CHECK_EQ(raster.size(), 2);
  CHECK(m.gpu.bar.wrote_in_order({{0x802C, AmdSiRegisterAccess::grbm_index_value(0, AmdSiRegisterAccess::kAll)}, {0x28350, rb.raster_config[0]},
                                  {0x802C, AmdSiRegisterAccess::grbm_index_value(1, AmdSiRegisterAccess::kAll)}, {0x28350, rb.raster_config[1]},
                                  {0x802C, 0xE0000000}}));
  CHECK_EQ(m.gpu.bar.peek(0x802C), 0xE0000000);
  GfxConfig config;
  gfx.setup_shader_arrays(&config);
  CHECK_EQ(config.active_cus[0][0], 0xFC);
  CHECK_EQ(config.active_cus[0][1], 0xFF);
  CHECK_EQ(config.active_cus[1][0], 0xFF);
  CHECK_EQ(config.active_cus[1][1], 0);
  CHECK_EQ(config.active_cu_count, 6 + 8 + 8);
  // SPI: one bit cleared per SH with an active CU among 0, 1, 3, ...: SE0/SH0 bit 3, the others bit 0; none for SE1/SH1.
  CHECK_EQ(m.spi_writes.size(), 3);
  if (m.spi_writes.size() == 3) {
    CHECK(m.spi_writes[0] == std::make_pair(0u, 0xFFFFFFFFu & ~(1u << 3)));
    CHECK(m.spi_writes[1] == std::make_pair(1u, 0xFFFFFFFEu));
    CHECK(m.spi_writes[2] == std::make_pair(1u << 8, 0xFFFFFFFEu));
  }
  CHECK_EQ(m.gpu.bar.peek(0x802C), 0xE0000000);
}

uint64_t last(const FakeAmdSiGpu& gpu, uint32_t reg) {
  const std::vector<uint64_t> w = gpu.bar.writes_to(reg);
  return w.empty() ? 0xBAD0BAD0BADull : w.back();
}

void test_configure_gfx6() {
  Banked m(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(m.gpu.bar, Generation::Gfx6, time);
  m.gpu.bar.poke(0x2F4C, 0x10);        // HDP_MISC_CNTL: other bits kept
  m.gpu.bar.poke(0x2C00, 0x12345678);  // HDP_HOST_PATH_CNTL: rewritten with its own value
  AmdSiGfx gfx(access, Chip::CapeVerde);
  const uint64_t delay_before = time.total_delay_us();
  const GfxConfig c = gfx.configure(ramcfg(1));   // 2 KiB rows
  // 2-3: GB_ADDR_CONFIG 0x12010002 with ROW_SIZE 1, and its copies.
  const uint32_t addr = (0x12010002u & ~(3u << 28)) | (1u << 28);
  CHECK_EQ(c.gb_addr_config, addr);
  for (const uint32_t reg : {0x98F8u, 0xBD4u, 0xC00u, 0x2F48u, 0xD0B8u, 0xD0B8u + 0x800u, 0xEF4Cu, 0xEF50u, 0xEF54u}) CHECK_EQ(last(m.gpu, reg), addr);
  // 1.
  CHECK_EQ(last(m.gpu, 0x2C14), 0);
  CHECK_EQ(last(m.gpu, 0x2C24 + 0x18 * 31), 0);
  CHECK_EQ(last(m.gpu, 0x8000), 0xFF);
  CHECK_EQ(last(m.gpu, 0xEA0), 1);
  CHECK_EQ(last(m.gpu, 0xEA8), 1);
  CHECK_EQ(last(m.gpu, 0x5490), 3);
  // 4: 32 tile words, ROW entries with TILE_SPLIT 5; no macro table on GFX6.
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(last(m.gpu, 0x9910 + 4 * i), c.tiles.modes[i]);
  CHECK_EQ((last(m.gpu, 0x9910 + 4 * 3) >> 11) & 7, 5);
  CHECK(m.gpu.bar.writes_to(0x9990).empty());
  // 7.
  CHECK_EQ(last(m.gpu, 0x8760), 0x16u | 0x2Bu << 8);
  CHECK_EQ(last(m.gpu, 0x8764), 0x30u | 0x60u << 8);
  CHECK_EQ(last(m.gpu, 0x913C), 4);
  CHECK_EQ(last(m.gpu, 0x8C00), 0);
  CHECK_EQ(last(m.gpu, 0x8BCC), 0x20u | 0x40u << 6 | 0x30u << 15 | 0x130u << 23);   // Cape Verde back-end FIFO 0x40
  CHECK_EQ(last(m.gpu, 0x8974), 1);
  CHECK_EQ(last(m.gpu, 0x87FC), 0);
  CHECK_EQ(last(m.gpu, 0x8B24), 4095u | 255u << 16);
  CHECK_EQ(last(m.gpu, 0x88C4), 2u | 3u << 6);
  CHECK_EQ(last(m.gpu, 0x88D4), 16);
  CHECK_EQ(last(m.gpu, 0x8B10), 0);
  for (uint32_t r = 0x9A20; r <= 0x9A3C; r += 4) CHECK_EQ(last(m.gpu, r), 0);
  CHECK_EQ(last(m.gpu, 0x2F4C), 0x11);
  CHECK_EQ(last(m.gpu, 0x2C00), 0x12345678);
  CHECK_EQ(last(m.gpu, 0x8A14), 1u | 3u << 1);
  // GFX7-only constants are not written on GFX6 (DB_DEBUG*, CB_HW_CONTROL; SX_DEBUG_1 and DB_DEBUG come from the golden table).
  for (const uint32_t reg : {0x9060u, 0x9508u, 0x9830u, 0x9834u, 0x9838u, 0x9A10u}) CHECK(m.gpu.bar.writes_to(reg).empty());
  // The order of 7.6: surfaces, address configuration, tiles, RBs, CUs, constants.
  CHECK(m.gpu.bar.wrote_in_order({{0x2C14, 0}, {0x8000, 0xFF}, {0x98F8, addr}, {0x9910, c.tiles.modes[0]}, {0x28350, c.rbs.raster_config[0]},
                                  {0x8760, 0x16u | 0x2Bu << 8}, {0x8A14, 7}}));
  CHECK_EQ(time.total_delay_us() - delay_before, 50);
  CHECK(m.gpu.bar.violations().empty());
}

void test_configure_gfx7() {
  Banked m(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(m.gpu.bar, Generation::Gfx7, time);
  m.gpu.bar.poke(0x9100, 0x1);           // SPI_CONFIG_CNTL: OR 0x03000000
  m.gpu.bar.poke(0x9834, 0xFFFFFFFF);    // DB_DEBUG2: clear 0xF00FFFFF, set 0x400
  m.gpu.bar.poke(0x9838, 0xFFFFFFFF);    // DB_DEBUG3: clear 0x0002021C, set 0x00020200
  m.gpu.bar.poke(0x9A10, 0x00010001);    // CB_HW_CONTROL: clear 0x10000, set 0x18208
  AmdSiGfx gfx(access, Chip::Bonaire);
  const GfxConfig c = gfx.configure(ramcfg(3));   // 4 KiB rows
  const uint32_t addr = (0x12010001u & ~(3u << 28)) | (2u << 28);
  CHECK_EQ(c.gb_addr_config, addr);
  CHECK_EQ(last(m.gpu, 0xD018), addr & 0x70);
  CHECK_EQ(last(m.gpu, 0xD018 + 0x800), addr & 0x70);
  CHECK(m.gpu.bar.writes_to(0xBD4).empty());
  CHECK(m.gpu.bar.writes_to(0xD0B8).empty());
  // Macro-tile table written on GFX7.
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(last(m.gpu, 0x9990 + 4 * i), tile_mode_table(Chip::Bonaire).macro[i]);
  CHECK_EQ((last(m.gpu, 0x9910 + 4 * 4) >> 11) & 7, 6);   // index 4 of 2.1 is ROW
  CHECK(m.gpu.bar.writes_to(0x8760).empty());               // CP_QUEUE_THRESHOLDS not written on GFX7
  CHECK_EQ(last(m.gpu, 0x8764), 0x30u | 0x60u << 8);
  CHECK_EQ(last(m.gpu, 0x9060), 0x20);
  CHECK_EQ(last(m.gpu, 0x9508), 0x00010000);
  CHECK_EQ(last(m.gpu, 0x9100), 0x03000001);
  CHECK_EQ(last(m.gpu, 0x8C00), 1);
  CHECK_EQ(last(m.gpu, 0x9830), 0);
  CHECK_EQ(last(m.gpu, 0x9834), (0xFFFFFFFFu & ~0xF00FFFFFu) | 0x400u);
  CHECK_EQ(last(m.gpu, 0x9838), (0xFFFFFFFFu & ~0x0002021Cu) | 0x00020200u);
  CHECK_EQ(last(m.gpu, 0x9A10), (0x00010001u & ~0x00010000u) | 0x00018208u);
  CHECK_EQ(last(m.gpu, 0x30934), 1);     // VGT_NUM_INSTANCES (uconfig on GFX7)
  CHECK_EQ(last(m.gpu, 0x36020), 0);     // CP_PERFMON_CNTL
  CHECK_EQ(last(m.gpu, 0x30A04), 0);     // PA_SC_LINE_STIPPLE_STATE
  CHECK_EQ(last(m.gpu, 0x8BF0) & 1, 1);  // PA_SC_ENHANCE out of order
  CHECK_EQ(last(m.gpu, 0x8BCC), 0x20u | 0x100u << 6 | 0x30u << 15 | 0x130u << 23);
  // Two SEs of one SH: RBs all enabled -> RB_MAP 2 for SE 0 at bit 0 and for SE 1 at bit 2.
  CHECK_EQ(c.rbs.enabled_mask, 0xF);
  CHECK_EQ(c.rbs.raster_config[0], 2);
  CHECK_EQ(c.rbs.raster_config[1], 2u << 2);
  // GFX7 has no SPI_STATIC_THREAD_MGMT_3 step.
  CHECK(m.spi_writes.empty());
  CHECK_EQ(c.active_cu_count, 2 * 7);
  CHECK(m.gpu.bar.violations().empty());
}

}  // namespace

int main() {
  test_tile_tables();
  test_rb_algorithm();
  test_cu_helpers();
  test_discovery_gfx6();
  test_configure_gfx6();
  test_configure_gfx7();
  if (g_failed != 0) {
    printf("AmdSiGfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiGfxTest: all passed\n");
  return 0;
}
