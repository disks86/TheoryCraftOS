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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"

namespace hardware::amd_core {

namespace {
bool is_display(BlockGroup g) { return g == BlockGroup::kDisplay; }
bool in_resume_phase1(BlockGroup g) { return g == BlockGroup::kCommon || g == BlockGroup::kGmc || g == BlockGroup::kIh; }
}  // namespace

bool AmdCoreBringUp::phase1_block(BlockGroup g) const {
  return g == BlockGroup::kCommon || g == BlockGroup::kIh || (vf_ && g == BlockGroup::kPsp);
}

BringUpResult AmdCoreBringUp::hw_init_block(uint32_t index, BringUpStage stage) {
  if (!blocks_[index]->hw_init()) [[unlikely]] return fail(stage, static_cast<int32_t>(index));
  hw_done_[index] = true;
  return {};
}

BringUpResult AmdCoreBringUp::firmware(BringUpStage stage, bool resume) {
  if (!psp_loads_) return {};
  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    if (blocks_[i]->group() != BlockGroup::kPsp) continue;
    if (resume) {
      if (!blocks_[i]->resume()) [[unlikely]] return fail(stage, static_cast<int32_t>(i));
    } else if (!hw_done_[i]) {
      const BringUpResult r = hw_init_block(i, stage);
      if (!r.ok) [[unlikely]] return r;
    }
  }
  if (!platform_.load_smu_firmware()) [[unlikely]] return fail(stage, -1);
  return {};
}

BringUpResult AmdCoreBringUp::init() {
  if (blocks_.size() > kMaxBlocks) [[unlikely]] return fail(BringUpStage::kNone, -1);
  for (IAmdBlock* b : blocks_) {
    if (!b) [[unlikely]] return fail(BringUpStage::kNone, -1);
  }
  // Step 1: software init in order, with COMMON hardware-initialised at once and the GMC steps right after GMC's software init.
  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    IAmdBlock& b = *blocks_[i];
    if (!b.sw_init()) [[unlikely]] return fail(BringUpStage::kSwInit, static_cast<int32_t>(i));
    sw_done_[i] = true;
    if (b.group() == BlockGroup::kCommon) {
      const BringUpResult r = hw_init_block(i, BringUpStage::kSwInit);
      if (!r.ok) [[unlikely]] return r;
    } else if (b.group() == BlockGroup::kGmc) {
      if (!platform_.allocate_mc_scratch_page()) [[unlikely]] return fail(BringUpStage::kGmcSteps, -1);
      gmc_steps_done_ = true;
      const BringUpResult r = hw_init_block(i, BringUpStage::kGmcSteps);
      if (!r.ok) [[unlikely]] return r;
      if (!platform_.after_gmc_hw_init()) [[unlikely]] return fail(BringUpStage::kGmcSteps, -1);
    }
  }
  // Steps 2 and 3.
  if (!platform_.create_ib_pools()) [[unlikely]] return fail(BringUpStage::kIbPools, -1);
  if (!platform_.allocate_firmware_buffer()) [[unlikely]] return fail(BringUpStage::kFirmwareBuffer, -1);
  // Step 4: phase 1.
  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    if (hw_done_[i] || !phase1_block(blocks_[i]->group())) continue;
    const BringUpResult r = hw_init_block(i, BringUpStage::kHwInitPhase1);
    if (!r.ok) [[unlikely]] return r;
  }
  // Step 5: firmware.
  BringUpResult r = firmware(BringUpStage::kFirmware, false);
  if (!r.ok) [[unlikely]] return r;
  // Step 6: phase 2.
  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    if (hw_done_[i]) continue;
    r = hw_init_block(i, BringUpStage::kHwInitPhase2);
    if (!r.ok) [[unlikely]] return r;
  }
  // Step 7.
  if (!platform_.finish_init()) [[unlikely]] return fail(BringUpStage::kFinish, -1);
  return {};
}

BringUpResult AmdCoreBringUp::late_init(bool record_magic) {
  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    if (!blocks_[i]->late_init()) [[unlikely]] return fail(BringUpStage::kLateInit, static_cast<int32_t>(i));
  }
  late_done_ = true;
  for (IAmdBlock* b : blocks_) b->set_clock_gating(true);
  for (IAmdBlock* b : blocks_) b->set_power_gating(true);
  gating_on_ = true;
  if (record_magic && !platform_.record_reset_magic()) [[unlikely]] return fail(BringUpStage::kResetMagic, -1);
  return {};
}

