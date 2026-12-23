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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLateBind.hpp"

namespace hardware::intel_uc {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

void append_text(UcLateBindName* name, StringView text) {
  for (uint64_t i = 0; i < text.size() && name->length < sizeof(name->text) - 1; ++i) name->text[name->length++] = text[i];
}
void append_hex4(UcLateBindName* name, uint16_t value) {
  for (int shift = 12; shift >= 0; shift -= 4) {
    if (name->length < sizeof(name->text) - 1) name->text[name->length++] = kHexDigits[(value >> shift) & 0xF];
  }
}

}  // namespace

bool uc_late_bind_file_name(UcLateBindType type, uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device, UcLateBindName* out) {
  if (type != UcLateBindType::FanControl) [[unlikely]] return false;
  *out = UcLateBindName();
  append_text(out, "xe/fan_control_8086_");
  append_hex4(out, device);
  append_text(out, "_");
  append_hex4(out, subsystem_vendor);
  append_text(out, "_");
  append_hex4(out, subsystem_device);
  append_text(out, ".bin");
  return true;
}

UcImageError uc_parse_late_bind(ConstByteView file, UcLateBindImage* out) {
  ByteReader header(file);
  const uint32_t marker = header.le32();
  const uint32_t entries = header.le32();
  (void)header.u8();   // header_version
  (void)header.u8();   // entry_version
  const uint32_t header_length = header.u8();
  if (!header.ok() || file.size() < kFptHeaderBytes) [[unlikely]] return UcImageError::Truncated;
  if (marker != kFptMarker || header_length < kFptHeaderBytes) [[unlikely]] return UcImageError::BadLayout;
  if (uint64_t{header_length} + uint64_t{entries} * kFptEntryBytes > file.size()) [[unlikely]] return UcImageError::Truncated;
  for (uint32_t i = 0; i < entries; ++i) {
    const ConstByteView entry = file.subview(uint64_t{header_length} + uint64_t{i} * kFptEntryBytes, kFptEntryBytes);
    if (entry[0] != 'L' || entry[1] != 'T' || entry[2] != 'E' || entry[3] != 'S') continue;
    ByteReader fields(entry.subview(8));
    const uint32_t offset = fields.le32();
    const uint32_t length = fields.le32();
    // The partition, from the start of the file, must lie inside it.
    if (uint64_t{offset} + length > file.size() || length == 0) [[unlikely]] return UcImageError::Truncated;
    const ConstByteView partition = file.subview(offset, length);
    UcCpd cpd;
    UcImageError error = cpd.open(partition, 0);
    if (error != UcImageError::None) [[unlikely]] return error;
    UcCpdEntry manifest_entry;
    error = cpd.find("LTES.man", &manifest_entry);
    if (error != UcImageError::None) [[unlikely]] return error;
    UcManifest manifest;
    error = uc_parse_manifest(cpd, manifest_entry, &manifest);
    if (error != UcImageError::None) [[unlikely]] return error;
    out->version = manifest.version;
    out->ltes_offset = offset;
    out->ltes_size = length;
    return UcImageError::None;
  }
  return UcImageError::MissingPartition;
}

const char* uc_late_bind_status_name(uint32_t status) {
  if (status & (1u << 31)) return "IP-specific error";
  switch (status) {
    case 0: return "success";
    case 1: return "4ID mismatch";
    case 2: return "ARB failure";
    case 3: return "general error";
    case 4: return "invalid parameters";
    case 5: return "invalid signature";
    case 6: return "invalid payload";
    case 7: return "timeout";
    case 8: return "buffer too small";
    case 9: return "internal error";
    case 10: return "invalid FPT table";
    case 11: return "signed payload verification failed";
    case 12: return "signed payload CPD error";
    case 13: return "signed payload version mismatch";
    case 14: return "signed payload manifest error";
    case 15: return "signed payload hash error";
    case 16: return "signed payload binding type error";
    case 17: return "signed payload SVN error";
    case 18: return "destination mailbox failure";
    case 19: return "missing loading patch";
    case 20: return "invalid command";
    case 21: return "invalid HECI header";
    default: return "unknown";
  }
}

const char* uc_late_bind_status_name(UcLateBindStatus status) {
  switch (status) {
    case UcLateBindStatus::Ok: return "ok";
    case UcLateBindStatus::NotApplicable: return "no fans";
    case UcLateBindStatus::NoFile: return "no file";
    case UcLateBindStatus::TooLarge: return "file larger than 4 KiB";
    case UcLateBindStatus::BadImage: return "bad image";
    case UcLateBindStatus::OutOfMemory: return "out of memory";
    case UcLateBindStatus::NotLoaded: return "nothing to push";
    case UcLateBindStatus::Unavailable: return "mei component not bound";
    case UcLateBindStatus::Busy: return "still busy";
    case UcLateBindStatus::TransportError: return "transport error";
    case UcLateBindStatus::BadReply: return "bad reply";
    case UcLateBindStatus::FirmwareStatus: return "firmware error";
    case UcLateBindStatus::MtuTooSmall: return "client MTU too small";
  }
  return "?";
}

