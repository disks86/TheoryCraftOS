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

// Host test of the A4xx catalog, chip-ID parsing, hardware initialization, protect list, SP/TP rail, VBIF halt, soft reset and power sequencing
// (AdrenoA4xxChip, AdrenoA4xxInit, AdrenoA4xxPower) against docs/Hardware/Qualcomm/AdrenoA4xx.md 1, 4, 5, 7 and 15, register by register.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t b(uint32_t dword) { return reg::byte(dword); }

// --- Catalog and chip IDs (1) ---

void test_catalog() {
  CHECK(chip_catalog().size() == 6);
  const ChipInfo* a405 = find_chip(0x04000500);
  const ChipInfo* a418 = find_chip(0x04010800);
  const ChipInfo* a420 = find_chip(0x04020000);
  const ChipInfo* a430v1 = find_chip(0x04030000);
  const ChipInfo* a430v2 = find_chip(0x04030001);
  const ChipInfo* a430v21 = find_chip(0x04030002);
  CHECK(a405 && a418 && a420 && a430v1 && a430v2 && a430v21);
  CHECK(!find_chip(0x04030003) && !find_chip(0x03020000) && !find_chip(0) && !find_chip(0x04000501));
  CHECK(a405->revn == 405 && a405->gmem_bytes == 256 * 1024 && !a405->uses_ocmem && !a405->has_ccu && a405->protect_slots == 16);
  CHECK(!a405->microcode_bootstrap && a405->power_on_fixup && a405->bootstrap_chicken_bit && a405->regfile_sleep && !a405->sptp_power_rail);
  CHECK(a405->vbif == VbifTable::A405 && a405->fast_rate_hz == 550'000'000);
  CHECK(a418->revn == 418 && a418->gmem_bytes == 512 * 1024 && a418->protect_slots == 24 && a418->sptp_power_rail && a418->vbif == VbifTable::A430);
  CHECK(!a418->peak_power_detection && !a418->top_clock_gating_off && !a418->idle_clocks_ctl2);
  CHECK(a420->revn == 420 && a420->gmem_bytes == 1536 * 1024 && a420->cp_debug_skip_ib2 && a420->rb_l1_gating_off && a420->hlsq_early_cycle);
  CHECK(!a420->regfile_sleep && !a420->bootstrap_chicken_bit && a420->power_on_fixup && a420->protect_slots == 16 && a420->cp_state_debug_entries == 0x14);
  CHECK(a430v1->top_clock_gating_off && !a430v1->peak_power_detection && a430v1->idle_clocks_ctl2);
  CHECK(a430v2->top_clock_gating_off && a430v2->peak_power_detection && a430v2->patch == 1);
  CHECK(!a430v21->top_clock_gating_off && !a430v21->peak_power_detection && a430v21->cp_state_debug_entries == 0x34);
  CHECK(StringView(part_name(Part::A418)).equals("A418"));
}

