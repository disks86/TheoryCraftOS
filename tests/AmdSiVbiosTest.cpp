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

// Host test of the video BIOS of a GFX6 / GFX7 GPU (AmdSiVbios; docs/Hardware/AMD/SouthernSeaIslands.md 7.1 steps 1-2, 15.5, 15.6;
// docs/Hardware/AMD/AtomBios.md 6.1, 7.1-7.6): the interpreter's host (registers by dword index, MM_INDEX beyond the window, PCI
// configuration space of 1, 2 and 4 bytes), the ROM BAR copy with its sizing and restore, every image source of amdgpu's order for SI and
// CIK (ROM port through ROM_INDEX / ROM_DATA and through the SMC space, VRAM copy, ROM BAR, disabled ROM, the platform's), the load with its
// FirmwareInfo facts, PowerPlay BACO capability and scratch set-up, ASIC_Init with the boot clocks, and every refusal, a truncated image at
// every length and images with flipped bits; and the full-reset method of 15.6.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVbios.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVbios.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kRomBase = 0xD0000000;
constexpr uint64_t kVramBase = 0xC0000000;

// Configuration space with a sizable expansion ROM BAR (the address bits outside the size read back as 0) and BAR 0.
class RomPci final : public IPciBus {
 public:
  const char* name() const override { return "rom pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    ++reads;
    const auto found = config.find(offset);
    return found == config.end() ? 0 : found->second;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    writes.push_back({offset, value});
    if (offset == kPciRomBarOffset) value &= rom_size ? (~(rom_size - 1) | kPciRomBarEnable) : 0;
    config[offset] = value;
    if (offset == kPciRomBarOffset) decode_on_during_copy = decode_on_during_copy || (value & kPciRomBarEnable);
  }
  uint64_t memory_bar(PciAddress, uint8_t index) const override { return index == 0 ? bar0 : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  mutable std::map<uint16_t, uint32_t> config;
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  mutable int reads = 0;
  mutable bool decode_on_during_copy = false;
  uint32_t rom_size = 0;   // 0: no ROM BAR
  uint64_t bar0 = kVramBase;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    for (auto& [base, space] : windows) {
      if (base == physical && bytes <= space->length()) return space;
    }
    return nullptr;
  }
  std::vector<std::pair<uint64_t, driver::IRegisterSpace*>> windows;
};

void fill(FakeAmdSiVram& space, const std::vector<uint8_t>& bytes) {
  for (size_t i = 0; i < bytes.size(); ++i) space.write(i, 1, bytes[i]);
}

struct Rig {
  explicit Rig(Gen gen, Chip chip) : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), info(chip_info(chip)),
                                     rom(0, 128 * 1024), vram(0, 1u << 20) {
    services.allocator = &allocator;
    services.time = &time;
    services.pci = &pci;
    services.register_spaces = &spaces;
    spaces.windows = {{kRomBase, &rom}, {kVramBase, &vram}};
    gpu.bar.poke(0x5428, 1024);
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  const ChipInfo& info;
  amdsitest::TestAllocator allocator;
  RomPci pci;
  Spaces spaces;
  FakeAmdSiVram rom, vram;
  driver::DriverServices services;
};

std::vector<uint8_t> image(const amdsitest::VbiosSpec& spec = amdsitest::VbiosSpec()) { return amdsitest::build_vbios(spec); }

bool view_equals(ConstByteView view, const std::vector<uint8_t>& bytes, size_t count) {
  if (view.size() < count || bytes.size() < count) return false;
  for (size_t i = 0; i < count; ++i) if (view[i] != bytes[i]) return false;
  return true;
}

