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

// Host test of the Navi 1x interrupt handler (Navi1x.md section 14) against the unit's register model: the exact register sequence of the
// 14.2 bring-up for a GPU-virtual-address ring with doorbells and MSI, and for a bus-address ring with direct loading and no doorbell; the
// protected IH_RB_CNTL path of a virtual function and its refusal at every write; bus mastering failing; a ring that is not ring 0 or has the
// wrong doorbell; a dead device; disabling; IH clock gating with write-on-change; servicing through amd_core's ring with the doorbell and
// the overflow pulse on the Navi registers; the classification of every client and source of 14.1/14.4; the source table; and the CP and
// SDMA source enables. Every IH_RB_CNTL value is worked out by hand from the document's field positions.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"

using namespace hardware::amd_navi1x;
using hardware::amd_core::AmdCoreIhRing;
using hardware::amd_core::AmdCoreIrqTable;
using hardware::amd_core::AmdCoreWriteback;
using hardware::amd_core::IvEntry;
using navi1xtest::FakeAmdNavi1xDevice;
namespace o = reg::osssys;
namespace n = reg::nbio;
namespace g = reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWritebackGpu = 0x80000000ull;
constexpr uint64_t kRingGpu = 0x0000123456789A00ull;
constexpr uint64_t kDummyPage = 0x0000000ABCDEF000ull;

struct BusMaster final : IAmdNavi1xBusMaster {
  bool ok = true;
  int calls = 0;
  uint64_t writes_before = 0;
  drivertest::RegisterModel* bar = nullptr;
  bool enable_bus_mastering() override {
    ++calls;
    writes_before = bar->write_count();
    return ok;
  }
};

// The PSP programs the register for the virtual function (the BAR then reads the value back, as on the machine).
struct Psp final : IAmdNavi1xIhProtectedWrite {
  std::vector<uint32_t> values;
  int refuse_at = -1;   // the call index (0-based) that fails
  drivertest::RegisterModel* bar = nullptr;
  bool write_ih_rb_cntl(uint32_t value) override {
    if (static_cast<int>(values.size()) == refuse_at) return false;
    values.push_back(value);
    if (bar != nullptr) bar->poke(o::kIhRbCntl, value);
    return true;
  }
};

// A device, write-back pages, a doorbell BAR and IH ring 0.
struct Rig {
  explicit Rig(bool bus_address = false, bool doorbell = true, uint32_t ring_bytes = kIhRingBytes, bool vf = false)
      : wb_memory(AmdCoreWriteback::kWords, 0),
        writeback(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWritebackGpu),
        doorbells("doorbells", doorbell::kApertureBytes),
        ring_memory(ring_bytes / 4 + 2, 0),
        ring(ih_ring_config(bus_address, doorbell, vf, false), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()),
             kRingGpu, writeback, d.mmio, &doorbells) {
    bus.bar = &d.bar;
    bytes = ring_bytes;
  }
  [[nodiscard]] bool ready() { return ring.init(bytes) == hardware::amd_core::IhError::kNone; }

  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  AmdCoreWriteback writeback;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  AmdCoreIhRing ring;
  BusMaster bus;
  uint32_t bytes = 0;
};

using W = drivertest::RegisterModel::Write;

