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

// The GuC log buffer (docs/Hardware/Intel/GuCHuC.md 8.10) and what is read out of it:
//   - UcGucLog owns the GGTT buffer (a 4 KiB header page with three guc_log_buffer_state headers, then the event-data ring, the crash dump
//     and the state-capture ring), gives the LOG_PARAMS boot word for it, takes the log events of 10.7 on the CT receive path (light: it
//     only records them) and does the reading on a worker: flush() reads every section the GuC asked for (8.10 steps 1 to 4) into an
//     IUcLogSink and answers LOG_BUFFER_FILE_FLUSH_COMPLETE; read_capture() does the same for the state-capture section alone (event 0x8002).
//     A crash (event 0x8004/0x8005, or the SOFT_SCRATCH(15) bits before CT is up) is recorded for the owner, who dumps the buffer
//     (snapshot()) and resets the GT.
//   - UcCaptureStream turns the state-capture bytes into groups and captures (15.5), keeping a group that is not complete yet for the next
//     read.
//   - uc_write_lfd() wraps a snapshot of the whole buffer in the "log format descriptor" stream Intel's decoder reads (8.10, Abi section 7).
//
// Threads: handle_event() may run on the CT receive path at the same time as flush()/read_capture() on a worker; flush(), read_capture()
// and snapshot() are serialised by the log's mutex. The GuC writes the buffer at any time; the unit reads the headers with single atomic
// dword loads and only ever reads ring bytes the header says are complete.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/StringView.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

// --- Buffer layout (8.10)
enum class UcLogSection : uint8_t { Event = 0, Crash = 1, Capture = 2 };
inline constexpr uint32_t kUcLogSectionCount = 3;
inline constexpr uint32_t kUcLogHeaderPageBytes = 4096;
inline constexpr uint32_t kUcLogStateBytes = 36;   // one guc_log_buffer_state
inline constexpr uint32_t kUcLogStateDwords = kUcLogStateBytes / 4;
// guc_log_buffer_state dwords
inline constexpr uint32_t kLogStateMarker0 = 0, kLogStateMarker1 = 1, kLogStateReadPtr = 2, kLogStateWritePtr = 3, kLogStateSize = 4;
inline constexpr uint32_t kLogStateSampledWritePtr = 5, kLogStateWrapOffset = 6, kLogStateFlags = 7, kLogStateVersion = 8;
inline constexpr uint32_t kLogFlagFlushToFile = 1u << 0;
inline constexpr uint32_t kLogFullCountShift = 1, kLogFullCountMask = 0xF;
// Section markers (marker[0], marker[1]) and the log init config block.
inline constexpr uint32_t kLogMarkerLog0 = 0xCABBA9E6, kLogMarkerLog1 = 0xDEADFEED;
inline constexpr uint32_t kLogMarkerCrash0 = 0xCABBA9E6, kLogMarkerCrash1 = 0x8086DEAD;
inline constexpr uint32_t kLogMarkerCapture0 = 0xCABBA9F7, kLogMarkerCapture1 = 0xBEEFFEED;
inline constexpr uint32_t kLicMagic = 0x8086900D;
inline constexpr uint32_t kLicVersion = 1u << 16;   // 1.0: major in 31:16, minor in 15:0
// The LFD stream (8.10): file header, then records.
inline constexpr uint64_t kLfdFileMagic = 0x8086AAAA474C5346ull;
inline constexpr uint32_t kLfdFileVersion = 1u << 16;   // 1.0
inline constexpr uint16_t kLfdRecordMagic = 0x8086;
inline constexpr uint32_t kLfdOsOther = 4;               // guc_lfd_os_type OSID_OTHER (Abi section 7)

constexpr uint32_t uc_log_section_offset(const UcLogSections& s, UcLogSection section) {
  return section == UcLogSection::Event   ? kUcLogHeaderPageBytes
         : section == UcLogSection::Crash ? kUcLogHeaderPageBytes + s.event_bytes
                                          : kUcLogHeaderPageBytes + s.event_bytes + s.crash_bytes;
}
constexpr uint32_t uc_log_section_size(const UcLogSections& s, UcLogSection section) {
  return section == UcLogSection::Event ? s.event_bytes : section == UcLogSection::Crash ? s.crash_bytes : s.capture_bytes;
}

