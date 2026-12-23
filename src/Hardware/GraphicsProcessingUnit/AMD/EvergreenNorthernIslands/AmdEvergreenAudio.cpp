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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace egd = reg::egd;

// 12.6: descriptor registers 0 .. 13 and the CEA coding type (Sad::format) each carries: 0 PCM (1), 1 AC-3 (2), 2 MPEG-1 (3), 3 MP3 (4),
// 4 MPEG-2 (5), 5 AAC-LC (6), 6 DTS (7), 7 ATRAC (8), 9 E-AC-3 (10), 10 DTS-HD (11), 11 MLP (12), 13 WMA Pro (14); 8 and 12 not written.
constexpr uint8_t kDescriptorTypes[audio::kDescriptors] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 10, 11, 12, 0, 14};
constexpr uint8_t kCodingPcm = 1;

// The descriptor register fields (the companion lists them under AUDIO_DESCRIPTOR13; every descriptor register has them).
constexpr auto kMaxChannels = eg::kAzF0CodecPin0ControlAudioDescriptor13_MaxChannels;
constexpr auto kFrequencies = eg::kAzF0CodecPin0ControlAudioDescriptor13_SupportedFrequencies;
constexpr auto kByte2 = eg::kAzF0CodecPin0ControlAudioDescriptor13_DescriptorByte2;
constexpr auto kStereoFrequencies = eg::kAzF0CodecPin0ControlAudioDescriptor13_SupportedFrequenciesStereo;

// AZ_HOT_PLUG_CONTROL: the codec and the pin-enable bits (12.6, R600R700.md 12.3).
constexpr uint32_t kPinEnableBits = eg::kAzHotPlugControl_AudioEnabled.mask() | eg::kAzHotPlugControl_Pin0AudioEnabled.mask() |
                                    eg::kAzHotPlugControl_Pin1AudioEnabled.mask() | eg::kAzHotPlugControl_Pin2AudioEnabled.mask() |
                                    eg::kAzHotPlugControl_Pin3AudioEnabled.mask();

// The ACR register pairs (CTS, N) of 32, 44.1 and 48 kHz.
struct AcrRegisters {
  uint32_t cts, n;
};
constexpr AcrRegisters kAcrRegisters[3] = {
    {eg::kHdmiAcr320, eg::kHdmiAcr321}, {eg::kHdmiAcr440, eg::kHdmiAcr441}, {eg::kHdmiAcr480, eg::kHdmiAcr481}};

// CEA-861 AVI data byte 3 (frame byte 6): the RGB quantization range Q1:Q0 in bits 3:2; 1 limited, 2 full.
constexpr uint32_t kAviPb3 = 6, kAviChecksum = 3;
constexpr uint8_t kQuantizationMask = 0x0C, kQuantizationLimited = 0x04, kQuantizationFull = 0x08;

uint8_t avi_checksum(ConstByteView frame) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < audio::kAviBytes; ++i) sum += i == kAviChecksum ? 0 : frame[i];
  return static_cast<uint8_t>(0x100 - (sum & 0xFF));
}

bool avi_shape_ok(ConstByteView frame) {
  return frame.size() == audio::kAviBytes && frame[0] == audio::kAviType && frame[2] == audio::kAviLength;
}

}  // namespace

uint8_t dce4_audio_descriptor_coding_type(uint32_t index) { return index < audio::kDescriptors ? kDescriptorTypes[index] : 0; }

uint32_t dce4_audio_descriptor_word(const EdidAudio::Info& sink, uint8_t coding_type) {
  if (coding_type == 0) [[unlikely]] return 0;
  const uint32_t count = sink.sad_count < EdidAudio::kMaxSads ? sink.sad_count : EdidAudio::kMaxSads;
  bool found = false;
  uint8_t best_channels = 0;
  uint32_t value = 0, stereo = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const Sad& sad = sink.sads[i];
    if (sad.format != coding_type) continue;
    if (!found || sad.channels > best_channels) {
      value = kMaxChannels.place(sad.channels) | kFrequencies.place(sad.freq) | kByte2.place(sad.byte2);
      best_channels = sad.channels;
      found = true;
    }
    stereo |= sad.freq;
  }
  if (coding_type == kCodingPcm) value |= kStereoFrequencies.place(stereo);
  return value;
}

