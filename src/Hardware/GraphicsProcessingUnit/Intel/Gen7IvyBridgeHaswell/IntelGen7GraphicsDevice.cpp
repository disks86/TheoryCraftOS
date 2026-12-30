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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7L3.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Urb.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;
namespace st = intel_eu::shader_target;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kMaxBufferBytes = 1ull << 30;
constexpr uint32_t kKernelAlignment = 64;

// The constant-colour kernel of the clears: CONST[0] to the colour target.
constexpr char kClearKernel[] = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

uint64_t page_round(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

uint32_t float_bits(float f) {
  uint32_t u = 0;
  __builtin_memcpy(&u, &f, sizeof u);   // the bit pattern of a float (no aliasing cast)
  return u;
}

// 0xAARRGGBB to and from a pixel of the image's memory order: B8G8R8A8 is the same dword, R8G8B8A8 has red and blue exchanged.
uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu); }

Optional<uint16_t> color_surface_format(graphics::Format format) {
  if (format == graphics::Format::B8G8R8A8Unorm) return Optional<uint16_t>(frame_format::kB8G8R8A8Unorm);
  if (format == graphics::Format::R8G8B8A8Unorm) return Optional<uint16_t>(frame_format::kR8G8B8A8Unorm);
  return {};
}

Optional<uint16_t> vertex_surface_format(graphics::VertexFormat format, uint32_t* bytes) {
  switch (format) {
    case graphics::VertexFormat::Float1: *bytes = 4; return Optional<uint16_t>(frame_format::kR32Float);
    case graphics::VertexFormat::Float2: *bytes = 8; return Optional<uint16_t>(frame_format::kR32G32Float);
    case graphics::VertexFormat::Float3: *bytes = 12; return Optional<uint16_t>(frame_format::kR32G32B32Float);
    case graphics::VertexFormat::Float4: *bytes = 16; return Optional<uint16_t>(frame_format::kR32G32B32A32Float);
    default: return {};
  }
}

Wrap wrap_of(graphics::AddressMode mode) {
  switch (mode) {
    case graphics::AddressMode::Repeat: return Wrap::Wrap;
    case graphics::AddressMode::ClampToEdge: return Wrap::Clamp;
    case graphics::AddressMode::MirrorRepeat: return Wrap::Mirror;
    case graphics::AddressMode::ClampToBorder: return Wrap::ClampBorder;
    case graphics::AddressMode::MirrorOnce: return Wrap::MirrorOnce;
  }
  return Wrap::Wrap;
}

// The SAMPLER_STATE of a bound texture (one level: no mipmap filter, level 0) and its float border colour.
void sampler_of(const graphics::SamplerDesc& s, Gen7FrameTexture* out) {
  SamplerDesc d;
  d.target = TextureTarget::Tex2D;
  d.s = wrap_of(s.address_u);
  d.t = wrap_of(s.address_v);
  d.r = Wrap::Clamp;
  d.min = s.filter == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
  const graphics::Filter mag = s.separate_mag ? s.mag_filter : s.filter;
  d.mag = mag == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
  d.mip = MipFilter::None;
  d.min_lod_256ths = 0;
  d.max_lod_256ths = 0;
  out->sampler = d;
  const graphics::Vec4 border = s.custom_border ? graphics::Vec4{s.border_rgba[0], s.border_rgba[1], s.border_rgba[2], s.border_rgba[3]}
                                                : graphics::border_color_value(s.border);
  out->border_rgba[0] = float_bits(border.x);
  out->border_rgba[1] = float_bits(border.y);
  out->border_rgba[2] = float_bits(border.z);
  out->border_rgba[3] = float_bits(border.w);
}

}  // namespace

const char* gen7_gd_failure_name(Gen7GdFailure failure) {
  switch (failure) {
    case Gen7GdFailure::None: return "none";
    case Gen7GdFailure::NotReady: return "not ready";
    case Gen7GdFailure::NotRecorded: return "not recorded";
    case Gen7GdFailure::BadPass: return "bad pass";
    case Gen7GdFailure::BadDraw: return "bad draw";
    case Gen7GdFailure::StateRefused: return "state refused";
    case Gen7GdFailure::TextureRefused: return "texture refused";
    case Gen7GdFailure::ShaderRefused: return "shader refused";
    case Gen7GdFailure::TooLarge: return "too large";
    case Gen7GdFailure::OutOfMemory: return "out of memory";
    case Gen7GdFailure::SubmitRefused: return "submit refused";
    case Gen7GdFailure::JobFailed: return "job failed";
    case Gen7GdFailure::Unsupported: return "unsupported";
    case Gen7GdFailure::NoDisplay: return "no display";
  }
  return "?";
}

// --- Images -------------------------------------------------------------------------------------------------------------------------

bool Gen7GdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (depth() || out.size() < count || !memory_.valid()) [[unlikely]] return false;
  ArrayView<uint32_t> words;
  if (!memory_.view().try_cast<uint32_t>(&words) || layout_.row_pitch % 4 != 0) [[unlikely]] return false;
  memory_.invalidate();
  const bool swap = desc_.format == graphics::Format::R8G8B8A8Unorm;
  const uint64_t pitch = layout_.row_pitch / 4u;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    const ArrayView<uint32_t> row = words.subview(y * pitch, desc_.extent.width);
    const ArrayView<uint32_t> to = out.subview(uint64_t{y} * desc_.extent.width, desc_.extent.width);
    for (uint32_t x = 0; x < desc_.extent.width; ++x) to[x] = swap ? swap_red_blue(row[x]) : row[x];
  }
  return true;
}

