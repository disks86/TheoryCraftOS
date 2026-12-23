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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }

// How the version gates its clocks (see clock_gating()).
enum class Cg : uint8_t { V20, V25, V30, V40, V50 };
// How the version powers its decoder: the PGFSM UVDJ tile, the IPX DLDO ONO1 island, or not at all (the SMU's).
enum class Power : uint8_t { None, Pgfsm, Dldo };

// The registers of one JPEG version. `gfx8`, `enc_gfx10` and `db_ctrl` have segment 0xFF where the version has no such write.
struct JpegRegs {
  reg::Reg cgc_ctrl, cgc_gate, power_status, dec_gfx10, gfx8, enc_gfx10, jmi, sys_int, vmid, rb_cntl, bar_lo, bar_hi, rptr, wptr, size,
      pgfsm_config, pgfsm_status, db_ctrl;
  uint32_t djrbc;      // JPEG_SYS_INT_EN's decode-ring bit: DJRBC (bit 1) up to 4.0.5, DJRBC0 (bit 8) on 5.0.0 and 5.3
  Cg cg;
  Power power;
  bool pg_mode;        // the static start also writes JPEG_PG_MODE = 0 (3.0, 4.0, 4.0.5)
  bool ono1_always;    // 5.0.0 and 5.3 power ONO1 on at start whatever the power-gating flag
  uint32_t dpg_gfx10;  // the internal offset of JPEG_DEC_GFX10_ADDR_CONFIG in the DPG records (0: no DPG)
};
constexpr reg::Reg kNone{0, 0xFF, false};

#define JPEG_REGS(ns, gfx8, enc, db, djrbc, cg, power, pg_mode, always, dpg)                                                           \
  JpegRegs {                                                                                                                           \
    reg::ns::kJpegCgcCtrl, reg::ns::kJpegCgcGate, reg::ns::kUvdJpegPowerStatus, reg::ns::kJpegDecGfx10AddrConfig, gfx8, enc,             \
        reg::ns::kUvdJmiCntl, reg::ns::kJpegSysIntEn, reg::ns::kUvdLmiJrbcRbVmid, reg::ns::kUvdJrbcRbCntl,                              \
        reg::ns::kUvdLmiJrbcRb64bitBarLow, reg::ns::kUvdLmiJrbcRb64bitBarHigh, reg::ns::kUvdJrbcRbRptr, reg::ns::kUvdJrbcRbWptr,        \
        reg::ns::kUvdJrbcRbSize, PGFSM_##power(ns), db, djrbc, Cg::cg, Power::power, pg_mode, always, dpg                             \
  }
#define PGFSM_Pgfsm(ns) reg::ns::kUvdPgfsmConfig, reg::ns::kUvdPgfsmStatus
#define PGFSM_None(ns) kNone, kNone
#define PGFSM_Dldo(ns) kNone, kNone
constexpr JpegRegs kJpeg20 = JPEG_REGS(vcn20, kNone, kNone, kNone, reg::vcn20::kJpegSysIntEn_Djrbc.mask(), V20, Pgfsm, false, false, 0);
constexpr JpegRegs kJpeg25 =
    JPEG_REGS(vcn25, reg::vcn25::kJpegDecGfx8AddrConfig, kNone, kNone, reg::vcn25::kJpegSysIntEn_Djrbc.mask(), V25, None, false, false, 0);
constexpr JpegRegs kJpeg30 =
    JPEG_REGS(vcn30, kNone, reg::vcn30::kJpegEncGfx10AddrConfig, kNone, reg::vcn30::kJpegSysIntEn_Djrbc.mask(), V30, Pgfsm, true, false, 0);
constexpr JpegRegs kJpeg40 = JPEG_REGS(vcn40, kNone, kNone, kNone, reg::vcn40::kJpegSysIntEn_Djrbc.mask(), V40, Pgfsm, true, false, 0);
constexpr JpegRegs kJpeg405 = JPEG_REGS(vcn405, kNone, kNone, reg::vcn405::kVcnJpegDbCtrl, reg::vcn405::kJpegSysIntEn_Djrbc.mask(), V40, Dldo,
                                        true, false, reg::local::jpeg_v4_0_5::kJpegDecGfx10AddrConfigInternalOffset);
