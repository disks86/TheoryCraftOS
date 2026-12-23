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

// The DIO stream encoder of DCN 1.0 to 3.2 (the DIG front end, docs/Hardware/AMD/DisplayCore.md 12.9): DP pixel format, MSA and the
// video M/N, the MST stream rate, DP blank and unblank per generation (with the DCN 3.1.4+ DIG resync FIFO), the HDMI/DVI attributes
// (deep colour, scrambling, the VBI and info-frame controls, AV mute), SCDC over the DDC bus, generic packets through the AFMT (DCN 1.x,
// 2.x) or the VPG (DCN 3.0+), the HDMI and DP packet slots, and the DSC PPS over DP (DCN 3.0+). DCN 3.5 and later added DIG front-end
// clock and enable registers whose programming the document does not give: there the encoder reports NotSupported.
//
// The VBIOS DIGxEncoderControl SETUP call of HDMI/DVI is the AtomBios unit's and comes before hdmi_setup / dvi_setup. No state is kept;
// each stream encoder must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// DP_PIXEL_ENCODING codes (12.9.1).
enum class AmdDisplayDpEncoding : uint8_t { Rgb = 0, YCbCr422 = 1, YCbCr444 = 2, RgbWideGamut = 3, YOnly = 4, YCbCr420 = 5 };
// The colorimetry the MSA describes.
enum class AmdDisplayColorimetry : uint8_t { RgbFullRange, RgbLimitedRange, Bt601, Bt709 };

struct AmdDisplayDpStreamAttributes {
  AmdDisplayTiming timing;            // totals, actives, porches, syncs, polarities, interlace
  AmdDisplayDpEncoding encoding = AmdDisplayDpEncoding::Rgb;
  uint32_t bpc = 8;                   // 6, 8, 10, 12 (16 only in DP_COMPONENT_DEPTH; the MSA has no code for it)
  AmdDisplayColorimetry colorimetry = AmdDisplayColorimetry::RgbFullRange;
  bool colorimetry_in_vsc = false;    // MISC1 bit 6: the colorimetry is in the VSC SDP (4:2:0, extended colorimetry)
};
// MISC0 and MISC1 of 12.9.1. BadArgument for a depth without an MSA code.
[[nodiscard]] AmdDisplayStatus amd_display_dp_misc(const AmdDisplayDpStreamAttributes& attributes, uint8_t* misc0, uint8_t* misc1);
// Video M for N = 0x8000: N x pixel clock / (link rate code x 27000 kHz). BadArgument for a zero rate or an M above 24 bits.
[[nodiscard]] AmdDisplayStatus amd_display_dp_video_m(uint32_t pixel_clock_khz, uint32_t link_rate_code, uint32_t* m);
inline constexpr uint32_t kAmdDisplayDpVideoN = 0x8000;

struct AmdDisplayDpUnblank {
  uint32_t pixel_clock_khz = 0;
  uint32_t link_rate_code = 0;        // DPCD link rate code (6, 10, 20, 30); 0 when the rate is unknown: M/N is left alone
  bool ycbcr420 = false;
  bool two_pixels_per_container = false;   // also 4:2:2 in the encoder's two-pixel mode
  bool two_pixels_per_cycle = false;       // the stream runs at two pixels per cycle (DCN 3.1.4, 3.2)
  uint32_t opp_count = 1;                  // ODM: more than one OPP feeds the stream
};

// HDMI deep colour, scrambling and the TMDS character rate (12.9.3).
struct AmdDisplayHdmiAttributes {
  uint32_t bpc = 8;                   // 8, 10, 12 or 16
  AmdDisplayPixelEncoding encoding = AmdDisplayPixelEncoding::Rgb;
  uint32_t tmds_character_khz = 0;    // above 340000 kHz: scrambling and the 1/40 clock
  bool scramble_below_340 = false;    // the sink asked for scrambling below 340 MHz (LTE_340MCSC)
};

// A generic packet: header bytes HB0..HB3 and 32 payload bytes (the AFMT/VPG slot size).
struct AmdDisplayInfoPacket {
  bool valid = false;
  uint8_t header[4] = {};
  uint8_t payload[32] = {};
};

