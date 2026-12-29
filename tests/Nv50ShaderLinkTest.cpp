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

// Host test of the NV50 program linkage (Nv50ShaderLink, docs/Hardware/Nvidia/NV50Tesla.md 11.2): metadata built by hand checked slot by
// slot (position, inputs in v[] order with their constants, the point size, the semantic words, the built-in attributes); real vertex /
// fragment pairs compiled by the ShaderIsa unit's NV50 backend for G80, G84, GT200 and GT215, where every input the fragment program reads
// must find the o[] word the vertex program writes for the same semantic; the method stream decoded from its headers (10.4) and compared
// with the linked state; and the failure paths (stages, counts, places, overlaps, flat order, o[] words above the map's range, too many
// slots, the front-face input, nesting, a missing PSIZE, a full pushbuffer at every size: nothing written).
#include <stdint.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ShaderLink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"

using namespace hardware::nv_nv50;
namespace gpu = hardware::gpu;
namespace nv_isa = hardware::nv_isa;
namespace d3 = hardware::nv_nv50::mthd_d3;
namespace tw = hardware::nv_isa::target;
using S = Nv50GfxStatus;
using gcn::TgsiSemantic;

namespace {

drivertest::DmaArena g_arena{64ull << 20};

// The 3D-class methods of a pushbuffer, decoded from the increasing and non-increasing headers of 10.4 (the last value of each method).
struct Methods {
  std::map<uint32_t, uint32_t> value;
  std::vector<uint32_t> order;
  bool bad = false;
  explicit Methods(ArrayView<const uint32_t> words) {
    for (uint64_t i = 0; i < words.size();) {
      const uint32_t h = words[i++];
      const bool ni = (h & 0xe0000000u) == 0x40000000u;
      if ((h & 0xe0000000u) != 0 && !ni) {
        bad = true;
        return;
      }
      const uint32_t count = (h >> 18) & 0x7ff, subc = (h >> 13) & 7, method = h & 0x1ffc;
      if (subc != kNv50Subc3d || count == 0 || words.size() - i < count) {
        bad = true;
        return;
      }
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t m = ni ? method : method + 4 * k;
        value[m] = words[i++];
        order.push_back(m);
      }
    }
  }
  bool has(uint32_t m) const { return value.count(m) != 0; }
  uint32_t get(uint32_t m) const { return has(m) ? value.at(m) : 0xdeadbeefu; }
};

struct Push {
  std::vector<uint32_t> words;
  Nv50PushBuffer push;
  explicit Push(uint32_t size = 4096) : words(size, 0), push(ArrayView<uint32_t>(words.data(), words.size())) {}
};

Nv50GfxClasses classes_for(uint16_t chipset) { return nv50_gfx_classes(nv50test::chip(chipset)); }

gpu::ShaderLink link(TgsiSemantic s, uint8_t index, uint16_t location, bool flat = false) {
  gpu::ShaderLink l;
  l.semantic = s;
  l.semantic_index = index;
  l.flat = flat;
  l.location = location;
  return l;
}

// A vertex program: position at o[8], GENERIC[0] at o[0], GENERIC[3] at o[12], COLOR[0] at o[4], PSIZE at o[16]; 17 o[] words; attributes
// 0 and 2; VERTEXID read.
gpu::ShaderMetadata hand_vertex() {
  gpu::ShaderMetadata m;
  m.stage = gpu::ShaderBackendStage::Vertex;
  m.vector_registers = 9;
  m.output_count = 6;
  m.outputs[0] = link(TgsiSemantic::Generic, 0, 0);
  m.outputs[1] = link(TgsiSemantic::Color, 0, 16);
  m.outputs[2] = link(TgsiSemantic::Position, 0, 32);
  m.outputs[3] = link(TgsiSemantic::Generic, 3, 48);
  m.outputs[4] = link(TgsiSemantic::PointSize, 0, 64);
  m.outputs[5] = link(TgsiSemantic::Generic, 7, gpu::ShaderLink::kNoLocation);   // declared, never written
  m.target[tw::kNv50AttrEnable0] = 0x0f0f;
  m.target[tw::kNv50SystemValues] = 1;
  m.target[tw::kNv50Results] = 17;
  m.target[tw::kNv50Flags] = 2u << 8;
  return m;
}

