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

// Register-model test of the interrupt step of 7.1 (Navi1x.md 14.1-14.4, AmdNavi1xInterrupts): the GPU-VA ring in a GTT buffer (PSP
// loading) and the bus-address ring in a DMA block with its pointer copies (direct loading on a discrete chip), the IH registers each
// writes, PCI bus mastering taken and given back (and kept when the firmware had it on), the MSI capability programmed with the line's
// vector and RPTR_REARM following it, polling without a line, dispatch (counts per event, the sink, a memory fault read and acknowledged
// through the GMC), the message routine refusing when nothing is pending, a line raised from another thread while entries are posted,
// and every failure (bad setup, every allocation, a dead device, bus mastering refused, the source table) leaving nothing behind.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_navi1x;
using hardware::amd_core::AmdCoreWriteback;
using hardware::amd_core::IvEntry;
using navi1xtest::FakeAmdNavi1xDevice;
namespace o = reg::osssys;
namespace n = reg::nbio;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWritebackGpu = 0x80000000ull;
constexpr uint64_t kGttGpu = 0x0000000000401000ull;   // GART address of the fake GTT buffer (256-byte aligned)
constexpr uint64_t kDummyPage = 0x0000000012345000ull;
constexpr uint16_t kMsiCap = 0x50;

// PCI config space: the command register and an optional 64-bit MSI capability at 0x50 (control: 64-bit, one vector asked).
class FakePci final : public IPciBus {
 public:
  mutable uint32_t config[64] = {};
  bool has_msi = true;
  bool refuse_bus_master = false;
  bool dead = false;
  FakePci() {
    config[1] = 0x00100002u;                                   // memory decode, (bus master off), status: capabilities
    config[kMsiCap / 4] = 0x00800005u;                         // id 5, next 0, control 64-bit
  }
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override { return dead ? 0xFFFFFFFFu : config[(offset / 4) & 63]; }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (offset == 0x04) {
      uint32_t command = value & 0xFFFF;
      if (refuse_bus_master) command &= ~kPciCommandBusMaster;
      config[1] = (config[1] & 0xFFFF0000u) | command;
      return;
    }
    config[(offset / 4) & 63] = value;
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t id) const override { return id == 5 && has_msi ? kMsiCap : 0; }
  bool bus_master() const { return (config[1] & kPciCommandBusMaster) != 0; }
  bool msi_on() const { return (config[kMsiCap / 4] & (1u << 16)) != 0; }
};

// One GTT buffer: host words at a fixed GART address; the allocation can be refused.
class FakeGtt final : public IAmdNavi1xGpuMemory {
 public:
  std::vector<uint32_t> words = std::vector<uint32_t>(kIhRingBytes / 4, 0xDEADBEEFu);
  bool refuse = false;
  int live = 0;
  bool allocate(uint64_t bytes, uint64_t, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override {
    if (refuse || placement != amd_fw::Placement::Gtt || bytes > words.size() * 4 || live != 0) return false;
    out->cpu = ByteView(reinterpret_cast<uint8_t*>(words.data()), bytes);
    out->gpu_address = kGttGpu;
    out->in_vram = false;
    ++live;
    return true;
  }
  void release(amd_fw::GpuBuffer& buffer) override {
    if (buffer.valid()) --live;
    buffer = amd_fw::GpuBuffer{};
  }
};

struct Sink final : IAmdNavi1xInterruptSink {
  std::vector<IhClassified> events;
  void on_interrupt(const IhClassified& event, const IvEntry&) override { events.push_back(event); }
};

struct Rig {
  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(AmdCoreWriteback::kWords, 0);
  AmdCoreWriteback writeback{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWritebackGpu};
  drivertest::RegisterModel doorbells{"doorbells", doorbell::kApertureBytes};
  FakePci pci;
  FakeGtt gtt;
  drivertest::DmaArena arena{4ull << 20};
  drivertest::FakeInterruptLines lines;
  AmdNavi1xGmc gmc{d.gc};

