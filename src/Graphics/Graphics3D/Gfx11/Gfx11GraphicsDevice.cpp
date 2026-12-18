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

// A view of `bytes` bytes that lives as long as the caller keeps it (grown when a draw needs more, never shrunk).
// SQ_TEX_CLAMP_*: wrap 0, mirror 1, clamp to the last texel 2, mirror once then the last texel 3, the border colour 6.
// A parsed shader copied whole (TgsiShader holds Lists, so it has no copy constructor).
bool copy_tgsi(const gcn::TgsiShader& from, gcn::TgsiShader* to) {
  to->fragment = from.fragment;
  to->color0_writes_all_cbufs = from.color0_writes_all_cbufs;
  to->inputs = from.inputs, to->outputs = from.outputs, to->consts = from.consts, to->temps = from.temps, to->samplers = from.samplers;
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxInputs; ++k)
    to->input_semantic[k] = from.input_semantic[k], to->input_semantic_index[k] = from.input_semantic_index[k], to->input_flat[k] = from.input_flat[k];
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxOutputs; ++k) to->output_semantic[k] = from.output_semantic[k], to->output_semantic_index[k] = from.output_semantic_index[k];
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxSamplers; ++k) to->sampler_target[k] = from.sampler_target[k];
  for (const gcn::TgsiInst& i : from.instructions)
    if (!to->instructions.push_back(i)) [[unlikely]] return false;
  for (const gcn::TgsiImmediate& i : from.immediates)
    if (!to->immediates.push_back(i)) [[unlikely]] return false;
  return true;
}

uint8_t wrap_mode(AddressMode mode) {
  switch (mode) {
    case AddressMode::Repeat: return 0;
    case AddressMode::MirrorRepeat: return 1;
    case AddressMode::MirrorOnce: return 3;
    case AddressMode::ClampToBorder: return 6;
    default: return 2;
  }
}

bool ensure(allocators::IAllocator& allocator, ByteView* view, uint64_t bytes) {
  if (view->size() >= bytes) return true;
  release_view(allocator, *view);
  *view = allocate_view<uint8_t>(allocator, bytes);
  return view->size() >= bytes;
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
  Gfx11Module(allocators::IAllocator& allocator, ShaderStage stage) : shader(allocator), stage_(stage), code_(allocator) {}
  ShaderStage stage() const override { return stage_; }
  const List<uint32_t>& code() const { return code_; }
  List<uint32_t>& code() { return code_; }
  rdna3::ShaderInfo info;
  gcn::TgsiShader shader;   // (kept for a pixel shader that writes COLOR[0] to every target: compiled again for the pipeline's count)
  // What each register means (the TGSI declarations): a vertex shader's outputs and a pixel shader's inputs are linked by these, not by their order.
  uint32_t registers = 0;
  gcn::TgsiSemantic semantic[gcn::TgsiShader::kMaxInputs > gcn::TgsiShader::kMaxOutputs ? gcn::TgsiShader::kMaxInputs : gcn::TgsiShader::kMaxOutputs] = {};
  uint8_t semantic_index[sizeof semantic / sizeof semantic[0]] = {};

 private:
  ShaderStage stage_;
  List<uint32_t> code_;
};

// --- State translation ----------------------------------------------------------

uint8_t blend_factor(BlendFactor f) {
  // (graphics order: zero, one, src colour, 1 - src colour, src alpha, 1 - src alpha, dst colour, 1 - dst colour, dst alpha, 1 - dst alpha, saturate; the hardware's: dst alpha
  // is 6, dst colour 8. The constant factors are not among them: the device does not report DeviceInfo::blend_constant, so the kernel refuses pipelines that use them.)
  static const uint8_t kMap[11] = {0, 1, 2, 3, 4, 5, 8, 9, 6, 7, 10};
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 11 ? kMap[i] : 1;
}

uint8_t blend_op(BlendOp op) {
  static const uint8_t kMap[5] = {0, 1, 4, 2, 3};   // add, subtract (src - dst), reverse subtract (dst - src), min, max
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 5 ? kMap[i] : 0;
}