// A fragment program reading position x, y, w (three v[] words), then GENERIC[3] (v[3]), COLOR[0] (v[7]) interpolated, GENERIC[5] flat
// (v[11], no vertex output); multiple colour results, kill.
gpu::ShaderMetadata hand_fragment() {
  gpu::ShaderMetadata m;
  m.stage = gpu::ShaderBackendStage::Fragment;
  m.vector_registers = 6;
  m.input_count = 4;
  m.inputs[0] = link(TgsiSemantic::Color, 0, 28);
  m.inputs[1] = link(TgsiSemantic::Position, 0, gpu::ShaderLink::kNoLocation);
  m.inputs[2] = link(TgsiSemantic::Generic, 5, 44, true);
  m.inputs[3] = link(TgsiSemantic::Generic, 3, 12);
  m.target[tw::kNv50PositionMask] = 0xb;
  m.target[tw::kNv50Interpolants] = 12u | (8u << 16);
  m.target[tw::kNv50Results] = 8;
  m.target[tw::kNv50Flags] = nv_isa::kNv50FlagMultipleResults | nv_isa::kNv50FlagKill | (1u << 8);
  m.target[tw::kNv50CodeTargets] = 3;
  return m;
}

void hand_linkage() {
  Nv50LinkOptions options;
  options.vp_offset = 0x40;
  options.fp_offset = 0x200;
  options.point_size_per_vertex = true;
  Nv50LinkedPrograms l;
  CHECK(nv50_link_programs(hand_vertex(), hand_fragment(), options, &l) == S::Ok);
  // Position from o[8 .. 11], then GENERIC[3] o[12 ..], COLOR[0] o[4 ..], GENERIC[5] the constants, PSIZE o[16].
  const uint8_t expected[] = {8, 9, 10, 11, 12, 13, 14, 15, 4, 5, 6, 7, 0x40, 0x40, 0x40, 0x41, 16};
  CHECK(l.vp.map_size == sizeof(expected));
  for (uint32_t i = 0; i < sizeof(expected); ++i) CHECK(l.vp.result_map[i] == expected[i]);
  for (uint32_t i = sizeof(expected); i < kNv50MapSlots; ++i) CHECK(l.vp.result_map[i] == 0);
  CHECK(l.vp.offset == 0x40 && l.vp.temps == 9 && l.vp.results == 17 && l.vp.attr_enable[0] == 0x0f0f && l.vp.attr_enable[1] == 0);
  CHECK(l.builtin_attr_en == ((1u << 0) | (1u << 12)));
  CHECK(l.semantic_ptsz == (1u | (16u << 4)));
  CHECK(l.semantic_color == (4u | (4u << 8)) && l.semantic_clip == 4u);
  CHECK(l.constant_inputs == (1u << 2));
  CHECK(l.fp.offset == 0x200 && l.fp.temps == 6 && l.fp.results == 8 && l.fp.multiple_results && !l.fp.exports_z && l.fp.uses_kill);
  CHECK(l.fp.interp_count == 12 && l.fp.interp_offset == 4 && l.fp.interp_nonflat == 8 && l.fp.position_mask == 0xb);
  CHECK(!l.relocate_vp && l.relocate_fp);

  // Without per-vertex point size the map ends with the inputs.
  options.point_size_per_vertex = false;
  CHECK(nv50_link_programs(hand_vertex(), hand_fragment(), options, &l) == S::Ok);
  CHECK(l.vp.map_size == 16 && l.semantic_ptsz == 0 && l.vp.result_map[16] == 0);

  // The stream.
  Push p;
  CHECK(nv50_emit_linked_programs(p.push, classes_for(0xa0), l) == S::Ok);
  Methods m(p.push.words());
  CHECK(!m.bad);
  CHECK(m.get(d3::VP_ATTR_EN) == 0x0f0f && m.get(d3::VP_ATTR_EN + 4) == 0);
  CHECK(m.get(d3::VP_REG_ALLOC_RESULT) == 17 && m.get(d3::VP_RESULT_MAP_SIZE) == 16 && m.get(d3::VP_REG_ALLOC_TEMP) == 9);
  CHECK(m.get(d3::VP_RESULT_MAP) == 0x0b0a0908u && m.get(d3::VP_RESULT_MAP + 4) == 0x0f0e0d0cu && m.get(d3::VP_RESULT_MAP + 8) == 0x07060504u &&
        m.get(d3::VP_RESULT_MAP + 12) == 0x41404040u && !m.has(d3::VP_RESULT_MAP + 16));
  CHECK(m.get(d3::VP_START_ID) == 0x40 && m.get(d3::GP_ENABLE) == 0);
  CHECK(m.get(d3::FP_REG_ALLOC_TEMP) == 6 && m.get(d3::FP_RESULT_COUNT) == 8 && m.get(d3::FP_CONTROL) == (1u | (1u << 20)));
  CHECK(m.get(d3::FP_INTERPOLANT_CTRL) == (12u | (4u << 8) | (8u << 16) | (0xbu << 24)) && m.get(d3::FP_START_ID) == 0x200);
  CHECK(!m.has(d3::FP_MULTISAMPLE));   // GT200 has no FP_MULTISAMPLE
  CHECK(m.get(d3::VP_GP_BUILTIN_ATTR_EN) == 0x1001 && m.get(d3::SEMANTIC_PRIM_ID) == 0 && m.get(d3::GP_VIEWPORT_ID_ENABLE) == 0);
  CHECK(m.get(d3::SEMANTIC_COLOR) == 0x404 && m.get(d3::SEMANTIC_CLIP) == 4 && m.get(d3::SEMANTIC_LAYER) == 0 && m.get(d3::SEMANTIC_PTSZ) == 0);
  CHECK(m.get(d3::SEMANTIC_VIEWPORT) == 0 && m.get(d3::LAYER) == 0);
  // The start ids come after the state of their program.
  uint64_t vp_start = 0, vp_map = 0;
  for (uint64_t i = 0; i < m.order.size(); ++i) {
    if (m.order[i] == d3::VP_START_ID) vp_start = i;
    if (m.order[i] == d3::VP_RESULT_MAP) vp_map = i;
  }
  CHECK(vp_start > vp_map);

  // On GT215 FP_MULTISAMPLE is written.
  options.multisample = 2;
  CHECK(nv50_link_programs(hand_vertex(), hand_fragment(), options, &l) == S::Ok);
  Push q;
  CHECK(nv50_emit_linked_programs(q.push, classes_for(0xa3), l) == S::Ok);
  Methods mq(q.push.words());
  CHECK(!mq.bad && mq.get(d3::FP_MULTISAMPLE) == 2);
  // ... and refused before it, with nothing written.
  Push r;
  CHECK(nv50_emit_linked_programs(r.push, classes_for(0x50), l) == S::Unsupported && r.push.size() == 0);

  // A vertex program with no attribute and no built-in input still enables attribute 0; without a position output the position slots
  // read (0, 0, 0, 1); INSTANCEID alone.
  gpu::ShaderMetadata v = hand_vertex();
  v.target[tw::kNv50AttrEnable0] = 0;
  v.target[tw::kNv50SystemValues] = 0;
  v.outputs[2].location = gpu::ShaderLink::kNoLocation;
  options = Nv50LinkOptions{};
  CHECK(nv50_link_programs(v, hand_fragment(), options, &l) == S::Ok);
  CHECK(l.vp.attr_enable[0] == 0xf && l.builtin_attr_en == 0);
  CHECK(l.vp.result_map[0] == 0x40 && l.vp.result_map[1] == 0x40 && l.vp.result_map[2] == 0x40 && l.vp.result_map[3] == 0x41);
  v.target[tw::kNv50SystemValues] = 2;
  CHECK(nv50_link_programs(v, hand_fragment(), options, &l) == S::Ok);
  CHECK(l.vp.attr_enable[0] == 0 && l.builtin_attr_en == (1u << 4));
  // A program without outputs still allocates one o[] word.
  v = hand_vertex();
  v.output_count = 0;
  v.target[tw::kNv50Results] = 0;
  CHECK(nv50_link_programs(v, hand_fragment(), options, &l) == S::Ok);
  CHECK(l.vp.results == 1 && l.constant_inputs == ((1u << 0) | (1u << 2) | (1u << 3)));
}

