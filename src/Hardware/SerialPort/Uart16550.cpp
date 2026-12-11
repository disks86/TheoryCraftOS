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

#include "Hardware/SerialPort/Uart16550.hpp"

namespace hardware {

namespace {
// Register offsets from the base. The first two are the divisor latch's low and high byte while LCR bit 7 (DLAB) is set.
constexpr uint8_t kData = 0, kIntEnable = 1, kFifoControl = 2, kIntId = 2, kLineControl = 3, kModemControl = 4, kLineStatus = 5,
                  kModemStatus = 6, kScratch = 7;

constexpr uint8_t kLcrDlab = 0x80, kLcrBreak = 0x40;
constexpr uint8_t kMcrDtr = 0x01, kMcrRts = 0x02, kMcrOut2 = 0x08, kMcrLoop = 0x10;
constexpr uint8_t kLsrDataReady = 0x01, kLsrOverrun = 0x02, kLsrParity = 0x04, kLsrFraming = 0x08, kLsrBreak = 0x10, kLsrThrEmpty = 0x20,
                  kLsrTransmitterEmpty = 0x40;
constexpr uint8_t kMsrDeltaCts = 0x01, kMsrDeltaDsr = 0x02, kMsrTrailingRing = 0x04, kMsrDeltaCarrier = 0x08, kMsrDeltas = 0x0F;
constexpr uint8_t kMsrCts = 0x10, kMsrDsr = 0x20, kMsrRing = 0x40, kMsrCarrier = 0x80;
constexpr uint8_t kLsrErrors = 0x1E;   // overrun, parity, framing, break
constexpr uint8_t kFcrEnable = 0x01, kFcrClearRx = 0x02, kFcrClearTx = 0x04, kFcrTrigger14 = 0xC0;
constexpr uint8_t kIirFifoBits = 0xC0;
}  // namespace

bool Uart16550::initialize() {
  kernel::ScopedMutex lock(mutex_);
  present_ = false;
  has_fifo_ = false;
  state_ = SerialState::Closed;
  // A scratch register that keeps what is written to it: floating buses read all ones (or all zeros) and fail one of these.
  set_reg(kScratch, 0xA5);
  if (reg(kScratch) != 0xA5) return false;
  set_reg(kScratch, 0x5A);
  if (reg(kScratch) != 0x5A) return false;
  // Loopback: the chip's own transmitter is fed to its receiver and the outputs are held inactive.
  set_reg(kIntEnable, 0);
  set_reg(kModemControl, kMcrLoop | kMcrRts | kMcrDtr);
  if ((reg(kModemStatus) & (kMsrCts | kMsrDsr)) != (kMsrCts | kMsrDsr)) {
    set_reg(kModemControl, 0);
    return false;
  }
  set_reg(kModemControl, 0);
  // FIFOs: the 16550A answers the enable with both FIFO bits of the interrupt id register set.
  set_reg(kFifoControl, kFcrEnable | kFcrClearRx | kFcrClearTx);
  has_fifo_ = (reg(kIntId) & kIirFifoBits) == kIirFifoBits;
  if (!has_fifo_) set_reg(kFifoControl, 0);
  if (!rx_.allocate(allocator_, kQueueBytes) || !tx_.allocate(allocator_, kQueueBytes)) [[unlikely]] {
    rx_.release(allocator_);
    tx_.release(allocator_);
    return false;
  }
  present_ = true;
  return true;
}

void Uart16550::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (present_) {
    set_reg(kIntEnable, 0);
    set_reg(kModemControl, 0);
    set_reg(kLineControl, 0);
  }
  present_ = false;
  state_ = SerialState::Closed;
  rx_.release(allocator_);
  tx_.release(allocator_);
}

