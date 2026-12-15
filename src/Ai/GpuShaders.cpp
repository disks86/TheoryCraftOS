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

#include "Ai/GpuShaders.hpp"
#include "Ai/IqBlocks.hpp"

namespace ai {

namespace {

constexpr bool is_word_char(char c) { return (static_cast<uint32_t>((c | 32) - 'a') < 26) | (static_cast<uint32_t>(c - '0') < 10) | (c == '_'); }

// TGSI from a shorthand: statements separated by ';', each an opcode and its operands. An operand is
//   name.xyzw      a temporary register (made when first named), or one of thread (the thread's number in its group), block (the group's number), c0 .. c9 (the
//                  constants), b0 .. b3 (the buffers), shared (the group's memory)
//   #12  #(0,8,16,24)    an unsigned constant in all four components, or four of them (a float: the number its bits are, see `real`)
// with a '-' before it to negate it.
class ShaderText {
 public:
  explicit ShaderText(allocators::IAllocator& allocator) : body_(allocator), immediates_(allocator) {}

  void code(StringView text) {
    while (!text.empty()) {
      uint64_t end = 0;
      while (end < text.size() && text[end] != ';') ++end;
      statement(text.first(end));
      text = text.without_prefix(end < text.size() ? end + 1 : end);
    }
  }
  // The same with $0, $1, $2 replaced.
  void code(StringView text, StringView a, StringView b = StringView(), StringView c = StringView()) {
    String filled(body_.allocator());
    const StringView values[] = {a, b, c};
    for (uint64_t i = 0; i < text.size(); ++i) {
      const bool mark = text[i] == '$' && i + 1 < text.size() && static_cast<uint32_t>(text[i + 1] - '0') < 3;
      ok_ &= mark ? filled.append(values[text[i + 1] - '0']) : filled.push_back(text[i]);
      i += mark;
    }
    code(filled);
  }

  allocators::IAllocator& allocator() const { return body_.allocator(); }
  void fail() { ok_ = false; }

  bool finish(const GpuShaderInfo& info, String* out) {
    out->clear();
    bool ok = ok_ && out->append("COMP\nPROPERTY CS_FIXED_BLOCK_WIDTH ") && out->append_uint(info.group) &&
              out->append("\nPROPERTY CS_FIXED_BLOCK_HEIGHT 1\nPROPERTY CS_FIXED_BLOCK_DEPTH 1\nDCL SV[0], THREAD_ID\nDCL SV[1], BLOCK_ID\nDCL CONST[0..") && out->append_uint(info.constant_rows - 1) &&
              out->append("]\nDCL TEMP[0..") && out->append_uint(names_ ? names_ - 1 : 0) && out->append("]\n");
    for (uint32_t b = 0; ok && b < info.buffers; ++b) ok = out->append("DCL BUFFER[") && out->append_uint(b) && out->append("]\n");
    if (ok && info.shared_bytes) ok = out->append("DCL MEMORY[0], SHARED\n");
    ok = ok && out->append(immediates_) && out->append(body_) && number(lines_, out) && out->append(": END\n");
    return ok;
  }

 private:
  static constexpr uint32_t kMaxNames = 40, kMaxImmediates = 160;

  static bool number(uint64_t n, String* out) { return out->append_uint(n); }

  static StringView trimmed(StringView s) {
    while (!s.empty() && (s[0] == ' ' || s[0] == '\n')) s = s.without_prefix(1);
    while (!s.empty() && (s[s.size() - 1] == ' ' || s[s.size() - 1] == '\n')) s = s.first(s.size() - 1);
    return s;
  }

  void statement(StringView s) {
    s = trimmed(s);
    if (s.empty()) return;
    uint64_t op = 0;
    while (op < s.size() && is_word_char(s[op])) ++op;
    const StringView name = s.first(op);
    ok_ &= number(lines_++, &body_) && body_.append(": ") && body_.append(name);
    const bool no_result = name == "UIF" || name == "MEMBAR";
    s = trimmed(s.without_prefix(op));
    for (uint32_t i = 0; !s.empty(); ++i) {
      uint64_t end = 0;
      for (uint32_t depth = 0; end < s.size() && (depth || s[end] != ','); ++end) depth += (s[end] == '(') - (s[end] == ')');
      ok_ &= body_.append(i ? ", " : " ");
      operand(trimmed(s.first(end)), i == 0 && !no_result);
      s = trimmed(s.without_prefix(end < s.size() ? end + 1 : end));
    }
    ok_ &= body_.push_back('\n');
  }

  void operand(StringView s, bool result) {
    if (!s.empty() && s[0] == '-') {
      ok_ &= body_.push_back('-');
      s = s.without_prefix(1);
    }
    if (!s.empty() && s[0] == '#') return immediate(s.without_prefix(1));
    uint64_t dot = 0;
    while (dot < s.size() && s[dot] != '.') ++dot;
    const StringView name = s.first(dot), lanes = dot < s.size() ? s.without_prefix(dot + 1) : StringView();
    const bool digit = name.size() == 2 && static_cast<uint32_t>(name[1] - '0') < 10;
    if (name == "thread") ok_ &= body_.append("SV[0]");
    else if (name == "block") ok_ &= body_.append("SV[1]");
    else if (name == "shared") ok_ &= body_.append("MEMORY[0]");
    else if (digit && name[0] == 'c') ok_ &= body_.append("CONST[") && body_.push_back(name[1]) && body_.push_back(']');
    else if (digit && name[0] == 'b') ok_ &= body_.append("BUFFER[") && body_.push_back(name[1]) && body_.push_back(']');
    else ok_ &= body_.append("TEMP[") && number(temporary(name), &body_) && body_.push_back(']');
    if (lanes.empty()) return;
    ok_ &= body_.push_back('.');
    for (uint64_t i = 0; i < (result ? lanes.size() : 4); ++i) ok_ &= body_.push_back(lanes[i < lanes.size() ? i : lanes.size() - 1]);
  }

  uint32_t temporary(StringView name) {
    for (uint32_t i = 0; i < names_; ++i)
      if (name_[i] == name) return i;
    if (names_ == kMaxNames || name.size() >= sizeof(letters_[0])) [[unlikely]] {
      ok_ = false;
      return 0;
    }
    for (uint64_t i = 0; i < name.size(); ++i) letters_[names_][i] = name[i];
    name_[names_] = StringView(letters_[names_], name.size());
    return names_++;
  }

