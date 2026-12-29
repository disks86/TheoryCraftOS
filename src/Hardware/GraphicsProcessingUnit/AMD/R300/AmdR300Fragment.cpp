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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Fragment.hpp"

namespace hardware::amd_r300 {

namespace {

constexpr uint32_t kMaxNodes = 4, kAluPerBank = 64, kTexPerBank = 32, kMaxConstants = 32;
// R400 extended mode: the ALU fields grow by 3 bits (512 instructions), the texture fields by 4 (512), register numbers by 1 (64).
constexpr uint32_t kExtendedAlu = 512, kExtendedTex = 512, kExtendedTemps = 64;

// Valid opcodes: RGB 0-5 and 7-10, alpha 0-3 and 5-11 (11.10 operation table).
constexpr bool rgb_op_valid(uint32_t op) { return op <= 10 && op != 6; }
constexpr bool alpha_op_valid(uint32_t op) { return op <= 11 && op != 4; }

bool source_valid(const UsAluSource& s, uint32_t temps) { return s.constant ? s.index < kMaxConstants : s.index < temps; }
uint32_t source_field(const UsAluSource& s) { return (s.index & 31u) | (s.constant ? 1u << 5 : 0u); }
uint32_t high_bit(const UsAluSource& s) { return s.constant ? 0u : (s.index >> 5) & 1u; }

uint32_t inst_word(const UsArg (&arg)[3], uint32_t presub, uint32_t op, uint32_t omod, bool clamp) {
  return (arg[0].select & 31u) | static_cast<uint32_t>(arg[0].mod) << 5 | (arg[1].select & 31u) << 7 |
         static_cast<uint32_t>(arg[1].mod) << 12 | (arg[2].select & 31u) << 14 | static_cast<uint32_t>(arg[2].mod) << 19 |
         presub << 21 | op << 23 | omod << 27 | (clamp ? 1u << 30 : 0u);
}

uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

}  // namespace

const char* fragment_status_name(FragmentStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad instruction", "bad program", "bad indirection", "needs extended mode",
                                           "bad constants", "out of memory"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

uint32_t us_float24(uint32_t ieee) {
  const uint32_t sign = (ieee >> 31) << 23;
  const uint32_t exponent = (ieee >> 23) & 0xFF, fraction = ieee & 0x7FFFFF;
  if (exponent == 0xFF) return fraction ? 0u : sign | 0x7EFFFFu;   // NaN: 0; infinity: the largest value
  // e = exponent - 127 + 63; the 7-bit field holds 1-126 (0 is the encoding of zero, 0x7EFFFF the largest value).
  const int32_t e = static_cast<int32_t>(exponent) - 64;
  if (exponent == 0 || e <= 0) return 0;
  if (e > 126) return sign | 0x7EFFFFu;
  return sign | static_cast<uint32_t>(e) << 16 | fraction >> 7;
}

FragmentStatus encode_us_tex(const UsTexInstruction& tex, bool r400_extension, uint32_t* out) {
  const uint32_t temps = r400_extension ? kExtendedTemps : 32u;
  const bool kill = tex.op == UsTexOp::Kill;
  if (static_cast<uint32_t>(tex.op) > 4 || tex.unit > 15 || tex.source >= temps || tex.dest >= temps) [[unlikely]] {
    return FragmentStatus::BadInstruction;
  }
  // Kill takes unit 0 and destination 0.
  const uint32_t unit = kill ? 0u : tex.unit, dest = kill ? 0u : tex.dest;
  *out = (tex.source & 31u) | (dest & 31u) << 6 | unit << 11 | static_cast<uint32_t>(tex.op) << 15 | ((tex.source >> 5) & 1u) << 19 |
         ((dest >> 5) & 1u) << 20;
  return FragmentStatus::Ok;
}

UsAluInstruction us_alu_nop() {
  UsAluInstruction i;
  for (UsArg& a : i.rgb.arg) a.select = us_rgb_sel::kZero;
  for (UsArg& a : i.alpha.arg) a.select = us_alpha_sel::kZero;
  return i;
}

FragmentStatus encode_us_alu(const UsAluInstruction& alu, bool extended, UsAluWords* out) {
  const uint32_t temps = extended ? kExtendedTemps : 32u;
  const UsRgbHalf& c = alu.rgb;
  const UsAlphaHalf& a = alu.alpha;
  bool ok = rgb_op_valid(static_cast<uint32_t>(c.op)) && alpha_op_valid(static_cast<uint32_t>(a.op));
  ok &= c.dest < temps && a.dest < temps && c.write_mask <= 7 && c.output_mask <= 7 && c.target <= 3 && a.target <= 3;
  ok &= static_cast<uint32_t>(c.presub) <= 3 && static_cast<uint32_t>(a.presub) <= 3;
  // Output modifier 7 ("disable") exists only on R500.
  ok &= static_cast<uint32_t>(c.omod) <= 6 && static_cast<uint32_t>(a.omod) <= 6;
  for (uint32_t k = 0; k < 3; ++k) {
    ok &= source_valid(c.src[k], temps) && source_valid(a.src[k], temps);
    ok &= c.arg[k].select <= 31 && a.arg[k].select <= 18;
    ok &= static_cast<uint32_t>(c.arg[k].mod) <= 3 && static_cast<uint32_t>(a.arg[k].mod) <= 3;
  }
  // The alpha half of an RGB dot product must be the 4-component dot product.
  const bool rgb_dot = c.op == UsRgbOp::Dp3 || c.op == UsRgbOp::Dp4;
  ok &= !rgb_dot || a.op == UsAlphaOp::Dp;
  if (!ok) [[unlikely]] return FragmentStatus::BadInstruction;

  out->rgb_addr = source_field(c.src[0]) | source_field(c.src[1]) << 6 | source_field(c.src[2]) << 12 | (c.dest & 31u) << 18 |
                  static_cast<uint32_t>(c.write_mask) << 23 | static_cast<uint32_t>(c.output_mask) << 26 |
                  static_cast<uint32_t>(c.target) << 29;
  out->alpha_addr = source_field(a.src[0]) | source_field(a.src[1]) << 6 | source_field(a.src[2]) << 12 | (a.dest & 31u) << 18 |
                    (a.write ? 1u << 23 : 0u) | (a.output ? 1u << 24 : 0u) | static_cast<uint32_t>(a.target) << 25 |
                    (a.depth ? 1u << 27 : 0u);
  out->rgb_inst = inst_word(c.arg, static_cast<uint32_t>(c.presub), static_cast<uint32_t>(c.op), static_cast<uint32_t>(c.omod),
                            c.clamp) | (alu.nop_after ? 1u << 31 : 0u);
  out->alpha_inst = inst_word(a.arg, static_cast<uint32_t>(a.presub), static_cast<uint32_t>(a.op), static_cast<uint32_t>(a.omod),
                              a.clamp);
  out->ext_addr = high_bit(c.src[0]) | high_bit(c.src[1]) << 1 | high_bit(c.src[2]) << 2 | ((c.dest >> 5) & 1u) << 3 |
                  high_bit(a.src[0]) << 4 | high_bit(a.src[1]) << 5 | high_bit(a.src[2]) << 6 | ((a.dest >> 5) & 1u) << 7;
  return FragmentStatus::Ok;
}

bool us_rgb_selector(uint32_t src, UsComponent x, UsComponent y, UsComponent z, uint8_t* out) {
  using C = UsComponent;
  // The constants, from any source.
  if (x == y && y == z && (x == C::Zero || x == C::One || x == C::Half)) {
    *out = static_cast<uint8_t>(x == C::Zero ? us_rgb_sel::kZero : x == C::One ? us_rgb_sel::kOne : us_rgb_sel::kHalf);
    return true;
  }
  if (src > 3) [[unlikely]] return false;
  const bool splat = x == y && y == z && static_cast<uint32_t>(x) <= 3;
  if (src == 3) {   // srcp: RGB and the four splats only
    if (x == C::R && y == C::G && z == C::B) return *out = us_rgb_sel::kSrcpRgb, true;
    if (!splat) return false;
    *out = static_cast<uint8_t>(us_rgb_sel::kSrcpRrr + static_cast<uint32_t>(x));
    return true;
  }
  if (x == C::R && y == C::G && z == C::B) return *out = static_cast<uint8_t>(4 * src), true;
  if (splat) {
    *out = static_cast<uint8_t>(x == C::A ? 12 + src : 4 * src + 1 + static_cast<uint32_t>(x));
    return true;
  }
  if (x == C::G && y == C::B && z == C::R) return *out = static_cast<uint8_t>(23 + src), true;
  if (x == C::B && y == C::R && z == C::G) return *out = static_cast<uint8_t>(26 + src), true;
  if (x == C::A && y == C::B && z == C::G) return *out = static_cast<uint8_t>(29 + src), true;
  return false;
}

bool us_alpha_selector(uint32_t src, UsComponent c, uint8_t* out) {
  if (c == UsComponent::Zero || c == UsComponent::One || c == UsComponent::Half) {
    *out = static_cast<uint8_t>(16 + static_cast<uint32_t>(c) - static_cast<uint32_t>(UsComponent::Zero));
    return true;
  }
  if (src > 3) [[unlikely]] return false;
  const uint32_t comp = static_cast<uint32_t>(c);
  if (src == 3) return *out = static_cast<uint8_t>(12 + comp), true;   // srcp R, G, B, A
  *out = static_cast<uint8_t>(comp == 3 ? 9 + src : 3 * src + comp);
  return true;
}

uint32_t us_swizzle_moves(UsComponent x, UsComponent y, UsComponent z, UsSwizzleMove moves[3]) {
  // Splat selectors of source 0: R, G, B, A, 0.0, 1.0, 0.5.
  static constexpr uint8_t kSplat[7] = {1, 2, 3, 12, us_rgb_sel::kZero, us_rgb_sel::kOne, us_rgb_sel::kHalf};
  const UsComponent wanted[3] = {x, y, z};
  uint32_t count = 0;
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t value = static_cast<uint32_t>(wanted[k]);
    const uint8_t select = kSplat[value < 7 ? value : 4];
    uint32_t m = 0;
    while (m < count && moves[m].select != select) ++m;
    if (m == count) moves[count++] = UsSwizzleMove{select, 0};
    moves[m].write_mask = static_cast<uint8_t>(moves[m].write_mask | 1u << k);
  }
  return count;
}

FragmentStatus build_us_program(const AmdR300Chip& chip, const UsProgramDesc& desc, UsProgram* out) {
  const uint64_t node_count = desc.nodes.size();
  if (node_count == 0 || node_count > kMaxNodes) [[unlikely]] return FragmentStatus::BadProgram;
  out->alu.clear();
  out->tex.clear();
  out->r400 = chip.r400_class_pixels();
  out->writes_depth = out->writes_color = out->kills = false;

  // Nodes cover the lists in order; only the first may have no texture instruction.
  uint32_t tex_next = 0, alu_next = 0, alu_total = 0;
  for (uint64_t n = 0; n < node_count; ++n) {
    const UsNode& node = desc.nodes[n];
    if (node.tex_first != tex_next || node.alu_first != alu_next || (n > 0 && node.tex_count == 0)) [[unlikely]] {
      return FragmentStatus::BadProgram;
    }
    tex_next += node.tex_count, alu_next += node.alu_count;
    if (tex_next > desc.tex.size() || alu_next > desc.alu.size()) [[unlikely]] return FragmentStatus::BadProgram;
    alu_total += node.alu_count ? node.alu_count : 1u;
  }
  if (tex_next != desc.tex.size() || alu_next != desc.alu.size()) [[unlikely]] return FragmentStatus::BadProgram;
  const uint32_t tex_total = tex_next;

  // The highest temporary used anywhere.
  uint32_t highest = desc.highest_temporary;
  for (const UsTexInstruction& t : desc.tex) {
    highest = t.source > highest ? t.source : highest;
    highest = t.dest > highest ? t.dest : highest;
  }
  for (const UsAluInstruction& a : desc.alu) {
    for (uint32_t k = 0; k < 3; ++k) {
      highest = !a.rgb.src[k].constant && a.rgb.src[k].index > highest ? a.rgb.src[k].index : highest;
      highest = !a.alpha.src[k].constant && a.alpha.src[k].index > highest ? a.alpha.src[k].index : highest;
    }
    highest = a.rgb.dest > highest ? a.rgb.dest : highest;
    highest = a.alpha.dest > highest ? a.alpha.dest : highest;
  }
  const bool extended = alu_total > kAluPerBank || tex_total > kTexPerBank || highest > 31;
  if (extended && !out->r400) [[unlikely]] return FragmentStatus::NeedsExtendedMode;
  if (alu_total > kExtendedAlu || tex_total > kExtendedTex || highest >= kExtendedTemps) [[unlikely]] return FragmentStatus::BadProgram;
  out->extended = extended;

  const uint32_t first_register = kMaxNodes - static_cast<uint32_t>(node_count);
  for (uint32_t r = 0; r < kMaxNodes; ++r) out->code_addr[r] = 0;
  uint32_t code_ext = 0;
  uint32_t alu_at = 0;
  for (uint64_t n = 0; n < node_count; ++n) {
    const UsNode& node = desc.nodes[n];
    // Texture instructions: no coordinates from a texture result of the same node (each indirection starts a node).
    for (uint32_t k = 0; k < node.tex_count; ++k) {
      const UsTexInstruction& t = desc.tex[node.tex_first + k];
      for (uint32_t j = 0; j < k; ++j) {
        const UsTexInstruction& earlier = desc.tex[node.tex_first + j];
        if (earlier.op != UsTexOp::Kill && earlier.dest == t.source) [[unlikely]] return FragmentStatus::BadIndirection;
      }
      uint32_t word = 0;
      const FragmentStatus status = encode_us_tex(t, out->r400, &word);
      if (status != FragmentStatus::Ok) [[unlikely]] return status;
      if (!out->tex.push_back(word)) [[unlikely]] return FragmentStatus::NoMemory;
      out->kills |= t.op == UsTexOp::Kill;
    }
    bool node_color = false, node_depth = false;
    const uint32_t count = node.alu_count ? node.alu_count : 1u;
    for (uint32_t k = 0; k < count; ++k) {
      const UsAluInstruction alu = node.alu_count ? desc.alu[node.alu_first + k] : us_alu_nop();
      UsAluWords words;
      const FragmentStatus status = encode_us_alu(alu, extended, &words);
      if (status != FragmentStatus::Ok) [[unlikely]] return status;
      if (!out->alu.push_back(words)) [[unlikely]] return FragmentStatus::NoMemory;
      node_color |= alu.rgb.output_mask != 0 || alu.alpha.output;
      node_depth |= alu.alpha.depth;
    }
    out->writes_color |= node_color;
    out->writes_depth |= node_depth;
    const uint32_t reg = first_register + static_cast<uint32_t>(n);
    const uint32_t tex_first = node.tex_count ? node.tex_first : 0u, tex_size = node.tex_count ? node.tex_count - 1 : 0u;
    out->code_addr[reg] = (alu_at & 63u) | ((count - 1) & 63u) << 6 | (tex_first & 31u) << 12 | (tex_size & 31u) << 17 |
                          (node_color ? 1u << 22 : 0u) | (node_depth ? 1u << 23 : 0u) | ((tex_first >> 5) & 15u) << 24 |
                          ((tex_size >> 5) & 15u) << 28;
    code_ext |= ((alu_at >> 6) & 7u) << (6 + 6 * reg) | (((count - 1) >> 6) & 7u) << (9 + 6 * reg);
    alu_at += count;
  }
  const uint32_t last_alu = alu_total - 1, last_tex = tex_total ? tex_total - 1 : 0u;
  out->config = static_cast<uint32_t>(node_count - 1) | (desc.nodes[0].tex_count ? 1u << 3 : 0u);
  out->pixsize = highest;
  out->code_offset = 0u | (last_alu & 63u) << 6 | 0u << 13 | (last_tex & 31u) << 18 | ((last_tex >> 5) & 15u) << 28;
  out->code_ext = extended ? (code_ext | ((last_alu >> 6) & 7u) << 3) : 0u;
  // Depth written by the shader: FG_DEPTH_SRC = 1 and a 24-bit W from the shader; otherwise depth from the rasterizer, W zero.
  out->fg_depth_src = out->writes_depth ? 1u : 0u;
  out->w_fmt = out->writes_depth ? 1u : 0u;
  return FragmentStatus::Ok;
}

void append_us_program(AmdR300CommandWriter& writer, const UsProgram& program) {
  const uint32_t alu_total = static_cast<uint32_t>(program.alu.count()), tex_total = static_cast<uint32_t>(program.tex.count());
  if (alu_total == 0) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.reg(us_reg::kConfig, program.config);
  writer.reg(us_reg::kPixsize, program.pixsize);
  writer.reg(us_reg::kCodeOffset, program.code_offset);
  if (program.r400) writer.reg(us_reg::kCodeExt, program.code_ext);
  writer.regs(us_reg::kCodeAddr0, ArrayView<const uint32_t>(program.code_addr, 4));
  const uint32_t banks = program.extended ? (ceil_div(alu_total, kAluPerBank) > ceil_div(tex_total, kTexPerBank)
                                                 ? ceil_div(alu_total, kAluPerBank) : ceil_div(tex_total, kTexPerBank))
                                          : 1u;
  const uint32_t enable = program.extended ? 1u << 4 : 0u;
  for (uint32_t bank = 0; bank < banks; ++bank) {
    if (program.r400) writer.reg(us_reg::kCodeBank, bank | enable);
    const uint32_t a0 = bank * kAluPerBank, a1 = a0 + kAluPerBank < alu_total ? a0 + kAluPerBank : alu_total;
    if (a0 < a1) {
      const uint32_t n = a1 - a0;
      writer.word(packet::type0(us_reg::kAluRgbInst0, n));
      for (uint32_t i = a0; i < a1; ++i) writer.word(program.alu[i].rgb_inst);
      writer.word(packet::type0(us_reg::kAluRgbAddr0, n));
      for (uint32_t i = a0; i < a1; ++i) writer.word(program.alu[i].rgb_addr);
      writer.word(packet::type0(us_reg::kAluAlphaInst0, n));
      for (uint32_t i = a0; i < a1; ++i) writer.word(program.alu[i].alpha_inst);
      writer.word(packet::type0(us_reg::kAluAlphaAddr0, n));
      for (uint32_t i = a0; i < a1; ++i) writer.word(program.alu[i].alpha_addr);
      if (program.extended) {
        writer.word(packet::type0(us_reg::kAluExtAddr0, n));
        for (uint32_t i = a0; i < a1; ++i) writer.word(program.alu[i].ext_addr);
      }
    }
    const uint32_t t0 = bank * kTexPerBank, t1 = t0 + kTexPerBank < tex_total ? t0 + kTexPerBank : tex_total;
    if (t0 < t1) {
      writer.word(packet::type0(us_reg::kTexInst0, t1 - t0));
      for (uint32_t i = t0; i < t1; ++i) writer.word(program.tex[i]);
    }
  }
  // Back to bank 0 (keeping the enable bit) after an extended upload.
  if (program.extended) writer.reg(us_reg::kCodeBank, enable);
  writer.reg(us_reg::kWFmt, program.w_fmt);
  writer.reg(us_reg::kFgDepthSrc, program.fg_depth_src);
}

FragmentStatus append_us_constants(AmdR300CommandWriter& writer, uint32_t first, ArrayView<const uint32_t> values) {
  const uint64_t words = values.size();
  if (words == 0 || (words & 3) != 0 || first >= kMaxConstants || words / 4 > kMaxConstants - first) [[unlikely]] {
    return FragmentStatus::BadConstants;
  }
  writer.word(packet::type0(us_reg::kConstant0 + 16 * first, static_cast<uint32_t>(words)));
  for (uint32_t v : values) writer.word(us_float24(v));
  return writer.ok() ? FragmentStatus::Ok : FragmentStatus::NoMemory;
}

}  // namespace hardware::amd_r300
