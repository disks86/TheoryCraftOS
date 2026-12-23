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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPxp.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t kSipArb = 1u << kPxpArbSession;

// Command headers (GuCHuC.GscServices.md 1.5; MemoryAndSubmission.Commands.md): MI commands are opcode << 23 (client 0), media commands
// 3 << 29 | pipe << 27 | opcode << 24 | sub-opcode << 16.
constexpr uint32_t mi(uint32_t opcode) { return opcode << 23; }
constexpr uint32_t media(uint32_t pipe, uint32_t opcode, uint32_t sub_opcode) { return 3u << 29 | pipe << 27 | opcode << 24 | sub_opcode << 16; }
constexpr uint32_t kMiNoop = mi(0x00), kMiBatchBufferEnd = mi(0x0A), kMiSetAppid = mi(0x0E), kMiFlushDw = mi(0x26);
constexpr uint32_t kFlushProtectedMem = 1u << 22, kFlushStoreIndex = 1u << 21, kFlushStoreDword = 1u << 14;
constexpr uint32_t kFlushUseGgtt = 1u << 2;   // in the address dword (bits 5:0 of the header are the length)
constexpr uint32_t kFlushOneImmediate = 4 - 2;
constexpr uint32_t kMfxWait = media(1, 0, 0), kMfxWaitPxpSync = 1u << 9, kMfxWaitMfxSync = 1u << 8;
constexpr uint32_t kCryptoKeyExchange = media(2, 6, 9);

void write_pxp_header(ByteWriter& out, uint32_t api, uint32_t command, uint32_t stream, uint32_t length) {
  out.le32(api);
  out.le32(command);
  out.le32(stream);
  out.le32(length);
}

}  // namespace

const char* uc_pxp_status_name(UcPxpStatus status) {
  switch (status) {
    case UcPxpStatus::Ok: return "ok";
    case UcPxpStatus::NotSupported: return "PXP not supported";
    case UcPxpStatus::NotReady: return "PXP not ready";
    case UcPxpStatus::BadConfig: return "bad configuration";
    case UcPxpStatus::EngineTimeout: return "engine timed out";
    case UcPxpStatus::EngineError: return "engine error";
    case UcPxpStatus::BadReply: return "bad reply";
    case UcPxpStatus::Pending: return "still pending";
    case UcPxpStatus::FirmwareError: return "firmware error";
    case UcPxpStatus::PlatformConfig: return "platform key configuration problem";
    case UcPxpStatus::SessionTimeout: return "session state timeout";
    case UcPxpStatus::TerminationTimeout: return "termination timeout";
    case UcPxpStatus::Suspended: return "suspended";
    case UcPxpStatus::Broken: return "termination failed";
    case UcPxpStatus::RandomFailed: return "no random session handle";
  }
  return "?";
}

UcPxpFirmwareStatus uc_pxp_classify_status(uint32_t status) {
  switch (status) {
    case kPxpStatusSuccess: return UcPxpFirmwareStatus::Success;
    case kPxpStatusWrongApi: return UcPxpFirmwareStatus::WrongApi;
    case kPxpStatusNotReady: return UcPxpFirmwareStatus::NotReady;
    case kPxpStatusPlatformConfigA:
    case kPxpStatusPlatformConfigB:
    case kPxpStatusPlatformConfigC: return UcPxpFirmwareStatus::PlatformConfig;
    case kPxpStatusNotPermitted: return UcPxpFirmwareStatus::NotPermitted;
    default: return UcPxpFirmwareStatus::Failure;
  }
}

bool uc_pxp_write_init43(ByteWriter& out, uint32_t session) {
  write_pxp_header(out, kPxpApi43, kPxpCmdInitSession43, uc_pxp_stream_id(session), kPxpInit43InputBytes);
  out.le32(kPxpProtectionModeArb);
  out.le32(0);   // sub-session id: only the ARB session is used (6, open questions)
  out.le32(0);   // init flags
  out.zeros(12 * 4);
  return out.ok();
}

bool uc_pxp_write_init42(ByteWriter& out, uint32_t session) {
  write_pxp_header(out, kPxpApi42, kPxpCmdInitSession42, 0, kPxpInit42InputBytes);
  out.le32(kPxpProtectionModeArb);
  out.le32(session);
  return out.ok();
}

bool uc_pxp_write_invalidate(ByteWriter& out, uint32_t api, uint32_t session) {
  write_pxp_header(out, api, kPxpCmdInvalidateStreamKey, uc_pxp_stream_id(session), kPxpInvalidateInputBytes);
  out.zeros(kPxpInvalidateInputBytes);
  return out.ok();
}

