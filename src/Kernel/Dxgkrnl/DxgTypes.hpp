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

// The kernel-mode half of Direct3D (what Windows calls dxgkrnl, and Mesa's gallium-nine gets from the DRM driver underneath it): the types its services use.
//
// Direct3D is two halves. The user-mode driver (a D3D9/D3D11 runtime plus a vendor UMD - nine's state tracker is the free equivalent) turns API calls into a stream of
// commands; the kernel half owns what a user process must not touch directly: the adapters, video memory and who may use which of it, the queues the commands go to, the
// order they run in, the fences between them, and the display. Everything here is named after its D3DKMT counterpart (D3DKMTCreateDevice, D3DKMTCreateAllocation,
// D3DKMTLock, D3DKMTRender, D3DKMTPresent, ...), so the system-call layer that user-mode Windows programs reach it by (win32u's NtGdiDdDDI* services) is a thin one.
//
// Where it differs from Windows, on purpose: the "miniport" below the kernel is a graphics::IGraphicsDevice (the software rasterizer, virgl, SVGA3D, Intel Gen9, ...), so the
// command stream (CommandStream.hpp) is a device-independent one the kernel validates and replays on that device, not a hardware DMA buffer; and nothing here blocks
// by itself - the scheduler runs on the calling thread (a kernel thread can drive it with Kernel::pump()).
#pragma once
#include <stdint.h>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Graphics/GraphicsTypes.hpp"

