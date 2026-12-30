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

// Board-model test of the Navi 1x device (Navi1x.md 7.1, 7.2, 9.1 to 9.3, section 8) through the registry: the PCI matches of 1.1,
// the factory refusing other vendors and devices and missing services, the PCI BAR sizing protocol (memory decode off meanwhile, every
// value restored), a Cyan Skillfish without a discovery table started to "interrupt handler up" (BAR 5, BAR 2 and BAR 0 mapped, the
// firmware read, NBIO, the GART table and both hubs programmed with the memory layer's addresses, the doorbell aperture at BAR 2), the
// status of every failure on the way (no BAR, a dead chip, an unposted chip, missing and broken firmware, a discovery table that is not
// there, a PSP already running, a hub that never acknowledges), suspend/resume, and stop giving every allocation back. On the Navi 10
// board the graphics core of 7.1 step 8 follows the PSP load: one PM4 command-processor model (tests/FakeAmdNavi1xCp.hpp) per ring on the
// doorbell BAR, the RLC autoload completing behind the PSP model, and the rings, ring tests and interrupts checked through the device; its
// failures (the autoload never completing, a dead compute engine) and every allocation failing in turn end in a clean teardown.
#include <stdio.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <algorithm>
#include <vector>
#include <memory>
#include "DmaArena.hpp"
#include "FakeAmdCoreDiscovery.hpp"
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeAmdNavi1xFirmwareFiles.hpp"
#include "FakeAmdNavi1xPsp.hpp"
#include "FakeAmdNavi1xSdma.hpp"
#include "FakeAmdNavi1xSmu11.hpp"
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPciFunction.hpp"
#include "Hardware/RegisterMapper.hpp"

using namespace hardware;
using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;
using navi1xtest::FakeAmdNavi1xPsp;
using navi1xtest::FakeAmdNavi1xSdma;
using amdcoretest::DiscoveryBuilder;
namespace ac = hardware::amd_core;
namespace fw = hardware::amd_fw;
using drivertest::DmaArena;
using hardware::driver::MemoryFirmwareSource;
namespace g = reg::gc;
namespace m = reg::mmhub;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kRegsPhys = 0xFC000000ull, kDoorbellPhys = 0xE0000000ull, kVramPhys = 0xC0000000ull;
constexpr uint64_t kVramBarBytes = 32ull << 20;

using Bytes = std::vector<uint8_t>;
using RegisterModelWrite = drivertest::RegisterModel::Write;

// PCI config space of one function: the command register, the revision, BARs 0 (64-bit prefetchable VRAM), 2 (64-bit doorbells) and 5
// (32-bit registers), each answering the sizing protocol. Records whether a BAR was written all-ones while memory decode was on.
class FakePci final : public IPciBus {
 public:
  mutable uint32_t command = 0x0006;
  mutable uint32_t bars[6] = {};
  uint64_t sizes[6] = {};
  mutable bool sized_while_decoding = false;
  uint8_t revision = 0xC1;
  bool no_register_bar = false;
  // An optional PCI Express capability at 0x60: device capabilities (FLR bit 28), device control/status, link control and the "2" pair.
  uint16_t pcie_cap = 0;
  uint32_t device_capabilities = 0;
  mutable uint32_t pcie_regs[0x40] = {};   // dword i: capability offset 4 * i
  mutable int flrs = 0;
  mutable uint32_t pending_reads = 0;       // device status "transactions pending" reads before it clears
  std::function<void()> on_flr;

  FakePci() {
    bars[0] = static_cast<uint32_t>(kVramPhys) | 0xC;   // 64-bit, prefetchable
    bars[1] = 0;
    bars[2] = static_cast<uint32_t>(kDoorbellPhys) | 0xC;
    bars[3] = 0;
    bars[5] = static_cast<uint32_t>(kRegsPhys);
    sizes[0] = kVramBarBytes;
    sizes[2] = 2ull << 20;
    sizes[5] = 512ull << 10;
  }
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  mutable bool dead = false;   // the function answers nothing (every read all-ones)
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (dead) return 0xFFFFFFFFu;
    if (pcie_cap != 0 && offset >= pcie_cap && offset < pcie_cap + 0x40) {
      const uint32_t i = (offset - pcie_cap) / 4;
      if (i == 1) return device_capabilities;
      if (i == 2 && pending_reads > 0) {
        --pending_reads;
        return pcie_regs[2] | (1u << 21);
      }
      return pcie_regs[i];
    }
    if (offset == 0x00) return 0x731F1002u;
    if (offset == 0x04) return command | 0x00100000u;   // status: capabilities list
    if (offset == 0x08) return 0x03000000u | revision;
    if (offset >= 0x10 && offset < 0x28) return bars[(offset - 0x10) / 4];
    return 0;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (pcie_cap != 0 && offset >= pcie_cap && offset < pcie_cap + 0x40) {
      const uint32_t i = (offset - pcie_cap) / 4;
      if (i == 2 && (value & (1u << 15)) != 0) {
        ++flrs;
        if (on_flr) on_flr();
        value &= ~(1u << 15);
      }
      if (i != 1) pcie_regs[i] = value & 0xFFFFu;
      return;
    }
    config_writes.push_back({offset, value});
    if (offset == 0x04) {
      command = value & 0xFFFF;
      return;
    }
    if (offset < 0x10 || offset >= 0x28) return;
    const uint32_t i = (offset - 0x10) / 4;
    if (value == 0xFFFFFFFFu && (command & 2) != 0) sized_while_decoding = true;
    // The BAR keeps its type bits; the address bits below the size read 0. The upper half of a 64-bit BAR (index 1, 3) masks with
    // the size of the lower one.
    const bool upper = i == 1 || i == 3;
    const uint64_t size = upper ? sizes[i - 1] : sizes[i];
    const uint64_t mask = ~(size - 1);
    if (upper) {
      bars[i] = value & static_cast<uint32_t>(mask >> 32);
    } else {
      bars[i] = (value & static_cast<uint32_t>(mask) & ~0xFu) | (bars[i] & 0xFu);
    }
  }
  uint64_t memory_bar(PciAddress, uint8_t index) const override {
    if (index == 5 && no_register_bar) return 0;
    if (index == 0) return kVramPhys;
    if (index == 2) return kDoorbellPhys;
    if (index == 5) return kRegsPhys;
    return 0;
  }
  uint16_t find_capability(PciAddress, uint8_t id) const override { return id == 0x10 ? pcie_cap : 0; }
  mutable std::vector<std::pair<uint16_t, uint32_t>> config_writes;
};

class Windows final : public driver::IRegisterSpaceSource {
 public:
  Windows(driver::IRegisterSpace& registers, driver::IRegisterSpace& doorbells) : registers_(registers), doorbells_(doorbells) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
    if (physical == kRegsPhys) return &registers_;
    if (physical == kDoorbellPhys) return &doorbells_;
    return nullptr;
  }

 private:
  driver::IRegisterSpace& registers_;
  driver::IRegisterSpace& doorbells_;
};

// The frame-buffer BAR: a host buffer handed out as the "mapping".
class Mapper final : public IRegisterMapper {
 public:
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVramBarBytes, 0xEE);
  bool combined = false;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical != kVramPhys || length > vram.size()) return false;
    *region = MmioRegion(reinterpret_cast<uintptr_t>(vram.data()), length);
    return true;
  }
  bool combine_writes(uint64_t physical, uint64_t) override {
    combined = physical == kVramPhys;
    return combined;
  }
};

