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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLog.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t state_dword(UcLogSection section, uint32_t field) { return static_cast<uint32_t>(section) * kUcLogStateDwords + field; }

void bump(uint64_t* counter) { (void)__atomic_fetch_add(counter, 1, __ATOMIC_RELAXED); }
uint64_t read_counter(const uint64_t* counter) { return __atomic_load_n(counter, __ATOMIC_RELAXED); }

uint32_t le32_at(ConstByteView bytes, uint64_t at) {
  ByteReader reader(bytes);
  if (!reader.seek(at)) [[unlikely]] return 0;
  return reader.le32();
}

}  // namespace

const char* uc_log_status_name(UcLogStatus status) {
  switch (status) {
    case UcLogStatus::Ok: return "ok";
    case UcLogStatus::NotCreated: return "not created";
    case UcLogStatus::BadSize: return "section sizes do not fit LOG_PARAMS";
    case UcLogStatus::OutOfMemory: return "out of memory";
    case UcLogStatus::Transport: return "CT request failed";
    case UcLogStatus::NothingToDo: return "nothing to do";
  }
  return "?";
}

UcLogRange uc_log_valid_range(uint32_t read_ptr, uint32_t write_ptr, uint32_t size, bool full_count_changed) {
  UcLogRange range;
  const bool nonsense = read_ptr > size || write_ptr > size;
  if (full_count_changed || nonsense) {
    range.whole = true;
    range.first = 0;
    range.first_bytes = size;
    // The GuC's real position when it makes sense, so that the next read starts where the GuC goes on writing.
    range.new_read = write_ptr <= size ? write_ptr : 0;
    return range;
  }
  range.first = read_ptr;
  range.new_read = write_ptr;
  if (read_ptr <= write_ptr) {
    range.first_bytes = write_ptr - read_ptr;
  } else {
    range.first_bytes = size - read_ptr;
    range.second_bytes = write_ptr;
  }
  return range;
}

// --- UcGucLog

