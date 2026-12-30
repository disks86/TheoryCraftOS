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

// The ATOM plumbing and the display bring-up of docs/Hardware/AMD/R600R700.md (7.1 steps 1 and 2, 12, 18 step 5): the interpreter's
// host (registers by dword through AmdR600Mmio, out-of-range indices counted, PCI configuration reads and writes of 1, 2 and 4 bytes
// with read-modify-write, no PLL, MC only on RS780/RS880), the RadeonKmsCore runner over the real interpreter (parameter space in and
// out, revisions, missing tables, failures counted), the option-ROM copy (signature, declared length, truncation), the BIOS sources
// (ROM BAR sizing and enable with the value put back, the IGP aperture, the legacy shadow only for the boot VGA device), and the
// display stack: no BIOS, a bad BIOS, a post that fails, a post that runs, no monitor, and every allocation failing in turn with
// nothing leaked.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600Bios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Atom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DisplayStack.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// One function's configuration space with a sizable ROM BAR (`rom_bytes`, 0: none).
class ConfigPci final : public IPciBus {
 public:
  explicit ConfigPci(uint32_t rom_bytes = 0, uint32_t rom_base = 0) : rom_mask_(rom_bytes ? ~(rom_bytes - 1) & kPciRomAddressMask : 0) {
    config_[0] = 0x94401002u;
    config_[1] = 0x00100007u;   // I/O, memory, bus master
    config_[2] = 0x03000000u;
    config_[kPciRomBar >> 2] = rom_base & rom_mask_;
  }
  const char* name() const override { return "config-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(lock_);
    return offset < 256 && (offset & 3) == 0 ? config_[offset >> 2] : 0xFFFFFFFFu;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (offset >= 256 || (offset & 3) != 0) return;
    if (offset == kPciRomBar) {
      value = (value & (rom_mask_ | kPciRomEnable));
      enables_ += (value & kPciRomEnable) != 0;
    }
    config_[offset >> 2] = value;
    ++writes_;
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
  uint32_t value(uint16_t offset) const { return config_[offset >> 2]; }
  uint32_t enables() const { return enables_; }
  uint32_t writes() const { return writes_; }

 private:
  uint32_t rom_mask_;
  mutable std::mutex lock_;
  mutable uint32_t config_[64] = {};
  mutable uint32_t enables_ = 0, writes_ = 0;
};

// A mapper that hands out host memory for chosen physical ranges.
class HostMapper final : public IRegisterMapper {
 public:
  void add(uint64_t physical, std::vector<uint8_t>* bytes) { ranges_.push_back({physical, bytes}); }
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    ++maps_;
    for (const Range& r : ranges_) {
      if (physical >= r.physical && physical - r.physical + length <= r.bytes->size()) {
        *region = MmioRegion(reinterpret_cast<uint64_t>(r.bytes->data() + (physical - r.physical)), length);
        return true;
      }
    }
    return false;
  }
  uint32_t maps() const { return maps_; }

 private:
  struct Range {
    uint64_t physical;
    std::vector<uint8_t>* bytes;
  };
  std::vector<Range> ranges_;
  uint32_t maps_ = 0;
};

class FakeSources final : public amd_radeon::IAmdRadeonBiosSources {
 public:
  std::vector<uint8_t> rom;
  bool atrm(ByteBuffer&) override { return false; }
  bool vfct(ByteBuffer&) override { return false; }
  bool expansion_rom(ByteBuffer& out) override { return !rom.empty() && copy_rom_image(ConstByteView(rom.data(), rom.size()), out); }
  bool platform_rom(ByteBuffer&) override { return false; }
  bool read_aperture(ByteView) override { return false; }
};

struct Gpu {
  AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  RegisterModel bar{"bar2", 0x10000};
  FakeDriverTime time;
  AmdR600Mmio mmio{bar, chip, time};
};

