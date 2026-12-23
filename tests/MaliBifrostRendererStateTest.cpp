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

// The rendering state of a draw and its assembly into a pass (MaliBifrostRendererState, MaliBifrostShader, MaliBifrostPass; docs/Hardware/Arm/
// MaliBifrost.md section 11): programs compiled by the MaliIsa Bifrost back end from real TGSI for v6 and v7 chips and taken into a ShaderProgram
// (metadata checks, every refusal), the code heap (placement, alignment, the 16 MiB rule, release, full heap), push uniforms from the FAU list
// (literals, constants, rows past the block, refusals), the Renderer State bit for bit (properties of both architectures, the early / late rules,
// depth, stencil, multisample, preload with the uniform count, the blend descriptors after it, blend-shader refusal), the Draw, Viewport and Uniform
// Buffer descriptors with every alignment rule, the varying plan and records, and the pass builder (chain linking, the tiler descriptors, the
// framebuffer and fragment job, a full arena that rewinds, calls out of order), with truncated and bit-flipped metadata.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRendererState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
namespace bt = mali_isa::bifrost_target;
namespace rs = desc::v7::renderer_state;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena(64ull << 20);
constexpr uint32_t kG52 = 0x74021000u, kG71 = 0x60000000u, kG76 = 0x72010000u;

uint64_t field(ConstByteView bytes, const desc::DescField& f) {
  uint64_t v = 0;
  CHECK(desc::unpack(bytes, f, &v));
  return v;
}
// A 32-bit word of a descriptor, as a 4-byte view of its own (for the nested words: properties, multisample, stencil).
struct Word {
  uint8_t b[4];
  ConstByteView view() const { return ConstByteView(b, 4); }
};
Word word_at(ConstByteView bytes, const desc::DescField& f) {
  const uint32_t v = static_cast<uint32_t>(field(bytes, f));
  Word w;
  memcpy(w.b, &v, 4);
  return w;
}
uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

const char* kVertex = R"(VERT
DCL IN[0]
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL CONST[0..1]
MUL OUT[0], IN[0], CONST[0]
ADD OUT[1], IN[2], CONST[1]
END
)";
const char* kFragment = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL CONST[0]
MUL OUT[0], IN[0], CONST[0]
END
)";
const char* kTextured = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SAMP[3]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[3], 2D, FLOAT
DCL TEMP[0]
TEX TEMP[0], IN[0], SAMP[0], 2D
TEX OUT[0], TEMP[0], SAMP[3], 2D
END
)";
const char* kDiscard = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
KILL_IF IN[0].xxxx
MOV OUT[0], IN[0]
END
)";
const char* kPointSize = R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], PSIZE
IMM[0] FLT32 { 4.0, 0.0, 0.0, 0.0 }
MOV OUT[0], IN[0]
MOV OUT[1], IMM[0].xxxx
END
)";

struct Compiled {
  Compiled() : bin(g_arena) {}
  gpu::ShaderBinary bin;
  gpu::ShaderError error = gpu::ShaderError::None;
};
void compile(uint32_t gpu_id, ProgramStage stage, const char* text, Compiled& c, uint32_t targets = 1) {
  mali_isa::MaliIsaBifrostBackend backend(g_arena, gpu_id);
  c.error = compile_program(backend, stage, StringView(text, strlen(text)), targets, c.bin);
}

// --- programs ------------------------------------------------------------------------------------------------------------------------------------

