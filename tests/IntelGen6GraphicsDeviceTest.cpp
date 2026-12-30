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

// Host test of the Sandy Bridge 3D device (IntelGen6GraphicsDevice, IntelGen6Shaders; checklist G10): resources, the shader link, and
// the batches a submit writes, read back from the engine model below the way the command streamer would see them (the commands of
// each batch decoded by their headers, the indirect state followed through the pointers into the state buffer):
//  - the batch set-up of 11.2 and the STATE_BASE_ADDRESS values of 11.1;
//  - per draw every state item of 11.4 in the document's order, with the kernels, buffers, surfaces and binding tables of the draw;
//  - clears (a rectangle draw with the clear kernel; the HiZ depth clear of 11.7), the pass-end flush, batches that overflow;
//  - present on the blitter ring (XY_SRC_COPY_BLT) and its refusal on pre-production parts (section 16);
//  - failure paths: refused images, modules and pipelines, bad passes and draws, an engine that hangs or runs out of memory.
// The kernels are the ExecutionUnitIsa back end's; that they compute the right pixels is that unit's test (IntelEuShaderBackendTest).
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::MemStatus;
using drivertest::DmaArena;
using gen6_batch_test::Decoded;
using gen6_batch_test::decode;
using gen6_batch_test::find;
using gen6_batch_test::opcode;
namespace g = graphics;

namespace {

// The render and blitter engines: memory at made-up GPU addresses below 4 GiB, batches recorded per run.
class FakeEngine final : public IIntelGen6RenderEngine {
 public:
  explicit FakeEngine(allocators::IAllocator& allocator) : allocator_(allocator) {}
  MemStatus allocate(uint64_t bytes, Gen6GpuBuffer* out) override {
    release(out);
    if (!usable_) return MemStatus::NotReady;
    if (bytes == 0) return MemStatus::BadArgument;
    if (fail_allocations_after == 0) return MemStatus::OutOfMemory;
    if (fail_allocations_after > 0) --fail_allocations_after;
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    if (!out->memory.allocate(allocator_, rounded, 4096, hardware::driver::DmaZone::Below4G)) return MemStatus::OutOfMemory;
    out->gpu = next_;
    out->generation = 1;
    next_ += rounded + 0x10000;
    regions_[out->gpu] = out->memory.view();
    ++live;
    return MemStatus::Ok;
  }
  void release(Gen6GpuBuffer* buffer) override {
    if (buffer->gpu != 0) {
      if (regions_.erase(buffer->gpu) == 0) {
        printf("  released a buffer that is not live\n");
        ++gen6_batch_test::g_failed;
      }
      --live;
      buffer->gpu = 0;
    }
    buffer->memory.release();
  }
  MemStatus run(Engine engine, const Gen6GpuBuffer& batch, uint32_t dwords) override {
    if (engine == Engine::Video || dwords == 0 || (dwords & 1u) || uint64_t{dwords} * 4 > batch.size()) return MemStatus::BadArgument;
    if (engine == Engine::Blitter && !blitter) return MemStatus::Unsupported;
    if (regions_.find(batch.gpu) == regions_.end()) return MemStatus::BadArgument;
    Run r;
    r.engine = engine;
    const ArrayView<const uint32_t> words = ConstByteView(batch.view()).cast<const uint32_t>();
    for (uint32_t i = 0; i < dwords; ++i) r.dwords.push_back(words[i]);
    runs.push_back(r);
    if (run_status != MemStatus::Ok) return run_status;
    return MemStatus::Ok;
  }
  bool usable() const override { return usable_; }
  bool blitter_usable() const override { return blitter; }
  const TierLimits& limits() const override { return tier_limits(Tier::Gt2); }
  uint32_t generation() const override { return 1; }

  // The bytes at a GPU address (of a live buffer).
  ConstByteView at(uint64_t address, uint64_t bytes) const {
    auto it = regions_.upper_bound(address);
    if (it == regions_.begin()) return {};
    --it;
    const uint64_t offset = address - it->first;
    if (offset + bytes > it->second.size()) return {};
    return ConstByteView(it->second).subview(offset, bytes);
  }
  uint32_t word(uint64_t address) const {
    const ConstByteView b = at(address, 4);
    if (b.size() != 4) return 0xDEADBEEFu;
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  }

  struct Run {
    Engine engine = Engine::Render;
    std::vector<uint32_t> dwords;
  };
  std::vector<Run> runs;
  MemStatus run_status = MemStatus::Ok;
  bool blitter = true;
  bool usable_ = true;
  int fail_allocations_after = -1;
  int live = 0;

