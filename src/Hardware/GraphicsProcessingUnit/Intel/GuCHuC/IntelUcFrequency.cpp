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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t kRpControlModeMask = 3u << 9;
constexpr uint32_t kRpControlSoftware = 2u << 9;
constexpr uint32_t kRpnswreqShift = 23;
constexpr uint32_t kRpnswreqMask = 0x1FFu << kRpnswreqShift;
constexpr uint32_t kFieldMask9 = 0x1FF;
constexpr uint32_t kCapMediaMhz = 800, kCapPrimaryMhz = 2133;

constexpr bool uses_mtl_registers(const UcPlatform& p) { return p.graphics_ip >= 1270; }

}  // namespace

bool uc_read_fused_frequencies(driver::IRegisterSpace& gt, const UcPlatform& p, UcFusedFrequencies* out) {
  UcFusedFrequencies f;
  if (uses_mtl_registers(p)) {
    const uint32_t cap = gt.read32(p.media_gt ? freq_reg::kMtlMediapStateCap : freq_reg::kMtlRpStateCap);
    f.rp0_mhz = uc_ratio_to_mhz(cap & kFieldMask9);
    f.rpn_mhz = uc_ratio_to_mhz(cap >> 16 & kFieldMask9);
    f.rpe_mhz = uc_ratio_to_mhz(gt.read32(p.media_gt ? freq_reg::kMtlMpe : freq_reg::kMtlGtRpe) & kFieldMask9);
    f.rpa_mhz = uc_ratio_to_mhz(gt.read32(p.media_gt ? freq_reg::kMtlMpa : freq_reg::kMtlGtRpa) & kFieldMask9);
  } else {
    // Tiger Lake .. DG2 (and PVC with its own RP_STATE_CAP); 50 MHz units. The document gives no registers for Gen9 and Gen11.
    if (p.graphics_ip < 1200) [[unlikely]] return false;
    const uint32_t cap = gt.read32(p.platform == UcPlatformId::Pvc ? freq_reg::kPvcRpStateCap : freq_reg::kRpStateCap);
    f.rp0_mhz = (cap & 0xFF) * 50;
    f.rp1_mhz = (cap >> 8 & 0xFF) * 50;
    f.rpn_mhz = (cap >> 16 & 0xFF) * 50;
    const uint32_t info = gt.read32(freq_reg::kFreqInfoRec);
    f.rpe_mhz = (info >> 8 & 0xFF) * 50;
    f.rpa_mhz = (info >> 16 & 0xFFFF) * 50;
  }
  *out = f;
  return true;
}

uint32_t uc_actual_frequency_mhz(driver::IRegisterSpace& gt, const UcPlatform& p) {
  if (uses_mtl_registers(p)) return uc_ratio_to_mhz(gt.read32(freq_reg::kMtlMirrorTargetWp1) & kFieldMask9);
  return uc_ratio_to_mhz(gt.read32(freq_reg::kGtPerfStatus) >> 11 & kFieldMask9);
}

uint32_t uc_frequency_cap_mhz(const UcPlatform& p, const UcFusedFrequencies& fused) {
  if (!uc_wa_22019338487(p)) return fused.rp0_mhz;
  const uint32_t limit = p.media_gt ? kCapMediaMhz : kCapPrimaryMhz;
  return fused.rp0_mhz < limit ? fused.rp0_mhz : limit;
}

void uc_request_frequency(driver::IRegisterSpace& gt, driver::ITimeSource& time, uint32_t mhz) {
  uint32_t ratio = uc_mhz_to_ratio(mhz);
  ratio = ratio > kFieldMask9 ? kFieldMask9 : ratio;
  gt.update32(freq_reg::kRpControl, kRpControlModeMask, kRpControlSoftware);
  gt.update32(freq_reg::kRpnswreq, kRpnswreqMask, ratio << kRpnswreqShift);
  time.delay_us(kRpRequestSettleUs);
  gt.update32(freq_reg::kRpControl, kRpControlModeMask, 0);
}

UcBootResult uc_boot_guc(UcLoader& loader, IUcForcewake& forcewake, driver::IRegisterSpace& gt, driver::ITimeSource& time,
                         const UcPlatform& p, const UcFusedFrequencies* fused, const UcUpload* huc, const UcUpload& guc,
                         const uint32_t (&params)[kBootParamCount]) {
  UcBootResult result;
  UcForcewakeHold hold(forcewake);
  if (!hold.held()) [[unlikely]] {
    result.forcewake_timeout = true;
    result.failed_step = UcBootStep::Forcewake;
    return result;
  }
  // Booting at the lowest frequency is slow: raise the request first (7.4, 15.1).
  if (fused && fused->rp0_mhz) uc_request_frequency(gt, time, uc_load_frequency_mhz(p, *fused));
  result.error = loader.reset_guc();
  if (result.error != UcLoadError::None) [[unlikely]] {
    result.failed_step = UcBootStep::Reset;
    return result;
  }
  if (huc) {
    result.error = loader.upload_huc(*huc);
    if (result.error != UcLoadError::None) [[unlikely]] {
      result.failed_step = UcBootStep::HucUpload;
      return result;
    }
  }
  result.error = loader.load_guc(guc, params, &result.status);
  if (result.error != UcLoadError::None) [[unlikely]] result.failed_step = UcBootStep::GucLoad;
  return result;
}

}  // namespace hardware::intel_uc