uint32_t dce4_audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced) {
  const uint32_t pair = interlaced ? 1 : 0;
  const bool present = sink.latency_present[pair];
  const uint32_t video = present ? sink.video_latency[pair] : audio::kLatencyAbsent;
  const uint32_t audio_latency = present ? sink.audio_latency[pair] : audio::kLatencyAbsent;
  return eg::kAzF0CodecPin0ControlResponseLipsync_VideoLipsync.place(video) |
         eg::kAzF0CodecPin0ControlResponseLipsync_AudioLipsync.place(audio_latency);
}

bool avi_valid(ConstByteView frame) {
  if (!avi_shape_ok(frame)) [[unlikely]] return false;
  uint32_t sum = 0;
  for (const uint8_t byte : frame) sum += byte;
  return (sum & 0xFF) == 0;
}

bool avi_set_quantization(ByteView frame, AudioOutputCsc csc) {
  if (!avi_valid(frame)) [[unlikely]] return false;
  if (csc == AudioOutputCsc::Bypass) return true;
  const uint8_t range = csc == AudioOutputCsc::TvRgb ? kQuantizationLimited : kQuantizationFull;
  frame[kAviPb3] = static_cast<uint8_t>((frame[kAviPb3] & ~kQuantizationMask) | range);
  frame[kAviChecksum] = avi_checksum(frame);
  return true;
}

AmdEvergreenAudio::AmdEvergreenAudio(AmdEvergreenHardware& hw) : hw_(hw), dce6_(hw.windows) {}

uint32_t AmdEvergreenAudio::offset(uint32_t encoder) const { return crtc_offset(encoder); }

uint32_t AmdEvergreenAudio::acr_out_of_range() const {
  kernel::ScopedMutex guard(lock_);
  return acr_out_of_range_;
}

bool AmdEvergreenAudio::pin_enabled_for(uint32_t encoder) const {
  if (dce6_set()) return dce6_.pin_of(encoder) != amd_radeon::AmdRadeonAudio::kNoPin;
  if (encoder >= encoder_count()) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  return (audio_encoders_ >> encoder & 1) != 0;
}

void AmdEvergreenAudio::set_pin(bool on) {
  // Under lock_: two encoders changing the pin cannot interleave their read-modify-writes.
  (void)hw_.mmio.update32(eg::kAzHotPlugControl, kPinEnableBits, on ? kPinEnableBits : 0);
}

AudioStatus AmdEvergreenAudio::init() {
  if (dce6_set()) return dce6_.init();
  kernel::ScopedMutex guard(lock_);
  audio_encoders_ = 0;
  set_pin(false);
  return AudioStatus::Ok;
}

AudioStatus AmdEvergreenAudio::detect(uint32_t encoder, bool sink_with_audio) {
  if (dce6_set()) return dce6_.detect(encoder, sink_with_audio);
  if (encoder >= encoder_count()) [[unlikely]] return AudioStatus::BadEncoder;
  kernel::ScopedMutex guard(lock_);
  const uint32_t bit = 1u << encoder;
  const uint32_t before = audio_encoders_;
  audio_encoders_ = sink_with_audio ? (before | bit) : (before & ~bit);
  // The single pin follows "any encoder has an audio sink"; a change of that writes the enable bits.
  if ((before != 0) != (audio_encoders_ != 0)) set_pin(audio_encoders_ != 0);
  return AudioStatus::Ok;
}

