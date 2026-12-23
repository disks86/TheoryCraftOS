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

// Host test of the Navi 1x graphics-core constants (Navi1x.md 7.5) and the TCP harvest fix-up (7.7) against a register model with
// registers banked per SE/SA and per VMID: GB_ADDR_CONFIG decoding (and the Cyan Skillfish constant), the render-backend map of a full
// and of a harvested part, the tile-steering worked values of 7.5 (0x00122000, 0x00121000), the per-VMID apertures, the GDS clears and
// the debugger trap, the two TCP masks for every single fused-off WGP, and the failure paths (bad layouts write nothing).
#include <stdio.h>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// GB_ADDR_CONFIG fields: NUM_PIPES [2:0], PIPE_INTERLEAVE_SIZE [5:3], MAX_COMPRESSED_FRAGS [7:6], NUM_SHADER_ENGINES [20:19], NUM_RB_PER_SE [27:26].
constexpr uint32_t addr_config(uint32_t pipes, uint32_t interleave, uint32_t frags, uint32_t se, uint32_t rb) {
  return pipes | interleave << 3 | frags << 6 | se << 19 | rb << 26;
}

void bank_all(FakeAmdNavi1xDevice& d) {
  d.bank_by_instance(reg::gc::kCcRbBackendDisable);
  d.bank_by_instance(reg::gc::kGcUserRbBackendDisable);
  d.bank_by_instance(reg::gc::kCcGcShaderArrayConfig);
  d.bank_by_instance(reg::gc::kGcUserShaderArrayConfig);
  d.bank_by_instance(reg::gc::kUtcl1Utcl0InvreqDisable);
  d.bank_by_instance(reg::gc::kGcrdSaTargetsDisable);
}

void test_helpers() {
  CHECK(log2_ceil(0) == 0 && log2_ceil(1) == 0 && log2_ceil(2) == 1 && log2_ceil(3) == 2 && log2_ceil(4) == 2 && log2_ceil(5) == 3);
  CHECK(tile_steering_value(2, 2, 1, 4, 2) == 0x00122000u);   // full Navi 10 / Navi 12
  CHECK(tile_steering_value(1, 2, 1, 4, 2) == 0x00121000u);   // full Navi 14
  CHECK(tile_steering_value(2, 2, 1, 2, 2) == 0x00112000u);   // two backends per array
  const AddrConfig a = decode_addr_config(addr_config(4, 1, 3, 1, 2));
  CHECK(a.pipes == 16 && a.pipe_interleave_bytes == 512 && a.max_compressed_frags == 8 && a.shader_engines == 2 && a.rb_per_se == 4);
  const AddrConfig cs = decode_addr_config(kCyanSkillfishGbAddrConfig);
  // NUM_SHADER_ENGINES [20:19] of the constant is 2: the register field says four engines (see the status file's gap on Cyan Skillfish).
  CHECK(cs.pipes == 16 && cs.shader_engines == 4 && cs.rb_per_se == 1 && cs.max_compressed_frags == 2);
  CHECK(sc_fifo_sizes(Chip::kNavi10).hiz_tile == 0 && sc_fifo_sizes(Chip::kCyanSkillfish).hiz_tile == 0x30);
  CHECK(sc_fifo_sizes(Chip::kNavi14).earlyz_tile == 0x4C0 && sc_fifo_sizes(Chip::kNavi14).prim_backend == 0x100);
  GcLayout layout;
  CHECK(layout_from_gc_info(chip_info(Chip::kNavi10), &layout) && layout.sa_per_se == 2 && layout.cu_per_sa == 10 &&
        layout.sc_per_sa == 1 && layout.packers_per_sc == 2);
  CHECK(!layout_from_gc_info(chip_info(Chip::kCyanSkillfish), &layout) && layout.cu_per_sa == 0);
}

void test_full_navi10() {
  FakeAmdNavi1xDevice d;
  bank_all(d);
  // Navi 10: 2 SEs, 8 backends per SE (NUM_RB_PER_SE 3), no harvest.
  d.bar.poke(reg::gc::kGbAddrConfig, addr_config(4, 0, 3, 1, 3));
  d.bar.poke(kGrbmCntl, 0x00000018u);
  GcLayout layout;
  CHECK(layout_from_gc_info(chip_info(Chip::kNavi10), &layout));
  GcConfig config;
  CHECK(read_constants(d.gc, chip_info(Chip::kNavi10), layout, &config) == ConfigStatus::kOk);
  CHECK(d.bar.peek(kGrbmCntl) == 0xFFu);   // READ_TIMEOUT only
  CHECK(config.addr.shader_engines == 2 && config.addr.rb_per_se == 8);
  CHECK(config.rb_bitmap == 0xFFFFu && config.active_rbs == 16);
  CHECK(config.broadcast_active_rbs == 4 && config.tile_steering == 0x00122000u);
  CHECK(config.wgp_bitmap[0][0] == 0x1F && config.cu_bitmap[1][1] == 0x3FF && config.active_cus == 40);
  CHECK(d.bar.peek(reg::gc::kGrbmGfxIndex) == kGfxIndexBroadcast);
  CHECK(d.bar.wrote_in_order({{reg::gc::kGrbmGfxIndex, gfx_index_value(0, 0, kAll)}, {reg::gc::kGrbmGfxIndex, gfx_index_value(0, 1, kAll)},
                              {reg::gc::kGrbmGfxIndex, gfx_index_value(1, 0, kAll)}, {reg::gc::kGrbmGfxIndex, gfx_index_value(1, 1, kAll)}}));
}

