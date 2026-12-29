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

// The 3D device of the Mali CSF unit (MaliValhallCsf/MaliCsfGraphicsDevice, I3d and I4f) on the board of tests/FakeMaliCsfBoard.hpp: what it
// offers, resources and their refusals, TGSI programs compiled by the MaliIsa Valhall back end, and a recording turned into one user command stream.
// The firmware model does not run streams, so the stream is decoded here with the opcodes of docs/Hardware/Arm/MaliValhallCsf.Commands.md (v10:
// HEAP_SET 48, SET_EXCEPTION_HANDLER 25, HEAP_OPERATION 49, RUN_IDVS 6, FINISH_TILING 9, RUN_FRAGMENT 7, FINISH_FRAGMENT 11, FLUSH_CACHE2 36) and
// the descriptors it names are read back at the companion's positions; the job is completed the way the GPU would (the seqno in the queue's sync
// object, SYNC_UPDATE on the group). Also: a job that never completes (JobFailed), a submit while one is pending (Busy), bad passes and draws,
// present() refused (no display engine), and an allocation failure at every step of initialize().
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeMaliCsfBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGraphicsDevice.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using drivertest::FakeMaliCsfBoard;
namespace g = graphics;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

constexpr uint32_t kCsgSyncUpdate = 1u << 28;
constexpr uint32_t kWidth = 40, kHeight = 24;

struct Rig {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  MaliCsfGraphicsDevice gd{board.arena, device};
  uint64_t seqno = 0;
  static FakeMaliCsfBoard::Options options_for(uint32_t gpu_id) {
    FakeMaliCsfBoard::Options o;
    o.gpu_id = gpu_id;
    return o;
  }
  explicit Rig(uint32_t gpu_id = 0xA8670000) : board(options_for(gpu_id)) {
    if (device.start(board.config()) != Status::Ok) abort();
    device.set_autosuspend(false);
    if (gd.initialize() != Status::Ok) abort();
  }
  ~Rig() {
    gd.shutdown();
    device.stop();
  }
  // Ends the job the device submitted last.
  void complete() {
    device.service();   // (the submit made the group resident)
    const int32_t slot = device.scheduler()->slot_of(gd.context()->group());
    CHECK(slot >= 0);
    if (slot < 0) return;
    DeviceQueueInfo info;
    CHECK(device.queue_info(gd.context()->group(), 0, &info) == Status::Ok);
    ++seqno;
    for (uint32_t i = 0; i < 8; ++i) info.sync[i] = static_cast<uint8_t>(seqno >> (8 * i));
    board.raise_csg_event(static_cast<uint32_t>(slot), kCsgSyncUpdate);
    device.service();
  }
};

