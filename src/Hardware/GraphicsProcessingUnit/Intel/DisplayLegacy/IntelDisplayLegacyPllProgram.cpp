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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kPllSettleUs = 150;          // GMCH and PCH PLL, first write
constexpr uint64_t kPchPllLatchUs = 200;        // PCH PLL, second write and disable
constexpr uint64_t kVlvLockTimeoutUs = 1000;    // DPLL_LOCK_VLV
constexpr uint64_t kLockPollUs = 10;
constexpr uint64_t kHswPllSettleUs = 20;        // SPLL, WRPLL
constexpr uint64_t kFclkDoneTimeoutUs = 1;      // LCPLL_CD_SOURCE_FCLK_DONE
constexpr uint64_t kLcpllUnlockTimeoutUs = 1000;
constexpr uint64_t kLcpllLockTimeoutUs = 5000;
constexpr uint64_t kDCompTimeoutUs = 1000;
constexpr uint64_t kIclkipSettleUs = 24;

bool pipe_exists(const DisplayIo& io, uint8_t pipe) { return pipe < io.map().pipes(); }

// The pcode or the PHY write was refused: map the mailbox status.
DisplayStatus sb_status(SidebandStatus status) { return from_sideband(status); }

}  // namespace

// --- Gen2 to Gen4

