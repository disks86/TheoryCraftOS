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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"

namespace hardware::nv_turing {

using nv_memfifo::NvMemFifoPushWriter;

namespace {

namespace t = mthd::threed;
namespace c = mthd::compute;
namespace h = mthd::host;
namespace i2m = mthd::i2m;
namespace ce = mthd::copy;

template <uint64_t N>
bool listed(const uint16_t (&classes)[N], uint16_t cls) {
  for (const uint16_t known : classes) {
    if (known == cls) return true;
  }
  return false;
}

constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }

// The engine class an engine-side builder writes for: 3D on subchannel 0 or compute on subchannel 1.
struct Engine {
  bool threed;
  uint32_t subc;
};
bool engine_of(uint16_t cls, Engine* out) {
  if (listed(t::kClasses, cls)) {
    *out = {true, kNvTuring3dSubchannel};
    return true;
  }
  if (listed(c::kClasses, cls)) {
    *out = {false, kNvTuringComputeSubchannel};
    return true;
  }
  return false;
}

// Every 3D, compute, inline-to-memory and copy method used below is "all" in the Commands companion; the host methods differ per
// class, so they are checked with their masks.
bool in_host(uint32_t mask, uint16_t cls) { return mthd::defined_in(h::kClasses, mask, cls); }

// The block-size word of the copy class: WIDTH ONE_GOB, HEIGHT, DEPTH, GOB_HEIGHT FERMI_8 and, on BLACKWELL_DMA_COPY_B, KIND_BPP.
bool copy_block_size(uint16_t copy_class, const NvTuringCopySurface& s, uint32_t* out) {
  namespace b = ce::set_dst_block_size;
  if (s.tiling.x_log2 != 0 || s.tiling.y_log2 > 5 || s.tiling.z_log2 > 5) [[unlikely]] return false;   // ONE_GOB wide, <= 32 GOBs
  uint32_t kind_bpp = b::kind_bpp::kBl32;
  switch (s.gob) {
    case NvTuringGobType::TuringColor2D: kind_bpp = b::kind_bpp::kBl32; break;
    case NvTuringGobType::Blackwell8Bit: kind_bpp = b::kind_bpp::kBl8; break;
    case NvTuringGobType::Blackwell16Bit: kind_bpp = b::kind_bpp::kBl16; break;
    case NvTuringGobType::BlackwellZ24: kind_bpp = b::kind_bpp::kBl24; break;
    case NvTuringGobType::FermiZS: return false;   // 11.8 names no copy-engine setting for it
  }
  // 11.8: "On BLACKWELL_DMA_COPY_B the block size also takes KIND_BPP"; the other classes copy TuringColor2D GOBs only.
  if (copy_class != 0xcab5 && s.gob != NvTuringGobType::TuringColor2D) [[unlikely]] return false;
  uint32_t word = b::kWidth.place(b::width::kOneGob) | b::kHeight.place(s.tiling.y_log2) | b::kDepth.place(s.tiling.z_log2) |
                  b::kGobHeight.place(b::gob_height::kGobHeightFermi8);
  if (copy_class == 0xcab5) word |= b::kKindBpp.place(kind_bpp);
  *out = word;
  return true;
}

bool surface_ok(const NvTuringCopySurface& s) {
  if (!fits(s.address, 49)) [[unlikely]] return false;    // OFFSET_IN_UPPER / OFFSET_OUT_UPPER are 17 bits
  if (s.block_linear) {
    if (!s.tiling.block_linear) [[unlikely]] return false;
    if (s.width_bytes == 0 || s.height == 0 || s.depth == 0) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

bool nv_turing_is_3d_class(uint16_t cls) { return listed(t::kClasses, cls); }
bool nv_turing_is_compute_class(uint16_t cls) { return listed(c::kClasses, cls); }
bool nv_turing_is_copy_class(uint16_t cls) { return listed(ce::kClasses, cls); }
bool nv_turing_is_host_class(uint16_t cls) { return listed(h::kClasses, cls); }

// ---- Draws ----

bool nv_turing_bind_index_buffer(NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address, uint64_t bytes,
                                 NvTuringIndexSize size) {
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  if (!fits(address, 40) || !fits(bytes, 40)) [[unlikely]] return false;   // ADDRESS_UPPER and SIZE UPPER are 8 bits
  const uint32_t index_bytes = 1u << static_cast<uint32_t>(size);
  if (static_cast<uint32_t>(size) > 2 || (address & (index_bytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, t::kSetIndexBufferA, {hi32(address), lo32(address)});
  ok = ok && nv_turing_push_run(push, s, t::kSetIndexBufferSizeA, {hi32(bytes), lo32(bytes)});
  ok = ok && push.method(s, t::kSetIndexBufferE, t::set_index_buffer_e::kIndexSize.place(static_cast<uint32_t>(size)));
  return group.finish(ok);
}

bool nv_turing_bind_vertex_stream(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringVertexStream& stream) {
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  if (stream.index >= kNvTuringVertexStreams) [[unlikely]] return false;
  if (!fits(stream.address, 40) || !fits(stream.bytes, 40) || !fits(stream.stride, 12)) [[unlikely]] return false;
  namespace f = t::set_vertex_stream_a_format;
  const uint32_t s = kNvTuring3dSubchannel;
  const uint32_t format = f::kStride.place(stream.stride) | f::kEnable.place(stream.enable ? f::enable::kTrue : f::enable::kFalse);
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, mthd::at(t::kSetVertexStreamAFormat, t::kSetVertexStreamAFormatStride, stream.index),
                               {format, hi32(stream.address), lo32(stream.address), stream.frequency});
  ok = ok && nv_turing_push_run(push, s, mthd::at(t::kSetVertexStreamSizeA, t::kSetVertexStreamSizeAStride, stream.index),
                                {hi32(stream.bytes), lo32(stream.bytes)});
  ok = ok && push.method(s, mthd::at(t::kSetVertexStreamInstanceA, t::kSetVertexStreamInstanceAStride, stream.index),
                         t::set_vertex_stream_instance_a::kIsInstanced.place(stream.instanced ? 1u : 0u));
  return group.finish(ok);
}

bool nv_turing_draw(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringDraw& draw) {
  namespace a = t::set_draw_control_a;
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  if (draw.topology > a::topology::kPatch) [[unlikely]] return false;
  if (!draw.indexed && draw.vertex_offset != 0) [[unlikely]] return false;
  if (draw.count == 0 || draw.instance_count == 0) return true;   // nothing to draw: the GPU would draw nothing either
  const uint32_t control = a::kTopology.place(draw.topology) | a::kPrimitiveId.place(a::primitive_id::kFirst) |
                           a::kInstanceId.place(a::instance_id::kFirst) |
                           a::kSplitMode.place(a::split_mode::kNormalBeginNormalEnd) |
                           a::kInstanceIterateEnable.place(a::instance_iterate_enable::kTrue);
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, t::kSetGlobalBaseVertexIndex,
                               {static_cast<uint32_t>(draw.vertex_offset), draw.first_instance});
  if (draw.indexed) {
    ok = ok && nv_turing_push_run(push, s, t::kSetDrawControlA, {control, draw.instance_count, draw.first, draw.count});
  } else {
    ok = ok && nv_turing_push_run(push, s, t::kSetDrawControlA, {control, draw.instance_count});
    ok = ok && nv_turing_push_run(push, s, t::kDrawVertexArrayBeginEndA, {draw.first, draw.count});
  }
  return group.finish(ok);
}

bool nv_turing_bind_color_target(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringColorTarget& target) {
  namespace m = t::set_color_target_memory;
  if (!listed(t::kClasses, threed_class) || target.index >= 8) [[unlikely]] return false;
  const uint32_t method = mthd::at(t::kSetColorTargetA, t::kSetColorTargetAStride, target.index);
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  if (target.disabled) {
    const bool ok = nv_turing_push_run(push, s, method,
                                       {0u, 0u, 64u, 0u, t::set_color_target_format::v::kDisabled,
                                        m::kLayout.place(m::layout::kBlocklinear), target.third_dimension, 0u, 0u});
    return group.finish(ok);
  }
  if (!fits(target.address, 40) || !fits(target.width, 28) || !fits(target.height, 17) || !fits(target.format, 8) ||
      !fits(target.third_dimension, 28) || !fits(target.layer, 16)) [[unlikely]] {
    return false;
  }
  if ((target.array_pitch_bytes & 3) != 0 || !fits(target.array_pitch_bytes, 34)) [[unlikely]] return false;
  if (target.format == t::set_color_target_format::v::kDisabled || target.third_dimension == 0) [[unlikely]] return false;
  uint32_t memory = 0;
  if (target.block_linear) {
    const NvTuringTiling& tl = target.tiling;
    if (!tl.block_linear || tl.x_log2 != 0 || tl.y_log2 > 5 || tl.z_log2 > 5) [[unlikely]] return false;
    memory = m::kBlockWidth.place(m::block_width::kOneGob) | m::kBlockHeight.place(tl.y_log2) | m::kBlockDepth.place(tl.z_log2) |
             m::kLayout.place(m::layout::kBlocklinear) |
             m::kThirdDimensionControl.place(target.third_dimension_is_depth ? m::third_dimension_control::kThirdDimensionDefinesDepthSize
                                                                             : m::third_dimension_control::kThirdDimensionDefinesArraySize);
  } else {
    // NVK: only 2D single-layer pitch targets, address and pitch 128-byte aligned.
    if (target.third_dimension_is_depth || target.third_dimension != 1 || target.layer != 0 || target.array_pitch_bytes != 0 ||
        (target.address & 127) != 0 || (target.width & 127) != 0) [[unlikely]] {
      return false;
    }
    memory = m::kLayout.place(m::layout::kPitch) |
             m::kThirdDimensionControl.place(m::third_dimension_control::kThirdDimensionDefinesArraySize);
  }
  const bool ok = nv_turing_push_run(push, s, method,
                                     {hi32(target.address), lo32(target.address), target.width, target.height, target.format, memory,
                                      target.third_dimension, static_cast<uint32_t>(target.array_pitch_bytes >> 2), target.layer});
  return group.finish(ok);
}

bool nv_turing_select_color_targets(NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t count, const uint8_t (&slots)[8]) {
  if (!listed(t::kClasses, threed_class) || count > 8) [[unlikely]] return false;
  uint32_t value = t::set_ct_select::kTargetCount.place(count);
  for (uint32_t i = 0; i < 8; ++i) {
    if (slots[i] >= 8) [[unlikely]] return false;
    value |= static_cast<uint32_t>(slots[i]) << (4 + 3 * i);   // TARGET0 6:4 .. TARGET7 27:25
  }
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuring3dSubchannel, t::kSetCtSelect, value));
}

bool nv_turing_bind_depth_target(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringDepthTarget& target) {
  namespace b = t::set_zt_block_size;
  namespace c3 = t::set_zt_size_c;
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  if (!target.enable) return group.finish(push.method(s, t::kSetZtSelect, 0));
  const NvTuringTiling& tl = target.tiling;
  if (!fits(target.address, 40) || !fits(target.format, 5) || !fits(target.width, 28) || !fits(target.height, 18) ||
      !fits(target.layers, 16) || !fits(target.first_layer, 16)) [[unlikely]] {
    return false;
  }
  if ((target.array_pitch_bytes & 3) != 0 || !fits(target.array_pitch_bytes, 34)) [[unlikely]] return false;
  if (!tl.block_linear || tl.x_log2 != 0 || tl.y_log2 > 5 || tl.z_log2 != 0) [[unlikely]] return false;   // depth targets: block linear
  if (target.layers == 0 || target.first_layer >= target.layers) [[unlikely]] return false;
  const uint32_t block = b::kWidth.place(b::width::kOneGob) | b::kHeight.place(tl.y_log2) | b::kDepth.place(b::depth::kOneGob);
  bool ok = nv_turing_push_run(push, s, t::kSetZtA, {hi32(target.address), lo32(target.address), target.format, block,
                                                     static_cast<uint32_t>(target.array_pitch_bytes >> 2)});
  ok = ok && push.method(s, t::kSetZtSelect, 1);
  ok = ok && nv_turing_push_run(push, s, t::kSetZtSizeA,
                                {target.width, target.height,
                                 c3::kThirdDimension.place(target.layers) | c3::kControl.place(c3::control::kThirdDimensionDefinesArraySize)});
  ok = ok && push.method(s, t::kSetZtLayer, target.first_layer);
  return group.finish(ok);
}

// ---- Inline to memory ----

bool nv_turing_inline_to_memory(NvMemFifoPushWriter& push, uint16_t cls, uint64_t destination, ArrayView<const uint32_t> data) {
  namespace l = i2m::launch_dma;
  if (!listed(i2m::kClasses, cls)) [[unlikely]] return false;
  if (data.empty() || data.size() > 0x3fffffffu) [[unlikely]] return false;
  if ((destination & 3) != 0 || !fits(destination, 57)) [[unlikely]] return false;   // OFFSET_OUT_UPPER is 25 bits
  const uint32_t bytes = static_cast<uint32_t>(data.size() * 4);
  const uint32_t launch = l::kDstMemoryLayout.place(l::dst_memory_layout::kPitch) |
                          l::kCompletionType.place(l::completion_type::kFlushDisable) |
                          l::kSysmembarDisable.place(l::sysmembar_disable::kTrue);
  const uint32_t s = kNvTuringI2mSubchannel;
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, i2m::kLineLengthIn, {bytes, 1u, hi32(destination), lo32(destination), bytes});
  ok = ok && push.method(s, i2m::kLaunchDma, launch);
  ok = ok && push.non_increasing(s, i2m::kLoadInlineData, data);
  return group.finish(ok);
}

