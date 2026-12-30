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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplayBandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

namespace {

constexpr uint64_t kMcLatencyNs = 2000;
constexpr uint64_t kDmifBytes = 12288;
constexpr uint64_t kNsPerMs = 1000000;

constexpr uint64_t min2(uint64_t a, uint64_t b) { return a < b ? a : b; }
constexpr uint64_t min3(uint64_t a, uint64_t b, uint64_t c) { return min2(min2(a, b), c); }

}  // namespace

const char* bandwidth_status_name(BandwidthStatus status) {
  switch (status) {
    case BandwidthStatus::Ok: return "ok";
    case BandwidthStatus::NoDisplay: return "no display engine";
    case BandwidthStatus::BadMode: return "bad mode";
    case BandwidthStatus::BadClocks: return "zero clock";
    case BandwidthStatus::BadChannels: return "unknown memory channel count";
  }
  return "?";
}

bool validate_display_mode(const DisplayMode& m) {
  if (!m.active) return true;
  const bool timing = m.pixel_clock_khz != 0 && m.hactive != 0 && m.hactive <= m.htotal && m.htotal < 0x10000;
  const bool scale = m.vertical_scale_milli - 1 < 16000 && m.horizontal_scale_milli - 1 < 16000;   // 1 to 16000 (unsigned wrap for 0)
  const bool taps = m.vertical_taps - 1 < 8;
  return timing & scale & taps;
}

uint32_t display_line_time_ns(const DisplayMode& m) {
  if (!m.active || m.pixel_clock_khz == 0) return 0;
  const uint64_t ns = uint64_t{m.htotal} * kNsPerMs / m.pixel_clock_khz;
  return static_cast<uint32_t>(min2(ns, kWatermarkCap));
}

LineBufferPlan line_buffer_plan(const ChipInfo& info, const DisplayMode& mode, bool partner_active) {
  LineBufferPlan plan;
  if (info.generation == Generation::Gfx6) {
    // DCE 6: a CRTC that is off gets config 0, no line buffer and no DMIF buffers.
    if (!mode.active) return plan;
    plan.config = partner_active ? 0 : 2;
    plan.size_pixels = partner_active ? 4096 * 2 : 8192 * 2;
    plan.dmif_buffers = partner_active ? 1 : 2;
    return plan;
  }
  // DCE 8: a CRTC that is off gets config 1, no line buffer and no DMIF buffers.
  if (!mode.active) {
    plan.config = 1;
    return plan;
  }
  if (mode.hactive < 1920) {
    plan.config = 1;
    plan.size_pixels = 1920 * 2;
    plan.dmif_buffers = 2;
  } else if (mode.hactive < 2560) {
    plan.config = 2;
    plan.size_pixels = 2560 * 2;
    plan.dmif_buffers = 2;
  } else {
    plan.config = 0;
    plan.size_pixels = 4096 * 2;
    plan.dmif_buffers = info.apu ? 2 : 4;
  }
  return plan;
}