void refusals() {
  const Nv50LinkOptions options;
  Nv50LinkedPrograms l;
  l.vp.temps = 77;   // a marker: every refusal leaves `out` alone
  auto refused = [&](const gpu::ShaderMetadata& v, const gpu::ShaderMetadata& f, const Nv50LinkOptions& o, S want) {
    const S got = nv50_link_programs(v, f, o, &l);
    CHECK(got == want);
    CHECK(l.vp.temps == 77);
  };
  gpu::ShaderMetadata v = hand_vertex(), f = hand_fragment();
  // Stages.
  refused(f, f, options, S::BadArgument);
  refused(v, v, options, S::BadArgument);
  // Vertex metadata outside its fields.
  v.target[tw::kNv50SystemValues] = 4;
  refused(v, f, options, S::BadArgument);
  v = hand_vertex();
  v.vector_registers = 0;
  refused(v, f, options, S::BadArgument);
  v.vector_registers = 129;
  refused(v, f, options, S::BadArgument);
  v = hand_vertex();
  v.target[tw::kNv50Results] = 129;
  refused(v, f, options, S::BadArgument);
  v = hand_vertex();
  v.target[tw::kNv50Flags] = 1u << 16;
  refused(v, f, options, S::BadArgument);
  v = hand_vertex();
  v.output_count = gpu::ShaderMetadata::kMaxOutputs + 1;
  refused(v, f, options, S::BadArgument);
  // An output outside the o[] words the program allocates, or not on a vec4 boundary.
  v = hand_vertex();
  v.target[tw::kNv50Results] = 15;   // GENERIC[3] at o[12 .. 15] does not fit
  refused(v, f, options, S::BadArgument);
  v = hand_vertex();
  v.outputs[3].location = 50;
  refused(v, f, options, S::BadArgument);
  // An o[] word above 0x3f cannot be named by a map byte.
  v = hand_vertex();
  v.target[tw::kNv50Results] = 128;
  v.outputs[3].location = 4 * 64;
  refused(v, f, options, S::Unsupported);
  v.outputs[3].location = 4 * 60;   // o[60 .. 63]: the last vec4 that fits
  CHECK(nv50_link_programs(v, f, options, &l) == S::Ok);
  CHECK(l.vp.result_map[4] == 60 && l.vp.result_map[7] == 63);
  l.vp.temps = 77;
  // Nesting deeper than the stack.
  v = hand_vertex();
  v.target[tw::kNv50Flags] = 65u << 8;
  refused(v, f, options, S::Unsupported);
  v = hand_vertex();
  f.target[tw::kNv50Flags] = 65u << 8;
  refused(v, f, options, S::Unsupported);
  f.target[tw::kNv50Flags] = 64u << 8;
  CHECK(nv50_link_programs(v, f, options, &l) == S::Ok);
  l.vp.temps = 77;
  // Fragment metadata outside its fields.
  f = hand_fragment();
  f.target[tw::kNv50PositionMask] = 0x3;   // w is always read
  refused(v, f, options, S::BadArgument);
  f.target[tw::kNv50PositionMask] = 0x18;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.target[tw::kNv50Interpolants] = 4u | (8u << 16);   // more non-flat than interpolated
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.target[tw::kNv50Results] = 0;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.target[tw::kNv50Interpolants] = 126u;   // 3 position words + 126 > 128
  refused(v, f, options, S::BadArgument);
  // Inputs: overlapping, outside COUNT, on the wrong side of COUNT_NONFLAT, inside the position words, misaligned.
  f = hand_fragment();
  f.inputs[3].location = 28;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.target[tw::kNv50Interpolants] = 8u | (8u << 16);
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.inputs[2].flat = false;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.inputs[0].flat = true;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.inputs[3].location = 8;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.inputs[3].location = 13;
  refused(v, f, options, S::BadArgument);
  f = hand_fragment();
  f.inputs[3].semantic = TgsiSemantic::Instance;
  refused(v, f, options, S::BadArgument);
  // The front-face input.
  f = hand_fragment();
  f.inputs[3].semantic = TgsiSemantic::Face;
  refused(v, f, options, S::Unsupported);
  // Too many slots: 4 position slots + 64 input words fill the map; one more (the point size) does not fit.
  f = hand_fragment();
  f.input_count = 0;
  f.target[tw::kNv50Interpolants] = 64u | (64u << 16);
  CHECK(nv50_link_programs(v, f, options, &l) == S::Ok);
  CHECK(l.vp.map_size == 68);
  l.vp.temps = 77;
  Nv50LinkOptions sized;
  sized.point_size_per_vertex = true;
  refused(v, f, sized, S::Unsupported);
  f.target[tw::kNv50Interpolants] = 68u | (68u << 16);
  refused(v, f, options, S::Unsupported);
  // Per-vertex point size without a PSIZE output.
  f = hand_fragment();
  v = hand_vertex();
  v.outputs[4].semantic = TgsiSemantic::Generic;
  refused(v, f, sized, S::BadArgument);
  // The emission refuses state that did not come from the linker.
  Push p;
  Nv50LinkedPrograms empty;
  CHECK(nv50_emit_linked_programs(p.push, classes_for(0x50), empty) == S::BadArgument && p.push.size() == 0);
}

