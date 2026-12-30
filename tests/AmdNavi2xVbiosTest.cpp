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

// Host test of the Navi2x video BIOS (AmdNavi2xVbios; Navi2x.md 15.6, AtomBios.md 5.2, 7.1, 7.2): the VRAM copy through the frame-buffer
// window and through MM_INDEX/MM_DATA; the PCI expansion ROM sized, enabled, copied and restored; the SMUIO 11.0.6 ROM port; the amdgpu
// discrete order (VRAM first when posted, the ROM BAR next, the port last; no VRAM copy when not posted); the sources no driver reaches
// (ATRM, VFCT, platform ROM) reading nothing; firmware_info 3.3's pptable ID and scratch base; and the refusals (no image anywhere, an
// image without atomfirmware, an expansion ROM without 55 AA, an APU without a port).
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVbios.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
namespace atom = hardware::amd_atom;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kScratch = 0x5C8, kPptableId = 0x2A;
constexpr uint32_t kSmuioSeg0 = 0x16A00, kRomIndex = kSmuioSeg0 + 0xE5, kRomData = kSmuioSeg0 + 0xE6;   // SMUIO 11.0.6 (5.2)
constexpr uint64_t kRomBase = 0xFE000000ull;
constexpr uint32_t kRomWindow = 128 * 1024;

// An atomfirmware image with firmware_info 3.3 (pptable ID at +0x3C, scratch base at +0x18), padded so that it fills `blocks` x 512.
Bytes vbios(uint8_t marker, bool atomfirmware = true) {
  amdatomtest::ImageBuilder b;
  Bytes body(0x80, 0);
  amdatomtest::put32(body, 0x18 - 4, kScratch);
  amdatomtest::put32(body, 0x3C - 4, kPptableId);
  b.data(atom::data::kfirmwareinfo, body, atomfirmware ? 3 : 2, atomfirmware ? 3 : 2);
  b.raw(Bytes(0x200, marker));
  return b.build();
}

// The register BAR: plain dwords, the MM_INDEX/MM_DATA window into `vram`, and the SMUIO ROM port into `rom` (auto-incrementing by 4).
class Registers final : public driver::IRegisterSpace {
 public:
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    (void)bytes;
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    if (word == core::fixed_reg::kMmData) {
      ++mm_reads;
      const uint64_t at = (uint64_t{mm_index & 0x7FFFFFFFu} | (uint64_t{mm_index_hi} << 31));
      return at + 4 <= vram.size() ? le32(vram, at) : 0;
    }
    if (word == kRomData) {
      const uint32_t at = rom_index;
      rom_index += 4;
      return rom_port && at + 4 <= rom.size() ? le32(rom, at) : 0xFFFFFFFFu;
    }
    auto it = words.find(word);
    return it == words.end() ? 0 : it->second;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    (void)bytes;
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    if (word == core::fixed_reg::kMmIndex) mm_index = static_cast<uint32_t>(value);
    else if (word == core::fixed_reg::kMmIndexHi) mm_index_hi = static_cast<uint32_t>(value);
    else if (word == kRomIndex) rom_index = static_cast<uint32_t>(value);
    else words[word] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return 512 * 1024; }

  static uint32_t le32(const Bytes& b, uint64_t at) {
    return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24;
  }
  Bytes vram, rom;
  bool rom_port = false;
  uint32_t mm_index = 0, mm_index_hi = 0, rom_index = 0, mm_reads = 0;
  std::map<uint32_t, uint32_t> words;
};

// A byte window (the frame-buffer BAR, or the expansion ROM).
class Window final : public driver::IRegisterSpace {
 public:
  explicit Window(uint64_t bytes) : bytes_(bytes, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    ++reads;
    if (offset + bytes > bytes_.size()) return 0;
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) v |= uint64_t{bytes_[offset + i]} << (8 * i);
    return v;
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return bytes_.size(); }
  Bytes bytes_;
  uint32_t reads = 0;
};

