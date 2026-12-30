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

// Host test of the video BIOS of a GC 11 GPU (AmdNavi3xVbios: Navi3x.md section 4, AtomBios.md 5.1, 5.2, 7.1, 7.4) and of the
// instance's reset host (AmdNavi3xResetHost: Navi3x.md 15.4 "Mode 1", FirmwarePspSmu.md 6.1, 6.2).
//
// Models (from the documents, not from the unit's code):
//   - images are built with the AtomBios unit's ImageBuilder (AtomBios.md 3.1, 8.1-8.4): a firmware_info 3.4 table holding the BIOS
//     scratch base at +0x18 (5.1) and an smc_dpm_info table;
//   - the PCI expansion ROM BAR (offset 0x30) of FakeAmdCorePci sizes itself through its write mask (bits 31:11 and the enable bit 0); the
//     ROM itself is a byte window lent by address;
//   - the SMUIO ROM port (5.2): SMUIO 13.0.6 has ROM_INDEX / ROM_DATA at segment-0 offsets 0xE4 / 0xE5; a write to ROM_INDEX sets the byte
//     address, each ROM_DATA read returns the dword there and moves on by 4 (7.1.2 step 4). NBIO 4.3.0's REGS_ROM_OFFSET_CTRL (NBIO
//     segment 5, 0xCC23) gives the start: ROM_OFFSET [6:0] << 17;
//   - MP0 C2PMSG_n at MP0 segment 0 + 0x40 + n (FirmwarePspSmu.md 5.1).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdCorePci.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xResetHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amdcoretest::FakeAmdCorePci;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratchBase = 0x2000;          // made-up dword index of BIOS_SCRATCH_0
constexpr uint32_t kSmuioBase = 0x16A00, kNbioSegment5 = 0x0241B000 >> 8;
constexpr uint32_t kMp0Base = 0x16000;
constexpr uint64_t kRomBase = 0xFCF00000ull, kRomBytes = 0x20000;
constexpr uint8_t kDpmBody[24] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};

// An atomfirmware image: firmware_info 3.4 with the scratch base, and (unless `no_dpm`) a 4.5 smc_dpm_info table.
// ASIC_Init (AtomBios.md 7.6, 8.5): the PS's boot engine and memory clock words to registers 0x100 / 0x101, then BIOS_SCRATCH_7 |= the
// init-complete bit (what a real ASIC_Init leaves behind).
constexpr uint32_t kInitComplete = kScratchBase + kBiosScratchInit;
std::vector<uint8_t> asic_init_code() {
  using namespace amdatomtest;
  return {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kMove + kDReg, attr(kSPs), 0x01, 0x01, 1,
          kOr + kDReg, attr(kSImm, 1, 0), lo(kInitComplete), hi(kInitComplete), 0x00, 0x02, kEot};
}

std::vector<uint8_t> make_image(uint32_t scratch = kScratchBase, bool no_dpm = false, uint8_t info_frev = 3, uint8_t marker = 0,
                                uint8_t asic_init_frev = 2) {
  amdatomtest::ImageBuilder b;
  b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;   // ROM header 2.x: an atomfirmware image (AtomBios.md 8.1)
  std::vector<uint8_t> info(amd_atom::fw::atom_firmware_info_v3_4::kSize - 4, 0);
  const uint32_t at = amd_atom::fw::atom_firmware_info_v3_1::bios_scratch_reg_startaddr.offset - 4;
  for (int i = 0; i < 4; ++i) info[at + i] = static_cast<uint8_t>(scratch >> (8 * i));
  info[0] = marker;   // firmware_revision's low byte: tells images apart
  // Boot clocks (10 kHz) at table +8 / +0xC: 1200 MHz and 2000 MHz.
  for (int i = 0; i < 4; ++i) info[4 + i] = static_cast<uint8_t>(120000u >> (8 * i)), info[8 + i] = static_cast<uint8_t>(200000u >> (8 * i));
  (void)b.data(amd_atom::data::kfirmwareinfo, info, info_frev, 4);
  if (asic_init_frev) (void)b.command(amd_atom::command::kASIC_Init, asic_init_code(), 0, 72, asic_init_frev, 1);
  if (!no_dpm) (void)b.data(amd_atom::data::ksmc_dpm_info, std::vector<uint8_t>(kDpmBody, kDpmBody + sizeof(kDpmBody)), 4, 5);
  return b.build();
}