void test_programs() {
  for (const uint32_t gpu : {kG52, kG76, kG71}) {
    const uint32_t arch = gpu >> 28;
    Compiled vs, fs;
    compile(gpu, ProgramStage::Vertex, kVertex, vs);
    compile(gpu, ProgramStage::Fragment, kFragment, fs);
    CHECK(vs.error == gpu::ShaderError::None && fs.error == gpu::ShaderError::None);
    if (vs.error != gpu::ShaderError::None || fs.error != gpu::ShaderError::None) {
      printf("  compile: %s / %s\n", vs.bin.message, fs.bin.message);
      continue;
    }
    ShaderProgram p;
    CHECK(program_from_metadata(gpu, vs.bin.metadata, 0x10000, &p) == ProgramError::None);
    CHECK(p.stage == ProgramStage::Vertex && p.arch == arch && p.code_va == 0x10000 && p.code_bytes == vs.bin.metadata.code_bytes);
    CHECK(p.attributes_used == 0x5 && p.attribute_count == 3);              // IN[0] and IN[2]
    CHECK(p.fau_slots == vs.bin.metadata.target[bt::kFauSlots] && p.fau_slots >= 4);   // CONST[0..1]: eight words
    CHECK(p.varying_records >= 2 && p.varying_records <= kVaryingRecordCount);
    CHECK(arch == 7 || (p.wait_bits == 0 && !p.registers_32));
    ShaderProgram q;
    CHECK(program_from_metadata(gpu, fs.bin.metadata, 0x10080, &q) == ProgramError::None && q.stage == ProgramStage::Fragment);
    CHECK(!q.discards() && !q.writes_depth() && q.samplers_used == 0);
    // Placement: misaligned, null, across 16 MiB.
    CHECK(program_from_metadata(gpu, vs.bin.metadata, 0x10040, &p) == ProgramError::BadPlacement);
    CHECK(program_from_metadata(gpu, vs.bin.metadata, 0, &p) == ProgramError::BadPlacement);
    CHECK(program_from_metadata(gpu, vs.bin.metadata, (16u << 20) - 128, &p) == (vs.bin.metadata.code_bytes > 128 ? ProgramError::BadPlacement : ProgramError::None));
    // Another product or architecture.
    CHECK(program_from_metadata(gpu ^ 0x00010000u, vs.bin.metadata, 0x10000, &p) == ProgramError::WrongGpu);
    CHECK(program_from_metadata(gpu ^ 0x10000000u, vs.bin.metadata, 0x10000, &p) == ProgramError::WrongGpu);
    // Bit flips in the target words and fields the descriptors hold.
    struct Flip { uint32_t word; uint32_t value; };
    for (const Flip flip : {Flip{bt::kPreloadBits, 1u << 15}, Flip{bt::kFauSlots, 65}, Flip{bt::kRendererStateWaitBits, 1u << 29},
                            Flip{bt::kVaryingRecords, 38}, Flip{bt::kAttributeCount, 17}}) {
      gpu::ShaderMetadata md = vs.bin.metadata;
      md.target[flip.word] = flip.value;
      CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
    }
    gpu::ShaderMetadata md = vs.bin.metadata;
    md.code_alignment = 96;
    CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
    md = vs.bin.metadata;
    md.uniform_count = md.target[bt::kFauSlots] * 2 + 1;
    CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
    md = vs.bin.metadata;
    md.attributes_used = 1u << 16;
    CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
    md = vs.bin.metadata;
    md.code_bytes = 0;
    CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadPlacement);
    md = vs.bin.metadata;
    md.stage = gpu::ShaderBackendStage::Compute;
    CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::WrongStage);
    if (arch == 6) {
      md = vs.bin.metadata;
      md.target[bt::kRendererStateWaitBits] = 1u << 30;
      CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
      md = vs.bin.metadata;
      md.target[bt::kFlags] |= bt::kFlag32Registers;
      CHECK(program_from_metadata(gpu, md, 0x10000, &p) == ProgramError::BadMetadata);
    }
  }
  // Discards and textures in the flags.
  Compiled d, t, ps;
  compile(kG52, ProgramStage::Fragment, kDiscard, d);
  compile(kG52, ProgramStage::Fragment, kTextured, t);
  compile(kG52, ProgramStage::Vertex, kPointSize, ps);
  ShaderProgram p;
  CHECK(d.error == gpu::ShaderError::None && program_from_metadata(kG52, d.bin.metadata, 0x1000, &p) == ProgramError::None && p.discards());
  CHECK(t.error == gpu::ShaderError::None && program_from_metadata(kG52, t.bin.metadata, 0x1000, &p) == ProgramError::None && p.samplers_used == 0x9);
  CHECK(ps.error == gpu::ShaderError::None && program_from_metadata(kG52, ps.bin.metadata, 0x1000, &p) == ProgramError::None && p.writes_point_size());
  // compile_program refusals: the stage of the text, target counts.
  Compiled wrong, zero, nine;
  compile(kG52, ProgramStage::Vertex, kFragment, wrong);
  compile(kG52, ProgramStage::Fragment, kFragment, zero, 0);
  compile(kG52, ProgramStage::Fragment, kFragment, nine, 9);
  CHECK(wrong.error != gpu::ShaderError::None && zero.error != gpu::ShaderError::None && nine.error != gpu::ShaderError::None);
  // Truncated text: every prefix either compiles or is refused, never crashes.
  const uint32_t length = static_cast<uint32_t>(strlen(kTextured));
  for (uint32_t n = 0; n < length; n += 7) {
    Compiled c;
    mali_isa::MaliIsaBifrostBackend backend(g_arena, kG52);
    (void)compile_program(backend, ProgramStage::Fragment, StringView(kTextured, n), 1, c.bin);
  }
}

