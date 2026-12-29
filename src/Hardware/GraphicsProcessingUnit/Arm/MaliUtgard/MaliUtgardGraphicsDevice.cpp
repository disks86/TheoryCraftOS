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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGraphicsDevice.hpp"

#if defined(MALI_UTGARD_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_utgard {

namespace sf = emulation::softfloat;
namespace g = graphics;

namespace {

constexpr uint32_t kFloatHalf = 0x3F000000, kFloat100 = 0x42C80000;
constexpr uint32_t kLowPrimitiveSlack = 4096;   // bytes kept free in the data region beyond a chunk's vertex data (descriptors, RSW, textures)

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (!object) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers) ---
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f_min(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::minimum(sf::Format::F32, a, b, env));
}
uint32_t f_max(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::maximum(sf::Format::F32, a, b, env));
}
uint32_t f_from(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
bool nonzero(float value) { return (bits_of(value) & 0x7FFFFFFFu) != 0; }
bool finite(uint32_t bits) { return (bits & 0x7F800000u) != 0x7F800000u; }

uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}
uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store16(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
}

// The colour factor of 11.5 for an interface factor; false for the dual-source ones (kFeature2DualSourceBlend is not offered).
bool blend_factor(g::BlendFactor f, uint8_t* out) {
  namespace c = desc::blend_factor_color;
  static constexpr uint8_t kFactors[] = {c::kZero,        c::kOne,          c::kSrcColor,     c::kInvSrcColor,  c::kSrcAlpha,
                                         c::kInvSrcAlpha, c::kDstColor,     c::kInvDstColor,  c::kDstAlpha,     c::kInvDstAlpha,
                                         c::kSrcAlphaSat, c::kConstColor,   c::kInvConstColor, c::kConstAlpha,  c::kInvConstAlpha};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
uint8_t blend_func(g::BlendOp op) {
  namespace b = desc::blend_func;
  static constexpr uint8_t kOps[] = {b::kAdd, b::kSubtract, b::kReverseSubtract, b::kMin, b::kMax};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < sizeof(kOps) / sizeof(kOps[0]) ? kOps[index] : b::kAdd;
}
uint8_t stencil_op(g::StencilOp op) {
  namespace s = desc::stencil_op;
  static constexpr uint8_t kOps[] = {s::kKeep, s::kZero, s::kReplace, s::kIncr, s::kDecr, s::kInvert, s::kIncrWrap, s::kDecrWrap};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < sizeof(kOps) / sizeof(kOps[0]) ? kOps[index] : s::kKeep;
}
// The interface's comparison order is the hardware's (Never .. Always, 0-7).
uint8_t compare(g::CompareOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7u); }
StencilFace stencil_face(const g::StencilState& s) {
  StencilFace f;
  f.func = compare(s.compare);
  f.fail = stencil_op(s.fail_op);
  f.depth_fail = stencil_op(s.depth_fail_op);
  f.pass = stencil_op(s.pass_op);
  f.reference = s.reference;
  f.mask = s.compare_mask;
  f.write_mask = s.write_mask;
  return f;
}
bool wrap_mode(g::AddressMode m, Wrap* out) {
  switch (m) {
    case g::AddressMode::Repeat: *out = Wrap::Repeat; return true;
    case g::AddressMode::ClampToEdge: *out = Wrap::ClampToEdge; return true;
    case g::AddressMode::MirrorRepeat: *out = Wrap::MirrorRepeat; return true;
    case g::AddressMode::ClampToBorder: *out = Wrap::ClampToBorder; return true;
    case g::AddressMode::MirrorOnce: *out = Wrap::MirrorClampToEdge; return true;
  }
  return false;
}
uint32_t vertex_components(g::VertexFormat f) {
  switch (f) {
    case g::VertexFormat::Float1: return 1;
    case g::VertexFormat::Float2: return 2;
    case g::VertexFormat::Float3: return 3;
    case g::VertexFormat::Float4: return 4;
    default: return 0;   // kFeatureVertexFormats is not offered
  }
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",       "not recorded",  "bad pass",       "bad draw",   "texture refused", "too large",
                                           "out of memory", "submit refused", "job failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- resources ------------------------------------------------------------------------------------------------------------------------------

// Memory of the device's address space, given back when the object goes.
class GdMemory {
 public:
  GdMemory() = default;
  ~GdMemory() { release(); }
  GdMemory(const GdMemory&) = delete;
  GdMemory& operator=(const GdMemory&) = delete;
  [[nodiscard]] bool allocate(IMaliUtgardMemory& memory, MaliUtgardAddressSpace& space, uint64_t bytes) {
    release();
    if (bytes == 0 || bytes > 0xFFFF'F000ull) [[unlikely]] return false;
    if (!memory.create_buffer(space, bytes, &buffer_)) [[unlikely]] return false;
    memory_ = &memory;
    return true;
  }
  void release() {
    if (memory_ && buffer_.valid()) memory_->destroy_buffer(buffer_);
    memory_ = nullptr;
  }
  const MaliUtgardBuffer& buffer() const { return buffer_; }
  ByteView view() const { return buffer_.view(); }
  uint32_t va() const { return buffer_.va; }

 private:
  IMaliUtgardMemory* memory_ = nullptr;
  MaliUtgardBuffer buffer_;
};

class MaliUtgardGdBuffer final : public g::IBuffer {
 public:
  explicit MaliUtgardGdBuffer(uint64_t size) : size_(size) {}
  [[nodiscard]] bool init(IMaliUtgardMemory& memory, MaliUtgardAddressSpace& space) { return size_ <= 0xFFFF'0000ull && memory_.allocate(memory, space, size_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.buffer().clean(); }
  uint32_t va() const { return memory_.va(); }
  ConstByteView bytes() const { return memory_.view().first(size_); }

 private:
  uint64_t size_;
  GdMemory memory_;
};

class MaliUtgardGdImage final : public g::IImage {
 public:
  explicit MaliUtgardGdImage(const g::ImageDesc& desc) : desc_(desc) {}

  [[nodiscard]] bool init(IMaliUtgardMemory& memory, MaliUtgardAddressSpace& space) {
    const g::ImageDesc& d = desc_;
    const bool colour = d.format == g::Format::B8G8R8A8Unorm || d.format == g::Format::R8G8B8A8Unorm;
    if (!(colour || depth()) || d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension ||
        (d.samples != 1 && d.samples != 4) || d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.centre_samples ||
        (d.stencil && !depth())) [[unlikely]]
      return false;
    // A 4x image is an attachment alone (11.11: MSAA 4x): drawn into, reloaded per sample and resolved, never sampled, presented or read by pixels.
    if (d.samples == 4 && d.usage != g::kImageColorAttachment && d.usage != g::kImageDepthAttachment) [[unlikely]] return false;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (kFeature2DepthTextures is not offered)
    } else if ((d.usage & ~uint32_t{g::kImageColorAttachment | g::kImagePresent | g::kImageSampled}) != 0 || d.usage == 0) [[unlikely]] {
      return false;
    }
    // A colour or depth attachment is linear (WB layout 0, the reload texture's stride); an image only sampled is 16x16 u-interleaved (9.6). The
    // rows and the columns are kept to whole tiles, so the write-back of the last tile row and column stays inside the memory.
    tiled_ = !depth() && (d.usage & (g::kImageColorAttachment | g::kImagePresent)) == 0;
    // With 4 samples the surface is repeated per sample, mrt_pitch apart (9.6, Mesa's miptree).
    SurfaceShape shape;
    shape.width = d.extent.width, shape.height = d.extent.height, shape.bytes_per_pixel = 4;
    shape.layout = tiled_ ? Layout::Tiled : Layout::Linear;
    Miptree tree;
    if (!plan_miptree(shape, 1, 1, 1, d.samples, true, &tree) || tree.mrt_pitch > 0xFFFF'FFFFull || tree.total_bytes > 0xFFFF'F000ull) [[unlikely]]
      return false;
    stride_ = static_cast<uint32_t>(surface_stride(shape));
    mrt_pitch_ = static_cast<uint32_t>(tree.mrt_pitch);
    return memory_.allocate(memory, space, tree.total_bytes) && (memory_.view().fill(0), memory_.buffer().clean(), true);
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || samples() != 1 || out.size() < count) [[unlikely]] return false;
    memory_.buffer().invalidate();
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y)
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load32(bytes, offset(x, y)));
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || samples() != 1 || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y)
      for (uint32_t x = 0; x < desc_.extent.width; ++x) store32(bytes, offset(x, y), to_argb(pixels[uint64_t{y} * desc_.extent.width + x]));
    memory_.buffer().clean();
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  bool stencil() const { return desc_.stencil; }
  bool tiled() const { return tiled_; }
  uint32_t samples() const { return desc_.samples; }
  uint32_t mrt_pitch() const { return mrt_pitch_; }
  // For the tests: the memory word of pixel (x, y) of sample `sample` as 0xAARRGGBB (colour) or depth | stencil << 24 (Z24S8).
  bool sample_word(uint32_t x, uint32_t y, uint32_t sample, uint32_t* out) {
    if (x >= desc_.extent.width || y >= desc_.extent.height || sample >= desc_.samples) [[unlikely]] return false;
    memory_.buffer().invalidate();
    const uint32_t word = load32(memory_.view(), uint64_t{sample} * mrt_pitch_ + offset(x, y));
    *out = depth() ? word : to_argb(word);
    return true;
  }
  uint32_t usage() const { return desc_.usage; }
  uint32_t va() const { return memory_.va(); }
  uint32_t stride() const { return stride_; }
  RenderFormat render_format() const {
    return depth() ? RenderFormat::Z24S8 : desc_.format == g::Format::B8G8R8A8Unorm ? RenderFormat::Bgra8 : RenderFormat::Rgba8;
  }
  // The texture of the image (11.6): RGBA8888 with R/B swapped for R8G8B8A8 (Mesa), one level.
  TextureDesc texture() const {
    TextureDesc t;
    t.format = desc::texel_format::kRgba8888;
    t.swap_rb = desc_.format == g::Format::R8G8B8A8Unorm;
    t.width = desc_.extent.width;
    t.height = desc_.extent.height;
    t.tiled = tiled_;
    t.stride = tiled_ ? 0 : stride_;
    t.levels = 1;
    t.mip_va[0] = va();
    return t;
  }

 private:
  uint64_t offset(uint32_t x, uint32_t y) const { return tiled_ ? tiled_offset(x, y, stride_, 4) : uint64_t{y} * stride_ + uint64_t{x} * 4; }
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  bool tiled_ = false;
  uint32_t stride_ = 0;
  uint32_t mrt_pitch_ = 0;
  GdMemory memory_;
};

class MaliUtgardGdShaderModule final : public g::IShaderModule {
 public:
  MaliUtgardGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : literals(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  GdMemory code;
  gpu::ShaderMetadata metadata;
  ByteBuffer literals;   // vertex: the compiler's literal rows (ShaderUniform::Kind::Literal words), as the uniform buffer holds them

 private:
  g::ShaderStage stage_;
};

// A stream the vertex program reads (IN[i] is stream i).
struct GdStream {
  bool fed = false;            // an attribute of the pipeline feeds it (else a dummy descriptor)
  uint8_t slot = 0;
  uint32_t offset = 0, stride = 0, components = 0;
};

class MaliUtgardGdPipeline final : public g::IPipeline {
 public:
  const MaliUtgardGdShaderModule* vs = nullptr;
  const MaliUtgardGdShaderModule* fs = nullptr;
  GdStream streams[kMaxAttributes];
  uint32_t stream_count = 0;
  // The GP output slot of each varying descriptor 1..n (the vertex program's numbering): the fragment program's vec4 slots first, then the
  // outputs it does not read.
  uint8_t slot_of[kMaxVaryingDescriptors] = {};
  uint32_t vs_varyings = 0, slots = 0, fs_varyings = 0;
  bool point_size = false;   // the vertex program writes gl_PointSize
  uint32_t fixed_point_size = kFloatOne;
  GpUniformLayout uniforms;
  uint32_t fs_rows = 0;      // float16 uniform rows of the fragment program
  uint32_t texture_count = 0;
  uint32_t stack_slots = 0;
  bool cull_front = false, cull_back = false, front_ccw = true;
  bool multisample = false, alpha_to_coverage = false;   // on a 4x pass (GraphicsPipelineDesc::multisample, alpha_to_coverage)
  RenderStateDesc rsw;       // everything but the per-draw addresses
};

// --- the device ---------------------------------------------------------------------------------------------------------------------------

struct MaliUtgardGraphicsDevice::DrawState {
  const MaliUtgardGdPipeline* pipeline = nullptr;
  const MaliUtgardGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const MaliUtgardGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  MaliUtgardGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct MaliUtgardGraphicsDevice::Part {
  uint32_t vs_used = 0, plbu_used = 0;   // bytes of the lists written
  uint32_t draws = 0;
  uint32_t stack_slots = 0;
  bool triangles_since_guard = false;    // DX920 716303
};

struct MaliUtgardGraphicsDevice::Pass {
  MaliUtgardGdImage* colour = nullptr;
  MaliUtgardGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t samples = 1;   // 4: every attachment is a 4x image
  FrameGeometry geometry;
  bool clear_colour = false, clear_depth = false, clear_stencil = false;
  ClearValues clear;
  bool loaded = false;   // a part ran: the next one loads every target
  Part part;
};

// One VS draw and its PLBU draw.
struct MaliUtgardGraphicsDevice::Chunk {
  PrimitiveMode mode = PrimitiveMode::Triangles;
  int64_t base = 0;          // the element of vertex 0 in the vertex buffers
  uint32_t vertices = 0;     // VS vertices
  uint32_t count = 0;        // PLBU vertices (indices)
  bool indexed = false;
  uint32_t index_va = 0, index_size = 0, min_index = 0;
  bool own_indices = false;  // 0 .. count - 1 written into the data region (points with per-vertex sizes)
};

MaliUtgardGraphicsDevice::MaliUtgardGraphicsDevice(allocators::IAllocator& allocator, MaliUtgardDevice& device, const GdLimits& limits)
    : allocator_(allocator), device_(device), limits_(limits), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      recorders_(allocator) {
  if (limits_.list_bytes < 4096 || limits_.list_bytes > kGdListBytes) limits_.list_bytes = kGdListBytes;
  limits_.list_bytes &= ~7u;
  const uint64_t least = 2ull * limits_.list_bytes + 64 * 1024;
  if (limits_.job_bytes < least || limits_.job_bytes > kGdJobBytes) limits_.job_bytes = kGdJobBytes;
  limits_.job_bytes = (limits_.job_bytes + 4095) & ~uint64_t{4095};
  if (limits_.max_draws == 0 || limits_.max_draws > kMaxDrawsPerJob) limits_.max_draws = kMaxDrawsPerJob;
}

MaliUtgardGraphicsDevice::~MaliUtgardGraphicsDevice() { release_device_memory(); }

void MaliUtgardGraphicsDevice::release_device_memory() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  plb_.destroy();
  if (job_.valid()) device_.destroy_buffer(job_);
  if (static_.valid()) device_.destroy_buffer(static_);
  if (resolve_program_.valid()) device_.destroy_buffer(resolve_program_);
  if (space_) (void)device_.destroy_address_space(space_);
  backend_ = UniquePointer<MaliUtgardShaderBackend>();
  ready_ = false;
}

bool MaliUtgardGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started() || device_.lost(Pipe::Gp) || device_.lost(Pipe::Pp)) [[unlikely]] return false;
  const Topology& t = device_.topology();
  erratum_716303_ = erratum_points_after_degenerate(device_.pp_version());
  erratum_724627_ = erratum_last_attribute_stream(device_.gp_version());
  use_dlbu_ = t.has_broadcast && limits_.dlbu;
  max_blocks_ = max_blocks(t.model, Soc::Generic);
  (void)name_.assign("Arm ");
  (void)name_.append(product_name(pp_product(decode_version(device_.pp_version()).product_id)));
  (void)name_.append(" (Utgard)");
  backend_ = UniquePointer<MaliUtgardShaderBackend>::make(allocator_, allocator_);
  bool ok = backend_ && device_.create_address_space(&space_) && space_;
  ok = ok && device_.create_buffer(*space_, kStaticBufferBytes, &static_) && write_static_buffer(static_.view(), static_.va);
  if (ok) static_.clean();
  ok = ok && device_.create_buffer(*space_, limits_.job_bytes, &job_);
  ok = ok && plb_.create(device_, *space_, max_blocks_, 1, HeapKind::Growable, kDefaultGrowableHeapBytes);
  ok = ok && compile_resolve_program();
  if (!ok) [[unlikely]] {
    release_device_memory();
    return false;
  }
  ready_ = true;
  return true;
}

// The fragment program of resolve(): the average of texture units 0-3 (the four per-sample copies) at varying 0.
namespace {
constexpr const char kResolveProgram[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\nDCL SAMP[1]\nDCL SAMP[2]\nDCL SAMP[3]\n"
    "DCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\nDCL SVIEW[2], 2D, FLOAT\nDCL SVIEW[3], 2D, FLOAT\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] FLT32 { 0.2500, 0.2500, 0.2500, 0.2500 }\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "1: TEX TEMP[1], IN[0], SAMP[1], 2D\n"
    "2: ADD TEMP[0], TEMP[0], TEMP[1]\n"
    "3: TEX TEMP[1], IN[0], SAMP[2], 2D\n"
    "4: ADD TEMP[0], TEMP[0], TEMP[1]\n"
    "5: TEX TEMP[1], IN[0], SAMP[3], 2D\n"
    "6: ADD TEMP[0], TEMP[0], TEMP[1]\n"
    "7: MUL OUT[0], TEMP[0], IMM[0]\n"
    "8: END\n";
}  // namespace

bool MaliUtgardGraphicsDevice::compile_resolve_program() {
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(kResolveProgram);
  gpu::ShaderBinary binary(allocator_);
  if (backend_->compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] return false;
  const gpu::ShaderMetadata& m = binary.metadata;
  // Four samplers, one varying, no spills and no uniforms: what write_resolve_draw's render state describes.
  if (m.target[pp_target::kStackSlots] != 0 || m.constant_rows != 0 || m.samplers_used != 0xF || m.target[pp_target::kVaryingCount] != 1 ||
      binary.code.size() == 0) [[unlikely]]
    return false;
  if (!device_.create_buffer(*space_, binary.code.size(), &resolve_program_)) [[unlikely]] return false;
  if (!resolve_program_.view().first(binary.code.size()).copy_from(binary.code.view())) [[unlikely]] return false;
  resolve_program_.clean();
  resolve_first_length_ = m.target[pp_target::kFirstInstructionWords];
  resolve_color_register_ = static_cast<uint8_t>(m.target[pp_target::kColorRegister]);
  return true;
}

g::DeviceInfo MaliUtgardGraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureAddressModes | g::kFeatureMultisample;
  info.sample_counts = 1u << 1 | 1u << 4;   // 11.11: MSAA 4x
  info.limits.vertex_attributes = kMaxAttributes;
  info.limits.varyings = kGdVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = 1;
  info.limits.vertex_buffers = kGdVertexBuffers;
  info.limits.stencil = true;
  info.blend_constant = true;
  return info;
}

