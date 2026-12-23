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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire::virgl;
namespace caps = wire::virgl_caps;

const char* vgpu_virgl_status_name(VgpuVirglStatus status) {
  switch (status) {
    case VgpuVirglStatus::Ok: return "ok";
    case VgpuVirglStatus::Full: return "buffer full";
    case VgpuVirglStatus::BadArgument: return "bad argument";
    case VgpuVirglStatus::Unsupported: return "not supported by the host";
    case VgpuVirglStatus::NotReady: return "not ready";
    case VgpuVirglStatus::Busy: return "buffer still in use";
    case VgpuVirglStatus::SubmitFailed: return "submission failed";
  }
  return "?";
}

namespace {

constexpr uint32_t kSubCtxDwords = 2;

// Whether `length` payload dwords are a shape the opcode (and object type) is documented with (section 11 opcode and object tables, the
// VirglProtocol companion's *_SIZE rows).
bool shape_ok(uint32_t op, uint32_t object, uint32_t length) {
  if (length > kCmd0MaxDwords) [[unlikely]] return false;
  const uint32_t n = length;
  switch (op) {
    case kCcmdNop:
    case kCcmdEndTransfers:
      return true;
    case kCcmdCreateObject:
      switch (object) {
        case kObjectBlend: return n == kObjBlendSize;
        case kObjectRasterizer: return n == kObjRsSize;
        case kObjectDsa: return n == kObjDsaSize;
        case kObjectShader: return n >= ObjShaderHdrSize(0);
        case kObjectVertexElements: return n >= 1 && (n - 1) % 4 == 0;
        case kObjectSamplerView: return n == kObjSamplerViewSize;
        case kObjectSamplerState: return n == kObjSamplerStateSize;
        case kObjectSurface: return n == kObjSurfaceSize;
        case kObjectQuery: return n == kObjQuerySize;
        case kObjectStreamoutTarget: return n == kObjStreamoutSize;
        case kObjectMsaaSurface: return n == kObjMsaaSurfaceSize;
        default: return false;
      }
    case kCcmdBindObject:
    case kCcmdDestroyObject:
      return object >= kObjectBlend && object < kMaxObjects && n == 1;
    default:
      break;
  }
  if (object != 0) [[unlikely]] return false;   // only the object commands carry an object type
  switch (op) {
    case kCcmdSetViewportState: return n >= 7 && (n - 1) % 6 == 0 && (n - 1) / 6 <= VgpuVirglStream::kMaxViewports;
    case kCcmdSetFramebufferState: return n >= 2 && n - 2 <= kMaxColorBufs;
    case kCcmdSetVertexBuffers: return n % 3 == 0 && n / 3 <= VgpuVirglStream::kMaxVertexBuffers;
    case kCcmdClear: return n == kObjClearSize;
    case kCcmdDrawVbo: return n == kDrawVboSize || n == kDrawVboSizeTess || n == kDrawVboSizeIndirect;
    case kCcmdResourceInlineWrite: return n >= kResourceIwDataStart - 1;
    case kCcmdSetSamplerViews: return n >= 2 && n - 2 <= VgpuVirglStream::kMaxSamplers;
    case kCcmdSetIndexBuffer: return n == SetIndexBufferSize(0) || n == SetIndexBufferSize(1);
    case kCcmdSetConstantBuffer: return n >= 2;
    case kCcmdSetStencilRef: return n == kSetStencilRefSize;
    case kCcmdSetBlendColor: return n == kSetBlendColorSize;
    case kCcmdSetScissorState: return n >= 3 && (n - 1) % 2 == 0 && (n - 1) / 2 <= VgpuVirglStream::kMaxViewports;
    case kCcmdBlit: return n == kCmdBlitSize;
    case kCcmdResourceCopyRegion: return n == kCmdResourceCopyRegionSize;
    case kCcmdBindSamplerStates: return n >= 2 && n - 2 <= VgpuVirglStream::kMaxSamplers;
    case kCcmdBeginQuery:
    case kCcmdEndQuery: return n == 1;
    case kCcmdGetQueryResult: return n == kQueryResultSize;
    case kCcmdSetPolygonStipple: return n == kPolygonStippleSize;
    case kCcmdSetClipState: return n == kSetClipStateSize;
    case kCcmdSetSampleMask: return n == kSetSampleMaskSize;
    case kCcmdSetStreamoutTargets: return n >= 1 && n - 1 <= VgpuVirglStream::kMaxStreamoutTargets;
    case kCcmdSetRenderCondition: return n == kRenderConditionSize;
    case kCcmdSetUniformBuffer: return n == kSetUniformBufferSize;
    case kCcmdSetSubCtx:
    case kCcmdCreateSubCtx:
    case kCcmdDestroySubCtx: return n == 1;
    case kCcmdBindShader: return n == kBindShaderSize;
    case kCcmdSetTessState: return n == kTessStateSize;
    case kCcmdSetMinSamples: return n == kSetMinSamplesSize;
    case kCcmdSetShaderBuffers:
      return n >= 2 && (n - 2) % kSetShaderBufferElementSize == 0 && (n - 2) / kSetShaderBufferElementSize <= VgpuVirglStream::kMaxShaderBuffers;
    case kCcmdSetShaderImages:
      return n >= 2 && (n - 2) % kSetShaderImageElementSize == 0 && (n - 2) / kSetShaderImageElementSize <= VgpuVirglStream::kMaxImages;
    case kCcmdMemoryBarrier: return n == kMemoryBarrierSize;
    case kCcmdLaunchGrid: return n == kLaunchGridSize;
    case kCcmdSetFramebufferStateNoAttach: return n == kSetFramebufferStateNoAttachSize;
    case kCcmdTextureBarrier: return n == kTextureBarrierSize;
    case kCcmdSetAtomicBuffers:
      return n >= 1 && (n - 1) % kSetAtomicBufferElementSize == 0 && (n - 1) / kSetAtomicBufferElementSize <= VgpuVirglStream::kMaxShaderBuffers;
    case kCcmdSetDebugFlags: return n >= kSetDebugFlagsMinSize;
    case kCcmdGetQueryResultQbo: return n == kQueryResultQboSize;
    case kCcmdTransfer3d: return n == kTransfer3dSize;
    case kCcmdCopyTransfer3d: return n == kCopyTransfer3dSize;
    case kCcmdSetTweaks: return n == kSetTweaksSize;
    case kCcmdClearTexture: return n == kClearTextureSize;
    case kCcmdPipeResourceCreate: return n == kPipeResCreateSize;
    case kCcmdPipeResourceSetType:
      return n >= PipeResSetTypeSize(0) && (n - PipeResSetTypeSize(0)) % 2 == 0 && (n - PipeResSetTypeSize(0)) / 2 <= kResourceMaxPlanes;
    case kCcmdGetMemoryInfo: return n == 1;
    case kCcmdEmitStringMarker: return n >= kSendStringMarkerMinSize;
    case kCcmdLinkShader: return n == kLinkShaderSize;
    case kCcmdCreateVideoCodec: return n == kCreateVideoCodecMinSize || n == kCreateVideoCodecMaxRef;
    case kCcmdDestroyVideoCodec: return n == kDestroyVideoCodecMinSize;
    case kCcmdCreateVideoBuffer: return n >= kCreateVideoBufferMinSize;
    case kCcmdDestroyVideoBuffer: return n == kDestroyVideoBufferMinSize;
    case kCcmdBeginFrame: return n == kBeginFrameMinSize;
    case kCcmdDecodeBitstream: return n == kDecodeBsMinSize;
    case kCcmdEncodeBitstream: return n == kEncodeBsMinSize;
    case kCcmdEndFrame: return n == kEndFrameMinSize;
    case kCcmdClearSurface: return n == kClearSurfaceSize;
    case kCcmdGetPipeResourceLayout: return n == kResourceLayoutSize;
    case kCcmdQueryGbmFormatModifier: return n == kQueryFormatModifierSize;
    default:
      // DECODE_MACROBLOCK has no defined payload (section 11): never emitted, never accepted.
      return false;
  }
}

// The capability an optional command needs (section 11 "Capabilities"): {opcode, VIRGL_CAP_* bit, VIRGL_CAP_V2_* bit}.
struct Gate {
  uint32_t op, cap, cap_v2;
};
constexpr Gate kGates[] = {
    {kCcmdSetMinSamples, caps::kCapSetMinSamples, 0},
    {kCcmdMemoryBarrier, caps::kCapMemoryBarrier, 0},
    {kCcmdLaunchGrid, caps::kCapComputeShader, 0},
    {kCcmdSetFramebufferStateNoAttach, caps::kCapFbNoAttach, 0},
    {kCcmdTextureBarrier, caps::kCapTextureBarrier, 0},
    {kCcmdGetQueryResultQbo, caps::kCapQbo, 0},
    {kCcmdTransfer3d, caps::kCapTransfer, 0},
    {kCcmdEndTransfers, caps::kCapTransfer, 0},
    {kCcmdCopyTransfer3d, caps::kCapCopyTransfer, 0},
    {kCcmdSetTweaks, caps::kCapAppTweakSupport, 0},
    {kCcmdClearTexture, caps::kCapClearTexture, 0},
    {kCcmdPipeResourceSetType, 0, caps::kCapV2UntypedResource},
    {kCcmdGetMemoryInfo, 0, caps::kCapV2Meminfo},
    {kCcmdEmitStringMarker, 0, caps::kCapV2StringMarker},
    {kCcmdGetPipeResourceLayout, 0, caps::kCapV2ResourceLayout},
    {kCcmdQueryGbmFormatModifier, 0, caps::kCapV2QueryFormatModifier},
};

bool is_video(uint32_t op) { return op >= kCcmdCreateVideoCodec && op <= kCcmdEndFrame; }

// Which payload dword holds a shader stage (0: none).
uint32_t stage_index(uint32_t op, uint32_t object) {
  switch (op) {
    case kCcmdSetSamplerViews:
    case kCcmdSetConstantBuffer:
    case kCcmdSetUniformBuffer:
    case kCcmdBindSamplerStates:
    case kCcmdSetShaderBuffers:
    case kCcmdSetShaderImages:
      return 1;
    case kCcmdBindShader:
      return kBindShaderType;
    case kCcmdCreateObject:
      return object == kObjectShader ? kObjShaderType : 0;
    default:
      return 0;
  }
}

uint32_t pack16(uint32_t low, uint32_t high) { return (low & 0xffffu) | (high << 16); }

}  // namespace

