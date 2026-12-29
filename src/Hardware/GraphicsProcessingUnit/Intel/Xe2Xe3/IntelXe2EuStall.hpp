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

// EU stall sampling of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 13.3): the record layouts of Xe2/Xe3 and Xe3P, the per-Xe-core
// areas of the sample buffer with their wrap-bit pointers, and the stream sequence (open, poll, read, close) with the 35.11 handshake
// of workaround 14027054324.
//
// The registers are replicated per Xe-core (6.3): the stream writes the configuration with multicast and reads and writes each
// Xe-core's pointers through a single-instance access (group = Xe-core / Xe-cores per group, instance = the remainder). The sample
// buffer is the caller's: GGTT-mapped (32-bit address, BASE_UPPER 0), at least eu_stall_buffer_bytes() long, with a CPU view that this
// class only reads. Records come from the hardware and are decoded only from whole 64-byte views.
//
// Threading: one mutex serialises open, poll, read and close; poll and read may come from different threads. Not for interrupt context
// (forcewake, steering and the handshake wait may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kEuStallRecordBytes = 64;
inline constexpr uint64_t kEuStallAreaBytes = 512u * 1024u;                       // per Xe-core (Linux's fixed size)
inline constexpr uint32_t kEuStallAreaSizeCode = 2;                                // EUSTALL_BASE 5:3, units of 256 KiB
inline constexpr uint32_t kEuStallAreaLines = kEuStallAreaBytes / kEuStallRecordBytes;   // 8192
inline constexpr uint32_t kEuStallPointerModulus = 2 * kEuStallAreaLines;           // the pointers carry one wrap bit
inline constexpr uint32_t kEuStallRateCycles = 251;                                // one sample every 251 x m cycles
inline constexpr uint32_t kEuStallMaxMultiplier = 7;
inline constexpr uint64_t kEuStallPollIntervalUs = 5000;                            // Linux polls every 5 ms (step 4)
inline constexpr uint64_t kEuStallHandshakeTimeoutUs = 10000;                       // 35.11 scratch handshake, 10 ms
inline constexpr uint32_t kEuStallHandshakeRequest = 1u << 5;                       // SWF scratch 0: enable request
inline constexpr uint32_t kEuStallHandshakeDisable = 1u << 6;                       // disable request
inline constexpr uint32_t kEuStallHandshakeMask = 3u << 5;                          // bits 6:5, both set = acknowledged
inline constexpr uint32_t kMaxEuStallXeCores = kMaxDssWords * 32;

// --- records

// The ten stall reasons, in record order.
enum class EuStallReason : uint8_t {
  ThreadDependency, Other, Control, PipeStall, Send, DistanceAccumulator, Scoreboard, Sync, InstructionFetch, Active, Count
};
inline constexpr uint32_t kEuStallReasons = static_cast<uint32_t>(EuStallReason::Count);

enum class EuStallLayout : uint8_t { Xe2, Xe3p };
// Xe3P (graphics 35.xx) moved the fields; Xe2 and Xe3 share one layout.
constexpr EuStallLayout eu_stall_layout(uint16_t graphics_version) {
  return graphics_version >= 3500 ? EuStallLayout::Xe3p : EuStallLayout::Xe2;
}

struct Xe2EuStallRecord {
  uint64_t ip = 0;                         // in units of 8 bytes from the Instruction Base Address
  uint8_t counts[kEuStallReasons] = {};    // samples in which at least one thread waited for that reason ("active": none waited)
  uint8_t eu = 0;                          // execution unit id
  bool end = false;
  uint64_t ip_byte_offset() const { return ip << 3; }
  uint8_t count(EuStallReason reason) const { return counts[static_cast<uint32_t>(reason)]; }
};

// Decodes one record. False (and `out` untouched) unless `record` is exactly 64 bytes.
[[nodiscard]] bool decode_eu_stall_record(ConstByteView record, EuStallLayout layout, Xe2EuStallRecord* out);

// --- rates and pointers

// 251 x m for m = 1 to 7; 0 for any other multiplier.
constexpr uint32_t eu_stall_rate_cycles(uint32_t multiplier) {
  return (multiplier - 1u < kEuStallMaxMultiplier) ? kEuStallRateCycles * multiplier : 0u;
}
// The multiplier of a rate reported to user space (251, 502, ... 1757). False for any other value.
[[nodiscard]] bool eu_stall_multiplier(uint32_t cycles, uint32_t* out);