Bytes make_file(uint16_t major, uint16_t minor, uint32_t version, const std::vector<uint32_t>& ext, size_t payload_bytes, uint8_t fill) {
  Bytes b(256 + payload_bytes, fill);
  for (size_t i = 0; i < 256; ++i) b[i] = 0;
  auto put32 = [&b](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
  put32(0, static_cast<uint32_t>(b.size()));
  put32(4, static_cast<uint32_t>(32 + 4 * ext.size()));
  put32(8, uint32_t{major} | uint32_t{minor} << 16);
  put32(16, version);
  put32(20, static_cast<uint32_t>(payload_bytes));
  put32(24, 256);
  for (size_t i = 0; i < ext.size(); ++i) put32(32 + 4 * i, ext[i]);
  return b;
}

struct Board {
  FakeAmdNavi1xDevice d;
  drivertest::RegisterModel doorbells{"doorbells", 0x2000};
  FakePci pci;
  Mapper mapper;
  Windows windows{d.bar, doorbells};
  DmaArena arena{64ull << 20};
  std::vector<std::string> names;
  std::vector<Bytes> files;
  std::vector<MemoryFirmwareSource::Image> images;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  bool acknowledge = true;

  AmdNavi1xDevice* device = nullptr;
  std::unique_ptr<FakeAmdNavi1xSdma> sdma[2];
  std::unique_ptr<navi1xtest::FakeAmdNavi1xSmu11> smu;   // the MP1 firmware (15.6; Cyan Skillfish's version query)

  explicit Board(uint16_t device = 0x13F9) : device_id(device) {
    d.enable_smn();
    const ChipInfo* chip = chip_for_device(device);
    const bool cyan = chip == nullptr || chip->apu;
    smu = std::make_unique<navi1xtest::FakeAmdNavi1xSmu11>(d, true, cyan ? hardware::amd_fw::swsmu::Backend::CyanSkillfish
                                                                         : hardware::amd_fw::swsmu::Backend::Navi10);
    smu->if_version = cyan ? 8 : 0x37;
    // Both SDMA engines (10.8) behind their doorbells (4.1: 0x100 and 0x10A), halted out of reset.
    for (uint32_t i = 0; i < 2; ++i) {
      sdma[i] = std::make_unique<FakeAmdNavi1xSdma>(i, d.bar, [this](uint64_t address) -> uint32_t* { return host_word(address); });
      uint32_t number = 0;
      (void)doorbell::sdma_engine(i, &number);
      const uint32_t slot = doorbell::slot(number);
      FakeAmdNavi1xSdma* engine = sdma[i].get();
      doorbells.define(doorbell::byte_offset(number)).width(8).on_write([engine, slot](uint64_t v) { engine->doorbell(slot, v); });
      d.bar.poke(g::kSdma0F32Cntl + 0x1800 * i, 1);
    }
    d.bar.define(reg::nbio::kRccDev0Epf0RccConfigMemsize).reset_value(64);   // 64 MiB of VRAM
    d.bar.define(g::kGcmcVmFbLocationBase).reset_value(0x00008000u);          // VRAM at MC 0x80_0000_0000
    d.bar.define(g::kGcmcVmFbOffset).reset_value(0);
    for (Hub hub : {Hub::kGfx, Hub::kMm}) {
      const HubRegisters& r = hub_registers(hub);
      for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
        const uint32_t ack = r.eng0_ack + 4 * e;
        d.bar.define(r.eng0_req + 4 * e).on_write([this, ack](uint64_t v) {
          if (acknowledge) d.bar.poke(ack, v & 0xFFFF);
        });
      }
    }
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) d.bar.define(m::kMmvmInvalidateEng0Sem + 4 * e).on_read([](uint64_t) -> uint64_t { return 1; });
    const std::string p = "amdgpu/cyan_skillfish2_";
    auto cp = [](uint32_t version, uint8_t fill) { return make_file(1, 0, version, {40, 0x300, 0x40}, 0x1000, fill); };
    add(p + "pfp.bin", cp(0x80, 1));
    add(p + "me.bin", cp(0x81, 2));
    add(p + "ce.bin", cp(0x82, 3));
    add(p + "mec.bin", cp(0x83, 4));
    std::vector<uint32_t> rlc(18, 0);
    add(p + "rlc.bin", make_file(2, 0, 0x90, rlc, 0x1000, 5));
    add(p + "sdma.bin", make_file(1, 0, 0x91, {0, 0, 0, 0}, 0x800, 6));
    add(p + "sdma1.bin", make_file(1, 0, 0x92, {0, 0, 0, 0}, 0x800, 7));
  }
  void add(const std::string& name, Bytes bytes) {
    names.push_back(name);
    files.push_back(std::move(bytes));
  }
  void remove(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i] == name) {
        names.erase(names.begin() + i);
        files.erase(files.begin() + i);
        return;
      }
    }
  }
  // A GPU (MC) address as the PSP reaches it: VRAM through the frame-buffer BAR's host buffer, GTT through the GART entry's bus address
  // (DmaArena hands out bus addresses that are the host addresses).
  ByteView resolve(uint64_t gpu, uint64_t bytes) {
    AmdNavi1xMemory* memory = device != nullptr ? device->memory() : nullptr;
    if (memory == nullptr || !memory->ready()) return ByteView();
    const amd_core::McLayout& w = memory->windows();
    const uint64_t vram_top = w.vram_start + mapper.vram.size();
    if (gpu >= w.vram_start && gpu < vram_top && bytes <= vram_top - gpu) return ByteView(mapper.vram.data() + (gpu - w.vram_start), bytes);
    if (gpu >= w.gart_start && gpu < w.gart_end && memory->gart() != nullptr) {
      const uint64_t pte = memory->gart()->entry((gpu - w.gart_start) >> 12);
      if ((pte & 1) == 0) return ByteView();
      const uint64_t host = (pte & 0x0000FFFFFFFFF000ull) + (gpu & 0xFFF);
      if (!arena.device_range_ok(host, bytes)) return ByteView();
      return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(host)), bytes);
    }
    return ByteView();
  }
  // A GPU address as one host dword (the CP model's reads and writes), through resolve(). Safe: resolve() returns host bytes of the BAR
  // buffer or of an arena allocation, and the address is checked for dword alignment.
  uint32_t* host_word(uint64_t address) {
    if ((address & 3) != 0) return nullptr;
    ByteView bytes = resolve(address, 4);
    return bytes.size() == 4 ? reinterpret_cast<uint32_t*>(bytes.data()) : nullptr;
  }
  driver::DriverBindContext context() {
    images.clear();
    for (size_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(files[i].data(), files[i].size())});
    }
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
    driver::DriverBindContext c;
    c.services.allocator = &arena;
    c.services.time = &d.time;
    c.services.pci = &pci;
    c.services.register_spaces = &windows;
    c.services.registers = &mapper;
    c.services.firmware = &source;
    c.pci_device.address = PciAddress{3, 0, 0};
    c.pci_device.vendor_id = 0x1002;
    c.pci_device.device_id = device_id;
    c.pci_device.class_code = 0x03;
    c.pci_device.subclass = 0x00;
    return c;
  }
  uint16_t device_id;
};

// The write-back slots one ring takes (AmdCoreRing::init: read pointer, write-pointer shadow, fence, trailing fence, conditional execute).
uint32_t sdma_slots() { return 5; }

bool status_is(const AmdNavi1xDevice& device, const char* text) { return strcmp(device.status(), text) == 0; }
bool status_starts(const AmdNavi1xDevice& device, const char* text) { return strncmp(device.status(), text, strlen(text)) == 0; }

// --- A Navi 10 board on the PSP path: the discovery table at the top of its 64 MiB of VRAM (read through MM_INDEX / MM_DATA, beyond the
// 32 MiB the frame-buffer BAR shows), the linux-firmware set of tests/FakeAmdNavi1xFirmwareFiles.hpp, and the PSP model of
// tests/FakeAmdNavi1xPsp.hpp finding its ring and buffers through the device's own memory layer.