bool uc_pxp_read_header(ConstByteView reply, UcPxpReplyHeader* out) {
  if (reply.size() < kPxpHeaderBytes) [[unlikely]] return false;
  ByteReader reader(reply);
  out->api = reader.le32();
  out->command = reader.le32();
  out->status = reader.le32();
  out->length = reader.le32();
  return reader.ok() && out->length <= reader.remaining();
}

void uc_pxp_termination_batch(uint32_t session, uint32_t (&out)[kPxpTerminationBatchDwords]) {
  const uint32_t wait = kMfxWait | kMfxWaitPxpSync | kMfxWaitMfxSync;
  const uint32_t batch[kPxpTerminationBatchDwords] = {
      wait, kMiNoop,
      // Protection off: a flush with one inline dword.
      kMiFlushDw | kFlushOneImmediate, 0, 0, 0,
      // Select the session.
      kMiSetAppid | (session & 0x7F), kMiNoop,
      wait, kMiNoop,
      // Protection on, storing a dword to the per-process HWSP scratch.
      kMiFlushDw | kFlushProtectedMem | kFlushStoreIndex | kFlushStoreDword | kFlushOneImmediate, kPxpHwspScratchByte | kFlushUseGgtt, 0, 0,
      wait, kMiNoop,
      // Terminate the selected session inline.
      kCryptoKeyExchange, kMiNoop,
      wait, kMiNoop,
      kMiBatchBufferEnd, kMiNoop,
  };
  for (uint32_t i = 0; i < kPxpTerminationBatchDwords; ++i) out[i] = batch[i];
}

uint32_t uc_pxp_kcr_base(const UcPlatform& p) {
  switch (p.platform) {
    case UcPlatformId::TigerLake:
    case UcPlatformId::AlderLakeS:
    case UcPlatformId::AlderLakeP:
    case UcPlatformId::AlderLakeN:
    case UcPlatformId::Dg2:
      return p.media_gt ? 0 : kKcrBaseGen12;
    default:
      // Meteor Lake and later integrated parts: in the media GT, next to the driver-loaded GSC.
      return uc_gsc_kind(p) == UcGscKind::DriverLoaded ? kKcrBaseMediaGt : 0;
  }
}

uint32_t uc_pxp_api(const UcPlatform& p) {
  const uint32_t base = uc_pxp_kcr_base(p);
  return base == kKcrBaseGen12 ? kPxpApi42 : base == kKcrBaseMediaGt ? kPxpApi43 : 0;
}

UcPxp::UcPxp(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform, const UcPxpEnvironment& environment, UcGsc& gsc,
             IUcPxpEngines& engines, const UcPxpBuffers& buffers, crypto::IRandom& random)
    : gt_(gt),
      time_(time),
      platform_(platform),
      environment_(environment),
      gsc_(&gsc),
      mei_(nullptr),
      engines_(engines),
      buffers_(buffers),
      random_(&random),
      api_(uc_pxp_api(platform) == kPxpApi43 ? kPxpApi43 : 0),
      kcr_(api_ != 0 ? kKcrBaseMediaGt : 0) {}

UcPxp::UcPxp(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform, IUcPxpMeiClient& client, IUcPxpEngines& engines)
    : gt_(gt),
      time_(time),
      platform_(platform),
      environment_(),
      gsc_(nullptr),
      mei_(&client),
      engines_(engines),
      buffers_(),
      random_(nullptr),
      api_(uc_pxp_api(platform) == kPxpApi42 ? kPxpApi42 : 0),
      kcr_(api_ != 0 ? kKcrBaseGen12 : 0) {}

UcPxpReadiness UcPxp::readiness() {
  if (api_ == 0) [[unlikely]] return UcPxpReadiness::Never;
  {
    kernel::ScopedMutex guard(mutex_);
    if (state_ == UcPxpState::Disabled) [[unlikely]] return UcPxpReadiness::Never;
  }
  if (api_ == kPxpApi42) return mei_->bound() ? UcPxpReadiness::Ready : UcPxpReadiness::NotReady;
  if (environment_.tiles != 1 || !environment_.has_gsccs || !environment_.has_mei_gsc_proxy) [[unlikely]] return UcPxpReadiness::Never;
  if (gsc_->state() != UcGscState::Running) return UcPxpReadiness::NotReady;
  if (platform_.platform == UcPlatformId::PantherLake && gsc_->firmware_release().build < kPxpPantherLakeMinGscBuild) [[unlikely]] {
    return UcPxpReadiness::Never;
  }
  if (platform_.media_ip < 3500 && !gsc_->huc_authenticated()) return UcPxpReadiness::NotReady;
  return UcPxpReadiness::Ready;
}