constexpr JpegRegs kJpeg50 = JPEG_REGS(vcn50, kNone, kNone, reg::vcn50::kVcnJpegDbCtrl, reg::vcn50::kJpegSysIntEn_Djrbc0.mask(), V50, Dldo,
                                       false, true, reg::local::jpeg_v5_0_0::kVcnipjpegDecGfx10AddrConfig);
#undef JPEG_REGS
#undef PGFSM_Pgfsm
#undef PGFSM_None
#undef PGFSM_Dldo
// JPEG 5.3 names its ring registers UVD_JRBC0_* and has no PGFSM.
namespace v53 = reg::vcn53;
constexpr JpegRegs kJpeg53{v53::kJpegCgcCtrl, v53::kJpegCgcGate, v53::kUvdJpegPowerStatus, v53::kJpegDecGfx10AddrConfig, kNone, kNone,
                           v53::kUvdJmiCntl, v53::kJpegSysIntEn, v53::kUvdLmiJrbcRbVmid, v53::kUvdJrbc0UvdJrbcRbCntl,
                           v53::kUvdLmiJrbcRb64bitBarLow, v53::kUvdLmiJrbcRb64bitBarHigh, v53::kUvdJrbc0UvdJrbcRbRptr,
                           v53::kUvdJrbc0UvdJrbcRbWptr, v53::kUvdJrbc0UvdJrbcRbSize, kNone, kNone, v53::kVcnJpegDbCtrl,
                           v53::kJpegSysIntEn_Djrbc0.mask(), Cg::V50, Power::Dldo, false, true,
                           reg::local::jpeg_v5_3_0::kVcnipjpegDecGfx10AddrConfig};
// JPEG 1.0: only the ring registers of the VCN 1.0 header (no RB_SIZE: kNone).
namespace v1 = reg::vcn10;
constexpr JpegRegs kJpeg10{kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, v1::kUvdLmiJrbcRbVmid, v1::kUvdJrbcRbCntl,
                           v1::kUvdLmiJrbcRb64bitBarLow, v1::kUvdLmiJrbcRb64bitBarHigh, v1::kUvdJrbcRbRptr, v1::kUvdJrbcRbWptr, kNone,
                           kNone, kNone, kNone, 0, Cg::V20, Power::None, false, false, 0};

const JpegRegs* regs_for(JpegModel model) {
  switch (model) {
    case JpegModel::Jpeg10: return &kJpeg10;
    case JpegModel::Jpeg20: return &kJpeg20;
    case JpegModel::Jpeg25: return &kJpeg25;
    case JpegModel::Jpeg30: return &kJpeg30;
    case JpegModel::Jpeg40: return &kJpeg40;
    case JpegModel::Jpeg405: return &kJpeg405;
    case JpegModel::Jpeg50: return &kJpeg50;
    case JpegModel::Jpeg53: return &kJpeg53;
    default: return nullptr;   // 4.0.3, 5.0.1, 5.0.2: AmdVideoJpegCores
  }
}
constexpr bool has(reg::Reg r) { return r.segment != 0xFF; }

// Field places shared by the versions up to 4.0.5 (the code names the 2.0 ones; CLK_OFF_DELAY widens to 8 bits on 4.0, at the same shift).
namespace j = reg::vcn20;
static_assert(same(j::kJpegCgcGate_Jrbbm, reg::vcn40::kJpegCgcGate_Jrbbm) && same(j::kJpegCgcGate_JpegEnc, reg::vcn30::kJpegCgcGate_JpegEnc) &&
              same(j::kJpegCgcCtrl_JrbbmMode, reg::vcn40::kJpegCgcCtrl_JrbbmMode) &&
              same(j::kJpegCgcCtrl_ClkGateDlyTimer, reg::vcn40::kJpegCgcCtrl_ClkGateDlyTimer) &&
              j::kJpegCgcCtrl_ClkOffDelay.shift == reg::vcn40::kJpegCgcCtrl_ClkOffDelay.shift &&
              same(j::kJpegSysIntEn_Djrbc, reg::vcn40::kJpegSysIntEn_Djrbc) && same(j::kJpegSysIntEn_Djrbc, reg::vcn25::kJpegSysIntEn_Djrbc) &&
              same(j::kUvdJpegPowerStatus_JpegPgMode, reg::vcn40::kUvdJpegPowerStatus_JpegPgMode) &&
              same(j::kUvdPgfsmConfig_UvdjPwrConfig, reg::vcn40::kUvdPgfsmConfig_UvdjPwrConfig) &&
              same(j::kUvdPgfsmStatus_UvdjPwrStatus, reg::vcn30::kUvdPgfsmStatus_UvdjPwrStatus) &&
              same(j::kUvdJmiCntl_SoftReset, reg::vcn40::kUvdJmiCntl_SoftReset));