namespace dxgk {

using NtStatus = uint32_t;
using Handle = uint32_t;     // D3DKMT_HANDLE: 0 is no handle; a handle belongs to one process
using ProcessId = uint64_t;
constexpr Handle kNullHandle = 0;
constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

namespace status {
constexpr NtStatus kSuccess = 0;
constexpr NtStatus kTimeout = 0x00000102;
constexpr NtStatus kDeviceBusy = 0x80000011;
constexpr NtStatus kInvalidHandle = 0xC0000008;
constexpr NtStatus kInvalidParameter = 0xC000000D;
constexpr NtStatus kNoMemory = 0xC0000017;
constexpr NtStatus kAccessDenied = 0xC0000022;
constexpr NtStatus kBufferTooSmall = 0xC0000023;
constexpr NtStatus kNotSupported = 0xC00000BB;
constexpr NtStatus kInsufficientResources = 0xC000009A;
constexpr NtStatus kInvalidDeviceState = 0xC0000184;
constexpr NtStatus kNotFound = 0xC0000225;
constexpr NtStatus kDeviceRemoved = 0xC00002B6;
constexpr NtStatus kGraphicsNoVideoMemory = 0xC01E0100;
constexpr NtStatus kGraphicsAllocationBusy = 0xC01E0102;
constexpr NtStatus kGraphicsTryAgainLater = 0xC01E0104;
constexpr NtStatus kGraphicsAllocationInvalid = 0xC01E0106;
inline bool ok(NtStatus s) { return s == kSuccess; }
}  // namespace status

struct Luid {
  uint32_t low = 0;
  int32_t high = 0;
  bool operator==(const Luid& o) const { return low == o.low && high == o.high; }
};

// --- Allocations --------------------------------------------------------------

// The formats of an allocation (D3DDDIFORMAT, the ones the devices can draw with). The memory layout is little-endian 32-bit words: A8R8G8B8 is 0xAARRGGBB, A8B8G8R8
// is 0xAABBGGRR. The X formats ignore the alpha byte (a texture or render target of one reads as opaque).
// A16B16G16R16F and A32B32G32R32F (D3DFMT_A16B16G16R16F / A32B32G32R32F) keep four half or single floats per pixel in the order R, G, B, A, unclamped: they need the adapter's
// kFeatureFloatFormats (except as staging memory), have one mip level, and cannot be presented.
// The sRGB formats (DXGI_FORMAT_B8G8R8A8_UNORM_SRGB / R8G8B8A8_UNORM_SRGB) lay out like A8R8G8B8 / A8B8G8R8 but hold sRGB-encoded colour channels: a texture is read as the linear values they
// mean, a render target takes linear values and stores them encoded (the adapter's kFeatureSrgbFormats; not presentable). A16B16G16R16 (D3DFMT_A16B16G16R16, unorm) keeps four 16-bit
// normalised channels in the order R, G, B, A (kFeatureUnorm16Formats). A32B32G32R32Uint (DXGI_FORMAT_R32G32B32A32_UINT) keeps four unsigned integers (kFeatureIntegerFormats): a shader
// writes them as bits, a texture is read with `ld` (no filtering), the target takes no blending, and the clear colour of a pass is the four integers as float bits.
// A32B32G32R32Sint, A16B16G16R16Uint / Sint and A8B8G8R8Uint (DXGI R32G32B32A32_SINT, R16G16B16A16_UINT / SINT, R8G8B8A8_UINT) are the other integer formats (a narrow one saturates what a shader
// writes); A16B16G16R16Snorm (R16G16B16A16_SNORM) and A2B10G10R10 (R10G10B10A2_UNORM, 2 bits of alpha) need kFeatureSnormFormats.
// Like the floats, these have one mip level and cannot be presented or multisampled.
// R32Uint, R32Sint, R32Float (DXGI R32_UINT / R32_SINT / R32_FLOAT, values 25 .. 27) keep one 32-bit channel (the adapter's kFeature2SingleChannelFormats): wide formats as well, read as
// (r, 0, 0, 1); the integer ones are what the atomic operations of storage images take.
enum class Format : uint32_t { Unknown, A8R8G8B8, X8R8G8B8, A8B8G8R8, X8B8G8R8, D32Float, D24S8, A16B16G16R16F, A32B32G32R32F, A8R8G8B8Srgb, A8B8G8R8Srgb, A16B16G16R16, A32B32G32R32Uint, A32B32G32R32Sint, A16B16G16R16Uint, A16B16G16R16Sint, A8B8G8R8Uint, A16B16G16R16Snorm, A2B10G10R10,
                               Bc1, Bc2, Bc3, Bc1Srgb, Bc2Srgb, Bc3Srgb, R32Uint, R32Sint, R32Float,   // (BC1 .. BC3: block-compressed, 4 x 4 pixels a block of 8 or 16 bytes - see is_compressed)
                               // The rest of Direct3D's colour formats, numbered from 64 as graphics::Format numbers them (the same value is the same format: device_format_of). Each is what
                               // its DXGI name says, in memory as Direct3D lays it out (pixel_bytes); what a device does with each is its graphics::FormatCap bits (AdapterCaps::format_caps).
                               // R8Unorm .. B4G4R4A4Unorm have mip levels (the devices keep them in 32-bit pixels); the others up to R10G10B10A2Uint are wide (Vec4s, one level).
                               R8Unorm = 64, R8G8Unorm, A8Unorm, B5G6R5Unorm, B5G5R5A1Unorm, B4G4R4A4Unorm,
                               R8Snorm, R8Uint, R8Sint, R8G8Snorm, R8G8Uint, R8G8Sint, R8G8B8A8Snorm, R8G8B8A8Sint,
                               R16Unorm, R16Snorm, R16Uint, R16Sint, R16Float, R16G16Unorm, R16G16Snorm, R16G16Uint, R16G16Sint, R16G16Float,
                               R32G32Uint, R32G32Sint, R32G32Float, R32G32B32Uint, R32G32B32Sint, R32G32B32Float,
                               R11G11B10Float, R9G9B9E5Float, R10G10B10A2Uint,
                               Bc4Unorm, Bc4Snorm, Bc5Unorm, Bc5Snorm, Bc6hUfloat, Bc6hSfloat, Bc7Unorm, Bc7Srgb };
// The last value of the first run of formats, and the first and last of the second (a format number from user mode is one of these).
constexpr uint32_t kLastBaseFormat = static_cast<uint32_t>(Format::R32Float), kFirstExtraFormat = 64, kLastExtraFormat = static_cast<uint32_t>(Format::Bc7Srgb);
// The words the user-mode caps block keeps for the extra formats' table (KmtCaps::format_caps): what follows it sits at a fixed place.
constexpr uint32_t kCapsFormatWords = 64;
static_assert(kLastExtraFormat - kFirstExtraFormat + 1 <= kCapsFormatWords, "the caps block's format table is full");
constexpr bool is_known_format(uint32_t f) { return f <= kLastBaseFormat || (f >= kFirstExtraFormat && f <= kLastExtraFormat); }
constexpr bool is_extra(Format f) { return static_cast<uint32_t>(f) >= kFirstExtraFormat; }
constexpr bool is_packed32(Format f) { return f >= Format::R8Unorm && f <= Format::B4G4R4A4Unorm; }
constexpr bool is_extra_wide(Format f) { return f >= Format::R8Snorm && f <= Format::R10G10B10A2Uint; }
constexpr bool is_extra_compressed(Format f) { return f >= Format::Bc4Unorm && f <= Format::Bc7Srgb; }

constexpr bool is_depth(Format f) { return f == Format::D32Float || f == Format::D24S8; }
constexpr bool is_float(Format f) { return f == Format::A16B16G16R16F || f == Format::A32B32G32R32F; }
constexpr bool is_srgb(Format f) { return f == Format::A8R8G8B8Srgb || f == Format::A8B8G8R8Srgb; }
constexpr bool is_integer(Format f) {
  switch (f) {
    case Format::A32B32G32R32Uint: case Format::A32B32G32R32Sint: case Format::A16B16G16R16Uint: case Format::A16B16G16R16Sint: case Format::A8B8G8R8Uint: case Format::R32Uint: case Format::R32Sint:
    case Format::R8Uint: case Format::R8Sint: case Format::R8G8Uint: case Format::R8G8Sint: case Format::R8G8B8A8Sint: case Format::R16Uint: case Format::R16Sint: case Format::R16G16Uint:
    case Format::R16G16Sint: case Format::R32G32Uint: case Format::R32G32Sint: case Format::R32G32B32Uint: case Format::R32G32B32Sint: case Format::R10G10B10A2Uint: return true;
    default: return false;
  }
}
constexpr bool is_single_channel(Format f) { return f == Format::R32Uint || f == Format::R32Sint || f == Format::R32Float; }
constexpr bool is_signed_integer(Format f) {
  switch (f) {
    case Format::A32B32G32R32Sint: case Format::A16B16G16R16Sint: case Format::R32Sint: case Format::R8Sint: case Format::R8G8Sint: case Format::R8G8B8A8Sint:
    case Format::R16Sint: case Format::R16G16Sint: case Format::R32G32Sint: case Format::R32G32B32Sint: return true;
    default: return false;
  }
}
// Formats that are read and written as Vec4s (no 32-bit words), one level.
constexpr bool is_wide(Format f) { return is_float(f) || f == Format::A16B16G16R16 || f == Format::A16B16G16R16Snorm || f == Format::A2B10G10R10 || is_integer(f) || f == Format::R32Float || is_extra_wide(f); }
constexpr bool is_color(Format f) { return f == Format::A8R8G8B8 || f == Format::X8R8G8B8 || f == Format::A8B8G8R8 || f == Format::X8B8G8R8 || is_srgb(f) || is_wide(f) || is_packed32(f); }
constexpr bool has_alpha(Format f) { return f == Format::A8R8G8B8 || f == Format::A8B8G8R8 || is_srgb(f) || is_wide(f) || is_packed32(f); }
// Bytes of one pixel of a colour format.
// A sampler's address mode in a command stream or a descriptor: the graphics::AddressMode in the low byte and, in the word of the u direction, the graphics::BorderColor in
// bits 8-9. False for a word that is neither.
constexpr uint32_t address_word(graphics::AddressMode mode, graphics::BorderColor border = graphics::BorderColor::TransparentBlack) {
  return static_cast<uint32_t>(mode) | (static_cast<uint32_t>(border) << 8);
}
constexpr bool decode_address_word(uint32_t word, graphics::AddressMode* mode, graphics::BorderColor* border) {
  if ((word & 0xFF) > static_cast<uint32_t>(graphics::AddressMode::MirrorOnce) || (word >> 8) > static_cast<uint32_t>(graphics::BorderColor::OpaqueWhite)) return false;
  *mode = static_cast<graphics::AddressMode>(word & 0xFF);
  *border = static_cast<graphics::BorderColor>(word >> 8);
  return true;
}
// The third word of BindTexture (and a descriptor's filter word): the filter in bit 0 (graphics::Filter: 0 nearest, 1 linear - of minification and magnification, or of minification
// alone with bit 1), bit 1 a magnification filter of its own (SamplerDesc::separate_mag, kFeature2SeparateFilters) in bit 2, the reduction in bits 4-5 (graphics::SamplerReduction:
// 0 weighted, 1 minimum, 2 maximum; kFeature2SamplerReductions), bit 8 coordinates in texels (SamplerDesc::unnormalized, kFeature2UnnormalizedCoordinates). The words 0 and 1
// are the plain filters every device has. False for a word that is none of these.
constexpr uint32_t filter_word(const graphics::SamplerDesc& s) {
  return static_cast<uint32_t>(s.filter) | (s.separate_mag ? 2u | (static_cast<uint32_t>(s.mag_filter) << 2) : 0u) | (static_cast<uint32_t>(s.reduction) << 4) | (s.unnormalized ? 0x100u : 0u);
}
constexpr bool decode_filter_word(uint32_t word, graphics::SamplerDesc* s) {
  if ((word & ~0x137u) || ((word >> 4) & 3) > static_cast<uint32_t>(graphics::SamplerReduction::Maximum) || (!(word & 2u) && (word & 4u))) return false;
  s->filter = static_cast<graphics::Filter>(word & 1u);
  s->separate_mag = (word & 2u) != 0;
  s->mag_filter = s->separate_mag ? static_cast<graphics::Filter>((word >> 2) & 1u) : s->filter;
  s->reduction = static_cast<graphics::SamplerReduction>((word >> 4) & 3u);
  s->unnormalized = (word & 0x100u) != 0;
  return true;
}
// The tenth word of BindTexture (and of a lowered root binding): the sampler's comparison (graphics::CompareOp, Never .. Always, in bits 0-3: SamplerDesc::compare) and, in bit 8, that the
// unit reads the stencil plane of a depth buffer (SamplerDesc::stencil). Left out: no comparison (Never), the depth or colour. False for a word that is neither.
constexpr uint32_t texture_view_word(const graphics::SamplerDesc& s) { return static_cast<uint32_t>(s.compare) | (s.stencil ? 0x100u : 0u); }
constexpr bool decode_texture_view_word(uint32_t word, graphics::CompareOp* compare, bool* stencil) {
  if ((word & ~0x10Fu) || (word & 0xF) > static_cast<uint32_t>(graphics::CompareOp::Always)) return false;
  *compare = static_cast<graphics::CompareOp>(word & 0xF);
  *stencil = (word & 0x100u) != 0;
  return true;
}
// What a device without graphics::kFeatureAddressModes does with the other modes: the nearest of the two it has.
constexpr graphics::AddressMode base_address_mode(graphics::AddressMode mode) {
  return mode == graphics::AddressMode::Repeat || mode == graphics::AddressMode::MirrorRepeat ? graphics::AddressMode::Repeat : graphics::AddressMode::ClampToEdge;
}

// Block-compressed (BC1 = DXT1, BC2 = DXT3, BC3 = DXT5, and their sRGB forms): sampled textures only (kAllocTexture, kAllocShared), any kind, with mip levels; the backing is rows of
// 4 x 4 blocks (image_row_bytes / image_rows), and the device samples them as they are (graphics::kFeatureCompressedFormats) or gets them decoded to 8-bit pixels.
constexpr bool is_compressed(Format f) { return f == Format::Bc1 || f == Format::Bc2 || f == Format::Bc3 || f == Format::Bc1Srgb || f == Format::Bc2Srgb || f == Format::Bc3Srgb || is_extra_compressed(f); }
// The bytes of a 4 x 4 block of a block-compressed format: 8 for BC1 and BC4, 16 for the others.
constexpr uint32_t block_bytes(Format f) { return f == Format::Bc1 || f == Format::Bc1Srgb || f == Format::Bc4Unorm || f == Format::Bc4Snorm ? 8 : 16; }
constexpr uint32_t pixel_bytes(Format f);
// The bytes of one row of the backing of a level `w` pixels wide (of pixels, or of blocks), and the number of such rows of a level `h` high.
constexpr uint64_t image_row_bytes(Format f, uint32_t w) {
  return is_compressed(f) ? (uint64_t{w} + 3) / 4 * block_bytes(f) : uint64_t{w} * pixel_bytes(f);
}
constexpr uint32_t image_rows(Format f, uint32_t h) { return is_compressed(f) ? (h + 3) / 4 : h; }
constexpr uint64_t image_level_bytes(Format f, uint32_t w, uint32_t h) { return image_row_bytes(f, w) * image_rows(f, h); }
constexpr uint32_t pixel_bytes(Format f) {
  switch (f) {
    case Format::A16B16G16R16F: case Format::A16B16G16R16: case Format::A16B16G16R16Snorm: case Format::A16B16G16R16Uint: case Format::A16B16G16R16Sint: return 8;
    case Format::A32B32G32R32F: case Format::A32B32G32R32Uint: case Format::A32B32G32R32Sint: return 16;
    case Format::R8Unorm: case Format::A8Unorm: case Format::R8Snorm: case Format::R8Uint: case Format::R8Sint: return 1;
    case Format::R8G8Unorm: case Format::B5G6R5Unorm: case Format::B5G5R5A1Unorm: case Format::B4G4R4A4Unorm: case Format::R8G8Snorm: case Format::R8G8Uint: case Format::R8G8Sint:
    case Format::R16Unorm: case Format::R16Snorm: case Format::R16Uint: case Format::R16Sint: case Format::R16Float: return 2;
    case Format::R32G32Uint: case Format::R32G32Sint: case Format::R32G32Float: return 8;
    case Format::R32G32B32Uint: case Format::R32G32B32Sint: case Format::R32G32B32Float: return 12;
    default: return 4;
  }
}
// Red and blue swapped relative to the devices' logical 0xAARRGGBB.
constexpr bool is_rgba_order(Format f) { return f == Format::A8B8G8R8 || f == Format::X8B8G8R8 || f == Format::A8B8G8R8Srgb; }
// A8R8G8B8 and its sRGB twin: the layout the devices take without a conversion.
constexpr bool is_plain_bgra(Format f) { return f == Format::A8R8G8B8 || f == Format::A8R8G8B8Srgb; }

// What an allocation may be used for (D3DDDI_ALLOCATIONINFO / resource flags). A buffer is made with kAllocVertexBuffer and/or kAllocIndexBuffer (or alone, kAllocQueryResult); everything else is an
// image. kAllocStaging is memory only the CPU and copies touch (never resident on the GPU).
enum AllocationFlags : uint32_t {
  kAllocVertexBuffer = 1u << 0,
  kAllocIndexBuffer = 1u << 1,
  kAllocTexture = 1u << 2,       // sampled by shaders
  kAllocRenderTarget = 1u << 3,  // drawn into
  kAllocDepthStencil = 1u << 4,  // a depth buffer (Format D32Float or D24S8); with kAllocTexture also read by shaders (the adapter's graphics::kFeature2DepthTextures: one sample, one level; its depth, or a D24S8's
                                 // stencil - texture_view_word -, compared by SampleCmp)
  kAllocPresent = 1u << 5,       // may be put on the screen (a back buffer or the primary)
  kAllocStaging = 1u << 6,
  kAllocShared = 1u << 7,        // may be shared with other processes (Kernel::share_allocation)
  kAllocUnorderedAccess = 1u << 9,   // a buffer compute shaders read and write (BindUav; the adapter's kFeatureCompute); may also be a vertex or index buffer
  kAllocStreamOutput = 1u << 10,   // a buffer stream output is written to (of the geometry, domain or vertex shader) (SetStreamOutput; the adapter's kFeatureStreamOutput): read by locking it
  kAllocConstantBuffer = 1u << 11,   // a buffer of constants (Direct3D 12 root constant buffer views and descriptors): read by the CPU when a draw needs it; on an adapter with
                                     // graphics::kFeature3BoundConstantBuffers also a device buffer (kBufferConstant) the stream's BindConstantBuffer makes resident, never written by the GPU
  kAllocHeap = 1u << 13,             // Direct3D 12 resource heap: memory other allocations are placed in (AllocationDesc::heap / heap_offset); system memory only, never resident, no other flags but kAllocShared-free
  kAllocReserved = 1u << 14,         // Direct3D 12 reserved (tiled) buffer or texture (VidMm::create, tile_shape, AllocationDesc::tile_narrow). A buffer: with the flags of a vertex, index, storage or stream output buffer; its size a multiple of kTileBytes; no memory of its own - Kernel::update_tile_mappings maps its 64 KiB tiles to places in heaps (an unmapped tile reads as zero and drops writes).
                                     // A texture: of a colour or block-compressed format, one sample, any kind (2D, array, cube, volume), any levels; sampled (kAllocTexture), and also drawn into (kAllocRenderTarget) or a storage image - not block-compressed
                                     // - (its tiles numbered as reserved_tile_layout says)
  kAllocTrackState = 1u << 12,       // Direct3D 12 resource states: AllocationDesc::initial_state is the state; ResourceBarrier moves it and uses of the allocation check it (CommandStream.hpp). Any other flags as usual.
  kAllocQueryResult = 1u << 8,   // a buffer the results of occlusion queries are written to (CommandStream.hpp BeginQuery); system memory only, never resident, read by locking it
  // A texture shaders read and write texel by texel (Direct3D's unordered access views of textures: BindUavImage, the D3D12 descriptor DescriptorKind::UavTexture; the adapter's
  // kFeature2StorageImages): with kAllocTexture (and kAllocRenderTarget, kAllocShared), a colour format that is not sRGB or block-compressed, one sample, not a cube. An image, not a buffer.
  kAllocStorageImage = 1u << 15,
  // A multisampled render target or depth buffer (samples > 1) whose samples are all at the pixel's centre: Direct3D's centre pattern (a SampleDesc.Quality of
  // D3D11_CENTER_MULTISAMPLE_PATTERN / DXGI_CENTER_MULTISAMPLE_QUALITY_PATTERN), graphics::ImageDesc::centre_samples. The adapter's kFeature2SamplePositions.
  kAllocCentreSamples = 1u << 16,
};

constexpr uint32_t kTileTexels = 128;   // ... a reserved texture of 4-byte texels has tiles of kTileTexels x kTileTexels (so 64 KiB; the rows of a tile follow one another in the heap)
constexpr uint32_t kTileBytes = 65536;   // the size of a tile of a reserved resource
constexpr uint32_t kTileStandardSwizzle = 1u << 8;   // AllocationDesc::tile_narrow: the standard swizzle inside the tiles (its low 8 bits the NarrowLayout)
// The shape of a 64 KiB tile of a reserved texture, in its elements - texels, or the 4 x 4 blocks of a block-compressed format - of `element_bytes` each in the heaps: Direct3D's
// standard tile shapes. A 2D texture, an array or a cube (depth 1): 8 bits 256 x 256, 16 bits 256 x 128, 32 bits 128 x 128, 64 bits 128 x 64 (BC1 / BC4 blocks: 512 x 256 texels),
// 128 bits 64 x 64 (the other BC blocks: 256 x 256 texels). A volume (Texture3D): 8 bits 64 x 32 x 32, 16 bits 32 x 32 x 32, 32 bits 32 x 32 x 16, 64 bits 32 x 16 x 16 (BC1 / BC4:
// 128 x 64 x 16 texels), 128 bits 16 x 16 x 16 (the other BC: 64 x 64 x 16 texels). 0 x 0 x 0 for another size.
struct TileShape {
  uint32_t width = 0, height = 0, depth = 0;
};
constexpr TileShape tile_shape(uint32_t element_bytes, bool volume = false) {
  if (volume) {
    switch (element_bytes) {
      case 1: return {64, 32, 32};
      case 2: return {32, 32, 32};
      case 4: return {32, 32, 16};
      case 8: return {32, 16, 16};
      case 16: return {16, 16, 16};
      default: return {};
    }
  }
  switch (element_bytes) {
    case 1: return {256, 256, 1};
    case 2: return {256, 128, 1};
    case 4: return {kTileTexels, kTileTexels, 1};
    case 8: return {128, 64, 1};
    case 16: return {64, 64, 1};
    default: return {};
  }
}
// The largest width and height of a texture (Direct3D 11's 16384); an adapter whose device has smaller images says so (AdapterCaps::max_texture_dimension, at least kMinTextureDimension).
constexpr uint32_t kMaxTextureDimension = 16384, kMinTextureDimension = 4096;
constexpr uint64_t kMaxBufferBytes = 256ull * 1024 * 1024;

struct AllocationDesc {
  uint32_t flags = 0;
  Format format = Format::Unknown;   // images
  uint32_t width = 0, height = 0;    // images
  uint32_t mip_levels = 1;           // textures only; more than one needs a texture that is not a render target
  uint64_t size = 0;                 // buffers: bytes
  graphics::TextureKind kind = graphics::TextureKind::Texture2D;   // textures: more than 2D needs the adapter's kFeatureTextureKinds and one mip level; flags kAllocTexture (kAllocShared too), with
                                                                   // kAllocRenderTarget or kAllocStorageImage, or a depth buffer (kAllocDepthStencil, with kAllocTexture or not; an array or a cube) - those need kFeature2LayeredTargets
  uint32_t samples = 1;              // 2, 4 or 8 (the adapter's kFeatureMultisample and sample counts): a render target of an 8-bit colour format or a depth buffer, nothing else; it has no system-memory
                                     // backing, cannot be locked, copied, sampled or presented, and is turned into an ordinary image by the stream's ResolveRegion
  Handle heap = 0;                   // placed resource: the kAllocHeap allocation (of the same device) whose memory this allocation is, from heap_offset on; other placed allocations may overlap it
  uint64_t heap_offset = 0;          //   (a multiple of 16; a buffer or a colour image of one sample - no depth image; its backing is the heap's memory, not a copy)
  uint32_t initial_state = 0;        // kAllocTrackState: the resource state it starts in (D3d12.hpp ResourceState)
  uint32_t layers = 1;               // Texture3D: the depth; Texture2DArray: the array size (1 .. graphics::kMaxTextureLayers); TextureCube: 6 (width equals height)
  uint32_t tile_narrow = 0;          // a reserved texture: the NarrowLayout (CommandStream.hpp) of its texels in the heaps' tiles - Direct3D's R8 / R8G8 (of an A8B8G8R8 / X8B8G8R8
                                     //   image) or R16 / R16G16 (of A16B16G16R16 / A16B16G16R16Sint), which the image keeps widened; 0: the tiles hold the image's own pixels.
                                     //   With kTileStandardSwizzle: the elements of a standard level's tile are in Direct3D's 64 KiB standard swizzle (D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE), not row by row
};

struct AllocationInfo {
  AllocationDesc desc;
  uint64_t bytes = 0;      // the system-memory backing (all mip levels)
  uint32_t pitch = 0;      // bytes per row of a level (level 0)
  bool resident = false;
  bool shared = false;
};

// --- Video decoding ---------------------------------------------------------------
// A decoder of DXVA pictures (Hardware/VideoCodec/Dxva/DxvaDecoder.hpp: a program parses the stream and hands over each picture's DXVA buffers), what Direct3D 11's and 12's
// video decoders are made on. It decodes on the CPU into the planes of the output surface (the stream's DecodeFrame); the planes are 2D images in the formats a runtime keeps
// NV12 and P010 in: X8B8G8R8 / A8B8G8R8 holding (Y, 0, 0, 255) and (U, V, 0, 255) for 8 bits, A16B16G16R16 holding (Y, 0, 0, 65535) and (U, V, 0, 65535) for 10 bits (the
// samples in the top ten bits of each 16, as P010 has them). Not a device feature: any adapter has it.
struct VideoDecoderDesc {
  uint32_t profile = 0;        // hardware::DxvaProfile
  uint32_t width = 0, height = 0;
  uint32_t surfaces = 0;       // how many surface indices the pictures may name (1 .. 128)
  // The surfaces' format (hardware::DxvaSurfaceFormat): 0 NV12, 1 P010, 2 P016 - two planes as above (P016's samples 12- or 16-bit, in the top bits) - or a packed format
  // in one image (the chroma plane is kNoAllocation): 3 AYUV and 6 YUY2 in A8B8G8R8 (or X8B8G8R8) pixels, 4 Y410 in A2B10G10R10, 5 Y416 and 7 Y210 / 8 Y216 in
  // A16B16G16R16. The 4:2:2 ones (YUY2, Y210, Y216) are images of pairs of pixels: half the surface's width, rounded up.
  uint32_t surface_format = 0;
};
// What DecodeFrame writes to its status place (a D3D12_QUERY_DATA_VIDEO_DECODE_STATISTICS's first fields): `status` 0 the picture decoded, 1 decoded with a reference
// missing (D3D12_VIDEO_DECODE_STATUS_CONTINUE_WITH_ERROR), 2 not decoded (CONTINUE_SKIP_DISPLAY: the buffers were invalid or need what the decoder has not);
// `macroblocks_affected` 0 or ~0 (all).
struct VideoDecodeStatus {
  uint64_t status = 0;
  uint64_t macroblocks_affected = 0;
};
constexpr uint32_t kMaxVideoDecodeSurfaces = 128;

// --- Locking --------------------------------------------------------------------

enum LockFlags : uint32_t {
  kLockReadOnly = 1u << 0,   // the CPU will not write: the GPU copy stays valid
  kLockDoNotWait = 1u << 1,  // fail with kGraphicsAllocationBusy instead of waiting for queued work to finish
  kLockDiscard = 1u << 2,    // the old contents are not needed (nothing is read back from the GPU)
};

class CpuBacking;
struct LockResult {
  ByteView data;        // the subresource's memory (a view of the allocation's system-memory backing: valid until unlock)
  uint32_t pitch = 0;   // bytes per row
  // The block of memory `data` lies in, when it has one (an allocation of a page or more, or placed in a heap that has one), and where `data` starts in it: a
  // caller may show the block's pages to a process (retaining the block for as long as it does) instead of copying `data`.
  CpuBacking* block = nullptr;
  uint64_t block_offset = 0;
};

// --- Adapters ---------------------------------------------------------------------

struct AdapterCaps {
  uint32_t max_texture_dimension = 0;
  uint32_t max_vertex_attributes = 0;
  uint32_t max_varyings = 0;
  bool d3d_sample_order = false;   // (DeviceInfo::d3d_sample_order: the TGSI's multisampled loads take Direct3D's sample numbers as they are)
  uint32_t max_texture_units = 0;
  uint32_t max_color_targets = 0;
  uint32_t max_vertex_buffers = 0;
  uint32_t max_push_constant_bytes = 0;
  uint32_t max_vertex_stride = 0;
  bool accelerated = false;   // a GPU draws (not the CPU)
  bool stencil = false;       // the devices accept a stencil plane
  bool mipmaps = false;
  uint32_t features = 0;             // graphics::DeviceFeature bits of the device: blend state and depth comparison, texel access, system values, instancing, lines and points
  bool textures = false;             // sampled images (texture units; max_texture_units says how many pipelines may use)
  bool programmable_vertex = false;  // a vertex shader of any program (as a function, TGSI or Direct3D 9 tokens), not only the device's fixed transform
  bool programmable_pixel = false;   // the same for a pixel shader; false: the device has fixed pixel kernels (see D3d9Devices.cpp) and takes only shaders that are exactly one
  uint32_t sample_counts = 0;        // graphics::DeviceInfo::sample_counts: bit n set: allocations of n samples
  bool blend_constant = false;       // graphics::DeviceInfo::blend_constant: pipelines with the constant blend factors (PipelineDesc's blend constant)
  uint32_t device_kind = 0;          // graphics::DeviceKind: 0 software rasterizer, 1 virtual GPU, 2 GPU
  uint32_t vendor_id = 0;            // PCI vendor of the GPU behind the device (0x10005: the CPU renderer), from its name; a Vulkan driver reports it as VkPhysicalDeviceProperties::vendorID
  uint32_t device_id = 0;            // a number of the device within its vendor (what the kind of device says; the OS has no marketing ids for them)
  uint32_t features2 = 0;            // graphics::DeviceFeature2 bits: storage images (in draws), layered render targets and depth buffers, the single-channel formats
  // What allocations of each format numbered from 64 may be (graphics::FormatCap bits: VidMm::format_caps), index format - kFirstExtraFormat.
  uint32_t format_caps[kLastExtraFormat - kFirstExtraFormat + 1] = {};
  uint32_t features3 = 0;            // graphics::DeviceFeature3 bits
  uint32_t features4 = 0;            // graphics::DeviceFeature4 bits (cull distances)
  char name[64] = {};
};

enum class MemorySegmentGroup : uint32_t { Local, NonLocal };   // D3DKMT_MEMORY_SEGMENT_GROUP
struct VideoMemoryInfo {
  uint64_t budget = 0;            // what the process may use right now
  uint64_t current_usage = 0;     // resident bytes of this process
  uint64_t available_for_reservation = 0;
  uint64_t current_reservation = 0;
};

struct AdapterEntry {
  Handle handle = 0;
  Luid luid;
  uint32_t index = 0;   // adapter number
};

enum class DeviceExecState : uint32_t { Running, ErrorOutOfMemory, Hung, PageFault };   // D3DKMT_DEVICESTATE_EXECUTION
struct DeviceState {
  DeviceExecState execution = DeviceExecState::Running;
  uint32_t reset_count = 0;   // how many times a context of the device was lost
  NtStatus last_fault = 0;    // why the last one was lost
};

enum class ContextPriority : uint8_t { Low = 0, Normal = 1, High = 2 };
// D3DKMT_CLIENTHINT: what kind of work a context carries (0 none, 1 OpenGL: a virtual context whose streams are GL command streams).
enum class ClientHint : uint32_t { None = 0, OpenGL = 1 };
constexpr uint32_t kMaxGlStreamBytes = 65536;      // a GL stream's commands (src/OpenGl/GlStream.hpp kMaxStreamBytes)
constexpr uint32_t kMaxGlKeptBytes = 1048576;      // the values the library kept for it (src/OpenGl/GlClient.h GL_KEPT_BYTES)

// --- Synchronization ------------------------------------------------------------------

// A fence is a 64-bit counter that only goes up; waiting for N completes once it reaches N (the monitored fence of WDDM 2). A semaphore counts signals up to a limit; a wait
// takes one.
enum class SyncType : uint32_t { Fence, Semaphore };

// --- Shaders and pipelines (private driver escapes) ---------------------------------------

// The shaders the kernel can make from what a user-mode driver supplies. There is no shader compiler in the kernel: a shader is the built-in program of the same name
// (BuiltinShaders), the code the back end takes (TGSI text for virgl, Direct3D 9 tokens for SVGA3D), or Direct3D 9 bytecode, which the kernel decodes and interprets
// (D3d9Shader.hpp) for the devices that run native functions (the software rasterizer).
enum class ShaderKind : uint32_t { ColoredVertex, ColoredFragment, TexturedVertex, TexturedFragment, Tgsi, D3d9Tokens, D3d9Bytecode, Dxbc };

// The private system values of the DXBC this kernel takes (D3D_NAME numbers far past Direct3D's own, which end below 100): what a user-mode driver that writes DXBC for OpenGL or
// Direct3D 9 (which have them, and Direct3D 10+ has not) puts in a signature element's system value field or a dcl_*_siv declaration. Both need the adapter's kFeature3PointSize.
//  - kDxbcNamePointSize: an output (x) of a vertex, geometry or domain shader - in the output signature (OSGN / OSG5) or a dcl_output_siv - is the point's size in pixels
//    (graphics::ShaderIo::point_size: gl_PointSize, Direct3D 9's PSIZE).
//  - kDxbcNamePointCoord: a pixel shader's input declared with dcl_input_ps_siv is the fragment's place in the point (gl_PointCoord: x and y in 0 .. 1, z 0, w 0;
//    graphics::FragmentContext::point_x / point_y).
constexpr uint32_t kDxbcNamePointSize = 0x7C01;
constexpr uint32_t kDxbcNamePointCoord = 0x7C02;

struct ShaderDesc {
  ShaderKind kind = ShaderKind::ColoredVertex;
  graphics::ShaderStage stage = graphics::ShaderStage::Vertex;   // for Tgsi and D3d9Tokens
  ConstByteView code;                                            // Tgsi: the text; D3d9Tokens, D3d9Bytecode: little-endian 32-bit tokens (bytecode: the stage is the one it says)
  uint32_t constant_base = 0;   // Dxbc: where the program's constant buffers begin in the pipeline's block of constants, in 16-byte registers (D3d9Program::compile_dxbc)
  // Dxbc: the constant buffers that are bound buffers of their own (bit n: cb<n>, n below graphics::kMaxBoundConstantBuffers), set with the stream's BindConstantBuffer and not laid
  // into the block of constants (D3d9Program::compile_dxbc's bound_mask). Not 0 needs the adapter's graphics::kFeature3BoundConstantBuffers.
  uint32_t bound_constant_buffers = 0;
};
// The escape CreateShader's tagged part after the code: the bound constant buffers (ShaderDesc::bound_constant_buffers), one word; Dxbc only, at most once.
constexpr uint32_t kShaderBoundConstantsTag = 0x31424243;   // 'CBB1'

// The escape CreatePipeline's tagged parts after the constant blend colour (DxgKernel.cpp): the rasterizer state of PipelineDesc (fill mode .. logic_op, and the back faces' stencil
// reference), 16 words; the step rates of the per-instance attributes (graphics::VertexAttribute::step_rate), a word for each attribute from the first (a per-vertex
// one's 0), at most the pipeline's attribute count. Each part comes at most once, in any order.
constexpr uint32_t kPipelineRasterTag = 0x31545352;     // 'RST1'
constexpr uint32_t kPipelineRasterWords = 16;
constexpr uint32_t kPipelineStepRateTag = 0x31505453;   // 'STP1'
// ... and how the pipeline's lines are drawn (graphics::LineMode: 0 aliased, 1 alpha-antialiased, 2 quadrilateral 1.4 pixels wide, 3 quadrilateral 1.0 wide), one word.
constexpr uint32_t kPipelineLineTag = 0x314E494C;        // 'LIN1'
constexpr uint32_t kPipelineLineWords = 1;
// ... and the forced sample count (graphics::GraphicsPipelineDesc::forced_samples: 0, 1, 2, 4, 8 or 16; kFeature3ForcedSampleCount), one word.
constexpr uint32_t kPipelineForcedSamplesTag = 0x31435346;   // 'FSC1'
constexpr uint32_t kPipelineForcedSamplesWords = 1;
// ... and OpenGL's rasterizer state (PipelineDesc::provoking_last, points, separate_back_fill / back_fill_mode), 8 words: the provoking vertex (0 first, 1 last;
// kFeature3ProvokingVertexLast), sized points (0 off, 1 on), the point size, the least and the greatest point size (floats' bits: numbers, 0 <= least <= greatest <=
// graphics::kMaxPointSize, 0 <= size <= kMaxPointSize; kFeature3PointSize when sized points are on), the point sprite coordinates' origin (0 upper left, 1 lower left), the back faces'
// own fill mode (0 off, 1 on) and that fill mode (graphics::FillMode: 0 solid, 1 wireframe, 2 point; kFeature3SeparateFillModes when on, and kFeature3PolygonModes for a point fill). The front faces' fill mode is the 'RST1'
// part's, which takes 2 (FillMode::Point, kFeature3PolygonModes) as well.
constexpr uint32_t kPipelineGlRasterTag = 0x31524C47;   // 'GLR1'
constexpr uint32_t kPipelineGlRasterWords = 8;
// ... and OpenGL's polygon offset (PipelineDesc::depth_bias_modes, depth_bias_units, depth_bias_factor), 3 words: the primitive modes the offset applies to (bit 0 triangles,
// bit 1 lines, bit 2 points: glPolygonOffset), the units and the factor (floats' bits; kFeature2RasterizerState when any mode is set).
constexpr uint32_t kPipelineGlBiasTag = 0x31424C47;   // 'GLB1'
constexpr uint32_t kPipelineGlBiasWords = 3;
// The escape CreatePipeline's flags word: 1 depth test, 2 depth write, 4 alpha blend, 8 the fragment shader stands in for none (PipelineDesc::stand_in_fragment).
constexpr uint32_t kPipelineFlagStandInFragment = 8;

struct PipelineDesc {
  Handle vertex_shader = 0, fragment_shader = 0;
  Handle hull_shader = 0, domain_shader = 0;   // not 0: tessellation (both, stages Hull and Domain; needs kFeatureTessellation; the draws are PatchList topology with the hull shader's input control point count)
  Handle geometry_shader = 0;   // not 0: a geometry shader (stage Geometry) that runs between the vertex and the pixel shader; needs kFeatureGeometryShaders, and the draws must make what it takes
  Handle compute_shader = 0;   // not 0: a compute pipeline of that shader (stage Compute), and nothing else of the description is used; needs kFeatureCompute
  uint32_t vertex_stride = 0;
  uint32_t slot_strides[graphics::kMaxVertexBuffers] = {};   // the stride of vertex buffer n for n >= 1 (the attributes name their slot; slot 0's stride is vertex_stride)
  graphics::VertexAttribute attributes[graphics::kMaxVertexAttributes] = {};
  uint32_t attribute_count = 0;
  uint32_t varying_count = 0;
  uint32_t texture_count = 0;
  graphics::CullMode cull_mode = graphics::CullMode::Back;
  graphics::FrontFace front_face = graphics::FrontFace::CounterClockwise;
  bool depth_test = false, depth_write = false, alpha_blend = false;
  bool stand_in_fragment = false;   // the fragment shader is the driver's stand-in for a pipeline without a pixel shader (kPipelineFlagStandInFragment): not counted as PsInvocations
  graphics::StencilState stencil;
  graphics::BlendState blend;                                  // needs the adapter's kFeatureBlendState (caps.features)
  graphics::CompareOp depth_compare = graphics::CompareOp::LessEqual;   // ... as does any comparison but LessEqual
  // (the attributes' per_instance flag needs kFeatureInstancing)
  bool independent_blend = false;    // needs kFeatureIndependentBlend: target n (1..3) blends with target_blend[n - 1], target 0 with `blend` (see graphics::GraphicsPipelineDesc)
  graphics::BlendState target_blend[graphics::kMaxColorTargets - 1];
  bool multisample = false;          // needs kFeatureMultisample: coverage per sample in a pass of multisampled images (see graphics::GraphicsPipelineDesc::multisample)
  // Stream output (the adapter's kFeatureStreamOutput) of the last stage before the rasterizer - the geometry shader, else the domain shader, else the vertex shader: see
  // graphics::StreamOutputEntry. The entries of one buffer are all of one stream (stream 0 without a geometry shader). `rasterized_stream` is the stream that is drawn (-1: none; 0 or -1
  // without a geometry shader).
  uint32_t stream_output_count = 0;
  graphics::StreamOutputEntry stream_output[graphics::kMaxStreamOutputEntries];
  uint32_t stream_output_stride[graphics::kMaxStreamOutputBuffers] = {};
  int32_t rasterized_stream = 0;
  bool alpha_to_coverage = false;    // with multisample: the first target's alpha says how many samples a pixel's colour reaches (see graphics::GraphicsPipelineDesc::alpha_to_coverage)
  uint32_t color_target_count = 1;   // the colour outputs the pixel shader fills (SV_Target0 ..); more than one needs the adapter's kFeatureMultipleTargets, and a pass with that many targets
  bool conservative = false;         // needs kFeature2ConservativeRaster: conservative rasterization (see graphics::GraphicsPipelineDesc::conservative)
  // The rasterizer state of Direct3D 10+ (the adapter's kFeature2RasterizerState, see graphics::GraphicsPipelineDesc): fill mode, depth bias (DepthBias, SlopeScaledDepthBias, DepthBiasClamp
  // and the depth format's unit), depth clipping, and the back faces' stencil state (its compare, ops, masks and reference - Direct3D 12's OMSetFrontAndBackStencilRef -; stencil's
  // enable is both faces').
  graphics::FillMode fill_mode = graphics::FillMode::Solid;
  graphics::DepthBias depth_bias;
  bool depth_clip = true;
  bool separate_back_stencil = false;
  graphics::StencilState back_stencil;
  // A logic operation for every target in place of blending (kFeature2LogicOps). The Src1 blend factors need kFeature2DualSourceBlend and one colour target.
  bool logic_op_enable = false;
  graphics::LogicOp logic_op = graphics::LogicOp::Noop;
  graphics::LineMode line_mode = graphics::LineMode::Aliased;   // kFeature2LineModes for the others (the tagged part kPipelineLineTag)
  uint32_t forced_samples = 0;   // kFeature3ForcedSampleCount when not 0 (the tagged part kPipelineForcedSamplesTag; see graphics::GraphicsPipelineDesc::forced_samples)
  // OpenGL's rasterizer state (the tagged part kPipelineGlRasterTag; see graphics::GraphicsPipelineDesc): flat varyings from the last vertex (kFeature3ProvokingVertexLast), sized points
  // (kFeature3PointSize) and the back faces' own fill mode (kFeature3SeparateFillModes; a point fill, kFeature3PolygonModes, with kFeature2RasterizerState).
  bool provoking_last = false;
  graphics::PointState points;
  bool separate_back_fill = false;
  graphics::FillMode back_fill_mode = graphics::FillMode::Solid;
  uint8_t depth_bias_modes = 0;   // glPolygonOffset: bit 0 triangles, bit 1 lines, bit 2 points (GraphicsPipelineDesc::depth_bias_modes)
  float depth_bias_units = 0, depth_bias_factor = 0;
};

// --- Presenting -----------------------------------------------------------------------

struct PresentArgs {
  Handle source = 0;             // the back buffer (kAllocPresent unless `destination` is given)
  Handle destination = 0;        // 0: flip - the source itself is shown. Otherwise the region is copied into it and it is shown (a blit present).
  graphics::Rect2D source_rect;  // width 0: the whole source
  int32_t dest_x = 0, dest_y = 0;
};

struct DisplayModeInfo {
  uint32_t width = 0, height = 0;
};

}  // namespace dxgk
