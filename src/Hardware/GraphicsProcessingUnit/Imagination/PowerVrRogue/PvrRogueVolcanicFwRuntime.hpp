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

// Talking to a running PowerVR Volcanic firmware (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md sections 8, 9, 14 and 15):
//
//   wait_for_boot     checklist step 7: SYSINIT bFirmwareStarted becomes non-zero within 5 s; on a timeout the boot stage the firmware wrote to
//                     SCRATCH14 (RGX_FW_BOOT_STAGE_REGISTER) is kept for the report.
//   check_compatibility  the block the firmware fills in OSINIT (bUpdated, DDK version and build, build options, BVNC), against the driver's build and the
//                     hardware (the rules of section 8, "Compatibility checks").
//   send / wait       the kernel CCB: a free slot (a full ring is retried every 50 us for at least 1 s and 10 tries), the 112-byte command copied in, its
//                     return slot zeroed, full barrier, the write offset published, write barrier, MTS_SCHEDULE (+ 0x10000 * OS) = 0, full barrier; a
//                     command has completed when its return slot has CMD_EXECUTED.
//   flush_mmu         MMUCACHE with the Volcanic flags (PT, PD, PC, CTX_ALL, INTERRUPT; the Rogue TLB bits dropped, section 9), the MMU sync word, 1 s.
//   power             POW OFF_REQ / FORCED_IDLE_REQ / APM_LATENCY_CHANGE, and change_spu_mask (section 15, RGXPowUnitsChange): a non-zero subset of the
//                     available SPUs, stored in RUNTIME_CFG, sent as NUM_UNITS_CHANGE (with every RAC on POWER_ISLAND_VERSION >= 3 cores) only when the
//                     firmware is FORCED_IDLE, done at once when it is OFF, refused otherwise.
//   on_interrupt      section 14 steps 1 to 3: the firmware's interrupt acknowledged, the safety events sampled, and the deferred work wanted only if a
//                     firmware thread's interrupt count in OSDATA changed since the last sample or a safety event is pending.
//   drain_fwccb       the deferred work: each firmware CCB command copied out, the read offset advanced, then handed over; commands without the 0x2ABC
//                     magic are dropped.
//   handle_safety     the deferred safety handler (RGXSafetyEventHandler) with the firmware's power state.
//
// Locking: as PvrRogueFwRuntime (kccb_mutex_ for the kernel CCB writer, fwccb_mutex_ for the reader, never together); on_interrupt touches registers,
// the OSDATA counters and atomics only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwInit.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::pvr_rogue {

class IVolcanicFwccbHandler {
 public:
  virtual void on_fwccb(const VolcanicCommand& command) = 0;

 protected:
  ~IVolcanicFwccbHandler() = default;
};

enum class VolcanicCompat : uint8_t {
  Ok,
  NotUpdated,     // the firmware never filled the block (bUpdated still 0)
  LayoutVersion,  // the block's layout version is not RGXFWIF_COMPCHECKS_LAYOUT_VERSION
  DdkVersion,     // (major << 16) | minor differs from the driver's (the open-source pair for an open-source build)
  DdkBuild,       // the build number differs and the driver is built strict
  BuildOptions,   // a strict option set on one side only
  Bvnc,           // the firmware's BVNC is not the hardware's
};
const char* volcanic_compat_name(VolcanicCompat result);

struct VolcanicInterruptSample {
  bool ours = false;            // the line was this device's (firmware interrupt or safety event)
  bool deferred = false;        // run the deferred work: an interrupt count changed or a safety event is pending
  uint32_t safety_events = 0;
};

class PvrRogueVolcanicFwRuntime {
 public:
  // `os` is the driver's OS number (the register banks at + 0x10000 * os); 0 for a native driver.
  PvrRogueVolcanicFwRuntime(driver::IRegisterSpace& registers, driver::ITimeSource& time, PvrRogueVolcanicFwInit& objects, uint32_t os = 0)
      : registers_(registers), time_(time), objects_(objects), os_(os) {}

  void set_poll_hook(PollHook hook) { poll_ = hook; }

  [[nodiscard]] FwStatus wait_for_boot();
  // SCRATCH14 as the last wait_for_boot() read it (FW_BOOT_* of the interface; 0 before any wait).
  uint32_t boot_stage() const { return boot_stage_; }
  uint32_t read_boot_stage() const;
  [[nodiscard]] VolcanicCompat check_compatibility(const VolcanicDriverBuild& build, const Bvnc& hardware) const;
  void stopped() { __atomic_store_n(&running_, false, __ATOMIC_RELEASE); }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }

  [[nodiscard]] FwStatus send(const VolcanicCommand& command, uint32_t* slot);
  [[nodiscard]] FwStatus wait(uint32_t slot, uint64_t timeout_us, uint32_t* word = nullptr);
  [[nodiscard]] FwStatus send_and_wait(const VolcanicCommand& command, uint64_t timeout_us, uint32_t* word = nullptr);

  // Section 9. `flags` are the heap's MMUCACHE flags (PvrRogueFirmwareHeap::take_flush_flags); 0 or a firmware that does not run: nothing sent (Ok).
  [[nodiscard]] FwStatus flush_mmu(uint32_t flags);

  // Section 15. Each POW request waits for its return slot and then for the power-sync word the firmware writes (1 s each).
  [[nodiscard]] FwStatus request_power_off(bool forced);
  [[nodiscard]] FwStatus request_forced_idle(VolcanicForceIdle request);
  [[nodiscard]] FwStatus change_active_pm_latency(uint32_t ms, bool persistent);
  enum class SpuChange : uint8_t { Done, Stored, BadMask, NotIdle, Failed };
  // Done: sent and completed; Stored: the firmware was OFF, the state takes effect at its next start; BadMask: zero or not available; NotIdle: the
  // firmware is neither OFF nor FORCED_IDLE (nothing changed); Failed: the command did not complete (the state is stored).
  [[nodiscard]] SpuChange change_spu_mask(uint32_t mask, uint32_t available_mask = ~0u);

  bool kccb_empty() const;
  uint32_t kccb_commands_executed() const;
  VolcanicPowState pow_state() const;

  // Fast routine. `powered`: the GPU is powered (an unpowered GPU's registers are not read; only a pending safety event could not be seen then).
  VolcanicInterruptSample on_interrupt(bool powered = true);
  uint32_t pending_safety_events() const { return __atomic_load_n(&safety_pending_, __ATOMIC_ACQUIRE); }
  // Deferred safety handling: clears and decodes the pending events (section 14 "Handling"); the reason is also kept as last_reset_reason().
  VolcanicResetReason handle_safety_events();
  VolcanicResetReason last_reset_reason() const { return last_reason_; }

  uint32_t drain_fwccb(IVolcanicFwccbHandler& handler);
  uint32_t dropped() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] bool reserve_slot(uint32_t* write_offset);
  [[nodiscard]] FwStatus send_power(const VolcanicCommand& command);
  uint32_t interrupt_count(uint32_t thread) const;

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  PvrRogueVolcanicFwInit& objects_;
  uint32_t os_;
  PollHook poll_;
  kernel::Mutex kccb_mutex_;
  kernel::Mutex fwccb_mutex_;
  bool running_ = false;
  uint32_t boot_stage_ = 0;
  uint32_t last_counts_[kVolcanicMaxFwThreads] = {};
  uint32_t safety_pending_ = 0;
  uint32_t dropped_ = 0;
  VolcanicResetReason last_reason_ = VolcanicResetReason::None;
};

}  // namespace hardware::pvr_rogue
