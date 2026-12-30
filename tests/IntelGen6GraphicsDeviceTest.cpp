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
  bool swizzling() const override { return swizzle; }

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
  bool swizzle = false;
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
  for (int n = 0; n < 9; ++n) {   // every allocation of initialize() failing in turn (four buffers, five kernels) leaves nothing behind
    Rig r;
    r.engine.fail_allocations_after = n;
    CHECK(r.device.initialize() == MemStatus::OutOfMemory && r.engine.live == 0);
  }
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok && r.device.ready());
  CHECK(r.device.clear_kernel() != 0 && r.device.copy_kernel() != 0 && r.device.command_address() != 0 && r.device.state_address() != 0);
  const g::DeviceInfo info = r.device.info();
  CHECK(info.accelerated && info.limits.color_targets == 8 && (info.features & g::kFeatureBlendState) != 0);
  // The kernels of resolve_image and copy_samples are placed too; sample copies are offered.
  CHECK(r.device.resolve_kernel() != 0 && r.device.sample_copy_kernel() != 0 && r.device.stencil_copy_kernel() != 0);
  CHECK(info.features2 == g::kFeature2SampleCopies);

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
  CHECK(r.device.create_image(desc) == nullptr);   // a multisampled image is never sampled (ImageDesc::samples)
  desc.usage = g::kImageColorAttachment;
  desc.mip_levels = 2;
  CHECK(r.device.create_image(desc) == nullptr);   // nor of several levels (9.8: single-level)
  desc.mip_levels = 1;
  {
    g::IImage* ms = r.device.create_image(desc);   // a 4x colour attachment
    CHECK(ms != nullptr && (info.features & g::kFeatureMultisample) != 0 && info.sample_counts == ((1u << 1) | (1u << 4)));
    if (ms) r.device.destroy_image(ms);
  }
  desc.usage = g::kImageSampled | g::kImageColorAttachment;
  desc.samples = 1;
  desc.format = g::Format::R8G8B8A8Unorm;
  desc.usage = g::kImagePresent;
  CHECK(r.device.create_image(desc) == nullptr);   // R8G8B8A8 cannot be presented
  desc.extent = {kGdMaxDimension + 1, 4};
  desc.usage = g::kImageSampled;
  CHECK(r.device.create_image(desc) == nullptr);
  desc.extent = {8, 4};
  desc.format = g::Format::D32Float;
  desc.usage = g::kImageDepthAttachment | g::kImageColorAttachment;
  CHECK(r.device.create_image(desc) == nullptr);   // a depth image is not a colour target
  desc.usage = g::kImageDepthAttachment | g::kImageSampled;
  g::IImage* sampled_depth = r.device.create_image(desc);   // DeviceLimits::sampled_depth
  CHECK(sampled_depth != nullptr);
  r.device.destroy_image(sampled_depth);
  desc.usage = g::kImageSampled;
  CHECK(r.device.create_image(desc) == nullptr);   // a depth image is a depth attachment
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
  wide.attributes[1].format = g::VertexFormat::Uint8x3;   // fetched as R8G8B8A8_UINT with w forced to 1 (no kernel fix-up)
  g::IPipeline* wide_pipeline = r.device.create_graphics_pipeline(wide);
  CHECK(wide_pipeline != nullptr);
  r.device.destroy_pipeline(wide_pipeline);
  g::GraphicsPipelineDesc far_slot = d;
  far_slot.attributes[1].slot = g::kMaxVertexBuffers;   // past the slots
  CHECK(r.device.create_graphics_pipeline(far_slot) == nullptr);
  far_slot = d;
  far_slot.attributes[1].offset = 2048;   // past the largest source offset (11.6)
  CHECK(r.device.create_graphics_pipeline(far_slot) == nullptr);
  g::GraphicsPipelineDesc multisampled = d;
  multisampled.forced_samples = 4;   // (target-independent rasterisation is not offered)
  CHECK(r.device.create_graphics_pipeline(multisampled) == nullptr);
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
  CHECK(vbk > 0 && dword(b, d, vbk, 2) == r.device.gpu_address(vb) && dword(b, d, vbk, 3) == r.device.gpu_address(vb) + 3 * sizeof(Vertex) + 16 - 1);   // (with the 16 zero bytes kept past the end)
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

