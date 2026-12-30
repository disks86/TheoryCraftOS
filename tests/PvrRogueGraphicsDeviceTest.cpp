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
#include "FakePvrRogueTsp.hpp"
#include "FakePvrRogueUsc.hpp"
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
  CHECK(user_core_features(Bvnc{36, 53, 104, 796}, &f) && f.vdm_cam_size == 64 && f.vdm_degenerate_culling && f.max_multisample == 4);
  CHECK(user_core_features(Bvnc{35, 3, 408, 101}, &f) && f.max_multisample == 8 && !f.vdm_degenerate_culling);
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
  CHECK(info.kind == g::DeviceKind::Gpu && info.accelerated && info.limits.color_targets == 4 && info.limits.varyings == kGdVaryings &&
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
  // Sampled images (test_textures draws with them): one level, one sample, a colour format.
  g::ImageDesc sampled;
  sampled.extent = {16, 16};
  sampled.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* both = gd.create_image(sampled);
  CHECK(both != nullptr);
  gd.destroy_image(both);
  sampled.mip_levels = 2;   // (a linear image of several levels has no layout in the document)
  CHECK(gd.create_image(sampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  sampled.mip_levels = 1;
  sampled.samples = 4;
  CHECK(gd.create_image(sampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  sampled.samples = 1;
  sampled.format = g::Format::D32Float;
  sampled.usage = g::kImageDepthAttachment | g::kImageSampled;   // (kFeature2DepthTextures is not offered)
  CHECK(gd.create_image(sampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  sampled.format = g::Format::R8G8B8A8Unorm;
  sampled.usage = g::kImageSampled | g::kImageStorage;
  CHECK(gd.create_image(sampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  g::ImageDesc stencil;
  stencil.extent = {16, 16};
  stencil.usage = g::kImageColorAttachment;
  stencil.stencil = true;   // (a stencil plane on a colour image)
  CHECK(gd.create_image(stencil) == nullptr);
  g::ImageDesc multisampled;
  multisampled.extent = {16, 16};
  multisampled.samples = 8;   // (BXS-4-64: max_multisample 4)
  CHECK(gd.create_image(multisampled) == nullptr && gd.failure() == GdFailure::Unsupported);
  multisampled.samples = 3;
  CHECK(gd.create_image(multisampled) == nullptr && gd.failure() == GdFailure::Unsupported);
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
  g::IPipeline* three = gd.create_graphics_pipeline(p);
  CHECK(three != nullptr);
  gd.destroy_pipeline(three);
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Unorm8x2, 2};   // (any byte offset: test_unaligned_attributes draws with them)
  g::IPipeline* odd = gd.create_graphics_pipeline(p);
  CHECK(odd != nullptr);
  gd.destroy_pipeline(odd);
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Unorm8x2, 0};
  p.vertex_stride = 6;
  odd = gd.create_graphics_pipeline(p);
  CHECK(odd != nullptr);
  gd.destroy_pipeline(odd);
  p.vertex_stride = 65536;   // (past the 16-bit stride the fetch takes)
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  p.attributes[0].format = static_cast<g::VertexFormat>(53);
  p.vertex_stride = 16;
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  p.attributes[0].format = g::VertexFormat::Float4;
  p.attribute_count = 2;
  p.attributes[1] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};   // two attributes of one location
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  p.attribute_count = 1;
  p.alpha_to_coverage = true;   // (a coverage mask written by the program: ATST's state word is not in the document)
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.alpha_to_coverage = false;
  p.depth_bias_units = 1;   // (glPolygonOffset's bias without a mode: nothing is moved; test_state draws with it)
  g::IPipeline* offset = gd.create_graphics_pipeline(p);
  CHECK(offset != nullptr);
  gd.destroy_pipeline(offset);
  p.depth_bias_units = 0;
  p.depth_bias.constant = 2;
  p.depth_bias.unorm_bits = 24;
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.depth_bias.unorm_bits = 0;
  p.depth_bias.slope = __builtin_inff();
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  p.depth_bias = g::DepthBias();
  p.points.enable = true;
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.points.enable = false;
  p.vertex_stride = 16;
  p.varying_count = kGdVaryings + 1;   // (more than DeviceLimits::varyings)
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.varying_count = 0;
  p.alpha_blend = true;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
  p.alpha_blend = false;
  p.attribute_count = 0;   // IN[0] without an attribute
  CHECK(gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  // A vertex program with a varying the fragment program does not read: drawn (its output in the UVS, no iteration); a fragment input no
  // vertex output writes: refused; interpolation words (kFeature3InterpolationModes, not offered): refused with the module.
  g::ShaderModuleDesc vv;
  vv.stage = g::ShaderStage::Vertex;
  vv.tgsi = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nEND\n";
  p.vertex_shader = gd.create_shader_module(vv);
  p.attribute_count = 1;
  g::IPipeline* unread = p.vertex_shader ? gd.create_graphics_pipeline(p) : nullptr;
  CHECK(unread != nullptr);
  gd.destroy_pipeline(unread);
  g::ShaderModuleDesc fv;
  fv.stage = g::ShaderStage::Fragment;
  fv.tgsi = "FRAG\nDCL IN[0], GENERIC[3], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  p.fragment_shader = gd.create_shader_module(fv);
  CHECK(p.fragment_shader != nullptr && gd.create_graphics_pipeline(p) == nullptr && gd.failure() == GdFailure::StateRefused);
  fv.interpolation[0] = g::interpolation_word(g::kInterpolateNoPerspective, g::kAtCentre);
  CHECK(gd.create_shader_module(fv) == nullptr && gd.failure() == GdFailure::Unsupported);
  fv.interpolation[0] = g::interpolation_word(g::kInterpolatePerspective, g::kAtCentroid);
  CHECK(gd.create_shader_module(fv) == nullptr && gd.failure() == GdFailure::Unsupported);
  p.fragment_shader = scene.fs;

  g::ImageDesc colour;
  colour.extent = {32, 32};
  g::IImage* target = gd.create_image(colour);
  CHECK(target != nullptr);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  // A multisampled pass that keeps the colour contents (its memory holds one value a pixel, not the samples).
  g::ImageDesc ms_desc = colour;
  ms_desc.samples = 4;
  g::IImage* ms = gd.create_image(ms_desc);
  CHECK(ms != nullptr && (gd.sample_counts() & (1u << 4)) != 0);
  g::RenderPassBegin keep;
  keep.color = ms;
  keep.clear_color = false;
  cb->begin();
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported && gd.last_submit_failure() != 0);
  keep.color = target;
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
  // A single-sample pass that keeps them is taken (test_load_contents runs it).
  cb->begin();
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.jobs_submitted() == 2);
  gd.destroy_image(ms);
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


// The words a draw's PPP state carries, decoded.
uint32_t field(uint32_t word, const csb::Field& f) { return static_cast<uint32_t>(csb::get(ArrayView<const uint32_t>(&word, 1), f)); }

// Vertex formats, topologies, fill modes, depth feedback, stencil and depth bias as the draws encode them.
void test_state() {
  namespace ta = csb::ta;
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  const g::DeviceInfo info = gd.info();
  CHECK((info.features & g::kFeatureVertexFormats) && (info.features & g::kFeatureLines) && (info.features & g::kFeatureOcclusionQueries) &&
        (info.features2 & g::kFeature2RasterizerState) && (info.features3 & g::kFeature3PolygonModes) && info.limits.stencil &&
        info.limits.depth_bias && (info.features & g::kFeatureMultisample) != 0 && (info.features & g::kFeatureCompute) == 0);
  Scene scene(gd);
  // A buffer of vertices of 20 bytes: a Float4 position, then four unsigned bytes read as Unorm8x4 by a second input.
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nADD OUT[0], IN[0], IN[1]\nEND\n";
  g::IShaderModule* vs = gd.create_shader_module(v);
  g::ShaderModuleDesc f;
  f.stage = g::ShaderStage::Fragment;
  f.tgsi = "FRAG\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nMOV OUT[1], CONST[0]\nEND\n";
  g::IShaderModule* depth_fs = gd.create_shader_module(f);
  CHECK(vs && depth_fs);
  if (depth_fs == nullptr) printf("  %s\n", gd.last_shader_message());
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = scene.fs;
  p.vertex_stride = 20;
  p.attribute_count = 2;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Unorm8x4, 16};
  p.cull_mode = g::CullMode::None;
  p.depth_test = p.depth_write = true;
  // Stencil: front Equal / Replace, back (separate) Always / Invert; and a depth bias.
  p.stencil.enable = true;
  p.stencil.compare = g::CompareOp::Equal;
  p.stencil.pass_op = g::StencilOp::Replace;
  p.stencil.fail_op = g::StencilOp::IncrementClamp;
  p.stencil.depth_fail_op = g::StencilOp::DecrementWrap;
  p.stencil.compare_mask = 0x0F;
  p.stencil.write_mask = 0xF0;
  p.stencil.reference = 0x5A;
  p.separate_back_stencil = true;
  p.back_stencil.compare = g::CompareOp::Always;
  p.back_stencil.pass_op = g::StencilOp::Invert;
  p.back_stencil.reference = 0x33;
  p.depth_bias.constant = 4.0f;
  p.depth_bias.slope = 1.5f;
  p.depth_bias.clamp = 0.25f;
  g::IPipeline* stencilled = gd.create_graphics_pipeline(p);
  CHECK(stencilled != nullptr);
  if (stencilled == nullptr) printf("  %s %s\n", gd_failure_name(gd.failure()), gd.last_shader_message());
  p.cull_mode = g::CullMode::Back;
  g::IPipeline* culled = gd.create_graphics_pipeline(p);
  p.cull_mode = g::CullMode::None;
  p.stencil = g::StencilState();
  p.separate_back_stencil = false;
  p.depth_bias = g::DepthBias();
  p.fill_mode = g::FillMode::Wireframe;
  g::IPipeline* wire = gd.create_graphics_pipeline(p);
  p.fill_mode = g::FillMode::Point;
  g::IPipeline* dots = gd.create_graphics_pipeline(p);
  p.fill_mode = g::FillMode::Solid;
  p.fragment_shader = depth_fs;
  g::IPipeline* feedback = gd.create_graphics_pipeline(p);
  CHECK(culled && wire && dots && feedback);
  if (feedback == nullptr) printf("  %s %s\n", gd_failure_name(gd.failure()), gd.last_shader_message());

  g::IBuffer* vertices = gd.create_buffer(60, g::kBufferVertex);
  CHECK(vertices != nullptr);
  g::ImageDesc colour;
  colour.extent = {32, 32};
  g::IImage* target = gd.create_image(colour);
  g::ImageDesc ds;
  ds.extent = {32, 32};
  ds.format = g::Format::D32Float;
  ds.usage = g::kImageDepthAttachment;
  ds.stencil = true;
  g::IImage* depth = gd.create_image(ds);
  CHECK(target && depth);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = target;
  pass.depth = depth;
  pass.clear_stencil = false;   // (the stencil loaded)
  const float push[4] = {1, 1, 1, 1};
  auto submit = [&](g::IPipeline* pipeline, g::PrimitiveTopology topology, uint32_t count) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vertices, 0);
    cb->push_constants(push, sizeof(push));
    cb->set_primitive_topology(topology);
    cb->draw(count);
    cb->end_render_pass();
    const bool ok = cb->end() && gd.submit(cb);
    if (!ok) printf("  failure %s at line %u: %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
    return ok;
  };
  // Two-sided stencil with a counter-clockwise front: the hardware's front state (clockwise faces) is the API's back one.
  CHECK(submit(stencilled, g::PrimitiveTopology::TriangleList, 3));
  {
    const GdDrawRecord& dr = gd.last_draw();
    const PppState& st = dr.ppp;
    CHECK(dr.topology == csb::vdmctrl::PrimitiveTopology::kTriList && dr.fetch_dwords[0] == 4 && dr.fetch_dwords[1] == 1);
    CHECK(st.ispctl_present && field(st.ispctl, ta::StateIspctl::two_sided) == 1 && field(st.ispctl, ta::StateIspctl::bpres) == 1 &&
          field(st.ispctl, ta::StateIspctl::dbenable) == 1 && field(st.ispctl, ta::StateIspctl::vistest) == 0);
    CHECK(st.ispa_front_present && st.ispa_back_present && st.ispb_front_present && st.ispb_back_present);
    CHECK(field(st.ispa_front, ta::StateIspa::sref) == 0x33 && field(st.ispa_back, ta::StateIspa::sref) == 0x5A);
    CHECK(field(st.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kTriangle) &&
          field(st.ispa_front, ta::StateIspa::pointlinewidth) == kGdLineWidthOnePixel &&
          field(st.ispa_front, ta::StateIspa::dcmpmode) == static_cast<uint32_t>(ta::Cmpmode::kLessOrEqual));
    CHECK(field(st.ispb_back, ta::StateIspb::scmpmode) == static_cast<uint32_t>(ta::Cmpmode::kEqual) &&
          field(st.ispb_back, ta::StateIspb::sop1) == static_cast<uint32_t>(ta::IspbStencilop::kIncrementSaturate) &&
          field(st.ispb_back, ta::StateIspb::sop2) == static_cast<uint32_t>(ta::IspbStencilop::kDecrement) &&
          field(st.ispb_back, ta::StateIspb::sop3) == static_cast<uint32_t>(ta::IspbStencilop::kReplace) &&
          field(st.ispb_back, ta::StateIspb::scmpmask) == 0x0F && field(st.ispb_back, ta::StateIspb::swmask) == 0xF0);
    CHECK(field(st.ispb_front, ta::StateIspb::scmpmode) == static_cast<uint32_t>(ta::Cmpmode::kAlways) &&
          field(st.ispb_front, ta::StateIspb::sop3) == static_cast<uint32_t>(ta::IspbStencilop::kInvert));
    CHECK(field(st.output_select, ta::OutputSel::psprite_size_pres) == 1 && field(st.output_select, ta::OutputSel::vtxsize) == 5);
    // The depth-bias entry the draw names.
    const GdPassRecord& pr = gd.last_pass();
    CHECK(st.depth_bias_index == 1 && pr.depth_bias_entries == 2 && pr.depth_bias_table != 0);
    const std::vector<uint32_t> table = read_words(gd, pr.depth_bias_table, 6);
    CHECK(table.size() == 6 && table[0] == 0 && table[1] == 0 && table[2] == 0 && table[3] == fbits(4.0f) && table[4] == fbits(1.5f) && table[5] == fbits(0.25f));
    CHECK((pr.job_flags & job_flags::kFragStencilBuffer) != 0 && (pr.job_flags & job_flags::kFragDepthBuffer) != 0 &&
          (pr.job_flags & job_flags::kFragGetVisResults) == 0 && pr.occlusion_results == 0);
    // The vertex PDS program fetches one dword for the bytes (at offset 16 of the element) into IN[1].
    fakepvr::FakePds m;
    const uint64_t va = gd.gpu_address(vertices);
    for (uint32_t k = 0; k < 15; ++k) m.memory[va + 4 * k] = 0x01000000u * k + k;
    m.ptemps[0] = 1;
    m.ptemps[1] = 0;
    const auto r = run_pds(gd, m, dr.vertex_data, 32, dr.vertex_code, 32);
    CHECK(r == fakepvr::FakePds::Result::Halted || r == fakepvr::FakePds::Result::Ended);
    CHECK(m.unified[0] == 0x01000000u * 5 + 5 && m.unified[3] == 0x01000000u * 8 + 8 && m.unified[4] == 0x01000000u * 9 + 9);
  }
  // Culled back faces: one face, the API's front state.
  CHECK(culled && submit(culled, g::PrimitiveTopology::TriangleList, 3));
  {
    const PppState& st = gd.last_draw().ppp;
    CHECK(!st.ispa_back_present && !st.ispb_back_present && st.ispb_front_present && field(st.ispctl, ta::StateIspctl::two_sided) == 0);
    CHECK(field(st.ispa_front, ta::StateIspa::sref) == 0x5A && field(st.ispb_front, ta::StateIspb::scmpmode) == static_cast<uint32_t>(ta::Cmpmode::kEqual));
  }
  // Lines are front faces, never biased.
  CHECK(submit(stencilled, g::PrimitiveTopology::LineList, 2));
  {
    const GdDrawRecord& dr = gd.last_draw();
    CHECK(dr.topology == csb::vdmctrl::PrimitiveTopology::kLineList && !dr.ppp.ispa_back_present &&
          field(dr.ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kLine) &&
          field(dr.ppp.ispa_front, ta::StateIspa::sref) == 0x5A && field(dr.ppp.ispctl, ta::StateIspctl::dbenable) == 0 && dr.ppp.depth_bias_index == 0);
  }
  CHECK(submit(scene.pipeline, g::PrimitiveTopology::PointList, 3));
  {
    const GdDrawRecord& dr = gd.last_draw();
    CHECK(dr.topology == csb::vdmctrl::PrimitiveTopology::kPointList &&
          field(dr.ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kSprite01uv) && !dr.ppp.ispb_front_present &&
          field(dr.ppp.ispctl, ta::StateIspctl::bpres) == 0);
  }
  CHECK(submit(wire, g::PrimitiveTopology::TriangleList, 3) &&
        field(gd.last_draw().ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kLineFilledTriangle));
  CHECK(submit(dots, g::PrimitiveTopology::TriangleList, 3) &&
        field(gd.last_draw().ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kPointFilledTriangle));
  CHECK(submit(feedback, g::PrimitiveTopology::TriangleList, 3) &&
        field(gd.last_draw().ppp.ispa_front, ta::StateIspa::passtype) == static_cast<uint32_t>(ta::Passtype::kDepthFeedback));
  // glPolygonOffset (DeviceLimits::depth_bias): {units, slope, 0} for the triangles of the fill modes named, nothing for the other modes
  // and for line and point primitives.
  {
    g::GraphicsPipelineDesc o = p;
    o.fragment_shader = scene.fs;
    o.depth_bias_units = 2.0f;
    o.depth_bias_slope = -0.75f;
    auto offset = [&](uint8_t modes, g::FillMode fill) {
      o.depth_bias_modes = modes;
      o.fill_mode = fill;
      return gd.create_graphics_pipeline(o);
    };
    auto biased_with = [&](g::IPipeline* pipeline, g::PrimitiveTopology topology, uint32_t count) {
      if (pipeline == nullptr || !submit(pipeline, topology, count)) return -1;
      const GdDrawRecord& dr = gd.last_draw();
      const GdPassRecord& pr = gd.last_pass();
      if (field(dr.ppp.ispctl, ta::StateIspctl::dbenable) == 0) return dr.ppp.depth_bias_index == 0 && pr.depth_bias_entries == 1 ? 0 : -2;   // (entry 0 only)
      const std::vector<uint32_t> table = read_words(gd, pr.depth_bias_table, 6);
      const bool entry = dr.ppp.depth_bias_index == 1 && pr.depth_bias_entries == 2 && table.size() == 6 && table[0] == 0 && table[1] == 0 &&
                         table[2] == 0 && table[3] == fbits(2.0f) && table[4] == fbits(-0.75f) && table[5] == 0;
      return entry ? 1 : -3;
    };
    g::IPipeline* fill = offset(1, g::FillMode::Solid);
    g::IPipeline* fill_wire = offset(1, g::FillMode::Wireframe);   // (GL_POLYGON_OFFSET_FILL only: a wireframe pipeline is not moved)
    g::IPipeline* line_wire = offset(2, g::FillMode::Wireframe);
    g::IPipeline* point_dots = offset(4, g::FillMode::Point);
    g::IPipeline* all_dots = offset(7, g::FillMode::Point);
    g::IPipeline* line_solid = offset(2, g::FillMode::Solid);
    CHECK(fill && fill_wire && line_wire && point_dots && all_dots && line_solid);
    CHECK(biased_with(fill, g::PrimitiveTopology::TriangleList, 3) == 1);
    CHECK(biased_with(fill, g::PrimitiveTopology::LineList, 2) == 0 && biased_with(fill, g::PrimitiveTopology::PointList, 3) == 0);
    CHECK(biased_with(fill_wire, g::PrimitiveTopology::TriangleList, 3) == 0);
    CHECK(biased_with(line_wire, g::PrimitiveTopology::TriangleList, 3) == 1 &&
          field(gd.last_draw().ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kLineFilledTriangle));
    CHECK(biased_with(point_dots, g::PrimitiveTopology::TriangleList, 3) == 1 &&
          field(gd.last_draw().ppp.ispa_front, ta::StateIspa::objtype) == static_cast<uint32_t>(ta::Objtype::kPointFilledTriangle));
    CHECK(biased_with(all_dots, g::PrimitiveTopology::TriangleList, 3) == 1 && biased_with(all_dots, g::PrimitiveTopology::PointList, 3) == 0);
    CHECK(biased_with(line_solid, g::PrimitiveTopology::TriangleList, 3) == 0);
    // Units and slope both 0 move nothing; a DepthBias that is enabled takes precedence (its entry, its rule for point fills).
    o.depth_bias_units = o.depth_bias_slope = 0;
    g::IPipeline* none = offset(7, g::FillMode::Solid);
    CHECK(biased_with(none, g::PrimitiveTopology::TriangleList, 3) == 0);
    o.depth_bias.constant = 2.0f;
    o.depth_bias.slope = -0.75f;
    o.depth_bias_units = 9.0f;
    g::IPipeline* both = offset(7, g::FillMode::Point);
    CHECK(biased_with(both, g::PrimitiveTopology::TriangleList, 3) == 0);   // (Direct3D's bias leaves point fills alone)
    o.fill_mode = g::FillMode::Solid;
    gd.destroy_pipeline(both);
    both = gd.create_graphics_pipeline(o);
    CHECK(biased_with(both, g::PrimitiveTopology::TriangleList, 3) == 1);
    o.depth_bias = g::DepthBias();
    // Refused: a mode bit past point, a units or slope that is not finite.
    o.depth_bias_units = 1.0f;
    CHECK(offset(8, g::FillMode::Solid) == nullptr && gd.failure() == GdFailure::StateRefused);
    o.depth_bias_units = __builtin_inff();
    CHECK(offset(1, g::FillMode::Solid) == nullptr && gd.failure() == GdFailure::StateRefused);
    o.depth_bias_units = 1.0f;
    o.depth_bias_slope = __builtin_nanf("");
    CHECK(offset(1, g::FillMode::Solid) == nullptr && gd.failure() == GdFailure::StateRefused);
    for (g::IPipeline* q : {fill, fill_wire, line_wire, point_dots, all_dots, line_solid, none, both})
      if (q != nullptr) gd.destroy_pipeline(q);
  }
  // A vertex buffer bound at an offset that is not a multiple of 4: the fetch starts at that byte (test_unaligned_attributes); a draw past
  // the buffer's end (three bytes short of the last Unorm8x4).
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(stencilled);
  cb->bind_vertex_buffer(vertices, 2);
  cb->draw(1);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  CHECK(!submit(stencilled, g::PrimitiveTopology::TriangleList, 4) && gd.failure() == GdFailure::BadDraw);
  CHECK(!submit(stencilled, g::PrimitiveTopology::PatchList, 3) && gd.failure() == GdFailure::Unsupported);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
}

// Occlusion queries: a visibility register per run of draws with the same open queries, the counters added into each query open for them.
void test_queries() {
  namespace ta = csb::ta;
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  Scene scene(gd);
  g::ImageDesc colour;
  colour.extent = {32, 32};
  g::IImage* target = gd.create_image(colour);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = target;
  cb->begin();
  cb->begin_occlusion_query(7);   // (begun outside the pass)
  cb->begin_render_pass(pass);
  cb->bind_pipeline(scene.pipeline);
  cb->bind_vertex_buffer(scene.vertices, 0);
  cb->draw(3);                    // register 0: {7}
  cb->draw(3);                    // register 0 again
  cb->begin_occlusion_query(9);
  cb->draw(3);                    // register 1: {7, 9}
  cb->end_occlusion_query();      // (ends 9, the most recent)
  cb->draw(3);                    // register 2: {7}
  cb->end_query(7);
  cb->draw(3);                    // not counted
  cb->begin_occlusion_query(200);
  cb->end_occlusion_query();      // (nothing drawn: 0)
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit_start(cb));
  if (gd.failure() != GdFailure::None) printf("  failure %s at line %u\n", gd_failure_name(gd.failure()), gd.last_submit_failure());
  const GdPassRecord pr = gd.last_pass();
  CHECK(pr.visibility_registers == 3 && pr.occlusion_results >= kHeaps[static_cast<uint32_t>(HeapId::VisTest)].base &&
        pr.occlusion_results % 16 == 0 && (pr.job_flags & job_flags::kFragGetVisResults) != 0);
  CHECK(field(gd.last_draw().ppp.ispctl, ta::StateIspctl::vistest) == 0);
  // The counters start at zero; the ISP's counts are played here.
  const std::vector<uint32_t> zero = read_words(gd, pr.occlusion_results, 3);
  CHECK(zero.size() == 3 && zero[0] == 0 && zero[1] == 0 && zero[2] == 0);
  const uint32_t counts[3] = {100, 20, 3};
  CHECK(gd.write_gpu(pr.occlusion_results, ConstByteView(reinterpret_cast<const uint8_t*>(counts), sizeof(counts))));
  uint64_t value = 0;
  CHECK(!cb->occlusion_result(7, &value));   // (not yet: the submit is not finished)
  CHECK(gd.submit_finish(cb));
  CHECK(cb->occlusion_result(7, &value) && value == 123);
  CHECK(cb->occlusion_result(9, &value) && value == 20);
  CHECK(cb->occlusion_result(200, &value) && value == 0);
  CHECK(!cb->occlusion_result(8, &value));
  // The visreg each draw named, from a second submit (one draw for each register).
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(scene.pipeline);
  cb->bind_vertex_buffer(scene.vertices, 0);
  cb->begin_occlusion_query(1);
  cb->begin_occlusion_query(2);
  cb->end_query(1);
  cb->draw(3);
  cb->end_occlusion_query();
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  CHECK(field(gd.last_draw().ppp.ispctl, ta::StateIspctl::vistest) == 1 && field(gd.last_draw().ppp.ispctl, ta::StateIspctl::visreg) == 0);
  CHECK(cb->occlusion_result(1, &value) && value == 0 && cb->occlusion_result(2, &value) && value == 0);
  // Queries without a pass: results 0 at once. Refused: a query never ended, a slot begun twice, another kind.
  cb->begin();
  cb->begin_occlusion_query(5);
  cb->end_occlusion_query();
  CHECK(cb->end() && gd.submit(cb) && cb->occlusion_result(5, &value) && value == 0);
  cb->begin();
  cb->begin_occlusion_query(5);
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_occlusion_query(5);
  cb->end_occlusion_query();
  cb->begin_occlusion_query(5);
  cb->end_occlusion_query();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  cb->begin();
  cb->begin_query(5, g::QueryKind::PsInvocations);
  cb->end_query(5);
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
}

// Attributes at byte offsets and strides that are not multiples of 4, from a buffer bound at an odd offset: the vertex PDS program fetches
// the format's dwords from the element's byte address, the last element of a page-sized buffer included (its fetch reads past the buffer
// into the mapping's slack).
void test_unaligned_attributes() {
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  Scene scene(gd);
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nADD OUT[0], IN[0], IN[1]\nEND\n";
  g::IShaderModule* vs = gd.create_shader_module(v);
  CHECK(vs != nullptr);
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = scene.fs;
  p.vertex_stride = 15;   // a Float3 at byte 1 and a Unorm8x2 at byte 13 of every element
  p.attribute_count = 2;
  p.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float3, 1};
  p.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Unorm8x2, 13};
  p.cull_mode = g::CullMode::None;
  g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
  CHECK(pipeline != nullptr);
  if (pipeline == nullptr) printf("  %s %s\n", gd_failure_name(gd.failure()), gd.last_shader_message());
  constexpr uint32_t kBytes = 4096;   // bound at offset 1: element 272 ends at the buffer's last byte
  g::IBuffer* vertices = gd.create_buffer(kBytes, g::kBufferVertex);
  CHECK(vertices != nullptr);
  if (pipeline == nullptr || vertices == nullptr) return;
  std::vector<uint8_t> bytes(kBytes);
  for (uint32_t i = 0; i < kBytes; ++i) bytes[i] = static_cast<uint8_t>(i * 7 + 3 + (i >> 8));
  CHECK(vertices->write(0, ConstByteView(bytes.data(), bytes.size()), true));
  const uint64_t va = gd.gpu_address(vertices);
  // The mapping covers the 3 bytes after the buffer (zero), which the last element's Unorm8x2 fetch reads.
  CHECK(read_words(gd, va + kBytes, 1).size() == 1);
  g::ImageDesc colour;
  colour.extent = {32, 32};
  g::IImage* target = gd.create_image(colour);
  CHECK(target != nullptr);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = target;
  const float push[4] = {1, 1, 1, 1};
  auto submit = [&](uint32_t first) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vertices, 1);
    cb->push_constants(push, sizeof(push));
    cb->draw(3, first);
    cb->end_render_pass();
    return cb->end() && gd.submit(cb);
  };
  CHECK(submit(270));
  const GdDrawRecord dr = gd.last_draw();
  CHECK(dr.fetch_dwords[0] == 3 && dr.fetch_dwords[1] == 1);
  const std::vector<uint32_t> contents = read_words(gd, va, kBytes / 4 + 1);
  CHECK(contents.size() == kBytes / 4 + 1);
  auto byte_at = [&](uint64_t offset) -> uint32_t { return offset < kBytes ? bytes[offset] : 0u; };
  auto dword_at = [&](uint64_t offset) { return byte_at(offset) | byte_at(offset + 1) << 8 | byte_at(offset + 2) << 16 | byte_at(offset + 3) << 24; };
  for (uint32_t index = 0; index < 3; ++index) {
    fakepvr::FakePds m;
    for (uint32_t k = 0; k < contents.size(); ++k) m.memory[va + 4 * k] = contents[k];
    m.ptemps[0] = index;
    m.ptemps[1] = 0;
    const auto r = run_pds(gd, m, dr.vertex_data, 32, dr.vertex_code, 32);
    CHECK(r == fakepvr::FakePds::Result::Halted || r == fakepvr::FakePds::Result::Ended);
    const uint64_t element = 1 + 15ull * (270 + index);
    CHECK(m.unified[0] == dword_at(element + 1) && m.unified[1] == dword_at(element + 5) && m.unified[2] == dword_at(element + 9));
    CHECK(m.unified[4] == dword_at(element + 13));
  }
  CHECK(dword_at(1 + 15ull * 272 + 13) >> 16 == 0);   // (the last fetch: the buffer's two last bytes, then the slack's zeros)
  // One element further runs past the buffer: refused.
  CHECK(!submit(271) && gd.failure() == GdFailure::BadDraw);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
}

}  // namespace