  InterruptsSetup setup(bool with_lines = false) {
    InterruptsSetup s;
    s.gc = &d.gc;
    s.mmio = &d.mmio;
    s.writeback = &writeback;
    s.memory = &gtt;
    s.allocator = &arena;
    s.doorbells = &doorbells;
    s.gmc = &gmc;
    s.pci = &pci;
    s.function = PciAddress{3, 0, 0};
    s.lines = with_lines ? &lines : nullptr;
    s.msi_destination = Optional<uint64_t>(uint64_t{2});
    s.dummy_page_bus = kDummyPage;
    return s;
  }
};

void put_iv(ArrayView<uint32_t> ring, uint32_t at_bytes, uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0 = 0,
            uint32_t data1 = 0) {
  ring[at_bytes / 4] = uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16;
  for (uint32_t i = 1; i < 8; ++i) ring[at_bytes / 4 + i] = 0;
  ring[at_bytes / 4 + 4] = data0;
  ring[at_bytes / 4 + 5] = data1;
}

void test_gpu_va_ring_polled() {
  Rig r;
  CHECK(!r.pci.bus_master());
  AmdNavi1xInterrupts irq;
  CHECK(irq.start(r.setup()) == InterruptsStatus::kOk);
  CHECK(irq.running() && !irq.bus_address() && !irq.message_interrupts());
  // 14.2 step 3 with the GART address, step 4 MC_SPACE 4 and RB_SIZE 16, no RPTR_REARM (polled), no IH_CHICKEN (PSP loading).
  CHECK(r.d.bar.peek(o::kIhRbBase) == static_cast<uint32_t>(kGttGpu >> 8) && r.d.bar.peek(o::kIhRbBaseHi) == 0);
  const uint32_t cntl = static_cast<uint32_t>(r.d.bar.peek(o::kIhRbCntl));
  CHECK(o::kIhRbCntl_McSpace.take(cntl) == kIhMcSpaceGpuVa && o::kIhRbCntl_RbSize.take(cntl) == 16);
  CHECK(o::kIhRbCntl_RptrRearm.take(cntl) == 0 && o::kIhRbCntl_RbEnable.take(cntl) == 1 && o::kIhRbCntl_EnableIntr.take(cntl) == 1);
  CHECK(r.d.bar.writes_to(o::kIhChicken).empty());
  CHECK(r.d.bar.peek(n::kInterruptCntl2) == static_cast<uint32_t>(kDummyPage >> 8));
  CHECK(r.d.bar.peek(o::kIhRbWptrAddrLo) == static_cast<uint32_t>(kWritebackGpu));   // write-back slot 0
  CHECK(r.pci.bus_master());
  CHECK(irq.table().sealed() && irq.table().size() == 8 + 2 + 2);   // CP sources, two SDMA traps, VMC and UTCL2
  // The ring was cleared before use (the buffer came back with old contents).
  CHECK(r.gtt.words[0] == 0 && r.gtt.words.back() == 0);

  // Dispatch: an end-of-pipe, an SDMA 0 trap, a GFXHUB fault (UTCL2) and a THM entry nobody registered.
  Sink sink;
  irq.set_sink(&sink);
  ArrayView<uint32_t> ring(r.gtt.words.data(), r.gtt.words.size());
  put_iv(ring, 0, ih_client::kGrbmCp, ih_source::kCpEndOfPipe, 0x04);
  put_iv(ring, 32, ih_client::kSdma0, ih_source::kSdmaTrap, 0);
  const HubRegisters& gfx = hub_registers(Hub::kGfx);
  r.d.bar.poke(gfx.fault_status, 0x00300101u);   // MORE_FAULTS, CID 0, MAPPING_ERROR, VMID 3
  put_iv(ring, 64, ih_client::kUtcl2, ih_source::kVmFault, 0, 0x00012345u, 0x00000025u);   // address bits, write access
  put_iv(ring, 96, ih_client::kThm, 1, 0);
  CHECK(irq.poll() == 0);   // the write-pointer copy has not moved
  r.writeback.write(0, 128);
  CHECK(irq.poll() == 4);
  CHECK(irq.count(IhEvent::kCpEndOfPipe) == 1 && irq.count(IhEvent::kSdmaTrap) == 1 && irq.count(IhEvent::kVmFault) == 1);
  CHECK(irq.count(IhEvent::kThermal) == 0 && irq.ih()->ring().unhandled() == 1);
  CHECK(sink.events.size() == 3 && sink.events[0].event == IhEvent::kCpEndOfPipe && sink.events[0].queue.me == 1);
  const VmFault fault = irq.last_fault();
  CHECK(fault.hub == Hub::kGfx && fault.address == (0x12345ull << 12 | 5ull << 44) && fault.mapping_error && fault.more_faults);
  CHECK((r.d.bar.peek(gfx.fault_cntl) & 1) == 1);   // 9.6 step 2: acknowledged
  CHECK(r.doorbells.writes_to(doorbell::slot(doorbell::kIh) * 4) == std::vector<uint64_t>({128}));
  irq.set_sink(nullptr);

  // stop(): disabled, bus mastering given back, the buffer released, the write-back slots returned.
  irq.stop();
  CHECK(!irq.running() && !r.pci.bus_master() && r.gtt.live == 0 && r.writeback.used() == 0);
  CHECK(o::kIhRbCntl_RbEnable.take(static_cast<uint32_t>(r.d.bar.peek(o::kIhRbCntl))) == 0);
  CHECK(irq.poll() == 0);
  irq.stop();   // twice is harmless
}

void test_bus_address_ring() {
  Rig r;
  r.pci.config[1] |= kPciCommandBusMaster;   // the firmware left bus mastering on
  InterruptsSetup s = r.setup();
  s.psp_loads_firmware = false;            // a discrete chip whose firmware is loaded directly
  AmdNavi1xInterrupts irq;
  CHECK(irq.start(s) == InterruptsStatus::kOk && irq.bus_address());
  CHECK(r.gtt.live == 0 && r.arena.live_device_allocations() == 1);
  const uint64_t base = uint64_t{static_cast<uint32_t>(r.d.bar.peek(o::kIhRbBase))} << 8 |
                        uint64_t{static_cast<uint32_t>(r.d.bar.peek(o::kIhRbBaseHi))} << 40;
  CHECK(base != 0 && (base & 0xFFF) == 0);
  const uint32_t cntl = static_cast<uint32_t>(r.d.bar.peek(o::kIhRbCntl));
  CHECK(o::kIhRbCntl_McSpace.take(cntl) == kIhMcSpaceBusAddress);
  CHECK((r.d.bar.peek(o::kIhChicken) & o::kIhChicken_McSpaceGpaEnable.mask()) != 0);
  // The write-pointer copy lives right after the ring.
  const uint64_t wptr = uint64_t{static_cast<uint32_t>(r.d.bar.peek(o::kIhRbWptrAddrLo))} |
                        uint64_t{static_cast<uint32_t>(r.d.bar.peek(o::kIhRbWptrAddrHi))} << 32;
  CHECK(wptr == base + kIhRingBytes);
  // Entries posted through the bus-address copy are handled.
  ArrayView<uint32_t> ring(reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(base)), kIhRingBytes / 4 + 2);
  put_iv(ring, 0, ih_client::kGrbmCp, ih_source::kCpBadOpcode, 0);
  __atomic_store_n(&ring[kIhRingBytes / 4], 32u, __ATOMIC_RELEASE);
  CHECK(irq.poll() == 1 && irq.count(IhEvent::kCpBadOpcode) == 1);
  irq.stop();
  CHECK(r.pci.bus_master());   // not this class's to give back
  CHECK(r.arena.live_device_allocations() == 0);
  // An APU addresses its ring by GPU VA even with direct loading.
  s.apu = true;
  CHECK(irq.start(s) == InterruptsStatus::kOk && !irq.bus_address() && r.gtt.live == 1);
  irq.stop();
}