UcPxpState UcPxp::state() {
  kernel::ScopedMutex guard(mutex_);
  return state_;
}

void UcPxp::enable_hardware() {
  gt_.write32(kcr_ + kKcrInit, kKcrInitAllowDisplayMeWrites << 16 | kKcrInitAllowDisplayMeWrites);
  gt_.write32(kCryptoRsvdIntrEnable, kPxpIrqAll << 16);
  gt_.write32(kCryptoRsvdIntrMask, ~(kPxpIrqAll << 16));
}

UcPxpStatus UcPxp::init() {
  if (api_ == 0) [[unlikely]] return UcPxpStatus::NotSupported;
  if (api_ == kPxpApi43 && (buffers_.input.size() < 4096 || buffers_.output.size() < 4096)) [[unlikely]] return UcPxpStatus::BadConfig;
  kernel::ScopedMutex guard(mutex_);
  if (api_ == kPxpApi43 && host_session_ == 0) {
    // A random host session handle with the client bits 63:56 zero (1.4 step 1); 0 is kept for "none".
    uint8_t bytes[8];
    uint64_t handle = 0;
    for (uint32_t attempt = 0; attempt < 4 && handle == 0; ++attempt) {
      if (!random_->fill(ByteView(bytes))) [[unlikely]] return UcPxpStatus::RandomFailed;
      ByteReader reader{ConstByteView(bytes)};
      handle = reader.le64() & ((uint64_t{1} << 56) - 1);
    }
    if (handle == 0) [[unlikely]] return UcPxpStatus::RandomFailed;
    host_session_ = handle;
  }
  enable_hardware();
  if (state_ == UcPxpState::Off) state_ = UcPxpState::Ready;
  return UcPxpStatus::Ok;
}

void UcPxp::fini() {
  if (api_ == 0) return;
  kernel::ScopedMutex guard(mutex_);
  gt_.write32(kCryptoRsvdIntrEnable, 0);
  gt_.write32(kCryptoRsvdIntrMask, ~0u);
  if (state_ != UcPxpState::Disabled) state_ = UcPxpState::Off;
}

bool UcPxp::handle_interrupt(uint32_t vector) {
  if (vector & kPxpIrqResetComplete) __atomic_store_n(&reset_complete_, 1, __ATOMIC_RELEASE);
  const uint32_t terminate = vector & (kPxpIrqStateTerminated | kPxpIrqFirmwareTerminate);
  if (terminate == 0) return false;
  (void)__atomic_fetch_or(&pending_events_, terminate, __ATOMIC_ACQ_REL);
  return true;
}

UcPxpStatus UcPxp::check_ready_locked() {
  switch (state_) {
    case UcPxpState::Off: return UcPxpStatus::NotReady;
    case UcPxpState::Suspended: return UcPxpStatus::Suspended;
    case UcPxpState::Broken: return UcPxpStatus::Broken;
    case UcPxpState::Disabled: return UcPxpStatus::NotSupported;
    default: return UcPxpStatus::Ok;
  }
}

UcPxpStatus UcPxp::send_gsc_locked(ConstByteView request, ByteView reply, uint32_t* reply_bytes) {
  uint64_t handle = 0;
  UcPxpStatus status = UcPxpStatus::Pending;
  for (uint32_t attempt = 0; attempt < kPxpPendingAttempts; ++attempt) {
    if (attempt != 0) time_.delay_us(kPxpPendingDelayUs);
    ByteWriter writer(buffers_.input.first(4096));
    uc_gsc_write_header(writer, kGscClientPxp, host_session_, handle, kGscHeaderBytes + static_cast<uint32_t>(request.size()));
    writer.bytes(request);
    if (!writer.ok()) [[unlikely]] return UcPxpStatus::BadConfig;
    // A stale reply must not be taken for this one.
    buffers_.output.first(kGscHeaderBytes).fill(0);
    uint32_t batch[kGscHeciPacketDwords];
    uc_gsc_heci_packet(buffers_.input_address, static_cast<uint32_t>(writer.position()), buffers_.output_address, 4096, batch);
    const UcGscEngineResult run = engines_.run_gsc(ArrayView<const uint32_t>(batch, kGscHeciPacketDwords), kPxpGscSubmitTimeoutUs);
    if (run == UcGscEngineResult::Timeout) [[unlikely]] return UcPxpStatus::EngineTimeout;
    if (run != UcGscEngineResult::Done) [[unlikely]] return UcPxpStatus::EngineError;
    UcGscHeader header;
    const ConstByteView output(buffers_.output.first(4096));
    if (!uc_gsc_read_header(output, &header) || header.client != kGscClientPxp || header.host_session != host_session_) [[unlikely]] {
      return UcPxpStatus::BadReply;
    }
    if (header.flags & kGscFlagPending) {
      handle = header.gsc_handle;
      continue;
    }
    if (header.status != 0) [[unlikely]] return UcPxpStatus::FirmwareError;
    if (header.size < kGscHeaderBytes || header.size > 4096 || header.size - kGscHeaderBytes > reply.size()) [[unlikely]] {
      return UcPxpStatus::BadReply;
    }
    const uint32_t payload = header.size - kGscHeaderBytes;
    (void)reply.first(payload).copy_from(output.subview(kGscHeaderBytes, payload));
    *reply_bytes = payload;
    status = UcPxpStatus::Ok;
    break;
  }
  return status;
}