void test_code_heap() {
  // 1 MiB of executable memory. A buffer across a 16 MiB line is refused (no program may cross one).
  static uint8_t memory[1u << 20] __attribute__((aligned(128)));
  ShaderCodeHeap heap;
  CHECK(!heap.ready());
  CHECK(!heap.reset(ByteView(memory, sizeof(memory)), 0x1000040));   // misaligned
  CHECK(!heap.reset(ByteView(), 0x1000000));
  CHECK(!heap.reset(ByteView(memory, sizeof(memory)), 0));
  CHECK(!heap.reset(ByteView(memory, sizeof(memory)), 0x2000000 - (512u << 10)));
  const uint64_t base = 0x2000000;
  CHECK(heap.reset(ByteView(memory, sizeof(memory)), base) && heap.ready());
  Compiled vs;
  compile(kG52, ProgramStage::Vertex, kVertex, vs);
  ShaderProgram a, b;
  CHECK(heap.place(vs.bin, kG52, &a) == ProgramError::None && heap.programs() == 1);
  CHECK(a.code_va % kShaderCodeAlignment == 0 && exec_placement_ok(a.code_va, a.code_bytes));
  CHECK(memcmp(memory + (a.code_va - base), vs.bin.code.view().data(), vs.bin.code.view().size()) == 0);
  CHECK(heap.place(vs.bin, kG52, &b) == ProgramError::None && b.code_va != a.code_va && heap.programs() == 2);
  CHECK(heap.place(vs.bin, kG71, &b) == ProgramError::WrongGpu && heap.programs() == 2);   // nothing stays allocated
  // Fill the heap: a full heap refuses with BadPlacement.
  uint32_t placed = 2;
  ShaderProgram p;
  ProgramError e = ProgramError::None;
  while ((e = heap.place(vs.bin, kG52, &p)) == ProgramError::None) {
    CHECK(p.code_va >= base && p.code_va + p.code_bytes <= base + sizeof(memory));
    ++placed;
    if (placed > 100000) break;
  }
  CHECK(e == ProgramError::BadPlacement && heap.programs() == placed);
  CHECK(heap.release(a.code_va) && !heap.release(a.code_va) && !heap.release(0x40));
  CHECK(heap.place(vs.bin, kG52, &p) == ProgramError::None);
}

void test_push_uniforms() {
  gpu::ShaderUniform list[4];
  list[0].kind = gpu::ShaderUniform::Kind::Literal;
  list[0].bits = 0x3F800000;
  list[1].kind = gpu::ShaderUniform::Kind::Constant;
  list[1].index = 1;
  list[1].component = 2;
  list[2].kind = gpu::ShaderUniform::Kind::Constant;
  list[2].index = 9;                          // past the block: zero
  list[3].kind = gpu::ShaderUniform::Kind::Constant;
  list[3].index = 0;
  list[3].component = 3;
  uint8_t constants[32];
  for (uint32_t i = 0; i < 32; ++i) constants[i] = static_cast<uint8_t>(i + 1);
  uint8_t out[24];
  memset(out, 0xEE, sizeof(out));
  CHECK(pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 3, ConstByteView(constants, 32), ByteView(out, 24)));
  uint32_t w[6];
  memcpy(w, out, 24);
  CHECK(w[0] == 0x3F800000 && w[1] == 0x1C1B1A19u && w[2] == 0 && w[3] == 0x100F0E0Du && w[4] == 0 && w[5] == 0);
  CHECK(!pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 3, ConstByteView(constants, 32), ByteView(out, 23)));   // short
  CHECK(!pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 1, ConstByteView(constants, 32), ByteView(out, 24)));   // too many
  list[1].component = 4;
  CHECK(!pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 3, ConstByteView(constants, 32), ByteView(out, 24)));
  list[1].component = 2;
  list[2].kind = gpu::ShaderUniform::Kind::Target;
  CHECK(!pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 3, ConstByteView(constants, 32), ByteView(out, 24)));
  // A constant whose row is cut short by the end of the block reads zero.
  list[2].kind = gpu::ShaderUniform::Kind::Constant;
  list[2].index = 1;
  list[2].component = 3;
  CHECK(pack_push_uniforms(ArrayView<const gpu::ShaderUniform>(list, 4), 3, ConstByteView(constants, 30), ByteView(out, 24)));
  memcpy(w, out, 24);
  CHECK(w[2] == 0);
}

