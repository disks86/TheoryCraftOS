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

// Local and stolen memory (Xe2Xe3.md 9.1, 7.1 steps 6 and 15) against register values written from the document, with every
// failure path and bit flips of the inputs.
#include <stdio.h>
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class FakeSteered final : public IXe2SteeredRead {
 public:
  explicit FakeSteered(drivertest::RegisterModel& regs) : regs_(regs) {}
  uint32_t read_steered(Gt gt, uint32_t offset) override {
    ++reads;
    last_gt = gt;
    return static_cast<uint32_t>(regs_.read(gt_offset(gt, offset), 4));
  }
  uint32_t reads = 0;
  Gt last_gt = Gt::Media;

 private:
  drivertest::RegisterModel& regs_;
};

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

uint32_t tile_range(uint32_t offset_gib, uint32_t size_gib) { return (offset_gib << 1) | (size_gib << 8); }

void poke64(drivertest::RegisterModel& regs, uint32_t offset, uint64_t value) {
  regs.poke(offset, static_cast<uint32_t>(value));
  regs.poke(offset + 4, static_cast<uint32_t>(value >> 32));
}

// A 12 GiB Battlemage: one node of the flat-CCS range per node; two nodes.
void battlemage(FakeIntelXe2Device& dev) {
  dev.regs.poke(0x101010, 1u << 7);                 // GU_CNTL: local memory initialised
  dev.regs.poke(0x1083A0, tile_range(0, 12));
  dev.regs.poke(0x9118, 0x3u << 16);                // two nodes
  // CCS base per node 0x17C000000 / 2 ... choose base = 11.75 GiB = 0x2F0000000; per node 0x178000000.
  dev.regs.poke(0x8800, 0x78000000u | 1u);          // lower: address bits 31:6 and the enable bit
  dev.regs.poke(0x8804, 0x1);                       // upper: bits 39:32
  poke64(dev.regs, 0x108100, 0x2FC000000ull);       // GSMBASE: 11.9375 GiB
}

void test_local_memory() {
  FakeIntelXe2Device dev;
  battlemage(dev);
  IntelXe2Mmio mmio(dev.regs, false);
  FakeSteered steered(dev.regs);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  Xe2LocalMemory m;
  CHECK(probe_local_memory(mmio, steered, bmg, 0, 16ull << 30, &m) == MemoryStatus::Ok);
  CHECK(m.tile_offset == 0 && m.tile_size == 12 * kGiB && m.flat_ccs);
  CHECK(m.flat_ccs_base == 0x2F0000000ull && m.usable_size == 0x2F0000000ull);
  CHECK(!m.small_bar && m.cpu_visible_size == m.usable_size);
  CHECK(steered.reads == 2 && steered.last_gt == Gt::Primary);

  // Small BAR: 256 MiB.
  CHECK(probe_local_memory(mmio, steered, bmg, 0, 256 * kMiB, &m) == MemoryStatus::Ok);
  CHECK(m.small_bar && m.cpu_visible_size == 256 * kMiB);

  // The firmware disabled flat CCS: the usable size runs to GSMBASE, and the upper word is not read.
  dev.regs.poke(0x8800, 0x78000000u);
  steered.reads = 0;
  CHECK(probe_local_memory(mmio, steered, bmg, 0, 16ull << 30, &m) == MemoryStatus::Ok);
  CHECK(!m.flat_ccs && m.usable_size == 0x2FC000000ull && steered.reads == 1);

  // Memory not trained, a dead device.
  dev.regs.poke(0x101010, 0);
  Xe2LocalMemory untouched;
  untouched.tile_size = 77;
  CHECK(probe_local_memory(mmio, steered, bmg, 0, 16ull << 30, &untouched) == MemoryStatus::NotInitialised);
  CHECK(untouched.tile_size == 77);
  CHECK(!local_memory_initialised(mmio));
  dev.regs.set_dead(true);
  CHECK(probe_local_memory(mmio, steered, bmg, 0, 16ull << 30, &untouched) == MemoryStatus::Dead);
  CHECK(!local_memory_initialised(mmio));
  CHECK(untouched.tile_size == 77);
}

