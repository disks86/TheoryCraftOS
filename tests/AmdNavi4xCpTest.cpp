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

// Host test of the Navi 4x command-processor queues (docs/Hardware/AMD/Navi4x.md 7.3.4, 7.4, 10.1-10.5, 10.7) against the register
// model and fake engines that read the rings through the unit's own GART table:
// - the GART buffers and the write-back page set (allocation failure at every point, GART full, everything given back);
// - the KIQ on the MEC and graphics ring 0 without a queue manager, step by step (an active queue that dequeues and one that does not,
//   a virtual function, every refused configuration);
// - the MES pipe sequences (disable, start addresses, enable, the KIQ pipe's queue registers, version, doorbells, scheduler stop);
// - kernel rings: ring and indirect-buffer tests on graphics and compute, the KIQ's register-write test, fences with wrap-around, an
//   engine that stops, a refused packet whose fence still goes out, descriptors, threads submitting at once;
// - both MES pipes brought up with the unified firmware (every frame and its fields checked) and without (MAP_QUEUES on the KIQ ring),
//   a failed command, a MES that never answers, and the mapping of kernel rings.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xCpEngine;
using drivertest::FakeNavi4xGartView;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xMesEngine;
using drivertest::FakeNavi4xVram;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  GrbmBanks banks{gpu.mmio};
  AmdNavi4xWriteback writeback;
  FakeNavi4xGartView gart{memory};
  uint64_t baseline = 0;

  Rig() : memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false), writeback(arena, memory.gart()) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    baseline = arena.live_device_allocations();
    CHECK(writeback.initialize() == CpStatus::kOk);
  }
  CpRingContext context() {
    CpRingContext c;
    c.mmio = &gpu.mmio;
    c.core = &core;
    c.allocator = &arena;
    c.gart = &memory.gart();
    c.writeback = writeback.get();
    c.doorbells = &doorbells;
    return c;
  }
  uint32_t peek(reg::Reg r) { return static_cast<uint32_t>(gpu.regs.peek(gpu.at(r))); }
  std::vector<uint64_t> writes(reg::Reg r) { return gpu.regs.writes_to(gpu.at(r)); }
  // The PIPEID / MEID selected when `r` was last written is not modelled by the register file; this reads the selection at a hook.
  uint32_t selection() { return peek(reg::kGrbmGfxCntl); }
};

void attach_cp(Rig& rig, FakeNavi4xCpEngine& engine, uint32_t doorbell_index) {
  rig.doorbells.define(doorbell::byte_offset(doorbell_index)).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
}
void attach_mes(Rig& rig, FakeNavi4xMesEngine& engine, uint32_t doorbell_index) {
  rig.doorbells.define(doorbell::byte_offset(doorbell_index)).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
}

// --- memory -----------------------------------------------------------------------------------------------------------------------------
void test_gart_buffer() {
  Rig rig;
  const uint64_t live = rig.arena.live_device_allocations();
  {
    AmdNavi4xGartBuffer buffer(rig.arena, rig.memory.gart());
    CHECK(buffer.allocate(0) == CpStatus::kBadConfig);
    CHECK(buffer.allocate((AmdNavi4xGartBuffer::kMaxPages + 1) * 4096) == CpStatus::kBadConfig);
    // 70 pages: mapped in two chunks, every page in order.
    CHECK(buffer.allocate(70 * 4096 - 5) == CpStatus::kOk && buffer.bytes() == 70 * 4096);
    CHECK(buffer.allocate(4096) == CpStatus::kNotReady);
    const uint64_t first = (buffer.gpu_address() - rig.memory.plan().mc.gart_start) / 4096;
    const uint64_t host = reinterpret_cast<uint64_t>(buffer.view().data());
    for (uint64_t i = 0; i < 70; ++i) {
      CHECK((rig.memory.gart().entry(first + i) & AmdNavi4xPageFormat::kAddressMask) == host + i * 4096);
    }
    CHECK(buffer.words(0, 70 * 1024).size() == 70 * 1024 && buffer.words(4, 70 * 1024).empty() && buffer.words(2, 1).empty());
    CHECK(buffer.words(70 * 4096, 0).size() == 0 && buffer.words(70 * 4096 + 4, 0).empty());
    buffer.release();
    CHECK(!buffer.valid() && rig.memory.gart().entry(first) == 0 && rig.arena.live_device_allocations() == live);
    // Memory running out; then the GART full: nothing kept.
    rig.arena.fail_after(0, true);
    CHECK(buffer.allocate(4096) == CpStatus::kNoMemory);
    rig.arena.clear_failures();
    Optional<uint64_t> all;
    for (uint64_t n = rig.memory.gart().pages(); n > 0 && !all.has_value(); --n) all = rig.memory.gart().allocate(n);
    CHECK(all.has_value());
    CHECK(buffer.allocate(4096) == CpStatus::kNoMemory && rig.arena.live_device_allocations() == live);
    CHECK(rig.memory.gart().release(all.value()));
    CHECK(buffer.allocate(3 * 4096) == CpStatus::kOk);
  }
  CHECK(rig.arena.live_device_allocations() == live);
  // The write-back page set: 32 KiB, once only.
  CHECK(rig.writeback.get() != nullptr && rig.writeback.get()->valid());
  CHECK(rig.writeback.initialize() == CpStatus::kNotReady);
  rig.writeback.shutdown();
  CHECK(rig.writeback.get() == nullptr && rig.arena.live_device_allocations() == rig.baseline);
  for (uint32_t n = 0; n < 2; ++n) {
    rig.arena.fail_after(n);
    CHECK(rig.writeback.initialize() == CpStatus::kNoMemory && rig.arena.live_device_allocations() == rig.baseline);
    rig.arena.clear_failures();
  }
  CHECK(rig.writeback.initialize() == CpStatus::kOk);
}

// --- 7.3.4 -----------------------------------------------------------------------------------------------------------------------------
std::vector<uint32_t> compute_mqd(ComputeQueueKind kind) {
  std::vector<uint32_t> mqd(mqd_compute::kDwords);
  ComputeQueueConfig c;
  c.kind = kind;
  c.mqd_address = 0x0000008000001000ull;
  c.ring_address = 0x0000008000010000ull;
  c.ring_bytes = 4096;
  c.eop_address = 0x0000008000002000ull;
  c.rptr_report_address = 0x0000008000003000ull;
  c.wptr_poll_address = 0x0000008000003008ull;
  c.doorbell = true;
  c.doorbell_index = doorbell::dword_index(doorbell::kKiq);
  c.doorbell_control_default = 0;
  CHECK(build_compute_mqd(c, ArrayView<uint32_t>(mqd.data(), mqd.size())) == MqdStatus::kOk);
  return mqd;
}

