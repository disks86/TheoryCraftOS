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


// The TGSI to RDNA 3 compiler (Rdna3Compiler.hpp): a port of the GCN3 compiler (Gcn/GcnCompiler.cpp) to graphics 11. What differs: wave32 (masks in
// one SGPR, exec_lo), the encodings (FMA for MAD: graphics 11 has no v_mad_f32), the NGG wrapper of the vertex shader (the primitive export,
// the ES lanes, the parameters stored to the attribute ring before the position export, as Mesa's ac_nir_lower_ngg does on GFX11 with its
// attribute-ring wait), and interpolation through lds_param_load and v_interp_p10 / p2 in whole quad mode.
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"

namespace rdna3 {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiSrc;

namespace {

constexpr uint32_t kScratch = 12;              // vector registers for intermediate values (8) and the staged result of an instruction (4)
constexpr uint32_t kStage = 8;
constexpr uint32_t kMaxDepth = 8;              // nesting of IF
constexpr uint32_t kSgprLimit = 106;   // (s106 is VCC_LO)
constexpr uint32_t kOwnAttributes = 8, kOwnSamplers = 4;   // the descriptors a shader keeps in registers of their own (more: one shared set, loaded before each use)
constexpr float kInvTwoPi = 0.15915494309189533577f;
constexpr uint32_t kDepctrVaVdst0 = 0x0FFF;   // s_waitcnt_depctr: va_vdst 0, the other counters not waited for
constexpr uint32_t kLane = 6, kSubgroupIndex = 7, kVertexIndex = 5;   // the vertex shader's wrapper registers and the hardware's vertex index

inline uint32_t popcount4(uint32_t m) { return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1); }

// An operand of a vector instruction for one component: where it is and its source modifiers.
struct Opd {
  Src src;
  bool neg = false, abs = false;
  bool is_vgpr = false;
  bool is_sgpr = false;           // a scalar register (not an inline constant or a literal)
};

class Compiler {
 public:
  Compiler(const TgsiShader& s, Code& c, ShaderInfo* info, uint32_t color_targets) : s_(s), c_(c), info_(info), color_targets_(color_targets) {}
  bool run(const char** error);

 private:
  bool fail(const char* why) {
    if (!error_) error_ = why;
    return false;
  }
  // A temporary has registers only when the shader uses it (temp_slot_): a producer may declare a range far larger than one shader touches.
  uint32_t temp_reg(uint32_t index, uint32_t comp) const { return temp_base_ + 4 * temp_slot_[index] + comp; }
  uint32_t in_reg(uint32_t index, uint32_t comp) const { return in_base_ + 4 * index + comp; }
  uint32_t out_reg(uint32_t index, uint32_t comp) const { return out_base_ + 4 * index + comp; }
  uint32_t new_scratch() {
    if (scratch_used_ >= kStage) {
      fail("an instruction needs too many intermediate registers");
      return scratch_base_;
    }
    return scratch_base_ + scratch_used_++;
  }
  bool alloc_sgpr(uint32_t count, uint32_t align, uint32_t* out) {
    sgpr_next_ = (sgpr_next_ + align - 1) / align * align;
    if (sgpr_next_ + count > kSgprLimit) [[unlikely]] return fail("out of scalar registers");
    *out = sgpr_next_;
    sgpr_next_ += count;
    return true;
  }

  // operands and the vector instruction emitters (all in the VOP3 forms, whose operands are legalized here)
  Opd operand(const TgsiSrc& s, uint32_t comp);
  static Opd vreg_operand(uint32_t reg);
  static Opd constant(float value);
  void legalize(Opd* ops, uint32_t count);
  static Mods mods_of(const Opd* ops, uint32_t count, bool clamp = false);
  void v_mov(uint32_t d, Opd a);
  void f1(Vop1 op, uint32_t d, Opd a);
  void f2(Vop2 op, uint32_t d, Opd a, Opd b);
  void f3(Vop3 op, uint32_t d, Opd a, Opd b, Opd c);
  void compare(Vopc op, uint32_t sdst, Opd a, Opd b);
  void select(uint32_t d, Opd if_false, Opd if_true, uint32_t mask_pair);
  void set_bool(uint32_t d, Vopc op, Opd a, Opd b);
  static Opd integer(int32_t value);
  void set_mask(uint32_t d, Vopc op, Opd a, Opd b);
  void mul_lo(uint32_t d, Opd a, Opd b, bool high = false);
  void clamp01(uint32_t d);

  // Graphics 11 hazards (Mesa's aco_insert_NOPs): after the scalar unit writes EXEC, every vector write in flight lands before the next vector
  // instruction (VALUPartialForwardingHazard); on 11.5 an export sequence drops the wave's priority and leaves two NOPs after it
  // (required_export_priority, a workaround the hardware needs to keep exports from starving).
  void exec_written() { c_.sopp(Sopp::s_waitcnt_depctr, kDepctrVaVdst0); }
  void after_exports(bool before_endpgm) {
    c_.sopp(Sopp::s_setprio, 0);
    if (!before_endpgm) c_.sopk(Sopk::s_waitcnt_expcnt, kCodeNull, 0);
    c_.sopp(Sopp::s_nop, 0);
    c_.sopp(Sopp::s_nop, 0);
    if (!before_endpgm) c_.sopp(Sopp::s_setprio, 2);
  }

  bool analyze();
  bool prologue();
  bool body();
  bool epilogue();
  bool instruction(const TgsiInst& i);
  bool tex(const TgsiInst& i);
  bool dot(const TgsiInst& i, uint32_t n);
  bool cross(const TgsiInst& i);
  bool kill(const TgsiInst& i);
  bool control(const TgsiInst& i);
  bool scalar(const TgsiInst& i);
  bool componentwise(const TgsiInst& i);
  // The destination of the instruction in progress: the register of a component, staged in scratch when the instruction reads the register it writes.
  void begin_dest(const TgsiInst& i);
  uint32_t dreg(const TgsiInst& i, uint32_t comp) const;
  void finish_dest(const TgsiInst& i);

  const TgsiShader& s_;
  Code& c_;
  ShaderInfo* info_;
  const char* error_ = nullptr;

