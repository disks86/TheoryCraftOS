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

// The tear check of a command-mode panel (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.10, 10.2): the same register block lives in the
// PINGPONG (offset 0, DPU < 5) and in the INTF (offset 0x284, DPU >= 5). It paces the DPU's write pointer against the panel's
// read pointer (the TE signal), gives the current scan line, and runs autorefresh.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace tear_reg {   // offsets from the tear-check base
inline constexpr uint32_t kEnable = 0x00, kSyncConfigVsync = 0x04, kSyncConfigHeight = 0x08, kSyncWrcount = 0x0c, kVsyncInitVal = 0x10,
                          kIntCountVal = 0x14, kSyncThresh = 0x18, kStartPos = 0x1c, kRdPtrIrq = 0x20, kWrPtrIrq = 0x24,
                          kOutLineCount = 0x28, kLineCount = 0x2c, kAutorefreshConfig = 0x30;
inline constexpr uint32_t kVsyncCounterEn = 1u << 19, kVsyncInEn = 1u << 20, kVsyncCountMask = (1u << 19) - 1;
inline constexpr uint32_t kAutorefreshEnable = 1u << 31;
inline constexpr uint32_t kThreshStart = 4, kThreshContinue = 4;
inline constexpr uint32_t kInvalidLine = 0xffff;
// The autorefresh disable wait (10.2): poll every 2 ms, give up after 84 ms.
inline constexpr uint32_t kAutorefreshPollUs = 2000, kFrameTimeoutUs = 84'000;
}  // namespace tear_reg

inline constexpr uint32_t kVsyncClockHz = 19'200'000;   // the `vsync` clock (5.10)

struct TearCheckConfig {
  uint32_t vsync_count;       // SYNC_CONFIG_VSYNC [18:0]
  bool hw_vsync;              // VSYNC_IN_EN: the panel's TE line drives the read pointer
  uint32_t sync_cfg_height;
  uint32_t vsync_init_val;
  uint32_t start_pos;
  uint32_t rd_ptr_irq;
  uint32_t thresh_start, thresh_continue;
};
// The values of 5.10 for a command panel: count = vsync_hz / (vtotal * refresh), height 2 * vtotal, init = start = vdisplay,
// read-pointer interrupt at vdisplay + 1, thresholds 4 / 4. BadArgument when a value does not fit its field or vdisplay >= vtotal.
[[nodiscard]] BlockError compute_tear_check(uint32_t vdisplay, uint32_t vtotal, uint32_t refresh_hz, uint32_t vsync_hz, TearCheckConfig* out);

class TearCheck {
 public:
  TearCheck(driver::IRegisterSpace& space, uint32_t base) : space_(space), base_(base) {}

  // SYNC_CONFIG_VSYNC, SYNC_CONFIG_HEIGHT, VSYNC_INIT_VAL, START_POS, RD_PTR_IRQ, SYNC_THRESH, SYNC_WRCOUNT (start + thresh_start + 1),
  // then TEAR_CHECK_EN = 1.
  void program(const TearCheckConfig& config);
  void set_enabled(bool on) { space_.write32(reg(tear_reg::kEnable), on ? 1u : 0u); }
  // Connects or disconnects the external TE (SYNC_CONFIG_VSYNC bit 20).
  void connect_external_te(bool connect);

  // The current scan line (5.10): kInvalidLine when SYNC_CONFIG_HEIGHT[15:0] < VSYNC_INIT_VAL[15:0].
  uint32_t scan_line();
  // The write-pointer line (LINE_COUNT[15:0]).
  uint32_t write_line() { return space_.read32(reg(tear_reg::kLineCount)) & 0xffffu; }

  // AUTOREFRESH_CONFIG = bit 31 | frame_count (1..0xffff).
  [[nodiscard]] BlockError enable_autorefresh(uint32_t frame_count);
  bool autorefresh_enabled() { return (space_.read32(reg(tear_reg::kAutorefreshConfig)) & tear_reg::kAutorefreshEnable) != 0; }
  // The sequence of 10.2 when autorefresh is on: TE off, AUTOREFRESH_CONFIG = 0, wait until the write pointer is idle (LINE_COUNT 0 or
  // >= vdisplay, every 2 ms, Timeout after more than 84 ms), TE on again (also after a timeout). None at once when it was off.
  [[nodiscard]] BlockError disable_autorefresh(uint32_t vdisplay, driver::ITimeSource& time);

 private:
  uint32_t reg(uint32_t offset) const { return base_ + offset; }

  driver::IRegisterSpace& space_;
  uint32_t base_;
};

}  // namespace hardware::qcom_display
