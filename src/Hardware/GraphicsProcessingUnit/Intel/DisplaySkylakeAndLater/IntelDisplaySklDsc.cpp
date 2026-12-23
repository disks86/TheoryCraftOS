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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kModelSize = 8192, kEdgeFactor = 6, kTargetOffsetHigh = 3, kTargetOffsetLow = 3;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

constexpr uint64_t div_up(uint64_t n, uint64_t d) { return (n + d - 1) / d; }
template <typename T>
constexpr T min_of(T a, T b) { return a < b ? a : b; }
template <typename T>
constexpr T max_of(T a, T b) { return a > b ? a : b; }

// ceil(n / d) for a signed numerator and a positive denominator (12.10.3 interpolates downwards too).
constexpr int32_t ceil_div(int32_t n, int32_t d) { return n >= 0 ? (n + d - 1) / d : -((-n) / d); }

// BPG offset anchors of 12.10.3, per range.
constexpr int8_t kOfs444Bpp6[15] = {0, -2, -2, -4, -6, -6, -8, -8, -8, -10, -10, -12, -12, -12, -12};
constexpr int8_t kOfs444Bpp8[15] = {2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -10, -12, -12, -12};
constexpr int8_t kOfs444Bpp15[15] = {10, 8, 6, 4, 2, 0, -2, -4, -6, -8, -10, -10, -12, -12, -12};
constexpr int8_t kOfs420Bpp4[15] = {2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -12, -12, -12, -12};

int8_t interpolate(int32_t bpp_low, int8_t low, int32_t bpp_high, int8_t high, int32_t bpp) {
  return int8_t(low + ceil_div((high - low) * (bpp - bpp_low), bpp_high - bpp_low));
}

// One range's BPG offset from the anchors around `bpp` (the integer PPS bpp, doubled for native 4:2:0).
int8_t range_offset(bool native_420, int32_t bpp, uint32_t range) {
  if (native_420) {
    // Anchors at 8, 10, 12, 16 (doubled) bpp: 4 bpp, 5 and 6 bpp (= 4:4:4 8 bpp), 8 bpp (= 4:4:4 15 bpp).
    if (bpp <= 8) return kOfs420Bpp4[range];
    if (bpp < 10) return interpolate(8, kOfs420Bpp4[range], 10, kOfs444Bpp8[range], bpp);
    if (bpp < 12) return interpolate(10, kOfs444Bpp8[range], 12, kOfs444Bpp8[range], bpp);
    if (bpp < 16) return interpolate(12, kOfs444Bpp8[range], 16, kOfs444Bpp15[range], bpp);
    return kOfs444Bpp15[range];
  }
  // 4:4:4 anchors at 6, 8, 12 (the same list as 8), 15 bpp.
  if (bpp <= 6) return kOfs444Bpp6[range];
  if (bpp < 8) return interpolate(6, kOfs444Bpp6[range], 8, kOfs444Bpp8[range], bpp);
  if (bpp < 12) return interpolate(8, kOfs444Bpp8[range], 12, kOfs444Bpp8[range], bpp);
  if (bpp < 15) return interpolate(12, kOfs444Bpp8[range], 15, kOfs444Bpp15[range], bpp);
  return kOfs444Bpp15[range];
}

struct QpTable {
  const uint8_t* min;
  const uint8_t* max;
  uint32_t columns;
};

QpTable qp_table(bool native_420, uint8_t bpc) {
  using namespace dsc;
  if (native_420) {
    if (bpc == 8) return {&kMinQp420Bpc8[0][0], &kMaxQp420Bpc8[0][0], 17};
    if (bpc == 10) return {&kMinQp420Bpc10[0][0], &kMaxQp420Bpc10[0][0], 23};
    return {&kMinQp420Bpc12[0][0], &kMaxQp420Bpc12[0][0], 29};
  }
  if (bpc == 8) return {&kMinQp444Bpc8[0][0], &kMaxQp444Bpc8[0][0], 37};
  if (bpc == 10) return {&kMinQp444Bpc10[0][0], &kMaxQp444Bpc10[0][0], 49};
  return {&kMinQp444Bpc12[0][0], &kMaxQp444Bpc12[0][0], 61};
}