// ---- Copy engine ----

bool nv_turing_remap_components(const NvTuringRemap& remap, uint32_t* out) {
  namespace r = ce::set_remap_components;
  const uint32_t sizes[3] = {remap.component_bytes, remap.src_components, remap.dst_components};
  for (const uint32_t n : sizes) {
    if (n - 1u > 3u) [[unlikely]] return false;   // 1 to 4
  }
  for (const NvTuringRemapSource source : remap.dst) {
    if (static_cast<uint32_t>(source) > static_cast<uint32_t>(NvTuringRemapSource::NoWrite)) [[unlikely]] return false;
  }
  *out = r::kDstX.place(static_cast<uint32_t>(remap.dst[0])) | r::kDstY.place(static_cast<uint32_t>(remap.dst[1])) |
         r::kDstZ.place(static_cast<uint32_t>(remap.dst[2])) | r::kDstW.place(static_cast<uint32_t>(remap.dst[3])) |
         r::kComponentSize.place(remap.component_bytes - 1) | r::kNumSrcComponents.place(remap.src_components - 1) |
         r::kNumDstComponents.place(remap.dst_components - 1);
  return true;
}

uint32_t nv_turing_zs_aspect_copies(NvTuringZsClass zs, NvTuringAspect aspect) {
  if (zs == NvTuringZsClass::Z24S8) return 1;
  if (zs == NvTuringZsClass::ZF32X24S8) return aspect == NvTuringAspect::Depth ? 1 : 2;
  return 0;
}

