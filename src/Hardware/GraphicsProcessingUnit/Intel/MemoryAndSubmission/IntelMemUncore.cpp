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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

namespace {

ArrayView<const fwtable::Range> range_table(ForcewakeTable table) {
  using namespace fwtable;
  switch (table) {
    case ForcewakeTable::Gen6To8: return kGen6To8;
    case ForcewakeTable::Valleyview: return kValleyview;
    case ForcewakeTable::Cherryview: return kCherryview;
    case ForcewakeTable::Gen9: return kGen9;
    case ForcewakeTable::Gen11: return kGen11;
    case ForcewakeTable::Gen12: return kGen12;
    case ForcewakeTable::Dg2: return kDg2;
    case ForcewakeTable::MtlPrimary: return kMtlPrimary;
    case ForcewakeTable::MtlMedia: return kMtlMedia;
    case ForcewakeTable::None: break;
  }
  return {};
}

ArrayView<const fwtable::Shadow> shadow_table_view(ShadowTable table) {
  using namespace fwtable;
  switch (table) {
    case ShadowTable::Gen8Gen9: return kShadowGen8Gen9;
    case ShadowTable::Gen11: return kShadowGen11;
    case ShadowTable::Gen12: return kShadowGen12;
    case ShadowTable::Dg2: return kShadowDg2;
    case ShadowTable::MtlPrimary: return kShadowMtlPrimary;
    case ShadowTable::MtlMedia: return kShadowMtlMedia;
    case ShadowTable::None: break;
  }
  return {};
}

// Binary search over sorted, disjoint, inclusive ranges (the generator checks the order). Returns the index or `size` when none covers it.
template <class Row>
uint64_t find_range(ArrayView<const Row> rows, uint32_t offset) {
  uint64_t low = 0, high = rows.size();
  while (low < high) {
    const uint64_t mid = low + (high - low) / 2;
    const Row& row = rows[mid];
    if (offset < row.first) high = mid;
    else if (offset > row.last) low = mid + 1;
    else return mid;
  }
  return rows.size();
}

}  // namespace

IntelMemUncore::IntelMemUncore(driver::IRegisterSpace& bar0, driver::ITimeSource& time, IntelMemForcewake& forcewake, const IntelMemDevice& device,
                               bool media_gt)
    : bar0_(bar0), time_(time), forcewake_(forcewake), device_(device), media_gt_(media_gt), table_(forcewake_table(device, media_gt)),
      shadow_(shadow_table(device, media_gt)) {
  const ForcewakeScheme scheme = forcewake_scheme(device);
  // 6.4: gen 6 and 7 (Haswell included) and Valleyview; not Cherryview (gen 8).
  gt_fifo_ = device.graphics_version >= 600 && device.graphics_version < 800;
  ironlake_ = scheme == ForcewakeScheme::IronlakeDummy;
}

uint32_t IntelMemUncore::bar_offset(uint32_t offset) const {
  return media_gt_ && offset < kLookupLow ? offset + kMediaGtOffset : offset;
}

DomainMask IntelMemUncore::lookup(uint32_t at) const {
  if (forcewake_.domains() == 0) return 0;
  if (at >= kLookupLow && at < kLookupHigh) return 0;   // display and always-on logic
  if (table_ == ForcewakeTable::None) return fwtable::kAll;   // wells but no table: wake them all (correct, only slower)
  const ArrayView<const fwtable::Range> rows = range_table(table_);
  const uint64_t index = find_range(rows, at);
  return index < rows.size() ? rows[index].domains : DomainMask{0};
}

bool IntelMemUncore::shadowed(uint32_t at) const {
  const ArrayView<const fwtable::Shadow> rows = shadow_table_view(shadow_);
  return find_range(rows, at) < rows.size();
}

DomainMask IntelMemUncore::read_domains(uint32_t offset) const { return lookup(bar_offset(offset)); }

DomainMask IntelMemUncore::write_domains(uint32_t offset) const {
  const uint32_t at = bar_offset(offset);
  return shadowed(at) ? DomainMask{0} : lookup(at);
}

bool IntelMemUncore::start() {
  if (gt_fifo_) {
    const uint32_t debug = bar0_.read32(kGtFifoDebug);
    if (debug == 0xFFFFFFFFu) [[unlikely]] return false;
    if (debug != 0) bar0_.write32(kGtFifoDebug, debug);   // write one to clear what is latched
  }
  if (device_.platform == Platform::Cherryview) {
    const uint32_t control = bar0_.read32(kGtFifoControl);
    if (control == 0xFFFFFFFFu) [[unlikely]] return false;
    bar0_.write32(kGtFifoControl, control | kChvFifoStallOnPolicy | kChvFifoStallDuringRc6);
  }
  return true;
}

bool IntelMemUncore::wait_fifo() {
  uint32_t last = 0;
  const bool ok = driver::IRegisterSpace::poll(time_, kGtFifoTimeoutUs, 10, [&] {
    last = bar0_.read32(kGtFifoControl);
    return (last & kGtFifoFreeMask) > kGtFifoReserved;
  });
  if (!ok) [[unlikely]] __atomic_fetch_add(&fifo_timeouts_, 1u, __ATOMIC_RELAXED);
  return ok;
}

uint32_t IntelMemUncore::raw_read32(uint32_t offset) {
  if (ironlake_) bar0_.write32(kIronlakeWake, 0);   // 6.3: masked register, the write changes nothing but wakes the chip
  return bar0_.read32(bar_offset(offset));
}

void IntelMemUncore::raw_write32(uint32_t offset, uint32_t value) {
  if (ironlake_) bar0_.write32(kIronlakeWake, 0);
  bar0_.write32(bar_offset(offset), value);
}

bool IntelMemUncore::read32(uint32_t offset, uint32_t* value) {
  const DomainMask domains = read_domains(offset);
  if (domains != 0 && forcewake_.get(domains) != ForcewakeStatus::Ok) [[unlikely]] return false;
  *value = raw_read32(offset);
  if (domains != 0) forcewake_.put(domains);
  return true;
}

bool IntelMemUncore::write32(uint32_t offset, uint32_t value) {
  const DomainMask domains = write_domains(offset);
  if (domains != 0 && forcewake_.get(domains) != ForcewakeStatus::Ok) [[unlikely]] return false;
  // The FIFO is in front of every write to a register in a well, shadowed or not (gen 6 and 7 have no shadow table anyway).
  bool confirmed = true;
  if (gt_fifo_ && lookup(bar_offset(offset)) != 0) confirmed = wait_fifo();
  raw_write32(offset, value);
  if (domains != 0) forcewake_.put(domains);
  return confirmed;
}

bool IntelMemUncore::read64_2x32(uint32_t offset, uint64_t* value) {
  const DomainMask domains = read_domains(offset) | read_domains(offset + 4);
  if (domains != 0 && forcewake_.get(domains) != ForcewakeStatus::Ok) [[unlikely]] return false;
  uint32_t high = raw_read32(offset + 4);
  uint32_t low = 0;
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    low = raw_read32(offset);
    const uint32_t again = raw_read32(offset + 4);
    if (again == high) break;
    high = again;   // the low half wrapped between the reads: once more with the new high half
  }
  if (domains != 0) forcewake_.put(domains);
  *value = (uint64_t{high} << 32) | low;
  return true;
}

}  // namespace hardware::intel_mem