bool Uart16550::program_locked(const SerialConfig& config) {
  if (!present_ || !config.valid() || config.baud > kMaxBaud) [[unlikely]] return false;
  const uint32_t divisor = (kClockHz / 16 + config.baud / 2) / config.baud;   // rounded to the nearest
  if (divisor == 0 || divisor > 0xFFFF) [[unlikely]] return false;
  uint8_t lcr = static_cast<uint8_t>(config.data_bits - 5);
  if (config.stop_bits == SerialStopBits::Two) lcr |= 0x04;
  switch (config.parity) {
    case SerialParity::None: break;
    case SerialParity::Odd: lcr |= 0x08; break;
    case SerialParity::Even: lcr |= 0x18; break;
    case SerialParity::Mark: lcr |= 0x28; break;
    case SerialParity::Space: lcr |= 0x38; break;
  }
  set_reg(kIntEnable, 0);   // polled
  set_reg(kLineControl, kLcrDlab);
  set_reg(kData, static_cast<uint8_t>(divisor & 0xFF));
  set_reg(kIntEnable, static_cast<uint8_t>(divisor >> 8));
  line_control_ = lcr;
  set_reg(kLineControl, static_cast<uint8_t>(break_on_ ? lcr | kLcrBreak : lcr));
  config_ = config;
  return true;
}

bool Uart16550::open(const SerialConfig& config) {
  kernel::ScopedMutex lock(mutex_);
  break_on_ = false;
  if (!program_locked(config)) return false;
  if (has_fifo_) set_reg(kFifoControl, kFcrEnable | kFcrClearRx | kFcrClearTx | kFcrTrigger14);
  while (reg(kLineStatus) & kLsrDataReady) reg(kData);   // old input
  reg(kLineStatus);
  rx_.clear();
  tx_.clear();
  tx_empty_ = true;
  sending_ = rx80_ = false;
  events_ = errors_ = 0;
  xoff_received_ = receive_stopped_ = xoff_sent_ = flow_char_pending_ = immediate_pending_ = false;
  mcr_extra_ = kMcrOut2;
  driven_ = kMcrDtr | kMcrRts;
  read_msr();
  msr_deltas_ = 0;
  state_ = SerialState::Open;
  update_modem_control();
  return true;
}

bool Uart16550::configure(const SerialConfig& config) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open) [[unlikely]] return false;
  return program_locked(config);
}

void Uart16550::close() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == SerialState::Closed) return;
  driven_ = 0;
  break_on_ = false;
  if (present_) {
    set_reg(kModemControl, kMcrOut2);
    set_reg(kLineControl, line_control_);   // (drops a break too)
  }
  rx_.clear();
  tx_.clear();
  immediate_pending_ = flow_char_pending_ = false;
  state_ = SerialState::Closed;
}

uint8_t Uart16550::output_lines_locked() const {
  // set_lines() decides a line the options leave On; Off holds it low; Handshake follows the receive queue; Toggle follows the sending.
  uint8_t lines = 0;
  switch (options_.dtr) {
    case SerialLineControl::On: lines |= driven_ & kMcrDtr; break;
    case SerialLineControl::Handshake: lines |= receive_stopped_ ? 0 : kMcrDtr; break;
    default: break;
  }
  switch (options_.rts) {
    case SerialLineControl::On: lines |= driven_ & kMcrRts; break;
    case SerialLineControl::Handshake: lines |= receive_stopped_ ? 0 : kMcrRts; break;
    case SerialLineControl::Toggle: lines |= tx_.size() != 0 || !tx_empty_ || immediate_pending_ ? kMcrRts : 0; break;
    default: break;
  }
  return lines;
}

void Uart16550::update_modem_control() {
  // OUT2 gates the interrupt line on a PC; it is harmless in polled mode and some emulated adapters want it.
  if (!present_ || state_ != SerialState::Open) return;
  set_reg(kModemControl, static_cast<uint8_t>(output_lines_locked() | (mcr_extra_ & ~(kMcrDtr | kMcrRts))));
}

