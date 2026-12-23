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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaBinary.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint64_t kMaxProgramAddress = 1ull << 48;   // PGM_LO bits 39:8 and PGM_HI.MEM_BASE bits 47:40 (10.1)

constexpr uint32_t div_up(uint32_t value, uint32_t unit) { return value / unit + (value % unit != 0); }

// GFX12.5 compute: COMPUTE_PGM_RSRC1/2/3 as on GFX12 with the kernel-descriptor differences of 5.9.9.
constexpr uint32_t kGfx125FlatScratchIsNv = 1u << 27;      // RSRC1
constexpr uint32_t kGfx125UserSgprShift = 1, kGfx125UserSgprMask = 0x3Fu;   // RSRC2 [6:1]
constexpr uint32_t kGfx125NamedBarShift = 14;              // RSRC3 [16:14], units of 4 barriers
constexpr uint32_t kGfx125DynamicVgpr = 1u << 17;          // RSRC3
constexpr uint32_t kGfx125TcpSplitShift = 18;              // RSRC3 [20:18]
constexpr uint32_t kGfx125DidtThrottle = 1u << 21;         // RSRC3

bool is_gfx12_5(const IsaTarget& t) { return t.level == GfxLevel::Gfx12_5; }

struct Builder {
  ProgramError* error;
  ProgramStatus status = ProgramStatus::Ok;

  bool take(const RegisterBuilder& b, ShaderReg reg, uint32_t* out) {
    const Optional<uint32_t> v = b.value();
    if (!v) [[unlikely]] {
      if (status == ProgramStatus::Ok) {
        status = ProgramStatus::Register;
        if (error) *error = ProgramError{reg, b.failed_field(), b.status()};
      }
      return false;
    }
    *out = *v;
    return true;
  }
};

uint32_t all_ones(uint8_t width) { return width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u; }

}  // namespace

const char* hw_stage_name(HwStage stage) {
  switch (stage) {
    case HwStage::Ps: return "PS";
    case HwStage::Vs: return "VS";
    case HwStage::Gs: return "GS";
    case HwStage::Es: return "ES";
    case HwStage::Hs: return "HS";
    case HwStage::Ls: return "LS";
    case HwStage::Cs: return "CS";
  }
  return "?";
}

const char* program_status_name(ProgramStatus status) {
  switch (status) {
    case ProgramStatus::Ok: return "ok";
    case ProgramStatus::NotOnLevel: return "not on this level";
    case ProgramStatus::Misaligned: return "program address not 256-byte aligned";
    case ProgramStatus::AddressTooHigh: return "program address above 48 bits";
    case ProgramStatus::TooMany: return "count above the level's limit";
    case ProgramStatus::NotAllowed: return "combination not allowed";
    case ProgramStatus::Register: return "register field";
  }
  return "?";
}

bool stage_exists(const IsaTarget& t, HwStage stage, bool ngg) {
  if (is_gfx12_5(t)) return stage == HwStage::Cs && !ngg;   // compute only (5.9.1)
  switch (stage) {
    case HwStage::Ps:
    case HwStage::Cs:
    case HwStage::Hs: return !ngg;
    case HwStage::Vs: return !ngg && below(t, GfxLevel::Gfx11);
    case HwStage::Es:
    case HwStage::Ls: return !ngg && below(t, GfxLevel::Gfx9);
    case HwStage::Gs: return ngg ? at_least(t, GfxLevel::Gfx10) : below(t, GfxLevel::Gfx11);
  }
  return false;
}

Optional<uint32_t> ProgramRegisters::find(ShaderReg reg) const {
  for (const RegWrite& w : view())
    if (w.reg == reg) return w.value;
  return {};
}

Optional<RegLevel> layout_level(const IsaTarget& t, HwStage stage) {
  if (is_gfx12_5(t)) {
    if (stage != HwStage::Cs) [[unlikely]] return {};
    return RegLevel::Gfx12;
  }
  return register_level(t);
}

