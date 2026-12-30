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

// The trusted applications of a GFX9 GPU (docs/Hardware/AMD/Vega.md 8.1 / 8.2, FirmwarePspSmu.md 7.2 step 14 and 8.9):
//   - which of them the device runs, and the RAS set-up of the RAS chips (9.8: Vega 20, Arcturus, Aldebaran): RAS is used when the
//     VBIOS reports memory ECC (AtomBios.md 9.3, umc_info) or SRAM ECC (firmware capability bit 9); the GECC boot-configuration step
//     runs only with the dynamic boot configuration (firmware capability bit 17); the RAS TA's init flags (gfx9_ras_config);
//   - the initialisation of the TAs FirmwarePspSmu's loader starts itself (start_loader_ta, through IPspLoadHooks::ta_started): HDCP
//     and DTM need nothing (they serve the display, DisplayCore.md), RAP is sent INITIALIZE with validation method A and must answer
//     success, the secure-display TA is sent QUERY_TA (status pre-set to a generic failure) and must answer success with 0xAB.
//     A TA command is answered when the PSP returns Ok or a non-zero response status (a warning on bare metal, FirmwarePspSmu.md 6.4);
//     the TA's own status decides. The CPU writes the shared buffer, the HDP is flushed before the INVOKE_CMD and invalidated after it.
//   - the RAS TA itself is not started by the loader: its init flags go into the shared buffer before LOAD_TA, which the loader's TA
//     path (which zeroes the buffer and loads) cannot do. The device starts it right after the loader through FirmwarePspSmu's
//     AmdFwRasTa (decision D57). The XGMI TA belongs to the hive code on bare metal (7.2 step 13); this driver binds no VF.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwTrustedApps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Vbios.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

// AtomBios.md 7.5 firmware capability bits.
inline constexpr uint32_t kFirmwareCapSramEcc = 1u << 9;
inline constexpr uint32_t kFirmwareCapDynamicBootConfig = 1u << 17;
// AMDGPU_VRAM_TYPE_HBM (the uapi number the RAS TA's init flags carry).
inline constexpr uint8_t kRasVramTypeHbm = 6;
inline constexpr uint8_t kRasVramTypeDdr4 = 8;

struct Gfx9RasConfig {
  bool enabled = false;              // RAS is used: a RAS chip of 9.8 with ECC reported by the VBIOS
  bool umc = false;                  // memory ECC (umc_info)
  bool sram = false;                 // SRAM ECC (firmware capability bit 9)
  bool dynamic_boot_config = false;  // the GECC step of the RAS TA bring-up runs
  amd_fw::GeccPolicy gecc;
  amd_fw::RasInitFlags flags;
};

// `vbios` is null when no image was read; `ecc` is null when the image has no readable umc_info. Without an image no ECC is known and
// RAS stays off.
Gfx9RasConfig gfx9_ras_config(Chip chip, const VbiosFacts* vbios, const amd_atom::AtomEccInfo* ecc);

// What start_loader_ta saw (tests and the report).
enum class TaStart : uint8_t {
  kStarted,
  kNotHere,          // the RAS TA (started by the device, D57) or the XGMI TA (hive code / VF only): refused, the loader unloads it
  kNoSharedBuffer,   // the shared buffer is smaller than the TA's layout
  kPspFailed,        // INVOKE_CMD not answered (a timeout, a dead ring)
  kTaStatus,         // the TA answered with a failure status
  kNoAnswer,         // secure display: success but not the 0xAB query answer
};
const char* ta_start_name(TaStart result);

// FirmwarePspSmu.md 8.9: the TA's own initialisation on the session the loader just loaded.
[[nodiscard]] TaStart start_loader_ta(amd_fw::AmdFwPsp& psp, amd_fw::IAmdFwDevice& device, amd_fw::TaImage ta, uint32_t session,
                                      ByteView shared);

}  // namespace hardware::amd_gfx9
