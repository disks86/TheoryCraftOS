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

// Host test of the A2xx GPU core (docs/Hardware/Qualcomm/AdrenoA2xx.md 6, 7, 10, 14, 15) on the GPU model of tests/FakeAdrenoA2xxGpu.hpp: the init
// sequence in exact order for A200, A220, A225 and MSM8960, the microcode upload and CP_ME_INIT payload, the legacy (unprotected) PM4, every init
// failure (no firmware, out of memory at each allocation, the CP not consuming, GUI_ACTIVE stuck), the Linux submission sequence with the three
// buffer kinds, fences through polling and through the interrupt routine, the refusals of submit(), the interrupt routine's MH, CP and RBBM paths, the
// hang check with recovery and resubmission, and suspend/resume.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA2xxGpu;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t B(uint32_t dword) { return uint64_t{dword} * 4; }

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0xA000u + i;
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return bytes;
}

struct Rig {
  DmaArena& arena;
  FakeAdrenoA2xxGpu gpu;
  FakeDriverTime time;
  std::vector<uint8_t> pm4, pfp;
  AdrenoA2xxFirmware firmware;
  AdrenoA2xxGpu core;
  explicit Rig(DmaArena& a, uint32_t pm4_version = 0x00220470u)
      : arena(a), pm4(image(1 + 3 * 8, 1, pm4_version)), pfp(image(1 + 10, 5, 0x00220471u)), firmware(a), core(gpu.model, time, a) {
    CHECK(firmware.adopt(ConstByteView(pm4.data(), pm4.size()), ConstByteView(pfp.data(), pfp.size())) == FirmwareError::None);
  }
};

ChipIdentity chip(uint32_t dt_id) { return *identify_device_tree(dt_id); }

// A command buffer in GPU memory: the words, mapped read-only.
struct Ib {
  driver::DmaBuffer memory;
  uint32_t address = 0;
  uint32_t dwords = 0;
  bool make(DmaArena& arena, AdrenoA2xxGpu& core, const std::vector<uint32_t>& words) {
    if (!memory.allocate(arena, words.size() * 4, 4096, driver::DmaZone::Below4G)) return false;
    for (size_t i = 0; i < words.size(); ++i)
      for (uint32_t k = 0; k < 4; ++k) memory.view()[i * 4 + k] = static_cast<uint8_t>(words[i] >> (8 * k));
    dwords = static_cast<uint32_t>(words.size());
    return core.address_space().map(memory.bus(), words.size() * 4, Access::Read, &address) == MapStatus::Done;
  }
  CommandBuffer buffer(BufferKind kind = BufferKind::Buffer) const { return CommandBuffer{address, dwords, kind}; }
  void release(AdrenoA2xxGpu& core) {
    if (address) (void)core.address_space().unmap(address);
    address = 0;
    memory.release();
  }
};
constexpr uint32_t pkt3(uint32_t opcode, uint32_t count) { return 0xC0000000u | (count - 1) << 16 | opcode << 8; }

