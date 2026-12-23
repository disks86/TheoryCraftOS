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

// The AmdIsa decoder (instruction length and format/opcode identification) and the code validator:
//   - every instruction of every opcode table that the assembler encodes on a level, on every level and four CDNA targets, decodes to an
//     instruction with the same opcode and the same length (the round trip covers each format's opcode field and every length rule);
//   - every such instruction cut short is Truncated, never read past its end;
//   - every bit of the first two dwords flipped decodes to some answer without reading out of bounds (ASan / UBSan watch this);
//   - LLVM's encodings (as recorded in tests/GcnIsaFixtures.inc, tests/Rdna3IsaFixtures.inc and the LLVM MC tests named in
//     AmdIsaMemoryTest) decode to their mnemonics and lengths;
//   - each refusal: unknown prefixes and opcodes, literals where the level has none, 64-bit literals before GFX12.5, reserved DPP
//     controls, segments and NSA counts, and the validator's error position.
#include <string.h>

#include <initializer_list>

#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

struct Encoded {
  uint32_t words[8];
  uint32_t count;
  Format format;
  uint32_t index;
};

const Operand kAddr[] = {vgpr(4)};

// Encodes row `index` of `format` with generic operands. False when the assembler refuses it (the instruction is not on the target, or
// needs operands or a form these generic ones do not give).
bool encode_row(const IsaTarget& t, Format format, uint32_t index, Encoded* out) {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, t);
  switch (format) {
    case Format::Sop2: a.sop2(static_cast<Sop2>(index), sgpr(2), sgpr(4), inline_int(3)); break;
    case Format::Sop1: a.sop1(static_cast<Sop1>(index), sgpr(2), sgpr(4)); break;
    case Format::Sopc: a.sopc(static_cast<Sopc>(index), sgpr(4), literal(0x1234)); break;
    case Format::Sopk:
      if (static_cast<Sopk>(index) == Sopk::s_setreg_imm32_b32) {
        a.sopk_literal(Sopk::s_setreg_imm32_b32, Operand(), 0x0801, 7);
      } else {
        a.sopk(static_cast<Sopk>(index), sgpr(2), 0x10);
      }
      break;
    case Format::Sopp: a.sopp(static_cast<Sopp>(index), 3); break;
    case Format::Smem: {
      SmemArgs s;
      s.sdata = sgpr(8);
      s.sbase = 4;
      s.offset = 16;
      a.smem(static_cast<Smem>(index), s);
      break;
    }
    case Format::Vop1: a.vop1(static_cast<Vop1>(index), vgpr(1), literal(0x40490FDB)); break;
    case Format::Vop2: {
      const Vop2 op = static_cast<Vop2>(index);
      const bool k = op == Vop2::v_madmk_f32 || op == Vop2::v_madak_f32 || op == Vop2::v_madmk_f16 || op == Vop2::v_madak_f16 ||
                     op == Vop2::v_fmamk_f32 || op == Vop2::v_fmaak_f32 || op == Vop2::v_fmamk_f16 || op == Vop2::v_fmaak_f16;
      if (op == Vop2::v_fmamk_f64 || op == Vop2::v_fmaak_f64) {
        a.vop2_k(op, vgpr(2), vgpr(4), vgpr(6), 0x405EC00012345678ull);
      } else if (k) {
        a.vop2_k(op, vgpr(1), vgpr(2), vgpr(3), 0x3F800000);
      } else {
        a.vop2(op, vgpr(1), sgpr(2), vgpr(3));
      }
      break;
    }
    case Format::Vopc: a.vopc(static_cast<Vopc>(index), inline_int(5), vgpr(3)); break;
    case Format::Vop3: a.vop3(vop3_op(static_cast<Vop3>(index)), vgpr(1), vgpr(2), sgpr(3), vgpr(4)); break;
    case Format::Vop3p: {
      const Vop3p op = static_cast<Vop3p>(index);
      if (op == Vop3p::v_wmma_ld_scale_paired_b32 || op == Vop3p::v_wmma_ld_scale16_paired_b64) return false;   // half of VOP3PX2
      a.vop3p(op, vgpr(1), vgpr(2), vgpr(3), vgpr(4));
      break;
    }
    case Format::VopdX:
    case Format::VopdY: {
      // X row `index` against Y v_dual_mov_b32 (or Y row against X v_dual_mov_b32).
      // Each half with and without vsrc1 (the moves take none), until the pairing rules accept one.
      const VopdX opx = format == Format::VopdX ? static_cast<VopdX>(index) : VopdX::v_dual_mov_b32;
      const VopdY opy = format == Format::VopdY ? static_cast<VopdY>(index) : VopdY::v_dual_mov_b32;
      const bool k = opx == VopdX::v_dual_fmamk_f32 || opx == VopdX::v_dual_fmaak_f32 || opy == VopdY::v_dual_fmamk_f32 ||
                     opy == VopdY::v_dual_fmaak_f32;
      for (uint32_t variant = 0; variant < 4; ++variant) {
        VopdHalf x{vgpr(0), vgpr(2), (variant & 1u) ? Operand() : vgpr(5), Operand()};
        VopdHalf y{vgpr(1), vgpr(7), (variant & 2u) ? Operand() : vgpr(8), Operand()};
        TestAllocator trial_alloc;
        AmdIsaAssembler trial(trial_alloc, t);
        trial.vopd(opx, x, opy, y, k ? literal(0x3F800000) : Operand());
        if (trial.finish() == EncodeStatus::Ok) {
          a.vopd(opx, x, opy, y, k ? literal(0x3F800000) : Operand());
          break;
        }
        if (variant == 3) a.vopd(opx, x, opy, y, k ? literal(0x3F800000) : Operand());
      }
      break;
    }
    case Format::Vopd3X:
    case Format::Vopd3Y: {
      VopdHalf x{vgpr(0), vgpr(2), vgpr(5), vgpr(9)}, y{vgpr(3), vgpr(7), vgpr(8), vgpr(10)};
      const Vopd3X opx = format == Format::Vopd3X ? static_cast<Vopd3X>(index) : Vopd3X::v_dual_mov_b32;
      const Vopd3Y opy = format == Format::Vopd3Y ? static_cast<Vopd3Y>(index) : Vopd3Y::v_dual_mov_b32;
      if (opy == Vopd3Y::v_dual_bitop2_b32) y.vsrc2 = inline_int(0x96);
      a.vopd3(opx, x, opy, y);
      break;
    }
    case Format::Vintrp:
      if (static_cast<Vintrp>(index) == Vintrp::v_interp_mov_f32) {
        a.vintrp_mov(vgpr(1), 2, 3, 1);
      } else {
        a.vintrp(static_cast<Vintrp>(index), vgpr(1), vgpr(2), 3, 1);
      }
      break;
    case Format::Vinterp: a.vinterp(static_cast<Vinterp>(index), vgpr(1), vgpr(2), vgpr(3), vgpr(4)); break;
    case Format::Ldsdir: a.ldsdir(static_cast<Ldsdir>(index), vgpr(1), 0, 0); break;
    case Format::Ds: {
      DsArgs d;
      d.vdst = vgpr(1);
      d.addr = vgpr(2);
      d.data0 = vgpr(3);
      a.ds(static_cast<Ds>(index), d);
      break;
    }
    case Format::Mubuf:
    case Format::Mtbuf: {
      BufferArgs b;
      b.vdata = vgpr(1);
      b.vaddr = vgpr(2);
      b.srsrc = 8;
      b.offen = true;
      if (format == Format::Mubuf) {
        a.mubuf(static_cast<Mubuf>(index), b);
      } else {
        b.format = 22;
        a.mtbuf(static_cast<Mtbuf>(index), b);
      }
      break;
    }
    case Format::Mimg: {
      ImageArgs i;
      i.vdata = vgpr(1);
      i.vaddr = kAddr;
      i.srsrc = 8;
      i.ssamp = 16;
      i.dmask = 1;
      a.mimg(static_cast<Mimg>(index), i);
      break;
    }
    case Format::Flat:
    case Format::Global:
    case Format::Scratch: {
      FlatArgs f;
      f.vdst = vgpr(1);
      f.addr = vgpr(2);
      f.data = vgpr(3);
      if (format == Format::Flat) a.flat(static_cast<Flat>(index), f);
      if (format == Format::Global) a.global(static_cast<Global>(index), f);
      if (format == Format::Scratch) a.scratch(static_cast<Scratch>(index), f);
      break;
    }
    case Format::Exp: {
      ExportArgs e;
      e.target = exp_target::kPos0;
      e.enable = 1;
      e.src[0] = vgpr(0);
      a.exp(e);
      break;
    }
  }
  if (a.finish() != EncodeStatus::Ok || a.size() > 8) return false;
  out->count = a.size();
  for (uint32_t i = 0; i < a.size(); ++i) out->words[i] = a.words()[i];
  out->format = format;
  out->index = index;
  CHECK(alloc.live == 1 || alloc.live == 0);
  return true;
}

