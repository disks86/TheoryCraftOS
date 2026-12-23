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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

// --- 16.2 rows. Graphics ranges match the primary GT, media ranges the media GT (or the single GT of a platform without one).
bool uc_wa_1607983814(const UcPlatform& p) { return uc_graphics_in(p, 1200, 1210); }
bool uc_wa_16021333562(const UcPlatform& p) { return uc_graphics_in(p, 1200, 1274) || uc_media_in(p, 1300, 1300); }
bool uc_wa_18024947630(const UcPlatform& p) {
  return uc_graphics_in(p, 2001, 2001) || uc_graphics_in(p, 2004, 2004) || uc_media_in(p, 2000, 2000);
}
bool uc_wa_16022287689(const UcPlatform& p) { return uc_graphics_in(p, 2001, 2001) || uc_graphics_in(p, 2004, 2004); }
bool uc_wa_14022866841(const UcPlatform& p) {
  return uc_graphics_stepping_in(p, 3000, kSteppingA0, kSteppingB0) || uc_media_stepping_in(p, 3000, kSteppingA0, kSteppingB0);
}
bool uc_wa_13011645652(const UcPlatform& p) { return uc_graphics_in(p, 2004, 3005); }
bool uc_wa_14022293748(const UcPlatform& p) { return uc_graphics_in(p, 2001, 3005); }
bool uc_wa_22019794406(const UcPlatform& p) { return uc_graphics_in(p, 2001, 3005); }
bool uc_wa_16026508708(const UcPlatform& p) { return uc_graphics_in(p, 1200, 3005) || uc_media_in(p, 1300, 3002); }
bool uc_wa_16026007364(const UcPlatform& p) { return uc_media_in(p, 3000, 3000); }
bool uc_wa_14020001231(const UcPlatform& p) { return p.psmi_enabled && (uc_graphics_in(p, 2001, 2004) || uc_media_in(p, 2000, 3002)); }
bool uc_wa_22022079272(const UcPlatform& p) { return uc_media_in(p, 3503, 3503) || uc_graphics_in(p, 3510, 3511); }
bool uc_wa_16029897822(const UcPlatform& p) { return uc_media_in(p, 3500, 3500) || uc_graphics_in(p, 3510, 3510); }
bool uc_wa_16030224309(const UcPlatform& p) { return uc_graphics_in(p, 3510, 3510); }
bool uc_wa_16023105232(const UcPlatform& p) { return uc_graphics_in(p, 2001, 3005) || uc_media_in(p, 1301, 3002); }
bool uc_wa_14025941587(const UcPlatform& p) { return !p.virtual_function && (uc_graphics_in(p, 2001, 3511) || uc_media_in(p, 1301, 3503)); }
bool uc_wa_22019338487(const UcPlatform& p) {
  return uc_media_in(p, 2000, 2000) ||
         (!p.virtual_function && (uc_graphics_in(p, 2001, 2001) || uc_media_stepping_in(p, 3000, kSteppingA0, kSteppingB0)));
}
bool uc_wa_14022085890(const UcPlatform& p) { return p.platform == UcPlatformId::Battlemage && p.bmg_g21; }
bool uc_wa_14019159160(const UcPlatform& p) { return uc_graphics_in(p, 1270, 1274); }

// --- 16.3

namespace {

class KlvWriter {
 public:
  explicit KlvWriter(ArrayView<uint32_t> out) : out_(out) {}
  void add(uint16_t key, ArrayView<const uint32_t> values = ArrayView<const uint32_t>()) {
    if (values.size() + 1 > out_.size() - used_) [[unlikely]] {
      overflow_ = true;
      return;
    }
    out_[used_++] = klv_header(key, static_cast<uint16_t>(values.size()));
    for (const uint32_t value : values) out_[used_++] = value;
  }
  bool overflow() const { return overflow_; }
  uint32_t used() const { return used_; }

 private:
  ArrayView<uint32_t> out_;
  uint32_t used_ = 0;
  bool overflow_ = false;
};

}  // namespace

bool uc_build_workaround_klvs(const UcPlatform& p, const UcVersion& guc, const UcWaKlvOptions& options, ArrayView<uint32_t> out, uint32_t* dwords) {
  *dwords = 0;
  KlvWriter list(out);
  if (uc_wa_16021333562(p)) list.add(abi::kKlvWorkaroundKlvBlockInterruptsWhenMgsrBlocked);
  if (uc_wa_18024947630(p)) list.add(abi::kKlvWorkaroundKlvIdGamPfqShadowTailPolling);
  if (uc_wa_16022287689(p)) list.add(abi::kKlvWorkaroundKlvIdDisableMtpDuringAsyncCompute);
  if (uc_wa_14022866841(p)) list.add(abi::kKlvWaKlvWakePowerDomainsForOutboundMmio);
  if (uc_wa_13011645652(p)) {
    static constexpr uint32_t kRcsmValue[] = {0xC40};
    list.add(abi::kKlvWaKlvNpRdWriteToClearRcsmAtCgpLateRestore, ArrayView<const uint32_t>(kRcsmValue, 1));
  }
  if (uc_wa_14022293748(p) || uc_wa_22019794406(p)) list.add(abi::kKlvWorkaroundKlvIdBackToBackRcsEngineReset);
  if (uc_wa_16026508708(p) && uc_version_at_least(guc, 70, 44)) list.add(abi::kKlvWaKlvResetBbStackPtrOnVfSwitch);
  if (uc_wa_16026007364(p) && uc_version_at_least(guc, 70, 47)) {
    static constexpr uint32_t kMediaControl[] = {0x0, 0xF};
    list.add(abi::kKlvWaKlvRestoreUnsavedMediaControlReg, ArrayView<const uint32_t>(kMediaControl, 2));
  }
  if (uc_wa_14020001231(p)) list.add(abi::kKlvWorkaroundKlvDisablePsmiInterruptsAtC6EntryRestoreAtExit);
  if (uc_wa_14025515070(p) && uc_version_at_least(guc, 70, 53)) list.add(abi::kKlvWaKlvClrCsIndirectRingStateIfIdleAtCtxReg);
  if (uc_wa_22022079272(p) && uc_version_at_least(guc, 70, 62)) list.add(abi::kKlvWaKlvRemapRangedTlbInv);
  if (uc_wa_16029897822(p) && uc_version_at_least(guc, 70, 69) && p.platform != UcPlatformId::NovaLakeS) list.add(abi::kKlvWaKlvIgnoreMmioReadSemToken64);
  if (uc_wa_16030224309(p) && uc_version_at_least(guc, 70, 73)) list.add(abi::kKlvWaKlvIgnoreMultiqCtxCompleteWithPreemptInCsb);
  if (!p.media_gt && options.multi_queue_disabled && uc_version_at_least(guc, 70, 66)) {
    static constexpr uint32_t kDisable[] = {1};
    list.add(abi::kKlvFeatureKlvDisableMultiQueue, ArrayView<const uint32_t>(kDisable, 1));
  }
  if (list.overflow()) [[unlikely]] return false;
  *dwords = list.used();
  return true;
}

}  // namespace hardware::intel_uc
