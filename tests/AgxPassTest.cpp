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

// One render pass built for a running GPU (Agx.md 10.3 to 10.5, 10.14, 11.1 to 11.7, 17.4) by AgxPassEncoder on the client of the render
// node: the arena (chunks, alignment, a large request, flush into the objects, reset, refusals); a pass with two targets and a depth
// image and three draws, read back the way the hardware reads it: the 240-byte command decoded by the kernel's decoder and its fields
// checked against the tilebuffer layout, the ZLS setup and the tile programs, the VDM stream walked block by block (the pass barrier,
// Mesa's initial PPP record, per draw the VDM state with the vertex USC block, a PPP record parsed back with its Viewport, Region clip,
// indices and fragment shader words, the Index list), every USC block walked (uniform records pointing at the uniforms, textures,
// samplers, Shader at the program), the scissor and depth bias arrays (deduplicated) unpacked, the clear colours in the background
// program's uniforms, and the submit completed by the firmware model; a pass that spills a target (the heap descriptors, u0..u3 of the
// fragment uniforms, the background program's heap record); every refusal and the sticky failure; out of memory at every allocation.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeAgxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSpilledTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTiling.hpp"

using namespace agxrig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t f32(float v) {
  uint32_t b;
  memcpy(&b, &v, 4);
  return b;
}

struct Image {
  AgxImageDesc desc;
  AgxImagePlan plan;
  AgxClientBuffer buffer;
};

bool make_image(AgxClient& client, const char* format, uint32_t width, uint32_t height, uint32_t samples, bool depth, Image* out) {
  const AgxFormatInfo* f = agx_format(format);
  if (!f) return false;
  out->desc.channels = f->channels;
  out->desc.width = width;
  out->desc.height = height;
  out->desc.samples = samples;
  out->desc.renderable = true;
  out->desc.depth_stencil = depth;
  return agx_plan_image(out->desc, &out->plan) == Status::Ok &&
         client.allocate(out->plan.total_bytes, AgxHeapKind::General, false, &out->buffer) == Status::Ok;
}

// The arenas' CPU copies as the walker's GPU memory.
struct Reader final : IAgxStreamReader {
  const AgxArena* a;
  const AgxArena* b;
  bool read(uint64_t gpu, ByteView out) const override {
    ConstByteView v;
    if (!a->view(gpu, out.size(), &v) && !b->view(gpu, out.size(), &v)) return false;
    (void)out.copy_from(v);
    return true;
  }
};

ConstByteView view_of(const AgxArena& general, const AgxArena& usc, uint64_t gpu, uint64_t bytes) {
  ConstByteView v;
  if (general.view(gpu, bytes, &v) || usc.view(gpu, bytes, &v)) return v;
  return ConstByteView();
}

uint32_t le32(ConstByteView v, uint64_t at) {
  uint32_t x = 0;
  memcpy(&x, v.data() + at, 4);
  return x;
}
uint64_t le64(ConstByteView v, uint64_t at) {
  uint64_t x = 0;
  memcpy(&x, v.data() + at, 8);
  return x;
}

// The USC records of a block: (kind, address of the uniform/texture/sampler data or the Shader's code offset).
struct UscSummary {
  std::vector<AgxUscRecord> kinds;
  std::vector<uint64_t> uniform_addresses;
  std::vector<uint32_t> uniform_halves;
  uint32_t code = 0;
};
UscSummary walk_usc(ConstByteView block) {
  UscSummary s;
  uint32_t bytes = 0;
  const Status status = agx_walk_usc(block, [&](const AgxUscEntry& e, ConstByteView record) {
    s.kinds.push_back(e.kind);
    if (e.kind == AgxUscRecord::Uniform) {
      cs::USCUniform u;
      if (cs::unpack(record, &u)) {
        s.uniform_addresses.push_back(u.buffer);
        s.uniform_halves.push_back(static_cast<uint32_t>(u.size_halfs));
      }
    }
    if (e.kind == AgxUscRecord::Shader) {
      cs::USCShader sh;
      if (cs::unpack(record, &sh)) s.code = static_cast<uint32_t>(sh.code);
    }
    return true;
  }, &bytes);
  if (status != Status::Ok) s.kinds.clear();
  return s;
}