hardware::Gfx11Blend translate_blend(const GraphicsPipelineDesc& d) {
  hardware::Gfx11Blend b;
  if (d.blend.custom) {
    b.enable = d.blend.enable;
    b.color_src = blend_factor(d.blend.src_color);
    b.color_dst = blend_factor(d.blend.dst_color);
    b.color_op = blend_op(d.blend.color_op);
    b.alpha_src = blend_factor(d.blend.src_alpha);
    b.alpha_dst = blend_factor(d.blend.dst_alpha);
    b.alpha_op = blend_op(d.blend.alpha_op);
    b.write_mask = d.blend.write_mask;
  } else if (d.alpha_blend) {
    b.enable = true;   // source over destination, the alpha too (src + dst * (1 - src))
    b.color_src = 4;
    b.color_dst = 5;
    b.alpha_src = 1;
    b.alpha_dst = 5;
  }
  return b;
}

class Gfx11Pipeline final : public IPipeline {
 public:
  Gfx11Pipeline(allocators::IAllocator& allocator, const GraphicsPipelineDesc& desc) : desc_(desc), vertex_code_(allocator), pixel_code_(allocator) {}
  GraphicsPipelineDesc desc_;
  List<uint32_t> vertex_code_, pixel_code_;
  rdna3::ShaderInfo vertex_info, pixel_info;
  uint8_t ps_param[rdna3::abi::kMaxParams] = {};   // the vertex shader's parameter each pixel shader input slot reads (SPI_PS_INPUT_CNTL_k.OFFSET)
  hardware::Gfx11Blend blend;
};

}  // namespace

// --- The device ------------------------------------------------------------------

struct Gfx11GraphicsDevice::Scratch {
  explicit Scratch(allocators::IAllocator& a) : allocator(a) {}
  ~Scratch() {
    release_view(allocator, vertices);
    for (ArrayView<uint32_t>& v : targets) release_view(allocator, v);
  }
  allocators::IAllocator& allocator;
  ByteView vertices;
  ArrayView<uint32_t> targets[hardware::kGfx11MaxTargets];   // (only for a target the scissor does not cover in full: see run_draw)
};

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
  scratch_ = make<Scratch>(allocator, allocator);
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
  if (!desc.tgsi) return nullptr;
  gcn::TgsiShader shader(allocator_);
  const char* error = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(allocator_, StringView(desc.tgsi), &shader, &error, &line)) [[unlikely]] return nullptr;
  rdna3::Code code(allocator_);
  rdna3::ShaderInfo info;
  if (!rdna3::compile_tgsi(shader, code, &info, &error) || !code.ok() || info.fragment != (desc.stage == ShaderStage::Fragment)) return nullptr;
  Gfx11Module* module = make<Gfx11Module>(allocator_, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  module->info = info;
  const bool fragment = desc.stage == ShaderStage::Fragment;
  module->registers = fragment ? shader.inputs : shader.outputs;
  for (uint32_t k = 0; k < module->registers; ++k) {
    module->semantic[k] = fragment ? shader.input_semantic[k] : shader.output_semantic[k];
    module->semantic_index[k] = fragment ? shader.input_semantic_index[k] : shader.output_semantic_index[k];
  }
  for (const uint32_t w : code.words())
    if (!module->code().push_back(w)) [[unlikely]] {
      destroy(allocator_, module);
      return nullptr;
    }
  if (info.color0_broadcast) {
    module->shader.fragment = shader.fragment;
    module->shader.color0_writes_all_cbufs = true;
    if (!copy_tgsi(shader, &module->shader)) [[unlikely]] {
      destroy(allocator_, module);
      return nullptr;
    }
  }
  return module;
}
void Gfx11GraphicsDevice::destroy_shader_module(IShaderModule* module) { destroy(allocator_, static_cast<Gfx11Module*>(module)); }