void test_kiq_hqd() {
  namespace m = mqd_compute;
  const std::vector<uint32_t> mqd = compute_mqd(ComputeQueueKind::kKiq);
  KiqHqdConfig c;
  c.pipe = 1;
  c.queue = 2;
  c.mqd = ArrayView<const uint32_t>(mqd.data(), mqd.size());
  c.doorbell = true;
  {
    Rig rig;
    rig.gpu.regs.poke(rig.gpu.at(reg::kRlcCpSchedulers), 0x12345600);
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpPqWptrPollCntl), 0x80000020);
    uint32_t selected = 0;
    rig.gpu.regs.define(rig.gpu.at(reg::kCpHqdActive)).on_write([&](uint64_t) { selected = rig.selection(); });
    rig.gpu.regs.clear_log();
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, c) == CpStatus::kOk);
    CHECK(rig.peek(reg::kRlcCpSchedulers) == (0x12345600u | 0x80u | 1u << 5 | 1u << 3 | 2u));
    CHECK(selected == GrbmBanks::value(1, 1, 2, 0) && rig.peek(reg::kGrbmGfxCntl) == 0);
    CHECK(rig.peek(reg::kCpPqWptrPollCntl) == 0x20);
    // The queue was idle: no dequeue; the order of 2.3, 2.5, 2.6, 2.7 and 2.8.
    CHECK(rig.writes(reg::kCpHqdDequeueRequest).empty());
    CHECK(rig.gpu.regs.wrote_in_order({
        {rig.gpu.at(reg::kCpHqdEopBaseAddr), mqd[m::kCpHqdEopBaseAddrLo]},
        {rig.gpu.at(reg::kCpHqdEopControl), mqd[m::kCpHqdEopControl]},
        {rig.gpu.at(reg::kCpHqdPqDoorbellControl), mqd[m::kCpHqdPqDoorbellControl]},
        {rig.gpu.at(reg::kCpMqdBaseAddr), mqd[m::kCpMqdBaseAddrLo]},
        {rig.gpu.at(reg::kCpMqdControl), mqd[m::kCpMqdControl]},
        {rig.gpu.at(reg::kCpHqdPqBase), mqd[m::kCpHqdPqBaseLo]},
        {rig.gpu.at(reg::kCpHqdPqControl), mqd[m::kCpHqdPqControl]},
        {rig.gpu.at(reg::kCpHqdPqWptrPollAddrHi), mqd[m::kCpHqdPqWptrPollAddrHi]},
        {rig.gpu.at(reg::kCpMecDoorbellRangeLower), 0x0},
        {rig.gpu.at(reg::kCpMecDoorbellRangeUpper), 0x450},
        {rig.gpu.at(reg::kCpHqdPqDoorbellControl), mqd[m::kCpHqdPqDoorbellControl]},
        {rig.gpu.at(reg::kCpHqdVmid), mqd[m::kCpHqdVmid]},
        {rig.gpu.at(reg::kCpHqdPersistentState), mqd[m::kCpHqdPersistentState]},
        {rig.gpu.at(reg::kCpHqdActive), 1},
    }));
    CHECK(rig.peek(kCpPqStatus) == 2 && rig.writes(reg::kCpHqdActive).size() == 1);
  }
  {
    // An active queue: dequeued first (the request, the poll, then the pointers from the descriptor); a VF clears ACTIVE first.
    Rig rig;
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 1);
    rig.gpu.regs.define(rig.gpu.at(reg::kCpHqdDequeueRequest)).on_write([&](uint64_t v) {
      if (v == 1) rig.gpu.time.at(30, [&] { rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 0); });
    });
    KiqHqdConfig d = c;
    d.doorbell = false;
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, d) == CpStatus::kOk);
    CHECK(rig.writes(reg::kCpHqdDequeueRequest) == std::vector<uint64_t>({1, mqd[m::kCpHqdDequeueRequest]}));
    CHECK(rig.writes(reg::kCpHqdPqRptr) == std::vector<uint64_t>({mqd[m::kCpHqdPqRptr]}));
    CHECK(rig.writes(reg::kCpHqdPqWptrLo).size() == 2);   // 2.4 and 2.7
    CHECK(rig.writes(reg::kCpMecDoorbellRangeLower).empty() && rig.peek(kCpPqStatus) == 0);
    Rig vf;
    d.virtual_function = true;
    vf.gpu.regs.poke(vf.gpu.at(reg::kCpHqdActive), 1);
    CHECK(kiq_program_hqd(vf.gpu.mmio, vf.banks, d) == CpStatus::kOk);
    CHECK(vf.writes(reg::kCpHqdActive) == std::vector<uint64_t>({0, 1}) && vf.writes(reg::kCpHqdDequeueRequest).empty());
  }
  {
    // A queue that never dequeues: kTimeout after the device time-out, nothing of 2.5 written; the selection released.
    Rig rig;
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 1);
    const uint64_t t0 = rig.gpu.time.now_us();
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, c) == CpStatus::kTimeout);
    CHECK(rig.gpu.time.now_us() - t0 >= kDeviceTimeoutUs && rig.writes(reg::kCpMqdBaseAddr).empty() && rig.peek(reg::kGrbmGfxCntl) == 0);
    // Refusals touch nothing.
    rig.gpu.regs.clear_log();
    KiqHqdConfig bad = c;
    bad.mqd = ArrayView<const uint32_t>(mqd.data(), mqd.size() - 1);
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.queue = 8;
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.doorbell_index = 0x200;
    CHECK(kiq_program_hqd(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    CHECK(rig.gpu.regs.writes().empty());
  }
}