// Multisampling: images of 2 and 4 samples, the pass's HWRT data set, ISP_AA, the PBE's downscale, the per-sample kicks, prim_msaa; resolve_image
// and copy_image in their place among the commands; the refusals.
void test_multisample() {
  namespace ta = csb::ta;
  using FragCmd = fwif::RogueFwifCmdFrag;
  using FragRegs = fwif::RogueFwifFragRegs;
  constexpr uint32_t kF = FragCmd::regs.offset;
  auto get32 = [](const std::vector<uint8_t>& d, uint32_t at) {
    uint32_t v = 0;
    if (at + 4 <= d.size()) memcpy(&v, d.data() + at, 4);
    return v;
  };
  auto get64 = [](const std::vector<uint8_t>& d, uint32_t at) {
    uint64_t v = 0;
    if (at + 8 <= d.size()) memcpy(&v, d.data() + at, 8);
    return v;
  };
  Rig rig;
  auto& fw = rig.board.firmware;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  const g::DeviceInfo info = gd.info();
  // BXS-4-64: max_multisample 4.
  CHECK((info.features & g::kFeatureMultisample) != 0 && info.sample_counts == (1u << 1 | 1u << 2 | 1u << 4) && gd.sample_counts() == info.sample_counts);
  CHECK((info.features & g::kFeatureDepthResolve) == 0 && (info.features & g::kFeatureResolveModes) == 0);
  Scene scene(gd);
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = scene.vs;
  pd.fragment_shader = scene.fs;
  pd.vertex_stride = 16;
  pd.attribute_count = 1;
  pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  pd.cull_mode = g::CullMode::None;
  pd.multisample = true;
  g::IPipeline* msaa = gd.create_graphics_pipeline(pd);
  CHECK(msaa != nullptr);
  g::ImageDesc ms;
  ms.extent = {32, 16};
  ms.samples = 4;
  g::IImage* colour = gd.create_image(ms);
  g::ImageDesc msd = ms;
  msd.format = g::Format::D32Float;
  msd.usage = g::kImageDepthAttachment;
  msd.stencil = true;
  g::IImage* depth = gd.create_image(msd);
  g::ImageDesc one;
  one.extent = {32, 16};
  g::IImage* resolved = gd.create_image(one);
  g::IImage* other = gd.create_image(one);
  CHECK(colour && depth && resolved && other);
  // Not read or written by pixels.
  std::vector<uint32_t> px(32 * 16, 0);
  CHECK(!colour->read_pixels(ArrayView<uint32_t>(px.data(), px.size())) && !colour->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
  CHECK(!resolved->copies_from(*colour) && resolved->copies_from(*other) && !resolved->copies_from(*resolved) && !resolved->copies_from(*depth));

  // What the PBE leaves in the multisampled image's memory at the end of the tiles (the averages): played here, as the model has no PBE.
  std::vector<uint32_t> averaged(32 * 16);
  for (uint32_t i = 0; i < averaged.size(); ++i) averaged[i] = 0x80000000u | i * 0x00010203u;
  CHECK(gd.write_gpu(gd.gpu_address(colour), ConstByteView(reinterpret_cast<const uint8_t*>(averaged.data()), averaged.size() * 4)));

  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.depth = depth;
  const size_t jobs_before = fw.jobs.size();
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(msaa);
  cb->bind_vertex_buffer(scene.vertices, 0);
  cb->draw(3);
  cb->end_render_pass();
  cb->resolve_image(resolved, colour);
  CHECK(cb->end() && gd.submit(cb));
  if (gd.failure() != GdFailure::None) printf("  failure %s at line %u: %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
  CHECK(gd.last_passes() == 1 && gd.last_copies() == 1 && gd.last_pass().samples == 4 && fw.jobs.size() == jobs_before + 2);
  // The HWRT data set of 4 samples: TE_AA and the sample positions of the 4-sample set.
  CHECK(gd.hwrt() != nullptr && gd.hwrt()->layout().multi_sample_ctl != 0);
  {
    HwrtLayoutArgs la{32, 16, 4, 1};
    HwrtLayout expected;
    CHECK(hwrt_layout(rig.device.info(), la, &expected) && gd.hwrt()->layout().teaa == expected.teaa &&
          gd.hwrt()->layout().multi_sample_ctl == expected.multi_sample_ctl);
  }
  // The fragment command: ISP_AA 4X; the PBE register word 0 with downscale; the depth neither loaded nor stored.
  if (fw.jobs.size() >= 2) {
    const std::vector<uint8_t>& frag = fw.jobs.back().payload;
    CHECK(get32(frag, kF + FragRegs::isp_aa.offset) == static_cast<uint32_t>(csb::cr::IspAaModeType::kAa4x));
    const uint64_t w0 = get64(frag, kF + FragRegs::pbe_word.offset);
    CHECK((w0 >> 56 & 1) == 1);
    uint32_t zls[2] = {get32(frag, kF + FragRegs::isp_zlsctl.offset), get32(frag, kF + FragRegs::isp_zlsctl.offset + 4)};
    const ArrayView<const uint32_t> zv(zls, 2);
    CHECK(csb::get(zv, csb::cr::IspZlsctl::zstoreen) == 0 && csb::get(zv, csb::cr::IspZlsctl::zloaden) == 0 &&
          csb::get(zv, csb::cr::IspZlsctl::sstoreen) == 0 && csb::get(zv, csb::cr::IspZlsctl::sloaden) == 0);
  }
  // The draw's PPP_CTRL: a multisampled triangle (prim_msaa clear); its kick and the background's per sample (DOUTU sample_rate FULL).
  CHECK(field(gd.last_draw().ppp.ppp_ctrl, ta::StatePppCtrl::prim_msaa) == 0);
  {
    fakepvr::FakePds k;
    CHECK(run_pds(gd, k, gd.last_draw().pixel_program, 2, gd.last_draw().pixel_program + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(k.doutu.size() == 1 && k.doutu.size() == 1 && (k.doutu[0] >> 33 & 3) == static_cast<uint32_t>(pds_isa::DoutuSampleRate::kFull));
    fakepvr::FakePds b;
    const uint64_t bg = gd.last_pass().background_pixel;
    CHECK(run_pds(gd, b, bg, 2, bg + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(b.doutu.size() == 1 && (b.doutu[0] >> 33 & 3) == static_cast<uint32_t>(pds_isa::DoutuSampleRate::kFull));
  }
  // The resolve copied the averages into the single-sample image.
  std::vector<uint32_t> back(32 * 16, 0);
  CHECK(resolved->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == averaged);

  // Lines, points and the triangles of a pipeline without multisample cover pixels by their centres.
  auto ppp_ctrl_of = [&](const g::IPipeline* pipeline, g::PrimitiveTopology topology, uint32_t count) -> uint32_t {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(scene.vertices, 0);
    cb->set_primitive_topology(topology);
    cb->draw(count);
    cb->end_render_pass();
    if (!cb->end() || !gd.submit(cb)) return 0xFFFFFFFFu;
    return field(gd.last_draw().ppp.ppp_ctrl, ta::StatePppCtrl::prim_msaa);
  };
  CHECK(ppp_ctrl_of(msaa, g::PrimitiveTopology::LineList, 2) == 1 && ppp_ctrl_of(msaa, g::PrimitiveTopology::PointList, 3) == 1);
  pd.multisample = false;
  g::IPipeline* aliased = gd.create_graphics_pipeline(pd);
  CHECK(aliased && ppp_ctrl_of(aliased, g::PrimitiveTopology::TriangleList, 3) == 1);
  // ... and on a pass of one sample nothing is marked, the kicks are per pixel and ISP_AA is none.
  g::RenderPassBegin single;
  single.color = other;
  cb->begin();
  cb->begin_render_pass(single);
  cb->bind_pipeline(aliased);
  cb->bind_vertex_buffer(scene.vertices, 0);
  cb->set_primitive_topology(g::PrimitiveTopology::LineList);
  cb->draw(2);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.last_pass().samples == 1 && field(gd.last_draw().ppp.ppp_ctrl, ta::StatePppCtrl::prim_msaa) == 0);
  if (!fw.jobs.empty()) CHECK(get32(fw.jobs.back().payload, kF + FragRegs::isp_aa.offset) == 0 && (get64(fw.jobs.back().payload, kF + FragRegs::pbe_word.offset) >> 56 & 1) == 0);
  {
    fakepvr::FakePds k;
    CHECK(run_pds(gd, k, gd.last_draw().pixel_program, 2, gd.last_draw().pixel_program + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(k.doutu.size() == 1 && (k.doutu[0] >> 33 & 3) == static_cast<uint32_t>(pds_isa::DoutuSampleRate::kInstance));
  }
  CHECK(gd.hwrt() != nullptr && gd.hwrt()->layout().teaa == 0);   // (made again for one sample)

  // copy_image: a region between two single-sample images, after the pass that cleared the source; then a pass into the destination goes over it.
  std::vector<uint32_t> src(32 * 16), dst(32 * 16, 0x11111111u);
  for (uint32_t i = 0; i < src.size(); ++i) src[i] = 0xFF000000u | (i * 2654435761u >> 8);
  CHECK(other->write_pixels(ArrayView<const uint32_t>(src.data(), src.size())) && resolved->write_pixels(ArrayView<const uint32_t>(dst.data(), dst.size())));
  cb->begin();
  cb->copy_image(resolved, 0, 0, 3, 2, other, 0, 0, g::Rect2D{5, 1, 10, 7});
  cb->copy_image(resolved, 0, 0, 0, 15, other, 0, 0, g::Rect2D{0, 0, 32, 1});   // (a whole row into the last one)
  cb->copy_image(resolved, 0, 0, 0, 0, other, 0, 0, g::Rect2D{0, 0, 0, 4});     // (empty: nothing)
  CHECK(cb->end() && gd.submit(cb) && gd.last_copies() == 2 && gd.last_passes() == 0);
  CHECK(resolved->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  bool copied = true;
  for (uint32_t yy = 0; yy < 16; ++yy)
    for (uint32_t xx = 0; xx < 32; ++xx) {
      uint32_t want = dst[yy * 32 + xx];
      if (xx >= 3 && xx < 13 && yy >= 2 && yy < 9) want = src[(yy - 2 + 1) * 32 + (xx - 3 + 5)];
      if (yy == 15) want = src[xx];
      copied &= back[yy * 32 + xx] == want;
    }
  CHECK(copied);
  // A copy and a resolve between passes in one submit: each waits for the jobs before it.
  const uint64_t jobs = gd.jobs_submitted();
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  cb->resolve_image(resolved, colour);
  cb->copy_image(other, 0, 0, 0, 0, resolved, 0, 0, g::Rect2D{0, 0, 32, 16});
  cb->begin_render_pass(single);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb) && gd.last_passes() == 2 && gd.last_copies() == 2 && gd.jobs_submitted() == jobs + 4);

  // Refusals.
  auto refused = [&](GdFailure why) { return cb->end() && !gd.submit(cb) && gd.failure() == why; };
  cb->begin();
  cb->resolve_image(resolved, colour, g::ResolveMode::Max);   // (kFeatureResolveModes)
  CHECK(refused(GdFailure::Unsupported));
  cb->begin();
  cb->resolve_image(resolved, depth);                         // (kFeatureDepthResolve)
  CHECK(refused(GdFailure::Unsupported));
  cb->begin();
  cb->resolve_layer(resolved, colour, 1);                     // (kFeature3MultisampleArrays)
  CHECK(refused(GdFailure::Unsupported));
  cb->begin();
  cb->resolve_image(other, resolved);                         // (the source has one sample)
  CHECK(refused(GdFailure::BadCopy));
  g::ImageDesc small = one;
  small.extent = {16, 16};
  g::IImage* little = gd.create_image(small);
  g::ImageDesc swapped = one;
  swapped.format = g::Format::R8G8B8A8Unorm;
  g::IImage* rgba = gd.create_image(swapped);
  CHECK(little && rgba);
  cb->begin();
  cb->resolve_image(little, colour);                          // (another size)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->resolve_image(rgba, colour);                            // (another format)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->resolve_image(reinterpret_cast<g::IImage*>(&gd), colour);
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->begin_render_pass(single);
  cb->resolve_image(resolved, colour);                        // (inside a pass)
  cb->end_render_pass();
  CHECK(refused(GdFailure::BadPass));
  cb->begin();
  cb->copy_image(rgba, 0, 0, 0, 0, other, 0, 0, g::Rect2D{0, 0, 4, 4});   // (another format)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(other, 0, 0, 0, 0, colour, 0, 0, g::Rect2D{0, 0, 4, 4});  // (a multisampled source)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(other, 0, 0, 0, 0, other, 0, 0, g::Rect2D{0, 0, 4, 4});   // (the same image)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(little, 0, 0, 8, 0, other, 0, 0, g::Rect2D{0, 0, 9, 4});  // (past the destination's right edge)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(little, 0, 0, 0, 0, other, 0, 0, g::Rect2D{-1, 0, 4, 4}); // (before the source)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(other, 0, 0, 0, 0, little, 0, 0, g::Rect2D{0, 13, 4, 4}); // (past the source's bottom)
  CHECK(refused(GdFailure::BadCopy));
  cb->begin();
  cb->copy_image(other, 0, 1, 0, 0, little, 0, 0, g::Rect2D{0, 0, 4, 4});  // (a layer the image does not have)
  CHECK(refused(GdFailure::BadCopy));
  // A pass of mixed sample counts; a multisampled depth image loaded (never stored).
  g::RenderPassBegin mixed;
  mixed.color = other;
  mixed.depth = depth;
  cb->begin();
  cb->begin_render_pass(mixed);
  cb->end_render_pass();
  CHECK(refused(GdFailure::BadPass));
  g::RenderPassBegin load = pass;
  load.clear_depth = false;
  cb->begin();
  cb->begin_render_pass(load);
  cb->end_render_pass();
  CHECK(refused(GdFailure::Unsupported));
  load = pass;
  load.clear_stencil = false;
  cb->begin();
  cb->begin_render_pass(load);
  cb->end_render_pass();
  CHECK(refused(GdFailure::Unsupported));
  ms.centre_samples = true;   // (the centre pattern needs programmable positions)
  CHECK(gd.create_image(ms) == nullptr && gd.failure() == GdFailure::Unsupported);
  ms.centre_samples = false;
  ms.usage = g::kImageColorAttachment | g::kImageSampled;
  CHECK(gd.create_image(ms) == nullptr);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();

  // Another core (AXE-1-16M): its counts follow its row of the user-mode table (max_multisample).
  Rig axe(BoardCore::Axe);
  PvrRogueGraphicsDevice ga(axe.board.arena, axe.device);
  UserCoreFeatures af;
  CHECK(ga.initialize() && user_core_features(axe.device.bvnc(), &af));
  uint32_t counts = 0;
  for (uint32_t n = 1; n <= af.max_multisample; n *= 2) counts |= 1u << n;
  CHECK(ga.sample_counts() == counts);
  ga.shutdown();
}

// The shared registers of a program as the device lays them out per draw (Constant from the push constants, Literal bits).
void load_uniforms(pvrroguetest::UscMachine& m, const gpu::ShaderBinary& bin, const float* push, uint32_t push_floats) {
  uint32_t k = 0;
  for (const gpu::ShaderUniform& u : bin.uniforms) {
    uint32_t v = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint32_t i = uint32_t{u.index} * 4 + u.component;
      v = i < push_floats ? fbits(push[i]) : 0;
    }
    m.shared[k++] = v;
  }
}

// The USC code of a pipeline's program, checked to be the code the test compiles itself.
bool code_matches(PvrRogueGraphicsDevice& gd, uint64_t usc_offset, const gpu::ShaderBinary& bin) {
  const uint64_t base = kHeaps[static_cast<uint32_t>(HeapId::UscCode)].base;
  std::vector<uint8_t> bytes(bin.code.size(), 0);
  return !bytes.empty() && gd.read_gpu(base + usc_offset, ByteView(bytes.data(), bytes.size())) &&
         memcmp(bytes.data(), bin.code.view().data(), bytes.size()) == 0;
}

// The coefficient-loading program of a draw in the PDS model: its data at the address, its code right after the data's whole 16-byte units.
fakepvr::FakePds::Result run_coefficients(PvrRogueGraphicsDevice& gd, const GdDrawRecord& r, fakepvr::FakePds& m) {
  const uint32_t units = (r.coefficient_data_words + 3) / 4;
  return run_pds(gd, m, r.coefficient_program, r.coefficient_data_words, r.coefficient_program + 16ull * units, r.coefficient_code_words);
}

// Varyings: the vertex program's outputs reach the fragment program through the draw's coefficient-loading program. The test runs the whole
// path in the models: the vertex program per vertex (USC model), the coefficient program (PDS model) and its iterations (TSP model) for the
// triangle, the fragment program at points inside it (USC model), and compares the colour with the perspective-correct value the host works out.
void test_varyings() {
  namespace ta = csb::ta;
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  const g::DeviceInfo info = gd.info();
  CHECK(info.limits.varyings == kGdVaryings && (info.features3 & g::kFeature3ProvokingVertexLast) != 0);
  // GENERIC[0] and GENERIC[5] interpolated, GENERIC[1] read flat (laid out last); GENERIC[5] is not read by the fragment program.
  const char* vtext =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[1]\nDCL OUT[2], GENERIC[0]\nDCL OUT[3], GENERIC[5]\n"
      "IMM[0] FLT32 { 0.5, 0.25, 0.125, 0.0625 }\n"
      "MOV OUT[0], IN[0]\nMUL OUT[1], IN[1].wzyx, IMM[0]\nMOV OUT[2], IN[1]\nMOV OUT[3], IN[0]\nEND\n";
  const char* ftext =
      "FRAG\nDCL IN[0], GENERIC[1], CONSTANT\nDCL IN[1], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nADD OUT[0], IN[0], IN[1]\nEND\n";
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = vtext;
  g::ShaderModuleDesc f;
  f.stage = g::ShaderStage::Fragment;
  f.tgsi = ftext;
  g::IShaderModule* vs = gd.create_shader_module(v);
  g::IShaderModule* fs = gd.create_shader_module(f);
  CHECK(vs && fs);
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 32;
  pd.attribute_count = 2;
  pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  pd.varying_count = 3;
  pd.cull_mode = g::CullMode::None;
  g::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  CHECK(pipeline != nullptr);
  if (pipeline == nullptr) printf("  %s: %s\n", gd_failure_name(gd.failure()), gd.last_shader_message());
  pd.provoking_last = true;
  g::IPipeline* last = gd.create_graphics_pipeline(pd);
  CHECK(last != nullptr);
  // Clip-space positions with different w (perspective matters), colours in [0, 0.5].
  const float vertices[3][8] = {{-1, -1, 0, 1, 0.1f, 0.2f, 0.3f, 0.4f},
                                {2, -2, 0, 2, 0.5f, 0.0f, 0.25f, 0.125f},
                                {0, 2, 0, 2, 0.0f, 0.5f, 0.125f, 0.25f}};
  g::IBuffer* buffer = gd.create_buffer(sizeof(vertices), g::kBufferVertex);
  CHECK(buffer && buffer->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(vertices), sizeof(vertices)), true));
  g::ImageDesc colour;
  colour.extent = {64, 32};
  g::IImage* target = gd.create_image(colour);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  g::RenderPassBegin pass;
  pass.color = target;
  auto submit = [&](g::IPipeline* pl, g::PrimitiveTopology topology, uint32_t count) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pl);
    cb->set_primitive_topology(topology);
    cb->bind_vertex_buffer(buffer, 0);
    cb->draw(count);
    cb->end_render_pass();
    const bool ok = cb->end() && gd.submit(cb);
    if (!ok) printf("  failure %s at line %u: %s\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), gd.last_shader_message());
    return ok;
  };
  CHECK(pipeline && last && buffer && target && cb);
  if (!pipeline || !last || !buffer || !target || !cb) return;
  CHECK(submit(pipeline, g::PrimitiveTopology::TriangleList, 3));
  const GdDrawRecord dr = gd.last_draw();

  // The programs the device compiled: the same as the test's (the fragment program first, its flat inputs given to the vertex program).
  PvrRogueShaderBackend backend(rig.board.arena);
  gpu::ShaderSource fsrc;
  fsrc.stage = gpu::ShaderBackendStage::Fragment;
  fsrc.text = StringView(ftext);
  gpu::ShaderOptions fo;
  fo.color_targets = 1;
  const UscColourFormat u8888[1] = {UscColourFormat::U8888};
  gpu::ShaderBinary fbin(rig.board.arena), vbin(rig.board.arena);
  CHECK(backend.compile_for_targets(fsrc, fo, ArrayView<const UscColourFormat>(u8888, 1), fbin) == gpu::ShaderError::None);
  gpu::ShaderLink flat[1];
  flat[0] = fbin.metadata.inputs[0];
  CHECK(flat[0].flat && flat[0].semantic == gcn::TgsiSemantic::Generic && flat[0].semantic_index == 1);
  gpu::ShaderSource vsrc;
  vsrc.stage = gpu::ShaderBackendStage::Vertex;
  vsrc.text = StringView(vtext);
  CHECK(backend.compile_vertex(vsrc, gpu::ShaderOptions(), ArrayView<const UscVertexFormat>(), vbin, true, fbits(1.0f),
                               ArrayView<const gpu::ShaderLink>(flat, 1)) == gpu::ShaderError::None);
  uint64_t vs_offset = 0, fs_offset = 0;
  CHECK(gd.pipeline_code(pipeline, &vs_offset, &fs_offset) && code_matches(gd, vs_offset, vbin) && code_matches(gd, fs_offset, fbin));
  // UVS: position 0..3, GENERIC[0] 4..7, GENERIC[5] 8..11 (interpolated), GENERIC[1] 12..15 (flat), the point size 16.
  CHECK(vbin.metadata.target[usc_target::kVertexOutputs] == 17 && vbin.metadata.target[usc_target::kFlatSlots] == 1);

  // The PPP state: OUTPUT_SEL vtxsize 17 with rhw_pres, STATE_VARYING0 eight interpolated and four flat values, the coefficient program
  // at STATE_PDS_VARYINGBASE with pds_varyingsize (its data in units of four dwords) and usc_varyingsize (36 coefficient registers: 3 units
  // of 16).
  const PppState& st = dr.ppp;
  CHECK(field(st.output_select, ta::OutputSel::vtxsize) == 17 && field(st.output_select, ta::OutputSel::rhw_pres) == 1 &&
        field(st.output_select, ta::OutputSel::psprite_size_pres) == 1);
  CHECK(st.varying_present[0] && field(st.varying[0], ta::StateVarying0::f32_linear) == 8 && field(st.varying[0], ta::StateVarying0::f32_flat) == 4 &&
        field(st.varying[0], ta::StateVarying0::f32_npc) == 0 && st.varying[1] == 0 && st.varying[2] == 0);
  CHECK(dr.coefficient_program != 0 && st.pds_varyingbase_present &&
        (uint64_t{field(st.pds_varyingbase, ta::StatePdsVaryingbase::addr)} << 4) == dr.coefficient_program - kPdsBase);
  const uint32_t data_units = (dr.coefficient_data_words + 3) / 4;
  CHECK(field(st.pds_sizeinfo1, ta::StatePdsSizeinfo1::pds_varyingsize) == data_units &&
        field(st.pds_sizeinfo1, ta::StatePdsSizeinfo1::usc_varyingsize) == 3 && fbin.metadata.target[usc_target::kCoefficients] == 36);

  fakepvr::FakePds pds;
  CHECK(run_coefficients(gd, dr, pds) == fakepvr::FakePds::Result::Halted);
  // W into set 0; IN[0] (flat, the first vertex) into sets 1..4 from the TSP's GENERIC[1] (TSP dword 1 + 8, offset 18); IN[1] (perspective) into
  // sets 5..8 from GENERIC[0] (TSP dword 1, offset 2). The last iteration carries ISSUE.
  CHECK(pds.douti.size() == 3 && pds.last_issue_count == 1 && pds.last_issue_on_final);
  if (pds.douti.size() == 3) {
    auto bits = [](uint64_t w, uint32_t hi, uint32_t lo) { return static_cast<uint32_t>((w >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1)); };
    const uint32_t want[3][5] = {{0, 0, 0, 3, 0}, {1, 18, 3, 0, 0}, {5, 2, 3, 3, 1}};   // dest, offset, size, shade model, perspective
    for (uint32_t i = 0; i < 3; ++i) {
      const uint64_t w = pds.douti[i];
      CHECK(bits(w, 61, 54) == want[i][0] && bits(w, 15, 8) == want[i][1] && bits(w, 19, 18) == want[i][2] && bits(w, 25, 24) == want[i][3] &&
            bits(w, 16, 16) == want[i][4] && bits(w, 17, 17) == 0 && bits(w, 63, 63) == (i == 2 ? 1u : 0u));
    }
  }

  // The vertex program per vertex, then the iterations, then the fragment program at three points inside the triangle.
  const float width = 64, height = 32;
  pvrroguetest::TspVertex tv[3];
  for (uint32_t i = 0; i < 3; ++i) {
    pvrroguetest::UscMachine m;
    for (uint32_t k = 0; k < 8; ++k) m.vtxin[k] = fbits(vertices[i][k]);
    load_uniforms(m, vbin, nullptr, 0);
    pvrroguetest::UscModel model(m);
    CHECK(model.run(vbin.code.view().data(), static_cast<uint32_t>(vbin.code.size())) && m.endtask);
    tv[i].uvs.assign(m.vo, m.vo + 17);
    const float w = vertices[i][3];
    tv[i].x = (vertices[i][0] / w * 0.5f + 0.5f) * width;
    tv[i].y = (vertices[i][1] / w * 0.5f + 0.5f) * height;
  }
  CHECK(pvrroguetest::bitsf(tv[1].uvs[12]) == vertices[1][7] * 0.5f && pvrroguetest::bitsf(tv[0].uvs[4]) == vertices[0][4]);
  auto run_fragment = [&](const std::vector<uint64_t>& douti, bool rhw, float l0, float l1, uint32_t* pixel) {
    pvrroguetest::UscMachine m;
    std::string error;
    if (!pvrroguetest::tsp_coefficients(douti, rhw, 17, tv, m.coeff, pvrroguetest::UscMachine::kCoeff, &error)) {
      printf("  tsp: %s\n", error.c_str());
      return false;
    }
    const float l2 = 1 - l0 - l1;
    m.x = l0 * tv[0].x + l1 * tv[1].x + l2 * tv[2].x;
    m.y = l0 * tv[0].y + l1 * tv[1].y + l2 * tv[2].y;
    load_uniforms(m, fbin, nullptr, 0);
    pvrroguetest::UscModel model(m);
    if (!model.run(fbin.code.view().data(), static_cast<uint32_t>(fbin.code.size())) || !m.pixout_written[0]) {
      printf("  usc: %s\n", m.error.c_str());
      return false;
    }
    *pixel = m.pixout[0];
    return true;
  };
  auto expect = [&](float l0, float l1, uint32_t provoking) {
    const float l[3] = {l0, l1, 1 - l0 - l1};
    float sum_w = 0;
    for (uint32_t i = 0; i < 3; ++i) sum_w += l[i] / vertices[i][3];
    uint32_t word = 0;
    for (uint32_t c = 0; c < 4; ++c) {
      float persp = 0;
      for (uint32_t i = 0; i < 3; ++i) persp += l[i] * vertices[i][4 + c] / vertices[i][3];
      persp /= sum_w;
      const float flat_value = vertices[provoking][4 + (3 - c)] * (0.5f / static_cast<float>(1u << c));
      const float x = persp + flat_value;
      const uint32_t byte = static_cast<uint32_t>((x < 0 ? 0 : x > 1 ? 1 : x) * 255.0f + 0.5f);
      word |= byte << (8 * c);
    }
    return word;
  };
  auto near = [](uint32_t a, uint32_t b) {
    for (uint32_t c = 0; c < 4; ++c) {
      const int d = static_cast<int>((a >> (8 * c)) & 0xFF) - static_cast<int>((b >> (8 * c)) & 0xFF);
      if (d > 1 || d < -1) return false;
    }
    return true;
  };
  const float points[3][2] = {{0.2f, 0.3f}, {0.6f, 0.1f}, {0.1f, 0.1f}};
  for (const auto& pt : points) {
    uint32_t pixel = 0;
    CHECK(run_fragment(pds.douti, true, pt[0], pt[1], &pixel));
    const uint32_t want = expect(pt[0], pt[1], 0);
    CHECK(near(pixel, want));
    if (!near(pixel, want)) printf("  pixel %08x want %08x\n", pixel, want);
  }
  // The perspective division matters: an iteration without it gives another colour at the first point.
  if (pds.douti.size() == 3) {
    std::vector<uint64_t> linear = pds.douti;
    linear[2] &= ~(uint64_t{1} << 16);
    uint32_t pixel = 0;
    CHECK(run_fragment(linear, true, 0.2f, 0.3f, &pixel) && !near(pixel, expect(0.2f, 0.3f, 0)));
  }

  // Flat inputs from the last vertex (provoking_last): FLAT_VERTEX2 for triangles, FLAT_VERTEX1 for lines; the first vertex's for points.
  CHECK(submit(last, g::PrimitiveTopology::TriangleList, 3));
  {
    fakepvr::FakePds m;
    CHECK(run_coefficients(gd, gd.last_draw(), m) == fakepvr::FakePds::Result::Halted && m.douti.size() == 3);
    if (m.douti.size() == 3) {
      CHECK(((m.douti[1] >> 24) & 3) == 2 && ((m.douti[2] >> 24) & 3) == 3 && ((m.douti[0] >> 24) & 3) == 3);
      uint32_t pixel = 0;
      CHECK(run_fragment(m.douti, true, 0.2f, 0.3f, &pixel) && near(pixel, expect(0.2f, 0.3f, 2)));
    }
  }
  const g::PrimitiveTopology kinds[2] = {g::PrimitiveTopology::LineList, g::PrimitiveTopology::PointList};
  const uint32_t models[2] = {1, 0};
  for (uint32_t k = 0; k < 2; ++k) {
    CHECK(submit(last, kinds[k], 2));
    fakepvr::FakePds m;
    CHECK(run_coefficients(gd, gd.last_draw(), m) == fakepvr::FakePds::Result::Halted && m.douti.size() == 3 && ((m.douti[1] >> 24) & 3) == models[k]);
  }

  // Only flat inputs: no W in the TSP vertex (rhw_pres 0, no W iteration), the flat values right after the position.
  g::ShaderModuleDesc flat_fs;
  flat_fs.stage = g::ShaderStage::Fragment;
  flat_fs.tgsi = "FRAG\nDCL IN[0], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  pd.fragment_shader = gd.create_shader_module(flat_fs);
  pd.provoking_last = false;
  g::IPipeline* flat_only = pd.fragment_shader ? gd.create_graphics_pipeline(pd) : nullptr;
  CHECK(flat_only != nullptr && submit(flat_only, g::PrimitiveTopology::TriangleList, 3));
  {
    const GdDrawRecord r = gd.last_draw();
    CHECK(field(r.ppp.output_select, ta::OutputSel::rhw_pres) == 0 && field(r.ppp.varying[0], ta::StateVarying0::f32_flat) == 4 &&
          field(r.ppp.varying[0], ta::StateVarying0::f32_linear) == 8);
    fakepvr::FakePds m;
    CHECK(run_coefficients(gd, r, m) == fakepvr::FakePds::Result::Halted && m.douti.size() == 1);
    // GENERIC[1] is the vertex program's third slot (after GENERIC[0] and GENERIC[5]): TSP dword 8, offset 16, sets 1..4.
    if (m.douti.size() == 1) CHECK(((m.douti[0] >> 54) & 0xFF) == 1 && ((m.douti[0] >> 8) & 0xFF) == 16 && ((m.douti[0] >> 16) & 1) == 0);
  }
  // The fragment position (IN[POSITION]): x and y from x_p / y_p, w (1 / w) iterated into set 0 from the TSP's W, z into the set after the
  // varyings from the TSP's unclamped z (OUTPUT_SEL tsp_unclamped_z_pres, after W), the varyings' offsets moved by one dword.
  {
    const char* ptext =
        "FRAG\nDCL IN[0], POSITION, LINEAR\nDCL IN[1], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0]\n"
        "IMM[0] FLT32 { 0.0078125, 0.015625, 0.5, 0.25 }\nIMM[1] FLT32 { 0.5, 0.5, 0.5, 0.5 }\n"
        "MUL TEMP[0], IN[1], IMM[1]\nMAD OUT[0], IN[0], IMM[0], TEMP[0]\nEND\n";
    g::ShaderModuleDesc pf;
    pf.stage = g::ShaderStage::Fragment;
    pf.tgsi = ptext;
    pd.fragment_shader = gd.create_shader_module(pf);
    g::IPipeline* positional = pd.fragment_shader ? gd.create_graphics_pipeline(pd) : nullptr;
    CHECK(positional != nullptr && submit(positional, g::PrimitiveTopology::TriangleList, 3));
    const GdDrawRecord r = gd.last_draw();
    gpu::ShaderSource psrc;
    psrc.stage = gpu::ShaderBackendStage::Fragment;
    psrc.text = StringView(ptext);
    gpu::ShaderBinary pbin(rig.board.arena), pvbin(rig.board.arena);
    CHECK(backend.compile_for_targets(psrc, fo, ArrayView<const UscColourFormat>(u8888, 1), pbin) == gpu::ShaderError::None);
    CHECK(backend.compile_vertex(vsrc, gpu::ShaderOptions(), ArrayView<const UscVertexFormat>(), pvbin, true, fbits(1.0f),
                                 ArrayView<const gpu::ShaderLink>()) == gpu::ShaderError::None);
    uint64_t pv = 0, pfo = 0;
    CHECK(positional && gd.pipeline_code(positional, &pv, &pfo) && code_matches(gd, pv, pvbin) && code_matches(gd, pfo, pbin));
    CHECK(pbin.metadata.target[usc_target::kCoefficientZ] == 5 && pbin.metadata.target[usc_target::kCoefficients] == 24);
    CHECK(field(r.ppp.output_select, ta::OutputSel::rhw_pres) == 1 && field(r.ppp.output_select, ta::OutputSel::tsp_unclamped_z_pres) == 1 &&
          field(r.ppp.pds_sizeinfo1, ta::StatePdsSizeinfo1::usc_varyingsize) == 2);
    fakepvr::FakePds m;
    CHECK(run_coefficients(gd, r, m) == fakepvr::FakePds::Result::Halted && m.douti.size() == 3);
    if (m.douti.size() == 3) {
      auto bits = [](uint64_t w, uint32_t hi, uint32_t lo) { return static_cast<uint32_t>((w >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1)); };
      // W: set 0, TSP dword 0; z: set 5, dword 1 (offset 2); GENERIC[0], the vertex program's slot 1 (no flat outputs now): TSP dword 2 + 4.
      const uint32_t want[3][5] = {{0, 0, 0, 3, 0}, {5, 2, 0, 3, 0}, {1, 12, 3, 3, 1}};
      for (uint32_t i = 0; i < 3; ++i) {
        const uint64_t w = m.douti[i];
        CHECK(bits(w, 61, 54) == want[i][0] && bits(w, 15, 8) == want[i][1] && bits(w, 19, 18) == want[i][2] && bits(w, 25, 24) == want[i][3] &&
              bits(w, 16, 16) == want[i][4]);
      }
      // The vertices again with this vertex program's layout, a window depth each, and the fragment program at the three points.
      pvrroguetest::TspVertex pv3[3];
      const float depths[3] = {0.2f, 0.6f, 0.9f};
      for (uint32_t i = 0; i < 3; ++i) {
        pvrroguetest::UscMachine vm;
        for (uint32_t k = 0; k < 8; ++k) vm.vtxin[k] = fbits(vertices[i][k]);
        load_uniforms(vm, pvbin, nullptr, 0);
        pvrroguetest::UscModel model(vm);
        CHECK(model.run(pvbin.code.view().data(), static_cast<uint32_t>(pvbin.code.size())) && vm.endtask);
        pv3[i].uvs.assign(vm.vo, vm.vo + 17);
        pv3[i].x = tv[i].x;
        pv3[i].y = tv[i].y;
        pv3[i].z = depths[i];
      }
      for (const auto& pt : points) {
        pvrroguetest::UscMachine fm;
        std::string error;
        const bool coefficients = pvrroguetest::tsp_coefficients(m.douti, true, 17, pv3, fm.coeff, pvrroguetest::UscMachine::kCoeff, &error, true);
        CHECK(coefficients);
        if (!coefficients) printf("  tsp: %s\n", error.c_str());
        const float l[3] = {pt[0], pt[1], 1 - pt[0] - pt[1]};
        fm.x = l[0] * tv[0].x + l[1] * tv[1].x + l[2] * tv[2].x;
        fm.y = l[0] * tv[0].y + l[1] * tv[1].y + l[2] * tv[2].y;
        load_uniforms(fm, pbin, nullptr, 0);
        pvrroguetest::UscModel model(fm);
        CHECK(model.run(pbin.code.view().data(), static_cast<uint32_t>(pbin.code.size())) && fm.pixout_written[0]);
        float sum_w = 0, z = 0;
        for (uint32_t i = 0; i < 3; ++i) {
          sum_w += l[i] / vertices[i][3];
          z += l[i] * depths[i];
        }
        const float pos[4] = {fm.x / 128.0f, fm.y / 64.0f, z * 0.5f, sum_w * 0.25f};
        uint32_t want_word = 0;
        for (uint32_t c = 0; c < 4; ++c) {
          float persp = 0;
          for (uint32_t i = 0; i < 3; ++i) persp += l[i] * vertices[i][4 + c] / vertices[i][3];
          const float x = pos[c] + 0.5f * persp / sum_w;
          want_word |= static_cast<uint32_t>((x < 0 ? 0 : x > 1 ? 1 : x) * 255.0f + 0.5f) << (8 * c);
        }
        CHECK(near(fm.pixout[0], want_word));
        if (!near(fm.pixout[0], want_word)) printf("  position pixel %08x want %08x\n", fm.pixout[0], want_word);
      }
    }
  }
  // A pipeline without varyings has no coefficient program (STATE_PDS_VARYINGBASE absent, the sizes 0).
  Scene plain(gd);
  CHECK(plain.pipeline != nullptr);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(plain.pipeline);
  cb->bind_vertex_buffer(plain.vertices, 0);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  {
    const GdDrawRecord r = gd.last_draw();
    CHECK(r.coefficient_program == 0 && !r.ppp.pds_varyingbase_present && field(r.ppp.pds_sizeinfo1, ta::StatePdsSizeinfo1::pds_varyingsize) == 0 &&
          field(r.ppp.pds_sizeinfo1, ta::StatePdsSizeinfo1::usc_varyingsize) == 0 && field(r.ppp.output_select, ta::OutputSel::rhw_pres) == 0 &&
          r.ppp.varying[0] == 0);
  }
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

// ---- textures --------------------------------------------------------------------------------------------------------------------------------

// The texel (x, y) of the test's RGBA textures as bytes R, G, B, A (memory order of R8G8B8A8; B8G8R8A8 images get the same colour).
struct HostTexture {
  uint32_t width = 0, height = 0, seed = 0;
  uint8_t channel(uint32_t x, uint32_t y, uint32_t c) const {
    const uint32_t v[4] = {40 * x + 10 + seed, 80 * y + 20, 7 * x + 11 * y + 3 * seed, 255 - 10 * x - seed};
    return static_cast<uint8_t>(v[c]);
  }
  uint32_t argb(uint32_t x, uint32_t y) const {
    return uint32_t{channel(x, y, 3)} << 24 | uint32_t{channel(x, y, 0)} << 16 | uint32_t{channel(x, y, 1)} << 8 | channel(x, y, 2);
  }
  std::vector<uint32_t> pixels() const {
    std::vector<uint32_t> p;
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) p.push_back(argb(x, y));
    return p;
  }
  // A lookup at (u, v): nearest or bilinear, repeating or clamped to the edge (what the sampler's state words say).
  void sample(float u, float v, bool linear, bool repeat, float out[4]) const {
    auto wrap = [&](int32_t i, uint32_t n) -> uint32_t {
      const int32_t m = static_cast<int32_t>(n);
      if (repeat) return static_cast<uint32_t>(((i % m) + m) % m);
      return static_cast<uint32_t>(i < 0 ? 0 : i >= m ? m - 1 : i);
    };
    for (uint32_t c = 0; c < 4; ++c) out[c] = 0;
    const float x = u * static_cast<float>(width), y = v * static_cast<float>(height);
    if (!linear) {
      const uint32_t tx = wrap(static_cast<int32_t>(floorf(x)), width), ty = wrap(static_cast<int32_t>(floorf(y)), height);
      for (uint32_t c = 0; c < 4; ++c) out[c] = channel(tx, ty, c) / 255.0f;
      return;
    }
    const float xs = x - 0.5f, ys = y - 0.5f;
    const int32_t x0 = static_cast<int32_t>(floorf(xs)), y0 = static_cast<int32_t>(floorf(ys));
    const float fx = xs - floorf(xs), fy = ys - floorf(ys);
    for (uint32_t tap = 0; tap < 4; ++tap) {
      const uint32_t hx = tap & 1, hy = tap >> 1;
      const float w = (hx ? fx : 1 - fx) * (hy ? fy : 1 - fy);
      const uint32_t tx = wrap(x0 + static_cast<int32_t>(hx), width), ty = wrap(y0 + static_cast<int32_t>(hy), height);
      for (uint32_t c = 0; c < 4; ++c) out[c] += w * (channel(tx, ty, c) / 255.0f);
    }
  }
};

uint32_t pack_unorm8(const float v[4]) {
  uint32_t word = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const float x = v[c] < 0 ? 0 : v[c] > 1 ? 1 : v[c];
    word |= static_cast<uint32_t>(x * 255.0f + 0.5f) << (8 * c);
  }
  return word;
}
bool near_word(uint32_t a, uint32_t b) {
  for (uint32_t c = 0; c < 4; ++c) {
    const int d = static_cast<int>((a >> (8 * c)) & 0xFF) - static_cast<int>((b >> (8 * c)) & 0xFF);
    if (d > 1 || d < -1) return false;
  }
  return true;
}

// The state words of gd_texture_state against the document's fields, set by hand.
void test_texture_state() {
  namespace ts = csb::texstate;
  auto f64 = [](const uint32_t* w, uint32_t hi, uint32_t lo) {
    const uint64_t v = uint64_t{w[0]} | uint64_t{w[1]} << 32;
    return (v >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1);
  };
  GdTextureImage image;
  image.address = 0x12'3456'7890 & ~uint64_t{3};
  image.width = 5;
  image.height = 3;
  image.stride_pixels = 6;
  image.format = g::Format::R8G8B8A8Unorm;
  g::SamplerDesc sampler;
  uint32_t w[8];
  for (uint32_t& x : w) x = 0xDEADBEEF;
  CHECK(gd_texture_state(image, sampler, ArrayView<uint32_t>(w)) == GdFailure::None);
  // IMAGE_WORD0: textype STRIDE 4 (2:0), swiz3..0 at 7:5, 10:8, 13:11, 16:14, U8U8U8U8 12 at 33:27, width - 1 at 47:34, height - 1 at 61:48.
  CHECK(f64(w, 2, 0) == 4 && f64(w, 16, 14) == 0 && f64(w, 13, 11) == 1 && f64(w, 10, 8) == 2 && f64(w, 7, 5) == 3 && f64(w, 33, 27) == 12 &&
        f64(w, 47, 34) == 4 && f64(w, 61, 48) == 2 && f64(w, 26, 17) == 0 && f64(w, 63, 62) == 0 && f64(w, 4, 3) == 0);
  // STRIDE_IMAGE_WORD1: stride - 1 at 14:0, mipmaps_present 15 clear, texaddr >> 2 at 53:16, num_mip_levels 1 at 63:60.
  CHECK(f64(w + 2, 14, 0) == 5 && f64(w + 2, 15, 15) == 0 && (f64(w + 2, 53, 16) << 2) == image.address && f64(w + 2, 63, 60) == 1 &&
        f64(w + 2, 59, 54) == 0);
  // SAMPLER_WORD0 of the defaults: POINT filters, no mip filter, REPEAT in u and v, CLAMP_TO_EDGE in w, minlod 0, maxlod 959 (1000 clamped),
  // dadjust 4095 (no bias); SAMPLER_WORD1 0.
  CHECK(f64(w + 4, 37, 36) == 0 && f64(w + 4, 39, 38) == 0 && f64(w + 4, 40, 40) == 0 && f64(w + 4, 43, 41) == 0 && f64(w + 4, 46, 44) == 0 &&
        f64(w + 4, 58, 56) == 2 && f64(w + 4, 22, 13) == 0 && f64(w + 4, 32, 23) == 959 && f64(w + 4, 12, 0) == 4095 && f64(w + 4, 35, 33) == 0 &&
        f64(w + 4, 49, 47) == 0 && f64(w + 4, 63, 59) == 0 && w[6] == 0 && w[7] == 0);
  // B8G8R8A8: red from channel 2, blue from channel 0; LINEAR, a linear mip filter, CLAMP_TO_EDGE, the LOD clamps in 4.6, the bias in 5.8.
  image.format = g::Format::B8G8R8A8Unorm;
  sampler.filter = g::Filter::Linear;
  sampler.mip_filter = g::MipFilter::Linear;
  sampler.address_u = g::AddressMode::ClampToEdge;
  sampler.min_lod = 1.25f;
  sampler.max_lod = 3.5f;
  sampler.lod_bias = -2.5f;
  CHECK(gd_texture_state(image, sampler, ArrayView<uint32_t>(w)) == GdFailure::None);
  CHECK(f64(w, 16, 14) == 2 && f64(w, 13, 11) == 1 && f64(w, 10, 8) == 0 && f64(w, 7, 5) == 3);
  CHECK(f64(w + 4, 37, 36) == 1 && f64(w + 4, 39, 38) == 1 && f64(w + 4, 40, 40) == 1 && f64(w + 4, 43, 41) == 2 && f64(w + 4, 46, 44) == 0 &&
        f64(w + 4, 22, 13) == 80 && f64(w + 4, 32, 23) == 224 && f64(w + 4, 12, 0) == 4095 - 640);
  // The clamps: a negative or NaN LOD 0, a bias past the field's ends at 0 and 8191; the same filter given twice is one filter.
  sampler.min_lod = -3;
  sampler.max_lod = __builtin_nanf("");
  sampler.lod_bias = 100;
  sampler.separate_mag = true;
  sampler.mag_filter = g::Filter::Linear;
  CHECK(gd_texture_state(image, sampler, ArrayView<uint32_t>(w)) == GdFailure::None);
  CHECK(f64(w + 4, 22, 13) == 0 && f64(w + 4, 32, 23) == 0 && f64(w + 4, 12, 0) == 8191);
  sampler.lod_bias = -100;
  CHECK(gd_texture_state(image, sampler, ArrayView<uint32_t>(w)) == GdFailure::None && f64(w + 4, 12, 0) == 0);
  sampler = g::SamplerDesc();
  // Refusals: what the device does not offer (Unsupported), arguments that cannot be described (StateRefused); nothing changes the words' size.
  const g::AddressMode others[3] = {g::AddressMode::MirrorRepeat, g::AddressMode::ClampToBorder, g::AddressMode::MirrorOnce};
  for (g::AddressMode m : others) {
    g::SamplerDesc s2;
    s2.address_v = m;
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
    s2.address_v = g::AddressMode::Repeat;
    s2.address_u = m;
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
  }
  {
    g::SamplerDesc s2;
    s2.max_anisotropy = 4;
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
    s2 = g::SamplerDesc();
    s2.reduction = g::SamplerReduction::Maximum;
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
    s2 = g::SamplerDesc();
    s2.unnormalized = true;
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
    s2 = g::SamplerDesc();
    s2.separate_mag = true;
    s2.mag_filter = g::Filter::Linear;   // (Nearest minification: two filters)
    CHECK(gd_texture_state(image, s2, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
  }
  GdTextureImage bad = image;
  bad.format = g::Format::R32G32B32A32Float;
  CHECK(gd_texture_state(bad, sampler, ArrayView<uint32_t>(w)) == GdFailure::Unsupported);
  bad = image;
  bad.width = 0;
  CHECK(gd_texture_state(bad, sampler, ArrayView<uint32_t>(w)) == GdFailure::StateRefused);
  bad = image;
  bad.stride_pixels = 4;
  CHECK(gd_texture_state(bad, sampler, ArrayView<uint32_t>(w)) == GdFailure::StateRefused);
  bad = image;
  bad.address += 2;
  CHECK(gd_texture_state(bad, sampler, ArrayView<uint32_t>(w)) == GdFailure::StateRefused);
  bad = image;
  bad.address = uint64_t{1} << 40;
  CHECK(gd_texture_state(bad, sampler, ArrayView<uint32_t>(w)) == GdFailure::StateRefused);
  CHECK(gd_texture_state(image, sampler, ArrayView<uint32_t>(w, 7)) == GdFailure::StateRefused);
  (void)sizeof(ts::ImageWord0);
}

// Textures through the whole path: sampled images (rows of an even number of pixels), bind_texture's state words in the fragment program's
// shared registers, the program run in the USC model with its TPU reading the image memory the device wrote (TEXTYPE STRIDE), compared with
// the lookup the host works out; two units; an image drawn by one pass and sampled by the next; and the refusals.
void test_textures() {
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  CHECK(gd.info().limits.texture_units == kGdTextureUnits);
  // A sampled 5x3 image: rows six pixels apart; write_pixels / read_pixels through them.
  const HostTexture tex{5, 3, 0};
  g::ImageDesc sd;
  sd.extent = {5, 3};
  sd.format = g::Format::R8G8B8A8Unorm;
  sd.usage = g::kImageSampled;
  g::IImage* image = gd.create_image(sd);
  CHECK(image != nullptr);
  if (image == nullptr) return;
  const std::vector<uint32_t> pixels = tex.pixels();
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  std::vector<uint32_t> back(pixels.size(), 0);
  CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())) && back == pixels);
  const uint64_t base = gd.gpu_address(image);
  std::vector<uint8_t> memory(6 * 3 * 4, 0);
  CHECK(gd.read_gpu(base, ByteView(memory.data(), memory.size())));
  for (uint32_t y = 0; y < 3; ++y)
    for (uint32_t x = 0; x < 6; ++x)
      for (uint32_t c = 0; c < 4; ++c) CHECK(memory[(y * 6 + x) * 4 + c] == (x < 5 ? tex.channel(x, y, c) : 0));
  // A B8G8R8A8 image of another texture at unit 1.
  const HostTexture tex2{4, 4, 7};
  sd.extent = {4, 4};
  sd.format = g::Format::B8G8R8A8Unorm;
  g::IImage* image2 = gd.create_image(sd);
  CHECK(image2 != nullptr);
  if (image2 == nullptr) return;
  const std::vector<uint32_t> pixels2 = tex2.pixels();
  CHECK(image2->write_pixels(ArrayView<const uint32_t>(pixels2.data(), pixels2.size())));
  const uint64_t base2 = gd.gpu_address(image2);
  std::vector<uint8_t> memory2(4 * 4 * 4, 0);
  CHECK(gd.read_gpu(base2, ByteView(memory2.data(), memory2.size())) && memory2[0] == tex2.channel(0, 0, 2) && memory2[2] == tex2.channel(0, 0, 0));

  const char* vtext = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
  const char* ftext1 = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";
  const char* ftext2 =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\n"
      "DCL TEMP[0..1]\nIMM[0] FLT32 { 0.5, 0.5, 0.5, 0.5 }\nTEX TEMP[0], IN[0], SAMP[0], 2D\nTEX TEMP[1], IN[0], SAMP[1], 2D\nADD TEMP[0], TEMP[0], TEMP[1]\n"
      "MUL OUT[0], TEMP[0], IMM[0]\nEND\n";
  g::ShaderModuleDesc v;
  v.stage = g::ShaderStage::Vertex;
  v.tgsi = vtext;
  g::ShaderModuleDesc f1, f2;
  f1.stage = f2.stage = g::ShaderStage::Fragment;
  f1.tgsi = ftext1;
  f2.tgsi = ftext2;
  g::IShaderModule* vs = gd.create_shader_module(v);
  g::IShaderModule* fs1 = gd.create_shader_module(f1);
  g::IShaderModule* fs2 = gd.create_shader_module(f2);
  CHECK(vs && fs1 && fs2);
  if (!vs || !fs1 || !fs2) printf("  module: %s\n", gd.last_shader_message());
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs1;
  pd.vertex_stride = 32;
  pd.attribute_count = 2;
  pd.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
  pd.attributes[1] = g::VertexAttribute{1, g::VertexFormat::Float4, 16};
  pd.varying_count = 1;
  pd.cull_mode = g::CullMode::None;
  pd.texture_count = 0;   // (the program samples unit 0)
  CHECK(gd.create_graphics_pipeline(pd) == nullptr && gd.failure() == GdFailure::StateRefused);
  pd.texture_count = kGdTextureUnits + 1;
  CHECK(gd.create_graphics_pipeline(pd) == nullptr && gd.failure() == GdFailure::Unsupported);
  pd.texture_count = 1;
  g::IPipeline* one = gd.create_graphics_pipeline(pd);
  CHECK(one != nullptr);
  if (one == nullptr) printf("  %s: %s\n", gd_failure_name(gd.failure()), gd.last_shader_message());
  pd.fragment_shader = fs2;
  pd.texture_count = 2;
  g::IPipeline* two = gd.create_graphics_pipeline(pd);
  CHECK(two != nullptr);
  // Other texture kinds (kFeatureTextureKinds) and vertex programs that sample are refused.
  {
    g::ShaderModuleDesc k;
    k.stage = g::ShaderStage::Fragment;
    k.tgsi = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 3D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 3D\nEND\n";
    g::GraphicsPipelineDesc kd = pd;
    kd.texture_count = 1;
    kd.fragment_shader = gd.create_shader_module(k);
    CHECK(kd.fragment_shader && gd.create_graphics_pipeline(kd) == nullptr && gd.failure() == GdFailure::Unsupported);
    k.tgsi = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\nEND\n";
    kd.fragment_shader = gd.create_shader_module(k);
    CHECK(kd.fragment_shader && gd.create_graphics_pipeline(kd) == nullptr && gd.failure() == GdFailure::Unsupported);
    g::ShaderModuleDesc vt;
    vt.stage = g::ShaderStage::Vertex;
    vt.tgsi = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nMOV OUT[0], IN[0]\n"
              "TXL OUT[1], IN[1], SAMP[0], 2D\nEND\n";
    kd.fragment_shader = fs1;
    kd.vertex_shader = gd.create_shader_module(vt);
    CHECK(kd.vertex_shader && gd.create_graphics_pipeline(kd) == nullptr && gd.failure() == GdFailure::Unsupported);
  }
  if (!one || !two) return;

  // A full-screen triangle (w = 1) with texture coordinates 0 .. 4 across it.
  const float vertices[3][8] = {{-1, -1, 0, 1, 0, 0, 0, 0}, {3, -1, 0, 1, 4, 0, 0, 0}, {-1, 3, 0, 1, 0, 4, 0, 0}};
  g::IBuffer* buffer = gd.create_buffer(sizeof(vertices), g::kBufferVertex);
  CHECK(buffer && buffer->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(vertices), sizeof(vertices)), true));
  g::ImageDesc cd;
  cd.extent = {8, 8};
  g::IImage* target = gd.create_image(cd);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(buffer && target && cb);
  if (!buffer || !target || !cb) return;
  g::RenderPassBegin pass;
  pass.color = target;
  auto record_draw = [&](g::IPipeline* pl, const g::SamplerDesc& s0, const g::SamplerDesc& s1, bool bind1) {
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(pl);
    cb->bind_vertex_buffer(buffer, 0);
    cb->bind_texture(0, image, s0);
    if (bind1) cb->bind_texture(1, image2, s1);
    cb->draw(3);
    cb->end_render_pass();
    return cb->end();
  };

  // The programs as the device compiled them.
  PvrRogueShaderBackend backend(rig.board.arena);
  const UscColourFormat u8888[1] = {UscColourFormat::U8888};
  gpu::ShaderOptions fo;
  fo.color_targets = 1;
  gpu::ShaderBinary vbin(rig.board.arena), fbin1(rig.board.arena), fbin2(rig.board.arena);
  gpu::ShaderSource src;
  src.stage = gpu::ShaderBackendStage::Fragment;
  src.text = StringView(ftext1);
  CHECK(backend.compile_for_targets(src, fo, ArrayView<const UscColourFormat>(u8888, 1), fbin1) == gpu::ShaderError::None);
  src.text = StringView(ftext2);
  CHECK(backend.compile_for_targets(src, fo, ArrayView<const UscColourFormat>(u8888, 1), fbin2) == gpu::ShaderError::None);
  CHECK(fbin1.metadata.target[usc_target::kTextureTargets2D] == 1 && fbin2.metadata.target[usc_target::kTextureTargets2D] == 3);
  src.stage = gpu::ShaderBackendStage::Vertex;
  src.text = StringView(vtext);
  CHECK(backend.compile_vertex(src, gpu::ShaderOptions(), ArrayView<const UscVertexFormat>(), vbin, true, fbits(1.0f), ArrayView<const gpu::ShaderLink>()) ==
        gpu::ShaderError::None);
  uint64_t vs_offset = 0, fs_offset = 0;
  CHECK(gd.pipeline_code(one, &vs_offset, &fs_offset) && code_matches(gd, vs_offset, vbin) && code_matches(gd, fs_offset, fbin1));
  CHECK(gd.pipeline_code(two, &vs_offset, &fs_offset) && code_matches(gd, fs_offset, fbin2));
  pvrroguetest::TspVertex tv[3];
  for (uint32_t i = 0; i < 3; ++i) {
    pvrroguetest::UscMachine m;
    for (uint32_t k = 0; k < 8; ++k) m.vtxin[k] = fbits(vertices[i][k]);
    load_uniforms(m, vbin, nullptr, 0);
    pvrroguetest::UscModel model(m);
    CHECK(model.run(vbin.code.view().data(), static_cast<uint32_t>(vbin.code.size())) && m.endtask);
    tv[i].uvs.assign(m.vo, m.vo + vbin.metadata.target[usc_target::kVertexOutputs]);
    tv[i].x = (vertices[i][0] * 0.5f + 0.5f) * 8;
    tv[i].y = (vertices[i][1] * 0.5f + 0.5f) * 8;
  }
  // The fragment program at barycentric (l1, l2) of the last draw: the coefficients from its coefficient program, the shared registers from
  // its uniform block in GPU memory (the texture words checked against gd_texture_state), the TPU reading the two images' memory.
  auto run_at = [&](const gpu::ShaderBinary& fbin, const uint32_t want_words[2][8], float l1, float l2, uint32_t* pixel) {
    const GdDrawRecord dr = gd.last_draw();
    fakepvr::FakePds pds;
    if (run_coefficients(gd, dr, pds) != fakepvr::FakePds::Result::Halted) return false;
    pvrroguetest::UscMachine m;
    std::string error;
    if (!pvrroguetest::tsp_coefficients(pds.douti, true, vbin.metadata.target[usc_target::kVertexOutputs], tv, m.coeff, pvrroguetest::UscMachine::kCoeff,
                                         &error)) {
      printf("  tsp: %s\n", error.c_str());
      return false;
    }
    const float l0 = 1 - l1 - l2;
    m.x = l0 * tv[0].x + l1 * tv[1].x + l2 * tv[2].x;
    m.y = l0 * tv[0].y + l1 * tv[1].y + l2 * tv[2].y;
    const uint32_t count = static_cast<uint32_t>(fbin.uniforms.count());
    const std::vector<uint32_t> shared = read_words(gd, dr.fs_uniforms, count);
    if (shared.size() != count) return false;
    uint32_t k = 0;
    bool words_ok = true;
    for (const gpu::ShaderUniform& u : fbin.uniforms) {
      if (u.kind == gpu::ShaderUniform::Kind::Target) {
        const uint32_t unit = usc_uniform::texture_word_sampler(u.bits), word = usc_uniform::texture_word_index(u.bits);
        words_ok = words_ok && unit < 2 && shared[k] == want_words[unit][word];
      } else if (u.kind == gpu::ShaderUniform::Kind::Literal) {
        words_ok = words_ok && shared[k] == u.bits;
      }
      m.shared[k] = shared[k];
      ++k;
    }
    if (!words_ok) {
      printf("  texture words in the uniform block differ\n");
      return false;
    }
    m.memory = memory.data();
    m.memory_base = base;
    m.memory_size = memory.size();
    m.memory2 = memory2.data();
    m.memory2_base = base2;
    m.memory2_size = memory2.size();
    pvrroguetest::UscModel model(m);
    if (!model.run(fbin.code.view().data(), static_cast<uint32_t>(fbin.code.size())) || !m.pixout_written[0]) {
      printf("  usc: %s\n", m.error.c_str());
      return false;
    }
    *pixel = m.pixout[0];
    return true;
  };
  // Points away from texel edges: (u, v) = (4 l1, 4 l2).
  const float points[4][2] = {{0.13f, 0.21f}, {0.37f, 0.05f}, {0.07f, 0.6f}, {0.31f, 0.43f}};
  for (uint32_t mode = 0; mode < 4; ++mode) {
    const bool linear = (mode & 1) != 0, repeat = (mode & 2) != 0;
    g::SamplerDesc s;
    s.filter = linear ? g::Filter::Linear : g::Filter::Nearest;
    s.address_u = s.address_v = repeat ? g::AddressMode::Repeat : g::AddressMode::ClampToEdge;
    CHECK(record_draw(one, s, s, false) && gd.submit(cb));
    uint32_t want_words[2][8] = {};
    CHECK(gd_texture_state({base, 5, 3, 6, g::Format::R8G8B8A8Unorm}, s, ArrayView<uint32_t>(want_words[0])) == GdFailure::None);
    for (const auto& pt : points) {
      uint32_t pixel = 0;
      const bool ran = run_at(fbin1, want_words, pt[0], pt[1], &pixel);
      CHECK(ran);
      float want[4];
      tex.sample(4 * pt[0], 4 * pt[1], linear, repeat, want);
      const uint32_t word = pack_unorm8(want);
      CHECK(ran && (linear ? near_word(pixel, word) : pixel == word));
      if (ran && !(linear ? near_word(pixel, word) : pixel == word)) printf("  mode %u at (%g, %g): pixel %08x want %08x\n", mode, pt[0], pt[1], pixel, word);
    }
  }
  // Two units: the average of a nearest, clamped lookup of the RGBA image and a linear, repeating one of the BGRA image.
  {
    g::SamplerDesc s0, s1;
    s0.address_u = s0.address_v = g::AddressMode::ClampToEdge;
    s1.filter = g::Filter::Linear;
    CHECK(record_draw(two, s0, s1, true) && gd.submit(cb));
    uint32_t want_words[2][8] = {};
    CHECK(gd_texture_state({base, 5, 3, 6, g::Format::R8G8B8A8Unorm}, s0, ArrayView<uint32_t>(want_words[0])) == GdFailure::None);
    CHECK(gd_texture_state({base2, 4, 4, 4, g::Format::B8G8R8A8Unorm}, s1, ArrayView<uint32_t>(want_words[1])) == GdFailure::None);
    for (const auto& pt : points) {
      uint32_t pixel = 0;
      const bool ran = run_at(fbin2, want_words, pt[0], pt[1], &pixel);
      float a[4], b[4], want[4];
      tex.sample(4 * pt[0], 4 * pt[1], false, false, a);
      tex2.sample(4 * pt[0], 4 * pt[1], true, true, b);
      for (uint32_t c = 0; c < 4; ++c) want[c] = (a[c] + b[c]) * 0.5f;
      CHECK(ran && near_word(pixel, pack_unorm8(want)));
      if (ran && !near_word(pixel, pack_unorm8(want))) printf("  two units at (%g, %g): pixel %08x want %08x\n", pt[0], pt[1], pixel, pack_unorm8(want));
    }
  }
  // An odd-width image drawn into by one pass and sampled by the next: its PBE rows are six pixels apart (linestride (6 - 1) / 2 in the
  // PBE words), and the second pass's draw reads it at its address.
  {
    g::ImageDesc rd;
    rd.extent = {5, 3};
    rd.usage = g::kImageColorAttachment | g::kImageSampled;
    rd.format = g::Format::R8G8B8A8Unorm;
    g::IImage* rt = gd.create_image(rd);
    CHECK(rt != nullptr);
    g::ImageDesc od;
    od.extent = {5, 3};
    g::IImage* out = gd.create_image(od);
    CHECK(out != nullptr);
    if (rt && out) {
      g::RenderPassBegin first, second;
      first.color = rt;
      first.clear_color_value = {1, 0.5f, 0, 1};
      second.color = out;
      g::SamplerDesc s;
      cb->begin();
      cb->begin_render_pass(first);
      cb->end_render_pass();
      cb->begin_render_pass(second);
      cb->bind_pipeline(one);
      cb->bind_vertex_buffer(buffer, 0);
      cb->bind_texture(0, rt, s);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(cb->end() && gd.submit(cb) && gd.last_passes() == 2);
      CHECK(gd.last_pass().stride_pixels[0] == 6);
      RenderCore core{&rig.device.info(), rig.device.bvnc()};
      ColourTargetDesc ct;
      ct.address = gd.gpu_address(out);
      ct.width = 5;
      ct.height = 3;
      ct.stride_pixels = 6;
      uint64_t pbe[kPbeWordsPerTarget] = {};
      CHECK(pbe_target_words(core, ct, pbe) && ((pbe[0] >> csb::pbestate::RegWord0::linestride.low) & 0xFFFF) == 2);
      const std::vector<uint32_t> shared = read_words(gd, gd.last_draw().fs_uniforms, static_cast<uint32_t>(fbin1.uniforms.count()));
      uint32_t want_words[8] = {};
      CHECK(gd_texture_state({gd.gpu_address(rt), 5, 3, 6, g::Format::R8G8B8A8Unorm}, s, ArrayView<uint32_t>(want_words)) == GdFailure::None);
      uint32_t k = 0, matched = 0;
      for (const gpu::ShaderUniform& u : fbin1.uniforms) {
        if (u.kind == gpu::ShaderUniform::Kind::Target && k < shared.size())
          matched += shared[k] == want_words[usc_uniform::texture_word_index(u.bits)];
        ++k;
      }
      CHECK(matched == 8);
      // Sampling the image a pass draws into is refused.
      cb->begin();
      cb->begin_render_pass(first);
      cb->bind_pipeline(one);
      cb->bind_vertex_buffer(buffer, 0);
      cb->bind_texture(0, rt, s);
      cb->draw(3);
      cb->end_render_pass();
      CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
    }
    gd.destroy_image(out);
    gd.destroy_image(rt);
  }
  // Draw refusals: a unit not bound, a null image, an image that is not sampled, a sampler the TPU words cannot say, a view of another level.
  {
    g::SamplerDesc s;
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(two);
    cb->bind_vertex_buffer(buffer, 0);
    cb->bind_texture(0, image, s);
    cb->draw(3);
    cb->end_render_pass();
    CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
    cb->begin();
    cb->begin_render_pass(pass);
    cb->bind_pipeline(one);
    cb->bind_vertex_buffer(buffer, 0);
    cb->bind_texture(0, nullptr, s);   // (the recording refuses a null image)
    cb->draw(3);
    cb->end_render_pass();
    CHECK(!cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::NotRecorded);
    g::ImageDesc plain;
    plain.extent = {8, 8};
    g::IImage* not_sampled = gd.create_image(plain);
    CHECK(not_sampled != nullptr);
    cb->begin();
    cb->bind_texture(0, not_sampled, s);
    CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
    gd.destroy_image(not_sampled);
    g::SamplerDesc border;
    border.address_u = g::AddressMode::ClampToBorder;
    cb->begin();
    cb->bind_texture(0, image, border);
    CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
    g::TextureView view;
    view.base_level = 1;
    view.level_count = 1;
    cb->begin();
    cb->bind_texture_view(0, image, s, view);
    CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
    view.base_level = 0;   // (the whole image as 2D: taken)
    cb->begin();
    cb->bind_texture_view(0, image, s, view);
    CHECK(cb->end() && gd.submit(cb));
    CHECK(gd.jobs_submitted() > 0);
  }
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

