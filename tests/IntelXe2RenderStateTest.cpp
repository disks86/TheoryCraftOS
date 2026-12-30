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
// RESOURCE_BARRIER and Mesa's barrier rules (Xe2Xe3.md 11.1, workaround 18037648410), URB limits (11.5), prefetch padding and
// variable register allocation (11.6). Expected values are worked out here from the document's tables; the field positions are also
// compared with the packet layouts generated from the Commands companion (IntelXe2CommandTables.hpp).
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderState.hpp"

using namespace hardware::intel_xe2;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace bs = barrier_stage;
namespace bc = barrier_cache;

void test_generation() {
  CHECK(render_generation(2001).value() == RenderGeneration::Xe2 && render_generation(2004).value() == RenderGeneration::Xe2);
  CHECK(render_generation(3000).value() == RenderGeneration::Xe3 && render_generation(3005).value() == RenderGeneration::Xe3);
  CHECK(render_generation(3510).value() == RenderGeneration::Xe3P && render_generation(3511).value() == RenderGeneration::Xe3P);
  CHECK(!render_generation(1274).has_value() && !render_generation(0).has_value());
  for (const Xe2GraphicsIp& ip : graphics_ips()) CHECK(render_generation(ip.version).has_value());
}

void test_barrier_encoding() {
  uint32_t buf[8] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(buf)};
  ResourceBarrier b;
  b.wait_stages = bs::kPixel | bs::kDepth;
  b.signal_stages = bs::kColor | bs::kGpgpu;
  b.type = BarrierType::Wait;
  b.caches = bc::kColorFlush | bc::kTextureInvalidate | bc::kConstantInvalidate;
  b.barrier_id = 0x0000123456789AB8ull;
  CHECK(resource_barrier(w, b) && w.size() == 5);
  CHECK(buf[0] == 0xAC000003 && buf[0] == hardware::intel_xe2::cmd::xe2::pkt_resource_barrier::kHeader);
  CHECK(hardware::intel_xe2::cmd::xe2::pkt_resource_barrier::kLength == kResourceBarrierDwords);
  CHECK(buf[1] == ((128u | 64u) | ((2u | 4u) << 12) | (2u << 30)));
  CHECK(buf[2] == ((1u << 23) | (1u << 25) | (1u << 29)));
  CHECK(buf[3] == 0x56789AB8 && buf[4] == 0x1234);
  // Every cache bit at its place (11.1 table): 21 L1 invalidate ... 29 constant.
  const uint32_t bits[] = {bc::kL1DataportInvalidate, bc::kDepthFlush, bc::kColorFlush, bc::kL1DataportUavFlush, bc::kTextureInvalidate,
                           bc::kStateInvalidate, bc::kVertexFetchInvalidate, bc::kAmfs, bc::kConstantInvalidate};
  for (uint32_t i = 0; i < 9; ++i) CHECK(bits[i] == 1u << (21 + i));
  // Refusals: unknown stage or cache bit, misaligned ID, no room.
  Xe2CommandWriter w2{ArrayView<uint32_t>(buf)};
  ResourceBarrier bad = b;
  bad.wait_stages = 8;   // not a stage
  CHECK(!resource_barrier(w2, bad) && !w2.ok() && w2.size() == 0);
  Xe2CommandWriter w3{ArrayView<uint32_t>(buf)};
  bad = b;
  bad.caches |= 1u << 20;
  CHECK(!resource_barrier(w3, bad));
  Xe2CommandWriter w4{ArrayView<uint32_t>(buf)};
  bad = b;
  bad.barrier_id = 0x1004;
  CHECK(!resource_barrier(w4, bad));
  Xe2CommandWriter w5{ArrayView<uint32_t>(buf, 4)};
  CHECK(!resource_barrier(w5, b) && w5.size() == 0);
}