  uint32_t in_base_ = 0, temp_base_ = 0, out_base_ = 0, scratch_base_ = 0, vgpr_total_ = 0;
  uint32_t sgpr_next_ = 0;
  uint32_t scratch_used_ = 0;
  uint32_t const_sgpr_[TgsiShader::kMaxConsts] = {};
  bool const_used_[TgsiShader::kMaxConsts] = {};
  bool in_used_[TgsiShader::kMaxInputs] = {};
  bool temp_used_[TgsiShader::kMaxTemps] = {};
  uint32_t temp_slot_[TgsiShader::kMaxTemps] = {};
  uint32_t temps_used_ = 0;
  bool sampler_used_[TgsiShader::kMaxSamplers] = {};
  uint32_t image_sgpr_[TgsiShader::kMaxSamplers] = {}, sampler_sgpr_[TgsiShader::kMaxSamplers] = {}, vbuf_sgpr_[TgsiShader::kMaxInputs] = {};
  // A shader that reads more than kOwnAttributes vertex inputs or kOwnSamplers textures has no scalar registers to keep every descriptor in: it has one set of registers for
  // them, loaded from the table before each fetch or lookup.
  bool shared_descriptors_ = false;
  bool uses_kill_ = false;
  uint32_t live_ = 0;                    // the lanes not killed (and, with wqm_body_, not helper lanes)
  // A pixel shader that samples textures runs its whole body in whole quad mode, as ACO does: the helper lanes compute every value, so the
  // implicit derivatives of a coordinate the body computes are right in partly covered quads. The exact lanes are live_; they are the only
  // ones left at the exports.
  bool wqm_body_ = false;
  uint32_t color_targets_ = 1;           // (FS_COLOR0_WRITES_ALL_CBUFS: the exports of COLOR[0])
  // EXEC &= the quads of live_ (pair_b_ is the scratch register: free between instructions)
  void exec_to_live_quads() {
    c_.sop1(Sop1::s_wqm_b32, pair_b_, sgpr(live_));
    c_.sop2(Sop2::s_and_b32, kCodeExecLo, exec(), sgpr(pair_b_));
    exec_written();
  }
  uint32_t pair_a_ = 0, pair_b_ = 0;     // SGPRs for masks (wave32: one register a mask)
  uint32_t const_base_ = 0, table_base_ = 0;
  // The vertex shader's NGG wrapper: every lane that started, the ES lanes, scratch, the attribute ring's descriptor (four SGPRs).
  uint32_t all_lanes_ = 0, es_lanes_ = 0, ngg_tmp_ = 0, ring_desc_ = 0;
  uint32_t skip_es_ = 0;                 // the branch over the ES part when a wave has no ES lanes
  uint32_t params_ = 0;
  uint32_t input_attr_[TgsiShader::kMaxInputs] = {};
  struct Branch {
    uint32_t if_branch, else_branch;
    uint32_t save, then;                 // SGPR pairs
    bool has_else;
  };
  Branch stack_[kMaxDepth] = {};
  uint32_t depth_ = 0;
  uint32_t cf_pairs_[kMaxDepth][2] = {};
  bool param_ = false;
  uint32_t max_depth_ = 0;
  bool staged_ = false;
};

// ---- operands ------------------------------------------------------------------------------------------------------------------------------------------------------------

Opd Compiler::vreg_operand(uint32_t reg) {
  Opd o;
  o.src = vgpr(reg);
  o.is_vgpr = true;
  return o;
}

Opd Compiler::constant(float value) {
  Opd o;
  o.src = imm_float(value);
  return o;
}

Opd Compiler::operand(const TgsiSrc& s, uint32_t comp) {
  const uint32_t sw = s.swizzle[comp & 3];
  Opd o;
  switch (s.file) {
    case TgsiFile::Temp: o = vreg_operand(temp_reg(s.index, sw)); break;
    case TgsiFile::In: o = vreg_operand(in_reg(s.index, sw)); break;
    case TgsiFile::Const:
      o.src = sgpr(const_sgpr_[s.index] + sw);
      o.is_sgpr = true;
      break;
    case TgsiFile::Imm: {
      float v = s.index < s_.immediates.count() ? s_.immediates[s.index].value[sw] : 0.0f;
      if (s.absolute && v < 0) v = -v;
      if (s.negate) v = -v;
      return constant(v);       // (the modifiers are part of the value)
    }
    default:
      fail("a source that is not a register");
      return o;
  }
  o.neg = s.negate;
  o.abs = s.absolute;
  return o;
}

// Makes the operands usable by one VOP3 instruction: no literal, and at most one scalar register (the constant bus carries one scalar value): the others go through a vector register.
void Compiler::legalize(Opd* ops, uint32_t count) {
  uint32_t scalar_code = 0xFFFF;
  for (uint32_t i = 0; i < count; ++i) {
    Opd& o = ops[i];
    if (o.is_vgpr) continue;
    bool move = o.src.literal;
    if (o.is_sgpr) {
      if (scalar_code == 0xFFFF) scalar_code = o.src.code;
      else if (scalar_code != o.src.code) move = true;
    }
    if (move) {
      const uint32_t t = new_scratch();
      c_.vop1(Vop1::v_mov_b32, t, o.src);
      const bool neg = o.neg, abs = o.abs;
      o = vreg_operand(t);
      o.neg = neg;
      o.abs = abs;
    }
  }
}

Mods Compiler::mods_of(const Opd* ops, uint32_t count, bool clamp) {
  Mods m;
  for (uint32_t i = 0; i < count; ++i) {
    if (ops[i].neg) m.neg = static_cast<uint8_t>(m.neg | (1u << i));
    if (ops[i].abs) m.abs = static_cast<uint8_t>(m.abs | (1u << i));
  }
  m.clamp = clamp;
  return m;
}

void Compiler::v_mov(uint32_t d, Opd a) {
  if (!a.neg && !a.abs) {
    c_.vop1(Vop1::v_mov_b32, d, a.src);
    return;
  }
  Opd two[2] = {a, a};
  legalize(two, 2);       // (both operands are the same scalar or none)
  c_.vop3_of(Vop2::v_max_f32, d, two[0].src, two[1].src, mods_of(two, 2));       // max(x, x) with the modifiers applied to both
}

void Compiler::f1(Vop1 op, uint32_t d, Opd a) {
  legalize(&a, 1);
  c_.vop3_of(op, d, a.src, mods_of(&a, 1));
}

void Compiler::f2(Vop2 op, uint32_t d, Opd a, Opd b) {
  Opd ops[2] = {a, b};
  legalize(ops, 2);
  c_.vop3_of(op, d, ops[0].src, ops[1].src, mods_of(ops, 2));
}

void Compiler::f3(Vop3 op, uint32_t d, Opd a, Opd b, Opd c) {
  Opd ops[3] = {a, b, c};
  legalize(ops, 3);
  c_.vop3(op, d, ops[0].src, ops[1].src, ops[2].src, mods_of(ops, 3));
}

void Compiler::compare(Vopc op, uint32_t sdst, Opd a, Opd b) {
  Opd ops[2] = {a, b};
  legalize(ops, 2);
  c_.vop3_of(op, sdst, ops[0].src, ops[1].src, mods_of(ops, 2));
}

// d = mask ? if_true : if_false, the mask in the SGPR pair `mask_pair` (the select operands are vector registers or inline constants: the mask takes the constant bus)
void Compiler::select(uint32_t d, Opd if_false, Opd if_true, uint32_t mask_pair) {
  Opd ops[2] = {if_false, if_true};
  for (Opd& o : ops) {
    if (!o.is_vgpr && (o.is_sgpr || o.src.literal)) {
      const uint32_t t = new_scratch();
      c_.vop1(Vop1::v_mov_b32, t, o.src);
      const bool neg = o.neg, abs = o.abs;
      o = vreg_operand(t);
      o.neg = neg;
      o.abs = abs;
    }
  }
  c_.vop3_of(Vop2::v_cndmask_b32, d, ops[0].src, ops[1].src, sgpr(mask_pair), mods_of(ops, 2));
}

void Compiler::set_bool(uint32_t d, Vopc op, Opd a, Opd b) {
  compare(op, kCodeVccLo, a, b);
  select(d, constant(0.0f), constant(1.0f), kCodeVccLo);
}

// An integer as an operand, and a comparison's result as a mask: all ones where it holds, zero where it does not.
Opd Compiler::integer(int32_t value) {
  Opd o;
  o.src = imm_int(value);
  return o;
}

void Compiler::set_mask(uint32_t d, Vopc op, Opd a, Opd b) {
  compare(op, kCodeVccLo, a, b);
  select(d, integer(0), integer(-1), kCodeVccLo);
}

// The low (or the high) 32 bits of an unsigned product (a VOP3 instruction of two operands).
void Compiler::mul_lo(uint32_t d, Opd a, Opd b, bool high) {
  Opd ops[2] = {a, b};
  legalize(ops, 2);
  c_.vop3(high ? Vop3::v_mul_hi_u32 : Vop3::v_mul_lo_u32, d, ops[0].src, ops[1].src, Src(), mods_of(ops, 2));
}

void Compiler::clamp01(uint32_t d) {
  c_.vop3_of(Vop2::v_max_f32, d, vgpr(d), vgpr(d), Mods{0, 0, true, 0});
}

// ---- destinations --------------------------------------------------------------------------------------------------------------------------------------------------------

void Compiler::begin_dest(const TgsiInst& i) {
  staged_ = false;
  if (popcount4(i.dst.mask) < 2) return;
  for (uint32_t k = 0; k < i.src_count; ++k)
    if (i.src[k].file == i.dst.file && i.src[k].index == i.dst.index) staged_ = true;
}

uint32_t Compiler::dreg(const TgsiInst& i, uint32_t comp) const {
  if (staged_) return scratch_base_ + kStage + comp;
  return i.dst.file == TgsiFile::Out ? out_reg(i.dst.index, comp) : temp_reg(i.dst.index, comp);
}

void Compiler::finish_dest(const TgsiInst& i) {
  for (uint32_t comp = 0; comp < 4; ++comp) {
    if (!(i.dst.mask >> comp & 1)) continue;
    if (i.dst.saturate) clamp01(dreg(i, comp));
    if (staged_) c_.vop1(Vop1::v_mov_b32, i.dst.file == TgsiFile::Out ? out_reg(i.dst.index, comp) : temp_reg(i.dst.index, comp), vgpr(dreg(i, comp)));
  }
  staged_ = false;
}

// ---- analysis and prologue / epilogue -------------------------------------------------------------------------------------------------------------------------------

bool Compiler::analyze() {
  if (s_.temps > TgsiShader::kMaxTemps) [[unlikely]] return fail("too many temporaries");
  uint32_t depth = 0;
  for (uint64_t n = 0; n < s_.instructions.count(); ++n) {
    const TgsiInst& i = s_.instructions[n];
    for (uint32_t k = 0; k < i.src_count; ++k) {
      const TgsiSrc& src = i.src[k];
      if (src.file == TgsiFile::In) {
        if (src.index >= s_.inputs) [[unlikely]] return fail("an input that is not declared");
        in_used_[src.index] = true;
      } else if (src.file == TgsiFile::Const) {
        if (src.index >= TgsiShader::kMaxConsts) [[unlikely]] return fail("constant row out of range");
        const_used_[src.index] = true;
        if (static_cast<uint32_t>(src.index) + 1u > info_->const_rows) info_->const_rows = static_cast<uint32_t>(src.index) + 1u;
      } else if (src.file == TgsiFile::Temp) {
        if (src.index >= s_.temps) [[unlikely]] return fail("a temporary that is not declared");
        temp_used_[src.index] = true;
      } else if (src.file == TgsiFile::Imm && src.index >= s_.immediates.count()) [[unlikely]] {
        return fail("an immediate that is not declared");
      }
    }
    if (i.dst.file == TgsiFile::Temp && i.dst.index >= s_.temps) [[unlikely]] return fail("a temporary that is not declared");
    if (i.dst.file == TgsiFile::Temp) temp_used_[i.dst.index] = true;
    if (i.dst.file == TgsiFile::Out && i.dst.index >= s_.outputs) [[unlikely]] return fail("an output that is not declared");
    if (i.op == TgsiOp::Tex || i.op == TgsiOp::Txb || i.op == TgsiOp::Txl) {
      if (!s_.fragment) [[unlikely]] return fail("texture sampling in a vertex shader");
      if (i.sampler >= abi::kMaxSamplers) [[unlikely]] return fail("sampler index out of range");
      sampler_used_[i.sampler] = true;
    }
    if (i.op == TgsiOp::Kill || i.op == TgsiOp::KillIf) {
      if (!s_.fragment) [[unlikely]] return fail("discard in a vertex shader");
      uses_kill_ = true;
    }
    if (i.op == TgsiOp::If || i.op == TgsiOp::Uif) {
      if (++depth > kMaxDepth) [[unlikely]] return fail("IF nested too deeply");
      if (depth > max_depth_) max_depth_ = depth;
    } else if (i.op == TgsiOp::EndIf) {
      if (depth == 0) [[unlikely]] return fail("ENDIF without IF");
      --depth;
    }
  }
  if (depth != 0) [[unlikely]] return fail("IF without ENDIF");
  if (s_.fragment) {
    for (uint32_t k = 0; k < s_.inputs; ++k)
      if (s_.input_semantic[k] == TgsiSemantic::Position || s_.input_semantic[k] == TgsiSemantic::Face) {
        if (in_used_[k]) [[unlikely]] return fail("the fragment position and face are not supported");
      }
  } else {
    for (uint32_t k = 0; k < s_.inputs; ++k)
      if (in_used_[k] && k >= abi::kMaxAttributes) [[unlikely]] return fail("too many vertex attributes");
  }
  return true;
}

bool Compiler::prologue() {
  info_->fragment = s_.fragment;
  c_.sopp(Sopp::s_setprio, 2);
  info_->user_sgprs = s_.fragment ? abi::kPsUserSgprs : abi::kVsUserSgprs;
  const_base_ = s_.fragment ? abi::kPsConstSgpr : abi::kVsConstSgpr;
  table_base_ = s_.fragment ? abi::kPsTableSgpr : abi::kVsTableSgpr;
  // Scalar registers after the ones the hardware and the driver fill.
  sgpr_next_ = s_.fragment ? abi::kPsPrimMaskSgpr + 1 : abi::kVsAttrRingSgpr + 2;
  for (uint32_t r = 0; r < TgsiShader::kMaxConsts; ++r)
    if (const_used_[r] && !alloc_sgpr(4, 4, &const_sgpr_[r])) [[unlikely]] return false;
  if (!s_.fragment) {
    uint32_t used = 0, shared = 0;
    for (uint32_t k = 0; k < s_.inputs; ++k) used += in_used_[k] ? 1 : 0;
    shared_descriptors_ = used > kOwnAttributes;
    if (shared_descriptors_ && !alloc_sgpr(4, 4, &shared)) [[unlikely]] return false;
    for (uint32_t k = 0; k < s_.inputs; ++k)
      if (in_used_[k]) {
        if (shared_descriptors_) vbuf_sgpr_[k] = shared;
        else if (!alloc_sgpr(4, 4, &vbuf_sgpr_[k])) [[unlikely]] return false;
        info_->attributes_used |= 1u << k;
      }
    if (!alloc_sgpr(1, 1, &all_lanes_) || !alloc_sgpr(1, 1, &es_lanes_) || !alloc_sgpr(2, 1, &ngg_tmp_) || !alloc_sgpr(4, 4, &ring_desc_)) [[unlikely]]
      return false;
  } else {
    uint32_t used = 0, shared_image = 0, shared_sampler = 0;
    for (uint32_t k = 0; k < abi::kMaxSamplers; ++k) used += sampler_used_[k] ? 1 : 0;
    shared_descriptors_ = used > kOwnSamplers;
    if (shared_descriptors_ && (!alloc_sgpr(8, 4, &shared_image) || !alloc_sgpr(4, 4, &shared_sampler))) [[unlikely]] return false;
    for (uint32_t k = 0; k < abi::kMaxSamplers; ++k)
      if (sampler_used_[k]) {
        if (shared_descriptors_) image_sgpr_[k] = shared_image, sampler_sgpr_[k] = shared_sampler;
        else if (!alloc_sgpr(8, 4, &image_sgpr_[k]) || !alloc_sgpr(4, 4, &sampler_sgpr_[k])) [[unlikely]] return false;
        info_->samplers_used |= 1u << k;
      }
    wqm_body_ = info_->samplers_used != 0;
    if ((uses_kill_ || wqm_body_) && !alloc_sgpr(1, 1, &live_)) [[unlikely]] return false;
  }
  if (!alloc_sgpr(1, 1, &pair_a_) || !alloc_sgpr(1, 1, &pair_b_)) [[unlikely]] return false;
  for (uint32_t d = 0; d < max_depth_; ++d)
    if (!alloc_sgpr(1, 1, &cf_pairs_[d][0]) || !alloc_sgpr(1, 1, &cf_pairs_[d][1])) [[unlikely]] return false;
  // Vector registers: a pixel shader's v0, v1 hold the barycentric coordinates; a vertex shader's v0 .. v7 the hardware's inputs (v0 the
  // primitive, v5 the vertex index) and the wrapper's lane number (v6) and index in the subgroup (v7).
  uint32_t at = s_.fragment ? 2 : 8;
  in_base_ = at;
  at += 4 * s_.inputs;
  temp_base_ = at;
  for (uint32_t t = 0; t < s_.temps; ++t)
    if (temp_used_[t]) temp_slot_[t] = temps_used_++;
  at += 4 * temps_used_;
  out_base_ = at;
  at += 4 * s_.outputs;
  scratch_base_ = at;
  at += kScratch;
  vgpr_total_ = at;
  if (vgpr_total_ > 256) [[unlikely]] return fail("out of vector registers");

  if (!s_.fragment) {
    // The NGG wrapper: the lanes below the subgroup's primitive count export the primitive the hardware packed in v0; then only the ES lanes
    // (below the vertex count) go on, and a wave without any skips to the end.
    // The hardware does not set EXEC for an NGG wave (it was seen to start with one lane on Strix Halo; Mesa's ACO sets it too): every lane
    // starts, and the counts in s3 choose.
    c_.sop1(Sop1::s_mov_b32, kCodeExecLo, imm_int(-1));
    exec_written();
    c_.vop3(Vop3::v_mbcnt_lo_u32_b32, kLane, imm_int(-1), imm_int(0));
    c_.sop1(Sop1::s_mov_b32, all_lanes_, exec());
    c_.sop2(Sop2::s_bfe_u32, ngg_tmp_, sgpr(3), imm_int(8 << 16 | 8));
    c_.vopc(Vopc::v_cmp_gt_u32, sgpr(ngg_tmp_), kLane);
    c_.sop2(Sop2::s_and_b32, kCodeExecLo, sgpr(all_lanes_), vcc());
    exec_written();
    const uint32_t no_prim = c_.branch(Sopp::s_cbranch_execz);
    c_.exp(kExpPrim, 1, 0, 0, 0, 0, true);
    after_exports(false);
    c_.patch_branch(no_prim, c_.size());
    // (every lane again for the vertex count's compare: a VOPC leaves the lanes outside EXEC at 0, and a subgroup has more vertices than
    // primitives as often as not, e.g. 3 and 1)
    c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(all_lanes_));
    exec_written();
    c_.sop2(Sop2::s_and_b32, ngg_tmp_, sgpr(3), imm_int(0xFF));
    c_.vopc(Vopc::v_cmp_gt_u32, sgpr(ngg_tmp_), kLane);
    c_.sop2(Sop2::s_and_b32, kCodeExecLo, sgpr(all_lanes_), vcc());
    exec_written();
    c_.sop1(Sop1::s_mov_b32, es_lanes_, exec());
    skip_es_ = c_.branch(Sopp::s_cbranch_execz);
  }

