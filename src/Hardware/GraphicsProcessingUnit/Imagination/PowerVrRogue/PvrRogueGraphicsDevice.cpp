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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueGraphicsDevice.hpp"

#if defined(PVR_ROGUE_GRAPHICS_DEVICE)

#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueControlStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePppState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreamWriter.hpp"
#include "Utility/StringView.hpp"

namespace hardware::pvr_rogue {

namespace g = graphics;
namespace ta = csb::ta;

namespace {

constexpr uint64_t kChunk = PvrRogueBuffer::kChunkBytes;
constexpr uint64_t kSegmentBytes = 2048;          // a VDM control-stream segment
constexpr uint32_t kScissorEntries = 256;         // distinct scissors of one pass
constexpr uint32_t kEotSharedRegisters = 2 * 8;   // the pixel_event program writes 8 64-bit words
constexpr uint32_t kPollWaitUs = 1000;
constexpr uint32_t kFloatZero = 0, kFloatOne = f32::kOne;
constexpr uint64_t kPdsBase = kHeaps[static_cast<uint32_t>(HeapId::PdsCodeData)].base;

uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (object == nullptr) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}
uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

// The words of a control-stream segment. Safe: a segment is 4-byte aligned memory inside one DMA piece (page aligned), owned by the arena, which
// lives until shutdown().
ArrayView<uint32_t> words_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / sizeof(uint32_t));
}

// Copies into / out of a buffer object piece by piece (pieces are kChunk bytes from offset 0), cleaning or invalidating the device's view.
[[nodiscard]] bool bo_write(const PvrRogueBuffer& bo, uint64_t offset, ConstByteView bytes) {
  if (offset > bo.size() || bytes.size() > bo.size() - offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes.size();) {
    const uint64_t at = offset + done, room = kChunk - at % kChunk, left = bytes.size() - done;
    const uint64_t n = room < left ? room : left;
    ByteView piece = bo.piece(at, n);
    if (piece.size() != n || !piece.copy_from(bytes.subview(done, n))) [[unlikely]] return false;
    driver::dma_clean(piece);
    done += n;
  }
  return true;
}
[[nodiscard]] bool bo_read(const PvrRogueBuffer& bo, uint64_t offset, ByteView out) {
  if (offset > bo.size() || out.size() > bo.size() - offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < out.size();) {
    const uint64_t at = offset + done, room = kChunk - at % kChunk, left = out.size() - done;
    const uint64_t n = room < left ? room : left;
    ByteView piece = bo.piece(at, n);
    if (piece.size() != n) [[unlikely]] return false;
    driver::dma_invalidate(piece);
    if (!out.subview(done, n).copy_from(ConstByteView(piece))) [[unlikely]] return false;
    done += n;
  }
  return true;
}

// Copies `bytes` from one buffer object to another (or within one, for ranges that do not overlap), piece by piece: the source's pieces invalidated
// (the GPU wrote them), the destination's cleaned (the GPU reads them next).
[[nodiscard]] bool bo_copy(const PvrRogueBuffer& to, uint64_t to_offset, const PvrRogueBuffer& from, uint64_t from_offset, uint64_t bytes) {
  if (to_offset > to.size() || bytes > to.size() - to_offset || from_offset > from.size() || bytes > from.size() - from_offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t s = from_offset + done, d = to_offset + done, left = bytes - done;
    const uint64_t s_room = kChunk - s % kChunk, d_room = kChunk - d % kChunk;
    uint64_t n = s_room < d_room ? s_room : d_room;
    n = n < left ? n : left;
    ByteView source = from.piece(s, n), target = to.piece(d, n);
    if (source.size() != n || target.size() != n) [[unlikely]] return false;
    driver::dma_invalidate(source);
    if (!target.copy_from(ConstByteView(source))) [[unlikely]] return false;
    driver::dma_clean(target);
    done += n;
  }
  return true;
}

// Calls f(piece, done) for the pieces of bytes [offset, offset + bytes) of a buffer object (pieces are kChunk bytes from offset 0), `done` being
// the bytes of the range before the piece; false when the range is not inside the object or f returns false.
template <class F>
[[nodiscard]] bool bo_visit(const PvrRogueBuffer& bo, uint64_t offset, uint64_t bytes, F&& f) {
  if (offset > bo.size() || bytes > bo.size() - offset) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t at = offset + done, room = kChunk - at % kChunk, left = bytes - done;
    const uint64_t n = room < left ? room : left;
    ByteView piece = bo.piece(at, n);
    if (piece.size() != n || !f(piece, done)) [[unlikely]] return false;
    done += n;
  }
  return true;
}

// The words of a PDS program as bytes at `at` of `view`.
void put_words(ByteView view, uint64_t at, ArrayView<const uint32_t> words) {
  for (uint64_t i = 0; i < words.size(); ++i) store32(view, at + i * 4, words[i]);
}

// Mesa's VDM CAM size and instances per task for a vertex of `outputs` UVS dwords with rasterisation (PowerVrRogue.md section 11 gives the field,
// not the values: status file, open gaps "Graphics device").
void vertex_cam_size(const PvrRogueDeviceInfo& info, uint32_t core_cam_size, uint32_t outputs, uint32_t* cam_size, uint32_t* max_instances) {
  const uint32_t uvs = (outputs + 1 + 4) * 4;
  const uint32_t cam = core_cam_size != 0 ? core_cam_size : 32;
  if (info.has(Feature::SimpleInternalParameterFormat) && cam < 96) {
    if (uvs < 14 * 4) {
      *cam_size = cam - 1 < 31 ? cam - 1 : 31;
      *max_instances = 16;
    } else if (uvs < 20 * 4) {
      *cam_size = 15, *max_instances = 16;
    } else if (uvs < 28 * 4) {
      *cam_size = 11, *max_instances = 12;
    } else if (uvs < 44 * 4) {
      *cam_size = 7, *max_instances = 8;
    } else if (info.has(Feature::SimpleInternalParameterFormatV2) || uvs < 64 * 4) {
      *cam_size = 7, *max_instances = 4;
    } else {
      *cam_size = 3, *max_instances = 2;
    }
    return;
  }
  // (UVS_VTX_ENTRIES is not in the device information: Mesa's default of 144, below 288, gives 16 instances)
  if (uvs <= 32 * 4) {
    *cam_size = cam - 1 < 95 ? cam - 1 : 95;
    *max_instances = 0;
  } else if (uvs <= 48 * 4) {
    *cam_size = 63, *max_instances = 16;
  } else if (uvs <= 64 * 4) {
    *cam_size = 31, *max_instances = 16;
  } else {
    *cam_size = 15, *max_instances = 16;
  }
}

constexpr char kClearProgram[] = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

// The load programs for 1..kGdColourTargets targets (a pass that keeps its colour contents, and the resume of a partial render): each
// target t is sampled through SAMP[t] (the target's own memory as a STRIDE texture, nearest, clamped) at the centre of the pixel the program
// runs for, (floor(x) + 0.5, floor(y) + 0.5) * CONST[0].xy, CONST[0] being (1 / width, 1 / height). The floor makes the texel the pixel's
// whether x_p holds the pixel's centre (Mesa's reading) or its corner.
#define PVR_LOAD_HEAD                                                                                                            \
  "FRAG\nDCL IN[0], POSITION, LINEAR\nDCL CONST[0]\nDCL TEMP[0]\nIMM[0] FLT32 { 0.5, 0.5, 0.0, 0.0 }\n"
#define PVR_LOAD_DCL(t) "DCL OUT[" #t "], COLOR[" #t "]\nDCL SAMP[" #t "]\nDCL SVIEW[" #t "], 2D, FLOAT\n"
#define PVR_LOAD_BODY                                                                                                            \
  "FLR TEMP[0].xy, IN[0].xyyy\nADD TEMP[0].xy, TEMP[0].xyyy, IMM[0].xyyy\nMUL TEMP[0].xy, TEMP[0].xyyy, CONST[0].xyyy\n"           \
  "MOV TEMP[0].zw, IMM[0].zzzz\n"
#define PVR_LOAD_TEX(t) "TEX OUT[" #t "], TEMP[0], SAMP[" #t "], 2D\n"
constexpr const char* kLoadPrograms[kGdColourTargets] = {
    PVR_LOAD_HEAD PVR_LOAD_DCL(0) PVR_LOAD_BODY PVR_LOAD_TEX(0) "END\n",
    PVR_LOAD_HEAD PVR_LOAD_DCL(0) PVR_LOAD_DCL(1) PVR_LOAD_BODY PVR_LOAD_TEX(0) PVR_LOAD_TEX(1) "END\n",
    PVR_LOAD_HEAD PVR_LOAD_DCL(0) PVR_LOAD_DCL(1) PVR_LOAD_DCL(2) PVR_LOAD_BODY PVR_LOAD_TEX(0) PVR_LOAD_TEX(1) PVR_LOAD_TEX(2) "END\n",
    PVR_LOAD_HEAD PVR_LOAD_DCL(0) PVR_LOAD_DCL(1) PVR_LOAD_DCL(2) PVR_LOAD_DCL(3) PVR_LOAD_BODY PVR_LOAD_TEX(0) PVR_LOAD_TEX(1)
        PVR_LOAD_TEX(2) PVR_LOAD_TEX(3) "END\n",
};
#undef PVR_LOAD_HEAD
#undef PVR_LOAD_DCL
#undef PVR_LOAD_BODY
#undef PVR_LOAD_TEX
static_assert(kGdColourTargets == 4, "kLoadPrograms has one text per colour-target count");

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "not a finished recording of this device";
    case GdFailure::BadPass: return "bad render pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::StateRefused: return "state refused";
    case GdFailure::TooLarge: return "too large";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::SubmitRefused: return "submit refused";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Busy: return "busy";
    case GdFailure::Unsupported: return "unsupported";
    case GdFailure::NotReady: return "not ready";
    case GdFailure::BadCopy: return "bad resolve or copy";
  }
  return "?";
}

// --- Texture state.

namespace {
// SamplerWord0's LOD clamps: 4.6 fixed point, 0 .. 959 (CLAMP MAX); NaN as 0.
uint32_t lod_clamp_bits(float lod) {
  const float scaled = lod * 64.0f;
  if (!(scaled > 0.0f)) return 0;   // (also NaN)
  if (scaled >= static_cast<float>(csb::texstate::Clamp::kMax)) return static_cast<uint32_t>(csb::texstate::Clamp::kMax);
  return static_cast<uint32_t>(scaled + 0.5f);
}
// DADJUST: 5.8 fixed point around ZERO_UINT 4095, 0 .. 8191; NaN as no bias.
uint32_t lod_bias_bits(float bias) {
  const float scaled = bias * 256.0f + static_cast<float>(csb::texstate::Dadjust::kZeroUint);
  if (!(scaled == scaled)) return static_cast<uint32_t>(csb::texstate::Dadjust::kZeroUint);
  if (scaled <= 0.0f) return 0;
  if (scaled >= static_cast<float>(csb::texstate::Dadjust::kMaxUint)) return static_cast<uint32_t>(csb::texstate::Dadjust::kMaxUint);
  return static_cast<uint32_t>(scaled + 0.5f);
}
}  // namespace

GdFailure gd_texture_state(const GdTextureImage& image, const g::SamplerDesc& sampler, ArrayView<uint32_t> words) {
  namespace ts = csb::texstate;
  if (words.size() != usc_uniform::kTextureStateWords) [[unlikely]] return GdFailure::StateRefused;
  if (image.width == 0 || image.height == 0 || image.stride_pixels < image.width || image.address % 4 != 0) [[unlikely]] return GdFailure::StateRefused;
  if (image.format != g::Format::R8G8B8A8Unorm && image.format != g::Format::B8G8R8A8Unorm) [[unlikely]] return GdFailure::Unsupported;
  auto base_mode = [](g::AddressMode m) { return m == g::AddressMode::Repeat || m == g::AddressMode::ClampToEdge; };
  const bool address_ok = base_mode(sampler.address_u) && base_mode(sampler.address_v);
  const bool one_filter = !sampler.separate_mag || sampler.mag_filter == sampler.filter;
  if (!address_ok || !one_filter || sampler.max_anisotropy > 1 || sampler.reduction != g::SamplerReduction::Weighted || sampler.unnormalized) [[unlikely]]
    return GdFailure::Unsupported;
  for (uint32_t& w : words) w = 0;
  ArrayView<uint32_t> w0 = words.subview(0, 2), w1 = words.subview(2, 2), s0 = words.subview(4, 2);
  const bool bgra = image.format == g::Format::B8G8R8A8Unorm;
  bool ok = csb::set(w0, ts::ImageWord0::textype, ts::Textype::kStride) && csb::set(w0, ts::ImageWord0::texformat, ts::Format::kU8u8u8u8);
  ok = ok && csb::set(w0, ts::ImageWord0::swiz0, bgra ? ts::Swiz::kSrcchan2 : ts::Swiz::kSrcchan0) && csb::set(w0, ts::ImageWord0::swiz1, ts::Swiz::kSrcchan1);
  ok = ok && csb::set(w0, ts::ImageWord0::swiz2, bgra ? ts::Swiz::kSrcchan0 : ts::Swiz::kSrcchan2) && csb::set(w0, ts::ImageWord0::swiz3, ts::Swiz::kSrcchan3);
  ok = ok && csb::set(w0, ts::ImageWord0::width, image.width - 1) && csb::set(w0, ts::ImageWord0::height, image.height - 1);
  ok = ok && csb::set(w1, ts::StrideImageWord1::stride, image.stride_pixels - 1) && csb::set(w1, ts::StrideImageWord1::num_mip_levels, 1) &&
       csb::set_address(w1, ts::StrideImageWord1::texaddr, image.address);
  const ts::Filter filter = sampler.filter == g::Filter::Linear ? ts::Filter::kLinear : ts::Filter::kPoint;
  auto mode = [](g::AddressMode m) { return m == g::AddressMode::Repeat ? ts::Addrmode::kRepeat : ts::Addrmode::kClampToEdge; };
  ok = ok && csb::set(s0, ts::SamplerWord0::minfilter, filter) && csb::set(s0, ts::SamplerWord0::magfilter, filter) &&
       csb::set(s0, ts::SamplerWord0::mipfilter, sampler.mip_filter == g::MipFilter::Linear ? 1u : 0u);
  ok = ok && csb::set(s0, ts::SamplerWord0::addrmode_u, mode(sampler.address_u)) && csb::set(s0, ts::SamplerWord0::addrmode_v, mode(sampler.address_v)) &&
       csb::set(s0, ts::SamplerWord0::addrmode_w, ts::Addrmode::kClampToEdge);
  ok = ok && csb::set(s0, ts::SamplerWord0::minlod, uint64_t{lod_clamp_bits(sampler.min_lod)}) &&
       csb::set(s0, ts::SamplerWord0::maxlod, uint64_t{lod_clamp_bits(sampler.max_lod)}) &&
       csb::set(s0, ts::SamplerWord0::dadjust, uint64_t{lod_bias_bits(sampler.lod_bias)});
  return ok ? GdFailure::None : GdFailure::StateRefused;
}

// --- Objects.

class PvrRogueGdBuffer final : public g::IBuffer {
 public:
  PvrRogueGdBuffer(allocators::IAllocator& allocator, PvrRogueGraphicsDevice& device, uint64_t size) : device_(device), shadow_(allocator), size_(size) {}
  [[nodiscard]] bool init() { return shadow_.put_zeros(size_); }
  uint64_t size() const override { return size_; }
  ByteView map() override {
    (void)device_.wait_idle();   // (the GPU may still read it)
    return shadow_.writable_view();
  }
  void unmap() override { (void)bo_write(*memory.bo, 0, shadow_.view()); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    ConstByteView range;
    if (!shadow_.view().try_subview(offset, size, &range)) [[unlikely]] return;
    (void)bo_write(*memory.bo, offset, range);
  }
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override {
    (void)whole;
    ByteView range;
    if (!shadow_.writable_view().try_subview(offset, bytes.size(), &range)) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    return range.copy_from(bytes) && bo_write(*memory.bo, offset, bytes);
  }
  bool read_back() override {
    if (!device_.wait_idle()) [[unlikely]] return false;
    return bo_read(*memory.bo, 0, shadow_.writable_view());
  }
  PvrRogueGdMemory memory;

 private:
  PvrRogueGraphicsDevice& device_;
  ByteBuffer shadow_;
  uint64_t size_;
};