void test_arena(Rig& rig, AgxClient& client) {
  AgxArena arena(rig.arena, client, AgxHeapKind::General, 64 * 1024);
  ByteView a, b, big;
  uint64_t ga = 0, gb = 0, gbig = 0;
  CHECK(arena.allocate(10, 4, &a, &ga) == Status::Ok && a.size() == 10 && ga >= client.plan().user_start);
  CHECK(arena.allocate(100, 256, &b, &gb) == Status::Ok && gb % 256 == 0 && gb >= ga + 10 && arena.chunk_count() == 1);
  CHECK(arena.allocate(200 * 1024, 16, &big, &gbig) == Status::Ok && arena.chunk_count() == 2 && big.size() == 200 * 1024);
  a.fill(0x5A);
  big[200 * 1024 - 1] = 7;
  CHECK(arena.flush() == Status::Ok);
  ConstByteView v;
  CHECK(arena.view(ga, 10, &v) && v[9] == 0x5A && !arena.view(ga, 1 << 20, &v) && !arena.view(1, 1, &v));
  CHECK(arena.used() == gb - ga + 100 + 200 * 1024);
  ByteView none;
  uint64_t gnone = 1;
  CHECK(arena.allocate(0, 4, &none, &gnone) == Status::Invalid && gnone == 0 && arena.allocate(4, 3, &none, &gnone) == Status::Invalid &&
        arena.allocate(4, 32768, &none, &gnone) == Status::Invalid);
  // reset: the same memory again, zeroed.
  arena.reset();
  CHECK(arena.used() == 0 && arena.chunk_count() == 2);
  ByteView again;
  uint64_t gagain = 0;
  CHECK(arena.allocate(10, 4, &again, &gagain) == Status::Ok && gagain == ga && again[0] == 0);
  arena.release();
  CHECK(arena.chunk_count() == 0);
}

struct PassRig {
  Rig& rig;
  AgxClient& client;
  AgxArena general, usc;
  Image color0, color1, depth;
  uint64_t vertex_code = 0, fragment_code = 0;
  uint32_t vertex_offset = 0, fragment_offset = 0;
  std::vector<uint8_t> vertex_uniforms, fragment_uniforms, textures, samplers, cf;
  PassRig(Rig& r, AgxClient& c) : rig(r), client(c), general(r.arena, c, AgxHeapKind::General), usc(r.arena, c, AgxHeapKind::Usc) {}
};

AgxPassSetup two_targets(PassRig& p) {
  AgxPassSetup s;
  s.width = 100;
  s.height = 60;
  const struct {
    const char* name;
    Image* image;
  } targets[] = {{"R8G8B8A8_UNORM", &p.color0}, {"B8G8R8A8_UNORM", &p.color1}};
  for (uint32_t i = 0; i < 2; ++i) {
    AgxPassTarget& t = s.targets[i];
    t.format = agx_format(targets[i].name);
    t.desc = &targets[i].image->desc;
    t.plan = &targets[i].image->plan;
    t.address = targets[i].image->buffer.gpu;
  }
  s.targets[0].op = AgxBackgroundOp::Clear;
  s.targets[0].clear[0] = f32(0.25f);
  s.targets[0].clear[1] = f32(0.5f);
  s.targets[0].clear[2] = f32(0.75f);
  s.targets[0].clear[3] = f32(1.0f);
  s.targets[1].op = AgxBackgroundOp::Load;
  s.zls.depth = {true, &p.depth.desc, &p.depth.plan, p.depth.buffer.gpu, 0, 0, false, true};
  s.zls.depth_clear = f32(1.0f);
  return s;
}

AgxPassDraw a_draw(PassRig& p, uint32_t vx, uint32_t count) {
  AgxPassDraw d;
  d.vertex_code = p.vertex_offset;
  d.vertex_general_halves = 32;
  d.vertex_uniforms = ConstByteView(p.vertex_uniforms.data(), p.vertex_uniforms.size());
  d.vertex_outputs = 8;
  d.vertex_unknown.flat_shading_control = cs::VDMVertex::k2;
  d.fragment_code = p.fragment_offset;
  d.fragment_general_halves = 24;
  d.fragment_uniforms = ConstByteView(p.fragment_uniforms.data(), p.fragment_uniforms.size());
  d.textures = ConstByteView(p.textures.data(), p.textures.size());
  d.samplers = ConstByteView(p.samplers.data(), p.samplers.size());
  d.cf_bindings = ConstByteView(p.cf.data(), p.cf.size());
  d.cf_binding_count = 1;
  AgxFragmentFacts facts;
  facts.writes_tilebuffer = true;
  AgxDrawRaster raster;
  CHECK(agx_pipeline_ppp(d.raster, facts, raster, &d.ppp) == Status::Ok);
  d.viewport = {f32(float(vx)), f32(0), f32(50), f32(60), f32(0), f32(1)};
  d.draw.count = count;
  d.draw.start = 3;
  return d;
}

