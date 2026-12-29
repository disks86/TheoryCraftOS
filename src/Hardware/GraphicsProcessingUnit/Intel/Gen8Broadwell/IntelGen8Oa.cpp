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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kMask40 = (uint64_t{1} << 40) - 1;
constexpr uint32_t kIdDword = 0, kTimestampDword = 1;
constexpr uint32_t kSubslicesPerSliceBits = 3;   // OaMetrics: Mesa numbers subslices with 3 bits per slice on every Gen8 part

// A report's dwords, read little-endian from the byte view (no alignment assumed).
uint32_t dword_at(ConstByteView bytes, uint32_t index) {
  const uint32_t o = index * 4;
  return uint32_t{bytes[o]} | (uint32_t{bytes[o + 1]} << 8) | (uint32_t{bytes[o + 2]} << 16) | (uint32_t{bytes[o + 3]} << 24);
}

void store_dword(ByteView bytes, uint32_t offset, uint32_t value) {
  bytes[offset] = static_cast<uint8_t>(value);
  bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
  bytes[offset + 2] = static_cast<uint8_t>(value >> 16);
  bytes[offset + 3] = static_cast<uint8_t>(value >> 24);
}

uint32_t load_dword(ConstByteView bytes, uint32_t offset) {
  return uint32_t{bytes[offset]} | (uint32_t{bytes[offset + 1]} << 8) | (uint32_t{bytes[offset + 2]} << 16) |
         (uint32_t{bytes[offset + 3]} << 24);
}

bool sets_platform(const oa::MetricSet& set, Gen8Platform platform) { return set.cherryview == (platform == Gen8Platform::Cherryview); }

}  // namespace

// ---------------------------------------------------------------- reports

bool gen8_oa_decode(Gen8OaFormat format, ConstByteView report, Gen8OaReport* out) {
  const uint32_t bytes = gen8_oa_report_bytes(format);
  if (bytes == 0 || out == nullptr || report.size() < bytes) [[unlikely]] return false;
  Gen8OaReport r;
  r.id = dword_at(report, 0);
  r.timestamp = dword_at(report, 1);
  r.context_id = dword_at(report, 2);
  r.gpu_ticks = dword_at(report, 3);
  switch (format) {
    case Gen8OaFormat::A12:
    case Gen8OaFormat::A12B8C8:
      for (uint32_t n = 0; n < 12; ++n) r.a[7 + n] = dword_at(report, 4 + n);
      r.a_present = uint64_t{0xfff} << 7;
      if (format == Gen8OaFormat::A12B8C8) {
        for (uint32_t n = 0; n < kOaBCounters; ++n) r.b[n] = dword_at(report, 16 + n);
        for (uint32_t n = 0; n < kOaCCounters; ++n) r.c[n] = dword_at(report, 24 + n);
        r.b_present = r.c_present = true;
      }
      break;
    case Gen8OaFormat::A32u40A4u32B8C8:
      // A0..A31 low dwords at 4..35, their high bytes as 32 bytes from byte 160, A32..A35 at 36..39, B at 48, C at 56.
      for (uint32_t n = 0; n < 32; ++n) r.a[n] = dword_at(report, 4 + n) | (uint64_t{report[160 + n]} << 32);
      for (uint32_t n = 0; n < 4; ++n) r.a[32 + n] = dword_at(report, 36 + n);
      for (uint32_t n = 0; n < kOaBCounters; ++n) r.b[n] = dword_at(report, 48 + n);
      for (uint32_t n = 0; n < kOaCCounters; ++n) r.c[n] = dword_at(report, 56 + n);
      r.a_present = (uint64_t{1} << kOaACounters) - 1;
      r.a_wide = 0xffffffffull;
      r.b_present = r.c_present = true;
      break;
    case Gen8OaFormat::C4B8:
      for (uint32_t n = 0; n < 4; ++n) r.c[n] = dword_at(report, 4 + n);
      for (uint32_t n = 0; n < kOaBCounters; ++n) r.b[n] = dword_at(report, 8 + n);
      r.b_present = r.c_present = true;   // C4..C7 are not carried and read 0
      break;
  }
  *out = r;
  return true;
}

