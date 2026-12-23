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

// The memory controller microcode load of the discrete GFX6 / GFX7 cards (docs/Hardware/AMD/SouthernSeaIslands.md section 8.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

enum class McLoadStatus : uint8_t {
  Loaded,          // the microcode went in and the sequencer was started
  AlreadyRunning,  // MC_SEQ_SUP_CNTL.RUN was set: nothing written (8.3)
  NotPresent,      // no MC image (or an APU, which has no MC firmware)
  Dead,            // the register read all ones: the device is not answering
};
const char* mc_load_status_name(McLoadStatus status);

struct McLoadResult {
  McLoadStatus status = McLoadStatus::NotPresent;
  // 8.3 step 6: whether TRAIN_DONE_D0 / _D1 came within the time-out. The drivers carry on either way; the unit reports it.
  bool trained_d0 = false;
  bool trained_d1 = false;
  uint32_t io_pairs = 0;     // I/O pairs written (the file's, or the driver's table for a legacy file), quirk pairs included
  uint32_t words = 0;        // payload words written
};

// Whether the sequencer runs (MC_SEQ_SUP_CNTL.RUN).
[[nodiscard]] bool mc_running(AmdSiRegisterAccess& access);
// 8.3 step 3: the Bonaire 0x6649 quirk applies.
bool mc_bonaire_quirk(Chip chip, uint16_t device, uint32_t mc_seq_misc0);

// 8.3: loads `image` unless the sequencer already runs. `device` and `mc_seq_misc0` select the quirk.
McLoadResult load_mc_microcode(AmdSiRegisterAccess& access, Chip chip, uint16_t device, uint32_t mc_seq_misc0, const AmdSiFirmwareImage& image);

}  // namespace hardware::amd_si
