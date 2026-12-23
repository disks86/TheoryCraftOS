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

// Compute commands (Agx.md 10.15, 10.11, 10.16; Agx.Firmware.md 3.11, 3.12, 9 and 13.5, 14.3).
//
// AgxComputeJob turns one validated drm_asahi_cmd_compute into the firmware's work item: a preemption buffer of compute_preempt1_size + 32
// bytes in the VM's GPU-shared kernel heap (buffers 2 to 5 are its last four 8-byte slots), JobTimestamps in the shared heap, the
// microsequence (StartCompute, the Timestamp pair when the command names user timestamp objects, WaitForIdle on the compute pipe or
// WaitForIdle2 on G14X, FinalizeCompute with the restart branch back to the start, RetireStamp) in the private heap, and RunCompute in the
// GPU read-only heap with JobParameters 1 (G13, G14) or the 12-entry register list (G14X), JobParameters 2, EncoderParams, JobMeta and the
// timestamp pointers. Its address goes into the compute work queue's ring.
//
// Everything stays allocated until release(), which the owner calls once the command completed or was failed (the firmware reads all of it
// while the command runs). OutOfMemory or a layout failure leaves nothing allocated.
//
// Not thread-safe: one job per command.
#pragma once
#include <stdint.h>
#include "AgxFirmwareSpace.hpp"
#include "AgxJob.hpp"
#include "AgxMicrosequence.hpp"
#include "AgxVm.hpp"

namespace hardware::agx {

namespace compute {
inline constexpr uint32_t kUserCommandBytes = 64;            // drm_asahi_cmd_compute (17.4)
inline constexpr uint32_t kPreemptExtraBytes = 32;           // four 8-byte slots after the per-chip size (10.15)
inline constexpr uint64_t kUnk38 = 0x8c60;                   // JobParameters1 unk_38
inline constexpr uint32_t kG14xUnk = 0x24201;                // JobParameters2 unk_g14x and register 0x1a440 on G14X
}  // namespace compute

// drm_asahi_cmd_compute (17.4).
struct AgxComputeCommand {
  uint32_t flags = 0;
  uint32_t sampler_count = 0;
  uint64_t cdm_ctrl_stream_base = 0;
  uint64_t cdm_ctrl_stream_end = 0;
  uint64_t sampler_heap = 0;
  AgxHelperProgram helper;
  // ts {start {handle, offset}, end {handle, offset}}: resolved to firmware addresses by the caller (AgxComputeInputs::user_timestamps).
  uint32_t ts_start_handle = 0, ts_start_offset = 0, ts_end_handle = 0, ts_end_offset = 0;
};
// Decodes the payload of a COMPUTE command: shorter payloads are zero-extended (10.2); bytes past the 64 of the structure are ignored.
AgxComputeCommand agx_decode_compute_command(ConstByteView payload);
// 10.15: `flags` must be 0.
[[nodiscard]] Status agx_validate_compute_command(const AgxComputeCommand& command);

struct AgxComputeInputs {
  const AgxComputeCommand* command = nullptr;
  const AgxAttachments* attachments = nullptr;   // nullptr: none
  AgxUserTimestamps user_timestamps;
  AgxEventInfo event;                             // the compute work queue's event for this command
  uint32_t queue_id = 0;                          // event_generation; client_sequence is its low byte
  uint64_t usc_exec_base = 0;
  uint32_t vm_slot = 0;                           // the user context the VM is bound to
  uint64_t notifier_gpu = 0, notifier_buf_gpu = 0;
  uint64_t stats_gpu = 0;                         // RuntimePointers stats_comp (GpuStatsComp)
  uint64_t counter = 0;                           // AgxQueueContext::take_counter(1), from 13.0b4
  bool flush_stamps = false;                      // the last compute command of the submit (10.12)
  uint32_t compute_preempt1_size = 0;             // the chip's (Agx.Firmware.md 11)
};

class AgxComputeJob {
 public:
  AgxComputeJob(AgxFirmwareSpace& space, AgxVm& vm, fw::Combination combination) : space_(space), vm_(vm), combination_(combination) {}
  ~AgxComputeJob() { release(); }
  AgxComputeJob(const AgxComputeJob&) = delete;
  AgxComputeJob& operator=(const AgxComputeJob&) = delete;

  // Allocates and writes everything. Invalid for a command that fails validation, missing inputs, or a field the layout cannot hold;
  // OutOfMemory. Either leaves nothing allocated.
  [[nodiscard]] Status build(const AgxComputeInputs& inputs);
  // Frees everything (only once the firmware is done with the command).
  void release();
  bool built() const { return run_.valid(); }

  uint64_t command_gpu() const { return run_.gpu; }              // RunCompute: the ring entry
  uint64_t microsequence_gpu() const { return microsequence_.gpu; }
  uint32_t microsequence_bytes() const { return microsequence_bytes_; }
  uint64_t preempt_gpu() const { return preempt_.gpu; }
  uint64_t timestamps_gpu() const { return timestamps_.gpu; }
  // What the firmware wrote into JobTimestamps (start and end, GPU ticks).
  uint64_t start_time() const;
  uint64_t end_time() const;

 private:
  [[nodiscard]] Status build_microsequence(const AgxComputeInputs& inputs, AgxMicrosequenceBuilder& builder) const;
  [[nodiscard]] Status write_run(const AgxComputeInputs& inputs);

  AgxFirmwareSpace& space_;
  AgxVm& vm_;
  fw::Combination combination_;
  AgxAllocation preempt_, timestamps_, microsequence_, run_;
  uint32_t microsequence_bytes_ = 0;
};

}  // namespace hardware::agx
