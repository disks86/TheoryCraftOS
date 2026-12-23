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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWatermark.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;

constexpr uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
constexpr uint32_t cap(uint64_t value) { return value < wm::kMaxValue ? static_cast<uint32_t>(value) : wm::kMaxValue; }

// Bytes per ms of a quantity "bytes per clock x efficiency" with the clock in kHz: kHz is cycles per ms.
constexpr uint64_t per_ms(uint64_t bytes_per_clock, uint32_t clock_khz, uint32_t tenths) {
  return bytes_per_clock * clock_khz * tenths / 10;
}

constexpr uint64_t kNsPerMs = 1'000'000;

}  // namespace

uint64_t wm_dram_bandwidth(const WatermarkInput& in) { return per_ms(uint64_t{in.dram_channels} * 4, in.yclk_khz, 7); }

uint64_t wm_dram_bandwidth_for_display(const WatermarkInput& in) { return per_ms(uint64_t{in.dram_channels} * 4, in.yclk_khz, 3); }

uint64_t wm_data_return_bandwidth(const WatermarkInput& in) { return per_ms(32, in.sclk_khz, 8); }

uint64_t wm_dmif_request_bandwidth(const WatermarkInput& in) {
  if (in.dce6) {
    // 32 bytes per request, half of it per display clock; the engine clock side moves a whole request.
    return min64(uint64_t{16} * in.disp_clk_khz, uint64_t{32} * in.sclk_khz) * 8 / 10;
  }
  return per_ms(32, in.disp_clk_khz, 8);
}

uint64_t wm_available_bandwidth(const WatermarkInput& in) {
  return min64(min64(wm_dram_bandwidth(in), wm_data_return_bandwidth(in)), wm_dmif_request_bandwidth(in));
}

uint64_t wm_average_bandwidth(const WatermarkInput& in) {
  const uint64_t line_time = uint64_t{in.active_time_ns} + in.blank_time_ns;
  if (line_time == 0) [[unlikely]] return 0;
  // width x bpp x vsc bytes per line time: (bytes x vsc / 4096) / (line ns / 1e6 ms).
  return uint64_t{in.src_width} * in.bytes_per_pixel * in.vsc * kNsPerMs / (uint64_t{wm::kScaleOne} * line_time);
}

uint32_t wm_max_source_lines(const WatermarkInput& in) {
  const uint32_t one = wm::kScaleOne, two = 2 * wm::kScaleOne;
  const bool four = in.vsc > two || (in.vsc > one && in.vtaps >= 3) || in.vtaps >= 5 || (in.vsc >= two && in.interlaced);
  return four ? 4 : 2;
}

uint64_t wm_latency_ns(const WatermarkInput& in) {
  const uint64_t available = wm_available_bandwidth(in);
  if (in.heads == 0 || available == 0 || in.disp_clk_khz == 0) [[unlikely]] return 0;
  // A chunk of 512 x 8 bytes and a cursor line pair of 128 x 4 bytes at the available bandwidth: bytes x 1e6 / (bytes per ms) = ns.
  const uint64_t worst_chunk = uint64_t{512} * 8 * kNsPerMs / available;
  const uint64_t cursor_pair = uint64_t{128} * 4 * kNsPerMs / available;
  const uint64_t dc_latency = uint64_t{40'000'000} / in.disp_clk_khz;
  uint64_t latency = wm::kMcLatencyNs + (uint64_t{in.heads} + 1) * worst_chunk + uint64_t{in.heads} * cursor_pair + dc_latency;
  // The line buffer fill: at most the head's share of the available bandwidth and the display clock's bytes per pixel.
  uint64_t fill = min64(available / in.heads, uint64_t{in.disp_clk_khz} * in.bytes_per_pixel);
  if (in.dce6) {
    // 12288 bytes of DMIF per (MC latency + 512 ns), in the driver's units (dispclk in kHz, the result taken as MB/s).
    fill = min64(fill, uint64_t{wm::kDce6DmifBytes} * in.disp_clk_khz * 1000 / (wm::kMcLatencyNs + 512));
  }
  if (fill == 0) [[unlikely]] return latency;
  const uint64_t fill_time = uint64_t{wm_max_source_lines(in)} * in.src_width * in.bytes_per_pixel * kNsPerMs / fill;
  if (fill_time >= in.active_time_ns) latency += fill_time - in.active_time_ns;
  return latency;
}