// Version 13+ computed rate control (12.10.3).
DscStatus computed_rc(DscConfig& c) {
  const int32_t bpp = c.bits_per_pixel >> 4, frac = c.bits_per_pixel & 15;
  const int32_t bpc = c.bpc, qp_modifier = 2 * (bpc - 8);
  const int32_t sh = c.slice_height;
  int32_t first_line = sh >= 8 ? 12 + 9 * min_of<int32_t>(34, sh - 8) / 100 : 2 * (sh - 1);
  const int32_t limit = 3 * (3 * bpc + (c.convert_rgb ? 0 : 2)) - 3 * bpp;
  first_line = max_of<int32_t>(0, min_of(first_line, limit));
  c.first_line_bpg_offset = uint8_t(first_line);
  if (c.native_420) {
    c.second_line_bpg_offset = uint8_t(sh >= 8 ? 12 : 2 * (sh - 1));
    c.second_line_offset_adj = 512;
    c.nsl_bpg_offset = sh > 1 ? uint16_t(div_up(uint64_t{c.second_line_bpg_offset} << 11, uint64_t(sh - 1))) : 0;
  }
  if (bpp >= 12) {
    c.initial_offset = 2048;
  } else if (bpp >= 10) {
    c.initial_offset = uint16_t(5632 - div_up(uint64_t(bpp - 10) * 3584, 2));
  } else if (bpp >= 8) {
    c.initial_offset = uint16_t(6144 - div_up(uint64_t(bpp - 8) * 512, 2));
  } else {
    c.initial_offset = 6144;
  }
  if (bpp <= 0) [[unlikely]] return DscStatus::BadBpp;
  c.initial_xmit_delay = uint16_t(div_up(kModelSize, 2u * uint32_t(bpp)));
  c.flatness_min_qp = uint8_t(3 + qp_modifier);
  c.flatness_max_qp = uint8_t(12 + qp_modifier);
  c.rc_quant_incr_limit0 = uint8_t(11 + qp_modifier);
  c.rc_quant_incr_limit1 = uint8_t(11 + qp_modifier);
  const QpTable table = qp_table(c.native_420, c.bpc);
  const int32_t column = c.native_420 ? bpp - 8 : 2 * (bpp - 6) + (frac >= 8 ? 1 : 0);
  if (column < 0 || uint32_t(column) >= table.columns) [[unlikely]] return DscStatus::NoRcParameters;
  for (uint32_t range = 0; range < 15; ++range) {
    c.rc_range[range].min_qp = table.min[range * table.columns + uint32_t(column)];
    c.rc_range[range].max_qp = table.max[range * table.columns + uint32_t(column)];
    c.rc_range[range].bpg_offset = range_offset(c.native_420, bpp, range);
  }
  return DscStatus::Ok;
}

// Below version 13 (and DSI DSC 1.1 panels): the recommended sets of the companion's sections 3 and 4.
DscStatus table_rc(const DisplayInfo& info, DscConfig& c) {
  if ((c.bits_per_pixel & 15) != 0) [[unlikely]] return DscStatus::NoRcParameters;
  const uint32_t bpp = c.bits_per_pixel >> 4;
  const bool pre_scr = info.version < 13 && (bpp == 8 || bpp == 12) && (c.bpc == 8 || c.bpc == 10 || c.bpc == 12);
  const dsc::DscRcPreset* found = nullptr;
  if (pre_scr) {
    for (const dsc::DscRcPreset& p : dsc::kRcPresetsDsc11PreScr) found = p.bpp == bpp && p.bpc == c.bpc ? &p : found;
  } else {
    for (const dsc::DscRcPreset& p : dsc::kRcPresetsDsc12) found = p.bpp == bpp && p.bpc == c.bpc ? &p : found;
  }
  if (found == nullptr) [[unlikely]] return DscStatus::NoRcParameters;
  c.initial_xmit_delay = found->initial_xmit_delay;
  c.first_line_bpg_offset = found->first_line_bpg_offset;
  c.initial_offset = found->initial_offset;
  c.flatness_min_qp = found->flatness_min_qp;
  c.flatness_max_qp = found->flatness_max_qp;
  c.rc_quant_incr_limit0 = found->quant_incr_limit0;
  c.rc_quant_incr_limit1 = found->quant_incr_limit1;
  for (uint32_t range = 0; range < 15; ++range) c.rc_range[range] = found->ranges[range];
  return DscStatus::Ok;
}

// The derived values (VESA DSC 1.2, 12.10.3).
DscStatus derive(DscConfig& c) {
  const bool halved = c.native_420 || c.native_422;
  const uint64_t width = halved ? c.slice_width / 2u : c.slice_width;
  const uint64_t groups_per_line = div_up(width, 3);
  const uint64_t chunk = div_up(width * c.bits_per_pixel, 8 * 16);
  if (chunk == 0 || chunk > 0xFFFF || groups_per_line == 0) [[unlikely]] return DscStatus::RcOutOfRange;
  c.slice_chunk_size = uint16_t(chunk);
  const uint64_t bpc4 = 4u * c.bpc;
  uint64_t extra = c.convert_rgb ? 3 * (c.mux_word_size + (bpc4 + 4) - 2)
                   : c.native_422 ? 4u * c.mux_word_size + (bpc4 + 4) + 3 * bpc4 - 2
                                  : 3u * c.mux_word_size + (bpc4 + 4) + 2 * bpc4 - 2;
  const uint64_t slice_bits = 8 * chunk * c.slice_height;
  while (extra > 0 && (slice_bits - extra) % c.mux_word_size != 0) --extra;
  uint64_t initial_scale = c.initial_scale_value;
  if (groups_per_line + 8 < initial_scale) initial_scale = groups_per_line + 8;
  c.initial_scale_value = uint8_t(initial_scale);
  const uint64_t decrement = initial_scale > 8 ? groups_per_line / (initial_scale - 8) : 4095;
  if (decrement > 4095) [[unlikely]] return DscStatus::RcOutOfRange;
  c.scale_decrement_interval = uint16_t(decrement);
  const uint64_t xmit_bits = (uint64_t{c.initial_xmit_delay} * c.bits_per_pixel + 8) / 16;
  if (xmit_bits > c.rc_model_size + extra) [[unlikely]] return DscStatus::RcOutOfRange;
  const uint64_t final_offset = c.rc_model_size - xmit_bits + extra;
  if (final_offset >= c.rc_model_size) [[unlikely]] return DscStatus::RcOutOfRange;
  c.final_offset = uint16_t(final_offset);
  const uint64_t final_scale = 8u * c.rc_model_size / (c.rc_model_size - final_offset);
  const uint64_t nfl = c.slice_height > 1 ? div_up(uint64_t{c.first_line_bpg_offset} << 11, c.slice_height - 1u) : 0;
  if (nfl > 0xFFFF) [[unlikely]] return DscStatus::RcOutOfRange;
  c.nfl_bpg_offset = uint16_t(nfl);
  if (c.initial_offset > c.rc_model_size + extra) [[unlikely]] return DscStatus::RcOutOfRange;
  const uint64_t slice_bpg = div_up((c.rc_model_size - c.initial_offset + extra) << 11, groups_per_line * c.slice_height);
  if (slice_bpg > 0xFFFF) [[unlikely]] return DscStatus::RcOutOfRange;
  c.slice_bpg_offset = uint16_t(slice_bpg);
  uint64_t increment = 0;
  if (final_scale > 9) {
    const uint64_t divisor = (nfl + slice_bpg) * (final_scale - 9);
    if (divisor == 0) [[unlikely]] return DscStatus::RcOutOfRange;
    increment = final_offset * 2048 / divisor;
  }
  if (increment > 0xFFFF) [[unlikely]] return DscStatus::RcOutOfRange;
  c.scale_increment_interval = uint16_t(increment);
  const uint64_t rbs_min = c.rc_model_size - c.initial_offset + div_up(uint64_t{c.initial_xmit_delay} * c.bits_per_pixel, 16) +
                           groups_per_line * c.first_line_bpg_offset;
  const uint64_t hrd_delay = div_up(rbs_min * 16, c.bits_per_pixel);
  if (hrd_delay < c.initial_xmit_delay || hrd_delay - c.initial_xmit_delay > 0xFFFF) [[unlikely]] return DscStatus::RcOutOfRange;
  c.initial_dec_delay = uint16_t(hrd_delay - c.initial_xmit_delay);
  return DscStatus::Ok;
}

}  // namespace

