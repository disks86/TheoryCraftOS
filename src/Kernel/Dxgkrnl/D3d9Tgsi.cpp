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

// Direct3D 9 bytecode (as decoded by D3d9Program) to TGSI text, for the virgl device. The text follows graphics::ShaderModuleDesc::tgsi, and means what D3d9Program::run_vertex /
// run_fragment compute:
//
//  - Direct3D's temporaries r0..r[n - 1] are TEMP[0..n - 1] (n: as many as the program uses, up to kMaxTemps); the emitter's own temporaries follow them (scratch copies of source operands that have a modifier TGSI has no syntax for, a work
//    register for instructions that take several TGSI instructions, and a shadow register per output). Outputs are written to their shadow registers, which start at zero as in the
//    interpreter, and copied to OUT[] at the end - which is also where the vertex shader's position gets the Y flip (and where partial writes of a register become whole ones).
//  - The vertex shader always declares the four varyings, so that any pixel shader finds the ones it reads. A pixel shader declares the ones it reads.
//  - Instructions with a shift or saturate modifier compute into the work register, scale and clamp there (MAX / MIN: the _SAT suffix is not used), and copy under the write mask.
//  - `def` constants are immediates; c0..c7 are CONST[0..7]. Relative addressing (a0, vertex shaders) becomes CONST[ADDR[0].x+n] and is refused when the shader also has `def`s (an
//    immediate cannot be addressed that way, the interpreter's relative reads would see it).
//  - if / ifc / else / endif are IF / ELSE / ENDIF; the condition of an ifc is worked out with SLT / SGE / SEQ / SNE into a register first.
//
// What differs from the interpreter, at the edges: nrm of a zero vector, lit with y == 0 and w == 0, pow of a zero base and a zero exponent, and the precision of constants (twelve
// decimals, nothing above 1e9) follow the GPU's arithmetic; a relative read outside CONST[0..7] reads what the host driver gives.
#include "Kernel/Dxgkrnl/D3d9Decoded.hpp"
#include <initializer_list>
#include "ObjectContainer/List.hpp"

namespace dxgk {

namespace {
// How TGSI names the texture target (the coordinate is then x y, x y z, x y layer, or a direction x y z).
const char* dimension_name(graphics::TextureKind kind) {
  switch (kind) {
    case graphics::TextureKind::Texture3D: return "3D";
    case graphics::TextureKind::Texture2DArray: return "2D_ARRAY";
    case graphics::TextureKind::TextureCube: return "CUBE";
    case graphics::TextureKind::TextureCubeArray: return "CUBEARRAY";   // (tgsi_strings.c spells it so; "CUBE_ARRAY" is read as CUBE and the rest refused)
    case graphics::TextureKind::Texture2DMS: return "2D_MSAA";
    case graphics::TextureKind::Texture2DMSArray: return "2D_ARRAY_MSAA";
    default: return "2D";
  }
}
}  // namespace

class TgsiEmitter {
 public:
  using Instr = D3d9Program::Instruction;

  // `varyings`: the interpolants the host's shaders declare (the number the device takes: the vertex and pixel shaders of a pipeline must agree on them).
  TgsiEmitter(const D3d9Program& program, allocators::IAllocator& allocator, uint32_t varyings)
      : kScratch(program.temp_count_), p_(program), a_(allocator), body_(allocator), imms_(allocator), varyings_(varyings) {}

  NtStatus run(String* out);
  void set_d3d_sample_order(bool v) { d3d_sample_order_ = v; }
  // The device's graphics::DeviceFeature2 bits: what the text may say besides what virgl takes (SV_ViewID, SV_Barycentrics, GetAttributeAtVertex, SV_ShadingRate,
  // residency feedback; the Venus device's TGSI reader takes them, VirglDevice never offers their features).
  void set_features2(uint32_t v) { features2_ = v; }

 private:
  // (the emitter's registers come after the program's temporaries: the text declares no more registers than it uses)
  const uint32_t kScratch;   // 4 registers for source operands
  const uint32_t kWork = kScratch + 4, kWork2 = kScratch + 5, kWork3 = kScratch + 6;
  const uint32_t kPosition = kScratch + 7, kVarying = kScratch + 8, kColor = kVarying + graphics::kMaxVaryings;   // (kVarying: one for each varying there may be)
  const uint32_t kSys = kColor + 1;     // the system values (SysValue order), copied from where TGSI keeps them into registers of the interpreter's shape (each block of registers after the one before)
  const uint32_t kColorExtra = kSys + kSysValueCount;      // colour outputs 1..3 (output 0 is kColor)
  const uint32_t kDepth = kColorExtra + graphics::kMaxColorTargets - 1;   // a pixel shader's fragment depth (SV_Depth)
  const uint32_t kGsPosition = kDepth + 1;   // a geometry shader's input positions, up to six vertices, turned back to Direct3D's +Y up
  const uint32_t kPatchBase = kGsPosition + 6;   // a hull shader's patch constant registers (shadows of the tessellation factors)
  const uint32_t kLayer = kPatchBase + graphics::kMaxPatchRegisters;   // a geometry shader's SV_RenderTargetArrayIndex (the integer in x)
  const uint32_t kCompare = kLayer + 1, kCompare2 = kLayer + 2;   // the comparison lookups' own (kTexCompare: a cube's face, the passes)
  const uint32_t kViewportIndex = kLayer + 3;                       // ... and a geometry shader's SV_ViewportArrayIndex
  const uint32_t kCoverageMask = kLayer + 4;                        // a pixel shader's SV_Coverage output (oMask: the integer in x)
  const uint32_t kMs = kLayer + 5, kMs2 = kLayer + 6;               // the multisampled reads' own (sample positions, the host's numbering of samples)
  const uint32_t kShadingRate = kLayer + 7;                         // ... and a vertex or geometry shader's SV_ShadingRate (the integer in x; kFeature2ShadingRate)
  const uint32_t kPointSize = kLayer + 8;                           // ... and a vertex, geometry or domain shader's point size (x; kFeature3PointSize)
  const uint32_t kDistanceReg = kLayer + 9;                         // ... and the output registers that hold clip or cull distances alone (two: D3d9Program::distance_registers_)
  const uint32_t kTempCount = kLayer + 11;
  static constexpr uint32_t kViewIdSv = 7;                          // SV[7]: VIEWINDEX in every stage (kFeature2ViewInstancing)
  uint32_t color_register(uint32_t target) const { return target == 0 ? kColor : kColorExtra + target - 1; }
  uint32_t coverage_output() const { return p_.color_outputs_ + (p_.writes_depth_ ? 1u : 0u); }
  // The first output after the position and the varyings: the position as the shader wrote it (one a stream), or a hull shader's tessellation factors. (With the device's four
  // varyings of old it was OUT[5]; virgl's stream output declaration names the same register: VirglShaderModule.)
  uint32_t extra() const { return varyings_ + 1; }
  // A vertex or geometry shader's SV_ShadingRate output (kFeature2ShadingRate): after the position as written, and a geometry shader's layer and viewport.
  uint32_t rate_output() const { return geometry_ ? extra() + p_.geometry_streams() + (p_.writes_layer_ ? 1 : 0) + (p_.writes_viewport_ ? 1 : 0) : extra() + 1; }
  bool writes_rate_ = false;
  // The point size output (kFeature3PointSize): PSIZE after the shading rate's place. Its value is clamped to the pipeline's range, which the device puts in CONST[kRasterizerRegister].zw
  // (graphics::ShaderModuleDesc::sampler_constants).
  uint32_t psize_output() const { return rate_output() + (writes_rate_ ? 1 : 0); }
  bool writes_psize_ = false;
  // Clip and cull distances (graphics::ShaderIo::distance's packing: CLIPDIST[0] .xyzw are 0 .. 3, CLIPDIST[1] 4 .. 7, the clip distances first - NUM_CLIPDIST_ENABLED, then
  // NUM_CULLDIST_ENABLED cull distances): the outputs after the point size's place (a hull shader's per control point after its factors), and the inputs a pixel shader reads
  // (interpolated) or a geometry, hull or domain shader reads of its input vertices.
  uint32_t distance_count() const { return uint32_t{p_.clip_out_} + p_.cull_out_; }
  uint32_t distance_output() const { return hull_ ? extra() + 2 : psize_output() + (writes_psize_ ? 1 : 0); }
  uint32_t distance_input(uint32_t j) const { return geometry_ ? varyings_ + 2 + j : (hull_ || domain_) ? varyings_ + 1 + j : 16 + kSysValueCount + j; }
  bool distance_in_used_[2] = {};
  // The temporary output register `reg` of the program is in.
  String distance_source(uint32_t k) {
    const D3d9Program::DistanceComponent& d = p_.distance_out_[k];
    const int8_t slot = p_.distance_out_slot_[k];
    static const char* const kSplat[4] = {".xxxx", ".yyyy", ".zzzz", ".wwww"};
    return temp(slot >= 0 ? kVarying + static_cast<uint32_t>(slot) : kDistanceReg + (d.reg == p_.distance_registers_[0] ? 0u : 1u), kSplat[d.component & 3]);
  }
  // Writes the distances the program put in its registers to the CLIPDIST outputs (of the control point `cp` for a hull shader).
  void write_distances() {
    for (uint32_t k = 0; k < distance_count() && k < graphics::kMaxClipDistances; ++k) {
      String out = str();
      add(out, "OUT[");
      if (hull_) {
        add_uint(out, current_cp_);
        add(out, "][");
      }
      add_uint(out, distance_output() + k / 4);
      add(out, "].");
      add(out, StringView(&"xyzw"[k & 3], 1));
      const String value = distance_source(k);
      line("MOV", &out, &value);
    }
  }
  // The declarations of the distance outputs and their counts.
  void declare_distances(String* out) {
    if (!distance_count()) return;
    if (p_.clip_out_) {
      add(*out, "PROPERTY NUM_CLIPDIST_ENABLED ");
      add_uint(*out, p_.clip_out_);
      add(*out, "\n");
    }
    if (p_.cull_out_) {
      add(*out, "PROPERTY NUM_CULLDIST_ENABLED ");
      add_uint(*out, p_.cull_out_);
      add(*out, "\n");
    }
    for (uint32_t j = 0; j * 4 < distance_count(); ++j) {
      add(*out, hull_ ? "DCL OUT[][" : "DCL OUT[");
      add_uint(*out, distance_output() + j);
      add(*out, "], CLIPDIST[");
      add_uint(*out, j);
      add(*out, "]\n");
    }
  }
  void declare_distance_inputs(String* out) {
    for (uint32_t j = 0; j < 2; ++j) {
      if (!distance_in_used_[j]) continue;
      add(*out, geometry_ || hull_ || domain_ ? "DCL IN[][" : "DCL IN[");
      add_uint(*out, distance_input(j));
      add(*out, "], CLIPDIST[");
      add_uint(*out, j);
      add(*out, geometry_ || hull_ || domain_ ? "]\n" : "], PERSPECTIVE\n");
    }
  }
  // An input register some of whose components are distances: `base` (the register as the other inputs are read, or empty for one of distances alone) copied into scratch register
  // `slot` with those components put in from the CLIPDIST inputs; the scratch register's name.
  String distance_operand(const Instr::Src& s, const String& base, uint32_t slot) {
    const String scratch = temp(kScratch + (slot & 3));
    if (base.size()) {
      line("MOV", &scratch, &base);
    } else {
      const String z = zero();
      line("MOV", &scratch, &z);
    }
    static const char* const kSplat[4] = {".xxxx", ".yyyy", ".zzzz", ".wwww"};
    for (uint32_t k = 0; k < p_.distance_in_count_ && k < graphics::kMaxClipDistances; ++k) {
      const D3d9Program::DistanceComponent& d = p_.distance_in_[k];
      if (d.reg != s.number) continue;
      const uint32_t j = (d.index >> 2) & 1;
      distance_in_used_[j] = true;
      String in = str();
      add(in, "IN[");
      if (geometry_ || hull_ || domain_) {
        add_uint(in, s.vertex_from_id ? current_cp_ : s.vertex);
        add(in, "][");
      }
      add_uint(in, distance_input(j));
      add(in, "]");
      add(in, kSplat[d.index & 3]);
      String target = temp(kScratch + (slot & 3), "");
      add(target, ".");
      add(target, StringView(&"xyzw"[d.component & 3], 1));
      line("MOV", &target, &in);
    }
    String name = str();
    add(name, "TEMP[");
    add_uint(name, kScratch + (slot & 3));
    add(name, "]");
    return name;
  }
  bool reads_distances(uint32_t reg) const {
    for (uint32_t k = 0; k < p_.distance_in_count_ && k < graphics::kMaxClipDistances; ++k)
      if (p_.distance_in_[k].reg == reg) return true;
    return false;
  }
  void write_point_size() {
    const String size = temp(kPointSize, ".x"), size_x = temp(kPointSize, ".xxxx");
    String low = str(), high = str(), out = str();
    raster_used_ = true;
    add(low, "CONST["), add_uint(low, graphics::kRasterizerRegister), add(low, "].zzzz");
    add(high, "CONST["), add_uint(high, graphics::kRasterizerRegister), add(high, "].wwww");
    line("MAX", &size, &size_x, &low);
    line("MIN", &size, &size_x, &high);
    add(out, "OUT["), add_uint(out, psize_output()), add(out, "].x");
    line("MOV", &out, &size_x);
  }
  static constexpr uint32_t kMaxOutput = 8u << 20;   // (virgl takes the text in pieces: VirglShaderModule)

  struct Imm {
    uint32_t bits[4];
    bool integer = false;   // (used by an integer instruction: declared UINT32 whatever the bits look like)
    uint8_t mark = 0;       // a number the device writes in (1 IMGOFS, 2 IMGLEN, 3 TBOFS, 4 TBLEN; graphics::TgsiBindings), in all four components ...
    uint8_t mark_index = 0; // ... of IMAGE[k] or the texel view k
  };

  // --- text
  String str() { return String(a_); }
  void add(String& s, StringView v) {
    if (!s.append(v)) oom_ = true;
  }
  void add_uint(String& s, uint64_t v) {
    if (!s.append_uint(v)) oom_ = true;
  }
  void add_float(String& s, float f) {
    if (!(f == f) || f > 1e9f || f < -1e9f) {
      unsupported_ = true;
      return;
    }
    double d = static_cast<double>(f);
    if (d < 0) {
      add(s, "-");
      d = -d;
    }
    uint64_t ip = static_cast<uint64_t>(d);
    double frac = d - static_cast<double>(ip);
    uint64_t fd = static_cast<uint64_t>(frac * 1e12 + 0.5);
    if (fd >= 1000000000000ull) {
      fd -= 1000000000000ull;
      ++ip;
    }
    add_uint(s, ip);
    add(s, ".");
    char digits[12];
    for (int i = 11; i >= 0; --i) {
      digits[i] = static_cast<char>('0' + fd % 10);
      fd /= 10;
    }
    add(s, StringView(digits, 12));
  }
  // Whether add_float's text (twelve fraction digits) reads back as exactly `f`. A float it cannot write so - a small one such as 1e-30, which would read as 0, a
  // negative zero, a NaN or a large one - goes in an immediate of UINT32 bits instead (the registers are untyped: its users see the same bits).
  static bool decimal_exact(float f) {
    if (!(f == f) || f > 1e9f || f < -1e9f || (__builtin_signbit(f) && f == 0)) return false;
    double d = static_cast<double>(f), sign = 1;
    if (d < 0) d = -d, sign = -1;
    uint64_t ip = static_cast<uint64_t>(d);
    uint64_t fd = static_cast<uint64_t>((d - static_cast<double>(ip)) * 1e12 + 0.5);
    if (fd >= 1000000000000ull) fd -= 1000000000000ull, ++ip;
    const float back = static_cast<float>(sign * (static_cast<double>(ip) + static_cast<double>(fd) / 1e12));
    return __builtin_bit_cast(uint32_t, back) == __builtin_bit_cast(uint32_t, f);
  }
  String temp(uint32_t index, const char* swizzle = ".xyzw") {
    String s = str();
    add(s, "TEMP[");
    add_uint(s, index);
    add(s, "]");
    add(s, swizzle);
    return s;
  }
  static char channel(uint32_t i) { return "xyzw"[i & 3]; }
  String mask_text(uint8_t mask) {
    String s = str();
    add(s, ".");
    for (uint32_t i = 0; i < 4; ++i)
      if (mask & (1u << i)) add(s, StringView(&"xyzw"[i], 1));
    return s;
  }

  // --- immediates
  uint32_t imm4(const float v[4]) {
    Imm im;
    im.integer = force_integer_;
    for (uint32_t k = 0; k < 4; ++k) im.bits[k] = __builtin_bit_cast(uint32_t, v[k]);
    for (uint64_t i = 0; i < imms_.count(); ++i) {
      bool same = imms_[i].integer == im.integer && imms_[i].mark == 0;
      for (uint32_t k = 0; k < 4; ++k) same = same && imms_[i].bits[k] == im.bits[k];
      if (same) return static_cast<uint32_t>(i);
    }
    if (!imms_.push_back(im)) {
      oom_ = true;
      return 0;
    }
    return static_cast<uint32_t>(imms_.count() - 1);
  }
  uint32_t imm4_bits(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    const float v[4] = {__builtin_bit_cast(float, x), __builtin_bit_cast(float, y), __builtin_bit_cast(float, z), __builtin_bit_cast(float, w)};
    return imm4(v);
  }
  String imm_text(const float v[4], const char* swizzle) {
    String s = str();
    add(s, "IMM[");
    add_uint(s, imm4(v));
    add(s, "]");
    add(s, swizzle);
    return s;
  }
  String splat(float x) {
    const float v[4] = {x, x, x, x};
    return imm_text(v, ".xxxx");
  }
  String zero() { return splat(0.0f); }
  // The immediate the device writes a number of the bindings into (Imm::mark), as an operand of four of it.
  String mark_imm(uint8_t mark, uint32_t index) {
    uint64_t at = imms_.count();
    for (uint64_t i = 0; i < imms_.count(); ++i)
      if (imms_[i].mark == mark && imms_[i].mark_index == index) at = i;
    if (at == imms_.count()) {
      Imm im;
      for (uint32_t& b : im.bits) b = 0;
      im.integer = true;
      im.mark = mark;
      im.mark_index = static_cast<uint8_t>(index);
      if (!imms_.push_back(im)) oom_ = true;
    }
    String s = str();
    add(s, "IMM[");
    add_uint(s, at);
    add(s, "].xxxx");
    return s;
  }
  String uint_imm(uint32_t v) {
    const bool saved = force_integer_;
    force_integer_ = true;
    String s = str();
    add(s, "IMM[");
    add_uint(s, imm4_bits(v, v, v, v));
    add(s, "].xxxx");
    force_integer_ = saved;
    return s;
  }

  // --- instructions
  // The same with any number of parts (a memory instruction's operands, then its texture target and format).
  void line_parts(const char* op, std::initializer_list<const String*> parts) {
    add(body_, "  ");
    add_uint(body_, inst_++);
    add(body_, ": ");
    add(body_, op);
    bool first = true;
    for (const String* part : parts) {
      add(body_, first ? " " : ", ");
      add(body_, part->view());
      first = false;
    }
    add(body_, "\n");
  }
  void line(const char* op, const String* d = nullptr, const String* s0 = nullptr, const String* s1 = nullptr, const String* s2 = nullptr, const String* s3 = nullptr) {
    add(body_, "  ");
    add_uint(body_, inst_++);
    add(body_, ": ");
    add(body_, op);
    const String* parts[5] = {d, s0, s1, s2, s3};
    bool first = true;
    for (const String* part : parts) {
      if (!part) continue;
      add(body_, first ? " " : ", ");
      add(body_, part->view());
      first = false;
    }
    add(body_, "\n");
  }

  String negate(const String& s) {
    String r = str();
    if (s.size() && s[0] == '-') add(r, s.view().substr(1));
    else {
      add(r, "-");
      add(r, s.view());
    }
    return r;
  }
  String absolute(const String& s) {
    String r = str();
    StringView v = s.view();
    if (v.size() && v[0] == '-') v = v.substr(1);
    if (v.size() && v[0] == '|') add(r, v);
    else {
      add(r, "|");
      add(r, v);
      add(r, "|");
    }
    return r;
  }

  // A source operand as TGSI text. `offset` is added to a constant register's number (matrix rows), `slot` picks the scratch register a modifier needs, `perm` (or null) says which
  // of the source's own swizzle channels go in each position, `scalar` repeats the first channel (the instructions that read one component).
  String operand(const Instr::Src& s, uint32_t offset, uint32_t slot, const uint8_t* perm, bool scalar);
  String component(const Instr::Src& s, uint32_t c, uint32_t slot) {
    const uint8_t perm[4] = {static_cast<uint8_t>(c), static_cast<uint8_t>(c), static_cast<uint8_t>(c), static_cast<uint8_t>(c)};
    return operand(s, 0, slot, perm, false);
  }
  String destination(const Instr::Dst& d);
  // Where an instruction writes: the destination under its mask when one TGSI instruction will do (`direct`), else the work register, copied by end_result().
  String begin_result(const Instr& ins, bool multi, bool* direct);
  void end_result(const Instr& ins, const String& destination, bool direct);