bool gen8_oa_difference(const Gen8OaReport& start, const Gen8OaReport& end, Gen8OaReport* out) {
  if (out == nullptr || start.a_present != end.a_present || start.a_wide != end.a_wide || start.b_present != end.b_present ||
      start.c_present != end.c_present) [[unlikely]]
    return false;
  Gen8OaReport d = end;
  d.timestamp = end.timestamp - start.timestamp;
  d.gpu_ticks = end.gpu_ticks - start.gpu_ticks;
  for (uint32_t n = 0; n < kOaACounters; ++n) {
    const uint64_t mask = (end.a_wide >> n) & 1 ? kMask40 : 0xffffffffull;
    d.a[n] = ((end.a[n] - start.a[n]) & mask) & (((end.a_present >> n) & 1) ? ~uint64_t{0} : 0);
  }
  for (uint32_t n = 0; n < kOaBCounters; ++n) d.b[n] = end.b[n] - start.b[n];
  for (uint32_t n = 0; n < kOaCCounters; ++n) d.c[n] = end.c[n] - start.c[n];
  *out = d;
  return true;
}

// ---------------------------------------------------------------- metric sets

uint32_t gen8_oa_set_count(Gen8Platform platform) {
  uint32_t n = 0;
  for (const oa::MetricSet& set : oa::kSets) n += sets_platform(set, platform);
  return n;
}

const oa::MetricSet* gen8_oa_set(Gen8Platform platform, uint32_t index) {
  for (const oa::MetricSet& set : oa::kSets) {
    if (!sets_platform(set, platform)) continue;
    if (index == 0) return &set;
    --index;
  }
  return nullptr;
}

const oa::MetricSet* gen8_oa_find_set(Gen8Platform platform, StringView symbol_or_guid) {
  if (symbol_or_guid.empty()) [[unlikely]] return nullptr;
  for (const oa::MetricSet& set : oa::kSets) {
    if (!sets_platform(set, platform)) continue;
    if (StringView(set.symbol) == symbol_or_guid || StringView(set.guid) == symbol_or_guid) return &set;
  }
  return nullptr;
}

ArrayView<const oa::Counter> gen8_oa_counters(const oa::MetricSet& set) {
  return ArrayView<const oa::Counter>(oa::kCounters).subview(set.counter_first, set.counter_count);
}

Gen8OaMasks gen8_oa_masks(const Gen8Topology& topology) {
  Gen8OaMasks masks;
  masks.slices = topology.slice_mask;
  for (uint32_t s = 0; s < kMaxSlices; ++s) masks.subslices |= uint32_t{topology.subslice_mask[s]} << (s * kSubslicesPerSliceBits);
  return masks;
}

bool gen8_oa_condition_holds(oa::Condition condition, uint8_t mask, const Gen8OaMasks& masks, bool query_mode) {
  switch (condition) {
    case oa::Condition::Always: return true;
    case oa::Condition::SliceMask: return (masks.slices & mask) != 0;
    case oa::Condition::SubsliceMask: return (masks.subslices & mask) != 0;
    case oa::Condition::QueryMode: return query_mode;
  }
  return false;
}

MemStatus gen8_oa_set_writes(const oa::MetricSet& set, const Gen8OaMasks& masks, ArrayView<oa::RegisterWrite> out, uint32_t* count) {
  if (count == nullptr) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const oa::NoaGroup> groups = ArrayView<const oa::NoaGroup>(oa::kNoaGroups).subview(set.noa_first, set.noa_count);
  const ArrayView<const oa::RegisterWrite> all(oa::kWrites);
  // Count first, so that a short `out` changes nothing and says how much is needed.
  uint32_t needed = set.oa_count + set.flex_count;
  for (const oa::NoaGroup& g : groups)
    if (gen8_oa_condition_holds(g.condition, g.mask, masks)) needed += g.count;
  *count = needed;
  if (out.size() < needed) [[unlikely]] return MemStatus::NoSpace;
  uint32_t n = 0;
  // Priorities are small (0 to 5 in the companion): one pass per priority keeps the companion's order within a priority.
  uint32_t highest = 0;
  for (const oa::NoaGroup& g : groups) highest = g.priority > highest ? g.priority : highest;
  for (uint32_t priority = 0; priority <= highest; ++priority) {
    for (const oa::NoaGroup& g : groups) {
      if (g.priority != priority || !gen8_oa_condition_holds(g.condition, g.mask, masks)) continue;
      for (const oa::RegisterWrite& w : all.subview(g.first, g.count)) out[n++] = w;
    }
  }
  for (const oa::RegisterWrite& w : all.subview(set.oa_first, set.oa_count)) out[n++] = w;
  for (const oa::RegisterWrite& w : all.subview(set.flex_first, set.flex_count)) out[n++] = w;
  return MemStatus::Ok;
}

void gen8_oa_flex_values(const oa::MetricSet& set, uint32_t (&values)[7]) {
  for (uint32_t& v : values) v = 0;
  for (const oa::RegisterWrite& w : ArrayView<const oa::RegisterWrite>(oa::kWrites).subview(set.flex_first, set.flex_count)) {
    for (uint32_t i = 0; i < 7; ++i)
      if (oa_reg::kEuPerfCntCtl[i] == w.address) values[i] = w.value;
  }
}

