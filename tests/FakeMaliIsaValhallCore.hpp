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

// An instruction-level model of one Valhall thread (v9 to v14), for the back-end tests: it runs a compiled vertex or fragment program and records
// what it stores, blends, discards and writes as depth. It is written from docs/Hardware/Arm/MaliShaderIsa.md and its Valhall companions, not
// from the back end:
//   - Each word is decoded by the unit's codec and written as text by its disassembler (both are checked against the tables by the codec sweep);
//     the model executes the text form, so an instruction the back end emits that the model does not know fails the test.
//   - Arithmetic: FADD, FMA (and its FMUL alias), FMIN, FMAX with .abs/.neg source modifiers and .clamp_0_1; FRCP, FRSQ, FSQRT exactly (the
//     hardware's precision is a property of the silicon the tests do not claim); F32_TO_F16 and V2F32_TO_V2F16 to nearest even; FROUND and
//     F32_TO_S32/U32 with the round_m modes (none is to nearest even), conversions saturating; FEXP.f32 from its 8:24 fixed-point source; CSEL.<type>.<cmp> (src0 cmp src1 ? src2 : src3); the
//     integer ALU; LSHIFT/RSHIFT/ARSHIFT by byte 0 of src1 (the lanes1 default b0); .h0/.h1 16-bit widening of a source.
//   - Messages complete at once; the scoreboard rules are checked separately by ScoreboardModel (FakeMaliIsaScoreboard.hpp).
//   - LD_ATTR_IMM returns attribute <index> of the thread's vertex. LEA_BUF_IMM returns the address (vertex index * kStride, buffer index) as a
//     register pair; STORE.i128 writes 16 bytes into that buffer at the low word + offset, STORE.i16 two bytes (lane h0 or h1).
//   - TEX_SINGLE (1D, 2D, 3D; computed, explicit and computed_bias LOD; the `.wide` handle pair) calls `sample`, set by the test.
//   - LD_VAR_BUF_IMM (and LD_VAR_BUF_FLAT_IMM) read 16 bytes of the thread's interpolated varying record at the offset; LD_VAR_IMM and
//     LD_VAR_FLAT_IMM through table 61 read location <index> * 16 of the same record. LD_VAR_SPECIAL returns the fragment's z or w.
//   - ATEST returns the coverage (alpha test off) and records the alpha; ZS_EMIT records the depth and returns the coverage; DISCARD.f32 sets the
//     discarded flag when its comparison holds.
//   - BLEND records the colour of the render target and either continues at its label (the fixed-function path) or at the next instruction (the
//     blend shader path, chosen by the caller). On the shader path a JUMP is a call of a blend shader that writes garbage into r0 to r15 and r48
//     and returns to the address in r48 (zero: the thread ends); the ADR before it sets r48.
//   - The thread ends at the instruction whose flow is .end.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallAsm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"

namespace maliisatest {

class ValhallCore {
 public:
  static constexpr uint32_t kStride = 0x1000;
  static constexpr uint32_t kEStream = 0x100;   // added to the buffer index of an estream store

  ValhallCore(const hardware::mali_isa::Codec& codec, uint8_t arch) : codec_(codec), arch_(arch) {}

  // ---- the thread's inputs
  uint32_t r[64] = {};
  std::vector<uint32_t> uniforms;              // FAU words: u<n>.w<k> is uniforms[2n + k]
  std::vector<std::vector<uint32_t>> attributes;   // attribute index -> 4 words (of the thread's vertex)
  std::vector<uint8_t> varyings;                // the interpolated varying record of the fragment
  uint32_t frag_z = 0, frag_w = 0;
  bool blend_shader_path = false;
  uint32_t garbage = 0xDEADBEEF;

  // ---- what the thread did
  std::map<uint32_t, std::vector<uint8_t>> buffers;   // buffer index (+ kEStream) -> bytes
  SampleFunction sample;                              // the texels of TEX_SINGLE (the same function as the reference's)
  uint32_t colour[8][4] = {};
  uint32_t blended = 0;            // render targets blended
  uint32_t coverage_at_blend[8] = {};
  bool discarded = false, wrote_depth = false, ended = false;
  uint32_t depth = 0, alpha = 0;
  uint32_t steps = 0;
  std::string error;

