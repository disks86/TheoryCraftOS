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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace d = dsi_reg::dsi;
namespace irq = dsi_reg::dsi_irq;

namespace {

inline constexpr uint32_t kDead = 0xffffffffu;
inline constexpr uint32_t kIrqStatusBits = irq::kCmdDmaDone | irq::kCmdMdpDone | irq::kVideoDone | irq::kBtaDone | irq::kError;
inline constexpr uint32_t kIrqEnableBits = irq::kMaskCmdDmaDone | irq::kMaskCmdMdpDone | irq::kMaskVideoDone | irq::kMaskBtaDone | irq::kMaskError;
inline constexpr uint32_t kClkCtrlAll = d::kClkCtrlAhbsHclkOn | d::kClkCtrlAhbmSclkOn | d::kClkCtrlPclkOn | d::kClkCtrlDsiclkOn |
                                        d::kClkCtrlByteclkOn | d::kClkCtrlEscclkOn | d::kClkCtrlForceOnDynAhbmHclk;
inline constexpr uint32_t kMdpFifoUnderflow = d::kFifoStatusCmdMdpFifoUnderflow | d::kFifoStatusVideoMdpFifoUnderflow;
inline constexpr uint32_t kFifoErrors =
    d::kFifoStatusDln3HsFifoUnderflow | d::kFifoStatusDln3HsFifoOverflow | d::kFifoStatusDln2HsFifoUnderflow | d::kFifoStatusDln2HsFifoOverflow |
    d::kFifoStatusDln1HsFifoUnderflow | d::kFifoStatusDln1HsFifoOverflow | d::kFifoStatusDln0HsFifoUnderflow | d::kFifoStatusDln0HsFifoOverflow |
    d::kFifoStatusDln0LpFifoOverflow | d::kFifoStatusCmdDmaFifoUnderflow | kMdpFifoUnderflow | d::kFifoStatusVideoMdpFifoOverflow;
inline constexpr uint32_t kPhyErrors = d::kDln0PhyErrDln0ErrContentionLp1 | d::kDln0PhyErrDln0ErrContentionLp0 | d::kDln0PhyErrDln0ErrControl |
                                       d::kDln0PhyErrDln0ErrSyncEsc | d::kDln0PhyErrDln0ErrEsc;
inline constexpr uint32_t kDcsLongWrite = 0x39;          // 12.4: the command-mode stream's data type
inline constexpr uint32_t kWriteMemoryStart = 0x2c, kWriteMemoryContinue = 0x3c;
inline constexpr uint32_t kLaneEnables[4] = {d::kCtrlLane0, d::kCtrlLane1, d::kCtrlLane2, d::kCtrlLane3};

constexpr bool fits16(uint64_t v) { return v <= 0xffff; }
constexpr uint32_t pair(uint32_t high, uint32_t low) { return high << 16 | low; }

// 0, 1 or 2 for 1, 2 or 4 packets per line (12.4 "packets per line >> 1"); 3 = not encodable.
constexpr uint32_t packets_code(uint32_t packets) { return packets == 1 ? 0u : packets == 2 ? 1u : packets == 4 ? 2u : 3u; }

constexpr bool valid_command_format(uint32_t format) {
  return format == 0 || format == 3 || format == 4 || (format >= 6 && format <= 9);   // dsi_cmd_dst_format
}

}  // namespace

