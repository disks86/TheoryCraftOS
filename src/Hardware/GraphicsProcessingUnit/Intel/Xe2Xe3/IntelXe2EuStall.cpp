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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EuStall.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

// A masked register write: bits 31:16 enable the bits 15:0 they cover.
constexpr uint32_t masked(uint32_t enable, uint32_t value) { return (enable << 16) | (value & enable); }

constexpr uint32_t kPointerFieldMask = 0xFFFCu;   // 15:2 of EUSTALL_REPORT and EUSTALL_REPORT1
constexpr uint32_t kCtrlFieldMask = 0x3FFu;       // 9:0 of EUSTALL_CTRL (MOCS 9:3, rate 2:0)

// The record field starts of a layout: instruction pointer width, first count bit, EU id, end flag.
struct RecordLayout {
  uint8_t ip_bits, counts_start, eu_start, end_bit;
};
constexpr RecordLayout kLayouts[] = {
    {29, 29, 109, 112},   // Xe2, Xe3
    {61, 61, 141, 144},   // Xe3P
};

// Bits [start, start + bits) of a little-endian 512-bit record, bits <= 64. The caller keeps start + bits within the record.
uint64_t record_bits(ConstByteView record, uint32_t start, uint32_t bits) {
  const uint32_t first = start / 8, shift = start % 8;
  const uint32_t bytes = (shift + bits + 7) / 8;   // at most 9
  uint64_t lo = 0;
  uint64_t hi = 0;
  for (uint32_t i = 0; i < bytes; ++i) {
    const uint64_t b = record[first + i];
    if (i < 8) {
      lo |= b << (8 * i);
    } else {
      hi = b;
    }
  }
  uint64_t value = lo >> shift;
  if (shift != 0) value |= hi << (64 - shift);
  return bits >= 64 ? value : value & ((uint64_t{1} << bits) - 1);
}

}  // namespace

bool decode_eu_stall_record(ConstByteView record, EuStallLayout layout, Xe2EuStallRecord* out) {
  if (record.size() != kEuStallRecordBytes) [[unlikely]] return false;
  const RecordLayout& l = kLayouts[layout == EuStallLayout::Xe3p ? 1 : 0];
  Xe2EuStallRecord r;
  r.ip = record_bits(record, 0, l.ip_bits);
  for (uint32_t n = 0; n < kEuStallReasons; ++n) {
    r.counts[n] = static_cast<uint8_t>(record_bits(record, l.counts_start + 8 * n, 8));
  }
  r.eu = static_cast<uint8_t>(record_bits(record, l.eu_start, 3));
  r.end = record_bits(record, l.end_bit, 1) != 0;
  *out = r;
  return true;
}

bool eu_stall_multiplier(uint32_t cycles, uint32_t* out) {
  const uint32_t m = cycles / kEuStallRateCycles;
  if (cycles % kEuStallRateCycles != 0 || eu_stall_rate_cycles(m) == 0) [[unlikely]] return false;
  *out = m;
  return true;
}

EuStallSpan eu_stall_span(uint32_t read_pointer, uint32_t write_pointer) {
  const uint32_t lines = (write_pointer - read_pointer) % kEuStallPointerModulus;
  EuStallSpan span;
  span.valid = lines <= kEuStallAreaLines;
  span.bytes = span.valid ? lines * kEuStallRecordBytes : 0;
  return span;
}

uint64_t eu_stall_buffer_bytes(const Xe2Topology& topology) {
  uint32_t highest = 0;
  bool any = false;
  for (uint32_t w = 0; w < kMaxDssWords; ++w) {
    const uint32_t bits = topology.geometry_dss[w] | topology.compute_dss[w];
    if (bits == 0) continue;
    highest = w * 32 + 31 - static_cast<uint32_t>(__builtin_clz(bits));
    any = true;
  }
  return any ? (uint64_t{highest} + 1) * kEuStallAreaBytes : 0;
}

const char* eu_stall_status_name(EuStallStatus status) {
  switch (status) {
    case EuStallStatus::Ok: return "ok";
    case EuStallStatus::Unsupported: return "unsupported";
    case EuStallStatus::BadArgument: return "bad argument";
    case EuStallStatus::AlreadyOpen: return "already open";
    case EuStallStatus::NotOpen: return "not open";
    case EuStallStatus::Forcewake: return "forcewake";
    case EuStallStatus::HandshakeTimeout: return "handshake timeout";
    case EuStallStatus::Reset: return "reset";
  }
  return "?";
}