  // Runs `count` words. False (with `error`) when a word does not decode or the model does not know it.
  bool run(const uint64_t* words, size_t count) {
    if (!decode(words, count)) return false;
    size_t pc = 0;
    while (!ended) {
      if (pc >= lines_.size()) return fail(pc, "ran past the end of the program");
      if (++steps > 100000) return fail(pc, "does not end");
      size_t next = pc + 1;
      if (!execute(lines_[pc], pc, &next)) return false;
      if (lines_[pc].has("end")) ended = true;
      pc = next;
    }
    return true;
  }

  uint32_t stored(uint32_t buffer, uint32_t offset) const {
    auto it = buffers.find(buffer);
    if (it == buffers.end() || offset + 4 > it->second.size()) return 0xFFFFFFFF;
    uint32_t v;
    memcpy(&v, it->second.data() + offset, 4);
    return v;
  }
  bool has_store(uint32_t buffer, uint32_t offset) const {
    auto it = buffers.find(buffer);
    return it != buffers.end() && offset + 16 <= it->second.size() && written_.count(key(buffer, offset)) != 0;
  }
  // A 16-bit store (STORE.i16) at the offset.
  bool has_store16(uint32_t buffer, uint32_t offset) const { return buffers.count(buffer) != 0 && written16_.count(key(buffer, offset)) != 0; }
  // Float to the bits of a 16-bit float, to nearest even (the compiler's _Float16 conversion).
  static uint32_t half_bits(float f) {
    const _Float16 h = static_cast<_Float16>(f);
    uint16_t v;
    memcpy(&v, &h, 2);
    return v;
  }

 private:
  struct Line {
    std::string op;                       // the mnemonic before the first '.'
    std::vector<std::string> mods;        // the dot-separated modifiers
    std::vector<std::string> operands;
    int label = -1;                       // the instruction index of an @L operand
    bool has(const char* m) const {
      for (const std::string& x : mods)
        if (x == m) return true;
      return false;
    }
  };

  static uint64_t key(uint32_t b, uint32_t o) { return (uint64_t{b} << 32) | o; }

  bool fail(size_t pc, const std::string& what) {
    char at[32];
    snprintf(at, sizeof(at), "instruction %zu: ", pc);
    error = at + what + (pc < texts_.size() ? " [" + texts_[pc] + "]" : "");
    return false;
  }

  bool decode(const uint64_t* words, size_t count) {
    drivertest::DmaArena arena;
    std::vector<char> buffer(count * 160 + 64);
    hardware::mali_isa::TextWriter out(::ArrayView<char>(buffer.data(), buffer.size()));
    if (!hardware::mali_isa::valhall::disassemble_program(codec_, arch_, arena, ::ArrayView<const uint64_t>(words, count), out)) {
      error = "the program does not disassemble";
      return false;
    }
    const std::string text(out.text().data(), out.text().size());
    std::map<std::string, int> labels;
    std::vector<std::string> pending_labels;
    std::vector<std::pair<size_t, std::string>> uses;
    size_t start = 0;
    while (start < text.size()) {
      size_t end = text.find('\n', start);
      if (end == std::string::npos) end = text.size();
      std::string l = text.substr(start, end - start);
      start = end + 1;
      if (l.empty()) continue;
      if (l[0] != ' ') {   // a label
        if (!l.empty() && l.back() == ':') l.pop_back();
        labels[l] = static_cast<int>(lines_.size());
        continue;
      }
      l = l.substr(2);
      texts_.push_back(l);
      Line line;
      const size_t space = l.find(' ');
      const std::string head = l.substr(0, space);
      size_t dot = head.find('.');
      line.op = head.substr(0, dot);
      while (dot != std::string::npos) {
        const size_t nd = head.find('.', dot + 1);
        line.mods.push_back(head.substr(dot + 1, nd == std::string::npos ? std::string::npos : nd - dot - 1));
        dot = nd;
      }
      if (space != std::string::npos) {
        std::string rest = l.substr(space + 1);
        size_t p = 0;
        while (p <= rest.size()) {
          size_t c = rest.find(", ", p);
          if (c == std::string::npos) c = rest.size();
          std::string operand = rest.substr(p, c - p);
          if (operand.size() > 1 && operand[0] == '@' && operand[1] == 'L') uses.push_back({lines_.size(), operand.substr(1)});
          line.operands.push_back(operand);
          p = c + 2;
        }
      }
      lines_.push_back(line);
    }
    for (auto& u : uses) {
      auto it = labels.find(u.second);
      if (it == labels.end()) {
        error = "a label the disassembler did not place";
        return false;
      }
      lines_[u.first].label = it->second;
    }
    return true;
  }