Watermark compute_watermark(Generation generation, const DisplayMode& m, uint32_t heads, uint32_t line_buffer_pixels, uint32_t dispclk_khz,
                            uint32_t channels, const BandwidthClocks& clocks, BandwidthTerms* terms) {
  Watermark out;
  if (!m.active || heads == 0 || dispclk_khz == 0 || channels == 0 || clocks.sclk_khz == 0 || clocks.mclk_khz == 0 || m.pixel_clock_khz == 0 ||
      m.htotal == 0) [[unlikely]] {
    return out;
  }
  BandwidthTerms t;
  const uint64_t mclk = clocks.mclk_khz, sclk = clocks.sclk_khz, disp = dispclk_khz;
  // Bandwidths (bytes per ms): DRAM with efficiency 0.7, the display's share 0.3, data return 32 * sclk * 0.8, DMIF requests.
  t.dram = mclk * channels * 4 * 7 / 10;
  t.dram_for_display = mclk * channels * 4 * 3 / 10;
  t.data_return = sclk * 32 * 8 / 10;
  t.dmif_request = (generation == Generation::Gfx6 ? min2(16 * disp, 32 * sclk) : 32 * disp) * 8 / 10;
  t.available = min3(t.dram, t.data_return, t.dmif_request);
  if (t.available == 0) [[unlikely]] return out;
  t.line_time_ns = uint64_t{m.htotal} * kNsPerMs / m.pixel_clock_khz;
  t.active_time_ns = t.line_time_ns * m.hactive / m.htotal;
  // Average: source width * 4 bytes * vertical scale per line time.
  t.average = t.line_time_ns == 0 ? 0 : uint64_t{m.hactive} * kDisplayBytesPerPixel * m.vertical_scale_milli * 1000 / t.line_time_ns;
  // Latency: the MC, a worst-case chunk for this and every other head, a cursor line pair per other head, the display controller.
  const uint64_t worst_chunk_ns = 512ull * 8 * kNsPerMs / t.available;
  const uint64_t cursor_pair_ns = 128ull * 4 * kNsPerMs / t.available;
  const uint64_t dc_latency_ns = 40000000ull / disp;
  t.latency_ns = kMcLatencyNs + (uint64_t{heads} + 1) * worst_chunk_ns + uint64_t{heads} * cursor_pair_ns + dc_latency_ns;
  // Source lines per destination line.
  const uint32_t vsc = m.vertical_scale_milli, taps = m.vertical_taps;
  const bool four = (vsc > 2000) | ((vsc > 1000) & (taps >= 3)) | (taps >= 5) | ((vsc >= 2000) & m.interlaced);
  t.source_lines = four ? 4 : 2;
  // Line-buffer fill: the share of the available bandwidth, the DMIF refill over the MC latency, the display clock's rate.
  t.fill_bandwidth = min3(t.available / heads, kDmifBytes * disp / (kMcLatencyNs + 512), disp * kDisplayBytesPerPixel);
  t.fill_time_ns = t.fill_bandwidth == 0 ? 0 : uint64_t{t.source_lines} * m.hactive * kDisplayBytesPerPixel * kNsPerMs / t.fill_bandwidth;
  if (t.fill_time_ns > t.active_time_ns) t.latency_ns += t.fill_time_ns - t.active_time_ns;
  // Latency hiding: one line when scaling vertically or when the line buffer holds no more than taps + 1 lines, else two, plus the blank.
  const uint64_t partitions = line_buffer_pixels / m.hactive;
  const uint64_t lines = ((vsc > 1000) | (partitions <= uint64_t{taps} + 1)) ? 1 : 2;
  t.hiding_ns = lines * t.line_time_ns + (t.line_time_ns - t.active_time_ns);
  out.always_on = (t.average > t.dram_for_display / heads) | (t.average > t.available / heads) | (t.latency_ns > t.hiding_ns);
  // Mark = latency * pixel clock (MHz) * horizontal scale / 1000 / 16.
  const uint64_t mark = t.latency_ns * m.pixel_clock_khz * m.horizontal_scale_milli / 1000000000ull / 16;
  out.priority_mark = static_cast<uint32_t>(mark & kPriorityMarkMask);
  out.latency_ns = static_cast<uint32_t>(min2(t.latency_ns, kWatermarkCap));
  if (terms) *terms = t;
  return out;
}

