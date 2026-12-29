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

// Test of the SDMA block of the GC 10.3 bring-up (docs/Hardware/AMD/Navi2x.md 18, 10.3, 15.3, 15.7): the ring and slot memory in GTT,
// the hardware init (the 10.3 start, the ring test of every instance through a model F32 that reads the ring, its size and the
// read-pointer slot from the registers the driver programmed, the trap interrupt), the Van Gogh GFXOFF hold given back after the test,
// the clock gating per the flags and firmware gates, S3 suspend and resume (the rings stopped and started again, the test repeated), S0ix
// on Van Gogh (no register touched in either direction, gating left as it was), the whole block driven by AmdgpuCore's sequencer, and
// every failure path (no memory at each allocation, a ring test that never completes, a refused doorbell range, hardware init before
// software init, a dead device), each leaving no engine running and no memory allocated.
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaBlock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;
constexpr uint64_t kGpuBase = 0x0000001200000000ull;   // a GART address (above 32 bits, so the _HI registers matter)
constexpr uint32_t kPages = 64;
constexpr uint64_t kGrbmSoftReset = 0x08020;

// The byte offset of an SDMA register (instance-0 dword index) for an instance (5.2), worked out from the section, not the header.
uint64_t sdma_offset(uint32_t instance, uint32_t index) {
  const uint32_t word = instance < 2 ? 0x1260 + index + instance * 0x600 : 0x1C000 + index + (instance - 2) * 0x400;
  return uint64_t{word} * 4;
}
namespace sr {
constexpr uint32_t kPower = 0x1A, kClk = 0x1B, kCntl = 0x1C, kF32Cntl = 0x2A, kRbCntl = 0x80, kRbBase = 0x81, kRbBaseHi = 0x82;
constexpr uint32_t kRptrAddrHi = 0x88, kRptrAddrLo = 0x89, kIbCntl = 0x8A, kWptrPollHi = 0xB2, kWptrPollLo = 0xB3;
}  // namespace sr

// GTT pages handed out by the block's memory; the CPU view and the GPU address name the same host words.
class FakeMemory final : public IFwMemory {
 public:
  FakeMemory() : words(kPages * 1024, 0xA5A5A5A5u), used(kPages, false) {}
  void hdp_flush() override {}
  void hdp_invalidate() override {}
  bool allocate(uint64_t bytes, uint64_t alignment, hardware::amd_fw::Placement placement, hardware::amd_fw::GpuBuffer* out) override {
    ++allocations;
    if (fail_at != 0 && allocations == fail_at) return false;
    if (placement != hardware::amd_fw::Placement::Gtt || alignment > 4096 || bytes == 0 || bytes > 4096) {
      ++bad_requests;
      return false;
    }
    for (uint32_t p = 0; p < kPages; ++p) {
      if (used[p]) continue;
      used[p] = true;
      ++live;
      out->cpu = ByteView(reinterpret_cast<uint8_t*>(words.data() + p * 1024), 4096);
      out->gpu_address = kGpuBase + p * 4096ull;
      out->cookie = p;
      out->in_vram = false;
      return true;
    }
    return false;
  }
  void release(hardware::amd_fw::GpuBuffer& buffer) override {
    if (buffer.cookie < kPages && used[buffer.cookie]) {
      used[buffer.cookie] = false;
      --live;
    } else {
      ++bad_releases;
    }
    buffer = hardware::amd_fw::GpuBuffer();
  }
  uint64_t vram_bytes() const override { return 0; }

  uint32_t* host(uint64_t gpu) {
    if (gpu < kGpuBase || gpu - kGpuBase >= kPages * 4096ull) return nullptr;
    return words.data() + (gpu - kGpuBase) / 4;
  }

  std::vector<uint32_t> words;
  std::vector<bool> used;
  uint32_t allocations = 0, fail_at = 0, live = 0, bad_requests = 0, bad_releases = 0;
};