// A byte-addressed window (the ROM behind the expansion ROM BAR).
class ByteWindow final : public driver::IRegisterSpace {
 public:
  explicit ByteWindow(uint64_t bytes) : bytes_(bytes, 0xFF) {}
  uint64_t read(uint64_t offset, uint8_t width) override {
    ++reads;
    uint64_t v = 0;
    for (uint8_t i = 0; i < width; ++i) v |= uint64_t{offset + i < bytes_.size() ? bytes_[offset + i] : uint8_t{0xFF}} << (8 * i);
    return v;
  }
  void write(uint64_t, uint8_t, uint64_t) override { ++writes; }
  uint64_t length() const override { return bytes_.size(); }
  void place(const std::vector<uint8_t>& image) {
    for (size_t i = 0; i < image.size() && i < bytes_.size(); ++i) bytes_[i] = image[i];
  }
  uint64_t reads = 0, writes = 0;

 private:
  std::vector<uint8_t> bytes_;
};

class Lender final : public driver::IRegisterSpaceSource {
 public:
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    last_bytes = bytes;
    for (auto& w : windows) {
      if (w.first == physical) return w.second;
    }
    return nullptr;
  }
  std::vector<std::pair<uint64_t, driver::IRegisterSpace*>> windows;
  uint32_t opens = 0;
  uint64_t last_bytes = 0;
};

void place_dwords(RegisterModel& space, const std::vector<uint8_t>& bytes, uint64_t at = 0) {
  for (size_t i = 0; i < bytes.size(); i += 4) {
    uint32_t w = 0;
    for (size_t b = 0; b < 4 && i + b < bytes.size(); ++b) w |= uint32_t{bytes[i + b]} << (8 * b);
    space.poke(at + i, w);
  }
}

uint16_t hw(amd_core::Ip ip) { return amd_core::kIpHardwareId[static_cast<uint32_t>(ip)]; }

void add_ip(amd_core::DiscoveryTable& t, amd_core::Ip ip, uint8_t major, uint8_t minor, uint8_t rev, std::vector<uint32_t> bases) {
  amd_core::IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = hw(ip);
  e.version.major = major, e.version.minor = minor, e.version.revision = rev;
  e.base_count = static_cast<uint8_t>(bases.size());
  e.bases_listed = e.base_count;
  for (size_t i = 0; i < bases.size(); ++i) e.base[i] = bases[i];
}

std::unique_ptr<amd_core::DiscoveryTable> navi31_table(uint8_t mp0_minor = 0, uint8_t mp0_rev = 0, uint8_t mp0_major = 13) {
  auto t = std::make_unique<amd_core::DiscoveryTable>();
  t->valid = true;
  add_ip(*t, amd_core::Ip::kGc, 11, 0, 0, {0x1260, 0xA000});
  add_ip(*t, amd_core::Ip::kNbio, 4, 3, 0, {0x0, 0x14, 0xD20, 0x10C00, 0x10E00, kNbioSegment5});
  add_ip(*t, amd_core::Ip::kSmuio, 13, 0, 6, {kSmuioBase, 0x16B00});
  add_ip(*t, amd_core::Ip::kMp0, mp0_major, mp0_minor, mp0_rev, {kMp0Base, 0x00DC0000});
  return t;
}

// The GPU side: registers (scratch, ROM port, MP0), VRAM window, PCI function with an expansion ROM.
struct Gpu {
  RegisterModel regs{"regs", 0x10000000};
  RegisterModel vram{"vram", 1u << 20};
  ByteWindow rom{kRomBytes};
  FakeAmdCorePci bus;
  FakeAmdCorePci::Function* fn = nullptr;
  Lender lender;
  FakeDriverTime time;
  drivertest::DmaArena arena;
  amd_core::AmdCoreMmio mmio{regs, time};
  std::unique_ptr<amd_core::DiscoveryTable> table = navi31_table();
  driver::DriverServices services;
  std::vector<uint8_t> port_image;
  uint32_t port_cursor = 0;

