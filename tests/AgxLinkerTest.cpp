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

// The pipeline linker (G6c), the helper and scratch per stage and the occlusion counters (G6d): the linked code byte for byte against the
// prolog, main program and epilog built on their own; the stage layouts; the epilog's view of every kind of target format; the varying
// state against agx_link_varyings and agx_write_cf_bindings for the three provoking vertices; the uniforms of both conventions at their
// halves (attributes, base vertex and instance, draw id, constants with missing rows, layer counts, blend constants, root table) and
// every refusal. Against the firmware model for all four chip and firmware combinations: the code heap (alignment, the cleared tail,
// reuse, a program larger than a chunk, foreign frees); pipelines (create, the variant cache, the limit, release) with their code read
// back from the USC heap; a resolved draw encoded by the pass, walked block by block (the VDM binding of the linked vertex program, its
// uniforms, the PPP record's varying words, the fragment block naming the variant, the coefficient table, the read-back sampler of a
// spilling variant) and submitted; a variant of other formats refused by the pass; the helper runtime (header and block lists read
// back, growth with the old memory retired, the command's helper fields and VERTEX_SCRATCH, the Registers records' Spill size); the
// occlusion pool (reset, read, the command's ISP_OCLQRY_BASE, refused indices); out of memory at every allocation.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeAgxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxLinker.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxScratch.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSubmit.hpp"

using namespace agxrig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using gpu::ShaderError;

uint32_t f32(float v) {
  uint32_t b;
  memcpy(&b, &v, 4);
  return b;
}
uint32_t le32(ConstByteView v, uint64_t at) {
  uint32_t x = 0;
  if (at + 4 <= v.size()) memcpy(&x, v.data() + at, 4);
  return x;
}
uint64_t le64(ConstByteView v, uint64_t at) {
  uint64_t x = 0;
  if (at + 8 <= v.size()) memcpy(&x, v.data() + at, 8);
  return x;
}

const char* kVertexText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], COLOR\nDCL OUT[3], PSIZE\nDCL CONST[0..1]\n"
    "DCL TEMP[0]\nMAD TEMP[0], IN[0], CONST[0], CONST[1]\nMOV OUT[0], TEMP[0]\nMOV OUT[1], IN[1]\nMOV OUT[2], IN[0]\n"
    "MOV OUT[3].x, CONST[1].xxxx\nEND\n";
// The same, writing COLOR[0] to all eight targets.
const char* kFragmentAllText =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL OUT[0], COLOR\n"
    "DCL CONST[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nDCL TEMP[0]\nTEX TEMP[0], IN[0], SAMP[0], 2D_ARRAY\n"
    "MAD OUT[0], TEMP[0], IN[1], CONST[0]\nEND\n";
const char* kFragmentText =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL OUT[0], COLOR\nDCL CONST[0]\nDCL SAMP[0]\n"
    "DCL SVIEW[0], 2D_ARRAY, FLOAT\nDCL TEMP[0]\nTEX TEMP[0], IN[0], SAMP[0], 2D_ARRAY\nMAD OUT[0], TEMP[0], IN[1], CONST[0]\nEND\n";

bool compile(allocators::IAllocator& allocator, const char* text, gpu::ShaderBackendStage stage, gpu::ShaderBinary& out, uint32_t targets = 1) {
  const AgxShaderBackend backend(allocator);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  gpu::ShaderOptions options;
  options.standalone = stage != gpu::ShaderBackendStage::Fragment;
  options.color_targets = targets;
  const ShaderError e = backend.compile(source, options, out);
  if (e != ShaderError::None) printf("  compile: %s (line %u)\n", out.message, out.line);
  return e == ShaderError::None;
}

AgxVertexPrologKey two_attributes() {
  AgxVertexPrologKey key;
  key.attributes[0] = {true, AgxAttributeType::Float, 32, 3, false, 1, 12};
  key.attributes[1] = {true, AgxAttributeType::Unorm, 8, 4, true, 2, 4};
  return key;
}

// ------------------------------------------------------------------------------------------------------------------- pure parts

void test_link_vertex(drivertest::DmaArena& arena) {
  gpu::ShaderBinary vs(arena), fs(arena);
  CHECK(compile(arena, kVertexText, gpu::ShaderBackendStage::Vertex, vs) && compile(arena, kFragmentText, gpu::ShaderBackendStage::Fragment, fs));
  ByteBuffer code(arena);
  AgxStageLayout layout;
  const char* message = nullptr;
  CHECK(agx_link_vertex(vs, two_attributes(), code, &layout, &message) == ShaderError::None);
  // The prolog built on its own, then the program.
  ByteBuffer prolog(arena);
  uint32_t prolog_halves = 0;
  AgxVertexPrologKey key = two_attributes();
  key.attribute_count = 2;
  CHECK(agx_vertex_prolog(key, prolog, &prolog_halves, &message) == ShaderError::None && prolog.size() != 0);
  CHECK(code.size() == prolog.size() + vs.code.size() && memcmp(code.view().data(), prolog.view().data(), prolog.size()) == 0 &&
        memcmp(code.view().data() + prolog.size(), vs.code.view().data(), vs.code.size()) == 0);
  const uint32_t main_halves = vs.metadata.target[kAgxTargetGeneralHalves];
  CHECK(layout.general_halves == (main_halves > prolog_halves ? main_halves : prolog_halves) && layout.general_halves % 8 == 0);
  CHECK(layout.attribute_count == 2 && layout.convention_halves == 17 && layout.constant_base == vs.metadata.target[kAgxTargetConstantBase] &&
        layout.constant_rows == 2 && layout.uniform_halves == vs.metadata.target[kAgxTargetUniformHalves] && layout.code_bytes == code.size() &&
        layout.array_samplers == 0 && layout.layer_count_base == kAgxNoSlot);
  // Refusals: an attribute the program reads without a format, a fragment program, an unknown format, the prolog's refusal.
  AgxVertexPrologKey missing = two_attributes();
  missing.attributes[1].enabled = false;
  CHECK(agx_link_vertex(vs, missing, code, &layout, &message) == ShaderError::BadArgument && code.size() == 0 && message[0] != 0);
  CHECK(agx_link_vertex(fs, two_attributes(), code, &layout, &message) == ShaderError::BadArgument);
  AgxVertexPrologKey bad = two_attributes();
  bad.attributes[0].bits = 12;
  CHECK(agx_link_vertex(vs, bad, code, &layout, &message) == ShaderError::BadArgument && code.size() == 0);
  // An extra attribute the program does not read is fetched but harmless.
  AgxVertexPrologKey extra = two_attributes();
  extra.attributes[5] = {true, AgxAttributeType::Float, 32, 4, false, 1, 16};
  CHECK(agx_link_vertex(vs, extra, code, &layout, &message) == ShaderError::None && layout.attribute_count == 2);
  // Out of memory at every allocation.
  for (uint32_t n = 0;; ++n) {
    ByteBuffer c(arena);
    arena.fail_after(n);
    const ShaderError e = agx_link_vertex(vs, two_attributes(), c, &layout, &message);
    arena.clear_failures();
    if (e == ShaderError::None) break;
    CHECK(e == ShaderError::OutOfMemory && c.size() == 0);
    if (n > 100) {
      CHECK(false);
      break;
    }
  }
}