  void immediate(StringView s) {
    uint32_t values[4] = {}, count = 0;
    bool inside = false;
    for (const char c : s) {
      const bool digit = static_cast<uint32_t>(c - '0') < 10;
      if (digit && count < 4) values[count] = values[count] * 10 + static_cast<uint32_t>(c - '0');
      count += inside && !digit && (c == ',' || c == ')');
      inside |= digit;
    }
    if (count == 0)
      for (uint32_t i = 1; i < 4; ++i) values[i] = values[0];
    uint32_t at = 0;
    const auto same = [&](uint32_t i) { return kept_[i][0] == values[0] && kept_[i][1] == values[1] && kept_[i][2] == values[2] && kept_[i][3] == values[3]; };
    while (at < kept_count_ && !same(at)) ++at;
    if (at == kept_count_) {
      if (at == kMaxImmediates) [[unlikely]] {
        ok_ = false;
        return;
      }
      for (uint32_t i = 0; i < 4; ++i) kept_[at][i] = values[i];
      ++kept_count_;
      ok_ &= immediates_.append("IMM[") && number(at, &immediates_) && immediates_.append("] UINT32 {");
      for (uint32_t i = 0; i < 4; ++i) ok_ &= (i == 0 || immediates_.append(", ")) && number(values[i], &immediates_);
      ok_ &= immediates_.append("}\n");
    }
    ok_ &= body_.append("IMM[") && number(at, &body_) && body_.append("].xyzw");
  }

  String body_, immediates_;
  StringView name_[kMaxNames];
  char letters_[kMaxNames][12] = {};
  uint32_t kept_[kMaxImmediates][4] = {};
  uint32_t names_ = 0, kept_count_ = 0, lines_ = 0;
  bool ok_ = true;
};

// A number as decimal digits, for ShaderText::code()'s $ marks; a float as the number its bits are, behind a '#'.
class Digits {
 public:
  explicit Digits(uint32_t n) {
    do text_[--at_] = static_cast<char>('0' + n % 10), n /= 10;
    while (n);
  }
  operator StringView() const { return StringView(text_ + at_, sizeof(text_) - at_); }

 private:
  char text_[10] = {};
  uint32_t at_ = 10;
};
inline Digits real(float f) { return Digits(__builtin_bit_cast(uint32_t, f)); }

// --- Halves -----------------------------------------------------------------

// The four halves in the low 16 bits of `bits` (what is above is ignored) as floats in `to`. Those below the normal range come out exactly too: with one more
// step of the exponent as a normal number, less that step's value.
void halves(ShaderText& w, StringView to, StringView bits) {
  w.code("AND hs, $1, #32768; SHL hs, hs, #16; AND ht, $1, #32767; SHL ht, ht, #13; USLT hz, ht, #8388608; AND hy, hz, #8388608; UADD ht, ht, #939524096; UADD ht, ht, hy;"
         "AND hy, hz, #$2; ADD ht, ht, -hy; OR $0, ht, hs;",
         to, bits, real(0x1p-14f));
}

// Floats as halves, rounded to the nearest (to the even one on a tie); beyond the range, the greatest half.
void to_halves(ShaderText& w, StringView to, StringView from) {
  w.code("AND hs, $1, #2147483648; USHR hs, hs, #16; AND ht, $1, #2147483647; UMIN ht, ht, #1199562752; USHR hz, ht, #13; AND hz, hz, #1; UADD hz, hz, ht; UADD hz, hz, #3355447295;"
         "USHR hz, hz, #13;",
         to, from);
  w.code("ADD hy, ht, #$1; UADD hy, hy, #$2; USLT ht, ht, #$0;", real(0x1p-14f), real(0.5f), Digits(0u - __builtin_bit_cast(uint32_t, 0.5f)));
  w.code("UCMP $0, ht, hy, hz; OR $0, $0, hs;", to);
}

// --- Multiplying by weights -------------------------------------------------

StringView lane(uint32_t i) { return StringView(&"xyzw"[i & 3], 1); }
// The register `kind` number i: h0 .. h3, l0 .. l3, o0 .. o3, s0 .. s3.
StringView numbered(char kind, uint32_t i) {
  static constexpr char kNames[4][4][3] = {{"h0", "h1", "h2", "h3"}, {"l0", "l1", "l2", "l3"}, {"o0", "o1", "o2", "o3"}, {"s0", "s1", "s2", "s3"}};
  const uint32_t row = kind == 'h' ? 0 : kind == 'l' ? 1 : kind == 'o' ? 2 : 3;
  return StringView(kNames[row][i & 3], 2);
}

// The thread's place: one row of the weights (along x) by one input, or kTokensTogether of them (along y).
//   c0: the weights, bytes of a row, x, y (byte offsets)     c1: columns, rows, the first input
// What is summed, with a component for each input: `out` the results; `acc` the products of the weights that share a scale, `sum` their inputs.
class MultiplyWriter {
 public:
  MultiplyWriter(ShaderText& w, uint32_t tokens) : w_(w), tokens_(tokens) {}

  void write(TensorType type) {
    w_.code("UMAD row.x, block.x, #64, thread.x; USLT t.x, row.x, c1.y; UIF t.x; UMAD p.x, row.x, c0.y, c0.x; UMAD tok, block.y, #$0, #(0,1,2,3); UADD tok, tok, c1.z; SHL t.x, c1.x, #2;"
            "UMAD xa, tok, t.x, c0.z; MOV out, #0; MOV n.x, #0; BGNLOOP; USGE t.x, n.x, c1.x; UIF t.x; BRK; ENDIF;",
            Digits(tokens_));
    switch (type) {
      case TensorType::F32: floats(); break;
      case TensorType::F16:
      case TensorType::BF16: short_floats(type == TensorType::BF16); break;
      case TensorType::Q8_0: bytes_32(); break;
      case TensorType::Q4_K:
      case TensorType::Q5_K: k_4_5(type == TensorType::Q5_K); break;
      case TensorType::Q2_K:
      case TensorType::Q3_K: k_2_3(type == TensorType::Q3_K); break;
      case TensorType::Q6_K: k_6(); break;
      case TensorType::IQ4_XS: iq4_xs(); break;
      default:
        if (is_iq_type(type)) iq(type);
        else nibbles_32(type);
        break;
    }
    const TensorTypeInfo& info = tensor_type_info(type);
    if (!is_float_type(type)) w_.code("UADD n.x, n.x, #$0; UADD p.x, p.x, #$1; UADD xa, xa, #$2;", Digits(info.block_weights), Digits(info.block_bytes), Digits(info.block_weights * 4));
    w_.code("ENDLOOP; UMAD ya, tok, c1.y, row.x; SHL ya, ya, #2; UADD ya, ya, c0.w;");
    for (uint32_t t = 0; t < tokens_; ++t) w_.code("STORE b2.x, ya.$0, out.$0;", lane(t));
    w_.code("ENDIF;");
  }

