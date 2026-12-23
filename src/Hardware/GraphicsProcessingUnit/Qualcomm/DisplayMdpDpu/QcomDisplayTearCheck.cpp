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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTearCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

// The PINGPONG layout, and the INTF copy at 0x284 (5.10).
static_assert(tear_reg::kEnable == dpu_reg::pingpong::kPpTearCheckEn && tear_reg::kSyncConfigVsync == dpu_reg::pingpong::kPpSyncConfigVsync &&
              tear_reg::kSyncConfigHeight == dpu_reg::pingpong::kPpSyncConfigHeight && tear_reg::kSyncWrcount == dpu_reg::pingpong::kPpSyncWrcount &&
              tear_reg::kVsyncInitVal == dpu_reg::pingpong::kPpVsyncInitVal && tear_reg::kIntCountVal == dpu_reg::pingpong::kPpIntCountVal &&
              tear_reg::kSyncThresh == dpu_reg::pingpong::kPpSyncThresh && tear_reg::kStartPos == dpu_reg::pingpong::kPpStartPos &&
              tear_reg::kRdPtrIrq == dpu_reg::pingpong::kPpRdPtrIrq && tear_reg::kWrPtrIrq == dpu_reg::pingpong::kPpWrPtrIrq &&
              tear_reg::kOutLineCount == dpu_reg::pingpong::kPpOutLineCount && tear_reg::kLineCount == dpu_reg::pingpong::kPpLineCount &&
              tear_reg::kAutorefreshConfig == dpu_reg::pingpong::kPpAutorefreshConfig);
static_assert(dpu_reg::intf::kIntfTearTearCheckEn + tear_reg::kSyncConfigVsync == dpu_reg::intf::kIntfTearSyncConfigVsync &&
              dpu_reg::intf::kIntfTearTearCheckEn + tear_reg::kIntCountVal == dpu_reg::intf::kIntfTearIntCountVal &&
              dpu_reg::intf::kIntfTearTearCheckEn + tear_reg::kLineCount == dpu_reg::intf::kIntfTearLineCount &&
              dpu_reg::intf::kIntfTearTearCheckEn + tear_reg::kAutorefreshConfig == dpu_reg::intf::kIntfTearAutorefreshConfig);

BlockError compute_tear_check(uint32_t vdisplay, uint32_t vtotal, uint32_t refresh_hz, uint32_t vsync_hz, TearCheckConfig* out) {
  *out = TearCheckConfig{};
  if (vdisplay == 0 || vdisplay >= vtotal || refresh_hz == 0) [[unlikely]] return BlockError::BadArgument;
  const uint64_t divisor = uint64_t{vtotal} * refresh_hz;
  const uint64_t count = vsync_hz / divisor;
  // The doubled height and the counts must fit their 16-bit fields (read back as [15:0] by the scan-line computation).
  if (count == 0 || count > tear_reg::kVsyncCountMask || 2ull * vtotal > 0xffff) [[unlikely]] return BlockError::BadArgument;
  out->vsync_count = static_cast<uint32_t>(count);
  out->hw_vsync = true;
  out->sync_cfg_height = 2 * vtotal;
  out->vsync_init_val = vdisplay;
  out->start_pos = vdisplay;
  out->rd_ptr_irq = vdisplay + 1;
  out->thresh_start = tear_reg::kThreshStart;
  out->thresh_continue = tear_reg::kThreshContinue;
  return BlockError::None;
}

void TearCheck::program(const TearCheckConfig& config) {
  const uint32_t vsync = tear_reg::kVsyncCounterEn | (config.hw_vsync ? tear_reg::kVsyncInEn : 0) | (config.vsync_count & tear_reg::kVsyncCountMask);
  space_.write32(reg(tear_reg::kSyncConfigVsync), vsync);
  space_.write32(reg(tear_reg::kSyncConfigHeight), config.sync_cfg_height);
  space_.write32(reg(tear_reg::kVsyncInitVal), config.vsync_init_val);
  space_.write32(reg(tear_reg::kStartPos), config.start_pos);
  space_.write32(reg(tear_reg::kRdPtrIrq), config.rd_ptr_irq);
  space_.write32(reg(tear_reg::kSyncThresh), (config.thresh_continue << 16) | (config.thresh_start & 0xffffu));
  space_.write32(reg(tear_reg::kSyncWrcount), config.start_pos + config.thresh_start + 1);
  space_.write32(reg(tear_reg::kEnable), 1);
}

void TearCheck::connect_external_te(bool connect) {
  space_.update32(reg(tear_reg::kSyncConfigVsync), tear_reg::kVsyncInEn, connect ? tear_reg::kVsyncInEn : 0);
}

uint32_t TearCheck::scan_line() {
  const uint32_t height = space_.read32(reg(tear_reg::kSyncConfigHeight)) & 0xffffu;
  const uint32_t init = space_.read32(reg(tear_reg::kVsyncInitVal)) & 0xffffu;
  if (height < init) return tear_reg::kInvalidLine;
  const uint32_t line = space_.read32(reg(tear_reg::kIntCountVal)) & 0xffffu;
  return line >= init ? line - init : line + 0xffffu - init;
}

BlockError TearCheck::enable_autorefresh(uint32_t frame_count) {
  if (frame_count == 0 || frame_count > 0xffff) [[unlikely]] return BlockError::BadArgument;
  space_.write32(reg(tear_reg::kAutorefreshConfig), tear_reg::kAutorefreshEnable | frame_count);
  return BlockError::None;
}

BlockError TearCheck::disable_autorefresh(uint32_t vdisplay, driver::ITimeSource& time) {
  if (!autorefresh_enabled()) return BlockError::None;
  connect_external_te(false);
  space_.write32(reg(tear_reg::kAutorefreshConfig), 0);
  const uint64_t start = time.now_us();
  BlockError result = BlockError::None;
  for (;;) {
    time.delay_us(tear_reg::kAutorefreshPollUs);
    const uint32_t line = write_line();
    if (line == 0 || line >= vdisplay) break;   // the transfer in flight has ended
    if (time.now_us() - start > tear_reg::kFrameTimeoutUs) [[unlikely]] {
      result = BlockError::Timeout;
      break;
    }
  }
  connect_external_te(true);
  return result;
}

}  // namespace hardware::qcom_display
