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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"

namespace hardware::amd_radeon {

namespace {

using namespace audio_reg;

// Platform 3.5: the radeon table (the clocks in kHz, then N/CTS for 32, 44.1 and 48 kHz).
struct AcrRow {
  uint32_t clock, n32, cts32, n44, cts44, n48, cts48;
};
constexpr AcrRow kAcrTable[] = {
    {25175, 4096, 25175, 28224, 125875, 6144, 25175},  {25200, 4096, 25200, 6272, 28000, 6144, 25200},
    {27000, 4096, 27000, 6272, 30000, 6144, 27000},    {27027, 4096, 27027, 6272, 30030, 6144, 27027},
    {54000, 4096, 54000, 6272, 60000, 6144, 54000},    {54054, 4096, 54054, 6272, 60060, 6144, 54054},
    {74176, 4096, 74176, 5733, 75335, 6144, 74176},    {74250, 4096, 74250, 6272, 82500, 6144, 74250},
    {148352, 4096, 148352, 5733, 150670, 6144, 148352}, {148500, 4096, 148500, 6272, 165000, 6144, 148500},
};
constexpr uint32_t kSampleRates[3] = {32000, 44100, 48000};

// DCE6 and DCE8: the DIG blocks' byte offsets (DisplayCore.RegistersDce.md, instances 0 to 6 at dword 0x1C.., 0x1F.., 0x42.., ...).
constexpr uint32_t kDce6AfmtOffsets[7] = {0x0000, 0x0c00, 0x9800, 0xa400, 0xb000, 0xbc00, 0xc800};

// The descriptor registers 0 to 13 and the CEA coding type each carries; 8 (DSD) and 12 (DST) are never written by the driver.
constexpr uint8_t kDescriptorTypes[14] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 10, 11, 12, 0, 14};
constexpr uint8_t kCodingPcm = 1;

uint64_t gcd(uint64_t a, uint64_t b) {
  while (b != 0) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

}  // namespace

AudioEngine audio_engine(const AmdRadeonChip& chip) {
  if (!chip.has_display() || !chip.dce2()) return AudioEngine::None;
  if (chip.dce6()) return AudioEngine::Dce6;
  if (chip.dce4()) return AudioEngine::Dce4;
  if (chip.dce32()) return AudioEngine::Dce32;
  return AudioEngine::R600;
}

const char* audio_engine_name(AudioEngine engine) {
  switch (engine) {
    case AudioEngine::None: return "none";
    case AudioEngine::R600: return "R600";
    case AudioEngine::Dce32: return "DCE3.2";
    case AudioEngine::Dce4: return "DCE4";
    case AudioEngine::Dce6: return "DCE6";
  }
  return "?";
}

bool audio_dp_supported(AudioEngine engine) { return engine == AudioEngine::Dce32 || engine == AudioEngine::Dce4 || engine == AudioEngine::Dce6; }

uint32_t audio_pin_count(const AmdRadeonChip& chip) {
  if (audio_engine(chip) == AudioEngine::None) return 0;
  if (chip.dce83()) return 3;
  if (chip.dce8()) return 7;       // DCE8 (Bonaire, Hawaii) and DCE8.1 (Kaveri)
  if (chip.dce64()) return 2;
  if (chip.dce6()) return 6;       // DCE6 and DCE6.1
  return 1;
}

uint32_t audio_encoder_count(const AmdRadeonChip& chip) {
  switch (audio_engine(chip)) {
    case AudioEngine::Dce32: return 2;
    case AudioEngine::Dce6: return chip.dce8() ? 7 : 6;
    default: return 0;
  }
}

uint32_t audio_encoder_offset(const AmdRadeonChip& chip, uint32_t encoder) {
  if (encoder >= audio_encoder_count(chip)) return 0;
  if (audio_engine(chip) == AudioEngine::Dce32) return encoder * kDce32BlockStride;
  return kDce6AfmtOffsets[encoder];
}

AudioAcr audio_acr(uint32_t clock_khz) {
  AudioAcr acr;
  for (const AcrRow& row : kAcrTable) {
    if (row.clock != clock_khz) continue;
    acr.n[0] = row.n32, acr.cts[0] = row.cts32;
    acr.n[1] = row.n44, acr.cts[1] = row.cts44;
    acr.n[2] = row.n48, acr.cts[2] = row.cts48;
    acr.from_table = true;
    return acr;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t rate = kSampleRates[i];
    uint64_t n = 128 * rate;
    uint64_t cts = uint64_t{clock_khz} * 1000;
    const uint64_t div = gcd(n, cts);   // n is never 0, so neither is the divisor
    n /= div;
    cts /= div;
    // The optimal N is 128 * fs / 1000: the smallest multiple of the reduced fraction at or above it.
    const uint64_t mul = (128 * rate / 1000 + (n - 1)) / n;
    n *= mul;
    cts *= mul;
    acr.n_out_of_range[i] = n < 128 * rate / 1500 || n > 128 * rate / 300;
    acr.n[i] = static_cast<uint32_t>(n);
    acr.cts[i] = static_cast<uint32_t>(cts);
  }
  return acr;
}

Dce32AudioDto dce32_audio_dto(uint32_t clock_khz) {
  const uint32_t ratio = clock_khz / 24000;
  Dce32AudioDto dto;
  if (ratio >= 8) dto = {192000, 3};
  else if (ratio >= 4) dto = {96000, 2};
  else if (ratio >= 2) dto = {48000, 1};
  else dto = {24000, 0};
  return dto;
}

uint32_t audio_dfs_divider(uint32_t code) {
  if (code >= 8 && code <= 63) return (code - 8) * 25 + 200;
  if (code >= 64 && code <= 95) return (code - 64) * 50 + 1600;
  if (code >= 96 && code <= 127) return (code - 96) * 100 + 3200;
  return 0;
}

uint8_t audio_descriptor_coding_type(uint32_t index) { return index < 14 ? kDescriptorTypes[index] : 0; }

uint32_t audio_descriptor_word(const EdidAudio::Info& sink, uint8_t coding_type) {
  uint32_t value = 0;
  uint32_t stereo_frequencies = 0;
  int32_t max_channels = -1;
  const uint32_t count = sink.sad_count < EdidAudio::kMaxSads ? sink.sad_count : EdidAudio::kMaxSads;
  for (uint32_t i = 0; i < count; ++i) {
    const Sad& sad = sink.sads[i];
    if (sad.format != coding_type) continue;
    if (static_cast<int32_t>(sad.channels) > max_channels) {
      value = (sad.channels & 0x7u) | uint32_t{sad.freq} << 8 | uint32_t{sad.byte2} << 16;
      max_channels = sad.channels;
    }
    // PCM collects the stereo frequencies of every PCM descriptor; the other formats stop at the first.
    if (coding_type != kCodingPcm) break;
    stereo_frequencies |= sad.freq;
  }
  return value | stereo_frequencies << 24;
}

uint32_t audio_speaker_word(uint32_t current, const EdidAudio::Info& sink, bool dp) {
  uint32_t word = current & ~(kSpeakerMask | (dp ? kHdmiConnection : kDpConnection));
  word |= dp ? kDpConnection : kHdmiConnection;
  word |= sink.speaker_count != 0 ? (sink.speaker_allocation & kSpeakerMask) : 5u;   // 5: stereo
  return word;
}

uint32_t audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced) {
  const uint32_t pair = interlaced ? 1 : 0;
  if (!sink.latency_present[pair]) return 0;
  return uint32_t{sink.video_latency[pair]} | uint32_t{sink.audio_latency[pair]} << 8;
}

