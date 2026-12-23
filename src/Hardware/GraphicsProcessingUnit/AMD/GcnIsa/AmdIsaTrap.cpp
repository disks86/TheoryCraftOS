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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTrap.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;   // LO holds address bits 39:8, HI [7:0] bits 47:40

// The TBA_LO byte address of a GFX6-8 stage (8.1).
Optional<uint32_t> stage_trap_base(HwStage stage) {
  switch (stage) {
    case HwStage::Ps: return 0xB000u;
    case HwStage::Vs: return 0xB100u;
    case HwStage::Gs: return 0xB200u;
    case HwStage::Es: return 0xB300u;
    case HwStage::Hs: return 0xB400u;
    case HwStage::Ls: return 0xB500u;
    case HwStage::Cs: return 0xB838u;
  }
  return {};
}

TrapStatus check_addresses(uint64_t tba, uint64_t tma) {
  if (((tba | tma) & 0xFF) != 0) [[unlikely]] return TrapStatus::Misaligned;
  if (tba >= kAddressLimit || tma >= kAddressLimit) [[unlikely]] return TrapStatus::AddressTooHigh;
  return TrapStatus::Ok;
}

constexpr uint32_t lo_word(uint64_t address) { return static_cast<uint32_t>(address >> 8); }
constexpr uint32_t hi_word(uint64_t address) { return static_cast<uint32_t>(address >> 40) & 0xFFu; }

// A register write through the database (ShaderReg known) or at a raw address (the registers the companion does not list).
TrapStatus database_write(ShaderReg reg, RegLevel level, bool has_data_field, uint32_t value, RegWrite* out) {
  RegisterBuilder b(reg, level);
  if (has_data_field) {
    b.set(RegField::Data, value);
  } else {
    b.set_raw(value);
  }
  const Optional<uint32_t> v = b.value();
  if (!v) [[unlikely]] return TrapStatus::Register;
  *out = RegWrite{b.address(), *v, reg};
  return TrapStatus::Ok;
}

constexpr TrapDumpReg kOrderGfx8[10] = {
    TrapDumpReg::Status,   TrapDumpReg::Mode,  TrapDumpReg::Trapsts,  TrapDumpReg::HwId,     TrapDumpReg::GprAlloc,
    TrapDumpReg::LdsAlloc, TrapDumpReg::IbSts, TrapDumpReg::Reserved, TrapDumpReg::Reserved, TrapDumpReg::Reserved,
};
constexpr TrapDumpReg kOrderGfx12[10] = {
    TrapDumpReg::StatePriv,    TrapDumpReg::Mode,         TrapDumpReg::Status,   TrapDumpReg::GprAlloc, TrapDumpReg::LdsAlloc,
    TrapDumpReg::IbSts,        TrapDumpReg::ExcpFlagPriv, TrapDumpReg::ExcpFlagUser, TrapDumpReg::TrapCtrl, TrapDumpReg::HwId,
};

}  // namespace

const char* trap_status_name(TrapStatus status) {
  switch (status) {
    case TrapStatus::Ok: return "ok";
    case TrapStatus::NotOnLevel: return "not on level";
    case TrapStatus::Misaligned: return "misaligned";
    case TrapStatus::AddressTooHigh: return "address too high";
    case TrapStatus::NotAllowed: return "not allowed";
    case TrapStatus::Register: return "register";
  }
  return "?";
}

TrapStatus trap_stage_registers(const IsaTarget& t, HwStage stage, uint64_t tba, uint64_t tma, TrapStageRegisters* out) {
  if (at_least(t, GfxLevel::Gfx9)) [[unlikely]] return TrapStatus::NotOnLevel;
  if (!stage_exists(t, stage, false)) [[unlikely]] return TrapStatus::NotAllowed;
  const Optional<RegLevel> level = layout_level(t, stage);
  const Optional<uint32_t> base = stage_trap_base(stage);
  if (!level || !base) [[unlikely]] return TrapStatus::NotOnLevel;
  const TrapStatus address_status = check_addresses(tba, tma);
  if (address_status != TrapStatus::Ok) [[unlikely]] return address_status;

  TrapStageRegisters r;
  if (stage == HwStage::Cs) {
    TrapStatus s = database_write(ShaderReg::ComputeTbaLo, *level, false, lo_word(tba), &r.tba_lo);
    if (s == TrapStatus::Ok) s = database_write(ShaderReg::ComputeTbaHi, *level, true, hi_word(tba), &r.tba_hi);
    if (s == TrapStatus::Ok) s = database_write(ShaderReg::ComputeTmaLo, *level, false, lo_word(tma), &r.tma_lo);
    if (s == TrapStatus::Ok) s = database_write(ShaderReg::ComputeTmaHi, *level, true, hi_word(tma), &r.tma_hi);
    if (s != TrapStatus::Ok) [[unlikely]] return s;
  } else if (stage == HwStage::Ps) {
    TrapStatus s = database_write(ShaderReg::SpiShaderTbaLoPs, *level, false, lo_word(tba), &r.tba_lo);
    if (s == TrapStatus::Ok) s = database_write(ShaderReg::SpiShaderTmaLoPs, *level, false, lo_word(tma), &r.tma_lo);
    if (s != TrapStatus::Ok) [[unlikely]] return s;
    r.tba_hi = RegWrite{*base + 4, hi_word(tba), ShaderReg{}};
    r.tma_hi = RegWrite{*base + 12, hi_word(tma), ShaderReg{}};
  } else {
    // The register companion lists only the PS and compute registers; the other stages follow at the offsets of 8.1.
    r.tba_lo = RegWrite{*base, lo_word(tba), ShaderReg{}};
    r.tba_hi = RegWrite{*base + 4, hi_word(tba), ShaderReg{}};
    r.tma_lo = RegWrite{*base + 8, lo_word(tma), ShaderReg{}};
    r.tma_hi = RegWrite{*base + 12, hi_word(tma), ShaderReg{}};
  }
  // The database addresses must agree with 8.1's (TBA_LO at the stage base, TMA_LO 8 bytes after it).
  if (r.tba_lo.address != *base || r.tba_hi.address != *base + 4 || r.tma_lo.address != *base + 8 || r.tma_hi.address != *base + 12)
      [[unlikely]] {
    return TrapStatus::Register;
  }
  *out = r;
  return TrapStatus::Ok;
}

