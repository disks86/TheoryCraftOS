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

// Host test of the queue and pipe recovery of docs/Hardware/AMD/Navi4x.md section 15.4 against the register model:
// - the register forms step by step (compute, graphics and SDMA queues, graphics and compute pipes): inside RLC safe mode, the
//   selection held during the banked writes and polls, the graphics index mutex taken and released around CP_VMID_RESET, every poll
//   timing out, every refusal writing nothing, safe mode refused;
// - the recovery of kernel rings with MES running (fake MES pipes): a hung compute ring reset by registers (the scheduler firmware too
//   old for the MES RESET) and by the MES RESET message, a graphics ring, a graphics and a compute pipe with several rings; after each the
//   fences are forced complete, the ring is cleared, the descriptor restored from its saved copy with the pointers at the driver's
//   position, the ring mapped again and its ring test run by an engine that starts at the restored read pointer.
// The SDMA queue reset is tested in AmdNavi4xSdmaTest.
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xReset.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xCpEngine;
using drivertest::FakeNavi4xGartView;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xMesEngine;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;
constexpr uint32_t kSafeEnter = 3, kSafeLeave = 1;

// RLC safe mode that acknowledges (CMD cleared when the enter request is written).
void acknowledge_safe_mode(FakeNavi4xGpu& gpu) {
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  gpu.regs.define(safe).on_write([&gpu, safe](uint64_t value) {
    if (value == kSafeEnter) gpu.regs.poke_bits(safe, 0, 1);
  });
}
uint32_t peek(FakeNavi4xGpu& gpu, reg::Reg r) { return static_cast<uint32_t>(gpu.regs.peek(gpu.at(r))); }
std::vector<uint64_t> writes(FakeNavi4xGpu& gpu, reg::Reg r) { return gpu.regs.writes_to(gpu.at(r)); }
// Safe mode entered by the first write and left by the last.
bool inside_safe_mode(FakeNavi4xGpu& gpu) {
  const auto w = gpu.regs.writes();
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  return !w.empty() && w.front().offset == safe && w.front().value == kSafeEnter && w.back().offset == safe &&
         w.back().value == kSafeLeave;
}

// --- register forms ------------------------------------------------------------------------------------------------------------------------

void test_compute_queue() {
  FakeNavi4xGpu gpu;
  acknowledge_safe_mode(gpu);
  GrbmBanks banks(gpu.mmio);
  RlcSafeMode safe(gpu.mmio);
  gpu.regs.poke(gpu.at(reg::kCpHqdActive), 1);
  uint32_t selected = 0;
  gpu.regs.define(gpu.at(reg::kSpiComputeQueueReset)).on_write([&](uint64_t) {
    selected = peek(gpu, reg::kGrbmGfxCntl);
    gpu.regs.poke(gpu.at(reg::kCpHqdActive), 0);
  });
  CHECK(reset_compute_queue(gpu.mmio, banks, safe, 1, 3) == QueueResetStatus::kOk);
  CHECK(writes(gpu, reg::kCpHqdDequeueRequest) == std::vector<uint64_t>({2}));
  CHECK(writes(gpu, reg::kSpiComputeQueueReset) == std::vector<uint64_t>({1}));
  CHECK(selected == GrbmBanks::value(kMeMec, 1, 3, 0) && peek(gpu, reg::kGrbmGfxCntl) == 0);
  CHECK(inside_safe_mode(gpu) && safe.depth() == 0);

  // A queue that stays active: the time-out, safe mode still left, the selection restored.
  FakeNavi4xGpu stuck;
  acknowledge_safe_mode(stuck);
  GrbmBanks stuck_banks(stuck.mmio);
  RlcSafeMode stuck_safe(stuck.mmio);
  stuck.regs.poke(stuck.at(reg::kCpHqdActive), 1);
  CHECK(reset_compute_queue(stuck.mmio, stuck_banks, stuck_safe, 0, 0, 300) == QueueResetStatus::kTimeout);
  CHECK(stuck.time.now_us() >= 300 && inside_safe_mode(stuck) && peek(stuck, reg::kGrbmGfxCntl) == 0);

  // Refusals: nothing written. Safe mode not acknowledged: only the request.
  FakeNavi4xGpu bad;
  GrbmBanks bad_banks(bad.mmio);
  RlcSafeMode bad_safe(bad.mmio);
  CHECK(reset_compute_queue(bad.mmio, bad_banks, bad_safe, 4, 0) == QueueResetStatus::kBadQueue);
  CHECK(reset_compute_queue(bad.mmio, bad_banks, bad_safe, 0, 8) == QueueResetStatus::kBadQueue);
  CHECK(bad.regs.write_count() == 0);
  CHECK(reset_compute_queue(bad.mmio, bad_banks, bad_safe, 0, 0, 50) == QueueResetStatus::kSafeMode);
  CHECK(bad.regs.write_count() == 1 && bad.regs.writes()[0].offset == bad.at(reg::kRlcSafeMode));
}