// --- renderer state ------------------------------------------------------------------------------------------------------------------------------

ShaderProgram fake_program(ProgramStage stage, uint32_t arch, uint32_t flags = 0) {
  ShaderProgram p;
  p.stage = stage;
  p.arch = arch;
  p.code_va = 0x40000;
  p.code_bytes = 256;
  p.preload = 0x3;
  p.fau_slots = 5;
  p.flags = flags;
  p.wait_bits = arch == 7 ? 1u << 31 : 0;
  p.registers_32 = arch == 7;
  return p;
}

void test_renderer_state() {
  for (const uint32_t arch : {6u, 7u}) {
    const FormatInfo* bgra = find_format(graphics::Format::B8G8R8A8Unorm);
    BlendTarget targets[2];
    targets[0].format = bgra;
    targets[1].format = bgra;
    targets[1].rt_index = 1;
    targets[1].state.enable = true;
    targets[1].state.src_color = targets[1].state.src_alpha = BlendFactor::SrcAlpha;
    targets[1].state.dst_color = targets[1].state.dst_alpha = BlendFactor::InvSrcAlpha;
    const ShaderProgram fp = fake_program(ProgramStage::Fragment, arch);
    RendererStateRequest r;
    r.arch = arch;
    r.program = &fp;
    r.samplers = 2;
    r.textures = 3;
    r.varyings = 4;
    r.depth_stencil.depth_test = true;
    r.depth_stencil.depth_function = desc::common::func::kLess;
    r.depth_stencil.depth_write = true;
    r.bias.units_bits = bits_of(2.0f);
    r.bias.front = true;
    r.targets = ArrayView<const BlendTarget>(targets, 2);
    uint8_t out[renderer_state_bytes(2) + 8];
    memset(out, 0xAA, sizeof(out));
    CHECK(write_renderer_state(ByteView(out, renderer_state_bytes(2)), r) == StateError::None);
    const ConstByteView s(out, sizeof(out));
    CHECK(out[sizeof(out) - 1] == 0xAA);   // nothing past the state
    // The Shader descriptor.
    const ConstByteView shader = s.first(16);
    CHECK(field(shader, desc::common::shader::kShader) == 0x40000 && field(shader, desc::common::shader::kSamplerCount) == 2 &&
          field(shader, desc::common::shader::kTextureCount) == 3 && field(shader, desc::common::shader::kVaryingCount) == 4);
    // Properties: the early rules of a program that neither discards nor writes depth.
    const Word props = word_at(s, rs::kProperties);
    if (arch == 7) {
      namespace p = desc::v7::renderer_properties;
      CHECK(field(props.view(), p::kPixelKillOperation) == desc::common::pixel_kill::kStrongEarly);
      CHECK(field(props.view(), p::kZSUpdateOperation) == desc::common::pixel_kill::kStrongEarly);
      CHECK(field(props.view(), p::kAllowForwardPixelToBeKilled) == 1 && field(props.view(), p::kShaderModifiesCoverage) == 0);
      CHECK(field(props.view(), p::kShaderWaitDependency7) == 1 && field(props.view(), p::kShaderWaitDependency6) == 0);
      CHECK(field(props.view(), p::kShaderRegisterAllocation) == desc::v7::shader_register_allocation::k32PerThread);
      CHECK(field(props.view(), p::kDepthSource) == desc::common::depth_source::kFixedFunction);
    } else {
      namespace p = desc::v6::renderer_properties;
      CHECK(field(props.view(), p::kPixelKillOperation) == desc::common::pixel_kill::kStrongEarly);
      CHECK(field(props.view(), p::kAllowForwardPixelToBeKilled) == 1);
    }
    // Depth bias, multisample and depth, stencil (off: masks 0, alpha test Always).
    CHECK(field(s, rs::kDepthUnits) == bits_of(2.0f) && field(s, rs::kDepthFactor) == 0);
    const Word ms = word_at(s, rs::kMultisampleMisc);
    namespace msm = desc::common::multisample_misc;
    CHECK(field(ms.view(), msm::kDepthFunction) == desc::common::func::kLess && field(ms.view(), msm::kDepthWriteMask) == 1);
    CHECK(field(ms.view(), msm::kSampleMask) == 0xFFFF && field(ms.view(), msm::kMultisampleEnable) == 0);
    CHECK(field(ms.view(), msm::kOverdrawAlpha0) == 0);
    const Word sm = word_at(s, rs::kStencilMaskMisc);
    namespace smm = desc::common::stencil_mask_misc;
    CHECK(field(sm.view(), smm::kStencilEnable) == 0 && field(sm.view(), smm::kStencilMaskFront) == 0 &&
          field(sm.view(), smm::kAlphaTestCompareFunction) == desc::common::func::kAlways && field(sm.view(), smm::kFrontFacingDepthBias) == 1);
    // Preload: the program's bits and the uniform count at bit 15.
    CHECK(field(s, rs::kPreload) == (0x3u | 5u << 15));
    // Blend descriptors after the 64 bytes: target 0 opaque, target 1 source-over.
    const ConstByteView b0 = s.subview(kRendererStateBytes, kBlendBytes), b1 = s.subview(kRendererStateBytes + kBlendBytes, kBlendBytes);
    CHECK(field(b0, desc::common::blend::kEnable) == 1 && field(b1, desc::common::blend::kEnable) == 1);
    CHECK(field(b0, desc::common::blend::kEquation) != field(b1, desc::common::blend::kEquation));
    // Too short, rt_index out of place, a program of the other stage or architecture.
    CHECK(write_renderer_state(ByteView(out, renderer_state_bytes(2) - 1), r) == StateError::ShortOutput);
    targets[1].rt_index = 0;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), r) == StateError::BadRequest);
    targets[1].rt_index = 1;
    const ShaderProgram vp = fake_program(ProgramStage::Vertex, arch);
    r.program = &vp;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), r) == StateError::BadRequest);
    const ShaderProgram other = fake_program(ProgramStage::Fragment, arch == 7 ? 6 : 7);
    r.program = &other;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), r) == StateError::BadRequest);
    r.program = &fp;
    r.samplers = 0x10000;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), r) == StateError::BadRequest);
    r.samplers = 2;
    // A blend the fixed-function unit cannot do (dual source) needs a blend shader.
    targets[1].state.src_color = BlendFactor::Src1Color;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), r) == StateError::NeedsBlendShader);
    targets[1].state.src_color = BlendFactor::SrcAlpha;
    // A vertex state needs a vertex program.
    RendererStateRequest v;
    v.arch = arch;
    v.stage = ProgramStage::Vertex;
    CHECK(write_renderer_state(ByteView(out, sizeof(out)), v) == StateError::BadRequest);
    v.program = &vp;
    CHECK(write_renderer_state(ByteView(out, kRendererStateBytes), v) == StateError::None);
  }
}