  // Loads: the constants, the descriptors.
  bool loaded = false;
  for (uint32_t r = 0; r < TgsiShader::kMaxConsts; ++r)
    if (const_used_[r]) {
      c_.smem(Smem::s_load_b128, const_sgpr_[r], const_base_, static_cast<int32_t>(r * 16));
      loaded = true;
    }
  if (!s_.fragment) {
    for (uint32_t k = 0; k < s_.inputs && !shared_descriptors_; ++k)
      if (in_used_[k]) {
        c_.smem(Smem::s_load_b128, vbuf_sgpr_[k], table_base_, static_cast<int32_t>(k * abi::kVertexBufferBytes));
        loaded = true;
      }
    if (loaded) c_.waitcnt(Code::kNoVm, Code::kNoExp, 0);
    bool fetched = false;
    for (uint32_t k = 0; k < s_.inputs; ++k)
      if (in_used_[k]) {
        if (shared_descriptors_) {   // (the one set of registers: this input's descriptor, then its fetch, before the next replaces it)
          c_.smem(Smem::s_load_b128, vbuf_sgpr_[k], table_base_, static_cast<int32_t>(k * abi::kVertexBufferBytes));
          c_.waitcnt(Code::kNoVm, Code::kNoExp, 0);
        }
        c_.mubuf(Mubuf::buffer_load_format_xyzw, in_reg(k, 0), kVertexIndex, vbuf_sgpr_[k], imm_int(0), Code::BufferMode{false, true, false, false, 0});
        if (shared_descriptors_) c_.waitcnt(0, Code::kNoExp, Code::kNoLgkm);
        fetched = true;
      }
    if (fetched && !shared_descriptors_) c_.waitcnt(0, Code::kNoExp, Code::kNoLgkm);
  } else {
    for (uint32_t k = 0; k < abi::kMaxSamplers && !shared_descriptors_; ++k)
      if (sampler_used_[k]) {
        c_.smem(Smem::s_load_b256, image_sgpr_[k], table_base_, static_cast<int32_t>(abi::kImageOffset + k * abi::kImageBytes));
        c_.smem(Smem::s_load_b128, sampler_sgpr_[k], table_base_, static_cast<int32_t>(abi::kSamplerOffset + k * abi::kSamplerBytes));
        loaded = true;
      }
    if (loaded) c_.waitcnt(Code::kNoVm, Code::kNoExp, 0);
    // The interpolation: one parameter per input that is read, in the order of the inputs. lds_param_load gives each lane of a quad one of the
    // primitive's values (P0, P10, P20), so it runs in whole quad mode; v_interp_p10 then p2 give P0 + i * P10 + j * P20. A flat input is P0
    // (p10 with i = 0).
    uint32_t attr = 0;
    bool any = false;
    const uint32_t loaded_value = scratch_base_, partial = scratch_base_ + 1, zero = scratch_base_ + 2;
    for (uint32_t k = 0; k < s_.inputs; ++k) {
      input_attr_[k] = 0xFF;
      if (!in_used_[k]) continue;
      input_attr_[k] = attr;
      if (attr >= abi::kMaxParams) [[unlikely]] return fail("too many interpolated inputs");
      if (!any) {
        c_.sop1(Sop1::s_mov_b32, kCodeM0, sgpr(abi::kPsPrimMaskSgpr));
        c_.sop1(Sop1::s_mov_b32, pair_a_, exec());
        c_.sop1(Sop1::s_wqm_b32, kCodeExecLo, exec());
        exec_written();
        c_.vop1(Vop1::v_mov_b32, zero, imm_int(0));
        any = true;
      }
      for (uint32_t ch = 0; ch < 4; ++ch) {
        c_.lds_param_load(loaded_value, attr, ch);
        if (s_.input_flat[k]) {
          c_.vinterp(Vinterp::v_interp_p10_f32, in_reg(k, ch), vgpr(loaded_value), vgpr(zero), vgpr(loaded_value));
        } else {
          c_.vinterp(Vinterp::v_interp_p10_f32, partial, vgpr(loaded_value), vgpr(0), vgpr(loaded_value));
          c_.vinterp(Vinterp::v_interp_p2_f32, in_reg(k, ch), vgpr(loaded_value), vgpr(1), vgpr(partial), Mods(), Code::kNoExp);
        }
      }
      ++attr;
    }
    if (wqm_body_) {
      // (the body stays in whole quad mode; the exact lanes are kept)
      if (any) {
        c_.sop1(Sop1::s_mov_b32, live_, sgpr(pair_a_));
      } else {
        c_.sop1(Sop1::s_mov_b32, live_, exec());
        c_.sop1(Sop1::s_wqm_b32, kCodeExecLo, exec());
      }
    } else if (any) {
      c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(pair_a_));
    }
    exec_written();
    for (uint32_t k = 0; k < s_.inputs; ++k) info_->input_attribute[k] = input_attr_[k];
    info_->ps_inputs = attr;
    info_->ps_input_enable = abi::kPsInputEnablePerspCenter;
    if (uses_kill_ && !wqm_body_) c_.sop1(Sop1::s_mov_b32, live_, exec());
  }
  return c_.ok();
}