TrapStatus trap_vmid_registers(const IsaTarget& t, uint64_t tba, uint64_t tma, bool trap_enable, TrapVmidRegisters* out) {
  GcRegister first;
  bool has_trap_en = true;
  switch (t.level) {
    case GfxLevel::Gfx9: first = GcRegister{0x031C, 0}; has_trap_en = false; break;
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3: first = GcRegister{0x10BC, 0}; break;
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5:
    case GfxLevel::Gfx12: first = GcRegister{0x09E6, 1}; break;
    default: return TrapStatus::NotOnLevel;
  }
  if (!has_trap_en && !trap_enable) [[unlikely]] return TrapStatus::NotAllowed;
  const TrapStatus address_status = check_addresses(tba, tma);
  if (address_status != TrapStatus::Ok) [[unlikely]] return address_status;
  const uint32_t enable = has_trap_en && trap_enable ? kSqShaderTrapEn : 0u;
  const auto at = [&](uint32_t n) { return GcRegister{first.offset + n, first.base_index}; };
  *out = TrapVmidRegisters{GcRegWrite{at(0), lo_word(tba)}, GcRegWrite{at(1), hi_word(tba) | enable}, GcRegWrite{at(2), lo_word(tma)},
                           GcRegWrite{at(3), hi_word(tma)}};
  return TrapStatus::Ok;
}

Optional<CwsrTrapArea> cwsr_trap_area(uint64_t base, uint64_t page_size) {
  if (page_size < 4096 || (page_size & (page_size - 1)) != 0) [[unlikely]] return {};
  if ((base & (page_size - 1)) != 0) [[unlikely]] return {};
  // Two pages, checked against 2^48 without overflowing (page_size <= 2^63 here, so 2 * page_size could wrap: compare stepwise).
  if (base >= kAddressLimit || page_size > (kAddressLimit - base) / 2) [[unlikely]] return {};
  return CwsrTrapArea{base, base + page_size + 2048, 2 * page_size};
}

EncodeStatus emit_read_tma(AmdIsaAssembler& code, uint32_t sdst) {
  const IsaTarget& t = code.target();
  if ((sdst & 1) != 0) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return code.status();
  }
  if (below(t, GfxLevel::Gfx9)) {
    code.sop1(Sop1::s_mov_b64, sgpr(sdst), special(OperandKind::TmaLo));
  } else if (below(t, GfxLevel::Gfx11)) {
    const Optional<uint16_t> lo = hwreg_imm(t, hwreg::kTmaLo);
    const Optional<uint16_t> hi = hwreg_imm(t, hwreg::kTmaHi);
    if (!lo || !hi) [[unlikely]] {
      code.set_error(EncodeStatus::NotOnTarget);
      return code.status();
    }
    code.sopk(Sopk::s_getreg_b32, sgpr(sdst), *lo);
    code.sopk(Sopk::s_getreg_b32, sgpr(sdst + 1), *hi);
  } else {
    const Optional<uint16_t> message = sendmsg_rtn_imm(t, MessageRtn::GetTma);
    if (!message) [[unlikely]] {
      code.set_error(EncodeStatus::NotOnTarget);
      return code.status();
    }
    // The message travels in the 8-bit src0 field as 128 + n, which is the operand number of the inline integer n.
    code.sop1(Sop1::s_sendmsg_rtn_b64, sgpr(sdst), inline_int(static_cast<int32_t>(*message) - 128));
  }
  return code.status();
}