// The first `count` bases of a generated table (all of them when it has fewer).
template <size_t N>
std::vector<uint64_t> bases_of(const uint32_t (&list)[N], size_t count) { return std::vector<uint64_t>(list, list + (count < N ? count : N)); }
DiscoveryBuilder::Ip ip_entry(uint16_t hw_id, uint8_t major, uint8_t minor, uint8_t revision, std::vector<uint64_t> b) {
  DiscoveryBuilder::Ip ip;
  ip.hw_id = hw_id;
  ip.major = major, ip.minor = minor, ip.revision = revision;
  ip.bases = std::move(b);
  return ip;
}
// Navi 10's versions of 1.3 and the bases of 5.1.
std::vector<uint8_t> navi10_discovery() {
  namespace r = reg;
  DiscoveryBuilder b;
  b.ip_header_version = 3;
  DiscoveryBuilder::Die die;
  die.ips.push_back(ip_entry(ac::hwid::kGc, 10, 1, 10, bases_of(r::gc::kSegmentBases, 5)));
  die.ips.push_back(ip_entry(ac::hwid::kSdma0, 5, 0, 0, bases_of(r::gc::kSegmentBases, 2)));
  die.ips.push_back(ip_entry(ac::hwid::kSdma1, 5, 0, 0, bases_of(r::gc::kSegmentBases, 2)));
  die.ips.push_back(ip_entry(ac::hwid::kMmhub, 2, 0, 0, bases_of(r::mmhub::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kAthub, 2, 0, 0, bases_of(r::athub::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kOsssys, 5, 0, 0, bases_of(r::osssys::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kHdp, 5, 0, 0, bases_of(r::hdp::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kNbif, 2, 3, 0, bases_of(r::nbio::kSegmentBases, 4)));
  die.ips.push_back(ip_entry(ac::hwid::kMp0, 11, 0, 0, bases_of(r::mp::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kMp1, 11, 0, 0, bases_of(r::mp::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kThm, 11, 0, 0, bases_of(r::thm::kSegmentBases, 1)));
  die.ips.push_back(ip_entry(ac::hwid::kSmuio, 11, 0, 0, bases_of(r::smuio::kSegmentBases, 2)));
  die.ips.push_back(ip_entry(ac::hwid::kUvd, 2, 0, 0, {0x7800, 0x7E00}));
  die.ips.push_back(ip_entry(ac::hwid::kDmu, 2, 0, 0, {0x12, 0xC0, 0x34C0, 0x9000}));
  b.dies.push_back(die);
  return b.build();
}

struct Navi10Board : Board {
  static constexpr uint32_t kVramMib = 64;
  std::vector<uint8_t> discovery = navi10_discovery();
  uint32_t mm_index = 0, mm_index_hi = 0;
  std::unique_ptr<FakeAmdNavi1xPsp> psp;

  Navi10Board() : Board(0x731F) {
    names.clear();
    files.clear();
    navi1x_fw_test::Files set = navi1x_fw_test::discrete_files("navi10", "");
    for (size_t i = 0; i < set.names.size(); ++i) add(set.names[i], set.bytes[i]);
    d.bar.define(ac::fixed_reg::kMmIndex * 4).on_write([this](uint64_t v) { mm_index = static_cast<uint32_t>(v); });
    d.bar.define(ac::fixed_reg::kMmIndexHi * 4).on_write([this](uint64_t v) { mm_index_hi = static_cast<uint32_t>(v); });
    d.bar.define(ac::fixed_reg::kMmData * 4).on_read([this](uint64_t) -> uint64_t { return vram_word(); });
    psp = std::make_unique<FakeAmdNavi1xPsp>(d, kVramMib, [this](uint64_t gpu, uint64_t bytes) { return resolve(gpu, bytes); });
    // The graphics core: a Navi 10 address configuration (4 pipes, 2 SEs, 8 backends each), the CP caches acknowledging an invalidate at
    // once, a dequeue request taking the selected queue off the hardware, and one CP model per ring behind its doorbell.
    d.bar.poke(g::kGbAddrConfig, 4u | 3u << 6 | 1u << 19 | 3u << 26);
    for (const uint32_t op : {g::kCpPfpIcOpCntl, g::kCpCeIcOpCntl, g::kCpMeIcOpCntl, g::kCpCpcIcOpCntl}) {
      d.bar.define(op).on_write([this, op](uint64_t v) {
        d.bar.poke(op, (v & 1) != 0 ? (v | g::kCpPfpIcOpCntl_InvalidateCacheComplete.mask()) : v);
      });
    }
    d.bar.define(g::kCpHqdDequeueRequest).on_write([this](uint64_t v) {
      if (v == 1) d.bar.poke(g::kCpHqdActive, 0);
    });
    define_doorbell(doorbell::kKiq, kKiqRingIndex);
    define_doorbell(doorbell::kGfxRingFirst, kGfxRingIndex);
    for (uint32_t i = 0; i < kKernelComputeRings; ++i) define_doorbell(doorbell::kComputeRingFirst + i, i);
  }
  ac::AmdCoreRing* ring(uint32_t index) {
    AmdNavi1xGfx* gfx = device != nullptr ? device->gfx() : nullptr;
    if (gfx == nullptr) return nullptr;
    if (index == kKiqRingIndex) return gfx->kiq_ring();
    if (index == kGfxRingIndex) return gfx->gfx_ring();
    return gfx->compute_ring(index);
  }
  // The CP model of a ring is made at the ring's first doorbell, and made again when a later start() built a new ring in new memory (a
  // test clears `cps` where the new ring may reuse the old one's memory).
  void define_doorbell(uint32_t number, uint32_t index) {
    doorbells.define(doorbell::byte_offset(number)).width(8).on_write([this, index](uint64_t value) {
      ac::AmdCoreRing* r = ring(index);
      ac::AmdCoreWriteback* wb = device != nullptr ? device->writeback() : nullptr;
      if (r == nullptr || wb == nullptr) {
        ++orphan_doorbells;
        return;
      }
      CpModel& model = cps[index];
      if (!model.cp || model.words != r->words().data()) {
        model.words = r->words().data();
        model.cp = std::make_unique<FakeAmdNavi1xCp>(r->words().data(), r->size_words(), d.bar,
                                                     [this](uint64_t address) -> uint32_t* { return host_word(address); });
        model.cp->set_read_pointer_slot(host_word(wb->gpu_address(r->rptr_slot())));
        model.cp->hang = hung.count(index) != 0;
        ++cp_models;
      }
      model.cp->doorbell(value);
    });
  }
  FakeAmdNavi1xCp* cp(uint32_t index) { return cps.count(index) != 0 ? cps[index].cp.get() : nullptr; }

  struct CpModel {
    const uint32_t* words = nullptr;
    std::unique_ptr<FakeAmdNavi1xCp> cp;
  };
  std::map<uint32_t, CpModel> cps;
  std::map<uint32_t, bool> hung;
  uint32_t orphan_doorbells = 0, cp_models = 0;
  uint32_t vram_word() const {
    if ((mm_index & ac::kMmIndexVram) == 0) return 0;
    const uint64_t offset = uint64_t{mm_index & 0x7FFFFFFFu} | (uint64_t{mm_index_hi} << 31);
    const uint64_t table = (uint64_t{kVramMib} << 20) - ac::kDiscoveryTailBytes;
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint64_t at = offset + i;
      uint8_t byte = 0;
      if (at < mapper.vram.size()) byte = mapper.vram[at];
      else if (at >= table && at - table < discovery.size()) byte = discovery[at - table];
      word |= uint32_t{byte} << (8 * i);
    }
    return word;
  }
};

constexpr uint32_t kLoadAsd = static_cast<uint32_t>(fw::PspCommand::LoadAsd), kLoadIpFw = static_cast<uint32_t>(fw::PspCommand::LoadIpFw);
constexpr uint32_t kSetupTmr = static_cast<uint32_t>(fw::PspCommand::SetupTmr), kLoadToc = static_cast<uint32_t>(fw::PspCommand::LoadToc);
constexpr uint32_t kAutoload = static_cast<uint32_t>(fw::PspCommand::AutoloadRlc);
constexpr uint32_t kLoadSosdrv = static_cast<uint32_t>(fw::PspBootloaderCommand::LoadSosdrv);

bool contains(const std::vector<uint32_t>& v, uint32_t x) {
  for (uint32_t e : v) if (e == x) return true;
  return false;
}

void test_navi10_psp_load() {
  Navi10Board b;
  AmdNavi1xDevice device(b.context());
  b.device = &device;
  bool ih_before_psp = false;
  b.psp->on_stage = [&](uint32_t) {
    if (b.psp->stages.size() == 1) ih_before_psp = device.interrupts() != nullptr && device.interrupts()->running();
  };
  CHECK(device.start());
  printf("  navi10 status: %s\n", device.status());
  CHECK(status_is(device, kStatusGraphicsRunning));
  CHECK(strcmp(device.name(), "AMD Navi 10 (RDNA)") == 0 || strncmp(device.name(), "AMD ", 4) == 0);
  CHECK(device.layout().source == LayoutSource::kDiscoveryTable);
  CHECK(device.firmware() != nullptr && device.firmware()->path() == LoadPath::kPsp);
  CHECK(device.facts().firmware_loaded_by_psp && !device.facts().reset_on_start && device.psp_firmware() != nullptr);
  // 7.1 step 4: the IH first (bare metal), then the PSP: the sOS stages, the TMR, every image, the RLC autoload, the ASD.
  CHECK(ih_before_psp);
  // DriverArchitecture.md 4.2: display() is offered only when the screen lit a display (this board model has no display engine running).
  CHECK((device.display() != nullptr) == device.facts().screen_lit && (device.facts().display_running || !device.facts().screen_lit));
  CHECK(contains(b.psp->stages, kLoadSosdrv) && b.psp->sos_running() && b.psp->ring_alive && b.psp->ring_creates == 1);
  CHECK(b.psp->count(kLoadToc) == 1 && b.psp->count(kSetupTmr) == 1 && b.psp->count(kAutoload) == 1 && b.psp->count(kLoadAsd) == 1);
  CHECK(b.psp->count(kLoadIpFw) >= 12);
  printf("  navi10 LOAD_IP_FW: %zu, commands: %zu\n", b.psp->count(kLoadIpFw), b.psp->commands.size());
  // The ring and the command buffers sit in the device's memory: the PSP model reached each through the GART or the BAR.
  CHECK(!b.psp->commands.empty() && b.psp->ring_bytes >= 0x1000);

  // 7.1 step 8 after the PSP: the graphics core with the KIQ (ME 1 pipe 3 queue 2 for eight compute rings), the legacy graphics ring and
  // eight compute rings, each tested through its CP model; the constants of a full Navi 10 (7.5 worked value).
  AmdNavi1xGfx* gfx = device.gfx();
  CHECK(gfx != nullptr && gfx->running() && device.facts().graphics_running && device.facts().graphics.ok());
  CHECK(gfx != nullptr && gfx->compute_ring_count() == 8 && gfx->kiq_queue_index() == 2);
  CHECK(gfx != nullptr && gfx->config().tile_steering == 0x00122000u && gfx->config().active_rbs == 16);
  CHECK(b.orphan_doorbells == 0 && b.cp_models == 10 && b.d.bar.violations().empty() && b.doorbells.violations().empty());
  for (uint32_t index : {kKiqRingIndex, kGfxRingIndex, 0u, 7u}) CHECK(b.cp(index) != nullptr && b.cp(index)->bad_packets == 0);
  // The clear-state buffer lies in VRAM behind the frame-buffer BAR; the KIQ took SET_RESOURCES and one MAP_QUEUES per compute ring.
  CHECK(gfx != nullptr && b.resolve(gfx->clear_state_address(), gfx->clear_state_bytes()).size() == gfx->clear_state_bytes());
  CHECK(b.d.bar.peek(g::kRlcCsibAddrLo) == static_cast<uint32_t>(gfx->clear_state_address()));
  CHECK(b.cp(kKiqRingIndex) != nullptr && b.cp(kKiqRingIndex)->of(0xA0).size() == 1 && b.cp(kKiqRingIndex)->of(0xA2).size() == 8);
  CHECK(b.cp(kGfxRingIndex) != nullptr && b.cp(kGfxRingIndex)->of(0x12).size() == 1);   // CLEAR_STATE on the graphics ring
  // 7.1 step 9: SDMA (PSP-loaded: no direct microcode), both rings tested, the GART flush on SDMA 0; the flushes of 9.5 through the KIQ.
  CHECK(device.sdma() != nullptr && device.sdma()->running() && device.facts().sdma_running && device.sdma()->gart_flush_installed());
  CHECK(b.d.bar.writes_to(g::kSdma0UcodeData).empty() && !b.sdma[0]->packets.empty() && !b.sdma[1]->packets.empty());
  {
    const size_t srbm = b.sdma[0]->of(FakeAmdNavi1xSdma::kSrbmWrite).size();
    const size_t kiq = b.cp(kKiqRingIndex)->packets.size();
    amd_fw::GpuBuffer extra;
    CHECK(device.memory()->allocate(8192, 4096, amd_fw::Placement::Gtt, &extra));
    CHECK(b.sdma[0]->of(FakeAmdNavi1xSdma::kSrbmWrite).size() == srbm + 3);   // GFXHUB VMID 0 on SDMA 0
    CHECK(b.cp(kKiqRingIndex)->packets.size() > kiq);                          // MMHUB VMID 0 through the KIQ
    device.memory()->release(extra);
  }

  // DriverArchitecture.md 4.3: the 3D device on the graphics ring; a pass with a clear runs as one IB on the ring and its fence arrives.
  CHECK(device.facts().graphics_device_ready && device.graphics_device() != nullptr);
  if (graphics::IGraphicsDevice* gd = device.graphics_device()) {
    graphics::ImageDesc desc;
    desc.extent = {16, 16};
    graphics::IImage* image = gd->create_image(desc);
    graphics::ICommandBuffer* commands = gd->create_command_buffer();
    CHECK(image != nullptr && commands != nullptr);
    const size_t ibs = b.cp(kGfxRingIndex)->of(0x3F).size();
    graphics::RenderPassBegin pass;
    pass.color = image;
    commands->begin();
    commands->begin_render_pass(pass);
    commands->end_render_pass();
    CHECK(commands->end() && gd->submit(commands));
    CHECK(b.cp(kGfxRingIndex)->of(0x3F).size() == ibs + 1 && b.cp(kGfxRingIndex)->bad_packets == 0);
    gd->destroy_command_buffer(commands);
    gd->destroy_image(image);
  }

  // Suspend: the PSP's ring stops before the hubs; resume finds the sOS alive and resets the chip (15.1) before loading again.
  CHECK(device.suspend() && status_is(device, "suspended") && !b.psp->ring_alive && b.psp->ring_destroys == 1);
  CHECK(device.graphics_device() == nullptr && !device.facts().graphics_device_ready);
  CHECK(device.gfx() == nullptr && !device.facts().graphics_running);
  CHECK(!device.gmc()->enabled());
  CHECK(device.display() == nullptr && !device.facts().screen_lit);
  b.cps.clear();   // the CPs lost their state with the power; the new rings may sit in the memory of the old ones
  CHECK(device.resume());
  CHECK(status_is(device, kStatusGraphicsRunning));
  CHECK(b.psp->mode1_resets == 1 && device.facts().reset_on_start && device.facts().reset_method == ResetMethod::kMode1);
  CHECK(b.psp->ring_alive && b.psp->ring_creates >= 2);
  CHECK(device.gfx() != nullptr && device.gfx()->running() && b.cp_models == 20 && b.orphan_doorbells == 0);   // new rings, new models
  CHECK(device.graphics_device() != nullptr);   // built again over the new graphics ring

  // Stop: the ring is stopped before its memory goes back.
  const int destroys = b.psp->ring_destroys;
  device.stop();
  CHECK(status_is(device, "stopped") && !b.psp->ring_alive && b.psp->ring_destroys == destroys + 1 && device.gfx() == nullptr);
  CHECK(device.graphics_device() == nullptr);
  CHECK((b.d.bar.peek(g::kCpMeCntl) & g::kCpMeCntl_MeHalt.mask()) != 0);   // graphics halted before its rings went
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void test_navi10_running_chip() {
  {
    // A chip a previous kernel left initialised: mode 1 through the PSP, framed by the PCI save and restore, then section 7 from the top.
    Navi10Board b;
    b.psp->leave_running();
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(device.start());
    CHECK(status_is(device, kStatusGraphicsRunning));
    CHECK(b.psp->mode1_resets == 1 && device.facts().reset_on_start && device.facts().reset_method == ResetMethod::kMode1);
    // Bus mastering went off and the header came back: a command write without bit 2, then the BARs written back, the command last.
    bool bus_master_off = false, bar_restored = false;
    for (const auto& [offset, value] : b.pci.config_writes) {
      bus_master_off |= offset == 0x04 && (value & 4) == 0;
      bar_restored |= offset == 0x10 && bus_master_off;
    }
    CHECK(bus_master_off && bar_restored);
    CHECK(b.d.time.now_us() >= 500'000);   // the PSP's 500 ms
    device.stop();
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    // The sOS still answers after the reset: not started.
    Navi10Board b;
    b.psp->leave_running();
    b.psp->sos_survives_reset = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "still initialised after a reset"));
    CHECK(b.psp->mode1_resets == 1 && device.probe() == nullptr && b.arena.live_device_allocations() == 0);
  }
  {
    // The PSP's mailbox never becomes ready for mode 1, and the function has no PCI Express FLR: no way to reset it.
    Navi10Board b;
    b.psp->leave_running();
    b.psp->mailbox_dead = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "reset failed: PCI function reset failed"));
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    // ... with FLR: the PCI reset (pending transactions waited out first), then the bring-up.
    Navi10Board b;
    b.psp->leave_running();
    b.psp->mailbox_dead = true;
    b.pci.pcie_cap = 0x60;
    b.pci.device_capabilities = 1u << 28;
    b.pci.pending_reads = 3;
    b.pci.on_flr = [&b] { b.psp->restart(); };
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(device.start());
    CHECK(b.pci.flrs == 1 && b.pci.pending_reads == 0 && device.facts().reset_method == ResetMethod::kPci);
    CHECK(status_is(device, kStatusGraphicsRunning));
  }
  {
    // The chip never comes back from mode 1 (RCC_CONFIG_MEMSIZE all-ones beyond 100 ms after the PSP's 500 ms).
    Navi10Board b;
    b.psp->leave_running();
    b.psp->reset_us = 10'000'000;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "reset failed: chip did not come out of reset"));
    CHECK(b.arena.live_device_allocations() == 0);
  }
}

void test_navi10_psp_failures() {
  {
    Navi10Board b;
    b.psp->bootloader_hangs = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_starts(device, "PSP load: "));
    printf("  hung bootloader: %s\n", device.status());
    CHECK(device.probe() == nullptr && b.arena.live_device_allocations() == 0);
  }
  {
    Navi10Board b;
    b.psp->drop_fences = true;   // the sOS runs the ring commands but never signals them
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_starts(device, "PSP load: "));
    printf("  lost fences: %s\n", device.status());
    CHECK(!b.psp->ring_alive && b.arena.live_device_allocations() == 0);   // the ring was stopped before its memory went back
  }
  {
    Navi10Board b;
    b.remove("amdgpu/navi10_sos.bin");
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "no firmware: amdgpu/navi10_sos.bin"));
    CHECK(b.psp->stages.empty());   // nothing touched the PSP
  }
  {
    // The RLC never reports the autoload complete (7.6): the graphics core fails at its RLC step, and everything is given back.
    Navi10Board b;
    b.psp->autoload_never_completes = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "graphics: RLC: timed out"));
    CHECK(device.facts().graphics.step == GfxStep::kRlc && device.facts().graphics.status == GfxStatus::kTimeout);
    CHECK(device.probe() == nullptr && device.gfx() == nullptr && !b.psp->ring_alive && b.arena.live_device_allocations() == 0);
  }
  {
    // A dead compute engine: compute ring 5 never consumes its test (7.8 step 5).
    Navi10Board b;
    b.hung[5] = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "graphics: ring test: ring test failed"));
    printf("  dead compute engine: %s (ring %u)\n", device.status(), device.facts().graphics.ring);
    CHECK(device.facts().graphics.ring == 5 && device.probe() == nullptr && b.arena.live_device_allocations() == 0);
  }
  {
    // A dead KIQ: SET_RESOURCES and MAP_QUEUES are never fenced.
    Navi10Board b;
    b.hung[kKiqRingIndex] = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_starts(device, "graphics: "));
    printf("  dead KIQ: %s\n", device.status());
    CHECK(device.probe() == nullptr && b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  }
  // Out of memory at every allocation index of the PSP path and the graphics core: a clean failure, nothing left behind, the ring never
  // left running.
  bool swept = false;
  for (uint32_t n = 0; n < 1000 && !swept; ++n) {
    Navi10Board b;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    b.arena.fail_after(n);
    const bool ok = device.start();
    b.arena.clear_failures();
    if (ok) {
      device.stop();
      CHECK(b.arena.live_device_allocations() == 0);
      printf("  navi10 starts with %u allocations\n", n);
      swept = true;
      continue;
    }
    const bool expected = status_is(device, "out of memory") || strncmp(device.status(), "no firmware: ", 13) == 0;
    if (!expected) printf("  allocation %u: %s\n", n, device.status());
    CHECK(expected && device.probe() == nullptr && b.arena.live_device_allocations() == 0 && !b.psp->ring_alive);
    CHECK(b.arena.live_heap_allocations() == 0);
  }
  CHECK(swept);
}

