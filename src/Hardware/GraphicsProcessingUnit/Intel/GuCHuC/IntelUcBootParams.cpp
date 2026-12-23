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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t kPage = 4096;
constexpr uint32_t kUnit4k = 4 * 1024;
constexpr uint32_t kUnit1m = 1024 * 1024;

// The field value (units minus one) for `bytes` in `unit`, if it is a whole number of units that fits `bits` bits.
bool section_field(uint32_t bytes, uint32_t unit, uint32_t bits, uint32_t* field) {
  if (bytes == 0 || bytes % unit != 0) [[unlikely]] return false;
  const uint32_t units = bytes / unit;
  if (units > (1u << bits)) [[unlikely]] return false;
  *field = units - 1;
  return true;
}
}  // namespace

bool uc_uses_main_gamctrl_queues(const UcPlatform& p) {
  if (uc_gt_ip(p) < 3500) return false;
  if (p.media_gt && p.media_ip / 100 == 35) return p.gmd_sub_ip_flag == 0;   // 0: Xe3p, uses the queues; 1 (or unknown): still Xe3
  return true;
}

bool uc_log_params(uint32_t ggtt, const UcLogSections& s, uint32_t* out) {
  if ((ggtt & (kPage - 1)) != 0) [[unlikely]] return false;
  uint32_t word = kLogValid | kLogNotifyOnHalfFull | ((ggtt >> kLogPageShift) << kLogPageShift);
  // The crash and event sections share one unit: 1 MiB only if both are whole MiB and fit, else 4 KiB.
  uint32_t crash = 0, event = 0, capture = 0;
  if (section_field(s.crash_bytes, kUnit1m, kLogCrashBits, &crash) && section_field(s.event_bytes, kUnit1m, kLogEventBits, &event)) {
    word |= kLogUnitMib;
  } else if (!section_field(s.crash_bytes, kUnit4k, kLogCrashBits, &crash) || !section_field(s.event_bytes, kUnit4k, kLogEventBits, &event)) [[unlikely]] {
    return false;
  }
  if (section_field(s.capture_bytes, kUnit1m, kLogCaptureBits, &capture)) {
    word |= kLogCaptureUnitMib;
  } else if (!section_field(s.capture_bytes, kUnit4k, kLogCaptureBits, &capture)) [[unlikely]] {
    return false;
  }
  word |= (crash << kLogCrashShift) | (event << kLogEventShift) | (capture << kLogCaptureShift);
  *out = word;
  return true;
}

uint32_t uc_workaround_flags(const UcPlatform& p, const UcVersion& guc_release) {
  uint32_t wa = 0;
  // (GAM_CREDITS, RCS_RESET_BEFORE_RC6 and RENDER_RST_RC6_EXIT are defined but set by no current driver: never set.)
  if (uc_wa_22011391025(p) || (p.compute_engines != 0 && p.graphics_ip >= 1270)) wa |= kWaDualQueue;
  if (p.graphics_ip < 1270) wa |= kWaPreParser;
  if (uc_wa_22012727170(p)) wa |= kWaContextIsolation;
  // RCS_CCS_SWITCHOUT: only i915 sets it, on graphics 12.70..12.74, which xe drives: not set (status file).
  if (uc_wa_14014475959(p)) wa |= kWaHoldCcsSwitchout;
  if (uc_wa_22012773006(p)) wa |= kWaPollcs;
  if (uc_wa_18020744125(p) && !p.has_render) wa |= kWaRcsRegsInCcsRegsList;
  // TSC check: xe's workaround rows where xe drives the platform; i915's "any GuC 70.7.0 or later" below that.
  if (uc_follows_i915(p) ? uc_version_at_least(guc_release, 70, 7) : uc_wa_14018913170(p)) wa |= kWaEnableTscCheckOnRc6;
  if (uc_wa_16023683509(p)) wa |= kWaSaveRestoreMcfgRegAtMc6;
  return wa;
}

uint32_t uc_feature_flags(const UcPlatform& p, const UcVersion& guc_release, const UcBootOptions& o) {
  uint32_t feature = kFeatureEnableLiteRestore;   // (xe always sets it)
  if (o.slpc) feature |= kFeatureEnableSlpc;
  if (o.pxp_ctl) feature |= kFeatureEnableGucPxpCtl;
  if (o.psmi_logging) feature |= kFeatureEnablePsmiLogging;
  if (uc_uses_main_gamctrl_queues(p)) feature |= kFeatureMainGamctrlQueues;
  if (o.disable_scheduler) feature |= kFeatureDisableScheduler;
  if (o.l2flush_opt) feature |= kFeatureEnableL2flushOpt;
  if (!o.multi_queue && !uc_version_at_least(guc_release, 70, 66)) feature |= kFeatureDisableMultiQueue;
  return feature;
}

uint32_t uc_debug_flags(const UcBootOptions& o) {
  uint32_t debug = 0;
  if (o.log_level <= 1) {
    debug |= kDebugLogDisabled;
  } else {
    const uint32_t verbosity = o.log_level - 2u;
    debug |= (verbosity > 3 ? 3u : verbosity) & kDebugVerbosityMask;
  }
  if (o.profile) debug |= kDebugProfileEnabled;
  return debug;   // (log destination 0)
}

UcBootParamError uc_build_boot_params(const UcPlatform& platform, const UcVersion& guc_release, const UcBootOptions& o,
                                      uint32_t (&out)[kBootParamCount]) {
  for (uint32_t& word : out) word = 0;
  if (o.log_ggtt != 0) {
    if (o.log_ggtt < 4096 || o.log_ggtt >= kGucGgttTop || uint64_t{o.log_ggtt} + o.log.total() > kGucGgttTop) [[unlikely]] return UcBootParamError::LogAddress;
    if (!uc_log_params(o.log_ggtt, o.log, &out[kParamLog])) [[unlikely]] return UcBootParamError::LogSize;
  }
  if (!o.minimal) {
    out[kParamWa] = uc_workaround_flags(platform, guc_release);
    out[kParamFeature] = uc_feature_flags(platform, guc_release, o);
  }
  out[kParamDebug] = uc_debug_flags(o);
  if (o.ads_ggtt == 0 || (o.ads_ggtt & (kPage - 1)) != 0 || o.ads_ggtt >= kGucGgttTop) [[unlikely]] return UcBootParamError::AdsAddress;
  out[kParamAds] = (o.ads_ggtt >> 12) << 1;   // bits 21:1 (a page number below 0xFEE00 fits 20 bits)
  out[kParamDevid] = uc_device_identity(platform);
  return UcBootParamError::None;
}

}  // namespace hardware::intel_uc