  explicit Gpu(bool rom_bar = true) {
    fn = &bus.add(3, 0, 0, 0x1002, 0x744C, 0);
    fn->space[1] = 0x0006;
    if (rom_bar) {
      fn->space[12] = static_cast<uint32_t>(kRomBase);
      fn->write_mask[12] = (static_cast<uint32_t>(~(kRomBytes - 1)) & kPciRomAddressMask) | kPciRomEnable;
    }
    lender.windows.push_back({kRomBase, &rom});
    services.allocator = &arena;
    services.time = &time;
    services.pci = &bus;
    services.register_spaces = &lender;
    // SMUIO 13.0.6 ROM port.
    regs.define(uint64_t{kSmuioBase + 0xE4} * 4).on_write([this](uint64_t v) { port_cursor = static_cast<uint32_t>(v); });
    regs.define(uint64_t{kSmuioBase + 0xE5} * 4).on_read([this](uint64_t) {
      uint32_t w = 0;
      for (uint32_t b = 0; b < 4; ++b) {
        const uint64_t at = uint64_t{port_cursor} + b;
        w |= uint32_t{at < port_image.size() ? port_image[at] : uint8_t{0xFF}} << (8 * b);
      }
      port_cursor += 4;
      return uint64_t{w};
    });
  }
  void posted(bool yes) { regs.poke(uint64_t{kScratchBase + kBiosScratchInit} * 4, yes ? kAsicInitComplete : 0); }
  VbiosSources sources(bool apu = false) {
    VbiosSources s;
    s.apu = apu;
    s.vram_space = &vram;
    s.registers = &regs;
    s.mmio = &mmio;
    s.table = table.get();
    s.pci = &bus;
    s.address = fn->address;
    s.services = &services;
    return s;
  }
};

// --- ROM BAR -------------------------------------------------------------------------------------------------------------------------

void test_rom_bar() {
  {
    Gpu g;
    const std::vector<uint8_t> image = make_image();
    g.rom.place(image);
    ByteBuffer out(g.arena);
    CHECK(read_pci_rom_bar(g.bus, g.fn->address, g.services, out) == RomBarStatus::kOk);
    // Byte 2 x 512 bytes copied, the image at the start.
    CHECK(out.size() == uint64_t{image[2]} * 512 && memcmp(out.view().data(), image.data(), image.size()) == 0);
    CHECK(g.lender.last_bytes == kRomBytes);
    // The BAR and the command register as they were; the enable was set for the copy and decoding was off around the sizing.
    CHECK(g.fn->space[12] == static_cast<uint32_t>(kRomBase) && g.fn->space[1] == 0x0006);
    bool enabled = false, sized_with_decode_off = false;
    for (size_t i = 0; i < g.bus.writes.size(); ++i) {
      const auto& w = g.bus.writes[i];
      if (w.offset == kPciRomBar && w.value == (static_cast<uint32_t>(kRomBase) | 1u)) enabled = true;
      if (w.offset == kPciRomBar && w.value == kPciRomAddressMask && i > 0) {
        sized_with_decode_off = g.bus.writes[i - 1].offset == 0x04 && (g.bus.writes[i - 1].value & 2u) == 0;
      }
    }
    CHECK(enabled && sized_with_decode_off);
  }
  {
    // A ROM that declares more than its BAR holds is cut to the BAR.
    Gpu g;
    std::vector<uint8_t> image = make_image();
    image[2] = 0xFF;   // 127.5 KiB declared
    g.fn->write_mask[12] = (static_cast<uint32_t>(~(0x10000u - 1)) & kPciRomAddressMask) | 1u;   // a 64 KiB BAR
    g.rom.place(image);
    ByteBuffer out(g.arena);
    CHECK(read_pci_rom_bar(g.bus, g.fn->address, g.services, out) == RomBarStatus::kOk && out.size() == 0x10000);
    CHECK(g.lender.last_bytes == 0x10000);
  }
  {
    // No ROM BAR (sizes to 0), no address, not lent, no 55 AA, a zero length byte, a dead function.
    Gpu none(false);
    ByteBuffer out(none.arena);
    CHECK(read_pci_rom_bar(none.bus, none.fn->address, none.services, out) == RomBarStatus::kAbsent && out.size() == 0);
    CHECK(none.fn->space[1] == 0x0006);
    Gpu zero;
    zero.fn->space[12] = 0;
    CHECK(read_pci_rom_bar(zero.bus, zero.fn->address, zero.services, out) == RomBarStatus::kAbsent);
    Gpu unlent;
    unlent.lender.windows.clear();
    CHECK(read_pci_rom_bar(unlent.bus, unlent.fn->address, unlent.services, out) == RomBarStatus::kMap);
    CHECK(unlent.fn->space[12] == static_cast<uint32_t>(kRomBase) && unlent.fn->space[1] == 0x0006);
    Gpu blank;
    CHECK(read_pci_rom_bar(blank.bus, blank.fn->address, blank.services, out) == RomBarStatus::kNoSignature);
    Gpu short_rom;
    std::vector<uint8_t> image = make_image();
    image[2] = 0;
    short_rom.rom.place(image);
    CHECK(read_pci_rom_bar(short_rom.bus, short_rom.fn->address, short_rom.services, out) == RomBarStatus::kNoSignature);
    Gpu dead;
    dead.fn->dead = true;
    CHECK(read_pci_rom_bar(dead.bus, dead.fn->address, dead.services, out) == RomBarStatus::kGone);
  }
  {
    // Out of memory for the copy: nothing kept, the BAR put back.
    Gpu g;
    g.rom.place(make_image());
    ByteBuffer out(g.arena);
    g.arena.fail_after(0);
    CHECK(read_pci_rom_bar(g.bus, g.fn->address, g.services, out) == RomBarStatus::kNoMemory && out.size() == 0);
    g.arena.clear_failures();
    CHECK(g.fn->space[12] == static_cast<uint32_t>(kRomBase) && g.fn->space[1] == 0x0006);
  }
  CHECK(std::string(rom_bar_status_name(RomBarStatus::kNoSignature)) == "no 55 AA ROM");
}