IntelXe2EuStall::IntelXe2EuStall(IntelXe2Mmio& mmio, IntelXe2Steering& steering, IntelXe2Forcewake& forcewake,
                                 driver::ITimeSource& time, const Xe2Identity& identity, const Xe2Topology& topology,
                                 bool virtual_function)
    : mmio_(mmio),
      steering_(steering),
      forcewake_(forcewake),
      time_(time),
      topology_(topology),
      layout_(eu_stall_layout(identity.graphics_version())),
      uncached_mocs_(mocs_indices(identity.platform).uncached),
      handshake_14027054324_(gt_workarounds(identity, Gt::Primary).eu_stall_handshake_14027054324) {
  const uint64_t bytes = eu_stall_buffer_bytes(topology);
  core_limit_ = static_cast<uint32_t>(bytes / kEuStallAreaBytes);
  supported_ = !virtual_function && topology.gt == Gt::Primary && core_limit_ != 0;
}

IntelXe2EuStall::~IntelXe2EuStall() {
  // A stream left open is stopped as close() does it (sampling off, the 35.11 disable handshake, the wells released).
  if (is_open()) static_cast<void>(close());
}

SteerTarget IntelXe2EuStall::target(uint32_t xe_core) const {
  const uint32_t per_group = steering_.targets(Gt::Primary).dss_per_group;
  const uint32_t n = per_group == 0 ? 4u : per_group;
  return {static_cast<uint8_t>(xe_core / n), static_cast<uint8_t>(xe_core % n)};
}

uint32_t IntelXe2EuStall::read_write_pointer(uint32_t xe_core, bool* overflow) {
  const uint32_t report = steering_.read_instance(Gt::Primary, reg::kXehpcEustallReport, target(xe_core));
  *overflow = (report & reg::kXehpcEustallReportOverflowDrop) != 0;
  return reg::kXehpcEustallReportWritePtrMask.take(report);
}

void IntelXe2EuStall::clear_overflow(uint32_t xe_core) {
  // Version 20 and later clear the bit by writing 0 to it (Ponte Vecchio wrote 1); every part of this family is version 20 or later.
  steering_.write_instance(Gt::Primary, reg::kXehpcEustallReport, target(xe_core), masked(reg::kXehpcEustallReportOverflowDrop, 0));
}

void IntelXe2EuStall::write_read_pointer(uint32_t xe_core, uint32_t pointer) {
  steering_.write_instance(Gt::Primary, reg::kXehpcEustallReport1, target(xe_core),
                           masked(kPointerFieldMask, reg::kXehpcEustallReport1ReadPtrMask.place(pointer)));
}

bool IntelXe2EuStall::handshake(uint32_t request, uint32_t expected) {
  mmio_.write32(reg::kSwfScratchpad, request);
  return mmio_.wait_for(reg::kSwfScratchpad, kEuStallHandshakeMask, expected, time_, kEuStallHandshakeTimeoutUs);
}