void prepare(PassRig& p) {
  CHECK(make_image(p.client, "R8G8B8A8_UNORM", 100, 60, 1, false, &p.color0));
  CHECK(make_image(p.client, "B8G8R8A8_UNORM", 128, 64, 1, false, &p.color1));
  CHECK(make_image(p.client, "Z32_FLOAT", 100, 60, 1, true, &p.depth));
  const uint8_t code[16] = {0x8e, 0x00};   // not run: the tests read the blocks, the firmware model completes the work
  CHECK(p.usc.upload(ConstByteView(code, sizeof(code)), 128, &p.vertex_code) == Status::Ok &&
        p.usc.upload(ConstByteView(code, sizeof(code)), 128, &p.fragment_code) == Status::Ok);
  CHECK(p.client.usc_offset(p.vertex_code, &p.vertex_offset) && p.client.usc_offset(p.fragment_code, &p.fragment_offset) && p.vertex_offset != 0);
  p.vertex_uniforms.assign(2 * 140, 0);   // 140 halves: three uniform records
  for (size_t i = 0; i < p.vertex_uniforms.size(); ++i) p.vertex_uniforms[i] = static_cast<uint8_t>(i);
  p.fragment_uniforms.assign(32, 0x11);
  p.textures.assign(2 * kAgxDescriptorBytes, 0x22);
  p.samplers.assign(kAgxSamplerBytes, 0x33);
  AgxCoefficientBinding binding;
  binding.components = 4;
  p.cf.assign(64, 0);
  uint32_t bytes = 0;
  CHECK(agx_write_cf_bindings(5, 5, ArrayView<const AgxCoefficientBinding>(&binding, 1), ByteView(p.cf.data(), p.cf.size()), &bytes) == Status::Ok);
  p.cf.resize(bytes);
}

