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

// Host test of AmdNavi1xPost (docs/Hardware/AMD/Navi1x.md 7.1 step 3, AtomBios.md 7.4 to 7.6): the interpreter's host over the unit's
// register BAR model (registers by dword index, no PLL or MC space, the PCI configuration space in 1-, 2- and 4-byte accesses with the
// status half of the command dword never written back, every malformed access refused), and post_card() on atomfirmware images built
// with the AtomBios unit's image builder: a posted card left alone, an unposted one posted by the legacy ASIC_Init form with the boot
// clocks in its parameter space, the post after a reset (bit 9 set or not, the hung flag cleared), and every failure (no firmware_info,
// no boot clocks, no ASIC_Init, a run that fails, each allocation failing).
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPost.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi1x;
using namespace amdatomtest;
namespace atom = hardware::amd_atom;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratchBase = 0x4E8;   // the image's bios_scratch_reg_startaddr (dword index)
constexpr uint32_t kSclk = 0x1A2B3, kMclk = 0x4C5D6;

// A configuration space of 4 KiB behind IPciBus; every write is logged.
class ConfigPci final : public IPciBus {
 public:
  mutable uint8_t space[kPciConfigBytes] = {};
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  const char* name() const override { return "config"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{space[offset + i]} << (8 * i);
    return v;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    writes.push_back({offset, value});
    for (uint32_t i = 0; i < 4; ++i) space[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
};

struct Rig {
  drivertest::RegisterModel bar{"navi1x", 0x80000};
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio{bar, time};
  ConfigPci pci;
  AmdNavi1xAtomHost host{mmio, &pci, PciAddress{0, 3, 0}};
  drivertest::DmaArena arena{1u << 20};
  std::vector<uint8_t> bytes;
  atom::AmdAtomImage image;
};

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) out.insert(out.end(), {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  return out;
}

// firmware_info 3.1 (72 bytes): revision, boot sclk/mclk, capability, parser entry, the scratch base.
std::vector<uint8_t> firmware_info(uint32_t sclk, uint32_t mclk, uint32_t scratch_base) {
  std::vector<uint8_t> body = words({0x00010203, sclk, mclk, 0, 0, scratch_base});
  body.resize(72 - 4, 0);
  return body;
}

// ASIC_Init: REG[0x100] <- PS0, REG[0x101] <- PS1, REG[kScratchBase + 7] |= 0x200 (ATOM_S7_ASIC_INIT_COMPLETE_MASK).
std::vector<uint8_t> asic_init_code() {
  const uint32_t s7 = kScratchBase + 7;
  return {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kMove + kDReg, attr(kSPs), 0x01, 0x01, 1,
          kOr + kDReg, attr(kSImm, 1, 0), lo(s7), hi(s7), 0x00, 0x02, kEot};
}

ImageBuilder atomfirmware_builder() {
  ImageBuilder b;
  b.bytes()[ImageBuilder::kRomHeader + 2] = 2;   // ROM header 2.x: an atomfirmware image
  return b;
}

bool open(Rig& rig, ImageBuilder& b) {
  rig.bytes = b.build();
  return rig.image.open(ConstByteView(rig.bytes.data(), rig.bytes.size())) == atom::AtomError::None;
}

// A complete image: firmware_info and ASIC_Init.
ImageBuilder full_image() {
  ImageBuilder b = atomfirmware_builder();
  b.data(atom::data::kFirmwareInfo, firmware_info(kSclk, kMclk, kScratchBase), 3, 1);
  b.command(atom::command::kASIC_Init, asic_init_code(), 0, 64);
  return b;
}

void test_host() {
  Rig rig;
  // Registers by dword index.
  rig.bar.poke(0x1234 * 4, 0xCAFEF00D);
  CHECK(rig.host.read_register(0x1234) == 0xCAFEF00D);
  rig.host.write_register(0x1235, 0x11223344);
  CHECK(rig.bar.peek(0x1235 * 4) == 0x11223344);
  // No PLL or MC operand space.
  uint32_t v = 7;
  CHECK(!rig.host.read_pll(3, &v) && v == 0 && !rig.host.write_pll(3, 1));
  v = 7;
  CHECK(!rig.host.read_mc(3, &v) && v == 0 && !rig.host.write_mc(3, 1));
  // Configuration reads of each width.
  for (uint32_t i = 0; i < 8; ++i) rig.pci.space[0x40 + i] = static_cast<uint8_t>(0x10 + i);
  CHECK(rig.host.read_config(0x40, 4, &v) && v == 0x13121110);
  CHECK(rig.host.read_config(0x42, 2, &v) && v == 0x1312);
  CHECK(rig.host.read_config(0x43, 1, &v) && v == 0x13);
  CHECK(rig.host.read_config(0xFFC, 4, &v) && v == 0);
  // Malformed reads: refused with 0.
  v = 9;
  CHECK(!rig.host.read_config(0x43, 2, &v) && v == 0);
  CHECK(!rig.host.read_config(0x41, 4, &v) && !rig.host.read_config(0x40, 3, &v) && !rig.host.read_config(0x40, 0, &v));
  CHECK(!rig.host.read_config(kPciConfigBytes, 1, &v) && !rig.host.read_config(0xFFFFFFFFu, 1, &v));
  // Writes: a dword as it is, narrower ones merged into their dword.
  CHECK(rig.host.write_config(0x40, 4, 0xA0B0C0D0) && rig.pci.writes.back() == std::make_pair(uint16_t{0x40}, 0xA0B0C0D0u));
  CHECK(rig.host.write_config(0x41, 1, 0x5A) && rig.pci.writes.back() == std::make_pair(uint16_t{0x40}, 0xA0B05AD0u));
  CHECK(rig.host.write_config(0x42, 2, 0x1234) && rig.pci.writes.back() == std::make_pair(uint16_t{0x40}, 0x12345AD0u));
  // The command register: the status half (write-one-to-clear error bits) is written back as 0.
  rig.pci.space[0x04] = 0x06;
  rig.pci.space[0x06] = 0x10;
  rig.pci.space[0x07] = 0xF9;   // error bits set
  CHECK(rig.host.write_config(0x04, 1, 0x07) && rig.pci.writes.back() == std::make_pair(uint16_t{0x04}, 0x00000007u));
  CHECK(rig.host.write_config(0x04, 2, 0x0406) && rig.pci.writes.back() == std::make_pair(uint16_t{0x04}, 0x00000406u));
  // ... but a write of the status half itself goes through as asked.
  CHECK(rig.host.write_config(0x06, 2, 0x8000) && (rig.pci.writes.back().second >> 16) == 0x8000);
  // Malformed writes: nothing written.
  const size_t written = rig.pci.writes.size();
  CHECK(!rig.host.write_config(0x43, 2, 1) && !rig.host.write_config(0x42, 4, 1) && !rig.host.write_config(0x40, 3, 1));
  CHECK(!rig.host.write_config(kPciConfigBytes, 4, 1) && rig.pci.writes.size() == written);
  // No PCI bus: every config access refused.
  AmdNavi1xAtomHost alone(rig.mmio, nullptr, PciAddress{});
  CHECK(!alone.read_config(0, 4, &v) && v == 0 && !alone.write_config(0, 4, 1));
}

void test_posted_card() {
  Rig rig;
  ImageBuilder b = full_image();
  CHECK(open(rig, b));
  rig.bar.poke((kScratchBase + 7) * 4, 0x200);   // ATOM_S7_ASIC_INIT_COMPLETE_MASK: posted by the system firmware
  const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, false);
  CHECK(r.ok() && !r.needed && !r.posted && r.scratch_base == kScratchBase);
  CHECK(rig.bar.peek(0x100 * 4) == 0 && rig.arena.live_heap_allocations() == 0);
}

void test_unposted_card() {
  Rig rig;
  ImageBuilder b = full_image();
  CHECK(open(rig, b));
  const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, false);
  CHECK(r.ok() && r.needed && r.posted && r.run.ok() && r.run.table == atom::command::kASIC_Init);
  // The legacy form: PS0 = the boot engine clock, PS1 = the boot memory clock (no engine or memory flags in bits 31:24).
  CHECK(rig.bar.peek(0x100 * 4) == kSclk && rig.bar.peek(0x101 * 4) == kMclk);
  CHECK((rig.bar.peek((kScratchBase + 7) * 4) & 0x200) != 0);
  // The hung flag is not touched outside a reset.
  CHECK(rig.bar.peek((kScratchBase + 3) * 4) == 0);
  // The interpreter and its scratch are gone.
  CHECK(rig.arena.live_heap_allocations() == 0);
}

