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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPxp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kHeaderBytes = intel_uc::kPxpHeaderBytes;
constexpr uint32_t kInvalidateReplyPayload = 4;   // 13.3: "reply 1" dword

XeLpPxpStatus from_session_wait(MemStatus st) {
  if (st == MemStatus::Dead) [[unlikely]] return XeLpPxpStatus::Dead;
  return st == MemStatus::Ok ? XeLpPxpStatus::Ok : XeLpPxpStatus::SessionTimeout;
}

}  // namespace

const char* xelp_pxp_status_name(XeLpPxpStatus status) {
  switch (status) {
    case XeLpPxpStatus::Ok: return "ok";
    case XeLpPxpStatus::NotSupported: return "no PXP on this part";
    case XeLpPxpStatus::NotReady: return "PXP not ready";
    case XeLpPxpStatus::Suspended: return "suspended";
    case XeLpPxpStatus::Disabled: return "platform key configuration problem";
    case XeLpPxpStatus::Broken: return "termination failed";
    case XeLpPxpStatus::TransportError: return "MEI exchange failed";
    case XeLpPxpStatus::BadReply: return "bad reply";
    case XeLpPxpStatus::WrongApi: return "API version not supported";
    case XeLpPxpStatus::NotPermitted: return "operation not permitted";
    case XeLpPxpStatus::FirmwareError: return "firmware error";
    case XeLpPxpStatus::SessionTimeout: return "session state timeout";
    case XeLpPxpStatus::EngineTimeout: return "termination batch timed out";
    case XeLpPxpStatus::EngineError: return "termination batch failed";
    case XeLpPxpStatus::Dead: return "device not answering";
  }
  return "?";
}

uint64_t XeLpPxpSession::batch_timeout_us() { return IntelXeLpGtHardware::default_context_timeout_us(intel_mem::EngineClass::Video); }

XeLpPxpSession::XeLpPxpSession(const XeLpFeatures& features, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                               intel_uc::IUcPxpMeiClient& client, IXeLpPxpEngine& engine)
    : hardware_(bar0, time), time_(time), client_(client), engine_(engine), supported_(features.pxp && !features.discrete) {}

XeLpPxpState XeLpPxpSession::state() {
  kernel::ScopedMutex guard(mutex_);
  return state_;
}

void XeLpPxpSession::lose_key() {
  if (__atomic_exchange_n(&active_, 0u, __ATOMIC_ACQ_REL) != 0) (void)__atomic_fetch_add(&key_instance_, 1u, __ATOMIC_ACQ_REL);
}

XeLpPxpStatus XeLpPxpSession::init() {
  if (!supported_) [[unlikely]] return XeLpPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  if (state_ == XeLpPxpState::Disabled) [[unlikely]] return XeLpPxpStatus::Disabled;
  hardware_.enable_interrupts();
  if (state_ == XeLpPxpState::Off || state_ == XeLpPxpState::Broken) state_ = XeLpPxpState::Ready;
  return XeLpPxpStatus::Ok;
}

void XeLpPxpSession::fini() {
  if (!supported_) return;
  kernel::ScopedMutex guard(mutex_);
  hardware_.disable_interrupts();
  lose_key();
  if (state_ != XeLpPxpState::Disabled) state_ = XeLpPxpState::Off;
}

XeLpPxpStatus XeLpPxpSession::check_usable_locked() const {
  switch (state_) {
    case XeLpPxpState::Off: return XeLpPxpStatus::NotReady;
    case XeLpPxpState::Suspended: return XeLpPxpStatus::Suspended;
    case XeLpPxpState::Broken: return XeLpPxpStatus::Broken;
    case XeLpPxpState::Disabled: return XeLpPxpStatus::Disabled;
    default: return XeLpPxpStatus::Ok;
  }
}

