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

// The VCPU buffer of the AMD video engines and the address rules (docs/Hardware/AMD/VideoCodecs.md sections 7.5, 9.1, 9.2): where the
// firmware, heap, stack, session and shared windows lie in the buffer, what the cache-window registers are programmed with, how big the
// buffer must be, and the address checks of the 40-bit engines. Pure arithmetic on sizes that come from a firmware header (untrusted):
// every sum is checked and a layout that cannot be built is refused.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"

namespace hardware::amd_video {

inline constexpr uint64_t kGpuPage = 4096;
inline constexpr uint64_t kUvdHeapBytes = 256 * 1024;      // AMDGPU_UVD_HEAP_SIZE
inline constexpr uint64_t kUvdStackBytes = 200 * 1024;     // AMDGPU_UVD_STACK_SIZE
inline constexpr uint64_t kUvdSessionBytes = 50 * 1024;    // AMDGPU_UVD_SESSION_SIZE
inline constexpr uint64_t kVcnStackBytes = 128 * 1024;     // AMDGPU_VCN_STACK_SIZE
inline constexpr uint64_t kVcnContextBytes = 512 * 1024;   // AMDGPU_VCN_CONTEXT_SIZE
inline constexpr uint64_t kVcnFwSharedBytes = 92, kVcn4FwSharedBytes = 148, kVcn5FwSharedBytes = 532;
inline constexpr uint64_t kUvdSegmentBytes = uint64_t{1} << 28;   // 256 MB
inline constexpr uint64_t kAddress40 = uint64_t{1} << 40;

// [[nodiscard]] page alignment that refuses to wrap.
[[nodiscard]] bool page_align(uint64_t bytes, uint64_t* out);

// One cache window: where it lies in the VCPU buffer and what its OFFSETn / SIZEn registers get.
struct CacheWindow {
  uint64_t offset = 0, bytes = 0;     // inside the buffer
  uint32_t offset_register = 0, size_register = 0;
};

// UVD (9.2). UVD 3.1/4.2 program absolute addresses (OFFSETn = (buffer + offset) >> 3, SIZEn = size >> 3); UVD 5.0 to 7.x relative ones
// (OFFSETn = offset >> 3, SIZEn = bytes) against UVD_LMI_VCPU_CACHE_64BIT_BAR.
struct UvdLayout {
  CacheWindow window[3];             // firmware, heap, stack + sessions
  uint64_t buffer_bytes = 0;         // the whole VCPU buffer
  uint32_t max_sessions = 0;
};
[[nodiscard]] bool uvd_layout(UvdModel model, uint32_t ucode_bytes, uint32_t max_sessions, uint64_t buffer_address, UvdLayout* out);

// VCE (7.5). VCE 1.0: absolute offsets (buffer + offset), the buffer 32 KiB aligned. VCE 2.0 and 3.x: offsets in the buffer, masked with
// 0x7fffffff (pipe 0) or 0x0fffffff (pipe 1); VCE 3 pipe 1 has its own stack and data after pipe 0's. The BAR is buffer >> 8.
struct VceLayout {
  CacheWindow window[2][3];          // [pipe][firmware, stack, data]
  uint32_t pipes = 1;
  uint64_t buffer_bytes = 0;
  uint32_t bar = 0;                  // VCE_LMI_VCPU_CACHE_40BIT_BAR(0/1/2) = address >> 8
  uint32_t bar_high = 0;             // VCE 4: VCE_LMI_VCPU_CACHE_64BIT_BAR(0/1/2) = (address >> 40) & 0xFF
};
inline constexpr uint64_t kVce1FirmwareBytes = 256 * 1024, kVce2FirmwareBytes = 256 * 1024, kVce3FirmwareBytes = 384 * 1024;
inline constexpr uint64_t kVceStackBytes = 64 * 1024;
inline constexpr uint64_t kVce1DataBytes = (7808 * 17 + 32 * 1024 - 1) / (32 * 1024) * (32 * 1024);
inline constexpr uint64_t kVce2DataBytes = 24 * 1024 * 17;
inline constexpr uint64_t kVce3DataBytes = 16 * 1024 * 16 + 52 * 1024;
inline constexpr uint64_t kVce4FirmwareBytes = 384 * 1024, kVce4DataBytes = 16 * 1024 * 16 + 52 * 1024;
// `pipes`: 1 or 2 (VCE 3 only). VCE 4 (VideoCodecs.Sequences.md section 2.2): one pipe, the firmware window 384 KiB at 256 (the whole
// size, not size - 256), the stack and the data after it; OFFSETn carry the window number in bits 27:24 (offset & ~0x0F000000 | n << 24),
// and the BAR is 48 bits wide (40-bit part plus the 64BIT_BAR high byte). The layout is the driver-load one; with PSP load the firmware is
// at the TMR and the stack starts at the buffer (mmsch_add_vce4).
[[nodiscard]] bool vce_layout(VceModel model, uint32_t pipes, uint64_t buffer_address, VceLayout* out);

// VCN (9.2): window 0 is the firmware (PSP: at the PSP TMR address, offset 0; otherwise in the buffer at 256), window 1 the stack (its own
// BAR: buffer + the firmware part, 0 for PSP), window 2 the context (after the stack), NC0 the shared structure (after the context here).
struct VcnLayout {
  CacheWindow firmware, stack, context, shared;
  uint64_t firmware_part = 0;        // bytes of the buffer the firmware takes (0 with PSP load)
  uint64_t buffer_bytes = 0;         // firmware part + stack + context + shared
  uint64_t log_offset = 0;           // the firmware log inside the shared window: page_align(structure); 0 without a log
};
// `log_bytes`: the firmware log after the page-aligned shared structure (0 when logging is off); the window covers both.
[[nodiscard]] bool vcn_layout(VcnModel model, uint32_t ucode_bytes, bool psp_load, uint64_t log_bytes, VcnLayout* out);

// --- Address rules (9.1)

// UVD 3.1/4.2: a buffer must not cross a 256 MB boundary and must lie below 1 << 40.
[[nodiscard]] bool uvd_segment_ok(uint64_t address, uint64_t bytes);
// UVD 3.1/4.2: message and feedback buffers must lie in the VCPU buffer's 256 MB segment.
[[nodiscard]] bool uvd_same_segment(uint64_t vcpu_buffer, uint64_t address, uint64_t bytes);
// UVD_LMI_ADDR_EXT nibble (bits 31:28 of the VCPU buffer) and the UVD_LMI_EXT40_ADDR value for an index: bits 39:32 | index << 16 |
// WRITE_ADDR. Index 9 selects the VCPU, 7 the ring (quirk 23).
constexpr uint32_t uvd_addr_ext_nibble(uint64_t vcpu_buffer) { return static_cast<uint32_t>((vcpu_buffer >> 28) & 0xF); }
constexpr uint32_t uvd_ext40(uint64_t address, uint32_t index) {
  return static_cast<uint32_t>((address >> 32) & 0xFF) | ((index & 0x1F) << 16) | (1u << 31);
}
inline constexpr uint32_t kExt40IndexRing = 7, kExt40IndexVcpu = 9;
// VCE before 4.0: a buffer referenced from an IB must lie inside the low 4 GiB (addr_lo/hi pairs as 32-bit offsets).
[[nodiscard]] bool vce_low4g_ok(uint64_t address, uint64_t bytes);
// The decode ring fence is a 40-bit address (quirk 17).
constexpr bool fence40_ok(uint64_t address) { return address < kAddress40 && (address & 3) == 0; }

}  // namespace hardware::amd_video
