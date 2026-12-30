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

// Host test of the Navi 4x video BIOS and mode-1 reset (docs/Hardware/AMD/Navi4x.md 7.1, 15.4, 18 step 2; AtomBios.md 6.1, 7.1.1,
// 7.1.2, 7.4-7.6; AmdgpuCore.md 15.3; FirmwarePspSmu.md 6.2, 15.9): the interpreter's register / configuration access, the word space
// beyond the register window, the three image sources (VRAM copy, expansion ROM, SMUIO ROM port), the acceptance and scratch rules,
// truncated and bit-flipped images, ASIC_Init after a reset, and the mode-1 sequence with each of its failures.
#include <stdio.h>
#include <string.h>
#include <map>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xBoard.hpp"
#include "FakeAmdNavi4xVbios.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xBoard;
using drivertest::kNavi4xScratchBase;
namespace atom = hardware::amd_atom;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

bool begins_with(ConstByteView bytes, const std::vector<uint8_t>& image) {
  if (bytes.size() < image.size()) return false;
  for (size_t i = 0; i < image.size(); ++i)
    if (bytes[i] != image[i]) return false;
  return true;
}

VbiosSourceInputs inputs_for(FakeNavi4xBoard& board, hardware::driver::DriverServices& services, bool aperture = true) {
  VbiosSourceInputs in;
  in.mmio = &board.gpu.mmio;
  in.aperture = aperture ? &board.aperture : nullptr;
  in.services = &services;
  in.function = board.pci.info.address;
  in.smuio = hardware::amd_core::IpVersion{14, 0, 2};
  in.nbio = hardware::amd_core::IpVersion{6, 3, 1};
  return in;
}

// A PCI function with only an expansion ROM register (the probe mask of a 64 KiB ROM) for the ROM BAR source.
class RomPci final : public hardware::IPciBus {
 public:
  static constexpr uint64_t kRomBase = 0xFE000000ull;
  const char* name() const override { return "rom-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead) return 0xFFFFFFFFu;
    return offset == kPciRomAddress ? rom_ : 0;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset != kPciRomAddress) return;
    rom_ = (value & (kPciRomAddressMask & ~(size - 1))) | (value & kPciRomEnable);
    log.push_back(rom_);
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

  void set(uint32_t value) const { rom_ = value; }
  uint32_t get() const { return rom_; }
  uint32_t size = 0x10000;
  bool dead = false;
  mutable std::vector<uint32_t> log;

 private:
  mutable std::mutex mutex_;
  mutable uint32_t rom_ = 0;
};

void put(drivertest::FakeNavi4xVram& space, uint64_t at, const std::vector<uint8_t>& bytes) {
  for (uint64_t i = 0; i < bytes.size(); ++i) space.write(at + i, 1, bytes[i]);
}

// --- AtomBios.md 6.1: the interpreter's view ------------------------------------------------------------------------------------------
void test_atom_host() {
  FakeNavi4xBoard board;
  AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
  uint32_t v = 7;
  CHECK(!host.read_pll(3, &v) && v == 0 && !host.write_pll(3, 1));
  v = 7;
  CHECK(!host.read_mc(3, &v) && v == 0 && !host.write_mc(3, 1));
  // Registers by absolute dword: inside the window directly, beyond it through the RSMU pair.
  host.write_register(0x123, 0xCAFEF00D);
  CHECK(board.gpu.regs.peek(0x123 * 4) == 0xCAFEF00D && host.read_register(0x123) == 0xCAFEF00D);
  board.gpu.far_poke(reg::kRccDev0Epf2Strap2, 0x55);
  CHECK(host.read_register(board.gpu.word(reg::kRccDev0Epf2Strap2)) == 0x55);
  // Configuration space: 1, 2 and 4 bytes inside a dword.
  CHECK(host.read_config(0, 4, &v) && v == (0x1002u | 0x7550u << 16));
  CHECK(host.read_config(2, 2, &v) && v == 0x7550);
  CHECK(host.read_config(1, 1, &v) && v == 0x10);
  CHECK(!host.read_config(3, 2, &v) && v == 0);        // crosses a dword
  CHECK(!host.read_config(0x1000, 4, &v));             // past the space
  CHECK(!host.read_config(0, 3, &v));                  // no 3-byte access
  CHECK(host.write_config(0x3C, 1, 0x0B));             // interrupt line
  CHECK(host.read_config(0x3C, 1, &v) && v == 0x0B);
  CHECK(host.write_config(0x3D, 1, 0x01) && host.read_config(0x3C, 2, &v) && v == 0x010B);
  CHECK(!host.write_config(0x3E, 4, 0));
  // A byte write to the command register never writes the status half back.
  board.pci.set_command(0xFFFF0006u);
  CHECK(host.write_config(0x04, 1, 0x02));
  CHECK(board.pci.command() == 0x0002);
}

