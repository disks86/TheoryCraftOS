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

// The HPO HDMI FRL engines (HDMI 2.1 fixed rate link) of DCN 3.0 and later except DCN 3.0.1 (docs/Hardware/AMD/DisplayCore.md 12.13 and
// DisplayCore.Sequences.md section 2, DisplayCore.Dcn60.md 14): the FRL rates and link capability (2.2), the HPO FRL link encoder
// (HDMI_LINK_ENC, HDMI_FRL_ENC_CONFIG: set-up, training patterns, output enable, disable; 2.3), the HPO FRL stream encoder
// (HDMI_STREAM_ENC, HDMI_TB_ENC: enable, attributes, unblank, blank, the info packets through its own VPG, the DSC PPS as CVTEM packets,
// the DCN 4.0.1 dynamic metadata, audio clock regeneration; 2.5, 2.6) and the HDMISTREAMCLK of 2.3 step 7.
//
// FRL link training over SCDC, the retries and the link bring-up order are in AmdDisplayFrlTraining.hpp. The PHY comes up through the
// VBIOS DIG1TransmitterControl (the AtomBios unit's, IAmdDisplayFrlPhy there). No state is kept: one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// --- Rates (Sequences 2.2) ---------------------------------------------------------------------------------------------------------

// One row of the FRL rate table: the SCDC FRL_RATE code, Gb/s per lane, lanes, the link (character) clock in kHz. Generated from
// Sequences.md 2.2 (generate_frl_tables.py: AmdDisplayFrlTables.cpp).
struct AmdDisplayFrlRate {
  uint8_t code;
  uint8_t gbps;
  uint8_t lanes;
  uint32_t character_khz;
};
extern const AmdDisplayFrlRate kAmdDisplayFrlRates[];
extern const uint32_t kAmdDisplayFrlRateCount;
inline constexpr uint32_t kAmdDisplayFrlMaxRate = 9;   // 24 Gb/s x 4
// The row of a rate code 1..9, or nullptr (0 is "FRL off").
[[nodiscard]] const AmdDisplayFrlRate* amd_display_frl_rate(uint32_t code);

// The encoder's FRL capability flags (IS_FRL_8G_CAPABLE .. IS_FRL_20G_CAPABLE of the encoder caps); without any of them the encoder runs
// up to 6 Gb/s x 4.
struct AmdDisplayFrlEncoderCaps {
  bool frl_8g = false, frl_10g = false, frl_12g = false, frl_16g = false, frl_20g = false;
};
// 2.2: the link capability, the lower of the encoder's highest rate and the sink's maximum FRL rate (the HF-VSDB Max_FRL_Rate, in the
// same codes; 0 = the sink has no FRL). A sink maximum below 6 Gb/s x 4 is a 3-lane rate by its code. 0 when either side has no FRL.
[[nodiscard]] uint32_t amd_display_frl_link_rate(const AmdDisplayFrlEncoderCaps& encoder, uint32_t sink_max_rate);
// The rate one step below after a failure (2.4 "drop one rate step", 3 lanes below 6 Gb/s x 4): code - 1, 0 when nothing is left.
[[nodiscard]] constexpr uint32_t amd_display_frl_lower_rate(uint32_t code) { return code == 0 || code > kAmdDisplayFrlMaxRate ? 0 : code - 1; }
// 2.4 step 4: the highest FFE level, 7 above 12 Gb/s, else 3.
[[nodiscard]] constexpr uint32_t amd_display_frl_max_ffe(uint32_t code) { return code > 6 ? 7 : 3; }

// The TX FFE type the sink asks for in SCDC 0x35 (TXFFE_PRESHOOT bit 1, TXFFE_DEEMPHASIS bit 2, TXFFE_NOFFE bit 3).
enum class AmdDisplayFrlFfeType : uint8_t { Both, PreshootOnly, DeemphasisOnly, NoFfe };
// The type from an SCDC 0x35 value: NOFFE wins, then pre-shoot only, then de-emphasis only.
[[nodiscard]] AmdDisplayFrlFfeType amd_display_frl_ffe_type(uint8_t source_test_request);
// Dcn60.md 14.1 step 3: the preset byte of SET_VOLTAGE_AND_PREEMPHASIS: bits [4:0] the level, bit 5 "no pre-shoot" (de-emphasis only),
// bit 6 "no de-emphasis" (pre-shoot only), both for no FFE; bit 7 is never set. The level is limited to 5 bits.
[[nodiscard]] uint8_t amd_display_frl_ffe_preset(uint32_t level, AmdDisplayFrlFfeType type);
// Dcn60.md 14.1 step 4: the transmitter call's pixel_clock field, the character clock / 10 (10 kHz units). 0 for an unknown rate.
[[nodiscard]] uint32_t amd_display_frl_phy_clock_10khz(uint32_t code);

