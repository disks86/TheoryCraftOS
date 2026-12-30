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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;
using amd_display::AmdAudioDtoRoute;
using amd_display::AmdDisplayReg;
using amd_display::AmdDisplayStatus;

namespace {

// 12.2: endpoints and streams by chip (Chip order). Oland's stream count is not in the document: its two endpoints are taken as two
// streams (status file, open gaps).
constexpr AudioEndpointCounts kEndpointCounts[kChipCount] = {
    {6, 6},   // Tahiti
    {6, 6},   // Pitcairn
    {6, 6},   // Cape Verde
    {2, 2},   // Oland
    {0, 0},   // Hainan: no display engine
    {7, 6},   // Bonaire
    {7, 6},   // Hawaii
    {7, 4},   // Kaveri
    {3, 2},   // Kabini
    {3, 2},   // Mullins
};

// 12.2: the CEA-861 coding type of each descriptor register (0: left alone).
constexpr uint8_t kDescriptorCoding[kAudioDescriptorCount] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 10, 11, 12, 0, 14};

constexpr uint32_t kCodingLpcm = 1;

}  // namespace

AudioEndpointCounts audio_endpoint_counts(const ChipInfo& info) {
  const uint32_t index = static_cast<uint32_t>(info.chip);
  if (index >= kChipCount || !has_display(info)) [[unlikely]] return AudioEndpointCounts{};
  return kEndpointCounts[index];
}

uint32_t audio_dp_reference_divider(uint32_t code) {
  if (code >= 8 && code < 64) return (code - 8) * 25 + 200;
  if (code >= 64 && code < 96) return (code - 64) * 50 + 1600;
  if (code >= 96 && code < 128) return (code - 96) * 100 + 3200;
  return 0;
}

uint32_t audio_dp_dto_module(const ChipInfo& info, uint32_t reference_clock_khz, uint32_t dentist_dispclk_cntl) {
  if (!is_gfx7(info)) return reference_clock_khz;
  const uint32_t divider = audio_dp_reference_divider(g6::kDentistDispclkCntl_DentistDprefclkWdivider.take(dentist_dispclk_cntl));
  if (divider == 0) return reference_clock_khz;
  // 64-bit product (clock * 100 overflows 32 bits above 42.9 GHz); the divider is at least 200, so the result is at most half the clock.
  return static_cast<uint32_t>(uint64_t{reference_clock_khz} * 100 / divider);
}

uint8_t audio_descriptor_coding_type(uint32_t descriptor) {
  return descriptor < kAudioDescriptorCount ? kDescriptorCoding[descriptor] : 0;
}

uint32_t audio_descriptor_word(const EdidAudio::Info& sink, uint32_t descriptor) {
  const uint8_t coding = audio_descriptor_coding_type(descriptor);
  if (coding == 0) return 0;
  const uint32_t count = sink.sad_count < EdidAudio::kMaxSads ? sink.sad_count : EdidAudio::kMaxSads;
  uint32_t value = 0;
  uint32_t stereo = 0;
  int32_t best_channels = -1;
  for (uint32_t i = 0; i < count; ++i) {
    const Sad& sad = sink.sads[i];
    if (sad.format != coding) continue;
    if (static_cast<int32_t>(sad.channels) > best_channels) {
      best_channels = sad.channels;
      value = kDescriptorMaxChannels.place(sad.channels) | kDescriptorFrequencies.place(sad.freq) | kDescriptorByte2.place(sad.byte2);
    }
    stereo |= sad.freq;
  }
  if (best_channels < 0) return 0;
  if (coding == kCodingLpcm) value |= kDescriptorStereoFrequencies.place(stereo);
  return value;
}

