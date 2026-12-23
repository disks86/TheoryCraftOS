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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

// Section 1. Bridge IDs: "Host bridge device IDs seen in the GTT code" (E7221 0x2588, 945GME 0x27ac, G33 0x29c0, Q35 0x29b0, Q33 0x29d0,
// Pineview 0xa000, Pineview-M 0xa010); the other chips have none listed.
constexpr ChipId kChips[] = {
    {0x3577, "i830M", ChipClass::I830, true, 0},
    {0x2562, "845G", ChipClass::I845, false, 0},
    {0x3582, "852GM/855GM", ChipClass::I85x, true, 0},
    {0x358e, "854", ChipClass::I85x, true, 0},
    {0x2572, "865G", ChipClass::I865, false, 0},
    {0x2582, "915G", ChipClass::I915, false, 0},
    {0x258a, "E7221", ChipClass::I915, false, 0x2588},
    {0x2592, "915GM", ChipClass::I915, true, 0},
    {0x2772, "945G", ChipClass::I945, false, 0},
    {0x27a2, "945GM", ChipClass::I945, true, 0},
    {0x27ae, "945GME", ChipClass::I945, true, 0x27ac},
    {0x29c2, "G33", ChipClass::G33, false, 0x29c0},
    {0x29b2, "Q35", ChipClass::G33, false, 0x29b0},
    {0x29d2, "Q33", ChipClass::G33, false, 0x29d0},
    {0xa001, "Pineview G", ChipClass::Pineview, false, 0xa000},
    {0xa011, "Pineview M", ChipClass::Pineview, true, 0xa010},
};
static_assert(sizeof(kChips) / sizeof(kChips[0]) == 16, "section 1 lists 16 devices");

}  // namespace

ArrayView<const ChipId> chip_ids() { return ArrayView<const ChipId>(kChips); }

const ChipId* find_chip(uint16_t device_id) {
  for (const ChipId& c : kChips) {
    if (c.device_id == device_id) return &c;
  }
  return nullptr;
}

bool identify(uint16_t device_id, Chip* out) {
  const ChipId* id = find_chip(device_id);
  if (!id) return false;
  out->id = *id;
  const ChipClass c = id->chip_class;
  out->gen = (c == ChipClass::I830 || c == ChipClass::I845 || c == ChipClass::I85x || c == ChipClass::I865) ? 2 : 3;
  return true;
}

bool bridge_matches(const Chip& chip, uint16_t bridge_device_id) { return chip.id.bridge_id == 0 || chip.id.bridge_id == bridge_device_id; }

intel_mem::IntelMemDevice Chip::mem_device() const {
  using intel_mem::Platform;
  Platform p = Platform::Count;
  switch (id.chip_class) {
    case ChipClass::I830: p = Platform::I830; break;
    case ChipClass::I845: p = Platform::I845G; break;
    case ChipClass::I85x: p = Platform::I85x; break;
    case ChipClass::I865: p = Platform::I865G; break;
    case ChipClass::I915: p = id.mobile ? Platform::I915GM : Platform::I915G; break;
    case ChipClass::I945: p = id.mobile ? Platform::I945GM : Platform::I945G; break;
    case ChipClass::G33: p = Platform::G33; break;
    case ChipClass::Pineview: p = Platform::Pineview; break;
  }
  intel_mem::IntelMemDevice device = intel_mem::make_device(p);
  device.mobile = id.mobile;
  return device;
}

bool Chip::fbc_spurious_page_table_errors() const {
  if (is(ChipClass::I85x) || is(ChipClass::I865)) return true;
  return (is(ChipClass::I915) || is(ChipClass::I945)) && id.mobile;
}

bool Chip::ggtt_not_coherent() const { return gen2() || (i915_class() && !id.mobile); }

BarLayout Chip::bars() const {
  if (gen2()) return BarLayout{1, 0, -1, reg::kGen2GttOffset, reg::kGen2GttOffset};
  return BarLayout{0, 2, 3, 0, 512 * 1024};
}

uint32_t Chip::unused_rings(uint32_t (&bases)[kMaxUnusedRings]) const {
  uint32_t n = 0;
  if (gen3() || is(ChipClass::I830)) bases[n++] = reg::kRingPrb1;
  if (gen3()) bases[n++] = reg::kRingPrb2;
  if (gen2()) {
    bases[n++] = reg::kRingSrb0;
    bases[n++] = reg::kRingSrb1;
  }
  if (is(ChipClass::I830)) {
    bases[n++] = reg::kRingSrb2;
    bases[n++] = reg::kRingSrb3;
  }
  return n;
}

const char* chip_class_name(ChipClass c) {
  switch (c) {
    case ChipClass::I830: return "i830";
    case ChipClass::I845: return "i845";
    case ChipClass::I85x: return "i85x";
    case ChipClass::I865: return "i865";
    case ChipClass::I915: return "i915";
    case ChipClass::I945: return "i945";
    case ChipClass::G33: return "g33";
    case ChipClass::Pineview: return "pnv";
  }
  return "?";
}

}  // namespace hardware::intel_gen3