void test_chip_id_parsing() {
  Optional<uint32_t> id = chip_id_from_compatible("qcom,adreno-430.2");
  CHECK(id && *id == 0x04030002);
  id = chip_id_from_compatible("qcom,adreno-405.0");
  CHECK(id && *id == 0x04000500);   // core 4, major 0, minor 5, patch 0
  id = chip_id_from_compatible("qcom,adreno-418.0");
  CHECK(id && *id == 0x04010800);
  id = chip_id_from_compatible("qcom,adreno-420.255");
  CHECK(id && *id == 0x040200FF);
  id = chip_id_from_compatible("qcom,adreno-04030001");
  CHECK(id && *id == 0x04030001);
  id = chip_id_from_compatible("qcom,adreno-0403000A");
  CHECK(id && *id == 0x0403000A);
  // Refused.
  const char* bad[] = {"qcom,adreno", "qcom,adreno-", "qcom,adreno-430", "qcom,adreno-430.", "qcom,adreno-430.256", "qcom,adreno-43a.0",
                       "qcom,adreno-430-2", "qcom,adreno-430.2x", "qcom,adreno-0403000g", "qcom,adreno-040300011", "qcom,adreno-430.1000",
                       "qcom,kgsl-3d0", "qcom,adreno-430.-1", ""};
  for (const char* text : bad) CHECK(!chip_id_from_compatible(text));
  // The property: exactly one big-endian cell.
  const uint8_t cell[4] = {0x04, 0x03, 0x00, 0x01};
  id = chip_id_from_property(ConstByteView(cell, 4));
  CHECK(id && *id == 0x04030001);
  for (uint64_t n = 0; n < 4; ++n) CHECK(!chip_id_from_property(ConstByteView(cell, n)));   // truncated
  const uint8_t long_cell[8] = {0x04, 0x03, 0x00, 0x01, 0, 0, 0, 0};
  CHECK(!chip_id_from_property(ConstByteView(long_cell, 8)));
  // Bit flips: every single-bit change of a good ID gives another ID, which the catalog refuses unless it is another catalog entry.
  uint32_t accepted = 0;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    uint8_t flipped[4] = {0x04, 0x03, 0x00, 0x01};
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Optional<uint32_t> f = chip_id_from_property(ConstByteView(flipped, 4));
    CHECK(f && *f != 0x04030001);
    accepted += find_chip(*f) != nullptr;
  }
  CHECK(accepted == 1);   // bit 0 gives 0x04030000 (A430 v1); no other single flip lands on a catalog entry
}

// --- Protect list (5) ---

void test_protect() {
  CHECK(*protect_entry(0x0004, 2) == 0x62000010);
  CHECK(*protect_entry(0x0200, 7) == 0x67000800);
  CHECK(*protect_entry(0x0e60, 1) == 0x61003980);
  CHECK(*protect_entry(0x4000, 14) == 0x6e010000);
  CHECK(*protect_entry(0x12000, 10) == 0x6a048000);
  CHECK(!protect_entry(0x0005, 2));         // not aligned
  CHECK(!protect_entry(0x40000, 0));        // byte address over 20 bits
  CHECK(!protect_entry(0, 32));
  const uint32_t mainline[] = {0x62000010, 0x63000020, 0x64000040, 0x65000080, 0x66000100, 0x64000200,
                               0x67000800, 0x64001600, 0x60003300, 0x60003800, 0x61003980};
  ProtectList list;
  CHECK(build_protect_list(*find_chip(0x04020000), IommuKind::SmmuV1, &list));
  CHECK(list.count == 15);
  for (uint32_t i = 0; i < 11; ++i) CHECK(list.entries[i] == mainline[i]);
  CHECK(list.entries[11] == *protect_entry(0x2c00, 10) && list.entries[12] == *protect_entry(0x3300, 8) && list.entries[13] == *protect_entry(0x3400, 10));
  CHECK(list.entries[14] == 0x6e010000);
  CHECK(build_protect_list(*find_chip(0x04000500), IommuKind::Mmu500, &list) && list.count == 12 && list.entries[11] == 0x6a048000);
  CHECK(build_protect_list(*find_chip(0x04000500), IommuKind::None, &list) && list.count == 11);
  CHECK(protect_slot_register(0) == 0x240 && protect_slot_register(15) == 0x24f && protect_slot_register(16) == 0x251 && protect_slot_register(23) == 0x258);
  // A list longer than the part's slots is refused by program_protect.
  ProtectList big;
  big.count = 17;
  RegisterModel regs("a4xx", 0x40000);
  CHECK(!program_protect(regs, *find_chip(0x04020000), big));
  CHECK(regs.write_count() == 0);
  CHECK(program_protect(regs, *find_chip(0x04030002), big));
  CHECK(regs.peek(b(0x250)) == 7 && regs.writes_to(b(0x251)).size() == 1);
}

// --- Hardware init (7) ---