void test_init_sequence(DmaArena& arena) {
  struct Case {
    uint32_t chip_id;
    Soc soc;
    bool a225, a20x;
    uint32_t edram;
    uint32_t override1, override2;
  };
  const Case cases[] = {
      {0x02000000u, Soc::Unknown, false, true, 4, 0, 0},
      {0x02020000u, Soc::Unknown, false, false, 5, 0, 0},
      {0x02020506u, Soc::Unknown, true, false, 5, 0, 0},
      {0x02020506u, Soc::Msm8960, true, false, 5, 0x200, 0x80},
  };
  for (const Case& c : cases) {
    Rig rig(arena);
    GpuOptions options;
    options.soc = c.soc;
    CHECK(rig.core.initialize(chip(c.chip_id), rig.firmware, options) == GpuError::None);
    CHECK(rig.core.ready());
    const uint32_t pt = rig.core.address_space().table().base();
    std::vector<RegisterModel::Write> want = {
        {B(reg::kCpMeCntl), 0x10000000u},
        {B(reg::kRbbmPmOverride1), 0xFFFFFFFEu},
        {B(reg::kRbbmPmOverride2), 0xFFFFFFFFu},
        {B(reg::kRbbmSoftReset), 0xFFFFFFFFu},
        {B(reg::kRbbmSoftReset), 0},
    };
    if (c.a225) want.push_back({B(reg::kSqFlowControl), 0x18000000u});
    const std::vector<RegisterModel::Write> middle = {
        {B(reg::kRbbmCntl), c.a20x ? 0xFFFFu : 0x4442u},
        {B(reg::kMhMmuMpuBase), 0},
        {B(reg::kMhMmuMpuEnd), 0xFFFFF000u},
        {B(reg::kMhMmuConfig), 0x01555551u},
        {B(reg::kMhMmuVaRange), 0x01000FFFu},
        {B(reg::kMhMmuPtBase), pt},
        {B(reg::kMhMmuTranError), pt + 262080u},
        {B(reg::kMhMmuInvalidate), 3},
        {B(reg::kMhArbiterConfig), 0x07C8E590u},
    };
    want.insert(want.end(), middle.begin(), middle.end());
    if (!c.a20x) want.push_back({B(reg::kMhClntIntfCtrlConfig1), 0x00032F07u});
    const std::vector<RegisterModel::Write> tail = {
        {B(reg::kSqVsProgram), 0},
        {B(reg::kSqPsProgram), 0},
        {B(reg::kRbbmPmOverride1), c.override1},
        {B(reg::kRbbmPmOverride2), c.override2},
        {B(reg::kRbbmDebug), 0x00080000u},
        {B(reg::kRbbmIntCntl), 1},
        {B(reg::kCpIntCntl), 0xCF800000u},
        {B(reg::kSqIntCntl), 0},
        {B(reg::kMhInterruptMask), 7},
        {B(reg::kRbEdramInfo), c.edram},
        {B(reg::kCpRbCntl), 0x0800020Cu},
        {B(reg::kCpRbBase), rig.core.ring_gpu_address()},
        {B(reg::kCpDebug), 0x02000000u},
        {B(reg::kCpMeRamWaddr), 0},
        {B(reg::kCpPfpUcodeAddr), 0},
        {B(reg::kCpQueueThresholds), 0x000C0804u},
        {B(reg::kCpMeCntl), 0},
        {B(reg::kCpRbWptr), rig.core.ring().committed()},
    };
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(rig.gpu.model.wrote_in_order(want));
    // The SQ_FLOW_CONTROL and CONFIG1 writes only where they belong.
    CHECK_EQ(rig.gpu.model.writes_to(B(reg::kSqFlowControl)).size(), c.a225 ? 1 : 0);
    CHECK_EQ(rig.gpu.model.writes_to(B(reg::kMhClntIntfCtrlConfig1)).size(), c.a20x ? 0 : 1);
    // The 30 ms reset hold.
    CHECK(rig.time.total_delay_us() >= 30'000);
    // The microcode: dwords 1.. of each file.
    CHECK_EQ(rig.gpu.me_words.size(), 24);
    CHECK_EQ(rig.gpu.me_words[0], 0x00220470u);
    CHECK_EQ(rig.gpu.pfp_words.size(), 10);
    // CP_ME_INIT (18 dwords) and protected mode.
    const std::vector<uint32_t> me_init = {0x3FF, 0, 0, 0, 0x80, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380,
                                           c.a225 ? 0x80000300u : 0x80000180u, 1, 0, 0, 0x200001F2u, 0, 0};
    CHECK(rig.gpu.me_init == me_init);
    CHECK(rig.gpu.protected_mode == std::vector<uint32_t>{1});
    CHECK_EQ(rig.gpu.rptr, rig.core.ring().committed());
    CHECK_EQ(rig.gpu.model.writes_to(B(reg::kCpRbWptr)).size(), 1);
    rig.core.shutdown();
    CHECK(!rig.core.ready());
    CHECK_EQ(rig.gpu.value_of(reg::kCpMeCntl), 0x10000000u);
    CHECK_EQ(rig.gpu.value_of(reg::kCpIntCntl), 0);
    rig.core.shutdown();   // twice is harmless
  }
  {
    // Legacy PM4 (word 1 = 0): dword 15 = 0, no CP_SET_PROTECTED_MODE.
    Rig rig(arena, 0);
    CHECK(rig.core.initialize(chip(0x02000000u), rig.firmware) == GpuError::None);
    CHECK(rig.gpu.me_init.size() == 18 && rig.gpu.me_init[15] == 0);
    CHECK(rig.gpu.protected_mode.empty());
  }
  {
    // TranslateFault mode for every client.
    Rig rig(arena);
    GpuOptions options;
    options.mmu_behaviour = ClientBehaviour::TranslateFault;
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware, options) == GpuError::None);
    CHECK_EQ(rig.gpu.value_of(reg::kMhMmuConfig), 0x02AAAAA1u);
  }
}

