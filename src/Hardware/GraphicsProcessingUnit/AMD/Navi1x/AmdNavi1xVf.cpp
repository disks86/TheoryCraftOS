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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVf.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"

namespace hardware::amd_navi1x {

namespace {
using amd_core::MailboxStatus;
// Section 1.3: Navi 12, the only Navi 1x chip with virtual functions, has GC 10.1.2.
constexpr amd_core::IpVersion kNavi12Gc{10, 1, 2};

VfStatus rlcg_status(amd_core::RlcgStatus status) {
  switch (status) {
    case amd_core::RlcgStatus::kOk: return VfStatus::kOk;
    case amd_core::RlcgStatus::kTimeout: return VfStatus::kTimeout;
    case amd_core::RlcgStatus::kBadRequest: return VfStatus::kBadRequest;
    default: return VfStatus::kFailed;
  }
}

VfStatus kiq_status(KiqStatus status) {
  switch (status) {
    case KiqStatus::kOk: return VfStatus::kOk;
    case KiqStatus::kTimeout: return VfStatus::kTimeout;
    case KiqStatus::kNotReady: return VfStatus::kNoKiq;
    case KiqStatus::kBadRequest: return VfStatus::kBadRequest;
    default: return VfStatus::kFailed;   // busy (no sleeping allowed), no room, no write-back slot
  }
}
}  // namespace

VfStatus vf_status(MailboxStatus status) {
  switch (status) {
    case MailboxStatus::kOk: return VfStatus::kOk;
    case MailboxStatus::kTimeout: return VfStatus::kTimeout;
    case MailboxStatus::kFailed: return VfStatus::kFailed;
    case MailboxStatus::kUnrecoverable: return VfStatus::kUnrecoverable;
    case MailboxStatus::kNotSupported: return VfStatus::kNotSupported;
    case MailboxStatus::kBadRequest: return VfStatus::kBadRequest;
  }
  return VfStatus::kFailed;
}

template <class Request>
VfStatus AmdNavi1xVf::access(Request&& request) {
  if (!virtual_function()) [[unlikely]] return VfStatus::kNotVf;
  kernel::ScopedMutex guard(lock_);
  uint32_t caps = caps_;
  const MailboxStatus status = request(&caps);
  set_caps(caps);
  if (status == MailboxStatus::kUnrecoverable) [[unlikely]] __atomic_store_n(&unusable_, true, __ATOMIC_RELEASE);
  return vf_status(status);
}

VfStatus AmdNavi1xVf::begin_init() { return access([this](uint32_t* caps) { return mailbox_.request_init_access(caps); }); }
VfStatus AmdNavi1xVf::end_init() { return access([this](uint32_t* caps) { return mailbox_.release_init_access(caps); }); }
VfStatus AmdNavi1xVf::begin_fini() { return access([this](uint32_t* caps) { return mailbox_.request_fini_access(caps); }); }
VfStatus AmdNavi1xVf::end_fini() { return access([this](uint32_t* caps) { return mailbox_.release_fini_access(caps); }); }
VfStatus AmdNavi1xVf::begin_reset() { return access([this](uint32_t* caps) { return mailbox_.request_reset_access(caps); }); }

VfStatus AmdNavi1xVf::init_data(amd_core::InitDataLocation* location) {
  if (location == nullptr) [[unlikely]] return VfStatus::kBadRequest;
  return access([this, location](uint32_t*) { return mailbox_.request_init_data(location); });
}

amd_core::RlcInterface AmdNavi1xVf::rlc_interface() const { return amd_core::rlc_interface(kNavi12Gc, rlcg_ != nullptr); }

amd_core::VfRoute AmdNavi1xVf::route(amd_core::RegisterClass register_class, bool write, bool marked_for_rlc) const {
  amd_core::VfAccess a;
  a.register_class = register_class;
  a.write = write;
  a.marked_for_rlc = marked_for_rlc;
  return amd_core::vf_route(caps(), features(), rlc_interface(), a);
}

VfStatus AmdNavi1xVf::write(uint32_t reg, uint32_t value, amd_core::RegisterClass register_class, bool marked_for_rlc, bool can_sleep) {
  const amd_core::VfRoute r = route(register_class, true, marked_for_rlc);
  switch (r.path) {
    case amd_core::VfPath::kDirect:
      mmio_.write(reg, value);
      return VfStatus::kOk;
    case amd_core::VfPath::kRlc: return rlcg_status(rlcg_->write(reg, value, r.command));   // kRlc only with an RLC interface
    case amd_core::VfPath::kKiq: {
      AmdNavi1xKiq* kiq = __atomic_load_n(&kiq_, __ATOMIC_ACQUIRE);
      if (kiq == nullptr) [[unlikely]] return VfStatus::kNoKiq;
      return kiq_status(kiq->write_register(reg, value, can_sleep));
    }
  }
  return VfStatus::kBadRequest;
}

VfStatus AmdNavi1xVf::read(uint32_t reg, uint32_t* value, amd_core::RegisterClass register_class, bool marked_for_rlc, bool can_sleep) {
  if (value == nullptr) [[unlikely]] return VfStatus::kBadRequest;
  const amd_core::VfRoute r = route(register_class, false, marked_for_rlc);
  switch (r.path) {
    case amd_core::VfPath::kDirect:
      *value = mmio_.read(reg);
      return VfStatus::kOk;
    case amd_core::VfPath::kRlc: return rlcg_status(rlcg_->read(reg, value));
    case amd_core::VfPath::kKiq: {
      AmdNavi1xKiq* kiq = __atomic_load_n(&kiq_, __ATOMIC_ACQUIRE);
      if (kiq == nullptr) [[unlikely]] return VfStatus::kNoKiq;
      return kiq_status(kiq->read_register(reg, value, can_sleep));
    }
  }
  return VfStatus::kBadRequest;
}

void AmdNavi1xVf::enable_mailbox_interrupts(bool enable) {
  if (!virtual_function()) return;
  mailbox_.set_interrupts(enable, enable);
}

MailboxWork AmdNavi1xVf::on_interrupt(uint8_t client, uint32_t source) {
  if (!virtual_function() || client != ih_client::kBif || source != ih_source::kMailboxReceived) return MailboxWork::kNone;
  const uint32_t event = mailbox_.received_event();
  if (event == uint32_t(amd_core::MailboxEvent::kFlrNotification)) {
    __atomic_store_n(&flr_pending_, true, __ATOMIC_RELEASE);
    return MailboxWork::kFlr;
  }
  if (event == uint32_t(amd_core::MailboxEvent::kUnrecovErrNotification)) [[unlikely]] {
    __atomic_store_n(&unusable_, true, __ATOMIC_RELEASE);
    return MailboxWork::kUnusable;
  }
  return MailboxWork::kNone;
}

VfStatus AmdNavi1xVf::service_flr() {
  if (!virtual_function()) [[unlikely]] return VfStatus::kNotVf;
  if (!flr_pending()) [[unlikely]] return VfStatus::kBadRequest;
  kernel::ScopedMutex guard(lock_);
  const MailboxStatus status = mailbox_.handle_flr();
  if (status != MailboxStatus::kOk) [[unlikely]] return vf_status(status);
  // The reset ends exclusive access: the function is in runtime mode until it asks again.
  set_caps(caps_ | amd_core::sriov_cap::kRuntime);
  __atomic_store_n(&flr_pending_, false, __ATOMIC_RELEASE);
  return VfStatus::kOk;
}

}  // namespace hardware::amd_navi1x