void test_gfx_queue() {
  FakeNavi4xGpu gpu;
  acknowledge_safe_mode(gpu);
  GrbmBanks banks(gpu.mmio);
  GfxIndex index(gpu.mmio);
  RlcSafeMode safe(gpu.mmio);
  // The mutex is held by another client for two reads; the user queue runs in VMID 5.
  gpu.regs.define(gpu.at(reg::kCpGfxIndexMutex)).script({0x3, 0x3});
  gpu.regs.poke(gpu.at(reg::kCpGfxHqdVmid), 5);
  gpu.regs.poke(gpu.at(reg::kCpGfxHqdActive), 1);
  uint32_t selected = 0, gfx_index = 0, mutex_at_reset = 0;
  gpu.regs.define(gpu.at(reg::kCpVmidReset)).on_write([&](uint64_t) {
    selected = peek(gpu, reg::kGrbmGfxCntl);
    gfx_index = peek(gpu, reg::kGrbmGfxIndex);
    mutex_at_reset = peek(gpu, reg::kCpGfxIndexMutex);
    gpu.regs.poke(gpu.at(reg::kCpGfxHqdActive), 0);
  });
  GfxQueueResetConfig config;
  config.pipe = 1;
  config.queue = 2;
  config.user_queue = true;
  CHECK(reset_gfx_queue(gpu.mmio, banks, index, safe, config) == QueueResetStatus::kOk);
  CHECK(writes(gpu, reg::kCpVmidReset) == std::vector<uint64_t>({(1u << 5) | (1u << 2) << 24}));
  CHECK(cp_vmid_reset_value(5, 1, 2) == ((1u << 5) | (1u << 26)) && cp_vmid_reset_value(16, 0, 0) == 0);
  CHECK(selected == GrbmBanks::value(kMeGfx, 1, 2, 0) && gfx_index == 0x80000000u && mutex_at_reset == gfx_index_mutex_value(true));
  // Three acquire attempts (two refused), then the release; broadcast restored.
  CHECK(writes(gpu, reg::kCpGfxIndexMutex) == std::vector<uint64_t>({0x9, 0x9, 0x9, 0x8}));
  CHECK(writes(gpu, reg::kGrbmGfxIndex) == std::vector<uint64_t>({0x80000000u, 0xE0000000u}));
  CHECK(peek(gpu, reg::kGrbmGfxCntl) == 0 && inside_safe_mode(gpu));

  // A kernel queue: its job's VMID, CP_GFX_HQD_VMID not read.
  FakeNavi4xGpu kernel;
  acknowledge_safe_mode(kernel);
  GrbmBanks kernel_banks(kernel.mmio);
  GfxIndex kernel_index(kernel.mmio);
  RlcSafeMode kernel_safe(kernel.mmio);
  GfxQueueResetConfig k;
  k.vmid = 3;
  CHECK(reset_gfx_queue(kernel.mmio, kernel_banks, kernel_index, kernel_safe, k) == QueueResetStatus::kOk);
  CHECK(writes(kernel, reg::kCpVmidReset) == std::vector<uint64_t>({(1u << 3) | (1u << 16)}));
  CHECK(kernel.regs.read_count(kernel.at(reg::kCpGfxHqdVmid)) == 0);

  // The mutex never comes free: nothing reset.
  FakeNavi4xGpu busy;
  acknowledge_safe_mode(busy);
  GrbmBanks busy_banks(busy.mmio);
  GfxIndex busy_index(busy.mmio);
  RlcSafeMode busy_safe(busy.mmio);
  busy.regs.define(busy.at(reg::kCpGfxIndexMutex)).on_read([](uint64_t) -> uint64_t { return 0x3; });
  CHECK(reset_gfx_queue(busy.mmio, busy_banks, busy_index, busy_safe, k, 200) == QueueResetStatus::kMutex);
  CHECK(writes(busy, reg::kCpVmidReset).empty() && inside_safe_mode(busy));
  // The mutex cannot be released (reads back the request).
  FakeNavi4xGpu held;
  acknowledge_safe_mode(held);
  GrbmBanks held_banks(held.mmio);
  GfxIndex held_index(held.mmio);
  RlcSafeMode held_safe(held.mmio);
  held.regs.define(held.at(reg::kCpGfxIndexMutex)).on_read([](uint64_t) -> uint64_t { return 0x9; });
  CHECK(reset_gfx_queue(held.mmio, held_banks, held_index, held_safe, k, 200) == QueueResetStatus::kMutex);
  CHECK(writes(held, reg::kCpVmidReset).size() == 1);
  // The queue stays active.
  FakeNavi4xGpu stuck;
  acknowledge_safe_mode(stuck);
  GrbmBanks stuck_banks(stuck.mmio);
  GfxIndex stuck_index(stuck.mmio);
  RlcSafeMode stuck_safe(stuck.mmio);
  stuck.regs.poke(stuck.at(reg::kCpGfxHqdActive), 1);
  CHECK(reset_gfx_queue(stuck.mmio, stuck_banks, stuck_index, stuck_safe, k, 200) == QueueResetStatus::kTimeout);
  CHECK(peek(stuck, reg::kGrbmGfxCntl) == 0 && peek(stuck, reg::kGrbmGfxIndex) == 0xE0000000u);
  // Refusals.
  FakeNavi4xGpu bad;
  GrbmBanks bad_banks(bad.mmio);
  GfxIndex bad_index(bad.mmio);
  RlcSafeMode bad_safe(bad.mmio);
  GfxQueueResetConfig b;
  b.pipe = 2;
  CHECK(reset_gfx_queue(bad.mmio, bad_banks, bad_index, bad_safe, b) == QueueResetStatus::kBadQueue);
  b.pipe = 0;
  b.queue = 8;
  CHECK(reset_gfx_queue(bad.mmio, bad_banks, bad_index, bad_safe, b) == QueueResetStatus::kBadQueue);
  b.queue = 0;
  b.vmid = 16;
  CHECK(reset_gfx_queue(bad.mmio, bad_banks, bad_index, bad_safe, b) == QueueResetStatus::kBadQueue);
  CHECK(bad.regs.write_count() == 0);
}

