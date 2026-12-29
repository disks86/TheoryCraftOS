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
// value restored), a Cyan Skillfish without a discovery table started to "memory controller up" (BAR 5, BAR 2 and BAR 0 mapped, the
// firmware read, NBIO, the GART table and both hubs programmed with the memory layer's addresses, the doorbell aperture at BAR 2), the
// status of every failure on the way (no BAR, a dead chip, an unposted chip, missing and broken firmware, a discovery table that is not
// there, a PSP already running, a hub that never acknowledges), suspend/resume, and stop giving every allocation back.
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDevice.hpp"
#include "Hardware/RegisterMapper.hpp"

using namespace hardware;
using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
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
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (offset == 0x04) return command | 0x00100000u;   // status: capabilities list
    if (offset == 0x08) return 0x03000000u | revision;
    if (offset >= 0x10 && offset < 0x28) return bars[(offset - 0x10) / 4];
    return 0;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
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
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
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

  explicit Board(uint16_t device = 0x13F9) : device_id(device) {
    d.enable_smn();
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

bool status_is(const AmdNavi1xDevice& device, const char* text) { return strcmp(device.status(), text) == 0; }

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

void test_start_cyan_skillfish() {
  Board b;
  AmdNavi1xDevice device(b.context());
  CHECK(device.probe() == nullptr && status_is(device, "not started"));
  CHECK(device.start());
  printf("  status: %s\n", device.status());
  CHECK(status_is(device, "memory controller up; engines not started"));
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
  amd_fw::GpuBuffer buffer;
  CHECK(memory->allocate(8192, 4096, amd_fw::Placement::Gtt, &buffer));
  CHECK(b.d.bar.writes_to(gfx.eng0_req + 4 * 17).size() > gfx_req_before || b.d.bar.writes_to(hub_registers(Hub::kMm).eng0_req + 4 * 17).size() > mm_before);
  memory->release(buffer);
  // Suspend turns the hubs off; resume starts over.
  CHECK(device.suspend() && !device.gmc()->enabled() && status_is(device, "suspended"));
  CHECK(device.resume() && device.gmc()->enabled());
  device.stop();
  CHECK(status_is(device, "stopped") && device.probe() == nullptr && device.memory() == nullptr);
  CHECK(b.arena.live_device_allocations() == 0);
}

void test_failures() {
  {
    Board b;
    b.pci.no_register_bar = true;
    AmdNavi1xDevice device(b.context());
    CHECK(!device.start() && status_is(device, "no register BAR") && device.probe() == nullptr);
  }
  {
    Board b;
    b.d.bar.define(reg::nbio::kRccDev0Epf0RccConfigMemsize).reset_value(0xFFFFFFFFu);
    AmdNavi1xDevice device(b.context());
    CHECK(!device.start() && status_is(device, "not answering"));
  }
  {
    Board b;
    b.d.bar.define(reg::nbio::kRccDev0Epf0RccConfigMemsize).reset_value(0);
    AmdNavi1xDevice device(b.context());
    CHECK(!device.start() && status_is(device, "not posted"));
  }
  {
    Board b;
    b.remove("amdgpu/cyan_skillfish2_mec.bin");
    AmdNavi1xDevice device(b.context());
    CHECK(!device.start() && status_is(device, "no firmware: amdgpu/cyan_skillfish2_mec.bin"));
    CHECK(b.arena.live_device_allocations() == 0);
    // Mounted later: the host's retry succeeds.
    b.add("amdgpu/cyan_skillfish2_mec.bin", make_file(1, 0, 0x83, {40, 0x300, 0x40}, 0x1000, 4));
    AmdNavi1xDevice again(b.context());
    CHECK(again.start());
  }
  {
    Board b;
    b.files[4][0] ^= 1;   // the RLC image's size no longer matches
    AmdNavi1xDevice device(b.context());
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
    CHECK(!device.start() && strncmp(device.status(), "IP discovery: ", 14) == 0);
  }
  {
    Board b;
    b.acknowledge = false;   // the hubs never acknowledge an invalidation
    AmdNavi1xDevice device(b.context());
    CHECK(!device.start() && status_is(device, "memory hub did not start"));
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    Board b;
    driver::DriverBindContext c = b.context();
    c.services.registers = nullptr;
    AmdNavi1xDevice device(c);
    CHECK(!device.start() && status_is(device, "no frame-buffer BAR"));
  }
  // Out of memory at every allocation index: a clean failure, nothing left behind.
  for (uint32_t n = 0; n < 64; ++n) {
    Board b;
    AmdNavi1xDevice device(b.context());
    b.arena.fail_after(n);
    const bool ok = device.start();
    b.arena.clear_failures();
    if (ok) {
      device.stop();
      CHECK(b.arena.live_device_allocations() == 0);
      break;
    }
    // An allocation inside the firmware source reads as a missing image (IFirmwareSource::read folds both into false).
    const bool expected = status_is(device, "out of memory") || strncmp(device.status(), "no firmware: ", 13) == 0;
    if (!expected) printf("  allocation %u: %s\n", n, device.status());
    CHECK(expected && device.probe() == nullptr && b.arena.live_device_allocations() == 0);
    CHECK(b.arena.live_heap_allocations() == 0);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_registration();
  test_bar_sizing();
  test_start_cyan_skillfish();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi1xDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDeviceTest: all passed\n");
  return 0;
}
