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

// Host test of the SM 5.x/6.x and SM 7.0+ decoders and validators (NvIsaDecoder.hpp), built from the NAK tables of
// docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md and ShaderIsa.Sm70Volta.md by generate_decoders.py:
// - the generated tables are consistent (opcode values inside their masks, fields inside the instruction, shader-model ranges ordered);
// - hand-written words, worked out from the tables, decode to the right operation, form and operands: the ALU forms 1-7, the uniform
//   datapath, the operations that share an opcode (IADD3 / IADD3.X, OUT / OUT.FINAL, LDC's uniform forms), shader-model gating (bindless TEX
//   on SM 10.0, LDG with a uniform address from SM 7.3, 8-bit uniform registers from SM 10.0, the SM 12.x control bits);
// - refusals: unknown opcodes, constants that do not hold, an ALU form the operation does not take, barrier index 6, the wrong generation;
// - truncation: every short prefix of an instruction and of a program;
// - every single-bit flip of a set of encoder outputs (SM 7.0 to 12.0, SM 5.0 and 6.x): a bit the decoder had not read is reported as
//   unused when the same operation decodes again, and a flipped opcode bit never decodes as the same operation;
// - random words never crash the decoder (ASan / UBSan), and whole framed programs validate, with the failing offset reported.
// The encoders' own tests and the compilers' tests also run every word they produce through this decoder (FakeNvIsaDecodeCheck.hpp).
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "FakeNvIsaDecodeCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGm107 = gen(0x117);      // SM 5.0
static const Generation kGp104 = gen(0x134);      // SM 6.1
static const Generation kVolta = gen(0x140);      // SM 7.0
static const Generation kTuring = gen(0x162);     // SM 7.5
static const Generation kAmpere = gen(0x172);     // SM 8.6
static const Generation kHopper = gen(0x180);     // SM 9.0
static const Generation kBlackwellA = gen(0x1a0); // SM 10.0
static const Generation kBlackwellB = gen(0x1b0); // SM 12.0
static const Generation kNv50 = gen(0x050);       // NV50: its own decoder (NvIsaNv50Decoder.hpp)

static bool has(const Decoded& d, const char* text) { return strstr(d.text.c_str(), text) != nullptr; }
static bool is(const Decoded& d, const char* instruction) { return d.entry != nullptr && strcmp(d.entry->instruction, instruction) == 0; }

static DecodeStatus d70(const Generation& g, uint64_t low, uint64_t high, Decoded* out) {
  const uint32_t words[4] = {uint32_t(low), uint32_t(low >> 32), uint32_t(high), uint32_t(high >> 32)};
  return sm70_decode(ArrayView<const uint32_t>(words, 4), g, out);
}
static DecodeStatus d50(const Generation& g, uint64_t bits, Decoded* out) {
  const uint32_t words[2] = {uint32_t(bits), uint32_t(bits >> 32)};
  return sm50_decode(ArrayView<const uint32_t>(words, 2), g, out);
}
static bool clean(const Decoded& d) { return (d.unused[0] | d.unused[1]) == 0; }

static void test_tables() {
  for (const Encoder encoder : {Encoder::Sm70, Encoder::Sm50}) {
    const ArrayView<const DecodeEntry> entries = decode_entries(encoder);
    const ArrayView<const DecodeField> fields = decode_fields(encoder);
    CHECK(entries.size() > 150 && fields.size() > 1000);
    const uint32_t bits = encoder == Encoder::Sm70 ? 128 : 64;
    bool ok = true;
    for (const DecodeEntry& e : entries) {
      ok &= (e.value[0] & ~e.mask[0]) == 0 && (e.value[1] & ~e.mask[1]) == 0;
      ok &= (e.mask[0] | e.mask[1]) != 0;
      ok &= e.sm_lo < e.sm_hi;
      ok &= uint32_t{e.first_field} + e.field_count <= fields.size();
      if (bits == 64) ok &= e.mask[1] == 0 && e.form == DecodeForm::None;
      for (uint32_t i = 0; i < e.field_count; ++i) {
        const DecodeField& f = fields[e.first_field + i];
        for (const DecodeRange& r : f.ranges) ok &= r.width == 0 || (r.width <= 64 && uint32_t{r.lo} + r.width <= bits);
        ok &= f.sm_lo < f.sm_hi;
        // No field writes over the bits the entry matches as its opcode.
        for (const DecodeRange& r : f.ranges) {
          for (uint32_t b = r.lo; b < uint32_t{r.lo} + r.width; ++b) ok &= ((e.mask[b / 64] >> (b % 64)) & 1) == 0;
        }
      }
    }
    CHECK(ok);
  }
  CHECK(decode_entries(Encoder::Nv50).size() == 0 && decode_fields(Encoder::Nv50).size() == 0);
}

