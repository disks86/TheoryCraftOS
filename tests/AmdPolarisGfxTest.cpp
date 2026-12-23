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

// Host test of the GFX8 graphics block below the CP (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.2 to 7.4.6, 14.3): the engine-count
// limits, the default raster configuration of every chip, the harvested configuration of 7.4.4 worked out by hand for single backends,
// packers and SE pairs, the render-backend set-up with broadcast and per-SE writes against SE/SH-banked registers, the constants of 7.4.2
// step by step (address configuration on discrete parts and APUs, tile tables with the "not written" indices, compute-unit discovery with
// a user mask and the always-on rule, SH_MEM_* per VMID through SRBM_GFX_CNTL, GDS, FIFO and SPI), the clear-state stream word by word
// with every writer size, the RLC stop / reset / power-gating set-up / start in all three forms with every refusal and the SERDES
// timeout, the jump-table buffer, and every interrupt enable of 14.3.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <set>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Raster configuration fields as the Registers companion places them (written out here, not taken from the unit's tables).
uint32_t rc(uint32_t pkr0, uint32_t pkr1, uint32_t xsel2, uint32_t pkr_map, uint32_t pkr_xsel, uint32_t pkr_ysel, uint32_t se_map,
            uint32_t se_xsel, uint32_t se_ysel) {
  return pkr0 | pkr1 << 2 | xsel2 << 4 | pkr_map << 8 | pkr_xsel << 10 | pkr_ysel << 12 | se_map << 24 | se_xsel << 26 | se_ysel << 28;
}
uint32_t rc1(uint32_t map, uint32_t xsel, uint32_t ysel) { return map | xsel << 2 | ysel << 4; }