void test_registration() {
  driver::DriverRegistry registry;
  register_amd_navi1x(registry);
  Board b;
  driver::DriverBindContext c = b.context();
  CHECK(create_amd_navi1x(c).get() != nullptr);
  for (uint16_t device : {uint16_t{0x7310}, uint16_t{0x731F}, uint16_t{0x7340}, uint16_t{0x7360}, uint16_t{0x13FE}, uint16_t{0x143F}}) {
    c.pci_device.device_id = device;
    CHECK(create_amd_navi1x(c).get() != nullptr);
  }
  c.pci_device.device_id = 0x73BF;   // Navi 21: another unit's
  CHECK(create_amd_navi1x(c).get() == nullptr);
  c = b.context();
  c.pci_device.vendor_id = 0x10DE;
  CHECK(create_amd_navi1x(c).get() == nullptr);
  c = b.context();
  c.services.time = nullptr;
  CHECK(create_amd_navi1x(c).get() == nullptr);
  CHECK(pci_device_id(0) != 0 && pci_device_id(kPciDeviceCount) == 0);
}

void test_bar_sizing() {
  FakePci pci;
  const uint32_t before0 = pci.bars[0], before1 = pci.bars[1], command = pci.command;
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 0) == kVramBarBytes);
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 2) == (2ull << 20));
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 5) == (512ull << 10));
  CHECK(!pci.sized_while_decoding && pci.bars[0] == before0 && pci.bars[1] == before1 && pci.command == command);
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 4) == 0);   // decodes nothing
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 6) == 0);
  pci.bars[4] = 0xE001;                                     // an I/O BAR
  CHECK(pci_bar_bytes(pci, PciAddress{3, 0, 0}, 4) == 0);
}


void test_pci_config() {
  FakeAmdNavi1xDevice clock;   // its fake time source
  const PciAddress at{3, 0, 0};
  {
    FakePci pci;
    pci.pcie_cap = 0x60;
    pci.pcie_regs[2] = 0x2810;   // device control
    pci.pcie_regs[4] = 0x0040;   // link control
    pci.pcie_regs[10] = 0x0400;  // device control 2
    pci.pcie_regs[12] = 0x0003;  // link control 2
    AmdNavi1xPciConfig config(pci, at, clock.time);
    CHECK(!config.restore_config());   // nothing saved yet
    config.set_bus_master(true);
    CHECK((pci.command & 4) != 0);
    CHECK(config.save_config() && config.saved());
    const uint32_t bar0 = pci.bars[0], bar5 = pci.bars[5], command = pci.command;
    // The reset clears the header and the PCI Express controls.
    pci.bars[0] &= 0xF;   // the address bits; the type bits are read-only
    pci.bars[5] &= 0xF;
    pci.command = 0;
    pci.pcie_regs[2] = pci.pcie_regs[4] = pci.pcie_regs[10] = pci.pcie_regs[12] = 0;
    pci.config_writes.clear();
    config.set_bus_master(false);
    CHECK(pci.config_writes.empty());   // already off: nothing written
    CHECK(config.restore_config());
    CHECK(pci.bars[0] == bar0 && pci.bars[5] == bar5 && pci.command == command);
    CHECK(pci.pcie_regs[2] == 0x2810 && pci.pcie_regs[4] == 0x0040 && pci.pcie_regs[10] == 0x0400 && pci.pcie_regs[12] == 0x0003);
    // Decode off first, the command register last, its status half never written.
    CHECK(pci.config_writes.size() >= 2 && pci.config_writes.front().first == 0x04 && (pci.config_writes.front().second & 7) == 0);
    CHECK(pci.config_writes.back().first == 0x04 && pci.config_writes.back().second == command);
    for (const auto& [offset, value] : pci.config_writes) CHECK(offset != 0x04 || (value >> 16) == 0);
    // FLR: not offered without the capability bit; with it, the pending transactions waited out and 100 ms given.
    CHECK(!config.function_reset() && pci.flrs == 0);
    pci.device_capabilities = 1u << 28;
    pci.pending_reads = 2;
    const uint64_t before = clock.time.now_us();
    CHECK(config.function_reset() && pci.flrs == 1 && pci.pending_reads == 0);
    CHECK(clock.time.now_us() - before >= kFlrRecoveryUs);
    CHECK((pci.pcie_regs[2] & (1u << 15)) == 0 && (pci.pcie_regs[2] & 0xFFFFu) == 0x2810);   // the other control bits kept
    // A function that stays dead after the reset reports failure.
    pci.on_flr = [&pci] { pci.dead = true; };
    CHECK(!config.function_reset());
    CHECK(!config.restore_config() && !config.save_config() && !config.saved());
  }
  {
    // No PCI Express capability: no FLR; the header alone is saved and restored.
    FakePci pci;
    AmdNavi1xPciConfig config(pci, at, clock.time);
    CHECK(!config.function_reset());
    CHECK(config.save_config());
    pci.bars[2] &= 0xF;
    CHECK(config.restore_config() && pci.bars[2] == (static_cast<uint32_t>(kDoorbellPhys) | 0xC));
  }
}