UcPxpStatus UcPxp::send_locked(ConstByteView request, uint32_t command, uint32_t min_reply, UcPxpReplyHeader* reply) {
  uint32_t received = 0;
  const ByteView reply_buffer(reply_);
  if (api_ == kPxpApi43) {
    const UcPxpStatus sent = send_gsc_locked(request, reply_buffer, &received);
    if (sent != UcPxpStatus::Ok) [[unlikely]] return sent;
  } else {
    if (!mei_->bound()) [[unlikely]] return UcPxpStatus::NotReady;
    if (!mei_->exchange(request, reply_buffer, &received) || received > reply_buffer.size()) [[unlikely]] return UcPxpStatus::EngineError;
  }
  const ConstByteView bytes(reply_buffer.first(received));
  if (!uc_pxp_read_header(bytes, reply) || reply->command != command) [[unlikely]] return UcPxpStatus::BadReply;
  switch (uc_pxp_classify_status(reply->status)) {
    case UcPxpFirmwareStatus::Success: break;
    case UcPxpFirmwareStatus::NotReady: return UcPxpStatus::NotReady;
    case UcPxpFirmwareStatus::PlatformConfig:
      // Report once and give up (1.2).
      state_ = UcPxpState::Disabled;
      return UcPxpStatus::PlatformConfig;
    default: return UcPxpStatus::FirmwareError;
  }
  if (reply->length < min_reply) [[unlikely]] return UcPxpStatus::BadReply;
  return UcPxpStatus::Ok;
}

bool UcPxp::wait_session(bool in_play) {
  return gt_.poll32(kcr_ + kKcrSip, kSipArb, in_play ? kSipArb : 0, time_, kPxpSessionStateTimeoutUs, kPxpPollUs);
}

void UcPxp::lose_key_locked() { (void)__atomic_fetch_add(&key_instance_, 1, __ATOMIC_ACQ_REL); }

UcPxpStatus UcPxp::terminate_locked() {
  if (state_ == UcPxpState::Active) lose_key_locked();
  // The interrupts that asked for this are answered by it.
  __atomic_store_n(&pending_events_, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&reset_complete_, 0, __ATOMIC_RELEASE);
  state_ = UcPxpState::Broken;   // until every step has worked
  // Step 1.
  uint32_t batch[kPxpTerminationBatchDwords];
  uc_pxp_termination_batch(kPxpArbSession, batch);
  const UcGscEngineResult run = engines_.run_video(ArrayView<const uint32_t>(batch, kPxpTerminationBatchDwords), kPxpTerminationTimeoutUs);
  if (run == UcGscEngineResult::Timeout) [[unlikely]] return UcPxpStatus::EngineTimeout;
  if (run != UcGscEngineResult::Done) [[unlikely]] return UcPxpStatus::EngineError;
  // Step 2.
  if (!wait_session(false)) [[unlikely]] return UcPxpStatus::SessionTimeout;
  // Step 3.
  gt_.write32(kcr_ + kKcrGlobalTerminate, 1);
  // Step 4.
  ByteWriter writer{ByteView(request_)};
  if (!uc_pxp_write_invalidate(writer, api_, kPxpArbSession)) [[unlikely]] return UcPxpStatus::BadConfig;
  UcPxpReplyHeader reply;
  const UcPxpStatus sent = send_locked(ConstByteView(ByteView(request_).first(writer.position())), kPxpCmdInvalidateStreamKey,
                                       api_ == kPxpApi43 ? kPxpInvalidateOutputBytes : 0, &reply);
  if (sent != UcPxpStatus::Ok) [[unlikely]] {
    if (state_ != UcPxpState::Disabled) state_ = UcPxpState::Broken;
    return sent;
  }
  // Step 5.
  const bool done = driver::IRegisterSpace::poll(time_, kPxpTerminationTimeoutUs, kPxpResetCompletePollUs,
                                                 [&] { return __atomic_load_n(&reset_complete_, __ATOMIC_ACQUIRE) != 0; });
  if (!done) [[unlikely]] return UcPxpStatus::TerminationTimeout;
  state_ = UcPxpState::Ready;
  return UcPxpStatus::Ok;
}