// Passes that keep their colour contents (RenderPassBegin::clear_color false): the background object is the load program, which is also the
// partial render's resume of every pass. The test runs the background upload (the DMA of its uniform block), the kick, and the load program per
// pixel in the USC model with the TPU reading the targets' memory, for an odd-width R8G8B8A8 target and a B8G8R8A8 one, and compares each pixel
// with what write_pixels put there, at the pixel's centre and at its corner (the two readings of x_p / y_p).
void test_load_contents() {
  Rig rig;
  PvrRogueGraphicsDevice gd(rig.board.arena, rig.device);
  CHECK(gd.initialize());
  constexpr uint32_t kW = 13, kH = 5, kStride = 14;
  g::ImageDesc da;
  da.extent = {kW, kH};
  da.format = g::Format::R8G8B8A8Unorm;
  g::ImageDesc db = da;
  db.format = g::Format::B8G8R8A8Unorm;
  g::IImage* a = gd.create_image(da);
  g::IImage* b = gd.create_image(db);
  g::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(a && b && cb);
  if (!a || !b || !cb) return;
  std::vector<uint32_t> pa(kW * kH), pb(kW * kH);
  uint32_t seed = 0x1234567u;
  for (uint32_t i = 0; i < kW * kH; ++i) {
    seed = seed * 1664525u + 1013904223u;
    pa[i] = seed;
    seed = seed * 1664525u + 1013904223u;
    pb[i] = seed;
  }
  CHECK(a->write_pixels(ArrayView<const uint32_t>(pa.data(), pa.size())) && b->write_pixels(ArrayView<const uint32_t>(pb.data(), pb.size())));
  g::RenderPassBegin keep;
  keep.color = a;
  keep.extra_colors[0] = b;
  keep.color_target_count = 2;
  keep.clear_color = false;
  cb->begin();
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  const GdPassRecord pr = gd.last_pass();
  CHECK(pr.partial_background_pixel != 0 && pr.background_pixel == pr.partial_background_pixel &&
        pr.background_upload_code == pr.partial_background_upload_code && pr.background_upload_data == pr.partial_background_upload_data &&
        pr.partial_background_uniforms != 0 && pr.stride_pixels[0] == kStride && pr.stride_pixels[1] == kStride);
  const gpu::ShaderBinary* bin = nullptr;
  uint64_t usc = 0;
  CHECK(gd.background_binary(true, 2, &bin, &usc));
  if (bin == nullptr) return;
  CHECK(code_matches(gd, usc, *bin) && bin->metadata.target[usc_target::kTextureCount] == 2 && bin->metadata.target[usc_target::kCoefficients] == 0 &&
        bin->metadata.target[usc_target::kCoefficientZ] == 0xFFFFFFFFu && bin->metadata.target[usc_target::kPixelOutputFormat] == 3 &&
        pr.partial_background_shared == bin->uniforms.count());

  // The upload: the uniform block DMAed into the common store, its words checked (CONST[0] = 1 / width, 1 / height; each target's texture
  // state as gd_texture_state gives it for a nearest, clamped sampler; the literals).
  const uint32_t count = pr.partial_background_shared;
  const std::vector<uint32_t> block = read_words(gd, pr.partial_background_uniforms, count);
  CHECK(block.size() == count);
  if (block.size() != count) return;
  fakepvr::FakePds up;
  for (uint32_t k = 0; k < count; ++k) up.memory[pr.partial_background_uniforms + 4 * k] = block[k];
  CHECK(run_pds(gd, up, pr.background_upload_data, 4, pr.background_upload_code, 16) == fakepvr::FakePds::Result::Halted);
  g::SamplerDesc nearest;
  nearest.address_u = nearest.address_v = g::AddressMode::ClampToEdge;
  nearest.max_lod = 0;
  uint32_t want_words[2][8] = {};
  CHECK(gd_texture_state({gd.gpu_address(a), kW, kH, kStride, g::Format::R8G8B8A8Unorm}, nearest, ArrayView<uint32_t>(want_words[0])) == GdFailure::None);
  CHECK(gd_texture_state({gd.gpu_address(b), kW, kH, kStride, g::Format::B8G8R8A8Unorm}, nearest, ArrayView<uint32_t>(want_words[1])) == GdFailure::None);
  uint32_t k = 0, textures = 0, constants = 0;
  for (const gpu::ShaderUniform& u : bin->uniforms) {
    CHECK(up.common[k] == block[k]);
    if (u.kind == gpu::ShaderUniform::Kind::Target) {
      const uint32_t unit = usc_uniform::texture_word_sampler(u.bits);
      CHECK(unit < 2 && block[k] == want_words[unit < 2 ? unit : 0][usc_uniform::texture_word_index(u.bits)]);
      ++textures;
    } else if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint32_t want = u.index != 0 ? 0 : u.component == 0 ? fbits(1.0f / kW) : u.component == 1 ? fbits(1.0f / kH) : 0;
      CHECK(block[k] == want);
      ++constants;
    } else {
      CHECK(block[k] == u.bits);
    }
    ++k;
  }
  CHECK(textures == 16 && constants >= 2 && up.common[count] == 0xCDCDCDCDu);
  // The kick: the load program at its USC offset, per pixel.
  {
    fakepvr::FakePds kick;
    CHECK(run_pds(gd, kick, pr.background_pixel, 2, pr.background_pixel + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(kick.doutu.size() == 1 && kick.doutu.size() == 1 && (kick.doutu[0] & 0xFFFFFFFCull) == usc &&
          (kick.doutu[0] >> 33 & 3) == static_cast<uint32_t>(pds_isa::DoutuSampleRate::kInstance));
  }
  // The program per pixel against the targets' memory.
  std::vector<uint8_t> ma(kStride * kH * 4, 0), mb(kStride * kH * 4, 0);
  CHECK(gd.read_gpu(gd.gpu_address(a), ByteView(ma.data(), ma.size())) && gd.read_gpu(gd.gpu_address(b), ByteView(mb.data(), mb.size())));
  auto rgba = [](uint32_t argb) { return (argb >> 16 & 0xFFu) | (argb & 0xFF00u) | (argb & 0xFFu) << 16 | (argb & 0xFF000000u); };
  uint32_t matched = 0;
  for (float corner : {0.5f, 0.0f}) {
    for (uint32_t y = 0; y < kH; ++y) {
      for (uint32_t x = 0; x < kW; ++x) {
        pvrroguetest::UscMachine m;
        for (uint32_t i = 0; i < count; ++i) m.shared[i] = up.common[i];
        m.x = static_cast<float>(x) + corner;
        m.y = static_cast<float>(y) + corner;
        m.memory = ma.data();
        m.memory_base = gd.gpu_address(a);
        m.memory_size = ma.size();
        m.memory2 = mb.data();
        m.memory2_base = gd.gpu_address(b);
        m.memory2_size = mb.size();
        pvrroguetest::UscModel model(m);
        const bool ran = model.run(bin->code.view().data(), static_cast<uint32_t>(bin->code.size()));
        if (!ran) printf("  usc: %s\n", m.error.c_str());
        matched += ran && m.pixout_written[0] && m.pixout_written[1] && m.pixout[0] == rgba(pa[y * kW + x]) && m.pixout[1] == rgba(pb[y * kW + x]);
      }
    }
  }
  CHECK(matched == 2 * kW * kH);
  if (matched != 2 * kW * kH) printf("  %u of %u pixels loaded\n", matched, 2 * kW * kH);

  // A pass that clears: its own background is the clear program, the partial render's resume still loads.
  g::RenderPassBegin clear = keep;
  clear.clear_color = true;
  cb->begin();
  cb->begin_render_pass(clear);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  const GdPassRecord cr = gd.last_pass();
  CHECK(cr.partial_background_pixel != 0 && cr.background_pixel != cr.partial_background_pixel && cr.partial_background_shared == count);
  const gpu::ShaderBinary* clear_bin = nullptr;
  uint64_t clear_usc = 0;
  CHECK(gd.background_binary(false, 2, &clear_bin, &clear_usc) && clear_usc != usc);
  {
    fakepvr::FakePds kick;
    CHECK(run_pds(gd, kick, cr.partial_background_pixel, 2, cr.partial_background_pixel + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(kick.doutu.size() == 1 && (kick.doutu[0] & 0xFFFFFFFCull) == usc);
  }
  // A single target: its own load program; the contents survive a pass with no draw (read back unchanged after the PBE would store them).
  keep.extra_colors[0] = nullptr;
  keep.color_target_count = 1;
  cb->begin();
  cb->begin_render_pass(keep);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  const gpu::ShaderBinary* one = nullptr;
  uint64_t one_usc = 0;
  CHECK(gd.background_binary(true, 1, &one, &one_usc) && one_usc != usc && one->metadata.target[usc_target::kTextureCount] == 1);
  // Multisampled targets cannot keep their contents (their memory holds the samples' average), and their partial renders resume per sample.
  g::ImageDesc dm = da;
  dm.samples = 4;
  g::IImage* ms = gd.create_image(dm);
  CHECK(ms != nullptr);
  g::RenderPassBegin msp;
  msp.color = ms;
  msp.clear_color = false;
  cb->begin();
  cb->begin_render_pass(msp);
  cb->end_render_pass();
  CHECK(cb->end() && !gd.submit(cb) && gd.failure() == GdFailure::Unsupported);
  msp.clear_color = true;
  cb->begin();
  cb->begin_render_pass(msp);
  cb->end_render_pass();
  CHECK(cb->end() && gd.submit(cb));
  {
    const GdPassRecord mr = gd.last_pass();
    fakepvr::FakePds kick;
    CHECK(run_pds(gd, kick, mr.partial_background_pixel, 2, mr.partial_background_pixel + kGdPixelProgramCodeOffset, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(kick.doutu.size() == 1 && (kick.doutu[0] & 0xFFFFFFFCull) == one_usc &&
          (kick.doutu[0] >> 33 & 3) == static_cast<uint32_t>(pds_isa::DoutuSampleRate::kFull));
  }
  gd.destroy_image(ms);
  gd.destroy_command_buffer(cb);
  gd.shutdown();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

int main() {
  test_tables();
  test_setup();
  test_refusals();
  test_draw();
  test_state();
  test_queries();
  test_unaligned_attributes();
  test_multisample();
  test_varyings();
  test_texture_state();
  test_textures();
  test_load_contents();
  if (g_failed) {
    printf("PvrRogueGraphicsDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueGraphicsDeviceTest: all passed\n");
  return 0;
}