EuStallStatus IntelXe2EuStall::open(const Xe2EuStallConfig& config) {
  if (!supported_) [[unlikely]] return EuStallStatus::Unsupported;
  if (eu_stall_rate_cycles(config.rate_multiplier) == 0) [[unlikely]] return EuStallStatus::BadArgument;
  const uint64_t bytes = uint64_t{core_limit_} * kEuStallAreaBytes;
  if ((config.ggtt_address % kEuStallRecordBytes) != 0 || bytes > (uint64_t{1} << 32) - config.ggtt_address ||
      config.buffer.size() < bytes) [[unlikely]] {
    return EuStallStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return EuStallStatus::AlreadyOpen;

  // Step 1: runtime power is the caller's; the render well and the GT well (steering needs it, 6.3).
  intel_mem::IntelMemForcewake& fw = forcewake_.gt(Gt::Primary);
  const intel_mem::DomainMask wells = intel_mem::domain_bit(Domain::Render) | intel_mem::domain_bit(Domain::Gt);
  if (fw.get(wells) != ForcewakeStatus::Ok) [[unlikely]] return EuStallStatus::Forcewake;
  if (handshake_14027054324_ && !handshake(kEuStallHandshakeRequest, kEuStallHandshakeMask)) [[unlikely]] {
    // Withdraw the request so the firmware is not left waiting on a stream that never started.
    mmio_.write32(reg::kSwfScratchpad, kEuStallHandshakeDisable);
    fw.put(wells);
    return EuStallStatus::HandshakeTimeout;
  }

  // Step 2: every area starts empty, with no overflow left from a previous session.
  for (uint32_t c = 0; c < core_limit_; ++c) {
    cores_[c] = {};
    if (!topology_.has_dss(c)) continue;
    bool overflow = false;
    const uint32_t write = read_write_pointer(c, &overflow);
    if (overflow) clear_overflow(c);
    write_read_pointer(c, write);
    cores_[c].read_pointer = write;
  }

  // Step 3.
  const uint32_t ctrl = reg::kEustallMocs.place(mocs_field(uncached_mocs_, false)) |
                        reg::kEustallSampleRate.place(config.rate_multiplier);
  steering_.write_multicast(Gt::Primary, reg::kXehpcEustallCtrl, masked(kCtrlFieldMask, ctrl));
  steering_.write_multicast(Gt::Primary, reg::kXehpcEustallBaseUpper, 0);
  const uint32_t base = reg::kXehpcEustallBaseBufAddr.place(config.ggtt_address >> 6) |
                        reg::kXehpcEustallBaseXecoreBufSz.place(kEuStallAreaSizeCode) | reg::kXehpcEustallBaseEnableSampling;
  steering_.write_multicast(Gt::Primary, reg::kXehpcEustallBase, base);

  buffer_ = config.buffer;
  reset_seen_ = false;
  open_ = true;
  return EuStallStatus::Ok;
}

EuStallPoll IntelXe2EuStall::poll() {
  EuStallPoll result;
  kernel::ScopedMutex lock(mutex_);
  if (!open_) [[unlikely]] {
    result.status = EuStallStatus::NotOpen;
    return result;
  }
  if (reset_seen_ || steering_.read_steered(Gt::Primary, reg::kXehpcEustallBase) == 0) [[unlikely]] {
    reset_seen_ = true;
    result.status = EuStallStatus::Reset;
    return result;
  }
  for (uint32_t c = 0; c < core_limit_; ++c) {
    if (!topology_.has_dss(c)) continue;
    bool overflow = false;
    const uint32_t write = read_write_pointer(c, &overflow);
    cores_[c].overflow |= overflow;
    result.dropped |= cores_[c].overflow;
    const EuStallSpan span = eu_stall_span(cores_[c].read_pointer, write);
    if (!span.valid) [[unlikely]] {
      // Not a distance the hardware can produce: count the area as having lost data, and let read() resynchronise it.
      cores_[c].overflow = true;
      result.dropped = true;
      continue;
    }
    result.bytes_available += span.bytes;
  }
  return result;
}

EuStallRead IntelXe2EuStall::read(ByteView out) {
  EuStallRead result;
  kernel::ScopedMutex lock(mutex_);
  if (!open_) [[unlikely]] {
    result.status = EuStallStatus::NotOpen;
    return result;
  }
  if (reset_seen_) [[unlikely]] {
    result.status = EuStallStatus::Reset;
    return result;
  }
  uint64_t room = out.size() - out.size() % kEuStallRecordBytes;
  for (uint32_t c = 0; c < core_limit_; ++c) {
    if (!topology_.has_dss(c)) continue;
    Core& core = cores_[c];
    bool overflow = false;
    const uint32_t write = read_write_pointer(c, &overflow);
    const bool dropped = core.overflow || overflow;
    const EuStallSpan span = eu_stall_span(core.read_pointer, write);
    uint32_t pointer = core.read_pointer;
    if (!span.valid) [[unlikely]] {
      // Resynchronise: the area's contents cannot be trusted.
      pointer = write;
    } else {
      uint32_t left = span.bytes;
      const ConstByteView area = buffer_.subview(uint64_t{c} * kEuStallAreaBytes, kEuStallAreaBytes);
      while (left != 0 && room != 0) {
        const uint32_t offset = eu_stall_area_offset(pointer);
        uint32_t chunk = static_cast<uint32_t>(kEuStallAreaBytes) - offset;   // up to the end of the area (the wrap)
        chunk = chunk < left ? chunk : left;
        chunk = chunk < room ? chunk : static_cast<uint32_t>(room);
        const bool copied = out.subview(result.bytes, chunk).copy_from(area.subview(offset, chunk));
        if (!copied) [[unlikely]] break;
        result.bytes += chunk;
        room -= chunk;
        left -= chunk;
        pointer = (pointer + chunk / kEuStallRecordBytes) % kEuStallPointerModulus;
      }
    }
    if (pointer != core.read_pointer) {
      write_read_pointer(c, pointer);
      core.read_pointer = pointer;
    }
    if (dropped) {
      if (overflow) clear_overflow(c);
      core.overflow = false;
      result.dropped = true;
    }
  }
  return result;
}

void IntelXe2EuStall::stop_locked() {
  steering_.write_multicast(Gt::Primary, reg::kXehpcEustallBase, 0);
  open_ = false;
  buffer_ = {};
}

EuStallStatus IntelXe2EuStall::close() {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) [[unlikely]] return EuStallStatus::NotOpen;
  stop_locked();
  bool acknowledged = true;
  if (handshake_14027054324_) acknowledged = handshake(kEuStallHandshakeDisable, 0);
  forcewake_.gt(Gt::Primary).put(intel_mem::domain_bit(Domain::Render) | intel_mem::domain_bit(Domain::Gt));
  if (!acknowledged) [[unlikely]] return EuStallStatus::HandshakeTimeout;
  return EuStallStatus::Ok;
}

bool IntelXe2EuStall::is_open() {
  kernel::ScopedMutex lock(mutex_);
  return open_;
}

}  // namespace hardware::intel_xe2