// --- The image -----------------------------------------------------------------------------------------------------------------------

void test_vram_copy_of_a_posted_gpu() {
  Gpu g;
  place_dwords(g.vram, make_image(kScratchBase, false, 3, 0x11));
  g.rom.place(make_image(kScratchBase, false, 3, 0x22));
  g.posted(true);
  AmdNavi3xVbios v(g.arena);
  CHECK(v.fetch(g.sources()) == VbiosError::kNone);
  CHECK(v.present() && v.source() == amd_atom::AtomSource::VramBar && !v.needs_post() && !v.vram_copy_dropped());
  CHECK(v.image().size() == amd_atom::kVramImageBytes);
  CHECK(v.scratch_base() == kScratchBase && v.firmware_info().atomfirmware && (v.firmware_info().firmware_revision & 0xFF) == 0x11);
  // The board table with its ATOM header (size, frev 4, crev 5).
  const ConstByteView dpm = v.smc_dpm_info();
  CHECK(dpm.size() == 4 + sizeof(kDpmBody) && dpm[0] == 4 + sizeof(kDpmBody) && dpm[2] == 4 && dpm[3] == 5);
  CHECK(dpm.size() == 28 && memcmp(dpm.data() + 4, kDpmBody, sizeof(kDpmBody)) == 0);
  // The CPU byte view is preferred to the register window.
  std::vector<uint8_t> bytes = make_image(kScratchBase, true, 3, 0x33);
  VbiosSources s = g.sources();
  s.vram_bytes = ConstByteView(bytes.data(), bytes.size());
  CHECK(v.fetch(s) == VbiosError::kNone && (v.firmware_info().firmware_revision & 0xFF) == 0x33 && v.smc_dpm_info().empty());
  CHECK(v.image().size() == bytes.size());
}

void test_unposted_gpu_drops_the_vram_copy() {
  Gpu g;
  place_dwords(g.vram, make_image(kScratchBase, false, 3, 0x11));
  g.rom.place(make_image(kScratchBase, false, 3, 0x22));
  g.posted(false);
  AmdNavi3xVbios v(g.arena);
  CHECK(v.fetch(g.sources()) == VbiosError::kNone);
  CHECK(v.source() == amd_atom::AtomSource::RomBar && v.vram_copy_dropped() && v.needs_post());
  CHECK((v.firmware_info().firmware_revision & 0xFF) == 0x22);
  // An APU keeps its VRAM copy (7.1.1 puts no posting condition on it) and reports the scratch state.
  AmdNavi3xVbios apu(g.arena);
  CHECK(apu.fetch(g.sources(true)) == VbiosError::kNone && apu.source() == amd_atom::AtomSource::VramBar && apu.needs_post() &&
        !apu.vram_copy_dropped());
}

void test_rom_port() {
  Gpu g(false);   // no ROM BAR
  g.posted(true);
  g.port_image = std::vector<uint8_t>(0x60000, 0);
  // REGS_ROM_OFFSET_CTRL = 2: the image starts at 2 << 17 in the flash.
  g.regs.poke(uint64_t{kNbioSegment5 + amd_atom::kRomOffsetCtrl} * 4, 2);
  const std::vector<uint8_t> image = make_image(kScratchBase, false, 3, 0x44);
  for (size_t i = 0; i < image.size(); ++i) g.port_image[(2u << 17) + i] = image[i];
  AmdNavi3xVbios v(g.arena);
  CHECK(v.fetch(g.sources()) == VbiosError::kNone && v.source() == amd_atom::AtomSource::RomPort);
  CHECK((v.firmware_info().firmware_revision & 0xFF) == 0x44 && v.scratch_base() == kScratchBase);
  // An APU has no ROM port; NBIO 4.3 without its segment 5 cannot place the image; an SMUIO without a port.
  AmdNavi3xVbios apu(g.arena);
  CHECK(apu.fetch(g.sources(true)) == VbiosError::kNoImage && !apu.present() && apu.scratch_base() == 0);
  g.table->entries[1].base_count = 5;
  CHECK(v.fetch(g.sources()) == VbiosError::kNoImage);
  g.table->entries[1].base_count = 6;
  g.table->entries[2].version.revision = 3;   // SMUIO 13.0.3: none
  CHECK(v.fetch(g.sources()) == VbiosError::kNoImage);
}