class PvrRogueGdImage final : public g::IImage {
 public:
  PvrRogueGdImage(PvrRogueGraphicsDevice& device, const g::ImageDesc& desc)
      : device_(device), desc_(desc), stride_pixels_(static_cast<uint32_t>(align_up(desc.extent.width, kGdRowAlignPixels))) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool colour() const { return desc_.format != g::Format::D32Float; }
  bool sampled() const { return (desc_.usage & g::kImageSampled) != 0; }
  // A colour image's rows are this many pixels apart (the width rounded up to kGdRowAlignPixels): the PBE's line stride and the TPU's STRIDE.
  uint32_t stride_pixels() const { return stride_pixels_; }
  uint64_t colour_bytes() const { return uint64_t{stride_pixels_} * desc_.extent.height * 4; }
  GdTextureImage texture_image() const { return {memory.address, desc_.extent.width, desc_.extent.height, stride_pixels_, desc_.format}; }
  // 0xAARRGGBB from memory: B8G8R8A8 is that word; R8G8B8A8 has red and blue swapped.
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word & 0xFFu) << 16 | (word >> 16 & 0xFFu);
  }
  // Samples per pixel (ImageDesc::samples). A multisampled colour image keeps one pixel of memory per pixel: the PBE writes the average of the
  // samples there at the end of each tile (REG_WORD0 downscale), which resolve_image copies out. Not read or written by pixels (the interface).
  uint32_t samples() const { return desc_.samples > 1 ? desc_.samples : 1; }
  // Row by row: the rows are stride_pixels() apart, each row's pixels in the buffer object's pieces (whole pixels: rows and pieces are 4-byte aligned).
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t width = desc_.extent.width, pixels = width * desc_.extent.height;
    if (!colour() || samples() != 1 || out.size() != pixels) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    for (uint64_t y = 0; y < desc_.extent.height; ++y) {
      const uint64_t first = y * width;
      const bool ok = bo_visit(*memory.bo, y * stride_pixels_ * 4, width * 4, [&](ByteView piece, uint64_t done) {
        driver::dma_invalidate(piece);
        for (uint64_t i = 0; i < piece.size(); i += 4) out[first + (done + i) / 4] = to_argb(load32(piece, i));
        return true;
      });
      if (!ok) [[unlikely]] return false;
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t width = desc_.extent.width, count = width * desc_.extent.height;
    if (!colour() || samples() != 1 || pixels.size() != count) [[unlikely]] return false;
    if (!device_.wait_idle()) [[unlikely]] return false;
    for (uint64_t y = 0; y < desc_.extent.height; ++y) {
      const uint64_t first = y * width;
      const bool ok = bo_visit(*memory.bo, y * stride_pixels_ * 4, width * 4, [&](ByteView piece, uint64_t done) {
        for (uint64_t i = 0; i < piece.size(); i += 4) store32(piece, i, to_argb(pixels[first + (done + i) / 4]));   // (the swap is its own inverse)
        driver::dma_clean(piece);
        return true;
      });
      if (!ok) [[unlikely]] return false;
    }
    return true;
  }
  // copy_image between two colour images of one sample of this device in the same format: both keep linear rows of 4-byte pixels.
  bool copies_from(const g::IImage& source) const override;
  bool stencil() const { return desc_.stencil; }
  PvrRogueGdMemory memory;
  uint32_t zls_stride = 0;   // depth: bytes of the tile-aligned extent
  // A stencil plane (ImageDesc::stencil): one byte a pixel of the tile-aligned extent, after the depth plane (16-byte aligned).
  uint64_t stencil_offset = 0;
  uint32_t sls_stride = 0;

 private:
  PvrRogueGraphicsDevice& device_;
  g::ImageDesc desc_;
  uint32_t stride_pixels_;
};

bool PvrRogueGdImage::copies_from(const g::IImage& source) const {
  const PvrRogueGdImage* s = device_.own_image(&source);
  return s != nullptr && s != this && colour() && s->colour() && samples() == 1 && s->samples() == 1 && s->format() == desc_.format;
}

class PvrRogueGdShaderModule final : public g::IShaderModule {
 public:
  PvrRogueGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;
  bool gl_provoking = false;   // ShaderModuleDesc::tgsi_gl: a flat varying takes the primitive's last vertex

 private:
  g::ShaderStage stage_;
};

// A vertex attribute as the vertex PDS program fetches it.
struct GdAttribute {
  uint32_t location = 0, offset = 0, slot = 0, step_rate = 1;
  bool per_instance = false;
};

class PvrRogueGdPipeline final : public g::IPipeline {
 public:
  explicit PvrRogueGdPipeline(allocators::IAllocator& allocator) : vs(allocator), fs(allocator) {}
  gpu::ShaderBinary vs, fs;
  PvrRogueGdMemory code;
  uint64_t vs_offset = 0, fs_offset = 0;   // USC-heap offsets
  GdAttribute attributes[kGdVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t targets = 1;
  ta::Cullmode cull = ta::Cullmode::kNoCulling;
  bool depth_test = false, depth_write = false, depth_clip = true;
  ta::Passtype passtype = ta::Passtype::kOpaque;
  // Per attribute (in attributes[] order): the bytes of its format in the buffer, the dwords the vertex PDS program fetches.
  uint32_t attribute_bytes[kGdVertexAttributes] = {};
  uint32_t fetch_dwords[kGdVertexAttributes] = {};
  // How triangles are filled (ISPA objtype for a triangle list).
  ta::Objtype fill = ta::Objtype::kTriangle;
  g::CullMode cull_mode = g::CullMode::None;
  bool front_ccw = true;
  // The stencil test: ISPA sref and the ISPB word of the API's front and back faces.
  bool stencil = false;
  uint32_t sref_front = 0, sref_back = 0, ispb_front = 0, ispb_back = 0;
  // Depth bias: the table entry {constant, slope, clamp} as binary32 bits.
  bool bias = false;
  bool bias_point_fill = false;   // (glPolygonOffset's GL_POLYGON_OFFSET_POINT: triangles filled as points are biased too)
  uint32_t bias_entry[3] = {};
  // GraphicsPipelineDesc::multisample: on a pass of several samples its triangles cover the samples inside them; without it each pixel is
  // covered by its centre (PPP_CTRL prim_msaa).
  bool multisample = false;
  // Varyings: the iterations of the coefficient-loading program each draw builds (W first when an input is perspective-correct, then one
  // 4D iteration per fragment input; the flat ones carry FLAT_VERTEX0 and the draw sets the provoking vertex), whether flat inputs take the
  // primitive's last vertex, OUTPUT_SEL rhw_pres, the STATE_VARYING0 counts and the coefficient registers the fragment program reads.
  PdsIterator iterators[kPdsMaxIterators];
  uint32_t iterator_count = 0;
  bool flat_last = false;
  bool rhw = false;
  bool z = false;   // OUTPUT_SEL tsp_unclamped_z_pres: the fragment program reads POSITION.z
  uint32_t linear_values = 0, flat_values = 0;
  uint32_t coefficient_registers = 0;
  uint32_t texture_count = 0;   // GraphicsPipelineDesc::texture_count: units 0 .. n-1 must be bound for a draw
};

namespace {
// The varyings of a pipeline (status file, open gap "Graphics device: varyings"): each fragment input (varying slot j, coefficient sets
// 1 + 4j .. 1 + 4j + 3 of the backend's layout) is fed by the vertex output of the same semantic and index (UVS slot k at dwords 4 + 4k). The
// TSP vertex the iterations read holds W (1/w, OUTPUT_SEL rhw_pres) first when a fragment input is perspective-correct or the program reads
// POSITION.w, then the unclamped window depth (OUTPUT_SEL tsp_unclamped_z_pres) when it reads POSITION.z, then the UVS from dword 4 on (the
// position's x and y are the ISP's); an iteration names its first value in 16-bit units of that vertex. W is iterated into set 0 (for FITRP
// and POSITION.w), z into the backend's kCoefficientZ set. Null on success, else what is wrong.
const char* link_varyings(PvrRogueGdPipeline& p) {
  const uint32_t* vt = p.vs.metadata.target;
  const uint32_t* ft = p.fs.metadata.target;
  const uint32_t vs_slots = vt[usc_target::kVaryingSlots], vs_flat = vt[usc_target::kFlatSlots];
  const uint32_t fs_slots = ft[usc_target::kVaryingSlots];
  if (vs_flat > vs_slots) [[unlikely]] return "the vertex program's flat slots";
  p.iterator_count = 0;
  p.rhw = ft[usc_target::kCoefficientW] == 0;
  const uint32_t z_set = ft[usc_target::kCoefficientZ];
  p.z = z_set != 0xFFFFFFFFu;
  p.linear_values = 4 * (vs_slots - vs_flat);
  p.flat_values = 4 * vs_flat;
  p.coefficient_registers = ft[usc_target::kCoefficients];
  if (fs_slots > kGdVaryings || p.linear_values > 0xFF || p.flat_values > 0xFF) [[unlikely]] return "more varyings than the device takes";
  if (p.coefficient_registers > 4 * (2 + 4 * kGdVaryings) || (p.z && (z_set == 0 || 4 * (z_set + 1) > p.coefficient_registers))) [[unlikely]]
    return "coefficient sets past the program's";
  if (p.rhw) p.iterators[p.iterator_count++] = PdsIterator{0, 0, pds_isa::DoutiSize::k1d, pds_isa::DoutiShademodel::kGouraud, false, false, false};
  if (p.z)
    p.iterators[p.iterator_count++] = PdsIterator{z_set, p.rhw ? 2u : 0u, pds_isa::DoutiSize::k1d, pds_isa::DoutiShademodel::kGouraud, false, false, false};
  const uint32_t tsp_first = (p.rhw ? 1u : 0u) + (p.z ? 1u : 0u);   // the TSP dword of UVS dword 4
  for (uint32_t i = 0; i < p.fs.metadata.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = p.fs.metadata.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    uint32_t slot = gpu::ShaderLink::kNoLocation;
    for (uint32_t o = 0; o < p.vs.metadata.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = p.vs.metadata.outputs[o];
      if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) slot = out.location;
    }
    if (slot == gpu::ShaderLink::kNoLocation) [[unlikely]] return "a fragment input that no vertex output writes";
    if ((slot >= vs_slots - vs_flat) != in.flat || slot >= vs_slots || in.location >= fs_slots) [[unlikely]] return "a varying slot out of its run";
    const uint32_t offset = 2 * (tsp_first + 4 * slot);
    if (offset > 0xFF || p.iterator_count >= kPdsMaxIterators) [[unlikely]] return "a varying past the TSP offsets an iteration reaches";
    PdsIterator& it = p.iterators[p.iterator_count++];
    it = PdsIterator{1 + 4 * uint32_t{in.location}, offset, pds_isa::DoutiSize::k4d,
                     in.flat ? pds_isa::DoutiShademodel::kFlatVertex0 : pds_isa::DoutiShademodel::kGouraud, !in.flat, false, false};
  }
  return nullptr;
}
}  // namespace

struct PvrRogueGraphicsDevice::ClearProgram {
  explicit ClearProgram(allocators::IAllocator& allocator) : binary(allocator) {}
  gpu::ShaderBinary binary;
  PvrRogueGdMemory code;
  uint64_t usc_offset = 0;
  uint32_t targets = 0;
};

// A submit's memory: blocks of at most one piece, never crossing a piece.
struct PvrRogueGraphicsDevice::Arena {
  PvrRogueGdMemory* memory = nullptr;
  uint64_t used = 0;
  [[nodiscard]] bool alloc(uint64_t bytes, uint64_t alignment, ByteView* view, uint64_t* address) {
    if (bytes == 0 || bytes > kChunk) [[unlikely]] return false;
    uint64_t at = align_up(used, alignment);
    if (at / kChunk != (at + bytes - 1) / kChunk) at = align_up(at, kChunk);
    if (at > memory->bytes || bytes > memory->bytes - at) [[unlikely]] return false;
    *view = memory->bo->piece(at, bytes);
    if (view->size() != bytes) [[unlikely]] return false;
    view->fill(0);
    *address = memory->address + at;
    used = at + bytes;
    return true;
  }
  void clean() const {
    for (uint64_t at = 0; at < used; at += kChunk) {
      const uint64_t n = used - at < kChunk ? used - at : kChunk;
      driver::dma_clean(memory->bo->piece(at, n));
    }
  }
};

// Control-stream segments from the general arena.
class PvrRogueGraphicsDevice::Segments final : public ICsSegmentSource {
 public:
  explicit Segments(Arena* arena) : arena_(arena) {}
  bool next_segment(CsSegment* out) override {
    ByteView view;
    uint64_t address = 0;
    if (!arena_->alloc(kSegmentBytes, 128, &view, &address)) [[unlikely]] return false;
    out->words = words_of(view);
    out->gpu_address = address;
    return true;
  }

 private:
  Arena* arena_;
};

// --- The device.

PvrRogueGraphicsDevice::PvrRogueGraphicsDevice(allocators::IAllocator& allocator, PvrRogueDevice& device)
    : allocator_(allocator), device_(device), backend_(allocator), eot_code_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator), clear_programs_(allocator), vis_groups_(allocator) {}

PvrRogueGraphicsDevice::~PvrRogueGraphicsDevice() { shutdown(); }

Optional<uint64_t> PvrRogueGraphicsDevice::va_allocate(HeapId heap, uint64_t bytes) {
  const uint32_t h = static_cast<uint32_t>(heap);
  const uint64_t start = kHeaps[h].base + kGdHeapStart, size = kHeaps[h].size - kGdHeapStart;
  auto take = [&](auto& ranges) -> Optional<uint64_t> {
    if (!va_ready_[h]) {
      if (!ranges.reset(start, size)) [[unlikely]] return {};
      va_ready_[h] = true;
    }
    return ranges.allocate(bytes, kGpuPage);
  };
  switch (heap) {
    case HeapId::General: return take(va_general_);
    case HeapId::PdsCodeData: return take(va_pds_);
    case HeapId::UscCode: return take(va_usc_);
    case HeapId::Rgnhdr: return take(va_rgnhdr_);
    default: return {};   // (the device maps into no other heap)
  }
}

void PvrRogueGraphicsDevice::va_release(HeapId heap, uint64_t address) {
  switch (heap) {
    case HeapId::General: (void)va_general_.release(address); break;
    case HeapId::PdsCodeData: (void)va_pds_.release(address); break;
    case HeapId::UscCode: (void)va_usc_.release(address); break;
    case HeapId::Rgnhdr: (void)va_rgnhdr_.release(address); break;
    default: break;
  }
}

void PvrRogueGraphicsDevice::va_reset() {
  for (bool& ready : va_ready_) ready = false;
}

bool PvrRogueGraphicsDevice::map_memory(HeapId heap, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out) {
  if (bytes > kHeaps[static_cast<uint32_t>(heap)].size) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint64_t rounded = align_up(bytes == 0 ? 1 : bytes, kGpuPage);
  const Optional<uint64_t> address = va_allocate(heap, rounded);
  if (!address.has_value()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!map_memory_at(address.value(), rounded, flags, out)) [[unlikely]] {
    va_release(heap, address.value());
    return false;
  }
  out->heap = static_cast<int8_t>(heap);
  return true;
}

