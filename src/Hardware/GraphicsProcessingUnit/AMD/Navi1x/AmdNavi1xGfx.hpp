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

// The graphics-core bring-up of Navi1x.md 7.3 with the queue side of 7.8: the sequencer that runs the building blocks of the unit in the
// document's order and owns every buffer and ring it creates.
//
//   1. golden registers (7.4; the SPM tables too);
//   2. direct loading only: GPA mode off (CPC_PSP_DEBUG and CPG_PSP_DEBUG GPA_OVERRIDE). The SMU image of that step does not exist for the
//      chips of the direct path (section 8 lists none for Cyan Skillfish; the status file's open gaps), so nothing is loaded for it;
//   3. no cleaner shader (its program is not in the document: AmdNavi1xRings, open gap);
//   4. the GRBM CAM (6.7; skipped by AmdNavi1xGc on a virtual function);
//   5. the constants (7.5): GB_ADDR_CONFIG, render backends, tile steering, VMID apertures, GDS;
//   6. the RLC (7.6): the clear-state buffer (VRAM, the 7.6 stream with the tile steering of step 5, HDP flushed), then the PSP bring-up
//      (wait for the autoload) or the direct one (RLC microcode through RLC_GPM_UCODE);
//   7. the TCP harvest fix-up (7.7);
//   8. the command processor (7.8): with direct loading the four engines' microcode in VRAM and their caches pointed at it; then halt both,
//      the KIQ selected in RLC_CP_SCHEDULERS (ME 1, the last pipe, the lowest queue no kernel compute ring uses), compute released, the
//      KIQ's MQD (GTT), EOP (VRAM) and ring (GTT) set up and committed by register writes (10.3); graphics released, the legacy graphics
//      ring (7.9) programmed and the clear state sent on it (7.8 step 3); SET_RESOURCES and one MAP_QUEUES per kernel compute ring through
//      the KIQ, the KIQ ring tested (step 4); every ring tested (step 5);
//   9. the privileged-register, privileged-instruction and bad-opcode interrupts of the graphics ring (14.4 sources 183-185).
//
// A failure stops the sequence: start() returns the step and the cause, and shutdown() (also run by the destructor) halts the engines,
// gives every ring's write-back slots back and releases every buffer. Thread context only (the building blocks take mutexes and sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRings.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// Ring sizes: the document gives none (the status file's open gaps). 64 KiB holds far more than one submission of the kernel's frames;
// the KIQ carries only short packets.
inline constexpr uint32_t kGfxRingBytes = 64 * 1024;
inline constexpr uint32_t kComputeRingBytes = 64 * 1024;
inline constexpr uint32_t kKiqRingBytes = 4096;
inline constexpr uint32_t kKiqMe = 1;
inline constexpr uint32_t kKiqPipe = kComputePipes - 1;
inline constexpr uint32_t kQueuesPerPipe = 8;

// 7.3 step 2: GPA_OVERRIDE (bit 3) of CPC_PSP_DEBUG and CPG_PSP_DEBUG.
inline constexpr uint32_t kGpaOverride = 0x8;

// The KIQ's queue on pipe kKiqPipe of ME 1: queue 0 (the document's) unless a kernel compute ring is there, else the lowest free queue.
// False for a bad ring count.
[[nodiscard]] bool kiq_queue(uint32_t compute_rings, uint32_t* queue);

enum class GfxStep : uint8_t {
  kNone,
  kArguments,      // a bad configuration (no chip, ring count 0 or above 8, a direct path without its images)
  kGolden,         // step 1
  kConstants,      // step 5
  kClearState,     // step 6: the clear-state buffer
  kRlc,            // step 6
  kTcpHarvest,     // step 7
  kCpLoad,         // step 8: direct microcode
  kCpHalt,         // step 8: CP_STAT never 0, or a refused guarded CP_ME_CNTL write
  kKiq,            // step 8: the KIQ (selection, MQD, commit, ring)
  kGfxRing,        // step 8: the legacy graphics ring and its clear state
  kComputeRings,   // step 8: SET_RESOURCES, the compute MQDs and MAP_QUEUES
  kRingTest,       // step 8 (7.8 steps 4 and 5)
  kInterrupts,     // step 9
};
const char* gfx_step_name(GfxStep step);

enum class GfxStatus : uint8_t {
  kOk,
  kBadArgument,
  kNoMemory,
  kTimeout,       // a wait of the step ended (autoload, CP idle, cache invalidate, KIQ fence, HQD dequeue)
  kRefused,       // a guarded write or a KIQ request the hardware refused
  kBadImage,      // a direct-load image that is empty or not of whole dwords
  kBadLayout,     // the GC layout and GB_ADDR_CONFIG do not fit the register map
  kRingFailed,    // a ring test failed (the ring is marked not ready)
};
const char* gfx_status_name(GfxStatus status);

struct GfxSetup {
  const ChipInfo* chip = nullptr;
  LoadPath path = LoadPath::kPsp;
  GcLayout layout;                       // 7.5 (layout_from_gc_info, or a discovery table's)
  const AmdNavi1xFirmware* firmware = nullptr;   // the CP versions; on the direct path also the RLC and CP images
  uint32_t compute_rings = kKernelComputeRings;  // 1-8 kernel compute rings (10.9)
  bool with_spm = true;                  // the SPM golden tables (7.4)
  bool gfxoff_used = false;              // GFXOFF is the SMU's (15.6): not used until the SMU is brought up
};

