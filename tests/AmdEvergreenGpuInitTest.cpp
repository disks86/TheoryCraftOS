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

// `gpu_init` (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.5, both paths), the backend remap and its examples, the tile_config
// word, the fuse straps (5.3) and the PCIe maximum read request fix (7.2), against register models.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGpuInit.hpp"

using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

class FakePcie final : public IAmdEvergreenPcieCapability {
 public:
  bool max_read_request(uint32_t* bytes) override {
    if (!readable) return false;
    *bytes = value;
    return true;
  }
  bool set_max_read_request(uint32_t bytes) override {
    ++sets;
    if (!writable) return false;
    value = bytes;
    return true;
  }
  uint32_t value = 128;
  uint32_t sets = 0;
  bool readable = true, writable = true;
};

void remap() {
  uint32_t map = 0;
  CHECK(remap_backends(3, 8, 0, &map) && map == 0x76543210);   // the document's two examples
  CHECK(remap_backends(3, 4, 0, &map) && map == 0x33221100);
  CHECK(remap_backends(3, 8, 0x01, &map) && map == 0x77654321);   // backend 0 off: 7 usable, one pipe left over goes to the first
  CHECK(remap_backends(1, 1, 0, &map) && map == 0x00);
  CHECK(remap_backends(2, 2, 0, &map) && map == 0x1100);
  CHECK(remap_backends(2, 2, 0x2, &map) && map == 0x0000);   // backend 1 off: backend 0 takes all four pipes
  // D' would be all ones: D itself is used.
  CHECK(remap_backends(3, 1, 0x01, &map) && map == 0x00000000);
  // Preconditions.
  map = 0xDEAD;
  CHECK(!remap_backends(1, 4, 0, &map));    // 4 usable, 2 pipes
  CHECK(!remap_backends(3, 0, 0, &map));
  CHECK(!remap_backends(3, 9, 0, &map));
  CHECK(!remap_backends(4, 8, 0, &map));
  CHECK(!remap_backends(3, 8, 0xFF, &map)); // nothing usable
  CHECK(map == 0xDEAD);
}

void words() {
  CHECK(fuse_disabled_backends(0xFFFFFFF3, 0x5FFFFFFF) == 0x35);
  CHECK(fuse_disabled_backends(0, 0) == 0);
  // EG: pipes from max_tile_pipes (Cypress 8 -> 3), banks from NOOFBANK, group 0, row size from bits 29:28.
  CHECK(evergreen_tile_config(chip(0x6898), 1, 0x02011003) == 0x0013);
  CHECK(evergreen_tile_config(chip(0x6898), 2, 0x22011003) == 0x2023);
  CHECK(evergreen_tile_config(chip(0x6898), 3, 0) == 0x0023);
  CHECK(evergreen_tile_config(chip(0x68E8), 0, 0x02010001) == 0x0001);   // Cedar: 2 pipes
  CHECK(evergreen_tile_config(chip(0x9802), 0, 0x02010001) == 0x0011);   // Palm: IGP, always 8 banks
  // Cayman: pipes from bits 2:0, group from bits 6:4, Aruba always 8 banks.
  CHECK(cayman_tile_config(chip(0x6718), 2, 0x02011003) == 0x0023);
  CHECK(cayman_tile_config(chip(0x6718), 0, 0x32011013) == 0x3103);
  CHECK(cayman_tile_config(chip(0x9900), 0, 0x12010001) == 0x1011);
}

void read_request() {
  FakePcie pcie;
  pcie.value = 128;
  CHECK(fix_max_read_request(pcie) && pcie.value == 512);
  pcie.value = 256;
  pcie.sets = 0;
  CHECK(fix_max_read_request(pcie) && pcie.value == 256 && pcie.sets == 0);
  pcie.value = 4096;
  CHECK(fix_max_read_request(pcie) && pcie.value == 4096 && pcie.sets == 0);
  pcie.value = 8192;
  CHECK(fix_max_read_request(pcie) && pcie.value == 512);
  pcie.value = 16384;
  CHECK(fix_max_read_request(pcie) && pcie.value == 512);
  pcie.readable = false;
  CHECK(!fix_max_read_request(pcie));
  pcie.readable = true;
  pcie.writable = false;
  pcie.value = 128;
  CHECK(!fix_max_read_request(pcie));
}

