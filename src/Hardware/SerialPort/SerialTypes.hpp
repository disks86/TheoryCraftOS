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

// What a serial line is, whatever it hangs off (a 16550 UART, a USB CDC-ACM device): its framing, its modem lines and its counters.
#pragma once
#include <stdint.h>

namespace hardware {

enum class SerialParity : uint8_t { None, Odd, Even, Mark, Space };
enum class SerialStopBits : uint8_t { One, Two };   // (two means 1.5 for five data bits, as on a UART)
enum class SerialFlowControl : uint8_t { None, RtsCts };

struct SerialConfig {
  uint32_t baud = 115200;
  uint8_t data_bits = 8;   // 5 to 8
  SerialParity parity = SerialParity::None;
  SerialStopBits stop_bits = SerialStopBits::One;
  SerialFlowControl flow_control = SerialFlowControl::None;

  bool valid() const { return baud != 0 && data_bits >= 5 && data_bits <= 8; }
};

// The modem lines as they are now, one bit each.
struct SerialLines {
  static constexpr uint8_t kCts = 1, kDsr = 2, kRing = 4, kCarrier = 8;   // inputs (from the other end)
  static constexpr uint8_t kRts = 16, kDtr = 32;                          // outputs (what this end drives)
};

enum class SerialState : uint8_t {
  Closed,   // not configured; no bytes move
  Open,
  Error,    // the hardware stopped answering
};

struct SerialStatistics {
  uint64_t bytes_received = 0;
  uint64_t bytes_sent = 0;
  uint64_t overruns = 0;       // received bytes lost, by the hardware or because the receive queue was full
  uint64_t queue_overruns = 0; // of those, the ones lost because the receive queue was full
  uint64_t parity_errors = 0;
  uint64_t framing_errors = 0;
  uint64_t breaks = 0;
};

// What happened on the line since it was last asked (ISerialPort::take_events): the values of Windows' SERIAL_EV_* (WaitCommEvent).
struct SerialEvent {
  static constexpr uint32_t kRxChar = 0x0001,      // a byte was put in the receive queue
                            kRxFlag = 0x0002,      // the event character (SerialOptions::event_char) was
                            kTxEmpty = 0x0004,     // the last byte queued left the transmitter
                            kCts = 0x0008, kDsr = 0x0010, kCarrier = 0x0020,   // the input line changed
                            kBreak = 0x0040,       // a break was received
                            kError = 0x0080,       // a framing, parity or overrun error
                            kRing = 0x0100,        // the ring indicator went off (the trailing edge of a ring)
                            kRx80Full = 0x0400;    // the receive queue became 80 % full
};

// Line errors, kept until taken (ISerialPort::take_errors): the values of Windows' SERIAL_ERROR_* (ClearCommError).
struct SerialError {
  static constexpr uint32_t kBreak = 0x01, kFraming = 0x02, kOverrun = 0x04, kQueueOverrun = 0x08, kParity = 0x10;
};

// Why bytes are not being sent (ISerialPort::hold_reasons): the values of Windows' SERIAL_TX_WAITING_* and SERIAL_RX_WAITING_FOR_DSR.
struct SerialHold {
  static constexpr uint32_t kCts = 0x01, kDsr = 0x02, kCarrier = 0x04,   // an output handshake line is low
                            kXon = 0x08,                                 // an XOFF was received (or SET_XOFF): waiting for XON
                            kXoffSent = 0x10,                            // this end sent XOFF and does not send on (no xoff_continue)
                            kBreak = 0x20,                               // the line is held at break
                            kDsrForReceive = 0x40;                       // DSR is low with dsr_sensitivity: received bytes are dropped
};

// How an output line is driven (Windows' DTR_CONTROL_* / RTS_CONTROL_*).
enum class SerialLineControl : uint8_t {
  Off,         // held low
  On,          // held high (set_lines() changes it)
  Handshake,   // receive flow control: high while the receive queue has room, low when it is nearly full
  Toggle,      // RTS only: high while there is something to send
};

// What a serial driver does with the bytes beyond the framing (Windows' SERIAL_HANDFLOW and SERIAL_CHARS, which serial.sys carries out in
// its interrupt handler): flow control by the modem lines and by XON / XOFF, and the special characters of the receive path.
struct SerialOptions {
  SerialLineControl dtr = SerialLineControl::On, rts = SerialLineControl::On;
  bool cts_handshake = false, dsr_handshake = false, carrier_handshake = false;   // sending waits while the line is low
  bool dsr_sensitivity = false;    // received bytes are dropped while DSR is low
  bool xon_xoff_transmit = false;  // a received XOFF stops sending until XON (the two are not put in the queue)
  bool xon_xoff_receive = false;   // XOFF is sent when the receive queue is nearly full, XON when it has room again
  bool xoff_continue = false;      // sending goes on after this end sent XOFF
  uint8_t xon_char = 0x11, xoff_char = 0x13;
  // Receive flow control (xon_xoff_receive, Handshake lines): stopped when fewer than xoff_limit bytes of the queue are free, started again
  // when no more than xon_limit bytes are in it.
  uint32_t xon_limit = 0, xoff_limit = 0;
  bool null_stripping = false;     // received zero bytes are dropped
  bool error_char_enabled = false; // a byte received with a parity or framing error (or lost to an overrun) is replaced by error_char
  uint8_t error_char = 0;
  bool break_char_enabled = false; // a received break puts break_char in the queue
  uint8_t break_char = 0;
  uint8_t event_char = 0;          // SerialEvent::kRxFlag when it is received
  // With a non-zero escape character (Windows' IOCTL_SERIAL_LSRMST_INSERT) the line and modem status go into the received bytes: the
  // escape, then SERIAL_LSRMST_ESCAPE (0: the escape character itself was received), _LSR_DATA (1, then the line status register and the
  // byte), _LSR_NODATA (2, then the line status register) or _MST (3, then the modem status register).
  uint8_t status_escape = 0;

  // Nothing beyond what every driver does (the lines held high, no flow control, no special characters).
  bool plain() const {
    return dtr == SerialLineControl::On && rts == SerialLineControl::On && !cts_handshake && !dsr_handshake && !carrier_handshake && !dsr_sensitivity &&
           !xon_xoff_transmit && !xon_xoff_receive && !null_stripping && !error_char_enabled && !break_char_enabled && status_escape == 0;
  }
};

constexpr uint8_t kLsrmstEscape = 0, kLsrmstLsrData = 1, kLsrmstLsrNoData = 2, kLsrmstMst = 3;

}  // namespace hardware