void AmdEvergreenAudio::write_eld(const AmdEvergreenAudioMode& mode, const EdidAudio::Info& sink) {
  // CHANNEL_SPEAKER: HDMI or DP connection (the other cleared) and the speaker allocation, 5 (stereo) without an allocation block.
  const uint32_t speaker = hw_.mmio.read32(eg::kAzF0CodecPin0ControlChannelSpeaker);
  hw_.mmio.write32(eg::kAzF0CodecPin0ControlChannelSpeaker, amd_radeon::audio_speaker_word(speaker, sink, mode.dp));
  hw_.mmio.write32(eg::kAzF0CodecPin0ControlResponseLipsync, dce4_audio_lipsync_word(sink, mode.interlaced));
  for (uint32_t i = 0; i < audio::kDescriptors; ++i) {
    const uint8_t type = kDescriptorTypes[i];
    if (type == 0) continue;
    hw_.mmio.write32(eg::kAzF0CodecPin0ControlAudioDescriptor0 + 4 * i, dce4_audio_descriptor_word(sink, type));
  }
}

void AmdEvergreenAudio::write_hdmi_dto(uint32_t crtc, uint32_t clock_khz) {
  // ratio = clock / 24000: >= 8 phase 192000 / wall clock 3, >= 4 96000 / 2, >= 2 48000 / 1, else 24000 / 0 (RadeonKmsCore's rule).
  const amd_radeon::Dce32AudioDto dto = amd_radeon::dce32_audio_dto(clock_khz);
  const uint32_t cntl = hw_.mmio.read32(eg::kDccgAudioDto0Cntl);
  const uint32_t ratio_mask = eg::kDccgAudioDto0Cntl_DccgAudioDtoWallclockRatioMask;
  // The DTO0 control clears USE_512FBR_DTO, the bit DTO1's control names (bit 3).
  const uint32_t fbr = eg::kDccgAudioDto1Cntl_DccgAudioDto1Use512fbrDto.mask();
  hw_.mmio.write32(eg::kDccgAudioDto0Cntl, (cntl & ~(ratio_mask | fbr)) | (dto.wallclock_ratio & ratio_mask));
  hw_.mmio.write32(eg::kDccgAudioDtoSource, crtc << eg::kDccgAudioDtoSource_DccgAudioDto0SourceSelShift);
  hw_.mmio.write32(eg::kDccgAudioDto0Phase, dto.phase);
  hw_.mmio.write32(eg::kDccgAudioDto0Module, clock_khz);
}

void AmdEvergreenAudio::write_dp_dto(uint32_t clock_khz) {
  const uint32_t fbr = eg::kDccgAudioDto1Cntl_DccgAudioDto1Use512fbrDto.mask();
  hw_.mmio.write32(eg::kDccgAudioDto1Cntl, hw_.mmio.read32(eg::kDccgAudioDto1Cntl) | fbr);
  hw_.mmio.write32(eg::kDccgAudioDtoSource, eg::kDccgAudioDtoSource_DccgAudioDtoSel.mask());
  uint32_t module = clock_khz;
  if (hw_.chip.dce41()) {
    // DCE4.1: the DENTIST DP reference divider; a code that decodes to 0 leaves the clock unscaled.
    const uint32_t code = eg::kDce41DentistDispclkCntl_DentistDprefclkWdivider.take(hw_.mmio.read32(eg::kDce41DentistDispclkCntl));
    const uint32_t divider = amd_radeon::audio_dfs_divider(code);
    if (divider != 0) module = static_cast<uint32_t>(uint64_t{clock_khz} * 100 / divider);
  }
  hw_.mmio.write32(eg::kDccgAudioDto1Phase, audio::kDtoPhaseDp);
  hw_.mmio.write32(eg::kDccgAudioDto1Module, module);
}

