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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Parity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kMisccpctlDopClockGate = 1u << 0;
constexpr uint32_t kErrstValid = 1u << 13, kErrstEnable = 1u << 7;
constexpr uint32_t kInjectEnable = 1u << 0, kInjectHang = 1u << 28, kAtomicsDisable = 1u << 27;
constexpr uint32_t kInjectFields = (1u << 0) | (1u << 1) | (3u << 2) | (7u << 4) | (0x7ffu << 7) | (1u << 28);

static_assert(reg::gen7_l3cderrst1(1) == 0xb208 && reg::gen7_l3log(1, 31) == 0xb2ec && reg::kGen7Misccpctl == 0x9424);

uint32_t slice_bit(uint32_t slice) { return slice == 0 ? kGtParitySlice0 : kGtParitySlice1; }

uint32_t first_row(uint32_t dword) { return (dword >> kRemapFirstShift) & kRemapRowMask; }
uint32_t second_row(uint32_t dword) { return (dword >> kRemapSecondShift) & kRemapRowMask; }

bool dword_ok(uint32_t d) {
  if ((d & kRemapReserved) != 0) return false;
  const bool first = (d & kRemapFirstValid) != 0, second = (d & kRemapSecondValid) != 0;
  return !(first && second && first_row(d) == second_row(d));
}

bool has_entry(const uint32_t (&log)[kL3LogDwords]) {
  for (uint32_t d : log)
    if (d != 0) return true;
  return false;
}

}  // namespace

uint32_t l3_parity_slices(const Gen7Variant& variant) { return facts(variant).l3_parity_slices; }

uint32_t l3_parity_gt_bits(const Gen7Variant& variant) {
  const uint32_t slices = l3_parity_slices(variant);
  return (slices >= 1 ? kGtParitySlice0 : 0u) | (slices >= 2 ? kGtParitySlice1 : 0u);
}

L3ParityError decode_l3cderrst1(uint32_t slice, uint32_t value) {
  L3ParityError e;
  e.slice = static_cast<uint8_t>(slice);
  e.raw = value;
  e.valid = (value & kErrstValid) != 0;
  e.row = static_cast<uint16_t>((value >> 14) & 0x7ff);
  e.bank = static_cast<uint8_t>((value >> 11) & 3);
  e.subbank = static_cast<uint8_t>((value >> 8) & 7);
  return e;
}

MemStatus handle_l3_parity(driver::IRegisterSpace& gt, const Gen7Variant& variant, uint32_t gt_iir, L3ParityReport* report) {
  const uint32_t bits = l3_parity_gt_bits(variant);
  if (bits == 0) [[unlikely]] return MemStatus::Unsupported;
  L3ParityReport r;
  const uint32_t fired = gt_iir & bits;
  if (fired == 0) {
    *report = r;
    return MemStatus::Ok;
  }
  // 1. Mask the parity bits.
  const uint32_t imr = gt.read32(kGtImr);
  if (imr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  gt.write32(kGtImr, imr | bits);
  // 2. DOP clock gating off.
  const uint32_t misc = gt.read32(reg::kGen7Misccpctl);
  if (misc == kAllOnes) [[unlikely]] return MemStatus::Dead;
  gt.write32(reg::kGen7Misccpctl, misc & ~kMisccpctlDopClockGate);
  (void)gt.read32(reg::kGen7Misccpctl);
  // 3. Each slice that fired: decode, clear (valid is write-one-to-clear) with the enable bit, read back.
  for (uint32_t slice = 0; slice < l3_parity_slices(variant); ++slice) {
    if ((fired & slice_bit(slice)) == 0) continue;
    const uint32_t value = gt.read32(reg::gen7_l3cderrst1(slice));
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    gt.write32(reg::gen7_l3cderrst1(slice), kErrstValid | kErrstEnable);
    (void)gt.read32(reg::gen7_l3cderrst1(slice));
    r.errors[r.count++] = decode_l3cderrst1(slice, value);
  }
  // 4. Clock gating back; 5. unmask the parity bits.
  gt.write32(reg::kGen7Misccpctl, misc);
  const uint32_t imr_now = gt.read32(kGtImr);
  if (imr_now == kAllOnes) [[unlikely]] return MemStatus::Dead;
  gt.write32(kGtImr, imr_now & ~bits);
  *report = r;
  return MemStatus::Ok;
}

MemStatus l3_remap_add_row(ArrayView<uint32_t> log, uint32_t bank, uint32_t subbank, uint32_t row) {
  if (log.size() != kL3LogDwords || bank > kL3MaxBank || subbank > kL3MaxSubbank || row > kL3MaxRow) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t& d = log[bank * 8 + subbank];
  if (!dword_ok(d)) [[unlikely]] return MemStatus::BadArgument;
  const bool first = (d & kRemapFirstValid) != 0, second = (d & kRemapSecondValid) != 0;
  if ((first && first_row(d) == row) || (second && second_row(d) == row)) return MemStatus::Ok;
  if (!first) {
    d = (d & ~(kRemapRowMask << kRemapFirstShift)) | kRemapFirstValid | (row << kRemapFirstShift);
    return MemStatus::Ok;
  }
  if (!second) {
    d = (d & ~(kRemapRowMask << kRemapSecondShift)) | kRemapSecondValid | (row << kRemapSecondShift);
    return MemStatus::Ok;
  }
  return MemStatus::NoSpace;
}

MemStatus l3_remap_check(ArrayView<const uint32_t> log) {
  if (log.size() != kL3LogDwords) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t d : log)
    if (!dword_ok(d)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus l3_remap_parse(ConstByteView bytes, uint32_t (&log)[kL3LogDwords]) {
  if (bytes.size() != kL3RemapTableBytes) [[unlikely]] return MemStatus::BadArgument;
  ByteReader reader(bytes);
  uint32_t parsed[kL3LogDwords];
  for (uint32_t& d : parsed) d = reader.le32();
  if (!reader.ok()) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus s = l3_remap_check(ArrayView<const uint32_t>(parsed));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < kL3LogDwords; ++i) log[i] = parsed[i];
  return MemStatus::Ok;
}

MemStatus write_l3_remap(driver::IRegisterSpace& gt, const Gen7Variant& variant, const L3RemapSlice& remap) {
  if (l3_parity_slices(variant) == 0) [[unlikely]] return MemStatus::Unsupported;
  if (remap.slice >= l3_parity_slices(variant)) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < kL3LogDwords; ++i) gt.write32(reg::gen7_l3log(remap.slice, i), remap.log[i]);
  return MemStatus::Ok;
}

