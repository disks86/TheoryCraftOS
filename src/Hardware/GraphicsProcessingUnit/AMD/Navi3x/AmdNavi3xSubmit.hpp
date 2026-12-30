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

// Kernel-queue submission on GC 11 gfx and compute rings (Navi3x.md 10.5, 10.6): the packets the kernel wraps around user IBs, in ring
// order, and the ring and IB tests.
//
// A job is written into a ring reservation through an AmdCorePm4Writer; the caller commits it (AmdCoreRing::commit pads to the ring
// alignment, 10.5 step 7). The conditional-execution guard of step 1 covers the job's packets from the VM switch to the last IB, and
// never the fence and the frame end, so that a skipped job still signals its fence and closes its frame (status file).
//
// Locking: the ring's owner serializes the writers (AmdCoreRing's rule); the tests take the ring for their duration.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class SubmitStatus : uint8_t {
  kOk,
  kBadJob,        // an argument the packets cannot carry (alignment, size, VMID, a DE-meta block without a CSA, no IB)
  kNoRoom,        // the writer ran out of room
  kTimeout,       // a test did not see its value
  kNotReady,      // the ring is not initialised
  kUnreachable,   // SCRATCH_REG0 past the register BAR
};
const char* submit_status_name(SubmitStatus status);

// 10.5 step 6 and the ACQUIRE_MEM of "other packets".
inline constexpr uint32_t kAcquireMemGcrAll = 0x0000C3B1;
inline constexpr uint32_t kPipelineSyncInterval = 4;
inline constexpr uint32_t kRingTestPreset = 0xCAFEDEAD, kRingTestPattern = 0xDEADBEEF;

// The draw-engine metadata record (v10_de_ib_state) in the CSA's v10_gfx_meta_data (Navi1x.Structures.md).
inline constexpr uint32_t kDeMetaDwordOffset = 64, kDeMetaDwords = 27, kDeMetaGdsBackupLo = 22, kDeMetaGdsBackupHi = 23;
inline constexpr uint32_t kGfxMetaDataBytes = 4096;
// The GDS backup address of the DE record: the page-aligned tail of the CSA (the last `gds_bytes` of a `csa_bytes` area, rounded up
// to 4 KiB). Empty when `gds_bytes` exceeds the CSA or the result would not leave the GDS image inside it.
[[nodiscard]] Optional<uint64_t> csa_gds_backup_address(uint64_t csa_gpu, uint64_t csa_bytes, uint64_t gds_bytes);

struct JobIb {
  uint64_t gpu = 0;          // 4-byte aligned
  uint32_t words = 0;        // 1 .. 2^20 - 1
  bool preemptible = false;  // gfx: PRE_ENB on this IB (AMDGPU_IB_FLAG_PREEMPT of a CS IB); also set for every IB by GfxJob::preemptible
  bool secure = false;       // gfx: inside a TMZ frame (AMDGPU_IB_FLAG_SECURE; GfxJob::per_ib_secure)
};

struct GfxJob {
  bool compute = false;                  // a compute ring (no CONTEXT_CONTROL / FRAME_CONTROL, VALID in the IB control)
  bool cond_exec = false;                // step 1: guard on the ring's conditional-execution slot
  uint64_t cond_exec_gpu = 0;
  // Step 2: the VM switch when the VMID or the page directory changes.
  AmdNavi3xHub* hub = nullptr;           // null: no VM switch
  uint32_t vm_engine = 0;                // the ring's invalidation engine on GFXHUB
  uint64_t pde = 0;                      // the page directory word for set_context_base / the flush
  bool vm_semaphore = false;
  bool pipeline_sync = false;            // step 2: wait for the previous fence
  uint64_t previous_fence_gpu = 0;
  uint32_t previous_sequence = 0;
  bool context_switch = false;           // step 3
  bool tmz = false;                      // step 4
  ArrayView<const JobIb> ibs;            // step 5, at least one
  uint32_t vmid = 0;                     // 0 .. 15
  bool preemptible = false, pre_resume = false;   // gfx only
  bool f32_firmware = false;             // F32 CP firmware: the DE-meta write before a gfx IB with a non-zero VMID
  uint64_t csa_gpu = 0;                  // the context save area (v10_gfx_meta_data at its start), 4-byte aligned
  uint64_t gds_backup_gpu = 0;           // csa_gds_backup_address()
  ArrayView<const uint32_t> de_resume_payload;    // with pre_resume: the 27-dword record saved at preemption
  bool set_gds_max_wave_id = false;      // compute: GDS_COMPUTE_MAX_WAVE_ID before the IB
  uint32_t gds_max_wave_id = 0;
  // CS jobs (AmdNavi3xJobRing):
  ArrayView<const uint32_t> vm_extra;    // words written verbatim after the VM switch of step 2 (the GDS switch of 11.4), inside the guard
  bool memory_sync = false;              // ACQUIRE_MEM with every cache (0xC3B1) before the IBs (an IB asked for EMIT_MEM_SYNC)
  bool per_ib_secure = false;            // gfx: FRAME_CONTROL follows each IB's `secure` (an end and a new begin where it changes) instead
                                         // of `tmz`
  bool user_fence = false;               // the CS user fence: a 64-bit RELEASE_MEM of `user_fence_value` without an interrupt, before step 6
  uint64_t user_fence_gpu = 0;           // 8-byte aligned
  uint64_t user_fence_value = 0;
  // Step 6.
  uint64_t fence_gpu = 0;
  uint64_t sequence = 0;
  uint32_t fence_flags = 0;              // amd_core::kFenceFlag*
};
// The words emit_job() writes for `job` (before the ring's padding), for the ring reservation of a CS job.
uint32_t job_words(const GfxJob& job);