void test_init_failures(DmaArena& arena) {
  const uint64_t heap = arena.live_heap_allocations(), device = arena.live_device_allocations();
  {
    Rig rig(arena);
    AdrenoA2xxFirmware none(arena);
    CHECK(rig.core.initialize(chip(0x02020000u), none) == GpuError::NoFirmware);
    CHECK(!rig.core.ready());
    CHECK_EQ(rig.gpu.model.write_count(), 0);   // nothing touched
  }
  // Out of memory at every allocation: refused, nothing left allocated, the next try works.
  // (a first start and stop leaves the scratch stream's storage, which the GPU keeps for its lifetime; the counts are taken after it)
  for (uint32_t n = 0; n < 8; ++n) {
    Rig rig(arena);
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
    rig.core.shutdown();
    const uint64_t h = arena.live_heap_allocations(), d = arena.live_device_allocations();
    arena.fail_after(n);
    const GpuError error = rig.core.initialize(chip(0x02020000u), rig.firmware);
    arena.clear_failures();
    if (error == GpuError::None) {
      rig.core.shutdown();
    } else {
      CHECK(error == GpuError::OutOfMemory || error == GpuError::MmuMap);
      CHECK(!rig.core.ready());
    }
    CHECK(arena.live_heap_allocations() == h && arena.live_device_allocations() == d);
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  }
  {
    // The CP never reads the ring: CP_ME_INIT does not complete within 1000 ms.
    Rig rig(arena);
    rig.gpu.consume = false;
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::RingNotDrained);
    CHECK(!rig.core.ready());
    CHECK_EQ(rig.gpu.value_of(reg::kCpMeCntl), 0x10000000u);   // halted again
  }
  {
    Rig rig(arena);
    rig.gpu.busy = true;
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::Busy);
    CHECK(!rig.core.ready());
  }
  {
    // A dead GPU (all-ones RPTR): refused.
    Rig rig(arena);
    rig.gpu.model.set_dead(true);
    CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) != GpuError::None);
    CHECK(!rig.core.ready());
  }
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
}

