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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

// EVO1 SOR / PIOR (507d to 887d): OWNER names one head; 837d, 857d and 887d add PIXEL_DEPTH (12.14.3: 507d and 827d leave it zero).
using Evo1Sor = evo::c837d::SorSetControl;
using Evo1Pior = evo::c837d::PiorSetControl;
using Evo1Dac = evo::c507d::DacSetControl;
using Evo2Sor = evo::c907d::SorSetControl;
using Evo2Pior = evo::c907d::PiorSetControl;
using Evo2Dac = evo::c907d::DacSetControl;
using NvdSor = nvd::cc37d::SorSetControl;
using NvdPior = nvd::cc37d::PiorSetControl;

// The layouts of 507d and 837d agree in every field 507d has, and those of 907d to 987d and of c37d to cc7d agree among themselves; the
// encoder takes the field positions from one class of each family. These checks keep that true if the companion tables change.
static_assert(evo::c507d::SorSetControl::offset(1) == Evo1Sor::offset(1) && evo::c887d::SorSetControl::offset(3) == Evo1Sor::offset(3));
static_assert(evo::c507d::SorSetControl::kProtocol.mask() == Evo1Sor::kProtocol.mask());
static_assert(evo::c887d::SorSetControl::kPixelDepth.mask() == Evo1Sor::kPixelDepth.mask());
static_assert(evo::c507d::PiorSetControl::offset(2) == Evo1Pior::offset(2) && evo::c887d::DacSetControl::offset(2) == Evo1Dac::offset(2));
static_assert(evo::c987d::SorSetControl::offset(7) == Evo2Sor::offset(7) && evo::c987d::PiorSetControl::offset(3) == Evo2Pior::offset(3));
static_assert(evo::c987d::DacSetControl::kProtocol.mask() == Evo2Dac::kProtocol.mask());
static_assert(nvd::cca7d::SorSetControl::offset(7) == NvdSor::offset(7) && nvd::cca7d::SorSetControl::kOwnerMask.mask() == NvdSor::kOwnerMask.mask());
static_assert(nvd::cca7d::SorSetControl::kDeSyncPolarity.mask() == NvdSor::kDeSyncPolarity.mask());

constexpr bool fits(driver::RegisterField f, uint32_t v) { return f.place(v) >> f.shift == v; }
constexpr bool evo1_has_depth(uint16_t core) { return core == 0x837d || core == 0x857d || core == 0x887d; }

struct Slot {
  uint32_t offset = 0;
  uint32_t limit = 0;   // OR methods of the class
};

Slot slot(const NvEvoChip& chip, NvEvoOrType type, uint32_t index) {
  Slot s;
  switch (chip.family) {
    case NvEvoFamily::Evo1:
      if (type == NvEvoOrType::Dac) s = {Evo1Dac::offset(index), evo1::kMaxDacs};
      else if (type == NvEvoOrType::Sor) s = {Evo1Sor::offset(index), nv_evo_evo1_sors(chip)};
      else s = {Evo1Pior::offset(index), chip.max_piors};
      break;
    case NvEvoFamily::Evo2:
      if (type == NvEvoOrType::Dac) s = {Evo2Dac::offset(index), evo2::kMaxDacs};
      else if (type == NvEvoOrType::Sor) s = {Evo2Sor::offset(index), evo2::kMaxSors};
      else s = {Evo2Pior::offset(index), chip.max_piors};
      break;
    case NvEvoFamily::NvDisplay:
      if (type == NvEvoOrType::Sor) s = {NvdSor::offset(index), nvd::kMaxSors};
      // Only c37d has PIOR methods (12.14.1); TU10x and later have none.
      else if (type == NvEvoOrType::Pior && chip.classes.core == 0xc37d) s = {NvdPior::offset(index), chip.max_piors};
      break;
    default: break;
  }
  return s;
}