UcPxpStatus UcPxp::start_session() {
  if (api_ == 0) [[unlikely]] return UcPxpStatus::NotSupported;
  const UcPxpReadiness ready = readiness();
  if (ready == UcPxpReadiness::Never) [[unlikely]] return UcPxpStatus::NotSupported;
  if (ready == UcPxpReadiness::NotReady) return UcPxpStatus::NotReady;
  kernel::ScopedMutex guard(mutex_);
  const UcPxpStatus usable = check_ready_locked();
  if (usable != UcPxpStatus::Ok) [[unlikely]] return usable;
  if (__atomic_load_n(&pending_events_, __ATOMIC_ACQUIRE) != 0) {
    const UcPxpStatus terminated = terminate_locked();
    if (terminated != UcPxpStatus::Ok) [[unlikely]] return terminated;
  }
  if (state_ == UcPxpState::Active) return UcPxpStatus::Ok;
  // Step 2: the session may already exist.
  if ((gt_.read32(kcr_ + kKcrSip) & kSipArb) != 0) {
    state_ = UcPxpState::Active;
    return UcPxpStatus::Ok;
  }
  ByteWriter writer{ByteView(request_)};
  const bool written = api_ == kPxpApi43 ? uc_pxp_write_init43(writer, kPxpArbSession) : uc_pxp_write_init42(writer, kPxpArbSession);
  if (!written) [[unlikely]] return UcPxpStatus::BadConfig;
  UcPxpReplyHeader reply;
  const uint32_t command = api_ == kPxpApi43 ? kPxpCmdInitSession43 : kPxpCmdInitSession42;
  const UcPxpStatus sent = send_locked(ConstByteView(ByteView(request_).first(writer.position())), command,
                                       api_ == kPxpApi43 ? kPxpInit43OutputBytes : 0, &reply);
  if (sent != UcPxpStatus::Ok) [[unlikely]] return sent;
  // Step 3.
  if (!wait_session(true)) [[unlikely]] return UcPxpStatus::SessionTimeout;
  state_ = UcPxpState::Active;
  return UcPxpStatus::Ok;
}

UcPxpStatus UcPxp::terminate() {
  if (api_ == 0) [[unlikely]] return UcPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  const UcPxpStatus usable = check_ready_locked();
  if (usable != UcPxpStatus::Ok) [[unlikely]] return usable;
  return terminate_locked();
}

UcPxpStatus UcPxp::process_events() {
  if (api_ == 0) [[unlikely]] return UcPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  if (__atomic_load_n(&pending_events_, __ATOMIC_ACQUIRE) == 0) return UcPxpStatus::Ok;
  if (state_ == UcPxpState::Suspended) return UcPxpStatus::Ok;   // resume() terminates anyway
  const UcPxpStatus usable = check_ready_locked();
  if (usable != UcPxpStatus::Ok) [[unlikely]] return usable;
  return terminate_locked();
}

void UcPxp::suspend() {
  if (api_ == 0) return;
  kernel::ScopedMutex guard(mutex_);
  if (state_ == UcPxpState::Off || state_ == UcPxpState::Disabled || state_ == UcPxpState::Suspended) return;
  if (state_ == UcPxpState::Active) {
    lose_key_locked();
    terminate_on_resume_ = true;
  }
  // A termination still owed (or one that failed) is run after resume as well.
  if (state_ == UcPxpState::Broken || __atomic_load_n(&pending_events_, __ATOMIC_ACQUIRE) != 0) terminate_on_resume_ = true;
  state_ = UcPxpState::Suspended;
}

UcPxpStatus UcPxp::resume() {
  if (api_ == 0) [[unlikely]] return UcPxpStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  if (state_ == UcPxpState::Disabled) [[unlikely]] return UcPxpStatus::NotSupported;
  if (state_ == UcPxpState::Off) return UcPxpStatus::Ok;
  enable_hardware();
  const bool terminate = terminate_on_resume_ || state_ == UcPxpState::Broken;
  terminate_on_resume_ = false;
  state_ = UcPxpState::Ready;
  if (!terminate) return UcPxpStatus::Ok;
  return terminate_locked();
}

}  // namespace hardware::intel_uc
