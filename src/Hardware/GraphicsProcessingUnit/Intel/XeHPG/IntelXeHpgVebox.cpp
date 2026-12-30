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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVebox.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kSdiDwords = 4, kFlushDwDwords = 4;   // MI_STORE_DATA_IMM, MI_FLUSH_DW (12.55 and later)

namespace dndi = vbx::vebox_dndi_state;
namespace iecp = vbx::vebox_iecp_state;
namespace surf = vbx::vebox_surface_state;
namespace vs = vbx::vebox_state;
namespace di = vbx::veb_di_iecp;

// Whether `value` fits a field of `width` bits as a two's-complement number.
constexpr bool fits_signed(int64_t value, uint32_t width) {
  const int64_t limit = int64_t{1} << (width - 1);
  return value >= -limit && value < limit;
}

// One block of the IECP state, as a view of its own dwords.
ArrayView<uint32_t> block(ArrayView<uint32_t> state, uint16_t at, uint16_t dwords) { return state.subview(at, dwords); }

[[nodiscard]] XeHpgStatus put_csc(XeHpgFields& f, const VeboxCsc& csc, const Field (&c)[9], Field enable, const Field (&in)[3],
                                  const Field (&out)[3]) {
  for (const int32_t v : csc.c) {
    if (!fits_signed(v, c[0].width)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  for (uint32_t i = 0; i < 9; ++i) (void)f.set_signed(c[i], csc.c[i]);
  for (uint32_t i = 0; i < 3; ++i) {
    (void)f.set(in[i], csc.offset_in[i]);
    (void)f.set(out[i], csc.offset_out[i]);
  }
  (void)f.flag(enable, csc.enable);
  return f.ok() ? XeHpgStatus::Ok : XeHpgStatus::BadArgument;
}

struct FormatInfo {
  uint8_t surface_format;          // VEBOX_SURFACE_STATE SurfaceFormat
  uint8_t bytes_per_pixel;         // of the first plane (a packed 4:2:2 pair counts as two pixels of half its size)
  bool planar;                     // a chroma plane at chroma_row
  bool interleave;                 // InterleaveChroma
  uint8_t width_align;             // the processed size's alignment
  uint8_t height_align;
  uint8_t height_align_di;
};

[[nodiscard]] bool format_info(VeboxFormat format, FormatInfo* out) {
  namespace s = surf;
  switch (format) {
    case VeboxFormat::Nv12: *out = {s::kSurfaceFormatPlanar4208, 1, true, true, 2, 2, 4}; return true;
    case VeboxFormat::P010:
    case VeboxFormat::P016: *out = {s::kSurfaceFormatPlanar42016, 2, true, true, 2, 2, 4}; return true;
    case VeboxFormat::P210:
    case VeboxFormat::P216: *out = {s::kSurfaceFormatPlanar42216, 2, true, false, 2, 1, 2}; return true;
    case VeboxFormat::Yuy2: *out = {s::kSurfaceFormatYcrcbnormal, 2, false, false, 2, 1, 2}; return true;
    case VeboxFormat::Yvyu: *out = {s::kSurfaceFormatYcrcbswapuv, 2, false, false, 2, 1, 2}; return true;
    case VeboxFormat::Uyvy: *out = {s::kSurfaceFormatYcrcbswapy, 2, false, false, 2, 1, 2}; return true;
    case VeboxFormat::Vyuy: *out = {s::kSurfaceFormatYcrcbswapuvy, 2, false, false, 2, 1, 2}; return true;
    case VeboxFormat::Y210:
    case VeboxFormat::Y216: *out = {s::kSurfaceFormatPacked42216, 4, false, false, 2, 1, 2}; return true;
    case VeboxFormat::Ayuv: *out = {s::kSurfaceFormatPacked444A8, 4, false, false, 2, 1, 1}; return true;
    case VeboxFormat::Y410: *out = {s::kSurfaceFormatPacked44410, 4, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Y416: *out = {s::kSurfaceFormatPacked44416, 8, false, false, 2, 1, 1}; return true;
    case VeboxFormat::Rgba8: *out = {s::kSurfaceFormatR8G8B8A8Unormr8G8B8A8Unormsrgb, 4, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Bgra8: *out = {s::kSurfaceFormatB8G8R8A8Unorm, 4, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Rgb10a2: *out = {s::kSurfaceFormatR10G10B10A2Unormr10G10B10A2Unormsrgb, 4, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Rgba16: *out = {s::kSurfaceFormatR16G16B16A16, 8, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Y8: *out = {s::kSurfaceFormatY8Unorm, 1, false, false, 1, 1, 1}; return true;
    case VeboxFormat::Y16: *out = {s::kSurfaceFormatY16Unorm, 2, false, false, 1, 1, 1}; return true;
  }
  return false;
}

// A VEB_DI_IECP surface: the control bits (MOCS index 6:1, compression 7, type 8, tiled resource mode 10:9 = none) with address
// bits 31:12 in the first dword, address bits 47:32 and the arbitration priority (31:30) in the second.
[[nodiscard]] bool buffer_ok(const VeboxBuffer& b) {
  if (b.address == 0) return b.mocs == 0 && !b.compressed && !b.render_compression && b.priority == 0;
  return (b.address & (kVeboxStateAlignment - 1)) == 0 && b.address < kAddressLimit && b.mocs < 64 && b.priority < 4 &&
         (b.compressed || !b.render_compression);
}

void put_buffer(ArrayView<uint32_t> cmd, uint16_t at, const VeboxBuffer& b) {
  if (b.address == 0) return;
  cmd[at] = static_cast<uint32_t>(b.address & 0xfffff000u) | (uint32_t{b.mocs} << 1) | (uint32_t{b.compressed} << 7) |
            (uint32_t{b.render_compression} << 8);
  cmd[at + 1u] = static_cast<uint32_t>(b.address >> 32) | (uint32_t{b.priority} << 30);
}

[[nodiscard]] bool state_ok(uint64_t address) {
  return (address & (kVeboxStateAlignment - 1)) == 0 && address < kAddressLimit;
}

[[nodiscard]] bool put_state(XeHpgFields& f, Field low, Field high, uint64_t address) {
  return f.set(low, address & 0xfffff000u) && f.set(high, address >> 32);
}

}  // namespace

// --- State blocks.

XeHpgStatus vebox_default_image(ArrayView<const vbx::FieldValue> defaults, uint16_t dwords, ArrayView<uint32_t> out) {
  if (out.size() != dwords || dwords == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  out.fill(0);
  XeHpgFields f(out);
  for (const vbx::FieldValue& d : defaults) (void)f.set(d.field, d.value);
  if (!f.ok()) [[unlikely]] {
    out.fill(0);
    return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus vebox_apply_fields(ArrayView<const vbx::FieldValue> fields, ArrayView<uint32_t> block_dwords) {
  // Check every field on a scratch copy of the dwords it touches first, so that a failure leaves the block as it was.
  for (const vbx::FieldValue& v : fields) {
    const Field f = v.field;
    if (f.width == 0 || f.width > 32 || f.lo >= 32 || (f.lo + f.width) > 32 || f.dword >= block_dwords.size()) [[unlikely]]
      return XeHpgStatus::BadArgument;
    if (f.kind == FieldKind::InPlace) {
      if ((v.value & ((1u << f.lo) - 1u)) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
    } else if (f.width < 32 && (v.value >> f.width) != 0) [[unlikely]] {
      return XeHpgStatus::BadArgument;
    }
  }
  XeHpgFields out(block_dwords);
  for (const vbx::FieldValue& v : fields) (void)out.set(v.field, v.value);
  return out.ok() ? XeHpgStatus::Ok : XeHpgStatus::Invalid;
}

XeHpgStatus build_vebox_dndi_state(const VeboxDndiParams& params, ArrayView<uint32_t> out) {
  const XeHpgStatus status = vebox_default_image(ArrayView<const vbx::FieldValue>(dndi::kDefaults, dndi::kDefaultCount), dndi::kDwords, out);
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  XeHpgFields f(out);
  (void)f.flag(dndi::kChromaDenoiseEnable, params.chroma_denoise);
  (void)f.flag(dndi::kProgressiveDn, params.progressive);
  (void)f.flag(dndi::kDnDiTopFirst, params.top_field_first);
  (void)f.flag(dndi::kMcdiEnable, params.motion_compensated);
  return f.ok() ? XeHpgStatus::Ok : XeHpgStatus::Invalid;
}

XeHpgStatus build_vebox_iecp_state(const VeboxIecpParams& params, ArrayView<uint32_t> out) {
  if (out.size() != iecp::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  // The ProcAmp values first: a refusal must leave `out` untouched.
  const VeboxProcamp& pa = params.procamp;
  namespace pr = vbx::vebox_procamp_state;
  if (!fits_signed(pa.brightness, pr::kBrightness.width) || (pa.contrast >> pr::kContrast.width) != 0 ||
      !fits_signed(pa.sin_cs, pr::kSinCS.width) || !fits_signed(pa.cos_cs, pr::kCosCS.width)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  namespace cs = vbx::vebox_csc_state;
  namespace fe = vbx::vebox_front_end_csc_state;
  for (const int32_t v : params.csc.c) {
    if (!fits_signed(v, cs::kC0.width)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  for (const int32_t v : params.front_end_csc.c) {
    if (!fits_signed(v, fe::kFecscC0TransformCoefficient.width)) [[unlikely]] return XeHpgStatus::BadArgument;
  }

  out.fill(0);
  struct Block {
    uint16_t at, dwords;
    ArrayView<const vbx::FieldValue> defaults;
  };
  const Block blocks[] = {
      {iecp::kStdSteAt, vbx::vebox_std_ste_state::kDwords, {vbx::vebox_std_ste_state::kDefaults, vbx::vebox_std_ste_state::kDefaultCount}},
      {iecp::kAceLaceAt, vbx::vebox_ace_lace_state::kDwords, {vbx::vebox_ace_lace_state::kDefaults, vbx::vebox_ace_lace_state::kDefaultCount}},
      {iecp::kTccAt, vbx::vebox_tcc_state::kDwords, {vbx::vebox_tcc_state::kDefaults, vbx::vebox_tcc_state::kDefaultCount}},
      {iecp::kProcampAt, pr::kDwords, {pr::kDefaults, pr::kDefaultCount}},
      {iecp::kCscAt, cs::kDwords, {cs::kDefaults, cs::kDefaultCount}},
      {iecp::kAlphaAoiAt, vbx::vebox_alpha_aoi_state::kDwords, {}},
      {iecp::kCcmAt, vbx::vebox_ccm_state::kDwords, {vbx::vebox_ccm_state::kDefaults, vbx::vebox_ccm_state::kDefaultCount}},
      {iecp::kFrontEndCscAt, fe::kDwords, {fe::kDefaults, fe::kDefaultCount}},
      {iecp::kGamutControlAt, vbx::vebox_gamut_control_state::kDwords,
       {vbx::vebox_gamut_control_state::kDefaults, vbx::vebox_gamut_control_state::kDefaultCount}},
  };
  static_assert(vbx::vebox_alpha_aoi_state::kDefaultCount == 0, "the alpha / AOI block has no non-zero default");
  for (const Block& b : blocks) {
    const XeHpgStatus status = vebox_default_image(b.defaults, b.dwords, block(out, b.at, b.dwords));
    if (status != XeHpgStatus::Ok) [[unlikely]] {
      out.fill(0);
      return status;
    }
  }

  XeHpgFields std_ste(block(out, iecp::kStdSteAt, vbx::vebox_std_ste_state::kDwords));
  (void)std_ste.flag(vbx::vebox_std_ste_state::kStdEnable, params.std_ste);
  (void)std_ste.flag(vbx::vebox_std_ste_state::kSteEnable, params.std_ste);
  XeHpgFields ace(block(out, iecp::kAceLaceAt, vbx::vebox_ace_lace_state::kDwords));
  (void)ace.flag(vbx::vebox_ace_lace_state::kAceEnable, params.ace);
  XeHpgFields tcc(block(out, iecp::kTccAt, vbx::vebox_tcc_state::kDwords));
  (void)tcc.flag(vbx::vebox_tcc_state::kTccEnable, params.tcc);
  XeHpgFields procamp(block(out, iecp::kProcampAt, pr::kDwords));
  (void)procamp.flag(pr::kProcampEnable, pa.enable);
  (void)procamp.set_signed(pr::kBrightness, pa.brightness);
  (void)procamp.set(pr::kContrast, pa.contrast);
  (void)procamp.set_signed(pr::kSinCS, pa.sin_cs);
  (void)procamp.set_signed(pr::kCosCS, pa.cos_cs);
  XeHpgFields csc(block(out, iecp::kCscAt, cs::kDwords));
  const Field csc_c[9] = {cs::kC0, cs::kC1, cs::kC2, cs::kC3, cs::kC4, cs::kC5, cs::kC6, cs::kC7, cs::kC8};
  const Field csc_in[3] = {cs::kOffsetIn1, cs::kOffsetIn2, cs::kOffsetIn3};
  const Field csc_out[3] = {cs::kOffsetOut1, cs::kOffsetOut2, cs::kOffsetOut3};
  XeHpgStatus status = put_csc(csc, params.csc, csc_c, cs::kTransformEnable, csc_in, csc_out);
  XeHpgFields front(block(out, iecp::kFrontEndCscAt, fe::kDwords));
  const Field fe_c[9] = {fe::kFecscC0TransformCoefficient, fe::kFecscC1TransformCoefficient, fe::kFecscC2TransformCoefficient,
                         fe::kFecscC3TransformCoefficient, fe::kFecscC4TransformCoefficient, fe::kFecscC5TransformCoefficient,
                         fe::kFecscC6TransformCoefficient, fe::kFecscC7TransformCoefficient, fe::kFecscC8TransformCoefficient};
  const Field fe_in[3] = {fe::kFecScOffsetIn1OffsetInForYR, fe::kFecScOffsetIn2OffsetOutForUG, fe::kFecScOffsetIn3OffsetOutForVB};
  const Field fe_out[3] = {fe::kFecScOffsetOut1OffsetOutForYR, fe::kFecScOffsetOut2OffsetOutForUG, fe::kFecScOffsetOut3OffsetOutForVB};
  if (status == XeHpgStatus::Ok) status = put_csc(front, params.front_end_csc, fe_c, fe::kFrontEndCscTransformEnable, fe_in, fe_out);
  XeHpgFields alpha(block(out, iecp::kAlphaAoiAt, vbx::vebox_alpha_aoi_state::kDwords));
  (void)alpha.flag(vbx::vebox_alpha_aoi_state::kAlphaFromStateSelect, params.alpha_from_state);
  (void)alpha.set(vbx::vebox_alpha_aoi_state::kColorPipeAlpha, params.alpha);
  const bool ok = std_ste.ok() && ace.ok() && tcc.ok() && procamp.ok() && alpha.ok();
  if (status != XeHpgStatus::Ok || !ok) [[unlikely]] {
    out.fill(0);
    return status != XeHpgStatus::Ok ? status : XeHpgStatus::Invalid;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus build_vebox_gamma_identity(ArrayView<uint32_t> out) {
  namespace g = vbx::gamut_expansion_gamma_correction;
  if (out.size() != g::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  const Field fields[] = {g::kInverseGChGammaCorrectedValue, g::kInverseBChGammaCorrectedValue, g::kInversePixelValue,
                          g::kInverseRChGammaCorrectedValue, g::kForwardGChGammaCorrectedValue, g::kForwardBChGammaCorrectedValue,
                          g::kForwardPixelValue, g::kForwardRChGammaCorrectedValue};
  out.fill(0);
  for (uint32_t n = 0; n < g::kEntries; ++n) {
    XeHpgFields entry(out.subview(n * g::kEntryDwords, g::kEntryDwords));
    const uint32_t value = n + 1 == g::kEntries ? 65535u : n * 256u;
    for (const Field f : fields) (void)entry.set(f, value);
    if (!entry.ok()) [[unlikely]] {
      out.fill(0);
      return XeHpgStatus::Invalid;
    }
  }
  return XeHpgStatus::Ok;
}

// --- The frame.

XeHpgStatus vebox_surface_state(const VeboxSurface& s, bool output, bool deinterlace, ArrayView<uint32_t> out) {
  if (out.size() != surf::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  FormatInfo info{};
  if (!format_info(s.format, &info)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.width == 0 || s.height == 0 || s.width > kVeboxMaxDimension || s.height > kVeboxMaxDimension) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint32_t height_align = deinterlace ? info.height_align_di : info.height_align;
  if ((s.width % info.width_align) != 0 || (s.height % height_align) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint8_t>(s.tiling) > static_cast<uint8_t>(VeboxTiling::Tile4)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t pitch_align = s.tiling == VeboxTiling::Linear ? kVeboxLinearPitchAlignment : 128u;
  const uint64_t row_bytes = uint64_t{s.width} * info.bytes_per_pixel;
  if (s.pitch == 0 || s.pitch > kVeboxMaxPitch || (s.pitch % pitch_align) != 0 || s.pitch < row_bytes) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (s.frame_row >= (1u << surf::kYOffsetForFrame.width) || s.compression_format >= (1u << surf::kCompressionFormat.width)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (info.planar) {
    if (s.chroma_row < s.height || s.chroma_row >= (1u << surf::kYOffsetForU.width)) [[unlikely]] return XeHpgStatus::BadArgument;
  } else if (s.chroma_row != 0) [[unlikely]] {
    return XeHpgStatus::BadArgument;
  }
  uint32_t dw[surf::kDwords] = {};
  dw[0] = surf::kHeader;
  XeHpgFields f(ArrayView<uint32_t>(dw, surf::kDwords));
  (void)f.set(surf::kSurfaceIdentification, output ? surf::kSurfaceIdentificationOutputsurfaceAllexceptthedenoisedcurrentoutputsurface
                                                   : surf::kSurfaceIdentificationInputsurfaceanddenoisedcurrentoutputsurface);
  (void)f.set(surf::kWidth, s.width - 1);
  (void)f.set(surf::kHeight, s.height - 1);
  (void)f.set(surf::kTileMode, static_cast<uint8_t>(s.tiling));
  (void)f.set(surf::kSurfacePitch, s.pitch - 1);
  (void)f.flag(surf::kInterleaveChroma, info.interleave);
  (void)f.set(surf::kSurfaceFormat, info.surface_format);
  (void)f.set(surf::kYOffsetForU, s.chroma_row);
  (void)f.set(surf::kYOffsetForFrame, s.frame_row);
  // The derived surface is the same surface (the media driver's DerivedSurfacePitch for a VEBOX without a derived output).
  (void)f.set(surf::kDerivedSurfacePitch, s.pitch - 1);
  (void)f.set(surf::kCompressionFormat, s.compression_format);
  if (!f.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < surf::kDwords; ++i) out[i] = dw[i];
  return XeHpgStatus::Ok;
}

uint32_t vebox_frame_dwords(const XeHpgIdentity& identity, const VeboxFrameSetup& setup) {
  const uint32_t aux = (setup.aux_table_root != 0 && identity.mtl_class()) ? (1u + 4u) : 0u;   // one register pair (VEBOX 0)
  return aux + kSdiDwords + vs::kDwords + 2u * surf::kDwords + di::kDwords + kFlushDwDwords + kFlushDwDwords + kSdiDwords + 1u;
}

namespace {

[[nodiscard]] XeHpgStatus check_job(const VeboxJob& job) {
  const bool dn = job.denoise, dei = job.deinterlace;
  // A previous frame and the DI output choice only mean something to DN / DI.
  if ((job.first_frame && !dn && !dei) || (job.di_output != VeboxDiOutput::Both && !dei)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint8_t>(job.di_output) > static_cast<uint8_t>(VeboxDiOutput::CurrentOnly)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.disable_temporal_denoise && !dn) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.state_mocs >= 64) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!state_ok(job.dndi_state) || !state_ok(job.iecp_state) || !state_ok(job.gamut_state) || !state_ok(job.vertex_table) ||
      !state_ok(job.capture_pipe_state)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((dn || dei) && job.dndi_state == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.iecp && job.iecp_state == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((job.gamut_expansion || job.gamut_compression) && job.gamut_state == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.gamut_expansion_front && !job.gamut_expansion) [[unlikely]] return XeHpgStatus::BadArgument;
  const VeboxBuffer* buffers[] = {&job.current_input, &job.previous_input, &job.stmm_input, &job.stmm_output, &job.denoised_output,
                                  &job.current_output, &job.previous_output, &job.statistics, &job.ace_histogram};
  for (const VeboxBuffer* b : buffers) {
    if (!buffer_ok(*b)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  // The surfaces each function reads and writes (section 9 step 5).
  if (job.current_input.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((dn || dei) && !job.first_frame && job.previous_input.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (dei && (job.stmm_input.address == 0 || job.stmm_output.address == 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (dn && job.denoised_output.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool only_dn = dn && !dei && !job.iecp && !job.gamut_expansion && !job.gamut_compression;
  if (!only_dn && job.current_output.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (dei && job.di_output != VeboxDiOutput::CurrentOnly && job.previous_output.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((dn || dei) && job.statistics.address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  // No scaling without the SFC: the output has the input's size.
  if (job.input.width != job.output.width || job.input.height != job.output.height) [[unlikely]] return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

}  // namespace

XeHpgStatus emit_vebox_frame(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const VeboxFrameSetup& setup, const VeboxJob& job) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::NotReady;
  uint32_t base = 0;
  if (!engine_base(intel_mem::EngineClass::VideoEnhance, setup.instance, &base)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (setup.status_slot == 0 || (setup.status_slot & (kVeboxStatusSlotBytes - 1)) != 0 ||
      setup.status_slot > kAddressLimit - kVeboxStatusSlotBytes) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (setup.fence_address != 0 && ((setup.fence_address & 7) != 0 || setup.fence_address >= kAddressLimit)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (setup.aux_table_root != 0) {
    if (!identity.mtl_class()) [[unlikely]] return XeHpgStatus::Unsupported;   // DG2 / ATS-M: flat CCS, no aux table (9.9)
    if ((setup.aux_table_root & 0x7fff) != 0 || setup.aux_table_root >= kAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  XeHpgStatus status = check_job(job);
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;

  // Every command built before anything is written.
  uint32_t input[surf::kDwords] = {}, output[surf::kDwords] = {};
  status = vebox_surface_state(job.input, false, job.deinterlace, ArrayView<uint32_t>(input, surf::kDwords));
  if (status == XeHpgStatus::Ok) status = vebox_surface_state(job.output, true, job.deinterlace, ArrayView<uint32_t>(output, surf::kDwords));
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;

  XeHpgPacket<vs::kDwords> state(vs::kHeader);
  (void)state.flag(vs::kColorGamutExpansionEnable, job.gamut_expansion);
  (void)state.flag(vs::kColorGamutCompressionEnable, job.gamut_compression);
  (void)state.flag(vs::kGlobalIecpEnable, job.iecp);
  (void)state.flag(vs::kDnEnable, job.denoise);
  (void)state.flag(vs::kDiEnable, job.deinterlace);
  (void)state.flag(vs::kDnDiFirstFrame, job.first_frame);
  (void)state.set(vs::kDiOutputFrames, static_cast<uint8_t>(job.di_output));
  (void)state.flag(vs::kDisableTemporalDenoiseFilter, job.disable_temporal_denoise);
  (void)state.flag(vs::kGamutExpansionPosition, job.gamut_expansion_front);
  (void)state.set(vs::kStateSurfaceControlBits, uint32_t{job.state_mocs} << 1);
  XeHpgFields& sf = state.fields();
  (void)put_state(sf, vs::kDnDiStatePointerLow, vs::kDnDiStatePointerHigh, job.dndi_state);
  (void)put_state(sf, vs::kIecpStatePointerLow, vs::kIecpStatePointerHigh, job.iecp_state);
  (void)put_state(sf, vs::kGamutHdrStatePointerLow, vs::kGamutHdrStatePointerHigh, job.gamut_state);
  (void)put_state(sf, vs::kVertexTableStatePointerLow, vs::kVertexTableStatePointerHigh, job.vertex_table);
  (void)put_state(sf, vs::kCapturePipeStatePointerLow, vs::kCapturePipeStatePointerHigh, job.capture_pipe_state);
  if (!state.ok()) [[unlikely]] return XeHpgStatus::BadArgument;

  uint32_t iecp_cmd[di::kDwords] = {};
  iecp_cmd[0] = di::kHeader;
  XeHpgFields df(ArrayView<uint32_t>(iecp_cmd, di::kDwords));
  (void)df.set(di::kStartingX, 0);
  (void)df.set(di::kEndingX, job.input.width - 1);
  if (!df.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  const ArrayView<uint32_t> dv(iecp_cmd, di::kDwords);
  put_buffer(dv, di::kCurrentFrameInputAddress.dword, job.current_input);
  put_buffer(dv, di::kPreviousFrameInputAddress.dword, job.previous_input);
  put_buffer(dv, di::kStmmInputAddress.dword, job.stmm_input);
  put_buffer(dv, di::kStmmOutputAddress.dword, job.stmm_output);
  put_buffer(dv, di::kDenoisedCurrentFrameOutputAddress.dword, job.denoised_output);
  put_buffer(dv, di::kCurrentFrameOutputAddress.dword, job.current_output);
  put_buffer(dv, di::kPreviousFrameOutputAddress.dword, job.previous_output);
  put_buffer(dv, di::kStatisticsOutputAddress.dword, job.statistics);
  put_buffer(dv, di::kLaceAceRgbHistogramOutputAddress.dword, job.ace_histogram);

  if (!w.room(vebox_frame_dwords(identity, setup))) [[unlikely]] return XeHpgStatus::NoSpace;
  const IntelMemCommands commands(identity.mem());
  // Step 1: the prolog (the VEBOX aux-table pair on Meteor Lake / Arrow Lake) and the status start tag of section 2.
  if (setup.aux_table_root != 0) {
    status = emit_aux_context_setup(identity, w, intel_mem::EngineClass::VideoEnhance, setup.aux_table_root);
    if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  }
  status = from_mem_status(commands.store_dword(w, setup.status_slot + kVeboxStatusStartDword * 4, setup.submission + 1, setup.status_ggtt));
  // Steps 2, 3 and 5.
  if (status == XeHpgStatus::Ok && !state.emit(w)) [[unlikely]] status = XeHpgStatus::NoSpace;
  if (status == XeHpgStatus::Ok && !w.emit(ArrayView<const uint32_t>(input, surf::kDwords))) [[unlikely]] status = XeHpgStatus::NoSpace;
  if (status == XeHpgStatus::Ok && !w.emit(ArrayView<const uint32_t>(output, surf::kDwords))) [[unlikely]] status = XeHpgStatus::NoSpace;
  if (status == XeHpgStatus::Ok && !w.emit(ArrayView<const uint32_t>(iecp_cmd, di::kDwords))) [[unlikely]] status = XeHpgStatus::NoSpace;
  // Step 6, then the status end of section 2 (no status registers on the VEBOX) and the batch end.
  if (status == XeHpgStatus::Ok) {
    const bool fence = setup.fence_address != 0;
    status = from_mem_status(commands.flush_dw(w, 0, fence ? intel_mem::PostSync::Dword : intel_mem::PostSync::None, setup.fence_address,
                                               setup.fence_value, setup.status_ggtt));
  }
  if (status == XeHpgStatus::Ok) status = from_mem_status(commands.flush_dw(w, 0));
  if (status == XeHpgStatus::Ok)
    status = from_mem_status(commands.store_dword(w, setup.status_slot + kVeboxStatusEndDword * 4, setup.submission + 1, setup.status_ggtt));
  if (status == XeHpgStatus::Ok) status = from_mem_status(commands.batch_buffer_end(w));
  return status;
}

XeHpgStatus read_vebox_status(const VeboxFrameSetup& setup, ConstByteView slot, bool* done) {
  if (slot.size() != kVeboxStatusSlotBytes) [[unlikely]] return XeHpgStatus::BadArgument;
  auto dword = [&](uint32_t index) {
    const ConstByteView b = slot.subview(index * 4, 4);
    return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
           (static_cast<uint32_t>(b[3]) << 24);
  };
  const uint32_t tag = setup.submission + 1;
  const uint32_t start = dword(kVeboxStatusStartDword), end = dword(kVeboxStatusEndDword);
  if (start == 0xffffffffu && end == 0xffffffffu && tag != 0xffffffffu) [[unlikely]] return XeHpgStatus::Dead;
  *done = start == tag && end == tag;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
