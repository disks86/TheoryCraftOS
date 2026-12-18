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

#include "Graphics/Graphics3D/Gfx11/Gfx11GraphicsDevice.hpp"
#include "Graphics/Graphics3D/VertexFetch.hpp"
#include <new>
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/AllocatedView.hpp"

namespace graphics {

using hardware::Gfx11DrawRequest;

namespace {

template <class T, class... Args>
T* make(allocators::IAllocator& allocator, Args&&... args) {
  void* memory = allocator.allocate(sizeof(T));
  return memory ? new (memory) T(static_cast<Args&&>(args)...) : nullptr;
}

template <class T>
void destroy(allocators::IAllocator& allocator, T* object) {
  if (!object) return;
  object->~T();
  allocator.deallocate(object);
}

// --- Resources ---------------------------------------------------------------

class Gfx11Buffer final : public IBuffer {
 public:
  Gfx11Buffer(allocators::IAllocator& allocator, uint64_t size) : allocator_(allocator) {
    data_ = allocate_view<uint8_t>(allocator, size);
    if (!data_.empty()) data_.fill(0);
  }
  ~Gfx11Buffer() { release_view(allocator_, data_); }
  bool valid() const { return !data_.empty(); }
  uint64_t size() const override { return data_.size(); }
  ByteView map() override { return data_; }
  void unmap() override {}

 private:
  allocators::IAllocator& allocator_;
  ByteView data_;
};

// A colour image: 0xAARRGGBB pixels, whatever the byte order of its format (the API's colours are always that).
class Gfx11Image final : public IImage {
 public:
  Gfx11Image(allocators::IAllocator& allocator, const ImageDesc& desc) : allocator_(allocator), desc_(desc) {
    color_ = allocate_view<uint32_t>(allocator, uint64_t{desc.extent.width} * desc.extent.height);
    color_.fill(0);
  }
  ~Gfx11Image() { release_view(allocator_, color_); }
  bool valid() const { return !color_.empty(); }
  Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t usage() const { return desc_.usage; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    if (color_.empty() || out.size() < color_.size()) return false;
    return out.copy_from(ArrayView<const uint32_t>(color_.data(), color_.size()));
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    if (color_.empty() || pixels.size() != color_.size()) return false;
    return color_.copy_from(pixels);
  }
  ArrayView<uint32_t> color() const { return color_; }

 private:
  allocators::IAllocator& allocator_;
  ImageDesc desc_;
  ArrayView<uint32_t> color_;
};

class Gfx11Module final : public IShaderModule {
 public:
  explicit Gfx11Module(allocators::IAllocator& allocator) : stage_(allocator) {}
  ShaderStage stage() const override { return stage_.stage; }
  gfx11::Stage stage_;
};

class Gfx11Pipeline final : public IPipeline {
 public:
  explicit Gfx11Pipeline(allocators::IAllocator& allocator) : program(allocator) {}
  gfx11::Program program;
};

}  // namespace

// --- The device ------------------------------------------------------------------

// Everything one draw needs from the command stream's state.
struct Gfx11GraphicsDevice::DrawArgs {
  const Gfx11Pipeline* pipeline = nullptr;
  Gfx11Image* colors[hardware::kGfx11MaxTargets] = {};   // the pass's colour targets
  uint32_t target_count = 1;
  Rect2D scissor;
  Viewport viewport;   // (in the target's pixels; the whole target when no viewport was set)
  IBuffer* vertex_buffers[kMaxVertexBuffers] = {};   // by slot
  uint64_t vertex_offsets[kMaxVertexBuffers] = {};
  IBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  IndexType index_type = IndexType::Uint16;
  bool indexed = false;
  uint32_t count = 0, first = 0;
  int32_t base_vertex = 0;
  const float* constants = nullptr;   // rows of four
  uint32_t constant_rows = 0;
  Gfx11Image* textures[rdna3::abi::kMaxSamplers] = {};
  SamplerDesc samplers[rdna3::abi::kMaxSamplers];
};

Gfx11GraphicsDevice::Gfx11GraphicsDevice(allocators::IAllocator& allocator, hardware::AmdGfx11Rings& rings) : allocator_(allocator), rings_(rings) {
  scratch_ = make<gfx11::DrawScratch>(allocator, allocator);
}

Gfx11GraphicsDevice::~Gfx11GraphicsDevice() {
  destroy(allocator_, scratch_);
}

IBuffer* Gfx11GraphicsDevice::create_buffer(uint64_t size, uint32_t) {
  Gfx11Buffer* b = make<Gfx11Buffer>(allocator_, allocator_, size);
  if (b && !b->valid() && size != 0) {
    destroy(allocator_, b);
    return nullptr;
  }
  return b;
}
void Gfx11GraphicsDevice::destroy_buffer(IBuffer* buffer) { destroy(allocator_, static_cast<Gfx11Buffer*>(buffer)); }

IImage* Gfx11GraphicsDevice::create_image(const ImageDesc& desc) {
  // (colour 8-bit images, one level, one layer, 2D, one sample: the rest is refused, depth images among them)
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > 16384 || desc.extent.height > 16384 || desc.mip_levels != 1 ||
      desc.kind != TextureKind::Texture2D || desc.stencil || desc.samples > 1)
    return nullptr;
  if (desc.format != Format::B8G8R8A8Unorm && desc.format != Format::R8G8B8A8Unorm) return nullptr;
  Gfx11Image* image = make<Gfx11Image>(allocator_, allocator_, desc);
  if (image && !image->valid()) {
    destroy(allocator_, image);
    return nullptr;
  }
  return image;
}
void Gfx11GraphicsDevice::destroy_image(IImage* image) { destroy(allocator_, static_cast<Gfx11Image*>(image)); }