bool Compiler::epilogue() {
  if (s_.fragment) {
    // The colours go out as mrt0, mrt1, ...: COLOR[n] is render target n's (or, with one target and dual source blending, COLOR[1] is the
    // second source). They are COLOR[0] up to the highest the shader has, with none left out. The pixels that are written are the lanes in
    // EXEC (graphics 11 has no valid-mask bit), so a killed pixel is one whose lane is off here.
    int color[abi::kMaxColorExports];
    for (int& c : color) c = -1;
    uint32_t colors = 0;
    for (uint32_t k = 0; k < s_.outputs; ++k) {
      if (s_.output_semantic[k] == TgsiSemantic::Color) {
        const uint32_t index = s_.output_semantic_index[k];
        if (index >= abi::kMaxColorExports || color[index] >= 0) [[unlikely]] return fail("a colour output beyond COLOR[7], or declared twice");
        color[index] = static_cast<int>(k);
        if (index + 1 > colors) colors = index + 1;
      } else if (s_.output_semantic[k] == TgsiSemantic::Position) [[unlikely]] {
        return fail("depth output is not supported");
      }
    }
    if (colors == 0) [[unlikely]] return fail("no colour output");
    if (wqm_body_) {   // (the helper lanes stop here: only the exact, live lanes export)
      c_.sop2(Sop2::s_and_b32, kCodeExecLo, exec(), sgpr(live_));
      exec_written();
    }
    if (s_.color0_writes_all_cbufs) {
      if (colors != 1) [[unlikely]] return fail("FS_COLOR0_WRITES_ALL_CBUFS with a colour output other than COLOR[0]");
      if (color_targets_ == 0 || color_targets_ > abi::kMaxColorExports) [[unlikely]] return fail("a colour target count outside 1 .. 8");
      for (uint32_t n = 1; n < color_targets_; ++n) color[n] = color[0];
      colors = color_targets_;
      info_->color0_broadcast = true;
    }
    // The colours go out as FP16_ABGR (SPI_SHADER_COL_FORMAT 4): what an 8-bit target must get on a chip with RB+, which every graphics 11
    // part has (ac_choose_spi_color_formats). With 32-bit exports the CB blended the alpha with the colour's factors on the Framework
    // Desktop. Each output is packed in place (r, g into its first register, b, a into its second; round toward zero, as ACO does), all of
    // them before the first export, so no export's registers are written while it reads them; graphics 11 has no COMPR bit: the two
    // registers go out with the channel mask 0x3.
    bool packed[TgsiShader::kMaxOutputs] = {};
    for (uint32_t n = 0; n < colors; ++n) {
      if (color[n] < 0) [[unlikely]] return fail(n == 0 ? "COLOR[1] without a COLOR[0] colour output" : "a colour output is missing between COLOR[0] and the highest");
      const uint32_t k = static_cast<uint32_t>(color[n]);
      if (packed[k]) continue;   // (COLOR[0] to every target: packed once)
      packed[k] = true;
      const uint32_t reg = out_reg(k, 0);
      c_.vop2(Vop2::v_cvt_pk_rtz_f16_f32, reg, vgpr(reg), reg + 1);
      c_.vop2(Vop2::v_cvt_pk_rtz_f16_f32, reg + 1, vgpr(reg + 2), reg + 3);
    }
    for (uint32_t n = 0; n < colors; ++n) {
      const uint32_t reg = out_reg(static_cast<uint32_t>(color[n]), 0);
      c_.exp(kExpMrt0 + n, 0x3, reg, reg + 1, 0, 0, n + 1 == colors);
    }
    after_exports(true);
    info_->color_outputs = colors;
    c_.sopp(Sopp::s_endpgm);
    return c_.ok();
  }
  // The vertex shader: the parameters to the attribute ring, by the lanes below the ES count rounded up to eight (whole groups of stores, as
  // Mesa does), at index = this lane's place in the subgroup; then, once the stores have landed (the graphics 11 attribute-ring wait), the
  // position by the ES lanes.
  int position = -1;
  for (uint32_t k = 0; k < s_.outputs; ++k) info_->output_param[k] = 0xFF;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    if (s_.output_semantic[k] == TgsiSemantic::Position) {
      if (position >= 0) [[unlikely]] return fail("two position outputs");
      position = static_cast<int>(k);
    }
  }
  if (position < 0) [[unlikely]] return fail("no position output");
  uint32_t params = 0;
  for (uint32_t k = 0; k < s_.outputs; ++k) {
    if (s_.output_semantic[k] == TgsiSemantic::Position || s_.output_semantic[k] == TgsiSemantic::PointSize) continue;
    if (params >= abi::kMaxParams) [[unlikely]] return fail("too many parameter exports");
    info_->output_param[k] = params++;
  }
  info_->param_exports = params;
  if (params != 0) {
    c_.sop2(Sop2::s_add_u32, ngg_tmp_, sgpr(ngg_tmp_), imm_int(7));     // (ngg_tmp_ still holds the ES count)
    c_.sop2(Sop2::s_and_b32, ngg_tmp_, sgpr(ngg_tmp_), imm_int(-8));
    c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(all_lanes_));     // (the compare must see the lanes past the ES count too)
    exec_written();
    c_.vopc(Vopc::v_cmp_gt_u32, sgpr(ngg_tmp_), kLane);
    c_.sop2(Sop2::s_and_b32, kCodeExecLo, sgpr(all_lanes_), vcc());
    exec_written();
    // The wave's offset in the attribute ring: s5[14:0] counts 512 bytes (Mesa: load_ring_attr_offset_amd on graphics 11 and 12).
    c_.sop2(Sop2::s_bfe_u32, ngg_tmp_, sgpr(5), imm_int(15 << 16));
    c_.sop2(Sop2::s_lshl_b32, ngg_tmp_, sgpr(ngg_tmp_), imm_int(9));
    c_.sop2(Sop2::s_bfe_u32, ngg_tmp_ + 1, sgpr(3), imm_int(4 << 16 | 24));   // the wave's place in the subgroup
    c_.sop2(Sop2::s_lshl_b32, ngg_tmp_ + 1, sgpr(ngg_tmp_ + 1), imm_int(5));
    c_.vop2(Vop2::v_add_nc_u32, kSubgroupIndex, sgpr(ngg_tmp_ + 1), kLane);
    c_.sop1(Sop1::s_mov_b32, ring_desc_, sgpr(abi::kVsAttrRingSgpr));
    c_.sop2(Sop2::s_and_b32, ring_desc_ + 1, sgpr(abi::kVsAttrRingSgpr + 1), imm_int(0xFFFF));
    c_.sop2(Sop2::s_or_b32, ring_desc_ + 1, sgpr(ring_desc_ + 1), imm_bits(abi::attr_ring_word1(params)));
    c_.sop1(Sop1::s_mov_b32, ring_desc_ + 2, imm_int(-1));
    c_.sop1(Sop1::s_mov_b32, ring_desc_ + 3, imm_bits(abi::kAttrRingWord3));
    for (uint32_t k = 0; k < s_.outputs; ++k) {
      if (info_->output_param[k] == 0xFF) continue;
      c_.mubuf(Mubuf::buffer_store_b128, out_reg(k, 0), kSubgroupIndex, ring_desc_, sgpr(ngg_tmp_),
               Code::BufferMode{false, true, true, false, info_->output_param[k] * 16});
    }
    c_.sopk(Sopk::s_waitcnt_vscnt, kCodeNull, 0);
    c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(es_lanes_));
    exec_written();
  }
  const uint32_t pos = out_reg(static_cast<uint32_t>(position), 0);
  c_.exp(kExpPos0, 15, pos, pos + 1, pos + 2, pos + 3, true);
  after_exports(true);
  c_.patch_branch(skip_es_, c_.size());
  c_.sopp(Sopp::s_endpgm);
  return c_.ok();
}

