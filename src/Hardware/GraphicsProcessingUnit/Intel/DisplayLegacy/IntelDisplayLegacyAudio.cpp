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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAudioTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kPixelClockIndexShift = 16;
constexpr uint32_t kPixelClockIndexMask = 0xFu << kPixelClockIndexShift;   // AUD_CONFIG 19:16
constexpr uint32_t kNFields = reg::kAudConfigUpperNMask.mask() | reg::kAudConfigLowerNMask.mask();
constexpr uint32_t kMaxPixelClockForIndexKhz = 148500;
constexpr uint32_t kMaxN = (1u << 20) - 1;
constexpr uint8_t kAudioTranscoders = 3;
constexpr uint8_t kAudioPorts = 3;          // B, C, D

// HSW_AUD_PIN_ELD_CP_VLD bits of transcoder t, AUD_CNTL_ST2 bits of port p (1 = B).
constexpr uint32_t hsw_eld_valid(uint8_t t) { return 1u << (4 * t); }
constexpr uint32_t hsw_output_enable(uint8_t t) { return 1u << (4 * t + 2); }
constexpr uint32_t ibx_eld_valid(uint8_t port) { return 1u << (4 * (port - 1)); }

// ELD dword `index`, little-endian (ELD byte 0 in bits 7:0), zero past the end.
uint32_t eld_dword(ConstByteView eld, uint32_t index) {
  uint32_t value = 0;
  for (uint32_t b = 0; b < 4; ++b) {
    uint8_t byte = 0;
    if (eld.try_get(uint64_t{index} * 4 + b, &byte)) value |= uint32_t{byte} << (8 * b);
  }
  return value;
}

uint32_t eld_dwords(ConstByteView eld) { return static_cast<uint32_t>((eld.size() + 3) / 4); }

bool port_has_audio(const Chip& chip, uint8_t port) {
  static constexpr uint32_t kPortOutputs[kAudioPorts] = {kOutputDpB | kOutputHdmiB, kOutputDpC | kOutputHdmiC, kOutputDpD | kOutputHdmiD};
  if (port < 1 || port > kAudioPorts) [[unlikely]] return false;
  return (capabilities(chip).outputs & kPortOutputs[port - 1]) != 0;
}

}  // namespace

AudioLayout audio_layout(const Chip& chip) {
  switch (chip.platform) {
    case Platform::G45:
    case Platform::GM45: return AudioLayout::G4x;
    case Platform::Ironlake: return chip.pch == Pch::IbexPeak ? AudioLayout::Ibx : AudioLayout::None;
    case Platform::SandyBridge:
    case Platform::IvyBridge: return chip.pch == Pch::CougarPoint ? AudioLayout::Cpt : AudioLayout::None;
    case Platform::Valleyview:
    case Platform::Cherryview: return AudioLayout::Vlv;
    case Platform::Haswell:
    case Platform::Broadwell: return AudioLayout::Hsw;
    default: return AudioLayout::None;
  }
}

uint8_t audio_pixel_clock_index(uint32_t pixel_clock_khz) {
  if (pixel_clock_khz > kMaxPixelClockForIndexKhz) return audio::kDefaultPixelClockIndex;
  for (const audio::PixelClockIndex& entry : audio::kPixelClocks) {
    if (entry.khz == pixel_clock_khz) return entry.index;
  }
  return audio::kDefaultPixelClockIndex;
}

Optional<uint32_t> audio_hdmi_n(uint32_t tmds_khz, uint32_t bpp, uint32_t sample_rate_hz) {
  for (const audio::HdmiN& entry : audio::kHdmiN) {
    if (entry.bpp == bpp && entry.tmds_khz == tmds_khz && entry.sample_rate_hz == sample_rate_hz) return entry.n;
  }
  return {};
}

uint32_t audio_config_enable_value(uint32_t current, AudioSink sink, uint8_t pixel_clock_index, const Optional<uint32_t>& n) {
  if (sink == AudioSink::DisplayPort) {
    return (current & ~(reg::kAudConfigNValueIndex | kPixelClockIndexMask | kNFields | reg::kAudConfigNProgEnable)) | reg::kAudConfigNValueIndex;
  }
  uint32_t value = current & ~(reg::kAudConfigNValueIndex | kPixelClockIndexMask | reg::kAudConfigNProgEnable);
  value |= (uint32_t{pixel_clock_index} << kPixelClockIndexShift) & kPixelClockIndexMask;
  if (n.has_value()) {
    const uint32_t nv = n.value() & kMaxN;
    value = (value & ~kNFields) | reg::kAudConfigUpperNMask.place(nv >> 12) | reg::kAudConfigLowerNMask.place(nv & 0xFFFu) |
            reg::kAudConfigNProgEnable;
  }
  return value;
}

uint32_t audio_config_disable_value(uint32_t current, AudioSink sink) {
  uint32_t value = (current & ~(reg::kAudConfigNValueIndex | kNFields)) | reg::kAudConfigNProgEnable;
  return value | (sink == AudioSink::DisplayPort ? reg::kAudConfigNValueIndex : 0u);
}

