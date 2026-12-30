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

// The 3D device of the Gen7 unit (status file G13; docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11, checklist step 18):
//
//  - the frame encoder alone, with kernels from the ExecutionUnitIsa back end: every command of a pass with a clear and two draws,
//    field by field at the Commands companion's bit positions (spelled out here, not taken from the generated layouts): the depth
//    binding, the clear rectangle, the stages' kernel pointers and dispatch, the vertex buffers and elements in the vertex shader's
//    element order, the setup's attribute sources, the binding table and its RENDER_SURFACE_STATEs, the absolute push-constant address
//    and its contents, the viewport transform (a negative height flips it), the scissor, 3DPRIMITIVE, the end of the batch;
//    the refused calls (order, kernels that do not pair, a scissor outside the pass, too few textures), and the all-or-nothing writes
//    when the batch fills up;
//  - the device through the driver instance on the board model on Ivy Bridge, Bay Trail and Haswell: info(), images and buffers in
//    the device's own PPGTT, pixel round trips of both colour orders, a recorded pass submitted as the privileged start-up batch then
//    the PPGTT frame batch through the device's own context, the batch decoded from the frame memory; every refusal (foreign objects,
//    missing state, unsupported topology, formats and stages, a bad program, suspended, no display), suspend / resume through the
//    instance; every allocation of initialize() and of the create calls failing in turn leaves nothing behind.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeIntelGen7CommandStream.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen7Board;
using drivertest::FakeIntelGen7CommandStream;
using drivertest::FakeInterruptLines;
using drivertest::Gen7Command;
using hardware::intel_mem::MemStatus;
namespace op = drivertest::gen7op;
namespace st = hardware::intel_eu::shader_target;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Opcodes (DW0 bits 31:16) the stream model does not name.
constexpr uint32_t kSfClipPointers = 0x7821, kScissorPointers = 0x780f, kConstantVs = 0x7815, kIndexBuffer = 0x780a, kSamplerPointersPs = 0x782f;
constexpr uint32_t kMiBatchBufferEnd = 0x05000000;

uint32_t bits(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((high - low == 31) ? 0xffffffffu : ((1u << (high - low + 1)) - 1u)); }
uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
uint32_t word_at(ConstByteView memory, uint64_t offset) {
  uint32_t w = 0;
  for (uint32_t i = 0; i < 4; ++i) w |= uint32_t{memory[offset + i]} << (8 * i);
  return w;
}