Optional<StageRegisters> stage_registers(const IsaTarget& t, HwStage stage) {
  if (t.level == GfxLevel::Gfx11_7 || t.level == GfxLevel::Gfx13) [[unlikely]] return {};
  if (is_gfx12_5(t) && stage != HwStage::Cs) [[unlikely]] return {};
  const bool merged = merged_stages(t);
  StageRegisters r;
  switch (stage) {
    case HwStage::Ps:
      r = {ShaderReg::SpiShaderPgmLoPs, ShaderReg::SpiShaderPgmHiPs, ShaderReg::SpiShaderPgmRsrc1Ps, ShaderReg::SpiShaderPgmRsrc2Ps,
           ShaderReg::SpiShaderPgmRsrc3Ps, ShaderReg::SpiShaderPgmRsrc4Ps, ShaderReg::SpiShaderUserDataPs0};
      break;
    case HwStage::Vs:
      if (at_least(t, GfxLevel::Gfx11)) [[unlikely]] return {};
      r = {ShaderReg::SpiShaderPgmLoVs, ShaderReg::SpiShaderPgmHiVs, ShaderReg::SpiShaderPgmRsrc1Vs, ShaderReg::SpiShaderPgmRsrc2Vs,
           ShaderReg::SpiShaderPgmRsrc3Vs, ShaderReg::SpiShaderPgmRsrc4Vs, ShaderReg::SpiShaderUserDataVs0};
      break;
    case HwStage::Gs:
      // GFX9+: the merged stage takes its program address from the ES slot and its resources from the GS registers (10.1). Its user
      // data: ES_0 on GFX9 (the only one the database lists there), GS_0 from GFX10.
      r = {merged ? ShaderReg::SpiShaderPgmLoEs : ShaderReg::SpiShaderPgmLoGs, merged ? ShaderReg::SpiShaderPgmHiEs : ShaderReg::SpiShaderPgmHiGs,
           ShaderReg::SpiShaderPgmRsrc1Gs, ShaderReg::SpiShaderPgmRsrc2Gs, ShaderReg::SpiShaderPgmRsrc3Gs, ShaderReg::SpiShaderPgmRsrc4Gs,
           t.level == GfxLevel::Gfx9 ? ShaderReg::SpiShaderUserDataEs0 : ShaderReg::SpiShaderUserDataGs0};
      break;
    case HwStage::Es:
      if (merged) [[unlikely]] return {};
      r = {ShaderReg::SpiShaderPgmLoEs, ShaderReg::SpiShaderPgmHiEs, ShaderReg::SpiShaderPgmRsrc1Es, ShaderReg::SpiShaderPgmRsrc2Es,
           ShaderReg::SpiShaderPgmRsrc3Es, {}, ShaderReg::SpiShaderUserDataEs0};
      break;
    case HwStage::Hs:
      // GFX9+: the LS slot carries the address; user data LS_0 on GFX9 (0xB430), HS_0 from GFX10.
      r = {merged ? ShaderReg::SpiShaderPgmLoLs : ShaderReg::SpiShaderPgmLoHs, merged ? ShaderReg::SpiShaderPgmHiLs : ShaderReg::SpiShaderPgmHiHs,
           ShaderReg::SpiShaderPgmRsrc1Hs, ShaderReg::SpiShaderPgmRsrc2Hs, ShaderReg::SpiShaderPgmRsrc3Hs, ShaderReg::SpiShaderPgmRsrc4Hs,
           t.level == GfxLevel::Gfx9 ? ShaderReg::SpiShaderUserDataLs0 : ShaderReg::SpiShaderUserDataHs0};
      break;
    case HwStage::Ls:
      if (merged) [[unlikely]] return {};
      r = {ShaderReg::SpiShaderPgmLoLs, ShaderReg::SpiShaderPgmHiLs, ShaderReg::SpiShaderPgmRsrc1Ls, ShaderReg::SpiShaderPgmRsrc2Ls,
           ShaderReg::SpiShaderPgmRsrc3Ls, {}, ShaderReg::SpiShaderUserDataLs0};
      break;
    case HwStage::Cs:
      r = {ShaderReg::ComputePgmLo, ShaderReg::ComputePgmHi, ShaderReg::ComputePgmRsrc1, ShaderReg::ComputePgmRsrc2, ShaderReg::ComputePgmRsrc3, {},
           ShaderReg::ComputeUserData0};
      break;
  }
  // Drop the members the level does not have (RSRC3 before GFX7, RSRC4 before GFX9/10, compute RSRC3 before GFX10, ...).
  const Optional<RegLevel> level = layout_level(t, stage);
  if (!level) [[unlikely]] return {};
  Optional<ShaderReg>* members[] = {&r.pgm_lo, &r.pgm_hi, &r.rsrc1, &r.rsrc2, &r.rsrc3, &r.rsrc4, &r.user_data};
  for (Optional<ShaderReg>* m : members)
    if (*m && find_register(**m, *level) == nullptr) *m = Optional<ShaderReg>();
  if (!r.pgm_lo || !r.rsrc1 || !r.rsrc2) [[unlikely]] return {};
  return r;
}

