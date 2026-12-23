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

// HDMI and DisplayPort audio of the radeon driver (docs/Hardware/AMD/RadeonKmsCore.Platform.md section 3): which engine drives which
// chip, the audio pins and their endpoint index/data access, the DCE3.2 and DCE6/DCE8 sets (sink capabilities, speaker allocation,
// lip-sync, audio DTO, VBI and audio packets, deep colour, ACR, pin select, AVI infoframe, mute), the mode-set order of HDMI with and
// without audio and of DisplayPort, the ACR N/CTS values, and enabling: the pin follows hot-plug, the HDMI or DisplayPort interface
// follows DPMS.
//
// The R600 set (DCE2, DCE3.0) and the DCE4 set (Evergreen, Northern Islands) are the family units' (R600R700.md 12.3,
// EvergreenNorthernIslands.md 12.6); for those chips this class answers NotThisEngine and writes nothing. The ACR helpers are shared by
// all of them.
//
// Register addresses: DCE3.2 from R600R700.Registers.md (r600d.h), DCE6/DCE8 from DisplayCore.RegistersDce.md (dword offsets * 4) and
// EvergreenNorthernIslands.Registers.md (the DP secondary-stream registers), the DTO and endpoint registers from Platform section 3.
//
// Calls for one encoder run under the caller's mode-set lock for it. The pin table and the endpoint index/data pair are shared by all
// encoders: each has its own kernel::Mutex here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

namespace audio_reg {
// Endpoint access (DCE6 and DCE8): index register (bits 7:0, WRITE_EN bit 8) and data register, plus the pin's offset.
inline constexpr uint32_t kEndpointIndex = 0x5e00, kEndpointData = 0x5e04, kEndpointWriteEnable = 1u << 8;
inline constexpr uint32_t kPinStride = 0x18;
// Endpoint registers (indexes).
inline constexpr uint32_t kChannelSpeaker = 0x25, kDescriptor0 = 0x28, kLipsync = 0x37, kHotPlugControl = 0x54, kConfigurationDefault = 0x56;
inline constexpr uint32_t kSpeakerMask = 0x7f, kHdmiConnection = 1u << 16, kDpConnection = 1u << 17;
inline constexpr uint32_t kAudioEnabled = 1u << 31;
inline constexpr uint32_t kPortConnectivityShift = 30, kPortConnectivityNone = 1;
// DCE3.2 direct registers.
inline constexpr uint32_t kDce32Speaker = 0x71bc, kDce32Descriptor0 = 0x71c8;
inline constexpr uint32_t kDce32HotPlugControl = 0x7300, kDce32PinsEnabled = 0xfu << 24;     // PIN0..3_AUDIO_ENABLED
inline constexpr uint32_t kDce32Dto0Phase = 0x0514, kDce32Dto0Module = 0x0518, kDce32Dto0Cntl = 0x0520;
inline constexpr uint32_t kDce32Dto1Phase = 0x0524, kDce32Dto1Module = 0x0528, kDce32Dto1Cntl = 0x0530, kDce32DtoSelect = 0x0534;
inline constexpr uint32_t kDce32WallclockMask = 0x7;
inline constexpr uint32_t kDce32BlockStride = 0x400;      // HDMI1 at 0x7800
inline constexpr uint32_t kDce32AudioPacketControl = 0x7408, kDce32AcrPacketControl = 0x740c, kDce32VbiPacketControl = 0x7410,
                          kDce32InfoframeControl0 = 0x7414, kDce32InfoframeControl1 = 0x7418, kDce32Gc = 0x7428,
                          kDce32AviInfo0 = 0x7454, kDce32Acr32_0 = 0x74ac, kDce32AfmtAudioPacketControl = 0x7604;
// DCE6 and DCE8 per-encoder registers (add the encoder's AFMT offset).
inline constexpr uint32_t kHdmiControl = 0x7030, kHdmiAudioPacketControl = 0x7038, kHdmiAcrPacketControl = 0x703c,
                          kHdmiVbiPacketControl = 0x7040, kHdmiInfoframeControl0 = 0x7044, kHdmiInfoframeControl1 = 0x7048,
                          kHdmiGc = 0x7058, kAfmtAudioPacketControl2 = 0x705c, kAfmtAviInfo0 = 0x7084, kHdmiAcr32_0 = 0x70dc,
                          kAfmt60958_0 = 0x7104, kAfmt60958_1 = 0x7108, kAfmt60958_2 = 0x7120, kAfmtAudioPacketControl = 0x712c,
                          kAfmtInfoframeControl0 = 0x7134, kAfmtAudioSrcControl = 0x713c;
inline constexpr uint32_t kDpSecCntl = 0x7280, kDpSecTimestamp = 0x72a4;
inline constexpr uint32_t kDtoSource = 0x05ac, kDto0Phase = 0x05b0, kDto0Module = 0x05b4, kDto1Phase = 0x05c0, kDto1Module = 0x05c4,
                          kDce8Dto1Phase = 0x05b8, kDce8Dto1Module = 0x05bc, kDtoSelectDto1 = 0x10, kDentistDispclkCntl = 0x0490;
// Fields shared by both generations' HDMI blocks.
inline constexpr uint32_t kGcAvmute = 1u << 0;
inline constexpr uint32_t kVbiNullSend = 1u << 0, kVbiGcSend = 1u << 4, kVbiGcCont = 1u << 5;
inline constexpr uint32_t kAcrSource = 1u << 8, kAcrAutoSend = 1u << 12, kAcrCtsShift = 12, kAcrCtsMask = 0xfffff000u, kAcrNMask = 0xfffff;
inline constexpr uint32_t kAudioDelayMask = 0x30, kAudioDelayOne = 1u << 4, kPacketsPerLineMask = 0x1f0000, kPacketsPerLineThree = 3u << 16;
inline constexpr uint32_t kAviInfoSend = 1u << 0, kAviInfoCont = 1u << 1, kAudioInfoSend = 1u << 4, kAudioInfoCont = 1u << 5;
inline constexpr uint32_t kAviInfoLineMask = 0x3f, kAviInfoLineTwo = 2, kAudioInfoLineMask = 0x3f00, kAudioInfoLineTwo = 2u << 8;
inline constexpr uint32_t kAudioSampleSend = 1u << 0, kResetFifoWhenAudioDis = 1u << 11, kCsUpdate = 1u << 26;
inline constexpr uint32_t kAudioInfoUpdate = 1u << 7;
inline constexpr uint32_t kDeepColorEnable = 1u << 24, kDeepColorDepthShift = 28, kDeepColorDepthMask = 3u << 28;
inline constexpr uint32_t kDpSecStreamEnable = 1u << 0, kDpSecAspEnable = 1u << 4, kDpSecAtpEnable = 1u << 8, kDpSecAipEnable = 1u << 12;
}  // namespace audio_reg

