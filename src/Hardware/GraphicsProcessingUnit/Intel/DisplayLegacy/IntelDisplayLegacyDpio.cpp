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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

// One PHY's sideband writes in a row: the first failure is kept and every later access is skipped.
struct Phy {
  Sideband& sideband;
  IosfUnit unit;
  SidebandStatus status = SidebandStatus::Ok;

  void write(uint32_t address, uint32_t value) {
    if (status == SidebandStatus::Ok) status = sideband.iosf_write(unit, address, value);
  }
  uint32_t read(uint32_t address) {
    uint32_t value = 0;
    if (status == SidebandStatus::Ok) status = sideband.iosf_read(unit, address, &value);
    return value;
  }
  // Read, clear `clear`, set `set`, write (one locked pair on the sideband).
  void update(uint32_t address, uint32_t clear, uint32_t set) {
    if (status == SidebandStatus::Ok) status = sideband.iosf_update(unit, address, clear | set, set);
  }
  [[nodiscard]] DisplayStatus result() const { return from_sideband(status); }
};

// The port's PHY channel on this platform, or the reason there is none.
DisplayStatus resolve(const DisplayIo& io, Platform platform, uint8_t port, DpioPort* out) {
  if (io.platform() != platform) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<DpioPort> p = dpio_port(platform, port);
  if (!p) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!io.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
  *out = *p;
  return DisplayStatus::Ok;
}

[[nodiscard]] bool valid_lanes(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

// The lane power-down override bit of (phy, channel) in DISPLAY_PHY_CONTROL (section 7.7).
[[nodiscard]] constexpr uint32_t override_enable_bit(uint8_t phy, uint8_t channel) { return 1u << (2u * phy + channel + 27u); }
[[nodiscard]] constexpr uint8_t override_mask(uint32_t control, uint8_t phy, uint8_t channel) {
  return static_cast<uint8_t>((control >> (8u * phy + 4u * channel + 11u)) & 0xFu);
}

// Section 12.21, the Valleyview DisplayPort table: [pre-emphasis][swing], 0 where swing + pre-emphasis > 3.
struct VlvRow {
  uint32_t pcs_dw9;
  uint32_t tx_dw4[4];
  uint32_t tx_dw2[4];
};
constexpr VlvRow kVlvLevels[4] = {
    {0x00004000u, {0x2B405555u, 0x2B404040u, 0x2B245555u, 0x2B405555u}, {0x552AB83Au, 0x5548B83Au, 0x5560B83Au, 0x5598DA3Au}},
    {0x00002000u, {0x2B404040u, 0x2B404848u, 0x2B404040u, 0}, {0x5552B83Au, 0x5580B83Au, 0x55ADDA3Au, 0}},
    {0x00000000u, {0x2B305555u, 0x2B2B4040u, 0, 0}, {0x5570B83Au, 0x55ADDA3Au, 0, 0}},
    {0x00006000u, {0x1B405555u, 0, 0, 0}, {0x55ADDA3Au, 0, 0, 0}},
};

// Section 12.21, the Cherryview DisplayPort table: [pre-emphasis][swing] de-emphasis / margin (0: not a valid combination).
struct ChvCell {
  uint8_t deemphasis, margin;
};
constexpr ChvCell kChvLevels[4][4] = {
    {{128, 52}, {128, 77}, {128, 102}, {128, 154}},
    {{85, 78}, {85, 116}, {85, 154}, {0, 0}},
    {{64, 104}, {64, 154}, {0, 0}, {0, 0}},
    {{43, 154}, {0, 0}, {0, 0}, {0, 0}},
};

}  // namespace

Optional<DpioPort> dpio_port(Platform platform, uint8_t port) {
  const bool vlv = platform == Platform::Valleyview, chv = platform == Platform::Cherryview;
  if (!vlv && !chv) [[unlikely]] return {};
  if (port == kPortB) return DpioPort{iosf::kDpio, 0, 0};
  if (port == kPortC) return DpioPort{iosf::kDpio, 0, 1};
  if (port == kPortD && chv) return DpioPort{iosf::kDpio2, 1, 0};
  return {};
}

// --- Valleyview

Optional<VlvSignalLevel> vlv_dp_signal_level(uint8_t swing, uint8_t pre_emphasis) {
  if (swing > 3 || pre_emphasis > 3 || swing + pre_emphasis > 3) [[unlikely]] return {};
  const VlvRow& row = kVlvLevels[pre_emphasis];
  return VlvSignalLevel{row.pcs_dw9, row.tx_dw4[swing], row.tx_dw2[swing], 0u};
}