const char* dsc_status_name(DscStatus status) {
  switch (status) {
    case DscStatus::Ok: return "ok";
    case DscStatus::NotSupported: return "no DSC";
    case DscStatus::BadBpc: return "bpc not supported";
    case DscStatus::BadBpp: return "bpp not supported";
    case DscStatus::BadFormat: return "format not supported";
    case DscStatus::BadSliceCount: return "no usable slice count";
    case DscStatus::SliceTooSmall: return "slice too small";
    case DscStatus::SliceTooTall: return "slice too tall";
    case DscStatus::NoRcParameters: return "no rate-control parameters";
    case DscStatus::RcOutOfRange: return "rate-control value out of range";
    case DscStatus::BranchLimit: return "branch device limit";
    case DscStatus::NoEngine: return "no DSC engine";
    case DscStatus::NoSuchPipe: return "no such pipe";
    case DscStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

bool dsc_supported(const DisplayInfo& info) { return info.version >= 11 && info.has_dsc; }

bool dsc_bpc_supported(const DisplayInfo& info, uint8_t bpc) {
  const uint8_t top = info.version >= 12 ? 12 : 10;
  return dsc_supported(info) && bpc >= 8 && bpc <= top;
}

uint8_t dsc_source_minor(const DisplayInfo& info) { return info.version >= 14 ? 2 : 1; }

bool dsc_bpp_supported(const DisplayInfo& info, uint32_t bpp_x16, uint32_t sink_step_x16) {
  if (!dsc_supported(info)) return false;
  const uint32_t top = info.version >= 13 ? 27u : 23u;
  if (bpp_x16 < 8 * 16 || bpp_x16 > top * 16) return false;
  if (info.version < 14) {
    if (bpp_x16 % 16 != 0) return false;
    if (info.version >= 13) return true;
    const uint32_t bpp = bpp_x16 / 16;
    // The VESA table values (6 is below the minimum of 8).
    return bpp == 8 || bpp == 10 || bpp == 12 || bpp == 15;
  }
  const uint32_t step = sink_step_x16 == 0 || sink_step_x16 > 16 ? 16 : sink_step_x16;
  return bpp_x16 % step == 0;
}

uint32_t dsc_max_bpp_x16(const DisplayInfo& info, uint32_t hdisplay, uint8_t joined_pipes, uint32_t clock_khz, uint32_t max_cdclk_khz) {
  if (hdisplay == 0 || (joined_pipes != 1 && joined_pipes != 2 && joined_pipes != 4)) [[unlikely]] return 0;
  const uint64_t ram_bits = info.version >= 13 ? 17280u * 8 : info.version >= 11 ? 7680u * 8 : 6144u * 8;
  uint64_t limit = ram_bits * 16 * joined_pipes / hdisplay;
  if (joined_pipes >= 2) {
    if (clock_khz == 0) [[unlikely]] return 0;
    const uint64_t interface_bits = info.version >= 14 ? 36 : 24;
    limit = min_of<uint64_t>(limit, uint64_t{max_cdclk_khz} * 2 * interface_bits * 16 * (joined_pipes / 2u) / clock_khz);
  }
  if (joined_pipes == 4) limit = min_of<uint64_t>(limit, uint64_t{4} * 72 * 512 * 16 / hdisplay);
  return limit > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(limit);
}

DscStatus dsc_min_slices(const DscSliceRequest& q, uint32_t* slices) {
  *slices = 0;
  if ((q.branch_throughput_khz != 0 && q.clock_khz > q.branch_throughput_khz) ||
      (q.branch_max_line_width != 0 && q.hdisplay > q.branch_max_line_width)) [[unlikely]] {
    return DscStatus::BranchLimit;
  }
  if (q.edp) {
    if (q.edp_max_slices == 0) [[unlikely]] return DscStatus::BadSliceCount;
    *slices = q.edp_max_slices;
    return DscStatus::Ok;
  }
  if (q.sink_slice_throughput_khz == 0 || q.sink_max_slice_width == 0) [[unlikely]] return DscStatus::BadSliceCount;
  uint32_t n = uint32_t(div_up(q.clock_khz, q.sink_slice_throughput_khz));
  if (uint64_t{q.clock_khz} * 100 >= uint64_t{q.max_cdclk_khz} * 85) n = max_of(n, 2u);
  n = max_of(n, uint32_t(div_up(q.hdisplay, q.sink_max_slice_width)));
  *slices = n;
  return DscStatus::Ok;
}

uint8_t dsc_engines_per_pipe(const DisplayInfo& info, uint32_t slices, uint8_t joined_pipes) {
  if ((joined_pipes != 1 && joined_pipes != 2 && joined_pipes != 4) || slices == 0 || slices % joined_pipes != 0) return 0;
  const uint32_t per_pipe = slices / joined_pipes;
  if (per_pipe == 1) return joined_pipes == 1 ? 1 : 0;
  if (per_pipe == 2 || per_pipe == 4) return 2;
  if (per_pipe == 3) return info.platform == Platform::Battlemage && joined_pipes == 4 ? 3 : 0;
  return 0;
}

DscStatus dsc_choose_slices(const DisplayInfo& info, const DscSliceRequest& request, uint32_t* slices, uint8_t* engines_per_pipe) {
  *slices = 0;
  *engines_per_pipe = 0;
  uint32_t minimum = 0;
  const DscStatus status = dsc_min_slices(request, &minimum);
  if (status != DscStatus::Ok) [[unlikely]] return status;
  for (uint32_t n = minimum; n < 32; ++n) {
    if (((request.sink_slice_mask >> n) & 1u) == 0 || request.hdisplay % n != 0) continue;
    const uint8_t engines = dsc_engines_per_pipe(info, n, request.joined_pipes);
    if (engines == 0) continue;
    *slices = n;
    *engines_per_pipe = engines;
    return DscStatus::Ok;
  }
  return DscStatus::BadSliceCount;
}

uint32_t dsc_dp_slice_height(uint32_t height) {
  for (uint32_t h = 108; h <= height; h += 2) {
    if (height % h == 0) return h;
  }
  return 2;
}

DscStatus dsc_compute(const DisplayInfo& info, const DscInput& in, DscConfig* out) {
  *out = DscConfig{};
  if (!dsc_supported(info)) [[unlikely]] return DscStatus::NotSupported;
  if (!dsc_bpc_supported(info, in.bpc)) [[unlikely]] return DscStatus::BadBpc;
  if (!dsc_bpp_supported(info, in.bpp_x16, 1)) [[unlikely]] return DscStatus::BadBpp;
  const bool native_420 = in.output == DscOutput::Ycbcr420;
  if (native_420 && info.version < 14) [[unlikely]] return DscStatus::BadFormat;
  if (in.width == 0 || in.height == 0 || in.width > 0xFFFF || in.height > 0xFFFF) [[unlikely]] return DscStatus::BadSliceCount;
  if (in.slices == 0 || in.width % in.slices != 0 || dsc_engines_per_pipe(info, in.slices, in.joined_pipes) != in.engines_per_pipe)
      [[unlikely]] {
    return DscStatus::BadSliceCount;
  }
  DscConfig c;
  c.slices = in.slices;
  c.engines_per_pipe = in.engines_per_pipe;
  c.joined_pipes = in.joined_pipes;
  c.pic_width = uint16_t(in.width);
  c.pic_height = uint16_t(in.height);
  c.slice_width = uint16_t(div_up(in.width, in.slices));
  const uint32_t slice_height = in.vbt_slice_height != 0 ? in.vbt_slice_height : dsc_dp_slice_height(in.height);
  const uint64_t area = uint64_t{c.slice_width} * slice_height;
  if (native_420) {
    if (slice_height > 4094) [[unlikely]] return DscStatus::SliceTooTall;
    if ((c.slice_width & 1u) != 0 || (slice_height & 1u) != 0 || area < 30000) [[unlikely]] return DscStatus::SliceTooSmall;
  } else {
    if (slice_height > 4095) [[unlikely]] return DscStatus::SliceTooTall;
    if (area < 15000) [[unlikely]] return DscStatus::SliceTooSmall;
  }
  if (in.height % slice_height != 0) [[unlikely]] return DscStatus::BadSliceCount;
  c.slice_height = uint16_t(slice_height);
  c.bpc = in.bpc;
  c.convert_rgb = in.output == DscOutput::Rgb;
  c.native_420 = native_420;
  c.bits_per_pixel = uint16_t(in.bpp_x16 * (native_420 ? 2u : 1u));
  const uint8_t sink_minor = in.sink_minor == 0 ? 1 : in.sink_minor;
  c.version_minor = min_of(dsc_source_minor(info), sink_minor);
  c.line_buf_depth = in.dsi ? in.line_buf_depth : min_of<uint8_t>(13, in.line_buf_depth);
  if (c.line_buf_depth < 8) [[unlikely]] return DscStatus::RcOutOfRange;
  c.block_prediction = in.block_prediction;
  c.rc_model_size = kModelSize;
  c.rc_edge_factor = kEdgeFactor;
  c.rc_tgt_offset_high = kTargetOffsetHigh;
  c.rc_tgt_offset_low = kTargetOffsetLow;
  c.mux_word_size = c.bpc <= 10 ? 48 : 64;
  for (uint32_t i = 0; i < 14; ++i) c.rc_buf_thresh[i] = uint16_t(dsc::kRcBufThreshBits[i] / 64u);
  if (c.bits_per_pixel == 6 * 16) {
    c.rc_buf_thresh[12] = 7936 / 64;
    c.rc_buf_thresh[13] = 8000 / 64;
  }
  const bool computed = info.version >= 13 && !(in.dsi && c.version_minor == 1);
  DscStatus status = computed ? computed_rc(c) : table_rc(info, c);
  if (status != DscStatus::Ok) [[unlikely]] return status;
  if (c.initial_offset >= kModelSize) [[unlikely]] return DscStatus::RcOutOfRange;
  c.initial_scale_value = uint8_t(8u * kModelSize / (kModelSize - c.initial_offset));
  status = derive(c);
  if (status != DscStatus::Ok) [[unlikely]] return status;
  if (c.initial_xmit_delay > 0x3FF || c.first_line_bpg_offset > 31 || c.initial_scale_value > 63) [[unlikely]] {
    return DscStatus::RcOutOfRange;
  }
  *out = c;
  return DscStatus::Ok;
}

DscRegisters dsc_registers(const DisplayInfo& info, const DscConfig& c) {
  DscRegisters r;
  const uint32_t engines = c.engines() == 0 ? 1 : c.engines();
  r.pps[0] = reg::DscPps0VerMajor(1) | reg::DscPps0VerMinor(c.version_minor) | reg::DscPps0Bpc(c.bpc) |
             reg::DscPps0LineBufDepth(c.line_buf_depth) | (c.block_prediction ? reg::kDscPps0BlockPrediction.mask() : 0u) |
             (c.convert_rgb ? reg::kDscPps0ColorSpaceConversion.mask() : 0u) | (c.simple_422 ? reg::kDscPps0422Enable.mask() : 0u) |
             (c.vbr ? reg::kDscPps0VbrEnable.mask() : 0u) | (c.version_minor == 2 ? reg::kDscPps0AltIchSel.mask() : 0u) |
             (c.native_420 ? reg::kDscPps0Native420Enable.mask() : 0u) | (c.native_422 ? reg::kDscPps0Native422Enable.mask() : 0u);
  r.pps[1] = reg::DscPps1Bpp(c.bits_per_pixel);
  r.pps[2] = reg::DscPps2PicHeight(c.pic_height) | reg::DscPps2PicWidth(c.pic_width / engines);
  r.pps[3] = reg::DscPps3SliceHeight(c.slice_height) | reg::DscPps3SliceWidth(c.slice_width);
  r.pps[4] = reg::DscPps4InitialXmitDelay(c.initial_xmit_delay) | reg::DscPps4InitialDecDelay(c.initial_dec_delay);
  r.pps[5] = reg::DscPps5ScaleIncInt(c.scale_increment_interval) | reg::DscPps5ScaleDecInt(c.scale_decrement_interval);
  r.pps[6] = reg::DscPps6InitialScaleValue(c.initial_scale_value) | reg::DscPps6FirstLineBpgOffset(c.first_line_bpg_offset) |
             reg::DscPps6FlatnessMinQp(c.flatness_min_qp) | reg::DscPps6FlatnessMaxQp(c.flatness_max_qp);
  r.pps[7] = reg::DscPps7SliceBpgOffset(c.slice_bpg_offset) | reg::DscPps7NflBpgOffset(c.nfl_bpg_offset);
  r.pps[8] = reg::DscPps8FinalOffset(c.final_offset) | reg::DscPps8InitialOffset(c.initial_offset);
  r.pps[9] = reg::DscPps9RcModelSize(c.rc_model_size) | reg::DscPps9RcEdgeFactor(c.rc_edge_factor);
  r.pps[10] = reg::DscPps10RcQuantIncLimit0(c.rc_quant_incr_limit0) | reg::DscPps10RcQuantIncLimit1(c.rc_quant_incr_limit1) |
              reg::DscPps10RcTargetOffHigh(c.rc_tgt_offset_high) | reg::DscPps10RcTargetOffLow(c.rc_tgt_offset_low);
  const uint32_t slice_rows = c.slice_height != 0 ? c.pic_height / c.slice_height : 0;
  r.pps[16] = reg::DscPps16SliceChunkSize(c.slice_chunk_size) | reg::DscPps16SlicePerLine(c.slices / engines) |
              reg::DscPps16SliceRowPerFrame(slice_rows);
  if (info.version >= 14) {
    r.pps[17] = reg::DscPps17SlBpgOffset(c.second_line_bpg_offset);
    r.pps[18] = reg::DscPps18SlOffsetAdj(c.second_line_offset_adj) | reg::DscPps18NslBpgOffset(c.nsl_bpg_offset);
  }
  for (uint32_t i = 0; i < 14; ++i) r.rc_buf_thresh[i / 4] |= uint32_t(c.rc_buf_thresh[i] & 0xFFu) << (8 * (i % 4));
  for (uint32_t i = 0; i < 15; ++i) {
    const dsc::DscRangeEntry& e = c.rc_range[i];
    const uint32_t half = uint32_t(e.min_qp & 0x1Fu) << reg::kRcMinQpShift | uint32_t(e.max_qp & 0x1Fu) << reg::kRcMaxQpShift |
                          (uint32_t(uint8_t(e.bpg_offset)) & 0x3Fu) << reg::kRcBpgOffsetShift;
    r.rc_range[i / 2] |= half << (16 * (i % 2));
  }
  return r;
}

bool dsc_pps_payload(const DscConfig& c, ArrayView<uint8_t> out) {
  if (out.size() < kDscPpsBytes) [[unlikely]] return false;
  for (uint32_t i = 0; i < kDscPpsBytes; ++i) out[i] = 0;
  auto be16 = [&out](uint32_t at, uint32_t value) {
    out[at] = uint8_t(value >> 8);
    out[at + 1] = uint8_t(value);
  };
  // VESA DSC 1.2a, table 4-1.
  out[0] = uint8_t(1u << 4 | (c.version_minor & 0xFu));
  out[3] = uint8_t((c.bpc & 0xFu) << 4 | (c.line_buf_depth & 0xFu));
  out[4] = uint8_t((c.block_prediction ? 1u << 5 : 0u) | (c.convert_rgb ? 1u << 4 : 0u) | (c.simple_422 ? 1u << 3 : 0u) |
                   (c.vbr ? 1u << 2 : 0u) | ((c.bits_per_pixel >> 8) & 3u));
  out[5] = uint8_t(c.bits_per_pixel);
  be16(6, c.pic_height);
  be16(8, c.pic_width);
  be16(10, c.slice_height);
  be16(12, c.slice_width);
  be16(14, c.slice_chunk_size);
  be16(16, c.initial_xmit_delay & 0x3FFu);
  be16(18, c.initial_dec_delay);
  out[21] = uint8_t(c.initial_scale_value & 0x3Fu);
  be16(22, c.scale_increment_interval);
  be16(24, c.scale_decrement_interval & 0xFFFu);
  out[27] = uint8_t(c.first_line_bpg_offset & 0x1Fu);
  be16(28, c.nfl_bpg_offset);
  be16(30, c.slice_bpg_offset);
  be16(32, c.initial_offset);
  be16(34, c.final_offset);
  out[36] = uint8_t(c.flatness_min_qp & 0x1Fu);
  out[37] = uint8_t(c.flatness_max_qp & 0x1Fu);
  be16(38, c.rc_model_size);
  out[40] = uint8_t(c.rc_edge_factor & 0xFu);
  out[41] = uint8_t(c.rc_quant_incr_limit0 & 0x1Fu);
  out[42] = uint8_t(c.rc_quant_incr_limit1 & 0x1Fu);
  out[43] = uint8_t((c.rc_tgt_offset_high & 0xFu) << 4 | (c.rc_tgt_offset_low & 0xFu));
  for (uint32_t i = 0; i < 14; ++i) out[44 + i] = uint8_t(c.rc_buf_thresh[i]);
  for (uint32_t i = 0; i < 15; ++i) {
    const dsc::DscRangeEntry& e = c.rc_range[i];
    be16(58 + 2 * i, uint32_t(e.min_qp & 0x1Fu) << 11 | uint32_t(e.max_qp & 0x1Fu) << 6 | (uint32_t(uint8_t(e.bpg_offset)) & 0x3Fu));
  }
  out[88] = uint8_t((c.native_420 ? 1u << 1 : 0u) | (c.native_422 ? 1u : 0u));
  out[89] = uint8_t(c.second_line_bpg_offset & 0x1Fu);
  be16(90, c.nsl_bpg_offset);
  be16(92, c.second_line_offset_adj);
  return true;
}

bool dsc_pps_sdp(const DscConfig& config, ArrayView<uint8_t> out) {
  if (out.size() < kDscPpsSdpBytes) [[unlikely]] return false;
  out[0] = 0x00;
  out[1] = 0x10;
  out[2] = 0x7F;
  out[3] = 0x00;
  return dsc_pps_payload(config, ArrayView<uint8_t>(out.data() + 4, out.size() - 4));
}

bool dsc_parse_sink_caps(ConstByteView d, DscSinkCaps* out) {
  *out = DscSinkCaps{};
  if (d.size() < kDpcdDscCapsBytes) [[unlikely]] return false;
  DscSinkCaps c;
  c.supported = (d[0x0] & 1u) != 0;
  c.major = d[0x1] & 0xFu;
  c.minor = uint8_t(d[0x1] >> 4);
  // SLICE_CAP_1 bits 0, 1, 3-7: 1, 2, 4, 6, 8, 10, 12 slices; SLICE_CAP_2 bits 0-2: 16, 20, 24.
  static constexpr uint8_t kCap1[8] = {1, 2, 0, 4, 6, 8, 10, 12};
  static constexpr uint8_t kCap2[3] = {16, 20, 24};
  for (uint32_t bit = 0; bit < 8; ++bit) c.slice_mask |= ((d[0x4] >> bit) & 1u) != 0 && kCap1[bit] != 0 ? 1u << kCap1[bit] : 0u;
  for (uint32_t bit = 0; bit < 3; ++bit) c.slice_mask |= ((d[0xD] >> bit) & 1u) != 0 ? 1u << kCap2[bit] : 0u;
  const uint8_t depth = d[0x5] & 0xFu;
  if (depth > 8) [[unlikely]] return false;
  c.line_buf_depth = depth == 8 ? 8 : uint8_t(depth + 9);
  c.block_prediction = (d[0x6] & 1u) != 0;
  c.max_bpp_x16 = d[0x7] | uint32_t(d[0x8] & 3u) << 8;
  c.rgb = (d[0x9] & 1u) != 0;
  c.ycbcr444 = (d[0x9] & 2u) != 0;
  c.simple_422 = (d[0x9] & 4u) != 0;
  c.native_422 = (d[0x9] & 8u) != 0;
  c.native_420 = (d[0x9] & 16u) != 0;
  c.bpc_mask = uint8_t((d[0xA] >> 1) & 7u);
  // Peak throughput codes in megapixels per second (0: not given, 15: 170).
  static constexpr uint16_t kThroughput[16] = {0, 340, 400, 450, 500, 550, 600, 650, 700, 750, 800, 850, 900, 950, 1000, 170};
  c.throughput_444_khz = kThroughput[d[0xB] & 0xFu] * 1000u;
  c.throughput_422_420_khz = kThroughput[d[0xB] >> 4] * 1000u;
  c.max_slice_width = d[0xC] * 320u;
  const uint8_t step = d[0xF] & 7u;
  if (step > 4) [[unlikely]] return false;
  c.bpp_step_x16 = uint8_t(1u << step);
  *out = c;
  return true;
}

bool dsc_read_sink_caps(IDpcdAux& aux, DscSinkCaps* out) {
  uint8_t block[kDpcdDscCapsBytes] = {};
  *out = DscSinkCaps{};
  if (!aux.dpcd_read(kDpcdDscCaps, ByteView(block))) [[unlikely]] return false;
  return dsc_parse_sink_caps(ConstByteView(block), out);
}

bool dsc_sink_enable(IDpcdAux& aux, bool enable) {
  const uint8_t value[1] = {uint8_t(enable ? 1 : 0)};
  return aux.dpcd_write(kDpcdDscEnable, ConstByteView(value));
}

uint32_t dsc_min_cdclk_khz(const DisplayInfo& info, const DscConfig& c, uint32_t pixel_rate_khz, uint32_t htotal, uint32_t clock_khz) {
  if (htotal == 0 || c.engines() == 0) [[unlikely]] return 0;
  const uint64_t bubble_num = uint64_t{htotal} + 14u * c.slices;
  const uint64_t bubbled = uint64_t{pixel_rate_khz} * bubble_num / htotal;
  uint64_t minimum = div_up(bubbled, c.engines());
  if (c.joined_pipes > 1) {
    const uint64_t interface_bits = info.version >= 14 ? 36 : 24;
    const uint64_t target = c.native_420 ? c.bits_per_pixel / 2u : c.bits_per_pixel;
    const uint64_t bpp = div_up(target, 16);
    const uint64_t clock = uint64_t{clock_khz} * bubble_num / htotal;
    minimum = max_of<uint64_t>(minimum, div_up(bpp * clock, 2 * interface_bits));
  }
  return minimum > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(minimum);
}

// ------------------------------------------------------------------ engines

bool IntelDisplaySklDsc::transcoder_engines(uint8_t transcoder) const {
  return info_.version == 11 && (transcoder == kTranscoderEdp || transcoder == kTranscoderDsi0 || transcoder == kTranscoderDsi1);
}

uint32_t IntelDisplaySklDsc::pps_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t pps) const {
  if (pps > 18 || (pps > 10 && pps < 16)) [[unlikely]] return kNone;
  if (transcoder_engines(transcoder)) {
    // DSC A / C: registers 12 and above follow the RC block.
    const uint32_t slot = pps < 12 ? pps : pps + 12;
    if (engine == 0) return reg::kDscaPictureParameterSet0 + 4 * slot;
    if (engine == 1) return reg::kDsccPictureParameterSet0 + 4 * slot;
    return kNone;
  }
  if (!info_.has_pipe(pipe) || (info_.version == 11 && pipe == kPipeA)) [[unlikely]] return kNone;
  if (engine == 0) return reg::IclDsc0Pps(pipe, pps);
  if (engine == 1) return reg::IclDsc1Pps(pipe, pps);
  if (engine == 2 && info_.platform == Platform::Battlemage) return reg::BmgDsc2Pps(pipe, pps);
  return kNone;
}

uint32_t IntelDisplaySklDsc::rc_buf_thresh_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t index) const {
  if (index > 3) [[unlikely]] return kNone;
  if (transcoder_engines(transcoder)) {
    if (engine == 0) return reg::kDscaRcBufThresh0 + 4 * index;
    if (engine == 1) return reg::kDsccRcBufThresh0 + 4 * index;
    return kNone;
  }
  if (!info_.has_pipe(pipe) || (info_.version == 11 && pipe == kPipeA)) [[unlikely]] return kNone;
  if (engine == 0) return reg::IclDsc0RcBufThresh0(pipe) + 4 * index;
  if (engine == 1) return reg::IclDsc1RcBufThresh0(pipe) + 4 * index;
  return kNone;   // DSC2 has no RC registers in the register list (status file)
}