bool Uart16550::set_options(const SerialOptions& options) {
  kernel::ScopedMutex lock(mutex_);
  if ((options.xon_xoff_transmit || options.xon_xoff_receive) && options.xon_char == options.xoff_char) [[unlikely]] return false;
  if (options.xoff_limit > rx_.capacity() || options.xon_limit > rx_.capacity()) [[unlikely]] return false;
  options_ = options;
  if (!options_.xon_xoff_transmit) xoff_received_ = false;
  // A line the options now hold high is high (serial.sys raises DTR for DTR_CONTROL_ENABLE, and so on).
  if (options_.dtr == SerialLineControl::On) driven_ |= kMcrDtr;
  if (options_.rts == SerialLineControl::On) driven_ |= kMcrRts;
  const bool receive_flow = options_.xon_xoff_receive || options_.dtr == SerialLineControl::Handshake || options_.rts == SerialLineControl::Handshake;
  if (!receive_flow) receive_stopped_ = false;
  if (!options_.xon_xoff_receive) xoff_sent_ = flow_char_pending_ = false;
  receive_flow_locked();
  update_modem_control();
  return true;
}

uint32_t Uart16550::write(ConstByteView data) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open) return 0;
  const uint32_t taken = tx_.push(data);
  poll_locked();   // (starts the bytes on their way at once)
  return taken;
}

bool Uart16550::write_immediate(uint8_t byte) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open || immediate_pending_) return false;
  immediate_ = byte;
  immediate_pending_ = true;
  poll_locked();
  return true;
}

bool Uart16550::immediate_pending() const {
  kernel::ScopedMutex lock(mutex_);
  return immediate_pending_;
}

uint32_t Uart16550::read(ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open) return 0;
  if (rx_.size() < out.size()) poll_locked();
  const uint32_t got = rx_.pop(out);
  if (got) {
    if (rx_.size() < rx_.capacity() / 10 * 8) rx80_ = false;
    receive_flow_locked();
  }
  return got;
}

uint32_t Uart16550::bytes_readable() const {
  kernel::ScopedMutex lock(mutex_);
  return rx_.size();
}

uint32_t Uart16550::bytes_writable() const {
  kernel::ScopedMutex lock(mutex_);
  return state_ == SerialState::Open ? tx_.space() : 0;
}

uint32_t Uart16550::bytes_queued_for_send() const {
  kernel::ScopedMutex lock(mutex_);
  return tx_.size();
}

bool Uart16550::transmit_pending() const {
  kernel::ScopedMutex lock(mutex_);
  return tx_.size() != 0 || !tx_empty_ || immediate_pending_;
}

void Uart16550::discard_input() {
  kernel::ScopedMutex lock(mutex_);
  rx_.clear();
  rx80_ = false;
  if (present_ && has_fifo_) set_reg(kFifoControl, kFcrEnable | kFcrClearRx | kFcrTrigger14);
  receive_flow_locked();
}

void Uart16550::discard_output() {
  kernel::ScopedMutex lock(mutex_);
  tx_.clear();
  if (present_ && has_fifo_) set_reg(kFifoControl, kFcrEnable | kFcrClearTx | kFcrTrigger14);
}

void Uart16550::set_transmit_hold(bool held) {
  kernel::ScopedMutex lock(mutex_);
  xoff_received_ = held;
  if (!held) poll_locked();
}

bool Uart16550::set_receive_queue_size(uint32_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (bytes > kMaxQueueBytes) [[unlikely]] return false;
  if (bytes <= rx_.capacity()) return true;
  return rx_.grow(allocator_, bytes);
}

uint32_t Uart16550::receive_queue_size() const {
  kernel::ScopedMutex lock(mutex_);
  return rx_.capacity();
}

bool Uart16550::modem_control(uint8_t* value) const {
  kernel::ScopedMutex lock(mutex_);
  if (!present_) [[unlikely]] return false;
  *value = reg(kModemControl);
  return true;
}

