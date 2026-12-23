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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t kHucAuthDone = 1u << 19;   // HECI_FWSTS5
constexpr uint32_t kInitComplete = 1u << 9;   // HECI_FWSTS1
constexpr uint32_t kStateMask = 0xF;
constexpr uint32_t kCsrIe = 1u << 0, kCsrIs = 1u << 1, kCsrIg = 1u << 2, kCsrRst = 1u << 4;

uint32_t le32_at(ConstByteView bytes, uint64_t at) {
  ByteReader reader(bytes);
  if (!reader.seek(at)) [[unlikely]] return 0;
  return reader.le32();
}
uint16_t le16_at(ConstByteView bytes, uint64_t at) {
  ByteReader reader(bytes);
  if (!reader.seek(at)) [[unlikely]] return 0;
  return reader.le16();
}

struct ProxyHeader {
  uint8_t type = 0;
  uint32_t length = 0, source = 0, destination = 0, status = 0;
};
ProxyHeader read_proxy_header(ConstByteView bytes) {
  ProxyHeader h;
  const uint32_t hdr = le32_at(bytes, 0);
  h.type = static_cast<uint8_t>(hdr & 0xFF);
  h.length = hdr >> 16;
  h.source = le32_at(bytes, 4);
  h.destination = le32_at(bytes, 8);
  h.status = le32_at(bytes, 12);
  return h;
}

}  // namespace

const char* uc_gsc_status_name(UcGscStatus status) {
  switch (status) {
    case UcGscStatus::Ok: return "ok";
    case UcGscStatus::NotSupported: return "no driver-loaded GSC";
    case UcGscStatus::NoImage: return "no firmware image";
    case UcGscStatus::TooLarge: return "firmware larger than the load buffer";
    case UcGscStatus::OutOfMemory: return "out of memory";
    case UcGscStatus::EngineTimeout: return "GSCCS batch timed out";
    case UcGscStatus::EngineError: return "GSCCS batch failed";
    case UcGscStatus::BadReply: return "bad reply";
    case UcGscStatus::ReplyStatus: return "failure status in reply";
    case UcGscStatus::Pending: return "still pending";
    case UcGscStatus::InitTimeout: return "firmware did not report init complete";
    case UcGscStatus::WrongVersion: return "wrong compatibility version";
    case UcGscStatus::NotLoaded: return "firmware not loaded";
    case UcGscStatus::ProxyProtocol: return "proxy protocol error";
    case UcGscStatus::ProxyTimeout: return "proxy did not reach state 5";
    case UcGscStatus::CsmeUnavailable: return "CSME component not bound";
    case UcGscStatus::CsmeError: return "CSME send/receive failed";
    case UcGscStatus::AuthTimeout: return "HuC authentication not confirmed";
    case UcGscStatus::MessageTooLarge: return "message larger than 4 KiB";
  }
  return "?";
}

void uc_gsc_write_header(ByteWriter& out, uint8_t client, uint64_t host_session, uint64_t gsc_handle, uint32_t message_size) {
  out.le32(kGscValidityMarker);
  out.u8(client);
  out.u8(0);
  out.le16(kGscHeaderVersion);
  out.le64(host_session);
  out.le64(gsc_handle);
  out.le32(message_size);
  out.le32(0);   // flags
  out.le32(0);   // status
}

bool uc_gsc_read_header(ConstByteView bytes, UcGscHeader* out) {
  if (bytes.size() < kGscHeaderBytes) [[unlikely]] return false;
  ByteReader reader(bytes);
  if (reader.le32() != kGscValidityMarker) [[unlikely]] return false;
  out->client = reader.u8();
  (void)reader.u8();
  out->version = reader.le16();
  out->host_session = reader.le64();
  out->gsc_handle = reader.le64();
  out->size = reader.le32();
  out->flags = reader.le32();
  out->status = reader.le32();
  return reader.ok();
}

