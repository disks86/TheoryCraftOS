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

// Host tests only: a model of the A612 RGMU as KGSL drives it, written from docs/Hardware/Qualcomm/AdrenoGmu.md section 15.12 ("RGMU under KGSL")
// and not from the driver. It sits on the GMU and GPU register models of a test (GMU register numbers in the GPU numbering, offset like the
// unit's `gmu` window).
//
// - The core (PCC) runs when RGMU_CX_PCC_CTRL goes from 0 to 1. `init_us` later it sets PCC_INIT_RESULT bit 0 and puts `version` in GENERAL_0,
//   but only if it was started properly: GENERAL_7 = 1, a non-empty ITCM (the first dword written), the interrupt enables and the fence range
//   of steps 3 and 4 written; otherwise it records a violation and never reports init. Writing 0 halts it and clears the init result.
// - GLM_HW_CRC_DISABLE = 1 (BCL off) is acknowledged in GLM_SLEEP_STATUS bit 1 after `bcl_ack_us` (never when `bcl_stuck`); 0 clears it.
// - GBIF_HALT bit 1 is acknowledged in GBIF_HALT_ACK bit 1 at once (never when `gbif_stuck`).
// - GX: SPTPRAC_PWR_CLK_STATUS bit 6 is set (GX off) `gx_off_us` after the core was halted or BCL was turned off with IFPC on (the firmware
//   collapses GX itself), unless `gx_stuck`.
// - raise_error(bits) sets GMU2HOST_INTR_INFO bits (31:24 are RGMU error messages); GMU2HOST_INTR_CLR clears them.
// Assumptions of this model: the poll intervals of the driver are free (the document gives none); GX power-off timing is a parameter.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoGmuRgmu {
 public:
  static constexpr uint32_t kItcmStart = 0x1b400, kGeneral0 = 0x1f9c5, kGeneral7 = 0x1f9cc;
  static constexpr uint32_t kIntrGenEn = 0x1f80f, kPccCtrl = 0x1f838, kPccInitResult = 0x1f839;
  static constexpr uint32_t kHost2GmuEn2 = 0x1f999, kHost2GmuEn3 = 0x1f99a, kAoInterruptEn = 0x23b03;
  static constexpr uint32_t kFenceRange0 = 0x23b11, kFenceCtrl = 0x23b10;
  static constexpr uint32_t kGlmSleepCtrl = 0x23b80, kGlmSleepStatus = 0x23b81, kGlmHwCrcDisable = 0x23b82;
  static constexpr uint32_t kGmu2HostInfo = 0x1f992, kGmu2HostClr = 0x1f991, kSptpracStatus = 0x1f8d0, kInterFrameCtrl = 0x1f8c0;
  static constexpr uint32_t kGbifHalt = 0x3c45, kGbifHaltAck = 0x3c46;

  uint32_t version = 0x01020304;
  uint64_t init_us = 500, bcl_ack_us = 50, gx_off_us = 1000;
  bool never_init = false, bcl_stuck = false, gbif_stuck = false, gx_stuck = false;
  uint32_t starts = 0, halts = 0;
  bool running = false;
  std::vector<std::string> violations;

  FakeAdrenoGmuRgmu(RegisterModel& gmu, RegisterModel& gpu, uint64_t gmu_offset, FakeDriverTime& time)
      : gmu_(gmu), gpu_(gpu), gmu_offset_(gmu_offset), time_(time) {
    gmu_.define(byte(kGmu2HostClr)).clears(byte(kGmu2HostInfo));
    gmu_.define(byte(kItcmStart)).on_write([this](uint64_t) { itcm_loaded_ = true; });
    gmu_.define(byte(kPccCtrl)).on_write([this](uint64_t value) { on_pcc(static_cast<uint32_t>(value)); });
    gmu_.define(byte(kGlmHwCrcDisable)).on_write([this](uint64_t value) { on_bcl(static_cast<uint32_t>(value)); });
    gpu_.define(byte_gpu(kGbifHalt)).on_write([this](uint64_t value) {
      if (!gbif_stuck) gpu_.poke(byte_gpu(kGbifHaltAck), value & 2);
    });
    gmu_.poke(byte(kSptpracStatus), 0);   // GX on
  }

  uint64_t byte(uint32_t reg) const { return uint64_t{reg} * 4 - gmu_offset_; }
  static uint64_t byte_gpu(uint32_t reg) { return uint64_t{reg} * 4; }
  void raise_error(uint32_t bits) { gmu_.poke_bits(byte(kGmu2HostInfo), bits); }
  bool gx_off() const { return (gmu_.peek(byte(kSptpracStatus)) & (1u << 6)) != 0; }

 private:
  void on_pcc(uint32_t value) {
    const bool run = value & 1;
    if (run && !running) {
      running = true;
      ++starts;
      ++epoch_;
      bool ok = true;
      if (gmu_.peek(byte(kGeneral7)) != 1) ok = false, violations.push_back("started without retention (GENERAL_7)");
      if (!itcm_loaded_) ok = false, violations.push_back("started with an empty ITCM");
      if (gmu_.peek(byte(kIntrGenEn)) != 0x20060 || gmu_.peek(byte(kHost2GmuEn2)) != 0x00ff0000 || gmu_.peek(byte(kHost2GmuEn3)) != 0xff000000 ||
          gmu_.peek(byte(kAoInterruptEn)) != 0x8)
        ok = false, violations.push_back("started before the interrupt enables");
      if (gmu_.peek(byte(kFenceRange0)) != 0x80a008a0) ok = false, violations.push_back("started before the fence range");
      if (ok && !never_init) {
        const uint32_t epoch = epoch_;
        time_.at(init_us, [this, epoch] {
          if (!running || epoch != epoch_) return;
          gmu_.poke(byte(kGeneral0), version);
          gmu_.poke_bits(byte(kPccInitResult), 1);
        });
      }
      gmu_.poke(byte(kSptpracStatus), 0);
    } else if (!run && running) {
      running = false;
      ++halts;
      gmu_.poke(byte(kPccInitResult), 0);
    } else if (!run) {
      gmu_.poke(byte(kPccInitResult), 0);
    }
  }
  void on_bcl(uint32_t value) {
    if (value & 1) {
      if (!bcl_stuck) time_.at(bcl_ack_us, [this] { gmu_.poke_bits(byte(kGlmSleepStatus), 2); });
      if ((gmu_.peek(byte(kInterFrameCtrl)) & 1) && !gx_stuck) time_.at(gx_off_us, [this] { gmu_.poke_bits(byte(kSptpracStatus), 1u << 6); });
    } else {
      gmu_.poke_bits(byte(kGlmSleepStatus), 0, 2);
    }
  }

  RegisterModel& gmu_;
  RegisterModel& gpu_;
  uint64_t gmu_offset_;
  FakeDriverTime& time_;
  bool itcm_loaded_ = false;
  uint32_t epoch_ = 0;
};

}  // namespace drivertest