void test_gfx_pipe() {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    FakeNavi4xGpu gpu;
    acknowledge_safe_mode(gpu);
    GrbmBanks banks(gpu.mmio);
    RlcSafeMode safe(gpu.mmio);
    gpu.regs.poke(gpu.at(reg::kCpMeCntl), 0x10000000u);   // ME_HALT kept
    const uint32_t pending = 1u << (16 + pipe * 8 + 1);
    gpu.regs.define(gpu.at(reg::kCpVmidReset)).script({pending, pending});
    std::vector<uint32_t> selections;
    gpu.regs.define(gpu.at(reg::kCpMeCntl)).on_write([&](uint64_t) { selections.push_back(peek(gpu, reg::kGrbmGfxCntl)); });
    CHECK(reset_gfx_pipe(gpu.mmio, banks, safe, pipe, 1) == QueueResetStatus::kOk);
    const uint64_t bits = pipe == 0 ? (1u << 18 | 1u << 20) : (1u << 19 | 1u << 21);
    CHECK(writes(gpu, reg::kCpMeCntl) == std::vector<uint64_t>({0x10000000u | bits, 0x10000000u}));
    CHECK(selections == std::vector<uint32_t>(2, GrbmBanks::value(kMeGfx, pipe, 1, 0)));
    CHECK(gpu.regs.read_count(gpu.at(reg::kCpVmidReset)) == 3 && inside_safe_mode(gpu));
  }
  // The reset bit or the queue never clear.
  FakeNavi4xGpu stuck;
  acknowledge_safe_mode(stuck);
  GrbmBanks stuck_banks(stuck.mmio);
  RlcSafeMode stuck_safe(stuck.mmio);
  stuck.regs.poke(stuck.at(reg::kCpVmidReset), 1u << 16);
  CHECK(reset_gfx_pipe(stuck.mmio, stuck_banks, stuck_safe, 0, 0, 100) == QueueResetStatus::kTimeout);
  stuck.regs.poke(stuck.at(reg::kCpVmidReset), 0);
  stuck.regs.poke(stuck.at(reg::kCpGfxHqdActive), 1);
  CHECK(reset_gfx_pipe(stuck.mmio, stuck_banks, stuck_safe, 0, 0, 100) == QueueResetStatus::kTimeout);
  FakeNavi4xGpu bad;
  GrbmBanks bad_banks(bad.mmio);
  RlcSafeMode bad_safe(bad.mmio);
  CHECK(reset_gfx_pipe(bad.mmio, bad_banks, bad_safe, 2, 0) == QueueResetStatus::kBadQueue && bad.regs.write_count() == 0);
}

