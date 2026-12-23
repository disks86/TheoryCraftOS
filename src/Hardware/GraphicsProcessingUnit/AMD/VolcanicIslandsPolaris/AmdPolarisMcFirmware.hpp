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
// The memory-controller firmware load (docs/Hardware/AMD/VolcanicIslandsPolaris.md 8.4, and 7.8 step 3 on Topaz): the training
// program of an mc v1.0 image (AmdPolarisFirmware parse_mc_v1) written through MC_SEQ_SUP_PGM with the I/O debug pairs, in the Tonga
// form (Tonga, Topaz: only when the BIOS did not start the sequencer; polls TRAIN_DONE_D0 and _D1) and the Polaris form (Polaris
// 10/11/12: always reloads; polls MC_SEQ_MISC0 bit 7). Skipped on boards whose BIOS reports SR-IOV capability.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"

namespace hardware::amd_polaris {

enum class McFirmwareForm : uint8_t { None, Tonga, Polaris };
// Tonga and Topaz: the Tonga form; Polaris 10/11/12: the Polaris form; every other chip has no MC image (8.1).
McFirmwareForm mc_firmware_form(Chip chip);

inline constexpr uint32_t kMcSeqSupCntlReset = 0x8, kMcSeqSupCntlWritable = 0x10, kMcSeqSupCntlRelease = 0x4, kMcSeqSupCntlRun = 0x1;
inline constexpr uint32_t kMcSeqMisc0Reload = 0x40;      // 8.4 Polaris step 1: cleared before the load
inline constexpr uint32_t kMcSeqMisc0TrainDone = 0x80;   // 8.4 Polaris step 4: polled

enum class McFirmwareResult : uint8_t {
  Loaded,           // the program was written and training reported done
  AlreadyRunning,   // Tonga form: MC_SEQ_SUP_CNTL.RUN was set, the BIOS loaded it (nothing written)
  SkippedSriov,     // the BIOS reports SR-IOV capability (16.1: nothing written)
  NotNeeded,        // the chip has no MC firmware (nothing written)
  BadImage,         // an empty program, or an I/O debug array the parser did not accept (nothing written)
  TrainingTimeout,  // written and started, but the training-done poll ran out; 7.8 does not treat this as an error (status file)
};
const char* mc_firmware_result_name(McFirmwareResult result);
// Loaded, AlreadyRunning, SkippedSriov and NotNeeded let the bring-up go on; TrainingTimeout too (the reference driver logs it), the
// others do not.
inline bool mc_firmware_ok(McFirmwareResult result) { return result != McFirmwareResult::BadImage; }

// 8.4 for the chip of `access`. `image` is the parsed mc v1.0 file (ignored when nothing is to be loaded).
[[nodiscard]] McFirmwareResult load_mc_firmware(AmdPolarisAccess& access, const McV1& image, bool sriov_capable_bios);

}  // namespace hardware::amd_polaris