void test_harvested_navi14() {
  FakeAmdNavi1xDevice d;
  bank_all(d);
  // Navi 14: 1 SE, 8 backends; SA 1 has backends 2 and 3 fused off and WGP 5 disabled by the user register.
  d.bar.poke(reg::gc::kGbAddrConfig, addr_config(3, 0, 3, 0, 3));
  d.set_banked(reg::gc::kCcRbBackendDisable, 0, 1, 0xC << 16);
  d.set_banked(reg::gc::kGcUserShaderArrayConfig, 0, 1, 1u << (16 + 5));
  GcLayout layout;
  CHECK(layout_from_gc_info(chip_info(Chip::kNavi14), &layout));
  GcConfig config;
  CHECK(read_constants(d.gc, chip_info(Chip::kNavi14), layout, &config) == ConfigStatus::kOk);
  CHECK(config.rb_bitmap == 0x3Fu && config.active_rbs == 6);
  CHECK(config.wgp_bitmap[0][0] == 0x3F && config.wgp_bitmap[0][1] == 0x1F && config.active_cus == 22);
  // The broadcast read sees the broadcast bank (no fuses): full Navi 14 value.
  CHECK(config.tile_steering == 0x00121000u);
}

void test_cyan_skillfish_and_bad_layouts() {
  FakeAmdNavi1xDevice d;
  bank_all(d);
  d.bar.poke(reg::gc::kGbAddrConfig, 0xFFFFFFFFu);   // must not be read
  GcLayout layout{1, 8, 1, 2};
  GcConfig config;
  CHECK(read_constants(d.gc, chip_info(Chip::kCyanSkillfish), layout, &config) == ConfigStatus::kOk);
  CHECK(d.bar.read_count(reg::gc::kGbAddrConfig) == 0 && config.addr.raw == kCyanSkillfishGbAddrConfig);
  CHECK(config.fifo.hiz_tile == 0x30);
  // Bad layouts write nothing.
  const GcLayout bad[] = {{0, 10, 1, 2}, {3, 10, 1, 2}, {2, 0, 1, 2}, {2, 34, 1, 2}, {2, 10, 0, 2}, {2, 10, 1, 0}};
  for (const GcLayout& b : bad) {
    FakeAmdNavi1xDevice e;
    e.bar.poke(reg::gc::kGbAddrConfig, addr_config(4, 0, 3, 1, 3));
    CHECK(read_constants(e.gc, chip_info(Chip::kNavi10), b, &config) == ConfigStatus::kBadLayout);
    CHECK(e.bar.write_count() == 0);
  }
  // A dead device reads GB_ADDR_CONFIG as all-ones: 8 SEs exceed the map.
  FakeAmdNavi1xDevice dead;
  dead.bar.set_dead(true);
  CHECK(layout_from_gc_info(chip_info(Chip::kNavi10), &layout));
  CHECK(read_constants(dead.gc, chip_info(Chip::kNavi10), layout, &config) == ConfigStatus::kBadLayout);
  CHECK(dead.bar.write_count() == 0);
}

