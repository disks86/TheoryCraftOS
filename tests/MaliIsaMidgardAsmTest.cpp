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

// Host test of the Midgard text form, the program validator and the Midgard ABI (MaliIsaMidgardAsm.*, MaliIsaMidgardValidate.*,
// MaliIsaMidgardAbi.*) against docs/Hardware/Arm/MaliShaderIsa.md sections 5.1, 7, 11.2 and 16:
//
//   - a canonical program written as text, assembled, laid out, disassembled from memory and compared with the text character by character, and
//     the bits of its words checked against section 7;
//   - 2 000 random programs (every ALU opcode on each of its units, every load/store opcode, texture words, every branch form with labelled and raw
//     targets) laid out, decoded, written as text, assembled again and laid out to the same bytes;
//   - every single-bit flip of a program: decoded or refused, and what decodes is written and read back to the flipped bytes;
//   - each assembler error with its line, every truncation of the text, allocation failure at every index;
//   - each validator rule kept and broken, the quirks of section 16, and what analyze_program() reports;
//   - the uniform and work register mapping, thread limits, writeout argument and LD_SPECIAL selectors of the ABI.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAsm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardValidate.hpp"

using namespace hardware::mali_isa;
using namespace hardware::mali_isa::midgard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x9E3779B97F4A7C15ULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

char g_text[1 << 16];

bool same_bytes(const List<uint8_t>& a, ArrayView<const uint8_t> b) {
  if (a.count() != b.size()) return false;
  for (uint64_t i = 0; i < a.count(); ++i) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

// Text -> bundles -> bytes. False when it does not assemble or lay out.
bool build(drivertest::DmaArena& arena, const char* text, List<uint8_t>& bytes, List<Bundle>* bundles_out = nullptr) {
  List<Bundle> bundles(arena);
  const MidgardAsmStatus s = assemble_program(arena, StringView(text), bundles);
  if (s.error != MidgardAsmError::None) {
    printf("  assemble: %s at line %u\n", midgard_asm_error_name(s.error), s.line);
    return false;
  }
  if (layout_program(bundles.view(), bytes).status != MidgardProgramStatus::Ok) return false;
  if (bundles_out != nullptr) {
    bundles_out->clear();
    if (!bundles_out->append(bundles.view())) return false;
  }
  return true;
}

uint64_t read_bits(const uint8_t* bytes, uint32_t pos, uint32_t width) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < width; ++i) v |= uint64_t{(bytes[(pos + i) >> 3] >> ((pos + i) & 7)) & 1u} << i;
  return v;
}

// ---- canonical text

const char* const kCanonical =
    "alu\n"
    "  vmul fmul.32 r0, r1.xxyy, r26:m1 mask=0xF shrink=lo omod=3\n"
    "  sadd fadd r2.x, r1.h3:m2, #0x3C00\n"
    "  vadd iadd.16 r3, r4:xlo, #0x7:m1\n"
    "  smul imov r5.w, r24.x, r6.z\n"
    "  vlut frcp.32 r7, r24, r8.wzyx:rhi\n"
    "  k 0x3F800000 0x0 0x40000000 0xFFFFFFFF\n"
    "L0:\n"
    "ldst\n"
    "  ld_32 r9 mask=0xF swz=xyzw areg=7 bt=1 ifmt=2 ireg=7 off=-16\n"
    "  ld_st_noop\n"
    "tex.bar\n"
    "  barrier mode=0 fmt=0 infull=0 inswz=xxxx outfull=0 stype=0 mask=0x0 swz=xxxx ooo=3\n"
    "tex\n"
    "  normal sreg=1 swz=wzyx sampler=0x9 texture=0x2\n"
    "alu\n"
    "  smul ilt r31.w, r0.x, r1.x\n"
    "  branch.ext cond @L0 cond=0xAAAA\n"
    "alu\n"
    "  branch cond @L0 cond=always\n";

void test_canonical(drivertest::DmaArena& arena) {
  List<uint8_t> bytes(arena);
  List<Bundle> bundles(arena);
  CHECK(build(arena, kCanonical, bytes, &bundles));
  CHECK(bundles.count() == 6);
  if (bundles.count() != 6) return;
  // The ALU bundle: every unit and constants: 2 + 5 + 13 = 20 halfwords (3 quadwords) and the constant quadword.
  const AluBundle& a = bundles[0].alu;
  CHECK(a.present[kVmul] && a.present[kSadd] && a.present[kVadd] && a.present[kSmul] && a.present[kVlut] && a.has_constants);
  CHECK(a.regs[kVmul].src1_reg == 1 && a.regs[kVmul].src2_reg == 26 && !a.regs[kVmul].src2_imm && a.vector[kVmul].mask == 0x0F);
  CHECK(unpack_vector_source(a.vector[kVmul].src1).swizzle == 0x50);   // x x y y
  CHECK(a.vector[kVmul].shrink_mode == shrink::kLower && a.vector[kVmul].outmod == 3 && a.vector[kVmul].reg_mode == reg_mode::k32);
  CHECK(a.regs[kSadd].src2_imm && scalar_immediate(a.regs[kSadd].src2_reg, a.scalar[kSadd].src2) == 0x3C00);
  CHECK(a.scalar[kSadd].output_full && a.scalar[kSadd].output_component == 0);
  CHECK(unpack_scalar_source(a.scalar[kSadd].src1).value_or(ScalarSource{}) == (ScalarSource{2, false, 3}));
  CHECK(a.regs[kVadd].src2_imm && vector_immediate(a.regs[kVadd].src2_reg, a.vector[kVadd].src2) == 7 && (a.vector[kVadd].src2 & 3) == 1);
  CHECK(unpack_vector_source(a.vector[kVadd].src1).expand == expand::kExpandLow && a.vector[kVadd].reg_mode == reg_mode::k16);
  CHECK(a.scalar[kSmul].output_component == 6 && unpack_scalar_source(static_cast<uint8_t>(a.scalar[kSmul].src2)).value_or(ScalarSource{}).component == 4);
  CHECK(unpack_vector_source(a.vector[kVlut].src2).expand == expand::kReplicateHigh && unpack_vector_source(a.vector[kVlut].src2).swizzle == 0x1B);
  CHECK(a.constants[0] == 0x3F800000 && a.constants[3] == 0xFFFFFFFF);
  // Bytes: the first bundle is tag 11 (4 quadwords), its next tag the load/store bundle's 5.
  CHECK(bytes.count() > 0 && (bytes[0] & 15) == 11 && (bytes[0] >> 4) == kLoadStoreTag);
  // The load/store word at bits 67:8 of the bundle at byte 64: op 0x88, reg 9, mask 15, arg_reg 7 (bits 29:27), offset -16 (bits 59:42).
  const uint8_t* ls = &bytes[64];
  CHECK(read_bits(ls, 8, 8) == 0x88 && read_bits(ls, 16, 5) == 9 && read_bits(ls, 21, 4) == 15 && read_bits(ls, 8 + 27, 3) == 7);
  CHECK(read_bits(ls, 8 + 42, 18) == (0x3FFFFu & static_cast<uint32_t>(-16)));
  CHECK(read_bits(ls, 68, 8) == kLoadStoreNop);
  // The branches go back to the load/store bundle at quadword 4: the extended one from the bundle at quadword 7 (ends at 8): offset -4, tag 5.
  CHECK(bundles[4].alu.branch.extended && bundles[4].alu.branch.offset == -4 && bundles[4].alu.branch.dest_tag == kLoadStoreTag);
  CHECK(!bundles[5].alu.branch.extended && bundles[5].alu.branch.offset == -5 && bundles[5].alu.branch.cond == cond::kAlways);

  // Written back from memory, the same text.
  TextWriter out(ArrayView<char>(g_text, sizeof(g_text)));
  CHECK(disassemble_bytes(arena, bytes.view(), out));
  CHECK(out.text() == StringView(kCanonical));
  if (!(out.text() == StringView(kCanonical))) printf("%.*s\n", static_cast<int>(out.text().size()), out.text().data());
  // A buffer too small for the text.
  char small[64];
  TextWriter tiny(ArrayView<char>(small, sizeof(small)));
  CHECK(!disassemble_bytes(arena, bytes.view(), tiny));
  // Bytes that do not decode.
  TextWriter again(ArrayView<char>(g_text, sizeof(g_text)));
  CHECK(!disassemble_bytes(arena, bytes.view().first(20), again));
}