void test_submit(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  uint64_t fence = 0;
  // Refusals before anything is written.
  CommandBuffer too_many[kMaxBuffersPerJob + 1] = {};
  CHECK(rig.core.submit(ArrayView<const CommandBuffer>(too_many, kMaxBuffersPerJob + 1), false, &fence) == GpuError::TooManyBuffers);
  const CommandBuffer bad[] = {{0x01000002u, 4, BufferKind::Buffer}};
  CHECK(rig.core.submit(bad, false, &fence) == GpuError::Stream);
  const CommandBuffer outside[] = {{0x00100000u, 4, BufferKind::Buffer}};
  CHECK(rig.core.submit(outside, false, &fence) == GpuError::Stream);
  const CommandBuffer empty[] = {{0x01000000u, 0, BufferKind::Buffer}};
  CHECK(rig.core.submit(empty, false, &fence) == GpuError::Stream);
  CHECK_EQ(rig.core.timeline().last_created(), 0);   // refused jobs take no number

  Ib main_ib, restore_ib, target_ib;
  const uint32_t marker = pkt3(0x10, 1);   // CP_NOP [x]
  CHECK(main_ib.make(arena, rig.core, {marker, 0x11111111u}));
  CHECK(restore_ib.make(arena, rig.core, {marker, 0x22222222u}));
  CHECK(target_ib.make(arena, rig.core, {marker, 0x33333333u}));
  const CommandBuffer job[] = {main_ib.buffer(), restore_ib.buffer(BufferKind::ContextRestore), target_ib.buffer(BufferKind::IbTarget)};
  rig.gpu.packets.clear();
  CHECK(rig.core.submit(job, false, &fence) == GpuError::None);
  CHECK_EQ(fence, 1);
  // The ring sequence of 10: IB_PFD + type 2 per executed buffer, SCRATCH_REG2, WAIT_FOR_IDLE, CACHE_FLUSH_TS, CP_INTERRUPT.
  std::vector<FakeAdrenoA2xxGpu::Packet> ring;
  for (const auto& p : rig.gpu.packets)
    if (!p.in_ib) ring.push_back(p);
  CHECK_EQ(ring.size(), 6);
  if (ring.size() == 6) {
    CHECK(ring[0].type == 3 && ring[0].opcode == 0x37 && ring[0].payload == std::vector<uint32_t>({main_ib.address, 2}));
    CHECK(ring[1].type == 2);
    CHECK(ring[2].type == 0 && ring[2].opcode == reg::kCpScratchReg2 && ring[2].payload == std::vector<uint32_t>{1});
    CHECK(ring[3].type == 3 && ring[3].opcode == 0x26 && ring[3].payload == std::vector<uint32_t>{0});
    CHECK(ring[4].type == 3 && ring[4].opcode == 0x46 && ring[4].payload == std::vector<uint32_t>({4, rig.core.fence_gpu_address(), 1}));
    CHECK(ring[5].type == 3 && ring[5].opcode == 0x40 && ring[5].payload == std::vector<uint32_t>{0x80000000u});
  }
  CHECK_EQ(rig.gpu.value_of(reg::kCpScratchReg2), 1);
  // Not retired until someone looks; polling (no line attached) retires it.
  CHECK_EQ(rig.core.jobs_in_flight(), 1);
  CHECK(rig.core.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.core.jobs_in_flight(), 0);
  // The poll ran the interrupt routine: RB_INT acknowledged.
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntStatus), 0);
  CHECK(rig.core.interrupt_counts().interrupts >= 1);
  // After a context switch the restore buffer runs too; the IB target never.
  rig.gpu.packets.clear();
  CHECK(rig.core.submit(job, true, &fence) == GpuError::None);
  CHECK_EQ(fence, 2);
  uint32_t calls = 0;
  for (const auto& p : rig.gpu.packets) calls += !p.in_ib && p.type == 3 && p.opcode == 0x37;
  CHECK_EQ(calls, 2);
  bool restore_called = false, target_called = false;
  for (const auto& p : rig.gpu.packets) {
    restore_called |= p.in_ib && p.payload == std::vector<uint32_t>{0x22222222u};
    target_called |= p.in_ib && p.payload == std::vector<uint32_t>{0x33333333u};
  }
  CHECK(restore_called && !target_called);
  // The interrupt routine retires through the work it signals (here: called by hand, then the completions).
  CHECK(rig.core.handle_interrupt());
  rig.core.process_completions();
  CHECK(rig.core.timeline().finished(2));
  CHECK(!rig.core.handle_interrupt());   // nothing pending: not ours
  // The queue limit: the CP stops consuming, so nothing completes.
  rig.gpu.consume = false;
  for (uint32_t i = 0; i < kMaxJobsInFlight; ++i) CHECK(rig.core.submit(job, false, &fence) == GpuError::None);
  CHECK(rig.core.submit(job, false, &fence) == GpuError::QueueFull);
  CHECK_EQ(rig.core.jobs_in_flight(), kMaxJobsInFlight);
  rig.gpu.consume = true;
  CHECK(rig.core.submit(ArrayView<const CommandBuffer>(), false, &fence) == GpuError::QueueFull);
  // Shutdown fails what is left.
  const uint64_t last = rig.core.timeline().last_created();
  main_ib.release(rig.core);
  restore_ib.release(rig.core);
  target_ib.release(rig.core);
  rig.core.shutdown();
  CHECK(rig.core.timeline().wait(last, 0) == driver::FenceStatus::Failed);
  CHECK(rig.core.submit(job, false, &fence) == GpuError::NotReady);
}

