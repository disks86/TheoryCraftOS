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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCeMethods.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
namespace m = mthd::a0b5;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint8_t kMaxBlockLog2 = 5;

// Bytes one line of `copy` covers on a side with `components` components per pixel.
uint64_t side_bytes(const NvKeplerCeCopy& c, uint8_t components) {
  return c.remap.enable ? uint64_t{c.line_bytes} * c.remap.component_bytes * components : c.line_bytes;
}

bool range_ok(uint64_t address, uint64_t bytes) { return address < k40Bits && bytes <= k40Bits - address; }

// The launch-error conditions of one side (13.1): the rectangle inside a block-linear surface, the line inside the pitch.
bool side_ok(const NvKeplerCeSurface& s, uint64_t line, uint32_t lines) {
  if (s.physical && s.aperture == mf::NvMemFifoAperture::Peer) [[unlikely]] return false;
  if (s.layout == NvKeplerCeLayout::Pitch) {
    if (lines > 1 && s.pitch < line) [[unlikely]] return false;   // SRC/DST_LINE_EXCEEDS_PITCH
    return range_ok(s.address, uint64_t{s.pitch} * (lines - 1) + line);
  }
  if (s.block_height_log2 > kMaxBlockLog2 || s.block_depth_log2 > kMaxBlockLog2) [[unlikely]] return false;
  if (s.width == 0 || s.height == 0 || s.depth == 0 || s.layer >= s.depth) [[unlikely]] return false;   // 2D_LAYER_EXCEEDS_DEPTH
  if (uint64_t{s.origin_x} + line > s.width || uint64_t{s.origin_y} + lines > s.height) [[unlikely]] return false;   // RECT_OUT_OF_BOUNDS
  return s.address < k40Bits;
}

uint32_t phys_target(mf::NvMemFifoAperture a) {
  switch (a) {
    case mf::NvMemFifoAperture::SystemCoherent: return m::kSetSrcPhysMode_Target_CoherentSysmem;
    case mf::NvMemFifoAperture::SystemNonCoherent: return m::kSetSrcPhysMode_Target_NoncoherentSysmem;
    default: return m::kSetSrcPhysMode_Target_LocalFb;
  }
}

uint32_t block_size(const NvKeplerCeSurface& s) {
  return m::kSetDstBlockSize_Width.place(s.quarter_gob_width ? m::kSetDstBlockSize_Width_QuarterGob : m::kSetDstBlockSize_Width_OneGob) |
         m::kSetDstBlockSize_Height.place(s.block_height_log2) | m::kSetDstBlockSize_Depth.place(s.block_depth_log2) |
         m::kSetDstBlockSize_GobHeight.place(s.fermi_gob ? m::kSetDstBlockSize_GobHeight_GobHeightFermi8
                                                         : m::kSetDstBlockSize_GobHeight_GobHeightTesla4);
}

bool reduction_op_ok(uint32_t op) { return op <= m::kLaunchDma_SemaphoreReduction_Dec || (op >= m::kLaunchDma_SemaphoreReduction_Fadd && op <= m::kLaunchDma_SemaphoreReduction_Imul); }

}  // namespace

NvKeplerStatus nvk_ce_launch_value(const NvKeplerCeCopy& c, uint32_t* out) {
  if (out == nullptr || c.line_bytes == 0 || c.lines == 0) [[unlikely]] return S::BadArgument;
  const NvKeplerCeRemap& r = c.remap;
  if (r.enable) {
    if (r.component_bytes < 1 || r.component_bytes > 4 || r.src_components < 1 || r.src_components > 4 || r.dst_components < 1 ||
        r.dst_components > 4) [[unlikely]] {
      return S::BadArgument;
    }
    for (uint32_t i = 0; i < r.dst_components; ++i) {
      const uint8_t sel = r.dst[i];
      // INVALID_VALUE: a selector past NO_WRITE, or a source component the source pixel does not have.
      if (sel > 6 || (sel < 4 && sel >= r.src_components)) [[unlikely]] return S::BadArgument;
    }
  }
  if (!side_ok(c.src, side_bytes(c, r.src_components), c.lines) || !side_ok(c.dst, side_bytes(c, r.dst_components), c.lines)) [[unlikely]] {
    return S::BadArgument;
  }
  const NvKeplerCeSemaphore& sem = c.semaphore;
  uint32_t sem_type = m::kLaunchDma_SemaphoreType_None;
  if (sem.kind != NvKeplerCeSemaphoreKind::None) {
    const bool four = sem.kind == NvKeplerCeSemaphoreKind::FourWord;
    if ((sem.address & (four ? 15 : 3)) != 0 || !range_ok(sem.address, four ? 16 : 4)) [[unlikely]] return S::BadArgument;
    if (sem.reduction && (four || !reduction_op_ok(sem.reduction_op))) [[unlikely]] return S::BadArgument;
    sem_type = four ? m::kLaunchDma_SemaphoreType_ReleaseFourWordSemaphore : m::kLaunchDma_SemaphoreType_ReleaseOneWordSemaphore;
  } else if (sem.reduction) [[unlikely]] {
    return S::BadArgument;
  }
  if (static_cast<uint8_t>(c.interrupt) > 2) [[unlikely]] return S::BadArgument;

  uint32_t v = m::kLaunchDma_DataTransferType.place(c.pipelined ? m::kLaunchDma_DataTransferType_Pipelined : m::kLaunchDma_DataTransferType_NonPipelined);
  v |= m::kLaunchDma_FlushEnable.place(c.flush ? 1 : 0);
  v |= m::kLaunchDma_SemaphoreType.place(sem_type);
  v |= m::kLaunchDma_InterruptType.place(static_cast<uint32_t>(c.interrupt));
  v |= m::kLaunchDma_SrcMemoryLayout.place(c.src.layout == NvKeplerCeLayout::Pitch ? m::kLaunchDma_SrcMemoryLayout_Pitch : m::kLaunchDma_SrcMemoryLayout_Blocklinear);
  v |= m::kLaunchDma_DstMemoryLayout.place(c.dst.layout == NvKeplerCeLayout::Pitch ? m::kLaunchDma_DstMemoryLayout_Pitch : m::kLaunchDma_DstMemoryLayout_Blocklinear);
  v |= m::kLaunchDma_MultiLineEnable.place(c.lines > 1 ? 1 : 0);
  v |= m::kLaunchDma_RemapEnable.place(r.enable ? 1 : 0);
  v |= m::kLaunchDma_BypassL2.place(c.bypass_l2 ? 1 : 0);
  v |= m::kLaunchDma_SrcType.place(c.src.physical ? 1 : 0);
  v |= m::kLaunchDma_DstType.place(c.dst.physical ? 1 : 0);
  if (sem.reduction) {
    v |= m::kLaunchDma_SemaphoreReduction.place(sem.reduction_op) | m::kLaunchDma_SemaphoreReductionSign.place(sem.reduction_unsigned ? 1 : 0) |
         m::kLaunchDma_SemaphoreReductionEnable.place(1);
  }
  *out = v;
  return S::Ok;
}