std::vector<RegisterModel::Write> expected_init(const ChipInfo& chip, IommuKind iommu) {
  std::vector<RegisterModel::Write> w;
  auto add = [&](uint32_t dword, uint32_t value) { w.push_back({b(dword), value}); };
  switch (chip.vbif) {
    case VbifTable::A405: add(0x3049, 3); break;
    case VbifTable::A420:
      add(0x301c, 0x1001F); add(0x301d, 0xA4); add(0x302a, 1); add(0x302c, 0x18181818); add(0x302d, 0x18); add(0x3030, 0x18181818); add(0x3031, 0x18);
      add(0x3049, 3);
      break;
    case VbifTable::A430:
      add(0x302a, 1); add(0x302c, 0x18181818); add(0x302d, 0x18); add(0x3030, 0x18181818); add(0x3031, 0x18); add(0x3049, 3);
      break;
  }
  add(0x017a, 0xffffffff);
  add(0x0021, 0x10);
  add(0x002b, 0x10);
  if (chip.part == Part::A430) add(0x01b8, 0x30);
  add(0x0023, 1);
  add(0x0024, 0xa6ffffff);
  add(0x003e, 0x30);
  add(0x002f, (1u << 30) | 0xFFFF);
  add(0x0cc0, 0);
  add(0x0170, 1);
  add(0x0500, 0);
  add(0x0e8c, 7);
  add(0x0e83, 0xffff0000);
  add(0x0e84, 0xffff0000);
  add(0x022e, (1u << 25) | (chip.part == Part::A420 ? 1u << 29 : 0u));
  if (chip.part != Part::A420) { add(0x0099, 0x441); add(0x009a, 0x441); }
  const uint32_t per[][2] = {{0x0004, 0x02222202}, {0x0008, 0x00002222}, {0x000c, 0x0E739CE7}, {0x0010, 0x00111111}, {0x0068, 0x22222222},
                             {0x006c, 0x00222222}, {0x0070, 0x00000104}, {0x0074, 0x00000081}, {0x0078, 0x22222222},
                             {0x007c, chip.part == Part::A420 ? 0x00002020u : 0x00022020u}};
  for (auto& r : per) for (uint32_t i = 0; i < 4; ++i) add(r[0] + i, r[1]);
  if (chip.part != Part::A405) {
    for (uint32_t i = 0; i < 4; ++i) add(0x0082 + i, 0x922);
    for (uint32_t i = 0; i < 4; ++i) add(0x0086 + i, 0);
    for (uint32_t i = 0; i < 4; ++i) add(0x008e + i, 1);
  }
  const uint32_t global[][2] = {{0x001a, 0x02222222}, {0x001c, 0x04100104}, {0x001b, 0x00022222}, {0x0014, 0x22222222}, {0x0015, 0x02222222},
                                {0x0016, 0}, {0x0017, 0}, {0x0018, 0x4444}, {0x0019, 0x1112}, {0x0081, 0x22}, {0x0080, 0x10F}, {0x008d, 0x22},
                                {0x001d, 0x00222222}, {0x001e, 0x4104}, {0x001f, 0x222}, {0x008a, 0}, {0x008b, 0}, {0x008c, 0x00220000}};
  for (auto& r : global) add(r[0], r[1]);
  add(0x0020, chip.top_clock_gating_off ? 0 : 0xAAAAAAAA);
  add(0x0042, 0);
  if (chip.part == Part::A420) add(0x008c, 0x00220000 | (2u << 20));
  add(0x0250, 7);
  ProtectList list;
  (void)build_protect_list(chip, iommu, &list);
  for (uint32_t i = 0; i < list.count; ++i) add(protect_slot_register(i), list.entries[i]);
  add(0x0037, 0xF371EF7E);
  if (chip.peak_power_detection) {
    add(0x01bc, 0x003F0101); add(0x01bd, 0x101); add(0x01b2, 0x85014); add(0x01b3, 0xB46); add(0x01b4, 0xE4525111); add(0x01b5, 0xB); add(0x01b9, 0x1002E40C);
  }
  return w;
}