// Audio clock regeneration by FRL character clock (Sequences 2.5, Dcn60.md 14.3; generated): the clock in its two spellings and N/CTS
// for 32, 44.1 and 48 kHz.
struct AmdDisplayFrlAcrRow {
  uint32_t low_khz, high_khz;
  uint32_t n_cts[6];   // N 32, CTS 32, N 44.1, CTS 44.1, N 48, CTS 48
};
extern const AmdDisplayFrlAcrRow kAmdDisplayFrlAcr[];
extern const uint32_t kAmdDisplayFrlAcrCount;
// The row for a character clock (either spelling), or nullptr.
[[nodiscard]] const AmdDisplayFrlAcrRow* amd_display_frl_acr(uint32_t character_khz);

// --- Link encoder (Sequences 2.3) --------------------------------------------------------------------------------------------------

class AmdDisplayHpoFrlLinkEncoder {
 public:
  AmdDisplayHpoFrlLinkEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity);

  // DCN 3.0 and later with an HPO FRL engine (DisplayCore.Tables.md section 1; none on DCN 3.0.1).
  [[nodiscard]] bool supported() const { return supported_; }

  // 2.3 step 2: on parts with IPS v2 HDMI_FRL_ENC_MEM_CTRL.METERBUFFER_MEM_PWR_DIS = 1 and METERBUFFER_MEM_PWR_STATE = 0 waited for
  // (1 us x 1000); HDMI_LINK_ENC_CLOCK_EN = 1; HDMI_LINK_LANE_COUNT 0 for 3 lanes, 1 for 4; HDMI_LINK_ENC_CONTROL {ENABLE 0,
  // SOFT_RESET 1}, then SOFT_RESET 0, then ENABLE 1. BadArgument for another lane count.
  [[nodiscard]] AmdDisplayStatus setup(uint32_t lanes, bool ips_v2);
  // 2.4 step 5: HDMI_LINK_LANE<n>_TRAINING_PATTERN = request - 1 for every lane whose request is 1..8 (other lanes keep theirs), with
  // HDMI_LINK_TRAINING_ENABLE = 1, in one write. `requests` holds one entry per lane (3 or 4).
  [[nodiscard]] AmdDisplayStatus set_training_patterns(ConstByteView requests);
  // 2.3 step 5: HDMI_LINK_TRAINING_ENABLE = 0, and HDMI_LINK_RC_COMPRESS_DISABLE = 1 when the sink's EDID asks for it.
  [[nodiscard]] AmdDisplayStatus enable_output(bool rc_compress_disable);
  // 2.3 disable: HDMI_FRL_ENC_CONFIG {TRAINING_ENABLE 1, all lane patterns 0}; HDMI_LINK_ENC_ENABLE = 0; HDMI_LINK_ENC_CLOCK_EN = 0;
  // HDMI_LINK_RC_COMPRESS_DISABLE = 0.
  [[nodiscard]] AmdDisplayStatus disable();

  static constexpr uint32_t kMaxLanes = 4;

 private:
  [[nodiscard]] AmdDisplayStatus check() const;

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  bool supported_ = false;
};

// --- Stream encoder (Sequences 2.5, 2.6) -------------------------------------------------------------------------------------------

// The DSC mode of FIFO_DSC_MODE / HDMI_DSC_MODE: 0 off, 1 4:4:4 or simple 4:2:2, 2 native 4:2:0 or 4:2:2.
enum class AmdDisplayFrlDsc : uint8_t { Off = 0, Rgb444 = 1, NativeSubsampled = 2 };

struct AmdDisplayFrlStreamAttributes {
  AmdDisplayPixelEncoding encoding = AmdDisplayPixelEncoding::Rgb;
  uint32_t bpc = 8;                     // 8, 10, 12
  AmdDisplayFrlDsc dsc = AmdDisplayFrlDsc::Off;
  uint32_t odm_segments = 1;            // 1, 2 or 4
  uint32_t h_active = 0, h_blank = 0;   // pixels (halved for 4:2:x by the encoder)
  // The tribyte targets of the caller's FRL capacity computation (HDMI 2.1 section 7.7, not in the document): HDMI_BORROW_MODE (0 none,
  // 1 from active, 2 from blank), HDMI_MAX_PACKETS_PER_LINE, HDMI_HC_ACTIVE and HDMI_HC_BLANK.
  uint32_t borrow_mode = 0;
  uint32_t max_packets_per_line = 0;
  uint32_t hc_active = 0, hc_blank = 0;
};