  // ---- operands

  bool reg_index(const std::string& o, uint32_t* index) const {
    const size_t start = o[0] == '@' ? 1 : 0;
    if (o.size() < start + 2 || o[start] != 'r') return false;
    char* end = nullptr;
    const unsigned long n = strtoul(o.c_str() + start + 1, &end, 10);
    if (end == o.c_str() + start + 1 || n > 63) return false;
    *index = static_cast<uint32_t>(n);
    return true;
  }

  // The value of a source operand with its widening applied; *neg and *abs report the float modifiers.
  bool value(size_t pc, const std::string& text, uint32_t* out, bool* neg = nullptr, bool* abs = nullptr) {
    std::vector<std::string> parts;
    size_t p = 0;
    while (true) {
      const size_t d = text.find('.', p);
      parts.push_back(text.substr(p, d == std::string::npos ? std::string::npos : d - p));
      if (d == std::string::npos) break;
      p = d + 1;
    }
    uint32_t v = 0;
    const std::string& base = parts[0];
    size_t first_mod = 1;
    uint32_t index = 0;
    if (reg_index(base, &index)) {
      v = r[index];
    } else if (base.size() > 2 && base[0] == '0' && base[1] == 'x') {
      v = static_cast<uint32_t>(strtoul(base.c_str() + 2, nullptr, 16));
    } else if (base[0] == 'u' && parts.size() > 1) {
      const uint32_t slot = static_cast<uint32_t>(strtoul(base.c_str() + 1, nullptr, 10));
      const uint32_t word = slot * 2 + (parts[1] == "w1" ? 1 : 0);
      if (word >= uniforms.size()) return fail(pc, "reads a uniform the test did not set");
      v = uniforms[word];
      first_mod = 2;
    } else if (base == "atest_datum") {
      v = 0x5EED;
      first_mod = 2;
    } else {
      return fail(pc, "a source the model does not know: " + text);
    }
    bool n = false, a = false;
    for (size_t k = first_mod; k < parts.size(); ++k) {
      const std::string& m = parts[k];
      if (m == "neg") n = true;
      else if (m == "abs") a = true;
      else if (m == "h0") v &= 0xFFFF;
      else if (m == "h1") v >>= 16;
      else if (m == "w0") {}
      else return fail(pc, "a source modifier the model does not know: " + text);
    }
    if (!neg && (n || a)) return fail(pc, "a float modifier on a source that has none");
    if (neg) *neg = n;
    if (abs) *abs = a;
    *out = v;
    return true;
  }

  bool fsrc(size_t pc, const std::string& text, float* out) {
    uint32_t v;
    bool n, a;
    if (!value(pc, text, &v, &n, &a)) return false;
    float f = bitsf(v);
    if (a) f = fabsf(f);
    if (n) f = -f;
    *out = f;
    return true;
  }

  bool write(size_t pc, const std::string& text, uint32_t v) {
    uint32_t index;
    if (!reg_index(text, &index)) return fail(pc, "a destination that is not a register");
    r[index] = v;
    return true;
  }

  // The comparison modifier of CSEL and DISCARD (the flow modifiers may sit between it and the type).
  static std::string comparison(const Line& l) {
    for (const std::string& m : l.mods)
      if (m == "eq" || m == "ne" || m == "lt" || m == "le" || m == "gt" || m == "ge") return m;
    return std::string();
  }

