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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGpuMemory.hpp"

namespace hardware::amd_navi2x {

const char* sdma_block_step_name(SdmaBlockStep step) {
  switch (step) {
    case SdmaBlockStep::kNone: return "none";
    case SdmaBlockStep::kMemory: return "ring memory";
    case SdmaBlockStep::kStart: return "engine start";
    case SdmaBlockStep::kRingTest: return "ring test";
    case SdmaBlockStep::kTrap: return "trap interrupt";
    case SdmaBlockStep::kNotReady: return "not initialized";
  }
  return "?";
}

AmdNavi2xSdmaBlock::AmdNavi2xSdmaBlock(AmdNavi2xGfx& gfx, const Navi2xIdentity& id, IFwMemory& memory, ISdmaPlatform& platform,
                                       driver::IRegisterSpace* doorbells, const SdmaBlockConfig& config)
    : memory_(memory),
      config_(config),
      sdma_(gfx, id, platform, doorbells),
      gating_(gfx.mmio(), id, config.cg_flags, config.firmware_version) {}

bool AmdNavi2xSdmaBlock::fail(SdmaBlockStep step, SdmaStatus status, uint32_t instance) {
  step_ = step;
  sdma_status_ = status;
  failed_instance_ = instance;
  return false;
}

bool AmdNavi2xSdmaBlock::sw_init() {
  step_ = SdmaBlockStep::kNone;
  sdma_status_ = SdmaStatus::kOk;
  if (allocated_) return true;
  const uint32_t n = instances();
  if (n == 0) [[unlikely]] return fail(SdmaBlockStep::kMemory, SdmaStatus::kNoInstance, 0);
  for (uint32_t i = 0; i < n; ++i) {
    // GTT: the engine reads the ring and writes the read pointer back through the GART; the CPU writes both views directly.
    if (!memory_.allocate(kSdmaBlockRingBytes, kGpuPage, amd_fw::Placement::Gtt, &ring_buffers_[i]) ||
        !memory_.allocate(kSdmaBlockSlotBytes, kGpuPage, amd_fw::Placement::Gtt, &slot_buffers_[i])) [[unlikely]] {
      sw_fini();
      return fail(SdmaBlockStep::kMemory, SdmaStatus::kBadArgument, i);
    }
    ArrayView<uint32_t> ring_words;
    ArrayView<uint32_t> slot_words;
    if (!ring_buffers_[i].cpu.try_cast<uint32_t>(&ring_words) || !slot_buffers_[i].cpu.try_cast<uint32_t>(&slot_words) ||
        ring_words.size() < kSdmaBlockRingWords || slot_words.size() < kSdmaTestSlotWord + 1) [[unlikely]] {
      sw_fini();
      return fail(SdmaBlockStep::kMemory, SdmaStatus::kBadArgument, i);
    }
    slot_words.fill(0);
    SdmaRingMemory& m = rings_[i];
    m.ring = ring_words.first(kSdmaBlockRingWords);
    m.ring_gpu = ring_buffers_[i].gpu_address;
    m.rptr_slot = slot_words.subview(kSdmaRptrSlotWord, 2);
    m.rptr_gpu = slot_buffers_[i].gpu_address + kSdmaRptrSlotWord * 4ull;
    m.wptr_slot = slot_words.subview(kSdmaWptrSlotWord, 2);
    m.wptr_gpu = slot_buffers_[i].gpu_address + kSdmaWptrSlotWord * 4ull;
    test_slots_[i] = slot_words.subview(kSdmaTestSlotWord, 1);
    test_slot_gpu_[i] = slot_buffers_[i].gpu_address + kSdmaTestSlotWord * 4ull;
  }
  allocated_ = true;
  return true;
}

bool AmdNavi2xSdmaBlock::hw_init() {
  step_ = SdmaBlockStep::kNone;
  sdma_status_ = SdmaStatus::kOk;
  if (!allocated_) [[unlikely]] return fail(SdmaBlockStep::kNotReady, SdmaStatus::kNotRunning, 0);
  if (running_) return true;
  const uint32_t n = instances();
  // Every ring starts empty (the write pointer the start programs is 0, the slots must agree).
  for (uint32_t i = 0; i < n; ++i) {
    rings_[i].rptr_slot.fill(0);
    rings_[i].wptr_slot.fill(0);
  }
  SdmaStartConfig start;
  start.virtual_function = config_.virtual_function;
  start.phase_quantum = config_.phase_quantum;
  const SdmaStatus started = sdma_.start(ArrayView<const SdmaRingMemory>(rings_, n), start);
  if (started != SdmaStatus::kOk) [[unlikely]] {
    sdma_.stop();
    return fail(SdmaBlockStep::kStart, started, 0);
  }
  for (uint32_t i = 0; i < n; ++i) {
    const SdmaStatus tested = sdma_.ring_test(i, test_slots_[i], test_slot_gpu_[i]);
    if (tested != SdmaStatus::kOk) [[unlikely]] {
      sdma_.stop();
      return fail(SdmaBlockStep::kRingTest, tested, i);
    }
    // 10.3 (Van Gogh): the ring is idle after its test, so the GFXOFF hold of the submission is given back.
    sdma_.on_trap(i);
  }
  for (uint32_t i = 0; i < n; ++i) {
    if (!sdma_.set_trap_interrupt(i, true)) [[unlikely]] {
      for (uint32_t k = 0; k < i; ++k) (void)sdma_.set_trap_interrupt(k, false);
      sdma_.stop();
      return fail(SdmaBlockStep::kTrap, SdmaStatus::kNoInstance, i);
    }
  }
  running_ = true;
  held_in_s0ix_ = false;
  return true;
}

void AmdNavi2xSdmaBlock::set_clock_gating(bool enable) {
  // 15.7 step 2: on S0ix entry and exit the gating of SDMA is left as it is (the engines stay gated).
  if (held_in_s0ix_ || (s0ix_ && running_ && !enable)) return;   // entry: s0ix_ is set before the sequencer's suspend
  // A virtual function owns no clock gating (its flags are 0, so enable is refused and disable has nothing to undo).
  if (enable) {
    if (!clock_gated_) clock_gated_ = gating_.set_clock_gating(true) == SdmaGatingStatus::kOk;
    if (!light_sleep_) light_sleep_ = gating_.set_light_sleep(true) == SdmaGatingStatus::kOk;
    return;
  }
  if (light_sleep_) {
    (void)gating_.set_light_sleep(false);
    light_sleep_ = false;
  }
  if (clock_gated_) {
    (void)gating_.set_clock_gating(false);
    clock_gated_ = false;
  }
}

void AmdNavi2xSdmaBlock::stop_engines() {
  if (!running_) return;
  for (uint32_t i = 0; i < instances(); ++i) (void)sdma_.set_trap_interrupt(i, false);
  sdma_.stop();
  running_ = false;
}

bool AmdNavi2xSdmaBlock::suspend() {
  step_ = SdmaBlockStep::kNone;
  if (s0ix_ && running_) {
    // 15.7 step 3: SDMA 5.x is not suspended in S0ix; its rings keep their contents and the fences stay pending.
    held_in_s0ix_ = true;
    return true;
  }
  stop_engines();
  return true;
}

bool AmdNavi2xSdmaBlock::resume() {
  if (held_in_s0ix_) {
    // 15.7 step 6: the rings resume from where they stopped.
    held_in_s0ix_ = false;
    s0ix_ = false;   // the reason covers one transition: a later stop or S3 suspend ungates as usual
    step_ = SdmaBlockStep::kNone;
    return true;
  }
  s0ix_ = false;
  return hw_init();
}

void AmdNavi2xSdmaBlock::hw_fini() {
  held_in_s0ix_ = false;
  stop_engines();
}

void AmdNavi2xSdmaBlock::sw_fini() {
  if (running_) stop_engines();
  // Also after a failure part-way through software init: whatever was allocated is given back.
  for (uint32_t i = 0; i < kSdmaMaxInstances; ++i) {
    if (ring_buffers_[i].valid()) memory_.release(ring_buffers_[i]);
    if (slot_buffers_[i].valid()) memory_.release(slot_buffers_[i]);
    ring_buffers_[i] = amd_fw::GpuBuffer();
    slot_buffers_[i] = amd_fw::GpuBuffer();
    rings_[i] = SdmaRingMemory();
    test_slots_[i] = ArrayView<uint32_t>();
    test_slot_gpu_[i] = 0;
  }
  allocated_ = false;
}

}  // namespace hardware::amd_navi2x
