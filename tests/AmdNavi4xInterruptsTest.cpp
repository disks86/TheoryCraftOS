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

// Host test of the Navi 4x interrupt handler (docs/Hardware/AMD/Navi4x.md section 14) against the register model: the classification
// of 14.3, the bring-up of both rings with the NBIF steps that belong to this unit (interrupt control with the dummy page, the IH
// doorbell range of section 4, bus mastering), entries written by a modelled IH delivered to the sink (end of pipe, queue errors, SDMA,
// GFXHUB and MMHUB page faults with the hub fault status read and cleared, RAS, ring 1), the interrupt line and its deferred work,
// polling, suspend and resume, IH clock gating, and every failure path with its memory released.
#include <stdio.h>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi4x;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

namespace core = hardware::amd_core;

constexpr uint64_t kDummyPage = 0x7'6543'2100ull;

reg::Reg ih(core::reg::Reg r) { return reg::Reg{reg::Block::kOsssys, r.segment, r.offset}; }

core::IvEntry entry(uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0 = 0, uint32_t data1 = 0, uint32_t data2 = 0) {
  core::IvEntry iv;
  iv.client = client;
  iv.source = source;
  iv.ring_id = ring_id;
  iv.data[0] = data0;
  iv.data[1] = data1;
  iv.data[2] = data2;
  return iv;
}

void test_classify() {
  // GRBM_CP: ring id = queue 6:4, ME 3:2, pipe 1:0.
  IrqDecoded d = classify_irq(entry(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, (3u << 4) | (1u << 2) | 2u, 0x1F0));
  CHECK(d.kind == IrqKind::kCpEndOfPipe && d.queue == 3 && d.me == 1 && d.pipe == 2 && d.doorbell_offset == 0x1F0);
  CHECK(classify_irq(entry(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, 3u << 2)).kind == IrqKind::kMesDebug);
  CHECK(classify_irq(entry(ih_client::kGrbmCp, ih_source::kCpBadOpcode, 0)).kind == IrqKind::kCpBadOpcode);
  CHECK(classify_irq(entry(ih_client::kGrbmCp, ih_source::kCpPrivilegedRegister, 0)).kind == IrqKind::kCpPrivilegedRegister);
  CHECK(classify_irq(entry(ih_client::kGrbmCp, ih_source::kCpPrivilegedInstruction, 0)).kind == IrqKind::kCpPrivilegedInstruction);
  CHECK(classify_irq(entry(ih_client::kGrbmCp, 99, 0)).kind == IrqKind::kOther);
  // GFX: SDMA trap ring id = engine 7:4, queue 3:0; the user fence carries the doorbell offset in OFFSET[27:2].
  d = classify_irq(entry(ih_client::kGfx, ih_source::kSdmaTrap, 0x12));
  CHECK(d.kind == IrqKind::kSdmaTrap && d.sdma_engine == 1 && d.sdma_queue == 2);
  d = classify_irq(entry(ih_client::kGfx, ih_source::kSdmaUserFence, 0, 0x214 << 2));
  CHECK(d.kind == IrqKind::kSdmaUserFence && d.doorbell_offset == 0x214);
  CHECK(classify_irq(entry(ih_client::kGfx, ih_source::kGfxhubFault, 0)).kind == IrqKind::kGfxhubFault);
  CHECK(classify_irq(entry(ih_client::kVmc, 0, 0)).kind == IrqKind::kMmhubFault);
  CHECK(classify_irq(entry(ih_client::kVmc, 1, 0)).kind == IrqKind::kOther);
  CHECK(classify_irq(entry(ih_client::kDf, 0, 0)).kind == IrqKind::kEcc);
  CHECK(classify_irq(entry(ih_client::kBif, 0x61, 0)).kind == IrqKind::kAthubRas);
  CHECK(classify_irq(entry(ih_client::kIh, 0, 0)).kind == IrqKind::kRing1);
  CHECK(classify_irq(entry(0x30, 0, 0)).kind == IrqKind::kOther);
  // Every (client, source) pair classifies without touching anything outside its fields.
  for (uint32_t c = 0; c < 256; ++c) {
    for (uint32_t s = 0; s < 256; s += 7) (void)classify_irq(entry(static_cast<uint8_t>(c), static_cast<uint8_t>(s), 0xFF, ~0u));
  }

  CHECK(StringView(ih_client_name(ih_client::kGrbmCp)) == StringView("GRBM_CP") && StringView(ih_client_name(0x1F)) == StringView("MP1"));
  CHECK(ih_client_name(0x01) == nullptr && ih_client_name(0xFF) == nullptr);
  CHECK(StringView(ih_source_name(ih_client::kGfx, 49)) == StringView("SDMA trap"));
  CHECK(StringView(ih_source_name(ih_client::kGrbmCp, 181)) == StringView("CP end of pipe"));
  CHECK(ih_source_name(ih_client::kVmc, 181) == nullptr && ih_source_name(ih_client::kGfx, 2) == nullptr);
}