// 4.0.5 keeps the 4.0 places; 5.0.0 and 5.3 keep the power, JMI and ring fields.
namespace q = reg::vcn405;
static_assert(same(j::kJpegCgcGate_JpegDec, q::kJpegCgcGate_JpegDec) && same(j::kJpegCgcGate_Jpeg2Dec, q::kJpegCgcGate_Jpeg2Dec) &&
              same(j::kJpegCgcGate_Jmcif, q::kJpegCgcGate_Jmcif) && same(j::kJpegCgcGate_Jrbbm, q::kJpegCgcGate_Jrbbm) &&
              same(j::kJpegCgcCtrl_JpegDecMode, q::kJpegCgcCtrl_JpegDecMode) && same(j::kJpegCgcCtrl_DynClockMode, q::kJpegCgcCtrl_DynClockMode) &&
              same(reg::vcn40::kJpegCgcCtrl_ClkOffDelay, q::kJpegCgcCtrl_ClkOffDelay) &&
              same(j::kJpegSysIntEn_Djrbc, q::kJpegSysIntEn_Djrbc) && same(j::kUvdJpegPowerStatus_JpegPgMode, q::kUvdJpegPowerStatus_JpegPgMode) &&
              same(j::kUvdJpegPowerStatus_JpegPowerStatus, q::kUvdJpegPowerStatus_JpegPowerStatus) &&
              same(j::kUvdJmiCntl_SoftReset, q::kUvdJmiCntl_SoftReset) && same(j::kUvdJrbcRbCntl_RbNoFetch, q::kUvdJrbcRbCntl_RbNoFetch) &&
              same(j::kUvdJrbcRbCntl_RbRptrWrEn, q::kUvdJrbcRbCntl_RbRptrWrEn) && same(q::kVcnJpegDbCtrl_Offset, reg::vcn50::kVcnJpegDbCtrl_Offset) &&
              same(q::kVcnJpegDbCtrl_En, reg::vcn53::kVcnJpegDbCtrl_En) &&
              same(j::kUvdJpegPowerStatus_JpegPgMode, reg::vcn53::kUvdJpegPowerStatus_JpegPgMode) &&
              same(j::kUvdJmiCntl_SoftReset, reg::vcn53::kUvdJmiCntl_SoftReset) &&
              same(j::kUvdJrbcRbCntl_RbNoFetch, reg::vcn10::kUvdJrbcRbCntl_RbNoFetch) &&
              same(j::kUvdJrbcRbCntl_RbRptrWrEn, reg::vcn10::kUvdJrbcRbCntl_RbRptrWrEn));
namespace f = reg::vcn50;
static_assert(same(f::kJpegCgcGate_Jpeg0Dec, reg::vcn53::kJpegCgcGate_Jpeg0Dec) && same(f::kJpegCgcGate_JpegEnc, reg::vcn53::kJpegCgcGate_JpegEnc) &&
              same(f::kJpegCgcGate_Jmcif, reg::vcn53::kJpegCgcGate_Jmcif) && same(f::kJpegCgcGate_Jrbbm, reg::vcn53::kJpegCgcGate_Jrbbm) &&
              same(f::kJpegCgcCtrl_Jpeg0DecMode, reg::vcn53::kJpegCgcCtrl_Jpeg0DecMode) &&
              same(f::kJpegCgcCtrl_JpegEncMode, reg::vcn53::kJpegCgcCtrl_JpegEncMode) &&
              same(f::kJpegSysIntEn_Djrbc0, reg::vcn53::kJpegSysIntEn_Djrbc0) && same(f::kJpegCgcCtrl_DynClockMode, q::kJpegCgcCtrl_DynClockMode) &&
              same(f::kJpegCgcCtrl_ClkGateDlyTimer, q::kJpegCgcCtrl_ClkGateDlyTimer) && same(f::kJpegCgcCtrl_ClkOffDelay, q::kJpegCgcCtrl_ClkOffDelay));