void test_gfx_ring0() {
  uint32_t cntl = 0;
  CHECK(legacy_rb_cntl(16, &cntl) == CpStatus::kBadConfig && legacy_rb_cntl(1000, &cntl) == CpStatus::kBadConfig);
  CHECK(legacy_rb_cntl(32, &cntl) == CpStatus::kOk && cntl == (2u | 0u << 8 | 1u << 29));
  CHECK(legacy_rb_cntl(65536, &cntl) == CpStatus::kOk && cntl == (13u | 11u << 8 | 1u << 29));
  LegacyGfxRingConfig c;
  c.ring_address = 0x0000123456789A00ull;
  c.ring_bytes = 65536;
  c.rptr_address = 0x0000ABCD00001004ull;
  c.wptr_shadow_address = 0x0000ABCD00001008ull;
  {
    Rig rig;
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpRbDoorbellControl), 0x80000002u);   // DOORBELL_HIT and BIF_DROP kept
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpRbDoorbellRangeLower), 0xFFFF0003u);
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpMeCntl), reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask());
    uint64_t second_cntl_at = 0, first_cntl_at = 0;
    rig.gpu.regs.define(rig.gpu.at(reg::kCpRb0Cntl)).on_write([&](uint64_t) {
      (first_cntl_at == 0 ? first_cntl_at : second_cntl_at) = rig.gpu.time.now_us();
    });
    rig.gpu.regs.clear_log();
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, c) == CpStatus::kOk);
    CHECK(second_cntl_at - first_cntl_at >= kLegacyRingCntlDelayUs);
    CHECK(rig.writes(reg::kCpRb0Cntl) == std::vector<uint64_t>({13u | 11u << 8 | 1u << 29, 13u | 11u << 8 | 1u << 29}));
    CHECK(rig.gpu.regs.wrote_in_order({
        {rig.gpu.at(reg::kCpRbWptrDelay), 0},
        {rig.gpu.at(reg::kCpRbVmid), 0},
        {rig.gpu.at(reg::kGrbmGfxCntl), 0},
        {rig.gpu.at(reg::kCpRb0Cntl), 13u | 11u << 8 | 1u << 29},
        {rig.gpu.at(reg::kCpRb0Wptr), 0},
        {rig.gpu.at(reg::kCpRb0WptrHi), 0},
        {rig.gpu.at(reg::kCpRb0RptrAddr), 0x00001004},
        {rig.gpu.at(reg::kCpRb0RptrAddrHi), 0xABCD},
        {rig.gpu.at(reg::kCpRbWptrPollAddrLo), 0x00001008},
        {rig.gpu.at(reg::kCpRbWptrPollAddrHi), 0xABCD},
        {rig.gpu.at(reg::kCpRb0Base), 0x3456789A},
        {rig.gpu.at(reg::kCpRb0BaseHi), 0x12},
        {rig.gpu.at(reg::kCpRbActive), 1},
        {rig.gpu.at(reg::kCpMaxContext), 7},
        {rig.gpu.at(reg::kCpDeviceId), 1},
    }));
    const uint32_t dword = doorbell::dword_index(doorbell::kGfxRing0);
    CHECK(rig.peek(reg::kCpRbDoorbellControl) == (0x80000002u | dword << 2 | 1u << 30));
    CHECK(rig.peek(reg::kCpRbDoorbellRangeLower) == ((0xFFFF0003u & ~0xFFCu) | dword << 2) && dword << 2 == 0x458);
    CHECK(rig.peek(reg::kCpRbDoorbellRangeUpper) == 0xFFC);
    CHECK((rig.peek(reg::kCpMeCntl) & (reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask())) == 0);
  }
  {
    // Without a doorbell only DOORBELL_EN is cleared; PFP/ME that stay busy time out with the ring programmed.
    Rig rig;
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpRbDoorbellControl), 0x7FFFFFFFu);
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpStat), 0x80000000u);
    LegacyGfxRingConfig d = c;
    d.doorbell = false;
    d.hw_contexts = 4;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, d) == CpStatus::kTimeout);
    CHECK(rig.peek(reg::kCpRbDoorbellControl) == 0x3FFFFFFFu && rig.peek(reg::kCpMaxContext) == 3 && rig.peek(reg::kCpRbActive) == 1);
    // Refusals write nothing.
    rig.gpu.regs.clear_log();
    LegacyGfxRingConfig bad = c;
    bad.ring_address += 0x80;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.rptr_address |= 2;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.ring_address = 1ull << 48;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.hw_contexts = 9;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    bad = c;
    bad.doorbell_index = 0x200;
    CHECK(gfx_ring0_program(rig.gpu.mmio, rig.banks, bad) == CpStatus::kBadConfig);
    CHECK(rig.gpu.regs.writes().empty());
  }
}