void uc_gsc_heci_packet(uint64_t input_ggtt, uint32_t input_bytes, uint64_t output_ggtt, uint32_t output_bytes, uint32_t (&out)[kGscHeciPacketDwords]) {
  out[0] = kGscHeciCmdPkt;
  out[1] = static_cast<uint32_t>(input_ggtt);
  out[2] = static_cast<uint32_t>(input_ggtt >> 32);
  out[3] = input_bytes;
  out[4] = static_cast<uint32_t>(output_ggtt);
  out[5] = static_cast<uint32_t>(output_ggtt >> 32);
  out[6] = output_bytes;
  out[7] = 0;
}

void uc_gsc_fw_load_packet(uint64_t buffer_ggtt, uint32_t buffer_bytes, uint32_t (&out)[kGscFwLoadDwords]) {
  out[0] = kGscFwLoad;
  out[1] = static_cast<uint32_t>(buffer_ggtt);
  out[2] = static_cast<uint32_t>(buffer_ggtt >> 32);
  out[3] = (buffer_bytes / 4096) | kGscFwLoadLimitValid;
}

UcGscKind uc_gsc_kind(const UcPlatform& p) {
  switch (p.platform) {
    case UcPlatformId::Dg1:
    case UcPlatformId::Dg2:
    case UcPlatformId::Pvc:
      return p.media_gt ? UcGscKind::None : UcGscKind::HeciGscfi;
    case UcPlatformId::MeteorLake:
    case UcPlatformId::ArrowLake:
    case UcPlatformId::LunarLake:
    case UcPlatformId::PantherLake:
    case UcPlatformId::WildcatLake:
    case UcPlatformId::NovaLakeS:
    case UcPlatformId::NovaLakeP:
      // The GSC sits on the media GT (5.4).
      return p.media_gt ? UcGscKind::DriverLoaded : UcGscKind::None;
    default:
      return UcGscKind::None;
  }
}

UcHeciBases uc_heci_bases(const UcPlatform& p) {
  UcHeciBases b;
  switch (p.platform) {
    case UcPlatformId::Dg2:
    case UcPlatformId::Battlemage:
      b.heci1 = 0x373000;
      b.heci2 = 0x374000;
      break;
    case UcPlatformId::Dg1: b.heci2 = 0x259000; break;
    case UcPlatformId::Pvc: b.heci2 = 0x285000; break;
    case UcPlatformId::MeteorLake:
    case UcPlatformId::ArrowLake:
    case UcPlatformId::LunarLake:
    case UcPlatformId::PantherLake:
    case UcPlatformId::WildcatLake:
    case UcPlatformId::NovaLakeS:
    case UcPlatformId::NovaLakeP:
      b.heci1 = 0x116000;
      b.heci2 = 0x117000;
      break;
    default: break;
  }
  return b;
}

UcGsc::UcGsc(driver::IRegisterSpace& gt, driver::IRegisterSpace& primary, driver::ITimeSource& time, IUcGgtt& ggtt, IUcGscEngine& engine,
             allocators::IAllocator& allocator, const UcPlatform& platform, uint64_t ggtt_floor, uint64_t ggtt_top)
    : gt_(gt),
      primary_(primary),
      time_(time),
      ggtt_(ggtt),
      engine_(engine),
      platform_(platform),
      kind_(uc_gsc_kind(platform)),
      bases_(uc_heci_bases(platform)),
      floor_(ggtt_floor),
      top_(ggtt_top),
      csme_out_(allocator),
      csme_in_(allocator) {}

bool UcGsc::firmware_running() { return bases_.heci1 != 0 && (gt_.read32(bases_.heci1 + reg::kHeciFwsts1) & kInitComplete) != 0; }
uint32_t UcGsc::proxy_state() { return bases_.heci1 != 0 ? gt_.read32(bases_.heci1 + reg::kHeciFwsts1) & kStateMask : 0; }
bool UcGsc::huc_authenticated() { return bases_.heci1 != 0 && (gt_.read32(bases_.heci1 + reg::kHeciFwsts5) & kHucAuthDone) != 0; }