// 3.1: the function set that drives a chip's audio.
enum class AudioEngine : uint8_t { None, R600, Dce32, Dce4, Dce6 };
AudioEngine audio_engine(const AmdRadeonChip& chip);
const char* audio_engine_name(AudioEngine engine);
bool audio_dp_supported(AudioEngine engine);
// 3.1: the audio pins (endpoints) of the chip; 0 without audio.
uint32_t audio_pin_count(const AmdRadeonChip& chip);
// The encoder (AFMT/HDMI) blocks this class drives: 2 on DCE3.2, 6 on DCE6, 7 on DCE8.
uint32_t audio_encoder_count(const AmdRadeonChip& chip);
// The byte offset of encoder `encoder`'s AFMT/HDMI registers (DCE3.2: 0 or 0x400; DCE6/DCE8: the DIG block offsets).
uint32_t audio_encoder_offset(const AmdRadeonChip& chip, uint32_t encoder);

// 3.5: N and CTS for 32, 44.1 and 48 kHz audio at a pixel clock (the radeon table for its ten clocks, else the reduced fraction scaled
// up so that N is at least 128 * fs / 1000). `n_out_of_range[i]` is the driver's warning (N outside 128 * fs / 1500 to / 300).
struct AudioAcr {
  uint32_t n[3] = {}, cts[3] = {};       // [0] 32 kHz, [1] 44.1 kHz, [2] 48 kHz
  bool n_out_of_range[3] = {};
  bool from_table = false;
};
AudioAcr audio_acr(uint32_t clock_khz);

// 3.2: the DCE3.2 audio DTO for a clock.
struct Dce32AudioDto {
  uint32_t phase = 0, wallclock_ratio = 0;
};
Dce32AudioDto dce32_audio_dto(uint32_t clock_khz);
// 3.3: the DCE8 DP reference divider code (DENTIST_DISPCLK_CNTL bits 30:24) decoded; 0 for an unused code.
uint32_t audio_dfs_divider(uint32_t code);
// 3.2/3.3: one audio descriptor word for coding type `coding_type` from the sink's SADs (max channels, frequencies and byte 2 of the
// SAD with the most channels; for PCM the union of every PCM SAD's frequencies as the stereo frequencies).
uint32_t audio_descriptor_word(const EdidAudio::Info& sink, uint8_t coding_type);
// The coding types of the descriptor registers 0 to 13 (0: a register the driver leaves alone: 8 and 12).
uint8_t audio_descriptor_coding_type(uint32_t index);
// 3.3: the speaker allocation word from the current one (HDMI or DP connection; default speakers 5 without an allocation block).
uint32_t audio_speaker_word(uint32_t current, const EdidAudio::Info& sink, bool dp);
// 3.3: the lip-sync word (video latency bits 7:0, audio 15:8) for a progressive or interlaced mode; 0 when the sink reports none.
uint32_t audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced);