uint64_t read64(ConstByteView v, uint64_t at) {
  uint64_t x = 0;
  for (uint32_t i = 0; i < 8; ++i) x |= uint64_t{v[at + i]} << (8 * i);
  return x;
}
uint32_t read32(ConstByteView v, uint64_t at) { return static_cast<uint32_t>(read64(v, at) & 0xFFFF'FFFFu); }

// GPU memory of the device as one lookup: the arena, the static block, the code buffer.
struct Memories {
  const ContextMemory* list[3];
  explicit Memories(const MaliCsfGraphicsDevice& gd) : list{gd.arena(), gd.static_memory(), gd.code()} {}
  bool find(uint64_t va, uint64_t bytes, ConstByteView* view, uint64_t* at) const {
    for (const ContextMemory* m : list) {
      if (va >= m->va && va - m->va + bytes <= m->bytes()) {
        *view = m->host();
        *at = va - m->va;
        return true;
      }
    }
    return false;
  }
  uint32_t word(uint64_t va, uint32_t w) const {
    ConstByteView v;
    uint64_t at = 0;
    return find(va + uint64_t{w} * 4, 4, &v, &at) ? read32(v, at) : 0xDEADBEEFu;
  }
  uint64_t word64(uint64_t va, uint32_t w) const { return uint64_t{word(va, w)} | uint64_t{word(va, w + 1)} << 32; }
  bool has(uint64_t va, uint64_t bytes) const {
    ConstByteView v;
    uint64_t at = 0;
    return find(va, bytes, &v, &at);
  }
};

// The main stream decoded: every opcode in order, and the register file (MOVE48 / MOVE32) at every RUN_IDVS and RUN_FRAGMENT.
struct Decoded {
  std::vector<uint32_t> ops;
  std::vector<std::vector<uint32_t>> idvs, fragment;
  std::vector<uint64_t> words;
  uint32_t count(uint32_t op) const {
    uint32_t n = 0;
    for (uint32_t o : ops) n += o == op;
    return n;
  }
};
Decoded decode(const MaliCsfGraphicsDevice& gd) {
  Decoded d;
  std::vector<uint32_t> regs(128, 0xFEEDFACEu);
  const ConstByteView s = gd.stream()->host();
  for (uint32_t at = 0; at + 8 <= gd.stream_bytes(); at += 8) {
    const uint64_t w = read64(s, at);
    const uint32_t op = static_cast<uint32_t>(w >> 56), reg = static_cast<uint32_t>((w >> 48) & 0xFF);
    if (op == 0) continue;
    d.ops.push_back(op);
    d.words.push_back(w);
    if (op == 1) {
      regs[reg] = static_cast<uint32_t>(w);
      regs[reg + 1] = static_cast<uint32_t>((w >> 32) & 0xFFFF);
    } else if (op == 2) {
      regs[reg] = static_cast<uint32_t>(w);
    } else if (op == 6) {
      d.idvs.push_back(regs);
    } else if (op == 7) {
      d.fragment.push_back(regs);
    }
  }
  return d;
}
uint64_t reg64(const std::vector<uint32_t>& r, uint32_t n) { return uint64_t{r[n]} | uint64_t{r[n + 1]} << 32; }

const char* kVertex = R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL CONST[0]
ADD OUT[0], IN[0], CONST[0]
MOV OUT[1], IN[1]
END
)";
const char* kFragment = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL CONST[1]
MUL OUT[0], IN[0], CONST[1]
END
)";
const char* kTextured = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[1]
DCL SVIEW[1], 2D, FLOAT
TEX OUT[0], IN[0], SAMP[1], 2D
END
)";

g::IShaderModule* module(Rig& rig, g::ShaderStage stage, const char* text) {
  g::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return rig.gd.create_shader_module(d);
}
g::GraphicsPipelineDesc pipeline_desc(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.cull_mode = g::CullMode::None;
  return p;
}
g::IImage* image(Rig& rig, g::Format format = g::Format::B8G8R8A8Unorm, uint32_t usage = g::kImageColorAttachment) {
  g::ImageDesc i;
  i.extent = {kWidth, kHeight};
  i.format = format;
  i.usage = usage;
  return rig.gd.create_image(i);
}
g::IBuffer* triangle(Rig& rig) {
  g::IBuffer* b = rig.gd.create_buffer(3 * 32, g::kBufferVertex);
  if (!b) return nullptr;
  const float v[24] = {-1, -1, 0, 1, 1, 0, 0, 1, 1, -1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
  ByteView m = b->map();
  for (uint32_t i = 0; i < 24; ++i) {
    const uint32_t bits = __builtin_bit_cast(uint32_t, v[i]);
    for (uint32_t k = 0; k < 4; ++k) m[i * 4 + k] = static_cast<uint8_t>(bits >> (8 * k));
  }
  b->unmap();
  return b;
}
void begin_clear(g::ICommandBuffer* c, g::IImage* colour, g::IImage* depth = nullptr, bool clear = true) {
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.depth = depth;
  pass.clear_color = clear;
  pass.clear_depth = clear;
  pass.clear_color_value = {0.0f, 0.5f, 1.0f, 1.0f};
  c->begin_render_pass(pass);
}

void test_info() {
  Rig rig;
  const g::DeviceInfo info = rig.gd.info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && strstr(info.name, "Mali") != nullptr);
  CHECK(info.max_push_constant_bytes == 480);
  CHECK((info.features & g::kFeatureInstancing) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureMultipleTargets) &&
        (info.features & g::kFeatureAddressModes));
  CHECK(!(info.features & g::kFeatureBlendState) && !(info.features & g::kFeatureCompute));
  CHECK(info.limits.vertex_attributes == 16 && info.limits.varyings == 16 && info.limits.texture_units == 16 && info.limits.color_targets == 8);
  CHECK(info.limits.vertex_buffers == 8 && rig.gd.max_image_dimension() == 4096 && rig.gd.buffers_in_place());
  CHECK(rig.gd.code() && rig.gd.arena() && rig.gd.stream() && rig.gd.static_memory() && rig.gd.heap().context_va != 0);
  // The static block: Local Storage (WLS instances 31 = none), the default sampler (Descriptor Type 1).
  const Memories m(rig.gd);
  const uint64_t s = rig.gd.static_memory()->va;
  CHECK((m.word(s + MaliCsfGraphicsDevice::kStaticLocalStorage, 1) & 0x1F) == 31 && (m.word(s + MaliCsfGraphicsDevice::kStaticSampler, 0) & 0xF) == 1);
  g::IImage* colour = image(rig);
  CHECK(!rig.gd.present(colour) && rig.gd.failure() == GdFailure::Unsupported);
  CHECK(strcmp(gd_failure_name(GdFailure::JobFailed), "job failed") == 0);
}