DisplayStatus gmch_pll_enable(const DisplayIo& io, uint8_t pipe, const DpllRegisters& values) {
  const Platform p = io.platform();
  if (!is_gmch(p) || is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (p != Platform::I830 && (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  // The PLL is write-protected while the panel power sequencer reports the registers locked (section 6.1).
  if ((io.chip().mobile || p == Platform::Pineview) && p != Platform::I830) {
    const uint32_t control = io.read(reg::kPpControl, 0);
    io.write(reg::kPpControl, pp_control_write_value(false, control));
  }
  io.write(reg::kFp0, values.fp0, pipe);
  io.write(reg::kFp1, values.fp1, pipe);
  // The p1/p2 change only takes effect when the PLL passes through VGA mode.
  io.write(reg::kDpll, values.dpll & ~reg::kDpllVgaModeDis, pipe);
  io.write(reg::kDpll, values.dpll, pipe);
  io.post(reg::kDpll, pipe);
  io.delay_us(kPllSettleUs);
  if (values.has_dpll_md) io.write(reg::kDpllMd, values.dpll_md, pipe);
  else io.write(reg::kDpll, values.dpll, pipe);   // Gen2/3: the pixel multiplier is taken once the clock is stable
  for (int i = 0; i < 3; ++i) {
    io.write(reg::kDpll, values.dpll, pipe);
    io.post(reg::kDpll, pipe);
    io.delay_us(kPllSettleUs);
  }
  return DisplayStatus::Ok;
}

DisplayStatus gmch_pll_disable(const DisplayIo& io, uint8_t pipe) {
  const Platform p = io.platform();
  if (!is_gmch(p) || is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (p == Platform::I830) return DisplayStatus::Refused;   // its pipes and PLLs keep running (section 12.1 step 8)
  io.write(reg::kDpll, reg::kDpllVgaModeDis, pipe);
  io.post(reg::kDpll, pipe);
  return DisplayStatus::Ok;
}

// --- PCH PLLs

Optional<uint8_t> PchPllPool::reserve(Pch pch, uint8_t transcoder, const DpllRegisters& values, bool* first_user) {
  if (first_user) *first_user = false;
  if (transcoder >= kTranscoders || (pch != Pch::IbexPeak && pch != Pch::CougarPoint)) [[unlikely]] return {};
  if (pch == Pch::IbexPeak && transcoder >= kPlls) [[unlikely]] return {};
  const auto same = [&](const Slot& slot) {
    return slot.values.fp0 == values.fp0 && slot.values.fp1 == values.fp1 && slot.values.dpll == values.dpll;
  };
  const int8_t held = of_transcoder_[transcoder];
  if (held >= 0) {
    // Already has one: the same values keep it; other values need release() first (the caller may have to disable it).
    if (same(slots_[held])) return static_cast<uint8_t>(held);
    return {};
  }
  uint8_t chosen = kPlls;
  if (pch == Pch::IbexPeak) {
    const Slot& own = slots_[transcoder];
    if (own.users != 0 && !same(own)) return {};
    chosen = transcoder;
  } else {
    for (uint8_t i = 0; i < kPlls && chosen == kPlls; ++i) {
      if (slots_[i].users != 0 && same(slots_[i])) chosen = i;
    }
    for (uint8_t i = 0; i < kPlls && chosen == kPlls; ++i) {
      if (slots_[i].users == 0) chosen = i;
    }
    if (chosen == kPlls) return {};   // both in use with other values: an ordinary outcome for a third configuration
  }
  Slot& slot = slots_[chosen];
  if (slot.users == 0) {
    slot.values = values;
    if (first_user) *first_user = true;
  }
  slot.users = static_cast<uint8_t>(slot.users | (1u << transcoder));
  of_transcoder_[transcoder] = static_cast<int8_t>(chosen);
  return chosen;
}

bool PchPllPool::adopt(Pch pch, uint8_t transcoder, uint8_t pll, const DpllRegisters& values) {
  if (transcoder >= kTranscoders || pll >= kPlls || (pch != Pch::IbexPeak && pch != Pch::CougarPoint)) [[unlikely]] return false;
  if (pch == Pch::IbexPeak && pll != transcoder) [[unlikely]] return false;
  if (of_transcoder_[transcoder] >= 0) [[unlikely]] return false;
  Slot& slot = slots_[pll];
  if (slot.users != 0 && (slot.values.fp0 != values.fp0 || slot.values.fp1 != values.fp1 || slot.values.dpll != values.dpll)) [[unlikely]] {
    return false;
  }
  if (slot.users == 0) slot.values = values;
  slot.users = static_cast<uint8_t>(slot.users | (1u << transcoder));
  of_transcoder_[transcoder] = static_cast<int8_t>(pll);
  return true;
}

bool PchPllPool::release(uint8_t transcoder) {
  if (transcoder >= kTranscoders || of_transcoder_[transcoder] < 0) return false;
  Slot& slot = slots_[of_transcoder_[transcoder]];
  of_transcoder_[transcoder] = -1;
  slot.users = static_cast<uint8_t>(slot.users & ~(1u << transcoder));
  return slot.users == 0;
}

Optional<uint8_t> PchPllPool::pll_of(uint8_t transcoder) const {
  if (transcoder >= kTranscoders || of_transcoder_[transcoder] < 0) return {};
  return static_cast<uint8_t>(of_transcoder_[transcoder]);
}

uint8_t PchPllPool::users(uint8_t pll) const {
  if (pll >= kPlls) return 0;
  return static_cast<uint8_t>(__builtin_popcount(slots_[pll].users));
}

namespace {
bool has_pch_plls(const DisplayIo& io) { return io.chip().pch == Pch::IbexPeak || io.chip().pch == Pch::CougarPoint; }
}  // namespace

DisplayStatus pch_pll_enable(const DisplayIo& io, uint8_t pll, const DpllRegisters& values) {
  if (!has_pch_plls(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pll >= PchPllPool::kPlls) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kPchFp0, values.fp0, pll);
  io.write(reg::kPchFp1, values.fp1, pll);
  io.write(reg::kPchDpll, values.dpll, pll);
  io.post(reg::kPchDpll, pll);
  io.delay_us(kPllSettleUs);
  io.write(reg::kPchDpll, values.dpll, pll);   // the pixel multiplier latches now
  io.post(reg::kPchDpll, pll);
  io.delay_us(kPchPllLatchUs);
  return DisplayStatus::Ok;
}

DisplayStatus pch_pll_disable(const DisplayIo& io, uint8_t pll) {
  if (!has_pch_plls(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pll >= PchPllPool::kPlls) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kPchDpll, 0, pll);
  io.post(reg::kPchDpll, pll);
  io.delay_us(kPchPllLatchUs);
  return DisplayStatus::Ok;
}

namespace {
constexpr uint32_t trans_dpll_enable(uint8_t transcoder) { return 1u << (4 * transcoder + 3); }
constexpr uint32_t trans_dpllb_sel(uint8_t transcoder) { return 1u << (4 * transcoder); }
}  // namespace

DisplayStatus pch_pll_select(const DisplayIo& io, uint8_t transcoder, uint8_t pll) {
  if (!has_pch_plls(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pll >= PchPllPool::kPlls || transcoder >= PchPllPool::kTranscoders || transcoder >= io.map().pipes()) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  if (io.chip().pch == Pch::IbexPeak) return pll == transcoder ? DisplayStatus::Ok : DisplayStatus::InvalidArgument;
  const uint32_t set = trans_dpll_enable(transcoder) | (pll == 1 ? trans_dpllb_sel(transcoder) : 0u);
  (void)io.modify(reg::kPchDpllSel, trans_dpll_enable(transcoder) | trans_dpllb_sel(transcoder), set);
  return DisplayStatus::Ok;
}

DisplayStatus pch_pll_deselect(const DisplayIo& io, uint8_t transcoder) {
  if (!has_pch_plls(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (transcoder >= PchPllPool::kTranscoders || transcoder >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (io.chip().pch == Pch::IbexPeak) return DisplayStatus::Ok;   // no selector: PLL and transcoder are tied
  (void)io.modify(reg::kPchDpllSel, trans_dpll_enable(transcoder) | trans_dpllb_sel(transcoder), 0);
  return DisplayStatus::Ok;
}

// --- Valleyview

namespace {

// One DPIO write; false stops the sequence.
struct PhyWriter {
  Sideband& sideband;
  IosfUnit unit;
  SidebandStatus status = SidebandStatus::Ok;

  void write(uint32_t address, uint32_t value) {
    if (status == SidebandStatus::Ok) status = sideband.iosf_write(unit, address, value);
  }
  void update(uint32_t address, uint32_t mask, uint32_t bits) {
    if (status == SidebandStatus::Ok) status = sideband.iosf_update(unit, address, mask, bits);
  }
  uint32_t read(uint32_t address) {
    uint32_t value = 0;
    if (status == SidebandStatus::Ok) status = sideband.iosf_read(unit, address, &value);
    return value;
  }
  bool ok() const { return status == SidebandStatus::Ok; }
};

}  // namespace

DisplayStatus vlv_pll_enable(const DisplayIo& io, uint8_t pipe, const PllDividers& d, PllOutput output, uint32_t port_clock_khz,
                             uint32_t dpll_md) {
  if (io.platform() != Platform::Valleyview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe > 1 || output == PllOutput::Dsi) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (d.n > 0xF || d.m1 > 0x7 || d.m2 > 0xFF || d.p1 > 0x7 || d.p2 > 0x1F) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  const uint32_t ch = pipe;
  const bool dp = output == PllOutput::DisplayPort;
  PhyWriter phy{*io.sideband(), iosf::kDpio};

  // 1. Reference clocks on, VCO and external buffer off.
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Valleyview, pipe, true), pipe);
  // 2. Pipe B: op-amp recalibration.
  if (pipe == 1) {
    phy.update(sb::address(sb::kVlvPllDw17, ch), 0xFFu, 0x30u);
    phy.update(sb::address(sb::kVlvRefDw11), 0xFF000000u, 0x8Cu << 24);
    phy.update(sb::address(sb::kVlvPllDw17, ch), 0xFFu, 0);
    phy.update(sb::address(sb::kVlvRefDw11), 0xFF000000u, 0xB0u << 24);
  }
  // 3.
  phy.write(sb::address(sb::kVlvPcsDw17Bcast), 0x0100000Fu);
  phy.update(sb::address(sb::kVlvPllDw16, ch), 0xFF000000u, 0);
  phy.write(sb::address(sb::kVlvCmnDw0), 0x610u);
  // 4. Dividers, then again with calibration.
  const uint32_t dividers = sb::kDpioM1DivMask.place(d.m1) | sb::kDpioM2DivMask.place(d.m2) | sb::kDpioP1DivMask.place(d.p1) |
                            sb::kDpioP2DivMask.place(d.p2) | sb::kDpioNDivMask.place(d.n) | sb::kDpioKDivMask.place(1) |
                            sb::kDpioS1DivMask.place(sb::kDpioS1DivHdmidp);
  phy.write(sb::address(sb::kVlvPllDw3, ch), dividers);
  phy.write(sb::address(sb::kVlvPllDw3, ch), dividers | sb::kDpioEnableCalibration);
  // 5. to 8. Analog settings.
  const bool slow_or_tmds = (dp && port_clock_khz == 162000) || output == PllOutput::Hdmi || output == PllOutput::Analog;
  phy.write(sb::address(sb::kVlvPllDw18, ch), slow_or_tmds ? 0x009F0003u : 0x00D0000Fu);
  const bool pipe_a = pipe == 0;
  phy.write(sb::address(sb::kVlvPllDw5, ch), (dp == pipe_a) ? 0x0DF40000u : 0x0DF70000u);
  // DW7: the document's "plus 0x01000000 for DP" is an OR, as for the other bit settings; that bit is already part of 0x01C00000.
  const uint32_t dw7 = phy.read(sb::address(sb::kVlvPllDw7, ch));
  phy.write(sb::address(sb::kVlvPllDw7, ch), (dw7 & 0x0000FF00u) | 0x01C00000u | (dp ? 0x01000000u : 0u));
  phy.write(sb::address(sb::kVlvPllDw19, ch), 0x87871000u);
  if (!phy.ok()) [[unlikely]] return sb_status(phy.status);
  // 9. Start and wait for lock.
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Valleyview, pipe, false), pipe);
  io.post(reg::kDpll, pipe);
  io.delay_us(kPllSettleUs);
  if (!io.wait(reg::kDpll, reg::kDpllLockVlv, reg::kDpllLockVlv, kVlvLockTimeoutUs, kLockPollUs, pipe)) [[unlikely]] {
    io.write(reg::kDpll, vlv_chv_dpll(Platform::Valleyview, pipe, true), pipe);
    return DisplayStatus::Timeout;
  }
  // 10.
  io.write(reg::kDpllMd, dpll_md, pipe);
  return DisplayStatus::Ok;
}

DisplayStatus vlv_pll_disable(const DisplayIo& io, uint8_t pipe) {
  if (io.platform() != Platform::Valleyview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Valleyview, pipe, true), pipe);
  io.post(reg::kDpll, pipe);
  return DisplayStatus::Ok;
}

// --- Cherryview

ChvLoopFilter chv_loop_filter(uint32_t vco_khz) {
  if (vco_khz == 5400000) return {3, 8, 1, 9};
  if (vco_khz <= 6200000) return {5, 0xB, 3, 9};
  if (vco_khz <= 6480000) return {4, 9, 3, 8};
  return {4, 9, 3, 0};   // above the documented range: the table's last row
}

Optional<ChvPhyChannel> chv_phy_channel(uint8_t pipe) {
  switch (pipe) {
    case 0: return ChvPhyChannel{iosf::kDpio, 0, 0};
    case 1: return ChvPhyChannel{iosf::kDpio, 0, 1};
    case 2: return ChvPhyChannel{iosf::kDpio2, 1, 0};
    default: return {};
  }
}

DisplayStatus chv_pll_enable(const DisplayIo& io, uint8_t pipe, const PllDividers& d, uint32_t dpll_md, ChvDpllMdShadow& shadow) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<ChvPhyChannel> where = chv_phy_channel(pipe);
  if (!where.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (d.p1 > 0x7 || d.p2 > 0x1F || (d.m2 >> 22) > 0xFF) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  const uint32_t ch = where.value().channel;
  PhyWriter phy{*io.sideband(), where.value().unit};
  const uint32_t fraction = d.m2 & 0x3FFFFFu;

  // 1.
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Cherryview, pipe, true), pipe);
  // 2. Post dividers.
  phy.write(sb::address(sb::kChvCmnDw13, ch), sb::kDpioChvS1DivMask.place(5) | sb::kDpioChvP1DivMask.place(d.p1) |
                                                  sb::kDpioChvP2DivMask.place(d.p2) | sb::kDpioChvKDivMask.place(1));
  // 3. Feedback dividers.
  phy.write(sb::address(sb::kChvPllDw0, ch), sb::kDpioChvM2DivMask.place(d.m2 >> 22));
  phy.write(sb::address(sb::kChvPllDw1, ch), sb::kDpioChvM1DivMask.place(sb::kDpioChvM1DivBy2) | sb::kDpioChvNDivMask.place(1));
  phy.write(sb::address(sb::kChvPllDw2, ch), sb::kDpioChvM2FracDivMask.place(fraction));
  // 4. Feed-forward gain and fractional mode.
  phy.update(sb::address(sb::kChvPllDw3, ch), sb::kDpioChvFeedfwdGainMask.mask() | sb::kDpioChvFracDivEn,
             sb::kDpioChvFeedfwdGainMask.place(2) | (fraction != 0 ? sb::kDpioChvFracDivEn : 0u));
  // 5. Lock threshold.
  phy.update(sb::address(sb::kChvPllDw9, ch), sb::kDpioChvIntLockThresholdMask.mask() | sb::kDpioChvIntLockThresholdSelCoarse,
             sb::kDpioChvIntLockThresholdMask.place(5) | (fraction == 0 ? sb::kDpioChvIntLockThresholdSelCoarse : 0u));
  // 6. Loop filter and TDC target by VCO.
  const ChvLoopFilter filter = chv_loop_filter(d.vco);
  phy.update(sb::address(sb::kChvPllDw6, ch),
             sb::kDpioChvPropCoeffMask.mask() | sb::kDpioChvIntCoeffMask.mask() | sb::kDpioChvGainCtrlMask.mask(),
             sb::kDpioChvPropCoeffMask.place(filter.prop_coeff) | sb::kDpioChvIntCoeffMask.place(filter.int_coeff) |
                 sb::kDpioChvGainCtrlMask.place(filter.gain_ctrl));
  phy.update(sb::address(sb::kChvPllDw8, ch), sb::kDpioChvTdcTargetCntMask.mask(), sb::kDpioChvTdcTargetCntMask.place(filter.tdc_target));
  // 7. and 8. AFC recalibration, then the 10-bit clock to the display.
  phy.update(sb::address(sb::kChvCmnDw14, ch), sb::kDpioAfcRecal, sb::kDpioAfcRecal);
  phy.update(sb::address(sb::kChvCmnDw14, ch), sb::kDpioDclkpEn, sb::kDpioDclkpEn);
  if (!phy.ok()) [[unlikely]] return sb_status(phy.status);
  io.delay_us(1);
  // 9.
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Cherryview, pipe, false), pipe);
  if (!io.wait(reg::kDpll, reg::kDpllLockVlv, reg::kDpllLockVlv, kVlvLockTimeoutUs, kLockPollUs, pipe)) [[unlikely]] {
    (void)chv_pll_disable(io, pipe);
    return DisplayStatus::Timeout;
  }
  // 10. DPLL_MD; pipes B and C share DPLL_MD(PIPE_B) behind CBR4_VLV.
  if (pipe == 0) {
    io.write(reg::kDpllMd, dpll_md, 0);
  } else {
    io.write(reg::kCbr4Vlv, 1u << (7 + 11 * pipe));
    io.write(reg::kDpllMd, dpll_md, 1);
    io.write(reg::kCbr4Vlv, 0);
  }
  shadow.set(pipe, dpll_md);
  return DisplayStatus::Ok;
}

