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

// A clause-level model of one Bifrost thread (v6, v7), for the back-end tests: it runs a compiled vertex or fragment program and records what
// it stores, blends, discards and writes as depth. It is written from docs/Hardware/Arm/MaliShaderIsa.md section 8 and its Bifrost companions, not
// from the back end:
//   - The program is split into clauses by decode_program (MaliIsaBifrostProgram.hpp, checked against section 8.6 by its own tests); each tuple is
//     split by analyze_tuple into its register block and two halves, and each half is written as text by the disassembler. The model executes the
//     text, so a word the back end emits that the model does not know fails the test.
//   - Section 8.4: a tuple reads its ports at its start; the block of tuple i (i > 0) writes the results of tuple i - 1, the block of the first
//     tuple those of the last one, at the end of the clause. A block that writes a register its own tuple reads is refused (the order inside the
//     tuple is not described). T (fr) is this tuple's FMA result, T0 (pf) and T1 (pa) the previous tuple's; there are none in the first tuple.
//   - Section 8.5: ul and uh are the low and high words of the tuple's 64-bit FAU value: a uniform slot, a special value, or an embedded constant
//     (the stored value, the FAU index's low nibble ORed into bit 3:0, and for a PC-relative constant the clause address added to the high word).
//   - Section 8.3: each message signals the header's dependency slot when it completes; a later clause that reads or writes its staging registers
//     before a clause header waited for that slot is an error. ATEST needs a slot 6 wait, BLEND slots 6 and 7, from the header of the clause that
//     ran before (the renderer state's waits for the first clause). Checked on the path actually taken, branches included.
//   - Arithmetic: as the Valhall model (FakeMaliIsaValhallCore.hpp): FADD, FMA (and its FMUL alias), FMIN, FMAX with .abs/.neg and .clamp_0_1;
//     FRCP and FRSQ exactly; FROUND and the conversions with their rounding modes; FEXP.f32 from its 8:24 fixed-point source and the float;
//     CSEL.<type>.<cmp> (src0 cmp src1 ? src2 : src3); the integer ALU (AND with .not on its second source); shifts by byte 0 of the count.
//   - LD_ATTR_IMM returns attribute <index> of the thread's vertex; LEA_ATTR(_IMM) returns an address and conversion descriptor that name the
//     record; ST_CVT stores the staging registers into that record (four words with .v4, one without). LD_VAR(_IMM), LD_VAR_FLAT(_IMM) read the
//     fragment's record <index>; LD_VAR_SPECIAL returns z or w.
//   - ATEST returns the coverage (alpha test off) in its staging register and as its result, and records the alpha; ZS_EMIT records the depth and
//     returns the coverage; DISCARD.f32 sets the discarded flag when its comparison holds.
//   - BLEND records the colour of the render target its descriptor names and returns the address of the next clause (the blend shader's return
//     address, which must reach r48). On the blend shader path the shader then writes garbage into r0 to r15 and r48.
//   - TEXC (section 8.8): source 0 is x, source 1 y, source 2 the texture operation descriptor. The model runs the descriptors of single
//     texturing with immediate indices (sampler index = texture index), op 7 (sample), dimension 1D, 2D or 3D with or without the array bit,
//     LOD modes 4 (explicit), 5 (bias, lower clamp zero), 6 (zero) and 7 (computed), result format f32 and write mask 0xF; the staging
//     registers hold, in this order and only when present, z (3D), the 8.8 LOD or bias and the unsigned array index, and receive the four
//     results. It calls `sample` with the coordinates in TGSI order (the layer at y for 1D arrays, at z for 2D arrays, as a float) and the
//     LOD or bias (0 for modes 6 and 7). Which coordinates go in sources and which in staging registers is not in the document: it is the
//     layout of Mesa's Bifrost compiler (see docs/Hardware/Status/Arm/MaliIsa.md).
//   - BRANCHZ.i32.eq src0, uh goes to the address in uh when src0 is zero. The thread ends after a clause whose flow is 0.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"

namespace maliisatest {

class BifrostCore {
 public:
  static constexpr uint32_t kRecordStride = 0x10000;   // LEA_ATTR address: record * stride + vertex ID * 16
  static constexpr uint32_t kAddressHigh = 0xADD0;     // the address's high word
  static constexpr uint32_t kConversion = 0xC0DE0000;  // the conversion descriptor: kConversion | record
  static constexpr uint32_t kAtestDatum = 0x5EED;
  static constexpr uint32_t kBlendDescriptorLo = 0xB1E00000, kBlendDescriptorHi = 0xB1E10000;   // | target

  BifrostCore(const hardware::mali_isa::Codec& codec, uint8_t arch) : codec_(codec), arch_(arch) {}