void test_host() {
  Gpu g;
  ConfigPci pci;
  AmdR600AtomHost host(g.mmio, &pci, PciAddress{1, 0, 0});
  host.write_register(0x1724 / 4, 0xAABBCCDD);
  CHECK(g.bar.peek(0x1724) == 0xAABBCCDD);
  CHECK(host.read_register(0x1724 / 4) == 0xAABBCCDD);
  CHECK(host.out_of_range() == 0);
  (void)host.read_register(0x40000000u);
  host.write_register(0xFFFFFFFFu, 1);
  CHECK(host.out_of_range() == 2);
  uint32_t v = 0;
  CHECK(!host.read_pll(0, &v) && !host.write_pll(0, 1));
  CHECK(!host.read_mc(0, &v) && !host.write_mc(0, 1));   // a discrete RV770 has no indexed MC for the interpreter
  CHECK(host.read_config(0, 4, &v) && v == 0x94401002u);
  CHECK(host.read_config(2, 2, &v) && v == 0x9440);
  CHECK(host.read_config(3, 1, &v) && v == 0x94);
  CHECK(!host.read_config(1, 2, &v) && !host.read_config(2, 4, &v) && !host.read_config(256, 1, &v) && !host.read_config(0, 3, &v));
  CHECK(host.write_config(0x3C, 1, 0x0B) && (pci.value(0x3C) & 0xFF) == 0x0B);
  CHECK(host.write_config(0x3E, 2, 0x1234) && (pci.value(0x3C) >> 16) == 0x1234 && (pci.value(0x3C) & 0xFF) == 0x0B);
  CHECK(!host.write_config(0x3F, 2, 0));
  AmdR600AtomHost no_pci(g.mmio, nullptr, PciAddress{1, 0, 0});
  CHECK(!no_pci.read_config(0, 4, &v) && !no_pci.write_config(0, 4, 0));
}

void test_runner() {
  Gpu g;
  ImageBuilder ib;
  // Table 12 (SetPixelClock, 1.3): register 0x3A0 = PS dword 0, then PS dword 1 = PS dword 0 (an output).
  ib.command(12, {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(0x3A0), hi(0x3A0), 0,
                  static_cast<uint8_t>(kMove + kDPs), attr(kSPs), 1, 0, kEot}, 0, 8, 1, 3);
  // Table 35 runs off the end of the image's operations: an unknown opcode.
  ib.command(35, {0xFE, kEot}, 0, 4, 1, 1);
  std::vector<uint8_t> bytes = ib.build();
  amd_atom::AmdAtomImage image;
  CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None);
  ConfigPci pci;
  AmdR600AtomHost host(g.mmio, &pci, PciAddress{1, 0, 0});
  amd_r600_test::FakeAmdR600Alloc alloc;
  {
    amd_atom::AmdAtomInterpreter interpreter(image, host, g.time, alloc);
    CHECK(interpreter.initialize(amd_atom::AmdAtomInterpreter::Config()) == amd_atom::AtomError::None);
    AmdR600AtomRunner runner(interpreter, image);
    uint8_t frev = 0, crev = 0;
    CHECK(runner.table_revision(12, &frev, &crev) && frev == 1 && crev == 3);
    CHECK(!runner.table_revision(13, &frev, &crev));
    amd_radeon::AtomArgs args(8);
    args.put32(0, 0x11223344);
    CHECK(runner.run(12, args) == amd_radeon::AtomCall::Ok);
    CHECK(g.bar.peek(0x3A0 * 4) == 0x11223344);
    CHECK(args.get32(4) == 0x11223344);
    amd_radeon::AtomArgs none(4);
    CHECK(runner.run(13, none) == amd_radeon::AtomCall::NoTable);
    CHECK(runner.run(35, none) == amd_radeon::AtomCall::Failed);
    CHECK(runner.failures() == 1 && runner.last_failure().table == 35 && !runner.last_failure().ok());
    // A scratch read outside the scratch.
    uint8_t out[8];
    CHECK(runner.run(12, args, 0xFFFFFFF0u, ByteView(out, 8)) == amd_radeon::AtomCall::BadArgument);
  }
  CHECK(alloc.live() == 0);
}