DisplayStatus chv_pll_disable(const DisplayIo& io, uint8_t pipe) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<ChvPhyChannel> where = chv_phy_channel(pipe);
  if (!where.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kDpll, vlv_chv_dpll(Platform::Cherryview, pipe, true), pipe);
  io.post(reg::kDpll, pipe);
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  return sb_status(io.sideband()->iosf_update(where.value().unit, sb::address(sb::kChvCmnDw14, where.value().channel), sb::kDpioDclkpEn, 0));
}

// --- Haswell / Broadwell

namespace {
bool is_hsw_bdw(const DisplayIo& io) { return is_ddi(io.platform()); }
}  // namespace

DisplayStatus spll_enable(const DisplayIo& io) {
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  io.write(reg::kSpllCtl, reg::kSpllPllEnable | reg::kSpllFreq1350MHz | reg::kSpllRefMuxedSsc);
  io.post(reg::kSpllCtl);
  io.delay_us(kHswPllSettleUs);
  return DisplayStatus::Ok;
}

DisplayStatus spll_disable(const DisplayIo& io) {
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  (void)io.modify(reg::kSpllCtl, reg::kSpllPllEnable, 0);
  io.post(reg::kSpllCtl);
  return DisplayStatus::Ok;
}

DisplayStatus wrpll_enable(const DisplayIo& io, uint8_t pll, const WrpllDividers& d) {
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pll > 1 || d.r2 == 0 || d.r2 > 0xFF || d.n2 == 0 || d.n2 > 0xFF || d.p == 0 || d.p > 0x3F) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  io.write(reg::kWrpllCtl, encode_wrpll(d), pll);
  io.post(reg::kWrpllCtl, pll);
  io.delay_us(kHswPllSettleUs);
  return DisplayStatus::Ok;
}