ArrayView<uint32_t> VgpuVirglStream::words_of(const driver::DmaBuffer& memory) {
  const ByteView bytes = memory.view();
  // See the declaration: 4096-byte aligned DMA memory owned by the Buffer for as long as the view is used.
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

bool VgpuVirglStream::initialize() {
  ready_ = false;
  for (Buffer& b : buffers_) {
    b.fence = 0;
    if (!b.memory.allocate(allocator_, uint64_t{kMaxBufferDwords} * 4, 4096)) [[unlikely]] {
      for (Buffer& other : buffers_) other.memory.release();
      return false;
    }
  }
  start(0);
  return true;
}

void VgpuVirglStream::start(uint32_t index) {
  current_ = index;
  base_ = transfer_area() ? kTransferAreaDwords : 0;
  transfer_dwords_ = 0;
  transfers_ = 0;
  finished_ = 0;
  const ArrayView<uint32_t> w = words();
  w[base_] = Cmd0(kCcmdSetSubCtx, 0, 1);
  w[base_ + 1] = sub_ctx_;
  used_ = kSubCtxDwords;
  ready_ = true;
}

bool VgpuVirglStream::capable(uint32_t op) const {
  for (const Gate& g : kGates) {
    if (g.op != op) continue;
    return (g.cap == 0 || caps_.has(g.cap)) && (g.cap_v2 == 0 || caps_.has_v2(g.cap_v2));
  }
  // Video commands exist only on a host built with video support, which reports its video capabilities.
  if (is_video(op)) return caps_.video_caps_count() > 0;
  return true;
}

VgpuVirglStatus VgpuVirglStream::check_stage(uint32_t stage) const {
  if (stage > kShaderCompute) [[unlikely]] return VgpuVirglStatus::BadArgument;
  return VgpuVirglStatus::Ok;
}

ArrayView<uint32_t> VgpuVirglStream::open(uint32_t op, uint32_t object, uint32_t length, VgpuVirglStatus* status) {
  if (!ready_) [[unlikely]] {
    *status = VgpuVirglStatus::NotReady;
    return {};
  }
  if (op >= kMaxCommands || !shape_ok(op, object, length)) [[unlikely]] {
    *status = VgpuVirglStatus::BadArgument;
    return {};
  }
  if (!capable(op)) [[unlikely]] {
    *status = VgpuVirglStatus::Unsupported;
    return {};
  }
  const uint32_t space = kMaxBufferDwords - base_ - used_;
  if (length >= space) {
    *status = VgpuVirglStatus::Full;
    return {};
  }
  finished_ = 0;
  const ArrayView<uint32_t> w = words();
  const uint32_t at = base_ + used_;
  w[at] = Cmd0(op, object, length);
  used_ += 1 + length;
  *status = VgpuVirglStatus::Ok;
  return w.subview(at + 1, length);
}

VgpuVirglStatus VgpuVirglStream::single(uint32_t op, uint32_t value) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(op, 0, 1, &status);
  if (status != VgpuVirglStatus::Ok) [[unlikely]] return status;
  p[0] = value;
  return status;
}