uint32_t IntelDisplaySklDsc::rc_range_offset(uint8_t pipe, uint8_t transcoder, uint8_t engine, uint32_t index) const {
  if (index > 7) [[unlikely]] return kNone;
  if (transcoder_engines(transcoder)) {
    if (engine == 0) return reg::kDscaRcRangeParameters0 + 4 * index;
    if (engine == 1) return reg::kDsccRcRangeParameters0 + 4 * index;
    return kNone;
  }
  if (!info_.has_pipe(pipe) || (info_.version == 11 && pipe == kPipeA)) [[unlikely]] return kNone;
  if (engine == 0) return reg::IclDsc0RcRangeParameters0(pipe) + 4 * index;
  if (engine == 1) return reg::IclDsc1RcRangeParameters0(pipe) + 4 * index;
  return kNone;
}

uint32_t IntelDisplaySklDsc::dss_ctl1(uint8_t pipe, uint8_t transcoder) const {
  if (transcoder_engines(transcoder)) return reg::kDssCtl1;
  return info_.has_pipe(pipe) ? reg::IclPipeDssCtl1(pipe) : kNone;
}

uint32_t IntelDisplaySklDsc::dss_ctl2(uint8_t pipe, uint8_t transcoder) const {
  if (transcoder_engines(transcoder)) return reg::kDssCtl2;
  return info_.has_pipe(pipe) ? reg::IclPipeDssCtl2(pipe) : kNone;
}