void test_compute_pipe() {
  FakeNavi4xGpu gpu;
  acknowledge_safe_mode(gpu);
  GrbmBanks banks(gpu.mmio);
  RlcSafeMode safe(gpu.mmio);
  gpu.regs.poke(gpu.at(reg::kCpMecRs64Cntl), 3u << 26);   // pipes 0 and 1 active
  std::vector<uint32_t> cleared;
  gpu.regs.define(gpu.at(reg::kCpHqdActive)).on_write([&](uint64_t) { cleared.push_back(peek(gpu, reg::kGrbmGfxCntl)); });
  gpu.regs.poke(gpu.at(reg::kCpMecRs64InstrPntr), 0x40000 >> 2);
  CHECK(reset_compute_pipe(gpu.mmio, banks, safe, 1, 0x40000) == QueueResetStatus::kOk);
  CHECK(writes(gpu, reg::kCpMecRs64Cntl) == std::vector<uint64_t>({3u << 26 | 1u << 17, 3u << 26}));
  CHECK(cleared.size() == 4);
  for (uint32_t q = 0; q < cleared.size(); ++q) CHECK(cleared[q] == GrbmBanks::value(kMeMec, 1, q, 0));
  CHECK(writes(gpu, reg::kCpHqdDequeueRequest) == std::vector<uint64_t>(4, 0));
  CHECK(peek(gpu, reg::kGrbmGfxCntl) == 0 && inside_safe_mode(gpu));
  // Eight queues on request; a pipe that comes back elsewhere.
  gpu.regs.clear_log();
  cleared.clear();
  CHECK(reset_compute_pipe(gpu.mmio, banks, safe, 1, 0x40004, 8) == QueueResetStatus::kNotRestarted && cleared.size() == 8);
  CHECK(peek(gpu, reg::kCpMecRs64Cntl) == 3u << 26);   // the reset bit cleared anyway
  FakeNavi4xGpu bad;
  GrbmBanks bad_banks(bad.mmio);
  RlcSafeMode bad_safe(bad.mmio);
  CHECK(reset_compute_pipe(bad.mmio, bad_banks, bad_safe, 4, 0) == QueueResetStatus::kBadQueue);
  CHECK(reset_compute_pipe(bad.mmio, bad_banks, bad_safe, 0, 0, 0) == QueueResetStatus::kBadQueue);
  CHECK(reset_compute_pipe(bad.mmio, bad_banks, bad_safe, 0, 0, 9) == QueueResetStatus::kBadQueue && bad.regs.write_count() == 0);
}

// --- recovery with MES ---------------------------------------------------------------------------------------------------------------------

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  GrbmBanks banks{gpu.mmio};
  GfxIndex index{gpu.mmio};
  RlcSafeMode safe{gpu.mmio};
  AmdNavi4xWriteback writeback;
  FakeNavi4xGartView gart{memory};
  std::unique_ptr<AmdNavi4xMes> mes;
  std::unique_ptr<FakeNavi4xMesEngine> kiq_engine, scheduler_engine;

  explicit Rig(uint32_t scheduler_version)
      : memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false), writeback(arena, memory.gart()) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    CHECK(writeback.initialize() == CpStatus::kOk);
    acknowledge_safe_mode(gpu);
    gpu.regs.define(gpu.at(reg::kCpMesGp3Lo)).on_read([this, scheduler_version](uint64_t) -> uint64_t {
      return reg::kGrbmGfxCntl_Pipeid.take(peek(gpu, reg::kGrbmGfxCntl)) == 1 ? 0x0000C07Au : (0x0000C000u | scheduler_version);
    });
    mes = std::make_unique<AmdNavi4xMes>(context(), banks);
    kiq_engine = std::make_unique<FakeNavi4xMesEngine>(gart, [this] { return mes->ring(kMesPipeKiq).ring_words(); },
                                                       [this] { return mes->ring(kMesPipeKiq).rptr_address(); });
    scheduler_engine = std::make_unique<FakeNavi4xMesEngine>(gart, [this] { return mes->ring(kMesPipeScheduler).ring_words(); },
                                                             [this] { return mes->ring(kMesPipeScheduler).rptr_address(); });
    FakeNavi4xMesEngine* kiq = kiq_engine.get();
    FakeNavi4xMesEngine* scheduler = scheduler_engine.get();
    doorbells.define(doorbell::byte_offset(doorbell::kMesRing1)).width(8).on_write([kiq](uint64_t v) { kiq->rang(v); });
    doorbells.define(doorbell::byte_offset(doorbell::kMesRing0)).width(8).on_write([scheduler](uint64_t v) { scheduler->rang(v); });
    MesStartConfig c;
    c.start[0] = 0x40000;
    c.start[1] = 0x80000;
    for (uint32_t i = 0; i < 5; ++i) c.aggregated_doorbells[i] = 0x300 + 2 * i;
    CHECK(mes->start(c) == CpStatus::kOk);
  }
  ~Rig() {
    if (mes) mes->stop();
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
  ResetContext reset_context() { return ResetContext{gpu.mmio, banks, index, safe}; }
};