DisplayStatus vlv_phy_pre_pll_enable(const DisplayIo& io, uint8_t port) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Valleyview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  Phy phy{*io.sideband(), p.unit};
  phy.write(sb::address(sb::kVlvPcsDw0Grp, p.channel), sb::kDpioPcsTxLane2Reset | sb::kDpioPcsTxLane1Reset);
  phy.write(sb::address(sb::kVlvPcsDw1Grp, p.channel), sb::kDpioPcsClkCriRxebEiosEn | sb::kDpioPcsClkCriRxdigfiltsgEn |
                                                         sb::kDpioPcsClkDatawidthMask.place(1) | sb::kDpioPcsClkSoftReset);
  phy.write(sb::address(sb::kVlvPcsDw12Grp, p.channel), 0x00750F00u);
  phy.write(sb::address(sb::kVlvTxDw11Grp, p.channel), 0x00001500u);
  phy.write(sb::address(sb::kVlvTxDw14Grp, p.channel), 0x40400000u);
  return phy.result();
}

DisplayStatus vlv_phy_pre_encoder_enable(const DisplayIo& io, uint8_t port, uint8_t pipe) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Valleyview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (pipe > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  Phy phy{*io.sideband(), p.unit};
  phy.write(sb::address(sb::kVlvPcsDw8Grp, p.channel),
            sb::kDpioPcsUsedclkchannelOvrride | (pipe == 1 ? sb::kDpioPcsUsedclkchannel : 0u) | 0xC4u);
  phy.write(sb::address(sb::kVlvPcsDw14Grp, p.channel), 0x00760018u);
  phy.write(sb::address(sb::kVlvPcsDw23Grp, p.channel), 0x00400888u);
  return phy.result();
}

DisplayStatus vlv_phy_post_disable(const DisplayIo& io, uint8_t port) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Valleyview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  Phy phy{*io.sideband(), p.unit};
  phy.write(sb::address(sb::kVlvPcsDw0Grp, p.channel), 0);
  phy.write(sb::address(sb::kVlvPcsDw1Grp, p.channel), 0x00E00060u);
  return phy.result();
}

DisplayStatus vlv_set_signal_level(const DisplayIo& io, uint8_t port, const VlvSignalLevel& level) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Valleyview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  Phy phy{*io.sideband(), p.unit};
  const uint32_t ch = p.channel;
  phy.write(sb::address(sb::kVlvTxDw5Grp, ch), 0);
  phy.write(sb::address(sb::kVlvTxDw4Grp, ch), level.tx_dw4);
  if (level.tx3_dw4 != 0) phy.write(sb::address(sb::kVlvTxDw4, ch, 3), level.tx3_dw4);
  phy.write(sb::address(sb::kVlvTxDw2Grp, ch), level.tx_dw2);
  phy.write(sb::address(sb::kVlvTxDw3Grp, ch), 0x0C782040u);
  phy.write(sb::address(sb::kVlvPcsDw11Grp, ch), 0x00030000u);
  phy.write(sb::address(sb::kVlvPcsDw9Grp, ch), level.pcs_dw9);
  phy.write(sb::address(sb::kVlvTxDw5Grp, ch), sb::kDpioTxOcalinitEn);
  return phy.result();
}

// --- Cherryview

Optional<ChvSignalLevel> chv_dp_signal_level(uint8_t swing, uint8_t pre_emphasis) {
  if (swing > 3 || pre_emphasis > 3 || swing + pre_emphasis > 3) [[unlikely]] return {};
  const ChvCell cell = kChvLevels[pre_emphasis][swing];
  // Only the top swing without pre-emphasis uses the unique transition scale (section 12.21).
  return ChvSignalLevel{cell.deemphasis, cell.margin, swing == 3 && pre_emphasis == 0};
}

DisplayStatus chv_data_lane_soft_reset(const DisplayIo& io, uint8_t port, uint32_t lanes, bool reset) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Cherryview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!valid_lanes(lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  Phy phy{*io.sideband(), p.unit};
  const uint32_t lane_resets = sb::kDpioPcsTxLane2Reset | sb::kDpioPcsTxLane1Reset;
  // Lanes 0/1 (PCS01) always, lanes 2/3 (PCS23) only when the link uses them.
  const bool both = lanes > 2;
  phy.update(sb::address(sb::kVlvPcs01Dw0, p.channel), reset ? lane_resets : 0u, reset ? 0u : lane_resets);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw0, p.channel), reset ? lane_resets : 0u, reset ? 0u : lane_resets);
  const uint32_t clear = reset ? sb::kDpioPcsClkSoftReset : 0u;
  const uint32_t set = sb::kChvPcsReqSoftresetEn | (reset ? 0u : sb::kDpioPcsClkSoftReset);
  phy.update(sb::address(sb::kVlvPcs01Dw1, p.channel), clear, set);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw1, p.channel), clear, set);
  return phy.result();
}

