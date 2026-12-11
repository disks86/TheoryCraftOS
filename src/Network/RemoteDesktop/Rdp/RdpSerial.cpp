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

#include "Network/RemoteDesktop/Rdp/RdpSerial.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::remote::rdp {

namespace {

using hardware::SerialEvent;
using hardware::SerialLineControl;
using hardware::SerialLines;

constexpr uint32_t kMaxUlong = 0xFFFFFFFFu;
// CreateOptions.
constexpr uint32_t kDirectoryFile = 0x00000001;
// FILE_INFORMATION_CLASS.
constexpr uint32_t kFileStandard = 5, kFilePosition = 14, kFileAllocation = 19, kFileEndOfFile = 20;
// SERIAL_HANDFLOW's ControlHandShake and FlowReplace.
constexpr uint32_t kDtrMask = 0x03, kDtrControl = 0x01, kDtrHandshake = 0x02, kCtsHandshake = 0x08, kDsrHandshake = 0x10, kDcdHandshake = 0x20,
                   kDsrSensitivity = 0x40, kErrorAbort = 0x80000000u, kControlInvalid = 0x7FFFFF84u;
constexpr uint32_t kAutoTransmit = 0x01, kAutoReceive = 0x02, kErrorChar = 0x04, kNullStripping = 0x08, kBreakChar = 0x10, kRtsMask = 0xC0,
                   kRtsControl = 0x40, kRtsHandshake = 0x80, kTransmitToggle = 0xC0, kXoffContinue = 0x80000000u, kFlowInvalid = 0x7FFFFF20u;
// SERIAL_LINE_CONTROL.
constexpr uint8_t kStop1 = 0, kStop15 = 1, kStop2 = 2;
// SERIAL_PURGE_*.
constexpr uint32_t kPurgeTxAbort = 1, kPurgeRxAbort = 2, kPurgeTxClear = 4, kPurgeRxClear = 8;
// SERIAL_EV_* a wait mask may hold (up to SERIAL_EV_EVENT2).
constexpr uint32_t kEventsValid = 0x1FFF;
// SERIAL_DTR_STATE, SERIAL_RTS_STATE.
constexpr uint32_t kDtrState = 1, kRtsState = 2;
// The modem status register's bits (IOCTL_SERIAL_GET_MODEMSTATUS).
constexpr uint32_t kMsrCts = 0x10, kMsrDsr = 0x20, kMsrRing = 0x40, kMsrCarrier = 0x80;
// PAR_QUERY_INFORMATION / PAR_SET_INFORMATION.
constexpr uint8_t kParInit = 0x01, kParAutofeed = 0x02, kParPaperEmpty = 0x04, kParOffLine = 0x08, kParPowerOff = 0x10, kParNotConnected = 0x20,
                  kParBusy = 0x40, kParSelected = 0x80;

bool put64(ByteBuffer* out, uint64_t v) { return out->put32(static_cast<uint32_t>(v)) && out->put32(static_cast<uint32_t>(v >> 32)); }

// A timeout in milliseconds of `multiplier` per byte for `length` bytes and `constant`: 0 when both are (no total timeout). (64 bits: the
// product of two 32-bit values cannot wrap.)
uint64_t total_timeout(uint32_t multiplier, uint32_t constant, uint32_t length) { return uint64_t{multiplier} * length + constant; }

// The answer of a device control: OutputBufferLength, OutputBuffer.
struct ControlAnswer {
  explicit ControlAnswer(allocators::IAllocator& allocator) : out(allocator) {}
  ByteBuffer out;
};

}  // namespace

// What serial.sys keeps in its device extension, and so outlives a handle.
struct RedirectedSerialPort::Settings {
  hardware::SerialConfig config;
  uint8_t stop_code = kStop1;   // SERIAL_LINE_CONTROL's StopBits as given (1.5 and 2 are both SerialStopBits::Two)
  uint8_t eof_char = 0, error_char = 0, break_char = 0, event_char = 0, xon_char = 0x11, xoff_char = 0x13;
  uint32_t control = kDtrControl, flow = kRtsControl;
  int32_t xon_limit = 0, xoff_limit = 0;
  uint32_t read_interval = 0, read_multiplier = 0, read_constant = 0, write_multiplier = 0, write_constant = 0;
  uint8_t escape = 0;
};

struct RedirectedSerialPort::Read {
  explicit Read(allocators::IAllocator& allocator) : data(allocator) {}
  enum class Mode : uint8_t { Immediate, FirstByte, Normal };
  uint32_t completion_id = 0, length = 0;
  ByteBuffer data;
  bool started = false;
  Mode mode = Mode::Normal;
  uint64_t deadline = 0;    // 0: none
  uint64_t interval = 0;    // 0: none
  uint64_t last_byte = 0;
};

struct RedirectedSerialPort::Write {
  explicit Write(allocators::IAllocator& allocator) : data(allocator) {}
  enum class Kind : uint8_t { Data, XoffCounter, Flush };
  Kind kind = Kind::Data;
  uint32_t completion_id = 0;
  ByteBuffer data;
  uint32_t pushed = 0;
  bool started = false;
  uint64_t deadline = 0;   // 0: none
  // XOFF_COUNTER: the bytes to count, the timeout and the character sent first.
  uint32_t counter = 0, timeout = 0;
  uint8_t xoff_char = 0;
};

RedirectedSerialPort::RedirectedSerialPort(allocators::IAllocator& allocator, SharedPointer<hardware::ISerialPort> port, uint32_t device_id,
                                           IIoCompletions& completions)
    : allocator_(allocator), port_(util::move(port)), device_id_(device_id), completions_(completions), reads_(allocator), writes_(allocator) {}

RedirectedSerialPort::~RedirectedSerialPort() { close_all(); }

void RedirectedSerialPort::release_port() {
  if (port_) port_->close();
  open_ = draining_ = false;
}

void RedirectedSerialPort::close_all() {
  reads_.clear();
  writes_.clear();
  wait_pending_ = immediate_pending_ = false;
  if (open_ || draining_) release_port();
}

bool RedirectedSerialPort::busy() const {
  return draining_ || reads_.count() || writes_.count() || wait_pending_ || immediate_pending_;
}

bool RedirectedSerialPort::reply_status(uint32_t completion_id, uint32_t status, uint32_t padding) {
  const uint8_t zeros[8] = {};
  return reply(completion_id, status, ConstByteView(zeros, padding));
}

bool RedirectedSerialPort::handle(const DeviceIoRequest& request, uint64_t now_ms) {
  if (!settings_) {
    settings_ = UniquePointer<Settings>::make(allocator_);
    if (!settings_) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 5);
    // serial.sys's settings before anybody set any: 1200 baud, seven data bits, even parity, one stop bit; DTR and RTS on; the flow
    // control limits an eighth and a half of the queue.
    settings_->config.baud = 1200;
    settings_->config.data_bits = 7;
    settings_->config.parity = hardware::SerialParity::Even;
    const uint32_t queue = port_->receive_queue_size() ? port_->receive_queue_size() : 4096;
    settings_->xoff_limit = static_cast<int32_t>(queue / 8);
    settings_->xon_limit = static_cast<int32_t>(queue / 2);
  }
  if (request.major == irp::kCreate) return create(request);
  if (!open_ || request.file_id != file_id_) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidHandle, request.major == irp::kRead ? 4 : 5);
  switch (request.major) {
    case irp::kClose: return close(request);
    case irp::kRead: return read(request, now_ms);
    case irp::kWrite: return write(request, now_ms);
    case irp::kDeviceControl: return control(request, now_ms);
    case irp::kQueryInformation: return query_information(request);
    case irp::kSetInformation: return set_information(request);
    case irp::kFlushBuffers: {
      if (error_abort_) return reply_status(request.completion_id, ntstatus::kCancelled, 5);
      if (writes_.count() == 0) return reply_status(request.completion_id, ntstatus::kSuccess, 5);
      if (writes_.count() >= kMaxPending) return reply_status(request.completion_id, ntstatus::kInsufficientResources, 5);
      UniquePointer<Write> flush = UniquePointer<Write>::make(allocator_, allocator_);
      if (!flush) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 5);
      flush->kind = Write::Kind::Flush;
      flush->completion_id = request.completion_id;
      if (!writes_.push_back(util::move(flush))) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 5);
      return true;
    }
    default:
      // (a port has no volume, no directory and no locks: serial.sys does not take these)
      return reply_status(request.completion_id, ntstatus::kInvalidDeviceRequest, 4);
  }
}