// A source that hands out fixed bytes for chosen sources (the platform's, or a stand-in for any source).
class FixedSources final : public amd_atom::IAtomImageSources, public IAmdSiPlatformVbios {
 public:
  bool read(amd_atom::AtomSource source, ByteBuffer& out) override {
    reads.push_back(source);
    const auto found = images.find(source);
    if (found == images.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<amd_atom::AtomSource, std::vector<uint8_t>> images;
  std::vector<amd_atom::AtomSource> reads;
};

// --- the host ------------------------------------------------------------------------------------------------------------------------

void test_host() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiAtomHost host(rig.access, rig.pci, {1, 0, 0});
  // Dword indices; inside the window directly, beyond it through MM_INDEX / MM_DATA.
  rig.gpu.bar.poke(0x5428, 0x400);
  CHECK_EQ(host.read_register(0x150A), 0x400);
  host.write_register(0x150A, 0x800);
  CHECK_EQ(rig.gpu.bar.peek(0x5428), 0x800);
  host.write_register(0x10000, 0x1234);   // byte 0x40000: past the 256 KB window
  CHECK_EQ(rig.gpu.far.values[0x40000], 0x1234);
  CHECK_EQ(host.read_register(0x10000), 0x1234);
  // An index whose byte offset does not fit 32 bits: nothing touched.
  rig.gpu.bar.clear_log();
  CHECK_EQ(host.read_register(0x40000000), 0);
  host.write_register(0x40000000, 1);
  CHECK_EQ(rig.gpu.bar.accesses().size(), 0);
  // No PLL or MC space on amdgpu.
  uint32_t v = 7;
  CHECK(!host.read_pll(1, &v));
  CHECK(!host.write_pll(1, 1));
  CHECK(!host.read_mc(1, &v));
  CHECK(!host.write_mc(1, 1));
  CHECK_EQ(v, 7);
  // Configuration space: 1, 2 and 4 bytes inside one dword; narrow writes merge into their dword.
  rig.pci.config[0x40] = 0x44332211;
  CHECK(host.read_config(0x40, 4, &v));
  CHECK_EQ(v, 0x44332211);
  CHECK(host.read_config(0x41, 1, &v));
  CHECK_EQ(v, 0x22);
  CHECK(host.read_config(0x42, 2, &v));
  CHECK_EQ(v, 0x4433);
  CHECK(host.write_config(0x43, 1, 0xAB));
  CHECK_EQ(rig.pci.config[0x40], 0xAB332211);
  CHECK(host.write_config(0x40, 2, 0xBEEF));
  CHECK_EQ(rig.pci.config[0x40], 0xAB33BEEF);
  CHECK(host.write_config(0x44, 4, 0x01020304));
  CHECK_EQ(rig.pci.config[0x44], 0x01020304);
  // Refused: a width of 3 or 8, an access across a dword, past the 4 KB space.
  const size_t writes = rig.pci.writes.size();
  CHECK(!host.read_config(0x40, 3, &v));
  CHECK(!host.read_config(0x40, 8, &v));
  CHECK(!host.read_config(0x43, 2, &v));
  CHECK(!host.read_config(0x42, 4, &v));
  CHECK(!host.read_config(4096, 1, &v));
  CHECK(!host.write_config(0x43, 2, 0));
  CHECK(!host.write_config(4096, 4, 0));
  CHECK(!host.write_config(0x40, 0, 0));
  CHECK_EQ(rig.pci.writes.size(), writes);
}

// --- the ROM BAR -----------------------------------------------------------------------------------------------------------------------

void test_rom_bar() {
  {
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    rig.pci.rom_size = 128 * 1024;
    rig.pci.config[kPciRomBarOffset] = static_cast<uint32_t>(kRomBase);   // assigned, decode off
    rig.pci.config[0x04] = 0x00100000;                                  // a status bit; memory decode off
    const std::vector<uint8_t> bytes = image();
    fill(rig.rom, bytes);
    AmdSiRomBar bar(rig.services, {1, 0, 0});
    ByteBuffer out(rig.allocator);
    CHECK(bar.copy_rom_bar(out));
    CHECK_EQ(out.size(), 128 * 1024);
    CHECK(view_equals(out.view(), bytes, bytes.size()));
    CHECK(rig.pci.decode_on_during_copy);
    // Put back as it was: the BAR (decode off again) and the command register (memory decode off, status untouched).
    CHECK_EQ(rig.pci.config[kPciRomBarOffset], kRomBase);
    CHECK_EQ(rig.pci.config[0x04] & 0xFFFF, 0);
    // The sizing write (all address ones) came before the decode-enable write.
    CHECK(rig.pci.writes.size() >= 4);
    CHECK_EQ(rig.pci.writes[0].first, kPciRomBarOffset);
    CHECK_EQ(rig.pci.writes[0].second, kPciRomBarAddressMask);
  }
  {
    // A ROM larger than the copy limit is cut there.
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    rig.pci.rom_size = 4u << 20;
    rig.pci.config[kPciRomBarOffset] = static_cast<uint32_t>(kRomBase);
    FakeAmdSiVram big(0, 4u << 20);
    rig.spaces.windows = {{kRomBase, &big}};
    AmdSiRomBar bar(rig.services, {1, 0, 0});
    ByteBuffer out(rig.allocator);
    CHECK(bar.copy_rom_bar(out));
    CHECK_EQ(out.size(), kRomBarMaxCopy);
  }
  {
    // Memory decode already on: the command register is not written.
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    rig.pci.rom_size = 128 * 1024;
    rig.pci.config[kPciRomBarOffset] = static_cast<uint32_t>(kRomBase);
    rig.pci.config[0x04] = 0x0002;
    AmdSiRomBar bar(rig.services, {1, 0, 0});
    ByteBuffer out(rig.allocator);
    CHECK(bar.copy_rom_bar(out));
    for (const auto& w : rig.pci.writes) CHECK(w.first != 0x04);
  }
  {
    // No ROM BAR; a BAR with no address; a ROM that cannot be mapped; no PCI bus; the copy's memory refused.
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    AmdSiRomBar bar(rig.services, {1, 0, 0});
    ByteBuffer out(rig.allocator);
    CHECK(!bar.copy_rom_bar(out));
    CHECK_EQ(rig.pci.config[kPciRomBarOffset], 0);
    rig.pci.rom_size = 128 * 1024;
    CHECK(!bar.copy_rom_bar(out));
    CHECK_EQ(rig.pci.config[kPciRomBarOffset], 0);
    rig.pci.config[kPciRomBarOffset] = 0xE0000000;   // nothing mapped there
    CHECK(!bar.copy_rom_bar(out));
    CHECK_EQ(rig.pci.config[kPciRomBarOffset], 0xE0000000);
    CHECK_EQ(rig.pci.config[0x04] & 0xFFFF, 0);
    rig.pci.config[kPciRomBarOffset] = static_cast<uint32_t>(kRomBase);
    rig.allocator.fail_at = 0;
    rig.allocator.count = 0;
    CHECK(!bar.copy_rom_bar(out));
    CHECK_EQ(out.size(), 0);
    CHECK_EQ(rig.pci.config[kPciRomBarOffset], kRomBase);
    rig.allocator.fail_at = -1;
    driver::DriverServices none = rig.services;
    none.pci = nullptr;
    AmdSiRomBar orphan(none, {1, 0, 0});
    CHECK(!orphan.copy_rom_bar(out));
  }
}

// --- sources and order -----------------------------------------------------------------------------------------------------------------

void test_sources() {
  using amd_atom::AtomSource;
  for (Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    Rig rig(gen, gen == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire);
    const std::vector<uint8_t> bytes = image();
    rig.gpu.rom = bytes;
    AmdSiVbiosSources sources(rig.services, {1, 0, 0}, rig.access, rig.info, nullptr);
    ByteBuffer out(rig.allocator);
    // The ROM port: SI through ROM_INDEX / ROM_DATA, CIK through the SMC space; the image as long as its byte 2 says.
    CHECK(sources.read(AtomSource::RomPort, out));
    CHECK_EQ(out.size(), (bytes[2] * 512u + 3) & ~3u);
    CHECK(view_equals(out.view(), bytes, bytes.size()));
    if (gen == Gen::Gfx7) CHECK_EQ(rig.gpu.smc_peek(0xC0600010), 0);
    // A ROM port with no image: refused.
    rig.gpu.rom.clear();
    CHECK(!sources.read(AtomSource::RomPort, out));
    // The VRAM copy: the first 256 KB of BAR 0.
    fill(rig.vram, bytes);
    CHECK(sources.read(AtomSource::VramBar, out));
    CHECK_EQ(out.size(), amd_atom::kVramImageBytes);
    CHECK(view_equals(out.view(), bytes, bytes.size()));
    rig.pci.bar0 = 0;
    CHECK(!sources.read(AtomSource::VramBar, out));
    rig.pci.bar0 = 0xB0000000;   // not mappable
    CHECK(!sources.read(AtomSource::VramBar, out));
    // The ROM BAR, and the disabled-ROM sequence that reads it with the ROM enabled and puts the registers back.
    rig.pci.rom_size = 128 * 1024;
    rig.pci.config[kPciRomBarOffset] = static_cast<uint32_t>(kRomBase);
    fill(rig.rom, bytes);
    CHECK(sources.read(AtomSource::RomBar, out));
    CHECK(view_equals(out.view(), bytes, bytes.size()));
    rig.gpu.bar.poke(0x5420, 0x2);   // BUS_CNTL.BIOS_ROM_DIS set by the firmware
    CHECK(sources.read(AtomSource::DisabledRom, out));
    CHECK(view_equals(out.view(), bytes, bytes.size()));
    CHECK_EQ(rig.gpu.bar.peek(0x5420), 0x2);   // written back
    // Without a platform: ATRM, VFCT and the platform ROM are absent; no SPM on these chips.
    for (AtomSource s : {AtomSource::Atrm, AtomSource::Vfct, AtomSource::PlatformRom, AtomSource::Spm}) CHECK(!sources.read(s, out));
    // With one: its images.
    FixedSources platform;
    platform.images[AtomSource::Vfct] = bytes;
    AmdSiVbiosSources with(rig.services, {1, 0, 0}, rig.access, rig.info, &platform);
    CHECK(with.read(AtomSource::Vfct, out));
    CHECK_EQ(out.size(), bytes.size());
    CHECK(!with.read(AtomSource::Atrm, out));
    CHECK(!with.read(AtomSource::PlatformRom, out));
    CHECK_EQ(platform.reads.size(), 3);
  }
  {
    // An APU has no ROM port.
    Rig rig(Gen::Gfx7, Chip::Kaveri);
    rig.gpu.rom = image();
    AmdSiVbiosSources sources(rig.services, {1, 0, 0}, rig.access, rig.info, nullptr);
    ByteBuffer out(rig.allocator);
    rig.gpu.bar.clear_log();
    CHECK(!sources.read(AtomSource::RomPort, out));
    CHECK_EQ(rig.gpu.bar.accesses().size(), 0);
  }
  // amdgpu's orders (AtomBios.md 7.1.1).
  {
    const amd_atom::AtomFetchOrder posted = vbios_fetch_order(chip_info(Chip::Tahiti), true, true);
    const AtomSource want[] = {AtomSource::Atrm, AtomSource::Vfct, AtomSource::Spm, AtomSource::VramBar, AtomSource::PlatformRom,
                               AtomSource::RomBar, AtomSource::RomPort, AtomSource::DisabledRom};
    CHECK_EQ(posted.count, 8);
    for (uint32_t i = 0; i < 8 && i < posted.count; ++i) CHECK(posted.sources[i] == want[i]);
    const amd_atom::AtomFetchOrder unposted = vbios_fetch_order(chip_info(Chip::Bonaire), false, true);
    CHECK_EQ(unposted.count, 7);
    for (uint32_t i = 0; i < unposted.count; ++i) CHECK(unposted.sources[i] != AtomSource::VramBar);
    const amd_atom::AtomFetchOrder no_bar0 = vbios_fetch_order(chip_info(Chip::Bonaire), true, false);
    CHECK_EQ(no_bar0.count, 7);
    const amd_atom::AtomFetchOrder apu = vbios_fetch_order(chip_info(Chip::Kaveri), false, true);
    CHECK_EQ(apu.count, 4);
    CHECK(apu.sources[0] == AtomSource::Vfct);
    CHECK(apu.sources[1] == AtomSource::VramBar);
    CHECK(vbios_fetch_policy(chip_info(Chip::Mullins)) == amd_atom::AtomFetchPolicy::AmdgpuApu);
    CHECK(vbios_fetch_policy(chip_info(Chip::Hawaii)) == amd_atom::AtomFetchPolicy::AmdgpuDiscrete);
  }
}

// --- load and post ---------------------------------------------------------------------------------------------------------------------

void test_load_and_post() {
  for (Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    Rig rig(gen, gen == Gen::Gfx6 ? Chip::Pitcairn : Chip::Hawaii);
    amdsitest::VbiosSpec spec;
    spec.memsize_mib = 4096;
    spec.reference_10khz = 2500;
    spec.memory_reference_10khz = 2600;
    rig.gpu.rom = image(spec);
    rig.gpu.bar.poke(0x5428, 0);
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    CHECK(!vbios.loaded());
    CHECK(vbios.post() == VbiosStatus::NotLoaded);
    CHECK(vbios.image().empty());
    AmdSiVbiosSources sources(rig.services, {1, 0, 0}, rig.access, rig.info, nullptr);
    rig.gpu.bar.poke(0x1724 + 8, 0xFFFFFFFF);   // BIOS_SCRATCH_2 (dword 0x5CB)
    rig.gpu.bar.poke(0x1724 + 24, 0);           // BIOS_SCRATCH_6 (dword 0x5CF)
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    CHECK(vbios.loaded());
    const VbiosFacts& f = vbios.facts();
    CHECK(f.source == amd_atom::AtomSource::RomPort);
    CHECK_EQ(f.image_bytes, vbios.image().size());
    CHECK(view_equals(vbios.image(), rig.gpu.rom, rig.gpu.rom.size()));
    CHECK_EQ(f.firmware_revision, 0x0F0012AB);
    CHECK_EQ(f.reference_10khz, 2500);
    CHECK_EQ(f.reference_khz(), 25000);
    CHECK_EQ(f.memory_reference_10khz, 2600);
    CHECK_EQ(f.default_sclk_10khz, 80000);
    CHECK_EQ(f.default_mclk_10khz, 120000);
    CHECK(!f.powerplay);
    CHECK(!f.powerplay_baco);
    CHECK_EQ(f.scratch.scratch_base, amd_atom::kAmdgpuLegacyScratchBase);
    CHECK_EQ(f.scratch.scratch_bytes, amd_atom::kDefaultScratchBytes);
    CHECK(vbios.interpreter() != nullptr);
    CHECK(vbios.fetch_result().ok());
    // 7.5 steps 2-3: S2 VRI_BRIGHT_ENABLE and the DPMS state cleared, S6 ACC_BLOCK_DISPLAY_SWITCH set; the rest of S2 kept.
    CHECK(rig.gpu.bar.peek(0x1724 + 8) != 0xFFFFFFFF);
    CHECK(rig.gpu.bar.peek(0x1724 + 8) != 0);
    CHECK(rig.gpu.bar.peek(0x1724 + 24) != 0);
    // ASIC_Init: the 16-dword parameter space with the boot clocks; the table sets CONFIG_MEMSIZE.
    amd_atom::AtomRun run;
    CHECK(vbios.post(&run) == VbiosStatus::Ok);
    CHECK(run.ok());
    CHECK_EQ(rig.gpu.bar.peek(0x5428), 4096);
    CHECK_EQ(rig.gpu.bar.peek(amdsitest::kVbiosSclkEcho * 4), 80000);
    CHECK_EQ(rig.gpu.bar.peek(amdsitest::kVbiosMclkEcho * 4), 120000);
    // The identification strings are there for VBIOS INFO (empty fields read "--N/A--" or nothing).
    CHECK(vbios.atom_image().is_open());
  }
}

void test_powerplay() {
  for (uint32_t caps : {0u, kPowerPlayCapBaco, kPowerPlayCapBaco | 0x1u}) {
    Rig rig(Gen::Gfx7, Chip::Bonaire);
    amdsitest::VbiosSpec spec;
    spec.powerplay = true;
    spec.platform_caps = caps;
    rig.gpu.rom = image(spec);
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    AmdSiVbiosSources sources(rig.services, {1, 0, 0}, rig.access, rig.info, nullptr);
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    CHECK(vbios.facts().powerplay);
    CHECK(vbios.facts().powerplay_baco == ((caps & kPowerPlayCapBaco) != 0));
  }
}

void test_refusals() {
  Rig rig(Gen::Gfx6, Chip::CapeVerde);
  AmdSiVbiosSources sources(rig.services, {1, 0, 0}, rig.access, rig.info, nullptr);
  const auto load = [&](const std::vector<uint8_t>& bytes) {
    rig.gpu.rom = bytes;
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    const VbiosStatus status = vbios.load(sources, rig.info, false, true);
    if (status != VbiosStatus::Ok) {
      CHECK(!vbios.loaded());
      CHECK(vbios.image().empty());
      CHECK(vbios.interpreter() == nullptr);
      CHECK(vbios.post() == VbiosStatus::NotLoaded);
    }
    return status;
  };
  CHECK(load({}) == VbiosStatus::NoImage);
  amdsitest::VbiosSpec spec;
  spec.firmware_info = false;
  CHECK(load(image(spec)) == VbiosStatus::NoFirmwareInfo);
  spec = amdsitest::VbiosSpec();
  spec.reference_10khz = 0;
  CHECK(load(image(spec)) == VbiosStatus::NoFirmwareInfo);
  spec = amdsitest::VbiosSpec();
  spec.fi_frev = 3;   // an atomfirmware revision on a legacy chip
  spec.fi_crev = 1;
  CHECK(load(image(spec)) == VbiosStatus::NoFirmwareInfo);
  spec = amdsitest::VbiosSpec();
  spec.fi_frev = 9;   // a revision nobody defines
  CHECK(load(image(spec)) == VbiosStatus::NoFirmwareInfo);
  // ASIC_Init missing, or no boot clocks: the load works, the post does not.
  {
    spec = amdsitest::VbiosSpec();
    spec.asic_init = false;
    rig.gpu.rom = image(spec);
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    amd_atom::AtomRun run;
    CHECK(vbios.post(&run) == VbiosStatus::PostFailed);
    CHECK(run.error == amd_atom::AtomError::TableMissing);
  }
  {
    spec = amdsitest::VbiosSpec();
    spec.sclk_10khz = 0;
    rig.gpu.rom = image(spec);
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    CHECK_EQ(vbios.facts().default_sclk_10khz, 0);
    CHECK(vbios.post() == VbiosStatus::NoClocks);
  }
  {
    // A second load replaces the first and a failed one leaves nothing behind.
    rig.gpu.rom = image();
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::Ok);
    rig.gpu.rom.clear();
    CHECK(vbios.load(sources, rig.info, false, true) == VbiosStatus::NoImage);
    CHECK(!vbios.loaded());
    CHECK(vbios.image().empty());
  }
  // Every allocation failing in turn: a clean refusal, then success.
  rig.gpu.rom = image();
  for (int64_t at = 0;; ++at) {
    rig.allocator.fail_at = at;
    rig.allocator.count = 0;
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    const VbiosStatus status = vbios.load(sources, rig.info, false, true);
    rig.allocator.fail_at = -1;
    if (status == VbiosStatus::Ok) {
      CHECK(vbios.loaded());
      break;
    }
    CHECK(status == VbiosStatus::OutOfMemory || status == VbiosStatus::NoImage);
    CHECK(!vbios.loaded());
    if (at > 64) {
      CHECK(false);
      break;
    }
  }
}