// --- SM 7.0+ hand-written words -----------------------------------------------------------------------------------------------------------

static void test_sm70_words() {
  Decoded d;
  // FFMA R1, R2, R3, R4 (form 1): opcode 0x023 | 1 << 9, guard PT (14:12 = 7), dst 23:16, src0 31:24, src1 39:32, src2 71:64.
  CHECK(d70(kVolta, 0x0000000302017223ull, 0x4, &d) == DecodeStatus::Ok);
  CHECK(is(d, "FFma") && d.form == 1 && clean(d));
  CHECK(has(d, "dst=R1") && has(d, "src0=R2") && has(d, "src1=R3") && has(d, "src2=R4") && d.text_complete);
  // The same with -|R2| (neg 72, abs 73) and a guard !P3 (14:12 = 3, 15 = 1).
  CHECK(d70(kVolta, 0x000000030201b223ull, 0x4 | (3ull << 8), &d) == DecodeStatus::Ok && clean(d));
  CHECK(has(d, "@!P3") && has(d, "src0=-|R2|"));
  // Form 2: FFMA R1, R2, R3, 1.0 - the immediate at 63:32, source 1 moved to 71:64.
  CHECK(d70(kVolta, 0x3f80000002017423ull, 0x3, &d) == DecodeStatus::Ok && d.form == 2 && clean(d));
  CHECK(has(d, "src2=0x3f800000") && has(d, "src1=R3"));
  // IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28] (form 3).
  CHECK(d70(kVolta, 0x00000a00ff017624ull, 0x00000000000e00ffull, &d) == DecodeStatus::Ok && clean(d));
  CHECK(is(d, "IMad") && d.form == 3 && has(d, "c[0x0][0x28]") && has(d, "src0=RZ"));
  // Form 6 (a uniform register source 1) needs the uniform datapath: Turing yes, Volta no. FMUL R1, R2, UR5 with bit 91.
  const uint64_t fmul_ur_low = 0x0000000502017c20ull, fmul_ur_high = (1ull << 27) | (4ull << 20) | 0xff;   // 86:84 = 4, src2 RZ, bit 91
  CHECK(d70(kTuring, fmul_ur_low, fmul_ur_high, &d) == DecodeStatus::Ok && is(d, "FMul") && d.form == 6 && clean(d));
  CHECK(has(d, "src1=UR5"));
  CHECK(d70(kVolta, fmul_ur_low, fmul_ur_high, &d) == DecodeStatus::BadField);
  // FADD takes source 1 as ZERO in the "otherwise" row; FMUL has 86:84 = 0x4 fixed: 0 there is refused.
  CHECK(d70(kVolta, 0x0000000302017220ull, 0x0, &d) == DecodeStatus::BadField);
  // EXIT: 0x94d, 89:87 = 7, 84 / 85 / 90 false.
  CHECK(d70(kVolta, 0x000000000000794dull, 0x0000000003800000ull, &d) == DecodeStatus::Ok && is(d, "Exit") && clean(d));
  CHECK(d70(kVolta, 0x000000000000794dull, 0x0000000007800000ull, &d) == DecodeStatus::BadField);   // 90 set
  CHECK(d70(kVolta, 0x000000000000794dull, 0x0000000003800000ull | (1ull << 36), &d) == DecodeStatus::Ok && !clean(d) &&
        d.unused[1] == (1ull << 36));   // bit 100: no table reads it
  // An opcode no table has.
  CHECK(d70(kVolta, 0x0000000000007000ull, 0, &d) == DecodeStatus::Invalid && d.entry == nullptr);
  // Control fields: stall 15 and wait mask 0x3f are read; a write barrier of 6 is refused; yield and reuse exist below SM 12.0 only.
  const uint64_t exit_high = 0x0000000003800000ull;
  CHECK(d70(kVolta, 0x000000000000794dull, exit_high | (0xfull << 41) | (0x3full << 52), &d) == DecodeStatus::Ok && clean(d));
  CHECK(d70(kVolta, 0x000000000000794dull, exit_high | (6ull << 46), &d) == DecodeStatus::BadField);
  CHECK(d70(kAmpere, 0x000000000000794dull, exit_high | (1ull << 45) | (0xfull << 58), &d) == DecodeStatus::Ok && clean(d));
  CHECK(d70(kBlackwellB, 0x000000000000794dull, exit_high | (1ull << 45), &d) == DecodeStatus::Ok && d.unused[1] == (1ull << 45));
  CHECK(d70(kBlackwellB, 0x000000000000794dull, exit_high | (1ull << 58), &d) == DecodeStatus::Ok && d.unused[1] == (1ull << 58));
  CHECK(d70(kVolta, 0x000000000000794dull, exit_high | (1ull << 62), &d) == DecodeStatus::Ok && d.unused[1] == (1ull << 62));
}