void test_bringup_gpu_va() {
  Rig r;
  CHECK(r.ready());
  r.d.bar.poke(o::kIhRbCntl, 0x000E0001u);          // firmware left the ring on (RB_ENABLE, ENABLE_INTR) with MC_SWAP = 3
  r.d.bar.poke(n::kInterruptCntl, 0x0000000Bu);     // IH_DUMMY_RD_OVERRIDE, IH_DUMMY_RD_EN, IH_REQ_NONSNOOP_EN
  AmdNavi1xIh ih(r.d.gc, r.ring);
  IhSetup setup;
  setup.dummy_page = kDummyPage;
  CHECK(ih.init(setup, r.bus) == IhStatus::kOk);
  CHECK(ih.enabled());
  // Step 4: MC_SPACE 4, WPTR_OVERFLOW_CLEAR, WPTR_OVERFLOW_ENABLE, RB_SIZE 16 (256 KiB / 4 = 2^16), WPTR_WRITEBACK_ENABLE, MC_SNOOP,
  // RPTR_REARM (MSI), MC_SWAP kept: 0x80000000 | 0x40000000 | 0x00200000 | 0x00100000 | 0x000C0000 | 0x00010000 | 0x100 | 0x20.
  constexpr uint32_t kStep4 = 0xC03D0120u;
  // Step 10: | RB_ENABLE | RB_GPU_TS_ENABLE, then the 0-1-0 edge, the last with ENABLE_INTR.
  constexpr uint32_t kOn = kStep4 | 0x81u;
  CHECK(r.d.bar.wrote_exactly({
      {o::kIhRbCntl, 0x000C0000u}, {o::kIhRbRptr, 0}, {o::kIhRbWptr, 0},                        // step 1
      {n::kInterruptCntl2, 0x0ABCDEF0u}, {n::kInterruptCntl, 0x00000002u},                     // step 2
      {o::kIhRbBase, 0x3456789Au}, {o::kIhRbBaseHi, 0x12u},                                    // step 3
      {o::kIhRbCntl, kStep4},                                                                  // step 4
      {o::kIhRbWptrAddrLo, 0x80000000u}, {o::kIhRbWptrAddrHi, 0},                              // step 5: write-back slot 0
      {o::kIhRbWptr, 0}, {o::kIhRbRptr, 0},                                                    // step 6
      {o::kIhDoorbellRptr, 0x100002F0u},                                                       // step 7: slot 0x178 * 2, ENABLE
      {n::kBifIhDoorbellRange, 0x00020BC0u},                                                   // step 8: OFFSET 0x2F0 [11:2], SIZE 2
      {o::kIhRbCntl, kOn & ~0x80000000u}, {o::kIhRbCntl, kOn}, {o::kIhRbCntl, (kOn & ~0x80000000u) | 0x00020000u},   // step 10
  }));
  CHECK(r.bus.calls == 1 && r.bus.writes_before == 14);   // bus mastering after step 8, before step 10
  CHECK(r.d.bar.violations().empty());
  CHECK(ih.ring_control(0, 4096, true, false) == (0x80000000u | 0x10000000u | 0x00100000u | 0x00010000u | 0x100u | (10u << 1)));
}

void test_bringup_bus_address() {
  Rig r(true, false, 4096);
  CHECK(r.ready());
  AmdNavi1xIh ih(r.d.gc, r.ring);
  IhSetup setup;
  setup.msi = false;
  setup.direct_firmware_load = true;
  CHECK(ih.init(setup, r.bus) == IhStatus::kOk);
  // MC_SPACE 1, RB_SIZE 10 (4 KiB / 4 = 2^10), no RPTR_REARM.
  constexpr uint32_t kStep4 = 0x80000000u | 0x10000000u | 0x00100000u | 0x00010000u | 0x100u | 0x14u;
  CHECK(r.d.bar.writes_to(o::kIhRbCntl) ==
        std::vector<uint64_t>({0, kStep4, (kStep4 | 0x81u) & ~0x80000000u, kStep4 | 0x81u, ((kStep4 | 0x81u) & ~0x80000000u) | 0x20000u}));
  CHECK(r.d.bar.wrote_in_order({{o::kIhRbCntl, kStep4}, {o::kIhChicken, 0x10u}, {o::kIhRbWptrAddrLo, 0x56789A00u + 4096}}));
  CHECK(r.d.bar.writes_to(o::kIhRbWptrAddrHi) == std::vector<uint64_t>({0x1234u}));   // the pointer copy after the ring, high & 0xFFFF
  CHECK(r.d.bar.writes_to(o::kIhDoorbellRptr) == std::vector<uint64_t>({0}));
  CHECK(r.d.bar.writes_to(n::kBifIhDoorbellRange) == std::vector<uint64_t>({0x0BC0u}));   // SIZE 0: the range off
  // A GPU-VA ring with direct loading and a bus-address ring with PSP loading leave IH_CHICKEN alone.
  Rig va;
  CHECK(va.ready());
  AmdNavi1xIh ih_va(va.d.gc, va.ring);
  CHECK(ih_va.init(setup, va.bus) == IhStatus::kOk && va.d.bar.writes_to(o::kIhChicken).empty());
  Rig psp(true, true);
  CHECK(psp.ready());
  AmdNavi1xIh ih_psp(psp.d.gc, psp.ring);
  CHECK(ih_psp.init(IhSetup{}, psp.bus) == IhStatus::kOk && psp.d.bar.writes_to(o::kIhChicken).empty());
  CHECK(ih_uses_bus_address(false, false) && !ih_uses_bus_address(true, false) && !ih_uses_bus_address(false, true));
}

