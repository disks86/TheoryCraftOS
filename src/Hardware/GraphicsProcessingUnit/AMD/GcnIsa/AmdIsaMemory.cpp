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

// The memory, interpolation and export formats of the AmdIsa assembler (GcnShaderIsa.md 5.2.5 to 5.2.10, 5.9.2, 5.9.3), the CDNA matrix
// encodings (5.8) and the GFX12.5 scaled WMMA (VOP3PX2, 5.9.2). Field positions are the document's; each encoder states the family whose
// table it follows.

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint32_t kNoMsb = 4;

// Format prefixes (5.2.5 - 5.2.10, 5.8).
constexpr uint32_t kDs = 0x36u << 26, kMubuf = 0x38u << 26, kMtbuf = 0x3Au << 26, kVbuffer = 0x31u << 26;
constexpr uint32_t kMimg = 0x3Cu << 26, kVsample = 0x39u << 26, kVimage = 0x34u << 26;
constexpr uint32_t kFlat = 0x37u << 26, kVflat = 0x3Bu << 26;
constexpr uint32_t kExpGfx8 = 0x31u << 26, kExpOther = 0x3Eu << 26;
constexpr uint32_t kVintrpGfx8 = 0x35u << 26, kVintrpOther = 0x32u << 26;
constexpr uint32_t kVop3Gfx6 = 0x34u << 26, kVop3Gfx10 = 0x35u << 26;
constexpr uint32_t kVinterp = 0xCDu << 24, kLdsdir = 0xCEu << 24;
constexpr uint32_t kVop3pGfx9 = 0x1A7u << 23, kVop3pGfx10 = 0xCCu << 24;

constexpr uint8_t kMfmaLdScale = 0x2C, kAccvgprRead = 0x58, kAccvgprWrite = 0x59;

constexpr bool fits_signed(int64_t v, uint32_t bits) { return v >= -(int64_t{1} << (bits - 1)) && v < (int64_t{1} << (bits - 1)); }

// CDNA gfx90a and later load and store AGPRs through the acc bit (5.8); gfx908 does not.
constexpr bool memory_acc(const IsaTarget& t) { return t.cdna == Cdna::Gfx90a || t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950; }
constexpr uint8_t cdna_bit(Cdna c) {
  return c == Cdna::Gfx908 ? kCdnaGfx908 : c == Cdna::Gfx90a ? kCdnaGfx90a : c == Cdna::Gfx942 ? kCdnaGfx942 : c == Cdna::Gfx950 ? kCdnaGfx950 : 0;
}
// An AGPR operand as the VGPR of the same number: the field holds the same value, the acc bit says which file.
constexpr Operand as_vgpr(const Operand& op) { return op.kind == OperandKind::Agpr ? vgpr(op.index) : op; }
constexpr bool is_register(const Operand& op) { return op.kind == OperandKind::Vgpr || op.kind == OperandKind::Agpr; }

}  // namespace

// ---------------------------------------------------------------- shared helpers