static InstructionBits enc70(const Generation& g, const auto& op) {
  InstructionBits out(128);
  CHECK(Sm70Encoder(g).encode(op, &out) == Sm70Status::Ok);
  return out;
}
static DecodeStatus dbits(const Generation& g, const InstructionBits& i, Decoded* out) {
  return g.encoder == Encoder::Sm70 ? d70(g, i.low(), i.high(), out) : d50(g, i.low(), out);
}

static void test_sm70_shared_opcodes() {
  Decoded d;
  // IADD3 and IADD3.X share 0x010: the .X form has bit 74 set and carries in 89:87 / 79:77; IADD3 writes !PT there and 74 clear.
  Sm70IAdd3 add;
  add.dst = Sm70Dst::r(3);
  add.src0 = Sm70Src::r(4);
  add.src1 = Sm70Src::r(5);
  add.src2 = Sm70Src::r(6);
  CHECK(dbits(kVolta, enc70(kVolta, add), &d) == DecodeStatus::Ok && is(d, "IAdd3") && clean(d));
  add.extended = true;
  add.carry0 = Sm70Pred::p(1);
  add.carry1 = Sm70Pred::p(2, true);
  CHECK(dbits(kVolta, enc70(kVolta, add), &d) == DecodeStatus::Ok && is(d, "IAdd3X") && clean(d));
  // A carry of !PT with bit 74 set is still IADD3.X (74 is not a modifier of IADD3).
  add.carry0 = Sm70Pred::never();
  add.carry1 = Sm70Pred::never();
  CHECK(dbits(kVolta, enc70(kVolta, add), &d) == DecodeStatus::Ok && is(d, "IAdd3X"));
  // OUT (out_type 1-3) and OUT.FINAL (no out_type, no destination, stream RZ) share 0x124.
  Sm70Out out;
  out.dst = Sm70Dst::r(1);
  out.handle = Sm70Src::r(2);
  out.stream = Sm70Src::r(3);
  out.type = Sm70OutType::EmitThenCut;
  CHECK(dbits(kVolta, enc70(kVolta, out), &d) == DecodeStatus::Ok && is(d, "Out") && has(d, "out_type=EmitThenCut") && clean(d));
  out.final = true;
  CHECK(dbits(kVolta, enc70(kVolta, out), &d) == DecodeStatus::Ok && is(d, "OutFinal") && clean(d));
  // The uniform LDC of SM 7.5: 0xab9 for both a bound buffer (91 clear) and a bindless one (91 set).
  Sm70Ldc ldc;
  ldc.uniform = true;
  ldc.dst = Sm70Dst::r(4);
  ldc.cb = Sm70Src::cbuf(3, 0x40);
  CHECK(dbits(kTuring, enc70(kTuring, ldc), &d) == DecodeStatus::Ok && is(d, "Ldc") && clean(d) &&
        strcmp(d.entry->condition, "cb.buf is Binding(idx); if is_uniform(); otherwise") == 0);
  ldc.cb = Sm70Src::bindless_cbuf(2, 0x40);
  CHECK(dbits(kTuring, enc70(kTuring, ldc), &d) == DecodeStatus::Ok && clean(d) &&
        strcmp(d.entry->condition, "cb.buf is BindlessUGPR(handle); if is_uniform(); otherwise") == 0);
}