uint64_t wm_latency_hiding_ns(const WatermarkInput& in) {
  const uint32_t partitions = in.src_width ? in.lb_size / in.src_width : 0;
  const uint64_t lines = in.vsc > wm::kScaleOne || partitions <= in.vtaps + 1 ? 1 : 2;
  const uint64_t line_time = uint64_t{in.active_time_ns} + in.blank_time_ns;
  return lines * line_time + in.blank_time_ns;
}

bool wm_needs_high_priority(const WatermarkInput& in) {
  if (in.heads == 0) [[unlikely]] return false;
  const uint64_t average = wm_average_bandwidth(in);
  const bool over_dram = average > wm_dram_bandwidth_for_display(in) / in.heads;
  const bool over_available = average > wm_available_bandwidth(in) / in.heads;
  const bool not_hidden = wm_latency_ns(in) > wm_latency_hiding_ns(in);
  return over_dram | over_available | not_hidden;
}

bool compute_crtc_watermarks(const AmdEvergreenChip& chip, const WatermarkMode& mode, uint32_t lb_size, const WatermarkSettings& settings,
                             CrtcWatermarks* out) {
  CrtcWatermarks result;
  const uint32_t off = eg::kPriorityACnt_PriorityOff.mask();
  result.priority_a_cnt = result.priority_b_cnt = off;
  if (!mode.enabled || settings.heads == 0) {
    *out = result;
    return true;
  }
  if (mode.pixel_clock_khz == 0 || mode.hdisplay == 0 || mode.htotal < mode.hdisplay || settings.dram_channels == 0 ||
      settings.high.mclk_khz == 0 || settings.high.sclk_khz == 0 || settings.low.mclk_khz == 0 || settings.low.sclk_khz == 0) [[unlikely]] {
    return false;
  }
  const uint32_t active = static_cast<uint32_t>(uint64_t{mode.hdisplay} * kNsPerMs / mode.pixel_clock_khz);
  const uint32_t line = cap(uint64_t{mode.htotal} * kNsPerMs / mode.pixel_clock_khz);
  result.line_time_ns = line;
  result.priority_a_cnt = result.priority_b_cnt = 0;

  WatermarkInput in;
  in.disp_clk_khz = mode.pixel_clock_khz;
  in.src_width = mode.hdisplay;
  in.active_time_ns = active;
  in.blank_time_ns = line > active ? line - active : 0;   // a line time capped below the active time leaves no blank
  in.interlaced = mode.interlaced;
  in.vsc = mode.vsc;
  in.vtaps = mode.scaling ? 2 : 1;
  in.lb_size = lb_size;
  in.dram_channels = settings.dram_channels;
  in.heads = settings.heads;
  in.dce6 = chip.dce6();

  const WatermarkClocks* clocks[2] = {&settings.high, &settings.low};
  uint32_t* latency[2] = {&result.latency_a, &result.latency_b};
  uint32_t* count[2] = {&result.priority_a_cnt, &result.priority_b_cnt};
  for (uint32_t i = 0; i < 2; ++i) {
    in.yclk_khz = clocks[i]->mclk_khz;
    in.sclk_khz = clocks[i]->sclk_khz;
    const uint32_t value = cap(wm_latency_ns(in));
    *latency[i] = value;
    const bool high = wm_needs_high_priority(in) || settings.force_high_priority;
    // latency (ns) x pixel clock (MHz) x hsc / 1000 / 16: the pixels fetched during the latency, in units of 16.
    const uint64_t mark = uint64_t{value} * mode.pixel_clock_khz * mode.hsc / (uint64_t{1000} * wm::kScaleOne * 1000 * 16);
    *count[i] = (high ? eg::kPriorityACnt_PriorityAlwaysOn.mask() : 0) |
                (static_cast<uint32_t>(mark) & eg::kPriorityACnt_PriorityMarkMask);
  }
  result.lb_vblank_lead_lines = (lb_size + mode.hdisplay - 1) / mode.hdisplay;
  *out = result;
  return true;
}