// The bytes of a section that hold unread data (8.10 steps 2 and 3): [first, first + first_bytes) then [0, second_bytes).
struct UcLogRange {
  uint32_t first = 0, first_bytes = 0, second_bytes = 0;
  uint32_t new_read = 0;    // what read_ptr becomes (step 4)
  bool whole = false;       // the GuC overran the reader (or the pointers were nonsense): every byte counts, order unknown
  uint32_t total() const { return first_bytes + second_bytes; }
};
// `size` is the section size the host allocated (the GuC's own `size` field is not trusted).
UcLogRange uc_log_valid_range(uint32_t read_ptr, uint32_t write_ptr, uint32_t size, bool full_count_changed);

// Where the log data goes. Called on the log's worker with the bytes still in the GGTT buffer: copy what is needed before returning.
class IUcLogSink {
 public:
  // `first` then `second` are the unread bytes in order; `whole` says the GuC overran the reader (8.10 step 2).
  virtual void on_log_data(UcLogSection section, ConstByteView first, ConstByteView second, bool whole) = 0;

 protected:
  ~IUcLogSink() = default;
};

enum class UcLogStatus : uint8_t { Ok, NotCreated, BadSize, OutOfMemory, Transport, NothingToDo };
const char* uc_log_status_name(UcLogStatus status);

struct UcLogCounters {
  uint64_t flush_events = 0, flushes = 0, capture_events = 0, capture_no_space = 0, crash_dumps = 0, exceptions = 0, overruns = 0;
};

class UcGucLog {
 public:
  UcGucLog(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top) : ggtt_(ggtt), floor_(ggtt_floor), top_(ggtt_top) {}
  UcGucLog(const UcGucLog&) = delete;
  UcGucLog& operator=(const UcGucLog&) = delete;

  // Allocates the buffer (7.1 step 2). The sizes must fit the LOG_PARAMS fields (BadSize otherwise). Again with other sizes: a new buffer.
  [[nodiscard]] UcLogStatus create(const UcLogSections& sections);
  void release();
  bool created() const { return memory_.valid(); }
  // GGTT address for UcBootOptions::log_ggtt, and the sizes for UcBootOptions::log.
  uint32_t ggtt() const { return static_cast<uint32_t>(memory_.ggtt()); }
  const UcLogSections& sections() const { return sections_; }
  // LOG_PARAMS for this buffer (boot parameter 0).
  [[nodiscard]] bool boot_param(uint32_t* out) const;

  // A G2H event (CT receive path). True when it is one of the log's: 0x8002, 0x8003, 0x8004, 0x8005. Only records it.
  bool handle_event(uint16_t action, ArrayView<const uint32_t> payload);
  // The SOFT_SCRATCH(15) bits (before CT exists or after it broke).
  void note_scratch_events(const UcScratchEvents& events);
  bool flush_pending() const { return __atomic_load_n(&flush_pending_, __ATOMIC_ACQUIRE) != 0; }
  bool capture_pending() const { return __atomic_load_n(&capture_pending_, __ATOMIC_ACQUIRE) != 0; }
  // A crash or exception was reported since the last call (the owner dumps the buffer and resets the GT). Clears the record.
  bool take_crash();

  // 8.10 "reading a section" for all three sections, then LOG_BUFFER_FILE_FLUSH_COMPLETE as a fast request (when `ct` is given; without
  // CT, e.g. while dumping after a crash, the answer is skipped). `sink` may be null: the data is then dropped but still consumed.
  [[nodiscard]] UcLogStatus flush(UcCtChannel* ct, IUcLogSink* sink);
  // The state-capture section alone (STATE_CAPTURE_NOTIFICATION).
  [[nodiscard]] UcLogStatus read_capture(IUcLogSink* sink);

  // FORCE_LOG_BUFFER_FLUSH (0x302, parameter 0) and UK_LOG_ENABLE_LOGGING (0x40), both blocking.
  [[nodiscard]] UcCtStatus force_flush(UcCtChannel& ct);
  [[nodiscard]] UcCtStatus set_logging(UcCtChannel& ct, bool enabled, uint8_t verbosity, bool default_logging);
  static uint32_t logging_word(bool enabled, uint8_t verbosity, bool default_logging) {
    return uint32_t{enabled} | (uint32_t{verbosity} & 0xF) << 4 | uint32_t{default_logging} << 8;
  }

  // Copies the whole buffer (header page and sections) into `out`, which must hold total() bytes.
  [[nodiscard]] bool snapshot(ByteView out);
  uint32_t total_bytes() const { return sections_.total(); }
  UcLogCounters counters() const;

 private:
  void read_section_locked(UcLogSection section, IUcLogSink* sink);

