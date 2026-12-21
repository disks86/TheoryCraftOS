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

#include "WebGl/DxbcTranslator.hpp"
#include <string.h>
#include "Graphics/Graphics3D/Venus/TgsiText.hpp"

namespace webgl {

namespace {

using namespace graphics::tgsi;

constexpr uint32_t kMaxTemps = 253;   // D3d9Dxbc reserves the top 3 of 256 temporaries

// DXBC operand and opcode encodings (as D3d9Dxbc.cpp reads them).
constexpr uint32_t kOpTemp = 0, kOpInput = 1, kOpOutput = 2, kOpImmediate = 4, kOpSampler = 6, kOpResource = 7, kOpConstantBuffer = 8, kOpNull = 13;
constexpr uint32_t kDclAdd = 0, kDclMul = 56, kDclMad = 50, kDclDiv = 14, kDclDp2 = 15, kDclDp3 = 16, kDclDp4 = 17, kDclMin = 51, kDclMax = 52;
constexpr uint32_t kDclEq = 24, kDclNe = 57, kDclLt = 49, kDclGe = 29, kDclExp = 25, kDclLog = 47, kDclRsq = 68, kDclSqrt = 75, kDclFrc = 26;
constexpr uint32_t kDclRoundNe = 64, kDclRoundNi = 65, kDclRoundPi = 66, kDclRoundZ = 67, kDclMov = 54, kDclMovc = 55;
constexpr uint32_t kDclAnd = 1, kDclOr = 60, kDclXor = 87, kDclNot = 59, kDclIAdd = 30, kDclINeg = 40, kDclIMad = 35, kDclIMax = 36, kDclIMin = 37;
constexpr uint32_t kDclUMax = 83, kDclUMin = 84, kDclUMad = 82, kDclIShl = 41, kDclIShr = 42, kDclUShr = 85, kDclFtoI = 27, kDclFtoU = 28;
constexpr uint32_t kDclItoF = 43, kDclUtoF = 86, kDclIEq = 32, kDclINe = 39, kDclILt = 34, kDclIGe = 33, kDclULt = 79, kDclUGe = 80;
constexpr uint32_t kDclDdx = 11, kDclDdy = 12, kDclSincos = 77, kDclDiscard = 13, kDclIf = 31, kDclElse = 18, kDclEndif = 21;
constexpr uint32_t kDclLoop = 48, kDclEndloop = 22, kDclBreak = 2, kDclContinue = 7, kDclRet = 62, kDclSample = 69, kDclSampleL = 72, kDclSampleB = 74;
constexpr uint32_t kDclLd = 45, kDclResource = 88, kDclConstantBuffer = 89, kDclInput = 95, kDclInputSgv = 96, kDclInputSiv = 97, kDclInputPs = 98;
constexpr uint32_t kDclInputPsSgv = 99, kDclInputPsSiv = 100, kDclOutput = 101, kDclTemps = 104;
constexpr uint32_t kSaturate = 1u << 13, kNonZero = 1u << 18;
constexpr uint8_t kIdentity[4] = {0, 1, 2, 3};

uint32_t swizzle_bits(const uint8_t s[4]) { return s[0] | (uint32_t{s[1]} << 2) | (uint32_t{s[2]} << 4) | (uint32_t{s[3]} << 6); }
uint32_t bits_of(float v) { return __builtin_bit_cast(uint32_t, v); }

struct SigElement {
  const char* name = "";
  uint32_t index = 0, system = 0, reg = 0, mask = 0x0F;
};

struct ArrayRange {
  uint32_t id = 0, first = 0, last = 0;
};

struct ResourceDecl {
  uint32_t unit = 0, dim = 3;
};

struct Source {
  uint32_t type = 0, index = 0;
  uint8_t sw[4] = {0, 1, 2, 3};
  int mod = 0;
  bool isImmediate = false;
  uint32_t bits[4] = {0, 0, 0, 0};
  bool relative = false;
  uint32_t cbBase = 0, cbTemp = 0;
};

struct ConvertCtx {
  uint32_t dstTemp = 0;
  bool dstOut = false;
  bool dstIndirect = false;
  uint32_t realDst = 0;
  uint8_t mask = 0xF;
  bool sat = false;
};

class Converter {
 public:
  Converter(allocators::IAllocator& a, Program& p, const DxbcLimits& limits, bool flip_y)
      : allocator_(a), p_(p), limits_(limits), vertex_(p.stage == Stage::Vertex), flipY_(flip_y), decls_(a), code_(a), arrays_(a), resources_(a), inSig_(a),
        outSig_(a), svReg_(a) {
    for (int i = 0; i < 8; ++i) svReg_.push_back(0xFFFFFFFFu);
  }

  bool convert(ByteBuffer* out) {
    if (p_.stage != Stage::Vertex && p_.stage != Stage::Fragment) return fail("only vertex and pixel shaders are translated to DXBC");
    if (!collect_declarations()) return false;
    if (!emit_entry()) return false;
    if (!emit_declarations()) return false;
    if (!emit_code()) return false;
    if (oom_) return fail("out of memory");
    return build_container(out);
  }

  const char* why() const { return why_; }

 private:
  struct W {
    List<uint32_t>* out = nullptr;
    bool* oom = nullptr;
    void put(uint32_t v) {
      if (!out->push_back(v)) *oom = true;
    }
  };

  bool fail(const char* why) {
    if (!why_) why_ = why;
    return false;
  }
  W writer(List<uint32_t>* out) { return W{out, &oom_}; }