bool Gen7GdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (depth() || pixels.size() != count || !memory_.valid()) [[unlikely]] return false;
  ArrayView<uint32_t> words;
  if (!memory_.view().try_cast<uint32_t>(&words) || layout_.row_pitch % 4 != 0) [[unlikely]] return false;
  const bool swap = desc_.format == graphics::Format::R8G8B8A8Unorm;
  const uint64_t pitch = layout_.row_pitch / 4u;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    const ArrayView<uint32_t> row = words.subview(y * pitch, desc_.extent.width);
    const ArrayView<const uint32_t> from = pixels.subview(uint64_t{y} * desc_.extent.width, desc_.extent.width);
    for (uint32_t x = 0; x < desc_.extent.width; ++x) row[x] = swap ? swap_red_blue(from[x]) : from[x];
  }
  memory_.clean();
  return true;
}

// --- The device ---------------------------------------------------------------------------------------------------------------------

struct IntelGen7GraphicsDevice::DrawState {
  const Gen7GdPipeline* pipeline = nullptr;
  Gen7GdBuffer* vertex = nullptr;
  uint64_t vertex_offset = 0;
  Gen7GdBuffer* index = nullptr;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint64_t index_offset = 0;
  uint8_t constants[kGdPushConstantBytes] = {};
  Gen7GdImage* textures[kGdTextureUnits] = {};
  graphics::SamplerDesc samplers[kGdTextureUnits];
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  uint32_t width = 0, height = 0;   // the pass
};

IntelGen7GraphicsDevice::IntelGen7GraphicsDevice(allocators::IAllocator& allocator, IntelGen7Device& device)
    : allocator_(allocator),
      device_(device),
      variant_(device.variant()),
      backend_(allocator, intel_eu::default_device_traits(device.variant().hsw() ? intel_eu::Generation::Gen7_5 : intel_eu::Generation::Gen7),
               intel_eu::ShaderBackendConfig{true, 16, {}}),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recordings_(allocator) {}

IntelGen7GraphicsDevice::~IntelGen7GraphicsDevice() { shutdown(); }

bool IntelGen7GraphicsDevice::fail(Gen7GdFailure failure, uint32_t line) {
  failure_ = failure;
  failure_line_ = line;
  return false;
}

bool IntelGen7GraphicsDevice::fail_status(MemStatus status, uint32_t line) {
  failure_status_ = status;
  const Gen7GdFailure f = status == MemStatus::OutOfMemory ? Gen7GdFailure::OutOfMemory
                          : status == MemStatus::Unsupported ? Gen7GdFailure::Unsupported
                                                             : Gen7GdFailure::StateRefused;
  return fail(f, line);
}

bool IntelGen7GraphicsDevice::map_memory(driver::DmaBuffer& memory, uint64_t bytes, uint32_t* address, uint64_t* mapped) {
  const uint64_t rounded = page_round(bytes);
  if (rounded == 0 || rounded > IntelGen7Ppgtt::kSpace) [[unlikely]] return fail(Gen7GdFailure::TooLarge);
  if (!memory.allocate(allocator_, rounded, kPage)) [[unlikely]] return fail(Gen7GdFailure::OutOfMemory);
  const Optional<uint64_t> at = addresses_->allocate(rounded, kPage);
  if (!at.has_value()) [[unlikely]] {
    memory.release();
    return fail(Gen7GdFailure::TooLarge);
  }
  const MemStatus s = ppgtt_->map(at.value(), memory.bus(), rounded, Gen7Mapping{Gen7Usage::Shared, false});
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)addresses_->release(at.value());
    memory.release();
    return fail_status(s);
  }
  *address = static_cast<uint32_t>(at.value());
  *mapped = rounded;
  return true;
}

void IntelGen7GraphicsDevice::unmap_memory(driver::DmaBuffer& memory, uint32_t address, uint64_t mapped) {
  if (mapped != 0 && ppgtt_) {
    (void)ppgtt_->unmap(address, mapped);   // (only fails for a range that was never mapped)
    (void)addresses_->release(address);
  }
  memory.release();
}

bool IntelGen7GraphicsDevice::initialize() {
  begin_call();
  if (ready_) return true;
  if (!device_.running() || device_.default_context() == nullptr) [[unlikely]] return fail(Gen7GdFailure::NotReady);
  // The address space.
  MemStatus s = scratch_.initialize(variant_, allocator_);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  slots_.emplace(device_.ggtt());
  ppgtt_ = UniquePointer<IntelGen7Ppgtt>::make(allocator_, variant_, allocator_, slots_.value(), scratch_);
  addresses_ = UniquePointer<RangeAllocator<1024>>::make(allocator_);
  kernels_ = UniquePointer<RangeAllocator<256>>::make(allocator_);
  if (!ppgtt_ || !addresses_ || !kernels_) [[unlikely]] {
    release_all();
    return fail(Gen7GdFailure::OutOfMemory);
  }
  s = ppgtt_->initialize();
  if (s != MemStatus::Ok) [[unlikely]] {
    release_all();
    return fail_status(s);
  }
  if (!addresses_->reset(kGdSpaceStart, IntelGen7Ppgtt::kSpace - kGdSpaceStart) ||
      !kernels_->reset(kKernelAlignment, kGdHeapBytes - kKernelAlignment)) [[unlikely]] {
    release_all();
    return fail(Gen7GdFailure::OutOfMemory);
  }
  // The frame memory, the kernel heap and the page the workaround PIPE_CONTROLs write.
  if (!map_memory(frame_, kFrameBytes, &frame_address_, &frame_mapped_) || !map_memory(heap_, kGdHeapBytes, &heap_address_, &heap_mapped_) ||
      !map_memory(pad_, kPage, &pad_address_, &pad_mapped_)) [[unlikely]] {
    const Gen7GdFailure f = failure_;
    const uint32_t line = failure_line_;
    release_all();
    return fail(f, line);
  }
  // The render context: an image of its own, started as the golden image.
  IntelGen7DefaultContext* golden = device_.default_context();
  s = device_.allocate_object(golden->image_bytes(), Gen7Usage::ContextImage, &context_);
  if (s == MemStatus::Ok) {
    s = golden->fill_new_image(context_.cpu.first(golden->image_bytes()));
    driver::dma_clean(context_.cpu);
  }
  if (s != MemStatus::Ok) [[unlikely]] {
    release_all();
    return fail_status(s);
  }
  context_valid_ = false;
  hang_ = Gen7ContextHangState{};
  if (!build_setup()) [[unlikely]] {
    const Gen7GdFailure f = failure_;
    const uint32_t line = failure_line_;
    release_all();
    return fail(f, line);
  }
  if (!compile(clear_, gpu::ShaderBackendStage::Fragment, StringView(kClearKernel, sizeof(kClearKernel) - 1))) [[unlikely]] {
    const Gen7GdFailure f = failure_;
    const uint32_t line = failure_line_;
    release_all();
    return fail(f, line);
  }
  ready_ = true;
  return true;
}