void test_pass(Rig& rig, AgxClient& client) {
  PassRig p(rig, client);
  prepare(p);
  AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
  const AgxPassSetup setup = two_targets(p);
  CHECK(pass.begin(setup) == Status::Ok);
  AgxPassDraw d0 = a_draw(p, 0, 3);
  AgxPassDraw d1 = a_draw(p, 0, 6);         // the same scissor and bias: no new records
  AgxPassDraw d2 = a_draw(p, 50, 9);        // another viewport, a scissor, a depth bias
  d2.has_scissor = true;
  d2.scissor = {60, 10, 20, 30};
  d2.raster.depth_bias = true;
  d2.raster.depth_bias_constant = f32(2.0f);
  d2.draw.indexed = true;
  d2.draw.index_size = cs::IndexSize::kU16;
  d2.draw.index_buffer = p.color1.buffer.gpu;
  d2.draw.index_buffer_bytes = 18;
  d2.draw.restart = true;
  CHECK(pass.draw(d0) == Status::Ok && pass.draw(d1) == Status::Ok && pass.draw(d2) == Status::Ok);
  ByteBuffer cmdbuf(rig.arena);
  CHECK(pass.finish(cmdbuf) == Status::Ok && cmdbuf.size() == 248);
  CHECK(pass.finish(cmdbuf) == Status::Invalid && pass.draw(d0) == Status::Invalid && cmdbuf.size() == 248);
  const AgxPassInfo& info = pass.info();
  CHECK(info.draws == 3 && info.scissors == 2 && info.depth_biases == 2);

  // The command as the kernel reads it.
  AgxSubmitPlan plan;
  AgxSubmitLimits limits;
  limits.chip_clusters = client.params().num_clusters_total;
  limits.g14x = client.chip_class() == ChipClass::G14X;
  CHECK(agx_parse_submit(cmdbuf.view(), limits, &plan) == Status::Ok && plan.renders() == 1);
  const AgxRenderCommand c = agx_decode_render_command(cmdbuf.view().subview(8));
  AgxTileInfo tiles;
  CHECK(agx_validate_render_command(c, limits.chip_clusters, limits.g14x, &tiles) == Status::Ok);
  CHECK(c.width == 100 && c.height == 60 && c.layers == 1 && c.samples == 1 && c.flags == tiling::kFlagProcessEmptyTiles);
  CHECK(c.utile_width == info.layout.utile_width_px && c.utile_height == info.layout.utile_height_px && c.sample_size == info.layout.sample_size);
  CHECK(c.isp_merge_upper_x == agx_merge_upper(100) && c.isp_merge_upper_y == agx_merge_upper(60) && c.ppp_ctrl == kAgxPppControl &&
        c.ppp_multisamplectl == kAgxSamplePositions1x);
  CHECK(c.vdm_ctrl_stream_base == info.stream && c.isp_scissor_base == info.scissor_array && c.isp_dbias_base == info.dbias_array);
  CHECK(c.isp_oclqry_base == 0 && c.sampler_heap == 0 && c.vertex_helper.binary == 0 && c.fragment_helper.binary == 0);
  AgxZlsSetup zls;
  CHECK(agx_zls_setup(setup.zls, &zls) == Status::Ok && c.zls_ctrl == zls.zls_ctrl && c.depth.base == zls.depth.base && c.depth.stride == zls.depth.stride &&
        c.isp_zls_pixels == zls.isp_zls_pixels && c.isp_bgobjdepth == f32(1.0f) && c.isp_bgobjvals == zls.isp_bgobjvals);
  // The tile programs' blocks: address fields with the flag bit; each a USC block of its kind.
  uint32_t offset = 0;
  CHECK(client.usc_offset(info.bg, &offset) && c.bg.usc == (offset | kAgxTileProgramFlag));
  CHECK(client.usc_offset(info.eot, &offset) && c.eot.usc == (offset | kAgxTileProgramFlag));
  CHECK(client.usc_offset(info.partial_bg, &offset) && c.partial_bg.usc == (offset | kAgxTileProgramFlag));
  CHECK(client.usc_offset(info.partial_eot, &offset) && c.partial_eot.usc == (offset | kAgxTileProgramFlag));
  CHECK(c.bg.rsrc_spec != 0 && c.eot.rsrc_spec != 0);
  // The background program clears target 0 from its uniforms: the four words at the first uniform record's address.
  const UscSummary bg = walk_usc(view_of(p.general, p.usc, info.bg, 256));
  CHECK(!bg.kinds.empty() && !bg.uniform_addresses.empty() && bg.code != 0);
  if (!bg.uniform_addresses.empty()) {
    const ConstByteView clears = view_of(p.general, p.usc, bg.uniform_addresses[0], 16);
    CHECK(clears.size() == 16 && le32(clears, 0) == f32(0.25f) && le32(clears, 12) == f32(1.0f));
  }

  // The stream.
  Reader reader;
  reader.a = &p.general;
  reader.b = &p.usc;
  AgxWalkLimits walk;
  std::vector<AgxStreamBlock> blocks;
  CHECK(agx_walk_stream(reader, AgxDataMaster::Vdm, info.stream, walk, [&](const AgxStreamBlock& b) {
          blocks.push_back(b);
          return true;
        }) == Status::Ok);
  CHECK(blocks.size() == 2 + 3 * 3 + 1);
  if (blocks.size() == 12) {
    CHECK(blocks[0].kind == AgxBlockKind::VdmBarrier && blocks[0].word0 == kAgxVdmBarrierPassStart);
    CHECK(blocks[1].kind == AgxBlockKind::PppState);
    AgxPppState initial;
    CHECK(agx_ppp_read(view_of(p.general, p.usc, blocks[1].target, blocks[1].ppp_words * 4), &initial) == Status::Ok && initial.has_w_clamp &&
          initial.w_clamp == kAgxWClampDefault && !initial.has_viewport);
    const AgxPassDraw* draws[3] = {&d0, &d1, &d2};
    for (uint32_t i = 0; i < 3; ++i) {
      const AgxStreamBlock& state = blocks[2 + 3 * i];
      const AgxStreamBlock& ppp = blocks[3 + 3 * i];
      const AgxStreamBlock& draw = blocks[4 + 3 * i];
      CHECK(state.kind == AgxBlockKind::VdmState && state.state.has_vertex_shader && state.state.has_outputs && state.state.output_count == 8 &&
            state.state.counts.uniform_halves == 192 &&   // 140 halves, counted in groups of 64
            state.state.has_vertex_unknown &&
            state.state.vertex_unknown.flat_shading_control == cs::VDMVertex::k2 && state.state.has_restart_index == (i == 2));
      if (i == 2) CHECK(state.state.restart_index == 0xFFFF);
      // The vertex block: three uniform records of 64, 64 and 12 halves over the uniforms, the Shared, Shader and Registers records.
      const UscSummary vb = walk_usc(view_of(p.general, p.usc, client.plan().usc_base + state.state.pipeline, 256));
      CHECK(vb.code == p.vertex_offset && vb.uniform_addresses.size() == 3 && vb.kinds.size() == 7);
      if (vb.uniform_addresses.size() == 3) {
        CHECK(vb.uniform_halves[0] == 64 && vb.uniform_halves[2] == 12 && vb.uniform_addresses[1] == vb.uniform_addresses[0] + 128);
        const ConstByteView u = view_of(p.general, p.usc, vb.uniform_addresses[0], 280);
        CHECK(u.size() == 280 && memcmp(u.data(), p.vertex_uniforms.data(), 280) == 0);
      }
      CHECK(ppp.kind == AgxBlockKind::PppState);
      AgxPppState s;
      CHECK(agx_ppp_read(view_of(p.general, p.usc, ppp.target, ppp.ppp_words * 4), &s) == Status::Ok);
      cs::Viewport vp;
      agx_viewport_record(draws[i]->viewport, &vp);
      CHECK(s.has_viewport && s.viewport_count == 1 && s.viewport[0].translate_x == vp.translate_x && s.viewport[0].scale_y == vp.scale_y);
      CHECK(s.has_region_clip && s.has_depth_bias_scissor && s.depth_bias_scissor.scissor == (i == 2 ? 1u : 0u) &&
            s.depth_bias_scissor.depth_bias == (i == 2 ? 1u : 0u));
      CHECK(s.has_fragment_control && s.has_cull && s.has_fragment_shader && s.fragment_shader_0.cf_binding_count == 1 &&
            s.fragment_shader_0.texture_state_register_count != 0 && s.fragment_shader_0.sampler_state_register_count == cs::SamplerStates::k4Compact);
      // The fragment block and the coefficient table it names.
      const UscSummary fb = walk_usc(view_of(p.general, p.usc, client.plan().usc_base + s.fragment_shader_1.pipeline, 256));
      CHECK(fb.code == p.fragment_offset && fb.uniform_addresses.size() == 1 && fb.kinds.size() == 8);
      const ConstByteView table = view_of(p.general, p.usc, client.plan().usc_base + s.fragment_shader_2.cf_bindings, p.cf.size());
      CHECK(table.size() == p.cf.size() && memcmp(table.data(), p.cf.data(), p.cf.size()) == 0);
      CHECK(draw.kind == AgxBlockKind::IndexList && draw.draw.count == draws[i]->draw.count && draw.draw.indexed == (i == 2));
    }
    CHECK(blocks[11].kind == AgxBlockKind::Terminate);
  }
  // The scissor array: the whole viewport over the pass, then the second viewport cut by the scissor; the depth bias array: none, then 2.0.
  const ConstByteView scissors = view_of(p.general, p.usc, info.scissor_array, 2 * cs::Scissor::kBytes);
  cs::Scissor s0, s1;
  CHECK(scissors.size() == 32 && cs::unpack(scissors.first(16), &s0) && cs::unpack(scissors.subview(16, 16), &s1));
  CHECK(s0.min_x == 0 && s0.max_x == 50 && s0.max_y == 60 && s1.min_x == 60 && s1.max_x == 80 && s1.min_y == 10 && s1.max_y == 40);
  const ConstByteView biases = view_of(p.general, p.usc, info.dbias_array, 2 * cs::DepthBias::kBytes);
  CHECK(biases.size() == 24 && le32(biases, 0) == 0 && le32(biases, 12) == f32(2.0f));

  // The flushed bytes reached the objects, and the firmware model completes the submit.
  {
    FirmwareThread firmware(rig);
    CHECK(client.submit(cmdbuf.view()) == Status::Ok);
  }
  for (Image* image : {&p.color0, &p.color1, &p.depth}) client.release(image->buffer);
}

