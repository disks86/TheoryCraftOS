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

// The PowerVR Rogue 3D device (PvrRogueGraphicsDevice, contract 4.3) on the board of tests/FakePvrRogueBoard.hpp: set-up and teardown with every
// firmware object cleaned up, the objects it takes and refuses, a clearing pass with one draw submitted as a GEOM/FRAG pair, and what the jobs
// read decoded from the GPU memory the device mapped: the VDM control stream's blocks in order, the vertex PDS program run in the PDS model
// (tests/FakePvrRoguePds.hpp) against the vertex buffer, the uniform uploads of both programs and of the background clear, the end-of-tile
// program's code in the EOT static area and its PBE words; then two targets, buffers and images through map / write / read_pixels, and the
// failure paths. Also the user-mode feature table (user_core_features) and the end-of-tile USC builder.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakePvrRogueBoard.hpp"
#include "FakePvrRoguePds.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueShaderBackend.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::BoardCore;
using pvrtest::PvrRogueBoard;
namespace g = graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kPdsBase = kHeaps[static_cast<uint32_t>(HeapId::PdsCodeData)].base;

struct Rig {
  PvrRogueBoard board;
  PvrRoguePower power;
  PvrRogueDevice device;
  bool started = false;
  explicit Rig(BoardCore core = BoardCore::Bxs) : board(core), power(&board.resources, board.node(), board.time), device(board.arena) {
    PvrRogueDeviceConfig c;
    c.registers = &board.regs;
    c.register_physical = PvrRogueBoard::kRegisterBase;
    c.time = &board.time;
    c.power = &power;
    c.firmware = &board.firmware_source;
    c.interrupts = &board.lines;
    c.has_interrupt = true;
    c.interrupt = PvrRogueBoard::kInterrupt;
    started = device.start(c) == DeviceError::None;
  }
  ~Rig() { device.stop(); }
  bool clean() const { return board.firmware.violations().empty() && board.regs.violations().empty(); }
  void dump() const {
    for (const std::string& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    for (const auto& v : board.regs.violations()) printf("  registers: %s\n", v.c_str());
  }
};

std::vector<uint32_t> read_words(PvrRogueGraphicsDevice& gd, uint64_t address, uint32_t count) {
  std::vector<uint32_t> words(count, 0);
  std::vector<uint8_t> bytes(count * 4u, 0);
  if (count == 0 || !gd.read_gpu(address, ByteView(bytes.data(), bytes.size()))) return {};
  memcpy(words.data(), bytes.data(), bytes.size());
  return words;
}

// A PDS program at a PDS-heap address (data `data_words` long, code `code_words`), in the model with its data as the constants.
fakepvr::FakePds::Result run_pds(PvrRogueGraphicsDevice& gd, fakepvr::FakePds& m, uint64_t data, uint32_t data_words, uint64_t code, uint32_t code_words) {
  const std::vector<uint32_t> d = read_words(gd, data, data_words), c = read_words(gd, code, code_words);
  if (d.size() != data_words || c.size() != code_words) return fakepvr::FakePds::Result::BadMemory;
  for (uint32_t i = 0; i < data_words; ++i) m.constants[i] = d[i];
  return m.run(c.data(), code_words);
}

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

const char* kVertex = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* kFragment = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
const char* kFragment2 = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[1]\nMOV OUT[0], CONST[1]\nEND\n";

struct Scene {
  PvrRogueGraphicsDevice& gd;
  g::IShaderModule* vs = nullptr;
  g::IShaderModule* fs = nullptr;
  g::IPipeline* pipeline = nullptr;
  g::IBuffer* vertices = nullptr;
  explicit Scene(PvrRogueGraphicsDevice& device, uint32_t targets = 1) : gd(device) {
    g::ShaderModuleDesc v;
    v.stage = g::ShaderStage::Vertex;
    v.tgsi = kVertex;
    vs = gd.create_shader_module(v);
    g::ShaderModuleDesc f;
    f.stage = g::ShaderStage::Fragment;
    f.tgsi = targets == 1 ? kFragment : kFragment2;
    fs = gd.create_shader_module(f);
    g::GraphicsPipelineDesc p;
    p.vertex_shader = vs;
    p.fragment_shader = fs;
    p.vertex_stride = 16;
    p.attribute_count = 1;
    p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
    p.cull_mode = g::CullMode::None;
    p.color_target_count = targets;
    p.depth_test = p.depth_write = true;
    pipeline = gd.create_graphics_pipeline(p);
    vertices = gd.create_buffer(64, g::kBufferVertex);
    if (vertices) {
      const float data[16] = {-1, -1, 0, 1, 1, -1, 0.5f, 1, 0, 1, 0.25f, 1, 9, 9, 9, 9};
      CHECK(vertices->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(data), sizeof(data)), true));
    }
  }
};