bool nv_turing_zs_aspect_remap(NvTuringZsClass zs, NvTuringAspect aspect, bool buffer_to_image, uint32_t step, NvTuringRemap* out) {
  using S = NvTuringRemapSource;
  if (step >= nv_turing_zs_aspect_copies(zs, aspect)) [[unlikely]] return false;
  NvTuringRemap r;
  r.src_components = 4;
  r.dst_components = 4;
  r.dst[0] = r.dst[1] = r.dst[2] = r.dst[3] = S::NoWrite;
  if (zs == NvTuringZsClass::Z24S8) {
    r.component_bytes = 1;
    if (aspect == NvTuringAspect::Depth) {
      r.dst[0] = S::SrcX;
      r.dst[1] = S::SrcY;
      r.dst[2] = S::SrcZ;
    } else {
      r.dst[3] = S::SrcX;
    }
  } else if (aspect == NvTuringAspect::Depth) {   // ZF32X24S8 depth: the first 4-byte component
    r.component_bytes = 4;
    r.dst[0] = S::SrcX;
  } else {
    // ZF32X24S8 stencil through a buffer of 2-byte elements (11.8 step 3).
    const bool widen = buffer_to_image ? step == 0 : step == 1;   // the 1-byte copy between the buffer and the temporary
    if (widen) {
      r.component_bytes = 1;
      r.dst[0] = S::SrcX;
    } else {
      r.component_bytes = 2;
      if (buffer_to_image) {
        r.dst[2] = S::SrcX;   // into byte 4 of the 8-byte element (component Z of 2-byte components)
      } else {
        r.dst[0] = S::SrcZ;   // out of it
      }
    }
  }
  *out = r;
  return true;
}