  // ---- the thread's inputs
  uint32_t r[64] = {};
  std::vector<uint32_t> uniforms;                  // FAU words: slot n is uniforms[2n], uniforms[2n + 1]
  std::vector<std::vector<uint32_t>> attributes;   // attribute index -> 4 words (of the thread's vertex)
  std::vector<std::vector<uint32_t>> records;      // fragment: varying record -> 4 words (interpolated)
  uint32_t frag_z = 0, frag_w = 0;
  bool blend_shader_path = false;
  uint32_t garbage = 0xDEADBEEF;
  uint8_t first_clause_waits = 0;                  // v7: the renderer state's waits before the first clause
  SampleFunction sample;                           // the texels of TEXC (the same function as the reference's)

  // ---- what the thread did
  std::map<uint32_t, std::vector<uint32_t>> stored;   // vertex: record -> words written by ST_CVT
  std::set<uint32_t> flat_reads, smooth_reads;
  uint32_t colour[8][4] = {};
  uint32_t blended = 0;
  uint32_t coverage_at_blend[8] = {};
  bool discarded = false, wrote_depth = false, ended = false;
  uint32_t depth = 0, alpha = 0;
  uint32_t clauses_run = 0;
  std::vector<uint32_t> texc_descriptors;          // every TEXC descriptor run, in order
  std::string error;

  bool run(const uint8_t* bytes, size_t size) {
    drivertest::DmaArena arena;
    List<hardware::mali_isa::bifrost::ProgramClause> program(arena);
    const hardware::mali_isa::bifrost::ProgramDecode d =
        hardware::mali_isa::bifrost::decode_program(::ArrayView<const uint8_t>(bytes, size), program);
    if (d.status != hardware::mali_isa::bifrost::ProgramStatus::Ok) return fail("the program does not decode");
    for (const auto& c : program) clauses_.push_back(c);
    size_t at = 0;
    uint8_t waits = first_clause_waits;
    while (!ended) {
      if (at >= clauses_.size()) return fail("ran past the last clause");
      if (++clauses_run > 10000) return fail("does not end");
      clause_ = at;
      size_t next = at + 1;
      if (!clause(clauses_[at], waits, &next)) return false;
      waits = clauses_[at].clause.header.dependency_wait;
      if (clauses_[at].clause.header.flow_control == 0) ended = true;
      at = next;
    }
    return true;
  }

  void preload_vertex(uint32_t vertex_id, uint32_t instance_id) {
    vertex_id_ = vertex_id;
    instance_id_ = instance_id;
    r[61] = vertex_id;
    r[62] = instance_id;
  }
  void preload_fragment(uint32_t pixel_x, uint32_t pixel_y, bool back_facing, uint32_t coverage) {
    r[59] = (pixel_y << 16) | (pixel_x & 0xFFFF);
    r[58] = back_facing ? 1 : 0;
    r[60] = coverage;
  }

 private:
  struct Line {
    std::string op;
    std::vector<std::string> mods;
    std::vector<std::string> operands;
    bool has(const char* m) const {
      for (const std::string& x : mods)
        if (x == m) return true;
      return false;
    }
  };
  struct Pending {
    uint64_t regs = 0;   // staging registers the message reads or writes
  };

  bool fail(const std::string& what) {
    char at[48];
    snprintf(at, sizeof(at), "clause %zu tuple %u: ", clause_, tuple_);
    error = at + what + (text_.empty() ? "" : " [" + text_ + "]");
    return false;
  }