static void test_sm70_generations() {
  Decoded d;
  // LDG with a uniform address: 0x981 from SM 7.3 (has_ugpr), 0x381 before.
  Sm70Ld ld;
  ld.dst = Sm70Dst::r(2);
  ld.address.addr = Sm70Src::r(4);
  ld.address.addr_64 = true;
  const InstructionBits volta = enc70(kVolta, ld);
  const InstructionBits ampere = enc70(kAmpere, ld);
  CHECK(volta.get(0, 12) == 0x381 && ampere.get(0, 12) == 0x981);
  CHECK(dbits(kVolta, volta, &d) == DecodeStatus::Ok && is(d, "Ld") && clean(d));
  CHECK(dbits(kAmpere, ampere, &d) == DecodeStatus::Ok && is(d, "Ld") && clean(d));
  CHECK(dbits(kVolta, ampere, &d) == DecodeStatus::Invalid);   // 0x981 does not exist on SM 7.0
  // S2UR: the uniform destination is 6 bits below SM 10.0 and 8 bits from it (UR70 needs bit 22).
  const uint64_t s2ur_low = 0x9c3 | (7ull << 12) | (70ull << 16);
  CHECK(d70(kBlackwellA, s2ur_low, 0, &d) == DecodeStatus::Ok && is(d, "S2R") && clean(d));
  CHECK(d70(kAmpere, s2ur_low, 0, &d) == DecodeStatus::Ok && d.unused[0] == (1ull << 22));
  // Bindless TEX: 0xd61 with bit 91 from SM 10.0, 0x361 with bit 59 before.
  Sm70Mov mov;
  mov.dst = Sm70Dst::r(1);
  mov.src = Sm70Src::r(2);
  for (const Generation* g : {&kVolta, &kTuring, &kAmpere, &kHopper, &kBlackwellA, &kBlackwellB}) {
    CHECK(dbits(*g, enc70(*g, mov), &d) == DecodeStatus::Ok && is(d, "Mov") && clean(d));
  }
  CHECK(d70(kBlackwellA, 0xd61 | (7ull << 12), 1ull << 27, &d) != DecodeStatus::Invalid);
  CHECK(d70(kHopper, 0xd61 | (7ull << 12), 1ull << 27, &d) == DecodeStatus::Invalid);
  // UMOV (0xc82 with form 4 or 6) and the wrong generation.
  Sm70Mov umov;
  umov.uniform = true;
  umov.dst = Sm70Dst::r(4);
  umov.src = Sm70Src::ur(6);
  CHECK(dbits(kAmpere, enc70(kAmpere, umov), &d) == DecodeStatus::Ok && is(d, "Mov") && d.form == 6 && has(d, "src=UR6") && clean(d));
  umov.src = Sm70Src::immediate(0x1234);
  CHECK(dbits(kAmpere, enc70(kAmpere, umov), &d) == DecodeStatus::Ok && d.form == 4 && has(d, "src=0x1234") && clean(d));
  CHECK(d70(kAmpere, 0x0000123400041082ull | (7ull << 12), 0, &d) == DecodeStatus::BadField);   // UMOV with form 0 (0x082 | 0 << 9)
  CHECK(d70(kGm107, 0, 0, &d) == DecodeStatus::WrongGeneration && d50(kVolta, 0, &d) == DecodeStatus::WrongGeneration);
  CHECK(d50(kNv50, 0, &d) == DecodeStatus::WrongGeneration);
}