bool nv_turing_copy(NvMemFifoPushWriter& push, uint16_t copy_class, const NvTuringCopy& copy) {
  namespace l = ce::launch_dma;
  if (!listed(ce::kClasses, copy_class)) [[unlikely]] return false;
  if (copy.line_length == 0 || copy.line_count == 0) [[unlikely]] return false;
  if (!surface_ok(copy.src) || !surface_ok(copy.dst)) [[unlikely]] return false;
  if (copy.semaphore && ((copy.semaphore_address & 15) != 0 || !fits(copy.semaphore_address, 49))) [[unlikely]] return false;
  uint32_t src_block = 0, dst_block = 0, remap = 0;
  if (copy.src.block_linear && !copy_block_size(copy_class, copy.src, &src_block)) [[unlikely]] return false;
  if (copy.dst.block_linear && !copy_block_size(copy_class, copy.dst, &dst_block)) [[unlikely]] return false;
  if (copy.remap_enable && !nv_turing_remap_components(copy.remap, &remap)) [[unlikely]] return false;

  uint32_t launch = l::kDataTransferType.place(copy.transfer == NvTuringCopyTransfer::Pipelined ? l::data_transfer_type::kPipelined
                                                                                              : l::data_transfer_type::kNonPipelined) |
                    l::kFlushEnable.place(copy.flush ? l::flush_enable::kTrue : l::flush_enable::kFalse) |
                    l::kSemaphoreType.place(copy.semaphore ? l::semaphore_type::kReleaseFourWordSemaphore : l::semaphore_type::kNone) |
                    l::kInterruptType.place(l::interrupt_type::kNone) |
                    l::kSrcMemoryLayout.place(copy.src.block_linear ? l::src_memory_layout::kBlocklinear : l::src_memory_layout::kPitch) |
                    l::kDstMemoryLayout.place(copy.dst.block_linear ? l::dst_memory_layout::kBlocklinear : l::dst_memory_layout::kPitch) |
                    l::kMultiLineEnable.place(copy.line_count > 1 ? l::multi_line_enable::kTrue : l::multi_line_enable::kFalse) |
                    l::kRemapEnable.place(copy.remap_enable ? l::remap_enable::kTrue : l::remap_enable::kFalse) |
                    l::kSrcType.place(l::src_type::kVirtual) | l::kDstType.place(l::dst_type::kVirtual);

  const uint32_t s = kNvTuringCopySubchannel;
  NvTuringPushGroup group(push);
  bool ok = true;
  if (copy.semaphore) {
    ok = nv_turing_push_run(push, s, ce::kSetSemaphoreA, {hi32(copy.semaphore_address), lo32(copy.semaphore_address),
                                                           copy.semaphore_payload});
  }
  ok = ok && nv_turing_push_run(push, s, ce::kOffsetInUpper,
                                {hi32(copy.src.address), lo32(copy.src.address), hi32(copy.dst.address), lo32(copy.dst.address),
                                 copy.src.block_linear ? 0u : copy.src.pitch, copy.dst.block_linear ? 0u : copy.dst.pitch,
                                 copy.line_length, copy.line_count});
  if (copy.remap_enable) {
    ok = ok && nv_turing_push_run(push, s, ce::kSetRemapConstA, {copy.remap.const_a, copy.remap.const_b, remap});
  }
  if (copy.dst.block_linear) {
    ok = ok && nv_turing_push_run(push, s, ce::kSetDstBlockSize,
                                  {dst_block, copy.dst.width_bytes, copy.dst.height, copy.dst.depth, copy.dst.layer});
  }
  if (copy.src.block_linear) {
    ok = ok && nv_turing_push_run(push, s, ce::kSetSrcBlockSize,
                                  {src_block, copy.src.width_bytes, copy.src.height, copy.src.depth, copy.src.layer});
  }
  if (copy.src.block_linear || copy.dst.block_linear) {
    ok = ok && nv_turing_push_run(push, s, ce::kSrcOriginX, {copy.src.origin_x, copy.src.origin_y, copy.dst.origin_x, copy.dst.origin_y});
  }
  ok = ok && push.method(s, ce::kLaunchDma, launch);
  return group.finish(ok);
}