  // --- declaration collection -----------------------------------------------------------------------------------------------------------------------------
  bool collect_declarations() {
    uint32_t maxTemp = 0;
    bool usesAddr = false;
    uint32_t maxIn = 0, maxOut = 0;
    for (const Declaration& d : p_.declarations.view()) {
      if (d.two_dimensional) return fail("arrays of per-vertex registers are not supported");
      if (d.file == File::Temp) {
        if (d.last > d.first) maxTemp = d.last + 1 > maxTemp ? d.last + 1 : maxTemp;
        else maxTemp = d.first + 1 > maxTemp ? d.first + 1 : maxTemp;
        if (d.array) {
          ArrayRange r;
          r.id = d.array;
          r.first = d.first;
          r.last = d.last;
          if (!arrays_.push_back(r)) return fail("out of memory");
        }
      } else if (d.file == File::Addr) {
        usesAddr = true;
      } else if (d.file == File::In) {
        if (vertex_) {
          if (d.semantic == Semantic::None || d.semantic == Semantic::Generic) {
            if (d.first >= limits_.attributes || d.last >= limits_.attributes) return fail("too many vertex attributes");
            const uint32_t last = d.last >= d.first ? d.last + 1 : d.first + 1;
            if (last > maxIn) maxIn = last;
          } else {
            return fail("a vertex input the DXBC translator does not support");
          }
        } else {
          if (d.semantic == Semantic::Generic) {
            if (d.first >= limits_.varyings) return fail("too many varying inputs");
            maxIn = d.first + 1 > maxIn ? d.first + 1 : maxIn;
            SigElement e;
            e.name = d.semantic_index < 2 ? "COLOR" : "TEXCOORD";
            e.index = d.semantic_index < 2 ? d.semantic_index : d.semantic_index - 2;
            e.reg = d.first;
            if (!inSig_.push_back(e)) return fail("out of memory");
          } else if (d.semantic == Semantic::Position) {
            posIn_ = static_cast<int>(d.first);
          } else if (d.semantic == Semantic::Face) {
            faceIn_ = static_cast<int>(d.first);
          } else {
            return fail("a fragment input the DXBC translator does not support");
          }
        }
      } else if (d.file == File::Out) {
        if (vertex_) {
          if (d.semantic == Semantic::Position || d.semantic == Semantic::Generic || d.semantic == Semantic::ClipDist) {
            maxOut = d.last >= d.first ? d.last + 1 : d.first + 1 > maxOut ? d.last + 1 : maxOut;
          } else {
            return fail("a vertex output the DXBC translator does not support");
          }
        } else {
          if (d.semantic == Semantic::Color || d.semantic == Semantic::None) {
            if (d.first >= limits_.colors || d.first >= 4) return fail("too many colour outputs");
            maxOut = d.first + 1 > maxOut ? d.first + 1 : maxOut;
          } else if (d.semantic == Semantic::Position) {
            return fail("fragment depth output is not supported yet");
          } else {
            return fail("a fragment output the DXBC translator does not support");
          }
        }
      } else if (d.file == File::Const) {
        usesConst_ = true;
        if (d.last + 1 > maxConstRow_) maxConstRow_ = d.last + 1;
      } else if (d.file == File::Sview) {
        ResourceDecl r;
        r.unit = d.first;
        if (d.target == Target::T3D) r.dim = 5;
        else if (d.target == Target::Cube || d.target == Target::ShadowCube) r.dim = 6;
        else if (d.target == Target::T2DArray || d.target == Target::Shadow2DArray) r.dim = 8;
        else if (d.target == Target::T1D || d.target == Target::T2D || d.target == Target::Shadow1D || d.target == Target::Shadow2D || d.target == Target::None) r.dim = 3;
        else return fail("a texture target the DXBC translator does not support");
        if (!resources_.push_back(r)) return fail("out of memory");
      } else if (d.file == File::Sv) {
        if (vertex_) {
          uint32_t reg;
          if (d.semantic == Semantic::InstanceId) reg = 16;
          else if (d.semantic == Semantic::VertexId) reg = 17;
          else return fail("a vertex system value the DXBC translator does not support");
          if (d.first < svReg_.count()) svReg_[d.first] = reg;
        } else {
          return fail("a fragment system value the DXBC translator does not support");
        }
      }
    }
    attributes_ = maxIn;
    (void)maxOut;
    maxTempReg_ = maxTemp;
    usesAddr_ = usesAddr;
    // Scan the operands for temporaries and constants not covered by declarations (and for indirect addresses).
    for (const Instruction& ins : p_.instructions.view()) {
      for (uint32_t i = 0; i < ins.dst_count; ++i)
        if (!scan_operand(ins.dst[i], &maxTemp)) return false;
      for (uint32_t i = 0; i < ins.src_count; ++i)
        if (!scan_operand(ins.src[i], &maxTemp)) return false;
      if (ins.op == Op::Txl || ins.op == Op::Txb || ins.op == Op::Tex || ins.op == Op::Txf) {
        if (ins.src_count < 2 || ins.src[1].file != File::Samp) return fail("a texture lookup without a sampler");
        uint32_t unit = ins.src[1].index.value;
        if (unit >= limits_.samplers || unit >= 16) return fail("too many samplers");
        bool found = false;
        for (const ResourceDecl& r : resources_.view()) found = found || r.unit == unit;
        if (!found) {
          ResourceDecl r;
          r.unit = unit;
          r.dim = ins.target == Target::T3D ? 5 : (ins.target == Target::Cube ? 6 : (ins.target == Target::T2DArray ? 8 : 3));
          if (!resources_.push_back(r)) return fail("out of memory");
        }
      }
    }
    maxTempReg_ = maxTemp;
    if (maxTempReg_ > kMaxTemps) return fail("too many temporaries");
    return true;
  }

  bool scan_operand(const Operand& o, uint32_t* maxTemp) {
    if (o.index.indirect || o.dimension.indirect) {
      usesAddr_ = true;
      if (o.file == File::Temp || o.file == File::Const) {
        if (o.index.file != File::Addr) return fail("an indirect register other than through ADDR[0]");
      }
    }
    if (o.file == File::Temp) {
      uint32_t at = o.index.value >= 0 ? static_cast<uint32_t>(o.index.value) : 0;
      if (at + 1 > *maxTemp) *maxTemp = at + 1;
    } else if (o.file == File::Const) {
      usesConst_ = true;
      if (o.index.value >= 0) {
        uint32_t row = static_cast<uint32_t>(o.index.value) + 1;
        if (row > maxConstRow_) maxConstRow_ = row;
      }
    } else if (o.file == File::Imm) {
      if (static_cast<uint64_t>(o.index.value) >= p_.immediates.count()) return fail("an immediate index out of range");
    } else if (o.file == File::Samp || o.file == File::Sview) {
    } else if (o.file == File::Sv) {
    } else if (o.file == File::In || o.file == File::Out || o.file == File::Addr) {
    } else if (o.file == File::None) {
    } else {
      return fail("a register file the DXBC translator does not support");
    }
    return true;
  }

