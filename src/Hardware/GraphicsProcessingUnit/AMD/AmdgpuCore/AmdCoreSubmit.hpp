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

// What the kernel puts on a ring for one job, and the checks that a ring works (docs/Hardware/AMD/AmdgpuCore.md 6.9, 9.7, 10.4, 10.8,
// 10.10): the HDP flush and invalidate (by the CPU and in a ring), the ring VM flush of 9.7 (semaphore, page-table base, REQ/ACK, PFP sync,
// PASID lookup) for PM4 and SDMA rings, the GFX/compute submission frame of 10.4 with its exact size, and the ring and IB tests.
//
// Everything here writes through a writer the caller got from a ring reservation; nothing locks. The CPU-side HDP functions go through
// AmdCoreMmio (thread context only).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmHub.hpp"

namespace hardware::amd_core {


// --- 6.9 HDP ---------------------------------------------------------------------------------------------------------------------------
struct HdpPlatform {
  IpVersion hdp;
  IpVersion nbio;
  bool virtual_function = false;
  bool sriov_runtime = false;            // SR-IOV runtime mode: CPU flushes go through the KIQ when it runs
  uint32_t cpu_page_bytes = 4096;
  bool x86_apu_not_passed_through = false;   // the aperture is not cached: no flush, no invalidate
  bool xgmi_cpu_attached = false;
};
// The byte offset of the remap hole in the register BAR: 0x80000 minus the CPU page size, 0x1A000 on NBIO 7.9, 0x44000 on NBIO 7.11.
uint32_t hdp_remap_hole_byte(IpVersion nbio, uint32_t cpu_page_bytes);
// Whether the remapped flush register is used (bare metal with 4 KiB pages) instead of the NBIO flush register itself.
bool hdp_uses_remap(const HdpPlatform& platform);
bool hdp_flush_needed(const HdpPlatform& platform);
// HDP 4.x except 4.4.0, 4.4.2 and 4.4.5, and HDP 5.0, have HDP_READ_CACHE_INVALIDATE; 5.2, 6 and 7 need no invalidate.
bool hdp_has_read_cache_invalidate(IpVersion hdp);
// The bit of a ring's engine in GPU_HDP_FLUSH_REQ/DONE: GFX (ME 0) CP0 << pipe, compute ME 1 CP2 << pipe, ME 2 CP6 << pipe; SDMA n bit
// 10 + n. Absent for an engine without a bit.
[[nodiscard]] Optional<uint32_t> hdp_flush_bit_cp(uint32_t me, uint32_t pipe);
[[nodiscard]] Optional<uint32_t> hdp_flush_bit_sdma(uint32_t instance);

// The registers the HDP code uses, as absolute dword indices (resolved from the discovery bases by the caller).
struct HdpRegisters {
  uint32_t nbio_flush_cntl = kNoRegister;     // the NBIO HDP_MEM_COHERENCY_FLUSH_CNTL (BIF_BX_PF1_... on NBIO 7.11)
  uint32_t flush_request = kNoRegister;       // GPU_HDP_FLUSH_REQ
  uint32_t flush_done = kNoRegister;          // GPU_HDP_FLUSH_DONE
  uint32_t read_cache_invalidate = kNoRegister;   // HDP_READ_CACHE_INVALIDATE (when the HDP version has it)
  uint32_t memsize = fixed_reg::kRccConfigMemsize;
};
enum class HdpPath : uint8_t { kSkipped, kRemap, kNbio, kKiq };
// The CPU flush of 6.9: which path it takes, and the register word it writes (kNoRegister when skipped or through the KIQ).
struct HdpFlushPlan {
  HdpPath path = HdpPath::kSkipped;
  uint32_t reg = kNoRegister;
};
HdpFlushPlan hdp_flush_plan(const HdpPlatform& platform, const HdpRegisters& registers, bool kiq_running);
// Performs a CPU flush that does not go through the KIQ (write 0, read RCC_CONFIG_MEMSIZE back). False when the plan says KIQ.
[[nodiscard]] bool hdp_flush_cpu(AmdCoreMmio& mmio, const HdpFlushPlan& plan, const HdpRegisters& registers);
// The CPU invalidate: write 1 to HDP_READ_CACHE_INVALIDATE and read it back (nothing where the version or platform needs none).
void hdp_invalidate_cpu(AmdCoreMmio& mmio, const HdpPlatform& platform, const HdpRegisters& registers);

// --- 9.7 ring VM flush ------------------------------------------------------------------------------------------------------------------
struct RingVmFlush {
  bool semaphore = false;
  uint32_t sem_reg = kNoRegister, req_reg = kNoRegister, ack_reg = kNoRegister;
  uint32_t base_lo_reg = kNoRegister, base_hi_reg = kNoRegister;
  uint32_t engine = 0;
  uint32_t request = 0;        // the REQ value for the VMID
  uint32_t vmid = 0;
  uint64_t pde = 0;            // the root PDE of the job's page table
  bool pfp_sync = false;       // GFX ring: PFP_SYNC_ME after the flush
  uint32_t pasid_lut_reg = kNoRegister;   // IH_VMID_n_LUT (GFXHUB) or IH_VMID_n_LUT_MM (MMHUB) of this VMID, if written
  uint32_t pasid = 0;
};
// The registers of 9.7 for `vmid` on invalidation engine `engine` of a hub. False if the hub lacks one of them.
[[nodiscard]] bool ring_vm_flush_for(const AmdCoreVmHub& hub, uint32_t engine, uint32_t vmid, FlushType type, uint64_t pde, bool semaphore,
                                     RingVmFlush* out);
uint32_t ring_vm_flush_words(const RingVmFlush& flush);
// PM4 rings: register writes and waits go through the PFP on a GFX ring (`gfx_ring`), through the ME on compute rings and the KIQ.
void emit_ring_vm_flush(AmdCorePm4Writer& writer, const RingVmFlush& flush, bool gfx_ring);
// SDMA rings (10.8): register writes of the base, then the invalidation packet; SDMA versions without that packet are refused. The
// semaphore and the PASID lookup use the SDMA forms of 6.6 (POLL_REGMEM on the register, SRBM_WRITE).
void emit_ring_vm_flush(AmdCoreSdmaWriter& writer, const RingVmFlush& flush);

// --- 10.4 submission frame --------------------------------------------------------------------------------------------------------------
struct JobIb {
  uint64_t address = 0;
  uint32_t size_words = 0;
  IbOptions options;
};
struct KernelJob {
  bool compute = false;                   // compute ring (else GFX)
  bool pipeline_sync = false;             // wait for the ring's previous fence (VMID change)
  uint32_t last_sequence = 0;
  bool vm_flush = false;
  RingVmFlush vm;
  uint32_t vm_fence_sequence = 0;         // the fence written after the VM flush
  ArrayView<const uint32_t> preamble;     // per-generation words of step 3 (SPM VMID, GDS switch, memory sync, GFX shadow)
  bool cond_exec = false;
  bool hdp_flush = false;
  uint32_t hdp_request_reg = kNoRegister, hdp_done_reg = kNoRegister, hdp_bit = 0;
  bool context_control = false;           // GFX
  bool context_switch = false;
  bool frame_control = false;             // GFX rings that use it
  bool tmz = false;
  bool reset_gds_max_wave = false;        // compute
  uint32_t gds_max_wave_reg = kNoRegister, gds_max_wave_value = 0;
  ArrayView<const JobIb> ibs;
  bool hdp_invalidate = false;
  uint32_t hdp_invalidate_reg = kNoRegister;
  bool user_fence = false;
  uint64_t user_fence_address = 0, user_fence_value = 0;
  uint32_t sequence = 0;                  // the ring fence
  bool interrupt = true;
  bool switch_buffer = false;             // GFX rings that have one
};
// The exact number of words emit_kernel_job() writes (before the ring's padding).
uint32_t kernel_job_words(const KernelJob& job);
// Writes the frame of 10.4 steps 2 to 12 (step 1, the reservation, and the commit are the caller's). The ring fence goes to `fence_address`,
// the conditional execute reads `cond_exec_address`.
void emit_kernel_job(AmdCorePm4Writer& writer, const KernelJob& job, uint64_t fence_address, uint64_t cond_exec_address);

// --- 10.10 ring and IB tests ------------------------------------------------------------------------------------------------------------
enum class RingTestResult : uint8_t { kPassed, kNoRoom, kTimeout, kNoWriteback, kBadPacket, kFenceTimeout, kWrongValue, kNotReady };
inline constexpr uint32_t kRingTestPreset = 0xCAFEDEADu, kRingTestValue = 0xDEADBEEFu;
inline constexpr uint32_t kRingTestReads = 100'000;
// GFX/compute (and KIQ with `kiq`): `scratch_reg` is SCRATCH_REG0 as an absolute dword index (in the UCONFIG range for SET_UCONFIG_REG).
[[nodiscard]] RingTestResult ring_test_pm4(AmdCoreRing& ring, AmdCoreMmio& mmio, CpGeneration generation, uint32_t scratch_reg, bool kiq);
[[nodiscard]] RingTestResult ring_test_sdma(AmdCoreRing& ring, AmdCoreMmio& mmio, SdmaVersion version);
// The fence time-out of an IB test (ms).
uint32_t ib_test_timeout_ms(RingType type, bool xgmi_hive, bool sriov_runtime, bool virtual_function);
// The IB tests: the IB is `ib` (CPU view, at least 8 words) at GPU address `ib_address` (32-byte aligned for SDMA).
[[nodiscard]] RingTestResult ib_test_pm4(AmdCoreRing& ring, AmdCoreFences& fences, CpGeneration generation, ArrayView<uint32_t> ib,
                                         uint64_t ib_address, uint32_t timeout_ms);
[[nodiscard]] RingTestResult ib_test_sdma(AmdCoreRing& ring, AmdCoreFences& fences, SdmaVersion version, ArrayView<uint32_t> ib,
                                          uint64_t ib_address, uint32_t timeout_ms);

}  // namespace hardware::amd_core