enum class AudioStatus : uint8_t {
  Ok,
  NotThisEngine,   // the chip's audio is the R600 or DCE4 set (a family unit's), or it has none
  BadEncoder,      // no such AFMT/HDMI block
  BadCrtc,
  BadPin,
  NoPin,           // no connected pin: the video parts were set, the audio parts were not
  BadInfoframe,    // the AVI infoframe is shorter than 17 bytes or not an AVI frame
  NoDpAudio,       // DisplayPort on an engine without DP audio
};
const char* audio_status_name(AudioStatus status);

struct AudioModeSet {
  uint32_t encoder = 0;          // the DIG/AFMT block
  uint32_t crtc = 0;             // the CRTC driving it
  bool dp = false;               // DisplayPort (else HDMI)
  bool sink_audio = false;       // the sink's EDID reports audio
  uint32_t clock_khz = 0;        // the mode's pixel clock (HDMI)
  uint32_t dp_vco_frequency = 0; // the DP VCO frequency of the clock info (DisplayPort; the DTO gets it * 10)
  uint32_t bpc = 8;              // the CRTC's bits per colour (deep colour on DCE6/8; ACR source)
  bool interlaced = false;
  ConstByteView avi;             // the packed AVI infoframe: header (type, version, length), checksum, 13 data bytes
};

class AmdRadeonAudio {
 public:
  static constexpr uint32_t kMaxEncoders = 7, kMaxPins = 7, kNoPin = 0xffffffffu;

  explicit AmdRadeonAudio(AmdRadeonRegisterAccess& registers);
  AmdRadeonAudio(const AmdRadeonAudio&) = delete;
  AmdRadeonAudio& operator=(const AmdRadeonAudio&) = delete;

  AudioEngine engine() const { return engine_; }
  uint32_t pin_count() const { return pins_; }

  // DCE6/DCE8 endpoint registers (under the endpoint lock). Out-of-range pins read 0 and write nothing.
  uint32_t endpoint_read(uint32_t pin, uint32_t index);
  void endpoint_write(uint32_t pin, uint32_t index, uint32_t value);
  // A pin whose port connectivity is not 1 ("no physical connection"). DCE3.2's single pin is always connected.
  bool pin_connected(uint32_t pin);

  // 3.6 at start: every pin disabled, no encoder holding one.
  [[nodiscard]] AudioStatus init();
  // 3.6 on hot-plug detection: a sink with audio takes a pin (the first connected pin no other encoder uses, else the last connected
  // one, shared) and enables it; anything else gives the pin back, disabling it only when no other encoder still uses it.
  [[nodiscard]] AudioStatus detect(uint32_t encoder, bool sink_with_audio);
  uint32_t pin_of(uint32_t encoder) const;

  // 3.4: the mode set of one encoder.
  [[nodiscard]] AudioStatus mode_set(const AudioModeSet& mode, const EdidAudio::Info& sink);
  // DPMS of the HDMI interface (DCE6/8: the infoframe sends and audio samples; DCE3.2 does this in the ATOM encoder table, so nothing
  // is written there) and of the DisplayPort secondary stream (DCE6/8).
  [[nodiscard]] AudioStatus hdmi_enable(uint32_t encoder, bool on, bool sink_audio);
  [[nodiscard]] AudioStatus dp_enable(uint32_t encoder, bool on, bool sink_audio);

 private:
  bool encoder_valid(uint32_t encoder) const { return encoder < encoders_; }
  void set_pin_enabled(uint32_t pin, bool on);
  void write_speaker(const AudioModeSet& mode, const EdidAudio::Info& sink, uint32_t pin);
  void write_descriptors(const EdidAudio::Info& sink, uint32_t pin);
  void write_dto(const AudioModeSet& mode, uint32_t clock_khz);
  void write_acr(uint32_t offset, uint32_t clock_khz, uint32_t bpc);
  void write_audio_packet(uint32_t offset);
  void write_avi(uint32_t offset, ConstByteView avi);
  void write_color_depth(uint32_t offset, uint32_t bpc);
  void set_mute(uint32_t offset, bool mute);

  AmdRadeonRegisterAccess& registers_;
  AmdRadeonChip chip_;
  AudioEngine engine_;
  uint32_t pins_, encoders_;
  kernel::Mutex endpoint_lock_;
  mutable kernel::Mutex pin_lock_;
  uint32_t encoder_pin_[kMaxEncoders];
};

}  // namespace hardware::amd_radeon
