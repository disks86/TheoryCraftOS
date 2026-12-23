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

// The microcode of an R600/R700 (docs/Hardware/AMD/R600R700.md section 8): fetching the PFP, ME, RLC and SMC images through the
// driver contract's IFirmwareSource with the exact size checks of 8.1, loading the CP microcode (8.2) and the RLC microcode (8.3),
// and the RLC's 64-bit GPU clock counter.
//
// The images are raw arrays of big-endian 32-bit words with no header; they are read with ByteReader, never cast. The UVD image is
// fetched by the UVD part (13.1), not here.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r600 {

enum class AmdR600FirmwarePart : uint8_t { Pfp, Me, Rlc, Smc };
const char* firmware_part_name(AmdR600FirmwarePart part);

enum class AmdR600FirmwareStatus : uint8_t {
  Ok,
  Missing,       // the source has no such file (PFP, ME, RLC: acceleration stays off)
  WrongSize,     // the file is not exactly the size of 8.1
  NotLoaded,     // load_cp/load_rlc called without the image
};
const char* firmware_status_name(AmdR600FirmwareStatus status);

struct AmdR600FirmwareResult {
  AmdR600FirmwareStatus status = AmdR600FirmwareStatus::Ok;
  AmdR600FirmwarePart part = AmdR600FirmwarePart::Pfp;   // the image the status is about
  const char* name = nullptr;                            // its file name
};

// The images of one chip. SMC is optional (R7xx only; a missing file leaves has_smc() false and DPM through the SMC unavailable).
class AmdR600Microcode {
 public:
  explicit AmdR600Microcode(allocators::IAllocator& allocator) : pfp_(allocator), me_(allocator), rlc_(allocator), smc_(allocator) {}
  AmdR600Microcode(const AmdR600Microcode&) = delete;
  AmdR600Microcode& operator=(const AmdR600Microcode&) = delete;

  // 8.1: every file of the chip, size-checked. On failure the loaded images are dropped (nothing half-loaded is kept).
  [[nodiscard]] AmdR600FirmwareResult fetch(driver::IFirmwareSource& source, const AmdR600Chip& chip);

  bool has_cp() const { return pfp_.size() != 0 && me_.size() != 0; }
  bool has_rlc() const { return rlc_.size() != 0; }
  bool has_smc() const { return smc_.size() != 0; }
  ConstByteView pfp() const { return pfp_.view(); }
  ConstByteView me() const { return me_.view(); }
  ConstByteView rlc() const { return rlc_.view(); }
  // The SMC image as on disk (the size of 8.1 rounded up to 4 bytes).
  ConstByteView smc() const { return smc_.view(); }
  void clear();

 private:
  ByteBuffer pfp_, me_, rlc_, smc_;
};

// The SMC file size the loader accepts: the image size of 8.1 rounded up to a multiple of 4 (0 when the chip has none).
uint32_t smc_file_bytes(const AmdR600Chip& chip);

// 8.2. Halts the CP, resets it (15 ms), writes the ME and PFP RAMs (R6xx: ME then PFP; R7xx: PFP then ME), and resets the RAM
// pointers. NotLoaded without the CP images; WrongSize if the images do not match the chip (a microcode set of another generation).
[[nodiscard]] AmdR600FirmwareStatus load_cp_microcode(AmdR600Mmio& mmio, const AmdR600Microcode& microcode);
inline constexpr uint64_t kCpResetDelayUs = 15'000;

// 8.3. Stops the RLC (R7xx: with a 15 ms soft reset), clears its heartbeat and control registers, writes the microcode, and enables
// it. Without the image: NotLoaded and the RLC is left stopped.
[[nodiscard]] AmdR600FirmwareStatus load_rlc_microcode(AmdR600Mmio& mmio, const AmdR600Microcode& microcode);
void stop_rlc(AmdR600Mmio& mmio);
inline constexpr uint64_t kRlcResetDelayUs = 15'000;

// 8.3: the 64-bit GPU clock counter (capture, then low and high halves), with a lock so that two readers do not interleave.
class AmdR600GpuClock {
 public:
  explicit AmdR600GpuClock(AmdR600Mmio& mmio) : mmio_(mmio) {}
  uint64_t read();

 private:
  AmdR600Mmio& mmio_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_r600