Optional<ProgramAddress> program_address(uint64_t address) {
  if ((address & (kShaderAlignment - 1)) != 0 || address >= kMaxProgramAddress) [[unlikely]] return {};
  return ProgramAddress{static_cast<uint32_t>(address >> 8), static_cast<uint32_t>(address >> 40)};
}

uint32_t max_user_sgprs(const IsaTarget& t, HwStage stage) {
  if (stage == HwStage::Cs) return is_gfx12_5(t) ? 63u : 31u;
  return at_least(t, GfxLevel::Gfx9) ? 32u : 31u;
}

Optional<uint32_t> user_data_address(const IsaTarget& t, HwStage stage, uint32_t index) {
  const Optional<StageRegisters> r = stage_registers(t, stage);
  if (!r || !r->user_data) [[unlikely]] return {};
  if (index >= max_user_sgprs(t, stage)) [[unlikely]] return {};
  const Optional<RegLevel> level = layout_level(t, stage);
  const RegVariant* v = find_register(*r->user_data, *level);
  return v->address + 4 * index;
}

Optional<RegisterPair> merged_pointer_registers(const IsaTarget& t, HwStage stage) {
  if ((stage != HwStage::Gs && stage != HwStage::Hs) || !merged_stages(t)) [[unlikely]] return {};
  const Optional<RegLevel> level = register_level(t);
  if (!level) [[unlikely]] return {};
  const bool gs = stage == HwStage::Gs;
  ShaderReg lo, hi;
  if (below(t, GfxLevel::Gfx11)) {
    lo = gs ? ShaderReg::SpiShaderUserDataAddrLoGs : ShaderReg::SpiShaderUserDataAddrLoHs;
    hi = gs ? ShaderReg::SpiShaderUserDataAddrHiGs : ShaderReg::SpiShaderUserDataAddrHiHs;
  } else {
    lo = gs ? ShaderReg::SpiShaderPgmLoGs : ShaderReg::SpiShaderPgmLoHs;
    hi = gs ? ShaderReg::SpiShaderPgmHiGs : ShaderReg::SpiShaderPgmHiHs;
  }
  const RegVariant* l = find_register(lo, *level);
  const RegVariant* h = find_register(hi, *level);
  if (l == nullptr || h == nullptr) [[unlikely]] return {};
  return RegisterPair{l->address, h->address};
}

uint32_t rsrc1_vgpr_granule(const IsaTarget& t, bool wave32) {
  if (!wave32) return 4;
  return is_gfx12_5(t) ? 16u : 8u;
}

Optional<uint32_t> rsrc1_vgprs(const IsaTarget& t, bool wave32, uint32_t vgprs) {
  const IsaLimits l = limits(t);
  if (wave32 ? !l.wave32 : !l.wave64) [[unlikely]] return {};
  // Architectural VGPRs per wave: 256, 1024 in wave32 on GFX12.5 (512 in wave64, which that level does not have). The CDNA unified
  // VGPR/AGPR file needs ACCUM_OFFSET, which the document does not lay out: the AGPR half is refused here (status file).
  const uint32_t max = is_gfx12_5(t) ? 1024u : 256u;
  if (vgprs > max) [[unlikely]] return {};
  const uint32_t n = vgprs == 0 ? 1u : vgprs;
  const uint32_t field = (n - 1) / rsrc1_vgpr_granule(t, wave32);
  if (field > 63) [[unlikely]] return {};
  return field;
}