// The command processor after a queue was mapped again: it starts at the read pointer of the descriptor it was given (as the hardware
// loads CP_HQD_PQ_RPTR / CP_GFX_HQD_RPTR from it), runs NOP and SET_UCONFIG_REG, and reports the read pointer.
class RemappedEngine {
 public:
  RemappedEngine(Rig& rig, AmdNavi4xCpRing& ring) : rig_(rig), ring_(ring) {}
  std::vector<std::string> errors;
  uint32_t started_at = 0xFFFFFFFFu;
  void rang(uint64_t wptr) {
    if (!started_) {
      const ArrayView<const uint32_t> d = ring_.descriptor();
      rptr_ = ring_.kind() == CpRingKind::kGfx ? d[mqd_gfx::kCpGfxHqdRptr] : d[mqd_compute::kCpHqdPqRptr];
      const uint64_t start_wptr = ring_.kind() == CpRingKind::kGfx
                                      ? (d[mqd_gfx::kCpGfxHqdWptr] | uint64_t{d[mqd_gfx::kCpGfxHqdWptrHi]} << 32)
                                      : (d[mqd_compute::kCpHqdPqWptrLo] | uint64_t{d[mqd_compute::kCpHqdPqWptrHi]} << 32);
      if ((start_wptr & (ring_.dwords() - 1)) != rptr_) errors.push_back("restored queue not empty");
      started_at = static_cast<uint32_t>(rptr_);
      done_ = start_wptr;
      started_ = true;
    }
    namespace g10 = amd_core::packet::pm4_gfx10;
    const ArrayView<uint32_t> words = ring_.ring_words();
    const uint64_t mask = words.size() - 1;
    while (done_ < wptr) {
      const uint32_t header = words[rptr_ & mask];
      if ((header >> 30) != 3) {
        errors.push_back("not a type-3 header");
        return;
      }
      const uint32_t count = (header >> 16) & 0x3FFF;
      const uint8_t opcode = static_cast<uint8_t>(header >> 8);
      uint64_t length = uint64_t{count} + 2;
      if (opcode == g10::nop::kOpcode && count == 0x3FFF) length = 1;
      else if (opcode == g10::set_uconfig_reg::kOpcode)
        rig_.gpu.regs.poke(uint64_t{g10::set_uconfig_reg::kStart + words[(rptr_ + 1) & mask]} * 4, words[(rptr_ + 2) & mask]);
      else if (opcode != g10::nop::kOpcode) errors.push_back("unexpected opcode " + std::to_string(opcode));
      rptr_ += length;
      done_ += length;
    }
    uint32_t* report = rig_.gart.map(ring_.rptr_address(), 8, errors);
    if (report) __atomic_store_n(report, static_cast<uint32_t>(rptr_ & mask), __ATOMIC_RELEASE);
  }

 private:
  Rig& rig_;
  AmdNavi4xCpRing& ring_;
  uint64_t rptr_ = 0, done_ = 0;
  bool started_ = false;
};

// A ring brought up, mapped, tested, then hung with a fence outstanding.
struct HungRing {
  AmdNavi4xCpRing ring;
  FakeNavi4xCpEngine engine;
  uint64_t pending = 0;
  std::vector<uint32_t> saved;
  HungRing(Rig& rig, CpRingKind kind, uint32_t index, uint32_t pipe, uint32_t queue)
      : ring(rig.context(), kind, index),
        engine(rig.gpu, rig.gart, [this] { return ring.ring_words(); }, [this] { return ring.rptr_address(); }) {
    rig.doorbells.define(doorbell::byte_offset(index)).width(8).on_write([this](uint64_t v) { engine.rang(v); });
    CHECK(ring.initialize(1024) == CpStatus::kOk && ring.build_descriptor(0) == CpStatus::kOk && ring.descriptor_saved());
    const ArrayView<const uint32_t> d = ring.descriptor();
    saved.assign(d.data(), d.data() + d.size());
    CHECK(rig.mes->map_kernel_ring(ring, pipe, queue) == CpStatus::kOk);
    CHECK(ring.ring_test() == CpStatus::kOk);
    engine.running = false;   // hung
    CHECK(ring.emit_fence(false, &pending) == CpStatus::kOk && ring.wait(pending, 50) == CpStatus::kTimeout);
  }
};

// After a recovery: the fence forced complete, the ring cleared up to the remapped engine's start, the descriptor restored with the
// pointers at the driver's position.
void check_restored(HungRing& h, const RemappedEngine& engine, uint64_t wptr_before) {
  CHECK(h.ring.fences()->signalled(h.pending) && h.ring.fences()->last_signalled() == h.pending);
  CHECK(h.engine.errors.empty());
  const uint32_t position = static_cast<uint32_t>(wptr_before & (h.ring.dwords() - 1));
  CHECK(engine.started_at == position && engine.errors.empty());
  const ArrayView<const uint32_t> d = h.ring.descriptor();
  const bool gfx = h.ring.kind() == CpRingKind::kGfx;
  const uint32_t rptr = gfx ? mqd_gfx::kCpGfxHqdRptr : mqd_compute::kCpHqdPqRptr;
  const uint32_t lo = gfx ? mqd_gfx::kCpGfxHqdWptr : mqd_compute::kCpHqdPqWptrLo;
  const uint32_t hi = gfx ? mqd_gfx::kCpGfxHqdWptrHi : mqd_compute::kCpHqdPqWptrHi;
  CHECK(d[rptr] == position && d[lo] == static_cast<uint32_t>(wptr_before) && d[hi] == static_cast<uint32_t>(wptr_before >> 32));
  uint32_t differing = 0;
  for (uint32_t i = 0; i < d.size(); ++i) differing += (i != rptr && i != lo && i != hi && d[i] != h.saved[i]);
  CHECK(differing == 0);
  // Everything outside the ring test written after the restore is zero (the hung fence is gone).
  const ArrayView<uint32_t> words = h.ring.ring_words();
  uint32_t nonzero = 0;
  for (uint32_t i = 0; i < words.size(); ++i) {
    const uint32_t from_start = (i - position) & (h.ring.dwords() - 1);
    nonzero += from_start >= kPm4AlignDwords && words[i] != 0;
  }
  CHECK(nonzero == 0);
}

