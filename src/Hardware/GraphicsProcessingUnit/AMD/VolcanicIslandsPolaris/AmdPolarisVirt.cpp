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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVirt.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint32_t kTrnValid = reg::kMailboxControl_TrnMsgValid.mask(), kTrnAck = reg::kMailboxControl_TrnMsgAck.mask();
constexpr uint32_t kRcvValid = reg::kMailboxControl_RcvMsgValid.mask(), kRcvAck = reg::kMailboxControl_RcvMsgAck.mask();

bool sriov_chip(Chip chip) { return chip == Chip::Tonga || chip == Chip::Fiji; }

// Polls MAILBOX_CONTROL every `poll_us` until (value & mask) == wanted or `timeout_us` has passed.
bool poll_control(AmdPolarisAccess& access, uint32_t mask, uint32_t wanted, uint64_t poll_us, uint64_t timeout_us) {
  driver::ITimeSource& time = access.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if ((access.read(reg::kMailboxControl) & mask) == wanted) return true;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return false;
    time.delay_us(poll_us);
  }
}

}  // namespace

const char* virt_status_name(VirtStatus status) {
  switch (status) {
    case VirtStatus::Done: return "done";
    case VirtStatus::NotVirtual: return "not a virtual function";
    case VirtStatus::NoAck: return "request not acknowledged";
    case VirtStatus::NoAnswer: return "no answer";
    case VirtStatus::NotCleared: return "message not cleared";
    case VirtStatus::WrongState: return "wrong state";
  }
  return "unknown";
}

const char* virt_state_name(VirtState state) {
  switch (state) {
    case VirtState::Idle: return "idle";
    case VirtState::InitAccess: return "init access";
    case VirtState::Running: return "running";
    case VirtState::FiniAccess: return "fini access";
  }
  return "unknown";
}

VirtDetection detect_virtualization(AmdPolarisAccess& access) {
  VirtDetection d;
  if (!sriov_chip(access.info().chip)) return d;
  const uint32_t value = access.read(reg::kBifIovFuncIdentifier);
  d.virtual_function = reg::kBifIovFuncIdentifier_FuncIdentifier.take(value) != 0;
  d.iov_enabled = reg::kBifIovFuncIdentifier_IovEnable.take(value) != 0;
  return d;
}

VirtStatus mailbox_send(AmdPolarisAccess& access, VirtRequest request) {
  // Step 1.
  access.write(reg::kMailboxMsgbufTrnDw0, static_cast<uint32_t>(request));
  access.update(reg::kMailboxControl, kTrnValid, kTrnValid);
  // Step 2.
  const bool acked = poll_control(access, kTrnAck, kTrnAck, kMailboxPollUs, kMailboxTimeoutUs);
  // Step 3, also after a time-out: the message is withdrawn.
  access.update(reg::kMailboxControl, kTrnValid, 0);
  return acked ? VirtStatus::Done : VirtStatus::NoAck;
}

VirtStatus mailbox_receive(AmdPolarisAccess& access, VirtEvent event, uint64_t poll_us, uint64_t timeout_us) {
  driver::ITimeSource& time = access.time();
  const uint64_t start = time.now_us();
  const uint32_t wanted = static_cast<uint32_t>(event);
  // The host does not set RCV_MSG_VALID for "FLR complete".
  const bool check_valid = event != VirtEvent::FlrComplete;
  for (;;) {
    const bool valid = (access.read(reg::kMailboxControl) & kRcvValid) != 0;
    if ((valid || !check_valid) && access.read(reg::kMailboxMsgbufRcvDw0) == wanted) break;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return VirtStatus::NoAnswer;
    time.delay_us(poll_us);
  }
  access.update(reg::kMailboxControl, kRcvAck, kRcvAck);
  if (!poll_control(access, kRcvValid, 0, kMailboxAckPollUs, kMailboxTimeoutUs)) [[unlikely]] return VirtStatus::NotCleared;
  return VirtStatus::Done;
}

AmdPolarisVirt::AmdPolarisVirt(AmdPolarisAccess& access) : access_(access) {
  active_ = detect_virtualization(access).virtual_function;
}

VirtStatus AmdPolarisVirt::transact_locked(VirtRequest request) {
  const VirtStatus sent = mailbox_send(access_, request);
  if (sent != VirtStatus::Done) [[unlikely]] return sent;
  if (!request_needs_ready(request)) return VirtStatus::Done;
  return mailbox_receive(access_, VirtEvent::Ready);
}

