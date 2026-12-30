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

// The GFX9 kernel packets of docs/Hardware/AMD/Vega.md 10.7, the ring part of the graphics queue reset of 10.8, the CE / DE metadata and
// the graphics ring preemption of 10.9, and the cleaner-shader packet of 10.10, on top of AmdgpuCore's PM4 writer (AmdCorePm4Writer).
// Where AmdgpuCore's writer already emits the packet exactly as 10.7 gives it (COND_EXEC, FRAME_CONTROL, SWITCH_BUFFER, PFP_SYNC_ME, the
// KIQ fence, COPY_DATA of a register) it is used; the rest is formed here: the RELEASE_MEM fence with TC_MD_ACTION_EN, ACQUIRE_MEM, the
// pipeline sync, the per-ring register write control, the register waits and write-then-wait with the 8.3 fallback, the VM flush of
// 9.6 with PFP_SYNC_ME, the GDS switch, the GDS wave-ID reset before a compute IB, INDIRECT_BUFFER_CONST, CONTEXT_CONTROL with the CE
// RAM load, the NOP insertion rule and the 256-dword alignment, and WRITE_DATA through the CE / DE (DST_SEL 8).
//
// Register operands are absolute dword offsets (segment base of 4.2 + register offset), as every PM4 register field takes them.
//
// Every emitter checks its arguments first and writes nothing when they are wrong (it then marks the writer failed); a writer without
// room fails as AmdgpuCore's does. The emitters return writer.ok() so that a caller can stop at the first failure.
//
// Locking: the packet emitters have no state of their own; a writer belongs to one ring reservation. `preempt_gfx_ring` is called by the
// graphics ring's owner (it takes the ring's reservation and the KIQ, whose own lock serializes the KIQ ring).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Hub.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

// Which ring the packets are for: the register write control and the engines of the waits differ (10.7).
enum class RingKind : uint8_t { kGfx, kCompute, kKiq };

namespace packets {
// 10.7 opcodes this file forms itself (AmdCorePacketTables.hpp names them; static_asserts in the source check them against it).
inline constexpr uint8_t kIndirectBufferConst = 0x33, kIndirectBuffer = 0x3F, kWriteData = 0x37, kEventWrite = 0x46,
                         kReleaseMem = 0x49, kAcquireMem = 0x58, kSetConfigReg = 0x68, kContextControl = 0x28, kNop = 0x10,
                         kRunCleanerShader = 0xD2, kRunCleanerShader90 = 0xD7;
// Vega.Registers.md VGT_EVENT_TYPE.
inline constexpr uint32_t kEventCsPartialFlush = 7, kEventVsPartialFlush = 15, kEventPsPartialFlush = 16,
                          kEventCacheFlushAndInvTs = 20, kEventEnableLegacyPipeline = 62;
inline constexpr uint32_t kEventIndexPartialFlush = 4, kEventIndexEop = 5, kEventIndexOther = 0;
// 10.7 WRITE_DATA selections.
inline constexpr uint32_t kDstSelRegister = 0, kDstSelMemory = 5, kDstSelCeDeMemory = 8;
inline constexpr uint32_t kEngineMe = 0, kEnginePfp = 1, kEngineCe = 2;
// 10.7 CONTEXT_CONTROL words.
inline constexpr uint32_t kContextLoadEnable = 0x80000000u, kContextLoadGlobal = 0x8001u, kContextLoadCsSh = 0x01000000u,
                          kContextLoadPerContext = 0x10002u, kContextLoadCeRam = 0x10000000u;
// 10.7 memory sync.
inline constexpr uint32_t kAcquireSize = 0xFFFFFFFFu, kAcquireSizeHi = 0x00FFFFFFu, kAcquirePollInterval = 0xA;
// 10.7 waits.
inline constexpr uint32_t kPipelineSyncInterval = 4, kRegisterWaitInterval = 0x20;
// 10.7 NOP insertion and the ring alignment.
inline constexpr uint32_t kRingAlignWords = 256, kNopMaxCount = 0x3FFE;
// 10.7 frame sizes in dwords: a graphics job reserves kGfxFrameWords plus kGfxIbWords per IB (at most kGfxMaxIbs IBs); a compute IB
// takes kComputeIbWords (the GDS wave-ID reset included).
inline constexpr uint32_t kGfxFrameWords = 242, kGfxIbWords = 4, kGfxMaxIbs = 16, kComputeIbWords = 7;
// The sizes of the single packets (header included), for callers that reserve ring space.
inline constexpr uint32_t kFenceWords = 8, kMemSyncWords = 7, kGfxPipelineSyncWords = 13, kComputePipelineSyncWords = 9,
                          kGdsSwitchWords = 20, kContextControlWords = 3, kCleanerShaderWords = 2, kCeMetaWords = 14,
                          kDeMetaWords = 31, kGfxVmidResetTailWords = 37;
// 10.9: IB_COMPLETION_STATUS_PREEMPTED, written into the DE payload on resume (value: gap G-IBSTATUS).
inline constexpr uint32_t kIbCompletionPreempted = 1;
inline constexpr uint64_t kPageBytes = 4096;
}  // namespace packets