void test_interrupts(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  // MH page fault.
  rig.gpu.model.poke(B(reg::kMhMmuPageFault), 0x01234F72u);
  rig.gpu.raise_mh(4);
  CHECK(rig.core.handle_interrupt());
  InterruptCounts c = rig.core.interrupt_counts();
  CHECK_EQ(c.page_faults, 1);
  CHECK_EQ(c.last_page_fault, 0x01234F72u);
  CHECK_EQ(decode_page_fault(c.last_page_fault).address, 0x01234000u);
  CHECK_EQ(rig.gpu.value_of(reg::kMhInterruptStatus), 0);
  // AXI read error: MH_AXI_ERROR, then the 44/45 debug reads.
  rig.gpu.model.poke(B(kMhAxiError), 0xABCD);
  rig.gpu.axi_virtual = 0x01005000u;
  rig.gpu.axi_physical = 0x80005000u;
  rig.gpu.raise_mh(1);
  rig.gpu.model.clear_log();
  CHECK(rig.core.handle_interrupt());
  c = rig.core.interrupt_counts();
  CHECK_EQ(c.axi_errors, 1);
  CHECK_EQ(c.last_axi_error, 0xABCD);
  CHECK_EQ(c.last_axi_virtual, 0x01005000u);
  CHECK_EQ(c.last_axi_physical, 0x80005000u);
  CHECK(rig.gpu.model.wrote_in_order({{B(kMhDebugCtrl), 44}, {B(kMhDebugCtrl), 45}, {B(reg::kMhInterruptClear), 1}}));
  // CP status reading 0 at first: re-read until it shows.
  rig.gpu.raise_cp(0x80000000u);
  rig.gpu.model.define(B(reg::kCpIntStatus)).script({0, 0, 0});
  CHECK(rig.core.handle_interrupt());
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntStatus), 0);
  CHECK_EQ(rig.core.interrupt_counts().cp_empty_status, 0);
  // Stays 0 through all ten re-reads: nothing acknowledged.
  rig.gpu.raise_cp(0x80000000u);
  rig.gpu.model.define(B(reg::kCpIntStatus)).script({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  rig.gpu.model.clear_log();
  CHECK(rig.core.handle_interrupt());
  CHECK_EQ(rig.core.interrupt_counts().cp_empty_status, 1);
  CHECK(rig.gpu.model.writes_to(B(reg::kCpIntAck)).empty());
  CHECK_EQ(rig.gpu.model.read_count(B(reg::kCpIntStatus)), 11);
  (void)rig.core.handle_interrupt();   // now it reads the real value and acknowledges
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntStatus), 0);
  // Only the known bits are acknowledged.
  rig.gpu.raise_cp(0x80000000u | (1u << 19));
  rig.gpu.model.clear_log();
  CHECK(rig.core.handle_interrupt());
  CHECK(rig.gpu.model.writes_to(B(reg::kCpIntAck)) == std::vector<uint64_t>{0x80000000u});
  rig.gpu.model.poke(B(reg::kCpIntStatus), 0);
  // RDERR: the harmless CPU read of CP_INT_STATUS is not counted, another is.
  rig.gpu.model.poke(B(reg::kRbbmReadError), 0xC0000000u | (reg::kCpIntStatus << 2));
  rig.gpu.raise_rbbm(1);
  CHECK(rig.core.handle_interrupt());
  CHECK_EQ(rig.core.interrupt_counts().read_errors, 0);
  rig.gpu.model.poke(B(reg::kRbbmReadError), 0x80000000u | (0x1234u << 2));
  rig.gpu.raise_rbbm(1);
  CHECK(rig.core.handle_interrupt());
  c = rig.core.interrupt_counts();
  CHECK_EQ(c.read_errors, 1);
  CHECK_EQ(decode_read_error(c.last_read_error).dword, 0x1234);
  CHECK(!decode_read_error(c.last_read_error).from_cpu);
  CHECK_EQ(rig.gpu.value_of(reg::kRbbmIntStatus), 0);
  // A fatal CP cause masks every interrupt.
  rig.gpu.raise_cp(1u << 24);
  CHECK(rig.core.handle_interrupt());
  CHECK(rig.core.fatal_error_seen());
  CHECK_EQ(rig.core.interrupt_counts().cp_fatal, 1);
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntCntl), 0);
  CHECK_EQ(rig.gpu.value_of(reg::kRbbmIntCntl), 0);
  CHECK_EQ(rig.gpu.value_of(reg::kMhInterruptMask), 0);
  // The hang check sees it and recovers (no jobs: nothing to fail) on the next submit's wait.
}