const char* audio_status_name(AudioStatus status) {
  switch (status) {
    case AudioStatus::Ok: return "ok";
    case AudioStatus::NotThisEngine: return "not this engine";
    case AudioStatus::BadEncoder: return "bad encoder";
    case AudioStatus::BadCrtc: return "bad CRTC";
    case AudioStatus::BadPin: return "bad pin";
    case AudioStatus::NoPin: return "no pin";
    case AudioStatus::BadInfoframe: return "bad infoframe";
    case AudioStatus::NoDpAudio: return "no DP audio";
  }
  return "?";
}

AmdRadeonAudio::AmdRadeonAudio(AmdRadeonRegisterAccess& registers)
    : registers_(registers), chip_(registers.chip()), engine_(audio_engine(chip_)), pins_(audio_pin_count(chip_)),
      encoders_(audio_encoder_count(chip_)) {
  for (uint32_t& pin : encoder_pin_) pin = kNoPin;
}

uint32_t AmdRadeonAudio::endpoint_read(uint32_t pin, uint32_t index) {
  if (engine_ != AudioEngine::Dce6 || pin >= pins_) [[unlikely]] return 0;
  const uint32_t offset = pin * kPinStride;
  kernel::ScopedMutex guard(endpoint_lock_);
  registers_.write(kEndpointIndex + offset, index & 0xff);
  return registers_.read(kEndpointData + offset);
}