bool RedirectedSerialPort::create(const DeviceIoRequest& request) {
  // DR_CREATE_REQ (2.2.1.4.1): DesiredAccess, AllocationSize, FileAttributes, SharedAccess, CreateDisposition, CreateOptions, PathLength, Path.
  ByteReader r(request.body);
  r.le32();
  r.le64();
  r.le32();
  r.le32();
  r.le32();
  const uint32_t options = r.le32();
  if (!r.ok()) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 5);
  if (options & kDirectoryFile) return reply_status(request.completion_id, ntstatus::kNotADirectory, 5);
  if (open_) return reply_status(request.completion_id, ntstatus::kAccessDenied, 5);   // (serial.sys: one handle at a time)
  if (!draining_) {
    if (!port_->present()) return reply_status(request.completion_id, ntstatus::kNoSuchDevice, 5);
    if (!port_->open(settings_->config)) return reply_status(request.completion_id, ntstatus::kIoDeviceError, 5);
  }
  draining_ = false;
  open_ = true;
  if (!apply_options()) {
    // (only when the settings kept from an earlier handle asked for more than this driver does: back to plain ones)
    settings_->control = kDtrControl;
    settings_->flow = kRtsControl;
    settings_->escape = 0;
    (void)apply_options();
  }
  // DTR and RTS as the handflow wants them; nothing waits and nothing is counted yet.
  uint8_t lines = 0;
  if ((settings_->control & kDtrMask) == kDtrControl) lines |= SerialLines::kDtr;
  if ((settings_->flow & kRtsMask) == kRtsControl) lines |= SerialLines::kRts;
  port_->set_lines(lines);
  break_on_ = false;
  wait_mask_ = history_ = errors_ = 0;
  error_abort_ = false;
  (void)port_->take_events();
  (void)port_->take_errors();
  const hardware::SerialStatistics s = port_->statistics();
  last_lines_ = port_->lines();
  last_received_ = s.bytes_received;
  last_errors_seen_ = s.overruns + s.parity_errors + s.framing_errors;
  last_breaks_ = s.breaks;
  last_transmitting_ = false;
  if (next_file_ == 0) next_file_ = 1;
  file_id_ = next_file_++;
  // DR_CREATE_RSP: FileId, Information (0 for a device that is not a file system).
  const uint8_t answer[5] = {static_cast<uint8_t>(file_id_), static_cast<uint8_t>(file_id_ >> 8), static_cast<uint8_t>(file_id_ >> 16),
                             static_cast<uint8_t>(file_id_ >> 24), 0};
  return reply(request.completion_id, ntstatus::kSuccess, ConstByteView(answer, sizeof answer));
}

bool RedirectedSerialPort::close(const DeviceIoRequest& request) {
  // What is pending is cancelled (IRP_MJ_CLEANUP), then the port goes once the hardware has sent what it was given.
  if (!cancel_reads() || !cancel_writes()) return false;
  if (wait_pending_ && !complete_wait(0)) return false;
  if (immediate_pending_) {
    immediate_pending_ = false;
    if (!reply_status(immediate_completion_, ntstatus::kCancelled, 4)) return false;
  }
  if (break_on_) port_->set_break(false);
  open_ = false;
  if (port_->transmit_pending()) {
    draining_ = true;
    drain_until_ = 0;   // (set at the next poll, which knows the time)
  } else {
    release_port();
  }
  return reply_status(request.completion_id, ntstatus::kSuccess, 5);
}

uint32_t RedirectedSerialPort::validate_handflow(uint32_t control, uint32_t flow, int32_t xon, int32_t xoff, uint8_t xon_char, uint8_t xoff_char,
                                                 uint8_t escape) const {
  if ((control & kControlInvalid) || (flow & kFlowInvalid) || (control & kDtrMask) == kDtrMask) [[unlikely]] return ntstatus::kInvalidParameter;
  const uint32_t queue = port_->receive_queue_size();
  if (xon < 0 || xoff < 0 || (queue && (static_cast<uint32_t>(xon) > queue || static_cast<uint32_t>(xoff) > queue))) [[unlikely]]
    return ntstatus::kInvalidParameter;
  if ((flow & (kAutoTransmit | kAutoReceive)) && (xon_char == xoff_char || (escape && (escape == xon_char || escape == xoff_char)))) [[unlikely]]
    return ntstatus::kInvalidParameter;
  return ntstatus::kSuccess;
}

bool RedirectedSerialPort::apply_options() {
  const Settings& s = *settings_;
  hardware::SerialOptions o;
  switch (s.control & kDtrMask) {
    case kDtrControl: o.dtr = SerialLineControl::On; break;
    case kDtrHandshake: o.dtr = SerialLineControl::Handshake; break;
    default: o.dtr = SerialLineControl::Off; break;
  }
  switch (s.flow & kRtsMask) {
    case kRtsControl: o.rts = SerialLineControl::On; break;
    case kRtsHandshake: o.rts = SerialLineControl::Handshake; break;
    case kTransmitToggle: o.rts = SerialLineControl::Toggle; break;
    default: o.rts = SerialLineControl::Off; break;
  }
  o.cts_handshake = s.control & kCtsHandshake;
  o.dsr_handshake = s.control & kDsrHandshake;
  o.carrier_handshake = s.control & kDcdHandshake;
  o.dsr_sensitivity = s.control & kDsrSensitivity;
  o.xon_xoff_transmit = s.flow & kAutoTransmit;
  o.xon_xoff_receive = s.flow & kAutoReceive;
  o.xoff_continue = s.flow & kXoffContinue;
  o.error_char_enabled = s.flow & kErrorChar;
  o.null_stripping = s.flow & kNullStripping;
  o.break_char_enabled = s.flow & kBreakChar;
  o.xon_char = s.xon_char;
  o.xoff_char = s.xoff_char;
  o.error_char = s.error_char;
  o.break_char = s.break_char;
  o.event_char = s.event_char;
  o.xon_limit = static_cast<uint32_t>(s.xon_limit);
  o.xoff_limit = static_cast<uint32_t>(s.xoff_limit);
  o.status_escape = s.escape;
  // A driver without the options takes plain ones; their limits mean nothing to it.
  return port_->set_options(o);
}

bool RedirectedSerialPort::read(const DeviceIoRequest& request, uint64_t now_ms) {
  // DR_READ_REQ (2.2.1.4.3): Length, Offset (a port has none), Padding (20). DR_READ_RSP: Length, ReadData.
  ByteReader r(request.body);
  const uint32_t length = r.le32();
  if (!r.ok() || length > kMaxTransfer) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  if (error_abort_) return reply_status(request.completion_id, ntstatus::kCancelled, 4);
  if (length == 0) return reply_status(request.completion_id, ntstatus::kSuccess, 4);
  if (reads_.count() >= kMaxPending) return reply_status(request.completion_id, ntstatus::kInsufficientResources, 4);
  UniquePointer<Read> pending = UniquePointer<Read>::make(allocator_, allocator_);
  if (!pending || !pending->data.put32(0)) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 4);
  pending->completion_id = request.completion_id;
  pending->length = length;
  if (!reads_.push_back(util::move(pending))) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 4);
  return service_reads(now_ms);
}

bool RedirectedSerialPort::finish_read(Read& read, uint32_t status) {
  (void)read.data.patch32(0, static_cast<uint32_t>(read.data.size() - 4));
  return reply(read.completion_id, status, read.data.view());
}