class Platform final : public ISdmaPlatform {
 public:
  bool set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) override {
    ranges.push_back(instance);
    (void)slot;
    (void)size;
    return !refuse;
  }
  void set_gfxoff_allowed(bool allow) override { votes.push_back(allow); }
  std::vector<uint32_t> ranges;
  std::vector<bool> votes;
  bool refuse = false;
};

Navi2xIdentity identity(Chip chip, uint32_t revision, uint32_t instances) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.sdma = IpVersion{5, 2, static_cast<uint8_t>(revision)};
  id.sdma_instances = instances;
  return id;
}

// A model of the F32: a doorbell write runs the instance's ring from the written-back read pointer to the doorbell value, with the ring
// base, size and read-pointer slot taken from the registers the driver programmed; it executes NOP and WRITE.
struct Rig {
  Rig(Navi2xIdentity identity_value, uint32_t firmware = 0, bool vf = false)
      : id(identity_value),
        bar("bar", kBarBytes),
        doorbells("doorbells", 0x1000),
        mmio(bar, time),
        gfx(mmio, *id.info),
        block(gfx, id, memory, platform, &doorbells, config_for(id, firmware, vf)) {
    for (uint32_t i = 0; i < kSdmaMaxInstances; ++i) {
      doorbells.define(uint64_t{sdma_doorbell_slot(i)} * 4).width(8).on_write([this, i](uint64_t v) { run(i, v); });
    }
  }
  static SdmaBlockConfig config_for(const Navi2xIdentity& id, uint32_t firmware, bool vf) {
    SdmaBlockConfig c;
    c.virtual_function = vf;
    c.cg_flags = vf ? 0 : id.info->cg_flags;
    c.firmware_version = firmware;
    return c;
  }
  uint64_t reg64(uint32_t i, uint32_t lo, uint32_t hi) { return bar.peek(sdma_offset(i, lo)) | bar.peek(sdma_offset(i, hi)) << 32; }

  void run(uint32_t instance, uint64_t wptr_bytes) {
    ++doorbell_writes[instance];
    if (!executing) return;
    const uint32_t rb_cntl = static_cast<uint32_t>(bar.peek(sdma_offset(instance, sr::kRbCntl)));
    if ((rb_cntl & 1) == 0) return;   // ring disabled
    const uint32_t ring_words = 1u << ((rb_cntl >> 1) & 0x1F);
    const uint64_t ring_gpu = bar.peek(sdma_offset(instance, sr::kRbBase)) << 8 | bar.peek(sdma_offset(instance, sr::kRbBaseHi)) << 40;
    uint32_t* rptr = memory.host(reg64(instance, sr::kRptrAddrLo, sr::kRptrAddrHi));
    uint32_t* wpoll = memory.host(reg64(instance, sr::kWptrPollLo, sr::kWptrPollHi));
    uint32_t* ring = memory.host(ring_gpu);
    if (!rptr || !wpoll || !ring || memory.host(ring_gpu + ring_words * 4ull - 4) == nullptr) {
      ++bad_programming;
      return;
    }
    if (*wpoll != static_cast<uint32_t>(wptr_bytes)) ++mismatches;
    uint32_t r = (*rptr >> 2) & (ring_words - 1);
    const uint32_t end = static_cast<uint32_t>(wptr_bytes >> 2) & (ring_words - 1);
    while (r != end) {
      const uint32_t header = ring[r];
      auto word = [&](uint32_t k) { return ring[(r + k) & (ring_words - 1)]; };
      uint32_t len = 1;
      if ((header & 0xFF) == 0) {
        len = ((header >> 16) & 0x3FFF) + 1;
      } else if ((header & 0xFF) == 2) {
        const uint64_t address = word(1) | uint64_t{word(2)} << 32;
        const uint32_t count = (word(3) & 0xFFFFF) + 1;
        for (uint32_t k = 0; k < count; ++k)
          if (uint32_t* p = memory.host(address + 4ull * k)) *p = word(4 + k);
        len = 4 + count;
        ++writes_executed;
      } else {
        ++unknown;
        break;
      }
      r = (r + len) & (ring_words - 1);
    }
    *rptr = static_cast<uint32_t>(wptr_bytes);
  }

