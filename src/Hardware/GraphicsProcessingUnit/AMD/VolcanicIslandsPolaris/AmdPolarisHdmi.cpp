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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisHdmiRegisters.hpp"

namespace hardware::amd_polaris {

namespace hr = hdmi_registers;
namespace atomc = amd_atom::legacy;
using amd_display::AmdDisplayReg;
using amd_display::AmdDisplayStatus;
using amd_display::AmdDisplayVersion;
using Fd = amd_display::AmdDisplayField;

namespace {

constexpr uint32_t kEdidBlock = 128;
constexpr uint8_t kCtaTag = 0x02;
// CTA-861 data block tags.
constexpr uint8_t kAudioBlock = 1, kVendorBlock = 3, kSpeakerBlock = 4;
// IEEE OUIs as they appear in the block (least significant byte first): HDMI Licensing 00-0C-03, HDMI Forum C4-5D-D8.
constexpr uint8_t kHdmiOui[3] = {0x03, 0x0C, 0x00};
constexpr uint8_t kHdmiForumOui[3] = {0xD8, 0x5D, 0xC4};
// The block's byte (counted from the tag byte) holding each fact.
constexpr uint32_t kVsdbFlags = 6, kVsdbMaxTmds = 7, kVsdbLatencyFlags = 8, kVsdbVideoLatency = 9;
constexpr uint32_t kHfMaxCharRate = 5, kHfFlags = 6;
constexpr uint32_t kTmdsStepKhz = 5000;

bool has_oui(ConstByteView block, const uint8_t (&oui)[3]) {
  return block.size() > 3 && block[1] == oui[0] && block[2] == oui[1] && block[3] == oui[2];
}

void read_vsdb(ConstByteView b, HdmiSinkInfo* out) {
  out->hdmi = true;
  if (b.size() > kVsdbFlags) {
    const uint8_t f = b[kVsdbFlags];
    out->deep_color_48 = (f & 0x40) != 0;
    out->deep_color_36 = (f & 0x20) != 0;
    out->deep_color_30 = (f & 0x10) != 0;
  }
  if (b.size() > kVsdbMaxTmds) out->max_tmds_khz = uint32_t{b[kVsdbMaxTmds]} * kTmdsStepKhz;
  if (b.size() <= kVsdbLatencyFlags) return;
  const uint8_t f = b[kVsdbLatencyFlags];
  uint32_t at = kVsdbVideoLatency;
  if ((f & 0x80) != 0 && b.size() > at + 1) {
    out->latency = true;
    out->video_latency = b[at];
    out->audio_latency = b[at + 1];
    at += 2;
    // The interlaced pair follows only with the progressive one (I_Latency_Fields_Present needs Latency_Fields_Present).
    if ((f & 0x40) != 0 && b.size() > at + 1) {
      out->interlaced_latency = true;
      out->interlaced_video_latency = b[at];
      out->interlaced_audio_latency = b[at + 1];
    }
  }
}

void read_hf_vsdb(ConstByteView b, HdmiSinkInfo* out) {
  (void)kHfMaxCharRate;   // the character rate above 340 MHz is not offered (header)
  if (b.size() <= kHfFlags) return;
  out->scdc_present = (b[kHfFlags] & 0x80) != 0;
  out->scramble_below_340 = (b[kHfFlags] & 0x08) != 0;
}

void read_extension(ConstByteView block, HdmiSinkInfo* out) {
  if (block.size() < 4 || block[0] != kCtaTag) return;
  out->basic_audio |= (block[3] & 0x40) != 0;
  // The data block collection runs from byte 4 to the first detailed timing (byte 2); 0 or 4: none.
  const uint32_t end = block[2];
  if (end <= 4 || end > kEdidBlock - 1) return;
  uint32_t at = 4;
  while (at < end) {
    const uint8_t header = block[at];
    const uint32_t length = header & 0x1Fu;
    if (length > end - at - 1) [[unlikely]] return;   // runs past the collection
    const ConstByteView b = block.subview(at, length + 1);
    switch (header >> 5) {
      case kAudioBlock:
        for (uint32_t i = 1; i + 3 <= b.size(); i += 3) {
          if (out->descriptor_count == kHdmiMaxAudioDescriptors) break;
          HdmiShortAudioDescriptor& d = out->descriptors[out->descriptor_count++];
          d.format = static_cast<uint8_t>((b[i] >> 3) & 0x0F);
          d.max_channels = static_cast<uint8_t>(b[i] & 0x07);
          d.rates = static_cast<uint8_t>(b[i + 1] & 0x7F);
          d.byte2 = b[i + 2];
        }
        break;
      case kSpeakerBlock:
        if (b.size() > 1) {
          out->speaker_allocation_present = true;
          out->speaker_allocation = static_cast<uint8_t>(b[1] & 0x7F);
        }
        break;
      case kVendorBlock:
        if (has_oui(b, kHdmiOui)) read_vsdb(b, out);
        else if (has_oui(b, kHdmiForumOui)) read_hf_vsdb(b, out);
        break;
      default:
        break;
    }
    at += length + 1;
  }
}

}  // namespace

bool parse_hdmi_sink(ConstByteView edid, HdmiSinkInfo* out) {
  *out = HdmiSinkInfo{};
  for (uint64_t at = kEdidBlock; at + kEdidBlock <= edid.size(); at += kEdidBlock) read_extension(edid.subview(at, kEdidBlock), out);
  if (!out->hdmi) {
    // Audio facts without the HDMI block do not make an HDMI sink (a DVI sink with an extension).
    const HdmiSinkInfo none;
    *out = none;
  }
  return out->hdmi;
}

uint32_t hdmi_sink_max_tmds_khz(const HdmiSinkInfo& sink) {
  const uint32_t sink_max = sink.max_tmds_khz != 0 ? sink.max_tmds_khz : kHdmiDefaultSinkTmdsKhz;
  return sink_max < kHdmiMaxTmdsKhz ? sink_max : kHdmiMaxTmdsKhz;
}

bool hdmi_tmds_clock_khz(uint32_t pixel_clock_khz, uint8_t bpc, uint32_t* out) {
  if (bpc != 8 && bpc != 10 && bpc != 12 && bpc != 16) [[unlikely]] return false;
  const uint64_t clock = uint64_t{pixel_clock_khz} * bpc / 8;
  if (clock > 0xFFFFFFFFu) [[unlikely]] return false;
  *out = static_cast<uint32_t>(clock);
  return true;
}

bool hdmi_sink_takes_bpc(const HdmiSinkInfo& sink, uint8_t bpc) {
  switch (bpc) {
    case 8: return true;
    case 10: return sink.deep_color_30;
    case 12: return sink.deep_color_36;
    case 16: return sink.deep_color_48;
    default: return false;
  }
}

HdmiAviRegisters hdmi_avi_registers(uint8_t vic) {
  // PB1 .. PB13: Y = 0 (RGB), A0 = 0, B = 0, S = 0; C = 0, M = 0, R = 0; ITC = 0, EC = 0, Q = 0, SC = 0; VIC; YQ = 0, CN = 0, PR = 0;
  // no bar data.
  uint8_t pb[kHdmiAviLength + 1] = {};   // pb[0] is the checksum
  pb[4] = static_cast<uint8_t>(vic & 0x7F);
  uint32_t sum = uint32_t{kHdmiAviType} + kHdmiAviVersion + kHdmiAviLength;
  for (uint32_t i = 1; i <= kHdmiAviLength; ++i) sum += pb[i];
  pb[0] = static_cast<uint8_t>(0x100u - (sum & 0xFFu));
  HdmiAviRegisters r;
  for (uint32_t i = 0; i < 12; ++i) r.info[i / 4] |= uint32_t{pb[i]} << (8 * (i % 4));
  r.info[3] = uint32_t{pb[12]} | uint32_t{pb[13]} << 8 | hr::kAfmtAviInfo3AfmtAviInfoVersion.place(kHdmiAviVersion);
  return r;
}

HdmiPinValues hdmi_pin_values(const HdmiSinkInfo& sink, bool interlaced) {
  HdmiPinValues v;
  // Speaker allocation from the sink's block, or front left / right (5) without one; HDMI connection.
  const uint32_t speakers = sink.speaker_allocation_present ? sink.speaker_allocation : 5u;
  v.channel_speaker = hr::kPinChannelSpeakerSpeakerAllocation.place(speakers) | hr::kPinChannelSpeakerHdmiConnection.place(1);
  uint32_t video = 255, audio = 255;
  if (interlaced && sink.interlaced_latency) {
    video = sink.interlaced_video_latency;
    audio = sink.interlaced_audio_latency;
  } else if (sink.latency) {
    video = sink.video_latency;
    audio = sink.audio_latency;
  }
  v.lipsync = hr::kPinResponseLipsyncVideoLipsync.place(video) | hr::kPinResponseLipsyncAudioLipsync.place(audio);
  // The descriptor of each format with the most channels; the PCM rates of every PCM descriptor in the stereo field.
  uint8_t best[kHdmiPinDescriptors] = {};
  bool seen[kHdmiPinDescriptors] = {};
  uint32_t stereo = 0;
  for (uint32_t i = 0; i < sink.descriptor_count; ++i) {
    const HdmiShortAudioDescriptor& d = sink.descriptors[i];
    if (d.format == 0 || d.format > kHdmiPinDescriptors) continue;   // format 0 and 15 are reserved / extended
    const uint32_t n = d.format - 1u;
    if (n == 0) stereo |= d.rates;
    if (n == 8 || n == 12) continue;   // one-bit audio and DST: not written (SouthernSeaIslands.md 12.2)
    if (seen[n] && sink.descriptors[best[n]].max_channels >= d.max_channels) continue;
    seen[n] = true;
    best[n] = static_cast<uint8_t>(i);
  }
  for (uint32_t n = 0; n < kHdmiPinDescriptors; ++n) {
    if (!seen[n]) continue;
    const HdmiShortAudioDescriptor& d = sink.descriptors[best[n]];
    v.descriptors[n] = hr::kPinAudioDescriptor0MaxChannels.place(d.max_channels) | hr::kPinAudioDescriptor0SupportedFrequencies.place(d.rates) |
                       hr::kPinAudioDescriptor0DescriptorByte2.place(d.byte2);
  }
  // Basic audio without an LPCM descriptor: two channels at 32, 44.1 and 48 kHz, 16 bits (CTA-861's basic audio).
  if (!seen[0] && sink.basic_audio) {
    v.descriptors[0] = hr::kPinAudioDescriptor0MaxChannels.place(1) | hr::kPinAudioDescriptor0SupportedFrequencies.place(0x07) |
                       hr::kPinAudioDescriptor0DescriptorByte2.place(0x01);
    stereo |= 0x07;
  }
  v.descriptors[0] |= hr::kPinAudioDescriptor0SupportedFrequenciesStereo.place(stereo);
  return v;
}

const char* hdmi_status_name(HdmiStatus status) {
  switch (status) {
    case HdmiStatus::Done: return "done";
    case HdmiStatus::BadArgument: return "bad argument";
    case HdmiStatus::MissingRegister: return "missing register";
    case HdmiStatus::NoEndpoint: return "no audio endpoint";
  }
  return "unknown";
}

// --- registers --------------------------------------------------------------------------------------------------------------------------

bool AmdPolarisHdmi::dig_write(uint32_t dig, uint32_t from_fe, uint32_t value) {
  uint64_t fe = 0;
  if (!map_.offset(AmdDisplayReg::DigFeCntl, dig, &fe)) [[unlikely]] return false;
  map_.mmio().write(fe + uint64_t{from_fe} * 4, 4, value);
  return true;
}

bool AmdPolarisHdmi::dig_read(uint32_t dig, uint32_t from_fe, uint32_t* value) {
  uint64_t fe = 0;
  if (!map_.offset(AmdDisplayReg::DigFeCntl, dig, &fe)) [[unlikely]] return false;
  *value = static_cast<uint32_t>(map_.mmio().read(fe + uint64_t{from_fe} * 4, 4));
  return true;
}

// HDMI_DATA_SCRAMBLE_EN is bit 1 of HDMI_CONTROL on DCE 11.0 and 11.2; DCE 10's HDMI_CONTROL has no such field (DisplayCore.RegistersDce.md,
// the DCE 10.0 field changes), although DisplayCore's DCE 10 map reports one (status file, integration request): the bit is left alone
// there.
bool AmdPolarisHdmi::has_scramble_field() const {
  return identity_.version != AmdDisplayVersion::Dce100 && map_.has_field(Fd::HdmiControl_HdmiDataScrambleEn);
}

uint32_t AmdPolarisHdmi::endpoint_count() const {
  amd_display::AmdDisplayResources resources;
  if (!amd_display::amd_display_resources(identity_, &resources)) [[unlikely]] return 0;
  return resources.audios < hr::kAzaliaEndpoints ? resources.audios : hr::kAzaliaEndpoints;
}

bool AmdPolarisHdmi::endpoint_write(uint32_t endpoint, uint32_t index, uint32_t value) {
  if (endpoint >= endpoint_count() || index > hr::kAzaliaEndpointRegIndex.mask()) [[unlikely]] return false;
  map_.mmio().write(uint64_t{hr::kAzaliaEndpointIndex[endpoint]} * 4, 4, hr::kAzaliaEndpointRegIndex.place(index));
  map_.mmio().write(uint64_t{hr::kAzaliaEndpointData[endpoint]} * 4, 4, value);
  return true;
}

bool AmdPolarisHdmi::endpoint_read(uint32_t endpoint, uint32_t index, uint32_t* value) {
  if (endpoint >= endpoint_count() || index > hr::kAzaliaEndpointRegIndex.mask()) [[unlikely]] return false;
  map_.mmio().write(uint64_t{hr::kAzaliaEndpointIndex[endpoint]} * 4, 4, hr::kAzaliaEndpointRegIndex.place(index));
  *value = static_cast<uint32_t>(map_.mmio().read(uint64_t{hr::kAzaliaEndpointData[endpoint]} * 4, 4));
  return true;
}

bool AmdPolarisHdmi::endpoint_connected(uint32_t endpoint) {
  uint32_t config = 0;
  if (!endpoint_read(endpoint, hr::kPinConfigurationDefault, &config)) [[unlikely]] return false;
  return hr::kPinConfigurationDefaultPortConnectivity.take(config) != 1;
}

// 12.7 step 4. DCE 11.2 / 11.22 TMDS streams run on a combo PHY PLL: its PHYPLL<x>_PIXCLK_RESYNC_CNTL. DCE 10 / 11.0: the pixel PLL's
// PIXCLK<n>_RESYNC_CNTL, PPLL1 and PPLL2 (ATOM ids 0 and 1) as instances 1 and 2 (status file).
HdmiStatus AmdPolarisHdmi::set_resync(uint8_t pll, uint8_t bpc) {
  const uint32_t code = bpc == 16 ? 3u : bpc == 12 ? 2u : bpc == 10 ? 1u : 0u;
  const bool dce112 = identity_.version == AmdDisplayVersion::Dce112 || identity_.version == AmdDisplayVersion::Dce1122;
  if (dce112) {
    static constexpr Fd kDeepColor[] = {
        Fd::PhypllaPixclkResyncCntl_PhypllaDccgDeepColorCntl, Fd::PhypllbPixclkResyncCntl_PhypllbDccgDeepColorCntl,
        Fd::PhypllcPixclkResyncCntl_PhypllcDccgDeepColorCntl, Fd::PhyplldPixclkResyncCntl_PhyplldDccgDeepColorCntl,
        Fd::PhypllePixclkResyncCntl_PhyplleDccgDeepColorCntl, Fd::PhypllfPixclkResyncCntl_PhypllfDccgDeepColorCntl,
    };
    if (pll < atomc::ATOM_COMBOPHY_PLL0 || pll - atomc::ATOM_COMBOPHY_PLL0 >= sizeof(kDeepColor) / sizeof(kDeepColor[0])) [[unlikely]] {
      return HdmiStatus::BadArgument;
    }
    return amd_display::amd_update_field(map_, kDeepColor[pll - atomc::ATOM_COMBOPHY_PLL0], 0, code) == AmdDisplayStatus::Ok
               ? HdmiStatus::Done : HdmiStatus::MissingRegister;
  }
  if (pll != atomc::ATOM_PPLL1 && pll != atomc::ATOM_PPLL2) [[unlikely]] return HdmiStatus::BadArgument;
  return amd_display::amd_update_field(map_, Fd::PixclkResyncCntl_DccgDeepColorCntl0, pll + 1u, code) == AmdDisplayStatus::Ok
             ? HdmiStatus::Done : HdmiStatus::MissingRegister;
}

HdmiStatus AmdPolarisHdmi::enable_stream(const HdmiStreamSetup& s, bool audio) {
  uint32_t tmds = 0;
  if (!hdmi_tmds_clock_khz(s.pixel_clock_khz, s.bpc, &tmds) || s.pixel_clock_khz == 0 || tmds > kHdmiMaxTmdsKhz) [[unlikely]] {
    return HdmiStatus::BadArgument;
  }
  const uint32_t dig = s.dig;
  if (!map_.has(AmdDisplayReg::HdmiControl, dig) || !map_.has(AmdDisplayReg::HdmiInfoframeControl0, dig)) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  const auto ok = [](AmdDisplayStatus st) { return st == AmdDisplayStatus::Ok; };
  using amd_display::amd_update;
  using amd_display::amd_update_field;
  if (!ok(amd_update(map_, AmdDisplayReg::DigFeCntl, dig, {{Fd::DigFeCntl_TmdsPixelEncoding, 0}, {Fd::DigFeCntl_TmdsColorFormat, 0}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  const uint32_t depth = s.bpc == 16 ? 3u : s.bpc == 12 ? 2u : s.bpc == 10 ? 1u : 0u;
  if (!ok(amd_update(map_, AmdDisplayReg::HdmiControl, dig,
                     {{Fd::HdmiControl_HdmiPacketGenVersion, 1}, {Fd::HdmiControl_HdmiKeepoutMode, 1},
                      {Fd::HdmiControl_HdmiNoExtraNullPacketFilled, 1}, {Fd::HdmiControl_HdmiDeepColorEnable, s.bpc > 8 ? 1u : 0u}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (!ok(amd_update(map_, AmdDisplayReg::HdmiControl, dig,
                     {{Fd::HdmiControl_HdmiDeepColorDepth, depth}, {Fd::HdmiControl_HdmiClockChannelRate, 0}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (has_scramble_field() && !ok(amd_update_field(map_, Fd::HdmiControl_HdmiDataScrambleEn, dig, 0))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (const HdmiStatus r = set_resync(s.pll, s.bpc); r != HdmiStatus::Done) [[unlikely]] return r;
  if (!ok(amd_update(map_, AmdDisplayReg::HdmiVbiPacketControl, dig,
                     {{Fd::HdmiVbiPacketControl_HdmiGcCont, 1}, {Fd::HdmiVbiPacketControl_HdmiGcSend, 1},
                      {Fd::HdmiVbiPacketControl_HdmiNullSend, 1}, {Fd::HdmiVbiPacketControl_HdmiAcpSend, 0}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  const HdmiAviRegisters avi = hdmi_avi_registers(s.vic);
  const uint32_t avi_at[4] = {hr::kAfmtAviInfo0FromDigFe, hr::kAfmtAviInfo1FromDigFe, hr::kAfmtAviInfo2FromDigFe, hr::kAfmtAviInfo3FromDigFe};
  for (uint32_t i = 0; i < 4; ++i) {
    if (!dig_write(dig, avi_at[i], avi.info[i])) [[unlikely]] return HdmiStatus::MissingRegister;
  }
  // The frames on line 2 (any non-zero line), sent every frame.
  const uint32_t a = audio ? 1u : 0u;
  if (!ok(amd_update(map_, AmdDisplayReg::HdmiInfoframeControl1, dig,
                     {{Fd::HdmiInfoframeControl1_HdmiAviInfoLine, 2}, {Fd::HdmiInfoframeControl1_HdmiAudioInfoLine, audio ? 2u : 0u}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (!ok(amd_update(map_, AmdDisplayReg::HdmiInfoframeControl0, dig,
                     {{Fd::HdmiInfoframeControl0_HdmiAviInfoSend, 1}, {Fd::HdmiInfoframeControl0_HdmiAviInfoCont, 1},
                      {Fd::HdmiInfoframeControl0_HdmiAudioInfoSend, a}, {Fd::HdmiInfoframeControl0_HdmiAudioInfoCont, a}}))) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (!ok(amd_update_field(map_, Fd::HdmiGc_HdmiGcAvmute, dig, 0))) [[unlikely]] return HdmiStatus::MissingRegister;
  return HdmiStatus::Done;
}

HdmiStatus AmdPolarisHdmi::disable_stream(const HdmiStreamSetup& s) {
  const uint32_t dig = s.dig;
  HdmiStatus first = HdmiStatus::Done;
  const auto keep = [&first](bool done) {
    if (!done && first == HdmiStatus::Done) first = HdmiStatus::MissingRegister;
  };
  // EvergreenNorthernIslands.md 12.6 "Disable": the audio samples off, then HDMI_INFOFRAME_CONTROL0 = 0.
  uint32_t packet = 0;
  const bool read = dig_read(dig, hr::kAfmtAudioPacketControlFromDigFe, &packet);
  keep(read);
  if (read) keep(dig_write(dig, hr::kAfmtAudioPacketControlFromDigFe, packet & ~hr::kAfmtAudioPacketControlAfmtAudioSampleSend.mask()));
  keep(map_.write(AmdDisplayReg::HdmiInfoframeControl0, dig, 0));
  keep(amd_display::amd_update(map_, AmdDisplayReg::HdmiControl, dig,
                               {{Fd::HdmiControl_HdmiDeepColorEnable, 0}, {Fd::HdmiControl_HdmiDeepColorDepth, 0}}) == AmdDisplayStatus::Ok);
  if (has_scramble_field()) {
    keep(amd_display::amd_update_field(map_, Fd::HdmiControl_HdmiDataScrambleEn, dig, 0) == AmdDisplayStatus::Ok);
  }
  const HdmiStatus r = set_resync(s.pll, 8);
  if (r != HdmiStatus::Done && first == HdmiStatus::Done) first = r;
  return first;
}

HdmiStatus AmdPolarisHdmi::enable_audio(const HdmiStreamSetup& s, uint32_t endpoint, const HdmiSinkInfo& sink, bool interlaced) {
  if (endpoint >= endpoint_count()) [[unlikely]] return HdmiStatus::NoEndpoint;
  const uint32_t dig = s.dig;
  uint32_t bpp = 3u * s.bpc;
  amd_display::AmdHdmiAcrValues acr;
  if (s.pixel_clock_khz == 0 || amd_display::amd_hdmi_acr_values((s.pixel_clock_khz + 5) / 10, bpp, &acr) != AmdDisplayStatus::Ok) [[unlikely]] {
    return HdmiStatus::BadArgument;
  }
  // 1. The sink's ELD in the endpoint (SouthernSeaIslands.md 12.2), then the endpoint on.
  const HdmiPinValues pins = hdmi_pin_values(sink, interlaced);
  bool done = endpoint_write(endpoint, hr::kPinChannelSpeaker, pins.channel_speaker) &&
              endpoint_write(endpoint, hr::kPinResponseLipsync, pins.lipsync);
  for (uint32_t n = 0; done && n < kHdmiPinDescriptors; ++n) done = endpoint_write(endpoint, hr::kPinAudioDescriptor0 + n, pins.descriptors[n]);
  uint32_t hot_plug = 0;
  done = done && endpoint_read(endpoint, hr::kPinHotPlugControl, &hot_plug) &&
         endpoint_write(endpoint, hr::kPinHotPlugControl, hot_plug | hr::kPinHotPlugControlAudioEnabled.mask());
  if (!done) [[unlikely]] return HdmiStatus::MissingRegister;
  // 2. The audio clock (DCE 11.0 / 11.2: AFMT_CNTL.AFMT_AUDIO_CLOCK_EN; DCE 10 has no AFMT_CNTL), the routing, the DTO and N / CTS.
  if (map_.has(AmdDisplayReg::AfmtCntl, dig) &&
      amd_display::amd_update_field(map_, Fd::AfmtCntl_AfmtAudioClockEn, dig, 1) != AmdDisplayStatus::Ok) [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  amd_display::AmdDisplayAudio audio(map_, identity_);
  if (audio.route_endpoint(dig, endpoint) != AmdDisplayStatus::Ok) [[unlikely]] return HdmiStatus::MissingRegister;
  if (audio.select_dto(s.crtc, amd_display::AmdAudioDtoRoute::Hdmi) != AmdDisplayStatus::Ok) [[unlikely]] return HdmiStatus::MissingRegister;
  constexpr uint32_t kHdmiDtoPhase = 24000;
  if (!map_.write(AmdDisplayReg::DccgAudioDtoPhase, 0, kHdmiDtoPhase) || !map_.write(AmdDisplayReg::DccgAudioDtoModule, 0, s.pixel_clock_khz))
      [[unlikely]] {
    return HdmiStatus::MissingRegister;
  }
  if (audio.program_hdmi_acr(dig, acr) != AmdDisplayStatus::Ok) [[unlikely]] return HdmiStatus::MissingRegister;
  // 3. The audio packets (EvergreenNorthernIslands.md 12.6): info frame update; channel status channel numbers L = 1, R = 2, then 3..8;
  //    all eight channels; HDMI audio packets with the delay, 3 a line; the FIFO reset on disable and the channel-status update; samples.
  done = dig_write(dig, hr::kAfmtInfoframeControl0FromDigFe, hr::kAfmtInfoframeControl0AfmtAudioInfoUpdate.mask());
  uint32_t v = 0;
  done = done && dig_read(dig, hr::kAfmt60958_0FromDigFe, &v) &&
         dig_write(dig, hr::kAfmt60958_0FromDigFe, (v & ~hr::kAfmt60958_0Afmt60958CsChannelNumberL.mask()) | hr::kAfmt60958_0Afmt60958CsChannelNumberL.place(1));
  done = done && dig_read(dig, hr::kAfmt60958_1FromDigFe, &v) &&
         dig_write(dig, hr::kAfmt60958_1FromDigFe, (v & ~hr::kAfmt60958_1Afmt60958CsChannelNumberR.mask()) | hr::kAfmt60958_1Afmt60958CsChannelNumberR.place(2));
  const driver::RegisterField channels[] = {hr::kAfmt60958_2Afmt60958CsChannelNumber2, hr::kAfmt60958_2Afmt60958CsChannelNumber3,
                                            hr::kAfmt60958_2Afmt60958CsChannelNumber4, hr::kAfmt60958_2Afmt60958CsChannelNumber5,
                                            hr::kAfmt60958_2Afmt60958CsChannelNumber6, hr::kAfmt60958_2Afmt60958CsChannelNumber7};
  if (done && dig_read(dig, hr::kAfmt60958_2FromDigFe, &v)) {
    uint32_t number = 3;
    for (const driver::RegisterField& f : channels) v = (v & ~f.mask()) | f.place(number++);
    done = dig_write(dig, hr::kAfmt60958_2FromDigFe, v);
  } else {
    done = false;
  }
  done = done && dig_read(dig, hr::kAfmtAudioPacketControl2FromDigFe, &v) &&
         dig_write(dig, hr::kAfmtAudioPacketControl2FromDigFe, (v & ~hr::kAfmtAudioPacketControl2AfmtAudioChannelEnable.mask()) |
                                                                   hr::kAfmtAudioPacketControl2AfmtAudioChannelEnable.place(0xFF));
  done = done && dig_read(dig, hr::kHdmiAudioPacketControlFromDigFe, &v) &&
         dig_write(dig, hr::kHdmiAudioPacketControlFromDigFe,
                   (v & ~(hr::kHdmiAudioPacketControlHdmiAudioDelayEn.mask() | hr::kHdmiAudioPacketControlHdmiAudioPacketsPerLine.mask())) |
                       hr::kHdmiAudioPacketControlHdmiAudioDelayEn.place(1) | hr::kHdmiAudioPacketControlHdmiAudioPacketsPerLine.place(3));
  done = done && dig_read(dig, hr::kAfmtAudioPacketControlFromDigFe, &v) &&
         dig_write(dig, hr::kAfmtAudioPacketControlFromDigFe,
                   v | hr::kAfmtAudioPacketControlAfmtResetFifoWhenAudioDis.mask() | hr::kAfmtAudioPacketControlAfmt60958CsUpdate.mask());
  done = done && dig_read(dig, hr::kAfmtAudioPacketControlFromDigFe, &v) &&
         dig_write(dig, hr::kAfmtAudioPacketControlFromDigFe, v | hr::kAfmtAudioPacketControlAfmtAudioSampleSend.mask());
  return done ? HdmiStatus::Done : HdmiStatus::MissingRegister;
}

HdmiStatus AmdPolarisHdmi::disable_audio(uint32_t endpoint) {
  uint32_t hot_plug = 0;
  if (!endpoint_read(endpoint, hr::kPinHotPlugControl, &hot_plug)) [[unlikely]] return HdmiStatus::NoEndpoint;
  return endpoint_write(endpoint, hr::kPinHotPlugControl, hot_plug & ~hr::kPinHotPlugControlAudioEnabled.mask()) ? HdmiStatus::Done
                                                                                                                 : HdmiStatus::NoEndpoint;
}

}  // namespace hardware::amd_polaris