// ---- the instructions -----------------------------------------------------------------------------------------------------------------------------------------------------

bool Compiler::body() {
  for (uint64_t n = 0; n < s_.instructions.count() && !error_; ++n) {
    scratch_used_ = 0;
    if (!instruction(s_.instructions[n])) return false;
    if (!c_.ok()) [[unlikely]] return fail("out of memory");
  }
  return error_ == nullptr;
}

bool Compiler::componentwise(const TgsiInst& i) {
  begin_dest(i);
  for (uint32_t comp = 0; comp < 4; ++comp) {
    if (!(i.dst.mask >> comp & 1)) continue;
    scratch_used_ = 0;
    const uint32_t d = dreg(i, comp);
    const Opd a = operand(i.src[0], comp);
    const Opd b = i.src_count > 1 ? operand(i.src[1], comp) : Opd();
    const Opd c = i.src_count > 2 ? operand(i.src[2], comp) : Opd();
    switch (i.op) {
      case TgsiOp::Mov: v_mov(d, a); break;
      case TgsiOp::Abs: { Opd t = a; t.abs = true; t.neg = false; v_mov(d, t); break; }
      case TgsiOp::Add: f2(Vop2::v_add_f32, d, a, b); break;
      case TgsiOp::Sub: f2(Vop2::v_sub_f32, d, a, b); break;
      case TgsiOp::Mul: f2(Vop2::v_mul_f32, d, a, b); break;
      case TgsiOp::Mad: f3(Vop3::v_fma_f32, d, a, b, c); break;
      case TgsiOp::Max: f2(Vop2::v_max_f32, d, a, b); break;
      case TgsiOp::Min: f2(Vop2::v_min_f32, d, a, b); break;
      case TgsiOp::Div: {
        const uint32_t t = new_scratch();
        f1(Vop1::v_rcp_f32, t, b);
        f2(Vop2::v_mul_f32, d, a, vreg_operand(t));
        break;
      }
      case TgsiOp::Lrp: {       // a * b + (1 - a) * c = a * (b - c) + c
        const uint32_t t = new_scratch();
        f2(Vop2::v_sub_f32, t, b, c);
        f3(Vop3::v_fma_f32, d, a, vreg_operand(t), c);
        break;
      }
      case TgsiOp::Frc: f1(Vop1::v_fract_f32, d, a); break;
      case TgsiOp::Flr: f1(Vop1::v_floor_f32, d, a); break;
      case TgsiOp::Ceil: f1(Vop1::v_ceil_f32, d, a); break;
      case TgsiOp::Trunc: f1(Vop1::v_trunc_f32, d, a); break;
      case TgsiOp::Round: f1(Vop1::v_rndne_f32, d, a); break;
      case TgsiOp::Ssg: {       // the sign: (a > 0) - (a < 0)
        const uint32_t t0 = new_scratch(), t1 = new_scratch();
        set_bool(t0, Vopc::v_cmp_gt_f32, a, constant(0.0f));
        set_bool(t1, Vopc::v_cmp_lt_f32, a, constant(0.0f));
        f2(Vop2::v_sub_f32, d, vreg_operand(t0), vreg_operand(t1));
        break;
      }
      case TgsiOp::Cmp: {       // a < 0 ? b : c
        compare(Vopc::v_cmp_gt_f32, kCodeVccLo, constant(0.0f), a);
        select(d, c, b, kCodeVccLo);
        break;
      }
      case TgsiOp::Seq: set_bool(d, Vopc::v_cmp_eq_f32, a, b); break;
      case TgsiOp::Sne: set_bool(d, Vopc::v_cmp_neq_f32, a, b); break;
      case TgsiOp::Sge: set_bool(d, Vopc::v_cmp_ge_f32, a, b); break;
      case TgsiOp::Slt: set_bool(d, Vopc::v_cmp_lt_f32, a, b); break;
      case TgsiOp::Sgt: set_bool(d, Vopc::v_cmp_gt_f32, a, b); break;
      case TgsiOp::Sle: set_bool(d, Vopc::v_cmp_le_f32, a, b); break;
      // masks from comparisons of floats and of integers
      case TgsiOp::Fseq: set_mask(d, Vopc::v_cmp_eq_f32, a, b); break;
      case TgsiOp::Fsne: set_mask(d, Vopc::v_cmp_neq_f32, a, b); break;
      case TgsiOp::Fslt: set_mask(d, Vopc::v_cmp_lt_f32, a, b); break;
      case TgsiOp::Fsge: set_mask(d, Vopc::v_cmp_ge_f32, a, b); break;
      case TgsiOp::Useq: set_mask(d, Vopc::v_cmp_eq_u32, a, b); break;
      case TgsiOp::Usne: set_mask(d, Vopc::v_cmp_ne_u32, a, b); break;
      case TgsiOp::Uslt: set_mask(d, Vopc::v_cmp_lt_u32, a, b); break;
      case TgsiOp::Usge: set_mask(d, Vopc::v_cmp_ge_u32, a, b); break;
      case TgsiOp::Islt: set_mask(d, Vopc::v_cmp_lt_i32, a, b); break;
      case TgsiOp::Isge: set_mask(d, Vopc::v_cmp_ge_i32, a, b); break;
      // integer arithmetic (the reversed forms take the second operand first)
      case TgsiOp::Uadd: f2(Vop2::v_add_nc_u32, d, a, b); break;
      case TgsiOp::Umul: mul_lo(d, a, b); break;
      case TgsiOp::UmulHi: mul_lo(d, a, b, true); break;
      case TgsiOp::Umad: {
        const uint32_t t = new_scratch();
        mul_lo(t, a, b);
        f2(Vop2::v_add_nc_u32, d, vreg_operand(t), c);
        break;
      }
      case TgsiOp::Ineg: f2(Vop2::v_subrev_nc_u32, d, a, integer(0)); break;
      case TgsiOp::Imax: f2(Vop2::v_max_i32, d, a, b); break;
      case TgsiOp::Imin: f2(Vop2::v_min_i32, d, a, b); break;
      case TgsiOp::Umax: f2(Vop2::v_max_u32, d, a, b); break;
      case TgsiOp::Umin: f2(Vop2::v_min_u32, d, a, b); break;
      case TgsiOp::And: f2(Vop2::v_and_b32, d, a, b); break;
      case TgsiOp::Or: f2(Vop2::v_or_b32, d, a, b); break;
      case TgsiOp::Xor: f2(Vop2::v_xor_b32, d, a, b); break;
      case TgsiOp::Not: f1(Vop1::v_not_b32, d, a); break;
      case TgsiOp::Shl: f2(Vop2::v_lshlrev_b32, d, b, a); break;
      case TgsiOp::Ushr: f2(Vop2::v_lshrrev_b32, d, b, a); break;
      case TgsiOp::Ishr: f2(Vop2::v_ashrrev_i32, d, b, a); break;
      case TgsiOp::F2i: f1(Vop1::v_cvt_i32_f32, d, a); break;
      case TgsiOp::F2u: f1(Vop1::v_cvt_u32_f32, d, a); break;
      case TgsiOp::I2f: f1(Vop1::v_cvt_f32_i32, d, a); break;
      case TgsiOp::U2f: f1(Vop1::v_cvt_f32_u32, d, a); break;
      case TgsiOp::Ucmp: {      // a != 0 ? b : c
        compare(Vopc::v_cmp_ne_u32, kCodeVccLo, a, integer(0));
        select(d, c, b, kCodeVccLo);
        break;
      }
      default: return fail("an instruction the compiler does not know");
    }
  }
  finish_dest(i);
  return error_ == nullptr;
}