// --- SM 5.x hand-written words ----------------------------------------------------------------------------------------------------------

static void test_sm50_words() {
  Decoded d;
  // FADD R1, R2, R3: 0x5c58 at 63:48, dst 7:0, src0 15:8, src1 27:20, guard 19:16 = 7.
  CHECK(d50(kGm107, 0x5c58000000370201ull, &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d));
  CHECK(has(d, "dst=") && has(d, "src1"));
  CHECK(d50(kGm107, 0x5c58000040370201ull, &d) == DecodeStatus::Ok && d.unused[0] == (1ull << 30));   // bit 30: not a FADD field
  // FADD32I R1, R2, 1.0: 0x0800 at 63:48 less the immediate in 51:20 (0x3f800000 << 20).
  CHECK(d50(kGm107, 0x0803f80000070201ull, &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d) &&
        strcmp(d.entry->condition, "if src1 is a 32-bit immediate that does not fit 20 bits") == 0);
  // FADD R1, R2, c[0x2][0x10]: 0x4c58, offset / 4 in 33:20, index in 38:34.
  CHECK(d50(kGp104, 0x4c58000800470201ull, &d) == DecodeStatus::Ok && is(d, "FAdd") && clean(d));
  // An opcode no table has, and the wrong generation.
  CHECK(d50(kGm107, 0x0000000000070000ull, &d) == DecodeStatus::Invalid);
  CHECK(d50(kVolta, 0x5c58000000370201ull, &d) == DecodeStatus::WrongGeneration);
}

// --- truncation -------------------------------------------------------------------------------------------------------------------------