struct Machine {
  explicit Machine(Chip chip) : gpu(chip_info(chip).apu), access(gpu, time, chip_info(chip)) {
    for (const uint32_t r : {reg::kCcRbBackendDisable, reg::kGcUserRbBackendDisable, reg::kCcGcShaderArrayConfig,
                             reg::kGcUserShaderArrayConfig, reg::kPaScRasterConfig, reg::kPaScRasterConfig1}) {
      gpu.bank_grbm(r);
    }
    for (const uint32_t r : {reg::kShMemConfig, reg::kShMemBases, reg::kShMemApe1Base, reg::kShMemApe1Limit}) gpu.bank_srbm(r);
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
};

GfxConfig config_of(Chip chip) {
  GfxConfig config;
  BiosGfxCounts bios;
  bios.shader_engines = 4;
  bios.sh_per_se = 1;
  bios.backends_per_se = 2;
  bios.tile_pipes = 8;
  bios.cu_per_sh = 9;
  bios.texture_channel_caches = 8;
  if (!gfx_config(chip_info(chip), &bios, &config)) printf("FAILED: gfx_config\n");
  return config;
}

std::vector<FakeAmdPolarisGpu::SelectedWrite> writes_of(FakeAmdPolarisGpu& gpu, std::set<uint32_t> indices) {
  std::vector<FakeAmdPolarisGpu::SelectedWrite> out;
  for (const auto& w : gpu.selected_writes()) {
    if (indices.count(w.index)) out.push_back(w);
  }
  return out;
}

void test_limits() {
  GfxConfig c = config_of(Chip::Tonga);
  CHECK(gfx_config_valid(c));
  GfxConfig bad = c;
  bad.shader_engines = 0;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.shader_engines = 5;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.sh_per_se = 3;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.sh_per_se = 2;
  bad.backends_per_se = 3;   // does not divide over the SHs
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.backends_per_se = 9;   // more than BACKEND_DISABLE holds
  bad.sh_per_se = 1;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.cu_per_sh = 17;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.cu_per_sh = 0;
  CHECK(!gfx_config_valid(bad));
  bad = c;
  bad.hw_contexts = 0;
  CHECK(!gfx_config_valid(bad));
  CHECK(strcmp(gfx_status_name(GfxStatus::SerdesTimeout), "RLC SERDES timeout") == 0);
}

void test_default_raster() {
  RasterPair p = default_raster_config(Chip::Fiji);
  CHECK_EQ(p.config, rc(2, 2, 1, 2, 1, 1, 2, 2, 3));
  CHECK_EQ(p.config_1, rc1(2, 3, 2));
  CHECK_EQ(default_raster_config(Chip::VegaM).config, p.config);
  p = default_raster_config(Chip::Tonga);
  CHECK_EQ(p.config, rc(2, 0, 1, 0, 0, 0, 2, 1, 1));
  CHECK_EQ(p.config_1, rc1(2, 2, 2));
  CHECK_EQ(default_raster_config(Chip::Polaris10).config, p.config);
  CHECK_EQ(default_raster_config(Chip::Polaris10).config_1, p.config_1);
  CHECK_EQ(default_raster_config(Chip::Topaz).config, 2);
  CHECK_EQ(default_raster_config(Chip::Carrizo).config_1, 0);
  CHECK_EQ(default_raster_config(Chip::Polaris11).config, rc(2, 0, 1, 0, 0, 0, 2, 1, 1));
  CHECK_EQ(default_raster_config(Chip::Polaris12).config_1, 0);
  CHECK_EQ(default_raster_config(Chip::Stoney).config, 0);
  CHECK_EQ(default_raster_config(Chip::Stoney).config_1, 0);
}

void test_harvest() {
  // Tonga-like: 4 SEs of 2 backends, SE 1 completely off.
  const RasterPair tonga = default_raster_config(Chip::Tonga);
  HarvestedRaster h;
  CHECK(harvested_raster_config(0xF3, 8, 4, 1, tonga, &h));
  const uint32_t se_map_0 = (tonga.config & ~(3u << 24));
  CHECK_EQ(h.se[0].config, se_map_0);                                    // SE_MAP 0: SE 1 of the pair is empty
  CHECK_EQ(h.se[1].config, (se_map_0 & ~3u) | 3u);                       // and its first backend pair is off: RB_MAP_PKR0 3
  CHECK_EQ(h.se[2].config, tonga.config);
  CHECK_EQ(h.se[3].config, tonga.config);
  for (uint32_t se = 0; se < 4; ++se) CHECK_EQ(h.se[se].config_1, tonga.config_1);

  // Fiji-like: 4 SEs of 4 backends, only SE 0's backend 2 off: the second packer's first backend.
  const RasterPair fiji = default_raster_config(Chip::Fiji);
  CHECK(harvested_raster_config(0xFFFB, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[0].config, (fiji.config & ~(3u << 2)) | (3u << 2));     // RB_MAP_PKR1 3
  CHECK_EQ(h.se[1].config, fiji.config);
  // Backend 3 off instead: RB_MAP_PKR1 0.
  CHECK(harvested_raster_config(0xFFF7, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[0].config, fiji.config & ~(3u << 2));
  // Backend 1 off: RB_MAP_PKR0 0.
  CHECK(harvested_raster_config(0xFFFD, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[0].config, fiji.config & ~3u);
  // A whole packer of SE 2 off (backends 8, 9): PKR_MAP 3 and RB_MAP_PKR0 3.
  CHECK(harvested_raster_config(0xFCFF, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[2].config, (fiji.config & ~(3u << 8) & ~3u) | (3u << 8) | 3u);
  // The second packer of SE 3 off (backends 14, 15): PKR_MAP 0, RB_MAP_PKR1 3.
  CHECK(harvested_raster_config(0x3FFF, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[3].config, (fiji.config & ~(3u << 8) & ~(3u << 2)) | (3u << 2));
  // SEs 0 and 1 off: SE_PAIR_MAP 3 for all, SE_MAP 3 in SEs 0 and 1 with everything inside them 3.
  CHECK(harvested_raster_config(0xFF00, 16, 4, 1, fiji, &h));
  for (uint32_t se = 0; se < 4; ++se) CHECK_EQ(h.se[se].config_1, (fiji.config_1 & ~3u) | 3u);
  CHECK_EQ(h.se[0].config, (fiji.config & ~(3u << 24) & ~(3u << 8) & ~3u & ~(3u << 2)) | (3u << 24) | (3u << 8) | 3u | (3u << 2));
  CHECK_EQ(h.se[2].config, fiji.config);
  // SEs 2 and 3 off: SE_PAIR_MAP 0, SE_MAP 3 in SE 2 (its pair's first is empty).
  CHECK(harvested_raster_config(0x00FF, 16, 4, 1, fiji, &h));
  CHECK_EQ(h.se[0].config_1, fiji.config_1 & ~3u);
  CHECK_EQ((h.se[2].config >> 24) & 3, 3);
  CHECK_EQ(h.se[0].config, fiji.config);
  // Bad inputs.
  CHECK(!harvested_raster_config(1, 8, 0, 1, tonga, &h));
  CHECK(!harvested_raster_config(1, 8, 5, 1, tonga, &h));
  CHECK(!harvested_raster_config(1, 8, 4, 0, tonga, &h));
  CHECK(!harvested_raster_config(1, 17, 4, 1, tonga, &h));
  CHECK(!harvested_raster_config(1, 2, 4, 1, tonga, &h));
  // One SE (Carrizo, 2 backends): backend 0 off gives RB_MAP_PKR0 3, no SE_MAP change.
  CHECK(harvested_raster_config(0x2, 2, 1, 1, default_raster_config(Chip::Carrizo), &h));
  CHECK_EQ(h.se[0].config, 3);
}

void test_render_backends() {
  {
    Machine m(Chip::Tonga);
    const GfxConfig c = config_of(Chip::Tonga);
    RasterState state;
    CHECK(setup_render_backends(m.access, c, &state) == GfxStatus::Done);
    CHECK_EQ(state.backend_enable_mask, 0xFF);
    CHECK_EQ(state.num_rb, 8);
    CHECK_EQ(state.backends_per_sh, 2);
    CHECK(!state.harvested);
    const auto w = writes_of(m.gpu, {reg::kPaScRasterConfig, reg::kPaScRasterConfig1});
    CHECK_EQ(w.size(), 2);
    CHECK_EQ(w[0].grbm, 0xE0000000);
    CHECK_EQ(w[0].value, default_raster_config(Chip::Tonga).config);
    CHECK_EQ(w[1].value, default_raster_config(Chip::Tonga).config_1);
    for (uint32_t se = 0; se < 4; ++se) CHECK_EQ(m.gpu.peek_grbm(reg::kPaScRasterConfig, se, 0), default_raster_config(Chip::Tonga).config);
    CHECK_EQ(state.first().config, default_raster_config(Chip::Tonga).config);
    CHECK_EQ(m.gpu.peek(reg::kGrbmGfxIndex), 0xE0000000);
  }
  {
    // SE 1's backends disabled by fuse, SE 3's backend 1 by the user register: harvested, written per SE.
    Machine m(Chip::Tonga);
    m.gpu.poke_grbm(reg::kCcRbBackendDisable, 1, 0, 3u << 16);
    m.gpu.poke_grbm(reg::kGcUserRbBackendDisable, 3, 0, 2u << 16);
    const GfxConfig c = config_of(Chip::Tonga);
    RasterState state;
    CHECK(setup_render_backends(m.access, c, &state) == GfxStatus::Done);
    CHECK_EQ(state.backend_enable_mask, 0x73);
    CHECK(state.harvested);
    HarvestedRaster h;
    CHECK(harvested_raster_config(0x73, 8, 4, 1, default_raster_config(Chip::Tonga), &h));
    const auto w = writes_of(m.gpu, {reg::kPaScRasterConfig, reg::kPaScRasterConfig1});
    CHECK_EQ(w.size(), 8);
    for (uint32_t se = 0; se < 4 && w.size() == 8; ++se) {
      CHECK_EQ(w[2 * se].grbm, (se << 16) | (1u << 29) | (1u << 30));   // this SE, SH and instance broadcast
      CHECK_EQ(w[2 * se].value, h.se[se].config);
      CHECK_EQ(w[2 * se + 1].value, h.se[se].config_1);
      CHECK_EQ(m.gpu.peek_grbm(reg::kPaScRasterConfig, se, 0), h.se[se].config);
      CHECK_EQ(state.readback[se][0].raster_config, h.se[se].config);
    }
    CHECK_EQ(state.readback[1][0].cc_rb_backend_disable, 3u << 16);
    CHECK_EQ(state.readback[3][0].gc_user_rb_backend_disable, 2u << 16);
    CHECK_EQ(m.gpu.peek(reg::kGrbmGfxIndex), 0xE0000000);
  }
  {
    // Every backend reported off: nothing is known to be active, the default is broadcast.
    Machine m(Chip::Tonga);
    for (uint32_t se = 0; se < 4; ++se) m.gpu.poke_grbm(reg::kCcRbBackendDisable, se, 0, 0xFFu << 16);
    RasterState state;
    CHECK(setup_render_backends(m.access, config_of(Chip::Tonga), &state) == GfxStatus::Done);
    CHECK_EQ(state.backend_enable_mask, 0);
    CHECK(!state.harvested);
  }
  {
    Machine m(Chip::Tonga);
    GfxConfig bad = config_of(Chip::Tonga);
    bad.shader_engines = 9;
    RasterState state;
    CHECK(setup_render_backends(m.access, bad, &state) == GfxStatus::BadConfig);
    CHECK(m.gpu.writes().empty());
  }
}

void test_cu_bitmaps() {
  CHECK_EQ(active_cu_bitmap(0, 0, 8), 0xFF);
  CHECK_EQ(active_cu_bitmap(0x0003u << 16, 0x0100u << 16, 9), 0x0FC);
  CHECK_EQ(active_cu_bitmap(0, 0, 16), 0xFFFF);
  CHECK_EQ(always_on_cu_bitmap(0x1FC, 2), 0xC);
  CHECK_EQ(always_on_cu_bitmap(0x1FC, 9), 0x1FC);
  CHECK_EQ(always_on_cu_bitmap(0, 2), 0);
}

void test_constants_discrete() {
  Machine m(Chip::Polaris10);
  m.gpu.poke(reg::kMcArbRamcfg, 2u << 6);   // NOOFCOLS 2: 4 * 2^10 / 1024 = 4 KiB rows
  m.gpu.poke(reg::kGrbmCntl, 0xFFFFFF00);
  m.gpu.poke_grbm(reg::kCcGcShaderArrayConfig, 2, 0, 0x0101u << 16);   // CUs 0 and 8 fused off in SE 2
  const GfxConfig c = config_of(Chip::Polaris10);
  GfxConstantsOptions options;
  options.user_cu_disable[1][0] = 0x2;
  GfxConstants k;
  CHECK(gfx_constants_init(m.access, c, options, &k) == GfxStatus::Done);
  // Steps 1 and 2.
  CHECK_EQ(m.gpu.peek(reg::kGrbmCntl), 0xFFFFFFFF);
  CHECK_EQ(k.row_size_kib, 4);
  CHECK_EQ(k.gb_addr_config, (0x22011003u & ~(3u << 28)) | (2u << 28));
  CHECK_EQ(m.gpu.peek(reg::kGbAddrConfig), k.gb_addr_config);
  CHECK_EQ(m.gpu.peek(reg::kHdpAddrConfig), k.gb_addr_config);
  CHECK_EQ(m.gpu.peek(reg::kDmifAddrCalc), k.gb_addr_config);
  // Step 3: every index of the Polaris 10 table but GB_MACROTILE_MODE7.
  const tables::TileTable& t = *chip_info(Chip::Polaris10).tile_table;
  CHECK(k.tiles == &t);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(m.gpu.writes_to(reg::kGbTileMode0 + i).size(), (t.tile_written >> i) & 1);
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(m.gpu.writes_to(reg::kGbMacrotileMode0 + i).size(), (t.macro_written >> i) & 1);
  CHECK_EQ(m.gpu.writes_to(reg::kGbMacrotileMode0 + 7).size(), 0);
  CHECK_EQ(m.gpu.peek(reg::kGbTileMode0 + 8), t.tile[8]);
  // Step 5.
  CHECK_EQ(k.cu.bitmap[0][0], 0x1FF);
  CHECK_EQ(k.cu.bitmap[1][0], 0x1FD);
  CHECK_EQ(k.cu.bitmap[2][0], 0x0FE);
  CHECK_EQ(k.cu.active, 9 + 8 + 7 + 9);
  CHECK_EQ(k.cu.always_on, k.cu.active);   // discrete: every active CU
  CHECK_EQ(k.cu.always_on_mask, 0x1FFu | 0x1FDu << 16);   // SE 0 and 1, SH 0 (higher SEs are not packed)
  CHECK_EQ(m.gpu.peek_grbm(reg::kGcUserShaderArrayConfig, 1, 0), 0x2u << 16);
  CHECK_EQ(m.gpu.writes_to(reg::kGcUserShaderArrayConfig).size(), 1);
  // Step 6.
  CHECK_EQ(m.gpu.peek(reg::kShStaticMemConfig), 0x1B);
  // Steps 7 and 8 through SRBM_GFX_CNTL (VMID in bits 7:4).
  CHECK_EQ(m.gpu.peek_srbm(reg::kShMemConfig, 0), 0x378);
  CHECK_EQ(m.gpu.peek_srbm(reg::kShMemBases, 0), 0);
  for (uint32_t vmid = 1; vmid < 8; ++vmid) {
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemConfig, vmid << 4), 0x338);
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemBases, vmid << 4), 0x2000);
  }
  for (uint32_t vmid = 8; vmid < 16; ++vmid) {
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemConfig, vmid << 4), 0x5E);
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemBases, vmid << 4), 0x60006000);
    CHECK_EQ(m.gpu.writes_to_srbm(reg::kShMemConfig, vmid << 4).size(), 2);   // step 7, then step 8
  }
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemApe1Base, vmid << 4), 1);
    CHECK_EQ(m.gpu.peek_srbm(reg::kShMemApe1Limit, vmid << 4), 0);
  }
  // Order within one VMID of step 7: CONFIG, BASES, APE1_BASE, APE1_LIMIT; of step 8: CONFIG, APE1_BASE, APE1_LIMIT, BASES.
  {
    std::vector<uint32_t> order;
    for (const auto& w : writes_of(m.gpu, {reg::kShMemConfig, reg::kShMemBases, reg::kShMemApe1Base, reg::kShMemApe1Limit})) {
      if (w.srbm == (9u << 4)) order.push_back(w.index);
    }
    const std::vector<uint32_t> want = {reg::kShMemConfig, reg::kShMemBases, reg::kShMemApe1Base, reg::kShMemApe1Limit,
                                        reg::kShMemConfig, reg::kShMemApe1Base, reg::kShMemApe1Limit, reg::kShMemBases};
    CHECK(order == want);
  }
  CHECK_EQ(m.gpu.peek(reg::kSrbmGfxCntl), 0);
  // Step 9: VMIDs 1..15 only.
  CHECK_EQ(m.gpu.writes_to(reg::kGdsVmid0Base).size(), 0);
  CHECK_EQ(m.gpu.writes_to(reg::kGdsVmid0Size).size(), 0);
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    CHECK_EQ(m.gpu.writes_to(reg::kGdsVmid0Base + 2 * vmid).size(), 1);
    CHECK_EQ(m.gpu.writes_to(reg::kGdsVmid0Size + 2 * vmid).size(), 1);
    CHECK_EQ(m.gpu.writes_to(reg::kGdsGwsVmid0 + vmid).size(), 1);
    CHECK_EQ(m.gpu.writes_to(reg::kGdsOaVmid0 + vmid).size(), 1);
  }
  // Step 10 with broadcast selected.
  const auto fifo = writes_of(m.gpu, {reg::kPaScFifoSize, reg::kSpiArbPriority});
  CHECK_EQ(fifo.size(), 2);
  if (fifo.size() == 2) {
    CHECK_EQ(fifo[0].value, 0x20u | 0x100u << 6 | 0x30u << 15 | 0x130u << 23);
    CHECK_EQ(fifo[0].grbm, 0xE0000000);
    CHECK_EQ(fifo[1].value, 0x492);
  }
  // The order of the steps.
  const auto all = m.gpu.writes();
  auto first = [&](uint32_t index) {
    for (uint64_t i = 0; i < all.size(); ++i) if (all[i].index == index) return i;
    return uint64_t{~0ull};
  };
  CHECK(first(reg::kGrbmCntl) < first(reg::kGbAddrConfig));
  CHECK(first(reg::kDmifAddrCalc) < first(reg::kGbTileMode0));
  CHECK(first(reg::kGbMacrotileMode0) < first(reg::kPaScRasterConfig));
  CHECK(first(reg::kPaScRasterConfig) < first(reg::kGcUserShaderArrayConfig));
  CHECK(first(reg::kGcUserShaderArrayConfig) < first(reg::kShStaticMemConfig));
  CHECK(first(reg::kShStaticMemConfig) < first(reg::kShMemConfig));
  CHECK(first(reg::kShMemBases) < first(reg::kGdsVmid0Base + 2));
  CHECK(first(reg::kGdsOaVmid0 + 15) < first(reg::kPaScFifoSize));
}