void test_fragment_rules() {
  RendererStateRequest r;
  FragmentRules f = fragment_rules(r);   // no program
  CHECK(f.pixel_kill == desc::common::pixel_kill::kForceEarly && f.zs_update == desc::common::pixel_kill::kForceEarly && f.shader_modifies_coverage &&
        f.allow_forward_pixel_to_kill && f.allow_forward_pixel_to_be_killed);
  const ShaderProgram discard = fake_program(ProgramStage::Fragment, 7, bt::kFlagDiscards);
  r.program = &discard;
  f = fragment_rules(r);
  CHECK(f.pixel_kill == desc::common::pixel_kill::kForceLate && f.zs_update == desc::common::pixel_kill::kForceLate && !f.allow_forward_pixel_to_kill &&
        f.allow_forward_pixel_to_be_killed && f.depth_source == desc::common::depth_source::kFixedFunction);
  const ShaderProgram depth = fake_program(ProgramStage::Fragment, 7, bt::kFlagWritesDepth);
  r.program = &depth;
  f = fragment_rules(r);
  CHECK(f.pixel_kill == desc::common::pixel_kill::kForceLate && !f.allow_forward_pixel_to_be_killed &&
        f.depth_source == desc::common::depth_source::kShader);
  const ShaderProgram plain = fake_program(ProgramStage::Fragment, 7);
  r.program = &plain;
  r.alpha_to_coverage = true;
  f = fragment_rules(r);
  CHECK(f.pixel_kill == desc::common::pixel_kill::kForceLate);
}