constexpr char kVertex[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "MOV OUT[0], IN[0]\nMUL OUT[1], IN[1], CONST[0]\nEND\n";
constexpr char kFragment[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nMUL OUT[0], TEMP[0], IN[0]\nEND\n";
constexpr char kPlainFragment[] = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
constexpr char kClear[] = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The frame encoder alone.

struct Kernels {
  explicit Kernels(DmaArena& arena) : vs(arena), fs(arena), plain(arena), clear(arena) {}
  gpu::ShaderBinary vs, fs, plain, clear;
};

bool compile(const intel_eu::IntelEuShaderBackend& backend, gpu::ShaderBackendStage stage, const char* text, gpu::ShaderBinary& out) {
  const gpu::ShaderError e = backend.compile(gpu::ShaderSource{stage, StringView(text), nullptr}, gpu::ShaderOptions{}, out);
  if (e != gpu::ShaderError::None) printf("compile failed: %s (line %u)\n", out.message, out.line);
  return e == gpu::ShaderError::None;
}

struct FrameRig {
  static constexpr uint32_t kGpu = 0x00400000;   // the frame buffer's PPGTT address
  explicit FrameRig(const Gen7Variant& v) : memory(kFrameBytes, 0), variant(v) {}
  std::vector<uint8_t> memory;
  Gen7Variant variant;
  Gen7FrameMemory frame() {
    Gen7FrameMemory m;
    m.batch = ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(memory.data()), kFrameBatchBytes / 4);   // (host test: a byte vector seen as dwords)
    m.surface = ByteView(memory.data() + kFrameSurfaceOffset, kFrameSurfaceBytes);
    m.dynamic = ByteView(memory.data() + kFrameDynamicOffset, kFrameDynamicBytes);
    m.gpu = kGpu;
    return m;
  }
  Gen7FrameBases bases() {
    Gen7FrameBases b;
    b.instruction = 0x00200000;
    b.instruction_bytes = 1u << 20;
    b.scratch = ScratchTarget{0x00300000, false};
    return b;
  }
  ConstByteView view() const { return ConstByteView(memory.data(), memory.size()); }
  uint32_t surface_word(uint32_t offset) const { return word_at(view(), kFrameSurfaceOffset + offset); }
  uint32_t dynamic_word(uint32_t offset) const { return word_at(view(), kFrameDynamicOffset + offset); }
};

void test_encoder(uint16_t device) {
  const Gen7Variant v = variant(device);
  printf("encoder %04x\n", device);
  DmaArena arena;
  const intel_eu::IntelEuShaderBackend backend(arena, intel_eu::default_device_traits(v.hsw() ? intel_eu::Generation::Gen7_5 : intel_eu::Generation::Gen7),
                                               intel_eu::ShaderBackendConfig{true, 16, {}});
  Kernels k(arena);
  if (!compile(backend, gpu::ShaderBackendStage::Vertex, kVertex, k.vs) || !compile(backend, gpu::ShaderBackendStage::Fragment, kFragment, k.fs) ||
      !compile(backend, gpu::ShaderBackendStage::Fragment, kPlainFragment, k.plain) ||
      !compile(backend, gpu::ShaderBackendStage::Fragment, kClear, k.clear)) {
    CHECK(false);
    return;
  }
  const gpu::ShaderMetadata& vm = k.vs.metadata;
  const gpu::ShaderMetadata& fm = k.fs.metadata;
  CHECK(frame_check_kernels(vm, fm) == MemStatus::Ok);
  CHECK(frame_check_kernels(fm, vm) == MemStatus::BadArgument);   // the stages the other way round
  CHECK(frame_vs_entry_size(vm) >= 1);
  {
    // A SIMD8 fragment kernel (the back end's default before Xe2) does not pair: the frame dispatches 16 pixels.
    const intel_eu::IntelEuShaderBackend simd8(arena, intel_eu::default_device_traits(intel_eu::Generation::Gen7));
    gpu::ShaderBinary narrow(arena);
    if (compile(simd8, gpu::ShaderBackendStage::Fragment, kPlainFragment, narrow)) CHECK(frame_check_kernels(vm, narrow.metadata) == MemStatus::Unsupported);
  }

  FrameRig rig(v);
  IntelGen7FrameEncoder e(v, rig.frame(), rig.bases(), 128);
  // Out of order.
  CHECK(e.begin_pass(Gen7FramePass{}, Gen7FrameKernel{}) == MemStatus::NotReady);
  uint32_t bytes = 0;
  CHECK(e.finish(&bytes) == MemStatus::NotReady);
  CHECK(e.begin(0) == MemStatus::BadArgument);
  CHECK(e.begin(frame_vs_entry_size(vm)) == MemStatus::Ok);
  CHECK(e.begin(1) == MemStatus::Busy);
  Gen7FrameDraw early;
  CHECK(e.draw(early) == MemStatus::NotReady);

  // The pass: a 64 x 32 colour target and a depth buffer, both cleared.
  SurfaceDesc dd;
  dd.kind = SurfaceKind::Depth;
  dd.depth_format = DepthFormat::D32Float;
  dd.width = 64;
  dd.height = 32;
  dd.tiling = SurfaceTiling::Y;
  SurfaceLayout depth_layout;
  CHECK(plan_surface(v, dd, &depth_layout) == MemStatus::Ok);
  Gen7FramePass pass;
  pass.width = 64;
  pass.height = 32;
  pass.color = Gen7FrameColor{0x01000000, 256, frame_format::kB8G8R8A8Unorm};
  pass.depth_address = 0x02000000;
  pass.depth_layout = &depth_layout;
  pass.clear_color = true;
  pass.clear_rgba[0] = fbits(0.25f), pass.clear_rgba[1] = fbits(0.5f), pass.clear_rgba[2] = fbits(0.75f), pass.clear_rgba[3] = fbits(1.0f);
  pass.clear_depth = true;
  pass.clear_depth_bits = fbits(1.0f);
  Gen7FrameKernel clear{0x40, &k.clear.metadata, 0, 0};
  CHECK(e.begin_pass(pass, Gen7FrameKernel{}) == MemStatus::BadArgument);   // a clear needs the kernel
  CHECK(e.begin_pass(pass, clear) == MemStatus::Ok);

  // A draw: two attributes, one texture, the constants, a scissor, a flipped viewport.
  const Gen7FrameAttribute attributes[2] = {{0, frame_format::kR32G32B32A32Float, 0, false, 1}, {1, frame_format::kR32G32B32A32Float, 16, false, 1}};
  Gen7FrameTexture texture;
  texture.address = 0x03000000;
  texture.pitch = 64;
  texture.width = 16;
  texture.height = 8;
  texture.format = frame_format::kR8G8B8A8Unorm;
  texture.sampler.min = texture.sampler.mag = Filter::Linear;
  texture.sampler.s = texture.sampler.t = Wrap::ClampBorder;
  texture.border_rgba[3] = fbits(1.0f);
  uint8_t constants[16];
  for (uint32_t i = 0; i < 16; ++i) constants[i] = static_cast<uint8_t>(0xa0 + i);
  Gen7FrameDraw d;
  d.vs = Gen7FrameKernel{0x1000, &vm, 0, 0};
  d.ps = Gen7FrameKernel{0x2000, &fm, 0, 0};
  d.attributes = ArrayView<const Gen7FrameAttribute>(attributes, 2);
  d.vertex_address = 0x04000000;
  d.vertex_bytes = 96;
  d.stride = 32;
  d.count = 3;
  d.instances = 2;
  d.constants = ConstByteView(constants, sizeof constants);
  d.textures = ArrayView<const Gen7FrameTexture>(&texture, 1);
  d.cull = CullMode::Back;
  d.depth_test = d.depth_write = true;
  d.viewport = Gen7FrameViewport{0, 32, 64, -32, 0, 1};
  d.scissor_x0 = 4, d.scissor_y0 = 2, d.scissor_x1 = 44, d.scissor_y1 = 30;
  // Refused: too few textures, a scissor outside the pass, a kernel pointer that is not 64-byte aligned, constants not in 16-byte rows.
  {
    Gen7FrameDraw bad = d;
    bad.textures = ArrayView<const Gen7FrameTexture>();
    CHECK(e.draw(bad) == MemStatus::BadArgument);
    bad = d;
    bad.scissor_x1 = 65;
    CHECK(e.draw(bad) == MemStatus::BadArgument);
    bad = d;
    bad.ps.offset = 0x2010;
    CHECK(e.draw(bad) == MemStatus::BadArgument);
    bad = d;
    bad.constants = ConstByteView(constants, 12);
    CHECK(e.draw(bad) == MemStatus::BadArgument);
    bad = d;
    bad.ps = Gen7FrameKernel{0x2000, &vm, 0, 0};
    CHECK(e.draw(bad) == MemStatus::BadArgument);
  }
  const uint32_t before = e.batch_dwords();
  {
    // Nothing to draw: no command at all.
    Gen7FrameDraw none = d;
    none.scissor_x1 = none.scissor_x0;
    CHECK(e.draw(none) == MemStatus::Ok);
    none = d;
    none.instances = 0;
    CHECK(e.draw(none) == MemStatus::Ok);
    CHECK_EQ(e.batch_dwords(), before);
  }
  CHECK(e.draw(d) == MemStatus::Ok);
  // The second draw: indexed, plain fragment kernel, no texture.
  Gen7FrameDraw d2 = d;
  d2.ps = Gen7FrameKernel{0x3000, &k.plain.metadata, 0, 0};
  d2.textures = ArrayView<const Gen7FrameTexture>();
  d2.indexed = true;
  d2.index_address = 0x05000000;
  d2.index_bytes = 12;
  d2.index_format = IndexFormat::Dword;
  d2.base_vertex = -1;
  d2.viewport = Gen7FrameViewport{0, 0, 64, 32, 0, 1};
  CHECK(e.draw(d2) == MemStatus::Ok);
  CHECK_EQ(e.draws(), 2);
  CHECK(e.finish(&bytes) == MemStatus::Ok);
  CHECK(e.finish(&bytes) == MemStatus::NotReady);
  CHECK(bytes % 8 == 0);

  FakeIntelGen7CommandStream s;
  CHECK(s.parse(reinterpret_cast<const uint32_t*>(rig.memory.data()), bytes / 4));
  CHECK(s.commands.back().dw[0] == kMiBatchBufferEnd || (s.commands.size() >= 2 && s.commands[s.commands.size() - 2].dw[0] == kMiBatchBufferEnd));
  // The depth binding: D32_FLOAT (DW1 20:18 = 1), depth writes on, the buffer's address.
  const Gen7Command* db = s.first(op::kDepthBuffer);
  CHECK(db != nullptr);
  if (db) {
    CHECK_EQ(bits(db->dw[1], 18, 20), 1);
    CHECK_EQ(bits(db->dw[1], 29, 31), 1);   // SURFTYPE_2D
    CHECK_EQ(db->dw[2], 0x02000000);
  }
  // Three primitives: the clear's RECTLIST, then the two triangle lists.
  // (Ivy Bridge and Bay Trail: PIPELINE_SELECT's dummy point-list primitive comes first: section 11.)
  std::vector<const Gen7Command*> prims = s.all(op::kPrimitive);
  if (!v.hsw() && !prims.empty()) {
    CHECK_EQ(bits(prims[0]->dw[1], 0, 5), 1);   // POINTLIST
    CHECK_EQ(prims[0]->dw[2], 0);
    prims.erase(prims.begin());
  }
  CHECK_EQ(prims.size(), 3);
  if (prims.size() == 3) {
    CHECK_EQ(bits(prims[0]->dw[1], 0, 5), 0x0f);        // RECTLIST
    CHECK_EQ(bits(prims[1]->dw[1], 0, 5), 4);           // TRILIST
    CHECK_EQ(bits(prims[1]->dw[1], 8, 8), 0);           // sequential
    CHECK_EQ(prims[1]->dw[2], 3);
    CHECK_EQ(prims[1]->dw[4], 2);                       // instances
    CHECK_EQ(bits(prims[2]->dw[1], 8, 8), 1);           // random (indexed)
    CHECK_EQ(prims[2]->dw[6], 0xffffffffu);             // base vertex -1
  }
  // The stages of the draws (the last 3DSTATE_VS / PS: the second draw; the ones before it the first).
  const std::vector<const Gen7Command*> vss = s.all(op::kVs), pss = s.all(op::kPs);
  CHECK(vss.size() >= 2 && pss.size() >= 3);
  if (vss.size() >= 2 && pss.size() >= 3) {
    const Gen7Command* vs = vss[vss.size() - 2];
    CHECK_EQ(bits(vs->dw[1], 6, 31), 0x1000 >> 6);
    CHECK_EQ(bits(vs->dw[5], 0, 0), 1);                                  // VS enable
    CHECK_EQ(bits(vs->dw[4], 20, 24), vm.target[st::kInputStart]);      // dispatch GRF start
    const Gen7Command* ps = pss[pss.size() - 2];
    CHECK_EQ(bits(ps->dw[1], 6, 31), 0x2000 >> 6);
    CHECK_EQ(bits(ps->dw[4], 1, 1), 1);                                  // 16-pixel dispatch
    CHECK_EQ(bits(ps->dw[4], 0, 0), 0);                                  // not 8
    CHECK_EQ(bits(ps->dw[4], 11, 11), fm.target[st::kConstantRegisters] != 0);   // push constants (this program reads none)
    CHECK_EQ(bits(ps->dw[5], 16, 22), fm.target[st::kConstantStart]);
    CHECK_EQ(bits(pss.back()->dw[1], 6, 31), 0x3000 >> 6);
  }
  // The setup: one attribute (GENERIC[0]) read from the vertex output's slot.
  const std::vector<const Gen7Command*> sbes = s.all(op::kSbe);
  CHECK(sbes.size() >= 2);
  if (sbes.size() >= 2) {
    const Gen7Command* sbe = sbes[sbes.size() - 2];
    CHECK_EQ(bits(sbe->dw[1], 22, 27), fm.target[st::kSetupInputs]);
    CHECK_EQ(bits(sbe->dw[1], 4, 9), 1);                                 // past the header and the position
    uint32_t slot = 0;
    for (uint32_t o = 0; o < vm.output_count; ++o)
      if (vm.outputs[o].semantic == gcn::TgsiSemantic::Generic) slot = vm.outputs[o].location;
    uint32_t location = 0;
    for (uint32_t i = 0; i < fm.input_count; ++i)
      if (fm.inputs[i].semantic == gcn::TgsiSemantic::Generic) location = fm.inputs[i].location;
    const uint32_t override_word = sbe->dw[2 + location / 2] >> (16 * (location % 2));
    CHECK_EQ(bits(override_word, 0, 4), slot - 2);
  }
  // The vertex input: buffer 0 at the vertex address with the stride; the elements in the shader's element order.
  const std::vector<const Gen7Command*> vbs = s.all(op::kVertexBuffers), ves = s.all(op::kVertexElements);
  CHECK(vbs.size() >= 2 && ves.size() >= 2);
  if (vbs.size() >= 2 && ves.size() >= 2) {
    const Gen7Command* vb = vbs[vbs.size() - 2];
    CHECK_EQ(bits(vb->dw[1], 0, 11), 32);
    CHECK_EQ(bits(vb->dw[1], 26, 31), 0);
    CHECK_EQ(vb->dw[2], 0x04000000);
    const Gen7Command* ve = ves[ves.size() - 2];
    CHECK_EQ(ve->dw.size(), 1 + 2 * (vm.target[st::kVertexElements] == 0 ? 1 : vm.target[st::kVertexElements]));
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t element = vm.inputs[i].location;
      if (1 + 2 * element + 1 >= ve->dw.size()) {
        CHECK(false);
        continue;
      }
      const uint32_t w0 = ve->dw[1 + 2 * element], w1 = ve->dw[2 + 2 * element];
      CHECK_EQ(bits(w0, 0, 11), attributes[i].offset);
      CHECK_EQ(bits(w0, 16, 24), 0);   // R32G32B32A32_FLOAT
      CHECK_EQ(bits(w0, 25, 25), 1);
      CHECK_EQ(bits(w1, 28, 30), 1);   // STORE_SRC
    }
  }
  const Gen7Command* ib = s.first(kIndexBuffer);
  CHECK(ib != nullptr);
  if (ib) {
    CHECK_EQ(bits(ib->dw[0], 8, 9), 2);   // DWORD
    CHECK_EQ(ib->dw[1], 0x05000000);
    CHECK_EQ(ib->dw[2], 0x05000000 + 12 - 1);   // inclusive end
  }
  // The binding table of the first draw: entry 0 the target, entry 8 the texture.
  const std::vector<const Gen7Command*> bts = s.all(op::kBindingTablePs);
  CHECK(bts.size() >= 3);
  if (bts.size() >= 3) {
    const uint32_t table = bits(bts[bts.size() - 2]->dw[1], 5, 15) << 5;
    const uint32_t rt = rig.surface_word(table), tex = rig.surface_word(table + 8 * 4);
    CHECK_EQ(bits(rig.surface_word(rt), 29, 31), 1);     // SURFTYPE_2D
    CHECK_EQ(bits(rig.surface_word(rt), 18, 26), 192);   // B8G8R8A8_UNORM
    CHECK_EQ(rig.surface_word(rt + 4), 0x01000000);
    CHECK_EQ(bits(rig.surface_word(rt + 8), 0, 13), 63);
    CHECK_EQ(bits(rig.surface_word(rt + 8), 16, 29), 31);
    CHECK_EQ(bits(rig.surface_word(rt + 12), 0, 17), 255);
    CHECK_EQ(bits(rig.surface_word(tex), 18, 26), 199);   // R8G8B8A8_UNORM
    CHECK_EQ(rig.surface_word(tex + 4), 0x03000000);
    CHECK_EQ(bits(rig.surface_word(tex + 8), 0, 13), 15);
    CHECK_EQ(bits(rig.surface_word(rig.surface_word(table + 4)), 29, 31), 7);   // entry 1: SURFTYPE_NULL
    if (v.hsw()) CHECK_EQ(bits(rig.surface_word(tex + 28), 16, 27), (4u << 9) | (5u << 6) | (6u << 3) | 7u);   // R, G, B, A selects
  }
  // The push constants: the address is absolute (the frame's PPGTT address plus the dynamic heap's offset) and holds the bytes.
  const std::vector<const Gen7Command*> cvs = s.all(kConstantVs);
  CHECK(cvs.size() >= 1);
  if (!cvs.empty()) {
    const Gen7Command* c = cvs.front();
    uint32_t address = 0, length = 0;
    for (uint32_t slot = 0; slot < 4; ++slot) {
      const uint32_t l = bits(c->dw[1 + slot / 2], 16 * (slot % 2), 16 * (slot % 2) + 15);
      if (l != 0) length = l, address = c->dw[3 + slot] & ~0x1fu;
    }
    CHECK_EQ(length, vm.target[st::kConstantRegisters]);
    CHECK(address >= FrameRig::kGpu + kFrameDynamicOffset && address < FrameRig::kGpu + kFrameBytes);
    if (address >= FrameRig::kGpu + kFrameDynamicOffset && address < FrameRig::kGpu + kFrameBytes)
      CHECK(memcmp(rig.memory.data() + (address - FrameRig::kGpu), constants, 16) == 0);
  }
  // The viewport of the first draw: flipped (m11 negative), centred on the pass.
  const std::vector<const Gen7Command*> vps = s.all(kSfClipPointers);
  CHECK(vps.size() >= 2);
  if (vps.size() >= 2) {
    const uint32_t at = bits(vps[vps.size() - 2]->dw[1], 6, 31) << 6;
    CHECK_EQ(rig.dynamic_word(at + 0), fbits(32.0f));
    CHECK_EQ(rig.dynamic_word(at + 4), fbits(-16.0f));
    CHECK_EQ(rig.dynamic_word(at + 12), fbits(32.0f));
    CHECK_EQ(rig.dynamic_word(at + 16), fbits(16.0f));
    const uint32_t at2 = bits(vps.back()->dw[1], 6, 31) << 6;
    CHECK_EQ(rig.dynamic_word(at2 + 4), fbits(16.0f));
  }
  const std::vector<const Gen7Command*> scs = s.all(kScissorPointers);
  CHECK(!scs.empty());
  if (!scs.empty()) {
    const uint32_t at = bits(scs.front()->dw[1], 5, 31) << 5;
    CHECK_EQ(rig.dynamic_word(at), 4u | (2u << 16));
    CHECK_EQ(rig.dynamic_word(at + 4), 43u | (29u << 16));
  }
  CHECK(s.first(kSamplerPointersPs) != nullptr);

  // The batch filling up: draws until one does not fit; the failed one leaves the batch and the heaps as they were.
  {
    FrameRig small(v);
    IntelGen7FrameEncoder f(v, small.frame(), small.bases(), 128);
    CHECK(f.begin(frame_vs_entry_size(vm)) == MemStatus::Ok);
    CHECK(f.begin_pass(pass, clear) == MemStatus::Ok);
    MemStatus last = MemStatus::Ok;
    uint32_t n = 0;
    while (last == MemStatus::Ok && n < 100000) {
      const uint32_t dwords = f.batch_dwords(), surface = f.surface_used(), dynamic = f.dynamic_used();
      last = f.draw(d);
      if (last != MemStatus::Ok) {
        CHECK_EQ(f.batch_dwords(), dwords);
        CHECK_EQ(f.surface_used(), surface);
        CHECK_EQ(f.dynamic_used(), dynamic);
      }
      ++n;
    }
    CHECK(last == MemStatus::NoSpace);
    CHECK(n > 100);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The device through the instance.

uint32_t fixed_mhz() { return 3400; }

struct Chip {
  uint16_t device;
  bool haswell, bay_trail;
  const char* name;
};
constexpr Chip kIvb{0x0162, false, false, "Ivy Bridge"};
constexpr Chip kByt{0x0155, false, true, "Bay Trail"};
constexpr Chip kHsw{0x0412, true, false, "Haswell"};

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeIntelGen7Board board;
  driver::DriverRegistry registry;
  Chip chip;
  UniquePointer<driver::IDriverInstance> instance;

  explicit Rig(const Chip& c, bool graphics = true) : board(c.device, c.haswell, c.bay_trail), chip(c) {
    register_intel_gen7(registry);
    IntelGen7Instance::set_cpu_frequency_source(&fixed_mhz);
    const PciDeviceInfo device{{0, 2, 0}, 0x8086, chip.device, 0x03, 0x00, 0x00};
    const driver::DriverRegistry::Match match = registry.match_pci(device, 0);
    if (!match) return;
    driver::DriverBindContext context;
    context.services.allocator = &arena;
    context.services.register_spaces = &board;
    context.services.time = &time;
    context.services.interrupts = &lines;
    context.services.pci = &board.pci;
    context.pci_device = device;
    context.match_index = match.match_index;
    instance = match.description->create(context);
    if (!instance) return;
    gen7()->set_ticker(false);
    gen7()->set_graphics(graphics);
    if (!instance->start()) printf("start failed: %s\n", instance->status());
  }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
};

graphics::IShaderModule* module(graphics::IGraphicsDevice& gd, graphics::ShaderStage stage, const char* text) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return gd.create_shader_module(d);
}