  // `name` applied to each component of the first source that the destination writes, into the work register (copied by end_result()).
  void per_channel(const Instr& ins, const char* name, bool absolute_input, bool* direct) {
    begin_result(ins, true, direct);
    const String w = temp(kWork), z = zero();
    line("MOV", &w, &z);
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(ins.dst.mask & (1u << c))) continue;
      String a = component(ins.src[0], c, c);
      if (absolute_input) a = absolute(a);
      String target = temp(kWork, "");
      add(target, ".");
      add(target, StringView(&"xyzw"[c], 1));
      line(name, &target, &a);
    }
  }
  // The passes (1 or 0, per component) of the comparison of `reference` (a source of one replicated component) with the four texels in `texels`, into `out` (which may be `texels`): the
  // comparison the sampler bound to `unit` has, from the constants the device keeps (ShaderModuleDesc::sampler_constants: whether less, equal and greater pass).
  void compare_passes(const String& out, const String& texels, const String& reference, uint32_t unit) {
    String params = str();
    add(params, "CONST[");
    add_uint(params, graphics::kSamplerCompareRegister + unit);
    add(params, "]");
    String less = str(), equal = str(), greater = str();
    add(less, params.view()), add(less, ".xxxx");
    add(equal, params.view()), add(equal, ".yyyy");
    add(greater, params.view()), add(greater, ".zzzz");
    const String test = temp(kCompare2), sum = temp(kCompare);
    line("SLT", &test, &reference, &texels);
    line("MUL", &sum, &test, &less);
    line("SEQ", &test, &reference, &texels);
    line("MAD", &sum, &test, &equal, &sum);
    line("SLT", &test, &texels, &reference);
    line("MAD", &out, &test, &greater, &sum);
  }
  // The first component of a source as a value UIF can test: the source itself (non-zero), or, for `is_zero`, a mask that is non-zero when the source is zero.
  String zero_test(const Instr::Src& src, bool is_zero) {
    String a = operand(src, 0, 0, nullptr, true);
    if (!is_zero) return a;   // (moved out)
    const String w = temp(kWork3, ".x");
    String z = str();
    add(z, "IMM[");
    add_uint(z, imm4_bits(0, 0, 0, 0));
    add(z, "].xxxx");
    line("USEQ", &w, &a, &z);
    return temp(kWork3, ".xxxx");
  }
  bool instruction(const Instr& ins);
  bool instruction_body(const Instr& ins);
  bool compare(const Instr& ins);
  void assemble(String* out);
  void write_control_point_outputs();

  const D3d9Program& p_;
  bool d3d_sample_order_ = false;
  uint32_t features2_ = 0;
  bool per_vertex_in_[16] = {};   // a pixel shader's input read at a vertex (GetAttributeAtVertex): declared per vertex, its other reads vertex 0's (it is nointerpolation)
  bool views() const { return (features2_ & graphics::kFeature2ViewInstancing) != 0; }
  bool barycentrics() const { return (features2_ & graphics::kFeature2Barycentrics) != 0; }
  bool shading_rates() const { return (features2_ & graphics::kFeature2ShadingRate) != 0; }
  allocators::IAllocator& a_;
  String body_;
  List<Imm> imms_;
  void write_outputs();   // the shadows of the outputs to the outputs (before the END, and before a return in the middle)
  bool force_integer_ = false;   // the instruction being emitted reads its literals as integers
  bool double_sources_ = false;   // the instruction being emitted reads its sources as doubles (pairs of 32-bit components: x y and z w)
  uint16_t op_ = 0;   // the instruction being emitted
  uint32_t inst_ = 0;
  bool oom_ = false, unsupported_ = false;
  bool vertex_ = false, addr_used_ = false;
  int relative_key_ = -2;   // the address register's source in the instruction being emitted (-2: none yet, -1: a0, else the integer register and component)
  bool in_used_[16] = {};
  bool sys_used_[kSysValueCount] = {};
  // The host's binding points (graphics::TgsiBindings): the storage the program declares, densely numbered in slot order - BUFFER[storage_host_[slot]], IMAGE[image_host_[slot]] for a u#
  // image, SVIEW[kTgsiTexelViewBase + image_host_[slot]] for a typed view of a buffer of t#; -1 for none.
  int16_t storage_host_[graphics::kMaxStorageBuffers] = {};
  int16_t image_host_[graphics::kMaxImageSlots] = {};
  graphics::TgsiBindings bindings_;
  bool assign_bindings();
  // A storage image's TGSI texture target: one-dimensional images are two-dimensional ones a texel high here (and their arrays arrays of those).
  const char* image_target(uint32_t slot) const {
    switch (p_.image_dim(slot)) {
      case D3d9Program::ImageDim::Texture1DArray: case D3d9Program::ImageDim::Texture2DArray: return "2D_ARRAY";
      case D3d9Program::ImageDim::Texture3D: return "3D";
      case D3d9Program::ImageDim::Buffer: return "BUFFER";
      default: return "2D";
    }
  }
 public:
  const graphics::TgsiBindings& bindings() const { return bindings_; }
 private:
  bool shared_used_ = false;   // group-shared memory is used (MEMORY[0]), barriers too
  bool compute_ = false;
  bool geometry_ = false, hull_ = false, domain_ = false;
  // A hull shader's phase that returns from its middle is written inside a loop that runs once (the return is a BRK): phase_in_loop_ while such a phase is
  // being written, phase_loops_ the shader's own loops open in it (a return from inside one of those cannot be written that way).
  bool phase_in_loop_ = false;
  uint32_t phase_loops_ = 0;
  bool phase_returns_early(uint64_t begin, uint64_t end) const {
    const uint64_t count = p_.code_.count();
    for (uint64_t i = begin; i < end && i < count; ++i)
      if (p_.code_[i].op == kRetEarly) return true;
    return false;
  }
  uint32_t current_cp_ = 0;   // a hull shader: the output control point the copy of the control point phase being written makes
  uint32_t max_attribute_ = 0;
  bool sampler_used_[graphics::kMaxTextureUnits] = {};
  bool compare_used_ = false;   // (the sampler comparisons are read from the constants: their registers are declared)
  bool raster_used_ = false;    // (the pass's sample count is read from the device's constants: CONST[kRasterizerRegister])
  bool coverage_written_ = false;   // (a pixel shader's SV_Coverage output: OUT[] SAMPLEMASK after the colours)
  uint32_t varyings_;

  // --- multisampling
  // An unsigned immediate, in all four components (.xxxx: a scalar source).
  String uimm(uint32_t v) {
    force_integer_ = true;
    String t = str();
    add(t, "IMM[");
    add_uint(t, imm4_bits(v, v, v, v));
    add(t, "].xxxx");
    return t;
  }
  String uimm4(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    force_integer_ = true;
    String t = str();
    add(t, "IMM[");
    add_uint(t, imm4_bits(x, y, z, w));
    add(t, "]");
    return t;
  }
  // The pass's samples per pixel, an unsigned integer in all four components (the device writes it with the samplers' comparisons: ShaderModuleDesc::sampler_constants).
  String raster_count() {
    raster_used_ = true;
    String t = str();
    add(t, "CONST[");
    add_uint(t, graphics::kRasterizerRegister);
    add(t, "].xxxx");
    return t;
  }
  // Which images have every sample at the pixel's centre (the same row's second component: bit u the texture of unit u, bit kRasterizerCentreBit the pass).
  String raster_centred() {
    raster_used_ = true;
    String t = str();
    add(t, "CONST[");
    add_uint(t, graphics::kRasterizerRegister);
    add(t, "].yyyy");
    return t;
  }
  // A sample's number between Direct3D's and the host's (an involution: the same both ways) - the host's sample 1 is Direct3D's sample 3 of four and the other way round, unless the
  // device numbers them as Direct3D does (DeviceInfo::d3d_sample_order). `index` (.x) is turned in place when `count` (.xxxx) is 4.
  void host_sample_index(const String& index_x, const String& index_xxxx, const String& count_xxxx) {
    if (d3d_sample_order_) return;
    const String four = temp(kMs2, ".x"), four_x = temp(kMs2, ".xxxx"), flip = temp(kMs2, ".y"), flip_y = temp(kMs2, ".yyyy"), one = uimm(1), four_imm = uimm(4);
    line("USEQ", &four, &count_xxxx, &four_imm);
    line("AND", &flip, &index_xxxx, &one);
    line("SHL", &flip, &flip_y, &one);
    line("AND", &flip, &flip_y, &four_x);
    line("XOR", &index_x, &index_xxxx, &flip_y);
  }
  // A coverage mask between Direct3D's numbering of the samples and the host's: bits 1 and 3 swapped when `count` is 4 (as host_sample_index).
  void host_sample_mask(const String& mask_x, const String& mask_xxxx, const String& count_xxxx) {
    if (d3d_sample_order_) return;
    const String four = temp(kMs2, ".x"), four_x = temp(kMs2, ".xxxx"), keep = temp(kMs2, ".y"), keep_y = temp(kMs2, ".yyyy"), up = temp(kMs2, ".z"), up_z = temp(kMs2, ".zzzz");
    const String down = temp(kMs2, ".w"), down_w = temp(kMs2, ".wwww");
    const String four_imm = uimm(4), keep_bits = uimm(~0xAu), two = uimm(2), eight = uimm(8);
    line("USEQ", &four, &count_xxxx, &four_imm);
    line("AND", &keep, &mask_xxxx, &keep_bits);
    line("AND", &up, &mask_xxxx, &two);
    line("SHL", &up, &up_z, &two);
    line("AND", &down, &mask_xxxx, &eight);
    line("USHR", &down, &down_w, &two);
    line("OR", &keep, &keep_y, &up_z);
    line("OR", &keep, &keep_y, &down_w);
    line("UCMP", &mask_x, &four_x, &keep_y, &mask_xxxx);
  }
  // Where sample `index` (.xxxx, Direct3D's number) of the standard pattern of `count` (.xxxx) samples is: x and y in pixels from the centre into `out_xy`, (0, 0) for an index past
  // the count. The positions are four bits each (sixteenths plus 8) in two words a coordinate, the words of the count picked by comparisons: TGSI has no table to index.
  void sample_position(const String& out_xy, const String& index_xxxx, const String& count_xxxx) {
    const String table = temp(kMs), test = temp(kMs2, ".x"), test_x = temp(kMs2, ".xxxx");
    auto words = [&](uint32_t count) {
      uint32_t w[4] = {0, 0, 0, 0};   // (x of 0 .. 7, x of 8 .. 15, y of 0 .. 7, y of 8 .. 15)
      const graphics::SamplePosition* at = graphics::standard_sample_positions(count);
      for (uint32_t k = 0; k < count; ++k) {
        w[k >> 3] |= (static_cast<uint32_t>(at[k].x + 8) & 0xF) << (4 * (k & 7));
        w[2 + (k >> 3)] |= (static_cast<uint32_t>(at[k].y + 8) & 0xF) << (4 * (k & 7));
      }
      return uimm4(w[0], w[1], w[2], w[3]);
    };
    const String sixteen = words(16);
    line("MOV", &table, &sixteen);
    for (uint32_t count : {8u, 4u, 2u, 1u}) {
      const String c = uimm(count), w = words(count);
      line("USEQ", &test, &count_xxxx, &c);
      line("UCMP", &table, &test_x, &w, &table);
    }
    // (the word of the index's half, its four bits, less 8, in sixteenths; zero past the count)
    const String high = temp(kMs2, ".y"), high_y = temp(kMs2, ".yyyy"), shift = temp(kMs2, ".z"), shift_z = temp(kMs2, ".zzzz"), valid = temp(kMs2, ".w"), valid_w = temp(kMs2, ".wwww");
    const String eight = uimm(8), seven = uimm(7), two = uimm(2), fifteen = uimm(15);
    line("USGE", &high, &index_xxxx, &eight);
    line("AND", &shift, &index_xxxx, &seven);
    line("SHL", &shift, &shift_z, &two);
    line("USLT", &valid, &index_xxxx, &count_xxxx);
    const String tx = temp(kMs, ".x"), ty = temp(kMs, ".y"), tz = temp(kMs, ".z"), tw = temp(kMs, ".w");
    const String tx_x = temp(kMs, ".xxxx"), ty_y = temp(kMs, ".yyyy"), tz_z = temp(kMs, ".zzzz"), tw_w = temp(kMs, ".wwww");
    line("UCMP", &tx, &high_y, &ty_y, &tx_x);
    line("UCMP", &ty, &high_y, &tw_w, &tz_z);
    line("USHR", &tx, &tx_x, &shift_z);
    line("USHR", &ty, &ty_y, &shift_z);
    const String xy = temp(kMs, ".xy"), xyxy = temp(kMs, ".xyxy"), fifteen_xy = uimm(15);
    line("AND", &xy, &xyxy, &fifteen_xy);
    const String minus_eight = uimm(static_cast<uint32_t>(-8));
    line("UADD", &xy, &xyxy, &minus_eight);
    line("I2F", &xy, &xyxy);
    const String sixteenth = splat(1.0f / 16.0f);
    line("MUL", &xy, &xyxy, &sixteenth);
    const String nothing = zero();
    line("UCMP", &out_xy, &valid_w, &xyxy, &nothing);
    (void)fifteen;
  }
  // The sample count of the texture of `unit` (TXQS, or the count the shader declared it with) into `out_x`.
  void texture_samples(const String& out_x, uint32_t unit, const char* dim) {
    if (p_.texture_samples_[unit]) {
      const String n = uimm(p_.texture_samples_[unit]);
      line("MOV", &out_x, &n);
      return;
    }
    String sampler = str(), target = str();
    add(sampler, "SAMP[");
    add_uint(sampler, unit);
    add(sampler, "]");
    add(target, dim);
    line("TXQS", &out_x, &sampler, &target);
  }
};

