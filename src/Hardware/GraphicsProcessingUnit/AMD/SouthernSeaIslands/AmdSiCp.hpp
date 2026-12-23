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

// The command processor microcode of the GFX6 / GFX7 graphics block (docs/Hardware/AMD/SouthernSeaIslands.md section 7.8, "Microcode
// load"): halt (ME, PFP, CE and on GFX7 the MEC), the PFP, CE and ME images through their address / data pairs, the MEC images on GFX7
// (Kaveri's second engine from the mec2 image), the version words of new-format files on GFX7, GFX6's closing address writes; and the
// halt / un-halt of the graphics engines and the MEC used by the ring set-up and the compute queues.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

enum class CpLoadStatus : uint8_t {
  Loaded,
  MissingImage,   // an image the chip needs is not loaded (`missing` says which); nothing was written
  EmptyImage,     // an image with no words
};
const char* cp_load_status_name(CpLoadStatus status);

struct CpLoadResult {
  CpLoadStatus status = CpLoadStatus::MissingImage;
  FirmwareKind missing = FirmwareKind::Count;
  uint32_t pfp_words = 0, ce_words = 0, me_words = 0, mec_words = 0, mec2_words = 0;
};

class AmdSiCp {
 public:
  AmdSiCp(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  AmdSiCp(const AmdSiCp&) = delete;
  AmdSiCp& operator=(const AmdSiCp&) = delete;

  // 7.8 step 1 (graphics part): CP_ME_CNTL = ME | PFP | CE halt (or 0), then 50 us; GFX6 also SCRATCH_UMSK = 0 when halting.
  void halt_graphics(bool halt);
  // GFX7: CP_MEC_CNTL = both MEC halt bits (or 0); un-halting waits 50 us (7.9 step 1). Nothing on GFX6.
  void halt_compute(bool halt);
  // 7.8 steps 1 to 5 with the images of `firmware`: PFP, CE, ME and on GFX7 the MEC (and on Kaveri the second MEC). The engines stay
  // halted afterwards; the ring set-up un-halts them.
  [[nodiscard]] CpLoadResult load(const AmdSiFirmware& firmware);

 private:
  // The address register = 0, every word to the data register, then the address register = 0 or (GFX7, new format) the version.
  void load_image(uint32_t address_register, uint32_t data_register, const AmdSiFirmwareImage& image);

  AmdSiRegisterAccess& access_;
  Chip chip_;
};

}  // namespace hardware::amd_si