Optional<TrapEntry> decode_trap_entry(const IsaTarget& t, uint32_t ttmp0, uint32_t ttmp1) {
  if (at_least(t, GfxLevel::Gfx12_5)) [[unlikely]] return {};
  TrapEntry e;
  e.pc = ttmp0 | static_cast<uint64_t>(ttmp1 & 0xFFFFu) << 32;
  if (t.level == GfxLevel::Gfx12) {
    e.trap_id = static_cast<uint8_t>(ttmp1 >> 28);
    e.faulting_pc = e.pc;
    return e;
  }
  e.trap_id = static_cast<uint8_t>(ttmp1 >> 16);
  e.host_trap = ((ttmp1 >> 24) & 1u) != 0;
  e.pc_rewind = static_cast<uint8_t>((ttmp1 >> 25) & 0xFu);
  e.has_rewind = true;
  e.faulting_pc = (e.pc - static_cast<uint64_t>(e.pc_rewind) * 4) & (kAddressLimit - 1);
  return e;
}

const char* trap_dump_reg_name(TrapDumpReg reg) {
  switch (reg) {
    case TrapDumpReg::Status: return "STATUS";
    case TrapDumpReg::Mode: return "MODE";
    case TrapDumpReg::Trapsts: return "TRAPSTS";
    case TrapDumpReg::HwId: return "HW_ID";
    case TrapDumpReg::GprAlloc: return "GPR_ALLOC";
    case TrapDumpReg::LdsAlloc: return "LDS_ALLOC";
    case TrapDumpReg::IbSts: return "IB_STS";
    case TrapDumpReg::StatePriv: return "STATE_PRIV";
    case TrapDumpReg::ExcpFlagPriv: return "EXCP_FLAG_PRIV";
    case TrapDumpReg::ExcpFlagUser: return "EXCP_FLAG_USER";
    case TrapDumpReg::TrapCtrl: return "TRAP_CTRL";
    case TrapDumpReg::Reserved: return "reserved";
  }
  return "?";
}

ArrayView<const TrapDumpReg> trap_dump_register_order(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx8) || at_least(t, GfxLevel::Gfx12_5)) return {};
  if (t.level == GfxLevel::Gfx12) return ArrayView<const TrapDumpReg>(kOrderGfx12, 10);
  return ArrayView<const TrapDumpReg>(kOrderGfx8, 10);
}

Optional<TrapDumpView> TrapDumpView::parse(const IsaTarget& t, ConstByteView tma_area) {
  if (trap_dump_register_order(t).size() == 0) [[unlikely]] return {};
  ConstByteView dump;
  if (!tma_area.try_subview(Slice(trap_dump::kOffsetInTma, trap_dump::kBytes), &dump)) [[unlikely]] return {};
  return TrapDumpView(t, tma_area, dump);
}

uint32_t TrapDumpView::dword(uint32_t offset) const {
  ConstByteView bytes;
  if (!dump_.try_subview(Slice(offset, 4), &bytes)) [[unlikely]] return 0;
  ByteReader r(bytes);
  return r.le32();
}

uint32_t TrapDumpView::descriptor_word(uint32_t i) const {
  ConstByteView bytes;
  if (i >= 4 || !tma_.try_subview(Slice(i * 4u, 4), &bytes)) [[unlikely]] return 0;
  ByteReader r(bytes);
  return r.le32();
}

Optional<uint32_t> TrapDumpView::hw_register(TrapDumpReg reg) const {
  if (reg == TrapDumpReg::Reserved) [[unlikely]] return {};
  const ArrayView<const TrapDumpReg> order = trap_dump_register_order(target_);
  uint32_t i = 0;
  for (const TrapDumpReg r : order) {
    if (r == reg) return dword(trap_dump::kHwRegs + i * 4);
    ++i;
  }
  return {};
}

Optional<uint32_t> TrapDumpView::sgpr(uint32_t index) const {
  if (index >= trap_dump::kSgprCount) [[unlikely]] return {};
  return dword(trap_dump::kSgprs + index * 4);
}

Optional<uint32_t> TrapDumpView::vgpr(uint32_t index, uint32_t lane) const {
  if (index >= trap_dump::kVgprCount || lane >= trap_dump::kLanes) [[unlikely]] return {};
  return dword(trap_dump::kVgprs + (index * trap_dump::kLanes + lane) * 4);
}

Optional<uint32_t> TrapDumpView::saved_vgpr(uint32_t index, uint32_t lane) const {
  if (index >= 2 || lane >= trap_dump::kLanes) [[unlikely]] return {};
  return dword(trap_dump::kSavedVgprs + (index * trap_dump::kLanes + lane) * 4);
}

Optional<uint32_t> TrapDumpView::lds_dword(uint32_t index) const {
  if (index >= trap_dump::kLdsDwords) [[unlikely]] return {};
  return dword(trap_dump::kLds + index * 4);
}

}  // namespace hardware::amd_isa