String TgsiEmitter::operand(const Instr::Src& s, uint32_t offset, uint32_t slot, const uint8_t* perm, bool scalar) {
  String base = str();
  switch (s.type) {
    case kTemp:
      add(base, "TEMP[");
      add_uint(base, s.number);
      add(base, "]");
      break;
    case kInput:
      if (s.slot == kSlotDistance) break;   // (a register of distances alone: distance_operand below)
      if (s.at_vertex && reads_distances(s.number)) {   // (GetAttributeAtVertex of a distance: not in the text)
        unsupported_ = true;
        break;
      }
      if (s.at_vertex && (!barycentrics() || vertex_ || geometry_ || hull_ || domain_ || compute_ || s.slot < 0 || s.slot >= 16 || s.vertex > 2)) {
        // (GetAttributeAtVertex: a pixel shader's per-vertex input, on a device with kFeature2Barycentrics; virgl's TGSI has none)
        unsupported_ = true;
        break;
      }
      if (!vertex_ && !geometry_ && !hull_ && !domain_ && !compute_ && s.slot >= 0 && s.slot < 16 && per_vertex_in_[s.slot]) {
        // IN[vertex][slot] (a nointerpolation input: every other read of it is the first vertex's, which is what a flat one gives)
        in_used_[s.slot] = true;
        add(base, "IN[");
        add_uint(base, s.at_vertex ? s.vertex : 0u);
        add(base, "][");
        add_uint(base, static_cast<uint32_t>(s.slot));
        add(base, "]");
        break;
      }
      if (hull_ || domain_) {
        // IN[control point][1 + varying]; the control point being made is the invocation's (ADDR[1]); the position is turned back to Direct3D's +Y up into a scratch register
        if ((!s.vertex_from_id && s.vertex >= graphics::kMaxPatchControlPoints) || (s.slot != kSlotPosition && (s.slot < 0 || s.slot >= static_cast<int8_t>(graphics::kMaxVaryings)))) {
          unsupported_ = true;
          break;
        }
        String in = str();
        add(in, "IN[");
        add_uint(in, s.vertex_from_id ? current_cp_ : s.vertex);   // (the control point phase is written once for each output control point, so the one being made is known)
        add(in, "][");
        add_uint(in, s.slot == kSlotPosition ? 0u : static_cast<uint32_t>(s.slot) + 1);
        add(in, "]");
        if (s.slot != kSlotPosition || domain_) {   // (a domain shader's control points are the hull shader's, already in Direct3D's space)
          add(base, in.view());
          break;
        }
        const float flip[4] = {1.0f, -1.0f, 1.0f, 1.0f};
        const String scratch = temp(kScratch + slot), factor = imm_text(flip, ".xyzw");
        line("MUL", &scratch, &in, &factor);
        add(base, "TEMP[");
        add_uint(base, kScratch + slot);
        add(base, "]");
        break;
      }
      if (geometry_) {
        // IN[vertex][1 + varying] (the position is in a register of its own: the host's +Y is the other way up)
        if (s.vertex >= graphics::kMaxGeometryInputVertices || (s.slot != kSlotPosition && (s.slot < 0 || s.slot >= static_cast<int8_t>(graphics::kMaxVaryings)))) {
          unsupported_ = true;
          break;
        }
        if (s.slot == kSlotPosition) {
          add(base, "TEMP[");
          add_uint(base, kGsPosition + s.vertex);
          add(base, "]");
        } else {
          add(base, "IN[");
          add_uint(base, s.vertex);
          add(base, "][");
          add_uint(base, static_cast<uint32_t>(s.slot) + 1);
          add(base, "]");
        }
        break;
      }
      if (s.slot < 0 || s.slot >= 16) {
        unsupported_ = true;
        break;
      }
      in_used_[s.slot] = true;
      if (vertex_ && static_cast<uint32_t>(s.slot) > max_attribute_) max_attribute_ = static_cast<uint32_t>(s.slot);
      add(base, "IN[");
      add_uint(base, static_cast<uint32_t>(s.slot));
      add(base, "]");
      break;
    case kAddrTex:   // (a pixel shader's texture coordinate register; in a vertex shader this is a0, which TGSI cannot read)
      if (s.slot < 0 || s.slot >= 16) {
        unsupported_ = true;
        break;
      }
      in_used_[s.slot] = true;
      add(base, "IN[");
      add_uint(base, static_cast<uint32_t>(s.slot));
      add(base, "]");
      break;
    case kSysValue:   // (copied to a register by the prologue; the stage decides which exist)
      if (s.number == kSysViewId && views() && !compute_) {
        // (SV_ViewID of view instancing: the prologue's copy of SV[7], VIEWINDEX)
        add(base, "TEMP[");
        add_uint(base, kSys + s.number);
        add(base, "]");
        break;
      }
      if (s.number == kSysViewId) {
        // (SV_ViewID on a device without view instancing - virgl -: every draw is view 0, which Direct3D 12 says a driver without it gives a shader that reads it)
        const float none[4] = {0, 0, 0, 0};
        add(base, "IMM[");
        add_uint(base, imm4(none));
        add(base, "]");
        break;
      }
      if (s.number == kSysOutputControlPointId && !hull_) {
        unsupported_ = true;
        break;
      }
      if (s.number == kSysDomainLocation && !domain_) {
        unsupported_ = true;
        break;
      }
      if ((s.number == kSysBarycentrics || s.number == kSysBarycentricsLinear) && barycentrics() && !vertex_ && !geometry_ && !hull_ && !domain_ && !compute_) {
        add(base, "TEMP[");   // (SV_Barycentrics of a pixel shader: the prologue's copy of its BARYCENTRIC input)
        add_uint(base, kSys + s.number);
        add(base, "]");
        break;
      }
      if (s.number == kSysShadingRate && shading_rates() && !vertex_ && !geometry_ && !hull_ && !domain_ && !compute_) {
        add(base, "TEMP[");   // (SV_ShadingRate of a pixel shader: its SHADINGRATE input)
        add_uint(base, kSys + s.number);
        add(base, "]");
        break;
      }
      if (s.number == kSysPointCoord && !vertex_ && !geometry_ && !hull_ && !domain_ && !compute_) {
        add(base, "TEMP[");   // (the place in the point: the prologue's copy of the PCOORD input)
        add_uint(base, kSys + s.number);
        add(base, "]");
        break;
      }
      if ((s.number == kSysSampleIndex || s.number == kSysCoverage) && !vertex_ && !geometry_ && !hull_ && !domain_ && !compute_) {
        add(base, "TEMP[");
        add_uint(base, kSys + s.number);
        add(base, "]");
        break;
      }
      if (s.number >= kSysViewId || (geometry_ ? s.number != kSysGsInstanceId && s.number != kSysPrimitiveId : s.number == kSysGsInstanceId) || (compute_ || hull_ || domain_ ? s.number < kSysDispatchThreadId : vertex_ ? s.number != kSysVertexId && s.number != kSysInstanceId : s.number == kSysVertexId || s.number == kSysInstanceId || s.number >= kSysDispatchThreadId)) {
        unsupported_ = true;
        break;
      }
      add(base, "TEMP[");
      add_uint(base, kSys + s.number);
      add(base, "]");
      break;
    case kConst: {
      const uint32_t reg = s.number + offset;
      if (s.relative) {
        // (a0 of Direct3D 9, or an integer register of Shader Model 4; one address per instruction, and no immediates in the way: an immediate cannot be addressed)
        const int key = s.relative_temp >= 0 ? 16 + s.relative_temp * 4 + s.relative_component : -1;
        bool addressed_def = false;   // (a def inside the range that can be addressed would be read by the interpreter; a literal beyond the buffer is not in the way)
        for (const D3d9Program::Def& d : p_.defs_.view()) addressed_def = addressed_def || !s.relative_limit || d.number < s.relative_limit;
        if (addressed_def || (s.relative_temp < 0 && s.relative_component != 0) || (s.relative_temp >= 0 && s.relative_temp >= static_cast<int>(kScratch)) || (relative_key_ != -2 && relative_key_ != key)) {
          unsupported_ = true;
          break;
        }
        if (s.relative_temp >= 0 && relative_key_ != key) {
          String component = temp(static_cast<uint32_t>(s.relative_temp), "");
          add(component, ".");
          for (int k = 0; k < 4; ++k) add(component, StringView(&"xyzw"[s.relative_component & 3], 1));
          String target = str();
          add(target, "ADDR[0].x");
          line("UARL", &target, &component);
        }
        relative_key_ = key;
        add(base, "CONST[ADDR[0].x+");
        add_uint(base, reg);
        add(base, "]");
        break;
      }
      bool found = false;
      for (const D3d9Program::Def& d : p_.defs_.view()) {
        if (d.number != reg) continue;
        base = imm_text(d.value, "");
        found = true;
        break;
      }
      if (!found) {
        if (reg >= p_.constant_registers_) {
          unsupported_ = true;
          break;
        }
        add(base, "CONST[");
        add_uint(base, reg);
        add(base, "]");
      }
      break;
    }
    case kBoundConst: {
      // (a bound constant buffer, cb<n>: the two-dimensional CONST[n + 1][element] - CONST[0] is the push constants -, which the device binds as uniform buffer n + 1; see
      // TgsiBindings::constant_buffers)
      const uint32_t n = s.buffer >= graphics::kConstantBufferSlotBase ? (s.buffer - graphics::kConstantBufferSlotBase) % graphics::kMaxBoundConstantBuffers : graphics::kMaxBoundConstantBuffers;
      const uint32_t reg = s.number + offset;
      if (n >= graphics::kMaxBoundConstantBuffers || !(p_.bound_constant_buffers() >> n & 1) || (!s.relative && reg >= p_.bound_constant_rows(n))) [[unlikely]] {
        unsupported_ = true;
        break;
      }
      add(base, "CONST[");
      add_uint(base, n + 1);
      if (s.relative) {
        // (the address register as for the push constants: one address per instruction; out of range the host's uniform block access rules apply, see Direct3DKernelMode.md)
        const int key = s.relative_temp >= 0 ? 16 + s.relative_temp * 4 + s.relative_component : -1;
        if ((s.relative_temp < 0 && s.relative_component != 0) || (s.relative_temp >= 0 && s.relative_temp >= static_cast<int>(kScratch)) || (relative_key_ != -2 && relative_key_ != key)) {
          unsupported_ = true;
          break;
        }
        if (s.relative_temp >= 0 && relative_key_ != key) {
          String component = temp(static_cast<uint32_t>(s.relative_temp), "");
          add(component, ".");
          for (int k = 0; k < 4; ++k) add(component, StringView(&"xyzw"[s.relative_component & 3], 1));
          String target = str();
          add(target, "ADDR[0].x");
          line("UARL", &target, &component);
        }
        relative_key_ = key;
        add(base, "][ADDR[0].x+");
      } else {
        add(base, "][");
      }
      add_uint(base, reg);
      add(base, "]");
      break;
    }
    default: unsupported_ = true; break;
  }
  if (s.type == kInput && p_.distance_in_count_ && reads_distances(s.number)) base = distance_operand(s, base, slot);
  else if (s.type == kInput && s.slot == kSlotDistance) unsupported_ = true;
  String swz = str();
  add(swz, ".");
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t from = scalar ? 0 : perm ? perm[i] & 3 : i;
    add(swz, StringView(&"xyzw"[s.swizzle[from] & 3], 1));
  }
  String plain = str();
  add(plain, base.view());
  add(plain, swz.view());
  const bool negate_result = s.modifier == kModNeg || s.modifier == kModAbsNeg || s.modifier == kModBiasNeg || s.modifier == kModSignNeg || s.modifier == kModX2Neg;
  const bool double_source = double_sources_ && !(op_ == kDMovc && slot == 0);   // (dmovc's condition is a 32-bit mask)
  const bool sign_modifier = s.modifier == kModNeg || s.modifier == kModAbs || s.modifier == kModAbsNeg;
  const bool immediate = base.size() >= 4 && base[0] == 'I' && base[1] == 'M' && base[2] == 'M' && base[3] == '[';
  if (double_source && (sign_modifier || immediate)) {
    // A double read from an immediate, or with a sign modifier, goes through a scratch register, because of how virglrenderer (1.1.0) reads a double operand:
    // - an immediate declared UINT32 (a double whose halves are not exact decimal floats: -0.0, 0.1 and most others) becomes floatBitsToUint(uvec4(..)), which
    //   GLSL compiles as a numeric conversion to float first: -0.0 turned into an enormous positive double. An integer OR copies its bits exactly.
    // - '-' is put on the 32-bit pieces before they are packed into the double, as a float negation of each, so the low word's top bit (mantissa) flipped too.
    //   The sign of a double is the top bit of its high word (y and w): flipped, cleared or set here with integer operations.
    String scratch = temp(kScratch + (slot & 3));
    const String zero_bits = uint_imm(0);
    line("OR", &scratch, &plain, &zero_bits);   // (an exact copy of the bits; MOV is a float move)
    if (sign_modifier) {
      const char* sign_op = s.modifier == kModNeg ? "XOR" : s.modifier == kModAbs ? "AND" : "OR";
      const String sign_bits = uint_imm(s.modifier == kModAbs ? 0x7FFFFFFFu : 0x80000000u);
      String high = temp(kScratch + (slot & 3), ".yw");
      String high_source = temp(kScratch + (slot & 3), ".yyww");
      line(sign_op, &high, &high_source, &sign_bits);
    }
    return scratch;
  }
  if (force_integer_ && (s.modifier == kModNeg || s.modifier == kModAbs || s.modifier == kModAbsNeg)) {
    // (an integer instruction's negated or absolute source - iadd r0, -r1, l(31) -: INEG / IABS into a scratch register, not TGSI's '-' and '|..|', which virglrenderer 1.3.0
    // applies as float negation - the sign bit flipped, 0 becoming 0x80000000)
    String scratch = temp(kScratch + (slot & 3));
    if (s.modifier == kModAbs || s.modifier == kModAbsNeg) line("IABS", &scratch, &plain);
    if (s.modifier == kModNeg) line("INEG", &scratch, &plain);
    if (s.modifier == kModAbsNeg) line("INEG", &scratch, &scratch);
    return scratch;
  }
  switch (s.modifier) {
    case kModNone: return plain;
    case kModNeg: return negate(plain);
    case kModAbs: return absolute(plain);
    case kModAbsNeg: return negate(absolute(plain));
    default: break;
  }
  // The modifiers TGSI has no syntax for are worked out into a scratch register.
  const uint32_t reg = kScratch + (slot & 3);
  String scratch = temp(reg);
  switch (s.modifier) {
    case kModBias: case kModBiasNeg: {
      const String half = splat(-0.5f);
      line("ADD", &scratch, &plain, &half);
      break;
    }
    case kModSign: case kModSignNeg: {
      const String two = splat(2.0f), minus_one = splat(-1.0f);
      line("MAD", &scratch, &plain, &two, &minus_one);
      break;
    }
    case kModComp: {
      const String one = splat(1.0f);
      const String minus = negate(plain);
      line("ADD", &scratch, &one, &minus);
      break;
    }
    case kModX2: case kModX2Neg: {
      const String two = splat(2.0f);
      line("MUL", &scratch, &plain, &two);
      break;
    }
    default: unsupported_ = true; break;
  }
  if (negate_result) return negate(scratch);
  return scratch;
}

String TgsiEmitter::destination(const Instr::Dst& d) {
  switch (d.type) {
    case kTemp: return temp(d.number, "");
    case kRastOut:
      if ((d.slot == kSlotLayer || d.slot == kSlotViewport) && !geometry_) unsupported_ = true;
      // (SV_ShadingRate: a vertex or geometry shader's, on a device with coarse shading - virgl has none)   // (virglrenderer takes a vertex or evaluation shader's layer and viewport from no TGSI it is given)
      if (d.slot == kSlotShadingRate && (!shading_rates() || !(vertex_ || geometry_))) unsupported_ = true;
      if (d.slot == kSlotPointSize) {
        if (!(vertex_ || geometry_ || domain_)) unsupported_ = true;
        return temp(kPointSize, "");
      }
      if (d.slot == kSlotDistance) return temp(kDistanceReg + (d.number == p_.distance_registers_[0] ? 0u : 1u), "");
      return temp(d.slot == kSlotLayer ? kLayer : d.slot == kSlotViewport ? kViewportIndex : d.slot == kSlotShadingRate ? kShadingRate : kPosition, "");
    case kAttrOut:
    case kTexCrdOut:
      if (d.slot == kSlotPosition) return temp(kPosition, "");
      if (d.slot == kSlotPointSize && vertex_) return temp(kPointSize, "");   // (a Shader Model 3 output of usage PSIZE)
      if (d.slot >= 0 && d.slot < static_cast<int8_t>(graphics::kMaxVaryings)) return temp(kVarying + static_cast<uint32_t>(d.slot), "");
      break;
    case kColorOut: return temp(color_register(d.slot >= 0 ? static_cast<uint32_t>(d.slot) : 0), "");
    case kDepthOut:
      if (vertex_ || geometry_ || hull_ || domain_ || compute_) break;
      return temp(kDepth, "");
    case kCoverageOut:
      if (vertex_ || geometry_ || hull_ || domain_ || compute_) break;
      return temp(kCoverageMask, "");
    case kPatchOut:
      if (d.number < graphics::kMaxPatchRegisters) return temp(kPatchBase + d.number, "");
      break;
    default: break;
  }
  unsupported_ = true;
  return str();
}

String TgsiEmitter::begin_result(const Instr& ins, bool multi, bool* direct) {
  *direct = !multi && ins.dst.shift == 0 && !ins.dst.saturate;
  if (*direct) {
    String d = destination(ins.dst);
    add(d, mask_text(ins.dst.mask).view());
    return d;
  }
  return temp(kWork);
}

void TgsiEmitter::end_result(const Instr& ins, const String& dst, bool direct) {
  if (direct) return;
  const String work = temp(kWork);
  if (ins.dst.shift) {
    const float scale = ins.dst.shift > 0 ? static_cast<float>(1u << ins.dst.shift) : 1.0f / static_cast<float>(1u << -ins.dst.shift);
    const String factor = splat(scale);
    line("MUL", &work, &work, &factor);
  }
  if (ins.dst.saturate) {
    const String low = zero(), high = splat(1.0f);
    line("MAX", &work, &work, &low);
    line("MIN", &work, &work, &high);
  }
  String target = str();
  add(target, dst.view());
  add(target, mask_text(ins.dst.mask).view());
  line("MOV", &target, &work);
}

// The condition of an ifc, as 1 / 0 in the work register's x.
bool TgsiEmitter::compare(const Instr& ins) {
  const String a = operand(ins.src[0], 0, 0, nullptr, true);
  const String b = operand(ins.src[1], 0, 1, nullptr, true);
  const String w = temp(kWork3, ".x");
  switch (ins.control & 7) {
    case 1: line("SLT", &w, &b, &a); break;   // a > b
    case 2: line("SEQ", &w, &a, &b); break;
    case 3: line("SGE", &w, &a, &b); break;
    case 4: line("SLT", &w, &a, &b); break;
    case 5: line("SNE", &w, &a, &b); break;
    default: line("SGE", &w, &b, &a); break;   // a <= b (the interpreter's default)
  }
  return true;
}

// An instruction, and around a lookup with residency feedback or a clamp (kFeature2TileResidency) SPARSE_BEGIN [clamp] and SPARSE_END status: the Venus device's
// reader makes the lookups between them sparse ones (the status 1 when every texel they read was resident, 0 if not, as the interpreter's end_feedback gives).
bool TgsiEmitter::instruction(const Instr& ins) {
  if (!ins.feedback) return instruction_body(ins);
  if (!(features2_ & graphics::kFeature2TileResidency)) {
    unsupported_ = true;
    return true;
  }
  // (the status of a buffer or storage image load - ld_raw_s, ld_structured_s, ld_uav_typed_s -: the Venus device's reader makes only the lookups of sampled images sparse
  // ones; SPIR-V has no residency of a buffer's words, so the status would say resident for an unmapped tile. The shader is refused, as on a device without feedback)
  if (ins.op == kBufLoad || ins.op == kImgLoad) {
    unsupported_ = true;
    return true;
  }
  if (ins.has_clamp) {
    const String clamp = component(ins.clamp, 0, 3);
    line("SPARSE_BEGIN", &clamp);
  } else {
    line("SPARSE_BEGIN");
  }
  const bool ok = instruction_body(ins);
  String status = ins.status.mask ? destination(ins.status) : temp(kWork3);
  if (ins.status.mask) add(status, mask_text(ins.status.mask).view());
  line("SPARSE_END", &status);
  return ok;
}

