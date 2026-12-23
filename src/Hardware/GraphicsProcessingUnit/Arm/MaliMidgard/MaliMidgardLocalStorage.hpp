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

// The Local Storage descriptor (docs/Hardware/Arm/MaliMidgard.md 11.9; Descriptors companion "Local Storage"), the first 32 bytes of every
// framebuffer descriptor: thread-local storage (the stack for register spilling) and workgroup-local storage (compute shared memory), with
// the buffer sizes of 11.9 computed from the feature registers. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard {
struct Features;
}

namespace hardware::mali_midgard::local_storage {

inline constexpr uint32_t kWords = desc::LocalStorage::kBytes / 4;   // 8
inline constexpr uint32_t kNoWorkgroupMemoryInstances = 31;         // log2(0x80000000): "no workgroup memory"
inline constexpr uint64_t kWlsAlignment = 4096;
inline constexpr uint32_t kMinWlsBytes = 128;

// TLS Size = ceil_log2(ceil(stack / 16)), 0 without a stack.
uint32_t tls_size_field(uint32_t stack_bytes_per_thread);
// Bytes of the TLS buffer: next_pow2(align16(stack)) x threads per core (THREAD_MAX_THREADS) x core-id range. 0 without a stack; empty when it
// overflows 64 bits or the features name no core.
[[nodiscard]] Optional<uint64_t> tls_buffer_bytes(uint32_t stack_bytes_per_thread, const Features& features);

// The workgroup-copy count of 11.9 (a power of two): min(next_pow2(X) x next_pow2(Y) x next_pow2(Z), the per-core maximum), the per-core
// maximum for an indirect dispatch (`indirect`). `workgroup_invocations` = size X x Y x Z >= 1.
[[nodiscard]] Optional<uint32_t> wls_instances(const Features& features, uint32_t workgroup_invocations, uint32_t groups_x, uint32_t groups_y,
                                               uint32_t groups_z, bool indirect);
// WLS Size Scale = log2(next_pow2(max(size, 128))) + 1.
uint32_t wls_size_scale(uint32_t shared_bytes);
// Bytes of the WLS buffer: next_pow2(max(size, 128)) x instances x core-id range.
[[nodiscard]] Optional<uint64_t> wls_buffer_bytes(uint32_t shared_bytes, uint32_t instances, const Features& features);

struct LocalStorage {
  uint32_t stack_bytes_per_thread = 0;   // 0: no TLS
  uint64_t tls_base = 0;                 // a buffer of tls_buffer_bytes(); 0 without a stack
  uint32_t shared_bytes = 0;             // 0: no workgroup memory
  uint32_t wls_instances = 0;            // wls_instances(), a power of two
  uint64_t wls_base = 0;                 // 4 KiB aligned; the buffer must not cross a 4 GiB boundary
  uint64_t wls_bytes = 0;                // wls_buffer_bytes() (for the 4 GiB check)
};
[[nodiscard]] bool encode(Words words, const LocalStorage& storage);   // 8 words

}  // namespace hardware::mali_midgard::local_storage
