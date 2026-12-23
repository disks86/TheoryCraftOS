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

// The method tables of the PGRAPH classes (docs/Hardware/Nvidia/NV50Tesla.Methods.md, generated into Nv50Methods.hpp): which class an
// object number is, which chip tag a chip has, and whether a method exists on a class and chip (and which array element it is). Used to
// check what a channel is about to send before it reaches PGRAPH, where an unknown method raises ILLEGAL_MTHD (14.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Methods.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

enum class Nv50MethodClass : uint8_t { Common, ThreeD, TwoD, M2mf, Compute };

// The companion's chip tag of a chip: G80 All, G84-G98 G84, GT200 and MCP77/79 Gt200, the GT215 family and MCP89 Gt215.
Nv50ChipTag nv50_chip_tag(const Nv50Chip& chip);
// The method table of a PGRAPH class number on this chip (the 3D class of 1.1, 502d, 5039, 50c0 / 85c0); empty for any other class.
[[nodiscard]] Optional<Nv50MethodClass> nv50_method_class(const Nv50Chip& chip, uint16_t cls);
// The class's rows, in document order.
ArrayView<const Nv50MethodRow> nv50_method_rows(Nv50MethodClass cls);

struct Nv50MethodInfo {
  const Nv50MethodRow* row = nullptr;
  uint32_t element = 0;    // the array index (0 for a single method)
  bool common = false;     // a method of every object (0x0000-0x0124), handled by PFIFO or PGRAPH
};
// The method at byte offset `method` of class `cls` on a chip of tag `chip`: the class's own methods first, then the common ones.
// Empty for an offset that is not a method there (misaligned, beyond 0x1ffc, absent, or only on a later chip).
[[nodiscard]] Optional<Nv50MethodInfo> nv50_method_lookup(Nv50MethodClass cls, Nv50ChipTag chip, uint32_t method);

}  // namespace hardware::nv_nv50