void attach(Rig& rig, uint32_t index, RemappedEngine& engine) {
  rig.doorbells.define(doorbell::byte_offset(index)).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
}

void test_recover_compute_by_registers() {
  // Scheduler firmware 0x8C: below the RESET gate (0x8D), so MES refuses and the register form runs.
  Rig rig(0x8C);
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  HungRing h(rig, CpRingKind::kCompute, doorbell::kComputeRing0, 1, 2);
  RemappedEngine after(rig, h.ring);
  attach(rig, doorbell::kComputeRing0, after);
  uint32_t selected = 0;
  rig.gpu.regs.define(rig.gpu.at(reg::kSpiComputeQueueReset)).on_write([&](uint64_t) {
    selected = peek(rig.gpu, reg::kGrbmGfxCntl);
    rig.gpu.regs.poke(rig.gpu.at(reg::kCpHqdActive), 0);
  });
  const uint64_t wptr = h.ring.ring()->write_pointer();
  const size_t frames = rig.scheduler_engine->frames.size();
  ResetContext context = rig.reset_context();
  ResetMethod method;
  method.kernel_queue_reset = true;
  method.mes_queue_reset = true;
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 1, 2}, method) == QueueResetStatus::kOk);
  CHECK(selected == GrbmBanks::value(kMeMec, 1, 2, 0) && writes(rig.gpu, reg::kCpHqdDequeueRequest).back() == 2);
  check_restored(h, after, wptr);
  // MES saw no RESET (refused before sending) and one ADD_QUEUE: the mapping again.
  CHECK(rig.scheduler_engine->frames.size() == frames + 1 && rig.scheduler_engine->frames.back().opcode == L.op_add_queue);
  CHECK(FakeNavi4xMesEngine::field(rig.scheduler_engine->frames.back().words, L.add_queue.mqd_addr) == h.ring.mqd_address());
  CHECK(peek(rig.gpu, reg::kScratchReg0) == kRingTestValue && h.ring.ring()->ready());
  CHECK(rig.scheduler_engine->errors.empty() && rig.safe.depth() == 0);
  // Submissions work again.
  uint64_t sequence = 0;
  CHECK(h.ring.ring_test() == CpStatus::kOk && after.errors.empty());
  CHECK(h.ring.emit_fence(false, &sequence) == CpStatus::kOk && sequence == h.pending + 1);
}