DisplayStatus wrpll_disable(const DisplayIo& io, uint8_t pll, bool* used_pch_ssc) {
  if (used_pch_ssc) *used_pch_ssc = false;
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pll > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t value = io.read(reg::kWrpllCtl, pll);
  io.write(reg::kWrpllCtl, value & ~reg::kWrpllPllEnable, pll);
  io.post(reg::kWrpllCtl, pll);
  if (used_pch_ssc) *used_pch_ssc = (value & reg::kWrpllRefMask.mask()) == reg::kWrpllRefPchSsc;
  return DisplayStatus::Ok;
}

namespace {

// D_COMP write: Haswell through pcode (the register reads at its MCHBAR mirror), Broadwell by MMIO.
DisplayStatus write_d_comp(const DisplayIo& io, uint32_t value) {
  if (io.platform() == Platform::Haswell) {
    if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
    uint8_t error = 0;
    return sb_status(io.sideband()->pcode_write(pcode::kWriteDComp, value, &error));
  }
  io.write(reg::kDCompBdw, value);
  io.post(reg::kDCompBdw);
  return DisplayStatus::Ok;
}

const reg::Reg& d_comp_register(const DisplayIo& io) { return io.platform() == Platform::Haswell ? reg::kDCompHsw : reg::kDCompBdw; }

}  // namespace

