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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"

namespace hardware::nv_fermi {

using S = NvFermiStatus;

namespace {

// 10.6 header types (bits 31:29).
constexpr uint32_t kTypeIncreasing = 1, kTypeNonIncreasing = 3, kTypeImmediate = 4, kTypeIncreaseOnce = 5;

bool method_ok(const NvFermiPushMethod& m) {
  return (m.method % 4 == 0) & (m.method < kNvfPushMethodLimit) & (m.subchannel < kNvfPushSubchannels);
}

// Walks the runs of `methods`, calling emit(header, first, values) for each: `values` data words follow the header (0 for an
// immediate), taken from methods[first .. first + values).
template <class Emit>
void runs(ArrayView<const NvFermiPushMethod> methods, Emit&& emit) {
  const uint64_t n = methods.size();
  uint64_t i = 0;
  while (i < n) {
    const NvFermiPushMethod& head = methods[i];
    const bool repeated = i + 1 < n && methods[i + 1].method == head.method && methods[i + 1].subchannel == head.subchannel;
    uint64_t end = i + 1;
    if (repeated) {
      while (end < n && end - i < kNvfPushMaxCount && methods[end].method == head.method && methods[end].subchannel == head.subchannel) ++end;
      emit(nvf_push_non_increasing(head.subchannel, head.method, static_cast<uint32_t>(end - i)), i, end - i);
    } else {
      while (end < n && end - i < kNvfPushMaxCount && methods[end].subchannel == head.subchannel &&
             methods[end].method == methods[end - 1].method + 4) {
        ++end;
      }
      if (end - i == 1 && head.value < kNvfPushImmediateLimit) {
        emit(nvf_push_immediate(head.subchannel, head.method, head.value), i, 0);
      } else {
        emit(nvf_push_increasing(head.subchannel, head.method, static_cast<uint32_t>(end - i)), i, end - i);
      }
    }
    i = end;
  }
}

bool all_ok(ArrayView<const NvFermiPushMethod> methods) {
  bool ok = true;
  for (const NvFermiPushMethod& m : methods) ok &= method_ok(m);
  return ok;
}

}  // namespace

uint32_t nvf_push_pack_count(ArrayView<const NvFermiPushMethod> methods) {
  if (!all_ok(methods)) [[unlikely]] return 0;
  uint64_t words = 0;
  runs(methods, [&](uint32_t, uint64_t, uint64_t values) { words += 1 + values; });
  return words > UINT32_MAX ? 0 : static_cast<uint32_t>(words);
}

NvFermiStatus nvf_push_pack(ArrayView<const NvFermiPushMethod> methods, ArrayView<uint32_t> words, uint32_t* count) {
  if (count == nullptr || !all_ok(methods)) [[unlikely]] return S::BadArgument;
  const uint64_t needed = nvf_push_pack_count(methods);
  if (needed > words.size()) [[unlikely]] return S::NoSpace;
  uint64_t w = 0;
  runs(methods, [&](uint32_t header, uint64_t first, uint64_t values) {
    words[w++] = header;
    for (uint64_t k = 0; k < values; ++k) words[w++] = methods[first + k].value;
  });
  *count = static_cast<uint32_t>(w);
  return S::Ok;
}

NvFermiStatus nvf_push_unpack(ArrayView<const uint32_t> words, ArrayView<NvFermiPushMethod> methods, uint32_t* count) {
  if (count == nullptr) [[unlikely]] return S::BadArgument;
  uint64_t out = 0;
  uint64_t i = 0;
  const auto put = [&](uint8_t subc, uint32_t method, uint32_t value) -> bool {
    if (out >= methods.size()) [[unlikely]] return false;
    methods[out++] = NvFermiPushMethod{method, value, subc};
    return true;
  };
  while (i < words.size()) {
    const uint32_t header = words[i++];
    const uint32_t type = header >> 29;
    const uint32_t field = (header >> 16) & 0x1fffu;
    const uint8_t subc = static_cast<uint8_t>((header >> 13) & 7u);
    const uint32_t method = (header & 0xfffu) << 2;
    if (type == kTypeImmediate) {
      if (!put(subc, method, field)) [[unlikely]] return S::NoSpace;
      continue;
    }
    const bool known = type == kTypeIncreasing || type == kTypeNonIncreasing || type == kTypeIncreaseOnce;
    if (!known || field == 0 || field > words.size() - i) [[unlikely]] return S::BadArgument;
    for (uint32_t k = 0; k < field; ++k) {
      uint32_t step = 0;
      if (type == kTypeIncreasing) step = k;
      if (type == kTypeIncreaseOnce) step = k == 0 ? 0 : 1;
      if (!put(subc, method + 4 * step, words[i + k])) [[unlikely]] return S::NoSpace;
    }
    i += field;
  }
  *count = static_cast<uint32_t>(out);
  return S::Ok;
}

}  // namespace hardware::nv_fermi