bool nv_turing_copy_buffer(NvMemFifoPushWriter& push, uint16_t copy_class, uint64_t src, uint64_t dst, uint64_t bytes) {
  if (!listed(ce::kClasses, copy_class)) [[unlikely]] return false;
  if (bytes == 0) return true;   // nothing to copy
  if (!fits(src, 49) || !fits(dst, 49) || bytes > (uint64_t{1} << 49) - src || bytes > (uint64_t{1} << 49) - dst) [[unlikely]] {
    return false;
  }
  const uint64_t whole_lines = bytes / kNvTuringCopyMaxLine;
  const uint32_t rest = static_cast<uint32_t>(bytes % kNvTuringCopyMaxLine);
  if (whole_lines > 0xffffffffu) [[unlikely]] return false;   // LINE_COUNT is 32 bits
  NvTuringPushGroup group(push);
  bool ok = true;
  bool first = true;
  if (whole_lines != 0) {
    NvTuringCopy piece;
    piece.src.address = src;
    piece.dst.address = dst;
    piece.src.pitch = piece.dst.pitch = kNvTuringCopyMaxLine;
    piece.line_length = kNvTuringCopyMaxLine;
    piece.line_count = static_cast<uint32_t>(whole_lines);
    piece.transfer = NvTuringCopyTransfer::NonPipelined;
    piece.flush = rest == 0;
    ok = nv_turing_copy(push, copy_class, piece);
    first = false;
  }
  if (rest != 0) {
    const uint64_t done = whole_lines * kNvTuringCopyMaxLine;
    NvTuringCopy piece;
    piece.src.address = src + done;
    piece.dst.address = dst + done;
    piece.src.pitch = piece.dst.pitch = rest;
    piece.line_length = rest;
    piece.line_count = 1;
    piece.transfer = first ? NvTuringCopyTransfer::NonPipelined : NvTuringCopyTransfer::Pipelined;
    piece.flush = true;
    ok = ok && nv_turing_copy(push, copy_class, piece);
  }
  return group.finish(ok);
}