 private:
  // Four weights `q` (floats) times the inputs from number `at` of the block on, added to `to`; with `sums` the inputs alone to `sum`.
  void four(uint32_t at, StringView to, bool sums) {
    w_.code("UADD xd, xa, #$0;", Digits(at * 4));
    for (uint32_t t = 0; t < tokens_; ++t) {
      w_.code("LOAD x, b1, xd.$0; DP4 d.$0, q, x;", lane(t));
      if (sums) w_.code("DP4 e.$0, x, #$1;", lane(t), real(1));
    }
    w_.code(sums ? "ADD $0, $0, d; ADD sum, sum, e;" : "ADD $0, $0, d;", to);
  }
  void begin_group(bool sums) { w_.code(sums ? "MOV acc, #0; MOV sum, #0;" : "MOV acc, #0;"); }
  // out += acc * scale.c (+ sum * offset.c)
  void end_group(StringView scale, uint32_t c, StringView offset = StringView()) {
    w_.code("MAD out, acc, $0.$1, out;", scale, lane(c));
    if (!offset.empty()) w_.code("MAD out, sum, $0.$1, out;", offset, lane(c));
  }

  // The 16 bytes of the block from `at` on. Not `aligned`: their address may be between two words (it is even).
  void load_16(StringView to, uint32_t at, bool aligned) {
    if (aligned) return w_.code("UADD a.x, p.x, #$1; LOAD $0, b0, a.x;", to, Digits(at));
    w_.code("UADD a.x, p.x, #$1; AND a.y, a.x, #2; SHL a.y, a.y, #3; AND a.x, a.x, #4294967292; UADD a.z, a.x, #16; LOAD $0, b0, a.x; LOAD nx.x, b0, a.z; MOV nx.w, nx.x; MOV nx.xyz, $0.yzww;", to,
            Digits(at));
    w_.code("SHL nx, nx, #16; USNE a.w, a.y, #0; AND nx, nx, a.w; USHR $0, $0, a.y; OR $0, $0, nx;", to);
  }
  // The four bytes from `at` on, to to.x.
  void load_4(StringView to, uint32_t at, bool aligned) {
    if (aligned) return w_.code("UADD a.x, p.x, #$1; LOAD $0.x, b0, a.x;", to, Digits(at));
    w_.code("UADD a.x, p.x, #$1; AND a.y, a.x, #2; SHL a.y, a.y, #3; AND a.x, a.x, #4294967292; LOAD v.xy, b0, a.x; SHL v.y, v.y, #16; USNE a.w, a.y, #0; AND v.y, v.y, a.w;"
            "USHR v.x, v.x, a.y; OR $0.x, v.x, v.y;",
            to, Digits(at));
  }
  // to = four numbers of `bits` bits of component c of `from`, from the bits `shifts` on; take_bytes: one in each of its bytes, from bit `shift` of it on.
  void take_bits(StringView to, StringView from, uint32_t c, const uint32_t (&shifts)[4], uint32_t bits) {
    String list(w_.allocator());
    bool ok = list.push_back('(');
    for (uint32_t i = 0; i < 4; ++i) ok = ok && list.append_uint(shifts[i]) && list.push_back(i < 3 ? ',' : ')');
    if (!ok) [[unlikely]] return w_.fail();
    String source(w_.allocator());
    if (!source.append(from) || !source.push_back('.') || !source.append(lane(c))) [[unlikely]] return w_.fail();
    w_.code("USHR $0, $1, #$2;", to, source, list);
    w_.code("AND $0, $0, #$1;", to, Digits((1u << bits) - 1));
  }
  void take_bytes(StringView to, StringView from, uint32_t c, uint32_t shift, uint32_t bits) { take_bits(to, from, c, {shift, shift + 8, shift + 16, shift + 24}, bits); }

  void floats() {
    w_.code("LOAD q, b0, p.x;");
    four(0, "out", false);
    w_.code("UADD n.x, n.x, #4; UADD p.x, p.x, #16; UADD xa, xa, #16;");
  }
  void short_floats(bool brain) {
    w_.code("LOAD v, b0, p.x;");
    for (uint32_t half = 0; half < 2; ++half) {
      w_.code(half ? "USHR q, v.zzww, #(0,16,0,16);" : "USHR q, v.xxyy, #(0,16,0,16);");
      if (brain) w_.code("SHL q, q, #16;");
      else halves(w_, "q", "q");
      four(half * 4, "out", false);
    }
    w_.code("UADD n.x, n.x, #8; UADD p.x, p.x, #16; UADD xa, xa, #32;");
  }

  void bytes_32() {      // scale, q[32]
    load_4("r", 0, false);
    halves(w_, "s0", "r.x");
    begin_group(false);
    for (uint32_t i = 0; i < 8; ++i) {
      if (i % 4 == 0) load_16("l0", 2 + i * 4, false);
      w_.code("SHL q, l0.$0, #(24,16,8,0); ISHR q, q, #24; I2F q, q;", lane(i));
      four(i * 4, "acc", false);
    }
    end_group("s0", 0);
  }

  // The steps of the IQ4 types (kIq4Steps) by the numbers in q, as floats.
  void look_up_steps() {
    uint32_t words[4] = {};
    for (uint32_t i = 0; i < 16; ++i) words[i / 4] |= static_cast<uint32_t>(static_cast<uint8_t>(kIq4Steps[i])) << (i % 4 * 8);
    w_.code("AND v, q, #4; UCMP nx, v, #$1, #$0;", Digits(words[0]), Digits(words[1]));
    w_.code("UCMP v, v, #$1, #$0; AND d, q, #8; UCMP nx, d, v, nx; AND q, q, #3; SHL q, q, #3; USHR q, nx, q; SHL q, q, #24; ISHR q, q, #24; I2F q, q;", Digits(words[2]), Digits(words[3]));
  }

  void nibbles_32(TensorType type) {      // scale, (offset,) (high bits[4],) q[16]
    const bool five = type == TensorType::Q5_0 || type == TensorType::Q5_1, sums = type == TensorType::Q4_1 || type == TensorType::Q5_1, steps = type == TensorType::IQ4_NL;
    load_4("r", 0, sums);
    w_.code("USHR r.y, r.x, #16;");
    halves(w_, "s0", "r");
    if (five) load_4("h0", sums ? 4 : 2, sums);
    load_16("l0", (five ? 4 : 0) + (sums ? 4 : 2), sums);
    begin_group(sums);
    for (uint32_t i = 0; i < 8; ++i) {
      take_bytes("q", "l0", i, i / 4 * 4, 4);
      if (five) {
        take_bits("v", "h0", 0, {i * 4, i * 4 + 1, i * 4 + 2, i * 4 + 3}, 1);
        w_.code("SHL v, v, #4; OR q, q, v;");
      }
      if (steps) look_up_steps();
      else w_.code("U2F q, q;");
      if (!sums && !steps) w_.code("ADD q, q, #$0;", real(five ? -16 : -8));
      four(i * 4, "acc", sums);
    }
    end_group("s0", 0);
    if (sums) w_.code("MAD out, sum, s0.y, out;");
  }

