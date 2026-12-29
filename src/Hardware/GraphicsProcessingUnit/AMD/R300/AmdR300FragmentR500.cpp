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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentR500.hpp"

namespace hardware::amd_r300 {

namespace {

constexpr uint32_t kMaxInstructions = 512, kMaxTemps = 128, kMaxConstants = 256, kMaxDepth = 32, kSimpleDepth = 4;
constexpr uint32_t kUnusedSource = 0x80;
constexpr uint32_t kNoMatch = 0xFFFFFFFFu;

constexpr bool rgb_op_valid(uint32_t op) { return op <= 12 && op != 6; }
constexpr bool alpha_op_valid(uint32_t op) { return op <= 15 && op != 4; }
// The "disable" output modifier is allowed only with MIN, MAX, CMP and CND (11.10).
constexpr bool rgb_allows_disable(R5RgbOp op) {
  return op == R5RgbOp::Min || op == R5RgbOp::Max || op == R5RgbOp::Cmp || op == R5RgbOp::Cnd;
}
constexpr bool alpha_allows_disable(R5AlphaOp op) {
  return op == R5AlphaOp::Min || op == R5AlphaOp::Max || op == R5AlphaOp::Cmp || op == R5AlphaOp::Cnd;
}
bool is_derivative(const R5Instruction& i) {
  if (i.type != R5Type::Alu && i.type != R5Type::Output) return false;
  return i.alu.rgb_op == R5RgbOp::Mdh || i.alu.rgb_op == R5RgbOp::Mdv || i.alu.alpha_op == R5AlphaOp::Mdh ||
         i.alu.alpha_op == R5AlphaOp::Mdv;
}

bool common_valid(const R5Common& c) {
  return c.rgb_predicate <= 5 && c.alpha_predicate <= 5 && c.rgb_write <= 7 && c.rgb_output <= 7 && c.status_write <= 15 &&
         static_cast<uint32_t>(c.alu_result_op) <= 3;
}
uint32_t common_word(R5Type type, const R5Common& c) {
  return static_cast<uint32_t>(type) | (c.tex_wait ? 1u << 2 : 0u) | static_cast<uint32_t>(c.rgb_predicate) << 3 |
         (c.rgb_predicate_invert ? 1u << 6 : 0u) | (c.write_inactive ? 1u << 7 : 0u) | (c.nop ? 1u << 9 : 0u) |
         (c.alu_wait ? 1u << 10 : 0u) | static_cast<uint32_t>(c.rgb_write) << 11 | (c.alpha_write ? 1u << 14 : 0u) |
         static_cast<uint32_t>(c.rgb_output) << 15 | (c.alpha_output ? 1u << 18 : 0u) | (c.rgb_clamp ? 1u << 19 : 0u) |
         (c.alpha_clamp ? 1u << 20 : 0u) | (c.alu_result_alpha ? 1u << 21 : 0u) | (c.alpha_predicate_invert ? 1u << 22 : 0u) |
         static_cast<uint32_t>(c.alu_result_op) << 23 | static_cast<uint32_t>(c.alpha_predicate) << 25 |
         static_cast<uint32_t>(c.status_write) << 28;
}

bool source_valid(const R5Source& s) {
  switch (s.kind) {
    case R5Source::Kind::Unused: return true;
    case R5Source::Kind::Temporary: return s.index < kMaxTemps;
    case R5Source::Kind::Constant: return true;   // 8 bits: 0-255
    case R5Source::Kind::Inline: return s.index <= 0x7F && !s.relative;
  }
  return false;
}
// 10 bits: the 8-bit value, the constant flag, the relative flag.
uint32_t source_bits(const R5Source& s) {
  switch (s.kind) {
    case R5Source::Kind::Temporary: return s.index | (s.relative ? 1u << 9 : 0u);
    case R5Source::Kind::Constant: return s.index | 1u << 8 | (s.relative ? 1u << 9 : 0u);
    case R5Source::Kind::Inline: return 0x80u | s.index;
    case R5Source::Kind::Unused: break;
  }
  return kUnusedSource;
}
uint32_t sources_word(const R5Source (&s)[3], UsPresub presub) {
  return source_bits(s[0]) | source_bits(s[1]) << 10 | source_bits(s[2]) << 20 | static_cast<uint32_t>(presub) << 30;
}
// An inline constant has no sign: it cannot take the absolute-value modifiers.
bool arg_valid(uint8_t source, UsArgMod mod, const R5Source (&s)[3]) {
  if (source > 3 || static_cast<uint32_t>(mod) > 3) return false;
  const bool inline_source = source < 3 && s[source].kind == R5Source::Kind::Inline;
  return !inline_source || mod == UsArgMod::None || mod == UsArgMod::Negate;
}
uint32_t rgb_arg_bits(const R5RgbArg& a) {
  return static_cast<uint32_t>(a.source) | static_cast<uint32_t>(a.swizzle[0]) << 2 | static_cast<uint32_t>(a.swizzle[1]) << 5 |
         static_cast<uint32_t>(a.swizzle[2]) << 8 | static_cast<uint32_t>(a.mod) << 11;
}
uint32_t alpha_arg_bits(const R5AlphaArg& a) {
  return static_cast<uint32_t>(a.source) | static_cast<uint32_t>(a.swizzle) << 2 | static_cast<uint32_t>(a.mod) << 5;
}
uint32_t swizzle8(const uint8_t (&s)[4]) { return s[0] | s[1] << 2 | s[2] << 4 | static_cast<uint32_t>(s[3]) << 6; }
bool swizzle_ok(const uint8_t (&s)[4]) { return s[0] <= 3 && s[1] <= 3 && s[2] <= 3 && s[3] <= 3; }

FragmentStatus encode_alu(const R5Instruction& in, uint32_t out[6]) {
  const R5Alu& a = in.alu;
  bool ok = rgb_op_valid(static_cast<uint32_t>(a.rgb_op)) && alpha_op_valid(static_cast<uint32_t>(a.alpha_op));
  ok &= a.rgb_dest < kMaxTemps && a.alpha_dest < kMaxTemps && a.rgb_target <= 3 && a.alpha_target <= 3;
  ok &= static_cast<uint32_t>(a.rgb_omod) <= 7 && static_cast<uint32_t>(a.alpha_omod) <= 7;
  ok &= a.rgb_omod != UsOmod::Disable || rgb_allows_disable(a.rgb_op);
  ok &= a.alpha_omod != UsOmod::Disable || alpha_allows_disable(a.alpha_op);
  ok &= static_cast<uint32_t>(a.rgb_presub) <= 3 && static_cast<uint32_t>(a.alpha_presub) <= 3;
  // The alpha dot product is the pair of an RGB dot product.
  ok &= a.alpha_op != R5AlphaOp::Dp || a.rgb_op == R5RgbOp::Dp3 || a.rgb_op == R5RgbOp::Dp4;
  for (uint32_t k = 0; k < 3; ++k) {
    ok &= source_valid(a.rgb_src[k]) && source_valid(a.alpha_src[k]);
    ok &= arg_valid(a.rgb_arg[k].source, a.rgb_arg[k].mod, a.rgb_src) && arg_valid(a.alpha_arg[k].source, a.alpha_arg[k].mod, a.alpha_src);
    for (R5Swizzle s : a.rgb_arg[k].swizzle) ok &= static_cast<uint32_t>(s) <= 6;
    ok &= static_cast<uint32_t>(a.alpha_arg[k].swizzle) <= 6;
  }
  if (!ok) [[unlikely]] return FragmentStatus::BadInstruction;
  out[1] = sources_word(a.rgb_src, a.rgb_presub);
  out[2] = sources_word(a.alpha_src, a.alpha_presub);
  out[3] = rgb_arg_bits(a.rgb_arg[0]) | rgb_arg_bits(a.rgb_arg[1]) << 13 | static_cast<uint32_t>(a.rgb_omod) << 26 |
           static_cast<uint32_t>(a.rgb_target) << 29 | (a.write_alu_result ? 1u << 31 : 0u);
  out[4] = static_cast<uint32_t>(a.alpha_op) | static_cast<uint32_t>(a.alpha_dest) << 4 | (a.alpha_dest_relative ? 1u << 11 : 0u) |
           alpha_arg_bits(a.alpha_arg[0]) << 12 | alpha_arg_bits(a.alpha_arg[1]) << 19 | static_cast<uint32_t>(a.alpha_omod) << 26 |
           static_cast<uint32_t>(a.alpha_target) << 29 | (a.alpha_depth ? 1u << 31 : 0u);
  out[5] = static_cast<uint32_t>(a.rgb_op) | static_cast<uint32_t>(a.rgb_dest) << 4 | (a.rgb_dest_relative ? 1u << 11 : 0u) |
           rgb_arg_bits(a.rgb_arg[2]) << 12 | alpha_arg_bits(a.alpha_arg[2]) << 25;
  return FragmentStatus::Ok;
}

FragmentStatus encode_tex(const R5Instruction& in, uint32_t out[6]) {
  const R5Tex& t = in.tex;
  bool ok = t.unit <= 15 && static_cast<uint32_t>(t.op) <= 6 && t.source < kMaxTemps && t.dest < kMaxTemps && t.dx < kMaxTemps &&
            t.dy < kMaxTemps;
  ok &= swizzle_ok(t.source_swizzle) && swizzle_ok(t.dest_swizzle) && swizzle_ok(t.dx_swizzle) && swizzle_ok(t.dy_swizzle);
  if (!ok) [[unlikely]] return FragmentStatus::BadInstruction;
  out[1] = static_cast<uint32_t>(t.unit) << 16 | static_cast<uint32_t>(t.op) << 22 | (t.acquire_semaphore ? 1u << 25 : 0u) |
           (t.ignore_uncovered ? 1u << 26 : 0u) | (t.unnormalized ? 1u << 27 : 0u);
  out[2] = t.source | (t.source_relative ? 1u << 7 : 0u) | swizzle8(t.source_swizzle) << 8 | static_cast<uint32_t>(t.dest) << 16 |
           (t.dest_relative ? 1u << 23 : 0u) | swizzle8(t.dest_swizzle) << 24;
  out[3] = t.dx | swizzle8(t.dx_swizzle) << 8 | static_cast<uint32_t>(t.dy) << 16 | swizzle8(t.dy_swizzle) << 24;
  out[4] = out[5] = 0;
  return FragmentStatus::Ok;
}

// Temporaries an instruction reads (for the semaphore): sets bits in `reads` (128 bits as two words); `any` when a relative read
// may reach any temporary.
void temporaries_read(const R5Instruction& in, uint64_t reads[2], bool* any) {
  auto mark = [&](uint32_t index) { reads[index >> 6] |= 1ull << (index & 63); };
  if (in.type == R5Type::Texture) {
    mark(in.tex.source);
    if (in.tex.op == R5TexOp::Derivatives) mark(in.tex.dx), mark(in.tex.dy);
    *any |= in.tex.source_relative;
    return;
  }
  if (in.type == R5Type::FlowControl) return;
  for (const R5Source& s : in.alu.rgb_src)
    if (s.kind == R5Source::Kind::Temporary) mark(s.index), *any |= s.relative;
  for (const R5Source& s : in.alu.alpha_src)
    if (s.kind == R5Source::Kind::Temporary) mark(s.index), *any |= s.relative;
}

}  // namespace

bool r500_inline_constant(uint32_t ieee, uint8_t* bits, bool* negative) {
  const uint32_t exponent = (ieee >> 23) & 0xFF, fraction = ieee & 0x7FFFFF;
  // Only the three high fraction bits may be set, and 2^-7 .. 2^8 is the exponent range (zero has no encoding).
  if (exponent == 0 || exponent == 0xFF || (fraction & 0xFFFFF) != 0) return false;
  const int32_t e = static_cast<int32_t>(exponent) - 127 + 7;
  if (e < 0 || e > 15) return false;
  *bits = static_cast<uint8_t>(static_cast<uint32_t>(e) << 3 | fraction >> 20);
  *negative = (ieee >> 31) != 0;
  return true;
}

R5Source r5_temp(uint8_t index) {
  R5Source s;
  s.kind = R5Source::Kind::Temporary, s.index = index;
  return s;
}
R5Source r5_const(uint8_t index) {
  R5Source s;
  s.kind = R5Source::Kind::Constant, s.index = index;
  return s;
}
R5Source r5_inline(uint8_t bits) {
  R5Source s;
  s.kind = R5Source::Kind::Inline, s.index = bits;
  return s;
}

FragmentStatus encode_r5_instruction(const R5Instruction& in, uint32_t out[6]) {
  if (!common_valid(in.common) || static_cast<uint32_t>(in.type) > 3) [[unlikely]] return FragmentStatus::BadInstruction;
  out[0] = common_word(in.type, in.common);
  switch (in.type) {
    case R5Type::Alu:
    case R5Type::Output: return encode_alu(in, out);
    case R5Type::Texture: return encode_tex(in, out);
    case R5Type::FlowControl: {
      R5FlowWords f;
      return encode_r5_flow(in.common, f, out);
    }
  }
  return FragmentStatus::BadInstruction;
}

FragmentStatus encode_r5_flow(const R5Common& common, const R5FlowWords& f, uint32_t out[6]) {
  if (!common_valid(common) || f.op > 7 || f.address_stack > 2 || f.pop_count > 31 || f.counter_stay > 2 || f.counter_jump > 2 ||
      f.int_const > 31 || f.jump_address >= kMaxInstructions) [[unlikely]] {
    return FragmentStatus::BadInstruction;
  }
  // Flow control always waits for the ALU result (word 0 bit 10).
  R5Common c = common;
  c.alu_wait = true;
  out[0] = common_word(R5Type::FlowControl, c);
  out[1] = 0;
  out[2] = static_cast<uint32_t>(f.op) | (f.else_jump ? 1u << 4 : 0u) | (f.jump_any ? 1u << 5 : 0u) |
           static_cast<uint32_t>(f.address_stack) << 6 | static_cast<uint32_t>(f.jump_function) << 8 |
           static_cast<uint32_t>(f.pop_count) << 16 | static_cast<uint32_t>(f.counter_stay) << 24 |
           static_cast<uint32_t>(f.counter_jump) << 26 | (f.ignore_uncovered ? 1u << 28 : 0u);
  out[3] = static_cast<uint32_t>(f.bool_const) | static_cast<uint32_t>(f.int_const) << 8 | static_cast<uint32_t>(f.jump_address) << 16 |
           (f.global_jump ? 1u << 31 : 0u);
  out[4] = out[5] = 0;
  return FragmentStatus::Ok;
}

FragmentStatus build_r5_program(const AmdR300Chip& chip, const R5ProgramDesc& desc, R5Program* out) {
  if (!chip.r500_group()) [[unlikely]] return FragmentStatus::BadProgram;
  const uint64_t given = desc.instructions.size();
  if (given == 0 || given > kMaxInstructions) [[unlikely]] return FragmentStatus::BadProgram;
  const bool append_output = desc.instructions[given - 1].type != R5Type::Output;
  const uint32_t total = static_cast<uint32_t>(given) + (append_output ? 1u : 0u);
  if (total > kMaxInstructions) [[unlikely]] return FragmentStatus::BadProgram;
  out->code.clear();
  out->uses_loops = out->writes_depth = out->kills = false;
  out->branch_depth = 0;

  // Pass 1: match the constructs. match[i]: IF -> its ELSE (or ENDIF), ELSE -> ENDIF, ENDIF -> itself, LOOP -> END LOOP,
  // END LOOP -> LOOP, BREAK / CONTINUE -> their LOOP; pops[i]: the IF depth inside the loop for BREAK / CONTINUE; has_else[i] for IF.
  List<uint32_t> match(out->allocator), pops(out->allocator);
  if (!match.resize(given) || !pops.resize(given)) [[unlikely]] return FragmentStatus::NoMemory;
  for (uint64_t i = 0; i < given; ++i) match[i] = kNoMatch, pops[i] = 0;
  struct Open {
    bool loop;
    uint32_t at;
    bool has_else;
  };
  Open stack[kMaxDepth];
  uint32_t depth = 0, if_depth = 0, max_if_depth = 0;
  for (uint64_t n = 0; n < given; ++n) {
    const R5Instruction& in = desc.instructions[n];
    if (in.type != R5Type::FlowControl) continue;
    const uint32_t i = static_cast<uint32_t>(n);
    switch (in.flow) {
      case R5Flow::If: {
        // The condition comes from the ALU instruction right before, which writes the ALU result.
        const R5Instruction* prev = n ? &desc.instructions[n - 1] : nullptr;
        if (!prev || (prev->type != R5Type::Alu && prev->type != R5Type::Output) || !prev->alu.write_alu_result) [[unlikely]] {
          return FragmentStatus::BadProgram;
        }
        if (depth == kMaxDepth) [[unlikely]] return FragmentStatus::BadProgram;
        stack[depth++] = Open{false, i, false};
        ++if_depth;
        max_if_depth = if_depth > max_if_depth ? if_depth : max_if_depth;
        break;
      }
      case R5Flow::Else:
        if (depth == 0 || stack[depth - 1].loop || stack[depth - 1].has_else) [[unlikely]] return FragmentStatus::BadProgram;
        stack[depth - 1].has_else = true;
        match[stack[depth - 1].at] = i;
        break;
      case R5Flow::EndIf: {
        if (depth == 0 || stack[depth - 1].loop) [[unlikely]] return FragmentStatus::BadProgram;
        const Open open = stack[--depth];
        --if_depth;
        if (open.has_else) {
          match[match[open.at]] = i;   // ELSE -> ENDIF
        } else {
          match[open.at] = i;
        }
        match[i] = i;
        break;
      }
      case R5Flow::Loop:
        if (depth == kMaxDepth) [[unlikely]] return FragmentStatus::BadProgram;
        stack[depth++] = Open{true, i, false};
        out->uses_loops = true;
        break;
      case R5Flow::EndLoop: {
        if (depth == 0 || !stack[depth - 1].loop) [[unlikely]] return FragmentStatus::BadProgram;
        const Open open = stack[--depth];
        match[open.at] = i;
        match[i] = open.at;
        break;
      }
      case R5Flow::Break:
      case R5Flow::Continue: {
        uint32_t k = depth, ifs = 0;
        while (k > 0 && !stack[k - 1].loop) --k, ++ifs;
        if (k == 0) [[unlikely]] return FragmentStatus::BadProgram;   // not inside a loop
        match[i] = stack[k - 1].at;
        pops[i] = ifs;
        break;
      }
      default: return FragmentStatus::BadInstruction;
    }
  }
  if (depth != 0) [[unlikely]] return FragmentStatus::BadProgram;
  const bool full = out->uses_loops || max_if_depth >= kSimpleDepth;
  out->branch_depth = max_if_depth;

  // Pass 2: encode, with the semaphores, the derivative no-ops and the jump addresses.
  uint64_t pending[2] = {0, 0};
  uint32_t highest = 1;
  for (uint32_t n = 0; n < total; ++n) {
    R5Instruction in;
    if (n < given) {
      in = desc.instructions[n];
    } else {
      // The closing output instruction: no write masks, every source unused.
      in.type = R5Type::Output;
      for (uint32_t k = 0; k < 3; ++k) in.alu.rgb_arg[k].source = 0, in.alu.alpha_arg[k].source = 0;
    }
    // A derivative needs a no-op cycle on the instruction before it, unless that one is a texture instruction.
    if (n + 1 < given && in.type != R5Type::Texture && is_derivative(desc.instructions[n + 1])) in.common.nop = true;
    if (desc.auto_semaphores) {
      uint64_t reads[2] = {0, 0};
      bool any = false;
      temporaries_read(in, reads, &any);
      const bool pending_any = (pending[0] | pending[1]) != 0;
      // A flow-control instruction may skip the consumer: wait before any jump while results are outstanding.
      const bool consumes = (reads[0] & pending[0]) != 0 || (reads[1] & pending[1]) != 0 || (any && pending_any) ||
                            (in.type == R5Type::FlowControl && pending_any);
      if (consumes) in.common.tex_wait = true, pending[0] = pending[1] = 0;
      if (in.type == R5Type::Texture && in.tex.op != R5TexOp::Kill && in.tex.op != R5TexOp::Nop) {
        in.tex.acquire_semaphore = true;
        pending[in.tex.dest >> 6] |= 1ull << (in.tex.dest & 63);
      }
    }
    if (n + 1 == total) in.common.tex_wait = true;   // the last instruction waits for every texture result

    uint32_t words[6];
    FragmentStatus status = FragmentStatus::Ok;
    if (in.type == R5Type::FlowControl) {
      R5FlowWords f;
      const uint32_t m = match[n];
      switch (in.flow) {
        case R5Flow::If: {
          const bool has_else = desc.instructions[m].flow == R5Flow::Else;
          f.op = 0, f.jump_function = 0x0F, f.counter_stay = 2, f.counter_jump = has_else ? 2 : 0, f.ignore_uncovered = true;
          f.jump_address = static_cast<uint16_t>(m + 1);
          break;
        }
        case R5Flow::Else:
          f.op = 0, f.else_jump = true, f.counter_jump = 1, f.pop_count = 1, f.jump_address = static_cast<uint16_t>(m + 1);
          break;
        case R5Flow::EndIf:
          f.op = 0, f.jump_any = true, f.counter_stay = 1, f.pop_count = 1, f.jump_address = static_cast<uint16_t>(n + 1);
          break;
        case R5Flow::Loop:
          f.op = 1, f.jump_function = 0x00, f.ignore_uncovered = true, f.int_const = 0, f.jump_address = static_cast<uint16_t>(m);
          break;
        case R5Flow::EndLoop:
          f.op = 2, f.jump_function = 0xFF, f.jump_any = true, f.ignore_uncovered = true, f.int_const = 0;
          f.jump_address = static_cast<uint16_t>(m + 1);
          break;
        case R5Flow::Break:
        case R5Flow::Continue: {
          const uint32_t end = match[m];
          const bool brk = in.flow == R5Flow::Break;
          f.op = brk ? 5 : 7, f.jump_function = 0xFF, f.counter_jump = 1, f.ignore_uncovered = true;
          f.pop_count = static_cast<uint8_t>(pops[n]);
          f.jump_address = static_cast<uint16_t>(brk ? end + 1 : end);
          break;
        }
      }
      status = encode_r5_flow(in.common, f, words);
    } else {
      status = encode_r5_instruction(in, words);
    }
    if (status != FragmentStatus::Ok) [[unlikely]] return status;
    for (uint32_t w : words)
      if (!out->code.push_back(w)) [[unlikely]] return FragmentStatus::NoMemory;

    // Facts for the control registers.
    if (in.type == R5Type::Texture) {
      out->kills |= in.tex.op == R5TexOp::Kill;
      highest = in.tex.source > highest ? in.tex.source : highest;
      highest = in.tex.dest > highest ? in.tex.dest : highest;
    } else if (in.type != R5Type::FlowControl) {
      out->writes_depth |= in.alu.alpha_depth;
      for (uint32_t k = 0; k < 3; ++k) {
        const R5Source& r = in.alu.rgb_src[k];
        const R5Source& a = in.alu.alpha_src[k];
        highest = r.kind == R5Source::Kind::Temporary && r.index > highest ? r.index : highest;
        highest = a.kind == R5Source::Kind::Temporary && a.index > highest ? a.index : highest;
      }
      highest = in.common.rgb_write && in.alu.rgb_dest > highest ? in.alu.rgb_dest : highest;
      highest = in.common.alpha_write && in.alu.alpha_dest > highest ? in.alu.alpha_dest : highest;
    }
  }
  out->instruction_count = total;
  const uint32_t last = total - 1;
  out->config = desc.legacy_zero_rule ? 1u << 1 : 0u;
  out->pixsize = highest;
  out->fc_ctrl = full ? 1u << 31 : 0u;
  out->code_addr = 0u | last << 16;
  out->code_range = 0u | last << 16;
  out->fg_depth_src = out->writes_depth ? 1u : 0u;
  out->w_fmt = out->writes_depth ? 1u : 0u;
  return FragmentStatus::Ok;
}

void append_r5_program(AmdR300CommandWriter& writer, const R5Program& program) {
  const uint64_t words = program.code.count();
  if (words == 0 || words % 6 != 0 || words > 6 * kMaxInstructions) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.reg(r500_us_reg::kConfig, program.config);
  writer.reg(r500_us_reg::kPixsize, program.pixsize);
  writer.reg(r500_us_reg::kFcCtrl, program.fc_ctrl);
  // Integer constant 0 counts every loop: KR = 255.
  if (program.uses_loops) writer.reg(r500_us_reg::kFcIntConst0, 255);
  writer.reg(r500_us_reg::kCodeRange, program.code_range);
  writer.reg(r500_us_reg::kCodeOffset, 0);
  writer.reg(r500_us_reg::kCodeAddr, program.code_addr);
  writer.reg(r500_us_reg::kVectorIndex, 0);
  writer.word(packet::type0_one_reg(r500_us_reg::kVectorData, static_cast<uint32_t>(words)));
  for (uint32_t w : program.code) writer.word(w);
  writer.reg(r500_us_reg::kWFmt, program.w_fmt);
  writer.reg(r500_us_reg::kFgDepthSrc, program.fg_depth_src);
}

FragmentStatus append_r5_constants(AmdR300CommandWriter& writer, uint32_t first, ArrayView<const uint32_t> values, bool clamp) {
  const uint64_t words = values.size();
  if (words == 0 || (words & 3) != 0 || first >= kMaxConstants || words / 4 > kMaxConstants - first) [[unlikely]] {
    return FragmentStatus::BadConstants;
  }
  writer.reg(r500_us_reg::kVectorIndex, first | 1u << 16 | (clamp ? 1u << 17 : 0u));
  writer.word(packet::type0_one_reg(r500_us_reg::kVectorData, static_cast<uint32_t>(words)));
  for (uint32_t v : values) writer.word(v);
  return writer.ok() ? FragmentStatus::Ok : FragmentStatus::NoMemory;
}

}  // namespace hardware::amd_r300