// The privileged start-up batch: section 11 "Context start-up state" (STATE_SIP, the L3 configuration, the absolute constant addresses,
// the push-constant split), MI_BATCH_BUFFER_END.
bool IntelGen7GraphicsDevice::build_setup() {
  L3Needs needs;
  uint32_t l3 = 0;
  MemStatus s = choose_l3_config(variant_, default_l3_weights(variant_, needs), &l3);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  urb_kib_ = l3_urb_kib(variant_, l3_configs(variant_)[l3]);
  s = device_.allocate_object(kGdSetupBytes, Gen7Usage::Shared, &setup_);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  ArrayView<uint32_t> words;
  if (!setup_.cpu.first(kGdSetupBytes).try_cast<uint32_t>(&words)) [[unlikely]] return fail(Gen7GdFailure::StateRefused);
  IntelGen7StateEmitter emitter(variant_, device_.scratch_ggtt() + 128u, ScratchTarget{device_.scratch_ggtt() + 256u, true});
  intel_mem::IntelMemCommandWriter w{words};
  StartupOptions options;
  options.l3_config = l3;
  options.push = default_push_constants(variant_);
  s = emitter.context_startup(w, options);
  if (s == MemStatus::Ok && (!w.emit(mi::kBatchBufferEnd) || !w.pad_to(2))) [[unlikely]] s = MemStatus::NoSpace;
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  setup_bytes_ = static_cast<uint32_t>(w.count() * 4u);
  driver::dma_clean(setup_.cpu);
  return true;
}

void IntelGen7GraphicsDevice::release_all() {
  recordings_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_kernel(clear_);
  unmap_memory(frame_, frame_address_, frame_mapped_);
  unmap_memory(heap_, heap_address_, heap_mapped_);
  unmap_memory(pad_, pad_address_, pad_mapped_);
  frame_mapped_ = heap_mapped_ = pad_mapped_ = 0;
  frame_address_ = heap_address_ = pad_address_ = 0;
  if (context_.handle != 0 || context_.ggtt != 0) device_.release_object(context_);
  if (setup_.handle != 0 || setup_.ggtt != 0) device_.release_object(setup_);
  context_ = Gen7GgttObject{};
  setup_ = Gen7GgttObject{};
  setup_bytes_ = 0;
  if (ppgtt_) ppgtt_->shutdown();
  ppgtt_ = UniquePointer<IntelGen7Ppgtt>();
  addresses_ = UniquePointer<RangeAllocator<1024>>();
  kernels_ = UniquePointer<RangeAllocator<256>>();
  slots_.reset();
  scratch_.release();
  ready_ = false;
}

void IntelGen7GraphicsDevice::shutdown() {
  kernel::ScopedMutex lock(lock_);
  if (!ready_ && !ppgtt_ && !scratch_.ready()) return;
  release_all();
}

void IntelGen7GraphicsDevice::suspend() {
  kernel::ScopedMutex lock(lock_);
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
}

void IntelGen7GraphicsDevice::resume() {
  kernel::ScopedMutex lock(lock_);
  // The context image's contents did not survive the power cut: the next switch to it inhibits the restore.
  context_valid_ = false;
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

graphics::DeviceInfo IntelGen7GraphicsDevice::info() const {
  const char* name = variant_.hsw() ? "Intel Haswell graphics (Gen7.5)" : variant_.byt() ? "Intel Bay Trail graphics (Gen7)" : "Intel Ivy Bridge graphics (Gen7)";
  graphics::DeviceInfo i{};
  i.name = name;
  i.kind = graphics::DeviceKind::Gpu;
  i.accelerated = true;
  i.max_push_constant_bytes = kGdPushConstantBytes;
  i.features = graphics::kFeatureInstancing | graphics::kFeatureAddressModes;
  i.limits.vertex_attributes = kGdVertexInputs;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = 1;
  i.limits.vertex_buffers = 1;
  return i;
}

// --- Resources ----------------------------------------------------------------------------------------------------------------------

graphics::IBuffer* IntelGen7GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen7GdFailure::NotReady);
  if (size == 0 || size > kMaxBufferBytes) [[unlikely]] return refuse(Gen7GdFailure::TooLarge);
  Gen7GdBuffer* b = buffers_.emplace(size, usage);
  if (b == nullptr) [[unlikely]] return refuse(Gen7GdFailure::OutOfMemory);
  if (!map_memory(b->memory_, size, &b->address_, &b->mapped_)) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void IntelGen7GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  Gen7GdBuffer* b = static_cast<Gen7GdBuffer*>(buffer);
  if (b == nullptr || !buffers_.contains(b)) return;
  unmap_memory(b->memory_, b->address_, b->mapped_);
  (void)buffers_.erase(b);
}