bool AmdIsaAssembler::data_regs(ArrayView<const Operand* const> ops, bool* acc) {
  bool any_agpr = false, any_vgpr = false;
  for (const Operand* op : ops) {
    any_agpr = any_agpr || op->kind == OperandKind::Agpr;
    any_vgpr = any_vgpr || op->kind == OperandKind::Vgpr;
    if (op->kind == OperandKind::Agpr && op->index >= 256) [[unlikely]] return fail(EncodeStatus::BadOperand);
  }
  if (any_agpr && !memory_acc(target_)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  if (any_agpr && any_vgpr) [[unlikely]] return fail(EncodeStatus::BadOperand);   // one acc bit for all data operands
  *acc = any_agpr;
  return true;
}

bool AmdIsaAssembler::vgpr_field(const Operand& op, uint32_t msb_slot, uint16_t* code) {
  if (op.kind == OperandKind::None) {
    *code = 0;
    return true;
  }
  if (op.high) [[unlikely]] return fail(EncodeStatus::BadOperand);   // memory fields name whole registers
  return operand(as_vgpr(op), Slot::VgprOnly, msb_slot, nullptr, code);
}

bool AmdIsaAssembler::cache_bits_legacy(const CachePolicy& c, bool dlc_allowed) {
  if (c.scope != 0 || c.th != 0 || c.nv || c.fill_size != 0) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  if (c.dlc && !dlc_allowed) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  return true;
}

bool AmdIsaAssembler::cache_bits_gfx12(const CachePolicy& c, bool nv_allowed, bool fill_allowed) {
  if (c.glc || c.slc || c.dlc) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  if (c.scope > 3 || c.th > 7 || c.fill_size > 3) [[unlikely]] return fail(EncodeStatus::FieldRange);
  if ((c.nv && !nv_allowed) || (c.fill_size != 0 && !fill_allowed)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  return true;
}

// The 9-bit resource field of GFX12+ (5.2.7, 5.9.3): the SGPR number, or on GFX13 0x80 | the index SGPR, or 0x100 | the index VGPR.
bool AmdIsaAssembler::resource_field(uint32_t srsrc, const Operand& index, uint16_t* field) {
  if (index.kind == OperandKind::None) {
    if (srsrc > 0xFFFF) [[unlikely]] return fail(EncodeStatus::BadOperand);
    return operand(sgpr(srsrc), Slot::ScalarDst, kNoMsb, nullptr, field);
  }
  if (target_.level != GfxLevel::Gfx13) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  uint16_t code = 0;
  if (index.kind == OperandKind::Vgpr) {
    if (!vgpr_field(index, kNoMsb, &code)) [[unlikely]] return false;
    *field = static_cast<uint16_t>(0x100u | code);
    return true;
  }
  // A single 32-bit scalar register by its operand number (rsrcidx(vcc_lo) is accepted too); no constants.
  if (!operand(index, Slot::ScalarDst, kNoMsb, nullptr, &code)) [[unlikely]] return false;
  *field = static_cast<uint16_t>(0x80u | code);
  return true;
}

// ---------------------------------------------------------------- DS (5.2.6)

void AmdIsaAssembler::ds(Ds op, const DsArgs& a) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Ds, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (a.gds && at_least(target_, GfxLevel::Gfx12)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }   // GDS: GFX6 to GFX11
  const Operand* data[3] = {&a.vdst, &a.data0, &a.data1};
  bool acc = false;
  if (!data_regs(ArrayView<const Operand* const>(data, 3), &acc)) [[unlikely]] return;
  // GFX12.5 MSB slots: vdst the destination, addr src0, data0 src1, data1 src2 (5.9.5).
  uint16_t vdst = 0, addr = 0, d0 = 0, d1 = 0;
  if (!vgpr_field(a.vdst, 0, &vdst) || !vgpr_field(a.addr, 1, &addr) || !vgpr_field(a.data0, 2, &d0) || !vgpr_field(a.data1, 3, &d1)) [[unlikely]]
    return;
  if (a.addr.kind == OperandKind::Agpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint32_t w0 = kDs | uint32_t{a.offset1} << 8 | a.offset0;
  if (mem_family(target_.level) == MemFamily::Gfx8) {
    // GFX8/9: op [24:17], gds [16]; the CDNA acc bit at [25].
    w0 |= uint32_t{acc} << 25 | uint32_t{opc} << 17 | uint32_t{a.gds} << 16;
  } else {
    w0 |= uint32_t{opc} << 18 | uint32_t{a.gds} << 17;
  }
  const uint32_t w[2] = {w0, uint32_t{vdst} << 24 | uint32_t{d1} << 16 | uint32_t{d0} << 8 | addr};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

// ---------------------------------------------------------------- buffers (5.2.7, 5.9.2, 5.9.3)

void AmdIsaAssembler::mubuf(Mubuf op, const BufferArgs& args) {
  if (!ok()) return;
  buffer(Format::Mubuf, static_cast<uint32_t>(op), args);
}

void AmdIsaAssembler::mtbuf(Mtbuf op, const BufferArgs& args) {
  if (!ok()) return;
  buffer(Format::Mtbuf, static_cast<uint32_t>(op), args);
}

void AmdIsaAssembler::buffer(Format format, uint32_t index, const BufferArgs& a) {
  const uint16_t opc = column_opcode(format, index);
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const bool typed = format == Format::Mtbuf;
  const MemFamily family = mem_family(target_.level);
  if (typed ? a.format > 0x7F : a.format != 0) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  const Operand* data[1] = {&a.vdata};
  bool acc = false;
  if (!data_regs(ArrayView<const Operand* const>(data, 1), &acc)) [[unlikely]] return;
  if (acc && a.tfe) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }   // the acc bit takes tfe's place (5.8)
  if (a.vaddr.kind == OperandKind::Agpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  // GFX12.5 MSB slots: vdata is the destination slot for every buffer instruction, vaddr src0 (5.9.5).
  uint16_t vdata = 0, vaddr = 0;
  if (!vgpr_field(a.vdata, 0, &vdata) || !vgpr_field(a.vaddr, 1, &vaddr)) [[unlikely]] return;

  if (family == MemFamily::Gfx12) {
    // VBUFFER, three dwords. Untyped instructions carry format 1.
    if (a.addr64 || a.lds) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (opc > 0xFF || a.offset > 0xFFFFFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    if (!cache_bits_gfx12(a.cache, at_least(target_, GfxLevel::Gfx12_5), target_.level == GfxLevel::Gfx13)) [[unlikely]] return;
    uint16_t soffset = 0, rsrc = 0;
    if (!operand(a.soffset.kind == OperandKind::None ? null() : a.soffset, Slot::ScalarDst, kNoMsb, nullptr, &soffset)) [[unlikely]] return;
    if (!resource_field(a.srsrc, a.rsrc_index, &rsrc)) [[unlikely]] return;
    const uint32_t fmt = typed ? a.format : 1u;
    const uint32_t w[3] = {
        kVbuffer | uint32_t{a.tfe} << 22 | uint32_t{opc} << 14 | uint32_t{a.cache.fill_size} << 8 | uint32_t{a.cache.nv} << 7 | soffset,
        uint32_t{a.idxen} << 31 | uint32_t{a.offen} << 30 | fmt << 23 | uint32_t{a.cache.th} << 20 | uint32_t{a.cache.scope} << 18 |
            uint32_t{rsrc} << 9 | vdata,
        a.offset << 8 | vaddr};
    (void)put(ArrayView<const uint32_t>(w, 3), Literal{});
    return;
  }

  // MUBUF / MTBUF, two dwords.
  if (a.rsrc_index.kind != OperandKind::None) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (a.offset > 0xFFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if ((a.srsrc & 3u) != 0 || a.srsrc > 0xFFFF) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t rsrc = 0, soffset = 0;
  if (!operand(sgpr(a.srsrc), Slot::ScalarDst, kNoMsb, nullptr, &rsrc)) [[unlikely]] return;
  if (!operand(a.soffset.kind == OperandKind::None ? inline_int(0) : a.soffset, Slot::ScalarSrc, kNoMsb, nullptr, &soffset)) [[unlikely]] return;
  // addr64 exists on GFX6/7 MUBUF only (its MTBUF position is not in the document); lds on MUBUF only.
  if (a.addr64 && (family != MemFamily::Gfx6 || typed)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (a.lds && typed) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (!cache_bits_legacy(a.cache, family == MemFamily::Gfx10 || family == MemFamily::Gfx11)) [[unlikely]] return;
  const uint32_t common_w1 = uint32_t{soffset} << 24 | uint32_t(rsrc >> 2) << 16 | uint32_t{vdata} << 8 | vaddr;
  const uint32_t glc = a.cache.glc, slc = a.cache.slc, dlc = a.cache.dlc;
  uint32_t w0 = (typed ? kMtbuf : kMubuf) | a.offset;
  uint32_t w1 = common_w1;
  const uint32_t tfe_or_acc = uint32_t{a.tfe} | uint32_t{acc};
  if (family == MemFamily::Gfx11) {
    w0 |= glc << 14 | dlc << 13 | slc << 12;
    w1 |= uint32_t{a.idxen} << 23 | uint32_t{a.offen} << 22 | uint32_t{a.tfe} << 21;
  } else {
    w0 |= glc << 14 | uint32_t{a.idxen} << 13 | uint32_t{a.offen} << 12;
    w1 |= tfe_or_acc << 23;
  }
  if (!typed) {
    w0 |= uint32_t{a.lds} << 16;
    switch (family) {
      case MemFamily::Gfx6:
        if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 18 | uint32_t{a.addr64} << 15;
        w1 |= slc << 22;
        break;
      case MemFamily::Gfx8:
        if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 18 | slc << 17;
        break;
      case MemFamily::Gfx10:
        // Opcode bit 7 at w0 [25] (LLVM MUBUF_Real_gfx10).
        if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc & 0x7Fu} << 18 | uint32_t(opc >> 7) << 25 | dlc << 15;
        w1 |= slc << 22;
        break;
      default:   // GFX11
        if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 18;
        break;
    }
  } else {
    w0 |= uint32_t{a.format} << 19;
    switch (family) {
      case MemFamily::Gfx6:
        if (opc > 0x7) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 16;
        w1 |= slc << 22;
        break;
      case MemFamily::Gfx8:
        if (opc > 0xF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 15;
        w1 |= slc << 22;   // MTBUF slc stays in w1 on GFX8/9 (not w0 [17] as in MUBUF)
        break;
      case MemFamily::Gfx10:
        // The low three opcode bits at w0 [18:16], bit 3 at w1 [21].
        if (opc > 0xF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc & 7u} << 16 | dlc << 15;
        w1 |= uint32_t(opc >> 3) << 21 | slc << 22;
        break;
      default:   // GFX11
        if (opc > 0xF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        w0 |= uint32_t{opc} << 15;
        break;
    }
  }
  const uint32_t w[2] = {w0, w1};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

// ---------------------------------------------------------------- images (5.2.8, 5.9.2, 5.9.3)

void AmdIsaAssembler::mimg(Mimg op, const ImageArgs& a) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Mimg, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const MemFamily family = mem_family(target_.level);
  const uint32_t n = static_cast<uint32_t>(a.vaddr.size());
  if (n == 0 || n > 13) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (a.dmask > 0xF || a.dim > 7) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if ((a.ssamp & 3u) != 0 || a.ssamp > 0xFFFF) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t vdata = 0;
  if (a.vdata.kind == OperandKind::Agpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (!vgpr_field(a.vdata, 0, &vdata)) [[unlikely]] return;
  uint16_t addr[13] = {};
  bool contiguous = true;
  for (uint32_t i = 0; i < n; ++i) {
    const Operand& v = a.vaddr[i];
    if (v.kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
    if (!vgpr_field(v, i < 3 ? 1 + i : kNoMsb, &addr[i])) [[unlikely]] return;
    contiguous = contiguous && uint32_t{v.index} == uint32_t{a.vaddr[0].index} + i;
  }
  uint16_t ssamp = 0;
  if (!operand(sgpr(a.ssamp), Slot::ScalarDst, kNoMsb, nullptr, &ssamp)) [[unlikely]] return;
  const CachePolicy& c = a.cache;

  if (family == MemFamily::Gfx12) {
    // VSAMPLE (sampling, kOpSample) or VIMAGE, three dwords; every address in its own field (only the last may be a vector).
    const bool sample = (flags_of(op) & kOpSample) != 0;
    if (n > (sample ? 4u : 5u)) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
    if (a.da) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (!sample && (a.unrm || a.lwe)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    if (!cache_bits_gfx12(c, false, target_.level == GfxLevel::Gfx13)) [[unlikely]] return;
    uint16_t rsrc = 0;
    if (!resource_field(a.srsrc, a.rsrc_index, &rsrc)) [[unlikely]] return;
    const uint32_t cpol = uint32_t{c.th} << 20 | uint32_t{c.scope} << 18;
    const uint32_t common_w0 = uint32_t{a.dmask} << 22 | uint32_t{opc} << 14 | uint32_t{c.fill_size} << 8 | uint32_t{a.a16} << 6 |
                               uint32_t{a.d16} << 5 | uint32_t{a.r128} << 4 | a.dim;
    const uint32_t w2 = uint32_t{addr[3]} << 24 | uint32_t{addr[2]} << 16 | uint32_t{addr[1]} << 8 | addr[0];
    uint32_t w[3];
    if (sample) {
      w[0] = kVsample | common_w0 | uint32_t{a.unrm} << 13 | uint32_t{a.tfe} << 3;
      w[1] = uint32_t{ssamp} << 23 | cpol | uint32_t{rsrc} << 9 | uint32_t{a.lwe} << 8 | vdata;
    } else {
      w[0] = kVimage | common_w0;
      w[1] = uint32_t{addr[4]} << 24 | uint32_t{a.tfe} << 23 | cpol | uint32_t{rsrc} << 9 | vdata;
    }
    w[2] = w2;
    (void)put(ArrayView<const uint32_t>(w, 3), Literal{});
    return;
  }

  // MIMG, two dwords plus the NSA dwords.
  if (a.rsrc_index.kind != OperandKind::None) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if ((a.srsrc & 3u) != 0 || a.srsrc > 0xFFFF) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t rsrc = 0;
  if (!operand(sgpr(a.srsrc), Slot::ScalarDst, kNoMsb, nullptr, &rsrc)) [[unlikely]] return;
  if (!cache_bits_legacy(c, family == MemFamily::Gfx10 || family == MemFamily::Gfx11)) [[unlikely]] return;
  // NSA (GFX10+): the addresses after the first, one byte each, in extra dwords. GFX10 up to 5 addresses (one dword; Mesa's cap for the
  // hardware bug of section 16), GFX10.3 up to 13 (three dwords), GFX11 up to 4 (one dword).
  const uint32_t nsa_count = contiguous ? 0u : n - 1;
  uint32_t max_addresses = 1;
  if (target_.level == GfxLevel::Gfx10) max_addresses = 5;
  else if (target_.level == GfxLevel::Gfx10_3) max_addresses = 13;
  else if (family == MemFamily::Gfx11) max_addresses = 4;
  if (!contiguous && n > max_addresses) [[unlikely]] {
    fail(max_addresses == 1 ? EncodeStatus::NotOnTarget : EncodeStatus::FieldRange);
    return;
  }
  const uint32_t nsa_dwords = (nsa_count + 3) / 4;
  uint32_t w[5] = {0, 0, 0, 0, 0};
  for (uint32_t i = 0; i < nsa_count; ++i) w[2 + i / 4] |= uint32_t{addr[1 + i]} << (8 * (i % 4));
  const uint32_t common_w1 = uint32_t(rsrc >> 2) << 16 | uint32_t{vdata} << 8 | addr[0];
  if (family == MemFamily::Gfx11) {
    if (a.da) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    w[0] = kMimg | uint32_t{opc} << 18 | uint32_t{a.d16} << 17 | uint32_t{a.a16} << 16 | uint32_t{a.r128} << 15 | uint32_t{c.glc} << 14 |
           uint32_t{c.dlc} << 13 | uint32_t{c.slc} << 12 | uint32_t{a.dmask} << 8 | uint32_t{a.unrm} << 7 | uint32_t{a.dim} << 2 |
           uint32_t{nsa_dwords != 0};
    w[1] = uint32_t(ssamp >> 2) << 26 | uint32_t{a.lwe} << 22 | uint32_t{a.tfe} << 21 | common_w1;
  } else {
    // GFX6 to GFX10.3: opcode bits 6:0 at [24:18] and bit 7 at [0].
    if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    w[0] = kMimg | uint32_t{c.slc} << 25 | uint32_t{opc & 0x7Fu} << 18 | uint32_t{a.lwe} << 17 | uint32_t{a.tfe} << 16 | uint32_t{c.glc} << 13 |
           uint32_t{a.unrm} << 12 | uint32_t{a.dmask} << 8 | uint32_t(opc >> 7);
    w[1] = uint32_t(ssamp >> 2) << 21 | common_w1;
    if (family == MemFamily::Gfx10) {
      if (a.da) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
      w[0] |= uint32_t{a.r128} << 15 | uint32_t{c.dlc} << 7 | uint32_t{a.dim} << 3 | nsa_dwords << 1;
      w[1] |= uint32_t{a.d16} << 31 | uint32_t{a.a16} << 30;
    } else {
      // GFX6 to GFX9: da instead of dim; w0 [15] is r128 on GFX6-8 and a16 on GFX9; d16 at w1 [31] from GFX8.
      const bool gfx9 = target_.level == GfxLevel::Gfx9;
      if (a.dim != 0) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
      if ((a.r128 && gfx9) || (a.a16 && !gfx9) || (a.d16 && below(target_, GfxLevel::Gfx8))) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
      w[0] |= uint32_t{a.r128 || a.a16} << 15 | uint32_t{a.da} << 14;
      w[1] |= uint32_t{a.d16} << 31;
    }
  }
  (void)put(ArrayView<const uint32_t>(w, 2 + nsa_dwords), Literal{});
}

// ---------------------------------------------------------------- flat, global, scratch (5.2.9, 5.9.2)

void AmdIsaAssembler::flat(Flat op, const FlatArgs& args) {
  if (!ok()) return;
  flat_segment(Format::Flat, static_cast<uint32_t>(op), 0, args);
}

void AmdIsaAssembler::scratch(Scratch op, const FlatArgs& args) {
  if (!ok()) return;
  flat_segment(Format::Scratch, static_cast<uint32_t>(op), 1, args);
}

void AmdIsaAssembler::global(Global op, const FlatArgs& args) {
  if (!ok()) return;
  flat_segment(Format::Global, static_cast<uint32_t>(op), 2, args);
}

void AmdIsaAssembler::flat_segment(Format format, uint32_t index, uint32_t seg, const FlatArgs& a) {
  const uint16_t opc = column_opcode(format, index);
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  // GLOBAL and SCRATCH segments exist from GFX9 on; GFX7/8 have FLAT only (5.2.9).
  if (seg != 0 && below(target_, GfxLevel::Gfx9)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const Operand* data[2] = {&a.vdst, &a.data};
  bool acc = false;
  if (!data_regs(ArrayView<const Operand* const>(data, 2), &acc)) [[unlikely]] return;
  if (a.addr.kind == OperandKind::Agpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const bool has_saddr = a.saddr.kind != OperandKind::None;
  if (seg == 0 && has_saddr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // FLAT addresses come from VGPRs only
  if (a.scale_offset && below(target_, GfxLevel::Gfx12_5)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  // GFX12.5 MSB slots: vdst the destination, addr src0, data src1 (5.9.5).
  uint16_t vdst = 0, addr = 0, vdata = 0;
  if (!vgpr_field(a.vdst, 0, &vdst) || !vgpr_field(a.addr, 1, &addr) || !vgpr_field(a.data, 2, &vdata)) [[unlikely]] return;
  const bool vgpr_address = a.addr.kind == OperandKind::Vgpr;
  const CachePolicy& c = a.cache;
  const int64_t offset = a.offset;

  if (at_least(target_, GfxLevel::Gfx12)) {
    // VFLAT, three dwords.
    if (a.lds) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    if (!fits_signed(offset, 24)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    if (!cache_bits_gfx12(c, at_least(target_, GfxLevel::Gfx12_5), target_.level == GfxLevel::Gfx13)) [[unlikely]] return;
    uint16_t saddr = 0;
    if (!operand(has_saddr ? a.saddr : null(), Slot::ScalarDst, kNoMsb, nullptr, &saddr)) [[unlikely]] return;
    const uint32_t sve = seg == 1 && vgpr_address;
    const uint32_t w[3] = {
        kVflat | seg << 24 | uint32_t{opc} << 14 | uint32_t{c.fill_size} << 8 | uint32_t{c.nv} << 7 | saddr,
        uint32_t{vdata} << 23 | uint32_t{c.th} << 20 | uint32_t{c.scope} << 18 | sve << 17 | uint32_t{a.scale_offset} << 16 | vdst,
        (static_cast<uint32_t>(offset) & 0xFFFFFFu) << 8 | addr};
    (void)put(ArrayView<const uint32_t>(w, 3), Literal{});
    return;
  }

  if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  const GfxLevel lv = target_.level;
  const bool gfx11 = at_least(target_, GfxLevel::Gfx11);
  const bool gfx10 = lv == GfxLevel::Gfx10 || lv == GfxLevel::Gfx10_3;
  const bool gfx9 = lv == GfxLevel::Gfx9;
  if (!cache_bits_legacy(c, gfx10 || gfx11)) [[unlikely]] return;
  if (a.lds && !(gfx9 || gfx10)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (a.lds && seg == 0) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  // Before GFX11 scratch takes its address from either an SGPR or a VGPR, not both (GFX11 adds sve for the VGPR form).
  if (seg == 1 && has_saddr && vgpr_address && !gfx11) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }

  if (lv == GfxLevel::Gfx7 || lv == GfxLevel::Gfx8) {
    // GFX7/8 FLAT: no segment, no offset, no saddr.
    if (offset != 0) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    const uint32_t w[2] = {kFlat | uint32_t{opc} << 18 | uint32_t{c.slc} << 17 | uint32_t{c.glc} << 16,
                           uint32_t{vdst} << 24 | uint32_t{vdata} << 8 | addr};
    (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
    return;
  }
  if (below(target_, GfxLevel::Gfx7)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }

  // The saddr field: 0x7F for none on GFX9, NULL from GFX10 on.
  uint16_t saddr = 0x7F;
  if (has_saddr || !gfx9) {
    if (!operand(has_saddr ? a.saddr : null(), Slot::ScalarDst, kNoMsb, nullptr, &saddr)) [[unlikely]] return;
  }
  uint32_t w0 = kFlat | uint32_t{opc} << 18;
  uint32_t w1 = uint32_t{vdst} << 24 | uint32_t{saddr} << 16 | uint32_t{vdata} << 8 | addr;
  if (gfx9) {
    // Offsets: FLAT 0..4095; GLOBAL/SCRATCH a 13-bit signed field, negative offsets broken with saddr (section 16).
    const bool in_range = seg == 0 ? (offset >= 0 && offset <= 4095) : (fits_signed(offset, 13) && !(offset < 0 && has_saddr));
    if (!in_range) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    w0 |= uint32_t{c.slc} << 17 | uint32_t{c.glc} << 16 | seg << 14 | uint32_t{a.lds} << 13 | (static_cast<uint32_t>(offset) & 0x1FFFu);
    w1 |= uint32_t{acc} << 23;
  } else if (gfx10) {
    // A 12-bit signed offset; FLAT must use 0 (FlatSegmentOffsetBug).
    const bool in_range = seg == 0 ? offset == 0 : fits_signed(offset, 12);
    if (!in_range) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    w0 |= uint32_t{c.slc} << 17 | uint32_t{c.glc} << 16 | seg << 14 | uint32_t{a.lds} << 13 | uint32_t{c.dlc} << 12 |
          (static_cast<uint32_t>(offset) & 0xFFFu);
  } else {
    // GFX11: a 13-bit signed offset; sve marks a scratch access with a VGPR address.
    if (!fits_signed(offset, 13)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    w0 |= seg << 16 | uint32_t{c.slc} << 15 | uint32_t{c.glc} << 14 | uint32_t{c.dlc} << 13 | (static_cast<uint32_t>(offset) & 0x1FFFu);
    w1 |= uint32_t{seg == 1 && vgpr_address} << 23;
  }
  const uint32_t w[2] = {w0, w1};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

// ---------------------------------------------------------------- export (5.2.10)

void AmdIsaAssembler::exp(const ExportArgs& a) {
  if (!ok()) return;
  // EXP exists on every level but GFX12.5 (compute only, 5.9.1).
  if (target_.level == GfxLevel::Gfx12_5) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const bool legacy = below(target_, GfxLevel::Gfx11);   // GFX6 to GFX10.3
  const uint32_t t = a.target;
  const bool mrt = t <= 8, null_target = t == 9, pos = t >= 12 && t <= 16, prim = t == 20, dual = t == 21 || t == 22;
  const bool param = t >= 32 && t <= 63;
  if (!(mrt || null_target || pos || prim || dual || param)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if ((null_target && !legacy) || (param && !legacy) || (prim && below(target_, GfxLevel::Gfx10)) || (dual && legacy)) [[unlikely]] {
    fail(EncodeStatus::NotOnTarget);
    return;
  }
  if (a.enable > 0xF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (((a.vm || a.compr) && !legacy) || (a.row_en && legacy)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  // Tahiti, Pitcairn, Cape Verde: an MRT or MRTZ export must enable channel 0 (section 16).
  if ((target_.quirks & kQuirkExportChannel0) != 0 && mrt && (a.enable & 1u) == 0) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  // Compressed exports pack two 16-bit pairs per VGPR: vsrc0 holds channels 0/1, vsrc1 channels 2/3, vsrc2/vsrc3 are unused.
  uint16_t src[4] = {0, 0, 0, 0};
  for (uint32_t i = 0; i < 4; ++i) {
    const bool used = a.compr ? (i < 2 && (a.enable >> (2 * i) & 3u) != 0) : ((a.enable >> i) & 1u) != 0;
    if (a.compr && i >= 2 && a.src[i].kind != OperandKind::None) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
    if (used && a.src[i].kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
    if (!vgpr_field(a.src[i], kNoMsb, &src[i])) [[unlikely]] return;
  }
  const uint32_t prefix = (target_.level == GfxLevel::Gfx8 || target_.level == GfxLevel::Gfx9) ? kExpGfx8 : kExpOther;
  const uint32_t w[2] = {prefix | uint32_t{a.row_en} << 13 | uint32_t{a.vm} << 12 | uint32_t{a.done} << 11 | uint32_t{a.compr} << 10 | t << 4 |
                             a.enable,
                         uint32_t{src[3]} << 24 | uint32_t{src[2]} << 16 | uint32_t{src[1]} << 8 | src[0]};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

// ---------------------------------------------------------------- interpolation (5.2.5)

void AmdIsaAssembler::vintrp(Vintrp op, const Operand& vdst, const Operand& vsrc, uint32_t attr, uint32_t chan) {
  if (!ok()) return;
  if (op == Vintrp::v_interp_mov_f32) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // takes a vertex: vintrp_mov
  const uint16_t opc = column_opcode(Format::Vintrp, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (attr > 63 || chan > 3 || opc > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  uint16_t d = 0, s = 0;
  if (vdst.kind != OperandKind::Vgpr || vsrc.kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (!vgpr_field(vdst, kNoMsb, &d) || !vgpr_field(vsrc, kNoMsb, &s)) [[unlikely]] return;
  const uint32_t prefix = (target_.level == GfxLevel::Gfx8 || target_.level == GfxLevel::Gfx9) ? kVintrpGfx8 : kVintrpOther;
  const uint32_t w[1] = {prefix | uint32_t{d} << 18 | uint32_t{opc} << 16 | attr << 10 | chan << 8 | s};
  (void)put(ArrayView<const uint32_t>(w, 1), Literal{});
}

void AmdIsaAssembler::vintrp_mov(const Operand& vdst, uint32_t vertex, uint32_t attr, uint32_t chan) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Vintrp, static_cast<uint32_t>(Vintrp::v_interp_mov_f32));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (vertex > 2 || attr > 63 || chan > 3 || opc > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  uint16_t d = 0;
  if (vdst.kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (!vgpr_field(vdst, kNoMsb, &d)) [[unlikely]] return;
  const uint32_t prefix = (target_.level == GfxLevel::Gfx8 || target_.level == GfxLevel::Gfx9) ? kVintrpGfx8 : kVintrpOther;
  const uint32_t w[1] = {prefix | uint32_t{d} << 18 | uint32_t{opc} << 16 | attr << 10 | chan << 8 | vertex};
  (void)put(ArrayView<const uint32_t>(w, 1), Literal{});
}

void AmdIsaAssembler::vintrp_vop3(Vop3Opcode op, const Operand& vdst, const Operand& src0, const Operand& src2, uint32_t attr, uint32_t chan,
                                  bool high, const Vop3Mods& mods) {
  if (!ok()) return;
  // GFX8 to GFX10.3 only (the VOP3 interpolation forms; 5.2.5).
  if (below(target_, GfxLevel::Gfx8) || at_least(target_, GfxLevel::Gfx11)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const bool interp16 = op.format == Format::Vop3 &&
                        (op.index == static_cast<uint16_t>(Vop3::v_interp_p1ll_f16) || op.index == static_cast<uint16_t>(Vop3::v_interp_p1lv_f16) ||
                         op.index == static_cast<uint16_t>(Vop3::v_interp_p2_f16) || op.index == static_cast<uint16_t>(Vop3::v_interp_p2_hi_f16) ||
                         op.index == static_cast<uint16_t>(Vop3::v_interp_p2_legacy_f16));
  if (!interp16 && op.format != Format::Vintrp) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const uint16_t opc = vop3_promoted_opcode(target_, op);
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x3FF || attr > 63 || chan > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (mods.abs > 7 || mods.neg > 7 || mods.opsel > 15 || mods.omod > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (vdst.kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t d = 0, s0 = 0, s2 = 0;
  if (!operand(vdst, Slot::VgprOnly, kNoMsb, nullptr, &d) || !operand(src0, Slot::VectorSrc, kNoMsb, nullptr, &s0)) [[unlikely]] return;
  if (src2.kind != OperandKind::None && !operand(src2, Slot::VectorSrc, kNoMsb, nullptr, &s2)) [[unlikely]] return;
  if (src0.kind == OperandKind::LdsDirect || src2.kind == OperandKind::LdsDirect) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const uint32_t prefix = vop3_family(target_.level) == Vop3Family::Gfx10 ? kVop3Gfx10 : kVop3Gfx6;
  const uint32_t w[2] = {prefix | uint32_t{opc} << 16 | uint32_t{mods.clamp} << 15 | uint32_t{mods.opsel} << 11 | uint32_t{mods.abs} << 8 | d,
                         uint32_t{mods.neg} << 29 | uint32_t{mods.omod} << 27 | uint32_t{s2} << 18 | uint32_t{s0} << 9 | uint32_t{high} << 8 |
                             chan << 6 | attr};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

void AmdIsaAssembler::vinterp(Vinterp op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const VinterpMods& mods) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Vinterp, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x7F || mods.neg > 7 || mods.opsel > 15 || mods.wait_exp > 7) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  uint16_t d = 0, s[3] = {0, 0, 0};
  if (!operand(vdst, Slot::VgprOnly, 0, nullptr, &d)) [[unlikely]] return;
  const Operand* sources[3] = {&src0, &src1, &src2};
  for (uint32_t i = 0; i < 3; ++i) {
    if (!operand(*sources[i], Slot::VectorSrc, 1 + i, nullptr, &s[i])) [[unlikely]] return;   // no literal in VINTERP
  }
  const uint32_t w[2] = {kVinterp | uint32_t{opc} << 16 | uint32_t{mods.clamp} << 15 | uint32_t{mods.opsel} << 11 | uint32_t{mods.wait_exp} << 8 | d,
                         uint32_t{mods.neg} << 29 | uint32_t{s[2]} << 18 | uint32_t{s[1]} << 9 | s[0]};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

void AmdIsaAssembler::ldsdir(Ldsdir op, const Operand& vdst, uint32_t attr, uint32_t chan, uint32_t wait_vdst, bool wait_vsrc) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Ldsdir, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (wait_vsrc && below(target_, GfxLevel::Gfx12)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 3 || attr > 63 || chan > 3 || wait_vdst > 15) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (op == Ldsdir::lds_direct_load && (attr != 0 || chan != 0)) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // reads M0's address
  if (vdst.kind != OperandKind::Vgpr) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t d = 0;
  if (!vgpr_field(vdst, 0, &d)) [[unlikely]] return;
  const uint32_t w[1] = {kLdsdir | uint32_t{wait_vsrc} << 23 | uint32_t{opc} << 20 | wait_vdst << 16 | attr << 10 | chan << 8 | d};
  (void)put(ArrayView<const uint32_t>(w, 1), Literal{});
}

// ---------------------------------------------------------------- CDNA matrix instructions (5.8)

bool AmdIsaAssembler::mai_words(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                                const MaiMods& m, uint32_t* w0, uint32_t* w1) {
  if (m.cbsz > 7 || m.abid > 15 || m.blgp > 7 || opcode > 0x7F) [[unlikely]] return fail(EncodeStatus::FieldRange);
  // vdst and a register src2 share acc_cd. gfx908 has no acc_cd: its matrix results and accumulators are always AGPRs.
  const bool gfx908 = target_.cdna == Cdna::Gfx908;
  if (!is_register(vdst) || !is_register(src0) || !is_register(src1)) [[unlikely]] return fail(EncodeStatus::BadOperand);
  if (gfx908 && vdst.kind != OperandKind::Agpr) [[unlikely]] return fail(EncodeStatus::BadOperand);
  if (is_register(src2) && src2.kind != vdst.kind) [[unlikely]] return fail(EncodeStatus::BadOperand);
  const bool src2_constant = src2.kind == OperandKind::InlineInt || src2.kind == OperandKind::InlineFloat;
  if (!is_register(src2) && !src2_constant) [[unlikely]] return fail(EncodeStatus::BadOperand);
  const Operand* regs[4] = {&vdst, &src0, &src1, &src2};
  for (const Operand* r : regs) {
    if (is_register(*r) && (r->index >= 256 || r->high)) [[unlikely]] return fail(EncodeStatus::BadOperand);
  }
  uint16_t d = 0, s0 = 0, s1 = 0, s2 = 0;
  if (!operand(as_vgpr(vdst), Slot::VgprOnly, kNoMsb, nullptr, &d) || !operand(as_vgpr(src0), Slot::VectorSrc, kNoMsb, nullptr, &s0) ||
      !operand(as_vgpr(src1), Slot::VectorSrc, kNoMsb, nullptr, &s1) || !operand(as_vgpr(src2), Slot::VectorSrc, kNoMsb, nullptr, &s2)) [[unlikely]]
    return false;
  const uint32_t acc_cd = !gfx908 && vdst.kind == OperandKind::Agpr;
  *w0 = kVop3pGfx9 | uint32_t{opcode} << 16 | acc_cd << 15 | uint32_t{m.abid} << 11 | uint32_t{m.cbsz} << 8 | d;
  *w1 = uint32_t{m.blgp} << 29 | uint32_t{src1.kind == OperandKind::Agpr} << 28 | uint32_t{src0.kind == OperandKind::Agpr} << 27 |
        uint32_t{s2} << 18 | uint32_t{s1} << 9 | s0;
  return true;
}

void AmdIsaAssembler::mfma(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const MaiMods& mods) {
  if (!ok()) return;
  const uint8_t bit = cdna_bit(target_.cdna);
  if (bit == 0) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  // The moves and the scale load have their own encoders.
  if (opcode == kMfmaLdScale || opcode == kAccvgprRead || opcode == kAccvgprWrite) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (find_cdna_matrix(opcode, bit, false) == nullptr) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  uint32_t w[2] = {0, 0};
  if (!mai_words(opcode, vdst, src0, src1, src2, mods, &w[0], &w[1])) [[unlikely]] return;
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

void AmdIsaAssembler::mfma_scaled(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                                  const MfmaScale& scale, const MaiMods& mods) {
  if (!ok()) return;
  if (target_.cdna != Cdna::Gfx950) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const CdnaMatrixRow* row = find_cdna_matrix(opcode, kCdnaGfx950, true);
  if (row == nullptr || !row->scaled) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (mods.abid != 0) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // the format sets abid = 1
  if (scale.opsel > 3 || scale.opsel_hi > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  uint16_t ss0 = 0, ss1 = 0;
  if (!operand(scale.src0, Slot::VectorSrc, kNoMsb, nullptr, &ss0) || !operand(scale.src1, Slot::VectorSrc, kNoMsb, nullptr, &ss1)) [[unlikely]] return;
  MaiMods m = mods;
  m.abid = 1;
  uint32_t w[4] = {kVop3pGfx9 | uint32_t{kMfmaLdScale} << 16 | uint32_t{scale.opsel} << 11, uint32_t{scale.opsel_hi} << 27 | uint32_t{ss1} << 9 | ss0,
                   0, 0};
  if (!mai_words(opcode, vdst, src0, src1, src2, m, &w[2], &w[3])) [[unlikely]] return;
  (void)put(ArrayView<const uint32_t>(w, 4), Literal{});
}

// v_accvgpr_read_b32 / v_accvgpr_write_b32: VOP3P-encoded with opsel_hi = 7 and no acc bits; the opcode says which operand is an AGPR
// (LLVM's encodings, recorded in the status file).
void AmdIsaAssembler::accvgpr_read(const Operand& vdst, const Operand& asrc) {
  if (!ok()) return;
  if (target_.cdna == Cdna::None) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (vdst.kind != OperandKind::Vgpr || asrc.kind != OperandKind::Agpr || asrc.index >= 256) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t d = 0, s = 0;
  if (!operand(vdst, Slot::VgprOnly, kNoMsb, nullptr, &d) || !operand(as_vgpr(asrc), Slot::VectorSrc, kNoMsb, nullptr, &s)) [[unlikely]] return;
  const uint32_t w[2] = {kVop3pGfx9 | uint32_t{kAccvgprRead} << 16 | 1u << 14 | d, 3u << 27 | s};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

void AmdIsaAssembler::accvgpr_write(const Operand& adst, const Operand& src) {
  if (!ok()) return;
  if (target_.cdna == Cdna::None) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const bool src_ok = src.kind == OperandKind::Vgpr || src.kind == OperandKind::InlineInt || src.kind == OperandKind::InlineFloat;
  if (adst.kind != OperandKind::Agpr || adst.index >= 256 || !src_ok) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t d = 0, s = 0;
  if (!operand(as_vgpr(adst), Slot::VgprOnly, kNoMsb, nullptr, &d) || !operand(src, Slot::VectorSrc, kNoMsb, nullptr, &s)) [[unlikely]] return;
  const uint32_t w[2] = {kVop3pGfx9 | uint32_t{kAccvgprWrite} << 16 | 1u << 14 | d, 3u << 27 | s};
  (void)put(ArrayView<const uint32_t>(w, 2), Literal{});
}

void AmdIsaAssembler::cdna_pk_f32(CdnaPackedF32 op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                                  const Vop3pMods& mods) {
  if (!ok()) return;
  if (!memory_acc(target_)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }   // gfx90a and later
  if (op == CdnaPackedF32::v_pk_mov_b32 && src2.kind != OperandKind::None) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  (void)vop3p_words(static_cast<uint16_t>(op), vdst, src0, src1, src2, mods, VopExtension());
}

// ---------------------------------------------------------------- GFX12.5 scaled WMMA (VOP3PX2, 5.9.2)

void AmdIsaAssembler::wmma_scaled(Vop3p op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                                  const Operand& scale_src0, const Operand& scale_src1, const WmmaScaleMods& m) {
  if (!ok()) return;
  const bool scale16 = op == Vop3p::v_wmma_scale16_f32_16x16x128_f8f6f4 || op == Vop3p::v_wmma_scale16_f32_32x16x128_f4;
  const bool scale32 = op == Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4 || op == Vop3p::v_wmma_scale_f32_32x16x128_f4;
  if (!scale16 && !scale32) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const uint16_t opc = column_opcode(Format::Vop3p, static_cast<uint32_t>(op));
  const uint16_t ld = column_opcode(Format::Vop3p, static_cast<uint32_t>(scale16 ? Vop3p::v_wmma_ld_scale16_paired_b64 : Vop3p::v_wmma_ld_scale_paired_b32));
  if (opc == kNo || ld == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const bool has_format = op == Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4 || op == Vop3p::v_wmma_scale16_f32_16x16x128_f8f6f4;
  if (m.a_format > 7 || m.b_format > 7 || m.a_scale > 1 || m.b_scale > 1 || m.a_scale_format > 3 || m.b_scale_format > 3 || m.neg_lo > 7 ||
      m.neg_hi > 7 || opc > 0xFF || ld > 0xFF) [[unlikely]] {
    fail(EncodeStatus::FieldRange);
    return;
  }
  if (!has_format && (m.a_format != 0 || m.b_format != 0)) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  uint16_t d = 0, s[3] = {0, 0, 0}, ss0 = 0, ss1 = 0;
  if (!operand(vdst, Slot::VgprOnly, 0, nullptr, &d)) [[unlikely]] return;
  const Operand* sources[3] = {&src0, &src1, &src2};
  for (uint32_t i = 0; i < 3; ++i) {
    if (!operand(*sources[i], Slot::VectorSrc, 1 + i, nullptr, &s[i])) [[unlikely]] return;
  }
  // The scale sources ignore the VGPR MSBs (5.9.5): they address v0-v255 directly.
  if (!operand(scale_src0, Slot::VectorSrc, kNoMsb, nullptr, &ss0) || !operand(scale_src1, Slot::VectorSrc, kNoMsb, nullptr, &ss1)) [[unlikely]] return;
  // Matrix B's format is a three-bit value at bits 78 (bit 2), 124 (bit 1) and 123 (bit 0); 7 for a shape without the field.
  const uint32_t bfmt = has_format ? m.b_format : 7u;
  constexpr uint32_t kUnusedScaleSrc2 = 128;   // inline 0
  const uint32_t w[4] = {
      kVop3pGfx10 | uint32_t{ld} << 16 | uint32_t{m.b_reuse} << 14 | uint32_t{m.a_reuse} << 13 | uint32_t{m.a_scale} << 11 | uint32_t{m.b_scale_format} << 8,
      uint32_t{m.a_scale_format} << 29 | uint32_t{m.b_scale} << 27 | kUnusedScaleSrc2 << 18 | uint32_t{ss1} << 9 | ss0,
      kVop3pGfx10 | uint32_t{opc} << 16 | uint32_t{m.clamp} << 15 | (bfmt >> 2 & 1u) << 14 | uint32_t{m.a_format} << 11 | uint32_t{m.neg_hi} << 8 | d,
      uint32_t{m.neg_lo} << 29 | (bfmt >> 1 & 1u) << 28 | (bfmt & 1u) << 27 | uint32_t{s[2]} << 18 | uint32_t{s[1]} << 9 | s[0]};
  (void)put(ArrayView<const uint32_t>(w, 4), Literal{});
}

}  // namespace hardware::amd_isa