DisplayStatus lcpll_disable(const DisplayIo& io) {
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  // 2. CDCLK from FCLK.
  (void)io.modify(reg::kLcpllCtl, 0, reg::kLcpllCdSourceFclk);
  if (!io.wait(reg::kLcpllCtl, reg::kLcpllCdSourceFclkDone, reg::kLcpllCdSourceFclkDone, kFclkDoneTimeoutUs, 1)) [[unlikely]] {
    (void)io.modify(reg::kLcpllCtl, reg::kLcpllCdSourceFclk, 0);
    return DisplayStatus::Timeout;
  }
  // 3. PLL off.
  (void)io.modify(reg::kLcpllCtl, 0, reg::kLcpllPllDisable);
  io.post(reg::kLcpllCtl);
  if (!io.wait(reg::kLcpllCtl, reg::kLcpllPllLock, 0, kLcpllUnlockTimeoutUs, 10)) [[unlikely]] return DisplayStatus::Timeout;
  // 4. D_COMP off, then wait for a running compensation to end.
  const uint32_t d_comp = io.read(d_comp_register(io));
  const DisplayStatus written = write_d_comp(io, d_comp | reg::kDCompCompDisable);
  if (written != DisplayStatus::Ok) [[unlikely]] return written;
  io.delay_us(1);   // 100 ns
  if (!io.wait(d_comp_register(io), reg::kDCompRcompInProgress, 0, kDCompTimeoutUs, 10)) [[unlikely]] return DisplayStatus::Timeout;
  // 5.
  (void)io.modify(reg::kLcpllCtl, 0, reg::kLcpllPowerDownAllow);
  io.post(reg::kLcpllCtl);
  return DisplayStatus::Ok;
}

