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

// The block bring-up phases of docs/Hardware/AMD/AmdgpuCore.md 7.3 (and the late init of 7.1 step 12): software init of every block in
// list order with COMMON hardware-initialised at once and the GMC steps right after GMC's software init; the IB pools and the firmware
// buffer; hardware init phase 1 (COMMON, IH, and PSP on a VF); firmware (PSP hardware init, then the SMU firmware); phase 2 (every other
// block in order); the closing steps. Then late init (per block, clock gating on all, power gating on all, the reset magic), suspend (the
// list backwards with display first), resume (COMMON, GMC, IH; firmware; the rest; display last), and the teardown.
//
// The blocks themselves are the per-generation units (gfx, sdma, psp, ...): they plug in through IAmdBlock. The device-wide steps between
// phases go through IBringUpPlatform. The sequencer keeps which blocks finished which stage, so a failure part-way is undone by fini()
// for exactly the blocks that got that far.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

class IAmdBlock {
 public:
  virtual BlockGroup group() const = 0;
  [[nodiscard]] virtual bool sw_init() = 0;
  [[nodiscard]] virtual bool hw_init() = 0;
  [[nodiscard]] virtual bool late_init() = 0;
  virtual void set_clock_gating(bool enable) = 0;
  virtual void set_power_gating(bool enable) = 0;
  [[nodiscard]] virtual bool suspend() = 0;
  [[nodiscard]] virtual bool resume() = 0;
  virtual void hw_fini() = 0;
  virtual void sw_fini() = 0;

 protected:
  constexpr IAmdBlock() = default;
  ~IAmdBlock() = default;
};

class IBringUpPlatform {
 public:
  // 7.3 step 1, right after GMC's software init: the MC scratch page; then (after the sequencer ran GMC's hardware init, 9.6) the write-back
  // page, the 128 KiB static context-save area when mid-command-buffer preemption is on, and the user-queue sequence page pool.
  [[nodiscard]] virtual bool allocate_mc_scratch_page() = 0;
  [[nodiscard]] virtual bool after_gmc_hw_init() = 0;
  [[nodiscard]] virtual bool create_ib_pools() = 0;            // step 2: 1 MiB, 128 KiB, 512 KiB in GART memory
  [[nodiscard]] virtual bool allocate_firmware_buffer() = 0;   // step 3
  [[nodiscard]] virtual bool load_smu_firmware() = 0;          // step 5, after the PSP's hardware init (where the SMU loads the rest)
  [[nodiscard]] virtual bool finish_init() = 0;                // step 7: RAS data, XGMI registration, schedulers, SDMA copy functions
  [[nodiscard]] virtual bool record_reset_magic() = 0;         // 7.1 step 12
  [[nodiscard]] virtual bool restore_partition_mode() = 0;     // 15.4 step 6, after the firmware is reloaded
  virtual void undo_gmc_steps() = 0;                           // the reverse of both GMC steps (teardown)

 protected:
  constexpr IBringUpPlatform() = default;
  ~IBringUpPlatform() = default;
};

enum class BringUpStage : uint8_t {
  kNone,
  kSwInit,
  kGmcSteps,
  kIbPools,
  kFirmwareBuffer,
  kHwInitPhase1,
  kFirmware,
  kHwInitPhase2,
  kFinish,
  kLateInit,
  kResetMagic,
  kSuspend,
  kResume,
  kPartitionMode,
};
struct BringUpResult {
  bool ok = true;
  BringUpStage stage = BringUpStage::kNone;   // where it failed
  int32_t block = -1;                         // the failing block's index in the list (-1: a platform step)
};

class AmdCoreBringUp {
 public:
  static constexpr uint32_t kMaxBlocks = 20;

  // `blocks` in the order of the block list (1.4); `platform` does the device-wide steps. `vega10_or_later` selects step 5 (the PSP
  // loads firmware); `virtual_function` puts the PSP into hardware-init phase 1.
  AmdCoreBringUp(ArrayView<IAmdBlock* const> blocks, IBringUpPlatform& platform, bool vega10_or_later, bool virtual_function)
      : blocks_(blocks), platform_(platform), psp_loads_(vega10_or_later), vf_(virtual_function) {}

  // 7.3 steps 1 to 7. Refuses more than kMaxBlocks blocks or a null block.
  [[nodiscard]] BringUpResult init();
  // 7.1 step 12: late init of every block, clock gating on all blocks, then power gating, then the reset magic (`record_magic` false:
  // the recovery of 15.4, which records a new magic only after lost VRAM).
  [[nodiscard]] BringUpResult late_init(bool record_magic = true);
  // Suspend: display blocks first, then the others from the end of the list. Gating is turned off first, in reverse.
  [[nodiscard]] BringUpResult suspend();
  // Resume: COMMON, GMC, IH; firmware (PSP, SMU); every other non-display block in order; display last. Gating back on afterwards.
  [[nodiscard]] BringUpResult resume();
  // The two halves of resume(), for the recovery of 15.4 (which checks for lost VRAM between them): phase 1 (COMMON, GMC, IH), then the
  // firmware, the other blocks, display, and the gating. `restore_partition_mode` (recovery, 15.4 step 6) restores the compute partition
  // mode between the firmware and the other blocks, and leaves the gating to the late init the recovery runs next.
  [[nodiscard]] BringUpResult resume_phase1();
  [[nodiscard]] BringUpResult resume_rest(bool restore_partition_mode = false);
  // Teardown of whatever init() got to: hardware fini in reverse for blocks whose hardware init ran, the GMC steps, software fini in reverse.
  void fini();

  bool sw_done(uint32_t index) const { return index < kMaxBlocks && sw_done_[index]; }
  bool hw_done(uint32_t index) const { return index < kMaxBlocks && hw_done_[index]; }
  bool suspended() const { return suspended_; }
  bool gating_on() const { return gating_on_; }

 private:
  BringUpResult fail(BringUpStage stage, int32_t block) { return BringUpResult{false, stage, block}; }
  bool phase1_block(BlockGroup g) const;
  [[nodiscard]] BringUpResult hw_init_block(uint32_t index, BringUpStage stage);
  [[nodiscard]] BringUpResult firmware(BringUpStage stage, bool resume);

  ArrayView<IAmdBlock* const> blocks_;
  IBringUpPlatform& platform_;
  bool psp_loads_ = false, vf_ = false;
  bool sw_done_[kMaxBlocks] = {};
  bool hw_done_[kMaxBlocks] = {};
  bool late_done_ = false, gating_on_ = false, gmc_steps_done_ = false, suspended_ = false;
};

}  // namespace hardware::amd_core
