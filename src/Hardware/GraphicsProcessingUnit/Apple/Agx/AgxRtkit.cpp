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

#include "AgxRtkit.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::agx {

using namespace rtkit;

namespace {
// A string field of a shared buffer, cut at its first NUL.
StringView text_of(ConstByteView bytes) {
  uint64_t length = 0;
  while (length < bytes.size() && bytes[length] != 0) ++length;
  return StringView(bytes.first(length));
}
constexpr bool is_system_endpoint_to_start(uint8_t endpoint) {
  return endpoint == kEndpointCrashLog || endpoint == kEndpointSyslog || endpoint == kEndpointDebug || endpoint == kEndpointIoReport || endpoint == kEndpointOsLog;
}
}  // namespace

int AgxRtkit::slot_of(uint8_t endpoint) {
  switch (endpoint) {
    case kEndpointCrashLog: return kSlotCrashLog;
    case kEndpointSyslog: return kSlotSyslog;
    case kEndpointIoReport: return kSlotIoReport;
    case kEndpointOsLog: return kSlotOsLog;
    default: return -1;
  }
}

bool AgxRtkit::running() const { return (iop_state_ & 0xFF) == kPowerOn && (ap_state_ & 0xFF) == kPowerOn && !crashed_ && !stopped_; }

const RtkitBuffer* AgxRtkit::buffer(uint8_t endpoint) const {
  const int slot = slot_of(endpoint);
  return slot >= 0 && buffers_[slot].allocated ? &buffers_[slot].buffer : nullptr;
}

void AgxRtkit::release_buffers() {
  for (int slot = 0; slot < kSlotCount; ++slot) {
    if (!buffers_[slot].allocated) continue;
    constexpr uint8_t kEndpoints[kSlotCount] = {kEndpointCrashLog, kEndpointSyslog, kEndpointIoReport, kEndpointOsLog};
    host_.free_buffer(kEndpoints[slot], buffers_[slot].buffer);
    buffers_[slot] = Buffer{};
  }
}

Status AgxRtkit::send_raw(uint8_t endpoint, uint64_t payload) {
  if (crashed_) [[unlikely]] return Status::NoDevice;   // 6.2: after a crash, send nothing more
  return mailbox_.send({payload, endpoint});
}

template <class Ready>
Status AgxRtkit::wait(Ready&& ready) {
  Status outcome = Status::TimedOut;
  const bool done = driver::IRegisterSpace::poll(time_, kWaitTimeoutUs, kPollIntervalUs, [&] {
    (void)poll();   // (a failed send is in failure_)
    if (crashed_) [[unlikely]] {
      outcome = Status::NoDevice;
      return true;
    }
    if (failure_ != Status::Ok) [[unlikely]] {
      outcome = failure_;
      return true;
    }
    if (ready()) {
      outcome = Status::Ok;
      return true;
    }
    return false;
  });
  if (!done) [[unlikely]] return Status::TimedOut;
  return outcome;
}

Status AgxRtkit::boot() {
  failure_ = Status::Ok;
  Status status = wait([&] { return hello_seen_ || hello_failed_; });
  if (status != Status::Ok) [[unlikely]] return status;
  if (hello_failed_) [[unlikely]] return Status::NoDevice;
  status = wait([&] { return epmap_done_; });
  if (status != Status::Ok) [[unlikely]] return status;
  for (uint32_t endpoint = 1; endpoint < kFirstApplicationEndpoint; ++endpoint) {
    const uint8_t ep = static_cast<uint8_t>(endpoint);
    if (!has_endpoint(ep) || !is_system_endpoint_to_start(ep)) continue;
    status = send_raw(kEndpointManagement, rtkit::start_endpoint(ep));
    if (status != Status::Ok) [[unlikely]] return status;
    mark(started_, ep);
  }
  status = wait([&] { return iop_acked_; });
  if (status != Status::Ok) [[unlikely]] return status;
  if (iop_state_ != kPowerOn) [[unlikely]] return Status::Io;
  ap_acked_ = false;
  status = send_raw(kEndpointManagement, set_ap_power_state(kPowerOn));
  if (status != Status::Ok) [[unlikely]] return status;
  status = wait([&] { return ap_acked_; });
  if (status != Status::Ok) [[unlikely]] return status;
  if (ap_state_ != kPowerOn) [[unlikely]] return Status::Io;
  return Status::Ok;
}

Status AgxRtkit::start_endpoint(uint8_t endpoint) {
  if (endpoint < kFirstApplicationEndpoint) [[unlikely]] return Status::Invalid;
  if (!running()) [[unlikely]] return Status::NoDevice;
  if (!has_endpoint(endpoint)) [[unlikely]] return Status::NotFound;
  const Status status = send_raw(kEndpointManagement, rtkit::start_endpoint(endpoint));
  if (status == Status::Ok) mark(started_, endpoint);
  return status;
}