void test_tables() {
  UserCoreFeatures f;
  CHECK(user_core_features(Bvnc{36, 53, 104, 796}, &f) && f.vdm_cam_size == 64 && f.vdm_degenerate_culling);
  CHECK(!user_core_features(Bvnc{1, 2, 3, 4}, &f));
  // The end-of-tile programs: one EMITPIX group (two 8-byte-aligned halves at most) per target.
  PvrRogueBoard board(BoardCore::Bxs);
  ByteBuffer code(board.arena);
  CHECK(usc_build_end_of_tile(1, 0, code) && code.size() != 0 && code.size() % 8 == 0);
  const uint64_t one = code.size();
  CHECK(usc_build_end_of_tile(4, 0, code) && code.size() > one);
  CHECK(!usc_build_end_of_tile(0, 0, code) && code.size() == 0);
  CHECK(!usc_build_end_of_tile(9, 0, code));
  CHECK(!usc_build_end_of_tile(2, kUscSharedRegisters - 3, code));
}

void test_setup() {
  {
    // Not started: refused.
    PvrRogueBoard board(BoardCore::Bxs);
    PvrRogueDevice device(board.arena);
    PvrRogueGraphicsDevice gd(board.arena, device);
    CHECK(!gd.initialize() && gd.failure() == GdFailure::NotReady && gd.create_buffer(64, g::kBufferVertex) == nullptr);
  }
  Rig rig;
  CHECK(rig.started);
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize() && gd.ready());
  CHECK(rig.device.gpu_objects().live_count() == 2);   // the render context and the free list
  const g::DeviceInfo info = gd.info();
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.limits.color_targets == 4 && info.limits.varyings == 0 &&
        (info.features & g::kFeatureBlendState) == 0 && (info.features & g::kFeatureMultipleTargets) != 0);
  // The end-of-tile PDS code sits in the EOT static data area (PDS heap offset 128).
  const ByteBuffer& eot = gd.eot_pds_code();
  std::vector<uint8_t> at(eot.size(), 0);
  CHECK(eot.size() != 0 && eot.size() <= kGdEotBytes && gd.read_gpu(kPdsBase + kGdEotOffset, ByteView(at.data(), at.size())));
  CHECK(memcmp(at.data(), eot.view().data(), eot.size()) == 0);
  CHECK(gd.eot_usc_offset(1) != 0 && gd.eot_usc_offset(4) > gd.eot_usc_offset(1) && gd.eot_usc_offset(5) == 0);
  CHECK(!gd.present(nullptr) && gd.failure() == GdFailure::Unsupported);
  // Addresses freed by a destroyed buffer are used again: far more create / destroy rounds than the heap's mapping records, each getting
  // the address of the first, and two live buffers never overlap.
  {
    g::IBuffer* first = gd.create_buffer(3 * 4096 + 1, g::kBufferVertex);
    CHECK(first != nullptr);
    const uint64_t address = gd.gpu_address(first);
    gd.destroy_buffer(first);
    bool reused = address != 0;
    for (uint32_t i = 0; reused && i < kGdGeneralMappings + 16; ++i) {
      g::IBuffer* b = gd.create_buffer(4096 * (1 + i % 4), g::kBufferVertex);
      reused = b != nullptr && gd.gpu_address(b) == address;
      if (b) gd.destroy_buffer(b);
    }
    CHECK(reused);
    g::IBuffer* a = gd.create_buffer(8192, g::kBufferVertex);
    g::IBuffer* b = gd.create_buffer(8192, g::kBufferVertex);
    CHECK(a && b && gd.gpu_address(a) == address && gd.gpu_address(b) >= address + 8192);
    gd.destroy_buffer(a);
    g::IBuffer* c = gd.create_buffer(4096, g::kBufferVertex);   // fits the hole a left
    CHECK(c && gd.gpu_address(c) == address);
    gd.destroy_buffer(b);
    gd.destroy_buffer(c);
  }
  gd.shutdown();
  for (uint32_t i = 0; i < 4; ++i) rig.device.poll();
  CHECK(rig.device.gpu_objects().live_count() == 0 && rig.device.gpu_objects().pending_cleanups() == 0);
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

