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

// LSDMA 7.0 of docs/Hardware/AMD/Navi4x.md section 13.2 (registers: Navi4x.KernelRegisters.md "LSDMA 7.0.0"): the register-driven
// ("PIO") copy and constant fill, and the block's memory power control of 15.1.
//
// - One operation at a time: the engine has one set of PIO registers, so every copy or fill holds the block's lock from the first
//   address write to the last status poll.
// - A request longer than the 26-bit BYTE_COUNT is cut into pieces of kLsdmaMaxPiece bytes (a multiple of 4, so a fill keeps its
//   pattern phase); each piece is started and polled to PIO_IDLE and PIO_FIFO_EMPTY before the next one is written.
// - PIO_CONTROL is 0 as 13.2 says: VMID 0, neither address a guest-physical or system address, no snooping, no compression. The
//   addresses are therefore the kernel's GPU addresses (VMID 0: video memory and the GART), see the status file.
// - Every error bit of PIO_STATUS after a piece fails the request with kHardwareError and the status word; the pieces before it are done.
// - Refused before anything is written: a zero length, an address range that wraps or passes the 48-bit GPU address space, a fill whose
//   destination or length is not a multiple of 4, a copy whose ranges overlap (the pieces would read what an earlier piece wrote), an
//   absent block, an LSDMA version other than 7.0 (7.1 moved the PIO registers, Navi4x.Gc121.md 12.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint64_t kLsdmaMaxPiece = 0x3FFFFFCull;          // the largest multiple of 4 that BYTE_COUNT [25:0] holds
inline constexpr uint64_t kLsdmaAddressLimit = 1ull << 48;         // GPU addresses of GC 12 (section 9.1)
inline constexpr uint64_t kLsdmaPieceTimeoutUs = kDeviceTimeoutUs; // per piece (6.8)

enum class LsdmaStatus : uint8_t {
  kOk,
  kAbsent,          // no LSDMA block in the discovery table, or a version this layout does not describe
  kBadArgument,     // zero length, wrapping or out-of-range addresses, misaligned fill, overlapping copy
  kBusy,            // the engine was not idle before the request (a previous user left it running)
  kTimeout,         // a piece did not reach PIO_IDLE and PIO_FIFO_EMPTY
  kHardwareError,   // PIO_STATUS reported an error bit
};
const char* lsdma_status_name(LsdmaStatus status);

struct LsdmaResult {
  LsdmaStatus status = LsdmaStatus::kOk;
  uint32_t pio_status = 0;   // the last PIO_STATUS read (kTimeout, kHardwareError, kBusy)
  uint64_t bytes_done = 0;   // bytes of the pieces that completed
};

// Every error bit of LSDMA 7.0 PIO_STATUS.
uint32_t lsdma_error_mask();

class AmdNavi4xLsdma {
 public:
  AmdNavi4xLsdma(AmdNavi4xMmio& mmio, amd_core::IpVersion version) : mmio_(mmio), version_(version) {}
  AmdNavi4xLsdma(const AmdNavi4xLsdma&) = delete;
  AmdNavi4xLsdma& operator=(const AmdNavi4xLsdma&) = delete;

  // The version from the discovery table (before the first use; the engines set it at start).
  void set_version(amd_core::IpVersion version) { version_ = version; }
  // The block is in the register table and is version 7.0.
  bool present() const;

  // 13.2 copy: `bytes` from GPU address `source` to `destination`.
  [[nodiscard]] LsdmaResult copy(uint64_t destination, uint64_t source, uint64_t bytes, uint64_t piece_timeout_us = kLsdmaPieceTimeoutUs);
  // 13.2 fill: `bytes` (a multiple of 4) at `destination` (4-byte aligned) with the 32-bit `pattern`.
  [[nodiscard]] LsdmaResult fill(uint64_t destination, uint32_t pattern, uint64_t bytes, uint64_t piece_timeout_us = kLsdmaPieceTimeoutUs);

  // 15.1 / 13.2: LSDMA_MEM_POWER_CTRL.MEM_POWER_CTRL_EN (skipped when unchanged; nothing when the block is absent).
  void set_memory_power(bool enable);

 private:
  [[nodiscard]] LsdmaResult run(uint64_t destination, uint64_t source, uint32_t pattern, uint64_t bytes, bool fill, uint64_t timeout_us);

  AmdNavi4xMmio& mmio_;
  amd_core::IpVersion version_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_navi4x