// RCP, RSQ, SQRT, EX2, LG2, SIN, COS, POW: the x component of the sources, the result in every written component
bool Compiler::scalar(const TgsiInst& i) {
  begin_dest(i);
  scratch_used_ = 0;
  const uint32_t t = new_scratch();
  const Opd a = operand(i.src[0], 0);
  switch (i.op) {
    case TgsiOp::Rcp: f1(Vop1::v_rcp_f32, t, a); break;
    case TgsiOp::Rsq: { Opd m = a; m.abs = true; m.neg = false; f1(Vop1::v_rsq_f32, t, m); break; }
    case TgsiOp::Sqrt: f1(Vop1::v_sqrt_f32, t, a); break;
    case TgsiOp::Ex2: f1(Vop1::v_exp_f32, t, a); break;
    case TgsiOp::Lg2: f1(Vop1::v_log_f32, t, a); break;
    case TgsiOp::Sin: case TgsiOp::Cos: {
      const uint32_t turns = new_scratch();
      f2(Vop2::v_mul_f32, turns, a, constant(kInvTwoPi));
      f1(i.op == TgsiOp::Sin ? Vop1::v_sin_f32 : Vop1::v_cos_f32, t, vreg_operand(turns));
      break;
    }
    case TgsiOp::Pow: {       // exp2(b * log2(a))
      const Opd b = operand(i.src[1], 0);
      const uint32_t l = new_scratch();
      f1(Vop1::v_log_f32, l, a);
      f2(Vop2::v_mul_f32, l, vreg_operand(l), b);
      f1(Vop1::v_exp_f32, t, vreg_operand(l));
      break;
    }
    default: return fail("an instruction the compiler does not know");
  }
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (i.dst.mask >> comp & 1) c_.vop1(Vop1::v_mov_b32, dreg(i, comp), vgpr(t));
  finish_dest(i);
  return error_ == nullptr;
}

