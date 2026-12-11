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

#include "Hardware/ParallelPort/PcParallelPort.hpp"

namespace hardware {

namespace {
constexpr uint8_t kControl = 2;

// The control register. nStrobe, nAutoFd and nSelectIn are inverted by the adapter (a 1 drives the line low, asserting it); nInit is not
// (a 0 drives it low). Bit 5 (data lines as inputs, on bidirectional adapters) stays clear.
constexpr uint8_t kCtrlStrobe = 0x01, kCtrlAutoFd = 0x02, kCtrlInit = 0x04, kCtrlSelectIn = 0x08;
constexpr uint8_t kCtrlLines = 0x0F;   // the bits every adapter reads back as written

// The status register: the line levels, except Busy, which the adapter inverts (bit 7 set while the peripheral is not busy).
constexpr uint8_t kStsError = 0x08, kStsSelect = 0x10, kStsPaperOut = 0x20, kStsAck = 0x40, kStsNotBusy = 0x80;

// IEEE 1284 extensibility request values.
constexpr uint8_t kRequestNibble = 0x00, kRequestDeviceId = 0x04;

// The status register as ParallelStatus conditions: Busy, nAck and nFault are turned around so each bit is set while its condition holds.
constexpr uint8_t normalize_status(uint8_t raw) {
  return static_cast<uint8_t>((raw ^ (kStsNotBusy | kStsAck | kStsError)) & (kStsNotBusy | kStsAck | kStsPaperOut | kStsSelect | kStsError));
}
static_assert(normalize_status(0xDF) == ParallelStatus::kSelected, "an idle, online printer is only selected");
static_assert(normalize_status(0x07) == (ParallelStatus::kBusy | ParallelStatus::kAck | ParallelStatus::kError), "inverted lines");

// The four bits a nibble mode peripheral puts on nFault, Select, PError and Busy (data bits 0 to 3; Busy reads inverted).
constexpr uint8_t status_nibble(uint8_t raw) {
  return static_cast<uint8_t>(((raw >> 3) & 0x07) | ((~raw & kStsNotBusy) >> 4));
}
static_assert(status_nibble(0x00) == 0x08 && status_nibble(0xF8) == 0x07 && status_nibble(0x28) == 0x0D, "nibble lines");
}  // namespace

uint8_t PcParallelPort::idle_control() const {
  // Compatibility mode idle: nInit high, nSelectIn asserted (the peripheral is selected), nStrobe high, data lines driven.
  return static_cast<uint8_t>(kCtrlInit | kCtrlSelectIn | (auto_feed_ ? kCtrlAutoFd : 0));
}

bool PcParallelPort::wait_status(uint8_t mask, uint8_t value, uint32_t timeout_us) {
  for (uint32_t waited = 0;; ++waited) {
    if ((raw_status() & mask) == value) return true;
    if (waited >= timeout_us) return false;
    timing_.delay_us(1);
  }
}

bool PcParallelPort::initialize() {
  kernel::ScopedMutex lock(mutex_);
  present_ = false;
  open_ = false;
  backoff_ = 0;
  // The control register reads back what is written to its line bits (an empty address reads all ones, or what the bus last carried).
  const uint16_t control = static_cast<uint16_t>(base_ + kControl);
  io_.write8(control, kCtrlInit | kCtrlSelectIn);
  if ((io_.read8(control) & kCtrlLines) != (kCtrlInit | kCtrlSelectIn)) return false;
  io_.write8(control, kCtrlInit | kCtrlSelectIn | kCtrlAutoFd);
  const bool control_ok = (io_.read8(control) & kCtrlLines) == (kCtrlInit | kCtrlSelectIn | kCtrlAutoFd);
  io_.write8(control, kCtrlInit | kCtrlSelectIn);
  if (!control_ok) return false;
  // With the data lines driven (forward), the data register holds the patterns written to it.
  set_data(0xAA);
  const bool aa = io_.read8(base_) == 0xAA;
  set_data(0x55);
  const bool ok55 = io_.read8(base_) == 0x55;
  set_data(0);
  if (!aa || !ok55) return false;
  if (!tx_.allocate(allocator_, kQueueBytes)) [[unlikely]] return false;
  auto_feed_ = false;
  set_control(idle_control());
  present_ = true;
  return true;
}

bool PcParallelPort::present() const {
  kernel::ScopedMutex lock(mutex_);
  return present_;
}

void PcParallelPort::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (present_) {
    set_data(0);
    set_control(kCtrlInit | kCtrlSelectIn);   // idle, no auto feed, the data lines driven
  }
  present_ = false;
  open_ = false;
  tx_.release(allocator_);
}

