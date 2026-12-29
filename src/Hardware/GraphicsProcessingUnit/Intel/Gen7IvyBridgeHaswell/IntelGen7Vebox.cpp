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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vebox.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kBatchBufferEnd = 0x05000000u, kNoop = 0;

// A signed value into a two's-complement field of `bits`, or false when it does not fit.
bool place_signed(int32_t value, uint32_t bits, uint32_t* out) {
  const int32_t lo = -(int32_t(1) << (bits - 1)), hi = (int32_t(1) << (bits - 1)) - 1;
  if (value < lo || value > hi) [[unlikely]] return false;
  *out = uint32_t(value) & ((1u << bits) - 1u);
  return true;
}

bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1u)) == 0; }

bool table_page_ok(uint32_t address) { return address != 0 && aligned(address, veb::kTablePage); }

}  // namespace

uint32_t vebox_format_code(VeboxFormat format) {
  constexpr uint32_t kCodes[] = {vebox::kFormatPlanar4208, vebox::kFormatYcrcbNormal, vebox::kFormatPacked444a8,
                                 vebox::kFormatR8g8b8a8UnormSrgb};
  return kCodes[uint32_t(format) & 3u];
}

bool vebox_format_is_yuv(VeboxFormat format) { return format != VeboxFormat::Rgba; }

uint32_t vebox_bytes_per_pixel(VeboxFormat format) {
  constexpr uint32_t kBytes[] = {1, 2, 4, 4};
  return kBytes[uint32_t(format) & 3u];
}

