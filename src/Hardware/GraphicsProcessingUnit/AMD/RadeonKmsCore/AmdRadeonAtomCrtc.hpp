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

// The CRTC command tables of the ATOM display path (docs/Hardware/AMD/RadeonKmsCore.md 12.5, 12.6 mode-set order and DPMS, 12.9;
// AtomBios.md 12.9): EnableCRTC, EnableCRTCMemReq, BlankCRTC (with the DCE8 VGA-control bit), EnableDispPowerGating,
// UpdateCRTC_DoubleBufferRegisters, SetCRTC_UsingDTDTiming, SetCRTC_Timing, SetCRTC_OverScan, EnableScaler, SelectCRTC_Source and
// EnableYUV, each with its argument form, and the CRTC sequences built from them (prepare, commit, DPMS, the timing step of a mode set).
// The PLL tables are AmdRadeonAtomPll; the encoder tables AmdRadeonAtomEncoder. The BIOS scratch "output lock" is
// AmdRadeonBiosScratch::output_lock, which the encoder prepare takes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScaling.hpp"

namespace hardware::amd_radeon {

// The CRTC timing of the adjusted mode (the crtc_* values: totals and positions in pixels and lines).
struct AtomCrtcTiming {
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0, hblank_end = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0, vblank_end = 0;
  bool nhsync = false, nvsync = false, csync = false, interlace = false, double_clock = false, double_scan = false;
};
// The susModeMiscInfo word: negative syncs, composite sync, interlace, double clock, and both replication bits for double scan.
uint16_t atom_mode_misc(const AtomCrtcTiming& timing);

struct AtomOverscan {
  uint32_t left = 0, right = 0, top = 0, bottom = 0;
};
// SetCRTC_Overscan's values (AtomBios.md 12.9): centring puts half the difference between the panel (`adjusted`) and the mode on each
// side; aspect scaling the borders that keep the mode's aspect ratio on the panel; anything else the underscan borders.
[[nodiscard]] bool atom_overscan(RmxType rmx, uint32_t mode_hdisplay, uint32_t mode_vdisplay, uint32_t adjusted_hdisplay,
                                 uint32_t adjusted_vdisplay, uint32_t hborder, uint32_t vborder, AtomOverscan* out);

// What SelectCRTC_Source is told: v1 the ATOM_DEVICE_*_INDEX, v2 and v3 the ASIC_INT_*_ENCODER_ID and the encoder mode, v3 the
// destination bits per colour code.
struct AtomCrtcSource {
  uint8_t device_index = 0;
  uint8_t encoder_id = 0;
  uint8_t encoder_mode = 0;
  uint8_t dst_bpc = 0;
  // v1 on chips before AVIVO (the r4xx ATOM path): the CRTC byte holds crtc << 2 for every encoder but the internal DAC1.
  bool legacy_crtc_shift = false;
};

class AmdRadeonAtomCrtc {
 public:
  AmdRadeonAtomCrtc(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip)
      : runner_(runner), access_(access), chip_(chip) {}

  // The single tables. A CRTC the chip does not have is BadArgument (nothing run).
  [[nodiscard]] AtomCall enable_crtc(uint32_t crtc, bool enable);
  // DCE3 up to before DCE6 only (else NotApplicable).
  [[nodiscard]] AtomCall enable_mem_req(uint32_t crtc, bool enable);
  // On DCE8 bit 0 of the CRTC's VGA control register is set around the call and the old value written back after it.
  [[nodiscard]] AtomCall blank(uint32_t crtc, bool blank);
  // DCE6 and later only: `gate` true power-gates the pipe.
  [[nodiscard]] AtomCall power_gate(uint32_t crtc, bool gate);
  // UpdateCRTC_DoubleBufferRegisters: true holds the double-buffered registers, false lets them latch.
  [[nodiscard]] AtomCall lock(uint32_t crtc, bool lock);
  [[nodiscard]] AtomCall set_dtd_timing(uint32_t crtc, const AtomCrtcTiming& timing, uint32_t hborder, uint32_t vborder);
  [[nodiscard]] AtomCall set_timing(uint32_t crtc, const AtomCrtcTiming& timing, uint32_t hborder, uint32_t vborder);
  [[nodiscard]] AtomCall set_overscan(uint32_t crtc, const AtomOverscan& overscan);
  // EnableScaler. `tv_standard` (ATOM_TV_*) is passed with the multi-tap mode only. Chips before AVIVO have one scaler, on CRTC 0
  // (NotApplicable for the others), and there an unscaled mode is sent as "centre".
  [[nodiscard]] AtomCall enable_scaler(uint32_t crtc, ScalerMode mode, uint8_t tv_standard);
  [[nodiscard]] AtomCall select_source(uint32_t crtc, const AtomCrtcSource& source);
  [[nodiscard]] AtomCall enable_yuv(uint32_t crtc, bool enable);

  // 12.6 DPMS. On: EnableCRTC, EnableCRTCMemReq where it exists, BlankCRTC off (the caller then reloads the LUT). Off: BlankCRTC on
  // (only when the CRTC was on), EnableCRTCMemReq off, EnableCRTC off. Each step runs even when an earlier one failed; the first
  // failure is returned.
  [[nodiscard]] AtomCall dpms(uint32_t crtc, bool on, bool was_on);
  // 12.6 step 1: power gating off on DCE6 and later, lock, DPMS off.
  [[nodiscard]] AtomCall prepare(uint32_t crtc, bool was_on);
  // 12.6 step 6: DPMS on, unlock.
  [[nodiscard]] AtomCall commit(uint32_t crtc);
  // 12.6 step 3: DCE4 and later SetCRTC_UsingDTDTiming; AVIVO before DCE4 SetCRTC_Timing for a TV or component output, else the DTD
  // table; before AVIVO (the r4xx ATOM path) SetCRTC_Timing and, on CRTC 0, also the DTD table.
  [[nodiscard]] AtomCall set_mode_timing(uint32_t crtc, const AtomCrtcTiming& timing, uint32_t hborder, uint32_t vborder, bool tv_or_cv);
  // 12.6 step 5 with 12.9's values: SetCRTC_OverScan, then EnableScaler.
  [[nodiscard]] AtomCall set_scaling(uint32_t crtc, const AtomOverscan& overscan, ScalerMode mode, uint8_t tv_standard);

  uint32_t crtc_count() const;

 private:
  [[nodiscard]] AtomCall crtc_enable_form(uint32_t table, uint32_t crtc, uint32_t value);
  bool valid(uint32_t crtc) const { return crtc < crtc_count(); }

  IAmdRadeonAtomRunner& runner_;
  AmdRadeonRegisterAccess& access_;
  const AmdRadeonChip& chip_;
};

}  // namespace hardware::amd_radeon
