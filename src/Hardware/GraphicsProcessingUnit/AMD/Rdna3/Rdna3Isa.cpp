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

#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Isa.hpp"

namespace rdna3 {

namespace {
// Where the VOP1, VOP2 and VOPC opcodes sit in the VOP3 opcode space on graphics 11.
constexpr uint32_t kVop3FromVopc = 0x000, kVop3FromVop2 = 0x100, kVop3FromVop1 = 0x180;
constexpr uint32_t op(auto o) { return static_cast<uint32_t>(o); }
}  // namespace

Src imm_int(int32_t value) {
  if (value >= 0 && value <= 64) return Src{static_cast<uint16_t>(128 + value), false, 0};
  if (value >= -16 && value <= -1) return Src{static_cast<uint16_t>(192 - value), false, 0};
  return Src{kCodeLiteral, true, static_cast<uint32_t>(value)};
}

Src imm_bits(uint32_t bits) {
  switch (bits) {
    case 0x3F000000u: return Src{240, false, 0};   // 0.5
    case 0xBF000000u: return Src{241, false, 0};   // -0.5
    case 0x3F800000u: return Src{242, false, 0};   // 1.0
    case 0xBF800000u: return Src{243, false, 0};   // -1.0
    case 0x40000000u: return Src{244, false, 0};   // 2.0
    case 0xC0000000u: return Src{245, false, 0};   // -2.0
    case 0x40800000u: return Src{246, false, 0};   // 4.0
    case 0xC0800000u: return Src{247, false, 0};   // -4.0
    case 0x3E22F983u: return Src{248, false, 0};   // 1 / (2 pi)
    default: break;
  }
  if (bits <= 64 || bits >= 0xFFFFFFF0u) return imm_int(static_cast<int32_t>(bits));
  return Src{kCodeLiteral, true, bits};
}

Src imm_float(float value) { return imm_bits(__builtin_bit_cast(uint32_t, value)); }

void Code::put(uint32_t word) {
  if (!words_.push_back(word)) [[unlikely]] ok_ = false;
}

// One literal an instruction: every source that is a literal must carry the same value.
void Code::literal_of(const Src& a, const Src& b, const Src& c) {
  const Src* first = a.literal ? &a : b.literal ? &b : c.literal ? &c : nullptr;
  if (!first) return;
  if ((b.literal && b.value != first->value) || (c.literal && c.value != first->value)) [[unlikely]] bad();
  put(first->value);
}

void Code::sop1(Sop1 o, uint32_t sdst, Src ssrc0) {
  if (sdst > 127 || ssrc0.code > 255) [[unlikely]] bad();
  put(0xBE800000u | (sdst & 0x7F) << 16 | op(o) << 8 | (ssrc0.code & 0xFF));
  literal_of(ssrc0);
}

void Code::sop2(Sop2 o, uint32_t sdst, Src ssrc0, Src ssrc1) {
  if (sdst > 127 || ssrc0.code > 255 || ssrc1.code > 255) [[unlikely]] bad();
  put(0x80000000u | op(o) << 23 | (sdst & 0x7F) << 16 | (ssrc1.code & 0xFF) << 8 | (ssrc0.code & 0xFF));
  literal_of(ssrc0, ssrc1);
}

void Code::sopk(Sopk o, uint32_t sdst, int32_t simm16) {
  if (sdst > 127 || simm16 < -32768 || simm16 > 65535) [[unlikely]] bad();
  put(0xB0000000u | op(o) << 23 | (sdst & 0x7F) << 16 | (static_cast<uint32_t>(simm16) & 0xFFFF));
}

void Code::sopc(Sopc o, Src ssrc0, Src ssrc1) {
  if (ssrc0.code > 255 || ssrc1.code > 255) [[unlikely]] bad();
  put(0xBF000000u | op(o) << 16 | (ssrc1.code & 0xFF) << 8 | (ssrc0.code & 0xFF));
  literal_of(ssrc0, ssrc1);
}

void Code::sopp(Sopp o, int32_t simm16) {
  if (simm16 < -32768 || simm16 > 65535) [[unlikely]] bad();
  put(0xBF800000u | op(o) << 16 | (static_cast<uint32_t>(simm16) & 0xFFFF));
}

void Code::waitcnt(uint32_t vmcnt, uint32_t expcnt, uint32_t lgkmcnt) {
  if (vmcnt > kNoVm || expcnt > kNoExp || lgkmcnt > kNoLgkm) [[unlikely]] bad();
  sopp(Sopp::s_waitcnt, static_cast<int32_t>((expcnt & 7) | (lgkmcnt & 0x3F) << 4 | (vmcnt & 0x3F) << 10));
}

uint32_t Code::branch(Sopp o) {
  const uint32_t at = size();
  sopp(o, 0);
  return at;
}

void Code::patch_branch(uint32_t at, uint32_t target) {
  if (at >= words_.count()) [[unlikely]] {
    bad();
    return;
  }
  const int64_t offset = static_cast<int64_t>(target) - (static_cast<int64_t>(at) + 1);
  if (offset < -32768 || offset > 32767) [[unlikely]] {
    bad();
    return;
  }
  words_[at] = (words_[at] & 0xFFFF0000u) | (static_cast<uint32_t>(offset) & 0xFFFF);
}

void Code::smem(Smem o, uint32_t sdata, uint32_t sbase, int32_t offset_bytes) {
  if (sdata > 127 || sbase > 127 || (sbase & 1) || offset_bytes < -(1 << 20) || offset_bytes >= (1 << 20)) [[unlikely]] bad();
  put(0xF4000000u | op(o) << 18 | (sdata & 0x7F) << 6 | ((sbase >> 1) & 0x3F));
  put(uint32_t{kCodeNull} << 25 | (static_cast<uint32_t>(offset_bytes) & 0x1FFFFF));
}

void Code::vop1(Vop1 o, uint32_t vdst, Src src0) {
  if (vdst > 255 || src0.code > 511) [[unlikely]] bad();
  put(0x7E000000u | (vdst & 0xFF) << 17 | op(o) << 9 | (src0.code & 0x1FF));
  literal_of(src0);
}

void Code::vop2(Vop2 o, uint32_t vdst, Src src0, uint32_t vsrc1) {
  if (vdst > 255 || vsrc1 > 255 || src0.code > 511) [[unlikely]] bad();
  put(op(o) << 25 | (vdst & 0xFF) << 17 | (vsrc1 & 0xFF) << 9 | (src0.code & 0x1FF));
  literal_of(src0);
}

void Code::vop2_literal(Vop2 o, uint32_t vdst, Src src0, uint32_t vsrc1, uint32_t literal) {
  if (vdst > 255 || vsrc1 > 255 || src0.code > 511 || src0.literal) [[unlikely]] bad();
  put(op(o) << 25 | (vdst & 0xFF) << 17 | (vsrc1 & 0xFF) << 9 | (src0.code & 0x1FF));
  put(literal);
}

void Code::vopc(Vopc o, Src src0, uint32_t vsrc1) {
  if (vsrc1 > 255 || src0.code > 511) [[unlikely]] bad();
  put(0x7C000000u | op(o) << 17 | (vsrc1 & 0xFF) << 9 | (src0.code & 0x1FF));
  literal_of(src0);
}

void Code::vop3_raw(uint32_t o, uint32_t vdst, Src src0, Src src1, Src src2, Mods mods) {
  if (vdst > 255 || src0.code > 511 || src1.code > 511 || src2.code > 511 || mods.omod > 3 || mods.neg > 7 || mods.abs > 7) [[unlikely]] bad();
  put(0xD4000000u | (o & 0x3FF) << 16 | uint32_t{mods.clamp} << 15 | uint32_t{mods.abs} << 8 | (vdst & 0xFF));
  put(uint32_t{mods.neg} << 29 | uint32_t{mods.omod} << 27 | (src2.code & 0x1FF) << 18 | (src1.code & 0x1FF) << 9 | (src0.code & 0x1FF));
  literal_of(src0, src1, src2);
}

void Code::vop3(Vop3 o, uint32_t vdst, Src src0, Src src1, Src src2, Mods mods) { vop3_raw(op(o), vdst, src0, src1, src2, mods); }

void Code::vop3_of(Vop1 o, uint32_t vdst, Src src0, Mods mods) { vop3_raw(kVop3FromVop1 + op(o), vdst, src0, Src{}, Src{}, mods); }

void Code::vop3_of(Vop2 o, uint32_t vdst, Src src0, Src src1, Mods mods) { vop3_raw(kVop3FromVop2 + op(o), vdst, src0, src1, Src{}, mods); }

void Code::vop3_of(Vopc o, uint32_t sdst, Src src0, Src src1, Mods mods) { vop3_raw(kVop3FromVopc + op(o), sdst, src0, src1, Src{}, mods); }

void Code::vop3_of(Vop2 o, uint32_t vdst, Src src0, Src src1, Src select, Mods mods) {
  vop3_raw(kVop3FromVop2 + op(o), vdst, src0, src1, select, mods);
}

void Code::vop3b(Vop3 o, uint32_t vdst, uint32_t sdst, Src src0, Src src1, Src src2) {
  if (vdst > 255 || sdst > 127 || src0.code > 511 || src1.code > 511 || src2.code > 511) [[unlikely]] bad();
  put(0xD4000000u | (op(o) & 0x3FF) << 16 | (sdst & 0x7F) << 8 | (vdst & 0xFF));
  put((src2.code & 0x1FF) << 18 | (src1.code & 0x1FF) << 9 | (src0.code & 0x1FF));
  literal_of(src0, src1, src2);
}

void Code::lds_param_load(uint32_t vdst, uint32_t attr, uint32_t chan, uint32_t wait_vdst) {
  if (vdst > 255 || attr > 63 || chan > 3 || wait_vdst > 15) [[unlikely]] bad();
  put(0xCE000000u | op(Ldsdir::lds_param_load) << 20 | (wait_vdst & 0xF) << 16 | (attr & 0x3F) << 10 | (chan & 3) << 8 | (vdst & 0xFF));
}

void Code::vinterp(Vinterp o, uint32_t vdst, Src src0, Src src1, Src src2, Mods mods, uint32_t wait_exp) {
  // VINTERP takes vector registers only, and no absolute value or output multiplier.
  if (vdst > 255 || src0.code < 256 || src1.code < 256 || src2.code < 256 || src0.code > 511 || src1.code > 511 || src2.code > 511 || mods.abs != 0 ||
      mods.omod != 0 || mods.neg > 7 || wait_exp > 7) [[unlikely]]
    bad();
  put(0xCD000000u | (op(o) & 0x7F) << 16 | uint32_t{mods.clamp} << 15 | (wait_exp & 7) << 8 | (vdst & 0xFF));
  put(uint32_t{mods.neg} << 29 | (src2.code & 0x1FF) << 18 | (src1.code & 0x1FF) << 9 | (src0.code & 0x1FF));
}

void Code::exp(uint32_t target, uint32_t enable, uint32_t vsrc0, uint32_t vsrc1, uint32_t vsrc2, uint32_t vsrc3, bool done) {
  if (target > 63 || enable > 15 || vsrc0 > 255 || vsrc1 > 255 || vsrc2 > 255 || vsrc3 > 255) [[unlikely]] bad();
  put(0xF8000000u | uint32_t{done} << 11 | (target & 0x3F) << 4 | (enable & 0xF));
  put((vsrc3 & 0xFF) << 24 | (vsrc2 & 0xFF) << 16 | (vsrc1 & 0xFF) << 8 | (vsrc0 & 0xFF));
}

void Code::mubuf(Mubuf o, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, Src soffset, BufferMode mode) {
  if (vdata > 255 || vaddr > 255 || srsrc > 127 || (srsrc & 3) || soffset.code > 255 || soffset.literal || mode.offset > 0xFFF) [[unlikely]] bad();
  put(0xE0000000u | op(o) << 18 | uint32_t{mode.glc} << 14 | uint32_t{mode.slc} << 12 | (mode.offset & 0xFFF));
  put((soffset.code & 0xFF) << 24 | uint32_t{mode.idxen} << 23 | uint32_t{mode.offen} << 22 | ((srsrc >> 2) & 0x1F) << 16 | (vdata & 0xFF) << 8 |
      (vaddr & 0xFF));
}

void Code::global(Global o, uint32_t vdata, uint32_t vaddr, Src saddr, int32_t offset) {
  if (vdata > 255 || vaddr > 255 || (saddr.code != kCodeNull && (saddr.code > 105 || (saddr.code & 1))) || offset < -4096 || offset > 4095) [[unlikely]]
    bad();
  put(0xDC000000u | op(o) << 18 | 2u << 16 | (static_cast<uint32_t>(offset) & 0x1FFF));
  // A load names its destination in the top byte and its data byte stays 0; a store the other way round.
  const bool store = o == Global::global_store_b32 || o == Global::global_store_b64 || o == Global::global_store_b128;
  put((store ? 0u : (vdata & 0xFF)) << 24 | (saddr.code & 0x7F) << 16 | (store ? (vdata & 0xFF) : 0u) << 8 | (vaddr & 0xFF));
}

void Code::mimg(Mimg o, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, uint32_t ssamp, uint32_t dmask, Dim dim, bool unorm) {
  if (vdata > 255 || vaddr > 255 || srsrc > 127 || (srsrc & 3) || ssamp > 127 || (ssamp & 3) || dmask > 15) [[unlikely]] bad();
  put(0xF0000000u | op(o) << 18 | (dmask & 0xF) << 8 | uint32_t{unorm} << 7 | (static_cast<uint32_t>(dim) & 7) << 2);
  put(((ssamp >> 2) & 0x1F) << 26 | ((srsrc >> 2) & 0x1F) << 16 | (vdata & 0xFF) << 8 | (vaddr & 0xFF));
}

uint32_t instruction_length(ArrayView<const uint32_t> words) {
  if (words.size() == 0) [[unlikely]] return 0;
  const uint32_t w = words[0];
  auto lit = [](uint32_t code) { return (code & 0x1FF) == kCodeLiteral; };
  uint32_t length = 0;
  if ((w & 0x80000000u) == 0) {   // VOP2 (v_fmamk_f32 / v_fmaak_f32 always carry a literal)
    const uint32_t o = (w >> 25) & 0x3F;
    length = 1 + (lit(w) || o == op(Vop2::v_fmamk_f32) || o == op(Vop2::v_fmaak_f32));
  } else if ((w & 0xFE000000u) == 0x7E000000u || (w & 0xFE000000u) == 0x7C000000u) {   // VOP1, VOPC
    length = 1 + lit(w);
  } else if ((w & 0xFF800000u) == 0xBE800000u) {   // SOP1
    length = 1 + ((w & 0xFF) == kCodeLiteral);
  } else if ((w & 0xFF800000u) == 0xBF000000u) {   // SOPC
    length = 1 + ((w & 0xFF) == kCodeLiteral || ((w >> 8) & 0xFF) == kCodeLiteral);
  } else if ((w & 0xFF800000u) == 0xBF800000u) {   // SOPP
    length = 1;
  } else if ((w & 0xF0000000u) == 0xB0000000u) {   // SOPK
    length = 1;
  } else if ((w & 0xC0000000u) == 0x80000000u) {   // SOP2
    length = 1 + ((w & 0xFF) == kCodeLiteral || ((w >> 8) & 0xFF) == kCodeLiteral);
  } else if ((w & 0xFC000000u) == 0xD4000000u) {   // VOP3 (and VOP3b)
    if (words.size() < 2) [[unlikely]] return 0;
    const uint32_t s = words[1];
    length = 2 + (lit(s) || lit(s >> 9) || lit(s >> 18));
  } else if ((w & 0xFF800000u) == 0xCD000000u || (w & 0xFC000000u) == 0xF4000000u || (w & 0xFC000000u) == 0xF8000000u ||
             (w & 0xFC000000u) == 0xE0000000u || (w & 0xFC000000u) == 0xDC000000u || (w & 0xFC000000u) == 0xF0000000u) {
    length = 2;   // VINTERP, SMEM, EXP, MUBUF, GLOBAL, MIMG
  } else if ((w & 0xFFC00000u) == 0xCE000000u) {   // LDSDIR
    length = 1;
  }
  return length <= words.size() ? length : 0;
}

}  // namespace rdna3