// A full pushbuffer at every size: Overflow and nothing written, until it fits.
void overflow() {
  Nv50LinkedPrograms l;
  CHECK(nv50_link_programs(hand_vertex(), hand_fragment(), Nv50LinkOptions{}, &l) == S::Ok);
  Push full;
  CHECK(nv50_emit_linked_programs(full.push, classes_for(0x84), l) == S::Ok);
  const uint32_t needed = full.push.size();
  for (uint32_t size = 0; size < needed; ++size) {
    std::vector<uint32_t> words(size + 1, 0);
    Nv50PushBuffer push(ArrayView<uint32_t>(words.data(), size));
    CHECK(nv50_emit_linked_programs(push, classes_for(0x84), l) == S::Overflow);
    CHECK(push.size() == 0);
  }
  std::vector<uint32_t> words(needed, 0);
  Nv50PushBuffer exact(ArrayView<uint32_t>(words.data(), needed));
  CHECK(nv50_emit_linked_programs(exact, classes_for(0x84), l) == S::Ok && exact.size() == needed);
}

// ---- Real programs from the ShaderIsa backend ----

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL IN[2]\n"
    "DCL OUT[0], GENERIC[4]\n"
    "DCL OUT[1], POSITION\n"
    "DCL OUT[2], COLOR[0]\n"
    "DCL OUT[3], GENERIC[1]\n"
    "DCL OUT[4], PSIZE\n"
    "DCL CONST[0..3]\n"
    "DCL TEMP[0]\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "ADD OUT[1], TEMP[0], CONST[3]\n"
    "MOV OUT[0], IN[1]\n"
    "MOV OUT[2], IN[2]\n"
    "MOV OUT[3], IN[1].wzyx\n"
    "MOV OUT[4], CONST[0].xxxx\n"
    "END\n";