NvKeplerStatus nvk_ce_bind(mf::NvMemFifoPushWriter& push, uint32_t subchannel) {
  if (subchannel < 4 || subchannel > 7) [[unlikely]] return S::BadArgument;
  return push.set_object(subchannel, m::kClass) ? S::Ok : S::OutOfMemory;
}

NvKeplerStatus nvk_ce_copy(mf::NvMemFifoPushWriter& push, uint32_t subchannel, const NvKeplerCeCopy& c) {
  if (subchannel < 4 || subchannel > 7) [[unlikely]] return S::BadArgument;
  uint32_t launch = 0;
  const S checked = nvk_ce_launch_value(c, &launch);
  if (checked != S::Ok) [[unlikely]] return checked;
  const uint64_t start = push.size();
  bool ok = true;
  if (c.src.physical) ok = ok && push.method(subchannel, m::kSetSrcPhysMode, phys_target(c.src.aperture));
  if (c.dst.physical) ok = ok && push.method(subchannel, m::kSetDstPhysMode, phys_target(c.dst.aperture));
  const uint32_t offsets[8] = {static_cast<uint32_t>(c.src.address >> 32) & 0xff, static_cast<uint32_t>(c.src.address),
                               static_cast<uint32_t>(c.dst.address >> 32) & 0xff, static_cast<uint32_t>(c.dst.address),
                               c.src.layout == NvKeplerCeLayout::Pitch ? c.src.pitch : 0u,
                               c.dst.layout == NvKeplerCeLayout::Pitch ? c.dst.pitch : 0u,
                               c.line_bytes, c.lines};
  ok = ok && push.increasing(subchannel, m::kOffsetInUpper, ArrayView<const uint32_t>(offsets));
  if (c.remap.enable) {
    const NvKeplerCeRemap& r = c.remap;
    uint32_t components = m::kSetRemapComponents_ComponentSize.place(r.component_bytes - 1u) |
                          m::kSetRemapComponents_NumSrcComponents.place(r.src_components - 1u) |
                          m::kSetRemapComponents_NumDstComponents.place(r.dst_components - 1u);
    const NvKeplerField fields[4] = {m::kSetRemapComponents_DstX, m::kSetRemapComponents_DstY, m::kSetRemapComponents_DstZ,
                                     m::kSetRemapComponents_DstW};
    for (uint32_t i = 0; i < 4; ++i) components |= fields[i].place(i < r.dst_components ? r.dst[i] : m::kSetRemapComponents_DstX_NoWrite);
    const uint32_t remap[3] = {r.const_a, r.const_b, components};
    ok = ok && push.increasing(subchannel, m::kSetRemapConstA, ArrayView<const uint32_t>(remap));
  }
  if (c.dst.layout == NvKeplerCeLayout::BlockLinear) {
    const NvKeplerCeSurface& s = c.dst;
    const uint32_t words[6] = {block_size(s), s.width, s.height, s.depth, s.layer,
                               m::kSetDstOrigin_X.place(s.origin_x) | m::kSetDstOrigin_Y.place(s.origin_y)};
    ok = ok && push.increasing(subchannel, m::kSetDstBlockSize, ArrayView<const uint32_t>(words));
  }
  if (c.src.layout == NvKeplerCeLayout::BlockLinear) {
    const NvKeplerCeSurface& s = c.src;
    const uint32_t words[6] = {block_size(s), s.width, s.height, s.depth, s.layer,
                               m::kSetSrcOrigin_X.place(s.origin_x) | m::kSetSrcOrigin_Y.place(s.origin_y)};
    ok = ok && push.increasing(subchannel, m::kSetSrcBlockSize, ArrayView<const uint32_t>(words));
  }
  if (c.semaphore.kind != NvKeplerCeSemaphoreKind::None) {
    const uint32_t sem[3] = {static_cast<uint32_t>(c.semaphore.address >> 32) & 0xff, static_cast<uint32_t>(c.semaphore.address),
                             c.semaphore.payload};
    ok = ok && push.increasing(subchannel, m::kSetSemaphoreA, ArrayView<const uint32_t>(sem));
  }
  ok = ok && push.method(subchannel, m::kLaunchDma, launch);
  if (!ok) [[unlikely]] {
    (void)push.rewind(start);
    return S::OutOfMemory;
  }
  return S::Ok;
}

}  // namespace hardware::nv_kepler