bool PvrRogueGraphicsDevice::map_memory_at(uint64_t address, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out) {
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(allocator_, allocator_);
  if (!bo || bo->create(bytes, flags, false) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const GpuStatus mapped = vm_->map(bo, 0, address, bytes, 0, device_.info(), device_);
  if (mapped != GpuStatus::Ok) [[unlikely]] return fail(mapped == GpuStatus::NoMemory ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  out->bo = static_cast<SharedPointer<PvrRogueBuffer>&&>(bo);
  out->address = address;
  out->bytes = bytes;
  return true;
}

void PvrRogueGraphicsDevice::unmap_memory(PvrRogueGdMemory& memory) {
  if (memory.valid() && vm_) (void)vm_->unmap(memory.address, memory.bytes, device_);
  if (memory.valid() && memory.heap >= 0) va_release(static_cast<HeapId>(memory.heap), memory.address);
  memory = PvrRogueGdMemory();
}

bool PvrRogueGraphicsDevice::initialize() {
  begin_call();
  if (ready_) return true;
  if (!device_.started() || device_.lost()) [[unlikely]] return fail(GdFailure::NotReady);
  core_.info = &device_.info();
  core_.bvnc = device_.bvnc();
  UserCoreFeatures features;
  if (!user_core_features(core_.bvnc, &features)) [[unlikely]] return fail(GdFailure::Unsupported);   // (a core the user-mode tables lack)
  vdm_cam_size_ = features.vdm_cam_size;
  degenerate_culling_ = features.vdm_degenerate_culling;
  // The sample counts of a pass (bit n: n samples): 1 and every power of two up to the core's max_multisample (the user-mode core table; the HWRT
  // data set, TE_AA, ISP_AA and PPP_MULTISAMPLECTL take 1, 2, 4 and 8).
  sample_counts_ = 0;
  for (uint32_t n = 1; n <= features.max_multisample && n <= 8; n *= 2) sample_counts_ |= 1u << n;
  pds_target_.dout_ext = false;

  vm_ = SharedPointer<PvrRogueVmContext>::make(allocator_, allocator_);
  if (!vm_ || vm_->create(device_.heap()) != GpuStatus::Ok) [[unlikely]] {
    vm_.reset();
    return fail(GdFailure::OutOfMemory);
  }
  bool ok = true;
  // The end-of-tile programs: the pixel_event PDS code in the EOT static data area, the USC EMITPIX programs for 1..4 targets.
  PdsPixelEvent event;
  event.emit_count = 8;
  PdsProgram eot;
  ok = ok && pds_build_pixel_event(pds_target_, event, &eot) == PdsStatus::Ok;
  if (!ok || eot.code_bytes() > kGdEotBytes) [[unlikely]] {
    release_all();
    return fail(GdFailure::StateRefused);
  }
  eot_data_words_ = eot.data_words;
  ok = eot_code_.put_zeros(eot.code_bytes());
  if (ok) put_words(eot_code_.writable_view(), 0, eot.code_view());
  ok = ok && map_memory_at(kPdsBase, kGpuPage, 0, &static_pds_) && bo_write(*static_pds_.bo, kGdEotOffset, eot_code_.view());
  ByteBuffer programs(allocator_), one(allocator_);
  for (uint32_t t = 1; ok && t <= kGdColourTargets; ++t) {
    ok = usc_build_end_of_tile(t, 0, one) && programs.put_zeros(align_up(programs.size(), 64) - programs.size());
    eot_usc_offsets_[t - 1] = programs.size();
    ok = ok && programs.append(one.view());
  }
  ok = ok && map_memory(HeapId::UscCode, programs.size(), 0, &eot_usc_) && bo_write(*eot_usc_.bo, 0, programs.view());
  for (uint64_t& offset : eot_usc_offsets_) offset += eot_usc_.offset_in(HeapId::UscCode);
  // The arenas.
  ok = ok && map_memory(HeapId::General, kGdGeneralArenaBytes, 0, &general_arena_) && map_memory(HeapId::PdsCodeData, kGdPdsArenaBytes, 0, &pds_arena_);
  // The visibility counters of the occlusion queries, at the start of the VIS_TEST heap (the device maps nothing else there).
  ok = ok && map_memory_at(kHeaps[static_cast<uint32_t>(HeapId::VisTest)].base, kGdVisArenaBytes, 0, &vis_arena_);
  // The free list (PM-protected: section 10).
  ok = ok && map_memory(HeapId::General, uint64_t{kGdFreeListMaxPages} * kFreeListEntryBytes, kBoPmFwProtect, &free_list_memory_);
  if (ok) {
    FreeListArgs fa;
    fa.gpu_address = free_list_memory_.address;
    fa.initial_pages = kGdFreeListInitialPages > free_list_min_pages(device_.info()) ? kGdFreeListInitialPages : free_list_min_pages(device_.info());
    fa.max_pages = kGdFreeListMaxPages;
    fa.grow_pages = kGdFreeListGrowPages;
    ok = device_.create_free_list(*vm_, fa, &free_list_) == GpuStatus::Ok || fail(GdFailure::OutOfMemory);
  }
  // The render context: its STATIC_RENDER_CONTEXT stream with every value 0 (the VDM context store / resume programs are not in the document).
  if (ok) {
    ByteBuffer state(allocator_);
    PvrRogueStreamWriter writer(streams::StreamKind::StaticRenderContext, device_.info());
    ok = writer.write(state) == GpuStatus::Ok || fail(GdFailure::StateRefused);
    ContextArgs ca;
    ca.type = ContextType::Render;
    ca.static_context_state = state.view();
    ca.vm = vm_;
    ok = ok && (device_.create_context(ca, &context_) == GpuStatus::Ok || fail(GdFailure::OutOfMemory));
  }
  if (!ok) [[unlikely]] {
    release_all();
    return fail(failure_ == GdFailure::None ? GdFailure::OutOfMemory : failure_);
  }
  ready_ = true;
  return true;
}

void PvrRogueGraphicsDevice::release_all() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) unmap_memory(buffers_.element(cursor)->memory);
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) unmap_memory(images_.element(cursor)->memory);
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) unmap_memory(pipelines_.element(cursor)->code);
  for (bool more = clear_programs_.first(&cursor); more; more = clear_programs_.next(&cursor)) unmap_memory(clear_programs_.element(cursor)->code);
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  modules_.clear();
  recorders_.clear();
  clear_programs_.clear();
  for (ClearProgram*& c : clear_) c = nullptr;
  for (ClearProgram*& c : load_) c = nullptr;
  release_hwrt();
  if (context_) (void)device_.destroy_context(context_.get());
  if (free_list_) (void)device_.destroy_free_list(free_list_.get());
  context_.reset();
  free_list_.reset();
  // The firmware cleans the objects up before their memory goes (bounded: a lost device answers at once).
  for (uint32_t i = 0; i < 1000 && device_.started() && device_.gpu_objects().pending_cleanups() != 0; ++i) device_.poll();
  unmap_memory(free_list_memory_);
  unmap_memory(general_arena_);
  unmap_memory(pds_arena_);
  unmap_memory(vis_arena_);
  vis_groups_.clear();
  pending_recording_ = nullptr;
  unmap_memory(eot_usc_);
  unmap_memory(static_pds_);
  eot_code_.clear();
  if (vm_) vm_->destroy(device_);
  vm_.reset();
  va_reset();
}

void PvrRogueGraphicsDevice::shutdown() {
  if (!ready_ && !vm_) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  ready_ = false;
  release_all();
}

g::DeviceInfo PvrRogueGraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = "PowerVR Rogue";
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = g::kFeatureInstancing | g::kFeatureMultipleTargets | g::kFeatureVertexFormats | g::kFeatureLines | g::kFeatureOcclusionQueries |
               g::kFeatureMultisample;
  d.sample_counts = sample_counts_;
  d.features2 = g::kFeature2RasterizerState;
  d.features3 = g::kFeature3PolygonModes | g::kFeature3ProvokingVertexLast;
  d.limits.stencil = true;
  d.limits.depth_bias = true;   // glPolygonOffset (GraphicsPipelineDesc::depth_bias_*): the float unit of the device's D32Float images
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColourTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  return d;
}

const PvrRogueGdImage* PvrRogueGraphicsDevice::own_image(const g::IImage* image) const { return owned(images_, image); }

uint64_t PvrRogueGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const PvrRogueGdBuffer* b = owned(buffers_, buffer);
  return b ? b->memory.address : 0;
}
uint64_t PvrRogueGraphicsDevice::gpu_address(const g::IImage* image) const {
  const PvrRogueGdImage* i = owned(images_, image);
  return i ? i->memory.address : 0;
}
bool PvrRogueGraphicsDevice::pipeline_code(const g::IPipeline* pipeline, uint64_t* vertex, uint64_t* fragment) const {
  const PvrRogueGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return false;
  *vertex = p->vs_offset;
  *fragment = p->fs_offset;
  return true;
}
uint64_t PvrRogueGraphicsDevice::eot_usc_offset(uint32_t targets) const {
  return targets >= 1 && targets <= kGdColourTargets ? eot_usc_offsets_[targets - 1] : 0;
}

bool PvrRogueGraphicsDevice::read_gpu(uint64_t address, ByteView out) {
  if (!vm_ || out.size() == 0) return false;
  SharedPointer<PvrRogueBuffer> bo;
  uint64_t offset = 0;
  if (!vm_->find(address, out.size(), &bo, &offset)) return false;
  return bo_read(*bo, offset, out);
}

bool PvrRogueGraphicsDevice::write_gpu(uint64_t address, ConstByteView bytes) {
  if (!vm_ || bytes.size() == 0) return false;
  SharedPointer<PvrRogueBuffer> bo;
  uint64_t offset = 0;
  if (!vm_->find(address, bytes.size(), &bo, &offset)) return false;
  return bo_write(*bo, offset, bytes);
}