void test_draw_viewport() {
  DrawFields d;
  d.state = 0x1000;
  d.thread_storage = 0x2000;
  d.position = 0x3010;
  d.viewport = 0x4020;
  d.textures = 0x5020;
  d.samplers = 0x6020;
  d.push_uniforms = 0x7008;
  d.attribute_buffers = 0x8010;
  d.attributes = 0x9008;
  d.varying_buffers = 0xA010;
  d.varyings = 0xB008;
  d.offset_start = -3;
  d.instance_size = 1;
  d.cull_back = true;
  d.front_ccw = false;
  uint8_t out[kDrawBytes + 4];
  memset(out, 0xAA, sizeof(out));
  CHECK(write_draw(ByteView(out, kDrawBytes), d));
  const ConstByteView s(out, kDrawBytes);
  namespace dr = desc::common::draw;
  CHECK(field(s, dr::kState) == 0x1000 && field(s, dr::kThreadStorage) == 0x2000 && field(s, dr::kPosition) == 0x3010 &&
        field(s, dr::kViewport) == 0x4020 && field(s, dr::kTextures) == 0x5020 && field(s, dr::kSamplers) == 0x6020 &&
        field(s, dr::kPushUniforms) == 0x7008 && field(s, dr::kVaryings) == 0xB008);
  CHECK(field(s, dr::kOffsetStart) == 0xFFFFFFFDu && field(s, dr::kCullBackFace) == 1 && field(s, dr::kFrontFaceCCW) == 0);
  CHECK(out[kDrawBytes] == 0xAA);
  CHECK(!write_draw(ByteView(out, kDrawBytes - 1), d));
  // Each alignment rule, and the two required pointers.
  struct Bad { uint64_t DrawFields::*member; uint64_t value; };
  for (const Bad bad : {Bad{&DrawFields::state, 0}, Bad{&DrawFields::state, 0x1020}, Bad{&DrawFields::thread_storage, 0},
                        Bad{&DrawFields::thread_storage, 0x2010}, Bad{&DrawFields::textures, 0x5010}, Bad{&DrawFields::samplers, 0x6010},
                        Bad{&DrawFields::attribute_buffers, 0x8008}, Bad{&DrawFields::attributes, 0x9004}, Bad{&DrawFields::push_uniforms, 0x7004},
                        Bad{&DrawFields::position, 0x3008}, Bad{&DrawFields::viewport, 0x4010}}) {
    DrawFields b = d;
    b.*bad.member = bad.value;
    CHECK(!write_draw(ByteView(out, kDrawBytes), b));
  }
  DrawFields f = d;
  f.flat_shading_vertex = 2;
  CHECK(!write_draw(ByteView(out, kDrawBytes), f));

  ViewportFields v;
  v.max_x_bits = float_bits_of(640);
  v.max_y_bits = float_bits_of(480);
  v.scissor_max_x = 639;
  v.scissor_max_y = 479;
  uint8_t vp[kViewportBytes];
  CHECK(write_viewport(ByteView(vp, sizeof(vp)), v));
  namespace vpd = desc::common::viewport;
  const ConstByteView vs(vp, sizeof(vp));
  CHECK(field(vs, vpd::kMaximumX) == bits_of(640.0f) && field(vs, vpd::kMaximumY) == bits_of(480.0f) && field(vs, vpd::kMaximumZ) == bits_of(1.0f));
  CHECK(field(vs, vpd::kScissorMaximumX) == 639 && field(vs, vpd::kScissorMaximumY) == 479);
  CHECK(float_bits_of(0) == 0 && float_bits_of(1) == bits_of(1.0f) && float_bits_of(65536) == bits_of(65536.0f) && float_bits_of(3) == bits_of(3.0f));
  CHECK(!write_viewport(ByteView(vp, sizeof(vp) - 1), v));
  ViewportFields w = v;
  w.scissor_max_x = 0x10000;
  CHECK(!write_viewport(ByteView(vp, sizeof(vp)), w));
  w = v;
  w.scissor_min_y = 480;
  CHECK(!write_viewport(ByteView(vp, sizeof(vp)), w));

  uint8_t ub[kUniformBufferBytes];
  CHECK(write_uniform_buffer(ByteView(ub, sizeof(ub)), 0x10000, 40));
  CHECK(field(ConstByteView(ub, 8), desc::common::uniform_buffer::kEntries) == 3 && field(ConstByteView(ub, 8), desc::common::uniform_buffer::kPointer) == 0x10000);
  CHECK(!write_uniform_buffer(ByteView(ub, sizeof(ub)), 0x10008, 40));
  CHECK(!write_uniform_buffer(ByteView(ub, sizeof(ub)), 0, 40));
  CHECK(!write_uniform_buffer(ByteView(ub, sizeof(ub)), 0x10000, 0));
  CHECK(!write_uniform_buffer(ByteView(ub, sizeof(ub)), 0x10000, 4097 * 16));
  CHECK(!write_uniform_buffer(ByteView(ub, 7), 0x10000, 16));
}