  Navi2xIdentity id;
  RegisterModel bar;
  RegisterModel doorbells;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
  FakeMemory memory;
  Platform platform;
  AmdNavi2xSdmaBlock block;
  bool executing = true;
  uint32_t doorbell_writes[kSdmaMaxInstances] = {};
  uint32_t writes_executed = 0, unknown = 0, mismatches = 0, bad_programming = 0;
};

bool ring_enabled(Rig& rig, uint32_t i) { return (rig.bar.peek(sdma_offset(i, sr::kRbCntl)) & 1) != 0; }
bool trap_enabled(Rig& rig, uint32_t i) { return (rig.bar.peek(sdma_offset(i, sr::kCntl)) & 1) != 0; }
bool halted(Rig& rig, uint32_t i) { return (rig.bar.peek(sdma_offset(i, sr::kF32Cntl)) & 1) != 0; }

void check_nothing_left(Rig& rig, uint32_t instances, int line) {
  for (uint32_t i = 0; i < instances; ++i) {
    if (ring_enabled(rig, i) || trap_enabled(rig, i) || !halted(rig, i) || rig.block.sdma().running(i)) {
      printf("FAILED line %d: instance %u left running\n", line, i);
      ++g_failed;
    }
  }
  if (rig.block.running()) {
    printf("FAILED line %d: block still running\n", line);
    ++g_failed;
  }
}

void test_navi21_lifecycle() {
  Rig rig(identity(Chip::kNavi21, 0, 4));
  CHECK(rig.block.group() == hardware::amd_core::BlockGroup::kSdma);
  CHECK(rig.block.sw_init());
  CHECK_EQ(rig.memory.live, 8);   // a ring and a slot page per instance
  CHECK_EQ(rig.memory.bad_requests, 0);
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(rig.block.ring(i).ring.size(), kSdmaBlockRingWords);
    CHECK_EQ(rig.block.ring(i).ring_gpu & 0xFF, 0);
    CHECK_EQ(rig.block.ring(i).wptr_gpu, rig.block.ring(i).rptr_gpu + 8);
  }
  CHECK(rig.block.sw_init());   // again: nothing new
  CHECK_EQ(rig.memory.live, 8);
  CHECK(rig.block.hw_init());
  CHECK(rig.block.running());
  CHECK(rig.block.step() == SdmaBlockStep::kNone);
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(rig.block.sdma().running(i));
    CHECK(ring_enabled(rig, i));
    // RB_SIZE log2(1024 words) = 10, RPTR_WRITEBACK_ENABLE, RB_ENABLE.
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbCntl)), (10u << 1) | (1u << 12) | 1u);
    CHECK_EQ(rig.reg64(i, sr::kRptrAddrLo, sr::kRptrAddrHi), rig.block.ring(i).rptr_gpu);
    CHECK_EQ(rig.reg64(i, sr::kWptrPollLo, sr::kWptrPollHi), rig.block.ring(i).wptr_gpu);
    CHECK((rig.bar.peek(sdma_offset(i, sr::kIbCntl)) & 1) != 0);
    // Ring test: the slot holds the new value, one doorbell, the read pointer caught up (5-word WRITE padded to 16 words).
    const uint32_t* slot = rig.memory.host(rig.block.ring(i).rptr_gpu + kSdmaTestSlotWord * 4ull);
    CHECK(slot != nullptr && *slot == kSdmaRingTestNew);
    CHECK_EQ(rig.doorbell_writes[i], 1);
    CHECK_EQ(rig.block.sdma().read_pointer(i), 64);
    CHECK(trap_enabled(rig, i));
  }
  CHECK_EQ(rig.writes_executed, 4);
  CHECK_EQ(rig.unknown, 0);
  CHECK_EQ(rig.mismatches, 0);
  CHECK_EQ(rig.bad_programming, 0);
  CHECK(rig.platform.votes.empty());   // the GFXOFF hold is Van Gogh's only
  CHECK(rig.bar.violations().empty());
  CHECK(rig.block.hw_init());          // already running: nothing happens
  CHECK_EQ(rig.doorbell_writes[0], 1);

  // Navi 21 has no SDMA gating flags: enabling writes nothing, and the state says off.
  rig.bar.clear_log();
  rig.block.set_clock_gating(true);
  CHECK(!rig.block.clock_gated());
  CHECK(!rig.block.light_sleep());
  CHECK_EQ(rig.bar.write_count(), 0);
  rig.block.set_power_gating(true);   // none of its own
  CHECK_EQ(rig.bar.write_count(), 0);

  // S3: stopped, trap off; resume starts every ring again from 0 and repeats the test.
  rig.block.set_clock_gating(false);
  CHECK(rig.block.suspend());
  check_nothing_left(rig, 4, __LINE__);
  CHECK_EQ(rig.memory.live, 8);   // the memory stays for the resume
  CHECK(rig.block.resume());
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(rig.block.sdma().running(i));
    CHECK(trap_enabled(rig, i));
    CHECK_EQ(rig.doorbell_writes[i], 2);
    CHECK_EQ(rig.block.sdma().read_pointer(i), 64);   // started empty, then the test
  }
  CHECK_EQ(rig.writes_executed, 8);

  // A submission after the bring-up.
  const uint32_t value[1] = {0x12345678u};
  const uint64_t target = rig.block.ring(1).rptr_gpu + 64;
  CHECK(rig.block.sdma().submit(1, [&](AmdNavi2xSdmaWriter& w) { w.write_linear(target, ArrayView<const uint32_t>(value, 1)); }) ==
        SdmaStatus::kOk);
  CHECK_EQ(*rig.memory.host(target), 0x12345678u);

  rig.block.hw_fini();
  check_nothing_left(rig, 4, __LINE__);
  rig.block.sw_fini();
  CHECK_EQ(rig.memory.live, 0);
  CHECK_EQ(rig.memory.bad_releases, 0);
  rig.block.sw_fini();   // twice is fine
  CHECK_EQ(rig.memory.bad_releases, 0);
}