DisplayStatus lcpll_restore(const DisplayIo& io, bool* restored) {
  if (restored) *restored = false;
  if (!is_hsw_bdw(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint32_t state_bits = reg::kLcpllPllLock | reg::kLcpllPllDisable | reg::kLcpllCdSourceFclk | reg::kLcpllPowerDownAllow;
  const uint32_t lcpll = io.read(reg::kLcpllCtl);
  if ((lcpll & state_bits) == reg::kLcpllPllLock) return DisplayStatus::Ok;   // running as it should: nothing to do
  if (lcpll & reg::kLcpllPowerDownAllow) {
    (void)io.modify(reg::kLcpllCtl, reg::kLcpllPowerDownAllow, 0);
    io.post(reg::kLcpllCtl);
  }
  const uint32_t d_comp = io.read(d_comp_register(io));
  const DisplayStatus written = write_d_comp(io, (d_comp | reg::kDCompCompForce) & ~reg::kDCompCompDisable);
  if (written != DisplayStatus::Ok) [[unlikely]] return written;
  (void)io.modify(reg::kLcpllCtl, reg::kLcpllPllDisable, 0);
  if (!io.wait(reg::kLcpllCtl, reg::kLcpllPllLock, reg::kLcpllPllLock, kLcpllLockTimeoutUs, 10)) [[unlikely]] return DisplayStatus::Timeout;
  if (io.read(reg::kLcpllCtl) & reg::kLcpllCdSourceFclk) {
    (void)io.modify(reg::kLcpllCtl, reg::kLcpllCdSourceFclk, 0);
    if (!io.wait(reg::kLcpllCtl, reg::kLcpllCdSourceFclkDone, 0, kFclkDoneTimeoutUs, 1)) [[unlikely]] return DisplayStatus::Timeout;
  }
  if (restored) *restored = true;
  return DisplayStatus::Ok;
}

// --- Lynx Point iCLKIP

namespace {
bool is_lpt(const DisplayIo& io) { return io.chip().pch == Pch::LynxPointH || io.chip().pch == Pch::LynxPointLp; }
}  // namespace

DisplayStatus iclkip_disable(const DisplayIo& io) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  io.write(reg::kPixclkGate, 0);
  return sb_status(io.sideband()->sbi_update(sbi::Destination::Iclk, iclk::kSscCtl6, iclk::kSscCtlDisable, iclk::kSscCtlDisable));
}

DisplayStatus iclkip_program(const DisplayIo& io, uint32_t clock_khz, IclkipDividers* programmed) {
  if (!is_lpt(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<IclkipDividers> dividers = find_iclkip(clock_khz);
  if (!dividers.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  Sideband& sb = *io.sideband();
  // 2. Gate the clock, stop the synthesiser.
  DisplayStatus status = iclkip_disable(io);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  // 3. Dividers.
  uint32_t old = 0;
  SidebandStatus s = sb.sbi_read(sbi::Destination::Iclk, iclk::kSscDivIntPhase6, &old);
  if (s == SidebandStatus::Ok) s = sb.sbi_write(sbi::Destination::Iclk, iclk::kSscDivIntPhase6, encode_iclkip_divintphase(dividers.value(), old));
  // 4. Auxiliary divider.
  if (s == SidebandStatus::Ok) {
    s = sb.sbi_update(sbi::Destination::Iclk, iclk::kSscAuxDiv6, iclk::kAuxDivSelect, dividers.value().auxdiv ? iclk::kAuxDivSelect : 0u);
  }
  // 5. Start, wait, ungate.
  if (s == SidebandStatus::Ok) s = sb.sbi_update(sbi::Destination::Iclk, iclk::kSscCtl6, iclk::kSscCtlDisable, 0);
  if (s != SidebandStatus::Ok) [[unlikely]] return sb_status(s);   // the clock stays gated
  io.delay_us(kIclkipSettleUs);
  io.write(reg::kPixclkGate, reg::kPixclkGateUngate);
  if (programmed) *programmed = dividers.value();
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