void test_recover_by_mes() {
  Rig rig(0x8D);
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  HungRing h(rig, CpRingKind::kCompute, doorbell::kComputeRing0, 0, 1);
  RemappedEngine after(rig, h.ring);
  attach(rig, doorbell::kComputeRing0, after);
  const uint64_t wptr = h.ring.ring()->write_pointer();
  rig.gpu.regs.clear_log();
  ResetContext context = rig.reset_context();
  ResetMethod method;
  method.kernel_queue_reset = true;
  method.mes_queue_reset = true;
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 0, 1}, method) == QueueResetStatus::kOk);
  const auto& frames = rig.scheduler_engine->frames;
  CHECK(frames.size() >= 2 && frames[frames.size() - 2].opcode == L.op_reset && frames.back().opcode == L.op_add_queue);
  const std::vector<uint32_t>& reset = frames[frames.size() - 2].words;
  CHECK(FakeNavi4xMesEngine::field(reset, L.reset.reset_queue_only) == 1);
  CHECK(FakeNavi4xMesEngine::field(reset, L.reset.doorbell_offset) == doorbell::dword_index(doorbell::kComputeRing0));
  CHECK(FakeNavi4xMesEngine::field(reset, L.reset.queue_type) == L.queue_compute);
  CHECK(writes(rig.gpu, reg::kSpiComputeQueueReset).empty() && writes(rig.gpu, reg::kRlcSafeMode).empty());
  check_restored(h, after, wptr);

  // A graphics kernel ring through MES: reset_legacy_gfx with the queue's pipe, queue, descriptor, doorbell and write pointer.
  HungRing g(rig, CpRingKind::kGfx, doorbell::kGfxRing0, 0, 0);
  RemappedEngine gafter(rig, g.ring);
  attach(rig, doorbell::kGfxRing0, gafter);
  const uint64_t gwptr = g.ring.ring()->write_pointer();
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&g.ring, 0, 0}, method) == QueueResetStatus::kOk);
  const std::vector<uint32_t>& greset = frames[frames.size() - 2].words;
  CHECK(frames[frames.size() - 2].opcode == L.op_reset && FakeNavi4xMesEngine::field(greset, L.reset.reset_legacy_gfx) == 1);
  CHECK(FakeNavi4xMesEngine::field(greset, L.reset.mqd_mc_addr_lp) == g.ring.mqd_address());
  CHECK(FakeNavi4xMesEngine::field(greset, L.reset.wptr_addr_lp) == g.ring.wptr_address());
  CHECK(FakeNavi4xMesEngine::field(greset, L.reset.doorbell_offset_lp) == doorbell::dword_index(doorbell::kGfxRing0));
  CHECK(FakeNavi4xMesEngine::field(greset, L.reset.vmid_id_lp) == 0);
  check_restored(g, gafter, gwptr);

  // MES fails the RESET: reported as a reset that did not happen; nothing restored or mapped.
  HungRing f(rig, CpRingKind::kCompute, doorbell::kComputeRing0 + 1, 0, 2);
  rig.scheduler_engine->fail_opcode = L.op_reset;
  const size_t before = frames.size();
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&f.ring, 0, 2}, method) == QueueResetStatus::kTimeout);
  CHECK(frames.size() == before + 1 && !f.ring.fences()->signalled(f.pending));
  rig.scheduler_engine->fail_opcode = 0xFFFFFFFFu;
  CHECK(rig.scheduler_engine->errors.empty());
}

void test_recover_gfx_by_registers_and_refusals() {
  Rig rig(0x8C);
  HungRing h(rig, CpRingKind::kGfx, doorbell::kGfxRing0, 0, 0);
  RemappedEngine after(rig, h.ring);
  attach(rig, doorbell::kGfxRing0, after);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpGfxHqdActive), 1);
  rig.gpu.regs.define(rig.gpu.at(reg::kCpVmidReset)).on_write([&](uint64_t) { rig.gpu.regs.poke(rig.gpu.at(reg::kCpGfxHqdActive), 0); });
  ResetContext context = rig.reset_context();
  ResetMethod none;
  rig.gpu.regs.clear_log();
  // Neither method allowed: nothing touched, the ring still hung.
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 0, 0}, none) == QueueResetStatus::kUnsupported);
  CHECK(rig.gpu.regs.write_count() == 0 && !h.ring.fences()->signalled(h.pending));
  // Only MES allowed, but the firmware is too old.
  ResetMethod mes_only;
  mes_only.mes_queue_reset = true;
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 0, 0}, mes_only) == QueueResetStatus::kUnsupported);
  CHECK(!h.ring.fences()->signalled(h.pending));
  // Bad slots.
  ResetMethod registers;
  registers.kernel_queue_reset = true;
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{nullptr, 0, 0}, registers) == QueueResetStatus::kBadQueue);
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 2, 0}, registers) == QueueResetStatus::kBadQueue);
  AmdNavi4xCpRing kiq(rig.context(), CpRingKind::kKiq, doorbell::kKiq);
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&kiq, 0, 0}, registers) == QueueResetStatus::kUnsupported);
  AmdNavi4xCpRing unbuilt(rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0);
  CHECK(unbuilt.initialize(512) == CpStatus::kOk && unbuilt.restore_after_reset() == CpStatus::kNotReady);
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&unbuilt, 0, 0}, registers) == QueueResetStatus::kBadQueue);
  CHECK(rig.gpu.regs.write_count() == 0);
  // The register form for the graphics ring: CP_VMID_RESET for VMID 0, pipe 0, queue 0.
  const uint64_t wptr = h.ring.ring()->write_pointer();
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&h.ring, 0, 0}, registers) == QueueResetStatus::kOk);
  CHECK(writes(rig.gpu, reg::kCpVmidReset) == std::vector<uint64_t>({1u | 1u << 16}));
  check_restored(h, after, wptr);
  // The register reset times out: reported, the ring left as it was.
  HungRing s(rig, CpRingKind::kGfx, doorbell::kGfxRing1, 0, 1);
  rig.gpu.regs.define(rig.gpu.at(reg::kCpVmidReset)).on_write([](uint64_t) {});
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpGfxHqdActive), 1);
  context.timeout_us = 300;
  CHECK(recover_kernel_ring(context, *rig.mes, KernelRingSlot{&s.ring, 0, 1}, registers) == QueueResetStatus::kTimeout);
  CHECK(!s.ring.fences()->signalled(s.pending) && rig.safe.depth() == 0);
}