BringUpResult AmdCoreBringUp::suspend() {
  const uint32_t n = static_cast<uint32_t>(blocks_.size());
  if (gating_on_) {
    for (uint32_t i = n; i-- > 0;) blocks_[i]->set_power_gating(false);
    for (uint32_t i = n; i-- > 0;) blocks_[i]->set_clock_gating(false);
    gating_on_ = false;
  }
  // The early phase: display first.
  for (uint32_t i = n; i-- > 0;) {
    if (!is_display(blocks_[i]->group())) continue;
    if (!blocks_[i]->suspend()) [[unlikely]] return fail(BringUpStage::kSuspend, static_cast<int32_t>(i));
  }
  for (uint32_t i = n; i-- > 0;) {
    if (is_display(blocks_[i]->group())) continue;
    if (!blocks_[i]->suspend()) [[unlikely]] return fail(BringUpStage::kSuspend, static_cast<int32_t>(i));
  }
  suspended_ = true;
  return {};
}

BringUpResult AmdCoreBringUp::resume() {
  const BringUpResult r = resume_phase1();
  if (!r.ok) [[unlikely]] return r;
  return resume_rest();
}

BringUpResult AmdCoreBringUp::resume_phase1() {
  const uint32_t n = static_cast<uint32_t>(blocks_.size());
  for (uint32_t i = 0; i < n; ++i) {
    if (!in_resume_phase1(blocks_[i]->group())) continue;
    if (!blocks_[i]->resume()) [[unlikely]] return fail(BringUpStage::kResume, static_cast<int32_t>(i));
  }
  return {};
}

BringUpResult AmdCoreBringUp::resume_rest(bool restore_partition_mode) {
  const uint32_t n = static_cast<uint32_t>(blocks_.size());
  BringUpResult r = firmware(BringUpStage::kResume, true);
  if (!r.ok) [[unlikely]] return r;
  if (restore_partition_mode && !platform_.restore_partition_mode()) [[unlikely]] return fail(BringUpStage::kPartitionMode, -1);
  for (uint32_t i = 0; i < n; ++i) {
    const BlockGroup g = blocks_[i]->group();
    if (in_resume_phase1(g) || is_display(g) || (psp_loads_ && g == BlockGroup::kPsp)) continue;
    if (!blocks_[i]->resume()) [[unlikely]] return fail(BringUpStage::kResume, static_cast<int32_t>(i));
  }
  for (uint32_t i = 0; i < n; ++i) {
    if (!is_display(blocks_[i]->group())) continue;
    if (!blocks_[i]->resume()) [[unlikely]] return fail(BringUpStage::kResume, static_cast<int32_t>(i));
  }
  suspended_ = false;
  if (late_done_ && !restore_partition_mode) {   // (in a recovery the late init that follows turns the gating on)
    for (IAmdBlock* b : blocks_) b->set_clock_gating(true);
    for (IAmdBlock* b : blocks_) b->set_power_gating(true);
    gating_on_ = true;
  }
  return {};
}

void AmdCoreBringUp::fini() {
  const uint32_t n = blocks_.size() > kMaxBlocks ? 0 : static_cast<uint32_t>(blocks_.size());
  if (gating_on_) {
    for (uint32_t i = n; i-- > 0;) blocks_[i]->set_power_gating(false);
    for (uint32_t i = n; i-- > 0;) blocks_[i]->set_clock_gating(false);
    gating_on_ = false;
  }
  for (uint32_t i = n; i-- > 0;) {
    if (!hw_done_[i]) continue;
    blocks_[i]->hw_fini();
    hw_done_[i] = false;
  }
  if (gmc_steps_done_) {
    platform_.undo_gmc_steps();
    gmc_steps_done_ = false;
  }
  for (uint32_t i = n; i-- > 0;) {
    if (!sw_done_[i]) continue;
    blocks_[i]->sw_fini();
    sw_done_[i] = false;
  }
  late_done_ = false;
}

}  // namespace hardware::amd_core