IShaderModule* Gfx11GraphicsDevice::create_shader_module(const ShaderModuleDesc& desc) {
  Gfx11Module* module = make<Gfx11Module>(allocator_, allocator_);
  if (!module) [[unlikely]] return nullptr;
  if (!gfx11::compile_stage(allocator_, desc.tgsi, desc.stage, &module->stage_)) {
    destroy(allocator_, module);
    return nullptr;
  }
  return module;
}
void Gfx11GraphicsDevice::destroy_shader_module(IShaderModule* module) { destroy(allocator_, static_cast<Gfx11Module*>(module)); }

IPipeline* Gfx11GraphicsDevice::create_graphics_pipeline(const GraphicsPipelineDesc& desc) {
  const Gfx11Module* vs = static_cast<const Gfx11Module*>(desc.vertex_shader);
  const Gfx11Module* fs = static_cast<const Gfx11Module*>(desc.fragment_shader);
  if (!vs || !fs) return nullptr;
  Gfx11Pipeline* p = make<Gfx11Pipeline>(allocator_, allocator_);
  if (!p) [[unlikely]] return nullptr;
  if (!gfx11::link_program(allocator_, vs->stage_, fs->stage_, desc, &p->program)) {
    destroy(allocator_, p);
    return nullptr;
  }
  return p;
}
void Gfx11GraphicsDevice::destroy_pipeline(IPipeline* pipeline) { destroy(allocator_, static_cast<Gfx11Pipeline*>(pipeline)); }

ICommandBuffer* Gfx11GraphicsDevice::create_command_buffer() { return make<CommandRecorder>(allocator_, allocator_); }
void Gfx11GraphicsDevice::destroy_command_buffer(ICommandBuffer* commands) { destroy(allocator_, static_cast<CommandRecorder*>(commands)); }

// One draw on the card: the targets' contents as the starting point, read back inside the scissor.
bool Gfx11GraphicsDevice::run_draw(const DrawArgs& a) {
  const gfx11::Program& program = a.pipeline->program;
  gfx11::DrawInput in;
  in.width = a.colors[0]->extent().width;
  in.height = a.colors[0]->extent().height;
  in.target_count = a.target_count;
  for (uint32_t n = 0; n < a.target_count && n < hardware::kGfx11MaxTargets; ++n) in.targets[n] = a.colors[n]->color();
  in.viewport = a.viewport;
  in.scissor = a.scissor;
  for (uint32_t i = 0; i < program.desc.attribute_count; ++i) {
    const uint32_t slot = program.desc.attributes[i].slot;
    if (!in.streams[slot].empty() || !a.vertex_buffers[slot]) continue;   // (a slot with nothing bound stays empty: run_draw refuses it)
    const ByteView mapped = a.vertex_buffers[slot]->map();
    ByteView region;
    if (a.vertex_offsets[slot] > mapped.size() || !mapped.try_subview(a.vertex_offsets[slot], mapped.size() - a.vertex_offsets[slot], &region)) [[unlikely]]
      return fail("the vertex buffer offset is outside the buffer");
    in.streams[slot] = ConstByteView(region.data(), region.size());
  }
  if (a.indexed) {
    const ByteView mapped = a.index_buffer->map();
    ByteView region;
    if (a.index_offset > mapped.size() || !mapped.try_subview(a.index_offset, mapped.size() - a.index_offset, &region)) [[unlikely]]
      return fail("an index beyond the index buffer");
    in.indices = ConstByteView(region.data(), region.size());
  }
  in.index_type = a.index_type;
  in.indexed = a.indexed;
  in.count = a.count;
  in.first = a.first;
  in.base_vertex = a.base_vertex;
  in.constants = ArrayView<const float>(a.constants, uint64_t{a.constant_rows} * 4);
  for (uint32_t u = 0; u < program.desc.texture_count && u < rdna3::abi::kMaxSamplers; ++u) {
    const Gfx11Image* t = a.textures[u];
    if (!t || !(t->usage() & kImageSampled)) continue;   // (run_draw refuses a unit the shader samples with nothing bound)
    in.textures[u].pixels = ArrayView<const uint32_t>(t->color().data(), t->color().size());
    in.textures[u].width = t->extent().width;
    in.textures[u].height = t->extent().height;
    in.textures[u].sampler = a.samplers[u];
  }
  if (const char* why = gfx11::run_draw(rings_, *scratch_, program, in)) return fail(why);
  ++draws_;
  return true;
}