  void k_4_5(bool five) {      // scale, offset, scales[12], (high bits[32],) q[128]
    load_16("r", 0, true);
    w_.code("MOV v.x, r.x; USHR v.y, r.x, #16;");
    halves(w_, "m", "v");
    take_bytes("s0", "r", 1, 0, 6);
    take_bytes("s1", "r", 3, 0, 4);
    take_bytes("v", "r", 1, 6, 2);
    w_.code("SHL v, v, #4; OR s1, s1, v;");
    take_bytes("o0", "r", 2, 0, 6);
    take_bytes("o1", "r", 3, 4, 4);
    take_bytes("v", "r", 2, 6, 2);
    w_.code("SHL v, v, #4; OR o1, o1, v; U2F s0, s0; U2F s1, s1; U2F o0, o0; U2F o1, o1; MUL s0, s0, m.x; MUL s1, s1, m.x; MUL o0, o0, -m.y; MUL o1, o1, -m.y;");
    if (five) load_16("h0", 16, true), load_16("h1", 32, true);
    for (uint32_t group = 0; group < 8; ++group) {
      if (group % 2 == 0) load_16("l0", (five ? 48 : 16) + group * 16, true), load_16("l1", (five ? 64 : 32) + group * 16, true);
      begin_group(true);
      for (uint32_t i = 0; i < 8; ++i) {
        take_bytes("q", numbered('l', i / 4), i, group % 2 * 4, 4);
        if (five) {
          take_bytes("v", numbered('h', i / 4), i, group, 1);
          w_.code("SHL v, v, #4; OR q, q, v;");
        }
        w_.code("U2F q, q;");
        four(group * 32 + i * 4, "acc", true);
      }
      end_group(numbered('s', group / 4), group, numbered('o', group / 4));
    }
  }

  void k_2_3(bool three) {      // Q2_K: scales[16], q[64], scale, offset.  Q3_K: high bits[32], q[64], scales[12], scale
    load_16("r", three ? 96 : 0, !three);
    if (three) w_.code("MOV v, r.w;");
    else {
      load_4("v", 80, true);
      w_.code("USHR v.y, v.x, #16;");
    }
    halves(w_, "m", "v");
    for (uint32_t i = 0; i < 4; ++i) {      // (the scales of groups 4 i .. 4 i + 3)
      const StringView scale = numbered('s', i), offset = numbered('o', i);
      if (three) {
        take_bytes(scale, "r", i % 2, i / 2 * 4, 4);
        take_bytes("v", "r", 2, i * 2, 2);
        w_.code("SHL v, v, #4; OR $0, $0, v; U2F $0, $0; ADD $0, $0, #$1; MUL $0, $0, m.x;", scale, real(-32));
      } else {
        take_bytes(scale, "r", i, 0, 4);
        take_bytes(offset, "r", i, 4, 4);
        w_.code("U2F $0, $0; MUL $0, $0, m.x; U2F $1, $1; MUL $1, $1, -m.y;", scale, offset);
      }
    }
    if (three) load_16("h0", 0, false), load_16("h1", 16, false);
    for (uint32_t group = 0; group < 16; ++group) {
      const uint32_t half = group / 8, plane = group % 8 / 2, side = group % 2;
      if (group % 8 == 0) load_16("l0", (three ? 32 : 16) + half * 32, !three), load_16("l1", (three ? 48 : 32) + half * 32, !three);
      begin_group(!three);
      for (uint32_t i = 0; i < 4; ++i) {
        take_bytes("q", numbered('l', side), i, plane * 2, 2);
        if (three) {
          take_bytes("v", numbered('h', side), i, half * 4 + plane, 1);
          w_.code("SHL v, v, #2; OR q, q, v;");
        }
        w_.code("U2F q, q;");
        if (three) w_.code("ADD q, q, #$0;", real(-4));
        four(group * 16 + i * 4, "acc", !three);
      }
      end_group(numbered('s', group / 4), group, three ? StringView() : numbered('o', group / 4));
    }
  }

  void k_6() {      // low bits[128], high bits[64], scales[16], scale
    load_4("r", 208, false);
    halves(w_, "m", "r.x");
    load_16("r", 192, false);
    for (uint32_t i = 0; i < 4; ++i) w_.code("SHL $0, r.$1, #(24,16,8,0); ISHR $0, $0, #24; I2F $0, $0; MUL $0, $0, m.x;", numbered('s', i), lane(i));
    for (uint32_t group = 0; group < 16; ++group) {
      const uint32_t half = group / 8, plane = group % 8 / 2, side = group % 2;
      if (group % 8 == 0) {
        for (uint32_t i = 0; i < 4; ++i) load_16(numbered('l', i), half * 64 + i * 16, false);
        load_16("h0", 128 + half * 32, false), load_16("h1", 144 + half * 32, false);
      }
      begin_group(false);
      for (uint32_t i = 0; i < 4; ++i) {
        take_bytes("q", numbered('l', (plane & 1) * 2 + side), i, plane / 2 * 4, 4);
        take_bytes("v", numbered('h', side), i, plane * 2, 2);
        w_.code("SHL v, v, #4; OR q, q, v; U2F q, q; ADD q, q, #$0;", real(-32));
        four(group * 16 + i * 4, "acc", false);
      }
      end_group(numbered('s', group / 4), group);
    }
  }

  void iq4_xs() {      // scale, high bits of the scales (16), their low bits[4], q[128]
    w_.code("LOAD r.xy, b0, p.x; USHR r.z, r.x, #16;");
    halves(w_, "m", "r.x");
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t low = i * 16, high = i * 8;
      const StringView scale = numbered('s', i);
      take_bits(scale, "r", 1, {low, low + 4, low + 8, low + 12}, 4);
      take_bits("v", "r", 2, {high, high + 2, high + 4, high + 6}, 2);
      w_.code("SHL v, v, #4; OR $0, $0, v; U2F $0, $0; ADD $0, $0, #$1; MUL $0, $0, m.x;", scale, real(-32));
    }
    for (uint32_t group = 0; group < 8; ++group) {
      load_16("l0", 8 + group * 16, true);
      begin_group(false);
      for (uint32_t i = 0; i < 8; ++i) {
        take_bytes("q", "l0", i, i / 4 * 4, 4);
        look_up_steps();
        four(group * 32 + i * 4, "acc", false);
      }
      end_group(numbered('s', group / 4), group);
    }
  }