IPipeline* Gfx11GraphicsDevice::create_graphics_pipeline(const GraphicsPipelineDesc& desc) {
  const Gfx11Module* vs = static_cast<const Gfx11Module*>(desc.vertex_shader);
  const Gfx11Module* fs = static_cast<const Gfx11Module*>(desc.fragment_shader);
  if (!vs || !fs || vs->stage() != ShaderStage::Vertex || fs->stage() != ShaderStage::Fragment) return nullptr;
  if (desc.color_target_count == 0 || desc.color_target_count > hardware::kGfx11MaxTargets || desc.independent_blend || desc.texture_count > rdna3::abi::kMaxSamplers ||
      desc.attribute_count > rdna3::abi::kMaxAttributes)
    return nullptr;
  // (no depth or stencil: the device has no depth images)
  if (desc.depth_test || desc.depth_write || desc.stencil.enable) return nullptr;
  // (the vertices are handed to the card repacked - run_draw - so an attribute may be of any format, at any offset, in any of the vertex buffer slots; not stepped by instance)
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const VertexAttribute& at = desc.attributes[i];
    if (at.location >= rdna3::abi::kMaxAttributes || at.per_instance || at.slot >= kMaxVertexBuffers || static_cast<uint32_t>(at.format) >= kVertexFormatCount ||
        (locations >> at.location & 1))
      return nullptr;
    const uint32_t stride = at.slot == 0 ? desc.vertex_stride : desc.slot_strides[at.slot];
    if (stride == 0 || at.offset > stride || vertex_format_bytes(at.format) > stride - at.offset) return nullptr;
    locations |= 1u << at.location;
  }
  if ((vs->info.attributes_used & ~locations) != 0) return nullptr;   // (an input of the vertex shader that nothing feeds)
  // (a colour of the pixel shader for every target the pipeline draws into; a shader with more exports them to nothing)
  if ((fs->info.color_outputs < desc.color_target_count && !fs->info.color0_broadcast) || (fs->info.samplers_used >> desc.texture_count) != 0) return nullptr;
  // Each input slot of the pixel shader reads the vertex shader's parameter of the same meaning (GENERIC[n] from GENERIC[n]), wherever the two
  // declare it; a pixel shader input the vertex shader does not write is refused.
  uint8_t ps_param[rdna3::abi::kMaxParams] = {};
  for (uint32_t k = 0; k < fs->registers; ++k) {
    const uint32_t attr = fs->info.input_attribute[k];
    if (attr == 0xFF) continue;
    if (attr >= rdna3::abi::kMaxParams) return nullptr;
    uint32_t param = 0xFF;
    for (uint32_t o = 0; o < vs->registers && param == 0xFF; ++o)
      if (vs->semantic[o] == fs->semantic[k] && vs->semantic_index[o] == fs->semantic_index[k]) param = vs->info.output_param[o];
    if (param == 0xFF) return nullptr;
    ps_param[attr] = static_cast<uint8_t>(param);
  }
  Gfx11Pipeline* p = make<Gfx11Pipeline>(allocator_, allocator_, desc);
  if (!p) [[unlikely]] return nullptr;
  for (uint32_t k = 0; k < rdna3::abi::kMaxParams; ++k) p->ps_param[k] = ps_param[k];
  p->desc_.vertex_shader = p->desc_.fragment_shader = nullptr;   // (the code is copied: the modules may go first)
  for (const uint32_t w : vs->code()) p->vertex_code_.push_back(w);
  if (fs->info.color0_broadcast && desc.color_target_count > 1) {
    // (COLOR[0] to each of the pipeline's targets: the pixel shader again, with that many exports)
    rdna3::Code code(allocator_);
    rdna3::ShaderInfo info;
    const char* error = nullptr;
    if (!rdna3::compile_tgsi(fs->shader, code, &info, &error, desc.color_target_count) || !code.ok()) [[unlikely]] {
      destroy(allocator_, p);
      return nullptr;
    }
    for (const uint32_t w : code.words()) p->pixel_code_.push_back(w);
    if (p->pixel_code_.count() != code.size()) [[unlikely]] {
      destroy(allocator_, p);
      return nullptr;
    }
    p->pixel_info = info;
  } else {
    for (const uint32_t w : fs->code()) p->pixel_code_.push_back(w);
    if (p->pixel_code_.count() != fs->code().count()) [[unlikely]] {
      destroy(allocator_, p);
      return nullptr;
    }
    p->pixel_info = fs->info;
  }
  if (p->vertex_code_.count() != vs->code().count()) [[unlikely]] {
    destroy(allocator_, p);
    return nullptr;
  }
  p->vertex_info = vs->info;
  p->blend = translate_blend(desc);
  return p;
}
void Gfx11GraphicsDevice::destroy_pipeline(IPipeline* pipeline) { destroy(allocator_, static_cast<Gfx11Pipeline*>(pipeline)); }