graphics::IImage* IntelGen7GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen7GdFailure::NotReady);
  const uint32_t w = desc.extent.width, h = desc.extent.height;
  if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return refuse(Gen7GdFailure::TooLarge);
  if (desc.mip_levels != 1 || desc.kind != graphics::TextureKind::Texture2D || desc.layers != 1 || desc.samples != 1 || desc.stencil ||
      desc.centre_samples) [[unlikely]] {
    return refuse(Gen7GdFailure::Unsupported);
  }
  const bool is_depth = desc.format == graphics::Format::D32Float;
  SurfaceDesc sd;
  sd.dim = SurfaceDim::D2;
  sd.width = w;
  sd.height = h;
  uint16_t format = 0;
  if (is_depth) {
    // A depth attachment only (DeviceLimits::sampled_depth is off).
    if (desc.usage != graphics::kImageDepthAttachment) [[unlikely]] return refuse(Gen7GdFailure::Unsupported);
    sd.kind = SurfaceKind::Depth;
    sd.depth_format = DepthFormat::D32Float;
    sd.tiling = SurfaceTiling::Y;
  } else {
    const Optional<uint16_t> f = color_surface_format(desc.format);
    const uint32_t allowed = graphics::kImageColorAttachment | graphics::kImageSampled;
    if (!f.has_value() || desc.usage == 0 || (desc.usage & ~allowed) != 0) [[unlikely]] return refuse(Gen7GdFailure::Unsupported);
    format = f.value();
    sd.kind = SurfaceKind::Color;
    sd.format = format;
    sd.render_target = (desc.usage & graphics::kImageColorAttachment) != 0;
    sd.tiling = SurfaceTiling::Linear;
  }
  SurfaceLayout layout;
  const MemStatus s = plan_surface(variant_, sd, &layout);
  if (s != MemStatus::Ok) [[unlikely]] return refuse_status(s);
  if (layout.size == 0 || layout.size > kMaxBufferBytes || layout.row_pitch == 0 || layout.row_pitch % 4 != 0) [[unlikely]]
    return refuse(Gen7GdFailure::TooLarge);
  Gen7GdImage* image = images_.emplace(desc);
  if (image == nullptr) [[unlikely]] return refuse(Gen7GdFailure::OutOfMemory);
  image->layout_ = layout;
  image->surface_format_ = format;
  if (!map_memory(image->memory_, layout.size, &image->address_, &image->mapped_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  if (is_depth) {
    // 1.0 everywhere (whatever the tiling: every dword is one depth value): nothing in front until the first clear.
    ArrayView<uint32_t> words;
    if (image->memory_.view().try_cast<uint32_t>(&words))
      for (uint32_t& word : words) word = 0x3f800000u;
  }
  image->memory_.clean();
  return image;
}

void IntelGen7GraphicsDevice::destroy_image(graphics::IImage* image) {
  Gen7GdImage* i = static_cast<Gen7GdImage*>(image);
  if (i == nullptr || !images_.contains(i)) return;
  unmap_memory(i->memory_, i->address_, i->mapped_);
  (void)images_.erase(i);
}

bool IntelGen7GraphicsDevice::compile(Gen7GdShaderModule& module, gpu::ShaderBackendStage stage, StringView text) {
  gpu::ShaderBinary binary(allocator_);
  gpu::ShaderOptions options;
  options.color_targets = 1;
  const gpu::ShaderError e = backend_.compile(gpu::ShaderSource{stage, text, nullptr}, options, binary);
  if (e != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return fail(e == gpu::ShaderError::Unsupported ? Gen7GdFailure::Unsupported : Gen7GdFailure::ShaderRefused);
  }
  const gpu::ShaderMetadata& m = binary.metadata;
  if (m.target[st::kScratchBytes] != 0) [[unlikely]] {
    shader_message_ = "the program spills registers (no scratch space on this device)";
    return fail(Gen7GdFailure::Unsupported);
  }
  const uint64_t code = binary.code.size();
  const uint64_t bytes = code + m.target[st::kPrefetchPadding];
  if (code == 0 || bytes > kGdHeapBytes) [[unlikely]] return fail(Gen7GdFailure::TooLarge);
  const Optional<uint64_t> at = kernels_->allocate(bytes, kKernelAlignment);
  if (!at.has_value()) [[unlikely]] return fail(Gen7GdFailure::TooLarge);
  ByteView place;
  if (!heap_.view().try_subview(at.value(), bytes, &place)) [[unlikely]] {
    (void)kernels_->release(at.value());
    return fail(Gen7GdFailure::TooLarge);
  }
  place.fill(0);   // the prefetch padding
  if (!place.first(code).copy_from(binary.code.view())) [[unlikely]] {
    (void)kernels_->release(at.value());
    return fail(Gen7GdFailure::TooLarge);
  }
  driver::dma_clean(place);
  module.metadata_ = m;
  module.kernel_ = static_cast<uint32_t>(at.value());
  module.heap_bytes_ = static_cast<uint32_t>(bytes);
  return true;
}

void IntelGen7GraphicsDevice::release_kernel(Gen7GdShaderModule& module) {
  if (module.kernel_ != 0 && kernels_) (void)kernels_->release(module.kernel_);
  module.kernel_ = 0;
  module.heap_bytes_ = 0;
}

graphics::IShaderModule* IntelGen7GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  begin_call();
  shader_message_ = "";
  if (!ready_) [[unlikely]] return refuse(Gen7GdFailure::NotReady);
  if (desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "only TGSI programs run on this device";
    return refuse(Gen7GdFailure::Unsupported);
  }
  gpu::ShaderBackendStage stage;
  if (desc.stage == graphics::ShaderStage::Vertex) stage = gpu::ShaderBackendStage::Vertex;
  else if (desc.stage == graphics::ShaderStage::Fragment) stage = gpu::ShaderBackendStage::Fragment;
  else [[unlikely]] return refuse(Gen7GdFailure::Unsupported);
  Gen7GdShaderModule* module = modules_.emplace(desc.stage);
  if (module == nullptr) [[unlikely]] return refuse(Gen7GdFailure::OutOfMemory);
  if (!compile(*module, stage, StringView(desc.tgsi))) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void IntelGen7GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  Gen7GdShaderModule* m = static_cast<Gen7GdShaderModule*>(module);
  if (m == nullptr || !modules_.contains(m)) return;
  release_kernel(*m);
  (void)modules_.erase(m);
}