// DP2, DP3, DP4: the dot product of the first n components, in every written component
bool Compiler::dot(const TgsiInst& i, uint32_t n) {
  begin_dest(i);
  const uint32_t acc = new_scratch();
  f2(Vop2::v_mul_f32, acc, operand(i.src[0], 0), operand(i.src[1], 0));
  for (uint32_t k = 1; k < n; ++k) f3(Vop3::v_fma_f32, acc, operand(i.src[0], k), operand(i.src[1], k), vreg_operand(acc));
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (i.dst.mask >> comp & 1) c_.vop1(Vop1::v_mov_b32, dreg(i, comp), vgpr(acc));
  finish_dest(i);
  return error_ == nullptr;
}

// XPD: x = a.y * b.z - a.z * b.y, y = a.z * b.x - a.x * b.z, z = a.x * b.y - a.y * b.x, w = 1
bool Compiler::cross(const TgsiInst& i) {
  begin_dest(i);
  static const uint8_t kNext[3] = {1, 2, 0}, kNext2[3] = {2, 0, 1};
  for (uint32_t comp = 0; comp < 3; ++comp) {
    if (!(i.dst.mask >> comp & 1)) continue;
    scratch_used_ = 0;
    const uint32_t t = new_scratch();
    const uint32_t p = kNext[comp], q = kNext2[comp];
    f2(Vop2::v_mul_f32, t, operand(i.src[0], p), operand(i.src[1], q));
    Opd na = operand(i.src[0], q);
    na.neg = !na.neg;
    f3(Vop3::v_fma_f32, dreg(i, comp), na, operand(i.src[1], p), vreg_operand(t));
  }
  if (i.dst.mask & 8) c_.vop1(Vop1::v_mov_b32, dreg(i, 3), imm_float(1.0f));
  finish_dest(i);
  return error_ == nullptr;
}

bool Compiler::tex(const TgsiInst& i) {
  // the coordinates (and a bias or lod) into consecutive registers, the sample, the result into the destination
  const uint32_t base = scratch_base_;
  const bool bias = i.op == TgsiOp::Txb, lod = i.op == TgsiOp::Txl;
  scratch_used_ = kStage;       // (all of the intermediate registers are taken: the sample reads and writes them in place)
  uint32_t at = base;
  // layout: image_sample_b: [bias, coordinates]; image_sample_l: [coordinates, lod]; image_sample: [coordinates]. The coordinates are x, y for a 2D image; x, y, z for 3D (z the depth);
  // x, y, layer for an array; for a cube the face coordinates and the face: (sc / |ma| + 1.5, tc / |ma| + 1.5, id) from v_cubesc, v_cubetc, v_cubema and v_cubeid of the direction.
  const uint8_t target = s_.sampler_target[i.sampler];
  Mimg op = Mimg::image_sample;
  // Whole quad mode from here to the sample: the implicit derivatives are differences of the quad's address registers, so the helper lanes
  // must have their coordinates moved (and the cube ones computed) too. The active lanes come back after the sample.
  c_.sop1(Sop1::s_mov_b32, pair_a_, exec());
  c_.sop1(Sop1::s_wqm_b32, kCodeExecLo, exec());
  exec_written();
  if (bias) {
    v_mov(at++, operand(i.src[0], 3));
    op = Mimg::image_sample_b;
  }
  const bool cube = target == TgsiShader::kTargetCube || target == TgsiShader::kTargetCubeArray;
  if (target == TgsiShader::kTargetCubeArray && (bias || lod)) [[unlikely]] return fail("a cube array takes TEX only (its layer is the fourth component, there is no room for a bias or lod)");
  if (cube) {
    // (the direction is copied to registers first: the cube instructions take no constants or literals; the registers base + 4 .. 7 are the result's, free until the sample)
    const uint32_t sc = at, tc = at + 1, face = at + 2;
    v_mov(base + 5, operand(i.src[0], 0));
    v_mov(base + 6, operand(i.src[0], 1));
    v_mov(base + 7, operand(i.src[0], 2));
    f3(Vop3::v_cubeid_f32, face, vreg_operand(base + 5), vreg_operand(base + 6), vreg_operand(base + 7));
    f3(Vop3::v_cubesc_f32, sc, vreg_operand(base + 5), vreg_operand(base + 6), vreg_operand(base + 7));
    f3(Vop3::v_cubetc_f32, tc, vreg_operand(base + 5), vreg_operand(base + 6), vreg_operand(base + 7));
    f3(Vop3::v_cubema_f32, base + 4, vreg_operand(base + 5), vreg_operand(base + 6), vreg_operand(base + 7));
    Opd ma = vreg_operand(base + 4);
    ma.abs = true;
    f1(Vop1::v_rcp_f32, base + 4, ma);
    v_mov(base + 5, constant(1.5f));
    f3(Vop3::v_fma_f32, sc, vreg_operand(sc), vreg_operand(base + 4), vreg_operand(base + 5));
    f3(Vop3::v_fma_f32, tc, vreg_operand(tc), vreg_operand(base + 4), vreg_operand(base + 5));
    if (target == TgsiShader::kTargetCubeArray) {
      // the face index plus 8 for each layer (the fourth component of the coordinate)
      v_mov(base + 5, operand(i.src[0], 3));
      v_mov(base + 6, constant(8.0f));
      f3(Vop3::v_fma_f32, face, vreg_operand(base + 5), vreg_operand(base + 6), vreg_operand(face));
    }
    at += 3;
  } else if (target == TgsiShader::kTarget1D) {
    v_mov(at++, operand(i.src[0], 0));
  } else if (target == TgsiShader::kTarget1DArray) {
    v_mov(at++, operand(i.src[0], 0));
    v_mov(at++, operand(i.src[0], 1));
  } else {
    v_mov(at++, operand(i.src[0], 0));
    v_mov(at++, operand(i.src[0], 1));
    if (target != TgsiShader::kTarget2D) v_mov(at++, operand(i.src[0], 2));
  }
  if (lod) {
    v_mov(at++, operand(i.src[0], 3));
    op = Mimg::image_sample_l;
  }
  const uint32_t result = base + 4;
  if (shared_descriptors_) {   // (the one set of registers holds this lookup's texture and sampler)
    c_.smem(Smem::s_load_b256, image_sgpr_[i.sampler], table_base_, static_cast<int32_t>(abi::kImageOffset + i.sampler * abi::kImageBytes));
    c_.smem(Smem::s_load_b128, sampler_sgpr_[i.sampler], table_base_, static_cast<int32_t>(abi::kSamplerOffset + i.sampler * abi::kSamplerBytes));
    c_.waitcnt(Code::kNoVm, Code::kNoExp, 0);
  }
  Dim dim = Dim::D2;
  switch (target) {
    case TgsiShader::kTarget3D: dim = Dim::D3; break;
    case TgsiShader::kTargetCube: case TgsiShader::kTargetCubeArray: dim = Dim::Cube; break;
    case TgsiShader::kTarget2DArray: dim = Dim::D2Array; break;
    case TgsiShader::kTarget1D: dim = Dim::D1; break;
    case TgsiShader::kTarget1DArray: dim = Dim::D1Array; break;
    default: break;
  }
  c_.mimg(op, result, base, image_sgpr_[i.sampler], sampler_sgpr_[i.sampler], 15, dim);
  c_.waitcnt(0, Code::kNoExp, Code::kNoLgkm);
  c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(pair_a_));
  exec_written();
  begin_dest(i);
  for (uint32_t comp = 0; comp < 4; ++comp)
    if (i.dst.mask >> comp & 1) c_.vop1(Vop1::v_mov_b32, dreg(i, comp), vgpr(result + comp));
  finish_dest(i);
  return error_ == nullptr;
}

