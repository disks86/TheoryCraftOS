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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"

namespace hardware::amd_isa {

namespace {

// first <= level <= last
constexpr bool between(const IsaTarget& t, GfxLevel first, GfxLevel last) {
  return at_least(t, first) && static_cast<uint8_t>(t.level) <= static_cast<uint8_t>(last);
}

constexpr uint8_t value_or_max(uint8_t count, uint8_t max) { return count == kNoWait ? max : count; }

}  // namespace

// ---------------------------------------------------------------- wait counters

WaitcntMax waitcnt_max(const IsaTarget& t) {
  if (at_least(t, GfxLevel::Gfx12)) return WaitcntMax{0, 0, 0};
  const bool vm6 = at_least(t, GfxLevel::Gfx9);
  const bool lgkm6 = at_least(t, GfxLevel::Gfx10);
  return WaitcntMax{static_cast<uint8_t>(vm6 ? 63 : 15), 7, static_cast<uint8_t>(lgkm6 ? 63 : 15)};
}

Optional<uint16_t> waitcnt_imm(const IsaTarget& t, uint8_t vm_count, uint8_t exp_count, uint8_t lgkm_count) {
  if (at_least(t, GfxLevel::Gfx12)) [[unlikely]] return {};
  const WaitcntMax max = waitcnt_max(t);
  const uint32_t vm = value_or_max(vm_count, max.vm), exp = value_or_max(exp_count, max.exp), lgkm = value_or_max(lgkm_count, max.lgkm);
  if (vm > max.vm || exp > max.exp || lgkm > max.lgkm) [[unlikely]] return {};
  uint32_t imm = 0;
  if (at_least(t, GfxLevel::Gfx11)) {
    imm = vm << 10 | lgkm << 4 | exp;
  } else if (at_least(t, GfxLevel::Gfx10)) {
    imm = (vm & 0xF) | (vm >> 4) << 14 | exp << 4 | lgkm << 8;
  } else if (t.level == GfxLevel::Gfx9) {
    imm = (vm & 0xF) | (vm >> 4) << 14 | exp << 4 | lgkm << 8 | 0x3000;
  } else {
    imm = vm | exp << 4 | lgkm << 8 | 0xC000 | 0x3000;   // the GFX9/10 extensions read as "no wait" (5.4)
  }
  return static_cast<uint16_t>(imm);
}

WaitCounts decode_waitcnt(const IsaTarget& t, uint16_t imm) {
  WaitCounts c;
  if (at_least(t, GfxLevel::Gfx12)) return c;
  const WaitcntMax max = waitcnt_max(t);
  uint32_t vm = 0, exp = 0, lgkm = 0;
  if (at_least(t, GfxLevel::Gfx11)) {
    vm = imm >> 10;
    lgkm = (imm >> 4) & 0x3F;
    exp = imm & 7;
  } else {
    vm = (imm & 0xF) | (at_least(t, GfxLevel::Gfx9) ? ((imm >> 14) & 3u) << 4 : 0u);
    exp = (imm >> 4) & 7;
    lgkm = (imm >> 8) & (at_least(t, GfxLevel::Gfx10) ? 0x3Fu : 0xFu);
  }
  c.vm = vm == max.vm ? kNoWait : static_cast<uint8_t>(vm);
  c.exp = exp == max.exp ? kNoWait : static_cast<uint8_t>(exp);
  c.lgkm = lgkm == max.lgkm ? kNoWait : static_cast<uint8_t>(lgkm);
  return c;
}

void emit_wait(AmdIsaAssembler& code, const WaitCounts& c) {
  if (code.status() != EncodeStatus::Ok) return;
  const IsaTarget& t = code.target();
  const bool gfx12_counters = c.load != kNoWait || c.store != kNoWait || c.sample != kNoWait || c.bvh != kNoWait || c.ds != kNoWait ||
                              c.km != kNoWait || c.x != kNoWait || c.async != kNoWait || c.tensor != kNoWait;
  if (below(t, GfxLevel::Gfx12)) {
    if (gfx12_counters) [[unlikely]] {
      code.set_error(EncodeStatus::NotOnTarget);
      return;
    }
    if (c.vm != kNoWait || c.exp != kNoWait || c.lgkm != kNoWait) {
      const Optional<uint16_t> imm = waitcnt_imm(t, c.vm, c.exp, c.lgkm);
      if (!imm.has_value()) [[unlikely]] {
        code.set_error(EncodeStatus::FieldRange);
        return;
      }
      code.sopp(Sopp::s_waitcnt, imm.value());
    }
    if (c.vs != kNoWait) {
      if (below(t, GfxLevel::Gfx10)) [[unlikely]] {
        code.set_error(EncodeStatus::NotOnTarget);
        return;
      }
      if (c.vs > 63) [[unlikely]] {
        code.set_error(EncodeStatus::FieldRange);
        return;
      }
      code.sopk(Sopk::s_waitcnt_vscnt, null(), c.vs);
    }
    return;
  }
  // GFX12 and later: one instruction per counter (the level's opcode table refuses the counters it lacks).
  if (c.vm != kNoWait || c.lgkm != kNoWait || c.vs != kNoWait) [[unlikely]] {
    code.set_error(EncodeStatus::NotOnTarget);
    return;
  }
  const bool range_ok = (c.load == kNoWait || c.load <= 63) && (c.store == kNoWait || c.store <= 63) &&
                        (c.sample == kNoWait || c.sample <= 63) && (c.bvh == kNoWait || c.bvh <= 7) && (c.exp == kNoWait || c.exp <= 7) &&
                        (c.ds == kNoWait || c.ds <= 63) && (c.km == kNoWait || c.km <= 31) && (c.x == kNoWait || c.x <= 63) &&
                        (c.async == kNoWait || c.async <= 63) && (c.tensor == kNoWait || c.tensor <= 63);
  if (!range_ok) [[unlikely]] {
    code.set_error(EncodeStatus::FieldRange);
    return;
  }
  bool ds_done = false;
  if (c.load != kNoWait && c.ds != kNoWait) {
    code.sopp(Sopp::s_wait_loadcnt_dscnt, static_cast<uint16_t>(c.load << 8 | c.ds));
    ds_done = true;
  } else if (c.load != kNoWait) {
    code.sopp(Sopp::s_wait_loadcnt, c.load);
  }
  if (c.store != kNoWait && c.ds != kNoWait && !ds_done) {
    code.sopp(Sopp::s_wait_storecnt_dscnt, static_cast<uint16_t>(c.store << 8 | c.ds));
    ds_done = true;
  } else if (c.store != kNoWait) {
    code.sopp(Sopp::s_wait_storecnt, c.store);
  }
  if (c.ds != kNoWait && !ds_done) code.sopp(Sopp::s_wait_dscnt, c.ds);
  if (c.sample != kNoWait) code.sopp(Sopp::s_wait_samplecnt, c.sample);
  if (c.bvh != kNoWait) code.sopp(Sopp::s_wait_bvhcnt, c.bvh);
  if (c.exp != kNoWait) code.sopp(Sopp::s_wait_expcnt, c.exp);
  if (c.km != kNoWait) code.sopp(Sopp::s_wait_kmcnt, c.km);
  if (c.x != kNoWait) code.sopp(Sopp::s_wait_xcnt, c.x);
  if (c.async != kNoWait) code.sopp(Sopp::s_wait_asynccnt, c.async);
  if (c.tensor != kNoWait) code.sopp(Sopp::s_wait_tensorcnt, c.tensor);
}

Optional<uint16_t> depctr_imm(const DepCtr& f) {
  if (f.va_vdst > 15 || f.va_sdst > 7 || f.va_ssrc > 1 || f.hold_cnt > 1 || f.vm_vsrc > 7 || f.va_vcc > 1 || f.sa_sdst > 1) [[unlikely]] return {};
  return static_cast<uint16_t>(uint32_t{f.va_vdst} << 12 | uint32_t{f.va_sdst} << 9 | uint32_t{f.va_ssrc} << 8 | uint32_t{f.hold_cnt} << 7 |
                               3u << 5 | uint32_t{f.vm_vsrc} << 2 | uint32_t{f.va_vcc} << 1 | f.sa_sdst);
}

DepCtr decode_depctr(uint16_t imm) {
  DepCtr f;
  f.va_vdst = static_cast<uint8_t>(imm >> 12);
  f.va_sdst = static_cast<uint8_t>((imm >> 9) & 7);
  f.va_ssrc = static_cast<uint8_t>((imm >> 8) & 1);
  f.hold_cnt = static_cast<uint8_t>((imm >> 7) & 1);
  f.vm_vsrc = static_cast<uint8_t>((imm >> 2) & 7);
  f.va_vcc = static_cast<uint8_t>((imm >> 1) & 1);
  f.sa_sdst = static_cast<uint8_t>(imm & 1);
  return f;
}

Optional<uint16_t> delay_alu_imm(DelayId id0, uint32_t skip, DelayId id1) {
  const uint32_t a = static_cast<uint8_t>(id0), b = static_cast<uint8_t>(id1);
  if (a > 11 || b > 11 || skip > 7) [[unlikely]] return {};
  return static_cast<uint16_t>(a | skip << 4 | b << 7);
}

void emit_nops(AmdIsaAssembler& code, uint32_t wait_states) {
  while (wait_states > 0 && code.status() == EncodeStatus::Ok) {
    const uint32_t n = wait_states < 16 ? wait_states : 16;
    code.sopp(Sopp::s_nop, static_cast<uint16_t>(n - 1));
    wait_states -= n;
  }
}

// ---------------------------------------------------------------- messages

bool message_exists(const IsaTarget& t, uint32_t id) {
  switch (id) {
    case 1: case 2: case 3: case 15: return true;
    case 4: return between(t, GfxLevel::Gfx8, GfxLevel::Gfx10_3);
    case 5: case 6: return between(t, GfxLevel::Gfx9, GfxLevel::Gfx11_7);
    case 7: case 8: case 10: return between(t, GfxLevel::Gfx9, GfxLevel::Gfx10_3);
    case 9: return at_least(t, GfxLevel::Gfx9);
    case 11: return between(t, GfxLevel::Gfx10, GfxLevel::Gfx10_3);
    default: return false;
  }
}

Optional<uint16_t> sendmsg_imm(const IsaTarget& t, uint32_t id) {
  if (!message_exists(t, id)) [[unlikely]] return {};
  // A GS message needs its operation: sendmsg_gs_imm.
  if (id == 2 && below(t, GfxLevel::Gfx11)) [[unlikely]] return {};
  return static_cast<uint16_t>(id);
}

Optional<uint16_t> sendmsg_gs_imm(const IsaTarget& t, uint32_t id, GsOp op, uint32_t stream) {
  if (at_least(t, GfxLevel::Gfx11) || (id != 2 && id != 3) || stream > 3) [[unlikely]] return {};
  if (id == 2 && op == GsOp::Nop) [[unlikely]] return {};
  if (id == 3 && op != GsOp::Nop) [[unlikely]] return {};
  return static_cast<uint16_t>(id | static_cast<uint32_t>(op) << 4 | stream << 8);
}

Optional<uint16_t> sendmsg_sys_imm(const IsaTarget& t, SysmsgOp op) {
  const uint32_t o = static_cast<uint8_t>(op);
  if (o < 1 || o > 4) [[unlikely]] return {};
  if (op == SysmsgOp::HostTrapAck && at_least(t, GfxLevel::Gfx9)) [[unlikely]] return {};
  return static_cast<uint16_t>(15u | o << 4);
}

Optional<uint32_t> gs_alloc_req_m0(uint32_t vertices, uint32_t primitives) {
  if (vertices > 0x7FF || primitives > 0x7FF) [[unlikely]] return {};
  return vertices | primitives << 12;
}

Optional<uint16_t> sendmsg_rtn_imm(const IsaTarget& t, MessageRtn m) {
  const uint32_t v = static_cast<uint8_t>(m);
  bool ok = false;
  if (v >= 128 && v <= 134) ok = at_least(t, GfxLevel::Gfx11);
  if (v == 135) ok = at_least(t, GfxLevel::Gfx12);
  if (v == 136 || v == 152) ok = at_least(t, GfxLevel::Gfx12_5);
  if (!ok) [[unlikely]] return {};
  return static_cast<uint16_t>(v);
}

Optional<uint16_t> wait_event_imm(const IsaTarget& t, bool wait_export_ready) {
  if (below(t, GfxLevel::Gfx11) || t.level == GfxLevel::Gfx12_5) [[unlikely]] return {};
  if (below(t, GfxLevel::Gfx12)) return static_cast<uint16_t>(wait_export_ready ? 0 : 1);   // DONT_WAIT_EXPORT_READY
  return static_cast<uint16_t>(wait_export_ready ? 2 : 0);                                   // EXPORT_READY
}

// ---------------------------------------------------------------- hardware registers

bool hwreg_exists(const IsaTarget& t, uint32_t id) {
  const bool cdna94 = t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950;   // gfx9.4: 20-24 are XCC_ID and the SQ perf snapshot (5.6)
  switch (id) {
    case 1: case 2: case 5: case 6: case 7: return true;
    case 3: return below(t, GfxLevel::Gfx12);
    case 4: return !between(t, GfxLevel::Gfx11, GfxLevel::Gfx11_7);
    case 8: case 9: case 13: case 14: return t.level == GfxLevel::Gfx9;
    case 10: case 11: case 12: return t.level == GfxLevel::Gfx9 || at_least(t, GfxLevel::Gfx12);
    case 15: return at_least(t, GfxLevel::Gfx9);
    case 16: case 17: return between(t, GfxLevel::Gfx9, GfxLevel::Gfx10_3) || at_least(t, GfxLevel::Gfx12);
    case 18: case 19: return at_least(t, GfxLevel::Gfx9);
    case 20: case 21: return at_least(t, GfxLevel::Gfx10) || cdna94;
    case 22: return t.level == GfxLevel::Gfx10 || cdna94;
    case 23: case 24: return at_least(t, GfxLevel::Gfx10) || cdna94;
    case 25: return between(t, GfxLevel::Gfx10, GfxLevel::Gfx11_7);
    case 26: return at_least(t, GfxLevel::Gfx11);
    case 27: return between(t, GfxLevel::Gfx11, GfxLevel::Gfx11_7);
    case 28: return between(t, GfxLevel::Gfx11, GfxLevel::Gfx11_7) || at_least(t, GfxLevel::Gfx12_5);
    case 29: return at_least(t, GfxLevel::Gfx10_3);
    case 30: case 31: case 32: return t.level == GfxLevel::Gfx12 || t.level == GfxLevel::Gfx12_5;
    case 33: case 34: return at_least(t, GfxLevel::Gfx12_5);
    default: return false;
  }
}

Optional<uint16_t> hwreg_imm(const IsaTarget& t, uint32_t id, uint32_t offset, uint32_t size) {
  if (id > 63 || offset > 31 || size == 0 || size > 32 - offset) [[unlikely]] return {};
  if (!hwreg_exists(t, id)) [[unlikely]] return {};
  return static_cast<uint16_t>((size - 1) << 11 | offset << 6 | id);
}

HwregField decode_hwreg(uint16_t imm) {
  return HwregField{static_cast<uint8_t>(imm & 0x3F), static_cast<uint8_t>((imm >> 6) & 0x1F), static_cast<uint8_t>((imm >> 11) + 1)};
}

uint8_t float_mode_byte(const FloatMode& m) {
  return static_cast<uint8_t>(static_cast<uint32_t>(m.round_f32) | static_cast<uint32_t>(m.round_f16_f64) << 2 |
                              static_cast<uint32_t>(m.denorm_f32) << 4 | static_cast<uint32_t>(m.denorm_f16_f64) << 6);
}

FloatMode decode_float_mode(uint8_t b) {
  FloatMode m;
  m.round_f32 = static_cast<RoundMode>(b & 3);
  m.round_f16_f64 = static_cast<RoundMode>((b >> 2) & 3);
  m.denorm_f32 = static_cast<DenormMode>((b >> 4) & 3);
  m.denorm_f16_f64 = static_cast<DenormMode>((b >> 6) & 3);
  return m;
}

uint16_t round_mode_imm(const FloatMode& m) { return static_cast<uint16_t>(float_mode_byte(m) & 0xF); }
uint16_t denorm_mode_imm(const FloatMode& m) { return static_cast<uint16_t>(float_mode_byte(m) >> 4); }

uint32_t mode_vgpr_msb_bits(uint32_t dst, uint32_t src0, uint32_t src1, uint32_t src2) {
  return (dst & 3u) << 12 | (src0 & 3u) << 14 | (src1 & 3u) << 16 | (src2 & 3u) << 18;
}

HwregField gpr_alloc_vgpr_size(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx10)) return HwregField{hwreg::kGprAlloc, 8, 6};
  if (below(t, GfxLevel::Gfx11)) return HwregField{hwreg::kGprAlloc, 8, 8};
  if (below(t, GfxLevel::Gfx12_5)) return HwregField{hwreg::kGprAlloc, 12, 8};
  return HwregField{hwreg::kGprAlloc, 0, 0};   // GFX12.5, GFX13: not given (open gap)
}