// Configuration space: only the expansion ROM base register, with the sizing behaviour of a `kRomWindow` window; every write logged.
class Pci final : public IPciBus {
 public:
  const char* name() const override { return "fake pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override { return offset == pcirom::kRomBaseOffset ? rom_register : 0; }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (offset != pcirom::kRomBaseOffset) return;
    log.push_back(value);
    // The address bits below the window size read 0.
    rom_register = (value & ~(kRomWindow - 1) & pcirom::kRomAddressMask) | (value & pcirom::kRomEnable);
    if (rom_window) rom_window->enabled = (value & pcirom::kRomEnable) != 0;
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  struct RomState { bool enabled = false; };
  mutable uint32_t rom_register = static_cast<uint32_t>(kRomBase);
  mutable std::vector<uint32_t> log;
  RomState* rom_window = nullptr;
};

// The expansion ROM window as the register-space source lends it: reads all ones unless the ROM's decode is enabled.
class RomWindow final : public driver::IRegisterSpace {
 public:
  explicit RomWindow(Window& window) : window_(window) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (!state.enabled) return 0xFFFFFFFFu;
    ++enabled_reads;
    return window_.read(offset, bytes);
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return window_.length(); }
  Pci::RomState state;
  uint32_t enabled_reads = 0;

 private:
  Window& window_;
};

class Source final : public driver::IRegisterSpaceSource {
 public:
  explicit Source(RomWindow& rom) : rom_(rom) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    last_bytes = bytes;
    return physical == kRomBase && bytes <= rom_.length() ? &rom_ : nullptr;
  }
  uint64_t last_bytes = 0;

 private:
  RomWindow& rom_;
};

// Time that moves only when waited on (the MM_INDEX path does not wait).
struct StepTime final : driver::ITimeSource {
  uint64_t now_us() const override { return now; }
  void delay_us(uint64_t us) override { now += us; }
  uint64_t now = 0;
};

struct Rig {
  Rig() : rom_bytes(kRomWindow), rom(rom_bytes), source(rom), mmio(regs, clock), fb(256 * 1024) {
    pci.rom_window = &rom.state;
    services.allocator = &heap;
    services.pci = &pci;
    services.register_spaces = &source;
    services.time = &clock;
    id.smuio = core::IpVersion{11, 0, 6};
    id.nbio = core::IpVersion{2, 3, 0};
    id.smuio_segment0 = kSmuioSeg0;
    regs.vram.assign(512 * 1024, 0);
  }
  VbiosSourceInputs inputs(bool with_aperture) {
    VbiosSourceInputs in;
    in.mmio = &mmio;
    in.aperture = with_aperture ? &fb : nullptr;
    in.services = &services;
    in.function = PciAddress{3, 0, 0};
    in.identity = &id;
    return in;
  }
  void put_vram(const Bytes& image) {
    memcpy(regs.vram.data(), image.data(), image.size());
    memcpy(fb.bytes_.data(), image.data(), image.size());
  }
  void put_rom(const Bytes& image) { memcpy(rom_bytes.bytes_.data(), image.data(), image.size()); }

  navi2xtest::HeapAllocator heap;
  StepTime clock;
  Registers regs;
  Pci pci;
  Window rom_bytes;
  RomWindow rom;
  Source source;
  core::AmdCoreMmio mmio;
  Window fb;
  driver::DriverServices services;
  Navi2xIdentity id;
};

bool starts_with(ConstByteView v, const Bytes& image) {
  return v.size() >= image.size() && memcmp(v.data(), image.data(), image.size()) == 0;
}

