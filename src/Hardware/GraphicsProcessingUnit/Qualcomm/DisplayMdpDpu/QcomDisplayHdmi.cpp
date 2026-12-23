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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {
namespace {

namespace r = hdmi_reg::hdmi;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;

static_assert(r::kTotal == 0x2c0 && r::kActiveHsync == 0x2b4 && r::kFrameCtrl == 0x2c8 && r::kAviInfo == 0x6c);
static_assert(r::kAcrCount == 3 && r::kAcrStride == 8 && r::kAcr0 == 0xc4 && r::kAcr1 == 0xc8);

constexpr uint32_t kField13 = 0x1fff, kField12 = 0xfff;
constexpr uint32_t kAviBytes = 17, kAviDataStart = 3;
constexpr uint8_t kAudioType = 0x84, kAudioVersion = 1, kAudioLength = 10;
constexpr uint32_t kAudioInfoBits = r::kInfoframeCtrl0AudioInfoSend | r::kInfoframeCtrl0AudioInfoCont | r::kInfoframeCtrl0AudioInfoSource |
                                    r::kInfoframeCtrl0AudioInfoUpdate;
constexpr uint32_t kAviBits = r::kInfoframeCtrl0AviSend | r::kInfoframeCtrl0AviCont;

bool checksum_ok(ArrayView<const uint8_t> frame) {
  uint32_t sum = 0;
  for (uint8_t b : frame) sum += b;
  return (sum & 0xff) == 0;
}

}  // namespace

bool hdmi_timing_registers(const HdmiTiming& t, HdmiTimingRegisters* out) {
  if (out == nullptr || t.hdisplay == 0 || t.vdisplay == 0) [[unlikely]] return false;
  if (t.hsync_start < t.hdisplay || t.hsync_end < t.hsync_start || t.htotal <= t.hsync_end) [[unlikely]] return false;
  if (t.vsync_start < t.vdisplay || t.vsync_end < t.vsync_start || t.vtotal <= t.vsync_end) [[unlikely]] return false;
  if (t.htotal - 1 > kField13 || t.vtotal - 1 > kField13) [[unlikely]] return false;
  const uint32_t hstart = t.htotal - t.hsync_start, hend = hstart + t.hdisplay;
  const uint32_t vstart = t.vtotal - t.vsync_start - 1, vend = vstart + t.vdisplay;
  if (hstart > kField13 || hend > kField12 || vend + uint32_t{t.interlaced} > kField13) [[unlikely]] return false;
  HdmiTimingRegisters regs{};
  regs.total = (t.vtotal - 1) << r::kTotalVTotalShift | (t.htotal - 1);
  regs.active_h = hend << r::kActiveHsyncEndShift | hstart;
  regs.active_v = vend << r::kActiveVsyncEndShift | vstart;
  if (t.interlaced) {
    regs.vsync_total_f2 = t.vtotal;
    regs.active_v_f2 = (vend + 1) << r::kVsyncActiveF2EndShift | (vstart + 1);
  }
  regs.frame_ctrl = (t.hsync_low ? r::kFrameCtrlHsyncLow : 0) | (t.vsync_low ? r::kFrameCtrlVsyncLow : 0) |
                    (t.interlaced ? r::kFrameCtrlInterlacedEn : 0);
  *out = regs;
  return true;
}

bool build_hdmi_audio_infoframe(const HdmiAudioInfo& info, ByteView out) {
  if (out.size() < kHdmiAudioInfoframeBytes || info.channels == 0 || info.channels > 8 || info.level_shift_db > 15) [[unlikely]] return false;
  uint8_t f[kHdmiAudioInfoframeBytes] = {};
  f[0] = kAudioType;
  f[1] = kAudioVersion;
  f[2] = kAudioLength;
  f[4] = static_cast<uint8_t>(info.channels - 1);
  f[7] = info.speaker_allocation;
  f[8] = static_cast<uint8_t>(info.level_shift_db << 3 | (info.downmix_inhibit ? 0x80 : 0));
  uint32_t sum = 0;
  for (uint8_t b : f) sum += b;
  f[3] = static_cast<uint8_t>(0x100 - (sum & 0xff));
  for (uint32_t i = 0; i < kHdmiAudioInfoframeBytes; ++i) out[i] = f[i];
  return true;
}

HdmiError HdmiTx::set_timing(const HdmiTiming& timing) {
  HdmiTimingRegisters t{};
  if (!hdmi_timing_registers(timing, &t)) [[unlikely]] return HdmiError::BadArgument;
  regs_.write32(r::kTotal, t.total);
  regs_.write32(r::kActiveHsync, t.active_h);
  regs_.write32(r::kActiveVsync, t.active_v);
  regs_.write32(r::kVsyncTotalF2, t.vsync_total_f2);
  regs_.write32(r::kVsyncActiveF2, t.active_v_f2);
  regs_.write32(r::kFrameCtrl, t.frame_ctrl);
  return HdmiError::None;
}

void HdmiTx::clear_avi_infoframe() {
  rmw(r::kInfoframeCtrl0, kAviBits, 0);
  rmw(r::kInfoframeCtrl1, r::kInfoframeCtrl1AviInfoLineMask, 0);
}

HdmiError HdmiTx::write_avi_infoframe(ArrayView<const uint8_t> frame) {
  if (frame.size() != kAviBytes || frame[0] != Hdmi::kAviType || frame[2] != Hdmi::kAviLength || !checksum_ok(frame)) [[unlikely]]
    return HdmiError::BadArgument;
  clear_avi_infoframe();
  // The checksum and the 13 data bytes, four per word from AVI_INFO0, and the version in AVI_INFO3 [31:24].
  uint32_t words[kAviInfoWords] = {};
  for (uint32_t i = kAviDataStart; i < kAviBytes; ++i) {
    const uint32_t k = i - kAviDataStart;
    words[k / 4] |= uint32_t{frame[i]} << (8 * (k % 4));
  }
  words[3] |= uint32_t{frame[1]} << 24;
  for (uint32_t i = 0; i < kAviInfoWords; ++i) regs_.write32(r::kAviInfo + kAviInfoStride * i, words[i]);
  rmw(r::kInfoframeCtrl0, kAviBits, kAviBits);
  rmw(r::kInfoframeCtrl1, r::kInfoframeCtrl1AviInfoLineMask, kAviLine << r::kInfoframeCtrl1AviInfoLineShift);
  return HdmiError::None;
}

HdmiError HdmiTx::write_avi_for_mode(const HdmiMode& mode) {
  uint8_t frame[Hdmi::kAviBytes] = {};
  Hdmi::avi_infoframe(mode, ByteView(frame, Hdmi::kAviBytes));
  return write_avi_infoframe(ArrayView<const uint8_t>(frame, Hdmi::kAviBytes));
}

void HdmiTx::clear_audio_infoframe() {
  rmw(r::kInfoframeCtrl0, kAudioInfoBits, 0);
  rmw(r::kInfoframeCtrl1, r::kInfoframeCtrl1AudioInfoLineMask, 0);
}

HdmiError HdmiTx::write_audio_infoframe(ArrayView<const uint8_t> frame) {
  if (frame.size() != kHdmiAudioInfoframeBytes || frame[0] != kAudioType || frame[2] != kAudioLength || !checksum_ok(frame)) [[unlikely]]
    return HdmiError::BadArgument;
  clear_audio_infoframe();
  regs_.write32(r::kAudioInfo0, uint32_t{frame[3]} | uint32_t{frame[4]} << 8 | uint32_t{frame[5]} << 16 | uint32_t{frame[6]} << 24);
  regs_.write32(r::kAudioInfo1, uint32_t{frame[7]} | uint32_t{frame[8]} << 8 | uint32_t{frame[9]} << 16 | uint32_t{frame[10]} << 24);
  rmw(r::kInfoframeCtrl0, kAudioInfoBits, kAudioInfoBits);
  return HdmiError::None;
}

HdmiError HdmiTx::power_on(uint32_t tmds_khz) {
  if (tmds_khz == 0) [[unlikely]] return HdmiError::BadArgument;
  if (powered_) return HdmiError::None;
  if (device_.reference(PlatformReferenceKind::Clock, kTmdsClock) != nullptr) {
    const ResourceStatus rate = resources_.clock_set_rate(device_, kTmdsClock, uint64_t{tmds_khz} * 1000);
    if (rate != ResourceStatus::Ok && rate != ResourceStatus::Unsupported) [[unlikely]] return HdmiError::Resource;
    if (resources_.clock_enable(device_, kTmdsClock) != ResourceStatus::Ok) [[unlikely]] return HdmiError::Resource;
    extp_on_ = true;
  }
  powered_ = true;
  return HdmiError::None;
}

void HdmiTx::set_mode(bool on, bool hdmi_sink) {
  if (!on) {
    regs_.write32(r::kCtrl, r::kCtrlHdmi);
    return;
  }
  // A DVI sink: the HDMI bit is set with ENABLE once, then dropped (every HDMI TX revision).
  regs_.write32(r::kCtrl, r::kCtrlEnable | r::kCtrlHdmi);
  if (!hdmi_sink) regs_.write32(r::kCtrl, r::kCtrlEnable);
}

void HdmiTx::power_off() {
  set_mode(false, true);
  io_store_barrier();
  time_.delay_us(kPowerOffWaitUs);
  if (extp_on_) {
    (void)resources_.clock_disable(device_, kTmdsClock);   // nothing to undo if the provider refuses
    extp_on_ = false;
  }
  powered_ = false;
}

bool hdmi_acr_values(uint32_t rate_hz, uint32_t tmds_khz, HdmiAcr* out) {
  if (out == nullptr || tmds_khz == 0) [[unlikely]] return false;
  HdmiAcr a{};
  uint32_t base = 0;
  switch (rate_hz) {
    case 32'000: base = 32'000; a.multiplier = 1; break;
    case 44'100: base = 44'100; a.multiplier = 1; break;
    case 48'000: base = 48'000; a.multiplier = 1; break;
    case 88'200: base = 44'100; a.multiplier = 2; break;
    case 96'000: base = 48'000; a.multiplier = 2; break;
    case 176'400: base = 44'100; a.multiplier = 4; break;
    case 192'000: base = 48'000; a.multiplier = 4; break;
    default: return false;
  }
  const Hdmi::Acr row = Hdmi::acr(tmds_khz);
  if (base == 32'000) {
    a.select = 1, a.n = row.n_32khz, a.cts = row.cts_32khz;
  } else if (base == 44'100) {
    a.select = 2, a.n = row.n_44_1khz, a.cts = row.cts_44_1khz;
  } else {
    a.select = 3, a.n = row.n_48khz, a.cts = row.cts_48khz;
  }
  if (a.n == 0 || a.cts == 0 || a.cts > 0xfffff || a.n > 0xfffff) [[unlikely]] return false;
  *out = a;
  return true;
}

HdmiError HdmiAudio::enable(uint32_t rate_hz, uint32_t channels, uint32_t tmds_khz, bool hdmi_sink) {
  HdmiAcr acr{};
  if (!hdmi_sink || channels == 0 || channels > 8 || !hdmi_acr_values(rate_hz, tmds_khz, &acr)) [[unlikely]] return HdmiError::BadArgument;
  uint32_t acr_ctrl = regs_.read32(r::kAcrPktCtrl) & ~(r::kAcrPktCtrlSelectMask | r::kAcrPktCtrlNMultiplierMask);
  uint32_t vbi = regs_.read32(r::kVbiPktCtrl);
  uint32_t pkt1 = regs_.read32(r::kAudioPktCtrl1);
  uint32_t cfg = regs_.read32(r::kAudioCfg);
  acr_ctrl |= r::kAcrPktCtrlSource | r::kAcrPktCtrlAudioPriority | acr.multiplier << r::kAcrPktCtrlNMultiplierShift |
              acr.select << r::kAcrPktCtrlSelectShift;
  const uint32_t row = (acr.select - 1) * r::kAcrStride;
  regs_.write32(r::kAcr0 + row, acr.cts << r::kAcr0CtsShift);
  regs_.write32(r::kAcr1 + row, acr.n);
  regs_.write32(r::kAudioPktCtrl2, (channels != 2 ? r::kAudioPktCtrl2Layout : 0) | r::kAudioPktCtrl2Override);
  acr_ctrl |= r::kAcrPktCtrlCont | r::kAcrPktCtrlSend;
  regs_.write32(r::kGc, 0);
  vbi |= r::kVbiPktCtrlGcEnable | r::kVbiPktCtrlGcEveryFrame;
  pkt1 |= r::kAudioPktCtrl1AudioSampleSend;
  cfg = (cfg & ~r::kAudioCfgFifoWatermarkMask) | kFifoWatermark << r::kAudioCfgFifoWatermarkShift | r::kAudioCfgEngineEnable;
  regs_.write32(r::kAcrPktCtrl, acr_ctrl);
  regs_.write32(r::kVbiPktCtrl, vbi);
  regs_.write32(r::kAudioPktCtrl1, pkt1);
  regs_.write32(r::kAudInt, r::kAudIntAudFifoUrunInt | r::kAudIntAudSamDropInt);
  regs_.write32(r::kAudioCfg, cfg);
  acr_ = acr;
  enabled_ = true;
  return HdmiError::None;
}

void HdmiAudio::disable() {
  const uint32_t acr_ctrl = regs_.read32(r::kAcrPktCtrl) & ~(r::kAcrPktCtrlSelectMask | r::kAcrPktCtrlCont | r::kAcrPktCtrlSend);
  const uint32_t vbi = regs_.read32(r::kVbiPktCtrl) & ~(r::kVbiPktCtrlGcEnable | r::kVbiPktCtrlGcEveryFrame);
  const uint32_t pkt1 = regs_.read32(r::kAudioPktCtrl1) & ~r::kAudioPktCtrl1AudioSampleSend;
  const uint32_t cfg = regs_.read32(r::kAudioCfg) & ~r::kAudioCfgEngineEnable;
  regs_.write32(r::kAcrPktCtrl, acr_ctrl);
  regs_.write32(r::kVbiPktCtrl, vbi);
  regs_.write32(r::kAudioPktCtrl1, pkt1);
  regs_.write32(r::kAudInt, 0);
  regs_.write32(r::kAudioCfg, cfg);
  enabled_ = false;
}

}  // namespace hardware::qcom_display
