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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50MethodTable.hpp"

namespace hardware::nv_nv50 {

namespace {

struct ClassTables {
  ArrayView<const Nv50MethodRow> rows;
  ArrayView<const Nv50MethodIndex> index;
};

template <size_t R, size_t I>
constexpr ClassTables tables(const Nv50MethodRow (&rows)[R], const Nv50MethodIndex (&index)[I]) {
  return {ArrayView<const Nv50MethodRow>(rows, R), ArrayView<const Nv50MethodIndex>(index, I)};
}

ClassTables class_tables(Nv50MethodClass cls) {
  switch (cls) {
    case Nv50MethodClass::Common: return tables(mthd_common::kRows, mthd_common::kIndex);
    case Nv50MethodClass::ThreeD: return tables(mthd_d3::kRows, mthd_d3::kIndex);
    case Nv50MethodClass::TwoD: return tables(mthd_d2::kRows, mthd_d2::kIndex);
    case Nv50MethodClass::M2mf: return tables(mthd_m2mf::kRows, mthd_m2mf::kIndex);
    case Nv50MethodClass::Compute: return tables(mthd_compute::kRows, mthd_compute::kIndex);
  }
  return {};
}

// The generated index is sorted by offset (the script checks that equal offsets belong to one method at different chips).
Optional<Nv50MethodInfo> find(const ClassTables& t, Nv50ChipTag chip, uint32_t method) {
  size_t lo = 0, hi = t.index.size();
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const bool below = t.index[mid].offset < method;
    lo = below ? mid + 1 : lo;
    hi = below ? hi : mid;
  }
  for (size_t i = lo; i < t.index.size() && t.index[i].offset == method; ++i) {
    const Nv50MethodIndex& entry = t.index[i];
    if (entry.row >= t.rows.size()) [[unlikely]] return {};
    const Nv50MethodRow& row = t.rows[entry.row];
    if (static_cast<uint8_t>(row.since) > static_cast<uint8_t>(chip)) continue;   // only on a later chip
    Nv50MethodInfo info;
    info.row = &row;
    info.element = row.stride != 0 ? (method - row.offset) / row.stride : 0;
    return info;
  }
  return {};
}

}  // namespace

Nv50ChipTag nv50_chip_tag(const Nv50Chip& chip) {
  if (chip.gt215_family) return Nv50ChipTag::Gt215;
  if (chip.gt200_layout) return Nv50ChipTag::Gt200;
  return chip.g84_or_later ? Nv50ChipTag::G84 : Nv50ChipTag::All;
}

Optional<Nv50MethodClass> nv50_method_class(const Nv50Chip& chip, uint16_t cls) {
  if (chip.row == nullptr || cls == 0) [[unlikely]] return {};
  if (cls == chip.row->class_3d) return Nv50MethodClass::ThreeD;
  if (cls == chip.class_2d) return Nv50MethodClass::TwoD;
  if (cls == chip.class_m2mf) return Nv50MethodClass::M2mf;
  if (cls == chip.compute_class || (chip.compute_class_gt214 != 0 && cls == chip.compute_class_gt214)) return Nv50MethodClass::Compute;
  return {};
}

ArrayView<const Nv50MethodRow> nv50_method_rows(Nv50MethodClass cls) { return class_tables(cls).rows; }

Optional<Nv50MethodInfo> nv50_method_lookup(Nv50MethodClass cls, Nv50ChipTag chip, uint32_t method) {
  if ((method & 3) != 0 || method > 0x1ffc) [[unlikely]] return {};
  const Optional<Nv50MethodInfo> own = find(class_tables(cls), chip, method);
  if (own.has_value() || cls == Nv50MethodClass::Common) return own;
  Optional<Nv50MethodInfo> common = find(class_tables(Nv50MethodClass::Common), chip, method);
  if (common.has_value()) {
    Nv50MethodInfo info = common.value();
    info.common = true;
    return info;
  }
  return {};
}

}  // namespace hardware::nv_nv50