// One request in request_ (its first `request_bytes`), its reply in reply_: the header checked (13.3: API, command id, status, payload
// length), the status mapped, at least `min_payload` bytes of payload.
XeLpPxpStatus XeLpPxpSession::exchange_locked(uint32_t request_bytes, uint32_t command, uint32_t min_payload) {
  if (!client_.bound()) [[unlikely]] return XeLpPxpStatus::NotReady;
  uint32_t received = 0;
  const ByteView reply(reply_);
  reply.fill(0);
  if (!client_.exchange(ConstByteView(ByteView(request_).first(request_bytes)), reply, &received)) [[unlikely]] {
    return XeLpPxpStatus::TransportError;
  }
  if (received > reply.size()) [[unlikely]] return XeLpPxpStatus::BadReply;
  intel_uc::UcPxpReplyHeader header;
  if (!intel_uc::uc_pxp_read_header(ConstByteView(reply.first(received)), &header)) [[unlikely]] return XeLpPxpStatus::BadReply;
  if (header.api != intel_uc::kPxpApi42 || header.command != command) [[unlikely]] return XeLpPxpStatus::BadReply;
  switch (intel_uc::uc_pxp_classify_status(header.status)) {
    case intel_uc::UcPxpFirmwareStatus::Success: break;
    case intel_uc::UcPxpFirmwareStatus::NotReady: return XeLpPxpStatus::NotReady;
    case intel_uc::UcPxpFirmwareStatus::WrongApi: return XeLpPxpStatus::WrongApi;
    case intel_uc::UcPxpFirmwareStatus::NotPermitted: return XeLpPxpStatus::NotPermitted;
    case intel_uc::UcPxpFirmwareStatus::PlatformConfig:
      // 13.3: KF1 not verified or bad. PXP cannot work on this system.
      state_ = XeLpPxpState::Disabled;
      lose_key();
      return XeLpPxpStatus::Disabled;
    case intel_uc::UcPxpFirmwareStatus::Failure: return XeLpPxpStatus::FirmwareError;
  }
  if (header.length < min_payload) [[unlikely]] return XeLpPxpStatus::BadReply;
  return XeLpPxpStatus::Ok;
}

XeLpPxpStatus XeLpPxpSession::await_reset_complete_locked() {
  const bool done = driver::IRegisterSpace::poll(time_, pxp::kSessionTimeoutUs, pxp::kPollUs,
                                                 [&] { return __atomic_load_n(&reset_complete_, __ATOMIC_ACQUIRE) != 0; });
  if (!done) return XeLpPxpStatus::NotReady;   // the event may still come: start_session() waits again
  state_ = XeLpPxpState::Ready;
  return XeLpPxpStatus::Ok;
}

// 13.3's termination of the arbitration session. Broken until every step worked; Terminating until the reset-complete event.
XeLpPxpStatus XeLpPxpSession::terminate_locked() {
  lose_key();
  __atomic_store_n(&pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&reset_complete_, 0u, __ATOMIC_RELEASE);
  state_ = XeLpPxpState::Broken;
  // The batch on a video decode context of the kernel's own.
  uint32_t batch[pxp::kTerminationDwords];
  intel_mem::IntelMemCommandWriter writer{ArrayView<uint32_t>(batch, pxp::kTerminationDwords)};
  if (emit_pxp_termination(writer, pxp::kArbSession) != MemStatus::Ok) [[unlikely]] return XeLpPxpStatus::EngineError;
  const MemStatus ran = engine_.run_video_batch(ArrayView<const uint32_t>(batch, pxp::kTerminationDwords), batch_timeout_us());
  if (ran == MemStatus::Timeout) [[unlikely]] return XeLpPxpStatus::EngineTimeout;
  if (ran != MemStatus::Ok) [[unlikely]] return XeLpPxpStatus::EngineError;
  // The session's KCR_SIP bit clear within 250 ms, then every session terminated.
  const XeLpPxpStatus cleared = from_session_wait(hardware_.wait_session(pxp::kArbSession, false));
  if (cleared != XeLpPxpStatus::Ok) [[unlikely]] return cleared;
  hardware_.terminate_all();
  // "Invalidate stream key" for the session.
  ByteWriter request{ByteView(request_)};
  if (!intel_uc::uc_pxp_write_invalidate(request, intel_uc::kPxpApi42, pxp::kArbSession)) [[unlikely]] return XeLpPxpStatus::EngineError;
  const XeLpPxpStatus sent =
      exchange_locked(static_cast<uint32_t>(request.position()), intel_uc::kPxpCmdInvalidateStreamKey, kInvalidateReplyPayload);
  if (sent != XeLpPxpStatus::Ok) [[unlikely]] {
    if (state_ == XeLpPxpState::Disabled) return sent;
    state_ = XeLpPxpState::Broken;
    return sent;
  }
  state_ = __atomic_load_n(&reset_complete_, __ATOMIC_ACQUIRE) != 0 ? XeLpPxpState::Ready : XeLpPxpState::Terminating;
  return XeLpPxpStatus::Ok;
}