// Truncated images at every length and images with flipped bits: refused or loaded, never a fault (ASan / UBSan watch the reads), and a
// load that succeeds gives an image that still opens.
void test_damaged_images() {
  Rig rig(Gen::Gfx6, Chip::Oland);
  FixedSources only;
  amdsitest::VbiosSpec spec;
  spec.powerplay = true;
  spec.platform_caps = kPowerPlayCapBaco;
  spec.memsize_mib = 2048;
  const std::vector<uint8_t> good = image(spec);
  for (size_t length = 0; length < good.size(); ++length) {
    only.images[amd_atom::AtomSource::Vfct] = std::vector<uint8_t>(good.begin(), good.begin() + static_cast<ptrdiff_t>(length));
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    const VbiosStatus status = vbios.load(only, rig.info, false, true);
    if (status == VbiosStatus::Ok) {
      CHECK(vbios.atom_image().is_open());
      (void)vbios.post();
    }
  }
  uint32_t seed = 0x1234567u;
  int loaded = 0;
  for (int round = 0; round < 3000; ++round) {
    std::vector<uint8_t> bytes = good;
    const int flips = 1 + round % 4;
    for (int i = 0; i < flips; ++i) {
      seed = seed * 1664525u + 1013904223u;
      const size_t at = (seed >> 8) % bytes.size();
      bytes[at] ^= static_cast<uint8_t>(1u << ((seed >> 4) & 7));
    }
    only.images[amd_atom::AtomSource::Vfct] = bytes;
    AmdSiVbios vbios(rig.allocator, rig.access, rig.pci, {1, 0, 0});
    if (vbios.load(only, rig.info, false, true) == VbiosStatus::Ok) {
      ++loaded;
      (void)vbios.post();
    }
  }
  CHECK(loaded > 0);   // most single flips land in padding or data and leave a usable image
}