void test_protected_path() {
  Rig r(false, true, kIhRingBytes, true);
  CHECK(r.ready());
  Psp psp;
  psp.bar = &r.d.bar;
  AmdNavi1xIh ih(r.d.gc, r.ring, &psp);
  CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kOk);
  CHECK(r.d.bar.writes_to(o::kIhRbCntl).empty());   // every IH_RB_CNTL write went through the PSP
  constexpr uint32_t kStep4 = 0xC0310120u;          // as the GPU-VA case without MC_SWAP
  CHECK(psp.values == std::vector<uint32_t>({0, kStep4, 0x403101A1u, 0xC03101A1u, 0x403301A1u}));
  CHECK(r.d.bar.writes_to(o::kIhRbRptr) == std::vector<uint64_t>({0, 0}));
  // The PSP refuses each of the five writes in turn: the bring-up stops, the ring stays off, and after a refusal past step 1 the unit tries
  // to switch it off through the same path.
  for (int at = 0; at < 5; ++at) {
    Rig f(false, true, kIhRingBytes, true);
    CHECK(f.ready());
    Psp refusing;
    refusing.refuse_at = at;
    AmdNavi1xIh failing(f.d.gc, f.ring, &refusing);
    CHECK(failing.init(IhSetup{}, f.bus) == IhStatus::kProtectedWrite);
    CHECK(!failing.enabled() && failing.process(AmdCoreIrqTable{}) == 0);
    CHECK(f.bus.calls == (at >= 2 ? 1 : 0));
    CHECK(static_cast<int>(refusing.values.size()) == at);   // nothing after the refused write got through
  }
}

void test_failures() {
  {
    Rig r;
    CHECK(r.ready());
    r.bus.ok = false;
    AmdNavi1xIh ih(r.d.gc, r.ring);
    CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kBusMaster);
    CHECK(!ih.enabled() && !ih.pending());
    const std::vector<uint64_t> cntl = r.d.bar.writes_to(o::kIhRbCntl);
    CHECK(cntl.size() == 3 && (cntl.back() & 0x20001u) == 0 && (cntl.back() & 0x80u) != 0);   // left off, timestamps kept
    CHECK(r.d.bar.peek(o::kIhRbRptr) == 0 && r.d.bar.peek(o::kIhRbWptr) == 0);
  }
  {
    Rig r;   // not initialized: no size
    AmdNavi1xIh ih(r.d.gc, r.ring);
    CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kBadRing && r.d.bar.write_count() == 0);
  }
  {
    Rig r;
    hardware::amd_core::IhRingConfig config = ih_ring_config(false, true, false, false);
    config.doorbell_slot = 0x2F2;   // not the IH doorbell of 4.1
    AmdCoreIhRing wrong(config, ArrayView<uint32_t>(r.ring_memory.data(), r.ring_memory.size()), kRingGpu, r.writeback, r.d.mmio,
                        &r.doorbells);
    CHECK(wrong.init(kIhRingBytes) == hardware::amd_core::IhError::kNone);
    AmdNavi1xIh ih(r.d.gc, wrong);
    CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kBadRing && r.d.bar.write_count() == 0);
    config.doorbell_slot = doorbell::slot(doorbell::kIh);
    config.index = 1;
    AmdCoreIhRing ring1(config, ArrayView<uint32_t>(r.ring_memory.data(), r.ring_memory.size()), kRingGpu, r.writeback, r.d.mmio,
                        &r.doorbells);
    CHECK(ring1.init(kIhRingBytes) == hardware::amd_core::IhError::kNone);
    AmdNavi1xIh ih1(r.d.gc, ring1);
    CHECK(ih1.init(IhSetup{}, r.bus) == IhStatus::kBadRing && r.d.bar.write_count() == 0);
  }
  {
    Rig r;
    CHECK(r.ready());
    r.d.bar.set_dead(true);
    AmdNavi1xIh ih(r.d.gc, r.ring);
    CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kDeviceLost && r.d.bar.write_count() == 0 && r.bus.calls == 0);
  }
}

