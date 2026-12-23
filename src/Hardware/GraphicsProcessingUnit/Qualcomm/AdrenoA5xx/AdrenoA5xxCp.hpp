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

// The A5xx command processor from the CPU's side (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 steps 26 to 38, "Wait for idle", "Preemption start",
// 8 "GPMU firmware" and "Zap shader", 10 "Rings"):
//
//   AdrenoA5xxCp::write()       a stream appended to a ring; flush() adds CP_WHERE_AM_I (when the ring has a shadow and it is allowed), makes the
//                               ring reach memory and writes CP_RB_WPTR if the ring is the current one and no preemption is in flight
//   AdrenoA5xxCp::wait_idle()   the "wait for idle" of section 7: the read pointer reaches the write pointer, then RBBM_STATUS without busy bits
//                               (bit 0 excepted) and no MISC_HANG_DETECT, each for up to 1 s
//   AdrenoA5xxCp::start()       steps 26 to 38: microcode bases, ring 0, the shadow, the preemption registers, the interrupt mask, the CP release,
//                               CP_ME_INIT, the GPMU power init, the A530 STAT_EVENT, the secure-mode exit and the preemption start
//
// The register sequences of steps 1 to 25 are static_init() (AdrenoA5xxHwInit) and run before start(). The CP is not synchronized: the device
// holds its lock around every call.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGpmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kInterruptMask = 0x1190037E;       // step 32 (section 14's enabled bits)
inline constexpr uint32_t kMiscHangDetect = 1u << 23;        // RBBM_INT_0_STATUS
inline constexpr uint32_t kRbbmStatusHiBusy = 1u << 0;       // ignored by the idle test
inline constexpr uint8_t kStatEventA530 = 0x10;              // step 36

enum class CpStatus : uint8_t {
  Ok,
  Stream,        // the packets could not be built (out of memory) or did not fit the ring within 1 s
  RingNotIdle,   // the read pointer did not reach the write pointer within 1 s
  Busy,          // RBBM_STATUS or MISC_HANG_DETECT did not clear within 1 s
  GpmuLoad,      // the GPMU microcode load did not go idle (step 35)
  ZapFailed,     // the zap shader could not be loaded or resumed (step 37)
  ZapRetry,      // the peripheral-authentication service is not up yet
  NotCurrent,    // wait_idle() on a ring that is not the current one
};
const char* cp_status_name(CpStatus status);

// The zap-shader step of the init (8, 7 step 37): loads or resumes the zap shader at its place in the sequence, after CP_ME_INIT and the GPMU init.
class IAdrenoA5xxZapStep {
 public:
  virtual adreno_cs::ZapResult zap_step() = 0;

 protected:
  ~IAdrenoA5xxZapStep() = default;
};

struct CpStart {
  uint64_t pm4_address = 0, pfp_address = 0;      // the microcode buffers (AdrenoA5xxFirmware)
  GpmuLoad gpmu;                                  // A530/A540: the GPMU load IB (0 / 0 without one)
  AgcParams agc;                                  // A530/A540: the AGC message
  adreno_cs::ZapResult zap = adreno_cs::ZapResult::NoNode;   // what the zap-shader step reported (step 37), when there is no zap_step
  IAdrenoA5xxZapStep* zap_step = nullptr;         // asked at step 37 when set
  uint32_t last_fence[kMaxRings] = {};            // the last submitted seqno per ring (the fence clamp of section 10)
};

class AdrenoA5xxCp final : public IGpmuRing {
 public:
  AdrenoA5xxCp(driver::IRegisterSpace& gpu, allocators::IAllocator& allocator, driver::ITimeSource& time, const ChipInfo& chip, AdrenoA5xxRings& rings)
      : gpu_(gpu), allocator_(allocator), time_(time), chip_(chip), rings_(rings), mmio_rptr_(gpu, reg::kCpRbRptr) {}

  // Steps 26 to 38. On failure the CP is left as it is: the caller powers the GPU off (A5xx has no documented CP halt value).
  [[nodiscard]] CpStatus start(const CpStart& params, GpmuResult* gpmu = nullptr);

  // Appends `stream` to ring `ring` (waiting up to 1 s for space).
  [[nodiscard]] CpStatus write(uint32_t ring, ArrayView<const uint32_t> stream);
  // CP_WHERE_AM_I (when the ring has a shadow and `where_am_i` is allowed: never right after a CP_CONTEXT_SWITCH_YIELD), commit, and CP_RB_WPTR
  // when the ring is the current one and no switch is in flight. Returns the new write pointer.
  [[nodiscard]] CpStatus flush(uint32_t ring, bool where_am_i = true, uint32_t* wptr = nullptr);
  // The wait for idle of section 7 on the current ring: the read pointer is the shadow when the last flush wrote CP_WHERE_AM_I, else CP_RB_RPTR.
  [[nodiscard]] CpStatus wait_idle(uint32_t ring);
  // write() + flush() + wait_idle().
  [[nodiscard]] CpStatus run(uint32_t ring, ArrayView<const uint32_t> stream, bool where_am_i = true);

  // The ring's read pointer: the shadow with CP_WHERE_AM_I, else CP_RB_RPTR (only meaningful for the current ring).
  uint32_t read_rptr(uint32_t ring);
  adreno_cs::IRptrReader& rptr_reader(uint32_t ring);
  uint32_t current_ring() const { return current_; }
  void set_current_ring(uint32_t ring) { current_ = ring; }
  // Preemption in flight (F5): CP_RB_WPTR writes are left to the switch.
  void set_switch_in_flight(bool in_flight) { switching_ = in_flight; }
  // Writes CP_RB_WPTR with the current ring's committed write pointer (after a switch completes or aborts).
  void kick_current();

  // IGpmuRing: the GPMU load stream on ring 0, flushed and waited for.
  [[nodiscard]] bool run_gpmu_load(uint64_t ib_address, uint32_t ib_dwords) override;

 private:
  void write_wptr(uint32_t wptr);

  driver::IRegisterSpace& gpu_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  const ChipInfo& chip_;
  AdrenoA5xxRings& rings_;
  adreno_cs::MmioRptrReader mmio_rptr_;
  uint32_t current_ = 0;
  bool switching_ = false;
  bool shadow_valid_[kMaxRings] = {};   // the ring's last flush ended with CP_WHERE_AM_I
};

}  // namespace hardware::adreno_a5xx