// ---- random programs

const AluOpcode& random_alu_opcode(uint8_t unit_bit_value) {
  for (;;) {
    const AluOpcode& op = kAluOpcodes[next_random() % (sizeof(kAluOpcodes) / sizeof(kAluOpcodes[0]))];
    if ((op.units & unit_bit_value) != 0) return op;
  }
}

AluBundle random_alu() {
  AluBundle b;
  const uint64_t r = next_random();
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    b.present[u] = ((r >> u) & 1) != 0;
    if (!b.present[u]) continue;
    const uint64_t x = next_random();
    b.regs[u] = RegisterWord{static_cast<uint8_t>(x & 31), static_cast<uint8_t>((x >> 5) & 31), static_cast<uint8_t>((x >> 10) & 31), ((x >> 15) & 1) != 0};
    if (is_vector_unit(u)) {
      VectorAlu& a = b.vector[u];
      a.op = random_alu_opcode(unit_bit(u)).opcode;
      a.reg_mode = static_cast<uint8_t>((x >> 16) & 3);
      a.src1 = static_cast<uint16_t>((x >> 18) & 0x1FFF);
      a.src2 = static_cast<uint16_t>((x >> 31) & 0x1FFF);
      a.shrink_mode = static_cast<uint8_t>(((x >> 44) & 3) % 3);
      a.outmod = static_cast<uint8_t>((x >> 46) & 3);
      a.mask = static_cast<uint8_t>(x >> 48);
    } else {
      ScalarAlu& a = b.scalar[u];
      a.op = random_alu_opcode(unit_bit(u)).opcode;
      const uint8_t full_src = static_cast<uint8_t>((x >> 16) & 0x3F);
      a.src1 = (full_src & 4) != 0 ? static_cast<uint8_t>(full_src & 0x37) : full_src;
      const uint8_t s2 = static_cast<uint8_t>((x >> 22) & 0x3F);
      a.src2 = b.regs[u].src2_imm ? static_cast<uint16_t>((x >> 28) & 0x7FF) : static_cast<uint16_t>((s2 & 4) != 0 ? (s2 & 0x37) : s2);
      a.outmod = static_cast<uint8_t>((x >> 40) & 3);
      a.output_full = ((x >> 42) & 1) != 0;
      a.output_component = static_cast<uint8_t>(((x >> 43) & 7) & (a.output_full ? 6 : 7));
    }
  }
  const uint64_t y = next_random();
  b.has_constants = ((y >> 20) & 1) != 0;
  for (uint32_t& k : b.constants) k = static_cast<uint32_t>(next_random());
  b.writeout = ((y >> 21) & 1) != 0;
  return b;
}

Branch random_branch(uint64_t y) {
  static const uint8_t ops[5] = {branch_op::kUnconditional, branch_op::kConditional, branch_op::kDiscard, branch_op::kTileWait, branch_op::kWriteout};
  Branch br;
  br.extended = (y & 1) != 0;
  br.op = ops[(y >> 1) % 5];
  static const uint8_t tags[] = {2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};
  br.dest_tag = tags[(y >> 4) % sizeof(tags)];
  br.offset = static_cast<int32_t>((y >> 8) & 63) - 32;
  if (br.op == branch_op::kDiscard) {
    br.offset = 2;
    br.dest_tag = 0;
  }
  if (br.extended) {
    br.call_mode = static_cast<uint8_t>(1 + (y >> 16) % 3);
    br.cond = static_cast<uint16_t>(y >> 20);
  } else if (br.op == branch_op::kUnconditional) {
    br.call_mode = static_cast<uint8_t>(1 + (y >> 16) % 3);
    br.cond = cond::kAlways;
  } else {
    br.cond = static_cast<uint16_t>((y >> 20) & 3);
  }
  return br;
}