graphics::IPipeline* IntelGen7GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen7GdFailure::NotReady);
  const Gen7GdShaderModule* vs = static_cast<const Gen7GdShaderModule*>(desc.vertex_shader);
  const Gen7GdShaderModule* fs = static_cast<const Gen7GdShaderModule*>(desc.fragment_shader);
  if (vs == nullptr || fs == nullptr || !modules_.contains(vs) || !modules_.contains(fs)) [[unlikely]] return refuse(Gen7GdFailure::ShaderRefused);
  // Stages this device does not have (the features are not offered).
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr) [[unlikely]]
    return refuse(Gen7GdFailure::Unsupported);
  const MemStatus k = frame_check_kernels(vs->metadata(), fs->metadata());
  if (k != MemStatus::Ok) [[unlikely]] return refuse_status(k);
  const uint32_t vs_textures = vs->metadata().samplers_used, fs_textures = fs->metadata().samplers_used;
  const uint32_t used = vs_textures | fs_textures;
  const uint32_t needed = used == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(used));
  if (desc.texture_count > kGdTextureUnits || desc.texture_count < needed) [[unlikely]] return refuse(Gen7GdFailure::TextureRefused);
  if (desc.varying_count > kGdVaryings || desc.attribute_count > kGdVertexInputs) [[unlikely]] return refuse(Gen7GdFailure::Unsupported);
  if (desc.attribute_count != 0 && (desc.vertex_stride == 0 || desc.vertex_stride > 2048)) [[unlikely]] return refuse(Gen7GdFailure::BadDraw);
  Gen7GdPipeline* p = pipelines_.emplace();
  if (p == nullptr) [[unlikely]] return refuse(Gen7GdFailure::OutOfMemory);
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    uint32_t bytes = 0;
    const Optional<uint16_t> format = vertex_surface_format(a.format, &bytes);
    // VERTEX_ELEMENT_STATE's source offset is 12 bits.
    const bool ok = format.has_value() && a.location < kGdVertexInputs && a.slot == 0 && a.offset <= 2047u && a.offset + bytes <= desc.vertex_stride;
    bool duplicate = false;
    for (uint32_t j = 0; j < i; ++j) duplicate = duplicate || desc.attributes[j].location == a.location;
    if (!ok || duplicate) [[unlikely]] {
      (void)pipelines_.erase(p);
      return refuse(format.has_value() ? Gen7GdFailure::BadDraw : Gen7GdFailure::Unsupported);
    }
    Gen7FrameAttribute& f = p->attributes[i];
    f.location = a.location;
    f.format = format.value();
    f.offset = a.offset;
    f.per_instance = a.per_instance;
    f.step_rate = a.per_instance ? a.step_rate : 1u;
  }
  p->vs = vs;
  p->fs = fs;
  p->attribute_count = desc.attribute_count;
  p->stride = desc.vertex_stride;
  p->texture_count = desc.texture_count;
  p->cull = desc.cull_mode == graphics::CullMode::Back ? CullMode::Back : desc.cull_mode == graphics::CullMode::Front ? CullMode::Front : CullMode::None;
  p->front_ccw = desc.front_face == graphics::FrontFace::CounterClockwise;
  p->depth_test = desc.depth_test;
  p->depth_write = desc.depth_write;
  p->blend = desc.alpha_blend;
  p->vs_entry_size = frame_vs_entry_size(vs->metadata());
  const uint32_t rows = vs->metadata().constant_rows > fs->metadata().constant_rows ? vs->metadata().constant_rows : fs->metadata().constant_rows;
  p->constant_bytes_ = rows * 16u;
  return p;
}

void IntelGen7GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  Gen7GdPipeline* p = static_cast<Gen7GdPipeline*>(pipeline);
  if (p == nullptr || !pipelines_.contains(p)) return;
  (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen7GraphicsDevice::create_command_buffer() {
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen7GdFailure::NotReady);
  Gen7GdCommands* c = recordings_.emplace(allocator_, kGdPushConstantBytes);
  if (c == nullptr) [[unlikely]] return refuse(Gen7GdFailure::OutOfMemory);
  return c;
}

void IntelGen7GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  Gen7GdCommands* c = static_cast<Gen7GdCommands*>(commands);
  if (c == nullptr || !recordings_.contains(c)) return;
  (void)recordings_.erase(c);
}

// --- Submission ---------------------------------------------------------------------------------------------------------------------