// --- every dword as a space --------------------------------------------------------------------------------------------------------------
void test_word_space() {
  FakeNavi4xBoard board;
  AmdNavi4xWordSpace words(board.gpu.mmio);
  CHECK(words.length() == AmdNavi4xWordSpace::kBytes);
  board.gpu.regs.poke(0x40 * 4, 0x44332211);
  CHECK(words.read32(0x40 * 4) == 0x44332211 && words.read8(0x40 * 4 + 1) == 0x22 && words.read16(0x40 * 4 + 2) == 0x4433);
  CHECK(words.read(0x40 * 4 + 3, 2) == 0);   // across two dwords
  words.write(0x40 * 4 + 1, 1, 0xAA);
  CHECK(board.gpu.regs.peek(0x40 * 4) == 0x4433AA11);
  words.write(0x40 * 4 + 2, 4, 0);           // refused
  CHECK(board.gpu.regs.peek(0x40 * 4) == 0x4433AA11);
  words.write(0x41 * 4, 8, 0x0123456789ABCDEFull);
  CHECK(board.gpu.regs.peek(0x41 * 4) == 0x89ABCDEF && board.gpu.regs.peek(0x42 * 4) == 0x01234567 && words.read(0x41 * 4, 8) == 0x0123456789ABCDEFull);
  // Beyond the window: the RSMU pair.
  const uint32_t far = board.gpu.word(reg::kRccDev0Epf2Strap2);
  words.write(uint64_t{far} * 4, 4, 0x77);
  CHECK(board.gpu.far_peek(reg::kRccDev0Epf2Strap2) == 0x77 && words.read32(uint64_t{far} * 4) == 0x77);
  CHECK(words.read(AmdNavi4xWordSpace::kBytes, 4) == 0);
}

// --- AtomBios.md 7.1.1 / 7.1.2: the sources -----------------------------------------------------------------------------------------------
void test_source_vram() {
  FakeNavi4xBoard board;
  drivertest::DmaArena arena;
  hardware::driver::DriverServices services = board.services(arena);
  const std::vector<uint8_t> image = drivertest::make_navi4x_vbios();
  board.put_vram(0, image);
  AmdNavi4xVbiosSources sources(inputs_for(board, services));
  ByteBuffer out(arena);
  CHECK(sources.read(atom::AtomSource::VramBar, out) && out.size() == atom::kVramImageBytes && begins_with(out.view(), image));
  // A smaller aperture is copied whole.
  FakeNavi4xBoard small(0x7550, 0xC0, 64 * 1024);
  hardware::driver::DriverServices small_services = small.services(arena);
  AmdNavi4xVbiosSources small_sources(inputs_for(small, small_services));
  CHECK(small_sources.read(atom::AtomSource::VramBar, out) && out.size() == 64 * 1024);
  // No aperture, and the sources a driver unit cannot reach.
  AmdNavi4xVbiosSources none(inputs_for(board, services, false));
  CHECK(!none.read(atom::AtomSource::VramBar, out));
  for (atom::AtomSource s : {atom::AtomSource::Atrm, atom::AtomSource::Vfct, atom::AtomSource::PlatformRom, atom::AtomSource::Spm,
                             atom::AtomSource::DisabledRom}) {
    CHECK(!sources.read(s, out));
  }
}