void cypress() {
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x6898));
  gpu.rcu.set(0x204, 0x1);          // strap 4: backend 4 off
  gpu.rcu.set(0x203, 0x20000000);   // strap 3: backend 1 off
  gpu.set_simd_config(0, 0x00010000);   // SE 0: SIMD 0 fused off
  gpu.mmio.poke(0x2760, 1);
  gpu.mmio.poke(0x8C00, 0xFF000000);
  gpu.mmio.poke(0x8E2C, 0x1234);
  gpu.mmio.poke(0x2C00, 0x77);
  FakePcie pcie;
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, &pcie, &t));
  CHECK(pcie.value == 512);
  CHECK(t.disabled_rb_mask == 0x12);
  CHECK(t.active_simds == 19);
  CHECK(t.tile_config == 0x0013);
  // Remap of 8 backends, 8 pipes, 0x12 disabled: 6 usable, ratio 1, two left over: 7,7,6,6,5,3,2,0.
  CHECK(t.backend_map == 0x77665320 && gpu.mmio.peek(0x98FC) == 0x77665320);
  for (const uint32_t r : {0x98F8u, 0x0BD4u, 0x2F48u, 0xD0B8u, 0xEF4Cu, 0xEF50u, 0xEF54u}) CHECK(gpu.mmio.peek(r) == 0x02011003);
  CHECK(gpu.mmio.peek(0x8000) == 0xFF && gpu.mmio.peek(0x0EA0) == 1 && gpu.mmio.peek(0x0EA8) == 1);
  for (const uint32_t r : {0x3F90u, 0x9148u, 0x3F94u, 0x914Cu}) CHECK(gpu.mmio.writes_to(r).size() == 1 && gpu.mmio.peek(r) == 0);
  CHECK(gpu.mmio.peek(0x8760) == (0x16u | (0x2Bu << 8)));
  CHECK(gpu.mmio.peek(0x8764) == 0x30);
  CHECK(gpu.mmio.peek(0x9508) == ((1u << 1) | (1u << 24) | (1u << 25) | (1u << 26)));
  CHECK((gpu.mmio.peek(0x9058) & (1u << 16)) != 0);
  CHECK(((gpu.mmio.peek(0xA020) >> 1) & 0x1FF) == 4);
  CHECK(gpu.mmio.peek(0xA008) == 0x00010000);
  CHECK(gpu.mmio.peek(0x900C) == ((256 / 4 - 1) | ((64 / 4 - 1) << 8) | ((192 / 4 - 1) << 16)));
  CHECK(gpu.mmio.peek(0x8BCC) == (0x100u | (0x30u << 12) | (0x130u << 20)));
  CHECK(gpu.mmio.peek(0x8974) == 1 && gpu.mmio.peek(0x913C) == 4);
  CHECK(gpu.mmio.peek(0x8CF0) == (32u | (4u << 8) | (0xE0u << 16) | (8u << 24)));
  // SQ_CONFIG: the priority fields replaced, VC_ENABLE and EXPORT_SRC_C on.
  CHECK(gpu.mmio.peek(0x8C00) == (1u | 2u | (0u << 24) | (1u << 26) | (2u << 28) | (3u << 30)));
  // GPRs of 248: PS 93, VS 46, GS 31, ES 31, HS 23, LS 23; 4 clause temps.
  CHECK(gpu.mmio.peek(0x8C04) == (93u | (46u << 16) | (4u << 28)));
  CHECK(gpu.mmio.peek(0x8C08) == (31u | (31u << 16)));
  CHECK(gpu.mmio.peek(0x8C0C) == (23u | (23u << 16)));
  // Threads: PS 128, others ((248 - 128) / 6 / 8) * 8 = 16. Stack 512 / 6 = 85.
  CHECK(gpu.mmio.peek(0x8C18) == (128u | (16u << 8) | (16u << 16) | (16u << 24)));
  CHECK(gpu.mmio.peek(0x8C1C) == (16u | (16u << 8)));
  CHECK(gpu.mmio.peek(0x8C20) == (85u | (85u << 16)) && gpu.mmio.peek(0x8C28) == (85u | (85u << 16)));
  CHECK(gpu.mmio.writes_to(0x8E2C).size() == 1 && gpu.mmio.peek(0x8E2C) == 0x1234);
  CHECK(gpu.mmio.peek(0x8B24) == (4095u | (255u << 16)));
  CHECK(gpu.mmio.peek(0x88C4) == (2u | (3u << 6)));
  CHECK(gpu.mmio.peek(0x88D4) == 16 && gpu.mmio.peek(0x28C58) == 14 && gpu.mmio.peek(0x28C5C) == 16);
  CHECK(gpu.mmio.writes_to(0x28E78).size() == 1 && gpu.mmio.writes_to(0x28C9C).size() == 1);
  CHECK(gpu.mmio.writes_to(0x281FC).size() == 1 && gpu.mmio.writes_to(0x28F80).size() == 1 && gpu.mmio.writes_to(0x28200).empty());
  CHECK((gpu.mmio.peek(0x2F4C) & 1) != 0);
  CHECK(gpu.mmio.writes_to(0x2C00).size() == 1 && gpu.mmio.peek(0x2C00) == 0x77);
  CHECK(gpu.mmio.peek(0x8A14) == (1u | (3u << 1)));
  CHECK(gpu.time.total_delay_us() >= 50);
  // HDP surfaces cleared on the Evergreen path; broadcast restored at the end of the SE walk.
  CHECK(gpu.mmio.writes_to(0x2C14).size() == 1);
  CHECK(gpu.mmio.peek(0x802C) == 0xC0000000 && gpu.mmio.peek(0x3FC4) == 0xC0000000);
  CHECK(gpu.mmio.writes_to(0x98F4).empty() && gpu.mmio.read_count(0x98F4) == 0);   // Evergreen discrete: fuses, not CC_RB
  CHECK(gpu.mmio.writes_to(0x9150).empty());
}