UcLogStatus UcGucLog::create(const UcLogSections& sections) {
  uint32_t probe = 0;
  // The sizes must be expressible in LOG_PARAMS; any page-aligned address will do for the check.
  if (!uc_log_params(0x1000, sections, &probe)) [[unlikely]] return UcLogStatus::BadSize;
  kernel::ScopedMutex guard(mutex_);
  memory_.release();
  header_ = UcSharedDwords();
  if (!memory_.allocate(ggtt_, sections.total(), UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcLogStatus::OutOfMemory;
  sections_ = sections;
  header_ = UcSharedDwords(memory_.cpu().first(kUcLogHeaderPageBytes));
  for (uint8_t& full : last_full_) full = 0;
  memory_.cpu_wrote(ConstByteView(memory_.cpu().first(sections.total())));
  return UcLogStatus::Ok;
}

void UcGucLog::release() {
  kernel::ScopedMutex guard(mutex_);
  memory_.release();
  header_ = UcSharedDwords();
}

bool UcGucLog::boot_param(uint32_t* out) const {
  if (!memory_.valid()) [[unlikely]] return false;
  return uc_log_params(ggtt(), sections_, out);
}

bool UcGucLog::handle_event(uint16_t action, ArrayView<const uint32_t> payload) {
  switch (action) {
    case abi::kActionNotifyFlushLogBufferToFile:
      bump(&flush_events_);
      __atomic_store_n(&flush_pending_, 1, __ATOMIC_RELEASE);
      return true;
    case abi::kActionStateCaptureNotification: {
      bump(&capture_events_);
      uint32_t status = 0;
      if (payload.try_get(0, &status) && (status & 0xFF) == 1) bump(&capture_no_space_);
      __atomic_store_n(&capture_pending_, 1, __ATOMIC_RELEASE);
      return true;
    }
    case abi::kActionNotifyCrashDumpPosted:
      bump(&crash_dumps_);
      __atomic_store_n(&crash_, 1, __ATOMIC_RELEASE);
      return true;
    case abi::kActionNotifyException:
      bump(&exceptions_);
      __atomic_store_n(&crash_, 1, __ATOMIC_RELEASE);
      return true;
    default:
      return false;
  }
}

void UcGucLog::note_scratch_events(const UcScratchEvents& events) {
  if (events.crash_dump_posted) bump(&crash_dumps_);
  if (events.exception) bump(&exceptions_);
  if (events.crash_dump_posted || events.exception) __atomic_store_n(&crash_, 1, __ATOMIC_RELEASE);
}

bool UcGucLog::take_crash() { return __atomic_exchange_n(&crash_, 0, __ATOMIC_ACQ_REL) != 0; }

void UcGucLog::read_section_locked(UcLogSection section, IUcLogSink* sink) {
  const uint32_t size = uc_log_section_size(sections_, section);
  if (size == 0) return;
  const uint32_t index = static_cast<uint32_t>(section);
  const uint32_t read_ptr = header_.load(state_dword(section, kLogStateReadPtr));
  const uint32_t write_ptr = header_.load(state_dword(section, kLogStateSampledWritePtr));
  const uint32_t flags = header_.load(state_dword(section, kLogStateFlags));
  const uint8_t full = static_cast<uint8_t>((flags >> kLogFullCountShift) & kLogFullCountMask);
  const bool changed = full != last_full_[index];
  last_full_[index] = full;
  const UcLogRange range = uc_log_valid_range(read_ptr, write_ptr, size, changed);
  if (range.whole) ++overruns_;
  const ConstByteView data(memory_.cpu().subview(uc_log_section_offset(sections_, section), size));
  memory_.device_wrote(data);
  UcSharedDwords::consume_fence();
  if (sink && range.total() != 0) sink->on_log_data(section, data.subview(range.first, range.first_bytes), data.first(range.second_bytes), range.whole);
  header_.store(state_dword(section, kLogStateReadPtr), range.new_read);
  header_.clear_bits(state_dword(section, kLogStateFlags), kLogFlagFlushToFile);
  UcSharedDwords::publish_fence();
  memory_.cpu_wrote(header_.bytes().subview(uint64_t{index} * kUcLogStateBytes, kUcLogStateBytes));
}

UcLogStatus UcGucLog::flush(UcCtChannel* ct, IUcLogSink* sink) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!memory_.valid()) [[unlikely]] return UcLogStatus::NotCreated;
    __atomic_store_n(&flush_pending_, 0, __ATOMIC_RELEASE);
    memory_.device_wrote(header_.bytes());
    UcSharedDwords::consume_fence();
    read_section_locked(UcLogSection::Event, sink);
    read_section_locked(UcLogSection::Crash, sink);
    read_section_locked(UcLogSection::Capture, sink);
    ++flushes_;
  }
  if (!ct) return UcLogStatus::Ok;
  const uint32_t message[2] = {hxg_request(HxgType::FastRequest, abi::kActionLogBufferFileFlushComplete), 0};
  if (ct->send_fast(ArrayView<const uint32_t>(message, 2), 0) != UcCtStatus::Ok) [[unlikely]] return UcLogStatus::Transport;
  return UcLogStatus::Ok;
}

UcLogStatus UcGucLog::read_capture(IUcLogSink* sink) {
  kernel::ScopedMutex guard(mutex_);
  if (!memory_.valid()) [[unlikely]] return UcLogStatus::NotCreated;
  __atomic_store_n(&capture_pending_, 0, __ATOMIC_RELEASE);
  memory_.device_wrote(header_.bytes());
  UcSharedDwords::consume_fence();
  read_section_locked(UcLogSection::Capture, sink);
  return UcLogStatus::Ok;
}

UcCtStatus UcGucLog::force_flush(UcCtChannel& ct) {
  const uint32_t message[2] = {hxg_request(HxgType::Request, abi::kActionForceLogBufferFlush), 0};
  UcCtReply reply;
  return ct.send_blocking(ArrayView<const uint32_t>(message, 2), ArrayView<uint32_t>(), &reply);
}