  // --- entry (face conversion, declarations) -------------------------------------------------------------------------------------------------------------
  bool emit_entry() {
    nextTemp_ = maxTempReg_;
    if (usesAddr_) {
      addrTemp_ = alloc_persistent();
    }
    if (!vertex_ && faceIn_ >= 0) faceTemp_ = alloc_persistent();
    if (vertex_ && flipY_) posTemp_ = alloc_persistent();
    scratchBase_ = nextTemp_;
    nextScratch_ = scratchBase_;
    maxTempUsed_ = scratchBase_;
    if (posTemp_ != 0xFFFFFFFFu) {
      begin(kDclMov);
      wdst_temp(posTemp_, 0xF);
      wimm_scalar(0);
      end();
    }
    if (!vertex_ && faceIn_ >= 0) {
      // faceTemp = front ? 1.0 : -1.0 (DXBC's SV_IsFrontFace is 0xFFFFFFFF / 0)
      begin(kDclMovc);
      wdst_temp(faceTemp_, 0xF);
      Source face;
      face.type = kOpInput;
      face.index = static_cast<uint32_t>(faceIn_);
      uint8_t swx[4] = {0, 0, 0, 0};
      memcpy(face.sw, swx, 4);
      wsrc(face);
      wimm_scalar([] { return bits_of(1.0f); }());
      wimm_scalar([] { return bits_of(-1.0f); }());
      end();
    }
    // Declarations for resources and inputs/outputs.
    for (const ResourceDecl& r : resources_.view()) {
      begin_decl(kDclResource | (r.dim << 11) | (4u << 24));
      woperand_token((kOpResource << 12) | (1u << 20) | 2 | (1u << 2) | (0xE4u << 4));
      put(r.unit);
      put(0x5555u);   // return type word (ignored by D3d9Dxbc for SM5 non-4.1 declarations)
      // The declaration token was already patched by begin_decl; keep the length consistent.
    }
    if (vertex_) {
      for (uint32_t i = 0; i < attributes_; ++i) {
        begin_decl(kDclInput | (3u << 24));
        woperand_token((kOpInput << 12) | (1u << 20) | 2 | (0xFu << 4));
        put(i);
      }
      for (const Declaration& d : p_.declarations.view()) {
        if (d.file != File::Sv) continue;
        uint32_t reg = d.first < svReg_.count() ? svReg_[d.first] : 0xFFFFFFFFu;
        if (reg == 0xFFFFFFFFu) return fail("a vertex system value declaration");
        begin_decl(kDclInputSgv | (4u << 24));
        woperand_token((kOpInput << 12) | (1u << 20) | 2 | (0xFu << 4));
        put(reg);
        put(d.semantic == Semantic::VertexId ? 6u : 8u);
      }
      for (const Declaration& d : p_.declarations.view()) {
        if (d.file != File::Out) continue;
        begin_decl(kDclOutput | (3u << 24));
        woperand_token((kOpOutput << 12) | (1u << 20) | 2 | (0xFu << 4));
        put(d.first);
        SigElement e;
        e.reg = d.first;
        e.mask = 0x0F;
        if (d.semantic == Semantic::Position) {
          e.name = "SV_Position";
          e.system = 1;
          e.index = 0;
          if (d.first != 0) return fail("the vertex position is not OUT[0]");
        } else if (d.semantic == Semantic::Generic) {
          e.name = d.semantic_index < 2 ? "COLOR" : "TEXCOORD";
          e.index = d.semantic_index < 2 ? d.semantic_index : d.semantic_index - 2;
        } else if (d.semantic == Semantic::ClipDist) {
          e.name = "SV_ClipDistance";
          e.system = 2;
          e.index = d.semantic_index;
        } else {
          return fail("a vertex output the DXBC translator does not support");
        }
        if (!outSig_.push_back(e)) return fail("out of memory");
      }
    } else {
      for (const Declaration& d : p_.declarations.view()) {
        if (d.file != File::In) continue;
        if (d.semantic == Semantic::Generic) {
          uint32_t mode = d.interpolation == Interpolation::Constant ? 1u : 2u;
          begin_decl(kDclInputPs | (mode << 11) | (3u << 24));
          woperand_token((kOpInput << 12) | (1u << 20) | 2 | (0xFu << 4));
          put(d.first);
        } else if (d.semantic == Semantic::Position) {
          begin_decl(kDclInputPsSiv | (2u << 11) | (4u << 24));
          woperand_token((kOpInput << 12) | (1u << 20) | 2 | (0xFu << 4));
          put(d.first);
          put(1u);   // SV_Position
        } else if (d.semantic == Semantic::Face) {
          begin_decl(kDclInputPsSgv | (4u << 24));
          woperand_token((kOpInput << 12) | (1u << 20) | 2 | (0xFu << 4));
          put(d.first);
          put(9u);   // SV_IsFrontFace
        }
      }
      for (const Declaration& d : p_.declarations.view()) {
        if (d.file != File::Out) continue;
        if (d.semantic == Semantic::Position) return fail("fragment depth output is not supported yet");
        begin_decl(kDclOutput | (3u << 24));
        woperand_token((kOpOutput << 12) | (1u << 20) | 2 | (0xFu << 4));
        put(d.first);
        SigElement e;
        e.name = "SV_Target";
        e.system = 64;
        e.index = d.first;
        e.reg = d.first;
        e.mask = 0x0F;
        if (!outSig_.push_back(e)) return fail("out of memory");
      }
    }
    if (usesConst_) {
      if (maxConstRow_ == 0) maxConstRow_ = 1;
      if (maxConstRow_ > limits_.const_rows || maxConstRow_ > 960) return fail("too many constant rows");
      begin_decl(kDclConstantBuffer | (4u << 24));
      put(0x00208000u);
      put(0);
      put(maxConstRow_);
    }
    return true;
  }

  uint32_t alloc_persistent() {
    uint32_t t = nextTemp_++;
    if (nextTemp_ > kMaxTemps) {
      fail("too many temporaries");
      return 0;
    }
    if (nextTemp_ > maxTempUsed_) maxTempUsed_ = nextTemp_;
    return t;
  }
  uint32_t scr() {
    uint32_t t = nextScratch_++;
    if (nextScratch_ > kMaxTemps) {
      fail("too many temporaries");
      return 0;
    }
    if (nextScratch_ > maxTempUsed_) maxTempUsed_ = nextScratch_;
    return t;
  }

  // --- low-level writers ---------------------------------------------------------------------------------------------------------------------------------
  void put(uint32_t w) {
    if (!decls_.push_back(w)) oom_ = true;
  }
  void cput(uint32_t w) {
    if (!code_.push_back(w)) oom_ = true;
  }
  void begin_decl(uint32_t token) { decls_.push_back(token); }
  void woperand_token(uint32_t t) { put(t); }

  void begin(uint32_t opcode, uint32_t flags = 0) {
    start_ = code_.count();
    token_ = opcode | flags;
    cput(0);
  }
  void end() {
    if (start_ < code_.count()) code_[start_] = token_ | (static_cast<uint32_t>(code_.count() - start_) << 24);
    else fail("out of memory");
  }
  void wdst_temp(uint32_t t, uint8_t mask) {
    cput((kOpTemp << 12) | (1u << 20) | 2 | (uint32_t{mask} << 4));
    cput(t);
  }
  void wdst_out(uint32_t t, uint8_t mask) {
    cput((kOpOutput << 12) | (1u << 20) | 2 | (uint32_t{mask} << 4));
    cput(t);
  }
  void wdst_null() { cput((kOpNull << 12) | 2); }

  void wtoken(uint32_t type, uint32_t index, const uint8_t sw[4], int mod) {
    uint32_t t = (type << 12) | (1u << 20) | 2 | (1u << 2) | (swizzle_bits(sw) << 4);
    if (mod) t |= 0x80000000u;
    cput(t);
    if (mod) cput(1u | (static_cast<uint32_t>(mod) << 6));
    cput(index);
  }
  void wimm_bits(const uint32_t bits[4], const uint8_t sw[4]) {
    cput((kOpImmediate << 12) | 2 | (1u << 2) | (0xE4u << 4));
    for (uint32_t i = 0; i < 4; ++i) cput(bits[sw[i] & 3]);
  }
  void wimm_scalar(uint32_t bits) {
    cput((kOpImmediate << 12) | 1);
    cput(bits);
  }
  void wimm_const(float v) { wimm_scalar(bits_of(v)); }
  void wimm_int(uint32_t v) { wimm_scalar(v); }

  void wsrc(const Source& s) {
    if (s.isImmediate) {
      wimm_bits(s.bits, s.sw);
      return;
    }
    if (s.relative) {
      uint32_t t = (kOpConstantBuffer << 12) | (2u << 20) | (3u << 25) | 2 | (1u << 2) | (swizzle_bits(s.sw) << 4);
      if (s.mod) t |= 0x80000000u;
      cput(t);
      if (s.mod) cput(1u | (static_cast<uint32_t>(s.mod) << 6));
      cput(0);   // cb0
      cput(s.cbBase);
      cput((kOpTemp << 12) | (1u << 20) | 2 | (1u << 2));   // sub-operand: r[cbTemp].x
      cput(s.cbTemp);
      return;
    }
    if (s.type == kOpConstantBuffer) {
      uint32_t t = (kOpConstantBuffer << 12) | (2u << 20) | 2 | (1u << 2) | (swizzle_bits(s.sw) << 4);
      if (s.mod) t |= 0x80000000u;
      cput(t);
      if (s.mod) cput(1u | (static_cast<uint32_t>(s.mod) << 6));
      cput(0);
      cput(s.index);
      return;
    }
    wtoken(s.type, s.index, s.sw, s.mod);
  }
  void wsampler(uint32_t unit) { wtoken(kOpSampler, unit, kIdentity, 0); }
  void wresource(uint32_t unit) { wtoken(kOpResource, unit, kIdentity, 0); }
  void wdst(uint32_t dstTemp, bool dstOut, uint8_t mask) {
    if (dstOut) wdst_out(dstTemp, mask);
    else wdst_temp(dstTemp, mask);
  }