const reg::Reg& IntelDisplayLegacyAudio::aud_cfg() const {
  switch (layout_) {
    case AudioLayout::Ibx: return reg::kIbxAudCfg;
    case AudioLayout::Cpt: return reg::kCptAudCfg;
    case AudioLayout::Vlv: return reg::kVlvAudCfg;
    default: return reg::kHswAudCfg;
  }
}

const reg::Reg& IntelDisplayLegacyAudio::aud_cntl_st2() const {
  switch (layout_) {
    case AudioLayout::Ibx: return reg::kIbxAudCntlSt2;
    case AudioLayout::Cpt: return reg::kCptAudCntrlSt2;
    default: return reg::kVlvAudCntlSt2;
  }
}

uint32_t IntelDisplayLegacyAudio::aud_cfg_index(const AudioEnable& s) const { return layout_ == AudioLayout::Hsw ? s.transcoder : s.pipe; }

Optional<uint32_t> IntelDisplayLegacyAudio::hdmi_n(const AudioEnable& s, uint32_t sample_rate_hz) const {
  if (sample_rate_hz == 0) return {};
  const uint64_t tmds = uint64_t{s.pixel_clock_khz} * s.pipe_bpp / 24;
  if (tmds > 0xFFFFFFFFu) [[unlikely]] return {};
  return audio_hdmi_n(static_cast<uint32_t>(tmds), s.pipe_bpp, sample_rate_hz);
}