void test_start_cyan_skillfish() {
  Board b;
  AmdNavi1xDevice device(b.context());
  b.device = &device;
  CHECK(device.probe() == nullptr && status_is(device, "not started"));
  CHECK(device.start());
  printf("  status: %s\n", device.status());
  CHECK(status_is(device, kStatusSmuNoGcLayout) && device.facts().power_running);
  CHECK(device.info() == nullptr);   // no GC configuration: no INFO device
  // 15.3: Cyan Skillfish has no clock-gating feature: the late step writes none of the gating registers.
  CHECK(device.facts().clock_gating);
  for (const uint64_t r : {uint64_t{g::kSdma0ClkCtrl}, uint64_t{g::kRlcCgcgCglsCtrl}, uint64_t{g::kRlcCgttMgcgOverride},
                           uint64_t{reg::hdp::kHdpClkCntl}, uint64_t{reg::athub::kAthubMiscCntl}, uint64_t{m::kMmAtcL2MiscCg},
                           uint64_t{reg::osssys::kIhClkCtrl}}) {
    CHECK(b.d.bar.writes_to(r).empty());
  }
  CHECK(strcmp(device.name(), "AMD Cyan Skillfish (RDNA)") == 0);
  CHECK(device.probe() == &device && device.vram_bytes() == (64ull << 20) && device.temperature_millicelsius() == -1);
  CHECK(device.layout().source == LayoutSource::kFixed);
  CHECK(device.firmware() != nullptr && device.firmware()->path() == LoadPath::kDirect && device.firmware()->cp_firmware().me == 0x81);
  CHECK(device.facts().visible_vram_bytes == kVramBarBytes && b.mapper.combined);
  CHECK(!b.pci.sized_while_decoding);
  // The hubs got the memory layer's addresses: GART table and window.
  AmdNavi1xMemory* memory = device.memory();
  if (memory == nullptr || device.gmc() == nullptr) {
    CHECK(memory != nullptr && device.gmc() != nullptr);
    return;
  }
  CHECK(memory->ready() && device.gmc()->enabled());
  const HubRegisters& gfx = hub_registers(Hub::kGfx);
  const uint64_t table = memory->gart_base_pde();
  CHECK(b.d.bar.peek(gfx.context0_base_lo) == static_cast<uint32_t>(table) && b.d.bar.peek(gfx.context0_base_hi) == static_cast<uint32_t>(table >> 32));
  CHECK(memory->gart_table_mc() >= 0x8000000000ull && memory->gart_table_mc() < 0x8000000000ull + kVramBarBytes);
  // A GTT buffer after start: bound, and the GFXHUB and MMHUB VMID 0 flushed.
  const uint64_t gfx_req_before = b.d.bar.writes_to(gfx.eng0_req + 4 * 17).size(), mm_before = b.d.bar.writes_to(hub_registers(Hub::kMm).eng0_req + 4 * 17).size();
  // 9.5: the GFXHUB VMID 0 flush now runs on SDMA 0's ring (the SRBM_WRITE of the request through the ring's engine), the MMHUB directly.
  const size_t srbm_before = b.sdma[0]->of(FakeAmdNavi1xSdma::kSrbmWrite).size();
  amd_fw::GpuBuffer buffer;
  CHECK(memory->allocate(8192, 4096, amd_fw::Placement::Gtt, &buffer));
  CHECK(b.d.bar.writes_to(hub_registers(Hub::kMm).eng0_req + 4 * 17).size() > mm_before);
  CHECK(b.d.bar.writes_to(gfx.eng0_req + 4 * 17).size() == gfx_req_before);
  CHECK(b.sdma[0]->of(FakeAmdNavi1xSdma::kSrbmWrite).size() == srbm_before + 3 && b.sdma[1]->of(FakeAmdNavi1xSdma::kSrbmWrite).empty());
  memory->release(buffer);
  // 7.1 step 9 on the direct path: both engines loaded through SDMA0_UCODE_DATA (the images' payloads), started and ring-tested.
  AmdNavi1xSdmaQueues* sdma = device.sdma();
  CHECK(sdma != nullptr && sdma->running() && sdma->sdma().running(0) && sdma->sdma().running(1) && device.facts().sdma_running);
  CHECK(sdma != nullptr && sdma->gart_flush_installed() && sdma->gart_flush_engine() == 0);
  const uint32_t data1 = sdma_register(1, g::kSdma0UcodeData), addr1 = sdma_register(1, g::kSdma0UcodeAddr);
  CHECK(b.d.bar.writes_to(g::kSdma0UcodeData).size() == 0x800 / 4 && b.d.bar.writes_to(data1).size() == 0x800 / 4);
  CHECK(b.d.bar.peek(g::kSdma0UcodeAddr) == 0x91 && b.d.bar.peek(addr1) == 0x92);
  for (int i = 0; i < 2; ++i) {
    CHECK(b.sdma[i]->dropped_doorbells == 0 && b.sdma[i]->bad_packets == 0 && b.sdma[i]->bad_memory == 0);
    CHECK(!b.sdma[i]->packets.empty());   // the ring test ran on the engine
  }
  CHECK(!device.facts().graphics_running && device.gfx() == nullptr);
  // The interrupt handler (14.2): a GTT ring (Cyan Skillfish is an APU), the write-pointer slot in the write-back pages, polled (no lines).
  AmdNavi1xInterrupts* irq = device.interrupts();
  CHECK(irq != nullptr && irq->running() && !irq->message_interrupts() && !irq->bus_address());
  // The IH ring's write and read pointer copies, and the slots of the two SDMA rings.
  CHECK(device.writeback() != nullptr && device.writeback()->used() == 2 + 2 * sdma_slots());
  namespace o = reg::osssys;
  const uint32_t cntl = static_cast<uint32_t>(b.d.bar.peek(o::kIhRbCntl));
  CHECK(o::kIhRbCntl_RbEnable.take(cntl) == 1 && o::kIhRbCntl_EnableIntr.take(cntl) == 1 && o::kIhRbCntl_McSpace.take(cntl) == kIhMcSpaceGpuVa);
  const uint64_t ring_gpu = uint64_t{static_cast<uint32_t>(b.d.bar.peek(o::kIhRbBase))} << 8;
  CHECK(ring_gpu >= memory->windows().gart_start && ring_gpu < memory->windows().gart_end);
  CHECK(b.d.bar.peek(reg::nbio::kInterruptCntl2) == static_cast<uint32_t>(memory->dummy_page_bus() >> 8));
  CHECK(b.d.bar.peek(o::kIhRbWptrAddrLo) == static_cast<uint32_t>(device.writeback()->gpu_address(0)));
  // Nothing posted yet: polling finds nothing (dispatch is AmdNavi1xInterruptsTest's).
  CHECK(irq->poll() == 0);
  // Suspend turns the ring and the hubs off; resume starts over.
  CHECK(device.suspend() && !device.gmc()->enabled() && !irq->running() && status_is(device, "suspended"));
  CHECK(device.sdma() == nullptr && (b.d.bar.peek(g::kSdma0F32Cntl) & 1) != 0);   // halted before the memory went to sleep
  CHECK(device.resume() && device.gmc()->enabled() && device.interrupts() != nullptr && device.interrupts()->running());
  CHECK(device.sdma() != nullptr && device.sdma()->running());
  device.stop();
  CHECK(status_is(device, "stopped") && device.probe() == nullptr && device.memory() == nullptr);
  CHECK(b.arena.live_device_allocations() == 0);
}

