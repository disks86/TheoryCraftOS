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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSysctrl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t kResponseBit = 1u << 15;

// Record details (4.4).
constexpr uint32_t kComputeTypeShift = 25, kComputeTypeMask = 0x3, kComputeGlobalUncorrectable = 2;
constexpr uint32_t kSocSourceCsc = 1u << 0, kSocSourceIeh = 1u << 1, kIehPmuError = 1u << 1;
constexpr uint32_t kMemoryDoubleBit = 1u << 1, kMemoryPoison = 1u << 2, kMemoryParity = 1u << 5;

uint32_t le32_at(ConstByteView bytes, uint64_t offset) {
  ByteReader reader(bytes);
  if (!reader.seek(offset)) [[unlikely]] return 0;
  return reader.le32();
}

UcRasErrorClass request_class(UcRasSeverity severity, UcRasComponent component) {
  UcRasErrorClass c;
  c.severity = severity;
  c.component = component;
  return c;
}

}  // namespace

const char* uc_sysctrl_status_name(UcSysctrlStatus status) {
  switch (status) {
    case UcSysctrlStatus::Ok: return "ok";
    case UcSysctrlStatus::NotSupported: return "no system controller";
    case UcSysctrlStatus::NotMapped: return "mailbox not mapped";
    case UcSysctrlStatus::TooLarge: return "message larger than 64 frames";
    case UcSysctrlStatus::BusyTimeout: return "run/busy did not clear";
    case UcSysctrlStatus::ResponseTimeout: return "no response";
    case UcSysctrlStatus::BadFrame: return "bad frame index";
    case UcSysctrlStatus::BadResponse: return "not the response to the request";
    case UcSysctrlStatus::Result: return "controller reported an error";
    case UcSysctrlStatus::BadLength: return "wrong reply length";
    case UcSysctrlStatus::BadPayload: return "reply field out of range";
    case UcSysctrlStatus::CommandStatus: return "command failed";
  }
  return "?";
}

bool uc_has_sysctrl(const UcPlatform& platform) { return platform.platform == UcPlatformId::CrescentIsland && !platform.virtual_function; }

void uc_ras_write_class(ByteWriter& out, const UcRasErrorClass& c) {
  out.u8(static_cast<uint8_t>(c.severity));
  out.u8(static_cast<uint8_t>(c.component));
  out.u8(c.tile);
  out.le32(c.instance);
  out.le32(c.cause);
  out.u8(0);
}

bool uc_ras_read_class(ByteReader& in, bool validate, UcRasErrorClass* out) {
  const uint8_t severity = in.u8();
  const uint8_t component = in.u8();
  const uint8_t tile = in.u8();
  const uint32_t instance = in.le32();
  const uint32_t cause = in.le32();
  (void)in.u8();
  if (!in.ok()) [[unlikely]] return false;
  if (validate && (uint32_t(severity - 1) >= 3 || uint32_t(component - 1) >= 6)) [[unlikely]] return false;
  out->severity = static_cast<UcRasSeverity>(severity);
  out->component = static_cast<UcRasComponent>(component);
  out->tile = tile;
  out->instance = instance;
  out->cause = cause;
  return true;
}

bool uc_ras_parse_soc_errors(ConstByteView reply, UcRasSocErrors* out) {
  if (reply.size() != kRasSocErrorReplyBytes) [[unlikely]] return false;
  ByteReader reader(reply);
  UcRasSocErrors result;
  result.count = reader.u8();
  result.more_pending = reader.u8() != 0;
  if (result.count > kRasMaxRecords) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRasMaxRecords; ++i) {
    UcRasRecord& record = result.records[i];
    record.value = reader.le32();
    // Only the returned records must carry a valid class.
    if (!uc_ras_read_class(reader, i < result.count, &record.error_class)) [[unlikely]] return false;
    record.timestamp = reader.le64();
    for (uint32_t& detail : record.details) detail = reader.le32();
  }
  if (!reader.ok() || !reader.at_end()) [[unlikely]] return false;
  *out = result;
  return true;
}