DsiHostError compute_dsi_timing(const DsiTimingInput& in, DsiTimingRegisters* out) {
  *out = DsiTimingRegisters{};
  DsiMode m = in.mode;
  if (m.hdisplay == 0 || m.hdisplay > m.hsync_start || m.hsync_start > m.hsync_end || m.hsync_end > m.htotal) [[unlikely]] return DsiHostError::BadArgument;
  if (m.vdisplay == 0 || m.vdisplay > m.vsync_start || m.vsync_start > m.vsync_end || m.vsync_end > m.vtotal) [[unlikely]] return DsiHostError::BadArgument;
  if (in.virtual_channel > 3 || in.bpp == 0 || in.bpp > 48) [[unlikely]] return DsiHostError::BadArgument;
  if (in.bonded) {
    m.hdisplay /= 2, m.hsync_start /= 2, m.hsync_end /= 2, m.htotal /= 2;
    if (m.hdisplay == 0) [[unlikely]] return DsiHostError::BadArgument;
  }
  const uint32_t ha_start = m.htotal - m.hsync_start;
  const uint32_t va_start = m.vtotal - m.vsync_start;
  uint32_t hdisplay = m.hdisplay;
  uint32_t htotal = m.htotal;
  if (in.dsc) {
    if (in.slice_chunk_size == 0 || in.slices_per_line == 0 || in.slices_per_packet == 0) [[unlikely]] return DsiHostError::BadArgument;
    if (in.dsc_bpc != 8 && in.dsc_bpc != 10 && in.dsc_bpc != 12) [[unlikely]] return DsiHostError::BadArgument;
    // 12.4: the line takes bytes_per_line * 8 / bits_per_pclk pixel clocks; the porches and the pulse keep their length.
    const uint64_t bytes_per_line = uint64_t{in.slice_chunk_size} * in.slices_per_line;
    const uint32_t bits_per_pclk = in.widebus ? (in.video ? in.dsc_bpc * 3 : 48u) : 24u;
    const uint64_t dsc_hdisplay = (bytes_per_line * 8 + bits_per_pclk - 1) / bits_per_pclk;
    if (!fits16(dsc_hdisplay)) [[unlikely]] return DsiHostError::BadArgument;
    htotal = htotal - hdisplay + static_cast<uint32_t>(dsc_hdisplay);
    hdisplay = static_cast<uint32_t>(dsc_hdisplay);
  }
  const uint32_t ha_end = ha_start + hdisplay;
  const uint32_t va_end = va_start + m.vdisplay;
  const uint32_t hs_end = m.hsync_end - m.hsync_start;
  const uint32_t vs_end = m.vsync_end - m.vsync_start;
  if (!fits16(ha_end) || !fits16(va_end) || !fits16(htotal) || !fits16(m.vtotal)) [[unlikely]] return DsiHostError::BadArgument;
  out->video = in.video;
  out->line_bytes = static_cast<uint32_t>(uint64_t{m.hdisplay} * in.bpp / 8);
  if (in.video) {
    out->active_h = pair(ha_end, ha_start);
    out->active_v = pair(va_end, va_start);
    out->total = pair(m.vtotal - 1, htotal - 1);
    out->active_hsync = pair(hs_end, 0);
    out->active_vsync_hpos = 0;
    out->active_vsync_vpos = pair(vs_end, 0);
    return DsiHostError::None;
  }
  const uint64_t word_count = in.dsc ? uint64_t{in.slice_chunk_size} * in.slices_per_packet + 1 : uint64_t{hdisplay} * in.bpp / 8 + 1;
  if (!fits16(word_count)) [[unlikely]] return DsiHostError::BadArgument;
  out->stream0_ctrl = static_cast<uint32_t>(word_count) << d::kCmdMdpStream0CtrlWordCountShift |
                      uint32_t{in.virtual_channel} << d::kCmdMdpStream0CtrlVirtualChannelShift | kDcsLongWrite;
  out->stream0_total = pair(m.vdisplay, hdisplay);
  return DsiHostError::None;
}

