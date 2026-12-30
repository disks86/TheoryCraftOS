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

// SDMA 4.4.2 / 4.4.4 / 4.4.5 of the MI300 family (docs/Hardware/AMD/Vega.Mi300.md 7.3-7.7, with Vega.md 13.1 for what they share):
// four engines per AID, logical engine e at physical d = GET_INST(e) with its own register copy (AmdGfx9Mi300Mmio, block kSdma).
//   - 7.3 golden settings (SDMA_GB_ADDR_CONFIG and _READ: NUM_BANKS 4, PIPE_INTERLEAVE_SIZE 0, other fields kept); the page queue is
//     never enabled, only the gfx queue;
//   - 7.4 start for an engine mask, bare metal (direct microcode load, un-halt, context switching with the phase quanta,
//     SDMA_UTCL1_TIMEOUT) and VF (context switching off, queues stopped, halted; context switching and un-halt after the queues);
//   - 7.5 gfx-queue resume and stop (left running on bare metal during a GPU reset, for the reset's FREEZE request);
//   - 7.6 the HDP flush reference / mask of each ring, the trap enable, the idle test, clock gating (SDMA_CLK_CTRL SOFT_OVERRIDE0-5);
//   - 7.7 engine reset through the SMU's ResetSDMA (0x4D, parameter 1 << physical engine), 50 us, HALT polled to 0, then a restart
//     of that engine without microcode.
// The packets, ring writes and ring tests are those of Vega.md 13.1 (AmdGfx9Sdma / AmdCoreRing); this class owns the registers.
//
// Threads: one kernel::Mutex serializes every sequence.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kMi300SdmaUtcl1Timeout = 0x00800080u;
inline constexpr uint32_t kMi300SdmaGoldenNumBanks = 4;
inline constexpr uint32_t kMi300SdmaClkSoftOverrides = 0x3Fu << 26;   // SOFT_OVERRIDE5 (bit 26) .. SOFT_OVERRIDE0 (bit 31)
inline constexpr uint32_t kMi300SmuMsgResetSdma = 0x4D;                // PPSMC_MSG_ResetSDMA, SMU 13.0.6
inline constexpr uint64_t kMi300SdmaResetSettleUs = 50;
inline constexpr uint32_t kMi300SdmaMinRingBytes = 256;
inline constexpr uint64_t kMi300SdmaAddressLimit = 1ull << 48;
inline constexpr uint32_t kMi300HdpFlushSdma0Bit = 10;                 // BIF_BX_PF0_GPU_HDP_FLUSH_REQ/DONE.SDMA0
inline constexpr uint32_t kMi300HdpFlushCp2Bit = 2;
inline constexpr uint32_t kMi300HdpFlushCp9Bit = 9;
inline constexpr uint32_t kMi300SdmaHdpPollInterval = 10;
inline constexpr uint32_t kMi300CpHdpPollInterval = 0x20;

// 7.6: the reference and mask of the HDP flush of SDMA engine e (bit 10 << (e mod 4)), of a compute ring on `pipe` (CP2 << pipe) and
// of the KIQ (CP9).
constexpr uint32_t mi300_sdma_hdp_flush_mask(uint32_t logical_engine) { return 1u << (kMi300HdpFlushSdma0Bit + (logical_engine & 3u)); }
constexpr uint32_t mi300_compute_hdp_flush_mask(uint32_t pipe) { return 1u << (kMi300HdpFlushCp2Bit + (pipe & 3u)); }
inline constexpr uint32_t kMi300KiqHdpFlushMask = 1u << kMi300HdpFlushCp9Bit;

// 7.7: per-queue SDMA reset is offered on bare metal only, with MEC firmware >= 0xB0 (GC 9.4.3 / 9.4.4) or >= 0xF (GC 9.5.0), and
// only when the SMU reports SDMA reset support. The device checks this before calling AmdGfx9Mi300Sdma::reset_engine.
inline constexpr uint32_t kMi300SdmaResetMinMec943 = 0xB0;
inline constexpr uint32_t kMi300SdmaResetMinMec950 = 0xF;
constexpr bool mi300_sdma_reset_supported(Mi300Gc gc, bool virtual_function, uint32_t mec_firmware_version, bool smu_sdma_reset) {
  const uint32_t minimum = gc == Mi300Gc::k950 ? kMi300SdmaResetMinMec950 : kMi300SdmaResetMinMec943;
  return !virtual_function & smu_sdma_reset & (mec_firmware_version >= minimum);
}