bool uc_late_bind_write_v1(ByteWriter& out, UcLateBindType type, uint32_t flags, ConstByteView payload) {
  if (payload.size() > 0xFFFFFFFFu) [[unlikely]] return false;
  out.u8(kMkhiGroupLateBind);
  out.u8(kMkhiCommandLateBind);
  out.u8(0);
  out.u8(0);
  out.le32(static_cast<uint32_t>(type));
  out.le32(flags);
  out.le32(0);
  out.le32(0);
  out.le32(static_cast<uint32_t>(payload.size()));
  out.bytes(payload);
  return out.ok();
}

bool uc_late_bind_write_v2(ByteWriter& out, UcLateBindType type, uint32_t flags, uint32_t total_size, ConstByteView chunk) {
  out.le32(kLateBind2Command);
  out.u8(0);   // header flags
  out.zeros(3);
  out.le32(static_cast<uint32_t>(type));
  out.le32(flags);
  out.le32(0);
  out.le32(total_size);
  out.le32(static_cast<uint32_t>(chunk.size()));
  out.bytes(chunk);
  return out.ok();
}

bool uc_late_bind_read_v1(ConstByteView reply, uint8_t* mkhi_result, uint32_t* status) {
  ByteReader reader(reply);
  const uint8_t group = reader.u8();
  const uint8_t command = reader.u8();
  (void)reader.u8();
  const uint8_t result = reader.u8();
  if (!reader.ok() || group != kMkhiGroupLateBind || command != kMkhiReplyLateBind) [[unlikely]] return false;
  *mkhi_result = result;
  if (result != 0) return true;   // the header alone may come back
  (void)reader.le32();            // type
  (void)reader.le32();
  (void)reader.le32();
  const uint32_t value = reader.le32();
  if (!reader.ok()) [[unlikely]] return false;
  *status = value;
  return true;
}

bool uc_late_bind_read_v2(ConstByteView reply, uint32_t* status) {
  ByteReader reader(reply);
  const uint32_t command = reader.le32();
  const uint8_t flags = reader.u8();
  (void)reader.skip(3);
  const uint32_t value = reader.le32();
  if (!reader.ok() || command != kLateBind2Command || (flags & kLateBind2FlagResponse) == 0) [[unlikely]] return false;
  if (value == 0 && reply.size() < kLateBind2ReplyBytes) [[unlikely]] return false;
  *status = value;
  return true;
}

UcLateBind::UcLateBind(allocators::IAllocator& allocator) : payload_(allocator), message_(allocator), reply_(allocator) {}

UcLateBindStatus UcLateBind::load_fan_control(driver::IFirmwareSource& source, IUcPcodeMailbox& pcode, uint16_t device, uint16_t subsystem_vendor,
                                              uint16_t subsystem_device) {
  kernel::ScopedMutex guard(mutex_);
  payload_.clear();
  failed_ = false;
  image_error_ = UcImageError::None;
  // Step 1: only when the power controller reports fans.
  uint32_t fans = 0;
  if (!pcode.read(kPcodeFanSpeedControl, kPcodeFanReadCount, 0, &fans) || fans == 0) {
    fans_ = 0;
    return UcLateBindStatus::NotApplicable;
  }
  fans_ = fans;
  // Step 2.
  UcLateBindName name;
  if (!uc_late_bind_file_name(UcLateBindType::FanControl, device, subsystem_vendor, subsystem_device, &name)) [[unlikely]] {
    return UcLateBindStatus::NotApplicable;
  }
  if (!source.read(name.view(), payload_)) {
    payload_.clear();
    return UcLateBindStatus::NoFile;   // a missing file is normal
  }
  // Steps 3 and 4.
  if (payload_.size() > kLateBindMaxFileBytes) [[unlikely]] {
    payload_.clear();
    return UcLateBindStatus::TooLarge;
  }
  UcLateBindImage image;
  image_error_ = uc_parse_late_bind(payload_.view(), &image);
  if (image_error_ != UcImageError::None) [[unlikely]] {
    payload_.clear();
    return UcLateBindStatus::BadImage;
  }
  image_ = image;
  type_ = UcLateBindType::FanControl;
  flags_ = 0;
  return UcLateBindStatus::Ok;
}

UcLateBindStatus UcLateBind::exchange(IUcLateBindMei& mei, UcMeiClient client, ConstByteView request, uint32_t* received) {
  const UcMeiResult sent = mei.send(client, request, kLateBindIoTimeoutUs);
  if (sent == UcMeiResult::Busy) return UcLateBindStatus::Busy;
  if (sent != UcMeiResult::Ok) [[unlikely]] return UcLateBindStatus::TransportError;
  const UcMeiResult got = mei.receive(client, reply_.writable_view(), received, kLateBindIoTimeoutUs);
  if (got == UcMeiResult::Busy) return UcLateBindStatus::Busy;
  if (got != UcMeiResult::Ok || *received > reply_.size()) [[unlikely]] return UcLateBindStatus::TransportError;
  return UcLateBindStatus::Ok;
}