void test_constants_apu() {
  Machine m(Chip::Carrizo);
  m.gpu.poke(reg::kMcFusDram0BankAddrMapping, 11);   // DIMM0ADDRMAP 11: 2 KiB rows
  m.gpu.poke_grbm(reg::kCcGcShaderArrayConfig, 0, 0, 0x0005u << 16);   // CUs 0 and 2 off
  GfxConfig c;
  CHECK(gfx_config(chip_info(Chip::Carrizo), nullptr, &c));
  GfxConstants k;
  CHECK(gfx_constants_init(m.access, c, GfxConstantsOptions{}, &k) == GfxStatus::Done);
  CHECK_EQ(k.row_size_kib, 2);
  CHECK_EQ(m.gpu.read_count(reg::kMcArbRamcfg), 0);
  CHECK_EQ(k.gb_addr_config, (0x22010001u & ~(3u << 28)) | (1u << 28));
  CHECK_EQ(k.cu.bitmap[0][0], 0xFA);
  CHECK_EQ(k.cu.always_on_mask, 0x0A);   // the first two active CUs: 1 and 3
  CHECK_EQ(k.cu.always_on, 2);
  CHECK_EQ(m.gpu.writes_to(reg::kGcUserShaderArrayConfig).size(), 0);
  // Carrizo's table leaves tile modes 7, 12, 17 and 23 alone.
  for (const uint32_t i : {7u, 12u, 17u, 23u}) CHECK_EQ(m.gpu.writes_to(reg::kGbTileMode0 + i).size(), 0);
  // Refusals write nothing.
  Machine n(Chip::Carrizo);
  GfxConfig bad = c;
  bad.cu_per_sh = 40;
  CHECK(gfx_constants_init(n.access, bad, GfxConstantsOptions{}, &k) == GfxStatus::BadConfig);
  CHECK(n.gpu.writes().empty());
}

