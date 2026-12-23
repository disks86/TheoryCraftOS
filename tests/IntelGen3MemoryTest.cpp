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

// Stolen memory, GTT size and the MCHBAR window of the Gen3 unit (docs/Hardware/Intel/Gen3.md 4.2, 4.4, 9.1, 9.2), against register
// models of the host bridge, its function 1, the graphics device's configuration space and MMIO, written from the document.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen3;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024, KiB = 1024;

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

// The configuration registers of 4.2/4.3 with their widths, so that an access of the wrong width is a violation.
struct Machine {
  RegisterModel bridge{"bridge", 256, nullptr, true};
  RegisterModel bridge1{"bridge.1", 256, nullptr, true};
  RegisterModel device{"device", 256, nullptr, true};
  RegisterModel mmio{"mmio", 512 * 1024, nullptr, true};
  Machine() {
    bridge.define(reg::kBridgeMchbar);
    bridge.define(reg::kBridgeGmchControl).width(2);
    bridge.define(reg::kBridgeDeven);
    bridge.define(reg::kBridgeDrb3).width(1);
    bridge.define(reg::kBridgeEsmramcI830).width(1);
    bridge.define(reg::kBridgeEsmramc845).width(1);
    bridge.define(reg::kBridgeToud).width(2);
    bridge1.define(reg::kBridgeF1Drb3).width(1);
    bridge1.define(reg::kBridgeF1Esmramc).width(1);
    device.define(reg::kDeviceBsm);
    mmio.define(reg::kPgtblCtl);
    mmio.define(reg::kGen2LocalMemoryChannel).width(1);
  }
  MemorySources sources(uint64_t aperture = 0) {
    MemorySources s;
    s.bridge = &bridge;
    s.bridge_function1 = &bridge1;
    s.device = &device;
    s.mmio = &mmio;
    s.aperture_bytes = aperture;
    return s;
  }
  bool clean() const { return bridge.violations().empty() && bridge1.violations().empty() && device.violations().empty() && mmio.violations().empty(); }
};

uint64_t size_of(uint16_t id, uint16_t control) {
  uint64_t bytes = 0;
  bool local = false;
  if (decode_stolen_size(chip_of(id), control, &bytes, &local) != Status::Ok) return ~uint64_t{0};
  return local ? ~uint64_t{1} : bytes;
}
constexpr uint64_t kBad = ~uint64_t{0}, kLocal = ~uint64_t{1};

void test_stolen_size_rows() {
  // i830, 845G: bits 6:4.
  for (uint16_t id : {uint16_t{0x3577}, uint16_t{0x2562}}) {
    CHECK(size_of(id, 0x00) == 0);
    CHECK(size_of(id, 0x10) == kLocal);
    CHECK(size_of(id, 0x20) == 512 * KiB);
    CHECK(size_of(id, 0x30) == MiB);
    CHECK(size_of(id, 0x40) == 8 * MiB);
    CHECK(size_of(id, 0x50) == kBad && size_of(id, 0x60) == kBad && size_of(id, 0x70) == kBad);
    CHECK(size_of(id, 0x80 | 0x30) == MiB);   // bit 7 is not in the field
  }
  // 85x, 865G, Gen3: bits 7:4.
  const uint64_t mib[16] = {0, 1, 4, 8, 16, 32, 48, 64, 128, 256, 96, 160, 224, 352, 0, 0};
  for (uint16_t id : {uint16_t{0x3582}, uint16_t{0x2572}, uint16_t{0x2582}, uint16_t{0x27a2}, uint16_t{0x29c2}, uint16_t{0xa011}}) {
    for (uint16_t code = 0; code < 14; ++code) CHECK(size_of(id, static_cast<uint16_t>(code << 4)) == mib[code] * MiB);
    CHECK(size_of(id, 0xe0) == kBad && size_of(id, 0xf0) == kBad);
    CHECK(size_of(id, 0x0f | 0x30) == 8 * MiB);   // other bits ignored
  }
}

void test_local_memory_size() {
  CHECK(local_memory_bytes(0x00) == 0);
  CHECK(local_memory_bytes(0x08) == 16 * MiB);
  CHECK(local_memory_bytes(0x10) == 32 * MiB);
  CHECK(local_memory_bytes(0x18) == 64 * MiB);
  CHECK(local_memory_bytes(0x38) == 128 * MiB);
  CHECK(local_memory_bytes(0x28) == 32 * MiB);
  CHECK(local_memory_bytes(0xc7 | 0x08) == 16 * MiB);   // bits outside 5:3 ignored
}

