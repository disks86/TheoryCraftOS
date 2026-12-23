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

// The GMU firmware start (docs/Hardware/Qualcomm/AdrenoGmu.md section 7.4, steps 1-14): FAL10 veto, TCM retention, RSC start, the firmware
// load, the boot configuration, the HFI queue-table address, the AHB fence range, the GMU chip id and log buffer, the GBIF CX settings, the
// power configuration, the core release with the 0xbabeface / 0x100 handshake, the legacy GX rail and SPTPRAC, and the HFI start.
//
// The unit always boots cold (section 7.2 step 7: the TCMs are rewritten at every boot, as KGSL does); the TCM retention write of step 2 is
// still made, because the document asks for it on every boot.
//
// Not locked: the GMU instance runs this from its resume path only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRpmh.hpp"

namespace hardware::adreno_gmu {

// Step 7: AHB_FENCE_RANGE_0 = enable | count << 18 | CP_CONTEXT_SWITCH_CNTL, count 0x28 on A6xx (KGSL's value, also the RGMU) and 0x32 on
// A7xx and A8xx: 0x80a008a0, 0x80c808a0, 0x80c808c0.
uint32_t ahb_fence_range(const ChipInfo& chip);
// Step 9: GENERAL_8 / PWR_COL_CP_MSG = (log address & 0xfffff000) | (log bytes / 4096 - 1).
constexpr uint32_t log_buffer_word(uint32_t gmu_address, uint32_t bytes) { return (gmu_address & 0xfffff000u) | (bytes / 4096 - 1); }

inline constexpr uint32_t kBootConfig = 0x2;
inline constexpr uint32_t kCm3Config = 0x4052;
inline constexpr uint64_t kHandshakePollUs = 100, kHandshakeTimeoutUs = 100'000;
inline constexpr uint64_t kHfiStartPollUs = 100, kHfiStartTimeoutUs = 10'000;

// KGSL's additions to the firmware start (AdrenoGmu.Hfi.md section 3). With `enabled` false the sequence is exactly Linux's (section 7.4).
enum class ThrottleCounters : uint8_t {
  None,
  Bcl,   // battery current limiting: XOCLK1..3 count 25 %, 58 % and 75 % throttling (every generation)
  Lm,    // limits management (A6xx only): XOCLK1..3 = 0x10, 0x15 (0x16 on the A650), 0x19 (0x0f on the A650)
};
struct KgslBootRegisters {
  bool enabled = false;
  // GENERAL_9 / PWR_COL_CP_RESP: the log write index AdrenoGmuRpmh::saved_log_write_index() kept at the last stop, so the log continues.
  uint32_t log_write_index = 0;
  // A8xx GENERAL_10: KGSL's GPU revision code (major 23:16, minor 15:8, patch 7:0; kgsl_gpu_revision() gives the document's correspondences),
  // written in the "rev" form. 0: the Linux GMU chip id.
  uint32_t gpu_revision = 0;
  // GENERAL_11 (0x1f9d0 on A6xx and A7xx, 0x1f9cb on A8xx): the GMU address of the virtual register bank (AdrenoGmuVrb); 0: none.
  uint32_t vrb_address = 0;
  bool lsr = false;               // A6xx with LSR: AO_INTERRUPT_EN = bit 1 (the AO line combines the IPC and doorbell interrupts)
  bool a660_variant = false;      // the A660 variant "shima": HFI_SFR_ADDR bits 31:28 = the high nibble of the patch level of `device_chip_id`
  uint32_t device_chip_id = 0;    // the chip id the device tree gave (for a660_variant)
  ThrottleCounters throttle = ThrottleCounters::None;
};
// KGSL's GPU revision code of the chips the document names (Hfi.md introduction): A830 gen8_0_0, A840 gen8_2_0, A810 gen8_3_0; 0 for any other
// chip. The patch variants (gen8_0_1, gen8_2_1) are told apart by KGSL's device-tree compatible, which the caller has to pass instead.
uint32_t kgsl_gpu_revision(const ChipInfo& chip);
// GENERAL_10 in KGSL's "rev" form: major 31:24, minor 23:16, patch 15:8.
constexpr uint32_t kgsl_revision_word(uint32_t revision) {
  return (((revision >> 16) & 0xff) << 24) | (((revision >> 8) & 0xff) << 16) | ((revision & 0xff) << 8);
}
// The GMU chip id register value for `chip` (section 7.4 step 9, with KGSL's forms when `kgsl.enabled`).
uint32_t boot_chip_id_word(const ChipInfo& chip, const KgslBootRegisters& kgsl);
// POWER_COUNTER_SELECT_0 bits 31:8 for the throttle counters (0 for None).
uint32_t throttle_counter_select(const ChipInfo& chip, ThrottleCounters throttle);
// RPMH_POWER_STATE written on A8xx before boot (KGSL), so the first idle check does not see a stale level.
inline constexpr uint32_t kKgslInitialPowerState = 0xf;

// Section 7.2 step 7: warm (TCM retention, no firmware load) or cold boot.
enum class GmuBootKind : uint8_t { Cold, Warm };
// The TCM-retention choice: A7xx/A8xx warm when CX_MISC_TCM_RET_CNTL reads 1 (cold without `cx_mem`), legacy (A630 family) warm when GENERAL_7
// reads 1, every other A6xx cold. `allow_warm` false (the default of the callers) always answers cold, which the document calls safe on every
// chip (KGSL never boots warm); the warm path is an optimisation that has not been tried on hardware (section 19).
GmuBootKind choose_boot_kind(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, bool allow_warm);

struct GmuStartInput {
  const ChipInfo* chip = nullptr;
  GmuBootKind boot = GmuBootKind::Cold;        // Warm skips the firmware load of step 4 (the TCMs kept the image)
  PowerControl power = PowerControl::Gmu;
  IdleLevel idle = IdleLevel::Active;
  const AdrenoGmuImage* image = nullptr;       // parsed (and revalidated) against buffers->layout()
  const AdrenoGmuBuffers* buffers = nullptr;   // allocated: hfi and log are required
  uint32_t top_gx_vote = 0;                    // legacy: the GX ARC vote of the highest GPU level
  KgslBootRegisters kgsl;
};

enum class GmuStartStep : uint8_t {
  None,
  Input,            // the input is incomplete, the chip has no GMU firmware (wrapper, RGMU), or a KGSL option does not apply (LM outside A6xx,
                    // the A660 variant on another chip)
  TcmRetention,     // A7xx without `cx_mem` (CX_MISC_TCM_RET_CNTL cannot be written)
  RscStart,
  Load,
  Handshake,        // CM3_FW_INIT_RESULT never showed the expected value
  LegacyGxRail,     // the BOOT_SLUMBER OOB was not acknowledged
  Sptprac,
  HfiStart,         // HFI_CTRL_STATUS bit 0 never set
};
const char* gmu_start_step_name(GmuStartStep step);

struct GmuStartReport {
  GmuStartStep failed = GmuStartStep::None;
  bool ok() const { return failed == GmuStartStep::None; }
  bool loaded = false;                 // step 4 ran (a cold boot)
  uint32_t core_version = 0;           // CORE_FW_VERSION (or the metadata's core version on A8xx with version capability)
  GmuBootHandshake handshake{0, 0};
  uint32_t last_init_result = 0;       // CM3_FW_INIT_RESULT at the end of the handshake poll
  GmuLoadStatus load = GmuLoadStatus::Ok;
  RpmhStatus rsc = RpmhStatus::Ok;
  OobStatus oob = OobStatus::Ok;
  bool sptprac_enabled = false;        // legacy chips at ACTIVE: the host now owns SPTPRAC (disable it before slumber)
  bool boot_slumber_held = false;      // legacy chips: the BOOT_SLUMBER request is set; the caller clears it after GPU init
};

// Runs section 7.4 for a GMU (HFI v1 or v2) chip. The RSC is marked started (so a later stop puts it to sleep) once the core was released,
// also when a later step fails: the caller's failure path then disables the `gmu` interrupt, stops the RSC and drops clocks and power, as
// section 7.2 describes.
[[nodiscard]] GmuStartReport start_gmu_firmware(AdrenoGmuRegisterMap& map, AdrenoGmuRpmh& rpmh, AdrenoGmuOob& oob, driver::ITimeSource& time,
                                                const GmuStartInput& input);

}  // namespace hardware::adreno_gmu
