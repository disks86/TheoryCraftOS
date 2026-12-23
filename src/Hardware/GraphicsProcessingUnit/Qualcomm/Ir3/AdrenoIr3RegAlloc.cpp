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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3RegAlloc.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Registers.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_ir3 {

namespace {

constexpr uint32_t kFileCount = 4;
constexpr uint32_t kBitmapWords = 6;   // 384 halves: the full GPR file r0.x-r47.w
constexpr uint8_t kSharedLast = 0xdf;

constexpr bool is_shared(RegFile f) { return f == RegFile::Shared || f == RegFile::SharedHalf; }
constexpr bool is_half(RegFile f) { return f == RegFile::Half || f == RegFile::SharedHalf; }

// The regids a register of `file` may start at and end before.
constexpr uint32_t file_first(RegFile f) { return is_shared(f) ? kRegSharedFirst : 0; }
constexpr uint32_t file_limit(RegFile f) { return is_shared(f) ? kSharedLast + 1u : kRegSharedFirst; }

struct Bitmap {
  uint64_t words[kFileCount][kBitmapWords] = {};

  bool free(const StorageSpan& s) const {
    for (uint32_t i = s.first; i < static_cast<uint32_t>(s.first) + s.count; ++i)
      if ((words[s.file_index][i >> 6] >> (i & 63)) & 1) return false;
    return true;
  }
  void set(const StorageSpan& s, bool value) {
    for (uint32_t i = s.first; i < static_cast<uint32_t>(s.first) + s.count; ++i) {
      const uint64_t bit = uint64_t{1} << (i & 63);
      words[s.file_index][i >> 6] = value ? (words[s.file_index][i >> 6] | bit) : (words[s.file_index][i >> 6] & ~bit);
    }
  }
};

bool spans_overlap(const StorageSpan& a, const StorageSpan& b) {
  return a.file_index == b.file_index && a.first < b.first + b.count && b.first < a.first + a.count;
}

bool times_overlap(const VirtualRegister& a, const VirtualRegister& b) { return a.start <= b.end && b.start <= a.end; }

bool valid_placement(const VirtualRegister& r, uint32_t regid) {
  return regid >= file_first(r.file) && regid + r.width <= file_limit(r.file) && (regid - file_first(r.file)) % r.align == 0;
}

// Sorts `order` by the start of each register (stable merge sort, bottom up, through `scratch` of the same size).
void sort_by_start(ArrayView<const VirtualRegister> regs, List<uint32_t>& order, List<uint32_t>& scratch) {
  const uint64_t n = order.count();
  List<uint32_t>* from = &order;
  List<uint32_t>* to = &scratch;
  for (uint64_t width = 1; width < n; width *= 2) {
    for (uint64_t lo = 0; lo < n; lo += 2 * width) {
      const uint64_t mid = lo + width < n ? lo + width : n;
      const uint64_t hi = lo + 2 * width < n ? lo + 2 * width : n;
      uint64_t a = lo, b = mid, k = lo;
      while (a < mid && b < hi) (*to)[k++] = regs[(*from)[b]].start < regs[(*from)[a]].start ? (*from)[b++] : (*from)[a++];
      while (a < mid) (*to)[k++] = (*from)[a++];
      while (b < hi) (*to)[k++] = (*from)[b++];
    }
    List<uint32_t>* t = from;
    from = to;
    to = t;
  }
  if (from != &order)
    for (uint64_t i = 0; i < n; ++i) order[i] = (*from)[i];
}

AllocResult fail(AllocStatus status, uint32_t index) {
  AllocResult r;
  r.status = status;
  r.index = index;
  return r;
}

}  // namespace

const char* alloc_status_name(AllocStatus status) {
  switch (status) {
    case AllocStatus::Ok: return "ok";
    case AllocStatus::OutOfMemory: return "out of memory";
    case AllocStatus::BadRegister: return "bad register";
    case AllocStatus::Conflict: return "fixed registers conflict";
    case AllocStatus::OutOfRegisters: return "out of registers";
  }
  return "unknown";
}

StorageSpan storage_span(bool merged, RegFile file, uint8_t regid, uint8_t width) {
  StorageSpan s;
  const uint32_t base = regid - file_first(file);
  if (!is_half(file)) {
    s.file_index = is_shared(file) ? 2 : 0;
    s.first = static_cast<uint16_t>(base * 2);
    s.count = static_cast<uint16_t>(width * 2);
  } else {
    // A half register is one half of the full file on merged chips (5.2) and a register of its own file otherwise.
    s.file_index = static_cast<uint8_t>((is_shared(file) ? 2 : 0) + (merged ? 0 : 1));
    s.first = static_cast<uint16_t>(base);
    s.count = width;
  }
  return s;
}

AllocResult allocate_registers(allocators::IAllocator& allocator, const ChipInfo& chip, ArrayView<const VirtualRegister> regs,
                               ArrayView<uint8_t> regids) {
  const uint64_t n = regs.size();
  if (regids.size() != n || n > UINT32_MAX) [[unlikely]] return fail(AllocStatus::BadRegister, 0);
  const bool merged = chip.has(kFeatureMergedRegisters);
  const bool shared_ok = chip.has(kFeatureSharedRegisters);
  List<uint32_t> fixed(allocator), order(allocator), scratch(allocator), active(allocator);
  for (uint32_t i = 0; i < n; ++i) {
    const VirtualRegister& r = regs[i];
    const bool bad_shape = r.end < r.start || r.width == 0 || r.width > 16 || (r.align != 1 && r.align != 2 && r.align != 4);
    if (bad_shape || (is_shared(r.file) && !shared_ok)) [[unlikely]] return fail(AllocStatus::BadRegister, i);
    if (r.fixed != kNotFixed) {
      if (!valid_placement(r, r.fixed)) [[unlikely]] return fail(AllocStatus::BadRegister, i);
      if (!fixed.push_back(i)) [[unlikely]] return fail(AllocStatus::OutOfMemory, i);
    } else if (!order.push_back(i)) [[unlikely]] {
      return fail(AllocStatus::OutOfMemory, i);
    }
  }
  // Fixed registers first: they may not collide with each other.
  List<StorageSpan> fixed_spans(allocator);
  if (!fixed_spans.resize(fixed.count())) [[unlikely]] return fail(AllocStatus::OutOfMemory, 0);
  for (uint64_t a = 0; a < fixed.count(); ++a) {
    const VirtualRegister& ra = regs[fixed[a]];
    fixed_spans[a] = storage_span(merged, ra.file, ra.fixed, ra.width);
    regids[fixed[a]] = ra.fixed;
    for (uint64_t b = 0; b < a; ++b) {
      if (times_overlap(ra, regs[fixed[b]]) && spans_overlap(fixed_spans[a], fixed_spans[b])) [[unlikely]] {
        return fail(AllocStatus::Conflict, fixed[a]);
      }
    }
  }
  if (!scratch.resize(order.count()) || !active.reserve(64)) [[unlikely]] return fail(AllocStatus::OutOfMemory, 0);
  sort_by_start(regs, order, scratch);
  // Linear scan: the active registers' storage is marked in `busy`; a register is placed at the lowest aligned regid whose storage is
  // free now and is not claimed by a fixed register live at the same time.
  Bitmap busy;
  for (const uint32_t index : order) {
    const VirtualRegister& r = regs[index];
    for (uint64_t k = 0; k < active.count();) {
      const VirtualRegister& other = regs[active[k]];
      if (other.end < r.start) {
        busy.set(storage_span(merged, other.file, regids[active[k]], other.width), false);
        active[k] = active[active.count() - 1];
        (void)active.remove_at(active.count() - 1);
      } else {
        ++k;
      }
    }
    bool placed = false;
    for (uint32_t regid = file_first(r.file); regid + r.width <= file_limit(r.file) && !placed; regid += r.align) {
      const StorageSpan span = storage_span(merged, r.file, static_cast<uint8_t>(regid), r.width);
      if (!busy.free(span)) continue;
      bool clash = false;
      for (uint64_t f = 0; f < fixed.count() && !clash; ++f) clash = times_overlap(r, regs[fixed[f]]) && spans_overlap(span, fixed_spans[f]);
      if (clash) continue;
      regids[index] = static_cast<uint8_t>(regid);
      busy.set(span, true);
      placed = true;
    }
    if (!placed) [[unlikely]] return fail(AllocStatus::OutOfRegisters, index);
    if (!active.push_back(index)) [[unlikely]] return fail(AllocStatus::OutOfMemory, index);
  }
  // The footprints, through the register model of AdrenoIr3Registers.
  RegisterFootprint footprint(chip);
  for (uint32_t i = 0; i < n; ++i) {
    RegisterRange range;
    range.regid = regids[i];
    range.count = regs[i].width;
    range.half = is_half(regs[i].file);
    if (footprint.use(range) != RangeStatus::Ok) [[unlikely]] return fail(AllocStatus::BadRegister, i);
  }
  AllocResult result;
  result.usage.full_footprint = footprint.full_footprint();
  result.usage.half_footprint = footprint.half_footprint();
  result.usage.uses_shared = footprint.uses_shared();
  result.usage.max_shared_regid = footprint.max_shared_regid();
  return result;
}

}  // namespace hardware::adreno_ir3