// The HDMI packets 12.9.4 gives slots for. HF-VSIF and VTEM have no slot on DCN 1.x/2.x for VTEM (BadArgument if valid there).
struct AmdDisplayHdmiPackets {
  AmdDisplayInfoPacket avi, vendor, gamut, spd, hdr_static, hf_vsif, vtem;
};
// The DP SDPs of 12.9.4 (slot 1, the firmware's PSR copy of the VSC, and slot 4, the immediate slot, are not the driver's).
struct AmdDisplayDpPackets {
  AmdDisplayInfoPacket vsc, spd, hdr_static, adaptive_sync;
  bool firmware_owns_hdr = false;     // the HDR static metadata packet is the DMCUB firmware's: slot 3 is skipped
};

enum class AmdDisplayHdmiPacketRole : uint8_t { Avi, Vendor, Gamut, Spd, HdrStatic, HfVsif, Vtem };
// The generic slot of a role (12.9.4): DCN 1.x/2.x 0 AVI, 1 HF-VSIF, 2 gamut, 3 vendor, 4 SPD, 5 HDR; DCN 3.0+ 0 AVI, 1 vendor, 2 gamut,
// 3 SPD, 4 HDR, 5 HF-VSIF, 6 VTEM. False when the generation has no slot for it.
[[nodiscard]] bool amd_display_hdmi_slot(AmdDcnGroup group, AmdDisplayHdmiPacketRole role, uint32_t* slot);

// SCDC at I2C address 0x54 (12.9.3): read the sink version (offset 0x01), write the source version 1 (offset 0x02) when it is 1, then the
// TMDS configuration (offset 0x20): 3 above 340 MHz, 1 for scrambling only, 0 otherwise. Failed on an I2C failure.
[[nodiscard]] AmdDisplayStatus amd_display_scdc_configure(II2cBus& ddc, uint32_t tmds_character_khz, bool scramble_below_340);
inline constexpr uint8_t kAmdDisplayScdcAddress = 0x54;
inline constexpr uint32_t kAmdDisplayScramblingThresholdKhz = 340000;

// Load one VPG generic packet slot (0..14; DCN 3.0+) of VPG instance `vpg` and mark it for an immediate or a next-frame update: wait for
// the packet memory to be free (VPG_GENERIC_CONFLICT_OCCURED = 0, 10 us x 50), clear the conflict, index the slot, write the header and
// the 32 payload bytes. Shared by the DIO stream encoder and the HPO DP stream encoder (AmdDisplayHpoDp.hpp), whose VPGs are other
// instances of the same block.
[[nodiscard]] AmdDisplayStatus amd_display_vpg_write_packet(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, uint32_t vpg, uint32_t slot,
                                                            const AmdDisplayInfoPacket& packet, bool immediate);