void test_refusals() {
  {
    Gpu g;
    AmdNavi3xVbios v(g.arena);
    CHECK(v.fetch(g.sources()) == VbiosError::kNoImage && !v.present() && v.image().empty() && v.smc_dpm_info().empty());
    CHECK(v.sources_tried() >= 3);
    VbiosSources s = g.sources();
    s.mmio = nullptr;
    CHECK(v.fetch(s) == VbiosError::kBadConfig);
  }
  {
    // A legacy firmware_info (frev 2), and an image without one: not an atomfirmware image.
    Gpu g;
    g.posted(true);
    place_dwords(g.vram, make_image(kScratchBase, false, 2));
    AmdNavi3xVbios v(g.arena);
    CHECK(v.fetch(g.sources()) == VbiosError::kBadImage && !v.present());
    amdatomtest::ImageBuilder b;
    b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;
    place_dwords(g.vram, b.build());
    CHECK(v.fetch(g.sources()) == VbiosError::kBadImage);
    // A legacy (1.x) ROM header, even with an atomfirmware firmware_info.
    std::vector<uint8_t> legacy = make_image();
    legacy[amdatomtest::ImageBuilder::kRomHeader + 2] = 1;
    place_dwords(g.vram, legacy);
    CHECK(v.fetch(g.sources()) == VbiosError::kBadImage);
  }
  {
    // A scratch base of 0, and one whose registers would wrap.
    Gpu g;
    place_dwords(g.vram, make_image(0));
    AmdNavi3xVbios v(g.arena);
    CHECK(v.fetch(g.sources()) == VbiosError::kNoScratch);
    place_dwords(g.vram, make_image(0xFFFFFFF8u));
    CHECK(v.fetch(g.sources()) == VbiosError::kNoScratch);
  }
  {
    // Out of memory at every allocation.
    for (uint32_t n = 0;; ++n) {
      Gpu g;
      g.posted(true);
      place_dwords(g.vram, make_image());
      bool ok = false;
      {
        AmdNavi3xVbios v(g.arena);
        g.arena.fail_after(n);
        const VbiosError e = v.fetch(g.sources());
        g.arena.clear_failures();
        ok = e == VbiosError::kNone;
        if (!ok) CHECK(e == VbiosError::kNoMemory || e == VbiosError::kNoImage);
        if (!ok) CHECK(!v.present());
      }
      CHECK(g.arena.live_heap_allocations() == 0);
      if (ok || n > 16) {
        CHECK(ok);
        break;
      }
    }
  }
  CHECK(std::string(vbios_error_name(VbiosError::kNoScratch)) == "no BIOS scratch registers");
}

// Truncation at every length and bit flips in the ROM header, the master data table and both tables: refused or opened, never a read
// outside the image (ASan / UBSan).
void test_truncation_and_bit_flips() {
  const std::vector<uint8_t> image = make_image();
  Gpu g;
  g.posted(true);
  AmdNavi3xVbios v(g.arena);
  for (size_t length = 0; length <= image.size(); length += (length < 0x500 ? 1 : 7)) {
    std::vector<uint8_t> cut(image.begin(), image.begin() + static_cast<long>(length));
    VbiosSources s = g.sources();
    s.vram_space = nullptr;
    s.pci = nullptr;
    s.vram_bytes = ConstByteView(cut.data(), cut.size());
    const VbiosError e = v.fetch(s);
    if (e == VbiosError::kNone) CHECK(v.image().size() == length && v.smc_dpm_info().size() <= length);
  }
  uint32_t opened = 0;
  for (size_t at = 0; at < image.size(); ++at) {
    for (int bit = 0; bit < 8; bit += 3) {
      std::vector<uint8_t> flipped = image;
      flipped[at] ^= static_cast<uint8_t>(1u << bit);
      VbiosSources s = g.sources();
      s.vram_space = nullptr;
      s.pci = nullptr;
      s.vram_bytes = ConstByteView(flipped.data(), flipped.size());
      if (v.fetch(s) == VbiosError::kNone) {
        ++opened;
        const ConstByteView dpm = v.smc_dpm_info();
        CHECK(dpm.empty() || (dpm.data() >= v.image().data() && dpm.data() + dpm.size() <= v.image().data() + v.image().size()));
      }
    }
  }
  CHECK(opened > 0);
}

