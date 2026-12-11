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

#pragma once
#include "Hardware/SerialPort/SerialTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// A serial port. Like the other devices it is polled and never blocks: write() queues bytes and poll() moves them to the wire, poll() also
// takes what arrived into a receive queue that read() empties.
class ISerialPort {
 public:
  virtual const char* name() const = 0;
  // Finds out whether the hardware is there; false if not (nothing has been changed then). The port stays closed until open().
  virtual bool initialize() = 0;
  // False once the port is gone (a USB adapter that was unplugged): the queues are lost and write() takes nothing.
  virtual bool present() const { return true; }
  virtual void shutdown() = 0;

  // Applies `config` and clears both queues. False if the hardware cannot do it (see SerialConfig::valid, and the baud rate limit).
  virtual bool open(const SerialConfig& config) = 0;
  virtual void close() = 0;
  virtual SerialState state() const = 0;
  virtual const SerialConfig& config() const = 0;

  // Queues as much of `data` as fits and returns how many bytes that was (the rest is for the caller to offer again).
  virtual uint32_t write(ConstByteView data) = 0;
  // Copies out received bytes, oldest first, and returns how many.
  virtual uint32_t read(ByteView out) = 0;
  virtual uint32_t bytes_readable() const = 0;
  virtual uint32_t bytes_writable() const = 0;   // room left in the send queue
  // True while queued bytes have not all left the port.
  virtual bool transmit_pending() const = 0;
  virtual void discard_input() = 0;

  // Moves bytes between the queues and the hardware.
  virtual void poll() = 0;

  // The modem lines (SerialLines bits); set_lines() drives kRts and kDtr, the other bits are ignored.
  virtual uint8_t lines() const { return 0; }
  virtual void set_lines(uint8_t) {}
  // Holds the line at the break level until set_break(false).
  virtual void set_break(bool) {}

  virtual SerialStatistics statistics() const = 0;

  // What a full driver adds (Windows' serial.sys answers every one of these); the defaults are those of a driver that has none of it.
  //
  // Changes the framing of an open port, keeping what is queued; false if the hardware cannot do it. A driver that cannot change it on the
  // fly opens the port again (which clears the queues).
  virtual bool configure(const SerialConfig& config) { return open(config); }
  // Flow control and the special characters (SerialTypes.hpp). False (nothing changed) if the driver cannot do what is asked; a driver
  // without them takes only plain options.
  virtual bool set_options(const SerialOptions& options) { return options.plain(); }
  // Whether take_events(), take_errors() and hold_reasons() report anything: when not, a caller works out what it can from lines(),
  // statistics() and the queues.
  virtual bool reports_events() const { return false; }
  // SerialEvent bits since the last call (and clears them).
  virtual uint32_t take_events() { return 0; }
  // SerialError bits since the last call (and clears them).
  virtual uint32_t take_errors() { return 0; }
  // SerialHold bits now.
  virtual uint32_t hold_reasons() const { return 0; }
  // Bytes queued and not yet handed to the hardware.
  virtual uint32_t bytes_queued_for_send() const { return 0; }
  // Drops what is queued for sending (and what the hardware's FIFO still holds, where it can).
  virtual void discard_output() {}
  // Sends `byte` ahead of everything queued (Windows' TransmitCommChar). False if the last one has not gone yet or the driver cannot.
  virtual bool write_immediate(uint8_t byte) { (void)byte; return false; }
  virtual bool immediate_pending() const { return false; }
  // Stops (or resumes) sending as if XOFF (XON) had been received (Windows' SETXOFF / SETXON).
  virtual void set_transmit_hold(bool held) { (void)held; }
  // The receive queue holds at least `bytes` from now on (it never shrinks; what it holds is kept). False if memory ran out.
  virtual bool set_receive_queue_size(uint32_t bytes) { (void)bytes; return false; }
  virtual uint32_t receive_queue_size() const { return 0; }
  // A UART's modem control and FIFO control registers as such (Windows' IOCTL_SERIAL_GET/SET_MODEM_CONTROL, SET_FIFO_CONTROL). False if
  // the hardware has no such register.
  virtual bool modem_control(uint8_t* value) const { (void)value; return false; }
  virtual bool set_modem_control(uint8_t value) { (void)value; return false; }
  virtual bool set_fifo_control(uint8_t value) { (void)value; return false; }
  // Sets the counters of statistics() back to zero.
  virtual void clear_statistics() {}

 protected:
  constexpr ISerialPort() = default;
  ~ISerialPort() = default;
};

}  // namespace hardware