bool uc_sysctrl_parse_event(ConstByteView reply, UcSysctrlEvent* out) {
  if (reply.size() != kRasPendingEventReplyBytes) [[unlikely]] return false;
  ByteReader reader(reply);
  UcSysctrlEvent event;
  event.still_pending = reader.le32();
  event.type = reader.le32();
  event.timestamp = reader.le64();
  event.extended = (reader.le32() & 1) != 0;
  if (event.type == kRasEventThresholdCrossed) {
    event.counters = reader.le32();
    if (event.counters == 0 || event.counters > kRasMaxEventCounters) [[unlikely]] return false;
    for (uint32_t i = 0; i < event.counters; ++i) {
      if (!uc_ras_read_class(reader, true, &event.classes[i])) [[unlikely]] return false;
    }
  }
  if (!reader.ok()) [[unlikely]] return false;
  *out = event;
  return true;
}

UcRasAction uc_ras_record_action(const UcRasRecord& record) {
  switch (record.error_class.component) {
    case UcRasComponent::CoreCompute:
      // Global uncorrectable needs a device reset; anything else the GuC already handled with an engine reset.
      return ((record.details[0] >> kComputeTypeShift) & kComputeTypeMask) == kComputeGlobalUncorrectable ? UcRasAction::Reset : UcRasAction::None;
    case UcRasComponent::SocInternal:
      if ((record.details[0] & kSocSourceCsc) && record.details[2] != 0) return UcRasAction::Survivability;
      if ((record.details[0] & kSocSourceIeh) && (record.details[2] & kIehPmuError)) return UcRasAction::Wedge;
      return UcRasAction::Reset;
    case UcRasComponent::DeviceMemory: {
      const uint32_t category = record.details[0] & 0xFF;
      if (category & kMemoryDoubleBit) return UcRasAction::Reset;
      return (category & (kMemoryPoison | kMemoryParity)) ? UcRasAction::None : UcRasAction::Reset;
    }
    default: return UcRasAction::Reset;
  }
}

UcSysctrl::UcSysctrl(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const UcPlatform& platform)
    : bar0_(bar0), time_(time), present_(uc_has_sysctrl(platform)) {}

UcSysctrlStatus UcSysctrl::map() {
  if (!present_) [[unlikely]] return UcSysctrlStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  (void)bar0_.update32(kSgRemapIndex1, kSgRemapSysctrlMask, kSgRemapSysctrlIndex << kSgRemapSysctrlShift);
  mapped_ = true;
  return UcSysctrlStatus::Ok;
}

void UcSysctrl::unmap() {
  if (!present_) return;
  kernel::ScopedMutex guard(mutex_);
  (void)bar0_.update32(kSgRemapIndex1, kSgRemapSysctrlMask, 0);
  mapped_ = false;
}

uint8_t UcSysctrl::last_result() {
  kernel::ScopedMutex guard(mutex_);
  return last_result_;
}

uint32_t UcSysctrl::last_ras_status() {
  kernel::ScopedMutex guard(mutex_);
  return last_ras_status_;
}

bool UcSysctrl::wait_ctrl(uint32_t mask, uint32_t value) { return bar0_.poll32(kSysctrlMbCtrl, mask, value, time_, kSysctrlTimeoutUs, kSysctrlPollUs); }