HwregField gpr_alloc_sgpr_size(const IsaTarget& t) {
  if (between(t, GfxLevel::Gfx8, GfxLevel::Gfx9)) return HwregField{hwreg::kGprAlloc, 24, 3};
  return HwregField{hwreg::kGprAlloc, 0, 0};
}

HwregField lds_alloc_lds_size(const IsaTarget& t) {
  (void)t;
  return HwregField{hwreg::kLdsAlloc, 12, 9};
}

HwregField lds_alloc_vgpr_shared_size(const IsaTarget& t) {
  if (between(t, GfxLevel::Gfx10, GfxLevel::Gfx10_3)) return HwregField{hwreg::kLdsAlloc, 24, 4};
  return HwregField{hwreg::kLdsAlloc, 0, 0};
}

HwId decode_hw_id(uint32_t v) {
  HwId h;
  h.wave = static_cast<uint8_t>((v & 0xF) | ((v >> 15) & 1u) << 4);   // the fifth wave bit at [15] (HW_ID_LEGACY of GFX10)
  h.simd = static_cast<uint8_t>((v >> 4) & 3);
  h.pipe = static_cast<uint8_t>((v >> 6) & 3);
  h.cu = static_cast<uint8_t>((v >> 8) & 0xF);
  h.sh = static_cast<uint8_t>((v >> 12) & 1);
  h.se = static_cast<uint8_t>((v >> 13) & 3);
  h.tg = static_cast<uint8_t>((v >> 16) & 0xF);
  h.vm = static_cast<uint8_t>((v >> 20) & 0xF);
  h.queue = static_cast<uint8_t>((v >> 24) & 7);
  h.state = static_cast<uint8_t>((v >> 27) & 7);
  h.me = static_cast<uint8_t>(v >> 30);
  return h;
}

HwId1 decode_hw_id1(uint32_t v) {
  HwId1 h;
  h.wave = static_cast<uint8_t>(v & 0x1F);
  h.simd = static_cast<uint8_t>((v >> 8) & 3);
  h.wgp = static_cast<uint8_t>((v >> 10) & 0xF);
  h.sa = static_cast<uint8_t>((v >> 16) & 1);
  h.se = static_cast<uint8_t>((v >> 18) & 3);
  return h;
}

}  // namespace hardware::amd_isa