void test_source_rom_port() {
  FakeNavi4xBoard board;
  drivertest::DmaArena arena;
  hardware::driver::DriverServices services = board.services(arena);
  std::vector<uint8_t> image = drivertest::make_navi4x_vbios();
  image.resize((image.size() + 3) & ~size_t{3}, 0);
  // SMUIO 14.0.2: ROM_INDEX / ROM_DATA at SMUIO segment 0 + 0xE4 / 0xE5, the data register auto-incrementing (AtomBios.md 7.1.2).
  const uint64_t index = board.gpu.at(reg::kRomIndex), data = board.gpu.at(reg::kRomData);
  board.gpu.regs.define(index);
  board.gpu.regs.define(data).on_read([&](uint64_t) -> uint64_t {
    const uint64_t at = board.gpu.regs.peek(index);
    board.gpu.regs.poke(index, at + 4);
    uint32_t word = 0;
    for (uint64_t k = 0; k < 4; ++k)
      if (at + k < image.size()) word |= uint32_t{image[at + k]} << (8 * k);
    return word;
  });
  AmdNavi4xVbiosSources sources(inputs_for(board, services));
  ByteBuffer out(arena);
  CHECK(sources.read(atom::AtomSource::RomPort, out) && begins_with(out.view(), drivertest::make_navi4x_vbios()));
  // NBIF 6.3.1 has REGS_ROM_OFFSET_CTRL (NBIO segment 5 + 0xCC23), beyond the window: read through the RSMU pair.
  const SegmentBases& bases = board.gpu.mmio.bases();
  const uint32_t ctrl = bases.base[static_cast<uint32_t>(reg::Block::kNbio)][5] + atom::kRomOffsetCtrl;
  CHECK(ctrl >= drivertest::FakeNavi4xGpu::kBarBytes / 4);
  CHECK(board.gpu.regs.writes_to(index).size() >= 2 && board.gpu.regs.writes_to(index)[0] == 0);
  // A SMUIO version without a port.
  VbiosSourceInputs in = inputs_for(board, services);
  in.smuio = hardware::amd_core::IpVersion{13, 0, 3};
  AmdNavi4xVbiosSources no_port(in);
  CHECK(!no_port.read(atom::AtomSource::RomPort, out));
  // A ROM whose header is wrong.
  image[0] = 0;
  CHECK(!sources.read(atom::AtomSource::RomPort, out));
}

void test_source_rom_bar() {
  drivertest::DmaArena arena;
  FakeNavi4xBoard board;
  RomPci pci;
  drivertest::FakeNavi4xVram rom(0x10000);
  drivertest::FakeNavi4xSpaces spaces;
  spaces.windows = {{RomPci::kRomBase, &rom}};
  hardware::driver::DriverServices services;
  services.allocator = &arena;
  services.pci = &pci;
  services.register_spaces = &spaces;
  const std::vector<uint8_t> image = drivertest::make_navi4x_vbios();
  put(rom, 0, image);
  VbiosSourceInputs in = inputs_for(board, services);
  AmdNavi4xVbiosSources sources(in);
  ByteBuffer out(arena);
  // No address assigned: nothing is touched.
  CHECK(!sources.read(atom::AtomSource::RomBar, out) && pci.log.empty());
  pci.set(static_cast<uint32_t>(RomPci::kRomBase));
  CHECK(sources.read(atom::AtomSource::RomBar, out));
  CHECK(out.size() == image[2] * 512u && begins_with(out.view(), image));
  // The probe, the window decoded while it was read, then the register as it was (decoder off).
  CHECK(pci.log.size() == 4 && pci.log[0] == (kPciRomAddressMask & ~0xFFFFu) && pci.log[2] == (RomPci::kRomBase | kPciRomEnable));
  CHECK(pci.get() == RomPci::kRomBase);
  CHECK(spaces.opens.size() == 1 && spaces.opens[0].first == RomPci::kRomBase && spaces.opens[0].second == 0x10000);
  // Not an image, a window that cannot be opened, a gone function: false, the register restored.
  rom.write(0, 1, 0);
  CHECK(!sources.read(atom::AtomSource::RomBar, out) && out.size() == 0 && pci.get() == RomPci::kRomBase);
  rom.write(0, 1, 0x55);
  rom.write(2, 1, 0);   // a length of 0
  CHECK(!sources.read(atom::AtomSource::RomBar, out) && pci.get() == RomPci::kRomBase);
  rom.write(2, 1, image[2]);
  spaces.refuse_base = RomPci::kRomBase;
  CHECK(!sources.read(atom::AtomSource::RomBar, out) && pci.get() == RomPci::kRomBase);
  spaces.refuse_base = 0;
  pci.set(static_cast<uint32_t>(RomPci::kRomBase) | kPciRomEnable);   // left enabled by the firmware: left enabled
  CHECK(sources.read(atom::AtomSource::RomBar, out) && pci.get() == (RomPci::kRomBase | kPciRomEnable));
  pci.dead = true;
  CHECK(!sources.read(atom::AtomSource::RomBar, out));
  // No PCI at all.
  hardware::driver::DriverServices bare;
  in.services = &bare;
  AmdNavi4xVbiosSources no_pci(in);
  CHECK(!no_pci.read(atom::AtomSource::RomBar, out));
}

