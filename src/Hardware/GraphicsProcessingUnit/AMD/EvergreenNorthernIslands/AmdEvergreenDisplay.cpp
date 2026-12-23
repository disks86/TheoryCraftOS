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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;

uint32_t hpd_status(uint32_t pin) { return eg::kDcHpd1IntStatus + pin * hpd::kStride; }
uint32_t hpd_int_control(uint32_t pin) { return eg::kDcHpd1IntControl + pin * hpd::kStride; }
uint32_t hpd_control(uint32_t pin) { return eg::kDcHpd1Control + pin * hpd::kStride; }

constexpr uint32_t kPipeStride = 0x20;
constexpr uint32_t kDce6LbConfigShift = 20;   // 12.5: DC_LB_MEMORY_CONFIG, bits 21:20 on DCE6.1

// 12.5: line-buffer widths per split code (half, 3/4, whole, 1/4), before doubling.
constexpr uint32_t kDce4Widths[4] = {3840, 5760, 7680, 1920};
constexpr uint32_t kDce5Widths[4] = {4096, 6144, 8192, 2048};

}  // namespace

bool hpd_init(AmdEvergreenHardware& hw, uint32_t pin, bool panel) {
  if (pin >= hpd::kPins) [[unlikely]] return false;
  if (!panel) {
    hw.mmio.write32(hpd_control(pin), (hpd::kConnectionTimer << eg::kDcHpd6Control_DcHpdxConnectionTimerShift) |
                                          (hpd::kRxIntTimer << eg::kDcHpd6Control_DcHpdxRxIntTimerShift) |
                                          eg::kDcHpd6Control_DcHpdxEn.mask());
  }
  return hpd_set_polarity(hw, pin);
}

bool hpd_fini(AmdEvergreenHardware& hw, uint32_t pin) {
  if (pin >= hpd::kPins) [[unlikely]] return false;
  hw.mmio.write32(hpd_control(pin), 0);
  return true;
}

bool hpd_sense(AmdEvergreenHardware& hw, uint32_t pin, bool* connected) {
  *connected = false;
  if (pin >= hpd::kPins) [[unlikely]] return false;
  *connected = eg::kDcHpd6IntStatus_DcHpdxSense.take(hw.mmio.read32(hpd_status(pin))) != 0;
  return true;
}

bool hpd_set_polarity(AmdEvergreenHardware& hw, uint32_t pin) {
  bool connected = false;
  if (!hpd_sense(hw, pin, &connected)) [[unlikely]] return false;
  const uint32_t reg = hpd_int_control(pin);
  const uint32_t polarity = eg::kDcHpd6IntControl_DcHpdxIntPolarity.mask();
  const uint32_t old = hw.mmio.read32(reg);
  hw.mmio.write32(reg, connected ? (old & ~polarity) : (old | polarity));
  return true;
}

bool program_fmt(AmdEvergreenHardware& hw, uint32_t crtc, const FmtOutput& output) {
  if (crtc >= hw.chip.crtc_count() || crtc >= McSave::kMaxCrtcs || output.skip || output.bpc == 0) [[unlikely]] return false;
  uint32_t value = 0;
  if (output.bpc == 6) {
    value = output.dither ? (eg::kFmtBitDepthControl_FmtFrameRandomEnable.mask() | eg::kFmtBitDepthControl_FmtHighpassRandomEnable.mask() |
                             eg::kFmtBitDepthControl_FmtSpatialDitherEn.mask())
                          : eg::kFmtBitDepthControl_FmtTruncateEn.mask();
  } else if (output.bpc == 8) {
    value = output.dither ? (eg::kFmtBitDepthControl_FmtFrameRandomEnable.mask() | eg::kFmtBitDepthControl_FmtHighpassRandomEnable.mask() |
                             eg::kFmtBitDepthControl_FmtRgbRandomEnable.mask() | eg::kFmtBitDepthControl_FmtSpatialDitherEn.mask() |
                             eg::kFmtBitDepthControl_FmtSpatialDitherDepth.mask())
                          : (eg::kFmtBitDepthControl_FmtTruncateEn.mask() | eg::kFmtBitDepthControl_FmtTruncateDepth.mask());
  }
  // 10 bpc and deeper: no reduction (0).
  hw.mmio.write32(eg::kFmtBitDepthControl + crtc_offset(crtc), value);
  return true;
}

uint32_t line_buffer_adjust(AmdEvergreenHardware& hw, uint32_t crtc, bool enabled, bool partner_enabled, bool* dmif_done) {
  if (dmif_done) *dmif_done = true;
  const AmdEvergreenChip& chip = hw.chip;
  if (crtc >= chip.crtc_count() || crtc >= McSave::kMaxCrtcs) [[unlikely]] return 0;
  // Split code: half if the partner is active, else whole; a disabled CRTC gets 0 and no buffer.
  const uint32_t code = enabled && !partner_enabled ? 2 : 0;
  const uint32_t buffers = !enabled ? 0 : partner_enabled ? 1 : 2;
  if (chip.dce6()) {
    hw.mmio.write32(eg::kDcLbMemorySplit + crtc_offset(crtc), code << kDce6LbConfigShift);
  } else {
    hw.mmio.write32(eg::kDcLbMemorySplit + crtc_offset(crtc), code + ((crtc & 1) ? 4 : 0));
  }
  if (chip.dce41() || chip.dce5()) {   // DCE5 includes Aruba's DCE6.1
    const uint32_t reg = eg::kPipe0DmifBufferControl + kPipeStride * crtc;
    hw.mmio.write32(reg, buffers << eg::kPipe0DmifBufferControl_DmifBuffersAllocatedShift);
    const uint32_t done = eg::kPipe0DmifBufferControl_DmifBuffersAllocatedCompleted.mask();
    const bool completed = hw.mmio.poll32(reg, done, done, hw.time, defs::kUsecTimeout, 1);
    if (!completed && dmif_done) [[unlikely]] *dmif_done = false;
  }
  if (!enabled) return 0;
  const uint32_t width = chip.dce5() ? kDce5Widths[code] : kDce4Widths[code];
  return width * 2;
}

}  // namespace hardware::amd_evergreen