bool RedirectedSerialPort::service_reads(uint64_t now_ms) {
  while (reads_.count()) {
    Read& read = *reads_[0];
    if (!read.started) {
      // The timers start when the read is the one being served (serial.sys's current read).
      read.started = true;
      const Settings& s = *settings_;
      if (s.read_interval == kMaxUlong && s.read_multiplier == 0 && s.read_constant == 0) {
        read.mode = Read::Mode::Immediate;
      } else if (s.read_interval == kMaxUlong && s.read_multiplier == kMaxUlong && s.read_constant != 0 && s.read_constant != kMaxUlong) {
        read.mode = Read::Mode::FirstByte;
        read.deadline = now_ms + s.read_constant;
      } else {
        read.mode = Read::Mode::Normal;
        const uint64_t total = total_timeout(s.read_multiplier, s.read_constant, read.length);
        read.deadline = total ? now_ms + total : 0;
        read.interval = s.read_interval;
      }
    }
    // What came, into the request.
    const uint64_t held = read.data.size() - 4;
    uint32_t wanted = static_cast<uint32_t>(read.length - held);
    while (wanted) {
      uint8_t chunk[512];
      const uint32_t n = port_->read(ByteView(chunk, wanted < sizeof chunk ? wanted : static_cast<uint32_t>(sizeof chunk)));
      if (n == 0) break;
      if (!read.data.append(ConstByteView(chunk, n))) [[unlikely]] return finish_read(read, ntstatus::kNoMemory) && reads_.remove_at(0);
      wanted -= n;
      read.last_byte = now_ms;
    }
    const uint64_t got = read.data.size() - 4;
    uint32_t status = kMaxUlong;   // (not done)
    if (got == read.length) status = ntstatus::kSuccess;
    else if (read.mode == Read::Mode::Immediate) status = ntstatus::kSuccess;
    else if (read.mode == Read::Mode::FirstByte) status = got ? ntstatus::kSuccess : now_ms >= read.deadline ? ntstatus::kTimeout : kMaxUlong;
    else if (read.deadline && now_ms >= read.deadline) status = ntstatus::kTimeout;
    else if (read.interval && got && now_ms - read.last_byte > read.interval) status = ntstatus::kTimeout;
    if (status == kMaxUlong) return true;
    if (!finish_read(read, status)) return false;
    (void)reads_.remove_at(0);
  }
  return true;
}

bool RedirectedSerialPort::cancel_reads() {
  while (reads_.count()) {
    if (!finish_read(*reads_[0], ntstatus::kCancelled)) return false;
    (void)reads_.remove_at(0);
  }
  return true;
}

bool RedirectedSerialPort::write(const DeviceIoRequest& request, uint64_t now_ms) {
  // DR_WRITE_REQ (2.2.1.4.4): Length, Offset, Padding (20), WriteData. DR_WRITE_RSP: Length, Padding (1).
  ByteReader r(request.body);
  const uint32_t length = r.le32();
  r.le64();
  r.skip(20);
  const ConstByteView data = r.take(length);
  if (!r.ok() || length > kMaxTransfer) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 5);
  if (error_abort_) return reply_status(request.completion_id, ntstatus::kCancelled, 5);
  if (length == 0) return reply_status(request.completion_id, ntstatus::kSuccess, 5);
  if (writes_.count() >= kMaxPending) return reply_status(request.completion_id, ntstatus::kInsufficientResources, 5);
  UniquePointer<Write> pending = UniquePointer<Write>::make(allocator_, allocator_);
  if (!pending || !pending->data.append(data)) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 5);
  pending->completion_id = request.completion_id;
  if (!writes_.push_back(util::move(pending))) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 5);
  return service_writes(now_ms);
}

bool RedirectedSerialPort::finish_write(uint64_t index, uint32_t status) {
  Write& w = *writes_[index];
  const uint32_t completion = w.completion_id;
  bool ok = true;
  if (w.kind == Write::Kind::Data) {
    const uint32_t sent = status == ntstatus::kSuccess ? static_cast<uint32_t>(w.data.size()) : w.pushed;
    const uint8_t answer[5] = {static_cast<uint8_t>(sent), static_cast<uint8_t>(sent >> 8), static_cast<uint8_t>(sent >> 16), static_cast<uint8_t>(sent >> 24), 0};
    (void)writes_.remove_at(index);
    ok = reply(completion, status, ConstByteView(answer, sizeof answer));
  } else if (w.kind == Write::Kind::XoffCounter) {
    (void)writes_.remove_at(index);
    ok = reply_status(completion, status, 4);
  } else {
    (void)writes_.remove_at(index);
    ok = reply_status(completion, status, 5);
  }
  return ok;
}

bool RedirectedSerialPort::service_writes(uint64_t now_ms) {
  while (writes_.count()) {
    Write& w = *writes_[0];
    const Settings& s = *settings_;
    if (w.kind == Write::Kind::Flush) {
      if (!finish_write(0, ntstatus::kSuccess)) return false;
      continue;
    }
    if (w.kind == Write::Kind::XoffCounter) {
      // The XOFF character goes out first; then the request waits for `counter` received bytes, its timeout, or a write behind it.
      if (!w.started) {
        if (port_->write(ConstByteView(&w.xoff_char, 1)) != 1) return true;   // (no room yet)
        w.started = true;
        xoff_counter_base_ = port_->statistics().bytes_received;
        w.deadline = w.timeout ? now_ms + w.timeout : 0;
      }
      bool write_behind = false;
      for (uint64_t i = 1; i < writes_.count(); ++i) write_behind |= writes_[i]->kind == Write::Kind::Data;
      const uint64_t received = port_->statistics().bytes_received - xoff_counter_base_;
      uint32_t status = kMaxUlong;
      if (received >= w.counter) status = ntstatus::kSuccess;
      else if (write_behind) status = ntstatus::kSerialMoreWrites;
      else if (w.deadline && now_ms >= w.deadline) status = ntstatus::kSerialCounterTimeout;
      if (status == kMaxUlong) return true;
      if (!finish_write(0, status)) return false;
      continue;
    }
    if (!w.started) {
      w.started = true;
      const uint64_t total = total_timeout(s.write_multiplier, s.write_constant, static_cast<uint32_t>(w.data.size()));
      w.deadline = total ? now_ms + total : 0;
    }
    if (w.pushed < w.data.size()) w.pushed += port_->write(w.data.view().subview(w.pushed));
    // Done once the hardware has every byte (serial.sys completes a write when its last byte is in the transmitter).
    if (w.pushed == w.data.size() && port_->bytes_queued_for_send() == 0) {
      if (!finish_write(0, ntstatus::kSuccess)) return false;
      continue;
    }
    if (w.deadline && now_ms >= w.deadline) {
      // What has not gone is not sent.
      const uint32_t queued = port_->bytes_queued_for_send();
      w.pushed = queued < w.pushed ? w.pushed - queued : 0;
      port_->discard_output();
      if (!finish_write(0, ntstatus::kTimeout)) return false;
      continue;
    }
    return true;
  }
  return true;
}

bool RedirectedSerialPort::cancel_writes() {
  // (the bytes of the write being sent that are still queued go too, as serial.sys stops sending a cancelled write)
  if (writes_.count() && writes_[0]->kind == Write::Kind::Data && writes_[0]->started) {
    const uint32_t queued = port_->bytes_queued_for_send();
    writes_[0]->pushed = queued < writes_[0]->pushed ? writes_[0]->pushed - queued : 0;
    port_->discard_output();
  }
  while (writes_.count())
    if (!finish_write(0, ntstatus::kCancelled)) return false;
  return true;
}

bool RedirectedSerialPort::complete_wait(uint32_t mask) {
  wait_pending_ = false;
  const uint8_t answer[8] = {4, 0, 0, 0, static_cast<uint8_t>(mask), static_cast<uint8_t>(mask >> 8), static_cast<uint8_t>(mask >> 16),
                             static_cast<uint8_t>(mask >> 24)};
  return reply(wait_completion_, ntstatus::kSuccess, ConstByteView(answer, sizeof answer));
}

void RedirectedSerialPort::collect(uint64_t now_ms) {
  (void)now_ms;
  uint32_t events = 0, errors = 0;
  if (port_->reports_events()) {
    events = port_->take_events();
    errors = port_->take_errors();
  } else {
    // A driver that does not report them: the changes of the lines, the counters and the queue since the last look.
    const uint8_t lines = port_->lines();
    const uint8_t changed = static_cast<uint8_t>(lines ^ last_lines_);
    if (changed & SerialLines::kCts) events |= SerialEvent::kCts;
    if (changed & SerialLines::kDsr) events |= SerialEvent::kDsr;
    if (changed & SerialLines::kCarrier) events |= SerialEvent::kCarrier;
    if ((changed & SerialLines::kRing) && !(lines & SerialLines::kRing)) events |= SerialEvent::kRing;   // (the trailing edge)
    last_lines_ = lines;
    const hardware::SerialStatistics s = port_->statistics();
    if (s.bytes_received != last_received_) events |= SerialEvent::kRxChar;
    const uint64_t seen = s.overruns + s.parity_errors + s.framing_errors;
    if (seen != last_errors_seen_) {
      events |= SerialEvent::kError;
      if (s.queue_overruns) errors |= hardware::SerialError::kQueueOverrun;
      if (s.overruns > s.queue_overruns) errors |= hardware::SerialError::kOverrun;
      if (s.parity_errors) errors |= hardware::SerialError::kParity;
      if (s.framing_errors) errors |= hardware::SerialError::kFraming;
    }
    if (s.breaks != last_breaks_) events |= SerialEvent::kBreak, errors |= hardware::SerialError::kBreak;
    last_received_ = s.bytes_received;
    last_errors_seen_ = seen;
    last_breaks_ = s.breaks;
    const bool transmitting = port_->transmit_pending();
    if (last_transmitting_ && !transmitting) events |= SerialEvent::kTxEmpty;
    last_transmitting_ = transmitting;
  }
  errors_ |= errors;
  history_ |= events & wait_mask_;
  if (errors && (settings_->control & kErrorAbort)) error_abort_ = true;
}