// --- Reset host ----------------------------------------------------------------------------------------------------------------------

void test_reset_host_flag_and_pci() {
  Gpu g;
  amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
  AmdNavi3xResetHost host(g.mmio, function, *g.table, g.time, kScratchBase);
  const uint64_t s3 = uint64_t{kScratchBase + kBiosScratchHung} * 4;
  g.regs.poke(s3, 0x00000005u);
  host.set_engine_hung_flag(true);
  CHECK(g.regs.peek(s3) == (0x00000005u | kEngineHung));
  host.set_engine_hung_flag(false);
  CHECK(g.regs.peek(s3) == 0x00000005u && host.hung_flag_skipped() == 0);
  // Without a scratch base nothing is written, and it is counted.
  AmdNavi3xResetHost blind(g.mmio, function, *g.table, g.time, 0);
  const uint64_t writes = g.regs.write_count();
  blind.set_engine_hung_flag(true);
  CHECK(g.regs.write_count() == writes && blind.hung_flag_skipped() == 1);
  // Configuration space saved and restored (the reset puts it back to power-on values), bus mastering.
  CHECK(host.save_pci_config());
  host.set_bus_master(false);
  CHECK((g.fn->space[1] & 4u) == 0);
  g.fn->space[1] = 0;
  CHECK(host.restore_pci_config() && (g.fn->space[1] & 6u) == 6u);
  host.set_bus_master(true);
  CHECK((g.fn->space[1] & 4u) == 4u && host.bus_master_failures() == 0);
  g.fn->dead = true;
  host.set_bus_master(true);
  CHECK(host.bus_master_failures() == 1 && !host.restore_pci_config());
}

void test_reset_host_bootloader_wait() {
  const uint64_t c2p35 = uint64_t{kMp0Base + 0x40 + 35} * 4;
  {
    // MP0 13.0.0: (C2PMSG_35 & 0xFFFFFFFF) == 0x80000000; ready after a few polls.
    Gpu g;
    amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
    AmdNavi3xResetHost host(g.mmio, function, *g.table, g.time, kScratchBase);
    g.regs.define(c2p35).script({0, 0x80000001u, 0, 0x80000000u});
    CHECK(host.wait_psp_bootloader() && host.last_wait() == BootloaderWait::kReady);
    CHECK(g.regs.read_count(c2p35) == 4 && g.time.total_delay_us() == 3);
  }
  {
    // Status bits set: v13's mask takes all 32 bits, so it times out after 10 basic waits of 100 000 x 1 us.
    Gpu g;
    amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
    AmdNavi3xResetHost host(g.mmio, function, *g.table, g.time, kScratchBase);
    g.regs.poke(c2p35, 0x80000001u);
    CHECK(!host.wait_psp_bootloader() && host.last_wait() == BootloaderWait::kTimeout);
    CHECK(g.time.total_delay_us() == 10ull * kPspBasicWaitPolls);
  }
  {
    // MP0 13.0.4 (Phoenix): mask 0x80000000, so the status bits do not matter.
    Gpu g;
    g.table = navi31_table(0, 4, 13);
    amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
    AmdNavi3xResetHost host(g.mmio, function, *g.table, g.time, kScratchBase);
    g.regs.poke(c2p35, 0x80000001u);
    CHECK(host.wait_psp_bootloader() && host.last_wait() == BootloaderWait::kReady);
  }
  {
    // MP0 15.0.0 runs no bootloader stages: nothing to wait for.
    Gpu g;
    g.table = navi31_table(0, 0, 15);
    amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
    AmdNavi3xResetHost host(g.mmio, function, *g.table, g.time, kScratchBase);
    CHECK(host.wait_psp_bootloader() && host.last_wait() == BootloaderWait::kNoStages && g.regs.read_count(c2p35) == 0);
  }
  {
    // An MP0 FirmwarePspSmu does not list, no MP0, no MP0 segment base.
    Gpu g;
    g.table = navi31_table(9, 9, 13);
    amd_core::AmdCorePciFunction function(g.bus, g.fn->address);
    AmdNavi3xResetHost unknown(g.mmio, function, *g.table, g.time, kScratchBase);
    CHECK(!unknown.wait_psp_bootloader() && unknown.last_wait() == BootloaderWait::kUnknownMp0);
    auto empty = std::make_unique<amd_core::DiscoveryTable>();
    AmdNavi3xResetHost none(g.mmio, function, *empty, g.time, kScratchBase);
    CHECK(!none.wait_psp_bootloader() && none.last_wait() == BootloaderWait::kUnknownMp0);
    auto t = navi31_table();
    t->entries[3].base_count = 0;
    AmdNavi3xResetHost no_base(g.mmio, function, *t, g.time, kScratchBase);
    CHECK(!no_base.wait_psp_bootloader() && no_base.last_wait() == BootloaderWait::kNoRegister);
  }
  CHECK(std::string(bootloader_wait_name(BootloaderWait::kNoStages)) == "no bootloader stages");
}

