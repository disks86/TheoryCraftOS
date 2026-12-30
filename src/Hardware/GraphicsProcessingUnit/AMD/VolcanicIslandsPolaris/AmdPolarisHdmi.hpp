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

// HDMI mode of a TMDS stream on the DCE 10 / 11.0 / 11.2 / 11.22 DIG front end, with its audio endpoint:
//
// - the sink's HDMI facts from the CTA-861 extension blocks of its EDID: the HDMI vendor-specific data block (OUI 00-0C-03: deep colour,
//   maximum TMDS clock, latencies), the HDMI Forum block (OUI C4-5D-D8: SCDC, scrambling below 340 MHz), basic audio, the audio data
//   blocks (short audio descriptors) and the speaker allocation;
// - the stream encoder (DisplayCore.md 12.9.3): DIG_FE_CNTL pixel encoding, HDMI_CONTROL (packet generator, keep-out, deep colour, the
//   sink-requested scrambling), the VBI packets (GC and null, no ACP), the AVI info frame in the AFMT_AVI_INFO registers on line 2
//   (DCE's AVI registers; the byte layout of EvergreenNorthernIslands.md 12.6, whose AFMT_AVI_INFO fields DCE 10 / 11 keep), AV mute off,
//   the deep-colour pixel clock resync (12.7 step 4) and SCDC when scrambling is used;
// - the audio endpoint of a stream (DisplayCore.md 12.11, with the DCE 6 / 8 endpoint programming of SouthernSeaIslands.md 12.2 and the
//   AFMT audio packet set-up of EvergreenNorthernIslands.md 12.6, the nearest documented generations: see the status file): the routing
//   (AFMT_AUDIO_SRC_SELECT), the sink's ELD in the endpoint's pin registers, the HDMI audio DTO (DTO0, phase 24000, module = the pixel
//   clock in kHz), the N / CTS values of DisplayCore.Tables.md 6, the 60958 channel status and the audio sample packets.
//
// Register places: DisplayCore's map where it has them, the rest from AmdPolarisHdmiRegisters.hpp (generated). No state; the display
// engine serialises the calls (its lock) and owns the choice of endpoint.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// One CTA-861 short audio descriptor (3 bytes): format code (byte 0 bits 6:3), channels - 1 (bits 2:0), the sample rates (byte 1), byte 2.
struct HdmiShortAudioDescriptor {
  uint8_t format = 0;
  uint8_t max_channels = 0;   // channels - 1
  uint8_t rates = 0;
  uint8_t byte2 = 0;
};
inline constexpr uint32_t kHdmiMaxAudioDescriptors = 32;

struct HdmiSinkInfo {
  bool hdmi = false;                    // an HDMI vendor-specific data block is present
  uint32_t max_tmds_khz = 0;            // its Max_TMDS_Clock x 5 MHz (0: not given)
  bool deep_color_30 = false, deep_color_36 = false, deep_color_48 = false;
  bool scdc_present = false;            // HDMI Forum block: SCDC_Present (reported; see the file comment)
  bool scramble_below_340 = false;      // HDMI Forum block: LTE_340Mcsc_scramble (reported; see the file comment)
  bool basic_audio = false;             // CTA byte 3 bit 6
  bool latency = false;                 // progressive video / audio latency fields present
  uint8_t video_latency = 0, audio_latency = 0;
  bool interlaced_latency = false;
  uint8_t interlaced_video_latency = 0, interlaced_audio_latency = 0;
  bool speaker_allocation_present = false;
  uint8_t speaker_allocation = 0;       // the first payload byte of the speaker allocation data block
  uint32_t descriptor_count = 0;
  HdmiShortAudioDescriptor descriptors[kHdmiMaxAudioDescriptors];

  // The sink takes audio: it is HDMI and has basic audio or any short audio descriptor.
  [[nodiscard]] bool audio() const { return hdmi && (basic_audio || descriptor_count != 0); }
};

// Reads every CTA-861 extension block (tag 0x02) of `edid` whose data block collection fits its block; the base block and other extensions
// are skipped. A data block that runs past the collection ends the walk of that block. Descriptors beyond kHdmiMaxAudioDescriptors are
// dropped. Returns out->hdmi.
bool parse_hdmi_sink(ConstByteView edid, HdmiSinkInfo* out);

// HDMI TMDS limits of this unit: up to 340 MHz without scrambling (the documents do not say which DCE 10 / 11 transmitters carry the
// 6 Gbit/s rates of HDMI 2.0, so the TMDS character rates above 340 MHz are not offered: status file). A sink whose block gives no
// Max_TMDS_Clock is taken at the single-link 165 MHz.
inline constexpr uint32_t kHdmiMaxTmdsKhz = 340000;
inline constexpr uint32_t kHdmiDefaultSinkTmdsKhz = 165000;
uint32_t hdmi_sink_max_tmds_khz(const HdmiSinkInfo& sink);
// The TMDS character clock of a pixel clock at `bpc` (8, 10, 12, 16: x 1, 5/4, 3/2, 2; DisplayCore.md 12.7 step 1). False otherwise.
[[nodiscard]] bool hdmi_tmds_clock_khz(uint32_t pixel_clock_khz, uint8_t bpc, uint32_t* out);
// Whether the sink takes `bpc` (8 always; 10, 12, 16 by the block's DC_30bit, DC_36bit, DC_48bit).
[[nodiscard]] bool hdmi_sink_takes_bpc(const HdmiSinkInfo& sink, uint8_t bpc);