// The VOP3 form of a VOP1/VOP2/VOPC/VINTRP row, or (variant 1-3) the 32-bit VOP1/VOP2/VOPC form with DPP16, DPP8 or SDWA.
bool encode_variant(const IsaTarget& t, Format format, uint32_t index, uint32_t variant, Encoded* out) {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, t);
  if (variant == 0) {
    const Operand dst = format == Format::Vopc ? sgpr(4) : vgpr(1);
    if (format == Format::Vintrp) {
      a.vintrp_vop3(Vop3Opcode{format, static_cast<uint16_t>(index)}, vgpr(1), vgpr(2), Operand(), 1, 2, false);
    } else {
      a.vop3(Vop3Opcode{format, static_cast<uint16_t>(index)}, dst, vgpr(2), vgpr(3), Operand());
    }
  } else {
    VopExtension ext;
    ext.kind = variant == 1 ? VopExtension::Kind::Dpp16 : variant == 2 ? VopExtension::Kind::Dpp8 : VopExtension::Kind::Sdwa;
    if (format == Format::Vop1) a.vop1(static_cast<Vop1>(index), vgpr(1), vgpr(2), ext);
    if (format == Format::Vop2) a.vop2(static_cast<Vop2>(index), vgpr(1), vgpr(2), vgpr(3), ext);
    if (format == Format::Vopc) a.vopc(static_cast<Vopc>(index), vgpr(2), vgpr(3), ext);
  }
  if (a.finish() != EncodeStatus::Ok || a.size() > 8 || a.size() == 0) return false;
  out->count = a.size();
  for (uint32_t i = 0; i < a.size(); ++i) out->words[i] = a.words()[i];
  out->format = format;
  out->index = index;
  return true;
}

// The opcode that row `index` of `format` has on the target (VOPD halves: the X opcode).
uint16_t row_opcode(const IsaTarget& t, Format format, uint32_t index) {
  const uint16_t opc = table_opcode(format, index, opcode_column(t.level));
  if (opc != kNo || t.level != GfxLevel::Gfx12_5 || (t.quirks & kQuirkGfx1251) == 0) return opc;
  return gfx1251_opcode(format, index);
}

// Whether a decoded instruction names the same instruction as the encoded row: the same opcode in the same table (aliases share it).
bool same_instruction(const IsaTarget& t, const Encoded& e, const DecodedInstruction& d) {
  Format f = e.format;
  uint32_t row = e.index;
  if (f == Format::VopdY) {
    if (d.format != Format::VopdX) return false;
    return row_opcode(t, Format::VopdY, d.index_y) == row_opcode(t, Format::VopdY, row);
  }
  if (f == Format::Vopd3Y) {
    if (d.format != Format::Vopd3X) return false;
    return row_opcode(t, Format::Vopd3Y, d.index_y) == row_opcode(t, Format::Vopd3Y, row);
  }
  // The same row's opcode, or the same mnemonic in another table (GFX6/7 list some VOP2/VOPC instructions among the VOP3 rows too).
  if (d.format != f) return strcmp(d.name, format_table(f).names[row]) == 0;
  return row_opcode(t, f, d.index) == row_opcode(t, f, row);
}

struct LevelStats {
  uint32_t encoded = 0;
  uint32_t per_format[kFormatCount] = {};
};

IsaTarget gfx1251() {
  IsaTarget t = level(GfxLevel::Gfx12_5);
  t.quirks |= kQuirkGfx1251;
  return t;
}

uint32_t g_round_trips = 0;

void round_trip_target(const IsaTarget& t, const char* label) {
  LevelStats stats;
  static uint32_t program[65536];
  uint32_t program_size = 0, program_instructions = 0;
  for (uint32_t f = 0; f < kFormatCount; ++f) {
    const Format format = static_cast<Format>(f);
    const FormatTable& table = format_table(format);
    for (uint32_t row = 0; row < table.count; ++row) {
      Encoded e;
      if (!encode_row(t, format, row, &e)) continue;
      ++stats.encoded;
      ++stats.per_format[f];
      const ArrayView<const uint32_t> words(e.words, e.count);
      DecodedInstruction d;
      const DecodeStatus st = decode_instruction(t, words, &d);
      if (st != DecodeStatus::Ok || d.dwords != e.count || !same_instruction(t, e, d)) {
        printf("FAILED %s %s %s: %s, %u dwords (want %u), decoded %s:", label, table.name, table.names[row], decode_status_name(st), d.dwords, e.count,
               d.name);
        for (uint32_t i = 0; i < e.count; ++i) printf(" %08X", e.words[i]);
        printf("\n");
        ++amdisatest::g_failed;
        continue;
      }
      // Cut short: always Truncated (Empty for nothing at all).
      for (uint32_t k = 0; k < e.count; ++k) {
        DecodedInstruction cut;
        const DecodeStatus cs = decode_instruction(t, words.first(k), &cut);
        if (cs != (k == 0 ? DecodeStatus::Empty : DecodeStatus::Truncated)) {
          printf("FAILED %s %s cut to %u: %s\n", label, table.names[row], k, decode_status_name(cs));
          ++amdisatest::g_failed;
        }
      }
      // Bit flips in the first two dwords: any answer, but a length within the words given.
      if ((stats.encoded % 5) == 0) {
        for (uint32_t bit = 0; bit < 64 && bit < 32 * e.count; ++bit) {
          uint32_t copy[8];
          for (uint32_t i = 0; i < 8; ++i) copy[i] = e.words[i];
          copy[bit / 32] ^= 1u << (bit % 32);
          DecodedInstruction flipped;
          if (decode_instruction(t, ArrayView<const uint32_t>(copy, e.count), &flipped) == DecodeStatus::Ok) CHECK(flipped.dwords <= e.count && flipped.dwords >= 1);
        }
      }
      if (program_size + e.count <= sizeof(program) / sizeof(program[0])) {
        for (uint32_t i = 0; i < e.count; ++i) program[program_size++] = e.words[i];
        ++program_instructions;
      }
      ++g_round_trips;
    }
  }
  // Promoted VOP3 forms and the DPP16 / DPP8 / SDWA forms.
  uint32_t variants[4] = {0, 0, 0, 0};
  const Format variant_formats[] = {Format::Vop1, Format::Vop2, Format::Vopc, Format::Vintrp};
  for (const Format format : variant_formats) {
    const FormatTable& table = format_table(format);
    for (uint32_t row = 0; row < table.count; ++row) {
      for (uint32_t variant = 0; variant < 4; ++variant) {
        Encoded e;
        if (!encode_variant(t, format, row, variant, &e)) continue;
        ++variants[variant];
        DecodedInstruction d;
        const DecodeStatus st = decode_instruction(t, ArrayView<const uint32_t>(e.words, e.count), &d);
        const DecodedExtension want = variant == 1 ? DecodedExtension::Dpp16 : variant == 2 ? DecodedExtension::Dpp8 : variant == 3 ? DecodedExtension::Sdwa
                                                                                                                                      : DecodedExtension::None;
        if (st != DecodeStatus::Ok || d.dwords != e.count || !same_instruction(t, e, d) || d.extension != want || d.vop3 != (variant == 0)) {
          printf("FAILED %s %s %s variant %u: %s, %u dwords (want %u), decoded %s\n", label, table.name, table.names[row], variant, decode_status_name(st),
                 d.dwords, e.count, d.name);
          ++amdisatest::g_failed;
        }
        ++g_round_trips;
      }
    }
  }
  CHECK(variants[0] > 50);                                                            // promoted VOP3 forms on every level
  CHECK(below(t, GfxLevel::Gfx8) || variants[1] > 50);                                // DPP16 from GFX8
  CHECK(below(t, GfxLevel::Gfx10) || variants[2] > 50);                               // DPP8 from GFX10
  CHECK(below(t, GfxLevel::Gfx8) || at_least(t, GfxLevel::Gfx11) || variants[3] > 50);   // SDWA GFX8 to GFX10.3
  // The whole program validates, instruction by instruction.
  const CodeCheck check = validate_code(t, ArrayView<const uint32_t>(program, program_size));
  if (check.status != DecodeStatus::Ok || check.instructions != program_instructions) {
    printf("FAILED %s program: %s at %u after %u of %u\n", label, decode_status_name(check.status), check.error_at, check.instructions, program_instructions);
    ++amdisatest::g_failed;
  }
  // Every format the level has encoded at least one instruction (so no format escaped the round trip).
  for (uint32_t f = 0; f < kFormatCount; ++f) {
    const Format format = static_cast<Format>(f);
    const FormatTable& table = format_table(format);
    bool on_level = false;
    for (uint32_t row = 0; row < table.count && !on_level; ++row) on_level = row_opcode(t, format, row) != kNo;
    if (format == Format::Exp) on_level = t.level != GfxLevel::Gfx12_5;
    if ((format == Format::Global || format == Format::Scratch) && below(t, GfxLevel::Gfx9)) on_level = false;
    if (format == Format::Vop3p && below(t, GfxLevel::Gfx9)) on_level = false;
    if (format == Format::Flat && below(t, GfxLevel::Gfx7)) on_level = false;   // the table's GFX6 cells are ACO's; GFX6 has no FLAT
    if (on_level && stats.per_format[f] == 0) {
      printf("FAILED %s: no %s instruction encoded\n", label, table.name);
      ++amdisatest::g_failed;
    }
  }
}

void test_round_trips() {
  for (const GfxLevel l : amdisatest::kAllLevels) round_trip_target(level(l), level_name(l));
  round_trip_target(gfx1251(), "gfx1251");
  round_trip_target(cdna_target(Cdna::Gfx908), "gfx908");
  round_trip_target(cdna_target(Cdna::Gfx90a), "gfx90a");
  round_trip_target(cdna_target(Cdna::Gfx950), "gfx950");
  CHECK(g_round_trips > 10000);
}

// ---------------------------------------------------------------- known encodings

struct Known {
  const char* text;
  IsaTarget target;
  uint32_t words[5];
  uint32_t count;
  const char* name;     // the table's name for it
  DecodedExtension ext;
};

const Known kKnown[] = {
    // GFX8 (LLVM, polaris10)
    {"s_mov_b32 s5, 0x12345678", level(GfxLevel::Gfx8), {0xBE8500FFu, 0x12345678u}, 2, "s_mov_b32", DecodedExtension::None},
    {"s_add_u32 s0, 0x100, s1", level(GfxLevel::Gfx8), {0x800001FFu, 0x00000100u}, 2, "s_add_u32", DecodedExtension::None},
    {"s_movk_i32 s0, 0x1234", level(GfxLevel::Gfx8), {0xB0001234u}, 1, "s_movk_i32", DecodedExtension::None},
    {"s_waitcnt vmcnt(0)", level(GfxLevel::Gfx8), {0xBF8C0F70u}, 1, "s_waitcnt", DecodedExtension::None},
    {"buffer_load_dword v0, v[1:2], s[8:11], 0 idxen offen glc slc", level(GfxLevel::Gfx8), {0xE0527000u, 0x80020001u}, 2, "buffer_load_dword",
     DecodedExtension::None},
    {"image_sample v[0:3], v[4:5], s[8:15], s[12:15] dmask:0xf", level(GfxLevel::Gfx8), {0xF0800F00u, 0x00620004u}, 2, "image_sample",
     DecodedExtension::None},
    {"exp mrt0 v0, v1, v2, v3 done vm", level(GfxLevel::Gfx8), {0xC400180Fu, 0x03020100u}, 2, "exp", DecodedExtension::None},
    {"v_interp_p2_f32 v4, v2, attr3.w", level(GfxLevel::Gfx8), {0xD4110F02u}, 1, "v_interp_p2_f32", DecodedExtension::None},
    // GFX11.5 (LLVM, gfx1151)
    {"buffer_store_b32 v1, v5, s[8:11], 0 offen offset:4 glc slc", level(GfxLevel::Gfx11_5), {0xE0685004u, 0x80420105u}, 2, "buffer_store_dword",
     DecodedExtension::None},
    {"global_load_b32 v1, v[2:3], off offset:-16", level(GfxLevel::Gfx11_5), {0xDC521FF0u, 0x017C0002u}, 2, "global_load_dword", DecodedExtension::None},
    {"image_sample v[1:4], v[5:6], s[8:15], s[16:19] dmask:0xf dim:2D", level(GfxLevel::Gfx11_5), {0xF06C0F04u, 0x10020105u}, 2, "image_sample",
     DecodedExtension::None},
    {"exp prim v0, off, off, off done", level(GfxLevel::Gfx11_5), {0xF8000941u, 0u}, 2, "exp", DecodedExtension::None},
    {"lds_param_load v3, attr5.w wait_vdst:2", level(GfxLevel::Gfx11_5), {0xCE021703u}, 1, "lds_param_load", DecodedExtension::None},
    {"v_interp_p2_f32 v1, -v2, v3, v4 clamp", level(GfxLevel::Gfx11_5), {0xCD018001u, 0x24120702u}, 2, "v_interp_p2_f32_inreg", DecodedExtension::None},
    {"v_mul_hi_u32 v1, v2, s3", level(GfxLevel::Gfx11_5), {0xD72D0001u, 0x00000702u}, 2, "v_mul_hi_u32", DecodedExtension::None},
    // GFX12 (LLVM MC tests)
    {"buffer_load_b32 v5, off, s[8:11], s3 offset:8388607", level(GfxLevel::Gfx12), {0xC4050003u, 0x00801005u, 0x7FFFFF00u}, 3, "buffer_load_dword",
     DecodedExtension::None},
    {"buffer_atomic_add_u32 ... th:TH_ATOMIC_RETURN", level(GfxLevel::Gfx12), {0xC40D4003u, 0x00901005u, 0x7FFFFF00u}, 3, "buffer_atomic_add",
     DecodedExtension::None},
    {"ds_store_2addr_b32 v1, v2, v3 offset0:127 offset1:255", level(GfxLevel::Gfx12), {0xD838FF7Fu, 0x00030201u}, 2, "ds_write2_b32", DecodedExtension::None},
    {"flat_load_b32 v1, v[3:4] offset:-4", level(GfxLevel::Gfx12), {0xEC05007Cu, 0x00000001u, 0xFFFFFC03u}, 3, "flat_load_dword", DecodedExtension::None},
    {"global_load_b32 v1, v3, s[2:3] offset:2047", level(GfxLevel::Gfx12), {0xEE050002u, 0x00000001u, 0x0007FF03u}, 3, "global_load_dword",
     DecodedExtension::None},
    {"image_load v[0:3], [v4, v5, v6], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY", level(GfxLevel::Gfx12), {0xD3C00005u, 0x00001000u, 0x00060504u}, 3,
     "image_load", DecodedExtension::None},
    {"image_gather4 v[0:3], [v4, v5], s[0:7], s[100:103] dmask:0x8 dim:2D unorm", level(GfxLevel::Gfx12), {0xE60BE001u, 0x32000000u, 0x00000504u}, 3,
     "image_gather4", DecodedExtension::None},
    {"ds_direct_load v1 wait_va_vdst:15 wait_vm_vsrc:1", level(GfxLevel::Gfx12), {0xCE9F0001u}, 1, "lds_direct_load", DecodedExtension::None},
    // GFX12.5 / GFX13 (LLVM MC tests)
    {"v_wmma_scale_f32_16x16x128_f8f6f4 (VOP3PX2)", level(GfxLevel::Gfx12_5), {0xCC350800u, 0x0A020501u, 0xCC330C00u, 0x94A23108u}, 4,
     "v_wmma_scale_f32_16x16x128_f8f6f4", DecodedExtension::None},
    {"v_fmaak_f64 v[254:255], lit64(0x405ec00012345678), v[254:255], lit64(...)", level(GfxLevel::Gfx13),
     {0x43FDFCFEu, 0x12345678u, 0x405EC000u}, 3, "v_fmaak_f64", DecodedExtension::None},
    {"tbuffer_load_d16_format_x v4, off, rsrcidx(s8), s3 offset:8388607", level(GfxLevel::Gfx13), {0xC43A0003u, 0x00811004u, 0x7FFFFF00u}, 3,
     "tbuffer_load_format_d16_x", DecodedExtension::None},
    {"v_fma_f64 v[0:1], v[2:3], v[4:5], v[6:7] row_share:1 (gfx1251)", gfx1251(), {0xD6140000u, 0x041A08FAu, 0xFF015102u}, 3, "v_fma_f64",
     DecodedExtension::Dpp16},
    // CDNA (LLVM mai.s, gfx90a_ldst_acc.s, gfx950)
    {"v_mfma_f32_4x4x1f32 a[0:3], v0, v1, a[1:4] cbsz:3 abid:2 blgp:7", cdna_target(Cdna::Gfx908), {0xD3C21300u, 0xE4060300u}, 2,
     "v_mfma_f32_4x4x1f32", DecodedExtension::None},
    {"v_accvgpr_read_b32 v2, a10", cdna_target(Cdna::Gfx90a), {0xD3D84002u, 0x1800010Au}, 2, "v_accvgpr_read_b32", DecodedExtension::None},
    {"v_mfma_scale_f32_16x16x128_f8f6f4 (VOP3PX)", cdna_target(Cdna::Gfx950), {0xD3AC0000u, 0x00023318u, 0xD3AD0800u, 0x04521904u}, 4,
     "v_mfma_scale_f32_16x16x128_f8f6f4", DecodedExtension::None},
    {"ds_read_b32 a5, v1", cdna_target(Cdna::Gfx90a), {0xDA6C0000u, 0x05000001u}, 2, "ds_read_b32", DecodedExtension::None},
};

void test_known() {
  for (const Known& k : kKnown) {
    DecodedInstruction d;
    const DecodeStatus st = decode_instruction(k.target, ArrayView<const uint32_t>(k.words, k.count), &d);
    if (st != DecodeStatus::Ok || d.dwords != k.count || strcmp(d.name, k.name) != 0 || d.extension != k.ext) {
      printf("FAILED known %s: %s, %u dwords, %s\n", k.text, decode_status_name(st), d.dwords, d.name);
      ++amdisatest::g_failed;
    }
  }
}

// ---------------------------------------------------------------- refusals

DecodeStatus decode_words(const IsaTarget& t, std::initializer_list<uint32_t> words, DecodedInstruction* d = nullptr) {
  DecodedInstruction local;
  return decode_instruction(t, ArrayView<const uint32_t>(words.begin(), words.size()), d ? d : &local);
}

void test_refusals() {
  using S = DecodeStatus;
  const IsaTarget g6 = level(GfxLevel::Gfx6), g7 = level(GfxLevel::Gfx7), g8 = level(GfxLevel::Gfx8), g9 = level(GfxLevel::Gfx9);
  const IsaTarget g10 = level(GfxLevel::Gfx10), g103 = level(GfxLevel::Gfx10_3), g11 = level(GfxLevel::Gfx11), g12 = level(GfxLevel::Gfx12);
  const IsaTarget g125 = level(GfxLevel::Gfx12_5), g13 = level(GfxLevel::Gfx13);
  DecodedInstruction d;
  CHECK(decode_instruction(g8, ArrayView<const uint32_t>(), &d) == S::Empty);
  // Literals.
  CHECK(decode_words(g8, {0xBE8500FFu}) == S::Truncated);                       // s_mov_b32 with its literal missing
  CHECK(decode_words(g12, {0xBE8000FEu, 1, 2}) == S::BadOperand);                // 64-bit literal before GFX12.5
  CHECK(decode_words(g125, {0xBE8001FEu, 1, 2}, &d) == S::Ok && d.dwords == 3 && d.literal_dwords == 2);   // s_mov_b64 s0, lit64
  CHECK(decode_words(g125, {0x8000FEFFu, 1, 2}) == S::BadOperand);               // a 32-bit and a 64-bit literal in one instruction
  CHECK(decode_words(g8, {0xD1C20001u, 0x03FE04FFu}) == S::BadOperand);          // VOP3 literal on GFX8
  CHECK(decode_words(g10, {0xD56A0001u, 0x000204FFu, 7}, &d) == S::Ok && d.dwords == 3 && d.literal_dwords == 1);   // v_mul_lo_u32 v1, lit, v2
  CHECK(decode_words(g125, {0xD6140000u, 0x041A08FEu, 7, 8}) == S::BadOperand);  // no 64-bit literal in VOP3 (v_fma_f64)
  CHECK(decode_words(g6, {0xC00208FFu}) == S::BadOperand);                       // SMRD literal offset: GFX7 only
  CHECK(decode_words(g7, {0xC00208FFu, 0x100}, &d) == S::Ok && d.dwords == 2);
  CHECK(decode_words(g8, {0x7E0202F9u}) == S::Truncated);                        // SDWA dword missing
  CHECK(decode_words(g11, {0x7E0202F9u, 0x00060606u}) == S::BadOperand);         // no SDWA on GFX11 (249 is no operand)
  // DPP.
  CHECK(decode_words(g8, {0x7E0202FAu, 0xFF00E401u}, &d) == S::Ok && d.extension == DecodedExtension::Dpp16 && d.dwords == 2);
  CHECK(decode_words(g8, {0x7E0202FAu, 0xFF015001u}) == S::BadField);            // row_share is GFX10+
  CHECK(decode_words(g10, {0x7E0202FAu, 0xFF013001u}) == S::BadField);           // wave_shl is GFX8/9
  CHECK(decode_words(g10, {0x7E0202E9u, 0x00FAC688u}, &d) == S::Ok && d.extension == DecodedExtension::Dpp8);
  CHECK(decode_words(g10, {0x7E0202EAu, 0x00FAC688u}) == S::BadOperand);         // DPP8 fetch-inactive: GFX11+
  CHECK(decode_words(g10, {0xD56A0001u, 0x000204FAu, 0xFF00E401u}) == S::BadOperand);   // VOP3 DPP: GFX11+
  CHECK(decode_words(g8, {0x320202FFu}) == S::Truncated);                        // a VOP2 src0 literal missing
  CHECK(decode_words(g8, {0x2E020302u, 0x3F800000u}, &d) == S::Ok && d.literal_dwords == 1 && strcmp(d.name, "v_madmk_f32") == 0);
  CHECK(decode_words(g8, {0x2E0202FAu, 0xFF00E401u, 1}) == S::BadOperand);       // K instructions take no DPP
  CHECK(decode_words(g125, {0x480202FFu, 1, 2}) == S::BadOperand);               // f64 K with a 32-bit src0 literal
  // Unknown prefixes and opcodes.
  CHECK(decode_words(g6, {0xDC000000u, 0}) == S::UnknownEncoding);               // FLAT on GFX6
  CHECK(decode_words(g9, {0xCC000000u, 0}) == S::UnknownEncoding);               // 0b110011 before GFX10
  CHECK(decode_words(g10, {0xCD000000u, 0}) == S::UnknownEncoding);              // VINTERP before GFX11
  CHECK(decode_words(g12, {0xCF000000u, 0, 0}) == S::UnknownEncoding);           // VOPD3 before GFX12.5
  CHECK(decode_words(g125, {0xF800080Fu, 0}) == S::UnknownEncoding);             // no EXP on GFX12.5
  CHECK(decode_words(g13, {0xF800080Fu, 0}) == S::Ok);
  CHECK(decode_words(g12, {0xE0000000u, 0}) == S::UnknownEncoding);              // MUBUF prefix on GFX12
  CHECK(decode_words(g8, {0xBF800000u | 0x7Fu << 16}) == S::UnknownOpcode);      // SOPP opcode 0x7F
  CHECK(decode_words(g8, {0xFC000000u, 0}) == S::UnknownEncoding);
  // Layout fields.
  CHECK(decode_words(g9, {0xDC50C000u, 0x017F0002u}) == S::BadField);            // segment 3
  CHECK(decode_words(g10, {0xF0800F16u, 0x00620004u, 0, 0, 0}) == S::BadField);  // three NSA dwords on GFX10.1
  CHECK(decode_words(g103, {0xF0800F16u, 0x00620004u, 0, 0, 0}, &d) == S::Ok && d.nsa_dwords == 3 && d.dwords == 5);
  CHECK(decode_words(g103, {0xF0800F14u, 0x00620004u, 0}) == S::Truncated);      // two NSA dwords announced, one given
  CHECK(decode_words(g9, {0xDA6C0000u, 0x05000001u}) == S::BadField);            // the DS acc bit on a graphics GFX9
  CHECK(decode_words(cdna_target(Cdna::Gfx908), {0xDA6C0000u, 0x05000001u}) == S::BadField);   // and on gfx908
  CHECK(decode_words(g12, {0xE7C00000u, 0, 0}) == S::UnknownOpcode);             // VSAMPLE prefix with image_load's opcode
  CHECK(decode_words(cdna_target(Cdna::Gfx950), {0xD3AC0000u, 0x00023318u, 0xD3C20000u, 0x04060300u}) == S::BadField);   // scale + plain MFMA
  CHECK(decode_words(cdna_target(Cdna::Gfx950), {0xD3AC0000u, 0x00023318u, 0xD3AD0800u}) == S::Truncated);
  CHECK(decode_words(g125, {0xCC350800u, 0x0A020501u, 0xCC000000u, 0}) == S::BadField);   // scale load + a plain VOP3P
  CHECK(decode_words(cdna_target(Cdna::Gfx90a), {0xD3C20000u, 0x040602FFu}) == S::BadOperand);   // no literal in MFMA
  // VOPD3 takes no literal.
  CHECK(decode_words(g125, {0xCF0000FFu, 0x00000001u, 0}) == S::BadOperand);
  // The validator reports where.
  const uint32_t program[] = {0xBF800000u, 0xBE8500FFu, 0x12345678u, 0xFC000000u, 0xBF810000u};
  CodeCheck c = validate_code(g8, ArrayView<const uint32_t>(program, 5));
  CHECK(c.status == S::UnknownEncoding && c.error_at == 3 && c.instructions == 2);
  c = validate_code(g8, ArrayView<const uint32_t>(program, 2));
  CHECK(c.status == S::Truncated && c.error_at == 1 && c.instructions == 1);
  c = validate_code(g8, ArrayView<const uint32_t>(program, 3));
  CHECK(c.status == S::Ok && c.instructions == 2);
  c = validate_code(g8, ArrayView<const uint32_t>());
  CHECK(c.status == S::Empty);
  CHECK(strcmp(decode_status_name(S::BadField), "BadField") == 0);
}

// The f64 K constants are 64-bit literals (LLVM's GFX13 encoding), and vop2 refuses the K instructions.
void test_k_constants() {
  TestAllocator alloc;
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx13));
    a.vop2_k(Vop2::v_fmaak_f64, vgpr(254), literal64(0x405EC00012345678ull), vgpr(254), 0x405EC00012345678ull);
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 3);
    CHECK(a.size() == 3 && a.words()[0] == 0x43FDFCFEu && a.words()[1] == 0x12345678u && a.words()[2] == 0x405EC000u);
    a.vop2_k(Vop2::v_fmaak_f64, vgpr(2), literal(0x40), vgpr(4), 0x405EC00012345678ull);   // a 32-bit src0 literal cannot share a 64-bit K
    CHECK(a.status() == EncodeStatus::TwoLiterals);
  }
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx8));
    a.vop2(Vop2::v_madmk_f32, vgpr(0), vgpr(1), vgpr(2));
    CHECK(a.status() == EncodeStatus::BadOperand);
  }
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx8));
    a.vop2_k(Vop2::v_madmk_f32, vgpr(0), vgpr(1), vgpr(2), 0x100000000ull);
    CHECK(a.status() == EncodeStatus::FieldRange);
  }
  CHECK(alloc.live == 0);
}

// Random words: the decoder answers for anything without reading past the end (a deterministic generator).
void test_random_words() {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  const auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<uint32_t>(state);
  };
  uint32_t ok = 0;
  for (const GfxLevel l : amdisatest::kAllLevels) {
    const IsaTarget t = level(l);
    for (uint32_t i = 0; i < 20000; ++i) {
      uint32_t words[5];
      for (uint32_t& w : words) w = next();
      const uint32_t n = 1 + (next() % 5);
      DecodedInstruction d;
      if (decode_instruction(t, ArrayView<const uint32_t>(words, n), &d) == DecodeStatus::Ok) {
        CHECK(d.dwords >= 1 && d.dwords <= n);
        ++ok;
      }
    }
  }
  CHECK(ok > 1000);   // a good share of random words are some instruction
}

}  // namespace

int main() {
  test_round_trips();
  test_known();
  test_refusals();
  test_k_constants();
  test_random_words();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaDecoderTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaDecoderTest: all passed (%u round trips, %u known encodings)\n", g_round_trips, static_cast<uint32_t>(sizeof(kKnown) / sizeof(kKnown[0])));
  return 0;
}