bool PcParallelPort::open() {
  kernel::ScopedMutex lock(mutex_);
  if (!present_ || open_) return false;
  tx_.clear();
  backoff_ = 0;
  set_control(idle_control());
  open_ = true;
  return true;
}

void PcParallelPort::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  tx_.clear();
  backoff_ = 0;
}

bool PcParallelPort::is_open() const {
  kernel::ScopedMutex lock(mutex_);
  return open_;
}

uint32_t PcParallelPort::write(ConstByteView data) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) return 0;
  const uint32_t taken = tx_.push(data);
  poll_locked();   // (starts the bytes on their way at once)
  return taken;
}

uint32_t PcParallelPort::bytes_writable() const {
  kernel::ScopedMutex lock(mutex_);
  return open_ ? tx_.space() : 0;
}

bool PcParallelPort::transmit_pending() const {
  kernel::ScopedMutex lock(mutex_);
  return tx_.size() != 0;
}

void PcParallelPort::discard_output() {
  kernel::ScopedMutex lock(mutex_);
  tx_.clear();
}

void PcParallelPort::poll() {
  kernel::ScopedMutex lock(mutex_);
  poll_locked();
}

void PcParallelPort::poll_locked() {
  if (!open_ || tx_.size() == 0) return;
  if (backoff_ != 0) {
    --backoff_;
    return;
  }
  const uint8_t control = idle_control();
  for (uint32_t i = 0; i < kPollLimit; ++i) {
    uint8_t byte;
    if (!tx_.peek(&byte)) break;
    // A busy peripheral is not given anything: the bytes wait for the next round.
    if (!(raw_status() & kStsNotBusy)) break;
    // Data on the lines (at least 0.5 us of setup), nStrobe low for at least 0.5 us, then released (the peripheral latches the byte).
    set_data(byte);
    timing_.delay_us(1);
    set_control(static_cast<uint8_t>(control | kCtrlStrobe));
    timing_.delay_us(1);
    set_control(control);
    (void)tx_.pop(ByteView(&byte, 1));
    ++stats_.bytes_sent;
    // The peripheral answers with Busy and an nAck pulse; it is ready for the next byte once Busy drops again.
    bool answered = false, ready = false;
    for (uint32_t waited = 0;; ++waited) {
      const uint8_t s = raw_status();
      answered |= (s & (kStsNotBusy | kStsAck)) != (kStsNotBusy | kStsAck);
      if (answered && (s & kStsNotBusy)) {
        ready = true;
        break;
      }
      if (waited >= kAckTimeoutUs) break;
      timing_.delay_us(1);
    }
    if (!answered) [[unlikely]] {
      // Nothing took the strobe (no peripheral, or it is switched off): hold off for a while rather than spin on every byte.
      ++stats_.timeouts;
      backoff_ = kTimeoutBackoffPolls;
      break;
    }
    if (!ready) break;   // still working on that byte (a line feed, a page): the rest goes next round
  }
}

uint8_t PcParallelPort::status() const {
  kernel::ScopedMutex lock(mutex_);
  return present_ ? normalize_status(raw_status()) : 0;
}