void test_init_every_chip() {
  for (const ChipInfo& chip : chip_catalog()) {
    for (IommuKind iommu : {IommuKind::None, IommuKind::SmmuV1, IommuKind::Mmu500}) {
      RegisterModel regs("a4xx", 0x40000);
      InitParams p;
      p.chip = &chip;
      p.iommu = iommu;
      CHECK(init_hardware(regs, p) == InitError::None);
      const std::vector<RegisterModel::Write> want = expected_init(chip, iommu);
      if (!regs.wrote_exactly(want)) {
        printf("init sequence differs for %s (iommu %d)\n", part_name(chip.part), static_cast<int>(iommu));
        regs.dump_writes();
        ++g_failed;
      }
      CHECK(regs.violations().empty());
    }
  }
  // GMEM base, CP_DEBUG bit 14 when bootstrapping (not on A420), a custom interrupt mask.
  RegisterModel regs("a4xx", 0x40000);
  InitParams p;
  p.chip = find_chip(0x04030002);
  p.gmem_base = 0x100000;
  p.bootstrap = true;
  p.interrupt_mask = 0x0231EF22;
  CHECK(init_hardware(regs, p) == InitError::None);
  CHECK(regs.peek(b(0x0cc0)) == 0x40 && regs.peek(b(0x022e)) == ((1u << 25) | (1u << 14)) && regs.peek(b(0x0037)) == 0x0231EF22);
  RegisterModel regs420("a4xx", 0x40000);
  p.chip = find_chip(0x04020000);
  CHECK(init_hardware(regs420, p) == InitError::None);
  CHECK(regs420.peek(b(0x022e)) == ((1u << 25) | (1u << 29)));
  // A420 HLSQ: the other bits of RBBM_CLOCK_DELAY_HLSQ are kept by the read-modify-write.
  // No chip: nothing is written.
  RegisterModel none("a4xx", 0x40000);
  InitParams empty;
  CHECK(init_hardware(none, empty) == InitError::NoChip && none.write_count() == 0);
  CHECK(StringView(init_error_name(InitError::NotIdle)).equals("CP not idle after CP_ME_INIT"));
}

void test_peak_power_level() {
  RegisterModel regs("a4xx", 0x40000);
  peak_power_level_change(regs, *find_chip(0x04030001), true);
  peak_power_level_change(regs, *find_chip(0x04030001), false);
  CHECK(regs.wrote_exactly({{b(0x1b9), 0x1002E40A}, {b(0x1b9), 0x1002E408}, {b(0x1b9), 0x1002E40E}, {b(0x1b9), 0x1002E40C}}));
  RegisterModel other("a4xx", 0x40000);
  peak_power_level_change(other, *find_chip(0x04030002), true);
  CHECK(other.write_count() == 0);
}

// --- SP/TP rail, VBIF halt, soft reset (15) ---