void test_resources() {
  Rig rig;
  g::IBuffer* b = rig.gd.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(b != nullptr && b->size() == 100 && b->map().size() == 100 && rig.gd.gpu_address(b) != 0);
  CHECK(rig.gd.create_buffer(0, g::kBufferVertex) == nullptr);
  CHECK(rig.gd.create_buffer(64, g::kBufferStorage) == nullptr && rig.gd.failure() == GdFailure::Unsupported);
  rig.gd.destroy_buffer(b);
  CHECK(rig.gd.gpu_address(b) == 0);
  g::IImage* colour = image(rig);
  CHECK(colour != nullptr && rig.gd.gpu_address(colour) != 0 && (rig.gd.gpu_address(colour) & 63) == 0);
  CHECK(image(rig, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImageSampled) != nullptr);
  CHECK(image(rig, g::Format::D32Float, g::kImageDepthAttachment) != nullptr);
  CHECK(image(rig, g::Format::D32Float, g::kImageSampled) == nullptr);
  CHECK(image(rig, g::Format::R16G16B16A16Float) == nullptr);
  g::ImageDesc big;
  big.extent = {4097, 4};
  big.format = g::Format::B8G8R8A8Unorm;
  big.usage = g::kImageColorAttachment;
  CHECK(rig.gd.create_image(big) == nullptr);
  // Pixels go in and out in 0xAARRGGBB, whatever the memory order.
  g::IImage* rgba = image(rig, g::Format::R8G8B8A8Unorm, g::kImageColorAttachment | g::kImageSampled);
  std::vector<uint32_t> in(kWidth * kHeight, 0x11223344u), out(kWidth * kHeight);
  CHECK(rgba->write_pixels(ArrayView<const uint32_t>(in.data(), in.size())));
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && out[5] == 0x11223344u);
  // A pixel array too small is refused.
  CHECK(rgba->read_pixels(ArrayView<uint32_t>(out.data(), 3)) == false);
  // Shader modules: a vertex program that reads the viewport rows, a program of the other stage, not TGSI, compute.
  CHECK(module(rig, g::ShaderStage::Vertex, kVertex) != nullptr && rig.gd.failure() == GdFailure::None);
  CHECK(module(rig, g::ShaderStage::Vertex, "VERT\nDCL OUT[0], POSITION\nDCL CONST[30]\nMOV OUT[0], CONST[30]\nEND\n") == nullptr &&
        rig.gd.failure() == GdFailure::StateRefused);
  CHECK(module(rig, g::ShaderStage::Vertex, kFragment) == nullptr && rig.gd.failure() == GdFailure::StateRefused);
  CHECK(module(rig, g::ShaderStage::Fragment, "FRAG\nthis is not TGSI\nEND\n") == nullptr);
  g::ShaderModuleDesc compute;
  compute.stage = g::ShaderStage::Compute;
  compute.tgsi = "COMP\nEND\n";
  CHECK(rig.gd.create_shader_module(compute) == nullptr && rig.gd.failure() == GdFailure::Unsupported);
  // Pipelines: what the device does not offer is refused.
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
  CHECK(rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs)) != nullptr);
  g::GraphicsPipelineDesc p = pipeline_desc(vs, fs);
  p.stencil.enable = true;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr && rig.gd.failure() == GdFailure::Unsupported);
  p = pipeline_desc(vs, fs);
  p.attribute_count = 1;   // IN[1] is fetched but not fed
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr && rig.gd.failure() == GdFailure::StateRefused);
  p = pipeline_desc(fs, vs);
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr && rig.gd.failure() == GdFailure::StateRefused);
  p = pipeline_desc(vs, fs);
  p.attributes[0].format = g::VertexFormat::Unorm8x4;
  CHECK(rig.gd.create_graphics_pipeline(p) == nullptr && rig.gd.failure() == GdFailure::Unsupported);
}