void test_van_gogh_gfxoff_gating_s0ix() {
  Rig rig(identity(Chip::kVanGogh, 1, 1), 70);
  const uint64_t clk = sdma_offset(0, sr::kClk), power = sdma_offset(0, sr::kPower);
  rig.bar.poke(clk, 0xFC000100u);
  CHECK(rig.block.sw_init());
  CHECK_EQ(rig.memory.live, 2);
  CHECK(rig.block.hw_init());
  // 10.3: the ring test held GFXOFF off for its submission and gave it back once the ring was idle.
  CHECK_EQ(rig.platform.votes.size(), 2);
  if (rig.platform.votes.size() == 2) {
    CHECK(!rig.platform.votes[0]);
    CHECK(rig.platform.votes[1]);
  }
  CHECK(!rig.block.sdma().gfxoff_held(0));
  // Firmware 70: medium-grain gating and light sleep (15.3, the gates of 8).
  rig.block.set_clock_gating(true);
  CHECK(rig.block.clock_gated());
  CHECK(rig.block.light_sleep());
  CHECK_EQ(rig.bar.peek(clk), 0x00000100u);
  CHECK_EQ(rig.bar.peek(power), 1u << 8);
  rig.bar.clear_log();
  rig.block.set_clock_gating(true);   // no change, no write
  CHECK_EQ(rig.bar.write_count(), 0);

  // S0ix entry (15.7 steps 2 and 3): the sequencer's ungate and the suspend touch nothing; the engine keeps running.
  rig.block.set_s0ix(true);
  rig.block.set_clock_gating(false);
  CHECK(rig.block.suspend());
  CHECK_EQ(rig.bar.write_count(), 0);
  CHECK(rig.block.sdma().running(0));
  CHECK(rig.block.clock_gated());
  // S0ix exit (step 6): nothing written, the ring resumes where it stopped (no new test).
  rig.block.set_s0ix(true);
  CHECK(rig.block.resume());
  rig.block.set_clock_gating(true);
  CHECK_EQ(rig.bar.write_count(), 0);
  CHECK_EQ(rig.doorbell_writes[0], 1);
  CHECK(rig.block.running());

  // A later S3 suspend ungates and stops as usual (the S0ix reason covered one transition).
  rig.block.set_clock_gating(false);
  CHECK(!rig.block.clock_gated());
  CHECK(!rig.block.light_sleep());
  CHECK_EQ(rig.bar.peek(clk), 0xFC000100u);
  CHECK_EQ(rig.bar.peek(power), 0);
  CHECK(rig.block.suspend());
  check_nothing_left(rig, 1, __LINE__);
  CHECK(rig.block.resume());
  CHECK_EQ(rig.doorbell_writes[0], 2);
  CHECK_EQ(rig.platform.votes.size(), 4);
  CHECK(rig.platform.votes.back());
  // S0ix suspend of a block that is not running (stopped by an S3 suspend first) stops nothing twice and resumes with a start.
  rig.block.set_s0ix(false);
  CHECK(rig.block.suspend());
  rig.block.set_s0ix(true);
  CHECK(rig.block.suspend());
  CHECK(rig.block.resume());
  CHECK(rig.block.running());
  CHECK_EQ(rig.doorbell_writes[0], 3);
  rig.block.hw_fini();
  rig.block.sw_fini();
  CHECK_EQ(rig.memory.live, 0);
}

