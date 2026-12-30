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

// The registration and driver instance of docs/Hardware/AMD/EvergreenNorthernIslands.md 18 steps 1 - 2: the PCI patterns of 1.2, BAR
// sizing over configuration space, the expansion ROM read and the ATOM BIOS (a made-up image whose ASIC_Init "posts" the card by
// writing CONFIG_MEMSIZE), the PCIe capability and the upstream bridge's link speed, the whole bring-up through the instance, and the
// failures before the device (no BAR, no ROM, a non-ATOM ROM, missing services), each leaving the function as it was.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "AtomBiosImage.hpp"
#include "FakeAmdEvergreenBoard.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegistration.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"

using namespace hardware::amd_evergreen;
namespace driver = hardware::driver;
using drivertest::FakeAmdEvergreenBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramBase = 0xC000'0000ull, kVramBarBytes = FakeAmdEvergreenBoard::kVisibleBytes;
constexpr uint64_t kMmioBase = 0xFE00'0000ull, kMmioBarBytes = 256u << 10;
constexpr uint64_t kRomBase = 0xFD00'0000ull, kRomBarBytes = 128u << 10;
constexpr uint64_t kWindow = AmdEvergreenDevice::kVramWindowBytes;
constexpr hardware::PciAddress kGpu{1, 0, 0}, kBridge{0, 1, 0};

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// Configuration space of the GPU (bus 1) and of the bridge above it (bus 0), with BARs that answer the all-ones probe with their size.
class FakePci final : public hardware::IPciBus {
 public:
  struct Function {
    hardware::PciAddress address;
    std::map<uint16_t, uint32_t> config;
    std::map<uint16_t, uint64_t> bar_sizes;   // BAR register offset -> size (64-bit BARs: the low register)
    std::map<uint8_t, uint16_t> caps;
    std::vector<std::pair<uint16_t, uint32_t>> writes;
  };
  std::vector<Function> functions;
  bool dead = false;

  Function* find(hardware::PciAddress a) {
    for (Function& f : functions)
      if (f.address.bus == a.bus && f.address.device == a.device && f.address.function == a.function) return &f;
    return nullptr;
  }
  const Function* find(hardware::PciAddress a) const { return const_cast<FakePci*>(this)->find(a); }

  const char* name() const override { return "fake pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    const Function& f = functions[index];
    const uint32_t id = f.config.count(0) ? f.config.at(0) : 0xFFFFFFFFu;
    *out = {f.address, static_cast<uint16_t>(id), static_cast<uint16_t>(id >> 16), 0x03, 0x00, 0x00};
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    const Function* f = find(a);
    if (dead || !f) return 0xFFFFFFFFu;
    auto it = f->config.find(offset);
    return it == f->config.end() ? 0 : it->second;
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    Function* f = const_cast<FakePci*>(this)->find(a);
    if (dead || !f) return;
    f->writes.push_back({offset, value});
    uint32_t stored = value;
    // An unimplemented BAR (and the upper half of a 32-bit one) is hard-wired to zero.
    if (offset >= 0x10 && offset < 0x28 && !f->bar_sizes.count(offset) && !(f->bar_sizes.count(offset - 4) && (f->config[offset - 4] & 6u) == 4u)) {
      stored = 0;
    }
    // A BAR keeps its flag bits and only the address bits its size allows.
    for (const auto& [reg, size] : f->bar_sizes) {
      const uint32_t old = f->config[reg];
      if (offset == reg) {
        const uint32_t flags = reg == 0x30 ? (value & 1u) : (old & 0xFu);
        const uint32_t mask = static_cast<uint32_t>(~(size - 1)) & (reg == 0x30 ? 0xFFFFF800u : 0xFFFFFFF0u);
        stored = (value & mask) | flags;
      } else if (offset == reg + 4 && reg != 0x30 && (f->config[reg] & 6u) == 4u) {
        stored = value & static_cast<uint32_t>(~(size - 1) >> 32);
      }
    }
    f->config[offset] = stored;
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    const uint32_t low = read32(a, static_cast<uint16_t>(0x10 + index * 4));
    return (low & ~0xFull) | (uint64_t{read32(a, static_cast<uint16_t>(0x14 + index * 4))} << 32);
  }
  uint16_t find_capability(hardware::PciAddress a, uint8_t id) const override {
    const Function* f = find(a);
    if (!f) return 0;
    auto it = f->caps.find(id);
    return it == f->caps.end() ? 0 : it->second;
  }
};

