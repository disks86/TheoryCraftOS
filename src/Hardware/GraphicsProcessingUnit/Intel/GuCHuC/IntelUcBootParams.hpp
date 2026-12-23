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

// The GuC boot parameter block (docs/Hardware/Intel/GuCHuC.md 7.3): fourteen words written to SOFT_SCRATCH(1..14) before every upload, of
// which the first six are defined. Built from the platform, the firmware's version and what the driver wants turned on; the workaround word
// follows the "Set when" column of 7.3 with the applicability of 16.2.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kBootParamCount = 14;
inline constexpr uint32_t kParamLog = 0, kParamWa = 1, kParamFeature = 2, kParamDebug = 3, kParamAds = 4, kParamDevid = 5;

// LOG_PARAMS (word 0)
inline constexpr uint32_t kLogValid = 1u << 0;
inline constexpr uint32_t kLogNotifyOnHalfFull = 1u << 1;
inline constexpr uint32_t kLogCaptureUnitMib = 1u << 2;
inline constexpr uint32_t kLogUnitMib = 1u << 3;
inline constexpr uint32_t kLogCrashShift = 4, kLogCrashBits = 2;
inline constexpr uint32_t kLogEventShift = 6, kLogEventBits = 4;
inline constexpr uint32_t kLogCaptureShift = 10, kLogCaptureBits = 2;
inline constexpr uint32_t kLogPageShift = 12;

// WA (word 1)
inline constexpr uint32_t kWaGamCredits = 1u << 10;
inline constexpr uint32_t kWaDualQueue = 1u << 11;
inline constexpr uint32_t kWaRcsResetBeforeRc6 = 1u << 13;
inline constexpr uint32_t kWaPreParser = 1u << 14;
inline constexpr uint32_t kWaContextIsolation = 1u << 15;
inline constexpr uint32_t kWaRcsCcsSwitchout = 1u << 16;
inline constexpr uint32_t kWaHoldCcsSwitchout = 1u << 17;
inline constexpr uint32_t kWaPollcs = 1u << 18;
inline constexpr uint32_t kWaRenderRstRc6Exit = 1u << 19;
inline constexpr uint32_t kWaRcsRegsInCcsRegsList = 1u << 21;
inline constexpr uint32_t kWaEnableTscCheckOnRc6 = 1u << 22;
inline constexpr uint32_t kWaSaveRestoreMcfgRegAtMc6 = 1u << 25;

// FEATURE (word 2)
inline constexpr uint32_t kFeatureEnableGucPxpCtl = 1u << 1;
inline constexpr uint32_t kFeatureEnableSlpc = 1u << 2;
inline constexpr uint32_t kFeatureEnableLiteRestore = 1u << 4;
inline constexpr uint32_t kFeatureEnablePsmiLogging = 1u << 7;
inline constexpr uint32_t kFeatureMainGamctrlQueues = 1u << 9;
inline constexpr uint32_t kFeatureDisableScheduler = 1u << 14;
inline constexpr uint32_t kFeatureEnableL2flushOpt = 1u << 15;
inline constexpr uint32_t kFeatureDisableMultiQueue = 1u << 24;

// DEBUG (word 3)
inline constexpr uint32_t kDebugVerbosityMask = 0x3;
inline constexpr uint32_t kDebugDestinationShift = 4;
inline constexpr uint32_t kDebugLogDisabled = 1u << 6;
inline constexpr uint32_t kDebugProfileEnabled = 1u << 7;

// The three sections of the log buffer (8.10), in bytes.
struct UcLogSections {
  uint32_t crash_bytes = 16 * 1024;
  uint32_t event_bytes = 64 * 1024;
  uint32_t capture_bytes = 1024 * 1024;
  uint32_t total() const { return 4096 + crash_bytes + event_bytes + capture_bytes; }
};

// What the driver asks for at this boot.
struct UcBootOptions {
  uint32_t log_ggtt = 0;          // GGTT address of the log buffer (page aligned); 0: no log buffer (LOG_PARAMS stays 0)
  UcLogSections log;
  uint32_t ads_ggtt = 0;          // GGTT address of the ADS (page aligned)
  uint8_t log_level = 0;          // 0 disabled, 1 non-verbose, 2..5 verbosity 0..3
  bool profile = false;
  bool minimal = false;           // the minimal load of 7.1 step 4: feature and workaround words 0
  bool slpc = true;
  bool pxp_ctl = false;           // i915: PXP platforms before Meteor Lake
  bool psmi_logging = false;
  bool disable_scheduler = false; // GuC loaded only to authenticate the HuC; the host uses execlists
  bool l2flush_opt = false;       // media GT of an L2-flush-optimised device
  bool multi_queue = true;        // false: multi-queue turned off (FEATURE bit 24 on firmware older than 70.66)
};

enum class UcBootParamError : uint8_t { None, LogSize, LogAddress, AdsAddress };

// Whether this GT uses the main GAM controller page-fault queues (7.1 step 6.2): IP 35.00 and later, except a media GT of media version 35
// whose GMD_ID sub-IP flag is not 0.
bool uc_uses_main_gamctrl_queues(const UcPlatform& platform);

// The LOG_PARAMS word for a log buffer at `ggtt` with these sections; false when a size cannot be expressed in the field widths of 7.3.
[[nodiscard]] bool uc_log_params(uint32_t ggtt, const UcLogSections& sections, uint32_t* out);
// The WA word (7.3) for the platform and the GuC release.
uint32_t uc_workaround_flags(const UcPlatform& platform, const UcVersion& guc_release);
// The FEATURE word.
uint32_t uc_feature_flags(const UcPlatform& platform, const UcVersion& guc_release, const UcBootOptions& options);
// The DEBUG word from the log level.
uint32_t uc_debug_flags(const UcBootOptions& options);

// The whole block.
[[nodiscard]] UcBootParamError uc_build_boot_params(const UcPlatform& platform, const UcVersion& guc_release, const UcBootOptions& options,
                                                     uint32_t (&out)[kBootParamCount]);

}  // namespace hardware::intel_uc