struct BusMaster final : IIhBusMaster {
  bool ok = true;
  int calls = 0;
  bool enable_bus_mastering() override {
    ++calls;
    return ok;
  }
};

struct Sink final : IAmdNavi4xIrqSink {
  std::vector<IrqDecoded> eop, errors, traps, fences;
  std::vector<VmFaultReport> faults;
  std::vector<core::IvEntry> ras_entries;
  void end_of_pipe(const IrqDecoded& irq, const core::IvEntry&) override { eop.push_back(irq); }
  void queue_error(const IrqDecoded& irq, const core::IvEntry&) override { errors.push_back(irq); }
  void sdma_trap(const IrqDecoded& irq) override { traps.push_back(irq); }
  void sdma_user_fence(const IrqDecoded& irq) override { fences.push_back(irq); }
  void vm_fault(const VmFaultReport& report) override { faults.push_back(report); }
  void ras(const core::IvEntry& iv) override { ras_entries.push_back(iv); }
};

struct Bench {
  FakeNavi4xGpu gpu;
  drivertest::RegisterModel doorbells{"doorbell", 0x2000};
  DmaArena arena;
  BusMaster bus;
  AmdNavi4xVmHub gfxhub{gpu.mmio, Hub::kGfx}, mmhub{gpu.mmio, Hub::kMm};
  Sink sink;
  AmdNavi4xIh ih{gpu.mmio, arena, &doorbells, bus, gfxhub, mmhub};
  uint32_t wptr[2] = {0, 0};

  IhConfig config() const {
    IhConfig c;
    c.dummy_page = kDummyPage;
    return c;
  }
  // The device side: an entry at the write pointer of ring `ring`, then the write-pointer copy after the ring.
  void push(uint32_t ring, uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0, uint32_t data1 = 0, uint32_t data2 = 0,
            uint32_t vmid_word = 0) {
    ArrayView<uint32_t> m = ih.ring_memory(ring);
    const uint32_t words[8] = {uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16 | vmid_word, 0, 0, 0x1234, data0, data1, data2, 0};
    for (uint32_t i = 0; i < 8; ++i) m[wptr[ring] / 4 + i] = words[i];
    wptr[ring] = (wptr[ring] + 32) & (kIhRingBytes - 1);
    m[kIhRingBytes / 4] = wptr[ring];
  }
};