uint32_t audio_speaker_word(uint32_t current, const EdidAudio::Info& sink, bool display_port) {
  constexpr driver::RegisterField speaker = g6::kAzF0CodecPinControlChannelSpeaker_SpeakerAllocation;
  constexpr driver::RegisterField hdmi = g6::kAzF0CodecPinControlChannelSpeaker_HdmiConnection;
  constexpr driver::RegisterField dp = g6::kAzF0CodecPinControlChannelSpeaker_DpConnection;
  const uint32_t allocation = sink.speaker_count != 0 ? sink.speaker_allocation : kAudioDefaultSpeakers;
  uint32_t value = current & ~(speaker.mask() | hdmi.mask() | dp.mask());
  value |= speaker.place(allocation);
  value |= display_port ? dp.mask() : hdmi.mask();
  return value;
}

uint32_t audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced) {
  const uint32_t scan = interlaced ? 1 : 0;
  if (!sink.latency_present[scan]) return 0;
  return g6::kAzF0CodecPinControlResponseLipsync_VideoLipsync.place(sink.video_latency[scan]) |
         g6::kAzF0CodecPinControlResponseLipsync_AudioLipsync.place(sink.audio_latency[scan]);
}

const char* audio_status_name(AudioStatus status) {
  switch (status) {
    case AudioStatus::Ok: return "ok";
    case AudioStatus::NoAudio: return "no audio endpoints";
    case AudioStatus::BadEncoder: return "no such encoder";
    case AudioStatus::BadEndpoint: return "no such endpoint";
    case AudioStatus::BadCrtc: return "no such CRTC";
    case AudioStatus::BadClock: return "clock of 0";
    case AudioStatus::NoEndpoint: return "no free connected endpoint";
    case AudioStatus::NotAssigned: return "encoder holds no endpoint";
    case AudioStatus::RegisterMissing: return "display register refused";
  }
  return "unknown";
}

AmdSiAudio::AmdSiAudio(AmdSiRegisterAccess& access, AmdSiDisplay& display, const ChipInfo& info)
    : access_(access),
      display_(display),
      info_(info),
      display_audio_(display.registers(), display_identity(info)),
      reg_index_base_(g6::kAzF0CodecEndpointIndex) {
  for (uint32_t& endpoint : encoder_endpoint_) endpoint = kNone;
  const AudioEndpointCounts counts = audio_endpoint_counts(info);
  dce6_ = !is_gfx7(info);
  const uint32_t afmt = display.ready() ? display.registers().instance_count(AmdDisplayReg::AfmtAudioSrcControl) : 0;
  encoders_ = afmt < kMaxAudioEncoders ? afmt : kMaxAudioEncoders;
  ready_ = display.ready() && counts.endpoints != 0 && encoders_ != 0 && display.registers().has(AmdDisplayReg::DccgAudioDtoSource);
  if (ready_) {
    endpoints_ = counts.endpoints;
    streams_ = counts.streams;
  } else {
    encoders_ = 0;
  }
}

uint32_t AmdSiAudio::read_locked(uint32_t endpoint, uint32_t index) {
  const uint32_t at = index_register(endpoint);
  access_.write(at, g6::kAzF0CodecEndpointIndex_AzEndpointRegIndex.place(index));
  return access_.read(at + (g6::kAzF0CodecEndpointData - g6::kAzF0CodecEndpointIndex));
}

void AmdSiAudio::write_locked(uint32_t endpoint, uint32_t index, uint32_t value) {
  const uint32_t at = index_register(endpoint);
  uint32_t select = g6::kAzF0CodecEndpointIndex_AzEndpointRegIndex.place(index);
  if (dce6_) select |= g6::kAzF0CodecEndpointIndex_AzEndpointRegWriteEn.mask();
  access_.write(at, select);
  access_.write(at + (g6::kAzF0CodecEndpointData - g6::kAzF0CodecEndpointIndex), value);
}

bool AmdSiAudio::endpoint_read(uint32_t endpoint, uint32_t index, uint32_t* value) {
  if (endpoint >= endpoints_ || !value) [[unlikely]] return false;
  kernel::ScopedMutex guard(endpoint_lock_);
  *value = read_locked(endpoint, index);
  return true;
}