// --- AtomBios.md 7.1.1 acceptance and 7.5 ----------------------------------------------------------------------------------------------------
// Sources from a table: each one gives its bytes or nothing.
class TableSources final : public atom::IAtomImageSources {
 public:
  bool read(atom::AtomSource source, ByteBuffer& out) override {
    tried.push_back(source);
    out.clear();
    auto found = images.find(source);
    if (found == images.end()) return false;
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<atom::AtomSource, std::vector<uint8_t>> images;
  std::vector<atom::AtomSource> tried;
};

void test_vbios_read() {
  drivertest::DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  {
    AmdNavi4xVbios vbios(arena);
    TableSources sources;
    sources.images[atom::AtomSource::RomBar] = drivertest::make_navi4x_vbios();
    CHECK(vbios.read(sources, true) == VbiosStatus::kOk && vbios.valid());
    CHECK(vbios.fetch().source == atom::AtomSource::RomBar && vbios.scratch_base() == kNavi4xScratchBase);
    // amdgpu discrete order: ATRM, VFCT, SPM, the VRAM copy (posted), the platform ROM, then the ROM BAR.
    CHECK(sources.tried.size() == 6 && sources.tried[0] == atom::AtomSource::Atrm && sources.tried[3] == atom::AtomSource::VramBar &&
          sources.tried[5] == atom::AtomSource::RomBar);
    // A card that needs posting has no VRAM copy; a removable one no ATRM.
    sources.tried.clear();
    CHECK(vbios.read(sources, false, true) == VbiosStatus::kOk);
    for (atom::AtomSource s : sources.tried) CHECK(s != atom::AtomSource::VramBar && s != atom::AtomSource::Atrm);
    // A candidate that fails 7.2 is passed over for the next source.
    std::vector<uint8_t> broken = drivertest::make_navi4x_vbios();
    broken[0x30] ^= 0xFF;   // the ATI signature
    sources.images[atom::AtomSource::VramBar] = broken;
    const VbiosStatus with_broken = vbios.read(sources, true);
    CHECK(with_broken == VbiosStatus::kOk && vbios.fetch().source == atom::AtomSource::RomBar && vbios.fetch().rejected == 1);
    // Nothing anywhere.
    TableSources empty;
    CHECK(vbios.read(empty, true) == VbiosStatus::kNoImage && !vbios.valid() && vbios.bytes().empty() && vbios.scratch_base() == 0);
    // Legacy ROM header, no firmware_info, a firmware_info too short for the scratch base.
    TableSources legacy;
    legacy.images[atom::AtomSource::RomBar] = drivertest::make_navi4x_vbios(false);
    CHECK(vbios.read(legacy, true) == VbiosStatus::kNotAtomfirmware && !vbios.valid());
    TableSources no_info;
    no_info.images[atom::AtomSource::RomBar] = drivertest::make_navi4x_vbios(true, false);
    CHECK(vbios.read(no_info, true) == VbiosStatus::kNoScratch && !vbios.valid());
    TableSources zero_base;
    {
      amdatomtest::ImageBuilder b;
      b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;
      b.data(atom::data::kFirmwareInfo, drivertest::navi4x_firmware_info(0), 3, 1);
      zero_base.images[atom::AtomSource::RomBar] = b.build();
    }
    CHECK(vbios.read(zero_base, true) == VbiosStatus::kNoScratch);
    // Truncated at every length up to the master tables: never accepted, never read past the bytes.
    const std::vector<uint8_t> whole = drivertest::make_navi4x_vbios();
    for (size_t cut = 0; cut < 0x420 && cut < whole.size(); cut += 7) {
      TableSources t;
      t.images[atom::AtomSource::RomBar] = std::vector<uint8_t>(whole.begin(), whole.begin() + static_cast<long>(cut));
      CHECK(vbios.read(t, true) != VbiosStatus::kOk);
    }
    // Every single-bit flip of the header area and the tables: whatever the verdict, the read and the post stay inside the image.
    FakeNavi4xBoard board;
    AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
    for (size_t byte = 0; byte < whole.size(); byte += 3) {
      std::vector<uint8_t> flipped = whole;
      flipped[byte] ^= static_cast<uint8_t>(1u << (byte % 8));
      TableSources t;
      t.images[atom::AtomSource::RomBar] = flipped;
      if (vbios.read(t, true) == VbiosStatus::kOk) (void)vbios.post_after_reset(host, board.gpu.time);
    }
    vbios.clear();
  }
  CHECK(arena.live_heap_allocations() == heap);
}

// --- AtomBios.md 7.6: ASIC_Init v2.1 after a reset -------------------------------------------------------------------------------------------
void test_post_after_reset() {
  drivertest::DmaArena arena;
  FakeNavi4xBoard board;
  AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
  AmdNavi4xVbios vbios(arena);
  CHECK(vbios.post_after_reset(host, board.gpu.time) == VbiosStatus::kNotRead);
  TableSources sources;
  sources.images[atom::AtomSource::RomBar] = drivertest::make_navi4x_vbios();
  CHECK(vbios.read(sources, true) == VbiosStatus::kOk);
  const uint64_t s3 = (kNavi4xScratchBase + 3) * 4, s7 = (kNavi4xScratchBase + 7) * 4;
  board.gpu.regs.poke(s3, 0x20000000u | 0x4);   // hung while the reset ran
  CHECK(vbios.post_after_reset(host, board.gpu.time) == VbiosStatus::kOk && vbios.post_result().posted);
  CHECK((board.gpu.regs.peek(s7) & 0x200) != 0 && board.gpu.regs.peek(s3) == 0x4);
  // No ASIC_Init table: refused, the hung flag left set.
  TableSources no_init;
  no_init.images[atom::AtomSource::RomBar] = drivertest::make_navi4x_vbios(true, true, false);
  CHECK(vbios.read(no_init, true) == VbiosStatus::kOk);
  board.gpu.regs.poke(s3, 0x20000000u);
  CHECK(vbios.post_after_reset(host, board.gpu.time) == VbiosStatus::kPostFailed && vbios.post_error() != atom::AtomError::None);
  CHECK(board.gpu.regs.peek(s3) == 0x20000000u);
  // Out of memory for the interpreter at each allocation.
  for (uint64_t n = 0; n < 4; ++n) {
    AmdNavi4xVbios v(arena);
    CHECK(v.read(sources, true) == VbiosStatus::kOk);
    arena.fail_after(static_cast<uint32_t>(n));
    const VbiosStatus st = v.post_after_reset(host, board.gpu.time);
    arena.clear_failures();
    CHECK(st == VbiosStatus::kOutOfMemory || st == VbiosStatus::kOk);
  }
}

// --- AmdgpuCore.md 15.3 on SOC24 ------------------------------------------------------------------------------------------------------------
Mode1Inputs mode1_inputs() {
  Mode1Inputs in;
  in.mp0 = hardware::amd_core::IpVersion{14, 0, 3};
  in.mp1 = hardware::amd_core::IpVersion{14, 0, 3};
  in.vram_bytes = 16ull << 30;
  in.scratch_base = kNavi4xScratchBase;
  return in;
}

void test_mode1() {
  {
    FakeNavi4xBoard board;
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x1234);
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));
    hardware::amd_fw::ResolvedMailbox debug;
    CHECK(drivertest::navi4x_debug_mailbox(board.gpu.mmio, &debug));
    const uint64_t s3 = (kNavi4xScratchBase + 3) * 4;
    board.gpu.regs.poke(s3, 0x4);
    hardware::amd_core::AmdCoreMmio core(board.gpu.regs, board.gpu.time);
    AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
    AmdNavi4xMode1 mode1(board.gpu.mmio, core, board.pci, board.pci.info.address, host);
    const uint64_t before = board.gpu.time.total_delay_us();
    CHECK(mode1.run(mode1_inputs()) == Mode1Step::kNone && mode1.message_sent());
    // Message 2 through the debug mailbox (argument 0, then the message, then the response cleared), and the 1000 ms after it.
    CHECK(board.gpu.regs.writes_to(debug.message) == std::vector<uint64_t>{2});
    CHECK(board.gpu.regs.writes_to(debug.arguments[0]) == std::vector<uint64_t>{0});
    CHECK(board.gpu.time.total_delay_us() - before >= kSmuMode1WaitUs);
    CHECK(board.gpu.regs.peek(board.gpu.at(reg::kMpaspSmnC2pmsg81)) == 0);
    // The hung flag set first and cleared last; bus mastering off around the reset and the configuration back as it was.
    CHECK(board.gpu.regs.writes_to(s3) == (std::vector<uint64_t>{0x20000004u, 0x4}));
    CHECK(board.pci.command() == 0x0006);
  }
  // The PSP bootloader never becomes ready: 10 retries of 100 ms, the hung flag stays set.
  {
    FakeNavi4xBoard board;
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg35), 0);
    hardware::amd_core::AmdCoreMmio core(board.gpu.regs, board.gpu.time);
    AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
    AmdNavi4xMode1 mode1(board.gpu.mmio, core, board.pci, board.pci.info.address, host);
    const uint64_t before = board.gpu.time.total_delay_us();
    CHECK(mode1.run(mode1_inputs()) == Mode1Step::kBootloaderTimeout);
    CHECK(board.gpu.time.total_delay_us() - before >= kSmuMode1WaitUs + 10 * kPspBootloaderPolls - 100);
    CHECK((board.gpu.regs.peek((kNavi4xScratchBase + 3) * 4) & 0x20000000u) != 0 && board.pci.command() == 0x0006);
  }
  // The memory size never comes back.
  {
    FakeNavi4xBoard board;
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));
    board.gpu.regs.poke(board.gpu.at(reg::kRccDev0Epf0RccConfigMemsize), 0xFFFFFFFFu);
    hardware::amd_core::AmdCoreMmio core(board.gpu.regs, board.gpu.time);
    AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
    AmdNavi4xMode1 mode1(board.gpu.mmio, core, board.pci, board.pci.info.address, host);
    CHECK(mode1.run(mode1_inputs()) == Mode1Step::kMemsizeTimeout);
  }
  // Inputs that cannot work: nothing is written.
  {
    FakeNavi4xBoard board;
    hardware::amd_core::AmdCoreMmio core(board.gpu.regs, board.gpu.time);
    AmdNavi4xAtomHost host(board.gpu.mmio, board.pci, board.pci.info.address);
    AmdNavi4xMode1 mode1(board.gpu.mmio, core, board.pci, board.pci.info.address, host);
    board.gpu.regs.clear_log();
    Mode1Inputs in = mode1_inputs();
    in.scratch_base = 0;
    CHECK(mode1.run(in) == Mode1Step::kNoScratch);
    in = mode1_inputs();
    in.mp1 = hardware::amd_core::IpVersion{14, 0, 0};
    CHECK(mode1.run(in) == Mode1Step::kConfig);
    in = mode1_inputs();
    in.mp0 = hardware::amd_core::IpVersion{99, 0, 0};
    CHECK(mode1.run(in) == Mode1Step::kConfig);
    CHECK(board.gpu.regs.write_count() == 0 && !mode1.message_sent());
    // A function that is gone: the configuration cannot be saved; the hung flag was set and stays.
    board.pci.dead = true;
    CHECK(mode1.run(mode1_inputs()) == Mode1Step::kSaveFailed && !mode1.message_sent());
    CHECK((board.gpu.regs.peek((kNavi4xScratchBase + 3) * 4) & 0x20000000u) != 0);
  }
  CHECK(strcmp(mode1_step_name(Mode1Step::kBootloaderTimeout), "PSP bootloader not ready after reset") == 0);
  CHECK(strcmp(vbios_status_name(VbiosStatus::kNoImage), "no video BIOS image") == 0);
}

}  // namespace