void test_vmids() {
  FakeAmdNavi1xDevice d;
  d.bank_by_vmid(reg::gc::kShMemConfig);
  d.bank_by_vmid(reg::gc::kShMemBases);
  d.bar.poke(kDbRingControl, 0x6);
  program_vmid_apertures(d.gc);
  CHECK(d.bar.peek(kDbRingControl) == 0x5);
  uint32_t value = 0;
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    CHECK(d.vmid_written(reg::gc::kShMemConfig, vmid, &value) && value == kShMemConfig);
    const bool has_bases = d.vmid_written(reg::gc::kShMemBases, vmid, &value);
    CHECK(has_bases == (vmid != 0));
    if (vmid >= 1 && vmid < 8) CHECK(value == kShMemBasesGraphics);
    if (vmid >= 8) CHECK(value == kShMemBasesCompute);
  }
  CHECK(d.bar.peek(reg::gc::kGrbmGfxCntl) == 0);
  CHECK(d.bar.writes_to(reg::gc::kSpiGdbgTrapConfig) == std::vector<uint64_t>({0xFF008000u}));
  CHECK(d.bar.writes_to(reg::gc::kSpiGdbgTrapMask) == std::vector<uint64_t>({0}));
  // GDS clears: VMID 0 untouched, 1-15 cleared (8-15 twice, step 7 and step 8).
  CHECK(d.bar.writes_to(reg::gc::kGdsVmid0Base).empty() && d.bar.writes_to(reg::gc::kGdsOaVmid0).empty());
  CHECK(d.bar.writes_to(reg::gc::kGdsVmid0Base + 8).size() == 1 && d.bar.writes_to(reg::gc::kGdsVmid0Size + 8).size() == 1);
  CHECK(d.bar.writes_to(reg::gc::kGdsVmid0Base + 8 * 15).size() == 2 && d.bar.writes_to(reg::gc::kGdsGwsVmid0 + 4 * 15).size() == 2);
  CHECK(d.bar.writes_to(reg::gc::kGdsOaVmid0 + 4 * 15).size() == 2);
  CHECK(d.bar.violations().empty());
}

void test_tcp_masks() {
  // W = 5 (Navi 10): WGP 0 off.
  TcpMasks m = tcp_harvest_masks(0x1E, 5);
  CHECK(m.refill == (0x3u | 1u << 10) && m.invalidate == (0x3u | 0x3u << 10));
  // Every single fused-off WGP for W = 5 and W = 6.
  for (uint32_t w : {5u, 6u}) {
    for (uint32_t k = 0; k < w; ++k) {
      const uint32_t active = ((1u << w) - 1) & ~(1u << k);
      m = tcp_harvest_masks(active, w);
      CHECK(m.refill == (3u << (2 * k) | 1u << (2 * w + k)));
      CHECK(m.invalidate == (3u << (2 * k) | 3u << (2 * (w + k))));
    }
    CHECK(tcp_harvest_masks((1u << w) - 1, w).refill == 0);
  }
  // Register values: the bits at and above 4W / 3W are kept.
  CHECK(tcp_invreq_value(0xFFFFFFFFu, 0, 5) == 0xFFF00000u);
  CHECK(tcp_targets_value(0xFFFFFFFFu, 0x3, 5) == 0xFFFF8003u);
}

void test_tcp_apply() {
  FakeAmdNavi1xDevice d;
  bank_all(d);
  d.set_banked(reg::gc::kCcGcShaderArrayConfig, 1, 0, 1u << (16 + 2));   // SE 1 SA 0: WGP 2 off
  d.set_banked(reg::gc::kUtcl1Utcl0InvreqDisable, 1, 0, 0xFFF00000u);
  GcLayout layout;
  CHECK(layout_from_gc_info(chip_info(Chip::kNavi10), &layout));
  CHECK(apply_tcp_harvest(d.gc, chip_info(Chip::kNavi10), layout, 2) == ConfigStatus::kOk);
  CHECK(d.banked_value(reg::gc::kUtcl1Utcl0InvreqDisable, 1, 0) == (0xFFF00000u | 0x3u << 4 | 0x3u << 14));
  CHECK(d.banked_value(reg::gc::kGcrdSaTargetsDisable, 1, 0) == (0x3u << 4 | 1u << 12));
  CHECK(d.banked_value(reg::gc::kGcrdSaTargetsDisable, 0, 0) == 0 && d.banked_value(reg::gc::kGcrdSaTargetsDisable, 1, 1) == 0);
  CHECK(d.bar.peek(reg::gc::kGrbmGfxIndex) == kGfxIndexBroadcast);
  // Cyan Skillfish: nothing.
  FakeAmdNavi1xDevice c;
  CHECK(apply_tcp_harvest(c.gc, chip_info(Chip::kCyanSkillfish), GcLayout{1, 8, 1, 2}, 1) == ConfigStatus::kOk && c.bar.write_count() == 0);
  // W = 7 does not fit 4W + 5 bits; zero SEs; too many SEs.
  CHECK(apply_tcp_harvest(c.gc, chip_info(Chip::kNavi10), GcLayout{2, 14, 1, 2}, 2) == ConfigStatus::kBadLayout);
  CHECK(apply_tcp_harvest(c.gc, chip_info(Chip::kNavi10), layout, 0) == ConfigStatus::kBadLayout);
  CHECK(apply_tcp_harvest(c.gc, chip_info(Chip::kNavi10), layout, 5) == ConfigStatus::kBadLayout);
  CHECK(c.bar.write_count() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_full_navi10();
  test_harvested_navi14();
  test_cyan_skillfish_and_bad_layouts();
  test_vmids();
  test_tcp_masks();
  test_tcp_apply();
  if (g_failed != 0) {
    printf("AmdNavi1xConfigTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xConfigTest: all passed\n");
  return 0;
}
