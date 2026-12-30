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

// The HDMI / DisplayPort audio endpoints of DCE 6 and DCE 8 (docs/Hardware/AMD/SouthernSeaIslands.md section 12.2): the endpoints of
// the GPU's Azalia function as the display engine programs them.
//   - endpoint i's index/data pair at 0x5E00 + 0x18 * i (index bits 7:0, on DCE 6 AZ_ENDPOINT_REG_WRITE_EN with every write);
//   - pin discovery (connected unless PORT_CONNECTIVITY reads 1), each digital encoder given the first connected endpoint no other
//     encoder holds, enabled and disabled with AUDIO_ENABLED;
//   - routing (AFMT_AUDIO_SRC_SELECT of the encoder, through the DisplayCore unit's AmdDisplayAudio over the DCE map);
//   - the sink's capabilities from its EDID (hardware::EdidAudio::Info): speaker allocation with the HDMI / DP connection, lip-sync,
//     the 12 audio descriptors the drivers write;
//   - the audio clock: DTO0 for HDMI (phase 24000, module = pixel clock in kHz), DTO1 for DisplayPort (phase 24000, module = the DP
//     reference clock, on DCE 8 first scaled by 100 / the DENTIST_DPREFCLK_WDIVIDER divider), the DTO source with the CRTC.
// The info frames, ACR and channel status of DisplayCore.md 12.11 are the mode set's (I1d), through the DisplayCore classes.
//
// The class takes the sink as parsed by EdidAudio (the caller reads the EDID); it never parses one itself, so the kernel images that do
// not carry EdidAudio.cpp link it all the same.
//
// Locking: the assignment table is guarded by assign_lock_, the index/data pairs by endpoint_lock_ (taken inside assign_lock_ where
// both are needed, never the other way round). Calls for one encoder (program, set_enabled) are serialised by the caller's mode-set
// lock for that encoder; different encoders may be programmed from different threads.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// 12.2: the endpoint pairs.
inline constexpr uint32_t kMaxAudioEndpoints = 7;
inline constexpr uint32_t kMaxAudioEncoders = 7;
inline constexpr uint32_t kAudioEndpointStride = 0x18;
inline constexpr uint32_t kAudioDescriptorCount = 14;       // AUDIO_DESCRIPTOR0..13
inline constexpr uint32_t kAudioDtoPhase = 24000;
inline constexpr uint32_t kAudioDefaultSpeakers = 5;        // no speaker allocation block in the EDID
inline constexpr uint32_t kPortConnectivityNone = 1;        // PORT_CONNECTIVITY: no physical connection
// 12.2: DCE 8 moved the DTO1 pair (DCE 6 keeps it at the Registers companion's 0x05C0 / 0x05C4).
inline constexpr uint32_t kDce8AudioDto1Phase = 0x05B8;
inline constexpr uint32_t kDce8AudioDto1Module = 0x05BC;
// 12.2: the fields of AUDIO_DESCRIPTORn.
inline constexpr driver::RegisterField kDescriptorMaxChannels{0, 3};
inline constexpr driver::RegisterField kDescriptorFrequencies{8, 8};
inline constexpr driver::RegisterField kDescriptorByte2{16, 8};
inline constexpr driver::RegisterField kDescriptorStereoFrequencies{24, 8};

// 12.2: the endpoints and streams of a chip (0 / 0 on Hainan, which has no display engine).
struct AudioEndpointCounts {
  uint8_t endpoints = 0;
  uint8_t streams = 0;
};
AudioEndpointCounts audio_endpoint_counts(const ChipInfo& info);

// 12.2: DENTIST_DPREFCLK_WDIVIDER decoded (8..63: (d - 8) * 25 + 200, 64..95: (d - 64) * 50 + 1600, 96..127: (d - 96) * 100 + 3200,
// anything else 0: no scaling). The divider is in hundredths.
uint32_t audio_dp_reference_divider(uint32_t code);
// The DisplayPort DTO1 module: the reference clock, on DCE 8 scaled by 100 / divider when the divider is not 0.
uint32_t audio_dp_dto_module(const ChipInfo& info, uint32_t reference_clock_khz, uint32_t dentist_dispclk_cntl);

// 12.2: the coding type (CEA-861: 1 LPCM .. 14 WMA Pro) of descriptor register n, or 0 for the two the drivers leave alone (8: one-bit
// audio, 12: DST) and for n beyond 13.
uint8_t audio_descriptor_coding_type(uint32_t descriptor);
// 12.2: the word for descriptor n from the sink's short audio descriptors: of those of n's coding type, the one with the most channels
// (the first of equals) gives MAX_CHANNELS, SUPPORTED_FREQUENCIES and byte 2; descriptor 0 (LPCM) also gets SUPPORTED_FREQUENCIES_STEREO,
// every LPCM descriptor's rates. 0 when the sink has none of that type.
uint32_t audio_descriptor_word(const EdidAudio::Info& sink, uint32_t descriptor);
// 12.2: PIN_CONTROL_CHANNEL_SPEAKER from its current value: SPEAKER_ALLOCATION from the EDID's speaker block (5 without one) and
// HDMI_CONNECTION or DP_CONNECTION; the other bits kept.
uint32_t audio_speaker_word(uint32_t current, const EdidAudio::Info& sink, bool display_port);
// 12.2: PIN_CONTROL_RESPONSE_LIPSYNC: the EDID's video and audio latency of the mode's scan (the interlaced pair for interlaced
// modes); 0 (invalid) when the EDID gives none for it.
uint32_t audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced);