constexpr uint32_t kGateAll = j::kJpegCgcGate_JpegDec.mask() | j::kJpegCgcGate_Jpeg2Dec.mask() | j::kJpegCgcGate_JpegEnc.mask() |
                              j::kJpegCgcGate_Jmcif.mask() | j::kJpegCgcGate_Jrbbm.mask();
constexpr uint32_t kGateNoEnc = kGateAll & ~j::kJpegCgcGate_JpegEnc.mask();
constexpr uint32_t kModes = j::kJpegCgcCtrl_JpegDecMode.mask() | j::kJpegCgcCtrl_Jpeg2DecMode.mask() | j::kJpegCgcCtrl_JmcifMode.mask() |
                            j::kJpegCgcCtrl_JrbbmMode.mask();
constexpr uint32_t kTimingMask = j::kJpegCgcCtrl_ClkGateDlyTimer.mask() | j::kJpegCgcCtrl_ClkOffDelay.mask();
constexpr uint32_t kTiming = j::kJpegCgcCtrl_ClkGateDlyTimer.place(1) | j::kJpegCgcCtrl_ClkOffDelay.place(4);
constexpr uint32_t kDyn = j::kJpegCgcCtrl_DynClockMode.mask();
constexpr uint32_t kDecMode = j::kJpegCgcCtrl_JpegDecMode.mask();
// JPEG 5.0.0 / 5.3: the gates and modes of decoder 0 and the encoder.
constexpr uint32_t kGate50 = f::kJpegCgcGate_Jpeg0Dec.mask() | f::kJpegCgcGate_JpegEnc.mask() | f::kJpegCgcGate_Jmcif.mask() |
                             f::kJpegCgcGate_Jrbbm.mask();
constexpr uint32_t kModes50 = f::kJpegCgcCtrl_Jpeg0DecMode.mask() | f::kJpegCgcCtrl_JpegEncMode.mask();
constexpr uint32_t kAntiHang = j::kUvdJpegPowerStatus_JpegPowerStatus.mask();
constexpr uint32_t kPgMode = j::kUvdJpegPowerStatus_JpegPgMode.mask();
constexpr reg::Field kUvdj = j::kUvdPgfsmConfig_UvdjPwrConfig;
constexpr uint32_t kRbNoFetch = j::kUvdJrbcRbCntl_RbNoFetch.mask(), kRbRptrWrEn = j::kUvdJrbcRbCntl_RbRptrWrEn.mask();
constexpr uint32_t kMaxRingDwords = 0xFFFFF;   // UVD_JRBC_RB_SIZE.RB_SIZE is 20 bits
constexpr uint32_t kMaxDoorbell = q::kVcnJpegDbCtrl_Offset.mask() >> q::kVcnJpegDbCtrl_Offset.shift;

// The DPG records' internal offsets (register companion, jpeg_v4_0_5.c and jpeg_v5_0_0.c / jpeg_v5_3_0.c: the same numbers apart from
// DEC_GFX10_ADDR_CONFIG).
namespace d405 = reg::local::jpeg_v4_0_5;
namespace d50 = reg::local::jpeg_v5_0_0;
static_assert(d405::kJpegCgcCtrlInternalOffset == d50::kVcnipjpegCgcCtrl && d405::kJpegCgcGateInternalOffset == d50::kVcnipjpegCgcGate &&
              d405::kJpegSysIntEnInternalOffset == d50::kVcnipjpegSysIntEn && d405::kUvdNoOpInternalOffset == d50::kVcnipuvdNoOp &&
              d50::kVcnipjpegCgcCtrl == reg::local::jpeg_v5_3_0::kVcnipjpegCgcCtrl &&
              d50::kVcnipjpegCgcGate == reg::local::jpeg_v5_3_0::kVcnipjpegCgcGate &&
              d50::kVcnipjpegSysIntEn == reg::local::jpeg_v5_3_0::kVcnipjpegSysIntEn);