void test_hang_and_recovery(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  Ib good, hang;
  CHECK(good.make(arena, rig.core, {pkt3(0x10, 1), 0x11111111u}));
  CHECK(hang.make(arena, rig.core, {pkt3(0x10, 1), FakeAdrenoA2xxGpu::kHangMarker}));
  const CommandBuffer good_job[] = {good.buffer()};
  const CommandBuffer hang_job[] = {hang.buffer()};
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(rig.core.submit(good_job, false, &f1) == GpuError::None);
  CHECK(rig.core.submit(hang_job, false, &f2) == GpuError::None);
  CHECK(rig.core.submit(good_job, false, &f3) == GpuError::None);
  CHECK(rig.gpu.hung);
  // The check every 250 ms: the first tick retires job 1 and sees fence progress, then the IB pointers stand still: hang, recovery.
  CHECK(rig.core.wait(f3, 5'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.core.recoveries(), 1);
  CHECK(rig.core.timeline().wait(f1, 0) == driver::FenceStatus::Done);
  CHECK(rig.core.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
  CHECK_EQ(rig.core.last_hang().failed_fence, f2);
  CHECK_EQ(rig.core.last_hang().ib[0], hang.address);
  // Soft reset 1 / read / 0, then the full init (0xffffffff) again.
  CHECK(rig.gpu.resets == std::vector<uint32_t>({0xFFFFFFFFu, 1u, 0xFFFFFFFFu}));
  // The later job ran again after the init and completes; the fence word continues from the failed job.
  uint64_t f4 = 0;
  CHECK(rig.core.submit(good_job, false, &f4) == GpuError::None);
  CHECK(rig.core.wait(f4, 1'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.core.recoveries(), 1);
  // A GPU that does not come back after recovery is lost: every job fails, submit refuses.
  CHECK(rig.core.submit(hang_job, false, &f1) == GpuError::None);
  CHECK(rig.core.submit(good_job, false, &f2) == GpuError::None);
  rig.gpu.consume = false;   // the init's CP_ME_INIT will not complete
  CHECK(rig.core.wait(f2, 5'000'000) == driver::FenceStatus::Failed);
  CHECK(!rig.core.recover());
  CHECK(rig.core.submit(good_job, false, &f3) == GpuError::NotReady);
  good.release(rig.core);
  hang.release(rig.core);
}

void test_fatal_recovery(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020506u), rig.firmware) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, rig.core, {pkt3(0x10, 1), 0x11111111u}));
  const CommandBuffer job[] = {ib.buffer()};
  rig.gpu.consume = false;
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  rig.gpu.raise_cp(1u << 25);   // PROTECTED_MODE_ERROR
  CHECK(rig.core.handle_interrupt());
  rig.gpu.consume = true;
  // The hang check does not wait for retries after a fatal error.
  CHECK(rig.core.hang_check() == HangVerdict::Hung);
  CHECK(rig.core.timeline().wait(f, 0) == driver::FenceStatus::Failed);
  CHECK(!rig.core.fatal_error_seen());
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntCntl), 0xCF800000u);   // enabled again by the init
  ib.release(rig.core);
}