void cedar_no_vertex_cache() {
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x68E8));
  gpu.mmio.poke(0x8C00, 0x00000001);
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  CHECK((gpu.mmio.peek(0x8C00) & 1) == 0);
  CHECK((gpu.mmio.peek(0x88C4) & 3) == 1);
  // Cedar: PS 96 threads, others ((192 - 96) / 6 / 8) * 8 = 16; one backend, 2 pipes: map 0x00.
  CHECK((gpu.mmio.peek(0x8C18) & 0xFF) == 96 && ((gpu.mmio.peek(0x8C18) >> 8) & 0xFF) == 16);
  CHECK(t.backend_map == 0 && t.active_simds == 2);
  CHECK(gpu.mmio.peek(0x8CF0) == (16u | (4u << 8) | (0xE0u << 16) | (8u << 24)));
}

void all_disabled_rule() {
  // Juniper (4 backends): straps saying all four are off are read as "none off".
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x68B8));
  gpu.rcu.set(0x204, 0);
  gpu.rcu.set(0x203, 0xF0000000);
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  CHECK(t.disabled_rb_mask == 0);
  CHECK(t.backend_map == 0x3210);   // 4 pipes, 4 backends
}

void barts_se_walk() {
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x6738));
  gpu.set_rb_disable(1, 0x00010000);   // SE 1: its backend 0 off
  gpu.set_rb_disable(0, 0x00020000);   // SE 0: its backend 1 off
  gpu.set_simd_config(1, 0xFFFF0000);  // SE 1: every SIMD fused
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  CHECK(t.disabled_rb_mask == 0x12);   // SE 1's bits shifted up by 4
  CHECK(t.active_simds == 7);
  // SE selection order: the RB walk from SE 1 down, then the SIMD walk up, then broadcast.
  const auto sel = gpu.mmio.writes_to(0x802C);
  CHECK(sel.size() == 5);
  if (sel.size() == 5) {
    CHECK(sel[0] == ((1u << 30) | (1u << 16)) && sel[1] == (1u << 30) && sel[2] == (1u << 30) && sel[3] == ((1u << 30) | (1u << 16)));
    CHECK(sel[4] == 0xC0000000);
  }
  CHECK(gpu.mmio.writes_to(0x3FC4).size() == 5);
  CHECK(gpu.mmio.writes_to(0xA008).empty());   // SMX_SAR_CTL0 only up to Sumo2
  CHECK(gpu.rcu.writes(0x204) == 0 && gpu.mmio.writes_to(0x100).empty());
}

void igp_maps() {
  {  // Palm: one backend, EG rule: 0x11111111 when (disabled & 3) == 1. With a single backend the all-disabled rule (step 5) has
     // already cleared bit 0 whenever it was set, so the map is 0 on every Palm and Sumo2 (as in the driver the document describes).
    drivertest::FakeAmdEvergreenGpu gpu(chip(0x9802));
    gpu.set_rb_disable(0, 0x00010000);
    GpuTopology t;
    CHECK(gpu_init(gpu.hw, nullptr, &t));
    CHECK(t.disabled_rb_mask == 0 && t.backend_map == 0);
    CHECK(gpu.mmio.read_count(0x2768) == 1 && gpu.mmio.read_count(0x2760) == 0);   // FUS_MC_ARB_RAMCFG
  }
  {
    drivertest::FakeAmdEvergreenGpu gpu(chip(0x9802));
    GpuTopology t;
    CHECK(gpu_init(gpu.hw, nullptr, &t));
    CHECK(t.backend_map == 0);
  }
  {  // Aruba with one backend: the rule inverted (0 when (disabled & 3) == 2).
    drivertest::FakeAmdEvergreenGpu gpu(chip(0x9992));
    gpu.set_rb_disable(0, 0x00020000);
    GpuTopology t;
    CHECK(gpu_init(gpu.hw, nullptr, &t));
    CHECK(t.backend_map == 0);
  }
  {
    drivertest::FakeAmdEvergreenGpu gpu(chip(0x9992));
    GpuTopology t;
    CHECK(gpu_init(gpu.hw, nullptr, &t));
    CHECK(t.backend_map == 0x11111111);
  }
}