// The LMA window of the JPEG DPG writes: the VCN 4.0.5 registers and fields (VCN 5.0.0's header in the companion has no UVD_DPG_LMA_*;
// VCN 5.3's places them at the same offsets; status file).
constexpr reg::Reg kLmaCtl = q::kUvdDpgLmaCtl, kLmaData = q::kUvdDpgLmaData, kLmaMask = q::kUvdDpgLmaMask;
constexpr uint32_t kLmaMaxOffset = q::kUvdDpgLmaCtl_ReadWriteAddr.mask() >> q::kUvdDpgLmaCtl_ReadWriteAddr.shift;
static_assert(d405::kJpegCgcCtrlInternalOffset <= kLmaMaxOffset && d50::kVcnipjpegDecGfx10AddrConfig <= kLmaMaxOffset);

bool dpg_capable(JpegModel model) { return model == JpegModel::Jpeg405 || model == JpegModel::Jpeg50 || model == JpegModel::Jpeg53; }

// The ONO1 island on (1, status bit 2 == 0) or off (2, status bit 2 == 1).
EngineStatus island(AmdVideoRegisters& regs, driver::ITimeSource& time, JpegModel model, bool on) {
  return jpeg_dldo_power(regs, time, model, on);
}

}  // namespace

EngineStatus AmdVideoJpeg::check(const AmdVideoJpegConfig& c) const {
  const JpegRegs* r = regs_for(c.model);
  if (r == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.ring == 0 || (c.ring & 63) != 0 || c.ring_bytes == 0 || (c.ring_bytes & 63) != 0 || c.ring_bytes / 4 > kMaxRingDwords) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.doorbell && (!has(r->db_ctrl) || c.doorbell_index > kMaxDoorbell)) [[unlikely]] return EngineStatus::BadConfig;
  if (c.dpg) {
    if (!dpg_capable(c.model)) [[unlikely]] return EngineStatus::BadConfig;
    // Indirect: the PSP loads the buffer from its MC address (room for the records is checked when the start restarts the recorder).
    if (c.sram != nullptr && (c.psp == nullptr || c.sram_address == 0)) [[unlikely]] return EngineStatus::BadConfig;
  }
  if (c.psp_firmware && c.model == JpegModel::Jpeg53 && !c.dpg && c.psp == nullptr) [[unlikely]] return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

void AmdVideoJpeg::clock_gating(JpegModel model, bool mgcg, bool gate) {
  const JpegRegs& r = *regs_for(model);
  if (r.cg == Cg::V50) {
    // 5.0.0 / 5.3: off = every gate cleared (a write), then the decoder-0 and encoder modes cleared; on = the decoder-0 mode set, then the
    // decoder-0, encoder, JMCIF and JRBBM gates set. No timing writes.
    if (!gate) {
      regs_.write(r.cgc_gate, 0);
      regs_.clear_bits(r.cgc_ctrl, kModes50);
    } else {
      regs_.set_bits(r.cgc_ctrl, f::kJpegCgcCtrl_Jpeg0DecMode.mask());
      regs_.set_bits(r.cgc_gate, kGate50);
    }
    return;
  }
  // UVD_CGC_CTRL timing: DYN_CLOCK_MODE set with medium-grain gating (left as it is without: the driver's clearing mask is ~0), gate delay
  // 1, off delay 4. JPEG 2.5/2.6 and 3.0 program it only when gating is turned off.
  const bool timing = r.cg == Cg::V20 || r.cg == Cg::V40 || !gate;
  if (timing) {
    uint32_t mask = kTimingMask, value = kTiming;
    if (mgcg) {
      mask |= kDyn;
      value |= kDyn;
      if (r.cg == Cg::V40) {   // 4.0 and 4.0.5 move JPEG_DEC_MODE with the gating instead of clearing the modes afterwards
        mask |= kDecMode;
        value |= gate ? kDecMode : 0;
      }
    }
    (void)regs_.update(r.cgc_ctrl, mask, value);
  }
  // The sub-block gates: 2.5/2.6 leave JPEG_ENC out when ungating, 4.0 and 4.0.5 in both directions.
  const uint32_t blocks = (r.cg == Cg::V40 || (r.cg == Cg::V25 && !gate)) ? kGateNoEnc : kGateAll;
  (void)regs_.update(r.cgc_gate, blocks, gate ? blocks : 0);
  if (!gate && (r.cg == Cg::V25 || r.cg == Cg::V30)) (void)regs_.update(r.cgc_ctrl, kModes, 0);
}