  float clamp(const Line& l, float f) const {
    if (!l.has("clamp_0_1")) return f;
    if (isnan(f)) return 0;
    return f < 0 ? 0 : f > 1 ? 1 : f;
  }

  static float round_mode(const Line& l, float f) {
    if (l.has("round_up")) return ceilf(f);
    if (l.has("round_down")) return floorf(f);
    if (l.has("round_zero")) return truncf(f);
    if (l.has("round_na")) return roundf(f);
    return nearbyintf(f);   // none: to nearest even
  }

  static bool compare(const std::string& cmp, int c) {
    if (cmp == "eq") return c == 0;
    if (cmp == "ne") return c != 0;
    if (cmp == "lt") return c < 0;
    if (cmp == "le") return c <= 0;
    if (cmp == "gt") return c > 0;
    if (cmp == "ge") return c >= 0;
    return false;
  }

  bool execute(const Line& l, size_t pc, size_t* next) {
    const std::vector<std::string>& o = l.operands;
    auto need = [&](size_t n) { return o.size() >= n ? true : fail(pc, "too few operands"); };
    const std::string& op = l.op;
    float a, b, c;
    uint32_t x, y, z, w;
    if (op == "NOP") return true;
    if (op == "FADD" || op == "FMIN" || op == "FMAX" || op == "FMUL") {
      if (!need(3) || !fsrc(pc, o[1], &a) || !fsrc(pc, o[2], &b)) return false;
      float res = op == "FADD" ? a + b : op == "FMUL" ? a * b : op == "FMIN" ? fminf(a, b) : fmaxf(a, b);
      return write(pc, o[0], fbits(clamp(l, res)));
    }
    if (op == "FABS" || op == "FNEG") {   // aliases of FADD.f32 with src0 .abs or .neg and src1 = -0
      if (!need(2) || !fsrc(pc, o[1], &a)) return false;
      return write(pc, o[0], fbits(clamp(l, (op == "FABS" ? fabsf(a) : -a) + -0.0f)));
    }
    if (op == "FMA") {
      if (!need(4) || !fsrc(pc, o[1], &a) || !fsrc(pc, o[2], &b) || !fsrc(pc, o[3], &c)) return false;
      return write(pc, o[0], fbits(clamp(l, fmaf(a, b, c))));
    }
    if (op == "FRCP" || op == "FRSQ" || op == "FSQRT") {
      if (!need(2) || !fsrc(pc, o[1], &a)) return false;
      const float res = op == "FRCP" ? 1.0f / a : op == "FRSQ" ? 1.0f / sqrtf(a) : sqrtf(a);
      return write(pc, o[0], fbits(res));
    }
    if (op == "F32_TO_F16" || op == "V2F32_TO_V2F16") {
      // To 16-bit floats (to nearest even): F32_TO_F16 writes the half its destination names (h0 or h1) and keeps the other; V2F32_TO_V2F16 puts
      // src0 in the low half and src1 in the high half.
      if (!need(2) || !fsrc(pc, o[1], &a)) return false;
      const size_t dot = o[0].find('.');
      const std::string dreg = o[0].substr(0, dot), half = dot == std::string::npos ? std::string() : o[0].substr(dot + 1);
      uint32_t d;
      if (!reg_index(dreg, &d)) return fail(pc, "a destination that is not a register");
      if (op == "V2F32_TO_V2F16") {
        if (!need(3) || !fsrc(pc, o[2], &b) || !half.empty()) return fail(pc, "a V2F32_TO_V2F16 the model does not know");
        r[d] = half_bits(a) | half_bits(b) << 16;
        return true;
      }
      if (half == "h0") r[d] = (r[d] & 0xFFFF0000u) | half_bits(a);
      else if (half == "h1") r[d] = (r[d] & 0xFFFFu) | half_bits(a) << 16;
      else return fail(pc, "an F32_TO_F16 destination without h0 or h1");
      return true;
    }
    if (op == "FROUND") {
      if (!need(2) || !fsrc(pc, o[1], &a)) return false;
      return write(pc, o[0], fbits(round_mode(l, a)));
    }
    if (op == "FEXP") {
      // 2^(src0 / 2^24), src0 a signed 8:24 fixed-point number; src1 (the same argument as a float) gives infinities and NaN.
      if (!need(3) || !value(pc, o[1], &x) || !fsrc(pc, o[2], &b)) return false;
      float res = exp2f(static_cast<float>(static_cast<double>(static_cast<int32_t>(x)) / 16777216.0));
      if (isnan(b)) res = b;
      else if (isinf(b)) res = b > 0 ? b : 0.0f;
      return write(pc, o[0], fbits(res));
    }
    if (op == "F32_TO_S32" || op == "F32_TO_U32") {
      if (!need(2) || !fsrc(pc, o[1], &a)) return false;
      const double d = round_mode(l, a);
      uint32_t res;
      if (isnan(a)) res = 0;
      else if (op == "F32_TO_S32") res = static_cast<uint32_t>(d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(d));
      else res = d >= 4294967295.0 ? UINT32_MAX : d <= 0 ? 0 : static_cast<uint32_t>(d);
      return write(pc, o[0], res);
    }
    if (op == "S32_TO_F32" || op == "U32_TO_F32" || op == "U16_TO_F32") {
      if (!need(2) || !value(pc, o[1], &x)) return false;
      if (op == "U16_TO_F32") x &= 0xFFFF;
      const float res = op == "S32_TO_F32" ? static_cast<float>(static_cast<int32_t>(x)) : static_cast<float>(x);
      return write(pc, o[0], fbits(res));
    }
    if (op == "CSEL") {
      if (!need(5) || l.mods.size() < 2) return fail(pc, "a CSEL without type and comparison");
      if (!value(pc, o[1], &x) || !value(pc, o[2], &y) || !value(pc, o[3], &z) || !value(pc, o[4], &w)) return false;
      const std::string& type = l.mods[0];
      int cmp;
      if (type == "f32") {
        const float fa = bitsf(x), fb = bitsf(y);
        if (isnan(fa) || isnan(fb)) cmp = 2;   // unordered: only ne holds
        else cmp = fa < fb ? -1 : fa > fb ? 1 : 0;
      } else if (type == "s32") {
        cmp = static_cast<int32_t>(x) < static_cast<int32_t>(y) ? -1 : x == y ? 0 : 1;
      } else if (type == "u32" || type == "i32") {
        cmp = x < y ? -1 : x == y ? 0 : 1;
      } else {
        return fail(pc, "a CSEL type the model does not know");
      }
      const std::string which = comparison(l);
      if (which.empty()) return fail(pc, "a CSEL without a comparison");
      const bool holds = cmp == 2 ? which == "ne" : compare(which, cmp);
      return write(pc, o[0], holds ? z : w);
    }
    if (op == "MOV") {
      if (!need(2) || !value(pc, o[1], &x)) return false;
      return write(pc, o[0], x);
    }
    if (op == "MOV_IMM") {
      if (!need(2) || o[1].size() < 2 || o[1][0] != '#') return fail(pc, "MOV_IMM without an immediate");
      return write(pc, o[0], static_cast<uint32_t>(strtoull(o[1].c_str() + 1, nullptr, 0)));
    }
    if (op == "IADD" || op == "ISUB" || op == "IMUL" || op == "AND" || op == "OR" || op == "XOR" || op == "LSHIFT" || op == "RSHIFT" ||
        op == "ARSHIFT") {
      if (!need(3) || !value(pc, o[1], &x) || !value(pc, o[2], &y)) return false;
      const uint32_t count = y & 0xFF;   // byte 0 of src1
      uint32_t res = 0;
      if (op == "IADD") res = x + y;
      else if (op == "ISUB") res = x - y;
      else if (op == "IMUL") res = x * y;
      else if (op == "AND") res = x & y;
      else if (op == "OR") res = x | y;
      else if (op == "XOR") res = x ^ y;
      else if (op == "LSHIFT") res = count >= 32 ? 0 : x << count;
      else if (op == "RSHIFT") res = count >= 32 ? 0 : x >> count;
      else res = static_cast<uint32_t>(static_cast<int32_t>(x) >> (count >= 32 ? 31 : count));
      return write(pc, o[0], res);
    }
    if (op == "IABS" || op == "NOT") {
      if (!need(2) || !value(pc, o[1], &x)) return false;
      const uint32_t res = op == "NOT" ? ~x : static_cast<int32_t>(x) < 0 ? 0u - x : x;
      return write(pc, o[0], res);
    }
    if (op == "DISCARD") {
      if (!need(2) || l.mods.size() < 2 || !fsrc(pc, o[0], &a) || !fsrc(pc, o[1], &b)) return false;
      const std::string cmp = comparison(l);
      if (cmp.empty()) return fail(pc, "a DISCARD without a comparison");
      const bool holds = isnan(a) || isnan(b) ? cmp == "ne" : compare(cmp, a < b ? -1 : a > b ? 1 : 0);
      if (holds) discarded = true;
      return true;
    }
    if (op == "BRANCH") {
      if (!need(2) || !value(pc, o[0], &x)) return false;
      const bool taken = l.has("not") ? x == 0 : x != 0;
      if (l.label < 0) return fail(pc, "a branch without a label");
      if (taken) *next = static_cast<size_t>(l.label);
      return true;
    }
    if (op == "LD_ATTR_IMM") {
      if (!need(5)) return false;
      const uint32_t index = static_cast<uint32_t>(strtoul(o[3].c_str() + 1, nullptr, 0));
      const uint32_t table = static_cast<uint32_t>(strtoul(o[4].c_str() + 1, nullptr, 0));
      if (!value(pc, o[1], &x) || !value(pc, o[2], &y)) return false;
      if (x != vertex_id_ || y != instance_id_) return fail(pc, "LD_ATTR_IMM without the vertex and instance IDs");
      if (table != 1 || index >= attributes.size() || attributes[index].size() != 4) return fail(pc, "an attribute the test did not set");
      uint32_t d;
      if (!reg_index(o[0], &d) || d + 4 > 64) return fail(pc, "bad staging register");
      for (uint32_t k = 0; k < 4; ++k) r[d + k] = attributes[index][k];
      return true;
    }
    if (op == "LEA_BUF_IMM") {
      if (!need(4) || !value(pc, o[1], &x)) return false;
      const uint32_t index = static_cast<uint32_t>(strtoul(o[2].c_str() + 1, nullptr, 0));
      const uint32_t table = static_cast<uint32_t>(strtoul(o[3].c_str() + 1, nullptr, 0));
      if (table != 61) return fail(pc, "LEA_BUF_IMM outside the IDVS table");
      uint32_t d;
      if (!reg_index(o[0], &d) || d + 2 > 64 || (d & 1)) return fail(pc, "a LEA_BUF_IMM result that is not an aligned pair");
      r[d] = x * kStride;
      r[d + 1] = index;
      return true;
    }
    if (op == "TEX_SINGLE") {
      // The forms the back end emits: 32-bit results of all four components, a `.wide` handle pair (sampler handle, texture handle) of tables 3
      // and 4 with one index, the coordinates in the staging registers, then for .explicit the LOD and for .computed_bias the bias (signed 8.8
      // in the low 16 bits; the high 16 bits, the lower clamp, zero). The LOD or bias is passed to the sample function as its bias.
      if (!need(3)) return false;
      uint32_t d, s, h;
      if (!reg_index(o[0], &d) || d + 4 > 64 || !reg_index(o[1], &s) || !reg_index(o[2], &h) || h + 2 > 64 || (h & 1))
        return fail(pc, "bad TEX_SINGLE registers");
      if (!l.has("dst32") || !l.has("wide") || l.has("array") || l.has("texel_offset") || l.has("compare") || l.has("skip"))
        return fail(pc, "a TEX_SINGLE form the model does not run");
      const uint32_t n = l.has("tex1d") ? 1 : l.has("tex2d") ? 2 : l.has("tex3d") ? 3 : 0;
      if (n == 0) return fail(pc, "a cube TEX_SINGLE");
      const bool lod_register = l.has("explicit") || l.has("computed_bias");
      if (!lod_register && !l.has("computed")) return fail(pc, "a TEX_SINGLE LOD mode the model does not run");
      if (s + n + (lod_register ? 1 : 0) > 64) return fail(pc, "bad TEX_SINGLE staging registers");
      if (r[h] >> 24 != 3 || r[h + 1] >> 24 != 4 || (r[h] & 0xFFFFFF) != (r[h + 1] & 0xFFFFFF))
        return fail(pc, "a TEX_SINGLE handle pair that is not sampler n of table 3 and texture n of table 4");
      float coords[4] = {0, 0, 0, 0};
      for (uint32_t k = 0; k < n; ++k) coords[k] = bitsf(r[s + k]);
      float bias = 0;
      if (lod_register) {
        const uint32_t v = r[s + n];
        if (v >> 16 != 0) return fail(pc, "a TEX_SINGLE LOD register with a lower clamp");
        bias = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(v))) / 256.0f;
      }
      if (!sample) return fail(pc, "a texture operation without a sample function");
      float rgba[4];
      sample(r[h] & 0xFFFFFF, coords, bias, rgba);
      for (uint32_t k = 0; k < 4; ++k) r[d + k] = fbits(rgba[k]);
      return true;
    }
    if (op == "STORE" && l.has("i16")) {
      // Two bytes of the staging register (lane h0, or h1 with .h1) at the low word + offset.
      if (!need(3)) return false;
      uint32_t s, address;
      if (!reg_index(o[0], &s) || !reg_index(o[1], &address) || address + 2 > 64) return fail(pc, "bad STORE registers");
      const uint32_t offset = r[address] + static_cast<uint32_t>(strtol(o[2].c_str() + 1, nullptr, 0));
      const uint32_t buffer_key = r[address + 1] | (l.has("estream") ? kEStream : 0);
      std::vector<uint8_t>& buffer = buffers[buffer_key];
      if (buffer.size() < offset + 16) buffer.resize(offset + 16, 0xCD);
      const uint16_t v = static_cast<uint16_t>(l.has("h1") ? r[s] >> 16 : r[s]);
      memcpy(buffer.data() + offset, &v, 2);
      written16_[key(buffer_key, offset)] = true;
      return true;
    }
    if (op == "STORE") {
      if (!need(3) || !l.has("i128")) return fail(pc, "a STORE the model does not know");
      uint32_t s, address;
      if (!reg_index(o[0], &s) || s + 4 > 64 || !reg_index(o[1], &address) || address + 2 > 64) return fail(pc, "bad STORE registers");
      const uint32_t offset = r[address] + static_cast<uint32_t>(strtol(o[2].c_str() + 1, nullptr, 0));
      // Up to v11 the position FIFO and the varying buffer share index 0 of table 61; the access mode (istream, estream) tells them apart.
      const uint32_t buffer_key = r[address + 1] | (l.has("estream") ? kEStream : 0);
      std::vector<uint8_t>& buffer = buffers[buffer_key];
      if (buffer.size() < offset + 16) buffer.resize(offset + 16, 0xCD);
      for (uint32_t k = 0; k < 4; ++k) memcpy(buffer.data() + offset + 4 * k, &r[s + k], 4);
      written_[key(buffer_key, offset)] = true;
      return true;
    }
    if (op == "LD_VAR_BUF_IMM" || op == "LD_VAR_BUF_FLAT_IMM" || op == "LD_VAR_IMM" || op == "LD_VAR_FLAT_IMM") {
      uint32_t offset = 0;
      const std::string& last = o.empty() ? std::string() : o[o.size() - 1];
      if (op == "LD_VAR_BUF_IMM" || op == "LD_VAR_BUF_FLAT_IMM") {
        offset = static_cast<uint32_t>(strtoul(last.c_str() + 1, nullptr, 0));
      } else {
        if (o.size() < 2 || strtoul(last.c_str() + 1, nullptr, 0) != 61) return fail(pc, "LD_VAR through a table other than 61");
        offset = static_cast<uint32_t>(strtoul(o[o.size() - 2].c_str() + 1, nullptr, 0)) * 16;
      }
      uint32_t d;
      if (o.empty() || !reg_index(o[0], &d) || d + 4 > 64) return fail(pc, "bad staging register");
      if (offset + 16 > varyings.size()) return fail(pc, "reads past the varying record");
      for (uint32_t k = 0; k < 4; ++k) memcpy(&r[d + k], varyings.data() + offset + 4 * k, 4);
      return true;
    }
    if (op == "LD_VAR_SPECIAL") {
      uint32_t d;
      if (!need(1) || !reg_index(o[0], &d)) return fail(pc, "bad staging register");
      if (l.has("frag_z")) r[d] = frag_z;
      else if (l.has("frag_w")) r[d] = frag_w;
      else return fail(pc, "a special varying the model does not know");
      return true;
    }
    if (op == "ATEST") {
      if (!need(4) || !value(pc, o[1], &x) || !value(pc, o[2], &y) || !value(pc, o[3], &z)) return false;
      if (z != 0x5EED) return fail(pc, "ATEST without the ATEST datum");
      alpha = y;
      return write(pc, o[0].substr(1), x);
    }
    if (op == "ZS_EMIT") {
      if (!need(4) || !value(pc, o[1], &x) || !value(pc, o[3], &z)) return false;
      if (!l.has("z")) return fail(pc, "ZS_EMIT without .z");
      depth = x;
      wrote_depth = true;
      return write(pc, o[0].substr(1), z);
    }
    if (op == "BLEND") {
      if (!need(4)) return false;
      uint32_t s;
      if (!reg_index(o[0], &s) || s + 4 > 64) return fail(pc, "bad BLEND staging");
      const std::string& descriptor = o[1];
      if (descriptor.compare(0, 17, "blend_descriptor_") != 0) return fail(pc, "BLEND without a blend descriptor");
      const uint32_t rt = static_cast<uint32_t>(descriptor[17] - '0');
      if (rt >= 8) return fail(pc, "bad render target");
      if (!value(pc, o[3], &x)) return false;
      for (uint32_t k = 0; k < 4; ++k) colour[rt][k] = r[s + k];
      coverage_at_blend[rt] = x;
      blended |= 1u << rt;
      if (l.label < 0) return fail(pc, "BLEND without a continue label");
      if (!blend_shader_path) *next = static_cast<size_t>(l.label);
      return true;
    }
    if (op == "ADR") {
      if (!need(2)) return false;
      // r48 = the address of the instruction after the JUMP that follows: kept as an instruction index + 1 (0 means "end").
      return write(pc, o[0], static_cast<uint32_t>((l.label >= 0 ? static_cast<size_t>(l.label) : pc + 2) + 1));
    }
    if (op == "JUMP") {
      // A blend shader call: garbage in r0 to r15, then back to r48.
      const uint32_t back = r[48];
      for (uint32_t k = 0; k < 16; ++k) r[k] = garbage + k;
      r[48] = garbage;
      if (back == 0) {
        ended = true;
        *next = pc;
        return true;
      }
      *next = back - 1;
      return true;
    }
    return fail(pc, "an instruction the model does not know");
  }

 public:
  // The preloaded registers the program may read.
  void preload_vertex(uint32_t vertex_id, uint32_t instance_id, uint32_t vertex_index) {
    vertex_id_ = vertex_id;
    instance_id_ = instance_id;
    r[60] = vertex_id;
    r[61] = instance_id;
    r[59] = vertex_index;
  }
  void preload_fragment(uint32_t pixel_x, uint32_t pixel_y, bool back_facing, uint32_t coverage) {
    r[59] = (pixel_y << 16) | (pixel_x & 0xFFFF);
    r[58] = back_facing ? 1 : 0;
    r[60] = coverage;
  }

 private:
  const hardware::mali_isa::Codec& codec_;
  uint8_t arch_;
  uint32_t vertex_id_ = 0, instance_id_ = 0;
  std::vector<Line> lines_;
  std::vector<std::string> texts_;
  std::map<uint64_t, bool> written_;
  std::map<uint64_t, bool> written16_;
};

}  // namespace maliisatest
