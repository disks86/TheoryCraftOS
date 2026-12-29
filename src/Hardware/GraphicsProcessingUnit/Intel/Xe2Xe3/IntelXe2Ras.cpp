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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ras.hpp"

namespace hardware::intel_xe2 {

using intel_uc::UcRasComponent;
using intel_uc::UcRasHealth;
using intel_uc::UcRasSeverity;
using intel_uc::UcSysctrlStatus;

namespace {

constexpr const char* kNodeNames[kRasNodeCount] = {"correctable-errors", "uncorrectable-errors"};
constexpr const char* kErrorNames[kRasErrorCount + 1] = {nullptr, "core-compute", "soc-internal", "device-memory", "pcie", "fabric"};
// Netlink error id (index) to the controller's component, 14.5.5.
constexpr UcRasComponent kControllerComponent[kRasErrorCount + 1] = {UcRasComponent::NotSupported, UcRasComponent::CoreCompute,
                                                                     UcRasComponent::SocInternal, UcRasComponent::DeviceMemory,
                                                                     UcRasComponent::Pcie, UcRasComponent::Fabric};
// The controller's component (index 0-6) to the netlink error id; 0: none (not supported, reserved).
constexpr uint8_t kErrorFromComponent[7] = {0, kRasErrorDeviceMemory, kRasErrorCoreCompute, 0, kRasErrorPcie, kRasErrorFabric,
                                            kRasErrorSocInternal};
constexpr uint32_t kAttributeHeaderBytes = 4;
constexpr uint16_t kAttributeTypeMask = 0x3FFF;   // bits 15:14 are the nested and byte-order flags

uint32_t saturate32(uint64_t value) { return value > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(value); }

uint32_t align4(uint32_t n) { return (n + 3u) & ~3u; }

// One attribute: the header, the payload, zero padding to 4 bytes.
bool put_attribute(ByteWriter& out, uint16_t type, ConstByteView payload, bool terminate) {
  const uint64_t length = kAttributeHeaderBytes + payload.size() + (terminate ? 1u : 0u);
  if (length > 0xFFFFu) [[unlikely]] return false;
  const uint32_t padded = align4(static_cast<uint32_t>(length));
  if (out.space() < padded) [[unlikely]] {
    out.zeros(out.space() + 1);   // marks the writer failed
    return false;
  }
  out.le16(static_cast<uint16_t>(length));
  out.le16(type);
  out.bytes(payload);
  out.zeros(padded - length + (terminate ? 1u : 0u));
  return out.ok();
}

bool put_u32(ByteWriter& out, uint16_t type, uint32_t value) {
  const uint8_t bytes[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16),
                            static_cast<uint8_t>(value >> 24)};
  return put_attribute(out, type, ConstByteView(bytes), false);
}

// A string attribute carries its terminating zero (NLA_NUL_STRING).
bool put_string(ByteWriter& out, uint16_t type, StringView text) { return put_attribute(out, type, text.bytes(), true); }

char hex_digit(uint32_t v) { return "0123456789abcdef"[v & 0xF]; }

void format_address(const Xe2PciAddress& a, char (&out)[kRasDeviceNameBytes]) {
  out[0] = hex_digit(a.domain >> 12);
  out[1] = hex_digit(a.domain >> 8);
  out[2] = hex_digit(a.domain >> 4);
  out[3] = hex_digit(a.domain);
  out[4] = ':';
  out[5] = hex_digit(a.bus >> 4);
  out[6] = hex_digit(a.bus);
  out[7] = ':';
  out[8] = hex_digit(a.slot >> 4);
  out[9] = hex_digit(a.slot);
  out[10] = '.';
  out[11] = hex_digit(a.function);
  out[12] = 0;
}

RasComponent driver_component(uint32_t error_id) {
  return error_id == kRasErrorSocInternal ? RasComponent::SocInternal : RasComponent::CoreCompute;
}
// The Driver backend counts only core compute and SoC internal (14.5.3, 14.5.4); the other three ids read 0.
bool driver_counts(uint32_t error_id) { return error_id == kRasErrorCoreCompute || error_id == kRasErrorSocInternal; }

}  // namespace

