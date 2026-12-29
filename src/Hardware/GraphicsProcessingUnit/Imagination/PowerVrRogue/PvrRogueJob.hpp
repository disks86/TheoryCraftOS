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

// Job submission on a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 10, "Submitting one job"; section 17 SUBMIT_JOBS and the
// job flags):
//
//   1. Every job is checked and built before anything is written: its type matches its context (geometry and fragment on a render context, compute on a
//      compute context, transfer on a transfer context), the uAPI flags are known for the type, an HWRT data set and index are given for geometry and
//      fragment jobs and only for them, the command stream (PowerVrRogue.KernelStreams.md) is turned into the rogue_fwif_cmd_* structure, and the
//      host-owned fields are set: frame_num 0, the firmware flags mapped from the uAPI flags, hwrt_data_fw_addr. A fragment job with PARTIAL_RENDER is
//      a FRAG_PR command.
//   2. A geometry job followed in the same submission by a fragment job on the same context and the same HWRT data (set and index) is paired: the
//      fragment job also waits for the geometry job's sequence number, the geometry command's partial_render_geom_frag_fence is (the geometry
//      timeline, its sequence number - 1), and both go in one COMBINED_GEOM_FRAG_KICK (a FRAG_PR fragment then has no cleanup control).
//   3. The queues the submission touches are locked in one order (by address), every context must still be usable (not faulted by a hard reset), and
//      every queue must have room for all of its jobs (padding included). NoSpace leaves every ring as it was: the caller waits for earlier jobs.
//   4. Per job: FENCE_PR commands with the UFOs of its dependencies on other queues that have not signalled yet (at most 64 per command; a dependency
//      on the job's own queue is already ordered, a signalled or failed one is left out), the job command (both job references the job ID), an UPDATE
//      of the queue's timeline word to the job's sequence number; a write barrier; the KICK with the common context, the new write offset, the wrap mask
//      and, for geometry and fragment jobs, the HWRT data's cleanup_state (a fragment job's partial-render buffers' cleanup controls before it).
//      Partial-render buffers given with a geometry or fragment job go in cmd_shared.pr_buffer_fw_addr (PowerVrRogue.FirmwareServices.md section 2).
//
// A KICK the kernel CCB does not take (full for 1 s, the firmware not running) takes back that job's commands and its sequence number; the jobs before it
// stay submitted and `submitted` says how many there are. The caller holds the device powered and keeps every object a submitted job names alive until
// its sequence number has signalled (the device's job list does).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueHwrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueZsBuffer.hpp"

namespace hardware::pvr_rogue {

enum class JobType : uint32_t { Geometry = 0, Fragment = 1, Compute = 2, TransferFrag = 3 };

// uAPI job flags (section 17).
namespace job_flags {
inline constexpr uint32_t kGeomFirst = 1u << 0, kGeomLast = 1u << 1, kGeomSingleCore = 1u << 2;
inline constexpr uint32_t kFragSingleCore = 1u << 0, kFragDepthBuffer = 1u << 1, kFragStencilBuffer = 1u << 2, kFragPreventCdmOverlap = 1u << 3,
                          kFragScratchBuffer = 1u << 4, kFragGetVisResults = 1u << 5, kFragPartialRender = 1u << 6, kFragDisablePixelMerge = 1u << 7;
inline constexpr uint32_t kComputePreventAllOverlap = 1u << 0, kComputeSingleCore = 1u << 1;
inline constexpr uint32_t kTransferSingleCore = 1u << 0;
}  // namespace job_flags

// Firmware command flags (section 10).
namespace fw_job_flags {
inline constexpr uint32_t kGeomFirstKick = 1u << 0, kGeomLastKick = 1u << 1, kGeomSingleCore = 1u << 3;
inline constexpr uint32_t kFragSingleCore = 1u << 3, kFragGetVisResults = 1u << 5, kFragDepthBuffer = 1u << 7, kFragStencilBuffer = 1u << 8,
                          kFragDisablePixelMerge = 1u << 15, kFragScratchBuffer = 1u << 19, kFragPreventCdmOverlap = 1u << 26;
inline constexpr uint32_t kComputePreventAllOverlap = 1u << 1, kComputeSingleCore = 1u << 5;
inline constexpr uint32_t kTransferSingleCore = 1u << 1;
}  // namespace fw_job_flags

// The firmware flags of a job's uAPI flags; false for a bit the type does not define (PARTIAL_RENDER selects the command type and maps to nothing).
[[nodiscard]] bool map_job_flags(JobType type, uint32_t flags, uint32_t* fw_flags);

// "Wait for sequence number `sequence` of that context's queue."
struct JobDependency {
  SharedPointer<PvrRogueContext> context;
  QueueKind queue = QueueKind::Geometry;
  uint64_t sequence = 0;
};

struct JobDesc {
  JobType type = JobType::Geometry;
  SharedPointer<PvrRogueContext> context;
  uint32_t flags = 0;
  ConstByteView stream;                         // the command stream
  ArrayView<const JobDependency> dependencies;
  SharedPointer<PvrRogueHwrtSet> hwrt;          // geometry and fragment only
  uint32_t hwrt_index = 0;                      // which of the two RT data
  uint32_t job_id = 0;                          // ext_job_ref and int_job_ref
  // Partial-render buffers (FirmwareServices section 2), geometry and fragment only, in the context's VM context: [DepthStencil], [Msaa].
  SharedPointer<PvrRogueZsBuffer> pr_buffers[kPrBufferKinds];
};

struct SubmittedJob {
  PvrRogueQueue* queue = nullptr;
  uint64_t sequence = 0;
};

// Submits `jobs` in order; out[i] (out has one entry per job) receives job i's queue and sequence number for the jobs submitted. Ok: all of them. Any
// other status: `*submitted` jobs (possibly 0) went to the firmware; Invalid, Faulted and NoSpace are found before anything is written (so then 0).
[[nodiscard]] GpuStatus submit_jobs(allocators::IAllocator& allocator, PvrRogueFwRuntime& runtime, const PvrRogueDeviceInfo& info,
                                    ArrayView<const JobDesc> jobs, ArrayView<SubmittedJob> out, uint32_t* submitted);

}  // namespace hardware::pvr_rogue