void AmdEvergreenAudio::write_acr(uint32_t base, uint32_t clock_khz, uint32_t bpc) {
  // Up to 8 bits per colour the software CTS values are sent; deeper colour lets the hardware measure CTS.
  const uint32_t control = bpc > 8 ? eg::kHdmiAcrPacketControl_HdmiAcrAutoSend.mask()
                                   : (eg::kHdmiAcrPacketControl_HdmiAcrSource.mask() | eg::kHdmiAcrPacketControl_HdmiAcrAutoSend.mask());
  hw_.mmio.write32(eg::kHdmiAcrPacketControl + base, control);
  const amd_radeon::AudioAcr acr = amd_radeon::audio_acr(clock_khz);
  uint32_t out_of_range = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    hw_.mmio.write32(kAcrRegisters[i].cts + base, eg::kHdmiAcr320_HdmiAcrCts32.place(acr.cts[i]));
    hw_.mmio.write32(kAcrRegisters[i].n + base, eg::kHdmiAcr321_HdmiAcrN32.place(acr.n[i]));
    out_of_range += acr.n_out_of_range[i];
  }
  if (out_of_range != 0) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    acr_out_of_range_ += out_of_range;
  }
}

void AmdEvergreenAudio::write_audio_packet(uint32_t base) {
  hw_.mmio.write32(eg::kAfmtInfoframeControl0 + base, eg::kAfmtInfoframeControl0_AfmtAudioInfoUpdate.mask());
  // Channel status: left 1, right 2, then 3 .. 8.
  hw_.mmio.write32(eg::kAfmt609580 + base, eg::kAfmt609580_Afmt60958CsChannelNumberL.place(1));
  hw_.mmio.write32(eg::kAfmt609581 + base, eg::kAfmt609581_Afmt60958CsChannelNumberR.place(2));
  hw_.mmio.write32(eg::kAfmt609582 + base,
                   eg::kAfmt609582_Afmt60958CsChannelNumber2.place(3) | eg::kAfmt609582_Afmt60958CsChannelNumber3.place(4) |
                       eg::kAfmt609582_Afmt60958CsChannelNumber4.place(5) | eg::kAfmt609582_Afmt60958CsChannelNumber5.place(6) |
                       eg::kAfmt609582_Afmt60958CsChannelNumber6.place(7) | eg::kAfmt609582_Afmt60958CsChannelNumber7.place(8));
  hw_.mmio.write32(eg::kAfmtAudioPacketControl2 + base, eg::kAfmtAudioPacketControl2_AfmtAudioChannelEnable.place(0xFF));
  hw_.mmio.write32(eg::kHdmiAudioPacketControl + base, eg::kHdmiAudioPacketControl_HdmiAudioDelayEn.place(1) |
                                                           eg::kHdmiAudioPacketControl_HdmiAudioPacketsPerLine.place(3));
  const uint32_t bits = eg::kAfmtAudioPacketControl_AfmtResetFifoWhenAudioDis.mask() | eg::kAfmtAudioPacketControl_Afmt60958CsUpdate.mask();
  (void)hw_.mmio.update32(eg::kAfmtAudioPacketControl + base, bits, bits);
}

void AmdEvergreenAudio::write_avi(uint32_t base, ConstByteView frame) {
  // frame: [0] type, [1] version, [2] length, [3] checksum, [4 ..] PB1 .. PB13; four bytes a register, little-endian.
  auto word = [&frame](uint32_t at) {
    return uint32_t{frame[at]} | uint32_t{frame[at + 1]} << 8 | uint32_t{frame[at + 2]} << 16 | uint32_t{frame[at + 3]} << 24;
  };
  hw_.mmio.write32(eg::kAfmtAviInfo0 + base, word(3));    // checksum, PB1, PB2, PB3
  hw_.mmio.write32(eg::kAfmtAviInfo1 + base, word(7));    // PB4 .. PB7
  hw_.mmio.write32(eg::kAfmtAviInfo2 + base, word(11));   // PB8 .. PB11
  hw_.mmio.write32(eg::kAfmtAviInfo3 + base, uint32_t{frame[15]} | uint32_t{frame[16]} << 8 | uint32_t{frame[1]} << 24);
  (void)hw_.mmio.update32(eg::kHdmiInfoframeControl1 + base, eg::kHdmiInfoframeControl1_HdmiAviInfoLine.mask(),
                          eg::kHdmiInfoframeControl1_HdmiAviInfoLine.place(2));
}