// Stencil at the batch level (11.7): the W-tiled stencil plane in 3DSTATE_STENCIL_BUFFER (its address and the doubled pitch minus one)
// with the separate-stencil and HiZ enables, the pipeline's state in DEPTH_STENCIL_STATE and its reference in COLOR_CALC_STATE, and the
// stencil clear as a RECTLIST with the pixel shader off and ALWAYS / REPLACE with the clear value as the reference.
void test_stencil_batch() {
  printf("stencil batch\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok && r.device.info().limits.stencil);
  g::IImage* c = color_image(r.device);
  g::ImageDesc zd;
  zd.extent = {kW, kH};
  zd.format = g::Format::D32Float;
  zd.usage = g::kImageDepthAttachment;
  zd.stencil = true;
  g::IImage* z = r.device.create_image(zd);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  pd.stencil.enable = true;
  pd.stencil.compare = g::CompareOp::GreaterEqual;   // 7 in 3D_Compare_Function
  pd.stencil.fail_op = g::StencilOp::Invert;         // 7
  pd.stencil.depth_fail_op = g::StencilOp::IncrementWrap;   // INCR 5
  pd.stencil.pass_op = g::StencilOp::DecrementClamp;        // DECRSAT 4
  pd.stencil.compare_mask = 0x3C;
  pd.stencil.write_mask = 0xC3;
  pd.stencil.reference = 0x81;
  g::IPipeline* p = r.device.create_graphics_pipeline(pd);
  pd.stencil.fail_op = pd.stencil.depth_fail_op = pd.stencil.pass_op = g::StencilOp::Keep;
  g::IPipeline* test_only = r.device.create_graphics_pipeline(pd);
  g::IBuffer* vb = vertex_buffer(r.device);
  CHECK(c && z && p && test_only && vb);
  if (!(c && z && p && test_only && vb)) return;
  const uint64_t stencil = r.device.stencil_address(z);
  CHECK(stencil != 0 && (stencil & 0xFFFu) == 0 && stencil != r.device.gpu_address(z) && stencil != r.device.hiz_address(z));
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  cb->begin();
  g::RenderPassBegin rp = pass(c, z);
  rp.clear_stencil = true;
  rp.clear_stencil_value = 0x6B;
  cb->begin_render_pass(rp);
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->bind_pipeline(test_only);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(r.device.submit(cb) && r.engine.runs.size() == 1);
  if (r.engine.runs.size() != 1) return;
  const std::vector<uint32_t>& b = r.engine.runs[0].dwords;
  const Decoded d = decode(b);
  CHECK(d.ok);
  namespace dss = state::depth_stencil_state;
  namespace ccs = state::color_calc_state;
  namespace ccp = cmd::x3dstate_cc_state_pointers;
  constexpr uint32_t kOpStencilBuffer = 0x790E;
  // The state of the draw (or rectangle) whose 3DPRIMITIVE is at index k.
  struct DrawState {
    uint32_t ds[3] = {}, cc0 = 0, wm5 = 0, stencil_pitch = 0, stencil_address = 0, depth_dword2 = 0, depth_dword1 = 0;
  };
  auto state_of = [&](int k) {
    DrawState out;
    for (int i = k; i >= 0; --i) {
      if (i != k && prim_op(d.commands[i].header) == kOpPrimitive) break;
      const uint32_t op = opcode(d.commands[i].header);
      if (op == kOpCcPointers) {
        const uint64_t base = r.device.state_address();
        for (uint32_t w = 0; w < 3; ++w) out.ds[w] = r.engine.word(base + (dword(b, d, i, ccp::kPointerToDepthStencilState.dword) & ccp::kPointerToDepthStencilState.mask()) + 4 * w);
        out.cc0 = r.engine.word(base + (dword(b, d, i, ccp::kColorCalcStatePointer.dword) & ccp::kColorCalcStatePointer.mask()));
      }
      if (op == kOpWm) out.wm5 = dword(b, d, i, cmd::x3dstate_wm::kThreadDispatchEnable.dword);
      if (op == kOpStencilBuffer) {
        out.stencil_pitch = dword(b, d, i, 1) & 0x1FFFFu;
        out.stencil_address = dword(b, d, i, 2);
      }
      if (op == kOpDepthBuffer) {
        out.depth_dword1 = dword(b, d, i, 1);
        out.depth_dword2 = dword(b, d, i, 2);
      }
    }
    return out;
  };
  std::vector<int> prims;
  for (size_t k = 0; k < d.commands.size(); ++k)
    if (prim_op(d.commands[k].header) == kOpPrimitive) prims.push_back(static_cast<int>(k));
  // The colour clear, the HiZ depth clear, the stencil clear, the two draws.
  CHECK(prims.size() == 5);
  if (prims.size() != 5) return;
  const Optional<uint32_t> pitch = stencil_pitch(kW);
  CHECK(pitch.has_value() && *pitch == 128);
  for (uint32_t k = 2; k < 5; ++k) {
    const DrawState st = state_of(prims[k]);
    CHECK(st.stencil_address == stencil && st.stencil_pitch == 127);
    CHECK(st.depth_dword2 == r.device.gpu_address(z));
    CHECK(cmd::x3dstate_depth_buffer::kSeparateStencilBufferEnable.take(st.depth_dword1) == 1 &&
          cmd::x3dstate_depth_buffer::kHierarchicalDepthBufferEnable.take(st.depth_dword1) == 1);
  }
  // The stencil clear: a RECTLIST, no thread dispatch, ALWAYS / REPLACE everywhere, full masks, written, the clear value as the reference;
  // depth neither tested nor written.
  CHECK(topology_of(d.commands[prims[2]].header) == 15);
  const DrawState clear = state_of(prims[2]);
  CHECK(cmd::x3dstate_wm::kThreadDispatchEnable.take(clear.wm5) == 0);
  CHECK(dss::kStencilTestEnable.take(clear.ds[0]) == 1 && dss::kStencilBufferWriteEnable.take(clear.ds[0]) == 1);
  CHECK(dss::kStencilTestFunction.take(clear.ds[0]) == state::x3d_compare_function::kAlways);
  CHECK(dss::kStencilFailOp.take(clear.ds[0]) == 2 && dss::kStencilPassDepthFailOp.take(clear.ds[0]) == 2 && dss::kStencilPassDepthPassOp.take(clear.ds[0]) == 2);
  CHECK(dss::kStencilWriteMask.take(clear.ds[1]) == 0xFF && ccs::kStencilReferenceValue.take(clear.cc0) == 0x6B);
  CHECK(dss::kDepthTestEnable.take(clear.ds[2]) == 0 && dss::kDepthBufferWriteEnable.take(clear.ds[2]) == 0);
  // The draw: the pipeline's state (front set only: one state for both faces).
  const DrawState draw = state_of(prims[3]);
  CHECK(dss::kStencilTestEnable.take(draw.ds[0]) == 1 && dss::kStencilBufferWriteEnable.take(draw.ds[0]) == 1 && dss::kDoubleSidedStencilEnable.take(draw.ds[0]) == 0);
  CHECK(dss::kStencilTestFunction.take(draw.ds[0]) == 7 && dss::kStencilFailOp.take(draw.ds[0]) == 7);
  CHECK(dss::kStencilPassDepthFailOp.take(draw.ds[0]) == 5 && dss::kStencilPassDepthPassOp.take(draw.ds[0]) == 4);
  CHECK(dss::kStencilTestMask.take(draw.ds[1]) == 0x3C && dss::kStencilWriteMask.take(draw.ds[1]) == 0xC3);
  CHECK(ccs::kStencilReferenceValue.take(draw.cc0) == 0x81);
  // A pipeline whose operations are all KEEP tests without writing.
  const DrawState keep = state_of(prims[4]);
  CHECK(dss::kStencilTestEnable.take(keep.ds[0]) == 1 && dss::kStencilBufferWriteEnable.take(keep.ds[0]) == 0);
  // The clear can be left out: no stencil RECTLIST then.
  cb->begin();
  rp.clear_stencil = false;
  rp.clear_depth = false;
  rp.clear_color = false;
  cb->begin_render_pass(rp);
  cb->end_render_pass();
  CHECK(r.device.submit(cb) && r.engine.runs.size() == 2);
  if (r.engine.runs.size() == 2) {
    const Decoded d2 = decode(r.engine.runs[1].dwords);
    CHECK(d2.ok && last_primitive(d2) < 0);
  }
  // A failed allocation of the stencil plane leaves no image and nothing allocated.
  const int live = r.engine.live;
  r.engine.fail_allocations_after = 1;   // the HiZ buffer (allocated first), not the stencil plane
  CHECK(r.device.create_image(zd) == nullptr && r.engine.live == live);
  r.engine.fail_allocations_after = -1;
  r.device.destroy_command_buffer(cb);
  r.device.destroy_pipeline(p);
  r.device.destroy_pipeline(test_only);
  r.device.destroy_image(z);
  r.device.destroy_image(c);
  r.device.destroy_buffer(vb);
}

// copy_image at the batch level (11.11): a RECTLIST with the copy kernel, the destination level as render target 0 (its LOD), the source
// level as the texture (its minimum LOD), then the render-target flush after the preamble and the texture invalidate.
void test_copy_batch() {
  printf("copy batch\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  g::ImageDesc desc;
  desc.extent = {kW, kH};
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageSampled;
  desc.mip_levels = 3;
  g::IImage* src = r.device.create_image(desc);
  g::IImage* dst = r.device.create_image(desc);
  CHECK(src && dst);
  if (!src || !dst) return;
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  cb->begin();
  cb->copy_image(dst, 1, 0, 2, 3, src, 2, 0, g::Rect2D{1, 1, 8, 4});
  CHECK(r.device.submit(cb) && r.engine.runs.size() == 1);
  if (r.engine.runs.size() != 1) return;
  const std::vector<uint32_t>& b = r.engine.runs[0].dwords;
  const Decoded d = decode(b);
  const int prim = last_primitive(d);
  CHECK(d.ok && prim > 0 && topology_of(d.commands[prim].header) == 15);
  if (prim <= 0) return;
  int wm = prim, bt = prim;
  while (wm > 0 && opcode(d.commands[wm].header) != kOpWm) --wm;
  while (bt > 0 && opcode(d.commands[bt].header) != kOpBindingTables) --bt;
  CHECK((dword(b, d, wm, 1) & ~0x3Fu) == r.device.copy_kernel());
  namespace rss = state::render_surface_state;
  const uint64_t table = r.device.state_address() + dword(b, d, bt, 3);
  const uint64_t rt = r.device.state_address() + r.engine.word(table), tex = r.device.state_address() + r.engine.word(table + 4 * 8);
  CHECK(r.engine.word(rt + 4) == r.device.gpu_address(dst) && rss::kMipCountLod.take(r.engine.word(rt + 8)) == 1);
  CHECK(r.engine.word(tex + 4) == r.device.gpu_address(src) && rss::kSurfaceMinLod.take(r.engine.word(tex + 16)) == 2 && rss::kMipCountLod.take(r.engine.word(tex + 8)) == 0);
  bool flushed = false, invalidated = false;
  for (size_t k = static_cast<size_t>(prim) + 1; k < d.commands.size(); ++k) {
    if (opcode(d.commands[k].header) != kOpPipeControl) continue;
    const uint32_t flags = b[d.commands[k].offset + 1];
    if (flags & pc::kRenderTargetCacheFlush) flushed = true;
    if ((flags & pc::kTextureCacheInvalidate) && flushed) invalidated = true;
  }
  CHECK(flushed && invalidated);
  r.device.destroy_command_buffer(cb);
  r.device.destroy_image(src);
  r.device.destroy_image(dst);
}

// Instancing at the batch level (11.6): the per-instance VERTEX_BUFFER_STATE (index from 8, INSTANCEDATA, the step rate, 0 as
// 0xFFFFFFFF, the start at element first_instance), 3DPRIMITIVE's instance count with start instance 0, and the instance ID from the
// ID buffer (index 32) when the draw does not start at instance 0.
void test_instancing_batch() {
  printf("instancing batch\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  CHECK((r.device.info().features & g::kFeatureInstancing) != 0 && (r.device.info().features & g::kFeatureVertexFormats) != 0);
  g::IImage* c = color_image(r.device);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex,
                                "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
                                "DCL TEMP[0]\nU2F TEMP[0], IN[3].xxxx\nADD TEMP[0], TEMP[0], IN[2]\nADD OUT[0], IN[0], TEMP[0]\nMOV OUT[1], IN[1]\nEND\n");
  g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragment);
  g::GraphicsPipelineDesc d = pipeline_desc(vs, fs);
  d.attributes[1] = {1, g::VertexFormat::Float4, 0, true, 1, 3};
  d.attributes[2] = {2, g::VertexFormat::Float4, 4, true, 1, 0};
  d.attribute_count = 3;
  d.slot_strides[1] = 32;
  g::IPipeline* p = vs && fs ? r.device.create_graphics_pipeline(d) : nullptr;
  if (!p) printf("  pipeline: %s\n", r.device.last_message());
  g::IBuffer* vb = vertex_buffer(r.device);
  g::IBuffer* ib = r.device.create_buffer(32 * 16, g::kBufferVertex);
  g::ICommandBuffer* cb = r.device.create_command_buffer();
  CHECK(c && p && vb && ib && cb);
  if (!c || !p || !vb || !ib || !cb) return;
  cb->begin();
  cb->begin_render_pass(pass(c, nullptr));
  cb->bind_pipeline(p);
  cb->bind_vertex_buffer_slot(0, vb);
  cb->bind_vertex_buffer_slot(1, ib, 64);
  cb->draw(3, 0, 4, 5);
  cb->draw(3, 0, 2, 0);
  cb->draw(3, 0, 1, 100);   // element 100 lies past the end of the per-instance buffer: a null buffer
  cb->end_render_pass();
  CHECK(r.device.submit(cb));
  CHECK(r.engine.runs.size() == 1);
  if (r.engine.runs.size() != 1) return;
  const std::vector<uint32_t>& b = r.engine.runs[0].dwords;
  const Decoded dd = decode(b);
  namespace vbs = state::vertex_buffer_state;
  namespace ves = state::vertex_element_state;
  namespace vcc = state::x3d_vertex_component_control;
  std::vector<int> prims;
  for (size_t k = 0; k < dd.commands.size(); ++k)
    if (prim_op(dd.commands[k].header) == kOpPrimitive && topology_of(dd.commands[k].header) == 4) prims.push_back(int(k));
  CHECK(prims.size() == 3);
  if (prims.size() != 3) return;
  const uint64_t base = r.device.gpu_address(ib) + 64;
  const uint32_t first[3] = {5, 0, 100}, count[3] = {4, 2, 1};
  for (int n = 0; n < 3; ++n) {
    const int prim = prims[n];
    CHECK(dword(b, dd, prim, 3) == count[n] && dword(b, dd, prim, 4) == 0);
    int vbk = prim, vek = prim;
    while (vbk > 0 && opcode(dd.commands[vbk].header) != kOpVertexBuffers) --vbk;
    while (vek > 0 && opcode(dd.commands[vek].header) != kOpVertexElements) --vek;
    // Buffer states by index.
    std::map<uint32_t, std::vector<uint32_t>> states;
    for (uint32_t at = 1; at + 4 <= dd.commands[vbk].length; at += 4) {
      std::vector<uint32_t> e(4);
      for (uint32_t i = 0; i < 4; ++i) e[i] = dword(b, dd, vbk, at + i);
      states[vbs::kVertexBufferIndex.take(e[0])] = e;
    }
    CHECK(states.count(0) == 1 && vbs::kBufferAccessType.take(states[0][0]) == 0);
    CHECK(states.count(8) == 1 && states.count(9) == 1);
    if (states.count(8) != 1 || states.count(9) != 1) continue;
    const std::vector<uint32_t>& s8 = states[8];
    const std::vector<uint32_t>& s9 = states[9];
    CHECK(vbs::kBufferAccessType.take(s8[0]) == 1 && vbs::kBufferPitch.take(s8[0]) == 32 && s8[3] == 3);
    CHECK(vbs::kBufferAccessType.take(s9[0]) == 1 && s9[3] == 0xFFFFFFFFu);
    const uint64_t end = r.device.gpu_address(ib) + 32 * 16 + 16 - 1;
    if (first[n] * 32u < 32 * 16 + 16 - 64) {
      CHECK(s8[1] == base + first[n] * 32u && s8[2] == end && vbs::kNullVertexBuffer.take(s8[0]) == 0);
    } else {
      CHECK(vbs::kNullVertexBuffer.take(s8[0]) == 1 && vbs::kNullVertexBuffer.take(s9[0]) == 1);
    }
    // The ID element (the last: the kernel's system-value element) and buffer 32.
    const uint32_t elements = (dd.commands[vek].length - 1) / 2;
    const uint32_t e0 = dword(b, dd, vek, 1 + 2 * (elements - 1)), e1 = dword(b, dd, vek, 2 + 2 * (elements - 1));
    CHECK(ves::kComponent0Control.take(e1) == vcc::kStore0);
    if (first[n] == 0) {
      CHECK(ves::kComponent1Control.take(e1) == vcc::kStoreIid && states.count(32) == 0);
    } else {
      CHECK(ves::kComponent1Control.take(e1) == vcc::kStoreSrc && ves::kVertexBufferIndex.take(e0) == 32 && states.count(32) == 1);
      if (states.count(32) != 1) continue;
      const std::vector<uint32_t>& s32 = states[32];
      CHECK(vbs::kBufferAccessType.take(s32[0]) == 1 && vbs::kBufferPitch.take(s32[0]) == 8 && s32[3] == 1 && s32[2] == s32[1] + 8 * count[n] - 1);
      for (uint32_t i = 0; i < count[n]; ++i) CHECK(r.engine.word(s32[1] + 8 * i) == 0 && r.engine.word(s32[1] + 8 * i + 4) == first[n] + i);
    }
  }
  r.device.destroy_command_buffer(cb);
  r.device.destroy_buffer(ib);
  r.device.destroy_buffer(vb);
  r.device.destroy_pipeline(p);
  r.device.destroy_shader_module(fs);
  r.device.destroy_shader_module(vs);
  r.device.destroy_image(c);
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
  // Queries used against their rules: a slot begun twice, an end with no query open, an end of a slot not open, a query left open,
  // a stream other than 0; each leaves the device working.
  CHECK(!run([&] {
    cb->begin_query(3, g::QueryKind::Occlusion);
    cb->end_query(3);
    cb->begin_query(3, g::QueryKind::Occlusion);
    cb->end_query(3);
  }) && r.device.failure() == GdFailure::BadQuery);
  CHECK(!run([&] { cb->end_occlusion_query(); }) && r.device.failure() == GdFailure::BadQuery);
  CHECK(!run([&] {
    cb->begin_query(1, g::QueryKind::IaVertices);
    cb->end_query(2);
    cb->end_query(1);
  }) && r.device.failure() == GdFailure::BadQuery);
  CHECK(!run([&] { cb->begin_query(4, g::QueryKind::PipelineStatistics); }) && r.device.failure() == GdFailure::BadQuery);
  CHECK(!run([&] {
    cb->begin_query(0, g::QueryKind::SoPrimitivesWritten, 1);
    cb->end_query(0);
  }) && r.device.failure() == GdFailure::BadQuery);
  CHECK(run([&] {
    cb->begin_query(0, g::QueryKind::SoPrimitivesWritten);
    cb->end_query(0);
  }));
  {
    uint64_t written = 1;
    CHECK(cb->query_value(0, 0, &written) && written == 0);
  }
  // The commands of a query: the depth count by PIPE_CONTROL with a depth stall after the preamble; counters by MI_STORE_REGISTER_MEM
  // pairs with the GGTT bit after a CS and scoreboard stall; a timestamp after a CS stall.
  r.engine.runs.clear();
  CHECK(run([&] {
    cb->begin_query(0, g::QueryKind::Occlusion);
    cb->begin_query(1, g::QueryKind::VsInvocations);
    cb->begin_query(2, g::QueryKind::Timestamp);
    cb->end_query(2);
    cb->end_query(1);
    cb->end_query(0);
  }));
  if (r.engine.runs.size() == 1) {
    const std::vector<uint32_t>& b = r.engine.runs[0].dwords;
    uint32_t depth_counts = 0, timestamps = 0, stores = 0, vs_low = 0, vs_high = 0;
    for (size_t i = 0; i + 3 < b.size(); ++i) {
      if (b[i] == 0x7A000002u && ((b[i + 1] >> 14) & 3u) == 2u) {
        depth_counts += ((b[i + 1] >> 13) & 1u) && (b[i + 2] & 4u);
      } else if (b[i] == 0x7A000002u && ((b[i + 1] >> 14) & 3u) == 3u) {
        timestamps += (b[i + 2] & 4u) != 0;
      } else if (b[i] == (0x12000001u | (1u << 22))) {
        ++stores;
        vs_low += b[i + 1] == 0x2320u;
        vs_high += b[i + 1] == 0x2324u;
      }
    }
    CHECK(depth_counts == 2 && timestamps == 1 && stores == 4 && vs_low == 2 && vs_high == 2);
  } else {
    CHECK(r.engine.runs.size() == 1);
  }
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
  // Topologies that are not offered.
  CHECK(!run([&] {
    cb->begin_render_pass(pass(c, nullptr));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->set_primitive_topology(g::PrimitiveTopology::PatchList);
    cb->draw(3);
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
        CHECK((h & (1u << 15)) != 0);           // the image X-tiled (bit 15), its pitch in dwords: 512 bytes
        CHECK((b[i + 6] & 0xFFFFu) == 512u / 4u);
        break;
      }
    }
    CHECK(copy);
    // Both X-tiled: BCS_SWCTRL is not loaded (no MI_LOAD_REGISTER_IMM in the batch).
    bool load = false;
    for (uint32_t w : b) load |= (w >> 23) == 0x22u;
    CHECK(!load);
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

// The texture kinds at the batch level (kFeatureTextureKinds; 9.8, 11.4): a 2D array, a volume and a cube bound as textures of a
// fragment kernel declared for them. Their surface states (the type, the layer or slice count in the depth field, the cube's six face
// enables, the X tiling and its pitch), their samplers (CLAMP on the third coordinate; a cube CLAMP on all three, not
// CUBE: no filtering across faces), the images' layer access, and every refusal: a kind the kernel does not declare, the shaders' 1D and
// cube-array targets, images the kinds do not allow, a view that is not the whole image.
void test_texture_kinds_batch() {
  printf("texture kinds batch\n");
  Rig r;
  CHECK(r.device.initialize() == MemStatus::Ok);
  CHECK((r.device.info().features & g::kFeatureTextureKinds) != 0);
  auto make = [&](g::TextureKind kind, uint32_t w, uint32_t h, uint32_t layers, uint32_t usage = g::kImageSampled, uint32_t levels = 1,
                  g::Format f = g::Format::B8G8R8A8Unorm) {
    g::ImageDesc desc;
    desc.extent = {w, h};
    desc.format = f;
    desc.usage = usage;
    desc.kind = kind;
    desc.layers = layers;
    desc.mip_levels = levels;
    return r.device.create_image(desc);
  };
  g::IImage* array = make(g::TextureKind::Texture2DArray, 8, 4, 5);
  g::IImage* volume = make(g::TextureKind::Texture3D, 8, 4, 3, g::kImageSampled, 1, g::Format::R8G8B8A8Unorm);
  g::IImage* cube = make(g::TextureKind::TextureCube, 4, 4, 1);
  CHECK(array && volume && cube);
  if (!array || !volume || !cube) return;
  CHECK(array->layer_count() == 5 && volume->layer_count() == 3 && cube->layer_count() == 6);
  // Every layer written and read back on its own; the others keep theirs.
  for (uint32_t l = 0; l < 6; ++l) {
    std::vector<uint32_t> px(16);
    for (uint32_t i = 0; i < 16; ++i) px[i] = 0xFF000000u | (l << 16) | i;
    CHECK(cube->write_layer_pixels(l, ArrayView<const uint32_t>(px.data(), px.size())));
  }
  for (uint32_t l = 0; l < 6; ++l) {
    std::vector<uint32_t> out(16, 0);
    CHECK(cube->read_layer_pixels(l, ArrayView<uint32_t>(out.data(), out.size())));
    bool same = true;
    for (uint32_t i = 0; i < 16; ++i) same &= out[i] == (0xFF000000u | (l << 16) | i);
    CHECK(same);
  }
  {
    std::vector<uint32_t> px(32, 0xFF112233u), out(32, 0);
    CHECK(volume->write_layer_pixels(2, ArrayView<const uint32_t>(px.data(), px.size())));
    CHECK(volume->read_layer_pixels(2, ArrayView<uint32_t>(out.data(), out.size())) && out[31] == 0xFF112233u);
    CHECK(!volume->write_layer_pixels(3, ArrayView<const uint32_t>(px.data(), px.size())));   // (three slices)
    CHECK(!volume->read_layer_pixels(3, ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(!volume->write_layer_pixels(0, ArrayView<const uint32_t>(px.data(), 31)));          // (the wrong size)
    CHECK(!volume->read_layer_pixels(0, ArrayView<uint32_t>(out.data(), 31)));
    // In memory, R8G8B8A8: the bytes of 0xFF112233 are R 0x11, G 0x22, B 0x33, A 0xFF; slice 2 of a 4-row volume starts at row 8,
    // the second X tile (8 rows of 512 bytes each).
    const uint64_t slice2 = r.device.gpu_address(volume) + 4096u;
    CHECK(r.engine.word(slice2) == 0xFF332211u);
  }
  // Images the kinds do not take.
  CHECK(!make(g::TextureKind::TextureCube, 4, 8, 1));                                     // a cube that is not square
  CHECK(!make(g::TextureKind::Texture2DArray, 4, 4, 0));                                  // no layers
  CHECK(!make(g::TextureKind::Texture2DArray, 4, 4, g::kMaxTextureLayers + 1));           // too many
  CHECK(!make(g::TextureKind::Texture3D, 4, 4, PipelineLimits::kMax3dSize + 1));          // too deep (section 1)
  CHECK(!make(g::TextureKind::Texture3D, PipelineLimits::kMax3dSize + 1, 4, 2));          // too wide
  CHECK(!make(g::TextureKind::Texture2DArray, 4, 4, 2, g::kImageSampled | g::kImageColorAttachment));   // (kFeature2LayeredTargets)
  CHECK(!make(g::TextureKind::Texture2DArray, 4, 4, 2, g::kImageSampled, 2));             // (kFeature2MipmappedLayers)
  CHECK(!make(g::TextureKind::TextureCube, 4, 4, 1, g::kImageSampled, 1, g::Format::D32Float));
  CHECK(!make(g::TextureKind::TextureCubeArray, 4, 4, 6));
  CHECK(!make(g::TextureKind::Texture2D, 4, 4, 2));                                       // a 2D image has one layer
  // Layered images are copied by the CPU: copies_from is for two 2D images.
  g::IImage* array2 = make(g::TextureKind::Texture2DArray, 8, 4, 5);
  CHECK(array2 && !array2->copies_from(*array));

  g::IImage* c = color_image(r.device);
  g::IShaderModule* vs = module(r.device, g::ShaderStage::Vertex, kVertex);
  auto fragment = [&](const char* target) {
    char text[256];
    snprintf(text, sizeof(text), "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], %s, FLOAT\nTEX OUT[0], IN[0], SAMP[0], %s\nEND\n",
             target, target);
    g::ShaderModuleDesc desc;
    desc.stage = g::ShaderStage::Fragment;
    desc.tgsi = text;
    return r.device.create_shader_module(desc);
  };
  // 1D, 1D arrays and cube arrays have no image the device makes.
  CHECK(!fragment("1D") && !fragment("1D_ARRAY") && !fragment("CUBE_ARRAY"));
  g::IBuffer* vb = vertex_buffer(r.device);
  CHECK(c && vs && vb);
  struct Case {
    const char* target;
    g::IImage* image;
    uint32_t type, depth, pitch;
  } cases[] = {{"2D_ARRAY", array, 1, 5, 512}, {"3D", volume, 2, 3, 512}, {"CUBE", cube, 3, 1, 512}};
  namespace rss = state::render_surface_state;
  namespace sst = state::sampler_state;
  for (const Case& k : cases) {
    g::IShaderModule* fs = fragment(k.target);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.texture_count = 1;
    g::IPipeline* p = fs ? r.device.create_graphics_pipeline(pd) : nullptr;
    CHECK(p != nullptr);
    if (!p) continue;
    g::ICommandBuffer* cb = r.device.create_command_buffer();
    g::SamplerDesc s;
    s.filter = g::Filter::Linear;
    s.address_u = g::AddressMode::Repeat;
    s.address_v = g::AddressMode::MirrorRepeat;
    cb->begin();
    cb->begin_render_pass(pass(c, nullptr, false));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, k.image, s);
    cb->draw(3);
    cb->end_render_pass();
    const size_t before = r.engine.runs.size();
    CHECK(r.device.submit(cb) && r.engine.runs.size() == before + 1);
    if (r.engine.runs.size() == before + 1) {
      const std::vector<uint32_t>& b = r.engine.runs.back().dwords;
      const Decoded d = decode(b);
      const int prim = last_primitive(d);
      int bt = prim, sp = prim;
      while (bt > 0 && opcode(d.commands[bt].header) != kOpBindingTables) --bt;
      while (sp > 0 && opcode(d.commands[sp].header) != kOpSamplers) --sp;
      CHECK(prim > 0 && bt > 0 && sp > 0);
      if (prim > 0 && bt > 0 && sp > 0) {
        const uint64_t table = r.device.state_address() + dword(b, d, bt, 3);
        const uint64_t tex = r.device.state_address() + r.engine.word(table + 4 * 8);
        const uint32_t s0 = r.engine.word(tex), s2 = r.engine.word(tex + 8), s3 = r.engine.word(tex + 12), s4 = r.engine.word(tex + 16);
        CHECK(r.engine.word(tex + 4) == r.device.gpu_address(k.image));
        CHECK(rss::kSurfaceType.take(s0) == k.type && rss::kDepth.take(s3) + 1 == k.depth);
        CHECK(rss::kWidth.take(s2) + 1 == k.image->extent().width && rss::kHeight.take(s2) + 1 == k.image->extent().height);
        // X-tiled (9.7): the pitch a whole tile (512 bytes), the tile walk X.
        CHECK(rss::kSurfacePitch.take(s3) + 1 == k.pitch && rss::kTiledSurface.take(s3) == 1 && rss::kTileWalk.take(s3) == 0 &&
              rss::kMipCountLod.take(s2) == 0);
        CHECK(rss::kMinimumArrayElement.take(s4) == 0);
        const uint32_t faces = rss::kCubeFaceEnablePositiveX.take(s0) + rss::kCubeFaceEnableNegativeX.take(s0) + rss::kCubeFaceEnablePositiveY.take(s0) +
                               rss::kCubeFaceEnableNegativeY.take(s0) + rss::kCubeFaceEnablePositiveZ.take(s0) + rss::kCubeFaceEnableNegativeZ.take(s0);
        CHECK(faces == (k.type == 3 ? 6u : 0u));
        const uint64_t sampler = r.device.state_address() + (dword(b, d, sp, 3) & ~0x1Fu);
        const uint32_t d1 = r.engine.word(sampler + 4);
        namespace tcm = state::texture_coordinate_mode;
        const uint32_t want_s = k.type == 3 ? tcm::kClamp : tcm::kWrap, want_t = k.type == 3 ? tcm::kClamp : tcm::kMirror;
        CHECK(sst::kTcxAddressControlMode.take(d1) == want_s && sst::kTcyAddressControlMode.take(d1) == want_t &&
              sst::kTczAddressControlMode.take(d1) == tcm::kClamp);
      }
    }
    // The image of another kind on the unit: refused (the kernel's message has this target's coordinates).
    for (const Case& other : cases) {
      if (other.image == k.image) continue;
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, false));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture(0, other.image, s);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(!r.device.submit(cb) && r.device.failure() == GdFailure::TextureRefused);
    }
    // A view of the whole image of its own kind is taken; part of its layers is not (kFeature2MipmappedLayers).
    g::TextureView whole;
    whole.kind = g::TextureKind::Texture2DArray;
    if (k.type == 2) whole.kind = g::TextureKind::Texture3D;
    if (k.type == 3) whole.kind = g::TextureKind::TextureCube;
    for (int part = 0; part < 2; ++part) {
      g::TextureView v = whole;
      if (part) v.layer_count = 1;
      cb->begin();
      cb->begin_render_pass(pass(c, nullptr, false));
      cb->bind_pipeline(p);
      cb->bind_vertex_buffer(vb);
      cb->bind_texture_view(0, k.image, s, v);
      cb->draw(3);
      cb->end_render_pass();
      const bool ok = r.device.submit(cb);
      CHECK(part ? (!ok && r.device.failure() == GdFailure::Unsupported) : ok);
    }
    r.device.destroy_command_buffer(cb);
    r.device.destroy_pipeline(p);
    r.device.destroy_shader_module(fs);
  }
  // A 2D kernel with an array bound: refused too.
  {
    g::IShaderModule* fs = module(r.device, g::ShaderStage::Fragment, kFragmentTexture);
    g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
    pd.texture_count = 1;
    g::IPipeline* p = r.device.create_graphics_pipeline(pd);
    g::ICommandBuffer* cb = r.device.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(c, nullptr, false));
    cb->bind_pipeline(p);
    cb->bind_vertex_buffer(vb);
    cb->bind_texture(0, array, g::SamplerDesc{});
    cb->draw(3);
    cb->end_render_pass();
    CHECK(p && !r.device.submit(cb) && r.device.failure() == GdFailure::TextureRefused);
    r.device.destroy_command_buffer(cb);
    r.device.destroy_pipeline(p);
    r.device.destroy_shader_module(fs);
  }
  // A layered image as a pass target: refused (it is sampled only).
  {
    g::ICommandBuffer* cb = r.device.create_command_buffer();
    cb->begin();
    cb->begin_render_pass(pass(array, nullptr));
    cb->end_render_pass();
    CHECK(!r.device.submit(cb) && r.device.failure() == GdFailure::BadPass);
    r.device.destroy_command_buffer(cb);
  }
  r.device.destroy_buffer(vb);
  r.device.destroy_shader_module(vs);
  r.device.destroy_image(c);
  r.device.destroy_image(array2);
  r.device.destroy_image(cube);
  r.device.destroy_image(volume);
  r.device.destroy_image(array);
}

// Colour images are X-tiled (9.7) and the CPU detiles them with the swizzle of 9.6 when the GT swizzles: a 128 x 16 B8G8R8A8 image has
// a pitch of one tile (512 bytes) and two tile rows; pixel (x, y) is at byte (y / 8) * 4096 + (y % 8) * 512 + 4 x, whose bit 6 becomes
// bit 6 ^ bit 9 ^ bit 10 with the swizzle. Written and read through every path (write_pixels, write_rect, write_mip_pixels and the
// layers), compared with the memory word by word.
void test_tiled_images() {
  printf("tiled colour images\n");
  for (int swizzle = 0; swizzle < 2; ++swizzle) {
    Rig r;
    r.engine.swizzle = swizzle != 0;
    CHECK(r.device.initialize() == MemStatus::Ok);
    g::ImageDesc desc;
    desc.extent = {128, 16};
    desc.format = g::Format::B8G8R8A8Unorm;
    desc.usage = g::kImageSampled | g::kImageColorAttachment;
    desc.mip_levels = 2;
    g::IImage* image = r.device.create_image(desc);
    CHECK(image != nullptr);
    if (!image) continue;
    std::vector<uint32_t> px(128 * 16);
    for (uint32_t k = 0; k < px.size(); ++k) px[k] = 0x80000000u | k * 2654435761u >> 9;
    CHECK(image->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
    const uint64_t base = r.device.gpu_address(image);
    auto offset_of = [&](uint32_t x, uint32_t y) {
      uint64_t o = uint64_t(y / 8) * 4096 + (y % 8) * 512 + 4 * x;
      if (swizzle) o ^= ((o >> 9 ^ o >> 10) & 1u) << 6;
      return o;
    };
    bool same = true;
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 128; ++x) same &= r.engine.word(base + offset_of(x, y)) == px[y * 128 + x];
    CHECK(same);
    // The swizzle moves pixel (0, 1) (offset 512, bit 9 set) to 576 and back.
    CHECK(r.engine.word(base + (swizzle ? 576 : 512)) == px[128]);
    std::vector<uint32_t> back(px.size(), 0);
    CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == px);
    // A rectangle across the tile boundary of rows 7 and 8.
    const uint32_t patch[6] = {1, 2, 3, 4, 5, 6};
    CHECK(image->write_rect(g::Rect2D{20, 7, 3, 2}, ArrayView<const uint32_t>(patch, 6), 3));
    CHECK(r.engine.word(base + offset_of(20, 7)) == 1 && r.engine.word(base + offset_of(22, 8)) == 6 &&
          r.engine.word(base + offset_of(23, 8)) == px[8 * 128 + 23]);
    // Level 1 (64 x 8) below level 0 at row align(16, 2) = 16: the third tile row.
    std::vector<uint32_t> level1(64 * 8, 0xFF00FF00u), out1(64 * 8, 0);
    level1[63 + 7 * 64] = 0xFF123456u;
    CHECK(image->write_mip_pixels(1, ArrayView<const uint32_t>(level1.data(), level1.size())));
    CHECK(r.engine.word(base + offset_of(63, 16 + 7)) == 0xFF123456u);
    CHECK(image->read_mip_pixels(1, ArrayView<uint32_t>(out1.data(), out1.size())) && out1 == level1);
    // The surface state the image is bound with says X tiling (draws: test_draw_batch; the pixels: IntelGen6PixelTest).
    r.device.destroy_image(image);
  }
}

int main() {
  test_link();
  test_tiled_images();
  test_resources();
  test_pipelines();
  test_draw_batch();
  test_texture_kinds_batch();
  test_instancing_batch();
  test_stencil_batch();
  test_copy_batch();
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
