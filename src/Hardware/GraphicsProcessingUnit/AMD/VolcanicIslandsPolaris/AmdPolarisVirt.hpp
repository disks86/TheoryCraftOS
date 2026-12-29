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
// The SR-IOV guest of docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.5 (Tonga and Fiji virtual functions): detection through
// BIF_IOV_FUNC_IDENTIFIER, the mailbox to the host (send a request, receive an event), and the guest's state machine: exclusive access
// for initialisation and teardown, a reset the guest asks for, and a reset the host announces through IH source 135.
//
// Threads: the mailbox operations of one guest are serialized by its mutex and may sleep (5 ms polls, 12 s limits): never call them
// from an interrupt routine. handle() (the IH sources 135 and 138) only reads the receive buffer and sets a flag.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_polaris {

struct VirtDetection {
  bool virtual_function = false;   // FUNC_IDENTIFIER: this function is a VF
  bool iov_enabled = false;        // IOV_ENABLE: SR-IOV is on for the device
};
// Tonga and Fiji only; every other chip reports neither (the register reads 0 there, and the driver never asks).
VirtDetection detect_virtualization(AmdPolarisAccess& access);

// Requests (guest to host) and events (host to guest).
enum class VirtRequest : uint32_t { InitAccess = 1, ReleaseInit = 2, FiniAccess = 3, ReleaseFini = 4, ResetAccess = 5, LogVfError = 200 };
enum class VirtEvent : uint32_t { ClearBuffer = 0, Ready = 1, FlrNotification = 2, FlrComplete = 3, TextMessage = 255 };

inline constexpr uint64_t kMailboxPollUs = 5000, kMailboxAckPollUs = 1000, kMailboxTimeoutUs = 12'000'000;

enum class VirtStatus : uint8_t {
  Done,
  NotVirtual,    // the chip is no Tonga / Fiji virtual function
  NoAck,         // the host did not acknowledge the request within 12 s
  NoAnswer,      // the event did not come within 12 s
  NotCleared,    // the host did not clear RCV_MSG_VALID after the acknowledgement within 12 s
  WrongState,    // the request does not fit the guest's state (a release without the access, an init while running)
};
const char* virt_status_name(VirtStatus status);

// Mailbox steps of 13.5, usable alone. mailbox_send runs steps 1 to 3 (the "ready" wait of step 4 is a mailbox_receive).
[[nodiscard]] VirtStatus mailbox_send(AmdPolarisAccess& access, VirtRequest request);
// "Receiving event E": polled every `poll_us` until `timeout_us`, then acknowledged.
[[nodiscard]] VirtStatus mailbox_receive(AmdPolarisAccess& access, VirtEvent event, uint64_t poll_us = kMailboxPollUs,
                                         uint64_t timeout_us = kMailboxTimeoutUs);
inline bool request_needs_ready(VirtRequest r) {
  return r == VirtRequest::InitAccess || r == VirtRequest::FiniAccess || r == VirtRequest::ResetAccess;
}

enum class VirtState : uint8_t {
  Idle,          // no exclusive access (before load, after a fini, after a reset)
  InitAccess,    // initialising with exclusive access (step 1)
  Running,       // initialised, access released
  FiniAccess,    // tearing down with exclusive access (step 2)
};
const char* virt_state_name(VirtState state);

class AmdPolarisVirt {
 public:
  explicit AmdPolarisVirt(AmdPolarisAccess& access);
  AmdPolarisVirt(const AmdPolarisVirt&) = delete;
  AmdPolarisVirt& operator=(const AmdPolarisVirt&) = delete;

  bool active() const { return active_; }   // a Tonga or Fiji virtual function
  VirtState state() const { return static_cast<VirtState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }

  // Step 1: Idle -> InitAccess (request 1, "ready"); InitAccess -> Running (request 2).
  [[nodiscard]] VirtStatus request_init_access();
  [[nodiscard]] VirtStatus release_init_access();
  // Step 2: Running -> FiniAccess (request 3, "ready"); FiniAccess -> Idle (request 4).
  [[nodiscard]] VirtStatus request_fini_access();
  [[nodiscard]] VirtStatus release_fini_access();
  // Step 3: request 5, "ready", then "FLR complete"; Idle afterwards (the caller initialises again from request_init_access()).
  [[nodiscard]] VirtStatus request_reset();

  // Step 4: MAILBOX_INT_CNTL VALID_INT_EN and ACK_INT_EN.
  void set_interrupts(bool enable);
  [[nodiscard]] bool attach_interrupts(AmdPolarisIhSources& sources);
  void detach_interrupts(AmdPolarisIhSources& sources);
  // Source 135: an FLR notification (receive buffer event 2) marks a host reset pending; source 138 is counted only.
  void handle(const IhEntry& entry);
  bool flr_pending() const { return __atomic_load_n(&flr_pending_, __ATOMIC_ACQUIRE); }
  uint64_t flr_notifications() const { return __atomic_load_n(&flr_notifications_, __ATOMIC_RELAXED); }
  uint64_t ack_interrupts() const { return __atomic_load_n(&acks_, __ATOMIC_RELAXED); }
  // The recovery work of a host reset (step 4): the notification acknowledged, then "FLR complete" awaited; Idle afterwards. WrongState
  // when no notification is pending.
  [[nodiscard]] VirtStatus host_flr_recovery();

 private:
  static void on_interrupt(void* context, const IhEntry& entry) { static_cast<AmdPolarisVirt*>(context)->handle(entry); }
  [[nodiscard]] VirtStatus transact_locked(VirtRequest request);
  void set_state(VirtState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }

  AmdPolarisAccess& access_;
  bool active_ = false;
  uint8_t state_ = static_cast<uint8_t>(VirtState::Idle);   // a VirtState (the atomics take integers)
  bool flr_pending_ = false;
  uint64_t flr_notifications_ = 0, acks_ = 0;
  IhHandler handler_{&AmdPolarisVirt::on_interrupt, this};
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_polaris