void test_disable_and_gating() {
  Rig r;
  CHECK(r.ready());
  AmdNavi1xIh ih(r.d.gc, r.ring);
  CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kOk);
  const uint64_t from = r.d.bar.write_count();
  CHECK(ih.disable());
  CHECK(!ih.enabled());
  // The enabled value 0x403301A1 without RB_ENABLE and ENABLE_INTR, RB_GPU_TS_ENABLE kept.
  CHECK(r.d.bar.wrote_exactly({{o::kIhRbCntl, 0x403101A0u}, {o::kIhRbRptr, 0}, {o::kIhRbWptr, 0}}, from));
  r.d.bar.poke(o::kIhClkCtrl, 0xFC000000u);   // all six soft overrides set
  ih.clock_gating(true);
  CHECK(r.d.bar.peek(o::kIhClkCtrl) == 0x04000000u);   // IH_BUFFER_MEM_CLK_SOFT_OVERRIDE (26) is not one of the five
  const uint64_t count = r.d.bar.write_count();
  ih.clock_gating(true);
  CHECK(r.d.bar.write_count() == count);   // no change, no write
  ih.clock_gating(false);
  CHECK(r.d.bar.peek(o::kIhClkCtrl) == 0xFC000000u);
}

struct Seen {
  std::vector<IhClassified> events;
};
void on_interrupt(void* context, const IvEntry& iv) { static_cast<Seen*>(context)->events.push_back(classify_interrupt(iv)); }

void put_iv(std::vector<uint32_t>& ring, uint32_t at_bytes, uint8_t client, uint8_t source, uint8_t ring_id, bool mmhub = false) {
  ring[at_bytes / 4] = uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16 | (mmhub ? 1u << 31 : 0);
  for (uint32_t i = 1; i < 8; ++i) ring[at_bytes / 4 + i] = i;
}