void test_local_memory_rules() {
  LocalMemoryInputs in;
  in.tile_addr_range = tile_range(0, 12);
  in.platform_flat_ccs = true;
  in.ccs_lower = 0x78000000u | 1u | 0x3Eu;     // bits 5:1 are not address bits
  in.ccs_upper = 0xFFFFFF01u;                  // only bits 7:0 count
  in.node_mask = 0x3;
  in.gsmbase = 0x2FC000000ull;
  in.bar2_size = 16ull << 30;
  Xe2LocalMemory m;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::Ok && m.flat_ccs_base == 0x2F0000000ull);
  // Rounded down to 4 KiB: lower bits 11:6 set.
  in.ccs_lower = 0x78000FC1u;
  in.node_mask = 0x1;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::Ok && m.flat_ccs_base == 0x178000000ull + 0);
  CHECK((m.flat_ccs_base & 0xFFF) == 0);
  // The CCS area (12 GiB / 512 = 24 MiB) must end at or below GSMBASE.
  in.ccs_lower = 0x78000001u;
  in.node_mask = 0x3;
  in.gsmbase = 0x2F0000000ull + 24 * kMiB;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::Ok);
  in.gsmbase = 0x2F0000000ull + 24 * kMiB - 4096;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::FirmwareError);
  in.gsmbase = 0x100000000ull;   // below the CCS base
  CHECK(compute_local_memory(in, &m) == MemoryStatus::FirmwareError);
  // CCS base beyond the tile, or at its very start.
  in.gsmbase = ~uint64_t{0};
  in.node_mask = 0xFFFF;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::FirmwareError);
  in.ccs_lower = 1;
  in.ccs_upper = 0;
  CHECK(compute_local_memory(in, &m) == MemoryStatus::FirmwareError);
  // Empty tile.
  in.tile_addr_range = tile_range(4, 0);
  CHECK(compute_local_memory(in, &m) == MemoryStatus::BadTileRange);
  // Crescent Island: no flat CCS, usable = GSMBASE - tile offset.
  LocalMemoryInputs cri;
  cri.tile_addr_range = tile_range(2, 30);
  cri.gsmbase = 31 * kGiB;
  cri.bar2_size = 64 * kGiB;
  CHECK(compute_local_memory(cri, &m) == MemoryStatus::Ok && !m.flat_ccs && m.tile_offset == 2 * kGiB);
  CHECK(m.usable_size == 29 * kGiB);
  cri.gsmbase = 2 * kGiB;
  CHECK(compute_local_memory(cri, &m) == MemoryStatus::FirmwareError);

  // Bit flips of every input word never crash and never report a usable size past the tile.
  LocalMemoryInputs base = in;
  base.tile_addr_range = tile_range(0, 12);
  base.ccs_lower = 0x78000001u;
  base.ccs_upper = 1;
  base.node_mask = 3;
  base.gsmbase = 0x2FC000000ull;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    for (int which = 0; which < 4; ++which) {
      LocalMemoryInputs flipped = base;
      if (which == 0) flipped.tile_addr_range ^= 1u << bit;
      if (which == 1) flipped.ccs_lower ^= 1u << bit;
      if (which == 2) flipped.ccs_upper ^= 1u << bit;
      if (which == 3) flipped.gsmbase ^= uint64_t{1} << (bit + 8);
      Xe2LocalMemory r;
      if (compute_local_memory(flipped, &r) == MemoryStatus::Ok) {
        CHECK(r.usable_size <= r.tile_size && r.usable_size > 0 && r.cpu_visible_size <= r.usable_size);
      }
    }
  }
}