void test_suspend_resume(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, rig.core, {pkt3(0x10, 1), 0x11111111u}));
  const CommandBuffer job[] = {ib.buffer()};
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  CHECK(rig.core.suspend() == GpuError::None);
  CHECK(rig.core.suspended());
  CHECK(rig.core.timeline().wait(f, 0) == driver::FenceStatus::Done);   // the job finished before the GPU went down
  CHECK_EQ(rig.gpu.value_of(reg::kCpMeCntl), 0x10000000u);
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntCntl), 0);
  CHECK(rig.core.submit(job, false, &f) == GpuError::Suspended);
  // Suspended: the fast routine reads no register (the clocks may be off) and claims nothing.
  rig.gpu.raise_rbbm(1);
  rig.gpu.model.clear_log();
  CHECK(!rig.core.handle_interrupt());
  CHECK(rig.gpu.model.accesses().empty());
  rig.gpu.model.poke(B(reg::kRbbmIntStatus), 0);
  CHECK(rig.core.suspend() == GpuError::None);   // twice is fine
  const uint64_t uploads = rig.gpu.model.writes_to(B(reg::kCpMeRamWaddr)).size();
  CHECK(rig.core.resume() == GpuError::None);
  CHECK(!rig.core.suspended());
  CHECK_EQ(rig.gpu.model.writes_to(B(reg::kCpMeRamWaddr)).size(), uploads + 1);   // the full init again
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.core.resume() == GpuError::None);   // already running
  // Resume that fails loses the device.
  CHECK(rig.core.suspend() == GpuError::None);
  rig.gpu.busy = true;
  CHECK(rig.core.resume() == GpuError::Busy);
  CHECK(rig.core.submit(job, false, &f) == GpuError::NotReady);
  ib.release(rig.core);
}

void test_fence_widening(DmaArena& arena) {
  // Sequence numbers are the low 32 bits: a garbage memptrs value past every created fence is ignored.
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, rig.core, {pkt3(0x10, 1), 0x11111111u}));
  const CommandBuffer job[] = {ib.buffer()};
  rig.gpu.consume = false;
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  // Write a value far ahead into the fence word behind the driver's back.
  CHECK(rig.gpu.write32(rig.core.fence_gpu_address(), 1000));
  rig.core.process_completions();
  CHECK(!rig.core.timeline().finished(f));
  CHECK(rig.gpu.write32(rig.core.fence_gpu_address(), static_cast<uint32_t>(f)));
  rig.core.process_completions();
  CHECK(rig.core.timeline().finished(f));
  ib.release(rig.core);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_init_sequence(arena);
  test_init_failures(arena);
  test_submit(arena);
  test_interrupts(arena);
  test_hang_and_recovery(arena);
  test_fatal_recovery(arena);
  test_suspend_resume(arena);
  test_fence_widening(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxGpuTest: all passed\n");
  return 0;
}