// --- 7.4 register sequences -------------------------------------------------------------------------------------------------------------
void test_mes_registers() {
  Rig rig;
  std::vector<uint32_t> start_selections, cntl_selections;
  rig.gpu.regs.define(rig.gpu.at(reg::kCpMesPrgrmCntrStart)).on_write([&](uint64_t) { start_selections.push_back(rig.selection()); });
  rig.gpu.regs.define(rig.gpu.at(reg::kCpMesCntl)).on_write([&](uint64_t) { cntl_selections.push_back(rig.selection()); });
  mes_disable(rig.gpu.mmio);
  CHECK(rig.peek(reg::kCpMesCntl) == (1u << 4 | 1u << 16 | 1u << 17 | 1u << 30));
  CHECK(!mes_program_start(rig.gpu.mmio, rig.banks, 2, 0));
  CHECK(mes_program_start(rig.gpu.mmio, rig.banks, 1, 0x0000001234567890ull));
  CHECK(rig.peek(reg::kCpMesPrgrmCntrStart) == static_cast<uint32_t>(0x0000001234567890ull >> 2));
  CHECK(rig.peek(reg::kCpMesPrgrmCntrStartHi) == static_cast<uint32_t>((0x0000001234567890ull >> 2) >> 32));
  CHECK(start_selections.back() == GrbmBanks::value(3, 1, 0, 0) && rig.peek(reg::kGrbmGfxCntl) == 0);

  MesEnableConfig e;
  e.start[0] = 0x10000;
  e.start[1] = 0x20000;
  e.event_log = true;
  e.scratch[0] = 0x0000000100002000ull;
  e.scratch[1] = 0x0000000100003000ull;
  CHECK(!mes_enable(rig.gpu.mmio, rig.banks, MesEnableConfig{0}));
  rig.gpu.regs.clear_log();
  start_selections.clear();
  cntl_selections.clear();
  const uint64_t t0 = rig.gpu.time.now_us();
  CHECK(mes_enable(rig.gpu.mmio, rig.banks, e));
  CHECK(rig.gpu.time.now_us() - t0 >= kMesUnifiedEnableWaitUs);
  // Per pipe: the reset bit set on top of what is there, then the active bits so far with the resets clear.
  const uint32_t disabled = 1u << 4 | 1u << 16 | 1u << 17 | 1u << 30;
  CHECK(rig.writes(reg::kCpMesCntl) == std::vector<uint64_t>({disabled, 1u << 26, 1u << 26 | 1u << 17, 1u << 26 | 1u << 27}));
  CHECK(cntl_selections == std::vector<uint32_t>({GrbmBanks::value(3, 0, 0, 0), GrbmBanks::value(3, 0, 0, 0),
                                                  GrbmBanks::value(3, 1, 0, 0), GrbmBanks::value(3, 1, 0, 0)}));
  CHECK(rig.writes(reg::kCpMesPrgrmCntrStart) == std::vector<uint64_t>({0x4000, 0x8000}));
  CHECK(rig.writes(reg::kCpMesMscratchLo) == std::vector<uint64_t>({0x2000, 0x3000}) &&
        rig.writes(reg::kCpMesMscratchHi) == std::vector<uint64_t>({1, 1}));
  e.unified = false;
  e.event_log = false;
  e.write_start = false;
  e.pipes = 1;
  rig.gpu.regs.clear_log();
  const uint64_t t1 = rig.gpu.time.now_us();
  CHECK(mes_enable(rig.gpu.mmio, rig.banks, e));
  CHECK(rig.gpu.time.now_us() - t1 >= kMesEnableWaitUs && rig.gpu.time.now_us() - t1 < kMesUnifiedEnableWaitUs);
  CHECK(rig.writes(reg::kCpMesPrgrmCntrStart).empty() && rig.writes(reg::kCpMesMscratchLo).empty());
  CHECK(rig.writes(reg::kCpMesCntl).size() == 2 && rig.peek(reg::kCpMesCntl) == 1u << 26);

  // Step 4 on the KIQ pipe.
  namespace m = mqd_compute;
  const std::vector<uint32_t> mqd = compute_mqd(ComputeQueueKind::kMes);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdVmid), 0x00000F0Fu);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpMqdControl), 0x100);
  rig.gpu.regs.clear_log();
  CHECK(!mes_program_hqd(rig.gpu.mmio, rig.banks, 1, ArrayView<const uint32_t>(mqd.data(), 10)));
  CHECK(rig.gpu.regs.writes().empty());
  CHECK(mes_program_hqd(rig.gpu.mmio, rig.banks, 1, ArrayView<const uint32_t>(mqd.data(), mqd.size())));
  CHECK(rig.gpu.regs.wrote_in_order({
      {rig.gpu.at(reg::kGrbmGfxCntl), GrbmBanks::value(3, 1, 0, 0)},
      {rig.gpu.at(reg::kCpHqdVmid), 0x00000F00u},
      {rig.gpu.at(reg::kCpMqdBaseAddr), mqd[m::kCpMqdBaseAddrLo]},
      {rig.gpu.at(reg::kCpMqdBaseAddrHi), mqd[m::kCpMqdBaseAddrHi]},
      {rig.gpu.at(reg::kCpMqdControl), 0},
      {rig.gpu.at(reg::kCpHqdPqBase), mqd[m::kCpHqdPqBaseLo]},
      {rig.gpu.at(reg::kCpHqdPqRptrReportAddr), mqd[m::kCpHqdPqRptrReportAddrLo]},
      {rig.gpu.at(reg::kCpHqdPqControl), mqd[m::kCpHqdPqControl]},
      {rig.gpu.at(reg::kCpHqdPqWptrPollAddr), mqd[m::kCpHqdPqWptrPollAddrLo]},
      {rig.gpu.at(reg::kCpHqdPqDoorbellControl), mqd[m::kCpHqdPqDoorbellControl]},
      {rig.gpu.at(reg::kCpHqdPersistentState), mqd[m::kCpHqdPersistentState]},
      {rig.gpu.at(reg::kCpHqdActive), 1},
      {rig.gpu.at(reg::kGrbmGfxCntl), 0},
  }));
  CHECK((rig.writes(reg::kCpHqdPqDoorbellControl).front() & reg::kCpHqdPqDoorbellControl_DoorbellEn.mask()) == 0);

  // Version, unmapped doorbell, aggregated doorbells.
  rig.gpu.regs.define(rig.gpu.at(reg::kCpMesGp3Lo)).on_read([&](uint64_t) -> uint64_t {
    return reg::kGrbmGfxCntl_Pipeid.take(rig.selection()) == 1 ? 0x0000C07Au : 0x0000C08Cu;
  });
  CHECK(mes_version_word(rig.gpu.mmio, rig.banks, 0) == 0x0000C08Cu && mes_version_word(rig.gpu.mmio, rig.banks, 1) == 0x0000C07Au);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpUnmappedDoorbell), 0xFFFF0006u);
  mes_set_unmapped_doorbell(rig.gpu.mmio);
  CHECK(rig.peek(reg::kCpUnmappedDoorbell) == ((0xFFFF0006u & ~0x1F01u) | 0xDu << 8 | 1u));
  const uint32_t bad[5] = {1, 2, 3, 4, 1u << 26};
  CHECK(!mes_program_aggregated_doorbells(rig.gpu.mmio, rig.banks, bad));
  const uint32_t doorbells[5] = {0x200, 0x202, 0x204, 0x206, 0x208};
  uint32_t gfx_control_selection = 0;
  rig.gpu.regs.define(rig.gpu.at(reg::kCpHqdGfxControl)).on_write([&](uint64_t) { gfx_control_selection = rig.selection(); });
  CHECK(mes_program_aggregated_doorbells(rig.gpu.mmio, rig.banks, doorbells));
  const reg::Reg controls[5] = {reg::kCpMesDoorbellControl1, reg::kCpMesDoorbellControl2, reg::kCpMesDoorbellControl3,
                                reg::kCpMesDoorbellControl4, reg::kCpMesDoorbellControl5};
  for (uint32_t i = 0; i < 5; ++i) CHECK(rig.peek(controls[i]) == (doorbells[i] << 2 | 1u << 30));
  CHECK(rig.peek(reg::kCpHqdGfxControl) == 1u << 15 && gfx_control_selection == GrbmBanks::value(3, 0, 0, 0));

  // The scheduler stop: an idle queue skips the dequeue; an active one that never goes idle reports it and is still cleared.
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 0);
  rig.gpu.regs.clear_log();
  CHECK(mes_stop_scheduler_queue(rig.gpu.mmio, rig.banks));
  CHECK(rig.writes(reg::kCpHqdDequeueRequest).empty());
  CHECK(rig.writes(reg::kCpHqdPqDoorbellControl) == std::vector<uint64_t>({1u << 31, 0}));
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 1);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdPqRptr), 0x55);
  CHECK(!mes_stop_scheduler_queue(rig.gpu.mmio, rig.banks));
  CHECK(rig.peek(reg::kCpHqdDequeueRequest) == 1 && rig.peek(reg::kCpHqdPqRptr) == 0 && rig.peek(reg::kGrbmGfxCntl) == 0);
}