// ---- Barriers ----

bool nv_turing_barrier(NvMemFifoPushWriter& push, uint16_t cls, uint16_t host_class, uint32_t needs) {
  Engine e{};
  if (!engine_of(cls, &e)) [[unlikely]] return false;
  if (needs == 0 || (needs & ~kNvTuringBarrierAll) != 0) [[unlikely]] return false;
  // Needs an engine does not have.
  if (!e.threed && (needs & (kNvTuringBarrierRenderTargetAsTexture | kNvTuringBarrierMacroReadsMemory)) != 0) [[unlikely]] return false;
  if (e.threed && (needs & kNvTuringBarrierQmdRewritten) != 0) [[unlikely]] return false;
  if ((needs & kNvTuringBarrierMacroReadsMemory) != 0 && !in_host(h::kSetReferenceClasses, host_class)) [[unlikely]] return false;
  const uint32_t s = e.subc;
  NvTuringPushGroup group(push);
  bool ok = true;
  if (needs & kNvTuringBarrierWaitForIdle) ok = push.method(s, e.threed ? t::kWaitForIdle : c::kWaitForIdle, 0);
  if (needs & kNvTuringBarrierShaderWrites) {
    const uint32_t v = e.threed ? (t::invalidate_shader_caches::kData.place(1) | t::invalidate_shader_caches::kFlushData.place(1))
                                : (c::invalidate_shader_caches::kData.place(1) | c::invalidate_shader_caches::kFlushData.place(1));
    ok = ok && push.method(s, e.threed ? t::kInvalidateShaderCaches : c::kInvalidateShaderCaches, v);
  }
  if (needs & kNvTuringBarrierTextureData) {
    ok = ok && push.method(s, e.threed ? t::kInvalidateTextureDataCacheNoWfi : c::kInvalidateTextureDataCacheNoWfi,
                           t::invalidate_texture_data_cache_no_wfi::kLines.place(t::invalidate_texture_data_cache_no_wfi::lines::kAll));
  }
  if (needs & kNvTuringBarrierRenderTargetAsTexture) ok = ok && push.method(s, t::kInvalidateRasterCacheNoWfi, 0);
  if (needs & kNvTuringBarrierShaderGlobalAndConstants) {
    const uint32_t v = e.threed
                           ? (t::invalidate_shader_caches_no_wfi::kGlobalData.place(1) | t::invalidate_shader_caches_no_wfi::kConstant.place(1))
                           : (c::invalidate_shader_caches_no_wfi::kGlobalData.place(1) | c::invalidate_shader_caches_no_wfi::kConstant.place(1));
    ok = ok && push.method(s, e.threed ? t::kInvalidateShaderCachesNoWfi : c::kInvalidateShaderCachesNoWfi, v);
  }
  if (needs & kNvTuringBarrierTextureHeaders) {
    ok = ok && push.method(s, e.threed ? t::kInvalidateTextureHeaderCacheNoWfi : c::kInvalidateTextureHeaderCacheNoWfi,
                           t::invalidate_texture_header_cache_no_wfi::lines::kAll);
  }
  if (needs & kNvTuringBarrierSamplers) {
    ok = ok && push.method(s, e.threed ? t::kInvalidateSamplerCacheNoWfi : c::kInvalidateSamplerCacheNoWfi,
                           t::invalidate_sampler_cache_no_wfi::lines::kAll);
  }
  if (needs & kNvTuringBarrierQmdRewritten) ok = ok && push.method(s, c::kInvalidateSkedCaches, 0);
  if (needs & kNvTuringBarrierMacroReadsMemory) {
    ok = ok && push.set_reference(s, 0);
    ok = ok && push.method(s, t::kMmeDmaSysmembar, 0);
  }
  return group.finish(ok);
}