// Lends the register model for BAR2 and "maps" BAR0 (the board's window) and the ROM (the image) as host memory.
class FakeMapper final : public hardware::IRegisterMapper, public driver::IRegisterSpaceSource {
 public:
  FakeMapper(FakeAmdEvergreenBoard& board, std::vector<uint8_t>& rom) : board_(board), rom_(rom) {}
  bool lend_registers = true;
  uint32_t rom_maps = 0, window_maps = 0;
  bool rom_enabled_when_mapped = false;
  FakePci* pci = nullptr;

  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (!lend_registers || physical != kMmioBase || bytes > board_.gpu.mmio.length()) return nullptr;
    return &board_.gpu.mmio;
  }
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    if (physical >= kRomBase && physical + length <= kRomBase + kRomBarBytes && physical - kRomBase + length <= rom_.size()) {
      ++rom_maps;
      rom_enabled_when_mapped = (pci->read32(kGpu, 0x30) & 1u) != 0;
      *region = hardware::MmioRegion(reinterpret_cast<uintptr_t>(rom_.data() + (physical - kRomBase)), length);
      return true;
    }
    const uint64_t window_base = kVramBase + board_.window_offset;
    if (physical >= window_base && physical + length <= window_base + board_.window_size) {
      ++window_maps;
      *region = hardware::MmioRegion(reinterpret_cast<uintptr_t>(board_.window.data()) + (physical - window_base), length);
      return true;
    }
    return false;
  }

 private:
  FakeAmdEvergreenBoard& board_;
  std::vector<uint8_t>& rom_;
};

// An ATOM image: ROM header and PCI data structure as 7.2 of RadeonKmsCore checks them, FirmwareInfo with the clocks and a reference
// clock, and an ASIC_Init (command table 0) that writes CONFIG_MEMSIZE = 1024 (MiB).
std::vector<uint8_t> make_rom() {
  atomimage::Image image;
  image.sclk = 72500;
  image.mclk = 100000;
  atomimage::Table init{0, 0, 2, {}};
  init.code.move(atomimage::REG, 0x5428 >> 2, atomimage::IMM, 1024).eot();
  image.tables.push_back(init);
  std::vector<uint8_t> rom = image.build();
  rom[2] = static_cast<uint8_t>(rom.size() / 512);
  rom[0x18] = 0xC0;
  rom[0x19] = 0x01;
  memcpy(&rom[0x1C0], "PCIR", 4);
  rom[0x1C0 + 0x14] = 0;   // x86 code
  // FirmwareInfo long enough to carry the reference clock (27 MHz).
  rom[atomimage::Image::kFwi] = 0x60;
  rom[atomimage::Image::kFwi + 0x52] = 2700 & 0xFF;
  rom[atomimage::Image::kFwi + 0x53] = 2700 >> 8;
  rom.resize(kRomBarBytes, 0);
  return rom;
}

struct Rig {
  explicit Rig(uint16_t device) : board(chip(device), kWindow), rom(make_rom()), mapper(board, rom) {
    mapper.pci = &pci;
    FakePci::Function bridge;
    bridge.address = kBridge;
    bridge.config[0] = 0x00011022;
    bridge.config[0x0C] = 0x00010000;           // header type 1
    bridge.config[0x18] = 0x00010100;           // primary 0, secondary 1, subordinate 1
    bridge.caps[0x10] = 0x40;
    bridge.config[0x40 + 0x0C] = 0x00000002;    // Link Capabilities: 5 GT/s
    pci.functions.push_back(bridge);
    FakePci::Function gpu;
    gpu.address = kGpu;
    gpu.config[0] = 0x1002u | (uint32_t{device} << 16);
    gpu.config[0x04] = 0x00100000;              // status: capabilities list; command: nothing on
    gpu.config[0x10] = static_cast<uint32_t>(kVramBase) | 0xC;   // 64-bit, prefetchable
    gpu.config[0x14] = static_cast<uint32_t>(kVramBase >> 32);
    gpu.config[0x18] = static_cast<uint32_t>(kMmioBase) | 0x4;   // 64-bit
    gpu.config[0x1C] = 0;
    gpu.config[0x30] = static_cast<uint32_t>(kRomBase);
    gpu.bar_sizes[0x10] = kVramBarBytes;
    gpu.bar_sizes[0x18] = kMmioBarBytes;
    gpu.bar_sizes[0x30] = kRomBarBytes;
    gpu.caps[0x10] = 0x58;
    gpu.config[0x58 + 0x08] = 0x2810;           // Device Control: max read request 512 (code 2)
    pci.functions.push_back(gpu);
    context.services.allocator = &board.arena;
    context.services.time = &board.gpu.time;
    context.services.pci = &pci;
    context.services.firmware = &board.source_storage;
    context.services.registers = &mapper;
    context.services.register_spaces = &mapper;
    context.pci_device = {kGpu, 0x1002, device, 0x03, 0x00, 0x00};
  }
  FakePci::Function& gpu() { return *pci.find(kGpu); }
  uint32_t command() { return pci.read32(kGpu, 0x04) & 0xFFFF; }