VgpuVirglStatus VgpuVirglStream::command(uint32_t op, uint32_t object, ArrayView<const uint32_t> payload) {
  if (op == kCcmdTransfer3d || op == kCcmdEndTransfers || op == kCcmdSetSubCtx) [[unlikely]] return VgpuVirglStatus::BadArgument;
  if (payload.size() > kCmd0MaxDwords || op >= kMaxCommands) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t n = static_cast<uint32_t>(payload.size());
  if (!shape_ok(op, object, n)) [[unlikely]] return VgpuVirglStatus::BadArgument;
  // Rules that depend on the payload's values.
  const uint32_t stage = stage_index(op, object);
  if (stage != 0 && check_stage(payload[stage - 1]) != VgpuVirglStatus::Ok) [[unlikely]] return VgpuVirglStatus::BadArgument;
  switch (op) {
    case kCcmdCreateObject:
      if (payload[0] == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;   // handles start at 1
      if (object == kObjectVertexElements && caps_.max_vertex_attribs() != 0 && (n - 1) / 4 > caps_.max_vertex_attribs()) [[unlikely]]
        return VgpuVirglStatus::BadArgument;
      break;
    case kCcmdSetFramebufferState:
      if (payload[0] != n - 2) [[unlikely]] return VgpuVirglStatus::BadArgument;
      break;
    case kCcmdSetIndexBuffer:
      if ((n == SetIndexBufferSize(1)) != (payload[0] != 0)) [[unlikely]] return VgpuVirglStatus::BadArgument;
      break;
    case kCcmdEmitStringMarker:
      if (payload[0] > (n - 1) * 4) [[unlikely]] return VgpuVirglStatus::BadArgument;
      break;
    case kCcmdCreateVideoCodec:
      // Section 16: a host whose host_feature_check_version is below 14 takes CREATE_VIDEO_CODEC without the maximum reference count.
      if ((n == kCreateVideoCodecMaxRef) != (caps_.host_feature_check_version() >= kVideoCodecMaxRefVersion)) [[unlikely]]
        return VgpuVirglStatus::BadArgument;
      break;
    default:
      break;
  }
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(op, object, n, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  for (uint32_t i = 0; i < n; ++i) p[i] = payload[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::bind_object(uint32_t object, uint32_t handle) {
  if (handle == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdBindObject, object, 1, &status);
  if (status == VgpuVirglStatus::Ok) p[kObjBindHandle - 1] = handle;
  return status;
}

VgpuVirglStatus VgpuVirglStream::destroy_object(uint32_t object, uint32_t handle) {
  if (handle == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdDestroyObject, object, 1, &status);
  if (status == VgpuVirglStatus::Ok) p[kObjDestroyHandle - 1] = handle;
  return status;
}

VgpuVirglStatus VgpuVirglStream::create_object(uint32_t object, uint32_t handle, ArrayView<const uint32_t> state) {
  const bool allowed = object == kObjectBlend || object == kObjectRasterizer || object == kObjectDsa || object == kObjectSamplerState ||
                       object == kObjectQuery || object == kObjectStreamoutTarget;
  if (!allowed || handle == 0 || state.size() >= kCmd0MaxDwords) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t n = static_cast<uint32_t>(state.size()) + 1;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCreateObject, object, n, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kObjCreateHandle - 1] = handle;
  for (uint32_t i = 1; i < n; ++i) p[i] = state[i - 1];
  return status;
}

VgpuVirglStatus VgpuVirglStream::create_surface(uint32_t handle, uint32_t resource, uint32_t format, uint32_t level, uint32_t first_layer,
                                                uint32_t last_layer, uint32_t samples) {
  if (handle == 0 || resource == 0 || first_layer > 0xffff || last_layer > 0xffff || first_layer > last_layer) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  if (format == 0 || format >= caps::kFormatMaxExtended) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const bool msaa = samples > 1;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p =
      open(kCcmdCreateObject, msaa ? kObjectMsaaSurface : kObjectSurface, msaa ? kObjMsaaSurfaceSize : kObjSurfaceSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kObjSurfaceHandle - 1] = handle;
  p[kObjSurfaceResHandle - 1] = resource;
  p[kObjSurfaceFormat - 1] = format;
  p[kObjSurfaceTextureLevel - 1] = level;
  p[kObjSurfaceTextureLayers - 1] = pack16(first_layer, last_layer);
  if (msaa) p[kObjSurfaceSampleCount - 1] = samples;
  return status;
}

VgpuVirglStatus VgpuVirglStream::create_sampler_view(const VgpuVirglSamplerView& v) {
  if (v.handle == 0 || v.resource == 0 || v.format == 0 || v.format >= caps::kFormatMaxExtended || v.target > 0xff) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  if ((v.swizzle_r | v.swizzle_g | v.swizzle_b | v.swizzle_a) > 7) [[unlikely]] return VgpuVirglStatus::BadArgument;
  if (v.buffer ? v.first_element > v.last_element
               : (v.first_layer > 0xffff || v.last_layer > 0xffff || v.first_level > 0xff || v.last_level > 0xff ||
                  v.first_level > v.last_level)) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCreateObject, kObjectSamplerView, kObjSamplerViewSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kObjSamplerViewHandle - 1] = v.handle;
  p[kObjSamplerViewResHandle - 1] = v.resource;
  // The target travels in bits 31:24 only when the host has TEXTURE_VIEW (section 11, object 6).
  p[kObjSamplerViewFormat - 1] = v.format | (caps_.has(caps::kCapTextureView) ? v.target << 24 : 0u);
  if (v.buffer) {
    p[kObjSamplerViewBufferFirstElement - 1] = v.first_element;
    p[kObjSamplerViewBufferLastElement - 1] = v.last_element;
  } else {
    p[kObjSamplerViewTextureLayer - 1] = pack16(v.first_layer, v.last_layer);
    p[kObjSamplerViewTextureLevel - 1] = (v.first_level & 0xffu) | ((v.last_level & 0xffu) << 8);
  }
  p[kObjSamplerViewSwizzle - 1] = ObjSamplerViewSwizzleR(v.swizzle_r) | ObjSamplerViewSwizzleG(v.swizzle_g) |
                                  ObjSamplerViewSwizzleB(v.swizzle_b) | ObjSamplerViewSwizzleA(v.swizzle_a);
  return status;
}

VgpuVirglStatus VgpuVirglStream::create_vertex_elements(uint32_t handle, ArrayView<const VgpuVirglVertexElement> elements) {
  if (handle == 0 || elements.size() > (kCmd0MaxDwords - 1) / 4) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(elements.size());
  if (caps_.max_vertex_attribs() != 0 && count > caps_.max_vertex_attribs()) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCreateObject, kObjectVertexElements, ObjVertexElementsSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kObjVertexElementsHandle - 1] = handle;
  uint32_t i = 0;
  for (const VgpuVirglVertexElement& e : elements) {
    p[ObjVertexElementsV0SrcOffset(i) - 1] = e.src_offset;
    p[ObjVertexElementsV0InstanceDivisor(i) - 1] = e.instance_divisor;
    p[ObjVertexElementsV0VertexBufferIndex(i) - 1] = e.vertex_buffer_index;
    p[ObjVertexElementsV0SrcFormat(i) - 1] = e.src_format;
    ++i;
  }
  return status;
}

uint32_t VgpuVirglStream::barrier_count(StringView tgsi) {
  static constexpr char kWord[] = "BARRIER";
  constexpr uint64_t kWordBytes = sizeof(kWord) - 1;
  const uint64_t size = tgsi.size();
  uint32_t count = 0;
  uint64_t i = 0;
  while (i < size) {
    // One line: blanks, an optional "N:" instruction number, blanks, the opcode.
    while (i < size && (tgsi[i] == ' ' || tgsi[i] == '\t')) ++i;
    uint64_t j = i;
    while (j < size && static_cast<uint32_t>(tgsi[j] - '0') < 10) ++j;
    if (j > i && j < size && tgsi[j] == ':') {
      i = j + 1;
      while (i < size && (tgsi[i] == ' ' || tgsi[i] == '\t')) ++i;
    }
    bool match = size - i >= kWordBytes;
    for (uint64_t k = 0; match && k < kWordBytes; ++k) match = tgsi[i + k] == kWord[k];
    if (match && i + kWordBytes < size) {
      const char next = tgsi[i + kWordBytes];
      match = !((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') || static_cast<uint32_t>(next - '0') < 10 || next == '_');
    }
    count += match;
    while (i < size && tgsi[i] != '\n') ++i;
    ++i;
  }
  return count;
}

VgpuVirglStatus VgpuVirglStream::create_shader(const VgpuVirglShader& shader, uint32_t* sent) {
  if (shader.handle == 0 || check_stage(shader.stage) != VgpuVirglStatus::Ok) [[unlikely]] return VgpuVirglStatus::BadArgument;
  if (shader.text.size() >= 0x7fffffffu) [[unlikely]] return VgpuVirglStatus::BadArgument;   // the offset field has 31 bits
  const bool compute = shader.stage == kShaderCompute;
  const uint32_t outputs = static_cast<uint32_t>(shader.outputs.size());
  if (shader.outputs.size() > VgpuVirglShader::kMaxOutputs || (compute && outputs != 0)) [[unlikely]] return VgpuVirglStatus::BadArgument;
  for (const VgpuVirglStreamOutput& o : shader.outputs) {
    const bool fits = o.register_index <= 0xff && o.start_component <= 3 && o.num_components >= 1 && o.num_components <= 4 &&
                      o.output_buffer < kMaxStreamoutTargets && o.dst_offset <= 0xffff && o.stream <= 3;
    if (!fits) [[unlikely]] return VgpuVirglStatus::BadArgument;
  }
  const uint32_t total = static_cast<uint32_t>(shader.text.size()) + 1;   // with the NUL
  if (*sent >= total || (*sent & 3) != 0) [[unlikely]] return *sent == total ? VgpuVirglStatus::Ok : VgpuVirglStatus::BadArgument;
  const uint32_t tokens = shader.num_tokens + barrier_count(shader.text);
  while (*sent < total) {
    const bool first = *sent == 0;
    const uint32_t header = first ? ObjShaderHdrSize(outputs) : ObjShaderHdrSize(0);
    const uint32_t left = total - *sent;
    const uint32_t left_dwords = (left + 3) / 4;
    const uint32_t space = kMaxBufferDwords - base_ - used_;
    if (!ready_) [[unlikely]] return VgpuVirglStatus::NotReady;
    if (space < header + 2) return VgpuVirglStatus::Full;
    uint32_t chunk = kCmd0MaxDwords - header;
    if (chunk > space - 1 - header) chunk = space - 1 - header;
    if (chunk > left_dwords) chunk = left_dwords;
    const uint32_t chunk_bytes = chunk * 4 < left ? chunk * 4 : left;
    VgpuVirglStatus status;
    const ArrayView<uint32_t> p = open(kCcmdCreateObject, kObjectShader, header + chunk, &status);
    if (status != VgpuVirglStatus::Ok) [[unlikely]] return status;
    p[kObjShaderHandle - 1] = shader.handle;
    p[kObjShaderType - 1] = shader.stage;
    p[kObjShaderOffset - 1] = first ? total : (*sent | kObjShaderOffsetCont);
    p[kObjShaderNumTokens - 1] = tokens;
    // For compute this dword is the shared-memory size; continuation packets of other stages carry an output count of 0.
    p[kObjShaderSoNumOutputs - 1] = compute ? shader.compute_shared_memory : (first ? outputs : 0u);
    if (first && outputs != 0) {
      for (uint32_t s = 0; s < 4; ++s) p[ObjShaderSoStride(s) - 1] = shader.strides[s];
      uint32_t i = 0;
      for (const VgpuVirglStreamOutput& o : shader.outputs) {
        p[ObjShaderSoOutput0(i) - 1] = ObjShaderSoOutputRegisterIndex(o.register_index) | ObjShaderSoOutputStartComponent(o.start_component) |
                                       ObjShaderSoOutputNumComponents(o.num_components) | ObjShaderSoOutputBuffer(o.output_buffer) |
                                       ObjShaderSoOutputDstOffset(o.dst_offset);
        p[ObjShaderSoOutput0So(i) - 1] = ObjShaderSoOutputStream(o.stream);
        ++i;
      }
    }
    // The text bytes [*sent, *sent + chunk_bytes) and the NUL, little-endian in dwords, zero padded.
    const uint64_t text_size = shader.text.size();
    for (uint32_t d = 0; d < chunk; ++d) {
      uint32_t word = 0;
      for (uint32_t b = 0; b < 4; ++b) {
        const uint64_t at = uint64_t{*sent} + d * 4 + b;
        const uint32_t byte = at < text_size ? static_cast<uint8_t>(shader.text[at]) : 0u;
        word |= byte << (8 * b);
      }
      p[header + d] = word;
    }
    *sent += chunk_bytes;
  }
  return VgpuVirglStatus::Ok;
}

VgpuVirglStatus VgpuVirglStream::set_viewport_states(uint32_t start_slot, ArrayView<const VgpuVirglViewport> viewports) {
  const uint64_t count = viewports.size();
  const uint32_t limit = caps_.max_viewports() != 0 && caps_.max_viewports() < kMaxViewports ? caps_.max_viewports() : kMaxViewports;
  if (count == 0 || count > limit || start_slot > limit - count) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetViewportState, 0, SetViewportStateSize(static_cast<uint32_t>(count)), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetViewportStartSlot - 1] = start_slot;
  uint32_t i = 0;
  for (const VgpuVirglViewport& v : viewports) {
    p[SetViewportStateScale0(i) - 1] = v.scale[0];
    p[SetViewportStateScale1(i) - 1] = v.scale[1];
    p[SetViewportStateScale2(i) - 1] = v.scale[2];
    p[SetViewportStateTranslate0(i) - 1] = v.translate[0];
    p[SetViewportStateTranslate1(i) - 1] = v.translate[1];
    p[SetViewportStateTranslate2(i) - 1] = v.translate[2];
    ++i;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_framebuffer_state(uint32_t zsurf, ArrayView<const uint32_t> cbufs) {
  const uint32_t limit = caps_.max_render_targets() != 0 && caps_.max_render_targets() < kMaxColorBufs ? caps_.max_render_targets() : kMaxColorBufs;
  if (cbufs.size() > limit) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(cbufs.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetFramebufferState, 0, SetFramebufferStateSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetFramebufferStateNrCbufs - 1] = count;
  p[kSetFramebufferStateNrZsurfHandle - 1] = zsurf;
  for (uint32_t i = 0; i < count; ++i) p[SetFramebufferStateCbufHandle(i) - 1] = cbufs[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_framebuffer_state_no_attach(uint32_t width, uint32_t height, uint32_t layers, uint32_t samples) {
  if (width > 0xffff || height > 0xffff || layers > 0xffff || samples > 0xff) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetFramebufferStateNoAttach, 0, kSetFramebufferStateNoAttachSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetFramebufferStateNoAttachWidthHeight - 1] = pack16(width, height);
  p[kSetFramebufferStateNoAttachLayersSamples - 1] = pack16(layers, samples);
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_vertex_buffers(ArrayView<const VgpuVirglVertexBuffer> buffers) {
  if (buffers.size() > kMaxVertexBuffers) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(buffers.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetVertexBuffers, 0, SetVertexBuffersSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  uint32_t i = 0;
  for (const VgpuVirglVertexBuffer& b : buffers) {
    p[SetVertexBufferStride(i) - 1] = b.stride;
    p[SetVertexBufferOffset(i) - 1] = b.offset;
    p[SetVertexBufferHandle(i) - 1] = b.resource;
    ++i;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::clear(uint32_t buffers, const uint32_t color[4], uint64_t depth_bits, uint32_t stencil) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdClear, 0, kObjClearSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kObjClearBuffers - 1] = buffers;
  p[kObjClearColor0 - 1] = color[0];
  p[kObjClearColor1 - 1] = color[1];
  p[kObjClearColor2 - 1] = color[2];
  p[kObjClearColor3 - 1] = color[3];
  p[kObjClearDepth0 - 1] = static_cast<uint32_t>(depth_bits);
  p[kObjClearDepth1 - 1] = static_cast<uint32_t>(depth_bits >> 32);
  p[kObjClearStencil - 1] = stencil;
  return status;
}

VgpuVirglStatus VgpuVirglStream::clear_surface(uint32_t flags, uint32_t surface, const uint32_t color[4], uint32_t x, uint32_t y,
                                               uint32_t width, uint32_t height) {
  if (surface == 0 || flags > (kClearSurfaceS0RenderCondition.mask() | kClearSurfaceS0Buffers.mask())) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdClearSurface, 0, kClearSurfaceSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kClearSurfaceS0 - 1] = flags;
  p[kClearSurfaceHandle - 1] = surface;
  p[kClearSurfaceColor0 - 1] = color[0];
  p[kClearSurfaceColor1 - 1] = color[1];
  p[kClearSurfaceColor2 - 1] = color[2];
  p[kClearSurfaceColor3 - 1] = color[3];
  p[kClearSurfaceDstX - 1] = x;
  p[kClearSurfaceDstY - 1] = y;
  p[kClearSurfaceWidth - 1] = width;
  p[kClearSurfaceHeight - 1] = height;
  return status;
}

VgpuVirglStatus VgpuVirglStream::clear_texture(uint32_t resource, uint32_t level, const VgpuVirglBox& box, const uint32_t data[4]) {
  if (resource == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdClearTexture, 0, kClearTextureSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kTextureHandle - 1] = resource;
  p[kTextureLevel - 1] = level;
  p[kTextureSrcX - 1] = box.x;
  p[kTextureSrcY - 1] = box.y;
  p[kTextureSrcZ - 1] = box.z;
  p[kTextureSrcW - 1] = box.w;
  p[kTextureSrcD - 2] = box.h;   // the companion has no SRC_H row: H sits between W and D (section 11: x, y, z, w, h, d)
  p[kTextureSrcD - 1] = box.d;
  p[kTextureArrayA - 1] = data[0];
  p[kTextureArrayB - 1] = data[1];
  p[kTextureArrayC - 1] = data[2];
  p[kTextureArrayD - 1] = data[3];
  return status;
}

VgpuVirglStatus VgpuVirglStream::draw_vbo(const VgpuVirglDraw& d) {
  const uint32_t size = d.indirect ? kDrawVboSizeIndirect : d.tess ? kDrawVboSizeTess : kDrawVboSize;
  if (d.indirect && d.indirect_resource == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdDrawVbo, 0, size, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kDrawVboStart - 1] = d.start;
  p[kDrawVboCount - 1] = d.count;
  p[kDrawVboMode - 1] = d.mode;
  p[kDrawVboIndexed - 1] = d.indexed;
  p[kDrawVboInstanceCount - 1] = d.instance_count;
  p[kDrawVboIndexBias - 1] = d.index_bias;
  p[kDrawVboStartInstance - 1] = d.start_instance;
  p[kDrawVboPrimitiveRestart - 1] = d.primitive_restart;
  p[kDrawVboRestartIndex - 1] = d.restart_index;
  p[kDrawVboMinIndex - 1] = d.min_index;
  p[kDrawVboMaxIndex - 1] = d.max_index;
  p[kDrawVboCountFromSo - 1] = d.count_from_stream_output;
  if (size >= kDrawVboSizeTess) {
    p[kDrawVboVerticesPerPatch - 1] = d.vertices_per_patch;
    p[kDrawVboDrawid - 1] = d.drawid;
  }
  if (size == kDrawVboSizeIndirect) {
    p[kDrawVboIndirectHandle - 1] = d.indirect_resource;
    p[kDrawVboIndirectOffset - 1] = d.indirect_offset;
    p[kDrawVboIndirectStride - 1] = d.indirect_stride;
    p[kDrawVboIndirectDrawCount - 1] = d.indirect_draw_count;
    p[kDrawVboIndirectDrawCountOffset - 1] = d.indirect_draw_count_offset;
    p[kDrawVboIndirectDrawCountHandle - 1] = d.indirect_draw_count_resource;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_sampler_views(uint32_t stage, uint32_t start_slot, ArrayView<const uint32_t> views) {
  if (check_stage(stage) != VgpuVirglStatus::Ok || views.size() > kMaxSamplers || start_slot > kMaxSamplers - views.size()) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(views.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetSamplerViews, 0, SetSamplerViewsSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetSamplerViewsShaderType - 1] = stage;
  p[kSetSamplerViewsStartSlot - 1] = start_slot;
  for (uint32_t i = 0; i < count; ++i) p[kSetSamplerViewsV0Handle - 1 + i] = views[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::bind_sampler_states(uint32_t stage, uint32_t start_slot, ArrayView<const uint32_t> states) {
  const uint32_t reported = caps_.u32(caps::CapsV2::kMaxTextureSamplers);
  const uint32_t limit = reported != 0 && reported < kMaxSamplers ? reported : kMaxSamplers;
  if (check_stage(stage) != VgpuVirglStatus::Ok || states.size() > limit || start_slot > limit - states.size()) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(states.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdBindSamplerStates, 0, BindSamplerStates(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kBindSamplerStatesShaderType - 1] = stage;
  p[kBindSamplerStatesStartSlot - 1] = start_slot;
  for (uint32_t i = 0; i < count; ++i) p[kBindSamplerStatesS0Handle - 1 + i] = states[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_index_buffer(uint32_t resource, uint32_t index_size, uint32_t offset) {
  if (resource != 0 && index_size != 1 && index_size != 2 && index_size != 4) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetIndexBuffer, 0, SetIndexBufferSize(resource != 0), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetIndexBufferHandle - 1] = resource;
  if (resource != 0) {
    p[kSetIndexBufferIndexSize - 1] = index_size;
    p[kSetIndexBufferOffset - 1] = offset;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_constant_buffer(uint32_t stage, uint32_t index, ArrayView<const uint32_t> constants) {
  if (check_stage(stage) != VgpuVirglStatus::Ok || constants.size() > kCmd0MaxDwords - 2) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(constants.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetConstantBuffer, 0, count + 2, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetConstantBufferShaderType - 1] = stage;
  p[kSetConstantBufferIndex - 1] = index;
  for (uint32_t i = 0; i < count; ++i) p[kSetConstantBufferDataStart - 1 + i] = constants[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_uniform_buffer(uint32_t stage, uint32_t index, uint32_t offset, uint32_t length, uint32_t resource) {
  if (check_stage(stage) != VgpuVirglStatus::Ok) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetUniformBuffer, 0, kSetUniformBufferSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetUniformBufferShaderType - 1] = stage;
  p[kSetUniformBufferIndex - 1] = index;
  p[kSetUniformBufferOffset - 1] = offset;
  p[kSetUniformBufferLength - 1] = length;
  p[kSetUniformBufferResHandle - 1] = resource;
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_stencil_ref(uint32_t front, uint32_t back) {
  if (front > 0xff || back > 0xff) [[unlikely]] return VgpuVirglStatus::BadArgument;
  return single(kCcmdSetStencilRef, StencilRefVal(front, back));
}

VgpuVirglStatus VgpuVirglStream::set_blend_color(const uint32_t color[4]) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetBlendColor, 0, kSetBlendColorSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  for (uint32_t i = 0; i < 4; ++i) p[SetBlendColor(i) - 1] = color[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_scissor_states(uint32_t start_slot, ArrayView<const VgpuVirglScissor> scissors) {
  const uint64_t count = scissors.size();
  if (count == 0 || count > kMaxViewports || start_slot > kMaxViewports - count) [[unlikely]] return VgpuVirglStatus::BadArgument;
  for (const VgpuVirglScissor& s : scissors)
    if ((s.minx | s.miny | s.maxx | s.maxy) > 0xffff) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetScissorState, 0, SetScissorStateSize(static_cast<uint32_t>(count)), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetScissorStartSlot - 1] = start_slot;
  uint32_t i = 0;
  for (const VgpuVirglScissor& s : scissors) {
    p[SetScissorMinxMiny(i) - 1] = pack16(s.minx, s.miny);
    p[SetScissorMaxxMaxy(i) - 1] = pack16(s.maxx, s.maxy);
    ++i;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::blit(const VgpuVirglBlit& b) {
  if (b.dst.resource == 0 || b.src.resource == 0 || b.mask > 0xff || b.filter > 3) [[unlikely]] return VgpuVirglStatus::BadArgument;
  if ((b.scissor.minx | b.scissor.miny | b.scissor.maxx | b.scissor.maxy) > 0xffff) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdBlit, 0, kCmdBlitSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kCmdBlitS0 - 1] = CmdBlitS0Mask(b.mask) | CmdBlitS0Filter(b.filter) | CmdBlitS0ScissorEnable(b.scissor_enable) |
                      CmdBlitS0RenderConditionEnable(b.render_condition) | CmdBlitS0AlphaBlend(b.alpha_blend);
  p[kCmdBlitScissorMinxMiny - 1] = pack16(b.scissor.minx, b.scissor.miny);
  p[kCmdBlitScissorMaxxMaxy - 1] = pack16(b.scissor.maxx, b.scissor.maxy);
  // Destination then source, nine dwords each: resource, level, format, x, y, z, w, h, d. The companion lists every index but H, which sits
  // between W and D.
  const VgpuVirglBlitSide* sides[2] = {&b.dst, &b.src};
  const uint32_t bases[2] = {kCmdBlitDstResHandle, kCmdBlitSrcResHandle};
  static_assert(kCmdBlitSrcResHandle == kCmdBlitDstResHandle + 9 && kCmdBlitDstD == kCmdBlitDstResHandle + 8 &&
                kCmdBlitSrcD == kCmdBlitSrcResHandle + 8 && kCmdBlitDstW == kCmdBlitDstResHandle + 6);
  for (uint32_t s = 0; s < 2; ++s) {
    const VgpuVirglBlitSide& side = *sides[s];
    const uint32_t at = bases[s] - 1;
    p[at + 0] = side.resource;
    p[at + 1] = side.level;
    p[at + 2] = side.format;
    p[at + 3] = side.box.x;
    p[at + 4] = side.box.y;
    p[at + 5] = side.box.z;
    p[at + 6] = side.box.w;
    p[at + 7] = side.box.h;
    p[at + 8] = side.box.d;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::resource_copy_region(uint32_t dst, uint32_t dst_level, uint32_t dx, uint32_t dy, uint32_t dz, uint32_t src,
                                                      uint32_t src_level, const VgpuVirglBox& box) {
  if (dst == 0 || src == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdResourceCopyRegion, 0, kCmdResourceCopyRegionSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kCmdRcrDstResHandle - 1] = dst;
  p[kCmdRcrDstLevel - 1] = dst_level;
  p[kCmdRcrDstX - 1] = dx;
  p[kCmdRcrDstY - 1] = dy;
  p[kCmdRcrDstZ - 1] = dz;
  p[kCmdRcrSrcResHandle - 1] = src;
  p[kCmdRcrSrcLevel - 1] = src_level;
  p[kCmdRcrSrcX - 1] = box.x;
  p[kCmdRcrSrcY - 1] = box.y;
  p[kCmdRcrSrcZ - 1] = box.z;
  p[kCmdRcrSrcW - 1] = box.w;
  p[kCmdRcrSrcD - 2] = box.h;   // no SRC_H row in the companion: between W and D
  p[kCmdRcrSrcD - 1] = box.d;
  return status;
}

VgpuVirglStatus VgpuVirglStream::get_query_result(uint32_t handle, bool wait) {
  if (handle == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdGetQueryResult, 0, kQueryResultSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kQueryResultHandle - 1] = handle;
  p[kQueryResultWait - 1] = wait;
  return status;
}

VgpuVirglStatus VgpuVirglStream::get_query_result_qbo(uint32_t handle, uint32_t qbo, bool wait, uint32_t result_type, uint32_t offset,
                                                      int32_t index) {
  if (handle == 0 || qbo == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdGetQueryResultQbo, 0, kQueryResultQboSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kQueryResultQboHandle - 1] = handle;
  p[kQueryResultQboQboHandle - 1] = qbo;
  p[kQueryResultQboWait - 1] = wait;
  p[kQueryResultQboResultType - 1] = result_type;
  p[kQueryResultQboOffset - 1] = offset;
  p[kQueryResultQboIndex - 1] = static_cast<uint32_t>(index);
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_polygon_stipple(const uint32_t pattern[32]) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetPolygonStipple, 0, kPolygonStippleSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  for (uint32_t i = 0; i < kPolygonStippleSize; ++i) p[kPolygonStippleP0 - 1 + i] = pattern[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_clip_state(const uint32_t planes[32]) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetClipState, 0, kSetClipStateSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  for (uint32_t i = 0; i < kSetClipStateSize; ++i) p[kSetClipStateC0 - 1 + i] = planes[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_streamout_targets(uint32_t append_bitmask, ArrayView<const uint32_t> targets) {
  const uint32_t reported = caps_.max_streamout_buffers();
  const uint32_t limit = reported != 0 && reported < kMaxStreamoutTargets ? reported : kMaxStreamoutTargets;
  if (targets.size() > limit) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(targets.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetStreamoutTargets, 0, count + 1, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetStreamoutTargetsAppendBitmask - 1] = append_bitmask;
  for (uint32_t i = 0; i < count; ++i) p[kSetStreamoutTargetsH0 - 1 + i] = targets[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_render_condition(uint32_t query, uint32_t condition, uint32_t mode) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetRenderCondition, 0, kRenderConditionSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kRenderConditionHandle - 1] = query;
  p[kRenderConditionCondition - 1] = condition;
  p[kRenderConditionMode - 1] = mode;
  return status;
}

VgpuVirglStatus VgpuVirglStream::bind_shader(uint32_t handle, uint32_t stage) {
  if (check_stage(stage) != VgpuVirglStatus::Ok) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdBindShader, 0, kBindShaderSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kBindShaderHandle - 1] = handle;
  p[kBindShaderType - 1] = stage;
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_tess_state(const uint32_t outer[4], const uint32_t inner[2]) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetTessState, 0, kTessStateSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  for (uint32_t i = 0; i < 4; ++i) p[i] = outer[i];
  p[4] = inner[0];
  p[5] = inner[1];
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_shader_buffers(uint32_t stage, uint32_t start_slot, ArrayView<const VgpuVirglBufferBinding> buffers) {
  if (check_stage(stage) != VgpuVirglStatus::Ok || buffers.size() > kMaxShaderBuffers || start_slot > kMaxShaderBuffers - buffers.size())
      [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(buffers.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetShaderBuffers, 0, SetShaderBufferSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetShaderBufferShaderType - 1] = stage;
  p[kSetShaderBufferStartSlot - 1] = start_slot;
  uint32_t i = 0;
  for (const VgpuVirglBufferBinding& b : buffers) {
    p[SetShaderBufferOffset(i) - 1] = b.offset;
    p[SetShaderBufferLength(i) - 1] = b.length;
    p[SetShaderBufferResHandle(i) - 1] = b.resource;
    ++i;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_shader_images(uint32_t stage, uint32_t start_slot, ArrayView<const VgpuVirglImage> images) {
  if (check_stage(stage) != VgpuVirglStatus::Ok || images.size() > kMaxImages || start_slot > kMaxImages - images.size()) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(images.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetShaderImages, 0, SetShaderImageSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetShaderImageShaderType - 1] = stage;
  p[kSetShaderImageStartSlot - 1] = start_slot;
  uint32_t i = 0;
  for (const VgpuVirglImage& im : images) {
    // An unbound slot is all five 0 (section 11, op 35).
    const bool bound = im.resource != 0;
    p[SetShaderImageFormat(i) - 1] = bound ? im.format : 0u;
    p[SetShaderImageAccess(i) - 1] = bound ? im.access : 0u;
    p[SetShaderImageLayerOffset(i) - 1] = bound ? im.layer_offset : 0u;
    p[SetShaderImageLevelSize(i) - 1] = bound ? im.level_size : 0u;
    p[SetShaderImageResHandle(i) - 1] = im.resource;
    ++i;
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::launch_grid(const uint32_t block[3], const uint32_t grid[3], uint32_t indirect_resource,
                                             uint32_t indirect_offset) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdLaunchGrid, 0, kLaunchGridSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kLaunchBlockX - 1] = block[0];
  p[kLaunchBlockY - 1] = block[1];
  p[kLaunchBlockZ - 1] = block[2];
  p[kLaunchGridX - 1] = grid[0];
  p[kLaunchGridY - 1] = grid[1];
  p[kLaunchGridZ - 1] = grid[2];
  p[kLaunchIndirectHandle - 1] = indirect_resource;
  p[kLaunchIndirectOffset - 1] = indirect_offset;
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_atomic_buffers(uint32_t start_slot, ArrayView<const VgpuVirglBufferBinding> buffers) {
  if (buffers.size() > kMaxShaderBuffers || start_slot > kMaxShaderBuffers - buffers.size()) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(buffers.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetAtomicBuffers, 0, SetAtomicBufferSize(count), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetAtomicBufferStartSlot - 1] = start_slot;
  uint32_t i = 0;
  for (const VgpuVirglBufferBinding& b : buffers) {
    p[SetAtomicBufferOffset(i) - 1] = b.offset;
    p[SetAtomicBufferLength(i) - 1] = b.length;
    p[SetAtomicBufferResHandle(i) - 1] = b.resource;
    ++i;
  }
  return status;
}

namespace {

// Writes `text` NUL-padded into `out` from dword 0 (little-endian bytes in each dword).
void put_text(ArrayView<uint32_t> out, StringView text) {
  for (uint64_t d = 0; d < out.size(); ++d) {
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint64_t at = d * 4 + b;
      word |= (at < text.size() ? static_cast<uint32_t>(static_cast<uint8_t>(text[at])) : 0u) << (8 * b);
    }
    out[d] = word;
  }
}

}  // namespace

VgpuVirglStatus VgpuVirglStream::set_debug_flags(StringView flags) {
  // The string NUL-padded to dwords, at least the minimum size.
  if (flags.size() >= uint64_t{kCmd0MaxDwords} * 4) [[unlikely]] return VgpuVirglStatus::BadArgument;
  uint32_t dwords = static_cast<uint32_t>(flags.size() / 4 + 1);
  if (dwords < kSetDebugFlagsMinSize) dwords = kSetDebugFlagsMinSize;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetDebugFlags, 0, dwords, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  put_text(p.subview(kSetDebugFlagstringOffset - 1), flags);
  return status;
}

VgpuVirglStatus VgpuVirglStream::emit_string_marker(StringView marker) {
  if (marker.size() > uint64_t{kCmd0MaxDwords - 1} * 4) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t bytes = static_cast<uint32_t>(marker.size());
  uint32_t dwords = 1 + (bytes + 3) / 4;
  if (dwords < kSendStringMarkerMinSize) dwords = kSendStringMarkerMinSize;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdEmitStringMarker, 0, dwords, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSendStringMarkerStringSize - 1] = bytes;
  put_text(p.subview(kSendStringMarkerOffset - 1), marker);
  return status;
}

VgpuVirglStatus VgpuVirglStream::set_tweaks(uint32_t id, uint32_t value) {
  if (id >= kVirglTweakUndefined) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdSetTweaks, 0, kSetTweaksSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kSetTweaksId - 1] = id;
  p[kSetTweaksValue - 1] = value;
  return status;
}

namespace {

// The first eleven parameters shared by TRANSFER3D and COPY_TRANSFER3D (resource, level, usage, stride, layer stride, box).
bool transfer_ok(const VgpuVirglTransfer& t) {
  if (t.resource == 0 || t.box.w == 0 || t.box.h == 0 || t.box.d == 0) return false;
  // Section 11: an explicit stride only at level 0 with depth 1, never a layer stride.
  if (t.layer_stride != 0) return false;
  if (t.stride != 0 && (t.level != 0 || t.box.d != 1)) return false;
  return true;
}

void put_transfer_head(ArrayView<uint32_t> p, const VgpuVirglTransfer& t) {
  p[kResourceIwResHandle - 1] = t.resource;
  p[kResourceIwLevel - 1] = t.level;
  p[kResourceIwUsage - 1] = t.usage;
  p[kResourceIwStride - 1] = t.stride;
  p[kResourceIwLayerStride - 1] = t.layer_stride;
  p[kResourceIwX - 1] = t.box.x;
  p[kResourceIwY - 1] = t.box.y;
  p[kResourceIwZ - 1] = t.box.z;
  p[kResourceIwW - 1] = t.box.w;
  p[kResourceIwD - 2] = t.box.h;   // no H row in the companion: between W and D
  p[kResourceIwD - 1] = t.box.d;
}

}  // namespace

VgpuVirglStatus VgpuVirglStream::copy_transfer3d(const VgpuVirglTransfer& t) {
  if (!transfer_ok(t) || t.source == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  // Reading back from the host needs COPY_TRANSFER_BOTH_DIRECTIONS (section 11).
  if (!t.to_host && !caps_.has_v2(caps::kCapV2CopyTransferBothDirections)) [[unlikely]] return VgpuVirglStatus::Unsupported;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCopyTransfer3d, 0, kCopyTransfer3dSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  put_transfer_head(p, t);
  p[kCopyTransfer3dSrcResHandle - 1] = t.source;
  p[kCopyTransfer3dSrcResOffset - 1] = t.offset;
  p[kCopyTransfer3dFlags - 1] = (t.synchronized ? kCopyTransfer3dFlagsSynchronized : 0u) |
                                (t.to_host ? 0u : kCopyTransfer3dFlagsReadFromHost);
  return status;
}

VgpuVirglStatus VgpuVirglStream::queue_transfer(const VgpuVirglTransfer& t) {
  if (!ready_) [[unlikely]] return VgpuVirglStatus::NotReady;
  if (!transfer_area()) [[unlikely]] return VgpuVirglStatus::Unsupported;
  if (!transfer_ok(t)) [[unlikely]] return VgpuVirglStatus::BadArgument;
  if (transfer_dwords_ + 1 + kTransfer3dSize > kTransferAreaDwords) return VgpuVirglStatus::Full;
  finished_ = 0;
  const ArrayView<uint32_t> w = words();
  w[transfer_dwords_] = Cmd0(kCcmdTransfer3d, 0, kTransfer3dSize);
  const ArrayView<uint32_t> p = w.subview(transfer_dwords_ + 1, kTransfer3dSize);
  put_transfer_head(p, t);
  p[kTransfer3dDataOffset - 1] = t.offset;
  p[kTransfer3dDirection - 1] = t.to_host ? kTransferToHost : kTransferFromHost;
  transfer_dwords_ += 1 + kTransfer3dSize;
  ++transfers_;
  return VgpuVirglStatus::Ok;
}

VgpuVirglStatus VgpuVirglStream::pipe_resource_set_type(uint32_t resource, uint32_t format, uint32_t bind, uint32_t width, uint32_t height,
                                                        uint32_t usage, uint64_t modifier, ArrayView<const uint32_t> strides,
                                                        ArrayView<const uint32_t> offsets) {
  if (resource == 0 || strides.size() != offsets.size() || strides.size() > kResourceMaxPlanes) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const uint32_t planes = static_cast<uint32_t>(strides.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdPipeResourceSetType, 0, PipeResSetTypeSize(planes), &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kPipeResSetTypeResHandle - 1] = resource;
  p[kPipeResSetTypeFormat - 1] = format;
  p[kPipeResSetTypeBind - 1] = bind;
  p[kPipeResSetTypeWidth - 1] = width;
  p[kPipeResSetTypeHeight - 1] = height;
  p[kPipeResSetTypeUsage - 1] = usage;
  p[kPipeResSetTypeModifierLo - 1] = static_cast<uint32_t>(modifier);
  p[kPipeResSetTypeModifierHi - 1] = static_cast<uint32_t>(modifier >> 32);
  for (uint32_t i = 0; i < planes; ++i) {
    p[PipeResSetTypePlaneStride(i) - 1] = strides[i];
    p[PipeResSetTypePlaneOffset(i) - 1] = offsets[i];
  }
  return status;
}

VgpuVirglStatus VgpuVirglStream::link_shader(const uint32_t handles[6]) {
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdLinkShader, 0, kLinkShaderSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kLinkShaderVertexHandle - 1] = handles[0];
  p[kLinkShaderFragmentHandle - 1] = handles[1];
  p[kLinkShaderGeometryHandle - 1] = handles[2];
  p[kLinkShaderTessCtrlHandle - 1] = handles[3];
  p[kLinkShaderTessEvalHandle - 1] = handles[4];
  p[kLinkShaderComputeHandle - 1] = handles[5];
  return status;
}

VgpuVirglStatus VgpuVirglStream::get_pipe_resource_layout(uint32_t output, uint32_t resource) {
  if (output == 0 || resource == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdGetPipeResourceLayout, 0, kResourceLayoutSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kResourceLayoutHandleOut - 1] = output;
  p[kResourceLayoutHandleTarget - 1] = resource;
  return status;
}

bool VgpuVirglStream::pipe_resource_create(const VgpuVirglPipeResource& r, ArrayView<uint32_t> out) {
  if (out.size() != 1 + kPipeResCreateSize || r.blob_id == 0 || r.width == 0) [[unlikely]] return false;
  out[0] = Cmd0(kCcmdPipeResourceCreate, 0, kPipeResCreateSize);
  out[kPipeResCreateTarget] = r.target;
  out[kPipeResCreateFormat] = r.format;
  out[kPipeResCreateBind] = r.bind;
  out[kPipeResCreateWidth] = r.width;
  out[kPipeResCreateHeight] = r.height;
  out[kPipeResCreateDepth] = r.depth;
  out[kPipeResCreateArraySize] = r.array_size;
  out[kPipeResCreateLastLevel] = r.last_level;
  out[kPipeResCreateNrSamples] = r.nr_samples;
  out[kPipeResCreateFlags] = r.flags;
  out[kPipeResCreateBlobId] = r.blob_id;
  return true;
}

bool VgpuVirglStream::empty() const { return used_ <= kSubCtxDwords && transfers_ == 0; }

uint32_t VgpuVirglStream::command_dwords() const { return used_ > kSubCtxDwords ? used_ - kSubCtxDwords : 0; }

ArrayView<const uint32_t> VgpuVirglStream::finish(bool fence_wanted) {
  if (!ready_ || (empty() && !fence_wanted)) return {};
  const ArrayView<uint32_t> w = words();
  if (base_ != 0 && transfer_dwords_ < kTransferAreaDwords) {
    // Skip the rest of the transfer area: END_TRANSFERS covers itself and (remaining - 1) dwords.
    const uint32_t remaining = kTransferAreaDwords - transfer_dwords_;
    w[transfer_dwords_] = Cmd0(kCcmdEndTransfers, 0, remaining - 1);
    for (uint32_t i = transfer_dwords_ + 1; i < kTransferAreaDwords; ++i) w[i] = 0;
  }
  finished_ = base_ + used_;
  return w.first(finished_);
}

void VgpuVirglStream::discard() {
  if (ready_) start(current_);
}

VgpuVirglStatus VgpuVirglStream::next(VgpuContexts& contexts) {
  const uint32_t other = current_ ^ 1u;
  Buffer& b = buffers_[other];
  if (b.fence != 0 && !contexts.done(b.fence)) {
    if (contexts.wait(b.fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]] {
      ready_ = false;   // both buffers belong to unfinished submissions
      current_ = other;
      return VgpuVirglStatus::Busy;
    }
  }
  b.fence = 0;
  start(other);
  return VgpuVirglStatus::Ok;
}

uint64_t VgpuVirglStream::flush(VgpuContexts& contexts, uint32_t ctx, int32_t ring, bool fence_wanted, VgpuVirglStatus* status,
                                VgpuStatus* device_status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& device = device_status ? *device_status : local;
  device = VgpuStatus::Ok;
  if (!ready_) [[unlikely]] {
    // A buffer was still owned by the device: try to get it back before anything else.
    Buffer& b = buffers_[current_];
    if (b.fence != 0 && contexts.wait(b.fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]] {
      *status = VgpuVirglStatus::Busy;
      return 0;
    }
    b.fence = 0;
    start(current_);
  }
  const ArrayView<const uint32_t> words_done = finish(fence_wanted);
  if (words_done.empty()) {
    *status = VgpuVirglStatus::Ok;
    return 0;
  }
  const uint32_t bytes = static_cast<uint32_t>(words_done.size()) * 4;
  Buffer& b = buffers_[current_];
  const ConstByteView data = b.memory.view().first(bytes);
  uint64_t fence = 0;
  bool inline_copy = bytes <= VgpuContexts::kInlineStream;
  if (inline_copy) {
    fence = contexts.submit(ctx, data, ring, &device);
  } else {
    driver::dma_clean(data);
    const VgpuVirtqueue::Segment segment{b.memory.bus(), bytes, false};
    fence = contexts.submit_segments(ctx, ArrayView<const VgpuVirtqueue::Segment>(&segment, 1), ring, &device);
  }
  if (fence == 0) [[unlikely]] {
    finished_ = 0;   // the content stays: the caller may flush again or discard()
    *status = VgpuVirglStatus::SubmitFailed;
    return 0;
  }
  if (inline_copy) {
    start(current_);   // copied into the request slot: the storage is free
    *status = VgpuVirglStatus::Ok;
    return fence;
  }
  b.fence = fence;
  *status = next(contexts);
  return fence;
}

VgpuVirglCheck VgpuVirglStream::check(ArrayView<const uint32_t> words) {
  VgpuVirglCheck result;
  uint64_t at = 0;
  while (at < words.size()) {
    const uint32_t header = words[at];
    const uint32_t op = header & 0xffu, object = (header >> 8) & 0xffu, length = header >> 16;
    result.bad_dword = static_cast<uint32_t>(at);
    if (op >= kMaxCommands) [[unlikely]] return result;                  // rule 1
    if (length > words.size() - at - 1) [[unlikely]] return result;      // rule 2
    if (!shape_ok(op, object, length)) [[unlikely]] return result;       // rule 3 (shape)
    const uint32_t stage = stage_index(op, object);
    if (stage != 0 && words[at + stage] > kShaderCompute) [[unlikely]] return result;
    ++result.commands;
    at += 1 + uint64_t{length};
  }
  result.bad_dword = 0;
  result.ok = true;
  return result;
}

}  // namespace hardware::virtio_gpu