void test_spill(Rig& rig, AgxClient& client) {
  // Eight 4x multisampled RGBA8 targets: the last one does not fit the tilebuffer (32 bytes x 256 x 4 > 32767).
  PassRig p(rig, client);
  prepare(p);
  Image targets[8];
  AgxPassSetup s;
  s.width = 32;
  s.height = 32;
  s.samples = 4;
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK(make_image(client, "R8G8B8A8_UNORM", 32, 32, 4, false, &targets[i]));
    s.targets[i].format = agx_format("R8G8B8A8_UNORM");
    s.targets[i].desc = &targets[i].desc;
    s.targets[i].plan = &targets[i].plan;
    s.targets[i].address = targets[i].buffer.gpu;
    s.targets[i].op = AgxBackgroundOp::Clear;
  }
  AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
  CHECK(pass.begin(s) == Status::Ok && pass.info().layout.spilled[7] && !pass.info().layout.spilled[0]);
  AgxPassDraw d = a_draw(p, 0, 3);
  CHECK(pass.draw(d) == Status::Ok);
  ByteBuffer cmdbuf(rig.arena);
  CHECK(pass.finish(cmdbuf) == Status::Ok);
  // The fragment block's uniforms start with the heap's address; the heap holds target 7's pair.
  Reader reader;
  reader.a = &p.general;
  reader.b = &p.usc;
  uint64_t fragment_block = 0;
  CHECK(agx_walk_stream(reader, AgxDataMaster::Vdm, pass.info().stream, AgxWalkLimits(), [&](const AgxStreamBlock& b) {
          if (b.kind == AgxBlockKind::PppState) {
            AgxPppState st;
            if (agx_ppp_read(view_of(p.general, p.usc, b.target, b.ppp_words * 4), &st) == Status::Ok && st.has_fragment_shader)
              fragment_block = client.plan().usc_base + st.fragment_shader_1.pipeline;
          }
          return true;
        }) == Status::Ok);
  const UscSummary fb = walk_usc(view_of(p.general, p.usc, fragment_block, 256));
  CHECK(fb.uniform_addresses.size() == 1);
  if (!fb.uniform_addresses.empty()) {
    const ConstByteView u = view_of(p.general, p.usc, fb.uniform_addresses[0], 32);
    const uint64_t heap = le64(u, 0);
    CHECK(heap != 0 && le32(u, 8) == 0x11111111u);
    uint8_t expected[kAgxSpillEntryBytes] = {};
    AgxView view;
    view.dimension = cs::TextureDimension::k2DMultisampled;
    view.format = agx_format("R8G8B8A8_UNORM");
    CHECK(agx_spilled_target_descriptors(targets[7].desc, targets[7].plan, targets[7].buffer.gpu, view, ByteView(expected, sizeof(expected))) == Status::Ok);
    const ConstByteView entry = view_of(p.general, p.usc, heap + agx_spill_texture_offset(7), kAgxSpillEntryBytes);
    CHECK(entry.size() == kAgxSpillEntryBytes && memcmp(entry.data(), expected, sizeof(expected)) == 0);
    // The background program clears the spilled target through the heap: its block loads u0..u3 from the pointer to the heap.
    const UscSummary bg = walk_usc(view_of(p.general, p.usc, pass.info().bg, 256));
    CHECK(!bg.uniform_addresses.empty() && bg.uniform_halves[0] == 4 && le64(view_of(p.general, p.usc, bg.uniform_addresses[0], 8), 0) == heap);
  }
  // A fragment program without uniforms cannot read the heap.
  AgxPassEncoder bad(rig.arena, client, p.general, p.usc);
  CHECK(bad.begin(s) == Status::Ok);
  d.fragment_uniforms = ConstByteView();
  CHECK(bad.draw(d) == Status::Invalid);
  for (Image& image : targets) client.release(image.buffer);
  for (Image* image : {&p.color0, &p.color1, &p.depth}) client.release(image->buffer);
}