UcSysctrlStatus UcSysctrl::exchange_locked(uint8_t group, uint8_t command, ConstByteView data, ByteView reply, uint32_t* reply_bytes) {
  if (!present_) [[unlikely]] return UcSysctrlStatus::NotSupported;
  if (!mapped_) [[unlikely]] return UcSysctrlStatus::NotMapped;
  if (command > 0x7F || data.size() > kSysctrlMaxMessageBytes - kSysctrlHeaderBytes) [[unlikely]] return UcSysctrlStatus::TooLarge;
  const uint32_t size = kSysctrlHeaderBytes + static_cast<uint32_t>(data.size());
  const uint32_t frames = (size + kSysctrlFrameBytes - 1) / kSysctrlFrameBytes;
  const ByteView message(message_);
  ByteWriter writer(message);
  writer.le32(uc_sysctrl_request_header(group, command));
  writer.bytes(data);
  message.subview(size, frames * kSysctrlFrameBytes - size).fill(0);
  // Step 1.
  if (!wait_ctrl(kMbCtrlRunBusy, 0)) [[unlikely]] return UcSysctrlStatus::BusyTimeout;
  const uint32_t phase = (bar0_.read32(kSysctrlMbCtrl) & kMbCtrlPhase) ^ kMbCtrlPhase;
  // Step 2.
  for (uint32_t frame = 0; frame < frames; ++frame) {
    for (uint32_t d = 0; d < 4; ++d) bar0_.write32(kSysctrlMbData0 + 4 * d, le32_at(ConstByteView(message), frame * kSysctrlFrameBytes + 4 * d));
    bar0_.write32(kSysctrlMbCtrl, kMbCtrlRunBusy | frame << kMbCtrlFrameShift | (frames - 1) << kMbCtrlLastFrameShift | kMbCtrlCommand | phase);
    if (!wait_ctrl(kMbCtrlRunBusy, 0)) [[unlikely]] return UcSysctrlStatus::BusyTimeout;
  }
  // Step 3.
  const ByteView response(response_);
  uint32_t expected = 0, last = 0;
  for (;;) {
    if (!wait_ctrl(kMbCtrlResponseReady, kMbCtrlResponseReady)) [[unlikely]] return UcSysctrlStatus::ResponseTimeout;
    const uint32_t ctrl = bar0_.read32(kSysctrlMbCtrl);
    const uint32_t current = (ctrl >> kMbCtrlFrameShift) & kMbCtrlFrameMask;
    const uint32_t frame_last = (ctrl >> kMbCtrlLastFrameShift) & kMbCtrlFrameMask;
    if (current != expected || current > frame_last || (expected != 0 && frame_last != last)) [[unlikely]] return UcSysctrlStatus::BadFrame;
    last = frame_last;
    ByteWriter frame(response.subview(current * kSysctrlFrameBytes, kSysctrlFrameBytes));
    for (uint32_t d = 0; d < 4; ++d) frame.le32(bar0_.read32(kSysctrlMbData0 + 4 * d));
    (void)bar0_.update32(kSysctrlMbCtrl, kMbCtrlResponseReady, 0);
    if (current == last) break;
    ++expected;
  }
  // Step 4.
  const uint32_t received = (last + 1) * kSysctrlFrameBytes;
  const uint32_t header = le32_at(ConstByteView(response), 0);
  if ((header & kResponseBit) == 0 || (header & 0xFF) != group || ((header >> 8) & 0x7F) != command) [[unlikely]] return UcSysctrlStatus::BadResponse;
  last_result_ = static_cast<uint8_t>(header >> 24);
  if (last_result_ != 0) [[unlikely]] return UcSysctrlStatus::Result;
  const uint32_t payload = received - kSysctrlHeaderBytes;
  const uint32_t copied = payload < reply.size() ? payload : static_cast<uint32_t>(reply.size());
  (void)reply.first(copied).copy_from(ConstByteView(response).subview(kSysctrlHeaderBytes, copied));
  *reply_bytes = copied;
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::exchange(uint8_t group, uint8_t command, ConstByteView data, ByteView reply, uint32_t* reply_bytes) {
  kernel::ScopedMutex guard(mutex_);
  return exchange_locked(group, command, data, reply, reply_bytes);
}

UcSysctrlStatus UcSysctrl::ras_call(uint8_t command, ConstByteView data, uint32_t expected, ConstByteView* reply) {
  uint32_t received = 0;
  const ByteView buffer = ByteView(reply_).first(expected);
  const UcSysctrlStatus status = exchange_locked(kSysctrlGroupGfsp, command, data, buffer, &received);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  // xe checks every reply's exact length (4.4): fewer frames than the reply needs is an error.
  if (received != expected) [[unlikely]] return UcSysctrlStatus::BadLength;
  *reply = ConstByteView(buffer);
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::application_status(uint8_t application, uint32_t* flags) {
  kernel::ScopedMutex guard(mutex_);
  const uint8_t request[1] = {application};
  uint32_t received = 0;
  const ByteView buffer = ByteView(reply_).first(4);
  const UcSysctrlStatus status = exchange_locked(kSysctrlGroupCore, kSysctrlCmdAppStatus, ConstByteView(request), buffer, &received);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  if (received != 4) [[unlikely]] return UcSysctrlStatus::BadLength;
  *flags = le32_at(ConstByteView(buffer), 0);
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::get_soc_errors(UcRasSocErrors* out) {
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasGetSocError, ConstByteView(), kRasSocErrorReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  return uc_ras_parse_soc_errors(reply, out) ? UcSysctrlStatus::Ok : UcSysctrlStatus::BadPayload;
}

UcSysctrlStatus UcSysctrl::get_counter(UcRasSeverity severity, UcRasComponent component, UcRasCounter* out) {
  kernel::ScopedMutex guard(mutex_);
  uint8_t request[16];
  ByteWriter writer{ByteView(request)};
  uc_ras_write_class(writer, request_class(severity, component));
  writer.le32(0);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasGetCounter, ConstByteView(request), kRasCounterReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  ByteReader reader(reply);
  UcRasCounter counter;
  if (!uc_ras_read_class(reader, true, &counter.error_class)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  counter.value = reader.le32();
  counter.timestamp = reader.le64();
  counter.threshold = reader.le32();
  *out = counter;
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::clear_counter(UcRasSeverity severity, UcRasComponent component, uint64_t* timestamp) {
  kernel::ScopedMutex guard(mutex_);
  uint8_t request[16];
  ByteWriter writer{ByteView(request)};
  uc_ras_write_class(writer, request_class(severity, component));
  writer.le32(0);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasClearCounter, ConstByteView(request), kRasClearReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  ByteReader reader(reply);
  UcRasErrorClass c;
  if (!uc_ras_read_class(reader, true, &c)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  (void)reader.le32();
  const uint64_t when = reader.le64();
  last_ras_status_ = reader.le32();
  if (last_ras_status_ != 0) [[unlikely]] return UcSysctrlStatus::CommandStatus;
  *timestamp = when;
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::get_threshold(UcRasSeverity severity, UcRasComponent component, uint32_t* threshold) {
  kernel::ScopedMutex guard(mutex_);
  uint8_t request[16];
  ByteWriter writer{ByteView(request)};
  uc_ras_write_class(writer, request_class(severity, component));
  writer.le32(0);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasGetThreshold, ConstByteView(request), kRasThresholdReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  ByteReader reader(reply);
  UcRasErrorClass c;
  if (!uc_ras_read_class(reader, true, &c)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  *threshold = reader.le32();
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::set_threshold(UcRasSeverity severity, UcRasComponent component, uint32_t threshold, uint32_t* applied) {
  kernel::ScopedMutex guard(mutex_);
  uint8_t request[20];
  ByteWriter writer{ByteView(request)};
  uc_ras_write_class(writer, request_class(severity, component));
  writer.le32(threshold);
  writer.le32(0);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasSetThreshold, ConstByteView(request), kRasSetThresholdReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  ByteReader reader(reply);
  UcRasErrorClass c;
  if (!uc_ras_read_class(reader, true, &c)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  (void)reader.le32();
  const uint32_t value = reader.le32();
  last_ras_status_ = reader.le32();
  if (last_ras_status_ != 0) [[unlikely]] return UcSysctrlStatus::CommandStatus;
  *applied = value;
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::get_health(UcRasHealth* health) {
  kernel::ScopedMutex guard(mutex_);
  const uint8_t request[8] = {};
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasGetHealth, ConstByteView(request), kRasGetHealthReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  if (reply[0] > static_cast<uint8_t>(UcRasHealth::Critical)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  *health = static_cast<UcRasHealth>(reply[0]);
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::set_health(UcRasHealth health, UcRasHealth* resulting) {
  kernel::ScopedMutex guard(mutex_);
  const uint8_t request[4] = {static_cast<uint8_t>(health), 0, 0, 0};
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasSetHealth, ConstByteView(request), kRasSetHealthReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  last_ras_status_ = le32_at(reply, 0);
  if (last_ras_status_ != 0) [[unlikely]] return UcSysctrlStatus::CommandStatus;
  if (reply[4] > static_cast<uint8_t>(UcRasHealth::Critical)) [[unlikely]] return UcSysctrlStatus::BadPayload;
  *resulting = static_cast<UcRasHealth>(reply[4]);
  return UcSysctrlStatus::Ok;
}

UcSysctrlStatus UcSysctrl::get_pending_event(uint32_t msix_vector, uint8_t function, UcSysctrlEvent* out) {
  kernel::ScopedMutex guard(mutex_);
  uint8_t request[16];
  ByteWriter writer{ByteView(request)};
  writer.le32(msix_vector);
  writer.le32(function);
  writer.le32(0);
  writer.le32(0);
  ConstByteView reply;
  const UcSysctrlStatus status = ras_call(kRasGetPendingEvent, ConstByteView(request), kRasPendingEventReplyBytes, &reply);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
  return uc_sysctrl_parse_event(reply, out) ? UcSysctrlStatus::Ok : UcSysctrlStatus::BadPayload;
}

UcSysctrlStatus UcSysctrl::drain_events(uint32_t msix_vector, uint8_t function, ArrayView<UcSysctrlEvent> events, uint32_t* handled) {
  *handled = 0;
  for (uint32_t i = 0; i < kSysctrlMaxEventsPerInterrupt; ++i) {
    UcSysctrlEvent event;
    const UcSysctrlStatus status = get_pending_event(msix_vector, function, &event);
    if (status != UcSysctrlStatus::Ok) [[unlikely]] return status;
    if (*handled < events.size()) events[*handled] = event;
    ++*handled;
    if (event.still_pending == 0) break;
  }
  return UcSysctrlStatus::Ok;
}

UcRasAction UcSysctrl::process_errors() {
  UcRasAction action = UcRasAction::None;
  for (uint32_t round = 0; round < kRasMaxErrorRounds; ++round) {
    UcRasSocErrors errors;
    if (get_soc_errors(&errors) != UcSysctrlStatus::Ok) [[unlikely]] return action > UcRasAction::Reset ? action : UcRasAction::Reset;
    for (uint32_t i = 0; i < errors.count; ++i) {
      const UcRasAction wanted = uc_ras_record_action(errors.records[i]);
      action = wanted > action ? wanted : action;
    }
    if (!errors.more_pending) return action;
  }
  // Still more after 16 rounds: the controller is failing.
  return action > UcRasAction::Reset ? action : UcRasAction::Reset;
}

bool uc_heci_nvm_writable(driver::IRegisterSpace& regs, const UcPlatform& platform, bool* writable) {
  if (!platform.discrete) [[unlikely]] return false;
  const uint32_t base = uc_heci_bases(platform).heci2;
  if (base == 0) [[unlikely]] return false;
  *writable = (regs.read32(base + reg::kHeciFwsts2) & kHeciFwsts2NvmAccessMode) == 0;
  return true;
}

bool uc_heci_power_gating_blocked(driver::IRegisterSpace& regs, uint32_t heci_base) {
  return (regs.read32(heci_base + reg::kHeciFwsts2) & kHeciFwsts2PowerGatingBlock) != 0;
}

bool uc_heci_d0i3_supported(driver::IRegisterSpace& regs, uint32_t heci_base) {
  return (regs.read32(heci_base + reg::kHeciFwsts1) & kHeciFwsts1D0i3Supported) != 0;
}

uint32_t uc_heci_boot_type(driver::IRegisterSpace& regs, uint32_t heci_base) { return regs.read32(heci_base + reg::kHeciFwsts5) & kHeciFwsts5BootTypeMask; }

bool uc_heci_pxp_mode(driver::IRegisterSpace& regs, uint32_t heci_base) { return uc_heci_boot_type(regs, heci_base) == kHeciBootTypePxp; }

}  // namespace hardware::intel_uc
