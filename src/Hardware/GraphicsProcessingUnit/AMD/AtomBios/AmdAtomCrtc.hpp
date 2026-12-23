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

// The CRTC command tables of the legacy display path (docs/Hardware/AMD/AtomBios.md 12.9): SetCRTC_OverScan with the centring / aspect /
// border computation, EnableScaler, UpdateCRTC_DoubleBufferRegisters, EnableCRTC, BlankCRTC, EnableDispPowerGating, SetCRTC_UsingDTDTiming
// and SetCRTC_Timing. Each call checks that the table exists and returns the interpreter's error when the table fails.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// The CRTC-side timing of a mode (the adjusted mode's crtc_* values of a DRM-style driver).
struct AtomCrtcTiming {
  uint16_t hdisplay = 0, hblank_end = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vblank_end = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint8_t h_border = 0, v_border = 0;
  bool nhsync = false, nvsync = false, csync = false, interlace = false;
  bool doublescan = false;      // ATOM_DOUBLE_CLOCK_MODE
  bool pixel_double = false;    // ATOM_H_REPLICATIONBY2 | ATOM_V_REPLICATIONBY2 (SetCRTC_Timing only)
};

// The susModeMiscInfo word of a timing: negative syncs, composite sync, interlace, double scan; `replication` adds the H/V replication bits
// of a pixel-doubled mode (SetCRTC_Timing).
uint16_t crtc_misc(const AtomCrtcTiming& timing, bool replication);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Overscan

struct AtomOverscan {
  uint16_t right = 0, left = 0, bottom = 0, top = 0;
};
enum class AtomScaling : uint8_t { None, Center, Aspect, Full };
// 12.9: centring: (target - source) / 2 on each side; aspect scaling: the borders that keep the source's aspect ratio inside the target
// (left/right when the target is relatively wider, top/bottom when it is taller); otherwise (no scaling, full scaling) the mode's borders.
// `source` is the mode asked for, `target` the panel's native mode. Sizes that would be negative give 0.
AtomOverscan compute_overscan(AtomScaling scaling, const AtomCrtcTiming& source, const AtomCrtcTiming& target);

[[nodiscard]] AtomError set_crtc_overscan(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomOverscan& overscan,
                                          AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Simple CRTC tables

enum class AtomScaler : uint8_t { Disable = 0, Center = 1, Expansion = 2 };   // ATOM_SCALER_*
// EnableScaler: scaler = the CRTC.
[[nodiscard]] AtomError enable_scaler(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, AtomScaler mode,
                                      AtomRun* run = nullptr);
// UpdateCRTC_DoubleBufferRegisters: true locks the double-buffered CRTC registers, false releases them.
[[nodiscard]] AtomError lock_crtc_registers(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool lock,
                                            AtomRun* run = nullptr);
[[nodiscard]] AtomError enable_crtc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool enable, AtomRun* run = nullptr);
[[nodiscard]] AtomError blank_crtc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool blank, AtomRun* run = nullptr);

enum class AtomPowerGate : uint8_t { Disable = 0, Enable = 1, Init = 7 };   // ATOM_DISABLE, ATOM_ENABLE, ATOM_INIT
// EnableDispPowerGating: power-gate a display pipe; AtomPowerGate::Init once at driver load with no pipe (pipe 0).
[[nodiscard]] AtomError display_power_gating(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t pipe, AtomPowerGate action,
                                             AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Timings

// SetCRTC_UsingDTDTiming (49): H size = hdisplay - 2 x hborder; H blanking = hblank_end - hdisplay + 2 x hborder; H sync offset =
// hsync_start - hdisplay + hborder; H sync width = hsync_end - hsync_start; V likewise; the borders; misc without replication. BadArgument
// when a value does not fit its u16 field (a timing whose positions are out of order).
[[nodiscard]] AtomError set_crtc_dtd_timing(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& timing,
                                            AtomRun* run = nullptr);
// SetCRTC_Timing (39): totals and positions as they are (sync width = end - start), the misc word with replication, the borders as the four
// overscan bytes (BadArgument when a sync width is negative).
[[nodiscard]] AtomError set_crtc_timing(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& timing,
                                        AtomRun* run = nullptr);

// The DC form of setcrtc_usingdtdtiming 3 (12.17): H/V size = the addressable size, blanking = total - addressable (the borders inside the
// blanking, programmed separately through SetCRTC_OverScan), sync offset = sync start - addressable, + 1 on V for an interlaced mode (the
// hardware takes half a line off the second field), misc with the negative-sync and interlace bits and 0x100 for a horizontal count by two
// (`doublescan`); the border bytes and the encoder-mode byte stay 0. BadArgument when a value does not fit its u16 field.
[[nodiscard]] AtomError set_crtc_dtd_timing_dc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& timing,
                                               AtomRun* run = nullptr);

}  // namespace hardware::amd_atom