void test_refusals(Rig& rig, AgxClient& client) {
  PassRig p(rig, client);
  prepare(p);
  AgxPassSetup s = two_targets(p);
  ByteBuffer cmdbuf(rig.arena);
  {
    AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
    CHECK(pass.draw(a_draw(p, 0, 3)) == Status::Invalid && pass.finish(cmdbuf) == Status::Invalid);   // not begun: and it sticks
    CHECK(pass.begin(s) == Status::Invalid && pass.status() == Status::Invalid);
  }
  const auto refused = [&](const AgxPassSetup& setup) {
    AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
    return pass.begin(setup);
  };
  AgxPassSetup t = s;
  t.width = 0;
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.height = 16385;
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.samples = 4;   // the targets have one sample
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.targets[0].format = agx_format("B5G6R5_UNORM");   // another channel code than the image
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.width = 129;   // larger than target 0
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.targets[1].level = 1;
  CHECK(refused(t) == Status::Invalid);
  t = s;
  t.targets[0].address = 0;
  CHECK(refused(t) == Status::Invalid);
  const auto draw_refused = [&](const AgxPassDraw& d) {
    AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
    CHECK(pass.begin(s) == Status::Ok);
    const Status status = pass.draw(d);
    CHECK(pass.finish(cmdbuf) == status || status == Status::Ok);
    return status;
  };
  AgxPassDraw d = a_draw(p, 0, 3);
  d.vertex_code = 0;
  CHECK(draw_refused(d) == Status::Invalid);
  d = a_draw(p, 0, 3);
  d.vertex_uniforms = ConstByteView(p.vertex_uniforms.data(), 3);
  CHECK(draw_refused(d) == Status::Invalid);
  d = a_draw(p, 0, 3);
  std::vector<uint8_t> many(17 * kAgxSamplerBytes, 0);
  d.samplers = ConstByteView(many.data(), many.size());
  CHECK(draw_refused(d) == Status::Invalid);
  d = a_draw(p, 0, 3);
  d.textures = ConstByteView(p.textures.data(), 5);
  CHECK(draw_refused(d) == Status::Invalid);
  d = a_draw(p, 0, 3);
  d.draw.instances = 0;   // the Index list refuses it
  CHECK(draw_refused(d) == Status::Invalid);
  d = a_draw(p, 0, 3);
  d.raster.depth_bias = true;
  AgxPassSetup u = s;
  u.depth_unorm_bits = 12;
  {
    AgxPassEncoder pass(rig.arena, client, p.general, p.usc);
    CHECK(pass.begin(u) == Status::Ok && pass.draw(d) == Status::Invalid && pass.finish(cmdbuf) == Status::Invalid);
  }
  CHECK(cmdbuf.size() == 0);
  for (Image* image : {&p.color0, &p.color1, &p.depth}) client.release(image->buffer);
}