void PcParallelPort::reset_peripheral() {
  kernel::ScopedMutex lock(mutex_);
  if (!present_) return;
  tx_.clear();
  backoff_ = 0;
  set_control(static_cast<uint8_t>(idle_control() & ~kCtrlInit));
  timing_.delay_us(kResetPulseUs);
  set_control(idle_control());
}

void PcParallelPort::set_auto_feed(bool on) {
  kernel::ScopedMutex lock(mutex_);
  auto_feed_ = on;
  if (present_) set_control(idle_control());
}

bool PcParallelPort::auto_feed() const {
  kernel::ScopedMutex lock(mutex_);
  return auto_feed_;
}

ParallelResult PcParallelPort::negotiate(uint8_t extensibility) {
  // Negotiation starts from compatibility mode idle: the peripheral must not be busy with a byte.
  if (!wait_status(kStsNotBusy, kStsNotBusy, kHandshakeTimeoutUs)) [[unlikely]] {
    ++stats_.timeouts;
    return ParallelResult::Timeout;
  }
  // Event 0: the extensibility request on the data lines. Event 1: nSelectIn high, nAutoFd low.
  set_data(extensibility);
  timing_.delay_us(1);
  set_control(kCtrlInit | kCtrlAutoFd);
  // Event 2: an IEEE 1284 peripheral answers with nAck low, PError high, Select high and nFault high. One that does not is not IEEE 1284.
  constexpr uint8_t kAnswerMask = kStsAck | kStsPaperOut | kStsSelect | kStsError;
  if (!wait_status(kAnswerMask, kStsPaperOut | kStsSelect | kStsError, kNegotiationTimeoutUs)) {
    set_control(idle_control());
    set_data(0);
    return ParallelResult::NotSupported;
  }
  // Event 3: nStrobe low latches the request. Event 4: nStrobe and nAutoFd high.
  set_control(kCtrlInit | kCtrlAutoFd | kCtrlStrobe);
  timing_.delay_us(1);
  set_control(kCtrlInit);
  // Events 5 and 6: the peripheral sets XFlag (Select), and nDataAvail (nFault) in the reverse modes, then raises nAck.
  if (!wait_status(kStsAck, kStsAck, kHandshakeTimeoutUs)) [[unlikely]] {
    ++stats_.timeouts;
    (void)terminate();
    return ParallelResult::Timeout;
  }
  // XFlag high accepts any request but nibble mode, which every IEEE 1284 peripheral has and which leaves XFlag low.
  if (extensibility != kRequestNibble && !(raw_status() & kStsSelect)) {
    if (!terminate()) [[unlikely]] {
      ++stats_.timeouts;
      return ParallelResult::Timeout;
    }
    return ParallelResult::NotSupported;
  }
  return ParallelResult::Ok;
}

bool PcParallelPort::terminate() {
  // Event 22: nSelectIn low, nAutoFd high. Events 23 and 24: the peripheral sets Busy and nFault, then drops nAck.
  set_control(kCtrlInit | kCtrlSelectIn);
  const bool dropped = wait_status(kStsAck, 0, kHandshakeTimeoutUs);
  // Event 25: nAutoFd low. Events 26 and 27: the peripheral returns to compatibility mode and raises nAck.
  set_control(kCtrlInit | kCtrlSelectIn | kCtrlAutoFd);
  const bool raised = dropped && wait_status(kStsAck, kStsAck, kHandshakeTimeoutUs);
  // Events 28 and 29: nAutoFd high again: compatibility mode idle.
  set_control(idle_control());
  set_data(0);
  return raised;
}