void test_servicing() {
  Rig r(false, true, 4096);
  CHECK(r.ready());
  AmdNavi1xIh ih(r.d.gc, r.ring);
  AmdCoreIrqTable table;
  Seen seen;
  CHECK(add_core_sources(table, &on_interrupt, &seen, 2, false));
  table.seal();
  CHECK(ih.process(table) == 0);   // not enabled yet
  CHECK(ih.init(IhSetup{}, r.bus) == IhStatus::kOk);
  put_iv(r.ring_memory, 0, ih_client::kGrbmCp, ih_source::kCpEndOfPipe, 0x15);   // ME 1, pipe 1, queue 1
  put_iv(r.ring_memory, 32, ih_client::kSdma1, ih_source::kSdmaTrap, 0);
  put_iv(r.ring_memory, 64, ih_client::kThm, 1, 0);                                 // not in the table: unhandled
  r.writeback.write(0, 96);   // the write-pointer copy (slot 0)
  CHECK(ih.pending());
  CHECK(ih.process(table) == 3);
  CHECK(seen.events.size() == 2);
  CHECK(seen.events[0].event == IhEvent::kCpEndOfPipe && seen.events[0].queue.me == 1 && seen.events[0].queue.pipe == 1 &&
        seen.events[0].queue.queue == 1);
  CHECK(seen.events[1].event == IhEvent::kSdmaTrap && seen.events[1].instance == 1 && seen.events[1].queue.queue == 0);
  CHECK(r.ring.unhandled() == 1);
  CHECK(r.doorbells.writes_to(doorbell::slot(doorbell::kIh) * 4) == std::vector<uint64_t>({96}));   // 14.3 step 3
  CHECK(r.writeback.read(8) == 96);                                                               // the read-pointer copy
  CHECK(!ih.pending());
  // 14.3 step 1: the copy says overflow and so does the register (the ring filled up to 160): the read pointer moves to 160 + 32, the
  // oldest entry still intact, WPTR_OVERFLOW_CLEAR is pulsed (the model then clears the overflow), and the whole ring is handled.
  const uint64_t from = r.d.bar.writes_to(o::kIhRbCntl).size();
  r.d.bar.define(o::kIhRbCntl).on_write([&r](uint64_t value) {
    if ((value & 0x80000000u) != 0) {
      r.d.bar.poke(o::kIhRbWptr, 160);
      r.writeback.write(0, 160);
    }
  });
  r.writeback.write(0, 96 | 1);
  r.d.bar.poke(o::kIhRbWptr, 160 | 1);
  put_iv(r.ring_memory, 192, ih_client::kGrbmCp, ih_source::kCpBadOpcode, 0);
  seen.events.clear();
  CHECK(ih.process(table) == 4096 / 32 - 1);   // from 192 round to 160
  const std::vector<uint64_t> cntl = r.d.bar.writes_to(o::kIhRbCntl);
  CHECK(cntl.size() == from + 2 && (cntl[from] & 0x80000000u) != 0 && (cntl[from + 1] & 0x80000000u) == 0);
  CHECK(r.ring.overflows() == 1 && r.ring.read_pointer() == 160);
  CHECK(!seen.events.empty() && seen.events[0].event == IhEvent::kCpBadOpcode);
}

