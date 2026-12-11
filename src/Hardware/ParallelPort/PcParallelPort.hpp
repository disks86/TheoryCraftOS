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

// A PC parallel port in standard (SPP) mode: three registers at an I/O base (0x378 for LPT1 on most machines and in QEMU, 0x278, and 0x3BC
// on old monochrome adapters). The data register drives the eight data lines; the status register reads the peripheral's lines (Busy, nAck,
// PError, Select, nFault); the control register drives nStrobe, nAutoFd, nInit and nSelectIn, and turns the data lines around (bit 5, which SPP output keeps clear).
//
// Output uses the IEEE 1284 compatibility mode ("Centronics") handshake, polled: data on the lines, nStrobe pulsed, the peripheral answers
// with Busy and an nAck pulse. Input uses the nibble mode reverse channel, entered and left by IEEE 1284 negotiation, which every IEEE 1284
// peripheral has; the Device ID is read the same way.
//
// The registers are reached through an ISerialPortIo (the generic 8-bit port I/O of the legacy port drivers: the x86 I/O instructions on
// the machine, a fake in the tests), and the microsecond waits the handshakes need through an IParallelPortTiming.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/ParallelPort/IParallelPort.hpp"
#include "Hardware/SerialPort/SerialRing.hpp"
#include "Hardware/SerialPort/Uart16550.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

// Busy waits of a few microseconds (the setup and pulse times of the handshakes, and the steps of the bounded waits).
class IParallelPortTiming {
 public:
  virtual void delay_us(uint32_t us) = 0;

 protected:
  constexpr IParallelPortTiming() = default;
  ~IParallelPortTiming() = default;
};

class PcParallelPort final : public IParallelPort {
 public:
  static constexpr uint16_t kLpt1 = 0x378, kLpt2 = 0x278, kLpt3 = 0x3BC;
  static constexpr uint32_t kQueueBytes = 4096;
  static constexpr uint32_t kPollLimit = 512;              // bytes handed over per poll(), so a fast peripheral cannot hold the caller
  // After a strobe: how long the peripheral is waited for. One that shows neither Busy nor nAck in this time did not take the byte (a
  // timeout); one still busy at the end gets the next byte in a later poll. (500 us, as Linux spins before it sleeps.)
  static constexpr uint32_t kAckTimeoutUs = 500;
  static constexpr uint32_t kTimeoutBackoffPolls = 20;     // polls skipped after such a timeout, so a dead peripheral does not cost a core
  static constexpr uint32_t kNegotiationTimeoutUs = 35000; // IEEE 1284 tL: the peripheral's answer to a negotiation request
  static constexpr uint32_t kHandshakeTimeoutUs = 35000;   // any other step of the IEEE 1284 handshakes
  static constexpr uint32_t kResetPulseUs = 60;            // nInit low (IEEE 1284: at least 50 us)
  static constexpr uint32_t kMaxDeviceIdBytes = 0xFFFF + 2;

  PcParallelPort(allocators::IAllocator& allocator, ISerialPortIo& io, IParallelPortTiming& timing, uint16_t base,
                 const char* name = "parallel port")
      : allocator_(allocator), io_(io), timing_(timing), base_(base), name_(name) {}
  ~PcParallelPort() { shutdown(); }
  PcParallelPort(const PcParallelPort&) = delete;
  PcParallelPort& operator=(const PcParallelPort&) = delete;

  const char* name() const override { return name_; }
  bool initialize() override;
  bool present() const override;
  void shutdown() override;

  bool open() override;
  void close() override;
  bool is_open() const override;

  uint32_t write(ConstByteView data) override;
  uint32_t bytes_writable() const override;
  bool transmit_pending() const override;
  void discard_output() override;
  void poll() override;

  uint8_t status() const override;
  void reset_peripheral() override;
  void set_auto_feed(bool on) override;
  bool auto_feed() const override;

  // Both work on a port that is present whether it is open or not (asking a printer for its Device ID does not claim it).
  ParallelResult read(ByteView out, uint32_t* got) override;
  ParallelResult read_device_id(ByteBuffer* out) override;

  ParallelStatistics statistics() const override;

  uint16_t base() const { return base_; }

 private:
  uint8_t raw_status() const { return io_.read8(static_cast<uint16_t>(base_ + 1)); }
  void set_data(uint8_t value) { io_.write8(base_, value); }
  void set_control(uint8_t value) { io_.write8(static_cast<uint16_t>(base_ + 2), value); }
  uint8_t idle_control() const;
  // Reads the status register until (status & mask) == value, for at most about `timeout_us`; false if it never did.
  [[nodiscard]] bool wait_status(uint8_t mask, uint8_t value, uint32_t timeout_us);
  void poll_locked();
  [[nodiscard]] ParallelResult negotiate(uint8_t extensibility);
  [[nodiscard]] bool terminate();   // back to compatibility mode; false if the peripheral did not answer
  [[nodiscard]] ParallelResult read_nibbles(ByteView out, uint32_t* got);

  allocators::IAllocator& allocator_;
  ISerialPortIo& io_;
  IParallelPortTiming& timing_;
  uint16_t base_;
  const char* name_;
  bool present_ = false, open_ = false, auto_feed_ = false;
  uint32_t backoff_ = 0;   // polls left before transmitting again after a timeout
  SerialRing tx_;
  ParallelStatistics stats_;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware
