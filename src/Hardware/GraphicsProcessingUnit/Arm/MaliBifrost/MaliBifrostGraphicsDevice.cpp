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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGraphicsDevice.hpp"

#if defined(MALI_BIFROST_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTexture.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_bifrost {

namespace sf = emulation::softfloat;
namespace g = graphics;
namespace func = desc::common::func;

namespace {

constexpr uint32_t kFloatZero = 0, kFloatOne = 0x3F800000;
constexpr uint64_t kStaticBytes = 4096;              // Local Storage @0, sample positions @64
constexpr uint64_t kSamplePositionsOffset = 64;
constexpr uint32_t kTextureBytes = desc::common::texture::kSize;
constexpr uint32_t kSamplerBytes = desc::common::sampler::kSize;
static_assert(kSamplePositionsOffset + kSamplePositionBytes <= kStaticBytes);

// The element of `hive` that `object` is (null for one of another device, a destroyed one or null).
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

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers)
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_min(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::minimum(sf::Format::F32, a, b, env));
}
uint32_t f_max(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::maximum(sf::Format::F32, a, b, env));
}
bool nonzero(float value) { return (bits_of(value) & 0x7FFFFFFFu) != 0; }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

constexpr uint32_t func_of(g::CompareOp op) {
  // graphics::CompareOp is Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always: the Func enumeration's order.
  return static_cast<uint32_t>(op) <= func::kAlways ? static_cast<uint32_t>(op) : func::kAlways;
}

// The interface's blend state of one target (BlendState; alpha_blend: source over destination) in the unit's form. False for dual-source factors,
// which need a blend shader (D11s).
bool blend_state_of(const g::BlendState& b, bool source_over, BlendEquationState* out) {
  BlendEquationState t;
  if (!b.custom) {
    t.enable = source_over;
    if (source_over) {
      t.src_color = t.src_alpha = BlendFactor::SrcAlpha;
      t.dst_color = t.dst_alpha = BlendFactor::InvSrcAlpha;
    }
    *out = t;
    return true;
  }
  if (b.uses_dual_source()) [[unlikely]] return false;
  t.enable = b.enable;
  // (graphics::BlendFactor and BlendOp have the order of the unit's enumerations)
  t.src_color = static_cast<BlendFactor>(b.src_color);
  t.dst_color = static_cast<BlendFactor>(b.dst_color);
  t.src_alpha = static_cast<BlendFactor>(b.src_alpha);
  t.dst_alpha = static_cast<BlendFactor>(b.dst_alpha);
  t.color_op = static_cast<BlendOperation>(b.color_op);
  t.alpha_op = static_cast<BlendOperation>(b.alpha_op);
  t.write_mask = b.write_mask & 0xF;
  for (uint32_t k = 0; k < 4; ++k) t.constant_bits[k] = bits_of(b.constant[k]);
  *out = t;
  return true;
}

// A pre-frame program that copies targets 0 .. n-1 into the tile buffer: SAMP[i] is target i, sampled at the pixel centre in texel coordinates.
bool preload_text(uint32_t targets, ByteBuffer& out) {
  static constexpr char kDigits[] = "01234567";
  auto put = [&](const char* text) { return out.append(StringView(text).bytes()); };
  bool ok = put("FRAG\nDCL IN[0], POSITION, LINEAR\n");
  for (uint32_t i = 0; i < targets; ++i) {
    const char d[2] = {kDigits[i], 0};
    ok = ok && put("DCL OUT[") && put(d) && put("], COLOR[") && put(d) && put("]\nDCL SAMP[") && put(d) && put("]\nDCL SVIEW[") && put(d) &&
         put("], 2D, FLOAT\n");
  }
  for (uint32_t i = 0; i < targets; ++i) {
    const char d[2] = {kDigits[i], 0};
    ok = ok && put("TEX OUT[") && put(d) && put("], IN[0], SAMP[") && put(d) && put("], 2D\n");
  }
  return ok && put("END\n");
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused", "too large",
                                           "out of memory", "submit refused", "job failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------------

class MaliBifrostGdBuffer final : public g::IBuffer {
 public:
  MaliBifrostGdBuffer(MaliBifrostBuffer* bo, uint64_t size) : bo_(bo), size_(size) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return bo_->view().first(size_); }
  void unmap() override { bo_->memory.clean(); }
  uint64_t va() const { return bo_->gpu_va; }
  ConstByteView bytes() const { return bo_->view().first(size_); }
  MaliBifrostBuffer* bo() const { return bo_; }

 private:
  MaliBifrostBuffer* bo_;
  uint64_t size_;
};

class MaliBifrostGdImage final : public g::IImage {
 public:
  explicit MaliBifrostGdImage(const g::ImageDesc& desc) : desc_(desc), info_(find_format(desc.format)) {}

  // The layout of level 0, and for a colour image its Texture descriptor (and surface entry, after the pixels): sampled images are textures, and every
  // colour target is read by the pre-frame program that loads it.
  [[nodiscard]] bool init(MaliBifrostDevice& device, MaliBifrostContext& context, uint32_t arch) {
    const g::ImageDesc& d = desc_;
    const bool known = d.format == g::Format::B8G8R8A8Unorm || d.format == g::Format::R8G8B8A8Unorm || d.format == g::Format::D32Float;
    if (!info_ || !known || d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension ||
        d.samples != 1 || d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.stencil || d.centre_samples) [[unlikely]]
      return false;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (kFeature2DepthTextures is not offered)
    } else if ((d.usage & ~uint32_t{g::kImageColorAttachment | g::kImagePresent | g::kImageSampled}) != 0 || d.usage == 0) [[unlikely]] {
      return false;
    }
    ImageRequest request;
    request.arch = arch;
    request.format = info_;
    request.width = d.extent.width;
    request.height = d.extent.height;
    if (compute_image_layout(request, &layout_) != LayoutError::None) [[unlikely]] return false;
    const uint64_t surfaces = depth() ? 0 : kSurfaceEntryBytes;
    if (device.create_buffer(context, layout_.size + surfaces, bo_flag::kNoExec, &bo_) != VmError::None) [[unlikely]] {
      bo_ = nullptr;
      return false;
    }
    if (!depth()) {
      TextureRequest t;
      t.arch = arch;
      t.format = info_;
      t.layout = &layout_;
      t.kind = ImageLayout::Linear;
      t.base_va = bo_->gpu_va;
      t.dimension = desc::common::texture_dimension::k2D;
      ByteView surface;
      if (!bo_->view().try_subview(Slice(layout_.size, kSurfaceEntryBytes), &surface) ||
          write_texture(ByteView(texture_, kTextureBytes), surface, bo_->gpu_va + layout_.size, t) != TextureError::None) [[unlikely]] {
        device.destroy_buffer(context, bo_);
        bo_ = nullptr;
        return false;
      }
    }
    bo_->memory.clean();
    return true;
  }
  void release(MaliBifrostDevice& device, MaliBifrostContext& context) {
    if (bo_) device.destroy_buffer(context, bo_);
    bo_ = nullptr;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || out.size() < count) [[unlikely]] return false;
    bo_->memory.invalidate();
    const ConstByteView bytes = bo_->view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ConstByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load32(row, uint64_t{x} * 4));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = bo_->view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) store32(row, uint64_t{x} * 4, to_argb(pixels[uint64_t{y} * desc_.extent.width + x]));
    }
    bo_->memory.clean();
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  const FormatInfo* info() const { return info_; }
  uint64_t va() const { return bo_ ? bo_->gpu_va : 0; }
  uint32_t pitch() const { return layout_.levels[0].row_stride; }
  uint32_t surface_stride() const { return static_cast<uint32_t>(layout_.levels[0].surface_stride); }
  ConstByteView texture() const { return ConstByteView(texture_, kTextureBytes); }
  void invalidate() const { bo_->memory.invalidate(); }
  ByteView bytes() const { return bo_->view(); }

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  const FormatInfo* info_;
  ImageLayoutResult layout_;
  MaliBifrostBuffer* bo_ = nullptr;
  uint8_t texture_[kTextureBytes] = {};
};

class MaliBifrostGdShaderModule final : public g::IShaderModule {
 public:
  MaliBifrostGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), uniforms(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;                    // the TGSI program (a fragment shader is compiled again for a pipeline with more targets)
  gpu::ShaderMetadata metadata;
  List<gpu::ShaderUniform> uniforms;
  ShaderProgram program;
  bool placed = false;

 private:
  g::ShaderStage stage_;
};

// A vertex shader input the pipeline feeds (IN[record]).
struct GdInput {
  uint8_t slot = 0;
  uint32_t format_word = 0;
  uint32_t offset = 0;
  uint32_t element_bytes = 0;
  bool per_instance = false;
  uint32_t step_rate = 1;
};

class MaliBifrostGdPipeline final : public g::IPipeline {
 public:
  explicit MaliBifrostGdPipeline(allocators::IAllocator& allocator) : own_fs(allocator, g::ShaderStage::Fragment) {}
  const MaliBifrostGdShaderModule* vs = nullptr;
  const MaliBifrostGdShaderModule* fs = nullptr;   // the program run: the module's, or own_fs compiled for this pipeline's targets
  MaliBifrostGdShaderModule own_fs;
  GdInput inputs[mali_isa::bifrost_link::kMaxAttributes];
  bool fetched[mali_isa::bifrost_link::kMaxAttributes] = {};
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  uint32_t varying_records = 0;
  bool point_size = false;
  bool reads_vertex_id = false, reads_instance_id = false;
  bool cull_front = false, cull_back = false, front_ccw = true;
  DepthStencilState depth;
  BlendEquationState blend[kGdColorTargets];
};

// --- the device -------------------------------------------------------------------------------------------------------------------------------

struct MaliBifrostGraphicsDevice::DrawState {
  const MaliBifrostGdPipeline* pipeline = nullptr;
  const MaliBifrostGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const MaliBifrostGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  MaliBifrostGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct MaliBifrostGraphicsDevice::Pass {
  MaliBifrostGdImage* colour[kGdColorTargets] = {};
  MaliBifrostGdImage* depth = nullptr;
  uint32_t colour_count = 0;
  uint32_t width = 0, height = 0;
  bool clear_color = false, clear_depth = false;
  uint32_t clear_value[4] = {};     // float bits
  uint32_t clear_depth_value = 0;
  bool loaded = false;              // a part ran: the next one loads every target
  uint32_t part_draws = 0;
  uint64_t finish_reserve = 0;      // arena bytes finish() needs (the framebuffer descriptor and the fragment job, aligned)
};

MaliBifrostGraphicsDevice::MaliBifrostGraphicsDevice(allocators::IAllocator& allocator, MaliBifrostDevice& device, const GdLimits& limits)
    : allocator_(allocator), device_(device), limits_(limits), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      recorders_(allocator) {
  if (limits_.arena_bytes == 0 || limits_.arena_bytes > kGdArenaBytes) limits_.arena_bytes = kGdArenaBytes;
  limits_.arena_bytes = (limits_.arena_bytes + 4095) & ~uint64_t{4095};
}

MaliBifrostGraphicsDevice::~MaliBifrostGraphicsDevice() { release_device_memory(); }

void MaliBifrostGraphicsDevice::release_device_memory() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  for (MaliBifrostGdShaderModule*& p : preload_) p = nullptr;
  if (context_) {
    for (MaliBifrostGdImage& image : images_) image.release(device_, *context_);
  }
  images_.clear();
  buffers_.clear();
  builder_ = UniquePointer<PassBuilder>();
  arena_view_ = DescriptorArena();
  (void)code_heap_.reset(ByteView(), 0);
  // The context's chains end, its address space is given back and its buffers (code, arena, heap, every resource) are freed.
  if (context_) device_.destroy_context(context_);
  context_ = nullptr;
  code_ = arena_ = static_ = heap_ = nullptr;
  backend_ = UniquePointer<mali_isa::MaliIsaBifrostBackend>();
  ready_ = false;
}

bool MaliBifrostGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started() || device_.lost()) [[unlikely]] return false;
  const Properties& properties = device_.properties();
  if (!properties.id.model) [[unlikely]] return false;
  arch_ = properties.id.arch_major;
  gpu_id_ = properties.raw.gpu_id;
  (void)name_.assign("Arm ");
  (void)name_.append(properties.id.model->name);
  (void)name_.append(" (Bifrost)");
  backend_ = UniquePointer<mali_isa::MaliIsaBifrostBackend>::make(allocator_, allocator_, gpu_id_);
  builder_ = UniquePointer<PassBuilder>::make(allocator_);
  context_ = device_.create_context();
  bool ok = backend_ && builder_ && context_;
  ok = ok && device_.create_buffer(*context_, kGdCodeBytes, 0, &code_) == VmError::None;   // executable
  ok = ok && device_.create_buffer(*context_, limits_.arena_bytes, bo_flag::kNoExec, &arena_) == VmError::None;
  ok = ok && device_.create_buffer(*context_, kStaticBytes, bo_flag::kNoExec, &static_) == VmError::None;
  ok = ok && device_.create_buffer(*context_, kGdHeapBytes, bo_flag::kNoExec | bo_flag::kHeap, &heap_) == VmError::None;
  ok = ok && code_heap_.reset(code_->view(), code_->gpu_va);
  if (ok) {
    arena_view_ = DescriptorArena(arena_->view().first(limits_.arena_bytes), arena_->gpu_va);
    // The Local Storage descriptor every draw points at (no spilling, no workgroup memory: the back end allocates no stack) and the sample positions.
    ok = write_local_storage(static_->view().first(desc::common::local_storage::kSize), LocalStorageSizes{}, 0, 0) &&
         write_sample_positions(static_->view().subview(kSamplePositionsOffset, kSamplePositionBytes));
    static_->memory.clean();
  }
  if (!ok) [[unlikely]] {
    release_device_memory();
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo MaliBifrostGraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureAddressModes | g::kFeatureMultipleTargets |
                  g::kFeatureIndependentBlend;
  info.limits.vertex_attributes = mali_isa::bifrost_link::kMaxAttributes;
  info.limits.varyings = g::kMaxVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = kGdColorTargets;
  info.limits.vertex_buffers = kGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

uint64_t MaliBifrostGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const MaliBifrostGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint64_t MaliBifrostGraphicsDevice::gpu_address(const g::IImage* image) const {
  const MaliBifrostGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
uint64_t MaliBifrostGraphicsDevice::shader_address(const g::IShaderModule* module) const {
  const MaliBifrostGdShaderModule* m = owned(modules_, module);
  return m && m->placed ? m->program.code_va : 0;
}

g::IBuffer* MaliBifrostGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || size > UINT32_MAX || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  MaliBifrostBuffer* bo = nullptr;
  if (device_.create_buffer(*context_, size, bo_flag::kNoExec, &bo) != VmError::None) [[unlikely]] return nullptr;
  MaliBifrostGdBuffer* buffer = buffers_.emplace(bo, size);
  if (!buffer) [[unlikely]] {
    device_.destroy_buffer(*context_, bo);
    return nullptr;
  }
  return buffer;
}
void MaliBifrostGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (MaliBifrostGdBuffer* b = owned(buffers_, buffer)) {
    device_.destroy_buffer(*context_, b->bo());
    (void)buffers_.erase(b);
  }
}