uint32_t MaliUtgardGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const MaliUtgardGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint32_t MaliUtgardGraphicsDevice::gpu_address(const g::IImage* image) const {
  const MaliUtgardGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
bool MaliUtgardGraphicsDevice::image_tiled(const g::IImage* image) const {
  const MaliUtgardGdImage* i = owned(images_, image);
  return i && i->tiled();
}
bool MaliUtgardGraphicsDevice::sample_word(const g::IImage* image, uint32_t x, uint32_t y, uint32_t sample, uint32_t* out) {
  MaliUtgardGdImage* i = owned(images_, image);
  return i && i->sample_word(x, y, sample, out);
}

g::IBuffer* MaliUtgardGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  MaliUtgardGdBuffer* buffer = buffers_.emplace(size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init(device_, *space_)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void MaliUtgardGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (MaliUtgardGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

g::IImage* MaliUtgardGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  MaliUtgardGdImage* image = images_.emplace(desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init(device_, *space_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void MaliUtgardGraphicsDevice::destroy_image(g::IImage* image) {
  if (MaliUtgardGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

g::IShaderModule* MaliUtgardGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (!desc.tgsi || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment)) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  const StringView text(desc.tgsi);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = text;
  gpu::ShaderBinary binary(allocator_);
  if (backend_->compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  MaliUtgardGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  bool placed = module->code.allocate(device_, *space_, binary.code.size()) && module->code.view().first(binary.code.size()).copy_from(binary.code.view());
  for (uint64_t i = 0; placed && i < binary.uniforms.count(); ++i) {
    const gpu::ShaderUniform& u = binary.uniforms[i];
    placed = u.kind == gpu::ShaderUniform::Kind::Literal && module->literals.put32(u.bits);   // (the back ends emit literal rows alone)
  }
  if (!placed) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  module->code.buffer().clean();
  module->metadata = binary.metadata;
  return module;
}
void MaliUtgardGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (MaliUtgardGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

g::IPipeline* MaliUtgardGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const MaliUtgardGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const MaliUtgardGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Stages, outputs and state of features this device does not offer.
  const bool unsupported = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.tessellation_stores ||
                           desc.geometry_stores || desc.vertex_stores || desc.fragment_stores ||
                           desc.logic_op_enable || desc.clip_distances || desc.cull_distances || desc.conservative ||
                           desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || !desc.depth_clip || desc.forced_samples != 0 ||
                           nonzero(desc.depth_bias.constant) || nonzero(desc.depth_bias.slope) || nonzero(desc.depth_bias_slope) ||
                           nonzero(desc.depth_bias_units) || desc.line_mode != g::LineMode::Aliased || desc.provoking_last || desc.independent_blend ||
                           desc.color_target_count != 1 || desc.blend.uses_dual_source();
  if (unsupported || desc.texture_count > kGdTextureUnits || desc.attribute_count > g::kMaxVertexAttributes || desc.varying_count > kGdVaryings)
      [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& vm = vs->metadata;
  const gpu::ShaderMetadata& fm = fs->metadata;
  if ((fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return nullptr;   // units the pipeline does not declare

  MaliUtgardGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&](const char* why) -> g::IPipeline* {
    shader_message_ = why;
    (void)pipelines_.erase(p);
    return nullptr;
  };
  p->vs = vs;
  p->fs = fs;
  p->texture_count = desc.texture_count;

  // Streams 0 .. n-1: the attribute at location i feeds stream i; a stream below n the program does not read gets a dummy descriptor.
  p->stream_count = vm.target[gp_target::kAttributeCount];
  if (p->stream_count > kMaxAttributes) [[unlikely]] return refuse("more attribute streams than descriptors");
  for (uint32_t i = 0; i < p->stream_count; ++i) {
    if (!((vm.attributes_used >> i) & 1u)) continue;
    const g::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot >= kGdVertexBuffers || attribute->per_instance) [[unlikely]]
      return refuse("a vertex shader input without a per-vertex attribute");
    GdStream& s = p->streams[i];
    s.components = vertex_components(attribute->format);
    if (s.components == 0 || attribute->offset > 0x7FFF'FFFFu) [[unlikely]] return refuse("a vertex format other than Float1 to Float4");
    s.fed = true;
    s.slot = attribute->slot;
    s.offset = attribute->offset;
    s.stride = attribute->slot == 0 ? desc.vertex_stride : desc.slot_strides[attribute->slot];
    if (s.stride > kMaxDescriptorStride) [[unlikely]] return refuse("a vertex stride the descriptor cannot hold");
  }

  // Varyings: the fragment program's slot n reads the vertex output of the same semantic; outputs it does not read follow its slots.
  p->vs_varyings = vm.target[gp_target::kVaryingCount];
  p->fs_varyings = fm.target[pp_target::kVaryingCount];
  p->point_size = vm.target[gp_target::kPointSize] != 0;
  if (p->vs_varyings > kMaxVaryings || p->fs_varyings > kMaxVaryings) [[unlikely]] return refuse("more than 12 varyings");
  bool slot_written[kMaxVaryings] = {};
  bool descriptor_linked[kMaxVaryingDescriptors] = {};
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= p->fs_varyings) [[unlikely]] return refuse("a fragment input outside the varying slots");
    bool found = false;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.semantic != in.semantic || out.semantic_index != in.semantic_index || out.location == 0 || out.location > p->vs_varyings) continue;
      p->slot_of[out.location] = static_cast<uint8_t>(in.location);
      descriptor_linked[out.location] = true;
      slot_written[in.location] = true;
      found = true;
    }
    if (!found) [[unlikely]] return refuse("the fragment shader reads a varying the vertex shader does not write");
  }
  for (uint32_t s = 0; s < p->fs_varyings; ++s)
    if (!slot_written[s]) [[unlikely]] return refuse("a varying slot of the fragment shader without a vertex output");
  p->slots = p->fs_varyings;
  for (uint32_t d = 1; d <= p->vs_varyings; ++d) {
    if (descriptor_linked[d]) continue;
    if (p->slots >= kMaxVaryings) [[unlikely]] return refuse("more than 12 varyings");
    p->slot_of[d] = static_cast<uint8_t>(p->slots++);
  }
  {
    GpOutputLayout probe;
    VaryingFormat formats[kMaxVaryings];
    if (!plan_gp_outputs(1, ArrayView<const VaryingFormat>(formats, p->slots), p->point_size, &probe)) [[unlikely]]
      return refuse("the vertex outputs do not fit a GP output record");
  }
  // The point size of points whose vertex program does not write gl_PointSize (LOW_PRIM_SIZE), within 1 .. 100 (11.11).
  const uint32_t size = bits_of(desc.points.size);
  p->fixed_point_size = finite(size) ? f_max(f_min(size, kFloat100), kFloatOne) : kFloatOne;

  // Uniforms: the vertex program's buffer (11.2) and the fragment program's float16 rows.
  if (!plan_gp_uniforms(vm.target[gp_target::kApplicationVec4], vm.target[gp_target::kConstantVec4], &p->uniforms) ||
      p->uniforms.viewport_vec4 != vm.target[gp_target::kViewportVec4] || vs->literals.size() != uint64_t{p->uniforms.total_vec4 - p->uniforms.constants_vec4} * 16) [[unlikely]]
    return refuse("the vertex shader's uniforms do not fit the GP uniform buffer");
  p->fs_rows = fm.constant_rows;
  if (p->fs_rows > kGdPushConstantBytes / 16) [[unlikely]] return refuse("more fragment constants than push constants");
  p->stack_slots = fm.target[pp_target::kStackSlots];

  // Rasterizer: culling and winding as seen on the screen.
  p->cull_back = desc.cull_mode == g::CullMode::Back;
  p->cull_front = desc.cull_mode == g::CullMode::Front;
  p->front_ccw = desc.front_face == g::FrontFace::CounterClockwise;
  p->multisample = desc.multisample;
  p->alpha_to_coverage = desc.multisample && desc.alpha_to_coverage;

  // The render state word, without the per-draw addresses.
  RenderStateDesc& r = p->rsw;
  const g::BlendState& b = desc.blend;
  if (b.custom) {
    r.blend = b.enable;
    if (!blend_factor(b.src_color, &r.rgb_src) || !blend_factor(b.dst_color, &r.rgb_dst) || !blend_factor(b.src_alpha, &r.alpha_src) ||
        !blend_factor(b.dst_alpha, &r.alpha_dst)) [[unlikely]]
      return refuse("a dual-source blend factor");
    r.rgb_func = blend_func(b.color_op);
    r.alpha_func = blend_func(b.alpha_op);
    r.color_mask = b.write_mask & 0xF;
    for (uint32_t k = 0; k < 4; ++k) r.blend_constant[k] = bits_of(b.constant[k]);
  } else if (desc.alpha_blend) {
    r.blend = true;
    r.rgb_src = r.alpha_src = desc::blend_factor_color::kSrcAlpha;
    r.rgb_dst = r.alpha_dst = desc::blend_factor_color::kInvSrcAlpha;
  }
  r.depth_test = desc.depth_test;
  r.depth_write = desc.depth_test && desc.depth_write;
  r.depth_func = compare(desc.depth_compare);
  r.stencil = desc.stencil.enable;
  r.front = stencil_face(desc.stencil);
  r.two_sided = desc.stencil.enable && desc.separate_back_stencil;
  r.back = stencil_face(desc.separate_back_stencil ? desc.back_stencil : desc.stencil);
  r.shader_va = fs->code.va();
  r.first_instruction_length = fm.target[pp_target::kFirstInstructionWords];
  r.color_register = static_cast<uint8_t>(fm.target[pp_target::kColorRegister]);
  r.writes_depth = fm.writes_depth;
  r.depth_register = fm.writes_depth ? static_cast<uint8_t>(fm.target[pp_target::kDepthRegister]) : 0;
  r.discards = fm.discards;
  r.varying_count = p->fs_varyings;
  for (uint32_t s = 0; s < p->fs_varyings; ++s) r.varying_types[s] = desc::varying_type::kVec4Fp32;
  r.front_ccw = p->front_ccw;
  r.sampler_count = desc.texture_count;
  // Checked once here: everything the draws add is an aligned address.
  uint32_t words[kRswWords];
  RenderStateDesc check = r;
  check.varyings_va = check.uniforms_va = check.textures_va = 0;
  if (build_render_state(check, ArrayView<uint32_t>(words, kRswWords)) != RswError::None) [[unlikely]] return refuse("a render state the RSW cannot hold");
  return p;
}
void MaliUtgardGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  if (MaliUtgardGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

g::ICommandBuffer* MaliUtgardGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void MaliUtgardGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (MaliUtgardGdCommands* c = owned(recorders_, commands)) (void)recorders_.erase(c);
}

// --- parts ------------------------------------------------------------------------------------------------------------------------------

bool MaliUtgardGraphicsDevice::take(uint32_t bytes, uint32_t alignment, ByteView* out, uint32_t* va) {
  const uint32_t data_start = 2 * limits_.list_bytes;
  const uint32_t region = static_cast<uint32_t>(limits_.job_bytes) - data_start;
  const uint32_t at = align_up(data_used_, alignment);
  if (at > region || bytes > region - at) return false;   // full: the caller runs the part and tries again
  *out = job_.view().subview(uint64_t{data_start} + at, bytes);
  *va = job_.va + data_start + at;
  data_used_ = at + bytes;
  return true;
}

bool MaliUtgardGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  for (uint32_t n = 0; n + 1 < g::kMaxColorTargets; ++n)
    if (pass.extra_colors[n]) [[unlikely]] return fail(GdFailure::BadPass);   // one colour target (kFeatureMultipleTargets is not offered)
  if (pass.color) {
    p.colour = owned(images_, pass.color);
    if (!p.colour || p.colour->depth() || !(p.colour->usage() & g::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth()) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (!p.colour && !p.depth) [[unlikely]] return fail(GdFailure::BadPass);
  const g::Extent2D extent = p.colour ? p.colour->extent() : p.depth->extent();
  if (p.colour && p.depth &&
      (p.depth->extent().width != extent.width || p.depth->extent().height != extent.height || p.depth->samples() != p.colour->samples())) [[unlikely]]
    return fail(GdFailure::BadPass);
  p.samples = p.colour ? p.colour->samples() : p.depth->samples();
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n)
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  p.width = extent.width;
  p.height = extent.height;
  if (!compute_geometry(p.width, p.height, max_blocks_, &p.geometry)) [[unlikely]] return fail(GdFailure::BadPass);
  p.clear_colour = pass.clear_color && p.colour;
  p.clear_depth = pass.clear_depth && p.depth;
  p.clear_stencil = pass.clear_stencil && p.depth && p.depth->stencil();
  p.clear.color[0] = bits_of(pass.clear_color_value.x);
  p.clear.color[1] = bits_of(pass.clear_color_value.y);
  p.clear.color[2] = bits_of(pass.clear_color_value.z);
  p.clear.color[3] = bits_of(pass.clear_color_value.w);
  p.clear.depth = bits_of(pass.clear_depth_value);
  p.clear.stencil = p.clear_stencil ? pass.clear_stencil_value : 0;
  return start_part(p);
}

// The job head and what the part draws before the application's draws: the reloads of the targets it keeps (11.10), and the plane of the
// depth/stencil buffer that is cleared when the other is kept.
bool MaliUtgardGraphicsDevice::start_part(Pass& p) {
  p.part = Part();
  data_used_ = 0;
  const ByteView plbu_list = job_.view().subview(limits_.list_bytes, limits_.list_bytes - kCommandBytes);   // (END always fits)
  CommandWriter plbu(plbu_list);
  PlbSet& set = plb_.set(0);
  if (!write_plbu_job_head(plbu, p.geometry, set.pointer_array_va())) [[unlikely]] return fail(GdFailure::TooLarge);
  const uint32_t static_va = static_.va;
  const bool multisample = p.samples > 1;
  // A 4x target is reloaded one sample at a time: the copy of sample s with the sample mask 1 << s (11.10).
  if (p.colour && (p.loaded || !p.clear_colour)) {
    for (uint32_t sample = 0; sample < p.samples; ++sample) {
      ByteView scratch;
      uint32_t va;
      ReloadDesc r;
      r.static_va = static_va;
      r.w = p.width, r.h = p.height;
      r.geometry = p.geometry;
      r.multisample = multisample;
      r.sample = sample;
      r.texture = p.colour->texture();
      r.texture.mip_va[0] = p.colour->va() + sample * p.colour->mrt_pitch();
      if (!take(kReloadScratchBytes, 64, &scratch, &va) || write_reload_draw(r, scratch, va, plbu) != DrawResult::Written) [[unlikely]]
        return fail(GdFailure::TooLarge);
    }
  }
  if (p.depth) {
    const bool keep_depth = p.loaded || !p.clear_depth;
    const bool keep_stencil = p.depth->stencil() && (p.loaded || !p.clear_stencil);
    if (keep_depth || keep_stencil) {
      ByteView scratch;
      uint32_t va;
      for (uint32_t sample = 0; sample < p.samples; ++sample) {
        ReloadDesc r;
        r.static_va = static_va;
        r.w = p.width, r.h = p.height;
        r.geometry = p.geometry;
        r.depth_stencil = true;
        r.multisample = multisample;
        r.sample = sample;
        r.texture.width = p.width, r.texture.height = p.height;
        r.texture.stride = p.depth->stride();
        r.texture.mip_va[0] = p.depth->va() + sample * p.depth->mrt_pitch();
        if (!take(kReloadScratchBytes, 64, &scratch, &va) || write_reload_draw(r, scratch, va, plbu) != DrawResult::Written) [[unlikely]]
          return fail(GdFailure::TooLarge);
      }
      // The plane the pass clears while the other is kept: a fill draw writes the clear value over the reloaded one.
      for (uint32_t plane = 0; plane < 2; ++plane) {
        const bool clear_plane = plane == 0 ? !keep_depth : (p.depth->stencil() && !keep_stencil);
        if (!clear_plane) continue;
        FillDesc f;
        f.static_va = static_va;
        f.geometry = p.geometry;
        f.w = p.width, f.h = p.height;
        f.write_depth = plane == 0;
        f.depth = p.clear.depth;
        f.write_stencil = plane == 1;
        f.stencil = p.clear.stencil;
        f.multisample = multisample;
        if (!take(kFillScratchBytes, 64, &scratch, &va) || write_fill_draw(f, scratch, va, plbu) != DrawResult::Written) [[unlikely]]
          return fail(GdFailure::TooLarge);
      }
    }
  }
  if (!plbu.ok()) [[unlikely]] return fail(GdFailure::TooLarge);
  p.part.plbu_used = static_cast<uint32_t>(plbu.bytes());
  return true;
}

bool MaliUtgardGraphicsDevice::wait_job(const MaliUtgardJobHandle& handle) {
  const driver::FenceStatus status = device_.wait(handle, kGdWaitUs);
  const JobFailure why = device_.failure(handle);
  if (status != driver::FenceStatus::Done || why != JobFailure::None) [[unlikely]] {
    if (failure_ == GdFailure::None) last_job_failure_ = why, last_job_pipe_ = handle.pipe, last_wait_ = status;
    return fail(GdFailure::JobFailed);
  }
  return true;
}

bool MaliUtgardGraphicsDevice::run_part(Pass& p) {
  Part& part = p.part;
  const ByteView vs_list = job_.view().first(limits_.list_bytes);
  const ByteView plbu_list = job_.view().subview(limits_.list_bytes, limits_.list_bytes);
  {
    CommandWriter end(plbu_list.subview(part.plbu_used, kCommandBytes));
    write_plbu_end(end);
    if (!end.ok()) [[unlikely]] return fail(GdFailure::TooLarge);
    part.plbu_used += kCommandBytes;
  }
  (void)vs_list;
  PlbSet& set = plb_.set(0);
  const FrameGeometry& geo = p.geometry;

  // The PP job's memory: the tile streams (Mali-400) and the fragment stacks.
  const Topology& t = device_.topology();
  const uint32_t pp_count = t.pp_count;
  PpSubmit pp;
  pp.space = space_.get();
  pp.pp_count = pp_count;
  pp.use_dlbu = use_dlbu_;
  if (use_dlbu_) {
    if (!dlbu_job_for(geo, set.plb_va(), &pp.dlbu)) [[unlikely]] return fail(GdFailure::BadPass);
  } else {
    TileStreamLayout layout;
    ByteView streams;
    uint32_t streams_va;
    const TileRect whole = TileRect::whole(geo);
    if (!plan_tile_streams(geo, whole, pp_count, &layout) || !take(layout.total_bytes, kTileStreamAlignment, &streams, &streams_va) ||
        !write_tile_streams(geo, whole, set.plb_va(), layout, streams)) [[unlikely]]
      return fail(GdFailure::TooLarge);
    for (uint32_t k = 0; k < pp_count; ++k) pp.tile_lists[k] = streams_va + layout.offset[k];
  }
  const uint32_t slots = part.stack_slots;
  ByteView stack;
  uint32_t stack_va = 0;
  if (slots) {
    if (!take(pp_stack_bytes(slots, pp_count), 64, &stack, &stack_va)) [[unlikely]] return fail(GdFailure::TooLarge);
  } else {
    stack_va = static_.va;   // (no spills: the stack is never touched, any aligned address does)
  }
  for (uint32_t k = 0; k < pp_count; ++k) pp.stacks[k] = pp_stack_address(stack_va, slots, k);

  PpFrameDesc fd;
  fd.geometry = geo;
  fd.background_rsw_va = static_.va + kStaticRswOffset;
  fd.clear = p.clear;
  fd.tilebuffer_layout = render_format_info(p.colour ? p.colour->render_format() : RenderFormat::Bgra8).tilebuffer_layout;
  fd.stack_va = stack_va;
  fd.stack_slots = slots;
  if (!build_pp_frame(fd, &pp.frame)) [[unlikely]] return fail(GdFailure::BadPass);
  uint32_t unit = 0;
  if (p.colour) {
    WriteBackTarget wb;
    wb.source = WbSource::Color;
    wb.format = p.colour->render_format();
    wb.va = p.colour->va();
    wb.stride = p.colour->stride();
    wb.tiled = p.colour->tiled();   // (a resolve into a sampled-only image)
    wb.width = p.width;
    wb.samples = p.colour->samples();
    wb.mrt_pitch = p.colour->mrt_pitch();
    if (!build_write_back(wb, pp.frame.wb[unit++])) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (p.depth) {
    WriteBackTarget wb;
    wb.source = WbSource::DepthStencil;
    wb.format = RenderFormat::Z24S8;
    wb.va = p.depth->va();
    wb.stride = p.depth->stride();
    wb.samples = p.depth->samples();
    wb.mrt_pitch = p.depth->mrt_pitch();
    if (!build_write_back(wb, pp.frame.wb[unit++])) [[unlikely]] return fail(GdFailure::BadPass);
  }
  job_.clean();

  GpSubmit gp;
  gp.space = space_.get();
  gp.heap = set.heap_for_submit();
  gp.job.vs_start = job_.va;
  gp.job.vs_end = job_.va + part.vs_used;
  gp.job.plbu_start = job_.va + limits_.list_bytes;
  gp.job.plbu_end = gp.job.plbu_start + part.plbu_used;
  gp.job.heap_start = set.heap_start();
  gp.job.heap_end = set.heap_end();
  MaliUtgardJobHandle gp_handle, pp_handle;
  if (device_.submit_gp(gp, &gp_handle) != SubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  pp.after_gp = gp_handle.fence;
  if (device_.submit_pp(pp, &pp_handle) != SubmitError::None) [[unlikely]] {
    (void)device_.wait(gp_handle, kGdWaitUs);
    return fail(GdFailure::SubmitRefused);
  }
  const bool rendered = wait_job(pp_handle);
  const bool geometry = wait_job(gp_handle);
  if (!rendered || !geometry) [[unlikely]] return false;
  ++parts_;
  p.loaded = true;
  return true;
}

// --- draws ------------------------------------------------------------------------------------------------------------------------------

MaliUtgardGraphicsDevice::Emit MaliUtgardGraphicsDevice::try_emit(Pass& p, const DrawState& s, const Chunk& chunk) {
  const MaliUtgardGdPipeline& pipe = *s.pipeline;
  const MaliUtgardGdShaderModule& vs = *pipe.vs;
  const gpu::ShaderMetadata& vm = vs.metadata;
  Part& part = p.part;
  if (part.draws >= limits_.max_draws) return Emit::Full;
  const uint32_t data_before = data_used_;
  auto full = [&]() {
    data_used_ = data_before;
    return Emit::Full;
  };

  // The viewport transform (the GP does it, 11.2) and the PLBU viewport and scissor (10.4).
  const uint32_t vx = s.has_viewport ? bits_of(s.viewport.x) : kFloatZero, vy = s.has_viewport ? bits_of(s.viewport.y) : kFloatZero;
  const uint32_t vw = s.has_viewport ? bits_of(s.viewport.width) : f_from(p.width);
  const uint32_t vh = s.has_viewport ? bits_of(s.viewport.height) : f_from(p.height);
  const uint32_t vmin = s.has_viewport ? bits_of(s.viewport.min_depth) : kFloatZero, vmax = s.has_viewport ? bits_of(s.viewport.max_depth) : kFloatOne;
  if (!finite(vx) || !finite(vy) || !finite(vw) || !finite(vh) || !finite(vmin) || !finite(vmax)) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;
  const uint32_t scale[3] = {f_mul(vw, kFloatHalf), f_mul(vh, kFloatHalf), f_sub(vmax, vmin)};
  const uint32_t translate[3] = {f_add(vx, scale[0]), f_add(vy, scale[1]), vmin};
  const Viewport viewport = plbu_viewport(scale[0], scale[1], translate[0], translate[1], chunk.mode, kFloatOne);
  Scissor scissor{0, 0, p.width, p.height};
  if (s.has_scissor) {
    const int64_t x0 = s.scissor.x, y0 = s.scissor.y;
    const int64_t x1 = x0 + s.scissor.width, y1 = y0 + s.scissor.height;
    auto clamp = [](int64_t v, uint32_t limit) { return static_cast<uint32_t>(v < 0 ? 0 : v > limit ? limit : v); };
    scissor = Scissor{clamp(x0, p.width), clamp(y0, p.height), clamp(x1, p.width), clamp(y1, p.height)};
  }
  scissor = clip_scissor(scissor, viewport, p.width, p.height);
  if (scissor.empty()) return Emit::Written;   // nothing of it is on screen

  // --- the vertex shader's memory
  // Uniforms (11.2).
  ByteView bytes;
  uint32_t uniforms_va = 0;
  if (pipe.uniforms.total_vec4) {
    if (!take(pipe.uniforms.bytes(), 16, &bytes, &uniforms_va)) return full();
    const uint64_t app_bytes = uint64_t{pipe.uniforms.application_vec4} * 16;
    const ConstByteView application = s.constants.at_most(app_bytes);
    if (!write_gp_uniforms(pipe.uniforms, application, scale, translate, vs.literals.view(), bytes)) [[unlikely]]
      return (void)fail(GdFailure::BadDraw), Emit::Failed;
  }
  // Attribute descriptors: one per stream (a shader without inputs gets one unused descriptor, 10.3).
  const uint32_t streams = pipe.stream_count ? pipe.stream_count : 1;
  ByteView descriptors;
  uint32_t attributes_va;
  if (!take(streams * 8, 16, &descriptors, &attributes_va)) return full();
  for (uint32_t i = 0; i < streams; ++i) {
    VertexDescriptor d;   // a dummy: the static positions, read at stride 0
    if (!attribute_descriptor(static_.va + kStaticPositionsOffset, 0, AttributeType::Float32, 4, &d)) [[unlikely]]
      return (void)fail(GdFailure::BadDraw), Emit::Failed;
    const GdStream& st = pipe.streams[i];
    if (i < pipe.stream_count && st.fed) {
      const MaliUtgardGdBuffer* buffer = s.vertex[st.slot];
      if (!buffer) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;
      const uint64_t element = uint64_t{st.components} * 4;
      const uint64_t start = s.vertex_offset[st.slot] + st.offset + static_cast<uint64_t>(chunk.base) * st.stride;
      const uint64_t last = start + uint64_t{chunk.vertices - 1} * st.stride;
      if (s.vertex_offset[st.slot] > buffer->size() || last > buffer->size() || element > buffer->size() - last) [[unlikely]]
        return (void)fail(GdFailure::BadDraw), Emit::Failed;
      const bool copy = erratum_724627_ && i + 1 == pipe.stream_count;
      if (copy) {
        // DX920 724627: the last stream read as vec4 with the default stride, so that no element crosses a 16-byte boundary.
        ByteView copied;
        uint32_t copied_va;
        if (!take(chunk.vertices * 16, 16, &copied, &copied_va)) return full();
        const ConstByteView source = buffer->bytes();
        for (uint32_t v = 0; v < chunk.vertices; ++v) {
          const uint64_t from = start + uint64_t{v} * st.stride;
          for (uint32_t c = 0; c < 4; ++c) store32(copied, uint64_t{v} * 16 + c * 4, c < st.components ? load32(source, from + c * 4) : c == 3 ? kFloatOne : kFloatZero);
        }
        if (!attribute_descriptor(copied_va, 16, AttributeType::Float32, 4, &d)) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;
        ++stream_copies_;
      } else if (start > 0xFFFF'FFFFull - buffer->va() ||
                 !attribute_descriptor(static_cast<uint32_t>(buffer->va() + start), st.stride, AttributeType::Float32, st.components, &d)) [[unlikely]] {
        return (void)fail(GdFailure::BadDraw), Emit::Failed;
      }
    }
    store32(descriptors, uint64_t{i} * 8, d.w0);
    store32(descriptors, uint64_t{i} * 8 + 4, d.w1);
  }
  // The GP output buffer and its descriptors (11.1): gl_Position, the varyings by the pipeline's slots, gl_PointSize.
  VaryingFormat formats[kMaxVaryings];
  GpOutputLayout out;
  if (!plan_gp_outputs(chunk.vertices, ArrayView<const VaryingFormat>(formats, pipe.slots), pipe.point_size, &out)) [[unlikely]]
    return (void)fail(GdFailure::BadDraw), Emit::Failed;
  ByteView output;
  uint32_t output_va;
  if (!take(out.total_bytes, 64, &output, &output_va)) return full();
  const uint32_t varying_descriptors = 1 + pipe.vs_varyings + (pipe.point_size ? 1 : 0);
  ByteView vdesc;
  uint32_t varyings_va;
  if (!take(varying_descriptors * 8, 16, &vdesc, &varyings_va)) return full();
  for (uint32_t d = 0; d < varying_descriptors; ++d) {
    VertexDescriptor v = position_varying(output_va);
    if (d >= 1 && d <= pipe.vs_varyings) {
      if (!varying_descriptor(output_va + out.varyings_offset + out.offset[pipe.slot_of[d]], out.stride, 4, false, &v)) [[unlikely]]
        return (void)fail(GdFailure::BadDraw), Emit::Failed;
    } else if (d != 0) {
      v = point_size_varying(output_va + out.point_size_offset);
    }
    store32(vdesc, uint64_t{d} * 8, v.w0);
    store32(vdesc, uint64_t{d} * 8 + 4, v.w1);
  }

  // --- the fragment shader's memory
  RenderStateDesc r = pipe.rsw;
  r.mode = chunk.mode;
  // 11.5: the multisample field is 0xD whenever the frame has samples; alpha to coverage only there.
  r.multisample = p.samples > 1;
  r.alpha_to_coverage = p.samples > 1 && pipe.alpha_to_coverage;
  r.depth_near = vmin, r.depth_far = vmax;
  r.varyings_va = output_va + out.varyings_offset;
  r.varying_stride = pipe.fs_varyings ? out.stride : 0;
  if (pipe.fs_rows) {
    // The float16 uniform block (rows of four halves) and the 4-byte array holding its address (11.5).
    const uint32_t code = uniform_count_code(pipe.fs_rows * 8);
    const uint32_t block_bytes = 8u << code;
    ByteView block, pointer;
    uint32_t block_va, pointer_va;
    if (!take(block_bytes, 64, &block, &block_va) || !take(16, 16, &pointer, &pointer_va)) return full();
    block.fill(0);
    for (uint32_t row = 0; row < pipe.fs_rows; ++row)
      for (uint32_t c = 0; c < 4; ++c) {
        const uint64_t at = uint64_t{row} * 16 + c * 4;
        const uint32_t word = at + 4 <= s.constants.size() ? load32(s.constants, at) : 0;   // rows past the pushed ones read 0
        store16(block, uint64_t{row} * 8 + c * 2, float32_to_float16(word));
      }
    store32(pointer, 0, block_va);
    r.uniforms_va = pointer_va;
    r.uniform_bytes = block_bytes;
  }
  if (pipe.texture_count) {
    // The texture list (11.6): the pointer array, then one descriptor per unit.
    ByteView list;
    uint32_t list_va;
    if (!take(kTextureListPointerBytes + pipe.texture_count * kTextureDescriptorWords * 4, 64, &list, &list_va)) return full();
    list.fill(0);
    for (uint32_t u = 0; u < pipe.texture_count; ++u) {
      const MaliUtgardGdImage* image = s.texture[u];
      if (!image || image->depth()) [[unlikely]] return (void)fail(GdFailure::TextureRefused), Emit::Failed;
      const g::SamplerDesc& sm = s.sampler[u];
      TextureDesc t = image->texture();
      if (sm.unnormalized || sm.compare != g::CompareOp::Never || sm.reduction != g::SamplerReduction::Weighted || sm.max_anisotropy > 1) [[unlikely]]
        return (void)fail(GdFailure::TextureRefused), Emit::Failed;
      t.min_nearest = sm.filter == g::Filter::Nearest;
      t.mag_nearest = g::magnification_filter(sm) == g::Filter::Nearest;
      t.mip_filter = MipFilter::None;   // one level
      Wrap ws, wt;
      if (!wrap_mode(sm.address_u, &ws) || !wrap_mode(sm.address_v, &wt)) [[unlikely]] return (void)fail(GdFailure::TextureRefused), Emit::Failed;
      t.wrap_s = ws, t.wrap_t = wt, t.wrap_r = Wrap::ClampToEdge;
      t.lod_bias = bits_of(sm.lod_bias);
      t.min_lod = bits_of(sm.min_lod), t.max_lod = bits_of(sm.max_lod);
      const g::Vec4 border = g::sampler_border_value(sm);
      t.border[0] = bits_of(border.x), t.border[1] = bits_of(border.y), t.border[2] = bits_of(border.z), t.border[3] = bits_of(border.w);
      const uint32_t at = kTextureListPointerBytes + u * kTextureDescriptorWords * 4;
      uint32_t words[kTextureDescriptorWords];
      if (!build_texture_descriptor(t, ArrayView<uint32_t>(words, kTextureDescriptorWords))) [[unlikely]]
        return (void)fail(GdFailure::TextureRefused), Emit::Failed;
      for (uint32_t w = 0; w < kTextureDescriptorWords; ++w) store32(list, at + w * 4, words[w]);
      store32(list, uint64_t{u} * 4, list_va + at);
    }
    r.textures_va = list_va;
  }
  ByteView rsw;
  uint32_t rsw_va;
  if (!take(kRswWords * 4, 64, &rsw, &rsw_va)) return full();
  uint32_t words[kRswWords];
  if (build_render_state(r, ArrayView<uint32_t>(words, kRswWords)) != RswError::None) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;
  for (uint32_t w = 0; w < kRswWords; ++w) store32(rsw, uint64_t{w} * 4, words[w]);

  // Points whose sizes come from the vertex program are drawn indexed (INDEXED_PT_SIZE is the only way to give them, 10.4).
  uint32_t index_va = chunk.index_va, index_size = chunk.index_size;
  const bool indexed = chunk.indexed || chunk.own_indices;
  if (chunk.own_indices) {
    ByteView indices;
    if (!take(chunk.count * 2, 16, &indices, &index_va)) return full();
    for (uint32_t i = 0; i < chunk.count; ++i) store16(indices, uint64_t{i} * 2, i);
    index_size = 2;
  }

  // --- the commands
  const ByteView vs_list = job_.view().first(limits_.list_bytes);
  const ByteView plbu_list = job_.view().subview(limits_.list_bytes, limits_.list_bytes - kCommandBytes);
  CommandWriter vsw(vs_list.subview(part.vs_used));
  CommandWriter plbu(plbu_list.subview(part.plbu_used));
  VsDraw v;
  v.uniforms_va = uniforms_va;
  v.uniform_bytes = pipe.uniforms.bytes();
  v.shader_va = vs.code.va();
  v.instructions = vm.target[gp_target::kInstructionCount];
  v.prefetch = vm.target[gp_target::kPrefetch];
  v.attributes_va = attributes_va;
  v.attributes = streams;
  v.varyings_va = varyings_va;
  v.varyings = varying_descriptors;
  v.vertices = chunk.vertices;
  v.indexed = indexed;
  const DrawResult vr = write_vs_draw(vsw, v);
  if (vr == DrawResult::NoSpace) return full();
  if (vr != DrawResult::Written) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;

  // DX920 716303: a full-screen transparent quad between triangles and the points that follow them in this job.
  const bool guard = erratum_716303_ && chunk.mode == PrimitiveMode::Points && part.triangles_since_guard;
  if (guard) {
    ByteView scratch;
    uint32_t scratch_va;
    FillDesc f;
    f.static_va = static_.va;
    f.geometry = p.geometry;
    f.w = p.width, f.h = p.height;
    f.multisample = p.samples > 1;
    if (!take(kFillScratchBytes, 64, &scratch, &scratch_va)) return full();
    const DrawResult fr = write_fill_draw(f, scratch, scratch_va, plbu);
    if (fr == DrawResult::NoSpace) return full();
    if (fr != DrawResult::Written) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;
  }
  PlbuDraw d;
  d.mode = chunk.mode;
  d.first = indexed ? chunk.min_index : 0;
  d.count = chunk.count;
  d.indexed = indexed;
  d.index_size = index_size;
  d.indices_va = index_va;
  d.positions_va = output_va;
  d.point_sizes_va = chunk.mode == PrimitiveMode::Points && pipe.point_size ? output_va + out.point_size_offset : 0;
  d.rsw_va = rsw_va;
  d.viewport = viewport;
  d.scissor = scissor;
  d.depth_near = vmin, d.depth_far = vmax;
  d.force_primitive_size = chunk.mode != PrimitiveMode::Points || !pipe.point_size;
  d.low_primitive_size = chunk.mode == PrimitiveMode::Points ? pipe.fixed_point_size : kFloatOne;
  d.cull = chunk.mode != PrimitiveMode::Triangles ? CullFace::None
           : pipe.cull_front                     ? CullFace::Front
           : pipe.cull_back                      ? CullFace::Back
                                                 : CullFace::None;
  d.front_ccw = pipe.front_ccw;
  const DrawResult pr = write_plbu_draw(plbu, d);
  if (pr == DrawResult::NoSpace) return full();
  if (pr != DrawResult::Written) [[unlikely]] return (void)fail(GdFailure::BadDraw), Emit::Failed;

  // Committed.
  part.vs_used += static_cast<uint32_t>(vsw.bytes());
  part.plbu_used += static_cast<uint32_t>(plbu.bytes());
  ++part.draws;
  part.stack_slots = pipe.stack_slots > part.stack_slots ? pipe.stack_slots : part.stack_slots;
  if (guard) {
    ++guards_;
    part.triangles_since_guard = false;
  }
  if (chunk.mode == PrimitiveMode::Triangles) part.triangles_since_guard = true;
  return Emit::Written;
}

bool MaliUtgardGraphicsDevice::emit_chunk(Pass& p, const DrawState& s, const Chunk& chunk) {
  const Emit first = try_emit(p, s, chunk);
  if (first == Emit::Written) return true;
  if (first == Emit::Failed) [[unlikely]] return false;
  // The part is full: run it, and the draw goes to the next one, which reloads what this one drew.
  const bool empty = p.part.draws == 0;
  if (empty) [[unlikely]] return fail(GdFailure::TooLarge);
  if (!run_part(p) || !start_part(p)) [[unlikely]] return false;
  const Emit again = try_emit(p, s, chunk);
  if (again == Emit::Written) return true;
  if (again == Emit::Full) [[unlikely]] return fail(GdFailure::TooLarge);
  return false;
}

bool MaliUtgardGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const MaliUtgardGdPipeline* pipe = s.pipeline;
  if (!pipe) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.instance_count != 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);   // kFeatureInstancing is not offered
  for (uint32_t u = 0; u < pipe->texture_count; ++u)
    if (!s.texture[u]) [[unlikely]] return fail(GdFailure::TextureRefused);
  Chunk chunk;
  uint32_t per = 3;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: chunk.mode = PrimitiveMode::Triangles, per = 3; break;
    case g::PrimitiveTopology::LineList: chunk.mode = PrimitiveMode::Lines, per = 2; break;
    case g::PrimitiveTopology::PointList: chunk.mode = PrimitiveMode::Points, per = 1; break;
    default: return fail(GdFailure::Unsupported);
  }
  // A triangle of a pipeline without multisample on a 4x pass would need coverage by the pixel centre for every sample: the document gives the
  // render state no such mode (11.5 has only the multisample field 0xD that Mesa sets for any frame with samples), so it is refused.
  if (p.samples > 1 && chunk.mode == PrimitiveMode::Triangles && !pipe->multisample) [[unlikely]] return fail(GdFailure::Unsupported);
  const uint32_t primitives = c.count / per;
  if (primitives == 0) return true;
  const uint32_t count = primitives * per;

  // The most vertices one chunk can take: 65535 (10.3), and what the data region holds of the GP output (and the stream copy).
  uint32_t per_vertex = 16 + 16 * pipe->slots + (pipe->point_size ? 4 : 0) + (erratum_724627_ ? 16 : 0) + 2;
  const uint32_t region = static_cast<uint32_t>(limits_.job_bytes) - 2 * limits_.list_bytes;
  const uint32_t room = region > 4 * kLowPrimitiveSlack ? region - 4 * kLowPrimitiveSlack : 0;
  uint32_t most = room / per_vertex;
  most = most < kMaxVsDrawVertices ? most : kMaxVsDrawVertices;

  if (!indexed) {
    most -= most % per;
    if (most == 0) [[unlikely]] return fail(GdFailure::TooLarge);
    for (uint32_t done = 0; done < count;) {
      const uint32_t n = count - done < most ? count - done : most;
      chunk.base = int64_t{c.first} + done;
      chunk.vertices = n;
      chunk.count = n;
      chunk.indexed = false;
      chunk.own_indices = chunk.mode == PrimitiveMode::Points && pipe->point_size;
      chunk.min_index = 0;
      if (!emit_chunk(p, s, chunk)) [[unlikely]] return false;
      done += n;
    }
    return true;
  }

  // Indexed: the index range must fit one VS draw (vertex 0 is the smallest index, 10.3).
  const MaliUtgardGdBuffer* ib = s.index;
  if (!ib) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t size = s.index_type == g::IndexType::Uint16 ? 2 : 4;
  const uint64_t start = s.index_offset + uint64_t{c.first} * size;
  if ((start & (size - 1)) != 0 || s.index_offset > ib->size() || start > ib->size() || uint64_t{count} * size > ib->size() - start) [[unlikely]]
    return fail(GdFailure::BadDraw);
  const ConstByteView data = ib->bytes();
  uint32_t lo = 0xFFFF'FFFFu, hi = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = start + uint64_t{i} * size;
    const uint32_t index = size == 2 ? (uint32_t{data[at]} | uint32_t{data[at + 1]} << 8) : load32(data, at);
    lo = index < lo ? index : lo;
    hi = index > hi ? index : hi;
  }
  const uint64_t range = uint64_t{hi} - lo + 1;
  if (range > most) [[unlikely]] return fail(range > kMaxVsDrawVertices ? GdFailure::BadDraw : GdFailure::TooLarge);
  const int64_t base = int64_t{lo} + c.vertex_offset;
  if (base < 0 || start > 0xFFFF'FFFFull - ib->va() || lo > kMaxDrawFirst) [[unlikely]] return fail(GdFailure::BadDraw);
  chunk.base = base;
  chunk.vertices = static_cast<uint32_t>(range);
  chunk.count = count;
  chunk.indexed = true;
  chunk.index_va = static_cast<uint32_t>(ib->va() + start);
  chunk.index_size = size;
  chunk.min_index = lo;
  return emit_chunk(p, s, chunk);
}

bool MaliUtgardGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  MaliUtgardGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording->constants();
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass || !begin_pass(pass, c.pass)) [[unlikely]] return fail(GdFailure::BadPass);
        in_pass = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!run_part(pass)) [[unlikely]] return false;
        in_pass = false;
        break;
      case Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        if (c.buffer && !s.vertex[c.unit]) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        if (c.buffer && !s.index) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(Slice(c.constants_offset, c.constants_size), &pushed)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.constants = pushed;
        break;
      }
      case Type::BindTexture:
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (c.has_view) [[unlikely]] return fail(GdFailure::Unsupported);   // texture views need kFeature2MipmappedLayers
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        if (!s.texture[c.unit] || !(s.texture[c.unit]->usage() & g::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
        break;
      case Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case Type::SetTopology: s.topology = c.topology; break;
      case Type::Draw:
      case Type::DrawIndexed:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
        for (uint32_t u = 0; s.pipeline && u < s.pipeline->texture_count; ++u)
          if (s.texture[u] && s.texture[u] == pass.colour) [[unlikely]] return fail(GdFailure::BadPass);   // a target is not sampled in its own pass
        if (!draw(pass, s, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      case Type::Resolve:
        if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // resolves are outside render passes
        if (!resolve(c)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);   // queries, compute, copies, storage: features this device does not offer
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

// resolve_image: a PP job into the single-sample image whose one draw averages the four per-sample copies of the 4x image (write_resolve_draw).
bool MaliUtgardGraphicsDevice::resolve(const g::RecordedCommand& c) {
  MaliUtgardGdImage* destination = owned(images_, c.image);
  const MaliUtgardGdImage* source = owned(images_, c.image2);
  if (!destination || !source) [[unlikely]] return fail(GdFailure::BadPass);
  // A depth resolve (kFeatureDepthResolve), the other modes (kFeatureResolveModes) and layers (kFeature3MultisampleArrays) are not offered.
  if (source->depth() || static_cast<g::ResolveMode>(c.count) != g::ResolveMode::Average || c.first != 0) [[unlikely]]
    return fail(GdFailure::Unsupported);
  if (source->samples() != 4 || destination->samples() != 1 || destination->depth() || source->format() != destination->format() ||
      source->extent().width != destination->extent().width || source->extent().height != destination->extent().height) [[unlikely]]
    return fail(GdFailure::BadPass);
  Pass p;
  p.colour = destination;
  p.width = destination->extent().width;
  p.height = destination->extent().height;
  p.clear_colour = true;   // every pixel is drawn: nothing to reload
  if (!compute_geometry(p.width, p.height, max_blocks_, &p.geometry)) [[unlikely]] return fail(GdFailure::BadPass);
  data_used_ = 0;
  const ByteView plbu_list = job_.view().subview(limits_.list_bytes, limits_.list_bytes - kCommandBytes);
  CommandWriter plbu(plbu_list);
  if (!write_plbu_job_head(plbu, p.geometry, plb_.set(0).pointer_array_va())) [[unlikely]] return fail(GdFailure::TooLarge);
  ResolveDrawDesc r;
  r.static_va = static_.va;
  r.geometry = p.geometry;
  r.w = p.width, r.h = p.height;
  r.shader_va = resolve_program_.va;
  r.first_instruction_length = resolve_first_length_;
  r.color_register = resolve_color_register_;
  r.samples = source->samples();
  r.mrt_pitch = source->mrt_pitch();
  r.texture = source->texture();
  ByteView scratch;
  uint32_t va;
  if (!take(kResolveScratchBytes, 64, &scratch, &va) || write_resolve_draw(r, scratch, va, plbu) != DrawResult::Written || !plbu.ok()) [[unlikely]]
    return fail(GdFailure::TooLarge);
  p.part.plbu_used = static_cast<uint32_t>(plbu.bytes());
  p.part.draws = 1;
  if (!run_part(p)) [[unlikely]] return false;
  ++resolves_;
  return true;
}

bool MaliUtgardGraphicsDevice::present(g::IImage* image) {
  MaliUtgardGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & g::kImagePresent) || i->depth()) [[unlikely]] return false;
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::mali_utgard

#endif  // MALI_UTGARD_GRAPHICS_DEVICE
