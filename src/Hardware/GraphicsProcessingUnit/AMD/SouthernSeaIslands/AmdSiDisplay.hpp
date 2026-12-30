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

// The display engine of the GFX6 / GFX7 chips as far as the GPU driver proper touches it (docs/Hardware/AMD/SouthernSeaIslands.md
// section 12; DCE 6.0 / 6.4 on GFX6, DCE 8.x on GFX7; Hainan has none):
//   - the display half of the memory-controller stop of 7.4 step 3 / 10 / 11 (IAmdSiDisplayStop), in the order of
//     EvergreenNorthernIslands.md 12.4 that 7.4 refers to through DisplayCore.md's "MC stop": VGA state saved and the VGA renderer off,
//     every enabled CRTC blanked at a vertical blank under CRTC_UPDATE_LOCK, one frame waited, the surface and master update locks set;
//     resume undoes it in the opposite order and restores the VGA state; 7.4 step 11 clears VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL;
//   - the posting test of 7.1 step 2 (any CRTC with CRTC_MASTER_EN);
//   - the display interrupts of 14.2 / 14.3: vertical blank and line masks per CRTC, the page-flip enables, the HPD pads (enable with the
//     polarity that makes the next change interrupt, acknowledge, re-arm), the acknowledgements of sources 1-6, 8-18 and 42, counters.
// The 12.1 bandwidth programming (line buffer, DMIF, watermarks) is AmdSiDisplayBandwidth.
//
// The CRTC, DCP and D<n>VGA registers come from the DisplayCore unit's register map of the chip's DCE version (DisplayCore.RegistersDce.md);
// CRTC_UPDATE_LOCK, CRTC_MASTER_UPDATE_LOCK / _MODE and VGA_RENDER_CONTROL, which that map does not resolve for DCE 6 / 8, from
// EvergreenNorthernIslands.md 12.4 and AtomBios.md (status file, open gaps). The interrupt masks, status and HPD registers are the
// SouthernSeaIslands Registers companion's (AmdSiRegisters.hpp).
//
// Locking: stop() / resume() run in the host's thread (bring-up, reset, suspend) under the stop lock; the interrupt enables and the
// acknowledgements read-modify-write the same mask registers under the interrupt lock (handle_interrupt() runs in the engines' deferred
// work, never in the fast routine). The counters are atomics.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// Section 12: CRTC n's register block lies this many bytes after CRTC 0's (the CRTC0..5_REGISTER_OFFSET of the Registers companion, also
// the per-CRTC groups of the line-buffer, interrupt and page-flip registers there).
inline constexpr uint32_t kMaxCrtcs = 6;
inline constexpr uint32_t kCrtcBlockOffsets[kMaxCrtcs] = {0x0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00};
inline constexpr uint32_t kHpdPadCount = 6;
inline constexpr uint32_t kHpdPadStride = 0xC;   // DC_HPD1_* to DC_HPD6_* (Registers companion)

// Registers the DisplayCore map does not resolve for DCE 6 / 8 (byte offsets of CRTC 0; EvergreenNorthernIslands.md 12.4, AtomBios.md).
inline constexpr uint32_t kVgaRenderControl = 0x300;
inline constexpr driver::RegisterField kVgaRenderControl_VgaVstatusCntl{16, 2};
inline constexpr uint32_t kCrtcUpdateLock = 0x6ED4;          // bit 0
inline constexpr uint32_t kCrtcMasterUpdateLock = 0x6EF4;    // MASTER_UPDATE_LOCK bit 0 (DCE companion dword 0x1BBD)
inline constexpr uint32_t kCrtcMasterUpdateMode = 0x6EF8;    // MASTER_UPDATE_MODE bits 2:0 (dword 0x1BBE)
inline constexpr uint32_t kMasterUpdateModeMask = 0x7;

// The DisplayCore version of the chip's DCE (Unknown for Hainan).
amd_display::AmdDisplayVersion display_version(const ChipInfo& info);
// The DisplayCore identity of the chip (the version above and the SI / CI / KV family) for the DisplayCore classes.
amd_display::AmdDisplayIdentity display_identity(const ChipInfo& info);

// A driver::IRegisterSpace over AmdSiRegisterAccess for the DisplayCore classes: 32-bit accesses inside the register window (MM_INDEX beyond
// it, as AmdSiRegisterAccess does); other widths read all ones and drop the write.
class AmdSiRegisterWindow final : public driver::IRegisterSpace {
 public:
  explicit AmdSiRegisterWindow(AmdSiRegisterAccess& access) : access_(access) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return kRegisterWindowBytes; }

 private:
  AmdSiRegisterAccess& access_;
};

// Counters of the display interrupts handled (14.2).
struct DisplayInterruptCounts {
  uint64_t vblank[kMaxCrtcs] = {};
  uint64_t vline[kMaxCrtcs] = {};
  uint64_t pageflip[kMaxCrtcs] = {};
  uint64_t hotplug[kHpdPadCount] = {};
  uint64_t hotplug_rx[kHpdPadCount] = {};
};