void test_clear_state() {
  uint32_t expected_size = 2 + 3 + 4 + 2 + 2;
  for (const tables::ClearStateExtent& e : tables::kClearStateExtents) expected_size += 2 + e.count;
  CHECK_EQ(clear_state_dwords(), expected_size);
  std::vector<uint32_t> words(expected_size + 8);
  AmdPolarisCommandWriter writer(ArrayView<uint32_t>(words.data(), words.size()));
  CHECK(build_clear_state(writer, RasterPair{0x12345678, 0x9}));
  CHECK_EQ(writer.size(), expected_size);
  uint64_t i = 0;
  CHECK_EQ(words[i++], 0xC0004A00);
  CHECK_EQ(words[i++], 0x20000000);
  CHECK_EQ(words[i++], 0xC0012800);
  CHECK_EQ(words[i++], 0x80000000);
  CHECK_EQ(words[i++], 0x80000000);
  for (const tables::ClearStateExtent& e : tables::kClearStateExtents) {
    CHECK_EQ(words[i++], 0xC0006900u | (e.count << 16));
    CHECK_EQ(words[i++], e.first - 0xA000);
    for (uint32_t v = 0; v < e.count; ++v) CHECK_EQ(words[i++], tables::kClearStateValues[e.offset + v]);
  }
  CHECK_EQ(words[i++], 0xC0026900);
  CHECK_EQ(words[i++], 0xD4);   // PA_SC_RASTER_CONFIG 0xA0D4
  CHECK_EQ(words[i++], 0x12345678);
  CHECK_EQ(words[i++], 0x9);
  CHECK_EQ(words[i++], 0xC0004A00);
  CHECK_EQ(words[i++], 0x30000000);
  CHECK_EQ(words[i++], 0xC0001200);
  CHECK_EQ(words[i++], 0);
  CHECK_EQ(i, expected_size);
  // Every writer size short of the stream: nothing written, the writer failed.
  for (uint32_t n = 0; n < expected_size; n += 37) {
    std::vector<uint32_t> small(n + 1);
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(small.data(), n));
    CHECK(!build_clear_state(w, RasterPair{}));
    CHECK(!w.ok());
    CHECK_EQ(w.size(), 0);
  }
  std::vector<uint32_t> exact(expected_size - 1);
  AmdPolarisCommandWriter w(ArrayView<uint32_t>(exact.data(), exact.size()));
  CHECK(!build_clear_state(w, RasterPair{}));
  // SET_BASE of the CE partition.
  uint32_t base[4];
  AmdPolarisCommandWriter b(ArrayView<uint32_t>(base, 4));
  CHECK(pm4_set_ce_partition(b));
  CHECK_EQ(base[0], 0xC0021100);
  CHECK_EQ(base[1], 3);
  CHECK_EQ(base[2], 0x8000);
  CHECK_EQ(base[3], 0x8000);
  AmdPolarisCommandWriter b3(ArrayView<uint32_t>(base, 3));
  CHECK(!pm4_set_ce_partition(b3));
}