bool Gfx11GraphicsDevice::submit(ICommandBuffer* commands) {
  if (!commands) [[unlikely]] return false;
  if (!scratch_) [[unlikely]] return fail("out of memory");
  error_ = "";
  CommandRecorder& recorder = *static_cast<CommandRecorder*>(commands);
  DrawArgs a;
  float constants[kMaxPushConstantBytes / 4] = {};
  uint32_t constant_rows = 0;
  bool in_pass = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  Viewport viewport;
  const ConstByteView pool = recorder.constants();

  for (uint64_t i = 0; i < recorder.commands().count(); ++i) {
    const RecordedCommand& cmd = recorder.commands()[i];
    switch (cmd.type) {
      case RecordedCommand::Type::BeginRenderPass: {
        Gfx11Image* color = static_cast<Gfx11Image*>(cmd.pass.color);
        if (in_pass || !color || cmd.pass.depth) [[unlikely]] return fail("a render pass this device cannot run (it has no depth images)");
        if (!(color->usage() & kImageColorAttachment) || color->color().empty()) [[unlikely]] return fail("a render target that is not a colour attachment");
        // (the other colour targets: colour attachments of the first one's size, each once, with no gap)
        a.target_count = 1;
        a.colors[0] = color;
        for (uint32_t n = 0; n + 1 < kMaxColorTargets; ++n) {
          Gfx11Image* extra = static_cast<Gfx11Image*>(cmd.pass.extra_colors[n]);
          if (n + 1 < hardware::kGfx11MaxTargets) a.colors[n + 1] = nullptr;
          if (!extra) continue;
          if (n + 1 != a.target_count || n + 1 >= hardware::kGfx11MaxTargets) [[unlikely]] return fail("colour targets with a gap, or more than the card has");
          if (!(extra->usage() & kImageColorAttachment) || extra->color().empty() || extra->extent().width != color->extent().width ||
              extra->extent().height != color->extent().height) [[unlikely]]
            return fail("a colour target that does not match the first");
          for (uint32_t k = 0; k <= n; ++k)
            if (a.colors[k] == extra) [[unlikely]] return fail("a colour target used twice");
          a.colors[n + 1] = extra;
          a.target_count = n + 2;
          if (cmd.pass.clear_color) extra->color().fill(pack_color(cmd.pass.clear_color_value));
        }
        if (cmd.pass.clear_color) color->color().fill(pack_color(cmd.pass.clear_color_value));
        a.pipeline = nullptr;
        a.scissor = {0, 0, color->extent().width, color->extent().height};
        viewport = {0, 0, static_cast<float>(color->extent().width), static_cast<float>(color->extent().height), 0, 1};
        in_pass = true;
        break;
      }
      case RecordedCommand::Type::EndRenderPass:
        in_pass = false;
        break;
      case RecordedCommand::Type::BindPipeline:
        a.pipeline = static_cast<const Gfx11Pipeline*>(cmd.pipeline);
        break;
      case RecordedCommand::Type::BindVertexBuffer:
        if (cmd.unit >= kMaxVertexBuffers) [[unlikely]] return fail("a bad vertex buffer slot");
        a.vertex_buffers[cmd.unit] = cmd.buffer;
        a.vertex_offsets[cmd.unit] = cmd.offset;
        break;
      case RecordedCommand::Type::BindIndexBuffer:
        a.index_buffer = cmd.buffer;
        a.index_offset = cmd.offset;
        a.index_type = cmd.index_type;
        break;
      case RecordedCommand::Type::PushConstants: {
        ConstByteView block;
        if (!pool.try_subview(cmd.constants_offset, cmd.constants_size, &block) || block.size() % 16 != 0) [[unlikely]] return fail("bad push constants");
        ByteReader in(block);
        for (uint64_t k = 0; k < block.size() / 4; ++k) constants[k] = __builtin_bit_cast(float, in.le32());
        constant_rows = static_cast<uint32_t>(block.size() / 16);
        break;
      }
      case RecordedCommand::Type::BindTexture: {
        Gfx11Image* image = static_cast<Gfx11Image*>(cmd.image);
        if (cmd.unit >= rdna3::abi::kMaxSamplers || !image) [[unlikely]] return fail("a bad texture binding");
        a.textures[cmd.unit] = image;
        a.samplers[cmd.unit] = cmd.sampler;
        break;
      }
      case RecordedCommand::Type::SetViewport:
        viewport = cmd.viewport;
        break;
      case RecordedCommand::Type::SetScissor: {
        if (!in_pass) [[unlikely]] return fail("a scissor outside a pass");
        const Extent2D e = a.colors[0]->extent();
        const int64_t x0 = cmd.scissor.x > 0 ? cmd.scissor.x : 0, y0 = cmd.scissor.y > 0 ? cmd.scissor.y : 0;
        int64_t x1 = int64_t{cmd.scissor.x} + cmd.scissor.width, y1 = int64_t{cmd.scissor.y} + cmd.scissor.height;
        if (x1 > e.width) x1 = e.width;
        if (y1 > e.height) y1 = e.height;
        a.scissor = {static_cast<int32_t>(x0), static_cast<int32_t>(y0), x1 > x0 ? static_cast<uint32_t>(x1 - x0) : 0, y1 > y0 ? static_cast<uint32_t>(y1 - y0) : 0};
        break;
      }
      case RecordedCommand::Type::SetTopology:
        topology = cmd.topology;
        break;
      case RecordedCommand::Type::BeginQuery:
      case RecordedCommand::Type::EndQuery:
        return fail("occlusion queries");
      default:
        // (compute, storage bindings, copies, resolves and the rest: not done by this device, so the submit is refused rather than
        // reported as done)
        return fail("a command this device does not run");
      case RecordedCommand::Type::Draw:
      case RecordedCommand::Type::DrawIndexed: {
        if (!in_pass || !a.pipeline) [[unlikely]] return fail("a draw without a pass or a pipeline");
        const bool indexed = cmd.type == RecordedCommand::Type::DrawIndexed;
        if (indexed && !a.index_buffer) [[unlikely]] return fail("an indexed draw without indices");
        if (topology != PrimitiveTopology::TriangleList) [[unlikely]] return fail("lines and points");
        if (!(viewport.width > 0 && viewport.height > 0 && viewport.x >= -16384.0f && viewport.y >= -16384.0f && viewport.x + viewport.width <= 16384.0f && viewport.y + viewport.height <= 16384.0f &&
              viewport.min_depth >= 0 && viewport.max_depth <= 1 && viewport.min_depth <= viewport.max_depth)) [[unlikely]]
          return fail("a viewport the card cannot take");
        a.viewport = viewport;
        a.indexed = indexed;
        a.count = cmd.count;
        a.first = cmd.first;
        a.base_vertex = cmd.vertex_offset;
        a.constants = constants;
        a.constant_rows = constant_rows;
        if (a.scissor.width == 0 || a.scissor.height == 0) break;
        if (!run_draw(a)) return false;
        break;
      }
    }
  }
  return !in_pass;
}

bool Gfx11GraphicsDevice::present(IImage* image) {
  auto* img = static_cast<Gfx11Image*>(image);
  if (!img || !display_ || !(img->usage() & kImagePresent) || img->format() != Format::B8G8R8A8Unorm) [[unlikely]] return false;
  const Extent2D e = img->extent();
  // (the image's rows are `width` pixels of 0xAARRGGBB: the screen's own order)
  display_->blit(0, 0, e.width, e.height, img->color().data(), e.width);
  display_->present();
  return true;
}

}  // namespace graphics