// One pass with one draw: the stream's commands in order, the IDVS staging registers and the descriptors they name.
void test_draw() {
  Rig rig;
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
  g::IPipeline* pipeline = rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs));
  g::IBuffer* vertices = triangle(rig);
  g::IImage* colour = image(rig);
  g::IImage* depth = image(rig, g::Format::D32Float, g::kImageDepthAttachment);
  CHECK(pipeline && vertices && colour && depth);
  if (!pipeline || !vertices || !colour || !depth) return;
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, colour, depth);
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices, 0);
  const float constants[8] = {0, 0, 0, 0, 1, 1, 1, 1};
  c->push_constants(constants, sizeof(constants));
  c->draw(3, 0);
  c->end_render_pass();
  CHECK(c->end());
  CHECK(rig.gd.submit_start(c));
  if (rig.gd.failure() != GdFailure::None)
    printf("  submit: %s at MaliCsfGraphicsDevice.cpp:%u (%s)\n", gd_failure_name(rig.gd.failure()), rig.gd.last_submit_failure(), rig.gd.last_shader_message());
  CHECK(rig.gd.failure() == GdFailure::None && rig.gd.pending_fence() != 0 && rig.gd.last_passes() == 1 && rig.gd.last_draws() == 1);
  // A second submit while the first runs.
  CHECK(!rig.gd.submit_start(c) && rig.gd.failure() == GdFailure::Busy);
  const Decoded d = decode(rig.gd);
  CHECK(d.count(48) == 1 && d.count(25) == 1 && d.count(6) == 1 && d.count(9) == 1 && d.count(36) == 1);
  // The fragment job twice behind a BRANCH (22): the normal framebuffer, or the last one after incremental renders.
  CHECK(d.count(7) == 2 && d.count(11) == 2 && d.count(22) >= 1);
  CHECK(d.count(7) >= 1 && d.count(49) >= 1);
  // Order: HEAP_SET before everything that tiles, the handler before the draw, the draw before FINISH_TILING, the fragment after it.
  auto first = [&](uint32_t op) {
    for (uint32_t i = 0; i < d.ops.size(); ++i)
      if (d.ops[i] == op) return i;
    return 0xFFFF'FFFFu;
  };
  CHECK(first(48) < first(25) && first(25) < first(6) && first(6) < first(9) && first(9) < first(7) && first(7) < first(11) && first(11) < first(36));
  const Memories m(rig.gd);
  if (d.idvs.size() == 1) {
    const std::vector<uint32_t>& r = d.idvs[0];
    // Common: draw mode 0 (it is in the flags), count 3, one instance, the tiler context of the pass, the scissor (39, 23).
    CHECK(r[33] == 3 && r[34] == 1 && reg64(r, 40) != 0 && m.has(reg64(r, 40), 64));
    CHECK(reg64(r, 42) == (uint64_t{0} | uint64_t{39u | 23u << 16} << 32));
    // The vertex SPD pair (v10: r16 position, r18 varying, r20 fragment).
    const uint64_t pos = reg64(r, 16), var = reg64(r, 18), frag = reg64(r, 20);
    CHECK((m.word(pos, 0) & 0xF) == 8 && ((m.word(pos, 0) >> 4) & 0xF) == 3 && m.word64(pos, 2) >= rig.gd.code()->va);
    CHECK(var == 0 || ((m.word(var, 0) >> 4) & 0xF) == 3);
    CHECK((m.word(frag, 0) & 0xF) == 8 && ((m.word(frag, 0) >> 4) & 0xF) == 2 && m.word64(frag, 2) == rig.gd.shader_address(fs));
    // The vertex resource table: entries 1 (attributes) and 2 (vertex buffers).
    const uint64_t srt = reg64(r, 0), table = srt & ~uint64_t{63};
    CHECK((srt & 63) == 4 && m.has(table, 64));
    const uint64_t attributes = m.word64(table, 4) & ((uint64_t{1} << 56) - 1), buffers = m.word64(table, 8) & ((uint64_t{1} << 56) - 1);
    CHECK(m.word(table, 6) == 2 * 32 && m.word(table, 10) == 8 * 32);
    // Attribute 0: 1D, RGBA32F, stride 32, offset 0; attribute 1: offset 16. Buffer 0: the vertex buffer; buffers 1..7 null.
    CHECK((m.word(attributes, 0) & 0xF) == 5 && (m.word(attributes, 0) >> 10) == (191u << 12) && m.word(attributes, 4) == 32 && m.word(attributes, 2) == 0);
    CHECK(m.word(attributes + 32, 2) == 16 && m.word(attributes + 32, 3) == 0);
    CHECK((m.word(buffers, 0) & 0xF) == 9 && m.word64(buffers, 2) == rig.gd.gpu_address(vertices) && m.word(buffers, 1) == 96);
    CHECK(m.word(buffers + 32, 0) == 0 && m.word(buffers + 7 * 32, 0) == 0);
    // The FAU arrays: count [63:56], CONST rows pushed, the viewport rows (scale 20, -12... here (w/2, h/2, 1), offset (w/2, h/2, 0)).
    const uint64_t vfau = reg64(r, 8);
    CHECK((vfau >> 56) != 0 && m.has(vfau & ((uint64_t{1} << 56) - 1), 8));
    const uint64_t ffau = reg64(r, 12);
    CHECK((ffau >> 56) != 0);
    // The fragment program's uniforms: CONST[0] and CONST[1] as pushed, (0, 0, 0, 0) and (1, 1, 1, 1).
    const uint64_t fau_va = ffau & ((uint64_t{1} << 56) - 1);
    CHECK((ffau >> 56) == 4);
    bool pushed = true;
    for (uint32_t i = 0; i < 8; ++i) pushed = pushed && m.word(fau_va, i) == (i < 4 ? 0u : 0x3F80'0000u);
    CHECK(pushed);
    // Local storage: the static block.
    CHECK(reg64(r, 24) == rig.gd.static_memory()->va + MaliCsfGraphicsDevice::kStaticLocalStorage);
  }
  // The job ends.
  rig.complete();
  CHECK(rig.gd.submit_finish(c) && rig.gd.pending_fence() == 0 && rig.gd.jobs_submitted() == 1 && rig.gd.passes_run() == 1);
  // The same recording again, through submit().
  CHECK(rig.gd.submit_start(c));
  rig.complete();
  CHECK(rig.gd.submit_finish(c) && rig.gd.jobs_submitted() == 2);
}

