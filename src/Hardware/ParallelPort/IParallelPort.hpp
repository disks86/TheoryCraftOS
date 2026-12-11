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

// A parallel port (the PC's LPT ports: a printer port in compatibility mode, IEEE 1284's "Centronics" handshake, with the nibble mode
// reverse channel for reading). Like the serial ports it is polled and never blocks for long: write() queues bytes and poll() hands them to
// the peripheral as fast as it takes them (strobe, then wait for it to stop being busy).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware {

// The peripheral's status lines, as conditions that are true when the bit is set (the inverted lines of the status register are already
// turned around): busy, acknowledging, out of paper, selected (online), in an error state.
struct ParallelStatus {
  static constexpr uint8_t kError = 0x08, kSelected = 0x10, kPaperOut = 0x20, kAck = 0x40, kBusy = 0x80;
};

// IEEE 1284 modes (the values of Windows' IEEE1284 mode masks: CENTRONICS, IEEE_COMPATIBILITY, NIBBLE).
struct ParallelMode {
  static constexpr uint16_t kCentronics = 0x0001, kCompatibility = 0x0002, kNibble = 0x0004;
};

enum class ParallelResult : uint8_t {
  Ok,
  NotSupported,   // the peripheral did not take the IEEE 1284 negotiation for the mode (an old printer, or no IEEE 1284 at all)
  Timeout,        // the peripheral stopped answering in the middle of a handshake
  NoDevice,       // the port is not there (any more)
  OutOfMemory,    // no memory for what the peripheral sent (read_device_id())
};

struct ParallelStatistics {
  uint64_t bytes_sent = 0;
  uint64_t bytes_received = 0;   // through the nibble mode reverse channel
  uint64_t timeouts = 0;         // handshakes the peripheral did not finish
};

class IParallelPort {
 public:
  virtual const char* name() const = 0;
  // Finds out whether the hardware is there (the data register holds what is written); false if not. The port stays closed until open().
  virtual bool initialize() = 0;
  virtual bool present() const { return true; }
  virtual void shutdown() = 0;

  // Claims the port for one user and clears its queue; false if it is open already or not there. close() lets it go.
  virtual bool open() = 0;
  virtual void close() = 0;
  virtual bool is_open() const = 0;

  // Queues as much of `data` as fits and returns how many bytes that was; poll() sends them in compatibility mode.
  virtual uint32_t write(ConstByteView data) = 0;
  virtual uint32_t bytes_writable() const = 0;   // room left in the queue
  // True while queued bytes have not all been taken by the peripheral.
  virtual bool transmit_pending() const = 0;
  // Drops what is queued and not yet sent.
  virtual void discard_output() = 0;
  // Moves queued bytes to the peripheral, as many as it takes without staying busy.
  virtual void poll() = 0;

  // The status lines now (ParallelStatus bits).
  virtual uint8_t status() const = 0;
  // Resets the peripheral: nInit held low for at least 50 microseconds (IEEE 1284), then released. Drops the queue.
  virtual void reset_peripheral() = 0;
  // The nAutoFd line (a printer then adds a line feed after each carriage return).
  virtual void set_auto_feed(bool on) = 0;
  virtual bool auto_feed() const = 0;

  // Reads what the peripheral has to say through the nibble mode reverse channel (IEEE 1284 negotiation with extensibility byte 0x00),
  // at most out.size() bytes, into *got. NotSupported if it does not negotiate nibble mode.
  virtual ParallelResult read(ByteView out, uint32_t* got) = 0;
  // The IEEE 1284 Device ID (negotiation with extensibility byte 0x04, nibble mode): the whole string with its two-byte big-endian length
  // first, as the peripheral sends it.
  virtual ParallelResult read_device_id(ByteBuffer* out) = 0;

  virtual ParallelStatistics statistics() const = 0;

 protected:
  constexpr IParallelPort() = default;
  ~IParallelPort() = default;
};

}  // namespace hardware