void test_vram() {
  Rig rig;
  const Bytes image = vbios(0x11);
  rig.put_vram(image);
  {
    AmdNavi2xVbiosSources sources(rig.inputs(true));
    ByteBuffer out(rig.heap);
    CHECK(sources.read_vram(out));
    CHECK_EQ(out.size(), atom::kVramImageBytes);
    CHECK(starts_with(out.view(), image));
    CHECK_EQ(rig.regs.mm_reads, 0);   // the window covers all of it
  }
  {
    AmdNavi2xVbiosSources sources(rig.inputs(false));
    ByteBuffer out(rig.heap);
    CHECK(sources.read_vram(out));
    CHECK(starts_with(out.view(), image));
    CHECK_EQ(rig.regs.mm_reads, atom::kVramImageBytes / 4);
  }
  // The whole read: posted, so the VRAM copy is the first source the discrete order reaches after the ACPI ones.
  AmdNavi2xVbiosSources sources(rig.inputs(true));
  AmdNavi2xVbios v(rig.heap);
  CHECK(v.read(sources, true, false) == VbiosStatus::kOk);
  CHECK(v.valid());
  CHECK(v.fetch().source == atom::AtomSource::VramBar);
  CHECK_EQ(v.pptable_id(), kPptableId);
  CHECK_EQ(v.firmware_info().scratch_base, kScratch);
  CHECK(rig.pci.log.empty());   // the ROM BAR was not reached
}

void test_rom_bar() {
  Rig rig;
  const Bytes image = vbios(0x22);
  rig.put_rom(image);
  AmdNavi2xVbiosSources sources(rig.inputs(true));
  ByteBuffer out(rig.heap);
  CHECK(sources.read_rom_bar(out));
  CHECK_EQ(out.size(), uint64_t{image[2]} * 512);
  CHECK(starts_with(out.view(), image));
  CHECK_EQ(rig.source.last_bytes, kRomWindow);   // sized from the register's read-back
  // Sizing (all ones, then the saved value), then enabled, then restored: the register ends as it started.
  CHECK_EQ(rig.pci.log.size(), 4);
  if (rig.pci.log.size() == 4) {
    CHECK_EQ(rig.pci.log[0], pcirom::kRomAddressMask);
    CHECK_EQ(rig.pci.log[1], kRomBase);
    CHECK_EQ(rig.pci.log[2], kRomBase | pcirom::kRomEnable);
    CHECK_EQ(rig.pci.log[3], kRomBase);
  }
  CHECK_EQ(rig.pci.rom_register, kRomBase);
  CHECK(!rig.rom.state.enabled);
  CHECK(rig.rom.enabled_reads > 0);

  // Not posted: the VRAM copy is left out of the order and the ROM BAR gives the image.
  Rig other;
  other.put_vram(vbios(0x33));
  other.put_rom(image);
  AmdNavi2xVbiosSources s2(other.inputs(true));
  AmdNavi2xVbios v(other.heap);
  CHECK(v.read(s2, false, false) == VbiosStatus::kOk);
  CHECK(v.fetch().source == atom::AtomSource::RomBar);
  CHECK(starts_with(v.bytes(), image));

  // No 55 AA: nothing, and the register restored. No address assigned: nothing, and the register never written.
  Rig blank;
  AmdNavi2xVbiosSources s3(blank.inputs(true));
  CHECK(!s3.read_rom_bar(out));
  CHECK(out.size() == 0);
  CHECK_EQ(blank.pci.rom_register, kRomBase);
  CHECK(!blank.rom.state.enabled);
  Rig unassigned;
  unassigned.pci.rom_register = 0;
  AmdNavi2xVbiosSources s4(unassigned.inputs(true));
  CHECK(!s4.read_rom_bar(out));
  CHECK(unassigned.pci.log.empty());
  // A window the source does not lend and the mapper cannot map: nothing, register untouched after sizing.
  Rig unmapped;
  unmapped.put_rom(image);
  unmapped.services.register_spaces = nullptr;
  AmdNavi2xVbiosSources s5(unmapped.inputs(true));
  CHECK(!s5.read_rom_bar(out));
  CHECK_EQ(unmapped.pci.rom_register, kRomBase);
  // No PCI service.
  Rig nopci;
  nopci.services.pci = nullptr;
  AmdNavi2xVbiosSources s6(nopci.inputs(true));
  CHECK(!s6.read_rom_bar(out));
}