void test_link_fragment(drivertest::DmaArena& arena) {
  gpu::ShaderBinary fs(arena), vs(arena);
  CHECK(compile(arena, kFragmentText, gpu::ShaderBackendStage::Fragment, fs) && compile(arena, kVertexText, gpu::ShaderBackendStage::Vertex, vs));
  const AgxFormatInfo* rgba8 = agx_format("R8G8B8A8_UNORM");
  const AgxFormatInfo* formats[kAgxMaxRenderTargets] = {rgba8};
  AgxTilebufferLayout layout;
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(formats, kAgxMaxRenderTargets), 1, &layout) == Status::Ok);
  AgxEpilogKey key;
  key.layout = &layout;
  AgxTargetBlendState state;
  state.blend.enabled = true;
  state.blend.rgb_src = AgxBlendFactor::SrcAlpha;
  state.blend.rgb_dst = AgxBlendFactor::OneMinusSrcAlpha;
  CHECK(agx_epilog_target(*rgba8, state, &key.targets[0]) == Status::Ok);
  ByteBuffer code(arena);
  AgxFragmentLink link;
  const char* message = nullptr;
  CHECK(agx_link_fragment(fs.code.view(), fs.metadata, key, code, &link, &message) == ShaderError::None);
  // The program, then the epilog built on its own.
  ByteBuffer epilog(arena);
  uint32_t epilog_halves = 0;
  AgxEpilogKey direct = key;
  direct.fragment = &fs.metadata;
  CHECK(agx_fragment_epilog(direct, epilog, &epilog_halves, &message) == ShaderError::None);
  CHECK(code.size() == fs.code.size() + epilog.size() && memcmp(code.view().data(), fs.code.view().data(), fs.code.size()) == 0 &&
        memcmp(code.view().data() + fs.code.size(), epilog.view().data(), epilog.size()) == 0);
  AgxFragmentFacts facts;
  CHECK(agx_fragment_facts(direct, &facts) == Status::Ok && link.facts.reads_tilebuffer == facts.reads_tilebuffer && link.facts.reads_tilebuffer &&
        link.facts.writes_tilebuffer && !link.facts.writes_memory && link.spilled == 0 && link.txf_sampler_state == kAgxNoSlot);
  CHECK(link.stage.convention_halves == kAgxFragmentUniformHalves && link.stage.array_samplers == 1 &&
        link.stage.layer_count_base == fs.metadata.target[kAgxTargetLayerCountBase] && link.stage.sampler_states == 1 &&
        link.stage.texture_states == 1 && link.stage.constant_rows == 1 && link.stage.code_bytes == code.size());
  const uint32_t main_halves = fs.metadata.target[kAgxTargetGeneralHalves];
  CHECK(link.stage.general_halves == (main_halves > epilog_halves ? main_halves : epilog_halves));

  // Eight 4x RGBA8 targets: the last spills, and the read-back sampler takes the state after the program's own.
  const AgxFormatInfo* eight[kAgxMaxRenderTargets];
  for (const AgxFormatInfo*& f : eight) f = rgba8;
  AgxTilebufferLayout spill;
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(eight, kAgxMaxRenderTargets), 4, &spill) == Status::Ok && spill.spilled[7]);
  AgxEpilogKey spill_key;
  spill_key.layout = &spill;
  for (AgxEpilogTarget& t : spill_key.targets) CHECK(agx_epilog_target(*rgba8, state, &t) == Status::Ok);
  // A program that writes only target 0 never touches the spilled one: no read-back sampler.
  CHECK(agx_link_fragment(fs.code.view(), fs.metadata, spill_key, code, &link, &message) == ShaderError::None);
  CHECK(link.txf_sampler_state == kAgxNoSlot && link.spilled == 0 && !link.facts.writes_memory);
  gpu::ShaderBinary all(arena);
  CHECK(compile(arena, kFragmentAllText, gpu::ShaderBackendStage::Fragment, all, 8));
  CHECK(agx_link_fragment(all.code.view(), all.metadata, spill_key, code, &link, &message) == ShaderError::None);
  uint32_t spilled_mask = 0;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) spilled_mask |= spill.spilled[i] ? 1u << i : 0u;
  CHECK(link.txf_sampler_state == 1 && link.spilled == spilled_mask && (spilled_mask & 0x80) != 0 && link.facts.writes_memory);
  // No free sampler state for the read-back.
  gpu::ShaderMetadata full = all.metadata;
  full.target[kAgxTargetSamplerStates] = kAgxMaxSamplerStates;
  CHECK(agx_link_fragment(all.code.view(), full, spill_key, code, &link, &message) == ShaderError::TooLarge && code.size() == 0);
  // Refusals: no layout, a vertex program, no code, an epilog refusal (an integer render format for unorm numbers).
  AgxEpilogKey none = key;
  none.layout = nullptr;
  CHECK(agx_link_fragment(fs.code.view(), fs.metadata, none, code, &link, &message) == ShaderError::BadArgument);
  CHECK(agx_link_fragment(vs.code.view(), vs.metadata, key, code, &link, &message) == ShaderError::BadArgument);
  CHECK(agx_link_fragment(ConstByteView(), fs.metadata, key, code, &link, &message) == ShaderError::BadArgument);
  AgxEpilogKey wrong = key;
  wrong.targets[0].render_format = static_cast<uint8_t>(AgxRenderFormat::kI8);
  CHECK(agx_link_fragment(fs.code.view(), fs.metadata, wrong, code, &link, &message) != ShaderError::None && code.size() == 0);
}

void test_epilog_targets() {
  AgxTargetBlendState state;
  state.write_mask = 0x5;
  AgxEpilogTarget t;
  CHECK(agx_epilog_target(*agx_format("R8G8B8A8_UNORM"), state, &t) == Status::Ok && t.bound && t.numbers == AgxTargetNumbers::Unorm &&
        t.render_format == static_cast<uint8_t>(AgxRenderFormat::kU8norm) && t.components == 4 && t.write_mask == 0x5);
  CHECK(agx_epilog_target(*agx_format("R8G8_SNORM"), state, &t) == Status::Ok && t.numbers == AgxTargetNumbers::Snorm && t.components == 2);
  CHECK(agx_epilog_target(*agx_format("R16G16B16A16_FLOAT"), state, &t) == Status::Ok && t.numbers == AgxTargetNumbers::Float &&
        t.render_format == static_cast<uint8_t>(AgxRenderFormat::kF16));
  CHECK(agx_epilog_target(*agx_format("R8_UINT"), state, &t) == Status::Ok && t.numbers == AgxTargetNumbers::Integer && !t.integer_signed &&
        t.channel_bits[0] == 8 && t.channel_bits[1] == 32 && t.channel_bits[3] == 32);
  CHECK(agx_epilog_target(*agx_format("R16G16_SINT"), state, &t) == Status::Ok && t.integer_signed && t.channel_bits[0] == 16 &&
        t.channel_bits[1] == 16 && t.channel_bits[2] == 32);
  // B10G10R10A2: API red is the stored third channel; every width is 10 except alpha's 2.
  CHECK(agx_epilog_target(*agx_format("B10G10R10A2_UINT"), state, &t) == Status::Ok && t.channel_bits[0] == 10 && t.channel_bits[2] == 10 &&
        t.channel_bits[3] == 2);
  CHECK(agx_epilog_target(*agx_format("ETC2_RGB8"), state, &t) == Status::Unsupported && !t.bound);
  state.write_mask = 0x10;
  CHECK(agx_epilog_target(*agx_format("R8G8B8A8_UNORM"), state, &t) == Status::Unsupported);
}

