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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.hpp"

namespace hardware::nv_nv30 {

namespace {

// Whether `row` covers `offset`; the indices on success.
bool row_covers(const Nv30MethodRow& row, uint32_t offset, uint32_t* i, uint32_t* j) {
  if (offset < row.base) return false;
  const uint32_t delta = offset - row.base;
  if (row.stride == 0) {
    *i = 0;
    *j = 0;
    return delta == 0;
  }
  const uint32_t index = delta / row.stride;
  const uint32_t rest = delta % row.stride;
  if (index >= row.count) return false;
  if (row.stride_j == 0) {
    if (rest != 0) return false;
    *i = index;
    *j = 0;
    return true;
  }
  // A two-dimensional array: j runs over the words of one i element.
  if (rest % row.stride_j != 0) return false;
  *i = index;
  *j = rest / row.stride_j;
  return true;
}

}  // namespace

bool nv30_3d_class_generation(uint16_t object_class, Nv30MethodGeneration* top) {
  switch (object_class) {
    case 0x0397:
    case 0x0697: *top = Nv30MethodGeneration::Nv30; return true;
    case 0x0497: *top = Nv30MethodGeneration::Nv35; return true;
    case 0x4097:
    case 0x4497: *top = Nv30MethodGeneration::Nv40; return true;
    default: return false;
  }
}

bool nv30_method_find(ArrayView<const Nv30MethodRow> rows, Nv30MethodGeneration top, uint32_t offset, Nv30MethodHit* out) {
  if ((offset & 3u) != 0 || offset >= kNv30MethodSpaceBytes) [[unlikely]] {
    return false;
  }
  // The newest applicable generation wins (a layout that changed on Curie); among rows of one generation, the first in table order.
  const Nv30MethodRow* best = nullptr;
  uint32_t best_i = 0, best_j = 0;
  for (const Nv30MethodRow& row : rows) {
    if (!nv30_method_generation_applies(row.since, top)) continue;
    uint32_t i = 0, j = 0;
    if (!row_covers(row, offset, &i, &j)) continue;
    if (best == nullptr || static_cast<uint8_t>(row.since) > static_cast<uint8_t>(best->since)) {
      best = &row;
      best_i = i;
      best_j = j;
    }
  }
  if (best == nullptr) return false;
  out->row = best;
  out->i = best_i;
  out->j = best_j;
  out->raw = false;
  return true;
}

bool nv30_3d_method_find(uint16_t object_class, uint32_t offset, Nv30MethodHit* out) {
  Nv30MethodGeneration top{};
  if (!nv30_3d_class_generation(object_class, &top)) [[unlikely]] {
    return false;
  }
  if (nv30_method_find(nv30_methods_3d(), top, offset, out)) return true;
  if ((offset & 3u) != 0 || offset >= kNv30MethodSpaceBytes) [[unlikely]] {
    return false;
  }
  const bool curie = top == Nv30MethodGeneration::Nv40;
  for (const Nv30RawMethodRow& raw : kRawMethods3d) {
    const bool scope_ok = raw.scope == Nv30RawMethodScope::All || (raw.scope == Nv30RawMethodScope::Curie) == curie;
    if (!scope_ok || offset < raw.first || offset > raw.last) continue;
    out->row = nullptr;
    out->i = (offset - raw.first) / 4;
    out->j = 0;
    out->raw = true;
    return true;
  }
  return false;
}

const Nv30MethodRow* nv30_method_by_name(ArrayView<const Nv30MethodRow> rows, StringView name) {
  for (const Nv30MethodRow& row : rows) {
    if (StringView(row.name) == name) return &row;
  }
  return nullptr;
}

bool nv30_common_method(uint32_t offset, bool* pfifo) {
  for (const Nv30CommonMethodRow& row : kCommonMethods) {
    if (row.offset == offset) {
      *pfifo = row.pfifo;
      return true;
    }
  }
  return false;
}

}  // namespace hardware::nv_nv30