bool AmdSiAudio::endpoint_write(uint32_t endpoint, uint32_t index, uint32_t value) {
  if (endpoint >= endpoints_) [[unlikely]] return false;
  kernel::ScopedMutex guard(endpoint_lock_);
  write_locked(endpoint, index, value);
  return true;
}

bool AmdSiAudio::endpoint_connected(uint32_t endpoint) {
  uint32_t value = 0;
  if (!endpoint_read(endpoint, g6::kAzF0CodecPinControlResponseConfigurationDefault, &value)) [[unlikely]] return false;
  return g6::kAzF0CodecPinControlResponseConfigurationDefault_PortConnectivity.take(value) != kPortConnectivityNone;
}

void AmdSiAudio::set_enabled_locked(uint32_t endpoint, bool on) {
  constexpr driver::RegisterField enabled = g6::kAzF0CodecPinControlHotPlugControl_AudioEnabled;
  kernel::ScopedMutex guard(endpoint_lock_);
  const uint32_t current = read_locked(endpoint, g6::kAzF0CodecPinControlHotPlugControl);
  const uint32_t wanted = on ? current | enabled.mask() : current & ~enabled.mask();
  write_locked(endpoint, g6::kAzF0CodecPinControlHotPlugControl, wanted);
}

void AmdSiAudio::disable_all() {
  kernel::ScopedMutex guard(assign_lock_);
  for (uint32_t& endpoint : encoder_endpoint_) endpoint = kNone;
  for (uint32_t endpoint = 0; endpoint < endpoints_; ++endpoint) set_enabled_locked(endpoint, false);
}

AudioStatus AmdSiAudio::init() {
  if (!ready_) [[unlikely]] return AudioStatus::NoAudio;
  disable_all();
  return AudioStatus::Ok;
}

void AmdSiAudio::shutdown() {
  if (!ready_) return;
  disable_all();
}

AudioStatus AmdSiAudio::attach(uint32_t encoder, uint32_t* endpoint_out) {
  if (!ready_) [[unlikely]] return AudioStatus::NoAudio;
  if (encoder >= encoders_) [[unlikely]] return AudioStatus::BadEncoder;
  kernel::ScopedMutex guard(assign_lock_);
  uint32_t chosen = encoder_endpoint_[encoder];
  if (chosen == kNone) {
    uint32_t held = 0;   // bit n: endpoint n belongs to an encoder
    for (const uint32_t endpoint : encoder_endpoint_) held |= endpoint != kNone ? 1u << endpoint : 0u;
    for (uint32_t endpoint = 0; endpoint < endpoints_ && chosen == kNone; ++endpoint) {
      if ((held >> endpoint) & 1) continue;
      uint32_t value = 0;
      {
        kernel::ScopedMutex pair(endpoint_lock_);
        value = read_locked(endpoint, g6::kAzF0CodecPinControlResponseConfigurationDefault);
      }
      if (g6::kAzF0CodecPinControlResponseConfigurationDefault_PortConnectivity.take(value) != kPortConnectivityNone) chosen = endpoint;
    }
    if (chosen == kNone) [[unlikely]] return AudioStatus::NoEndpoint;
    encoder_endpoint_[encoder] = chosen;
  }
  set_enabled_locked(chosen, true);
  if (endpoint_out) *endpoint_out = chosen;
  return AudioStatus::Ok;
}

AudioStatus AmdSiAudio::detach(uint32_t encoder) {
  if (!ready_) [[unlikely]] return AudioStatus::NoAudio;
  if (encoder >= encoders_) [[unlikely]] return AudioStatus::BadEncoder;
  kernel::ScopedMutex guard(assign_lock_);
  const uint32_t endpoint = encoder_endpoint_[encoder];
  if (endpoint == kNone) return AudioStatus::Ok;
  set_enabled_locked(endpoint, false);
  encoder_endpoint_[encoder] = kNone;
  return AudioStatus::Ok;
}