// Writes one job (10.5 steps 1 to 6; step 7 is the ring's commit). On failure the writer is refused and the reservation must be undone.
[[nodiscard]] SubmitStatus emit_job(AmdNavi3xGc& gc, amd_core::AmdCorePm4Writer& writer, const GfxJob& job);
// ACQUIRE_MEM with every cache written back and invalidated (10.5, 0xC3B1).
void emit_acquire_mem_all(amd_core::AmdCorePm4Writer& writer);

// --- 16.4 register shadowing of kernel gfx queues ---------------------------------------------------------------------------------------
// Off for kernel queues on GFX11 (performance; user space replays its preamble after a context switch). The binding below is what a
// kernel gfx queue runs when shadowing is turned on (kernel_gfx_shadowing = true in a configuration that asks for it): the MQD then also
// carries the shadow address (10.3 `shadow_base_lo/hi`).
inline constexpr bool kKernelGfxShadowingDefault = false;
inline constexpr uint32_t kShadowBindingAlign = 256;   // the [31:8] address fields of SET_Q_PREEMPTION_MODE

struct ShadowBinding {
  uint64_t cond_exec_gpu = 0;   // the guard slot (4-byte aligned): a repeated identical binding is skipped when it reads 0
  uint64_t shadow_gpu = 0;      // register shadow (kGfxShadowBytes), 256-byte aligned; 0: no shadow (IB VMID must be 0 then)
  uint64_t gds_backup_gpu = 0;  // 256-byte aligned or 0
  uint64_t csa_gpu = 0;         // context save area (kGfxCsaBytes), 256-byte aligned or 0
  uint32_t ib_vmid = 0;         // 0 .. 15
  bool init_shadow = false;     // the CP initialises the shadow memory (the first binding of a new buffer)
};
// 10.5 "binding the shadow buffers": COND_EXEC over SET_Q_PREEMPTION_MODE (8 body dwords). kBadJob for an unaligned or 48-bit-overflowing
// address, a VMID above 15, or a non-zero VMID without a shadow address; kNoRoom when the writer is full (the writer is refused either way).
[[nodiscard]] SubmitStatus emit_shadow_binding(amd_core::AmdCorePm4Writer& writer, const ShadowBinding& binding);

// 10.6: SCRATCH_REG0 = 0xCAFEDEAD by the CPU, SET_UCONFIG_REG of 0xDEADBEEF on the ring, poll every microsecond up to the timeout.
// A failure marks the ring not ready.
[[nodiscard]] SubmitStatus ring_test(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us = 100'000);
// 10.6 for a queue without register rights: the same through a write-back slot and WRITE_DATA.
[[nodiscard]] SubmitStatus ring_test_memory(amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us = 100'000);
// 11.2 "when the kernel gfx queues start": on gfx ring 0, CP_MAX_CONTEXT = 7 and CP_DEVICE_ID = 1 through MMIO, then the whole clear-state
// buffer (build_clear_state's words) on the ring; on gfx ring 1 (pipe 1) only CLEAR_STATE 0. kBadJob for another ring index or a ring that
// is not a gfx ring; kNotReady / kNoRoom when the ring cannot take it (nothing is committed then).
[[nodiscard]] SubmitStatus submit_clear_state(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, uint32_t gfx_ring, uint32_t tile_steering_override = 0);
// 10.6 IB test: `ib` (CPU view of at least 5 words at `ib_gpu`) gets a WRITE_DATA of 0xDEADBEEF to a slot preset to 0xCAFEDEAD; the ring
// runs it with a fence to the ring's fence slot (sequence = the slot's value + 1); wait for the fence, then check the slot.
[[nodiscard]] SubmitStatus ib_test(amd_core::AmdCoreRing& ring, ArrayView<uint32_t> ib, uint64_t ib_gpu, driver::ITimeSource& time,
                                   uint64_t timeout_us = 100'000);

}  // namespace hardware::amd_navi3x