bool TgsiEmitter::instruction_body(const Instr& ins) {
  force_integer_ = false;
  const uint16_t op = ins.op;
  op_ = op;
  double_sources_ = op >= kDoubleFirst && op <= kDoubleLast;
  relative_key_ = -2;
  switch (op) {
    case kNop: return true;
    case kElse: line("ELSE"); return true;
    case kEndIf: line("ENDIF"); return true;
    case kIf: {
      bool value = false;
      for (const D3d9Program::DefBool& d : p_.bools_.view())
        if (d.number == ins.src[0].number) value = d.value;
      const String cond = splat(value ? 1.0f : 0.0f);
      line("IF", &cond);
      return true;
    }
    case kIfc: {
      compare(ins);
      const String cond = temp(kWork3, ".xxxx");
      line("IF", &cond);
      return true;
    }
    case kLoopBegin: line("BGNLOOP"); ++phase_loops_; return true;
    case kLoopEnd: line("ENDLOOP"); if (phase_loops_) --phase_loops_; return true;
    case kBreak0: line("BRK"); return true;
    case kContinue0: line("CONT"); return true;
    case kBreakNz: case kBreakZ: case kContinueNz: case kContinueZ: {   // (the test is on the 32 bits being non-zero: UIF)
      const String test = zero_test(ins.src[0], op == kBreakZ || op == kContinueZ);
      line("UIF", &test);
      line(op == kBreakNz || op == kBreakZ ? "BRK" : "CONT");
      line("ENDIF");
      return true;
    }
    case kIfNz: case kIfZ: {
      const String test = zero_test(ins.src[0], op == kIfZ);
      line("UIF", &test);
      return true;
    }
    case kRetEarly:
      if (hull_ && phase_in_loop_ && phase_loops_ == 0) {      // (a hull shader's phase: out of the loop it is written in - not from inside a loop of its own)
        line("BRK");
        return true;
      }
      if (hull_ || geometry_ || compute_) {
        unsupported_ = true;
        return true;
      }
      write_outputs();
      line("RET");
      return true;
    case kDiscardNz: case kDiscardZ: {
      const String test = zero_test(ins.src[0], op == kDiscardZ);
      line("UIF", &test);
      line("KILL");
      line("ENDIF");
      return true;
    }
    case kTexKill: {
      // texkill kills the pixel when any of x, y, z of the register is negative: KILL_IF looks at all four channels, so w repeats z.
      const Instr::Src& s = ins.src[0];
      String t = str();
      if (s.type == kTemp) {
        add(t, "TEMP[");
        add_uint(t, s.number);
        add(t, "].xyzz");
      } else if (s.type == kAddrTex && s.slot >= 0 && s.slot < 16) {
        in_used_[s.slot] = true;
        add(t, "IN[");
        add_uint(t, static_cast<uint32_t>(s.slot));
        add(t, "].xyzz");
      } else {
        unsupported_ = true;
      }
      line("KILL_IF", &t);
      return true;
    }
    default: break;
  }

  if (ins.dst.type == kAddrTex) {
    // a0: mov truncates (ARL), mova rounds (ARR); only the x channel exists.
    if ((op != kMov && op != kMova) || ins.dst.mask != 1 || ins.dst.saturate || ins.dst.shift) {
      unsupported_ = true;
      return true;
    }
    const String a = operand(ins.src[0], 0, 0, nullptr, true);
    String target = str();
    add(target, "ADDR[0].x");
    line(op == kMova ? "ARR" : "ARL", &target, &a);
    return true;
  }
  if (ins.dst.mask == 0) return true;

  force_integer_ = op >= kIntegerFirst && op <= kIntegerLast && op != kFtoI && op != kFtoU;
  bool direct = false;
  const String d = destination(ins.dst);
  String t = str();
  const char* simple = nullptr;
  uint32_t sources = 0;
  bool scalar = false;
  switch (op) {
    case kMov: simple = "MOV", sources = 1; break;
    case kAdd: simple = "ADD", sources = 2; break;
    case kSub: simple = "SUB", sources = 2; break;
    case kMul: simple = "MUL", sources = 2; break;
    case kMad: simple = "MAD", sources = 3; break;
    case kMin: simple = "MIN", sources = 2; break;
    case kMax: simple = "MAX", sources = 2; break;
    case kSlt: simple = "SLT", sources = 2; break;
    case kSge: simple = "SGE", sources = 2; break;
    case kFrc: simple = "FRC", sources = 1; break;
    case kAbs: simple = "ABS", sources = 1; break;
    case kSgn: simple = "SSG", sources = 1; break;
    case kDp3: simple = "DP3", sources = 2; break;
    case kDp4: simple = "DP4", sources = 2; break;
    case kRcp: simple = "RCP", sources = 1, scalar = true; break;
    case kRsq: if (!ins.vector) simple = "RSQ", sources = 1, scalar = true; break;
    case kExp: if (!ins.vector) simple = "EX2", sources = 1, scalar = true; break;
    case kSeq: simple = "SEQ", sources = 2; break;
    case kSne: simple = "SNE", sources = 2; break;
    case kDp2: simple = "DP2", sources = 2; break;
    case kFloor: simple = "FLR", sources = 1; break;
    // doubles: a pair of components is a double (the destination's mask and the sources' swizzles say which)
    case kDAdd: simple = "DADD", sources = 2; break;
    case kDMul: simple = "DMUL", sources = 2; break;
    case kDDiv: simple = "DDIV", sources = 2; break;
    case kDFma: simple = "DFMA", sources = 3; break;
    case kDRcp: simple = "DRCP", sources = 1; break;
    case kDMin: simple = "DMIN", sources = 2; break;
    case kDMax: simple = "DMAX", sources = 2; break;
    case kDMov: simple = "DMOV", sources = 1; break;
    case kDEq: simple = "DSEQ", sources = 2; break;
    case kDGe: simple = "DSGE", sources = 2; break;
    case kDLt: simple = "DSLT", sources = 2; break;
    case kDNe: simple = "DSNE", sources = 2; break;
    case kDToF: simple = "D2F", sources = 1; break;
    case kDToI: simple = "D2I", sources = 1; break;
    case kDToU: simple = "D2U", sources = 1; break;
    case kFToD: simple = "F2D", sources = 1; break;
    case kIToD: simple = "I2D", sources = 1; break;
    case kUToD: simple = "U2D", sources = 1; break;
    case kDdx: simple = "DDX_FINE", sources = 1; break;
    case kDdy: simple = "DDY_FINE", sources = 1; break;
    case kDdxCoarse: simple = "DDX", sources = 1; break;
    case kDdyCoarse: simple = "DDY", sources = 1; break;
    case kCeil: simple = "CEIL", sources = 1; break;
    case kTrunc: simple = "TRUNC", sources = 1; break;
    case kRoundNe: simple = "ROUND", sources = 1; break;
    // integers: the register's 32 bits are the value (TGSI's registers are untyped, the instruction says how to read them), comparisons give all ones or zero
    case kIAdd: simple = "UADD", sources = 2; break;
    case kINeg: simple = "INEG", sources = 1; break;
    case kIMul: case kUMul: simple = "UMUL", sources = 2; break;
    case kUMulHi: simple = "UMUL_HI", sources = 2; break;
    case kIMulHi: simple = "IMUL_HI", sources = 2; break;
    case kIMad: case kUMad: simple = "UMAD", sources = 3; break;
    case kIMin: simple = "IMIN", sources = 2; break;
    case kIMax: simple = "IMAX", sources = 2; break;
    case kUMin: simple = "UMIN", sources = 2; break;
    case kUMax: simple = "UMAX", sources = 2; break;
    case kUDiv: simple = "UDIV", sources = 2; break;
    case kURem: simple = "UMOD", sources = 2; break;
    case kAnd: simple = "AND", sources = 2; break;
    case kOr: simple = "OR", sources = 2; break;
    case kXor: simple = "XOR", sources = 2; break;
    case kNot: simple = "NOT", sources = 1; break;
    case kFtoI: simple = "F2I", sources = 1; break;
    case kFtoU: simple = "F2U", sources = 1; break;
    case kItoF: simple = "I2F", sources = 1; break;
    case kUtoF: simple = "U2F", sources = 1; break;
    case kIEq: simple = "USEQ", sources = 2; break;
    case kINe: simple = "USNE", sources = 2; break;
    case kILt: simple = "ISLT", sources = 2; break;
    case kIGe: simple = "ISGE", sources = 2; break;
    case kULt: simple = "USLT", sources = 2; break;
    case kUGe: simple = "USGE", sources = 2; break;
    case kCountBits: simple = "POPC", sources = 1; break;
    case kFirstBitLo: simple = "LSB", sources = 1; break;
    case kBfrev: simple = "BREV", sources = 1; break;
    default: break;
  }
  if (simple && ins.mask_result) {   // (a Shader Model 4 comparison is all ones for true: TGSI's FS comparisons)
    if (op == kSeq) simple = "FSEQ";
    else if (op == kSne) simple = "FSNE";
    else if (op == kSlt) simple = "FSLT";
    else if (op == kSge) simple = "FSGE";
  }
  if (simple) {
    t = begin_result(ins, false, &direct);
    const String s0 = operand(ins.src[0], 0, 0, nullptr, scalar);
    String s1 = str(), s2 = str();
    if (sources > 1) s1 = operand(ins.src[1], 0, 1, nullptr, false);
    if (sources > 2) s2 = operand(ins.src[2], 0, 2, nullptr, false);
    line(simple, &t, &s0, sources > 1 ? &s1 : nullptr, sources > 2 ? &s2 : nullptr);
    end_result(ins, d, direct);
    return true;
  }

  switch (op) {
    case kCmp: {   // a >= 0 ? b : c  is  CMP's (a < 0 ? c : b)
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), b = operand(ins.src[1], 0, 1, nullptr, false), c = operand(ins.src[2], 0, 2, nullptr, false);
      line("CMP", &t, &a, &c, &b);
      break;
    }
    case kLog: {
      if (ins.vector) {
        per_channel(ins, "LG2", true, &direct);
        break;
      }
      t = begin_result(ins, false, &direct);
      const String a = absolute(operand(ins.src[0], 0, 0, nullptr, true));
      line("LG2", &t, &a);
      break;
    }
    case kPow: {
      t = begin_result(ins, false, &direct);
      const String a = absolute(operand(ins.src[0], 0, 0, nullptr, true)), b = operand(ins.src[1], 0, 1, nullptr, true);
      line("POW", &t, &a, &b);
      break;
    }
    case kLrp: {   // c + a * (b - c)
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), b = operand(ins.src[1], 0, 1, nullptr, false), c = operand(ins.src[2], 0, 2, nullptr, false);
      const String w = temp(kWork2), minus_c = negate(c);
      line("ADD", &w, &b, &minus_c);
      line("MAD", &t, &a, &w, &c);
      break;
    }
    case kNrm: {   // a / |a.xyz|
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false);
      const String w = temp(kWork2, ".x"), wx = temp(kWork2, ".xxxx");
      line("DP3", &w, &a, &a);
      line("RSQ", &w, &wx);
      line("MUL", &t, &a, &wx);
      break;
    }
    case kDp2Add: {
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), b = operand(ins.src[1], 0, 1, nullptr, false), c = operand(ins.src[2], 0, 2, nullptr, true);
      const String w = temp(kWork2, ".x"), wx = temp(kWork2, ".xxxx");
      line("DP2", &w, &a, &b);
      line("ADD", &t, &wx, &c);
      break;
    }
    case kCrs: {
      t = begin_result(ins, false, &direct);
      static const uint8_t kYzx[4] = {1, 2, 0, 3}, kZxy[4] = {2, 0, 1, 3};
      const String w2 = temp(kWork2), w3 = temp(kWork3);
      const String a1 = operand(ins.src[0], 0, 0, kYzx, false), b1 = operand(ins.src[1], 0, 1, kZxy, false);
      line("MUL", &w2, &a1, &b1);
      const String a2 = operand(ins.src[0], 0, 2, kZxy, false), b2 = operand(ins.src[1], 0, 3, kYzx, false);
      line("MUL", &w3, &a2, &b2);
      const String minus = negate(w3);
      line("ADD", &t, &w2, &minus);
      break;
    }
    case kTexLd: {
      const bool swizzled = ins.tex_swizzle[0] != 0 || ins.tex_swizzle[1] != 1 || ins.tex_swizzle[2] != 2 || ins.tex_swizzle[3] != 3;
      t = begin_result(ins, swizzled, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      const String coordinate = operand(ins.src[0], 0, 0, nullptr, false);
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "]");
      String dim = str();
      add(dim, dimension_name(p_.texture_kind(unit)));
      const String texel = swizzled ? temp(kWork2) : str();
      line((ins.control & 1) ? "TXP" : "TEX", swizzled ? &texel : &t, &coordinate, &sampler, &dim);
      if (swizzled) {
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        const String w = temp(kWork);
        line("MOV", &w, &picked);
      }
      break;
    }
    case kDiv: {   // a * (1 / b), the reciprocal taken per component
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false);
      for (uint32_t c = 0; c < 4; ++c) {
        const String bc = component(ins.src[1], c, 1 + c % 3);
        String target = temp(kWork2, "");
        add(target, ".");
        add(target, StringView(&"xyzw"[c], 1));
        line("RCP", &target, &bc);
      }
      const String w2 = temp(kWork2);
      line("MUL", &t, &a, &w2);
      break;
    }
    case kSelect: {   // a != 0 ? b : c  (the 32 bits of a, whether it is a mask or a float)
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), b = operand(ins.src[1], 0, 1, nullptr, false), c = operand(ins.src[2], 0, 2, nullptr, false);
      line("UCMP", &t, &a, &b, &c);
      break;
    }
    case kFirstBitHi: case kFirstBitSHi: {
      // (Direct3D counts from the top: the lowest set bit of the reversed bits - LSB of BREV, all ones for none -, of a negative number's complement for firstbit_shi; TGSI's
      // UMSB / IMSB count from the bottom)
      t = begin_result(ins, true, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), w2 = temp(kWork2);
      if (op == kFirstBitSHi) {
        String sign = str();
        add(sign, "IMM[");
        add_uint(sign, imm4_bits(31, 31, 31, 31));
        add(sign, "]");
        line("ISHR", &w2, &a, &sign);   // (all ones for a negative number)
        line("XOR", &w2, &w2, &a);
        line("BREV", &w2, &w2);
      } else {
        line("BREV", &w2, &a);
      }
      line("LSB", &t, &w2);
      break;
    }
    case kUBfe: case kIBfe: case kBfi: {
      // (the width's and offset's low five bits; the field ends at bit 31 - Direct3D's rule -, where GLSL's bitfieldExtract / bitfieldInsert leave a longer one undefined: the
      // width taken as at most 32 - offset)
      t = begin_result(ins, true, &direct);
      const String width = operand(ins.src[0], 0, 0, nullptr, false), offset = operand(ins.src[1], 0, 1, nullptr, false), value = operand(ins.src[2], 0, 2, nullptr, false);
      const String w2 = temp(kWork2), w3 = temp(kWork3);
      String mask = str(), room = str();
      add(mask, "IMM[");
      add_uint(mask, imm4_bits(31, 31, 31, 31));
      add(mask, "]");
      add(room, "IMM[");
      add_uint(room, imm4_bits(32, 32, 32, 32));
      add(room, "]");
      line("AND", &w2, &offset, &mask);
      line("AND", &w3, &width, &mask);
      line("INEG", &t, &w2);
      line("UADD", &t, &t, &room);
      line("UMIN", &w3, &w3, &t);
      if (op == kBfi) {
        const String base = operand(ins.src[3], 0, 3, nullptr, false);
        line("BFI", &t, &base, &value, &w2, &w3);
      } else {
        line(op == kUBfe ? "UBFE" : "IBFE", &t, &value, &w2, &w3);
      }
      break;
    }
    case kIShl: case kIShr: case kUShr: {   // (only the low five bits of the count count)
      t = begin_result(ins, false, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, false), count = operand(ins.src[1], 0, 1, nullptr, false);
      const String w = temp(kWork2);
      String mask = str();
      add(mask, "IMM[");
      add_uint(mask, imm4_bits(31, 31, 31, 31));
      add(mask, "]");
      line("AND", &w, &count, &mask);
      line(op == kIShl ? "SHL" : op == kIShr ? "ISHR" : "USHR", &t, &a, &w);
      break;
    }
    case kBarrier: {
      // sync_g: the memory the group shares is made visible (MEMBAR on shared memory and buffers), then the threads wait for each other
      String flags = str();
      add(flags, "IMM[");
      add_uint(flags, imm4_bits(9, 9, 9, 9));   // TGSI_MEMBAR_SHADER_BUFFER | TGSI_MEMBAR_SHARED
      add(flags, "].xxxx");
      line("MEMBAR", &flags);
      line("BARRIER");
      shared_used_ = true;
      return true;
    }
    case kGsEmit: case kGsCut: {
      // (the stream is the first component of an immediate: the float zero is stream 0. With several streams the immediates are ones nothing else uses, 24064 + the stream in the fourth component,
      // so that a pipeline that draws another stream than the first can find them and swap the numbers: see VirglPipeline)
      const bool marked = p_.geometry_streams() > 1;
      const String stream = ins.control || marked ? [&] {
        String s = str();
        add(s, "IMM[");
        add_uint(s, imm4_bits(ins.control, ins.control, ins.control, marked ? 24064u + ins.control : ins.control));
        add(s, "].xxxx");
        return s;
      }() : zero();
      if (op == kGsCut) {
        line("ENDPRIM", &stream);
        return true;
      }
      // The position goes out as the host wants it (+Y down), the varyings as they are.
      const float flip[4] = {1.0f, -1.0f, 1.0f, 1.0f};
      const String pos = temp(kPosition), factor = imm_text(flip, ".xyzw");
      String o = str();
      add(o, "OUT[0]");
      line("MUL", &o, &pos, &factor);
      String upright = str();
      add(upright, "OUT[");
      add_uint(upright, extra() + ins.control);   // (a register for each stream, so that several can capture the position)
      add(upright, "]");
      line("MOV", &upright, &pos);
      for (uint32_t i = 0; i < varyings_; ++i) {
        String target = str();
        add(target, "OUT[");
        add_uint(target, i + 1);
        add(target, "]");
        const String v = temp(kVarying + i);
        line("MOV", &target, &v);
      }
      if (p_.writes_layer_) {   // (the layer, an integer)
        String layer = str();
        add(layer, "OUT[");
        add_uint(layer, extra() + p_.geometry_streams());
        add(layer, "].x");
        static const char* const kSplat[4] = {".xxxx", ".yyyy", ".zzzz", ".wwww"};
        const String value = temp(kLayer, kSplat[p_.layer_component_ & 3]);
        line("MOV", &layer, &value);
      }
      if (p_.writes_viewport_) {   // (the viewport, an integer: the output after the layer's; from the layer's register when the two are packed into one)
        static const char* const kSplat[4] = {".xxxx", ".yyyy", ".zzzz", ".wwww"};
        String index = str();
        add(index, "OUT[");
        add_uint(index, extra() + p_.geometry_streams() + (p_.writes_layer_ ? 1 : 0));
        add(index, "].x");
        const String value = temp(p_.viewport_shares_layer_ ? kLayer : kViewportIndex, kSplat[p_.viewport_component_ & 3]);
        line("MOV", &index, &value);
      }
      if (writes_rate_) {   // (SV_ShadingRate: the output after those)
        String rate = str();
        add(rate, "OUT[");
        add_uint(rate, rate_output());
        add(rate, "].x");
        const String value = temp(kShadingRate, ".xxxx");
        line("MOV", &rate, &value);
      }
      if (writes_psize_) write_point_size();   // (the point size: the output after those)
      write_distances();                       // (and the clip and cull distances)
      line("EMIT", &stream);
      return true;
    }
    case kImgLoad: case kImgStore: case kImgAtomic: case kImgImmAtomic: case kImgSize: {
      // Storage images: TGSI's LOAD / STORE / ATOM* / RESQ on IMAGE[n] (the unit is the slot), at integer coordinates - x, y and the layer or slice, a 1D image's y 0, its array's layer
      // in z. The format is the bound image's: the text names it IMGFMT<n>, which the device puts the format of what it binds there in place of (ShaderModuleDesc::tgsi).
      const uint32_t slot = ins.uav;
      if (slot >= graphics::kMaxImageSlots || p_.image_dim(slot) == D3d9Program::ImageDim::None || image_host_[slot] < 0) {
        unsupported_ = true;
        break;
      }
      const uint32_t host = static_cast<uint32_t>(image_host_[slot]);
      const D3d9Program::ImageDim dim = p_.image_dim(slot);
      if (slot >= graphics::kTexelBufferSlotBase) {
        // A typed view of a buffer of t# (Buffer<>): TXF on the host's buffer view SVIEW[kTgsiTexelViewBase + k], at the element plus the elements the host's view starts before the view's
        // first (TBOFS<k>); an element past the view's count (TBLEN<k>) reads as zero.
        if (op != kImgLoad) {
          unsupported_ = true;
          break;
        }
        t = begin_result(ins, true, &direct);
        String sampler = str();
        add(sampler, "SAMP[");
        add_uint(sampler, graphics::kTgsiTexelViewBase + host);
        add(sampler, "]");
        String dim_name = str();
        add(dim_name, "BUFFER");
        const String coordinate = temp(kWork3), z0 = zero(), cx = temp(kWork3, ".x"), x = component(ins.src[0], 0, 0);
        line("MOV", &coordinate, &z0);
        const String first_mark = mark_imm(3, host), count_mark = mark_imm(4, host);
        line("UADD", &cx, &x, &first_mark);
        const String inside = temp(kScratch + 3, ".x"), inside_all = temp(kScratch + 3, ".xxxx");
        line("USLT", &inside, &x, &count_mark);
        const String texel = temp(kWork2), w = temp(kWork);
        line("TXF", &texel, &coordinate, &sampler, &dim_name);
        line("UCMP", &texel, &inside_all, &texel, &z0);
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
        break;
      }
      String image = str(), target = str(), format = str();
      add(image, "IMAGE[");
      add_uint(image, host);
      add(image, "]");
      add(target, image_target(slot));
      add(format, "IMGFMT");
      add_uint(format, host);
      if (op == kImgSize) {
        // RESQ: (width, height, layers or depth) of the view; resinfo's components as the dimension has them, the levels 1
        t = begin_result(ins, true, &direct);
        const String size = temp(kWork2), z0 = zero(), w = temp(kWork);
        line("MOV", &size, &z0);
        // (the host's RESQ is imageSize - of as many components as the target has - and its w the samples: only the sizes are asked for)
        const String sizes = temp(kWork2, dim == D3d9Program::ImageDim::Texture2DArray || dim == D3d9Program::ImageDim::Texture1DArray || dim == D3d9Program::ImageDim::Texture3D ? ".xyz" : ".xy");
        line_parts("RESQ", {&sizes, &image});
        const String sy = temp(kWork2, ".y"), sz = temp(kWork2, ".z"), sw = temp(kWork2, ".w");
        if (dim == D3d9Program::ImageDim::Texture1D) {
          line("MOV", &sy, &z0);
          line("MOV", &sz, &z0);
        } else if (dim == D3d9Program::ImageDim::Texture1DArray) {
          const String layers = temp(kWork2, ".zzzz");
          line("MOV", &sy, &layers);
          line("MOV", &sz, &z0);
        } else if (dim == D3d9Program::ImageDim::Texture2D) {
          line("MOV", &sz, &z0);
        }
        const bool saved = force_integer_;
        force_integer_ = true;
        String one = str();
        add(one, "IMM[");
        add_uint(one, imm4_bits(1, 1, 1, 1));
        add(one, "].xxxx");
        force_integer_ = saved;
        line("MOV", &sw, &one);
        if (ins.control != 2) {   // floats (0) or reciprocals (1) of the sizes (the levels as a float 1)
          line("U2F", &size, &size);
          if (ins.control == 1) {
            const String xyz = temp(kWork2, ".xyz");
            line("RCP", &xyz, &xyz);
          }
        }
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
        break;
      }
      // (the coordinate in the third work register)
      const String coordinate = temp(kWork3), z0 = zero();
      line("MOV", &coordinate, &z0);
      const String cx = temp(kWork3, ".x"), x = component(ins.src[0], 0, 0);
      if (dim == D3d9Program::ImageDim::Buffer) {
        // (a view of a buffer: the host's image is the whole buffer, so the element is the view's first (IMGOFS<k>) plus x, and one past the view's count (IMGLEN<k>) is made one outside
        // the image - which reads zero and takes no store)
        const String inside = temp(kScratch + 3, ".x"), shifted = temp(kScratch + 3, ".y"), inside_x = temp(kScratch + 3, ".xxxx"), shifted_x = temp(kScratch + 3, ".yyyy");
        const String first_mark = mark_imm(1, host), count_mark = mark_imm(2, host), outside = uint_imm(0xFFFFFFFFu);
        line("USLT", &inside, &x, &count_mark);
        line("UADD", &shifted, &x, &first_mark);
        line("UCMP", &cx, &inside_x, &shifted_x, &outside);
      } else {
        line("MOV", &cx, &x);
      }
      if (dim == D3d9Program::ImageDim::Buffer) {
        // (x alone)
      } else if (dim == D3d9Program::ImageDim::Texture1DArray) {
        const String cz = temp(kWork3, ".z"), layer = component(ins.src[0], 1, 0);
        line("MOV", &cz, &layer);
      } else if (dim != D3d9Program::ImageDim::Texture1D) {
        const String cy = temp(kWork3, ".y"), y = component(ins.src[0], 1, 0);
        line("MOV", &cy, &y);
        if (dim != D3d9Program::ImageDim::Texture2D) {
          const String cz = temp(kWork3, ".z"), z = component(ins.src[0], 2, 0);
          line("MOV", &cz, &z);
        }
      }
      if (op == kImgLoad) {
        t = begin_result(ins, true, &direct);
        const String texel = temp(kWork2), w = temp(kWork);
        line_parts("LOAD", {&texel, &image, &coordinate, &target, &format});
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
        break;
      }
      if (op == kImgStore) {
        const String value = operand(ins.src[1], 0, 1, nullptr, false), stored = temp(kWork2);
        line("MOV", &stored, &value);
        String written = str();
        add(written, image.view());
        add(written, ".xyzw");
        line_parts("STORE", {&written, &coordinate, &stored, &target, &format});
        return true;
      }
      static const char* const kAtomics[] = {"ATOMUADD", "ATOMAND", "ATOMOR", "ATOMXOR", "ATOMIMAX", "ATOMIMIN", "ATOMUMAX", "ATOMUMIN", "ATOMXCHG", "ATOMCAS"};
      const String value = operand(ins.src[1], 0, 1, nullptr, true), old = temp(kWork2, ".x");
      const char* name = ins.control < 10 ? kAtomics[ins.control] : "ATOMUADD";
      if (ins.control == kAtomicCompareExchange) {
        const String compare = operand(ins.src[2], 0, 2, nullptr, true);
        line_parts(name, {&old, &image, &coordinate, &compare, &value, &target, &format});
      } else {
        line_parts(name, {&old, &image, &coordinate, &value, &target, &format});
      }
      if (op == kImgAtomic) return true;
      t = begin_result(ins, true, &direct);
      const String w = temp(kWork), old_all = temp(kWork2, ".xxxx");
      line("MOV", &w, &old_all);
      break;
    }
    case kBufLoad: case kBufStore: case kBufAtomic: case kBufImmAtomic: {
      // Storage buffers: TGSI's LOAD / STORE / ATOM* on BUFFER[n], addressed in bytes. The address of a structured buffer is index * stride + offset (an atomic gives both in the
      // components x and y of one register); the words of a store are packed first, the way Direct3D writes them.
      const bool structured = ins.stride != 0, atomic = op == kBufAtomic || op == kBufImmAtomic;
      String buffer = str();
      if (ins.uav >= graphics::kMaxStorageBuffers) {
        // group-shared memory: the host has one such region, TGSI's MEMORY[0]
        if (ins.uav != graphics::kMaxStorageBuffers) {
          unsupported_ = true;
          break;
        }
        add(buffer, "MEMORY[0]");
        shared_used_ = true;
      } else {
        if (storage_host_[ins.uav] < 0) {
          unsupported_ = true;
          break;
        }
        add(buffer, "BUFFER[");
        add_uint(buffer, static_cast<uint32_t>(storage_host_[ins.uav]));
        add(buffer, "]");
      }
      const String address = temp(kWork3, ".x"), address_source = temp(kWork3, ".xxxx");
      const String index = operand(ins.src[0], 0, 0, nullptr, true);
      if (structured) {
        const String offset = (atomic ? component(ins.src[0], 1, 1) : operand(ins.src[1], 0, 1, nullptr, true)), stride = [&] {
          String s = str();
          add(s, "IMM[");
          add_uint(s, imm4_bits(ins.stride, ins.stride, ins.stride, ins.stride));
          add(s, "].xxxx");
          return s;
        }();
        line("UMAD", &address, &index, &stride, &offset);
      } else {
        line("MOV", &address, &index);
      }
      if (op == kBufLoad) {
        t = begin_result(ins, true, &direct);
        uint32_t needed = 0;   // (how many words to read: up to the last one a destination component takes)
        for (uint32_t c = 0; c < 4; ++c)
          if (ins.dst.mask & (1u << c)) needed = needed > static_cast<uint32_t>((ins.tex_swizzle[c] & 3) + 1) ? needed : static_cast<uint32_t>((ins.tex_swizzle[c] & 3) + 1);
        if (needed == 0) needed = 1;
        const String w2 = temp(kWork2), z0 = zero();
        line("MOV", &w2, &z0);
        String words = temp(kWork2, ".");
        add(words, StringView("xyzw", needed));
        line("LOAD", &words, &buffer, &address_source);
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        const String w = temp(kWork);
        line("MOV", &w, &picked);
        break;
      }
      if (op == kBufStore) {
        uint32_t written = 0;
        for (uint32_t c = 0; c < 4; ++c) {
          if (!(ins.dst.mask & (1u << c))) continue;
          const String target = temp(kWork2, written == 0 ? ".x" : written == 1 ? ".y" : written == 2 ? ".z" : ".w");
          const String value = component(ins.src[2], c, 2);
          line("MOV", &target, &value);
          ++written;
        }
        if (written == 0) return true;
        String stored = str();
        add(stored, buffer.view());
        add(stored, ".");
        add(stored, StringView("xyzw", written));
        const String w2 = temp(kWork2);
        line("STORE", &stored, &address_source, &w2);
        return true;
      }
      static const char* const kAtomics[] = {"ATOMUADD", "ATOMAND", "ATOMOR", "ATOMXOR", "ATOMIMAX", "ATOMIMIN", "ATOMUMAX", "ATOMUMIN", "ATOMXCHG"};
      const String operand_value = operand(ins.src[1], 0, 2, nullptr, true), old = temp(kWork2, ".x");
      if (ins.control == kAtomicCompareExchange) {   // (ATOMCAS: the compare value, then the value)
        const String compare = operand(ins.src[2], 0, 3, nullptr, true);
        line_parts("ATOMCAS", {&old, &buffer, &address_source, &compare, &operand_value});
      } else {
        line(ins.control < 9 ? kAtomics[ins.control] : "ATOMUADD", &old, &buffer, &address_source, &operand_value);
      }
      if (op == kBufAtomic) return true;
      t = begin_result(ins, true, &direct);
      const String w = temp(kWork), old_all = temp(kWork2, ".xxxx");
      line("MOV", &w, &old_all);
      break;
    }
    case kBufCounter: {
      // The hidden counter of an append, consume or counter view: ATOMUADD of 1 (the count before) or of -1 (the count before, less one: the count after) on its word, BUFFER[k] at 0
      if (ins.uav >= graphics::kMaxStorageBuffers || storage_host_[ins.uav] < 0) {
        unsupported_ = true;
        break;
      }
      String buffer = str();
      add(buffer, "BUFFER[");
      add_uint(buffer, static_cast<uint32_t>(storage_host_[ins.uav]));
      add(buffer, "]");
      const String old = temp(kWork2, ".x"), zero_address = uint_imm(0), step = uint_imm(ins.control == 0 ? 1u : 0xFFFFFFFFu);
      line("ATOMUADD", &old, &buffer, &zero_address, &step);
      const String old_source = temp(kWork2, ".xxxx");   // (a source has four components)
      if (ins.control == 1) line("UADD", &old, &old_source, &step);
      t = begin_result(ins, true, &direct);
      const String w = temp(kWork), old_all = temp(kWork2, ".xxxx");
      line("MOV", &w, &old_all);
      break;
    }
    case kBufInfo: {
      // bufinfo: a buffer's bytes (RESQ), divided by the stride of a structured one; a typed view's element count (the IMGLEN / TBLEN of its binding)
      t = begin_result(ins, true, &direct);
      const String w = temp(kWork), size = temp(kWork2, ".x"), size_all = temp(kWork2, ".xxxx");
      if (ins.control == 0) {
        if (ins.uav >= graphics::kMaxStorageBuffers || storage_host_[ins.uav] < 0) {
          unsupported_ = true;
          break;
        }
        String buffer = str();
        add(buffer, "BUFFER[");
        add_uint(buffer, static_cast<uint32_t>(storage_host_[ins.uav]));
        add(buffer, "]");
        line_parts("RESQ", {&size, &buffer});
        const String stride = uint_imm(ins.stride);
        if (ins.stride) line("UDIV", &size, &size_all, &stride);
      } else {
        if (ins.uav >= graphics::kMaxImageSlots || image_host_[ins.uav] < 0) {
          unsupported_ = true;
          break;
        }
        const String count = mark_imm(ins.uav >= graphics::kTexelBufferSlotBase ? 4 : 2, static_cast<uint32_t>(image_host_[ins.uav]));
        line("MOV", &size, &count);
      }
      line("MOV", &w, &size_all);
      break;
    }
    case kF32ToF16: case kF16ToF32: {
      // The host has no PK2H / UP2H (they are accepted and do nothing), so the conversions are made of integer instructions: the rounding to nearest even, the subnormals, the infinities.
      t = begin_result(ins, false, &direct);
      auto whole = [&](uint32_t reg, char c) { String w = str(); add(w, "TEMP["); add_uint(w, reg); add(w, "]."); for (int k = 0; k < 4; ++k) add(w, StringView(&c, 1)); return w; };
      auto one = [&](uint32_t reg, char c) { String w = str(); add(w, "TEMP["); add_uint(w, reg); add(w, "]."); add(w, StringView(&c, 1)); return w; };
      auto constant = [&](uint32_t v) {
        const bool saved = force_integer_;
        force_integer_ = true;
        String w = str(); add(w, "IMM["); add_uint(w, imm4_bits(v, v, v, v)); add(w, "].xxxx");
        force_integer_ = saved;
        return w;
      };
      const String a = operand(ins.src[0], 0, 0, nullptr, true);
      const uint32_t r2 = kWork2, r3 = kWork3;
      const String x2 = one(r2, 'x'), y2 = one(r2, 'y'), z2 = one(r2, 'z'), w2 = one(r2, 'w'), x3 = one(r3, 'x'), y3 = one(r3, 'y'), z3 = one(r3, 'z'), w3 = one(r3, 'w');
      const String X2 = whole(r2, 'x'), Y2 = whole(r2, 'y'), Z2 = whole(r2, 'z'), W2 = whole(r2, 'w'), X3 = whole(r3, 'x'), Y3 = whole(r3, 'y'), Z3 = whole(r3, 'z'), W3 = whole(r3, 'w');
      if (op == kF32ToF16) {
        const String magnitude = constant(0x7FFFFFFFu);
        line("AND", &x2, &a, &magnitude);                                               // u: the magnitude's bits
        const String sign_bits = constant(0x80000000u), sixteen = constant(16), thirteen = constant(13), one_bit = constant(1);
        line("AND", &y2, &a, &sign_bits);
        line("USHR", &y2, &Y2, &sixteen);                                               // the sign, where a half has it
        line("USHR", &z2, &X2, &thirteen);
        line("AND", &z2, &Z2, &one_bit);                                                // the last kept bit of the fraction (ties go to even)
        const String rebias = constant(0xC8000FFFu);
        line("UADD", &w2, &X2, &rebias);                                                // the exponent rebased and the rounding bias added
        line("UADD", &w2, &W2, &Z2);
        line("USHR", &w2, &W2, &thirteen);                                              // the result for a normal number
        const String half_f = splat(0.5f), denorm_bias = constant(0xC1000000u);
        line("ADD", &x3, &X2, &half_f);                                                 // a subnormal or zero: add 0.5 and read the low bits
        line("UADD", &x3, &X3, &denorm_bias);
        const String inf_bits = constant(0x7F800000u), nan_half = constant(0x7E00u), inf_half = constant(0x7C00u);
        line("USLT", &y3, &inf_bits, &X2);                                              // a NaN: more than infinity
        line("UCMP", &y3, &Y3, &nan_half, &inf_half);
        const String big = constant(0x47800000u), small = constant(0x38800000u);
        line("USGE", &z3, &X2, &big);
        line("USLT", &w3, &X2, &small);
        line("UCMP", &w2, &W3, &X3, &W2);
        line("UCMP", &w2, &Z3, &Y3, &W2);
        line("OR", &w2, &W2, &Y2);
        line("MOV", &t, &W2);
      } else {
        const String mask16 = constant(0xFFFFu), mask15 = constant(0x7FFFu), thirteen = constant(13), exp_mask = constant(0x0F800000u), rebias = constant(0x38000000u), zero_c = constant(0);
        line("AND", &x2, &a, &mask16);                                                  // h
        line("AND", &y2, &X2, &mask15);
        line("SHL", &y2, &Y2, &thirteen);                                               // exponent and fraction in their float places
        line("AND", &z2, &Y2, &exp_mask);
        line("UADD", &y2, &Y2, &rebias);                                                // rebased
        line("USEQ", &w2, &Z2, &exp_mask);                                              // infinity or NaN: the exponent goes on to all ones
        line("UADD", &x3, &Y2, &rebias);
        line("UCMP", &y3, &W2, &X3, &Y2);
        const String hidden = constant(0x00800000u), denorm_unit = splat(-6.103515625e-05f);
        line("UADD", &z3, &Y2, &hidden);                                                // a subnormal or zero: the hidden bit added and taken off again as a float
        line("ADD", &z3, &Z3, &denorm_unit);
        line("USEQ", &w3, &Z2, &zero_c);
        line("UCMP", &y3, &W3, &Z3, &Y3);
        const String sign_bit = constant(0x8000u), sixteen = constant(16);
        line("AND", &x2, &X2, &sign_bit);
        line("SHL", &x2, &X2, &sixteen);
        line("OR", &y3, &Y3, &X2);
        line("MOV", &t, &Y3);
      }
      break;
    }
    case kTexQueryLod: {
      // lod: LODQ gives the clamped level in x and the unclamped in y
      const bool swizzled = ins.tex_swizzle[0] != 0 || ins.tex_swizzle[1] != 1 || ins.tex_swizzle[2] != 2 || ins.tex_swizzle[3] != 3;
      t = begin_result(ins, true, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "], ");
      add(sampler, dimension_name(p_.texture_kind_[unit]));
      const uint8_t xyxy[4] = {0, 1, 0, 1};
      const String coordinate = operand(ins.src[0], 0, 0, xyxy, false), texel = temp(kWork2), xy = temp(kWork2, ".xy"), z = temp(kWork2, ".zw"), zero_pair = zero();
      line("LODQ", &xy, &coordinate, &sampler);   // (the host's translation of the whole register fails: only the two components it makes)
      line("MOV", &z, &zero_pair);
      const String w = temp(kWork);
      if (swizzled) {
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
      } else {
        line("MOV", &w, &texel);
      }
      break;
    }
    case kTexGrad: case kTexBias: {
      // sample_d: TXD takes the two gradients after the coordinate; sample_b: TXB takes the bias in the coordinate's fourth component (as TXL the level)
      const bool swizzled = ins.tex_swizzle[0] != 0 || ins.tex_swizzle[1] != 1 || ins.tex_swizzle[2] != 2 || ins.tex_swizzle[3] != 3;
      t = begin_result(ins, true, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "], ");
      add(sampler, dimension_name(p_.texture_kind_[unit]));
      const String texel = temp(kWork2);
      const uint8_t xyxy[4] = {0, 1, 0, 1};
      if (op == kTexGrad) {
        const String coordinate = operand(ins.src[0], 0, 0, xyxy, false), dx = operand(ins.src[2], 0, 1, xyxy, false), dy = operand(ins.src[3], 0, 2, xyxy, false);
        String rest = str();
        add(rest, dy.view());
        add(rest, ", ");
        add(rest, sampler.view());
        String first = str();
        add(first, dx.view());
        add(first, ", ");
        add(first, rest.view());
        line("TXD", &texel, &coordinate, &first);
      } else {
        const String coordinate = operand(ins.src[0], 0, 0, xyxy, false), bias = operand(ins.src[2], 0, 1, nullptr, true);
        const String xy = temp(kWork3, ".xy"), w3 = temp(kWork3, ".w"), packed = temp(kWork3);
        line("MOV", &xy, &coordinate);
        line("MOV", &w3, &bias);
        line("TXB", &texel, &packed, &sampler);
      }
      const String w = temp(kWork);
      if (swizzled) {
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
      } else {
        line("MOV", &w, &texel);
      }
      break;
    }
    case kTexCompare: {
      // sample_c / sample_c_lz as the comparison of a gather of the red channels, filtered by hand: any texture whose red channel is the depth works (a depth texture's is), and the
      // comparison is the bound sampler's, from the constants (compare_passes). The weights are the fractions of the point in the footprint (of the place on the cube's face it
      // points at); a point filter weighs the texel it lies in alone. The level is the base one (the textures compared - depth buffers - have one).
      t = begin_result(ins, true, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      const graphics::TextureKind kind = p_.texture_kind(unit);
      const bool cube = kind == graphics::TextureKind::TextureCube, flat = kind == graphics::TextureKind::Texture2D;
      if (!flat && !cube && kind != graphics::TextureKind::Texture2DArray) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      compare_used_ = true;
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "], ");
      add(sampler, dimension_name(kind));
      String gather_sampler = str();
      add(gather_sampler, sampler.view());
      if (ins.texel_offset[0] || ins.texel_offset[1]) {
        const bool saved = force_integer_;
        force_integer_ = true;
        add(gather_sampler, ", IMM[");
        add_uint(gather_sampler, imm4_bits(static_cast<uint32_t>(static_cast<int32_t>(ins.texel_offset[0])), static_cast<uint32_t>(static_cast<int32_t>(ins.texel_offset[1])), 0, 0));
        add(gather_sampler, "].xyz");
        force_integer_ = saved;
      }
      const uint8_t xyzz[4] = {0, 1, 2, 2};
      const String coordinate = operand(ins.src[0], 0, 0, flat ? nullptr : xyzz, false), reference = operand(ins.src[2], 0, 1, nullptr, true);
      const String g = temp(kWork2), g_x = temp(kWork2, ".xxxx"), g_y = temp(kWork2, ".yyyy"), g_z = temp(kWork2, ".zzzz"), g_w = temp(kWork2, ".wwww");
      String red = str();
      add(red, "IMM[");
      add_uint(red, imm4_bits(0, 0, 0, 0));
      add(red, "].xxxx");
      line("TG4", &g, &coordinate, &red, &gather_sampler);
      // (the place in texels: the coordinate's - or the face's - times the base level's size, less half a texel)
      const String f = temp(kWork3), f_xy = temp(kWork3, ".xy"), f_src = temp(kWork3, ".xyxy"), f_x = temp(kWork3, ".xxxx"), f_y = temp(kWork3, ".yyyy"), f_z = temp(kWork3, ".zzzz"),
                   f_w = temp(kWork3, ".wwww");
      const String level = zero();
      String queried = str();
      add(queried, level.view());
      add(queried, ", ");
      add(queried, sampler.view());
      line("TXQ", &f, &queried);
      line("U2F", &f, &f);
      String place = str();
      if (cube) {
        // (the face: the largest of |x|, |y|, |z| - x first, then y, as the software device chooses -, and the place on it: (sc / major + 1) / 2, (tc / major + 1) / 2 with the
        // usual table: +-X sc = -+z tc = -y, +-Y sc = x tc = +-z, +-Z sc = +-x tc = -y)
        const String c = operand(ins.src[0], 0, 0, xyzz, false);
        const String e_x = temp(kCompare, ".x"), e_y = temp(kCompare, ".y"), e_z = temp(kCompare, ".z"), e_w = temp(kCompare, ".w");
        const String e_xxxx = temp(kCompare, ".xxxx"), e_yyyy = temp(kCompare, ".yyyy"), e_zzzz = temp(kCompare, ".zzzz"), e_wwww = temp(kCompare, ".wwww");
        const String h = temp(kCompare2), h_x = temp(kCompare2, ".x"), h_z = temp(kCompare2, ".z"), h_w = temp(kCompare2, ".w");
        const String h_xxxx = temp(kCompare2, ".xxxx"), h_zzzz = temp(kCompare2, ".zzzz"), h_wwww = temp(kCompare2, ".wwww");
        const String hx_src = temp(kCompare2, ".xxxx"), hy_src = temp(kCompare2, ".yyyy"), hz_src = temp(kCompare2, ".zzzz");
        const String a = absolute(c), one = splat(1.0f), half = splat(0.5f), zero_s = zero(), two = splat(2.0f), minus_one = splat(-1.0f);
        line("MOV", &h, &a);                                      // h = |x|, |y|, |z|
        line("SGE", &e_x, &hx_src, &hy_src);
        line("SGE", &e_y, &hx_src, &hz_src);
        line("MUL", &e_x, &e_xxxx, &e_yyyy);                      // e.x: the X face
        line("SGE", &e_y, &hy_src, &hz_src);
        const String not_x = negate(e_xxxx);
        line("MAD", &e_y, &e_yyyy, &not_x, &e_yyyy);              // e.y: the Y face (and not X)
        line("ADD", &e_z, &one, &not_x);
        const String not_y = negate(e_yyyy);
        line("ADD", &e_z, &e_zzzz, &not_y);                       // e.z: the Z face
        line("MUL", &e_w, &e_xxxx, &hx_src);
        line("MAD", &e_w, &e_yyyy, &hy_src, &e_wwww);
        line("MAD", &e_w, &e_zzzz, &hz_src, &e_wwww);             // e.w: the major axis
        line("SGE", &h, &c, &zero_s);                             // (the signs of x, y, z as +1 / -1)
        line("MAD", &h, &h, &two, &minus_one);
        const String cx = component(ins.src[0], 0, 0), cy = component(ins.src[0], 1, 0), cz = component(ins.src[0], 2, 0);
        // sc = X: -sign(x) z; Y: x; Z: sign(z) x (into h.w; h.x, sign(x), is used once)
        const String neg_hx = negate(hx_src);
        line("MUL", &h_w, &neg_hx, &cz);
        line("MUL", &h_w, &h_wwww, &e_xxxx);
        line("MAD", &h_w, &e_yyyy, &cx, &h_wwww);
        line("MUL", &h_x, &hz_src, &cx);
        line("MAD", &h_w, &e_zzzz, &h_xxxx, &h_wwww);
        // tc = X: -y; Y: sign(y) z; Z: -y (into h.z)
        line("MUL", &h_z, &hy_src, &cz);
        line("MUL", &h_z, &h_zzzz, &e_yyyy);
        line("ADD", &h_x, &e_xxxx, &e_zzzz);
        const String neg_cy = negate(cy);
        line("MAD", &h_z, &h_xxxx, &neg_cy, &h_zzzz);
        line("RCP", &e_w, &e_wwww);
        const String sc_tc = temp(kCompare2, ".wzww"), h_xy = temp(kCompare2, ".xy"), h_src = temp(kCompare2, ".xyxy");
        line("MUL", &h_xy, &sc_tc, &e_wwww);
        line("MAD", &h_xy, &h_src, &half, &half);                 // h.xy: the place on the face
        add(place, h_src.view());
      } else {
        const uint8_t xyxy[4] = {0, 1, 0, 1};
        add(place, operand(ins.src[0], 0, 0, xyxy, false).view());
      }
      const String negative_half = negate(splat(0.5f));
      line("MUL", &f_xy, &place, &f_src);
      line("ADD", &f_xy, &f_src, &negative_half);
      line("FRC", &f_xy, &f_src);
      // (a point filter: the texel the point is in - the second of a pair when the fraction is a half or more)
      String linear = str();
      add(linear, "CONST[");
      add_uint(linear, graphics::kSamplerCompareRegister + unit);
      add(linear, "].wwww");
      const String step = temp(kWork3, ".zw"), half = splat(0.5f), step_src = temp(kWork3, ".zwzw");
      line("SGE", &step, &f_src, &half);
      line("LRP", &f_xy, &linear, &f_src, &step_src);
      compare_passes(g, g, reference, unit);
      const String top = temp(kWork3, ".z"), bottom = temp(kWork3, ".w");
      line("LRP", &top, &f_x, &g_z, &g_w);
      line("LRP", &bottom, &f_x, &g_y, &g_x);
      const String result = temp(kWork);
      line("LRP", &result, &f_y, &f_w, &f_z);
      (void)f;
      break;
    }
    case kTexGather: {
      // gather4: TG4 takes the component (an integer immediate) between the coordinate and the sampler
      t = begin_result(ins, false, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      const uint8_t xyxy[4] = {0, 1, 0, 1}, xyzz[4] = {0, 1, 2, 2}, xyzw[4] = {0, 1, 2, 3};
      const bool flat = p_.texture_kind(unit) == graphics::TextureKind::Texture2D;
      // (a cube array's coordinate is the direction and the cube: all four)
      const bool cube_array = p_.texture_kind(unit) == graphics::TextureKind::TextureCubeArray;
      String coordinate = operand(ins.src[0], 0, 0, flat ? xyxy : cube_array ? xyzw : xyzz, false);
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "], ");
      add(sampler, dimension_name(p_.texture_kind(unit)));
      if (ins.control & 8) {
        // An offset in a register (TGSI takes the offsets of an instruction as literals): the footprint is moved by moving the coordinate to where the corner of the footprint it should have
        // is exactly between two texels - (floor(u * size - 0.5) + offset + 1) / size - which is as far as can be from a rounding at a texel's middle.
        const String work = temp(kWork2), size = temp(kWork3), work_xy = temp(kWork2, ".xy"), work_xy_src = temp(kWork2, ".xyxy"), size_xy = temp(kWork3, ".xy"), size_xy_src = temp(kWork3, ".xyxy"),
                     size_x = temp(kWork3, ".x"), size_y = temp(kWork3, ".y"), size_zw = temp(kWork3, ".zw"), size_zw_src = temp(kWork3, ".zwzw"), work_z = temp(kWork2, ".z");
        const String offset = operand(ins.src[2], 0, 2, xyxy, false), level = zero(), half = splat(0.5f), minus_half = negate(half), one = splat(1.0f);
        String queried = str();
        add(queried, level.view());
        add(queried, ", ");
        add(queried, sampler.view());
        line("TXQ", &size, &queried);
        line("U2F", &size_xy, &size_xy_src);
        line("I2F", &size_zw, &offset);
        line("MUL", &work_xy, &coordinate, &size_xy_src);
        line("ADD", &work_xy, &work_xy_src, &minus_half);
        line("FLR", &work_xy, &work_xy_src);
        line("ADD", &work_xy, &work_xy_src, &size_zw_src);
        line("ADD", &work_xy, &work_xy_src, &one);
        const String size_x_src = temp(kWork3, ".xxxx"), size_y_src = temp(kWork3, ".yyyy");
        line("RCP", &size_x, &size_x_src);
        line("RCP", &size_y, &size_y_src);
        line("MUL", &work_xy, &work_xy_src, &size_xy_src);
        if (!flat) line("MOV", &work_z, &coordinate);
        coordinate = temp(kWork2, flat ? ".xyxy" : ".xyzz");
        (void)work;
      }
      if (ins.texel_offset[0] || ins.texel_offset[1]) {
        const bool saved = force_integer_;
        force_integer_ = true;
        const uint32_t ox = static_cast<uint32_t>(static_cast<int32_t>(ins.texel_offset[0])), oy = static_cast<uint32_t>(static_cast<int32_t>(ins.texel_offset[1]));
        add(sampler, ", IMM[");
        add_uint(sampler, imm4_bits(ox, oy, 0, 0));
        add(sampler, "].xyz");
        force_integer_ = saved;
      }
      const bool compare = (ins.control & 4) != 0;
      String component = str();
      add(component, "IMM[");
      add_uint(component, imm4_bits(ins.control & 3, ins.control & 3, ins.control & 3, ins.control & 3));
      add(component, "].xxxx");
      if (compare) {
        // (gather4_c: the bound sampler's comparison of the reference with each of the four texels, made here as the sampler is not a comparison one: compare_passes)
        const String texels = temp(kWork3), reference = operand(ins.src[(ins.control & 8) ? 3 : 2], 0, 1, nullptr, true);
        line("TG4", &texels, &coordinate, &component, &sampler);
        compare_used_ = true;
        compare_passes(t, texels, reference, unit);
        break;
      }
      line("TG4", &t, &coordinate, &component, &sampler);
      break;
    }
    case kTexSamples: {
      // (the count the shader declared the texture with: a constant)
      t = begin_result(ins, true, &direct);
      // (count, 0, 0, 0) of the texture - TXQS, or the count it was declared with - or of the rasterizer, as an unsigned integer or a float, swizzled as the operand says
      const String w = temp(kWork), count = temp(kMs, ".x"), count_xxxx = temp(kMs, ".xxxx");
      if (ins.control == 1) {
        if (vertex_ || geometry_ || hull_ || domain_ || compute_) {
          unsupported_ = true;
          break;
        }
        const String n = raster_count();
        line("MOV", &count, &n);
      } else {
        const uint32_t unit = ins.src[0].number;
        if (unit >= graphics::kMaxTextureUnits) {
          unsupported_ = true;
          break;
        }
        sampler_used_[unit] = true;
        texture_samples(count, unit, dimension_name(p_.texture_kind(unit)));
      }
      const String rest = temp(kMs, ".yzw"), none = uimm(0);
      line("MOV", &rest, &none);
      if (!ins.vector) {
        const String all = temp(kMs);
        line("U2F", &all, &all);
      }
      String picked = temp(kMs, ".");
      for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
      line("MOV", &w, &picked);
      (void)count_xxxx;
      break;
    }
    case kSamplePos: {
      // samplepos: where a sample of the texture's standard pattern (its count by TXQS) or of the pass's is, (x, y, 0, 0) in pixels from the centre, swizzled as the operand says
      t = begin_result(ins, true, &direct);
      const String count = temp(kWork3, ".x"), count_xxxx = temp(kWork3, ".xxxx"), index = temp(kWork3, ".y"), index_yyyy = temp(kWork3, ".yyyy");
      if (ins.control == 1) {
        if (vertex_ || geometry_ || hull_ || domain_ || compute_) {
          unsupported_ = true;
          break;
        }
        const String n = raster_count();
        line("MOV", &count, &n);
      } else {
        const uint32_t unit = ins.src[1].number;
        if (unit >= graphics::kMaxTextureUnits) {
          unsupported_ = true;
          break;
        }
        sampler_used_[unit] = true;
        texture_samples(count, unit, dimension_name(p_.texture_kind(unit)));
      }
      const String which = operand(ins.src[0], 0, 0, nullptr, true);
      line("MOV", &index, &which);
      const String at = temp(kWork2, ".xy"), rest = temp(kWork2, ".zw"), none = zero();
      sample_position(at, index_yyyy, count_xxxx);
      {
        // (an image of the centre pattern - the device says which in the rasterizer's row, bit by unit and one for the pass -: every sample at (0, 0))
        const String centred = raster_centred(), bit = uimm(1u << (ins.control == 1 ? graphics::kRasterizerCentreBit : ins.src[1].number));
        const String test = temp(kMs2, ".x"), test_x = temp(kMs2, ".xxxx"), at_xyxy = temp(kWork2, ".xyxy");
        line("AND", &test, &centred, &bit);
        line("UCMP", &at, &test_x, &none, &at_xyxy);
      }
      line("MOV", &rest, &none);
      const String w = temp(kWork);
      String picked = temp(kWork2, ".");
      for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
      line("MOV", &w, &picked);
      break;
    }
    case kEvalSample: case kEvalCentroid: case kEvalSnapped: {
      // An input at another point of the pixel: INTERP_SAMPLE (the sample in the host's numbering), INTERP_CENTROID, INTERP_OFFSET (sixteenths of a pixel: four signed bits each way)
      t = begin_result(ins, true, &direct);
      const Instr::Src& input = ins.src[0];
      if (vertex_ || geometry_ || hull_ || domain_ || compute_ || input.type != kInput || input.slot < 0 || input.slot >= 16 || input.at_vertex) {
        unsupported_ = true;
        break;
      }
      in_used_[input.slot] = true;
      String in = str();
      add(in, "IN[");
      add_uint(in, static_cast<uint32_t>(input.slot));
      add(in, "]");
      const String value = temp(kWork2);
      if (op == kEvalCentroid) {
        line("INTERP_CENTROID", &value, &in);
      } else if (op == kEvalSample) {
        const String index = temp(kWork3, ".x"), index_xxxx = temp(kWork3, ".xxxx"), which = operand(ins.src[1], 0, 1, nullptr, true), count = raster_count();
        line("MOV", &index, &which);
        host_sample_index(index, index_xxxx, count);
        line("INTERP_SAMPLE", &value, &in, &index_xxxx);
      } else {
        // (the offset's x and y: the low four bits, sign-extended - shifted up to the top and back -, in sixteenths)
        const uint8_t xyxy[4] = {0, 1, 0, 1};
        const String offset = operand(ins.src[1], 0, 1, xyxy, false), xy = temp(kWork3, ".xy"), xyxy_t = temp(kWork3, ".xyxy");
        const String up = uimm(28), sixteenth = splat(1.0f / 16.0f);
        line("MOV", &xy, &offset);
        line("SHL", &xy, &xyxy_t, &up);
        line("ISHR", &xy, &xyxy_t, &up);
        line("I2F", &xy, &xyxy_t);
        line("MUL", &xy, &xyxy_t, &sixteenth);
        line("INTERP_OFFSET", &value, &in, &xyxy_t);
      }
      // (then the operand's swizzle and modifier, as for any source)
      Instr::Src picked = input;
      picked.type = kTemp, picked.number = static_cast<uint16_t>(kWork2), picked.slot = kSlotNone;
      const String result = operand(picked, 0, 0, nullptr, false), w = temp(kWork);
      line("MOV", &w, &result);
      break;
    }
    case kTexFetchMs: {
      // ld_ms: TXF on a multisampled view takes the sample in the fourth component of the coordinate
      const bool swizzled = ins.tex_swizzle[0] != 0 || ins.tex_swizzle[1] != 1 || ins.tex_swizzle[2] != 2 || ins.tex_swizzle[3] != 3;
      t = begin_result(ins, true, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "]");
      String dim = str();
      const bool array = p_.texture_kind(unit) == graphics::TextureKind::Texture2DMSArray;   // (the layer in z)
      add(dim, array ? "2D_ARRAY_MSAA" : "2D_MSAA");
      const String texel = temp(kWork2);
      const uint8_t xyxy[4] = {0, 1, 0, 1}, xyzz[4] = {0, 1, 2, 2};
      const String coordinate = operand(ins.src[0], 0, 0, array ? xyzz : xyxy, false), sample = operand(ins.src[2], 0, 1, nullptr, true);
      const String xy = temp(kWork3, array ? ".xyz" : ".xy"), sw = temp(kWork3, ".w"), packed = temp(kWork3);
      line("MOV", &xy, &coordinate);
      line("MOV", &sw, &sample);
      if (p_.texture_samples_[unit] == 0 && !d3d_sample_order_) {
        // (a texture declared without a count: the host's numbering of the samples by the count bound - TXQS)
        const String count = temp(kMs, ".x"), count_xxxx = temp(kMs, ".xxxx"), swx = temp(kWork3, ".wwww");
        texture_samples(count, unit, array ? "2D_ARRAY_MSAA" : "2D_MSAA");
        host_sample_index(sw, swx, count_xxxx);
      } else if (p_.texture_samples_[unit] == 4 && !d3d_sample_order_) {
        // (the host's sample 1 is Direct3D's sample 3 and the other way round - found by drawing edges through a pixel and seeing which samples they covered: an index of 1 or 3 has its
        // second bit flipped: index ^ ((index & 1) << 1))
        const String one = splat(1.0f), t = temp(kWork2, ".w"), tx = temp(kWork2, ".wwww"), swx = temp(kWork3, ".wwww");
        float ones[4];
        for (float& f : ones) f = __builtin_bit_cast(float, 1u);
        const String one_bits = imm_text(ones, ".xxxx");
        line("AND", &t, &swx, &one_bits);
        line("SHL", &t, &tx, &one_bits);
        line("XOR", &sw, &swx, &tx);
        (void)one;
      }
      line("TXF", &texel, &packed, &sampler, &dim);
      const String w = temp(kWork);
      if (swizzled) {
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
      } else {
        line("MOV", &w, &texel);
      }
      break;
    }
    case kTexFetch: case kTexLod: case kTexSize: {
      const bool swizzled = ins.tex_swizzle[0] != 0 || ins.tex_swizzle[1] != 1 || ins.tex_swizzle[2] != 2 || ins.tex_swizzle[3] != 3;
      t = begin_result(ins, true, &direct);
      const uint32_t unit = ins.src[1].number;
      if (unit >= graphics::kMaxTextureUnits) {
        unsupported_ = true;
        break;
      }
      sampler_used_[unit] = true;
      String sampler = str();
      add(sampler, "SAMP[");
      add_uint(sampler, unit);
      add(sampler, "]");
      String dim = str();
      const graphics::TextureKind kind = p_.texture_kind_[unit];
      add(dim, dimension_name(kind));
      const String texel = temp(kWork2);
      if (op == kTexFetch) {   // ld: integer x y (and z, the slice or layer) in the first components, the level in the last
        const String coordinate = operand(ins.src[0], 0, 0, nullptr, false);
        line("TXF", &texel, &coordinate, &sampler, &dim);
      } else if (op == kTexLod && kind == graphics::TextureKind::TextureCubeArray) {   // sample_l of a cube array: the direction and the cube take all four components, the level goes in TXL2's second source
        const String coordinate = operand(ins.src[0], 0, 0, nullptr, false), level = operand(ins.src[2], 0, 1, nullptr, true);
        const String lod = temp(kWork3, ".x"), lod_source = temp(kWork3, ".xxxx");
        const String direction = temp(kWork2);
        String target = str();
        add(target, sampler.view());
        add(target, ", ");
        add(target, dim.view());
        line("MOV", &direction, &coordinate);
        line("MOV", &lod, &level);
        line("TXL2", &texel, &direction, &lod_source, &target);
      } else if (op == kTexLod) {   // sample_l: the coordinate, and the level next to it
        const uint8_t xyxy[4] = {0, 1, 0, 1}, xyzz[4] = {0, 1, 2, 2};
        const bool flat = kind == graphics::TextureKind::Texture2D;
        const String coordinate = operand(ins.src[0], 0, 0, flat ? xyxy : xyzz, false), level = operand(ins.src[2], 0, 1, nullptr, true);
        const String xy = temp(kWork3, flat ? ".xy" : ".xyz"), lod = temp(kWork3, ".w"), packed = temp(kWork3);
        line("MOV", &xy, &coordinate);
        line("MOV", &lod, &level);
        line("TXL", &texel, &packed, &sampler, &dim);
      } else {   // resinfo: width, height, (depth), levels of the level named by the source
        const String level = operand(ins.src[0], 0, 0, nullptr, true);
        line("TXQ", &texel, &level, &sampler, &dim);
        if (kind == graphics::TextureKind::Texture2D || kind == graphics::TextureKind::TextureCube || kind == graphics::TextureKind::Texture2DMS) {   // (no depth: resinfo leaves zero)
          const String tz = temp(kWork2, ".z"), z0 = zero();
          line("MOV", &tz, &z0);
        }
        if (graphics::is_multisampled_kind(kind)) {   // (one level)
          const String tw = temp(kWork2, ".w"), one = uimm(1);
          line("MOV", &tw, &one);
        }
        if (ins.control != 2) {   // floats (0) or reciprocals (1)
          line("U2F", &texel, &texel);
          if (ins.control == 1) line("RCP", &texel, &texel);
        }
      }
      const String w = temp(kWork);
      if (swizzled) {
        String picked = temp(kWork2, ".");
        for (uint32_t c = 0; c < 4; ++c) add(picked, StringView(&"xyzw"[ins.tex_swizzle[c] & 3], 1));
        line("MOV", &w, &picked);
      } else {
        line("MOV", &w, &texel);
      }
      break;
    }
    case kSqrt: case kSin: case kCos: case kRsq: case kExp:   // TGSI's scalar instructions, once per component
      per_channel(ins, op == kSqrt ? "SQRT" : op == kSin ? "SIN" : op == kCos ? "COS" : op == kRsq ? "RSQ" : "EX2", false, &direct);
      break;
    // --- instructions of several TGSI instructions: built in the work register
    case kSinCos: {
      t = begin_result(ins, true, &direct);
      const String a = operand(ins.src[0], 0, 0, nullptr, true);
      const String w = temp(kWork), z = zero();
      line("MOV", &w, &z);
      if (ins.dst.mask & 1) {
        const String wx = temp(kWork, ".x");
        line("COS", &wx, &a);
      }
      if (ins.dst.mask & 2) {
        const String wy = temp(kWork, ".y");
        line("SIN", &wy, &a);
      }
      break;
    }
    case kLit: {
      t = begin_result(ins, true, &direct);
      const String ax = component(ins.src[0], 0, 0), ay = component(ins.src[0], 1, 1), aw = component(ins.src[0], 3, 2);
      const String w = temp(kWork), z = zero();
      const float one_zero[4] = {1.0f, 0.0f, 0.0f, 1.0f};
      const String init = imm_text(one_zero, ".xyzw");
      line("MOV", &w, &init);
      const String sx = temp(kWork2, ".x"), sy = temp(kWork2, ".y"), sz = temp(kWork2, ".z"), sw = temp(kWork2, ".w");
      const String syy = temp(kWork2, ".yyyy"), szz = temp(kWork2, ".zzzz"), sww = temp(kWork2, ".wwww"), sxx = temp(kWork2, ".xxxx");
      const String low = splat(-127.9961f), high = splat(127.9961f);
      line("MAX", &sx, &ax, &z);
      line("MAX", &sy, &ay, &z);
      line("MAX", &sz, &aw, &low);
      line("MIN", &sz, &szz, &high);
      line("POW", &sw, &syy, &szz);   // max(y, 0) ^ w
      const String ux = temp(kWork3, ".x"), uy = temp(kWork3, ".y"), uxx = temp(kWork3, ".xxxx"), uyy = temp(kWork3, ".yyyy");
      line("SLT", &ux, &z, &ax);   // x > 0
      line("SLT", &uy, &z, &ay);   // y > 0
      line("MUL", &ux, &uxx, &uyy);
      const String not_ux = negate(uxx);
      line("CMP", &sw, &not_ux, &sww, &z);   // (both: the power, else 0)
      const String wy = temp(kWork, ".y"), wz = temp(kWork, ".z");
      line("MOV", &wy, &sxx);
      line("MOV", &wz, &sww);
      break;
    }
    case kDst: {   // (1, a.y * b.y, a.z, b.w)
      t = begin_result(ins, true, &direct);
      const String ay = component(ins.src[0], 1, 0), by = component(ins.src[1], 1, 1), az = component(ins.src[0], 2, 2), bw = component(ins.src[1], 3, 3);
      const float unit[4] = {1.0f, 0.0f, 0.0f, 0.0f};
      const String w = temp(kWork), wy = temp(kWork, ".y"), wz = temp(kWork, ".z"), ww = temp(kWork, ".w"), init = imm_text(unit, ".xyzw");
      line("MOV", &w, &init);
      line("MUL", &wy, &ay, &by);
      line("MOV", &wz, &az);
      line("MOV", &ww, &bw);
      break;
    }
    case kM4x4: case kM4x3: case kM3x4: case kM3x3: case kM3x2: {
      t = begin_result(ins, true, &direct);
      const uint32_t rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM4x3 || op == kM3x3 ? 3 : 2;
      const bool wide = op == kM4x4 || op == kM4x3;
      const String a = operand(ins.src[0], 0, 0, nullptr, false);
      const String w = temp(kWork), z = zero();
      line("MOV", &w, &z);
      for (uint32_t i = 0; i < rows; ++i) {
        const String row = operand(ins.src[1], i, 1, nullptr, false);
        String target = str();
        add(target, "TEMP[");
        add_uint(target, kWork);
        add(target, "].");
        add(target, StringView(&"xyzw"[i], 1));
        line(wide ? "DP4" : "DP3", &target, &a, &row);
      }
      break;
    }
    default: unsupported_ = true; return true;
  }
  end_result(ins, d, direct);
  return true;
}