void test_rail_and_recovery_helpers() {
  FakeDriverTime time;
  {
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    CHECK(sptp_power_up(regs, *find_chip(0x04030000), time));
    CHECK(regs.wrote_exactly({{b(0x98), 0x00778000}}) && regs.read_count(b(0x1b0)) >= 1);
    sptp_collapse(regs, *find_chip(0x04030000));
    CHECK(regs.peek(b(0x98)) == 0x00778001 && (regs.peek(b(0x1b0)) & (1u << 20)) == 0);
    regs.clear_log();
    CHECK(sptp_power_up(regs, *find_chip(0x04020000), time));   // no rail on A420: nothing written
    sptp_collapse(regs, *find_chip(0x04000500));
    CHECK(regs.write_count() == 0);
  }
  {
    // The rail never comes up: the poll ends after 10 ms.
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    gpu.rail_stuck = true;
    const uint64_t before = time.now_us();
    CHECK(!sptp_power_up(regs, *find_chip(0x04010800), time));
    CHECK(time.now_us() - before >= kSpTpTimeoutUs && time.now_us() - before < kSpTpTimeoutUs + 1000);
  }
  {
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    CHECK(halt_vbif(regs, time));
    CHECK(regs.wrote_exactly({{b(0x3080), 0x1F}, {b(0x3080), 0}}));
    gpu.vbif_stuck = true;
    regs.clear_log();
    const uint64_t before = time.now_us();
    CHECK(!halt_vbif(regs, time));
    CHECK(time.now_us() - before >= kVbifHaltTimeoutUs);
    CHECK(regs.wrote_exactly({{b(0x3080), 0x1F}, {b(0x3080), 0}}));   // CTRL0 is released even when the bus did not drain
  }
  {
    RegisterModel regs("a4xx", 0x40000);
    soft_reset(regs);
    CHECK(regs.wrote_exactly({{b(0x22), 1}, {b(0x22), 0}}) && regs.read_count(b(0x22)) == 1);
    const std::vector<RegisterModel::Access> a = regs.accesses();
    CHECK(a.size() == 3 && a[0].write && !a[1].write && a[2].write);   // write, read back, write
  }
}

// --- CP start (7 steps 18-24) ---

struct CpBuffers {
  driver::DmaBuffer ring_memory, memptrs_memory;
  adreno_cs::Ring ring;
  adreno_cs::Memptrs memptrs;
  bool make(DmaArena& arena) {
    if (!ring_memory.allocate(arena, kRingBytes) || !memptrs_memory.allocate(arena, 4096)) return false;
    return ring.attach(ring_memory.view().first(kRingBytes), ring_memory.bus()) &&
           memptrs.attach(memptrs_memory.view().first(adreno_cs::kMemptrsBytes), memptrs_memory.bus());
  }
};

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t v = i == 0 ? 0 : i == version_index ? version : seed + i * 0x01010101u;
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return out;
}