// The fence of 10.7 (RELEASE_MEM).
struct FenceRequest {
  uint64_t address = 0;        // 4-byte aligned for a 32-bit value, 8-byte for 64-bit
  uint64_t sequence = 0;
  bool wide = false;           // 64-bit value (DATA_SEL 2)
  bool interrupt = false;      // INT_SEL 2: interrupt once the write is confirmed
  bool writeback_only = false; // TC_NC | TC_WB only
  bool exec = false;           // EXECUTE
};

// The GDS / GWS / OA assignment of a VMID (10.7 GDS switch, sizes of 11.8).
struct GdsAssignment {
  uint32_t vmid = 0;
  uint32_t gds_base = 0, gds_size = 0;   // bytes
  uint32_t gws_base = 0, gws_size = 0;   // entries (of 64)
  uint32_t oa_base = 0, oa_size = 0;     // counters (of 16)
};

// The context save area of a VM (10.9): its GPU (virtual) address and size; CSA + size - GDS size must be page aligned.
struct CsaParams {
  uint64_t address = 0;
  uint64_t bytes = 0;
};

// 10.9 DE metadata for a preemptible IB.
struct DeMeta {
  CsaParams csa;
  // On resume: the v9_de_ib_state saved in the CSA (structs::de_ib_state::kWords words); empty for a first submission (a zeroed
  // payload). The copy written gets ib_completion_status = PREEMPTED.
  ArrayView<const uint32_t> saved;
};

// A graphics IB (10.7).
struct GfxIb {
  uint64_t address = 0;        // dword aligned
  uint32_t words = 0;          // below 2^20
  uint32_t vmid = 0;
  bool constant_engine = false;
  bool preemptible = false;    // PRE_ENB
  bool pre_resume = false;     // PRE_RESUME
};

enum class PreemptStatus : uint8_t { kOk, kBadArgument, kNoRoom, kKiqFailed, kTimeout };

class AmdGfx9Packets {
 public:
  // `gc` gives the chip and the register offsets; `kind` the ring the packets go on; `cp` the firmware versions (8.3 write-then-wait,
  // 10.10 gates).
  AmdGfx9Packets(const AmdGfx9Gc& gc, RingKind kind, const CpVersions& cp) : gc_(gc), kind_(kind), cp_(cp) {}

  RingKind kind() const { return kind_; }
  // 8.3: whether a single WAIT_REG_MEM operation 1 may be used on this ring (ME firmware on graphics, MEC on compute and the KIQ).
  bool write_wait_supported() const;