UcCtStatus UcGucLog::set_logging(UcCtChannel& ct, bool enabled, uint8_t verbosity, bool default_logging) {
  if (verbosity > 0xF) [[unlikely]] return UcCtStatus::BadRequest;
  const uint32_t message[2] = {hxg_request(HxgType::Request, abi::kActionUkLogEnableLogging), logging_word(enabled, verbosity, default_logging)};
  UcCtReply reply;
  return ct.send_blocking(ArrayView<const uint32_t>(message, 2), ArrayView<uint32_t>(), &reply);
}

bool UcGucLog::snapshot(ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (!memory_.valid()) [[unlikely]] return false;
  const uint32_t total = sections_.total();
  if (out.size() < total) [[unlikely]] return false;
  memory_.device_wrote(ConstByteView(memory_.cpu().first(total)));
  UcSharedDwords::consume_fence();
  // Dword by dword as single atomic loads: the GuC may be writing while the copy is made.
  const UcSharedDwords all(memory_.cpu().first(total));
  ByteWriter writer(out);
  for (uint64_t i = 0; i < all.count(); ++i) writer.le32(all.load(i));
  return writer.ok();
}

UcLogCounters UcGucLog::counters() const {
  UcLogCounters c;
  c.flush_events = read_counter(&flush_events_);
  c.capture_events = read_counter(&capture_events_);
  c.capture_no_space = read_counter(&capture_no_space_);
  c.crash_dumps = read_counter(&crash_dumps_);
  c.exceptions = read_counter(&exceptions_);
  kernel::ScopedMutex guard(mutex_);
  c.flushes = flushes_;
  c.overruns = overruns_;
  return c;
}

// --- State capture

UcCaptureReg uc_capture_reg(ConstByteView registers, uint32_t index) {
  UcCaptureReg reg;
  ConstByteView entry;
  if (!registers.try_subview(uint64_t{index} * kUcCaptureRegBytes, kUcCaptureRegBytes, &entry)) [[unlikely]] return reg;
  ByteReader reader(entry);
  reg.offset = reader.le32();
  reg.value = reader.le32();
  reg.flags = reader.le32();
  reg.mask = reader.le32();
  return reg;
}

namespace {

enum class Scan : uint8_t { Complete, Incomplete, Bad };

// Reads one capture header at the reader's position. `error` names what was wrong when the result is Bad.
Scan read_capture_header(ByteReader& reader, UcCapture* capture, UcCaptureError* error) {
  if (reader.remaining() < kUcCaptureHeaderBytes) return Scan::Incomplete;
  const uint32_t owner = reader.le32();
  const uint32_t info = reader.le32();
  capture->vf = static_cast<uint8_t>(owner & 0xFF);
  const uint32_t type = info & 0xF;
  capture->capture_class = static_cast<uint8_t>((info >> 4) & 0xF);
  capture->engine_instance = static_cast<uint8_t>((info >> 8) & 0xF);
  capture->lrca = reader.le32();
  capture->guc_id = reader.le32();
  capture->entries = reader.le32() & kUcCaptureMaxEntries;
  if (type > static_cast<uint32_t>(UcCaptureType::EngineInstance) || capture->capture_class >= kUcCaptureClassCount) [[unlikely]] {
    *error = UcCaptureError::BadCapture;
    return Scan::Bad;
  }
  capture->type = static_cast<UcCaptureType>(type);
  if (reader.remaining() < uint64_t{capture->entries} * kUcCaptureRegBytes) return Scan::Incomplete;
  return Scan::Complete;
}

// Checks that the group at the reader's position is whole and well formed, without handing anything over.
Scan scan_group(ByteReader reader, UcCaptureGroup* group, UcCaptureError* error) {
  if (reader.remaining() < kUcCaptureGroupHeaderBytes) return Scan::Incomplete;
  const uint32_t owner = reader.le32();
  const uint32_t info = reader.le32();
  group->vf = static_cast<uint8_t>(owner & 0xFF);
  group->captures = static_cast<uint8_t>(info & 0xFF);
  const uint32_t type = (info >> 8) & 0xFF;
  group->partial = type == 1;
  if (group->captures == 0 || type > 1) [[unlikely]] {
    *error = UcCaptureError::BadGroup;
    return Scan::Bad;
  }
  for (uint32_t i = 0; i < group->captures; ++i) {
    UcCapture capture;
    const Scan scan = read_capture_header(reader, &capture, error);
    if (scan != Scan::Complete) return scan;
    if (!reader.skip(uint64_t{capture.entries} * kUcCaptureRegBytes)) [[unlikely]] return Scan::Incomplete;
  }
  return Scan::Complete;
}

}  // namespace