uint32_t AmdSiAudio::endpoint_of(uint32_t encoder) const {
  if (encoder >= encoders_) [[unlikely]] return kNone;
  kernel::ScopedMutex guard(assign_lock_);
  return encoder_endpoint_[encoder];
}

AudioStatus AmdSiAudio::set_enabled(uint32_t encoder, bool on) {
  if (!ready_) [[unlikely]] return AudioStatus::NoAudio;
  if (encoder >= encoders_) [[unlikely]] return AudioStatus::BadEncoder;
  kernel::ScopedMutex guard(assign_lock_);
  const uint32_t endpoint = encoder_endpoint_[encoder];
  if (endpoint == kNone) [[unlikely]] return AudioStatus::NotAssigned;
  set_enabled_locked(endpoint, on);
  return AudioStatus::Ok;
}

AudioStatus AmdSiAudio::program(const AudioStream& stream, const EdidAudio::Info& sink) {
  if (!ready_) [[unlikely]] return AudioStatus::NoAudio;
  if (stream.encoder >= encoders_) [[unlikely]] return AudioStatus::BadEncoder;
  if (stream.crtc >= display_.crtc_count()) [[unlikely]] return AudioStatus::BadCrtc;
  const uint32_t source_clock = stream.display_port ? stream.dp_reference_clock_khz : stream.pixel_clock_khz;
  if (source_clock == 0) [[unlikely]] return AudioStatus::BadClock;
  const uint32_t endpoint = endpoint_of(stream.encoder);
  if (endpoint == kNone) [[unlikely]] return AudioStatus::NotAssigned;

  // Routing: the encoder's AFMT takes its samples from the endpoint.
  if (display_audio_.route_endpoint(stream.encoder, endpoint) != AmdDisplayStatus::Ok) [[unlikely]] return AudioStatus::RegisterMissing;

  // The sink's capabilities.
  {
    kernel::ScopedMutex guard(endpoint_lock_);
    const uint32_t speaker = read_locked(endpoint, g6::kAzF0CodecPinControlChannelSpeaker);
    write_locked(endpoint, g6::kAzF0CodecPinControlChannelSpeaker, audio_speaker_word(speaker, sink, stream.display_port));
    write_locked(endpoint, g6::kAzF0CodecPinControlResponseLipsync, audio_lipsync_word(sink, stream.interlaced));
    for (uint32_t descriptor = 0; descriptor < kAudioDescriptorCount; ++descriptor) {
      if (audio_descriptor_coding_type(descriptor) == 0) continue;
      write_locked(endpoint, g6::kAzF0CodecPinControlAudioDescriptor0 + descriptor, audio_descriptor_word(sink, descriptor));
    }
  }

  // The audio clock: the DTO source with the CRTC, then the DTO's phase and module.
  const AmdAudioDtoRoute route = stream.display_port ? AmdAudioDtoRoute::DisplayPort : AmdAudioDtoRoute::Hdmi;
  if (display_audio_.select_dto(stream.crtc, route) != AmdDisplayStatus::Ok) [[unlikely]] return AudioStatus::RegisterMissing;
  if (!stream.display_port) {
    access_.write(g6::kDccgAudioDto0Phase, kAudioDtoPhase);
    access_.write(g6::kDccgAudioDto0Module, stream.pixel_clock_khz);
  } else if (dce6_) {
    access_.write(g6::kDccgAudioDto1Phase, kAudioDtoPhase);
    access_.write(g6::kDccgAudioDto1Module, stream.dp_reference_clock_khz);
  } else {
    const uint32_t module = audio_dp_dto_module(info_, stream.dp_reference_clock_khz, access_.read(g6::kDentistDispclkCntl));
    access_.write(kDce8AudioDto1Phase, kAudioDtoPhase);
    access_.write(kDce8AudioDto1Module, module);
  }
  return AudioStatus::Ok;
}

}  // namespace hardware::amd_si
