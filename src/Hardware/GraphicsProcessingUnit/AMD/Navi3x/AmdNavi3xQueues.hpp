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

// The kernel queues of a GC 11 part and how they reach the hardware (Navi3x.md 3, 7.5 step 5, 10.2, 10.3, 10.4):
//   - the kernel queue topology: which (ME, pipe, queue) and doorbell each kernel gfx and compute ring takes, which ring is the
//     high-priority one, and the KIQ queue mask of those rings;
//   - the GC 11 contents of the MES SET_HW_RESOURCES frame (VMID masks, the HQD masks the MES may hand out, the SDMA masks, the aggregated
//     doorbells, the context pages, the register segment bases, the fixed flags) and the scheduler start of 7.5 step 5
//     (SET_HW_RESOURCES, SET_HW_RESOURCES_1 when the firmware has it, QUERY_MES_STATUS, the context array sizes);
//   - mapping, unmapping and preempting the kernel queues, either with MES frames (ADD_QUEUE map_legacy_kq / REMOVE_QUEUE) or with PM4
//     packets on the KIQ ring (SET_RESOURCES, MAP_QUEUES, UNMAP_QUEUES), and mapping the MES scheduler queue through the KIQ.
//
// The frames and packets themselves are AmdgpuCore's (amd_core::AmdCoreMes, amd_core::AmdCoreKiq), which lock their rings; nothing here
// keeps state, so these functions may be called from any thread that may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

enum class QueueStatus : uint8_t {
  kOk,
  kBadConfig,     // a count, address, alignment or doorbell that the hardware cannot take
  kUnsupported,   // the MES firmware is too old for the request (10.2 version gates)
  kMesFailed,     // a MES frame failed, timed out, or could not be sent (see the AmdCoreMes status)
  kKiqFailed,     // a KIQ packet timed out or could not be sent
};
const char* queue_status_name(QueueStatus status);

// --- 3 / 4.1 / 10.3 kernel queue topology ------------------------------------------------------------------------------------------
inline constexpr uint32_t kMaxKernelGfxRings = 2;
inline constexpr uint32_t kMaxKernelComputeRings = 8;
inline constexpr uint32_t kComputeMe = 1, kGfxMe = 0;

struct KernelQueueSlot {
  amd_core::MesQueueType type = amd_core::MesQueueType::kCompute;
  uint8_t me = 0, pipe = 0, queue = 0;
  uint32_t doorbell_index = 0;   // 64-bit doorbell index of 4.1 (the 32-bit slot is doorbell::slot())
  bool high_priority = false;    // 10.3: gfx pipe 1 queue 0 with two gfx pipes; compute ring 0 with more than one compute ring
};

struct QueueTopologyOptions {
  bool rs64 = false;                               // RS64 CP firmware: one gfx pipe (3)
  bool tmz = false;                                // protected content on: one gfx pipe (3)
  uint32_t compute_rings = kMaxKernelComputeRings; // kernel compute rings wanted (at most 8)
  bool kernel_queues_disabled = false;             // user queues only (16.5 `amdgpu_user_queue` = 2): one gfx ring
};

struct KernelQueueTopology {
  uint32_t gfx_pipes = 0;       // gfx pipes in use
  uint32_t gfx_rings = 0, compute_rings = 0;
  KernelQueueSlot gfx[kMaxKernelGfxRings];
  KernelQueueSlot compute[kMaxKernelComputeRings];
};
// 3, 16.5: two gfx rings only on a part with two gfx pipes when neither RS64, TMZ nor disabled kernel queues restrict it to one (one ring per pipe, queue 0); up to 8
// compute rings on ME 1, spread across the four pipes (ring i on pipe i % pipes, queue i / pipes), so that each pipe keeps the lowest
// ceil(rings / pipes) queues (the HQD masks of 10.2). Doorbells from 4.1. Empty for more than 8 compute rings or more than the pipes hold.
[[nodiscard]] Optional<KernelQueueTopology> kernel_queue_topology(const ChipInfo& chip, const QueueTopologyOptions& options);
// 10.4 SET_RESOURCES queue mask: bit pipe * queues-per-pipe + queue for each kernel compute ring.
uint64_t kiq_compute_queue_mask(const ChipInfo& chip, const KernelQueueTopology& topology);

// --- 10.2 SET_HW_RESOURCES ------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kMesGdsSize = 0x1000;
inline constexpr uint32_t kMesPageBytes = 4096;
inline constexpr uint32_t kMesSegmentBases = 5;     // segments of each base array that are filled
// VMIDs the kernel keeps for its own queues by default: 0 (GART) to 7; 8 to 15 are the compute VMIDs of 7.3 step 9.6, which the MES hands
// out (see the status file: the document says "VMIDs 1 to 15 not reserved by the kernel").
inline constexpr uint32_t kKernelVmidMask = 0x00FF;
// With kernel queues disabled (16.5 `amdgpu_user_queue` = 2) the kernel keeps only VMID 0 (the GART): 1 to 15 are the MES's (9.1).
inline constexpr uint32_t kOnlyGartVmidMask = 0x0001;