g::IBuffer* PvrRogueGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if (size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdBuffer* buffer = buffers_.emplace(allocator_, *this, size);
  if (buffer == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  // The mapping has kGdFetchSlack bytes more than the buffer: the vertex fetch reads whole dwords from the attribute's byte address, so an
  // attribute at an unaligned address near the end reads up to 3 bytes past it, which must be mapped (the bytes are not used).
  if (size > UINT64_MAX - kGdFetchSlack || !buffer->init() || !map_memory(HeapId::General, size + kGdFetchSlack, 0, &buffer->memory)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  return buffer;
}

void PvrRogueGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  PvrRogueGdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(b->memory);
  (void)buffers_.erase(b);
}

g::IImage* PvrRogueGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  const bool colour = desc.format == g::Format::B8G8R8A8Unorm || desc.format == g::Format::R8G8B8A8Unorm;
  const bool depth = desc.format == g::Format::D32Float;
  const uint32_t usage = desc.usage;
  // Linear 2D images of one level and layer: colour images drawn into, sampled (bind_texture: TEXTYPE STRIDE) or both, and depth images drawn
  // into. Mip levels are refused: a linear image of several levels has no layout in the document (Mesa keeps them twiddled, whose order the
  // document does not define: status file "Texture memory layouts"). Several samples (kFeatureMultisample): a count of sample_counts_, at the
  // standard positions (the centre pattern needs programmable positions, which the device does not offer); not sampled.
  const uint32_t samples = desc.samples == 0 ? 1 : desc.samples;
  const bool counted = samples < 32 && (sample_counts_ >> samples & 1u) != 0 && (samples == 1 || !desc.centre_samples);
  const bool shape = desc.extent.width != 0 && desc.extent.height != 0 && desc.extent.width <= kGdMaxDimension && desc.extent.height <= kGdMaxDimension &&
                     desc.mip_levels == 1 && desc.kind == g::TextureKind::Texture2D && desc.layers == 1 && counted && (!desc.stencil || depth);
  const bool colour_use = usage == g::kImageColorAttachment || (samples == 1 && (usage == g::kImageSampled || usage == (g::kImageSampled | g::kImageColorAttachment)));
  const bool uses = colour ? colour_use : depth && usage == g::kImageDepthAttachment;
  if (!shape || !uses) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdImage* image = images_.emplace(*this, desc);
  if (image == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  // A multisampled colour image: one pixel of memory per pixel, which the PBE fills with the average of the samples (downscale) at the end of each
  // tile. A multisampled depth image lives in the tile buffer only: its passes clear it and never store it (the ZLS layout of several samples a
  // pixel is not in the document), so it needs no memory beyond one page for its mapping.
  uint64_t bytes = image->colour_bytes();
  if (depth && samples > 1) {
    bytes = kGpuPage;
  } else if (depth) {
    // The ZLS stores whole ISP tiles.
    const uint64_t tx = device_.info().value(Feature::TileSizeX, 16), ty = device_.info().value(Feature::TileSizeY, 16);
    const uint64_t pixels = align_up(desc.extent.width, tx) * align_up(desc.extent.height, ty);
    bytes = pixels * 4;
    image->zls_stride = static_cast<uint32_t>(bytes);
    if (desc.stencil) {
      image->stencil_offset = align_up(bytes, 16);
      image->sls_stride = static_cast<uint32_t>(pixels);
      bytes = image->stencil_offset + pixels;
    }
  }
  if (!map_memory(HeapId::General, bytes, 0, &image->memory)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void PvrRogueGraphicsDevice::destroy_image(g::IImage* image) {
  PvrRogueGdImage* i = owned(images_, image);
  if (i == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(i->memory);
  (void)images_.erase(i);
}

g::IShaderModule* PvrRogueGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  // A fragment program's inputs are interpolated as its TGSI declarations say (CONSTANT flat, the others perspective-correct at the pixel
  // centre): the interpolation words of kFeature3InterpolationModes (no perspective, centroid, sample) are not offered.
  if (desc.stage == g::ShaderStage::Fragment) {
    for (uint8_t word : desc.interpolation) {
      if (word != 0) [[unlikely]] {
        shader_message_ = "interpolation modes other than the TGSI declarations'";
        (void)fail(GdFailure::Unsupported);
        return nullptr;
      }
    }
  }
  PvrRogueGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module != nullptr) module->gl_provoking = desc.tgsi_gl;
  if (module == nullptr || !module->text.append(StringView(desc.tgsi).bytes())) [[unlikely]] {
    if (module) (void)modules_.erase(module);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  // Compiled once to check it (a pipeline compiles it again for its targets).
  gpu::ShaderBinary binary(allocator_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(module->text.view());
  const UscColourFormat formats[1] = {UscColourFormat::U8888};
  const gpu::ShaderError e = backend_.compile_for_targets(source, gpu::ShaderOptions(), ArrayView<const UscColourFormat>(formats, 1), binary);
  if (e != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    (void)modules_.erase(module);
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  return module;
}

void PvrRogueGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  PvrRogueGdShaderModule* m = owned(modules_, module);
  if (m != nullptr) (void)modules_.erase(m);
}

g::IPipeline* PvrRogueGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  const PvrRogueGdShaderModule* vm = owned(modules_, d.vertex_shader);
  const PvrRogueGdShaderModule* fm = owned(modules_, d.fragment_shader);
  if (vm == nullptr || fm == nullptr || vm->stage() != g::ShaderStage::Vertex || fm->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  // What the device does not offer (info()): blending (the destination
  // colour's read is not in the document), the other stages, alpha to coverage (a coverage mask the fragment program writes: ATST's state word is
  // not in the document, as for KILL), sized points, separate fill modes and the rest of the optional state.
  const bool plain = d.geometry_shader == nullptr && d.hull_shader == nullptr && d.domain_shader == nullptr && d.stream_output_count == 0 &&
                     d.varying_count <= kGdVaryings && d.texture_count <= kGdTextureUnits && !d.alpha_blend && !d.blend.enable && !d.blend.custom && !d.independent_blend &&
                     !d.alpha_to_coverage && d.forced_samples == 0 && d.clip_distances == 0 && d.cull_distances == 0 && !d.conservative && !d.logic_op_enable &&
                     d.line_mode == g::LineMode::Aliased && !d.separate_back_fill && !d.points.enable && !d.vertex_stores && !d.fragment_stores &&
                     !d.geometry_stores && !d.tessellation_stores && d.color_target_count >= 1 && d.color_target_count <= kGdColourTargets &&
                     d.attribute_count <= kGdVertexAttributes;
  if (!plain) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  PvrRogueGdPipeline* p = pipelines_.emplace(allocator_);
  if (p == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  auto refuse = [&](GdFailure why, const char* message) -> g::IPipeline* {
    if (message) shader_message_ = message;
    unmap_memory(p->code);
    (void)pipelines_.erase(p);
    (void)fail(why);
    return nullptr;
  };
  // Vertex attributes: the vertex PDS program fetches the whole dwords a format covers from the attribute's byte address (DDMAD's address has
  // no alignment shift, so offsets and strides are any byte counts: status file), and the vertex program converts them (UscVertexFormat; the
  // bytes past the format's are cut off; missing components 0, 0, 1).
  p->strides[0] = d.vertex_stride;
  for (uint32_t s = 1; s < kGdVertexBuffers; ++s) p->strides[s] = d.slot_strides[s];
  UscVertexFormat inputs[kGdVertexAttributes];
  for (UscVertexFormat& f : inputs) f = UscVertexFormat::Float4;
  uint32_t locations = 0;
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const g::VertexAttribute& a = d.attributes[i];
    const uint32_t format = static_cast<uint32_t>(a.format);
    if (format >= kUscVertexFormats || format >= g::kVertexFormatCount) [[unlikely]] return refuse(GdFailure::StateRefused, "not a vertex format");
    if (a.slot >= kGdVertexBuffers || a.location >= kGdVertexAttributes || (locations >> a.location & 1) != 0 || p->strides[a.slot] >= 65536) [[unlikely]]
      return refuse(GdFailure::StateRefused, "a vertex attribute the fetch cannot address");
    locations |= 1u << a.location;
    inputs[a.location] = static_cast<UscVertexFormat>(format);
    p->attributes[i] = {a.location, a.offset, a.slot, a.step_rate, a.per_instance};
    p->attribute_bytes[i] = usc_vertex_format_bytes(inputs[a.location]);
    p->fetch_dwords[i] = usc_vertex_format_dwords(inputs[a.location]);
  }
  // Rasterizer state (kFeature2RasterizerState): fill modes, depth bias (a float depth image: the hardware's unit is the float one, 2^(e - 23); the
  // integer unit of ISP_CTL dbias_is_int goes with integer ZLS formats, which the device's images are not), the stencil test.
  if (d.fill_mode == g::FillMode::Wireframe) p->fill = ta::Objtype::kLineFilledTriangle;
  else if (d.fill_mode == g::FillMode::Point) p->fill = ta::Objtype::kPointFilledTriangle;
  else if (d.fill_mode != g::FillMode::Solid) [[unlikely]] return refuse(GdFailure::StateRefused, "not a fill mode");
  if (d.depth_bias.enabled()) {
    const uint32_t bits[3] = {bits_of(d.depth_bias.constant), bits_of(d.depth_bias.slope), bits_of(d.depth_bias.clamp)};
    for (uint32_t b : bits)
      if ((b >> 23 & 0xFF) == 0xFF) [[unlikely]] return refuse(GdFailure::StateRefused, "a depth bias that is not finite");
    if (d.depth_bias.unorm_bits != 0) [[unlikely]] return refuse(GdFailure::Unsupported, "a normalised depth bias unit on a float depth image");
    p->bias = true;
    for (uint32_t k = 0; k < 3; ++k) p->bias_entry[k] = bits[k];
  } else if (d.depth_bias_modes != 0) {
    // glPolygonOffset (DeviceLimits::depth_bias): the triangles drawn in a fill mode depth_bias_modes names (bit 0 filled, 1 as lines, 2 as
    // points) are moved by slope times their depth slope plus units times the depth image's smallest step, unclamped. The images are
    // D32Float, whose step is the hardware's float unit 2^(e - 23) (as for DepthBias with unorm_bits 0), so the entry is {units, slope, 0}.
    // Line and point primitives are not biased (OpenGL's polygon offset). (A DepthBias that is enabled takes precedence, as on the other
    // devices: one pipeline carries one of the two.)
    if ((d.depth_bias_modes & ~7u) != 0) [[unlikely]] return refuse(GdFailure::StateRefused, "a depth-bias mode that is not fill, line or point");
    const uint32_t bits[2] = {bits_of(d.depth_bias_units), bits_of(d.depth_bias_slope)};
    for (uint32_t b : bits)
      if ((b >> 23 & 0xFF) == 0xFF) [[unlikely]] return refuse(GdFailure::StateRefused, "a depth bias that is not finite");
    const uint32_t mode = d.fill_mode == g::FillMode::Wireframe ? 2u : d.fill_mode == g::FillMode::Point ? 4u : 1u;
    if ((d.depth_bias_modes & mode) != 0 && (d.depth_bias_units != 0.0f || d.depth_bias_slope != 0.0f)) {
      p->bias = true;
      p->bias_point_fill = mode == 4u;
      p->bias_entry[0] = bits[0];
      p->bias_entry[1] = bits[1];
      p->bias_entry[2] = 0;
    }
  }
  if (d.stencil.enable) {
    const g::StencilState& front = d.stencil;
    const g::StencilState& back = d.separate_back_stencil ? d.back_stencil : d.stencil;
    auto ispb = [&](const g::StencilState& st, uint32_t* out) {
      uint32_t w[1] = {};
      ArrayView<uint32_t> v(w, 1);
      const uint32_t ops[3] = {static_cast<uint32_t>(st.fail_op), static_cast<uint32_t>(st.depth_fail_op), static_cast<uint32_t>(st.pass_op)};
      // StencilOp and ISPB_STENCILOP, CompareOp and CMPMODE are numbered alike (Keep .. DecrementWrap, Never .. Always).
      for (uint32_t op : ops)
        if (op > static_cast<uint32_t>(ta::IspbStencilop::kDecrement)) return false;
      if (static_cast<uint32_t>(st.compare) > static_cast<uint32_t>(ta::Cmpmode::kAlways)) return false;
      bool ok = csb::set(v, ta::StateIspb::scmpmode, static_cast<uint32_t>(st.compare)) && csb::set(v, ta::StateIspb::sop1, ops[0]) &&
                csb::set(v, ta::StateIspb::sop2, ops[1]) && csb::set(v, ta::StateIspb::sop3, ops[2]) &&
                csb::set(v, ta::StateIspb::scmpmask, st.compare_mask) && csb::set(v, ta::StateIspb::swmask, st.write_mask);
      *out = w[0];
      return ok;
    };
    if (!ispb(front, &p->ispb_front) || !ispb(back, &p->ispb_back)) [[unlikely]] return refuse(GdFailure::StateRefused, "a stencil state");
    p->stencil = true;
    p->sref_front = front.reference;
    p->sref_back = back.reference;
  }
  p->attribute_count = d.attribute_count;
  p->targets = d.color_target_count;
  // Compile both programs.
  gpu::ShaderSource vsrc, fsrc;
  vsrc.stage = gpu::ShaderBackendStage::Vertex;
  vsrc.text = StringView(vm->text.view());
  fsrc.stage = gpu::ShaderBackendStage::Fragment;
  fsrc.text = StringView(fm->text.view());
  gpu::ShaderOptions fo;
  fo.color_targets = p->targets;
  UscColourFormat formats[kGdColourTargets];
  for (UscColourFormat& f : formats) f = UscColourFormat::U8888;
  // The fragment program first: the vertex program lays out the outputs its flat inputs read after the others (STATE_VARYING0's f32_linear
  // values come before its f32_flat ones).
  if (backend_.compile_for_targets(fsrc, fo, ArrayView<const UscColourFormat>(formats, p->targets), p->fs) != gpu::ShaderError::None) [[unlikely]]
    return refuse(GdFailure::StateRefused, p->fs.message);
  gpu::ShaderLink flat[gpu::ShaderMetadata::kMaxInputs];
  uint32_t flat_count = 0;
  for (uint32_t i = 0; i < p->fs.metadata.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = p->fs.metadata.inputs[i];
    if (in.location != gpu::ShaderLink::kNoLocation && in.flat) flat[flat_count++] = in;
  }
  // The vertex program with its inputs' formats, and a point size of one pixel (points are one pixel: PointState off) in the UVS, as Mesa gives
  // every vertex program one (OUTPUT_SEL psprite_size_pres).
  if (backend_.compile_vertex(vsrc, gpu::ShaderOptions(), ArrayView<const UscVertexFormat>(inputs, kGdVertexAttributes), p->vs, true, kFloatOne,
                              ArrayView<const gpu::ShaderLink>(flat, flat_count)) != gpu::ShaderError::None) [[unlikely]]
    return refuse(GdFailure::StateRefused, p->vs.message);
  const uint32_t* vt = p->vs.metadata.target;
  const uint32_t* ft = p->fs.metadata.target;
  if (const char* why = link_varyings(*p)) [[unlikely]] return refuse(GdFailure::StateRefused, why);
  p->flat_last = d.provoking_last || fm->gl_provoking;
  // Textures: the fragment program samples units 0 .. texture_count - 1 (SAMP[i] is unit i), each declared 2D (the device's images are 2D: the
  // other kinds, kFeatureTextureKinds, are not offered); a vertex program samples none (the interface's units are the fragment program's).
  p->texture_count = d.texture_count;
  const uint32_t units = d.texture_count >= 32 ? ~0u : (1u << d.texture_count) - 1;
  if (vt[usc_target::kTextureCount] != 0 || p->vs.metadata.samplers_used != 0) [[unlikely]] return refuse(GdFailure::Unsupported, "textures in a vertex program");
  if ((p->fs.metadata.samplers_used & ~units) != 0) [[unlikely]] return refuse(GdFailure::StateRefused, "a SAMP past the pipeline's texture_count");
  if ((p->fs.metadata.samplers_used & ~ft[usc_target::kTextureTargets2D]) != 0) [[unlikely]]
    return refuse(GdFailure::Unsupported, "a texture kind other than 2D");
  const gpu::ShaderBinary* binaries[2] = {&p->vs, &p->fs};
  for (const gpu::ShaderBinary* b : binaries) {
    for (const gpu::ShaderUniform& u : b->uniforms) {
      if (u.kind == gpu::ShaderUniform::Kind::Constant && uint32_t{u.index} * 16 >= kGdPushConstantBytes) [[unlikely]]
        return refuse(GdFailure::StateRefused, "a uniform outside the push constants");
      if (u.kind == gpu::ShaderUniform::Kind::Target && (b == &p->vs || usc_uniform::texture_word_sampler(u.bits) >= d.texture_count)) [[unlikely]]
        return refuse(GdFailure::StateRefused, "a texture word of a unit the pipeline does not sample");
    }
  }
  for (uint32_t t = 0; t < p->targets; ++t)
    if ((ft[usc_target::kPixelOutputBases] >> (4 * t) & 0xF) != t) [[unlikely]] return refuse(GdFailure::StateRefused, "pixel outputs out of order");
  // Every input the vertex program fetches is fed by an attribute.
  for (uint32_t used = p->vs.metadata.attributes_used; used != 0; used &= used - 1) {
    const uint32_t location = static_cast<uint32_t>(__builtin_ctz(used));
    bool fed = false;
    for (uint32_t i = 0; i < p->attribute_count; ++i) fed |= p->attributes[i].location == location;
    if (!fed || 4 * location + 4 > vt[usc_target::kVertexInputs]) [[unlikely]] return refuse(GdFailure::StateRefused, "a vertex input without an attribute");
  }
  if (vt[usc_target::kPointSizeOffset] != vt[usc_target::kVertexOutputs] - 1) [[unlikely]] return refuse(GdFailure::StateRefused, "the point size's place");
  // A program that writes its depth is drawn as DEPTH_FEEDBACK (the ISP waits for the depth it feeds back, also for a discard); one that discards as
  // PUNCH_THROUGH.
  p->passtype = ft[usc_target::kDepthFeedback] != 0 ? ta::Passtype::kDepthFeedback : p->fs.metadata.discards ? ta::Passtype::kPunchThrough : ta::Passtype::kOpaque;
  p->multisample = d.multisample;
  p->depth_test = d.depth_test;
  p->depth_write = d.depth_write;
  p->depth_clip = d.depth_clip;
  // Mesa's table: cull CW when (front is CCW) XOR (cull front), else CCW.
  p->cull_mode = d.cull_mode;
  p->front_ccw = d.front_face == g::FrontFace::CounterClockwise;
  if (d.cull_mode != g::CullMode::None) {
    const bool ccw = d.front_face == g::FrontFace::CounterClockwise, front = d.cull_mode == g::CullMode::Front;
    p->cull = ccw != front ? ta::Cullmode::kCullCw : ta::Cullmode::kCullCcw;
  }
  // The code: the vertex program, then the fragment program.
  const uint64_t fs_at = align_up(p->vs.code.size(), p->fs.metadata.code_alignment > 64 ? p->fs.metadata.code_alignment : 64);
  ByteBuffer code(allocator_);
  bool ok = code.append(p->vs.code.view()) && code.put_zeros(fs_at - code.size()) && code.append(p->fs.code.view());
  if (!ok || !map_memory(HeapId::UscCode, code.size(), 0, &p->code) || !bo_write(*p->code.bo, 0, code.view())) [[unlikely]]
    return refuse(GdFailure::OutOfMemory, nullptr);
  p->vs_offset = p->code.offset_in(HeapId::UscCode);
  p->fs_offset = p->vs_offset + fs_at;
  return p;
}

void PvrRogueGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  PvrRogueGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return;
  if (pending_queue_ != nullptr) (void)wait_idle();
  unmap_memory(p->code);
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* PvrRogueGraphicsDevice::create_command_buffer() {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(GdFailure::NotReady);
    return nullptr;
  }
  PvrRogueGdCommands* commands = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (commands == nullptr) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  return commands;
}

void PvrRogueGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  PvrRogueGdCommands* c = owned(recorders_, commands);
  if (c == nullptr) return;
  if (pending_commands_ == c) (void)wait_idle();
  (void)recorders_.erase(c);
}

bool PvrRogueGraphicsDevice::clear_program(uint32_t targets, const ClearProgram** out, bool load) {
  if (targets == 0 || targets > kGdColourTargets) [[unlikely]] return fail(GdFailure::StateRefused);
  ClearProgram*& cached = load ? load_[targets - 1] : clear_[targets - 1];
  if (cached != nullptr) {
    *out = cached;
    return true;
  }
  ClearProgram* c = clear_programs_.emplace(allocator_);
  if (c == nullptr) [[unlikely]] return fail(GdFailure::OutOfMemory);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(load ? kLoadPrograms[targets - 1] : kClearProgram);
  gpu::ShaderOptions options;
  options.color_targets = targets;
  UscColourFormat formats[kGdColourTargets];
  for (UscColourFormat& f : formats) f = UscColourFormat::U8888;
  bool ok = backend_.compile_for_targets(source, options, ArrayView<const UscColourFormat>(formats, targets), c->binary) == gpu::ShaderError::None;
  // (the clear program's words go into the upload program's data; the load program's are DMAed from the general arena)
  ok = ok && (load || c->binary.uniforms.count() <= kPdsMaxUploadEntries);
  ok = ok && (!load || c->binary.metadata.target[usc_target::kTextureCount] == targets);
  for (uint32_t t = 0; ok && t < targets; ++t) ok = (c->binary.metadata.target[usc_target::kPixelOutputBases] >> (4 * t) & 0xF) == t;
  if (!ok) [[unlikely]] {
    (void)clear_programs_.erase(c);
    return fail(GdFailure::StateRefused);
  }
  if (!map_memory(HeapId::UscCode, c->binary.code.size(), 0, &c->code) || !bo_write(*c->code.bo, 0, c->binary.code.view())) [[unlikely]] {
    unmap_memory(c->code);
    (void)clear_programs_.erase(c);
    return fail(GdFailure::OutOfMemory);
  }
  c->usc_offset = c->code.offset_in(HeapId::UscCode);
  c->targets = targets;
  cached = c;
  *out = c;
  return true;
}

bool PvrRogueGraphicsDevice::background_binary(bool load, uint32_t targets, const gpu::ShaderBinary** binary, uint64_t* usc_offset) const {
  if (targets == 0 || targets > kGdColourTargets) [[unlikely]] return false;
  const ClearProgram* c = load ? load_[targets - 1] : clear_[targets - 1];
  if (c == nullptr) return false;
  *binary = &c->binary;
  *usc_offset = c->usc_offset;
  return true;
}

void PvrRogueGraphicsDevice::release_hwrt() {
  if (hwrt_) (void)device_.destroy_hwrt(hwrt_.get());
  hwrt_.reset();
  for (PvrRogueGdMemory& m : hwrt_memory_) unmap_memory(m);
  hwrt_width_ = hwrt_height_ = hwrt_samples_ = 0;
  hwrt_region_header_stride_ = 0;
}

bool PvrRogueGraphicsDevice::make_hwrt(uint32_t width, uint32_t height, uint32_t samples) {
  if (hwrt_ && hwrt_width_ == width && hwrt_height_ == height && hwrt_samples_ == samples) return true;
  release_hwrt();
  RtSizingArgs a;
  a.width = width;
  a.height = height;
  a.samples = samples;
  a.layers = 1;
  a.free_list_pages = kGdFreeListMaxPages;
  a.ern42307 = user_mode_enhancement(core_.bvnc, 42307);
  RtSizing s;
  if (!rt_sizing(device_.info(), a, &s)) [[unlikely]] return fail(GdFailure::StateRefused);
  const HeapId rgn = device_.info().has(Quirk::Brn63142) ? HeapId::Rgnhdr : HeapId::General;
  bool ok = map_memory(HeapId::General, s.vheap_rtc_bytes, 0, &hwrt_memory_[0]) && map_memory(HeapId::General, s.tpc_buffer_bytes, 0, &hwrt_memory_[1]);
  for (uint32_t i = 0; ok && i < PvrRogueHwrtSet::kRtData; ++i) {
    ok = map_memory(HeapId::General, s.mlist_bytes, 0, &hwrt_memory_[2 + 3 * i]) && map_memory(HeapId::General, s.macrotile_array_bytes, 0, &hwrt_memory_[3 + 3 * i]) &&
         map_memory(rgn, s.region_header_bytes, 0, &hwrt_memory_[4 + 3 * i]);
  }
  if (!ok) [[unlikely]] {
    release_hwrt();
    return false;
  }
  HwrtArgs h;
  h.geom.tpc_dev_addr = hwrt_memory_[1].address;
  h.geom.tpc_size = static_cast<uint32_t>(s.tpc_size);
  h.geom.tpc_stride = s.tpc_stride;
  h.geom.vheap_table_dev_addr = hwrt_memory_[0].address;
  h.geom.rtc_dev_addr = s.rtc_bytes != 0 ? hwrt_memory_[0].address + s.rtc_offset : 0;
  for (uint32_t i = 0; i < PvrRogueHwrtSet::kRtData; ++i) {
    h.rt[i].pm_mlist_dev_addr = hwrt_memory_[2 + 3 * i].address;
    h.rt[i].macrotile_array_dev_addr = hwrt_memory_[3 + 3 * i].address;
    h.rt[i].region_header_dev_addr = hwrt_memory_[4 + 3 * i].address;
  }
  h.free_lists[0] = free_list_;
  h.layout = {width, height, samples, 1};
  h.isp_merge_lower_x = s.isp_merge_lower_x;
  h.isp_merge_lower_y = s.isp_merge_lower_y;
  h.isp_merge_scale_x = s.isp_merge_scale_x;
  h.isp_merge_scale_y = s.isp_merge_scale_y;
  h.isp_merge_upper_x = s.isp_merge_upper_x;
  h.isp_merge_upper_y = s.isp_merge_upper_y;
  h.region_header_size = s.rgn_header_size;
  if (device_.create_hwrt(h, &hwrt_) != GpuStatus::Ok) [[unlikely]] {
    release_hwrt();
    return fail(GdFailure::OutOfMemory);
  }
  hwrt_width_ = width;
  hwrt_height_ = height;
  hwrt_samples_ = samples;
  hwrt_region_header_stride_ = s.region_header_stride;
  return true;
}

// --- Encoding.

// A texture unit as bound (bind_texture): the image and the eight state words the fragment program's shared registers get.
struct GdBoundTexture {
  const PvrRogueGdImage* image = nullptr;
  uint32_t words[usc_uniform::kTextureStateWords] = {};
};

// What the draws of a pass see (the bound state, kept across passes as the interface keeps it).
struct PvrRogueGraphicsDevice::DrawState {
  GdBoundTexture textures[kGdTextureUnits];
  const PvrRogueGdPipeline* pipeline = nullptr;
  PvrRogueGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  PvrRogueGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  g::Viewport viewport;
  bool has_viewport = false;
  g::Rect2D scissor;
  bool has_scissor = false;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  // The occlusion queries open (bit per slot), and the order they were begun in (for an EndQuery of the most recent one).
  uint64_t open[g::kMaxOcclusionQueries / 64] = {};
  uint16_t open_order[g::kMaxOcclusionQueries] = {};
  uint32_t open_count = 0;
};

// A visibility register of a pass: its counter and the queries that were open for the draws that counted into it.
struct PvrRogueGraphicsDevice::VisGroup {
  uint64_t address = 0;
  uint64_t queries[g::kMaxOcclusionQueries / 64] = {};
};

struct PvrRogueGraphicsDevice::Pass {
  PvrRogueGdImage* colour[kGdColourTargets] = {};
  uint32_t targets = 0;
  uint32_t samples = 1;           // of every attachment
  PvrRogueGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t clear[4] = {};
  bool load_colour = false;       // the colour targets keep their contents (RenderPassBegin::clear_color false)
  bool clear_depth = true;
  uint32_t clear_depth_bits = kFloatOne;
  uint32_t draws = 0;
  ArrayView<uint32_t> scissors;   // two words per entry
  uint64_t scissor_table = 0;
  uint32_t scissor_count = 0;
  bool stencil = false;           // the depth image has a stencil plane
  bool clear_stencil = true;
  uint8_t clear_stencil_value = 0;
  ArrayView<uint32_t> biases;     // the depth-bias table: three words per entry (entry 0 all zero, for the draws that are not biased)
  uint64_t bias_table = 0;
  uint32_t bias_count = 1;
  uint64_t vis_base = 0;          // the visibility counters (0 until a draw counts for a query)
  uint32_t vis_count = 0;
  uint64_t vis_last[g::kMaxOcclusionQueries / 64] = {};   // the queries of the last register
};

namespace {
// The rate the pixel programs of a pass run at (DOUTU sample_rate): per sample on a pass of several samples (Mesa's FULL for every fragment and
// background kick of a multisampled render), per pixel otherwise. The fragment programs iterate their varyings at the pixel's centre (FITR
// iteration mode PIXEL) and read no sample index, so each sample's run gives the pixel's colour.
pds_isa::DoutuSampleRate pass_sample_rate(uint32_t samples) {
  return samples > 1 ? pds_isa::DoutuSampleRate::kFull : pds_isa::DoutuSampleRate::kInstance;
}
}  // namespace

class PvrRogueGraphicsDevice::Encoder {
 public:
  explicit Encoder(PvrRogueGraphicsDevice& d) : d_(d), segments_(&general_), geom_(d.allocator_), frag_(d.allocator_) {
    general_.memory = &d.general_arena_;
    pds_.memory = &d.pds_arena_;
    vis_.memory = &d.vis_arena_;
  }

  [[nodiscard]] bool begin_pass(Pass& pass, const g::RenderPassBegin& b);
  [[nodiscard]] bool draw(Pass& pass, const DrawState& s, const g::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool end_pass(Pass& pass);
  // resolve_image and copy_image, outside a pass: the jobs submitted so far are waited for, then the pixels are copied in memory (see the
  // functions).
  [[nodiscard]] bool resolve(const g::RecordedCommand& c);
  [[nodiscard]] bool copy(const g::RecordedCommand& c);
  // Waits until the jobs submitted so far are done (the fragment job of the last pass: the queue runs in order).
  [[nodiscard]] bool wait_jobs();
  // Every job submitted, and the arenas cleaned (before the first submit of a pass: called by end_pass).
  uint32_t passes() const { return passes_; }
  uint32_t copies() const { return copies_; }
  PvrRogueQueue* frag_queue() const { return frag_queue_; }
  uint64_t frag_sequence() const { return frag_sequence_; }

 private:
  bool fail(GdFailure why, uint32_t line = __builtin_LINE()) { return d_.fail(why, line); }
  // A PDS program into the PDS arena: data and code (16-byte aligned each); PDS-heap offsets.
  [[nodiscard]] bool place(const PdsProgram& program, uint64_t* data, uint64_t* code);
  // The linked layout of a pixel program: the data segment at the address, the code CODE_OFFSET bytes after it.
  [[nodiscard]] bool place_linked(const PdsProgram& program, uint64_t* address);
  // The layout of a program named by its data address alone (STATE_PDS_VARYINGBASE, with pds_varyingsize): the data segment (whole 16-byte
  // units) at the address, the code right after it.
  [[nodiscard]] bool place_data_then_code(const PdsProgram& program, uint64_t* address);
  // A uniform block: the words of `binary`'s uniforms from the push constants and the bound textures' state words.
  [[nodiscard]] bool uniforms(const gpu::ShaderBinary& binary, ConstByteView constants, ArrayView<const GdBoundTexture> textures, uint64_t* address);
  // The data-upload program that DMAs `count` words at `address` into the common store, from 0.
  [[nodiscard]] bool upload(uint64_t address, uint32_t count, uint64_t* data, uint64_t* code, uint32_t* data_bytes, uint32_t* temp_bytes);
  // The background programs of a pass: the one that clears its colour targets (f.background), and the one that loads them from their memory
  // (f.partial_render_background: a partial render's resume, and the pass's own background when it keeps its contents). `record` gets their
  // addresses for the tests.
  [[nodiscard]] bool clear_background(const Pass& pass, FragmentJobDesc& f, GdPassRecord& record);
  [[nodiscard]] bool load_background(const Pass& pass, FragmentJobDesc& f, GdPassRecord& record);
  [[nodiscard]] bool zero_block(uint64_t bytes, uint64_t* address);

  PvrRogueGraphicsDevice& d_;
  Arena general_, pds_, vis_;
  Segments segments_;
  UniquePointer<PvrRogueCsWriter> writer_;   // the pass's VDM stream (a writer ends with its stream)
  ByteBuffer geom_, frag_;
  uint64_t border_ = 0;
  uint32_t passes_ = 0, copies_ = 0;
  PvrRogueQueue* frag_queue_ = nullptr;
  uint64_t frag_sequence_ = 0;
};

bool PvrRogueGraphicsDevice::Encoder::zero_block(uint64_t bytes, uint64_t* address) {
  ByteView view;
  return general_.alloc(bytes, 64, &view, address) || fail(GdFailure::TooLarge);
}

bool PvrRogueGraphicsDevice::Encoder::place(const PdsProgram& program, uint64_t* data, uint64_t* code) {
  ByteView dv, cv;
  uint64_t da = 0, ca = 0;
  const uint64_t data_bytes = program.data_words != 0 ? program.data_bytes() : kPdsSizeUnitBytes;
  if (!pds_.alloc(data_bytes, 16, &dv, &da) || !pds_.alloc(program.code_bytes(), 16, &cv, &ca)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(dv, 0, program.data_view());
  put_words(cv, 0, program.code_view());
  *data = da - kPdsBase;
  *code = ca - kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::place_linked(const PdsProgram& program, uint64_t* address) {
  if (program.data_words * 4 > kGdPixelProgramCodeOffset) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView v;
  uint64_t a = 0;
  if (!pds_.alloc(kGdPixelProgramCodeOffset + program.code_bytes(), 16, &v, &a)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(v, 0, program.data_view());
  put_words(v, kGdPixelProgramCodeOffset, program.code_view());
  *address = a - kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::place_data_then_code(const PdsProgram& program, uint64_t* address) {
  const uint64_t data_bytes = program.data_bytes();
  ByteView v;
  uint64_t a = 0;
  if (!pds_.alloc(data_bytes + program.code_bytes(), 16, &v, &a)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(v, 0, program.data_view());
  put_words(v, data_bytes, program.code_view());
  *address = a - kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::uniforms(const gpu::ShaderBinary& binary, ConstByteView constants, ArrayView<const GdBoundTexture> textures,
                                               uint64_t* address) {
  *address = 0;
  const uint64_t count = binary.uniforms.count();
  if (count == 0) return true;
  ByteView v;
  if (!general_.alloc(count * 4, 16, &v, address)) [[unlikely]] return fail(GdFailure::TooLarge);
  uint64_t i = 0;
  for (const gpu::ShaderUniform& u : binary.uniforms) {
    uint32_t word = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint64_t byte = uint64_t{u.index} * 16 + uint64_t{u.component & 3u} * 4;
      word = byte + 4 <= constants.size() ? load32(constants, byte) : 0;
    } else if (u.kind == gpu::ShaderUniform::Kind::Target) {
      // A texture unit's state word (the pipeline admits only units below its texture_count, and the draw checked they are bound).
      const uint32_t unit = usc_uniform::texture_word_sampler(u.bits);
      if (unit >= textures.size() || textures[unit].image == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
      word = textures[unit].words[usc_uniform::texture_word_index(u.bits)];
    }
    store32(v, i * 4, word);
    ++i;
  }
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::upload(uint64_t address, uint32_t count, uint64_t* data, uint64_t* code, uint32_t* data_bytes,
                                             uint32_t* temp_bytes) {
  PdsUploadEntry entry;
  entry.kind = PdsUploadKind::Dma;
  entry.store = PdsStore::Common;
  entry.offset = 0;
  entry.value = address;
  entry.dwords = count;
  PdsProgram program;
  if (pds_build_data_upload(d_.pds_target_, ArrayView<const PdsUploadEntry>(&entry, 1), nullptr, &program) != PdsStatus::Ok) [[unlikely]]
    return fail(GdFailure::StateRefused);
  *data_bytes = program.data_bytes();
  *temp_bytes = program.temp_bytes();
  return place(program, data, code);
}

// The background program that clears: the clear program for the pass's targets, its colour uploaded into its shared registers.
bool PvrRogueGraphicsDevice::Encoder::clear_background(const Pass& pass, FragmentJobDesc& f, GdPassRecord& record) {
  const ClearProgram* clear = nullptr;
  if (!d_.clear_program(pass.targets, &clear)) [[unlikely]] return false;
  PdsUploadEntry entries[kPdsMaxUploadEntries];
  uint32_t n = 0;
  for (const gpu::ShaderUniform& u : clear->binary.uniforms) {
    entries[n].kind = PdsUploadKind::Word32;
    entries[n].store = PdsStore::Common;
    entries[n].offset = n;
    entries[n].value = u.kind == gpu::ShaderUniform::Kind::Constant && u.index == 0 ? pass.clear[u.component & 3u] : u.bits;
    ++n;
  }
  PdsProgram upload_program, kick;
  PdsUscTask task;
  task.usc_offset = clear->usc_offset;
  task.temps = clear->binary.metadata.target[usc_target::kTemporaries];
  task.sample_rate = pass_sample_rate(pass.samples);
  if (pds_build_data_upload(d_.pds_target_, ArrayView<const PdsUploadEntry>(entries, n), nullptr, &upload_program) != PdsStatus::Ok ||
      pds_build_kick_usc(d_.pds_target_, task, &kick) != PdsStatus::Ok) [[unlikely]]
    return fail(GdFailure::StateRefused);
  uint64_t up_data = 0, up_code = 0, bg_pixel = 0;
  if (!place(upload_program, &up_data, &up_code) || !place_linked(kick, &bg_pixel)) [[unlikely]] return false;
  f.background.pixel_program = bg_pixel;
  f.background.upload_code = up_code;
  f.background.upload_data = up_data;
  f.background.upload_data_bytes = upload_program.data_bytes();
  f.background.upload_temp_bytes = upload_program.temp_bytes();
  f.background.shared_bytes = n * 4;
  record.background_pixel = bg_pixel + kPdsBase;
  record.background_upload_code = up_code + kPdsBase;
  record.background_upload_data = up_data + kPdsBase;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::load_background(const Pass& pass, FragmentJobDesc& f, GdPassRecord& record) {
  const ClearProgram* load = nullptr;
  if (!d_.clear_program(pass.targets, &load, true)) [[unlikely]] return false;
  // Each target as the texture of its own SAMP: its memory as a STRIDE image, nearest, clamped to the edge, LOD 0.
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Nearest;
  sampler.mip_filter = g::MipFilter::None;
  sampler.address_u = sampler.address_v = g::AddressMode::ClampToEdge;
  sampler.max_lod = 0.0f;
  GdBoundTexture textures[kGdColourTargets];
  for (uint32_t t = 0; t < pass.targets; ++t) {
    textures[t].image = pass.colour[t];
    const GdFailure why = gd_texture_state(pass.colour[t]->texture_image(), sampler, ArrayView<uint32_t>(textures[t].words));
    if (why != GdFailure::None) [[unlikely]] return fail(why);
  }
  // CONST[0] = (1 / width, 1 / height, 0, 0), rounded to nearest by the integer float arithmetic.
  uint8_t constant_bytes[16] = {};
  const ByteView constants(constant_bytes, sizeof(constant_bytes));
  store32(constants, 0, f32::div(f32::kOne, f32::from_uint(pass.width)));
  store32(constants, 4, f32::div(f32::kOne, f32::from_uint(pass.height)));
  uint64_t block = 0;
  if (!uniforms(load->binary, ConstByteView(constant_bytes, sizeof(constant_bytes)), ArrayView<const GdBoundTexture>(textures, pass.targets), &block))
    [[unlikely]] return false;
  const uint32_t count = static_cast<uint32_t>(load->binary.uniforms.count());
  uint64_t data = 0, code = 0, pixel = 0;
  uint32_t data_bytes = 0, temp_bytes = 0;
  if (!upload(block, count, &data, &code, &data_bytes, &temp_bytes)) [[unlikely]] return false;
  PdsProgram kick;
  PdsUscTask task;
  task.usc_offset = load->usc_offset;
  task.temps = load->binary.metadata.target[usc_target::kTemporaries];
  task.sample_rate = pass_sample_rate(pass.samples);
  if (pds_build_kick_usc(d_.pds_target_, task, &kick) != PdsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!place_linked(kick, &pixel)) [[unlikely]] return false;
  BackgroundProgram& out = f.partial_render_background;
  out.pixel_program = pixel;
  out.upload_code = code;
  out.upload_data = data;
  out.upload_data_bytes = data_bytes;
  out.upload_temp_bytes = temp_bytes;
  out.shared_bytes = count * 4;
  record.partial_background_pixel = pixel + kPdsBase;
  record.partial_background_upload_code = code + kPdsBase;
  record.partial_background_upload_data = data + kPdsBase;
  record.partial_background_uniforms = block;
  record.partial_background_shared = count;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::begin_pass(Pass& pass, const g::RenderPassBegin& b) {
  pass = Pass();
  if (b.color_target_count == 0 || b.color_target_count > kGdColourTargets) [[unlikely]] return fail(GdFailure::Unsupported);
  for (uint32_t t = 0; t < b.color_target_count; ++t) {
    g::IImage* image = t == 0 ? b.color : b.extra_colors[t - 1];
    PvrRogueGdImage* i = owned(d_.images_, image);
    if (i == nullptr || !i->colour()) [[unlikely]] return fail(GdFailure::BadPass);
    for (uint32_t u = 0; u < t; ++u)
      if (pass.colour[u] == i) [[unlikely]] return fail(GdFailure::BadPass);
    pass.colour[t] = i;
  }
  for (uint32_t t = b.color_target_count > 1 ? b.color_target_count : 1; t < g::kMaxColorTargets; ++t)
    if (b.extra_colors[t - 1] != nullptr) [[unlikely]] return fail(GdFailure::BadPass);
  pass.targets = b.color_target_count;
  pass.width = pass.colour[0]->extent().width;
  pass.height = pass.colour[0]->extent().height;
  for (uint32_t t = 1; t < pass.targets; ++t)
    if (pass.colour[t]->extent().width != pass.width || pass.colour[t]->extent().height != pass.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (b.depth != nullptr) {
    pass.depth = owned(d_.images_, b.depth);
    if (pass.depth == nullptr || pass.depth->colour() || pass.depth->extent().width != pass.width || pass.depth->extent().height != pass.height) [[unlikely]]
      return fail(GdFailure::BadPass);
  }
  // Every attachment of a pass has the same samples per pixel (the interface's rule; the HWRT data set and ISP_AA are the pass's).
  pass.samples = pass.colour[0]->samples();
  for (uint32_t t = 1; t < pass.targets; ++t)
    if (pass.colour[t]->samples() != pass.samples) [[unlikely]] return fail(GdFailure::BadPass);
  if (pass.depth != nullptr && pass.depth->samples() != pass.samples) [[unlikely]] return fail(GdFailure::BadPass);
  // A multisampled depth image is never stored (its layout of several samples a pixel is not in the document): a pass that would load it is refused.
  if (pass.samples > 1 && pass.depth != nullptr && (!b.clear_depth || (pass.depth->stencil() && !b.clear_stencil))) [[unlikely]]
    return fail(GdFailure::Unsupported);
  for (uint32_t n = 0; n <= kGdColourTargets; ++n)
    if (b.first_layer[n] != 0 || b.layer_count[n] != 1 || b.level[n] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  // Keeping the colour contents: the background program loads each target from its memory at the pixel's position (load_background). A
  // multisampled target's memory holds one value a pixel (the PBE's average), not its samples, so its contents cannot be kept.
  if (!b.clear_color && pass.samples > 1) [[unlikely]] return fail(GdFailure::Unsupported);
  pass.load_colour = !b.clear_color;
  pass.clear[0] = bits_of(b.clear_color_value.x);
  pass.clear[1] = bits_of(b.clear_color_value.y);
  pass.clear[2] = bits_of(b.clear_color_value.z);
  pass.clear[3] = bits_of(b.clear_color_value.w);
  pass.clear_depth = b.clear_depth;
  pass.clear_depth_bits = bits_of(b.clear_depth_value);
  pass.stencil = pass.depth != nullptr && pass.depth->stencil();
  pass.clear_stencil = b.clear_stencil;
  pass.clear_stencil_value = b.clear_stencil_value;
  // The HWRT data set of the pass's size (made again for another size, once the jobs that use the old one are done).
  if (d_.hwrt_ && (d_.hwrt_width_ != pass.width || d_.hwrt_height_ != pass.height || d_.hwrt_samples_ != pass.samples)) {
    if (!wait_jobs()) [[unlikely]] return false;
  }
  if (!d_.make_hwrt(pass.width, pass.height, pass.samples)) [[unlikely]] return false;
  // The scissor table.
  ByteView table;
  if (!general_.alloc(uint64_t{kScissorEntries} * 8, 64, &table, &pass.scissor_table)) [[unlikely]] return fail(GdFailure::TooLarge);
  pass.scissors = words_of(table);
  // The depth-bias table (entry 0 zero).
  ByteView biases;
  if (!general_.alloc(uint64_t{kGdDepthBiasEntries} * kGdDepthBiasEntryBytes, 64, &biases, &pass.bias_table)) [[unlikely]] return fail(GdFailure::TooLarge);
  pass.biases = words_of(biases);
  writer_ = UniquePointer<PvrRogueCsWriter>::make(d_.allocator_, CsKind::Vdm, segments_);
  if (!writer_) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const CsStatus begun = writer_->begin();
  if (begun != CsStatus::Ok) [[unlikely]] return fail(begun == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::draw(Pass& pass, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  if (s.pipeline == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // (nothing to draw)
  const PvrRogueGdPipeline& p = *s.pipeline;
  if (p.targets > pass.targets) [[unlikely]] return fail(GdFailure::BadDraw);
  // Every unit the pipeline samples is bound, to an image the pass does not draw into (the interface's rule: the TPU would read what the PBE
  // has not written yet).
  for (uint32_t u = 0; u < p.texture_count; ++u) {
    const PvrRogueGdImage* image = s.textures[u].image;
    if (image == nullptr || image == pass.depth) [[unlikely]] return fail(GdFailure::BadDraw);
    for (uint32_t t = 0; t < pass.targets; ++t)
      if (pass.colour[t] == image) [[unlikely]] return fail(GdFailure::BadDraw);
  }
  GdDrawRecord record;

  // The index list (vertex indices then count from 0: the first vertex and the base vertex go into the attribute addresses).
  // The primitives: VDM topology and ISPA objtype (a triangle list filled as the pipeline says; points as SPRITE_01UV, Mesa's for a point list).
  VdmIndexList list;
  ta::Objtype objtype = p.fill;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: list.topology = csb::vdmctrl::PrimitiveTopology::kTriList; break;
    case g::PrimitiveTopology::LineList:
      list.topology = csb::vdmctrl::PrimitiveTopology::kLineList;
      objtype = ta::Objtype::kLine;
      break;
    case g::PrimitiveTopology::PointList:
      list.topology = csb::vdmctrl::PrimitiveTopology::kPointList;
      objtype = ta::Objtype::kSprite01uv;
      break;
    default: return fail(GdFailure::Unsupported);   // (patches and adjacency: no tessellation or geometry shaders)
  }
  const bool triangles = s.topology == g::PrimitiveTopology::TriangleList;
  record.topology = list.topology;
  list.index_count = c.count;
  list.instance_count = c.instance_count;
  list.degenerate_cull = d_.degenerate_culling_;
  int64_t base_vertex = c.first;
  if (indexed) {
    if (s.index == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = s.index_type == g::IndexType::Uint16 ? 2 : 4;
    const uint64_t length = s.index->size();
    if (s.index_offset > length || s.index_offset % size != 0 || uint64_t{c.first} + c.count > (length - s.index_offset) / size) [[unlikely]]
      return fail(GdFailure::BadDraw);
    list.indexed = true;
    list.index_size = size == 2 ? csb::vdmctrl::IndexSize::kB16 : csb::vdmctrl::IndexSize::kB32;
    list.index_address = s.index->memory.address + s.index_offset + uint64_t{c.first} * size;
    base_vertex = c.vertex_offset;
  }

  // The vertex PDS program: one DDMAD per attribute.
  PdsVertex vertex;
  vertex.attribute_count = p.attribute_count;
  for (uint32_t i = 0; i < p.attribute_count; ++i) {
    const GdAttribute& a = p.attributes[i];
    const PvrRogueGdBuffer* b = s.vertex[a.slot];
    if (b == nullptr || s.vertex_offset[a.slot] > b->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t stride = p.strides[a.slot];
    const int64_t element = a.per_instance ? int64_t{c.first_instance} : base_vertex;
    const int64_t at = static_cast<int64_t>(b->memory.address + s.vertex_offset[a.slot] + a.offset) + element * static_cast<int64_t>(stride);
    if (!indexed && !a.per_instance) {
      // A plain draw reads elements first .. first + count - 1: inside the buffer. (The fetch rounds the format's bytes up to whole dwords
      // from the attribute's byte address: at most 3 bytes past the buffer, which the buffer's mapping covers, kGdFetchSlack.)
      const uint64_t last = s.vertex_offset[a.slot] + a.offset + (uint64_t{c.first} + c.count - 1) * stride + p.attribute_bytes[i];
      if (last > b->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    }
    if (at < static_cast<int64_t>(kHeaps[0].base)) [[unlikely]] return fail(GdFailure::BadDraw);
    PdsVertexAttribute& v = vertex.attributes[i];
    v.address = static_cast<uint64_t>(at);
    v.stride = static_cast<uint32_t>(stride);
    v.dwords = p.fetch_dwords[i];
    record.fetch_dwords[i] = v.dwords;
    v.reg = 4 * a.location;
    v.per_instance = a.per_instance;
    v.divisor = a.step_rate;
  }
  vertex.task.usc_offset = p.vs_offset;
  vertex.task.temps = p.vs.metadata.target[usc_target::kTemporaries];
  PdsProgram vp;
  if (pds_build_vertex(d_.pds_target_, vertex, &vp) != PdsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint64_t vdata = 0, vcode = 0;
  if (!place(vp, &vdata, &vcode)) [[unlikely]] return false;
  record.vertex_data = vdata + kPdsBase;
  record.vertex_code = vcode + kPdsBase;

  // The shared registers of both programs.
  uint64_t vs_words = 0, fs_words = 0;
  const ArrayView<const GdBoundTexture> textures(s.textures, kGdTextureUnits);
  if (!uniforms(p.vs, s.constants, textures, &vs_words) || !uniforms(p.fs, s.constants, textures, &fs_words)) [[unlikely]] return false;
  record.vs_uniforms = vs_words;
  record.fs_uniforms = fs_words;
  const uint32_t vs_shared = static_cast<uint32_t>(p.vs.uniforms.count()), fs_shared = static_cast<uint32_t>(p.fs.uniforms.count());
  uint64_t vs_up_data = 0, vs_up_code = 0, fs_up_data = 0, fs_up_code = 0;
  uint32_t vs_up_bytes = 0, vs_up_temps = 0, fs_up_bytes = 0, fs_up_temps = 0;
  if (vs_shared != 0 && !upload(vs_words, vs_shared, &vs_up_data, &vs_up_code, &vs_up_bytes, &vs_up_temps)) [[unlikely]] return false;
  if (fs_shared != 0 && !upload(fs_words, fs_shared, &fs_up_data, &fs_up_code, &fs_up_bytes, &fs_up_temps)) [[unlikely]] return false;
  if (vs_shared != 0) record.vs_upload_data = vs_up_data + kPdsBase, record.vs_upload_code = vs_up_code + kPdsBase;
  if (fs_shared != 0) record.fs_upload_data = fs_up_data + kPdsBase, record.fs_upload_code = fs_up_code + kPdsBase;

  // The fragment program's kick.
  PdsUscTask ftask;
  ftask.usc_offset = p.fs_offset;
  ftask.temps = p.fs.metadata.target[usc_target::kTemporaries];
  ftask.sample_rate = pass_sample_rate(pass.samples);
  PdsProgram kick;
  if (pds_build_kick_usc(d_.pds_target_, ftask, &kick) != PdsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint64_t pixel = 0;
  if (!place_linked(kick, &pixel)) [[unlikely]] return false;
  record.pixel_program = pixel + kPdsBase;

  // The coefficient-loading program of the fragment program's varyings: the pipeline's iterations, a flat one taking the provoking vertex of
  // the draw's primitives (the first; with flat_last the last: vertex 2 of a triangle, vertex 1 of a line, the point's own).
  uint64_t coefficients = 0;
  uint32_t coefficient_data_bytes = 0;
  if (p.iterator_count != 0) {
    pds_isa::DoutiShademodel provoking = pds_isa::DoutiShademodel::kFlatVertex0;
    if (p.flat_last && s.topology == g::PrimitiveTopology::TriangleList) provoking = pds_isa::DoutiShademodel::kFlatVertex2;
    if (p.flat_last && s.topology == g::PrimitiveTopology::LineList) provoking = pds_isa::DoutiShademodel::kFlatVertex1;
    PdsIterator iterators[kPdsMaxIterators];
    for (uint32_t i = 0; i < p.iterator_count; ++i) {
      iterators[i] = p.iterators[i];
      if (iterators[i].shademodel != pds_isa::DoutiShademodel::kGouraud) iterators[i].shademodel = provoking;
    }
    PdsProgram cp;
    if (pds_build_coefficient_loading(d_.pds_target_, ArrayView<const PdsIterator>(iterators, p.iterator_count), &cp) != PdsStatus::Ok) [[unlikely]]
      return fail(GdFailure::StateRefused);
    if (!place_data_then_code(cp, &coefficients)) [[unlikely]] return false;
    coefficient_data_bytes = cp.data_bytes();
    record.coefficient_program = coefficients + kPdsBase;
    record.coefficient_data_words = cp.data_words;
    record.coefficient_code_words = cp.code_words;
  }

  // The scissor (the whole target when none is set), as an entry of the pass's table.
  int64_t x0 = 0, y0 = 0, x1 = pass.width, y1 = pass.height;
  if (s.has_scissor) {
    x0 = s.scissor.x, y0 = s.scissor.y;
    x1 = x0 + s.scissor.width, y1 = y0 + s.scissor.height;
  }
  x0 = x0 < 0 ? 0 : x0 > pass.width ? pass.width : x0;
  y0 = y0 < 0 ? 0 : y0 > pass.height ? pass.height : y0;
  x1 = x1 < x0 ? x0 : x1 > pass.width ? pass.width : x1;
  y1 = y1 < y0 ? y0 : y1 > pass.height ? pass.height : y1;
  uint32_t sw[2] = {};
  bool ok = csb::set(ArrayView<uint32_t>(sw, 1), csb::ipf::ScissorWord0::scw0_xmin, static_cast<uint64_t>(x0)) &&
            csb::set(ArrayView<uint32_t>(sw, 1), csb::ipf::ScissorWord0::scw0_xmax, static_cast<uint64_t>(x1)) &&
            csb::set(ArrayView<uint32_t>(sw + 1, 1), csb::ipf::ScissorWord1::scw1_ymin, static_cast<uint64_t>(y0)) &&
            csb::set(ArrayView<uint32_t>(sw + 1, 1), csb::ipf::ScissorWord1::scw1_ymax, static_cast<uint64_t>(y1));
  if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  uint32_t scissor = pass.scissor_count;
  if (scissor != 0 && pass.scissors[2 * (scissor - 1)] == sw[0] && pass.scissors[2 * (scissor - 1) + 1] == sw[1]) {
    --scissor;   // (the same as the last one)
  } else {
    if (scissor >= kScissorEntries) [[unlikely]] return fail(GdFailure::TooLarge);
    pass.scissors[2 * scissor] = sw[0];
    pass.scissors[2 * scissor + 1] = sw[1];
    ++pass.scissor_count;
  }
  record.scissor_index = scissor;

  // The depth bias of a biased triangle (also filled as lines: the triangle's bias; filled as points only for glPolygonOffset's point mode),
  // as an entry of the pass's table (entry 0 for the others).
  const bool biased = p.bias && triangles && (objtype != ta::Objtype::kPointFilledTriangle || p.bias_point_fill);
  uint32_t bias_index = 0;
  if (biased) {
    const uint32_t last = pass.bias_count - 1;
    if (last != 0 && pass.biases[3 * last] == p.bias_entry[0] && pass.biases[3 * last + 1] == p.bias_entry[1] && pass.biases[3 * last + 2] == p.bias_entry[2]) {
      bias_index = last;   // (the same as the last one)
    } else {
      if (pass.bias_count >= kGdDepthBiasEntries) [[unlikely]] return fail(GdFailure::TooLarge);
      bias_index = pass.bias_count++;
      for (uint32_t k = 0; k < 3; ++k) pass.biases[3 * bias_index + k] = p.bias_entry[k];
    }
  }
  // The occlusion queries open: a visibility register for each run of draws with the same queries (its counter added into each of them).
  bool counted = false;
  for (uint64_t q : s.open) counted |= q != 0;
  uint32_t visreg = 0;
  if (counted) {
    bool same = pass.vis_count != 0;
    for (uint32_t k = 0; k < g::kMaxOcclusionQueries / 64; ++k) same &= pass.vis_last[k] == s.open[k];
    if (!same) {
      if (pass.vis_count == 0) {
        ByteView counters;
        if (!vis_.alloc(uint64_t{kGdVisRegistersPerPass} * 4, 16, &counters, &pass.vis_base)) [[unlikely]] return fail(GdFailure::TooLarge);
      }
      if (pass.vis_count >= kGdVisRegistersPerPass) [[unlikely]] return fail(GdFailure::TooLarge);
      VisGroup group;
      group.address = pass.vis_base + uint64_t{pass.vis_count} * 4;
      for (uint32_t k = 0; k < g::kMaxOcclusionQueries / 64; ++k) group.queries[k] = pass.vis_last[k] = s.open[k];
      if (!d_.vis_groups_.push_back(group)) [[unlikely]] return fail(GdFailure::OutOfMemory);
      ++pass.vis_count;
    }
    visreg = pass.vis_count - 1;
  }

  // The PPP state.
  const bool depth = pass.depth != nullptr;
  PppState st;
  uint32_t w[1] = {};
  auto word = [&]() { w[0] = 0; return ArrayView<uint32_t>(w, 1); };
  ArrayView<uint32_t> v = word();
  // ISPA: the parts both faces share, then the stencil reference of each.
  ok = csb::set(v, ta::StateIspa::objtype, objtype) && csb::set(v, ta::StateIspa::passtype, p.passtype);
  ok = ok && csb::set(v, ta::StateIspa::dwritedisable, depth && p.depth_write ? 0 : 1);
  ok = ok && csb::set(v, ta::StateIspa::dcmpmode, depth && p.depth_test ? ta::Cmpmode::kLessOrEqual : ta::Cmpmode::kAlways);
  ok = ok && csb::set(v, ta::StateIspa::pointlinewidth, kGdLineWidthOnePixel);
  const uint32_t ispa = w[0];
  v = word();
  ok = ok && csb::set(v, ta::StateIspb::scmpmode, ta::Cmpmode::kAlways);   // (stencil off: KEEP, KEEP, KEEP, ALWAYS)
  const uint32_t ispb_off = w[0];
  const bool stencil = p.stencil && pass.stencil;
  uint32_t front_a = ispa, back_a = ispa, front_b = ispb_off, back_b = ispb_off;
  if (stencil) {
    front_a |= p.sref_front, back_a |= p.sref_back;   // (sref is bits 7:0)
    front_b = p.ispb_front, back_b = p.ispb_back;
  }
  // One face's state unless the faces differ and both are drawn. Lines and points are front faces. With both: the hardware's front state is that of
  // clockwise triangles (Mesa swaps the two for a counter-clockwise front face).
  bool two_sided = false;
  if (front_a != back_a || front_b != back_b) {
    if (!triangles || p.cull_mode == g::CullMode::Back) {
      back_a = front_a, back_b = front_b;
    } else if (p.cull_mode == g::CullMode::Front) {
      front_a = back_a, front_b = back_b;
    } else {
      two_sided = true;
      if (p.front_ccw) {
        const uint32_t ta_ = front_a, tb = front_b;
        front_a = back_a, front_b = back_b;
        back_a = ta_, back_b = tb;
      }
    }
  }
  st.ispa_front_present = true;
  st.ispa_front = front_a;
  st.ispb_front_present = stencil && (front_b != ispb_off || two_sided);
  st.ispb_front = front_b;
  st.ispa_back_present = two_sided;
  st.ispa_back = back_a;
  st.ispb_back_present = two_sided && stencil;
  st.ispb_back = back_b;
  v = word();
  ok = ok && csb::set(v, ta::StateIspctl::scenable, 1) && csb::set(v, ta::StateIspctl::two_sided, two_sided ? 1 : 0);
  ok = ok && csb::set(v, ta::StateIspctl::bpres, st.ispb_front_present || st.ispb_back_present ? 1 : 0);
  ok = ok && csb::set(v, ta::StateIspctl::dbenable, biased ? 1 : 0);
  ok = ok && (!counted || (csb::set(v, ta::StateIspctl::vistest, 1) && csb::set(v, ta::StateIspctl::visreg, visreg)));
  st.ispctl_present = true;
  st.ispctl = w[0];
  st.dbsc_present = true;
  st.depth_bias_index = static_cast<uint16_t>(bias_index);
  st.scissor_index = static_cast<uint16_t>(scissor);
  st.pds_state_ptr0_present = true;
  v = word();
  ok = ok && csb::set_address(v, ta::StatePdsShaderbase::addr, pixel);
  st.pds_shaderbase = w[0];
  v = word();
  ok = ok && (fs_shared == 0 || csb::set_address(v, ta::StatePdsTexunicodebase::addr, fs_up_code));
  st.pds_texunicodebase = w[0];
  v = word();
  ok = ok && csb::set_register_bytes(v, ta::StatePdsSizeinfo1::pds_uniformsize, fs_up_bytes) &&
       csb::set_register_bytes(v, ta::StatePdsSizeinfo1::pds_tempsize, fs_up_temps);
  ok = ok && csb::set_register_bytes(v, ta::StatePdsSizeinfo1::pds_varyingsize, coefficient_data_bytes) &&
       csb::set_register_bytes(v, ta::StatePdsSizeinfo1::usc_varyingsize, uint64_t{p.coefficient_registers} * 4);
  st.pds_sizeinfo1 = w[0];
  v = word();
  ok = ok && csb::set_register_bytes(v, ta::StatePdsSizeinfo2::usc_sharedsize, uint64_t{fs_shared} * 4) && csb::set(v, ta::StatePdsSizeinfo2::pds_tri_merge_disable, 1);
  st.pds_sizeinfo2 = w[0];
  if (p.iterator_count != 0) {
    v = word();
    ok = ok && csb::set_address(v, ta::StatePdsVaryingbase::addr, coefficients);
    st.pds_varyingbase_present = true;
    st.pds_varyingbase = w[0];
  }
  if (fs_shared != 0) {
    v = word();
    ok = ok && csb::set_address(v, ta::StatePdsUniformdatabase::addr, fs_up_data);
    st.pds_uniformdatabase_present = true;
    st.pds_uniformdatabase = w[0];
  }
  PppViewport vp_bits;
  if (s.has_viewport) {
    vp_bits = {bits_of(s.viewport.x), bits_of(s.viewport.y), bits_of(s.viewport.width), bits_of(s.viewport.height), bits_of(s.viewport.min_depth),
               bits_of(s.viewport.max_depth)};
  } else {
    vp_bits = {kFloatZero, kFloatZero, f32::from_uint(pass.width), f32::from_uint(pass.height), kFloatZero, kFloatOne};
  }
  st.viewport_count = 1;
  st.viewports[0] = ppp_viewport_words(vp_bits);
  st.wclamp_present = true;
  v = word();
  ok = ok && csb::set(v, ta::OutputSel::vtxsize, p.vs.metadata.target[usc_target::kVertexOutputs]) && csb::set(v, ta::OutputSel::psprite_size_pres, 1);
  ok = ok && csb::set(v, ta::OutputSel::rhw_pres, p.rhw ? 1 : 0) && csb::set(v, ta::OutputSel::tsp_unclamped_z_pres, p.z ? 1 : 0);
  st.output_select_present = true;
  st.output_select = w[0];
  // STATE_VARYING0: the vertex program's F32 values after the position, interpolated ones first, then the flat ones (no
  // non-perspective ones: the TGSI dialect has none); VARYING1 (F16) and VARYING2 (clip planes) 0.
  v = word();
  ok = ok && csb::set(v, ta::StateVarying0::f32_linear, p.linear_values) && csb::set(v, ta::StateVarying0::f32_flat, p.flat_values);
  st.varying[0] = w[0];
  for (uint32_t k = 0; k < 3; ++k) st.varying_present[k] = true;
  v = word();
  // prim_msaa on a pass of several samples: the primitive covers each pixel by its centre (all its samples or none), as Mesa marks Bresenham lines.
  // Lines and points always (the interface: they cover every sample of their pixels), triangles of a pipeline without multisample.
  const bool by_centre = pass.samples > 1 && (!triangles || !p.multisample);
  ok = ok && csb::set(v, ta::StatePppCtrl::prim_msaa, by_centre ? 1 : 0);
  ok = ok && csb::set(v, ta::StatePppCtrl::cullmode, p.cull) && csb::set(v, ta::StatePppCtrl::wclampen, 1) &&
       csb::set(v, ta::StatePppCtrl::drawclippededges, 1) &&
       csb::set(v, ta::StatePppCtrl::clip_mode, p.depth_clip ? ta::ClipMode::kFrontRear : ta::ClipMode::kNoFrontOrRear);
  st.ppp_ctrl_present = true;
  st.ppp_ctrl = w[0];
  if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView ppp_view;
  uint64_t ppp_address = 0;
  if (!general_.alloc(uint64_t{kPppStateMaxWords + 1} * 4, 16, &ppp_view, &ppp_address)) [[unlikely]] return fail(GdFailure::TooLarge);
  uint32_t ppp_words = 0;
  if (encode_ppp_state(st, words_of(ppp_view), &ppp_words) != CsStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  record.ppp_block = ppp_address;
  record.ppp_words = ppp_words;
  record.ppp = st;

  // The VDM blocks: PPP state, the vertex shader's shared registers, the vertex state, the index list.
  CsBlock block;
  CsStatus cs = encode_ppp_state_update(ppp_address, ppp_words, &block);
  cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  if (cs == CsStatus::Ok && vs_shared != 0) {
    VdmPdsState pds;
    pds.usc_common_bytes = vs_shared * 4;
    pds.pds_temp_bytes = vs_up_temps;
    pds.pds_data_bytes = vs_up_bytes;
    pds.pds_data_address = vs_up_data;
    pds.pds_code_address = vs_up_code;
    pds.sd_type = csb::vdmctrl::SdType::kPds;
    cs = encode_pds_state_update(pds, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs == CsStatus::Ok) {
    VdmState vs;
    vs.vs_data_present = true;
    vs.vs_pds_data_address = vdata;
    vs.vs_other_present = true;
    vs.vs_pds_code_address = vcode;
    vs.vs_output_bytes = p.vs.metadata.target[usc_target::kVertexOutputs] * 4;
    vertex_cam_size(*d_.core_.info, d_.vdm_cam_size_, p.vs.metadata.target[usc_target::kVertexOutputs], &vs.cam_size, &vs.vs_max_instances);
    vs.vs_usc_unified_bytes = p.vs.metadata.target[usc_target::kVertexInputs] * 4;
    vs.vs_pds_temp_bytes = vp.temp_bytes();
    vs.vs_pds_data_bytes = vp.data_bytes();
    cs = encode_vdm_state_update(vs, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs == CsStatus::Ok) {
    cs = encode_index_list(list, d_.degenerate_culling_, &block);
    cs = cs == CsStatus::Ok ? writer_->emit(block) : cs;
  }
  if (cs != CsStatus::Ok) [[unlikely]] return fail(cs == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  ++pass.draws;
  d_.last_draw_ = record;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::end_pass(Pass& pass) {
  if (!writer_) [[unlikely]] return fail(GdFailure::BadPass);
  const CsStatus ended = writer_->terminate();
  if (ended != CsStatus::Ok) [[unlikely]] return fail(ended == CsStatus::NoMemory ? GdFailure::TooLarge : GdFailure::StateRefused);
  if (border_ == 0 && !zero_block(256, &border_)) [[unlikely]] return false;
  GdPassRecord record;
  record.vdm_stream = writer_->start_address();
  record.scissor_table = pass.scissor_table;
  record.width = pass.width;
  record.height = pass.height;
  record.targets = pass.targets;
  record.draws = pass.draws;
  record.depth_bias_table = pass.bias_table;
  record.depth_bias_entries = pass.bias_count;
  record.occlusion_results = pass.vis_base;
  record.visibility_registers = pass.vis_count;
  record.samples = pass.samples;

  FragmentJobDesc f;
  f.width = pass.width;
  f.height = pass.height;
  f.samples = pass.samples;
  f.scissor_table = pass.scissor_table;
  f.depth_bias_table = pass.bias_table;
  f.occlusion_results = pass.vis_base;
  f.border_colour_table = border_;
  f.colour_targets = pass.targets;
  f.pixel_output_registers = pass.targets == 1 ? 1 : pass.targets == 2 ? 2 : 4;
  PdsPixelEvent event;
  event.emit_count = 8;
  for (uint32_t t = 0; t < pass.targets; ++t) {
    ColourTargetDesc& ct = f.colour[t];
    ct.address = pass.colour[t]->memory.address;
    ct.width = pass.width;
    ct.height = pass.height;
    ct.stride_pixels = pass.colour[t]->stride_pixels();
    record.stride_pixels[t] = ct.stride_pixels;
    ct.packmode = csb::pbestate::Packmode::kU8u8u8u8;
    if (pass.colour[t]->format() == g::Format::B8G8R8A8Unorm) {
      ct.swizzle[0] = 2, ct.swizzle[1] = 1, ct.swizzle[2] = 0, ct.swizzle[3] = 3;
    }
    ct.norm = true;
    ct.source_8bit = true;
    ct.source_register = t;
    ct.mrt_index = t;
    ct.downscale = pass.samples > 1;   // (the average of the samples into the image's one pixel)
    uint32_t state[2] = {};
    if (!pbe_state_words(d_.core_, ct, state)) [[unlikely]] return fail(GdFailure::StateRefused);
    event.emit_words[t] = uint64_t{state[0]} | uint64_t{state[1]} << 32;
  }
  if (pass.depth != nullptr) {
    DepthTargetDesc& z = f.depth;
    z.present = true;
    z.address = pass.depth->memory.address;
    z.format = DepthFormat::F32;
    z.width = pass.width;
    z.height = pass.height;
    z.load = !pass.clear_depth;
    z.store = pass.samples == 1;   // (a multisampled depth image stays in the tile buffer: begin_pass refused its loads)
    z.clear_bits = pass.clear_depth_bits;
    z.zls_stride = pass.depth->zls_stride;
    if (pass.stencil) {
      z.stencil = true;
      z.stencil_address = pass.depth->memory.address + pass.depth->stencil_offset;
      z.stencil_load = !pass.clear_stencil;
      z.stencil_store = pass.samples == 1;
      z.stencil_clear = pass.clear_stencil_value;
      z.sls_stride = pass.depth->sls_stride;
    }
  }
  // The background object: the load program when the pass keeps its colour contents, else the clear program, its colour uploaded into its
  // shared registers. A partial render's resume always loads what the partial render stored (the targets' memory).
  if (!load_background(pass, f, record)) [[unlikely]] return false;
  if (pass.load_colour) {
    f.background = f.partial_render_background;
    record.background_pixel = record.partial_background_pixel;
    record.background_upload_code = record.partial_background_upload_code;
    record.background_upload_data = record.partial_background_upload_data;
  } else if (!clear_background(pass, f, record)) [[unlikely]] {
    return false;
  }

  // The end-of-tile program: its code in the EOT area, this pass's PBE words and EMITPIX program in its data.
  event.task.usc_offset = d_.eot_usc_offset(pass.targets);
  event.task.temps = 0;
  PdsProgram eot;
  if (pds_build_pixel_event(d_.pds_target_, event, &eot) != PdsStatus::Ok || eot.code_bytes() != d_.eot_code_.size()) [[unlikely]]
    return fail(GdFailure::StateRefused);
  for (uint32_t i = 0; i < eot.code_words; ++i)
    if (load32(d_.eot_code_.view(), uint64_t{i} * 4) != eot.code[i]) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView ev;
  uint64_t eot_data = 0;
  if (!pds_.alloc(eot.data_bytes(), 16, &ev, &eot_data)) [[unlikely]] return fail(GdFailure::TooLarge);
  put_words(ev, 0, eot.data_view());
  f.end_of_tile.data = eot_data - kPdsBase;
  f.end_of_tile.data_bytes = eot.data_bytes();
  f.end_of_tile.temp_stride_bytes = eot.temp_bytes();
  f.end_of_tile.shared_bytes = kEotSharedRegisters * 4;
  record.end_of_tile_data = eot_data;

  GeometryJobDesc gj;
  gj.vdm_stream = writer_->start_address();
  gj.border_colour_table = border_;
  // (TE_PSG region_stride steps between layers in 4 KiB units; with one layer it is not used, and the stride rounded up to the unit says the same)
  gj.region_header_stride = align_up(d_.hwrt_region_header_stride_, 4096);
  if (write_geometry_stream(d_.core_, gj, geom_) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  if (write_fragment_stream(d_.core_, f, frag_) != GpuStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);

  // Everything the jobs read is written: clean it for the device, then submit the pair (serialised after the previous pass's fragment job, which
  // used the same render-target data).
  general_.clean();
  pds_.clean();
  vis_.clean();
  JobDependency after;
  JobDesc jobs[2];
  jobs[0].type = JobType::Geometry;
  jobs[0].flags = job_flags::kGeomFirst | job_flags::kGeomLast;
  jobs[0].stream = geom_.view();
  if (frag_queue_ != nullptr) {
    after.context = d_.context_;
    after.queue = QueueKind::Fragment;
    after.sequence = frag_sequence_;
    jobs[0].dependencies = ArrayView<const JobDependency>(&after, 1);
  }
  jobs[1].type = JobType::Fragment;
  jobs[1].flags = (pass.depth != nullptr ? job_flags::kFragDepthBuffer : 0) | (pass.stencil ? job_flags::kFragStencilBuffer : 0) |
                  (pass.vis_count != 0 ? job_flags::kFragGetVisResults : 0);
  record.job_flags = jobs[1].flags;
  jobs[1].stream = frag_.view();
  for (JobDesc& job : jobs) {
    job.context = d_.context_;
    job.hwrt = d_.hwrt_;
  }
  SubmittedJob out[2];
  uint32_t submitted = 0;
  const GpuStatus s = d_.device_.submit(ArrayView<const JobDesc>(jobs, 2), ArrayView<SubmittedJob>(out, 2), &submitted);
  if (submitted == 2) {
    frag_queue_ = out[1].queue;
    frag_sequence_ = out[1].sequence;
  } else if (submitted == 1) {
    // (the geometry job went alone: its sequence number is what a wait can follow)
    frag_queue_ = out[0].queue;
    frag_sequence_ = out[0].sequence;
  }
  d_.jobs_ += submitted;
  if (s != GpuStatus::Ok) [[unlikely]] return fail(s == GpuStatus::Lost ? GdFailure::JobFailed : GdFailure::SubmitRefused);
  ++passes_;
  d_.last_pass_ = record;
  return true;
}

bool PvrRogueGraphicsDevice::Encoder::wait_jobs() {
  if (frag_queue_ == nullptr) return true;
  d_.pending_queue_ = frag_queue_;
  d_.pending_sequence_ = frag_sequence_;
  return d_.wait_idle() || fail(GdFailure::JobFailed);
}

// resolve_image: the PBE has written the average of each pixel's samples into the multisampled image's memory at the end of every tile of its pass
// (REG_WORD0 downscale), so the resolve copies those pixels into the destination once the jobs before it are done. The copy is made by the CPU
// in its place among the commands: the transfer queue's jobs (TQ_3D, user-built region headers and tile lists) are not in the document.
bool PvrRogueGraphicsDevice::Encoder::resolve(const g::RecordedCommand& c) {
  PvrRogueGdImage* to = owned(d_.images_, c.image);
  PvrRogueGdImage* from = owned(d_.images_, c.image2);
  if (to == nullptr || from == nullptr) [[unlikely]] return fail(GdFailure::BadCopy);
  // A depth image's resolve (kFeatureDepthResolve), the other modes (kFeatureResolveModes) and layers (kFeature3MultisampleArrays) are not offered.
  if (!from->colour() || c.count != static_cast<uint32_t>(g::ResolveMode::Average) || c.first != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  const bool same = to->format() == from->format() && to->extent().width == from->extent().width && to->extent().height == from->extent().height;
  if (to == from || !to->colour() || from->samples() == 1 || to->samples() != 1 || !same) [[unlikely]] return fail(GdFailure::BadCopy);
  if (!wait_jobs()) [[unlikely]] return false;
  // (both have the same width, so the same row stride)
  if (!bo_copy(*to->memory.bo, 0, *from->memory.bo, 0, to->colour_bytes())) [[unlikely]] return fail(GdFailure::JobFailed);
  ++copies_;
  return true;
}

// copy_image between two colour images of one sample in the same format (IImage::copies_from): level 0, layer 0 of each, the region inside both.
// Row by row by the CPU once the jobs before it are done, in its place among the commands (as resolve).
bool PvrRogueGraphicsDevice::Encoder::copy(const g::RecordedCommand& c) {
  PvrRogueGdImage* to = owned(d_.images_, c.image);
  const PvrRogueGdImage* from = owned(d_.images_, c.image2);
  if (to == nullptr || from == nullptr || !to->copies_from(*from)) [[unlikely]] return fail(GdFailure::BadCopy);
  if (c.unit != 0 || c.offset != 0) [[unlikely]] return fail(GdFailure::BadCopy);   // (levels and layers other than 0: the images have one)
  const g::Rect2D& r = c.scissor;
  const uint64_t x = c.count, y = c.first;
  const uint64_t fw = from->extent().width, fh = from->extent().height, tw = to->extent().width, th = to->extent().height;
  if (r.x < 0 || r.y < 0) [[unlikely]] return fail(GdFailure::BadCopy);
  const uint64_t sx = static_cast<uint64_t>(r.x), sy = static_cast<uint64_t>(r.y);
  if (sx > fw || r.width > fw - sx || sy > fh || r.height > fh - sy || x > tw || r.width > tw - x || y > th || r.height > th - y) [[unlikely]]
    return fail(GdFailure::BadCopy);
  if (r.width == 0 || r.height == 0) return true;   // (nothing to copy)
  if (!wait_jobs()) [[unlikely]] return false;
  for (uint64_t row = 0; row < r.height; ++row) {
    const uint64_t source = ((sy + row) * from->stride_pixels() + sx) * 4, target = ((y + row) * to->stride_pixels() + x) * 4;
    if (!bo_copy(*to->memory.bo, target, *from->memory.bo, source, uint64_t{r.width} * 4)) [[unlikely]] return fail(GdFailure::JobFailed);
  }
  ++copies_;
  return true;
}

// bind_texture / bind_texture_view: a sampled image of this device and a sampler the TPU state words can say (gd_texture_state); a view must
// be the whole image seen as 2D (the device's images have one level and one layer; other views need kFeature2MipmappedLayers). A null image
// unbinds the unit. The words are made here, so a draw only copies them.
bool PvrRogueGraphicsDevice::bind_texture(DrawState& s, const g::RecordedCommand& c) {
  if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::BadDraw);
  GdBoundTexture& t = s.textures[c.unit];
  if (c.image == nullptr) {
    t = GdBoundTexture();
    return true;
  }
  const PvrRogueGdImage* image = owned(images_, c.image);
  if (image == nullptr || !image->colour() || !image->sampled()) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.has_view) {
    const g::TextureView& v = c.texture_view;
    const bool whole = v.kind == g::TextureKind::Texture2D && v.base_level == 0 && v.level_count <= 1 && v.first_layer == 0 && v.layer_count <= 1;
    if (!whole) [[unlikely]] return fail(GdFailure::Unsupported);
  }
  GdBoundTexture bound;
  bound.image = image;
  const GdFailure why = gd_texture_state(image->texture_image(), c.sampler, ArrayView<uint32_t>(bound.words));
  if (why != GdFailure::None) [[unlikely]] return fail(why);
  t = bound;
  return true;
}

bool PvrRogueGraphicsDevice::submit_start(g::ICommandBuffer* commands) {
  begin_call();
  PvrRogueGdCommands* recording = owned(recorders_, commands);
  if (!ready_) [[unlikely]] return fail(GdFailure::NotReady);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  if (pending_queue_ != nullptr) [[unlikely]] return fail(GdFailure::Busy);
  if (device_.lost()) [[unlikely]] return fail(GdFailure::JobFailed);
  Encoder e(*this);
  vis_groups_.clear();
  for (uint64_t& q : queries_begun_) q = 0;
  DrawState s;
  Pass pass;
  bool in_pass = false;
  uint32_t draws = 0;
  bool ok = true;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass:
        if (in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        else ok = e.begin_pass(pass, c.pass);
        in_pass = true;
        break;
      case g::RecordedCommand::Type::EndRenderPass:
        if (!in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        else ok = e.end_pass(pass);
        draws += pass.draws;
        in_pass = false;
        s.has_viewport = s.has_scissor = false;
        break;
      case g::RecordedCommand::Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (s.pipeline == nullptr && c.pipeline != nullptr) [[unlikely]] ok = fail(GdFailure::BadDraw);
        break;
      case g::RecordedCommand::Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        break;
      case g::RecordedCommand::Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      case g::RecordedCommand::Type::BindTexture: ok = bind_texture(s, c); break;
      case g::RecordedCommand::Type::PushConstants: s.constants = recording->constants().subview(c.constants_offset, c.constants_size); break;
      case g::RecordedCommand::Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetTopology:
        if (c.topology != g::PrimitiveTopology::TriangleList && c.topology != g::PrimitiveTopology::LineList &&
            c.topology != g::PrimitiveTopology::PointList) [[unlikely]]
          ok = fail(GdFailure::Unsupported);
        s.topology = c.topology;
        break;
      case g::RecordedCommand::Type::BeginQuery: {
        // Occlusion queries only (the statistics kinds are not offered); each slot begun once.
        const uint32_t slot = c.unit, word = slot / 64;
        const uint64_t bit = uint64_t{1} << (slot % 64);
        if ((c.count & 0xFF) != static_cast<uint32_t>(g::QueryKind::Occlusion)) [[unlikely]] {
          ok = fail(GdFailure::Unsupported);
          break;
        }
        if (slot >= g::kMaxOcclusionQueries || (queries_begun_[word] & bit) != 0) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        queries_begun_[word] |= bit;
        s.open[word] |= bit;
        s.open_order[s.open_count++] = static_cast<uint16_t>(slot);
        break;
      }
      case g::RecordedCommand::Type::EndQuery: {
        // `count` 1: the slot in `unit`; 0: the most recent query still open.
        if (s.open_count == 0) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        uint32_t at = s.open_count - 1;
        if (c.count == 1) {
          while (at > 0 && s.open_order[at] != c.unit) --at;
          if (s.open_order[at] != c.unit) [[unlikely]] {
            ok = fail(GdFailure::BadDraw);
            break;
          }
        }
        const uint32_t slot = s.open_order[at];
        s.open[slot / 64] &= ~(uint64_t{1} << (slot % 64));
        for (uint32_t k = at; k + 1 < s.open_count; ++k) s.open_order[k] = s.open_order[k + 1];
        --s.open_count;
        break;
      }
      case g::RecordedCommand::Type::Draw:
      case g::RecordedCommand::Type::DrawIndexed:
        if (!in_pass) [[unlikely]] ok = fail(GdFailure::BadDraw);
        else ok = e.draw(pass, s, c, c.type == g::RecordedCommand::Type::DrawIndexed);
        break;
      case g::RecordedCommand::Type::Resolve:
        if (in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);   // (outside a render pass only)
        else ok = e.resolve(c);
        break;
      case g::RecordedCommand::Type::CopyImage:
        if (in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        else ok = e.copy(c);
        break;
      default: ok = fail(GdFailure::Unsupported); break;
    }
    if (!ok) [[unlikely]] break;
  }
  if (ok && in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);   // (a pass that was never ended)
  if (ok && s.open_count != 0) [[unlikely]] ok = fail(GdFailure::BadDraw);   // (a query that was never ended)
  last_passes_ = e.passes();
  last_copies_ = e.copies();
  last_draws_ = draws;
  // What was submitted is waited for, also after a failure.
  pending_queue_ = e.frag_queue();
  pending_sequence_ = e.frag_sequence();
  pending_commands_ = pending_queue_ != nullptr ? commands : nullptr;
  pending_recording_ = ok ? recording : nullptr;   // (a failed submit gives no query results)
  if (!ok) [[unlikely]] {
    const GdFailure why = failure_;
    const uint32_t line = failure_line_;
    (void)wait_idle();
    vis_groups_.clear();
    failure_ = why;
    failure_line_ = line;
    return false;
  }
  if (pending_queue_ == nullptr) return collect_queries();   // (no jobs: the queries counted nothing)
  return true;
}

bool PvrRogueGraphicsDevice::collect_queries() {
  PvrRogueGdCommands* recording = pending_recording_;
  pending_recording_ = nullptr;
  if (recording == nullptr) return true;
  // The counters of every register, read once (u32 each), then each query's sum of the registers it was open for.
  uint64_t sums[g::kMaxOcclusionQueries] = {};
  for (const VisGroup& group : vis_groups_) {
    uint8_t bytes[4] = {};
    if (!bo_read(*vis_arena_.bo, group.address - vis_arena_.address, ByteView(bytes, 4))) [[unlikely]] {
      vis_groups_.clear();
      return fail(GdFailure::JobFailed);
    }
    const uint64_t counted = load32(ConstByteView(bytes, 4), 0);
    for (uint32_t k = 0; k < g::kMaxOcclusionQueries / 64; ++k)
      for (uint64_t q = group.queries[k]; q != 0; q &= q - 1) sums[k * 64 + static_cast<uint32_t>(__builtin_ctzll(q))] += counted;
  }
  vis_groups_.clear();
  for (uint32_t k = 0; k < g::kMaxOcclusionQueries / 64; ++k)
    for (uint64_t q = queries_begun_[k]; q != 0; q &= q - 1) {
      const uint32_t slot = k * 64 + static_cast<uint32_t>(__builtin_ctzll(q));
      recording->set_occlusion_result(slot, sums[slot]);
    }
  return true;
}

bool PvrRogueGraphicsDevice::wait_idle() {
  if (pending_queue_ == nullptr) return true;
  PvrRogueQueue* queue = pending_queue_;
  const uint64_t sequence = pending_sequence_;
  pending_queue_ = nullptr;
  pending_commands_ = nullptr;
  driver::FenceStatus status = driver::FenceStatus::TimedOut;
  for (uint64_t waited = 0; waited < kGdWaitUs && status == driver::FenceStatus::TimedOut; waited += kPollWaitUs) {
    device_.poll();
    status = queue->fences().wait(sequence, device_.interrupt_driven() ? kPollWaitUs : 0);
  }
  if (status != driver::FenceStatus::Done) [[unlikely]] {
    pending_recording_ = nullptr;
    vis_groups_.clear();
    return fail(GdFailure::JobFailed);
  }
  return collect_queries();
}

bool PvrRogueGraphicsDevice::submit_finish(g::ICommandBuffer* commands) {
  if (pending_queue_ == nullptr) return failure_ == GdFailure::None;
  if (pending_commands_ != commands) [[unlikely]] return fail(GdFailure::NotRecorded);
  return wait_idle();
}

bool PvrRogueGraphicsDevice::submit(g::ICommandBuffer* commands) { return submit_start(commands) && submit_finish(commands); }

bool PvrRogueGraphicsDevice::present(g::IImage* image) {
  (void)image;
  begin_call();
  return fail(GdFailure::Unsupported);   // (the SoC's display controller scans out; the GPU has no display engine)
}

}  // namespace hardware::pvr_rogue

#endif  // defined(PVR_ROGUE_GRAPHICS_DEVICE)