bool Uart16550::set_modem_control(uint8_t value) {
  kernel::ScopedMutex lock(mutex_);
  if (!present_ || state_ != SerialState::Open) [[unlikely]] return false;
  // The register as given (serial.sys writes it as it is): DTR and RTS become what set_lines() would have made them.
  driven_ = value & (kMcrDtr | kMcrRts);
  mcr_extra_ = static_cast<uint8_t>(value & ~(kMcrDtr | kMcrRts));
  set_reg(kModemControl, value);
  return true;
}

bool Uart16550::set_fifo_control(uint8_t value) {
  kernel::ScopedMutex lock(mutex_);
  if (!present_ || !has_fifo_) [[unlikely]] return false;
  set_reg(kFifoControl, value);
  return true;
}

void Uart16550::poll() {
  kernel::ScopedMutex lock(mutex_);
  poll_locked();
}

uint8_t Uart16550::read_msr() const {
  const uint8_t msr = reg(kModemStatus);
  msr_deltas_ |= msr & kMsrDeltas;
  msr_ = msr;
  return msr;
}

void Uart16550::process_msr_locked() {
  const uint8_t deltas = msr_deltas_;
  if (!deltas) return;
  msr_deltas_ = 0;
  if (deltas & kMsrDeltaCts) events_ |= SerialEvent::kCts;
  if (deltas & kMsrDeltaDsr) events_ |= SerialEvent::kDsr;
  if (deltas & kMsrDeltaCarrier) events_ |= SerialEvent::kCarrier;
  if (deltas & kMsrTrailingRing) events_ |= SerialEvent::kRing;
  if (options_.status_escape) {
    // (serial.sys: the escape, SERIAL_LSRMST_MST, and the register as it was read, with its delta bits)
    queue_received(options_.status_escape);
    queue_received(kLsrmstMst);
    queue_received(static_cast<uint8_t>((msr_ & ~kMsrDeltas) | deltas));
  }
}

void Uart16550::queue_received(uint8_t byte) {
  if (!rx_.push(byte)) [[unlikely]] {
    ++stats_.overruns;
    ++stats_.queue_overruns;
    errors_ |= SerialError::kQueueOverrun;
  }
}

void Uart16550::receive_locked(uint8_t byte) {
  byte = static_cast<uint8_t>(byte & (0xFFu >> (8 - config_.data_bits)));
  if (options_.dsr_sensitivity && !(msr_ & kMsrDsr)) return;   // (DSR low: the byte is not taken)
  if (options_.null_stripping && byte == 0) return;
  if (options_.xon_xoff_transmit && (byte == options_.xon_char || byte == options_.xoff_char)) {
    xoff_received_ = byte == options_.xoff_char;
    return;
  }
  events_ |= SerialEvent::kRxChar;
  if (byte == options_.event_char) events_ |= SerialEvent::kRxFlag;
  const uint64_t before = stats_.queue_overruns;
  queue_received(byte);
  if (options_.status_escape && byte == options_.status_escape) queue_received(kLsrmstEscape);
  if (stats_.queue_overruns == before) ++stats_.bytes_received;
  if (!rx80_ && rx_.size() >= rx_.capacity() / 10 * 8) {
    rx80_ = true;
    events_ |= SerialEvent::kRx80Full;
  }
}