void test_varyings(drivertest::DmaArena& arena) {
  gpu::ShaderBinary vs(arena), fs(arena);
  CHECK(compile(arena, kVertexText, gpu::ShaderBackendStage::Vertex, vs) && compile(arena, kFragmentText, gpu::ShaderBackendStage::Fragment, fs));
  const uint32_t slots = vs.metadata.target[kAgxTargetVertexOutputs];
  CHECK(slots == 4 + 8 + 1 && vs.metadata.target[kAgxTargetPointSizeSlot] == 12);
  static constexpr cs::VDMVertex kVertex[3] = {cs::VDMVertex::k0, cs::VDMVertex::k1, cs::VDMVertex::k2};
  for (uint32_t p = 0; p < 3; ++p) {
    AgxVaryingState v;
    CHECK(agx_varying_state(vs.metadata, fs.metadata, p, &v) == Status::Ok);
    AgxVaryingLink link;
    CHECK(agx_link_varyings(vs.metadata, fs.metadata, p, &link) == Status::Ok && link.binding_count == v.link.binding_count);
    uint8_t table[kAgxCfTableBytes];
    uint32_t bytes = 0;
    CHECK(agx_write_cf_bindings(link.slots32, link.coefficient_registers, ArrayView<const AgxCoefficientBinding>(link.bindings, link.binding_count),
                                ByteView(table, sizeof(table)), &bytes) == Status::Ok);
    CHECK(v.cf_bytes == bytes && v.table().size() == bytes && memcmp(v.cf_table, table, bytes) == 0 && bytes == 4 + 4 * link.binding_count);
    // W, then the two inputs: GENERIC[0] perspective from user slot 0, COLOR flat from the provoking vertex at user slot 4.
    CHECK(link.binding_count == 3 && link.bindings[1].shade == cs::ShadeModel::kPerspective && link.bindings[1].base_slot == 1 &&
          link.bindings[2].base_slot == 5 && link.bindings[2].shade != cs::ShadeModel::kPerspective);
    CHECK(v.output_select.varyings && v.output_select.point_size && !v.output_select.frag_coord_z && !v.output_select.clip_distance_plane_0);
    CHECK(v.counts_32.smooth == 8 && v.counts_32.flat == 0 && v.counts_32.linear == 0 && v.counts_16.smooth == 0);
    CHECK(v.output_size == slots && v.vertex_unknown.flat_shading_control == kVertex[p] && !v.vertex_unknown.generate_primitive_id);
  }
  AgxVaryingState v;
  CHECK(agx_varying_state(vs.metadata, fs.metadata, 3, &v) == Status::Invalid);
  CHECK(agx_varying_state(fs.metadata, vs.metadata, 0, &v) == Status::Invalid);
  // A fragment input no vertex output writes.
  gpu::ShaderBinary other(arena);
  CHECK(compile(arena, "FRAG\nDCL IN[0], GENERIC[5], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Fragment, other));
  CHECK(agx_varying_state(vs.metadata, other.metadata, 0, &v) == Status::Invalid);
  // Fragment Z and no user varyings.
  gpu::ShaderBinary pos_vs(arena), z_fs(arena);
  CHECK(compile(arena, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex, pos_vs));
  CHECK(compile(arena, "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].zzzz\nEND\n", gpu::ShaderBackendStage::Fragment, z_fs));
  CHECK(agx_varying_state(pos_vs.metadata, z_fs.metadata, 2, &v) == Status::Ok);
  CHECK(!v.output_select.varyings && !v.output_select.point_size && v.output_select.frag_coord_z == (z_fs.metadata.target[kAgxTargetReadsZ] != 0) &&
        v.counts_32.smooth == 0 && v.output_size == 4);
}

void test_uniforms(drivertest::DmaArena& arena) {
  AgxStageLayout vertex;
  vertex.attribute_count = 2;
  vertex.convention_halves = 17;
  vertex.constant_base = 18;
  vertex.constant_rows = 2;
  vertex.array_samplers = 0x5;
  vertex.layer_count_base = 34;
  vertex.uniform_halves = 34 + 6;
  const AgxVertexBufferBinding attributes[2] = {{0x123456789aull, 7}, {0xfedcba9800ull, 99}};
  uint8_t constants[24];
  for (uint32_t i = 0; i < sizeof(constants); ++i) constants[i] = static_cast<uint8_t>(0x40 + i);   // one and a half rows
  const uint32_t layers[3] = {6, 1, 9};
  AgxVertexUniformInputs in;
  in.attributes = ArrayView<const AgxVertexBufferBinding>(attributes, 2);
  in.base_vertex = 0x11223344;
  in.base_instance = 0x55667788;
  in.draw_id = 0xBEEF;
  in.constants = ConstByteView(constants, sizeof(constants));
  in.layer_counts = ArrayView<const uint32_t>(layers, 3);
  ByteBuffer out(arena);
  CHECK(agx_vertex_uniforms(vertex, in, out) == Status::Ok && out.size() == 80);
  const ConstByteView u = out.view();
  CHECK(le64(u, 0) == 0x123456789aull && le64(u, 8) == 0xfedcba9800ull);        // u0, u4
  CHECK(le32(u, 16) == 7 && le32(u, 20) == 99);                                  // u8, u10 (4n + 2a)
  CHECK(le32(u, 24) == 0x11223344 && le32(u, 28) == 0x55667788 && (le32(u, 32) & 0xFFFF) == 0xBEEF);   // u12, u14, u16
  CHECK(u[34] == 0 && u[35] == 0);                                               // u17: padding to the constants
  CHECK(le32(u, 36) == le32(ConstByteView(constants, 24), 0) && le32(u, 48) == le32(ConstByteView(constants, 24), 12));   // CONST[0]
  CHECK(le32(u, 52) == le32(ConstByteView(constants, 24), 16) && le32(u, 56) == le32(ConstByteView(constants, 24), 20) &&
        le32(u, 60) == 0 && le32(u, 64) == 0);                                   // CONST[1].zw past the block read 0
  CHECK(le32(u, 68) == 6 && le32(u, 72) == 0 && le32(u, 76) == 9);               // SAMP[0] and SAMP[2] (SAMP[1] is not an array)
  // Refusals.
  AgxVertexUniformInputs short_in = in;
  short_in.attributes = ArrayView<const AgxVertexBufferBinding>(attributes, 1);
  CHECK(agx_vertex_uniforms(vertex, short_in, out) == Status::Invalid && out.size() == 0);
  AgxVertexUniformInputs id = in;
  id.draw_id = 0x10000;
  CHECK(agx_vertex_uniforms(vertex, id, out) == Status::Range && out.size() == 0);
  const uint32_t zero[3] = {6, 1, 0};
  AgxVertexUniformInputs zl = in;
  zl.layer_counts = ArrayView<const uint32_t>(zero, 3);
  CHECK(agx_vertex_uniforms(vertex, zl, out) == Status::Invalid);
  AgxVertexUniformInputs few = in;
  few.layer_counts = ArrayView<const uint32_t>(layers, 2);
  CHECK(agx_vertex_uniforms(vertex, few, out) == Status::Invalid);
  AgxStageLayout big = vertex;
  big.uniform_halves = 513;
  CHECK(agx_vertex_uniforms(big, in, out) == Status::Invalid);
  AgxStageLayout small = vertex;
  small.uniform_halves = 40 - 2;   // the last layer count does not fit
  CHECK(agx_vertex_uniforms(small, in, out) == Status::Invalid);
  AgxStageLayout no_base = vertex;
  no_base.layer_count_base = kAgxNoSlot;
  CHECK(agx_vertex_uniforms(no_base, in, out) == Status::Invalid);
  AgxStageLayout fragment_layout = vertex;
  fragment_layout.convention_halves = 16;
  CHECK(agx_vertex_uniforms(fragment_layout, in, out) == Status::Invalid);

  // The fragment convention.
  AgxStageLayout fragment;
  fragment.convention_halves = 16;
  fragment.constant_base = 16;
  fragment.constant_rows = 1;
  fragment.uniform_halves = 24;
  AgxFragmentUniformInputs fi;
  fi.blend_constants[0] = f32(0.25f);
  fi.blend_constants[1] = f32(0.5f);
  fi.blend_constants[2] = f32(0.75f);
  fi.blend_constants[3] = f32(1.0f);
  fi.root_table = 0xabcdef012345ull;
  fi.constants = ConstByteView(constants, 16);
  CHECK(agx_fragment_uniforms(fragment, fi, out) == Status::Ok && out.size() == 48);
  const ConstByteView f = out.view();
  CHECK(le64(f, 0) == 0 && le32(f, 8) == f32(0.25f) && le32(f, 12) == f32(0.5f) && le32(f, 16) == f32(0.75f) && le32(f, 20) == f32(1.0f) &&
        le64(f, 24) == 0xabcdef012345ull && le32(f, 32) == le32(ConstByteView(constants, 16), 0) && le32(f, 44) == le32(ConstByteView(constants, 16), 12));
  AgxStageLayout as_vertex = fragment;
  as_vertex.convention_halves = 17;
  CHECK(agx_fragment_uniforms(as_vertex, fi, out) == Status::Invalid && out.size() == 0);
  // Out of memory.
  arena.fail_after(0);
  ByteBuffer oom(arena);
  CHECK(agx_fragment_uniforms(fragment, fi, oom) == Status::OutOfMemory);
  arena.clear_failures();
}

// ------------------------------------------------------------------------------------------------------------------- against the model

struct Image {
  AgxImageDesc desc;
  AgxImagePlan plan;
  AgxClientBuffer buffer;
};

bool make_image(AgxClient& client, const char* format, uint32_t width, uint32_t height, uint32_t samples, Image* out) {
  const AgxFormatInfo* f = agx_format(format);
  if (!f) return false;
  out->desc.channels = f->channels;
  out->desc.width = width;
  out->desc.height = height;
  out->desc.samples = samples;
  out->desc.renderable = true;
  return agx_plan_image(out->desc, &out->plan) == Status::Ok &&
         client.allocate(out->plan.total_bytes, AgxHeapKind::General, false, &out->buffer) == Status::Ok;
}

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

struct UscSummary {
  std::vector<AgxUscRecord> kinds;
  std::vector<uint64_t> uniform_addresses, sampler_addresses;
  std::vector<uint32_t> uniform_halves;
  uint32_t code = 0, spill_bucket = 0xFF, sampler_count = 0;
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
    if (e.kind == AgxUscRecord::Sampler) {
      cs::USCSampler sm;
      if (cs::unpack(record, &sm)) {
        s.sampler_addresses.push_back(sm.buffer);
        s.sampler_count = static_cast<uint32_t>(sm.count);
      }
    }
    if (e.kind == AgxUscRecord::Shader) {
      cs::USCShader sh;
      if (cs::unpack(record, &sh)) s.code = static_cast<uint32_t>(sh.code);
    }
    if (e.kind == AgxUscRecord::Registers) {
      cs::USCRegisters r;
      if (cs::unpack(record, &r)) s.spill_bucket = static_cast<uint32_t>(r.spill_size);
    }
    return true;
  }, &bytes);
  if (status != Status::Ok) s.kinds.clear();
  return s;
}