  // --- source preparation --------------------------------------------------------------------------------------------------------------------------------
  bool prepare_source(const Operand& o, Source* s) {
    *s = Source();
    uint8_t sw[4];
    memcpy(sw, o.swizzle, 4);
    s->mod = o.absolute ? (o.negate ? 3 : 2) : (o.negate ? 1 : 0);
    memcpy(s->sw, sw, 4);
    if (o.file == File::Temp) {
      if (o.index.indirect) {
        if (!lower_array_read(o, s)) return false;
        return true;
      }
      if (o.index.value < 0) return fail("a negative temporary index");
      s->type = kOpTemp;
      s->index = static_cast<uint32_t>(o.index.value);
      return true;
    }
    if (o.file == File::In) {
      if (!vertex_) {
        if (static_cast<int>(o.index.value) == faceIn_) {
          if (faceTemp_ == 0xFFFFFFFFu) return fail("no face temporary");
          s->type = kOpTemp;
          s->index = faceTemp_;
          return true;
        }
        bool generic = false;
        for (const Declaration& d : p_.declarations.view())
          if (d.file == File::In && d.semantic == Semantic::Generic && d.first == static_cast<uint32_t>(o.index.value)) generic = true;
        if (!generic && static_cast<int>(o.index.value) != posIn_) return fail("an undeclared fragment input");
      } else if (o.index.value >= static_cast<int32_t>(attributes_)) {
        return fail("a vertex input beyond the declared attributes");
      }
      s->type = kOpInput;
      s->index = static_cast<uint32_t>(o.index.value);
      return true;
    }
    if (o.file == File::Sv) {
      if (!vertex_ || o.index.value < 0 || static_cast<uint32_t>(o.index.value) >= svReg_.count() || svReg_[o.index.value] == 0xFFFFFFFFu)
        return fail("a system value the DXBC translator does not support");
      s->type = kOpInput;
      s->index = svReg_[o.index.value];
      return true;
    }
    if (o.file == File::Const) {
      if (o.index.indirect) {
        if (addrTemp_ == 0xFFFFFFFFu) return fail("a relative constant without an address register");
        if (o.index.file != File::Addr) return fail("a relative constant through something other than ADDR[0]");
        s->type = kOpConstantBuffer;
        s->index = static_cast<uint32_t>(o.index.value);
        s->relative = true;
        s->cbBase = static_cast<uint32_t>(o.index.value);
        s->cbTemp = addrTemp_;
        return true;
      }
      s->type = kOpConstantBuffer;
      s->index = static_cast<uint32_t>(o.index.value);
      return true;
    }
    if (o.file == File::Imm) {
      if (static_cast<uint64_t>(o.index.value) >= p_.immediates.count()) return fail("an immediate index out of range");
      const Immediate& im = p_.immediates[static_cast<uint64_t>(o.index.value)];
      s->isImmediate = true;
      for (int i = 0; i < 4; ++i) s->bits[i] = im.bits[i];
      return settle_source(s);
    }
    return fail("a source register the DXBC translator does not support");
  }

  // A DXBC literal takes no modifier: give an immediate one a temporary first (before the instruction that reads it).
  bool settle_source(Source* s) {
    if (!s->isImmediate || !s->mod) return true;
    uint32_t tmp = scr();
    Source lit = *s;
    lit.mod = 0;
    begin(54);
    wdst_temp(tmp, 0xF);
    wsrc(lit);
    end();
    s->isImmediate = false;
    s->type = kOpTemp;
    s->index = tmp;
    return true;
  }

  void set_imm_source(Source* s, uint32_t v) {
    *s = Source();
    s->isImmediate = true;
    for (int i = 0; i < 4; ++i) s->bits[i] = v;
  }

  void scalarize(Source* s) {
    const uint8_t c = s->sw[0];
    for (int i = 0; i < 4; ++i) s->sw[i] = c;
  }
  void permute(Source* s, uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    uint8_t old[4];
    memcpy(old, s->sw, 4);
    s->sw[0] = old[a], s->sw[1] = old[b], s->sw[2] = old[c], s->sw[3] = old[d];
  }
  static void toggle_neg(Source* s) {
    s->mod ^= 1;
  }

  bool lower_array_read(const Operand& o, Source* out) {
    if (o.index.file != File::Addr) return fail("an indirect temporary not through ADDR[0]");
    if (addrTemp_ == 0xFFFFFFFFu) return fail("an indirect temporary without an address register");
    const ArrayRange* range = nullptr;
    for (const ArrayRange& r : arrays_.view())
      if (r.id == o.array) range = &r;
    if (!range) return fail("an array operand without its ARRAY declaration");
    uint32_t base = static_cast<uint32_t>(o.index.value);
    uint32_t res = scr();
    uint32_t cond = scr();
    begin(54);
    wdst_temp(res, 0xF);
    wimm_scalar(0);
    end();
    for (uint32_t t = range->first; t <= range->last; ++t) {
      begin(kDclIEq);
      wdst_temp(cond, 1);
      Source addr;
      addr.type = kOpTemp;
      addr.index = addrTemp_;
      uint8_t ax[4] = {0, 0, 0, 0};
      memcpy(addr.sw, ax, 4);
      wsrc(addr);
      wimm_int(t - base);
      end();
      begin(kDclMovc);
      wdst_temp(res, 0xF);
      Source c;
      c.type = kOpTemp;
      c.index = cond;
      memcpy(c.sw, ax, 4);
      wsrc(c);
      Source val;
      val.type = kOpTemp;
      val.index = t;
      memcpy(val.sw, kIdentity, 4);
      wsrc(val);
      Source old;
      old.type = kOpTemp;
      old.index = res;
      memcpy(old.sw, kIdentity, 4);
      wsrc(old);
      end();
    }
    out->type = kOpTemp;
    out->index = res;
    out->mod = o.absolute ? (o.negate ? 3 : 2) : (o.negate ? 1 : 0);
    memcpy(out->sw, o.swizzle, 4);
    out->isImmediate = false;
    out->relative = false;
    return true;
  }

  // --- code generation -----------------------------------------------------------------------------------------------------------------------------------
  bool emit_code() {
    bool ended = false;
    for (const Instruction& ins : p_.instructions.view()) {
      if (ended) break;
      nextScratch_ = scratchBase_;
      if (!emit_instruction(ins, &ended)) return false;
      if (why_) return false;
    }
    if (!ended) {
      begin(kDclRet);
      end();
    }
    return true;
  }