bool Compiler::kill(const TgsiInst& i) {
  if (i.op == TgsiOp::Kill) {
    c_.sop2(Sop2::s_and_not1_b32, live_, sgpr(live_), exec());
  } else {
    // the lanes where any component is negative
    bool first = true;
    uint8_t done_mask = 0;
    for (uint32_t comp = 0; comp < 4; ++comp) {
      const uint32_t sw = i.src[0].swizzle[comp];
      if (done_mask >> sw & 1) continue;
      done_mask = static_cast<uint8_t>(done_mask | (1u << sw));
      scratch_used_ = 0;
      compare(Vopc::v_cmp_gt_f32, first ? pair_a_ : pair_b_, constant(0.0f), operand(i.src[0], comp));
      if (!first) c_.sop2(Sop2::s_or_b32, pair_a_, sgpr(pair_a_), sgpr(pair_b_));
      first = false;
    }
    c_.sop2(Sop2::s_and_not1_b32, live_, sgpr(live_), sgpr(pair_a_));
  }
  if (wqm_body_) {
    exec_to_live_quads();   // (a quad stays while any of its pixels lives: the others are its helpers)
  } else {
    c_.sop2(Sop2::s_and_b32, kCodeExecLo, exec(), sgpr(live_));
    exec_written();
  }
  return error_ == nullptr;
}

// IF / ELSE / ENDIF with the execution mask: the then lanes are those where the condition (the x component, not zero) holds; the else lanes the rest of those that were active
bool Compiler::control(const TgsiInst& i) {
  if (i.op == TgsiOp::If || i.op == TgsiOp::Uif) {
    if (depth_ >= kMaxDepth) [[unlikely]] return fail("IF nested too deeply");
    Branch& b = stack_[depth_];
    b.save = cf_pairs_[depth_][0];
    b.then = cf_pairs_[depth_][1];
    b.has_else = false;
    scratch_used_ = 0;
    // (the lanes in exec whose condition holds: a float that is not zero, or for UIF any bit set - a mask is not a number)
    if (i.op == TgsiOp::Uif) compare(Vopc::v_cmp_ne_u32, b.then, operand(i.src[0], 0), integer(0));
    else compare(Vopc::v_cmp_neq_f32, b.then, operand(i.src[0], 0), constant(0.0f));
    c_.sop1(Sop1::s_and_saveexec_b32, b.save, sgpr(b.then));                          // save = exec; exec = then
    exec_written();
    b.if_branch = c_.branch(Sopp::s_cbranch_execz);
    b.else_branch = 0;
    ++depth_;
    return true;
  }
  if (depth_ == 0) [[unlikely]] return fail("ELSE or ENDIF without IF");
  Branch& b = stack_[depth_ - 1];
  if (i.op == TgsiOp::Else) {
    if (b.has_else) [[unlikely]] return fail("two ELSE");
    b.has_else = true;
    c_.patch_branch(b.if_branch, c_.size());                                           // no then lanes: here
    c_.sop2(Sop2::s_and_not1_b32, kCodeExecLo, sgpr(b.save), sgpr(b.then));               // exec = the lanes that were active and not then
    exec_written();
    if (uses_kill_ && wqm_body_) {
      exec_to_live_quads();
    } else if (uses_kill_) {
      c_.sop2(Sop2::s_and_b32, kCodeExecLo, exec(), sgpr(live_));
      exec_written();
    }
    b.else_branch = c_.branch(Sopp::s_cbranch_execz);
    return true;
  }
  // ENDIF: the lanes that were active (and alive) again
  const uint32_t here = c_.size();
  if (b.has_else) c_.patch_branch(b.else_branch, here);
  else c_.patch_branch(b.if_branch, here);
  if (uses_kill_ && !wqm_body_) c_.sop2(Sop2::s_and_b32, kCodeExecLo, sgpr(b.save), sgpr(live_));
  else c_.sop1(Sop1::s_mov_b32, kCodeExecLo, sgpr(b.save));
  exec_written();
  if (uses_kill_ && wqm_body_) exec_to_live_quads();
  --depth_;
  return true;
}

bool Compiler::instruction(const TgsiInst& i) {
  switch (i.op) {
    case TgsiOp::Dp2: return dot(i, 2);
    case TgsiOp::Dp3: return dot(i, 3);
    case TgsiOp::Dp4: return dot(i, 4);
    case TgsiOp::Xpd: return cross(i);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos: case TgsiOp::Pow: return scalar(i);
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return tex(i);
    case TgsiOp::Kill: case TgsiOp::KillIf: return kill(i);
    case TgsiOp::If: case TgsiOp::Uif: case TgsiOp::Else: case TgsiOp::EndIf: return control(i);
    case TgsiOp::End: return true;
    default: return componentwise(i);
  }
}

bool Compiler::run(const char** error) {
  const bool ok = analyze() && prologue() && body() && epilogue();
  if (error) *error = ok ? nullptr : (error_ ? error_ : "out of memory");
  if (ok) {
    info_->vgprs = vgpr_total_;
    info_->sgprs = sgpr_next_;
    info_->kills = uses_kill_;
    info_->code_dwords = c_.size();
  }
  return ok && c_.ok();
}

}  // namespace

bool compile_tgsi(const TgsiShader& shader, Code& code, ShaderInfo* info, const char** error, uint32_t color_targets) {
  ShaderInfo local;
  Compiler compiler(shader, code, info ? info : &local, color_targets);
  return compiler.run(error);
}

}  // namespace rdna3
