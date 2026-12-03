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

// The Direct3D 12 binding model of the kernel half: root signatures (parsed from the serialized form D3D12SerializeRootSignature writes, or from the RTS0 chunk of a DXBC container), descriptor
// heaps and the descriptors in them, and resource states. The command stream ops that use them are in CommandStream.hpp; the stream runner (Adapter.cpp) lowers them, at each draw and dispatch,
// to the texture, storage buffer and constant bindings the devices have: t<n> is texture unit n, u<n> storage slot n, and b0 the push constants (the first constant buffer, read by the CPU).
#pragma once
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Dxgkrnl/DxgTypes.hpp"
#include "Kernel/Dxgkrnl/VidMm.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/SharedPointer.hpp"

namespace dxgk {

// --- Resource states (D3D12_RESOURCE_STATES) ------------------------------------------------------------------------------------------------------------------------

namespace state {
constexpr uint32_t kCommon = 0, kPresent = 0;
constexpr uint32_t kVertexAndConstantBuffer = 0x1, kIndexBuffer = 0x2, kRenderTarget = 0x4, kUnorderedAccess = 0x8, kDepthWrite = 0x10, kDepthRead = 0x20, kNonPixelShaderResource = 0x40,
                   kPixelShaderResource = 0x80, kStreamOut = 0x100, kIndirectArgument = 0x200, kCopyDest = 0x400, kCopySource = 0x800, kResolveDest = 0x1000, kResolveSource = 0x2000;
// (the video queues' states: D3D12_RESOURCE_STATE_VIDEO_DECODE_READ / _WRITE, VIDEO_PROCESS_READ / _WRITE)
constexpr uint32_t kVideoDecodeRead = 0x10000, kVideoDecodeWrite = 0x20000, kVideoProcessRead = 0x40000, kVideoProcessWrite = 0x80000;
constexpr uint32_t kVideoEncodeRead = 0x200000, kVideoEncodeWrite = 0x800000;   // (VIDEO_ENCODE_READ / _WRITE)
constexpr uint32_t kShadingRateSource = 0x1000000;   // (D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE: a variable-rate shading image a draw reads)
constexpr uint32_t kGenericRead = kVertexAndConstantBuffer | kIndexBuffer | kNonPixelShaderResource | kPixelShaderResource | kIndirectArgument | kCopySource;
constexpr uint32_t kAll = kVertexAndConstantBuffer | kIndexBuffer | kRenderTarget | kUnorderedAccess | kDepthWrite | kDepthRead | kNonPixelShaderResource | kPixelShaderResource | kStreamOut |
                          kIndirectArgument | kCopyDest | kCopySource | kResolveDest | kResolveSource | kVideoDecodeRead | kVideoDecodeWrite | kVideoProcessRead | kVideoProcessWrite |
                          kVideoEncodeRead | kVideoEncodeWrite | kShadingRateSource;
// The states that write: one of them cannot be combined with another.
constexpr uint32_t kWrite = kRenderTarget | kUnorderedAccess | kDepthWrite | kStreamOut | kCopyDest | kResolveDest | kVideoDecodeWrite | kVideoProcessWrite | kVideoEncodeWrite;
// What an allocation in the common state may be used for without a barrier (D3D12 promotes it implicitly): reads and copies.
constexpr uint32_t kPromotable = kVertexAndConstantBuffer | kIndexBuffer | kNonPixelShaderResource | kPixelShaderResource | kCopyDest | kCopySource;
}  // namespace state
constexpr uint32_t kStateMask = state::kAll;

// Whether using an allocation in `needed` (any one of the bits) is allowed while it is in `current`.
inline bool state_allows(uint32_t current, uint32_t needed) {
  if (current == state::kCommon) return (needed & ~state::kPromotable) == 0;
  return (current & needed) != 0;
}

// --- Root signatures ------------------------------------------------------------------------------------------------------------------------------------------------

enum class RootParameterType : uint8_t { Table, Constants, Cbv, Srv, Uav };
enum class RangeType : uint8_t { Srv, Uav, Cbv, Sampler };

constexpr uint32_t kMaxRootParameters = 16, kMaxTableRanges = 8, kMaxStaticSamplers = 8, kMaxRootDwords = 64, kUnboundedDescriptors = 0xFFFFFFFFu, kMaxHeapDescriptors = 4096;
constexpr uint32_t kMaxRootSignatureBytes = 4096;

struct DescriptorRange {
  RangeType type = RangeType::Srv;
  uint32_t count = 0;            // kUnboundedDescriptors: to the end of the heap
  uint32_t base_register = 0;
  uint32_t space = 0;
  uint32_t offset = 0;           // in the table, resolved (an "append" is the end of the range before)
};

struct RootParameter {
  RootParameterType type = RootParameterType::Constants;
  uint32_t visibility = 0;       // D3D12_SHADER_VISIBILITY: 0 all, 1 vertex, 2 hull, 3 domain, 4 geometry, 5 pixel
  uint32_t shader_register = 0, space = 0;
  uint32_t constant_count = 0;   // Constants: 32-bit values
  uint32_t range_count = 0;      // Table
  DescriptorRange ranges[kMaxTableRanges];
  uint32_t table_size = 0;       // Table: descriptors up to the end of the last range (kUnboundedDescriptors if the last is unbounded)
  bool sampler_table = false;    // Table: of the sampler heap
};

struct StaticSampler {
  graphics::SamplerDesc sampler;
  uint32_t shader_register = 0, space = 0, visibility = 0;
};

struct RootSignatureDesc {
  RootParameter parameters[kMaxRootParameters];
  uint32_t parameter_count = 0;
  StaticSampler samplers[kMaxStaticSamplers];
  uint32_t sampler_count = 0;
  uint32_t flags = 0;
  uint32_t dwords = 0;           // the cost in the 64 a root signature has: a table 1, constants their number, a root descriptor 2
};

// Parses a serialized root signature (version 1.0 or 1.1), or a DXBC container with an RTS0 chunk. kInvalidParameter for anything that is not one, truncated or against the rules (too many
// parameters or DWORDs, a table of both samplers and views, an unbounded range that is not the last, overlapping ranges).
NtStatus parse_root_signature(ConstByteView blob, RootSignatureDesc* out);
// A D3D12_FILTER as the sampler's filters, mip filter and reduction (the comparison and anisotropy are the caller's); false for a value that is not one (the anisotropic filters with a
// point mip filter, 0x54 .. 0x1D4, are values: AnisoFilterWithPointMipSupported).
bool d3d12_filter(uint32_t filter, graphics::SamplerDesc* s);

class RootSignatureObject {
 public:
  RootSignatureDesc desc;
};

// --- Descriptor heaps -----------------------------------------------------------------------------------------------------------------------------------------------

enum class DescriptorHeapType : uint8_t { CbvSrvUav, Sampler };
// (UavTexture, 5: an unordered access view of a texture - a storage image, graphics::kFeature2StorageImages - the u# of a shader that declares a typed view of a texture)
enum class DescriptorKind : uint8_t { None, Srv, Uav, Cbv, Sampler, UavTexture };

// What a descriptor was made to say (CreateShaderResourceView and friends): a texture (Srv), a storage buffer range (Uav), a constant buffer range (Cbv), a sampler, or a level and a run of
// layers of a kAllocStorageImage texture (UavTexture).
// The escape WriteDescriptors' kind word with this bit: six more words follow the entry - a sampler's max_anisotropy, custom_border (0 or 1) and border_rgba (bits) - graphics::SamplerDesc's
// kFeature2SamplerState state.
constexpr uint32_t kDescriptorSamplerExtras = 1u << 16;

struct DescriptorDesc {
  DescriptorKind kind = DescriptorKind::None;
  Handle allocation = 0;
  uint64_t offset = 0, size = 0;   // buffers: the range (size 0: to the end)
  graphics::SamplerDesc sampler;
  Handle alternate = 0;            // a texture's view: the image a shader that declares a 2D array reads instead of `allocation`, a 2D image (0: none)
  graphics::StorageImageView image;   // UavTexture: the level and the layers (an array's layers, a volume's slices)
  uint32_t view_format = 0;           // ... and the format of the view (a dxgk::Format; 0: the allocation's own - another for a wide one: storage_view_format)
  bool stencil = false;               // Srv of a depth buffer with a stencil plane (D24S8): the view reads the stencil (X24_TYPELESS_G8_UINT), not the depth
  // Srv of an image: the most detailed level its lookups take, in the image's levels (Direct3D 12's ResourceMinLODClamp, Direct3D 11's SetResourceMinLOD: 0 none) - the escape's
  // min_lod word of a texture's view
  float min_lod_clamp = 0.0f;
  // A view of a buffer (Srv, Uav): typed - the graphics::TexelFormat of its elements (DXGI_FORMAT's number; 0: raw or structured, the bytes) -, and an unordered access view's
  // counter (append, consume and counter views: the word at `counter_offset` of the kAllocUnorderedAccess buffer `counter`; 0: none).
  uint32_t texel_format = 0;
  Handle counter = 0;
  uint64_t counter_offset = 0;
  // A texture's view (Srv of an image; graphics::kFeature2MipmappedLayers): its levels and layers (counts of 0: to the last), the kind the shader declares. The escape carries it in the
  // offset words: the first level in bits 0-15, the count of levels 16-31, the first layer 32-47, the count of layers 48-63.
  graphics::TextureView view;
};

struct Descriptor {
  DescriptorKind kind = DescriptorKind::None;
  SharedPointer<Allocation> allocation;
  uint64_t offset = 0, size = 0;
  graphics::SamplerDesc sampler;
  graphics::StorageImageView image;   // UavTexture (its format the device's)
  uint32_t view_format = 0;           // ... the view's dxgk::Format (0: the allocation's)
  bool stencil = false;               // Srv of a depth buffer: of its stencil plane (DescriptorDesc::stencil)
  uint32_t texel_format = 0;          // a typed view of a buffer: its elements' graphics::TexelFormat (0: raw or structured)
  SharedPointer<Allocation> counter;  // an unordered access view of a buffer: its counter's buffer (none: no counter) ...
  uint64_t counter_offset = 0;        // ... and the word's offset
  graphics::TextureView view;         // Srv of an image: its levels and layers (counts of 0: to the last)
  float min_lod_clamp = 0.0f;         // ... and the level its lookups do not go below, of the image's levels (DescriptorDesc::min_lod_clamp)
  // A view that is both a 2D image and an array of them (Direct3D's Texture2DArray view of one plane of a planar texture's slices: the slice's own image, and a mirror of the
  // slices, VidMm::set_mirror): the array, read by shaders that declare one.
  SharedPointer<Allocation> alternate;
};

class DescriptorHeapObject {
 public:
  DescriptorHeapObject(allocators::IAllocator& allocator, DescriptorHeapType type) : type_(type), descriptors_(allocator), running_(allocator) {}
  DescriptorHeapType type() const { return type_; }
  uint64_t count() const { return descriptors_.count(); }
  bool resize(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
      if (!descriptors_.push_back(Descriptor{}) || !running_.push_back(Descriptor{})) [[unlikely]] return false;
    return true;
  }
  // The heap has two faces. A stream is checked, when it is queued, against the descriptors as the program has written them so far (`latest`); when it runs
  // it reads them as the work queued before it left them (`running`): a write made while streams that use the heap are still queued must not reach those
  // streams, so it goes into the latest face at once and into the running one in its turn (Adapter::queue_descriptors). With nothing queued the two are the same.
  const Descriptor& at(uint64_t index, bool running) const { return running ? running_[index] : descriptors_[index]; }
  const Descriptor& latest(uint64_t index) const { return descriptors_[index]; }
  void put(uint64_t index, const Descriptor& d) { descriptors_[index] = d, running_[index] = d; }
  void put_latest(uint64_t index, const Descriptor& d) { descriptors_[index] = d; }
  void put_running(uint64_t index, const Descriptor& d) { running_[index] = d; }
  // Descriptor writes queued behind the streams that use the heap (Adapter::queue_descriptors), and the context whose queue they are in: a stream of another
  // context that uses the heap has them run first.
  uint32_t queued_writes() const { return queued_writes_; }
  const void* write_queue() const { return write_queue_; }
  void write_queued(const void* queue) { ++queued_writes_, write_queue_ = queue; }
  void write_done() {
    if (queued_writes_ && --queued_writes_ == 0) write_queue_ = nullptr;
  }

 private:
  DescriptorHeapType type_;
  List<Descriptor> descriptors_, running_;
  uint32_t queued_writes_ = 0;
  const void* write_queue_ = nullptr;
};

}  // namespace dxgk