void AmdEvergreenAudio::write_color_depth(uint32_t base, uint32_t bpc) {
  uint32_t value = 0;   // 8 bpc and less: 24-bit, deep colour off
  if (bpc == 10) {
    value = eg::kHdmiControl_HdmiDeepColorEnable.mask() | eg::kHdmiControl_HdmiDeepColorDepth.place(eg::kHdmiControl_Hdmi30bitDeepColor);
  } else if (bpc == 12) {
    value = eg::kHdmiControl_HdmiDeepColorEnable.mask() | eg::kHdmiControl_HdmiDeepColorDepth.place(eg::kHdmiControl_Hdmi36bitDeepColor);
  }
  (void)hw_.mmio.update32(eg::kHdmiControl + base,
                          eg::kHdmiControl_HdmiDeepColorEnable.mask() | eg::kHdmiControl_HdmiDeepColorDepth.mask(), value);
}

void AmdEvergreenAudio::write_mute(uint32_t base, bool mute) {
  const uint32_t bit = eg::kHdmiGc_HdmiGcAvmute.mask();
  (void)hw_.mmio.update32(eg::kHdmiGc + base, bit, mute ? bit : 0);
}

AudioStatus AmdEvergreenAudio::mode_set(const AmdEvergreenAudioMode& mode, const EdidAudio::Info& sink) {
  if (mode.encoder >= encoder_count()) [[unlikely]] return AudioStatus::BadEncoder;
  if (mode.crtc >= hw_.chip.crtc_count()) [[unlikely]] return AudioStatus::BadCrtc;
  uint8_t frame_bytes[audio::kAviBytes] = {};
  const ByteView frame(frame_bytes, audio::kAviBytes);
  // A longer buffer is accepted (its first 17 bytes are the frame), as the shared infoframe helper fills one.
  if (mode.avi.size() < audio::kAviBytes || !frame.copy_from(mode.avi.first(audio::kAviBytes))) [[unlikely]] return AudioStatus::BadInfoframe;
  if (!avi_set_quantization(frame, mode.csc)) [[unlikely]] return AudioStatus::BadInfoframe;

  if (dce6_set()) {
    amd_radeon::AudioModeSet radeon;
    radeon.encoder = mode.encoder;
    radeon.crtc = mode.crtc;
    radeon.dp = mode.dp;
    radeon.sink_audio = mode.sink_audio;
    radeon.clock_khz = mode.clock_khz;
    radeon.dp_vco_frequency = mode.dp_vco_frequency;
    radeon.bpc = mode.bpc;
    radeon.interlaced = mode.interlaced;
    radeon.avi = frame;
    return dce6_.mode_set(radeon, sink);
  }

  const uint32_t base = offset(mode.encoder);
  if (mode.dp) {
    if (!mode.sink_audio) return AudioStatus::Ok;   // DisplayPort without audio: nothing to set
    write_eld(mode, sink);
    write_dp_dto(mode.dp_clock_khz);
    write_audio_packet(base);
    write_avi(base, frame);
    return AudioStatus::Ok;
  }
  if (!mode.sink_audio) {
    // An HDMI sink without audio: AVI infoframes only.
    write_color_depth(base, mode.bpc);
    write_avi(base, frame);
    return AudioStatus::Ok;
  }
  write_mute(base, true);
  write_eld(mode, sink);
  write_hdmi_dto(mode.crtc, mode.clock_khz);
  hw_.mmio.write32(eg::kHdmiVbiPacketControl + base, eg::kHdmiVbiPacketControl_HdmiNullSend.mask() |
                                                         eg::kHdmiVbiPacketControl_HdmiGcSend.mask() |
                                                         eg::kHdmiVbiPacketControl_HdmiGcCont.mask());
  write_color_depth(base, mode.bpc);
  write_acr(base, mode.clock_khz, mode.bpc);
  write_audio_packet(base);
  write_avi(base, frame);
  write_mute(base, false);
  return AudioStatus::Ok;
}