class AmdDisplayStreamEncoder {
 public:
  AmdDisplayStreamEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)) {}

  // DCN 1.0 to 3.2 (see the file comment).
  [[nodiscard]] bool supported() const;

  // 12.9.1: DP_PIXEL_FORMAT, MISC0 (DP_MSA_COLORIMETRY), MISC1 (DP_MSA_MISC), DP_MSA_TIMING_PARAM1..4 (vertical values halved for
  // interlace). With ODM (opp_count > 1) on DCN 2.0+, DP_PIXEL_COMBINE = 1.
  [[nodiscard]] AmdDisplayStatus set_dp_attributes(uint32_t se, const AmdDisplayDpStreamAttributes& attributes, uint32_t opp_count = 1);
  // 12.9.1 M/N: DP_VID_M_N_GEN_EN = 0; DP_VID_N = 0x8000; DP_VID_M; DP_VID_M_N_GEN_EN = 1 with DP_VID_N_MUL.
  [[nodiscard]] AmdDisplayStatus set_video_mn(uint32_t se, uint32_t pixel_clock_khz, uint32_t link_rate_code, bool n_mul);
  // 12.9.1 MST stream rate: X = the integer part of the average slots per MTP, Y = ceil(fraction x 2^26), given as
  // slots_numerator / slots_denominator; then wait DP_MSE_RATE_UPDATE_PENDING = 0 (10 us x 50).
  [[nodiscard]] AmdDisplayStatus set_mst_rate(uint32_t se, uint64_t slots_numerator, uint64_t slots_denominator);
  // 12.9.2 unblank per generation (DCN 1.0; DCN 2.0 to 3.2 with the DIG_START pulse where the field exists and the DIG resync FIFO
  // where DIG_FIFO_CTRL0 exists). Timeout when DP_VID_STREAM_STATUS does not clear (10 us x 5000); the stream stays disabled.
  [[nodiscard]] AmdDisplayStatus dp_unblank(uint32_t se, const AmdDisplayDpUnblank& parameters);
  // 12.9.2 blank: nothing when the stream is off; else stop at the next vertical blank, wait DP_VID_STREAM_STATUS = 0 (10 us x 10020),
  // then DP_STEER_FIFO_RESET = 1. Timeout leaves the FIFO alone (resetting it earlier sticks the status at 1).
  [[nodiscard]] AmdDisplayStatus dp_blank(uint32_t se);

  // 12.9.3 HDMI: the TMDS setup (DIG_CLOCK_PATTERN 0x1F with the DIG_START pulse of the DCN 3.0 stream encoder), DIG_FE_CNTL pixel
  // encoding, HDMI_CONTROL (packet generator, keep-out, deep colour, scrambling), the VBI packets (GC, null; no ACP), the audio
  // info frame on line 2, and AV mute off.
  [[nodiscard]] AmdDisplayStatus hdmi_setup(uint32_t se, const AmdDisplayHdmiAttributes& attributes);
  // DVI: the TMDS setup and DIG_FE_CNTL {TMDS_PIXEL_ENCODING = 0, TMDS_COLOR_FORMAT = 0}.
  [[nodiscard]] AmdDisplayStatus dvi_setup(uint32_t se);
  // HDMI_GC.HDMI_GC_AVMUTE.
  [[nodiscard]] AmdDisplayStatus set_av_mute(uint32_t se, bool mute);

  // Load one generic packet slot (AFMT on DCN 1.x/2.x, slots 0..7; VPG on DCN 3.0+, slots 0..14) and mark it for an immediate update
  // or one at the next frame. Timeout when the hardware keeps reading the packet memory (10 us x 50).
  [[nodiscard]] AmdDisplayStatus write_generic_packet(uint32_t se, uint32_t slot, const AmdDisplayInfoPacket& packet, bool immediate);
  // 12.9.4 HDMI: each valid packet in its slot, sent every frame on line 2; invalid ones stop; HDMI_DB_DISABLE = 1.
  [[nodiscard]] AmdDisplayStatus set_hdmi_packets(uint32_t se, const AmdDisplayHdmiPackets& packets, bool immediate = true);
  // 12.9.4 DP: VSC slot 0, SPD 2, HDR 3 (unless the firmware owns it), adaptive sync 5; DP_SEC_CNTL GSP0/2/3/5 enables; then
  // DP_SEC_STREAM_ENABLE = 1 when any bit of DP_SEC_CNTL is set (audio shares the register).
  [[nodiscard]] AmdDisplayStatus set_dp_packets(uint32_t se, const AmdDisplayDpPackets& packets, bool immediate = true);
  // 12.9.4 DSC PPS over DP (DCN 3.0+): the 128-byte PPS in slots 11..14 with header 0, 0x10, 127, 0, sent every frame on line 2 with
  // VB-ID bit 6 on line 3; an empty view turns it off (GSP11_ENABLE = 0, GSP11_PPS = 0).
  [[nodiscard]] AmdDisplayStatus set_dp_pps(uint32_t se, ConstByteView pps, bool immediate = true);

  static constexpr uint32_t kPpsBytes = 128;

 private:
  [[nodiscard]] AmdDisplayStatus check(uint32_t se) const;
  [[nodiscard]] AmdDisplayStatus tmds_setup(uint32_t se);
  [[nodiscard]] AmdDisplayStatus enable_dig_fifo(uint32_t se);
  [[nodiscard]] AmdDisplayStatus hdmi_slot_control(uint32_t se, uint32_t slot, bool send);
  [[nodiscard]] bool uses_vpg() const { return amd_dcn_at_least_30(group_); }

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
};

}  // namespace hardware::amd_display
