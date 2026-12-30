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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"

namespace hardware::amd_navi3x::state {
namespace {

namespace r = reg::render;
namespace d = reg::render::desc;
namespace ev = reg::render::enums::VgtEventType;
using surface::SwizzleMode;

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint8_t kOpEventWrite = 0x46, kOpReleaseMem = 0x49, kOpAcquireMem = 0x58;

// Whether `value` fits the field.
constexpr bool fits(driver::RegisterField f, uint64_t value) { return f.bits >= 32 || value < (uint64_t{1} << f.bits); }
bool aligned256(uint64_t address) { return (address & 0xFF) == 0 && address < kAddressLimit; }

uint32_t event_number(ReleaseEvent e) {
  constexpr uint32_t kNumbers[4] = {ev::kBottomOfPipeTs, ev::kCacheFlushAndInvTsEvent, ev::kPsDone, ev::kCsDone};
  return kNumbers[static_cast<uint32_t>(e) & 3];
}
// End-of-pipe timestamps take event index 5, PS_DONE / CS_DONE index 6 (11.6).
uint32_t event_index(ReleaseEvent e) { return e == ReleaseEvent::kPsDone || e == ReleaseEvent::kCsDone ? 6 : 5; }

bool dst_sel_ok(const uint8_t (&sel)[4]) { return (sel[0] | sel[1] | sel[2] | sel[3]) < 8; }

// Colour target registers repeat: 0x3C bytes per target from CB_COLOR0_BASE .. CB_COLOR0_DCC_BASE, 4 bytes for the _EXT, ATTRIB2 and
// ATTRIB3 arrays (11.4).
template <class R> void add_target(RegList& out, uint32_t slot, uint32_t stride_bytes, uint32_t value) {
  out.add(R::kSpace, R::kIndex + slot * (stride_bytes / 4), value);
}

}  // namespace

void RegList::add(RegisterSpace space, uint32_t index, uint32_t value) {
  if (!ok_ || count_ >= storage_.size()) [[unlikely]] {
    ok_ = false;
    return;
  }
  storage_[count_] = RegWrite{space, index, value};
  ++count_;
}

namespace {
constexpr uint8_t kSetUconfigReg = 0x79;
constexpr uint32_t kUconfigDwords = 0x4000;   // 0x30000-0x3FFFF
}  // namespace

bool emit_register_writes(amd_core::AmdCorePm4Writer& writer, ArrayView<const RegWrite> writes) {
  uint32_t run[64];
  uint64_t i = 0;
  while (i < writes.size()) {
    const RegWrite first = writes[i];
    uint32_t n = 0;
    while (i + n < writes.size() && n < 64 && writes[i + n].space == first.space && writes[i + n].index == first.index + n) {
      run[n] = writes[i + n].value;
      ++n;
    }
    if (first.space == RegisterSpace::kUconfig) {
      // The user-config space of GFX11 is 0x30000-0x3FFFF (Navi3x.Registers.md): REG_OFFSET reaches 0x3FFF dwords past 0xC000, beyond
      // the 0xC000-0xC3FF that the shared packet table allows (status file, integration request I-UCONFIG). The attribute ring's
      // SPI_GS_THROTTLE_CNTL1 (0x31110) is one of those registers, so the packet is written here.
      if (first.index > kUconfigDwords || n > kUconfigDwords - first.index) [[unlikely]] {
        writer.refuse();
        return false;
      }
      writer.word(amd_core::pm4::type3_header(kSetUconfigReg, n));
      writer.word(first.index);
      for (uint32_t k = 0; k < n; ++k) writer.word(run[k]);
    } else {
      writer.set_registers(first.space, amd_core::pm4::register_range(first.space).start + first.index, ArrayView<const uint32_t>(run, n));
    }
    i += n;
  }
  return writer.ok();
}

// --- image descriptor ----------------------------------------------------------------------------------------------------------

Optional<ImageDescriptor> image_descriptor(const ChipInfo& chip, const ImageView& v) {
  const bool msaa = v.samples_log2 != 0;
  const uint32_t format = v.depth_view && v.format == uint32_t{r::enums::Gfx11Format::kGfx11Format32Float}
                              ? uint32_t{r::enums::Gfx11Format::kGfx11Format32FloatClamp}
                              : v.format;
  if (!aligned256(v.address) || v.width == 0 || v.height == 0 || v.width > 16384 || v.height > 16384) [[unlikely]] return {};
  if (!fits(d::SqImgRsrcWord1::kFormat, format) || !fits(d::SqImgRsrcWord3::kType, v.type) || !dst_sel_ok(v.dst_sel) ||
      v.bc_swizzle > 5 || v.samples_log2 > 3) [[unlikely]] {
    return {};
  }
  if (!surface::swizzle_mode(static_cast<uint32_t>(v.mode)).has_value() || v.tile_swizzle > 0xFF) [[unlikely]] return {};
  if (!msaa && (v.levels == 0 || v.levels > 16 || v.base_level > v.last_level || v.last_level >= v.levels)) [[unlikely]] return {};
  if (v.first_layer > v.last_layer || !fits(d::SqImgRsrcWord4::kBaseArray, v.first_layer)) [[unlikely]] return {};
  uint32_t depth_field = v.last_layer, pitch_msb = 0;
  if (v.custom_pitch) {
    // A linear 1D / non-array 2D view only; the pitch is a multiple of 256 bytes.
    const uint64_t pitch_bytes = uint64_t{v.pitch} * v.bytes_per_element;
    if (v.mode != SwizzleMode::kLinear || v.first_layer != 0 || v.last_layer != 0 || v.pitch == 0 || v.pitch > 16384 ||
        pitch_bytes % 256 != 0) [[unlikely]] {
      return {};
    }
    depth_field = (v.pitch - 1) & 0x1FFF;
    pitch_msb = (v.pitch - 1) >> 13;
  } else if (!fits(d::SqImgRsrcWord4::kDepth, v.last_layer)) [[unlikely]] {
    return {};
  }
  const bool meta = v.dcc || v.tc_htile;
  if (meta && (!aligned256(v.meta_address) || v.meta_alignment_log2 < 8 || v.meta_alignment_log2 > 40)) [[unlikely]] return {};
  if (v.write_compress && (!v.dcc || !surface::dcc_image_store_allowed(chip, v.dcc_settings))) [[unlikely]] return {};

  ImageDescriptor out{};
  const uint32_t max_mip = msaa ? v.samples_log2 : v.levels - 1;
  const uint32_t min_lod = v.min_lod > 15 * 256 ? 15 * 256 : v.min_lod;
  out.words[0] = static_cast<uint32_t>(v.address >> 8) | v.tile_swizzle;
  out.words[1] = d::SqImgRsrcWord1::kBaseAddressHi.place(static_cast<uint32_t>(v.address >> 40)) | d::SqImgRsrcWord1::kMaxMip.place(max_mip) |
                 d::SqImgRsrcWord1::kFormat.place(format) | d::SqImgRsrcWord1::kWidthLo.place((v.width - 1) & 3);
  out.words[2] = d::SqImgRsrcWord2::kWidthHi.place((v.width - 1) >> 2) | d::SqImgRsrcWord2::kHeight.place(v.height - 1);
  out.words[3] = d::SqImgRsrcWord3::kDstSelX.place(v.dst_sel[0]) | d::SqImgRsrcWord3::kDstSelY.place(v.dst_sel[1]) |
                 d::SqImgRsrcWord3::kDstSelZ.place(v.dst_sel[2]) | d::SqImgRsrcWord3::kDstSelW.place(v.dst_sel[3]) |
                 d::SqImgRsrcWord3::kBaseLevel.place(msaa ? 0 : v.base_level) |
                 d::SqImgRsrcWord3::kLastLevel.place(msaa ? v.samples_log2 : v.last_level) |
                 d::SqImgRsrcWord3::kBcSwizzle.place(v.bc_swizzle) | d::SqImgRsrcWord3::kType.place(v.type) |
                 d::SqImgRsrcWord3::kSwMode.place(static_cast<uint32_t>(v.mode));
  out.words[4] = d::SqImgRsrcWord4::kDepth.place(depth_field) | d::SqImgRsrcWord4::kPitchMsb.place(pitch_msb) |
                 d::SqImgRsrcWord4::kBaseArray.place(v.first_layer);
  out.words[5] = d::SqImgRsrcWord5::kArrayPitch.place(v.uav3d ? 1 : 0) | d::SqImgRsrcWord5::kPerfMod.place(4) |
                 d::SqImgRsrcWord5::kMinLodLo.place(min_lod & 0x1F);
  uint32_t w6 = d::SqImgRsrcWord6::kMinLodHi.place(min_lod >> 5);
  uint64_t meta_address = v.meta_address;
  if (v.dcc) {
    // The DCC address carries the tile swizzle, masked to the metadata alignment.
    meta_address |= (uint64_t{v.tile_swizzle} << 8) & ((uint64_t{1} << v.meta_alignment_log2) - 1);
    w6 |= d::SqImgRsrcWord6::kMaxUncompressedBlockSize.place(1) |
          d::SqImgRsrcWord6::kMaxCompressedBlockSize.place(static_cast<uint32_t>(v.dcc_settings.max_compressed)) |
          d::SqImgRsrcWord6::kAlphaIsOnMsb.place(v.alpha_is_on_msb);
  }
  if (meta) {
    w6 |= d::SqImgRsrcWord6::kCompressionEn.place(1) | d::SqImgRsrcWord6::kMetaPipeAligned.place(v.meta_pipe_aligned) |
          d::SqImgRsrcWord6::kWriteCompressEnable.place(v.write_compress) |
          d::SqImgRsrcWord6::kIterate256.place(v.tc_htile && msaa) |
          d::SqImgRsrcWord6::kMetaDataAddressLo.place(static_cast<uint32_t>(meta_address >> 8) & 0xFF);
    out.words[7] = static_cast<uint32_t>(meta_address >> 16);
  }
  out.words[6] = w6;
  return out;
}

// --- buffers -------------------------------------------------------------------------------------------------------------------

Optional<BufferDescriptor> buffer_descriptor(const BufferView& v) {
  if (v.address >= kAddressLimit || !fits(d::SqBufRsrcWord1::kStride, v.stride) || v.swizzle_enable > 3 || !dst_sel_ok(v.dst_sel) ||
      !fits(d::SqBufRsrcWord3::kFormat, v.format) || v.index_stride > 3 || v.oob_select > 3) [[unlikely]] {
    return {};
  }
  BufferDescriptor out{};
  out.words[0] = static_cast<uint32_t>(v.address);
  out.words[1] = d::SqBufRsrcWord1::kBaseAddressHi.place(static_cast<uint32_t>(v.address >> 32)) | d::SqBufRsrcWord1::kStride.place(v.stride) |
                 d::SqBufRsrcWord1::kSwizzleEnable.place(v.swizzle_enable);
  out.words[2] = v.num_records;
  out.words[3] = d::SqBufRsrcWord3::kDstSelX.place(v.dst_sel[0]) | d::SqBufRsrcWord3::kDstSelY.place(v.dst_sel[1]) |
                 d::SqBufRsrcWord3::kDstSelZ.place(v.dst_sel[2]) | d::SqBufRsrcWord3::kDstSelW.place(v.dst_sel[3]) |
                 d::SqBufRsrcWord3::kFormat.place(v.format) | d::SqBufRsrcWord3::kIndexStride.place(v.index_stride) |
                 d::SqBufRsrcWord3::kAddTidEnable.place(v.add_tid) | d::SqBufRsrcWord3::kOobSelect.place(v.oob_select) |
                 d::SqBufRsrcWord3::kType.place(0);
  return out;
}

bool buffer_access_out_of_bounds(const BufferView& v, uint64_t index, uint64_t offset, uint64_t payload) {
  const uint64_t end = offset + payload;   // both are caller sizes well below 2^63
  const bool index_out = index >= v.num_records;
  const bool stride_out = end > v.stride;
  switch (v.oob_select & 3) {
    case 0: return index_out | stride_out;
    case 1: return index_out;
    case 2: return v.num_records == 0;
    default: return (v.swizzle_enable != 0 && v.stride != 0) ? (index_out | stride_out) : end > v.num_records;
  }
}

namespace {
BufferView attribute_ring_base(uint64_t address) {
  BufferView v;
  v.address = address;
  v.format = r::enums::Gfx11Format::kGfx11Format32323232Float;
  v.oob_select = 0;
  v.swizzle_enable = 3;   // 16-byte elements
  v.index_stride = 2;     // 32 elements
  return v;
}
}  // namespace

Optional<BufferDescriptor> attribute_ring_descriptor_radv(uint64_t ring_address, uint32_t ring_bytes) {
  BufferView v = attribute_ring_base(ring_address);
  v.num_records = ring_bytes;
  v.stride = 0;
  return buffer_descriptor(v);
}

Optional<BufferDescriptor> attribute_ring_descriptor_radeonsi(uint64_t wave_address, uint32_t param_exports, uint32_t prim_param_exports) {
  BufferView v = attribute_ring_base(wave_address);
  v.num_records = 0xFFFFFFFFu;
  const uint64_t stride = 16 * (uint64_t{param_exports == 0 ? 1 : param_exports} + prim_param_exports);
  if (!fits(d::SqBufRsrcWord1::kStride, stride)) [[unlikely]] return {};
  v.stride = static_cast<uint32_t>(stride);
  return buffer_descriptor(v);
}

Optional<uint32_t> sampler_word3_border(uint32_t word3, uint32_t ptr, uint32_t type) {
  if (!fits(d::SqImgSampWord3::kBorderColorPtr, ptr) || !fits(d::SqImgSampWord3::kBorderColorType, type)) [[unlikely]] return {};
  const uint32_t mask = d::SqImgSampWord3::kBorderColorPtr.mask() | d::SqImgSampWord3::kBorderColorType.mask();
  return (word3 & ~mask) | d::SqImgSampWord3::kBorderColorPtr.place(ptr) | d::SqImgSampWord3::kBorderColorType.place(type);
}

// --- colour and depth targets ------------------------------------------------------------------------------------------------

bool color_target_registers(const ChipInfo& chip, const ColorTarget& t, RegList& out) {
  namespace cf = r::enums::ColorFormat;
  namespace nt = r::enums::SurfaceNumber;
  if (t.slot > 7 || !aligned256(t.address) || t.tile_swizzle > 0xFF || t.width == 0 || t.height == 0 || t.width > 16384 ||
      t.height > 16384 || t.levels == 0 || t.levels > 16 || t.layers == 0 || t.first_layer > t.last_layer || t.level >= t.levels) [[unlikely]] {
    return false;
  }
  if (!fits(r::CbColor0Info::kFormat, t.format) || t.number_type > 7 || t.comp_swap > 3 || t.storage_samples_log2 > 3 ||
      !fits(r::CbColor0View::kSliceMax, t.last_layer) || !fits(r::CbColor0Attrib3::kMip0Depth, t.layers - 1)) [[unlikely]] {
    return false;
  }
  if (!surface::mode_allowed(t.mode, t.resource_type, t.dcc ? uint32_t{surface::kUseDcc} : 0u)) [[unlikely]] return false;
  uint32_t mip0_width = t.width - 1;
  if (t.custom_pitch) {
    if (t.mode != SwizzleMode::kLinear || t.pitch == 0 || t.pitch > 16384) [[unlikely]] return false;
    mip0_width = t.pitch - 1;
  }
  if (t.dcc && (!aligned256(t.dcc_address) || t.dcc_alignment_log2 < 8 || t.dcc_alignment_log2 > 40)) [[unlikely]] return false;

  const bool norm = t.number_type == nt::kNumberUnorm || t.number_type == nt::kNumberSnorm || t.number_type == nt::kNumberSrgb;
  const bool integer = t.number_type == nt::kNumberUint || t.number_type == nt::kNumberSint;
  const bool f824 = t.format == cf::kColor824 || t.format == cf::kColor248;
  const bool bypass = integer || f824 || t.format == cf::kColorX24832Float;
  const uint32_t info = r::CbColor0Info::kFormat.place(t.format) | r::CbColor0Info::kNumberType.place(t.number_type) |
                        r::CbColor0Info::kCompSwap.place(t.comp_swap) | r::CbColor0Info::kBlendClamp.place(norm && !bypass) |
                        r::CbColor0Info::kBlendBypass.place(bypass) | r::CbColor0Info::kSimpleFloat.place(1) |
                        r::CbColor0Info::kRoundMode.place(!norm && !f824);
  const uint64_t dcc_address = t.dcc_address | ((uint64_t{t.tile_swizzle} << 8) & ((uint64_t{1} << t.dcc_alignment_log2) - 1));
  constexpr uint32_t kStride = 0x3C;
  add_target<r::CbColor0Base>(out, t.slot, kStride, static_cast<uint32_t>(t.address >> 8) | t.tile_swizzle);
  add_target<r::CbColor0View>(out, t.slot, kStride,
                              r::CbColor0View::kSliceStart.place(t.first_layer) | r::CbColor0View::kSliceMax.place(t.last_layer) |
                                  r::CbColor0View::kMipLevel.place(t.level));
  add_target<r::CbColor0Info>(out, t.slot, kStride, info);
  add_target<r::CbColor0Attrib>(out, t.slot, kStride,
                                r::CbColor0Attrib::kNumFragments.place(t.storage_samples_log2) |
                                    r::CbColor0Attrib::kForceDstAlpha1.place(t.force_dst_alpha_1));
  add_target<r::CbColor0FdccControl>(out, t.slot, kStride, surface::cb_fdcc_control(chip, t.dcc_settings, t.dcc, t.samples_log2));
  add_target<r::CbColor0DccBase>(out, t.slot, kStride, t.dcc ? static_cast<uint32_t>(dcc_address >> 8) : 0);
  add_target<r::CbColor0BaseExt>(out, t.slot, 4, static_cast<uint32_t>(t.address >> 40));
  add_target<r::CbColor0DccBaseExt>(out, t.slot, 4, t.dcc ? static_cast<uint32_t>(dcc_address >> 40) : 0);
  add_target<r::CbColor0Attrib2>(out, t.slot, 4,
                                 r::CbColor0Attrib2::kMip0Height.place(t.height - 1) | r::CbColor0Attrib2::kMip0Width.place(mip0_width) |
                                     r::CbColor0Attrib2::kMaxMip.place(t.levels - 1));
  add_target<r::CbColor0Attrib3>(out, t.slot, 4,
                                 r::CbColor0Attrib3::kMip0Depth.place(t.layers - 1) |
                                     r::CbColor0Attrib3::kColorSwMode.place(static_cast<uint32_t>(t.mode)) |
                                     r::CbColor0Attrib3::kResourceType.place(static_cast<uint32_t>(t.resource_type)) |
                                     r::CbColor0Attrib3::kDccPipeAligned.place(t.dcc && t.dcc_pipe_aligned));
  return out.ok();
}

bool depth_target_registers(const DepthTarget& t, RegList& out) {
  if (!aligned256(t.z_address) || (t.has_stencil && !aligned256(t.stencil_address)) || (t.htile && !aligned256(t.htile_address))) [[unlikely]] {
    return false;
  }
  if (t.z_format > 3 || t.width == 0 || t.height == 0 || t.width > 16384 || t.height > 16384 || t.levels == 0 || t.levels > 16 ||
      t.level >= t.levels || t.samples_log2 > 3 || t.first_layer > t.last_layer || t.last_layer > 0x1FFF ||
      t.decompress_on_n_zplanes > 15) [[unlikely]] {
    return false;
  }
  if (!surface::mode_allowed(t.mode, surface::ResourceType::k2D, surface::kUseDepthStencil)) [[unlikely]] return false;
  const uint32_t sw = static_cast<uint32_t>(t.mode);
  uint32_t z_info = r::DbZInfo::kFormat.place(t.z_format) | r::DbZInfo::kNumSamples.place(t.samples_log2) | r::DbZInfo::kSwMode.place(sw) |
                    r::DbZInfo::kMaxmip.place(t.levels - 1) | r::DbZInfo::kIterate256.place(1);
  uint32_t s_info = r::DbStencilInfo::kFormat.place(t.has_stencil ? 1 : 0) | r::DbStencilInfo::kSwMode.place(sw) |
                    r::DbStencilInfo::kIterate256.place(1);
  if (t.htile) {
    z_info |= r::DbZInfo::kTileSurfaceEnable.place(1) | r::DbZInfo::kAllowExpclear.place(t.allow_expclear) |
              r::DbZInfo::kDecompressOnNZplanes.place(t.decompress_on_n_zplanes);
    s_info |= r::DbStencilInfo::kTileStencilDisable.place(t.htile_stencil_disabled) |
              r::DbStencilInfo::kAllowExpclear.place(t.allow_expclear && !t.htile_stencil_disabled);
    if (t.tc_compatible) {
      z_info |= r::DbZInfo::kIterateFlush.place(1);
      s_info |= r::DbStencilInfo::kIterateFlush.place(!t.htile_stencil_disabled);
    }
  }
  const uint32_t view = r::DbDepthView::kSliceStart.place(t.first_layer & 0x7FF) | r::DbDepthView::kSliceStartHi.place(t.first_layer >> 11) |
                        r::DbDepthView::kSliceMax.place(t.last_layer & 0x7FF) | r::DbDepthView::kSliceMaxHi.place(t.last_layer >> 11) |
                        r::DbDepthView::kZReadOnly.place(t.z_read_only) | r::DbDepthView::kStencilReadOnly.place(t.stencil_read_only) |
                        r::DbDepthView::kMipid.place(t.level);
  const uint64_t stencil = t.has_stencil ? t.stencil_address : 0;
  out.add<r::DbDepthView>(view);
  out.add<r::DbDepthSizeXy>(r::DbDepthSizeXy::kXMax.place(t.width - 1) | r::DbDepthSizeXy::kYMax.place(t.height - 1));
  out.add<r::DbZInfo>(z_info);
  out.add<r::DbStencilInfo>(s_info);
  out.add<r::DbZReadBase>(static_cast<uint32_t>(t.z_address >> 8));
  out.add<r::DbStencilReadBase>(static_cast<uint32_t>(stencil >> 8));
  out.add<r::DbZWriteBase>(static_cast<uint32_t>(t.z_address >> 8));
  out.add<r::DbStencilWriteBase>(static_cast<uint32_t>(stencil >> 8));
  out.add<r::DbZReadBaseHi>(static_cast<uint32_t>(t.z_address >> 40));
  out.add<r::DbStencilReadBaseHi>(static_cast<uint32_t>(stencil >> 40));
  out.add<r::DbZWriteBaseHi>(static_cast<uint32_t>(t.z_address >> 40));
  out.add<r::DbStencilWriteBaseHi>(static_cast<uint32_t>(stencil >> 40));
  if (t.htile) {
    out.add<r::DbHtileDataBase>(static_cast<uint32_t>(t.htile_address >> 8));
    out.add<r::DbHtileDataBaseHi>(static_cast<uint32_t>(t.htile_address >> 40));
    out.add<r::DbHtileSurface>(r::DbHtileSurface::kPipeAligned.place(1) | r::DbHtileSurface::kFullCache.place(1));
  }
  return out.ok();
}

// --- GDS -------------------------------------------------------------------------------------------------------------------------

bool emit_gds_switch(const AmdNavi3xGc& gc, amd_core::AmdCorePm4Writer& writer, uint32_t vmid, const GdsAllocation& g) {
  namespace gr = reg::gc;
  if (vmid > 15 || !fits(gr::GdsVmid0Base::kBase, g.gds_base) || !fits(gr::GdsVmid0Size::kSize, g.gds_size) ||
      !fits(gr::GdsGwsVmid0::kBase, g.gws_base) || !fits(gr::GdsGwsVmid0::kSize, g.gws_size) || g.oa_base + g.oa_size > 16) [[unlikely]] {
    writer.refuse();
    return false;
  }
  const uint32_t oa = (1u << (g.oa_size + g.oa_base)) - (1u << g.oa_base);
  writer.write_register(reg::gc_dword(AmdNavi3xGc::offset(gc.at<gr::GdsVmid0Base>(), 2 * vmid)), g.gds_base);
  writer.write_register(reg::gc_dword(AmdNavi3xGc::offset(gc.at<gr::GdsVmid0Size>(), 2 * vmid)), g.gds_size);
  writer.write_register(reg::gc_dword(AmdNavi3xGc::offset(gc.at<gr::GdsGwsVmid0>(), vmid)),
                        gr::GdsGwsVmid0::kSize.place(g.gws_size) | gr::GdsGwsVmid0::kBase.place(g.gws_base));
  writer.write_register(reg::gc_dword(AmdNavi3xGc::offset(gc.at<gr::GdsOaVmid0>(), vmid)), oa);
  return writer.ok();
}

uint32_t gds_compute_max_wave_id(uint32_t total_cus) { return total_cus == 0 ? 0 : total_cus * 32 - 1; }

// --- rings -----------------------------------------------------------------------------------------------------------------------

uint32_t attribute_ring_bytes_per_se(const ChipInfo& chip, uint64_t l2_bytes) {
  constexpr uint64_t kKiB = 1024, k64KiB = 64 * kKiB;
  uint64_t bytes = chip.mall ? 1400 * kKiB : (l2_bytes >= 2 * kKiB * kKiB ? 768 * kKiB : l2_bytes / 2);
  bytes = (bytes + k64KiB - 1) & ~(k64KiB - 1);
  return static_cast<uint32_t>(bytes);
}

bool attribute_ring_registers(const ChipInfo& chip, const AttributeRing& ring, RegList& out) {
  constexpr uint64_t k64KiB = 64 * 1024, k16MiB = 16 * 1024 * 1024;
  const uint64_t total = uint64_t{ring.bytes_per_se} * ring.shader_engines;
  if ((ring.address & (k64KiB - 1)) != 0 || ring.address >= kAddressLimit || ring.bytes_per_se < k64KiB ||
      (ring.bytes_per_se & (k64KiB - 1)) != 0 || ring.shader_engines == 0 || total > k16MiB ||
      static_cast<uint32_t>(ring.address >> 32) != ring.descriptor_high) [[unlikely]] {
    return false;
  }
  out.add<r::SpiGsThrottleCntl1>(0x12355123u);
  out.add<r::SpiGsThrottleCntl2>(0x0001544Du);
  out.add<r::SpiAttributeRingBase>(static_cast<uint32_t>(ring.address >> 16));
  out.add<r::SpiAttributeRingSize>(r::SpiAttributeRingSize::kMemSize.place((ring.bytes_per_se >> 16) - 1) |
                                   r::SpiAttributeRingSize::kBigPage.place(!chip.apu) | r::SpiAttributeRingSize::kL1Policy.place(1));
  return out.ok();
}

TessRingSizes tess_ring_sizes(uint32_t cus_per_sa, uint32_t sas_per_se, uint32_t shader_engines) {
  TessRingSizes s;
  const uint64_t wg = uint64_t{4} * cus_per_sa * sas_per_se;
  s.workgroups_per_se = static_cast<uint32_t>(wg < 256 ? wg : 256);
  s.offchip_bytes = uint64_t{s.workgroups_per_se} * 8192 * 4;
  s.tess_factor_bytes = uint64_t{1024} * 3 * cus_per_sa * sas_per_se * shader_engines;
  return s;
}

bool tess_ring_registers(uint64_t buffer_address, const TessRingSizes& s, uint32_t shader_engines, RegList& out) {
  if (shader_engines == 0 || s.workgroups_per_se == 0 || s.workgroups_per_se > 1024 || s.tess_factor_bytes == 0) [[unlikely]] return false;
  const uint64_t tf_address = buffer_address + s.offchip_bytes;
  const uint64_t tf_size = s.tess_factor_bytes / 4 / shader_engines;
  if (buffer_address >= kAddressLimit || s.offchip_bytes >= kAddressLimit || !aligned256(tf_address) ||
      !fits(r::VgtTfRingSize::kSize, tf_size) || tf_size == 0) [[unlikely]] {
    return false;
  }
  out.add<r::VgtTfRingSize>(r::VgtTfRingSize::kSize.place(static_cast<uint32_t>(tf_size)));
  out.add<r::VgtHsOffchipParam>(r::VgtHsOffchipParam::kOffchipBuffering.place(s.workgroups_per_se - 1) |
                                r::VgtHsOffchipParam::kOffchipGranularity.place(0));
  out.add<r::VgtTfMemoryBase>(static_cast<uint32_t>(tf_address >> 8));
  out.add<r::VgtTfMemoryBaseHi>(r::VgtTfMemoryBaseHi::kBaseHi.place(static_cast<uint32_t>(tf_address >> 40)));
  return out.ok();
}

bool scratch_registers(const Scratch& sc, bool compute, RegList& out) {
  const uint32_t units = sc.bytes_per_wave / 256;
  if (!fits(r::SpiTmpringSize::kWaves, sc.waves) || sc.bytes_per_wave % 256 != 0 || !fits(r::SpiTmpringSize::kWavesize, units) ||
      !aligned256(sc.address)) [[unlikely]] {
    return false;
  }
  const uint32_t size = r::SpiTmpringSize::kWaves.place(sc.waves) | r::SpiTmpringSize::kWavesize.place(units);
  if (compute) {
    out.add<r::ComputeTmpringSize>(size);
    out.add<r::ComputeDispatchScratchBaseLo>(static_cast<uint32_t>(sc.address >> 8));
    out.add<r::ComputeDispatchScratchBaseHi>(static_cast<uint32_t>(sc.address >> 40) & 0xFF);
  } else {
    out.add<r::SpiTmpringSize>(size);
    out.add<r::SpiGfxScratchBaseLo>(static_cast<uint32_t>(sc.address >> 8));
    out.add<r::SpiGfxScratchBaseHi>(static_cast<uint32_t>(sc.address >> 40) & 0xFF);
  }
  return out.ok();
}

// --- synchronisation -----------------------------------------------------------------------------------------------------------

bool emit_release_mem(amd_core::AmdCorePm4Writer& writer, const ReleaseMem& m) {
  const uint32_t data = static_cast<uint32_t>(m.data);
  const bool writes = m.data != ReleaseData::kNone;
  const uint64_t alignment = m.data == ReleaseData::kLow32 ? 4 : 8;
  if ((m.gcr & ~release_gcr::kMask) != 0 || m.cache_policy > 3 || data > 4 || static_cast<uint32_t>(m.interrupt) > 2 || m.mes_action > 3 ||
      (writes && (m.address == 0 || (m.address & (alignment - 1)) != 0 || m.address >= kAddressLimit)) ||
      (!m.compute && m.int_ctxid > 0x0FFFFFFFu)) [[unlikely]] {   // INT_CTXID is 28 bits on PFP / ME, 32 on the MEC
    writer.refuse();
    return false;
  }
  writer.word(amd_core::pm4::type3_header(kOpReleaseMem, 6));
  writer.word(event_number(m.event) | event_index(m.event) << 8 | m.gcr | m.cache_policy << 25);
  writer.word(m.mes_action << 22 | static_cast<uint32_t>(m.interrupt) << 24 | uint32_t{m.add_doorbell_offset} << 28 | data << 29);
  writer.word(writes ? static_cast<uint32_t>(m.address) : 0);
  writer.word(writes ? static_cast<uint32_t>(m.address >> 32) : 0);
  writer.word(m.data == ReleaseData::kLow32 || m.data == ReleaseData::kData64 ? static_cast<uint32_t>(m.value) : 0);
  writer.word(m.data == ReleaseData::kData64 ? static_cast<uint32_t>(m.value >> 32) : 0);
  writer.word(m.int_ctxid);
  return writer.ok();
}

bool emit_acquire_mem(amd_core::AmdCorePm4Writer& writer, AcquireEngine engine, uint32_t gcr) {
  if ((gcr & ~acquire_gcr::kMask) != 0 || static_cast<uint32_t>(engine) > 2) [[unlikely]] {
    writer.refuse();
    return false;
  }
  const bool mec = engine == AcquireEngine::kMec;
  writer.word(amd_core::pm4::type3_header(kOpAcquireMem, 6, mec));
  writer.word(engine == AcquireEngine::kMe ? 1u << 31 : 0);   // ENGINE_SEL; the MEC word is reserved
  writer.word(0xFFFFFFFFu);
  writer.word(mec ? 0xFFu : 0x00FFFFFFu);                      // the MEC size-high field has 8 bits
  writer.word(0);
  writer.word(0);
  writer.word(0x0000000Au);
  writer.word(gcr);
  return writer.ok();
}

Optional<PwsCounter> pws_counter_of(ReleaseEvent event) {
  switch (event) {
    case ReleaseEvent::kBottomOfPipeTs: return PwsCounter::kTimestamp;
    case ReleaseEvent::kPsDone: return PwsCounter::kPsDone;
    case ReleaseEvent::kCsDone: return PwsCounter::kCsDone;
    default: return {};
  }
}

bool emit_pws_signal(amd_core::AmdCorePm4Writer& writer, ReleaseEvent event, uint32_t gcr) {
  if (!pws_counter_of(event).has_value() || (gcr & ~release_gcr::kMask) != 0) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.word(amd_core::pm4::type3_header(kOpReleaseMem, 6));
  writer.word(event_number(event) | event_index(event) << 8 | gcr | 1u << 31);
  for (int i = 0; i < 6; ++i) writer.word(0);
  return writer.ok();
}

bool emit_pws_wait(amd_core::AmdCorePm4Writer& writer, PwsStage stage, PwsCounter counter, uint32_t count, uint32_t gcr) {
  if (static_cast<uint32_t>(stage) > 5 || static_cast<uint32_t>(counter) > 2 || count > 63 || (gcr & ~acquire_gcr::kMask) != 0) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.word(amd_core::pm4::type3_header(kOpAcquireMem, 6));
  writer.word(static_cast<uint32_t>(stage) << 11 | static_cast<uint32_t>(counter) << 14 | 1u << 17 | count << 18);
  writer.word(0xFFFFFFFFu);
  writer.word(0x01FFFFFFu);
  writer.word(0);
  writer.word(0);
  writer.word(1u << 31);
  writer.word(gcr);
  return writer.ok();
}

bool emit_occlusion_counter_setup(amd_core::AmdCorePm4Writer& writer, uint32_t render_backends, uint32_t stride) {
  if (render_backends == 0 || render_backends > 64 || stride > 3) [[unlikely]] {
    writer.refuse();
    return false;
  }
  const uint64_t mask = render_backends == 64 ? ~uint64_t{0} : (uint64_t{1} << render_backends) - 1;
  writer.word(amd_core::pm4::type3_header(kOpEventWrite, 2));
  writer.word(ev::kPixelPipeStatControl | 1u << 8);
  writer.word(0u << 3 | stride << 9 | static_cast<uint32_t>(mask << 11));
  writer.word(static_cast<uint32_t>(mask >> 21));
  return writer.ok();
}

bool emit_event(const ChipInfo& chip, amd_core::AmdCorePm4Writer& writer, uint32_t event_type, uint32_t event_index_value) {
  if (event_type > 0x3F || event_index_value > 0xF || (event_type == ev::kPerfcounterStop && chip.level == Level::kGfx11)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.word(amd_core::pm4::type3_header(kOpEventWrite, 0));
  writer.word(event_type | event_index_value << 8);
  return writer.ok();
}

// --- preamble ----------------------------------------------------------------------------------------------------------------

uint32_t db_rmi_l2_cache_control(bool depth_cache_in_gl2) { return depth_cache_in_gl2 ? 0x00000040u : 0x002A0055u; }
uint32_t cb_rmi_gl2_cache_control(bool color_cache_in_gl2, uint32_t render_backends) {
  if (color_cache_in_gl2) return 0;
  return render_backends <= 4 ? 0x00800004u : 0x00A00005u;
}

bool compute_preamble(const PreambleConfig& c, RegList& out) {
  const uint32_t interleave = c.dispatch_interleave;
  const bool interleave_ok = interleave == 0 || interleave == 64 || interleave == 128 || interleave == 256 || interleave == 512;
  if (c.shader_engines == 0 || c.shader_engines > 8 || !interleave_ok || !aligned256(c.border_color_address)) [[unlikely]] return false;
  const uint32_t se_mask[8] = {
      c.shader_engines > 0 ? 0xFFFFFFFFu : 0, c.shader_engines > 1 ? 0xFFFFFFFFu : 0, c.shader_engines > 2 ? 0xFFFFFFFFu : 0,
      c.shader_engines > 3 ? 0xFFFFFFFFu : 0, c.shader_engines > 4 ? 0xFFFFFFFFu : 0, c.shader_engines > 5 ? 0xFFFFFFFFu : 0,
      c.shader_engines > 6 ? 0xFFFFFFFFu : 0, c.shader_engines > 7 ? 0xFFFFFFFFu : 0,
  };
  out.add<r::TaCsBcBaseAddr>(static_cast<uint32_t>(c.border_color_address >> 8));
  out.add<r::TaCsBcBaseAddrHi>(r::TaCsBcBaseAddrHi::kAddress.place(static_cast<uint32_t>(c.border_color_address >> 40)));
  out.add<r::ComputePgmHi>(r::ComputePgmHi::kData.place(c.address32_high >> 8));
  out.add<r::ComputeDestinationEnSe0>(se_mask[0]);
  out.add<r::ComputeDestinationEnSe1>(se_mask[1]);
  out.add<r::ComputeDestinationEnSe2>(se_mask[2]);
  out.add<r::ComputeDestinationEnSe3>(se_mask[3]);
  out.add<r::ComputeUserAccum0>(0);
  out.add<r::ComputeUserAccum1>(0);
  out.add<r::ComputeUserAccum2>(0);
  out.add<r::ComputeUserAccum3>(0);
  out.add<r::ComputeStaticThreadMgmtSe4>(se_mask[4]);
  out.add<r::ComputeStaticThreadMgmtSe5>(se_mask[5]);
  out.add<r::ComputeStaticThreadMgmtSe6>(se_mask[6]);
  out.add<r::ComputeStaticThreadMgmtSe7>(se_mask[7]);
  out.add<r::ComputeDispatchInterleave>(r::ComputeDispatchInterleave::kInterleave.place(interleave));
  out.add<r::ComputeDispatchTunnel>(0);
  return out.ok();
}

bool graphics_preamble(const ChipInfo& chip, const PreambleConfig& c, RegList& out) {
  if (!aligned256(c.border_color_address) || c.render_backends == 0 || !fits(r::PaScBinnerCntl1::kMaxAllocCount, c.pbb_max_alloc_count)) [[unlikely]] {
    return false;
  }
  constexpr uint32_t kFloat64 = 0x42800000u;   // 64.0f
  const uint32_t pgm_hi = c.address32_high >> 8;
  // SH registers.
  out.add<r::SpiShaderPgmRsrc3Ps>(r::SpiShaderPgmRsrc3Ps::kCuEn.place(0xFFFF) | r::SpiShaderPgmRsrc3Ps::kWaveLimit.place(0x3F) |
                                  r::SpiShaderPgmRsrc3Ps::kLdsGroupSize.place(1));
  out.add<r::SpiShaderReqCtrlPs>(r::SpiShaderReqCtrlPs::kSoftGroupingEn.place(1) | r::SpiShaderReqCtrlPs::kNumberOfRequestsPerCu.place(3));
  out.add<r::SpiShaderUserAccumPs0>(0);
  out.add<r::SpiShaderUserAccumPs1>(0);
  out.add<r::SpiShaderUserAccumPs2>(0);
  out.add<r::SpiShaderUserAccumPs3>(0);
  out.add<r::SpiShaderUserAccumEsgs0>(0);
  out.add<r::SpiShaderUserAccumEsgs1>(0);
  out.add<r::SpiShaderUserAccumEsgs2>(0);
  out.add<r::SpiShaderUserAccumEsgs3>(0);
  out.add<r::SpiShaderPgmHiEs>(r::SpiShaderPgmHiEs::kMemBase.place(pgm_hi));
  out.add<r::SpiShaderPgmRsrc3Hs>(r::SpiShaderPgmRsrc3Hs::kCuEn.place(0xFFFF) | r::SpiShaderPgmRsrc3Hs::kWaveLimit.place(0x3F));
  out.add<r::SpiShaderUserAccumLshs0>(0);
  out.add<r::SpiShaderUserAccumLshs1>(0);
  out.add<r::SpiShaderUserAccumLshs2>(0);
  out.add<r::SpiShaderUserAccumLshs3>(0);
  out.add<r::SpiShaderPgmHiLs>(r::SpiShaderPgmHiLs::kMemBase.place(pgm_hi));
  // Context registers.
  out.add<r::PaScScreenScissorTl>(0);
  out.add<r::PaScScreenScissorBr>(r::PaScScreenScissorBr::kBrX.place(16384) | r::PaScScreenScissorBr::kBrY.place(16384));
  out.add<r::PaScGenericScissorTl>(r::PaScGenericScissorTl::kWindowOffsetDisable.place(1));
  out.add<r::PaScGenericScissorBr>(r::PaScGenericScissorBr::kBrX.place(16384) | r::PaScGenericScissorBr::kBrY.place(16384));
  out.add<r::PaScTileSteeringOverride>(c.tile_steering_override);
  out.add<r::DbRmiL2CacheControl>(db_rmi_l2_cache_control(c.depth_cache_in_gl2));
  out.add<r::CbRmiGl2CacheControl>(cb_rmi_gl2_cache_control(c.color_cache_in_gl2, c.render_backends));
  out.add<r::TaBcBaseAddr>(static_cast<uint32_t>(c.border_color_address >> 8));
  out.add<r::TaBcBaseAddrHi>(r::TaBcBaseAddrHi::kAddress.place(static_cast<uint32_t>(c.border_color_address >> 40)));
  out.add<r::SxPsDownconvertControl>(0xFF);
  out.add<r::PaSuSmallPrimFilterCntl>(r::PaSuSmallPrimFilterCntl::kSmallPrimFilterEnable.place(1));
  out.add<r::VgtHosMaxTessLevel>(kFloat64);
  out.add<r::VgtHosMinTessLevel>(0);
  out.add<r::VgtEsgsRingItemsize>(r::VgtEsgsRingItemsize::kItemsize.place(1));
  out.add<r::VgtTessDistribution>(r::VgtTessDistribution::kAccumIsoline.place(128) | r::VgtTessDistribution::kAccumTri.place(128) |
                                  r::VgtTessDistribution::kAccumQuad.place(128) | r::VgtTessDistribution::kDonutSplit.place(24) |
                                  r::VgtTessDistribution::kTrapSplit.place(6));
  out.add<r::PaScBinnerCntl1>(r::PaScBinnerCntl1::kMaxAllocCount.place(c.pbb_max_alloc_count) |
                              r::PaScBinnerCntl1::kMaxPrimPerBatch.place(1023));
  // Ping-pong bin order off: the field exists only in the GFX11.5 layout, and 0 is the GFX11 value too.
  out.add<r::PaScBinnerCntl2>(chip.level == Level::kGfx11 ? 0 : r::PaScBinnerCntl2::Gfx115::kEnablePingPongBinOrder.place(0));
  out.add<r::PaScNggModeCntl>(r::PaScNggModeCntl::kMaxDeallocsInWave.place(16));
  // User-config registers.
  out.add<r::GeMinVtxIndx>(0);
  out.add<r::GeIndxOffset>(0);
  out.add<r::GeMultiPrimIbResetEn>(r::GeMultiPrimIbResetEn::kDisableForAutoIndex.place(1));
  out.add<r::GeMaxVtxIndx>(0xFFFFFFFFu);
  out.add<r::VgtInstanceBaseId>(0);
  out.add<r::GeStereoCntl>(0);
  out.add<r::GeUserVgprEn>(0);
  out.add<r::PaSuLineStippleValue>(0);
  out.add<r::PaScLineStippleState>(0);
  return out.ok();
}

// --- 16.3 ----------------------------------------------------------------------------------------------------------------------

uint32_t apply_export_conflict_rule(const ChipInfo& chip, uint32_t value, uint32_t coverage_samples, bool blend_on_written_target,
                                    bool pops_override) {
  if (chip.level != Level::kGfx11 || pops_override) return value;
  const uint32_t mask = r::DbShaderControl::kOverrideIntrinsicRateEnable.mask() | r::DbShaderControl::kOverrideIntrinsicRate.mask();
  const bool apply = coverage_samples == 1 && blend_on_written_target;
  const uint32_t set = r::DbShaderControl::kOverrideIntrinsicRateEnable.place(1) | r::DbShaderControl::kOverrideIntrinsicRate.place(2);
  return (value & ~mask) | (apply ? set : 0);
}

bool emit_draw_opaque_workaround(const ChipInfo& chip, amd_core::AmdCorePm4Writer& writer) {
  if (chip.level != Level::kGfx11_5) return writer.ok();
  for (int i = 0; i < 3; ++i) {
    if (!emit_event(chip, writer, ev::kSqNonEvent)) [[unlikely]] return false;
  }
  return writer.ok();
}

}  // namespace hardware::amd_navi3x::state