  bool emit_instruction(const Instruction& ins, bool* ended) {
    // Address register writes.
    if (ins.op == Op::Arl || ins.op == Op::Uarl || ins.op == Op::Arr) {
      if (ins.dst_count < 1 || ins.dst[0].file != File::Addr) return fail("a write to an address register without DCL ADDR");
      if (addrTemp_ == 0xFFFFFFFFu) {
        addrTemp_ = alloc_persistent();
        return fail("an address register without DCL ADDR[0]");
      }
      Source a;
      if (!prepare_source(ins.src[0], &a)) return false;
      scalarize(&a);
      begin(ins.op == Op::Uarl ? 54 : kDclFtoI);
      wdst_temp(addrTemp_, 1);
      wsrc(a);
      end();
      return true;
    }
    // Texture operations.
    if (ins.op == Op::Tex || ins.op == Op::Txl || ins.op == Op::Txb || ins.op == Op::Txf) return emit_texture(ins);
    if (ins.op == Op::Kill) {
      begin(kDclDiscard, kNonZero);
      wimm_const(1.0f);
      end();
      return true;
    }
    if (ins.op == Op::KillIf) {
      if (ins.src_count < 1) return fail("a malformed KILL_IF");
      Source a;
      if (!prepare_source(ins.src[0], &a)) return false;
      uint32_t cond = scr();
      begin(kDclLt);
      wdst_temp(cond, 0xF);
      wsrc(a);
      wimm_scalar(0);
      end();
      begin(kDclDiscard, kNonZero);
      Source c;
      c.type = kOpTemp;
      c.index = cond;
      memcpy(c.sw, kIdentity, 4);
      wsrc(c);
      end();
      return true;
    }
    if (ins.op == Op::If || ins.op == Op::Uif) {
      if (ins.src_count < 1) return fail("a malformed IF");
      Source a;
      if (!prepare_source(ins.src[0], &a)) return false;
      begin(kDclIf, kNonZero);
      wsrc(a);
      end();
      return true;
    }
    if (ins.op == Op::Else) { begin(kDclElse); end(); return true; }
    if (ins.op == Op::EndIf) { begin(kDclEndif); end(); return true; }
    if (ins.op == Op::BgnLoop) { begin(kDclLoop); end(); return true; }
    if (ins.op == Op::EndLoop) { begin(kDclEndloop); end(); return true; }
    if (ins.op == Op::Brk) { begin(kDclBreak); end(); return true; }
    if (ins.op == Op::Cont) { begin(kDclContinue); end(); return true; }
    if (ins.op == Op::End || ins.op == Op::Ret) {
      if (posTemp_ != 0xFFFFFFFFu) {
        Source p;
        p.type = kOpTemp;
        p.index = posTemp_;
        begin(kDclMov);
        wdst_out(0, 0xD);
        wsrc(p);
        end();
        p.mod = 1;
        begin(kDclMov);
        wdst_out(0, 0x2);
        wsrc(p);
        end();
      }
      begin(kDclRet);
      end();
      *ended = true;
      return true;
    }
    if (ins.op == Op::Nop) return true;

    // Destination set-up.
    if (ins.dst_count < 1) return fail("an instruction without a destination");
    const Operand& d = ins.dst[0];
    bool dstOut = false, dstIndirect = false;
    uint32_t dstTemp = 0;
    if (d.file == File::Out) {
      if (vertex_ && posTemp_ != 0xFFFFFFFFu && d.index.value == 0) {
        dstOut = false;
        dstTemp = posTemp_;
      } else {
        dstOut = true;
        dstTemp = static_cast<uint32_t>(d.index.value);
      }
    } else if (d.file == File::Temp) {
      if (d.index.indirect) {
        if (d.index.file != File::Addr || addrTemp_ == 0xFFFFFFFFu) return fail("an indirect destination without ADDR[0]");
        dstIndirect = true;
        dstTemp = scr();
      } else {
        dstTemp = static_cast<uint32_t>(d.index.value);
      }
    } else if (d.file == File::Addr) {
      return fail("an address destination outside ARL");
    } else {
      return fail("a destination register the DXBC translator does not support");
    }
    uint8_t mask = d.mask ? d.mask : 0xF;
    ConvertCtx ctx;
    ctx.dstTemp = dstTemp;
    ctx.dstOut = dstOut;
    ctx.dstIndirect = dstIndirect;
    ctx.realDst = dstTemp;
    ctx.mask = mask;
    ctx.sat = ins.saturate;
    // Lower the main operation to dstTemp, then scatter an indirect destination.
    if (!emit_operation(ins, ctx)) return false;
    if (dstIndirect) {
      const Operand& od = ins.dst[0];
      const ArrayRange* range = nullptr;
      for (const ArrayRange& r : arrays_.view())
        if (r.id == od.array) range = &r;
      if (!range) return fail("an indirect destination without its ARRAY declaration");
      uint32_t base = static_cast<uint32_t>(od.index.value);
      for (uint32_t t = range->first; t <= range->last; ++t) {
        uint32_t cond = scr();
        begin(kDclIEq);
        wdst_temp(cond, 1);
        Source addr;
        addr.type = kOpTemp;
        addr.index = addrTemp_;
        uint8_t ax[4] = {0, 0, 0, 0};
        memcpy(addr.sw, ax, 4);
        wsrc(addr);
        wimm_int(t - base);
        end();
        begin(kDclMovc);
        wdst_temp(t, mask);
        Source c;
        c.type = kOpTemp;
        c.index = cond;
        memcpy(c.sw, ax, 4);
        wsrc(c);
        Source nv;
        nv.type = kOpTemp;
        nv.index = dstTemp;
        memcpy(nv.sw, kIdentity, 4);
        wsrc(nv);
        Source old;
        old.type = kOpTemp;
        old.index = t;
        memcpy(old.sw, kIdentity, 4);
        wsrc(old);
        end();
      }
    }
    return true;
  }

  bool emit_op_direct(uint32_t opcode, const ConvertCtx& ctx, int sourceCount, Source* sources, bool sat = false) {
    begin(opcode, sat ? kSaturate : 0);
    wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
    for (int i = 0; i < sourceCount; ++i) wsrc(sources[i]);
    end();
    return true;
  }

  bool emit_operation(const Instruction& ins, const ConvertCtx& ctx) { return emit_operation_impl(ins, ctx); }

  bool prep(const Instruction& ins, Source* s, int count) {
    if (static_cast<int>(ins.src_count) < count) return fail("too few operands");
    for (int i = 0; i < count; ++i)
      if (!prepare_source(ins.src[i], &s[i])) return false;
    return true;
  }