// The SMU message of 7.7 (the device sends it through AmdGfx9Smu); false when the SMU refused or did not answer.
class IAmdGfx9Mi300SdmaPlatform {
 public:
  [[nodiscard]] virtual bool smu_message(uint32_t message, uint32_t parameter) = 0;

 protected:
  constexpr IAmdGfx9Mi300SdmaPlatform() = default;
  ~IAmdGfx9Mi300SdmaPlatform() = default;
};

// One engine's gfx queue (7.5).
struct Mi300SdmaQueue {
  uint64_t ring_address = 0;      // 256-byte aligned, below 1 << 48
  uint32_t ring_bytes = 0;        // power of two, 256 .. 1 << 32 / 4 dwords as RB_SIZE allows
  uint64_t rptr_writeback = 0;    // 4-byte aligned
  uint64_t wptr_poll = 0;         // 4-byte aligned
  uint64_t wptr_bytes = 0;        // the current write pointer, bytes
  bool use_doorbell = true;
};

struct Mi300SdmaStart {
  bool virtual_function = false;
  bool direct_load = false;                 // bare metal: the driver loads the microcode (not the PSP)
  bool restore_after_reset = false;         // 7.7 step 4: no microcode
  Mi300Gc gc = Mi300Gc::k943;               // SDMA 4.4.5 (GC 9.5.0) has no CTXEMPTY_INT_ENABLE step
  uint32_t time_slice = 32;                 // phase quanta (1K clocks; 0: none written)
  ArrayView<const uint32_t> microcode;      // direct load: the image dwords
  uint32_t firmware_version = 0;
};

class AmdGfx9Mi300Sdma {
 public:
  AmdGfx9Mi300Sdma(AmdGfx9Mi300Mmio& mmio, IAmdGfx9Mi300SdmaPlatform& platform) : mmio_(mmio), platform_(platform) {}
  AmdGfx9Mi300Sdma(const AmdGfx9Mi300Sdma&) = delete;
  AmdGfx9Mi300Sdma& operator=(const AmdGfx9Mi300Sdma&) = delete;

  // 7.3 on every engine.
  [[nodiscard]] Mi300Status apply_golden();
  // 7.4 for the logical engines in `engine_mask`; `queues[e]` is logical engine e's queue (indexed by logical engine, every engine in
  // the mask needs one). Everything is checked before the first write. The ring tests follow (the caller's).
  [[nodiscard]] Mi300Status start(uint32_t engine_mask, ArrayView<const Mi300SdmaQueue> queues, const Mi300SdmaStart& options);
  // 7.5 stop for the engines in the mask; `gpu_reset` on bare metal leaves the engines un-halted.
  [[nodiscard]] Mi300Status stop(uint32_t engine_mask, bool virtual_function, bool gpu_reset);
  // 7.7: reset one logical engine and restart its queue (bare metal; the caller checked the firmware and SMU support).
  [[nodiscard]] Mi300Status reset_engine(uint32_t logical_engine, const Mi300SdmaQueue& queue, const Mi300SdmaStart& options);

  // 7.6.
  [[nodiscard]] Mi300Status set_trap(bool enable);
  [[nodiscard]] Mi300Status set_clock_gating(bool enable);
  // Every engine idle (SDMA_STATUS_REG.IDLE). False on a miss or an all-ones read too.
  [[nodiscard]] bool idle();

 private:
  [[nodiscard]] Optional<uint8_t> physical(uint32_t logical) const { return mmio_.topology().physical_sdma(logical); }
  [[nodiscard]] Mi300Status check_queue(const Mi300SdmaQueue& q) const;
  [[nodiscard]] Mi300Status start_locked(uint32_t engine_mask, ArrayView<const Mi300SdmaQueue> queues, const Mi300SdmaStart& options);
  void stop_locked(uint32_t engine_mask, bool halt);
  void resume_queue(uint32_t logical, uint32_t d, const Mi300SdmaQueue& q, bool virtual_function);
  void context_switch(uint32_t d, bool enable, uint32_t time_slice);
  uint32_t all_engines() const;

  AmdGfx9Mi300Mmio& mmio_;
  IAmdGfx9Mi300SdmaPlatform& platform_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