void test_out_of_memory(Rig& rig, AgxClient& client) {
  PassRig p(rig, client);
  prepare(p);
  const uint32_t buffers = client.live_buffers();
  for (uint32_t n = 0;; ++n) {
    AgxArena general(rig.arena, client, AgxHeapKind::General), usc(rig.arena, client, AgxHeapKind::Usc);
    ByteBuffer cmdbuf(rig.arena);
    rig.arena.fail_after(n);
    Status status = Status::Ok;
    {
      AgxPassEncoder pass(rig.arena, client, general, usc);
      const AgxPassSetup s = two_targets(p);
      status = pass.begin(s);
      if (status == Status::Ok) status = pass.draw(a_draw(p, 0, 3));
      if (status == Status::Ok) status = pass.finish(cmdbuf);
    }
    rig.arena.clear_failures();
    general.release();
    usc.release();
    CHECK(client.live_buffers() == buffers);
    if (status == Status::Ok) {
      CHECK(cmdbuf.size() == 248);
      break;
    }
    CHECK(status == Status::OutOfMemory);
    if (n > 2000) {
      CHECK(false);
      break;
    }
  }
  for (Image* image : {&p.color0, &p.color1, &p.depth}) client.release(image->buffer);
}

void run(const Combo& combo) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    CHECK(client->open() == Status::Ok);
    test_arena(rig, *client);
    test_pass(rig, *client);
    test_spill(rig, *client);
    test_refusals(rig, *client);
    test_out_of_memory(rig, *client);
    CHECK(client->live_buffers() == 0);
    client->close();
  }
  rig.device.reap();
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

}  // namespace

int main() {
  for (const Combo& combo : kCombos) run(combo);
  if (g_failed) {
    printf("AgxPassTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxPassTest: all passed\n");
  return 0;
}