bool nv_turing_copy_wait(NvMemFifoPushWriter& push, uint16_t copy_class) {
  namespace l = ce::launch_dma;
  if (!listed(ce::kClasses, copy_class)) [[unlikely]] return false;
  const uint32_t s = kNvTuringCopySubchannel;
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, ce::kLineLengthIn, {0u, 0u});
  ok = ok && push.method(s, ce::kLaunchDma, l::kDataTransferType.place(l::data_transfer_type::kNonPipelined) |
                                                l::kSrcMemoryLayout.place(l::src_memory_layout::kPitch) |
                                                l::kDstMemoryLayout.place(l::dst_memory_layout::kPitch));
  return group.finish(ok);
}

bool nv_turing_cpu_writes_barrier(NvMemFifoPushWriter& push, uint16_t host_class) {
  if (!listed(h::kClasses, host_class)) [[unlikely]] return false;
  if (!in_host(h::kMemOpDClasses, host_class)) [[unlikely]] return false;
  const bool before_hopper = host_class < 0xc86f;
  if (before_hopper ? !in_host(h::kSetReferenceClasses, host_class) : !in_host(h::kWfiClasses, host_class)) [[unlikely]] return false;
  const uint32_t s = 0;
  NvTuringPushGroup group(push);
  bool ok = true;
  if (before_hopper) {
    ok = push.set_reference(s, 0);
  } else {
    ok = push.wait_for_idle(s, false);
    ok = ok && push.mem_op_membar(s, true);
  }
  ok = ok && nv_turing_push_run(push, s, h::kMemOpA, {0u, 0u, 0u, h::mem_op_d::kOperation.place(h::mem_op_d::operation::kL2SysmemInvalidate)});
  return group.finish(ok);
}

// ---- Reports ----

bool nv_turing_report(NvMemFifoPushWriter& push, uint16_t cls, const NvTuringReport& report) {
  Engine e{};
  if (!engine_of(cls, &e)) [[unlikely]] return false;
  const bool one_word = report.kind == NvTuringReportKind::Availability;
  if (!fits(report.address, 40) || (report.address & (one_word ? 3u : 15u)) != 0) [[unlikely]] return false;
  uint32_t d = 0;
  if (e.threed) {
    namespace r = t::set_report_semaphore_d;
    if (report.pipeline_location > 0xf || !fits(report.counter, r::kReport.bits)) [[unlikely]] return false;
    switch (report.kind) {
      case NvTuringReportKind::Availability:
        d = r::kOperation.place(r::operation::kRelease) | r::kRelease.place(r::release::kAfterAllPreceedingWritesComplete) |
            r::kPipelineLocation.place(r::pipeline_location::kAll) | r::kStructureSize.place(r::structure_size::kOneWord);
        break;
      case NvTuringReportKind::Timestamp:
        d = r::kOperation.place(r::operation::kRelease) | r::kRelease.place(r::release::kAfterAllPreceedingWritesComplete) |
            r::kPipelineLocation.place(report.pipeline_location) | r::kStructureSize.place(r::structure_size::kFourWords);
        break;
      case NvTuringReportKind::Counter:
        d = r::kOperation.place(r::operation::kReportOnly) | r::kReport.place(report.counter) |
            r::kStructureSize.place(r::structure_size::kFourWords) | r::kFlushDisable.place(r::flush_disable::kTrue);
        break;
    }
  } else {
    namespace r = c::set_report_semaphore_d;
    if (report.kind == NvTuringReportKind::Counter) [[unlikely]] return false;   // no REPORT_ONLY on the compute class
    d = r::kOperation.place(r::operation::kRelease) |
        r::kStructureSize.place(one_word ? r::structure_size::kOneWord : r::structure_size::kFourWords);
  }
  NvTuringPushGroup group(push);
  bool ok = true;
  if (!e.threed) ok = push.method(e.subc, c::kWaitForIdle, 0);   // the release must follow the compute work (10.11)
  ok = ok && nv_turing_push_run(push, e.subc, e.threed ? t::kSetReportSemaphoreA : c::kSetReportSemaphoreA,
                                {hi32(report.address), lo32(report.address), report.payload, d});
  return group.finish(ok);
}