void test_init() {
  Bench b;
  CHECK(b.ih.init(b.config(), b.sink) == IhStatus::kOk && b.ih.enabled() && b.bus.calls == 1);
  FakeNavi4xGpu& gpu = b.gpu;
  const core::reg::IhLayout& l = core::reg::kIhOsssys7;
  // Step 2: the dummy page and the interrupt control bits.
  CHECK(gpu.regs.peek(gpu.at(reg::kBifBx0InterruptCntl2)) == (kDummyPage >> 8));
  // Step 4: both rings at their bus addresses, 256 KiB each.
  const uint64_t ring0 = b.ih.ring(0)->gpu_address(), ring1 = b.ih.ring(1)->gpu_address();
  CHECK(ring0 != 0 && ring1 != 0 && (ring0 & 0xFF) == 0 && b.ih.ring(0)->bytes() == kIhRingBytes && b.ih.ring(1)->bytes() == kIhRingBytes);
  CHECK(gpu.regs.peek(gpu.at(ih(l.rb_base))) == ((ring0 >> 8) & 0xFFFFFFFF) && gpu.regs.peek(gpu.at(ih(l.rb_base_hi))) == (ring0 >> 40));
  CHECK(gpu.regs.peek(gpu.at(ih(l.rb_base_ring1))) == ((ring1 >> 8) & 0xFFFFFFFF));
  CHECK(b.ih.ring(0)->wptr_address() == ring0 + kIhRingBytes && b.ih.ring(0)->bus_address());
  // The ring doorbells (section 4: 0x178 and 0x179 in 64-bit slots).
  CHECK(b.ih.ring(0)->doorbell_slot() == doorbell::dword_index(doorbell::kIhRing0) &&
        b.ih.ring(1)->doorbell_slot() == doorbell::dword_index(doorbell::kIhRing1));
  CHECK((gpu.regs.peek(gpu.at(ih(l.doorbell_rptr))) & 0x3FFFFFF) == doorbell::dword_index(doorbell::kIhRing0));
  // Step 6: S2A entry 1, size 8 from the IH doorbell.
  CHECK((gpu.regs.peek(gpu.at(reg::kGdcS2a0S2aDoorbellEntry1Ctrl)) & 0x1) == 1);
  CHECK(gpu.regs.violations().empty());

  // Suspend and resume on the same rings.
  b.ih.disable();
  CHECK(!b.ih.enabled() && (gpu.regs.peek(gpu.at(ih(l.rb_cntl))) & 1) == 0);
  CHECK(b.ih.resume() == IhStatus::kOk && b.ih.enabled() && b.bus.calls == 2 && (gpu.regs.peek(gpu.at(ih(l.rb_cntl))) & 1) == 1);

  b.ih.shutdown(nullptr);
  CHECK(!b.ih.enabled() && b.ih.ring(0) == nullptr && b.ih.ring_memory(0).size() == 0 && b.arena.live_device_allocations() == 0);
  CHECK(b.ih.resume() == IhStatus::kRing);
}