void test_start_cp(DmaArena& arena) {
  const std::vector<uint8_t> pm4_file = firmware_file(64, 0x1000, 1, 0x004ff065);
  const std::vector<uint8_t> pfp_file = firmware_file(48, 0x2000, 5, 0x004ff087);
  adreno_cs::FirmwareImage pm4, pfp;
  CHECK(pm4.parse(ConstByteView(pm4_file.data(), pm4_file.size())) && pfp.parse(ConstByteView(pfp_file.data(), pfp_file.size())));
  FakeDriverTime time;
  {
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    bufs.memptrs.set_fence(77);   // later than the last fence issued (5): clamped
    CpStartParams p;
    p.ring = &bufs.ring;
    p.memptrs = &bufs.memptrs;
    p.pm4 = &pm4;
    p.pfp = &pfp;
    p.last_fence_issued = 5;
    CHECK(start_cp(regs, arena, p, time) == InitError::None);
    CHECK(bufs.memptrs.fence() == 5);
    // Order: RB_CNTL, RB_BASE, ME RAM address 0 + data, PFP address 0 + data, ME_CNTL = 0, WPTR.
    std::vector<RegisterModel::Write> want = {{b(0x201), 0x0800020C}, {b(0x200), static_cast<uint32_t>(bufs.ring.gpu_address())}, {b(0x225), 0}};
    for (uint32_t i = 1; i < 64; ++i) want.push_back({b(0x227), *pm4.file_dword(i)});
    want.push_back({b(0x223), 0});
    for (uint32_t i = 1; i < 48; ++i) want.push_back({b(0x224), *pfp.file_dword(i)});
    want.push_back({b(0x22d), 0});
    want.push_back({b(0x205), 18});
    if (!regs.wrote_exactly(want)) {
      regs.dump_writes();
      ++g_failed;
    }
    CHECK(gpu.me_ram.size() == 63 && gpu.pfp_ram.size() == 47);
    for (uint32_t i = 0; i < 63 && gpu.me_ram.size() == 63; ++i) CHECK(gpu.me_ram[i] == *pm4.file_dword(i + 1));
    for (uint32_t i = 0; i < 47 && gpu.pfp_ram.size() == 47; ++i) CHECK(gpu.pfp_ram[i] == *pfp.file_dword(i + 1));
    CHECK(gpu.packets.size() == 1 && gpu.packets[0].opcode == 0x48 && gpu.packets[0].payload.size() == 17);
    const uint32_t me_init[17] = {0x3f7, 0, 0, 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154, 1, 0, 0, 0x20000000, 0, 0};
    for (uint32_t i = 0; i < 17 && gpu.packets.size() == 1; ++i) CHECK(gpu.packets[0].payload[i] == me_init[i]);
    CHECK(gpu.started());
  }
  {
    // Mainline's ME_INIT (no protected-mode checking).
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    CpStartParams p{&bufs.ring, &bufs.memptrs, &pm4, &pfp, 0, false};
    CHECK(start_cp(regs, arena, p, time) == InitError::None);
    CHECK(gpu.packets.size() == 1 && gpu.packets[0].payload[14] == 0);
  }
  {
    // The CP never consumes the ring: RPTR stays behind and the CP is halted again after the 1 s wait.
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    gpu.hung = true;
    CpStartParams p{&bufs.ring, &bufs.memptrs, &pm4, &pfp, 0, true};
    const uint64_t before = time.now_us();
    CHECK(start_cp(regs, arena, p, time) == InitError::NotIdle);
    CHECK(time.now_us() - before >= 1'000'000);
    CHECK(regs.peek(b(0x22d)) == adreno_cs::kMeCntlHalt && !gpu.started());
  }
  {
    // GPU busy after ME_INIT.
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    gpu.busy = true;
    CpStartParams p{&bufs.ring, &bufs.memptrs, &pm4, &pfp, 0, true};
    CHECK(start_cp(regs, arena, p, time) == InitError::NotIdle);
    CHECK(regs.peek(b(0x22d)) == adreno_cs::kMeCntlHalt);
  }
  {
    // Dead GPU (all-ones reads): RPTR is outside the ring.
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    regs.set_dead(true);
    CpStartParams p{&bufs.ring, &bufs.memptrs, &pm4, &pfp, 0, true};
    CHECK(start_cp(regs, arena, p, time) != InitError::None);
  }
  {
    // Missing pieces.
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    CpStartParams p{nullptr, &bufs.memptrs, &pm4, &pfp, 0, true};
    CHECK(start_cp(regs, arena, p, time) == InitError::Ring);
    p = CpStartParams{&bufs.ring, &bufs.memptrs, nullptr, &pfp, 0, true};
    CHECK(start_cp(regs, arena, p, time) == InitError::Firmware);
    adreno_cs::FirmwareImage empty;
    p = CpStartParams{&bufs.ring, &bufs.memptrs, &pm4, &empty, 0, true};
    CHECK(start_cp(regs, arena, p, time) == InitError::Firmware);
    adreno_cs::Ring small;
    CHECK(small.attach(bufs.ring_memory.view().first(4096), bufs.ring_memory.bus()));
    p = CpStartParams{&small, &bufs.memptrs, &pm4, &pfp, 0, true};
    CHECK(start_cp(regs, arena, p, time) == InitError::Ring);
    CHECK(regs.write_count() == 0);
  }
  {
    // Out of memory for the ME_INIT stream, at every heap allocation.
    for (uint32_t n = 0; n < 4; ++n) {
      CpBuffers bufs;
      CHECK(bufs.make(arena));
      RegisterModel regs("a4xx", 0x40000);
      FakeAdrenoA4xxGpu gpu(regs, &arena);
      CpStartParams p{&bufs.ring, &bufs.memptrs, &pm4, &pfp, 0, true};
      arena.fail_after(n);
      const InitError e = start_cp(regs, arena, p, time);
      arena.clear_failures();
      CHECK(e == InitError::None || e == InitError::OutOfMemory);
      if (e == InitError::OutOfMemory) CHECK(regs.peek(b(0x22d)) == adreno_cs::kMeCntlHalt);
    }
  }
}