// --- POST ------------------------------------------------------------------------------------------------------------------------------

void test_atom_host() {
  Gpu g;
  AmdNavi3xAtomHost host(g.mmio, &g.bus, g.fn->address);
  host.write_register(0x123, 0xCAFE);
  CHECK(host.read_register(0x123) == 0xCAFE && g.regs.peek(0x123 * 4) == 0xCAFE);
  uint32_t v = 0;
  CHECK(!host.read_pll(1, &v) && !host.write_pll(1, 2) && !host.read_mc(1, &v) && !host.write_mc(1, 2));
  // Configuration space: the vendor / device dword, a byte, a half.
  CHECK(host.read_config(0, 4, &v) && v == 0x744C1002u);
  CHECK(host.read_config(2, 2, &v) && v == 0x744C && host.read_config(1, 1, &v) && v == 0x10);
  // A byte write to the command register leaves the write-one-to-clear status bits alone.
  g.fn->space[1] = 0x80100006u;   // a status error bit and the capability-list bit set
  g.fn->write_mask[1] = 0x0547u;
  g.fn->clear_mask[1] = 0xF9000000u;
  CHECK(host.write_config(4, 1, 0x02) && (g.fn->space[1] & 0xFFFFu) == 0x0002 && (g.fn->space[1] & 0x80000000u) != 0);
  CHECK(host.write_config(4, 2, 0x0006) && (g.fn->space[1] & 0x80000000u) != 0);
  CHECK(host.write_config(0x3C, 1, 0x0B) && (g.fn->space[15] & 0xFF) == 0x0B);
  // Refused: a width the interpreter does not use, a dword boundary crossed, past the space, no bus.
  CHECK(!host.read_config(0, 3, &v) && !host.read_config(3, 2, &v) && !host.read_config(kPciConfigBytes, 1, &v));
  CHECK(!host.write_config(2, 4, 0) && !host.write_config(0xFFFF, 1, 0));
  AmdNavi3xAtomHost blind(g.mmio, nullptr, g.fn->address);
  CHECK(!blind.read_config(0, 4, &v) && !blind.write_config(0, 4, 0));
}

struct PostRig {
  Gpu g;
  amd_core::AmdCorePciFunction function{g.bus, g.fn->address};
  AmdNavi3xVbios vbios{g.arena};
  AmdNavi3xResetHost reset{g.mmio, function, *g.table, g.time, kScratchBase};
  const uint64_t c2p35 = uint64_t{kMp0Base + 0x40 + 35} * 4;
  explicit PostRig(const std::vector<uint8_t>& image = make_image()) {
    place_dwords(g.vram, image);
    g.posted(true);   // the image is taken from VRAM, then the scratch state is set per case
    if (vbios.fetch(g.sources()) != VbiosError::kNone) {
      printf("FAILED: PostRig image not fetched\n");
      ++g_failed;
    }
    g.regs.poke(c2p35, kBootloaderReady);
  }
  uint32_t reg(uint32_t index) { return static_cast<uint32_t>(g.regs.peek(uint64_t{index} * 4)); }
};