bool IntelGen7GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!usable()) [[unlikely]] return fail(Gen7GdFailure::NotReady);
  Gen7GdCommands* recording = static_cast<Gen7GdCommands*>(commands);
  if (recording == nullptr || !recordings_.contains(recording) || !recording->end()) [[unlikely]] return fail(Gen7GdFailure::NotRecorded);
  const graphics::RecordedCommands list = recording->commands();
  const uint64_t count = list.count();
  for (uint64_t i = 0; i < count; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    using T = graphics::RecordedCommandType;
    if (cmd.type == T::EndRenderPass) [[unlikely]] return fail(Gen7GdFailure::BadPass);
    if (cmd.type != T::BeginRenderPass) {
      // Outside a pass only state is set, and the pass state is reset at each pass's start: nothing outside a pass is drawn.
      const bool state = cmd.type == T::BindPipeline || cmd.type == T::BindVertexBuffer || cmd.type == T::BindIndexBuffer || cmd.type == T::PushConstants ||
                         cmd.type == T::BindTexture || cmd.type == T::SetTopology || cmd.type == T::SetViewport || cmd.type == T::SetViewportAt ||
                         cmd.type == T::SetDepthBounds || cmd.type == T::SetSamplePositions || cmd.type == T::SetViewInstance ||
                         cmd.type == T::SetShadingRate || cmd.type == T::SetShadingRateImage;
      if (!state) [[unlikely]] return fail(cmd.type == T::Draw || cmd.type == T::DrawIndexed || cmd.type == T::SetScissor || cmd.type == T::SetScissorAt
                                               ? Gen7GdFailure::BadDraw
                                               : Gen7GdFailure::Unsupported);
      continue;
    }
    uint64_t end = i + 1;
    while (end < count && list[end].type != T::EndRenderPass) ++end;
    if (end == count) [[unlikely]] return fail(Gen7GdFailure::BadPass);
    if (!run_pass(*recording, i, end, cmd.pass)) [[unlikely]] return false;
    i = end;
  }
  return true;
}

bool IntelGen7GraphicsDevice::run_pass(const Gen7GdCommands& recording, uint64_t first, uint64_t end, const graphics::RenderPassBegin& pass) {
  using T = graphics::RecordedCommandType;
  const graphics::RecordedCommands list = recording.commands();
  // The targets.
  Gen7GdImage* color = static_cast<Gen7GdImage*>(pass.color);
  Gen7GdImage* depth = static_cast<Gen7GdImage*>(pass.depth);
  if ((color != nullptr && !images_.contains(color)) || (depth != nullptr && !images_.contains(depth))) [[unlikely]] return fail(Gen7GdFailure::BadPass);
  if (color != nullptr && (color->depth() || (color->usage() & graphics::kImageColorAttachment) == 0)) [[unlikely]] return fail(Gen7GdFailure::BadPass);
  if (depth != nullptr && !depth->depth()) [[unlikely]] return fail(Gen7GdFailure::BadPass);
  for (const graphics::IImage* extra : pass.extra_colors)
    if (extra != nullptr) [[unlikely]] return fail(Gen7GdFailure::Unsupported);
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n)
    if (pass.level[n] != 0 || pass.first_layer[n] != 0) [[unlikely]] return fail(Gen7GdFailure::Unsupported);
  if (color == nullptr && depth == nullptr) [[unlikely]] return fail(Gen7GdFailure::BadPass);
  const graphics::Extent2D e = color != nullptr ? color->extent() : depth->extent();
  if (depth != nullptr && (depth->extent().width < e.width || depth->extent().height < e.height)) [[unlikely]] return fail(Gen7GdFailure::BadPass);

  // The largest vertex entry of the pass's pipelines (the URB is allocated once, at the batch's start).
  uint32_t entry = 1;
  for (uint64_t i = first + 1; i < end; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    if (cmd.type != T::BindPipeline) continue;
    const Gen7GdPipeline* p = static_cast<const Gen7GdPipeline*>(cmd.pipeline);
    if (p != nullptr && pipelines_.contains(p) && p->vs_entry_size > entry) entry = p->vs_entry_size;
  }

  ArrayView<uint32_t> batch;
  if (!frame_.view().first(kFrameBatchBytes).try_cast<uint32_t>(&batch)) [[unlikely]] return fail(Gen7GdFailure::StateRefused);
  Gen7FrameMemory memory{batch, frame_.view().subview(kFrameSurfaceOffset, kFrameSurfaceBytes), frame_.view().subview(kFrameDynamicOffset, kFrameDynamicBytes),
                         frame_address_};
  Gen7FrameBases bases;
  bases.instruction = heap_address_;
  bases.instruction_bytes = static_cast<uint32_t>(kGdHeapBytes);
  bases.scratch = ScratchTarget{pad_address_, false};
  bases.tlb_scratch_ggtt = device_.scratch_ggtt() + 128u;
  IntelGen7FrameEncoder encoder(variant_, memory, bases, urb_kib_);
  MemStatus s = encoder.begin(entry);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);

  Gen7FramePass fp;
  fp.width = e.width;
  fp.height = e.height;
  if (color != nullptr) fp.color = Gen7FrameColor{color->address(), color->pitch(), color->surface_format()};
  if (depth != nullptr) {
    fp.depth_address = depth->address();
    fp.depth_layout = &depth->layout();
  }
  fp.clear_color = pass.clear_color && color != nullptr;
  fp.clear_rgba[0] = float_bits(pass.clear_color_value.x);
  fp.clear_rgba[1] = float_bits(pass.clear_color_value.y);
  fp.clear_rgba[2] = float_bits(pass.clear_color_value.z);
  fp.clear_rgba[3] = float_bits(pass.clear_color_value.w);
  fp.clear_depth = pass.clear_depth && depth != nullptr;
  fp.clear_depth_bits = float_bits(pass.clear_depth_value);
  Gen7FrameKernel clear;
  clear.offset = clear_.kernel();
  clear.metadata = &clear_.metadata();
  s = encoder.begin_pass(fp, clear);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);

  // The pass's commands. The pipeline, the viewport and the scissor start anew; the other state carries over from the recording.
  DrawState state;
  state.width = e.width;
  state.height = e.height;
  state.viewport = graphics::Viewport{0, 0, static_cast<float>(e.width), static_cast<float>(e.height), 0, 1};
  state.scissor = graphics::Rect2D{0, 0, e.width, e.height};
  // The state set before the pass (in the recording before `first`).
  for (uint64_t i = 0; i < first; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    if (cmd.type == T::BindVertexBuffer && cmd.unit == 0) state.vertex = static_cast<Gen7GdBuffer*>(cmd.buffer), state.vertex_offset = cmd.offset;
    else if (cmd.type == T::BindIndexBuffer) state.index = static_cast<Gen7GdBuffer*>(cmd.buffer), state.index_type = cmd.index_type, state.index_offset = cmd.offset;
    else if (cmd.type == T::BindTexture && cmd.unit < kGdTextureUnits) state.textures[cmd.unit] = static_cast<Gen7GdImage*>(cmd.image), state.samplers[cmd.unit] = cmd.sampler;
    else if (cmd.type == T::SetTopology) state.topology = cmd.topology;
    else if (cmd.type == T::PushConstants) {
      ConstByteView bytes;
      if (recording.constants().try_subview(cmd.constants_offset, cmd.constants_size, &bytes)) {
        for (uint8_t& b : state.constants) b = 0;
        const uint64_t n = bytes.size() < kGdPushConstantBytes ? bytes.size() : kGdPushConstantBytes;
        for (uint64_t k = 0; k < n; ++k) state.constants[k] = bytes[k];
      }
    }
  }
  for (uint64_t i = first + 1; i < end; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    switch (cmd.type) {
      case T::BindPipeline: {
        const Gen7GdPipeline* p = static_cast<const Gen7GdPipeline*>(cmd.pipeline);
        if (p != nullptr && !pipelines_.contains(p)) [[unlikely]] return fail(Gen7GdFailure::BadDraw);
        state.pipeline = p;
        break;
      }
      case T::BindVertexBuffer:
        if (cmd.unit != 0) [[unlikely]] return fail(Gen7GdFailure::Unsupported);
        state.vertex = static_cast<Gen7GdBuffer*>(cmd.buffer);
        state.vertex_offset = cmd.offset;
        break;
      case T::BindIndexBuffer:
        state.index = static_cast<Gen7GdBuffer*>(cmd.buffer);
        state.index_type = cmd.index_type;
        state.index_offset = cmd.offset;
        break;
      case T::PushConstants: {
        ConstByteView bytes;
        if (!recording.constants().try_subview(cmd.constants_offset, cmd.constants_size, &bytes) || bytes.size() > kGdPushConstantBytes) [[unlikely]]
          return fail(Gen7GdFailure::BadDraw);
        for (uint8_t& b : state.constants) b = 0;
        for (uint64_t k = 0; k < bytes.size(); ++k) state.constants[k] = bytes[k];
        break;
      }
      case T::BindTexture:
        if (cmd.unit >= kGdTextureUnits || cmd.has_view) [[unlikely]] return fail(Gen7GdFailure::Unsupported);
        state.textures[cmd.unit] = static_cast<Gen7GdImage*>(cmd.image);
        state.samplers[cmd.unit] = cmd.sampler;
        break;
      case T::SetViewport: state.viewport = cmd.viewport; break;
      case T::SetViewportAt:
        if (cmd.unit == 0) state.viewport = cmd.viewport;   // (one viewport: the others are not used)
        break;
      case T::SetScissor: state.scissor = cmd.scissor; break;
      case T::SetScissorAt:
        if (cmd.unit == 0) state.scissor = cmd.scissor;
        break;
      case T::SetTopology: state.topology = cmd.topology; break;
      case T::Draw:
      case T::DrawIndexed:
        if (!encode_draw(encoder, state, cmd)) [[unlikely]] return false;
        break;
      case T::SetDepthBounds:
      case T::SetSamplePositions:
      case T::SetViewInstance:
      case T::SetShadingRate:
      case T::SetShadingRateImage:
        break;   // features this device does not offer: the calls are ignored (IGraphicsDevice.hpp)
      default:
        return fail(Gen7GdFailure::Unsupported);
    }
  }
  uint32_t bytes = 0;
  s = encoder.finish(&bytes);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  last_draws_ = encoder.draws();
  return run_frame(bytes);
}