EngineStatus AmdVideoJpeg::set_clock_gating(JpegModel model, bool mgcg, bool gate) {
  if (regs_for(model) == nullptr || model == JpegModel::Jpeg10) [[unlikely]] return EngineStatus::Unsupported;   // 1.0: VCN 1.0 gates it
  regs_.clear_fault();
  clock_gating(model, mgcg, gate);
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

uint32_t AmdVideoJpeg::read_wptr(JpegModel model) {
  const JpegRegs* r = regs_for(model);
  if (r == nullptr) [[unlikely]] return 0xFFFFFFFFu;
  return regs_.read(r->wptr);
}

namespace {

// The ring (7.9 step 6): held (no fetch, rptr writable) while it is programmed, then fetching; RB_SIZE where the version has it.
void program_ring(AmdVideoRegisters& regs, const JpegRegs& r, uint64_t ring, uint32_t ring_bytes) {
  regs.write(r.vmid, 0);
  regs.write(r.rb_cntl, kRbNoFetch | kRbRptrWrEn);
  regs.write(r.bar_lo, static_cast<uint32_t>(ring));
  regs.write(r.bar_hi, static_cast<uint32_t>(ring >> 32));
  regs.write(r.rptr, 0);
  regs.write(r.wptr, 0);
  regs.write(r.rb_cntl, kRbRptrWrEn);
  if (has(r.size)) regs.write(r.size, ring_bytes / 4);
}

void program_doorbell(AmdVideoRegisters& regs, const JpegRegs& r, const AmdVideoJpegConfig& c) {
  if (c.doorbell) regs.write(r.db_ctrl, q::kVcnJpegDbCtrl_Offset.place(c.doorbell_index) | q::kVcnJpegDbCtrl_En.mask());
}

}  // namespace

EngineStatus AmdVideoJpeg::start(const AmdVideoJpegConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const JpegRegs& r = *regs_for(c.model);
  regs_.clear_fault();
  if (c.model == JpegModel::Jpeg10) {
    program_ring(regs_, r, c.ring, c.ring_bytes);
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
  }
  if (c.dpg) return start_dpg(c);
  // 4.0.5 programs the doorbell first (hardware init, every start), 5.0.0 / 5.3 just before the ring.
  if (c.model == JpegModel::Jpeg405) program_doorbell(regs_, r, c);
  // 1: the tile or island on (the value alone, as the driver writes it), then anti-hang off.
  if (r.power == Power::Pgfsm && c.power_gating) {
    regs_.write(r.pgfsm_config, kUvdj.place(1));
    const bool on = wait_soc15(regs_, time_, r.pgfsm_status, kUvdj.mask(), 0);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if (!on) [[unlikely]] return EngineStatus::PowerTimeout;
  } else if (r.power == Power::Dldo && (c.power_gating || r.ono1_always)) {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;   // the island helper starts a fault window of its own
    const EngineStatus up = island(regs_, time_, c.model, true);
    if (up != EngineStatus::Ok) [[unlikely]] return up;
  }
  regs_.clear_bits(r.power_status, kAntiHang);
  if (r.pg_mode) regs_.clear_bits(r.power_status, kPgMode);   // static power-gating mode
  if (c.model == JpegModel::Jpeg53 && c.psp_firmware) {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if (!c.psp->set_mmhub_eco_security_level()) [[unlikely]] return EngineStatus::LoadFailed;
  }
  clock_gating(c.model, c.mgcg, false);                                // 2
  if (has(r.gfx8)) regs_.write(r.gfx8, c.gb_addr_config);              // 3 (2.5/2.6: GFX8 then GFX10)
  regs_.write(r.dec_gfx10, c.gb_addr_config);
  if (has(r.enc_gfx10)) regs_.write(r.enc_gfx10, c.gb_addr_config);
  regs_.clear_bits(r.jmi, j::kUvdJmiCntl_SoftReset.mask());           // 4
  regs_.set_bits(r.sys_int, r.djrbc);                                 // 5
  if (c.model != JpegModel::Jpeg405) program_doorbell(regs_, r, c);
  program_ring(regs_, r, c.ring, c.ring_bytes);                       // 6
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

void AmdVideoJpeg::dpg_record(const AmdVideoJpegConfig& c, uint32_t offset, uint32_t value, bool sram_sel) {
  if (c.sram != nullptr) {
    c.sram->record(offset, value);
    return;
  }
  // The LMA window: 4.0.5 writes DATA then CTL; 5.0.0 / 5.3 write DATA, a full byte MASK, then CTL, with SRAM_SEL on the address and
  // interrupt records (as their driver does; status file).
  regs_.write(kLmaData, value);
  if (c.model != JpegModel::Jpeg405) regs_.write(kLmaMask, 0xFFFFFFFFu);
  regs_.write(kLmaCtl, q::kUvdDpgLmaCtl_ReadWrite.mask() | q::kUvdDpgLmaCtl_ReadWriteAddr.place(offset) |
                           q::kUvdDpgLmaCtl_SramSel.place(sram_sel && c.model != JpegModel::Jpeg405 ? 1 : 0));
}

EngineStatus AmdVideoJpeg::start_dpg(const AmdVideoJpegConfig& c) {
  const JpegRegs& r = *regs_for(c.model);
  if (c.sram != nullptr) {
    c.sram->restart();
    if (!c.sram->fits(kJpegDpgRecords)) [[unlikely]] return EngineStatus::BadConfig;
  }
  if (c.model == JpegModel::Jpeg405) program_doorbell(regs_, r, c);
  // 1-2: anti-hang on, then (with power gating) the island off: in DPG mode the firmware powers the decoder per job.
  regs_.set_bits(r.power_status, kAntiHang);
  if (c.power_gating) {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    const EngineStatus down = island(regs_, time_, c.model, false);
    if (down != EngineStatus::Ok) [[unlikely]] return down;
  }
  regs_.set_bits(r.power_status, kPgMode);   // 3
  // 4: clock gating (dynamic per MGCG, delays), every gate open, the address configuration, the ring interrupt, and the no-op record that
  // only exists so the SRAM image meets the PSP's minimum size (4.0.5 also writes it through the LMA window, 5.x only into the image).
  const uint32_t cgc = (c.mgcg ? kDyn : 0) | kTiming;
  dpg_record(c, d405::kJpegCgcCtrlInternalOffset, cgc, false);
  dpg_record(c, d405::kJpegCgcGateInternalOffset, 0, false);
  dpg_record(c, r.dpg_gfx10, c.gb_addr_config, true);
  dpg_record(c, d405::kJpegSysIntEnInternalOffset, r.djrbc, true);
  if (c.sram != nullptr || c.model == JpegModel::Jpeg405) dpg_record(c, d405::kUvdNoOpInternalOffset, 0, false);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (c.sram != nullptr) {   // 5: the PSP replays the image
    if (c.sram->overflow()) [[unlikely]] return EngineStatus::BadConfig;
    if (!c.psp->load_jpeg_dpg_sram(c.instance, c.sram_address, c.sram->bytes())) [[unlikely]] {
      regs_.clear_bits(r.power_status, kPgMode);   // nothing runs: back to static mode with the decoder powered off
      return EngineStatus::LoadFailed;
    }
  }
  if (c.model != JpegModel::Jpeg405) program_doorbell(regs_, r, c);
  program_ring(regs_, r, c.ring, c.ring_bytes);   // 6
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

EngineStatus AmdVideoJpeg::stop(const AmdVideoJpegConfig& c) {
  const JpegRegs* rp = regs_for(c.model);
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.model == JpegModel::Jpeg10) return EngineStatus::Ok;   // the VCN 1.0 stop gates the JPEG 1.0 block with the engine
  const JpegRegs& r = *rp;
  regs_.clear_fault();
  if (c.dpg) {
    if (!dpg_capable(c.model)) [[unlikely]] return EngineStatus::BadConfig;
    regs_.clear_bits(r.power_status, kPgMode);
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
  }
  regs_.set_bits(r.jmi, j::kUvdJmiCntl_SoftReset.mask());
  clock_gating(c.model, c.mgcg, true);
  regs_.set_bits(r.power_status, kAntiHang);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!c.power_gating || r.power == Power::None) return EngineStatus::Ok;
  if (r.power == Power::Dldo) return island(regs_, time_, c.model, false);
  regs_.write(r.pgfsm_config, kUvdj.place(2));
  const bool off = wait_soc15(regs_, time_, r.pgfsm_status, kUvdj.mask(), kUvdj.place(2));
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return off ? EngineStatus::Ok : EngineStatus::PowerTimeout;
}

}  // namespace hardware::amd_video