void test_varyings() {
  VaryingLayout l;
  CHECK(plan_varyings(3, false, 10, &l));
  CHECK(l.records == 3 && l.linked == 2 && !l.point_size && l.linked_stride == 32 && l.position_offset == 0);
  CHECK(l.linked_offset == 192 && l.bytes == 192 + 320 && l.bytes % 64 == 0);   // 10 x 16 positions padded to 192, 10 x 32
  CHECK(plan_varyings(1, true, 5, &l));
  CHECK(l.records == kVaryingRecordCount && l.linked == 0 && l.point_size && l.point_size_offset % 64 == 0 && l.bytes >= l.point_size_offset + 20);
  CHECK(plan_varyings(0, false, 1, &l) && l.records >= 1);
  CHECK(!plan_varyings(38, false, 1, &l));
  CHECK(!plan_varyings(3, false, 0xFFFFFFFFu, &l) || l.bytes >= 0xFFFFFFFFull * 48);
  // The records: position, linked records, unbound ones up to the point size.
  CHECK(plan_varyings(3, true, 4, &l));
  static uint8_t buffers[8 * kAttributeBufferRecordBytes], records[kVaryingRecordCount * kAttributeRecordBytes];
  CHECK(write_varyings(7, l, 0x100000, ByteView(buffers, l.buffer_count * kAttributeBufferRecordBytes),
                       ByteView(records, l.records * kAttributeRecordBytes)) == AttributeError::None);
  CHECK(write_varyings(7, l, 0x100000, ByteView(buffers, kAttributeBufferRecordBytes),
                       ByteView(records, l.records * kAttributeRecordBytes)) != AttributeError::None);
  CHECK(write_varyings(7, l, 0x100000, ByteView(buffers, l.buffer_count * kAttributeBufferRecordBytes),
                       ByteView(records, l.records * kAttributeRecordBytes - 1)) != AttributeError::None);
  CHECK(write_varyings(7, l, 0x100020, ByteView(buffers, l.buffer_count * kAttributeBufferRecordBytes),
                       ByteView(records, l.records * kAttributeRecordBytes)) != AttributeError::None);   // misaligned memory
}

// --- passes ---------------------------------------------------------------------------------------------------------------------------------------