static void test_truncation() {
  Decoded d;
  const uint32_t ffma[4] = {0x02017223u, 0x00000003u, 0x4u, 0};
  for (uint64_t n = 0; n < 4; ++n) CHECK(sm70_decode(ArrayView<const uint32_t>(ffma, n), kVolta, &d) == DecodeStatus::Truncated);
  CHECK(sm70_decode(ArrayView<const uint32_t>(ffma, 4), kVolta, &d) == DecodeStatus::Ok);
  const uint32_t fadd[2] = {0x00370201u, 0x5c580000u};
  for (uint64_t n = 0; n < 2; ++n) CHECK(sm50_decode(ArrayView<const uint32_t>(fadd, n), kGm107, &d) == DecodeStatus::Truncated);

  // A Volta program of three instructions: every prefix that ends inside an instruction is truncated at that instruction.
  const uint32_t program[12] = {0x02017223u, 0x00000003u, 0x4u, 0, 0x02017223u, 0x00000003u, 0x4u, 0, 0x0000794du, 0, 0x03800000u, 0};
  uint32_t offset = 0;
  bool unused = false;
  CHECK(validate_program(ArrayView<const uint32_t>(program, 12), kVolta, &offset, &unused) == DecodeStatus::Ok && !unused);
  for (uint64_t n = 1; n < 12; ++n) {
    const DecodeStatus s = validate_program(ArrayView<const uint32_t>(program, n), kVolta, &offset, &unused);
    if (n % 4 == 0) {
      CHECK(s == DecodeStatus::Ok && !unused);
    } else {
      CHECK(s == DecodeStatus::Truncated && offset == (n / 4) * 16);
    }
  }
  // A Maxwell bundle: control word, three instructions; any shorter program is truncated at the bundle.
  const uint64_t nop = 0x50b0000000070f00ull;
  const uint64_t control = 0x001f8000fc0007e0ull;   // three default fields (no barriers): 7 << 5 | 7 << 8 in each
  uint32_t bundle[16];
  const uint64_t qwords[8] = {control, 0x5c58000000370201ull, nop, nop, control, nop, nop, nop};
  for (uint32_t i = 0; i < 8; ++i) {
    bundle[2 * i] = uint32_t(qwords[i]);
    bundle[2 * i + 1] = uint32_t(qwords[i] >> 32);
  }
  CHECK(validate_program(ArrayView<const uint32_t>(bundle, 16), kGm107, &offset, &unused) == DecodeStatus::Ok && !unused);
  for (uint64_t n = 1; n < 16; ++n) {
    const DecodeStatus s = validate_program(ArrayView<const uint32_t>(bundle, n), kGm107, &offset, &unused);
    if (n == 8) {
      CHECK(s == DecodeStatus::Ok && !unused);
    } else {
      CHECK(s == DecodeStatus::Truncated && offset == (n / 8) * 32);
    }
  }
  // Control word faults: bit 63 set, a read barrier of 6; an instruction bit no table reads (reported at the instruction's offset).
  bundle[1] |= 0x80000000u;
  CHECK(validate_program(ArrayView<const uint32_t>(bundle, 16), kGm107, &offset, &unused) == DecodeStatus::Ok && unused && offset == 0);
  bundle[1] &= 0x7fffffffu;
  bundle[8] = uint32_t(control) & ~(7u << 8);
  bundle[8] |= 6u << 8;
  CHECK(validate_program(ArrayView<const uint32_t>(bundle, 16), kGm107, &offset, &unused) == DecodeStatus::BadField && offset == 32);
  bundle[8] = uint32_t(control);
  bundle[2] |= 1u << 30;
  CHECK(validate_program(ArrayView<const uint32_t>(bundle, 16), kGm107, &offset, &unused) == DecodeStatus::Ok && unused && offset == 8);
  CHECK(validate_program(ArrayView<const uint32_t>(bundle, 16), kNv50, &offset, &unused) == DecodeStatus::WrongGeneration);
  // The Volta program with an unused bit in its last instruction, and a word that is no instruction in its second.
  uint32_t bad[12];
  memcpy(bad, program, sizeof(bad));
  bad[11] |= 1u << 4;   // bit 100
  CHECK(validate_program(ArrayView<const uint32_t>(bad, 12), kVolta, &offset, &unused) == DecodeStatus::Ok && unused && offset == 32);
  memcpy(bad, program, sizeof(bad));
  bad[4] = 0x7000u;
  CHECK(validate_program(ArrayView<const uint32_t>(bad, 12), kVolta, &offset, &unused) == DecodeStatus::Invalid && offset == 16);
}

// --- bit flips ----------------------------------------------------------------------------------------------------------------------------

// For every single-bit flip of `original` (which decodes cleanly): no crash; a flip of a bit the decoder did not read is reported unused
// whenever the same operation decodes again; a flip of a matched opcode bit never decodes as the same opcode row.
static void flip_all(const Generation& g, const InstructionBits& original, int line) {
  Decoded base;
  if (dbits(g, original, &base) != DecodeStatus::Ok || !clean(base)) {
    printf("FAILED line %d: the original does not decode cleanly: %s\n", line, base.text.c_str());
    ++g_failed;
    return;
  }
  const uint32_t bits = g.encoder == Encoder::Sm70 ? 128 : 64;
  for (uint32_t b = 0; b < bits; ++b) {
    uint64_t w[2] = {original.low(), original.high()};
    w[b / 64] ^= uint64_t{1} << (b % 64);
    Decoded d;
    const DecodeStatus s = g.encoder == Encoder::Sm70 ? d70(g, w[0], w[1], &d) : d50(g, w[0], &d);
    const bool was_used = ((base.used[b / 64] >> (b % 64)) & 1) != 0;
    const bool opcode_bit = ((base.entry->mask[b / 64] >> (b % 64)) & 1) != 0;
    bool ok = true;
    if (s == DecodeStatus::Ok && d.entry == base.entry && !was_used) ok = ((d.unused[b / 64] >> (b % 64)) & 1) != 0;
    if (opcode_bit) ok = ok && !(s == DecodeStatus::Ok && d.entry == base.entry);
    if (!ok) {
      printf("FAILED line %d: flip of bit %u: status %d, %s\n", line, b, static_cast<int>(s), d.text.c_str());
      ++g_failed;
      return;
    }
  }
}
#define FLIP_ALL(g, i) flip_all(g, i, __LINE__)