void test_g33_gtt_sizes() {
  CHECK(g33_gtt_table_bytes(0x0) == 512 * KiB);
  CHECK(g33_gtt_table_bytes(0x2) == 256 * KiB);
  CHECK(g33_gtt_table_bytes(0x4) == 128 * KiB);
  CHECK(g33_gtt_table_bytes(0x5) == 128 * KiB);   // bit 0 is the enable bit
  for (uint32_t code = 3; code < 8; ++code) CHECK(g33_gtt_table_bytes(code << 1) == 0);
}

void test_i830_stolen_base_with_tseg() {
  Machine m;
  const Chip chip = chip_of(0x3577);
  m.bridge.poke(reg::kBridgeGmchControl, 0x30 | reg::kGmchEnable);           // 1 MiB, 128 MiB aperture
  m.bridge.poke(reg::kBridgeDrb3, 8);                                         // 256 MiB of RAM
  m.bridge.poke(reg::kBridgeEsmramcI830, 0x3);                                // TSEG on, 1 MiB
  m.mmio.poke(reg::kPgtblCtl, 0x0f000001);                                    // GTT elsewhere
  MemoryLayout layout;
  CHECK(probe_memory(chip, m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_field_bytes == MiB);
  CHECK(layout.stolen_base == 256 * MiB - MiB - MiB);
  CHECK(layout.stolen_bytes == MiB && layout.stolen_usable);
  CHECK(layout.mappable_entries == 128 * MiB / 4096 && layout.total_entries == layout.mappable_entries);
  CHECK(layout.gtt_bus == 0x0f000000 && layout.gtt_in_stolen_bytes == 0);
  CHECK(layout.pgtbl_ctl == 0x0f000001);
  // 512 KiB TSEG; 64 MiB aperture.
  m.bridge.poke(reg::kBridgeEsmramcI830, 0x1);
  m.bridge.poke(reg::kBridgeGmchControl, 0x30 | reg::kGmchEnable | reg::kGmchGen2Aperture64);
  CHECK(probe_memory(chip, m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 256 * MiB - 512 * KiB - MiB);
  CHECK(layout.mappable_entries == 64 * MiB / 4096);
  // TSEG off.
  m.bridge.poke(reg::kBridgeEsmramcI830, 0x2);
  CHECK(probe_memory(chip, m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 255 * MiB);
  CHECK(m.clean());
}

void test_845_and_865_bases() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x40);   // 8 MiB
  m.bridge.poke(reg::kBridgeDrb3, 16);            // 512 MiB
  m.bridge.poke(reg::kBridgeEsmramc845, 0x5);     // TSEG 512 KiB
  m.mmio.poke(reg::kPgtblCtl, 0x0f000001);   // GTT outside stolen memory
  MemoryLayout layout;
  CHECK(probe_memory(chip_of(0x2562), m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 512 * MiB - 512 * KiB - 8 * MiB);
  m.bridge.poke(reg::kBridgeEsmramc845, 0x7);     // 1 MiB
  CHECK(probe_memory(chip_of(0x2562), m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 512 * MiB - MiB - 8 * MiB);
  m.bridge.poke(reg::kBridgeEsmramc845, 0x3);     // code 1: not a listed size
  CHECK(probe_memory(chip_of(0x2562), m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 512 * MiB - 8 * MiB);
  // 865G: TOUD * 64 KiB + TSEG.
  m.bridge.poke(reg::kBridgeGmchControl, 0x50);   // 32 MiB
  m.bridge.poke(reg::kBridgeToud, 0x1e00);        // 480 MiB
  m.bridge.poke(reg::kBridgeEsmramc845, 0x7);
  CHECK(probe_memory(chip_of(0x2572), m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 480 * MiB + MiB && layout.stolen_bytes == 32 * MiB);
  CHECK(m.clean());
}

void test_85x_uses_function1() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x50);   // 32 MiB
  m.bridge1.poke(reg::kBridgeF1Drb3, 8);          // 256 MiB
  m.bridge1.poke(reg::kBridgeF1Esmramc, 1);       // 1 MiB TSEG
  m.bridge.poke(reg::kBridgeDrb3, 0x55);          // function 0's DRB3 must not be used
  m.mmio.poke(reg::kPgtblCtl, 0x01000001);
  MemoryLayout layout;
  CHECK(probe_memory(chip_of(0x3582), m.sources(), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 256 * MiB - MiB - 32 * MiB);
  CHECK(m.bridge.read_count(reg::kBridgeDrb3) == 0);
  // Without function 1.
  MemorySources s = m.sources();
  s.bridge_function1 = nullptr;
  CHECK(probe_memory(chip_of(0x3582), s, &layout) == Status::BadArgument);
  // A stolen range larger than the RAM below it.
  m.bridge1.poke(reg::kBridgeF1Drb3, 1);          // 32 MiB of RAM, 33 MiB needed
  CHECK(probe_memory(chip_of(0x3582), m.sources(), &layout) == Status::Invalid);
  CHECK(m.clean());
}

void test_local_memory() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x10);
  m.mmio.poke(reg::kGen2LocalMemoryChannel, 0x38);
  m.mmio.poke(reg::kPgtblCtl, 0x1);
  MemoryLayout layout;
  CHECK(probe_memory(chip_of(0x3577), m.sources(), &layout) == Status::Ok);
  CHECK(layout.local_memory && layout.local_memory_bytes == 128 * MiB);
  CHECK(layout.stolen_bytes == 0 && !layout.stolen_usable);
  CHECK(m.bridge.read_count(reg::kBridgeDrb3) == 0);
}

void test_gen3_bsm_and_entries() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x70);   // 64 MiB
  m.device.poke(reg::kDeviceBsm, 0x3f8fffff);
  m.mmio.poke(reg::kPgtblCtl, 0x1ff80001);
  MemoryLayout layout;
  CHECK(probe_memory(chip_of(0x2772), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 0x3f800000 && layout.stolen_bytes == 64 * MiB);
  CHECK(layout.mappable_entries == 65536 && layout.total_entries == 65536);
  CHECK(layout.gtt_table_bytes() == 256 * KiB && layout.gtt_bus == 0x1ff80000);
  // No aperture size: BadArgument; an aperture that is not a whole number of pages too.
  CHECK(probe_memory(chip_of(0x2772), m.sources(0), &layout) == Status::BadArgument);
  CHECK(probe_memory(chip_of(0x2772), m.sources(100), &layout) == Status::BadArgument);
  MemorySources s = m.sources(256 * MiB);
  s.device = nullptr;
  CHECK(probe_memory(chip_of(0x2772), s, &layout) == Status::BadArgument);
  // VT-d translating: stolen memory is not used.
  s = m.sources(256 * MiB);
  s.vtd_active = true;
  CHECK(probe_memory(chip_of(0x2772), s, &layout) == Status::Ok);
  CHECK(layout.stolen_bytes == 64 * MiB && !layout.stolen_usable);
  CHECK(m.clean());
}

void test_g33_total_entries_from_pgtbl() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x50);
  m.device.poke(reg::kDeviceBsm, 0x7e000000);
  MemoryLayout layout;
  m.mmio.poke(reg::kPgtblCtl, 0x0);   // 512 KiB of table: 128K entries, 512 MiB of address space
  CHECK(probe_memory(chip_of(0x29c2), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.total_entries == 128 * 1024 && layout.mappable_entries == 64 * 1024);
  CHECK(layout.address_space() == 512 * MiB && layout.mappable_bytes() == 256 * MiB);
  CHECK(layout.gtt_bus == 0 && layout.gtt_in_stolen_bytes == 0);   // G33: no exclusion
  m.mmio.poke(reg::kPgtblCtl, 0x2);   // 256 KiB
  CHECK(probe_memory(chip_of(0xa001), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.total_entries == 64 * 1024);
  m.mmio.poke(reg::kPgtblCtl, 0x4);   // 128 KiB: 32K entries, smaller than a 256 MiB aperture
  CHECK(probe_memory(chip_of(0xa001), m.sources(256 * MiB), &layout) == Status::Invalid);
  CHECK(probe_memory(chip_of(0xa001), m.sources(128 * MiB), &layout) == Status::Ok);
  m.mmio.poke(reg::kPgtblCtl, 0x6);   // 1 MiB: a later chip's code
  CHECK(probe_memory(chip_of(0x29c2), m.sources(256 * MiB), &layout) == Status::Invalid);
}

void test_gtt_inside_stolen() {
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x50);       // 32 MiB at 0x3e000000
  m.device.poke(reg::kDeviceBsm, 0x3e000000);
  MemoryLayout layout;
  // GTT (256 KiB) at the top of stolen memory: the lower piece is kept.
  m.mmio.poke(reg::kPgtblCtl, 0x3ffc0001);
  CHECK(probe_memory(chip_of(0x2582), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.gtt_in_stolen_base == 0x3ffc0000 && layout.gtt_in_stolen_bytes == 256 * KiB);
  CHECK(layout.stolen_base == 0x3e000000 && layout.stolen_bytes == 32 * MiB - 256 * KiB);
  // GTT at the bottom: the upper piece is kept.
  m.mmio.poke(reg::kPgtblCtl, 0x3e000001);
  CHECK(probe_memory(chip_of(0x2582), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 0x3e040000 && layout.stolen_bytes == 32 * MiB - 256 * KiB);
  // In the middle, nearer the top: the lower piece is larger.
  m.mmio.poke(reg::kPgtblCtl, 0x3f800001);
  CHECK(probe_memory(chip_of(0x2582), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.stolen_base == 0x3e000000 && layout.stolen_bytes == 0x3f800000 - 0x3e000000);
  // Overlapping the top edge only partly.
  m.mmio.poke(reg::kPgtblCtl, 0x3fff0001);
  CHECK(probe_memory(chip_of(0x2582), m.sources(256 * MiB), &layout) == Status::Ok);
  CHECK(layout.gtt_in_stolen_bytes == 64 * KiB && layout.stolen_bytes == 32 * MiB - 64 * KiB);
}

void test_dead_device() {
  for (int which = 0; which < 4; ++which) {
    Machine m;
    m.bridge.poke(reg::kBridgeGmchControl, 0x50);
    m.mmio.poke(reg::kPgtblCtl, 0x1);
    m.device.poke(reg::kDeviceBsm, 0x3e000000);
    RegisterModel* dead[] = {&m.bridge, &m.mmio, &m.device, &m.bridge};
    dead[which]->set_dead(true);
    MemoryLayout layout;
    const Status s = probe_memory(chip_of(which == 3 ? 0x3577 : 0x2772), m.sources(256 * MiB), &layout);
    CHECK(s == Status::Dead);
  }
  // i830 with a dead DRB3 only.
  Machine m;
  m.bridge.poke(reg::kBridgeGmchControl, 0x30);
  m.bridge.poke(reg::kBridgeDrb3, 0xff);
  MemoryLayout layout;
  CHECK(probe_memory(chip_of(0x3577), m.sources(), &layout) == Status::Dead);
  // Invalid stolen code.
  m.bridge.poke(reg::kBridgeGmchControl, 0x60);
  CHECK(probe_memory(chip_of(0x3577), m.sources(), &layout) == Status::Invalid);
  MemorySources none;
  CHECK(probe_memory(chip_of(0x3577), none, &layout) == Status::BadArgument);
}

// --- MCHBAR (4.4)

struct FakeSpace final : IIntelGen3BusSpace {
  uint64_t next = 0xfed10000;
  bool full = false, reserved = false;
  uint64_t released = 0, released_bytes = 0;
  int allocations = 0;
  bool allocate(uint64_t bytes, uint64_t alignment, uint64_t limit, uint64_t* address) override {
    if (full || bytes != 16 * KiB || alignment != 16 * KiB || limit != (uint64_t{1} << 32)) return false;
    *address = next;
    ++allocations;
    return true;
  }
  void release(uint64_t address, uint64_t bytes) override { released = address, released_bytes = bytes; }
  bool reserved_by_firmware(uint64_t, uint64_t) override { return reserved; }
};

void test_mchbar_already_on() {
  RegisterModel bridge("bridge", 256);
  bridge.poke(reg::kBridgeMchbar, 0xfed14001);
  IntelGen3Mchbar window(chip_of(0x2772), bridge);
  FakeSpace space;
  CHECK(window.enable(&space) == Status::Ok);
  CHECK(!window.enabled_by_driver() && window.address() == 0xfed14000);
  CHECK(bridge.write_count() == 0 && space.allocations == 0);
  window.disable();
  CHECK(bridge.write_count() == 0);
  // 915: DEVEN bit 28 decides, not bit 0 of 0x44.
  RegisterModel b915("bridge", 256);
  b915.poke(reg::kBridgeMchbar, 0xfed14000);
  b915.poke(reg::kBridgeDeven, 1u << 28 | 0x1b);
  IntelGen3Mchbar w915(chip_of(0x2592), b915);
  CHECK(w915.enable(&space) == Status::Ok && !w915.enabled_by_driver() && b915.write_count() == 0);
}

void test_mchbar_reserved_address_kept() {
  RegisterModel bridge("bridge", 256);
  bridge.poke(reg::kBridgeMchbar, 0xfed14000);
  FakeSpace space;
  space.reserved = true;
  IntelGen3Mchbar window(chip_of(0x29c2), bridge);
  CHECK(window.enable(&space) == Status::Ok);
  CHECK(window.enabled_by_driver() && window.address() == 0xfed14000 && space.allocations == 0);
  CHECK(bridge.wrote_exactly({{reg::kBridgeMchbar, 0xfed14001}}));
  window.disable();
  CHECK(bridge.peek(reg::kBridgeMchbar) == 0xfed14000 && space.released == 0);
}

void test_mchbar_allocated() {
  RegisterModel bridge("bridge", 256);
  FakeSpace space;
  IntelGen3Mchbar window(chip_of(0x2772), bridge);
  CHECK(window.enable(&space) == Status::Ok);
  CHECK(space.allocations == 1 && window.address() == 0xfed10000);
  CHECK(bridge.wrote_exactly({{reg::kBridgeMchbar, 0xfed10000}, {reg::kBridgeMchbar, 0xfed10001}}));
  window.disable();
  CHECK(bridge.peek(reg::kBridgeMchbar) == 0 && space.released == 0xfed10000 && space.released_bytes == 16 * KiB);
  // An address the firmware does not reserve is replaced.
  RegisterModel b2("bridge", 256);
  b2.poke(reg::kBridgeMchbar, 0xe0000000);
  IntelGen3Mchbar w2(chip_of(0x2772), b2);
  CHECK(w2.enable(&space) == Status::Ok && w2.address() == 0xfed10000);
  // 915GM: the address goes to 0x44, the enable to DEVEN.
  RegisterModel b915("bridge", 256);
  b915.poke(reg::kBridgeDeven, 0x1b);
  IntelGen3Mchbar w915(chip_of(0x2592), b915);
  CHECK(w915.enable(&space) == Status::Ok);
  CHECK(b915.wrote_exactly({{reg::kBridgeMchbar, 0xfed10000}, {reg::kBridgeDeven, 0x1000001b}}));
  w915.disable();
  CHECK(b915.peek(reg::kBridgeDeven) == 0x1b && b915.peek(reg::kBridgeMchbar) == 0);
}

void test_mchbar_failures() {
  RegisterModel bridge("bridge", 256);
  IntelGen3Mchbar window(chip_of(0x2772), bridge);
  CHECK(window.enable(nullptr) == Status::Unsupported);
  FakeSpace space;
  space.full = true;
  CHECK(window.enable(&space) == Status::NoSpace);
  CHECK(bridge.write_count() == 0 && !window.enabled_by_driver());
  space.full = false;
  space.next = 0xfed10100;   // misaligned answer
  CHECK(window.enable(&space) == Status::Invalid && space.released == 0xfed10100);
  // Firmware address but no bus space service: kept as is.
  RegisterModel b2("bridge", 256);
  b2.poke(reg::kBridgeMchbar, 0xfed14000);
  IntelGen3Mchbar w2(chip_of(0x2772), b2);
  CHECK(w2.enable(nullptr) == Status::Ok && b2.peek(reg::kBridgeMchbar) == 0xfed14001);
  RegisterModel dead("bridge", 256);
  dead.set_dead(true);
  IntelGen3Mchbar w3(chip_of(0x2772), dead);
  CHECK(w3.enable(&space) == Status::Dead);
}

}  // namespace

int main() {
  test_stolen_size_rows();
  test_local_memory_size();
  test_g33_gtt_sizes();
  test_i830_stolen_base_with_tseg();
  test_845_and_865_bases();
  test_85x_uses_function1();
  test_local_memory();
  test_gen3_bsm_and_entries();
  test_g33_total_entries_from_pgtbl();
  test_gtt_inside_stolen();
  test_dead_device();
  test_mchbar_already_on();
  test_mchbar_reserved_address_kept();
  test_mchbar_allocated();
  test_mchbar_failures();
  if (g_failed) {
    printf("IntelGen3MemoryTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3MemoryTest: all checks passed\n");
  return 0;
}