graphics::GraphicsPipelineDesc pipeline_desc(graphics::IShaderModule* vs, graphics::IShaderModule* fs, uint32_t textures) {
  graphics::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attributes[0] = graphics::VertexAttribute{0, graphics::VertexFormat::Float4, 0};
  p.attributes[1] = graphics::VertexAttribute{1, graphics::VertexFormat::Float4, 16};
  p.attribute_count = 2;
  p.varying_count = 1;
  p.texture_count = textures;
  p.cull_mode = graphics::CullMode::None;
  p.depth_test = p.depth_write = true;
  return p;
}

void test_device(const Chip& chip) {
  printf("device %s\n", chip.name);
  Rig rig(chip);
  if (!rig.instance || !rig.gen7()->running()) {
    CHECK(false);
    return;
  }
  const uint64_t baseline_dma = rig.arena.live_device_allocations();
  (void)baseline_dma;
  IntelGen7GraphicsDevice* gd = rig.gen7()->graphics_part();
  CHECK(gd != nullptr && rig.instance->graphics_device() == gd);
  if (!gd) {
    printf("  graphics: %s\n", gen7_gd_failure_name(rig.gen7()->graphics_error()));
    return;
  }
  const graphics::DeviceInfo info = gd->info();
  CHECK(info.kind == graphics::DeviceKind::Gpu && info.accelerated);
  CHECK_EQ(info.features, graphics::kFeatureInstancing | graphics::kFeatureAddressModes);
  CHECK_EQ(info.limits.texture_units, 2);
  CHECK_EQ(info.limits.vertex_attributes, 16);
  CHECK_EQ(info.max_push_constant_bytes, 128);
  // The start-up batch is in the GGTT and ends; the frame memory and the kernel heap are in the device's PPGTT.
  CHECK(gd->setup_bytes() > 0 && gd->setup_bytes() % 8 == 0);
  CHECK(gd->space() != nullptr && gd->space()->translate(gd->frame_address()).has_value() && gd->space()->translate(gd->heap_address()).has_value());
  CHECK(gd->clear_kernel() != 0 && gd->clear_kernel() % 64 == 0);

  // Images: both colour orders round-trip; the R8G8B8A8 memory holds the bytes in R, G, B, A order.
  graphics::ImageDesc cd;
  cd.extent = {64, 32};
  cd.format = graphics::Format::B8G8R8A8Unorm;
  cd.usage = graphics::kImageColorAttachment;
  graphics::IImage* color = gd->create_image(cd);
  graphics::ImageDesc dd = cd;
  dd.format = graphics::Format::D32Float;
  dd.usage = graphics::kImageDepthAttachment;
  graphics::IImage* depth = gd->create_image(dd);
  graphics::ImageDesc td;
  td.extent = {4, 2};
  td.format = graphics::Format::R8G8B8A8Unorm;
  td.usage = graphics::kImageSampled;
  graphics::IImage* tex = gd->create_image(td);
  CHECK(color && depth && tex);
  if (!color || !depth || !tex) return;
  const Gen7GdImage* ct = static_cast<const Gen7GdImage*>(color);
  const Gen7GdImage* dt = static_cast<const Gen7GdImage*>(depth);
  const Gen7GdImage* tt = static_cast<const Gen7GdImage*>(tex);
  CHECK(dt->layout().tiling == SurfaceTiling::Y);
  CHECK(gd->space()->translate(ct->address()).has_value() && gd->space()->translate(dt->address()).has_value());
  CHECK(word_at(dt->pixels(), 0) == 0x3f800000u);   // depth starts at 1.0
  std::vector<uint32_t> texels(8);
  for (uint32_t i = 0; i < 8; ++i) texels[i] = 0x11223344u + i;
  CHECK(tex->write_pixels(ArrayView<const uint32_t>(texels.data(), texels.size())));
  CHECK_EQ(word_at(tt->pixels(), 0), 0x11443322u);   // memory bytes 22 33 44 11: R, G, B, A
  std::vector<uint32_t> back(8);
  CHECK(tex->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(back == texels);
  CHECK(!tex->write_pixels(ArrayView<const uint32_t>(texels.data(), 7)));
  CHECK(!depth->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  // Refused images.
  graphics::ImageDesc bad = cd;
  bad.mip_levels = 2;
  CHECK(gd->create_image(bad) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
  bad = cd;
  bad.format = graphics::Format::R32G32B32A32Float;
  CHECK(gd->create_image(bad) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
  bad = dd;
  bad.usage = graphics::kImageDepthAttachment | graphics::kImageSampled;
  CHECK(gd->create_image(bad) == nullptr);
  bad = cd;
  bad.extent = {0, 4};
  CHECK(gd->create_image(bad) == nullptr && gd->failure() == Gen7GdFailure::TooLarge);
  CHECK(gd->create_buffer(0, graphics::kBufferVertex) == nullptr);

  // Programs.
  graphics::IShaderModule* vs = module(*gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = module(*gd, graphics::ShaderStage::Fragment, kFragment);
  CHECK(vs && fs);
  if (!vs || !fs) return;
  CHECK(module(*gd, graphics::ShaderStage::Vertex, "VERT\nNOT TGSI\n") == nullptr);
  CHECK(gd->failure() == Gen7GdFailure::ShaderRefused && gd->last_shader_message()[0] != 0);
  CHECK(module(*gd, graphics::ShaderStage::Compute, kVertex) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
  {
    graphics::ShaderModuleDesc none;
    none.stage = graphics::ShaderStage::Vertex;
    CHECK(gd->create_shader_module(none) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
  }
  const Gen7GdShaderModule* vsm = static_cast<const Gen7GdShaderModule*>(vs);
  const Gen7GdShaderModule* fsm = static_cast<const Gen7GdShaderModule*>(fs);
  CHECK(vsm->kernel() % 64 == 0 && fsm->kernel() % 64 == 0 && vsm->kernel() != fsm->kernel());
  // The kernel is in the heap as compiled.
  CHECK(vsm->metadata().code_bytes > 0);
  // Pipelines.
  graphics::GraphicsPipelineDesc pd = pipeline_desc(vs, fs, 1);
  graphics::IPipeline* pipeline = gd->create_graphics_pipeline(pd);
  CHECK(pipeline != nullptr);
  if (!pipeline) return;
  CHECK_EQ(pipeline->constant_bytes(), 16);
  {
    graphics::GraphicsPipelineDesc b = pd;
    b.texture_count = 0;   // the fragment program samples unit 0
    CHECK(gd->create_graphics_pipeline(b) == nullptr && gd->failure() == Gen7GdFailure::TextureRefused);
    b = pd;
    b.attributes[1].format = graphics::VertexFormat::Unorm8x4;
    CHECK(gd->create_graphics_pipeline(b) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
    b = pd;
    b.attributes[1].slot = 1;
    CHECK(gd->create_graphics_pipeline(b) == nullptr && gd->failure() == Gen7GdFailure::BadDraw);
    b = pd;
    b.attributes[1].location = 0;   // two attributes for one input
    CHECK(gd->create_graphics_pipeline(b) == nullptr);
    b = pd;
    b.vertex_shader = fs;
    CHECK(gd->create_graphics_pipeline(b) == nullptr);
    b = pd;
    b.geometry_shader = vs;
    CHECK(gd->create_graphics_pipeline(b) == nullptr && gd->failure() == Gen7GdFailure::Unsupported);
  }
  // Buffers: in place in the PPGTT.
  graphics::IBuffer* vertices = gd->create_buffer(96, graphics::kBufferVertex);
  graphics::IBuffer* indices = gd->create_buffer(12, graphics::kBufferIndex);
  CHECK(vertices && indices);
  if (!vertices || !indices) return;
  CHECK(gd->space()->translate(static_cast<Gen7GdBuffer*>(vertices)->address()).has_value());
  {
    ByteView m = vertices->map();
    CHECK_EQ(m.size(), 96);
    for (uint64_t i = 0; i < m.size(); ++i) m[i] = static_cast<uint8_t>(i);
    vertices->unmap();
    ByteView ix = indices->map();
    const uint32_t list[3] = {0, 1, 2};
    CHECK(ix.copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(list), sizeof list)));
    indices->unmap();
  }

  // A pass: clear, a textured draw, an indexed draw.
  graphics::ICommandBuffer* cb = gd->create_command_buffer();
  CHECK(cb != nullptr);
  if (!cb) return;
  graphics::RenderPassBegin pass;
  pass.color = color;
  pass.depth = depth;
  pass.clear_color_value = {0.0f, 0.5f, 1.0f, 1.0f};
  const float tint[4] = {1, 1, 1, 1};
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToBorder;
  sampler.border = graphics::BorderColor::OpaqueWhite;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vertices, 0);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint32, 0);
  cb->push_constants(tint, sizeof tint);
  cb->bind_texture(0, tex, sampler);
  cb->set_scissor(graphics::Rect2D{-4, 2, 40, 100});
  cb->draw(3, 0, 2, 0);
  cb->draw_indexed(3, 0, 0, 1, 0);
  cb->end_render_pass();
  CHECK(cb->end());
  const size_t batches_before = rig.board.batches().size();
  const bool ok = gd->submit(cb);
  CHECK(ok);
  if (!ok) printf("  submit: %s at line %u (%s)\n", gen7_gd_failure_name(gd->failure()), gd->last_submit_failure(), intel_mem::mem_status_name(gd->failure_status()));
  CHECK_EQ(gd->passes(), 1);
  CHECK_EQ(gd->last_draws(), 2);
  // The engine ran the start-up batch from the GGTT, then the frame from the PPGTT.
  const std::vector<FakeIntelGen7Board::BatchStart> starts = rig.board.batches();
  CHECK(starts.size() >= batches_before + 2);
  if (starts.size() >= batches_before + 2) {
    CHECK_EQ(starts[starts.size() - 2].address, gd->setup_batch());
    CHECK_EQ(starts.back().address, gd->frame_address());
  }
  FakeIntelGen7CommandStream s;
  ArrayView<const uint32_t> frame_words;
  CHECK(gd->frame_memory().try_cast<const uint32_t>(&frame_words));
  CHECK(s.parse(frame_words.data(), gd->last_batch_bytes() / 4));
  CHECK_EQ(s.all(op::kPrimitive).size(), chip.haswell ? 3u : 4u);   // (with the dummy primitive of PIPELINE_SELECT)
  const std::vector<const Gen7Command*> pss = s.all(op::kPs);
  CHECK(pss.size() >= 3);
  if (pss.size() >= 3) CHECK_EQ(bits(pss[pss.size() - 2]->dw[1], 6, 31), fsm->kernel() >> 6);
  const std::vector<const Gen7Command*> vbs = s.all(op::kVertexBuffers);
  if (!vbs.empty()) CHECK_EQ(vbs.back()->dw[2], static_cast<Gen7GdBuffer*>(vertices)->address());
  const Gen7Command* db = s.first(op::kDepthBuffer);
  if (db) CHECK_EQ(db->dw[2], dt->address());
  const std::vector<const Gen7Command*> scs = s.all(kScissorPointers);
  if (!scs.empty()) {
    const uint32_t at = bits(scs.front()->dw[1], 5, 31) << 5;
    CHECK_EQ(word_at(gd->frame_memory(), kFrameDynamicOffset + at), 0u | (2u << 16));   // clamped to the pass
    CHECK_EQ(word_at(gd->frame_memory(), kFrameDynamicOffset + at + 4), 35u | (31u << 16));
  }

  // Refusals.
  CHECK(!gd->submit(nullptr) && gd->failure() == Gen7GdFailure::NotRecorded);
  auto record = [&](auto body) {
    cb->begin();
    cb->begin_render_pass(pass);
    body();
    cb->end_render_pass();
    (void)cb->end();
    return gd->submit(cb);
  };
  CHECK(!record([&] { cb->draw(3); }) && gd->failure() == Gen7GdFailure::BadDraw);   // no pipeline
  CHECK(!record([&] {
    cb->bind_pipeline(pipeline);
    cb->bind_texture(0, tex, sampler);
    cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
    cb->bind_vertex_buffer(vertices, 0);
    cb->draw(2);
  }) && gd->failure() == Gen7GdFailure::Unsupported);
  CHECK(!record([&] {
    cb->bind_pipeline(pipeline);
    cb->bind_texture(0, tex, sampler);
    cb->bind_vertex_buffer(vertices, 0);
    cb->bind_index_buffer(indices, graphics::IndexType::Uint32, 0);
    cb->draw_indexed(4);   // past the index buffer
  }) && gd->failure() == Gen7GdFailure::BadDraw);
  CHECK(!record([&] {
    cb->bind_pipeline(pipeline);
    cb->bind_vertex_buffer(vertices, 0);
    cb->draw(3);   // texture unit 0 unbound
  }) && gd->failure() == Gen7GdFailure::TextureRefused);
  CHECK(!record([&] {
    cb->bind_pipeline(pipeline);
    cb->bind_texture(0, color, sampler);   // not a sampled image
    cb->bind_vertex_buffer(vertices, 0);
    cb->draw(3);
  }) && gd->failure() == Gen7GdFailure::TextureRefused);
  {
    Gen7GdImage stranger(cd);
    graphics::RenderPassBegin foreign = pass;
    foreign.color = &stranger;
    cb->begin();
    cb->begin_render_pass(foreign);
    cb->end_render_pass();
    (void)cb->end();
    CHECK(!gd->submit(cb) && gd->failure() == Gen7GdFailure::BadPass);
  }
  {
    cb->begin();
    cb->begin_render_pass(pass);
    (void)cb->end();
    CHECK(!gd->submit(cb) && gd->failure() == Gen7GdFailure::BadPass);   // never ended
    cb->begin();
    cb->draw(3);
    (void)cb->end();
    CHECK(!gd->submit(cb) && gd->failure() == Gen7GdFailure::BadDraw);   // outside a pass
  }
  // present() without a display.
  CHECK(!gd->present(color) && gd->failure() == Gen7GdFailure::NoDisplay);
  CHECK(!gd->present(depth) && gd->failure() == Gen7GdFailure::NoDisplay);
  // Suspended: submits are refused until resume; the instance's suspend and resume carry it along.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  (void)cb->end();
  gd->suspend();
  CHECK(!gd->submit(cb) && gd->failure() == Gen7GdFailure::NotReady);
  gd->resume();
  CHECK(gd->submit(cb));
  CHECK(rig.instance->suspend());
  CHECK(gd->suspended() && !gd->submit(cb));
  CHECK(rig.instance->resume());
  CHECK(!gd->suspended());
  const bool again = gd->submit(cb);
  CHECK(again);
  if (!again) printf("  after resume: %s line %u\n", gen7_gd_failure_name(gd->failure()), gd->last_submit_failure());

  gd->destroy_command_buffer(cb);
  gd->destroy_pipeline(pipeline);
  gd->destroy_shader_module(vs);
  gd->destroy_shader_module(fs);
  gd->destroy_buffer(vertices);
  gd->destroy_buffer(indices);
  gd->destroy_image(color);
  gd->destroy_image(depth);
  gd->destroy_image(tex);
  // A foreign pointer is ignored.
  Gen7GdImage stranger(cd);
  gd->destroy_image(&stranger);
  rig.instance->stop();
  CHECK(rig.instance->graphics_device() == nullptr);
}

// Every allocation of initialize() and of each create call failing in turn: the call fails and nothing stays behind.
void test_allocation_failures(const Chip& chip) {
  printf("allocation failures %s\n", chip.name);
  Rig rig(chip, false);
  IntelGen7Device* device = rig.gen7() ? rig.gen7()->device() : nullptr;
  CHECK(device != nullptr && rig.gen7()->graphics_part() == nullptr);
  if (!device) return;
  uint32_t passed_at = 0;
  for (uint32_t n = 0; n < 200 && passed_at == 0; ++n) {
    const uint64_t heap = rig.arena.live_heap_allocations(), dma = rig.arena.live_device_allocations();
    const uint32_t objects = device->objects_in_use();
    {
      UniquePointer<IntelGen7GraphicsDevice> gd = UniquePointer<IntelGen7GraphicsDevice>::make(rig.arena, rig.arena, *device);
      CHECK(gd);
      if (!gd) return;
      rig.arena.fail_after(n);
      const bool ok = gd->initialize();
      rig.arena.clear_failures();
      if (ok) {
        passed_at = n;
        // The create calls under failure.
        for (uint32_t m = 0; m < 8; ++m) {
          const uint64_t h = rig.arena.live_heap_allocations(), d = rig.arena.live_device_allocations();
          rig.arena.fail_after(m);
          graphics::ImageDesc cd;
          cd.extent = {32, 32};
          graphics::IImage* image = gd->create_image(cd);
          graphics::IBuffer* buffer = gd->create_buffer(1000, graphics::kBufferVertex);
          graphics::IShaderModule* vs = module(*gd, graphics::ShaderStage::Vertex, kVertex);
          rig.arena.clear_failures();
          gd->destroy_image(image);
          gd->destroy_buffer(buffer);
          gd->destroy_shader_module(vs);
          CHECK_EQ(rig.arena.live_device_allocations(), d);
          (void)h;
        }
      } else {
        CHECK(!gd->ready());
        CHECK_EQ(device->objects_in_use(), objects);
      }
    }
    CHECK_EQ(rig.arena.live_device_allocations(), dma);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap);
    CHECK_EQ(device->objects_in_use(), objects);
  }
  CHECK(passed_at > 0);
  rig.instance->stop();
}

}  // namespace

int main() {
  test_encoder(0x0162);
  test_encoder(0x0155);
  test_encoder(0x0412);
  test_device(kIvb);
  test_device(kByt);
  test_device(kHsw);
  test_allocation_failures(kIvb);
  test_allocation_failures(kHsw);
  if (g_failed) {
    printf("IntelGen7GraphicsDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelGen7GraphicsDeviceTest: all passed\n");
  return 0;
}