// The vertex program as compiled carries the viewport transform: the scale and offset rows are in the FAU array of every draw.
void test_viewport_rows() {
  Rig rig;
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
  g::IPipeline* pipeline = rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs));
  g::IBuffer* vertices = triangle(rig);
  g::IImage* colour = image(rig);
  if (!pipeline || !vertices || !colour) {
    CHECK(false);
    return;
  }
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, colour);
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices, 0);
  c->set_viewport(g::Viewport{4, 2, 20, 10, 0, 1});
  c->draw(3, 0);
  c->end_render_pass();
  CHECK(c->end() && rig.gd.submit_start(c));
  const Decoded d = decode(rig.gd);
  const Memories m(rig.gd);
  if (d.idvs.size() == 1) {
    const uint64_t vfau = reg64(d.idvs[0], 8), va = vfau & ((uint64_t{1} << 56) - 1);
    const uint32_t words = static_cast<uint32_t>(vfau >> 56) * 2;
    // scale (10, 5, 1) and offset (14, 7, 0) appear among the words.
    bool scale = false, offset = false;
    for (uint32_t i = 0; i + 1 < words; ++i) {
      scale = scale || (m.word(va, i) == 0x4120'0000u && m.word(va, i + 1) == 0x40A0'0000u);
      offset = offset || (m.word(va, i) == 0x4160'0000u && m.word(va, i + 1) == 0x40E0'0000u);
    }
    CHECK(scale && offset);
  } else {
    CHECK(false);
  }
  rig.complete();
  CHECK(rig.gd.submit_finish(c));
}