// A hull shader's control point phase is over: the output control point this invocation made goes to the per-vertex outputs, at the invocation's index.
void TgsiEmitter::write_control_point_outputs() {
  const String pos = temp(kPosition);
  String o = str();
  add(o, "OUT[");
  add_uint(o, current_cp_);
  add(o, "][0]");
  line("MOV", &o, &pos);
  for (uint32_t i = 0; i < varyings_; ++i) {
    String target = str();
    add(target, "OUT[");
    add_uint(target, current_cp_);
    add(target, "][");
    add_uint(target, i + 1);
    add(target, "]");
    const String v = temp(kVarying + i);
    line("MOV", &target, &v);
  }
  if (!p_.hs_pass_through_) {
    write_distances();
    return;
  }
  // (no control point phase: the input control point's distances as they came, packed the same - the signatures are the same)
  for (uint32_t j = 0; j * 4 < distance_count() && j < 2; ++j) {
    distance_in_used_[j] = true;
    String target = str(), in = str();
    add(target, "OUT[");
    add_uint(target, current_cp_);
    add(target, "][");
    add_uint(target, distance_output() + j);
    add(target, "]");
    add(in, "IN[");
    add_uint(in, current_cp_);
    add(in, "][");
    add_uint(in, distance_input(j));
    add(in, "]");
    line("MOV", &target, &in);
  }
}