bool RedirectedSerialPort::poll(uint64_t now_ms) {
  if (draining_) {
    if (drain_until_ == 0) drain_until_ = now_ms + kCloseDrainMs;
    if (!port_->transmit_pending() || now_ms >= drain_until_) release_port();
    return true;
  }
  if (!open_) return true;
  collect(now_ms);
  if (error_abort_ && (reads_.count() || writes_.count())) {
    // ERROR_ABORT: an error ends every read and write until the error is read (GET_COMMSTATUS).
    if (!cancel_reads() || !cancel_writes()) return false;
  }
  if (!service_writes(now_ms) || !service_reads(now_ms)) return false;
  if (immediate_pending_ && (!port_->immediate_pending() || (immediate_deadline_ && now_ms >= immediate_deadline_))) {
    immediate_pending_ = false;
    if (!reply_status(immediate_completion_, port_->immediate_pending() ? ntstatus::kTimeout : ntstatus::kSuccess, 4)) return false;
  }
  if (wait_pending_ && history_) {
    const uint32_t mask = history_;
    history_ = 0;
    if (!complete_wait(mask)) return false;
  }
  return true;
}

bool RedirectedSerialPort::query_information(const DeviceIoRequest& request) {
  // DR_DRIVE_QUERY_INFORMATION_REQ's shape: FsInformationClass, Length, Padding (24). The answer: Length, Buffer.
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  if (!r.ok()) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  ByteBuffer out(allocator_);
  bool ok = out.put32(0);
  if (klass == kFileStandard) {
    // FILE_STANDARD_INFORMATION of a port: no size, no links, not a directory (as serial.sys fills it).
    ok = ok && put64(&out, 0) && put64(&out, 0) && out.put32(0) && out.put8(0) && out.put8(0);
  } else if (klass == kFilePosition) {
    ok = ok && put64(&out, 0);
  } else {
    return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  }
  if (!ok) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 4);
  (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
  return reply(request.completion_id, ntstatus::kSuccess, out.view());
}

bool RedirectedSerialPort::set_information(const DeviceIoRequest& request) {
  // (an end of file or an allocation size means nothing to a port: serial.sys takes them and does nothing, as Win32 expects of a COM port)
  ByteReader r(request.body);
  const uint32_t klass = r.le32();
  if (!r.ok()) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  const bool taken = klass == kFileEndOfFile || klass == kFileAllocation;
  const uint8_t answer[4] = {0, 0, 0, 0};
  return reply(request.completion_id, taken ? ntstatus::kSuccess : ntstatus::kInvalidParameter, ConstByteView(answer, 4));
}