bool program_crtc_watermarks(AmdEvergreenHardware& hw, uint32_t crtc, const CrtcWatermarks& watermarks) {
  if (crtc >= hw.chip.crtc_count() || crtc >= BandwidthReport::kMaxCrtcs) [[unlikely]] return false;
  uint32_t arbitration = 0, latency = 0;
  if (hw.chip.dce6()) {
    arbitration = defs::kDpgPipeArbitrationControl3 + crtc_offset(crtc);
    latency = defs::kDpgPipeLatencyControl + crtc_offset(crtc);
  } else {
    arbitration = eg::kPipe0ArbitrationControl3 + wm::kPipeStride * crtc;
    latency = eg::kPipe0LatencyControl + wm::kPipeStride * crtc;
  }
  const uint32_t line = (watermarks.line_time_ns & 0xFFFF) << eg::kPipe0LatencyControl_LatencyHighWatermarkShift;
  const uint32_t original = hw.mmio.read32(arbitration);
  hw.mmio.write32(arbitration, (original & ~wm::kWatermarkSelectMask) | (wm::kSelectA << wm::kWatermarkSelectShift));
  hw.mmio.write32(latency, (watermarks.latency_a & 0xFFFF) | line);
  const uint32_t current = hw.mmio.read32(arbitration);
  hw.mmio.write32(arbitration, (current & ~wm::kWatermarkSelectMask) | (wm::kSelectB << wm::kWatermarkSelectShift));
  hw.mmio.write32(latency, (watermarks.latency_b & 0xFFFF) | line);
  hw.mmio.write32(arbitration, original);
  hw.mmio.write32(eg::kPriorityACnt + crtc_offset(crtc), watermarks.priority_a_cnt);
  hw.mmio.write32(eg::kPriorityBCnt + crtc_offset(crtc), watermarks.priority_b_cnt);
  return true;
}

bool bandwidth_update(AmdEvergreenHardware& hw, ArrayView<const WatermarkMode> modes, const WatermarkClocks& high, const WatermarkClocks& low,
                      bool force_high_priority, BandwidthReport* report) {
  const uint32_t crtcs = hw.chip.crtc_count() < BandwidthReport::kMaxCrtcs ? hw.chip.crtc_count() : BandwidthReport::kMaxCrtcs;
  if (modes.size() < crtcs) [[unlikely]] return false;
  BandwidthReport out;
  WatermarkSettings settings;
  settings.high = high;
  settings.low = low;
  settings.force_high_priority = force_high_priority;
  settings.dram_channels = read_vram_info(hw).channels;
  for (uint32_t i = 0; i < crtcs; ++i) settings.heads += modes[i].enabled;
  out.heads = settings.heads;
  // Every enabled mode is checked before anything is written (the line-buffer size does not affect what can be evaluated).
  for (uint32_t i = 0; i < crtcs; ++i) {
    CrtcWatermarks probe;
    if (!compute_crtc_watermarks(hw.chip, modes[i], 0, settings, &probe)) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < crtcs; ++i) {
    const uint32_t partner = i ^ 1;
    const bool partner_enabled = partner < crtcs && modes[partner].enabled;
    bool dmif_done = true;
    out.lb_size[i] = line_buffer_adjust(hw, i, modes[i].enabled, partner_enabled, &dmif_done);
    out.dmif_done = out.dmif_done && dmif_done;
    if (!compute_crtc_watermarks(hw.chip, modes[i], out.lb_size[i], settings, &out.crtc[i])) [[unlikely]] return false;
    if (!program_crtc_watermarks(hw, i, out.crtc[i])) [[unlikely]] return false;
  }
  if (report) *report = out;
  return true;
}

}  // namespace hardware::amd_evergreen