void TgsiEmitter::assemble(String* out) {
  out->clear();
  if (geometry_) {
    static const char* const kInputs[] = {"POINTS", "LINES", "TRIANGLES", "LINES_ADJACENCY", "TRIANGLES_ADJACENCY"};
    static const char* const kOutputs[] = {"POINTS", "LINE_STRIP", "TRIANGLE_STRIP"};
    add(*out, "GEOM\nPROPERTY GS_INPUT_PRIMITIVE ");
    add(*out, kInputs[static_cast<uint32_t>(p_.geometry_input_)]);
    add(*out, "\nPROPERTY GS_OUTPUT_PRIMITIVE ");
    add(*out, kOutputs[static_cast<uint32_t>(p_.geometry_output_)]);
    add(*out, "\nPROPERTY GS_MAX_OUTPUT_VERTICES ");
    add_uint(*out, p_.geometry_max_vertices_);
    add(*out, "\nPROPERTY GS_INVOCATIONS ");
    add_uint(*out, p_.geometry_instances_);
    add(*out, "\nDCL IN[][0], POSITION\n");
    if (sys_used_[kSysGsInstanceId]) add(*out, "DCL SV[0], INVOCATIONID\n");
    // (vPrim: an input of the primitive, not a system value - the host reads a geometry shader's PRIMID input as gl_PrimitiveIDIn, while its system value would be the
    // output gl_PrimitiveID)
    if (sys_used_[kSysPrimitiveId]) {
      add(*out, "DCL IN[");
      add_uint(*out, varyings_ + 1);
      add(*out, "], PRIM_ID\n");
    }
    for (uint32_t i = 0; i < varyings_; ++i) {
      add(*out, "DCL IN[][");
      add_uint(*out, i + 1);
      add(*out, "], GENERIC[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    add(*out, "DCL OUT[0], POSITION\n");
    for (uint32_t i = 0; i < varyings_; ++i) {
      add(*out, "DCL OUT[");
      add_uint(*out, i + 1);
      add(*out, "], GENERIC[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    // (the position as the shader wrote it, +Y up: what stream output takes, as the host's output 0 is turned over; one register for each stream)
    for (uint32_t k = 0; k < p_.geometry_streams(); ++k) {
      add(*out, "DCL OUT[");
      add_uint(*out, extra() + k);
      add(*out, "], GENERIC[");
      add_uint(*out, varyings_ + k);
      add(*out, "]\n");
    }
    // (SV_RenderTargetArrayIndex: the host's layer output, after those)
    if (p_.writes_layer_) {
      add(*out, "DCL OUT[");
      add_uint(*out, extra() + p_.geometry_streams());
      add(*out, "], LAYER\n");
    }
    if (p_.writes_viewport_) {   // (SV_ViewportArrayIndex: the host's viewport index output)
      add(*out, "DCL OUT[");
      add_uint(*out, extra() + p_.geometry_streams() + (p_.writes_layer_ ? 1 : 0));
      add(*out, "], VIEWPORT_INDEX\n");
    }
    if (writes_rate_) {
      add(*out, "DCL OUT[");
      add_uint(*out, rate_output());
      add(*out, "], SHADINGRATE\n");
    }
    if (writes_psize_) {
      add(*out, "DCL OUT[");
      add_uint(*out, psize_output());
      add(*out, "], PSIZE\n");
    }
    declare_distances(out);
    declare_distance_inputs(out);
  }
  if (hull_ || domain_) {
    if (hull_) {
      add(*out, "TESS_CTRL\nPROPERTY TCS_VERTICES_OUT ");
      add_uint(*out, p_.tess_output_points_);
      add(*out, "\nDCL SV[0], INVOCATIONID\n");
    } else {
      // (the values of these properties are numbers: PIPE_PRIM_LINES is 1, PIPE_PRIM_TRIANGLES 4, PIPE_PRIM_QUADS 7; PIPE_TESS_SPACING_EQUAL is 2, which is what integer partitioning is: a power
      // of two is made by rounding the factors up in the control shader)
      const graphics::TessDomain tess_domain = p_.tess_domain_;
      add(*out, "TESS_EVAL\nPROPERTY TES_PRIM_MODE ");
      add(*out, tess_domain == graphics::TessDomain::Isoline ? "1" : tess_domain == graphics::TessDomain::Triangle ? "4" : "7");
      add(*out, "\nPROPERTY TES_SPACING 2\n");
      add(*out, p_.tess_output_ == graphics::TessOutput::TriangleCw ? "PROPERTY TES_VERTEX_ORDER_CW 1\n" : "PROPERTY TES_VERTEX_ORDER_CW 0\n");
      add(*out, p_.tess_output_ == graphics::TessOutput::Point ? "PROPERTY TES_POINT_MODE 1\n" : "PROPERTY TES_POINT_MODE 0\n");
      add(*out, "DCL SV[0], TESSCOORD\n");
    }
    add(*out, "DCL IN[][0], POSITION\n");
    for (uint32_t i = 0; i < varyings_; ++i) {
      add(*out, "DCL IN[][");
      add_uint(*out, i + 1);
      add(*out, "], GENERIC[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    add(*out, hull_ ? "DCL OUT[][0], POSITION\n" : "DCL OUT[0], POSITION\n");
    for (uint32_t i = 0; i < varyings_; ++i) {
      add(*out, hull_ ? "DCL OUT[][" : "DCL OUT[");
      add_uint(*out, i + 1);
      add(*out, hull_ ? "], GENERIC[" : "], GENERIC[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    if (hull_) {
      add(*out, "DCL OUT[");
      add_uint(*out, extra());
      add(*out, "], TESSOUTER\nDCL OUT[");
      add_uint(*out, extra() + 1);
      add(*out, "], TESSINNER\n");
    }
    if (domain_) {
      add(*out, "DCL OUT[");
      add_uint(*out, extra());
      add(*out, "], GENERIC[");
      add_uint(*out, varyings_);
      add(*out, "]\n");
      if (writes_psize_) {
        add(*out, "DCL OUT[");
        add_uint(*out, psize_output());
        add(*out, "], PSIZE\n");
      }
    }
    declare_distances(out);
    declare_distance_inputs(out);
  }
  if (!geometry_ && !hull_ && !domain_) add(*out, compute_ ? "COMP\n" : vertex_ ? "VERT\n" : p_.color_outputs_ > 1 ? "FRAG\n" : "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n");
  if (geometry_ || hull_ || domain_) {
    // (the declarations are above)
  } else if (compute_) {
    add(*out, "PROPERTY CS_FIXED_BLOCK_WIDTH ");
    add_uint(*out, p_.thread_group_[0]);
    add(*out, "\nPROPERTY CS_FIXED_BLOCK_HEIGHT ");
    add_uint(*out, p_.thread_group_[1]);
    add(*out, "\nPROPERTY CS_FIXED_BLOCK_DEPTH ");
    add_uint(*out, p_.thread_group_[2]);
    add(*out, "\nDCL SV[0], BLOCK_ID\nDCL SV[1], THREAD_ID\n");
    if (shared_used_) add(*out, "DCL MEMORY[0], SHARED\n");
  } else if (vertex_) {
    for (uint32_t i = 0; i <= max_attribute_; ++i) {
      add(*out, "DCL IN[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    if (sys_used_[kSysVertexId]) add(*out, "DCL SV[0], VERTEXID\n");
    if (sys_used_[kSysInstanceId]) add(*out, "DCL SV[1], INSTANCEID\n");
    add(*out, "DCL OUT[0], POSITION\n");
    for (uint32_t i = 0; i < varyings_; ++i) {
      add(*out, "DCL OUT[");
      add_uint(*out, i + 1);
      add(*out, "], GENERIC[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    // (the position as the shader wrote it, for stream output: see the geometry shader's)
    add(*out, "DCL OUT[");
    add_uint(*out, extra());
    add(*out, "], GENERIC[");
    add_uint(*out, varyings_);
    add(*out, "]\n");
    if (writes_rate_) {
      add(*out, "DCL OUT[");
      add_uint(*out, rate_output());
      add(*out, "], SHADINGRATE\n");
    }
    if (writes_psize_) {
      add(*out, "DCL OUT[");
      add_uint(*out, psize_output());
      add(*out, "], PSIZE\n");
    }
    declare_distances(out);
  } else {
    // (each input interpolated as the shader declared it - graphics::ShaderModuleDesc::interpolation -: perspective-correct, noperspective or flat, at the centre, the centroid or
    // the sample)
    auto location = [&](uint8_t at) { return at == graphics::kAtCentroid ? ", CENTROID" : at == graphics::kAtSample ? ", SAMPLE" : ""; };
    for (uint32_t i = 0; i < 16; ++i) {
      if (!in_used_[i]) continue;
      if (per_vertex_in_[i]) {
        // (an input read at each of the primitive's vertices - GetAttributeAtVertex -: not interpolated)
        add(*out, "DCL IN[][");
        add_uint(*out, i);
        add(*out, "], GENERIC[");
        add_uint(*out, i);
        add(*out, "]\n");
        continue;
      }
      const uint8_t word = p_.interpolation(i);
      const graphics::InterpolationKind kind = graphics::interpolation_kind(word);
      add(*out, "DCL IN[");
      add_uint(*out, i);
      add(*out, "], GENERIC[");
      add_uint(*out, i);
      add(*out, kind == graphics::kInterpolateFlat ? "], CONSTANT" : kind == graphics::kInterpolateNoPerspective ? "], LINEAR" : "], PERSPECTIVE");
      if (kind != graphics::kInterpolateFlat) add(*out, location(graphics::interpolation_location(word)));
      add(*out, "\n");
    }
    if (sys_used_[kSysPosition]) {
      add(*out, "DCL IN[16], POSITION, LINEAR");
      add(*out, location(p_.position_location()));
      add(*out, "\n");
    }
    if (sys_used_[kSysFrontFacing]) add(*out, "DCL IN[17], FACE, CONSTANT\n");
    if (sys_used_[kSysPrimitiveId]) add(*out, "DCL IN[18], PRIM_ID, CONSTANT\n");
    if (sys_used_[kSysSampleIndex]) add(*out, "DCL SV[0], SAMPLEID\n");
    if (sys_used_[kSysCoverage]) add(*out, "DCL SV[1], SAMPLEMASK\n");
    if (sys_used_[kSysPosition] && p_.position_location() == graphics::kAtSample) add(*out, "DCL SV[2], SAMPLEPOS\n");
    // (Shader Model 6.1's pixel inputs, on the devices that have them: SV_Barycentrics perspective-correct and noperspective, SV_ShadingRate)
    if (sys_used_[kSysBarycentrics] && barycentrics()) {
      add(*out, "DCL IN[");
      add_uint(*out, 16 + kSysBarycentrics);
      add(*out, "], BARYCENTRIC, PERSPECTIVE\n");
    }
    if (sys_used_[kSysBarycentricsLinear] && barycentrics()) {
      add(*out, "DCL IN[");
      add_uint(*out, 16 + kSysBarycentricsLinear);
      add(*out, "], BARYCENTRIC, LINEAR\n");
    }
    if (sys_used_[kSysShadingRate] && shading_rates()) {
      add(*out, "DCL IN[");
      add_uint(*out, 16 + kSysShadingRate);
      add(*out, "], SHADINGRATE, CONSTANT\n");
    }
    if (sys_used_[kSysPointCoord]) {   // (the place in the point: the host's gl_PointCoord)
      add(*out, "DCL IN[");
      add_uint(*out, 16 + kSysPointCoord);
      add(*out, "], PCOORD, LINEAR\n");
    }
    declare_distance_inputs(out);
    add(*out, "DCL OUT[0], COLOR\n");
    for (uint32_t i = 1; i < p_.color_outputs_; ++i) {
      add(*out, "DCL OUT[");
      add_uint(*out, i);
      add(*out, "], COLOR[");
      add_uint(*out, i);
      add(*out, "]\n");
    }
    if (p_.writes_depth_) {
      add(*out, "DCL OUT[");
      add_uint(*out, p_.color_outputs_);
      add(*out, "], POSITION\n");
    }
    if (coverage_written_) {   // (SV_Coverage: after the colours and the depth)
      add(*out, "DCL OUT[");
      add_uint(*out, coverage_output());
      add(*out, "], SAMPLEMASK\n");
    }
  }
  if (sys_used_[kSysViewId] && views() && !compute_) {
    add(*out, "DCL SV[");
    add_uint(*out, kViewIdSv);
    add(*out, "], VIEWINDEX\n");
  }
  // The samplers and views the program reads, in whichever stage it is (a vertex or compute shader reads textures too)
  for (uint32_t i = 0; i < graphics::kMaxTextureUnits; ++i) {
    if (!sampler_used_[i]) continue;
    add(*out, "DCL SAMP[");
    add_uint(*out, i);
    add(*out, "]\nDCL SVIEW[");
    add_uint(*out, i);
    add(*out, "], ");
    add(*out, dimension_name(p_.texture_kind(i)));
    add(*out, ", FLOAT\n");
  }
  // (the buffers the program declares, numbered as bindings_ says: BUFFER[k] is storage slot bindings_.storage[k])
  for (uint32_t k = 0; k < bindings_.storage_count; ++k) {
    add(*out, "DCL BUFFER[");
    add_uint(*out, k);
    add(*out, "]\n");
  }
  // (the storage images: each with its target, the format of what is bound there - IMGFMT<k>, the device's to fill in -, written; and the typed views of buffers of t#, the host's
  // buffer views SVIEW[kTgsiTexelViewBase + k] of the values the shader declared)
  for (uint32_t k = 0; k < bindings_.image_count; ++k) {
    add(*out, "DCL IMAGE[");
    add_uint(*out, k);
    add(*out, "], ");
    add(*out, image_target(bindings_.images[k]));
    add(*out, ", IMGFMT");
    add_uint(*out, k);
    add(*out, ", WR\n");
  }
  for (uint32_t k = 0; k < bindings_.texel_count; ++k) {
    const D3d9Program::ImageReturn ret = p_.image_return(bindings_.texels[k]);
    add(*out, "DCL SAMP[");
    add_uint(*out, graphics::kTgsiTexelViewBase + k);
    add(*out, "]\nDCL SVIEW[");
    add_uint(*out, graphics::kTgsiTexelViewBase + k);
    add(*out, "], BUFFER, ");
    add(*out, ret == D3d9Program::ImageReturn::Uint ? "UINT" : ret == D3d9Program::ImageReturn::Sint ? "SINT" : "FLOAT");
    add(*out, "\n");
  }
  add(*out, "DCL CONST[0..");
  add_uint(*out, p_.constant_registers_ - 1);
  add(*out, "]\n");
  for (uint32_t n = 0; n < graphics::kMaxBoundConstantBuffers; ++n) {   // (the bound constant buffers: CONST[n + 1], TgsiBindings::constant_buffers)
    if (!(p_.bound_constant_buffers() >> n & 1)) continue;
    add(*out, "DCL CONST[");
    add_uint(*out, n + 1);
    add(*out, "][0..");
    add_uint(*out, p_.bound_constant_rows(n) - 1u);
    add(*out, "]\n");
  }
  if (compare_used_) {   // (the comparisons of the samplers bound, one register for each unit: ShaderModuleDesc::sampler_constants)
    add(*out, "DCL CONST[");
    add_uint(*out, graphics::kSamplerCompareRegister);
    add(*out, "..");
    add_uint(*out, graphics::kSamplerCompareRegister + graphics::kMaxTextureUnits - 1);
    add(*out, "]\n");
  }
  if (raster_used_) {   // (the pass's sample count, after them)
    add(*out, "DCL CONST[");
    add_uint(*out, graphics::kRasterizerRegister);
    add(*out, "]\n");
  }
  if (addr_used_) add(*out, "DCL ADDR[0]\n");
  add(*out, "DCL TEMP[0..");
  add_uint(*out, kTempCount - 1);
  add(*out, "]\n");
  for (uint64_t i = 0; i < imms_.count(); ++i) {
    add(*out, "IMM[");
    add_uint(*out, i);
    // A value that is no ordinary float (an integer literal: a denormal, or all ones, or a large one) is written as its bits.
    if (imms_[i].mark) {
      // (a number of the bindings: the device's to write)
      static const char* const kMarks[] = {"", "IMGOFS", "IMGLEN", "TBOFS", "TBLEN"};
      add(*out, "] UINT32 {");
      for (uint32_t k = 0; k < 4; ++k) {
        if (k) add(*out, ", ");
        add(*out, kMarks[imms_[i].mark < 5 ? imms_[i].mark : 0]);
        add_uint(*out, imms_[i].mark_index);
      }
      add(*out, "}\n");
      continue;
    }
    bool integer = imms_[i].integer;
    for (uint32_t k = 0; k < 4; ++k) {
      const uint32_t exponent = (imms_[i].bits[k] >> 23) & 0xFF, mantissa = imms_[i].bits[k] & 0x7FFFFF;
      integer = integer || (exponent == 0 && mantissa != 0) || (p_.major_ >= 4 && exponent >= 0x9C);   // (a Shader Model 4 literal is typeless: one too large to write as a decimal is an integer, 0xFF000000 and the like)
      integer = integer || !decimal_exact(__builtin_bit_cast(float, imms_[i].bits[k]));   // (and any other the decimal text would change)
    }
    add(*out, integer ? "] UINT32 {" : "] FLT32 {");
    for (uint32_t k = 0; k < 4; ++k) {
      if (k) add(*out, ", ");
      if (integer) add_uint(*out, imms_[i].bits[k]);   // (decimal: the parser takes no hex)
      else add_float(*out, __builtin_bit_cast(float, imms_[i].bits[k]));
    }
    add(*out, "}\n");
  }
  add(*out, body_.view());
}

void TgsiEmitter::write_outputs() {
if (vertex_ || domain_) {
    const float flip[4] = {1.0f, -1.0f, 1.0f, 1.0f};
    const String pos = temp(kPosition), factor = imm_text(flip, ".xyzw");
    String o = str();
    add(o, "OUT[0]");
    line("MUL", &o, &pos, &factor);
    String upright = str();
    add(upright, "OUT[");
    add_uint(upright, extra());
    add(upright, "]");
    line("MOV", &upright, &pos);
    for (uint32_t i = 0; i < varyings_; ++i) {
      String target = str();
      add(target, "OUT[");
      add_uint(target, i + 1);
      add(target, "]");
      const String v = temp(kVarying + i);
      line("MOV", &target, &v);
    }
    if (writes_rate_ && vertex_) {
      String rate = str();
      add(rate, "OUT[");
      add_uint(rate, rate_output());
      add(rate, "].x");
      const String value = temp(kShadingRate, ".xxxx");
      line("MOV", &rate, &value);
    }
    if (writes_psize_) write_point_size();
    write_distances();
} else if (!compute_) {
    for (uint32_t i = 0; i < p_.color_outputs_; ++i) {
      String o = str();
      add(o, "OUT[");
      add_uint(o, i);
      add(o, "]");
      const String c = temp(color_register(i));
      line("MOV", &o, &c);
    }
    if (p_.writes_depth_) {
      String o = str();
      add(o, "OUT[");
      add_uint(o, p_.color_outputs_);
      add(o, "].z");
      const String d = temp(kDepth, ".xxxx");
      line("MOV", &o, &d);
    }
    if (p_.writes_coverage()) {   // (SV_Coverage in the host's numbering of the samples)
      coverage_written_ = true;
      const String m = temp(kCoverageMask, ".x"), mx = temp(kCoverageMask, ".xxxx"), count = raster_count();
      host_sample_mask(m, mx, count);
      String o = str();
      add(o, "OUT[");
      add_uint(o, coverage_output());
      add(o, "].x");
      line("MOV", &o, &mx);
    }
  }
}

// The host's binding points of the storage the program declares: buffers, u# images and t# views of buffers, each kind numbered from 0 in slot order. False when there are more than the
// host takes.
bool TgsiEmitter::assign_bindings() {
  bindings_.constant_buffers = static_cast<uint16_t>(p_.bound_constant_buffers());
  bindings_.constant_buffer_base = static_cast<uint16_t>(graphics::constant_buffer_slot(p_.stage_, 0));
  for (uint32_t n = 0; n < graphics::kMaxBoundConstantBuffers; ++n) bindings_.constant_rows[n] = static_cast<uint16_t>(p_.bound_constant_rows(n));
  for (int16_t& h : storage_host_) h = -1;
  for (int16_t& h : image_host_) h = -1;
  for (uint32_t slot = 0; slot < graphics::kMaxStorageBuffers; ++slot) {
    if (p_.storage_kind(slot) == D3d9Program::BufferKind::None) continue;
    if (bindings_.storage_count == graphics::kTgsiMaxBuffers) return false;
    storage_host_[slot] = static_cast<int16_t>(bindings_.storage_count);
    bindings_.storage[bindings_.storage_count++] = static_cast<uint16_t>(slot);
  }
  for (uint32_t slot = 0; slot < graphics::kMaxImageSlots; ++slot) {
    if (!p_.image_mask().test(slot)) continue;
    if (slot < graphics::kTexelBufferSlotBase) {
      if (bindings_.image_count == graphics::kTgsiMaxImages) return false;
      image_host_[slot] = static_cast<int16_t>(bindings_.image_count);
      bindings_.images[bindings_.image_count++] = static_cast<uint16_t>(slot);
    } else {
      if (bindings_.texel_count == graphics::kTgsiMaxTexelViews) return false;
      image_host_[slot] = static_cast<int16_t>(bindings_.texel_count);
      bindings_.texels[bindings_.texel_count++] = static_cast<uint16_t>(slot);
    }
  }
  return true;
}

NtStatus TgsiEmitter::run(String* out) {
  vertex_ = p_.stage_ == graphics::ShaderStage::Vertex;
  compute_ = p_.stage_ == graphics::ShaderStage::Compute;
  geometry_ = p_.stage_ == graphics::ShaderStage::Geometry;
  hull_ = p_.stage_ == graphics::ShaderStage::Hull;
  domain_ = p_.stage_ == graphics::ShaderStage::Domain;
  if (!assign_bindings()) [[unlikely]] return status::kNotSupported;   // (more buffers, images or views of buffers than the host binds in a stage)
  for (const Instr& ins : p_.code_.view()) {
    if (ins.dst.type == kAddrTex) addr_used_ = true;
    if (ins.dst.type == kRastOut && ins.dst.slot == kSlotShadingRate) writes_rate_ = true;
    if ((ins.dst.type == kRastOut || ins.dst.type == kTexCrdOut) && ins.dst.slot == kSlotPointSize) writes_psize_ = true;
    for (uint32_t k = 0; k < ins.src_count; ++k) {
      if (ins.src[k].relative) addr_used_ = true;
      if (ins.src[k].type == kSysValue && ins.src[k].number < kSysValueCount) sys_used_[ins.src[k].number] = true;
      if (ins.src[k].type == kInput && ins.src[k].at_vertex && ins.src[k].slot >= 0 && ins.src[k].slot < 16) per_vertex_in_[ins.src[k].slot] = true;
    }
  }
  if (writes_rate_ && (!shading_rates() || !(vertex_ || geometry_))) [[unlikely]] return status::kNotSupported;
  if (writes_psize_ && !(vertex_ || geometry_ || domain_)) [[unlikely]] return status::kNotSupported;

  // A geometry shader's input positions, turned back to Direct3D's clip space (the vertex shader's text flips Y for the host).
  if (geometry_) {
    const float flip[4] = {1.0f, -1.0f, 1.0f, 1.0f};
    const uint32_t vertices = p_.geometry_input_ == graphics::GeometryPrimitive::TriangleAdjacency ? 6 : p_.geometry_input_ == graphics::GeometryPrimitive::LineAdjacency ? 4 : p_.geometry_input_ == graphics::GeometryPrimitive::Triangle ? 3 : p_.geometry_input_ == graphics::GeometryPrimitive::Line ? 2 : 1;
    for (uint32_t v = 0; v < vertices; ++v) {
      const String target = temp(kGsPosition + v), factor = imm_text(flip, ".xyzw");
      String in = str();
      add(in, "IN[");
      add_uint(in, v);
      add(in, "][0]");
      line("MUL", &target, &in, &factor);
    }
  }

  // Prologue: the outputs start at zero, and so does a0.
  const String z = zero();
  if (addr_used_) {
    String target = str();
    add(target, "ADDR[0].x");
    line("ARL", &target, &z);
  }
  // The system values, as the interpreter has them: registers whose x (or all four, for the pixel's position) carries the value, the rest zero. A vertex's numbers are integers;
  // whether a pixel faces the viewer is all ones or zero.
  for (uint32_t k = 0; k < kSysValueCount; ++k) {
    if (!sys_used_[k]) continue;
    const String reg = temp(kSys + k), reg_x = temp(kSys + k, ".x");
    if (k == kSysViewId && views() && !compute_) {   // (SV_ViewID: VIEWINDEX, in every stage)
      String source = str();
      add(source, "SV[");
      add_uint(source, kViewIdSv);
      add(source, "].xxxx");
      line("MOV", &reg, &z);
      line("MOV", &reg_x, &source);
      continue;
    }
    if (k == kSysViewId) continue;   // (read as the immediate 0)
    if ((k == kSysBarycentrics || k == kSysBarycentricsLinear) && barycentrics() && !vertex_ && !compute_ && !geometry_ && !hull_ && !domain_) {
      String source = str();   // (the three weights, w 0)
      add(source, "IN[");
      add_uint(source, 16 + k);
      add(source, "]");
      line("MOV", &reg, &source);
      continue;
    }
    if (compute_) {
      // (the thread's numbers: BLOCK_ID and THREAD_ID of TGSI, and the dispatch number and the number in the group worked out from them)
      const String z0 = zero();
      line("MOV", &reg, &z0);
      const String group = [&] {
        String s = str();
        add(s, "IMM[");
        add_uint(s, imm4_bits(p_.thread_group_[0], p_.thread_group_[1], p_.thread_group_[2], 0));
        add(s, "]");
        return s;
      }();
      if (k == kSysDispatchThreadId) {
        const String xyz = temp(kSys + k, ".xyz");
        String block = str(), thread = str();
        add(block, "SV[0].xyzz"), add(thread, "SV[1].xyzz");   // (three components: the host has uvec3s)
        line("UMAD", &xyz, &block, &group, &thread);
      } else if (k == kSysGroupId || k == kSysGroupThreadId) {
        const String xyz = temp(kSys + k, ".xyz");
        String source = str();
        add(source, k == kSysGroupId ? "SV[0].xyzz" : "SV[1].xyzz");
        line("MOV", &xyz, &source);
      } else if (k == kSysGroupIndex) {
        const String w = temp(kWork, ".x"), area = [&] {
          String s = str();
          add(s, "IMM[");
          add_uint(s, imm4_bits(p_.thread_group_[0] * p_.thread_group_[1], p_.thread_group_[0], 0, 0));
          add(s, "]");
          return s;
        }();
        String tz = str(), ty = str(), tx = str(), area_xy = str(), width = str();
        add(tz, "SV[1].zzzz"), add(ty, "SV[1].yyyy"), add(tx, "SV[1].xxxx");
        add(area_xy, area.view()), add(area_xy, ".xxxx");
        add(width, area.view()), add(width, ".yyyy");
        line("UMUL", &w, &tz, &area_xy);
        const String wx = temp(kWork, ".xxxx");
        line("UMAD", &w, &ty, &width, &wx);
        line("UADD", &reg_x, &wx, &tx);
      }
      continue;
    }
    if (geometry_) {
      // vGSInstanceID: the invocation
      const String z0 = zero();
      line("MOV", &reg, &z0);
      if (k == kSysGsInstanceId || k == kSysPrimitiveId) {   // (vGSInstanceID, vPrim)
        String source = str();
        if (k == kSysGsInstanceId) {
          add(source, "SV[0].xxxx");
        } else {
          add(source, "IN[");
          add_uint(source, varyings_ + 1);
          add(source, "].xxxx");
        }
        line("MOV", &reg_x, &source);
      }
      continue;
    }
    if (hull_ || domain_) {
      // vOutputControlPointID (the invocation) and SV_DomainLocation (the tessellation coordinate), as the interpreter has them
      const String z0 = zero();
      line("MOV", &reg, &z0);
      if (k == kSysOutputControlPointId) {
        String source = str();
        add(source, "SV[0].xxxx");
        line("MOV", &reg_x, &source);
      } else if (k == kSysDomainLocation) {
        const String xyz = temp(kSys + k, ".xyz");
        String source = str();
        add(source, "SV[0].xyzz");
        line("MOV", &xyz, &source);
      }
      continue;
    }
    if (k == kSysPointCoord) {   // (the place in the point: PCOORD's x and y, z and w 0)
      line("MOV", &reg, &z);
      const String xy = temp(kSys + k, ".xy");
      String source = str();
      add(source, "IN[");
      add_uint(source, 16 + k);
      add(source, "].xyxy");
      line("MOV", &xy, &source);
      continue;
    }
    if (k == kSysSampleIndex || k == kSysCoverage) {
      // (SV_SampleIndex and SV_Coverage of a pixel shader: the host's SAMPLEID and SAMPLEMASK, in Direct3D's numbering of the samples)
      line("MOV", &reg, &z);
      String source = str();
      add(source, k == kSysSampleIndex ? "SV[0].xxxx" : "SV[1].xxxx");
      line("MOV", &reg_x, &source);
      const String reg_xxxx = temp(kSys + k, ".xxxx"), count = raster_count();
      if (k == kSysSampleIndex) host_sample_index(reg_x, reg_xxxx, count);
      else host_sample_mask(reg_x, reg_xxxx, count);
      continue;
    }
    String source = str();
    if (vertex_) {
      add(source, k == kSysVertexId ? "SV[0].xxxx" : "SV[1].xxxx");
    } else {
      add(source, "IN[");
      add_uint(source, 16 + k);
      add(source, k == kSysPosition ? "]" : "].xxxx");
    }
    if (k == kSysPosition) {
      line("MOV", &reg, &source);
      if (p_.position_location() == graphics::kAtSample) {
        // (SV_Position at the sample: the pixel's corner and the sample's place in it - a host may give the centre whatever the location, as GL's gl_FragCoord without sample
        // shading by its own qualifier does)
        const String xy = temp(kSys + k, ".xy"), xyxy = temp(kSys + k, ".xyxy");
        String at = str();
        add(at, "SV[2].xyxy");
        line("FLR", &xy, &xyxy);
        line("ADD", &xy, &xyxy, &at);
      }
      continue;
    }
    line("MOV", &reg, &z);
    if (k == kSysFrontFacing) line("FSGE", &reg_x, &source, &z);   // (TGSI's FACE is +1 or -1)
    else line("MOV", &reg_x, &source);
  }
  if (writes_rate_) {
    const String rate = temp(kShadingRate);
    line("MOV", &rate, &z);
  }
  if (writes_psize_) {   // (a point size not written is 0: the pipeline's least, at least 1)
    const String size = temp(kPointSize);
    line("MOV", &size, &z);
  }
  if (vertex_ || geometry_ || hull_ || domain_) {
    const String pos = temp(kPosition);
    line("MOV", &pos, &z);
    for (uint32_t i = 0; i < varyings_; ++i) {
      const String v = temp(kVarying + i);
      line("MOV", &v, &z);
    }
  } else if (!compute_) {
    for (uint32_t i = 0; i < p_.color_outputs_; ++i) {
      const String c = temp(color_register(i));
      line("MOV", &c, &z);
    }
    if (p_.writes_depth_) {
      const String d = temp(kDepth);
      line("MOV", &d, &z);
    }
    if (p_.writes_coverage()) {   // (SV_Coverage starts as every sample)
      const String m = temp(kCoverageMask), all = uimm(~0u);
      line("MOV", &m, &all);
    }
  }

  if (hull_) {
    // The invocation: which output control point this is. The patch constant shadows start at zero.
    for (uint32_t r = 0; r < graphics::kMaxPatchRegisters; ++r) {
      const String reg = temp(kPatchBase + r);
      line("MOV", &reg, &z);
    }
  }
  const D3d9Program::Instruction* code = p_.code_.view().data();
  const uint64_t code_count = p_.code_.count();
  uint64_t first = 0;
  if (hull_) {
    // The control point phase is run by each invocation for its own control point: written out once for each, behind a test of the invocation's number (TGSI cannot index the
    // per-vertex arrays by it in a way every host takes), the shadows starting at zero in each.
    for (uint32_t cp = 0; cp < p_.tess_output_points_ && !oom_ && !unsupported_; ++cp) {
      current_cp_ = cp;
      const String test = temp(kWork3, ".x"), id = [&] { String s = str(); add(s, "SV[0].xxxx"); return s; }(), number = [&] { String s = str(); add(s, "IMM["); add_uint(s, imm4_bits(cp, cp, cp, cp)); add(s, "].xxxx"); return s; }();
      line("USEQ", &test, &id, &number);
      const String cond = temp(kWork3, ".xxxx");
      line("UIF", &cond);
      const String pos = temp(kPosition), id_reg = temp(kSys + kSysOutputControlPointId, ".x");
      line("MOV", &pos, &z);
      for (uint32_t i = 0; i < varyings_; ++i) {
        const String v = temp(kVarying + i);
        line("MOV", &v, &z);
      }
      for (uint32_t i = 0; i < 2; ++i) {
        const String v = temp(kDistanceReg + i);
        line("MOV", &v, &z);
      }
      String as_id = str();
      add(as_id, "SV[0].xxxx");
      line("MOV", &id_reg, &as_id);
      if (p_.hs_pass_through_) {
        // (no control point phase: the input control point of the same number, its position turned to Direct3D's +Y up as every read of one is)
        const float flip[4] = {1.0f, -1.0f, 1.0f, 1.0f};
        const String factor = imm_text(flip, ".xyzw");
        String from = str();
        add(from, "IN[");
        add_uint(from, cp);
        add(from, "][0]");
        line("MUL", &pos, &from, &factor);
        for (uint32_t i = 0; i < varyings_; ++i) {
          const String v = temp(kVarying + i);
          String in = str();
          add(in, "IN[");
          add_uint(in, cp);
          add(in, "][");
          add_uint(in, i + 1);
          add(in, "]");
          line("MOV", &v, &in);
        }
      }
      // (a return in the middle of the phase leaves the loop the phase's code is in, which runs once)
      const bool cp_returns = phase_returns_early(p_.hs_cp_begin_, p_.hs_cp_end_);
      if (cp_returns) line("BGNLOOP");
      phase_in_loop_ = cp_returns;
      phase_loops_ = 0;
      for (uint64_t i = p_.hs_cp_begin_; i < p_.hs_cp_end_ && i < code_count; ++i) {
        instruction(code[i]);
        if (oom_ || unsupported_) break;
      }
      phase_in_loop_ = false;
      if (cp_returns) {
        line("BRK");
        line("ENDLOOP");
      }
      write_control_point_outputs();
      line("ENDIF");
    }
    first = p_.hs_cp_end_;
    // The patch constant phase belongs to the patch, not to the control points: the host runs the shader once for each output control point, and a write to a buffer would happen once for each, so
    // only the first invocation takes it (and writes the factors).
    const String test = temp(kWork3, ".x"), id = [&] { String s = str(); add(s, "SV[0].xxxx"); return s; }(), number = [&] { String s = str(); add(s, "IMM["); add_uint(s, imm4_bits(0, 0, 0, 0)); add(s, "].xxxx"); return s; }();
    line("USEQ", &test, &id, &number);
    const String cond = temp(kWork3, ".xxxx");
    line("UIF", &cond);
  }
  // (a hull shader's fork and join phases: each in a loop that runs once when it returns from its middle - phase_returns_early -, so that the return ends the
  // phase alone and the phases after it still run)
  const bool fork_returns = hull_ && phase_returns_early(p_.hs_fork_begin_, p_.hs_fork_end_), join_returns = hull_ && phase_returns_early(p_.hs_join_begin_, p_.hs_join_end_);
  for (uint64_t i = first; i < code_count && !oom_ && !unsupported_; ++i) {
    if (hull_ && ((fork_returns && i == p_.hs_fork_end_) || (join_returns && i == p_.hs_join_end_))) {
      line("BRK");
      line("ENDLOOP");
      phase_in_loop_ = false;
    }
    if (hull_ && ((fork_returns && i == p_.hs_fork_begin_) || (join_returns && i == p_.hs_join_begin_))) {
      line("BGNLOOP");
      phase_in_loop_ = true;
      phase_loops_ = 0;
    }
    instruction(code[i]);
    if (oom_ || unsupported_) break;
  }
  if (hull_ && phase_in_loop_ && !oom_ && !unsupported_) {      // (the last phase ended with the program)
    line("BRK");
    line("ENDLOOP");
    phase_in_loop_ = false;
  }

  // Epilogue: the shadows to the outputs.
  if (!oom_ && !unsupported_) {
    if (hull_) {
      // The patch constants: the factors out of the registers the shader wrote them to (the patch outputs, as TGSI has them, are the two vectors of factors).
      const String tess_outer = [&] { String s = str(); add(s, "OUT["); add_uint(s, extra()); add(s, "]"); return s; }(), tess_inner = [&] { String s = str(); add(s, "OUT["); add_uint(s, extra() + 1); add(s, "]"); return s; }();
      const bool pow2 = p_.tess_partitioning_ == graphics::TessPartitioning::Pow2;
      // (a power of two: the factor rounded up to the next one, found by comparing it with each of them in turn rather than by a logarithm, which is not exact at the powers)
      auto write_factor = [&](uint32_t output, uint32_t component, uint32_t reg, bool round_up) {
        String target = str();
        add(target, "OUT[");
        add_uint(target, output);
        add(target, "].");
        add(target, StringView(&"xyzw"[component], 1));
        const String source = temp(kPatchBase + reg, ".xxxx");
        if (!round_up) {
          line("MOV", &target, &source);
          return;
        }
        const String r = temp(kWork3, ".x"), rx = temp(kWork3, ".xxxx"), t = temp(kWork2, ".x"), tx = temp(kWork2, ".xxxx");
        const String one = splat(1.0f);
        line("MOV", &r, &one);
        for (uint32_t bit = 1; bit <= 6; ++bit) {
          const String below = splat(static_cast<float>(1u << (bit - 1))), value = splat(static_cast<float>(1u << bit));
          line("SLT", &t, &below, &source);   // 1 if 2^(bit - 1) < factor
          line("MUL", &t, &tx, &value);
          line("MAX", &r, &rx, &tx);
        }
        line("MOV", &target, &rx);
      };
      // (an isoline's line density is always an integer, not a power of two)
      for (uint32_t k = 0; k < 4; ++k)
        if (p_.outer_factor_reg_[k] >= 0) write_factor(extra(), k, static_cast<uint32_t>(p_.outer_factor_reg_[k]), pow2 && !(p_.tess_domain_ == graphics::TessDomain::Isoline && k == 0));
      for (uint32_t k = 0; k < 2; ++k)
        if (p_.inner_factor_reg_[k] >= 0) write_factor(extra() + 1, k, static_cast<uint32_t>(p_.inner_factor_reg_[k]), pow2);
      (void)tess_outer, (void)tess_inner;
      line("ENDIF");
    } else if (geometry_) {
      // (the vertices were written out by the emits)
    } else {
      write_outputs();
    }
    add(body_, "  ");
    add_uint(body_, inst_++);
    add(body_, ": END\n");
  }
  if (oom_) [[unlikely]] return status::kNoMemory;
  if (unsupported_) [[unlikely]] return status::kNotSupported;
  assemble(out);
  if (oom_) [[unlikely]] return status::kNoMemory;
  if (unsupported_ || out->size() > kMaxOutput) [[unlikely]] return status::kNotSupported;
  return status::kSuccess;
}

NtStatus D3d9Program::emit_tgsi(String* out, uint32_t varyings, graphics::TgsiBindings* bindings, bool d3d_sample_order, uint32_t features2) const {
  // (Gallium's TGSI has no residency feedback or per-lookup clamp - virgl reports tiled resources tier 1 -; the Venus device's reader has SPARSE_BEGIN / SPARSE_END)
  if (uses_feedback_ && !(features2 & graphics::kFeature2TileResidency)) [[unlikely]] return status::kNotSupported;
  TgsiEmitter emitter(*this, allocator_, varyings < graphics::kMaxVaryings ? varyings : graphics::kMaxVaryings);
  emitter.set_d3d_sample_order(d3d_sample_order);
  emitter.set_features2(features2);
  const NtStatus s = emitter.run(out);
  if (s == status::kSuccess && bindings) *bindings = emitter.bindings();
  return s;
}

}  // namespace dxgk