// --- Power (4, 7, 15) ---

// "call resource" of every resource call in the log (its lines are "call device resource [arguments]").
std::vector<std::string> calls(const EventLog& log) {
  std::vector<std::string> out;
  for (const std::string& line : log.events) {
    const size_t first = line.find(' ');
    const size_t second = first == std::string::npos ? first : line.find(' ', first + 1);
    if (second == std::string::npos) continue;
    const size_t third = line.find(' ', second + 1);
    out.push_back(line.substr(0, first) + " " + line.substr(second + 1, third == std::string::npos ? std::string::npos : third - second - 1));
  }
  return out;
}

driver::PlatformDevice mainline_a405() {
  driver::PlatformDevice d = FakePlatformBus::make("gpu@1c00000", "qcom,adreno-405.0");
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0x01c00000, 0x10000);
  FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", 33 + 32);
  for (const char* c : {"core", "iface", "mem", "mem_iface", "alt_mem_iface", "gfx3d", "rbbmtimer", "bus"})
    FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, c, 1);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::PowerDomain, "", 2);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Supply, "vdd", 3);
  return d;
}

driver::PlatformDevice kgsl_a430() {
  driver::PlatformDevice d = FakePlatformBus::make("qcom,kgsl-3d0@fdb00000", "qcom,kgsl-3d0");
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
  FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", 33 + 32);
  // `bus` named first: it must still be enabled last.
  for (const char* c : {"bus", "core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, c, 1);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Supply, "vdd", 3);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Supply, "vddcx", 4);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Supply, "other", 5);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Interconnect, "gfx-mem", 6);
  FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Interconnect, "ocmem", 7);
  return d;
}

void test_power() {
  FakeDriverTime time;
  {
    EventLog log;
    FakeResourceControl res(log);
    const driver::PlatformDevice d = mainline_a405();
    PowerPlan plan;
    CHECK(build_power_plan(d, *find_chip(0x04000500), &plan));
    CHECK(plan.clock_count == 8 && plan.clocks[7].equals("bus") && plan.core_clock.equals("core") && plan.timer_clock.equals("rbbmtimer"));
    CHECK(plan.supply_count == 1 && plan.domain_count == 1 && plan.path_count == 0);
    RegisterModel regs("a4xx", 0x40000);
    PowerStep step = PowerStep::Clock;
    CHECK(power_up(plan, res, regs, time, &step) && step == PowerStep::None);
    CHECK(res.enable_count(d, "core") == 1 && res.enable_count(d, "bus") == 1 && res.rate(d, "core") == 550'000'000 && res.rate(d, "rbbmtimer") == 19'200'000);
    CHECK(res.supply_count(d, "vdd") == 1 && res.powered(d, ""));
    CHECK(regs.write_count() == 0);   // no SP/TP rail on A405
    power_down(plan, res, regs);
    CHECK(res.all_off() && res.rate(d, "core") == 27'000'000 && res.rate(d, "rbbmtimer") == 0);
  }
  {
    EventLog log;
    FakeResourceControl res(log);
    const driver::PlatformDevice d = kgsl_a430();
    PowerPlan plan;
    CHECK(build_power_plan(d, *find_chip(0x04030002), &plan));
    CHECK(plan.clock_count == 4 && plan.clocks[3].equals("bus") && plan.core_clock.equals("core_clk") && plan.supply_count == 2 && plan.path_count == 2);
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    PowerStep step;
    CHECK(power_up(plan, res, regs, time, &step));
    CHECK(regs.peek(b(0x98)) == 0x00778000);
    std::vector<std::string> order = calls(log);
    const std::vector<std::string> want_up = {"supply_enable vdd", "supply_enable vddcx", "clock_set_rate core_clk", "clock_set_rate rbbmtimer_clk",
                                              "clock_enable core_clk", "clock_enable iface_clk", "clock_enable rbbmtimer_clk", "clock_enable bus",
                                              "set_bandwidth gfx-mem", "set_bandwidth ocmem"};
    CHECK(order == want_up);
    if (order != want_up) for (auto& s : order) printf("  %s\n", s.c_str());
    log.clear();
    regs.clear_log();
    power_down(plan, res, regs);
    order = calls(log);
    CHECK(regs.wrote_exactly({{b(0x98), 0x00778001}}));
    CHECK(!order.empty() && order.front() == "set_bandwidth ocmem");
    CHECK(res.all_off());
  }
  // Every step failing: everything already on is off again.
  const char* failing[][2] = {{"supply_enable", "vddcx"}, {"clock_set_rate", "core_clk"}, {"clock_set_rate", "rbbmtimer_clk"},
                              {"clock_enable", "iface_clk"}, {"clock_enable", "bus"},       {"set_bandwidth", "ocmem"}};
  const PowerStep steps[] = {PowerStep::Supply, PowerStep::CoreRate, PowerStep::TimerRate, PowerStep::Clock, PowerStep::Clock, PowerStep::Bandwidth};
  for (uint32_t i = 0; i < 6; ++i) {
    EventLog log;
    FakeResourceControl res(log);
    const driver::PlatformDevice d = kgsl_a430();
    PowerPlan plan;
    CHECK(build_power_plan(d, *find_chip(0x04030002), &plan));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    res.fail(failing[i][0], failing[i][1], driver::ResourceStatus::Failed);
    PowerStep step;
    CHECK(!power_up(plan, res, regs, time, &step) && step == steps[i]);
    CHECK(res.all_off());
    CHECK(regs.write_count() == 0);
  }
  {
    // The domain fails (mainline node).
    EventLog log;
    FakeResourceControl res(log);
    const driver::PlatformDevice d = mainline_a405();
    PowerPlan plan;
    CHECK(build_power_plan(d, *find_chip(0x04000500), &plan));
    RegisterModel regs("a4xx", 0x40000);
    res.fail("power_on", "", driver::ResourceStatus::Timeout);
    PowerStep step;
    CHECK(!power_up(plan, res, regs, time, &step) && step == PowerStep::Domain && res.all_off());
  }
  {
    // The SP/TP rail does not come up: collapsed again, then everything off.
    EventLog log;
    FakeResourceControl res(log);
    const driver::PlatformDevice d = kgsl_a430();
    PowerPlan plan;
    CHECK(build_power_plan(d, *find_chip(0x04010800), &plan));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, nullptr);
    gpu.rail_stuck = true;
    PowerStep step;
    CHECK(!power_up(plan, res, regs, time, &step) && step == PowerStep::SpTpRail && res.all_off());
    CHECK(regs.wrote_exactly({{b(0x98), 0x00778000}, {b(0x98), 0x00778001}}));
  }
  {
    // Too many clocks for the plan.
    driver::PlatformDevice d = FakePlatformBus::make("gpu", "qcom,adreno-420.0");
    for (uint32_t i = 0; i < 13; ++i) FakePlatformBus::add_reference(d, driver::PlatformReferenceKind::Clock, ("c" + std::to_string(i)).c_str(), 1);
    PowerPlan plan;
    CHECK(!build_power_plan(d, *find_chip(0x04020000), &plan));
  }
  CHECK(StringView(power_step_name(PowerStep::SpTpRail)).equals("SP/TP rail"));
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_catalog();
  test_chip_id_parsing();
  test_protect();
  test_init_every_chip();
  test_peak_power_level();
  test_rail_and_recovery_helpers();
  test_start_cp(arena);
  test_power();
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA4xxInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxInitTest: all passed\n");
  return 0;
}