DisplayStatus IntelDisplayLegacyAudio::check_target(const AudioEnable& s) const {
  if (layout_ == AudioLayout::None) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (s.pipe >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  switch (layout_) {
    case AudioLayout::G4x: return DisplayStatus::Ok;   // one audio function, on the pipe's port
    case AudioLayout::Hsw:
      if (s.transcoder >= kAudioTranscoders || s.transcoder >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
      return DisplayStatus::Ok;
    default:
      if (!port_has_audio(io_.chip(), s.port)) [[unlikely]] return DisplayStatus::InvalidArgument;
      return DisplayStatus::Ok;
  }
}

DisplayStatus IntelDisplayLegacyAudio::check(const AudioEnable& s) const {
  const DisplayStatus target = check_target(s);
  if (target != DisplayStatus::Ok) [[unlikely]] return target;
  if (s.sink == AudioSink::Hdmi) {
    if (s.pixel_clock_khz == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
    if (s.pipe_bpp != 24 && s.pipe_bpp != 30 && s.pipe_bpp != 36) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  if (layout_ == AudioLayout::G4x) {
    if (s.eld.empty()) [[unlikely]] return DisplayStatus::InvalidArgument;
    const uint32_t buffer = reg::kG4xEldBufferSizeMask.take(io_.read(reg::kG4xAudCntlSt));
    if (eld_dwords(s.eld) > buffer) [[unlikely]] return DisplayStatus::InvalidArgument;
  } else if (layout_ == AudioLayout::Hsw && !s.eld.empty()) {
    const uint32_t buffer = reg::kIbxEldBufferSizeMask.take(io_.read(reg::kHswAudDipEldCtrl, s.transcoder));
    if (eld_dwords(s.eld) > buffer) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyAudio::write_eld_g4x(ConstByteView eld) {
  const uint32_t control = io_.read(reg::kG4xAudCntlSt);
  const uint32_t buffer = reg::kG4xEldBufferSizeMask.take(control);
  io_.write(reg::kG4xAudCntlSt, control & ~(reg::kG4xEldValid | reg::kG4xEldAddressMask.mask()));
  for (uint32_t i = 0; i < buffer; ++i) io_.write(reg::kG4xHdmiwHdmiedid, eld_dword(eld, i));   // the ELD, then zeros
  (void)io_.modify(reg::kG4xAudCntlSt, 0, reg::kG4xEldValid);
}

void IntelDisplayLegacyAudio::write_eld_hsw(uint8_t transcoder, ConstByteView eld) {
  // Access address 0; the data port advances it by itself. The PRM's wrap point is ambiguous, so never write past the buffer.
  (void)io_.modify(reg::kHswAudDipEldCtrl, reg::kIbxEldAddressMask.mask(), 0, transcoder);
  const uint32_t dwords = eld_dwords(eld);
  for (uint32_t i = 0; i < dwords; ++i) io_.write(reg::kHswAudEdidData, eld_dword(eld, i), transcoder);
  (void)io_.modify(reg::kHswAudPinEldCpVld, 0, hsw_eld_valid(transcoder));
}

DisplayStatus IntelDisplayLegacyAudio::enable(const AudioEnable& s) {
  const DisplayStatus valid = check(s);
  if (valid != DisplayStatus::Ok) [[unlikely]] return valid;
  const bool dp = s.sink == AudioSink::DisplayPort;
  switch (layout_) {
    case AudioLayout::G4x: {
      const DisplayStatus waited = wait_frames(io_, s.pipe, 1);
      if (waited != DisplayStatus::Ok) [[unlikely]] return waited;
      write_eld_g4x(s.eld);
      return DisplayStatus::Ok;
    }
    case AudioLayout::Hsw: {
      (void)io_.modify(reg::kHswAudPinEldCpVld, 0, hsw_output_enable(s.transcoder));
      const DisplayStatus waited = wait_frames(io_, s.pipe, 1);
      if (waited != DisplayStatus::Ok) [[unlikely]] {
        (void)io_.modify(reg::kHswAudPinEldCpVld, hsw_output_enable(s.transcoder), 0);
        return waited;
      }
      (void)io_.modify(reg::kHswAudPinEldCpVld, hsw_eld_valid(s.transcoder), 0);
      if (!s.eld.empty()) write_eld_hsw(s.transcoder, s.eld);
      const uint32_t current = io_.read(reg::kHswAudCfg, s.transcoder);
      const Optional<uint32_t> n = dp ? Optional<uint32_t>{} : hdmi_n(s, s.sample_rate_hz);
      io_.write(reg::kHswAudCfg, audio_config_enable_value(current, s.sink, audio_pixel_clock_index(s.pixel_clock_khz), n), s.transcoder);
      if (!dp) (void)io_.modify(reg::kHswAudMCtsEnable, reg::kAudMCtsMValueIndex | reg::kAudMCtsMProgEnable, 0, s.transcoder);
      return DisplayStatus::Ok;
    }
    default: {   // IBX, CPT, VLV
      const DisplayStatus waited = wait_frames(io_, s.pipe, 1);
      if (waited != DisplayStatus::Ok) [[unlikely]] return waited;
      (void)io_.modify(aud_cntl_st2(), ibx_eld_valid(s.port), 0);
      const uint32_t current = io_.read(aud_cfg(), s.pipe);
      uint32_t value = current & ~(reg::kAudConfigNValueIndex | reg::kAudConfigNProgEnable | kPixelClockIndexMask);
      value |= dp ? reg::kAudConfigNValueIndex : uint32_t{audio_pixel_clock_index(s.pixel_clock_khz)} << kPixelClockIndexShift;
      io_.write(aud_cfg(), value, s.pipe);
      return DisplayStatus::Ok;
    }
  }
}

DisplayStatus IntelDisplayLegacyAudio::disable(const AudioEnable& s, bool pipe_running) {
  const DisplayStatus valid = check_target(s);
  if (valid != DisplayStatus::Ok) [[unlikely]] return valid;
  switch (layout_) {
    case AudioLayout::G4x:
      (void)io_.modify(reg::kG4xAudCntlSt, reg::kG4xEldValid, 0);
      return wait_frames(io_, s.pipe, 2, pipe_running);
    case AudioLayout::Hsw: {
      io_.write(reg::kHswAudCfg, audio_config_disable_value(io_.read(reg::kHswAudCfg, s.transcoder), s.sink), s.transcoder);
      (void)io_.modify(reg::kHswAudPinEldCpVld, hsw_eld_valid(s.transcoder), 0);
      const DisplayStatus waited = wait_frames(io_, s.pipe, 2, pipe_running);
      (void)io_.modify(reg::kHswAudPinEldCpVld, hsw_output_enable(s.transcoder), 0);
      return waited;
    }
    default:
      io_.write(aud_cfg(), audio_config_disable_value(io_.read(aud_cfg(), s.pipe), s.sink), s.pipe);
      (void)io_.modify(aud_cntl_st2(), ibx_eld_valid(s.port), 0);
      return wait_frames(io_, s.pipe, 2, pipe_running);
  }
}

DisplayStatus IntelDisplayLegacyAudio::update_sample_rate(const AudioEnable& s, uint32_t sample_rate_hz) {
  if (layout_ != AudioLayout::Hsw) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (s.sink != AudioSink::Hdmi) [[unlikely]] return DisplayStatus::InvalidArgument;
  AudioEnable probe = s;
  probe.eld = ConstByteView();
  const DisplayStatus valid = check(probe);
  if (valid != DisplayStatus::Ok) [[unlikely]] return valid;
  const uint32_t current = io_.read(reg::kHswAudCfg, s.transcoder);
  io_.write(reg::kHswAudCfg,
            audio_config_enable_value(current, AudioSink::Hdmi, audio_pixel_clock_index(s.pixel_clock_khz), hdmi_n(s, sample_rate_hz)),
            s.transcoder);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyAudio::read_eld(uint8_t transcoder, ByteView out, uint32_t* count) const {
  if (count) *count = 0;
  if (layout_ != AudioLayout::Hsw) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (transcoder >= kAudioTranscoders || transcoder >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t buffer = reg::kIbxEldBufferSizeMask.take(io_.read(reg::kHswAudDipEldCtrl, transcoder));
  const uint64_t room = out.size() / 4;
  const uint32_t dwords = room < buffer ? static_cast<uint32_t>(room) : buffer;
  (void)io_.modify(reg::kHswAudDipEldCtrl, reg::kIbxEldAddressMask.mask(), 0, transcoder);
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t value = io_.read(reg::kHswAudEdidData, transcoder);
    for (uint32_t b = 0; b < 4; ++b) out[uint64_t{i} * 4 + b] = static_cast<uint8_t>(value >> (8 * b));
  }
  if (count) *count = dwords * 4;
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