 private:
  allocators::IAllocator& allocator_;
  uint64_t next_ = 0x100000;
  std::map<uint64_t, ByteView> regions_;
};

// Opcodes (header bits 31:16) of the Commands companion.
constexpr uint32_t kOpPipelineSelect = 0x6904, kOpStateBaseAddress = 0x6101, kOpVfStatistics = 0x680B;
constexpr uint32_t kOpViewportPointers = 0x780D, kOpUrb = 0x7805, kOpCcPointers = 0x780E, kOpBindingTables = 0x7801;
constexpr uint32_t kOpSamplers = 0x7802, kOpMultisample = 0x790D, kOpClip = 0x7812, kOpConstantVs = 0x7815, kOpVs = 0x7810;
constexpr uint32_t kOpConstantGs = 0x7816, kOpGs = 0x7811, kOpSf = 0x7813, kOpConstantPs = 0x7817, kOpWm = 0x7814;
constexpr uint32_t kOpScissor = 0x780F, kOpDepthBuffer = 0x7905, kOpHizBuffer = 0x790F, kOpClearParams = 0x7910;
constexpr uint32_t kOpDrawingRectangle = 0x7900, kOpVertexBuffers = 0x7808, kOpVertexElements = 0x7809, kOpIndexBuffer = 0x780A;
constexpr uint32_t kOpPipeControl = 0x7A00;
constexpr uint32_t kOpPrimitive = 0x7B00;   // with the topology in bits 14:10 (opcode() masks them off below)

uint32_t prim_op(uint32_t header) { return opcode(header) & 0xFF00u; }
uint32_t topology_of(uint32_t header) { return (header >> 10) & 0x1Fu; }

constexpr uint32_t kW = 64, kH = 32;

const char* kVertex = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kVertexConst =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..2]\nADD OUT[0], IN[0], CONST[0]\nMOV OUT[1], IN[1]\nEND\n";
const char* kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragmentTexture =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

struct Vertex {
  float position[4];
  float color[4];
};

g::IImage* color_image(IntelGen6GraphicsDevice& d, g::Format f = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment | g::kImagePresent) {
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = f;
  desc.usage = usage;
  return d.create_image(desc);
}
g::IImage* depth_image(IntelGen6GraphicsDevice& d) {
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment;
  return d.create_image(desc);
}
g::IShaderModule* module(IntelGen6GraphicsDevice& d, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc desc;
  desc.stage = stage;
  desc.tgsi = text;
  g::IShaderModule* m = d.create_shader_module(desc);
  if (!m) printf("  module: %s\n", d.last_message());
  return m;
}
g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = sizeof(Vertex);
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}
g::IBuffer* vertex_buffer(IntelGen6GraphicsDevice& d) {
  const Vertex v[3] = {{{-1, -1, 0.5f, 1}, {1, 0, 0, 1}}, {{1, -1, 0.5f, 1}, {0, 1, 0, 1}}, {{0, 1, 0.5f, 1}, {0, 0, 1, 1}}};
  g::IBuffer* b = d.create_buffer(sizeof(v), g::kBufferVertex);
  if (!b) return nullptr;
  ByteView m = b->map();
  memcpy(m.data(), v, sizeof(v));
  b->unmap();
  return b;
}
g::RenderPassBegin pass(g::IImage* color, g::IImage* depth, bool clear = true) {
  g::RenderPassBegin p;
  p.color = color;
  p.depth = depth;
  p.clear_color = clear;
  p.clear_depth = clear;
  p.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
  p.clear_depth_value = 0.75f;
  return p;
}

struct Rig {
  DmaArena arena{256ull << 20};
  FakeEngine engine{arena};
  IntelGen6GraphicsDevice device{arena, engine};
  explicit Rig(const GdLimits& limits = {}) : device(arena, engine, limits) {}
};

// The commands between the previous 3DPRIMITIVE (or the start) and the 3DPRIMITIVE at index `k`.
std::vector<uint32_t> draw_opcodes(const Decoded& d, int k) {
  int start = k - 1;
  while (start >= 0 && prim_op(d.commands[start].header) != kOpPrimitive) --start;
  std::vector<uint32_t> out;
  for (int i = start + 1; i <= k; ++i) {
    const uint32_t op = prim_op(d.commands[i].header) == kOpPrimitive ? kOpPrimitive : opcode(d.commands[i].header);
    out.push_back(op);
  }
  return out;
}
// Whether `want` appears in `ops` as a subsequence (the 11.4 order; other commands may lie between).
bool in_order(const std::vector<uint32_t>& ops, const std::vector<uint32_t>& want) {
  size_t j = 0;
  for (uint32_t op : ops)
    if (j < want.size() && op == want[j]) ++j;
  return j == want.size();
}
int last_primitive(const Decoded& d) {
  for (int k = static_cast<int>(d.commands.size()) - 1; k >= 0; --k)
    if (prim_op(d.commands[k].header) == kOpPrimitive) return k;
  return -1;
}
uint32_t dword(const std::vector<uint32_t>& b, const Decoded& d, int k, uint32_t i) { return b[d.commands[k].offset + i]; }

// --- the link ----------------------------------------------------------------------------------------------------------------------------