void test_rom_port() {
  Rig rig;
  const Bytes image = vbios(0x44);
  rig.regs.rom = image;
  rig.regs.rom_port = true;
  AmdNavi2xVbiosSources sources(rig.inputs(true));
  ByteBuffer out(rig.heap);
  CHECK(sources.read_rom_port(out));
  CHECK(starts_with(out.view(), image));
  // The whole read with neither VRAM nor a ROM BAR: the port is the last source and gives the image.
  rig.pci.rom_register = 0;
  AmdNavi2xVbios v(rig.heap);
  CHECK(v.read(sources, true, false) == VbiosStatus::kOk);
  CHECK(v.fetch().source == atom::AtomSource::RomPort);
  CHECK_EQ(v.pptable_id(), kPptableId);
  // An APU has no port; an identity of a SMUIO version without one reads nothing.
  VbiosSourceInputs apu = rig.inputs(true);
  apu.apu = true;
  AmdNavi2xVbiosSources s2(apu);
  CHECK(!s2.read_rom_port(out));
  Navi2xIdentity other = rig.id;
  other.smuio = core::IpVersion{13, 0, 3};
  VbiosSourceInputs in = rig.inputs(true);
  in.identity = &other;
  AmdNavi2xVbiosSources s3(in);
  CHECK(!s3.read_rom_port(out));
}

void test_unreachable_and_refusals() {
  Rig rig;
  AmdNavi2xVbiosSources sources(rig.inputs(true));
  ByteBuffer out(rig.heap);
  for (atom::AtomSource s : {atom::AtomSource::Atrm, atom::AtomSource::Vfct, atom::AtomSource::PlatformRom, atom::AtomSource::Spm,
                             atom::AtomSource::DisabledRom}) {
    CHECK(!sources.read(s, out));
    CHECK(out.size() == 0);
  }
  // Nothing anywhere: no image, and no state left.
  rig.pci.rom_register = 0;
  AmdNavi2xVbios v(rig.heap);
  CHECK(v.read(sources, true, false) == VbiosStatus::kNoImage);
  CHECK(!v.valid());
  CHECK(v.bytes().empty());
  CHECK(v.fetch().tried > 0);
  // An image whose firmware_info is legacy (format revision 2): refused.
  const Bytes legacy = vbios(0x55, false);
  CHECK(v.adopt(ConstByteView(legacy.data(), legacy.size())) == VbiosStatus::kNotAtomfirmware);
  CHECK(!v.valid());
  // Bytes that are no image; then a good image adopted.
  const Bytes junk(0x400, 0x5A);
  CHECK(v.adopt(ConstByteView(junk.data(), junk.size())) == VbiosStatus::kNoImage);
  const Bytes good = vbios(0x66);
  CHECK(v.adopt(ConstByteView(good.data(), good.size())) == VbiosStatus::kOk);
  CHECK(v.valid());
  CHECK_EQ(v.firmware_info().scratch_base, kScratch);
  // Truncation of the adopted image at every 512-byte step and bit flips of the header: refused or accepted, never a fault.
  for (size_t n = 0; n < good.size(); n += 64) CHECK(v.adopt(ConstByteView(good.data(), n)) != VbiosStatus::kOk || n >= 0x400);
  for (uint32_t bit = 0; bit < 0x80 * 8; ++bit) {
    Bytes b = good;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const VbiosStatus st = v.adopt(ConstByteView(b.data(), b.size()));
    CHECK(st == VbiosStatus::kOk || st == VbiosStatus::kNoImage || st == VbiosStatus::kNotAtomfirmware);
    CHECK(st == VbiosStatus::kOk ? v.valid() : !v.valid());
  }
  for (VbiosStatus st : {VbiosStatus::kOk, VbiosStatus::kNoImage, VbiosStatus::kNotAtomfirmware, VbiosStatus::kOutOfMemory}) {
    CHECK(strcmp(vbios_status_name(st), "unknown") != 0);
  }
}

}  // namespace

int main() {
  test_vram();
  test_rom_bar();
  test_rom_port();
  test_unreachable_and_refusals();
  if (g_failed) {
    printf("AmdNavi2xVbiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xVbiosTest: all passed\n");
  return 0;
}