  FakeAmdEvergreenBoard board;
  std::vector<uint8_t> rom;
  FakePci pci;
  FakeMapper mapper;
  driver::DriverBindContext context;
};

void patterns() {
  driver::DriverRegistry registry;
  register_amd_evergreen(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name(StringView("amd-evergreen"));
  CHECK(d != nullptr && d->priority == 1 && d->kind == driver::DriverKind::Gpu);
  // Every device of 1.2 matches; neighbours that are not Evergreen parts, and other vendors, do not.
  for (const uint16_t id : {0x6898, 0x68E1, 0x6738, 0x6718, 0x9640, 0x9802, 0x9900, 0x9903}) {
    CHECK(registry.match_pci({kGpu, 0x1002, id, 0x03, 0x00, 0x00}).description == d);
    CHECK(registry.match_pci({kGpu, 0x1002, id, 0x03, 0x80, 0x00}).description == d);
  }
  CHECK(!registry.match_pci({kGpu, 0x1002, 0x6798, 0x03, 0x00, 0x00}));   // Tahiti (Southern Islands)
  CHECK(!registry.match_pci({kGpu, 0x10DE, 0x6898, 0x03, 0x00, 0x00}));
  CHECK(!registry.match_pci({kGpu, 0x1002, 0x6898, 0x04, 0x00, 0x00}));   // not a display class
  CHECK(d->pci.size() == sizeof(tables::kDevices) / sizeof(tables::kDevices[0]));
}

void pci_function() {
  Rig rig(0x6898);
  AmdEvergreenPciFunction f(rig.pci, kGpu);
  PciBarInfo vram, regs;
  CHECK(f.find_bars(&vram, &regs));
  CHECK(vram.base == kVramBase && vram.bytes == kVramBarBytes && vram.wide);
  CHECK(regs.base == kMmioBase && regs.bytes == kMmioBarBytes && regs.wide);
  // The BARs hold their addresses again and decoding is back as it was.
  CHECK((rig.pci.read32(kGpu, 0x10) & ~0xFu) == static_cast<uint32_t>(kVramBase) && rig.command() == 0);
  // Status bits were never written with ones.
  for (const auto& [offset, value] : rig.gpu().writes) {
    if (offset == 0x04) CHECK((value & 0xFFFF0000u) == 0);
  }
  CHECK(f.enable_memory() && (rig.command() & 2) != 0);
  CHECK(f.set_bus_master(true) && (rig.command() & 4) != 0);
  CHECK(f.clear_bus_master() && (rig.command() & 4) == 0);
  uint32_t bytes = 0;
  CHECK(f.max_read_request(&bytes) && bytes == 512);
  CHECK(f.set_max_read_request(4096) && f.max_read_request(&bytes) && bytes == 4096);
  CHECK((rig.pci.read32(kGpu, 0x58 + 8) & 0x0FFF) == 0x0810);   // the other Device Control bits kept
  CHECK(!f.set_max_read_request(3000) && !f.set_max_read_request(8192) && !f.set_max_read_request(64));
  const PcieLinkFacts link = f.link_facts();
  CHECK(link.pcie && link.bridge_5gt && !link.bridge_8gt);
  rig.pci.find(kBridge)->config[0x40 + 0x0C] = 3;
  CHECK(f.link_facts().bridge_8gt);
  uint64_t base = 0, size = 0;
  CHECK(f.rom_bar(&base, &size) && base == kRomBase && size == kRomBarBytes);
  CHECK(f.config_reset() && rig.pci.read32(kGpu, 0x7C) == 0x39D5E86Bu);
  // A 32-bit BAR and unimplemented BARs.
  rig.gpu().config[0x20] = 0;
  CHECK(!f.read_bar(4, &vram));
  CHECK(!f.read_bar(6, &vram));
  // No PCIe capability: no max read request, not PCIe.
  rig.gpu().caps.clear();
  CHECK(!f.max_read_request(&bytes) && !f.link_facts().pcie);
  // A function that is gone.
  rig.pci.dead = true;
  CHECK(!f.find_bars(&vram, &regs) && !f.enable_memory() && !f.set_bus_master(true) && !f.config_reset() && !f.rom_bar(&base, &size));
}

void full_start(uint16_t device, bool posted) {
  Rig rig(device);
  if (!posted) rig.board.gpu.mmio.poke(0x5428, 0);
  UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
  CHECK(static_cast<bool>(instance));
  if (!instance) return;
  AmdEvergreenInstance& evergreen = static_cast<AmdEvergreenInstance&>(*instance);
  CHECK(instance->probe() == nullptr);
  CHECK(instance->start());
  CHECK(StringView(instance->status()).equals(StringView("running")));
  CHECK(instance->probe() != nullptr && instance->display() == nullptr);
  // The shader compiler and (where the graphics interface compiles) the 3D device over the running device; the same one each time.
  CHECK(instance->shader_backend() != nullptr && instance->shader_backend()->supports(hardware::gpu::ShaderBackendStage::Fragment));
#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* gd = instance->graphics_device();
  CHECK(gd != nullptr && gd == instance->graphics_device() && gd->info().accelerated);
#else
  CHECK(instance->graphics_device() == nullptr);
#endif
  CHECK(StringView(instance->name()).first(4).equals(StringView("AMD ")));
  CHECK(evergreen.platform()->bios_source() == hardware::amd_radeon::BiosSource::ExpansionRom);
  CHECK(evergreen.platform()->asic_init_calls() == (posted ? 0u : 1u));
  CHECK(rig.board.gpu.mmio.peek(0x5428) == FakeAmdEvergreenBoard::memsize_of(rig.board.gpu.chip) || !posted);
  CHECK((rig.pci.read32(kGpu, 0x30) & 1u) == 0 && rig.mapper.rom_enabled_when_mapped);   // the ROM decoder on only for the copy
  CHECK((rig.command() & 6) == 6);   // memory decoding and bus mastering
  CHECK(instance->probe()->vram_bytes() == FakeAmdEvergreenBoard::vram_bytes(rig.board.gpu.chip));
  AmdEvergreenDevice* dev = evergreen.device();
  CHECK(dev != nullptr && dev->running());
  if (dev) {
    CHECK(dev->layout().gart_table == rig.board.vram_start + rig.board.window_offset);
    const hardware::amd_radeon::AmdRadeonInfoFacts facts = dev->info_facts();
    CHECK(facts.reference_clock_10khz == 2700 && facts.max_sclk_10khz == 72500);
    CHECK(!dev->interrupts_attached());   // polling: no line in the bind context
  }
  CHECK(rig.board.cp.ibs() == 1 && rig.board.cp.bad_addresses() == 0);
  // The max read request fix of gpu_init (7.5) went through the PCIe capability.
  uint32_t mrr = 0;
  AmdEvergreenPciFunction f(rig.pci, kGpu);
  CHECK(f.max_read_request(&mrr) && mrr == 512);
  int32_t t = instance->probe()->temperature_millicelsius();
  CHECK(t != -1);
  CHECK(instance->suspend());
#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
  CHECK(instance->graphics_device() == nullptr);   // not while suspended; the device is kept
#endif
  CHECK(instance->resume());
  CHECK(rig.board.cp.ibs() == 2);
#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
  CHECK(instance->graphics_device() == gd);
#endif
  instance->stop();
  CHECK((rig.command() & 4) == 0);
  CHECK(instance->probe() == nullptr && instance->shader_backend() == nullptr && instance->graphics_device() == nullptr);
  CHECK(rig.board.arena.live_device_allocations() == 0);
}

void failures() {
  {
    // Services missing, a device the unit does not drive.
    Rig rig(0x6898);
    driver::DriverBindContext c = rig.context;
    c.services.firmware = nullptr;
    CHECK(!create_amd_evergreen(c));
    c = rig.context;
    c.pci_device.device_id = 0x6798;
    CHECK(!create_amd_evergreen(c));
    c = rig.context;
    c.pci_device.vendor_id = 0x10DE;
    CHECK(!create_amd_evergreen(c));
  }
  {
    // No register BAR.
    Rig rig(0x6898);
    rig.gpu().bar_sizes.erase(0x18);
    rig.gpu().config[0x18] = 0;
    rig.gpu().config[0x1C] = 0;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView("pci: BAR0 or BAR2 missing")));
    CHECK(rig.board.gpu.mmio.write_count() == 0 && rig.command() == 0);
  }
  {
    // Registers that cannot be mapped.
    Rig rig(0x6898);
    rig.mapper.lend_registers = false;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView("registers could not be mapped")));
  }
  {
    // No ROM: no ATOM BIOS, nothing written to the GPU but the BIOS search's own reads.
    Rig rig(0x6898);
    rig.gpu().bar_sizes.erase(0x30);
    rig.gpu().config[0x30] = 0;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView(start_step_name(StartStep::Bios))));
    CHECK((rig.command() & 4) == 0 && rig.board.arena.live_device_allocations() == 0);
  }
  {
    // A ROM that is not an ATOM BIOS.
    Rig rig(0x6898);
    memcpy(&rig.rom[atomimage::Image::kRom + 4], "ATI ", 4);
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView(start_step_name(StartStep::Bios))));
  }
  {
    // A ROM whose ASIC_Init fails (command table 0 missing) on a card that is not posted.
    Rig rig(0x6898);
    rig.board.gpu.mmio.poke(0x5428, 0);
    atomimage::Image image;
    std::vector<uint8_t> rom = image.build();
    rom[2] = static_cast<uint8_t>(rom.size() / 512);
    rom[0x18] = 0xC0;
    rom[0x19] = 0x01;
    memcpy(&rom[0x1C0], "PCIR", 4);
    rom.resize(kRomBarBytes, 0);
    rig.rom = rom;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView(start_step_name(StartStep::Post))));
    CHECK((rig.command() & 4) == 0 && rig.board.arena.live_device_allocations() == 0);
  }
  {
    // CPU-visible VRAM smaller than two windows.
    Rig rig(0x6898);
    rig.gpu().bar_sizes[0x10] = 16u << 20;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView("CPU-visible VRAM too small")));
  }
  {
    // A device failure is reported with the step and undone; a second start works.
    Rig rig(0x6898);
    rig.board.cp.stalled = true;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    CHECK(!instance->start() && StringView(instance->status()).equals(StringView(start_step_name(StartStep::RingTests))));
    CHECK((rig.command() & 4) == 0 && rig.board.arena.live_device_allocations() == 0);
    rig.board.cp.stalled = false;
    CHECK(instance->start());
    instance->stop();
  }
}