void test_failures() {
  {
    Board b;
    b.pci.no_register_bar = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "no register BAR") && device.probe() == nullptr);
  }
  {
    Board b;
    b.d.bar.define(reg::nbio::kRccDev0Epf0RccConfigMemsize).reset_value(0xFFFFFFFFu);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "not answering"));
  }
  {
    Board b;
    b.d.bar.define(reg::nbio::kRccDev0Epf0RccConfigMemsize).reset_value(0);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "not posted"));
  }
  {
    Board b;
    b.remove("amdgpu/cyan_skillfish2_mec.bin");
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "no firmware: amdgpu/cyan_skillfish2_mec.bin"));
    CHECK(b.arena.live_device_allocations() == 0);
    // Mounted later: the host's retry succeeds.
    b.add("amdgpu/cyan_skillfish2_mec.bin", make_file(1, 0, 0x83, {40, 0x300, 0x40}, 0x1000, 4));
    AmdNavi1xDevice again(b.context());
    b.device = &again;
    CHECK(again.start());
  }
  {
    Board b;
    b.files[4][0] ^= 1;   // the RLC image's size no longer matches
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "bad firmware: amdgpu/cyan_skillfish2_rlc.bin"));
  }
  {
    Board b;
    driver::DriverBindContext c = b.context();
    c.services.firmware = nullptr;
    AmdNavi1xDevice device(c);
    CHECK(!device.start() && status_is(device, "no firmware source"));
  }
  {
    // Navi 10: no discovery table in VRAM and no override file.
    Board b(0x731F);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && strncmp(device.status(), "IP discovery: ", 14) == 0);
  }
  {
    Board b;
    b.acknowledge = false;   // the hubs never acknowledge an invalidation
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "memory hub did not start"));
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    // The IH never answers: IH_RB_CNTL reads all-ones.
    Board b;
    b.d.bar.define(reg::osssys::kIhRbCntl).reset_value(0xFFFFFFFFu);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "interrupt handler: not answering"));
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    Board b;
    driver::DriverBindContext c = b.context();
    c.services.registers = nullptr;
    AmdNavi1xDevice device(c);
    CHECK(!device.start() && status_is(device, "no frame-buffer BAR"));
  }
  {
    // A dead SDMA engine: instance 1 never consumes its ring test (10.8 step 14).
    Board b;
    b.sdma[1]->hang = true;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start() && status_is(device, "SDMA: start: ring test failed"));
    CHECK(device.facts().sdma.step == SdmaQueuesStep::kStart && device.facts().sdma.status == SdmaStatus::kRingTestFailed);
    CHECK(device.probe() == nullptr && device.sdma() == nullptr && b.arena.live_device_allocations() == 0);
    CHECK((b.d.bar.peek(g::kSdma0F32Cntl) & 1) != 0 && (b.d.bar.peek(sdma_register(1, g::kSdma0F32Cntl)) & 1) != 0);   // both halted again
  }
  {
    // A bad SDMA image on the direct path (not whole dwords): refused before anything is written.
    Board b;
    b.files[5].resize(b.files[5].size() - 2);
    for (int i = 0; i < 4; ++i) b.files[5][20 + i] = static_cast<uint8_t>((0x800 - 2) >> (8 * i));   // payload size
    for (int i = 0; i < 4; ++i) b.files[5][i] = static_cast<uint8_t>(b.files[5].size() >> (8 * i));    // total size
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    const bool started = device.start();
    printf("  odd SDMA image: %s\n", device.status());
    CHECK(!started && status_is(device, "SDMA: start: bad image") && device.probe() == nullptr && b.arena.live_device_allocations() == 0);
    CHECK(b.d.bar.writes_to(g::kSdma0UcodeData).empty());
  }
  // Out of memory at every allocation index: a clean failure, nothing left behind.
  bool swept = false;
  for (uint32_t n = 0; n < 400 && !swept; ++n) {
    Board b;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    b.arena.fail_after(n);
    const bool ok = device.start();
    b.arena.clear_failures();
    if (ok) {
      device.stop();
      CHECK(b.arena.live_device_allocations() == 0);
      swept = true;
      continue;
    }
    // An allocation inside the firmware source reads as a missing image (IFirmwareSource::read folds both into false).
    const bool expected = status_is(device, "out of memory") || strncmp(device.status(), "no firmware: ", 13) == 0;
    if (!expected) printf("  allocation %u: %s\n", n, device.status());
    CHECK(expected && device.probe() == nullptr && b.arena.live_device_allocations() == 0);
    CHECK(b.arena.live_heap_allocations() == 0);
  }
  CHECK(swept);
}

// 7.1 step 5 (late): clock gating by the 15.3 flags of Navi 10 after SDMA, and the reverse before the engines halt on stop().
void test_navi10_clock_gating() {
  namespace a = reg::athub;
  namespace h = reg::hdp;
  constexpr uint32_t kMgcgOverrides = g::kRlcCgttMgcgOverride_GrbmCgttSclkOverride.mask() | g::kRlcCgttMgcgOverride_RlcCgttSclkOverride.mask() |
                                      g::kRlcCgttMgcgOverride_GfxipMgcgOverride.mask() | g::kRlcCgttMgcgOverride_GfxipMglsOverride.mask() |
                                      g::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask() | g::kRlcCgttMgcgOverride_EnableCgtsLegacy.mask();
  constexpr uint32_t kCgcgOverride = g::kRlcCgttMgcgOverride_GfxipCgcgOverride.mask();
  constexpr uint32_t kIdle = g::kCpIntCntlRing0_CntxBusyIntEnable.mask() | g::kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
                             g::kCpIntCntlRing0_CmpBusyIntEnable.mask() | g::kCpIntCntlRing0_GfxIdleIntEnable.mask();
  constexpr uint32_t kHdpOverrides = 0xFC000000u;   // HDP_CLK_CNTL bits 26-31
  constexpr uint32_t kHdpLs = h::kHdpMemPowerCtrl_IphMemPowerCtrlEn.mask() | h::kHdpMemPowerCtrl_IphMemPowerLsEn.mask() |
                              h::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask() | h::kHdpMemPowerCtrl_RcMemPowerLsEn.mask();
  constexpr uint32_t kAtcBits = m::kMmAtcL2MiscCg_Enable.mask() | m::kMmAtcL2MiscCg_MemLsEnable.mask();
  constexpr uint32_t kAthubBits = a::kAthubMiscCntl_CgEnable.mask() | a::kAthubMiscCntl_CgMemLsEnable.mask();
  constexpr uint32_t kCgcg = (kCgcgIdleThreshold << 8) | g::kRlcCgcgCglsCtrl_CgcgEn.mask();
  {
    Navi10Board b;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    // The ungated reset state: every override set, nothing gating.
    b.d.bar.poke(g::kRlcCgttMgcgOverride, kMgcgOverrides | kCgcgOverride | g::kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask());
    for (uint32_t i = 0; i < kSdmaInstances; ++i) b.d.bar.poke(g::kSdma0ClkCtrl + i * kSdmaInstanceStride, 0xFF000000u);
    b.d.bar.poke(h::kHdpClkCntl, kHdpOverrides);
    b.d.bar.poke(m::kDagb0CntlMisc2, 0xFCu);
    b.d.bar.poke(reg::osssys::kIhClkCtrl, AmdNavi1xIh::kClockOverrides);
    const CgtsWorkaround cgts = cgts_workaround(Chip::kNavi10);
    CHECK(device.start() && status_is(device, kStatusGraphicsRunning) && device.facts().clock_gating);
    // NBIO (15.5): bus-interface gating and light sleep through the SMN.
    CHECK((b.d.smn[smn::kCpmControl] & smn::kCpmGateBits) == smn::kCpmGateBits);
    CHECK((b.d.smn[smn::kPcieCntl2] & smn::kPcieCntl2LsBits) == smn::kPcieCntl2LsBits);
    // The hubs, HDP light sleep and medium-grain gating, the IH.
    CHECK((b.d.bar.peek(m::kMmAtcL2MiscCg) & kAtcBits) == kAtcBits && b.d.bar.peek(m::kDagb0CntlMisc2) == 0);
    CHECK((b.d.bar.peek(a::kAthubMiscCntl) & kAthubBits) == kAthubBits);
    CHECK((b.d.bar.peek(h::kHdpClkCntl) & kHdpOverrides) == 0 && (b.d.bar.peek(h::kHdpMemPowerCtrl) & 0x000F000Fu) == kHdpLs);
    CHECK((b.d.bar.peek(reg::osssys::kIhClkCtrl) & AmdNavi1xIh::kClockOverrides) == 0);
    // The graphics core (15.4): MGCG and CGCG overrides cleared, 3D coarse-grain left alone, CGCG at the 0x36 threshold, the poll
    // control, the idle interrupts, the CGTS workaround on all 24 TCP registers and the four SM registers; inside safe mode.
    const uint32_t override_now = static_cast<uint32_t>(b.d.bar.peek(g::kRlcCgttMgcgOverride));
    CHECK((override_now & (kMgcgOverrides | kCgcgOverride)) == 0 && (override_now & g::kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask()) != 0);
    CHECK(b.d.bar.peek(g::kRlcCgcgCglsCtrl) == kCgcg);
    CHECK(b.d.bar.peek(g::kCpRbWptrPollCntl) == (kWptrPollFrequency | kWptrIdlePollCount << 16));
    CHECK((b.d.bar.peek(g::kCpIntCntlRing0) & kIdle) == kIdle);
    CHECK(cgts.tcp_count == 24);
    for (uint32_t i = 0; i < cgts.tcp_count; ++i) CHECK((b.d.bar.peek(cgts.tcp[i]) & g::kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiLsOverride.mask()) != 0);
    for (uint32_t r : cgts.sm) CHECK((b.d.bar.peek(r) & g::kCgtsSa0Quad0SmCtrlReg_SmMode.mask()) == g::kCgtsSa0Quad0SmCtrlReg_SmMode.place(2));
    CHECK(b.d.safe_mode_writes >= 2);
    // SDMA (Navi 10: 5.0.0, light sleep defined) on both instances.
    for (uint32_t i = 0; i < kSdmaInstances; ++i) {
      CHECK((b.d.bar.peek(g::kSdma0ClkCtrl + i * kSdmaInstanceStride) & 0xFF000000u) == 0);
      CHECK((b.d.bar.peek(g::kSdma0PowerCntl + i * kSdmaInstanceStride) & g::kSdma0PowerCntl_MemPowerOverride.mask()) != 0);
    }
    // Gating comes after SDMA's bring-up: its ring tests ran with the clocks ungated.
    {
      const std::vector<RegisterModelWrite> all = b.d.bar.writes();
      size_t sdma_ring = all.size(), gate = all.size();
      for (size_t i = 0; i < all.size(); ++i) {
        if (sdma_ring == all.size() && all[i].offset == g::kSdma0GfxRbCntl) sdma_ring = i;
        if (gate == all.size() && all[i].offset == g::kSdma0ClkCtrl) gate = i;
      }
      CHECK(sdma_ring < gate && gate < all.size());
    }

    // stop(): un-gated in the reverse order, before the graphics core halts.
    b.d.bar.clear_log();
    device.stop();
    CHECK(status_is(device, "stopped") && !device.facts().clock_gating);
    const std::vector<RegisterModelWrite> all = b.d.bar.writes();
    size_t sdma_ungate = all.size(), cgcg_off = all.size(), halt = all.size(), hdp_ungate = all.size();
    for (size_t i = 0; i < all.size(); ++i) {
      if (sdma_ungate == all.size() && all[i].offset == g::kSdma0ClkCtrl) sdma_ungate = i;
      if (cgcg_off == all.size() && all[i].offset == g::kRlcCgcgCglsCtrl) cgcg_off = i;
      if (hdp_ungate == all.size() && all[i].offset == h::kHdpClkCntl) hdp_ungate = i;
      if (halt == all.size() && all[i].offset == g::kCpMeCntl && (all[i].value & g::kCpMeCntl_MeHalt.mask()) != 0) halt = i;
    }
    CHECK(sdma_ungate < cgcg_off && cgcg_off < hdp_ungate && cgcg_off < halt && halt < all.size());
    CHECK((b.d.bar.peek(g::kRlcCgcgCglsCtrl) & (g::kRlcCgcgCglsCtrl_CgcgEn.mask() | g::kRlcCgcgCglsCtrl_CglsEn.mask())) == 0);
    CHECK((b.d.bar.peek(g::kRlcCgttMgcgOverride) & kMgcgOverrides) == kMgcgOverrides);
    CHECK((b.d.bar.peek(g::kCpIntCntlRing0) & kIdle) == 0);
    for (uint32_t i = 0; i < kSdmaInstances; ++i) {
      CHECK((b.d.bar.peek(g::kSdma0ClkCtrl + i * kSdmaInstanceStride) & 0xFF000000u) == 0xFF000000u);
      CHECK((b.d.bar.peek(g::kSdma0PowerCntl + i * kSdmaInstanceStride) & g::kSdma0PowerCntl_MemPowerOverride.mask()) == 0);
    }
    CHECK((b.d.bar.peek(reg::osssys::kIhClkCtrl) & AmdNavi1xIh::kClockOverrides) == AmdNavi1xIh::kClockOverrides);
    CHECK((b.d.bar.peek(h::kHdpClkCntl) & kHdpOverrides) == kHdpOverrides && (b.d.bar.peek(h::kHdpMemPowerCtrl) & 0x000F000Fu) == 0);
    CHECK((b.d.bar.peek(a::kAthubMiscCntl) & kAthubBits) == 0);
    CHECK((b.d.bar.peek(m::kMmAtcL2MiscCg) & kAtcBits) == 0 && b.d.bar.peek(m::kDagb0CntlMisc2) == 0xFCu);
    CHECK((b.d.smn[smn::kCpmControl] & smn::kCpmGateBits) == 0 && (b.d.smn[smn::kPcieCntl2] & smn::kPcieCntl2LsBits) == 0);
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  }
  {
    // Suspend un-gates too; resume gates again.
    Navi10Board b;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(device.start() && device.facts().clock_gating);
    CHECK(device.suspend() && !device.facts().clock_gating && (b.d.bar.peek(g::kRlcCgcgCglsCtrl) & g::kRlcCgcgCglsCtrl_CgcgEn.mask()) == 0);
    b.cps.clear();
    CHECK(device.resume() && device.facts().clock_gating && b.d.bar.peek(g::kRlcCgcgCglsCtrl) == kCgcg);
    device.stop();
  }
  {
    // The RLC never acknowledges the safe-mode request of the gating update (100 ms): start() fails, the engines are halted and every
    // allocation is given back. Before the gating step no safe mode is needed (no gating feature on yet), so only this step sees it.
    Navi10Board b;
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    b.d.rlc_hangs = true;
    CHECK(!device.start());
    printf("  rlc hang at gating: %s\n", device.status());
    CHECK(status_is(device, "clock gating: RLC safe mode timed out") && device.probe() == nullptr && !device.facts().clock_gating);
    CHECK(device.gfx() == nullptr && device.sdma() == nullptr && (b.d.bar.peek(g::kCpMeCntl) & g::kCpMeCntl_MeHalt.mask()) != 0);
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
    // Once the RLC answers again, the next start() gates.
    b.d.rlc_hangs = false;
    b.cps.clear();
    CHECK(device.start() && device.facts().clock_gating);
    device.stop();
  }
}

}  // namespace