AudioStatus AmdEvergreenAudio::hdmi_enable(uint32_t encoder, bool on, bool sink_audio) {
  if (dce6_set()) return dce6_.hdmi_enable(encoder, on, sink_audio);
  if (encoder >= encoder_count()) [[unlikely]] return AudioStatus::BadEncoder;
  const uint32_t base = offset(encoder);
  const uint32_t sample = eg::kAfmtAudioPacketControl_AfmtAudioSampleSend.mask();
  if (!on) {
    (void)hw_.mmio.update32(eg::kAfmtAudioPacketControl + base, sample, 0);
    hw_.mmio.write32(eg::kHdmiInfoframeControl0 + base, 0);
    return AudioStatus::Ok;
  }
  uint32_t infoframes = eg::kHdmiInfoframeControl0_HdmiAviInfoSend.mask() | eg::kHdmiInfoframeControl0_HdmiAviInfoCont.mask();
  if (sink_audio) infoframes |= eg::kHdmiInfoframeControl0_HdmiAudioInfoSend.mask() | eg::kHdmiInfoframeControl0_HdmiAudioInfoCont.mask();
  hw_.mmio.write32(eg::kHdmiInfoframeControl0 + base, infoframes);
  // A sink without audio gets no audio samples.
  (void)hw_.mmio.update32(eg::kAfmtAudioPacketControl + base, sample, sink_audio ? sample : 0);
  return AudioStatus::Ok;
}

AudioStatus AmdEvergreenAudio::dp_enable(uint32_t encoder, bool on, bool sink_audio, uint32_t dp_clock_khz) {
  if (dce6_set()) return dce6_.dp_enable(encoder, on, sink_audio);
  if (encoder >= encoder_count()) [[unlikely]] return AudioStatus::BadEncoder;
  const uint32_t base = offset(encoder);
  const uint32_t sample = eg::kAfmtAudioPacketControl_AfmtAudioSampleSend.mask();
  if (!on || !sink_audio) {
    hw_.mmio.write32(egd::kEvergreenDpSecCntl + base, 0);
    (void)hw_.mmio.update32(eg::kAfmtAudioPacketControl + base, sample, 0);
    return AudioStatus::Ok;
  }
  (void)hw_.mmio.update32(eg::kAfmtAudioPacketControl + base, sample, sample);
  hw_.mmio.write32(egd::kEvergreenDpSecTimestamp + base, egd::kEvergreenDpSecTimestamp_EvergreenDpSecTimestampMode.place(1));
  const uint32_t multiple = dp_clock_khz == audio::kLink162Khz ? audio::kNBaseMultiple162 : audio::kNBaseMultipleOther;
  (void)hw_.mmio.update32(egd::kEvergreenDpSecAudN + base, egd::kEvergreenDpSecAudN_EvergreenDpSecNBaseMultiple.mask(),
                          egd::kEvergreenDpSecAudN_EvergreenDpSecNBaseMultiple.place(multiple));
  hw_.mmio.write32(egd::kEvergreenDpSecCntl + base,
                   egd::kEvergreenDpSecCntl_EvergreenDpSecAspEnable.mask() | egd::kEvergreenDpSecCntl_EvergreenDpSecAtpEnable.mask() |
                       egd::kEvergreenDpSecCntl_EvergreenDpSecAipEnable.mask() | egd::kEvergreenDpSecCntl_EvergreenDpSecStreamEnable.mask());
  return AudioStatus::Ok;
}

AudioStatus AmdEvergreenAudio::set_mute(uint32_t encoder, bool mute) {
  if (encoder >= encoder_count()) [[unlikely]] return AudioStatus::BadEncoder;
  write_mute(offset(encoder), mute);   // HDMI_GC is at the same offset in the DCE6 blocks
  return AudioStatus::Ok;
}

}  // namespace hardware::amd_evergreen