// --- kernel rings ------------------------------------------------------------------------------------------------------------------------
void test_gfx_and_compute_rings() {
  for (const CpRingKind kind : {CpRingKind::kGfx, CpRingKind::kCompute}) {
    Rig rig;
    const uint32_t index = kind == CpRingKind::kGfx ? doorbell::kGfxRing0 : doorbell::kComputeRing0;
    AmdNavi4xCpRing ring(rig.context(), kind, index);
    FakeNavi4xCpEngine engine(rig.gpu, rig.gart, [&] { return ring.ring_words(); }, [&] { return ring.rptr_address(); });
    attach_cp(rig, engine, index);
    CHECK(ring.ring_test() == CpStatus::kNotReady && ring.ib_test() == CpStatus::kNotReady);
    CHECK(ring.initialize(100) == CpStatus::kBadConfig && ring.initialize(256) == CpStatus::kBadConfig);
    CHECK(ring.initialize(1024) == CpStatus::kOk && ring.initialize(1024) == CpStatus::kNotReady);
    CHECK((ring.gpu_address() & 0xFFF) == 0 && ring.aux_gpu(0) == ring.gpu_address() + 4096);
    CHECK(ring.ring()->align_words() == 256 && ring.ring()->config().doorbell_slot == doorbell::dword_index(index));

    // 10.7 ring test: the seed then the value in SCRATCH_REG0 (SET_UCONFIG_REG), padded to 256 dwords.
    rig.gpu.regs.clear_log();
    CHECK(ring.ring_test() == CpStatus::kOk);
    CHECK(rig.writes(reg::kScratchReg0) == std::vector<uint64_t>({kRingTestSeed}) && rig.peek(reg::kScratchReg0) == kRingTestValue);
    CHECK(engine.opcodes == std::vector<uint32_t>({amd_core::packet::pm4_gfx10::set_uconfig_reg::kOpcode}));
    CHECK(ring.ring()->write_pointer() == 256 && engine.last_doorbell == 256 && ring.ring()->read_position() == 256);
    // The shadow holds the pointer in dwords.
    CHECK(rig.writeback.get()->read64(ring.ring()->wptr_slot()) == 256);
    // 10.7 indirect-buffer test: the 256-dword IB with WRITE_DATA, then the fence.
    CHECK(ring.ib_test() == CpStatus::kOk);
    CHECK(engine.errors.empty());
    // Fences, many times round the ring (1024 dwords hold 4 submissions).
    for (int i = 0; i < 20; ++i) {
      uint64_t sequence = 0;
      CHECK(ring.emit_fence(i % 2 == 0, &sequence) == CpStatus::kOk && ring.wait(sequence) == CpStatus::kOk);
    }
    CHECK(ring.ring_test() == CpStatus::kOk && ring.ib_test() == CpStatus::kOk && engine.errors.empty());
    CHECK(ring.ring()->write_pointer() > 4096);

    // A refused packet: kBadConfig, but the fence of the taken number still goes out, so the next wait is not stuck.
    uint64_t before = ring.fences()->last_emitted();
    CHECK(ring.submit(4, [](amd_core::AmdCorePm4Writer& w) { w.nop(5); }) == CpStatus::kBadConfig);
    CHECK(ring.submit(4, [](amd_core::AmdCorePm4Writer& w) { w.refuse(); }) == CpStatus::kBadConfig);
    CHECK(ring.fences()->last_emitted() == before);
    CHECK(ring.submit(0, [](amd_core::AmdCorePm4Writer&) {}) == CpStatus::kBadConfig);
    uint64_t sequence = 0;
    CHECK(ring.emit_fence(false, &sequence) == CpStatus::kOk && sequence == before + 1 && ring.wait(sequence) == CpStatus::kOk);
    // A refused packet in a fenced submission: the number is used by the fence alone, which lands, and is reported; the next fence
    // follows it. A refusal before anything is reserved (more than half the ring) reports nothing.
    uint64_t taken = 0;
    CHECK(ring.submit_fenced(4, false, &taken, [](amd_core::AmdCorePm4Writer& w) { w.refuse(); }) == CpStatus::kBadConfig);
    CHECK(taken == sequence + 1 && ring.fences()->last_emitted() == sequence + 1);
    uint64_t untouched = 0;
    CHECK(ring.submit_fenced(ring.dwords(), false, &untouched, [](amd_core::AmdCorePm4Writer&) {}) == CpStatus::kBadConfig);
    CHECK(untouched == 0 && ring.fences()->last_emitted() == sequence + 1);
    CHECK(ring.emit_fence(false, &sequence) == CpStatus::kOk && sequence == before + 3 && ring.wait(sequence) == CpStatus::kOk);
    CHECK(ring.fences()->last_signalled() == sequence);

    // An engine that stops: the ring test times out and marks the ring not ready; the ring fills; it recovers once the engine runs.
    engine.running = false;
    const uint64_t t0 = rig.gpu.time.now_us();
    CHECK(ring.ring_test() == CpStatus::kTimeout && rig.gpu.time.now_us() - t0 >= kDeviceTimeoutUs && !ring.ring()->ready());
    CHECK(ring.submit(8, [](amd_core::AmdCorePm4Writer& w) { w.nop(2); }) == CpStatus::kNotReady);
    ring.ring()->set_ready(true);
    int accepted = 0;
    CpStatus status = CpStatus::kOk;
    while (status == CpStatus::kOk && accepted < 16) {
      status = ring.submit(8, [](amd_core::AmdCorePm4Writer& w) { w.nop(2); });
      accepted += status == CpStatus::kOk;
    }
    CHECK(status == CpStatus::kFull && accepted == 2);   // the test's 256 plus two more of 256; one granule always stays free
    engine.resume();
    CHECK(ring.ring_test() == CpStatus::kOk && ring.ib_test() == CpStatus::kOk);
    // A wait for a fence that never lands.
    engine.running = false;
    CHECK(ring.emit_fence(false, &sequence) == CpStatus::kOk && ring.wait(sequence, 500) == CpStatus::kTimeout);
    engine.resume();
    CHECK(ring.wait(sequence) == CpStatus::kOk);
    // A write that never lands: the IB test fails on the slot even though the fence arrives.
    engine.drop_register_writes = true;
    CHECK(ring.ring_test() == CpStatus::kTimeout);
    engine.drop_register_writes = false;
    ring.ring()->set_ready(true);
    CHECK(engine.errors.empty());

    // The descriptor of 10.3 from the ring's own addresses.
    CHECK(ring.build_descriptor(0) == CpStatus::kOk);
    const ArrayView<const uint32_t> d = ring.descriptor();
    if (kind == CpRingKind::kGfx) {
      CHECK(d[mqd_gfx::kCpMqdBaseAddr] == static_cast<uint32_t>(ring.mqd_address()));
      CHECK(d[mqd_gfx::kCpGfxHqdBase] == static_cast<uint32_t>(ring.gpu_address() >> 8));
      CHECK(d[mqd_gfx::kCpRbWptrPollAddrLo] == static_cast<uint32_t>(ring.wptr_address()));
      CHECK(d[mqd_gfx::kCpRbDoorbellControl] == (doorbell::dword_index(index) << 2 | 1u << 30));
    } else {
      CHECK(d[mqd_compute::kHeader] == kComputeMqdHeader);
      CHECK(d[mqd_compute::kCpHqdEopBaseAddrLo] == static_cast<uint32_t>(ring.eop_address() >> 8));
      CHECK(d[mqd_compute::kCpHqdPqRptrReportAddrLo] == static_cast<uint32_t>(ring.rptr_address()));
      CHECK(reg::kCpHqdPqControl_QueueSize.take(d[mqd_compute::kCpHqdPqControl]) == 9);   // log2(4096 / 4) - 1
    }

    // Shut down: the slots, the GART pages and the memory given back.
    const uint32_t used = rig.writeback.get()->used();
    ring.shutdown();
    CHECK(!ring.initialized() && rig.writeback.get()->used() == used - 5);
    rig.writeback.shutdown();
    CHECK(rig.arena.live_device_allocations() == rig.baseline);
    CHECK(rig.gpu.regs.violations().empty() && rig.doorbells.violations().empty() && rig.vram.violations().empty());
  }
}

