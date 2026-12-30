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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUserQuirks.hpp"

namespace hardware::pvr_rogue {
namespace {

namespace cr = csb::cr;
namespace pbe = csb::pbestate;
using GeomCmd = fwif::RogueFwifCmdGeom;
using GeomRegs = fwif::RogueFwifGeomRegs;
using FragCmd = fwif::RogueFwifCmdFrag;
using FragRegs = fwif::RogueFwifFragRegs;

constexpr uint32_t kGeom = GeomCmd::regs.offset;
constexpr uint32_t kFrag = FragCmd::regs.offset;

// A word group packed into two dwords and read back as one 64-bit value (the streams carry 64-bit registers little-endian).
struct Word64 {
  uint32_t w[2] = {};
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(w); }
  uint64_t value() const { return uint64_t{w[1]} << 32 | w[0]; }
};
struct Word32 {
  uint32_t w[1] = {};
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(w); }
  uint64_t value() const { return w[0]; }
};

const user_quirks::CoreRow* core_row(const Bvnc& bvnc) {
  for (const user_quirks::CoreRow& row : user_quirks::kCores) {
    if (row.b == bvnc.b && row.v == bvnc.v && row.n == bvnc.n && row.c == bvnc.c) return &row;
  }
  return nullptr;
}

template <size_t N>
bool table_bit(const uint32_t (&numbers)[N], uint64_t mask, uint32_t number) {
  for (size_t i = 0; i < N; ++i) {
    if (numbers[i] == number) return (mask >> i) & 1;
  }
  return false;
}

// TPU on BRN49927 cores: tag_cem_4k_face_packing (section 11, geometry and fragment).
[[nodiscard]] bool tpu_word(uint32_t* out) {
  Word32 tpu;
  if (!csb::set(tpu.view(), cr::Tpu::tag_cem_4k_face_packing, 1)) [[unlikely]] return false;
  *out = tpu.w[0];
  return true;
}

}  // namespace

bool user_mode_quirk(const Bvnc& bvnc, uint32_t brn) {
  const user_quirks::CoreRow* row = core_row(bvnc);
  return row && table_bit(user_quirks::kQuirkNumbers, row->quirks, brn);
}

bool user_mode_enhancement(const Bvnc& bvnc, uint32_t ern) {
  const user_quirks::CoreRow* row = core_row(bvnc);
  return row && table_bit(user_quirks::kEnhancementNumbers, row->enhancements, ern);
}

bool user_core_features(const Bvnc& bvnc, UserCoreFeatures* out) {
  const user_quirks::CoreRow* row = core_row(bvnc);
  if (!row) [[unlikely]] return false;
  out->vdm_cam_size = row->vdm_cam_size;
  out->vdm_degenerate_culling = row->vdm_degenerate_culling;
  out->max_multisample = row->max_multisample;
  return true;
}

GpuStatus write_geometry_stream(const RenderCore& core, const GeometryJobDesc& desc, ByteBuffer& out) {
  out.clear();
  if (!core.info) [[unlikely]] return GpuStatus::Invalid;
  const PvrRogueDeviceInfo& info = *core.info;
  if (desc.region_header_stride % 4096 != 0 || desc.view_index > 0xFF) [[unlikely]] return GpuStatus::Invalid;
  Word64 base, border;
  Word32 ppp, psg, resume;
  bool ok = csb::set_address(base.view(), cr::VdmCtrlStreamBase::addr, desc.vdm_stream);
  ok = ok && csb::set_address(border.view(), cr::TpuBorderColourTableVdm::border_colour_table_address, desc.border_colour_table);
  ok = ok && csb::set(ppp.view(), cr::PppCtrl::wclampen, 1) && csb::set(ppp.view(), cr::PppCtrl::fixed_point_format, 1);
  ok = ok && csb::set(psg.view(), cr::TePsg::completeonterminate, desc.last ? 1 : 0);
  ok = ok && csb::set_bytes(psg.view(), cr::TePsg::region_stride, desc.region_header_stride);
  ok = ok && csb::set(psg.view(), cr::TePsg::forcenewstate, user_mode_quirk(core.bvnc, 52942) ? 1 : 0);
  // VDM_CONTEXT_RESUME_TASK0_SIZE: a VDMCTRL PDS_STATE0 word whose usc_common_size counts the shared registers (4 bytes each) in its unit.
  ok = ok && csb::set_bytes(resume.view(), csb::vdmctrl::PdsState0::usc_common_size, uint64_t{desc.resume_shared_registers} * 4);
  if (!ok) [[unlikely]] return GpuStatus::Invalid;

  PvrRogueStreamWriter writer(streams::StreamKind::Geom, info);
  ok = writer.set(kGeom + GeomRegs::vdm_ctrl_stream_base.offset, base.value());
  ok = ok && writer.set(kGeom + GeomRegs::tpu_border_colour_table.offset, border.value());
  ok = ok && writer.set(kGeom + GeomRegs::ppp_ctrl.offset, ppp.value());
  ok = ok && writer.set(kGeom + GeomRegs::te_psg.offset, psg.value());
  ok = ok && writer.set(kGeom + GeomRegs::vdm_context_resume_task0_size.offset, resume.value());
  ok = ok && writer.set(kGeom + GeomRegs::view_idx.offset, desc.view_index);
  if (ok && writer.present(kGeom + GeomRegs::tpu.offset)) {
    uint32_t tpu = 0;
    ok = tpu_word(&tpu) && writer.set(kGeom + GeomRegs::tpu.offset, tpu);
  }
  if (!ok) [[unlikely]] return GpuStatus::Invalid;
  return writer.write(out);
}