void test_wopcm_and_ggc_codes() {
  uint64_t bytes = 0;
  const uint64_t want[] = {1, 2, 4, 8, 0, 16, 32, 0};
  for (uint32_t code = 0; code < 8; ++code) {
    const bool ok = decode_wopcm_size(code, &bytes);
    CHECK(ok == (want[code] != 0));
    if (ok) CHECK(bytes == want[code] * kMiB);
  }
  CHECK(decode_ggc_stolen_size(0) == 0 && decode_ggc_stolen_size(1) == 32 * kMiB && decode_ggc_stolen_size(4) == 128 * kMiB);
  CHECK(decode_ggc_stolen_size(5) == 0 && decode_ggc_stolen_size(0xEF) == 0);
  CHECK(decode_ggc_stolen_size(0xF0) == 4 * kMiB && decode_ggc_stolen_size(0xFE) == 60 * kMiB && decode_ggc_stolen_size(0xFF) == 0);
}

void test_stolen_discrete() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  Xe2LocalMemory local;
  local.tile_offset = 0;
  local.tile_size = 12 * kGiB;
  // DSM at 12 GiB - 64 MiB (+ low bits that are not address bits), WOPCM code 3 (8 MiB).
  poke64(dev.regs, 0x1080C0, (12 * kGiB - 64 * kMiB) | 0xFFFFF);
  poke64(dev.regs, 0x1082C0, (3u << 7) | 0xFFFF0000'0000007Full);
  Xe2Stolen s;
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &s) == MemoryStatus::Ok);
  CHECK(s.base == 12 * kGiB - 64 * kMiB && s.wopcm_size == 8 * kMiB && s.size == 56 * kMiB);
  CHECK(s.cpu_visible && s.bar2_offset == s.base);
  // Small BAR: GPU-only.
  CHECK(probe_stolen_discrete(mmio, local, 256 * kMiB, &s) == MemoryStatus::Ok && !s.cpu_visible);
  // Platform-reserved bytes at the end: rounded down to 1 MiB.
  local.tile_size = 12 * kGiB - 12 * 1024;
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &s) == MemoryStatus::Ok && s.size == 55 * kMiB);
  local.tile_size = 12 * kGiB;
  // Failures.
  Xe2Stolen untouched;
  untouched.size = 9;
  poke64(dev.regs, 0x1082C0, 4u << 7);
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::BadWopcm);
  poke64(dev.regs, 0x1082C0, 3u << 7);
  poke64(dev.regs, 0x1080C0, 13 * kGiB);
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::BadStolenBase);
  poke64(dev.regs, 0x1080C0, 12 * kGiB - 4 * kMiB);   // the 8 MiB WOPCM does not fit
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::BadStolenBase);
  local.tile_offset = 1 * kGiB;
  poke64(dev.regs, 0x1080C0, 512 * kMiB);              // below the tile
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::BadStolenBase);
  local.tile_offset = 0;
  poke64(dev.regs, 0x1080C0, 12 * kGiB - 8 * kMiB);   // exactly the WOPCM: nothing left
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::NoStolen);
  dev.regs.set_dead(true);
  CHECK(probe_stolen_discrete(mmio, local, 16 * kGiB, &untouched) == MemoryStatus::Dead);
  CHECK(untouched.size == 9);
}

