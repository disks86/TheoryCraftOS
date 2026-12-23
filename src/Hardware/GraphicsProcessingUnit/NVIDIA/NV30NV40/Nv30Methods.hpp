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

// Lookups over the generated method tables (Nv30Methods.generated.hpp, from NV30NV40.Methods3D.md and NV30NV40.Methods2D.md):
// which method of a 3D class a byte offset is, with its array index, which raw (unnamed) methods Mesa sends to it, and whether an
// offset is a method that PFIFO executes itself. A command-stream checker uses these to tell a known method from garbage, and the
// tests use them to check the generated numbers against the documents.
//
// Rules of the companions:
//   - Methods3D "Since": NV30 = every Rankine and Curie class, NV35 = 0x0497 and Curie, NV40 = Curie only.
//   - A name listed twice at one offset is a method whose layout changed on Curie: the row of the newest generation the class has
//     wins.
//   - An array whose count the document does not give (the RC, STENCIL, LIGHT, TEX_CLIP_PLANE, VTX_ATTR_xF and VP_UPLOAD_CONST rows)
//     carries the count generate_methods.py infers: it ends at the next unrelated method of the table (row.inferred). This is a unit
//     decision; the status file lists it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.generated.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_nv30 {

// Section 10: a method number is bits 12:2 of the header, so an object's method space is 0x0000-0x1ffc.
inline constexpr uint32_t kNv30MethodSpaceBytes = 0x2000;

struct Nv30MethodHit {
  const Nv30MethodRow* row = nullptr;   // the named method, or nullptr for a raw method
  uint32_t i = 0, j = 0;                // array indices (0 for a single method)
  bool raw = false;                     // one of the unnamed methods Mesa sends (Methods3D.md, first table)
};

// The newest method generation a 3D class has: 0x0397 and 0x0697 NV30, 0x0497 NV35, 0x4097 and 0x4497 NV40. False for any other class.
[[nodiscard]] bool nv30_3d_class_generation(uint16_t object_class, Nv30MethodGeneration* top);
// Whether a row of generation `since` belongs to a class whose newest generation is `top`.
constexpr bool nv30_method_generation_applies(Nv30MethodGeneration since, Nv30MethodGeneration top) {
  return static_cast<uint8_t>(since) <= static_cast<uint8_t>(top);
}

// Finds `offset` among `rows` for generation `top` (the rules above). False when the offset is not 4-byte aligned, outside the method
// space or not in the table.
[[nodiscard]] bool nv30_method_find(ArrayView<const Nv30MethodRow> rows, Nv30MethodGeneration top, uint32_t offset, Nv30MethodHit* out);
// A 3D-class method: a named row of Methods3D, else one of Mesa's raw methods for the class's family. False for another class.
[[nodiscard]] bool nv30_3d_method_find(uint16_t object_class, uint32_t offset, Nv30MethodHit* out);
// The first row named `name` (exact, without the "3D_" prefix for 3D rows); nullptr when there is none.
const Nv30MethodRow* nv30_method_by_name(ArrayView<const Nv30MethodRow> rows, StringView name);

// Methods 0x0000-0x00fc of every subchannel (Methods2D.md, first table): true and *pfifo when `offset` is one of them.
[[nodiscard]] bool nv30_common_method(uint32_t offset, bool* pfifo);
// Methods 0x0180-0x01fc of an engine object take object handles, which PFIFO replaces with instance addresses (Methods2D.md).
constexpr bool nv30_method_takes_handle(uint32_t offset) { return offset >= 0x0180 && offset <= 0x01fc && (offset & 3u) == 0; }

inline ArrayView<const Nv30MethodRow> nv30_methods_3d() { return ArrayView<const Nv30MethodRow>(kMethods3d, kMethods3dRows); }
inline ArrayView<const Nv30MethodRow> nv30_methods_2d() { return ArrayView<const Nv30MethodRow>(kMethods2d, kMethods2dRows); }

}  // namespace hardware::nv_nv30