UcCaptureParse uc_parse_capture(ConstByteView data, IUcCaptureSink& sink) {
  UcCaptureParse result;
  ByteReader reader(data);
  while (!reader.at_end()) {
    UcCaptureGroup group;
    const Scan scan = scan_group(reader, &group, &result.error);
    if (scan == Scan::Incomplete) break;
    if (scan == Scan::Bad) [[unlikely]] break;
    (void)reader.skip(kUcCaptureGroupHeaderBytes);
    sink.on_group(group);
    for (uint32_t i = 0; i < group.captures; ++i) {
      UcCapture capture;
      UcCaptureError ignored = UcCaptureError::None;
      (void)read_capture_header(reader, &capture, &ignored);   // (scan_group checked it)
      const ConstByteView registers = reader.take(uint64_t{capture.entries} * kUcCaptureRegBytes);
      sink.on_capture(group, capture, registers);
    }
    ++result.groups;
    result.consumed = reader.position();
  }
  return result;
}

bool UcCaptureStream::append(ConstByteView first, ConstByteView second, bool whole, IUcCaptureSink& sink) {
  const auto drop = [this](uint64_t more) {
    dropped_ += pending_.size() + more;
    pending_.clear();
    return false;
  };
  const uint64_t incoming = first.size() + second.size();
  // An overrun section holds the newest bytes in an unknown order: neither they nor what was kept can be joined to them.
  if (whole) return drop(incoming);
  if (incoming > limit_ || pending_.size() > limit_ - incoming) [[unlikely]] return drop(incoming);
  if (!pending_.append(first) || !pending_.append(second)) [[unlikely]] return drop(0);
  const UcCaptureParse parsed = uc_parse_capture(pending_.view(), sink);
  groups_ += parsed.groups;
  if (parsed.error != UcCaptureError::None) [[unlikely]] return drop(0);
  const uint64_t rest = pending_.size() - parsed.consumed;
  if (parsed.consumed != 0) {
    (void)pending_.writable_view().copy_from(pending_.view().subview(parsed.consumed));
    pending_.truncate(rest);
  }
  return true;
}

// --- LFD

namespace {

struct LogEntry {
  bool found = false;
  uint32_t read_ptr = 0, write_ptr = 0, wrap_offset = 0, version = 0;
};

void lfd_record(ByteWriter& out, uint16_t type, uint32_t dwords) {
  out.le32(uint32_t{type} << 16 | kLfdRecordMagic);
  out.le32(dwords);
}

uint32_t dwords_for(uint64_t bytes) { return static_cast<uint32_t>((bytes + 3) / 4); }

void pad_to_dword(ByteWriter& out, uint64_t bytes) { out.zeros((4 - bytes % 4) % 4); }

}  // namespace