const char* ras_node_name(uint32_t node_id) { return node_id < kRasNodeCount ? kNodeNames[node_id] : nullptr; }
const char* ras_error_name(uint32_t error_id) { return error_id - 1u < kRasErrorCount ? kErrorNames[error_id] : nullptr; }

int32_t ras_errno(Xe2RasError error) {
  // Linux errno numbers (identical on x86_64 and aarch64).
  constexpr int32_t kErrno[] = {0, 1, 2, 22, 95, 110, 5, 28, 71};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kErrno) / sizeof(kErrno[0]) ? kErrno[i] : 71;
}

const char* ras_error_text(Xe2RasError error) {
  switch (error) {
    case Xe2RasError::Ok: return "ok";
    case Xe2RasError::NotPermitted: return "not permitted";
    case Xe2RasError::NoEntry: return "no such node";
    case Xe2RasError::InvalidArgument: return "invalid argument";
    case Xe2RasError::NotSupported: return "not supported";
    case Xe2RasError::TimedOut: return "timed out";
    case Xe2RasError::IoError: return "I/O error";
    case Xe2RasError::NoSpace: return "no space";
    case Xe2RasError::Protocol: return "protocol error";
  }
  return "?";
}

Xe2RasError ras_controller_status_error(uint32_t status) {
  constexpr Xe2RasError kStatus[] = {Xe2RasError::Ok, Xe2RasError::InvalidArgument, Xe2RasError::NotSupported, Xe2RasError::TimedOut,
                                     Xe2RasError::IoError, Xe2RasError::NoSpace};
  return status < sizeof(kStatus) / sizeof(kStatus[0]) ? kStatus[status] : Xe2RasError::Protocol;
}

Xe2RasError ras_sysctrl_error(UcSysctrlStatus status, uint32_t ras_status) {
  switch (status) {
    case UcSysctrlStatus::Ok: return Xe2RasError::Ok;
    case UcSysctrlStatus::NotSupported: return Xe2RasError::NotSupported;
    case UcSysctrlStatus::TooLarge: return Xe2RasError::InvalidArgument;
    case UcSysctrlStatus::BusyTimeout:
    case UcSysctrlStatus::ResponseTimeout: return Xe2RasError::TimedOut;
    case UcSysctrlStatus::NotMapped:
    case UcSysctrlStatus::Result:
    case UcSysctrlStatus::BadLength: return Xe2RasError::IoError;   // 14.5.5: a reply of the wrong length is an I/O error
    case UcSysctrlStatus::BadFrame:
    case UcSysctrlStatus::BadResponse:
    case UcSysctrlStatus::BadPayload: return Xe2RasError::Protocol;
    case UcSysctrlStatus::CommandStatus: {
      const Xe2RasError e = ras_controller_status_error(ras_status);
      return e == Xe2RasError::Ok ? Xe2RasError::Protocol : e;   // CommandStatus never carries 0
    }
  }
  return Xe2RasError::Protocol;
}

bool ras_controller_severity(uint32_t node_id, UcRasSeverity* out) {
  if (node_id >= kRasNodeCount) [[unlikely]] return false;
  *out = node_id == kRasNodeCorrectable ? UcRasSeverity::Correctable : UcRasSeverity::Uncorrectable;
  return true;
}

bool ras_controller_component(uint32_t error_id, UcRasComponent* out) {
  if (error_id - 1u >= kRasErrorCount) [[unlikely]] return false;
  *out = kControllerComponent[error_id];
  return true;
}

bool ras_node_from_controller(UcRasSeverity severity, uint32_t* node_id) {
  if (severity == UcRasSeverity::Correctable) {
    *node_id = kRasNodeCorrectable;
    return true;
  }
  if (severity == UcRasSeverity::Uncorrectable) {
    *node_id = kRasNodeUncorrectable;
    return true;
  }
  return false;
}

bool ras_error_from_controller(UcRasComponent component, uint32_t* error_id) {
  const uint32_t c = static_cast<uint32_t>(component);
  if (c >= sizeof(kErrorFromComponent) || kErrorFromComponent[c] == 0) return false;
  *error_id = kErrorFromComponent[c];
  return true;
}

