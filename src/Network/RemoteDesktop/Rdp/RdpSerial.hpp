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

// This computer's serial and parallel ports as ports of the remote computer (MS-RDPESP over the device redirection channel, MS-RDPEFS
// RDPDR_DTYP_SERIAL and RDPDR_DTYP_PARALLEL): the server's programs open COMn and LPTn and the requests come here, carried out on the
// system's ports (hardware::ISerialPort, hardware::IParallelPort) and answered as Windows' serial.sys and parallel.sys answer them.
//
// A serial port:
//   Create / Close   one handle at a time (another create: STATUS_ACCESS_DENIED, as serial.sys opens exclusively); the port is opened with
//             the settings it had (they outlive a handle, as in serial.sys); the close cancels what is pending and lets the port go once
//             what was written has left it.
//   Read      as SERIAL_TIMEOUTS says: at once with what is there (ReadIntervalTimeout MAXULONG, both totals 0), at the first byte or after
//             the constant (MAXULONG, MAXULONG, constant), otherwise when the buffer is full, the total timeout (multiplier * length +
//             constant) runs out or the gap between two bytes is longer than the interval timeout (STATUS_TIMEOUT with what came).
//   Write     completes when the bytes have been handed to the hardware, or after the write total timeout (STATUS_TIMEOUT with the count
//             sent; the rest is not sent). Requests are carried out in order.
//   Flush     completes when every write before it has.
//   Device control   every IOCTL_SERIAL_* code serial.sys answers: SET/GET_BAUD_RATE, SET/GET_LINE_CONTROL, SET/GET_CHARS,
//             SET/GET_HANDFLOW, SET/GET_TIMEOUTS, SET/GET_WAIT_MASK, WAIT_ON_MASK (pending until an event of the mask), PURGE,
//             GET_MODEMSTATUS, GET_COMMSTATUS (which clears the errors and an ERROR_ABORT), SET/CLR_DTR, SET/CLR_RTS, GET_DTRRTS,
//             SET_BREAK_ON/OFF, SET_XON, SET_XOFF, IMMEDIATE_CHAR (pending until sent), XOFF_COUNTER, RESET_DEVICE, GET_PROPERTIES,
//             CONFIG_SIZE, SET_QUEUE_SIZE, GET/SET_MODEM_CONTROL, SET_FIFO_CONTROL, GET_STATS, CLEAR_STATS, LSRMST_INSERT; anything else
//             STATUS_INVALID_DEVICE_REQUEST, as serial.sys answers it.
//   Query / set information   FileStandardInformation and FilePositionInformation; FileEndOfFileInformation and FileAllocationInformation
//             are taken (they mean nothing to a port, as in serial.sys).
// The flow control, special characters and events are the driver's (hardware::SerialOptions): a driver that has none of it (a USB CDC-ACM
// adapter) takes only plain settings (others: STATUS_NOT_SUPPORTED), and its events are worked out from its lines, counters and queues.
//
// A parallel port: Create / Close (exclusive), Write (compatibility mode; complete when the peripheral has taken every byte, or after
// SERIAL_TIMEOUTS' write total timeout, which parallel.sys also takes: STATUS_IO_TIMEOUT with the count sent), Read (IEEE 1284 nibble
// mode: STATUS_INVALID_DEVICE_REQUEST from a peripheral that does not negotiate it), Flush, and the IOCTL_PAR_* codes of the
// compatibility and nibble modes (QUERY_INFORMATION, SET_INFORMATION, QUERY_DEVICE_ID, QUERY_DEVICE_ID_SIZE, QUERY_RAW_DEVICE_ID,
// IEEE1284_GET_MODE, IEEE1284_NEGOTIATE, GET_DEFAULT_MODES, GET_DEVICE_CAPS, PING, IS_PORT_FREE, QUERY_LOCATION) and
// IOCTL_SERIAL_SET/GET_TIMEOUTS; the EPP and ECP codes (addresses, host recovery) are STATUS_INVALID_DEVICE_REQUEST: the port has no such
// mode.
#pragma once
#include "Hardware/ParallelPort/IParallelPort.hpp"
#include "Hardware/SerialPort/ISerialPort.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDrive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace network::remote {
class IRedirectedPorts;
}