UcLateBindStatus UcLateBind::push_v1(IUcLateBindMei& mei) {
  const uint64_t size = kLateBind1RequestHeaderBytes + payload_.size();
  if (size > mei.mtu(UcMeiClient::Mkhi)) [[unlikely]] return UcLateBindStatus::MtuTooSmall;
  message_.clear();
  if (!message_.put_zeros(size)) [[unlikely]] return UcLateBindStatus::OutOfMemory;
  ByteWriter writer(message_.writable_view());
  if (!uc_late_bind_write_v1(writer, type_, flags_, payload_.view())) [[unlikely]] return UcLateBindStatus::OutOfMemory;
  uint32_t received = 0;
  const UcLateBindStatus status = exchange(mei, UcMeiClient::Mkhi, message_.view(), &received);
  if (status != UcLateBindStatus::Ok) [[unlikely]] return status;
  uint8_t result = 0;
  uint32_t firmware = 0;
  if (!uc_late_bind_read_v1(reply_.view().first(received), &result, &firmware)) [[unlikely]] return UcLateBindStatus::BadReply;
  firmware_status_ = result != 0 ? result : firmware;
  return firmware_status_ == 0 ? UcLateBindStatus::Ok : UcLateBindStatus::FirmwareStatus;
}

UcLateBindStatus UcLateBind::push_v2(IUcLateBindMei& mei) {
  const uint32_t mtu = mei.mtu(UcMeiClient::LateBinding);
  if (mtu <= kLateBind2RequestHeaderBytes) [[unlikely]] return UcLateBindStatus::MtuTooSmall;
  const uint64_t chunk_max = mtu - kLateBind2RequestHeaderBytes;
  const ConstByteView payload = payload_.view();
  const uint32_t total = static_cast<uint32_t>(payload.size());
  uint64_t sent = 0;
  // Each chunk is answered before the next goes out; the first carries bit 1, the last bit 2 (one chunk: both).
  do {
    const uint64_t chunk = payload.size() - sent < chunk_max ? payload.size() - sent : chunk_max;
    uint32_t flags = flags_;
    flags |= sent == 0 ? kLateBindFlagFirstChunk : 0;
    flags |= sent + chunk == payload.size() ? kLateBindFlagLastChunk : 0;
    message_.clear();
    if (!message_.put_zeros(kLateBind2RequestHeaderBytes + chunk)) [[unlikely]] return UcLateBindStatus::OutOfMemory;
    ByteWriter writer(message_.writable_view());
    if (!uc_late_bind_write_v2(writer, type_, flags, total, payload.subview(sent, chunk))) [[unlikely]] return UcLateBindStatus::OutOfMemory;
    uint32_t received = 0;
    const UcLateBindStatus status = exchange(mei, UcMeiClient::LateBinding, message_.view(), &received);
    if (status != UcLateBindStatus::Ok) [[unlikely]] return status;
    uint32_t firmware = 0;
    if (!uc_late_bind_read_v2(reply_.view().first(received), &firmware)) [[unlikely]] return UcLateBindStatus::BadReply;
    firmware_status_ = firmware;
    if (firmware != 0) [[unlikely]] return UcLateBindStatus::FirmwareStatus;
    sent += chunk;
  } while (sent < payload.size());
  return UcLateBindStatus::Ok;
}

UcLateBindStatus UcLateBind::push_once(IUcLateBindMei& mei) {
  if (reply_.size() < kLateBind2ReplyBytes) {
    reply_.clear();
    if (!reply_.put_zeros(64)) [[unlikely]] return UcLateBindStatus::OutOfMemory;
  }
  return mei.has_client(UcMeiClient::LateBinding) ? push_v2(mei) : push_v1(mei);
}

UcLateBindStatus UcLateBind::push(IUcLateBindMei& mei, driver::ITimeSource& time) {
  kernel::ScopedMutex guard(mutex_);
  if (payload_.size() == 0 || failed_) [[unlikely]] return UcLateBindStatus::NotLoaded;
  if (!driver::IRegisterSpace::poll(time, kLateBindBindTimeoutUs, kLateBindBindPollUs, [&] { return mei.bound(); })) [[unlikely]] {
    failed_ = true;
    return UcLateBindStatus::Unavailable;
  }
  UcLateBindStatus status = UcLateBindStatus::Busy;
  for (uint32_t attempt = 0; attempt < kLateBindBusyAttempts; ++attempt) {
    if (attempt != 0) time.delay_us(kLateBindBusyDelayUs);
    status = push_once(mei);
    if (status != UcLateBindStatus::Busy) break;
  }
  // Anything but success gives up for this boot.
  if (status != UcLateBindStatus::Ok) [[unlikely]] failed_ = true;
  return status;
}

}  // namespace hardware::intel_uc