void test_refusals() {
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  g::ImageDesc sampled;
  sampled.extent = {16, 16};
  sampled.usage = g::kImageColorAttachment | g::kImageSampled;
  CHECK(gd.create_image(sampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  g::ImageDesc stencil;
  stencil.extent = {16, 16};
  stencil.format = g::Format::D32Float;
  stencil.usage = g::kImageDepthAttachment;
  stencil.stencil = true;
  CHECK(gd.create_image(stencil) == nullptr);
  CHECK(gd.create_buffer(0, g::kBufferVertex) == nullptr && gd.create_buffer(64, g::kBufferStorage) == nullptr);
  g::ShaderModuleDesc bad;
  bad.stage = g::ShaderStage::Vertex;
  bad.tgsi = "VERT\nMOV OUT[9], IN[0]\nEND\n";
  CHECK(gd.create_shader_module(bad) == nullptr && gd.failure() == GdFailure::StateRefused);
  bad.stage = g::ShaderStage::Compute;
  CHECK(gd.create_shader_module(bad) == nullptr && gd.failure() == GdFailure::Unsupported);
  Scene scene(gd);
  CHECK(scene.pipeline != nullptr);
  g::GraphicsPipelineDesc p;
  p.vertex_shader = scene.vs;
  p.fragment_shader = scene.fs;
  p.vertex_stride = 12;
  p.attribute_count = 1;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float3, 0};
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.attributes[0].format = g::VertexFormat::Float4;
  p.vertex_stride = 16;
  p.varying_count = 1;
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.varying_count = 0;
  p.alpha_blend = true;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p.alpha_blend = false;
  p.attribute_count = 0;   // IN[0] without an attribute
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  // A program with a varying.
  g::ShaderModuleDesc vv;
  vv.stage = g::ShaderStage::Vertex;
  vv.tgsi = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nEND\n";
  p.vertex_shader = gd.create_shader_module(vv);
  p.attribute_count = 1;
  CHECK(p.vertex_shader != nullptr && gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);

  g::ImageDesc colour;
  colour.extent = {32, 32};
  g::IImage* target = gd.create_image(colour);
  CHECK(target != nullptr);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  // A pass that keeps the colour contents.
  g::RenderPassBegin keep;
  keep.color = target;
  keep.clear_color = false;
  cb->begin();
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported && gd.last_submit_failure() != 0);
  // A draw without a pipeline.
  g::RenderPassBegin clear;
  clear.color = target;
  cb->begin();
  cb->begin_render_pass(clear);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  // A pass never ended; a pass without a target of this device.
  cb->begin();
  cb->begin_render_pass(clear);
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  g::RenderPassBegin none;
  none.color = reinterpret_cast<g::IImage*>(&gd);
  cb->begin();
  cb->begin_render_pass(none);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadPass);
  CHECK(gd.jobs_submitted() == 0);
  // A recording of no pass submits nothing and succeeds.
  cb->begin();
  CHECK(cb->end() && gd.submit(cb) && gd.jobs_submitted() == 0);
  CHECK(!gd.submit(reinterpret_cast<g::ICommandBuffer*>(&gd)) && gd.failure() == GdFailure::NotRecorded);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
}

