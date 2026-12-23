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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardLocalStorage.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::local_storage {

namespace L = desc::LocalStorage;

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint64_t kFourGiB = uint64_t{1} << 32;

[[nodiscard]] bool multiply(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

}  // namespace

uint32_t tls_size_field(uint32_t stack) { return stack == 0 ? 0 : math::ceil_log2(math::div_round_up(stack, 16)); }

Optional<uint64_t> tls_buffer_bytes(uint32_t stack, const Features& features) {
  if (stack == 0) return uint64_t{0};
  if (features.core_id_range == 0 || features.max_threads == 0) [[unlikely]] return {};
  const uint64_t per_thread = math::next_pow2(math::align_up_unchecked(stack, 16));
  uint64_t bytes = 0;
  if (!multiply(per_thread, features.max_threads, &bytes) || !multiply(bytes, features.core_id_range, &bytes)) [[unlikely]] return {};
  return bytes;
}

Optional<uint32_t> wls_instances(const Features& features, uint32_t invocations, uint32_t gx, uint32_t gy, uint32_t gz, bool indirect) {
  if (invocations == 0 || features.max_threads == 0) [[unlikely]] return {};
  const uint32_t tasks = features.max_tasks_per_core == 0 ? 1 : features.max_tasks_per_core;   // 0 read as 1
  const uint64_t threads_per_task = features.max_threads / tasks;
  const uint64_t groups_per_task = math::div_round_up(threads_per_task, invocations);
  const uint64_t per_core_max = math::next_pow2(groups_per_task * tasks);
  if (per_core_max == 0 || per_core_max > (1u << 30)) [[unlikely]] return {};
  if (indirect) return static_cast<uint32_t>(per_core_max);
  if (gx == 0 || gy == 0 || gz == 0) [[unlikely]] return {};
  // Each factor is at most 2^32; stop multiplying once the per-core maximum is reached.
  uint64_t wanted = math::next_pow2(gx);
  wanted = wanted >= per_core_max ? per_core_max : wanted * math::next_pow2(gy);
  wanted = wanted >= per_core_max ? per_core_max : wanted * math::next_pow2(gz);
  return static_cast<uint32_t>(wanted < per_core_max ? wanted : per_core_max);
}

uint32_t wls_size_scale(uint32_t shared) {
  const uint64_t bytes = math::next_pow2(shared < kMinWlsBytes ? kMinWlsBytes : shared);
  return math::floor_log2(bytes) + 1;
}

Optional<uint64_t> wls_buffer_bytes(uint32_t shared, uint32_t instances, const Features& features) {
  if (shared == 0) return uint64_t{0};
  if (instances == 0 || !math::is_pow2(instances) || features.core_id_range == 0) [[unlikely]] return {};
  const uint64_t per_copy = math::next_pow2(shared < kMinWlsBytes ? kMinWlsBytes : shared);
  uint64_t bytes = 0;
  if (!multiply(per_copy, instances, &bytes) || !multiply(bytes, features.core_id_range, &bytes)) [[unlikely]] return {};
  return bytes;
}

bool encode(Words words, const LocalStorage& s) {
  if (words.size() < kWords) [[unlikely]] return false;
  if ((s.stack_bytes_per_thread == 0) != (s.tls_base == 0) || s.tls_base >= kVaLimit) [[unlikely]] return false;
  const bool wls = s.shared_bytes != 0;
  if (wls) {
    if (s.wls_base == 0 || (s.wls_base & (kWlsAlignment - 1)) != 0 || s.wls_bytes == 0 || s.wls_base > kVaLimit - s.wls_bytes) [[unlikely]]
      return false;
    if ((s.wls_base / kFourGiB) != ((s.wls_base + s.wls_bytes - 1) / kFourGiB)) [[unlikely]] return false;   // crosses 4 GiB
    if (s.wls_instances == 0 || !math::is_pow2(s.wls_instances)) [[unlikely]] return false;
  } else if (s.wls_base != 0) [[unlikely]] {
    return false;
  }
  uint32_t w[kWords] = {};
  Words v(w, kWords);
  bool ok = pack(v, L::kTlsSize, tls_size_field(s.stack_bytes_per_thread));
  ok &= pack(v, L::kTlsBasePointer, s.tls_base);
  if (wls) {
    ok &= pack(v, L::kWlsInstances, math::floor_log2(s.wls_instances));
    ok &= pack(v, L::kWlsSizeBase, 0);
    ok &= pack(v, L::kWlsSizeScale, wls_size_scale(s.shared_bytes));
    ok &= pack(v, L::kWlsBasePointer, s.wls_base);
  } else {
    ok &= pack(v, L::kWlsInstances, kNoWorkgroupMemoryInstances);
  }
  if (!ok) [[unlikely]] return false;
  return words.first(kWords).copy_from(ConstWords(w, kWords));
}

}  // namespace hardware::mali_midgard::local_storage