DscStatus IntelDisplaySklDsc::enable(uint8_t pipe, uint8_t transcoder, const DscConfig& config) {
  if (!dsc_supported(info_)) [[unlikely]] return DscStatus::NotSupported;
  if (!info_.has_pipe(pipe)) [[unlikely]] return DscStatus::NoSuchPipe;
  const bool by_transcoder = transcoder_engines(transcoder);
  if (!by_transcoder && info_.version == 11 && (pipe == kPipeA || transcoder == kTranscoderA)) [[unlikely]] return DscStatus::NoEngine;
  const uint32_t engines = config.engines_per_pipe;
  if (engines == 0 || engines > 3 || (by_transcoder && engines > 2)) [[unlikely]] return DscStatus::NoEngine;
  for (uint32_t e = 0; e < engines; ++e) {
    if (pps_offset(pipe, transcoder, uint8_t(e), 0) == kNone) [[unlikely]] return DscStatus::NoEngine;
  }
  const uint32_t ctl1 = dss_ctl1(pipe, transcoder), ctl2 = dss_ctl2(pipe, transcoder);
  if (r_.read32(ctl1) == kAllOnes) [[unlikely]] return DscStatus::DeviceNotAnswering;
  const DscRegisters values = dsc_registers(info_, config);
  static constexpr uint8_t kPps[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 16, 17, 18};
  for (uint32_t e = 0; e < engines; ++e) {
    for (const uint8_t n : kPps) {
      if (n >= 17 && info_.version < 14) continue;
      r_.write32(pps_offset(pipe, transcoder, uint8_t(e), n), values.pps[n]);
    }
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t offset = rc_buf_thresh_offset(pipe, transcoder, uint8_t(e), i);
      if (offset != kNone) r_.write32(offset, values.rc_buf_thresh[i]);
    }
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t offset = rc_range_offset(pipe, transcoder, uint8_t(e), i);
      if (offset != kNone) r_.write32(offset, values.rc_range[i]);
    }
  }
  const uint32_t engine_bits = reg::kVdsc0Enable.mask() | reg::kVdsc1Enable.mask() | reg::kVdsc2Enable.mask() |
                               reg::kSmallJoinerConfig3Engines.mask();
  uint32_t enables = reg::kVdsc0Enable.mask();
  enables |= engines >= 2 ? reg::kVdsc1Enable.mask() : 0u;
  enables |= engines == 3 ? reg::kVdsc2Enable.mask() | reg::kSmallJoinerConfig3Engines.mask() : 0u;
  r_.update32(ctl2, engine_bits, enables);
  r_.update32(ctl1, reg::kJoinerEnable.mask(), engines >= 2 ? reg::kJoinerEnable.mask() : 0u);
  return DscStatus::Ok;
}

void IntelDisplaySklDsc::disable(uint8_t pipe, uint8_t transcoder) {
  const uint32_t ctl1 = dss_ctl1(pipe, transcoder), ctl2 = dss_ctl2(pipe, transcoder);
  if (ctl1 == kNone || ctl2 == kNone) [[unlikely]] return;
  r_.write32(ctl1, 0);
  r_.write32(ctl2, 0);
}

bool IntelDisplaySklDsc::enabled(uint8_t pipe, uint8_t transcoder) {
  const uint32_t ctl2 = dss_ctl2(pipe, transcoder);
  if (ctl2 == kNone) return false;
  const uint32_t value = r_.read32(ctl2);
  return value != kAllOnes && (value & reg::kVdsc0Enable.mask()) != 0;
}

}  // namespace hardware::intel_display_skl