g::IImage* MaliBifrostGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  MaliBifrostGdImage* image = images_.emplace(desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init(device_, *context_, arch_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void MaliBifrostGraphicsDevice::destroy_image(g::IImage* image) {
  if (MaliBifrostGdImage* i = owned(images_, image)) {
    i->release(device_, *context_);
    (void)images_.erase(i);
  }
}

namespace {
// Compiles and places a program into `module` (its text kept for recompiles). False with `message` set.
bool build_module(const mali_isa::MaliIsaBifrostBackend& backend, ShaderCodeHeap& heap, allocators::IAllocator& allocator, uint32_t gpu_id,
                  ProgramStage stage, StringView text, uint32_t targets, MaliBifrostGdShaderModule& module, const char** message) {
  gpu::ShaderBinary binary(allocator);
  if (compile_program(backend, stage, text, targets, binary) != gpu::ShaderError::None) [[unlikely]] {
    *message = binary.message;
    return false;
  }
  const ProgramError placed = heap.place(binary, gpu_id, &module.program);
  if (placed != ProgramError::None) [[unlikely]] {
    *message = program_error_name(placed);
    return false;
  }
  module.placed = true;
  module.metadata = binary.metadata;
  if (!module.text.append(text.bytes()) || !module.uniforms.append(binary.uniforms.view())) [[unlikely]] {
    (void)heap.release(module.program.code_va);
    module.placed = false;
    *message = "out of memory";
    return false;
  }
  return true;
}
}  // namespace

g::IShaderModule* MaliBifrostGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (!desc.tgsi || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment)) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  MaliBifrostGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  const ProgramStage stage = desc.stage == g::ShaderStage::Vertex ? ProgramStage::Vertex : ProgramStage::Fragment;
  if (!build_module(*backend_, code_heap_, allocator_, gpu_id_, stage, StringView(desc.tgsi), 1, *module, &shader_message_)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void MaliBifrostGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (MaliBifrostGdShaderModule* m = owned(modules_, module)) {
    if (m->placed) (void)code_heap_.release(m->program.code_va);
    (void)modules_.erase(m);
  }
}

const MaliBifrostGdShaderModule* MaliBifrostGraphicsDevice::preload_program(uint32_t targets) {
  if (targets == 0 || targets > kGdColorTargets) [[unlikely]] return nullptr;
  if (preload_[targets - 1]) return preload_[targets - 1];
  ByteBuffer text(allocator_);
  MaliBifrostGdShaderModule* module = modules_.emplace(allocator_, g::ShaderStage::Fragment);
  if (!module) [[unlikely]] return nullptr;
  if (!preload_text(targets, text) ||
      !build_module(*backend_, code_heap_, allocator_, gpu_id_, ProgramStage::Fragment, StringView(text.view()), targets, *module, &shader_message_))
      [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  preload_[targets - 1] = module;
  return module;
}

g::IPipeline* MaliBifrostGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const MaliBifrostGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const MaliBifrostGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Stages, outputs and state of features this device does not offer.
  const bool unsupported = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.tessellation_stores ||
                           desc.geometry_stores || desc.vertex_stores || desc.fragment_stores || desc.multisample || desc.alpha_to_coverage ||
                           desc.stencil.enable || desc.separate_back_stencil || desc.logic_op_enable || desc.clip_distances || desc.cull_distances ||
                           desc.conservative || desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || !desc.depth_clip ||
                           desc.forced_samples != 0 || nonzero(desc.depth_bias.constant) || nonzero(desc.depth_bias.slope) ||
                           nonzero(desc.depth_bias_slope) || nonzero(desc.depth_bias_units) || desc.line_mode != g::LineMode::Aliased ||
                           desc.provoking_last;
  if (unsupported || desc.color_target_count == 0 || desc.color_target_count > kGdColorTargets || desc.texture_count > kGdTextureUnits ||
      desc.attribute_count > g::kMaxVertexAttributes || desc.varying_count > g::kMaxVaryings) [[unlikely]]
    return nullptr;
  MaliBifrostGdPipeline* p = pipelines_.emplace(allocator_);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> g::IPipeline* {
    if (p->own_fs.placed) (void)code_heap_.release(p->own_fs.program.code_va);
    (void)pipelines_.erase(p);
    return nullptr;
  };
  p->vs = vs;
  p->fs = fs;
  p->texture_count = desc.texture_count;
  p->color_targets = desc.color_target_count;
  // COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS reaches every target only when compiled for them.
  if (desc.color_target_count != 1) {
    if (!build_module(*backend_, code_heap_, allocator_, gpu_id_, ProgramStage::Fragment, StringView(fs->text.view()), desc.color_target_count, p->own_fs,
                      &shader_message_)) [[unlikely]]
      return refuse();
    p->fs = &p->own_fs;
  }
  const gpu::ShaderMetadata& fmd = p->fs->metadata;
  if ((p->fs->program.samplers_used >> desc.texture_count) != 0 || vs->program.samplers_used != 0) [[unlikely]] return refuse();

  // Vertex inputs: every IN[k] the vertex shader fetches, from the attribute at location k.
  const gpu::ShaderMetadata& vmd = vs->metadata;
  for (uint32_t i = 0; i < vmd.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    p->reads_vertex_id |= vmd.inputs[i].semantic == gcn::TgsiSemantic::VertexId;
    p->reads_instance_id |= vmd.inputs[i].semantic == gcn::TgsiSemantic::Instance;
  }
  for (uint32_t k = 0; k < mali_isa::bifrost_link::kMaxAttributes; ++k) {
    if (!((vs->program.attributes_used >> k) & 1)) continue;
    const g::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == k) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot >= kGdVertexBuffers) [[unlikely]] return refuse();
    const uint32_t format = static_cast<uint32_t>(attribute->format);
    if (format > static_cast<uint32_t>(g::VertexFormat::Float4)) [[unlikely]] return refuse();   // kFeatureVertexFormats is not offered
    GdInput& in = p->inputs[k];
    if (!vertex_format_word(arch_, static_cast<uint8_t>(format), &in.format_word) || attribute->offset > 0x7FFF'FFFFu) [[unlikely]] return refuse();
    in.slot = attribute->slot;
    in.offset = attribute->offset;
    in.element_bytes = 4 * (format + 1);
    in.per_instance = attribute->per_instance;
    in.step_rate = attribute->step_rate;
    p->fetched[k] = true;
  }
  p->strides[0] = desc.vertex_stride;
  for (uint32_t slot = 1; slot < kGdVertexBuffers; ++slot) p->strides[slot] = desc.slot_strides[slot];
  // Varyings: each linked record the fragment shader reads must be one the vertex shader writes (both number them by semantic).
  for (uint32_t i = 0; i < fmd.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t location = fmd.inputs[i].location;
    if (location == gpu::ShaderLink::kNoLocation) continue;
    bool written = false;
    for (uint32_t o = 0; o < vmd.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) written |= vmd.outputs[o].location == location;
    if (!written) [[unlikely]] return refuse();
  }
  const uint32_t vr = vs->program.varying_records, fr = p->fs->program.varying_records;
  p->point_size = vs->program.writes_point_size();
  p->varying_records = vr > fr ? vr : fr;

  // Rasterizer: culling and winding as seen on the screen.
  p->cull_back = desc.cull_mode == g::CullMode::Back;
  p->cull_front = desc.cull_mode == g::CullMode::Front;
  p->front_ccw = desc.front_face == g::FrontFace::CounterClockwise;
  p->depth.depth_test = desc.depth_test;
  p->depth.depth_function = func_of(desc.depth_compare);
  p->depth.depth_write = desc.depth_test && desc.depth_write;
  // Blending: target 0 (and, without independent_blend, every target) takes `blend`, or alpha_blend's source-over when it is not custom; with
  // independent_blend target n takes target_blend[n - 1] as it is. Checked against a blendable 8-bit target (both colour formats are): a state the
  // fixed-function unit cannot do needs a blend shader (D11s) and is refused.
  const FormatInfo* sample_format = find_format(g::Format::B8G8R8A8Unorm);
  for (uint32_t t = 0; t < desc.color_target_count; ++t) {
    const bool own = t != 0 && desc.independent_blend;
    if (!blend_state_of(own ? desc.target_blend[t - 1] : desc.blend, !own && desc.alpha_blend, &p->blend[t])) [[unlikely]] return refuse();
    BlendTarget check;
    check.format = sample_format;
    check.state = p->blend[t];
    check.rt_index = t;
    const BlendMode mode = choose_blend_mode(arch_, check);
    if (mode == BlendMode::NeedsShader || mode == BlendMode::Invalid) [[unlikely]] return refuse();
  }
  return p;
}
void MaliBifrostGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  if (MaliBifrostGdPipeline* p = owned(pipelines_, pipeline)) {
    if (p->own_fs.placed) (void)code_heap_.release(p->own_fs.program.code_va);
    (void)pipelines_.erase(p);
  }
}

g::ICommandBuffer* MaliBifrostGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void MaliBifrostGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (MaliBifrostGdCommands* c = owned(recorders_, commands)) (void)recorders_.erase(c);
}

// --- passes ------------------------------------------------------------------------------------------------------------------------------------

bool MaliBifrostGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  for (uint32_t n = 0; n < g::kMaxColorTargets; ++n) {
    const g::IImage* given = n == 0 ? pass.color : pass.extra_colors[n - 1];
    if (!given) {
      // A gap ends the list: nothing may follow it.
      for (uint32_t m = n + 1; m < g::kMaxColorTargets; ++m)
        if (pass.extra_colors[m - 1]) [[unlikely]] return fail(GdFailure::BadPass);
      break;
    }
    MaliBifrostGdImage* image = owned(images_, given);
    if (!image || image->depth() || !(image->usage() & g::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
    p.colour[p.colour_count++] = image;
  }
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth()) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (p.colour_count == 0 && !p.depth) [[unlikely]] return fail(GdFailure::BadPass);
  const g::Extent2D extent = p.colour_count ? p.colour[0]->extent() : p.depth->extent();
  for (uint32_t n = 0; n < p.colour_count; ++n)
    if (p.colour[n]->extent().width != extent.width || p.colour[n]->extent().height != extent.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (p.depth && (p.depth->extent().width != extent.width || p.depth->extent().height != extent.height)) [[unlikely]] return fail(GdFailure::BadPass);
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n)
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::Unsupported);   // kFeature2LayeredTargets / MipmappedLayers
  p.width = extent.width;
  p.height = extent.height;
  p.clear_color = pass.clear_color && p.colour_count != 0;
  p.clear_depth = pass.clear_depth && p.depth != nullptr;
  p.clear_value[0] = bits_of(pass.clear_color_value.x);
  p.clear_value[1] = bits_of(pass.clear_color_value.y);
  p.clear_value[2] = bits_of(pass.clear_color_value.z);
  p.clear_value[3] = bits_of(pass.clear_color_value.w);
  p.clear_depth_value = bits_of(pass.clear_depth_value);
  return begin_part(p);
}