// An RLC image's lists (8.5): 14 direct words, one indirect block with one selector, and a 4-word restore list.
struct Lists {
  std::vector<uint8_t> format_bytes, restore_bytes;
  std::vector<uint32_t> format;
  RlcListLayout layout;
  RlcV2 rlc;
  Lists() {
    std::vector<uint32_t> words(14, 0x11);
    for (const uint32_t w : {0x100u, 0x200u, 0x00500000u | 0x1234u, 0xFFFFFFFFu}) words.push_back(w);
    for (const uint32_t w : words) for (uint32_t b = 0; b < 4; ++b) format_bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
    for (const uint32_t w : {1u, 2u, 3u, 4u}) for (uint32_t b = 0; b < 4; ++b) restore_bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
    format.resize(words.size());
    rlc.format = ConstByteView(format_bytes.data(), format_bytes.size());
    rlc.restore = ConstByteView(restore_bytes.data(), restore_bytes.size());
    rlc.reg_list_format_start = 0x400;
    rlc.reg_restore_list_size = 0x480;
    rlc.starting_offsets_start = 0x500;
    if (process_register_list_format(rlc.format, ArrayView<uint32_t>(format.data(), format.size()), &layout) != RlcListError::None) {
      printf("FAILED: list processing\n");
    }
  }
  RlcSetup setup(uint64_t jump_table = 0x1000, uint32_t ao = 0x0303) {
    RlcSetup s;
    s.clear_state_address = 0xFF00001000ull;
    s.clear_state_dwords = clear_state_dwords();
    s.rlc = &rlc;
    s.format = ArrayView<const uint32_t>(format.data(), format.size());
    s.layout = &layout;
    s.jump_table_address = jump_table;
    s.always_on_cu_mask = ao;
    return s;
  }
};