void test_rom_copy() {
  amd_r600_test::FakeAmdR600Alloc alloc;
  ByteBuffer out(alloc);
  std::vector<uint8_t> rom(4096, 0xCC);
  rom[0] = 0x55, rom[1] = 0xAA, rom[2] = 4;   // 2 KiB declared
  CHECK(copy_rom_image(ConstByteView(rom.data(), rom.size()), out) && out.size() == 2048);
  rom[2] = 0;   // unknown: the whole window
  CHECK(copy_rom_image(ConstByteView(rom.data(), rom.size()), out) && out.size() == 4096);
  rom[2] = 200;   // more than the window: the window
  CHECK(copy_rom_image(ConstByteView(rom.data(), rom.size()), out) && out.size() == 4096);
  rom[1] = 0xAB;
  CHECK(!copy_rom_image(ConstByteView(rom.data(), rom.size()), out));
  rom[1] = 0xAA;
  for (size_t len = 0; len < 512; len += 37) CHECK(!copy_rom_image(ConstByteView(rom.data(), len), out));
}

void test_sources() {
  amd_r600_test::FakeAmdR600Alloc alloc;
  ByteBuffer out(alloc);
  std::vector<uint8_t> rom_bytes(128 * 1024, 0);
  rom_bytes[0] = 0x55, rom_bytes[1] = 0xAA, rom_bytes[2] = 128;   // 64 KiB
  HostMapper mapper;
  mapper.add(0xFE000000u, &rom_bytes);
  ConfigPci pci(128 * 1024, 0xFE000000u);
  std::vector<uint8_t> aperture(256 * 1024, 0x5A);
  {
    AmdR600BiosSources sources(pci, PciAddress{1, 0, 0}, &mapper, ConstByteView(aperture.data(), aperture.size()), false);
    CHECK(sources.rom_bar_bytes() == 128 * 1024);
    CHECK(pci.value(kPciRomBar) == 0xFE000000u);   // put back after sizing
    CHECK(sources.expansion_rom(out) && out.size() == 64 * 1024 && out.view()[1] == 0xAA);
    CHECK(pci.enables() == 1 && pci.value(kPciRomBar) == 0xFE000000u);   // enabled for the read only
    CHECK(!sources.atrm(out) && !sources.vfct(out));
    CHECK(!sources.platform_rom(out));   // not the boot VGA device
    std::vector<uint8_t> copy(1024, 0);
    CHECK(sources.read_aperture(ByteView(copy.data(), copy.size())) && copy[0] == 0x5A && copy[1023] == 0x5A);
    std::vector<uint8_t> big(512 * 1024, 0);
    CHECK(!sources.read_aperture(ByteView(big.data(), big.size())));
  }
  // No ROM BAR assigned; no mapper.
  ConfigPci none;
  AmdR600BiosSources no_rom(none, PciAddress{1, 0, 0}, &mapper, ConstByteView(), true);
  CHECK(no_rom.rom_bar_bytes() == 0 && !no_rom.expansion_rom(out));
  AmdR600BiosSources no_mapper(pci, PciAddress{1, 0, 0}, nullptr, ConstByteView(), true);
  CHECK(!no_mapper.expansion_rom(out) && pci.value(kPciRomBar) == 0xFE000000u);
#if defined(__x86_64__) || defined(__i386__)
  std::vector<uint8_t> shadow(128 * 1024, 0);
  shadow[0] = 0x55, shadow[1] = 0xAA, shadow[2] = 2;
  mapper.add(kLegacyShadow, &shadow);
  AmdR600BiosSources boot(none, PciAddress{1, 0, 0}, &mapper, ConstByteView(), true);
  CHECK(boot.platform_rom(out) && out.size() == 1024);
#endif
}