namespace network::remote::rdp {

// NTSTATUS values only the ports answer with.
namespace ntstatus {
constexpr uint32_t kTimeout = 0x00000102, kSerialMoreWrites = 0x40000008, kSerialCounterTimeout = 0x4000000C, kNoSuchDevice = 0xC000000E,
                   kIoTimeout = 0xC00000B5;
}

// IOCTL_SERIAL_* (CTL_CODE(FILE_DEVICE_SERIAL_PORT, n, METHOD_BUFFERED, FILE_ANY_ACCESS)).
namespace serial_ioctl {
constexpr uint32_t code(uint32_t function) { return 0x001B0000u | function << 2; }
constexpr uint32_t kSetBaudRate = code(1), kSetQueueSize = code(2), kSetLineControl = code(3), kSetBreakOn = code(4), kSetBreakOff = code(5),
                   kImmediateChar = code(6), kSetTimeouts = code(7), kGetTimeouts = code(8), kSetDtr = code(9), kClrDtr = code(10),
                   kResetDevice = code(11), kSetRts = code(12), kClrRts = code(13), kSetXoff = code(14), kSetXon = code(15), kGetWaitMask = code(16),
                   kSetWaitMask = code(17), kWaitOnMask = code(18), kPurge = code(19), kGetBaudRate = code(20), kGetLineControl = code(21),
                   kGetChars = code(22), kSetChars = code(23), kGetHandflow = code(24), kSetHandflow = code(25), kGetModemStatus = code(26),
                   kGetCommStatus = code(27), kXoffCounter = code(28), kGetProperties = code(29), kGetDtrRts = code(30), kLsrMstInsert = code(31),
                   kConfigSize = code(32), kGetCommConfig = code(33), kSetCommConfig = code(34), kGetStats = code(35), kClearStats = code(36),
                   kGetModemControl = code(37), kSetModemControl = code(38), kSetFifoControl = code(39);
}  // namespace serial_ioctl

// IOCTL_PAR_* and IOCTL_IEEE1284_* (CTL_CODE(FILE_DEVICE_PARALLEL_PORT, n, METHOD_BUFFERED, FILE_ANY_ACCESS)).
namespace parallel_ioctl {
constexpr uint32_t code(uint32_t function) { return 0x00160000u | function << 2; }
constexpr uint32_t kQueryInformation = code(1), kSetInformation = code(2), kQueryDeviceId = code(3), kQueryDeviceIdSize = code(4),
                   kIeee1284GetMode = code(5), kIeee1284Negotiate = code(6), kSetWriteAddress = code(7), kSetReadAddress = code(8),
                   kGetDeviceCaps = code(9), kGetDefaultModes = code(10), kPing = code(11), kQueryRawDeviceId = code(12),
                   kEcpHostRecovery = code(13), kGetReadAddress = code(14), kGetWriteAddress = code(15), kTest = code(20), kIsPortFree = code(21),
                   kQueryLocation = code(22);
}  // namespace parallel_ioctl

// One redirected serial port.
class RedirectedSerialPort {
 public:
  static constexpr uint32_t kMaxPending = 64;               // reads, writes and controls waiting at once
  static constexpr uint32_t kMaxTransfer = 1u << 20;        // one read or write
  static constexpr uint64_t kCloseDrainMs = 5000;           // how long a close waits for the last bytes to leave
  // `port` is closed until the remote computer opens it.
  RedirectedSerialPort(allocators::IAllocator& allocator, SharedPointer<hardware::ISerialPort> port, uint32_t device_id, IIoCompletions& completions);
  ~RedirectedSerialPort();
  RedirectedSerialPort(const RedirectedSerialPort&) = delete;
  RedirectedSerialPort& operator=(const RedirectedSerialPort&) = delete;