void test_rlc_stop_reset() {
  Machine m(Chip::Tonga);
  const GfxConfig c = config_of(Chip::Tonga);
  m.gpu.poke(reg::kRlcCntl, 0x1);
  m.gpu.poke(reg::kCpIntCntlRing0, 0xFFFFFFFF);
  CHECK(rlc_stop(m.access, c));
  CHECK_EQ(m.gpu.peek(reg::kRlcCntl), 0);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0), ~((1u << 18) | (1u << 19) | (1u << 20) | (1u << 21)));
  CHECK_EQ(idle_busy_interrupt_bits(), 0x003C0000);
  // Every SE was polled.
  for (uint32_t se = 0; se < 4; ++se) CHECK(m.gpu.cu_busy_polls_seen[se][0] >= 1);
  m.gpu.cu_busy_stuck = true;
  CHECK(!rlc_stop(m.access, c));
  m.gpu.cu_busy_stuck = false;

  m.gpu.clear_log();
  const uint64_t before = m.time.total_delay_us();
  rlc_reset(m.access);
  const std::vector<uint32_t> resets = m.gpu.writes_to(reg::kGrbmSoftReset);
  CHECK_EQ(resets.size(), 2);
  if (resets.size() == 2) {
    CHECK_EQ(resets[0], 1u << 2);
    CHECK_EQ(resets[1], 0);
  }
  CHECK(m.time.total_delay_us() - before >= 100);
  rlc_set_spm_vmid(m.access);
  CHECK_EQ(m.gpu.peek(reg::kRlcSpmVmid), 0xF);
}

void test_rlc_resume() {
  CHECK(rlc_pg_form(Chip::Carrizo) == RlcPgForm::Apu);
  CHECK(rlc_pg_form(Chip::Stoney) == RlcPgForm::Apu);
  CHECK(rlc_pg_form(Chip::Polaris11) == RlcPgForm::Polaris);
  CHECK(rlc_pg_form(Chip::Polaris12) == RlcPgForm::Polaris);
  CHECK(rlc_pg_form(Chip::VegaM) == RlcPgForm::Polaris);
  CHECK(rlc_pg_form(Chip::Polaris10) == RlcPgForm::None);
  CHECK(rlc_pg_form(Chip::Tonga) == RlcPgForm::None);
  CHECK(rlc_pg_form(Chip::Topaz) == RlcPgForm::None);
  CHECK(rlc_pg_form(Chip::Fiji) == RlcPgForm::None);
  Lists lists;
  {
    // No power-gating set-up: stop, reset, start with the idle interrupts on (discrete), 50 us.
    Machine m(Chip::Tonga);
    const uint64_t before = m.time.total_delay_us();
    CHECK(rlc_resume(m.access, config_of(Chip::Tonga), RlcSetup{}) == GfxStatus::Done);
    CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 1);
    CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & idle_busy_interrupt_bits(), idle_busy_interrupt_bits());
    CHECK_EQ(m.gpu.writes_to(reg::kRlcCsibAddrLo).size(), 0);
    CHECK_EQ(m.gpu.writes_to(reg::kRlcSrmCntl).size(), 0);
    CHECK(m.time.total_delay_us() - before >= 150);
    // The order: RLC_CNTL off, the reset, RLC_CNTL on.
    const auto w = writes_of(m.gpu, {reg::kRlcCntl, reg::kGrbmSoftReset});
    CHECK_EQ(w.size(), 4);
    if (w.size() == 4) {
      CHECK(w[0].index == reg::kRlcCntl && w[0].value == 0);
      CHECK(w[1].index == reg::kGrbmSoftReset && w[1].value == 4);
      CHECK(w[2].index == reg::kGrbmSoftReset && w[2].value == 0);
      CHECK(w[3].index == reg::kRlcCntl && w[3].value == 1);
    }
  }
  {
    // Polaris 11: clear-state pointer, lists, SRM, timing; no jump table, no always-on mask.
    Machine m(Chip::Polaris11);
    m.gpu.poke(reg::kCpRbWptrPollCntl, 0x0000FFFF);
    m.gpu.poke(reg::kRlcPgDelay2, 0xFFFFFFFF);
    m.gpu.poke(reg::kRlcAutoPgCtrl, 0x1);
    CHECK(rlc_resume(m.access, config_of(Chip::Polaris11), lists.setup(0)) == GfxStatus::Done);
    CHECK_EQ(m.gpu.peek(reg::kRlcCsibAddrHi), 0xFF);
    CHECK_EQ(m.gpu.peek(reg::kRlcCsibAddrLo), 0x00001000);
    CHECK_EQ(m.gpu.peek(reg::kRlcCsibLength), clear_state_dwords());
    for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(m.gpu.aram(i), i + 1);
    CHECK_EQ(m.gpu.scratch(0x400), 0x11);
    CHECK_EQ(m.gpu.scratch(0x400 + 16), 0);   // the selector replaced by its index
    CHECK_EQ(m.gpu.scratch(0x480), 2);        // restore-list words / 2
    CHECK_EQ(m.gpu.scratch(0x500), 14);       // the block start
    CHECK_EQ(m.gpu.peek(reg::kRlcSrmIndexCntlAddr0), 0x1234);
    CHECK_EQ(m.gpu.peek(reg::kRlcSrmIndexCntlData0), 0x5);
    CHECK_EQ(m.gpu.peek(reg::kRlcSrmCntl) & 3, 3);   // AUTO_INCR_ADDR and SRM_ENABLE
    CHECK_EQ(m.gpu.peek(reg::kCpRbWptrPollCntl), 0x0060FFFF);
    CHECK_EQ(m.gpu.peek(reg::kRlcPgDelay), 0x10101010);
    CHECK_EQ(m.gpu.peek(reg::kRlcPgDelay2), 0xFFFF03FF);
    CHECK_EQ(m.gpu.peek(reg::kRlcAutoPgCtrl), 0x1u | (0x55F0u << 3));
    CHECK_EQ(m.gpu.writes_to(reg::kRlcJumpTableRestore).size(), 0);
    CHECK_EQ(m.gpu.writes_to(reg::kRlcPgAlwaysOnCuMask).size(), 0);
    CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 1);
    // The set-up lies between the reset and the start.
    const auto all = m.gpu.writes();
    uint64_t reset_end = 0, csib = 0, start = 0;
    for (uint64_t i = 0; i < all.size(); ++i) {
      if (all[i].index == reg::kGrbmSoftReset) reset_end = i;
      if (all[i].index == reg::kRlcCsibAddrHi) csib = i;
      if (all[i].index == reg::kRlcCntl) start = i;
    }
    CHECK(reset_end < csib && csib < start);
    // Without the lists: refused before anything is written.
    Machine n(Chip::Polaris11);
    RlcSetup missing = lists.setup(0);
    missing.rlc = nullptr;
    CHECK(rlc_resume(n.access, config_of(Chip::Polaris11), missing) == GfxStatus::BadConfig);
    missing = lists.setup(0);
    missing.clear_state_dwords = 0;
    CHECK(rlc_resume(n.access, config_of(Chip::Polaris11), missing) == GfxStatus::BadConfig);
    missing = lists.setup(0);
    missing.clear_state_address = 0xFF00001002ull;
    CHECK(rlc_resume(n.access, config_of(Chip::Polaris11), missing) == GfxStatus::BadConfig);
    missing = lists.setup(0);
    missing.format = missing.format.first(missing.format.size() - 1);
    CHECK(rlc_resume(n.access, config_of(Chip::Polaris11), missing) == GfxStatus::BadConfig);
    CHECK(n.gpu.writes().empty());
  }
  {
    // Carrizo: jump table and always-on mask; an APU does not enable the idle interrupts at the start.
    Machine m(Chip::Carrizo);
    GfxConfig c;
    CHECK(gfx_config(chip_info(Chip::Carrizo), nullptr, &c));
    CHECK(rlc_resume(m.access, c, lists.setup(0xFF00020000ull, 0x0303)) == GfxStatus::Done);
    CHECK_EQ(m.gpu.peek(reg::kRlcJumpTableRestore), 0xFF000200);
    CHECK_EQ(m.gpu.peek(reg::kRlcPgAlwaysOnCuMask), 0x0303);
    CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & idle_busy_interrupt_bits(), 0);
    const auto all = m.gpu.writes();
    uint64_t srm = 0, jt = 0, delay = 0, ao = 0;
    for (uint64_t i = 0; i < all.size(); ++i) {
      if (all[i].index == reg::kRlcSrmCntl) srm = i;
      if (all[i].index == reg::kRlcJumpTableRestore) jt = i;
      if (all[i].index == reg::kRlcPgDelay) delay = i;
      if (all[i].index == reg::kRlcPgAlwaysOnCuMask) ao = i;
    }
    CHECK(srm < jt && jt < delay && delay < ao);
    Machine n(Chip::Carrizo);
    CHECK(rlc_resume(n.access, c, lists.setup(0)) == GfxStatus::BadConfig);
    CHECK(rlc_resume(n.access, c, lists.setup(0x1080)) == GfxStatus::BadConfig);
    CHECK(n.gpu.writes().empty());
  }
  {
    // The SERDES never idle: the RLC is left stopped, nothing reset.
    Machine m(Chip::Polaris11);
    m.gpu.poke(reg::kRlcCntl, 1);
    m.gpu.cu_busy_stuck = true;
    CHECK(rlc_resume(m.access, config_of(Chip::Polaris11), lists.setup(0)) == GfxStatus::SerdesTimeout);
    CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 0);
    CHECK_EQ(m.gpu.writes_to(reg::kGrbmSoftReset).size(), 0);
    CHECK_EQ(m.gpu.writes_to(reg::kRlcCsibAddrHi).size(), 0);
  }
}