void test_barrier_choice() {
  BarrierRequest r;
  r.signal_stages = bs::kColor;
  r.caches = bc::kColorFlush;
  BarrierDecision d = choose_barrier(r);
  CHECK(d.choice == BarrierChoice::ResourceBarrier && d.barrier.signal_stages == bs::kColor && d.barrier.wait_stages == bs::kTop &&
        d.barrier.type == BarrierType::Immediate && d.barrier.caches == bc::kColorFlush);
  // Anything that needs PIPE_CONTROL keeps it.
  for (int i = 0; i < 5; ++i) {
    BarrierRequest p = r;
    bool* flags[] = {&p.post_sync_write, &p.tile_cache_flush, &p.data_cache_flush, &p.command_streamer_stall, &p.l3_fabric_flush};
    *flags[i] = true;
    CHECK(choose_barrier(p).choice == BarrierChoice::PipeControl);
  }
  // A signal stage of none or top only.
  r.signal_stages = bs::kNone;
  CHECK(choose_barrier(r).choice == BarrierChoice::PipeControl);
  r.signal_stages = bs::kTop;
  CHECK(choose_barrier(r).choice == BarrierChoice::PipeControl);
  r.signal_stages = bs::kTop | bs::kDepth;
  CHECK(choose_barrier(r).choice == BarrierChoice::ResourceBarrier);
  // Geometry dropped when colour is signalled; pixel replaced by colour with GPGPU.
  r.signal_stages = bs::kGeometry | bs::kColor | bs::kRaster;
  r.wait_stages = bs::kPixel;
  d = choose_barrier(r);
  CHECK(d.barrier.signal_stages == (bs::kColor | bs::kRaster) && d.barrier.wait_stages == bs::kPixel);
  r.signal_stages = bs::kGpgpu | bs::kPixel;
  CHECK(choose_barrier(r).barrier.signal_stages == (bs::kGpgpu | bs::kColor));
  // Both: pixel -> colour, then geometry stays (colour was not signalled when geometry was checked) -- the document's order.
  r.signal_stages = bs::kGpgpu | bs::kPixel | bs::kGeometry;
  CHECK(choose_barrier(r).barrier.signal_stages == (bs::kGpgpu | bs::kColor | bs::kGeometry));
  // Workaround 18037648410: vertex-fetch invalidate with GPGPU as the only signal stage adds geometry.
  r.signal_stages = bs::kGpgpu;
  r.caches = bc::kVertexFetchInvalidate;
  CHECK(choose_barrier(r).barrier.signal_stages == (bs::kGpgpu | bs::kGeometry));
  r.caches = bc::kTextureInvalidate;
  CHECK(choose_barrier(r).barrier.signal_stages == bs::kGpgpu);
  r.signal_stages = bs::kGpgpu | bs::kDepth;
  r.caches = bc::kVertexFetchInvalidate;
  CHECK(choose_barrier(r).barrier.signal_stages == (bs::kGpgpu | bs::kDepth));
  // Unknown bits fall back to PIPE_CONTROL.
  r.signal_stages = bs::kColor | 8;
  CHECK(choose_barrier(r).choice == BarrierChoice::PipeControl);
  // The chosen barrier always encodes.
  r.signal_stages = bs::kColor;
  r.caches = bc::kAll;
  uint32_t buf[5];
  Xe2CommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(resource_barrier(w, choose_barrier(r).barrier));
}

void test_urb() {
  using G = RenderGeneration;
  CHECK(urb_limits(G::Xe2, UrbStage::Vertex).min_entries == 64 && urb_limits(G::Xe2, UrbStage::Vertex).max_entries == 4800);
  CHECK(urb_limits(G::Xe3, UrbStage::Vertex).min_entries == 64 && urb_limits(G::Xe3, UrbStage::Vertex).max_entries == 5888);
  CHECK(urb_limits(G::Xe3P, UrbStage::Vertex).min_entries == 128 && urb_limits(G::Xe3P, UrbStage::Vertex).max_entries == 5888);
  CHECK(urb_limits(G::Xe2, UrbStage::Hull).min_entries == 0 && urb_limits(G::Xe3P, UrbStage::Hull).min_entries == 2);
  CHECK(urb_limits(G::Xe2, UrbStage::Domain).min_entries == 50 && urb_limits(G::Xe3, UrbStage::Domain).max_entries == 4480);
  CHECK(urb_limits(G::Xe3P, UrbStage::Domain).min_entries == 128);
  CHECK(urb_limits(G::Xe2, UrbStage::Geometry).min_entries == 2 && urb_limits(G::Xe3P, UrbStage::Geometry).min_entries == 4);
  CHECK(urb_limits(G::Xe2, UrbStage::Task).max_entries == 1548 && urb_limits(G::Xe3P, UrbStage::Task).min_entries == 2);
  CHECK(urb_limits(G::Xe2, UrbStage::Mesh).min_entries == 1 && urb_limits(G::Xe3, UrbStage::Mesh).max_entries == 1952);
  CHECK(urb_limits(G::Xe3P, UrbStage::Mesh).min_entries == 4);
  CHECK(urb_default_kib(G::Xe2) == 768 && urb_default_kib(G::Xe3) == 600 && urb_default_kib(G::Xe3P) == 600);
  CHECK(stage_max_threads(UrbStage::Vertex) == 546 && stage_max_threads(UrbStage::Hull) == 336 &&
        stage_max_threads(UrbStage::Domain) == 546 && stage_max_threads(UrbStage::Geometry) == 336 && kPixelThreadsPerPsd == 64);
  CHECK(prefetch_padding(EngineClass::Render) == 4096 && prefetch_padding(EngineClass::Compute) == 1024 &&
        prefetch_padding(EngineClass::Copy) == 512 && prefetch_padding(EngineClass::Video) == 512);
}