  IUcGgtt& ggtt_;
  const uint64_t floor_, top_;
  UcGgttAllocation memory_;
  UcSharedDwords header_;
  UcLogSections sections_;
  mutable kernel::Mutex mutex_;                 // flush, read_capture, snapshot, create, release
  uint8_t last_full_[kUcLogSectionCount] = {};  // buffer-full counts seen last time (under mutex_)
  uint64_t flushes_ = 0, overruns_ = 0;         // under mutex_
  // Set on the receive path, taken on the worker.
  uint32_t flush_pending_ = 0, capture_pending_ = 0, crash_ = 0;
  uint64_t flush_events_ = 0, capture_events_ = 0, capture_no_space_ = 0, crash_dumps_ = 0, exceptions_ = 0;   // atomics
};

// --- State capture (15.5)
enum class UcCaptureType : uint8_t { Global = 0, EngineClass = 1, EngineInstance = 2 };
inline constexpr uint32_t kUcCaptureGroupHeaderBytes = 8, kUcCaptureHeaderBytes = 20, kUcCaptureRegBytes = 16;
inline constexpr uint32_t kUcCaptureMaxEntries = 0x3FF;   // num_mmio_entries is 10 bits
inline constexpr uint8_t kUcCaptureClassCount = 6;        // 0 render+compute .. 5 paging

struct UcCaptureGroup {
  uint8_t vf = 0;           // owner 7:0
  uint8_t captures = 0;     // info 7:0
  bool partial = false;     // info 15:8 = 1
};
struct UcCapture {
  uint8_t vf = 0;
  UcCaptureType type = UcCaptureType::Global;
  uint8_t capture_class = 0, engine_instance = 0;
  uint32_t lrca = 0, guc_id = 0;
  uint32_t entries = 0;
};
struct UcCaptureReg {
  uint32_t offset = 0, value = 0, flags = 0, mask = 0;
};
// Entry `index` of a capture's register bytes (the view handed to on_capture()).
UcCaptureReg uc_capture_reg(ConstByteView registers, uint32_t index);

class IUcCaptureSink {
 public:
  virtual void on_group(const UcCaptureGroup& group) = 0;
  // `registers` holds capture.entries guc_mmio_reg entries (read them with uc_capture_reg).
  virtual void on_capture(const UcCaptureGroup& group, const UcCapture& capture, ConstByteView registers) = 0;

 protected:
  ~IUcCaptureSink() = default;
};

enum class UcCaptureError : uint8_t { None, BadGroup, BadCapture, TooManyEntries };

struct UcCaptureParse {
  uint64_t consumed = 0;       // bytes of whole groups parsed (and handed to the sink)
  uint32_t groups = 0;
  UcCaptureError error = UcCaptureError::None;   // the first malformed group (it and what follows was not handed over)
};
// Parses whole groups from the start of `data`; a group cut off by the end of `data` is left (consumed stops before it).
UcCaptureParse uc_parse_capture(ConstByteView data, IUcCaptureSink& sink);

// The state-capture section as a stream: append what each read returned, take out whole groups, keep the rest. A read the GuC overran
// (`whole`) or a malformed group drops what was kept: the stream starts again at the next group header the GuC writes.
class UcCaptureStream {
 public:
  explicit UcCaptureStream(allocators::IAllocator& allocator, uint64_t limit) : pending_(allocator), limit_(limit) {}

  // Appends `first` and `second` and hands every complete group to `sink`. False when bytes were dropped (malformed, overrun, over the limit,
  // or no memory).
  [[nodiscard]] bool append(ConstByteView first, ConstByteView second, bool whole, IUcCaptureSink& sink);
  uint64_t pending_bytes() const { return pending_.size(); }
  uint64_t dropped_bytes() const { return dropped_; }
  uint32_t groups() const { return groups_; }

 private:
  ByteBuffer pending_;
  uint64_t limit_;
  uint64_t dropped_ = 0;
  uint32_t groups_ = 0;
};

// --- LFD (8.10, Abi section 7)
struct UcLfdOptions {
  StringView os_build;   // ASCII, written NUL-padded to whole dwords after the OS id
};
enum class UcLfdStatus : uint8_t { Ok, BadSnapshot, NoSpace };
// Writes the LFD stream for a snapshot() of the log buffer: file header; one record per log-init-config item found (firmware version,
// device id, TSC frequency, GMD id, build platform id); the OS id; the unread event data (when there is any); the crash dump (when it is not
// all zero). `sections` gives the section layout the buffer was created with.
[[nodiscard]] UcLfdStatus uc_write_lfd(ConstByteView snapshot, const UcLogSections& sections, const UcLfdOptions& options, ByteWriter& out);

}  // namespace hardware::intel_uc
