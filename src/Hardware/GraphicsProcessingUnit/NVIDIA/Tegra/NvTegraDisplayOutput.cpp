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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;

namespace {

// HDMI (both blocks): from 340 MHz the sink must have SCDC, and no mode above the sink's own TMDS limit when it gives one.
bool hdmi_carries(const NvTegraMode& mode, const NvTegraSinkInfo& sink, bool scrambling_possible) {
  if (mode.clock_khz == 0) [[unlikely]] return false;
  if (sink.max_tmds_khz != 0 && mode.clock_khz > sink.max_tmds_khz) return false;
  if (mode.clock_khz > kHdmiNoScdcLimitKhz) return scrambling_possible && sink.scdc;
  return true;
}

}  // namespace

bool ddc_sink_present(II2cBus& ddc) {
  uint8_t offset = 0, byte = 0;
  II2cBus::Message messages[2];
  messages[0].address = i2c_edid::kEdidAddress;
  messages[0].data = ByteView(&offset, 1);
  messages[1].address = i2c_edid::kEdidAddress;
  messages[1].read = true;
  messages[1].data = ByteView(&byte, 1);
  return ddc.transfer(ArrayView<II2cBus::Message>(messages));
}

bool NvTegraSorDpOutput::supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const {
  // The widest link the SOR drives (4 lanes of HBR2, 12.11); the sink's own is known only once it is probed, and a mode that no link of the sink
  // carries fails its enable with -ERANGE.
  return mode.clock_khz != 0 && dp_choose_link(mode.clock_khz, sink.bpc, kSorLanes, kDpHbr2Khz).has_value();
}

int NvTegraSorDpOutput::enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) {
  NvTegraSorDpSink s;
  s.mode = mode;
  s.bpc = sink.bpc;
  s.output_lut = output_lut;
  return sor_.enable_dp(dc, s);
}

bool NvTegraSorHdmiOutput::detect() { return ddc_ && ddc_sink_present(*ddc_); }

bool NvTegraSorHdmiOutput::supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const { return hdmi_carries(mode, sink, true); }

int NvTegraSorHdmiOutput::enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) {
  if (!ddc_) [[unlikely]] return E::kEnodev;
  NvTegraSorHdmiSink s;
  s.mode = mode;
  s.bpc = sink.bpc;
  s.scdc = sink.scdc;
  s.output_lut = output_lut;
  const uint32_t eld = sink.eld_size < kSorEldBytes ? sink.eld_size : kSorEldBytes;
  for (uint32_t i = 0; i < eld; ++i) s.eld[i] = sink.eld[i];
  s.eld_size = eld;
  return sor_.enable_hdmi(dc, s);
}

bool NvTegraHdmiBlockOutput::detect() { return ddc_ && ddc_sink_present(*ddc_); }

// The HDMI block has no scrambler (HDMI 1.4).
bool NvTegraHdmiBlockOutput::supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const { return hdmi_carries(mode, sink, false); }

int NvTegraHdmiBlockOutput::enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t) {
  if (!ddc_) [[unlikely]] return E::kEnodev;
  NvTegraHdmiSink s;
  s.mode = mode;
  s.dvi = !sink.hdmi;
  const uint32_t eld = sink.eld_size < kHdmiEldBytes ? sink.eld_size : kHdmiEldBytes;
  for (uint32_t i = 0; i < eld; ++i) s.eld[i] = sink.eld[i];
  s.eld_size = s.dvi ? 0 : eld;
  return hdmi_.enable(dc, s);
}

}  // namespace hardware::nv_tegra