void Uart16550::line_status_locked(uint8_t lsr) {
  // As serial.sys's SerialProcessLSR: the errors are counted and kept, and with the error or break character enabled the byte the error
  // belongs to is replaced; with the status escape the line status (and the byte) go into the received bytes instead.
  bool data_taken = false;
  if (options_.status_escape) {
    queue_received(options_.status_escape);
    if (lsr & kLsrDataReady) {
      queue_received(kLsrmstLsrData);
      queue_received(lsr);
      queue_received(reg(kData));
      ++stats_.bytes_received;
      data_taken = true;
    } else {
      queue_received(kLsrmstLsrNoData);
      queue_received(lsr);
    }
  }
  const bool replace = options_.error_char_enabled && !options_.status_escape;
  if (lsr & kLsrOverrun) {
    ++stats_.overruns;
    errors_ |= SerialError::kOverrun;
    if (replace) queue_received(options_.error_char);
  }
  if (lsr & kLsrBreak) {
    ++stats_.breaks;
    errors_ |= SerialError::kBreak;
    events_ |= SerialEvent::kBreak;
    if (options_.break_char_enabled && !options_.status_escape) queue_received(options_.break_char);
    if ((lsr & kLsrDataReady) && !data_taken) {
      reg(kData);   // (the zero byte the break left)
      data_taken = true;
    }
  } else {
    if (lsr & kLsrParity) {
      ++stats_.parity_errors;
      errors_ |= SerialError::kParity;
    }
    if (lsr & kLsrFraming) {
      ++stats_.framing_errors;
      errors_ |= SerialError::kFraming;
    }
    if ((lsr & (kLsrParity | kLsrFraming)) && replace) {
      queue_received(options_.error_char);
      if ((lsr & kLsrDataReady) && !data_taken) {
        reg(kData);
        data_taken = true;
      }
    }
  }
  if (lsr & (kLsrOverrun | kLsrParity | kLsrFraming)) events_ |= SerialEvent::kError;
  if ((lsr & kLsrDataReady) && !data_taken) receive_locked(reg(kData));
}

void Uart16550::receive_flow_locked() {
  const bool lines = options_.dtr == SerialLineControl::Handshake || options_.rts == SerialLineControl::Handshake;
  if (!options_.xon_xoff_receive && !lines) return;
  const bool was = receive_stopped_;
  if (!receive_stopped_ && rx_.space() < options_.xoff_limit) receive_stopped_ = true;
  else if (receive_stopped_ && rx_.size() <= options_.xon_limit) receive_stopped_ = false;
  if (was == receive_stopped_) return;
  if (options_.xon_xoff_receive) {
    // The XOFF (or the XON that undoes it) goes ahead of the queue; an XON replaces an XOFF that has not gone yet.
    flow_char_ = receive_stopped_ ? options_.xoff_char : options_.xon_char;
    flow_char_pending_ = true;
    if (!receive_stopped_) xoff_sent_ = false;
  }
  if (lines) update_modem_control();
}

uint32_t Uart16550::hold_locked() const {
  uint32_t hold = 0;
  if ((config_.flow_control == SerialFlowControl::RtsCts || options_.cts_handshake) && !(msr_ & kMsrCts)) hold |= SerialHold::kCts;
  if (options_.dsr_handshake && !(msr_ & kMsrDsr)) hold |= SerialHold::kDsr;
  if (options_.carrier_handshake && !(msr_ & kMsrCarrier)) hold |= SerialHold::kCarrier;
  if (xoff_received_) hold |= SerialHold::kXon;
  if (xoff_sent_ && !options_.xoff_continue) hold |= SerialHold::kXoffSent;
  if (break_on_) hold |= SerialHold::kBreak;
  if (options_.dsr_sensitivity && !(msr_ & kMsrDsr)) hold |= SerialHold::kDsrForReceive;
  return hold;
}

uint32_t Uart16550::hold_reasons() const {
  kernel::ScopedMutex lock(mutex_);
  return state_ == SerialState::Open ? hold_locked() : 0;
}