// Bytes of records between a read and a write pointer of one area (pointers in 64-byte lines with the wrap bit). Equal pointers are
// empty; pointers that differ only in the wrap bit are full (512 KiB). A distance above one area cannot come from the hardware:
// `valid` false then.
struct EuStallSpan {
  uint32_t bytes = 0;
  bool valid = true;
};
EuStallSpan eu_stall_span(uint32_t read_pointer, uint32_t write_pointer);
// Byte offset of a pointer within its area.
constexpr uint32_t eu_stall_area_offset(uint32_t pointer) { return (pointer % kEuStallAreaLines) * kEuStallRecordBytes; }

// The buffer of a topology: one area per Xe-core from 0 to the highest present one. 0 without Xe-cores.
uint64_t eu_stall_buffer_bytes(const Xe2Topology& topology);

// --- the stream

enum class EuStallStatus : uint8_t {
  Ok,
  Unsupported,        // a virtual function, or a GT without Xe-cores
  BadArgument,        // a multiplier outside 1 to 7, an unaligned or 64-bit address, a buffer that does not cover every area
  AlreadyOpen,
  NotOpen,
  Forcewake,          // the render or GT well did not acknowledge
  HandshakeTimeout,   // 35.11: the scratch-register acknowledge did not arrive in 10 ms
  Reset,              // EUSTALL_BASE read 0: a GT or engine reset cleared the unit; close and open the stream again
};
const char* eu_stall_status_name(EuStallStatus status);

struct Xe2EuStallConfig {
  uint32_t ggtt_address = 0;        // 64-byte aligned; the buffer must lie below 4 GiB
  ConstByteView buffer;             // the CPU view of the same buffer
  uint32_t rate_multiplier = 1;     // 1 to 7
};

struct EuStallPoll {
  EuStallStatus status = EuStallStatus::Ok;
  uint64_t bytes_available = 0;     // records waiting, over every Xe-core
  bool dropped = false;             // an Xe-core's overflow bit was set (data was lost since the last read)
};

struct EuStallRead {
  EuStallStatus status = EuStallStatus::Ok;
  uint64_t bytes = 0;               // whole records copied into the output
  bool dropped = false;
};

class IntelXe2EuStall {
 public:
  // `virtual_function`: the device is a virtual function (no EU stall sampling there).
  IntelXe2EuStall(IntelXe2Mmio& mmio, IntelXe2Steering& steering, IntelXe2Forcewake& forcewake, driver::ITimeSource& time,
                  const Xe2Identity& identity, const Xe2Topology& topology, bool virtual_function);
  IntelXe2EuStall(const IntelXe2EuStall&) = delete;
  IntelXe2EuStall& operator=(const IntelXe2EuStall&) = delete;
  ~IntelXe2EuStall();

  bool supported() const { return supported_; }
  EuStallLayout layout() const { return layout_; }

  // Steps 1 to 3: holds the render and GT wells, the 35.11 handshake, empties every area and starts sampling.
  [[nodiscard]] EuStallStatus open(const Xe2EuStallConfig& config);
  // Step 4: the data waiting and the dropped-data flags; Reset when the unit lost its configuration.
  EuStallPoll poll();
  // Step 5: copies whole records of every Xe-core, in Xe-core order, into `out`; advances and writes back the read pointers and clears
  // a pending overflow bit. Records that do not fit stay for the next read.
  EuStallRead read(ByteView out);
  // Step 6: stops sampling, the 35.11 disable handshake, releases the wells. HandshakeTimeout if the acknowledge did not clear (the
  // stream is closed either way). NotOpen when there is no stream.
  EuStallStatus close();
  bool is_open();

 private:
  struct Core {
    uint32_t read_pointer = 0;
    bool overflow = false;
  };

  SteerTarget target(uint32_t xe_core) const;
  uint32_t read_write_pointer(uint32_t xe_core, bool* overflow);
  void clear_overflow(uint32_t xe_core);
  void write_read_pointer(uint32_t xe_core, uint32_t pointer);
  [[nodiscard]] bool handshake(uint32_t request, uint32_t expected);
  void stop_locked();

  IntelXe2Mmio& mmio_;
  IntelXe2Steering& steering_;
  IntelXe2Forcewake& forcewake_;
  driver::ITimeSource& time_;
  const Xe2Topology& topology_;
  EuStallLayout layout_;
  uint8_t uncached_mocs_;
  bool handshake_14027054324_;
  bool supported_;
  uint32_t core_limit_ = 0;          // highest present Xe-core + 1

  kernel::Mutex mutex_;
  bool open_ = false;
  bool reset_seen_ = false;
  ConstByteView buffer_;
  Core cores_[kMaxEuStallXeCores];
};

}  // namespace hardware::intel_xe2