void test_old_firmware_and_vf() {
  {  // Van Gogh firmware 69: both features refused, nothing written, nothing to undo.
    Rig rig(identity(Chip::kVanGogh, 1, 1), 69);
    CHECK(rig.block.sw_init());
    CHECK(rig.block.hw_init());
    rig.bar.clear_log();
    rig.block.set_clock_gating(true);
    CHECK(!rig.block.clock_gated());
    CHECK(!rig.block.light_sleep());
    CHECK_EQ(rig.bar.write_count(), 0);
    rig.block.set_clock_gating(false);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // A Navi 21 virtual function: started (the VF variant of 10.3), tested, no gating.
    Rig rig(identity(Chip::kNavi21, 0, 4), 0, true);
    CHECK(rig.block.sw_init());
    CHECK(rig.block.hw_init());
    for (uint32_t i = 0; i < 4; ++i) CHECK(rig.block.sdma().running(i));
    CHECK_EQ(rig.writes_executed, 4);
    rig.block.set_clock_gating(true);
    CHECK(!rig.block.clock_gated());
  }
}

void test_failures() {
  // No memory at each of the eight allocations: everything already allocated is given back.
  for (uint32_t at = 1; at <= 8; ++at) {
    Rig rig(identity(Chip::kNavi21, 0, 4));
    rig.memory.fail_at = at;
    CHECK(!rig.block.sw_init());
    CHECK(rig.block.step() == SdmaBlockStep::kMemory);
    CHECK_EQ(rig.block.failed_instance(), (at - 1) / 2);
    CHECK_EQ(rig.memory.live, 0);
    CHECK_EQ(rig.memory.bad_releases, 0);
    CHECK(!rig.block.hw_init());   // nothing to start on
    CHECK(rig.block.step() == SdmaBlockStep::kNotReady);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // Hardware init before software init.
    Rig rig(identity(Chip::kNavi23, 2, 2));
    CHECK(!rig.block.hw_init());
    CHECK(rig.block.step() == SdmaBlockStep::kNotReady);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // The engine never runs the ring: the test of instance 0 times out, every instance is stopped again.
    Rig rig(identity(Chip::kNavi23, 2, 2));
    rig.executing = false;
    CHECK(rig.block.sw_init());
    CHECK(!rig.block.hw_init());
    CHECK(rig.block.step() == SdmaBlockStep::kRingTest);
    CHECK(rig.block.sdma_status() == SdmaStatus::kTimeout);
    CHECK_EQ(rig.block.failed_instance(), 0);
    check_nothing_left(rig, 2, __LINE__);
    // The sequencer's teardown after the failure gives the memory back.
    rig.block.hw_fini();
    rig.block.sw_fini();
    CHECK_EQ(rig.memory.live, 0);
    // A second try once the engine runs succeeds from the start.
    rig.executing = true;
    CHECK(rig.block.sw_init());
    CHECK(rig.block.hw_init());
    CHECK(rig.block.running());
  }
  {  // The NBIO refuses the doorbell range: the start fails, nothing left running.
    Rig rig(identity(Chip::kNavi22, 4, 2));
    rig.platform.refuse = true;
    CHECK(rig.block.sw_init());
    CHECK(!rig.block.hw_init());
    CHECK(rig.block.step() == SdmaBlockStep::kStart);
    CHECK(rig.block.sdma_status() == SdmaStatus::kPlatform);
    check_nothing_left(rig, 2, __LINE__);
    CHECK_EQ(rig.writes_executed, 0);
  }
  {  // A dead device: the start reads all-ones and refuses.
    Rig rig(identity(Chip::kNavi24, 5, 1));
    CHECK(rig.block.sw_init());
    rig.bar.set_dead(true);
    CHECK(!rig.block.hw_init());
    CHECK(rig.block.step() == SdmaBlockStep::kStart || rig.block.step() == SdmaBlockStep::kRingTest);
    CHECK(!rig.block.running());
    rig.bar.set_dead(false);
  }
  {  // A failed resume (S3) reports the step and leaves the engines stopped.
    Rig rig(identity(Chip::kNavi21, 0, 4));
    CHECK(rig.block.sw_init());
    CHECK(rig.block.hw_init());
    CHECK(rig.block.suspend());
    rig.executing = false;
    CHECK(!rig.block.resume());
    CHECK(rig.block.step() == SdmaBlockStep::kRingTest);
    check_nothing_left(rig, 4, __LINE__);
  }
  CHECK(strcmp(sdma_block_step_name(SdmaBlockStep::kRingTest), "ring test") == 0);
  CHECK(strcmp(sdma_block_step_name(static_cast<SdmaBlockStep>(99)), "?") == 0);
}