Optional<uint32_t> rsrc1_sgprs(const IsaTarget& t, uint32_t sgprs) {
  if (at_least(t, GfxLevel::Gfx10)) return 0u;
  const IsaLimits l = limits(t);
  if (sgprs > l.max_sgprs_per_wave) [[unlikely]] return {};
  if (t.quirks & kQuirkSgprInitBug) return (96u - 1u) / 8u;
  uint32_t total = sgprs + 5;
  if (total > l.max_sgprs_per_wave) total = l.max_sgprs_per_wave;
  return (total - 1) / 8;
}

Optional<uint32_t> lds_size_field(const IsaTarget& t, HwStage stage, uint32_t bytes) {
  const IsaLimits l = limits(t);
  if (bytes > l.lds_bytes) [[unlikely]] return {};
  const uint32_t rounded = div_up(bytes, l.lds_alloc_granule) * l.lds_alloc_granule;
  const uint32_t unit = stage == HwStage::Ps ? l.lds_size_unit_ps : l.lds_size_unit;
  return div_up(rounded, unit);
}

ProgramStatus build_program_registers(const IsaTarget& t, const ShaderProgram& p, uint64_t address, bool write_pgm_hi, ProgramRegisters* out,
                                      ProgramError* error) {
  *out = ProgramRegisters();
  if (!stage_exists(t, p.stage, p.ngg) || (p.stage == HwStage::Gs && at_least(t, GfxLevel::Gfx11) && !p.ngg)) [[unlikely]]
    return ProgramStatus::NotOnLevel;
  const Optional<StageRegisters> regs = stage_registers(t, p.stage);
  const Optional<RegLevel> level = layout_level(t, p.stage);
  if (!regs || !level) [[unlikely]] return ProgramStatus::NotOnLevel;
  const Optional<ProgramAddress> addr = program_address(address);
  if (!addr) [[unlikely]] return (address & (kShaderAlignment - 1)) != 0 ? ProgramStatus::Misaligned : ProgramStatus::AddressTooHigh;

  // Counts and combinations.
  const Optional<uint32_t> vgpr_field = rsrc1_vgprs(t, p.wave32, p.vgprs);
  const Optional<uint32_t> sgpr_field = rsrc1_sgprs(t, p.sgprs);
  if (!vgpr_field || !sgpr_field) [[unlikely]] return p.wave32 && !limits(t).wave32 ? ProgramStatus::NotAllowed : ProgramStatus::TooMany;
  if (p.user_sgprs > max_user_sgprs(t, p.stage)) [[unlikely]] return ProgramStatus::TooMany;
  if (p.wgp_mode && (is_gfx12_5(t) || (p.ngg && at_least(t, GfxLevel::Gfx10_3)))) [[unlikely]] return ProgramStatus::NotAllowed;
  if (p.named_barriers != 0 && (!is_gfx12_5(t) || p.named_barriers > 16 || p.named_barriers % 4 != 0)) [[unlikely]] return ProgramStatus::NotAllowed;
  if ((p.tcp_split != 0 || p.didt_throttle || p.flat_scratch_is_nv) && !is_gfx12_5(t)) [[unlikely]] return ProgramStatus::NotAllowed;
  if (p.tcp_split > 7) [[unlikely]] return ProgramStatus::TooMany;
  Optional<uint32_t> lds_field = uint32_t{0};
  if (p.lds_bytes != 0) {
    lds_field = lds_size_field(t, p.stage, p.lds_bytes);
    if (!lds_field) [[unlikely]] return ProgramStatus::TooMany;
  }
  const bool compute = p.stage == HwStage::Cs;
  const bool merged = merged_stages(t) && (p.stage == HwStage::Gs || p.stage == HwStage::Hs);
  // MEM_ORDERED: Mesa sets it on GFX10 to GFX11.x where the layout has it (11.3); GFX12 keeps the bit in compute only, unset.
  const bool mem_ordered = at_least(t, GfxLevel::Gfx10) && below(t, GfxLevel::Gfx12);
  const uint32_t shared_vgpr_blocks = div_up(p.shared_vgprs, 8);
  const Optional<uint32_t> pref = p.code_bytes != 0 ? inst_pref_size(t, p.code_bytes) : Optional<uint32_t>();

  if (p.late_alloc != 0 && p.stage != HwStage::Gs && p.stage != HwStage::Vs) [[unlikely]] return ProgramStatus::NotAllowed;
  Builder b{error};
  uint8_t n = 0;
  bool fifo_placed = false, lds_group_placed = false;
  bool push_failed = false;
  auto push = [&](ShaderReg reg, uint32_t value) {
    const RegVariant* v = find_register(reg, *level);
    if (v == nullptr || n >= sizeof(out->writes) / sizeof(out->writes[0])) [[unlikely]] {
      push_failed = true;   // a register the stage table names but the level's database lacks, or more writes than the result holds
      return;
    }
    out->writes[n++] = RegWrite{v->address, value, reg};
  };

  // PGM_LO / PGM_HI.
  push(*regs->pgm_lo, addr->lo);
  if (write_pgm_hi) {
    if (!regs->pgm_hi) [[unlikely]] return ProgramStatus::NotOnLevel;
    RegisterBuilder hi(*regs->pgm_hi, *level);
    hi.set(compute ? RegField::Data : RegField::MemBase, addr->hi);
    uint32_t v = 0;
    if (!b.take(hi, *regs->pgm_hi, &v)) [[unlikely]] return b.status;
    push(*regs->pgm_hi, v);
  }

  // RSRC1.
  {
    RegisterBuilder r(*regs->rsrc1, *level);
    r.set(RegField::Vgprs, *vgpr_field).set(RegField::Sgprs, *sgpr_field).set(RegField::Priority, p.priority).set(RegField::FloatMode, p.float_mode);
    if (r.has(RegField::Dx10Clamp)) r.set(RegField::Dx10Clamp, p.dx10_clamp ? 1u : 0u);
    r.set_if_nonzero(RegField::IeeeMode, p.ieee_mode);
    if (r.has(RegField::MemOrdered)) r.set(RegField::MemOrdered, mem_ordered ? 1u : 0u);
    r.set_if_nonzero(RegField::WgpMode, p.wgp_mode);
    r.set_if_nonzero(RegField::FwdProgress, p.fwd_progress);
    r.set_if_nonzero(RegField::Fp16Ovfl, p.fp16_overflow);
    r.set_if_nonzero(RegField::LoadProvokingVtx, p.load_provoking_vtx);
    switch (p.stage) {
      case HwStage::Vs:
      case HwStage::Es:
      case HwStage::Ls: r.set_if_nonzero(RegField::VgprCompCnt, p.vgpr_comp_cnt); break;
      case HwStage::Hs: r.set_if_nonzero(RegField::LsVgprCompCnt, p.vgpr_comp_cnt); break;
      case HwStage::Gs: r.set_if_nonzero(RegField::GsVgprCompCnt, p.vgpr_comp_cnt); break;
      case HwStage::Ps:
      case HwStage::Cs: break;
    }
    if (p.stage != HwStage::Vs && p.stage != HwStage::Es && p.stage != HwStage::Ls && p.stage != HwStage::Hs && p.stage != HwStage::Gs &&
        p.vgpr_comp_cnt != 0) [[unlikely]]
      return ProgramStatus::NotAllowed;
    uint32_t v = 0;
    if (!b.take(r, *regs->rsrc1, &v)) [[unlikely]] return b.status;
    if (p.flat_scratch_is_nv) v |= kGfx125FlatScratchIsNv;
    push(*regs->rsrc1, v);
  }

  // RSRC2.
  {
    RegisterBuilder r(*regs->rsrc2, *level);
    r.set(RegField::ScratchEn, p.scratch ? 1u : 0u);
    const bool user_msb = !compute && r.has(RegField::UserSgprMsb);
    if (compute && is_gfx12_5(t)) {
      // USER_SGPR is [6:1] here; the database's GFX12 DYNAMIC_VGPR bit 6 is its top bit (5.9.9), so it is written below by hand.
    } else {
      r.set(RegField::UserSgpr, user_msb ? (p.user_sgprs & 31u) : p.user_sgprs);
      if (user_msb) r.set(RegField::UserSgprMsb, p.user_sgprs >> 5);
    }
    r.set_if_nonzero(RegField::TrapPresent, p.trap_present);
    if (compute) {
      r.set(RegField::TgidXEn, p.tgid_x).set(RegField::TgidYEn, p.tgid_y).set(RegField::TgidZEn, p.tgid_z).set(RegField::TgSizeEn, p.tg_size);
      r.set(RegField::TidigCompCnt, p.tidig_comp_cnt);
      r.set(RegField::ExcpEn, p.exceptions & 0x7Fu).set(RegField::ExcpEnMsb, (p.exceptions >> 7) & 3u);
      if (p.exceptions > 0x1FF) [[unlikely]] return ProgramStatus::TooMany;
      r.set(RegField::LdsSize, *lds_field);
      if (!is_gfx12_5(t)) r.set_if_nonzero(RegField::DynamicVgpr, p.dynamic_vgpr);
    } else {
      r.set_if_nonzero(RegField::ExcpEn, p.exceptions);
      if (p.stage == HwStage::Ps)
        r.set_if_nonzero(RegField::ExtraLdsSize, *lds_field);
      else
        r.set_if_nonzero(RegField::LdsSize, *lds_field);
      r.set_if_nonzero(RegField::OcLdsEn, p.oc_lds);
      r.set_if_nonzero(RegField::TgSizeEn, p.tg_size_en);
      if (p.stage == HwStage::Gs && merged) r.set_if_nonzero(RegField::EsVgprCompCnt, p.es_vgpr_comp_cnt);
      else if (p.es_vgpr_comp_cnt != 0) [[unlikely]] return ProgramStatus::NotAllowed;
      r.set_if_nonzero(RegField::SoEn, p.streamout);
      if (p.streamout_buffers > 15) [[unlikely]] return ProgramStatus::TooMany;
      r.set_if_nonzero(RegField::SoBase0En, p.streamout_buffers & 1u).set_if_nonzero(RegField::SoBase1En, (p.streamout_buffers >> 1) & 1u);
      r.set_if_nonzero(RegField::SoBase2En, (p.streamout_buffers >> 2) & 1u).set_if_nonzero(RegField::SoBase3En, (p.streamout_buffers >> 3) & 1u);
      r.set_if_nonzero(RegField::SharedVgprCnt, shared_vgpr_blocks);
    }
    if ((p.tgid_x || p.tgid_y || p.tgid_z || p.tg_size || p.tidig_comp_cnt != 0) && !compute) [[unlikely]] return ProgramStatus::NotAllowed;
    uint32_t v = 0;
    if (!b.take(r, *regs->rsrc2, &v)) [[unlikely]] return b.status;
    if (compute && is_gfx12_5(t)) v |= (p.user_sgprs & kGfx125UserSgprMask) << kGfx125UserSgprShift;
    push(*regs->rsrc2, v);
  }

  // RSRC3.
  if (regs->rsrc3) {
    RegisterBuilder r(*regs->rsrc3, *level);
    const bool fields = r.variant()->field_count != 0;
    if (compute) {
      r.set_if_nonzero(RegField::SharedVgprCnt, shared_vgpr_blocks);
      if (pref) r.set(RegField::InstPrefSize, *pref);
      r.set_if_nonzero(RegField::TrapOnStart, p.trap_on_start).set_if_nonzero(RegField::TrapOnEnd, p.trap_on_end);
      r.set_if_nonzero(RegField::ImageOp, p.image_op);
    } else if (fields) {
      // HS keeps CU_EN in [31:16] (GFX9+), the others in [15:0]: the table knows where.
      r.set_if_nonzero(RegField::CuEn, p.cu_mask & 0xFFFFu);
      if (r.has(RegField::WaveLimit)) r.set(RegField::WaveLimit, p.wave_limit == 0 ? all_ones(r.width(RegField::WaveLimit)) : p.wave_limit);
      r.set_if_nonzero(RegField::LockLowThreshold, p.lock_low_threshold);
      if (r.has(RegField::GroupFifoDepth)) {
        r.set(RegField::GroupFifoDepth, p.group_fifo_depth);
        fifo_placed = true;
      }
      if (p.stage == HwStage::Ps && r.has(RegField::LdsGroupSize)) {
        r.set(RegField::LdsGroupSize, p.lds_group_size);
        lds_group_placed = true;
      }
    }
    uint32_t v = 0;
    if (!b.take(r, *regs->rsrc3, &v)) [[unlikely]] return b.status;
    if (compute && is_gfx12_5(t)) {
      v |= static_cast<uint32_t>(p.named_barriers / 4) << kGfx125NamedBarShift;
      v |= p.dynamic_vgpr ? kGfx125DynamicVgpr : 0u;
      v |= static_cast<uint32_t>(p.tcp_split) << kGfx125TcpSplitShift;
      v |= p.didt_throttle ? kGfx125DidtThrottle : 0u;
    }
    push(*regs->rsrc3, v);
  } else if (compute && (p.shared_vgprs != 0 || p.image_op || p.trap_on_start || p.trap_on_end)) [[unlikely]] {
    return ProgramStatus::NotOnLevel;
  }

  // RSRC4 (graphics). Where the stage has none, the settings that live there must be off.
  if (regs->rsrc4) {
    RegisterBuilder r(*regs->rsrc4, *level);
    if (r.has(RegField::CuEn)) {
      const uint32_t upper = p.cu_mask >> 16;
      // GFX11 RSRC4_GS has a one-bit CU_EN: it is set when any upper CU is enabled (an inference, status file).
      r.set(RegField::CuEn, r.width(RegField::CuEn) == 1 ? (upper != 0 ? 1u : 0u) : upper & all_ones(r.width(RegField::CuEn)));
    }
    if (r.has(RegField::WaveLimit)) r.set(RegField::WaveLimit, p.wave_limit == 0 ? all_ones(r.width(RegField::WaveLimit)) : p.wave_limit);
    if (p.stage == HwStage::Ps && r.has(RegField::LdsGroupSize)) {
      r.set(RegField::LdsGroupSize, p.lds_group_size);
      lds_group_placed = true;
    }
    if (p.stage == HwStage::Gs) r.set_if_nonzero(RegField::SpiShaderLateAllocGs, p.late_alloc);
    if (r.has(RegField::GroupFifoDepth)) {   // GFX9 RSRC4_GS / RSRC4_HS
      r.set(RegField::GroupFifoDepth, p.group_fifo_depth);
      fifo_placed = true;
    }
    if (pref && r.has(RegField::InstPrefSize)) r.set(RegField::InstPrefSize, *pref);
    r.set_if_nonzero(RegField::TrapOnStart, p.trap_on_start).set_if_nonzero(RegField::TrapOnEnd, p.trap_on_end);
    r.set_if_nonzero(RegField::ImageOp, p.image_op);
    uint32_t v = 0;
    if (!b.take(r, *regs->rsrc4, &v)) [[unlikely]] return b.status;
    push(*regs->rsrc4, v);
  } else if (!compute && (p.image_op || p.trap_on_start || p.trap_on_end || (p.late_alloc != 0 && p.stage != HwStage::Vs))) [[unlikely]] {
    return ProgramStatus::NotOnLevel;
  }
  if ((p.lds_group_size != 0 && !lds_group_placed) || (p.group_fifo_depth != 0 && !fifo_placed)) [[unlikely]] return ProgramStatus::NotOnLevel;

  // The legacy VS late allocation register (GFX7 to GFX10.3).
  if (p.stage == HwStage::Vs) {
    const RegVariant* late = find_register(ShaderReg::SpiShaderLateAllocVs, *level);
    if (late != nullptr) {
      RegisterBuilder r(ShaderReg::SpiShaderLateAllocVs, *level);
      r.set(RegField::Limit, p.late_alloc);
      uint32_t v = 0;
      if (!b.take(r, ShaderReg::SpiShaderLateAllocVs, &v)) [[unlikely]] return b.status;
      push(ShaderReg::SpiShaderLateAllocVs, v);
    } else if (p.late_alloc != 0) [[unlikely]] {
      return ProgramStatus::NotOnLevel;
    }
  }
  if (push_failed) [[unlikely]] {
    *out = ProgramRegisters();
    return ProgramStatus::NotOnLevel;
  }
  out->count = n;
  return ProgramStatus::Ok;
}