  bool emit_operation_impl(const Instruction& ins, const ConvertCtx& ctx) {
    Source abc[3];
    Source& a = abc[0];
    Source& b = abc[1];
    Source& c = abc[2];
    switch (ins.op) {
      case Op::Mov:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(54, ctx, 1, &a, ctx.sat);
      case Op::Add:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclAdd, ctx, 2, &a, ctx.sat);
      case Op::Sub:
        if (!prep(ins, abc, 2)) return false;
        toggle_neg(&b);
        if (!settle_source(&b)) return false;
        return emit_op_direct(kDclAdd, ctx, 2, &a, ctx.sat);
      case Op::Mul:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclMul, ctx, 2, &a, ctx.sat);
      case Op::Mad:
      case Op::Fma:
        if (!prep(ins, abc, 3)) return false;
        return emit_op_direct(kDclMad, ctx, 3, &a, ctx.sat);
      case Op::Div:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclDiv, ctx, 2, &a, ctx.sat);
      case Op::Min:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclMin, ctx, 2, &a, ctx.sat);
      case Op::Max:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclMax, ctx, 2, &a, ctx.sat);
      case Op::Dp2:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclDp2, ctx, 2, &a, ctx.sat);
      case Op::Dp3:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclDp3, ctx, 2, &a, ctx.sat);
      case Op::Dp4:
        if (!prep(ins, abc, 2)) return false;
        return emit_op_direct(kDclDp4, ctx, 2, &a, ctx.sat);
      case Op::Abs:
        if (!prep(ins, abc, 1)) return false;
        a.mod = 2;
        if (!settle_source(&a)) return false;
        return emit_op_direct(54, ctx, 1, &a, ctx.sat);
      case Op::Frc:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclFrc, ctx, 1, &a, ctx.sat);
      case Op::Flr:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclRoundNi, ctx, 1, &a, ctx.sat);
      case Op::Ceil:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclRoundPi, ctx, 1, &a, ctx.sat);
      case Op::Trunc:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclRoundZ, ctx, 1, &a, ctx.sat);
      case Op::Round:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclRoundNe, ctx, 1, &a, ctx.sat);
      case Op::Sqrt:
        if (!prep(ins, abc, 1)) return false;
        return emit_op_direct(kDclSqrt, ctx, 1, &a, ctx.sat);
      case Op::Rcp: {
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        Source one;
        set_imm_source(&one, bits_of(1.0f));
        Source s[2] = {one, a};
        return emit_op_direct(kDclDiv, ctx, 2, s, ctx.sat);
      }
      case Op::Rsq:
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        return emit_op_direct(kDclRsq, ctx, 1, &a, ctx.sat);
      case Op::Ex2:
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        return emit_op_direct(kDclExp, ctx, 1, &a, ctx.sat);
      case Op::Lg2:
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        return emit_op_direct(kDclLog, ctx, 1, &a, ctx.sat);
      case Op::Pow: {
        if (!prep(ins, abc, 2)) return false;
        scalarize(&a);
        scalarize(&b);
        uint32_t t = scr();
        begin(kDclLog);
        wdst_temp(t, 0xF);
        wsrc(a);
        end();
        Source tb;
        tb.type = kOpTemp;
        tb.index = t;
        memcpy(tb.sw, kIdentity, 4);
        begin(kDclMul);
        wdst_temp(t, 0xF);
        wsrc(tb);
        wsrc(b);
        end();
        begin(kDclExp, ctx.sat ? kSaturate : 0);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(tb);
        end();
        return true;
      }
      case Op::Sin: {
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        begin(kDclSincos, ctx.sat ? kSaturate : 0);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wdst_null();
        wsrc(a);
        end();
        return true;
      }
      case Op::Cos: {
        if (!prep(ins, abc, 1)) return false;
        scalarize(&a);
        begin(kDclSincos, ctx.sat ? kSaturate : 0);
        wdst_null();
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(a);
        end();
        return true;
      }
      case Op::Lrp: {
        if (!prep(ins, abc, 3)) return false;
        uint32_t t = scr();
        Source negc = c;
        toggle_neg(&negc);
        if (!settle_source(&negc)) return false;
        begin(kDclAdd);
        wdst_temp(t, 0xF);
        wsrc(b);
        wsrc(negc);
        end();
        Source tc;
        tc.type = kOpTemp;
        tc.index = t;
        memcpy(tc.sw, kIdentity, 4);
        begin(kDclMad, ctx.sat ? kSaturate : 0);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(a);
        wsrc(tc);
        wsrc(c);
        end();
        return true;
      }
      case Op::Cmp: {
        if (!prep(ins, abc, 3)) return false;
        uint32_t t = scr();
        begin(kDclLt);
        wdst_temp(t, 0xF);
        wsrc(a);
        wimm_scalar(0);
        end();
        Source tc;
        tc.type = kOpTemp;
        tc.index = t;
        memcpy(tc.sw, kIdentity, 4);
        Source s[3] = {tc, b, c};
        return emit_op_direct(kDclMovc, ctx, 3, s, ctx.sat);
      }
      case Op::Slt:
      case Op::Sge:
      case Op::Seq:
      case Op::Sne:
      case Op::Sgt:
      case Op::Sle: {
        if (!prep(ins, abc, 2)) return false;
        uint32_t op = ins.op == Op::Slt || ins.op == Op::Sgt ? kDclLt : ins.op == Op::Sge || ins.op == Op::Sle ? kDclGe : ins.op == Op::Seq ? kDclEq : kDclNe;
        if (ins.op == Op::Sgt || ins.op == Op::Sle) {
          Source tmp = a;
          a = b;
          b = tmp;
        }
        uint32_t t = scr();
        begin(op);
        wdst_temp(t, 0xF);
        wsrc(a);
        wsrc(b);
        end();
        Source tc;
        tc.type = kOpTemp;
        tc.index = t;
        memcpy(tc.sw, kIdentity, 4);
        Source one;
        set_imm_source(&one, bits_of(1.0f));
        Source s[2] = {tc, one};
        return emit_op_direct(kDclAnd, ctx, 2, s, false);
      }
      case Op::Fslt:
      case Op::Fsge:
      case Op::Fseq:
      case Op::Fsne: {
        if (!prep(ins, abc, 2)) return false;
        uint32_t op = ins.op == Op::Fslt ? kDclLt : ins.op == Op::Fsge ? kDclGe : ins.op == Op::Fseq ? kDclEq : kDclNe;
        return emit_op_direct(op, ctx, 2, &a, ctx.sat);
      }
      case Op::Ddx:
      case Op::Ddy:
      case Op::DdxFine:
      case Op::DdyFine: {
        if (!prep(ins, abc, 1)) return false;
        const bool ddy = ins.op == Op::Ddy || ins.op == Op::DdyFine;
        if (ddy && flipY_) {
          // (Direct3D's DDY is positive down the screen, GL's dFdy is positive up: the device flips Y, so negate it back.)
          const uint32_t t = scr();
          ConvertCtx tmp = ctx;
          tmp.dstTemp = t;
          tmp.dstOut = false;
          if (!emit_op_direct(kDclDdy, tmp, 1, &a)) return false;
          Source s;
          s.type = kOpTemp;
          s.index = t;
          s.mod = 1;
          return emit_op_direct(kDclMov, ctx, 1, &s);
        }
        return emit_op_direct(ddy ? kDclDdy : kDclDdx, ctx, 1, &a);
      }
      default:
        break;
    }
    // Integer, bit, comparison and remaining operations.
    switch (ins.op) {
      case Op::Useq: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIEq, ctx, 2, &a);
      case Op::Usne: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclINe, ctx, 2, &a);
      case Op::Islt: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclILt, ctx, 2, &a);
      case Op::Isge: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIGe, ctx, 2, &a);
      case Op::Uslt: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclULt, ctx, 2, &a);
      case Op::Usge: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclUGe, ctx, 2, &a);
      case Op::Uadd: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIAdd, ctx, 2, &a);
      case Op::Ineg: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclINeg, ctx, 1, &a);
      case Op::Umul: {
        if (!prep(ins, abc, 2)) return false;
        begin(81);
        wdst_null();
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(a);
        wsrc(b);
        end();
        return true;
      }
      case Op::Umad: if (!prep(ins, abc, 3)) return false; return emit_op_direct(kDclUMad, ctx, 3, &a);
      case Op::Imin: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIMin, ctx, 2, &a);
      case Op::Imax: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIMax, ctx, 2, &a);
      case Op::Umin: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclUMin, ctx, 2, &a);
      case Op::Umax: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclUMax, ctx, 2, &a);
      case Op::Udiv: {
        if (!prep(ins, abc, 2)) return false;
        begin(78);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wdst_null();
        wsrc(a);
        wsrc(b);
        end();
        return true;
      }
      case Op::Umod: {
        if (!prep(ins, abc, 2)) return false;
        begin(78);
        wdst_null();
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(a);
        wsrc(b);
        end();
        return true;
      }
      case Op::And: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclAnd, ctx, 2, &a);
      case Op::Or: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclOr, ctx, 2, &a);
      case Op::Xor: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclXor, ctx, 2, &a);
      case Op::Not: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclNot, ctx, 1, &a);
      case Op::Shl: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIShl, ctx, 2, &a);
      case Op::Ishr: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclIShr, ctx, 2, &a);
      case Op::Ushr: if (!prep(ins, abc, 2)) return false; return emit_op_direct(kDclUShr, ctx, 2, &a);
      case Op::F2i: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclFtoI, ctx, 1, &a);
      case Op::F2u: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclFtoU, ctx, 1, &a);
      case Op::I2f: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclItoF, ctx, 1, &a);
      case Op::U2f: if (!prep(ins, abc, 1)) return false; return emit_op_direct(kDclUtoF, ctx, 1, &a);
      case Op::Ucmp: {
        if (!prep(ins, abc, 3)) return false;
        Source s[3] = {a, b, c};
        return emit_op_direct(kDclMovc, ctx, 3, s, ctx.sat);
      }
      case Op::Ssg: {
        if (!prep(ins, abc, 1)) return false;
        uint32_t neg = scr(), pos = scr();
        Source zero;
        set_imm_source(&zero, 0);
        begin(kDclLt);
        wdst_temp(neg, 0xF);
        wsrc(a);
        wsrc(zero);
        end();
        begin(kDclLt);
        wdst_temp(pos, 0xF);
        wsrc(zero);
        wsrc(a);
        end();
        Source mn, mp;
        mn.type = kOpTemp; mn.index = neg; memcpy(mn.sw, kIdentity, 4);
        mp.type = kOpTemp; mp.index = pos; memcpy(mp.sw, kIdentity, 4);
        Source minusOne, one;
        set_imm_source(&minusOne, bits_of(-1.0f));
        set_imm_source(&one, bits_of(1.0f));
        begin(kDclMovc);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(mn);
        wsrc(minusOne);
        wsrc(zero);
        end();
        Source prev;
        prev.type = kOpTemp;
        prev.index = ctx.dstTemp;
        memcpy(prev.sw, kIdentity, 4);
        begin(kDclMovc, ctx.sat ? kSaturate : 0);
        wdst(ctx.dstTemp, ctx.dstOut, ctx.mask);
        wsrc(mp);
        wsrc(one);
        wsrc(prev);
        end();
        return true;
      }
      case Op::Xpd: {
        if (!prep(ins, abc, 2)) return false;
        uint32_t t1 = scr(), t2 = scr();
        Source ayzx = a, bzxy = b, azxy = a, byzx = b;
        permute(&ayzx, 1, 2, 0, 3);
        permute(&bzxy, 2, 0, 1, 3);
        permute(&azxy, 2, 0, 1, 3);
        permute(&byzx, 1, 2, 0, 3);
        begin(kDclMul);
        wdst_temp(t1, 0xF);
        wsrc(ayzx);
        wsrc(bzxy);
        end();
        begin(kDclMul);
        wdst_temp(t2, 0xF);
        wsrc(azxy);
        wsrc(byzx);
        end();
        Source s1, s2;
        s1.type = kOpTemp; s1.index = t1; memcpy(s1.sw, kIdentity, 4);
        s2.type = kOpTemp; s2.index = t2; memcpy(s2.sw, kIdentity, 4);
        uint8_t m = ctx.mask & 0x7;
        if (m) {
          begin(kDclAdd);
          toggle_neg(&s2);
          wdst(ctx.dstTemp, ctx.dstOut, m);
          wsrc(s1);
          wsrc(s2);
          end();
        }
        if (ctx.mask & 8) {
          begin(54);
          wdst(ctx.dstTemp, ctx.dstOut, 8);
          wimm_const(1.0f);
          end();
        }
        if (ctx.sat && m) {
          // saturate already applied by the add? (TGSI XPD has no sat modifier in the producers; harmless if present)
        }
        return true;
      }
      case Op::Txp:
      case Op::Txd:
      case Op::Txq:
      case Op::Lodq:
      case Op::Txqs:
      case Op::Tg4:
      case Op::Tex2:
      case Op::Txl2:
      case Op::Txb2:
      case Op::Idiv:
      case Op::Mod:
      case Op::UmulHi:
      case Op::ImulHi:
      case Op::Iabs:
      case Op::Isgn:
      case Op::Popc:
      case Op::Lsb:
      case Op::Imsb:
      case Op::Umsb:
      case Op::Ubfe:
      case Op::Ibfe:
      case Op::Bfi:
      case Op::Brev:
      case Op::InterpCentroid:
      case Op::InterpSample:
      case Op::InterpOffset:
      case Op::Load:
      case Op::Store:
      case Op::Resq:
      case Op::Dadd:
      case Op::Dmul:
      case Op::Ddiv:
      case Op::Dfma:
      case Op::Dmad:
      case Op::Drcp:
      case Op::Dsqrt:
      case Op::Drsq:
      case Op::Dmin:
      case Op::Dmax:
      case Op::Dmov:
      case Op::Dneg:
      case Op::Dabs:
      case Op::Dseq:
      case Op::Dsge:
      case Op::Dslt:
      case Op::Dsne:
      case Op::D2f:
      case Op::D2i:
      case Op::D2u:
      case Op::F2d:
      case Op::I2d:
      case Op::U2d:
      case Op::Dph:
      case Op::Dst:
      case Op::Lit:
      case Op::Exp:
      case Op::Log:
      case Op::Emit:
      case Op::EndPrim:
      case Op::Membar:
      case Op::Barrier:
      case Op::SparseBegin:
      case Op::SparseEnd:
      default:
        return fail("a TGSI operation the DXBC translator does not support");
    }
  }

  bool emit_texture(const Instruction& ins) {
    if (ins.dst_count < 1 || ins.src_count < 2) return fail("a malformed texture lookup");
    const Operand& d = ins.dst[0];
    bool dstOut = d.file == File::Out;
    uint32_t dst = static_cast<uint32_t>(d.index.value);
    if (d.file != File::Temp && d.file != File::Out) return fail("a texture destination the DXBC translator does not support");
    uint8_t mask = d.mask ? d.mask : 0xF;
    Source coord;
    if (!prepare_source(ins.src[0], &coord)) return false;
    uint32_t unit = static_cast<uint32_t>(ins.src[1].index.value);
    if (ins.op == Op::Txf) {
      begin(kDclLd);
      wdst(dst, dstOut, mask);
      wsrc(coord);
      wresource(unit);
      end();
      return true;
    }
    if (ins.op == Op::Tex) {
      begin(kDclSample);
      wdst(dst, dstOut, mask);
      wsrc(coord);
      wresource(unit);
      wsampler(unit);
      end();
      return true;
    }
    // TXL and TXB take the level or bias from the coordinate's w.
    Source level = coord;
    uint8_t w = coord.sw[3];
    for (int i = 0; i < 4; ++i) level.sw[i] = w;
    if (level.isImmediate) {
      uint32_t tmp = scr();
      Source materialized = coord;
      begin(54);
      wdst_temp(tmp, 0xF);
      wsrc(materialized);
      end();
      materialized.type = kOpTemp;
      materialized.index = tmp;
      materialized.isImmediate = false;
      coord = materialized;
      level = materialized;
      w = coord.sw[3];
      for (int i = 0; i < 4; ++i) level.sw[i] = w;
    }
    if (ins.op == Op::Txb) {
      // D3d9Dxbc takes sample_b for 2D textures only.
      for (const ResourceDecl& r : resources_.view())
        if (r.unit == unit && r.dim != 3) return fail("texture bias on a non-2D texture");
      begin(kDclSampleB);
      wdst(dst, dstOut, mask);
      wsrc(coord);
      wresource(unit);
      wsampler(unit);
      wsrc(level);
      end();
      return true;
    }
    begin(kDclSampleL);
    wdst(dst, dstOut, mask);
    wsrc(coord);
    wresource(unit);
    wsampler(unit);
    wsrc(level);
    end();
    return true;
  }

  // --- declarations and container assembly --------------------------------------------------------------------------------------------------------------
  bool emit_declarations() { return true; }

  bool build_signature(ByteBuffer* chunk, const List<SigElement>& elements) {
    const uint32_t n = static_cast<uint32_t>(elements.count());
    uint32_t names = 0;
    for (const SigElement& e : elements.view()) names += static_cast<uint32_t>(strlen(e.name)) + 1;
    if (!chunk->put32(n) || !chunk->put32(8)) return false;
    uint32_t nameAt = 8 + 24 * n;
    for (const SigElement& e : elements.view()) {
      if (!chunk->put32(nameAt) || !chunk->put32(e.index) || !chunk->put32(e.system) || !chunk->put32(3) || !chunk->put32(e.reg) || !chunk->put32(e.mask)) return false;
      const uint32_t len = static_cast<uint32_t>(strlen(e.name)) + 1;
      nameAt += len;
    }
    for (const SigElement& e : elements.view()) {
      if (!chunk->append(ConstByteView(reinterpret_cast<const uint8_t*>(e.name), strlen(e.name) + 1))) return false;
    }
    return true;
  }

  bool build_container(ByteBuffer* out) {
    ByteBuffer isgn(allocator_), osgn(allocator_), shex(allocator_);
    if (!build_signature(&isgn, inSig_)) return fail("out of memory");
    if (!build_signature(&osgn, outSig_)) return fail("out of memory");
    uint32_t totalTemps = maxTempUsed_ > maxTempReg_ ? maxTempUsed_ : maxTempReg_;
    if (totalTemps > kMaxTemps) return fail("too many temporaries");
    List<uint32_t> program(allocator_);
    if (!program.push_back(kDclTemps | (2u << 24))) return fail("out of memory");
    if (!program.push_back(totalTemps)) return fail("out of memory");
    for (uint32_t w : decls_.view())
      if (!program.push_back(w)) return fail("out of memory");
    for (uint32_t w : code_.view())
      if (!program.push_back(w)) return fail("out of memory");
    const uint32_t version = (vertex_ ? (1u << 16) : 0u) | 0x50u;
    if (!shex.put32(version) || !shex.put32(static_cast<uint32_t>(program.count() + 2))) return fail("out of memory");
    for (uint32_t w : program.view())
      if (!shex.put32(w)) return fail("out of memory");
    out->clear();
    const uint32_t off0 = 44;
    const uint32_t off1 = off0 + 8 + static_cast<uint32_t>(isgn.size());
    const uint32_t off2 = off1 + 8 + static_cast<uint32_t>(osgn.size());
    const uint32_t total = off2 + 8 + static_cast<uint32_t>(shex.size());
    auto p32 = [&](uint32_t v) { return out->put32(v); };
    bool ok = out->put_tag("DXBC") && out->put_zeros(16) && p32(1) && p32(total) && p32(3) && p32(off0) && p32(off1) && p32(off2);
    auto chunk = [&](const char* tag, const ByteBuffer& data, bool last) {
      return out->put_tag(tag) && p32(static_cast<uint32_t>(data.size())) && out->append(data.view()) && (last || true);
    };
    ok = ok && chunk("ISGN", isgn, false) && chunk("OSGN", osgn, false) && chunk("SHEX", shex, true);
    if (!ok) return fail("out of memory");
    return true;
  }

  allocators::IAllocator& allocator_;
  Program& p_;
  const DxbcLimits& limits_;
  bool vertex_;
  bool flipY_ = false;
  const char* why_ = nullptr;
  bool oom_ = false;
  List<uint32_t> decls_, code_;
  List<ArrayRange> arrays_;
  List<ResourceDecl> resources_;
  List<SigElement> inSig_, outSig_;
  List<uint32_t> svReg_;
  uint32_t attributes_ = 0;
  int posIn_ = -1, faceIn_ = -1;
  uint32_t maxTempReg_ = 0, maxTempUsed_ = 0, nextTemp_ = 0, scratchBase_ = 0, nextScratch_ = 0;
  uint32_t addrTemp_ = 0xFFFFFFFFu, faceTemp_ = 0xFFFFFFFFu, posTemp_ = 0xFFFFFFFFu;
  bool usesAddr_ = false, usesConst_ = false;
  uint32_t maxConstRow_ = 0;
  uint32_t start_ = 0, token_ = 0;
};

}  // namespace