ICommandBuffer* Gfx11GraphicsDevice::create_command_buffer() { return make<CommandRecorder>(allocator_, allocator_); }
void Gfx11GraphicsDevice::destroy_command_buffer(ICommandBuffer* commands) { destroy(allocator_, static_cast<CommandRecorder*>(commands)); }

// One draw on the card: the targets' contents as the starting point, read back inside the scissor.
bool Gfx11GraphicsDevice::run_draw(const DrawArgs& a) {
  const Gfx11Pipeline& pipe = *a.pipeline;
  const GraphicsPipelineDesc& pd = pipe.desc_;
  Scratch& s = *scratch_;
  if (a.count == 0 || a.count % 3 != 0) [[unlikely]] return fail("a draw that is not a list of triangles");
  if (pd.color_target_count > a.target_count) [[unlikely]] return fail("a pipeline of more colour targets than the pass has");
  const uint32_t width = a.colors[0]->extent().width, height = a.colors[0]->extent().height;

  Gfx11DrawRequest r;
  r.vertex_code = ArrayView<const uint32_t>(pipe.vertex_code_.view().data(), pipe.vertex_code_.count());
  r.pixel_code = ArrayView<const uint32_t>(pipe.pixel_code_.view().data(), pipe.pixel_code_.count());
  r.vertex_info = pipe.vertex_info;
  r.pixel_info = pipe.pixel_info;
  r.width = width;
  r.height = height;
  r.target_count = pd.color_target_count;
  for (uint32_t n = 0; n < r.target_count; ++n) r.targets[n] = a.colors[n]->color();
  r.blend = pipe.blend;
  r.cull = pd.cull_mode == CullMode::Back ? 2 : pd.cull_mode == CullMode::Front ? 1 : 0;
  r.front_clockwise = pd.front_face == FrontFace::Clockwise;
  r.viewport_x = a.viewport.x;
  r.viewport_y = a.viewport.y;
  r.viewport_width = a.viewport.width;
  r.viewport_height = a.viewport.height;
  r.min_depth = a.viewport.min_depth;
  r.max_depth = a.viewport.max_depth;
  r.scissor_x = static_cast<uint32_t>(a.scissor.x);
  r.scissor_y = static_cast<uint32_t>(a.scissor.y);
  r.scissor_width = a.scissor.width;
  r.scissor_height = a.scissor.height;
  for (uint32_t k = 0; k < rdna3::abi::kMaxParams; ++k) r.ps_param[k] = pipe.ps_param[k];   // (linked by meaning when the pipeline was made)
  r.constants = ArrayView<const float>(a.constants, uint64_t{a.constant_rows} * 4);

  // The vertices. The card gets them repacked: one record for each vertex the draw reaches, in draw order (an indexed draw's indices
  // resolved here), with every input of the vertex shader as four 32-bit values one after the other (what the shader's input register
  // holds: read_vertex_attribute). So the attributes may be of any VertexFormat and come from any of the vertex buffer slots.
  ConstByteView streams[kMaxVertexBuffers];
  uint32_t strides[kMaxVertexBuffers] = {};
  uint64_t reachable = ~uint64_t{0};   // vertices every slot in use has
  for (uint32_t i = 0; i < pd.attribute_count; ++i) {
    const uint32_t slot = pd.attributes[i].slot;
    if (strides[slot]) continue;
    if (!a.vertex_buffers[slot]) [[unlikely]] return fail("a vertex buffer slot the pipeline reads has no buffer");
    const ByteView mapped = a.vertex_buffers[slot]->map();
    ByteView region;
    if (a.vertex_offsets[slot] > mapped.size() || !mapped.try_subview(a.vertex_offsets[slot], mapped.size() - a.vertex_offsets[slot], &region)) [[unlikely]]
      return fail("the vertex buffer offset is outside the buffer");
    streams[slot] = ConstByteView(region.data(), region.size());
    strides[slot] = slot == 0 ? pd.vertex_stride : pd.slot_strides[slot];
    const uint64_t records = region.size() / strides[slot];
    if (records < reachable) reachable = records;
  }
  if (pd.attribute_count == 0) [[unlikely]] return fail("a pipeline without vertex attributes");
  uint32_t inputs = 0;
  for (uint32_t location = 0; location < rdna3::abi::kMaxAttributes; ++location)
    if (pipe.vertex_info.attributes_used >> location & 1) inputs = location + 1;
  const uint32_t record_bytes = 16 * (inputs ? inputs : 1);
  if (a.count > (uint64_t{32} << 20) / record_bytes || !ensure(allocator_, &s.vertices, uint64_t{a.count} * record_bytes)) [[unlikely]] return fail("out of memory");
  ByteView index_memory;
  const uint32_t index_size = a.index_type == IndexType::Uint16 ? 2 : 4;
  if (a.indexed) index_memory = a.index_buffer->map();
  {
    ByteWriter w(s.vertices.first(uint64_t{a.count} * record_bytes));
    for (uint32_t n = 0; n < a.count; ++n) {
      uint64_t vertex = 0;
      if (a.indexed) {
        const uint64_t at = a.index_offset + uint64_t{a.first + n} * index_size;
        if (at > index_memory.size() || index_memory.size() - at < index_size) [[unlikely]] return fail("an index beyond the index buffer");
        uint32_t v = index_memory[at] | (uint32_t{index_memory[at + 1]} << 8);
        if (index_size == 4) v |= (uint32_t{index_memory[at + 2]} << 16) | (uint32_t{index_memory[at + 3]} << 24);
        const int64_t with_base = int64_t{v} + a.base_vertex;
        if (with_base < 0 || static_cast<uint64_t>(with_base) >= reachable) [[unlikely]] return fail("an index beyond the vertex buffer");
        vertex = static_cast<uint64_t>(with_base);
      } else {
        vertex = uint64_t{a.first} + n;
        if (vertex >= reachable) [[unlikely]] return fail("a draw beyond the vertex buffer");
      }
      Vec4 values[rdna3::abi::kMaxAttributes] = {};
      for (uint32_t i = 0; i < pd.attribute_count; ++i) {
        const VertexAttribute& at = pd.attributes[i];
        values[at.location] = read_vertex_attribute(streams[at.slot], vertex * strides[at.slot] + at.offset, at.format);
      }
      for (uint32_t location = 0; location < record_bytes / 16; ++location) {
        const Vec4& value = values[location];
        w.le32(__builtin_bit_cast(uint32_t, value.x));
        w.le32(__builtin_bit_cast(uint32_t, value.y));
        w.le32(__builtin_bit_cast(uint32_t, value.z));
        w.le32(__builtin_bit_cast(uint32_t, value.w));
      }
    }
    if (!w.ok()) [[unlikely]] return fail("out of memory");
  }
  r.vertices = ConstByteView(s.vertices.data(), uint64_t{a.count} * record_bytes);
  r.vertex_stride = record_bytes;
  r.vertex_count = a.count;

  // The textures: 2D RGBA8, the rows as they are.
  for (uint32_t u = 0; u < pd.texture_count; ++u) {
    if (!(pipe.pixel_info.samplers_used >> u & 1)) continue;
    const Gfx11Image* t = a.textures[u];
    if (!t || t->color().empty() || !(t->usage() & kImageSampled)) [[unlikely]] return fail("a texture that is not bound");
    hardware::Gfx11Texture& gt = r.textures[u];
    gt.pixels = ArrayView<const uint32_t>(t->color().data(), t->color().size());
    gt.width = t->extent().width;
    gt.height = t->extent().height;
    gt.linear = a.samplers[u].filter == Filter::Linear;
    gt.wrap_u = wrap_mode(a.samplers[u].address_u);
    gt.wrap_v = wrap_mode(a.samplers[u].address_v);
    gt.border = static_cast<uint8_t>(a.samplers[u].border);   // (BorderColor is numbered as the sampler's border colour type)
  }

  switch (rings_.draw(r)) {
    case hardware::AmdGfx11Rings::Error::None: break;
    case hardware::AmdGfx11Rings::Error::NoMemory: return fail("the draw does not fit the card's draw block");
    case hardware::AmdGfx11Rings::Error::Timeout: return fail("the card did not finish the draw");
    default: return fail("a draw the card cannot take");
  }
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