void UcGsc::lost_power() {
  set_state(UcGscState::NotLoaded);
  needs_flr_ = false;
  if (firmware_) firmware_->guc_was_reset();
}

bool UcGsc::wait_fwsts(uint32_t heci_base, uint32_t offset, uint32_t mask, uint32_t value, uint64_t timeout_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    if ((gt_.read32(heci_base + offset) & mask) == value) return true;
    if (time_.now_us() - start >= timeout_us) return false;
    time_.delay_us(kGscPollUs);
  }
}

void UcGsc::heci_csr_write(uint32_t base, uint32_t set) {
  // RST must never be written as 1; IS and IG are write-one-to-act and only written when asked for.
  const uint32_t value = (gt_.read32(base + reg::kHeciHCsr) & ~(kCsrRst | kCsrIs | kCsrIg)) | set;
  gt_.write32(base + reg::kHeciHCsr, value);
}

bool UcGsc::message_buffer_locked() {
  if (message_.valid()) return true;
  return message_.allocate(ggtt_, kGscMessageBufferBytes, UcMemoryPlace::System, floor_, top_);
}

UcGscStatus UcGsc::submit_locked(const UcGgttAllocation& memory, uint32_t in_offset, uint32_t in_bytes, uint32_t out_offset, uint32_t out_bytes,
                                 uint32_t min_payload, UcGscHeader* reply) {
  const ByteView output = memory.cpu().subview(out_offset, out_bytes);
  // Poison the reply header so that a stale reply is not taken for a new one (8.12).
  output.first(kGscHeaderBytes).fill(0);
  memory.cpu_wrote(ConstByteView(memory.cpu().subview(in_offset, in_bytes)));
  memory.cpu_wrote(ConstByteView(output.first(kGscHeaderBytes)));
  uint32_t batch[kGscHeciPacketDwords];
  uc_gsc_heci_packet(memory.ggtt() + in_offset, in_bytes, memory.ggtt() + out_offset, out_bytes, batch);
  const UcGscEngineResult run = engine_.run(ArrayView<const uint32_t>(batch, kGscHeciPacketDwords), kGscRequestTimeoutUs);
  if (run == UcGscEngineResult::Timeout) [[unlikely]] return UcGscStatus::EngineTimeout;
  if (run != UcGscEngineResult::Done) [[unlikely]] return UcGscStatus::EngineError;
  memory.device_wrote(ConstByteView(output));
  if (!uc_gsc_read_header(ConstByteView(output), reply)) [[unlikely]] return UcGscStatus::BadReply;
  if (reply->flags & kGscFlagPending) return UcGscStatus::Pending;
  if (reply->status != 0) [[unlikely]] return UcGscStatus::ReplyStatus;
  if (reply->size < kGscHeaderBytes + min_payload || reply->size > out_bytes) [[unlikely]] return UcGscStatus::BadReply;
  return UcGscStatus::Ok;
}

UcGscStatus UcGsc::query_locked(UcGscCompatibility* out) {
  if (!message_buffer_locked()) [[unlikely]] return UcGscStatus::OutOfMemory;
  const ByteView in = message_.cpu().first(4096);
  ByteWriter writer(in);
  uc_gsc_write_header(writer, kGscClientMkhi, 0, 0, kGscHeaderBytes + kMkhiHeaderBytes);
  writer.u8(kMkhiGroupGfx);
  writer.u8(kMkhiCommandCompatVersion);
  writer.u8(0);   // reserved
  writer.u8(0);   // result
  UcGscHeader reply;
  const UcGscStatus status = submit_locked(message_, 0, static_cast<uint32_t>(writer.position()), 4096, 4096, kMkhiCompatReplyBytes, &reply);
  if (status != UcGscStatus::Ok) [[unlikely]] return status;
  const ConstByteView payload(message_.cpu().subview(4096 + kGscHeaderBytes, kMkhiCompatReplyBytes));
  if (payload[0] != kMkhiGroupGfx) [[unlikely]] return UcGscStatus::BadReply;
  if (payload[3] != 0) [[unlikely]] return UcGscStatus::ReplyStatus;
  out->project_major = le16_at(payload, 4);
  out->compat_major = le16_at(payload, 6);
  out->compat_minor = le16_at(payload, 8);
  return UcGscStatus::Ok;
}