// 7.1 step 7 on Navi 10 (15.6): the video BIOS from the VRAM copy, the power-play table built from it, the SMU 11 bring-up, the power
// interrupt sources, GFXOFF allowed at the end (PCI revision 0xC2), the temperature from the metrics table, and the reverse on stop().
// The video BIOS of the Navi 10 board: powerplayinfo (format 12, BACO) and smc_dpm_info 4.5; with `atomfirmware`, a 2.x ROM header with
// firmware_info 3.1 (boot clocks, BIOS_SCRATCH at the amdgpu base) and, with `asic_init`, an ASIC_Init that sets up the memory
// controller the way the board resets it (RCC_CONFIG_MEMSIZE 64 MiB, the frame buffer at MC 0x80_0000_0000) and sets BIOS_SCRATCH_7 bit 9.
constexpr uint32_t kBiosScratch0 = 0x5C9;
constexpr uint32_t kBiosScratch7Byte = (kBiosScratch0 + 7) * 4;
std::vector<uint8_t> navi10_vbios(bool atomfirmware, bool asic_init) {
  namespace ppt = smu::powerplay;
  using namespace amdatomtest;
  ImageBuilder image;
  if (atomfirmware) {
    image.bytes()[ImageBuilder::kRomHeader + 2] = 2;
    std::vector<uint8_t> info(72 - 4, 0);
    const uint32_t fields[] = {0x00010203, 100000, 87500, 0, 0, kBiosScratch0};   // revision, sclk, mclk (10 kHz), capability, -, scratch
    for (uint32_t i = 0; i < 6; ++i) {
      for (uint32_t k = 0; k < 4; ++k) info[4 * i + k] = static_cast<uint8_t>(fields[i] >> (8 * k));
    }
    image.data(hardware::amd_atom::data::kFirmwareInfo, info, 3, 1);
  }
  std::vector<uint8_t> pp(ppt::kBytes - 4, 0);
  pp[ppt::kPlatformCaps.offset - 4] = static_cast<uint8_t>(ppt::kPpPlatformCapBaco);
  pp[ppt::kSoftwareShutdownTemp.offset - 4] = 100;
  pp[ppt::kSmcPptable.offset - 4 + smu::pptable::kPcieLaneCount.offset] = 6;
  pp[ppt::kSmcPptable.offset - 4 + smu::pptable::kPcieLaneCount.offset + 1] = 6;
  image.data(hardware::amd_atom::data::kpowerplayinfo, pp, 12, 0);
  image.data(hardware::amd_atom::data::ksmc_dpm_info, std::vector<uint8_t>(smu::smc_dpm_info_v4_5::kBytes - 4, 0x11), 4, 5);
  if (asic_init) {
    const uint32_t memsize = reg::nbio::kRccDev0Epf0RccConfigMemsize / 4, fb = g::kGcmcVmFbLocationBase / 4, s7 = kBiosScratch0 + 7;
    image.command(hardware::amd_atom::command::kASIC_Init,
                  {kMove + kDReg, attr(kSImm), lo(memsize), hi(memsize), 64, 0, 0, 0,
                   kMove + kDReg, attr(kSImm), lo(fb), hi(fb), 0x00, 0x80, 0, 0,
                   kOr + kDReg, attr(kSImm, 1, 0), lo(s7), hi(s7), 0x00, 0x02, kEot},
                  0, 64);
  }
  return image.build();
}

// The SMUIO ROM index/data port of the board (AtomBios.md 7.1.2, SMUIO 11.0.0 at its 5.1 base) serving `rom`; `reads` counts data reads.
struct RomPort {
  std::vector<uint8_t> rom;
  uint32_t address = 0;
  uint64_t reads = 0;
};
void serve_rom(Navi10Board& b, RomPort& port) {
  uint32_t index = 0, data = 0;
  CHECK(hardware::amd_atom::smuio_rom_port_offsets({11, 0, 0}, &index, &data));
  index += reg::smuio::kSegmentBases[0];
  data += reg::smuio::kSegmentBases[0];
  b.d.bar.define(uint64_t{index} * 4).on_write([&port](uint64_t v) { port.address = static_cast<uint32_t>(v); });
  b.d.bar.define(uint64_t{data} * 4).on_read([&port](uint64_t) -> uint64_t {
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint64_t at = uint64_t{port.address} + i;
      if (at < port.rom.size()) word |= uint32_t{port.rom[at]} << (8 * i);
    }
    port.address += 4;
    ++port.reads;
    return word;
  });
}

// The SMU 11 model's levels and replies for a Navi 10 power bring-up.
void navi10_smu_levels(Navi10Board& b) {
  b.smu->memory = [&b](uint64_t gpu) { return b.resolve(gpu, 0x1000); };
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Gfxclk)] = {500, 1900};
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Uclk)] = {100, 875};
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Socclk)] = {300};
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Dcefclk)] = {400};
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Vclk)] = {200};
  b.smu->levels[navi1xtest::FakeAmdNavi1xSmu11::clock_id(hardware::amd_fw::swsmu::Clock::Dclk)] = {150};
  b.smu->umc_reply = kUmcWaNewMcFirmware;
}