XeLpPxpStatus XeLpPxpSession::start_session() {
  if (!supported_) [[unlikely]] return XeLpPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  const XeLpPxpStatus usable = check_usable_locked();
  if (usable != XeLpPxpStatus::Ok) [[unlikely]] return usable;
  if (__atomic_load_n(&pending_, __ATOMIC_ACQUIRE) != 0) {
    const XeLpPxpStatus ended = terminate_locked();
    if (ended != XeLpPxpStatus::Ok) [[unlikely]] return ended;
  }
  if (state_ == XeLpPxpState::Active) return XeLpPxpStatus::Ok;
  if (state_ == XeLpPxpState::Terminating) {
    const XeLpPxpStatus complete = await_reset_complete_locked();
    if (complete != XeLpPxpStatus::Ok) return complete;
  }
  // KCR_INIT bit 14, then the firmware creates the arbitration session.
  hardware_.allow_protected_writes();
  ByteWriter request{ByteView(request_)};
  if (!intel_uc::uc_pxp_write_init42(request, pxp::kArbSession)) [[unlikely]] return XeLpPxpStatus::EngineError;
  if (request.position() != kHeaderBytes + intel_uc::kPxpInit42InputBytes) [[unlikely]] return XeLpPxpStatus::EngineError;
  const XeLpPxpStatus sent = exchange_locked(static_cast<uint32_t>(request.position()), intel_uc::kPxpCmdInitSession42, 0);
  if (sent != XeLpPxpStatus::Ok) [[unlikely]] return sent;
  const XeLpPxpStatus in_play = from_session_wait(hardware_.wait_session(pxp::kArbSession, true));
  if (in_play != XeLpPxpStatus::Ok) [[unlikely]] return in_play;
  state_ = XeLpPxpState::Active;
  __atomic_store_n(&active_, 1u, __ATOMIC_RELEASE);
  return XeLpPxpStatus::Ok;
}

XeLpPxpStatus XeLpPxpSession::terminate() {
  if (!supported_) [[unlikely]] return XeLpPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  const XeLpPxpStatus usable = check_usable_locked();
  if (usable != XeLpPxpStatus::Ok) [[unlikely]] return usable;
  return terminate_locked();
}

bool XeLpPxpSession::handle_interrupt(uint32_t vector) {
  if (!supported_) return false;
  const XeLpPxpEvents events = decode_pxp_events(vector);
  if (events.reset_complete) __atomic_store_n(&reset_complete_, 1u, __ATOMIC_RELEASE);
  if (!events.terminated) return false;
  // 13.3: PXP inactive at once, before the termination runs.
  lose_key();
  __atomic_store_n(&pending_, 1u, __ATOMIC_RELEASE);
  return true;
}

XeLpPxpStatus XeLpPxpSession::process_events() {
  if (!supported_) [[unlikely]] return XeLpPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  if (__atomic_load_n(&pending_, __ATOMIC_ACQUIRE) == 0) {
    if (state_ == XeLpPxpState::Terminating && __atomic_load_n(&reset_complete_, __ATOMIC_ACQUIRE) != 0) state_ = XeLpPxpState::Ready;
    return XeLpPxpStatus::Ok;
  }
  const XeLpPxpStatus usable = check_usable_locked();
  if (usable != XeLpPxpStatus::Ok) [[unlikely]] return usable;
  return terminate_locked();
}

void XeLpPxpSession::suspend() {
  if (!supported_) return;
  kernel::ScopedMutex guard(mutex_);
  if (state_ == XeLpPxpState::Disabled || state_ == XeLpPxpState::Suspended) return;
  terminate_on_resume_ = state_ == XeLpPxpState::Active || state_ == XeLpPxpState::Broken ||
                         __atomic_load_n(&pending_, __ATOMIC_ACQUIRE) != 0;
  lose_key();
  hardware_.disable_interrupts();
  state_ = XeLpPxpState::Suspended;
}

XeLpPxpStatus XeLpPxpSession::resume() {
  if (!supported_) [[unlikely]] return XeLpPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  if (state_ == XeLpPxpState::Disabled) [[unlikely]] return XeLpPxpStatus::Disabled;
  if (state_ != XeLpPxpState::Suspended) [[unlikely]] return XeLpPxpStatus::NotReady;
  hardware_.enable_interrupts();
  state_ = XeLpPxpState::Ready;
  if (!terminate_on_resume_) return XeLpPxpStatus::Ok;
  terminate_on_resume_ = false;
  return terminate_locked();
}

}  // namespace hardware::intel_xelp