DisplayStatus chv_phy_pre_pll_enable(const DisplayIo& io, uint8_t port, uint8_t pipe, uint32_t lanes, ChvPhyControl& control,
                                     bool* cl2_taken) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Cherryview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (pipe > 2 || !valid_lanes(lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Common lane 2 (PHY 0, channel 1) must be forced on when pipe B drives channel 0, or the PLL cannot be reached.
  bool taken = false;
  if (p.phy == 0 && p.channel == 0 && pipe == kPipeB && (control.value() & override_enable_bit(0, 1)) == 0) {
    control.override_lanes(0, 1, override_mask(control.value(), 0, 1));
    control.write(io);
    taken = true;
  }
  if (cl2_taken) *cl2_taken = taken;
  // The lanes the link does not use are kept powered down.
  control.override_lanes(p.phy, p.channel, dpio_unused_lanes(lanes));
  control.write(io);
  if (const DisplayStatus s = chv_data_lane_soft_reset(io, port, lanes, true); s != DisplayStatus::Ok) [[unlikely]] return s;

  Phy phy{*io.sideband(), p.unit};
  // Left/right clock distribution: channel 0 takes the left buffer, channel 1 the right one.
  if (pipe != kPipeB) {
    const uint32_t mask = sb::kChvBufleftena1Mask.mask() | sb::kChvBufrightena1Mask.mask();
    phy.update(sb::address(sb::kChvCmnDw5Ch0), mask, p.channel == 0 ? sb::kChvBufleftena1Force : sb::kChvBufrightena1Force);
  } else {
    const uint32_t mask = sb::kChvBufleftena2Mask.mask() | sb::kChvBufrightena2Mask.mask();
    phy.update(sb::address(sb::kChvCmnDw1Ch1), mask, p.channel == 0 ? sb::kChvBufleftena2Force : sb::kChvBufrightena2Force);
  }
  // The clock channel the lanes use.
  const uint32_t used = pipe == kPipeB ? sb::kDpioPcsUsedclkchannel : 0u;
  const uint32_t used_clear = pipe == kPipeB ? 0u : sb::kDpioPcsUsedclkchannel;
  phy.update(sb::address(sb::kVlvPcs01Dw8, p.channel), used_clear, sb::kDpioPcsUsedclkchannelOvrride | used);
  if (lanes > 2) phy.update(sb::address(sb::kVlvPcs23Dw8, p.channel), used_clear, sb::kDpioPcsUsedclkchannelOvrride | used);
  phy.update(sb::address(sb::kChvCmnDw19, p.channel), pipe == kPipeB ? 0u : sb::kChvCmnUsedclkchannel,
             pipe == kPipeB ? sb::kChvCmnUsedclkchannel : 0u);
  return phy.result();
}

DisplayStatus chv_phy_post_pll_disable(const DisplayIo& io, uint8_t port, uint8_t pipe, ChvPhyControl& control, bool release_cl2) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Cherryview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (pipe > 2) [[unlikely]] return DisplayStatus::InvalidArgument;
  Phy phy{*io.sideband(), p.unit};
  if (pipe != kPipeB) {
    phy.update(sb::address(sb::kChvCmnDw5Ch0), sb::kChvBufleftena1Mask.mask() | sb::kChvBufrightena1Mask.mask(), 0);
  } else {
    phy.update(sb::address(sb::kChvCmnDw1Ch1), sb::kChvBufleftena2Mask.mask() | sb::kChvBufrightena2Mask.mask(), 0);
  }
  // The lane override goes back to the hardware (with an empty mask), and the common lane 2 override if this port took it; the
  // overrides are released even when the sideband failed, so no lane stays forced.
  control.override_lanes(p.phy, p.channel, 0);
  control.release_lanes(p.phy, p.channel);
  if (release_cl2) control.release_lanes(0, 1);
  control.write(io);
  return phy.result();
}

DisplayStatus chv_phy_pre_encoder_enable(const DisplayIo& io, uint8_t port, uint32_t lanes, uint32_t port_clock_khz) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Cherryview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!valid_lanes(lanes) || port_clock_khz == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  Phy phy{*io.sideband(), p.unit};
  const bool both = lanes > 2;
  // The hardware manages the TX FIFO reset source.
  phy.update(sb::address(sb::kVlvPcs01Dw11, p.channel), sb::kDpioLanedeskewStrapOvrd, 0);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw11, p.channel), sb::kDpioLanedeskewStrapOvrd, 0);
  // TX lane latency: UPAR on every lane except lane 1 of a link and the only lane of a 1-lane link.
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const bool upar = lanes != 1 && lane != 1;
    phy.write(sb::address(sb::kChvTxDw14, p.channel, lane), upar ? sb::kDpioUpar : 0u);
  }
  // Data lane stagger.
  const uint32_t stagger = chv_lane_stagger(port_clock_khz);
  phy.update(sb::address(sb::kVlvPcs01Dw11, p.channel), 0, sb::kDpioTx2StaggerMaskMask.place(0x1F));
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw11, p.channel), 0, sb::kDpioTx2StaggerMaskMask.place(0x1F));
  const uint32_t common = sb::kDpioLanestaggerStrapMask.place(stagger) | sb::kDpioLanestaggerStrapOvrd | sb::kDpioTx1StaggerMaskMask.place(0x1F);
  phy.write(sb::address(sb::kVlvPcs01Dw12, p.channel), common | sb::kDpioTx1StaggerMultMask.place(6) | sb::kDpioTx2StaggerMultMask.place(0));
  if (both) {
    phy.write(sb::address(sb::kVlvPcs23Dw12, p.channel), common | sb::kDpioTx1StaggerMultMask.place(7) | sb::kDpioTx2StaggerMultMask.place(5));
  }
  if (phy.status != SidebandStatus::Ok) [[unlikely]] return phy.result();
  return chv_data_lane_soft_reset(io, port, lanes, false);
}

DisplayStatus chv_set_signal_level(const DisplayIo& io, uint8_t port, uint32_t lanes, const ChvSignalLevel& level) {
  DpioPort p;
  if (const DisplayStatus s = resolve(io, Platform::Cherryview, port, &p); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!valid_lanes(lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  Phy phy{*io.sideband(), p.unit};
  const bool both = lanes > 2;
  const uint32_t calc = sb::kDpioPcsSwingCalcTx0Tx2 | sb::kDpioPcsSwingCalcTx1Tx3;
  const uint32_t deemp = sb::kDpioPcsTx1deempMask.mask() | sb::kDpioPcsTx2deempMask.mask();
  const uint32_t deemp_9p5 = sb::kDpioPcsTx1deemp9P5 | sb::kDpioPcsTx2deemp9P5;
  // Swing calculation off, its de-emphasis at the 9.5 dB default.
  phy.update(sb::address(sb::kVlvPcs01Dw10, p.channel), calc | deemp, deemp_9p5);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw10, p.channel), calc | deemp, deemp_9p5);
  // Margin field 000.
  const uint32_t margin = sb::kDpioPcsTx1marginMask.mask() | sb::kDpioPcsTx2marginMask.mask();
  const uint32_t margin_000 = sb::kDpioPcsTx1margin000 | sb::kDpioPcsTx2margin000;
  phy.update(sb::address(sb::kVlvPcs01Dw9, p.channel), margin, margin_000);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw9, p.channel), margin, margin_000);
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    phy.update(sb::address(sb::kChvTxDw4, p.channel, lane), sb::kDpioSwingDeemph9p5Mask.mask(), sb::kDpioSwingDeemph9p5Mask.place(level.deemphasis));
  }
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    phy.update(sb::address(sb::kChvTxDw2, p.channel, lane), sb::kDpioSwingMargin000Mask.mask() | sb::kDpioUniqTransScaleMask.mask(),
               sb::kDpioSwingMargin000Mask.place(level.margin) | sb::kDpioUniqTransScaleMask.place(kChvUniqueTransitionScale));
  }
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    phy.update(sb::address(sb::kChvTxDw3, p.channel, lane), level.unique_transition_scale ? 0u : sb::kDpioTxUniqTransScaleEn,
               level.unique_transition_scale ? sb::kDpioTxUniqTransScaleEn : 0u);
  }
  // Swing calculation on again.
  phy.update(sb::address(sb::kVlvPcs01Dw10, p.channel), 0, calc);
  if (both) phy.update(sb::address(sb::kVlvPcs23Dw10, p.channel), 0, calc);
  return phy.result();
}

// --- Both

DisplayStatus vlv_wait_lanes_ready(const DisplayIo& io, uint8_t port, uint8_t expected) {
  if (!is_vlv_or_chv(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!dpio_port(io.platform(), port)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t want = expected & 0xFu;
  bool ready = false;
  if (port == kPortD) {
    ready = io.wait(reg::kDpioPhyStatus, reg::kDpllPortdReadyMask.mask(), reg::kDpllPortdReadyMask.place(want), kDpioLaneReadyTimeoutUs, 1000);
  } else {
    const driver::RegisterField field = port == kPortB ? reg::kDpllPortbReadyMask : reg::kDpllPortcReadyMask;
    ready = io.wait(reg::kDpll, field.mask(), field.place(want), kDpioLaneReadyTimeoutUs, 1000, kPipeA);
  }
  return ready ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

}  // namespace hardware::intel_display_legacy