struct GfxResult {
  GfxStep step = GfxStep::kNone;
  GfxStatus status = GfxStatus::kOk;
  uint32_t ring = 0;                     // kComputeRings / kRingTest: which ring (compute index; kGfxRingIndex, kKiqRingIndex)
  bool ok() const { return status == GfxStatus::kOk; }
};
inline constexpr uint32_t kGfxRingIndex = 0x100, kKiqRingIndex = 0x101;

class AmdNavi1xGfx {
 public:
  static constexpr uint32_t kMaxBuffers = 4 + 3 * kKernelComputeRings + 4;   // CSIB, KIQ (3), gfx ring, compute (3 each), CP images (4)

  // `doorbells` is the doorbell BAR (BAR 2). The write-back pages must hold room for every ring's slots.
  AmdNavi1xGfx(AmdNavi1xGc& gc, AmdNavi1xGmc& gmc, IAmdNavi1xGpuMemory& memory, amd_core::AmdCoreWriteback& writeback,
               driver::IRegisterSpace& doorbells)
      : gc_(gc), gmc_(gmc), memory_(memory), writeback_(writeback), doorbells_(doorbells) {}
  ~AmdNavi1xGfx() { shutdown(); }
  AmdNavi1xGfx(const AmdNavi1xGfx&) = delete;
  AmdNavi1xGfx& operator=(const AmdNavi1xGfx&) = delete;

  // 7.3 steps 1 to 9. A second start() shuts the first down; a failed one shuts itself down (the result names the step and cause).
  [[nodiscard]] GfxResult start(const GfxSetup& setup);
  // Halts graphics and compute (when started at all), drops the rings and releases every buffer.
  void shutdown();
  bool running() const { return running_; }

  const GcConfig& config() const { return config_; }
  uint32_t kiq_queue_index() const { return kiq_queue_; }
  uint32_t compute_ring_count() const { return compute_count_; }
  amd_core::AmdCoreRing* kiq_ring() { return kiq_ring_.has_value() ? &kiq_ring_.value() : nullptr; }
  AmdNavi1xKiq* kiq() { return kiq_.has_value() ? &kiq_.value() : nullptr; }
  amd_core::AmdCoreRing* gfx_ring() { return gfx_ring_.has_value() ? &gfx_ring_.value() : nullptr; }
  amd_core::AmdCoreRing* compute_ring(uint32_t index) {
    return index < compute_count_ && compute_[index].ring.has_value() ? &compute_[index].ring.value() : nullptr;
  }
  uint64_t clear_state_address() const { return csib_.gpu_address; }
  uint32_t clear_state_bytes() const { return csib_bytes_; }
  const AmdNavi1xCleanerShader* cleaner_shader() const { return cleaner_.has_value() ? &cleaner_.value() : nullptr; }

 private:
  struct ComputeQueue {
    amd_fw::GpuBuffer mqd, eop, ring_buffer;
    Optional<amd_core::AmdCoreRing> ring;
    ComputeRingPlace place;
  };

  [[nodiscard]] GfxStatus allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out);
  void release(amd_fw::GpuBuffer& buffer);
  [[nodiscard]] GfxResult run(const GfxSetup& setup);
  [[nodiscard]] GfxResult fail(GfxStep step, GfxStatus status, uint32_t ring = 0);
  [[nodiscard]] GfxResult build_clear_state();
  [[nodiscard]] GfxResult start_rlc();
  [[nodiscard]] GfxResult load_cp_direct();
  [[nodiscard]] GfxResult start_kiq(const CpFirmware& cp);
  [[nodiscard]] GfxResult start_gfx_ring();
  [[nodiscard]] GfxResult map_compute_rings();
  [[nodiscard]] GfxResult test_rings();
  [[nodiscard]] GfxResult enable_interrupts();
  [[nodiscard]] GfxStatus make_ring(amd_core::RingType type, const amd_fw::GpuBuffer& buffer, uint32_t doorbell_number,
                                    Optional<amd_core::AmdCoreRing>& out);
  [[nodiscard]] GfxStatus compute_mqd(const amd_fw::GpuBuffer& mqd, const amd_fw::GpuBuffer& eop, const amd_core::AmdCoreRing& ring,
                                      uint32_t me, uint32_t pipe, uint32_t queue, uint32_t doorbell_number, bool high_priority, bool kiq);

  AmdNavi1xGc& gc_;
  AmdNavi1xGmc& gmc_;
  IAmdNavi1xGpuMemory& memory_;
  amd_core::AmdCoreWriteback& writeback_;
  driver::IRegisterSpace& doorbells_;
  GfxSetup setup_;
  GcConfig config_;
  bool touched_ = false;   // the engines were halted or released at least once: shutdown() halts them
  bool running_ = false;
  uint32_t kiq_queue_ = 0;
  uint32_t compute_count_ = 0;
  uint32_t csib_bytes_ = 0;
  amd_fw::GpuBuffer csib_, kiq_mqd_, kiq_eop_, kiq_ring_buffer_, gfx_ring_buffer_, cp_code_[4];
  Optional<amd_core::AmdCoreRing> kiq_ring_, gfx_ring_;
  Optional<amd_core::AmdCoreFences> kiq_fences_;
  Optional<AmdNavi1xKiq> kiq_;
  Optional<AmdNavi1xCleanerShader> cleaner_;
  ComputeQueue compute_[kKernelComputeRings];
};

}  // namespace hardware::amd_navi1x