ParallelResult PcParallelPort::read_nibbles(ByteView out, uint32_t* got) {
  uint32_t count = 0;
  ParallelResult result = ParallelResult::Ok;
  const uint64_t limit = out.size() < UINT32_MAX ? out.size() : UINT32_MAX;
  while (count < limit) {
    // nDataAvail (nFault) is low while the peripheral has another byte.
    if (raw_status() & kStsError) break;
    uint8_t byte = 0;
    bool answered = true;
    for (uint32_t shift = 0; shift < 8 && answered; shift += 4) {
      // Event 7: nAutoFd (HostBusy) low: the host is ready. Events 8 and 9: the peripheral puts the nibble on the status lines, drops nAck.
      set_control(kCtrlInit | kCtrlAutoFd);
      if (!wait_status(kStsAck, 0, kHandshakeTimeoutUs)) [[unlikely]] {
        answered = false;
        break;
      }
      byte = static_cast<uint8_t>(byte | (status_nibble(raw_status()) << shift));
      // Event 10: nAutoFd high: the nibble is taken. Event 11: the peripheral raises nAck.
      set_control(kCtrlInit);
      answered = wait_status(kStsAck, kStsAck, kHandshakeTimeoutUs);
    }
    if (!answered) [[unlikely]] {
      ++stats_.timeouts;
      result = ParallelResult::Timeout;
      break;
    }
    out[count++] = byte;
  }
  stats_.bytes_received += count;
  *got = count;
  return result;
}

ParallelResult PcParallelPort::read(ByteView out, uint32_t* got) {
  if (got) *got = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!present_) [[unlikely]] return ParallelResult::NoDevice;
  if (out.size() == 0) return ParallelResult::Ok;
  ParallelResult result = negotiate(kRequestNibble);
  if (result != ParallelResult::Ok) return result;
  uint32_t count = 0;
  result = read_nibbles(out, &count);
  if (!terminate()) [[unlikely]] {
    ++stats_.timeouts;
    result = ParallelResult::Timeout;
  }
  if (got) *got = count;
  return result;
}

ParallelResult PcParallelPort::read_device_id(ByteBuffer* out) {
  if (!out) [[unlikely]] return ParallelResult::OutOfMemory;   // (nowhere to put it)
  out->clear();
  kernel::ScopedMutex lock(mutex_);
  if (!present_) [[unlikely]] return ParallelResult::NoDevice;
  // The two length bytes first, so the buffer is only grown to the size the peripheral announces.
  if (!out->reserve_more(2)) [[unlikely]] return ParallelResult::OutOfMemory;
  ParallelResult result = negotiate(kRequestDeviceId);
  if (result != ParallelResult::Ok) return result;
  uint8_t header[2] = {0, 0};
  uint32_t count = 0;
  result = read_nibbles(ByteView(header), &count);
  if (result == ParallelResult::Ok && count < 2) result = ParallelResult::NotSupported;   // it took the request, but has no ID to give
  if (result == ParallelResult::Ok) {
    (void)out->append(ConstByteView(header));   // (reserved above)
    // IEEE 1284 counts the two length bytes in the length; some peripherals leave them out and send two bytes more than it says.
    const uint32_t length = (uint32_t{header[0]} << 8) | header[1];
    const uint32_t rest = length >= 2 ? length - 2 : 0;
    if (!out->append_unwritten(rest)) [[unlikely]] {
      result = ParallelResult::OutOfMemory;
    } else {
      result = read_nibbles(out->writable_view().subview(2, rest), &count);
      out->truncate(2 + uint64_t{count});
      if (result == ParallelResult::Ok && count == rest && !(raw_status() & kStsError)) {
        uint8_t extra[2];
        result = read_nibbles(ByteView(extra), &count);
        if (!out->append(ConstByteView(extra).first(count))) [[unlikely]] result = ParallelResult::OutOfMemory;
      }
    }
  }
  if (!terminate()) [[unlikely]] {
    ++stats_.timeouts;
    if (result == ParallelResult::Ok) result = ParallelResult::Timeout;
  }
  if (result != ParallelResult::Ok && result != ParallelResult::Timeout) out->clear();
  return result;
}

ParallelStatistics PcParallelPort::statistics() const {
  kernel::ScopedMutex lock(mutex_);
  return stats_;
}

}  // namespace hardware
