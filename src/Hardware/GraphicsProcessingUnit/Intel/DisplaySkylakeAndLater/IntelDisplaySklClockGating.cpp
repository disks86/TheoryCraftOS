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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {

void IntelDisplaySklClockGating::init() {
  using W = Workaround;
  const Platform p = info_.platform;
  const bool skl = is_skylake_class(p);
  const bool lp9 = p == Platform::Broxton || p == Platform::GeminiLake;
  if (skl || lp9) {
    r_.set_bits32(reg::kChickenPar11, reg::kSklEdpPsrFixRdwrap.mask());   // Wa #828
    r_.set_bits32(reg::kGen8ChickenDcpr1, reg::kMaskWakemem.mask());
    r_.set_bits32(reg::kDispArbCtl, reg::kDispFbcMemoryWake.mask());       // Wa #0859
  }
  if (workaround_applies(info_, pch_, W::Wa0390)) r_.set_bits32(reg::kChickenPar11, reg::kSklDeCompressedHashMode.mask());
  if (workaround_applies(info_, pch_, W::Wa0562)) r_.set_bits32(reg::kDispArbCtl, reg::kDispFbcWmDis.mask());
  if (workaround_applies(info_, pch_, W::Wa1142)) {
    r_.set_bits32(reg::kChickenPar11, kKblArbFillSpare22);
    r_.update32(reg::kChickenMisc2, kKblArbFillSpare14 | kKblArbFillSpare13, kKblArbFillSpare14);
  }
  if (lp9) r_.set_bits32(reg::kGen9ClkgateDis0, reg::kPwm1GatingDis.mask() | reg::kPwm2GatingDis.mask());
  if (p == Platform::Broxton) r_.write32(reg::kRmTimeout, kRmTimeoutBroxtonUs);   // MMIO_TIMEOUT_US(950): the value in the low bits
  if (workaround_applies(info_, pch_, W::Wa1181)) r_.set_bits32(reg::kSouthDspclkGateD, reg::kCnpPwmCgeGatingDisable.mask());
  if (workaround_applies(info_, pch_, W::Wa14010480278)) r_.set_bits32(reg::kGen9ClkgateDis0, reg::kDarbfGatingDis.mask());
  if (workaround_applies(info_, pch_, W::Wa14010594013)) r_.set_bits32(reg::kGen8ChickenDcpr1, reg::kIclDelayPmrsp.mask());
  if (workaround_applies(info_, pch_, W::Wa14013723622)) r_.clear_bits32(reg::kClkreqPolicy, reg::kClkreqPolicyMemUpOvrd.mask());
  if (workaround_applies(info_, pch_, W::Wa22011091694)) r_.set_bits32(reg::kGen9ClkgateDis5, reg::kDpceGatingDis.mask());
  if (p == Platform::AlderLakeP) r_.clear_bits32(reg::kGen8ChickenDcpr1, reg::kDdiClockRegAccess.mask());
  if (workaround_applies(info_, pch_, W::Wa22021451799)) r_.set_bits32(reg::kGen9ClkgateDis0, reg::kDmgGatingDis.mask());
}

void IntelDisplaySklClockGating::pipe_chicken_bits(uint32_t* set, uint32_t* clear) const {
  uint32_t s = 0, c = 0;
  if (info_.version >= 11) {
    s |= reg::kPerPixelAlphaBypassEn.mask() | reg::kPixelRoundingTruncFbPassthru.mask();   // #1153, Wa_1605353570
    if (info_.platform == Platform::Dg2) {
      c |= reg::kUnderrunRecoveryEnableDg2.mask();            // the opposite meaning: clearing disables recovery
      s |= reg::kDg2RenderCcstag43En.mask();                  // Wa_14010547955
    } else if (info_.version >= 13 && info_.version <= 29) {
      s |= reg::kUnderrunRecoveryDisableAdlp.mask();          // recovery must not be used on 13-29 (15.6)
    }
  }
  *set = s;
  *clear = c;
}

void IntelDisplaySklClockGating::pipe_chicken(uint8_t pipe) {
  if (info_.version < 11 || !info_.has_pipe(pipe)) return;
  uint32_t set = 0, clear = 0;
  pipe_chicken_bits(&set, &clear);
  r_.update32(reg::PipeChicken(pipe), set | clear, set);
}

void IntelDisplaySklClockGating::pre_plane_update(uint8_t pipe, bool scaler_in_use, bool hdr_with_cursor) {
  if (info_.version != 11 || !info_.has_pipe(pipe)) return;
  const uint32_t want = (scaler_in_use ? reg::kDpfrGatingDis.mask() : 0u) | (hdr_with_cursor ? reg::kCursorGatingDis.mask() : 0u);
  const uint32_t add = want & ~dynamic_[pipe];
  if (add == 0) return;
  r_.set_bits32(reg::ClkgateDisPsl(pipe), add);
  dynamic_[pipe] |= add;
}

void IntelDisplaySklClockGating::post_plane_update(uint8_t pipe, bool scaler_in_use, bool hdr_with_cursor) {
  if (info_.version != 11 || !info_.has_pipe(pipe)) return;
  const uint32_t want = (scaler_in_use ? reg::kDpfrGatingDis.mask() : 0u) | (hdr_with_cursor ? reg::kCursorGatingDis.mask() : 0u);
  const uint32_t drop = dynamic_[pipe] & ~want;
  if (drop == 0) return;
  r_.clear_bits32(reg::ClkgateDisPsl(pipe), drop);
  dynamic_[pipe] &= ~drop;
}

bool IntelDisplaySklClockGating::gmbus_gating_workaround() const {
  if (!workaround_applies(info_, pch_, Workaround::Wa0868)) return false;
  return info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake || pch_ == PchType::Spt || pch_ == PchType::Cnp;
}

void IntelDisplaySklClockGating::gmbus_transfer(bool active) {
  if (!gmbus_gating_workaround()) return;
  if (info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake) {
    r_.update32(reg::kGen9ClkgateDis4, reg::kBxtGmbusGatingDis.mask(), active ? reg::kBxtGmbusGatingDis.mask() : 0u);
  } else {
    r_.update32(reg::kSouthDspclkGateD, reg::kPchGmbusunitClockGateDisable.mask(), active ? reg::kPchGmbusunitClockGateDisable.mask() : 0u);
  }
}

}  // namespace hardware::intel_display_skl