uint32_t head_limit(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return evo1::kMaxHeads;
    case NvEvoFamily::Evo2: return evo2::kMaxHeads;
    case NvEvoFamily::NvDisplay: return nvd::kMaxHeads;
    default: return 0;
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Method lists

NvEvoStatus NvEvoMethodList::add(uint32_t offset, uint32_t data) {
  if ((offset & 3u) != 0 || offset > 0xfffcu) [[unlikely]] return NvEvoStatus::BadArgument;
  if (count_ == kCapacity) [[unlikely]] return NvEvoStatus::NoSpace;
  offsets_[count_] = offset;
  data_[count_] = data;
  ++count_;
  return NvEvoStatus::Ok;
}

bool NvEvoMethodList::find(uint32_t offset, uint32_t& data) const {
  bool found = false;
  for (uint32_t i = 0; i < count_; ++i) {
    if (offsets_[i] == offset) {
      data = data_[i];
      found = true;
    }
  }
  return found;
}

NvEvoStatus NvEvoMethodList::submit(NvEvoPushBuffer& push) const {
  const ArrayView<const uint32_t> all = data();
  uint32_t start = 0;
  while (start < count_) {
    uint32_t n = 1;
    while (start + n < count_ && n < kNvEvoMaxCount && offsets_[start + n] == offsets_[start + n - 1] + 4u) ++n;
    if (const NvEvoStatus s = push.method(offsets_[start], all.subview(start, n)); s != NvEvoStatus::Ok) [[unlikely]] return s;
    start += n;
  }
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// OR SET_CONTROL (12.4.1, 12.14.3)

uint32_t nv_evo_or_control_offset(const NvEvoChip& chip, NvEvoOrType type, uint32_t index) {
  const Slot s = slot(chip, type, index);
  return index < s.limit ? s.offset : 0u;
}

NvEvoStatus nv_evo_or_control(const NvEvoChip& chip, const NvEvoOrControl& c, NvEvoMethodList& out) {
  const Slot s = slot(chip, c.type, c.index);
  if (s.limit == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  if (c.index >= s.limit) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t heads = head_limit(chip);
  if ((c.head_mask >> heads) != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  // A PIOR only exists on heads 0 and 1 (12.4.2).
  if (c.type == NvEvoOrType::Pior && (c.head_mask & ~3u) != 0) [[unlikely]] return NvEvoStatus::BadArgument;

  uint32_t v = 0;
  if (chip.family == NvEvoFamily::Evo1) {
    // OWNER: 0 none, 1 head 0, 2 head 1 (head_mask 0, 1, 2 are those codes); both heads cannot own one OR.
    if (c.head_mask == 3u) [[unlikely]] return NvEvoStatus::BadArgument;
    if (c.type == NvEvoOrType::Dac) {
      if (!fits(Evo1Dac::kProtocol, c.protocol)) [[unlikely]] return NvEvoStatus::BadArgument;
      v = Evo1Dac::kOwner.place(c.head_mask) | Evo1Dac::kProtocol.place(c.protocol);
    } else {
      static_assert(Evo1Sor::kOwner.mask() == Evo1Pior::kOwner.mask() && Evo1Sor::kPixelDepth.mask() == Evo1Pior::kPixelDepth.mask());
      if (!fits(Evo1Sor::kProtocol, c.protocol) || c.pixel_depth > 9) [[unlikely]] return NvEvoStatus::BadArgument;
      v = Evo1Sor::kOwner.place(c.head_mask) | Evo1Sor::kProtocol.place(c.protocol) | Evo1Sor::kHsyncPolarity.place(c.hsync_negative) |
          Evo1Sor::kVsyncPolarity.place(c.vsync_negative) | Evo1Sor::kDeSyncPolarity.place(c.de_sync_negative);
      if (evo1_has_depth(chip.classes.core)) v |= Evo1Sor::kPixelDepth.place(c.pixel_depth);
    }
  } else if (chip.family == NvEvoFamily::Evo2) {
    if (c.type == NvEvoOrType::Dac) {
      if (!fits(Evo2Dac::kProtocol, c.protocol)) [[unlikely]] return NvEvoStatus::BadArgument;
      v = Evo2Dac::kOwnerMask.place(c.head_mask) | Evo2Dac::kProtocol.place(c.protocol);
    } else {
      static_assert(Evo2Sor::kDeSyncPolarity.mask() == Evo2Pior::kDeSyncPolarity.mask());
      if (!fits(Evo2Sor::kProtocol, c.protocol)) [[unlikely]] return NvEvoStatus::BadArgument;
      v = Evo2Sor::kOwnerMask.place(c.head_mask) | Evo2Sor::kProtocol.place(c.protocol) | Evo2Sor::kDeSyncPolarity.place(c.de_sync_negative);
    }
  } else {
    static_assert(NvdSor::kDeSyncPolarity.mask() == NvdPior::kDeSyncPolarity.mask());
    if (!fits(NvdSor::kProtocol, c.protocol)) [[unlikely]] return NvEvoStatus::BadArgument;
    v = NvdSor::kOwnerMask.place(c.head_mask) | NvdSor::kProtocol.place(c.protocol) | NvdSor::kDeSyncPolarity.place(c.de_sync_negative);
  }
  return out.add(s.offset, v);
}

}  // namespace hardware::nv_evo