DsiHostError compute_dsi_dsc_control(const DsiTimingInput& in, DsiDscControl* out) {
  *out = DsiDscControl{};
  if (!in.dsc || in.slice_chunk_size == 0 || in.slices_per_line == 0 || in.slices_per_packet == 0) [[unlikely]] return DsiHostError::BadArgument;
  if (in.slices_per_line % in.slices_per_packet != 0) [[unlikely]] return DsiHostError::BadArgument;
  const uint32_t code = packets_code(in.slices_per_line / in.slices_per_packet);
  if (code > 2) [[unlikely]] return DsiHostError::BadArgument;
  const uint64_t total_bytes = uint64_t{in.slice_chunk_size} * in.slices_per_line;
  const uint32_t eol = static_cast<uint32_t>(total_bytes % 3);
  const uint64_t packet_bytes = uint64_t{in.slice_chunk_size} * in.slices_per_packet;
  if (!fits16(packet_bytes) || !fits16(in.slice_chunk_size)) [[unlikely]] return DsiHostError::BadArgument;
  static_assert(d::kVideoCompressionModeCtrlPktPerLineShift == d::kCommandCompressionModeCtrlStream0PktPerLineShift &&
                d::kVideoCompressionModeCtrlEolByteNumShift == d::kCommandCompressionModeCtrlStream0EolByteNumShift &&
                d::kVideoCompressionModeCtrlEn == d::kCommandCompressionModeCtrlStream0En);
  const uint32_t common = code << d::kVideoCompressionModeCtrlPktPerLineShift | eol << d::kVideoCompressionModeCtrlEolByteNumShift |
                          d::kVideoCompressionModeCtrlEn;
  out->video_ctrl = static_cast<uint32_t>(packet_bytes) << d::kVideoCompressionModeCtrlWcShift |
                    uint32_t{dsi_type::kCompressedPixelStream} << d::kVideoCompressionModeCtrlDatatypeShift | common;
  out->command_ctrl = kDcsLongWrite << d::kCommandCompressionModeCtrlStream0DatatypeShift | common;
  out->command_ctrl2 = in.slice_chunk_size << d::kCommandCompressionModeCtrl2Stream0SliceWidthShift;
  return DsiHostError::None;
}

void DsiHost::phy_reset() {
  regs_.write32(r(d::kPhyReset), d::kPhyResetReset);
  io_store_barrier();
  time_.delay_us(1'000);
  regs_.write32(r(d::kPhyReset), 0);
  io_store_barrier();
  time_.delay_us(100);
}

void DsiHost::software_reset() {
  const uint32_t ctrl = regs_.read32(r(d::kCtrl));
  const bool enabled = ctrl != kDead && (ctrl & d::kCtrlEnable) != 0;
  if (enabled) {
    regs_.write32(r(d::kCtrl), ctrl & ~d::kCtrlEnable);
    io_store_barrier();
  }
  regs_.write32(r(d::kClkCtrl), kClkCtrlAll);   // the reset only takes with the clocks running
  io_store_barrier();
  regs_.write32(r(d::kReset), 1);
  time_.delay_us(kResetHoldUs);
  regs_.write32(r(d::kReset), 0);
  io_store_barrier();
  if (enabled) regs_.write32(r(d::kCtrl), ctrl);
}

DsiHostError DsiHost::set_timing(const DsiTimingInput& input) {
  if (input.dsc && version_.generation != DsiGeneration::SixG) [[unlikely]] return DsiHostError::Unsupported;
  if (input.widebus && !features_.widebus) [[unlikely]] return DsiHostError::Unsupported;
  DsiTimingRegisters t;
  DsiHostError error = compute_dsi_timing(input, &t);
  if (error != DsiHostError::None) [[unlikely]] return error;
  DsiDscControl dsc{};
  if (input.dsc) {
    error = compute_dsi_dsc_control(input, &dsc);
    if (error != DsiHostError::None) [[unlikely]] return error;
    if (input.video) {
      regs_.write32(r(d::kVideoCompressionModeCtrl), dsc.video_ctrl);
    } else {
      // Stream 1's halves stay as they are.
      (void)regs_.update32(r(d::kCommandCompressionModeCtrl), 0xffffu, dsc.command_ctrl);
      (void)regs_.update32(r(d::kCommandCompressionModeCtrl2), d::kCommandCompressionModeCtrl2Stream0SliceWidthMask, dsc.command_ctrl2);
    }
  }
  if (t.video) {
    regs_.write32(r(d::kActiveH), t.active_h);
    regs_.write32(r(d::kActiveV), t.active_v);
    regs_.write32(r(d::kTotal), t.total);
    regs_.write32(r(d::kActiveHsync), t.active_hsync);
    regs_.write32(r(d::kActiveVsyncHpos), t.active_vsync_hpos);
    regs_.write32(r(d::kActiveVsyncVpos), t.active_vsync_vpos);
  } else {
    regs_.write32(r(d::kCmdMdpStream0Ctrl), t.stream0_ctrl);
    regs_.write32(r(d::kCmdMdpStream0Total), t.stream0_total);
  }
  video_ = t.video;
  video_line_bytes_ = t.line_bytes;
  return DsiHostError::None;
}

DsiHostError DsiHost::enable_host(const DsiHostSettings& s) {
  const uint32_t max_lanes = s.cphy ? 3u : 4u;
  if (s.traffic_mode > 2 || s.virtual_channel > 3 || s.rgb_swap > 5 || s.lanes == 0 || s.lanes > max_lanes || s.lane_swap > 7) [[unlikely]]
    return DsiHostError::BadArgument;
  if (s.clk_pre > 63 || s.clk_post > 63) [[unlikely]] return DsiHostError::BadArgument;
  if (s.video ? s.dst_format > 4 : !valid_command_format(s.dst_format)) [[unlikely]] return DsiHostError::BadArgument;
  if (s.widebus && !features_.widebus) [[unlikely]] return DsiHostError::Unsupported;
  if ((s.dsc || s.cphy) && version_.generation != DsiGeneration::SixG) [[unlikely]] return DsiHostError::Unsupported;
  __atomic_store_n(&gone_, 0u, __ATOMIC_RELEASE);
  const uint32_t swap_flags_video = (s.r_sel ? d::kVidCfg1RSel : 0u) | (s.g_sel ? d::kVidCfg1GSel : 0u) | (s.b_sel ? d::kVidCfg1BSel : 0u);
  const uint32_t swap_flags_command = (s.r_sel ? d::kCmdCfg0RSel : 0u) | (s.g_sel ? d::kCmdCfg0GSel : 0u) | (s.b_sel ? d::kCmdCfg0BSel : 0u);

  // 1, 2: the engine of the mode.
  if (s.video) {
    uint32_t cfg0 = d::kVidCfg0BllpPowerStop | d::kVidCfg0EofBllpPowerStop;
    cfg0 |= s.pulse_mode_hsa_he ? d::kVidCfg0PulseModeHsaHe : 0u;
    cfg0 |= s.hfp_power_stop ? d::kVidCfg0HfpPowerStop : 0u;
    cfg0 |= s.hbp_power_stop ? d::kVidCfg0HbpPowerStop : 0u;
    cfg0 |= s.hsa_power_stop ? d::kVidCfg0HsaPowerStop : 0u;
    cfg0 |= uint32_t{s.traffic_mode} << d::kVidCfg0TrafficModeShift | uint32_t{s.dst_format} << d::kVidCfg0DstFormatShift |
            uint32_t{s.virtual_channel} << d::kVidCfg0VirtChannelShift;
    cfg0 |= s.dsc && features_.widebus ? d::kVidCfg0DatabusWiden : 0u;
    regs_.write32(r(d::kVidCfg0), cfg0);
    regs_.write32(r(d::kVidCfg1), uint32_t{s.rgb_swap} << d::kVidCfg1RgbSwapShift | swap_flags_video);
  } else {
    regs_.write32(r(d::kCmdCfg0), uint32_t{s.rgb_swap} << d::kCmdCfg0RgbSwapShift | swap_flags_command | uint32_t{s.dst_format} << d::kCmdCfg0DstFormatShift);
    regs_.write32(r(d::kCmdCfg1), kWriteMemoryStart << d::kCmdCfg1WrMemStartShift | kWriteMemoryContinue << d::kCmdCfg1WrMemContinueShift |
                                      d::kCmdCfg1InsertDcsCommand);
    if (features_.burst_mode) {
      const uint32_t bits = d::kCmdModeMdpCtrl2BurstMode | (s.widebus ? d::kCmdModeMdpCtrl2DatabusWiden : 0u);
      (void)regs_.update32(r(d::kCmdModeMdpCtrl2), d::kCmdModeMdpCtrl2BurstMode | d::kCmdModeMdpCtrl2DatabusWiden, bits);
    }
  }
  // 3: DCS commands from memory, in low power by default.
  regs_.write32(r(d::kCmdDmaCtrl), d::kCmdDmaCtrlFromFrameBuffer | d::kCmdDmaCtrlLowPower);
  // 4: the panel's tear signal, no MDP trigger, software DMA trigger, stream 0.
  uint32_t trigger = d::kTrigCtrlTe | dsi_reg::dsi_cmd_trigger::kTriggerNone << d::kTrigCtrlMdpTriggerShift |
                     dsi_reg::dsi_cmd_trigger::kTriggerSw << d::kTrigCtrlDmaTriggerShift;
  trigger |= features_.block_dma_within_frame ? d::kTrigCtrlBlockDmaWithinFrame : 0u;
  regs_.write32(r(d::kTrigCtrl), trigger);
  // 5: clock lane timing.
  regs_.write32(r(d::kClkoutTimingCtrl), uint32_t{s.clk_post} << d::kClkoutTimingCtrlTClkPostShift | uint32_t{s.clk_pre} << d::kClkoutTimingCtrlTClkPreShift);
  if (features_.clk_pre_extend && s.clk_pre_inc_by_2) regs_.write32(r(d::kTClkPreExtend), d::kTClkPreExtendIncBy2Byteclk);
  // 6: end-of-transmission packets.
  regs_.write32(r(d::kEotPacketCtrl), s.eot_forbidden ? 0u : d::kEotPacketCtrlTxEotAppend);
  // 7: the error interrupt.
  regs_.write32(r(d::kErrIntMask0), kErrorMask0);
  set_irq_enables(irq::kMaskError, 0);
  // 8: every clock on.
  regs_.write32(r(d::kClkCtrl), kClkCtrlAll);
  // 9: lanes and the host.
  uint32_t ctrl = d::kCtrlClkEn | d::kCtrlEnable;
  for (uint32_t lane = 0; lane < s.lanes; ++lane) ctrl |= kLaneEnables[lane];
  regs_.write32(r(d::kCtrl), ctrl);
  regs_.write32(r(d::kLaneSwapCtrl), uint32_t{s.lane_swap} << d::kLaneSwapCtrlDlnSwapSelShift);
  if (s.continuous_clock) {
    const uint32_t clear = s.phy_clear_hs_req_sel ? d::kLaneCtrlHsReqSelPhy : 0u;
    (void)regs_.update32(r(d::kLaneCtrl), d::kLaneCtrlClklnHsForceRequest | clear, d::kLaneCtrlClklnHsForceRequest);
  }
  // 10: C-PHY.
  if (s.cphy) regs_.write32(r(d::kCphyModeCtrl), 1);
  io_store_barrier();
  video_ = s.video;
  mode_on_ = false;
  return DsiHostError::None;
}

void DsiHost::set_operating_mode(bool on) {
  const uint32_t bit = video_ ? d::kCtrlVidModeEn : d::kCtrlCmdModeEn;
  if (!video_) {
    if (on) set_irq_enables(irq::kMaskCmdMdpDone, 0);
    else set_irq_enables(0, irq::kMaskCmdMdpDone);
  }
  (void)regs_.update32(r(d::kCtrl), bit, on ? bit : 0u);
  io_store_barrier();
  mode_on_ = on;
}

void DsiHost::power_off() {
  regs_.write32(r(d::kCtrl), 0);
  __atomic_store_n(&irq_enables_, 0u, __ATOMIC_RELEASE);
  regs_.write32(r(d::kIntrCtrl), 0);   // enables off; the status bits are not acknowledged by zeros
  io_store_barrier();
  mode_on_ = false;
}

void DsiHost::set_irq_enables(uint32_t set, uint32_t clear) {
  uint32_t enables = __atomic_load_n(&irq_enables_, __ATOMIC_ACQUIRE);
  uint32_t wanted;
  do {
    wanted = ((enables & ~clear) | set) & kIrqEnableBits;
  } while (!__atomic_compare_exchange_n(&irq_enables_, &enables, wanted, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
  // Zeros in the status bits acknowledge nothing. The interrupt routine writes back the same enables it loads from irq_enables_; if it
  // wrote an older value between our store and our write, the read-back shows it and the write is repeated.
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    regs_.write32(r(d::kIntrCtrl), __atomic_load_n(&irq_enables_, __ATOMIC_ACQUIRE));
    const uint32_t now = regs_.read32(r(d::kIntrCtrl));
    if (now == kDead || (now & kIrqEnableBits) == __atomic_load_n(&irq_enables_, __ATOMIC_ACQUIRE)) break;
  }
}

uint32_t DsiHost::handle_interrupt() {
  const uint32_t value = regs_.read32(r(d::kIntrCtrl));
  if (value == kDead) [[unlikely]] {
    __atomic_store_n(&gone_, 1u, __ATOMIC_RELEASE);
    return 0;
  }
  const uint32_t status = value & kIrqStatusBits;
  if (status == 0) return 0;
  regs_.write32(r(d::kIntrCtrl), status | __atomic_load_n(&irq_enables_, __ATOMIC_ACQUIRE));   // acknowledge, enables unchanged
  if (status & irq::kCmdDmaDone) __atomic_fetch_add(&dma_done_, 1u, __ATOMIC_RELEASE);
  if (status & irq::kCmdMdpDone) __atomic_fetch_add(&mdp_done_, 1u, __ATOMIC_RELEASE);
  if (status & irq::kVideoDone) __atomic_fetch_add(&video_done_, 1u, __ATOMIC_RELEASE);
  if (status & irq::kBtaDone) __atomic_fetch_add(&bta_done_, 1u, __ATOMIC_RELEASE);
  if (status & irq::kError) {
    uint32_t seen = 0;
    const uint32_t ack = regs_.read32(r(d::kAckErrStatus));
    if (ack != 0 && ack != kDead) {
      regs_.write32(r(d::kAckErrStatus), ack);
      regs_.write32(r(d::kAckErrStatus), 0);
      seen |= dsi_error::kAck;
    }
    const uint32_t timeout = regs_.read32(r(d::kTimeoutStatus));
    if (timeout != 0 && timeout != kDead) {
      regs_.write32(r(d::kTimeoutStatus), timeout);
      seen |= dsi_error::kTimeout;
    }
    const uint32_t clk = regs_.read32(r(d::kClkStatus));
    if (clk != kDead && (clk & d::kClkStatusPllUnlocked) != 0) {
      regs_.write32(r(d::kClkStatus), d::kClkStatusPllUnlocked);
      seen |= dsi_error::kPllUnlocked;
    }
    const uint32_t fifo = regs_.read32(r(d::kFifoStatus));
    if (fifo != kDead && (fifo & kFifoErrors) != 0) {
      regs_.write32(r(d::kFifoStatus), fifo & kFifoErrors);
      seen |= dsi_error::kFifo;
      if (fifo & kMdpFifoUnderflow) {
        seen |= dsi_error::kMdpFifoUnderflow;
        __atomic_store_n(&reset_needed_, 1u, __ATOMIC_RELEASE);   // the host software reset runs in recover()
      }
    }
    const uint32_t status0 = regs_.read32(r(d::kStatus0));
    if (status0 != kDead && (status0 & d::kStatus0InterleaveOpContention) != 0) {
      regs_.write32(r(d::kStatus0), d::kStatus0InterleaveOpContention);
      seen |= dsi_error::kInterleaveContention;
    }
    const uint32_t phy = regs_.read32(r(d::kDln0PhyErr));
    if (phy != kDead && (phy & kPhyErrors) != 0) {
      regs_.write32(r(d::kDln0PhyErr), phy & kPhyErrors);
      seen |= dsi_error::kPhy;
    }
    io_store_barrier();
    __atomic_fetch_or(&errors_, seen, __ATOMIC_RELEASE);
  }
  return status;
}

bool DsiHost::recover() {
  if (__atomic_exchange_n(&reset_needed_, 0u, __ATOMIC_ACQ_REL) == 0) return false;
  software_reset();
  return true;
}

DsiHostError DsiHost::wait_for(const uint32_t* counter, uint32_t seen, uint32_t timeout_us) {
  const uint64_t begin = time_.now_us();
  for (;;) {
    if (!delivered_) (void)handle_interrupt();
    if (__atomic_load_n(counter, __ATOMIC_ACQUIRE) != seen) return DsiHostError::None;
    if (__atomic_load_n(&gone_, __ATOMIC_ACQUIRE) != 0) [[unlikely]] return DsiHostError::DeviceGone;
    if (time_.now_us() - begin >= timeout_us) [[unlikely]] return DsiHostError::Timeout;
    time_.delay_us(kPollUs);
  }
}

DsiHostError DsiHost::send(ArrayView<const DsiPacket> packets, bool low_power) {
  if (dma_ == nullptr || !dma_->valid() || dma_address_ > 0xffffffffu || (dma_address_ & 3) != 0 ||
      dma_->size() > uint64_t{0x100000000} - dma_address_) [[unlikely]]
    return DsiHostError::NoBuffer;
  // 13.1 step 2: while video runs, no packet may be longer than a line, and the DMA waits for the end of the active video.
  const bool video_running = video_ && mode_on_;
  if (video_running) {
    for (const DsiPacket& packet : packets)
      if (dsi_packet_bytes(packet) > video_line_bytes_) [[unlikely]] return DsiHostError::TooLong;
  }
  uint32_t length = 0;
  const DsiPacketError built = build_dsi_batch(packets, false, dma_->view(), &length);
  if (built == DsiPacketError::NoSpace) [[unlikely]] return DsiHostError::TooLong;
  if (built != DsiPacketError::None) [[unlikely]] return DsiHostError::BadArgument;
  dma_->clean();

  // Step 1: command mode for the transfer, HS unless low power was asked for.
  const uint32_t ctrl = regs_.read32(r(d::kCtrl));
  if (ctrl == kDead) [[unlikely]] return DsiHostError::DeviceGone;
  const uint32_t wanted = ctrl | d::kCtrlCmdModeEn | d::kCtrlEnable;
  if (wanted != ctrl) regs_.write32(r(d::kCtrl), wanted);
  (void)regs_.update32(r(d::kCmdDmaCtrl), d::kCmdDmaCtrlLowPower, low_power ? d::kCmdDmaCtrlLowPower : 0u);

  DsiHostError result = DsiHostError::None;
  if (video_running) {
    set_irq_enables(irq::kMaskVideoDone, 0);
    const uint32_t seen = video_done_count();
    result = wait_for(&video_done_, seen, kVideoDoneTimeoutUs);
    set_irq_enables(0, irq::kMaskVideoDone);
  }
  if (result == DsiHostError::None) {
    // Step 3, 4.
    regs_.write32(r(d::kDmaBase), static_cast<uint32_t>(dma_address_));
    regs_.write32(r(d::kDmaLen), length);
    io_store_barrier();
    set_irq_enables(irq::kMaskCmdDmaDone, 0);
    const uint32_t seen = dma_done_count();
    regs_.write32(r(d::kTrigDma), 1);
    io_store_barrier();
    result = wait_for(&dma_done_, seen, kDmaDoneTimeoutUs);
    set_irq_enables(0, irq::kMaskCmdDmaDone);
  }
  if (wanted != ctrl) regs_.write32(r(d::kCtrl), ctrl);
  return result;
}

DsiHostError DsiHost::transfer(ArrayView<const DsiPacket> packets, bool low_power) { return send(packets, low_power); }

DsiHostError DsiHost::read_pass(uint8_t channel, uint8_t type, ConstByteView parameters, bool low_power, uint32_t max_return,
                                uint8_t (&window)[16], uint32_t* count) {
  const uint8_t size[2] = {static_cast<uint8_t>(max_return), static_cast<uint8_t>(max_return >> 8)};
  const DsiPacket set_size{channel, dsi_type::kSetMaxReturnPacketSize, ConstByteView(size)};
  DsiHostError error = send(ArrayView<const DsiPacket>(&set_size, 1), low_power);
  if (error != DsiHostError::None) [[unlikely]] return error;
  if (features_.rdbk_clear) {
    regs_.write32(r(d::kRdbkDataCtrl), d::kRdbkDataCtrlClr);
    io_store_barrier();
    regs_.write32(r(d::kRdbkDataCtrl), 0);
    io_store_barrier();
  }
  const DsiPacket request{channel, type, parameters};
  error = send(ArrayView<const DsiPacket>(&request, 1), low_power);
  if (error != DsiHostError::None) [[unlikely]] return error;
  uint32_t rdbk[4];
  for (uint32_t i = 0; i < 4; ++i) rdbk[i] = regs_.read32(r(d::kRdbkData + d::kRdbkStride * i));
  *count = 0;
  if (features_.rdbk_clear) {
    const uint32_t control = regs_.read32(r(d::kRdbkDataCtrl));
    if (control == kDead) [[unlikely]] return DsiHostError::DeviceGone;
    *count = (control & d::kRdbkDataCtrlCountMask) >> d::kRdbkDataCtrlCountShift;
  }
  dsi_read_window(rdbk, window);
  return DsiHostError::None;
}

DsiHostError DsiHost::read(uint8_t channel, uint8_t type, ConstByteView parameters, bool low_power, ByteView rx, uint32_t* received) {
  *received = 0;
  last_error_report_ = 0;
  if (rx.empty() || rx.size() > 0xffff || !dsi_type_is_read(type) || parameters.size() > 2 || channel > 3) [[unlikely]]
    return DsiHostError::BadArgument;
  DsiReadAssembler assembler(rx);
  // Each pass stores at least one byte or shrinks its step once; more passes than bytes plus a few retries cannot be right.
  const uint64_t pass_limit = rx.size() + 4;
  for (uint64_t pass = 0; !assembler.done(); ++pass) {
    if (pass >= pass_limit) [[unlikely]] return DsiHostError::BadResponse;
    const uint32_t max_return = assembler.next_max_return();
    uint8_t window[16];
    uint32_t count = 0;
    const DsiHostError error = read_pass(channel, type, parameters, low_power, max_return, window, &count);
    if (error != DsiHostError::None) [[unlikely]] return error;
    const DsiReadError taken = assembler.take(window, count);
    last_error_report_ = assembler.error_report();
    if (taken == DsiReadError::AckError) [[unlikely]] return DsiHostError::AckError;
    if (taken != DsiReadError::None) [[unlikely]] return DsiHostError::BadResponse;
  }
  *received = assembler.received();
  return DsiHostError::None;
}

}  // namespace hardware::qcom_display
