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

// HDMI and DisplayPort audio of docs/Hardware/AMD/EvergreenNorthernIslands.md 12.6: the DCE4 set (Evergreen discrete, the DCE4.1
// IGPs Palm/Sumo/Sumo2, the DCE5 chips Barts .. Cayman) programmed here, register by register: the audio clock DTOs, the audio clock
// regeneration (N/CTS), the AVI infoframe with its quantization range, the audio packet set-up, the VBI packets and deep colour, the HDMI
// and DisplayPort enables, mute, and the ELD on the single Azalia pin (speaker allocation, lip sync, the short audio descriptors) with
// its hot-plug enable.
//
// Aruba (DCE6.1) uses the DCE6 audio code, whose pins sit behind the endpoint index/data pair; 12.6 points to SouthernSeaIslands.md for
// it, and RadeonKmsCore's AmdRadeonAudio implements that set, so this class hands every Aruba call to it.
//
// Reused from RadeonKmsCore (the same rules as 12.6): the ACR table and computation (`audio_acr`), the DTO phase rule
// (`dce32_audio_dto`), the DFS divider decode (`audio_dfs_divider`) and the speaker-allocation word (`audio_speaker_word`). The audio
// descriptor and lip-sync words follow 12.6 here, because RadeonKmsCore's helpers follow a different rule (see the status file).
//
// Calls for one encoder run under the caller's mode-set lock for it. The pin's enable is shared by every encoder: its own mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

using amd_radeon::AudioStatus;

// 12.6: the encoder's output colour conversion, which sets the AVI quantization range.
enum class AudioOutputCsc : uint8_t {
  Bypass,   // the frame's range is left as the helper packed it (default)
  TvRgb,    // limited range
  PcRgb,    // full range
};

struct AmdEvergreenAudioMode {
  uint32_t encoder = 0;            // the DIG/AFMT block (0 .. afmt_block_count() - 1)
  uint32_t crtc = 0;               // the CRTC driving it (0 .. crtc_count() - 1)
  bool dp = false;                 // DisplayPort (else HDMI)
  bool sink_audio = false;         // the sink's EDID reports audio
  uint32_t clock_khz = 0;          // the mode's pixel clock (HDMI DTO and ACR)
  uint32_t dp_clock_khz = 0;       // DisplayPort: the link clock in kHz (162000, 270000, 540000): the DTO module on the DCE4 set
  uint32_t dp_vco_frequency = 0;   // DisplayPort on Aruba: the DP VCO frequency of the clock info (the DCE6 set uses it * 10)
  uint32_t bpc = 8;                // the CRTC's bits per colour: deep colour (10, 12) and the ACR source
  bool interlaced = false;         // picks the interlaced lip-sync pair
  AudioOutputCsc csc = AudioOutputCsc::Bypass;
  ConstByteView avi;               // the packed AVI infoframe: type 0x82, version, length 13, checksum, PB1 .. PB13 (17 bytes; more is ignored)
};

namespace audio {
inline constexpr uint32_t kAviBytes = 17, kAviType = 0x82, kAviLength = 13;
inline constexpr uint32_t kDescriptors = 14;
inline constexpr uint32_t kDtoPhaseDp = 24000;
inline constexpr uint32_t kLink162Khz = 162000;
inline constexpr uint32_t kNBaseMultiple162 = 3, kNBaseMultipleOther = 5;
inline constexpr uint32_t kSpeakersStereo = 5;
inline constexpr uint32_t kLatencyAbsent = 255;
}  // namespace audio