UcGscStatus UcGsc::query_compatibility(UcGscCompatibility* out) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  if (!firmware_running()) [[unlikely]] return UcGscStatus::NotLoaded;
  kernel::ScopedMutex guard(message_mutex_);
  return query_locked(out);
}

UcGscStatus UcGsc::load(UcFirmware& firmware) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  kernel::ScopedMutex guard(message_mutex_);
  if (firmware.state() == UcFirmwareState::Available) (void)firmware.mark_loadable();
  if (!firmware_running()) {
    const ConstByteView image = firmware.image();
    if (image.empty() || firmware.state() != UcFirmwareState::Loadable) [[unlikely]] return UcGscStatus::NoImage;
    if (image.size() > kGscFwBufferBytes) [[unlikely]] return UcGscStatus::TooLarge;
    // 7.6 step 2: the whole file at the start of a 4 MiB stolen-memory buffer, the rest zero.
    if (!fw_buffer_.valid() && !fw_buffer_.allocate(ggtt_, kGscFwBufferBytes, UcMemoryPlace::Stolen, floor_, top_)) [[unlikely]] {
      return UcGscStatus::OutOfMemory;
    }
    const ByteView buffer = fw_buffer_.cpu().first(kGscFwBufferBytes);
    (void)buffer.copy_from(image);
    buffer.subview(image.size()).fill(0);
    fw_buffer_.cpu_wrote(ConstByteView(buffer));
    // Step 3: Wa_14018094691 on the primary GT before the upload.
    if (uc_wa_14018094691(platform_)) primary_.write32(kEuSystolicLicThrottleCtlWithLock, kEuSystolicLicThrottleLock);
    // Step 4. From here on the GSC holds the buffer until the next FLR.
    needs_flr_ = true;
    uint32_t batch[kGscFwLoadDwords];
    uc_gsc_fw_load_packet(fw_buffer_.ggtt(), kGscFwBufferBytes, batch);
    const UcGscEngineResult run = engine_.run(ArrayView<const uint32_t>(batch, kGscFwLoadDwords), kGscRequestTimeoutUs);
    if (run != UcGscEngineResult::Done) [[unlikely]] {
      (void)firmware.mark_load_failed();
      return run == UcGscEngineResult::Timeout ? UcGscStatus::EngineTimeout : UcGscStatus::EngineError;
    }
    // Step 5.
    if (!wait_fwsts(bases_.heci1, reg::kHeciFwsts1, kInitComplete, kInitComplete, kGscInitTimeoutUs)) [[unlikely]] {
      (void)firmware.mark_load_failed();
      return UcGscStatus::InitTimeout;
    }
  }
  // Step 6.
  UcGscCompatibility compat;
  const UcGscStatus query = query_locked(&compat);
  if (query != UcGscStatus::Ok) [[unlikely]] {
    (void)firmware.mark_load_failed();
    return query;
  }
  const UcFirmwareCandidates& wanted = firmware.candidates();
  if (compat.project_major != wanted.gsc_project_major || compat.compat_major != wanted.gsc_compat_major) [[unlikely]] {
    (void)firmware.mark_load_failed();
    return UcGscStatus::WrongVersion;
  }
  firmware_ = &firmware;
  if (firmware.state() == UcFirmwareState::Loadable) (void)firmware.mark_transferred();
  set_state(UcGscState::Transferred);
  if (proxy_state() == kHeciFwsts1StateNormal) {
    (void)firmware.mark_running();
    set_state(UcGscState::Running);
  }
  return UcGscStatus::Ok;
}

UcGscStatus UcGsc::authenticate_huc(uint64_t huc_ggtt, uint32_t huc_bytes, uint32_t* pxp_status) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  if (!firmware_running()) [[unlikely]] return UcGscStatus::NotLoaded;
  kernel::ScopedMutex guard(message_mutex_);
  if (!message_buffer_locked()) [[unlikely]] return UcGscStatus::OutOfMemory;
  constexpr uint32_t kPayload = kPxpHeaderBytes + 12;
  uint64_t handle = 0;
  UcGscStatus status = UcGscStatus::Pending;
  for (uint32_t attempt = 0; attempt < kGscHucAuthAttempts; ++attempt) {
    if (attempt != 0) time_.delay_us(kGscPendingDelayUs);
    ByteWriter writer(message_.cpu().first(4096));
    uc_gsc_write_header(writer, kGscClientPxp, 0, handle, kGscHeaderBytes + kPayload);
    writer.le32(kPxpApi43);
    writer.le32(kPxpCommandNewHucAuth);
    writer.le32(0);    // status
    writer.le32(12);   // buffer_len
    writer.le64(huc_ggtt);
    writer.le32(huc_bytes);
    UcGscHeader reply;
    status = submit_locked(message_, 0, static_cast<uint32_t>(writer.position()), 4096, 4096, kPxpHeaderBytes, &reply);
    if (status == UcGscStatus::Pending) {
      handle = reply.gsc_handle;   // resubmit with the GSC's handle
      continue;
    }
    break;
  }
  if (status != UcGscStatus::Ok) [[unlikely]] return status;
  const uint32_t pxp = le32_at(ConstByteView(message_.cpu()), 4096 + kGscHeaderBytes + 8);
  if (pxp_status) *pxp_status = pxp;
  if (pxp != kPxpStatusSuccess && pxp != kPxpStatusNotPermitted) [[unlikely]] return UcGscStatus::ReplyStatus;
  if (!wait_fwsts(bases_.heci1, reg::kHeciFwsts5, kHucAuthDone, kHucAuthDone, kGscHucAuthTimeoutUs)) [[unlikely]] return UcGscStatus::AuthTimeout;
  return UcGscStatus::Ok;
}

UcVersion UcGsc::firmware_release() {
  kernel::ScopedMutex guard(message_mutex_);
  return firmware_ ? firmware_->release_version() : UcVersion();
}

UcGscStatus UcGsc::exchange_message(uint8_t client, uint64_t host_session, ConstByteView request, ByteView reply, uint32_t* reply_bytes,
                                    uint32_t attempts) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  if (state() != UcGscState::Running || !firmware_running()) [[unlikely]] return UcGscStatus::NotLoaded;
  if (request.size() > 4096 - kGscHeaderBytes) [[unlikely]] return UcGscStatus::MessageTooLarge;
  kernel::ScopedMutex guard(message_mutex_);
  if (!message_buffer_locked()) [[unlikely]] return UcGscStatus::OutOfMemory;
  uint64_t handle = 0;
  UcGscStatus status = UcGscStatus::Pending;
  for (uint32_t attempt = 0; attempt < attempts; ++attempt) {
    if (attempt != 0) time_.delay_us(kGscPendingDelayUs);
    ByteWriter writer(message_.cpu().first(4096));
    uc_gsc_write_header(writer, client, host_session, handle, kGscHeaderBytes + static_cast<uint32_t>(request.size()));
    writer.bytes(request);
    UcGscHeader header;
    status = submit_locked(message_, 0, static_cast<uint32_t>(writer.position()), 4096, 4096, 0, &header);
    if (status == UcGscStatus::Pending) {
      handle = header.gsc_handle;
      continue;
    }
    if (status != UcGscStatus::Ok) [[unlikely]] return status;
    if (header.client != client || header.host_session != host_session) [[unlikely]] return UcGscStatus::BadReply;
    const uint32_t payload = header.size - kGscHeaderBytes;
    if (payload > reply.size()) [[unlikely]] return UcGscStatus::MessageTooLarge;
    (void)reply.first(payload).copy_from(ConstByteView(message_.cpu().subview(4096 + kGscHeaderBytes, payload)));
    *reply_bytes = payload;
    return UcGscStatus::Ok;
  }
  return status;
}

UcGscStatus UcGsc::exchange_locked(IUcCsmeProxy& csme) {
  if (!proxy_.valid() && !proxy_.allocate(ggtt_, 2 * kProxyBufferBytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]] {
    return UcGscStatus::OutOfMemory;
  }
  if (csme_out_.size() != kProxyBufferBytes) {
    csme_out_.clear();
    csme_in_.clear();
    if (!csme_out_.put_zeros(kProxyBufferBytes) || !csme_in_.put_zeros(kProxyBufferBytes)) [[unlikely]] {
      csme_out_.clear();
      csme_in_.clear();
      return UcGscStatus::OutOfMemory;
    }
  }
  if (!csme.bound()) {
    const uint64_t start = time_.now_us();
    while (!csme.bound()) {
      if (time_.now_us() - start >= kCsmeBindTimeoutUs) [[unlikely]] return UcGscStatus::CsmeUnavailable;
      time_.delay_us(kCsmeBindPollUs);
    }
  }
  // Acknowledge the HECI2 interrupt first (IS, never RST).
  heci_csr_write(bases_.heci2, kCsrIs);
  const ByteView to_gsc = proxy_.cpu().first(kProxyBufferBytes);
  const ConstByteView from_gsc(proxy_.cpu().subview(kProxyBufferBytes, kProxyBufferBytes));
  // Step 1: the query.
  {
    ByteWriter writer(to_gsc);
    uc_gsc_write_header(writer, kGscClientProxy, 0, 0, kGscHeaderBytes + kProxyHeaderBytes);
    writer.le32(proxy_hdr(kProxyQuery, 0));
    writer.le32(kProxyAddressDriver);
    writer.le32(kProxyAddressGsc);
    writer.le32(0);
  }
  uint32_t in_bytes = kGscHeaderBytes + kProxyHeaderBytes;
  for (uint32_t round = 0; round < kGscProxyMaxRounds; ++round) {
    // Step 2.
    UcGscHeader reply;
    const UcGscStatus sent = submit_locked(proxy_, 0, in_bytes, kProxyBufferBytes, kProxyBufferBytes, kProxyHeaderBytes, &reply);
    if (sent != UcGscStatus::Ok) [[unlikely]] return sent;
    const ConstByteView message = from_gsc.subview(kGscHeaderBytes, reply.size - kGscHeaderBytes);
    const ProxyHeader h = read_proxy_header(message);
    // Step 3.
    if (h.type == kProxyEnd) {
      const bool good = h.source == kProxyAddressGsc && h.destination == kProxyAddressDriver && h.status == 0;
      return good ? UcGscStatus::Ok : UcGscStatus::ProxyProtocol;
    }
    // Step 4: GSC to CSME.
    const bool fits = h.length <= message.size() - kProxyHeaderBytes;
    const bool good = h.source == kProxyAddressGsc && h.destination == kProxyAddressCsme && h.type != kProxyInvalid &&
                      !(h.type == kProxyPayload && h.length == 0) && fits;
    if (!good) [[unlikely]] return UcGscStatus::ProxyProtocol;
    const uint32_t forward = kProxyHeaderBytes + h.length;
    (void)csme_out_.writable_view().copy_from(message.first(forward));
    if (!csme.send(csme_out_.view().first(forward))) [[unlikely]] return UcGscStatus::CsmeError;
    uint32_t received = 0;
    if (!csme.receive(csme_in_.writable_view(), &received) || received > kProxyBufferBytes) [[unlikely]] return UcGscStatus::CsmeError;
    const ConstByteView answer = csme_in_.view().first(received);
    if (received < kProxyHeaderBytes) [[unlikely]] return UcGscStatus::ProxyProtocol;
    const ProxyHeader a = read_proxy_header(answer);
    if (a.source != kProxyAddressCsme || a.destination != kProxyAddressGsc || a.length > received - kProxyHeaderBytes ||
        received > kProxyBufferBytes - kGscHeaderBytes) [[unlikely]] {
      return UcGscStatus::ProxyProtocol;
    }
    // Step 5: CSME's reply, wrapped in a new GSC header.
    ByteWriter writer(to_gsc);
    uc_gsc_write_header(writer, kGscClientProxy, 0, 0, kGscHeaderBytes + received);
    writer.bytes(answer);
    in_bytes = static_cast<uint32_t>(writer.position());
  }
  return UcGscStatus::ProxyProtocol;
}