Xe2RasBackend ras_backend(const Xe2Identity& identity, HwErrorMode mode, bool virtual_function) {
  if (virtual_function || !identity.valid()) return Xe2RasBackend::None;
  if (identity.properties().sysctrl_ras_mert) return Xe2RasBackend::Controller;
  return mode == HwErrorMode::Trees ? Xe2RasBackend::Driver : Xe2RasBackend::None;
}

// --- Netlink attributes

bool drm_ras_parse_request(ConstByteView attributes, DrmRasRequest* out) {
  DrmRasRequest request;
  ByteReader reader(attributes);
  while (reader.remaining() > 0) {
    if (reader.remaining() < kAttributeHeaderBytes) [[unlikely]] return false;   // leftover bytes
    const uint16_t length = reader.le16();
    const uint16_t type = reader.le16() & kAttributeTypeMask;
    if (length < kAttributeHeaderBytes || length - kAttributeHeaderBytes > reader.remaining()) [[unlikely]] return false;
    const uint32_t payload = length - kAttributeHeaderBytes;
    if (type != kDrmRasCounterNodeId && type != kDrmRasCounterErrorId && type != kDrmRasCounterErrorThreshold) [[unlikely]] return false;
    if (payload != 4) [[unlikely]] return false;
    const uint32_t value = reader.le32();
    if (type == kDrmRasCounterNodeId) {
      request.has_node_id = true;
      request.node_id = value;
    } else if (type == kDrmRasCounterErrorId) {
      request.has_error_id = true;
      request.error_id = value;
    } else {
      request.has_threshold = true;
      request.threshold = value;
    }
    // A u32 attribute needs no padding.
  }
  if (!reader.ok()) [[unlikely]] return false;
  *out = request;
  return true;
}

bool drm_ras_put_node(ByteWriter& out, StringView device_name, const Xe2RasNode& node) {
  if (node.node_name == nullptr) [[unlikely]] return false;
  return put_u32(out, kDrmRasNodeId, node.node_id) && put_string(out, kDrmRasNodeDeviceName, device_name) &&
         put_string(out, kDrmRasNodeName, StringView(node.node_name)) && put_u32(out, kDrmRasNodeType, node.node_type);
}

bool drm_ras_put_counter(ByteWriter& out, const Xe2RasCounter& counter) {
  if (counter.error_name == nullptr) [[unlikely]] return false;
  return put_u32(out, kDrmRasCounterNodeId, counter.node_id) && put_u32(out, kDrmRasCounterErrorId, counter.error_id) &&
         put_string(out, kDrmRasCounterErrorName, StringView(counter.error_name)) && put_u32(out, kDrmRasCounterErrorValue, counter.value);
}

bool drm_ras_put_threshold(ByteWriter& out, const Xe2RasCounter& counter, uint32_t threshold) {
  if (counter.error_name == nullptr) [[unlikely]] return false;
  return put_u32(out, kDrmRasCounterNodeId, counter.node_id) && put_u32(out, kDrmRasCounterErrorId, counter.error_id) &&
         put_string(out, kDrmRasCounterErrorName, StringView(counter.error_name)) &&
         put_u32(out, kDrmRasCounterErrorThreshold, threshold);
}

bool drm_ras_put_event(ByteWriter& out, StringView device_name, const Xe2RasEvent& event) {
  if (event.node_name == nullptr || event.error_name == nullptr) [[unlikely]] return false;
  return put_string(out, kDrmRasEventDeviceName, device_name) && put_u32(out, kDrmRasEventNodeId, event.node_id) &&
         put_string(out, kDrmRasEventNodeName, StringView(event.node_name)) && put_u32(out, kDrmRasEventErrorId, event.error_id) &&
         put_string(out, kDrmRasEventErrorName, StringView(event.error_name)) && put_u32(out, kDrmRasEventErrorValue, event.value);
}

// --- IntelXe2Ras