void test_message_interrupt() {
  Rig r;
  AmdNavi1xInterrupts irq;
  CHECK(irq.start(r.setup(true)) == InterruptsStatus::kOk);
  CHECK(irq.message_interrupts() && r.lines.total_attached() == 1);
  // The MSI capability: address 0xFEE00000 | 2 << 12, data the line's vector (0x40 for line 1000), enabled; INTx off.
  CHECK(r.pci.msi_on() && r.pci.config[kMsiCap / 4 + 1] == 0xFEE02000u && r.pci.config[kMsiCap / 4 + 2] == 0 &&
        r.pci.config[kMsiCap / 4 + 3] == 0x40u);
  CHECK((r.pci.config[1] & (1u << 10)) != 0);
  CHECK(o::kIhRbCntl_RptrRearm.take(static_cast<uint32_t>(r.d.bar.peek(o::kIhRbCntl))) == 1);
  // Nothing pending: the routine says the interrupt was not its own.
  CHECK(!r.lines.raise(1000));
  // Another thread posts entries and raises the line; the thread half handles them.
  ArrayView<uint32_t> ring(r.gtt.words.data(), r.gtt.words.size());
  std::thread device([&] {
    for (uint32_t i = 0; i < 16; ++i) {
      put_iv(ring, 32 * i, ih_client::kSdma1, ih_source::kSdmaTrap, 0);
      r.writeback.write(0, 32 * (i + 1));
      (void)r.lines.raise(1000);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });
  device.join();
  for (int spin = 0; spin < 2000 && irq.count(IhEvent::kSdmaTrap) < 16; ++spin) {
    (void)irq.poll();
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  CHECK(irq.count(IhEvent::kSdmaTrap) == 16);
  irq.stop();
  CHECK(r.lines.total_attached() == 0 && !r.pci.msi_on());
  // No MSI capability, a refused attach, no message line, or no destination: polled, RPTR_REARM 0.
  for (int variant = 0; variant < 4; ++variant) {
    Rig v;
    InterruptsSetup s = v.setup(true);
    if (variant == 0) v.pci.has_msi = false;
    if (variant == 1) v.lines.refuse_attach = true;
    if (variant == 2) v.lines.message_lines_left = 0;
    if (variant == 3) s.msi_destination = Optional<uint64_t>(uint64_t{0x100});
    AmdNavi1xInterrupts polled;
    CHECK(polled.start(s) == InterruptsStatus::kOk && !polled.message_interrupts());
    CHECK(!v.pci.msi_on() && v.lines.total_attached() == 0);
    CHECK(o::kIhRbCntl_RptrRearm.take(static_cast<uint32_t>(v.d.bar.peek(o::kIhRbCntl))) == 0);
  }
}

void test_failures() {
  {
    Rig r;
    AmdNavi1xInterrupts irq;
    InterruptsSetup s = r.setup();
    s.gc = nullptr;
    CHECK(irq.start(s) == InterruptsStatus::kBadSetup);
    s = r.setup();
    s.sdma_instances = 3;
    CHECK(irq.start(s) == InterruptsStatus::kBadSetup);
    s = r.setup();
    s.memory = nullptr;
    CHECK(irq.start(s) == InterruptsStatus::kBadSetup);
    s = r.setup();
    s.psp_loads_firmware = false;
    s.allocator = nullptr;
    CHECK(irq.start(s) == InterruptsStatus::kBadSetup);
    CHECK(r.d.bar.write_count() == 0);
  }
  {
    Rig r;
    r.gtt.refuse = true;
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(r.setup()) == InterruptsStatus::kNoMemory && r.d.bar.write_count() == 0);
  }
  {
    Rig r;
    InterruptsSetup s = r.setup();
    s.psp_loads_firmware = false;
    r.arena.fail_after(0);
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(s) == InterruptsStatus::kNoMemory && r.arena.live_device_allocations() == 0);
  }
  {
    // Every write-back slot taken: the ring has nowhere for its pointer copies.
    Rig r;
    while (r.writeback.allocate().has_value()) {
    }
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(r.setup()) == InterruptsStatus::kNoMemory && r.gtt.live == 0);
  }
  {
    Rig r;
    r.d.bar.poke(o::kIhRbCntl, 0xFFFFFFFFu);
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(r.setup(true)) == InterruptsStatus::kDeviceLost);
    CHECK(r.gtt.live == 0 && r.writeback.used() == 0 && r.lines.total_attached() == 0 && !r.pci.msi_on() && !irq.running());
  }
  {
    Rig r;
    r.pci.refuse_bus_master = true;
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(r.setup()) == InterruptsStatus::kBusMaster);
    CHECK(o::kIhRbCntl_RbEnable.take(static_cast<uint32_t>(r.d.bar.peek(o::kIhRbCntl))) == 0 && r.gtt.live == 0);
  }
  {
    Rig r;
    r.pci.dead = true;
    AmdNavi1xInterrupts irq;
    CHECK(irq.start(r.setup()) == InterruptsStatus::kBusMaster && r.gtt.live == 0);
  }
  CHECK(strcmp(interrupts_status_name(InterruptsStatus::kBusMaster), "bus mastering refused") == 0);
  CHECK(strcmp(interrupts_status_name(InterruptsStatus::kOk), "ok") == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_gpu_va_ring_polled();
  test_bus_address_ring();
  test_message_interrupt();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi1xInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xInterruptsTest: all passed\n");
  return 0;
}