Status AgxRtkit::send(uint8_t endpoint, uint64_t payload) {
  if (endpoint < kFirstApplicationEndpoint) [[unlikely]] return Status::Invalid;
  if (!running()) [[unlikely]] return Status::NoDevice;
  if (!endpoint_started(endpoint)) [[unlikely]] return Status::Invalid;
  return send_raw(endpoint, payload);
}

Status AgxRtkit::shutdown() {
  if (crashed_) [[unlikely]] return Status::NoDevice;
  failure_ = Status::Ok;
  for (uint32_t endpoint = kFirstApplicationEndpoint; endpoint < 256; ++endpoint) {
    const uint8_t ep = static_cast<uint8_t>(endpoint);
    if (!endpoint_started(ep)) continue;
    const Status status = send_raw(kEndpointManagement, rtkit::start_endpoint(ep, 1));
    if (status != Status::Ok) [[unlikely]] return status;
    unmark(started_, ep);
  }
  stopped_ = true;   // from here on no application message is sent
  ap_acked_ = false;
  Status status = send_raw(kEndpointManagement, set_ap_power_state(kPowerQuiesced));
  if (status != Status::Ok) [[unlikely]] return status;
  status = wait([&] { return ap_acked_ && (ap_state_ & 0xFF) != kPowerOn; });
  if (status != Status::Ok) [[unlikely]] return status;
  if (ap_state_ != kPowerQuiesced) [[unlikely]] return Status::Io;
  iop_acked_ = false;
  status = send_raw(kEndpointManagement, set_iop_power_state(kPowerQuiesced));
  if (status != Status::Ok) [[unlikely]] return status;
  status = wait([&] { return iop_acked_; });
  if (status != Status::Ok) [[unlikely]] return status;
  if (iop_state_ != kPowerQuiesced) [[unlikely]] return Status::Io;
  return Status::Ok;
}

bool AgxRtkit::poll() {
  bool ok = true;
  MailboxMessage message;
  while (mailbox_.receive(&message)) ok &= handle(message);
  return ok;
}

bool AgxRtkit::handle(MailboxMessage message) {
  const uint64_t payload = message.payload;
  const uint8_t endpoint = message.endpoint;
  if (endpoint >= kFirstApplicationEndpoint) {
    host_.application_message(endpoint, payload);
    return true;
  }
  if (crashed_) return true;   // nothing is answered after a crash
  switch (endpoint) {
    case kEndpointManagement: return handle_management(payload);
    case kEndpointCrashLog:
      if (type_of(payload) != kBufferRequest) break;
      if (!crash_buffer_requested_) {
        crash_buffer_requested_ = true;
        return handle_buffer_request(endpoint, take(payload, 44, 8) * 4096, take(payload, 0, 44), false);
      }
      crashed_ = true;
      if (buffers_[kSlotCrashLog].allocated) {
        driver::dma_invalidate(buffers_[kSlotCrashLog].buffer.cpu);
        host_.crashed(buffers_[kSlotCrashLog].buffer.cpu);
      } else {
        host_.crashed(ConstByteView());
      }
      return true;
    case kEndpointSyslog:
      switch (type_of(payload)) {
        case kBufferRequest: return handle_buffer_request(endpoint, take(payload, 44, 8) * 4096, take(payload, 0, 44), false);
        case kSyslogInit:
          syslog_entries_ = static_cast<uint32_t>(take(payload, 0, 8));
          syslog_message_bytes_ = static_cast<uint32_t>(take(payload, 24, 8));
          return true;
        case kSyslogLog: return handle_syslog_entry(payload);
        default: break;
      }
      break;
    case kEndpointIoReport:
      switch (type_of(payload)) {
        case kBufferRequest: return handle_buffer_request(endpoint, take(payload, 44, 8) * 4096, take(payload, 0, 44), false);
        case kIoReportUpdate:
        case kIoReportStart: {
          // 6.2: echo unchanged, or the coprocessor hangs.
          const Status status = send_raw(endpoint, payload);
          if (status != Status::Ok) [[unlikely]] {
            if (failure_ == Status::Ok) failure_ = status;
            return false;
          }
          return true;
        }
        default: break;
      }
      break;
    case kEndpointOsLog:
      if (oslog_type_of(payload) == kBufferRequest) return handle_buffer_request(endpoint, take(payload, 36, 20), take(payload, 0, 36) << 12, true);
      break;
    default: break;
  }
  ++unknown_;
  return true;
}