bool translate_tgsi_to_dxbc(allocators::IAllocator& a, StringView tgsi, ByteBuffer* out, const char** why, const DxbcLimits& limits, bool flip_y) {
  if (why) *why = nullptr;
  out->clear();
  Program program(a);
  ParseError error;
  if (!parse(tgsi, &program, &error)) {
    if (why) *why = "the TGSI text cannot be parsed";
    return false;
  }
  Converter conv(a, program, limits, flip_y);
  if (!conv.convert(out)) {
    out->clear();
    if (why) *why = conv.why() ? conv.why() : "the shader cannot be translated to DXBC";
    return false;
  }
  return true;
}

bool translate_to_dxbc(allocators::IAllocator& a, const shader::Module& vs, const shader::Module& fs, const DxbcStages& stages, ArrayView<const TgsiLink> links, DxbcProgram* out,
                       const char** why, const DxbcLimits& limits) {
  if (why) *why = nullptr;
  if (stages.gs || stages.tcs || stages.tes) {
    if (why) *why = "geometry and tessellation shaders are not supported by the DXBC translator";
    return false;
  }
  TgsiStages tg;
  tg.patch_vertices = stages.patch_vertices;
  tg.clip = stages.clip;
  tg.outputs = stages.outputs;
  TgsiLimits tl;
  tl.const_rows = limits.const_rows;
  tl.attributes = limits.attributes;
  tl.varyings = limits.varyings;
  tl.samplers = limits.samplers;
  tl.colors = limits.colors;
  TgsiProgram tp(a);
  if (!translate_program_to_tgsi(a, vs, fs, tg, links, &tp, why, tl)) return false;
  out->const_rows = tp.const_rows;
  out->varyings = tp.varyings;
  out->uses_frag_coord = tp.uses_frag_coord;
  out->no_color = tp.no_color;
  out->color_outputs = tp.color_outputs;
  out->fail_line = tp.fail_line;
  out->fail_stage = tp.fail_stage;
  for (const TgsiConstant& c : tp.constants.view())
    if (!out->constants.push_back(c)) { if (why) *why = "out of memory"; return false; }
  for (const TgsiAttribute& at : tp.attributes.view())
    if (!out->attributes.push_back(at)) { if (why) *why = "out of memory"; return false; }
  for (const TgsiSampler& s : tp.samplers.view())
    if (!out->samplers.push_back(s)) { if (why) *why = "out of memory"; return false; }
  if (!tp.gs.empty() || !tp.tcs.empty() || !tp.tes.empty()) {
    if (why) *why = "geometry and tessellation shaders are not supported by the DXBC translator";
    return false;
  }
  const char* stageWhy = nullptr;
  if (!translate_tgsi_to_dxbc(a, StringView(tp.vs.data(), tp.vs.size()), &out->vs, &stageWhy, limits)) {
    if (why) *why = stageWhy ? stageWhy : "the vertex shader cannot be translated to DXBC";
    return false;
  }
  if (!translate_tgsi_to_dxbc(a, StringView(tp.fs.data(), tp.fs.size()), &out->fs, &stageWhy, limits)) {
    if (why) *why = stageWhy ? stageWhy : "the fragment shader cannot be translated to DXBC";
    return false;
  }
  return true;
}

}  // namespace webgl