void test_pass() {
  static uint8_t memory[256u << 10] __attribute__((aligned(4096)));
  const uint64_t va = 0x800000;
  DescriptorArena arena(ByteView(memory, sizeof(memory)), va);
  ByteView taken;
  uint64_t at = 0;
  CHECK(arena.take(10, 64, &taken, &at) && at == va && taken.size() == 10 && arena.used() == 10);
  CHECK(arena.take(1, 64, &taken, &at) && at == va + 64);
  CHECK(!arena.take(1, 48, &taken, &at));                     // not a power of two
  CHECK(!arena.take(sizeof(memory), 1, &taken, &at) && arena.used() == 65);
  arena.rewind(10);
  CHECK(arena.used() == 10);
  arena.rewind(1000);
  CHECK(arena.used() == 10);
  arena.reset();

  const FormatInfo* bgra = find_format(graphics::Format::B8G8R8A8Unorm);
  FramebufferRequest f;
  f.arch = 7;
  f.color_tile_buffer_bytes = 16384;
  f.depth_tile_buffer_bytes = 8192;
  f.width = 64;
  f.height = 32;
  f.max_x = 63;
  f.max_y = 31;
  f.sample_positions = 0x900000;
  f.colors[0].format = bgra;
  f.colors[0].layout = ImageLayout::Linear;
  f.colors[0].base = 0xA00000;
  f.colors[0].row_stride = 256;
  f.colors[0].surface_stride = 256 * 32;
  f.colors[0].write = true;
  f.colors[0].clear = true;
  TilerSetup t;
  t.levels = 8;
  t.heap_va = 0xB00000;
  t.heap_bytes = 1u << 20;
  PassBuilder builder;
  PassChains chains;
  uint8_t draw[kDrawBytes] = {};
  DrawJob job;
  job.vertex_draw = ConstByteView(draw, kDrawBytes);
  job.fragment_draw = ConstByteView(draw, kDrawBytes);
  CHECK(vertex_invocation(3, 1, &job.invocation));
  job.primitive.mode = DrawMode::Triangles;
  job.primitive.count = 3;
  CHECK(builder.add_draw(arena, job) == PassError::NotBegun && builder.finish(arena, &chains) == PassError::NotBegun);
  CHECK(builder.begin(arena, f, t) == PassError::None && builder.begun() && builder.tiler_context() != 0);
  CHECK(builder.add_draw(arena, job) == PassError::None && builder.add_draw(arena, job) == PassError::None && builder.draws() == 2);
  CHECK(builder.finish(arena, &chains) == PassError::None && !builder.begun());
  CHECK(chains.jobs == 4 && chains.vertex_tiler_head != 0 && chains.fragment_job != 0 && chains.tiler_context == builder.tiler_context());
  // Walk the chain in the arena: vertex, tiler, vertex, tiler, each pointing at the next, the last ending it.
  uint64_t next = chains.vertex_tiler_head;
  uint32_t walked = 0;
  const uint32_t kinds[4] = {desc::common::job_type::kVertex, desc::common::job_type::kTiler, desc::common::job_type::kVertex,
                             desc::common::job_type::kTiler};
  while (next != 0 && walked < 8) {
    CHECK(next >= va && next - va < sizeof(memory));
    const ConstByteView header(memory + (next - va), 32);
    CHECK(walked < 4 && field(header, desc::common::job_header::kType) == kinds[walked]);
    if (kinds[walked] == desc::common::job_type::kTiler) {
      uint64_t pointer = 0;
      memcpy(&pointer, memory + (next - va) + desc::common::tiler_job::kTiler, 8);
      CHECK(pointer == chains.tiler_context);
    }
    next = field(header, desc::common::job_header::kNext);
    ++walked;
  }
  CHECK(walked == 4);
  CHECK(field(ConstByteView(memory + (chains.fragment_job - va), 64), desc::common::job_header::kType) == desc::common::job_type::kFragment);
  CHECK((chains.framebuffer & ~uint64_t{63}) >= va && (chains.framebuffer & ~uint64_t{63}) - va < sizeof(memory));
  CHECK(arena.written().size() == arena.used());
  // A pass with no draws has only the fragment job.
  arena.reset();
  CHECK(builder.begin(arena, f, t) == PassError::None && builder.finish(arena, &chains) == PassError::None && chains.vertex_tiler_head == 0 &&
        chains.jobs == 0);
  // Refusals: a framebuffer the planner refuses, a heap too small, a full arena that rewinds.
  FramebufferRequest bad = f;
  bad.width = 0;
  arena.reset();
  CHECK(builder.begin(arena, bad, t) == PassError::Framebuffer && builder.framebuffer_error() != FramebufferError::None);
  TilerSetup small = t;
  small.heap_bytes = 0;
  arena.reset();
  CHECK(builder.begin(arena, f, small) == PassError::Tiler);
  DescriptorArena tiny(ByteView(memory, 2048), va);
  CHECK(builder.begin(tiny, f, t) == PassError::None || builder.begin(tiny, f, t) == PassError::ArenaFull);
  if (builder.begun()) {
    PassError e = PassError::None;
    uint32_t n = 0;
    while ((e = builder.add_draw(tiny, job)) == PassError::None && n < 100) ++n;
    const uint64_t used = tiny.used();
    CHECK(e == PassError::ArenaFull && builder.add_draw(tiny, job) == PassError::ArenaFull && tiny.used() == used);
  }
  PassBuilder chained;
  arena.reset();
  CHECK(chained.begin(arena, f, t) == PassError::None);
  DrawJob broken = job;
  broken.vertex_draw = ConstByteView(draw, kDrawBytes - 1);
  const uint64_t before = arena.used();
  CHECK(chained.add_draw(arena, broken) == PassError::BadDraw && arena.used() == before);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_programs();
  test_code_heap();
  test_push_uniforms();
  test_renderer_state();
  test_fragment_rules();
  test_draw_viewport();
  test_varyings();
  test_pass();
  if (g_failed) {
    printf("MaliBifrostRendererStateTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostRendererStateTest: all passed\n");
  return 0;
}