IntelXe2Ras::IntelXe2Ras(Xe2RasBackend backend, IntelXe2HwError* counters, intel_uc::UcSysctrl* sysctrl, const Xe2PciAddress& address)
    : backend_(backend == Xe2RasBackend::Driver && counters == nullptr       ? Xe2RasBackend::None
               : backend == Xe2RasBackend::Controller && sysctrl == nullptr ? Xe2RasBackend::None
                                                                            : backend),
      counters_(counters),
      sysctrl_(sysctrl) {
  format_address(address, name_);
}

Xe2RasError IntelXe2Ras::check(bool admin, uint32_t node_id, uint32_t error_id) const {
  if (!admin) [[unlikely]] return Xe2RasError::NotPermitted;
  if (backend_ == Xe2RasBackend::None) [[unlikely]] return Xe2RasError::NotSupported;
  if (node_id >= kRasNodeCount) [[unlikely]] return Xe2RasError::NoEntry;
  if (error_id - 1u >= kRasErrorCount) [[unlikely]] return Xe2RasError::InvalidArgument;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::node(bool admin, uint32_t index, Xe2RasNode* out) const {
  if (!admin) [[unlikely]] return Xe2RasError::NotPermitted;
  if (backend_ == Xe2RasBackend::None) [[unlikely]] return Xe2RasError::NotSupported;
  if (index >= kRasNodeCount) [[unlikely]] return Xe2RasError::NoEntry;
  Xe2RasNode n;
  n.node_id = index;
  n.node_name = kNodeNames[index];
  *out = n;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::read(uint32_t node_id, uint32_t error_id, uint32_t* value) {
  if (backend_ == Xe2RasBackend::Driver) {
    const RasNode node = node_id == kRasNodeCorrectable ? RasNode::Correctable : RasNode::Uncorrectable;
    *value = driver_counts(error_id) ? saturate32(counters_->counter(node, driver_component(error_id))) : 0u;
    return Xe2RasError::Ok;
  }
  UcRasSeverity severity;
  UcRasComponent component;
  if (!ras_controller_severity(node_id, &severity) || !ras_controller_component(error_id, &component)) [[unlikely]]
    return Xe2RasError::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  intel_uc::UcRasCounter counter;
  const UcSysctrlStatus status = sysctrl_->get_counter(severity, component, &counter);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, sysctrl_->last_ras_status());
  *value = counter.value;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::get_counter(bool admin, uint32_t node_id, uint32_t error_id, Xe2RasCounter* out) {
  const Xe2RasError e = check(admin, node_id, error_id);
  if (e != Xe2RasError::Ok) [[unlikely]] return e;
  Xe2RasCounter c;
  c.node_id = node_id;
  c.error_id = error_id;
  c.error_name = kErrorNames[error_id];
  const Xe2RasError r = read(node_id, error_id, &c.value);
  if (r != Xe2RasError::Ok) [[unlikely]] return r;
  *out = c;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::dump_counters(bool admin, uint32_t node_id, ArrayView<Xe2RasCounter> out, uint32_t* count) {
  *count = 0;
  const Xe2RasError e = check(admin, node_id, kRasErrorCoreCompute);
  if (e != Xe2RasError::Ok) [[unlikely]] return e;
  if (out.size() < kRasErrorCount) [[unlikely]] return Xe2RasError::NoSpace;
  for (uint32_t id = 1; id <= kRasErrorCount; ++id) {
    const Xe2RasError r = get_counter(admin, node_id, id, &out[id - 1]);
    if (r != Xe2RasError::Ok) [[unlikely]] return r;
    *count = id;
  }
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::clear_counter(bool admin, uint32_t node_id, uint32_t error_id) {
  const Xe2RasError e = check(admin, node_id, error_id);
  if (e != Xe2RasError::Ok) [[unlikely]] return e;
  if (backend_ == Xe2RasBackend::Driver) {
    // The three ids the driver does not count stay 0.
    if (driver_counts(error_id))
      counters_->clear_counter(node_id == kRasNodeCorrectable ? RasNode::Correctable : RasNode::Uncorrectable, driver_component(error_id));
    return Xe2RasError::Ok;
  }
  UcRasSeverity severity;
  UcRasComponent component;
  if (!ras_controller_severity(node_id, &severity) || !ras_controller_component(error_id, &component)) [[unlikely]]
    return Xe2RasError::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  uint64_t timestamp = 0;
  const UcSysctrlStatus status = sysctrl_->clear_counter(severity, component, &timestamp);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, sysctrl_->last_ras_status());
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::get_threshold(bool admin, uint32_t node_id, uint32_t error_id, uint32_t* threshold) {
  const Xe2RasError e = check(admin, node_id, error_id);
  if (e != Xe2RasError::Ok) [[unlikely]] return e;
  // Thresholds exist only on the controller's correctable node.
  if (backend_ != Xe2RasBackend::Controller || node_id != kRasNodeCorrectable) [[unlikely]] return Xe2RasError::NotSupported;
  UcRasComponent component;
  if (!ras_controller_component(error_id, &component)) [[unlikely]] return Xe2RasError::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  uint32_t value = 0;
  const UcSysctrlStatus status = sysctrl_->get_threshold(UcRasSeverity::Correctable, component, &value);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, sysctrl_->last_ras_status());
  *threshold = value;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::set_threshold(bool admin, uint32_t node_id, uint32_t error_id, uint32_t threshold, uint32_t* applied) {
  const Xe2RasError e = check(admin, node_id, error_id);
  if (e != Xe2RasError::Ok) [[unlikely]] return e;
  if (backend_ != Xe2RasBackend::Controller || node_id != kRasNodeCorrectable) [[unlikely]] return Xe2RasError::NotSupported;
  UcRasComponent component;
  if (!ras_controller_component(error_id, &component)) [[unlikely]] return Xe2RasError::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  uint32_t value = 0;
  const UcSysctrlStatus status = sysctrl_->set_threshold(UcRasSeverity::Correctable, component, threshold, &value);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, sysctrl_->last_ras_status());
  *applied = value;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::execute(DrmRasCommand command, bool admin, ConstByteView attributes, ByteWriter& reply) {
  if (!admin) [[unlikely]] return Xe2RasError::NotPermitted;
  DrmRasRequest request;
  if (!drm_ras_parse_request(attributes, &request)) [[unlikely]] return Xe2RasError::InvalidArgument;
  switch (command) {
    case DrmRasCommand::GetErrorCounter: {
      if (!request.has_node_id || !request.has_error_id) [[unlikely]] return Xe2RasError::InvalidArgument;
      Xe2RasCounter counter;
      const Xe2RasError e = get_counter(admin, request.node_id, request.error_id, &counter);
      if (e != Xe2RasError::Ok) [[unlikely]] return e;
      return drm_ras_put_counter(reply, counter) ? Xe2RasError::Ok : Xe2RasError::NoSpace;
    }
    case DrmRasCommand::ClearErrorCounter:
      if (!request.has_node_id || !request.has_error_id) [[unlikely]] return Xe2RasError::InvalidArgument;
      return clear_counter(admin, request.node_id, request.error_id);
    case DrmRasCommand::GetErrorThreshold:
    case DrmRasCommand::SetErrorThreshold: {
      const bool set = command == DrmRasCommand::SetErrorThreshold;
      if (!request.has_node_id || !request.has_error_id || (set && !request.has_threshold)) [[unlikely]] return Xe2RasError::InvalidArgument;
      uint32_t threshold = 0;
      const Xe2RasError e = set ? set_threshold(admin, request.node_id, request.error_id, request.threshold, &threshold)
                                : get_threshold(admin, request.node_id, request.error_id, &threshold);
      if (e != Xe2RasError::Ok) [[unlikely]] return e;
      Xe2RasCounter counter;
      counter.node_id = request.node_id;
      counter.error_id = request.error_id;
      counter.error_name = kErrorNames[request.error_id];
      return drm_ras_put_threshold(reply, counter, threshold) ? Xe2RasError::Ok : Xe2RasError::NoSpace;
    }
    case DrmRasCommand::ListNodes:     // dump only
    case DrmRasCommand::ErrorEvent:    // sent by the driver, never requested
      break;
  }
  return Xe2RasError::NotSupported;
}

uint32_t IntelXe2Ras::threshold_crossed(const intel_uc::UcSysctrlEvent& event, IXe2RasEventSink& sink) {
  if (backend_ != Xe2RasBackend::Controller || event.type != intel_uc::kRasEventThresholdCrossed) [[unlikely]] return 0;
  const uint32_t classes = event.counters < intel_uc::kRasMaxEventCounters ? event.counters : intel_uc::kRasMaxEventCounters;
  uint32_t seen = 0;   // controller components already handled (bit per value 1-6)
  uint32_t sent = 0;
  for (uint32_t i = 0; i < classes; ++i) {
    const intel_uc::UcRasErrorClass& c = event.classes[i];
    const uint32_t severity = static_cast<uint32_t>(c.severity), component = static_cast<uint32_t>(c.component);
    if (severity - 1u >= 3u || component - 1u >= 6u) [[unlikely]] {
      __atomic_fetch_add(&dropped_classes_, 1, __ATOMIC_RELAXED);
      continue;
    }
    const uint32_t bit = 1u << component;
    if (seen & bit) continue;   // only the first class of each component
    seen |= bit;
    Xe2RasEvent e;
    if (!ras_node_from_controller(c.severity, &e.node_id) || !ras_error_from_controller(c.component, &e.error_id)) {
      __atomic_fetch_add(&dropped_classes_, 1, __ATOMIC_RELAXED);   // informational or reserved: no netlink id
      continue;
    }
    intel_uc::UcRasCounter counter;
    UcSysctrlStatus status;
    {
      kernel::ScopedMutex guard(mutex_);
      status = sysctrl_->get_counter(c.severity, c.component, &counter);
    }
    if (status != UcSysctrlStatus::Ok) [[unlikely]] {
      __atomic_fetch_add(&failed_event_reads_, 1, __ATOMIC_RELAXED);
      continue;
    }
    e.node_name = kNodeNames[e.node_id];
    e.error_name = kErrorNames[e.error_id];
    e.value = counter.value;
    sink.error_event(device_name(), e);
    ++sent;
  }
  return sent;
}

Xe2RasError IntelXe2Ras::controller_interrupt(uint32_t msix_vector, uint8_t function, IXe2RasEventSink& sink, uint32_t* events_sent) {
  *events_sent = 0;
  if (backend_ != Xe2RasBackend::Controller) [[unlikely]] return Xe2RasError::NotSupported;
  intel_uc::UcSysctrlEvent events[intel_uc::kSysctrlMaxEventsPerInterrupt];
  uint32_t handled = 0;
  const UcSysctrlStatus status = sysctrl_->drain_events(msix_vector, function, ArrayView<intel_uc::UcSysctrlEvent>(events), &handled);
  // The events read before a failure are still delivered.
  const uint32_t n = handled < intel_uc::kSysctrlMaxEventsPerInterrupt ? handled : intel_uc::kSysctrlMaxEventsPerInterrupt;
  for (uint32_t i = 0; i < n; ++i) *events_sent += threshold_crossed(events[i], sink);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, 0);
  return Xe2RasError::Ok;
}

const char* gpu_health_word(UcRasHealth health) {
  switch (health) {
    case UcRasHealth::Ok: return "ok";
    case UcRasHealth::Warning: return "warning";
    case UcRasHealth::Critical: return "critical";
  }
  return "?";
}

bool gpu_health_parse(StringView text, UcRasHealth* out) {
  StringView word = text;
  if (word.size() > 0 && word[word.size() - 1] == '\n') word = StringView(word.data(), word.size() - 1);
  static constexpr UcRasHealth kHealths[] = {UcRasHealth::Ok, UcRasHealth::Warning, UcRasHealth::Critical};
  for (const UcRasHealth h : kHealths) {
    if (word == StringView(gpu_health_word(h))) {
      *out = h;
      return true;
    }
  }
  return false;
}

Xe2RasError IntelXe2Ras::health_read(ArrayView<char> out, uint32_t* length) {
  if (backend_ != Xe2RasBackend::Controller) [[unlikely]] return Xe2RasError::NotSupported;
  UcRasHealth health;
  UcSysctrlStatus status;
  {
    kernel::ScopedMutex guard(mutex_);
    status = sysctrl_->get_health(&health);
  }
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, 0);
  const StringView word(gpu_health_word(health));
  if (out.size() < word.size() + 2) [[unlikely]] return Xe2RasError::NoSpace;
  uint32_t n = 0;
  for (const char ch : word) out[n++] = ch;
  out[n++] = '\n';
  out[n] = 0;
  *length = n;
  return Xe2RasError::Ok;
}

Xe2RasError IntelXe2Ras::health_write(StringView text, UcRasHealth* resulting) {
  if (backend_ != Xe2RasBackend::Controller) [[unlikely]] return Xe2RasError::NotSupported;
  UcRasHealth health;
  if (!gpu_health_parse(text, &health)) [[unlikely]] return Xe2RasError::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  UcRasHealth result;
  const UcSysctrlStatus status = sysctrl_->set_health(health, &result);
  if (status != UcSysctrlStatus::Ok) [[unlikely]] return ras_sysctrl_error(status, sysctrl_->last_ras_status());
  *resulting = result;
  return Xe2RasError::Ok;
}

// --- 14.5.6 step 1

const char* ras_recovery_name(Xe2RasRecovery recovery) {
  switch (recovery) {
    case Xe2RasRecovery::Recovered: return "recovered";
    case Xe2RasRecovery::Reset: return "reset";
    case Xe2RasRecovery::Disconnect: return "disconnect";
  }
  return "?";
}

Xe2RasRecovery ras_recover(intel_uc::UcSysctrl& sysctrl, IntelXe2Survivability& survivability, IXe2WedgeSink& wedge) {
  switch (sysctrl.process_errors()) {
    case intel_uc::UcRasAction::None: return Xe2RasRecovery::Recovered;
    case intel_uc::UcRasAction::Reset: return Xe2RasRecovery::Reset;
    case intel_uc::UcRasAction::Wedge:
      wedge.declare_wedged(WedgeRecovery::ColdReset);
      return Xe2RasRecovery::Disconnect;
    case intel_uc::UcRasAction::Survivability:
      // Enters runtime survivability and declares the vendor-specific wedge; a device already in the mode stays there.
      survivability.ras_csc_firmware_error();
      (void)survivability.process_pending();
      return Xe2RasRecovery::Disconnect;
  }
  return Xe2RasRecovery::Reset;
}

Xe2LogLevel ras_local_error_log_level(Xe2Platform platform) {
  return platform == Xe2Platform::CrescentIsland ? Xe2LogLevel::Debug : Xe2LogLevel::Error;
}

// --- 14.5.6 step 3

uint32_t pcie_find_ext_capability(driver::IRegisterSpace& config, uint16_t id) {
  uint32_t offset = kPcieExtCapStart;
  for (uint32_t step = 0; step < (kPcieConfigBytes - kPcieExtCapStart) / 4; ++step) {
    if (offset < kPcieExtCapStart || (offset & 3u) != 0 || offset > kPcieConfigBytes - 4) [[unlikely]] return 0;
    const uint32_t header = config.read32(offset);
    if (header == 0 || header == 0xFFFFFFFFu) return 0;   // no extended capabilities, or the port does not answer
    if ((header & 0xFFFFu) == id) return offset;
    offset = header >> 20;
    if (offset == 0) return 0;
  }
  return 0;   // a looping list
}

Xe2AerSetup ras_configure_upstream_aer(driver::IRegisterSpace& port_config) {
  const uint32_t aer = pcie_find_ext_capability(port_config, kPcieExtCapAer);
  if (aer == 0) return Xe2AerSetup::NoAer;
  if (port_config.read32(aer + kAerUncorrectableStatus) & kAerUncorrectableInternal)
    port_config.write32(aer + kAerUncorrectableStatus, kAerUncorrectableInternal);   // write 1 to clear
  port_config.clear_bits32(aer + kAerUncorrectableSeverity, kAerUncorrectableInternal);   // 0: non-fatal
  port_config.clear_bits32(aer + kAerUncorrectableMask, kAerUncorrectableInternal);       // 0: reported
  return Xe2AerSetup::Configured;
}

// --- 14.5.6 step 4

const char* pci_ers_result_name(Xe2PciErsResult result) {
  switch (result) {
    case Xe2PciErsResult::CanRecover: return "can recover";
    case Xe2PciErsResult::NeedReset: return "need reset";
    case Xe2PciErsResult::Disconnect: return "disconnect";
    case Xe2PciErsResult::Recovered: return "recovered";
  }
  return "?";
}

void IntelXe2PciRecovery::prepare_for_reset() {
  host_.mark_wedged();
  host_.wedge_all_gts();
  host_.disable_pci_device();
}

Xe2PciErsResult IntelXe2PciRecovery::error_detected(Xe2PciChannel channel, const Xe2PciRecoveryState& state) {
  if (channel == Xe2PciChannel::PermanentFailure || state.boot_survivability || state.wedged) return Xe2PciErsResult::Disconnect;
  if (channel == Xe2PciChannel::Normal) return Xe2PciErsResult::CanRecover;
  prepare_for_reset();
  return Xe2PciErsResult::NeedReset;
}

Xe2PciErsResult IntelXe2PciRecovery::mmio_enabled(const Xe2PciRecoveryState& state) {
  const Xe2RasRecovery recovery = sysctrl_ != nullptr && survivability_ != nullptr ? ras_recover(*sysctrl_, *survivability_, wedge_)
                                                                                   : Xe2RasRecovery::Recovered;
  if (state.wedge_on_any_hang) {
    wedge_.declare_wedged(WedgeRecovery::None);
    return Xe2PciErsResult::Disconnect;
  }
  switch (recovery) {
    case Xe2RasRecovery::Recovered: return Xe2PciErsResult::Recovered;
    case Xe2RasRecovery::Reset: prepare_for_reset(); return Xe2PciErsResult::NeedReset;
    case Xe2RasRecovery::Disconnect: return Xe2PciErsResult::Disconnect;
  }
  return Xe2PciErsResult::Disconnect;
}

Xe2PciErsResult IntelXe2PciRecovery::slot_reset() {
  host_.restore_pci_state();
  if (!host_.enable_pci_device()) [[unlikely]] return Xe2PciErsResult::Disconnect;
  if (!host_.reprobe()) [[unlikely]] return Xe2PciErsResult::Disconnect;
  // The new instance stays wedged until resume.
  host_.mark_wedged();
  __atomic_store_n(&held_wedged_, true, __ATOMIC_RELEASE);
  return Xe2PciErsResult::Recovered;
}

void IntelXe2PciRecovery::resume() {
  __atomic_store_n(&held_wedged_, false, __ATOMIC_RELEASE);
  host_.clear_wedged();
}

// --- 14.5.6 step 6

const char* page_offline_name(Xe2PageOffline result) {
  switch (result) {
    case Xe2PageOffline::Reserved: return "reserved";
    case Xe2PageOffline::Disabled: return "disabled";
    case Xe2PageOffline::OutsideVram: return "outside VRAM";
    case Xe2PageOffline::NeedsBusReset: return "needs a secondary bus reset";
    case Xe2PageOffline::ReserveFailed: return "reserve failed";
  }
  return "?";
}

Xe2PageOffline ras_offline_page(const Xe2LocalMemory& local, Xe2Platform platform, bool disabled, uint64_t address,
                                IXe2VramReserver& reserver) {
  if (platform == Xe2Platform::CrescentIsland && disabled) return Xe2PageOffline::Disabled;
  const uint64_t page = address & ~(kVramOfflinePageBytes - 1);
  uint64_t tile_end = 0, usable_end = 0;
  if (__builtin_add_overflow(local.tile_offset, local.tile_size, &tile_end) ||
      __builtin_add_overflow(local.tile_offset, local.usable_size, &usable_end)) [[unlikely]]
    return Xe2PageOffline::OutsideVram;
  if (page < local.tile_offset || page >= tile_end) return Xe2PageOffline::OutsideVram;
  if (page >= usable_end) return Xe2PageOffline::NeedsBusReset;   // the stolen areas above the usable memory
  return reserver.reserve_page(page) ? Xe2PageOffline::Reserved : Xe2PageOffline::ReserveFailed;
}

}  // namespace hardware::intel_xe2