  // Fence: RELEASE_MEM count 6 (10.7).
  [[nodiscard]] bool fence(amd_core::AmdCorePm4Writer& w, const FenceRequest& f) const;
  // Memory sync: ACQUIRE_MEM count 5.
  [[nodiscard]] bool memory_sync(amd_core::AmdCorePm4Writer& w) const;
  // Pipeline sync: VS / PS partial flush on graphics, CS partial flush, then WAIT_REG_MEM on the fence address for `sequence` (low 32 bits).
  [[nodiscard]] bool pipeline_sync(amd_core::AmdCorePm4Writer& w, uint64_t fence_address, uint32_t sequence) const;
  // Register write with the ring's control word: graphics PFP | WR_CONFIRM, KIQ no-increment only, compute WR_CONFIRM.
  [[nodiscard]] bool write_register(amd_core::AmdCorePm4Writer& w, uint32_t reg, uint32_t value) const;
  // Register wait: WAIT_REG_MEM on a register, function equal, interval 0x20 (engine ME).
  [[nodiscard]] bool wait_register(amd_core::AmdCorePm4Writer& w, uint32_t reg, uint32_t reference, uint32_t mask) const;
  // Write-then-wait: one WAIT_REG_MEM operation 1 (engine PFP on graphics) when 8.3 allows it, else a write and a wait on `mask`.
  [[nodiscard]] bool write_then_wait(amd_core::AmdCorePm4Writer& w, uint32_t write_reg, uint32_t wait_reg, uint32_t value,
                                     uint32_t mask) const;
  // Register read on the KIQ: COPY_DATA register -> memory with WR_CONFIRM. Only on the KIQ.
  [[nodiscard]] bool read_register(amd_core::AmdCorePm4Writer& w, uint32_t reg, uint64_t address) const;
  // KIQ fence (10.7): WRITE_DATA of the sequence, then 0x20000000 to CPC_INT_STATUS when `interrupt`. Only on the KIQ.
  [[nodiscard]] bool kiq_fence(amd_core::AmdCorePm4Writer& w, uint64_t address, uint32_t sequence, bool interrupt) const;
  // VM flush (9.6 ring side) from AmdGfx9Hub::ring_flush, followed by PFP_SYNC_ME on graphics. Not on the KIQ.
  [[nodiscard]] bool vm_flush(amd_core::AmdCorePm4Writer& w, const RingFlush& flush) const;
  // GDS switch: four WRITE_DATA (engine ME, register, no confirm). Not on the KIQ; checked against the chip's GDS of 11.8.
  [[nodiscard]] bool gds_switch(amd_core::AmdCorePm4Writer& w, const GdsAssignment& gds) const;
  // Graphics IB (INDIRECT_BUFFER or INDIRECT_BUFFER_CONST). A preemptible non-CE IB of a VMID other than 0 needs `de` (10.9) and gets
  // the DE metadata written before it.
  [[nodiscard]] bool gfx_ib(amd_core::AmdCorePm4Writer& w, const GfxIb& ib, const DeMeta* de) const;
  // Compute IB: when `reset_gds_wave_id`, SET_CONFIG_REG GDS_COMPUTE_MAX_WAVE_ID = the chip value first (11.8; refused without GDS).
  [[nodiscard]] bool compute_ib(amd_core::AmdCorePm4Writer& w, uint64_t address, uint32_t words, uint32_t vmid, bool reset_gds_wave_id) const;
  // CONTEXT_CONTROL count 1: load enable, plus the context-switch loads, plus the CE RAM load.
  [[nodiscard]] bool context_control(amd_core::AmdCorePm4Writer& w, bool context_switch, bool load_ce_ram) const;
  // 10.10: RUN_CLEANER_SHADER (GC 9.4.2) or RUN_CLEANER_SHADER_9_0. Refused (nothing written) on Arcturus, with firmware below the
  // gates, or when no cleaner shader was installed (`installed`: its address went to SET_RESOURCES). Not on the KIQ.
  [[nodiscard]] bool cleaner_shader(amd_core::AmdCorePm4Writer& w, bool installed) const;
  // 10.9 CE metadata: WRITE_DATA engine CE, DST_SEL 8, WR_CONFIRM, to the CSA's ce_payload: zeros, or `saved` on resume. Graphics only.
  [[nodiscard]] bool ce_meta(amd_core::AmdCorePm4Writer& w, const CsaParams& csa, ArrayView<const uint32_t> saved) const;
  // 10.9 DE metadata: engine PFP, DST_SEL 8, to the CSA's de_payload; the GDS backup address set. Graphics only.
  [[nodiscard]] bool de_meta(amd_core::AmdCorePm4Writer& w, const DeMeta& de) const;
  // 10.8 graphics queue reset, step 2 (after the KIQ request of AmdGfx9Cp::request_vmid_reset): fence `first`, wait on it (ME), CP_VMID_RESET
  // = 0, ENABLE_LEGACY_PIPELINE, fence `second`, wait on it (PFP). Both fences go to `fence_address` (32-bit). Graphics only.
  [[nodiscard]] bool gfx_vmid_reset_tail(amd_core::AmdCorePm4Writer& w, uint64_t fence_address, uint32_t first, uint32_t second) const;

  // 10.7 NOP insertion: one NOP header with count min(n - 2, 0x3FFE) and count + 1 filler words, then single NOPs for the rest.
  static bool insert_nops(amd_core::AmdCorePm4Writer& w, uint32_t n);
  // Pads with insert_nops until the writer's position is a multiple of 256 dwords (the ring alignment of 10.7).
  static bool align_ring(amd_core::AmdCorePm4Writer& w);
  // 10.9 GDS backup address of the DE payload: CSA + size - GDS size; absent unless that is page aligned and inside the CSA.
  [[nodiscard]] static Optional<uint64_t> gds_backup_address(const CsaParams& csa, uint32_t gds_bytes);

 private:
  bool gfx() const { return kind_ == RingKind::kGfx; }
  bool chip_has_graphics() const;
  // WRITE_DATA to memory through an engine with DST_SEL `dst`: header, control, address, then `count` words of `payload` (zeros past
  // its end), with `status_word` (index into the payload, or kNoPatch) replaced by `status`.
  static void write_data_memory(amd_core::AmdCorePm4Writer& w, uint32_t engine, uint32_t dst, uint64_t address,
                                ArrayView<const uint32_t> payload, uint32_t count, uint32_t status_word, uint32_t status);
  static constexpr uint32_t kNoPatch = 0xFFFFFFFFu;

  const AmdGfx9Gc& gc_;
  RingKind kind_;
  CpVersions cp_;
};

// 10.9 graphics ring preemption, steps 1-4: the conditional-execute slot of `gfx_ring` set to 0 ("skip"), a trailing fence (EXECUTE |
// interrupt) to the ring's trailing-fence slot with `trail_sequence`, KIQ UNMAP_QUEUES PREEMPT_QUEUES_NO_UNMAP for the graphics queue
// (engine 4, the ring's doorbell, the trailing fence), the trailing fence polled for `timeout_us`, CP_VMID_PREEMPT = 0 and the condition
// set back to 1 (execute). Steps 4's writes happen also after a time-out or a KIQ failure, so the ring is never left skipping.
[[nodiscard]] PreemptStatus preempt_gfx_ring(AmdGfx9Gc& gc, amd_core::AmdCoreKiq& kiq, amd_core::AmdCoreRing& gfx_ring, uint32_t trail_sequence,
                                             uint64_t timeout_us = kUsualTimeoutUs);

}  // namespace hardware::amd_gfx9