void test_link() {
  printf("shader link\n");
  DmaArena arena(64ull << 20);
  hardware::gpu::ShaderBinary vs(arena), fs(arena);
  hardware::gpu::ShaderSource s;
  s.stage = hardware::gpu::ShaderBackendStage::Vertex;
  s.text = StringView(kVertexConst);
  CHECK(compile_gen6_shader(arena, s, vs) == hardware::gpu::ShaderError::None);
  s.stage = hardware::gpu::ShaderBackendStage::Fragment;
  s.text = StringView(kFragment);
  CHECK(compile_gen6_shader(arena, s, fs) == hardware::gpu::ShaderError::None);
  Gen6Link link;
  CHECK(link_gen6_kernels(vs.metadata, fs.metadata, &link) == Gen6LinkError::None);
  // Two elements, the constants the kernel reads from r1 (CONST[0] only: one register), the URB data after them; the VUE header,
  // position and GENERIC[0].
  CHECK(link.vs.elements == 2 && link.vs.constant_registers == 1 && link.vs.urb_grf_start == 2 && link.vs.urb_read_length == 1);
  CHECK(link.vs.vue_slots == 3 && link.vs.entry_units == 1 && link.vs.sgv_element == 0xFFFFFFFFu);
  // One setup input from VUE slot 2: read offset 1 pair, length 1 (11.4 erratum), source 0.
  CHECK(link.input_count == 1 && link.inputs[0].source == SfInput::Source::Vue && link.inputs[0].slot == 2);
  CHECK(link.plan.read_offset == 1 && link.plan.read_length == 1 && link.plan.source[0] == 0);
  CHECK(link.ps.setup_inputs == 1 && link.ps.render_target_mask == 1 && link.ps.texture_base == 8 && !link.ps.kills);
  CHECK(link.ps.barycentric_modes == 1u);   // perspective pixel
  // The wrong stages, and a vertex kernel of another generation.
  CHECK(link_gen6_kernels(fs.metadata, vs.metadata, &link) == Gen6LinkError::NotGen6);
  hardware::gpu::ShaderMetadata other = vs.metadata;
  other.target[hardware::intel_eu::shader_target::kGeneration] = static_cast<uint32_t>(hardware::intel_eu::Generation::Gen7);
  CHECK(link_gen6_kernels(other, fs.metadata, &link) == Gen6LinkError::NotGen6);
  // A VUE that needs six units (more than 40 slots).
  other = vs.metadata;
  other.target[hardware::intel_eu::shader_target::kVueSlots] = 41;
  CHECK(link_gen6_kernels(other, fs.metadata, &link) == Gen6LinkError::VueTooLarge);
  // A pixel input no vertex output feeds is overridden (11.4).
  hardware::gpu::ShaderMetadata missing = fs.metadata;
  missing.inputs[0].semantic_index = 5;
  CHECK(link_gen6_kernels(vs.metadata, missing, &link) == Gen6LinkError::None && link.inputs[0].source == SfInput::Source::Missing);
  // Scratch sizes.
  CHECK(gen6_scratch_size(0) == 0 && gen6_scratch_size(1) == 1024 && gen6_scratch_size(1025) == 2048 && gen6_scratch_size(2u << 20) == (2u << 20));
  CHECK(gen6_scratch_size((2u << 20) + 1) == 0xFFFFFFFFu);
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------

void test_resources() {
  printf("resources\n");
  {
    Rig r;
    r.engine.usable_ = false;
    CHECK(r.device.initialize() == MemStatus::NotReady && !r.device.ready() && r.device.create_buffer(64, g::kBufferVertex) == nullptr);
  }
  {
    GdLimits bad;
    bad.command_bytes = 4096;
    Rig r(bad);
    CHECK(r.device.initialize() == MemStatus::BadArgument);
  }
  for (int n = 0; n < 6; ++n) {   // every allocation of initialize() failing in turn leaves nothing behind
    Rig r;
    r.engine.fail_allocations_after = n;
    CHECK(r.device.initialize() == MemStatus::OutOfMemory && r.engine.live == 0);
  }
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok && r.device.ready());
  CHECK(r.device.clear_kernel() != 0 && r.device.copy_kernel() != 0 && r.device.command_address() != 0 && r.device.state_address() != 0);
  const g::DeviceInfo info = r.device.info();
  CHECK(info.accelerated && info.limits.color_targets == 1 && (info.features & g::kFeatureBlendState) != 0);

  // Images: colour round trip with the R8G8B8A8 swap, mip levels; refusals.
  g::ImageDesc desc;
  desc.extent = {8, 4};
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImageSampled | g::kImageColorAttachment;
  desc.mip_levels = 3;
  g::IImage* img = r.device.create_image(desc);
  CHECK(img != nullptr);
  if (img) {
    std::vector<uint32_t> px(32);
    for (uint32_t i = 0; i < 32; ++i) px[i] = 0xFF000000u | (i << 16) | (i * 3);
    CHECK(img->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    std::vector<uint32_t> back(32);
    CHECK(img->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
    // R8G8B8A8 in memory: byte 0 red.
    const uint64_t a = r.device.gpu_address(img);
    CHECK(r.engine.word(a + 4) == ((px[1] & 0xFF00FF00u) | ((px[1] >> 16) & 0xFFu) | ((px[1] & 0xFFu) << 16)));
    CHECK(img->generate_mipmaps());
    std::vector<uint32_t> level2(2);
    CHECK(img->read_mip_pixels(2, ArrayView<uint32_t>(level2.data(), 2)));
    CHECK(!img->read_mip_pixels(3, ArrayView<uint32_t>(level2.data(), 2)));
    g::Rect2D bad{-1, 0, 2, 2};
    CHECK(!img->write_rect(bad, ArrayView<const uint32_t>(px.data(), px.size()), 2));
  }
  desc.mip_levels = 1;
  desc.samples = 4;
  CHECK(r.device.create_image(desc) == nullptr);   // multisampling is not offered
  desc.samples = 1;
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImagePresent;
  CHECK(r.device.create_image(desc) == nullptr);   // R8G8B8A8 cannot be presented
  desc.extent = {kGdMaxDimension + 1, 4};
  desc.usage = g::kImageSampled;
  CHECK(r.device.create_image(desc) == nullptr);
  desc.extent = {8, 4};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(r.device.create_image(desc) == nullptr);   // depth textures are not offered
  g::IImage* z = depth_image(r.device);
  CHECK(z && r.device.hiz_address(z) != 0 && r.device.gpu_address(z) % 4096 == 0);
  if (z) {
    std::vector<uint32_t> px(kW * kH);
    CHECK(!z->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  }
  // Buffers.
  CHECK(r.device.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(r.device.create_buffer(64, 1u << 30) == nullptr);
  r.engine.fail_allocations_after = 0;
  CHECK(r.device.create_buffer(64, g::kBufferVertex) == nullptr);
  r.engine.fail_allocations_after = -1;
  // Modules: a parse error, a geometry module, vertex texturing.
  CHECK(module(r.device, g::ShaderStage::Vertex, "VERT\nNOT AN OPCODE\nEND\n") == nullptr && *r.device.last_message() != 0);
  g::ShaderModuleDesc gs;
  gs.stage = g::ShaderStage::Geometry;
  gs.tgsi = kVertex;
  CHECK(r.device.create_shader_module(gs) == nullptr);
  r.device.destroy_image(img);
  r.device.destroy_image(z);
  // A foreign pointer is ignored.
  int not_an_image = 0;
  r.device.destroy_image(reinterpret_cast<g::IImage*>(&not_an_image));
}

void test_pipelines() {
  printf("pipelines\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
  g::IPipeline* p = r.device.create_graphics_pipeline(d);
  CHECK(p != nullptr);
  if (p) {
    CHECK(r.device.vertex_kernel(p) != 0 && r.device.pixel_kernel(p) != 0 && r.device.vertex_kernel(p) % 64 == 0);
    // The kernel's code is in GPU memory as compiled.
    CHECK(r.engine.word(r.device.vertex_kernel(p)) != 0);
  }
  // Modules can go while the pipeline stays (it keeps its own kernels).
  g::GraphicsPipelineDesc missing = d;
  missing.attribute_count = 1;   // IN[1] fed by nothing
  CHECK(r.device.create_graphics_pipeline(missing) == nullptr);
  g::GraphicsPipelineDesc wide = d;
  wide.attributes[1].format = g::VertexFormat::Uint8x3;   // needs a fix-up the back end does not emit
  CHECK(r.device.create_graphics_pipeline(wide) == nullptr);
  g::GraphicsPipelineDesc stencil = d;
  stencil.stencil.enable = true;
  CHECK(r.device.create_graphics_pipeline(stencil) == nullptr);
  g::GraphicsPipelineDesc swapped = d;
  swapped.vertex_shader = fs;
  swapped.fragment_shader = vs;
  CHECK(r.device.create_graphics_pipeline(swapped) == nullptr);
  g::IShaderModule* tex = module(r.device, g::ShaderStage::Fragment, kFragmentTexture);
  g::GraphicsPipelineDesc textured = pipeline_desc(vs, tex);
  CHECK(r.device.create_graphics_pipeline(textured) == nullptr);   // texture_count 0 but the kernel samples unit 0
  textured.texture_count = 1;
  g::IPipeline* tp = r.device.create_graphics_pipeline(textured);
  CHECK(tp != nullptr);
  // No memory for the kernels.
  r.engine.fail_allocations_after = 1;
  const int live = r.engine.live;
  CHECK(r.device.create_graphics_pipeline(d) == nullptr && r.engine.live == live);
  r.engine.fail_allocations_after = -1;
  r.device.destroy_shader_module(vs);
  r.device.destroy_shader_module(fs);
  r.device.destroy_pipeline(p);
  r.device.destroy_pipeline(tp);
}

// --- batches -----------------------------------------------------------------------------------------------------------------------------

void test_draw_batch() {
  printf("a pass with clears and a draw\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::IImage* c = color_image(r.device);
  g::IImage* z = depth_image(r.device);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertexConst);
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  pd.depth_test = true;
  pd.depth_write = true;
  pd.depth_compare = g::CompareOp::Less;
  g::IPipeline* p = r.device.create_graphics_pipeline(pd);
  g::IBuffer* vb = vertex_buffer(r.device);
  CHECK(c && z && p && vb);
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass(c, z));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  const float constants[12] = {0.5f, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  cb->push_constants(constants, sizeof(constants));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(r.device.submit(cb));
  CHECK(r.engine.runs.size() == 1 && r.device.batches_submitted() == 1);
  if (r.engine.runs.size() != 1) return;
  const std::vector<uint32_t>& b = r.engine.runs[0].dwords;
  CHECK(r.engine.runs[0].engine == Engine::Render);
  const Decoded d = decode(b);
  CHECK(d.ok && !d.commands.empty());
  // The end: MI_BATCH_BUFFER_END, padded to a quadword (10.3).
  CHECK(b.size() % 2 == 0 && (b[b.size() - 1] == 0x05000000u || b[b.size() - 2] == 0x05000000u));
  // 11.2: the set-up first, STATE_BASE_ADDRESS with the state buffer as surface and dynamic base, instruction base 0 (11.1).
  const int select = find(d, kOpPipelineSelect), sba = find(d, kOpStateBaseAddress);
  CHECK(select >= 0 && sba > select && b[d.commands[select].offset] == 0x69040000u);
  if (sba >= 0) {
    const uint64_t state = r.device.state_address();
    CHECK((dword(b, d, sba, 2) & ~0xFFFu) == state && (dword(b, d, sba, 2) & 1u) == 1u);
    CHECK((dword(b, d, sba, 3) & ~0xFFFu) == state && (dword(b, d, sba, 5) & ~0xFFFu) == 0);
  }
  // The colour clear: a RECTLIST with the clear kernel in 3DSTATE_WM, the colour as its push constant.
  int rect = -1;
  for (size_t k = 0; k < d.commands.size(); ++k)
    if (prim_op(d.commands[k].header) == kOpPrimitive && topology_of(d.commands[k].header) == 15) {
      rect = static_cast<int>(k);
      break;
    }
  CHECK(rect > sba);
  if (rect > 0) {
    int wm = rect;
    while (wm > 0 && opcode(d.commands[wm].header) != kOpWm) --wm;
    CHECK((dword(b, d, wm, 1) & ~0x3Fu) == r.device.clear_kernel());
    int cps = rect;
    while (cps > 0 && opcode(d.commands[cps].header) != kOpConstantPs) --cps;
    const uint32_t offset = dword(b, d, cps, 1) & ~0x1Fu;
    const uint64_t at = r.device.state_address() + offset;
    float rgba[4];
    for (int k = 0; k < 4; ++k) {
      const uint32_t w = r.engine.word(at + 4 * k);
      memcpy(&rgba[k], &w, 4);
    }
    CHECK(rgba[0] == 0.25f && rgba[1] == 0.5f && rgba[2] == 0.75f && rgba[3] == 1.0f);
  }
  // The depth clear: a HiZ operation (3DSTATE_WM depth-buffer clear bit) with CLEAR_PARAMS holding 0.75 as float bits.
  const int clear_params = find(d, kOpClearParams, rect > 0 ? rect : 0);
  CHECK(clear_params > 0);
  if (clear_params > 0) {
    uint32_t bits;
    const float v = 0.75f;
    memcpy(&bits, &v, 4);
    CHECK(dword(b, d, clear_params, 1) == bits);
  }
  // The draw: every item of 11.4 in order.
  const int prim = last_primitive(d);
  CHECK(prim > 0 && topology_of(d.commands[prim].header) == 4 && dword(b, d, prim, 1) == 3);
  if (prim <= 0) return;
  const std::vector<uint32_t> ops = draw_opcodes(d, prim);
  // (3DSTATE_URB is not sent again: the clear before it in this batch set the same partition.)
  CHECK(find(d, kOpUrb) >= 0 && find(d, kOpUrb) < rect);
  CHECK(in_order(ops, {kOpPipeControl, kOpVfStatistics, kOpViewportPointers, kOpCcPointers, kOpBindingTables, kOpSamplers, kOpMultisample,
                       kOpClip, kOpConstantVs, kOpVs, kOpConstantGs, kOpGs, kOpSf, kOpConstantPs, kOpWm, kOpScissor, kOpDepthBuffer, kOpHizBuffer,
                       kOpClearParams, kOpDrawingRectangle, kOpVertexBuffers, kOpVertexElements, kOpPrimitive}));
  auto in_draw = [&](uint32_t op) {
    for (int k = prim; k >= 0; --k) {
      if (k != prim && prim_op(d.commands[k].header) == kOpPrimitive) break;
      if (opcode(d.commands[k].header) == op) return k;
    }
    return -1;
  };
  // Kernels, constants, buffers.
  const int vsk = in_draw(kOpVs), wmk = in_draw(kOpWm), vbk = in_draw(kOpVertexBuffers), dbk = in_draw(kOpDepthBuffer), hzk = in_draw(kOpHizBuffer);
  CHECK(vsk > 0 && (dword(b, d, vsk, 1) & ~0x3Fu) == r.device.vertex_kernel(p));
  CHECK(wmk > 0 && (dword(b, d, wmk, 1) & ~0x3Fu) == r.device.pixel_kernel(p));
  CHECK(vbk > 0 && dword(b, d, vbk, 2) == r.device.gpu_address(vb) && dword(b, d, vbk, 3) == r.device.gpu_address(vb) + 3 * sizeof(Vertex) - 1);
  CHECK(dbk > 0 && dword(b, d, dbk, 2) == r.device.gpu_address(z));
  CHECK(hzk > 0 && dword(b, d, hzk, 2) == r.device.hiz_address(z));
  const int cvs = in_draw(kOpConstantVs);
  if (cvs > 0) {
    // One register of constants: buffer 0 enabled, read length field 0 (one 32-byte register), the pushed values.
    CHECK((dword(b, d, cvs, 0) & (1u << 12)) != 0 && (dword(b, d, cvs, 1) & 0x1Fu) == 0);
    const uint64_t at = r.device.state_address() + (dword(b, d, cvs, 1) & ~0x1Fu);
    uint32_t w0 = r.engine.word(at);
    float f0;
    memcpy(&f0, &w0, 4);
    CHECK(f0 == 0.5f);
  }
  // The render target through the binding table: entry 0 a 2D surface at the image's address.
  const int btk = in_draw(kOpBindingTables);
  if (btk > 0) {
    const uint64_t table = r.device.state_address() + dword(b, d, btk, 3);
    const uint64_t surface = r.device.state_address() + r.engine.word(table);
    CHECK(r.engine.word(surface + 4) == r.device.gpu_address(c));
    CHECK(((r.engine.word(surface) >> 18) & 0x1FFu) == format::kB8g8r8a8Unorm);
  }
  // The pass end: a render-target flush (11.9) after the draw.
  bool flushed = false;
  for (size_t k = static_cast<size_t>(prim) + 1; k < d.commands.size(); ++k)
    if (opcode(d.commands[k].header) == kOpPipeControl && (b[d.commands[k].offset + 1] & pc::kRenderTargetCacheFlush) != 0) flushed = true;
  CHECK(flushed);

  // A second submit without clears draws again in a fresh batch whose set-up comes first again.
  cb->begin();
  cb->begin_render_pass(pass(c, z, false));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->set_scissor(g::Rect2D{4, 4, 8, 8});
  cb->draw(3);
  cb->end_render_pass();
  CHECK(r.device.submit(cb) && r.engine.runs.size() == 2);
  if (r.engine.runs.size() == 2) {
    const Decoded d2 = decode(r.engine.runs[1].dwords);
    int rects = 0;
    for (const auto& cmd : d2.commands) rects += prim_op(cmd.header) == kOpPrimitive && topology_of(cmd.header) == 15;
    CHECK(d2.ok && rects == 0 && find(d2, kOpPipelineSelect) >= 0 && find(d2, kOpClearParams) >= 0);
    // CLEAR_PARAMS keeps the value of the last HiZ clear (11.7).
    const int cp = find(d2, kOpClearParams);
    uint32_t bits;
    const float v = 0.75f;
    memcpy(&bits, &v, 4);
    CHECK(cp >= 0 && r.engine.runs[1].dwords[d2.commands[cp].offset + 1] == bits);
  }
  r.device.destroy_command_buffer(cb);
}

void test_overflow() {
  printf("draws that overflow a batch\n");
  GdLimits small;
  small.command_bytes = 8192;
  small.state_bytes = 8192;
  Rig r(small);
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::IImage* c = color_image(r.device);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  g::IPipeline* p = r.device.create_graphics_pipeline(pipeline_desc(vs, fs));
  g::IBuffer* vb = vertex_buffer(r.device);
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  constexpr uint32_t kDraws = 40;
  for (uint32_t i = 0; i < kDraws; ++i) cb->draw(3);
  cb->end_render_pass();
  CHECK(r.device.submit(cb));
  CHECK(r.engine.runs.size() > 2);
  uint32_t draws = 0;
  for (const auto& run : r.engine.runs) {
    const Decoded d = decode(run.dwords);
    CHECK(d.ok && find(d, kOpPipelineSelect) == find(d, kOpPipelineSelect, 0) && find(d, kOpPipelineSelect) >= 0);
    for (const auto& cmd : d.commands) draws += prim_op(cmd.header) == kOpPrimitive && topology_of(cmd.header) == 4;
    CHECK(run.dwords.size() * 4 <= small.command_bytes);
  }
  CHECK(draws == kDraws);   // every draw exactly once, none lost or repeated at a batch boundary
}

void test_failures() {
  printf("failures\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::IImage* c = color_image(r.device);
  g::IImage* c2 = nullptr;
  {
    g::ImageDesc desc;
    desc.extent = {kW / 2, kH};
    desc.usage = g::kImageColorAttachment | g::kImageSampled;
    c2 = r.device.create_image(desc);
  }
  g::IImage* z = depth_image(r.device);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  g::IShaderModule* tfs = module(r.device, g::ShaderStage::Fragment, kFragmentTexture);
  g::IPipeline* p = r.device.create_graphics_pipeline(pipeline_desc(vs, fs));
  g::GraphicsPipelineDesc td = pipeline_desc(vs, tfs);
  td.texture_count = 1;
  g::IPipeline* tp = r.device.create_graphics_pipeline(td);
  g::IBuffer* vb = vertex_buffer(r.device);
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  auto run = [&](auto&& record) {
    cb->begin();
    record();
    return r.device.submit(cb);
  };
  // A draw without a pipeline.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->draw(3);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BadDraw);
  // Without its vertex buffer.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->draw(3);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BadDraw);
  // A pass of images of two sizes; a pass never ended.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c2, z));
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BadPass);
  CHECK(!run([&] { cb->begin_render_pass(pass(c, nullptr)); }) && r.device.failure() == GdFailure::BadPass);
  // A texture unit the kernel samples, not bound.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(tp);
    cb->bind_vertex_buffer(vb);
    cb->draw(3);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::TextureRefused);
  // Bound: the texture's surface after the 8 render-target entries (the back end's texture base), with a sampler.
  r.engine.runs.clear();
  CHECK(run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(tp);
    cb->bind_vertex_buffer(vb);
    g::SamplerDesc s;
    s.filter = g::Filter::Linear;
    cb->bind_texture(0, c2, s);
    cb->draw(3);
    cb->end_render_pass();
  }));
  if (!r.engine.runs.empty()) {
    const auto& b = r.engine.runs.back().dwords;
    const Decoded d = decode(b);
    const int prim = last_primitive(d);
    int bt = prim;
    while (bt > 0 && opcode(d.commands[bt].header) != kOpBindingTables) --bt;
    const uint64_t table = r.device.state_address() + b[d.commands[bt].offset + 3];
    const uint64_t surface = r.device.state_address() + r.engine.word(table + 8 * 4);
    CHECK(r.engine.word(surface + 4) == r.device.gpu_address(c2));
    int sp = prim;
    while (sp > 0 && opcode(d.commands[sp].header) != kOpSamplers) --sp;
    CHECK(sp > 0 && (b[d.commands[sp].offset + 3] & ~0x1Fu) != 0);
  }
  // A texture that is also the pass's target.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c2, nullptr));
    g::SamplerDesc s;
    cb->bind_texture(0, c2, s);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BadPass);
  // Topologies and instancing that are not offered.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
    cb->draw(3);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::Unsupported);
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->draw(3, 0, 2);
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::Unsupported);
  // Lines: LINELIST, no culling.
  r.engine.runs.clear();
  CHECK(run([&] {
    cb->begin_render_pass(pass(c, nullptr, false));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::LineList);
    cb->draw(3);   // one line; the incomplete one is not drawn
    cb->end_render_pass();
  }));
  if (!r.engine.runs.empty()) {
    const Decoded d = decode(r.engine.runs.back().dwords);
    const int prim = last_primitive(d);
    CHECK(prim > 0 && topology_of(d.commands[prim].header) == 2 && r.engine.runs.back().dwords[d.commands[prim].offset + 1] == 2);
  }
  // Indexed draws: the index buffer bounds, the base vertex.
  g::IBuffer* ib = r.device.create_buffer(12, g::kBufferIndex);
  CHECK(ib != nullptr);
  r.engine.runs.clear();
  CHECK(run([&] {
    cb->begin_render_pass(pass(c, nullptr, false));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(ib, g::IndexType::Uint16, 2);
    cb->draw_indexed(3, 1, -1);
    cb->end_render_pass();
  }));
  if (!r.engine.runs.empty()) {
    const auto& b = r.engine.runs.back().dwords;
    const Decoded d = decode(b);
    const int prim = last_primitive(d);
    const int ibk = find(d, kOpIndexBuffer);
    CHECK(ibk > 0 && b[d.commands[ibk].offset + 1] == r.device.gpu_address(ib) + 2 && b[d.commands[ibk].offset + 2] == r.device.gpu_address(ib) + 11);
    CHECK(prim > 0 && (d.commands[prim].header & (1u << 15)) != 0 && b[d.commands[prim].offset + 2] == 1 &&
          static_cast<int32_t>(b[d.commands[prim].offset + 5]) == -1);
  }
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr, false));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_index_buffer(ib, g::IndexType::Uint16, 2);
    cb->draw_indexed(6);   // past the buffer's end
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BadDraw);
  // The engine hangs (recovered: Timeout) or is wedged.
  r.engine.run_status = MemStatus::Timeout;
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BatchFailed && r.device.last_status() == MemStatus::Timeout && r.device.last_submit_failure() != 0);
  r.engine.run_status = MemStatus::Invalid;
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::BatchFailed);
  r.engine.run_status = MemStatus::Ok;
  // And works again afterwards.
  CHECK(run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->end_render_pass();
  }) && r.device.failure() == GdFailure::None);
  // A command buffer of another device.
  Rig other;
  CHECK(other.device.initialize() == MemStatus::Ok);
  g::ICommandBuffer* foreign = other.device.create_command_buffer();
  CHECK(!r.device.submit(foreign) && r.device.failure() == GdFailure::NotRecorded);
}

