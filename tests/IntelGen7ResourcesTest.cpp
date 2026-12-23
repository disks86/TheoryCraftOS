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

// Bus resources of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 4 (and the eDRAM probe of section 7 step 7): the configuration
// space adapter, BAR sizing, the GMCH control word, stolen memory with each chip's reserved range, against FakeIntelGen7Pci and a BAR model.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "FakeIntelGen7Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Resources.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20, KiB = 1ull << 10;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Rig {
  explicit Rig(uint16_t device)
      : v(variant(device)), fw(gt.regs, time, {mem_device(v)}), uncore(gt.regs, time, fw, mem_device(v)), config(pci, {0, 2, 0}) {
    // 2 MiB of GGTT entries (2 GiB), 64 MiB stolen at 0x7c000000; the BSM's low bits (lock) must be ignored.
    pci.set16(kGmchControl, (2u << 8) | (2u << 3));
    pci.set32(kBsm, 0x7c000001u);
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  hardware::intel_mem::IntelMemForcewake fw;
  hardware::intel_mem::IntelMemUncore uncore;
  drivertest::FakeIntelGen7Pci pci;
  IntelGen7PciConfig config;
};

void test_config_adapter() {
  drivertest::FakeIntelGen7Pci pci;
  IntelGen7PciConfig config(pci, {0, 2, 0});
  CHECK(config.read16(0x00) == 0x8086 && config.read16(0x02) == 0x0162 && config.read8(0x0b) == 0x03);
  CHECK(config.length() == 256);
  // A narrow write of the command word never writes the status word's set bits back.
  pci.status = 0x0010 | 0x8000;
  config.write16(kPciCommand, 0x0006);
  CHECK(pci.status_clears == 0 && pci.status == 0x8010 && (pci.get32(0x04) & 0xFFFF) == 0x0006);
  // A write of the status word clears what it names.
  config.write16(0x06, 0x8000);
  CHECK(pci.status == 0x0010 && pci.status_clears == 0x8000 && (pci.get32(0x04) & 0xFFFF) == 0x0006);
  // A byte write merges into the dword.
  pci.set32(0x40, 0x11223344);
  config.write8(0x41, 0xaa);
  CHECK(pci.get32(0x40) == 0x1122aa44 && config.read8(0x41) == 0xaa && config.read16(0x42) == 0x1122);
  // Out of range or misaligned: all-ones, nothing written.
  const uint32_t writes = pci.writes;
  CHECK(config.read32(0x100) == 0xFFFFFFFFu && config.read16(0x41) == 0xFFFF && config.read32(0x42) == 0xFFFFFFFFu);
  config.write32(0x100, 0);
  config.write16(0x43, 0);
  CHECK(pci.writes == writes);
}

void test_size_bar() {
  drivertest::FakeIntelGen7Pci pci;
  IntelGen7PciConfig config(pci, {0, 2, 0});
  BarInfo bar;
  CHECK(size_bar(config, kBar0, &bar) == MemStatus::Ok);
  CHECK(bar.memory && bar.is64 && !bar.prefetchable && bar.bytes == 4 * MiB && bar.base == 0xf0000000ull);
  CHECK(pci.sizing_decoded == 0);                          // decoding was off while all-ones was in the BAR
  CHECK((pci.get32(0x04) & 0xFFFF) == 0x0007);             // the command word is back
  CHECK(pci.get32(0x10) == 0xf0000004u && pci.get32(0x14) == 0);   // and the BAR
  CHECK(size_bar(config, kBar2, &bar) == MemStatus::Ok);
  CHECK(bar.is64 && bar.prefetchable && bar.bytes == 256 * MiB && bar.base == 0xe0000000ull);
  // A BAR above 4 GiB keeps its upper half.
  pci.set_bar(0x18, {0xc, 512 * MiB}, 0x4'0000'0000ull);
  CHECK(size_bar(config, kBar2, &bar) == MemStatus::Ok && bar.base == 0x4'0000'0000ull && bar.bytes == 512 * MiB);
  CHECK(pci.get32(0x1c) == 4);
  // I/O, unimplemented, reserved types, a 64-bit BAR in the last slot, a bad offset, a dead device.
  CHECK(size_bar(config, 0x20, &bar) == MemStatus::Invalid);
  pci.set_bar(0x14, {0x0, 0}, 0);
  CHECK(size_bar(config, 0x14, &bar) == MemStatus::Invalid);
  pci.set_bar(0x1c, {0x2, 1 * MiB}, 0);
  CHECK(size_bar(config, 0x1c, &bar) == MemStatus::Invalid);
  pci.set_bar(0x24, {0x4, 1 * MiB}, 0);
  CHECK(size_bar(config, 0x24, &bar) == MemStatus::Invalid);
  CHECK(size_bar(config, 0x0c, &bar) == MemStatus::BadArgument && size_bar(config, 0x12, &bar) == MemStatus::BadArgument);
  // A 32-bit memory BAR.
  pci.set_bar(0x14, {0x0, 64 * KiB}, 0xd0000000u);
  CHECK(size_bar(config, 0x14, &bar) == MemStatus::Ok && !bar.is64 && bar.bytes == 64 * KiB && bar.base == 0xd0000000u);
  pci.dead = true;
  CHECK(size_bar(config, kBar0, &bar) == MemStatus::Dead);
}

