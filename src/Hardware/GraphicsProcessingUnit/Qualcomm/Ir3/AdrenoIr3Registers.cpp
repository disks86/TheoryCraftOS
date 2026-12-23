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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Registers.hpp"

namespace hardware::adreno_ir3 {
namespace {

constexpr bool is_file(RegClass c) { return c == RegClass::Gpr || c == RegClass::Shared; }
constexpr uint32_t file_base(RegClass c) { return c == RegClass::Shared ? kRegSharedFirst : 0; }

// The storage a range occupies as full-register units relative to its file, on merged chips: [first, last] in full regids. Half
// regids h and h+1 share full regid h >> 1.
struct Span {
  uint32_t first;
  uint32_t last;
};

constexpr Span full_span(const RegisterRange& r, bool merged) {
  const uint32_t base = file_base(reg_class(r.regid));
  const uint32_t first = r.regid - base;
  const uint32_t last = first + r.count - 1;
  if (r.half && merged) return {first >> 1, last >> 1};
  return {first, last};
}

}  // namespace

RangeStatus check_range(const ChipInfo& chip, const RegisterRange& range) {
  if (range.count == 0) [[unlikely]] return RangeStatus::Empty;
  if (!regid_valid(chip, range.regid)) [[unlikely]] return RangeStatus::InvalidRegister;
  const RegClass c = reg_class(range.regid);
  const uint32_t last = static_cast<uint32_t>(range.regid) + range.count - 1;
  if (is_file(c)) {
    const uint32_t end = c == RegClass::Gpr ? kRegSharedFirst : 0xe0;
    if (last >= end) [[unlikely]] return RangeStatus::CrossesFile;
    return RangeStatus::Ok;
  }
  // a0.x and a1.x are single registers; p0.x-p0.w may be named as a run within the chip's predicates.
  if (c == RegClass::Predicate) {
    if (last - kRegP0 >= chip.predicate_count) [[unlikely]] return RangeStatus::CrossesFile;
    return RangeStatus::Ok;
  }
  if (range.count != 1) [[unlikely]] return RangeStatus::CrossesFile;
  return RangeStatus::Ok;
}

bool ranges_overlap(const ChipInfo& chip, const RegisterRange& a, const RegisterRange& b) {
  const RegClass ca = reg_class(a.regid), cb = reg_class(b.regid);
  if (ca != cb || a.count == 0 || b.count == 0) return false;
  if (!is_file(ca)) {
    const uint32_t a_last = a.regid + a.count - 1u, b_last = b.regid + b.count - 1u;
    return a.regid <= b_last && b.regid <= a_last;
  }
  const bool merged = chip.has(kFeatureMergedRegisters);
  if (a.half != b.half && !merged) return false;   // separate half and full files
  if (a.half == b.half) {
    const uint32_t a_last = a.regid + a.count - 1u, b_last = b.regid + b.count - 1u;
    return a.regid <= b_last && b.regid <= a_last;
  }
  const Span sa = full_span(a, merged), sb = full_span(b, merged);
  return sa.first <= sb.last && sb.first <= sa.last;
}

RangeStatus RegisterFootprint::use(const RegisterRange& range) {
  const RangeStatus status = check_range(*chip_, range);
  if (status != RangeStatus::Ok) [[unlikely]] return status;
  const RegClass c = reg_class(range.regid);
  if (c == RegClass::Shared) {
    const Span s = full_span(range, merged_);
    const uint32_t top = kRegSharedFirst + s.last;
    shared_used_ = true;
    max_shared_ = static_cast<uint8_t>(top > max_shared_ ? top : max_shared_);
    return RangeStatus::Ok;
  }
  if (c != RegClass::Gpr) return RangeStatus::Ok;   // a0.x, a1.x and p0 take no footprint
  const Span s = full_span(range, merged_);
  const int32_t vec4 = static_cast<int32_t>(s.last >> 2);
  if (range.half && !merged_) {
    max_half_vec4_ = vec4 > max_half_vec4_ ? vec4 : max_half_vec4_;
  } else {
    max_full_vec4_ = vec4 > max_full_vec4_ ? vec4 : max_full_vec4_;
  }
  return RangeStatus::Ok;
}

}  // namespace hardware::adreno_ir3
