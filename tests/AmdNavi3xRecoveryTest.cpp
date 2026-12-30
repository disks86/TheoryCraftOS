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

// Host test of the recovery ladder of a GC 11 device (AmdNavi3xRecovery over AmdCoreRecovery; Navi3x.md 15.4, AmdgpuCore.md 15.2 and
// 15.4): kernel gfx, compute and SDMA rings run by engine models, a scripted hardware side (IRecoveryEngines) and AmdCore's sequencer over
// recording blocks. A hung job recovered by soft recovery (its waves killed, the job still failed), by the queue reset (the guilty job
// left out, the innocent ones written again and finished), by the IP soft reset after a failed queue reset, by the full reset (blocks
// suspended and resumed in order, the IB tests on every ring, the jobs written again, or failed after lost VRAM), a faulted ring, a fatal
// error, every failure of the full reset ending in a lost device, and recovery while other threads submit.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRecovery.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace amd_core = hardware::amd_core;
using amd_core::RecoveryLevel;
using amd_core::RecoveryStep;
using amd_core::RecoveryTrigger;
using amd_core::pm4::type3_header;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;
constexpr uint32_t kTestOffsetWords = 512;   // the IB-test page inside the IB memory (2 KiB in: 256-byte aligned)

amd_core::RingConfig ring_config(amd_core::RingType type, uint32_t doorbell) {
  amd_core::RingConfig c;
  c.type = type;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell;
  c.doorbell_64 = true;
  return c;
}

// An SDMA 6 kernel queue: NOP, linear WRITE, INDIRECT (followed into the IB memory), FENCE, TRAP; memory is the write-back and IB pages.
class SdmaModel {
 public:
  SdmaModel(RegisterModel& doorbells, uint32_t slot, ArrayView<uint32_t> ring, std::vector<uint32_t>& wb, std::vector<uint32_t>& ib)
      : ring_(ring), wb_(wb), ib_(ib) {
    doorbells.define(uint64_t{slot} * 4).width(8).on_write([this](uint64_t value) { run(value >> 2); });
  }
  bool stalled = false;
  uint32_t unknown = 0, writes = 0;
  void restart() { rptr_ = 0; }

 private:
  uint32_t* memory(uint64_t address) {
    if (address >= kWbGpu && (address - kWbGpu) / 4 < wb_.size()) return &wb_[(address - kWbGpu) / 4];
    if (address >= kIbGpu && (address - kIbGpu) / 4 < ib_.size()) return &ib_[(address - kIbGpu) / 4];
    return nullptr;
  }
  // Words from `start` of the ring (wrapping) or of the IB memory.
  struct Stream {
    const uint32_t* words;
    uint64_t size;
    uint64_t start;
    bool wrap;
    uint32_t operator()(uint64_t i) const {
      const uint64_t at = start + i;
      if (wrap) return words[at & (size - 1)];
      return at < size ? words[at] : 0;
    }
  };
  // One packet at `at(0)`; returns its words.
  uint64_t execute(const Stream& at, bool top) {
    const uint32_t header = at(0);
    switch (header & 0xFF) {
      case 0: return 1 + ((header >> 16) & 0x3FFF);
      case 2: {
        ++writes;
        const uint64_t address = at(1) | uint64_t{at(2)} << 32;
        const uint32_t count = (at(3) & 0xFFFFF) + 1;
        for (uint32_t i = 0; i < count; ++i)
          if (uint32_t* m = memory(address + 4ull * i)) __atomic_store_n(m, at(4 + i), __ATOMIC_RELEASE);
        return 4 + count;
      }
      case 4: {
        if (!top) break;
        const uint64_t address = at(1) | uint64_t{at(2)} << 32;
        const uint32_t size = at(3) & 0xFFFFF;
        if (address < kIbGpu || (address - kIbGpu) / 4 + size > ib_.size()) {
          ++unknown;
          return 6;
        }
        const uint64_t base = (address - kIbGpu) / 4;
        uint64_t done = 0;
        while (done < size) done += execute(Stream{ib_.data(), ib_.size(), base + done, false}, false);
        return 6;
      }
      case 5: {
        const uint64_t address = at(1) | uint64_t{at(2)} << 32;
        if (uint32_t* m = memory(address)) __atomic_store_n(m, at(3), __ATOMIC_RELEASE);
        return 4;
      }
      case 6: return 2;
      default: break;
    }
    ++unknown;
    return 1;
  }
  void run(uint64_t wptr) {
    if (stalled) return;
    while (rptr_ < wptr) rptr_ += execute(Stream{ring_.data(), ring_.size(), rptr_, true}, true);
  }
  ArrayView<uint32_t> ring_;
  std::vector<uint32_t>& wb_;
  std::vector<uint32_t>& ib_;
  uint64_t rptr_ = 0;
};

// The blocks of the sequencer: each records its stages in one log.
struct Block final : amd_core::IAmdBlock {
  Block(amd_core::BlockGroup g, const char* n, std::string& l) : grp(g), name(n), log(l) {}
  amd_core::BlockGroup grp;
  const char* name;
  std::string& log;
  bool fail_resume = false;
  amd_core::BlockGroup group() const override { return grp; }
  bool sw_init() override { return true; }
  bool hw_init() override { return true; }
  bool late_init() override {
    log += std::string("L") + name + " ";
    return true;
  }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  bool suspend() override {
    log += std::string("S") + name + " ";
    return true;
  }
  bool resume() override {
    log += std::string("R") + name + " ";
    return !fail_resume;
  }
  void hw_fini() override {}
  void sw_fini() override {}
};

struct Platform final : amd_core::IBringUpPlatform {
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override { return true; }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {}
};

struct Rig;

// The scripted hardware side. A reset that "works" empties the rings it names and lets their engines run from word 0 again.
struct Engines final : IRecoveryEngines {
  explicit Engines(Rig& r) : rig(r) {}
  Rig& rig;
  bool vf = false;
  bool kill_unsticks = false;   // the kill lets the hung engine finish
  bool queue_reset_ok = true, soft_reset_ok = true, chip_ok = true, post_ok = true;
  bool wipe_gart = false;       // the chip reset clears the GART table (VRAM lost)
  bool give_memory = true;
  bool stall_compute_after_reset = false;
  uint32_t kills = 0, queue_resets = 0, soft_resets = 0, chip_resets = 0, posts = 0, lost = 0;
  amd_core::ResetMethod method = amd_core::ResetMethod::kLegacy;
  uint32_t last_ring = 0xFFFFFFFFu;
  std::vector<uint8_t> gart = std::vector<uint8_t>(64, 0x5A);

  bool soft_recovery_supported() override { return !vf; }
  void kill_waves(uint32_t vmid) override;
  bool reset_queue(uint32_t ring, uint32_t* affected) override;
  bool soft_reset(uint32_t ring, uint32_t* affected) override;
  bool reset_chip(amd_core::ResetMethod m) override;
  bool post() override {
    ++posts;
    return post_ok;
  }
  ConstByteView gart_table() override { return ConstByteView(gart.data(), gart.size()); }
  void vram_lost() override { ++lost; }
  ArrayView<uint32_t> ib_test_memory(uint64_t* gpu) override;
};