// --- the full-reset method (15.6) ------------------------------------------------------------------------------------------------------

void test_reset_method() {
  FullResetFacts baco;
  baco.powerplay_active = true;
  baco.powerplay_baco_capability = true;
  baco.cc_bif_bx_fusestrap0 = 0x2;   // STRAP_BIF_PX_CAPABLE
  CHECK(full_reset_method(chip_info(Chip::Bonaire), Chip::Bonaire, baco) == FullResetMethod::Baco);
  CHECK(full_reset_method(chip_info(Chip::Hawaii), Chip::Hawaii, baco) == FullResetMethod::Baco);
  // GFX6 always takes the configuration reset; APUs get none.
  CHECK(full_reset_method(chip_info(Chip::Tahiti), Chip::Tahiti, baco) == FullResetMethod::PciConfig);
  CHECK(full_reset_method(chip_info(Chip::Kaveri), Chip::Kaveri, baco) == FullResetMethod::None);
  CHECK(full_reset_method(chip_info(Chip::Kabini), Chip::Kabini, baco) == FullResetMethod::None);
  // Each condition of "supported" taken away in turn.
  FullResetFacts f = baco;
  f.powerplay_active = false;
  CHECK(full_reset_method(chip_info(Chip::Bonaire), Chip::Bonaire, f) == FullResetMethod::PciConfig);
  f = baco;
  f.virtual_function = true;
  CHECK(full_reset_method(chip_info(Chip::Bonaire), Chip::Bonaire, f) == FullResetMethod::PciConfig);
  f = baco;
  f.entering_s3 = true;
  CHECK(full_reset_method(chip_info(Chip::Bonaire), Chip::Bonaire, f) == FullResetMethod::PciConfig);
  f = baco;
  f.powerplay_baco_capability = false;
  CHECK(full_reset_method(chip_info(Chip::Bonaire), Chip::Bonaire, f) == FullResetMethod::PciConfig);
  f = baco;
  f.cc_bif_bx_fusestrap0 = 0;
  CHECK(full_reset_method(chip_info(Chip::Hawaii), Chip::Hawaii, f) == FullResetMethod::PciConfig);
  CHECK(strcmp(full_reset_method_name(FullResetMethod::Baco), "BACO") == 0);
  CHECK(strcmp(vbios_status_name(VbiosStatus::PostFailed), "ASIC_Init failed") == 0);
}

}  // namespace

int main() {
  test_host();
  test_rom_bar();
  test_sources();
  test_load_and_post();
  test_powerplay();
  test_refusals();
  test_damaged_images();
  test_reset_method();
  if (g_failed) {
    printf("AmdSiVbiosTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdSiVbiosTest: passed\n");
  return 0;
}