static void test_bit_flips() {
  Sm70FFma ffma;
  ffma.dst = Sm70Dst::r(1);
  ffma.src0 = Sm70Src::r(2).negated();
  ffma.src1 = Sm70Src::cbuf(1, 0x20);
  ffma.src2 = Sm70Src::r(4);
  ffma.saturate = true;
  Sm70Ld ld;
  ld.dst = Sm70Dst::r(2);
  ld.address.addr = Sm70Src::r(4);
  ld.address.offset = -16;
  Sm70Atom atom;
  atom.dst = Sm70Dst::r(5);
  atom.address.addr = Sm70Src::r(6);
  atom.address.addr_64 = true;
  atom.data = Sm70Src::r(8);
  Sm70Bra bra;
  Sm70ISetP isetp;
  isetp.dst = 2;
  isetp.src0 = Sm70Src::r(1);
  isetp.src1 = Sm70Src::immediate(7);
  isetp.cmp = Sm70IntCmp::Lt;
  for (const Generation* g : {&kVolta, &kTuring, &kAmpere, &kHopper, &kBlackwellA, &kBlackwellB}) {
    FLIP_ALL(*g, enc70(*g, ffma));
    FLIP_ALL(*g, enc70(*g, ld));
    FLIP_ALL(*g, enc70(*g, atom));
    FLIP_ALL(*g, enc70(*g, bra));
    FLIP_ALL(*g, enc70(*g, isetp));
  }
  // With control fields set (stall, barriers, wait mask).
  InstructionBits controlled = enc70(kAmpere, ffma);
  ControlFields cf;
  cf.stall = 4;
  cf.write_barrier = 1;
  cf.read_barrier = 2;
  cf.wait_mask = 0x9;
  CHECK(volta_set_control(controlled, kAmpere, cf));
  FLIP_ALL(kAmpere, controlled);

  Sm50FAdd fadd;
  fadd.dst = Sm70Dst::r(1);
  fadd.src0 = Sm70Src::r(2);
  fadd.src1 = Sm70Src::immediate(0x40000000);
  Sm50Ld ld50;
  ld50.dst = Sm70Dst::r(3);
  ld50.address.addr = Sm70Src::r(4);
  ld50.address.offset = 0x100;
  Sm50IMad imad;
  imad.dst = Sm70Dst::r(1);
  imad.src0 = Sm70Src::r(2);
  imad.src1 = Sm70Src::cbuf(0, 0x40);
  imad.src2 = Sm70Src::r(3);
  for (const Generation* g : {&kGm107, &kGp104}) {
    for (const auto* op : {&fadd}) {
      InstructionBits i(64);
      CHECK(Sm50Encoder(*g).encode(*op, &i) == Sm50Status::Ok);
      FLIP_ALL(*g, i);
    }
    InstructionBits i(64);
    CHECK(Sm50Encoder(*g).encode(ld50, &i) == Sm50Status::Ok);
    FLIP_ALL(*g, i);
    i = InstructionBits(64);
    CHECK(Sm50Encoder(*g).encode(imad, &i) == Sm50Status::Ok);
    FLIP_ALL(*g, i);
  }
}

// --- random words -----------------------------------------------------------------------------------------------------------------------

static void test_random_words() {
  uint64_t state = 0x9e3779b97f4a7c15ull;
  auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  uint32_t decoded70 = 0, decoded50 = 0;
  Decoded d;
  for (uint32_t i = 0; i < 20000; ++i) {
    const uint64_t low = next(), high = next();
    const Generation& g = i % 2 == 0 ? kAmpere : kBlackwellB;
    if (d70(g, low, high, &d) == DecodeStatus::Ok) ++decoded70;
    // Random opcode with a random operation: keep the low 12 bits of a real one (an ALU FFMA) half the time.
    if (d70(kTuring, (low & ~0xfffull) | 0x223, high, &d) == DecodeStatus::Ok) ++decoded70;
    if (d50(i % 2 == 0 ? kGm107 : kGp104, low, &d) == DecodeStatus::Ok) ++decoded50;
  }
  CHECK(decoded70 > 0 && decoded50 > 0);   // some random words are instructions; none crashed
}