void AmdRadeonAudio::endpoint_write(uint32_t pin, uint32_t index, uint32_t value) {
  if (engine_ != AudioEngine::Dce6 || pin >= pins_) [[unlikely]] return;
  const uint32_t offset = pin * kPinStride;
  kernel::ScopedMutex guard(endpoint_lock_);
  registers_.write(kEndpointIndex + offset, kEndpointWriteEnable | (index & 0xff));
  registers_.write(kEndpointData + offset, value);
}

bool AmdRadeonAudio::pin_connected(uint32_t pin) {
  if (pin >= pins_) return false;
  if (engine_ != AudioEngine::Dce6) return true;
  return (endpoint_read(pin, kConfigurationDefault) >> kPortConnectivityShift) != kPortConnectivityNone;
}

void AmdRadeonAudio::set_pin_enabled(uint32_t pin, bool on) {
  if (engine_ == AudioEngine::Dce6) {
    endpoint_write(pin, kHotPlugControl, on ? kAudioEnabled : 0);
    return;
  }
  // DCE3.2: the codec and its pin-enable bits.
  const uint32_t bits = kAudioEnabled | kDce32PinsEnabled;
  (void)registers_.update(kDce32HotPlugControl, bits, on ? bits : 0);
}

AudioStatus AmdRadeonAudio::init() {
  if (engine_ != AudioEngine::Dce32 && engine_ != AudioEngine::Dce6) [[unlikely]] return AudioStatus::NotThisEngine;
  {
    kernel::ScopedMutex guard(pin_lock_);
    for (uint32_t& pin : encoder_pin_) pin = kNoPin;
  }
  for (uint32_t pin = 0; pin < pins_; ++pin) set_pin_enabled(pin, false);
  return AudioStatus::Ok;
}

uint32_t AmdRadeonAudio::pin_of(uint32_t encoder) const {
  if (encoder >= kMaxEncoders) return kNoPin;
  kernel::ScopedMutex guard(pin_lock_);
  return encoder_pin_[encoder];
}

AudioStatus AmdRadeonAudio::detect(uint32_t encoder, bool sink_with_audio) {
  if (engine_ != AudioEngine::Dce32 && engine_ != AudioEngine::Dce6) [[unlikely]] return AudioStatus::NotThisEngine;
  if (!encoder_valid(encoder)) [[unlikely]] return AudioStatus::BadEncoder;
  if (!sink_with_audio) {
    // The pin's enable bit is written under the pin lock, so that another encoder taking the pin meanwhile cannot have its enable
    // overwritten by this release (lock order: pin lock, then endpoint lock).
    kernel::ScopedMutex guard(pin_lock_);
    const uint32_t released = encoder_pin_[encoder];
    encoder_pin_[encoder] = kNoPin;
    bool still_used = false;
    for (uint32_t other = 0; other < encoders_; ++other) still_used |= released != kNoPin && encoder_pin_[other] == released;
    if (released != kNoPin && !still_used) set_pin_enabled(released, false);
    return AudioStatus::Ok;
  }
  // The connectivity is read outside the pin lock (it takes the endpoint lock).
  bool connected[kMaxPins] = {};
  for (uint32_t pin = 0; pin < pins_; ++pin) connected[pin] = pin_connected(pin);
  kernel::ScopedMutex guard(pin_lock_);
  uint32_t chosen = encoder_pin_[encoder];
  if (chosen == kNoPin) {
    uint32_t last_connected = kNoPin;
    for (uint32_t pin = 0; pin < pins_ && chosen == kNoPin; ++pin) {
      if (!connected[pin]) continue;
      last_connected = pin;
      bool used = false;
      for (uint32_t other = 0; other < encoders_; ++other) used |= encoder_pin_[other] == pin;
      if (!used) chosen = pin;
    }
    // Every connected pin is taken: share the last one, as the reference does.
    if (chosen == kNoPin) chosen = last_connected;
    encoder_pin_[encoder] = chosen;
  }
  if (chosen == kNoPin) [[unlikely]] return AudioStatus::NoPin;
  set_pin_enabled(chosen, true);
  return AudioStatus::Ok;
}

void AmdRadeonAudio::set_mute(uint32_t offset, bool mute) {
  const uint32_t reg = (engine_ == AudioEngine::Dce32 ? kDce32Gc : kHdmiGc) + offset;
  (void)registers_.update(reg, kGcAvmute, mute ? kGcAvmute : 0);
}