void test_present() {
  printf("present\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::IImage* c = color_image(r.device);
  CHECK(!r.device.present(c));   // no surface yet
  GdPresentSurface s;
  s.address = 0x40000000u;
  s.pitch = kW * 4;
  s.width = kW;
  s.height = kH;
  s.tiling = BltTiling::Y;
  CHECK(r.device.set_present_surface(s) == MemStatus::BadArgument);   // the display scans out X or linear
  s.tiling = BltTiling::X;
  s.pitch = 512;
  CHECK(r.device.set_present_surface(s) == MemStatus::Ok);
  r.engine.runs.clear();
  CHECK(r.device.present(c));
  CHECK(r.engine.runs.size() == 1 && r.engine.runs[0].engine == Engine::Blitter);
  if (!r.engine.runs.empty()) {
    const auto& b = r.engine.runs[0].dwords;
    bool copy = false;
    for (size_t i = 0; i + 7 < b.size(); ++i) {
      const uint32_t h = b[i];
      if ((h >> 29) == 2 && ((h >> 22) & 0x7Fu) == 0x53) {
        copy = true;
        CHECK(b[i + 4] == s.address && b[i + 7] == r.device.gpu_address(c));
        CHECK(b[i + 3] == ((kH << 16) | kW));   // the bottom-right corner (exclusive)
        CHECK((h & (1u << 11)) != 0);           // destination X-tiled (BR00 bit 11)
        break;
      }
    }
    CHECK(copy);
  }
  // An image without kImagePresent, a depth image, an image of another device.
  g::IImage* plain = color_image(r.device, g::Format::B8G8R8A8Unorm, g::kImageColorAttachment);
  CHECK(!r.device.present(plain));
  // Section 16: without the blitter the copy is a rectangle draw on the render ring with the copy kernel (its pixels:
  // IntelGen6PixelTest): the image as texture 8 of the binding table, the surface as render target 0.
  r.engine.blitter = false;
  r.engine.runs.clear();
  CHECK(r.device.present(c));
  CHECK(r.engine.runs.size() == 1 && r.engine.runs[0].engine == Engine::Render);
  if (!r.engine.runs.empty()) {
    const auto& b = r.engine.runs[0].dwords;
    const Decoded d = decode(b);
    const int prim = last_primitive(d);
    CHECK(d.ok && prim >= 0 && topology_of(d.commands[prim].header) == state::x3d_prim_topo_type::kRectlist);
    const int wm = find(d, kOpWm);
    CHECK(wm >= 0 && (dword(b, d, wm, 1) & ~63u) == r.device.copy_kernel());
    const int tables = find(d, kOpBindingTables);
    if (tables >= 0) {
      const uint64_t table = r.device.state_address() + (dword(b, d, tables, 3) & ~31u);
      const uint64_t rt = r.device.state_address() + (r.engine.word(table) & ~31u);
      const uint64_t tex = r.device.state_address() + (r.engine.word(table + 4 * 8) & ~31u);
      CHECK(r.engine.word(rt + 4) == s.address && r.engine.word(tex + 4) == r.device.gpu_address(c));
      CHECK((r.engine.word(rt + 12) & 2u) != 0);   // the X-tiled surface
    }
  }
  // A surface the 3D pipeline cannot write is refused while the blitter is unusable: an X-tiled one off a page.
  s.address = 0x40000040u;
  CHECK(r.device.set_present_surface(s) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_link();
  test_resources();
  test_pipelines();
  test_draw_batch();
  test_overflow();
  test_failures();
  test_present();
  if (gen6_batch_test::g_failed) {
    printf("IntelGen6GraphicsDeviceTest: %d failures\n", gen6_batch_test::g_failed);
    return 1;
  }
  printf("IntelGen6GraphicsDeviceTest: passed\n");
  return 0;
}