std::vector<uint8_t> stack_bios(bool asic_init) {
  ImageBuilder ib;
  namespace data = hardware::amd_atom::data;
  (void)ib.data(data::kGPIO_I2C_Info, amdr600test::gpio_i2c_body());
  (void)ib.data(data::kGPIO_Pin_LUT, amdr600test::pin_lut_body());
  (void)ib.data(data::kObject_Header, amdr600test::object_header(amdr600test::BoardOptions()).body(), 1, 3);
  (void)ib.data(data::kFirmwareInfo, amdr600test::firmware_info_body(amdr600test::BoardOptions()), 1, 4);
  // ASIC_Init: writes CONFIG_MEMSIZE (0x5428) = 256 MiB, as a post would.
  if (asic_init) ib.command(0, {static_cast<uint8_t>(kMove + kDReg), attr(kSImm), lo(0x5428 / 4), hi(0x5428 / 4), 0, 0, 0, 0x10, kEot}, 0, 64);
  std::vector<uint8_t> b = ib.build();
  // The BIOS checks of RadeonKmsCore 7.2: the PCI data structure at 0x18 ("PCIR", code type 0 at +0x14).
  b[0x18] = 0x80;
  b[0x19] = 0x00;
  b[0x80] = 'P', b[0x81] = 'C', b[0x82] = 'I', b[0x83] = 'R';
  b[0x80 + 0x14] = 0;
  return b;
}

void test_stack() {
  Gpu g;
  ConfigPci pci;
  amd_r600_test::FakeAmdR600Alloc alloc;
  std::vector<uint8_t> vram(16u << 20, 0);
  FakeSources sources;
  AmdR600DisplayInputs in;
  in.mmio = &g.mmio;
  in.allocator = &alloc;
  in.time = &g.time;
  in.pci = &pci;
  in.address = PciAddress{1, 0, 0};
  in.sources = &sources;
  in.memory.cpu = ByteView(vram.data(), vram.size());
  AmdR600DisplayStack stack;
  CHECK(stack.start(AmdR600DisplayInputs()) == AmdR600DisplayStatus::BadInputs);
  CHECK(stack.start(in) == AmdR600DisplayStatus::NoBios);
  sources.rom = std::vector<uint8_t>(4096, 0);
  sources.rom[0] = 0x55, sources.rom[1] = 0xAA, sources.rom[2] = 8;
  CHECK(stack.start(in) == AmdR600DisplayStatus::BadBios);
  // Not posted, no ASIC_Init: the post fails.
  sources.rom = stack_bios(false);
  CHECK(stack.start(in) == AmdR600DisplayStatus::PostFailed);
  CHECK(!stack.screen() && alloc.live() == 0);
  // ASIC_Init posts; no command tables for detection: no monitor, and everything released.
  sources.rom = stack_bios(true);
  CHECK(stack.start(in) == AmdR600DisplayStatus::NoMonitor);
  CHECK(g.bar.peek(0x5428) == 0x10000000u);
  CHECK(!stack.screen() && alloc.live() == 0);
  // Posted already: no ASIC_Init run.
  g.bar.poke(0x5428, 0x20000000u);
  CHECK(stack.start(in) == AmdR600DisplayStatus::NoMonitor && g.bar.peek(0x5428) == 0x20000000u);
  // Every allocation failing in turn: a clean failure, nothing leaked.
  for (int n = 0; n < 40; ++n) {
    alloc.fail_after(n);
    const AmdR600DisplayStatus s = stack.start(in);
    CHECK(s != AmdR600DisplayStatus::Ok);
    stack.stop();
    CHECK(alloc.live() == 0);
  }
  alloc.fail_after(-1);
  CHECK(strcmp(display_status_name(AmdR600DisplayStatus::NoMonitor), "no monitor") == 0);
}

}  // namespace

int main() {
  test_host();
  test_runner();
  test_rom_copy();
  test_sources();
  test_stack();
  if (g_failed) {
    printf("AmdR600AtomTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR600AtomTest: all passed\n");
  return 0;
}