  // The IQ1, IQ2 and IQ3 types (take_iq_block() in IqBlocks.cpp says where everything is in a block), 32 weights at a time. For them
  //   h0 (and h1)  the numbers of their patterns     h2  the patterns' signs, 8 bits each     s0.xy  the scales of the first and the last 16     o0  the shifts
  void iq(TensorType type) {
    const bool one = type == TensorType::IQ1_S || type == TensorType::IQ1_M, aligned = type == TensorType::IQ1_M, three = type == TensorType::IQ3_XXS || type == TensorType::IQ3_S;
    const uint32_t table = iq_table_offset(one                             ? IqTable::Iq1
                                           : type == TensorType::IQ2_XXS ? IqTable::Iq2Xxs
                                           : type == TensorType::IQ2_XS  ? IqTable::Iq2Xs
                                           : type == TensorType::IQ2_S   ? IqTable::Iq2S
                                           : type == TensorType::IQ3_XXS ? IqTable::Iq3Xxs
                                                                         : IqTable::Iq3S);
    if (aligned) {      // (the block's scale lies in the top bits of four others)
      load_16("l2", 48, true);
      w_.code("USHR v, l2.xxyy, #(12,28,12,28); AND v, v, #15; SHL v, v, #(0,4,8,12); OR v.xy, v.xzzz, v.ywww; OR v.x, v.x, v.y;");
    } else {
      load_4("v", 0, false);
    }
    halves(w_, "m", "v.x");
    w_.code("MUL m.x, m.x, #$0;", real(type == TensorType::IQ3_S ? 1 : type == TensorType::IQ3_XXS ? 0.25f : 0.125f));
    for (uint32_t g = 0; g < 8; ++g) {
      const uint32_t half = g % 2 * 16, word = g % 4, byte = word * 8;
      switch (type) {
        case TensorType::IQ2_XXS:
          if (g % 2 == 0) load_16("l0", 2 + g * 8, false);
          take_bytes("h0", "l0", g % 2 * 2, 0, 8);
          take_bits("h2", "l0", g % 2 * 2 + 1, {0, 7, 14, 21}, 7);
          w_.code("USHR s0.xy, l0.$0, #28;", lane(g % 2 * 2 + 1));
          break;
        case TensorType::IQ2_XS:
          if (g == 0) load_16("l2", 66, false);
          if (g % 2 == 0) load_16("l0", 2 + g * 8, false);
          w_.code(g % 2 ? "USHR v, l0.zzww, #(0,16,0,16); AND h0, v, #511; USHR h2, v, #9; AND h2, h2, #127;" : "USHR v, l0.xxyy, #(0,16,0,16); AND h0, v, #511; USHR h2, v, #9; AND h2, h2, #127;");
          take_bits("s0", "l2", g / 4, {byte, byte + 4, byte, byte}, 4);
          break;
        case TensorType::IQ2_S:
          if (g == 0) load_16("l2", 66, false);
          if (word == 0) load_16("l0", 2 + g * 4, false), load_16("l1", 34 + g * 4, false);
          take_bytes("h0", "l0", word, 0, 8);
          take_bits("v", "l2", g / 4, {byte, byte + 2, byte + 4, byte + 6}, 2);
          w_.code("SHL v, v, #8; OR h0, h0, v;");
          take_bytes("h2", "l1", word, 0, 8);
          take_bits("s0", "l2", 2 + g / 4, {byte, byte + 4, byte, byte}, 4);
          break;
        case TensorType::IQ3_XXS:
          if (g % 2 == 0) load_16("l0", 2 + g * 8, false);
          if (word == 0) load_16("l1", 66 + g * 4, false);
          take_bytes("h0", "l0", g % 2 * 2, 0, 8);
          take_bytes("h1", "l0", g % 2 * 2 + 1, 0, 8);
          take_bits("h2", "l1", word, {0, 7, 14, 21}, 7);
          w_.code("USHR s0.xy, l1.$0, #28;", lane(word));
          break;
        case TensorType::IQ3_S:
          if (g == 0) load_16("l2", 66, false), load_4("l3", 106, false);
          if (g % 2 == 0) load_16("l0", 2 + g * 8, false);
          if (word == 0) load_16("l1", 74 + g * 4, false);
          take_bytes("h0", "l0", g % 2 * 2, 0, 8);
          take_bits("v", "l2", g / 4, {byte, byte + 1, byte + 2, byte + 3}, 1);
          w_.code("SHL v, v, #8; OR h0, h0, v;");
          take_bytes("h1", "l0", g % 2 * 2 + 1, 0, 8);
          take_bits("v", "l2", g / 4, {byte + 4, byte + 5, byte + 6, byte + 7}, 1);
          w_.code("SHL v, v, #8; OR h1, h1, v;");
          take_bytes("h2", "l1", word, 0, 8);
          take_bits("s0", "l3", 0, {g * 4, g * 4, g * 4, g * 4}, 4);
          break;
        case TensorType::IQ1_S:
          if (g == 0) load_16("l1", 34, false);
          if (word == 0) load_16("l0", 2 + g * 4, false);
          take_bytes("h0", "l0", word, 0, 8);
          take_bits("v", "l1", g / 2, {half, half + 3, half + 6, half + 9}, 3);
          w_.code("SHL v, v, #8; OR h0, h0, v;");
          take_bits("s0", "l1", g / 2, {half + 12, half + 12, half + 12, half + 12}, 3);
          take_bits("o0", "l1", g / 2, {half + 15, half + 15, half + 15, half + 15}, 1);
          break;
        default: {      // IQ1_M
          const uint32_t at = g / 2 % 2 * 16 + g % 2 * 6;
          if (g == 0) load_16("l1", 32, true);
          if (word == 0) load_16("l0", g * 4, true);
          take_bytes("h0", "l0", word, 0, 8);
          take_bits("v", "l1", g / 2, {half, half + 4, half + 8, half + 12}, 3);
          w_.code("SHL v, v, #8; OR h0, h0, v;");
          take_bits("s0", "l2", g / 4, {at, at + 3, at, at}, 3);
          take_bits("o0", "l1", g / 2, {half + 3, half + 7, half + 11, half + 15}, 1);
          break;
        }
      }
      w_.code("SHL s0, s0, #1; UADD s0, s0, #1; U2F s0, s0; MUL s0, s0, m.x;");
      if (one) w_.code("U2F o0, o0; MAD o0, o0, #$0, #$1;", real(-2), real(1));
      if (type == TensorType::IQ2_XXS || type == TensorType::IQ2_XS || type == TensorType::IQ3_XXS)      // (the eighth sign makes their number even)
        w_.code("USHR v, h2, #4; XOR v, v, h2; USHR nx, v, #2; XOR v, v, nx; USHR nx, v, #1; XOR v, v, nx; SHL v, v, #7; AND v, v, #128; OR h2, h2, v;");
      w_.code(three ? "UMAD h0, h0, #4, #$0; UMAD h1, h1, #4, #$0;" : "UMAD h0, h0, #8, #$0;", Digits(table));
      for (uint32_t p = 0; p < 4; ++p) {
        if (p % 2 == 0) begin_group(false);
        if (three) w_.code(p / 2 ? "LOAD r.x, b3, h1.$0; LOAD k.x, b3, h1.$1; MOV r.y, k.x;" : "LOAD r.x, b3, h0.$0; LOAD k.x, b3, h0.$1; MOV r.y, k.x;", lane(p * 2 % 4), lane(p * 2 % 4 + 1));
        else w_.code("LOAD r.xy, b3, h0.$0;", lane(p));
        for (uint32_t i = 0; i < 2; ++i) {
          w_.code("SHL q, r.$0, #(24,16,8,0); ISHR q, q, #24; I2F q, q;", lane(i));
          if (one) w_.code("ADD q, q, o0.$0;", lane(p));
          else w_.code(i ? "SHL v, h2.$0, #(27,26,25,24); AND v, v, #2147483648; XOR q, q, v;" : "SHL v, h2.$0, #(31,30,29,28); AND v, v, #2147483648; XOR q, q, v;", lane(p));
          four(g * 32 + p * 8 + i * 4, "acc", false);
        }
        if (p % 2) end_group("s0", p / 2);
      }
    }
  }

