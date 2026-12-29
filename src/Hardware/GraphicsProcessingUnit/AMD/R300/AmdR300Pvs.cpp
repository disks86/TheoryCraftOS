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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Pvs.hpp"

namespace hardware::amd_r300 {

namespace {

constexpr uint32_t kVectorOpCount = 29, kMathOpCount = 29, kMacroOpCount = 2;
constexpr uint32_t kMaxTemporaries = 32, kMaxConstants = 256, kMaxLoops = 16, kClipPlanes = 6;
constexpr uint32_t kVertexCacheSize = 12;

bool is_temporary(PvsSourceType type) { return type == PvsSourceType::Temporary || type == PvsSourceType::AltTemporary; }

bool source_fields_valid(const PvsSource& s) {
  bool ok = static_cast<uint32_t>(s.type) <= 3 && s.index <= 0xFF && s.negate <= 0xF && s.address_select <= 3;
  for (PvsSwizzle c : s.swizzle) ok &= static_cast<uint32_t>(c) <= 5;
  ok &= !is_temporary(s.type) || s.index < kMaxTemporaries;
  return ok;
}

uint32_t source_word(const PvsSource& s) {
  uint32_t w = static_cast<uint32_t>(s.type) | (s.absolute ? 1u << 3 : 0u) | (s.relative ? 1u << 4 : 0u) |
               static_cast<uint32_t>(s.index) << 5;
  for (uint32_t c = 0; c < 4; ++c) w |= static_cast<uint32_t>(s.swizzle[c]) << (13 + 3 * c);
  return w | static_cast<uint32_t>(s.negate) << 25 | static_cast<uint32_t>(s.address_select) << 29;
}

// An unused source: the first source's register with every component forced to 0.0 (11.8 encoding rules).
PvsSource filler(const PvsSource& first) {
  PvsSource s;
  s.type = first.type;
  s.index = first.index;
  for (PvsSwizzle& c : s.swizzle) c = PvsSwizzle::Zero;
  return s;
}

bool same_register(const PvsSource& a, const PvsSource& b) {
  return a.type == b.type && a.index == b.index && a.relative == b.relative && a.address_select == b.address_select;
}

}  // namespace

const char* pvs_status_name(PvsStatus status) {
  static constexpr const char* kNames[] = {"ok", "no vertex engine", "bad instruction", "bad program", "bad loop", "bad constants",
                                           "out of memory"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

PvsSource pvs_temp(uint16_t index) {
  PvsSource s;
  s.type = PvsSourceType::Temporary, s.index = index;
  return s;
}
PvsSource pvs_input(uint16_t index) {
  PvsSource s;
  s.type = PvsSourceType::Input, s.index = index;
  return s;
}
PvsSource pvs_constant(uint16_t index) {
  PvsSource s;
  s.type = PvsSourceType::Constant, s.index = index;
  return s;
}
PvsSource pvs_swizzled(PvsSource source, PvsSwizzle x, PvsSwizzle y, PvsSwizzle z, PvsSwizzle w) {
  source.swizzle[0] = x, source.swizzle[1] = y, source.swizzle[2] = z, source.swizzle[3] = w;
  return source;
}
PvsSource pvs_scalar(PvsSource source, PvsSwizzle component) {
  return pvs_swizzled(source, component, component, component, component);
}
PvsDest pvs_dest(PvsDestType type, uint16_t index, uint8_t write_mask) {
  PvsDest d;
  d.type = type, d.index = index, d.write_mask = write_mask;
  return d;
}

PvsInstruction pvs_vector(PvsVectorOp op, const PvsDest& dest, ArrayView<const PvsSource> sources) {
  PvsInstruction i;
  i.kind = PvsKind::Vector, i.opcode = static_cast<uint8_t>(op), i.dest = dest;
  const uint64_t n = sources.size() < 3 ? sources.size() : 3;
  for (uint64_t k = 0; k < n; ++k) i.src[k] = sources[k];
  i.src_count = static_cast<uint8_t>(n);
  return i;
}

PvsInstruction pvs_math(PvsMathOp op, const PvsDest& dest, const PvsSource& source) {
  PvsInstruction i;
  i.kind = PvsKind::Math, i.opcode = static_cast<uint8_t>(op), i.dest = dest;
  i.src[0] = source, i.src_count = 1;
  return i;
}

PvsInstruction pvs_move(const PvsDest& dest, const PvsSource& source) {
  // Sources 2 and 3 become fillers: the same register with every component forced to 0.0, so the "add" adds zero.
  PvsInstruction i;
  i.kind = PvsKind::Vector, i.opcode = static_cast<uint8_t>(PvsVectorOp::Add), i.dest = dest;
  i.src[0] = source, i.src_count = 1;
  return i;
}

PvsInstruction pvs_mad(const PvsDest& dest, const PvsSource& a, const PvsSource& b, const PvsSource& c) {
  PvsInstruction i;
  i.dest = dest, i.src[0] = a, i.src[1] = b, i.src[2] = c, i.src_count = 3;
  const bool three_temporaries = is_temporary(a.type) && is_temporary(b.type) && is_temporary(c.type) && !same_register(a, b) &&
                                 !same_register(a, c) && !same_register(b, c);
  if (three_temporaries) {
    i.kind = PvsKind::Macro, i.opcode = static_cast<uint8_t>(PvsMacroOp::Mad2Clock);
  } else {
    i.kind = PvsKind::Vector, i.opcode = static_cast<uint8_t>(PvsVectorOp::Mad);
  }
  return i;
}

PvsInstruction pvs_select_less_zero(const PvsDest& dest, const PvsSource& condition, const PvsSource& if_less,
                                    const PvsSource& otherwise) {
  PvsInstruction i;
  i.kind = PvsKind::Vector, i.opcode = static_cast<uint8_t>(PvsVectorOp::CondMuxGe), i.dest = dest;
  i.src[0] = condition, i.src[1] = otherwise, i.src[2] = if_less, i.src_count = 3;
  return i;
}

PvsInstruction pvs_power(PvsMathOp op, const PvsDest& dest, const PvsSource& base, const PvsSource& exponent) {
  PvsInstruction i;
  i.kind = PvsKind::Math, i.opcode = static_cast<uint8_t>(op), i.dest = dest;
  i.src[0] = base, i.src[1] = filler(base), i.src[2] = exponent, i.src_count = 3;
  return i;
}

PvsInstruction pvs_nop() {
  PvsInstruction i;
  i.dest.write_mask = 0;
  return i;
}

PvsStatus encode_pvs_instruction(const PvsInstruction& in, uint32_t out[4]) {
  const uint32_t op = in.opcode;
  const uint32_t table = in.kind == PvsKind::Vector ? kVectorOpCount : in.kind == PvsKind::Math ? kMathOpCount : kMacroOpCount;
  const PvsDest& d = in.dest;
  bool ok = op < table && static_cast<uint32_t>(in.kind) <= 2 && in.src_count <= 3;
  ok &= static_cast<uint32_t>(d.type) <= 5 && d.index <= 0x7F && d.write_mask <= 0xF && d.address_mode <= 3 && d.address_select <= 3;
  ok &= !(d.type == PvsDestType::Temporary || d.type == PvsDestType::AltTemporary) || d.index < kMaxTemporaries;
  if (!ok) [[unlikely]] return PvsStatus::BadInstruction;

  // One distinct input and one distinct constant register per instruction; temporaries are free.
  const PvsSource* input = nullptr;
  const PvsSource* constant = nullptr;
  for (uint32_t k = 0; k < in.src_count; ++k) {
    const PvsSource& s = in.src[k];
    if (!source_fields_valid(s)) [[unlikely]] return PvsStatus::BadInstruction;
    const PvsSource** port = s.type == PvsSourceType::Input ? &input : s.type == PvsSourceType::Constant ? &constant : nullptr;
    if (!port) continue;
    if (*port && !same_register(**port, s)) [[unlikely]] return PvsStatus::BadInstruction;
    *port = &s;
  }
  // The single-clock multiply-add cannot read three different temporaries (the macro form can).
  if (in.kind == PvsKind::Vector && op == static_cast<uint32_t>(PvsVectorOp::Mad) && in.src_count == 3 &&
      is_temporary(in.src[0].type) && is_temporary(in.src[1].type) && is_temporary(in.src[2].type) &&
      !same_register(in.src[0], in.src[1]) && !same_register(in.src[0], in.src[2]) && !same_register(in.src[1], in.src[2]))
      [[unlikely]] {
    return PvsStatus::BadInstruction;
  }

  uint32_t w = op | (in.kind == PvsKind::Math ? 1u << 6 : 0u) | (in.kind == PvsKind::Macro ? 1u << 7 : 0u) |
               static_cast<uint32_t>(d.type) << 8 | (static_cast<uint32_t>(d.address_mode) >> 1) << 12 |
               static_cast<uint32_t>(d.index) << 13 | static_cast<uint32_t>(d.write_mask) << 20 |
               static_cast<uint32_t>(d.address_select) << 29 | (static_cast<uint32_t>(d.address_mode) & 1u) << 31;
  if (in.saturate) w |= in.kind == PvsKind::Math ? 1u << 25 : 1u << 24;
  w |= (in.predicated ? 1u << 26 : 0u) | (in.predicate_sense ? 1u << 27 : 0u);
  out[0] = w;
  for (uint32_t k = 0; k < 3; ++k) {
    // No source at all (the padding no-op): all operands zero. Otherwise unused sources repeat the first register, forced to zero.
    out[1 + k] = in.src_count == 0 ? 0u : source_word(k < in.src_count ? in.src[k] : filler(in.src[0]));
  }
  return PvsStatus::Ok;
}

bool decode_pvs_instruction(const uint32_t words[4], PvsInstruction* out) {
  PvsInstruction i;
  const uint32_t w = words[0];
  const bool math = (w >> 6) & 1, macro = (w >> 7) & 1;
  if (math && macro) [[unlikely]] return false;
  i.kind = math ? PvsKind::Math : macro ? PvsKind::Macro : PvsKind::Vector;
  i.opcode = static_cast<uint8_t>(w & 0x3F);
  const uint32_t table = math ? kMathOpCount : macro ? kMacroOpCount : kVectorOpCount;
  const uint32_t type = (w >> 8) & 0xF;
  if (i.opcode >= table || type > 5) [[unlikely]] return false;
  i.dest.type = static_cast<PvsDestType>(type);
  i.dest.address_mode = static_cast<uint8_t>(((w >> 12) & 1) << 1 | (w >> 31));
  i.dest.index = static_cast<uint16_t>((w >> 13) & 0x7F);
  i.dest.write_mask = static_cast<uint8_t>((w >> 20) & 0xF);
  i.saturate = math ? ((w >> 25) & 1) != 0 : ((w >> 24) & 1) != 0;
  i.predicated = (w >> 26) & 1;
  i.predicate_sense = (w >> 27) & 1;
  i.dest.address_select = static_cast<uint8_t>((w >> 29) & 3);
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t s = words[1 + k];
    PvsSource& src = i.src[k];
    src.type = static_cast<PvsSourceType>(s & 3);
    src.absolute = (s >> 3) & 1;
    src.relative = (s >> 4) & 1;
    src.index = static_cast<uint16_t>((s >> 5) & 0xFF);
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t sel = (s >> (13 + 3 * c)) & 7;
      if (sel > 5) [[unlikely]] return false;
      src.swizzle[c] = static_cast<PvsSwizzle>(sel);
    }
    src.negate = static_cast<uint8_t>((s >> 25) & 0xF);
    src.address_select = static_cast<uint8_t>((s >> 29) & 3);
  }
  i.src_count = 3;
  *out = i;
  return true;
}

bool pvs_vap_cntl(const AmdR300Chip& chip, uint32_t inputs, uint32_t outputs, uint32_t temporaries, bool d3d_clip_space,
                  uint32_t* out) {
  const uint32_t m = chip.pvs_vector_memory();
  const uint32_t i = inputs ? inputs : 1, o = outputs ? outputs : 1, t = temporaries ? temporaries : 1;
  uint32_t slots = m / i;
  slots = m / o < slots ? m / o : slots;
  slots = slots < 10 ? slots : 10;
  if (slots == 0) [[unlikely]] return false;
  uint32_t controllers = m / t;
  controllers = controllers < 5 ? controllers : 5;
  controllers = controllers ? controllers : 1;
  const uint32_t fpus = chip.capabilities().vertex_fpus & 0xFu;
  *out = slots | controllers << 4 | fpus << 8 | kVertexCacheSize << 18 | (d3d_clip_space ? 1u << 22 : 0u) |
         (chip.r500_group() ? 1u << 23 : 0u);
  return true;
}

PvsStatus build_pvs_program(const AmdR300Chip& chip, const PvsProgramDesc& desc, PvsProgram* out) {
  if (!chip.has_vertex_engine()) [[unlikely]] return PvsStatus::NoVertexEngine;
  const uint64_t count = desc.instructions.size();
  if (count == 0 || count > chip.pvs_max_instructions()) [[unlikely]] return PvsStatus::BadProgram;
  if (desc.loops.size() > kMaxLoops) [[unlikely]] return PvsStatus::BadLoop;
  out->code.clear();
  out->r500 = chip.r500_group();
  out->loop_count = 0;
  out->flow_opc = 0;
  for (uint32_t n = 0; n < 16; ++n) out->flow_addrs[n] = out->flow_addrs_lw[n] = out->flow_addrs_uw[n] = out->loop_index[n] = 0;

  int64_t position = -1;
  uint32_t last_input = 0;
  for (uint64_t n = 0; n < count; ++n) {
    const PvsInstruction& in = desc.instructions[n];
    uint32_t words[4];
    const PvsStatus status = encode_pvs_instruction(in, words);
    if (status != PvsStatus::Ok) [[unlikely]] return status;
    for (uint32_t w : words)
      if (!out->code.push_back(w)) [[unlikely]] return PvsStatus::NoMemory;
    const bool writes_position = (in.dest.type == PvsDestType::Output || in.dest.type == PvsDestType::OutputReplicateX) &&
                                 in.dest.index == 0 && in.dest.write_mask != 0;
    position = writes_position ? static_cast<int64_t>(n) : position;
    bool reads_input = false;
    for (uint32_t k = 0; k < in.src_count; ++k) reads_input |= in.src[k].type == PvsSourceType::Input;
    last_input = reads_input ? static_cast<uint32_t>(n) : last_input;
  }
  if (position < 0) [[unlikely]] return PvsStatus::BadProgram;
  // Programs shorter than four instructions can hard-lock R300-group chips: pad with all-zero no-ops.
  uint32_t total = static_cast<uint32_t>(count);
  for (; total < 4; ++total)
    for (uint32_t k = 0; k < 4; ++k)
      if (!out->code.push_back(0)) [[unlikely]] return PvsStatus::NoMemory;
  out->instruction_count = total;
  out->code_cntl0 = 0u | static_cast<uint32_t>(position) << 10 | (total - 1) << 20;
  out->code_cntl1 = last_input;
  if (!pvs_vap_cntl(chip, desc.inputs, desc.outputs, desc.temporaries, desc.d3d_clip_space, &out->vap_cntl)) [[unlikely]] {
    return PvsStatus::BadProgram;
  }

  // Loops: well formed, inside the program, properly nested, and not deeper than the chip allows.
  const uint32_t max_depth = chip.r500_group() ? 8u : 1u;
  const uint32_t loop_count = chip.r500_group() ? 128u : 255u;
  for (uint64_t n = 0; n < desc.loops.size(); ++n) {
    const PvsLoop& loop = desc.loops[n];
    if (loop.body_first == 0 || loop.body_last < loop.body_first || loop.body_last >= count) [[unlikely]] return PvsStatus::BadLoop;
    uint32_t depth = 1;
    for (uint64_t m = 0; m < desc.loops.size(); ++m) {
      if (m == n) continue;
      const PvsLoop& other = desc.loops[m];
      // The activating instruction belongs to the loop: a loop spans [body_first - 1, body_last].
      const uint32_t a0 = loop.body_first - 1u, a1 = loop.body_last, b0 = other.body_first - 1u, b1 = other.body_last;
      const bool disjoint = a1 < b0 || b1 < a0;
      const bool inside = b0 < a0 && a1 <= b1;      // `loop` nested in `other`
      const bool contains = a0 < b0 && b1 <= a1;    // `other` nested in `loop`
      if (!(disjoint || inside || contains)) [[unlikely]] return PvsStatus::BadLoop;
      depth += inside;
    }
    if (depth > max_depth) [[unlikely]] return PvsStatus::BadLoop;
    const uint32_t activating = loop.body_first - 1u, last = loop.body_last, ret = loop.body_first;
    out->flow_opc |= 2u << (2 * n);
    out->flow_addrs[n] = (activating & 0xFF) | (loop_count & 0xFF) << 8 | (last & 0xFF) << 16 | (ret & 0xFF) << 24;
    out->flow_addrs_lw[n] = activating | loop_count << 16;
    out->flow_addrs_uw[n] = last | ret << 16;
    out->loop_index[n] = 0u | 1u << 8;   // initial value 0, step 1
  }
  out->loop_count = static_cast<uint32_t>(desc.loops.size());
  return PvsStatus::Ok;
}

void append_pvs_program(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const PvsProgram& program) {
  if (program.code.count() == 0 || program.code.count() > 0x4000) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.reg(pvs_reg::kStateFlush, 0);
  writer.reg(pvs_reg::kCodeCntl0, program.code_cntl0);
  writer.reg(pvs_reg::kCodeCntl1, program.code_cntl1);
  writer.reg(pvs_reg::kVectorIndex, chip.pvs_code_start());
  writer.word(packet::type0_one_reg(pvs_reg::kUploadData, static_cast<uint32_t>(program.code.count())));
  for (uint32_t w : program.code) writer.word(w);
  writer.reg(pvs_reg::kVapCntl, program.vap_cntl);
  // The opcode register is written even without loops (all slots no-op), so a previous program's loops cannot stay active.
  writer.reg(pvs_reg::kFlowOpc, program.flow_opc);
  if (program.loop_count == 0) return;
  if (program.r500) {
    uint32_t pairs[32];
    for (uint32_t n = 0; n < 16; ++n) pairs[2 * n] = program.flow_addrs_lw[n], pairs[2 * n + 1] = program.flow_addrs_uw[n];
    writer.regs(pvs_reg::kR500FlowAddrsLw0, ArrayView<const uint32_t>(pairs, 32));
  } else {
    writer.regs(pvs_reg::kFlowAddrs0, ArrayView<const uint32_t>(program.flow_addrs, 16));
  }
  writer.regs(pvs_reg::kFlowLoopIndex0, ArrayView<const uint32_t>(program.loop_index, 16));
}

PvsStatus append_pvs_constants(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t first, ArrayView<const uint32_t> values) {
  if (!chip.has_vertex_engine()) [[unlikely]] return PvsStatus::NoVertexEngine;
  const uint64_t words = values.size();
  if (words == 0 || (words & 3) != 0 || first >= kMaxConstants || words / 4 > kMaxConstants - first) [[unlikely]] {
    return PvsStatus::BadConstants;
  }
  const uint32_t count = static_cast<uint32_t>(words / 4);
  writer.reg(pvs_reg::kConstCntl, 0u | (first + count - 1) << 16);
  writer.reg(pvs_reg::kVectorIndex, chip.pvs_constant_start() + first);
  writer.word(packet::type0_one_reg(pvs_reg::kUploadData, static_cast<uint32_t>(words)));
  for (uint32_t w : values) writer.word(w);
  return writer.ok() ? PvsStatus::Ok : PvsStatus::NoMemory;
}

PvsStatus append_pvs_clip_planes(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t first, ArrayView<const uint32_t> planes) {
  if (!chip.has_vertex_engine()) [[unlikely]] return PvsStatus::NoVertexEngine;
  const uint64_t words = planes.size();
  if (words == 0 || (words & 3) != 0 || first >= kClipPlanes || words / 4 > kClipPlanes - first) [[unlikely]] {
    return PvsStatus::BadConstants;
  }
  writer.reg(pvs_reg::kVectorIndex, chip.pvs_clip_plane_start() + first);
  writer.word(packet::type0_one_reg(pvs_reg::kUploadData, static_cast<uint32_t>(words)));
  for (uint32_t w : planes) writer.word(w);
  return writer.ok() ? PvsStatus::Ok : PvsStatus::NoMemory;
}

}  // namespace hardware::amd_r300