void test_navi10_power() {
  Navi10Board b;
  b.pci.revision = 0xC2;
  // The image in the VRAM copy at offset 0 (a legacy ROM header: BIOS_SCRATCH at 0x5C9), the card posted by the system firmware.
  const std::vector<uint8_t> rom = navi10_vbios(false, false);
  std::copy(rom.begin(), rom.end(), b.mapper.vram.begin());
  b.d.bar.poke(kBiosScratch7Byte, 0x200);
  navi10_smu_levels(b);
  AmdNavi1xDevice device(b.context());
  b.device = &device;
  CHECK(device.start());
  printf("  navi10 power status: %s\n", device.status());
  CHECK(status_is(device, kStatusGraphicsAndSmuRunning));
  CHECK(device.facts().post.ok() && !device.facts().post.needed && !device.facts().post.posted);   // BIOS_SCRATCH_7 bit 9 was set
  // Section 17: the INFO device over the state reached (graphics, SDMA and the SMU running).
  {
    ac::IAmdInfoDevice* info = device.info();
    CHECK(info != nullptr && info->accel_working() && info->dpm_enabled());
    ac::AmdInfoDeviceState state;
    if (info != nullptr) info->device_state(state);
    CHECK(state.family == 0x8F && state.device_id == 0x731F && state.pci_rev == 0xC2 && state.max_shader_engines == 2);
    CHECK(state.max_pfn != 0 && state.cu_active_number != 0);
    CHECK(info != nullptr && info->memory().real_vram == (64ull << 20) && info->memory().gtt_size != 0);
    CHECK(info != nullptr && info->vbios().size() >= rom.size());
    for (uint32_t ip = 0; ip < 10; ++ip) CHECK(info != nullptr && info->user_rings(ip) == 0);
    CHECK(info != nullptr && info->firmware(ac::InfoFirmware::kMe, 0).version == device.firmware()->versions().me);
  }
  // 13: the PSP model answers no address for the VCN image, so the video engines stay off and the rest runs; no PowerUpVcn was sent.
  CHECK(!device.facts().video_running && device.facts().video.step == VideoStep::kNoFirmware);
  CHECK(b.smu->count(navi1xtest::FakeAmdNavi1xSmu11::Message::PowerUpVcn) == 0);
  CHECK(device.facts().vbios_found && device.facts().vbios_source == static_cast<uint8_t>(hardware::amd_atom::AtomSource::VramBar));
  CHECK(device.facts().power_running && device.power() != nullptr && device.facts().power.failed_step == PowerStep::kNone);
  // The firmware got the table and the features; GFXOFF was allowed last.
  CHECK(b.smu->uploaded.count(0) == 1 && b.smu->count(navi1xtest::FakeAmdNavi1xSmu11::Message::EnableAllSmuFeatures) == 1);
  CHECK(device.facts().gfxoff_allowed && b.smu->count(navi1xtest::FakeAmdNavi1xSmu11::Message::AllowGfxOff) == 1);
  CHECK(b.smu->first(navi1xtest::FakeAmdNavi1xSmu11::Message::AllowGfxOff) > b.smu->first(navi1xtest::FakeAmdNavi1xSmu11::Message::EnableAllSmuFeatures));
  // The graphics core kept the RLC-SMU handshake (RLC_PG_CNTL bit 23 clear) for GFXOFF.
  CHECK((b.d.bar.peek(g::kRlcPgCntl) & (1u << 23)) == 0);
  // The temperature through the probe.
  b.smu->metrics.assign(smu::metrics::kBytes, 0);
  b.smu->metrics[smu::metrics::kTemperatureEdge.offset] = 52;
  CHECK(device.probe() != nullptr && device.probe()->temperature_millicelsius() == 52000);
  // stop(): GFXOFF disallowed before the engines halt, the MP1 interrupt masked.
  device.stop();
  CHECK(device.info() == nullptr);
  CHECK(b.smu->count(navi1xtest::FakeAmdNavi1xSmu11::Message::DisallowGfxOff) >= 1);
  CHECK((b.d.bar.peek(reg::mp::kMp1SmnIhSwIntCtrl) & 1) == 1);
  CHECK(b.arena.live_device_allocations() == 0);
}

// The same chip without a readable video BIOS (the VRAM copy and the ROM port hold no image): the SMU keeps its boot state, the status
// says so, and the rest of section 7 runs.
void test_navi10_no_vbios() {
  Navi10Board b;
  AmdNavi1xDevice device(b.context());
  b.device = &device;
  CHECK(device.start());
  CHECK(status_is(device, kStatusGraphicsRunning) && !device.facts().vbios_found && !device.facts().power_running);
  CHECK(device.probe()->temperature_millicelsius() == -1 && b.smu->sent.empty());
  // INFO without the SMU: no DPM, no image, the counter clock unknown.
  ac::IAmdInfoDevice* info = device.info();
  ac::AmdInfoDeviceState state;
  if (info != nullptr) info->device_state(state);
  CHECK(info != nullptr && !info->dpm_enabled() && info->vbios().empty() && state.xclk_10khz == 0);
}

// 7.1 step 3 on the Navi 10 board: a secondary card the system firmware never posted (BIOS_SCRATCH_7 bit 9 clear, no frame-buffer
// location; RCC_CONFIG_MEMSIZE and the discovery table are there before the post, as the PSP bootloader leaves them). The VRAM copy
// holds no image, so the video BIOS comes through the ROM port; ASIC_Init sets up the memory controller, and the rest of section 7 runs
// on it; then the failures.
void test_navi10_post() {
  {
    Navi10Board b;
    b.pci.revision = 0xC2;
    RomPort port;
    port.rom = navi10_vbios(true, true);
    serve_rom(b, port);
    b.d.bar.poke(g::kGcmcVmFbLocationBase, 0);
    navi10_smu_levels(b);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(device.start());
    printf("  navi10 post status: %s\n", device.status());
    CHECK(status_is(device, kStatusGraphicsAndSmuRunning));
    CHECK(device.facts().vbios_found && device.facts().vbios_source == static_cast<uint8_t>(hardware::amd_atom::AtomSource::RomPort));
    CHECK(device.facts().post.needed && device.facts().post.posted && device.facts().post.scratch_base == kBiosScratch0);
    CHECK(b.d.bar.peek(reg::nbio::kRccDev0Epf0RccConfigMemsize) == 64 && b.d.bar.peek(g::kGcmcVmFbLocationBase) == 0x8000);
    CHECK((b.d.bar.peek(kBiosScratch7Byte) & 0x200) != 0 && port.reads > 0);
    CHECK(device.facts().vram_bytes == 64ull << 20 && device.facts().power_running);
    device.stop();
    CHECK(b.arena.live_device_allocations() == 0);
    // A second start finds the card posted (bit 9 set): no second ASIC_Init.
    b.cps.clear();
    b.psp->restart();
    CHECK(device.start() && !device.facts().post.needed && !device.facts().post.posted);
    device.stop();
  }
  {
    // An image without ASIC_Init: the post fails and start() with it.
    Navi10Board b;
    RomPort port;
    port.rom = navi10_vbios(true, false);
    serve_rom(b, port);
    AmdNavi1xDevice device(b.context());
    b.device = &device;
    CHECK(!device.start());
    printf("  no ASIC_Init: %s\n", device.status());
    CHECK(strncmp(device.status(), "post: ASIC_Init: ", 17) == 0 && device.facts().post.step == PostStep::kAsicInit);
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  }
  {
    // Every allocation failing in turn up to a start that posts (nothing leaked on the way).
    bool started = false;
    for (uint32_t n = 0; n < 400 && !started; ++n) {
      Navi10Board b;
      b.pci.revision = 0xC2;
      RomPort port;
      port.rom = navi10_vbios(true, true);
      serve_rom(b, port);
      b.d.bar.poke(g::kGcmcVmFbLocationBase, 0);
      navi10_smu_levels(b);
      AmdNavi1xDevice device(b.context());
      b.device = &device;
      b.arena.fail_after(n);
      started = device.start();
      b.arena.clear_failures();
      if (started) {
        CHECK(device.facts().post.posted);
        device.stop();
      }
      CHECK(b.arena.live_device_allocations() == 0);
    }
    CHECK(started);
  }
}

// 15.1 BACO at start, end to end: a chip a previous driver left running, whose power-play table has the BACO capability, whose strap says
// PX-capable and whose firmware runs the BACO feature. The SMU enters and leaves BACO (the PSP stops with the chip, the memory
// controller loses its set-up), and the second pass posts the card unconditionally (AtomBios.md 7.4 rule 5) from the ROM port.
void test_navi10_baco() {
  Navi10Board b;
  b.pci.revision = 0xC2;
  RomPort port;
  port.rom = navi10_vbios(true, true);
  serve_rom(b, port);
  std::copy(port.rom.begin(), port.rom.end(), b.mapper.vram.begin());   // the VRAM copy of the running chip
  b.d.bar.poke(kBiosScratch7Byte, 0x200);
  b.d.bar.poke(kRccBifStrap0, 1u << 7);   // STRAP_PX_CAPABLE
  navi10_smu_levels(b);
  b.smu->enabled = uint64_t{1} << smu::feature::kBaco;
  b.psp->leave_running();
  using Msg = navi1xtest::FakeAmdNavi1xSmu11::Message;
  int enters = 0, exits = 0;
  b.smu->on_sent = [&](uint32_t n) {
    if (n == b.smu->number(Msg::EnterBaco)) {
      ++enters;
      // The chip powers off: the PSP and the memory controller with it (and the VRAM copy).
      b.psp->restart();
      b.d.bar.poke(g::kGcmcVmFbLocationBase, 0);
      b.d.bar.poke(kBiosScratch7Byte, 0x200);   // the scratch registers keep their stale "posted"
      std::fill(b.mapper.vram.begin(), b.mapper.vram.begin() + static_cast<long>(port.rom.size()), 0);
    } else if (n == b.smu->number(Msg::ExitBaco)) {
      ++exits;
    }
  };
  AmdNavi1xDevice device(b.context());
  b.device = &device;
  CHECK(device.start());
  printf("  navi10 BACO status: %s\n", device.status());
  CHECK(enters == 1 && exits == 1 && b.psp->mode1_resets == 0);
  CHECK(device.facts().reset_on_start && device.facts().reset_method == ResetMethod::kBaco);
  // The second pass: posted although bit 9 read set (rule 5), from the ROM port since the copy is gone.
  CHECK(device.facts().post.needed && device.facts().post.posted);
  CHECK(device.facts().vbios_source == static_cast<uint8_t>(hardware::amd_atom::AtomSource::RomPort));
  CHECK(b.d.bar.peek(g::kGcmcVmFbLocationBase) == 0x8000 && device.facts().power_running);
  CHECK(status_is(device, kStatusGraphicsAndSmuRunning));
  device.stop();
  CHECK(b.arena.live_device_allocations() == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_registration();
  test_bar_sizing();
  test_pci_config();
  test_start_cyan_skillfish();
  test_failures();
  test_navi10_psp_load();
  test_navi10_running_chip();
  test_navi10_psp_failures();
  test_navi10_clock_gating();
  test_navi10_power();
  test_navi10_no_vbios();
  test_navi10_post();
  test_navi10_baco();
  if (g_failed != 0) {
    printf("AmdNavi1xDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDeviceTest: all passed\n");
  return 0;
}