bool pbe_target_words(const RenderCore& core, const ColourTargetDesc& t, uint64_t words[kPbeWordsPerTarget]) {
  (void)core;   // (no core-dependent field is used for linear targets: y_flip, TFBC lossy and the paired tiles stay 0)
  if (t.width == 0 || t.height == 0 || t.width > 16384 || t.height > 16384 || t.stride_pixels < t.width) [[unlikely]] return false;
  for (uint8_t s : t.swizzle) {
    if (s > static_cast<uint8_t>(pbe::Swiz::kZero)) [[unlikely]] return false;
  }
  Word64 w0, w1, w2;
  bool ok = csb::set(w0.view(), pbe::RegWord0::memlayout, pbe::Memlayout::kLinear);
  // linestride: (stride - 1) in units of 2 pixels (the UNIT_SIZE, counted from 0; status file "Render state").
  ok = ok && csb::set(w0.view(), pbe::RegWord0::linestride, (t.stride_pixels - 1) / pbe::RegWord0::linestride.unit);
  ok = ok && csb::set(w0.view(), pbe::RegWord0::swiz_chan0, t.swizzle[0]) && csb::set(w0.view(), pbe::RegWord0::swiz_chan1, t.swizzle[1]);
  ok = ok && csb::set(w0.view(), pbe::RegWord0::swiz_chan2, t.swizzle[2]) && csb::set(w0.view(), pbe::RegWord0::swiz_chan3, t.swizzle[3]);
  ok = ok && csb::set(w0.view(), pbe::RegWord0::minclip_x, 0);
  ok = ok && csb::set(w0.view(), pbe::RegWord0::downscale, t.downscale ? 1 : 0);
  ok = ok && csb::set(w1.view(), pbe::RegWord1::minclip_y, 0);
  ok = ok && csb::set(w1.view(), pbe::RegWord1::maxclip_x, t.width - 1) && csb::set(w1.view(), pbe::RegWord1::maxclip_y, t.height - 1);
  // size_x / size_y describe twiddled surfaces; a linear one leaves them 0, and REG_WORD2 (byte mask, surface height, paired tiles) stays 0.
  if (!ok) [[unlikely]] return false;
  words[0] = w0.value();
  words[1] = w1.value();
  words[2] = w2.value();
  return true;
}

bool pbe_state_words(const RenderCore& core, const ColourTargetDesc& t, uint32_t words[2]) {
  (void)core;   // (source_pos_offset_128, the only core-dependent field, is refused below)
  // The source position: the register the target starts at, in 32-bit steps (START_BIT0 .. START_BIT96). Registers 4..7 need
  // source_pos_offset_128, which only 8_OUTPUT_REGISTERS cores have; the device information does not carry that feature: refused.
  if (t.source_register > 3 || t.mrt_index > 7) [[unlikely]] return false;
  Word32 s0, s1;
  bool ok = csb::set_address(s0.view(), pbe::StateWord0::address_low, t.address);
  ok = ok && csb::set_address(s1.view(), pbe::StateWord1::address_high, t.address);
  ok = ok && csb::set(s1.view(), pbe::StateWord1::packmode, t.packmode);
  ok = ok && csb::set(s1.view(), pbe::StateWord1::norm, t.norm ? 1 : 0);
  ok = ok && csb::set(s1.view(), pbe::StateWord1::source_pos, t.source_register);
  ok = ok && csb::set(s1.view(), pbe::StateWord1::source_format, t.source_8bit ? 1 : 0);
  ok = ok && csb::set(s1.view(), pbe::StateWord1::mrt_index, t.mrt_index);
  if (!ok || t.packmode == pbe::Packmode::kInvalid) [[unlikely]] return false;
  words[0] = s0.w[0];
  words[1] = s1.w[0];
  return true;
}