void test_vrt() {
  using G = RenderGeneration;
  // Before Xe3: always 128 registers.
  CHECK(register_blocks(G::Xe2, 0) == 3 && register_blocks(G::Xe2, 256) == 3 && register_blocks(G::Xe2, 40) == 3);
  // Xe3: round up to 32 and pick the smallest allowed; 224 is skipped; more than 256 takes the largest.
  const struct { uint32_t used; uint8_t value; } cases[] = {
      {0, 0}, {1, 0}, {32, 0}, {33, 1}, {64, 1}, {96, 2}, {97, 3}, {128, 3}, {160, 4}, {161, 5}, {192, 5}, {193, 7}, {224, 7},
      {256, 7}, {257, 7}, {1000, 7},
  };
  for (const auto& c : cases) {
    CHECK(register_blocks(G::Xe3, c.used) == c.value);
    CHECK(register_blocks(G::Xe3P, c.used) == c.value);
  }
  CHECK(register_count(0) == 32 && register_count(5) == 192 && register_count(6) == 0 && register_count(7) == 256 && register_count(8) == 0);
  // Mesa's estimate: 10 up to 96 registers, 8 at 128, 6 at 160, 5 at 192, 4 at 256.
  CHECK(threads_per_eu_estimate(0) == 10 && threads_per_eu_estimate(2) == 10 && threads_per_eu_estimate(3) == 8 &&
        threads_per_eu_estimate(4) == 6 && threads_per_eu_estimate(5) == 5 && threads_per_eu_estimate(7) == 4);
  // The field positions, against the xe3 packets of the Commands companion.
  namespace x3 = hardware::intel_xe2::cmd::xe3;
  auto same = [](StateField f, hardware::intel_xe2::cmd::CmdField c) { return f.dword == c.dw && f.shift == c.shift && f.width == c.bits; };
  CHECK(same(register_blocks_field(ShaderState::Vs), x3::pkt_3dstate_vs::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Hs), x3::pkt_3dstate_hs::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Ds), x3::pkt_3dstate_ds::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Gs), x3::pkt_3dstate_gs::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Ps), x3::pkt_3dstate_ps::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Mesh), x3::pkt_3dstate_mesh_shader::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Task), x3::pkt_3dstate_task_shader::kRegistersPerThread));
  const StateField idd = register_blocks_field(ShaderState::InterfaceDescriptor);
  CHECK(idd.dword == 2 && idd.shift == 26 && idd.width == 5);
  // Writing the field keeps the rest of the dword.
  std::vector<uint32_t> gs(10, 0xFFFFFFFFu);
  CHECK(set_register_blocks(ArrayView<uint32_t>(gs.data(), gs.size()), ShaderState::Gs, G::Xe3, 5));
  CHECK(gs[7] == ((0xFFFFFFFFu & ~(0x3Fu << 26)) | (5u << 26)) && gs[6] == 0xFFFFFFFFu);
  std::vector<uint32_t> desc(8, 0);
  CHECK(set_register_blocks(ArrayView<uint32_t>(desc.data(), desc.size()), ShaderState::InterfaceDescriptor, G::Xe3P, 7));
  CHECK(desc[2] == 7u << 26);
  // Refusals: Xe2 has no field, 224 registers, a short state.
  CHECK(!set_register_blocks(ArrayView<uint32_t>(gs.data(), gs.size()), ShaderState::Gs, G::Xe2, 3));
  CHECK(!set_register_blocks(ArrayView<uint32_t>(gs.data(), gs.size()), ShaderState::Gs, G::Xe3, 6));
  CHECK(!set_register_blocks(ArrayView<uint32_t>(gs.data(), 7), ShaderState::Gs, G::Xe3, 1));
  CHECK(!set_register_blocks(ArrayView<uint32_t>(gs.data(), gs.size()), ShaderState::Vs, G::Xe3, 9));
  // Xe3P's 3DSTATE_PS has a second register count for kernel start pointer 1; Xe3's has not.
  namespace x3p = hardware::intel_xe2::cmd::xe3p;
  CHECK(same(register_blocks_field(ShaderState::PsKsp1), x3p::pkt_3dstate_ps::kRegistersPerThreadForKsp1));
  CHECK(same(register_blocks_field(ShaderState::Ps), x3p::pkt_3dstate_ps::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Vs), x3p::pkt_3dstate_vs::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Mesh), x3p::pkt_3dstate_mesh_shader::kRegistersPerThread));
  CHECK(same(register_blocks_field(ShaderState::Task), x3p::pkt_3dstate_task_shader::kRegistersPerThread));
  std::vector<uint32_t> ps(x3p::pkt_3dstate_ps::kLength, 0);
  CHECK(set_register_blocks(ArrayView<uint32_t>(ps.data(), ps.size()), ShaderState::PsKsp1, G::Xe3P, 4));
  CHECK(ps[10] == 4 && ps[3] == 0);
  CHECK(!set_register_blocks(ArrayView<uint32_t>(ps.data(), ps.size()), ShaderState::PsKsp1, G::Xe3, 4));
  CHECK(!set_register_blocks(ArrayView<uint32_t>(ps.data(), 10), ShaderState::PsKsp1, G::Xe3P, 4));
}

}  // namespace

int main() {
  test_generation();
  test_barrier_encoding();
  test_barrier_choice();
  test_urb();
  test_vrt();
  if (g_failed != 0) {
    printf("IntelXe2RenderStateTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2RenderStateTest: all checks passed\n");
  return 0;
}