void test_draw() {
  Rig rig;
  auto& fw = rig.board.firmware;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  Scene scene(gd);
  CHECK(scene.pipeline && scene.vertices);
  g::ImageDesc colour;
  colour.extent = {64, 32};
  g::IImage* target = gd.create_image(colour);
  g::ImageDesc depth_desc;
  depth_desc.extent = {64, 32};
  depth_desc.format = g::Format::D32Float;
  depth_desc.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd.create_image(depth_desc);
  CHECK(target && depth);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = target;
  pass.depth = depth;
  pass.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
  pass.clear_depth_value = 1.0f;
  const float push[4] = {1.0f, 0.0f, 0.5f, 1.0f};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(scene.pipeline);
  cb->bind_vertex_buffer(scene.vertices, 0);
  cb->push_constants(push, sizeof(push));
  cb->draw(3, 1, 1, 0);   // vertices 1, 2, 3 (the first vertex folded into the address)
  cb->end_render_pass();
  CHECK(cb->end());
  const size_t jobs_before = fw.jobs.size();
  CHECK(gd.submit(cb));
  if (gd.failure() != GdFailure::None) printf("  failure %s at line %u: %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
  CHECK(gd.jobs_submitted() == 2 && gd.last_passes() == 1 && gd.last_draws() == 1 && fw.jobs.size() == jobs_before + 2);
  CHECK(gd.hwrt() != nullptr);

  const GdPassRecord& pr = gd.last_pass();
  const GdDrawRecord& dr = gd.last_draw();
  CHECK(pr.width == 64 && pr.height == 32 && pr.targets == 1 && pr.draws == 1);
  // The VDM stream: PPP state update (block type 0) naming the PPP block, PDS-state none (the vertex program has no uniforms), VDM state (2),
  // index list (3), terminate (6).
  const std::vector<uint32_t> vdm = read_words(gd, pr.vdm_stream, 16);
  CHECK(vdm.size() == 16);
  if (vdm.size() == 16) {
    using csb::vdmctrl::PppState0;
    CHECK(csb::get(ArrayView<const uint32_t>(vdm.data(), 1), PppState0::block_type) == 0);
    CHECK(csb::get(ArrayView<const uint32_t>(vdm.data(), 1), PppState0::word_count) == dr.ppp_words);
    CHECK((uint64_t{vdm[0] & 0xFF} << 32 | (vdm[1] & ~3u)) == dr.ppp_block);
    CHECK((vdm[2] >> 29) == 2);   // VDM_STATE0
    uint32_t i = 2;
    while (i < 16 && (vdm[i] >> 29) != 3) ++i;
    CHECK(i < 16);
    bool terminated = false;
    for (uint32_t k = i + 1; k < 16; ++k) terminated |= (vdm[k] >> 29) == 6;
    CHECK(terminated);
  }
  CHECK(dr.vs_upload_code == 0 && dr.fs_upload_code != 0 && dr.ppp_words != 0);
  // The vertex PDS program fetches vertex first + index from the buffer into IN[0]'s unified registers.
  {
    fakepvr::FakePds m;
    const uint64_t va = gd.gpu_address(scene.vertices);
    const std::vector<uint32_t> contents = read_words(gd, va, 16);
    for (uint32_t k = 0; k < contents.size(); ++k) m.memory[va + 4 * k] = contents[k];
    m.ptemps[0] = 1;   // the second vertex of the draw: buffer element 2
    m.ptemps[1] = 0;
    CHECK(run_pds(gd, m, dr.vertex_data, 32, dr.vertex_code, 32) == fakepvr::FakePds::Result::Halted ||
          run_pds(gd, m, dr.vertex_data, 32, dr.vertex_code, 32) == fakepvr::FakePds::Result::Ended);
    CHECK(m.unified[0] == fbits(0) && m.unified[1] == fbits(1) && m.unified[2] == fbits(0.25f) && m.unified[3] == fbits(1));
    CHECK(m.doutu.size() == 1);
  }
  // The fragment program's shared registers: the push constants DMAed into the common store.
  {
    fakepvr::FakePds m;
    // (the block holds the program's uniforms in its order: the push constants it reads and its literals)
    const std::vector<uint32_t> u = read_words(gd, dr.fs_uniforms, 32);
    for (uint32_t k = 0; k < u.size(); ++k) m.memory[dr.fs_uniforms + 4 * k] = u[k];
    CHECK(run_pds(gd, m, dr.fs_upload_data, 4, dr.fs_upload_code, 16) == fakepvr::FakePds::Result::Halted);
    uint32_t copied = 0, pushed = 0;
    for (uint32_t k = 0; k < u.size() && m.common[k] != 0xCDCDCDCDu; ++k) {
      copied += m.common[k] == u[k];
      pushed += u[k] == fbits(0.5f);
    }
    CHECK(copied >= 4 && pushed >= 1 && m.common[copied] == 0xCDCDCDCDu);
  }
  // The background object's upload: the clear colour into the clear program's shared registers.
  {
    fakepvr::FakePds m;
    CHECK(run_pds(gd, m, pr.background_upload_data, 16, pr.background_upload_code, 32) == fakepvr::FakePds::Result::Halted);
    CHECK(m.common[0] == fbits(0.25f) && m.common[1] == fbits(0.5f) && m.common[2] == fbits(0.75f) && m.common[3] == fbits(1.0f));
    // The linked kick program: its data at the address, the code 32 bytes on.
    fakepvr::FakePds k;
    CHECK(run_pds(gd, k, pr.background_pixel, 2, pr.background_pixel + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(k.doutu.size() == 1);
  }
  // The end-of-tile program: the code of the EOT area with this pass's data writes the target's PBE state words to the common store and ends.
  {
    RenderCore core{&rig.device.info(), rig.device.bvnc()};
    ColourTargetDesc ct;
    ct.address = gd.gpu_address(target);
    ct.width = 64;
    ct.height = 32;
    ct.stride_pixels = 64;
    ct.swizzle[0] = 2, ct.swizzle[2] = 0;
    ct.norm = ct.source_8bit = true;
    uint32_t state[2] = {};
    CHECK(pbe_state_words(core, ct, state));
    fakepvr::FakePds m;
    const ByteBuffer& code = gd.eot_pds_code();
    const std::vector<uint32_t> data = read_words(gd, pr.end_of_tile_data, 32);
    CHECK(data.size() == 32);
    for (uint32_t i = 0; i < data.size(); ++i) m.constants[i] = data[i];
    std::vector<uint32_t> words(code.size() / 4);
    memcpy(words.data(), code.view().data(), code.size());
    const auto r = m.run(words.data(), static_cast<uint32_t>(words.size()));
    CHECK(r == fakepvr::FakePds::Result::Ended && m.doutu_end);
    CHECK(m.common[0] == state[0] && m.common[1] == state[1] && m.common[2] == 0);
  }
  // The fragment job saw the depth target, the geometry job came first.
  CHECK(fw.jobs.size() >= 2 && fw.jobs[fw.jobs.size() - 2].payload.size() != 0 && fw.jobs.back().payload.size() != 0);

  // Two passes of another size in one submit (the HWRT data made again), the second with two targets.
  Scene two(gd, 2);
  CHECK(two.pipeline != nullptr);
  g::ImageDesc small;
  small.extent = {16, 16};
  small.format = g::Format::R8G8B8A8Unorm;
  g::IImage* a = gd.create_image(small);
  g::IImage* b = gd.create_image(small);
  g::RenderPassBegin p2;
  p2.color = a;
  p2.extra_colors[0] = b;
  p2.color_target_count = 2;
  const float push2[8] = {0, 0, 0, 0, 0.5f, 0.5f, 0.5f, 0.5f};
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  cb->begin_render_pass(p2);
  cb->bind_pipeline(two.pipeline);
  cb->bind_vertex_buffer(two.vertices, 0);
  cb->push_constants(push2, sizeof(push2));
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.last_passes() == 2 && gd.jobs_submitted() == 6);
  if (gd.failure() != GdFailure::None) printf("  failure %s at line %u: %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
  CHECK(gd.last_pass().targets == 2 && gd.last_pass().width == 16);
  {
    fakepvr::FakePds m;
    const std::vector<uint32_t> data = read_words(gd, gd.last_pass().end_of_tile_data, 32);
    for (uint32_t i = 0; i < data.size(); ++i) m.constants[i] = data[i];
    const ByteBuffer& code = gd.eot_pds_code();
    std::vector<uint32_t> words(code.size() / 4);
    memcpy(words.data(), code.view().data(), code.size());
    CHECK(m.run(words.data(), static_cast<uint32_t>(words.size())) == fakepvr::FakePds::Result::Ended);
    CHECK((m.common[0] & 0xFFFFFFF0u) != 0 && m.common[2] != 0 && m.common[0] != m.common[2]);   // two targets, two addresses
  }
  // Images and buffers.
  std::vector<uint32_t> pixels(256);
  for (uint32_t i = 0; i < 256; ++i) pixels[i] = 0xFF000000u | i * 0x010203u;
  CHECK(a->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  std::vector<uint32_t> back(256, 0);
  CHECK(a->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  const std::vector<uint32_t> raw = read_words(gd, gd.gpu_address(a), 1);   // R8G8B8A8 memory: red first
  CHECK(raw.size() == 1 && raw[0] == 0xFF000000u);
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  ByteView mapped = scene.vertices->map();
  CHECK(mapped.size() == 64);
  mapped[60] = 0x5A;
  scene.vertices->unmap();
  const std::vector<uint32_t> tail = read_words(gd, gd.gpu_address(scene.vertices) + 60, 1);
  CHECK(tail.size() == 1 && (tail[0] & 0xFF) == 0x5A);
  CHECK(scene.vertices->read_back() && scene.vertices->map()[60] == 0x5A);

  // A lost device: the submit fails, nothing hangs.
  fw.never_boot = true;
  CHECK(rig.device.hard_reset() == DeviceError::Lost);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::JobFailed);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
}

}  // namespace

int main() {
  test_tables();
  test_setup();
  test_refusals();
  test_draw();
  if (g_failed) {
    printf("PvrRogueGraphicsDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueGraphicsDeviceTest: all passed\n");
  return 0;
}
