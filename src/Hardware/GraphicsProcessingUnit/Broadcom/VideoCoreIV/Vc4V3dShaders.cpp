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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

namespace hardware::vc4_v3d {

namespace {

using namespace qpu;

// VPM setup words (11.5): horizontal, 32-bit, stride 1, from word 0; the read setup carries the word count (0 means 16).
constexpr uint32_t kVpmSetupBase = 0x00001a00;
constexpr uint32_t vpm_read_setup(uint32_t words) { return kVpmSetupBase | (words & 0xf) << 20; }

// Collects instructions; the first one that cannot be encoded or appended fails the whole program.
struct Program {
  explicit Program(List<uint64_t>& out) : out(out) {}
  List<uint64_t>& out;
  bool ok = true;

  void word(Optional<uint64_t> encoded) {
    if (!ok) return;
    if (!encoded.has_value() || !out.push_back(encoded.value())) [[unlikely]] ok = false;
  }
  void alu(const Alu& instruction) { word(encode(instruction)); }
  void nop() { word(kNop); }
  void signal(uint32_t s) { alu(signal_nop(s)); }
  // waddr = a | a on the ADD unit (a move), regfile A side unless `to_b`.
  void move(uint32_t waddr, uint32_t source_mux, uint32_t raddr_a = raddr::kNop, uint32_t raddr_b = raddr::kNop, bool to_b = false) {
    Alu instruction = add_only(add::kOr, waddr, source_mux, source_mux, raddr_a, raddr_b);
    instruction.ws = to_b;
    alu(instruction);
  }
  void fmul(uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a = raddr::kNop, uint32_t raddr_b = raddr::kNop) {
    alu(mul_only(mul::kFmul, waddr, a, b, raddr_a, raddr_b));
  }
  void fadd(uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a = raddr::kNop) { alu(add_only(add::kFadd, waddr, a, b, raddr_a)); }
  // ftoi into regfile A with a 16-bit half pack (PM = 0).
  void ftoi_half(uint32_t regfile_a, uint32_t source_mux, uint32_t pack) {
    Alu instruction = add_only(add::kFtoi, regfile_a, source_mux, source_mux);
    instruction.pack = pack;
    alu(instruction);
  }
  // Load immediate through the ADD port (regfile A side) or the MUL port (regfile B side).
  void load(uint32_t waddr, uint32_t value, bool b_side) {
    LoadImmediate instruction;
    instruction.value = value;
    if (b_side) {
      instruction.waddr_mul = waddr;
      instruction.cond_add = cond::kNever;
      instruction.cond_mul = cond::kAlways;
    } else {
      instruction.waddr_add = waddr;
    }
    word(encode(instruction));
  }
  // PROG_END and its delay slots; a fragment shader releases the scoreboard on the last one.
  void end(bool fragment) {
    signal(sig::kProgEnd);
    nop();
    if (fragment) {
      signal(sig::kScoreboardUnlock);
    } else {
      nop();
    }
  }
};

// The screen-space part of the coordinate and vertex shaders (11.5): the position is in ra0..ra3 and the program writes Xs|Ys, Zs and 1/Wc.
// Uniforms x_scale, y_scale, z_scale, z_offset.
void emit_screen_space(Program& p) {
  p.move(waddr::kSfuRecip, mux::kA, 3);                 // r4 = 1 / Wc three instructions later
  p.nop();
  p.nop();
  p.fmul(waddr::kAcc0, mux::kA, mux::kR4, 0);           // r0 = Xc / Wc
  p.fmul(waddr::kAcc1, mux::kA, mux::kR4, 1);           // r1 = Yc / Wc
  p.fmul(waddr::kAcc2, mux::kA, mux::kR4, 2);           // r2 = Zc / Wc
  p.fmul(waddr::kAcc0, mux::kR0, mux::kA, raddr::kUnif);   // * x_scale
  p.fmul(waddr::kAcc1, mux::kR1, mux::kA, raddr::kUnif);   // * y_scale
  p.fmul(waddr::kAcc2, mux::kR2, mux::kA, raddr::kUnif);   // * z_scale
  p.fadd(waddr::kAcc2, mux::kR2, mux::kA, raddr::kUnif);   // + z_offset
  p.ftoi_half(4, mux::kR0, pack_a::k16a);               // ra4 = Xs in the low half
  p.ftoi_half(4, mux::kR1, pack_a::k16b);               // ... Ys in the high half
  p.nop();                                              // (ra4 is not readable in the next instruction)
  p.move(waddr::kVpm, mux::kA, 4);                      // Xs | Ys
  p.move(waddr::kVpm, mux::kR2);                        // Zs
  p.move(waddr::kVpm, mux::kR4);                        // 1 / Wc
}

void emit_coordinate(Program& p) {
  p.load(waddr::kVpmvcdSetup, vpm_read_setup(kBuiltinPositionWords), false);   // vr_setup (A side)
  p.load(waddr::kVpmvcdSetup, kVpmSetupBase, true);                            // vw_setup (B side)
  for (uint32_t i = 0; i < kBuiltinPositionWords; ++i) p.move(i, mux::kA, raddr::kVpm);   // ra0..ra3 = Xc, Yc, Zc, Wc
  p.nop();
  for (uint32_t i = 0; i < kBuiltinPositionWords; ++i) p.move(waddr::kVpm, mux::kA, i);   // the clip-space position
  emit_screen_space(p);
  p.end(false);
}

void emit_vertex(Program& p, uint32_t varyings) {
  p.load(waddr::kVpmvcdSetup, vpm_read_setup(kBuiltinPositionWords + varyings), false);
  p.load(waddr::kVpmvcdSetup, kVpmSetupBase, true);
  for (uint32_t i = 0; i < kBuiltinPositionWords; ++i) p.move(i, mux::kA, raddr::kVpm);
  for (uint32_t i = 0; i < varyings; ++i) p.move(i, mux::kA, raddr::kVpm, raddr::kNop, true);   // rb0.. = the varying components
  p.nop();
  emit_screen_space(p);
  for (uint32_t i = 0; i < varyings; ++i) p.move(waddr::kVpm, mux::kB, raddr::kNop, i);
  p.end(false);
}

void emit_constant_color(Program& p, bool depth) {
  p.nop();   // no TLB access in the first two instructions (11.8)
  p.nop();
  if (depth) p.move(waddr::kTlbZ, mux::kB, raddr::kNop, raddr::kFragPayloadZw);   // tlb_z = the interpolated Z (rb15)
  p.move(waddr::kTlbColorAll, mux::kA, raddr::kUnif);
  p.end(true);
}

// The small-immediate encoding of 1.0 (the MUL unit's colour pack converts the product).
constexpr uint32_t kSmallOne = 32;
// The MUL packs that put red, green, blue and alpha into the bytes of a B8G8R8A8 word (blue in byte a, alpha in byte d).
constexpr uint32_t kChannelPack[kColorVaryings] = {pack_mul::k8c, pack_mul::k8b, pack_mul::k8a, pack_mul::k8d};
constexpr uint32_t kSource = 0;      // ra0: the packed source colour
constexpr uint32_t kAlphaRep = 1;    // rb1: the source alpha in every byte

// waddr = a * 1.0 on the MUL unit with a colour pack (PM = 1), into regfile A (`to_a`, WS = 1) or B.
void pack_color(Program& p, uint32_t waddr, uint32_t source_mux, uint32_t pack, bool to_a) {
  Alu instruction = mul_only(mul::kFmul, waddr, source_mux, mux::kB, raddr::kNop, kSmallOne);
  instruction.sig = sig::kSmallImm;
  instruction.pm = true;
  instruction.pack = pack;
  instruction.ws = to_a;
  p.alu(instruction);
}

// Source over destination (see the header): ra0 the source word, rb1 its alpha replicated, both written at least two instructions earlier.
void emit_blend(Program& p) {
  p.load(waddr::kAcc2, 0xff000000u, false);                                          // r2 = alpha byte 255
  p.alu(add_only(add::kOr, waddr::kAcc3, mux::kR2, mux::kB, raddr::kNop, kAlphaRep));   // r3 = (a, a, a, 1)
  Alu factors = add_only(add::kNot, waddr::kAcc2, mux::kB, mux::kB, kSource, kAlphaRep);   // r2 = 1 - a in every byte
  factors.mul.op = mul::kV8muld;                                                     // r1 = source * (a, a, a, 1)
  factors.mul.waddr = waddr::kAcc1;
  factors.mul.cond = cond::kAlways;
  factors.mul.a = mux::kA;
  factors.mul.b = mux::kR3;
  p.alu(factors);
  p.signal(sig::kColorLoad);                                                         // r4 = the destination
  p.alu(mul_only(mul::kV8muld, waddr::kAcc3, mux::kR4, mux::kR2));                   // r3 = destination * (1 - a)
  p.alu(add_only(add::kV8adds, waddr::kTlbColorAll, mux::kR1, mux::kR3));
}

void emit_textured(Program& p, const BuiltinShaderOptions& options) {
  // s and t: vary * W (ra15) + r5 (the C coefficient the vary read loads).
  p.fmul(waddr::kAcc0, mux::kA, mux::kB, raddr::kFragPayloadZw, raddr::kVary);
  p.fadd(waddr::kAcc0, mux::kR0, mux::kR5);
  p.fmul(waddr::kAcc1, mux::kA, mux::kB, raddr::kFragPayloadZw, raddr::kVary);
  p.fadd(waddr::kAcc1, mux::kR1, mux::kR5);
  p.move(waddr::kTmu0T, mux::kR1);   // takes P0
  p.move(waddr::kTmu0S, mux::kR0);   // takes P1 and submits the request
  if (options.depth) p.move(waddr::kTlbZ, mux::kB, raddr::kNop, raddr::kFragPayloadZw);
  p.signal(sig::kLoadTmu0);          // r4 = the texel (RGBA8888)
  if (options.blend) {
    p.move(kSource, mux::kR4);                                     // ra0 = the texel
    Alu alpha = add_only(add::kOr, kAlphaRep, mux::kR4, mux::kR4);   // rb1 = its alpha byte in every byte (r4 unpack 8d_rep, PM = 1)
    alpha.ws = true;
    alpha.pm = true;
    alpha.unpack = unpack::k8dRep;
    p.alu(alpha);
    p.nop();                                                       // (ra0 and rb1 settle)
    emit_blend(p);
  } else {
    p.move(waddr::kTlbColorAll, mux::kR4);
  }
  p.end(true);
}

void emit_varying_color(Program& p, const BuiltinShaderOptions& options) {
  for (uint32_t c = 0; c < kColorVaryings; ++c) {
    p.fmul(waddr::kAcc0, mux::kA, mux::kB, raddr::kFragPayloadZw, raddr::kVary);   // r0 = vary * W
    p.fadd(waddr::kAcc1, mux::kR0, mux::kR5);                                      // r1 = r0 + C
    pack_color(p, kSource, mux::kR1, kChannelPack[c], true);                       // ra0.8x = r1
    if (options.blend && c == kColorVaryings - 1) pack_color(p, kAlphaRep, mux::kR1, pack_mul::k8888, false);   // rb1 = alpha in every byte
  }
  if (options.depth) p.move(waddr::kTlbZ, mux::kB, raddr::kNop, raddr::kFragPayloadZw);
  else p.nop();   // (ra0 is not readable in the next instruction)
  if (options.blend) {
    emit_blend(p);
  } else {
    p.move(waddr::kTlbColorAll, mux::kA, kSource);
  }
  p.end(true);
}

void emit_clear(Program& p, const BuiltinShaderOptions& options) {
  p.nop();
  p.nop();
  if (options.stencil) p.move(waddr::kTlbStencilSetup, mux::kA, raddr::kUnif);
  if (options.depth) p.move(waddr::kTlbZ, mux::kA, raddr::kUnif);
  if (options.color) p.move(waddr::kTlbColorAll, mux::kA, raddr::kUnif);
  p.end(true);
}

bool options_valid(BuiltinShader shader, const BuiltinShaderOptions& options) {
  switch (shader) {
    case BuiltinShader::Coordinate: return true;
    case BuiltinShader::Vertex: return options.varyings <= kMaxBuiltinVaryings;
    case BuiltinShader::ConstantColor: return !options.blend;
    case BuiltinShader::Textured:
    case BuiltinShader::VaryingColor: return true;
    case BuiltinShader::Clear: return options.stencil || options.depth || options.color;
  }
  return false;
}

}  // namespace

uint32_t builtin_shader_uniforms(BuiltinShader shader, const BuiltinShaderOptions& options) {
  if (!options_valid(shader, options)) [[unlikely]] return 0;
  switch (shader) {
    case BuiltinShader::Coordinate:
    case BuiltinShader::Vertex: return 4;
    case BuiltinShader::ConstantColor: return 1;
    case BuiltinShader::Textured: return 2;
    case BuiltinShader::Clear: return uint32_t{options.stencil} + uint32_t{options.depth} + uint32_t{options.color};
    case BuiltinShader::VaryingColor: return 0;
  }
  return 0;
}

uint32_t builtin_shader_varyings(BuiltinShader shader, const BuiltinShaderOptions& options) {
  switch (shader) {
    case BuiltinShader::Vertex: return options.varyings <= kMaxBuiltinVaryings ? options.varyings : 0;
    case BuiltinShader::Textured: return kTexturedVaryings;
    case BuiltinShader::VaryingColor: return kColorVaryings;
    default: return 0;
  }
}

bool build_builtin_shader(BuiltinShader shader, const BuiltinShaderOptions& options, List<uint64_t>& out) {
  if (!options_valid(shader, options)) [[unlikely]] return false;
  Program p(out);
  switch (shader) {
    case BuiltinShader::Coordinate: emit_coordinate(p); break;
    case BuiltinShader::Vertex: emit_vertex(p, options.varyings); break;
    case BuiltinShader::ConstantColor: emit_constant_color(p, options.depth); break;
    case BuiltinShader::Textured: emit_textured(p, options); break;
    case BuiltinShader::Clear: emit_clear(p, options); break;
    case BuiltinShader::VaryingColor: emit_varying_color(p, options); break;
  }
  return p.ok;
}

}  // namespace hardware::vc4_v3d