LoadStoreWord random_load_store() {
  LoadStoreWord w;
  const uint64_t x = next_random();
  w.op = kLoadStoreOpcodes[x % (sizeof(kLoadStoreOpcodes) / sizeof(kLoadStoreOpcodes[0]))].opcode;
  const uint64_t y = next_random();
  w.reg = static_cast<uint8_t>(y & 31);
  w.mask = static_cast<uint8_t>((y >> 5) & 15);
  w.swizzle = static_cast<uint8_t>(y >> 9);
  w.arg_comp = static_cast<uint8_t>((y >> 17) & 3);
  w.arg_reg = static_cast<uint8_t>((y >> 19) & 7);
  w.bitsize_toggle = ((y >> 22) & 1) != 0;
  w.index_format = static_cast<uint8_t>((y >> 23) & 3);
  w.index_comp = static_cast<uint8_t>((y >> 25) & 3);
  w.index_reg = static_cast<uint8_t>((y >> 27) & 7);
  w.index_shift = static_cast<uint8_t>((y >> 30) & 15);
  w.signed_offset = static_cast<int32_t>(bits::sign_extend((y >> 34) & 0x3FFFF, 18));
  return w;
}

TextureWord random_texture() {
  for (;;) {
    TextureWord w;
    const uint64_t x = next_random(), y = next_random();
    static const uint8_t tags[3] = {2, 3, 4};
    w.tag = tags[x % 3];
    if ((x & 0x700) == 0) {
      w = barrier_word(kBreakTag, static_cast<uint8_t>((x >> 12) & 15));
      return w;
    }
    w.op = kTextureOpcodes[(x >> 3) % 8].opcode;
    if (w.op == tex_op::kBarrier) continue;
    static const uint8_t modes[] = {1, 5, 6, 8, 9, 10, 11};
    w.mode = w.op == tex_op::kDerivative ? static_cast<uint8_t>((x >> 11) & 1) : modes[(x >> 11) % 7];
    w.exec = static_cast<uint8_t>(1 + (x >> 14) % 3);
    w.format = static_cast<uint8_t>((x >> 16) & 3);
    w.sampler_register = ((x >> 18) & 1) != 0;
    w.texture_register = ((x >> 19) & 1) != 0;
    w.lod_register = ((x >> 20) & 1) != 0;
    w.offset_register = ((x >> 21) & 1) != 0;
    w.in_reg_full = ((x >> 22) & 1) != 0;
    w.in_reg_select = ((x >> 23) & 1) != 0;
    w.in_reg_upper = ((x >> 24) & 1) != 0;
    w.in_reg_swizzle = static_cast<uint8_t>(x >> 25);
    w.unknown_35 = static_cast<uint8_t>((x >> 33) & 3);
    w.out_full = ((x >> 35) & 1) != 0;
    w.sampler_type = static_cast<uint8_t>(1 + (x >> 36) % 3);
    w.out_reg_select = ((x >> 38) & 1) != 0;
    w.out_upper = ((x >> 39) & 1) != 0;
    w.mask = static_cast<uint8_t>((x >> 40) & 15);
    w.outmod = static_cast<uint8_t>((x >> 44) & 3);
    w.swizzle = static_cast<uint8_t>(x >> 46);
    w.out_of_order = static_cast<uint8_t>((x >> 54) & 15);
    w.unknown_60 = static_cast<uint8_t>(y);
    w.offset = static_cast<uint16_t>((y >> 8) & (w.offset_register ? 0x7FF : (w.op == tex_op::kFetch ? 0xFFF : 0x777)));
    w.bias = w.lod_register ? static_cast<uint8_t>((y >> 20) & 0x1F) : static_cast<uint8_t>(y >> 20);
    w.bias_int = w.lod_register ? 0 : static_cast<int8_t>(y >> 28);
    w.sampler_handle = w.sampler_register ? static_cast<uint16_t>((y >> 36) & 0x1F) : static_cast<uint16_t>(y >> 36);
    w.texture_handle = w.texture_register ? static_cast<uint16_t>((y >> 52) & 0x1F) : static_cast<uint16_t>(y >> 48);
    uint8_t buffer[16];
    if (pack_texture(w, ArrayView<uint8_t>(buffer, 16)) == BundleError::None) return w;
  }
}

// Text of `bundles` read back must lay out to `bytes`.
bool text_round_trip(drivertest::DmaArena& arena, ArrayView<const Bundle> bundles, ArrayView<const uint8_t> bytes) {
  TextWriter out(ArrayView<char>(g_text, sizeof(g_text)));
  if (!disassemble_program(arena, bundles, out)) return false;
  List<Bundle> back(arena);
  const MidgardAsmStatus s = assemble_program(arena, out.text(), back);
  if (s.error != MidgardAsmError::None) {
    printf("  round trip: %s at line %u\n%.*s\n", midgard_asm_error_name(s.error), s.line, static_cast<int>(out.text().size()), out.text().data());
    return false;
  }
  List<uint8_t> again(arena);
  if (layout_program(back.view(), again).status != MidgardProgramStatus::Ok) return false;
  return same_bytes(again, bytes);
}

void test_random(drivertest::DmaArena& arena) {
  uint32_t laid_out = 0, labelled = 0;
  for (uint32_t n = 0; n < 2000; ++n) {
    Bundle list[8];
    const uint32_t count = 1 + static_cast<uint32_t>(next_random() % 8);
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t k = next_random() % 3;
      if (k == 0) {
        list[i].kind = BundleKind::Alu;
        list[i].alu = random_alu();
      } else if (k == 1) {
        list[i].kind = BundleKind::LoadStore;
        list[i].load_store.words[0] = random_load_store();
        list[i].load_store.words[1] = random_load_store();
      } else {
        list[i].kind = BundleKind::Texture;
        list[i].texture = random_texture();
      }
    }
    // Branches, some aimed at a bundle start with its tag (these become labels).
    uint32_t starts[8] = {};
    uint32_t q = 0;
    for (uint32_t i = 0; i < count; ++i) {
      Bundle& b = list[i];
      if (b.kind == BundleKind::Alu && (next_random() & 1) != 0) {
        b.alu.has_branch = true;
        b.alu.branch = random_branch(next_random());
      }
      starts[i] = q;
      q += b.kind == BundleKind::Alu ? alu_quadwords(b.alu).value_or(4) : 1;
    }
    for (uint32_t i = 0; i < count; ++i) {
      Bundle& b = list[i];
      if (b.kind != BundleKind::Alu || !b.alu.has_branch || (next_random() & 1) == 0) continue;
      Branch& br = b.alu.branch;
      if (br.op != branch_op::kUnconditional && br.op != branch_op::kConditional) continue;
      const uint32_t t = static_cast<uint32_t>(next_random() % count);
      const Optional<uint8_t> tag = bundle_tag(list[t]);
      if (!tag.has_value()) continue;
      br.offset = static_cast<int32_t>(starts[t]) - static_cast<int32_t>(starts[i] + alu_quadwords(b.alu).value_or(0));
      br.dest_tag = tag.value();
      ++labelled;
    }
    List<uint8_t> bytes(arena);
    if (layout_program(ArrayView<const Bundle>(list, count), bytes).status != MidgardProgramStatus::Ok) continue;
    ++laid_out;
    List<Bundle> decoded(arena);
    CHECK(decode_program(bytes.view(), decoded).status == MidgardProgramStatus::Ok);
    CHECK(text_round_trip(arena, decoded.view(), bytes.view()));
  }
  printf("random programs: %u laid out, %u labelled branches\n", laid_out, labelled);
  CHECK(laid_out > 1000 && labelled > 200);
}

void test_bit_flips(drivertest::DmaArena& arena) {
  List<uint8_t> bytes(arena);
  CHECK(build(arena, kCanonical, bytes));
  List<uint8_t> flipped(arena);
  uint32_t decoded_count = 0, flips = 0;
  for (uint64_t bit = 0; bit < (bytes.count() - kTrailingZeros) * 8; ++bit) {
    flipped.clear();
    CHECK(flipped.append(bytes.view()));
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    ++flips;
    List<Bundle> decoded(arena);
    if (decode_program(flipped.view(), decoded).status != MidgardProgramStatus::Ok) continue;
    ++decoded_count;
    // What decodes is read back to the flipped bytes, the zero tail included up to where layout stops.
    TextWriter out(ArrayView<char>(g_text, sizeof(g_text)));
    CHECK(disassemble_program(arena, decoded.view(), out));
    List<Bundle> back(arena);
    CHECK(assemble_program(arena, out.text(), back).error == MidgardAsmError::None);
    List<uint8_t> again(arena);
    CHECK(layout_program(back.view(), again).status == MidgardProgramStatus::Ok);
    bool same = again.count() <= flipped.count();
    for (uint64_t i = 0; same && i < flipped.count(); ++i) same = (i < again.count() ? again[i] : 0) == flipped[i];
    CHECK(same);
  }
  printf("canonical bit flips: %u, %u decode\n", flips, decoded_count);
}

// ---- assembler errors

void expect_error(drivertest::DmaArena& arena, const char* text, MidgardAsmError error, uint32_t line) {
  List<Bundle> out(arena);
  const MidgardAsmStatus s = assemble_program(arena, StringView(text), out);
  CHECK(s.error == error && s.line == line && out.count() == 0);
  if (s.error != error || s.line != line) printf("  got %s at %u for: %s\n", midgard_asm_error_name(s.error), s.line, text);
}

void test_errors(drivertest::DmaArena& arena) {
  expect_error(arena, "  vmul fmul.32 r0, r1, r2\n", MidgardAsmError::NoBundle, 1);
  expect_error(arena, "alu\n  vmul fnope.32 r0, r1, r2\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "alu\n  vmul fadd.32 r0, r1, r2\n", MidgardAsmError::UnknownOpcode, 2);   // FADD is not a VMUL opcode
  expect_error(arena, "alu\n  sadd ffma r0.x, r1.x, r2.x\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "alu\n  mul fmul.32 r0, r1, r2\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "alu\n  vmul fmul.24 r0, r1, r2\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r32, r1, r2\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, #1, r2\n", MidgardAsmError::BadOperand, 2);       // no immediate in source 1
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1.xyz, r2\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1:m4, r2\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1:bad, r2\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, #0x10000\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, r2 mask=0x100\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, r2 omod=1 omod=1\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, r2 shrink=mid\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  sadd fadd r0, r1.x, r2.x\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  sadd fadd r0.x, r1.h8, r2.x\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  sadd fadd r0.x, r1.x, #3:m1\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, r2\n  vmul fmul.32 r0, r1, r2\n", MidgardAsmError::UnitTwice, 3);
  expect_error(arena, "alu\n  k 1 2 3 4\n  k 1 2 3 4\n", MidgardAsmError::UnitTwice, 3);
  expect_error(arena, "alu\n  k 1 2 3\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  k 1 2 3 0x100000000\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  branch fly tag=8 off=0\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "alu\n  branch cond tag=8\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  branch cond tag=8 off=0 cond=maybe\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  branch cond tag=16 off=0\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  branch cond @a tag=8\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "alu\n  branch cond @nowhere cond=true\n", MidgardAsmError::UnknownLabel, 2);
  expect_error(arena, "alu\n  branch cond @end cond=true\nend:\n", MidgardAsmError::LabelTarget, 2);
  expect_error(arena, "alu\n  branch jump tag=8 off=0\n  branch jump tag=8 off=0\n", MidgardAsmError::UnitTwice, 3);
  expect_error(arena, "a:\nalu\na:\nalu\n", MidgardAsmError::DuplicateLabel, 3);
  expect_error(arena, "1a:\nalu\n", MidgardAsmError::BadLabel, 1);
  expect_error(arena, "ldst\n  ld_32 r0\n", MidgardAsmError::WordCount, 1);
  expect_error(arena, "ldst\n  ld_32 r0\n  ld_32 r0\n  ld_32 r0\n", MidgardAsmError::WordCount, 4);
  expect_error(arena, "ldst\n  ld_32 r0\nalu\n", MidgardAsmError::WordCount, 1);
  expect_error(arena, "ldst\n  ld_99 r0\n  ld_st_noop\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "ldst\n  ld_32 r0 areg=8\n  ld_st_noop\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "ldst\n  ld_32 r0 off=131072\n  ld_st_noop\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "ldst\n  ld_32 r0 swz=xyzq\n  ld_st_noop\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "ldst\n  ld_32 r0 color=1\n  ld_st_noop\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "ldst\n  ld_32 r0 mask=1 mask=2\n  ld_st_noop\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "tex\n", MidgardAsmError::WordCount, 1);
  expect_error(arena, "tex\n  normal\n  normal\n", MidgardAsmError::WordCount, 3);
  expect_error(arena, "tex\n  sample\n", MidgardAsmError::UnknownOpcode, 2);
  expect_error(arena, "tex\n  normal stype=4\n", MidgardAsmError::BadOperand, 2);
  expect_error(arena, "tex\n  normal mode=2\n", MidgardAsmError::NotEncodable, 1);   // mode 2 is not defined
  expect_error(arena, "alu\n  vmul fmul.32 r0, r1, r2\nalu\n  branch jump tag=1 off=0\n", MidgardAsmError::NotEncodable, 3);   // tag 1 starts no bundle
  expect_error(arena, "alu\n  branch discard tag=8 off=0 cond=true\n", MidgardAsmError::NotEncodable, 1);
  expect_error(arena, "alu\n  branch cond tag=8 off=0 cond=true call=call\n", MidgardAsmError::NotEncodable, 1);
  // Offsets out of range for the compact form.
  {
    char text[8192];
    uint32_t n = 0;
    n += static_cast<uint32_t>(snprintf(text + n, sizeof(text) - n, "top:\n"));
    for (uint32_t i = 0; i < 70; ++i) n += static_cast<uint32_t>(snprintf(text + n, sizeof(text) - n, "alu\n"));
    snprintf(text + n, sizeof(text) - n, "alu\n  branch cond @top cond=true\n");
    expect_error(arena, text, MidgardAsmError::OffsetRange, 73);
    snprintf(text + n, sizeof(text) - n, "alu\n  branch.ext cond @top cond=0xAAAA\n");
    List<Bundle> out(arena);
    CHECK(assemble_program(arena, StringView(text), out).error == MidgardAsmError::None && out.count() == 71 && out[70].alu.branch.offset == -71);
  }
  // A line too long.
  {
    char text[400];
    memset(text, 'x', sizeof(text));
    memcpy(text, "alu\n", 4);
    text[sizeof(text) - 1] = 0;
    expect_error(arena, text, MidgardAsmError::LineTooLong, 2);
  }
  // Comments, blank lines, a label in front of a header and decimal numbers.
  List<Bundle> out(arena);
  CHECK(assemble_program(arena, StringView("// only a comment\n\nx: alu // trailing\n  k 1 2 3 4\n"), out).error == MidgardAsmError::None);
  CHECK(out.count() == 1 && out[0].alu.has_constants && out[0].alu.constants[3] == 4);
  // An empty text gives no bundle.
  CHECK(assemble_program(arena, StringView(""), out).error == MidgardAsmError::None && out.count() == 0);
}

void test_truncations(drivertest::DmaArena& arena) {
  const uint64_t length = strlen(kCanonical);
  uint32_t ok = 0;
  for (uint64_t cut = 0; cut <= length; ++cut) {
    List<Bundle> out(arena);
    const MidgardAsmStatus s = assemble_program(arena, StringView(kCanonical, cut), out);
    ok += s.error == MidgardAsmError::None ? 1 : 0;
    if (s.error == MidgardAsmError::None) {
      List<uint8_t> bytes(arena);
      // Whatever assembles lays out, unless it is empty.
      CHECK(out.count() == 0 || layout_program(out.view(), bytes).status == MidgardProgramStatus::Ok);
    } else {
      CHECK(out.count() == 0 && s.line >= 1);
    }
  }
  printf("text truncations: %llu, %u assemble\n", static_cast<unsigned long long>(length + 1), ok);
}

void test_allocation_failure(drivertest::DmaArena& arena) {
  const uint64_t heap = arena.live_heap_allocations();
  {
  bool done = false;
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    arena.fail_after(n);
    List<Bundle> out(arena);
    const MidgardAsmStatus s = assemble_program(arena, StringView(kCanonical), out);
    arena.clear_failures();
    done = s.error == MidgardAsmError::None;
    CHECK(done || s.error == MidgardAsmError::OutOfMemory);
  }
  CHECK(done);
  done = false;
  List<uint8_t> bytes(arena);
  CHECK(build(arena, kCanonical, bytes));
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    arena.fail_after(n);
    TextWriter out(ArrayView<char>(g_text, sizeof(g_text)));
    done = disassemble_bytes(arena, bytes.view(), out);
    arena.clear_failures();
  }
  CHECK(done);
  }
  CHECK(arena.live_heap_allocations() == heap);
}

// ---- validator

MidgardRule rule_of(drivertest::DmaArena& arena, const char* text, MidgardStage stage, uint32_t quirks = 0, uint32_t uniforms = 0,
                    MidgardValidateResult* result = nullptr) {
  List<Bundle> bundles(arena);
  const MidgardAsmStatus s = assemble_program(arena, StringView(text), bundles);
  if (s.error != MidgardAsmError::None) {
    printf("  does not assemble: %s at %u\n", midgard_asm_error_name(s.error), s.line);
    return MidgardRule::NotEncodable;
  }
  MidgardValidateOptions o;
  o.stage = stage;
  o.quirks = quirks;
  o.uniforms = uniforms;
  const MidgardValidateResult r = validate_program(bundles.view(), o);
  if (result != nullptr) *result = r;
  return r.rule;
}

const char* const kFragment =
    "alu\n"
    "  vmul fmov.32 r0, r24, r26\n"
    "  k 0x3F800000 0x0 0x0 0x3F800000\n"
    "wo:\n"
    "alu.wo\n"
    "  sadd imov r1.z, r24.x, #0x0\n"
    "  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n"
    "  branch writeout @wo cond=write0\n";

void test_validator(drivertest::DmaArena& arena) {
  using S = MidgardStage;
  MidgardValidateResult r;
  CHECK(rule_of(arena, kFragment, S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, kFragment, S::Blend) == MidgardRule::None);
  CHECK(rule_of(arena, kFragment, S::Compute, 0, 0, &r) == MidgardRule::Stage && r.bundle == 1 && r.item == 5);
  // NO_UPPER_ALU: the plain tags; without the quirk the writeout tag.
  CHECK(rule_of(arena, kFragment, S::Fragment, quirk::kNoUpperAlu) == MidgardRule::NoUpperAluTag);
  const char* const plain =
      "wo:\nalu\n  sadd imov r1.z, r24.x, #0x0\n  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n  branch writeout @wo cond=write0\n";
  CHECK(rule_of(arena, plain, S::Fragment, quirk::kNoUpperAlu) == MidgardRule::None);
  CHECK(rule_of(arena, plain, S::Fragment) == MidgardRule::WriteoutTag);
  CHECK(rule_of(arena, "alu.wo\n  vmul fmov.32 r0, r24, r2\n", S::Fragment) == MidgardRule::WriteoutTag);
  // The writeout bundle's registers.
  CHECK(rule_of(arena, "wo:\nalu.wo\n  sadd imov r1.z, r24.x, #0x0\n  branch writeout @wo cond=write0\n", S::Fragment) == MidgardRule::WriteoutArgument);
  CHECK(rule_of(arena,
                "wo:\nalu.wo\n  vmul fmov.32 r1, r24, r2 mask=0x3\n  sadd imov r1.z, r24.x, #0x0\n  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n"
                "  branch writeout @wo cond=write0\n",
                S::Fragment, 0, 0, &r) == MidgardRule::WriteoutRegister && r.item == kVmul);
  CHECK(rule_of(arena, "wo:\nalu.wo\n  sadd imov r1.y, r24.x, #0x0\n  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n  branch writeout @wo cond=write0\n",
                S::Fragment) == MidgardRule::WriteoutRegister);
  // The writeout and tile wait branches loop on their own bundle.
  CHECK(rule_of(arena, "alu.wo\n  sadd imov r1.z, r24.x, #0x0\n  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n  branch writeout tag=13 off=-1 cond=write0\n",
                S::Fragment) == MidgardRule::SelfLoop);
  CHECK(rule_of(arena, "t:\nalu.wo\n  branch tilewait @t cond=always\n", S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, "alu.wo\n  branch tilewait tag=8 off=-1 cond=always\n", S::Fragment) == MidgardRule::SelfLoop);
  CHECK(rule_of(arena, "t:\nalu.wo\n  branch tilewait @t cond=always\n", S::Vertex) == MidgardRule::Stage);
  // Discard: fragment shaders only.
  CHECK(rule_of(arena, "alu\n  branch discard tag=0 off=2 cond=always\n", S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  branch discard tag=0 off=2 cond=always\n", S::Blend) == MidgardRule::Stage);

  // Branch targets and tags.
  CHECK(rule_of(arena, "top:\nalu\n  smul ilt r31.w, r0.x, r1.x\n  branch cond @top cond=true\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  smul ilt r31.w, r0.x, r1.x\n  branch cond tag=8 off=5 cond=true\n", S::Compute) == MidgardRule::BranchTarget);
  CHECK(rule_of(arena, "alu\n  smul ilt r31.w, r0.x, r1.x\n  branch cond tag=9 off=-1 cond=true\n", S::Compute) == MidgardRule::BranchTag);
  CHECK(rule_of(arena, "x:\nalu\n  branch.ext jump @x cond=0xFFFF\n", S::Compute) == MidgardRule::UnconditionalExtended);
  CHECK(rule_of(arena, "x:\nalu\n  branch.ext cond @x cond=0xFFFF\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "x:\nalu\n  branch jump @x\n", S::Compute) == MidgardRule::None);
  // Conditions.
  CHECK(rule_of(arena, "top:\nalu\n  branch cond @top cond=true\n", S::Compute) == MidgardRule::ConditionMissing);
  CHECK(rule_of(arena, "top:\nalu\n  sadd ilt r31.w, r0.x, r1.x\n  branch cond @top cond=true\n", S::Compute) == MidgardRule::ConditionStage);
  CHECK(rule_of(arena, "top:\nalu\n  smul ilt r31.x, r0.x, r1.x\n  branch cond @top cond=true\n", S::Compute) == MidgardRule::ConditionComponent);
  CHECK(rule_of(arena, "top:\nalu\n  vadd fball_eq.32 r31, r0, r1 mask=0xC0\n  branch cond @top cond=false\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "top:\nalu\n  vadd fball_eq.32 r31, r0, r1\n  branch cond @top cond=false\n", S::Compute) == MidgardRule::ConditionComponent);
  CHECK(rule_of(arena, "top:\nalu\n  smul ilt r31.w, r0.x, r1.x\n  branch.ext cond @top cond=0x5555\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "top:\nalu\n  branch.ext cond @top cond=0x5555\n", S::Compute) == MidgardRule::ConditionMissing);
  CHECK(rule_of(arena, "alu\n  sadd flt r31.w, r0.x, r1.x\n  smul fcsel r2.x, r3.x, r4.x\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  vmul flt.32 r31, r0, r1\n  smul fcsel r2.x, r3.x, r4.x\n", S::Compute) == MidgardRule::ConditionStage);
  CHECK(rule_of(arena, "alu\n  smul fcsel r2.x, r3.x, r4.x\n", S::Compute) == MidgardRule::ConditionMissing);
  CHECK(rule_of(arena, "alu\n  vmul flt.32 r31, r0, r1\n  vadd fcsel_v.32 r2, r3, r4\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  sadd flt r31.w, r0.x, r1.x\n  vadd fcsel_v.32 r2, r3, r4\n", S::Compute) == MidgardRule::ConditionStage);
  CHECK(rule_of(arena,
                "top:\nalu\n  sadd flt r31.w, r0.x, r1.x\n  vadd icsel.32 r2, r3, r4\n  smul ilt r31.w, r0.x, r1.x\n  branch cond @top cond=true\n",
                S::Compute) == MidgardRule::TwoConditions);
  CHECK(rule_of(arena, "alu\n  sadd flt r31.w, r0.x, r1.x\n  vadd icsel.32 r2, r3, r4\n  smul fcsel r5.x, r3.x, r4.x\n", S::Compute) ==
        MidgardRule::TwoConditions);
  // Immediates and constants.
  CHECK(rule_of(arena, "alu\n  vmul fmul.32 r0, r1, #0x3C00\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  vmul fmul.64 r0, r1, #0x3C00\n", S::Compute) == MidgardRule::ImmediateMode);
  CHECK(rule_of(arena, "alu\n  vmul fmul.8 r0, r1, #0x3C00\n", S::Compute) == MidgardRule::ImmediateMode);
  CHECK(rule_of(arena, "alu\n  vmul fmul.32 r0, r26, r1\n", S::Compute, 0, 0, &r) == MidgardRule::ConstantsMissing && r.item == kVmul);
  CHECK(rule_of(arena, "alu\n  sadd fadd r0.x, r1.x, r26.y\n", S::Compute) == MidgardRule::ConstantsMissing);
  CHECK(rule_of(arena, "alu\n  sadd fadd r0.x, r1.x, r26.y\n  k 0 0 0 0\n", S::Compute) == MidgardRule::None);

  // Load/store.
  const char* const tile = "ldst\n  ld_tilebuffer_32f r0\n  ld_st_noop\n";
  CHECK(rule_of(arena, tile, S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, tile, S::Fragment, quirk::kNoLdTilebuffer) == MidgardRule::TileBufferOpcode);
  CHECK(rule_of(arena, tile, S::Fragment, quirk::kBrokenBlendLoads) == MidgardRule::BrokenBlendLoad);
  CHECK(rule_of(arena, "ldst\n  ld_tilebuffer_raw r0\n  ld_st_noop\n", S::Fragment, quirk::kBrokenBlendLoads) == MidgardRule::None);
  CHECK(rule_of(arena, "ldst\n  ld_st_noop\n  ld_special_32f r0 ireg=7 off=512\n", S::Fragment, 0, 0, &r) == MidgardRule::None);
  CHECK(rule_of(arena, "ldst\n  ld_st_noop\n  ld_special_32f r0 ireg=7 off=512\n", S::Fragment, quirk::kBrokenBlendLoads, 0, &r) ==
            MidgardRule::BrokenBlendLoad && r.item == 1);
  CHECK(rule_of(arena, "ldst\n  ld_special_32u r0 ireg=7 off=49664\n  ld_special_32u r1 ireg=7 off=8192\n", S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, "ldst\n  ld_special_32u r0 ireg=7 off=49152\n  ld_st_noop\n", S::Fragment) == MidgardRule::None);   // 96: sample mask
  CHECK(rule_of(arena, "ldst\n  ld_special_32u r0 ireg=7 off=2560\n  ld_st_noop\n", S::Fragment) == MidgardRule::SpecialSelector);   // 5
  CHECK(rule_of(arena, "ldst\n  ld_special_32u r0 off=49664\n  ld_st_noop\n", S::Fragment) == MidgardRule::SpecialSelector);   // index_reg 0
  CHECK(rule_of(arena, "ldst\n  ld_special_32u r0 ireg=7 off=49665\n  ld_st_noop\n", S::Fragment) == MidgardRule::SpecialSelector);
  CHECK(rule_of(arena, "ldst\n  ld_special_32i r0 ireg=7 off=49664\n  ld_st_noop\n", S::Fragment) == MidgardRule::SpecialSelector);
  CHECK(rule_of(arena, "ldst\n  st_special_32f r0\n  ld_st_noop\n", S::Fragment) == MidgardRule::SpecialSelector);
  CHECK(rule_of(arena, "ldst\n  pack_colour_f32 r0\n  ld_st_noop\n", S::Fragment) == MidgardRule::UndocumentedOpcode);
  CHECK(rule_of(arena, "ldst\n  trap\n  ld_st_noop\n", S::Fragment) == MidgardRule::UndocumentedOpcode);
  // Pipeline registers: two 128-bit stores from r26 and r27 fit; one more address register from r26 does not.
  CHECK(rule_of(arena, "ldst\n  st_128 r26 areg=7 bt=1 ireg=7 ifmt=2\n  st_128 r27 areg=7 bt=1 ireg=7 ifmt=2\n", S::Compute) == MidgardRule::None);
  CHECK(rule_of(arena, "ldst\n  st_128 r26 areg=0 bt=1 ireg=7 ifmt=2\n  st_128 r27 areg=7 bt=1 ireg=7 ifmt=2\n", S::Compute) ==
        MidgardRule::PipelineBudget);
  CHECK(rule_of(arena, "ldst\n  atomic_add r0 areg=0 ireg=1 ifmt=2\n  atomic_add r1 areg=0 ireg=1 ifmt=2\n", S::Compute) == MidgardRule::None);

  // Texture coordinates: written before the operation; on INTERPIPE_REG_ALIASING chips in r26/r27.
  const char* const tex = "alu\n  vmul fmov.32 r28, r24, r0\ntex\n  normal\n";
  CHECK(rule_of(arena, "tex\n  normal\n", S::Fragment) == MidgardRule::TextureInput);
  CHECK(rule_of(arena, tex, S::Fragment) == MidgardRule::None);
  CHECK(rule_of(arena, tex, S::Fragment, quirk::kInterpipeRegAliasing) == MidgardRule::TextureInput);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r26, r24, r0\ntex\n  normal\n", S::Fragment, quirk::kInterpipeRegAliasing) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r29, r24, r0\ntex\n  normal insel=1 outsel=1\ntex\n  normal\n", S::Fragment, 0, 0, &r) == MidgardRule::TextureInput &&
        r.bundle == 2);
  // A texture result in r28 is a coordinate for the next one (dependent reads).
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r28, r24, r0\ntex\n  normal\ntex\n  normal\n", S::Fragment) == MidgardRule::None);
  CHECK(texture_input_register(TextureWord{}, 0) == 28 && texture_output_register(TextureWord{}, quirk::kInterpipeRegAliasing) == 0);
  TextureWord sel;
  sel.in_reg_select = sel.out_reg_select = true;
  CHECK(texture_input_register(sel, quirk::kInterpipeRegAliasing) == 27 && texture_output_register(sel, 0) == 29);
  // A barrier needs no coordinates.
  CHECK(rule_of(arena, "tex.bar\n  barrier mode=0 fmt=0 infull=0 inswz=xxxx outfull=0 stype=0 mask=0x0 swz=xxxx\n", S::Fragment) == MidgardRule::None);

  // Registers: pushed uniforms, work registers, blend shaders.
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r7, r24, r8\n", S::Compute, 0, 16) == MidgardRule::None);   // r8 is uniform 15
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r8, r24, r7\n", S::Compute, 0, 16) == MidgardRule::UniformWrite);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r15, r24, r20\n", S::Compute, 0, 4) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r17, r24, r20\n", S::Compute, 0, 4) == MidgardRule::WorkRegister);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r0, r24, r23\n", S::Compute, 0, 0) == MidgardRule::WorkRegister);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r7, r24, r0\n", S::Blend) == MidgardRule::None);
  CHECK(rule_of(arena, "alu\n  vmul fmov.32 r8, r24, r0\n", S::Blend) == MidgardRule::BlendRegister);
  CHECK(rule_of(arena, "ldst\n  ld_32 r9 areg=7 bt=1 ireg=7 ifmt=2\n  ld_st_noop\n", S::Blend) == MidgardRule::BlendRegister);
  MidgardValidateOptions bad;
  bad.uniforms = 17;
  CHECK(validate_program(ArrayView<const Bundle>(), bad).rule == MidgardRule::WorkRegister);
  // A bundle that does not pack.
  Bundle invalid;
  invalid.alu.present[kVmul] = true;
  invalid.alu.vector[kVmul].op = 0;
  CHECK(validate_program(ArrayView<const Bundle>(&invalid, 1), MidgardValidateOptions{}).rule == MidgardRule::NotEncodable);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(MidgardRule::BlendRegister); ++i) CHECK(StringView(midgard_rule_name(static_cast<MidgardRule>(i))) != "?");
}

void test_analyze(drivertest::DmaArena& arena) {
  List<Bundle> bundles(arena);
  const char* const text =
      "alu\n"
      "  vmul fmov.32 r1, r24, r2 mask=0x3\n"
      "  sadd fmov r1.y, r24.x, r5.x\n"
      "  branch discard tag=0 off=2 cond=always\n"
      "ldst\n"
      "  ld_tilebuffer_raw r3\n"
      "  ld_st_noop\n"
      "wo:\n"
      "alu.wo\n"
      "  sadd imov r1.z, r24.x, #0x0\n"
      "  vadd iadd.32 r1, r31, #0x0 mask=0xC0\n"
      "  branch writeout @wo cond=write0\n";
  CHECK(assemble_program(arena, StringView(text), bundles).error == MidgardAsmError::None);
  MidgardValidateOptions o;
  o.stage = MidgardStage::Fragment;
  CHECK(validate_program(bundles.view(), o).rule == MidgardRule::None);
  const Optional<MidgardProgramInfo> info = analyze_program(bundles.view(), o);
  CHECK(info.has_value());
  if (info.has_value()) {
    CHECK(info.value().registers == (1u << 1 | 1u << 2 | 1u << 3 | 1u << 5));
    CHECK(info.value().work_registers == 6 && info.value().reads_tile_buffer && info.value().writes_depth && info.value().writes_stencil);
    CHECK(info.value().discards && info.value().writes_out);
  }
  // Only the writeout bundle writes r1: no depth.
  CHECK(assemble_program(arena, StringView(kFragment), bundles).error == MidgardAsmError::None);
  const Optional<MidgardProgramInfo> plain = analyze_program(bundles.view(), o);
  CHECK(plain.has_value() && !plain.value().writes_depth && !plain.value().reads_tile_buffer && !plain.value().discards && plain.value().work_registers == 2);
  // r20 with no uniforms pushed is no work register.
  CHECK(assemble_program(arena, StringView("alu\n  vmul fmov.32 r20, r24, r0\n"), bundles).error == MidgardAsmError::None);
  CHECK(!analyze_program(bundles.view(), o).has_value());
  o.uniforms = 4;
  CHECK(analyze_program(bundles.view(), o).has_value());   // r20 is uniform 3 (written: the validator refuses that, not the analysis)
}

// ---- ABI

void test_abi() {
  using namespace hardware::mali_isa::midgard::abi;
  CHECK(uniform_register(0, 1).value_or(0) == 23 && uniform_register(15, 16).value_or(0) == 8 && uniform_register(7, 8).value_or(0) == 16);
  CHECK(!uniform_register(1, 1).has_value() && !uniform_register(0, 17).has_value() && !uniform_register(0, 0).has_value());
  CHECK(uniform_register_mask(0) == 0 && uniform_register_mask(1) == 1u << 23 && uniform_register_mask(16) == 0xFFFF00 && uniform_register_mask(17) == 0);
  CHECK(uniform_count_field(0).value_or(99) == 0 && uniform_count_field(1).value_or(0) == 1 && uniform_count_field(64).value_or(0) == 16);
  CHECK(uniform_count_field(5).value_or(0) == 2 && !uniform_count_field(65).has_value());
  CHECK(max_work_registers(0) == 16 && max_work_registers(8) == 16 && max_work_registers(9) == 15 && max_work_registers(16) == 8 && max_work_registers(17) == 0);
  CHECK(work_register_count(0, 0).value_or(99) == 0 && work_register_count(1u << 15, 0).value_or(0) == 16);
  CHECK(work_register_count(1u << 3 | 1u << 23, 1).value_or(0) == 4 && !work_register_count(1u << 16, 0).has_value());
  CHECK(work_register_count(1u << 8, 16).value_or(99) == 0);   // r8 is a uniform
  CHECK(!work_register_count(1u << 24, 0).has_value() && !work_register_count(0, 17).has_value());
  CHECK(thread_limit(4) == 0 && thread_limit(5) == 128 && thread_limit(8) == 128 && thread_limit(9) == 64 && thread_limit(16) == 64);
  CHECK(workgroup_resident(16, 64) && !workgroup_resident(16, 65) && workgroup_resident(8, 128) && !workgroup_resident(8, 129) && workgroup_resident(4, 256));
  CHECK(writeout_argument(0, 0).value_or(1) == 0 && writeout_argument(2, 3).value_or(0) == 0x203 && writeout_argument(255, 254).value_or(0) == 0xFFFE);
  CHECK(!writeout_argument(256, 0).has_value() && !writeout_argument(0, 255).has_value() && kDepthStencilOnlyArgument == 0xFF);
  CHECK(special_selector_valid(0x9C, 1) && special_selector_valid(0x9D, 1) && !special_selector_valid(0x9C, 16));
  CHECK(special_selector_valid(0x9E, 16) && special_selector_valid(0x9E, 96) && special_selector_valid(0x9E, 97) && !special_selector_valid(0x9E, 1));
  CHECK(!special_selector_valid(0x9F, 97) && !special_selector_valid(0x88, 1));
  CHECK(special_offset(97) == 49664 && special_offset(1) == 512);
  CHECK(kVertexIdAttribute == 16 && kInstanceIdAttribute == 17 && kBlendMaxRegisters == 8 && kBlendClobberedRegisters == 0xF);
}

}  // namespace

int main() {
  drivertest::DmaArena arena(64u << 20);
  test_canonical(arena);
  test_random(arena);
  test_bit_flips(arena);
  test_errors(arena);
  test_truncations(arena);
  test_allocation_failure(arena);
  test_validator(arena);
  test_analyze(arena);
  test_abi();
  if (g_failed != 0) {
    printf("MaliIsaMidgardAsmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaMidgardAsmTest: all passed\n");
  return 0;
}