void test_after_reset() {
  for (const bool bit9 : {false, true}) {
    Rig rig;
    ImageBuilder b = full_image();
    CHECK(open(rig, b));
    if (bit9) rig.bar.poke((kScratchBase + 7) * 4, 0x200);   // a stale "posted" left by the previous owner
    rig.bar.poke((kScratchBase + 3) * 4, atom::legacy::ATOM_S3_ASIC_GUI_ENGINE_HUNG | 0x5);
    const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, true);
    CHECK(r.ok() && r.needed && r.posted);
    CHECK(rig.bar.peek(0x100 * 4) == kSclk && rig.bar.peek(0x101 * 4) == kMclk);
    // ATOM_S3_ASIC_GUI_ENGINE_HUNG cleared, the other bits kept.
    CHECK(rig.bar.peek((kScratchBase + 3) * 4) == 0x5);
  }
}

void test_failures() {
  {
    // An atomfirmware image without firmware_info: no scratch base (7.5), nothing run.
    Rig rig;
    ImageBuilder b = atomfirmware_builder();
    b.command(atom::command::kASIC_Init, asic_init_code(), 0, 64);
    CHECK(open(rig, b));
    const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, false);
    CHECK(r.step == PostStep::kScratch && !r.needed && !r.posted && rig.bar.peek(0x100 * 4) == 0);
    CHECK(rig.arena.live_heap_allocations() == 0);
  }
  {
    // firmware_info too short for the scratch base.
    Rig rig;
    ImageBuilder b = atomfirmware_builder();
    b.data(atom::data::kFirmwareInfo, words({0x00010203, kSclk, kMclk}), 3, 1);
    CHECK(open(rig, b));
    CHECK(post_card(rig.image, rig.host, rig.time, rig.arena, false).step == PostStep::kScratch);
  }
  {
    // No boot clocks: ASIC_Init is not executed (7.6 legacy step 1).
    for (const auto& [sclk, mclk] : {std::pair<uint32_t, uint32_t>{0, kMclk}, {kSclk, 0}}) {
      Rig rig;
      ImageBuilder b = atomfirmware_builder();
      b.data(atom::data::kFirmwareInfo, firmware_info(sclk, mclk, kScratchBase), 3, 1);
      b.command(atom::command::kASIC_Init, asic_init_code(), 0, 64);
      CHECK(open(rig, b));
      const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, false);
      CHECK(r.step == PostStep::kAsicInit && r.error == atom::AtomError::NoClocks && r.needed && !r.posted);
      CHECK(rig.bar.peek((kScratchBase + 7) * 4) == 0 && rig.arena.live_heap_allocations() == 0);
    }
  }
  {
    // No ASIC_Init table.
    Rig rig;
    ImageBuilder b = atomfirmware_builder();
    b.data(atom::data::kFirmwareInfo, firmware_info(kSclk, kMclk, kScratchBase), 3, 1);
    CHECK(open(rig, b));
    const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, true);
    CHECK(r.step == PostStep::kAsicInit && r.error != atom::AtomError::None && !r.posted);
  }
  {
    // A run that fails (an undefined opcode): the failing table is reported and, after a reset, the hung flag stays set.
    Rig rig;
    ImageBuilder b = atomfirmware_builder();
    b.data(atom::data::kFirmwareInfo, firmware_info(kSclk, kMclk, kScratchBase), 3, 1);
    b.command(atom::command::kASIC_Init, {0xFF, kEot}, 0, 64);
    CHECK(open(rig, b));
    rig.bar.poke((kScratchBase + 3) * 4, atom::legacy::ATOM_S3_ASIC_GUI_ENGINE_HUNG);
    const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, true);
    CHECK(r.step == PostStep::kAsicInit && !r.run.ok() && r.run.table == atom::command::kASIC_Init && !r.posted);
    CHECK(rig.bar.peek((kScratchBase + 3) * 4) == atom::legacy::ATOM_S3_ASIC_GUI_ENGINE_HUNG);
    CHECK(rig.arena.live_heap_allocations() == 0);
  }
  {
    // Every allocation failing in turn until the post goes through.
    bool posted = false;
    for (uint32_t n = 0; n < 16 && !posted; ++n) {
      Rig rig;
      ImageBuilder b = full_image();
      CHECK(open(rig, b));
      rig.arena.fail_after(n);
      const PostReport r = post_card(rig.image, rig.host, rig.time, rig.arena, false);
      rig.arena.clear_failures();
      if (r.ok()) {
        posted = r.posted;
      } else {
        CHECK(r.step == PostStep::kOutOfMemory && r.error == atom::AtomError::OutOfMemory && !r.posted);
        CHECK(rig.bar.peek(0x100 * 4) == 0);
      }
      CHECK(rig.arena.live_heap_allocations() == 0);
    }
    CHECK(posted);
  }
  CHECK(post_step_name(PostStep::kAsicInit) != nullptr && post_step_name(static_cast<PostStep>(99)) != nullptr);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_host();
  test_posted_card();
  test_unposted_card();
  test_after_reset();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi1xPostTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPostTest: all passed\n");
  return 0;
}