class AmdSiDisplay final : public IAmdSiDisplayStop {
 public:
  AmdSiDisplay(AmdSiRegisterAccess& access, const ChipInfo& info);
  AmdSiDisplay(const AmdSiDisplay&) = delete;
  AmdSiDisplay& operator=(const AmdSiDisplay&) = delete;
  ~AmdSiDisplay() = default;

  // The chip has a display engine and every register the class needs was found in the DisplayCore map.
  bool ready() const { return ready_; }
  amd_display::AmdDisplayVersion version() const { return version_; }
  uint32_t crtc_count() const { return crtcs_; }
  // The DisplayCore register map of the chip's DCE (for the DisplayCore scan-out and interrupt classes).
  amd_display::AmdDisplayRegisterMap& registers() { return map_; }

  // 7.1 step 2: CRTC_CONTROL.CRTC_MASTER_EN of one CRTC / of any.
  [[nodiscard]] bool crtc_enabled(uint32_t crtc);
  [[nodiscard]] bool any_crtc_enabled();

  // --- IAmdSiDisplayStop (7.4 steps 3, 10, 11; 14.3). stop() is false only when the class is not ready (nothing is written then).
  [[nodiscard]] bool stop() override;
  void resume() override;
  void disable_vga_renderer() override;
  void mask_interrupts() override;
  // Between stop() and resume(); the CRTCs stop() found enabled (bit n = CRTC n) and those it blanked.
  bool stopped() const;
  uint32_t stopped_crtcs() const;
  uint32_t blanked_crtcs() const;
  // Waits that ran out during the last stop() / resume() (a vertical blank or frame that never came, an update that stayed pending). Not
  // fatal: the drivers carry on (EvergreenNorthernIslands.md 12.4).
  uint32_t wait_timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_ACQUIRE); }

  // --- 14.3 enables. False for a CRTC or pad the chip does not have (nothing written).
  [[nodiscard]] bool set_vblank_interrupt(uint32_t crtc, bool on);
  [[nodiscard]] bool set_vline_interrupt(uint32_t crtc, bool on);
  [[nodiscard]] bool set_pageflip_interrupt(uint32_t crtc, bool on);
  // DC_HPDx_INT_EN (and with `rx` DC_HPDx_RX_INT_EN, the DisplayPort short pulse); enabling sets the polarity from the pad's sense.
  [[nodiscard]] bool set_hotplug_interrupt(uint32_t pad, bool on, bool rx);
  // DC_HPDx_SENSE of a pad (false for a pad the chip does not have, and on Hainan).
  [[nodiscard]] bool hotplug_sense(uint32_t pad);

  // --- 14.2: acknowledges a display source (vertical blank / line, page flip, HPD and HPD RX: the pad re-armed with the polarity of its
  // new state) and counts it. False for any other source, or for a CRTC / pad the chip does not have (nothing written).
  bool handle_interrupt(const IhEvent& event);
  DisplayInterruptCounts counts() const;

 private:
  struct CrtcRegisters {
    uint32_t control, blank, status, frame_count, grph_update, grph_int_control, grph_int_status;
    uint32_t int_mask, vblank_status, vline_status;
    uint32_t update_lock, master_update_lock, master_update_mode;
  };
  bool resolve();
  uint32_t frame_count(uint32_t crtc);
  void wait_for_vblank(uint32_t crtc);
  void wait_for_frame(uint32_t crtc);
  void timed_out() { __atomic_fetch_add(&timeouts_, 1, __ATOMIC_ACQ_REL); }
  uint32_t hpd_int_control(uint32_t pad) const;
  uint32_t hpd_int_status(uint32_t pad) const;

  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  AmdSiRegisterWindow window_;
  amd_display::AmdDisplayVersion version_;
  amd_display::AmdDisplayRegisterMap map_;
  uint32_t crtcs_ = 0;
  bool ready_ = false;
  CrtcRegisters crtc_[kMaxCrtcs] = {};
  driver::RegisterField master_en_{}, blank_data_en_{}, v_blank_{}, frame_count_field_{}, surface_update_pending_{}, grph_update_lock_{};

  mutable kernel::Mutex stop_lock_;
  bool stopped_ = false;
  uint32_t stopped_crtcs_ = 0, blanked_crtcs_ = 0;
  uint32_t saved_vga_render_ = 0, saved_vga_hdp_ = 0;
  uint32_t timeouts_ = 0;

  kernel::Mutex interrupt_lock_;
  uint64_t vblank_[kMaxCrtcs] = {}, vline_[kMaxCrtcs] = {}, pageflip_[kMaxCrtcs] = {};
  uint64_t hotplug_[kHpdPadCount] = {}, hotplug_rx_[kHpdPadCount] = {};
};

}  // namespace hardware::amd_si