// A pass that loads its colour (no clear): the framebuffer names the pre-frame Draw, which samples the target through table 3 and 4.
void test_load_and_texture() {
  Rig rig;
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kTextured);
  g::GraphicsPipelineDesc pd = pipeline_desc(vs, fs);
  pd.texture_count = 2;
  g::IPipeline* pipeline = rig.gd.create_graphics_pipeline(pd);
  g::IBuffer* vertices = triangle(rig);
  g::IImage* colour = image(rig);
  g::IImage* texture = image(rig, g::Format::R8G8B8A8Unorm, g::kImageSampled);
  CHECK(pipeline && vertices && colour && texture);
  if (!pipeline || !vertices || !colour || !texture) return;
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  c->begin();
  begin_clear(c, colour, nullptr, false);
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices, 0);
  // Unit 1 unbound: refused.
  c->draw(3, 0);
  c->end_render_pass();
  CHECK(c->end());
  CHECK(!rig.gd.submit_start(c) && rig.gd.failure() == GdFailure::TextureRefused && rig.gd.pending_fence() == 0);
  c->begin();
  begin_clear(c, colour, nullptr, false);
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices, 0);
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::ClampToBorder;
  sampler.border = g::BorderColor::OpaqueWhite;
  c->bind_texture(1, texture, sampler);
  c->draw(3, 0);
  c->end_render_pass();
  CHECK(c->end());
  CHECK(rig.gd.submit_start(c));
  const Decoded d = decode(rig.gd);
  const Memories m(rig.gd);
  if (d.idvs.size() == 1) {
    const uint64_t srt = reg64(d.idvs[0], 4), table = srt & ~uint64_t{63};
    const uint64_t samplers = m.word64(table, 12) & ((uint64_t{1} << 56) - 1), textures = m.word64(table, 16) & ((uint64_t{1} << 56) - 1);
    CHECK((srt & 63) == 8 && m.word(table, 14) == 2 * 32 && m.word(table, 18) == 2 * 32);
    // Unit 0: the default sampler and a Null texture; unit 1: linear, clamp to border S (11), white border; the texture of the image.
    CHECK((m.word(samplers + 32, 0) & 0xF) == 1 && ((m.word(samplers + 32, 0) >> 16) & 0xF) == 11 && m.word(samplers + 32, 4) == 0x3F80'0000u);
    CHECK(((m.word(samplers + 32, 0) >> 27) & 3) == 0 && m.word(textures, 0) == 0);
    CHECK((m.word(textures + 32, 0) & 0xF) == 2 && (m.word(textures + 32, 0) >> 10) == (187u << 12));
    const uint64_t plane = m.word64(textures + 32, 4);
    CHECK((m.word(plane, 0) & 0xF) == 10 && m.word64(plane, 2) == rig.gd.gpu_address(texture) && m.word(plane, 4) == 192);
  }
  rig.complete();
  CHECK(rig.gd.submit_finish(c));
}

// The same draw on every architecture the unit takes (v11 G715, v12, v13, v14): the stream is built and submitted, with RUN_IDVS (6) before v12 and
// RUN_IDVS2 (12) from it, the pre-frame and fragment jobs, and the job ends.
void test_architectures() {
  for (uint32_t gpu_id : {0xB8720000u, 0xC8000000u, 0xD8000000u, 0xE8000000u}) {
    Rig rig(gpu_id);
    const uint32_t arch = gpu_id >> 28;
    g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
    g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
    g::IPipeline* pipeline = vs && fs ? rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs)) : nullptr;
    g::IBuffer* vertices = triangle(rig);
    g::IImage* colour = image(rig);
    g::IImage* depth = image(rig, g::Format::D32Float, g::kImageDepthAttachment);
    CHECK(pipeline && vertices && colour && depth);
    if (!pipeline || !vertices || !colour || !depth) {
      printf("  arch %u: %s (%s)\n", arch, gd_failure_name(rig.gd.failure()), rig.gd.last_shader_message());
      continue;
    }
    g::ICommandBuffer* c = rig.gd.create_command_buffer();
    c->begin();
    begin_clear(c, colour, depth, false);
    c->bind_pipeline(pipeline);
    c->bind_vertex_buffer(vertices, 0);
    c->draw(3, 0, 2);
    c->end_render_pass();
    CHECK(c->end());
    const bool started = rig.gd.submit_start(c);
    if (!started) printf("  arch %u: %s at line %u\n", arch, gd_failure_name(rig.gd.failure()), rig.gd.last_submit_failure());
    CHECK(started);
    if (!started) continue;
    const Decoded d = decode(rig.gd);
    const uint32_t run = arch >= 12 ? 12 : 6, fragment = arch >= 14 ? 14 : 7;
    CHECK(d.count(run) == 1 && d.count(48) == 1 && d.count(25) == 1 && d.count(fragment) == 2 && d.count(36) == 1);
    rig.complete();
    CHECK(rig.gd.submit_finish(c));
  }
}