// The info packets of 2.5 and their generic slots: 0 AVI, 1 HDMI vendor, 2 gamut metadata, 3 SPD, 4 HDR static metadata, 11 HDMI Forum
// vendor (HF-VSIF), 12 VTEM. Slots 5..10 carry the DSC PPS (set_dsc_pps).
struct AmdDisplayFrlPackets {
  AmdDisplayInfoPacket avi, vendor, gamut, spd, hdr_static, hf_vsif, vtem;
};
inline constexpr uint32_t kAmdDisplayFrlSlotAvi = 0, kAmdDisplayFrlSlotVendor = 1, kAmdDisplayFrlSlotGamut = 2, kAmdDisplayFrlSlotSpd = 3,
                          kAmdDisplayFrlSlotHdr = 4, kAmdDisplayFrlSlotCvtem = 5, kAmdDisplayFrlSlotHfVsif = 11, kAmdDisplayFrlSlotVtem = 12;
inline constexpr uint32_t kAmdDisplayFrlCvtemPackets = 6;
inline constexpr uint32_t kAmdDisplayFrlPpsBytes = 128;

// 2.6: what the CVTEM packets carry besides the PPS.
struct AmdDisplayFrlCvtemTiming {
  uint32_t h_total = 0, h_active = 0, h_border_left = 0, h_border_right = 0, h_sync_width = 0, h_front_porch = 0;
  uint32_t slices_per_line = 0, slice_width = 0;
  uint32_t bits_per_pixel_x16 = 0;      // the DSC target rate in 1/16 bit per pixel
};
// 2.6: the six CVTEM packets (HB0 0x7F; HB1 bit 7 First on packet 0, bit 6 Last on packet 5; HB2 the sequence index; packet 0 SB0 Sync |
// VFR | New when `new_flag`, SB2 Organization_ID 1, SB4 Data_Set_Tag 2, SB6 Data_Set_Length 136, then the PPS from SB7; packet 4 ends with
// Hfront, Hsync and the low byte of Hback; packet 5 the high byte of Hback and HCactive_bytes). Reserved and unused bytes are 0.
// Hback = h_total - (h_active + borders) - h_sync - h_front; HCactive_bytes = slices x ceil(slice width x bpp_x16 / 128). BadArgument for a
// PPS that is not 128 bytes, a timing whose parts exceed the total, or a value beyond its 16-bit field.
[[nodiscard]] AmdDisplayStatus amd_display_frl_cvtem_packets(ConstByteView pps, const AmdDisplayFrlCvtemTiming& timing, bool new_flag,
                                                             AmdDisplayInfoPacket (&out)[kAmdDisplayFrlCvtemPackets]);
// 2.5 unblank: the pixel clock the stream runs at, divided by 4 for four-OPP ODM and by 2 for two pixels per clock or two-way ODM.
[[nodiscard]] uint32_t amd_display_frl_unblank_pixel_khz(uint32_t pixel_khz, uint32_t odm_segments, bool two_pixels_per_clock);

