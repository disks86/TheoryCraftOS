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

// A 16550 compatible UART (the COM ports of a PC: eight registers at an I/O base, 0x3F8 for COM1). initialize() looks for the chip first -
// a scratch register that does not hold what is written, or a loopback test that does not echo, means nothing is there - and finds out
// whether it has the 16-byte FIFOs (16550A and later) or only one-byte registers (8250 / 16450).
//
// The registers are reached through an ISerialPortIo (the x86 I/O instructions on the machine, a fake in the tests). The UART is polled:
// poll() empties the receive FIFO into a queue and refills the transmit FIFO from another, so a program never waits for the line.
//
// Beyond the framing it does what Windows' serial.sys does in its interrupt handler (SerialOptions): output handshakes on CTS, DSR and DCD,
// XON / XOFF both ways, receive flow control on RTS or DTR, RTS toggling, DSR sensitivity, null stripping, the error, break and event
// characters, the line and modem status inserted into the received bytes, the immediate character, and the events and errors a
// WaitCommEvent / ClearCommError asks for (the modem status register's delta bits, the line status register's error bits).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/SerialPort/ISerialPort.hpp"
#include "Hardware/SerialPort/SerialRing.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

class ISerialPortIo {
 public:
  virtual uint8_t read8(uint16_t port) = 0;
  virtual void write8(uint16_t port, uint8_t value) = 0;

 protected:
  constexpr ISerialPortIo() = default;
  ~ISerialPortIo() = default;
};

class Uart16550 final : public ISerialPort {
 public:
  static constexpr uint16_t kCom1 = 0x3F8, kCom2 = 0x2F8, kCom3 = 0x3E8, kCom4 = 0x2E8;
  static constexpr uint32_t kClockHz = 1843200;      // the crystal divided down: baud = kClockHz / 16 / divisor
  static constexpr uint32_t kMaxBaud = 115200;
  static constexpr uint32_t kQueueBytes = 4096;      // each direction
  static constexpr uint32_t kFifoBytes = 16;
  static constexpr uint32_t kPollLimit = 256;        // bytes moved per direction per poll(), so one noisy line cannot hold the caller

  Uart16550(allocators::IAllocator& allocator, ISerialPortIo& io, uint16_t base, const char* name = "16550 UART")
      : allocator_(allocator), io_(io), base_(base), name_(name) {}
  ~Uart16550() { shutdown(); }

  const char* name() const override { return name_; }
  bool initialize() override;
  void shutdown() override;

  bool open(const SerialConfig& config) override;
  void close() override;
  SerialState state() const override { return state_; }
  const SerialConfig& config() const override { return config_; }

  uint32_t write(ConstByteView data) override;
  uint32_t read(ByteView out) override;
  uint32_t bytes_readable() const override;
  uint32_t bytes_writable() const override;
  bool transmit_pending() const override;
  void discard_input() override;
  void poll() override;

  uint8_t lines() const override;
  void set_lines(uint8_t lines) override;
  void set_break(bool on) override;

  SerialStatistics statistics() const override;

  bool configure(const SerialConfig& config) override;
  bool set_options(const SerialOptions& options) override;
  bool reports_events() const override { return true; }
  uint32_t take_events() override;
  uint32_t take_errors() override;
  uint32_t hold_reasons() const override;
  uint32_t bytes_queued_for_send() const override;
  void discard_output() override;
  bool write_immediate(uint8_t byte) override;
  bool immediate_pending() const override;
  void set_transmit_hold(bool held) override;
  bool set_receive_queue_size(uint32_t bytes) override;
  uint32_t receive_queue_size() const override;
  bool modem_control(uint8_t* value) const override;
  bool set_modem_control(uint8_t value) override;
  bool set_fifo_control(uint8_t value) override;
  void clear_statistics() override;

  static constexpr uint32_t kMaxQueueBytes = 1u << 20;   // set_receive_queue_size's limit

  uint16_t base() const { return base_; }
  bool has_fifo() const { return has_fifo_; }

 private:
  uint8_t reg(uint8_t offset) const { return io_.read8(static_cast<uint16_t>(base_ + offset)); }
  void set_reg(uint8_t offset, uint8_t value) { io_.write8(static_cast<uint16_t>(base_ + offset), value); }
  void poll_locked();
  void update_modem_control();
  bool program_locked(const SerialConfig& config);   // the divisor and the line control register
  uint8_t read_msr() const;                          // the modem status register, its delta bits kept for process_msr_locked
  void process_msr_locked();                         // the events, the inserted status and the flow control of the last reads
  void line_status_locked(uint8_t lsr);              // a line status with error bits (serial.sys's SerialProcessLSR)
  void receive_locked(uint8_t byte);
  void queue_received(uint8_t byte);
  void receive_flow_locked();                        // starts or stops the other end as the receive queue fills and empties
  uint32_t hold_locked() const;
  uint8_t output_lines_locked() const;               // the RTS / DTR bits the options and set_lines() want
  allocators::IAllocator& allocator_;
  ISerialPortIo& io_;
  uint16_t base_;
  const char* name_;
  bool present_ = false, has_fifo_ = false;
  SerialState state_ = SerialState::Closed;
  SerialConfig config_;
  SerialRing rx_, tx_;
  SerialStatistics stats_;
  uint8_t line_control_ = 0, driven_ = 0;   // LCR as set; the RTS / DTR bits wanted (set_lines)
  uint8_t mcr_extra_ = 0x08;                // the modem control register's other bits (OUT2 unless set_modem_control says otherwise)
  bool tx_empty_ = true;                    // the transmit holding register (and FIFO) took everything so far
  SerialOptions options_;
  uint32_t events_ = 0, errors_ = 0;
  bool xoff_received_ = false;              // sending stopped by an XOFF (or SET_XOFF)
  bool receive_stopped_ = false;            // the other end was told to stop (XOFF sent or the handshake line dropped)
  bool xoff_sent_ = false;                  // ... and the XOFF has gone out
  bool flow_char_pending_ = false;          // an XON or XOFF of this end waits to go out
  uint8_t flow_char_ = 0;
  bool immediate_pending_ = false;
  uint8_t immediate_ = 0;
  bool break_on_ = false;
  bool sending_ = false;                    // bytes went out since the transmitter was last empty (SerialEvent::kTxEmpty)
  bool rx80_ = false;                       // SerialEvent::kRx80Full was reported for this filling
  // The modem status as last read, and the delta bits seen since process_msr_locked (reading the register clears them, and lines() reads it).
  mutable uint8_t msr_ = 0, msr_deltas_ = 0;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware
