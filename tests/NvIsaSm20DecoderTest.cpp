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

// Host test of the SM 2.x / 3.0 (Fermi, Kepler GK10x) and SM 3.2-3.7 (Kepler) decoders and validators (NvIsaDecoder.hpp), built from the
// NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md and ShaderIsa.Sm32Kepler.md (and the codegen forms the encoders use) by
// generate_decoders.py:
// - the generated tables are consistent (opcode values inside their masks, no field over the opcode, fields inside 64 bits);
// - hand-written words, worked out from 6.2 / 6.3 and the tables, decode to the right operation and operands: the Fermi source-1 kinds
//   (register, c[], c[] as source 2, 20-bit immediate) and 32-bit immediate forms, form B, the unit field choosing the operation; the SM 3.2
//   immediate and register / c[] forms with their operand orders and the 32-bit immediate form; the codegen forms (32-bit address atomics,
//   CCTL, the SM 2.x lock pair, BAR with its result register and immediates, the SM 3.2 bound TLD / TMML / TXD, local and shared LD / ST);
// - refusals: unknown opcodes, constants that do not hold, a source-1 kind or operand order the form does not take, a model the form is
//   not for, the wrong generation;
// - truncation of an instruction and of framed programs, every single-bit flip of encoder outputs on SM 2.0, 3.0 and 3.5, random words;
// - whole programs: Fermi with no framing, Kepler groups with their scheduling words (fixed bits, documented bytes, no dual issue twice).
// The encoders' own tests and the compiler's tests also run every word they produce through this decoder (FakeNvIsaDecodeCheck.hpp).
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "FakeNvIsaDecodeCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGf100 = gen(0x0c0);   // SM 2.0
static const Generation kGf119 = gen(0x0d9);   // SM 2.1
static const Generation kGk104 = gen(0x0e4);   // SM 3.0: the Fermi encodings, Kepler scheduling words
static const Generation kGk110 = gen(0x0f0);   // SM 3.5
static const Generation kGk20a = gen(0x0ea);   // SM 3.2
static const Generation kGm107 = gen(0x117);   // SM 5.0: not these decoders
static const Generation kNv50 = gen(0x050);

static bool has(const Decoded& d, const char* text) { return strstr(d.text.c_str(), text) != nullptr; }
static bool is(const Decoded& d, const char* instruction) { return d.entry != nullptr && strcmp(d.entry->instruction, instruction) == 0; }
static bool clean(const Decoded& d) { return d.unused[0] == 0 && d.unused[1] == 0; }

static DecodeStatus dec(const Generation& g, uint64_t bits, Decoded* out) {
  const uint32_t words[2] = {uint32_t(bits), uint32_t(bits >> 32)};
  return decode_instruction(ArrayView<const uint32_t>(words, 2), g, out);
}

// --- SM 2.x / 3.0 fields (6.2) --------------------------------------------------------------------------------------------------------------
enum : uint64_t { kFloat = 0, kDouble = 1, kImm32 = 2, kInt = 3, kMove = 4, kMem = 5, kTex = 6, kExec = 7 };
static constexpr uint64_t op20(uint64_t unit, uint64_t opcode) { return unit | (opcode << 58); }
static constexpr uint64_t kPt20 = 7ull << 10;
static constexpr uint64_t d20(uint64_t r) { return r << 14; }
static constexpr uint64_t a20(uint64_t r) { return r << 20; }
static constexpr uint64_t b20(uint64_t r) { return r << 26; }
static constexpr uint64_t c20(uint64_t r) { return r << 49; }
static constexpr uint64_t kind20(uint64_t k) { return k << 46; }

// --- SM 3.2 fields (6.3) --------------------------------------------------------------------------------------------------------------------
static constexpr uint64_t op32(uint64_t opcode) { return opcode << 52; }
static constexpr uint64_t kPt32 = 7ull << 18;
static constexpr uint64_t d32(uint64_t r) { return r << 2; }
static constexpr uint64_t a32(uint64_t r) { return r << 10; }
static constexpr uint64_t b32(uint64_t r) { return r << 23; }
static constexpr uint64_t c32(uint64_t r) { return r << 42; }
static constexpr uint64_t order32(uint64_t o) { return o << 62; }

static void test_tables() {
  for (const Encoder encoder : {Encoder::Sm20, Encoder::Sm32}) {
    const ArrayView<const DecodeEntry> entries = decode_entries(encoder);
    const ArrayView<const DecodeField> fields = decode_fields(encoder);
    CHECK(entries.size() > 80 && fields.size() > 400);
    bool ok = true;
    for (const DecodeEntry& e : entries) {
      ok &= (e.value[0] & ~e.mask[0]) == 0 && e.mask[1] == 0 && e.value[1] == 0;
      ok &= e.mask[0] != 0 && e.sm_lo < e.sm_hi;
      // The unit (2:0) or the form selector (1:0) is part of every opcode.
      ok &= encoder == Encoder::Sm20 ? (e.mask[0] & 7) == 7 : (e.mask[0] & 3) == 3;
      ok &= e.form == DecodeForm::None || (encoder == Encoder::Sm20 ? (e.form == DecodeForm::Sm20Slot || e.form == DecodeForm::Sm20Imm32)
                                                                     : (e.form == DecodeForm::Sm32AluImm || e.form == DecodeForm::Sm32AluReg));
      ok &= uint32_t{e.first_field} + e.field_count <= fields.size();
      for (uint32_t i = 0; i < e.field_count; ++i) {
        const DecodeField& f = fields[e.first_field + i];
        for (const DecodeRange& r : f.ranges) {
          ok &= r.width == 0 || uint32_t{r.lo} + r.width <= 64;
          for (uint32_t b = r.lo; b < uint32_t{r.lo} + r.width; ++b) ok &= ((e.mask[0] >> b) & 1) == 0;
        }
        ok &= f.sm_lo < f.sm_hi;
      }
    }
    CHECK(ok);
  }
  CHECK(decode_entries(Encoder::Nv50).size() == 0 && decode_fields(Encoder::Nv50).size() == 0);
}

// --- SM 2.x / 3.0 hand-written words --------------------------------------------------------------------------------------------------------

static void test_sm20_words() {
  Decoded d;
  // FADD R1, R2, R3: form A, unit Float, opcode 0x14, kind 0.
  const uint64_t fadd = op20(kFloat, 0x14) | kPt20 | d20(1) | a20(2) | b20(3);
  CHECK(dec(kGf100, fadd, &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) && strcmp(d.entry->condition, "otherwise") == 0);
  CHECK(has(d, "dst=R1") && has(d, "src0=R2") && has(d, "src1=R3") && d.form == 0);
  // Source 1 a constant-buffer word (kind 1): c[0x3][0x40] at 41:26 / 45:42; negate source 0 (bit 9); guard !P2.
  CHECK(dec(kGf119, op20(kFloat, 0x14) | (2ull << 10) | (1ull << 13) | d20(1) | a20(2) | kind20(1) | (0x40ull << 26) | (3ull << 42) | (1ull << 9),
            &d) == DecodeStatus::Ok &&
        is(d, "FAdd") && clean(d) && has(d, "src1=c[0x3][0x40]") && has(d, "@!P2") && has(d, "src0.neg=0x1"));
  // A 20-bit float immediate (kind 3): 2.0 keeps its top 20 bits, 0x40000; -2.0 sets the sign at 45.
  CHECK(dec(kGf100, op20(kFloat, 0x14) | kPt20 | d20(1) | a20(2) | kind20(3) | (0x40000ull << 26), &d) == DecodeStatus::Ok && clean(d) &&
        has(d, "src1=0x40000000"));
  CHECK(dec(kGf100, op20(kFloat, 0x14) | kPt20 | d20(1) | a20(2) | kind20(3) | (0x40000ull << 26) | (1ull << 45), &d) == DecodeStatus::Ok &&
        clean(d) && has(d, "src1=0xc0000000"));
  // An integer immediate sign-extends from 20 bits: IADD R1, R2, -1.
  CHECK(dec(kGf100, op20(kInt, 0x12) | kPt20 | d20(1) | a20(2) | kind20(3) | (0x7ffffull << 26) | (1ull << 45), &d) == DecodeStatus::Ok &&
        is(d, "IAdd2") && clean(d) && has(d, "src1=0xffffffff"));
  // FADD32I: unit Imm32, opcode 0xa, the immediate at 57:26.
  CHECK(dec(kGf100, op20(kImm32, 0xa) | kPt20 | d20(4) | a20(5) | (0x3f800001ull << 26), &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) &&
        has(d, "src1=0x3f800001") && strcmp(d.entry->condition, "if src1 is a 32-bit immediate that does not fit 20 bits") == 0);
  // FFMA R1, R2, R5, c[0x1][0x20]: kind 2 puts the constant in the source-1 slot and source 1 in 54:49.
  CHECK(dec(kGf100, op20(kFloat, 0xc) | kPt20 | d20(1) | a20(2) | kind20(2) | (0x20ull << 26) | (1ull << 42) | c20(5), &d) == DecodeStatus::Ok &&
        is(d, "FFma") && clean(d) && has(d, "src1=R5") && has(d, "src2=c[0x1][0x20]"));
  // FFMA with three registers reads source 2 at 54:49.
  CHECK(dec(kGf100, op20(kFloat, 0xc) | kPt20 | d20(1) | a20(2) | b20(3) | c20(4), &d) == DecodeStatus::Ok && clean(d) && has(d, "src2=R4"));
  // FMNMX has no source 2: kind 2 is not one of its forms.
  CHECK(dec(kGf100, op20(kFloat, 0x2) | kPt20 | d20(1) | a20(2) | kind20(2) | (7ull << 49), &d) == DecodeStatus::BadField);
  // The unit chooses the operation: opcode 0x14 is IMUL on unit Int.
  CHECK(dec(kGf100, op20(kInt, 0x14) | kPt20 | d20(1) | a20(2) | b20(3), &d) == DecodeStatus::Ok && is(d, "IMul") && clean(d));
  // Form B: MOV R1, R2 takes its source in the source-1 slot; source 0 (25:20) is not part of the form.
  CHECK(dec(kGf100, op20(kMove, 0xa) | kPt20 | d20(1) | b20(2) | (0xfull << 5), &d) == DecodeStatus::Ok && is(d, "Mov") && clean(d) &&
        has(d, "src1=R2"));
  CHECK(dec(kGf100, op20(kMove, 0xa) | kPt20 | d20(1) | b20(2) | a20(3), &d) == DecodeStatus::Ok && d.unused[0] == a20(3));
  // MOV32I (form B on unit Imm32).
  CHECK(dec(kGf100, op20(kImm32, 0x6) | kPt20 | d20(7) | (0x12345678ull << 26) | (0xfull << 5), &d) == DecodeStatus::Ok && is(d, "Mov") &&
        clean(d) && has(d, "src1=0x12345678"));
  // ISETP P2, R1, R3 (no destination register: the predicate rows at 19:17 and 16:14).
  CHECK(dec(kGf100, op20(kInt, 0x6) | kPt20 | (2ull << 17) | (7ull << 14) | a20(1) | b20(3) | (7ull << 49) | (2ull << 55), &d) == DecodeStatus::Ok &&
        is(d, "ISetP") && clean(d) && has(d, "dst=0x2"));
  // ISETP's unused predicate destination must be PT.
  CHECK(dec(kGf100, op20(kInt, 0x6) | kPt20 | (2ull << 17) | (3ull << 14) | a20(1) | b20(3) | (7ull << 49) | (2ull << 55), &d) ==
        DecodeStatus::BadField);
  // A table's constants: MUFU's bit 5 is false.
  CHECK(dec(kGf100, op20(kFloat, 0x32) | kPt20 | d20(1) | a20(2) | (4ull << 26), &d) == DecodeStatus::Ok && is(d, "MuFu") && has(d, "op=Rcp"));
  CHECK(dec(kGf100, op20(kFloat, 0x32) | kPt20 | d20(1) | a20(2) | (4ull << 26) | (1ull << 5), &d) == DecodeStatus::BadField);
  // An enumeration value the table does not list (MUFU op 8).
  CHECK(dec(kGf100, op20(kFloat, 0x32) | kPt20 | d20(1) | a20(2) | (8ull << 26), &d) == DecodeStatus::BadField);
  // No opcode row: unit Exec, opcode 0x3f.
  CHECK(dec(kGf100, op20(kExec, 0x3f) | kPt20, &d) == DecodeStatus::Invalid);
  // EXIT (unit Exec, 0x20, 8:5 = 0xf) and NOP (unit Move, 0x10).
  CHECK(dec(kGf100, op20(kExec, 0x20) | kPt20 | (0xfull << 5), &d) == DecodeStatus::Ok && is(d, "Exit") && clean(d));
  CHECK(dec(kGf100, op20(kMove, 0x10) | kPt20 | (0xfull << 5), &d) == DecodeStatus::Ok && is(d, "Nop") && clean(d));
  // The wrong generation.
  CHECK(sm20_decode(ArrayView<const uint32_t>(nullptr, 0), kGk110, &d) == DecodeStatus::WrongGeneration);
  CHECK(sm20_decode(ArrayView<const uint32_t>(nullptr, 0), kGm107, &d) == DecodeStatus::WrongGeneration);
  CHECK(decode_instruction(ArrayView<const uint32_t>(nullptr, 0), kNv50, &d) == DecodeStatus::WrongGeneration);
}

// The forms the encoder takes from the NVC0 codegen tables.
static void test_sm20_codegen_forms() {
  Decoded d;
  // ATOM.ADD.U32 with a 32-bit address: codegen's bit 58 clear (NAK's opcode 0x11 has it set).
  const uint64_t atom = op20(kMem, 0x14) | kPt20 | d20(3) | a20(2) | (0x10ull << 26) | (1ull << 43) | c20(63);
  CHECK(dec(kGf100, atom, &d) == DecodeStatus::Ok && is(d, "Atom") && clean(d));
  CHECK(dec(kGf100, atom | (1ull << 58), &d) == DecodeStatus::Ok && is(d, "Atom") && clean(d));
  // CCTL.IVALL global (codegen opcode 0x26) and shared (0x34); the 64-bit address bit 58.
  CHECK(dec(kGf100, op20(kMem, 0x26) | kPt20 | (6ull << 5) | d20(63) | a20(2) | (2ull << 28), &d) == DecodeStatus::Ok && is(d, "CCtl") && clean(d) &&
        strcmp(d.entry->condition, "if matches!(mem_space, Global(_))") == 0 && has(d, "op=IVAll"));
  CHECK(dec(kGf100, op20(kMem, 0x34) | kPt20 | (9ull << 5) | d20(63) | a20(2) | (2ull << 28), &d) == DecodeStatus::Ok && is(d, "CCtl") && clean(d) &&
        strcmp(d.entry->condition, "otherwise") == 0);
  // The shared form's offset is 49:28: bit 55 is no field of it.
  CHECK(dec(kGf100, op20(kMem, 0x34) | kPt20 | (9ull << 5) | d20(63) | a20(2) | (1ull << 55), &d) == DecodeStatus::Ok && d.unused[0] == 1ull << 55);
  // The SM 2.x lock pair (codegen 0x31 with its predicate at 52:50, 0x33) only below SM 3.0; NAK's forms (0x2a, 0x2e) on SM 3.0.
  const uint64_t lock = op20(kMem, 0x31) | kPt20 | d20(1) | a20(2) | (4ull << 5) | (1ull << 50);
  CHECK(dec(kGf100, lock, &d) == DecodeStatus::Ok && is(d, "LdSharedLock") && clean(d) && has(d, "locked=0x1"));
  CHECK(dec(kGk104, lock, &d) != DecodeStatus::Ok || !is(d, "LdSharedLock"));
  CHECK(dec(kGf119, op20(kMem, 0x33) | kPt20 | d20(1) | a20(2) | (4ull << 26), &d) == DecodeStatus::Ok && is(d, "StSCheckUnlock") && clean(d));
  CHECK(dec(kGk104, op20(kMem, 0x2a) | kPt20 | d20(1) | a20(2) | (4ull << 5) | (3ull << 8) | (1ull << 58), &d) == DecodeStatus::Ok &&
        is(d, "LdSharedLock") && clean(d));
  // BAR.SYNC 0 (NAK: every constant), BAR.RED.POPC R1 with immediates (codegen: result register, immediate id and count, 12-bit count).
  const uint64_t bar = op20(kMove, 0x14) | kPt20 | a20(63) | b20(63) | (7ull << 49) | (7ull << 53);
  CHECK(dec(kGf100, bar, &d) == DecodeStatus::Ok && is(d, "Bar") && clean(d));
  const uint64_t red = op20(kMove, 0x14) | kPt20 | d20(1) | a20(3) | (1ull << 47) | b20(0x3f) | (0x3full << 32) | (1ull << 46) | (2ull << 49) |
                       (7ull << 53);
  CHECK(dec(kGf100, red, &d) == DecodeStatus::Ok && is(d, "Bar") && clean(d) && has(d, "subOp=Sync"));
  CHECK(dec(kGf100, red | (2ull << 5), &d) == DecodeStatus::Ok && has(d, "subOp=RedOr") && clean(d));
  // A sub-operation codegen never writes (3) is refused.
  CHECK(dec(kGf100, red | (3ull << 5), &d) == DecodeStatus::BadField);
  // IPA with codegen's saturate (5) and index register (25:20).
  CHECK(dec(kGf100, op20(kFloat, 0x30) | kPt20 | (1ull << 5) | (1ull << 6) | (1ull << 8) | d20(1) | a20(4) | b20(3) | c20(63) | (0x40ull << 32),
            &d) == DecodeStatus::Ok &&
        is(d, "Ipa") && clean(d));
  // SULDGA with the format in c[] (39:26, 44:40, bit 53).
  CHECK(dec(kGk104, op20(kMem, 0x35) | kPt20 | (4ull << 5) | d20(1) | a20(2) | (0x10ull << 26) | (2ull << 40) | (1ull << 53) | (7ull << 49), &d) ==
            DecodeStatus::Ok &&
        is(d, "SuLdGa") && clean(d));
}

// --- SM 3.2 hand-written words --------------------------------------------------------------------------------------------------------------

static void test_sm32_words() {
  Decoded d;
  // FADD R1, R2, R3: the register / c[] opcode 0x22c, selector 2, order 3 (three registers).
  const uint64_t fadd = op32(0x22c) | order32(3) | 2 | kPt32 | d32(1) | a32(2) | b32(3);
  CHECK(dec(kGk110, fadd, &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) && has(d, "src1=R3") && has(d, "dst=R1"));
  CHECK(dec(kGk20a, fadd, &d) == DecodeStatus::Ok && is(d, "FAdd"));
  // c[0x2][0x40]: order 1, offset / 4 at 36:23, the buffer at 41:37.
  CHECK(dec(kGk110, op32(0x22c) | order32(1) | 2 | kPt32 | d32(1) | a32(2) | b32(0x10) | (2ull << 37), &d) == DecodeStatus::Ok && is(d, "FAdd") &&
        clean(d) && has(d, "src1=c[0x2][0x40]"));
  // Order 2 (c[] as source 2) needs a source 2; order 0 is no order.
  CHECK(dec(kGk110, op32(0x22c) | order32(2) | 2 | kPt32 | d32(1) | a32(2) | b32(0x10), &d) == DecodeStatus::BadField);
  CHECK(dec(kGk110, op32(0x22c) | order32(0) | 2 | kPt32 | d32(1) | a32(2) | b32(3), &d) != DecodeStatus::Ok || !is(d, "FAdd"));
  // FFMA R1, R2, R5, c[0x1][0x20]: order 2, source 1 at 49:42.
  CHECK(dec(kGk110, op32(0x0c0) | order32(2) | 2 | kPt32 | d32(1) | a32(2) | b32(8) | (1ull << 37) | c32(5), &d) == DecodeStatus::Ok &&
        is(d, "FFma") && clean(d) && has(d, "src1=R5") && has(d, "src2=c[0x1][0x20]"));
  // The immediate form: opcode 0xc2c, selector 1, 19 bits at 41:23 and the sign at 59 (2.0 and -2.0).
  CHECK(dec(kGk110, op32(0xc2c) | 1 | kPt32 | d32(1) | a32(2) | (0x40000ull << 23), &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) &&
        has(d, "src1=0x40000000"));
  CHECK(dec(kGk110, op32(0xc2c) | 1 | kPt32 | d32(1) | a32(2) | (0x40000ull << 23) | (1ull << 59), &d) == DecodeStatus::Ok && is(d, "FAdd") &&
        clean(d) && has(d, "src1=0xc0000000"));
  // The immediate opcode with the register selector is no form of FADD.
  CHECK(dec(kGk110, op32(0xc2c) | 2 | kPt32 | d32(1) | a32(2), &d) != DecodeStatus::Ok || !is(d, "FAdd"));
  // FADD32I: opcode 0x400, selector 0, the immediate at 54:23.
  CHECK(dec(kGk110, op32(0x400) | kPt32 | d32(1) | a32(2) | (0x3f800001ull << 23), &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) &&
        has(d, "imm32=0x3f800001"));
  // Guard !P3 at 20:18 / 21.
  CHECK(dec(kGk110, (fadd & ~kPt32) | (3ull << 18) | (1ull << 21), &d) == DecodeStatus::Ok && has(d, "@!P3"));
  // FSETP P1, R2, R3: no destination register; the unused predicate destination must be PT.
  const uint64_t fsetp = op32(0x1d8) | order32(3) | 2 | kPt32 | (7ull << 2) | (1ull << 5) | a32(2) | b32(3) | (7ull << 42) | (1ull << 51);
  CHECK(dec(kGk110, fsetp, &d) == DecodeStatus::Ok && is(d, "FSetP") && clean(d));
  CHECK(dec(kGk110, (fsetp & ~(7ull << 2)) | (2ull << 2), &d) != DecodeStatus::Ok || !is(d, "FSetP"));
  // MUFU.RCP (single form, selector 2) and an op value the table does not list.
  CHECK(dec(kGk110, op32(0x840) | 2 | kPt32 | d32(1) | a32(2) | (4ull << 23), &d) == DecodeStatus::Ok && is(d, "MuFu") && has(d, "op=Rcp") && clean(d));
  CHECK(dec(kGk110, op32(0x840) | 2 | kPt32 | d32(1) | a32(2) | (9ull << 23), &d) == DecodeStatus::BadField);
  CHECK(sm32_decode(ArrayView<const uint32_t>(nullptr, 0), kGf100, &d) == DecodeStatus::WrongGeneration);
  CHECK(sm32_decode(ArrayView<const uint32_t>(nullptr, 0), kGk104, &d) == DecodeStatus::WrongGeneration);
}

static void test_sm32_codegen_forms() {
  Decoded d;
  // LD local (codegen 0x7a0) and shared (0x7a4); ST local (0x7a8) and shared (0x7ac).
  CHECK(dec(kGk110, op32(0x7a0) | kPt32 | 2 | d32(1) | a32(2) | (0xfffff8ull << 23) | (3ull << 47), &d) == DecodeStatus::Ok && is(d, "Ld") && clean(d));
  CHECK(dec(kGk110, op32(0x7a4) | kPt32 | 2 | d32(4) | a32(2) | (0x100ull << 23) | (6ull << 51), &d) == DecodeStatus::Ok && is(d, "Ld") && clean(d));
  CHECK(dec(kGk110, op32(0x7a8) | kPt32 | 2 | d32(6) | a32(2) | (4ull << 23) | (5ull << 51), &d) == DecodeStatus::Ok && is(d, "St") && clean(d));
  CHECK(dec(kGk110, op32(0x7ac) | kPt32 | 2 | d32(1) | a32(2) | (2ull << 51), &d) == DecodeStatus::Ok && is(d, "St") && clean(d));
  // The bound TLD (codegen: opcode 0x700, selector 2, the index from 45) and TMML (0x768, index from 41).
  const uint64_t common = kPt32 | (2ull << 32) | (0xfull << 34) | (2ull << 38);
  CHECK(dec(kGk110, op32(0x700) | 2 | common | d32(0) | a32(4) | b32(6) | (8191ull << 45), &d) == DecodeStatus::Ok && is(d, "Tld") && clean(d));
  CHECK(dec(kGk110, op32(0x768) | 2 | common | d32(0) | a32(2) | b32(255) | (7ull << 41), &d) == DecodeStatus::Ok && is(d, "Tmml") && clean(d));
  // BAR.RED.AND with immediate id and 12-bit count (bits 8:0 at 31:23, 11:9 at 34:32); BAR.SYNC 0 as NAK writes it.
  const uint64_t red = op32(0x854) | 2 | kPt32 | a32(15) | (1ull << 47) | (0x1ffull << 23) | (7ull << 32) | (1ull << 46) | (1ull << 36) | (1ull << 38) |
                       (2ull << 42) | (1ull << 45);
  CHECK(dec(kGk110, red, &d) == DecodeStatus::Ok && is(d, "Bar") && clean(d) && has(d, "subOp=RedAnd"));
  CHECK(dec(kGk110, red ^ (1ull << 38), &d) == DecodeStatus::Ok && has(d, "subOp=RedPopc"));
  CHECK(dec(kGk110, red | (1ull << 37), &d) == DecodeStatus::BadField);   // sub-operation 0x0e: none
  CHECK(dec(kGk110, op32(0x854) | 2 | kPt32 | a32(255) | b32(255) | (7ull << 42), &d) == DecodeStatus::Ok && is(d, "Bar") && clean(d));
  // IPA with codegen's index register (17:10) and saturate (50).
  CHECK(dec(kGk110, op32(0x748) | kPt32 | 2 | d32(1) | c32(255) | b32(5) | (0x84ull << 31) | a32(3) | (1ull << 50) | (1ull << 51) | (1ull << 53),
            &d) == DecodeStatus::Ok &&
        is(d, "Ipa") && clean(d));
}

// --- truncation -------------------------------------------------------------------------------------------------------------------------

static void test_truncation() {
  Decoded d;
  const uint32_t words[2] = {0x00005c00u, 0x50000000u};
  for (uint64_t n = 0; n < 2; ++n) {
    CHECK(sm20_decode(ArrayView<const uint32_t>(words, n), kGf100, &d) == DecodeStatus::Truncated);
    CHECK(sm32_decode(ArrayView<const uint32_t>(words, n), kGk110, &d) == DecodeStatus::Truncated);
    CHECK(decode_instruction(ArrayView<const uint32_t>(words, n), kGk104, &d) == DecodeStatus::Truncated);
  }
}

// --- bit flips ----------------------------------------------------------------------------------------------------------------------------

// For every single-bit flip of `original` (which decodes cleanly): no crash; a flip of a bit the decoder had not read is reported unused
// whenever the same operation decodes again; a flip of a matched opcode bit never decodes as the same opcode row.
static void flip_all(const Generation& g, const InstructionBits& original, int line) {
  Decoded base;
  if (dec(g, original.low(), &base) != DecodeStatus::Ok || !clean(base)) {
    printf("FAILED line %d: the original %016llx does not decode cleanly: %s\n", line, static_cast<unsigned long long>(original.low()),
           base.text.c_str());
    ++g_failed;
    return;
  }
  for (uint32_t b = 0; b < 64; ++b) {
    const uint64_t w = original.low() ^ (uint64_t{1} << b);
    Decoded d;
    const DecodeStatus s = dec(g, w, &d);
    const bool was_used = ((base.used[0] >> b) & 1) != 0;
    const bool opcode_bit = ((base.entry->mask[0] >> b) & 1) != 0;
    bool ok = true;
    if (s == DecodeStatus::Ok && d.entry == base.entry && !was_used) ok = ((d.unused[0] >> b) & 1) != 0;
    if (opcode_bit) ok = ok && !(s == DecodeStatus::Ok && d.entry == base.entry);
    if (!ok) {
      printf("FAILED line %d: flip of bit %u: status %d, %s\n", line, b, static_cast<int>(s), d.text.c_str());
      ++g_failed;
      return;
    }
  }
}
#define FLIP_ALL(g, i) flip_all(g, i, __LINE__)

template <typename Op>
static InstructionBits enc20(const Generation& g, const Op& op) {
  InstructionBits i(64);
  CHECK(Sm20Encoder(g).encode(op, &i) == Sm20Status::Ok);
  return i;
}
template <typename Op>
static InstructionBits enc32(const Generation& g, const Op& op) {
  InstructionBits i(64);
  CHECK(Sm32Encoder(g).encode(op, &i) == Sm32Status::Ok);
  return i;
}

static void test_bit_flips() {
  Sm50FFma ffma;
  ffma.dst = Sm70Dst::r(1);
  ffma.src0 = Sm70Src::r(2).negated();
  ffma.src1 = Sm70Src::cbuf(1, 0x20);
  ffma.src2 = Sm70Src::r(4);
  ffma.saturate = true;
  Sm50FAdd fadd;
  fadd.dst = Sm70Dst::r(1);
  fadd.src0 = Sm70Src::r(2);
  fadd.src1 = Sm70Src::immediate(0x40000000);
  Sm50FAdd fadd32;
  fadd32.dst = Sm70Dst::r(1);
  fadd32.src0 = Sm70Src::r(2);
  fadd32.src1 = Sm70Src::immediate(0x3f800001);
  Sm50ISetP isetp;
  isetp.dst = 2;
  isetp.src0 = Sm70Src::r(1);
  isetp.src1 = Sm70Src::immediate(7);
  isetp.cmp = Sm70IntCmp::Lt;
  Sm32Ld ld;
  ld.dst = Sm70Dst::r(2);
  ld.address.addr = Sm70Src::r(4);
  ld.address.offset = 0x40;
  Sm50Atom atom;
  atom.dst = Sm70Dst::r(5);
  atom.address.addr = Sm70Src::r(6);
  atom.data = Sm70Src::r(8);
  Sm50Mov mov;
  mov.dst = Sm70Dst::r(3);
  mov.src = Sm70Src::cbuf(0, 0x10);
  Sm50Branch bra;
  bra.offset = 0x40;
  for (const Generation* g : {&kGf100, &kGk104}) {
    FLIP_ALL(*g, enc20(*g, ffma));
    FLIP_ALL(*g, enc20(*g, fadd));
    FLIP_ALL(*g, enc20(*g, fadd32));
    FLIP_ALL(*g, enc20(*g, isetp));
    FLIP_ALL(*g, enc20(*g, ld));
    FLIP_ALL(*g, enc20(*g, atom));
    FLIP_ALL(*g, enc20(*g, mov));
    FLIP_ALL(*g, enc20(*g, bra));
  }
  for (const Generation* g : {&kGk110, &kGk20a}) {
    FLIP_ALL(*g, enc32(*g, ffma));
    FLIP_ALL(*g, enc32(*g, fadd));
    FLIP_ALL(*g, enc32(*g, fadd32));
    FLIP_ALL(*g, enc32(*g, isetp));
    FLIP_ALL(*g, enc32(*g, ld));
    FLIP_ALL(*g, enc32(*g, atom));
    FLIP_ALL(*g, enc32(*g, mov));
    FLIP_ALL(*g, enc32(*g, bra));
  }
}

// --- random words -----------------------------------------------------------------------------------------------------------------------

static void test_random_words() {
  uint64_t state = 0x2545f4914f6cdd1dull;
  auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  uint32_t decoded20 = 0, decoded32 = 0;
  Decoded d;
  for (uint32_t i = 0; i < 30000; ++i) {
    const uint64_t w = next();
    if (dec(i % 2 == 0 ? kGf100 : kGk104, w, &d) == DecodeStatus::Ok) ++decoded20;
    if (dec(i % 2 == 0 ? kGk110 : kGk20a, w, &d) == DecodeStatus::Ok) ++decoded32;
    // A real opcode with random operands: FFMA on both.
    if (dec(kGf119, (w & ~(0x3full << 58) & ~7ull) | op20(kFloat, 0xc), &d) == DecodeStatus::Ok) ++decoded20;
    if (dec(kGk110, (w & ~(0x3ffull << 52) & ~3ull) | op32(0x0c0) | 2, &d) == DecodeStatus::Ok) ++decoded32;
  }
  CHECK(decoded20 > 0 && decoded32 > 0);   // some random words are instructions; none crashed
}

// --- whole programs ---------------------------------------------------------------------------------------------------------------------

static void words_of(ArrayView<const uint64_t> code, uint32_t* words) {
  for (uint64_t i = 0; i < code.size(); ++i) {
    words[2 * i] = uint32_t(code[i]);
    words[2 * i + 1] = uint32_t(code[i] >> 32);
  }
}

static void test_programs() {
  Sm50FAdd add;
  add.dst = Sm70Dst::r(1);
  add.src0 = Sm70Src::r(2);
  add.src1 = Sm70Src::r(3);
  uint32_t offset = 0;
  bool unused = false;
  // Fermi: instructions with nothing between them.
  {
    const uint64_t code[3] = {enc20(kGf100, add).low(), enc20(kGf100, Sm50Nop{}).low(), enc20(kGf100, Sm50Flow{}).low()};
    uint32_t words[6];
    words_of(ArrayView<const uint64_t>(code, 3), words);
    CHECK(validate_program(ArrayView<const uint32_t>(words, 6), kGf100, &offset, &unused) == DecodeStatus::Ok && !unused);
    CHECK(validate_program(ArrayView<const uint32_t>(words, 5), kGf100, &offset, &unused) == DecodeStatus::Truncated && offset == 16);
    words[3] |= 1u << 26;   // bit 58 of the NOP: opcode 0x10 becomes 0x11 (no row on unit Move)
    CHECK(validate_program(ArrayView<const uint32_t>(words, 6), kGf100, &offset, &unused) != DecodeStatus::Ok && offset == 8);
    words_of(ArrayView<const uint64_t>(code, 3), words);
    words[0] |= 1u << 22;   // the FADD's source 0 becomes R6: still clean
    CHECK(validate_program(ArrayView<const uint32_t>(words, 6), kGf100, &offset, &unused) == DecodeStatus::Ok && !unused);
    words_of(ArrayView<const uint64_t>(code, 3), words);
    words[1] |= 1u << 16;   // bit 48 of the FADD: no field
    CHECK(validate_program(ArrayView<const uint32_t>(words, 6), kGf100, &offset, &unused) == DecodeStatus::Ok && unused && offset == 0);
  }
  // Kepler: groups of a scheduling word and seven instructions, on SM 3.0 (the Fermi encodings) and SM 3.5.
  for (const Generation* g : {&kGk104, &kGk110}) {
    const bool sm30 = g->encoder == Encoder::Sm20;
    const uint64_t a = sm30 ? enc20(*g, add).low() : enc32(*g, add).low();
    const uint64_t e = sm30 ? enc20(*g, Sm50Flow{}).low() : enc32(*g, Sm50Flow{}).low();
    const uint64_t n = sm30 ? enc20(*g, Sm50Nop{}).low() : enc32(*g, Sm50Nop{}).low();
    const uint64_t instructions[9] = {a, a, a, a, a, a, a, a, e};
    uint8_t bytes[9];
    for (uint8_t& b : bytes) CHECK(kepler_stall_byte(4, false, &b));
    bytes[1] = kKeplerDualIssue;
    bytes[3] = kKeplerTexBar;
    bytes[4] = kKeplerLongWait;
    uint64_t framed[16];
    uint64_t written = 0;
    CHECK(kepler_frame(g->framing, ArrayView<const uint64_t>(instructions, 9), ArrayView<const uint8_t>(bytes, 9), n, ArrayView<uint64_t>(framed, 16),
                       &written) &&
          written == 16);
    uint32_t words[32];
    words_of(ArrayView<const uint64_t>(framed, 16), words);
    CHECK(validate_program(ArrayView<const uint32_t>(words, 32), *g, &offset, &unused) == DecodeStatus::Ok && !unused);
    // Every shorter program is cut inside a group.
    for (uint64_t k = 1; k < 32; ++k) {
      if (k == 16) continue;
      const DecodeStatus s = validate_program(ArrayView<const uint32_t>(words, k), *g, &offset, &unused);
      CHECK(s == DecodeStatus::Truncated && offset == (k / 16) * 64);
    }
    // A scheduling word with a fixed bit changed, an undocumented byte (0x80), dual issue on two instructions in a row.
    const uint32_t first = sm30 ? 4 : 2;
    const uint64_t sched = framed[8];
    const uint64_t variants[3] = {sched ^ (sm30 ? 1ull : 1ull << 62), (sched & ~(0xffull << first)) | (0x80ull << first),
                                  (sched & ~(0xffffull << first)) | (uint64_t{kKeplerDualIssue} << first) | (uint64_t{kKeplerDualIssue} << (first + 8))};
    for (const uint64_t v : variants) {
      uint64_t bad[16];
      memcpy(bad, framed, sizeof(bad));
      bad[8] = v;
      words_of(ArrayView<const uint64_t>(bad, 16), words);
      CHECK(validate_program(ArrayView<const uint32_t>(words, 32), *g, &offset, &unused) == DecodeStatus::BadField && offset == 64);
    }
    // Dual issue across a group boundary: the last byte of group one and the first of group two.
    {
      uint64_t bad[16];
      memcpy(bad, framed, sizeof(bad));
      bad[0] = (bad[0] & ~(0xffull << (first + 48))) | (uint64_t{kKeplerDualIssue} << (first + 48));
      bad[8] = (bad[8] & ~(0xffull << first)) | (uint64_t{kKeplerDualIssue} << first);
      words_of(ArrayView<const uint64_t>(bad, 16), words);
      CHECK(validate_program(ArrayView<const uint32_t>(words, 32), *g, &offset, &unused) == DecodeStatus::BadField && offset == 64);
    }
    // An instruction bit no table reads (bit 48 of the first FADD on SM 3.0; bit 31 of the register form on SM 3.5), reported at its offset.
    words_of(ArrayView<const uint64_t>(framed, 16), words);
    words[sm30 ? 3 : 2] |= sm30 ? 1u << 16 : 1u << 31;
    CHECK(validate_program(ArrayView<const uint32_t>(words, 32), *g, &offset, &unused) == DecodeStatus::Ok && unused && offset == 8);
    // The scheduling words of the other Kepler framing are refused.
    const Generation& other = sm30 ? kGk110 : kGk104;
    uint64_t foreign = 0;
    const uint8_t stall[1] = {0x23};
    CHECK(kepler_sched_word(other.framing, ArrayView<const uint8_t>(stall, 1), &foreign));
    uint64_t bad[16];
    memcpy(bad, framed, sizeof(bad));
    bad[0] = foreign;
    words_of(ArrayView<const uint64_t>(bad, 16), words);
    CHECK(validate_program(ArrayView<const uint32_t>(words, 32), *g, &offset, &unused) == DecodeStatus::BadField && offset == 0);
  }
  // The scheduling bytes the document gives a meaning.
  uint32_t known = 0;
  for (uint32_t b = 0; b < 256; ++b) known += kepler_byte_known(static_cast<uint8_t>(b)) ? 1 : 0;
  CHECK(known == 32 + 32 + 3 && kepler_byte_known(0x20) && kepler_byte_known(0x5f) && kepler_byte_known(0xc2) && !kepler_byte_known(0x80) &&
        !kepler_byte_known(0x01) && !kepler_byte_known(0x60));
  CHECK(validate_program(ArrayView<const uint32_t>(nullptr, 0), kNv50, &offset, &unused) == DecodeStatus::WrongGeneration);
  CHECK(validate_program(ArrayView<const uint32_t>(nullptr, 0), kGk110, &offset, &unused) == DecodeStatus::Ok);
}

int main() {
  test_tables();
  test_sm20_words();
  test_sm20_codegen_forms();
  test_sm32_words();
  test_sm32_codegen_forms();
  test_truncation();
  test_bit_flips();
  test_random_words();
  test_programs();
  if (g_failed == 0) {
    printf("NvIsaSm20DecoderTest: all passed\n");
    return 0;
  }
  printf("NvIsaSm20DecoderTest: %d failed\n", g_failed);
  return 1;
}