bool nv_turing_query_counters(NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address, ArrayView<const uint32_t> counters) {
  if (!listed(t::kClasses, threed_class) || counters.empty()) [[unlikely]] return false;
  if (counters.size() > ((uint64_t{1} << 40) - address) / 16) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  bool ok = true;
  uint64_t at = address;
  for (const uint32_t counter : counters) {
    NvTuringReport report;
    report.kind = NvTuringReportKind::Counter;
    report.address = at;
    report.counter = counter;
    ok = ok && nv_turing_report(push, threed_class, report);
    at += 16;
  }
  return group.finish(ok);
}

bool nv_turing_copy_release(NvMemFifoPushWriter& push, uint16_t copy_class, uint64_t address, uint32_t payload, bool after_copies) {
  namespace l = ce::launch_dma;
  if (!listed(ce::kClasses, copy_class)) [[unlikely]] return false;
  if ((address & 15) != 0 || !fits(address, 49)) [[unlikely]] return false;
  const uint32_t s = kNvTuringCopySubchannel;
  uint32_t launch = l::kFlushEnable.place(l::flush_enable::kTrue) | l::kSemaphoreType.place(l::semaphore_type::kReleaseFourWordSemaphore);
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, s, ce::kSetSemaphoreA, {hi32(address), lo32(address), payload});
  if (after_copies) {
    ok = ok && nv_turing_push_run(push, s, ce::kLineLengthIn, {0u, 0u});
    launch |= l::kDataTransferType.place(l::data_transfer_type::kNonPipelined) | l::kSrcMemoryLayout.place(l::src_memory_layout::kPitch) |
              l::kDstMemoryLayout.place(l::dst_memory_layout::kPitch);
  } else {
    launch |= l::kDataTransferType.place(l::data_transfer_type::kNone);
  }
  ok = ok && push.method(s, ce::kLaunchDma, launch);
  return group.finish(ok);
}

// ---- Fences ----

bool nv_turing_fence_release(NvMemFifoPushWriter& push, uint16_t host_class, uint32_t subc, uint64_t address, uint32_t sequence) {
  namespace x = h::sem_execute;
  if (!listed(h::kClasses, host_class) || subc >= 8) [[unlikely]] return false;
  const uint32_t execute = x::kOperation.place(x::operation::kRelease) | x::kReleaseWfi.place(x::release_wfi::kEn) |
                           x::kPayloadSize.place(x::payload_size::k32bit) | x::kReleaseTimestamp.place(x::release_timestamp::kDis);
  NvTuringPushGroup group(push);
  bool ok = push.sem_execute(subc, address, sequence, execute);
  if (in_host(h::kMemOpCClasses, host_class)) ok = ok && push.mem_op_membar(subc, true);
  if (in_host(h::kNonStallInterruptClasses, host_class)) ok = ok && push.non_stall_interrupt(subc);
  return group.finish(ok);
}

bool nv_turing_fence_acquire(NvMemFifoPushWriter& push, uint16_t host_class, uint32_t subc, uint64_t address, uint32_t value) {
  namespace x = h::sem_execute;
  if (!listed(h::kClasses, host_class) || subc >= 8) [[unlikely]] return false;
  // MemoryAndFifo (its 10.8): the Blackwell host classes keep only ACQUIRE and RELEASE, without ACQUIRE_SWITCH_TSG.
  if (host_class >= 0xc96f) [[unlikely]] return false;
  const uint32_t execute = x::kOperation.place(x::operation::kAcqCircGeq) | x::kAcquireSwitchTsg.place(x::acquire_switch_tsg::kEn) |
                           x::kPayloadSize.place(x::payload_size::k32bit);
  NvTuringPushGroup group(push);
  const bool ok = push.sem_execute(subc, address, value, execute);
  return group.finish(ok);
}

}  // namespace hardware::nv_turing
