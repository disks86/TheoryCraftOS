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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurfaceState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;
namespace rss = pkt::render_surface_state;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kYTileBytes = 128, kMaxAuxPitchTiles = 512, kQPitchUnit = 4;

bool is_mcs(XeLpAuxUsage usage) { return usage == XeLpAuxUsage::Mcs || usage == XeLpAuxUsage::McsCcs; }
bool has_clear_colour(XeLpAuxUsage usage) { return usage != XeLpAuxUsage::None && usage != XeLpAuxUsage::Media; }
bool compressed(XeLpAuxUsage usage) { return usage != XeLpAuxUsage::None; }

}  // namespace

uint32_t aux_surface_mode(XeLpAuxUsage usage) {
  switch (usage) {
    case XeLpAuxUsage::McsCcs: return kAuxModeMcsLce;
    case XeLpAuxUsage::CcsE:
    case XeLpAuxUsage::FcvCcsE:
    case XeLpAuxUsage::Mcs:
    case XeLpAuxUsage::HizCcs:
    case XeLpAuxUsage::StencilCcs: return kAuxModeCcsE;
    case XeLpAuxUsage::None:
    case XeLpAuxUsage::Media: return kAuxModeNone;
  }
  return kAuxModeNone;
}

MemStatus apply_surface_aux(ArrayView<uint32_t> state, const XeLpSurfaceAux& aux) {
  if (state.size() < rss::kDwords) [[unlikely]] return MemStatus::BadArgument;
  if (aux.usage > XeLpAuxUsage::Media) [[unlikely]] return MemStatus::BadArgument;
  const bool multisampled = get_field(state, rss::kNumberOfMultisamples) != 0;
  const bool mcs = is_mcs(aux.usage);
  if (mcs != multisampled && (mcs || aux.usage == XeLpAuxUsage::CcsE || aux.usage == XeLpAuxUsage::FcvCcsE)) [[unlikely]]
    return MemStatus::BadArgument;   // MCS needs samples; a multisampled colour surface is compressed through its MCS
  if (aux.fast_clearable) {
    if (!has_clear_colour(aux.usage)) [[unlikely]] return MemStatus::BadArgument;
    if (aux.clear_address == 0 || (aux.clear_address & 63) != 0 || aux.clear_address >= kAddressLimit) [[unlikely]]
      return MemStatus::BadArgument;
  }
  uint32_t pitch_field = 0, qpitch_field = 0;
  if (mcs) {
    if (aux.mcs_address == 0 || (aux.mcs_address & 4095) != 0 || aux.mcs_address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
    if (aux.mcs_pitch == 0 || aux.mcs_pitch % kYTileBytes != 0 || aux.mcs_pitch / kYTileBytes > kMaxAuxPitchTiles) [[unlikely]]
      return MemStatus::BadArgument;
    if (aux.mcs_qpitch % kQPitchUnit != 0) [[unlikely]] return MemStatus::BadArgument;
    pitch_field = aux.mcs_pitch / kYTileBytes - 1;
    qpitch_field = aux.mcs_qpitch / kQPitchUnit;
    if (qpitch_field >= (1u << rss::kAuxiliarySurfaceQPitch.width)) [[unlikely]] return MemStatus::BadArgument;
  }
  // Everything is checked: write on a copy, then commit (no field can fail past this point, but keep the all-or-nothing shape).
  uint32_t copy[rss::kDwords] = {};
  for (uint32_t i = 0; i < rss::kDwords; ++i) copy[i] = state[i];
  ArrayView<uint32_t> s(copy);
  const bool sampled_ds = aux.usage == XeLpAuxUsage::HizCcs || aux.usage == XeLpAuxUsage::StencilCcs;
  bool ok = put_field(s, rss::kAuxiliarySurfaceMode, aux_surface_mode(aux.usage)) &&
            put_field(s, rss::kMemoryCompressionEnable, aux.usage == XeLpAuxUsage::Media) &&
            put_field(s, rss::kMemoryCompressionMode, 0) && put_field(s, rss::kDepthStencilResource, sampled_ds) &&
            put_field(s, rss::kDecompressInL3, compressed(aux.usage) && aux.view_format_differs) &&
            put_field(s, rss::kClearValueAddressEnable, aux.fast_clearable) &&
            put_field(s, rss::kClearValueAddress, aux.fast_clearable ? aux.clear_address : 0) &&
            put_field(s, rss::kAuxiliarySurfaceBaseAddress, mcs ? aux.mcs_address : 0);
  if (mcs) ok = ok && put_field(s, rss::kAuxiliarySurfacePitch, pitch_field) && put_field(s, rss::kAuxiliarySurfaceQPitch, qpitch_field);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < rss::kDwords; ++i) state[i] = copy[i];
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- depth and stencil

MemStatus apply_depth_compression(ArrayView<uint32_t> depth, ArrayView<uint32_t> hier, const XeLpDepthCompression& c) {
  namespace db = pkt::state3d_depth_buffer;
  namespace hz = pkt::state3d_hier_depth_buffer;
  if (depth.size() < db::kDwords || (c.hiz && hier.size() < hz::kDwords)) [[unlikely]] return MemStatus::BadArgument;
  if ((c.ccs || c.write_through) && !c.hiz) [[unlikely]] return MemStatus::BadArgument;
  if (c.write_through && c.samples != 1) [[unlikely]] return MemStatus::BadArgument;
  if (c.samples == 0 || c.samples > 16 || (c.samples & (c.samples - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!put_field(depth, db::kHierarchicalDepthBufferEnable, c.hiz) || !put_field(depth, db::kControlSurfaceEnable, c.ccs) ||
      !put_field(depth, db::kDepthBufferCompressionEnable, c.ccs)) [[unlikely]]
    return MemStatus::BadArgument;
  if (c.hiz && !put_field(hier, hz::kHierarchicalDepthBufferWriteThruEnable, c.write_through)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus apply_stencil_compression(ArrayView<uint32_t> stencil, bool ccs) {
  namespace sb = pkt::state3d_stencil_buffer;
  if (stencil.size() < sb::kDwords) [[unlikely]] return MemStatus::BadArgument;
  if (!put_field(stencil, sb::kControlSurfaceEnable, ccs) || !put_field(stencil, sb::kStencilCompressionEnable, ccs)) [[unlikely]]
    return MemStatus::BadArgument;
  return MemStatus::Ok;
}

bool null_stencil_for_depth(ArrayView<const uint32_t> depth, ArrayView<uint32_t> stencil) {
  namespace db = pkt::state3d_depth_buffer;
  namespace sb = pkt::state3d_stencil_buffer;
  if (depth.size() < db::kDwords || stencil.size() < sb::kDwords) [[unlikely]] return false;
  constexpr uint32_t kSurftypeNull = 7;
  ArrayView<uint32_t> s = stencil.first(sb::kDwords);
  for (uint32_t& d : s) d = 0;
  s[0] = sb::kHeader;
  struct Pair {
    Field from, to;
  };
  const Pair copies[] = {{db::kWidth, sb::kWidth},
                         {db::kHeight, sb::kHeight},
                         {db::kDepth, sb::kDepth},
                         {db::kLOD, sb::kSurfLOD},
                         {db::kMinimumArrayElement, sb::kMinimumArrayElement},
                         {db::kRenderTargetViewExtent, sb::kRenderTargetViewExtent},
                         {db::kMipTailStartLOD, sb::kMipTailStartLOD}};
  for (const Pair& p : copies)
    if (!put_field(s, p.to, get_field(depth, p.from))) [[unlikely]] return false;
  return put_field(s, sb::kSurfaceType, kSurftypeNull);
}

MemStatus emit_after_depth_stencil(IntelMemCommandWriter& w, bool d16_single_sampled, uint64_t scratch_address) {
  if (scratch_address == 0 || (scratch_address & 7) != 0 || scratch_address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(3 + 6)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t chicken = masked_field(pkt::common_slice_chicken1::kHIZPlaneOptimizationDisableBit,
                                        pkt::common_slice_chicken1::kHIZPlaneOptimizationDisableBitMask, d16_single_sampled ? 1u : 0u);
  MemStatus st = emit_lri(w, pkt::common_slice_chicken1::kOffset, chicken);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return emit_pipe_control(w, 0, xcmd::kPcQwordWrite, scratch_address, 0);
}

}  // namespace hardware::intel_xelp