void test_kiq_ring_and_failures() {
  Rig rig;
  AmdNavi4xCpRing kiq(rig.context(), CpRingKind::kKiq, doorbell::kKiq);
  FakeNavi4xCpEngine engine(rig.gpu, rig.gart, [&] { return kiq.ring_words(); }, [&] { return kiq.rptr_address(); });
  attach_cp(rig, engine, doorbell::kKiq);
  CHECK(kiq.initialize(256) == CpStatus::kBadConfig && kiq.initialize(512) == CpStatus::kOk);
  CHECK(kiq.ring_test() == CpStatus::kOk && rig.peek(reg::kScratchReg0) == kRingTestValue);
  CHECK(engine.opcodes == std::vector<uint32_t>({amd_core::packet::pm4_gfx10::write_data::kOpcode}));
  CHECK(kiq.ib_test() == CpStatus::kUnsupported);
  // The KIQ fence: WRITE_DATA of the number, and with the interrupt 0x20000000 to CPC_INT_STATUS.
  uint64_t sequence = 0;
  CHECK(kiq.emit_fence(true, &sequence) == CpStatus::kOk && kiq.wait(sequence) == CpStatus::kOk);
  CHECK(rig.peek(reg::kCpcIntStatus) == kCpcIntStatusKiqInterrupt);
  CHECK(kiq.build_descriptor(0x12) == CpStatus::kOk);
  CHECK(reg::kCpHqdPqControl_NoUpdateRptr.take(kiq.descriptor()[mqd_compute::kCpHqdPqControl]) == 1);
  CHECK(engine.errors.empty());

  // A MES ring takes no PM4.
  AmdNavi4xCpRing mes(rig.context(), CpRingKind::kMes, doorbell::kMesRing0);
  CHECK(mes.initialize(128) == CpStatus::kBadConfig && mes.initialize(256) == CpStatus::kOk);
  CHECK(mes.ring()->align_words() == 2 && mes.ring_test() == CpStatus::kUnsupported && mes.emit_fence(false, &sequence) == CpStatus::kUnsupported);
  CHECK(mes.submit(4, [](amd_core::AmdCorePm4Writer& w) { w.nop(1); }) == CpStatus::kUnsupported);
  mes.shutdown();

  // Allocation failure at every point of initialize(): nothing kept.
  const uint64_t live = rig.arena.live_device_allocations();
  const uint32_t used = rig.writeback.get()->used();
  for (uint32_t n = 0; n < 3; ++n) {
    AmdNavi4xCpRing ring(rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0);
    rig.arena.fail_after(n);
    CHECK(ring.initialize(512) == CpStatus::kNoMemory);
    rig.arena.clear_failures();
    CHECK(!ring.initialized() && rig.arena.live_device_allocations() == live && rig.writeback.get()->used() == used);
  }
  // Write-back slots running out.
  std::vector<uint32_t> taken;
  while (true) {
    const Optional<uint32_t> slot = rig.writeback.get()->allocate();
    if (!slot) break;
    taken.push_back(slot.value());
  }
  AmdNavi4xCpRing starved(rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0);
  CHECK(starved.initialize(512) == CpStatus::kNoMemory && rig.arena.live_device_allocations() == live);
  for (const uint32_t slot : taken) rig.writeback.get()->free(slot);
  // A context without its parts is refused.
  CpRingContext broken = rig.context();
  broken.writeback = nullptr;
  AmdNavi4xCpRing orphan(broken, CpRingKind::kGfx, doorbell::kGfxRing0);
  CHECK(orphan.initialize(512) == CpStatus::kBadConfig);
}