void test_post_after_reset() {
  PostRig r;
  AmdNavi3xPost post(&r.vbios, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
  r.g.posted(false);
  r.g.regs.poke(uint64_t{kScratchBase + kBiosScratchHung} * 4, kEngineHung | 0x4);
  // ASIC_Init v2.1 with the boot clocks and memflag 0 (AtomBios.md 7.6), then the hung flag cleared.
  CHECK(post.post_after_reset() && post.status() == PostStatus::kPosted && post.posts() == 1);
  CHECK(r.reg(0x100) == 120000u && r.reg(0x101) == 200000u);   // b3NORMAL_ENGINE_INIT 0, memflag 0 in bits 31:24
  CHECK((r.reg(kScratchBase + kBiosScratchInit) & kAsicInitComplete) != 0 && r.reg(kScratchBase + kBiosScratchHung) == 0x4);
  // Unconditional: it runs again even though the GPU is posted now.
  r.g.regs.poke(0x100 * 4, 0);
  CHECK(post.post_after_reset() && post.posts() == 2 && r.reg(0x100) != 0);
  // No image: refused, and the bring-up's reset fails with it.
  AmdNavi3xPost none(nullptr, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
  CHECK(!none.post_after_reset() && none.status() == PostStatus::kNoImage);
  // An ASIC_Init below 2.1: failed, the hung flag left set.
  PostRig old(make_image(kScratchBase, false, 3, 0, 1));
  AmdNavi3xPost legacy(&old.vbios, old.g.mmio, &old.g.bus, old.g.fn->address, old.reset, old.g.time, old.g.arena);
  old.g.regs.poke(uint64_t{kScratchBase + kBiosScratchHung} * 4, kEngineHung);
  CHECK(!legacy.post_after_reset() && legacy.status() == PostStatus::kFailed && legacy.result().error == amd_atom::AtomError::BadRevision);
  CHECK(old.reg(kScratchBase + kBiosScratchHung) == kEngineHung);
  // No ASIC_Init at all.
  PostRig missing(make_image(kScratchBase, false, 3, 0, 0));
  AmdNavi3xPost absent(&missing.vbios, missing.g.mmio, &missing.g.bus, missing.g.fn->address, missing.reset, missing.g.time, missing.g.arena);
  CHECK(!absent.post_after_reset() && absent.status() == PostStatus::kFailed);
  CHECK(std::string(post_status_name(PostStatus::kBootloader)) == "PSP bootloader not ready");
}

void test_post_if_needed() {
  {
    // Posted: nothing runs, the bootloader is not asked.
    PostRig r;
    AmdNavi3xPost post(&r.vbios, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
    CHECK(post.post_if_needed() && post.status() == PostStatus::kNotNeeded && post.posts() == 0 && r.reg(0x100) == 0);
    CHECK(r.reset.last_wait() == BootloaderWait::kNotWaited);
  }
  {
    // Not posted: the PSP bootloader first, then ASIC_Init.
    PostRig r;
    AmdNavi3xPost post(&r.vbios, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
    r.g.posted(false);
    CHECK(post.post_if_needed() && post.status() == PostStatus::kPosted && post.posts() == 1);
    CHECK(r.reset.last_wait() == BootloaderWait::kReady && r.reg(0x101) == 200000u);
  }
  {
    // The bootloader never becomes ready: no ASIC_Init.
    PostRig r;
    AmdNavi3xPost post(&r.vbios, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
    r.g.posted(false);
    r.g.regs.poke(r.c2p35, 0);
    CHECK(!post.post_if_needed() && post.status() == PostStatus::kBootloader && r.reg(0x100) == 0);
  }
  // Out of memory at every allocation of the interpreter: refused cleanly until it works.
  for (uint32_t n = 0;; ++n) {
    PostRig r;
    r.g.posted(false);
    const uint64_t before = r.g.arena.live_heap_allocations();
    bool ok = false;
    {
      AmdNavi3xPost post(&r.vbios, r.g.mmio, &r.g.bus, r.g.fn->address, r.reset, r.g.time, r.g.arena);
      r.g.arena.fail_after(n);
      ok = post.post_after_reset();
      r.g.arena.clear_failures();
      if (!ok) CHECK(post.status() == PostStatus::kNoMemory);
    }
    CHECK(r.g.arena.live_heap_allocations() == before);
    if (ok || n > 16) {
      CHECK(ok);
      break;
    }
  }
}

}  // namespace

int main() {
  test_rom_bar();
  test_vram_copy_of_a_posted_gpu();
  test_unposted_gpu_drops_the_vram_copy();
  test_rom_port();
  test_refusals();
  test_truncation_and_bit_flips();
  test_reset_host_flag_and_pci();
  test_reset_host_bootloader_wait();
  test_atom_host();
  test_post_after_reset();
  test_post_if_needed();
  if (g_failed) {
    printf("AmdNavi3xVbiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xVbiosTest: all passed\n");
  return 0;
}