void AmdRadeonAudio::write_speaker(const AudioModeSet& mode, const EdidAudio::Info& sink, uint32_t pin) {
  if (engine_ == AudioEngine::Dce32) {
    registers_.write(kDce32Speaker, audio_speaker_word(registers_.read(kDce32Speaker), sink, mode.dp));
    return;
  }
  endpoint_write(pin, kChannelSpeaker, audio_speaker_word(endpoint_read(pin, kChannelSpeaker), sink, mode.dp));
}

void AmdRadeonAudio::write_descriptors(const EdidAudio::Info& sink, uint32_t pin) {
  // A sink without short audio descriptors leaves the registers as they are.
  if (sink.sad_count == 0) return;
  for (uint32_t i = 0; i < 14; ++i) {
    const uint8_t type = kDescriptorTypes[i];
    if (type == 0) continue;
    const uint32_t word = audio_descriptor_word(sink, type);
    if (engine_ == AudioEngine::Dce32) registers_.write(kDce32Descriptor0 + 4 * i, word);
    else endpoint_write(pin, kDescriptor0 + i, word);
  }
}

void AmdRadeonAudio::write_dto(const AudioModeSet& mode, uint32_t clock_khz) {
  if (engine_ == AudioEngine::Dce32) {
    const Dce32AudioDto dto = dce32_audio_dto(clock_khz);
    const bool second = mode.encoder != 0;
    const uint32_t cntl = second ? kDce32Dto1Cntl : kDce32Dto0Cntl;
    (void)registers_.update(cntl, kDce32WallclockMask, dto.wallclock_ratio);
    registers_.write(second ? kDce32Dto1Phase : kDce32Dto0Phase, dto.phase);
    registers_.write(second ? kDce32Dto1Module : kDce32Dto0Module, clock_khz);
    registers_.write(kDce32DtoSelect, second ? 1 : 0);
    return;
  }
  if (!mode.dp) {
    // HDMI: DTO0 fed by the CRTC, 24 MHz over the pixel clock.
    registers_.write(kDtoSource, mode.crtc & 0x7);
    registers_.write(kDto0Phase, 24000);
    registers_.write(kDto0Module, clock_khz);
    return;
  }
  registers_.write(kDtoSource, kDtoSelectDto1 | (mode.crtc & 0x7));
  uint32_t clock = clock_khz;
  if (chip_.dce8()) {
    const uint32_t divider = audio_dfs_divider((registers_.read(kDentistDispclkCntl) >> 24) & 0x7f);
    if (divider != 0) clock = static_cast<uint32_t>(uint64_t{clock} * 100 / divider);
    registers_.write(kDce8Dto1Phase, 24000);
    registers_.write(kDce8Dto1Module, clock);
    return;
  }
  registers_.write(kDto1Phase, 24000);
  registers_.write(kDto1Module, clock);
}

void AmdRadeonAudio::write_acr(uint32_t offset, uint32_t clock_khz, uint32_t bpc) {
  const AudioAcr acr = audio_acr(clock_khz);
  if (engine_ == AudioEngine::Dce32) {
    // Software CTS values, sent by the hardware when needed; the value fields are written under their masks.
    registers_.write(kDce32AcrPacketControl + offset, kAcrSource | kAcrAutoSend);
    for (uint32_t i = 0; i < 3; ++i) {
      (void)registers_.update(kDce32Acr32_0 + offset + 8 * i, kAcrCtsMask, acr.cts[i] << kAcrCtsShift);
      (void)registers_.update(kDce32Acr32_0 + offset + 8 * i + 4, kAcrNMask, acr.n[i] & kAcrNMask);
    }
    return;
  }
  // Deep colour: the hardware computes CTS; otherwise the software values.
  registers_.write(kHdmiAcrPacketControl + offset, bpc > 8 ? kAcrAutoSend : kAcrSource | kAcrAutoSend);
  for (uint32_t i = 0; i < 3; ++i) {
    registers_.write(kHdmiAcr32_0 + offset + 8 * i, acr.cts[i] << kAcrCtsShift);
    registers_.write(kHdmiAcr32_0 + offset + 8 * i + 4, acr.n[i]);
  }
}