  ShaderText& w_;
  uint32_t tokens_;
};

// --- The other operations ---------------------------------------------------

constexpr float kLog2E = 1.44269504f;

// The thread's number in a dispatch of one dimension, and whether there is work for it: to be ended with ENDIF.
void begin_if_below(ShaderText& w, StringView limit) { w.code("UMAD i.x, block.x, #64, thread.x; USLT t.x, i.x, $0; UIF t.x;", limit); }

// tmp.x = what `count` threads left in the group's memory, one number each, taken together with `op` (ADD or MAX), in every thread. (count: a multiple of 4)
void reduce(ShaderText& w, StringView op, uint32_t count) {
  w.code("MEMBAR #8; BARRIER; LOAD tmp, shared, #0;");
  for (uint32_t i = 4; i < count; i += 4) w.code("LOAD v, shared, #$1; $0 tmp, tmp, v;", op, Digits(i * 4));
  w.code("$0 tmp.xy, tmp.xyyy, tmp.zwww; $0 tmp.x, tmp.x, tmp.y; MEMBAR #8; BARRIER;", op);
}

// One group for each vector.   b0 weight, b1 x, b2 y     c0: weight, x, y     c1: width, count, epsilon
void normalize(ShaderText& w, bool weighted) {
  w.code("UMUL at.x, block.x, c1.x; UMAD at.x, at.x, #4, c0.y; UMUL at.y, block.x, c1.x; UMAD at.y, at.y, #4, c0.z; USHR w.x, c1.x, #2; MOV acc.x, #0; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x;"
         "UIF t.x; BRK; ENDIF; UMAD a.x, i.x, #16, at.x; LOAD x, b1, a.x; DP4 t.x, x, x; ADD acc.x, acc.x, t.x; UADD i.x, i.x, #64; ENDLOOP; SHL a.x, thread.x, #2; STORE shared.x, a.x, acc.x;");
  reduce(w, "ADD", 64);
  w.code("U2F t.x, c1.x; RCP t.x, t.x; MAD t.x, tmp.x, t.x, c1.z; RSQ f.x, t.x; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x; UIF t.x; BRK; ENDIF; SHL a.y, i.x, #4; UADD a.x, at.x, a.y;"
         "UADD a.z, at.y, a.y; LOAD x, b1, a.x; MUL x, x, f.x;");
  if (weighted) w.code("UADD a.w, c0.x, a.y; LOAD v, b0, a.w; MUL x, x, v;");
  w.code("STORE b2, a.z, x; UADD i.x, i.x, #64; ENDLOOP;");
}

// One group for each vector, less its mean.   b0 x, b1 y     c0: x, y, width
void center(ShaderText& w) {
  w.code("UMUL at.x, block.x, c0.z; UMAD at.xy, at.x, #4, c0.xyyy; USHR w.x, c0.z, #2; MOV acc.x, #0; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x; UIF t.x; BRK; ENDIF; UMAD a.x, i.x, #16, at.x;"
         "LOAD x, b0, a.x; DP4 t.x, x, #$0; ADD acc.x, acc.x, t.x; UADD i.x, i.x, #64; ENDLOOP; SHL a.x, thread.x, #2; STORE shared.x, a.x, acc.x;",
         real(1));
  reduce(w, "ADD", 64);
  w.code("U2F t.x, c0.z; RCP t.x, t.x; MUL f.x, tmp.x, t.x; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x; UIF t.x; BRK; ENDIF; UMAD a.xy, i.x, #16, at.xyyy; LOAD x, b0, a.x; ADD x, x, -f.x; STORE b1, a.y, x;"
         "UADD i.x, i.x, #64; ENDLOOP;");
}

// b0 a, b1 b, b2 y     c0: a, b, y, n / 4     c1: the scales of a and b
void add(ShaderText& w) {
  begin_if_below(w, "c0.w");
  w.code("SHL i.x, i.x, #4; UADD a, i.x, c0.xyzz; LOAD x, b0, a.x; LOAD v, b1, a.y; MUL x, x, c1.x; MAD x, v, c1.y, x; STORE b2, a.z, x; ENDIF;");
}

// b0 bias, b1 x     c0: bias, x, width / 4, how many fours there are
void add_to_each(ShaderText& w) {
  begin_if_below(w, "c0.w");
  w.code("UMOD a.x, i.x, c0.z; MOV a.y, i.x; SHL a, a, #4; UADD a, a, c0.xyzz; LOAD x, b1, a.y; LOAD v, b0, a.x; ADD x, x, v; STORE b1, a.y, x; ENDIF;");
}

// b0 gate, b1 up, b2 y     c0: gate, up, y, n / 4
void gate(ShaderText& w, bool gelu) {
  begin_if_below(w, "c0.w");
  w.code("SHL i.x, i.x, #4; UADD a, i.x, c0.xyzz; LOAD x, b0, a.x; LOAD v, b1, a.y;");
  if (gelu) w.code("MUL u, x, x; MUL u, u, x; MAD u, u, #$0, x; MUL u, u, #$1;", real(0.044715f), real(-2 * 0.797884560803f * kLog2E));
  else w.code("MUL u, x, #$0;", real(-kLog2E));
  w.code("MIN u, u, #$0; EX2 u.x, u.x; EX2 u.y, u.y; EX2 u.z, u.z; EX2 u.w, u.w; ADD u, u, #$1; RCP u.x, u.x; RCP u.y, u.y; RCP u.z, u.z; RCP u.w, u.w; MUL x, x, u; MUL x, x, v; STORE b2, a.z, x; ENDIF;",
         real(126), real(1));
}

// The same for the GELU with the error function, by the fit 7.1.26 in Abramowitz and Stegun: u = |x| / sqrt 2, k = 1 / (1 + p u), v = e^(-u^2).
void gate_exact_gelu(ShaderText& w) {
  begin_if_below(w, "c0.w");
  w.code("SHL i.x, i.x, #4; UADD a, i.x, c0.xyzz; LOAD x, b0, a.x; AND u, x, #2147483647; MUL u, u, #$0; MAD k, u, #$1, #$2; RCP k.x, k.x; RCP k.y, k.y; RCP k.z, k.z; RCP k.w, k.w;", real(0.707106781f), real(0.3275911f),
         real(1));
  w.code("MUL v, u, -u; MUL v, v, #$0; MAX v, v, #$1; EX2 v.x, v.x; EX2 v.y, v.y; EX2 v.z, v.z; EX2 v.w, v.w; MUL v, v, #$2;", real(kLog2E), real(-120), real(0.5f));
  w.code("MAD u, k, #$0, #$1; MAD u, u, k, #$2;", real(1.061405429f), real(-1.453152027f), real(1.421413741f));
  w.code("MAD u, u, k, #$0; MAD u, u, k, #$1; MUL u, u, k; MUL u, u, v; ADD v, #$2, -u;", real(-0.284496736f), real(0.254829592f), real(1));
  w.code("FSLT k, x, #0; UCMP u, k, u, v; MUL x, x, u; LOAD v, b1, a.y; MUL x, x, v; STORE b2, a.z, x; ENDIF;");
}

// Four pairs.   b0 x, b1 turns     c0: x, turns, heads, width     c1: how many fours of pairs there are
void rotate(ShaderText& w, bool neighbours) {
  begin_if_below(w, "c1.x");
  w.code("USHR w.x, c0.w, #3; UMOD h.x, i.x, w.x; UDIV h.y, i.x, w.x; UDIV h.z, h.y, c0.z; UMUL a.x, h.y, c0.w; UMUL a.z, h.z, c0.w; UMAD a.z, h.x, #8, a.z; UMAD a.z, a.z, #4, c0.y; UADD a.w, a.z, #16;"
         "LOAD k, b1, a.z; LOAD l, b1, a.w; MOV c.xy, k.xzzz; MOV c.zw, l.xxxz; MOV s.xy, k.ywww; MOV s.zw, l.yyyw;");
  w.code(neighbours ? "UMAD a.x, h.x, #8, a.x; UMAD a.x, a.x, #4, c0.x; UADD a.y, a.x, #16;" : "UMAD a.x, h.x, #4, a.x; UMAD a.x, a.x, #4, c0.x; UMAD a.y, c0.w, #2, a.x;");
  w.code("LOAD x, b0, a.x; LOAD v, b0, a.y;");
  if (neighbours) w.code("MOV k.xy, x.xzzz; MOV k.zw, v.xxxz; MOV l.xy, x.ywww; MOV l.zw, v.yyyw;");
  else w.code("MOV k, x; MOV l, v;");
  w.code("MUL x, k, c; MAD x, -l, s, x; MUL v, k, s; MAD v, l, c, v;");
  if (neighbours) w.code("MOV k.x, x.x; MOV k.y, v.x; MOV k.z, x.y; MOV k.w, v.y; MOV l.x, x.z; MOV l.y, v.z; MOV l.z, x.w; MOV l.w, v.w; STORE b0, a.x, k; STORE b0, a.y, l; ENDIF;");
  else w.code("STORE b0, a.x, x; STORE b0, a.y, v; ENDIF;");
}

// Eight numbers.   b0 the keys (or values), b1 the cache     c0: keys, heads, width, how many eights there are     c1: capacity, the first position
void store_keys(ShaderText& w) {
  begin_if_below(w, "c0.w");
  w.code("USHR w.x, c0.z, #3; UMOD h.x, i.x, w.x; UDIV h.y, i.x, w.x; UMOD h.z, h.y, c0.y; UDIV h.w, h.y, c0.y; UMUL a.x, h.y, c0.z; UMAD a.x, h.x, #8, a.x; UMAD a.x, a.x, #4, c0.x; UADD a.y, a.x, #16;"
         "UMAD a.z, h.z, c1.x, c1.y; UADD a.z, a.z, h.w; UMUL a.z, a.z, c0.z; UMAD a.z, h.x, #8, a.z; SHL a.z, a.z, #1; LOAD x, b0, a.x; LOAD v, b0, a.y;");
  to_halves(w, "k", "x");
  to_halves(w, "l", "v");
  w.code("SHL x.xy, k.ywww, #16; OR x.xy, x.xyyy, k.xzzz; SHL v.xy, l.ywww, #16; OR v.xy, v.xyyy, l.xzzz; MOV x.zw, v.xxxy; STORE b1, a.z, x; ENDIF;");
}

// The product of one query and one key.   b0 queries, b1 keys, b2 scores
//   c0: queries, heads, width, capacity     c1: query heads for each key head, the position of the first query, the factor, positions in a row     c2: the window, numbers in a row
void scores(ShaderText& w) {
  w.code("UMAD i.x, block.x, #64, thread.x; USLT t.x, i.x, c1.w; UIF t.x; UDIV h.x, block.y, c0.y; UMOD h.y, block.y, c0.y; UDIV h.z, h.y, c1.x; UADD e.x, c1.y, h.x; UADD e.y, i.x, c2.x;"
         "UADD e.z, c2.z, #4294967295; USEQ t.z, c2.z, #0; UCMP e.z, t.z, e.x, e.z; USLT t.x, e.z, i.x; USGE t.y, e.x, e.y; OR t.x, t.x, t.y; MOV acc.x, #$0; UIF t.x; NOP; ELSE; MOV acc.x, #0; UMUL a.x, block.y, c0.z; UMAD a.x, a.x, #4, c0.x; UMAD a.y, h.z, c0.w, i.x;"
         "UMUL a.y, a.y, c0.z; SHL a.y, a.y, #1; MOV n.x, #0; BGNLOOP; USGE t.x, n.x, c0.z; UIF t.x; BRK; ENDIF; LOAD k, b1, a.y; UADD a.z, a.x, #16; LOAD x, b0, a.x; LOAD v, b0, a.z; USHR l, k.xxyy, #(0,16,0,16);"
         "USHR k, k.zzww, #(0,16,0,16);",
         real(-3e38f));
  halves(w, "l", "l");
  halves(w, "k", "k");
  w.code("DP4 t.x, l, x; DP4 t.y, k, v; ADD t.x, t.x, t.y; ADD acc.x, acc.x, t.x; UADD n.x, n.x, #8; UADD a.x, a.x, #32; UADD a.y, a.y, #16; ENDLOOP; MUL acc.x, acc.x, c1.z; ENDIF;"
         "UMAD a.x, block.y, c2.y, i.x; SHL a.x, a.x, #2; STORE b2.x, a.x, acc.x; ENDIF;");
}

// One group for each row of scores: e to their power, and behind the row one over the sum.   b0 scores     c0: positions (a multiple of 4), numbers in a row
void softmax(ShaderText& w) {
  w.code("UMUL at.x, block.x, c0.y; SHL at.x, at.x, #2; USHR w.x, c0.x, #2; SHL s.x, thread.x, #2; MOV acc, #$0; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x; UIF t.x; BRK; ENDIF; UMAD a.x, i.x, #16, at.x;"
         "LOAD x, b0, a.x; MAX acc, acc, x; UADD i.x, i.x, #64; ENDLOOP; MAX acc.xy, acc.xyyy, acc.zwww; MAX acc.x, acc.x, acc.y; STORE shared.x, s.x, acc.x;",
         real(-3e38f));
  reduce(w, "MAX", 64);
  w.code("MOV m.x, tmp.x; MOV acc, #0; MOV i.x, thread.x; BGNLOOP; USGE t.x, i.x, w.x; UIF t.x; BRK; ENDIF; UMAD a.x, i.x, #16, at.x; LOAD x, b0, a.x; ADD x, x, -m.x; MUL x, x, #$0; MAX x, x, #$1; EX2 x.x, x.x;"
         "EX2 x.y, x.y; EX2 x.z, x.z; EX2 x.w, x.w; ADD acc, acc, x; STORE b0, a.x, x; UADD i.x, i.x, #64; ENDLOOP; DP4 acc.x, acc, #$2; STORE shared.x, s.x, acc.x;",
         real(kLog2E), real(-200), real(1));
  reduce(w, "ADD", 64);
  w.code("USEQ t.x, thread.x, #0; UIF t.x; RCP x.x, tmp.x; UMAD a.x, c0.x, #4, at.x; STORE b0.x, a.x, x.x; ENDIF;");
}

constexpr uint32_t kCollectThreads = 32;
// Four numbers of one query's result: the values weighed by the scores. The positions are dealt out four at a time to the group's threads.   b0 scores, b1 values, b2 y
//   c0: y, heads, width, capacity     c1: query heads for each value head, positions, numbers in a row
void collect(ShaderText& w) {
  w.code("UMOD h.y, block.y, c0.y; UDIV h.z, h.y, c1.x; UMUL at.x, block.y, c1.z; UMUL at.y, h.z, c0.w; UMUL at.z, c0.z, #2; MOV acc, #0; SHL i.x, thread.x, #2; BGNLOOP; USGE t.x, i.x, c1.y; UIF t.x; BRK; ENDIF;"
         "UADD a.x, at.x, i.x; SHL a.x, a.x, #2; LOAD s, b0, a.x; UADD a.y, at.y, i.x; UMUL a.y, a.y, at.z; UMAD a.y, block.x, #8, a.y;");
  for (uint32_t k = 0; k < 4; ++k) {
    w.code("LOAD k.xy, b1, a.y; USHR k, k.xxyy, #(0,16,0,16);");
    halves(w, "k", "k");
    w.code("MAD acc, k, s.$0, acc; UADD a.y, a.y, at.z;", lane(k));
  }
  w.code("UADD i.x, i.x, #$0; ENDLOOP; SHL a.x, thread.x, #4; STORE shared, a.x, acc; MEMBAR #8; BARRIER; USEQ t.x, thread.x, #0; UIF t.x; LOAD acc, shared, #0;", Digits(kCollectThreads * 4));
  for (uint32_t i = 1; i < kCollectThreads; ++i) w.code("LOAD v, shared, #$0; ADD acc, acc, v;", Digits(i * 16));
  w.code("UADD a.x, at.x, c1.y; SHL a.x, a.x, #2; LOAD s.x, b0, a.x; MUL acc, acc, s.x; UMUL a.y, block.y, c0.z; UMAD a.y, block.x, #4, a.y; UMAD a.y, a.y, #4, c0.x; STORE b2, a.y, acc; ENDIF;");
}

// b0 x, b1 index, b2 y     c0: x, index, y, width / 4     c1: how many fours there are
void gather(ShaderText& w) {
  begin_if_below(w, "c1.x");
  w.code("UDIV h.x, i.x, c0.w; UMOD h.y, i.x, c0.w; UMAD a.x, h.x, #4, c0.y; LOAD k.x, b1, a.x; UMAD a.y, k.x, c0.w, h.y; UMAD a.y, a.y, #16, c0.x; LOAD x, b0, a.y; UMAD a.z, i.x, #16, c0.z; STORE b2, a.z, x; ENDIF;");
}

// b0 x, b1 index, b2 scale, b3 y     c0: x, index, scale, y     c1: width / 4, how many fours there are
void scatter_add(ShaderText& w) {
  begin_if_below(w, "c1.y");
  w.code("UDIV h.x, i.x, c1.x; UMOD h.y, i.x, c1.x; UMAD a.xy, h.x, #4, c0.yzzz; LOAD k.x, b1, a.x; LOAD s.x, b2, a.y; UMAD a.z, i.x, #16, c0.x; LOAD x, b0, a.z; UMAD a.w, k.x, c1.x, h.y; UMAD a.w, a.w, #16, c0.w;"
         "LOAD v, b3, a.w; MAD v, x, s.x, v; STORE b3, a.w, v; ENDIF;");
}

}  // namespace

bool write_gpu_shader(GpuShader shader, TensorType type, uint32_t tokens, String* text, GpuShaderInfo* info) {
  ShaderText w(text->allocator());
  *info = GpuShaderInfo{};
  info->buffers = 3, info->constant_rows = 2;
  switch (shader) {
    case GpuShader::Multiply: 
      info->buffers = is_iq_type(type) ? 4 : 3;
      MultiplyWriter(w, tokens == kTokensTogether ? kTokensTogether : 1).write(type);
      break;
    case GpuShader::Normalize:
    case GpuShader::NormalizePlain:
      info->shared_bytes = 256;
      normalize(w, shader == GpuShader::Normalize);
      break;
    case GpuShader::Center: info->buffers = 2, info->constant_rows = 1, info->shared_bytes = 256, center(w); break;
    case GpuShader::Add: add(w); break;
    case GpuShader::AddToEach: info->buffers = 2, info->constant_rows = 1, add_to_each(w); break;
    case GpuShader::GateSilu:
    case GpuShader::GateGelu: info->constant_rows = 1, gate(w, shader == GpuShader::GateGelu); break;
    case GpuShader::GateExactGelu: info->constant_rows = 1, gate_exact_gelu(w); break;
    case GpuShader::Rotate:
    case GpuShader::RotateNeighbours: info->buffers = 2, rotate(w, shader == GpuShader::RotateNeighbours); break;
    case GpuShader::StoreKeys: info->buffers = 2, store_keys(w); break;
    case GpuShader::Scores: info->constant_rows = 3, scores(w); break;
    case GpuShader::Softmax: info->buffers = 1, info->constant_rows = 1, info->shared_bytes = 256, softmax(w); break;
    case GpuShader::Collect: info->group = kCollectThreads, info->shared_bytes = kCollectThreads * 16, collect(w); break;
    case GpuShader::Gather: gather(w); break;
    case GpuShader::ScatterAdd: info->buffers = 4, scatter_add(w); break;
    case GpuShader::kCount: return false;
  }
  return w.finish(*info, text);
}

}  // namespace ai
