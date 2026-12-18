// The CPU renderer's draw offload (DrawOffload.hpp) and the Strix Halo side of it (Gfx11Program): which draws are offered and what an offer
// holds, that a declined draw comes out as the CPU draws it, that an offload's pixels are what the targets keep, and how a program is linked and
// a draw request built for the engine (the request is checked here; the engine itself only runs on the machine).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Graphics/Graphics3D/DrawOffload.hpp"
#include "Graphics/Graphics3D/Gfx11/Gfx11Program.hpp"
#include "Graphics/Graphics3D/Software/SoftwareDevice.hpp"

using namespace graphics;

// (Gfx11Program's run_draw hands its request to the engine; nothing here runs it, so the engine's side is not linked)
hardware::AmdGfx11Rings::Error hardware::AmdGfx11Rings::draw(const Gfx11DrawRequest&) { return Error::BadState; }

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

constexpr uint32_t kSize = 16;
constexpr uint32_t kOffloadColour = 0xFF123456u;   // what the fake offload paints (0xAARRGGBB)

// --- Shaders -----------------------------------------------------------------------------------------------------------------------------

static const char kVertexTgsi[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[1]\n  2: END\n";
static const char kFragmentTgsi[] = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";

// position from attribute 0 (x, y, z), the colour from attribute 1
static void pass_vertex(const Vec4* a, const uint8_t*, ShaderIo* out) {
  out->position = {a[0].x, a[0].y, a[0].z, 1.0f};
  out->varying[0] = a[1];
}
static bool varying_colour(const Vec4* v, const uint8_t*, Vec4* colour) {
  *colour = v[0];
  return true;
}

// --- The fake offload ----------------------------------------------------------------------------------------------------------------------

struct FakeOffload final : IDrawOffload {
  bool accept = true;
  int offers = 0;
  OffloadDraw last;
  std::vector<const IPipeline*> forgotten;
  bool draw(const OffloadDraw& d) override {
    ++offers;
    last = d;
    if (!accept) return false;
    // (paints the scissor of every target: R, G, B, A bytes for an rgba target)
    const uint32_t value = 0;
    (void)value;
    for (uint32_t n = 0; n < d.target_count; ++n)
      for (uint32_t y = d.scissor.y; y < d.scissor.y + d.scissor.height; ++y)
        for (uint32_t x = d.scissor.x; x < d.scissor.x + d.scissor.width; ++x)
          d.targets[n].pixels[uint64_t{y} * d.width + x] = d.targets[n].rgba ? 0xFF563412u : kOffloadColour;
    return true;
  }
  void forget_pipeline(const IPipeline* p) override { forgotten.push_back(p); }
};

// --- A scene -----------------------------------------------------------------------------------------------------------------------------

struct Options {
  Format format = Format::B8G8R8A8Unorm;
  bool depth_test = false;
  uint32_t instances = 1;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  bool query = false;
  bool tgsi = true;
  bool sampler_constants = false;
  bool unbound_slot = false;       // attribute 1 reads slot 1, which nothing is bound to
  bool viewport = false;           // a viewport of the left half
  bool scissor = false;            // a scissor of 4..12 x 2..6
  bool texture = false;            // a texture unit (2D, one level) the pipeline names
  bool mipmapped_texture = false;  // ... of two levels
  uint32_t vertex_offset = 0;      // bytes into the vertex buffer
  bool indexed = false;
};

struct Rig {
  TestAllocator alloc;
  SoftwareDevice device{alloc, nullptr};
  FakeOffload offload;
  IImage* colour = nullptr;
  IImage* depth = nullptr;
  IImage* texture = nullptr;
  explicit Rig(bool with_offload) {
    if (with_offload) device.set_draw_offload(&offload);
  }
  ~Rig() {
    if (colour) device.destroy_image(colour);
    if (depth) device.destroy_image(depth);
    if (texture) device.destroy_image(texture);
  }
  std::vector<uint32_t> pixels() {
    std::vector<uint32_t> out(kSize * kSize);
    CHECK(colour->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
};

// A triangle covering the left half and the top of the target in two colours; the pipeline, its buffers and the pass as `o` says.
static bool run(Rig& r, const Options& o, IPipeline** kept_pipeline = nullptr) {
  r.colour = r.device.create_image({{kSize, kSize}, o.format, kImageColorAttachment});
  if (o.depth_test) r.depth = r.device.create_image({{kSize, kSize}, Format::D32Float, kImageDepthAttachment});
  ShaderModuleDesc vd;
  vd.stage = ShaderStage::Vertex;
  vd.vertex_function = pass_vertex;
  vd.tgsi = o.tgsi ? kVertexTgsi : nullptr;
  ShaderModuleDesc fd;
  fd.stage = ShaderStage::Fragment;
  fd.fragment_function = varying_colour;
  fd.tgsi = o.tgsi ? kFragmentTgsi : nullptr;
  fd.sampler_constants = o.sampler_constants;
  IShaderModule* vs = r.device.create_shader_module(vd);
  IShaderModule* fs = r.device.create_shader_module(fd);
  GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 28;
  pd.attribute_count = 2;
  pd.attributes[0] = {0, VertexFormat::Float3, 0};
  pd.attributes[1] = {1, VertexFormat::Float4, 12};
  if (o.unbound_slot) {
    pd.attributes[1] = {1, VertexFormat::Float4, 0, false, 1};
    pd.slot_strides[1] = 16;
  }
  pd.varying_count = 1;
  pd.cull_mode = CullMode::None;
  pd.depth_test = o.depth_test;
  if (o.texture || o.mipmapped_texture) {
    // (a fragment shader that samples: the textured function, for the CPU)
    pd.texture_count = 1;
  }
  IPipeline* pipeline = (o.texture || o.mipmapped_texture) ? nullptr : r.device.create_graphics_pipeline(pd);
  if (o.texture || o.mipmapped_texture) {
    fd.fragment_function = nullptr;
    fd.textured_fragment_function = [](const Vec4* v, const uint8_t*, const ITextureSet&, Vec4* colour) {
      *colour = v[0];
      return true;
    };
    r.device.destroy_shader_module(fs);
    fs = r.device.create_shader_module(fd);
    pd.fragment_shader = fs;
    pipeline = r.device.create_graphics_pipeline(pd);
    ImageDesc td{{4, 4}, Format::R8G8B8A8Unorm, kImageSampled};
    if (o.mipmapped_texture) td.mip_levels = 2;
    r.texture = r.device.create_image(td);
    CHECK(r.texture != nullptr);
  }
  CHECK(vs && fs && pipeline);
  if (!vs || !fs || !pipeline) return false;
  // left half: (-1,-1) (0,-1) (-1,1) red to green; three more vertices so an index can pick them
  std::vector<float> v = {-1, -1, 0.5f, 1, 0, 0, 1, 0, -1, 0.5f, 0, 1, 0, 1, -1, 1, 0.5f, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0};
  std::vector<uint8_t> bytes(o.vertex_offset + v.size() * 4);
  memcpy(bytes.data() + o.vertex_offset, v.data(), v.size() * 4);
  IBuffer* vb = r.device.create_buffer(bytes.size(), kBufferVertex);
  memcpy(vb->map().data(), bytes.data(), bytes.size());
  vb->unmap();
  const uint16_t indices[3] = {0, 1, 2};
  IBuffer* ib = r.device.create_buffer(sizeof indices, kBufferIndex);
  memcpy(ib->map().data(), indices, sizeof indices);
  ib->unmap();
  ICommandBuffer* cb = r.device.create_command_buffer();
  cb->begin();
  RenderPassBegin pass;
  pass.color = r.colour;
  pass.depth = r.depth;
  pass.clear_color = true;
  pass.clear_color_value = {0.2f, 0.4f, 0.6f, 1.0f};
  pass.clear_depth = o.depth_test;
  cb->begin_render_pass(pass);
  if (o.viewport) cb->set_viewport({0, 0, kSize / 2.0f, kSize, 0, 1});
  if (o.scissor) cb->set_scissor({4, 2, 8, 4});
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb, o.vertex_offset);
  if (o.indexed) cb->bind_index_buffer(ib, IndexType::Uint16);
  if (r.texture) cb->bind_texture(0, r.texture, SamplerDesc());
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  cb->push_constants(constants, 32);   // (two rows: offered as they were pushed)
  if (o.topology != PrimitiveTopology::TriangleList) cb->set_primitive_topology(o.topology);
  if (o.query) cb->begin_occlusion_query(0);
  if (o.indexed) cb->draw_indexed(3, 0, 0, o.instances);
  else cb->draw(3, 0, o.instances);
  if (o.query) cb->end_occlusion_query();
  cb->end_render_pass();
  const bool ok = cb->end() && r.device.submit(cb);
  r.device.destroy_command_buffer(cb);
  r.device.destroy_buffer(vb);
  r.device.destroy_buffer(ib);
  if (kept_pipeline) *kept_pipeline = pipeline;
  else r.device.destroy_pipeline(pipeline);
  r.device.destroy_shader_module(vs);
  r.device.destroy_shader_module(fs);
  return ok;
}

// --- The CPU renderer's side -----------------------------------------------------------------------------------------------------------------

static void test_offered_and_drawn() {
  Rig r(true);
  IPipeline* pipeline = nullptr;
  CHECK(run(r, Options(), &pipeline));
  CHECK(r.offload.offers == 1 && r.device.offloaded_draws() == 1);
  const OffloadDraw& d = r.offload.last;
  CHECK(d.pipeline == pipeline && d.desc && d.desc->attribute_count == 2 && d.desc->cull_mode == CullMode::None);
  CHECK(d.vertex_tgsi == kVertexTgsi && d.fragment_tgsi == kFragmentTgsi);
  CHECK(d.target_count == 1 && d.width == kSize && d.height == kSize && !d.targets[0].rgba && d.targets[0].pixels.size() == kSize * kSize);
  CHECK(d.count == 3 && d.first == 0 && !d.indexed && d.streams[0].size() == 7 * 4 * 4 && d.streams[1].empty());
  CHECK(d.constants.size() == 32);
  CHECK(d.viewport.width == kSize && d.viewport.height == kSize && d.scissor.x == 0 && d.scissor.width == kSize && d.scissor.height == kSize);
  // the pixels are the offload's (it painted the whole scissor) and nothing else touched them
  for (uint32_t p : r.pixels()) CHECK(p == kOffloadColour);
  // the pipeline is forgotten when it goes
  r.device.destroy_pipeline(pipeline);
  CHECK(r.offload.forgotten.size() == 1 && r.offload.forgotten[0] == pipeline);
}

static void test_declined_is_the_cpu() {
  Rig plain(false), declined(true);
  declined.offload.accept = false;
  Options o;
  o.indexed = true;
  o.vertex_offset = 8;
  CHECK(run(plain, o) && run(declined, o));
  CHECK(declined.offload.offers == 1 && declined.device.offloaded_draws() == 0);
  CHECK(plain.pixels() == declined.pixels());
  // (the offer of an indexed draw from an offset: the views start there)
  const OffloadDraw& d = declined.offload.last;
  CHECK(d.indexed && d.indices.size() == 6 && d.index_type == IndexType::Uint16 && d.streams[0].size() == 7 * 4 * 4);
  // and the CPU drew something: the left half is not the clear colour
  CHECK(plain.pixels()[2 * kSize + 1] != plain.pixels()[2 * kSize + kSize - 2]);
}

static void test_not_offered() {
  struct Case {
    const char* name;
    Options o;
  } cases[9];
  cases[0].name = "depth test", cases[0].o.depth_test = true;
  cases[1].name = "two instances", cases[1].o.instances = 2;
  cases[2].name = "lines", cases[2].o.topology = PrimitiveTopology::LineList;
  cases[3].name = "a query open", cases[3].o.query = true;
  cases[4].name = "no TGSI", cases[4].o.tgsi = false;
  cases[5].name = "sampler constants", cases[5].o.sampler_constants = true;
  cases[6].name = "an unbound slot", cases[6].o.unbound_slot = true;
  cases[7].name = "a float target", cases[7].o.format = Format::R32G32B32A32Float;
  cases[8].name = "an sRGB target", cases[8].o.format = Format::B8G8R8A8Srgb;
  for (const Case& c : cases) {
    Rig r(true);
    run(r, c.o);
    if (r.offload.offers != 0) printf("FAILED: offered with %s\n", c.name), ++g_failed;
  }
}

static void test_rgba_target() {
  Rig r(true);
  Options o;
  o.format = Format::R8G8B8A8Unorm;
  CHECK(run(r, o));
  CHECK(r.offload.offers == 1 && r.offload.last.targets[0].rgba);
  // the bytes the offload wrote (R 0x12, G 0x34, B 0x56, A 0xFF) read back as 0xAARRGGBB
  for (uint32_t p : r.pixels()) CHECK(p == kOffloadColour);
}

static void test_viewport_and_scissor() {
  Rig r(true);
  Options o;
  o.viewport = true;
  CHECK(run(r, o));
  // (the scissor narrowed to the viewport's pixels)
  CHECK(r.offload.last.scissor.x == 0 && r.offload.last.scissor.width == kSize / 2 && r.offload.last.scissor.height == kSize);
  const std::vector<uint32_t> px = r.pixels();
  CHECK(px[0] == kOffloadColour && px[kSize - 1] != kOffloadColour);
  Rig s(true);
  o = Options();
  o.scissor = true;
  CHECK(run(s, o));
  CHECK(s.offload.last.scissor.x == 4 && s.offload.last.scissor.y == 2 && s.offload.last.scissor.width == 8 && s.offload.last.scissor.height == 4);
}

static void test_textures() {
  Rig r(true);
  Options o;
  o.texture = true;
  CHECK(run(r, o));
  CHECK(r.offload.offers == 1 && r.offload.last.textures[0].pixels.size() == 16 && r.offload.last.textures[0].width == 4 && r.offload.last.textures[0].rgba);
  Rig m(true);
  o = Options();
  o.mipmapped_texture = true;
  CHECK(run(m, o));
  // (offered, with the unit it cannot describe empty: the engine declines it if its shader samples it)
  CHECK(m.offload.offers == 1 && m.offload.last.textures[0].pixels.empty());
}

// --- The engine's side: programs and requests ------------------------------------------------------------------------------------------------

static GraphicsPipelineDesc engine_pipeline() {
  GraphicsPipelineDesc pd;
  pd.vertex_stride = 28;
  pd.attribute_count = 2;
  pd.attributes[0] = {0, VertexFormat::Float3, 0};
  pd.attributes[1] = {1, VertexFormat::Float4, 12};
  pd.varying_count = 1;
  pd.cull_mode = CullMode::None;
  return pd;
}

static void test_link() {
  TestAllocator a;
  {
    gfx11::Stage vs(a), fs(a);
    CHECK(gfx11::compile_stage(a, kVertexTgsi, ShaderStage::Vertex, &vs) && gfx11::compile_stage(a, kFragmentTgsi, ShaderStage::Fragment, &fs));
    CHECK(!gfx11::compile_stage(a, kFragmentTgsi, ShaderStage::Vertex, &vs) || vs.stage == ShaderStage::Vertex);
    CHECK(gfx11::compile_stage(a, kVertexTgsi, ShaderStage::Vertex, &vs));
    CHECK(!gfx11::compile_stage(a, nullptr, ShaderStage::Vertex, &vs));
    CHECK(!gfx11::compile_stage(a, "VERT\nDCL SV[0], VERTEXID\n  0: END\n", ShaderStage::Vertex, &vs));   // (system values: the CPU's)
    CHECK(gfx11::compile_stage(a, kVertexTgsi, ShaderStage::Vertex, &vs));
    {
      gfx11::Program p(a);
      CHECK(gfx11::link_program(a, vs, fs, engine_pipeline(), &p) && p.vertex_code.count() && p.pixel_code.count() && !p.blend.enable);
      CHECK(p.desc.vertex_shader == nullptr);
    }
    // the state the engine does not draw, each alone
    struct Refused {
      const char* name;
      void (*change)(GraphicsPipelineDesc&);
    } refused[] = {
        {"depth test", [](GraphicsPipelineDesc& d) { d.depth_test = true; }},
        {"depth write", [](GraphicsPipelineDesc& d) { d.depth_write = true; }},
        {"stencil", [](GraphicsPipelineDesc& d) { d.stencil.enable = true; }},
        {"multisample", [](GraphicsPipelineDesc& d) { d.multisample = true; }},
        {"alpha to coverage", [](GraphicsPipelineDesc& d) { d.alpha_to_coverage = true; }},
        {"forced samples", [](GraphicsPipelineDesc& d) { d.forced_samples = 4; }},
        {"conservative", [](GraphicsPipelineDesc& d) { d.conservative = true; }},
        {"wireframe", [](GraphicsPipelineDesc& d) { d.fill_mode = FillMode::Wireframe; }},
        {"logic op", [](GraphicsPipelineDesc& d) { d.logic_op_enable = true; }},
        {"clip distances", [](GraphicsPipelineDesc& d) { d.clip_distances = 1; }},
        {"no depth clip", [](GraphicsPipelineDesc& d) { d.depth_clip = false; }},
        {"independent blend", [](GraphicsPipelineDesc& d) { d.independent_blend = true; }},
        {"stream output", [](GraphicsPipelineDesc& d) { d.stream_output_count = 1; }},
        {"fragment stores", [](GraphicsPipelineDesc& d) { d.fragment_stores = true; }},
        {"per-instance attribute", [](GraphicsPipelineDesc& d) { d.attributes[1].per_instance = true; }},
        {"constant blend", [](GraphicsPipelineDesc& d) { d.blend.custom = d.blend.enable = true, d.blend.src_color = BlendFactor::ConstantColor; }},
        {"second source", [](GraphicsPipelineDesc& d) { d.blend.custom = d.blend.enable = true, d.blend.dst_alpha = BlendFactor::InvSrc1Alpha; }},
        {"two targets, one colour", [](GraphicsPipelineDesc& d) { d.color_target_count = 2; }},
        {"no attribute 1", [](GraphicsPipelineDesc& d) { d.attribute_count = 1; }},
    };
    for (const Refused& c : refused) {
      GraphicsPipelineDesc pd = engine_pipeline();
      c.change(pd);
      gfx11::Program p(a);
      if (gfx11::link_program(a, vs, fs, pd, &p)) printf("FAILED: linked with %s\n", c.name), ++g_failed;
    }
    // a blend the engine does: the factors in the card's numbers (dst alpha 6, dst colour 8), a constant factor with blending off is no matter
    GraphicsPipelineDesc pd = engine_pipeline();
    pd.blend.custom = pd.blend.enable = true;
    pd.blend.src_color = BlendFactor::DstAlpha, pd.blend.dst_color = BlendFactor::DstColor, pd.blend.color_op = BlendOp::ReverseSubtract;
    pd.blend.src_alpha = BlendFactor::SrcAlphaSaturate, pd.blend.dst_alpha = BlendFactor::InvDstColor, pd.blend.alpha_op = BlendOp::Max;
    gfx11::Program p(a);
    CHECK(gfx11::link_program(a, vs, fs, pd, &p));
    CHECK(p.blend.enable && p.blend.color_src == 6 && p.blend.color_dst == 8 && p.blend.color_op == 4 && p.blend.alpha_src == 10 && p.blend.alpha_dst == 9 && p.blend.alpha_op == 3);
    pd.blend.enable = false;
    pd.blend.src_color = BlendFactor::ConstantColor;
    gfx11::Program q(a);
    CHECK(gfx11::link_program(a, vs, fs, pd, &q) && !q.blend.enable);
  }
  CHECK(a.live == 0);
}

static void test_request() {
  TestAllocator a;
  {
    gfx11::Stage vs(a), fs(a);
    CHECK(gfx11::compile_stage(a, kVertexTgsi, ShaderStage::Vertex, &vs) && gfx11::compile_stage(a, kFragmentTgsi, ShaderStage::Fragment, &fs));
    gfx11::Program p(a);
    CHECK(gfx11::link_program(a, vs, fs, engine_pipeline(), &p));
    gfx11::DrawScratch scratch(a);
    std::vector<uint32_t> target(kSize * kSize, 0xFF000000u);
    // four vertices, x = 10 + i, the colour (i, 0, 0, 1)
    std::vector<float> v;
    for (int i = 0; i < 4; ++i) v.insert(v.end(), {10.0f + i, 0, 0, static_cast<float>(i), 0, 0, 1});
    const uint32_t idx32[3] = {3, 1, 2};
    gfx11::DrawInput in;
    in.targets[0] = ArrayView<uint32_t>(target.data(), target.size());
    in.target_rgba[0] = true;
    in.target_count = 1, in.width = kSize, in.height = kSize;
    in.viewport = {0, 0, kSize, kSize, 0, 1};
    in.scissor = {0, 0, kSize, kSize};
    in.streams[0] = ConstByteView(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 4);
    in.indices = ConstByteView(reinterpret_cast<const uint8_t*>(idx32), sizeof idx32);
    in.index_type = IndexType::Uint32;
    in.indexed = true;
    in.count = 3;
    in.base_vertex = -1;   // (3, 1, 2 become 2, 0, 1)
    hardware::Gfx11DrawRequest r;
    CHECK(gfx11::build_request(scratch, p, in, &r) == nullptr);
    CHECK(r.vertex_count == 3 && r.vertex_stride == 32 && r.target_count == 1 && r.target_rgba[0] && r.width == kSize);
    // the repacked records: position (x, 0, 0) then the colour, as four floats each, in index order
    auto value = [&](uint32_t vertex, uint32_t word) {
      float f;
      memcpy(&f, r.vertices.data() + vertex * 32 + word * 4, 4);
      return f;
    };
    CHECK(value(0, 0) == 12.0f && value(1, 0) == 10.0f && value(2, 0) == 11.0f && value(0, 3) == 1.0f && value(0, 4) == 2.0f && value(1, 7) == 1.0f);
    // an index past the vertices, a draw that is not triangles, an index buffer too short: refused, the target untouched
    in.base_vertex = 1;   // (3 + 1 = 4: past the four)
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    in.base_vertex = 0;
    in.count = 4;
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    in.count = 3;
    in.indices = in.indices.subview(0, 8);
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    in.indexed = false;
    in.first = 2;   // (vertices 2, 3, 4: past the end)
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    in.first = 1;
    CHECK(gfx11::build_request(scratch, p, in, &r) == nullptr && value(0, 0) == 11.0f);
    // a target of the wrong size, a stream that is not bound
    in.targets[0] = in.targets[0].subview(0, 10);
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    in.targets[0] = ArrayView<uint32_t>(target.data(), target.size());
    in.streams[0] = ConstByteView();
    CHECK(gfx11::build_request(scratch, p, in, &r) != nullptr);
    for (uint32_t px : target) CHECK(px == 0xFF000000u);
  }
  CHECK(a.live == 0);
}

// Images in video memory: those the engine could use in place come from it (and go back to it), the others and those past a full one from
// ordinary memory; a draw into one is offered with its pixels there.
struct FakeVideoMemory final : allocators::IAllocator {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(1u << 20);
  uint64_t next = 0;
  int live = 0;
  bool contains(const void* p) const { return p >= bytes.data() && p < bytes.data() + bytes.size(); }
  void* allocate(uint64_t size) override {
    if (size > bytes.size() - next) return nullptr;
    void* p = bytes.data() + next;
    next += (size + 4095) & ~uint64_t{4095};
    ++live;
    return p;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { live -= p != nullptr; }
};

static void test_video_memory() {
  FakeVideoMemory video;
  {
    Rig r(true);
    r.device.set_video_memory(&video);
    Options o;
    o.format = Format::B8G8R8A8Unorm;
    // (kSize is 16: not a row the engine can use in place, so ordinary memory)
    CHECK(run(r, o));
    CHECK(video.live == 0 && !video.contains(r.offload.last.targets[0].pixels.data()));
    // 64 wide: video memory, and the offer's pixels are there
    IImage* in_video = r.device.create_image({{64, 16}, Format::B8G8R8A8Unorm, kImageColorAttachment});
    IImage* rgba = r.device.create_image({{128, 8}, Format::R8G8B8A8Unorm, kImageSampled});
    IImage* srgb = r.device.create_image({{64, 16}, Format::B8G8R8A8Srgb, kImageColorAttachment});
    ImageDesc levels_desc{{64, 64}, Format::B8G8R8A8Unorm, kImageSampled};
    levels_desc.mip_levels = 2;
    IImage* levels = r.device.create_image(levels_desc);
    CHECK(in_video && rgba && srgb && levels && video.live == 2);
    // (they work as any image: written and read back)
    std::vector<uint32_t> px(64 * 16, 0x80402010u), back(64 * 16);
    CHECK(in_video->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())) && in_video->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
    // full: ordinary memory
    IImage* big = r.device.create_image({{1024, 1024}, Format::B8G8R8A8Unorm, kImageColorAttachment});
    CHECK(big && video.live == 2);
    r.device.destroy_image(big);
    r.device.destroy_image(levels);
    r.device.destroy_image(srgb);
    r.device.destroy_image(rgba);
    r.device.destroy_image(in_video);
    CHECK(video.live == 0);
  }
  CHECK(video.live == 0);
}

static void test_request_in_place() {
  TestAllocator a;
  {
    gfx11::Stage vs(a), fs(a);
    CHECK(gfx11::compile_stage(a, kVertexTgsi, ShaderStage::Vertex, &vs) && gfx11::compile_stage(a, kFragmentTgsi, ShaderStage::Fragment, &fs));
    gfx11::Program p(a);
    CHECK(gfx11::link_program(a, vs, fs, engine_pipeline(), &p));
    gfx11::DrawScratch scratch(a);
    std::vector<float> v;
    for (int i = 0; i < 3; ++i) v.insert(v.end(), {0, 0, 0, 1, 0, 0, 1});
    auto request = [&](uint32_t width, uint64_t address, hardware::Gfx11DrawRequest* r) {
      std::vector<uint32_t> target(uint64_t{width} * 4);
      gfx11::DrawInput in;
      in.targets[0] = ArrayView<uint32_t>(target.data(), target.size());
      in.target_address[0] = address;
      in.target_count = 1, in.width = width, in.height = 4;
      in.viewport = {0, 0, static_cast<float>(width), 4, 0, 1};
      in.scissor = {0, 0, width, 4};
      in.streams[0] = ConstByteView(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 4);
      in.count = 3;
      return gfx11::build_request(scratch, p, in, r) == nullptr;
    };
    hardware::Gfx11DrawRequest r;
    CHECK(request(128, 0x8000100000ull, &r) && r.target_address[0] == 0x8000100000ull);
    CHECK(request(100, 0x8000100000ull, &r) && r.target_address[0] == 0);   // (rows the engine cannot use: copied)
    CHECK(request(128, 0x8000100040ull, &r) && r.target_address[0] == 0);   // (off 256 bytes: copied)
    CHECK(request(128, 0, &r) && r.target_address[0] == 0);
    CHECK(gfx11::in_place(0x100, 64) && !gfx11::in_place(0, 64) && !gfx11::in_place(0x100, 65) && !gfx11::in_place(0x180, 64));
  }
  CHECK(a.live == 0);
}

static void test_samplers() {
  SamplerDesc s;
  CHECK(gfx11::sampler_supported(s));
  s.filter = Filter::Linear, s.address_u = AddressMode::MirrorOnce, s.address_v = AddressMode::ClampToBorder, s.border = BorderColor::OpaqueWhite;
  CHECK(gfx11::sampler_supported(s));
  SamplerDesc c = s;
  c.compare = CompareOp::Less;
  CHECK(!gfx11::sampler_supported(c));
  c = s, c.max_anisotropy = 4;
  CHECK(!gfx11::sampler_supported(c));
  c = s, c.custom_border = true;
  CHECK(!gfx11::sampler_supported(c));
  c = s, c.separate_mag = true, c.mag_filter = Filter::Nearest;
  CHECK(!gfx11::sampler_supported(c));
  c.mag_filter = Filter::Linear;
  CHECK(gfx11::sampler_supported(c));
  c = s, c.reduction = SamplerReduction::Minimum;
  CHECK(!gfx11::sampler_supported(c));
  c = s, c.unnormalized = true;
  CHECK(!gfx11::sampler_supported(c));
}

int main() {
  test_offered_and_drawn();
  test_declined_is_the_cpu();
  test_not_offered();
  test_rgba_target();
  test_viewport_and_scissor();
  test_textures();
  test_link();
  test_request();
  test_samplers();
  test_video_memory();
  test_request_in_place();
  if (g_failed) {
    printf("DrawOffloadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("DrawOffloadTest: all passed\n");
  return 0;
}