MemStatus inject_l3_parity(driver::IRegisterSpace& gt, const Gen7Variant& variant, uint32_t slice, uint32_t bank, uint32_t subbank,
                           uint32_t row, bool hang) {
  if (!variant.hsw()) [[unlikely]] return MemStatus::Unsupported;
  if (slice >= l3_parity_slices(variant) || bank >= kL3MaxBank || subbank > kL3MaxSubbank || row > kL3MaxRow) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t old = gt.read32(reg::kHswScratch1);
  if (old == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint32_t value = (old & ~kInjectFields) | kInjectEnable | (slice << 1) | (bank << 2) | (subbank << 4) | (row << 7) |
                         (hang ? kInjectHang : 0u);
  gt.write32(reg::kHswScratch1, value);
  return MemStatus::Ok;
}

static_assert((kInjectFields & kAtomicsDisable) == 0);

MemStatus IntelGen7L3Remap::set_table(uint32_t slice, ArrayView<const uint32_t> log) {
  if (slices_ == 0) [[unlikely]] return MemStatus::Unsupported;
  if (slice >= slices_) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus s = l3_remap_check(log);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < kL3LogDwords; ++i) log_[slice][i] = log[i];
  changed_[slice] = ++generation_;
  return MemStatus::Ok;
}

MemStatus IntelGen7L3Remap::add_error(const L3ParityError& error) {
  if (slices_ == 0) [[unlikely]] return MemStatus::Unsupported;
  if (!error.valid || error.slice >= slices_) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  uint32_t copy[kL3LogDwords];
  for (uint32_t i = 0; i < kL3LogDwords; ++i) copy[i] = log_[error.slice][i];
  const MemStatus s = l3_remap_add_row(ArrayView<uint32_t>(copy), error.bank, error.subbank, error.row);
  if (s != MemStatus::Ok) return s;
  bool changed = false;
  for (uint32_t i = 0; i < kL3LogDwords; ++i) {
    changed |= copy[i] != log_[error.slice][i];
    log_[error.slice][i] = copy[i];
  }
  if (changed) changed_[error.slice] = ++generation_;
  return MemStatus::Ok;
}

uint32_t IntelGen7L3Remap::pending(uint64_t loaded, L3RemapSlice (&out)[kL3MaxSlices], uint64_t* now) const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (uint32_t slice = 0; slice < slices_; ++slice) {
    if (changed_[slice] <= loaded) continue;
    out[n].slice = slice;
    for (uint32_t i = 0; i < kL3LogDwords; ++i) out[n].log[i] = log_[slice][i];
    ++n;
  }
  *now = generation_;
  return n;
}

MemStatus IntelGen7L3Remap::restore(driver::IRegisterSpace& gt, const Gen7Variant& variant) const {
  if (slices_ == 0) [[unlikely]] return MemStatus::Unsupported;
  L3RemapSlice copies[kL3MaxSlices];
  bool any[kL3MaxSlices] = {};
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint32_t slice = 0; slice < slices_; ++slice) {
      copies[slice].slice = slice;
      for (uint32_t i = 0; i < kL3LogDwords; ++i) copies[slice].log[i] = log_[slice][i];
      any[slice] = has_entry(log_[slice]);
    }
  }
  for (uint32_t slice = 0; slice < slices_; ++slice) {
    if (!any[slice]) continue;
    const MemStatus s = write_l3_remap(gt, variant, copies[slice]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

bool IntelGen7L3Remap::table(uint32_t slice, uint32_t (&log)[kL3LogDwords]) const {
  if (slice >= slices_) return false;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < kL3LogDwords; ++i) log[i] = log_[slice][i];
  return true;
}

uint64_t IntelGen7L3Remap::generation() const {
  kernel::ScopedMutex guard(mutex_);
  return generation_;
}

}  // namespace hardware::intel_gen7