const char* const kFragment =
    "FRAG\n"
    "DCL IN[0], GENERIC[1], CONSTANT\n"
    "DCL IN[1], COLOR[0], LINEAR\n"
    "DCL IN[2], GENERIC[4], PERSPECTIVE\n"
    "DCL IN[3], POSITION\n"
    "DCL IN[4], GENERIC[6], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL TEMP[0]\n"
    "ADD TEMP[0], IN[1], IN[2]\n"
    "ADD TEMP[0], TEMP[0], IN[0]\n"
    "ADD TEMP[0], TEMP[0], IN[4]\n"
    "ADD TEMP[0].x, TEMP[0].xxxx, IN[3].yyyy\n"
    "MOV OUT[0], TEMP[0]\n"
    "END\n";

bool compile(uint32_t chipset, gpu::ShaderBackendStage stage, const char* text, gpu::ShaderBinary& out) {
  nv_isa::Generation g;
  if (!nv_isa::generation_for_chipset(chipset, &g)) return false;
  nv_isa::NvIsaNv50Backend backend(g_arena, g);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  const gpu::ShaderError e = backend.compile(source, gpu::ShaderOptions{}, out);
  if (e != gpu::ShaderError::None) printf("compile %#x: %s (%s, line %u)\n", chipset, gpu::shader_error_name(e), out.message, out.line);
  return e == gpu::ShaderError::None;
}

const gpu::ShaderLink* find(const gpu::ShaderLink* links, uint32_t count, TgsiSemantic s, uint8_t index) {
  for (uint32_t i = 0; i < count; ++i)
    if (links[i].semantic == s && links[i].semantic_index == index) return &links[i];
  return nullptr;
}