BandwidthStatus program_display_bandwidth(AmdSiRegisterAccess& access, const ChipInfo& info, ArrayView<const DisplayMode> modes,
                                          const BandwidthInputs& inputs, DisplayBandwidthReport* report) {
  const uint32_t crtcs = info.crtcs < kMaxCrtcs ? info.crtcs : kMaxCrtcs;
  if (!has_display(info) || modes.size() > crtcs) [[unlikely]] return BandwidthStatus::NoDisplay;
  DisplayMode mode[kMaxCrtcs];
  uint32_t heads = 0;
  for (uint32_t i = 0; i < modes.size(); ++i) {
    mode[i] = modes[i];
    if (!validate_display_mode(mode[i])) [[unlikely]] return BandwidthStatus::BadMode;
    heads += mode[i].active;
  }
  const uint32_t channels = channel_count(inputs.mc_shared_chmap);
  if (channels == 0) [[unlikely]] return BandwidthStatus::BadChannels;
  const bool clocks = inputs.dispclk_khz != 0 && inputs.high.sclk_khz != 0 && inputs.high.mclk_khz != 0 && inputs.low.sclk_khz != 0 &&
                      inputs.low.mclk_khz != 0;
  if (heads != 0 && !clocks) [[unlikely]] return BandwidthStatus::BadClocks;

  const bool gfx6 = info.generation == Generation::Gfx6;
  DisplayBandwidthReport out;
  out.heads = heads;
  out.channels = channels;
  for (uint32_t i = 0; i < crtcs; ++i) {
    const DisplayMode& m = mode[i];
    const uint32_t block = kCrtcBlockOffsets[i];
    const bool partner_active = (i ^ 1) < crtcs && mode[i ^ 1].active;
    CrtcBandwidth& c = out.crtc[i];
    c.line_buffer = line_buffer_plan(info, m, partner_active);
    // The line buffer, then the DMIF buffers and their completion.
    if (gfx6) {
      (void)access.update(g6::kDcLbMemorySplit + block, kLbMemoryConfigField.mask(), kLbMemoryConfigField.place(c.line_buffer.config));
    } else {
      (void)access.update(g7::kLbMemoryCtrl + block, kLbMemoryConfigField.mask() | kLbMemorySizeField.mask(),
                          kLbMemoryConfigField.place(c.line_buffer.config) | kLbMemorySizeField.place(kDce8LineBufferSize));
    }
    const uint32_t dmif = g6::kPipe0DmifBufferControl + kDmifPipeStride * i;
    (void)access.update(dmif, kDmifBuffersAllocatedField.mask(), kDmifBuffersAllocatedField.place(c.line_buffer.dmif_buffers));
    if (c.line_buffer.dmif_buffers != 0) {
      const uint32_t done = g6::kPipe0DmifBufferControl_DmifBuffersAllocatedCompleted.mask();
      c.dmif_timed_out = !access.wait(dmif, done, done);
    }
    // The watermarks.
    if (m.active) {
      c.line_time_ns = display_line_time_ns(m);
      c.a = compute_watermark(info.generation, m, heads, c.line_buffer.size_pixels, inputs.dispclk_khz, channels, inputs.high);
      c.b = compute_watermark(info.generation, m, heads, c.line_buffer.size_pixels, inputs.dispclk_khz, channels, inputs.low);
      c.lines_ahead = (c.line_buffer.size_pixels + m.hactive - 1) / m.hactive;
    }
    const uint32_t select_reg = (gfx6 ? g6::kDpgPipeArbitrationControl3 : g7::kDpgWatermarkMaskControl) + block;
    const uint32_t latency_reg = (gfx6 ? g6::kDpgPipeLatencyControl : g7::kDpgPipeLatencyControl) + block;
    const driver::RegisterField select = gfx6 ? kDce6WatermarkSelectField : kDce8WatermarkSelectField;
    const uint32_t saved = access.read(select_reg);
    access.write(select_reg, (saved & ~select.mask()) | select.place(1));
    access.write(latency_reg, (c.a.latency_ns & 0xFFFF) | (c.line_time_ns << 16));
    access.write(select_reg, (saved & ~select.mask()) | select.place(2));
    access.write(latency_reg, (c.b.latency_ns & 0xFFFF) | (c.line_time_ns << 16));
    access.write(select_reg, saved);
    if (gfx6) {
      const uint32_t off = g6::kPriorityACnt_PriorityOff.mask(), always = g6::kPriorityACnt_PriorityAlwaysOn.mask();
      const uint32_t a = m.active ? (c.a.priority_mark & kPriorityMarkMask) | (c.a.always_on ? always : 0) : off;
      const uint32_t b = m.active ? (c.b.priority_mark & kPriorityMarkMask) | (c.b.always_on ? always : 0) : off;
      access.write(g6::kPriorityACnt + block, a);
      access.write(g6::kPriorityBCnt + block, b);
    }
  }
  if (report) *report = out;
  return BandwidthStatus::Ok;
}

}  // namespace hardware::amd_si