  uint32_t device_id() const { return device_id_; }
  // One request. False if the session failed.
  bool handle(const DeviceIoRequest& request, uint64_t now_ms);
  // The timeouts, the bytes that came and went, the events. False if the session failed.
  bool poll(uint64_t now_ms);
  // Something waits for time or the line (poll() has work).
  bool busy() const;
  // The channel is going: what is pending is not answered, the port is let go.
  void close_all();
  bool is_open() const { return open_; }

 private:
  struct Read;
  struct Write;
  struct Settings;

  bool reply(uint32_t completion_id, uint32_t status, ConstByteView body) { return completions_.complete(device_id_, completion_id, status, body); }
  bool reply_status(uint32_t completion_id, uint32_t status, uint32_t padding);
  bool create(const DeviceIoRequest& request);
  bool close(const DeviceIoRequest& request);
  bool read(const DeviceIoRequest& request, uint64_t now_ms);
  bool write(const DeviceIoRequest& request, uint64_t now_ms);
  bool control(const DeviceIoRequest& request, uint64_t now_ms);
  bool query_information(const DeviceIoRequest& request);
  bool set_information(const DeviceIoRequest& request);
  // The parts of poll().
  bool service_reads(uint64_t now_ms);
  bool service_writes(uint64_t now_ms);
  bool finish_read(Read& read, uint32_t status);
  bool finish_write(uint64_t index, uint32_t status);
  bool cancel_reads();
  bool cancel_writes();
  bool complete_wait(uint32_t mask);
  // Applies the handflow and the special characters to the driver; false if it cannot do them.
  bool apply_options();
  uint32_t validate_handflow(uint32_t control, uint32_t flow, int32_t xon, int32_t xoff, uint8_t xon_char, uint8_t xoff_char, uint8_t escape) const;
  void collect(uint64_t now_ms);   // the driver's events and errors into the history and the error word
  void release_port();

  allocators::IAllocator& allocator_;
  SharedPointer<hardware::ISerialPort> port_;
  uint32_t device_id_;
  IIoCompletions& completions_;
  UniquePointer<Settings> settings_;
  bool open_ = false, draining_ = false;
  uint64_t drain_until_ = 0;
  uint32_t file_id_ = 0, next_file_ = 1;
  List<UniquePointer<Read>> reads_;
  List<UniquePointer<Write>> writes_;     // (writes, XOFF counters and flushes, in order)
  bool wait_pending_ = false;
  uint32_t wait_completion_ = 0;
  uint32_t wait_mask_ = 0, history_ = 0, errors_ = 0;
  bool error_abort_ = false;               // ERROR_ABORT tripped: reads and writes fail until GET_COMMSTATUS
  bool immediate_pending_ = false;
  uint32_t immediate_completion_ = 0;
  uint64_t immediate_deadline_ = 0;
  bool break_on_ = false;
  // What the events are worked out from for a driver that does not report them.
  uint8_t last_lines_ = 0;
  uint64_t last_received_ = 0, last_errors_seen_ = 0, last_breaks_ = 0;
  bool last_transmitting_ = false;
  uint64_t xoff_counter_base_ = 0;
};

// One redirected parallel port.
class RedirectedParallelPort {
 public:
  static constexpr uint32_t kMaxPending = 64;
  static constexpr uint32_t kMaxTransfer = 1u << 20;
  // `name` ("LPT1") is what IOCTL_PAR_QUERY_LOCATION answers.
  RedirectedParallelPort(allocators::IAllocator& allocator, SharedPointer<hardware::IParallelPort> port, StringView name, uint32_t device_id,
                         IIoCompletions& completions);
  ~RedirectedParallelPort();
  RedirectedParallelPort(const RedirectedParallelPort&) = delete;
  RedirectedParallelPort& operator=(const RedirectedParallelPort&) = delete;