void test_threads() {
  Rig rig;
  AmdNavi4xCpRing ring(rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0);
  FakeNavi4xCpEngine engine(rig.gpu, rig.gart, [&] { return ring.ring_words(); }, [&] { return ring.rptr_address(); });
  attach_cp(rig, engine, doorbell::kComputeRing0);
  CHECK(ring.initialize(65536) == CpStatus::kOk);
  std::atomic<int> done{0}, failed{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 25; ++i) {
        uint64_t sequence = 0;
        CpStatus status = ring.emit_fence(false, &sequence);
        while (status == CpStatus::kFull) status = ring.emit_fence(false, &sequence);   // fence slots in flight
        if (status != CpStatus::kOk || ring.wait(sequence, 10'000'000) != CpStatus::kOk) failed.fetch_add(1);
        done.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(done.load() == 100 && failed.load() == 0 && engine.errors.empty());
  CHECK(ring.fences()->last_signalled() == 100 && ring.ring()->write_pointer() == 100u * 256);
}

// --- MES -----------------------------------------------------------------------------------------------------------------------------------
struct MesRig : Rig {
  AmdNavi4xMes mes;
  MesRig() : mes(context(), banks) {
    gpu.regs.define(gpu.at(reg::kCpMesGp3Lo)).on_read([this](uint64_t) -> uint64_t {
      return reg::kGrbmGfxCntl_Pipeid.take(selection()) == 1 ? 0x0000C07Au : 0x0000C08Cu;
    });
  }
  static MesStartConfig config(bool unified) {
    MesStartConfig c;
    c.unified = unified;
    c.start[0] = 0x40000;
    c.start[1] = 0x80000;
    for (uint32_t i = 0; i < 5; ++i) c.aggregated_doorbells[i] = 0x300 + 2 * i;
    return c;
  }
};

void test_mes_unified() {
  MesRig rig;
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  FakeNavi4xMesEngine kiq(rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                          [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
  FakeNavi4xMesEngine scheduler(rig.gart, [&] { return rig.mes.ring(kMesPipeScheduler).ring_words(); },
                                [&] { return rig.mes.ring(kMesPipeScheduler).rptr_address(); });
  attach_mes(rig, kiq, doorbell::kMesRing1);
  attach_mes(rig, scheduler, doorbell::kMesRing0);
  CHECK(rig.mes.query_status() == CpStatus::kNotReady);
  CHECK(rig.mes.start(MesRig::config(true)) == CpStatus::kOk && rig.mes.running());
  CHECK(rig.mes.kiq_packets() == nullptr && rig.mes.kiq() != nullptr && rig.mes.scheduler() != nullptr);
  CHECK(rig.mes.start(MesRig::config(true)) == CpStatus::kNotReady);
  CHECK(kiq.errors.empty() && scheduler.errors.empty());

  // Registers: the KIQ byte, the enable, the unmapped doorbell, the aggregated doorbells.
  CHECK((rig.peek(reg::kRlcCpSchedulers) & 0xFF) == kMesKiqSchedulers);
  CHECK(rig.peek(reg::kCpMesCntl) == (1u << 26 | 1u << 27));
  CHECK(rig.writes(reg::kCpMesPrgrmCntrStart) == std::vector<uint64_t>({0x10000, 0x20000, 0x10000, 0x20000}));
  CHECK(rig.peek(reg::kCpUnmappedDoorbell) == (0xDu << 8 | 1u) && rig.peek(reg::kCpMesDoorbellControl5) == (0x308u << 2 | 1u << 30));
  CHECK(rig.peek(reg::kCpHqdActive) == 1);   // the KIQ pipe's queue
  CHECK(rig.mes.version_word(0) == 0x0000C08Cu && rig.mes.version_word(1) == 0x0000C07Au);

  // KIQ pipe: SET_HW_RSRC, SET_HW_RSRC_1, then ADD_QUEUE of the scheduler queue (type 3, map_legacy_kq).
  CHECK(kiq.opcodes() == std::vector<uint32_t>({L.op_set_hw_resources, L.op_set_hw_resources_1, L.op_add_queue}));
  const std::vector<uint32_t>& kiq_rsrc = kiq.frames[0].words;
  CHECK(FakeNavi4xMesEngine::field(kiq_rsrc, L.set_hw_resources.vmid_mask_gfxhub) == 0);
  CHECK(FakeNavi4xMesEngine::field(kiq_rsrc, L.set_hw_resources.g_sch_ctx_gpu_mc_ptr) ==
        rig.mes.page_address(kMesPipeKiq, AmdNavi4xMes::kSchedulerContextPage));
  CHECK(FakeNavi4xMesEngine::field(kiq_rsrc, L.set_hw_resources.gc_base, 1) == 0xA000);
  CHECK(FakeNavi4xMesEngine::field(kiq.frames[1].words, L.set_hw_resources_1.cleaner_shader_fence_mc_addr) ==
        rig.mes.page_address(kMesPipeKiq, AmdNavi4xMes::kResourcePage));
  CHECK(FakeNavi4xMesEngine::field(kiq.frames[1].words, L.set_hw_resources_1.mes_kiq_unmap_timeout) == 0xA);
  const std::vector<uint32_t>& add = kiq.frames[2].words;
  CHECK(FakeNavi4xMesEngine::field(add, L.add_queue.queue_type) == L.queue_scheduler);
  CHECK(FakeNavi4xMesEngine::field(add, L.add_queue.map_legacy_kq) == 1);
  CHECK(FakeNavi4xMesEngine::field(add, L.add_queue.doorbell_offset) == doorbell::dword_index(doorbell::kMesRing0));
  CHECK(FakeNavi4xMesEngine::field(add, L.add_queue.mqd_addr) == rig.mes.ring(kMesPipeScheduler).mqd_address());
  CHECK(rig.mes.ring(kMesPipeScheduler).descriptor()[kMesQueueFlagDword] & kMesQueueFlag);

  // Scheduler pipe: SET_HW_RSRC with the masks, SET_HW_RSRC_1 (version 0x8C >= 0x4B), QUERY_SCHEDULER_STATUS.
  CHECK(scheduler.opcodes() == std::vector<uint32_t>({L.op_set_hw_resources, L.op_set_hw_resources_1, L.op_query_status}));
  const std::vector<uint32_t>& rsrc = scheduler.frames[0].words;
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.vmid_mask_gfxhub) == 0xFF00);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.vmid_mask_mmhub) == 0xFF00);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.compute_hqd_mask, 0) == 0xC);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.compute_hqd_mask, 1) == 0xC);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.compute_hqd_mask, 2) == 0);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.gfx_hqd_mask, 0) == 0xFE);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.sdma_hqd_mask, 1) == amd_core::kMesSdmaHqdMask);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.aggregated_doorbells, 4) == 0x308);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.unmapped_doorbell_handling) == 2);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.oversubscription_timer) == 50);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.disable_reset) == 1);
  CHECK(FakeNavi4xMesEngine::field(rsrc, L.set_hw_resources.osssys_base, 0) == 0x4260);

  // A kernel graphics ring and a compute ring mapped on the scheduler pipe, then unmapped.
  AmdNavi4xCpRing gfx(rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0);
  CHECK(rig.mes.map_kernel_ring(gfx, 0, 0) == CpStatus::kNotReady);
  CHECK(gfx.initialize(1024) == CpStatus::kOk && gfx.build_descriptor(0) == CpStatus::kOk);
  CHECK(rig.mes.map_kernel_ring(gfx, 0, 0) == CpStatus::kOk);
  const std::vector<uint32_t>& map = scheduler.frames.back().words;
  CHECK(scheduler.frames.back().opcode == L.op_add_queue && FakeNavi4xMesEngine::field(map, L.add_queue.queue_type) == L.queue_gfx);
  CHECK(FakeNavi4xMesEngine::field(map, L.add_queue.wptr_addr) == gfx.wptr_address());
  CHECK(FakeNavi4xMesEngine::field(map, L.add_queue.doorbell_offset) == doorbell::dword_index(doorbell::kGfxRing0));
  CHECK(rig.mes.unmap_kernel_ring(gfx, 0, 0) == CpStatus::kOk && scheduler.frames.back().opcode == L.op_remove_queue);
  AmdNavi4xCpRing other(rig.context(), CpRingKind::kKiq, doorbell::kKiq);
  CHECK(rig.mes.map_kernel_ring(other, 0, 0) == CpStatus::kUnsupported);
  CHECK(rig.mes.query_status() == CpStatus::kOk);

  // A failed command: kFailed with the error word kept.
  scheduler.fail_opcode = L.op_query_status;
  CHECK(rig.mes.query_status() == CpStatus::kFailed);
  CHECK(rig.mes.scheduler()->last_error().reported && rig.mes.scheduler()->last_error().opcode == L.op_query_status);
  scheduler.fail_opcode = 0xFFFFFFFFu;
  CHECK(kiq.errors.empty() && scheduler.errors.empty());

  // Stop: MES halted, every buffer given back.
  gfx.shutdown();
  rig.mes.stop();
  CHECK(!rig.mes.running() && rig.peek(reg::kCpMesCntl) == (1u << 4 | 1u << 16 | 1u << 17 | 1u << 30));
  rig.writeback.shutdown();
  CHECK(rig.arena.live_device_allocations() == rig.baseline && rig.doorbells.violations().empty());
}

void test_mes_failures() {
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  {
    // Each command of the bring-up failing in turn: the step named, MES disabled, nothing left allocated.
    struct Case {
      bool kiq_pipe;
      uint32_t opcode;
      const char* step;
    };
    const Case cases[] = {
        {true, L.op_set_hw_resources, "KIQ SET_HW_RSRC"},
        {true, L.op_set_hw_resources_1, "KIQ SET_HW_RSRC_1"},
        {true, L.op_add_queue, "map the scheduler queue"},
        {false, L.op_set_hw_resources, "SET_HW_RSRC"},
        {false, L.op_set_hw_resources_1, "SET_HW_RSRC_1"},
        {false, L.op_query_status, "QUERY_SCHEDULER_STATUS"},
    };
    for (const Case& c : cases) {
      MesRig rig;
      FakeNavi4xMesEngine kiq(rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                              [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
      FakeNavi4xMesEngine scheduler(rig.gart, [&] { return rig.mes.ring(kMesPipeScheduler).ring_words(); },
                                    [&] { return rig.mes.ring(kMesPipeScheduler).rptr_address(); });
      attach_mes(rig, kiq, doorbell::kMesRing1);
      attach_mes(rig, scheduler, doorbell::kMesRing0);
      (c.kiq_pipe ? kiq : scheduler).fail_opcode = c.opcode;
      const uint64_t live = rig.arena.live_device_allocations();
      const uint32_t used = rig.writeback.get()->used();
      CHECK(rig.mes.start(MesRig::config(true)) == CpStatus::kFailed);
      CHECK(rig.mes.failed_step() != nullptr && std::string(rig.mes.failed_step()) == c.step);
      CHECK(!rig.mes.running() && rig.peek(reg::kCpMesCntl) == (1u << 4 | 1u << 16 | 1u << 17 | 1u << 30));
      CHECK(rig.arena.live_device_allocations() == live);
      CHECK(rig.writeback.get()->used() == used);
      // It starts cleanly afterwards.
      (c.kiq_pipe ? kiq : scheduler).fail_opcode = 0xFFFFFFFFu;
      FakeNavi4xMesEngine kiq2(rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                               [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
      FakeNavi4xMesEngine scheduler2(rig.gart, [&] { return rig.mes.ring(kMesPipeScheduler).ring_words(); },
                                     [&] { return rig.mes.ring(kMesPipeScheduler).rptr_address(); });
      attach_mes(rig, kiq2, doorbell::kMesRing1);
      attach_mes(rig, scheduler2, doorbell::kMesRing0);
      CHECK(rig.mes.start(MesRig::config(true)) == CpStatus::kOk);
      rig.mes.stop();
    }
  }
  {
    // A MES that never answers: the first command times out after 2.1 s.
    MesRig rig;
    FakeNavi4xMesEngine kiq(rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                            [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
    kiq.running = false;
    attach_mes(rig, kiq, doorbell::kMesRing1);
    const uint64_t t0 = rig.gpu.time.now_us();
    CHECK(rig.mes.start(MesRig::config(true)) == CpStatus::kTimeout);
    CHECK(rig.gpu.time.now_us() - t0 >= kMesTimeoutUs && std::string(rig.mes.failed_step()) == "KIQ SET_HW_RSRC");
  }
  {
    // Memory running out at every allocation of the bring-up.
    for (uint32_t n = 0; n < 12; ++n) {
      MesRig rig;
      FakeNavi4xMesEngine kiq(rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                              [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
      FakeNavi4xMesEngine scheduler(rig.gart, [&] { return rig.mes.ring(kMesPipeScheduler).ring_words(); },
                                    [&] { return rig.mes.ring(kMesPipeScheduler).rptr_address(); });
      attach_mes(rig, kiq, doorbell::kMesRing1);
      attach_mes(rig, scheduler, doorbell::kMesRing0);
      const uint64_t live = rig.arena.live_device_allocations();
      rig.arena.fail_after(n);
      const CpStatus status = rig.mes.start(MesRig::config(true));
      rig.arena.clear_failures();
      CHECK(status == CpStatus::kOk || status == CpStatus::kNoMemory);
      if (status != CpStatus::kOk) CHECK(rig.arena.live_device_allocations() == live && !rig.mes.running());
      rig.mes.stop();
      CHECK(rig.arena.live_device_allocations() == live);
    }
  }
}

void test_mes_without_unified() {
  MesRig rig;
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  // The KIQ pipe runs PM4: a command processor engine on its doorbell; the scheduler pipe takes frames.
  FakeNavi4xCpEngine kiq(rig.gpu, rig.gart, [&] { return rig.mes.ring(kMesPipeKiq).ring_words(); },
                         [&] { return rig.mes.ring(kMesPipeKiq).rptr_address(); });
  FakeNavi4xMesEngine scheduler(rig.gart, [&] { return rig.mes.ring(kMesPipeScheduler).ring_words(); },
                                [&] { return rig.mes.ring(kMesPipeScheduler).rptr_address(); });
  attach_cp(rig, kiq, doorbell::kMesRing1);
  attach_mes(rig, scheduler, doorbell::kMesRing0);
  MesStartConfig config = MesRig::config(false);
  config.program_start = false;   // a PSP load: the firmware has its start addresses
  rig.gpu.regs.clear_log();
  const uint64_t t0 = rig.gpu.time.now_us();
  CHECK(rig.mes.start(config) == CpStatus::kOk);
  CHECK(rig.gpu.time.now_us() - t0 >= kMesEnableWaitUs);
  CHECK(rig.writes(reg::kCpMesPrgrmCntrStart).empty());
  CHECK(rig.mes.ring(kMesPipeKiq).ring()->align_words() == 256 && rig.mes.kiq() == nullptr);
  CHECK(rig.mes.kiq_packets() != nullptr);
  // MAP_QUEUES of the scheduler queue: engine select 5, ME 2, the doorbell slot << 2, the descriptor and shadow addresses.
  namespace mq = amd_core::packet::pm4_gfx10::map_queues;
  CHECK(kiq.mapped.size() == 1 && kiq.errors.empty());
  const FakeNavi4xCpEngine::Mapped& m = kiq.mapped[0];
  CHECK(((m.control >> mq::kEngineSelShift) & 7) == 5 && ((m.control >> mq::kMeShift) & 3) == 2 && ((m.control >> mq::kPipeShift) & 3) == 0);
  CHECK(m.doorbell == doorbell::dword_index(doorbell::kMesRing0) << 2);
  CHECK((m.mqd_lo | uint64_t{m.mqd_hi} << 32) == rig.mes.ring(kMesPipeScheduler).mqd_address());
  CHECK((m.wptr_lo | uint64_t{m.wptr_hi} << 32) == rig.mes.ring(kMesPipeScheduler).wptr_address());
  // Without unified firmware nothing went to the KIQ pipe as frames; the scheduler got SET_HW_RSRC(_1) and the query.
  CHECK(scheduler.opcodes() == std::vector<uint32_t>({L.op_set_hw_resources, L.op_set_hw_resources_1, L.op_query_status}));
  // Kernel rings mapped with MAP_QUEUES on the KIQ (compute: engine 0, ME 1), unmapped with UNMAP_QUEUES.
  AmdNavi4xCpRing compute(rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0 + 1);
  CHECK(compute.initialize(1024) == CpStatus::kOk && compute.build_descriptor(0) == CpStatus::kOk);
  CHECK(rig.mes.map_kernel_ring(compute, 1, 0) == CpStatus::kOk && kiq.mapped.size() == 2);
  CHECK(((kiq.mapped[1].control >> mq::kEngineSelShift) & 7) == 0 && ((kiq.mapped[1].control >> mq::kMeShift) & 3) == 1);
  CHECK(((kiq.mapped[1].control >> mq::kPipeShift) & 3) == 1);
  CHECK(rig.mes.unmap_kernel_ring(compute, 1, 0) == CpStatus::kOk && kiq.unmapped.size() == 1 && (kiq.unmapped[0] & 3) == 1);
  CHECK(kiq.errors.empty() && scheduler.errors.empty());
  // Stop without unified firmware dequeues the scheduler queue by registers first.
  rig.gpu.regs.clear_log();
  compute.shutdown();
  rig.mes.stop();
  CHECK(rig.writes(reg::kCpHqdPqDoorbellControl) == std::vector<uint64_t>({1u << 31, 0}));
  CHECK(rig.peek(reg::kCpMesCntl) == (1u << 4 | 1u << 16 | 1u << 17 | 1u << 30));
}

}  // namespace

int main() {
  test_gart_buffer();
  test_kiq_hqd();
  test_gfx_ring0();
  test_mes_registers();
  test_gfx_and_compute_rings();
  test_kiq_ring_and_failures();
  test_threads();
  test_mes_unified();
  test_mes_failures();
  test_mes_without_unified();
  if (g_failed != 0) {
    printf("AmdNavi4xCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xCpTest: all passed\n");
  return 0;
}