// 12.6: the descriptor register value for CEA coding type `coding_type` (1 PCM .. 14 WMA Pro): of the sink's descriptors of that type,
// the one with the most channels (the first of equals) gives MAX_CHANNELS, SUPPORTED_FREQUENCIES and DESCRIPTOR_BYTE_2; for PCM the
// frequency masks of every PCM descriptor are ORed into SUPPORTED_FREQUENCIES_STEREO. 0 when the sink has none of that type.
uint32_t dce4_audio_descriptor_word(const EdidAudio::Info& sink, uint8_t coding_type);
// The CEA coding type of descriptor register `index` (0 .. 13); 0 for 8 and 12 (not written) and out of range.
uint8_t dce4_audio_descriptor_coding_type(uint32_t index);
// 12.6: RESPONSE_LIPSYNC: video latency bits 7:0, audio latency bits 15:8 of the progressive or interlaced pair, 255/255 when absent.
uint32_t dce4_audio_lipsync_word(const EdidAudio::Info& sink, bool interlaced);
// 12.6: the AVI infoframe's quantization range (PB3 bits 3:2: limited for TV RGB, full for PC RGB, untouched when bypassed) and a new
// checksum. False (nothing changed) for a frame that is not 17 bytes of AVI with length 13 and a valid checksum.
[[nodiscard]] bool avi_set_quantization(ByteView frame, AudioOutputCsc csc);
// The checksum test of a packed infoframe: every byte of header, checksum and payload sums to 0 modulo 256.
bool avi_valid(ConstByteView frame);

class AmdEvergreenAudio {
 public:
  explicit AmdEvergreenAudio(AmdEvergreenHardware& hw);
  AmdEvergreenAudio(const AmdEvergreenAudio&) = delete;
  AmdEvergreenAudio& operator=(const AmdEvergreenAudio&) = delete;

  // Aruba: the DCE6 set of RadeonKmsCore; every other chip: the DCE4 set of this class.
  bool dce6_set() const { return hw_.chip.dce6(); }
  uint32_t encoder_count() const { return hw_.chip.afmt_block_count(); }

  // At start: the pin disabled, no encoder holding it.
  [[nodiscard]] AudioStatus init();
  // Hot-plug: a sink with audio enables the pin (AZ_HOT_PLUG_CONTROL: AUDIO_ENABLED and PIN0..3_AUDIO_ENABLED); the pin is disabled when
  // the last encoder with an audio sink loses it.
  [[nodiscard]] AudioStatus detect(uint32_t encoder, bool sink_with_audio);
  bool pin_enabled_for(uint32_t encoder) const;

  // 12.6, the mode set of one encoder. HDMI with audio: mute, the ELD, the DTO, the VBI packets, deep colour, ACR, the audio packets,
  // the AVI infoframe, unmute. HDMI without audio: deep colour and the AVI infoframe only. DisplayPort with audio: the ELD, the DP DTO,
  // the audio packets and the AVI infoframe; DisplayPort without audio: nothing.
  [[nodiscard]] AudioStatus mode_set(const AmdEvergreenAudioMode& mode, const EdidAudio::Info& sink);
  // 12.6, enable and disable of the HDMI infoframes and audio samples, and of the DisplayPort secondary stream. `dp_clock_khz` picks the
  // DP_SEC_AUD_N base multiple (3 at 1.62 Gbit/s, else 5) on the DCE4 set.
  [[nodiscard]] AudioStatus hdmi_enable(uint32_t encoder, bool on, bool sink_audio);
  [[nodiscard]] AudioStatus dp_enable(uint32_t encoder, bool on, bool sink_audio, uint32_t dp_clock_khz);
  // HDMI_GC.AVMUTE of the encoder.
  [[nodiscard]] AudioStatus set_mute(uint32_t encoder, bool mute);

  // Calculated N values outside 128 * fs / 1500 .. 128 * fs / 300 (the driver logs them and uses them).
  uint32_t acr_out_of_range() const;

 private:
  uint32_t offset(uint32_t encoder) const;
  void write_eld(const AmdEvergreenAudioMode& mode, const EdidAudio::Info& sink);
  void write_hdmi_dto(uint32_t crtc, uint32_t clock_khz);
  void write_dp_dto(uint32_t clock_khz);
  void write_acr(uint32_t offset, uint32_t clock_khz, uint32_t bpc);
  void write_audio_packet(uint32_t offset);
  void write_avi(uint32_t offset, ConstByteView frame);
  void write_color_depth(uint32_t offset, uint32_t bpc);
  void write_mute(uint32_t offset, bool mute);
  void set_pin(bool on);

  AmdEvergreenHardware& hw_;
  amd_radeon::AmdRadeonAudio dce6_;
  mutable kernel::Mutex lock_;      // the encoders holding the pin, the pin's enable bits, the counter
  uint32_t audio_encoders_ = 0;     // bit n: encoder n has a sink with audio
  uint32_t acr_out_of_range_ = 0;
};

}  // namespace hardware::amd_evergreen