struct MesResourceInputs {
  uint32_t scheduler_version_word = 0;    // the scheduler pipe's CP_MES_GP3_LO (7.5 step 6)
  uint32_t kernel_vmids_gfxhub = kKernelVmidMask, kernel_vmids_mmhub = kKernelVmidMask;
  uint32_t sdma_instances = 0;            // 1 or 2 (APUs have one)
  uint32_t mes_doorbell_first_slot = 0;   // first 32-bit slot of the MES's aggregated doorbell page
  uint64_t scheduler_context_gpu = 0;     // zeroed 4 KiB page
  uint64_t query_status_fence_gpu = 0;    // 4 KiB page
  ArrayView<const uint32_t> gc_bases, mmhub_bases, osssys_bases;   // segment bases from IP discovery
  bool sriov = false;
  bool event_log = false;                 // the MES event log is on: logging enabled with its buffer
  uint64_t event_log_gpu = 0;
  bool firmware_contexts = false;         // use_rs64mem_for_proc_gang_ctx
  bool limit_single_process = false;      // process isolation enforced
};
// The frame contents of 10.2 for this chip and topology. kBadConfig for an SDMA count other than 1 or 2, a page address that is zero or
// not 4 KiB aligned, an event log without its buffer, a VMID mask beyond 16 bits, no GC segment base, or a doorbell page past the slot
// range.
[[nodiscard]] QueueStatus mes_hw_resources(const ChipInfo& chip, const KernelQueueTopology& topology, const MesResourceInputs& inputs,
                                           amd_core::MesHwResources* out);

struct MesSchedulerStart {
  uint64_t resource_page_gpu = 0;   // SET_HW_RESOURCES_1: the cleaner-shader fence page (and the MES info area after it on a VF)
  bool sriov_mes_info = false;
};
struct MesSchedulerState {
  bool hw_resources_1_sent = false;
  bool context_sizes_known = false;
  uint32_t process_contexts = 0, gang_contexts = 0;   // GET_CTX_ARRAY_SIZE, with firmware-kept contexts
  amd_core::MesStatus mes_status = amd_core::MesStatus::kOk;   // the status of the frame that failed
};
// 7.5 step 5: SET_HW_RESOURCES; SET_HW_RESOURCES_1 when the firmware is new enough (>= 0x52); QUERY_MES_STATUS; then, when the firmware
// keeps the contexts, QUERY_SCHEDULER_STATUS GET_CTX_ARRAY_SIZE (sizes above the array-index limits of 10.2 are refused as kMesFailed).
// Stops at the first frame that fails.
[[nodiscard]] QueueStatus start_mes_scheduler(amd_core::AmdCoreMes& mes, const amd_core::MesHwResources& resources,
                                              const MesSchedulerStart& start, MesSchedulerState* state);

// --- 10.4 mapping kernel queues ---------------------------------------------------------------------------------------------------------
struct KernelQueueBinding {
  KernelQueueSlot slot;
  uint64_t mqd_gpu = 0;    // 4-byte aligned
  uint64_t wptr_gpu = 0;   // the write-pointer shadow (4-byte aligned for gfx, 8 for compute)
};
enum class MapPath : uint8_t { kMes, kKiq };
// 7.5 step 5 / 10.2 / 10.4: once the MES scheduler runs and its firmware maps legacy queues (>= 0x47), kernel queues go through MES frames;
// otherwise through the KIQ ring.
MapPath kernel_queue_map_path(bool mes_running, const amd_core::MesFeatures& features);

// ADD_QUEUE with map_legacy_kq for each binding, in order. kUnsupported when the firmware cannot map legacy queues.
[[nodiscard]] QueueStatus map_kernel_queues_mes(amd_core::AmdCoreMes& mes, ArrayView<const KernelQueueBinding> queues);
// SET_RESOURCES with the compute queue mask (and the cleaner shader, 256-byte aligned or 0), then MAP_QUEUES for each binding (compute:
// ME 1, engine 0; gfx: ME 0, engine 4; VMID 0, one queue, the doorbell as a 32-bit slot).
[[nodiscard]] QueueStatus map_kernel_queues_kiq(amd_core::AmdCoreKiq& kiq, const ChipInfo& chip, ArrayView<const KernelQueueBinding> queues,
                                                uint64_t cleaner_shader_gpu);
// One MAP_QUEUES of a kernel queue, without SET_RESOURCES (the queue was mapped before with the resources already set: the re-map after a
// queue reset of 15.4).
[[nodiscard]] QueueStatus map_kernel_queue_kiq(amd_core::AmdCoreKiq& kiq, const KernelQueueBinding& queue);
// 7.5 step 3, scheduler pipe with the KIQ up: MAP_QUEUES with ME 2, engine 5, pipe 0, queue 0, doorbell 0x00B.
[[nodiscard]] QueueStatus map_mes_scheduler_queue_kiq(amd_core::AmdCoreKiq& kiq, uint64_t mqd_gpu, uint64_t wptr_gpu);
// The reverse at teardown and suspend: UNMAP_QUEUES ACTION 0 (preempt), engine select 5, doorbell 0x00B.
[[nodiscard]] QueueStatus unmap_mes_scheduler_queue_kiq(amd_core::AmdCoreKiq& kiq);

// Unmapping (10.2 REMOVE_QUEUE unmap_legacy_queue / 10.4 UNMAP_QUEUES). `after_reset`: the unmap follows a queue reset (MES:
// remove_queue_after_reset where the firmware has it; KIQ: ACTION 1 reset instead of 0 preempt).
[[nodiscard]] QueueStatus unmap_kernel_queue(MapPath path, amd_core::AmdCoreMes* mes, amd_core::AmdCoreKiq* kiq, const KernelQueueSlot& slot,
                                             bool after_reset);
// Preempting a gfx kernel queue without unmapping it: the firmware writes `fence_value` to `fence_gpu` (the ring's trailing fence) once
// the queue is preempted (MES preempt_legacy_gfx_queue; KIQ ACTION 3 with the fence).
[[nodiscard]] QueueStatus preempt_kernel_gfx_queue(MapPath path, amd_core::AmdCoreMes* mes, amd_core::AmdCoreKiq* kiq, const KernelQueueSlot& slot,
                                                   uint64_t fence_gpu, uint32_t fence_value);

}  // namespace hardware::amd_navi3x