bool RedirectedSerialPort::control(const DeviceIoRequest& request, uint64_t now_ms) {
  // DR_CONTROL_REQ (2.2.1.4.5): OutputBufferLength, InputBufferLength, IoControlCode, Padding (20), InputBuffer. DR_CONTROL_RSP:
  // OutputBufferLength, OutputBuffer.
  ByteReader r(request.body);
  const uint32_t output_length = r.le32();
  const uint32_t input_length = r.le32();
  const uint32_t code = r.le32();
  r.skip(20);
  const ConstByteView input = r.take(input_length);
  if (!r.ok()) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  const uint32_t id = request.completion_id;
  Settings& s = *settings_;
  ByteBuffer out(allocator_);
  if (!out.put32(0)) [[unlikely]] return reply_status(id, ntstatus::kNoMemory, 4);
  ByteReader in(input);
  auto need_in = [&](uint32_t bytes) { return input_length >= bytes; };
  auto done = [&](uint32_t status) -> bool {
    if (status != ntstatus::kSuccess) return reply_status(id, status, 4);
    if (out.size() - 4 > output_length) [[unlikely]] return reply_status(id, ntstatus::kBufferTooSmall, 4);
    (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
    return reply(id, ntstatus::kSuccess, out.view());
  };
  auto answer32 = [&](uint32_t value) -> bool {
    if (output_length < 4) return reply_status(id, ntstatus::kBufferTooSmall, 4);
    return out.put32(value) ? done(ntstatus::kSuccess) : reply_status(id, ntstatus::kNoMemory, 4);
  };
  switch (code) {
    case serial_ioctl::kSetBaudRate: {   // SERIAL_BAUD_RATE
      if (!need_in(4)) return done(ntstatus::kBufferTooSmall);
      hardware::SerialConfig c = s.config;
      c.baud = in.le32();
      if (!c.valid() || !port_->configure(c)) return done(ntstatus::kInvalidParameter);
      s.config = c;
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetBaudRate: return answer32(s.config.baud);
    case serial_ioctl::kSetLineControl: {   // SERIAL_LINE_CONTROL: StopBits, Parity, WordLength
      if (!need_in(3)) return done(ntstatus::kBufferTooSmall);
      const uint8_t stop = in.u8(), parity = in.u8(), bits = in.u8();
      if (bits < 5 || bits > 8 || parity > 4 || stop > kStop2) return done(ntstatus::kInvalidParameter);
      // (1.5 stop bits only with five data bits, 2 only with more: what a UART can frame)
      if ((stop == kStop15 && bits != 5) || (stop == kStop2 && bits == 5)) return done(ntstatus::kInvalidParameter);
      hardware::SerialConfig c = s.config;
      c.data_bits = bits;
      c.parity = static_cast<hardware::SerialParity>(parity);
      c.stop_bits = stop == kStop1 ? hardware::SerialStopBits::One : hardware::SerialStopBits::Two;
      if (!port_->configure(c)) return done(ntstatus::kInvalidParameter);
      s.config = c;
      s.stop_code = stop;
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetLineControl:
      if (output_length < 3) return done(ntstatus::kBufferTooSmall);
      if (!out.put8(s.stop_code) || !out.put8(static_cast<uint8_t>(s.config.parity)) || !out.put8(s.config.data_bits)) [[unlikely]] return done(ntstatus::kNoMemory);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetTimeouts: {   // SERIAL_TIMEOUTS: five ULONGs
      if (!need_in(20)) return done(ntstatus::kBufferTooSmall);
      const uint32_t interval = in.le32(), multiplier = in.le32(), constant = in.le32(), write_multiplier = in.le32(), write_constant = in.le32();
      if (interval == kMaxUlong && multiplier == kMaxUlong && constant == kMaxUlong) return done(ntstatus::kInvalidParameter);
      s.read_interval = interval, s.read_multiplier = multiplier, s.read_constant = constant;
      s.write_multiplier = write_multiplier, s.write_constant = write_constant;
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetTimeouts:
      if (output_length < 20) return done(ntstatus::kBufferTooSmall);
      if (!out.put32(s.read_interval) || !out.put32(s.read_multiplier) || !out.put32(s.read_constant) || !out.put32(s.write_multiplier) ||
          !out.put32(s.write_constant)) [[unlikely]]
        return done(ntstatus::kNoMemory);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetChars: {   // SERIAL_CHARS: EofChar, ErrorChar, BreakChar, EventChar, XonChar, XoffChar
      if (!need_in(6)) return done(ntstatus::kBufferTooSmall);
      const uint8_t eof = in.u8(), error = in.u8(), brk = in.u8(), event = in.u8(), xon = in.u8(), xoff = in.u8();
      const uint32_t status = validate_handflow(s.control, s.flow, s.xon_limit, s.xoff_limit, xon, xoff, s.escape);
      if (status != ntstatus::kSuccess) return done(status);
      const Settings before = s;
      s.eof_char = eof, s.error_char = error, s.break_char = brk, s.event_char = event, s.xon_char = xon, s.xoff_char = xoff;
      if (!apply_options()) {
        s = before;
        return done(ntstatus::kNotSupported);
      }
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetChars:
      if (output_length < 6) return done(ntstatus::kBufferTooSmall);
      if (!out.put8(s.eof_char) || !out.put8(s.error_char) || !out.put8(s.break_char) || !out.put8(s.event_char) || !out.put8(s.xon_char) ||
          !out.put8(s.xoff_char)) [[unlikely]]
        return done(ntstatus::kNoMemory);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetHandflow: {   // SERIAL_HANDFLOW: ControlHandShake, FlowReplace, XonLimit, XoffLimit
      if (!need_in(16)) return done(ntstatus::kBufferTooSmall);
      const uint32_t control = in.le32(), flow = in.le32();
      const int32_t xon = static_cast<int32_t>(in.le32()), xoff = static_cast<int32_t>(in.le32());
      const uint32_t status = validate_handflow(control, flow, xon, xoff, s.xon_char, s.xoff_char, s.escape);
      if (status != ntstatus::kSuccess) return done(status);
      const Settings before = s;
      s.control = control, s.flow = flow, s.xon_limit = xon, s.xoff_limit = xoff;
      if (!apply_options()) {
        s = before;
        return done(ntstatus::kNotSupported);   // (a driver without flow control or the special characters, see the header)
      }
      // DTR and RTS that are now under the program's control are raised or dropped as serial.sys does.
      uint8_t lines = port_->lines() & (SerialLines::kDtr | SerialLines::kRts);
      if ((control & kDtrMask) == kDtrControl) lines |= SerialLines::kDtr;
      else if ((control & kDtrMask) == 0) lines &= ~SerialLines::kDtr;
      if ((flow & kRtsMask) == kRtsControl) lines |= SerialLines::kRts;
      else if ((flow & kRtsMask) == 0) lines &= ~SerialLines::kRts;
      port_->set_lines(lines);
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetHandflow:
      if (output_length < 16) return done(ntstatus::kBufferTooSmall);
      if (!out.put32(s.control) || !out.put32(s.flow) || !out.put32(static_cast<uint32_t>(s.xon_limit)) || !out.put32(static_cast<uint32_t>(s.xoff_limit))) [[unlikely]]
        return done(ntstatus::kNoMemory);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetDtr:
    case serial_ioctl::kClrDtr: {
      if ((s.control & kDtrMask) == kDtrHandshake) return done(ntstatus::kInvalidParameter);   // (the handshake owns the line)
      uint8_t lines = port_->lines() & (SerialLines::kDtr | SerialLines::kRts);
      lines = code == serial_ioctl::kSetDtr ? lines | SerialLines::kDtr : lines & ~SerialLines::kDtr;
      port_->set_lines(lines);
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kSetRts:
    case serial_ioctl::kClrRts: {
      if ((s.flow & kRtsMask) == kRtsHandshake || (s.flow & kRtsMask) == kTransmitToggle) return done(ntstatus::kInvalidParameter);
      uint8_t lines = port_->lines() & (SerialLines::kDtr | SerialLines::kRts);
      lines = code == serial_ioctl::kSetRts ? lines | SerialLines::kRts : lines & ~SerialLines::kRts;
      port_->set_lines(lines);
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetDtrRts: {
      const uint8_t lines = port_->lines();
      return answer32((lines & SerialLines::kDtr ? kDtrState : 0) | (lines & SerialLines::kRts ? kRtsState : 0));
    }
    case serial_ioctl::kSetBreakOn:
    case serial_ioctl::kSetBreakOff:
      break_on_ = code == serial_ioctl::kSetBreakOn;
      port_->set_break(break_on_);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kImmediateChar: {
      if (!need_in(1)) return done(ntstatus::kBufferTooSmall);
      if (immediate_pending_) return done(ntstatus::kInvalidParameter);   // (one at a time, as serial.sys)
      const uint8_t byte = in.u8();
      if (!port_->write_immediate(byte)) return done(port_->immediate_pending() ? ntstatus::kInvalidParameter : ntstatus::kNotSupported);
      if (!port_->immediate_pending()) return done(ntstatus::kSuccess);
      immediate_pending_ = true;   // answered when it has gone (poll), or after the write total timeout for one byte
      immediate_completion_ = id;
      {
        const uint64_t total = total_timeout(s.write_multiplier, s.write_constant, 1);
        immediate_deadline_ = total ? now_ms + total : 0;
      }
      return true;
    }
    case serial_ioctl::kSetXoff:
      port_->set_transmit_hold(true);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetXon:
      port_->set_transmit_hold(false);
      return done(ntstatus::kSuccess);
    case serial_ioctl::kResetDevice:
      // serial.sys does nothing for it (the chip is reset only when the port is opened) and says so with success.
      return done(ntstatus::kSuccess);
    case serial_ioctl::kSetWaitMask: {
      if (!need_in(4)) return done(ntstatus::kBufferTooSmall);
      const uint32_t mask = in.le32();
      if (mask & ~kEventsValid) return done(ntstatus::kInvalidParameter);
      collect(now_ms);   // (what happened before belongs to the old mask)
      // A wait that is pending ends with no events; the history starts again.
      if (wait_pending_ && !complete_wait(0)) return false;
      wait_mask_ = mask;
      history_ = 0;
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetWaitMask: return answer32(wait_mask_);
    case serial_ioctl::kWaitOnMask: {
      if (output_length < 4) return done(ntstatus::kBufferTooSmall);
      if (wait_pending_ || wait_mask_ == 0) return done(ntstatus::kInvalidParameter);
      collect(now_ms);
      wait_completion_ = id;
      if (history_) {
        const uint32_t mask = history_;
        history_ = 0;
        return complete_wait(mask);
      }
      wait_pending_ = true;   // answered at the next event of the mask (poll)
      return true;
    }
    case serial_ioctl::kPurge: {
      if (!need_in(4)) return done(ntstatus::kBufferTooSmall);
      const uint32_t mask = in.le32();
      if (mask == 0 || (mask & ~(kPurgeTxAbort | kPurgeRxAbort | kPurgeTxClear | kPurgeRxClear))) return done(ntstatus::kInvalidParameter);
      if ((mask & kPurgeTxAbort) && !cancel_writes()) return false;
      if ((mask & kPurgeRxAbort) && !cancel_reads()) return false;
      if (mask & kPurgeTxClear) port_->discard_output();
      if (mask & kPurgeRxClear) port_->discard_input();
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetModemStatus: {
      const uint8_t lines = port_->lines();
      return answer32((lines & SerialLines::kCts ? kMsrCts : 0) | (lines & SerialLines::kDsr ? kMsrDsr : 0) | (lines & SerialLines::kRing ? kMsrRing : 0) |
                      (lines & SerialLines::kCarrier ? kMsrCarrier : 0));
    }
    case serial_ioctl::kGetCommStatus: {
      // SERIAL_STATUS: Errors, HoldReasons, AmountInInQueue, AmountInOutQueue, EofReceived (serial.sys never sets it), WaitForImmediate,
      // padded to 20 bytes. Reading it clears the errors and an ERROR_ABORT.
      if (output_length < 20) return done(ntstatus::kBufferTooSmall);
      collect(now_ms);
      uint64_t out_queue = port_->bytes_queued_for_send();
      for (const UniquePointer<Write>& w : writes_)
        if (w->kind == Write::Kind::Data) out_queue += w->data.size() - w->pushed;
      const uint32_t errors = errors_;
      errors_ = 0;
      error_abort_ = false;
      if (!out.put32(errors) || !out.put32(port_->hold_reasons()) || !out.put32(port_->bytes_readable()) ||
          !out.put32(out_queue > kMaxUlong ? kMaxUlong : static_cast<uint32_t>(out_queue)) || !out.put8(0) || !out.put8(immediate_pending_ ? 1 : 0) ||
          !out.put16(0)) [[unlikely]]
        return done(ntstatus::kNoMemory);
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kXoffCounter: {   // SERIAL_XOFF_COUNTER: Timeout, Counter, XoffChar (12 bytes)
      if (!need_in(9)) return done(ntstatus::kBufferTooSmall);
      const uint32_t timeout = in.le32();
      const int32_t counter = static_cast<int32_t>(in.le32());
      const uint8_t xoff = in.u8();
      if (counter <= 0) return done(ntstatus::kInvalidParameter);
      if (error_abort_) return done(ntstatus::kCancelled);
      if (writes_.count() >= kMaxPending) return done(ntstatus::kInsufficientResources);
      UniquePointer<Write> w = UniquePointer<Write>::make(allocator_, allocator_);
      if (!w) [[unlikely]] return done(ntstatus::kNoMemory);
      w->kind = Write::Kind::XoffCounter;
      w->completion_id = id;
      w->counter = static_cast<uint32_t>(counter);
      w->timeout = timeout;
      w->xoff_char = xoff;
      if (!writes_.push_back(util::move(w))) [[unlikely]] return done(ntstatus::kNoMemory);
      return service_writes(now_ms);
    }
    case serial_ioctl::kGetProperties: {
      // SERIAL_COMMPROP (64 bytes) as serial.sys fills it: an RS-232 port of any baud rate (SERIAL_BAUD_USER) with the standard ones up to
      // 115200, 5 to 8 data bits, 1, 1.5 and 2 stop bits, every parity, the handshakes, XON / XOFF, both kinds of timeouts.
      if (output_length < 64) return done(ntstatus::kBufferTooSmall);
      constexpr uint32_t kBaudUser = 0x10000000, kSettableBaud = 0x0000FFFF | 0x00020000 | 0x00040000 | kBaudUser;
      constexpr uint32_t kCapabilities = 0x0001 | 0x0002 | 0x0004 | 0x0008 | 0x0010 | 0x0020 | 0x0040 | 0x0080;
      constexpr uint32_t kSettable = 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20 | 0x40;
      bool ok = out.put16(64) && out.put16(2) && out.put32(1) /* SERIAL_SP_SERIALCOMM */ && out.put32(0) && out.put32(0) && out.put32(0) && out.put32(kBaudUser) &&
                out.put32(1) /* SERIAL_SP_RS232 */ && out.put32(kCapabilities) && out.put32(kSettable) && out.put32(kSettableBaud) && out.put16(0x000F) &&
                out.put16(0x0001 | 0x0002 | 0x0004 | 0x0100 | 0x0200 | 0x0400 | 0x0800 | 0x1000) && out.put32(0) && out.put32(port_->receive_queue_size()) &&
                out.put32(0) && out.put32(0) && out.put_zeros(4);
      return done(ok ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case serial_ioctl::kConfigSize: return answer32(0);   // (serial.sys keeps no provider configuration)
    case serial_ioctl::kSetQueueSize: {   // SERIAL_QUEUE_SIZE: InSize, OutSize (the output has no queue of a fixed size: ignored, as serial.sys)
      if (!need_in(8)) return done(ntstatus::kBufferTooSmall);
      const uint32_t in_size = in.le32();
      if (in_size <= port_->receive_queue_size()) return done(ntstatus::kSuccess);
      return done(port_->set_receive_queue_size(in_size) ? ntstatus::kSuccess : ntstatus::kInsufficientResources);
    }
    case serial_ioctl::kGetModemControl: {
      uint8_t mcr = 0;
      if (!port_->modem_control(&mcr)) return done(ntstatus::kInvalidDeviceRequest);   // (no such register: a USB adapter)
      return answer32(mcr);
    }
    case serial_ioctl::kSetModemControl:
      if (!need_in(4)) return done(ntstatus::kBufferTooSmall);
      return done(port_->set_modem_control(static_cast<uint8_t>(in.le32())) ? ntstatus::kSuccess : ntstatus::kInvalidDeviceRequest);
    case serial_ioctl::kSetFifoControl:
      if (!need_in(4)) return done(ntstatus::kBufferTooSmall);
      return done(port_->set_fifo_control(static_cast<uint8_t>(in.le32())) ? ntstatus::kSuccess : ntstatus::kInvalidDeviceRequest);
    case serial_ioctl::kGetStats: {
      // SERIALPERF_STATS: ReceivedCount, TransmittedCount, FrameErrorCount, SerialOverrunErrorCount, BufferOverrunErrorCount, ParityErrorCount.
      if (output_length < 24) return done(ntstatus::kBufferTooSmall);
      const hardware::SerialStatistics st = port_->statistics();
      const bool ok = out.put32(static_cast<uint32_t>(st.bytes_received)) && out.put32(static_cast<uint32_t>(st.bytes_sent)) &&
                      out.put32(static_cast<uint32_t>(st.framing_errors)) && out.put32(static_cast<uint32_t>(st.overruns - st.queue_overruns)) &&
                      out.put32(static_cast<uint32_t>(st.queue_overruns)) && out.put32(static_cast<uint32_t>(st.parity_errors));
      return done(ok ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case serial_ioctl::kClearStats: {
      port_->clear_statistics();
      const hardware::SerialStatistics st = port_->statistics();
      last_received_ = st.bytes_received;
      last_errors_seen_ = st.overruns + st.parity_errors + st.framing_errors;
      last_breaks_ = st.breaks;
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kLsrMstInsert: {
      if (!need_in(1)) return done(ntstatus::kBufferTooSmall);
      const uint8_t escape = in.u8();
      const uint32_t status = validate_handflow(s.control, s.flow, s.xon_limit, s.xoff_limit, s.xon_char, s.xoff_char, escape);
      if (status != ntstatus::kSuccess) return done(status);
      const uint8_t before = s.escape;
      s.escape = escape;
      if (!apply_options()) {
        s.escape = before;
        return done(ntstatus::kNotSupported);
      }
      return done(ntstatus::kSuccess);
    }
    default:
      // (GET_COMMCONFIG and SET_COMMCONFIG are a modem driver's; the internal codes are not for programs)
      return done(ntstatus::kInvalidDeviceRequest);
  }
}

// --- The parallel port --------------------------------------------------------------------------------------------------------------

struct RedirectedParallelPort::Write {
  explicit Write(allocators::IAllocator& allocator) : data(allocator) {}
  uint32_t completion_id = 0;
  bool flush = false;
  ByteBuffer data;
  uint32_t pushed = 0;
  bool started = false;
  uint64_t deadline = 0, sent_before = 0;
};

RedirectedParallelPort::RedirectedParallelPort(allocators::IAllocator& allocator, SharedPointer<hardware::IParallelPort> port, StringView name,
                                               uint32_t device_id, IIoCompletions& completions)
    : allocator_(allocator), port_(util::move(port)), device_id_(device_id), completions_(completions), writes_(allocator) {
  uint32_t n = 0;
  for (char c : name) {
    if (n + 1 >= sizeof name_) break;
    name_[n++] = static_cast<uint8_t>(c);
  }
}

RedirectedParallelPort::~RedirectedParallelPort() { close_all(); }

void RedirectedParallelPort::close_all() {
  writes_.clear();
  if (open_) port_->close();
  open_ = false;
}

bool RedirectedParallelPort::busy() const { return writes_.count() != 0; }

bool RedirectedParallelPort::reply_status(uint32_t completion_id, uint32_t status, uint32_t padding) {
  const uint8_t zeros[8] = {};
  return reply(completion_id, status, ConstByteView(zeros, padding));
}

bool RedirectedParallelPort::handle(const DeviceIoRequest& request, uint64_t now_ms) {
  const uint32_t id = request.completion_id;
  if (request.major == irp::kCreate) {
    ByteReader r(request.body);
    r.le32();
    r.le64();
    r.le32();
    r.le32();
    r.le32();
    const uint32_t options = r.le32();
    if (!r.ok()) [[unlikely]] return reply_status(id, ntstatus::kInvalidParameter, 5);
    if (options & kDirectoryFile) return reply_status(id, ntstatus::kNotADirectory, 5);
    if (open_) return reply_status(id, ntstatus::kAccessDenied, 5);
    if (!port_->present()) return reply_status(id, ntstatus::kNoSuchDevice, 5);
    if (!port_->open()) return reply_status(id, ntstatus::kAccessDenied, 5);   // (somebody on this computer has it)
    open_ = true;
    read_mode_ = 0;
    write_mode_ = hardware::ParallelMode::kCentronics;
    if (next_file_ == 0) next_file_ = 1;
    file_id_ = next_file_++;
    const uint8_t answer[5] = {static_cast<uint8_t>(file_id_), static_cast<uint8_t>(file_id_ >> 8), static_cast<uint8_t>(file_id_ >> 16),
                               static_cast<uint8_t>(file_id_ >> 24), 0};
    return reply(id, ntstatus::kSuccess, ConstByteView(answer, sizeof answer));
  }
  if (!open_ || request.file_id != file_id_) [[unlikely]] return reply_status(id, ntstatus::kInvalidHandle, request.major == irp::kRead ? 4 : 5);
  switch (request.major) {
    case irp::kClose: {
      if (!cancel_writes()) return false;
      port_->close();
      open_ = false;
      return reply_status(id, ntstatus::kSuccess, 5);
    }
    case irp::kRead: return read(request);
    case irp::kWrite:
    case irp::kFlushBuffers: {
      UniquePointer<Write> w = UniquePointer<Write>::make(allocator_, allocator_);
      if (!w) [[unlikely]] return reply_status(id, ntstatus::kNoMemory, 5);
      w->completion_id = id;
      if (request.major == irp::kWrite) {
        ByteReader r(request.body);
        const uint32_t length = r.le32();
        r.le64();
        r.skip(20);
        const ConstByteView data = r.take(length);
        if (!r.ok() || length > kMaxTransfer) [[unlikely]] return reply_status(id, ntstatus::kInvalidParameter, 5);
        if (length == 0) return reply_status(id, ntstatus::kSuccess, 5);
        if (!w->data.append(data)) [[unlikely]] return reply_status(id, ntstatus::kNoMemory, 5);
      } else {
        if (writes_.count() == 0) return reply_status(id, ntstatus::kSuccess, 5);
        w->flush = true;
      }
      if (writes_.count() >= kMaxPending) return reply_status(id, ntstatus::kInsufficientResources, 5);
      if (!writes_.push_back(util::move(w))) [[unlikely]] return reply_status(id, ntstatus::kNoMemory, 5);
      return poll(now_ms);
    }
    case irp::kDeviceControl: return control(request);
    default: return reply_status(id, ntstatus::kInvalidDeviceRequest, 4);
  }
}

bool RedirectedParallelPort::cancel_writes() {
  if (writes_.count() && writes_[0]->started) port_->discard_output();
  while (writes_.count()) {
    const uint32_t completion = writes_[0]->completion_id;
    (void)writes_.remove_at(0);
    if (!reply_status(completion, ntstatus::kCancelled, 5)) return false;
  }
  return true;
}

bool RedirectedParallelPort::poll(uint64_t now_ms) {
  while (writes_.count()) {
    Write& w = *writes_[0];
    const uint32_t completion = w.completion_id;
    if (w.flush) {
      (void)writes_.remove_at(0);
      if (!reply_status(completion, ntstatus::kSuccess, 5)) return false;
      continue;
    }
    if (!w.started) {
      w.started = true;
      w.sent_before = port_->statistics().bytes_sent;
      const uint64_t total = total_timeout(write_multiplier_ms_, write_constant_ms_, static_cast<uint32_t>(w.data.size()));
      w.deadline = total ? now_ms + total : 0;
    }
    if (w.pushed < w.data.size()) w.pushed += port_->write(w.data.view().subview(w.pushed));
    uint32_t status = kMaxUlong;
    uint32_t sent = static_cast<uint32_t>(w.data.size());
    if (!port_->present()) {
      status = ntstatus::kNoSuchDevice;
    } else if (w.pushed == w.data.size() && !port_->transmit_pending()) {
      status = ntstatus::kSuccess;
    } else if (w.deadline && now_ms >= w.deadline) {
      // The peripheral did not take it all in time (parallel.sys: the write total timeout): what is left is not sent.
      const uint64_t moved = port_->statistics().bytes_sent - w.sent_before;
      sent = moved < w.pushed ? static_cast<uint32_t>(moved) : w.pushed;
      port_->discard_output();
      status = ntstatus::kIoTimeout;
    }
    if (status == kMaxUlong) return true;
    if (status != ntstatus::kSuccess && status != ntstatus::kIoTimeout) sent = 0;
    const uint8_t answer[5] = {static_cast<uint8_t>(sent), static_cast<uint8_t>(sent >> 8), static_cast<uint8_t>(sent >> 16), static_cast<uint8_t>(sent >> 24), 0};
    (void)writes_.remove_at(0);
    if (!reply(completion, status, ConstByteView(answer, sizeof answer))) return false;
  }
  return true;
}

namespace {
uint32_t parallel_status(hardware::ParallelResult result) {
  switch (result) {
    case hardware::ParallelResult::Ok: return ntstatus::kSuccess;
    case hardware::ParallelResult::NotSupported: return ntstatus::kInvalidDeviceRequest;   // (the peripheral has no reverse channel)
    case hardware::ParallelResult::Timeout: return ntstatus::kIoTimeout;
    case hardware::ParallelResult::NoDevice: return ntstatus::kNoSuchDevice;
    case hardware::ParallelResult::OutOfMemory: return ntstatus::kNoMemory;
  }
  return ntstatus::kUnsuccessful;
}
}  // namespace

bool RedirectedParallelPort::read(const DeviceIoRequest& request) {
  ByteReader r(request.body);
  const uint32_t length = r.le32();
  if (!r.ok() || length > kMaxTransfer) [[unlikely]] return reply_status(request.completion_id, ntstatus::kInvalidParameter, 4);
  ByteBuffer out(allocator_);
  if (!out.put32(0) || !out.append_unwritten(length)) [[unlikely]] return reply_status(request.completion_id, ntstatus::kNoMemory, 4);
  uint32_t got = 0;
  const hardware::ParallelResult result = length ? port_->read(out.writable_view().subview(4, length), &got) : hardware::ParallelResult::Ok;
  if (result != hardware::ParallelResult::Ok) return reply_status(request.completion_id, parallel_status(result), 4);
  read_mode_ = hardware::ParallelMode::kNibble;
  out.truncate(4 + uint64_t{got});
  (void)out.patch32(0, got);
  return reply(request.completion_id, ntstatus::kSuccess, out.view());
}

bool RedirectedParallelPort::control(const DeviceIoRequest& request) {
  ByteReader r(request.body);
  const uint32_t output_length = r.le32();
  const uint32_t input_length = r.le32();
  const uint32_t code = r.le32();
  r.skip(20);
  const ConstByteView input = r.take(input_length);
  const uint32_t id = request.completion_id;
  if (!r.ok()) [[unlikely]] return reply_status(id, ntstatus::kInvalidParameter, 4);
  ByteReader in(input);
  ByteBuffer out(allocator_);
  if (!out.put32(0)) [[unlikely]] return reply_status(id, ntstatus::kNoMemory, 4);
  auto done = [&](uint32_t status) -> bool {
    if (status != ntstatus::kSuccess) return reply_status(id, status, 4);
    if (out.size() - 4 > output_length) [[unlikely]] return reply_status(id, ntstatus::kBufferTooSmall, 4);
    (void)out.patch32(0, static_cast<uint32_t>(out.size() - 4));
    return reply(id, ntstatus::kSuccess, out.view());
  };
  // The IEEE 1284 Device ID: the string after its two-byte big-endian length.
  auto device_id = [&](ByteBuffer* raw) -> uint32_t { return parallel_status(port_->read_device_id(raw)); };
  switch (code) {
    case parallel_ioctl::kQueryInformation: {   // PAR_QUERY_INFORMATION: Status
      if (output_length < 1) return done(ntstatus::kBufferTooSmall);
      uint8_t status = 0;
      if (!port_->present()) {
        status = kParNotConnected;
      } else {
        const uint8_t lines = port_->status();
        using hardware::ParallelStatus;
        if (lines & ParallelStatus::kBusy) status |= kParBusy;
        if (lines & ParallelStatus::kSelected) status |= kParSelected;
        else status |= kParOffLine;
        if (lines & ParallelStatus::kPaperOut) status |= kParPaperEmpty;
        // (busy, in error and not selected all at once: what a printer that is switched off shows on its lines)
        if ((lines & (ParallelStatus::kBusy | ParallelStatus::kError | ParallelStatus::kSelected)) == (ParallelStatus::kBusy | ParallelStatus::kError))
          status |= kParPowerOff;
      }
      if (port_->auto_feed()) status |= kParAutofeed;
      return done(out.put8(status) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case parallel_ioctl::kSetInformation: {   // PAR_SET_INFORMATION: Init
      if (input_length < 1) return done(ntstatus::kBufferTooSmall);
      const uint8_t init = in.u8();
      if (init & ~(kParInit | kParAutofeed)) return done(ntstatus::kInvalidParameter);
      if (init & kParInit) port_->reset_peripheral();
      port_->set_auto_feed((init & kParAutofeed) != 0);
      return done(ntstatus::kSuccess);
    }
    case parallel_ioctl::kQueryDeviceId:
    case parallel_ioctl::kQueryDeviceIdSize:
    case parallel_ioctl::kQueryRawDeviceId: {
      ByteBuffer raw(allocator_);
      const uint32_t status = device_id(&raw);
      if (status != ntstatus::kSuccess) return done(status);
      const ConstByteView text = raw.size() >= 2 ? raw.view().subview(2) : ConstByteView();
      if (code == parallel_ioctl::kQueryDeviceIdSize) {   // PAR_DEVICE_ID_SIZE_INFORMATION: DeviceIdSize (with the terminating zero)
        if (output_length < 4) return done(ntstatus::kBufferTooSmall);
        return done(out.put32(static_cast<uint32_t>(text.size() + 1)) ? ntstatus::kSuccess : ntstatus::kNoMemory);
      }
      const ConstByteView id_bytes = code == parallel_ioctl::kQueryRawDeviceId ? raw.view() : text;
      if (output_length < id_bytes.size() + 1) return done(ntstatus::kBufferTooSmall);
      return done(out.append(id_bytes) && out.put8(0) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case parallel_ioctl::kIeee1284GetMode:   // PARCLASS_NEGOTIATION_MASK: usReadMask, usWriteMask
      if (output_length < 4) return done(ntstatus::kBufferTooSmall);
      return done(out.put16(read_mode_) && out.put16(write_mode_) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    case parallel_ioctl::kGetDefaultModes:
    case parallel_ioctl::kGetDeviceCaps:
      // What the port can: compatibility (and Centronics) forward, nibble mode back.
      if (output_length < 4) return done(ntstatus::kBufferTooSmall);
      return done(out.put16(hardware::ParallelMode::kNibble) &&
                          out.put16(code == parallel_ioctl::kGetDefaultModes ? hardware::ParallelMode::kCentronics
                                                                             : hardware::ParallelMode::kCentronics | hardware::ParallelMode::kCompatibility)
                      ? ntstatus::kSuccess
                      : ntstatus::kNoMemory);
    case parallel_ioctl::kIeee1284Negotiate: {
      if (input_length < 4) return done(ntstatus::kBufferTooSmall);
      if (output_length < 4) return done(ntstatus::kBufferTooSmall);
      const uint16_t read = static_cast<uint16_t>(in.le16()), write = static_cast<uint16_t>(in.le16());
      constexpr uint16_t kForward = hardware::ParallelMode::kCentronics | hardware::ParallelMode::kCompatibility;
      if ((read && !(read & hardware::ParallelMode::kNibble)) || (write && !(write & kForward))) return done(ntstatus::kInvalidDeviceRequest);
      if (read) read_mode_ = hardware::ParallelMode::kNibble;
      if (write) write_mode_ = write & hardware::ParallelMode::kCompatibility ? hardware::ParallelMode::kCompatibility : hardware::ParallelMode::kCentronics;
      return done(out.put16(read_mode_) && out.put16(write_mode_) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case parallel_ioctl::kPing: return done(port_->present() ? ntstatus::kSuccess : ntstatus::kNoSuchDevice);
    case parallel_ioctl::kIsPortFree:   // BOOLEAN: this handle holds the port, nobody else waits for it
      if (output_length < 1) return done(ntstatus::kBufferTooSmall);
      return done(out.put8(1) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    case parallel_ioctl::kQueryLocation: {   // the port's name, as a zero-terminated string ("LPT1")
      uint32_t n = 0;
      while (n < sizeof name_ && name_[n]) ++n;
      if (output_length < n + 1) return done(ntstatus::kBufferTooSmall);
      return done(out.append(ConstByteView(name_, n)) && out.put8(0) ? ntstatus::kSuccess : ntstatus::kNoMemory);
    }
    case serial_ioctl::kSetTimeouts: {   // (parallel.sys takes SERIAL_TIMEOUTS too, for SetCommTimeouts on LPTn: the write part counts)
      if (input_length < 20) return done(ntstatus::kBufferTooSmall);
      read_interval_ = in.le32(), read_multiplier_ = in.le32(), read_constant_ = in.le32();
      write_multiplier_ms_ = in.le32(), write_constant_ms_ = in.le32();
      return done(ntstatus::kSuccess);
    }
    case serial_ioctl::kGetTimeouts:
      if (output_length < 20) return done(ntstatus::kBufferTooSmall);
      return done(out.put32(read_interval_) && out.put32(read_multiplier_) && out.put32(read_constant_) && out.put32(write_multiplier_ms_) &&
                          out.put32(write_constant_ms_)
                      ? ntstatus::kSuccess
                      : ntstatus::kNoMemory);
    default:
      // (the EPP and ECP codes - addresses, host recovery - and the test codes: a compatibility mode port has none of it)
      return done(ntstatus::kInvalidDeviceRequest);
  }
}

// --- The ports of a session -----------------------------------------------------------------------------------------------------------

RedirectedPorts::RedirectedPorts(allocators::IAllocator& allocator, IRedirectedPorts& source, uint32_t first_id, IIoCompletions& completions)
    : allocator_(allocator), source_(source), first_id_(first_id), completions_(completions) {}

RedirectedPorts::~RedirectedPorts() = default;

bool RedirectedPorts::initialize() {
  const uint32_t serial = source_.serial_port_count();
  for (uint32_t i = 0; i < serial && serial_count_ < kMaxSerial; ++i) {
    SharedPointer<hardware::ISerialPort> port = source_.serial_port(i);
    if (!port) continue;
    UniquePointer<RedirectedSerialPort> p =
        UniquePointer<RedirectedSerialPort>::make(allocator_, allocator_, util::move(port), first_id_ + serial_count_, completions_);
    if (!p) [[unlikely]] return false;
    serial_accepted_[serial_count_] = true;
    serial_[serial_count_++] = util::move(p);
  }
  const uint32_t parallel = source_.parallel_port_count();
  for (uint32_t i = 0; i < parallel && parallel_count_ < kMaxParallel; ++i) {
    SharedPointer<hardware::IParallelPort> port = source_.parallel_port(i);
    if (!port) continue;
    char name[5] = {'L', 'P', 'T', static_cast<char>('1' + parallel_count_), 0};
    UniquePointer<RedirectedParallelPort> p = UniquePointer<RedirectedParallelPort>::make(allocator_, allocator_, util::move(port), StringView(name),
                                                                                          first_id_ + kMaxSerial + parallel_count_, completions_);
    if (!p) [[unlikely]] return false;
    parallel_accepted_[parallel_count_] = true;
    parallel_[parallel_count_++] = util::move(p);
  }
  return true;
}

bool RedirectedPorts::announce(ByteBuffer* pdu) const {
  // DEVICE_ANNOUNCE: DeviceType, DeviceId, PreferredDosName (8 bytes of ASCII, zero-padded), DeviceDataLength (0 for a port).
  auto entry = [&](uint32_t type, uint32_t id, const char* prefix, uint32_t number) {
    uint8_t dos[8] = {static_cast<uint8_t>(prefix[0]), static_cast<uint8_t>(prefix[1]), static_cast<uint8_t>(prefix[2])};
    if (number >= 10) dos[3] = static_cast<uint8_t>('0' + number / 10), dos[4] = static_cast<uint8_t>('0' + number % 10);
    else dos[3] = static_cast<uint8_t>('0' + number);
    return pdu->put32(type) && pdu->put32(id) && pdu->append(ConstByteView(dos, sizeof dos)) && pdu->put32(0);
  };
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (!entry(kDeviceSerial, serial_[i]->device_id(), "COM", i + 1)) [[unlikely]] return false;
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (!entry(kDeviceParallel, parallel_[i]->device_id(), "LPT", i + 1)) [[unlikely]] return false;
  return true;
}

bool RedirectedPorts::owns(uint32_t device_id) const {
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (serial_[i]->device_id() == device_id) return true;
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (parallel_[i]->device_id() == device_id) return true;
  return false;
}

void RedirectedPorts::accepted(uint32_t device_id, bool yes) {
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (serial_[i]->device_id() == device_id) serial_accepted_[i] = yes;
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (parallel_[i]->device_id() == device_id) parallel_accepted_[i] = yes;
}

bool RedirectedPorts::handle(const DeviceIoRequest& request, uint64_t now_ms) {
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (serial_[i]->device_id() == request.device_id && serial_accepted_[i]) return serial_[i]->handle(request, now_ms);
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (parallel_[i]->device_id() == request.device_id && parallel_accepted_[i]) return parallel_[i]->handle(request, now_ms);
  const uint8_t zeros[5] = {};
  return completions_.complete(request.device_id, request.completion_id, ntstatus::kNoSuchDevice, ConstByteView(zeros, sizeof zeros));
}

bool RedirectedPorts::poll(uint64_t now_ms) {
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (!serial_[i]->poll(now_ms)) return false;
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (!parallel_[i]->poll(now_ms)) return false;
  return true;
}

bool RedirectedPorts::busy() const {
  for (uint32_t i = 0; i < serial_count_; ++i)
    if (serial_[i]->busy()) return true;
  for (uint32_t i = 0; i < parallel_count_; ++i)
    if (parallel_[i]->busy()) return true;
  return false;
}

}  // namespace network::remote::rdp