bool AgxRtkit::handle_management(uint64_t payload) {
  switch (type_of(payload)) {
    case kHello: {
      const uint32_t minimum = static_cast<uint32_t>(take(payload, 0, 16));
      const uint32_t maximum = static_cast<uint32_t>(take(payload, 16, 16));
      hello_seen_ = true;
      if (minimum > kMaxVersion || maximum < kMinVersion) [[unlikely]] {
        hello_failed_ = true;
        return true;
      }
      version_ = maximum < kMaxVersion ? maximum : kMaxVersion;
      const Status status = send_raw(kEndpointManagement, hello_reply(version_));
      if (status != Status::Ok) [[unlikely]] {
        if (failure_ == Status::Ok) failure_ = status;
        return false;
      }
      return true;
    }
    case kEpMap: {
      const uint32_t base = static_cast<uint32_t>(take(payload, 32, 3));
      const uint32_t bitmap = static_cast<uint32_t>(take(payload, 0, 32));
      const bool last = take(payload, 51, 1) != 0;
      for (uint32_t i = 0; i < 32; ++i) {
        if ((bitmap >> i) & 1) mark(endpoints_, static_cast<uint8_t>(32 * base + i));
      }
      const Status status = send_raw(kEndpointManagement, epmap_reply(base, last));
      if (status != Status::Ok) [[unlikely]] {
        if (failure_ == Status::Ok) failure_ = status;
        return false;
      }
      if (last) epmap_done_ = true;
      return true;
    }
    case kSetIopPowerStateAck:
      iop_state_ = static_cast<uint32_t>(take(payload, 0, 16));
      iop_acked_ = true;
      return true;
    case kSetApPowerState:
      ap_state_ = static_cast<uint32_t>(take(payload, 0, 16));
      ap_acked_ = true;
      return true;
    default:
      ++unknown_;
      return true;
  }
}

bool AgxRtkit::handle_buffer_request(uint8_t endpoint, uint64_t bytes, uint64_t iova, bool oslog) {
  const int slot = slot_of(endpoint);
  if (iova != 0 || bytes == 0 || slot < 0) [[unlikely]] {
    // 6.2: a nonzero IOVA names memory the coprocessor already uses; this driver has no way to map it and refuses (no answer).
    ++refused_buffers_;
    return true;
  }
  Buffer& entry = buffers_[slot];
  if (entry.allocated && entry.buffer.cpu.size() < bytes) [[unlikely]] {
    ++refused_buffers_;   // a second, larger request: the first buffer may still be in use, so it is neither freed nor replaced
    return true;
  }
  bool fresh = false;
  if (!entry.allocated) {
    RtkitBuffer buffer;
    if (host_.allocate_buffer(endpoint, bytes, &buffer) != Status::Ok || buffer.cpu.size() < bytes) [[unlikely]] {
      if (buffer.cpu.data()) host_.free_buffer(endpoint, buffer);
      ++refused_buffers_;
      return true;
    }
    entry.buffer = buffer;
    entry.allocated = true;
    fresh = true;
  }
  const uint64_t reply = oslog ? oslog_buffer_message(static_cast<uint32_t>(bytes), entry.buffer.iova)
                               : buffer_message(static_cast<uint32_t>(bytes / 4096), entry.buffer.iova);
  const Status status = send_raw(endpoint, reply);
  if (status != Status::Ok) [[unlikely]] {
    if (fresh) {
      host_.free_buffer(endpoint, entry.buffer);
      entry = Buffer{};
    }
    if (failure_ == Status::Ok) failure_ = status;
    return false;
  }
  return true;
}

bool AgxRtkit::handle_syslog_entry(uint64_t payload) {
  const uint32_t index = static_cast<uint32_t>(take(payload, 0, 8));
  const Buffer& entry = buffers_[kSlotSyslog];
  const uint64_t entry_bytes = uint64_t{kSyslogTextOffset} + syslog_message_bytes_;
  ConstByteView record;
  if (entry.allocated && index < syslog_entries_ && ConstByteView(entry.buffer.cpu).try_subview(index * entry_bytes, entry_bytes, &record)) {
    driver::dma_invalidate(record);
    host_.syslog_line(text_of(record.subview(kSyslogContextOffset, kSyslogContextBytes)), text_of(record.subview(kSyslogTextOffset)));
  } else {
    ++unknown_;   // an entry the buffer cannot hold: acknowledged all the same, so that the coprocessor does not wait for it
  }
  const Status status = send_raw(kEndpointSyslog, payload);   // 6.2: echo the same message to acknowledge it
  if (status != Status::Ok) [[unlikely]] {
    if (failure_ == Status::Ok) failure_ = status;
    return false;
  }
  return true;
}

}  // namespace hardware::agx