bool IntelGen7GraphicsDevice::encode_draw(IntelGen7FrameEncoder& encoder, const DrawState& s, const graphics::RecordedCommand& cmd) {
  const Gen7GdPipeline* p = s.pipeline;
  if (p == nullptr) [[unlikely]] return fail(Gen7GdFailure::BadDraw);
  if (s.topology != graphics::PrimitiveTopology::TriangleList) [[unlikely]] return fail(Gen7GdFailure::Unsupported);
  Gen7FrameDraw d;
  d.vs = Gen7FrameKernel{p->vs->kernel(), &p->vs->metadata(), 0, 0};
  d.ps = Gen7FrameKernel{p->fs->kernel(), &p->fs->metadata(), 0, 0};
  d.attributes = ArrayView<const Gen7FrameAttribute>(p->attributes, p->attribute_count);
  if (p->attribute_count != 0) {
    if (s.vertex == nullptr || !buffers_.contains(s.vertex) || s.vertex_offset >= s.vertex->size()) [[unlikely]] return fail(Gen7GdFailure::BadDraw);
    d.vertex_address = s.vertex->address() + static_cast<uint32_t>(s.vertex_offset);
    d.vertex_bytes = static_cast<uint32_t>(s.vertex->size() - s.vertex_offset);
    d.stride = p->stride;
  }
  const bool indexed = cmd.type == graphics::RecordedCommandType::DrawIndexed;
  d.indexed = indexed;
  if (indexed) {
    const uint32_t size = s.index_type == graphics::IndexType::Uint32 ? 4u : 2u;
    if (s.index == nullptr || !buffers_.contains(s.index) || s.index_offset % size != 0 || s.index_offset >= s.index->size()) [[unlikely]]
      return fail(Gen7GdFailure::BadDraw);
    const uint64_t available = (s.index->size() - s.index_offset) / size;
    if (cmd.first > available || cmd.count > available - cmd.first) [[unlikely]] return fail(Gen7GdFailure::BadDraw);
    d.index_address = s.index->address() + static_cast<uint32_t>(s.index_offset);
    d.index_bytes = static_cast<uint32_t>(s.index->size() - s.index_offset);
    d.index_format = size == 4 ? IndexFormat::Dword : IndexFormat::Word;
    d.base_vertex = cmd.vertex_offset;
  }
  d.count = cmd.count;
  d.first = cmd.first;
  d.instances = cmd.instance_count;
  d.first_instance = cmd.first_instance;
  d.constants = ConstByteView(s.constants, sizeof s.constants);
  Gen7FrameTexture textures[kGdTextureUnits];
  for (uint32_t u = 0; u < p->texture_count; ++u) {
    Gen7GdImage* image = s.textures[u];
    if (image == nullptr || !images_.contains(image) || image->depth() || (image->usage() & graphics::kImageSampled) == 0) [[unlikely]]
      return fail(Gen7GdFailure::TextureRefused);
    Gen7FrameTexture& t = textures[u];
    t.address = image->address();
    t.pitch = image->pitch();
    t.width = image->extent().width;
    t.height = image->extent().height;
    t.format = image->surface_format();
    sampler_of(s.samplers[u], &t);
  }
  d.textures = ArrayView<const Gen7FrameTexture>(textures, p->texture_count);
  d.cull = p->cull;
  d.front_ccw = p->front_ccw;
  d.depth_test = p->depth_test;
  d.depth_write = p->depth_write;
  d.blend = p->blend;
  d.viewport = Gen7FrameViewport{s.viewport.x, s.viewport.y, s.viewport.width, s.viewport.height, s.viewport.min_depth, s.viewport.max_depth};
  // The scissor within the pass.
  const int64_t x0 = s.scissor.x > 0 ? s.scissor.x : 0, y0 = s.scissor.y > 0 ? s.scissor.y : 0;
  int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
  x1 = x1 > s.width ? s.width : x1;
  y1 = y1 > s.height ? s.height : y1;
  d.scissor_x0 = static_cast<uint32_t>(x0 < x1 ? x0 : 0);
  d.scissor_y0 = static_cast<uint32_t>(y0 < y1 ? y0 : 0);
  d.scissor_x1 = static_cast<uint32_t>(x0 < x1 ? x1 : 0);
  d.scissor_y1 = static_cast<uint32_t>(y0 < y1 ? y1 : 0);
  const MemStatus st = encoder.draw(d);
  if (st != MemStatus::Ok) [[unlikely]] return st == MemStatus::BadArgument ? fail(Gen7GdFailure::BadDraw) : fail_status(st);
  return true;
}