void cayman() {
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x6718));
  gpu.mmio.poke(0x9150, 0x00000005);
  gpu.mmio.poke(0x2760, 2);
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  CHECK(t.num_tile_pipes == 8 && t.mem_max_burst_bytes == 256 && t.shader_engines == 2 && t.num_gpus == 1);
  CHECK(t.multi_gpu_tile_size == 4 && t.mem_row_size_kb == 1);
  CHECK(t.tile_config == 0x0023);
  CHECK(t.active_simds == 24);
  CHECK(t.backend_map == 0x76543210);   // 2 SEs x 4 backends, 8 pipes
  for (const uint32_t r : {0x3F90u, 0x9148u, 0x3F94u, 0x914Cu}) CHECK(gpu.mmio.peek(r) == 0xFF000000);
  const auto sm = gpu.mmio.writes_to(0x9150);
  CHECK(sm.size() == 17);
  if (sm.size() == 17) CHECK(sm[0] == (5u | (1u << 21)) && sm[15] == (5u | (1u << 21)) && sm[16] == 5);
  CHECK(gpu.mmio.peek(0x8764) == (0x30u | (0x60u << 8)));
  CHECK(gpu.mmio.peek(0x913C) == (4u | (1u << 8)));
  CHECK(gpu.mmio.peek(0x9508) == (1u << 1));
  CHECK(gpu.mmio.peek(0x8C04) == (4u << 28));
  CHECK(gpu.mmio.peek(0x8C00) == (1u | 2u | (1u << 6)));
  CHECK(gpu.mmio.peek(0x8D8C) == (1u << 8));
  CHECK((gpu.mmio.peek(0x88C4) & 3) == 2);
  for (const uint32_t r : {0x89B4u, 0x8E10u, 0x8E18u, 0x8C50u, 0x8C58u, 0x8C60u, 0x8C68u}) CHECK(gpu.mmio.writes_to(r).size() == 1);
  CHECK(gpu.mmio.writes_to(0x8C18).empty() && gpu.mmio.writes_to(0x8C20).empty() && gpu.mmio.writes_to(0x8C08).empty());
  CHECK(gpu.mmio.writes_to(0x2C14).empty());   // the HDP surfaces are not cleared again on the Cayman path
  CHECK(gpu.mmio.writes_to(0xA008).empty());
  CHECK(gpu.cg.writes(0) == 0);
}

void aruba() {
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x9900));
  gpu.cg.set(0, 0xFFFFFFFF);
  gpu.cg.set(1, 0xFFFFFFFF);
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  CHECK(gpu.cg.get(0) == (0xFFFFFFFFu & ~0x00380000u));
  CHECK(gpu.cg.get(1) == (0xFFFFFFFFu & ~0x0E000000u));
  for (const uint32_t r : {0x3F90u, 0x9148u}) CHECK(gpu.mmio.peek(r) == 0xFFFC0000);   // 2 TCCs
  CHECK(t.tile_config == 0x1011 && t.active_simds == 6);
  CHECK(t.backend_map == 0x10);   // two backends, 2 pipes
}

void write_order() {
  // Step 8's map is computed before step 7 writes anything (so a refused remap leaves the address configuration untouched), and the
  // map is written after GB_ADDR_CONFIG.
  drivertest::FakeAmdEvergreenGpu gpu(chip(0x6898));
  GpuTopology t;
  CHECK(gpu_init(gpu.hw, nullptr, &t));
  const auto writes = gpu.mmio.writes();
  uint64_t gb = 0, map = 0;
  for (uint64_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x98F8 && gb == 0) gb = i + 1;
    if (writes[i].offset == 0x98FC && map == 0) map = i + 1;
  }
  CHECK(gb != 0 && map != 0 && gb < map);
}

}  // namespace

int main() {
  remap();
  words();
  read_request();
  cypress();
  cedar_no_vertex_cache();
  all_disabled_rule();
  barts_se_walk();
  igp_maps();
  cayman();
  aruba();
  write_order();
  if (g_failed) {
    printf("AmdEvergreenGpuInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenGpuInitTest: all passed\n");
  return 0;
}