VirtStatus AmdPolarisVirt::request_init_access() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  if (state() != VirtState::Idle) [[unlikely]] return VirtStatus::WrongState;
  const VirtStatus status = transact_locked(VirtRequest::InitAccess);
  if (status != VirtStatus::Done) [[unlikely]] return status;
  set_state(VirtState::InitAccess);
  return VirtStatus::Done;
}

VirtStatus AmdPolarisVirt::release_init_access() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  if (state() != VirtState::InitAccess) [[unlikely]] return VirtStatus::WrongState;
  const VirtStatus status = transact_locked(VirtRequest::ReleaseInit);
  if (status != VirtStatus::Done) [[unlikely]] return status;
  set_state(VirtState::Running);
  return VirtStatus::Done;
}

VirtStatus AmdPolarisVirt::request_fini_access() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  if (state() != VirtState::Running) [[unlikely]] return VirtStatus::WrongState;
  const VirtStatus status = transact_locked(VirtRequest::FiniAccess);
  if (status != VirtStatus::Done) [[unlikely]] return status;
  set_state(VirtState::FiniAccess);
  return VirtStatus::Done;
}

VirtStatus AmdPolarisVirt::release_fini_access() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  if (state() != VirtState::FiniAccess) [[unlikely]] return VirtStatus::WrongState;
  const VirtStatus status = transact_locked(VirtRequest::ReleaseFini);
  if (status != VirtStatus::Done) [[unlikely]] return status;
  set_state(VirtState::Idle);
  return VirtStatus::Done;
}

VirtStatus AmdPolarisVirt::request_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  const VirtStatus status = transact_locked(VirtRequest::ResetAccess);
  if (status != VirtStatus::Done) [[unlikely]] return status;
  // The function is reset whatever state it was in; it must be initialised again.
  set_state(VirtState::Idle);
  return mailbox_receive(access_, VirtEvent::FlrComplete);
}

void AmdPolarisVirt::set_interrupts(bool enable) {
  const uint32_t bits = reg::kMailboxIntCntl_ValidIntEn.mask() | reg::kMailboxIntCntl_AckIntEn.mask();
  access_.update(reg::kMailboxIntCntl, bits, enable ? bits : 0);
}

bool AmdPolarisVirt::attach_interrupts(AmdPolarisIhSources& sources) {
  if (!sources.add(reg::kSrcBifPfVfMsgbufValid, &handler_)) [[unlikely]] return false;
  if (!sources.add(reg::kSrcBifVfPfMsgbufAck, &handler_)) [[unlikely]] {
    sources.remove(reg::kSrcBifPfVfMsgbufValid);
    return false;
  }
  return true;
}

void AmdPolarisVirt::detach_interrupts(AmdPolarisIhSources& sources) {
  sources.remove(reg::kSrcBifPfVfMsgbufValid);
  sources.remove(reg::kSrcBifVfPfMsgbufAck);
}

void AmdPolarisVirt::handle(const IhEntry& entry) {
  if (entry.source == reg::kSrcBifVfPfMsgbufAck) {
    __atomic_add_fetch(&acks_, 1, __ATOMIC_RELAXED);
    return;
  }
  if (entry.source != reg::kSrcBifPfVfMsgbufValid) return;
  if (access_.read(reg::kMailboxMsgbufRcvDw0) != static_cast<uint32_t>(VirtEvent::FlrNotification)) return;
  __atomic_add_fetch(&flr_notifications_, 1, __ATOMIC_RELAXED);
  __atomic_store_n(&flr_pending_, true, __ATOMIC_RELEASE);
}

VirtStatus AmdPolarisVirt::host_flr_recovery() {
  kernel::ScopedMutex guard(mutex_);
  if (!active_) [[unlikely]] return VirtStatus::NotVirtual;
  if (!flr_pending()) [[unlikely]] return VirtStatus::WrongState;
  // The notification is acknowledged first, so the host can post the next event.
  const VirtStatus noticed = mailbox_receive(access_, VirtEvent::FlrNotification);
  if (noticed != VirtStatus::Done) [[unlikely]] return noticed;
  __atomic_store_n(&flr_pending_, false, __ATOMIC_RELEASE);
  set_state(VirtState::Idle);
  return mailbox_receive(access_, VirtEvent::FlrComplete);
}

}  // namespace hardware::amd_polaris