void test_init_failures() {
  {
    Bench b;
    IhConfig c = b.config();
    c.dummy_page = 0x1080;
    CHECK(b.ih.init(c, b.sink) == IhStatus::kBadDummyPage);
    c.dummy_page = 1ull << 40;
    CHECK(b.ih.init(c, b.sink) == IhStatus::kBadDummyPage);
    CHECK(b.gpu.regs.writes().empty());
  }
  {
    Bench b;
    AmdNavi4xIh none(b.gpu.mmio, b.arena, nullptr, b.bus, b.gfxhub, b.mmhub);
    CHECK(none.init(b.config(), b.sink) == IhStatus::kNoDoorbells);
    drivertest::RegisterModel small("doorbell", 0x100);
    AmdNavi4xIh too_small(b.gpu.mmio, b.arena, &small, b.bus, b.gfxhub, b.mmhub);
    CHECK(too_small.init(b.config(), b.sink) == IhStatus::kNoDoorbells);
  }
  {
    // Bus mastering refused: the controller off again, the rings freed.
    Bench b;
    b.bus.ok = false;
    CHECK(b.ih.init(b.config(), b.sink) == IhStatus::kBusMaster);
    CHECK(!b.ih.enabled() && b.ih.ring(0) == nullptr && b.arena.live_device_allocations() == 0);
    b.bus.ok = true;
    CHECK(b.ih.init(b.config(), b.sink) == IhStatus::kOk);
  }
  {
    // OSSSYS missing from the discovery table.
    drivertest::navi4x::SegmentBases bases = drivertest::fake_navi4x_bases();
    bases.count[static_cast<uint32_t>(reg::Block::kOsssys)] = 0;
    FakeNavi4xGpu gpu(bases);
    drivertest::RegisterModel doorbells("doorbell", 0x2000);
    DmaArena arena;
    BusMaster bus;
    AmdNavi4xVmHub g(gpu.mmio, Hub::kGfx), m(gpu.mmio, Hub::kMm);
    Sink sink;
    AmdNavi4xIh ih(gpu.mmio, arena, &doorbells, bus, g, m);
    CHECK(ih.init(IhConfig{kDummyPage, false, true}, sink) == IhStatus::kController && arena.live_device_allocations() == 0);
  }
  // Memory running out at every allocation.
  for (uint32_t n = 0;; ++n) {
    Bench b;
    b.arena.fail_after(n);
    const IhStatus status = b.ih.init(b.config(), b.sink);
    b.arena.clear_failures();
    if (status == IhStatus::kOk) break;
    CHECK(status == IhStatus::kOutOfMemory && b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
    if (n > 8) {
      CHECK(false);
      break;
    }
  }
}

void test_delivery() {
  Bench b;
  CHECK(b.ih.init(b.config(), b.sink) == IhStatus::kOk);
  CHECK(b.ih.poll() == 0);
  b.push(0, ih_client::kGrbmCp, ih_source::kCpEndOfPipe, (2u << 4) | (1u << 2) | 1u, 0x200);
  b.push(0, ih_client::kGrbmCp, ih_source::kCpPrivilegedInstruction, 0, 0);
  b.push(0, ih_client::kGfx, ih_source::kSdmaTrap, 0x10, 0);
  b.push(0, ih_client::kGfx, ih_source::kSdmaUserFence, 0, 0x214 << 2);
  b.push(0, ih_client::kDf, ih_source::kEcc, 0, 7);
  b.push(0, ih_client::kBif, ih_source::kAthubRas, 0, 8);
  b.push(0, 0x30, 3, 0, 9);   // nobody's
  CHECK(b.ih.poll() == 7);
  CHECK(b.sink.eop.size() == 1 && b.sink.eop[0].me == 1 && b.sink.eop[0].pipe == 1 && b.sink.eop[0].queue == 2 && b.sink.eop[0].doorbell_offset == 0x200);
  CHECK(b.sink.errors.size() == 1 && b.sink.errors[0].kind == IrqKind::kCpPrivilegedInstruction);
  CHECK(b.sink.traps.size() == 1 && b.sink.traps[0].sdma_engine == 1 && b.sink.fences.size() == 1 && b.sink.fences[0].doorbell_offset == 0x214);
  CHECK(b.sink.ras_entries.size() == 2 && b.sink.ras_entries[1].data[0] == 8);
  CHECK(b.ih.unhandled() == 1);

  // Page faults: the address of the entry, the hub status read and cleared. GFXHUB VMID 3, MMHUB (bit 31 of word 0) VMID 5.
  FakeNavi4xGpu& gpu = b.gpu;
  gpu.regs.poke(gpu.at(reg::kGcvmL2ProtectionFaultStatusLo32), (5u << 9) | (3u << 20) | (1u << 18));
  gpu.regs.poke(gpu.at(reg::kMmvmL2ProtectionFaultStatusLo32), (16u << 9) | (5u << 20));
  b.push(1, ih_client::kGfx, ih_source::kGfxhubFault, 0, 0x12345, 0x3 | 0x40, 0x155, 3u << 24);
  b.push(0, ih_client::kVmc, ih_source::kMmhubFault, 0, 0x777, 0x20, 0x2, (5u << 24) | (1u << 31));
  b.push(0, ih_client::kIh, ih_source::kSelf, 0, 0);   // ring 1 has entries
  CHECK(b.ih.poll() == 3);
  CHECK(b.sink.faults.size() == 2);
  if (b.sink.faults.size() == 2) {
    // Ring 0 goes first.
    const VmFaultReport& mm = b.sink.faults[0];
    const VmFaultReport& gfx = b.sink.faults[1];
    CHECK(mm.hub == Hub::kMm && mm.fault.address == (0x777ull << 12) && mm.fault.write && mm.fault.vmid == 5 && mm.fault.mmhub);
    CHECK(mm.status.cid == 16 && StringView(mm.status.client) == StringView("LSDMA") && mm.fault.cam_index == 2);
    CHECK(gfx.hub == Hub::kGfx && gfx.fault.address == ((0x12345ull << 12) | (3ull << 44)) && gfx.fault.read && gfx.fault.vmid == 3);
    CHECK(gfx.status.cid == 5 && gfx.status.write && gfx.fault.has_cam_index && gfx.fault.cam_index == 0x155);
  }
  CHECK((gpu.regs.peek(gpu.at(reg::kGcvmL2ProtectionFaultCntl)) & 1) == 1 && (gpu.regs.peek(gpu.at(reg::kMmvmL2ProtectionFaultCntl)) & 1) == 1);
  // The read pointers went back to the device through the doorbells.
  CHECK(b.doorbells.peek(doorbell::byte_offset(doorbell::kIhRing0)) == b.ih.ring(0)->read_pointer());
  CHECK(b.doorbells.peek(doorbell::byte_offset(doorbell::kIhRing1)) == b.ih.ring(1)->read_pointer() && b.ih.ring(1)->read_pointer() == 32);
}

void test_line() {
  Bench b;
  CHECK(b.ih.init(b.config(), b.sink) == IhStatus::kOk);
  drivertest::FakeInterruptLines lines;
  lines.refuse_attach = true;
  CHECK(!b.ih.attach(lines, 40));
  lines.refuse_attach = false;
  CHECK(b.ih.attach(lines, 40));
  b.push(0, ih_client::kGrbmCp, ih_source::kCpEndOfPipe, 0, 1);
  CHECK(lines.raise(40));
  // The deferred work runs it (its thread or pump()).
  for (int i = 0; i < 2000 && b.sink.eop.empty(); ++i) {
    (void)b.ih.pump();
    if (b.sink.eop.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(b.sink.eop.size() == 1);
  // Nothing pending: the routine does not claim the interrupt.
  CHECK(!lines.raise(40));
  b.ih.shutdown(&lines);
  CHECK(!lines.raise(40) && b.arena.live_device_allocations() == 0);
}

void test_clock_gating() {
  FakeNavi4xGpu gpu;
  gpu.regs.poke(gpu.at(reg::kIhClkCtrl), 0xFFFFFFFFu);
  set_ih_clock_gating(gpu.mmio, true);
  const uint32_t overrides = reg::kIhClkCtrl_DbusMuxClkSoftOverride.mask() | reg::kIhClkCtrl_OsssysShareClkSoftOverride.mask() |
                             reg::kIhClkCtrl_LimitSmnClkSoftOverride.mask() | reg::kIhClkCtrl_DynClkSoftOverride.mask() |
                             reg::kIhClkCtrl_RegClkSoftOverride.mask();
  CHECK(__builtin_popcount(overrides) == 5);
  CHECK(gpu.regs.peek(gpu.at(reg::kIhClkCtrl)) == (0xFFFFFFFFu & ~overrides));
  gpu.regs.clear_log();
  set_ih_clock_gating(gpu.mmio, true);
  CHECK(gpu.regs.writes().empty());
  set_ih_clock_gating(gpu.mmio, false);
  CHECK(gpu.regs.peek(gpu.at(reg::kIhClkCtrl)) == 0xFFFFFFFFu);
}

}  // namespace

int main() {
  test_classify();
  test_init();
  test_init_failures();
  test_delivery();
  test_line();
  test_clock_gating();
  if (g_failed) {
    printf("AmdNavi4xInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xInterruptsTest: all passed\n");
  return 0;
}