void test_recover_pipes() {
  Rig rig(0x8C);
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  // Two compute rings on pipe 1.
  HungRing a(rig, CpRingKind::kCompute, doorbell::kComputeRing0, 1, 0);
  HungRing b(rig, CpRingKind::kCompute, doorbell::kComputeRing0 + 1, 1, 1);
  RemappedEngine a_after(rig, a.ring), b_after(rig, b.ring);
  attach(rig, doorbell::kComputeRing0, a_after);
  attach(rig, doorbell::kComputeRing0 + 1, b_after);
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpMecRs64InstrPntr), 0x40000 >> 2);
  const uint64_t a_wptr = a.ring.ring()->write_pointer(), b_wptr = b.ring.ring()->write_pointer();
  const size_t before = rig.scheduler_engine->frames.size();
  ResetContext context = rig.reset_context();
  const KernelRingSlot slots[] = {{&a.ring, 1, 0}, {&b.ring, 1, 1}};
  CHECK(recover_compute_pipe(context, *rig.mes, 1, 0x40000, ArrayView<const KernelRingSlot>(slots)) == QueueResetStatus::kOk);
  std::vector<uint32_t> ops;
  for (size_t i = before; i < rig.scheduler_engine->frames.size(); ++i) ops.push_back(rig.scheduler_engine->frames[i].opcode);
  CHECK(ops == std::vector<uint32_t>({L.op_remove_queue, L.op_remove_queue, L.op_add_queue, L.op_add_queue}));
  CHECK(writes(rig.gpu, reg::kCpMecRs64Cntl).size() >= 2);
  check_restored(a, a_after, a_wptr);
  check_restored(b, b_after, b_wptr);
  // A ring on another pipe is refused before anything happens; a pipe that does not restart is reported.
  const KernelRingSlot wrong[] = {{&a.ring, 0, 0}};
  CHECK(recover_compute_pipe(context, *rig.mes, 1, 0x40000, ArrayView<const KernelRingSlot>(wrong)) == QueueResetStatus::kBadQueue);
  CHECK(recover_compute_pipe(context, *rig.mes, 1, 0x50000, ArrayView<const KernelRingSlot>(slots)) == QueueResetStatus::kNotRestarted);

  // The graphics pipe: the hung ring and another on the same pipe.
  HungRing g0(rig, CpRingKind::kGfx, doorbell::kGfxRing0, 0, 0);
  HungRing g1(rig, CpRingKind::kGfx, doorbell::kGfxRing1, 0, 1);
  RemappedEngine g0_after(rig, g0.ring), g1_after(rig, g1.ring);
  attach(rig, doorbell::kGfxRing0, g0_after);
  attach(rig, doorbell::kGfxRing1, g1_after);
  const uint64_t g0_wptr = g0.ring.ring()->write_pointer(), g1_wptr = g1.ring.ring()->write_pointer();
  rig.gpu.regs.clear_log();
  const size_t gbefore = rig.scheduler_engine->frames.size();
  const KernelRingSlot gslots[] = {{&g0.ring, 0, 0}, {&g1.ring, 0, 1}};
  CHECK(recover_gfx_pipe(context, *rig.mes, gslots[0], ArrayView<const KernelRingSlot>(gslots)) == QueueResetStatus::kOk);
  ops.clear();
  for (size_t i = gbefore; i < rig.scheduler_engine->frames.size(); ++i) ops.push_back(rig.scheduler_engine->frames[i].opcode);
  CHECK(ops == std::vector<uint32_t>({L.op_remove_queue, L.op_add_queue, L.op_add_queue}));   // only the healthy one unmapped
  CHECK(writes(rig.gpu, reg::kCpMeCntl).size() == 2);
  check_restored(g0, g0_after, g0_wptr);
  check_restored(g1, g1_after, g1_wptr);
  const KernelRingSlot gwrong[] = {{&g1.ring, 1, 1}};
  CHECK(recover_gfx_pipe(context, *rig.mes, gslots[0], ArrayView<const KernelRingSlot>(gwrong)) == QueueResetStatus::kBadQueue);
  CHECK(recover_gfx_pipe(context, *rig.mes, KernelRingSlot{&a.ring, 0, 0}, ArrayView<const KernelRingSlot>()) ==
        QueueResetStatus::kBadQueue);
  CHECK(rig.scheduler_engine->errors.empty());
}

}  // namespace

int main() {
  test_compute_queue();
  test_gfx_queue();
  test_gfx_pipe();
  test_compute_pipe();
  test_recover_compute_by_registers();
  test_recover_by_mes();
  test_recover_gfx_by_registers_and_refusals();
  test_recover_pipes();
  if (g_failed) {
    printf("AmdNavi4xResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xResetTest: all passed\n");
  return 0;
}