GpuStatus write_fragment_stream(const RenderCore& core, const FragmentJobDesc& d, ByteBuffer& out) {
  out.clear();
  if (!core.info) [[unlikely]] return GpuStatus::Invalid;
  const PvrRogueDeviceInfo& info = *core.info;
  if (d.width == 0 || d.height == 0 || d.colour_targets > kRenderColourTargets || d.view_index > 0xFF) [[unlikely]] return GpuStatus::Invalid;
  uint32_t aa_mode = 0;
  switch (d.samples) {
    case 1: aa_mode = static_cast<uint32_t>(cr::IspAaModeType::kAaNone); break;
    case 2: aa_mode = static_cast<uint32_t>(cr::IspAaModeType::kAa2x); break;
    case 4: aa_mode = static_cast<uint32_t>(cr::IspAaModeType::kAa4x); break;
    case 8: aa_mode = static_cast<uint32_t>(cr::IspAaModeType::kAa8x); break;
    default: return GpuStatus::Invalid;
  }
  uint32_t pixel_width = 0;
  switch (d.pixel_output_registers) {
    case 1: pixel_width = static_cast<uint32_t>(cr::PixelWidth::k1register); break;
    case 2: pixel_width = static_cast<uint32_t>(cr::PixelWidth::k2registers); break;
    case 4: pixel_width = static_cast<uint32_t>(cr::PixelWidth::k4registers); break;
    case 8: pixel_width = static_cast<uint32_t>(cr::PixelWidth::k8registers); break;
    default: return GpuStatus::Invalid;
  }

  Word64 scissor, dbias, oclqry, zlsctl, zload, sload, border, bg[3], prbg[3];
  Word32 pixel_ctl, bgvals, aa, isp_ctl, eop_info, eop_data;
  bool ok = csb::set_address(scissor.view(), cr::IspScissorBase::addr, d.scissor_table);
  ok = ok && csb::set_address(dbias.view(), cr::IspDbiasBase::addr, d.depth_bias_table);
  ok = ok && csb::set_address(oclqry.view(), cr::IspOclqryBase::addr, d.occlusion_results);
  ok = ok && csb::set_address(border.view(), cr::TpuBorderColourTablePdm::border_colour_table_address, d.border_colour_table);

  // Depth and stencil: the ZLS formats, the extents in ISP tiles minus one, load and store enables, the forced load / store that go with them.
  const DepthTargetDesc& z = d.depth;
  uint32_t depth_clear = 0;
  if (z.present || z.stencil) {
    const uint32_t tile_x = static_cast<uint32_t>(info.value(Feature::TileSizeX, 16)), tile_y = static_cast<uint32_t>(info.value(Feature::TileSizeY, 16));
    if (tile_x == 0 || tile_y == 0 || z.width == 0 || z.height == 0 || z.width > 16384 || z.height > 16384) [[unlikely]] return GpuStatus::Invalid;
    const uint32_t tiles_x = (z.width + tile_x - 1) / tile_x, tiles_y = (z.height + tile_y - 1) / tile_y;
    const uint32_t format = z.format == DepthFormat::F32 ? static_cast<uint32_t>(cr::ZlsFormatType::kF32z)
                            : z.format == DepthFormat::Unorm24 ? static_cast<uint32_t>(cr::ZlsFormatType::k24bitint)
                                                               : static_cast<uint32_t>(cr::ZlsFormatType::k16bitint);
    ok = ok && csb::set(zlsctl.view(), cr::IspZlsctl::zlsextent_x_z, tiles_x - 1) && csb::set(zlsctl.view(), cr::IspZlsctl::zlsextent_y_z, tiles_y - 1);
    ok = ok && csb::set(zlsctl.view(), cr::IspZlsctl::zloadformat, format) && csb::set(zlsctl.view(), cr::IspZlsctl::zstoreformat, format);
    const bool z_load = z.present && z.load, z_store = z.present && z.store, s_load = z.stencil && z.stencil_load, s_store = z.stencil && z.stencil_store;
    ok = ok && csb::set(zlsctl.view(), cr::IspZlsctl::zloaden, z_load) && csb::set(zlsctl.view(), cr::IspZlsctl::zstoreen, z_store);
    ok = ok && csb::set(zlsctl.view(), cr::IspZlsctl::sloaden, s_load) && csb::set(zlsctl.view(), cr::IspZlsctl::sstoreen, s_store);
    ok = ok && csb::set(zlsctl.view(), cr::IspZlsctl::forcezload, z_load || s_load) && csb::set(zlsctl.view(), cr::IspZlsctl::forcezstore, z_store || s_store);
    if (z.present) ok = ok && csb::set_address(zload.view(), cr::IspZloadBase::addr, z.address);
    if (z.stencil) {
      ok = ok && csb::set_address(sload.view(), cr::IspStencilLoadBase::addr, z.stencil_address) && csb::set(sload.view(), cr::IspStencilLoadBase::enable, 1);
    }
    if (z.present) depth_clear = z.clear_bits;
    if (z.format == DepthFormat::Unorm24 && depth_clear > 0xFF'FFFFu) [[unlikely]] return GpuStatus::Invalid;
    if (z.format == DepthFormat::Unorm16 && depth_clear > 0xFFFFu) [[unlikely]] return GpuStatus::Invalid;
  }

  // The background programs: BGRND0 (pixel program, upload code), BGRND1 (upload data), BGRND3 (sizes, at least one temporary unit).
  auto background = [&](const BackgroundProgram& p, Word64 (&w)[3]) {
    bool b = csb::set_address(w[0].view(), cr::PdsBgrnd0Base::shader_addr, p.pixel_program);
    b = b && csb::set_address(w[0].view(), cr::PdsBgrnd0Base::texunicode_addr, p.upload_code);
    b = b && csb::set_address(w[1].view(), cr::PdsBgrnd1Base::texturedata_addr, p.upload_data);
    b = b && csb::set_register_bytes(w[2].view(), cr::PdsBgrnd3Sizeinfo::usc_sharedsize, p.shared_bytes);
    b = b && csb::set_register_bytes(w[2].view(), cr::PdsBgrnd3Sizeinfo::pds_texturestatesize, p.upload_data_bytes);
    const uint32_t temps = p.upload_temp_bytes != 0 ? p.upload_temp_bytes : 1;
    return b && csb::set_register_bytes(w[2].view(), cr::PdsBgrnd3Sizeinfo::pds_tempsize, temps);
  };
  ok = ok && background(d.background, bg) && background(d.partial_render_background, prbg);

  ok = ok && csb::set(pixel_ctl.view(), cr::UscPixelOutputCtrl::width, pixel_width);
  ok = ok && csb::set(bgvals.view(), cr::IspBgobjvals::enablebgtag, 1) && csb::set(bgvals.view(), cr::IspBgobjvals::mask, 1);
  ok = ok && csb::set(bgvals.view(), cr::IspBgobjvals::stencil, z.stencil ? z.stencil_clear : 0);
  ok = ok && csb::set(aa.view(), cr::IspAa::mode, aa_mode);
  ok = ok && csb::set(isp_ctl.view(), cr::IspCtl::sample_pos, 1);
  ok = ok && csb::set(isp_ctl.view(), cr::IspCtl::process_empty_tiles, d.process_empty_tiles ? 1 : 0);
  ok = ok && csb::set(isp_ctl.view(), cr::IspCtl::dbias_is_int, d.depth_bias_is_int ? 1 : 0);
  // skip_init_hdrs on multicore cores with the simple internal parameter format; cleared on BRN72168 / BRN72463 cores (the document names the
  // condition "certain tile-row counts" without the counts: never skipping the initialisation is the safe side).
  const bool skip = info.has(Feature::GpuMulticoreSupport) && info.has(Feature::SimpleInternalParameterFormat) &&
                    !user_mode_quirk(core.bvnc, 72168) && !user_mode_quirk(core.bvnc, 72463);
  ok = ok && (!skip || csb::set(isp_ctl.view(), cr::IspCtl::skip_init_hdrs, 1));
  ok = ok && csb::set_address(eop_data.view(), cr::EventPixelPdsData::addr, d.end_of_tile.data);
  ok = ok && csb::set_register_bytes(eop_info.view(), cr::EventPixelPdsInfo::const_size, d.end_of_tile.data_bytes);
  ok = ok && csb::set_register_bytes(eop_info.view(), cr::EventPixelPdsInfo::temp_stride, d.end_of_tile.temp_stride_bytes);
  ok = ok && csb::set_register_bytes(eop_info.view(), cr::EventPixelPdsInfo::usc_sr_size, d.end_of_tile.shared_bytes);
  if (!ok) [[unlikely]] return GpuStatus::Invalid;

  // The PBE register words of every colour target (u64 [8][3]), the unused targets 0.
  uint8_t pbe_bytes[kRenderColourTargets * kPbeWordsPerTarget * 8] = {};
  for (uint32_t t = 0; t < d.colour_targets; ++t) {
    uint64_t words[kPbeWordsPerTarget];
    if (!pbe_target_words(core, d.colour[t], words)) [[unlikely]] return GpuStatus::Invalid;
    for (uint32_t i = 0; i < kPbeWordsPerTarget; ++i)
      for (uint32_t b = 0; b < 8; ++b) pbe_bytes[(t * kPbeWordsPerTarget + i) * 8 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  }
  uint8_t bg_bytes[24] = {}, prbg_bytes[24] = {}, clear_bytes[kUscClearRegisters * 4] = {};
  for (uint32_t i = 0; i < 3; ++i)
    for (uint32_t b = 0; b < 8; ++b) {
      bg_bytes[i * 8 + b] = static_cast<uint8_t>(bg[i].value() >> (8 * b));
      prbg_bytes[i * 8 + b] = static_cast<uint8_t>(prbg[i].value() >> (8 * b));
    }
  for (uint32_t i = 0; i < kUscClearRegisters; ++i)
    for (uint32_t b = 0; b < 4; ++b) clear_bytes[i * 4 + b] = static_cast<uint8_t>(d.clear_registers[i] >> (8 * b));

  PvrRogueStreamWriter writer(streams::StreamKind::Frag, info);
  ok = writer.set(kFrag + FragRegs::isp_scissor_base.offset, scissor.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_dbias_base.offset, dbias.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_oclqry_base.offset, oclqry.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_zlsctl.offset, zlsctl.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_zload_store_base.offset, zload.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_stencil_load_store_base.offset, sload.value());
  // FB_CDC_ZLS: framebuffer compression of depth and stencil is not used, so its words stay 0 on the cores that carry it (status file).
  ok = ok && writer.set_array(kFrag + FragRegs::pbe_word.offset, ConstByteView(pbe_bytes, sizeof(pbe_bytes)));
  ok = ok && writer.set(kFrag + FragRegs::tpu_border_colour_table.offset, border.value());
  ok = ok && writer.set_array(kFrag + FragRegs::pds_bgnd.offset, ConstByteView(bg_bytes, sizeof(bg_bytes)));
  ok = ok && writer.set_array(kFrag + FragRegs::pds_pr_bgnd.offset, ConstByteView(prbg_bytes, sizeof(prbg_bytes)));
  ok = ok && writer.set_array(kFrag + FragRegs::usc_clear_register.offset, ConstByteView(clear_bytes, sizeof(clear_bytes)));
  ok = ok && writer.set(kFrag + FragRegs::usc_pixel_output_ctrl.offset, pixel_ctl.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_bgobjdepth.offset, depth_clear);
  ok = ok && writer.set(kFrag + FragRegs::isp_bgobjvals.offset, bgvals.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_aa.offset, aa.value());
  ok = ok && writer.set(kFrag + FragRegs::isp_ctl.offset, isp_ctl.value());
  ok = ok && writer.set(kFrag + FragRegs::event_pixel_pds_info.offset, eop_info.value());
  ok = ok && writer.set(kFrag + FragRegs::view_idx.offset, d.view_index);
  ok = ok && writer.set(kFrag + FragRegs::event_pixel_pds_data.offset, eop_data.value());
  ok = ok && writer.set(FragCmd::zls_stride.offset, z.zls_stride) && writer.set(FragCmd::sls_stride.offset, z.sls_stride);
  if (ok && writer.present(kFrag + FragRegs::tpu.offset)) {
    uint32_t tpu = 0;
    ok = tpu_word(&tpu) && writer.set(kFrag + FragRegs::tpu.offset, tpu);
  }
  if (!ok) [[unlikely]] return GpuStatus::Invalid;
  return writer.write(out);
}

}  // namespace hardware::pvr_rogue