void test_stolen_integrated() {
  const uint64_t bar2 = 0x4000000000ull;
  {
    // Lunar Lake (media 20.00, so workaround 14019821291 applies): GGC 8 MiB GTT, 64 MiB (code 2), WOPCM 4 MiB.
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
    dev.regs.poke(0x108040, (2u << 8) | (3u << 6));
    poke64(dev.regs, 0x1082C0, 2u << 7);
    Xe2Stolen s;
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok);
    CHECK(s.base == 8 * kMiB && s.size == 60 * kMiB && s.wopcm_size == 4 * kMiB && s.cpu_visible && s.bar2_offset == 8 * kMiB);
    CHECK(!s.truncated_by_psmi);
    CHECK(dev.regs.read_count(0x38880C) >= 1);   // GSCPSMI_BASE read on the media GT
    // The PSMI buffer 40 MiB into the DSM: truncated there (low bits 5:0 ignored).
    poke64(dev.regs, 0x38880C, bar2 + 8 * kMiB + 40 * kMiB + 0x3F);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok);
    CHECK(s.size == 40 * kMiB && s.truncated_by_psmi);
    // Outside the area: ignored.
    poke64(dev.regs, 0x38880C, bar2 + 8 * kMiB + 60 * kMiB);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok && s.size == 60 * kMiB);
    poke64(dev.regs, 0x38880C, bar2);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok && s.size == 60 * kMiB);
    // At the very start: nothing left.
    poke64(dev.regs, 0x38880C, bar2 + 8 * kMiB);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::NoStolen);
    poke64(dev.regs, 0x38880C, 0);
    // BAR 2 too small for 8 MiB + 60 MiB.
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 64 * kMiB, &s) == MemoryStatus::NoStolen);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 4 * kMiB, &s) == MemoryStatus::NoStolen);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 68 * kMiB, &s) == MemoryStatus::Ok);
    // GTT size code not 3, size code 0 or invalid: no stolen memory.
    dev.regs.poke(0x108040, (2u << 8) | (2u << 6));
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::NoStolen);
    dev.regs.poke(0x108040, (0u << 8) | (3u << 6));
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::NoStolen);
    dev.regs.poke(0x108040, (0x80u << 8) | (3u << 6));
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::NoStolen);
    // 0xF0: 4 MiB, WOPCM 4 MiB: nothing left.
    dev.regs.poke(0x108040, (0xF0u << 8) | (3u << 6));
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::NoStolen);
    dev.regs.poke(0x108040, (0xF4u << 8) | (3u << 6));   // 20 MiB
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok && s.size == 16 * kMiB);
    // Bad WOPCM, dead.
    poke64(dev.regs, 0x1082C0, 7u << 7);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::BadWopcm);
    dev.regs.set_dead(true);
    CHECK(probe_stolen_integrated(mmio, lnl, bar2, 256 * kMiB, &s) == MemoryStatus::Dead);
  }
  {
    // Panther Lake (media 30.00): no PSMI workaround.
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity ptl = identity_of(0xB080, 3000, 3000);
    dev.regs.poke(0x108040, (1u << 8) | (3u << 6));
    poke64(dev.regs, 0x1082C0, 0u << 7);
    poke64(dev.regs, 0x38880C, bar2 + 8 * kMiB + kMiB);
    Xe2Stolen s;
    CHECK(probe_stolen_integrated(mmio, ptl, bar2, 256 * kMiB, &s) == MemoryStatus::Ok);
    CHECK(s.size == 31 * kMiB && !s.truncated_by_psmi && dev.regs.read_count(0x38880C) == 0);
  }
  {
    // Bit flips of GGC never give a size past BAR 2.
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
    poke64(dev.regs, 0x1082C0, 0);
    for (uint32_t bit = 0; bit < 32; ++bit) {
      dev.regs.poke(0x108040, ((2u << 8) | (3u << 6)) ^ (1u << bit));
      Xe2Stolen s;
      if (probe_stolen_integrated(mmio, lnl, bar2, 128 * kMiB, &s) == MemoryStatus::Ok) CHECK(s.size + 8 * kMiB <= 128 * kMiB);
    }
  }
  CHECK(memory_status_name(MemoryStatus::BadStolenBase)[0] != '?');
}

}  // namespace

int main() {
  test_local_memory();
  test_local_memory_rules();
  test_wopcm_and_ggc_codes();
  test_stolen_discrete();
  test_stolen_integrated();
  if (g_failed) {
    printf("IntelXe2MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2MemoryTest: all passed\n");
  return 0;
}