struct Rig {
  RegisterModel mmio{"gc", 0x100000};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(1024, 0);
  std::vector<uint32_t> gfx_words = std::vector<uint32_t>(2048, 0), compute_words = std::vector<uint32_t>(2048, 0),
                        sdma_words = std::vector<uint32_t>(2048, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing gfx{ring_config(amd_core::RingType::kGfx, 0x10), ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), kRingGpu, wb,
                            core, &doorbells};
  amd_core::AmdCoreRing compute{ring_config(amd_core::RingType::kCompute, 0x20),
                                ArrayView<uint32_t>(compute_words.data(), compute_words.size()), kRingGpu + 0x10000, wb, core, &doorbells};
  amd_core::AmdCoreRing sdma{ring_config(amd_core::RingType::kSdma, 0x30), ArrayView<uint32_t>(sdma_words.data(), sdma_words.size()),
                             kRingGpu + 0x20000, wb, core, &doorbells};
  FakeAmdNavi3xCp gfx_cp{mmio, doorbells, 0x10, ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp compute_cp{mmio, doorbells, 0x20, ArrayView<uint32_t>(compute_words.data(), compute_words.size()), wb_words, kWbGpu,
                             ib_words, kIbGpu};
  SdmaModel sdma_engine{doorbells, 0x30, ArrayView<uint32_t>(sdma_words.data(), sdma_words.size()), wb_words, ib_words};
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  drivertest::DmaArena allocator{1u << 20};
  AmdNavi3xKernelRings rings{gc, allocator, time, 50'000};
  std::string log;
  Block common{amd_core::BlockGroup::kCommon, "common", log}, gmc{amd_core::BlockGroup::kGmc, "gmc", log},
      ih{amd_core::BlockGroup::kIh, "ih", log}, gfxb{amd_core::BlockGroup::kGc, "gc", log}, sdmab{amd_core::BlockGroup::kSdma, "sdma", log};
  amd_core::IAmdBlock* list[5] = {&common, &gmc, &ih, &gfxb, &sdmab};
  Platform platform;
  amd_core::AmdCoreBringUp blocks{ArrayView<amd_core::IAmdBlock* const>(list, 5), platform, true, false};
  amd_core::ResetMagic magic;
  Engines engines{*this};
  // (mode 2: VRAM is lost only when the magic says so)
  AmdNavi3xRecovery recovery{rings, engines, blocks, magic, time, amd_core::ResetMethod::kMode2};

  Rig() {
    CHECK(gfx.init() == amd_core::RingError::kNone && compute.init() == amd_core::RingError::kNone && sdma.init() == amd_core::RingError::kNone);
    gfx_cp.set_rptr_slot(gfx.rptr_slot());
    compute_cp.set_rptr_slot(compute.rptr_slot());
    KernelQueueSlot g, c;
    g.type = amd_core::MesQueueType::kGfx;
    c.type = amd_core::MesQueueType::kCompute;
    c.me = 1;
    c.pipe = 1;
    CHECK(rings.add_cp_ring(gfx, g) && rings.add_cp_ring(compute, c) && rings.add_sdma_ring(sdma, 0));
    CHECK(blocks.init().ok && blocks.late_init().ok && magic.record(engines.gart_table()));
    log.clear();
  }
  // Ring i emptied and its engine back at word 0, running.
  void reprogram(uint32_t i) {
    amd_core::AmdCoreRing& r = i == 0 ? gfx : i == 1 ? compute : sdma;
    CHECK(r.init() == amd_core::RingError::kNone);
    if (i == 0) {
      gfx_cp.restart();
      gfx_cp.stalled = false;
    } else if (i == 1) {
      compute_cp.restart();
      compute_cp.stalled = false;
    } else {
      sdma_engine.restart();
      sdma_engine.stalled = false;
    }
  }
  void stall(uint32_t i, bool on) {
    if (i == 0) gfx_cp.stalled = on;
    if (i == 1) compute_cp.stalled = on;
    if (i == 2) sdma_engine.stalled = on;
  }
  // A NOP IB at `offset` (32-byte aligned for SDMA).
  JobIb ib(uint32_t offset, bool sdma_ring) {
    if (sdma_ring) {
      ib_words[offset] = 0;   // SDMA NOP of one word
      return JobIb{kIbGpu + 4ull * offset, 1};
    }
    ib_words[offset] = type3_header(0x10, 2);
    return JobIb{kIbGpu + 4ull * offset, 4};
  }
  uint64_t submit(uint32_t ring, uint32_t offset) {
    const JobIb j[] = {ib(offset, ring == 2)};
    uint64_t seq = 0;
    CHECK(rings.submit(ring, ArrayView<const JobIb>(j, 1), &seq) == RingSubmitStatus::kOk);
    return seq;
  }
};

void Engines::kill_waves(uint32_t vmid) {
  ++kills;
  CHECK(vmid == 0);
  if (kill_unsticks) {
    rig.gfx_cp.stalled = false;
    rig.gfx.publish();   // (the engine goes on from where it stopped)
  }
}
bool Engines::reset_queue(uint32_t ring, uint32_t* affected) {
  ++queue_resets;
  last_ring = ring;
  *affected = 0;
  if (!queue_reset_ok) return false;
  rig.reprogram(ring);
  *affected = 1u << ring;
  return true;
}
bool Engines::soft_reset(uint32_t ring, uint32_t* affected) {
  ++soft_resets;
  *affected = 0;
  if (!soft_reset_ok) return false;
  // A GFX soft reset programs every CP ring again; an SDMA one its own ring.
  if (ring == 2) {
    rig.reprogram(2);
    *affected = 4;
  } else {
    rig.reprogram(0);
    rig.reprogram(1);
    *affected = 3;
  }
  return true;
}
bool Engines::reset_chip(amd_core::ResetMethod m) {
  ++chip_resets;
  method = m;
  if (!chip_ok) return false;
  if (wipe_gart) gart.assign(64, 0);
  // The blocks' resume programs every ring again.
  for (uint32_t i = 0; i < 3; ++i) rig.reprogram(i);
  if (stall_compute_after_reset) rig.compute_cp.stalled = true;
  return true;
}
ArrayView<uint32_t> Engines::ib_test_memory(uint64_t* gpu) {
  if (!give_memory) return ArrayView<uint32_t>();
  *gpu = kIbGpu + 4ull * kTestOffsetWords;
  return ArrayView<uint32_t>(rig.ib_words.data() + kTestOffsetWords, AmdNavi3xKernelRings::kIbTestWords);
}

void test_nothing_hung() {
  Rig rig;
  const uint64_t seq = rig.submit(0, 0);
  CHECK(rig.rings.wait(0, seq, 1000) == RingSubmitStatus::kOk);
  CHECK(!rig.recovery.check() && rig.recovery.recoveries() == 0 && rig.engines.kills == 0);
  // A slow job younger than the job time-out is not hung.
  rig.stall(0, true);
  rig.submit(0, 8);
  rig.time.advance(10'000);
  CHECK(!rig.recovery.check());
}

void test_soft_recovery() {
  Rig rig;
  rig.stall(0, true);
  const uint64_t s1 = rig.submit(0, 0), s2 = rig.submit(0, 8);
  rig.time.advance(60'000);
  rig.engines.kill_unsticks = true;
  const Optional<RecoveryReport> report = rig.recovery.check();
  CHECK(report && report->result.recovered && report->result.level == RecoveryLevel::kSoftRecovery && report->ring == 0 &&
        report->guilty == s1);
  CHECK(rig.engines.kills >= 1 && rig.engines.queue_resets == 0 && rig.log.empty());
  // The guilty job fails although its fence came; the next one finishes; the ring was never stopped.
  CHECK(rig.rings.wait(0, s1, 1000) == RingSubmitStatus::kFailed && rig.rings.wait(0, s2, 1000) == RingSubmitStatus::kOk);
  CHECK(!rig.rings.stopped(0) && rig.recovery.recoveries() == 1 && !rig.recovery.lost());
  // A kill that does not help: 10 ms of kills, then the queue reset.
  Rig hard;
  hard.stall(0, true);
  const uint64_t h1 = hard.submit(0, 0);
  hard.time.advance(60'000);
  const uint64_t t0 = hard.time.now_us();
  const Optional<RecoveryReport> r2 = hard.recovery.check();
  CHECK(r2 && r2->result.recovered && r2->result.level == RecoveryLevel::kQueueReset && hard.engines.kills > 1);
  CHECK(hard.time.now_us() - t0 >= amd_core::AmdCoreRecovery::kSoftRecoveryUs && hard.rings.wait(0, h1, 1000) == RingSubmitStatus::kFailed);
  // No soft recovery on a VF, nor on SDMA.
  Rig vf;
  vf.engines.vf = true;
  vf.stall(1, true);
  vf.submit(1, 0);
  vf.time.advance(60'000);
  CHECK(vf.recovery.check()->result.level == RecoveryLevel::kQueueReset && vf.engines.kills == 0 && vf.engines.last_ring == 1);
  Rig sd;
  sd.stall(2, true);
  sd.submit(2, 0);
  sd.time.advance(60'000);
  CHECK(sd.recovery.check()->result.level == RecoveryLevel::kQueueReset && sd.engines.kills == 0 && sd.engines.last_ring == 2);
}

void test_queue_reset() {
  Rig rig;
  rig.engines.vf = true;   // straight to the queue reset
  rig.stall(0, true);
  const uint64_t s1 = rig.submit(0, 0), s2 = rig.submit(0, 8), s3 = rig.submit(0, 16);
  // The compute ring has a job in flight too; it is stopped and restarted, not reset.
  rig.stall(1, true);
  const uint64_t c1 = rig.submit(1, 24);
  rig.time.advance(60'000);
  // (the gfx ring is the first hung one)
  const Optional<RecoveryReport> report = rig.recovery.check();
  CHECK(report && report->result.level == RecoveryLevel::kQueueReset && report->ring == 0 && report->guilty == s1 && rig.engines.last_ring == 0);
  CHECK(rig.rings.wait(0, s1, 1000) == RingSubmitStatus::kFailed);
  CHECK(rig.rings.wait(0, s2, 1000) == RingSubmitStatus::kOk && rig.rings.wait(0, s3, 1000) == RingSubmitStatus::kOk);
  CHECK(!rig.rings.stopped(0) && !rig.rings.stopped(1) && !rig.rings.stopped(2) && rig.log.empty());
  // The compute ring was not touched: its job is still waiting for its engine, then finishes.
  CHECK(rig.rings.wait(1, c1, 10) == RingSubmitStatus::kTimeout);
  rig.compute_cp.stalled = false;
  rig.compute.publish();
  CHECK(rig.rings.wait(1, c1, 1000) == RingSubmitStatus::kOk);
  // New jobs run on the reset ring.
  const uint64_t s4 = rig.submit(0, 32);
  CHECK(rig.rings.wait(0, s4, 1000) == RingSubmitStatus::kOk);

  // A faulted ring (a bad opcode interrupt) with no job left is recovered as well, and its mark cleared.
  rig.compute_cp.stalled = true;
  CHECK(rig.rings.note_fault(1, 1, 0).value_or(9) == 1);
  const Optional<RecoveryReport> fault = rig.recovery.check();
  CHECK(fault && fault->result.recovered && fault->ring == 1 && fault->guilty == 0 && !rig.rings.faulted(1));
  CHECK(!rig.recovery.check());
}

void test_soft_reset_ip() {
  Rig rig;
  rig.engines.vf = true;
  rig.engines.queue_reset_ok = false;
  rig.stall(0, true);
  rig.stall(1, true);
  const uint64_t s1 = rig.submit(0, 0), s2 = rig.submit(0, 8), c1 = rig.submit(1, 16);
  rig.time.advance(60'000);
  const Optional<RecoveryReport> report = rig.recovery.check();
  CHECK(report && report->result.level == RecoveryLevel::kIpSoftReset && rig.engines.queue_resets == 1 && rig.engines.soft_resets == 1);
  // The GFX soft reset reprogrammed both CP rings: the compute job, innocent, runs again and finishes.
  CHECK(rig.rings.wait(0, s1, 1000) == RingSubmitStatus::kFailed && rig.rings.wait(0, s2, 1000) == RingSubmitStatus::kOk &&
        rig.rings.wait(1, c1, 1000) == RingSubmitStatus::kOk && rig.log.empty());
}

void test_full_reset() {
  Rig rig;
  rig.engines.vf = true;
  rig.engines.queue_reset_ok = false;
  rig.engines.soft_reset_ok = false;
  rig.stall(0, true);
  rig.stall(2, true);
  const uint64_t s1 = rig.submit(0, 0), s2 = rig.submit(0, 8), d1 = rig.submit(2, 32);
  rig.time.advance(60'000);
  const Optional<RecoveryReport> report = rig.recovery.check();
  CHECK(report && report->result.recovered && report->result.level == RecoveryLevel::kFullReset && !report->result.vram_lost);
  CHECK(rig.engines.chip_resets == 1 && rig.engines.method == amd_core::ResetMethod::kMode2 && rig.engines.posts == 1 && rig.engines.lost == 0);
  // 15.4: suspend backwards, phase 1 (COMMON, GMC, IH), then the rest, then late init (no new magic: VRAM was kept).
  CHECK(rig.log == "Ssdma Sgc Sih Sgmc Scommon Rcommon Rgmc Rih Rgc Rsdma Lcommon Lgmc Lih Lgc Lsdma ");
  // The IB tests ran on every ring (the test word holds the pattern); the innocent jobs of both hung rings ran again.
  CHECK(report->ib_test_failures == 0 && rig.ib_words[kTestOffsetWords + 8] == 0xDEADBEEF && rig.sdma_engine.writes >= 1);
  CHECK(rig.rings.wait(0, s1, 1000) == RingSubmitStatus::kFailed && rig.rings.wait(0, s2, 1000) == RingSubmitStatus::kOk &&
        rig.rings.wait(2, d1, 1000) == RingSubmitStatus::kOk);
  CHECK(!rig.rings.stopped(0) && !rig.rings.stopped(1) && !rig.rings.stopped(2) && !rig.recovery.lost());

  // A fatal error goes straight to the full reset; VRAM lost: the counter goes up, a new magic is recorded, unfinished jobs fail.
  Rig lost;
  lost.engines.wipe_gart = true;
  lost.stall(1, true);
  const uint64_t c1 = lost.submit(1, 0);
  const RecoveryReport fatal = lost.recovery.recover(RecoveryTrigger::kRasFatal);
  CHECK(fatal.result.recovered && fatal.result.level == RecoveryLevel::kFullReset && fatal.result.vram_lost && fatal.ring == 0xFFFFFFFFu);
  CHECK(lost.engines.kills == 0 && lost.engines.queue_resets == 0 && lost.engines.lost == 1 && lost.recovery.vram_lost_count() == 1);
  CHECK(lost.magic.matches(lost.engines.gart_table()) && lost.rings.wait(1, c1, 1000) == RingSubmitStatus::kFailed);
  const uint64_t c2 = lost.submit(1, 8);
  CHECK(lost.rings.wait(1, c2, 1000) == RingSubmitStatus::kOk);
}

void test_full_reset_failures() {
  for (int n = 0; n < 4; ++n) {
    Rig rig;
    RecoveryStep want = RecoveryStep::kNone;
    if (n == 0) {
      rig.engines.chip_ok = false;
      want = RecoveryStep::kReset;
    } else if (n == 1) {
      rig.engines.post_ok = false;
      want = RecoveryStep::kPost;
    } else if (n == 2) {
      rig.ih.fail_resume = true;
      want = RecoveryStep::kResumePhase1;
    } else {
      rig.engines.give_memory = false;
      want = RecoveryStep::kIbTests;
    }
    rig.stall(0, true);
    const uint64_t s1 = rig.submit(0, 0);
    const RecoveryReport report = rig.recovery.recover(RecoveryTrigger::kUserRequest);
    CHECK(!report.result.recovered && report.result.failed_step == want);
    // The device is lost: every ring stopped, every job failed, no further recovery.
    CHECK(rig.recovery.lost() && rig.rings.stopped(0) && rig.rings.stopped(1) && rig.rings.stopped(2));
    CHECK(rig.rings.wait(0, s1, 10) == RingSubmitStatus::kFailed);
    uint64_t seq = 0;
    const JobIb j[] = {rig.ib(64, false)};
    CHECK(rig.rings.submit(0, ArrayView<const JobIb>(j, 1), &seq) == RingSubmitStatus::kStopped);
    rig.time.advance(100'000);
    CHECK(!rig.recovery.check());
    const RecoveryReport again = rig.recovery.recover(RecoveryTrigger::kUserRequest);
    CHECK(!again.result.recovered && again.result.level == RecoveryLevel::kNone);
  }
  // A ring whose IB test fails: the recovery fails at the IB tests, that ring is marked not ready.
  Rig bad;
  bad.engines.stall_compute_after_reset = true;
  const RecoveryReport r = bad.recovery.recover(RecoveryTrigger::kUserRequest);
  CHECK(!r.result.recovered && r.result.failed_step == RecoveryStep::kIbTests && r.ib_test_failures == 1 && !bad.compute.ready());
}

// Recovery while two threads submit and wait: every job ends as done, failed or refused (stopped), none hangs, nothing is lost.
void test_threads() {
  Rig rig;
  rig.engines.vf = true;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> done{0}, failed{0}, refused{0};
  // (the CP model runs in the committing thread under the ring's lock; the recovery takes the same lock around its writes)
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      const uint32_t ring = t == 0 ? 1u : 2u;
      const JobIb j[] = {rig.ib(t == 0 ? 128 : 256, ring == 2)};
      while (!stop.load()) {
        uint64_t seq = 0;
        const RingSubmitStatus s = rig.rings.submit(ring, ArrayView<const JobIb>(j, 1), &seq, 1000);
        if (s != RingSubmitStatus::kOk) {
          ++refused;
          std::this_thread::yield();
          continue;
        }
        const RingSubmitStatus w = rig.rings.wait(ring, seq, 200'000);
        if (w == RingSubmitStatus::kOk) ++done;
        else ++failed;
      }
    });
  }
  for (int i = 0; i < 20; ++i) {
    const RecoveryReport r = rig.recovery.recover(RecoveryTrigger::kUserRequest);
    CHECK(r.result.recovered);
  }
  stop = true;
  for (auto& t : threads) t.join();
  CHECK(done.load() + failed.load() + refused.load() > 0 && rig.recovery.recoveries() == 20 && !rig.recovery.lost());
}

}  // namespace

int main() {
  test_nothing_hung();
  test_soft_recovery();
  test_queue_reset();
  test_soft_reset_ip();
  test_full_reset();
  test_full_reset_failures();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xRecoveryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xRecoveryTest: all passed\n");
  return 0;
}
