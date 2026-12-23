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

// The command processor of docs/Hardware/AMD/EvergreenNorthernIslands.md: the write-back page layout (10.1), the type-3 header
// (10.2), the ring set-up `cp_resume` (10.4) for both paths and the CP start (10.3), whose packets go through RadeonKmsCore's ring.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"

namespace hardware::amd_evergreen {

// 10.1: byte offsets in the write-back page.
namespace wb {
inline constexpr uint32_t kScratch = 0, kGfxNextRptr = 256, kCpRptr = 1024, kCp1Rptr = 1280, kCp2Rptr = 1536, kDmaRptr = 1792,
                          kIhWptr = 2048, kDma1Rptr = 2304, kEvents = 3072, kDmaRingTest = 3588, kDma1RingTest = 3592;
inline constexpr uint32_t kPageBytes = 4096;
// The fence (event) slot of RadeonKmsCore's ring index `ring` (3072 + 4 * ring) and its next-rptr slot (256 + 4 * ring).
constexpr uint32_t fence_slot(uint32_t ring) { return kEvents + 4 * ring; }
constexpr uint32_t next_rptr_slot(uint32_t ring) { return kGfxNextRptr + 4 * ring; }
// A dword of the write-back page as the CPU sees it (`page`: the 1024 words; the GPU writes them little-endian, 6.5), read with acquire
// order because the GPU writes it behind the compiler's back. 0 for an empty page or an offset outside it.
inline uint32_t load(ArrayView<uint32_t> page, uint32_t offset) {
  if ((offset & 3) != 0 || offset / 4 >= page.size()) [[unlikely]] return 0;
  const uint32_t raw = __atomic_load_n(&page[offset / 4], __ATOMIC_ACQUIRE);
  return __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? __builtin_bswap32(raw) : raw;
}
inline void store(ArrayView<uint32_t> page, uint32_t offset, uint32_t value) {
  if ((offset & 3) != 0 || offset / 4 >= page.size()) [[unlikely]] return;
  __atomic_store_n(&page[offset / 4], __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? __builtin_bswap32(value) : value, __ATOMIC_RELEASE);
}
}  // namespace wb
// 10.1: ring sizes in bytes.
inline constexpr uint32_t kGfxRingBytes = 1u << 20, kDmaRingBytes = 64u << 10, kUvdRingBytes = 4u << 10, kVceRingBytes = 4u << 10,
                          kIhRingBytes = 64u << 10;

// 10.2.
namespace pm4 {
inline constexpr uint32_t kNop = 0x10, kClearState = 0x12, kModeControl = 0x18, kIndirectBuffer = 0x32, kMemSemaphore = 0x39,
                          kMemWrite = 0x3D, kCpDma = 0x41, kPfpSyncMe = 0x42, kSurfaceSync = 0x43, kMeInitialize = 0x44,
                          kEventWrite = 0x46, kEventWriteEop = 0x47, kPreambleCntl = 0x4A, kSetConfigReg = 0x68, kSetContextReg = 0x69,
                          kSetCtlConst = 0x6F, kSetAppendCnt = 0x75;
inline constexpr uint32_t kType2Nop = 0x80000000u;        // R600 type-2 packet, the GFX ring's NOP (7.2 step 11)
inline constexpr uint32_t kPreambleBeginClearState = 1u << 29, kPreambleEndClearState = 3u << 28;
inline constexpr uint32_t kMeInitializeDeviceId1 = 1u << 16;
// Type-3 header: `body` dwords follow (1 .. 0x4000).
constexpr uint32_t type3(uint32_t opcode, uint32_t body) {
  return (3u << 30) | (((body - 1) & 0x3FFF) << 16) | ((opcode & 0xFF) << 8);
}
}  // namespace pm4

// What cp_resume programs. Ring addresses are MC addresses of the ring buffers; `ring_bytes` are powers of two of at least 4 KiB
// (CP1 and CP2 are written on the Cayman path although the radeon driver allocates no buffer for them: pass the sizes the rings would
// have, the rings are never marked ready).
struct CpRings {
  uint64_t ring_address[3] = {};
  uint32_t ring_bytes[3] = {kGfxRingBytes, kGfxRingBytes, kGfxRingBytes};
  uint64_t writeback_address = 0;   // MC address of the write-back page (256-byte aligned)
  bool writeback = true;
};

// 10.4 for the chip's path (steps 1-7; step 8, the start, is cp_start). False, nothing written, for a bad configuration (a ring size
// that is not a power of two of at least 4 KiB, or a ring or write-back address that is not 256-byte aligned).
[[nodiscard]] bool cp_resume(AmdEvergreenHardware& hw, const CpRings& rings);
// The RB_BUFSZ/RB_BLKSZ part of CP_RBn_CNTL for a ring of `ring_bytes` (4 KiB GPU pages): (log2(4096 / 8) << 8) | log2(ring_bytes / 8).
uint32_t cp_ring_control(uint32_t ring_bytes);

// 10.3 on the GFX ring (CP microcode loaded, cp_resume done): ME_INITIALIZE, the halt release, the clear-state preamble with the
// default state stream, and on the Evergreen path the extra constants. False when the ring has no room: for the first submission
// nothing has been written then; for the second, the ME_INITIALIZE submission and the halt release have happened, and the caller
// treats the CP as failed (the ring is fresh after cp_resume, so this only happens with a ring too small for 10.3).
[[nodiscard]] bool cp_start(AmdEvergreenHardware& hw, amd_radeon::AmdRadeonRing& gfx);
// The dword counts of the two submissions of cp_start (for ring sizing and tests).
uint32_t cp_start_init_words();
uint32_t cp_start_state_words(const AmdEvergreenChip& chip);

}  // namespace hardware::amd_evergreen