UcGscStatus UcGsc::proxy_exchange(IUcCsmeProxy& csme) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  if (!firmware_running()) [[unlikely]] return UcGscStatus::NotLoaded;
  kernel::ScopedMutex guard(proxy_mutex_);
  return exchange_locked(csme);
}

UcGscStatus UcGsc::start_proxy(IUcCsmeProxy& csme) {
  if (kind_ != UcGscKind::DriverLoaded) [[unlikely]] return UcGscStatus::NotSupported;
  if (!firmware_running()) [[unlikely]] return UcGscStatus::NotLoaded;
  kernel::ScopedMutex guard(proxy_mutex_);
  heci_csr_write(bases_.heci2, kCsrIe);
  const UcGscStatus status = exchange_locked(csme);
  if (status != UcGscStatus::Ok) [[unlikely]] return status;
  if (!wait_fwsts(bases_.heci1, reg::kHeciFwsts1, kStateMask, kHeciFwsts1StateNormal, kGscProxyStateTimeoutUs)) [[unlikely]] {
    return UcGscStatus::ProxyTimeout;
  }
  set_state(UcGscState::Running);
  if (firmware_ && firmware_->state() == UcFirmwareState::Transferred) (void)firmware_->mark_running();
  return UcGscStatus::Ok;
}

void UcGsc::enable_interrupts(uint16_t engine_bits) {
  if (kind_ == UcGscKind::DriverLoaded) {
    const uint32_t gsc = uint32_t{engine_bits} | kGscErComplete;
    gt_.write32(reg::kGunitGscIntrEnable, gsc | kGscIrqHeci2);
    gt_.write32(reg::kGunitGscIntrMask, ~gsc);
    gt_.write32(reg::kHeci2RsvdIntrMask, ~(kGscIrqHeci2 << 16));
  } else if (kind_ == UcGscKind::HeciGscfi) {
    gt_.write32(reg::kGunitGscIntrEnable, kGscIrqHeci2);
    gt_.write32(reg::kGunitGscIntrMask, ~kGscIrqHeci2);
  }
}

void UcGsc::disable_interrupts() {
  if (kind_ == UcGscKind::None) return;
  gt_.write32(reg::kGunitGscIntrEnable, 0);
  gt_.write32(reg::kGunitGscIntrMask, ~0u);
  if (kind_ == UcGscKind::DriverLoaded) gt_.write32(reg::kHeci2RsvdIntrMask, ~0u);
}

void UcGsc::prepare_engine_reset() {
  if (kind_ != UcGscKind::DriverLoaded || !uc_wa_14015076503(platform_) || !firmware_running()) return;
  (void)gt_.update32(bases_.heci2 + reg::kHeciHGs1, 1u << 0, 1u << 0);   // ER_PREP
  heci_csr_write(bases_.heci2, kCsrIg);
  time_.delay_us(kGscErPrepWaitUs);
}

bool UcGsc::finish_engine_reset() {
  if (kind_ != UcGscKind::DriverLoaded) return true;
  if (uc_wa_14015076503(platform_)) (void)gt_.update32(bases_.heci2 + reg::kHeciHGs1, 1u << 0, 0);
  if ((gt_.read32(reg::kGsciTimerStatus) & 3) == kGsciTimerExpired) [[unlikely]] {
    // Dead until a bus reset; it still holds the load buffer, so needs_flr() stays as it was.
    set_state(UcGscState::NotLoaded);
    if (firmware_) {
      firmware_->guc_was_reset();
      (void)firmware_->mark_load_failed();
    }
    return false;
  }
  return true;
}

}  // namespace hardware::intel_uc