// The pre-frame draw that loads every colour target into the tile buffer (a pass that does not clear them, or a part after the first): the preload
// program of the target count, the targets as textures read at their texel centres, opaque blending into each target.
bool MaliBifrostGraphicsDevice::write_preload(Pass& p, FrameShaders* out) {
  const MaliBifrostGdShaderModule* module = preload_program(p.colour_count);
  if (!module) [[unlikely]] return fail(GdFailure::StateRefused);
  DescriptorArena& a = arena_view_;
  const uint32_t n = p.colour_count;
  BlendTarget targets[kGdColorTargets];
  for (uint32_t t = 0; t < n; ++t) {
    targets[t].format = p.colour[t]->info();
    targets[t].rt_index = t;
  }
  RendererStateRequest r;
  r.arch = arch_;
  r.stage = ProgramStage::Fragment;
  r.program = &module->program;
  r.samplers = r.textures = n;
  r.targets = ArrayView<const BlendTarget>(targets, n);
  ByteView state, textures, samplers, viewport, dcds;
  uint64_t state_va = 0, textures_va = 0, samplers_va = 0, viewport_va = 0, dcds_va = 0;
  if (!a.take(renderer_state_bytes(n), kRendererStateBytes, &state, &state_va) || !a.take(uint64_t{n} * kTextureBytes, 64, &textures, &textures_va) ||
      !a.take(uint64_t{n} * kSamplerBytes, 64, &samplers, &samplers_va) || !a.take(kViewportBytes, kViewportBytes, &viewport, &viewport_va) ||
      !a.take(3 * kDrawBytes, kFramebufferAlignment, &dcds, &dcds_va)) [[unlikely]]
    return fail(GdFailure::TooLarge);
  if (write_renderer_state(state, r) != StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  SamplerState nearest;
  nearest.wrap_s = nearest.wrap_t = nearest.wrap_r = SamplerWrap::ClampToEdge;
  nearest.normalized = false;
  nearest.max_lod_bits = kFloatZero;
  for (uint32_t t = 0; t < n; ++t) {
    if (!textures.subview(uint64_t{t} * kTextureBytes, kTextureBytes).copy_from(p.colour[t]->texture()) ||
        !write_sampler(samplers.subview(uint64_t{t} * kSamplerBytes, kSamplerBytes), nearest, false)) [[unlikely]]
      return fail(GdFailure::TextureRefused);
  }
  ViewportFields v;
  v.max_x_bits = float_bits_of(p.width);
  v.max_y_bits = float_bits_of(p.height);
  v.scissor_max_x = p.width - 1;
  v.scissor_max_y = p.height - 1;
  DrawFields d;
  d.state = state_va;
  d.textures = textures_va;
  d.samplers = samplers_va;
  d.viewport = viewport_va;
  d.thread_storage = static_->gpu_va;
  if (!write_viewport(viewport, v) || !write_draw(dcds.first(kDrawBytes), d)) [[unlikely]] return fail(GdFailure::StateRefused);
  // DCD 0 runs before every tile (pre frame 0); DCDs 1 (pre frame 1) and 2 (post frame) are left empty and never run.
  out->pre_frame0 = desc::common::pre_post_frame_shader_mode::kAlways;
  out->dcds = dcds_va;
  return true;
}

bool MaliBifrostGraphicsDevice::begin_part(Pass& p) {
  arena_view_.reset();
  p.part_draws = 0;
  const Properties& properties = device_.properties();
  FramebufferRequest f;
  f.arch = arch_;
  f.color_tile_buffer_bytes = properties.id.model->data.color_tile_buffer_bytes;
  f.depth_tile_buffer_bytes = properties.id.model->data.depth_tile_buffer_bytes;
  f.width = p.width;
  f.height = p.height;
  f.max_x = p.width - 1;
  f.max_y = p.height - 1;
  f.sample_positions = static_->gpu_va + kSamplePositionsOffset;
  const bool clear = p.clear_color && !p.loaded;
  f.color_count = p.colour_count ? p.colour_count : 1;   // a depth-only pass keeps one unused slot
  for (uint32_t n = 0; n < p.colour_count; ++n) {
    const MaliBifrostGdImage& image = *p.colour[n];
    ColorTarget& c = f.colors[n];
    c.format = image.info();
    c.layout = ImageLayout::Linear;
    c.base = image.va();
    c.row_stride = image.pitch();
    c.surface_stride = image.surface_stride();
    c.write = true;
    c.clear = clear;
    if (clear && !pack_clear_color(*c.format, p.clear_value, false, c.clear_words)) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  if (p.depth) {
    DepthStencilTarget& z = f.zs;
    z.depth = true;
    z.format = DepthFormat::D32;
    z.base = p.depth->va();
    z.row_stride = p.depth->pitch();
    z.surface_stride = p.depth->surface_stride();
    z.depth_clear = p.clear_depth && !p.loaded;
    z.depth_clear_bits = p.clear_depth_value;
    z.depth_preload = !z.depth_clear;
    z.depth_write = true;
  }
  if (p.colour_count != 0 && !clear && !write_preload(p, &f.frame_shaders)) [[unlikely]] return false;
  TilerSetup tiler;
  tiler.levels = properties.tiler_max_levels;
  tiler.heap_va = heap_->gpu_va;
  tiler.heap_bytes = heap_->bytes;
  const PassError error = builder_->begin(arena_view_, f, tiler);
  if (error == PassError::ArenaFull) [[unlikely]] return fail(GdFailure::TooLarge);
  if (error != PassError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  p.finish_reserve = builder_->plan().descriptor_bytes + kFramebufferAlignment + 2 * kJobBytes;
  return true;
}

bool MaliBifrostGraphicsDevice::build_draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const MaliBifrostGdPipeline& pipe = *s.pipeline;
  DescriptorArena& a = arena_view_;
  const uint64_t mark = a.used();
  auto full = [&]() {
    a.rewind(mark);
    return false;
  };
  // Topology (Draw Mode).
  DrawMode mode = DrawMode::Triangles;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: mode = DrawMode::Triangles; break;
    case g::PrimitiveTopology::LineList: mode = DrawMode::Lines; break;
    case g::PrimitiveTopology::PointList: mode = DrawMode::Points; break;
    default: return fail(GdFailure::Unsupported);   // patches and adjacency need tessellation and geometry shaders
  }
  // The scissor in pixels, inclusive, inside the framebuffer; a draw whose scissor lies outside it draws nothing.
  int64_t x0 = 0, y0 = 0, x1 = int64_t{p.width} - 1, y1 = int64_t{p.height} - 1;
  if (s.has_scissor) {
    const int64_t sx1 = int64_t{s.scissor.x} + s.scissor.width - 1, sy1 = int64_t{s.scissor.y} + s.scissor.height - 1;
    x0 = s.scissor.x > x0 ? s.scissor.x : x0;
    y0 = s.scissor.y > y0 ? s.scissor.y : y0;
    x1 = sx1 < x1 ? sx1 : x1;
    y1 = sy1 < y1 ? sy1 : y1;
    if (s.scissor.width == 0 || s.scissor.height == 0 || x0 > x1 || y0 > y1) return true;
  }

  // The vertices the vertex shader runs for: the draw's range, or the range its indices name (read from the index buffer).
  PrimitiveFields primitive;
  primitive.mode = mode;
  const ProvokingVertex provoking = provoking_vertex(mode, true);
  primitive.first_provoking_vertex = provoking.primitive_first;
  int64_t vertex_start = 0;
  uint64_t vertex_count = 0;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
    const ConstByteView bytes = s.index->bytes();
    if (s.index_offset % size != 0 || s.index_offset > bytes.size() || (uint64_t{c.first} + c.count) * size > bytes.size() - s.index_offset) [[unlikely]]
      return fail(GdFailure::BadDraw);
    uint32_t low = 0xFFFF'FFFFu, high = 0;
    const uint64_t start = s.index_offset + uint64_t{c.first} * size;
    for (uint64_t i = 0; i < c.count; ++i) {
      const uint64_t at = start + i * size;
      const uint32_t index = size == 4 ? load32(bytes, at) : (uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8);
      low = index < low ? index : low;
      high = index > high ? index : high;
    }
    vertex_start = int64_t{low} + c.vertex_offset;
    vertex_count = uint64_t{high} - low + 1;
    if (vertex_start < 0 || vertex_start > 0x7FFF'FFFF) [[unlikely]] return fail(GdFailure::BadDraw);
    primitive.index_bytes = size;
    primitive.indices = s.index->va() + start;
    primitive.count = c.count;
    // The tiler's index plus this is the vertex job's invocation (counted from Offset start): index - low.
    primitive.base_vertex = -static_cast<int32_t>(low);
    if (low > 0x7FFF'FFFFu) [[unlikely]] return fail(GdFailure::BadDraw);
  } else {
    vertex_start = c.first;
    vertex_count = c.count;
    primitive.count = c.count;
    if (vertex_start > 0x7FFF'FFFF) [[unlikely]] return fail(GdFailure::BadDraw);
  }
  if (vertex_count > 0xFFFF'FFFFull) [[unlikely]] return fail(GdFailure::BadDraw);
  // gl_VertexID and gl_InstanceID: the preloaded IDs count invocations from 0 (MaliIsaBifrostBackend.hpp), so a shader that reads them is drawn only
  // where that is the interface's value (status file).
  if ((pipe.reads_vertex_id && vertex_start != 0) || (pipe.reads_instance_id && c.first_instance != 0)) [[unlikely]] return fail(GdFailure::Unsupported);
  const uint32_t vertices = static_cast<uint32_t>(vertex_count);
  const uint32_t instances = c.instance_count;
  const bool instanced = instances > 1;
  const uint32_t padded = instanced ? padded_vertex_count(vertices, false) : vertices;
  const uint64_t shaded = uint64_t{padded} * instances;   // varying entries: one per vertex of every instance
  if (shaded > 0xFFFF'FFFFull) [[unlikely]] return fail(GdFailure::TooLarge);

  // Vertex inputs: record k is IN[k]; records the shader does not fetch below its highest read zero.
  const ShaderProgram& vp = pipe.vs->program;
  const ShaderProgram& fp = pipe.fs->program;
  VertexBufferBinding bindings[kGdVertexBuffers];
  AttributeInput inputs[mali_isa::bifrost_link::kMaxAttributes];
  const uint32_t records = vp.attribute_count;
  for (uint32_t k = 0; k < records; ++k) {
    AttributeInput& in = inputs[k];
    if (!pipe.fetched[k]) {
      in.bound = false;
      in.format_word = constant_zero_format_word(arch_);
      continue;
    }
    const GdInput& gi = pipe.inputs[k];
    const MaliBifrostGdBuffer* buffer = s.vertex[gi.slot];
    if (!buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t offset = s.vertex_offset[gi.slot];
    if (offset > buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = buffer->size() - offset;
    bindings[gi.slot] = VertexBufferBinding{buffer->va() + offset, static_cast<uint32_t>(size), pipe.strides[gi.slot]};
    in.buffer = gi.slot;
    in.format_word = gi.format_word;
    in.offset = gi.offset;
    in.per_instance = gi.per_instance;
    in.divisor = gi.step_rate;
  }
  AttributeDraw attribute_draw;
  attribute_draw.instances = instances;
  attribute_draw.padded_vertices = padded;
  attribute_draw.offset_start = static_cast<uint32_t>(vertex_start);
  attribute_draw.base_instance = c.first_instance;
  const ArrayView<const AttributeInput> input_view(inputs, records);
  uint64_t attribute_buffers_va = 0, attributes_va = 0;
  if (records != 0) {
    AttributeCounts counts;
    if (attribute_records_needed(input_view, attribute_draw, &counts) != AttributeError::None) [[unlikely]] return fail(GdFailure::StateRefused);
    ByteView buffer_records, attribute_records;
    if (!a.take(uint64_t{counts.buffer_records} * kAttributeBufferRecordBytes, kAttributePointerAlignment, &buffer_records, &attribute_buffers_va) ||
        !a.take(uint64_t{counts.attributes} * kAttributeRecordBytes, kAttributePointerAlignment, &attribute_records, &attributes_va))
      return full();
    if (write_vertex_attributes(ArrayView<const VertexBufferBinding>(bindings, kGdVertexBuffers), input_view, attribute_draw, buffer_records,
                                attribute_records, &counts) != AttributeError::None) [[unlikely]]
      return fail(GdFailure::BadDraw);
  }

  // Varyings in the back end's numbering, one entry per shaded vertex.
  VaryingLayout varyings;
  if (!plan_varyings(pipe.varying_records, pipe.point_size, static_cast<uint32_t>(shaded), &varyings)) [[unlikely]] return fail(GdFailure::TooLarge);
  ByteView varying_memory, varying_buffers, varying_records;
  uint64_t varying_memory_va = 0, varying_buffers_va = 0, varying_records_va = 0;
  if (!a.take(varyings.bytes, kVaryingBufferAlignment, &varying_memory, &varying_memory_va) ||
      !a.take(uint64_t{varyings.buffer_count} * kAttributeBufferRecordBytes, kAttributePointerAlignment, &varying_buffers, &varying_buffers_va) ||
      !a.take(uint64_t{varyings.records} * kAttributeRecordBytes, kAttributePointerAlignment, &varying_records, &varying_records_va))
    return full();
  if (write_varyings(arch_, varyings, varying_memory_va, varying_buffers, varying_records) != AttributeError::None) [[unlikely]]
    return fail(GdFailure::StateRefused);

  // Push uniforms of each stage (both read the same constant block).
  uint64_t push_va[2] = {};
  const MaliBifrostGdShaderModule* stages[2] = {pipe.vs, pipe.fs};
  for (uint32_t k = 0; k < 2; ++k) {
    const ShaderProgram& program = stages[k]->program;
    if (program.fau_slots == 0) continue;
    ByteView push;
    if (!a.take(uint64_t{program.fau_slots} * 8, 16, &push, &push_va[k])) return full();
    if (!pack_push_uniforms(stages[k]->uniforms.view(), program.fau_slots, s.constants, push)) [[unlikely]] return fail(GdFailure::StateRefused);
  }

  // Textures and samplers of the fragment program: unit n is SAMP[n], up to the highest one sampled.
  const uint32_t units = fp.samplers_used ? 32u - static_cast<uint32_t>(__builtin_clz(fp.samplers_used)) : 0;
  uint64_t textures_va = 0, samplers_va = 0;
  if (units != 0) {
    if (units > pipe.texture_count) [[unlikely]] return fail(GdFailure::TextureRefused);
    ByteView textures, samplers;
    if (!a.take(uint64_t{units} * kTextureBytes, 64, &textures, &textures_va) || !a.take(uint64_t{units} * kSamplerBytes, 64, &samplers, &samplers_va))
      return full();
    for (uint32_t u = 0; u < units; ++u) {
      if (!((fp.samplers_used >> u) & 1)) continue;   // (never read: left zero)
      const MaliBifrostGdImage* image = s.texture[u];
      if (!image || image->depth() || !(image->usage() & g::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
      const g::SamplerDesc& sd = s.sampler[u];
      // Comparison, reductions and the stencil plane belong to features this device does not offer.
      if (sd.compare != g::CompareOp::Never || sd.reduction != g::SamplerReduction::Weighted || sd.stencil) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      SamplerState st;
      st.mag_linear = g::magnification_filter(sd) == g::Filter::Linear;
      st.min_linear = sd.filter == g::Filter::Linear;
      st.mip = static_cast<SamplerMip>(sd.mip_filter);
      st.wrap_s = static_cast<SamplerWrap>(sd.address_u);
      st.wrap_t = st.wrap_r = static_cast<SamplerWrap>(sd.address_v);
      st.lod_bias_bits = bits_of(sd.lod_bias);
      st.min_lod_bits = bits_of(sd.min_lod);
      st.max_lod_bits = bits_of(sd.max_lod);
      st.max_anisotropy = sd.max_anisotropy ? sd.max_anisotropy : 1;
      st.normalized = !sd.unnormalized;
      const g::Vec4 border = g::sampler_border_value(sd);
      st.border[0] = bits_of(border.x);
      st.border[1] = bits_of(border.y);
      st.border[2] = bits_of(border.z);
      st.border[3] = bits_of(border.w);
      if (!textures.subview(uint64_t{u} * kTextureBytes, kTextureBytes).copy_from(image->texture()) ||
          !write_sampler(samplers.subview(uint64_t{u} * kSamplerBytes, kSamplerBytes), st, device_.properties().id.anisotropic_filtering)) [[unlikely]]
        return fail(GdFailure::TextureRefused);
    }
  }

  // Viewport: the clip box in pixels (the whole framebuffer when none was set), the depth range, the scissor.
  ViewportFields v;
  {
    const uint32_t vx = s.has_viewport ? bits_of(s.viewport.x) : kFloatZero, vy = s.has_viewport ? bits_of(s.viewport.y) : kFloatZero;
    const uint32_t vw = s.has_viewport ? bits_of(s.viewport.width) : float_bits_of(p.width);
    const uint32_t vh = s.has_viewport ? bits_of(s.viewport.height) : float_bits_of(p.height);
    const uint32_t ex = f_add(vx, vw), ey = f_add(vy, vh);
    v.min_x_bits = f_min(vx, ex);
    v.max_x_bits = f_max(vx, ex);
    v.min_y_bits = f_min(vy, ey);
    v.max_y_bits = f_max(vy, ey);
    const uint32_t dmin = s.has_viewport ? bits_of(s.viewport.min_depth) : kFloatZero, dmax = s.has_viewport ? bits_of(s.viewport.max_depth) : kFloatOne;
    v.min_z_bits = f_min(dmin, dmax);
    v.max_z_bits = f_max(dmin, dmax);
    v.scissor_min_x = static_cast<uint32_t>(x0);
    v.scissor_min_y = static_cast<uint32_t>(y0);
    v.scissor_max_x = static_cast<uint32_t>(x1);
    v.scissor_max_y = static_cast<uint32_t>(y1);
  }
  ByteView viewport;
  uint64_t viewport_va = 0;
  if (!a.take(kViewportBytes, kViewportBytes, &viewport, &viewport_va)) return full();
  if (!write_viewport(viewport, v)) [[unlikely]] return fail(GdFailure::StateRefused);

  // The renderer states: the vertex program's, and the fragment program's with one blend descriptor per target of the pass (targets the pipeline does
  // not write keep their contents).
  const uint32_t target_count = p.colour_count ? p.colour_count : 1;
  BlendTarget targets[kGdColorTargets];
  for (uint32_t t = 0; t < target_count; ++t) {
    targets[t].rt_index = t;
    targets[t].format = t < p.colour_count ? p.colour[t]->info() : nullptr;
    if (t < pipe.color_targets) {
      targets[t].state = pipe.blend[t];
    } else {
      targets[t].state.write_mask = 0;
    }
  }
  RendererStateRequest vr;
  vr.arch = arch_;
  vr.stage = ProgramStage::Vertex;
  vr.program = &vp;
  vr.attributes = records;
  vr.varyings = varyings.records;
  RendererStateRequest fr;
  fr.arch = arch_;
  fr.stage = ProgramStage::Fragment;
  fr.program = &fp;
  fr.samplers = fr.textures = units;
  fr.varyings = varyings.records;
  fr.depth_stencil = pipe.depth;
  if (!p.depth) fr.depth_stencil.depth_test = fr.depth_stencil.depth_write = false;   // no depth attachment
  fr.targets = ArrayView<const BlendTarget>(targets, target_count);
  ByteView vertex_state, fragment_state;
  uint64_t vertex_state_va = 0, fragment_state_va = 0;
  if (!a.take(kRendererStateBytes, kRendererStateBytes, &vertex_state, &vertex_state_va) ||
      !a.take(renderer_state_bytes(target_count), kRendererStateBytes, &fragment_state, &fragment_state_va))
    return full();
  if (write_renderer_state(vertex_state, vr) != StateError::None || write_renderer_state(fragment_state, fr) != StateError::None) [[unlikely]]
    return fail(GdFailure::StateRefused);

  // The two Draw descriptors.
  DrawFields vd;
  vd.instance_size = padded;
  vd.offset_start = static_cast<int32_t>(vertex_start);
  vd.position = varying_memory_va + varyings.position_offset;
  vd.push_uniforms = push_va[0];
  vd.state = vertex_state_va;
  vd.attribute_buffers = attribute_buffers_va;
  vd.attributes = attributes_va;
  vd.varying_buffers = varying_buffers_va;
  vd.varyings = varying_records_va;
  vd.thread_storage = static_->gpu_va;
  DrawFields fd = vd;
  fd.attribute_buffers = fd.attributes = 0;
  fd.front_ccw = pipe.front_ccw;
  fd.cull_front = pipe.cull_front;
  fd.cull_back = pipe.cull_back;
  fd.flat_shading_vertex = provoking.draw_flat_shading_vertex;
  fd.push_uniforms = push_va[1];
  fd.state = fragment_state_va;
  fd.textures = textures_va;
  fd.samplers = samplers_va;
  fd.viewport = viewport_va;
  uint8_t vertex_draw[kDrawBytes], fragment_draw[kDrawBytes];
  if (!write_draw(ByteView(vertex_draw, kDrawBytes), vd) || !write_draw(ByteView(fragment_draw, kDrawBytes), fd)) [[unlikely]]
    return fail(GdFailure::StateRefused);

  DrawJob job;
  job.vertex_draw = ConstByteView(vertex_draw, kDrawBytes);
  job.fragment_draw = ConstByteView(fragment_draw, kDrawBytes);
  if (!vertex_invocation(padded, instances, &job.invocation)) [[unlikely]] return fail(GdFailure::TooLarge);
  job.primitive = primitive;
  if (pipe.point_size) {
    job.primitive.point_size = PointSizeSource::ArrayFp32;
    job.size.size_array = varying_memory_va + varyings.point_size_offset;
  }
  // The vertex and tiler jobs (192 and 256 bytes, 64-byte aligned) and what finish() writes must still fit.
  constexpr uint64_t kDrawJobsBytes = 192 + 256 + 2 * 64;
  if (a.capacity() - a.used() < kDrawJobsBytes + p.finish_reserve) return full();
  const PassError added = builder_->add_draw(a, job);
  if (added == PassError::ArenaFull || added == PassError::ChainFull) return full();
  if (added != PassError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  ++p.part_draws;
  return true;
}

bool MaliBifrostGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;
  if (s.pipeline->color_targets > p.colour_count && p.colour_count != 0) [[unlikely]] return fail(GdFailure::BadDraw);
  if (build_draw(p, s, c, indexed)) return true;
  if (failure_ != GdFailure::None) [[unlikely]] return false;   // a refusal, not a full arena or chain
  // Full: run what the part has, then this draw again into an empty arena (which it must fit).
  if (p.part_draws == 0) [[unlikely]] return fail(GdFailure::TooLarge);
  if (!run_part(p) || !begin_part(p)) [[unlikely]] return false;
  if (build_draw(p, s, c, indexed)) return true;
  return failure_ != GdFailure::None ? false : fail(GdFailure::TooLarge);
}

bool MaliBifrostGraphicsDevice::run_chain(uint64_t head, bool fragment) {
  JobHandle handle;
  if (device_.submit(*context_, Submission{head, fragment, false}, &handle) != SubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++chains_;
  if (device_.wait(handle, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool MaliBifrostGraphicsDevice::run_part(Pass& p) {
  PassChains chains;
  const PassError error = builder_->finish(arena_view_, &chains);
  if (error == PassError::ArenaFull) [[unlikely]] return fail(GdFailure::TooLarge);
  if (error != PassError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  driver::dma_clean(arena_view_.written());
  last_chains_ = chains;
  if (chains.vertex_tiler_head != 0 && !run_chain(chains.vertex_tiler_head, false)) [[unlikely]] return false;
  if (!run_chain(chains.fragment_job, true)) [[unlikely]] return false;
  ++parts_;
  p.loaded = true;
  for (uint32_t n = 0; n < p.colour_count; ++n) p.colour[n]->invalidate();
  if (p.depth) p.depth->invalidate();
  return true;
}

bool MaliBifrostGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  MaliBifrostGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording->constants();
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!begin_pass(pass, c.pass)) [[unlikely]] return false;
        in_pass = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        // A pass that drew nothing and clears nothing (or whose clears an earlier part did) leaves its targets as they are.
        if (pass.part_draws != 0 || (!pass.loaded && (pass.clear_color || pass.clear_depth))) {
          if (!run_part(pass)) [[unlikely]] return false;
        }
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
        if (!s.texture[c.unit]) [[unlikely]] return fail(GdFailure::TextureRefused);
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
        // A target is not sampled in its own pass.
        for (uint32_t u = 0; s.pipeline && u < s.pipeline->texture_count; ++u)
          for (uint32_t n = 0; n < pass.colour_count; ++n)
            if (s.texture[u] && pass.colour[n] == s.texture[u]) [[unlikely]] return fail(GdFailure::BadPass);
        if (!draw(pass, s, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);   // queries, compute, copies, resolves, storage: features this device does not offer
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool MaliBifrostGraphicsDevice::present(g::IImage* image) {
  MaliBifrostGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & g::kImagePresent) || i->depth()) [[unlikely]] return false;
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::mali_bifrost

#endif  // MALI_BIFROST_GRAPHICS_DEVICE