UcLfdStatus uc_write_lfd(ConstByteView snapshot, const UcLogSections& sections, const UcLfdOptions& options, ByteWriter& out) {
  if (snapshot.size() < sections.total()) [[unlikely]] return UcLfdStatus::BadSnapshot;
  LogEntry entries[kUcLogSectionCount];
  constexpr uint32_t kLicTypes = 5;   // GUC_LIC_TYPE 1..5 (Abi section 7)
  uint32_t lic_value[kLicTypes] = {};
  bool lic_have[kLicTypes] = {};
  // The header page: guc_log_buffer_state entries recognised by their markers, then the log init config block, which is the last.
  for (uint32_t at = 0; at + kUcLogStateBytes <= kUcLogHeaderPageBytes; at += kUcLogStateBytes) {
    const uint32_t marker0 = le32_at(snapshot, at), marker1 = le32_at(snapshot, at + 4);
    if (marker0 == 0) break;
    if (marker0 == kLicMagic && marker1 == kLicVersion) {
      const uint32_t count = le32_at(snapshot, at + 8);
      const uint64_t data_at = uint64_t{at} + 12;
      if (count > (kUcLogHeaderPageBytes - data_at) / 4) [[unlikely]] return UcLfdStatus::BadSnapshot;
      for (uint32_t i = 0; i < count;) {
        const uint32_t klv = le32_at(snapshot, data_at + 4ull * i);
        const uint32_t length = klv_length(klv);
        if (length > count - i - 1) [[unlikely]] return UcLfdStatus::BadSnapshot;
        const uint16_t key = klv_key(klv);
        if (key >= abi::kLicGucSwVersion && key <= abi::kLicBuildPlatformId && length >= 1) {
          lic_value[key - 1] = le32_at(snapshot, data_at + 4ull * (i + 1));
          lic_have[key - 1] = true;
        }
        i += 1 + length;
      }
      break;
    }
    int index = -1;
    if (marker0 == kLogMarkerLog0 && marker1 == kLogMarkerLog1) index = 0;
    if (marker0 == kLogMarkerCrash0 && marker1 == kLogMarkerCrash1) index = 1;
    if (marker0 == kLogMarkerCapture0 && marker1 == kLogMarkerCapture1) index = 2;
    if (index >= 0 && !entries[index].found) {
      LogEntry& e = entries[index];
      e.found = true;
      e.read_ptr = le32_at(snapshot, at + 4 * kLogStateReadPtr);
      e.write_ptr = le32_at(snapshot, at + 4 * kLogStateWritePtr);
      e.wrap_offset = le32_at(snapshot, at + 4 * kLogStateWrapOffset);
      e.version = le32_at(snapshot, at + 4 * kLogStateVersion);
    }
  }

  out.le64(kLfdFileMagic);
  out.le32(kLfdFileVersion);
  for (uint32_t i = 0; i < kLicTypes; ++i) {
    if (!lic_have[i]) continue;
    // The LIC and LFD types 1..5 are the same numbers (Abi section 7).
    lfd_record(out, static_cast<uint16_t>(abi::kLfdFwVersion + i), 1);
    out.le32(lic_value[i]);
  }
  const ConstByteView os = options.os_build.bytes();
  lfd_record(out, abi::kLfdOsId, 1 + dwords_for(os.size()));
  out.le32(kLfdOsOther);
  out.bytes(os);
  pad_to_dword(out, os.size());

  const LogEntry& events = entries[0];
  if (events.found && events.read_ptr != events.write_ptr) {
    const uint32_t size = sections.event_bytes;
    const ConstByteView data = snapshot.subview(uc_log_section_offset(sections, UcLogSection::Event), size);
    // The older part ends at wrap_offset when the GuC gave one inside the section (status file), else at the section end.
    const uint32_t end = events.wrap_offset != 0 && events.wrap_offset <= size ? events.wrap_offset : size;
    ConstByteView first, second;
    if (events.read_ptr > end || events.write_ptr > size) [[unlikely]] {
      first = data;   // nonsense pointers: the whole section
    } else if (events.read_ptr < events.write_ptr) {
      first = data.subview(events.read_ptr, events.write_ptr - events.read_ptr);
    } else {
      first = data.subview(events.read_ptr, end - events.read_ptr);
      second = data.first(events.write_ptr);
    }
    const uint64_t bytes = 4 + first.size() + second.size();
    lfd_record(out, abi::kLfdLogEventsBuffer, dwords_for(bytes));
    out.le32(events.version);
    out.bytes(first);
    out.bytes(second);
    pad_to_dword(out, bytes);
  }

  if (entries[1].found && sections.crash_bytes != 0) {
    const ConstByteView crash = snapshot.subview(uc_log_section_offset(sections, UcLogSection::Crash), sections.crash_bytes);
    bool any = false;
    for (uint8_t b : crash) any |= b != 0;
    if (any) {
      lfd_record(out, abi::kLfdFwCrashDump, dwords_for(crash.size()));
      out.bytes(crash);
      pad_to_dword(out, crash.size());
    }
  }
  return out.ok() ? UcLfdStatus::Ok : UcLfdStatus::NoSpace;
}

}  // namespace hardware::intel_uc
