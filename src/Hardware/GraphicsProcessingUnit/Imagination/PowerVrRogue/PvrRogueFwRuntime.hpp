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

// Talking to a running PowerVR Rogue firmware (docs/Hardware/Imagination/PowerVrRogue.md sections 6, 8, 9 and 14):
//
//   wait_for_boot   section 7 probe step 10: sysinit.firmware_started becomes non-zero within 5 s.
//   send / wait     the kernel CCB (section 6, "Locking and ordering"): reserve a slot (a full ring is retried every 50 us for at least 1 s and 10
//                   tries, then Busy), copy the command in, zero its return slot, full barrier, publish the write offset, write barrier, MTS_SCHEDULE = 0,
//                   full barrier; a command has completed when its return slot has bit 0 (CMD_EXECUTED).
//   drain_fwccb     the firmware CCB: copy the command at read_offset out, advance and store read_offset, then act on the copy; commands without the
//                   0x2ABC magic are dropped.
//   flush_mmu       the MMUCACHE command after a page-table change, waited for 1 s (section 9); nothing is sent before the firmware runs.
//   on_interrupt    the fast routine of section 14: claims the line only when the firmware interrupt or a safety event is pending, acknowledges it and
//                   notes it for the thread half; drain_fwccb and the caller's completion checks are that thread half.
//
// Waits call the poll hook between their delays, so that a caller without an interrupt line or a thread (section 3.11 of the driver contract) runs its
// fast routine and its deferred work from there.
//
// Locking: the kernel CCB writer holds kccb_mutex_ while it reserves and writes a slot (never while it waits for a return slot); the firmware CCB reader
// holds fwccb_mutex_. on_interrupt touches registers and atomics only. The two mutexes are never held together.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwInit.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::pvr_rogue {

enum class FwStatus : uint8_t {
  Ok,
  NotRunning,     // the firmware has not booted (or was stopped): nothing is sent
  Busy,           // the kernel CCB stayed full for 1 s
  TimedOut,       // a return slot (or the boot flag) did not change in time
  BadSlot,        // a slot number outside the ring
  NotCreated,     // the firmware objects do not exist
};
const char* fw_status_name(FwStatus status);

// What the thread half does with a firmware CCB command (a copy; the slot is already free again).
class IFwccbHandler {
 public:
  virtual void on_fwccb(const FwCommand& command) = 0;

 protected:
  ~IFwccbHandler() = default;
};

struct PollHook {
  void (*routine)(void* context) = nullptr;
  void* context = nullptr;
  void operator()() const {
    if (routine) routine(context);
  }
};

class PvrRogueFwRuntime {
 public:
  PvrRogueFwRuntime(driver::IRegisterSpace& registers, driver::ITimeSource& time, PvrRogueFwInit& objects, FirmwareProcessor processor,
                    bool safety_events)
      : registers_(registers), time_(time), objects_(objects), processor_(processor), safety_events_(safety_events) {}

  void set_poll_hook(PollHook hook) { poll_ = hook; }

  // Section 7, probe step 10: waits up to 5 s for sysinit.firmware_started. On success the runtime counts the firmware as running.
  [[nodiscard]] FwStatus wait_for_boot();
  // The firmware was stopped (power-off, reset): nothing more is sent until the next boot.
  void stopped() { __atomic_store_n(&running_, false, __ATOMIC_RELEASE); }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }

  // Writes the command into the next free KCCB slot and kicks the firmware; `slot` receives the slot to wait on.
  [[nodiscard]] FwStatus send(const FwCommand& command, uint32_t* slot);
  // Waits until the slot's return word has CMD_EXECUTED; `word` (optional) receives the return word (CLEANUP_BUSY, POLL_FAILURE).
  [[nodiscard]] FwStatus wait(uint32_t slot, uint64_t timeout_us, uint32_t* word = nullptr);
  [[nodiscard]] FwStatus send_and_wait(const FwCommand& command, uint64_t timeout_us, uint32_t* word = nullptr);

  // Section 9: MMUCACHE with `flags` (0: nothing to flush), the MMU sync word's address and value 0, waited for 1 s. Before the firmware runs the flags are
  // dropped (Ok): its MMU caches hold nothing yet. A failure is the caller's to act on (hard reset, then flush again).
  [[nodiscard]] FwStatus flush_mmu(uint32_t flags);

  // The kernel CCB is empty: the firmware has read every command (its read offset equals the write offset).
  bool kccb_empty() const;
  // OS data kccb_cmds_executed (the watchdog compares it).
  uint32_t kccb_commands_executed() const;
  // System data pow_state.
  PowState pow_state() const;

  // Fast routine (section 14). True if a source of this device was pending; the firmware interrupt is then acknowledged and counted, safety events are
  // handled. Registers and atomics only.
  bool on_interrupt();
  // Firmware interrupts seen since the last call (for the thread half).
  uint32_t take_firmware_interrupts() { return __atomic_exchange_n(&firmware_irqs_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t safety_events_seen() const { return __atomic_load_n(&safety_seen_, __ATOMIC_RELAXED); }
  uint32_t fault_fw_status_seen() const { return __atomic_load_n(&fault_fw_seen_, __ATOMIC_RELAXED); }
  // Clears a pending firmware interrupt and safety events once (section 7 probe step 11: before the line is requested).
  void clear_pending_interrupts();

  // Thread half: every command the firmware wrote, in order; returns the number handed to `handler`. Commands without the magic are counted in dropped().
  uint32_t drain_fwccb(IFwccbHandler& handler);
  uint32_t dropped() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] bool reserve_slot(uint32_t* write_offset);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  PvrRogueFwInit& objects_;
  FirmwareProcessor processor_;
  bool safety_events_;
  PollHook poll_;
  kernel::Mutex kccb_mutex_;
  kernel::Mutex fwccb_mutex_;
  bool running_ = false;
  uint32_t firmware_irqs_ = 0;
  uint32_t safety_seen_ = 0;
  uint32_t fault_fw_seen_ = 0;
  uint32_t dropped_ = 0;
};

}  // namespace hardware::pvr_rogue