// The block in AmdgpuCore's sequencer, alone: init runs software then hardware init, late init turns the gating on, suspend and resume
// go through the block, and fini gives everything back.
class NullPlatform final : public hardware::amd_core::IBringUpPlatform {
 public:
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

void test_in_sequencer() {
  Rig rig(identity(Chip::kVanGogh, 1, 1), 70);
  NullPlatform platform;
  hardware::amd_core::IAmdBlock* blocks[1] = {&rig.block};
  hardware::amd_core::AmdCoreBringUp up(ArrayView<hardware::amd_core::IAmdBlock* const>(blocks, 1), platform, false, false);
  CHECK(up.init().ok);
  CHECK(rig.block.running());
  CHECK(up.late_init().ok);
  CHECK(rig.block.clock_gated());
  rig.block.set_s0ix(true);
  rig.bar.clear_log();
  CHECK(up.suspend().ok);
  CHECK_EQ(rig.bar.write_count(), 0);   // S0ix: neither the gating nor the engine touched
  rig.block.set_s0ix(true);
  CHECK(up.resume().ok);
  CHECK_EQ(rig.bar.write_count(), 0);
  CHECK(up.suspend().ok);                // S3
  check_nothing_left(rig, 1, __LINE__);
  CHECK(!rig.block.clock_gated());
  CHECK(up.resume().ok);
  CHECK(rig.block.running());
  CHECK(rig.block.clock_gated());
  up.fini();
  check_nothing_left(rig, 1, __LINE__);
  CHECK_EQ(rig.memory.live, 0);
}

}  // namespace

int main() {
  test_navi21_lifecycle();
  test_van_gogh_gfxoff_gating_s0ix();
  test_old_firmware_and_vf();
  test_failures();
  test_in_sequencer();
  if (g_failed) {
    printf("AmdNavi2xSdmaBlockTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xSdmaBlockTest: all checks passed\n");
  return 0;
}
