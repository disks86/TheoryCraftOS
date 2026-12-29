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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"

namespace hardware::amd_r300 {

namespace a = audio_reg;

namespace {

// R600R700.md 12.3: the sample size codes 0 to 4.
constexpr uint32_t kSampleBits[5] = {8, 16, 20, 24, 32};
// CEA-861 channel allocation by channel count - 1: FL FR / + LFE / + FC / + RC / + RL RR / + RC / + RLC RRC.
constexpr uint8_t kSpeakerAllocation[8] = {0x00, 0x00, 0x01, 0x03, 0x07, 0x0B, 0x0F, 0x13};

uint32_t pack4(ConstByteView bytes, uint32_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

bool encoder_valid(AvivoEncoder encoder) {
  return encoder == AvivoEncoder::Tmdsa || encoder == AvivoEncoder::Lvtma || encoder == AvivoEncoder::Ddia;
}

}  // namespace

const char* audio_status_name(AudioStatus status) {
  switch (status) {
    case AudioStatus::Ok: return "ok";
    case AudioStatus::NoHdmiBlock: return "no HDMI audio block";
    case AudioStatus::NotStarted: return "not started";
    case AudioStatus::BadEncoder: return "bad encoder";
    case AudioStatus::BadCrtc: return "bad CRTC";
    case AudioStatus::BadClock: return "bad pixel clock";
    case AudioStatus::BadMode: return "bad mode";
    case AudioStatus::BadSource: return "bad audio source";
    case AudioStatus::NotActive: return "not carrying audio";
  }
  return "unknown";
}

bool decode_audio_source(uint32_t rate_bps_channel, uint32_t status_bits, AudioSource* out) {
  const uint32_t size_code = (rate_bps_channel >> 4) & 0xF;
  if (size_code >= 5) [[unlikely]] return false;
  AudioSource source;
  source.channels = (rate_bps_channel & 7) + 1;
  source.bits_per_sample = kSampleBits[size_code];
  const uint32_t base = (rate_bps_channel & (1u << 14)) != 0 ? 44100 : 48000;
  const uint32_t multiplier = ((rate_bps_channel >> 11) & 7) + 1;
  const uint32_t divider = ((rate_bps_channel >> 8) & 7) + 1;
  source.rate_hz = base * multiplier / divider;
  source.status_bits = static_cast<uint8_t>(status_bits & 0xFF);
  source.category = static_cast<uint8_t>((status_bits >> 8) & 0xFF);
  *out = source;
  return true;
}

uint8_t speaker_allocation(uint32_t channels) {
  return channels - 1 < 8 ? kSpeakerAllocation[channels - 1] : 0;
}

bool audio_infoframe(const AudioSource& source, ByteView out) {
  if (out.size() < kAudioInfoframeBytes) [[unlikely]] return false;
  if (source.channels - 1 >= 8) [[unlikely]] return false;
  out.first(kAudioInfoframeBytes).fill(0);
  out[0] = kAudioInfoframeType;
  out[1] = kAudioInfoframeVersion;
  out[2] = kAudioInfoframeLength;
  out[4] = static_cast<uint8_t>(source.channels - 1);   // PB1: coding type 0 (stream header), CC = channels - 1
  out[7] = speaker_allocation(source.channels);         // PB4: CA
  uint32_t sum = 0;
  for (uint32_t i = 0; i < kAudioInfoframeBytes; ++i) sum += out[i];
  out[3] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  return true;
}

uint32_t hdmi_stream_code(AvivoEncoder encoder) {
  switch (encoder) {
    case AvivoEncoder::Tmdsa: return 0;
    case AvivoEncoder::Lvtma: return 1;
    case AvivoEncoder::Dvoa: return 2;
    case AvivoEncoder::Ddia: return 3;
  }
  return 0;
}

uint32_t encoder_control_register(AvivoEncoder encoder) {
  switch (encoder) {
    case AvivoEncoder::Tmdsa: return a::kTmdsaCntl;
    case AvivoEncoder::Lvtma: return a::kLvtmaCntl;
    case AvivoEncoder::Ddia: return a::kDdiaCntl;
    case AvivoEncoder::Dvoa: return 0;
  }
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------ AmdR300Audio

AudioStatus AmdR300Audio::init() {
  if (!present_) [[unlikely]] return AudioStatus::NoHdmiBlock;
  kernel::ScopedMutex guard(lock_);
  drop_reference_locked();
  access_.clear_bits(a::kAzHotPlugControl, a::kCodecBits);
  started_ = true;
  active_ = false;
  audio_ = false;
  source_ = AudioSource{};
  return AudioStatus::Ok;
}

void AmdR300Audio::shutdown() {
  if (!present_) return;
  kernel::ScopedMutex guard(lock_);
  if (!started_) return;
  disable_locked();
  started_ = false;
}

AudioStatus AmdR300Audio::mode_set(const HdmiOutput& output) {
  if (!present_) [[unlikely]] return AudioStatus::NoHdmiBlock;
  if (!encoder_valid(output.encoder)) [[unlikely]] return AudioStatus::BadEncoder;
  if (output.crtc >= 2) [[unlikely]] return AudioStatus::BadCrtc;
  const uint32_t clock = output.mode.clock_khz;
  if (clock == 0 || clock > kMaxClockKhz) [[unlikely]] return AudioStatus::BadClock;
  if (output.mode.hdisplay == 0 || output.mode.vdisplay == 0) [[unlikely]] return AudioStatus::BadMode;

  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AudioStatus::NotStarted;
  AudioSource source;
  if (output.audio &&
      !decode_audio_source(access_.read(a::kAudioRateBpsChannel), access_.read(a::kAudioStatusBits), &source)) [[unlikely]] {
    return AudioStatus::BadSource;
  }
  uint8_t avi[Hdmi::kAviBytes] = {};
  Hdmi::avi_infoframe(output.mode, ByteView(avi));
  const ConstByteView avi_view(avi);

  // AV mute while the packets change.
  access_.set_bits(a::kHdmi0Gc, a::kAvMute);
  if (output.audio) {
    const bool second = output.crtc == 1;
    access_.write(second ? a::kDccgAudioDto1Phase : a::kDccgAudioDto0Phase, a::kDtoPhase);
    access_.write(second ? a::kDccgAudioDto1Module : a::kDccgAudioDto0Module, clock * 100);
    access_.write(a::kDccgAudioDtoSelect, output.crtc);
  }
  access_.write(a::kHdmi0VbiPacketControl, a::kNullSend | a::kGcSend | a::kGcCont);
  if (output.audio) {
    const amd_radeon::AudioAcr acr = amd_radeon::audio_acr(clock);
    for (uint32_t i = 0; i < 3; ++i) {
      access_.write(a::kHdmi0Acr32_0 + i * 8, acr.cts[i] << a::kAcrCtsShift);
      access_.write(a::kHdmi0Acr32_0 + i * 8 + 4, acr.n[i] & a::kAcrNMask);
    }
    access_.write(a::kHdmi0AcrPacketControl, a::kAcrSource | a::kAcrAutoSend);
    (void)irq_.update_hdmi_packet_control(a::kPacketFields,
                                          a::kAudioSampleSend | a::kAudioDelayEn1 | a::kAudioPacketsPerLine3 | a::kCsUpdate);
    write_source_locked(source);
  } else {
    access_.write(a::kHdmi0AcrPacketControl, 0);
    (void)irq_.update_hdmi_packet_control(a::kPacketFields, 0);
  }
  for (uint32_t i = 0; i < 3; ++i) access_.write(a::kHdmi0AviInfo0 + i * 4, pack4(avi_view, 3 + i * 4));
  // INFO3: PB12, PB13 and the version (HB1) in bits 25:24.
  access_.write(a::kHdmi0AviInfo0 + 12, uint32_t{avi_view[15]} | uint32_t{avi_view[16]} << 8 | uint32_t{avi_view[1]} << 24);
  const uint32_t lines = a::kInfoLine << a::kAviInfoLineShift | (output.audio ? a::kInfoLine << a::kAudioInfoLineShift : 0);
  access_.write(a::kHdmi0InfoframeControl1, lines);
  access_.write(a::kHdmi0InfoframeControl0,
                a::kAviInfoSend | a::kAviInfoCont | (output.audio ? a::kAudioInfoSend | a::kAudioInfoCont : 0));
  access_.write(a::kHdmi0GenericPacketControl, 0);

  // The block on the new encoder (its HDMI bit off the old one first).
  if (active_ && encoder_ != output.encoder) access_.clear_bits(encoder_control_register(encoder_), a::kEncoderHdmiEnable);
  access_.write(a::kHdmi0Control, a::kHdmiErrorAck | a::kHdmiEnable | hdmi_stream_code(output.encoder) << a::kHdmiStreamShift);
  access_.set_bits(encoder_control_register(output.encoder), a::kEncoderHdmiEnable);
  (void)access_.update(a::kAzHotPlugControl, a::kCodecBits, output.audio ? a::kCodecBits : 0);
  if (output.audio && !irq_reference_ && common_ != nullptr) {
    common_->get(amd_radeon::irq_afmt(0));
    irq_reference_ = true;
  } else if (!output.audio) {
    drop_reference_locked();
  }
  access_.clear_bits(a::kHdmi0Gc, a::kAvMute);

  active_ = true;
  audio_ = output.audio;
  encoder_ = output.encoder;
  source_ = output.audio ? source : AudioSource{};
  return AudioStatus::Ok;
}

AudioStatus AmdR300Audio::disable() {
  if (!present_) [[unlikely]] return AudioStatus::NoHdmiBlock;
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AudioStatus::NotStarted;
  disable_locked();
  return AudioStatus::Ok;
}

AudioStatus AmdR300Audio::format_changed() {
  if (!present_) [[unlikely]] return AudioStatus::NoHdmiBlock;
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AudioStatus::NotStarted;
  if (!active_ || !audio_) return AudioStatus::NotActive;   // a late event after the block went off
  AudioSource source;
  if (!decode_audio_source(access_.read(a::kAudioRateBpsChannel), access_.read(a::kAudioStatusBits), &source)) [[unlikely]] {
    return AudioStatus::BadSource;
  }
  write_source_locked(source);
  (void)irq_.update_hdmi_packet_control(a::kCsUpdate, a::kCsUpdate);
  source_ = source;
  ++format_changes_;
  return AudioStatus::Ok;
}

void AmdR300Audio::write_source_locked(const AudioSource& source) {
  // IEC 60958: the status bits and category from the source, channel numbers left 1 and right 2; the other fields kept.
  (void)access_.update(a::kHdmi0_60958_0, a::kCsStatusMask | a::kCsCategoryMask | a::kCsChannelMask,
                       uint32_t{source.status_bits} | uint32_t{source.category} << a::kCsCategoryShift | 1u << a::kCsChannelShift);
  (void)access_.update(a::kHdmi0_60958_1, a::kCsChannelMask, 2u << a::kCsChannelShift);
  uint8_t frame[kAudioInfoframeBytes] = {};
  if (!audio_infoframe(source, ByteView(frame))) [[unlikely]] return;   // decode_audio_source never yields such a channel count
  const ConstByteView view(frame);
  access_.write(a::kHdmi0AudioInfo0, pack4(view, 3));
  access_.write(a::kHdmi0AudioInfo1, uint32_t{view[7]} | uint32_t{view[8]} << 8);
}

void AmdR300Audio::disable_locked() {
  if (active_) {
    (void)irq_.update_hdmi_packet_control(a::kPacketFields, 0);
    access_.write(a::kHdmi0InfoframeControl0, 0);
    access_.clear_bits(a::kHdmi0Control, a::kHdmiEnable);
    access_.clear_bits(encoder_control_register(encoder_), a::kEncoderHdmiEnable);
  }
  access_.clear_bits(a::kAzHotPlugControl, a::kCodecBits);
  drop_reference_locked();
  active_ = false;
  audio_ = false;
  source_ = AudioSource{};
}

void AmdR300Audio::drop_reference_locked() {
  if (!irq_reference_) return;
  if (common_ != nullptr) common_->put(amd_radeon::irq_afmt(0));
  irq_reference_ = false;
}

bool AmdR300Audio::started() const {
  kernel::ScopedMutex guard(lock_);
  return started_;
}
bool AmdR300Audio::active() const {
  kernel::ScopedMutex guard(lock_);
  return active_;
}
bool AmdR300Audio::carrying_audio() const {
  kernel::ScopedMutex guard(lock_);
  return audio_;
}
bool AmdR300Audio::holds_irq_reference() const {
  kernel::ScopedMutex guard(lock_);
  return irq_reference_;
}
AudioSource AmdR300Audio::source() const {
  kernel::ScopedMutex guard(lock_);
  return source_;
}
uint64_t AmdR300Audio::format_changes() const {
  kernel::ScopedMutex guard(lock_);
  return format_changes_;
}

}  // namespace hardware::amd_r300