// The AVI info frame (CTA-861 version 2, 13 payload bytes) as the four AFMT_AVI_INFO registers hold it: INFO0 = checksum, PB1, PB2, PB3;
// INFO1 = PB4..PB7; INFO2 = PB8..PB11; INFO3 = PB12, PB13 in bits 15:0 and the version in bits 31:24. RGB 4:4:4, no aspect or bar data,
// quantization range left at the default (the output's colour conversion is bypassed), the given VIC (0: none), no pixel repetition.
struct HdmiAviRegisters {
  uint32_t info[4] = {};
};
inline constexpr uint8_t kHdmiAviType = 0x82, kHdmiAviVersion = 2, kHdmiAviLength = 13;
HdmiAviRegisters hdmi_avi_registers(uint8_t vic);

// The endpoint pin values of 12.11 / SouthernSeaIslands.md 12.2 from the sink. Descriptor n is format n + 1 (0 LPCM .. 13 WMA Pro); 8
// (one-bit audio) and 12 (DST) are left 0. Lip sync 255 / 255 when the sink gives no latency.
inline constexpr uint32_t kHdmiPinDescriptors = 14;
struct HdmiPinValues {
  uint32_t channel_speaker = 0;
  uint32_t lipsync = 0;
  uint32_t descriptors[kHdmiPinDescriptors] = {};
};
HdmiPinValues hdmi_pin_values(const HdmiSinkInfo& sink, bool interlaced);

// What one HDMI stream is driven with.
struct HdmiStreamSetup {
  uint32_t dig = 0;              // DIG front end (= the stream encoder)
  uint32_t crtc = 0;
  uint8_t pll = 0;               // the ATOM PLL id of the stream (the resync register)
  uint32_t pixel_clock_khz = 0;
  uint8_t bpc = 8;
  uint8_t vic = 0;
};

enum class HdmiStatus : uint8_t { Done, BadArgument, MissingRegister, NoEndpoint };
const char* hdmi_status_name(HdmiStatus status);

class AmdPolarisHdmi final {
 public:
  AmdPolarisHdmi(amd_display::AmdDisplayRegisterMap& map, const amd_display::AmdDisplayIdentity& identity)
      : map_(map), identity_(identity) {}

  // 12.9.3 / 12.7 step 4 for a lit TMDS stream: DIG_FE_CNTL, HDMI_CONTROL (scrambling and the 1/40 clock off), the resync of the
  // stream's PLL, the VBI packets, the AVI frame on line 2 (and the audio info frame on line 2 when `audio`), AV mute off. BadArgument
  // for a TMDS clock above kHdmiMaxTmdsKhz or a depth other than 8, 10, 12, 16.
  [[nodiscard]] HdmiStatus enable_stream(const HdmiStreamSetup& setup, bool audio);
  // Back to a stream without packets: info frames off, audio samples off, deep colour and scrambling off, the PLL's resync at 8 bpc.
  [[nodiscard]] HdmiStatus disable_stream(const HdmiStreamSetup& setup);

  // The endpoints the part has (DisplayCore.md 1.2's audio count, at most the 8 index / data pairs).
  [[nodiscard]] uint32_t endpoint_count() const;
  // SouthernSeaIslands.md 12.2 pin discovery: the endpoint is connected unless PORT_CONNECTIVITY reads 1.
  [[nodiscard]] bool endpoint_connected(uint32_t endpoint);
  // 12.11 for one stream: the endpoint's ELD and AUDIO_ENABLED, the routing, the HDMI DTO, N / CTS, the audio packet set-up and the
  // samples on. NoEndpoint for an endpoint the part lacks.
  [[nodiscard]] HdmiStatus enable_audio(const HdmiStreamSetup& setup, uint32_t endpoint, const HdmiSinkInfo& sink, bool interlaced);
  // AUDIO_ENABLED off on the endpoint.
  [[nodiscard]] HdmiStatus disable_audio(uint32_t endpoint);

  // The endpoint pair (index then data, under the caller's lock). False for an endpoint the part lacks.
  [[nodiscard]] bool endpoint_write(uint32_t endpoint, uint32_t index, uint32_t value);
  [[nodiscard]] bool endpoint_read(uint32_t endpoint, uint32_t index, uint32_t* value);

 private:
  [[nodiscard]] bool dig_write(uint32_t dig, uint32_t from_fe, uint32_t value);
  [[nodiscard]] bool dig_read(uint32_t dig, uint32_t from_fe, uint32_t* value);
  [[nodiscard]] HdmiStatus set_resync(uint8_t pll, uint8_t bpc);
  [[nodiscard]] bool has_scramble_field() const;

  amd_display::AmdDisplayRegisterMap& map_;
  amd_display::AmdDisplayIdentity identity_;
};

}  // namespace hardware::amd_polaris
