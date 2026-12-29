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

// LSDMA 6.0.x (Navi3x.md 13.2): the small register-driven copy and fill engine of the GFX11 parts, which has no ring. A request is cut into
// pieces of at most 32 MiB (the kernel's limit; the BYTE_COUNT field holds 26 bits); for each piece the addresses are written, then
// PIO_CONTROL = 0, then PIO_COMMAND starts the operation, and PIO_STATUS is polled every microsecond until both PIO_IDLE and PIO_FIFO_EMPTY
// read 1, up to the usec timeout. Memory power gating (LSDMA 6.0.0 and 6.0.2 only): clear MEM_POWER_CTRL_EN, then write the wanted state.
//
// After each piece the error bits of PIO_STATUS (VM hole, zero count, DRAM / SRAM ECC, read / write return NACKs) are checked: a piece
// that finished with one of them set fails the request with kFault (the document names the fields in the register companion; what the
// reference does with them is not stated, see the status file).
//
// Locking: the engine runs one command at a time. AmdNavi3xLsdma serializes callers with its own mutex (the whole request, all pieces,
// under one hold), so copy() and fill() may be called from several threads. It never sleeps outside ITimeSource::delay_us.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class LsdmaStatus : uint8_t {
  kOk,
  kBadConfig,       // not an LSDMA 6.0.x, or segment 0 has no base / lies outside the register BAR
  kBadArgument,     // a range that wraps past the end of the 64-bit address space
  kTimeout,         // PIO_STATUS never reported idle with an empty FIFO
  kFault,           // the piece finished with an error bit set in PIO_STATUS
  kNotApplicable,   // memory power gating on a version without it (6.0.1, 6.0.3)
};
const char* lsdma_status_name(LsdmaStatus status);

inline constexpr uint64_t kLsdmaMaxPieceBytes = 0x2000000;   // 32 MiB
inline constexpr uint64_t kLsdmaUsecTimeout = 100'000;
// PIO_STATUS: idle with an empty FIFO, and the error bits.
inline constexpr uint32_t kLsdmaDone = (1u << 31) | (1u << 28);
inline constexpr uint32_t kLsdmaErrors = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 15) | (1u << 16) | (1u << 17) | (1u << 18);

// What one request did (for the caller's statistics and for tests).
struct LsdmaReport {
  uint32_t pieces = 0;          // commands started
  uint64_t bytes_done = 0;      // bytes of the pieces that finished cleanly
  uint32_t last_status = 0;     // PIO_STATUS after the last piece
};

class AmdNavi3xLsdma {
 public:
  // `mmio` is the register BAR (byte offsets), `bases` the LSDMA instance's segment bases (dwords, IP discovery), `version` its IP version.
  AmdNavi3xLsdma(driver::IRegisterSpace& mmio, ArrayView<const uint32_t> bases, amd_core::IpVersion version, driver::ITimeSource& time);
  AmdNavi3xLsdma(const AmdNavi3xLsdma&) = delete;
  AmdNavi3xLsdma& operator=(const AmdNavi3xLsdma&) = delete;

  // kOk when the version is 6.0.x and every register lies inside the BAR.
  LsdmaStatus check() const { return config_; }
  amd_core::IpVersion version() const { return version_; }
  bool has_memory_power_gating() const;

  // Copies `bytes` from `source` to `destination` (bus addresses of system memory or GPU addresses of VRAM, as 13.2 says). 0 bytes start
  // nothing. On a failure the pieces before the failing one have been copied (`report` says how many bytes).
  [[nodiscard]] LsdmaStatus copy(uint64_t source, uint64_t destination, uint64_t bytes, LsdmaReport* report = nullptr);
  // Fills `bytes` at `destination` with the 32-bit `pattern` (CONSTANT_FILL).
  [[nodiscard]] LsdmaStatus fill(uint64_t destination, uint32_t pattern, uint64_t bytes, LsdmaReport* report = nullptr);
  // MEM_POWER_CTRL_EN cleared, then written with `enable` (6.0.0 and 6.0.2).
  [[nodiscard]] LsdmaStatus set_memory_power_gating(bool enable);

 private:
  [[nodiscard]] bool byte_of(reg::Reg r, uint64_t* out) const;
  [[nodiscard]] LsdmaStatus run(uint64_t source, uint64_t destination, uint64_t bytes, bool fill, uint32_t pattern, LsdmaReport* report);
  [[nodiscard]] LsdmaStatus wait_done(uint32_t* status);

  driver::IRegisterSpace& mmio_;
  ArrayView<const uint32_t> bases_;
  amd_core::IpVersion version_;
  driver::ITimeSource& time_;
  LsdmaStatus config_ = LsdmaStatus::kBadConfig;
  // Byte offsets of the registers, resolved once.
  uint64_t status_ = 0, src_lo_ = 0, src_hi_ = 0, dst_lo_ = 0, dst_hi_ = 0, command_ = 0, fill_data_ = 0, control_ = 0, power_ = 0;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_navi3x