void test_bad_recordings() {
  Rig rig;
  g::IShaderModule* vs = module(rig, g::ShaderStage::Vertex, kVertex);
  g::IShaderModule* fs = module(rig, g::ShaderStage::Fragment, kFragment);
  g::IPipeline* pipeline = rig.gd.create_graphics_pipeline(pipeline_desc(vs, fs));
  g::IBuffer* vertices = triangle(rig);
  g::IImage* colour = image(rig);
  g::IImage* small = nullptr;
  {
    g::ImageDesc i;
    i.extent = {8, 8};
    i.format = g::Format::B8G8R8A8Unorm;
    i.usage = g::kImageColorAttachment;
    small = rig.gd.create_image(i);
  }
  g::ICommandBuffer* c = rig.gd.create_command_buffer();
  // A draw outside a pass.
  c->begin();
  c->bind_pipeline(pipeline);
  c->bind_vertex_buffer(vertices, 0);
  c->draw(3, 0);
  CHECK(c->end() && !rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw);
  // A draw without its vertex buffer.
  c->begin();
  begin_clear(c, colour);
  c->bind_pipeline(pipeline);
  c->draw(3, 0);
  c->end_render_pass();
  CHECK(c->end() && !rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadDraw);
  // A pass with targets of different sizes; a pass never ended.
  c->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.extra_colors[0] = small;
  c->begin_render_pass(pass);
  c->end_render_pass();
  CHECK(c->end() && !rig.gd.submit(c) && rig.gd.failure() == GdFailure::BadPass);
  // A command buffer of no device, and one without passes (nothing to run: done at once).
  MaliCsfGdCommands other(rig.board.arena, 480);
  CHECK(!rig.gd.submit(&other) && rig.gd.failure() == GdFailure::NotRecorded);
  c->begin();
  CHECK(c->end() && rig.gd.submit(c) && rig.gd.jobs_submitted() == 0);
  // A job the GPU never finishes: JobFailed after the wait.
  c->begin();
  begin_clear(c, colour);
  c->end_render_pass();
  CHECK(c->end() && rig.gd.submit_start(c));
  CHECK(!rig.gd.submit_finish(c) && rig.gd.failure() == GdFailure::JobFailed && rig.gd.pending_fence() == 0);
  rig.gd.destroy_command_buffer(c);
}

// Every allocation of initialize() failing in turn: the status is passed up and nothing is left.
void test_initialize_failures() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  {
    MaliCsfGraphicsDevice warm(board.arena, device);
    CHECK(warm.initialize() == Status::Ok);
  }
  device.service();
  const uint64_t before = board.arena.live_device_allocations(), heap = board.arena.live_heap_allocations();
  bool reached = false;
  for (uint32_t n = 0; n < 400 && !reached; ++n) {
    {
      MaliCsfGraphicsDevice gd(board.arena, device);
      board.arena.fail_after(n);
      const Status s = gd.initialize();
      board.arena.clear_failures();
      if (s == Status::Ok) {
        reached = true;
      } else {
        CHECK(s == Status::OutOfMemory && !gd.ready());
      }
    }
    device.service();
    CHECK(board.arena.live_device_allocations() == before && board.arena.live_heap_allocations() == heap);
  }
  CHECK(reached);
  MaliCsfDevice off;
  MaliCsfGraphicsDevice none(board.arena, off);
  CHECK(none.initialize() == Status::InvalidArgument && !none.ready());
  device.stop();
}

}  // namespace

int main() {
  test_info();
  test_resources();
  test_draw();
  test_viewport_rows();
  test_load_and_texture();
  test_architectures();
  test_bad_recordings();
  test_initialize_failures();
  if (g_failed) {
    printf("MaliCsfGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfGraphicsDeviceTest: all passed\n");
  return 0;
}