// --- the board facts of the bring-up (AtomBios.md 9.2, 9.3, 15.1; FirmwarePspSmu.md 15.3) ----------------------------------------------------

VbiosBoardFacts board_facts(const std::vector<uint8_t>& image, uint32_t scratch4 = 0, bool* opened = nullptr) {
  atom::AmdAtomImage atom_image;
  const bool ok = atom_image.open(ConstByteView(image.data(), image.size())) == atom::AtomError::None;
  if (opened) *opened = ok;
  return ok ? read_vbios_board_facts(atom_image, scratch4) : VbiosBoardFacts();
}

void test_board_facts() {
  const std::vector<uint8_t> full =
      drivertest::make_navi4x_board_vbios(drivertest::kNavi4xFwCapSramEcc | drivertest::kNavi4xFwCapDynamicBootCfg, true, true);
  bool opened = false;
  const VbiosBoardFacts whole = board_facts(full, 0, &opened);
  VbiosBoardFacts f = whole;
  CHECK(opened);
  // GFXCLK and UCLK from firmware_info 3.1 (2500 / 1250 MHz), the rest from smu_info 4.0.
  const uint32_t want[kVbiosBootClocks] = {2500, 1200, 1250, 1800, 1100, 1000, 900};
  bool clocks = true;
  for (uint32_t i = 0; i < kVbiosBootClocks; ++i) clocks &= f.boot_mhz[i] == want[i];
  CHECK(clocks);
  CHECK(f.memory_ecc_capable && f.memory_ecc_default_on && f.sram_ecc && f.dynamic_boot_config && f.gddr6);
  // No ECC, no capability bits.
  f = board_facts(drivertest::make_navi4x_board_vbios(0, false, false));
  CHECK(!f.memory_ecc_capable && !f.memory_ecc_default_on && !f.sram_ecc && !f.dynamic_boot_config && f.gddr6);
  // umc_info 4.0: default-on without the capable bit is not capable.
  f = board_facts(drivertest::make_navi4x_board_vbios(0, false, true));
  CHECK(!f.memory_ecc_capable && f.memory_ecc_default_on);
  // No smu_info: only the firmware_info clocks; no umc_info: no ECC and the memory kind unknown.
  f = board_facts(drivertest::make_navi4x_board_vbios(0, true, true, false, false));
  CHECK(f.boot_mhz[0] == 2500 && f.boot_mhz[2] == 1250 && f.boot_mhz[1] == 0 && f.boot_mhz[3] == 0 && f.boot_mhz[6] == 0);
  CHECK(!f.memory_ecc_capable && !f.gddr6);
  // The plain image of the other tests: the firmware_info clocks only.
  f = board_facts(drivertest::make_navi4x_vbios());
  CHECK(f.boot_mhz[0] == 2500 && f.boot_mhz[4] == 0 && !f.memory_ecc_capable);
  // Every truncation and every single-bit flip: an image that still opens gives some subset of the facts, read inside the image (the
  // sanitizers check the bounds); none crashes.
  uint32_t opened_truncated = 0;
  for (size_t length = 0; length < full.size(); ++length) {
    std::vector<uint8_t> cut(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(length));
    (void)board_facts(cut, 0, &opened);
    opened_truncated += opened;
  }
  uint32_t flipped_differs = 0;
  for (size_t byte = 0; byte < full.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = full;
      flipped[byte] = static_cast<uint8_t>(flipped[byte] ^ (1u << bit));
      const VbiosBoardFacts g = board_facts(flipped);
      flipped_differs += g.memory_ecc_capable != whole.memory_ecc_capable || g.boot_mhz[1] != whole.boot_mhz[1];
    }
  }
  CHECK(flipped_differs > 0);   // the flips reach the fields
  (void)opened_truncated;
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_atom_host();
  test_word_space();
  test_source_vram();
  test_source_rom_port();
  test_source_rom_bar();
  test_vbios_read();
  test_post_after_reset();
  test_mode1();
  test_board_facts();
  if (g_failed) {
    printf("AmdNavi4xVbiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xVbiosTest: all passed\n");
  return 0;
}