void test_jump_table() {
  std::vector<uint8_t> t[5];
  for (uint32_t i = 0; i < 5; ++i) t[i].assign(8 * (i + 1), static_cast<uint8_t>(0xA0 + i));
  ConstByteView views[5];
  for (uint32_t i = 0; i < 5; ++i) views[i] = ConstByteView(t[i].data(), t[i].size());
  std::vector<uint8_t> buffer(cp_jump_table_buffer_bytes(Chip::Carrizo), 0);
  CHECK(fill_cp_jump_table(Chip::Carrizo, ArrayView<const ConstByteView>(views, 5), ByteView(buffer.data(), buffer.size())) ==
        GfxStatus::Done);
  uint64_t offset = 0;
  for (uint32_t i = 0; i < 5; ++i) {
    for (uint64_t b = 0; b < t[i].size(); ++b) CHECK_EQ(buffer[offset + b], 0xA0 + i);
    offset += t[i].size();
  }
  CHECK_EQ(buffer[offset], 0);
  // Stoney has four tables.
  CHECK(fill_cp_jump_table(Chip::Stoney, ArrayView<const ConstByteView>(views, 5), ByteView(buffer.data(), buffer.size())) ==
        GfxStatus::BadConfig);
  CHECK(fill_cp_jump_table(Chip::Stoney, ArrayView<const ConstByteView>(views, 4), ByteView(buffer.data(), buffer.size())) ==
        GfxStatus::Done);
  CHECK(fill_cp_jump_table(Chip::Polaris10, ArrayView<const ConstByteView>(views, 4), ByteView(buffer.data(), buffer.size())) ==
        GfxStatus::BadConfig);
  // Too small, and a table that is not whole dwords: nothing written.
  std::vector<uint8_t> small(100, 0x55);
  CHECK(fill_cp_jump_table(Chip::Carrizo, ArrayView<const ConstByteView>(views, 5), ByteView(small.data(), small.size())) ==
        GfxStatus::TooSmall);
  for (const uint8_t b : small) CHECK_EQ(b, 0x55);
  views[2] = views[2].first(6);
  CHECK(fill_cp_jump_table(Chip::Carrizo, ArrayView<const ConstByteView>(views, 5), ByteView(buffer.data(), buffer.size())) ==
        GfxStatus::BadConfig);
}

void test_interrupts() {
  Machine m(Chip::Polaris10);
  set_gfx_interrupt(m.access, GfxInterrupt::GraphicsEndOfPipe, true);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0), 1u << 26);
  set_gfx_interrupt(m.access, GfxInterrupt::PrivilegedRegister, true);
  set_gfx_interrupt(m.access, GfxInterrupt::PrivilegedInstruction, true);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0), (1u << 26) | (1u << 23) | (1u << 22));
  set_gfx_interrupt(m.access, GfxInterrupt::GraphicsEndOfPipe, false);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0), (1u << 23) | (1u << 22));
  set_gfx_interrupt(m.access, GfxInterrupt::IdleBusy, true);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0), (1u << 23) | (1u << 22) | 0x003C0000);
  set_gfx_interrupt(m.access, GfxInterrupt::EccError, true);
  for (const uint32_t r : {reg::kCpIntCntl, reg::kCpIntCntlRing0, reg::kCpIntCntlRing1, reg::kCpIntCntlRing2, reg::kCpcIntCntl}) {
    CHECK_EQ(m.gpu.peek(r) & (1u << 14), 1u << 14);
  }
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(m.gpu.peek(reg::kCpMe1Pipe0IntCntl + i), 1u << 14);
  set_gfx_interrupt(m.access, GfxInterrupt::EccError, false);
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(m.gpu.peek(reg::kCpMe1Pipe0IntCntl + i), 0);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & (1u << 14), 0);
  m.gpu.poke(reg::kSqInterruptMsgCtrl, 1);
  set_gfx_interrupt(m.access, GfxInterrupt::Sq, true);
  CHECK_EQ(m.gpu.peek(reg::kSqInterruptMsgCtrl), 0);
  set_gfx_interrupt(m.access, GfxInterrupt::Sq, false);
  CHECK_EQ(m.gpu.peek(reg::kSqInterruptMsgCtrl), 1);
  // Compute pipes.
  CHECK_EQ(compute_pipe_int_cntl(1, 0), reg::kCpMe1Pipe0IntCntl);
  CHECK_EQ(compute_pipe_int_cntl(1, 3), reg::kCpMe1Pipe3IntCntl);
  CHECK_EQ(compute_pipe_int_cntl(2, 1), reg::kCpMe2Pipe1IntCntl);
  CHECK_EQ(compute_pipe_int_cntl(0, 0), 0);
  CHECK_EQ(compute_pipe_int_cntl(1, 4), 0);
  CHECK(set_compute_eop_interrupt(m.access, 1, 2, true));
  CHECK_EQ(m.gpu.peek(reg::kCpMe1Pipe2IntCntl), 1u << 26);
  CHECK(set_compute_eop_interrupt(m.access, 2, 3, true));
  CHECK_EQ(m.gpu.peek(reg::kCpMe2Pipe3IntCntl), 1u << 26);
  CHECK(set_compute_eop_interrupt(m.access, 1, 2, false));
  CHECK_EQ(m.gpu.peek(reg::kCpMe1Pipe2IntCntl), 0);
  m.gpu.clear_log();
  CHECK(!set_compute_eop_interrupt(m.access, 3, 0, true));
  CHECK(!set_compute_eop_interrupt(m.access, 1, 4, true));
  CHECK(m.gpu.writes().empty());
}

}  // namespace

int main() {
  test_limits();
  test_default_raster();
  test_harvest();
  test_render_backends();
  test_cu_bitmaps();
  test_constants_discrete();
  test_constants_apu();
  test_clear_state();
  test_rlc_stop_reset();
  test_rlc_resume();
  test_jump_table();
  test_interrupts();
  if (g_failed.load() != 0) {
    printf("AmdPolarisGfxTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisGfxTest: all passed\n");
  return 0;
}