// --- whole programs: every encoder output of a small program, framed ------------------------------------------------------------------------

static void test_programs() {
  // A Volta-and-later program: three instructions with control fields; every one is the encoder's.
  for (const Generation* g : {&kVolta, &kAmpere, &kBlackwellB}) {
    Sm70FAdd add;
    add.dst = Sm70Dst::r(1);
    add.src0 = Sm70Src::r(2);
    add.src1 = Sm70Src::immediate(0x3f800000);
    Sm70St st;
    st.data = Sm70Src::r(1);
    st.address.addr = Sm70Src::r(4);
    st.address.addr_64 = true;
    const InstructionBits code[3] = {enc70(*g, add), enc70(*g, st), enc70(*g, Sm70Exit{})};
    uint32_t words[12];
    for (uint32_t i = 0; i < 3; ++i) {
      InstructionBits c = code[i];
      ControlFields cf;
      cf.stall = 5;
      cf.wait_mask = i == 1 ? 1 : 0;
      cf.write_barrier = i == 0 ? 0 : 7;
      CHECK(volta_set_control(c, *g, cf));
      for (uint32_t w = 0; w < 4; ++w) words[i * 4 + w] = c.word32(w);
    }
    uint32_t offset = 0;
    bool unused = false;
    CHECK(validate_program(ArrayView<const uint32_t>(words, 12), *g, &offset, &unused) == DecodeStatus::Ok && !unused);
    words[6] |= 1u << 8;   // bit 72: the store's 64-bit flag is 72 only without a uniform address (Volta); elsewhere it reads as a field
    const DecodeStatus s = validate_program(ArrayView<const uint32_t>(words, 12), *g, &offset, &unused);
    CHECK(s != DecodeStatus::Truncated && s != DecodeStatus::WrongGeneration);
  }
  // A Maxwell bundle built by the framing helper from encoder output.
  Sm50FAdd add;
  add.dst = Sm70Dst::r(1);
  add.src0 = Sm70Src::r(2);
  add.src1 = Sm70Src::r(3);
  InstructionBits a(64), e(64), n(64);
  CHECK(Sm50Encoder(kGm107).encode(add, &a) == Sm50Status::Ok);
  CHECK(Sm50Encoder(kGm107).encode(Sm50Flow{}, &e) == Sm50Status::Ok);
  CHECK(Sm50Encoder(kGm107).encode(Sm50Nop{}, &n) == Sm50Status::Ok);
  const uint64_t instructions[2] = {a.low(), e.low()};
  ControlFields fields[2];
  fields[0].stall = 6;
  fields[1].stall = 15;
  uint64_t framed[4];
  uint64_t written = 0;
  CHECK(maxwell_frame(ArrayView<const uint64_t>(instructions, 2), ArrayView<const ControlFields>(fields, 2), n.low(),
                      ArrayView<uint64_t>(framed, 4), &written) && written == 4);
  uint32_t words[8];
  for (uint32_t i = 0; i < 4; ++i) {
    words[2 * i] = uint32_t(framed[i]);
    words[2 * i + 1] = uint32_t(framed[i] >> 32);
  }
  uint32_t offset = 0;
  bool unused = false;
  CHECK(validate_program(ArrayView<const uint32_t>(words, 8), kGm107, &offset, &unused) == DecodeStatus::Ok && !unused);
}

int main() {
  test_tables();
  test_sm70_words();
  test_sm70_shared_opcodes();
  test_sm70_generations();
  test_sm50_words();
  test_truncation();
  test_bit_flips();
  test_random_words();
  test_programs();
  if (g_failed == 0) {
    printf("NvIsaDecoderTest: all passed\n");
    return 0;
  }
  printf("NvIsaDecoderTest: %d failed\n", g_failed);
  return 1;
}