void test_classification() {
  struct Case {
    uint8_t client, source;
    IhEvent event;
  };
  static constexpr Case kCases[] = {
      {ih_client::kGrbmCp, 181, IhEvent::kCpEndOfPipe},          {ih_client::kGrbmCp, 183, IhEvent::kCpBadOpcode},
      {ih_client::kGrbmCp, 184, IhEvent::kCpPrivilegedRegister}, {ih_client::kGrbmCp, 185, IhEvent::kCpPrivilegedInstruction},
      {ih_client::kGrbmCp, 177, IhEvent::kCpGeneric},            {ih_client::kGrbmCp, 178, IhEvent::kKiqFence},
      {ih_client::kGrbmCp, 197, IhEvent::kCpEccError},           {ih_client::kGrbmCp, 201, IhEvent::kCpFatalError},
      {ih_client::kGrbmCp, 182, IhEvent::kOther},                {ih_client::kSdma0, 224, IhEvent::kSdmaTrap},
      {ih_client::kSdma0, 227, IhEvent::kOther},                 {ih_client::kSdma0, 241, IhEvent::kOther},
      {ih_client::kSdma0, 248, IhEvent::kOther},                 {ih_client::kSdma0, 216, IhEvent::kOther},
      {ih_client::kSdma0, 0, IhEvent::kOther},                   {ih_client::kVmc, 0, IhEvent::kVmFault},
      {ih_client::kUtcl2, 0, IhEvent::kVmFault},                 {ih_client::kVmc, 1, IhEvent::kOther},
      {ih_client::kThm, 0, IhEvent::kThermal},                   {ih_client::kDce, 0, IhEvent::kDisplay},
      {ih_client::kVcn, 0, IhEvent::kVideo},                     {ih_client::kMp1, 0, IhEvent::kSmu},
      {ih_client::kBif, 135, IhEvent::kMailboxReceived},         {ih_client::kBif, 138, IhEvent::kMailboxAcknowledged},
      {ih_client::kBif, 136, IhEvent::kOther},                   {ih_client::kRlc, 0, IhEvent::kOther},
      {ih_client::kMp0, 0, IhEvent::kOther},                     {0xFF, 181, IhEvent::kOther},
  };
  for (const Case& c : kCases) {
    IvEntry iv;
    iv.client = c.client;
    iv.source = c.source;
    CHECK(classify_interrupt(iv).event == c.event);
    if (classify_interrupt(iv).event != c.event) printf("  client 0x%02x source %u\n", c.client, c.source);
  }
  // Every SDMA 5.0 error source of 14.4.
  static constexpr uint8_t kErrors[] = {217, 218, 219, 220, 221, 222, 223, 225, 226, 228, 240, 242, 243, 244, 245, 246, 247};
  for (const uint8_t s : kErrors) {
    IvEntry iv;
    iv.client = ih_client::kSdma1;
    iv.source = s;
    iv.ring_id = 3;
    const IhClassified c = classify_interrupt(iv);
    CHECK(c.event == IhEvent::kSdmaError && c.source == s && c.instance == 1 && c.queue.queue == 3);
  }
  IvEntry fault;
  fault.client = ih_client::kVmc;
  fault.vmid_mmhub = true;
  CHECK(classify_interrupt(fault).instance == 1);
  fault.vmid_mmhub = false;
  CHECK(classify_interrupt(fault).instance == 0);
  IvEntry eop;
  eop.client = ih_client::kGrbmCp;
  eop.source = ih_source::kCpEndOfPipe;
  eop.ring_id = 0x7B;   // queue 7, ME 2, pipe 3
  const IhClassified c = classify_interrupt(eop);
  CHECK(c.queue.me == 2 && c.queue.pipe == 3 && c.queue.queue == 7);
}

void test_source_table() {
  {
    AmdCoreIrqTable table;
    CHECK(add_core_sources(table, &on_interrupt, nullptr, 2, false) && table.size() == 12);
    AmdCoreIrqTable vf;
    CHECK(add_core_sources(vf, &on_interrupt, nullptr, 1, true) && vf.size() == 13);
    AmdCoreIrqTable none;
    CHECK(!add_core_sources(none, nullptr, nullptr, 2, false) && none.size() == 0);
    CHECK(!add_core_sources(none, &on_interrupt, nullptr, 3, false) && none.size() == 0);
    none.seal();
    CHECK(!add_core_sources(none, &on_interrupt, nullptr, 2, false) && none.size() == 0);
  }
  AmdCoreIrqTable full;
  for (uint32_t i = 0; i < AmdCoreIrqTable::kMaxHandlers - 5; ++i) CHECK(full.add(0x30, static_cast<uint8_t>(i), &on_interrupt, nullptr));
  CHECK(!add_core_sources(full, &on_interrupt, nullptr, 2, false));
  // Dispatch reaches the handler for each pair added.
  AmdCoreIrqTable table;
  Seen seen;
  CHECK(add_core_sources(table, &on_interrupt, &seen, 2, true));
  table.seal();
  const uint8_t pairs[][2] = {{ih_client::kGrbmCp, 177}, {ih_client::kGrbmCp, 201}, {ih_client::kSdma0, 224}, {ih_client::kSdma1, 224},
                              {ih_client::kVmc, 0},      {ih_client::kUtcl2, 0},     {ih_client::kBif, 135},   {ih_client::kBif, 138}};
  for (const auto& p : pairs) {
    IvEntry iv;
    iv.client = p[0];
    iv.source = p[1];
    CHECK(table.dispatch(iv));
  }
  IvEntry other;
  other.client = ih_client::kSdma0;
  other.source = ih_source::kSdmaPageFault;   // declared, attached to nothing (as the reference)
  CHECK(!table.dispatch(other));
  CHECK(seen.events.size() == 8);
}