void test_code_heap(Rig& rig, AgxClient& client) {
  const uint32_t buffers = client.live_buffers();
  AgxCodeHeap heap(rig.arena, client, 64 * 1024);
  uint8_t code[300];
  for (uint32_t i = 0; i < sizeof(code); ++i) code[i] = static_cast<uint8_t>(i * 7 + 1);
  AgxCode a, b, big;
  CHECK(heap.upload(ConstByteView(code, sizeof(code)), &a) == Status::Ok && a.valid() && a.gpu % kAgxCodeAlignment == 0 && a.bytes == 300);
  uint32_t offset = 0;
  CHECK(client.usc_offset(a.gpu, &offset) && offset == a.usc_offset && offset != 0);
  CHECK(heap.upload(ConstByteView(code, 100), &b) == Status::Ok && b.gpu % kAgxCodeAlignment == 0 && b.gpu >= a.gpu + 300 + kAgxCodeTailBytes &&
        heap.chunk_count() == 1 && heap.program_count() == 2);
  uint8_t back[300] = {};
  CHECK(heap.read(a, 0, ByteView(back, 300)) == Status::Ok && memcmp(back, code, 300) == 0);
  CHECK(heap.read(a, 200, ByteView(back, 101)) == Status::Range && heap.read(AgxCode(), 0, ByteView(back, 1)) == Status::Range);
  // A program larger than a chunk gets its own.
  std::vector<uint8_t> large(100 * 1024, 0x5A);
  CHECK(heap.upload(ConstByteView(large.data(), large.size()), &big) == Status::Ok && heap.chunk_count() == 2);
  // Freed space is reused, and the tail of a reused range is cleared again.
  const uint64_t first = a.gpu;
  CHECK(heap.free(a) && !a.valid() && heap.program_count() == 2);
  AgxCode c;
  CHECK(heap.upload(ConstByteView(code, 8), &c) == Status::Ok && c.gpu == first);
  AgxCode tail = c;
  tail.bytes = 8 + kAgxCodeTailBytes;   // read past the program into its tail
  uint8_t t[8 + kAgxCodeTailBytes];
  CHECK(heap.read(tail, 0, ByteView(t, sizeof(t))) == Status::Ok && memcmp(t, code, 8) == 0);
  bool zero = true;
  for (uint32_t i = 8; i < sizeof(t); ++i) zero &= t[i] == 0;
  CHECK(zero);
  // Foreign and empty programs.
  AgxCode foreign;
  foreign.gpu = 0x123;
  foreign.bytes = 4;
  CHECK(!heap.free(foreign));
  AgxCode empty;
  CHECK(heap.free(empty) && heap.upload(ConstByteView(), &empty) == Status::Invalid && !empty.valid());
  // Out of memory for a new chunk: nothing stays allocated.
  rig.arena.fail_after(0);
  AgxCode none;
  CHECK(heap.upload(ConstByteView(large.data(), large.size()), &none) == Status::OutOfMemory && !none.valid() && heap.chunk_count() == 2);
  rig.arena.clear_failures();
  heap.release_all();
  CHECK(heap.chunk_count() == 0 && client.live_buffers() == buffers);
}

struct Programs {
  gpu::ShaderBinary vs, fs, fs_all;
  explicit Programs(allocators::IAllocator& a) : vs(a), fs(a), fs_all(a) {}
};

AgxGraphicsPipelineDesc pipeline_desc(const Programs& p) {
  AgxGraphicsPipelineDesc d;
  d.vertex = &p.vs;
  d.fragment = &p.fs;
  d.prolog = two_attributes();
  d.raster.cull_back = false;
  d.targets[0].blend.enabled = true;
  d.targets[0].blend.rgb_src = AgxBlendFactor::SrcAlpha;
  d.targets[0].blend.rgb_dst = AgxBlendFactor::OneMinusSrcAlpha;
  return d;
}