MemStatus gen8_oa_emit_writes(intel_mem::IntelMemCommandWriter& w, ArrayView<const oa::RegisterWrite> writes) {
  uint64_t done = 0;
  while (done < writes.size()) {
    const uint64_t left = writes.size() - done;
    const uint32_t pairs = static_cast<uint32_t>(left < kOaLriPairs ? left : kOaLriPairs);
    if (!w.room(1 + 2 * uint64_t{pairs})) [[unlikely]] return MemStatus::NoSpace;
    (void)w.emit(hw::mi_lri_header(pairs, false));
    for (const oa::RegisterWrite& r : writes.subview(done, pairs)) {
      (void)w.emit(r.address);
      (void)w.emit(r.value);
    }
    done += pairs;
  }
  return MemStatus::Ok;
}

MemStatus gen8_oa_emit_context_registers(intel_mem::IntelMemCommandWriter& w, uint32_t context_control, const uint32_t (&flex)[7]) {
  if (!w.room(1 + 2 * 8)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(hw::mi_lri_header(8, false));
  (void)w.emit(oa_reg::kOaCtxControl);
  (void)w.emit(context_control);
  for (uint32_t i = 0; i < 7; ++i) {
    (void)w.emit(oa_reg::kEuPerfCntCtl[i]);
    (void)w.emit(flex[i]);
  }
  return MemStatus::Ok;
}

MemStatus gen8_oa_write_context_image(ArrayView<uint32_t> state_page, uint32_t context_control, const uint32_t (&flex)[7]) {
  int32_t slots[8];
  slots[0] = IntelGen8ContextImage::find_value_slot(state_page, oa_reg::kOaCtxControl, kGen8OaControlRegDword);
  for (uint32_t i = 0; i < 7; ++i)
    slots[1 + i] = IntelGen8ContextImage::find_value_slot(state_page, oa_reg::kEuPerfCntCtl[i], kGen8EuPerfCtl0RegDword + 2 * i);
  for (int32_t slot : slots)
    if (slot < 0 || static_cast<uint64_t>(slot) >= state_page.size()) [[unlikely]] return MemStatus::Invalid;
  state_page[static_cast<uint32_t>(slots[0])] = context_control;
  for (uint32_t i = 0; i < 7; ++i) state_page[static_cast<uint32_t>(slots[1 + i])] = flex[i];
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- IntelGen8OaUnit

bool gen8_oa_size_code(uint64_t bytes, uint32_t* code) {
  constexpr uint64_t kSmallest = 128 * 1024;
  for (uint32_t c = 0; c < 8; ++c) {
    if (bytes == kSmallest << c) {
      *code = c;
      return true;
    }
  }
  return false;
}

MemStatus IntelGen8OaUnit::start(const Gen8OaBufferPlacement& buffer, Gen8OaFormat format) {
  if (running_) [[unlikely]] return MemStatus::Busy;
  const uint32_t report = gen8_oa_report_bytes(format);
  uint32_t code = 0;
  if (report == 0 || !gen8_oa_size_code(buffer.cpu.size(), &code)) [[unlikely]] return MemStatus::BadArgument;
  // OABUFFER holds the address above the size bits: aligned to the buffer's size, and below 4 GiB (OABUFFER_UDW is written 0).
  if ((buffer.ggtt & (buffer.cpu.size() - 1)) != 0 || buffer.ggtt > 0xffffffffull - buffer.cpu.size() + 1) [[unlikely]]
    return MemStatus::BadArgument;
  buffer_ = buffer;
  format_ = format;
  report_bytes_ = report;
  size_code_ = code;
  MemStatus s = program_buffer();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 6. i915 does not use the context filter: it keeps every report.
  if (!write(oa_reg::kOaControl, (static_cast<uint32_t>(format) << 2) | oa_reg::kControlEnable)) [[unlikely]] return MemStatus::NoWake;
  running_ = true;
  return MemStatus::Ok;
}

// Step 5, in its order: the OABUFFER write after the head and before the tail; then the buffer cleared.
MemStatus IntelGen8OaUnit::program_buffer() {
  const uint32_t base = static_cast<uint32_t>(buffer_.ggtt);
  const bool ok = write(oa_reg::kOaStatus, 0) && write(oa_reg::kOaHeadPtr, base) && write(oa_reg::kOaBufferUdw, 0) &&
                  write(oa_reg::kOaBuffer, base | (size_code_ << 3) | oa_reg::kBufferGgtt) && write(oa_reg::kOaTailPtr, base);
  if (!ok) [[unlikely]] return MemStatus::NoWake;
  buffer_.cpu.fill(0);
  head_ = 0;
  return MemStatus::Ok;
}

MemStatus IntelGen8OaUnit::read(ByteView out, Gen8OaReadResult* result) {
  if (result == nullptr) [[unlikely]] return MemStatus::BadArgument;
  *result = Gen8OaReadResult{};
  if (!running_) [[unlikely]] return MemStatus::NotReady;
  uint32_t status = 0, tail_register = 0;
  if (!uncore_.read32(oa_reg::kOaStatus, &status) || !uncore_.read32(oa_reg::kOaTailPtr, &tail_register)) [[unlikely]]
    return MemStatus::NoWake;
  if (status == 0xffffffffu || tail_register == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  // Step 4 first for an overflow: the reports in the buffer are no longer in order; the buffer starts again.
  if ((status & oa_reg::kStatusBufferOverflow) != 0) {
    MemStatus s = program_buffer();
    if (s != MemStatus::Ok) [[unlikely]] return s;
    result->overflow_restarted = true;
    return MemStatus::Ok;
  }
  const uint64_t size = buffer_.cpu.size();
  const uint64_t base = buffer_.ggtt;
  const uint64_t tail_address = tail_register & oa_reg::kPointerMask;
  if (tail_address < base || tail_address - base >= size) [[unlikely]] return MemStatus::Invalid;
  // Step 1: the tail may be ahead of what is in memory; step back over reports whose ID and timestamp are still zero.
  uint64_t tail = tail_address - base;
  tail -= tail % report_bytes_;
  uint64_t available = (tail + size - head_) % size;
  while (available != 0) {
    const uint64_t last = (tail + size - report_bytes_) % size;
    const ConstByteView r = buffer_.cpu.subview(last, report_bytes_);
    if (load_dword(r, 4 * kIdDword) != 0 || load_dword(r, 4 * kTimestampDword) != 0) break;
    tail = last;
    available -= report_bytes_;
  }
  // Step 2: the reports from head to tail, each consumed one zeroed in its ID and timestamp.
  uint64_t head = head_;
  uint64_t copied = 0;
  while (available != 0 && out.size() - copied >= report_bytes_) {
    ByteView r = buffer_.cpu.subview(head, report_bytes_);
    out.subview(copied, report_bytes_).copy_from(r);
    store_dword(r, 4 * kIdDword, 0);
    store_dword(r, 4 * kTimestampDword, 0);
    copied += report_bytes_;
    available -= report_bytes_;
    head = (head + report_bytes_) % size;
    ++result->reports;
  }
  result->bytes = copied;
  // Step 3.
  if (head != head_) {
    if (!write(oa_reg::kOaHeadPtr, static_cast<uint32_t>(base + head))) [[unlikely]] return MemStatus::NoWake;
    head_ = static_cast<uint32_t>(head);
  }
  // Step 4, a lost report: bits 0 and 2 cleared, the two wrap bits set in the same write (Gen8 to Gen11).
  if ((status & oa_reg::kStatusReportLost) != 0) {
    const uint32_t ack = (status & ~(oa_reg::kStatusReportLost | oa_reg::kStatusCounterOverflow)) | oa_reg::kStatusHeadWrap |
                         oa_reg::kStatusTailWrap;
    if (!write(oa_reg::kOaStatus, ack)) [[unlikely]] return MemStatus::NoWake;
    result->report_lost = true;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8OaUnit::stop() {
  if (!running_) return MemStatus::Ok;
  running_ = false;
  MemStatus result = MemStatus::Ok;
  if (!write(oa_reg::kOaControl, 0)) [[unlikely]] {
    result = MemStatus::NoWake;
  } else {
    uint32_t value = oa_reg::kControlEnable;
    const bool off = driver::IRegisterSpace::poll(time_, kDisableTimeoutUs, kPollUs, [&] {
      if (!uncore_.read32(oa_reg::kOaControl, &value)) return false;
      return (value & oa_reg::kControlEnable) == 0 || value == 0xffffffffu;
    });
    if (value == 0xffffffffu) [[unlikely]] result = MemStatus::Dead;
    else if (!off) [[unlikely]] result = MemStatus::Timeout;
  }
  return result;
}

MemStatus IntelGen8OaUnit::disable_noa() {
  uint32_t chicken = 0;
  if (!uncore_.read32(oa_reg::kGdtChickenBits, &chicken)) [[unlikely]] return MemStatus::NoWake;
  if (chicken == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  if (!write(oa_reg::kGdtChickenBits, chicken & ~oa_reg::kNoaEnable)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