class AmdDisplayHpoFrlStreamEncoder {
 public:
  AmdDisplayHpoFrlStreamEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity);

  [[nodiscard]] bool supported() const { return supported_; }
  // The VPG, AFMT and DME instances that belong to the HPO FRL stream encoder: the ones whose registers lie in its register block
  // (from HDMI_STREAM_ENC_CLOCK_CONTROL to HDMI_FRL_ENC_MEM_CTRL). MissingRegister when the version lists none there.
  [[nodiscard]] AmdDisplayStatus vpg_instance(uint32_t* vpg) const;
  [[nodiscard]] AmdDisplayStatus afmt_instance(uint32_t* afmt) const;
  [[nodiscard]] AmdDisplayStatus dme_instance(uint32_t* dme) const;

  // 2.5 enable: the stream clock; HDMI_TB_ENC_CONTROL {HDMI_RESET 1, HDMI_TB_ENC_EN 0}, HDMI_RESET_DONE = 1 waited (10 us x 100),
  // HDMI_RESET 0; the CRC on in continuous mode; FIFO_DB_DISABLE = 1 (not on DCN 4.0.1) and HDMI_DB_DISABLE = 1; the input mux on `otg`.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t otg);
  // 2.5 attributes: pixel format (encoding, deep colour, DSC mode; with DSC the deep-colour fields 0) and the ramp FIFO's copy of it
  // (DCN 4.0.1 / 6.0 layout: UNCOMPRESSED_PIXEL_FORMAT 1 for 4:2:0, PIXEL_ENCODING_TYPE and COMPRESSED_PIXEL_FORMAT for DSC), the FIFO
  // ODM combine mode (0, 1, 3) where it exists, the active and blank widths (halved for 4:2:x), borrow mode, packets per line and the
  // tribyte widths, then the general control (GC send and continuous, ACP off, audio info frame on line 2, AVMUTE 0). BadArgument for a
  // depth, encoding, ODM count or width the fields do not take, or DSC with 4:4:4/RGB marked native.
  [[nodiscard]] AmdDisplayStatus set_attributes(const AmdDisplayFrlStreamAttributes& attributes);
  // 2.5 unblank: FIFO_ENABLE = 0; FIFO_RESET = 1, FIFO_RESET_DONE = 1 waited (10 us x 1000); FIFO_RESET = 0, RESET_DONE = 0 waited;
  // HDMI_TB_ENC_EN = 1; FIFO_ENABLE = 1.
  [[nodiscard]] AmdDisplayStatus unblank();
  // 2.5 blank: FIFO_ENABLE = 0 and FIFO_ODM_COMBINE_MODE = 0; HDMI_TB_ENC_EN = 0; the stream clock off.
  [[nodiscard]] AmdDisplayStatus blank();
  // 2.5 info packets: each valid packet into its slot of the encoder's VPG, then HDMI_GENERIC<n>_CONT/SEND = 1 with LINE = 2; an invalid
  // one is stopped (SEND/CONT 0).
  [[nodiscard]] AmdDisplayStatus set_packets(const AmdDisplayFrlPackets& packets, bool immediate = true);
  // 2.6: the six CVTEM packets in slots 5..10 with New set in packet 0, then packet 0 again with New clear; each slot sent continuously
  // on line 2. An empty PPS stops slots 5..10.
  [[nodiscard]] AmdDisplayStatus set_dsc_pps(ConstByteView pps, const AmdDisplayFrlCvtemTiming& timing, bool immediate = true);
  // 2.5 dynamic metadata (DCN 4.0.1 and later): DME_CONTROL {HUBP requestor, STREAM_TYPE 1 for Dolby Vision}; HDMI_TB_ENC_METADATA_
  // PACKET_CONTROL {ENABLE 1, LINE_REFERENCE 0, LINE 2}; METADATA_ENGINE_EN = 1. Disable: the engine enable, then the packet enable.
  [[nodiscard]] AmdDisplayStatus set_dynamic_metadata(bool enable, uint32_t hubp, bool dolby_vision);
  // 2.5 audio: HDMI_TB_ENC_ACR_PACKET_CONTROL {AUTO_SEND 1, SOURCE 0, AUDIO_PRIORITY 0}; N and CTS of the character clock for 32, 44.1
  // and 48 kHz; the audio source: HDMI_STREAM_ENC_AUDIO_CONTROL {mux = azalia, APG_CLOCK_EN 1} where it exists (DCN 4.0.1, 6.0), else
  // the encoder's AFMT_AUDIO_SRC_SELECT. Off: ACR AUTO_SEND 0 (and the APG clock off). BadArgument for a clock with no ACR row.
  [[nodiscard]] AmdDisplayStatus set_audio(bool enable, uint32_t azalia, uint32_t character_khz);

 private:
  [[nodiscard]] AmdDisplayStatus check() const;
  [[nodiscard]] AmdDisplayStatus instance_in_block(AmdDisplayReg reg, uint32_t* instance) const;
  [[nodiscard]] AmdDisplayStatus slot_control(uint32_t slot, bool send);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  bool supported_ = false;
};

// 2.3 step 7: HDMISTREAMCLK. DCN 3.1: HDMISTREAMCLK_CNTL {SRC_SEL 1 (DTBCLK0), DTO_FORCE_DIS 1}. DCN 3.2 and later: DTBCLK_P<otg> on
// DTBCLK0 first (AmdDisplayPixelClock::set_dtbclk_p), then {EN 1, SRC_SEL = otg, DTO_FORCE_DIS 1 where it exists}. Off: EN 0 (DCN
// 3.2+) or SRC_SEL 0 (the reference clock, DCN 3.1). NotSupported on DCN 3.0 (no HDMISTREAMCLK_CNTL; the document gives no step there).
[[nodiscard]] AmdDisplayStatus amd_display_frl_set_stream_clock(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers, AmdDisplayVersion version,
                                                                uint32_t otg, bool enable);

}  // namespace hardware::amd_display