  uint32_t device_id() const { return device_id_; }
  bool handle(const DeviceIoRequest& request, uint64_t now_ms);
  bool poll(uint64_t now_ms);
  bool busy() const;
  void close_all();
  bool is_open() const { return open_; }

 private:
  struct Write;
  bool reply(uint32_t completion_id, uint32_t status, ConstByteView body) { return completions_.complete(device_id_, completion_id, status, body); }
  bool reply_status(uint32_t completion_id, uint32_t status, uint32_t padding);
  bool control(const DeviceIoRequest& request);
  bool read(const DeviceIoRequest& request);
  bool cancel_writes();

  allocators::IAllocator& allocator_;
  SharedPointer<hardware::IParallelPort> port_;
  uint8_t name_[8] = {};
  uint32_t device_id_;
  IIoCompletions& completions_;
  bool open_ = false;
  uint32_t file_id_ = 0, next_file_ = 1;
  List<UniquePointer<Write>> writes_;      // (writes and flushes, in order)
  uint32_t write_constant_ms_ = 0, write_multiplier_ms_ = 0;   // SERIAL_TIMEOUTS' write part (the read part is kept for GET_TIMEOUTS)
  uint32_t read_interval_ = 0, read_multiplier_ = 0, read_constant_ = 0;
  uint16_t read_mode_ = 0, write_mode_ = hardware::ParallelMode::kCentronics;   // what IEEE1284_NEGOTIATE settled on
};

// The ports a session offers: every serial port of `source` as COMn and every parallel port as LPTn, in the device list from `first_id`.
class RedirectedPorts {
 public:
  static constexpr uint32_t kMaxSerial = 16, kMaxParallel = 8;
  static constexpr uint32_t kDeviceSerial = 0x00000001, kDeviceParallel = 0x00000002;
  static constexpr uint32_t kPollMs = 2;   // how often poll() wants to run while something waits

  RedirectedPorts(allocators::IAllocator& allocator, IRedirectedPorts& source, uint32_t first_id, IIoCompletions& completions);
  ~RedirectedPorts();
  RedirectedPorts(const RedirectedPorts&) = delete;
  RedirectedPorts& operator=(const RedirectedPorts&) = delete;

  // Takes the ports the source has now. False if memory ran out.
  [[nodiscard]] bool initialize();
  uint32_t count() const { return serial_count_ + parallel_count_; }
  uint32_t serial_count() const { return serial_count_; }
  uint32_t parallel_count() const { return parallel_count_; }
  // DEVICE_ANNOUNCE entries (MS-RDPEFS 2.2.1.3) of every port, after what `pdu` has. False if memory ran out.
  [[nodiscard]] bool announce(ByteBuffer* pdu) const;
  bool owns(uint32_t device_id) const;
  // The server's Device Reply: a port it turned down gets no requests.
  void accepted(uint32_t device_id, bool yes);
  bool handle(const DeviceIoRequest& request, uint64_t now_ms);
  bool poll(uint64_t now_ms);
  bool busy() const;
  RedirectedSerialPort* serial(uint32_t index) { return index < serial_count_ ? serial_[index].get() : nullptr; }
  RedirectedParallelPort* parallel(uint32_t index) { return index < parallel_count_ ? parallel_[index].get() : nullptr; }

 private:
  allocators::IAllocator& allocator_;
  IRedirectedPorts& source_;
  uint32_t first_id_;
  IIoCompletions& completions_;
  UniquePointer<RedirectedSerialPort> serial_[kMaxSerial];
  UniquePointer<RedirectedParallelPort> parallel_[kMaxParallel];
  bool serial_accepted_[kMaxSerial] = {}, parallel_accepted_[kMaxParallel] = {};
  uint32_t serial_count_ = 0, parallel_count_ = 0;
};

}  // namespace network::remote::rdp