enum class AudioStatus : uint8_t {
  Ok,
  NoAudio,          // the chip has no display engine, or the DisplayCore map lacks the AFMT / DTO registers
  BadEncoder,       // no such AFMT block
  BadEndpoint,      // no such endpoint
  BadCrtc,          // no such CRTC
  BadClock,         // a pixel or reference clock of 0
  NoEndpoint,       // every connected endpoint is held by another encoder (or none is connected)
  NotAssigned,      // the encoder holds no endpoint
  RegisterMissing,  // the DisplayCore map refused a write (nothing after it was written)
};
const char* audio_status_name(AudioStatus status);

// One encoder's audio stream at a mode set.
struct AudioStream {
  uint32_t encoder = 0;                  // the DIG / AFMT block
  uint32_t crtc = 0;                     // the CRTC driving it
  bool display_port = false;             // DisplayPort (else HDMI)
  bool interlaced = false;
  uint32_t pixel_clock_khz = 0;          // HDMI: DTO0's module
  uint32_t dp_reference_clock_khz = 0;   // DisplayPort: DTO1's module before the DCE 8 scaling
};

class AmdSiAudio {
 public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;

  AmdSiAudio(AmdSiRegisterAccess& access, AmdSiDisplay& display, const ChipInfo& info);
  AmdSiAudio(const AmdSiAudio&) = delete;
  AmdSiAudio& operator=(const AmdSiAudio&) = delete;
  ~AmdSiAudio() = default;

  // The display engine is usable and the DisplayCore map has the AFMT blocks and the DTO source.
  bool ready() const { return ready_; }
  uint32_t endpoint_count() const { return endpoints_; }
  uint32_t stream_count() const { return streams_; }
  uint32_t encoder_count() const { return encoders_; }

  // Endpoint registers through the index/data pair (under the endpoint lock). False for an endpoint the chip does not have (nothing
  // accessed).
  [[nodiscard]] bool endpoint_read(uint32_t endpoint, uint32_t index, uint32_t* value);
  [[nodiscard]] bool endpoint_write(uint32_t endpoint, uint32_t index, uint32_t value);
  // PORT_CONNECTIVITY is not 1 (false for an endpoint the chip does not have).
  [[nodiscard]] bool endpoint_connected(uint32_t endpoint);

  // At start and on resume: every endpoint's AUDIO_ENABLED cleared, no encoder holding one.
  [[nodiscard]] AudioStatus init();
  // At stop and suspend: the same; a chip that is not ready is left alone.
  void shutdown();

  // A sink with audio appeared on the encoder: it takes the first connected endpoint no other encoder holds (the one it already holds
  // stays), and the endpoint is enabled. `endpoint` (optional) receives the number.
  [[nodiscard]] AudioStatus attach(uint32_t encoder, uint32_t* endpoint = nullptr);
  // The sink went away or has no audio: the endpoint is disabled and given back. Ok also when the encoder held none.
  [[nodiscard]] AudioStatus detach(uint32_t encoder);
  // The endpoint the encoder holds, or kNone.
  uint32_t endpoint_of(uint32_t encoder) const;

  // The mode set of one encoder's audio (12.2): AFMT_AUDIO_SRC_SELECT = its endpoint, the speaker allocation, lip-sync and the 12
  // descriptors from the sink, then the DTO source, phase and module. Every argument is checked before anything is written. The encoder
  // must hold an endpoint (attach()).
  [[nodiscard]] AudioStatus program(const AudioStream& stream, const EdidAudio::Info& sink);
  // AUDIO_ENABLED of the encoder's endpoint.
  [[nodiscard]] AudioStatus set_enabled(uint32_t encoder, bool on);

 private:
  uint32_t index_register(uint32_t endpoint) const { return reg_index_base_ + kAudioEndpointStride * endpoint; }
  uint32_t read_locked(uint32_t endpoint, uint32_t index);
  void write_locked(uint32_t endpoint, uint32_t index, uint32_t value);
  void set_enabled_locked(uint32_t endpoint, bool on);
  void disable_all();

  AmdSiRegisterAccess& access_;
  AmdSiDisplay& display_;
  const ChipInfo& info_;
  amd_display::AmdDisplayAudio display_audio_;
  uint32_t reg_index_base_;
  uint32_t endpoints_ = 0, streams_ = 0, encoders_ = 0;
  bool dce6_ = false;
  bool ready_ = false;

  mutable kernel::Mutex assign_lock_;
  uint32_t encoder_endpoint_[kMaxAudioEncoders];
  kernel::Mutex endpoint_lock_;
};

}  // namespace hardware::amd_si