void Uart16550::poll_locked() {
  if (state_ != SerialState::Open) return;
  read_msr();
  process_msr_locked();
  // Receive: everything the chip holds, bounded.
  for (uint32_t i = 0; i < kPollLimit; ++i) {
    const uint8_t lsr = reg(kLineStatus);
    if (lsr == 0xFF) [[unlikely]] {   // the chip is gone (a card pulled out): all ones is not a status
      state_ = SerialState::Error;
      return;
    }
    if (lsr & kLsrErrors) {
      line_status_locked(lsr);
      continue;
    }
    if (!(lsr & kLsrDataReady)) break;
    receive_locked(reg(kData));
  }
  receive_flow_locked();
  // Transmit: fill the holding register (or a FIFO's worth) each time it reports empty. This end's XON / XOFF and the immediate character
  // go first and wait only for the modem lines and a break; the queue waits for every reason to hold (SerialHold).
  const uint32_t hold = hold_locked() & ~SerialHold::kDsrForReceive;
  const uint32_t line_hold = hold & (SerialHold::kCts | SerialHold::kDsr | SerialHold::kCarrier | SerialHold::kBreak);
  const uint8_t lsr = reg(kLineStatus);
  tx_empty_ = (lsr & kLsrTransmitterEmpty) != 0;
  if (lsr & kLsrThrEmpty) {
    uint32_t room = has_fifo_ ? kFifoBytes : 1;
    if (flow_char_pending_ && !line_hold) {
      set_reg(kData, flow_char_);
      if (flow_char_ == options_.xoff_char && receive_stopped_) xoff_sent_ = true;
      flow_char_pending_ = false;
      --room;
      tx_empty_ = false;
    }
    if (room && immediate_pending_ && !line_hold) {
      set_reg(kData, immediate_);
      immediate_pending_ = false;
      ++stats_.bytes_sent;
      --room;
      tx_empty_ = false;
      sending_ = true;
    }
    for (; room && !hold; --room) {
      uint8_t byte;
      if (!tx_.peek(&byte)) break;
      set_reg(kData, byte);
      tx_.pop(ByteView(&byte, 1));
      ++stats_.bytes_sent;
      tx_empty_ = false;
      sending_ = true;
    }
  }
  if (sending_ && tx_empty_ && tx_.size() == 0 && !immediate_pending_) {
    sending_ = false;
    events_ |= SerialEvent::kTxEmpty;
  }
  if (options_.rts == SerialLineControl::Toggle) update_modem_control();
}

uint32_t Uart16550::take_events() {
  kernel::ScopedMutex lock(mutex_);
  poll_locked();
  const uint32_t events = events_;
  events_ = 0;
  return events;
}

uint32_t Uart16550::take_errors() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t errors = errors_;
  errors_ = 0;
  return errors;
}

uint8_t Uart16550::lines() const {
  kernel::ScopedMutex lock(mutex_);
  if (!present_) return 0;
  const uint8_t msr = read_msr();
  const uint8_t out = state_ == SerialState::Open ? output_lines_locked() : 0;
  uint8_t result = out & kMcrRts ? SerialLines::kRts : 0;
  if (out & kMcrDtr) result |= SerialLines::kDtr;
  if (msr & kMsrCts) result |= SerialLines::kCts;
  if (msr & kMsrDsr) result |= SerialLines::kDsr;
  if (msr & kMsrRing) result |= SerialLines::kRing;
  if (msr & kMsrCarrier) result |= SerialLines::kCarrier;
  return result;
}

void Uart16550::set_lines(uint8_t lines) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open) return;
  driven_ = static_cast<uint8_t>((lines & SerialLines::kRts ? kMcrRts : 0) | (lines & SerialLines::kDtr ? kMcrDtr : 0));
  update_modem_control();
}

void Uart16550::set_break(bool on) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SerialState::Open) return;
  break_on_ = on;
  set_reg(kLineControl, static_cast<uint8_t>(on ? line_control_ | kLcrBreak : line_control_));
}

SerialStatistics Uart16550::statistics() const {
  kernel::ScopedMutex lock(mutex_);
  return stats_;
}

void Uart16550::clear_statistics() {
  kernel::ScopedMutex lock(mutex_);
  stats_ = SerialStatistics();
}

}  // namespace hardware