// Records the DMA ownership calls (3.10 of the driver contract).
struct FakeOwnership final : hardware::IDmaOwnership {
  std::vector<std::pair<char, hardware::PciAddress>> calls;
  void claim(hardware::PciAddress f) override { calls.push_back({'c', f}); }
  void release(hardware::PciAddress f) override { calls.push_back({'r', f}); }
};

bool same(hardware::PciAddress a, hardware::PciAddress b) { return a.bus == b.bus && a.device == b.device && a.function == b.function; }

void message_interrupt() {
  constexpr uint16_t kMsiCap = 0x50;
  {
    // A function with a 64-bit MSI capability and a platform with message lines: the MSI is programmed (address 0xFEE00000 | APIC id
    // << 12, data the vector), the line attached as an edge, IH_CNTL.RPTR_REARM set; stop takes it all back.
    Rig rig(0x6898);
    rig.gpu().caps[0x05] = kMsiCap;
    rig.gpu().config[kMsiCap] = (0x0080u << 16) | 0x05;   // message control: 64-bit, one vector asked for
    drivertest::FakeInterruptLines lines;
    rig.context.services.interrupts = &lines;
    FakeOwnership ownership;
    hardware::g_dma_ownership = &ownership;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    AmdEvergreenInstance& evergreen = static_cast<AmdEvergreenInstance&>(*instance);
    evergreen.set_message_destination(3);
    CHECK(instance->start());
    CHECK(evergreen.msi_enabled() && evergreen.device()->interrupts_attached());
    CHECK(lines.attached(1000) == 1 && lines.message_lines_left == 7);
    CHECK(rig.pci.read32(kGpu, kMsiCap + 4) == 0xFEE03000u && rig.pci.read32(kGpu, kMsiCap + 8) == 0);
    CHECK(rig.pci.read32(kGpu, kMsiCap + 12) == 0x40);
    CHECK((rig.pci.read32(kGpu, kMsiCap) >> 16 & 1u) == 1 && (rig.command() & (1u << 10)) != 0);   // MSI on, INTx off
    CHECK((rig.board.gpu.mmio.peek(0x3E18) & (1u << 4)) != 0);                                  // RPTR_REARM
    // The routine answers for this device only: an empty IH ring is not its interrupt.
    CHECK(!lines.raise(1000) && lines.unhandled(1000) == 1);
    CHECK(ownership.calls.size() == 1 && ownership.calls[0].first == 'c' && same(ownership.calls[0].second, kGpu));
    CHECK(instance->suspend() && instance->resume() && lines.attached(1000) == 1);
    instance->stop();
    CHECK(lines.attached(1000) == 0 && !evergreen.msi_enabled());
    CHECK((rig.pci.read32(kGpu, kMsiCap) >> 16 & 1u) == 0 && (rig.command() & (1u << 10)) == 0);
    CHECK(ownership.calls.size() == 2 && ownership.calls[1].first == 'r' && same(ownership.calls[1].second, kGpu));
    // A second start reuses the message line it was given.
    CHECK(instance->start() && lines.attached(1000) == 1 && lines.message_lines_left == 7);
    instance->stop();
    hardware::g_dma_ownership = nullptr;
  }
  {
    // No MSI capability, no message lines, or no APIC id for the destination: the device polls, nothing is attached.
    for (int variant = 0; variant < 3; ++variant) {
      Rig rig(0x6738);
      if (variant != 0) {
        rig.gpu().caps[0x05] = kMsiCap;
        rig.gpu().config[kMsiCap] = (0x0080u << 16) | 0x05;
      }
      drivertest::FakeInterruptLines lines;
      if (variant == 1) lines.message_lines_left = 0;
      rig.context.services.interrupts = &lines;
      UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
      AmdEvergreenInstance& evergreen = static_cast<AmdEvergreenInstance&>(*instance);
      if (variant != 2) evergreen.set_message_destination(0);   // variant 2: the host's core_hardware_id (none)
      CHECK(instance->start());
      CHECK(!evergreen.msi_enabled() && !evergreen.device()->interrupts_attached() && lines.total_attached() == 0);
      CHECK((rig.board.gpu.mmio.peek(0x3E18) & (1u << 4)) == 0 && (rig.command() & (1u << 10)) == 0);
      instance->stop();
    }
  }
  {
    // A start that fails after the MSI was programmed leaves it off and the line detached.
    Rig rig(0x6898);
    rig.gpu().caps[0x05] = kMsiCap;
    rig.gpu().config[kMsiCap] = (0x0080u << 16) | 0x05;
    drivertest::FakeInterruptLines lines;
    rig.context.services.interrupts = &lines;
    rig.board.cp.stalled = true;
    UniquePointer<driver::IDriverInstance> instance = create_amd_evergreen(rig.context);
    AmdEvergreenInstance& evergreen = static_cast<AmdEvergreenInstance&>(*instance);
    evergreen.set_message_destination(1);
    CHECK(!instance->start());
    CHECK(lines.total_attached() == 0 && (rig.pci.read32(kGpu, kMsiCap) >> 16 & 1u) == 0 && (rig.command() & 4) == 0);
    CHECK(rig.board.arena.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  message_interrupt();
  patterns();
  pci_function();
  full_start(0x6898, true);    // Cypress
  full_start(0x6898, false);   // Cypress, not posted
  full_start(0x6718, true);    // Cayman
  full_start(0x6738, true);    // Barts
  failures();
  if (g_failed != 0) {
    printf("AmdEvergreenRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenRegistrationTest: all passed\n");
  return 0;
}