void test_enables() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(g::kCpIntCntlRing0, 0x00000100u);
  CHECK(set_gfx_interrupt(d.gc, 0, CpInterrupt::kEndOfPipe, true));
  CHECK(d.bar.peek(g::kCpIntCntlRing0) == 0x04000100u);
  CHECK(set_gfx_interrupt(d.gc, 0, CpInterrupt::kPrivilegedInstruction, true) && set_gfx_interrupt(d.gc, 0, CpInterrupt::kBadOpcode, true));
  CHECK(d.bar.peek(g::kCpIntCntlRing0) == 0x05400100u);
  CHECK(set_gfx_interrupt(d.gc, 0, CpInterrupt::kEndOfPipe, false));
  CHECK(d.bar.peek(g::kCpIntCntlRing0) == 0x01400100u);
  CHECK(set_gfx_interrupt(d.gc, 1, CpInterrupt::kPrivilegedRegister, true) && d.bar.peek(g::kCpIntCntlRing1) == 0x00800000u);
  const uint64_t count = d.bar.write_count();
  CHECK(!set_gfx_interrupt(d.gc, 2, CpInterrupt::kEndOfPipe, true));
  CHECK(!set_compute_interrupt(d.gc, 0, CpInterrupt::kPrivilegedInstruction, true));   // no such enable on a compute pipe
  CHECK(!set_compute_interrupt(d.gc, 4, CpInterrupt::kEndOfPipe, true));
  CHECK(!set_kiq_interrupt(d.gc, 4, true));
  CHECK(!set_sdma_trap(d.gc, 2, true) && !set_sdma_trap_only(d.gc, 2));
  CHECK(d.bar.write_count() == count);   // refused requests write nothing
  CHECK(set_compute_interrupt(d.gc, 3, CpInterrupt::kEccError, true) && d.bar.peek(0x0C220) == 0x00004000u);
  CHECK(set_compute_interrupt(d.gc, 0, CpInterrupt::kGeneric0, true) && d.bar.peek(0x0C214) == 0x80000000u);
  CHECK(set_compute_interrupt(d.gc, 0, CpInterrupt::kGeneric1, true) && d.bar.peek(0x0C214) == 0xC0000000u);
  CHECK(set_kiq_interrupt(d.gc, 3, true));
  CHECK(d.bar.peek(0x0C220) == 0x20004000u && d.bar.peek(g::kCpcIntCntl) == 0x20000000u);
  CHECK(set_kiq_interrupt(d.gc, 3, false));
  CHECK(d.bar.peek(0x0C220) == 0x00004000u && d.bar.peek(g::kCpcIntCntl) == 0);
  // SDMA: engine 1 sits 0x600 dwords above engine 0.
  d.bar.poke(0x061F0, 0xFFFFFFFEu);
  CHECK(set_sdma_trap(d.gc, 1, true) && d.bar.peek(0x061F0) == 0xFFFFFFFFu && d.bar.peek(g::kSdma0Cntl) == 0);
  CHECK(set_sdma_trap(d.gc, 1, false) && d.bar.peek(0x061F0) == 0xFFFFFFFEu);
  d.bar.poke(g::kSdma0Cntl, 0xFFFFFFFEu);
  CHECK(set_sdma_trap_only(d.gc, 0) && d.bar.peek(g::kSdma0Cntl) == 0x8FFFFF7Bu);
  CHECK(cp_interrupt_bit(CpInterrupt::kGeneric2, true) == 1u << 29 && cp_interrupt_bit(CpInterrupt::kPrivilegedInstruction, false) == 1u << 22);
}

}  // namespace

int main() {
  test_bringup_gpu_va();
  test_bringup_bus_address();
  test_protected_path();
  test_failures();
  test_disable_and_gating();
  test_servicing();
  test_classification();
  test_source_table();
  test_enables();
  if (g_failed != 0) {
    printf("AmdNavi1xIhTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xIhTest: all passed\n");
  return 0;
}