void test_gmch() {
  uint64_t gtt = 0, stolen = 0;
  CHECK(decode_gmch((1u << 8) | (1u << 3), &gtt, &stolen) == MemStatus::Ok && gtt == 1 * MiB && stolen == 32 * MiB);
  CHECK(decode_gmch((2u << 8) | (0x1fu << 3), &gtt, &stolen) == MemStatus::Ok && gtt == 2 * MiB && stolen == 31 * 32 * MiB);
  CHECK(decode_gmch(2u << 8, &gtt, &stolen) == MemStatus::Ok && stolen == 0);
  CHECK(decode_gmch(0, &gtt, &stolen) == MemStatus::Invalid);
  CHECK(decode_gmch(3u << 8, &gtt, &stolen) == MemStatus::Invalid);
}

void test_ivybridge() {
  Rig r(0x0162);
  // Reserved range enabled at 0x7fc00000, bit 5 clear: 1 MiB.
  r.gt.plain(0x1082c0, 0x7ff00000u | 1u);
  Gen7Resources res;
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok);
  CHECK(res.registers.bytes == 4 * MiB && res.gtt_window_base() == 0xf0200000ull);
  CHECK(res.aperture.bytes == 256 * MiB && res.mappable_bytes == 256 * MiB);
  CHECK(res.gtt_bytes == 2 * MiB && res.ggtt_entries == 512 * KiB && res.ggtt_bytes == 2048 * MiB);
  CHECK(res.stolen.stolen_base == 0x7c000000ull && res.stolen.stolen_bytes == 64 * MiB);
  CHECK(res.stolen.reserved_base == 0x7ff00000ull && res.stolen.reserved_bytes == 1 * MiB);
  CHECK(res.stolen.stolen_usable && res.stolen.allocatable_bytes() == 63 * MiB);
  CHECK(!res.edram && res.edram_bytes == 0);
  CHECK(r.gt.regs.read_count(kHswEdramCap) == 0);   // only Haswell has the register
  // Bit 5: 256 KiB; the address field is bits 31:18.
  r.gt.plain(0x1082c0, 0x7ffc0000u | (1u << 5) | 1u);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok);
  CHECK(res.stolen.reserved_base == 0x7ffc0000ull && res.stolen.reserved_bytes == 256 * KiB);
  // Not enabled: nothing reserved.
  r.gt.plain(0x1082c0, 0x7ff00000u);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok && res.stolen.reserved_bytes == 0);
  CHECK(res.stolen.allocatable_bytes() == 64 * MiB);
  // A reserved range outside stolen memory: stolen memory is not used, the probe still succeeds.
  r.gt.plain(0x1082c0, 0x10000000u | 1u);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok && !res.stolen.stolen_usable);
  CHECK(res.stolen.allocatable_bytes() == 0);
  // In a virtual machine stolen memory is never used.
  r.gt.plain(0x1082c0, 0);
  CHECK(probe_resources(r.v, r.config, r.uncore, true, &res) == MemStatus::Ok && !res.stolen.stolen_usable);
}

void test_baytrail() {
  Rig r(0x0f31);
  // Bit 0 set, the address field 0: the last 1 MiB of stolen memory (bit 5 set is treated as 1 MiB too).
  r.gt.plain(0x1082c0, 1u | (1u << 5));
  Gen7Resources res;
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok);
  CHECK(res.stolen.reserved_base == 0x7c000000ull + 63 * MiB && res.stolen.reserved_bytes == 1 * MiB);
  CHECK(res.stolen.stolen_usable && !res.edram);
}

void test_haswell_edram() {
  Rig r(0x0d22);   // Haswell GT3e
  r.gt.plain(0x1082c0, 0);
  r.gt.plain(kHswEdramCap, 0x1);
  Gen7Resources res;
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok);
  CHECK(res.edram && res.edram_bytes == 128 * MiB);
  r.gt.plain(kHswEdramCap, 0x0);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok && !res.edram && res.edram_bytes == 0);
  // The register reads all-ones: the device does not answer.
  r.gt.plain(kHswEdramCap, 0xFFFFFFFFu);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Dead);
  // Haswell's reserved range uses the Ivy Bridge form.
  r.gt.plain(kHswEdramCap, 0);
  r.gt.plain(0x1082c0, 0x7ff00000u | 1u);
  CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Ok && res.stolen.reserved_bytes == 1 * MiB);
}

void test_bad_resources() {
  Gen7Resources res;
  {
    Rig r(0x0162);
    r.pci.set_bar(0x10, {0x4, 8 * MiB}, 0xf0000000ull);   // not 4 MiB
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set_bar(0x10, {0x0, 4 * MiB}, 0xf0000000ull);   // a 32-bit BAR 0
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set_bar(0x18, {0xc, 32 * MiB}, 0xe0000000ull);  // aperture below 64 MiB
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set_bar(0x18, {0xc, 1024 * MiB}, 0x80000000ull);  // above 512 MiB
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set_bar(0x18, {0x4, 256 * MiB}, 0xe0000000ull);  // not prefetchable
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set16(kGmchControl, 3u << 8);                      // a GGTT size section 4 does not list
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.set_bar(0x20, {0x1, 0}, 0);
    r.pci.set_bar(0x10, {0x1, 0}, 0);                        // BAR 0 an I/O BAR
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Invalid);
  }
  {
    Rig r(0x0162);
    r.pci.dead = true;
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Dead);
  }
  {
    Rig r(0x0162);
    r.gt.regs.set_dead(true);                                // the BAR does not answer: GEN6_STOLEN_RESERVED reads all-ones
    CHECK(probe_resources(r.v, r.config, r.uncore, false, &res) == MemStatus::Dead);
  }
}

}  // namespace

int main() {
  test_config_adapter();
  test_size_bar();
  test_gmch();
  test_ivybridge();
  test_baytrail();
  test_haswell_edram();
  test_bad_resources();
  if (g_failed) {
    printf("IntelGen7ResourcesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ResourcesTest: all passed\n");
  return 0;
}