void AmdRadeonAudio::write_audio_packet(uint32_t offset) {
  if (engine_ == AudioEngine::Dce32) {
    registers_.write(kDce32AudioPacketControl + offset, kAudioDelayOne | kPacketsPerLineThree);
    registers_.write(kDce32AfmtAudioPacketControl + offset, kAudioSampleSend | kCsUpdate);
    (void)registers_.update(kDce32InfoframeControl0 + offset, kAudioInfoSend | kAudioInfoCont, kAudioInfoSend | kAudioInfoCont);
    (void)registers_.update(kDce32InfoframeControl1 + offset, kAudioInfoLineTwo, kAudioInfoLineTwo);
    return;
  }
  registers_.write(kAfmtInfoframeControl0 + offset, kAudioInfoUpdate);
  registers_.write(kAfmt60958_0 + offset, 1u << 20);    // channel number left 1
  registers_.write(kAfmt60958_1 + offset, 2u << 20);    // channel number right 2
  registers_.write(kAfmt60958_2 + offset, 3u | 4u << 4 | 5u << 8 | 6u << 12 | 7u << 16 | 8u << 20);
  registers_.write(kAfmtAudioPacketControl2 + offset, 0xffu << 8);   // all eight channels
  registers_.write(kHdmiAudioPacketControl + offset, kAudioDelayOne | kPacketsPerLineThree);
  (void)registers_.update(kAfmtAudioPacketControl + offset, kResetFifoWhenAudioDis | kCsUpdate, kResetFifoWhenAudioDis | kCsUpdate);
}

void AmdRadeonAudio::write_avi(uint32_t offset, ConstByteView avi) {
  // avi: [0] type, [1] version, [2] length, [3] checksum (PB0), [4..16] PB1 to PB13.
  const ConstByteView frame = avi.subview(3, 14);
  auto word = [&frame](uint32_t at) {
    return uint32_t{frame[at]} | uint32_t{frame[at + 1]} << 8 | uint32_t{frame[at + 2]} << 16 | uint32_t{frame[at + 3]} << 24;
  };
  const uint32_t base = (engine_ == AudioEngine::Dce32 ? kDce32AviInfo0 : kAfmtAviInfo0) + offset;
  registers_.write(base, word(0));
  registers_.write(base + 4, word(4));
  registers_.write(base + 8, word(8));
  registers_.write(base + 12, uint32_t{frame[12]} | uint32_t{frame[13]} << 8 | uint32_t{avi[1]} << 24);
  if (engine_ == AudioEngine::Dce32) {
    (void)registers_.update(kDce32InfoframeControl1 + offset, kAviInfoLineTwo, kAviInfoLineTwo);
    (void)registers_.update(kDce32InfoframeControl0 + offset, kAviInfoSend | kAviInfoCont, kAviInfoSend | kAviInfoCont);
    return;
  }
  (void)registers_.update(kHdmiInfoframeControl1 + offset, kAviInfoLineMask, kAviInfoLineTwo);
}

void AmdRadeonAudio::write_color_depth(uint32_t offset, uint32_t bpc) {
  // DCE3.2 has no deep colour.
  if (engine_ != AudioEngine::Dce6) return;
  uint32_t value = 0;
  if (bpc == 10) value = kDeepColorEnable | 1u << kDeepColorDepthShift;
  else if (bpc == 12) value = kDeepColorEnable | 2u << kDeepColorDepthShift;
  (void)registers_.update(kHdmiControl + offset, kDeepColorEnable | kDeepColorDepthMask, value);
}

