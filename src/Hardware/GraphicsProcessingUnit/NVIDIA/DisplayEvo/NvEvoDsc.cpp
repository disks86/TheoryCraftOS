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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCapClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDscTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"

namespace hardware::nv_evo {
namespace {

using Field = driver::RegisterField;

constexpr uint64_t div_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr bool fits(Field f, uint32_t v) { return f.place(v) >> f.shift == v; }
constexpr bool fits_bits(uint32_t v, uint32_t bits) { return bits >= 32 || v >> bits == 0; }

// ---- Sink capabilities ----

// DPCD 0x06b peak throughput codes (DP 1.4 / 2.0): Mpixel/s for codes 1 to 15; 0 is unknown.
constexpr uint16_t kDpThroughput[16] = {0, 340, 400, 450, 500, 550, 600, 650, 700, 750, 800, 850, 900, 950, 1000, 170};
// DPCD 0x065 line buffer depth codes 0 to 8: 9 to 16 bits, then 8.
constexpr uint8_t kDpLineBuf[9] = {9, 10, 11, 12, 13, 14, 15, 16, 8};
// DPCD 0x06f bits 2:0: the bpp increment, in 1/16.
constexpr uint8_t kDpBppIncrement[5] = {1, 2, 4, 8, 16};
// HDMI DSC_MaxSlices codes 1 to 7: slices and Mpixel/s per slice (HDMI 2.1 SCDS byte 12 bits 3:0); 0 and 8 to 15: no DSC slices.
struct HdmiSlices {
  uint8_t slices;
  uint16_t clock;
};
constexpr HdmiSlices kHdmiSlices[16] = {{0, 0}, {1, 340}, {2, 340}, {4, 340}, {8, 340}, {8, 400}, {12, 400}, {16, 400}};

uint16_t slice_mask_up_to(uint32_t max_slices) {
  uint16_t mask = 0;
  for (uint32_t i = 0; i < 10; ++i) mask |= static_cast<uint16_t>(uint32_t(kNvEvoDscSliceCounts[i] <= max_slices) << i);
  return mask;
}

// ---- Classes ----

// The DSC method set of one core class. FLATNESS, the ICH bits, ENABLE, PPS_HEAD and PPS_DATA are the same in every class; MODE (c57d
// to c87d) and the PPS_CONTROL layout (c97d on moved LOCATION, SIZE and FREQUENCY up a bit) differ.
struct DscClass {
  uint32_t stride = 0;              // per-head method stride
  bool has_mode = false;
  bool has_hdmi = false;            // RASTER_HBLANK_DELAY, HDMI_DSC_HCACTIVE, _HCBLANK (c67d on)
  Field pps_location{}, pps_size{}, pps_frequency{};
  uint32_t location_vsync = 0, location_vblank = 0;
};

template <class C, class P, bool kMode, bool kHdmi>
constexpr DscClass make_class(uint32_t stride) {
  DscClass d;
  d.stride = stride;
  d.has_mode = kMode;
  d.has_hdmi = kHdmi;
  d.pps_location = P::kLocation;
  d.pps_size = P::kSize;
  d.pps_frequency = P::kFrequency;
  d.location_vsync = P::kLocationVsync;
  d.location_vblank = P::kLocationVblank;
  static_assert(C::offset(0) == 0x22d4u && C::kEnable.shift == 0 && C::kFlatnessDetThresh.shift == 6 && C::kForceIchReset.shift == 5 &&
                C::kFullIchErrPrecision.shift == 4 && C::kAutoReset.shift == 3);
  static_assert(P::offset(0) == 0x22d8u && P::kFrequencyEveryFrame == 0);
  return d;
}

namespace n5 = nvd::cc57d;
namespace n6 = nvd::cc67d;
namespace n9 = nvd::cc97d;
static_assert(n5::HeadSetDscControl::kMode.shift == 1 && n5::HeadSetDscControl::kModeDual == 1 && n6::HeadSetDscControl::kModeSingle == 0);
static_assert(n5::HeadSetDscPpsHead::offset(1) == 0x26dcu && n9::HeadSetDscPpsHead::offset(1) == 0x2adcu);
static_assert(n5::HeadSetDscPpsData0::offset(0) == 0x22e0u && n5::HeadSetDscPpsData31::offset(0) == 0x235cu);
static_assert(n9::HeadSetDscPpsData31::offset(1) == 0x2b5cu && nvd::cca7d::HeadSetDscPpsData0::offset(2) == 0x32e0u);
static_assert(n6::HeadSetRasterHblankDelay::offset(0) == 0x2364u && n6::HeadSetHdmiDscHcactive::offset(0) == 0x2368u &&
              n6::HeadSetHdmiDscHcblank::offset(0) == 0x236cu && n9::HeadSetHdmiDscHcblank::offset(1) == 0x2b6cu);
static_assert(n6::HeadSetRasterHblankDelay::kBlankEnd.shift == 16 && n6::HeadSetHdmiDscHcactive::kTriBytes.shift == 16);

bool dsc_class(const NvEvoChip& chip, DscClass& out) {
  switch (chip.classes.core) {
    case 0xc57d: out = make_class<n5::HeadSetDscControl, n5::HeadSetDscPpsControl, true, false>(0x400); return true;
    case 0xc67d: out = make_class<n6::HeadSetDscControl, n6::HeadSetDscPpsControl, true, true>(0x400); return true;
    case 0xc77d: out = make_class<nvd::cc77d::HeadSetDscControl, nvd::cc77d::HeadSetDscPpsControl, true, true>(0x400); return true;
    case 0xc87d: out = make_class<nvd::cc87d::HeadSetDscControl, nvd::cc87d::HeadSetDscPpsControl, true, true>(0x400); return true;
    case 0xc97d: out = make_class<n9::HeadSetDscControl, n9::HeadSetDscPpsControl, false, true>(0x800); return true;
    case 0xca7d: out = make_class<nvd::cca7d::HeadSetDscControl, nvd::cca7d::HeadSetDscPpsControl, false, true>(0x800); return true;
    case 0xcb7d: out = make_class<nvd::ccb7d::HeadSetDscControl, nvd::ccb7d::HeadSetDscPpsControl, false, true>(0x800); return true;
    case 0xcc7d: out = make_class<nvd::ccc7d::HeadSetDscControl, nvd::ccc7d::HeadSetDscPpsControl, false, true>(0x800); return true;
    default: return false;
  }
}

using Ctl = n5::HeadSetDscControl;   // the common DSC_CONTROL fields (checked for every class in make_class)

[[nodiscard]] NvEvoStatus head_check(const NvEvoChip& chip, uint32_t head, DscClass& c) {
  if (!dsc_class(chip, c)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= nv_evo_head_method_count(chip.head_layout)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

[[nodiscard]] NvEvoStatus add_pps(const DscClass& c, uint32_t head, ConstByteView pps, NvEvoMethodList& out) {
  const uint32_t base = 0x22e0u + head * c.stride;
  for (uint32_t w = 0; w < kNvEvoDscPpsBytes / 4; ++w) {
    const ConstByteView b = pps.subview(w * 4u, 4);
    const uint32_t word = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
    if (const NvEvoStatus s = out.add(base + w * 4u, word); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return NvEvoStatus::Ok;
}

struct DscEnable {
  bool auto_reset = false, force_ich_reset = false;
  bool vblank = false;      // PPS location
  uint32_t pps_size = 0;
};

[[nodiscard]] NvEvoStatus add_enable(const DscClass& c, uint32_t head, ConstByteView pps, NvEvoDscMode mode, const DscEnable& e,
                                     NvEvoMethodList& out) {
  if (pps.size() != kNvEvoDscPpsBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  if (mode == NvEvoDscMode::Dual && !c.has_mode) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t flatness = nv_evo_dsc_flatness_threshold(pps[3]);
  if (!fits(Ctl::kFlatnessDetThresh, flatness)) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t control = Ctl::kEnable.place(1) | Ctl::kFullIchErrPrecision.place(1) | Ctl::kAutoReset.place(e.auto_reset) |
                     Ctl::kForceIchReset.place(e.force_ich_reset) | Ctl::kFlatnessDetThresh.place(flatness);
  if (c.has_mode) control |= Ctl::kMode.place(mode == NvEvoDscMode::Dual ? Ctl::kModeDual : Ctl::kModeSingle);
  const uint32_t pps_control = 1u | c.pps_location.place(e.vblank ? c.location_vblank : c.location_vsync) | c.pps_size.place(e.pps_size) |
                               c.pps_frequency.place(0);
  const uint32_t h = head * c.stride;
  if (const NvEvoStatus s = out.add(0x22d4u + h, control); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = out.add(0x22d8u + h, pps_control); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return add_pps(c, head, pps, out);
}

// ---- PPS writer ----

class PpsWriter {
 public:
  explicit PpsWriter(ByteView out) : out_(out) {}
  void byte(uint32_t at, uint32_t v) { out_[at] = static_cast<uint8_t>(v); }
  void be16(uint32_t at, uint32_t v) {
    out_[at] = static_cast<uint8_t>(v >> 8);
    out_[at + 1] = static_cast<uint8_t>(v);
  }

 private:
  ByteView out_;
};

}  // namespace

// ---- Capabilities ----

NvEvoStatus nv_evo_dsc_parse_dpcd(ConstByteView dpcd, NvEvoDscSinkCaps& out) {
  if (dpcd.size() < 16) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoDscSinkCaps c;
  c.supported = (dpcd[0x0] & 0x01u) != 0;
  c.version_major = dpcd[0x1] & 0x0fu;
  c.version_minor = static_cast<uint8_t>(dpcd[0x1] >> 4);
  const uint8_t s1 = dpcd[0x4], s2 = dpcd[0xd];
  // 0x064: bit 0 one slice, 1 two, 3 four, 4 six, 5 eight, 6 ten, 7 twelve; 0x06d: bit 0 sixteen, 1 twenty, 2 twenty-four.
  c.slice_mask = static_cast<uint16_t>((s1 & 0x03u) | (s1 >> 1 & 0x7cu) | uint32_t(s2 & 0x07u) << 7);
  const uint8_t lb = dpcd[0x5] & 0x0fu;
  c.line_buf_depth = lb < 9 ? kDpLineBuf[lb] : 0;
  c.block_prediction = (dpcd[0x6] & 0x01u) != 0;
  c.max_bpp_x16 = static_cast<uint16_t>(dpcd[0x7] | uint32_t(dpcd[0x8] & 0x03u) << 8);
  const uint8_t fmt = dpcd[0x9];
  c.rgb = (fmt & 0x01u) != 0;
  c.ycbcr444 = (fmt & 0x02u) != 0;
  c.simple422 = (fmt & 0x04u) != 0;
  c.native422 = (fmt & 0x08u) != 0;
  c.native420 = (fmt & 0x10u) != 0;
  const uint8_t depth = dpcd[0xa];
  c.bpc_mask = static_cast<uint8_t>((depth >> 1) & 0x07u);   // bit 1 8 bpc, bit 2 10, bit 3 12
  c.peak_throughput_mps = kDpThroughput[dpcd[0xb] & 0x0fu];
  c.max_slice_width = uint32_t(dpcd[0xc]) * 320u;
  const uint8_t inc = dpcd[0xf] & 0x07u;
  c.bpp_increment_x16 = inc < 5 ? kDpBppIncrement[inc] : 1;
  out = c;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dsc_parse_hdmi_scds(ConstByteView block, NvEvoDscSinkCaps& out) {
  if (block.size() < 4) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t tag = block[0] >> 5, length = block[0] & 0x1fu;
  if (length + 1u > block.size()) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool vsdb = tag == 3 && block[1] == 0xd8 && block[2] == 0x5d && block[3] == 0xc4;
  const bool scdb = tag == 7 && block[1] == 0x79;
  if (!vsdb && !scdb) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoDscSinkCaps c;
  // Bytes are numbered as in the block with its header at 0 (OUI or extended tag and two reserved bytes at 1 to 3).
  if (length >= 11 && (block[11] & 0x80u) != 0) {
    const uint8_t b11 = block[11];
    c.supported = true;
    c.version_major = 1;
    c.version_minor = 2;
    c.rgb = c.ycbcr444 = true;
    c.native420 = (b11 & 0x40u) != 0;
    c.bpc_mask = static_cast<uint8_t>(kNvEvoDscBpc8 | (b11 & 0x01u ? kNvEvoDscBpc10 : 0) | (b11 & 0x02u ? kNvEvoDscBpc12 : 0) |
                                      (b11 & 0x04u ? kNvEvoDscBpc16 : 0));
    c.block_prediction = true;   // required of every DSC 1.2 decoder
    if (length >= 12) {
      const HdmiSlices sl = kHdmiSlices[block[12] & 0x0fu];
      c.hdmi_max_frl_rate = static_cast<uint8_t>(block[12] >> 4);
      c.peak_throughput_mps = sl.clock;
      // HDMI 2.1 uses the counts 1, 2, 4, 8, 12 and 16 only.
      c.slice_mask = static_cast<uint16_t>(slice_mask_up_to(sl.slices) & 0b0011010111u);
    }
    if (length >= 13) c.hdmi_total_chunk_kbytes = block[13] & 0x3fu;
  }
  out = c;
  return NvEvoStatus::Ok;
}

NvEvoDscEncoderCaps nv_evo_dsc_encoder_caps(uint32_t capa, uint32_t cape) {
  using A = caps::cc573::PostcompHeadHdrCapa;
  using E = caps::cc573::PostcompHeadHdrCape;
  NvEvoDscEncoderCaps e;
  e.present = A::kDscPresent.take(capa) != 0;
  e.rate_buffer_size = static_cast<uint8_t>(E::kDscRatebufsize.take(cape));
  e.line_buffer_size = static_cast<uint8_t>(E::kDscLinebufsize.take(cape));
  e.native422 = E::kDscNative422.take(cape) != 0;
  e.native420 = E::kDscNative420.take(cape) != 0;
  return e;
}

bool nv_evo_dsc_has_methods(const NvEvoChip& chip) {
  DscClass c;
  return dsc_class(chip, c);
}

bool nv_evo_dsc_has_hdmi(const NvEvoChip& chip) {
  DscClass c;
  return dsc_class(chip, c) && c.has_hdmi;
}

// ---- Slices and the PPS ----

NvEvoStatus nv_evo_dsc_slice_count(const NvEvoChip& chip, const NvEvoDscEncoderCaps& encoder, const NvEvoDscSinkCaps& sink, uint32_t width,
                                   uint32_t pixel_khz, NvEvoDscMode mode, uint32_t& count) {
  if (width == 0 || pixel_khz == 0 || encoder.max_slices == 0 || encoder.max_slice_width == 0) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  uint32_t max_width = encoder.max_slice_width < kNvEvoDscMaxSliceWidth ? encoder.max_slice_width : kNvEvoDscMaxSliceWidth;
  max_width = sink.max_slice_width != 0 && sink.max_slice_width < max_width ? sink.max_slice_width : max_width;
  const uint32_t throughput = sink.peak_throughput_mps != 0 ? sink.peak_throughput_mps : 340u;
  const uint64_t by_width = div_up(width, max_width);
  const uint64_t by_clock = div_up(pixel_khz, uint64_t(throughput) * 1000u);
  const uint64_t needed = by_width > by_clock ? by_width : by_clock;
  const bool dual = mode == NvEvoDscMode::Dual;
  const bool six_ok = !dual || chip.display >= NvEvoDisplayImpl::Ad102;
  for (uint32_t i = 0; i < 10; ++i) {
    const uint32_t n = kNvEvoDscSliceCounts[i];
    const bool usable = (sink.slice_mask >> i & 1u) != 0 && n <= encoder.max_slices && !(dual && n == 1) && (six_ok || n != 6);
    if (usable && n >= needed) {
      count = n;
      return NvEvoStatus::Ok;
    }
  }
  return NvEvoStatus::Unsupported;
}

NvEvoStatus nv_evo_dsc_compute(const NvEvoChip& chip, const NvEvoDscEncoderCaps& encoder, const NvEvoDscSinkCaps& sink,
                               const NvEvoDscRequest& r, NvEvoDscConfig& out) {
  if (!nv_evo_dsc_has_methods(chip) || !encoder.present) [[unlikely]] return NvEvoStatus::Unsupported;
  if (!sink.supported || !sink.rgb || sink.version_major != 1 || sink.version_minor < 1) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool dual = r.mode == NvEvoDscMode::Dual;
  const uint32_t min_width = dual ? 64u : 32u, max_width = dual ? 8192u : 5120u;
  if (r.width < min_width || r.width > max_width || r.height < 8 || r.height > 8192) [[unlikely]] return NvEvoStatus::BadArgument;
  if (r.bpp_x16 < 8u * 16u || r.bpp_x16 > 32u * 16u) [[unlikely]] return NvEvoStatus::BadArgument;
  if (r.slice_height < 8 || r.slice_height > r.height || r.height % r.slice_height != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  // The sink's bpc and bpp limits.
  const uint8_t bpc_bit = r.bpc == 8 ? kNvEvoDscBpc8 : r.bpc == 10 ? kNvEvoDscBpc10 : r.bpc == 12 ? kNvEvoDscBpc12 : r.bpc == 16 ? kNvEvoDscBpc16 : 0;
  if ((sink.bpc_mask & bpc_bit) == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  if (sink.max_bpp_x16 != 0 && r.bpp_x16 > sink.max_bpp_x16) [[unlikely]] return NvEvoStatus::Unsupported;
  if (sink.bpp_increment_x16 > 1 && r.bpp_x16 % sink.bpp_increment_x16 != 0) [[unlikely]] return NvEvoStatus::Unsupported;
  if (r.bpp_x16 >= uint32_t(r.bpc) * 3u * 16u) [[unlikely]] return NvEvoStatus::BadArgument;   // no compression left
  // The recommended set (whole bpp only).
  if (r.bpp_x16 % 16u != 0) [[unlikely]] return NvEvoStatus::Unsupported;
  const NvEvoDscRcSet* set = nullptr;
  for (const NvEvoDscRcSet& s : kNvEvoDscRcSets) {
    if (uint32_t(s.bpp) * 16u == r.bpp_x16 && s.bpc == r.bpc) set = &s;
  }
  if (set == nullptr) [[unlikely]] return NvEvoStatus::Unsupported;

  uint32_t slices = 0;
  if (const NvEvoStatus s = nv_evo_dsc_slice_count(chip, encoder, sink, r.width, r.pixel_khz, r.mode, slices); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }

  NvEvoDscConfig c;
  c.mode = r.mode;
  c.slice_count = slices;
  c.version_major = 1;
  c.version_minor = sink.version_minor < 2 ? sink.version_minor : 2;
  c.bits_per_component = r.bpc;
  // Line buffer: one bit above the component depth, as far as the encoder and the sink hold it.
  uint32_t lb = r.bpc + 1u;
  if (encoder.line_buf_bit_depth != 0 && encoder.line_buf_bit_depth < lb) lb = encoder.line_buf_bit_depth;
  if (sink.line_buf_depth != 0 && sink.line_buf_depth < lb) lb = sink.line_buf_depth;
  if (lb < 8 || lb > 16) [[unlikely]] return NvEvoStatus::Unsupported;
  c.line_buf_depth = static_cast<uint8_t>(lb);
  c.block_pred_enable = sink.block_prediction;
  c.convert_rgb = true;
  c.bits_per_pixel = r.bpp_x16;
  c.pic_width = static_cast<uint16_t>(r.width);
  c.pic_height = static_cast<uint16_t>(r.height);
  c.slice_height = static_cast<uint16_t>(r.slice_height);
  const uint32_t slice_width = static_cast<uint32_t>(div_up(r.width, slices));
  c.slice_width = static_cast<uint16_t>(slice_width);
  c.initial_xmit_delay = set->initial_xmit_delay;
  c.first_line_bpg_offset = set->first_line_bpg_offset;
  c.initial_offset = set->initial_offset;
  c.flatness_min_qp = set->flatness_min_qp;
  c.flatness_max_qp = set->flatness_max_qp;
  c.rc_quant_incr_limit0 = set->rc_quant_incr_limit0;
  c.rc_quant_incr_limit1 = set->rc_quant_incr_limit1;
  for (uint32_t i = 0; i < 14; ++i) c.rc_buf_thresh[i] = static_cast<uint8_t>(kNvEvoDscRcBufThresh[i] >> 6);
  for (uint32_t i = 0; i < 15; ++i) {
    c.rc_range[i].min_qp = set->ranges[i].min_qp;
    c.rc_range[i].max_qp = set->ranges[i].max_qp;
    c.rc_range[i].bpg_offset = set->ranges[i].bpg_offset;
  }

  // The standard's derived values (VESA DSC 1.2 rate-control model; 4:4:4 input, so groups of three pixels).
  const uint64_t bpp = r.bpp_x16, model = c.rc_model_size;
  const uint64_t groups_per_line = div_up(slice_width, 3);
  const uint64_t chunk = div_up(uint64_t(slice_width) * bpp, 8u * 16u);
  if (chunk > 0xffffu) [[unlikely]] return NvEvoStatus::NoSpace;
  c.slice_chunk_size = static_cast<uint16_t>(chunk);
  const uint64_t mux_word = r.bpc <= 10 ? 48u : 64u;
  uint64_t extra_mux = 3u * (mux_word + (4u * r.bpc + 4u) - 2u);
  const uint64_t slice_bits = 8u * chunk * r.slice_height;
  while (extra_mux > 0 && (slice_bits - extra_mux) % mux_word != 0) --extra_mux;

  uint64_t scale = (model << 3) / (model - c.initial_offset);
  if (groups_per_line < scale - 8) scale = groups_per_line + 8;
  if (!fits_bits(static_cast<uint32_t>(scale), 6)) [[unlikely]] return NvEvoStatus::NoSpace;
  c.initial_scale_value = static_cast<uint8_t>(scale);
  const uint64_t decrement = scale > 8 ? groups_per_line / (scale - 8) : 4095u;
  if (decrement > 4095u) [[unlikely]] return NvEvoStatus::NoSpace;
  c.scale_decrement_interval = static_cast<uint16_t>(decrement);

  const uint64_t xmit_bits = (uint64_t(c.initial_xmit_delay) * bpp + 8u) / 16u;
  if (xmit_bits > model + extra_mux) [[unlikely]] return NvEvoStatus::NoSpace;
  const uint64_t final_offset = model - xmit_bits + extra_mux;
  if (final_offset >= model) [[unlikely]] return NvEvoStatus::NoSpace;
  c.final_offset = static_cast<uint16_t>(final_offset);
  const uint64_t final_scale = (model * 8u) / (model - final_offset);

  const uint64_t nfl = r.slice_height > 1 ? div_up(uint64_t(c.first_line_bpg_offset) << 11, r.slice_height - 1u) : 0u;
  const uint64_t groups_total = groups_per_line * r.slice_height;
  const uint64_t slice_bpg = div_up((model - c.initial_offset + extra_mux) << 11, groups_total);
  if (nfl > 0xffffu || slice_bpg > 0xffffu) [[unlikely]] return NvEvoStatus::NoSpace;
  c.nfl_bpg_offset = static_cast<uint16_t>(nfl);
  c.slice_bpg_offset = static_cast<uint16_t>(slice_bpg);
  uint64_t increment = 0;
  if (final_scale > 9) {
    const uint64_t divisor = (nfl + slice_bpg) * (final_scale - 9u);
    if (divisor == 0) [[unlikely]] return NvEvoStatus::NoSpace;
    increment = (final_offset << 11) / divisor;
  }
  if (increment > 0xffffu) [[unlikely]] return NvEvoStatus::NoSpace;
  c.scale_increment_interval = static_cast<uint16_t>(increment);

  const uint64_t rbs_min = model - c.initial_offset + div_up(uint64_t(c.initial_xmit_delay) * bpp, 16u) +
                           groups_per_line * c.first_line_bpg_offset;
  const uint64_t hrd_delay = div_up(rbs_min * 16u, bpp);
  if (hrd_delay < c.initial_xmit_delay || hrd_delay - c.initial_xmit_delay > 0xffffu) [[unlikely]] return NvEvoStatus::NoSpace;
  c.initial_dec_delay = static_cast<uint16_t>(hrd_delay - c.initial_xmit_delay);
  out = c;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dsc_pps(const NvEvoDscConfig& c, ByteView pps) {
  if (pps.size() != kNvEvoDscPpsBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool ok = fits_bits(c.version_major, 4) && fits_bits(c.version_minor, 4) && fits_bits(c.bits_per_component, 5) &&
                  (c.bits_per_component <= 16) && fits_bits(c.line_buf_depth, 5) && (c.line_buf_depth <= 16) &&
                  fits_bits(c.bits_per_pixel, 10) && fits_bits(c.initial_xmit_delay, 10) && fits_bits(c.initial_scale_value, 6) &&
                  fits_bits(c.scale_decrement_interval, 12) && fits_bits(c.first_line_bpg_offset, 5) && fits_bits(c.flatness_min_qp, 5) &&
                  fits_bits(c.flatness_max_qp, 5) && fits_bits(c.rc_edge_factor, 4) && fits_bits(c.rc_quant_incr_limit0, 5) &&
                  fits_bits(c.rc_quant_incr_limit1, 5) && fits_bits(c.rc_tgt_offset_high, 4) && fits_bits(c.rc_tgt_offset_low, 4) &&
                  fits_bits(c.second_line_bpg_offset, 5);
  if (!ok) [[unlikely]] return NvEvoStatus::BadArgument;
  for (const NvEvoDscRcRangeValue& range : c.rc_range) {
    if (!fits_bits(range.min_qp, 5) || !fits_bits(range.max_qp, 5) || range.bpg_offset < -32 || range.bpg_offset > 31) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
  }
  pps.fill(0);
  PpsWriter w(pps);
  w.byte(0, uint32_t(c.version_major) << 4 | c.version_minor);
  w.byte(1, c.pps_identifier);
  // Byte 3: bits per component (16 is coded as 0) and line buffer depth (16 is coded as 0).
  w.byte(3, uint32_t(c.bits_per_component & 0x0fu) << 4 | (c.line_buf_depth & 0x0fu));
  w.byte(4, uint32_t(c.block_pred_enable) << 5 | uint32_t(c.convert_rgb) << 4 | uint32_t(c.simple422) << 3 | uint32_t(c.vbr_enable) << 2 |
                (c.bits_per_pixel >> 8 & 0x03u));
  w.byte(5, c.bits_per_pixel & 0xffu);
  w.be16(6, c.pic_height);
  w.be16(8, c.pic_width);
  w.be16(10, c.slice_height);
  w.be16(12, c.slice_width);
  w.be16(14, c.slice_chunk_size);
  w.be16(16, c.initial_xmit_delay);
  w.be16(18, c.initial_dec_delay);
  w.byte(21, c.initial_scale_value);
  w.be16(22, c.scale_increment_interval);
  w.be16(24, c.scale_decrement_interval);
  w.byte(27, c.first_line_bpg_offset);
  w.be16(28, c.nfl_bpg_offset);
  w.be16(30, c.slice_bpg_offset);
  w.be16(32, c.initial_offset);
  w.be16(34, c.final_offset);
  w.byte(36, c.flatness_min_qp);
  w.byte(37, c.flatness_max_qp);
  w.be16(38, c.rc_model_size);
  w.byte(40, c.rc_edge_factor);
  w.byte(41, c.rc_quant_incr_limit0);
  w.byte(42, c.rc_quant_incr_limit1);
  w.byte(43, uint32_t(c.rc_tgt_offset_high) << 4 | c.rc_tgt_offset_low);
  for (uint32_t i = 0; i < 14; ++i) w.byte(44 + i, c.rc_buf_thresh[i]);
  for (uint32_t i = 0; i < 15; ++i) {
    const NvEvoDscRcRangeValue& range = c.rc_range[i];
    w.be16(58 + i * 2, uint32_t(range.min_qp) << 11 | uint32_t(range.max_qp) << 6 | (static_cast<uint32_t>(range.bpg_offset) & 0x3fu));
  }
  w.byte(88, uint32_t(c.native420) << 1 | uint32_t(c.native422));
  w.byte(89, c.second_line_bpg_offset);
  w.be16(90, c.nsl_bpg_offset);
  w.be16(92, c.second_line_offset_adj);
  return NvEvoStatus::Ok;
}

// ---- Methods ----

NvEvoStatus nv_evo_dsc_dp_methods(const NvEvoChip& chip, uint32_t head, ConstByteView pps, NvEvoDscMode mode, NvEvoMethodList& out) {
  DscClass c;
  if (const NvEvoStatus s = head_check(chip, head, c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  DscEnable e;
  e.auto_reset = false;
  e.force_ich_reset = true;
  e.vblank = false;
  e.pps_size = 0x1f;   // 32 words - 1
  if (const NvEvoStatus s = add_enable(c, head, pps, mode, e, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // The DP 1.4 PPS secondary data packet header: SDP ID 0, type 0x10 (PPS), payload length - 1 = 0x7f, 0.
  return out.add(0x22dcu + head * c.stride, 0x00u | 0x10u << 8 | 0x7fu << 16 | 0x00u << 24);
}

NvEvoStatus nv_evo_dsc_hdmi_methods(const NvEvoChip& chip, uint32_t head, ConstByteView pps, NvEvoDscMode mode, const NvEvoHdmiDscLine& line,
                                    NvEvoMethodList& out) {
  DscClass c;
  if (const NvEvoStatus s = head_check(chip, head, c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!c.has_hdmi) [[unlikely]] return NvEvoStatus::Unsupported;
  if (!fits_bits(line.hcactive_bytes, 16) || !fits_bits(line.hcactive_tri_bytes, 16) || !fits_bits(line.hcblank_tri_bytes, 16)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  DscEnable e;
  e.auto_reset = true;
  e.force_ich_reset = false;
  e.vblank = true;
  e.pps_size = 0x21;   // the CVTEM extended metadata packet, 136 bytes
  if (const NvEvoStatus s = add_enable(c, head, pps, mode, e, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t h = head * c.stride;
  if (const NvEvoStatus s = out.add(0x22dcu + h, 0x7fu); s != NvEvoStatus::Ok) [[unlikely]] return s;   // EMP type; the rest is the hardware's
  if (const NvEvoStatus s = out.add(0x2368u + h, line.hcactive_bytes | line.hcactive_tri_bytes << 16); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return out.add(0x236cu + h, line.hcblank_tri_bytes);
}

NvEvoStatus nv_evo_hdmi_dsc_line(const NvEvoHdmiDscLineInput& in, NvEvoHdmiDscLine& out) {
  if (in.slice_count == 0 || in.slice_width == 0 || in.bpp_x16 == 0 || in.hactive == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t bytes = uint64_t(in.slice_count) * div_up(uint64_t(in.bpp_x16) * in.slice_width, 8u * 16u);
  const uint64_t tri = div_up(bytes, 3);
  uint64_t blank = div_up(tri * in.hblank, in.hactive);
  blank = blank > in.audio_min_tri_bytes ? blank : in.audio_min_tri_bytes;
  const uint64_t used = (tri * 3u + 1u) / 2u;   // 1.5 * hcActive, rounded up
  if (in.frl_chars_per_line <= used) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t left = in.frl_chars_per_line - used;
  blank = blank < left ? blank : left;
  blank &= ~uint64_t{3};
  if (blank == 0 || bytes > 0xffffu || tri > 0xffffu || blank > 0xffffu) [[unlikely]] return NvEvoStatus::BadArgument;
  out.hcactive_bytes = static_cast<uint32_t>(bytes);
  out.hcactive_tri_bytes = static_cast<uint32_t>(tri);
  out.hcblank_tri_bytes = static_cast<uint32_t>(blank);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dsc_hblank_delay(const NvEvoHblankDelayInput& in, uint32_t& blank_start, uint32_t& blank_end) {
  if (in.pixel_hz == 0 || in.frl_lane_rate_bps < 6 || in.htotal == 0 || in.blank_start_x + 2u > in.htotal || in.blank_end_x >= in.htotal) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  const bool dual = in.mode == NvEvoDscMode::Dual;
  const uint64_t hblank = uint64_t(in.htotal) - in.blank_start_x + in.blank_end_x;
  // pixel_hz * hcblank / (lane / 6), rounded up; the product stays below 2^64 for any 16-bit hcBlank and a clock below 2^47 Hz.
  uint64_t hblank_min = div_up(in.pixel_hz * in.hcblank_tri_bytes * 6u, in.frl_lane_rate_bps);
  if (dual) hblank_min = div_up(hblank_min, 2);
  const uint64_t by_ratio = div_up(uint64_t(in.htotal) * in.ratio_x1000, 1000u);
  uint64_t target = hblank_min > by_ratio ? hblank_min : by_ratio;
  if (dual) target = (target + 1u) & ~uint64_t{1};
  const uint64_t start = uint64_t(in.htotal) - in.blank_start_x - 2u;
  if (target + start < hblank) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t end = target - hblank + start;
  if (start > 0xffffu || end > 0xffffu) [[unlikely]] return NvEvoStatus::BadArgument;
  blank_start = static_cast<uint32_t>(start);
  blank_end = static_cast<uint32_t>(end);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_dsc_hblank_delay_method(const NvEvoChip& chip, uint32_t head, uint32_t blank_start, uint32_t blank_end, NvEvoMethodList& out) {
  DscClass c;
  if (const NvEvoStatus s = head_check(chip, head, c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!c.has_hdmi) [[unlikely]] return NvEvoStatus::Unsupported;
  if (!fits_bits(blank_start, 16) || !fits_bits(blank_end, 16)) [[unlikely]] return NvEvoStatus::BadArgument;
  return out.add(0x2364u + head * c.stride, blank_start | blank_end << 16);
}

NvEvoStatus nv_evo_dsc_disable(const NvEvoChip& chip, uint32_t head, NvEvoMethodList& out) {
  DscClass c;
  if (const NvEvoStatus s = head_check(chip, head, c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t h = head * c.stride;
  if (const NvEvoStatus s = out.add(0x22d4u + h, 0); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return out.add(0x22d8u + h, 0);
}

NvEvoStatus nv_evo_dsc_dp_sink_enable(IDpcdAux& aux, bool enable) {
  uint8_t value = 0;
  if (!aux.dpcd_read(kNvEvoDpcdDscEnable, ByteView(&value, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  const uint8_t next = static_cast<uint8_t>((value & 0xfeu) | uint32_t(enable));
  if (next == value) return NvEvoStatus::Ok;
  if (!aux.dpcd_write(kNvEvoDpcdDscEnable, ConstByteView(&next, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