  static Line split(const std::string& l) {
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
        line.operands.push_back(rest.substr(p, c - p));
        p = c + 2;
      }
    }
    return line;
  }

  // ---- one tuple's sources

  struct Context {
    uint32_t port[3];
    bool port_valid[3];
    uint64_t fau;
    bool fau_valid;
    uint32_t t = 0;              // this tuple's FMA result (fr)
    bool t_valid = false;
    uint32_t t0 = 0, t1 = 0;     // the previous tuple's results
    bool t0_ok = false, t1_ok = false;
    bool previous = false;
    bool fma = true;
  };

  bool value(const Context& x, const std::string& text, uint32_t* out, bool* neg = nullptr, bool* abs = nullptr) {
    std::vector<std::string> parts;
    size_t p = 0;
    while (true) {
      const size_t d = text.find('.', p);
      parts.push_back(text.substr(p, d == std::string::npos ? std::string::npos : d - p));
      if (d == std::string::npos) break;
      p = d + 1;
    }
    const std::string& base = parts[0];
    uint32_t v = 0;
    if (base == "s0" || base == "s1" || base == "s2") {
      const uint32_t k = static_cast<uint32_t>(base[1] - '0');
      if (!x.port_valid[k]) return fail("a source names a port the block does not read");
      v = x.port[k];
    } else if (base == "zr") {
      if (!x.fma) return fail("zr in the ADD half");
      v = 0;
    } else if (base == "fr") {
      if (x.fma || !x.t_valid) return fail("T outside the ADD half");
      v = x.t;
    } else if (base == "pf" || base == "pa") {
      if (!x.previous) return fail("a passthrough in the first tuple");
      if (!(base == "pf" ? x.t0_ok : x.t1_ok)) return fail("a passthrough of a half without a result");
      v = base == "pf" ? x.t0 : x.t1;
    } else if (base == "ul" || base == "uh" || base == "src2") {
      if (!x.fau_valid) return fail("an FAU value the model cannot read");
      v = static_cast<uint32_t>(base == "uh" ? x.fau >> 32 : x.fau);
    } else {
      return fail("a source the model does not know: " + text);
    }
    bool n = false, a = false;
    for (size_t k = 1; k < parts.size(); ++k) {
      const std::string& m = parts[k];
      if (m == "neg") n = true;
      else if (m == "abs") a = true;
      else if (m == "h0") v &= 0xFFFF;
      else if (m == "h1") v >>= 16;
      else if (m == "not") v = ~v;
      else return fail("a source modifier the model does not know: " + text);
    }
    if (!neg && (n || a)) return fail("a float modifier on a source that has none");
    if (neg) *neg = n;
    if (abs) *abs = a;
    *out = v;
    return true;
  }

  bool fsrc(const Context& x, const std::string& text, float* out) {
    uint32_t v;
    bool n, a;
    if (!value(x, text, &v, &n, &a)) return false;
    float f = bitsf(v);
    if (a) f = fabsf(f);
    if (n) f = -f;
    *out = f;
    return true;
  }

  static std::string comparison(const Line& l) {
    for (const std::string& m : l.mods)
      if (m == "eq" || m == "ne" || m == "lt" || m == "le" || m == "gt" || m == "ge") return m;
    return std::string();
  }
  static float clamp(const Line& l, float f) {
    if (!l.has("clamp_0_1")) return f;
    if (isnan(f)) return 0;
    return f < 0 ? 0 : f > 1 ? 1 : f;
  }
  static float round_mode(const Line& l, float f) {
    if (l.has("round_up")) return ceilf(f);
    if (l.has("round_down")) return floorf(f);
    if (l.has("round_zero")) return truncf(f);
    return nearbyintf(f);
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

  // What a message does at the end of the clause.
  struct Message {
    bool present = false;
    Line line;
    std::vector<uint32_t> values;   // the source values, read in the tuple
    std::vector<uint32_t> staging;  // the staging registers it reads, read in the tuple
  };

  // Executes one half; *result is its value (if it has one), *message is filled for a message instruction.
  bool half(Context& x, const Line& l, uint32_t* result, bool* has_result, Message* message, size_t* next) {
    const std::vector<std::string>& o = l.operands;
    auto need = [&](size_t n) { return o.size() >= n ? true : fail("too few operands"); };
    const std::string& op = l.op;
    float a, b, c;
    uint32_t p, q, s, w;
    *has_result = true;
    if (op == "NOP") {
      *has_result = false;
      return true;
    }
    if (op == "FADD" || op == "FMIN" || op == "FMAX" || op == "FMUL") {
      if (!need(2) || !fsrc(x, o[0], &a) || !fsrc(x, o[1], &b)) return false;
      const float res = op == "FADD" ? a + b : op == "FMUL" ? a * b : op == "FMIN" ? fminf(a, b) : fmaxf(a, b);
      *result = fbits(clamp(l, res));
      return true;
    }
    if (op == "FMA") {
      if (!need(3) || !fsrc(x, o[0], &a) || !fsrc(x, o[1], &b) || !fsrc(x, o[2], &c)) return false;
      *result = fbits(clamp(l, fmaf(a, b, c)));
      return true;
    }
    if (op == "FRCP" || op == "FRSQ") {
      if (!need(1) || !fsrc(x, o[0], &a)) return false;
      *result = fbits(op == "FRCP" ? 1.0f / a : 1.0f / sqrtf(a));
      return true;
    }
    if (op == "FROUND") {
      if (!need(1) || !fsrc(x, o[0], &a)) return false;
      *result = fbits(round_mode(l, a));
      return true;
    }
    if (op == "FEXP") {
      if (!need(2) || !value(x, o[0], &p) || !fsrc(x, o[1], &b)) return false;
      float res = exp2f(static_cast<float>(static_cast<double>(static_cast<int32_t>(p)) / 16777216.0));
      if (isnan(b)) res = b;
      else if (isinf(b)) res = b > 0 ? b : 0.0f;
      *result = fbits(res);
      return true;
    }
    if (op == "F32_TO_S32" || op == "F32_TO_U32") {
      if (!need(1) || !fsrc(x, o[0], &a)) return false;
      const double d = round_mode(l, a);
      uint32_t res;
      if (isnan(a)) res = 0;
      else if (op == "F32_TO_S32") res = static_cast<uint32_t>(d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(d));
      else res = d >= 4294967295.0 ? UINT32_MAX : d <= 0 ? 0 : static_cast<uint32_t>(d);
      *result = res;
      return true;
    }
    if (op == "S32_TO_F32" || op == "U32_TO_F32" || op == "U16_TO_F32") {
      if (!need(1) || !value(x, o[0], &p)) return false;
      if (op == "U16_TO_F32") p &= 0xFFFF;
      *result = fbits(op == "S32_TO_F32" ? static_cast<float>(static_cast<int32_t>(p)) : static_cast<float>(p));
      return true;
    }
    if (op == "CSEL") {
      if (!need(4) || l.mods.size() < 2) return fail("a CSEL without type and comparison");
      if (!value(x, o[0], &p) || !value(x, o[1], &q) || !value(x, o[2], &s) || !value(x, o[3], &w)) return false;
      const std::string& type = l.mods[0];
      int cmp;
      if (type == "f32") {
        const float fa = bitsf(p), fb = bitsf(q);
        cmp = isnan(fa) || isnan(fb) ? 2 : fa < fb ? -1 : fa > fb ? 1 : 0;
      } else if (type == "s32") {
        cmp = static_cast<int32_t>(p) < static_cast<int32_t>(q) ? -1 : p == q ? 0 : 1;
      } else if (type == "u32" || type == "i32") {
        cmp = p < q ? -1 : p == q ? 0 : 1;
      } else {
        return fail("a CSEL type the model does not know");
      }
      const std::string which = comparison(l);
      if (which.empty()) return fail("a CSEL without a comparison");
      const bool holds = cmp == 2 ? which == "ne" : compare(which, cmp);
      *result = holds ? s : w;
      return true;
    }
    if (op == "MOV") {
      if (!need(1) || !value(x, o[0], &p)) return false;
      *result = p;
      return true;
    }
    if (op == "IADD" || op == "ISUB" || op == "IMUL" || op == "AND" || op == "OR" || op == "XOR" || op == "LSHIFT" || op == "RSHIFT" ||
        op == "ARSHIFT") {
      if (!need(2) || !value(x, o[0], &p) || !value(x, o[1], &q)) return false;
      const uint32_t count = q & 0xFF;
      uint32_t res = 0;
      if (op == "IADD") res = p + q;
      else if (op == "ISUB") res = p - q;
      else if (op == "IMUL") res = p * q;
      else if (op == "AND") res = p & q;
      else if (op == "OR") res = p | q;
      else if (op == "XOR") res = p ^ q;
      else if (op == "LSHIFT") res = count >= 32 ? 0 : p << count;
      else if (op == "RSHIFT") res = count >= 32 ? 0 : p >> count;
      else res = static_cast<uint32_t>(static_cast<int32_t>(p) >> (count >= 32 ? 31 : count));
      *result = res;
      return true;
    }
    if (op == "IABS" || op == "NOT") {
      if (!need(1) || !value(x, o[0], &p)) return false;
      *result = op == "NOT" ? ~p : static_cast<int32_t>(p) < 0 ? 0u - p : p;
      return true;
    }
    if (op == "DISCARD") {
      *has_result = false;
      if (!need(2) || !fsrc(x, o[0], &a) || !fsrc(x, o[1], &b)) return false;
      const std::string cmp = comparison(l);
      if (cmp.empty()) return fail("a DISCARD without a comparison");
      const bool holds = isnan(a) || isnan(b) ? cmp == "ne" : compare(cmp, a < b ? -1 : a > b ? 1 : 0);
      if (holds) discarded = true;
      return true;
    }
    if (op == "BRANCHZ") {
      *has_result = false;
      if (!need(2) || !l.has("i32") || !l.has("eq") || !value(x, o[0], &p) || !value(x, o[1], &q)) return fail("a branch the model does not know");
      if (p == 0) {
        size_t target = clauses_.size();
        for (size_t k = 0; k < clauses_.size(); ++k)
          if (clauses_[k].offset == q) target = k;
        if (target == clauses_.size()) return fail("a branch to an address that is not a clause");
        *next = target;
      }
      return true;
    }
    // Messages: the sources now, the effect at the end of the clause.
    static const char* kMessages[] = {"LD_ATTR_IMM", "LEA_ATTR_IMM", "LEA_ATTR", "ST_CVT", "LD_VAR_IMM", "LD_VAR", "LD_VAR_FLAT_IMM", "LD_VAR_FLAT",
                                      "LD_VAR_SPECIAL", "ATEST", "ZS_EMIT", "BLEND", "TEXC"};
    for (const char* m : kMessages) {
      if (op != m) continue;
      if (o.empty() || o[0] != "@sr") return fail("a message without its staging range");
      message->present = true;
      message->line = l;
      for (size_t k = 1; k < o.size(); ++k) {
        if (o[k][0] == '#') {
          message->values.push_back(static_cast<uint32_t>(strtoul(o[k].c_str() + 1, nullptr, 0)));
          continue;
        }
        if (!value(x, o[k], &p)) return false;
        message->values.push_back(p);
      }
      *has_result = op == "ATEST" || op == "BLEND";
      *result = 0;   // set when the message completes
      return true;
    }
    return fail("an instruction the model does not know");
  }

  bool clause(const hardware::mali_isa::bifrost::ProgramClause& pc, uint8_t waits, size_t* next) {
    namespace bf = hardware::mali_isa::bifrost;
    const bf::Clause& c = pc.clause;
    const bf::ClauseHeader& h = c.header;
    for (uint32_t s = 0; s < 8; ++s)
      if ((waits >> s) & 1) pending_[s] = Pending{};
    uint64_t pending = 0;
    for (const Pending& p : pending_) pending |= p.regs;

    bf::ConstantMode modes[bf::kMaxConstantSlots];
    if (!bf::constant_modes(c, modes)) return fail("invalid constant markers");
    uint32_t t0 = 0, t1 = 0;
    bool t0_valid = false, t1_valid = false;
    uint32_t last_fma = 0, last_add = 0;
    bool last_fma_valid = false, last_add_valid = false;
    bf::RegisterBlock first_block;
    Message message;
    uint32_t message_tuple = 0;
    bool atest = false, blend = false;
    for (uint32_t i = 0; i < c.tuple_count; ++i) {
      tuple_ = i;
      text_.clear();
      const bf::TupleInfo t = bf::analyze_tuple(codec_, arch_, c.tuples[i], i == 0);
      if (t.block_error != bf::BlockError::None) return fail("a register block that does not decode");
      if (!t.fma.valid || !t.add.valid) return fail("a half that does not decode");
      if (i == 0) first_block = t.block;
      Context x;
      for (uint32_t p = 0; p < 3; ++p) {
        x.port_valid[p] = t.block.read[p] != bf::kNoRegister;
        x.port[p] = x.port_valid[p] ? r[t.block.read[p]] : 0;
        if (x.port_valid[p] && ((pending >> t.block.read[p]) & 1)) return fail("reads a register a pending message still owns");
      }
      x.fau_valid = fau(pc, modes, t.block.fau_idx, &x.fau);
      x.previous = i > 0;
      x.t0 = t0;
      x.t1 = t1;
      x.t0_ok = t0_valid;
      x.t1_ok = t1_valid;
      uint32_t fma_result = 0, add_result = 0;
      bool fma_has = false, add_has = false;
      size_t branch = *next;
      for (uint32_t u = 0; u < 2; ++u) {
        const bf::HalfInfo& hi = u == 0 ? t.fma : t.add;
        char buffer[160];
        hardware::mali_isa::TextWriter w(::ArrayView<char>(buffer, sizeof(buffer)));
        if (!hardware::mali_isa::format_instruction(codec_, arch_, hi.decoded, w)) return fail("a half that has no text form");
        text_ = std::string(w.text().data(), w.text().size());
        const Line l = split(text_);
        x.fma = u == 0;
        Message m;
        uint32_t res = 0;
        bool has = false;
        if (!half(x, l, &res, &has, &m, &branch)) return false;
        if (u == 0) {
          fma_result = res;
          fma_has = has;
          x.t = res;
          x.t_valid = has;
        } else {
          add_result = res;
          add_has = has;
        }
        if (m.present) {
          if (message.present) return fail("two messages in one clause");
          message = m;
          message_tuple = i;
          atest = l.op == "ATEST";
          blend = l.op == "BLEND";
          // The staging registers a message reads, read now.
          uint32_t n = 0;
          if (!staging_reads(l, message.values, &n)) return false;
          for (uint32_t k = 0; k < n; ++k) {
            const uint32_t reg = h.staging_register + k;
            if (reg >= 64) return fail("a staging range past r63");
            if ((pending >> reg) & 1) return fail("a staging register a pending message still owns");
            message.staging.push_back(r[reg]);
          }
        }
      }
      if (branch != *next) {
        if (i + 1 != c.tuple_count) return fail("a branch outside the last tuple");
        *next = branch;
      }
      // The block writes the previous tuple's results (the first block: the last tuple's, at the end of the clause).
      if (i > 0) {
        if (!write(t.block, t0, t0_valid, t1, t1_valid, t.block, pending)) return false;
      }
      t0 = fma_result;
      t1 = add_result;
      t0_valid = fma_has;
      t1_valid = add_has;
      last_fma = fma_result;
      last_add = add_result;
      last_fma_valid = fma_has;
      last_add_valid = add_has;
    }
    tuple_ = c.tuple_count;
    // The waits ATEST and BLEND need from the clause before (section 8.3).
    if ((atest || blend) && (waits & 0x40) == 0) return fail("ATEST or BLEND without the slot 6 wait");
    if (blend && (waits & 0x80) == 0) return fail("BLEND without the slot 7 wait");
    (void)message_tuple;
    if (message.present && !complete(pc, message, &last_add, h)) return false;
    if (message.present && message.line.op == "ATEST") last_add_valid = true;
    bf::RegisterBlock none;
    if (!write(first_block, last_fma, last_fma_valid, last_add, last_add_valid, none, pending)) return false;
    if (blend && blend_shader_path) {
      // The blend shader returns to r48: BLEND's result must be there.
      const uint32_t back = static_cast<uint32_t>(clause_ + 1 < clauses_.size() ? clauses_[clause_ + 1].offset : 0xFFFFFFFF);
      if (r[48] != back) return fail("BLEND's return address is not in r48");
      for (uint32_t k = 0; k < 16; ++k) r[k] = garbage + k;
      r[48] = garbage;
    }
    // The message's staging registers stay owned until a header waits for its slot.
    if (message.present && message.line.op != "DISCARD") {
      if (h.dependency_slot > 7) return fail("bad slot");
      pending_[h.dependency_slot].regs |= message_regs_;
    }
    return true;
  }

  // Writes a block's two results; refuses a write of a register the same tuple read through a port (`reads`), or of a pending register.
  bool write(const hardware::mali_isa::bifrost::RegisterBlock& b, uint32_t fma, bool fma_valid, uint32_t add, bool add_valid,
             const hardware::mali_isa::bifrost::RegisterBlock& reads, uint64_t pending) {
    namespace bf = hardware::mali_isa::bifrost;
    auto one = [&](const bf::RegisterWrite& w, uint32_t v, bool valid) {
      if (!w.used()) return true;
      if (!valid) return fail("a block writes a result the tuple does not have");
      for (uint8_t p : reads.read)
        if (p == w.reg) return fail("a block writes a register its own tuple reads");
      if ((pending >> w.reg) & 1) return fail("writes a register a pending message still owns");
      if (w.part == bf::Part::Full) r[w.reg] = v;
      else if (w.part == bf::Part::Low) r[w.reg] = (r[w.reg] & 0xFFFF0000u) | (v & 0xFFFF);
      else r[w.reg] = (r[w.reg] & 0xFFFF) | (v << 16);
      return true;
    };
    return one(b.fma, fma, fma_valid) && one(b.add, add, add_valid);
  }

  bool fau(const hardware::mali_isa::bifrost::ProgramClause& pc, const hardware::mali_isa::bifrost::ConstantMode* modes, uint8_t idx, uint64_t* out) {
    namespace bf = hardware::mali_isa::bifrost;
    const Optional<bf::FauRef> ref = bf::decode_fau(idx);
    if (!ref.has_value()) return false;
    const bf::FauRef& f = ref.value();
    if (f.kind == bf::FauKind::Uniform) {
      if (2u * f.index + 1 >= uniforms.size()) return false;
      *out = uint64_t{uniforms[2u * f.index]} | uint64_t{uniforms[2u * f.index + 1]} << 32;
      return true;
    }
    if (f.kind == bf::FauKind::Special) {
      if (f.index == bf::special::kZero) *out = 0;
      else if (f.index == bf::special::kAtestDatum) *out = kAtestDatum;
      else if (f.index >= bf::special::kBlendDescriptor0 && f.index < bf::special::kBlendDescriptor0 + 8)
        *out = uint64_t{kBlendDescriptorLo | (f.index - 8u)} | uint64_t{kBlendDescriptorHi | (f.index - 8u)} << 32;
      else return false;
      return true;
    }
    const uint32_t held = pc.clause.constant_count == 0 && bf::carries_ec0(pc.clause.tuple_count) ? 1 : pc.clause.constant_count;
    if (f.index >= held) return false;
    uint64_t v = bf::logical_constant(pc.clause.constants[f.index], modes[f.index]);
    if (modes[f.index] == bf::ConstantMode::PcHi) v += uint64_t{pc.offset} << 32;
    else if (modes[f.index] != bf::ConstantMode::Absolute) return false;
    *out = v | f.low_nibble;
    return true;
  }

  // The fields of a TEXC descriptor the model runs (anything else is refused).
  struct Texc {
    uint32_t sampler = 0, dimension = 0, lod = 0;
    bool array = false;
    uint32_t inputs = 0;   // staging registers read: z, LOD or bias, array index
  };
  bool texc(uint32_t d, Texc* t) {
    if (((d >> 11) & 1) == 0) return fail("a TEXC descriptor without immediate indices");
    t->sampler = d & 15;
    if (((d >> 4) & 0x7F) != t->sampler) return fail("a TEXC whose texture index is not its sampler index");
    if (((d >> 12) & 7) != 7) return fail("a TEXC op the model does not run (not sample)");
    if ((d >> 15) & 1) return fail("a TEXC with texel offsets");
    if ((d >> 16) & 1) return fail("a TEXC with a shadow reference");
    if ((d >> 23) & 1) return fail("a TEXC descriptor with bit 23 set");
    t->array = ((d >> 17) & 1) != 0;
    t->dimension = (d >> 18) & 3;
    if (t->dimension == 0) return fail("a cube TEXC");
    if (t->dimension == 3 && t->array) return fail("a 3D array TEXC");
    t->lod = (d >> 20) & 7;
    if (t->lod < 4) return fail("a TEXC LOD mode the model does not run");
    if (((d >> 24) & 15) != 4) return fail("a TEXC result format other than f32");
    if ((d >> 28) != 15) return fail("a TEXC write mask other than 0xF");
    t->inputs = (t->dimension == 3 ? 1u : 0u) + (t->lod == 4 || t->lod == 5 ? 1u : 0u) + (t->array ? 1u : 0u);
    return true;
  }

  bool staging_reads(const Line& l, const std::vector<uint32_t>& values, uint32_t* n) {
    *n = 0;
    if (l.op == "ST_CVT") *n = l.has("v4") ? 4 : 1;
    if (l.op == "BLEND") *n = 4;
    if (l.op == "TEXC") {
      if (values.size() != 3) return fail("a TEXC the model does not know");
      Texc t;
      if (!texc(values[2], &t)) return false;
      *n = t.inputs;
    }
    return true;
  }

  // The effect of the clause's message; *add is the result it writes through the register block (ATEST: the coverage, BLEND: the return address).
  bool complete(const hardware::mali_isa::bifrost::ProgramClause& pc, const Message& m, uint32_t* add, const hardware::mali_isa::bifrost::ClauseHeader& h) {
    const Line& l = m.line;
    const std::vector<uint32_t>& v = m.values;
    const uint32_t sr = h.staging_register;
    message_regs_ = 0;
    auto own = [&](uint32_t first, uint32_t n) {
      for (uint32_t k = 0; k < n; ++k) message_regs_ |= uint64_t{1} << ((first + k) & 63);
    };
    auto put = [&](uint32_t n, const uint32_t* words) {
      if (sr + n > 64) return fail("a staging range past r63");
      for (uint32_t k = 0; k < n; ++k) r[sr + k] = words[k];
      own(sr, n);
      return true;
    };
    const std::string& op = l.op;
    if (op == "LD_ATTR_IMM") {
      if (v.size() != 3 || !l.has("v4") || !l.has("f32")) return fail("an LD_ATTR_IMM the model does not know");
      if (v[0] != vertex_id_ || v[1] != instance_id_) return fail("LD_ATTR_IMM without the vertex and instance IDs");
      if (v[2] >= attributes.size() || attributes[v[2]].size() != 4) return fail("an attribute the test did not set");
      return put(4, attributes[v[2]].data());
    }
    if (op == "LEA_ATTR_IMM" || op == "LEA_ATTR") {
      if (v.size() != 3) return fail("a LEA_ATTR the model does not know");
      if (v[0] != vertex_id_ || v[1] != instance_id_) return fail("LEA_ATTR without the vertex and instance IDs");
      const uint32_t words[3] = {v[2] * kRecordStride + vertex_id_ * 16, kAddressHigh, kConversion | v[2]};
      return put(3, words);
    }
    if (op == "ST_CVT") {
      if (v.size() != 3) return fail("an ST_CVT the model does not know");
      const uint32_t record = v[0] / kRecordStride;
      if (v[0] != record * kRecordStride + vertex_id_ * 16 || v[1] != kAddressHigh || v[2] != (kConversion | record))
        return fail("ST_CVT without a LEA_ATTR address");
      if (stored.count(record)) return fail("a record stored twice");
      stored[record] = m.staging;
      own(sr, static_cast<uint32_t>(m.staging.size()));
      return true;
    }
    if (op == "LD_VAR_IMM" || op == "LD_VAR" || op == "LD_VAR_FLAT_IMM" || op == "LD_VAR_FLAT") {
      const bool flat = op == "LD_VAR_FLAT_IMM" || op == "LD_VAR_FLAT";
      if (!l.has("v4") || (flat ? !l.has("auto") : !(l.has("f32") && l.has("center") && l.has("store"))))
        return fail("a varying load the model does not know");
      if (!flat && (v.empty() || v[0] != 0)) return fail("a centre load without a zero sample source");
      const uint32_t record = v.back();
      if (record >= records.size() || records[record].size() != 4) return fail("a varying record the test did not set");
      (flat ? flat_reads : smooth_reads).insert(record);
      return put(4, records[record].data());
    }
    if (op == "LD_VAR_SPECIAL") {
      if (v.size() != 1 || v[0] != 0) return fail("LD_VAR_SPECIAL without a zero sample source");
      uint32_t word;
      if (l.has("frag_z")) word = frag_z;
      else if (l.has("frag_w")) word = frag_w;
      else return fail("a special varying the model does not know");
      return put(1, &word);
    }
    if (op == "ATEST") {
      if (v.size() != 3 || v[2] != kAtestDatum) return fail("ATEST without the ATEST datum");
      alpha = v[1];
      *add = v[0];
      return put(1, &v[0]);
    }
    if (op == "ZS_EMIT") {
      if (v.size() != 3 || !l.has("z")) return fail("a ZS_EMIT the model does not know");
      depth = v[0];
      wrote_depth = true;
      return put(1, &v[2]);
    }
    if (op == "BLEND") {
      if (v.size() != 3) return fail("a BLEND the model does not know");
      const uint32_t rt = v[1] & 0xFFFF;
      if ((v[1] & 0xFFFF0000u) != kBlendDescriptorLo || v[2] != (kBlendDescriptorHi | rt) || rt >= 8) return fail("BLEND without a blend descriptor");
      if (m.staging.size() != 4) return fail("BLEND without four colour registers");
      for (uint32_t k = 0; k < 4; ++k) colour[rt][k] = m.staging[k];
      coverage_at_blend[rt] = v[0];
      blended |= 1u << rt;
      own(sr, 4);
      *add = static_cast<uint32_t>(clause_ + 1 < clauses_.size() ? clauses_[clause_ + 1].offset : 0xFFFFFFFF);
      (void)pc;
      return true;
    }
    if (op == "TEXC") {
      if (v.size() != 3 || l.has("skip")) return fail("a TEXC the model does not know");
      Texc t;
      if (!texc(v[2], &t)) return false;
      if (m.staging.size() != t.inputs) return fail("TEXC staging registers not read");
      float coords[4] = {bitsf(v[0]), t.dimension > 1 ? bitsf(v[1]) : 0.0f, 0, 0};
      uint32_t k = 0;
      if (t.dimension == 3) coords[2] = bitsf(m.staging[k++]);
      float bias = 0;
      if (t.lod == 4 || t.lod == 5) {
        const uint32_t w = m.staging[k++];
        if (w >> 16 != 0) return fail(t.lod == 5 ? "a TEXC bias with a lower clamp" : "a TEXC LOD with high bits set");
        bias = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(w))) / 256.0f;
      }
      if (t.array) coords[t.dimension == 1 ? 1 : 2] = static_cast<float>(m.staging[k++]);
      if (!sample) return fail("a texture operation without a sample function");
      float rgba[4];
      sample(t.sampler, coords, bias, rgba);
      uint32_t words[4];
      for (uint32_t c = 0; c < 4; ++c) words[c] = fbits(rgba[c]);
      texc_descriptors.push_back(v[2]);
      return put(4, words);
    }
    return fail("a message the model does not know");
  }

  const hardware::mali_isa::Codec& codec_;
  uint8_t arch_;
  uint32_t vertex_id_ = 0, instance_id_ = 0;
  std::vector<hardware::mali_isa::bifrost::ProgramClause> clauses_;
  Pending pending_[8];
  uint64_t message_regs_ = 0;
  size_t clause_ = 0;
  uint32_t tuple_ = 0;
  std::string text_;
};

}  // namespace maliisatest