MemStatus check_vebox_surface(const VeboxSurface& s) {
  if (uint32_t(s.format) > uint32_t(VeboxFormat::Rgba)) [[unlikely]] return MemStatus::BadArgument;
  if (s.address == 0 || s.width == 0 || s.height == 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.width > veb::kMaxDimension || s.height > veb::kMaxDimension) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t allocated = s.surface_width != 0 ? s.surface_width : s.width;
  if (allocated < s.width || allocated > veb::kMaxDimension) [[unlikely]] return MemStatus::BadArgument;
  if (s.pitch == 0 || s.pitch > veb::kMaxPitch) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t row_bytes = uint64_t(allocated) * vebox_bytes_per_pixel(s.format);
  if (s.pitch < row_bytes) [[unlikely]] return MemStatus::BadArgument;
  if (s.tiled && (!aligned(s.address, veb::kTileBytes) || s.pitch % veb::kYTileWidth != 0)) [[unlikely]] return MemStatus::BadArgument;
  uint64_t rows = s.height;
  if (s.format == VeboxFormat::Nv12) {
    // The interleaved CbCr plane: half the rows, on an even row at or below the last luma row, inside the row field.
    if (s.chroma_row < s.height || (s.chroma_row & 1u) != 0 || s.chroma_row >= veb::kMaxRow) [[unlikely]] return MemStatus::BadArgument;
    rows = uint64_t(s.chroma_row) + (s.height + 1u) / 2u;
  } else if (s.chroma_row != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (uint64_t(s.address) + rows * s.pitch > (uint64_t(1) << 32)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus veb_state(IntelMemCommandWriter& w, const VebStateFlags& f, const VeboxTables& t) {
  if (f.output_select != veb::kOutputBothFrames && f.output_select != veb::kOutputPreviousOnly &&
      f.output_select != veb::kOutputCurrentOnly) [[unlikely]]
    return MemStatus::BadArgument;
  if (!table_page_ok(t.dndi) || !table_page_ok(t.iecp) || !table_page_ok(t.gamut) || !table_page_ok(t.vertex)) [[unlikely]]
    return MemStatus::BadArgument;
  if (!w.room(vebox::kVebStateDwords)) [[unlikely]] return MemStatus::NoSpace;
  // State surface control (bits 31:26) 0, pipe synchronisation on, the two downsampling methods 1 (the source's values).
  const uint32_t dw1 = (f.output_select << veb::kOutputSelectShift) | veb::kDownsample444To422 | veb::kDownsample422To420 |
                       (f.first_frame ? veb::kFirstFrame : 0u) | (f.deinterlace ? veb::kDeinterlace : 0u) |
                       (f.denoise ? veb::kDenoise : 0u) | (f.iecp ? veb::kIecp : 0u);
  const uint32_t words[vebox::kVebStateDwords] = {vebox::kVebStateHeader, dw1, t.dndi, t.iecp, t.gamut, t.vertex};
  return w.emit(ArrayView<const uint32_t>(words, vebox::kVebStateDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus veb_surface_state(IntelMemCommandWriter& w, const VeboxSurface& s, bool output) {
  if (const MemStatus st = check_vebox_surface(s); st != MemStatus::Ok) [[unlikely]] return st;
  if (!w.room(vebox::kVebSurfaceStateDwords)) [[unlikely]] return MemStatus::NoSpace;
  const bool nv12 = s.format == VeboxFormat::Nv12;
  const uint32_t dw2 = ((s.height - 1u) << 18) | ((s.width - 1u) << 4);
  const uint32_t dw3 = (vebox_format_code(s.format) << 28) | (nv12 ? veb::kChromaInterleave : 0u) | ((s.pitch - 1u) << 3) |
                       (s.tiled ? (veb::kTiled | veb::kTileWalkY) : 0u);
  // NV12: the Cb plane at column 0 of `chroma_row`; the interleaved Cr needs no offset of its own (as in the MFX rule 5).
  const uint32_t dw4 = nv12 ? s.chroma_row : 0u;
  const uint32_t words[vebox::kVebSurfaceStateDwords] = {vebox::kVebSurfaceStateHeader, output ? veb::kSurfaceOutput : 0u, dw2,
                                                         dw3, dw4, 0};
  return w.emit(ArrayView<const uint32_t>(words, vebox::kVebSurfaceStateDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

uint32_t vebox_process_width(const VeboxSurface& input) {
  const uint32_t allocated = input.surface_width != 0 ? input.surface_width : input.width;
  const uint32_t width64 = (input.width + veb::kProcessWidthAlign - 1u) & ~(veb::kProcessWidthAlign - 1u);
  return width64 < allocated ? width64 : allocated;
}

MemStatus veb_dndi_iecp_state(IntelMemCommandWriter& w, const VeboxSurface& input, const VeboxFrameStore& s) {
  if (const MemStatus st = check_vebox_surface(input); st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t slots[8] = {s.current_input, s.previous_input, s.stmm_input, s.stmm_output,
                             s.denoised_output, s.current_output, s.previous_output, s.statistics};
  for (uint32_t address : slots) {
    // The low bits are the frame-control bits the source always leaves 0: every surface address is at least dword aligned.
    if (address == 0 || !aligned(address, 4)) [[unlikely]] return MemStatus::BadArgument;
  }
  if (!w.room(vebox::kVebDndiIecpStateDwords)) [[unlikely]] return MemStatus::NoSpace;
  uint32_t words[vebox::kVebDndiIecpStateDwords] = {vebox::kVebDndiIecpStateHeader, vebox_process_width(input) - 1u};
  for (uint32_t i = 0; i < 8; ++i) words[2 + i] = slots[i];
  return w.emit(ArrayView<const uint32_t>(words, vebox::kVebDndiIecpStateDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------------------------------------------------- state tables

MemStatus fill_vebox_dndi_table(ArrayView<uint32_t> page, const VeboxDnDiBits& bits) {
  if (page.size() < veb::kTablePageDwords) [[unlikely]] return MemStatus::BadArgument;
  page.first(veb::kTablePageDwords).fill(0);
  for (uint32_t i = 0; i < veb::kDnDiDwords; ++i) page[i] = vebox::kDnDiDefaults[i];
  const auto set = [&](const vebox::TableField& field, bool on) {
    page[field.dword] = (page[field.dword] & ~field.mask()) | field.place(on ? 1u : 0u);
  };
  set(vebox::kDnDiMcdiEnable, bits.motion_compensated);
  set(vebox::kDnDiProgressiveDn, !bits.deinterlace);
  set(vebox::kDnDiDnDiTopFirst, bits.top_first);
  return MemStatus::Ok;
}

MemStatus encode_vebox_procamp(const VeboxProcAmp& amp, uint32_t out[2]) {
  uint32_t brightness = 0, cos_term = 0, sin_term = 0;
  if (!place_signed(amp.brightness_q4, 12, &brightness)) [[unlikely]] return MemStatus::BadArgument;   // bits 12:1, s7.4
  if (amp.contrast_q7 >= (1u << 11) || amp.saturation_q7 >= (1u << 11)) [[unlikely]] return MemStatus::BadArgument;   // u4.7
  if (amp.cos_hue_q8 < -256 || amp.cos_hue_q8 > 256 || amp.sin_hue_q8 < -256 || amp.sin_hue_q8 > 256) [[unlikely]]
    return MemStatus::BadArgument;
  // cos(h) x contrast x saturation in s7.8: q8 x q7 x q7 >> 14, rounded to nearest (away from zero on halves).
  const auto product = [&](int32_t trig_q8) {
    const int64_t p = int64_t(trig_q8) * int64_t(amp.contrast_q7) * int64_t(amp.saturation_q7);
    const int64_t half = int64_t(1) << 13;
    return int32_t(p >= 0 ? (p + half) >> 14 : -((-p + half) >> 14));
  };
  if (!place_signed(product(amp.cos_hue_q8), 16, &cos_term) || !place_signed(product(amp.sin_hue_q8), 16, &sin_term)) [[unlikely]]
    return MemStatus::BadArgument;
  out[0] = (amp.contrast_q7 << 17) | (brightness << 1) | 1u;
  out[1] = (cos_term << 16) | sin_term;
  return MemStatus::Ok;
}

VeboxCscKind choose_vebox_csc(VeboxFormat input, VeboxFormat output, bool other_filters) {
  const bool in_yuv = vebox_format_is_yuv(input), out_yuv = vebox_format_is_yuv(output);
  if (in_yuv != out_yuv) return in_yuv ? VeboxCscKind::YuvToRgb : VeboxCscKind::RgbToYuv;
  if (input != output || !other_filters) return VeboxCscKind::Identity;
  return VeboxCscKind::None;
}

const VeboxCsc* vebox_csc_matrix(VeboxCscKind kind) {
  switch (kind) {
    case VeboxCscKind::RgbToYuv: return &kVeboxCscRgbToYuv601;
    case VeboxCscKind::YuvToRgb: return &kVeboxCscYuvToRgb601;
    case VeboxCscKind::Identity: return &kVeboxCscIdentity;
    case VeboxCscKind::None: break;
  }
  return nullptr;
}

MemStatus encode_vebox_csc(const VeboxCsc& csc, uint32_t out[8]) {
  uint32_t c[9];
  for (uint32_t i = 0; i < 9; ++i)
    if (!place_signed(csc.coefficient[i], 13, &c[i])) [[unlikely]] return MemStatus::BadArgument;   // s2.10
  uint32_t in[3], o[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (!place_signed(csc.input_offset[i], 11, &in[i]) || !place_signed(csc.output_offset[i], 11, &o[i])) [[unlikely]]
      return MemStatus::BadArgument;   // s10.0
  }
  out[0] = (c[1] << 16) | (c[0] << 3) | 1u;   // bit 1 (YUV channel swap) stays 0
  out[1] = (c[3] << 13) | c[2];
  out[2] = (c[5] << 13) | c[4];
  out[3] = (c[7] << 13) | c[6];
  out[4] = c[8];
  for (uint32_t i = 0; i < 3; ++i) out[5 + i] = (o[i] << 11) | in[i];
  return MemStatus::Ok;
}

MemStatus fill_vebox_iecp_table(ArrayView<uint32_t> page, const VeboxIecpConfig& config) {
  if (page.size() < veb::kTablePageDwords) [[unlikely]] return MemStatus::BadArgument;
  if (uint32_t(config.csc) > uint32_t(VeboxCscKind::Identity)) [[unlikely]] return MemStatus::BadArgument;
  // Encode first so that a bad value leaves the page as it was.
  uint32_t procamp[2] = {0, 0}, csc[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  if (config.procamp) {
    if (const MemStatus st = encode_vebox_procamp(config.amp, procamp); st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (const VeboxCsc* matrix = vebox_csc_matrix(config.csc)) {
    if (const MemStatus st = encode_vebox_csc(*matrix, csc); st != MemStatus::Ok) [[unlikely]] return st;
  }
  page.first(veb::kTablePageDwords).fill(0);
  const auto put = [&](const vebox::IecpBlock& block, const uint32_t* values) {
    for (uint32_t i = 0; i < block.dwords; ++i) page[block.byte_offset / 4u + i] = values[i];
  };
  if (config.skin_tone) {
    put(vebox::IecpBlock{vebox::kIecpStdSte.byte_offset, 15}, vebox::kStdSteDefaults);
    const uint32_t f = config.ste_factor;
    const uint32_t curve = f == 3 ? 1u : f == 6 ? 2u : f == 9 ? 3u : 0u;
    put(vebox::IecpBlock{uint16_t(vebox::kIecpStdSte.byte_offset + 15 * 4), 14}, vebox::kSteCurveDwords[curve]);
  }
  if (config.ace) put(vebox::kIecpAce, vebox::kIecpAceValues);
  if (config.tcc) put(vebox::kIecpTcc, vebox::kIecpTccValues);
  if (config.procamp) put(vebox::kIecpProcamp, procamp);
  if (config.csc != VeboxCscKind::None) put(vebox::kIecpCsc, csc);
  if (config.enabled()) put(vebox::kIecpAoi, vebox::kIecpAoiValues);
  return MemStatus::Ok;
}

static_assert(vebox::kIecpStdSte.dwords == 15 + 14, "STD/STE: 15 fixed dwords and a 14-dword curve");
static_assert(vebox::kIecpAoi.byte_offset / 4 + vebox::kIecpAoi.dwords <= vebox::kIecpDwords, "IECP blocks inside the table");
static_assert(vebox::kIecpCsc.dwords == 8 && vebox::kIecpProcamp.dwords == 2, "CSC and ProcAmp block sizes");

// ---------------------------------------------------------------------------------------------------------- the stream

MemStatus IntelGen7VeboxStream::check_setup() const {
  if (!hsw_) [[unlikely]] return MemStatus::Unsupported;   // the VEBOX is Haswell's (section 1)
  const uint32_t scratch[6] = {scratch_.stmm[0], scratch_.stmm[1], scratch_.statistics,
                               scratch_.denoised, scratch_.current, scratch_.previous};
  for (uint32_t address : scratch) {
    if (address == 0 || !aligned(address, 4)) [[unlikely]] return MemStatus::BadArgument;
  }
  // The STMM pair is Y-tiled (section 8).
  if (!aligned(scratch_.stmm[0], veb::kTileBytes) || !aligned(scratch_.stmm[1], veb::kTileBytes) ||
      scratch_.stmm[0] == scratch_.stmm[1]) [[unlikely]]
    return MemStatus::BadArgument;
  if (!table_page_ok(tables_.dndi) || !table_page_ok(tables_.iecp) || !table_page_ok(tables_.gamut) ||
      !table_page_ok(tables_.vertex)) [[unlikely]]
    return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus IntelGen7VeboxStream::build_frame(IntelMemCommandWriter& w, ArrayView<uint32_t> dndi_page, ArrayView<uint32_t> iecp_page,
                                            const VeboxSurface& input, uint32_t forward_reference, const VeboxSurface& output,
                                            const VeboxFilters& filters, VeboxFrameInfo* info) {
  if (const MemStatus st = check_setup(); st != MemStatus::Ok) [[unlikely]] return st;
  if (const MemStatus st = check_vebox_surface(input); st != MemStatus::Ok) [[unlikely]] return st;
  if (const MemStatus st = check_vebox_surface(output); st != MemStatus::Ok) [[unlikely]] return st;
  // The engine does not scale.
  if (input.width != output.width || input.height != output.height) [[unlikely]] return MemStatus::BadArgument;
  if (uint32_t(filters.deinterlace) > uint32_t(VeboxDeinterlace::MotionCompensated)) [[unlikely]] return MemStatus::BadArgument;
  if (dndi_page.size() < veb::kTablePageDwords || iecp_page.size() < veb::kTablePageDwords) [[unlikely]] return MemStatus::BadArgument;
  if (!aligned(forward_reference, 4)) [[unlikely]] return MemStatus::BadArgument;

  const bool di = filters.deinterlace != VeboxDeinterlace::Off;
  const bool advanced = filters.deinterlace == VeboxDeinterlace::MotionAdaptive ||
                        filters.deinterlace == VeboxDeinterlace::MotionCompensated;
  // The second field of a frame: deinterlacing the field that does not come first. It must be the frame of the first call.
  const bool second_field = di && filters.top_field != filters.top_field_first;
  if (second_field && (frames_ == 0 || input.address != current_input_)) [[unlikely]] return MemStatus::BadArgument;

  bool first_frame = false;
  if (filters.deinterlace == VeboxDeinterlace::Bob) {
    first_frame = true;   // bob never uses the previous frame
  } else if (advanced) {
    if (second_field) {
      first_frame = previous_input_ == 0;   // the first field ran without a reference
    } else if (frames_ == 0 || current_input_ == 0) {
      first_frame = true;   // the stream's first frame
    } else if (forward_reference == 0) [[unlikely]] {
      return MemStatus::BadArgument;   // motion-adaptive / compensated deinterlacing needs the forward reference
    }
  }

  VeboxIecpConfig iecp = filters.iecp;
  const bool other_filters = filters.denoise || di || iecp.skin_tone || iecp.ace || iecp.tcc || iecp.procamp;
  iecp.csc = choose_vebox_csc(input.format, output.format, other_filters);

  // Which frame-store slot receives the caller's output, and the deinterlacer's output select.
  VeboxFrameStore store;
  store.current_input = input.address;
  store.previous_input = second_field ? (previous_input_ != 0 ? previous_input_ : input.address)
                                      : (!first_frame && forward_reference != 0 ? forward_reference : input.address);
  const uint32_t stmm_index = second_field ? stmm_index_ : (frames_ == 0 ? 0u : stmm_index_ ^ 1u);
  store.stmm_output = scratch_.stmm[stmm_index];
  store.stmm_input = scratch_.stmm[stmm_index ^ 1u];
  store.denoised_output = scratch_.denoised;
  store.current_output = scratch_.current;
  store.previous_output = scratch_.previous;
  store.statistics = scratch_.statistics;
  VebStateFlags state;
  state.output_select = veb::kOutputCurrentOnly;
  if (filters.denoise && !di && !iecp.enabled()) {
    store.denoised_output = output.address;
  } else if (advanced && !first_frame) {
    state.output_select = veb::kOutputBothFrames;
    (second_field ? store.current_output : store.previous_output) = output.address;
  } else {
    store.current_output = output.address;
  }
  state.first_frame = first_frame;
  state.deinterlace = di;
  state.denoise = filters.denoise;
  state.iecp = iecp.enabled();

  VeboxDnDiBits dndi;
  dndi.motion_compensated = filters.deinterlace == VeboxDeinterlace::MotionCompensated;
  dndi.deinterlace = di;
  dndi.top_first = first_frame ? filters.top_field : filters.top_field_first;

  // Everything is checked before the first write: the batch's room (with the end's padding), the ProcAmp values.
  const uint32_t pad = uint32_t((w.count() + veb::kFrameDwords) & 1u);
  if (!w.room(uint64_t(veb::kFrameDwords) + pad)) [[unlikely]] return MemStatus::NoSpace;
  if (iecp.procamp) {
    uint32_t probe[2];
    if (const MemStatus st = encode_vebox_procamp(iecp.amp, probe); st != MemStatus::Ok) [[unlikely]] return st;
  }

  if (const MemStatus st = fill_vebox_dndi_table(dndi_page, dndi); st != MemStatus::Ok) [[unlikely]] return st;
  if (const MemStatus st = fill_vebox_iecp_table(iecp_page, iecp); st != MemStatus::Ok) [[unlikely]] return st;

  // MI_FLUSH_DW without the video pipeline cache invalidate (Video companion section 1, rule 2).
  namespace f = layout::gen7::mi_flush_dw;
  static_assert(f::kDwords == veb::kFlushDwords, "the Gen7 MI_FLUSH_DW is 4 dwords");
  const uint32_t flush[f::kDwords] = {f::kHeader | (f::kDwords - f::kBias), 0, 0, 0};
  bool ok = w.emit(ArrayView<const uint32_t>(flush, f::kDwords));
  ok = ok && veb_state(w, state, tables_) == MemStatus::Ok;
  ok = ok && veb_surface_state(w, input, false) == MemStatus::Ok;
  ok = ok && veb_surface_state(w, output, true) == MemStatus::Ok;
  ok = ok && veb_dndi_iecp_state(w, input, store) == MemStatus::Ok;
  ok = ok && w.emit(kBatchBufferEnd);
  if (pad != 0) ok = ok && w.emit(kNoop);
  if (!ok) [[unlikely]] return MemStatus::NoSpace;   // not reached: the room and every argument were checked above

  if (!second_field) {
    stmm_index_ = stmm_index;
    current_input_ = input.address;
    previous_input_ = first_frame ? 0u : forward_reference;
  }
  ++frames_;
  if (info != nullptr) {
    info->state = state;
    info->store = store;
    info->dndi = dndi;
    info->csc = iecp.csc;
    info->second_field = second_field;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