// ---------------------------------------------------------------- VGPR_COMP_CNT

Optional<uint8_t> vertex_vgpr_comp_cnt(const IsaTarget& t, HwStage stage, VertexSource source, const VertexInputsUsed& used) {
  const bool merged = merged_stages(t);
  const GfxLevel l = t.level;
  if (l == GfxLevel::Gfx11_7 || l == GfxLevel::Gfx12_5 || l == GfxLevel::Gfx13) [[unlikely]] return {};
  if (source == VertexSource::TessEval) {
    // TES as legacy VS or ES, or as the ES part of the merged GS: 3 with the primitive ID, else 2 (u, v, relative patch ID).
    if (stage == HwStage::Vs || stage == HwStage::Es || (stage == HwStage::Gs && merged)) return static_cast<uint8_t>(used.primitive_id ? 3 : 2);
    return {};
  }
  if (source == VertexSource::Mesh) {
    if (stage == HwStage::Gs && at_least(t, GfxLevel::Gfx10_3)) return uint8_t{0};
    return {};
  }
  switch (stage) {
    case HwStage::Vs:
      if (at_least(t, GfxLevel::Gfx11)) return {};
      if (at_least(t, GfxLevel::Gfx10) && used.instance_id) return uint8_t{3};
      if (used.primitive_id) return uint8_t{2};
      if (used.instance_id) return uint8_t{1};
      return uint8_t{0};
    case HwStage::Ls:
      if (merged) return {};
      return static_cast<uint8_t>(used.instance_id ? 2 : 1);
    case HwStage::Es:
      if (merged) return {};
      return static_cast<uint8_t>(used.instance_id ? 1 : 0);
    case HwStage::Hs:   // LS_VGPR_COMP_CNT of the merged stage
      if (!merged) return {};
      if (l == GfxLevel::Gfx9) return static_cast<uint8_t>(used.instance_id ? 2 : 1);
      if (l == GfxLevel::Gfx10 || l == GfxLevel::Gfx10_3) return static_cast<uint8_t>(used.instance_id ? 3 : 1);
      if (l == GfxLevel::Gfx11 || l == GfxLevel::Gfx11_5) return static_cast<uint8_t>(used.instance_id ? 3 : 0);
      return static_cast<uint8_t>(used.instance_id ? 1 : 0);   // GFX12
    case HwStage::Gs:   // ES_VGPR_COMP_CNT of the merged stage
      if (!merged) return {};
      if (!used.instance_id) return uint8_t{0};
      return static_cast<uint8_t>((l == GfxLevel::Gfx9 || l == GfxLevel::Gfx12) ? 1 : 3);
    case HwStage::Ps:
    case HwStage::Cs: return {};
  }
  return {};
}

Optional<uint8_t> gs_vgpr_comp_cnt(const IsaTarget& t, const GsInputsUsed& used) {
  if (below(t, GfxLevel::Gfx9) || t.level == GfxLevel::Gfx11_7 || t.level == GfxLevel::Gfx12_5 || t.level == GfxLevel::Gfx13) [[unlikely]]
    return {};
  if (used.mesh) return at_least(t, GfxLevel::Gfx10_3) ? Optional<uint8_t>(uint8_t{0}) : Optional<uint8_t>();
  if (t.level == GfxLevel::Gfx12) {
    if (used.four_or_more_vertices) return uint8_t{2};
    return static_cast<uint8_t>(used.primitive_id ? 1 : 0);
  }
  if (used.invocation_id) return uint8_t{3};
  if (used.primitive_id) return uint8_t{2};
  if (used.vertex_offsets_2_3) return uint8_t{1};
  return uint8_t{0};
}

}  // namespace hardware::amd_isa