bool IntelGen7GraphicsDevice::run_frame(uint32_t batch_bytes) {
  frame_.clean();
  const Gen7Batch batches[2] = {{setup_.ggtt, intel_mem::BatchMode::Privileged}, {frame_address_, intel_mem::BatchMode::User}};
  Gen7Submit request;
  request.engine = Engine::Render;
  request.batches = ArrayView<const Gen7Batch>(batches);
  request.space = ppgtt_.get();
  request.context_image = context_.ggtt;
  request.context_image_valid = context_valid_;
  request.l3_generation = &l3_generation_;
  request.hang = &hang_;
  uint64_t fence = 0;
  const MemStatus s = device_.submit(request, &fence);
  if (s != MemStatus::Ok) [[unlikely]] {
    failure_status_ = s;
    return fail(Gen7GdFailure::SubmitRefused);
  }
  // The engine saves the context into the image at the next switch: from now on it is valid.
  context_valid_ = true;
  last_batch_bytes_ = batch_bytes;
  ++passes_;
  if (device_.wait(Engine::Render, fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] {
    context_valid_ = false;   // a reset does not save it
    return fail(Gen7GdFailure::JobFailed);
  }
  return true;
}

bool IntelGen7GraphicsDevice::present(graphics::IImage* image) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_ || suspended()) [[unlikely]] return fail(Gen7GdFailure::NotReady);
  Gen7GdImage* i = static_cast<Gen7GdImage*>(image);
  if (i == nullptr || !images_.contains(i) || i->depth()) [[unlikely]] return fail(Gen7GdFailure::NoDisplay);
  IGraphicsProcessingUnit* display = display_source_ != nullptr ? display_source_(display_context_) : nullptr;
  if (display == nullptr) [[unlikely]] return fail(Gen7GdFailure::NoDisplay);
  ArrayView<uint32_t> words;
  if (!i->memory_.view().try_cast<uint32_t>(&words)) [[unlikely]] return fail(Gen7GdFailure::NoDisplay);
  i->invalidate();
  const uint32_t w = i->extent().width < display->width() ? i->extent().width : display->width();
  const uint32_t h = i->extent().height < display->height() ? i->extent().height : display->height();
  const uint64_t pitch = i->pitch() / 4u;
  if (i->format() == graphics::Format::B8G8R8A8Unorm) {
    // The image's dwords are the display's 0xAARRGGBB pixels.
    if (w != 0 && h != 0) display->blit(0, 0, w, h, words.subview(0, (h - 1) * pitch + w).data(), static_cast<uint32_t>(pitch));
  } else {
    uint32_t chunk[256];
    for (uint32_t y = 0; y < h; ++y) {
      const ArrayView<uint32_t> row = words.subview(y * pitch, w);
      for (uint32_t x = 0; x < w; x += 256) {
        const uint32_t n = w - x < 256 ? w - x : 256;
        for (uint32_t k = 0; k < n; ++k) chunk[k] = swap_red_blue(row[x + k]);
        display->blit(x, y, n, 1, chunk, n);
      }
    }
  }
  display->present();
  return true;
}

}  // namespace hardware::intel_gen7