AudioStatus AmdRadeonAudio::mode_set(const AudioModeSet& mode, const EdidAudio::Info& sink) {
  if (engine_ != AudioEngine::Dce32 && engine_ != AudioEngine::Dce6) [[unlikely]] return AudioStatus::NotThisEngine;
  if (!encoder_valid(mode.encoder)) [[unlikely]] return AudioStatus::BadEncoder;
  if (mode.crtc > 7) [[unlikely]] return AudioStatus::BadCrtc;
  if (mode.dp && !audio_dp_supported(engine_)) [[unlikely]] return AudioStatus::NoDpAudio;
  const bool avi_ok = mode.avi.size() >= 17 && mode.avi[0] == 0x82;
  if (!avi_ok) [[unlikely]] return AudioStatus::BadInfoframe;
  const uint32_t offset = audio_encoder_offset(chip_, mode.encoder);
  const uint32_t pin = engine_ == AudioEngine::Dce32 ? 0 : pin_of(mode.encoder);
  const bool audio = mode.sink_audio && pin != kNoPin;

  if (mode.dp) {
    // DisplayPort: only with audio, and never the HDMI packets, mute or ACR.
    if (!audio) return mode.sink_audio ? AudioStatus::NoPin : AudioStatus::Ok;
    write_speaker(mode, sink, pin);
    write_descriptors(sink, pin);
    if (engine_ == AudioEngine::Dce6) endpoint_write(pin, kLipsync, audio_lipsync_word(sink, mode.interlaced));
    write_dto(mode, mode.dp_vco_frequency * 10);
    write_audio_packet(offset);
    if (engine_ == AudioEngine::Dce6) registers_.write(kAfmtAudioSrcControl + offset, pin & 0x7);
    write_avi(offset, mode.avi);
    return AudioStatus::Ok;
  }
  if (!audio) {
    write_color_depth(offset, mode.bpc);
    write_avi(offset, mode.avi);
    return mode.sink_audio ? AudioStatus::NoPin : AudioStatus::Ok;
  }
  set_mute(offset, true);
  write_speaker(mode, sink, pin);
  write_descriptors(sink, pin);
  if (engine_ == AudioEngine::Dce6) endpoint_write(pin, kLipsync, audio_lipsync_word(sink, mode.interlaced));
  write_dto(mode, mode.clock_khz);
  const uint32_t vbi = (engine_ == AudioEngine::Dce32 ? kDce32VbiPacketControl : kHdmiVbiPacketControl) + offset;
  (void)registers_.update(vbi, kVbiNullSend | kVbiGcSend | kVbiGcCont, kVbiNullSend | kVbiGcSend | kVbiGcCont);
  write_color_depth(offset, mode.bpc);
  write_acr(offset, mode.clock_khz, mode.bpc);
  write_audio_packet(offset);
  if (engine_ == AudioEngine::Dce6) registers_.write(kAfmtAudioSrcControl + offset, pin & 0x7);
  write_avi(offset, mode.avi);
  set_mute(offset, false);
  return AudioStatus::Ok;
}

AudioStatus AmdRadeonAudio::hdmi_enable(uint32_t encoder, bool on, bool sink_audio) {
  if (engine_ != AudioEngine::Dce32 && engine_ != AudioEngine::Dce6) [[unlikely]] return AudioStatus::NotThisEngine;
  if (!encoder_valid(encoder)) [[unlikely]] return AudioStatus::BadEncoder;
  // DCE3.2 enables the HDMI block through the ATOM encoder table (AmdRadeonAtomEncoder).
  if (engine_ == AudioEngine::Dce32) return AudioStatus::Ok;
  const uint32_t offset = audio_encoder_offset(chip_, encoder);
  if (!on) {
    (void)registers_.update(kAfmtAudioPacketControl + offset, kAudioSampleSend, 0);
    registers_.write(kHdmiInfoframeControl0 + offset, 0);
    return AudioStatus::Ok;
  }
  if (sink_audio) {
    registers_.write(kHdmiInfoframeControl0 + offset, kAviInfoSend | kAviInfoCont | kAudioInfoSend | kAudioInfoCont);
    (void)registers_.update(kAfmtAudioPacketControl + offset, kAudioSampleSend, kAudioSampleSend);
  } else {
    registers_.write(kHdmiInfoframeControl0 + offset, kAviInfoSend | kAviInfoCont);
    (void)registers_.update(kAfmtAudioPacketControl + offset, kAudioSampleSend, 0);
  }
  return AudioStatus::Ok;
}

AudioStatus AmdRadeonAudio::dp_enable(uint32_t encoder, bool on, bool sink_audio) {
  if (engine_ != AudioEngine::Dce32 && engine_ != AudioEngine::Dce6) [[unlikely]] return AudioStatus::NotThisEngine;
  if (!encoder_valid(encoder)) [[unlikely]] return AudioStatus::BadEncoder;
  // DCE3.2's DisplayPort audio has no enable step of its own.
  if (engine_ == AudioEngine::Dce32) return AudioStatus::Ok;
  const uint32_t offset = audio_encoder_offset(chip_, encoder);
  if (on && sink_audio) {
    (void)registers_.update(kAfmtAudioPacketControl + offset, kAudioSampleSend, kAudioSampleSend);
    registers_.write(kDpSecTimestamp + offset, 1);
    registers_.write(kDpSecCntl + offset, kDpSecAspEnable | kDpSecAtpEnable | kDpSecAipEnable | kDpSecStreamEnable);
    return AudioStatus::Ok;
  }
  registers_.write(kDpSecCntl + offset, 0);
  (void)registers_.update(kAfmtAudioPacketControl + offset, kAudioSampleSend, 0);
  return AudioStatus::Ok;
}

}  // namespace hardware::amd_radeon