void real_programs() {
  for (const uint32_t chipset : {0x50u, 0x84u, 0xa0u, 0xa3u}) {
    gpu::ShaderBinary vb(g_arena), fb(g_arena);
    CHECK(compile(chipset, gpu::ShaderBackendStage::Vertex, kVertex, vb));
    CHECK(compile(chipset, gpu::ShaderBackendStage::Fragment, kFragment, fb));
    const gpu::ShaderMetadata& vm = vb.metadata;
    const gpu::ShaderMetadata& fm = fb.metadata;
    Nv50LinkOptions options;
    options.vp_offset = 0x100;
    options.fp_offset = 0x40;
    options.point_size_per_vertex = true;
    Nv50LinkedPrograms l;
    CHECK(nv50_link_programs(vm, fm, options, &l) == S::Ok);
    // Position slots: the four o[] words of the POSITION output.
    const gpu::ShaderLink* pos = find(vm.outputs, vm.output_count, TgsiSemantic::Position, 0);
    CHECK(pos != nullptr && pos->location != gpu::ShaderLink::kNoLocation);
    if (pos == nullptr) continue;
    for (uint32_t c = 0; c < 4; ++c) CHECK(l.vp.result_map[c] == pos->location / 4 + c);
    // Every fragment input: its slots carry the o[] words of the vertex output with its semantic, or the constants for GENERIC[6].
    const uint32_t position_words = static_cast<uint32_t>(__builtin_popcount(l.fp.position_mask));
    CHECK((l.fp.position_mask & 0xa) == 0xa);   // y read, w always
    uint32_t inputs_seen = 0;
    for (uint32_t i = 0; i < fm.input_count; ++i) {
      const gpu::ShaderLink& in = fm.inputs[i];
      if (in.semantic == TgsiSemantic::Position || in.location == gpu::ShaderLink::kNoLocation) continue;
      ++inputs_seen;
      const uint32_t slot = l.fp.interp_offset + in.location / 4 - position_words;
      const gpu::ShaderLink* out = find(vm.outputs, vm.output_count, in.semantic, in.semantic_index);
      for (uint32_t c = 0; c < 4; ++c) {
        if (in.semantic == TgsiSemantic::Generic && in.semantic_index == 6) {
          CHECK(out == nullptr);
          CHECK(l.vp.result_map[slot + c] == (c == 3 ? kNv50MapOne : kNv50MapZero));
        } else {
          CHECK(out != nullptr);
          if (out != nullptr) CHECK(l.vp.result_map[slot + c] == out->location / 4 + c);
        }
      }
      // The flat input (GENERIC[1]) lies after every interpolated one.
      CHECK(in.flat == (slot - l.fp.interp_offset >= l.fp.interp_nonflat));
    }
    CHECK(inputs_seen == 4);
    CHECK(l.fp.interp_count == 16 && l.fp.interp_nonflat == 12 && l.vp.map_size == 4 + 16 + 1);
    CHECK(l.constant_inputs == (1u << 4));
    const gpu::ShaderLink* psize = find(vm.outputs, vm.output_count, TgsiSemantic::PointSize, 0);
    CHECK(psize != nullptr && l.vp.result_map[20] == psize->location / 4 && l.semantic_ptsz == (1u | (20u << 4)));
    CHECK(l.vp.attr_enable[0] == 0xfff && l.vp.attr_enable[1] == 0 && l.builtin_attr_en == 0);
    CHECK(l.vp.temps == vm.vector_registers && l.fp.temps == fm.vector_registers && l.vp.results == vm.target[tw::kNv50Results]);
    CHECK(l.fp.results == fm.target[tw::kNv50Results] && !l.fp.exports_z && !l.fp.uses_kill && !l.fp.multiple_results);
    // The stream on that chip.
    Push p;
    CHECK(nv50_emit_linked_programs(p.push, classes_for(static_cast<uint16_t>(chipset)), l) == S::Ok);
    Methods m(p.push.words());
    CHECK(!m.bad && m.get(d3::VP_RESULT_MAP_SIZE) == 21 && m.get(d3::VP_START_ID) == 0x100 && m.get(d3::FP_START_ID) == 0x40);
    CHECK(m.get(d3::VP_RESULT_MAP + 20) == l.vp.result_map[20]);
    CHECK(m.get(d3::SEMANTIC_PTSZ) == l.semantic_ptsz);
  }
  // A fragment program that reads the front face: the backend refuses it already (the linker refuses such metadata too, see refusals()).
  const char* const kFace =
      "FRAG\n"
      "DCL IN[0], FACE, CONSTANT\n"
      "DCL OUT[0], COLOR\n"
      "MOV OUT[0], IN[0].xxxx\n"
      "END\n";
  nv_isa::Generation g;
  CHECK(nv_isa::generation_for_chipset(0x84, &g));
  nv_isa::NvIsaNv50Backend backend(g_arena, g);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(kFace);
  gpu::ShaderBinary fb(g_arena);
  CHECK(backend.compile(source, gpu::ShaderOptions{}, fb) == gpu::ShaderError::Unsupported);
}

}  // namespace

int main() {
  hand_linkage();
  refusals();
  overflow();
  real_programs();
  return nv50test::report("Nv50ShaderLinkTest");
}