void test_pipeline(Rig& rig, AgxClient& client, const Programs& progs) {
  const uint32_t buffers = client.live_buffers();
  AgxCodeHeap heap(rig.arena, client);
  {
    AgxGraphicsPipeline pipeline(rig.arena, heap);
    const char* message = nullptr;
    const AgxPassFormats formats{};
    const AgxFragmentVariant* v = nullptr;
    CHECK(pipeline.variant(formats, &v, &message) == Status::Invalid && v == nullptr);
    CHECK(pipeline.create(pipeline_desc(progs), &message) == Status::Ok && pipeline.created() && heap.program_count() == 1);
    CHECK(pipeline.create(pipeline_desc(progs), &message) == Status::Invalid);
    // The vertex code in the heap is the linked program.
    ByteBuffer linked(rig.arena);
    AgxStageLayout layout;
    CHECK(agx_link_vertex(progs.vs, two_attributes(), linked, &layout, &message) == ShaderError::None);
    std::vector<uint8_t> back(linked.size());
    CHECK(pipeline.vertex_code().bytes == linked.size() && heap.read(pipeline.vertex_code(), 0, ByteView(back.data(), back.size())) == Status::Ok &&
          memcmp(back.data(), linked.view().data(), back.size()) == 0 && pipeline.vertex_layout().general_halves == layout.general_halves);
    CHECK(pipeline.varyings(0) && pipeline.varyings(2) && pipeline.varyings(3) == nullptr &&
          pipeline.varyings(1)->vertex_unknown.flat_shading_control == cs::VDMVertex::k1);
    // Variants: linked on first use, then cached; other formats or another sample count give another.
    AgxPassFormats f1;
    f1.formats[0] = agx_format("R8G8B8A8_UNORM");
    const AgxFragmentVariant *a = nullptr, *b = nullptr, *c = nullptr;
    CHECK(pipeline.variant(f1, &a, &message) == Status::Ok && a && pipeline.variant_count() == 1 && heap.program_count() == 2);
    CHECK(pipeline.variant(f1, &b, &message) == Status::Ok && b == a && pipeline.variant_count() == 1 && pipeline.owns(a));
    AgxPassFormats f2 = f1;
    f2.samples = 4;
    CHECK(pipeline.variant(f2, &c, &message) == Status::Ok && c != a && c->layout.samples == 4 && pipeline.variant_count() == 2);
    // The variant's code is the program and the epilog for its formats.
    AgxEpilogKey key;
    key.layout = &a->layout;
    CHECK(agx_epilog_target(*f1.formats[0], pipeline_desc(progs).targets[0], &key.targets[0]) == Status::Ok);
    ByteBuffer fragment(rig.arena);
    AgxFragmentLink link;
    CHECK(agx_link_fragment(progs.fs.code.view(), progs.fs.metadata, key, fragment, &link, &message) == ShaderError::None);
    std::vector<uint8_t> fback(fragment.size());
    CHECK(a->code.bytes == fragment.size() && heap.read(a->code, 0, ByteView(fback.data(), fback.size())) == Status::Ok &&
          memcmp(fback.data(), fragment.view().data(), fback.size()) == 0);
    // Refused formats: a target that cannot be rendered to, a bad sample count.
    AgxPassFormats bad = f1;
    bad.formats[1] = agx_format("ETC2_RGB8");
    CHECK(pipeline.variant(bad, &c, &message) != Status::Ok && c == nullptr && pipeline.variant_count() == 2);
    AgxPassFormats three = f1;
    three.samples = 3;
    CHECK(pipeline.variant(three, &c, &message) != Status::Ok && pipeline.variant_count() == 2);
    // The cache's limit.
    const char* names[] = {"R8G8B8A8_UNORM", "B8G8R8A8_UNORM", "R16G16B16A16_FLOAT", "R8G8_SNORM", "R8_UINT", "R16G16_SINT", "R8_UNORM", "R8G8_UNORM"};
    Status last = Status::Ok;
    for (uint32_t i = 0; i < 8 && last == Status::Ok; ++i) {
      for (uint32_t s = 0; s < 3 && last == Status::Ok; ++s) {
        for (uint32_t slot = 1; slot < 5 && last == Status::Ok; ++slot) {
          AgxPassFormats f;
          f.samples = 1u << s;
          f.formats[0] = agx_format("R8G8B8A8_UNORM");
          f.formats[slot] = agx_format(names[i]);
          last = pipeline.variant(f, &c, &message);
        }
      }
    }
    CHECK(last == Status::Range && pipeline.variant_count() == kAgxMaxFragmentVariants && message[0] != 0);
    pipeline.release();
    CHECK(heap.program_count() == 0 && !pipeline.created() && pipeline.variant_count() == 0);
  }
  {
    // Refusals of create: no programs, swapped stages, a varying the vertex program does not write, an attribute without a format.
    AgxGraphicsPipeline pipeline(rig.arena, heap);
    const char* message = nullptr;
    AgxGraphicsPipelineDesc d = pipeline_desc(progs);
    d.fragment = nullptr;
    CHECK(pipeline.create(d, &message) == Status::Invalid);
    d = pipeline_desc(progs);
    d.fragment = &progs.vs;
    CHECK(pipeline.create(d, &message) == Status::Invalid);
    d = pipeline_desc(progs);
    d.vertex = &progs.fs;
    CHECK(pipeline.create(d, &message) == Status::Invalid);
    gpu::ShaderBinary other(rig.arena);
    CHECK(compile(rig.arena, "FRAG\nDCL IN[0], GENERIC[5], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Fragment, other));
    d = pipeline_desc(progs);
    d.fragment = &other;
    CHECK(pipeline.create(d, &message) == Status::Invalid && message[0] != 0);
    d = pipeline_desc(progs);
    d.prolog.attributes[0].enabled = false;
    CHECK(pipeline.create(d, &message) == Status::Invalid && !pipeline.created() && heap.program_count() == 0);
  }
  // Out of memory at every allocation of create and the first variant.
  for (uint32_t n = 0;; ++n) {
    AgxGraphicsPipeline pipeline(rig.arena, heap);
    const char* message = nullptr;
    AgxPassFormats f;
    f.formats[0] = agx_format("R8G8B8A8_UNORM");
    const AgxFragmentVariant* v = nullptr;
    rig.arena.fail_after(n);
    Status status = pipeline.create(pipeline_desc(progs), &message);
    if (status == Status::Ok) status = pipeline.variant(f, &v, &message);
    rig.arena.clear_failures();
    if (status == Status::Ok) {
      CHECK(v != nullptr && heap.program_count() == 2);
      break;
    }
    CHECK(status == Status::OutOfMemory);
    pipeline.release();
    CHECK(heap.program_count() == 0);
    if (n > 500) {
      CHECK(false);
      break;
    }
  }
  heap.release_all();
  CHECK(client.live_buffers() == buffers);
}

// A pipeline, a pass of one RGBA8 target and a resolved draw, as the 3D device will build them.
struct DrawRig {
  Rig& rig;
  AgxClient& client;
  AgxCodeHeap heap;
  AgxGraphicsPipeline pipeline;
  AgxArena general, usc;
  Image color;
  std::vector<uint8_t> textures, samplers;
  AgxVertexBufferBinding attributes[2] = {{0x10000000ull, 15}, {0x10001000ull, 3}};
  uint32_t layers[1] = {5};
  uint8_t vconst[32] = {}, fconst[16] = {};
  DrawRig(Rig& r, AgxClient& c) : rig(r), client(c), heap(r.arena, c), pipeline(r.arena, heap), general(r.arena, c, AgxHeapKind::General),
                                  usc(r.arena, c, AgxHeapKind::Usc) {}
  ~DrawRig() { client.release(color.buffer); }
};

AgxPassSetup one_target(DrawRig& d) {
  AgxPassSetup s;
  s.width = 64;
  s.height = 32;
  s.targets[0].format = agx_format("R8G8B8A8_UNORM");
  s.targets[0].desc = &d.color.desc;
  s.targets[0].plan = &d.color.plan;
  s.targets[0].address = d.color.buffer.gpu;
  s.targets[0].op = AgxBackgroundOp::Clear;
  return s;
}

AgxDrawBindings bindings_of(DrawRig& d) {
  AgxDrawBindings b;
  b.attributes = ArrayView<const AgxVertexBufferBinding>(d.attributes, 2);
  b.base_vertex = 4;
  b.base_instance = 2;
  b.draw_id = 1;
  for (uint32_t i = 0; i < sizeof(d.vconst); ++i) d.vconst[i] = static_cast<uint8_t>(i + 1);
  for (uint32_t i = 0; i < sizeof(d.fconst); ++i) d.fconst[i] = static_cast<uint8_t>(0x80 + i);
  b.vertex_constants = ConstByteView(d.vconst, sizeof(d.vconst));
  b.fragment.blend_constants[3] = f32(0.5f);
  b.fragment.constants = ConstByteView(d.fconst, sizeof(d.fconst));
  b.fragment.layer_counts = ArrayView<const uint32_t>(d.layers, 1);
  b.fragment_textures = ConstByteView(d.textures.data(), d.textures.size());
  b.fragment_samplers = ConstByteView(d.samplers.data(), d.samplers.size());
  b.viewport = {f32(0), f32(0), f32(64), f32(32), f32(0), f32(1)};
  b.draw.count = 3;
  return b;
}

bool prepare(DrawRig& d, const Programs& progs, bool all_targets = false) {
  const char* message = nullptr;
  if (!make_image(d.client, "R8G8B8A8_UNORM", 64, 32, 1, &d.color)) return false;
  d.textures.assign(kAgxDescriptorBytes, 0x22);
  d.samplers.assign(kAgxSamplerBytes, 0x33);
  AgxGraphicsPipelineDesc desc = pipeline_desc(progs);
  if (all_targets) {
    desc.fragment = &progs.fs_all;
    for (AgxTargetBlendState& t : desc.targets) t = desc.targets[0];
  }
  return d.pipeline.create(desc, &message) == Status::Ok;
}

void test_resolve_and_pass(Rig& rig, AgxClient& client, const Programs& progs) {
  DrawRig d(rig, client);
  CHECK(prepare(d, progs));
  const AgxPassSetup setup = one_target(d);
  const AgxFragmentVariant* variant = nullptr;
  const char* message = nullptr;
  CHECK(d.pipeline.variant(agx_pass_formats(setup), &variant, &message) == Status::Ok);
  if (variant == nullptr) return;
  AgxResolvedDraw resolved(rig.arena);
  AgxDrawBindings b = bindings_of(d);
  CHECK(agx_resolve_draw(d.pipeline, *variant, b, &resolved) == Status::Ok);
  const AgxPassDraw& pd = resolved.draw;
  const AgxStageLayout& vl = d.pipeline.vertex_layout();
  CHECK(pd.vertex_code == d.pipeline.vertex_code().usc_offset && pd.fragment_code == variant->code.usc_offset);
  CHECK(pd.vertex_general_halves == vl.general_halves && pd.fragment_general_halves == variant->link.stage.general_halves);
  CHECK(pd.vertex_uniforms.size() == 2ull * vl.uniform_halves && le64(pd.vertex_uniforms, 0) == 0x10000000ull &&
        le32(pd.vertex_uniforms, 2 * (4 * 2 + 2)) == 3 && le32(pd.vertex_uniforms, 2 * 12) == 4 && le32(pd.vertex_uniforms, 2 * 14) == 2 &&
        le32(pd.vertex_uniforms, 2 * vl.constant_base) == le32(ConstByteView(d.vconst, 32), 0));
  CHECK(pd.fragment_uniforms.size() == 2ull * variant->link.stage.uniform_halves && le32(pd.fragment_uniforms, 20) == f32(0.5f) &&
        le32(pd.fragment_uniforms, 2 * variant->link.stage.layer_count_base) == 5);
  const AgxVaryingState* v = d.pipeline.varyings(0);   // the pipeline's provoking vertex is the first (0)
  CHECK(pd.cf_bindings.size() == v->cf_bytes && memcmp(pd.cf_bindings.data(), v->cf_table, v->cf_bytes) == 0 &&
        pd.cf_binding_count == v->link.binding_count && pd.vertex_outputs == v->output_size &&
        pd.vertex_unknown.flat_shading_control == cs::VDMVertex::k0);
  CHECK(pd.ppp.has_output_select && pd.ppp.output_select.point_size && pd.ppp.has_varying_counts_32 && pd.ppp.varying_counts_32.smooth == 8 &&
        pd.ppp.has_output_size && pd.ppp.output_size == 13 && pd.ppp.has_fragment_control && pd.ppp.has_cull);
  CHECK(pd.samplers.size() == kAgxSamplerBytes && pd.textures.size() == kAgxDescriptorBytes && pd.fragment_layout == &variant->layout);

  // Refusals of resolve: too few samplers or textures, a foreign variant, a missing layer count.
  AgxDrawBindings few = b;
  few.fragment_samplers = ConstByteView();
  CHECK(agx_resolve_draw(d.pipeline, *variant, few, &resolved) == Status::Invalid);
  few = b;
  few.fragment_textures = ConstByteView(d.textures.data(), 5);
  CHECK(agx_resolve_draw(d.pipeline, *variant, few, &resolved) == Status::Invalid);
  few = b;
  few.fragment.layer_counts = ArrayView<const uint32_t>();
  CHECK(agx_resolve_draw(d.pipeline, *variant, few, &resolved) == Status::Invalid);
  AgxFragmentVariant stranger = *variant;
  CHECK(agx_resolve_draw(d.pipeline, stranger, b, &resolved) == Status::Invalid);
  few = b;
  few.attributes = ArrayView<const AgxVertexBufferBinding>(d.attributes, 1);
  CHECK(agx_resolve_draw(d.pipeline, *variant, few, &resolved) == Status::Invalid);
  CHECK(agx_resolve_draw(d.pipeline, *variant, b, &resolved) == Status::Ok);

  // The pass.
  AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
  CHECK(pass.begin(setup) == Status::Ok && pass.draw(resolved.draw) == Status::Ok);
  ByteBuffer cmdbuf(rig.arena);
  CHECK(pass.finish(cmdbuf) == Status::Ok);
  const AgxPassInfo& info = pass.info();
  Reader reader;
  reader.a = &d.general;
  reader.b = &d.usc;
  std::vector<AgxStreamBlock> blocks;
  CHECK(agx_walk_stream(reader, AgxDataMaster::Vdm, info.stream, AgxWalkLimits(), [&](const AgxStreamBlock& blk) {
          blocks.push_back(blk);
          return true;
        }) == Status::Ok);
  CHECK(blocks.size() == 6);
  if (blocks.size() == 6) {
    const AgxStreamBlock& state = blocks[2];
    CHECK(state.kind == AgxBlockKind::VdmState && state.state.output_count == 13 &&
          state.state.vertex_unknown.flat_shading_control == cs::VDMVertex::k0);
    const UscSummary vb = walk_usc(view_of(d.general, d.usc, client.plan().usc_base + state.state.pipeline, 256));
    CHECK(vb.code == d.pipeline.vertex_code().usc_offset && vb.spill_bucket == 0 && !vb.uniform_addresses.empty());
    if (!vb.uniform_addresses.empty()) {
      const ConstByteView u = view_of(d.general, d.usc, vb.uniform_addresses[0], resolved.vertex_uniforms.size());
      CHECK(u.size() == resolved.vertex_uniforms.size() && memcmp(u.data(), resolved.vertex_uniforms.view().data(), u.size()) == 0);
    }
    AgxPppState s;
    CHECK(agx_ppp_read(view_of(d.general, d.usc, blocks[3].target, blocks[3].ppp_words * 4), &s) == Status::Ok);
    CHECK(s.has_output_select && s.output_select.varyings && s.output_select.point_size && s.has_varying_counts_32 &&
          s.varying_counts_32.smooth == 8 && s.has_output_size && s.output_size == 13 && s.has_fragment_shader &&
          s.fragment_shader_0.cf_binding_count == v->link.binding_count);
    const UscSummary fb = walk_usc(view_of(d.general, d.usc, client.plan().usc_base + s.fragment_shader_1.pipeline, 256));
    CHECK(fb.code == variant->code.usc_offset && fb.sampler_count == 1);
    const ConstByteView table = view_of(d.general, d.usc, client.plan().usc_base + s.fragment_shader_2.cf_bindings, v->cf_bytes);
    CHECK(table.size() == v->cf_bytes && memcmp(table.data(), v->cf_table, v->cf_bytes) == 0);
    CHECK(blocks[4].kind == AgxBlockKind::IndexList && blocks[5].kind == AgxBlockKind::Terminate);
  }
  {
    FirmwareThread firmware(rig);
    CHECK(client.submit(cmdbuf.view()) == Status::Ok);
  }
  // A variant linked for other formats does not fit this pass's tilebuffer.
  AgxPassFormats other = agx_pass_formats(setup);
  other.formats[0] = agx_format("R16G16B16A16_FLOAT");
  const AgxFragmentVariant* wrong = nullptr;
  CHECK(d.pipeline.variant(other, &wrong, &message) == Status::Ok && wrong != variant);
  AgxResolvedDraw mismatched(rig.arena);
  CHECK(agx_resolve_draw(d.pipeline, *wrong, b, &mismatched) == Status::Ok);
  d.general.reset();
  d.usc.reset();
  AgxPassEncoder refused(rig.arena, client, d.general, d.usc);
  CHECK(refused.begin(setup) == Status::Ok && refused.draw(mismatched.draw) == Status::Invalid);
}

void test_spilling_variant(Rig& rig, AgxClient& client, const Programs& progs) {
  // Eight 4x targets: the last spills, so the variant adds the read-back sampler after the program's one.
  DrawRig d(rig, client);
  CHECK(prepare(d, progs, true));
  AgxPassFormats f;
  f.samples = 4;
  for (const AgxFormatInfo*& x : f.formats) x = agx_format("R8G8B8A8_UNORM");
  const AgxFragmentVariant* variant = nullptr;
  const char* message = nullptr;
  CHECK(d.pipeline.variant(f, &variant, &message) == Status::Ok && variant && variant->link.txf_sampler_state == 1);
  if (!variant) return;
  AgxResolvedDraw resolved(rig.arena);
  CHECK(agx_resolve_draw(d.pipeline, *variant, bindings_of(d), &resolved) == Status::Ok);
  uint8_t txf[kAgxSamplerBytes];
  CHECK(agx_txf_sampler(ByteView(txf, sizeof(txf))) == Status::Ok);
  CHECK(resolved.draw.samplers.size() == 2 * kAgxSamplerBytes && memcmp(resolved.draw.samplers.data(), d.samplers.data(), kAgxSamplerBytes) == 0 &&
        memcmp(resolved.draw.samplers.data() + kAgxSamplerBytes, txf, kAgxSamplerBytes) == 0);
}

void test_helper_runtime(Rig& rig, AgxClient& client, const Programs& progs) {
  const uint32_t buffers = client.live_buffers();
  AgxCodeHeap heap(rig.arena, client);
  {
    AgxHelperRuntime helper(rig.arena, client, heap, 4);
    AgxHelperProgram fields;
    CHECK(helper.fields(AgxScratchStage::Vertex, &fields) == Status::Invalid && helper.prepare(AgxScratchStage::Vertex, 0) == Status::Invalid);
    CHECK(helper.prepare(AgxScratchStage::Vertex, 40) == Status::Ok && helper.helper().valid() && helper.dwords(AgxScratchStage::Vertex) >= 40);
    const AgxScratchLayout& layout = helper.layout(AgxScratchStage::Vertex);
    CHECK(layout.subgroups == 4 && layout.bucket == agx_spill_size_bucket(40) && helper.header(AgxScratchStage::Vertex) % layout.alignment == 0);
    CHECK(helper.fields(AgxScratchStage::Vertex, &fields) == Status::Ok && fields.binary == (helper.helper().usc_offset | 1u) &&
          fields.data == helper.header(AgxScratchStage::Vertex) && fields.cfg == 0);
    CHECK(helper.fields(AgxScratchStage::Fragment, &fields) == Status::Invalid);
    // The header as the helper finds it: every existing core's record names its block list, the counters are zero.
    const AgxParamsGlobal& p = client.params();
    uint32_t stride = 1;
    while (stride < p.num_cores_per_cluster) stride <<= 1;
    uint32_t cores = 0;
    for (uint32_t c = 0; c < p.num_clusters_total; ++c) {
      for (uint32_t core = 0; core < p.num_cores_per_cluster; ++core) {
        if (!((p.core_masks[c] >> core) & 1)) continue;
        AgxScratchCoreState state;
        const uint32_t id = c * stride + core;
        CHECK(helper.core_state(AgxScratchStage::Vertex, id, &state) == Status::Ok);
        CHECK(state.block_list >= helper.header(AgxScratchStage::Vertex) + layout.lists_offset && state.current == 0 && state.failures == 0);
        ++cores;
      }
    }
    CHECK(cores == layout.cores);
    AgxScratchCoreState state;
    CHECK(helper.core_state(AgxScratchStage::Vertex, kAgxScratchCores, &state) == Status::Range);
    // Less is served by what is there; more replaces it, the old memory retired.
    const uint64_t header = helper.header(AgxScratchStage::Vertex);
    CHECK(helper.prepare(AgxScratchStage::Vertex, 8) == Status::Ok && helper.header(AgxScratchStage::Vertex) == header && helper.retired() == 0);
    CHECK(helper.prepare(AgxScratchStage::Vertex, 900) == Status::Ok && helper.retired() == 1 && helper.dwords(AgxScratchStage::Vertex) >= 900);
    CHECK(helper.prepare(AgxScratchStage::Fragment, 16) == Status::Ok && heap.program_count() == 1);
    // Too much for four blocks of the largest size.
    CHECK(helper.prepare(AgxScratchStage::Fragment, 4 * (8u << 12) + 1) == Status::Range && helper.dwords(AgxScratchStage::Fragment) >= 16);

    // A pass whose draw needs scratch in both stages: the command names both helpers, VERTEX_SCRATCH is set, the Registers records carry
    // the Spill size.
    DrawRig d(rig, client);
    CHECK(prepare(d, progs));
    AgxPassSetup setup = one_target(d);
    const AgxFragmentVariant* variant = nullptr;
    const char* message = nullptr;
    CHECK(d.pipeline.variant(agx_pass_formats(setup), &variant, &message) == Status::Ok);
    if (variant == nullptr) return;
    AgxResolvedDraw resolved(rig.arena);
    AgxDrawBindings b = bindings_of(d);
    b.vertex_scratch_dwords = 1000;
    b.fragment_scratch_dwords = 24;
    CHECK(agx_resolve_draw(d.pipeline, *variant, b, &resolved) == Status::Ok);
    {
      // Without a helper the draw is refused.
      AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
      CHECK(pass.begin(setup) == Status::Ok && pass.draw(resolved.draw) == Status::Invalid);
    }
    d.general.reset();
    d.usc.reset();
    setup.helper = &helper;
    AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
    CHECK(pass.begin(setup) == Status::Ok && pass.draw(resolved.draw) == Status::Ok);
    ByteBuffer cmdbuf(rig.arena);
    // 1000 dwords fit the vertex memory planned for 900 (two blocks of 512); the fragment stage grows from 16 to 24.
    CHECK(pass.finish(cmdbuf) == Status::Ok && helper.dwords(AgxScratchStage::Vertex) >= 1000 && helper.retired() == 2);
    const AgxRenderCommand c = agx_decode_render_command(cmdbuf.view().subview(8));
    AgxHelperProgram vf, ff;
    CHECK(helper.fields(AgxScratchStage::Vertex, &vf) == Status::Ok && helper.fields(AgxScratchStage::Fragment, &ff) == Status::Ok);
    CHECK(c.vertex_helper.binary == vf.binary && c.vertex_helper.data == vf.data && c.fragment_helper.binary == ff.binary &&
          c.fragment_helper.data == ff.data && vf.data != ff.data && (c.flags & tiling::kFlagVertexScratch) != 0);
    AgxTileInfo tiles;
    CHECK(agx_validate_render_command(c, client.params().num_clusters_total, client.chip_class() == ChipClass::G14X, &tiles) == Status::Ok);
    Reader reader;
    reader.a = &d.general;
    reader.b = &d.usc;
    std::vector<AgxStreamBlock> blocks;
    CHECK(agx_walk_stream(reader, AgxDataMaster::Vdm, pass.info().stream, AgxWalkLimits(), [&](const AgxStreamBlock& blk) {
            blocks.push_back(blk);
            return true;
          }) == Status::Ok && blocks.size() == 6);
    if (blocks.size() == 6) {
      const UscSummary vb = walk_usc(view_of(d.general, d.usc, client.plan().usc_base + blocks[2].state.pipeline, 256));
      CHECK(vb.spill_bucket == agx_spill_size_bucket(1000));
      AgxPppState s;
      CHECK(agx_ppp_read(view_of(d.general, d.usc, blocks[3].target, blocks[3].ppp_words * 4), &s) == Status::Ok);
      const UscSummary fb = walk_usc(view_of(d.general, d.usc, client.plan().usc_base + s.fragment_shader_1.pipeline, 256));
      CHECK(fb.spill_bucket == agx_spill_size_bucket(24));
    }
    {
      FirmwareThread firmware(rig);
      CHECK(client.submit(cmdbuf.view()) == Status::Ok);
    }
    helper.release();
    CHECK(heap.program_count() == 0 && helper.retired() == 0);
  }
  // Out of memory at every allocation of prepare: the stage keeps nothing it did not have.
  for (uint32_t n = 0;; ++n) {
    AgxHelperRuntime helper(rig.arena, client, heap, 2);
    rig.arena.fail_after(n);
    const Status status = helper.prepare(AgxScratchStage::Fragment, 64);
    rig.arena.clear_failures();
    AgxHelperProgram fields;
    if (status == Status::Ok) {
      CHECK(helper.fields(AgxScratchStage::Fragment, &fields) == Status::Ok);
      break;
    }
    CHECK(status == Status::OutOfMemory && helper.fields(AgxScratchStage::Fragment, &fields) == Status::Invalid);
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
  heap.release_all();
  CHECK(client.live_buffers() == buffers);
}

void test_occlusion(Rig& rig, AgxClient& client, const Programs& progs) {
  AgxOcclusionPool pool(client);
  CHECK(pool.create(0) == Status::Invalid && pool.create(kAgxMaxOcclusionCounters + 1) == Status::Invalid);
  CHECK(pool.create(16) == Status::Ok && pool.count() == 16 && pool.address() % 8 == 0 && pool.create(4) == Status::Invalid);
  uint64_t value = 1;
  CHECK(pool.read(15, &value) == Status::Ok && value == 0 && pool.read(16, &value) == Status::Range);
  // What the hardware would add, then a reset of part of the pool.
  for (uint32_t i = 0; i < 16; ++i) {
    uint8_t bytes[8];
    const uint64_t v = 1000 + i;
    memcpy(bytes, &v, 8);
    CHECK(agx_gem_write(*pool.buffer().gem, uint64_t{i} * 8, ConstByteView(bytes, 8)) == Status::Ok);
  }
  CHECK(pool.reset(4, 8) == Status::Ok && pool.reset(10, 7) == Status::Range && pool.reset(17, 0) == Status::Range && pool.reset(16, 0) == Status::Ok);
  CHECK(pool.read(3, &value) == Status::Ok && value == 1003 && pool.read(4, &value) == Status::Ok && value == 0 &&
        pool.read(11, &value) == Status::Ok && value == 0 && pool.read(12, &value) == Status::Ok && value == 1012);

  // A counting draw names counter 3: the command points at the pool.
  DrawRig d(rig, client);
  CHECK(prepare(d, progs));
  AgxPassSetup setup = one_target(d);
  const AgxFragmentVariant* variant = nullptr;
  const char* message = nullptr;
  CHECK(d.pipeline.variant(agx_pass_formats(setup), &variant, &message) == Status::Ok);
  if (variant == nullptr) return;
  AgxDrawBindings b = bindings_of(d);
  b.raster.visibility = cs::VisibilityMode::kCounting;
  b.raster.occlusion_index = 3;
  AgxResolvedDraw resolved(rig.arena);
  CHECK(agx_resolve_draw(d.pipeline, *variant, b, &resolved) == Status::Ok && resolved.draw.ppp.occlusion_query.index == 3);
  {
    AgxPassEncoder pass(rig.arena, client, d.general, d.usc);   // no counters in the pass
    CHECK(pass.begin(setup) == Status::Ok && pass.draw(resolved.draw) == Status::Invalid);
  }
  AgxPassSetup misaligned = setup;
  misaligned.occlusion_counters = pool.address() + 4;
  misaligned.occlusion_count = 16;
  {
    AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
    CHECK(pass.begin(misaligned) == Status::Invalid);
  }
  AgxPassSetup no_count = setup;
  no_count.occlusion_counters = pool.address();
  {
    AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
    CHECK(pass.begin(no_count) == Status::Invalid);
  }
  setup.occlusion_counters = pool.address();
  setup.occlusion_count = pool.count();
  d.general.reset();
  d.usc.reset();
  AgxPassEncoder pass(rig.arena, client, d.general, d.usc);
  CHECK(pass.begin(setup) == Status::Ok && pass.draw(resolved.draw) == Status::Ok);
  // An index past the pool.
  b.raster.occlusion_index = 16;
  AgxResolvedDraw past(rig.arena);
  CHECK(agx_resolve_draw(d.pipeline, *variant, b, &past) == Status::Ok);
  {
    AgxArena g(rig.arena, client, AgxHeapKind::General), u(rig.arena, client, AgxHeapKind::Usc);
    AgxPassEncoder other(rig.arena, client, g, u);
    CHECK(other.begin(setup) == Status::Ok && other.draw(past.draw) == Status::Invalid);
  }
  ByteBuffer cmdbuf(rig.arena);
  CHECK(pass.finish(cmdbuf) == Status::Ok);
  const AgxRenderCommand c = agx_decode_render_command(cmdbuf.view().subview(8));
  CHECK(c.isp_oclqry_base == pool.address() && (c.flags & tiling::kFlagVertexScratch) == 0 && c.vertex_helper.binary == 0);
  {
    FirmwareThread firmware(rig);
    CHECK(client.submit(cmdbuf.view()) == Status::Ok);
  }
  pool.release();
  CHECK(pool.count() == 0 && pool.read(0, &value) == Status::Range);
}

void run(const Combo& combo, const Programs& progs) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    std::unique_ptr<AgxClient> client(new AgxClient(rig.arena, rig.device));
    CHECK(client->open() == Status::Ok);
    test_code_heap(rig, *client);
    test_pipeline(rig, *client, progs);
    test_resolve_and_pass(rig, *client, progs);
    test_spilling_variant(rig, *client, progs);
    test_helper_runtime(rig, *client, progs);
    test_occlusion(rig, *client, progs);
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
  drivertest::DmaArena arena;
  test_link_vertex(arena);
  test_link_fragment(arena);
  test_epilog_targets();
  test_varyings(arena);
  test_uniforms(arena);
  {
    Programs progs(arena);
    CHECK(compile(arena, kVertexText, gpu::ShaderBackendStage::Vertex, progs.vs) &&
          compile(arena, kFragmentText, gpu::ShaderBackendStage::Fragment, progs.fs) &&
          compile(arena, kFragmentAllText, gpu::ShaderBackendStage::Fragment, progs.fs_all, 8));
    for (const Combo& combo : kCombos) run(combo, progs);
  }
  if (g_failed) {
    printf("AgxLinkerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxLinkerTest: all passed\n");
  return 0;
}
