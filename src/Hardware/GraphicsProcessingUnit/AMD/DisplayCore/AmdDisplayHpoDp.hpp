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

// The HPO DisplayPort engines of DCN 3.1 and later: 128b/132b (UHBR) links (docs/Hardware/AMD/DisplayCore.md 12.13 and
// DisplayCore.Sequences.md section 1). The HPO DP link encoder (DP_LINK_ENC, DP_DPHY_SYM32: enable, training and test patterns, the
// time-slot allocation table and the VC rate of each stream), the HPO DP stream encoder (DP_STREAM_ENC, DP_SYM32_ENC: enable, the mapping
// to a link, unblank and blank with the pixel-to-symbol and clock-ramp-adjuster FIFOs, pixel format, MSA, the minimum hblank symbol
// width, the secondary data packets through the encoder's own VPG, the DSC PPS and audio), the DCCG clocks of a stream (Sequences 1.1),
// the OTG output mux, the bandwidth arithmetic of Sequences 1.6 and the SST payload allocation with ACT.
//
// The PHY itself comes up through the VBIOS DIG1TransmitterControl (the AtomBios unit's; Sequences 1.2): the caller makes that call
// before enable() and gives the TX FFE presets through it. No state is kept; each encoder must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// --- Bandwidth (Sequences 1.6) -----------------------------------------------------------------------------------------------------

// 128b/132b link rates in units of 10 Mb/s per lane (the VBIOS pixel_clock argument divided by 1000): UHBR10, UHBR13.5, UHBR20.
inline constexpr uint32_t kAmdDisplayUhbr10 = 1000, kAmdDisplayUhbr13_5 = 1350, kAmdDisplayUhbr20 = 2000;
inline constexpr uint32_t kAmdDisplayHpoSlotsPerMtp = 64;

// Link bandwidth in kb/s: rate x 10000 x lanes x 0.9671 (the 128b/132b efficiency), computed exactly as rate x lanes x 9671. 0 for a
// rate that is not a UHBR rate or a lane count other than 1, 2, 4.
[[nodiscard]] uint64_t amd_display_uhbr_bandwidth_kbps(uint32_t rate_10mbps, uint32_t lanes);

// The average time slots per MTP of a stream, as the fraction numerator / denominator = stream kb/s x 64 / link kb/s.
struct AmdDisplayHpoSlots {
  uint64_t numerator = 0, denominator = 1;
  uint32_t count = 0;                  // ceil(average): the slots the stream is given
};
// BadArgument for a zero stream or link, or a stream that needs more than 64 slots.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_slots(uint64_t stream_kbps, uint64_t link_kbps, AmdDisplayHpoSlots* out);
// STREAM_VC_RATE_X = floor(average), STREAM_VC_RATE_Y = ceil(fraction x 2^25), a Y of 2^25 carried into X.
struct AmdDisplayHpoVcRate {
  uint32_t x = 0, y = 0;
};
[[nodiscard]] AmdDisplayHpoVcRate amd_display_hpo_vc_rate(const AmdDisplayHpoSlots& slots);
// HBLANK_MINIMUM_SYMBOL_WIDTH = floor(h_blank_time / MTP_time x average slots), MTP_time = 64 x 128 / link kb/s. With the average slots
// of amd_display_hpo_slots the link bandwidth cancels: floor(h_blank x stream kb/s / (pixel kHz x 128)). BadArgument for a zero pixel
// clock or a width above the 16-bit field.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_hblank_width(uint32_t h_blank_pixels, uint32_t pixel_clock_khz, uint64_t stream_kbps, uint32_t* width);
// MST: PBN per slot = (link kb/s / 8000) / 54 and a stream's PBN = kb/s x 64 / (54 x 8 x 1000), both as numerator / denominator (the
// topology manager rounds them as its protocol requires).
struct AmdDisplayRatio {
  uint64_t numerator = 0, denominator = 1;
};
[[nodiscard]] AmdDisplayRatio amd_display_pbn_per_slot(uint64_t link_kbps);
[[nodiscard]] AmdDisplayRatio amd_display_stream_pbn(uint64_t stream_kbps);

// --- OTG output (12.13) ------------------------------------------------------------------------------------------------------------

enum class AmdDisplayOtgOutput : uint8_t { Dio, HpoFrl, HpoDp };
// OTG_CONTROL.OTG_OUT_MUX: 0 DIO, 1 HPO FRL, 2 HPO DP; on DCN 4.0.1 1 is reserved and 2 selects the HPO for FRL and DP alike.
[[nodiscard]] AmdDisplayStatus amd_display_set_otg_output(AmdDisplayRegisterMap& registers, AmdDisplayVersion version, uint32_t otg,
                                                          AmdDisplayOtgOutput output);

// --- Stream clocks (Sequences 1.1) -------------------------------------------------------------------------------------------------

struct AmdDisplayHpoStreamClocks {
  uint32_t otg = 0;
  uint32_t stream_encoder = 0;         // the HPO DP stream encoder
  uint32_t phy = 0;                    // the PHY the link runs on, 0..6 = A..G
  AmdDtbclkDtoRequest dtbclk;          // the OTG's DTBCLK DTO (pixel rate, DTBCLK, ODM, encoding)
};
// 1. DTBCLK_P of the OTG on DTBCLK0; 2. the OTG's DTBCLK DTO; 3. DPSTREAMCLK: DCN 3.1 the per-pipe enable of the OTG, DCN 3.1.4 and
// later DPSTREAMCLK<encoder> on the OTG; 4. SYMCLK32_SE<encoder> on the PHY's PHYD32CLK (Yellow Carp B0 remaps C to F and D to G).
[[nodiscard]] AmdDisplayStatus amd_display_hpo_enable_stream_clocks(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers,
                                                                    const AmdDisplayIdentity& identity, const AmdDisplayHpoStreamClocks& stream);
// The reverse: SYMCLK32_SE<encoder> SRC_SEL 0 and EN 0, DPSTREAMCLK off, the DTBCLK DTO off.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_disable_stream_clocks(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers,
                                                                     const AmdDisplayIdentity& identity, const AmdDisplayHpoStreamClocks& stream);
// The PHYD32CLK index SYMCLK32_SE_SRC_SEL takes for a PHY (0..6 = A..G; Yellow Carp B0: C is 5, D is 6). False for a PHY beyond G.
[[nodiscard]] bool amd_display_phyd32clk_index(const AmdDisplayIdentity& identity, uint32_t phy, uint32_t* index);

// --- Link encoder (Sequences 1.2, 1.6) ---------------------------------------------------------------------------------------------

// DP_DPHY_SYM32_CONTROL.MODE.
enum class AmdDisplayHpoMode : uint8_t { Tps1 = 0, Tps2 = 1, Active = 2, TestPattern = 3 };
// TP_SELECT<lane> and TP_PRBS_SEL<lane> in test-pattern mode.
enum class AmdDisplayHpoLanePattern : uint8_t { Tps1 = 0, Tps2 = 1, Prbs = 2, Custom = 3, SquareWave = 4 };
enum class AmdDisplayHpoPrbs : uint8_t { Prbs7 = 0, Prbs9 = 1, Prbs11 = 2, Prbs15 = 3, Prbs23 = 4, Prbs31 = 5 };
struct AmdDisplayHpoLaneTest {
  AmdDisplayHpoLanePattern pattern = AmdDisplayHpoLanePattern::Tps1;
  AmdDisplayHpoPrbs prbs = AmdDisplayHpoPrbs::Prbs7;
};
// One virtual channel of the time-slot allocation table: the HPO stream encoder feeding it and its slot count.
struct AmdDisplayHpoVcSlots {
  uint8_t stream_encoder = 0;
  uint8_t slots = 0;
};
inline constexpr uint32_t kAmdDisplayHpoMaxVcs = 4;
inline constexpr uint32_t kAmdDisplayHpoCustomPatternBytes = 33;   // 264 bits, three bytes in each of TP_CUSTOM0..10

class AmdDisplayHpoDpLinkEncoder {
 public:
  AmdDisplayHpoDpLinkEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity);

  // DCN 3.1 and later with HPO DP link encoders (DisplayCore.Tables.md section 1).
  [[nodiscard]] bool supported() const { return links_ != 0; }
  [[nodiscard]] uint32_t link_encoders() const { return links_; }

  // Enable: read DP_DPHY_SYM32_STATUS.STATUS; DP_LINK_ENC_CLOCK_EN = 1; if the DPHY was not running, pulse DPHY_RESET 1 then 0; then
  // DP_DPHY_SYM32_CONTROL {DPHY_ENABLE = 1, PRECODER_ENABLE = 1, NUM_LANES = 0/1/3 for 1/2/4 lanes}. BadArgument for another lane count.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t link, uint32_t lanes);
  // DPHY_ENABLE = 0, then the clock enable = 0.
  [[nodiscard]] AmdDisplayStatus disable(uint32_t link);
  // MODE = TPS1 / TPS2 (training) or link active. TestPattern only through set_test_pattern.
  [[nodiscard]] AmdDisplayStatus set_mode(uint32_t link, AmdDisplayHpoMode mode);
  // Per-lane test patterns (one entry per lane, 1..4 lanes): TP_SELECT<lane> and TP_PRBS_SEL<lane>, then MODE = 3.
  [[nodiscard]] AmdDisplayStatus set_test_pattern(uint32_t link, ArrayView<const AmdDisplayHpoLaneTest> lanes);
  // The 264-bit custom pattern into DP_DPHY_SYM32_TP_CUSTOM0..10, three bytes per register, least significant byte first.
  [[nodiscard]] AmdDisplayStatus set_custom_pattern(uint32_t link, ConstByteView pattern);
  // DP_DPHY_SYM32_TP_SQ_PULSE.TP_SQ_PULSE_WIDTH (the square-wave test pattern).
  [[nodiscard]] AmdDisplayStatus set_square_wave(uint32_t link, uint32_t width);

  // Sequences 1.6 step 2: DP_DPHY_SYM32_SAT_VC<k> {SAT_STREAM_SOURCE, SAT_SLOT_COUNT} for the given channels and 0 for the rest, then
  // SAT_UPDATE = 1 (apply with the next ACT) or 2 (at once), and wait SAT_UPDATE_PENDING = 0 (100 us x 200). BadArgument for more than
  // four channels, a stream encoder the part does not have, or more than 64 slots together.
  [[nodiscard]] AmdDisplayStatus set_slots(uint32_t link, ArrayView<const AmdDisplayHpoVcSlots> channels, bool apply_at_act);
  // Sequences 1.6 step 4: DP_DPHY_SYM32_VC_RATE_CNTL<encoder> {X, Y}; wait RATE_UPDATE_PENDING = 0 (1 us x 10).
  [[nodiscard]] AmdDisplayStatus set_vc_rate(uint32_t link, uint32_t stream_encoder, const AmdDisplayHpoVcRate& rate);
  // Whether a USB-C PHY is in DP alternate mode (RDPCSTX_PHY_CNTL6.RDPCS_PHY_DPALT_DISABLE = 0).
  [[nodiscard]] AmdDisplayStatus dp_alt_mode(uint32_t phy, bool* alt_mode);

 private:
  [[nodiscard]] AmdDisplayStatus check(uint32_t link) const;

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  uint32_t links_ = 0, streams_ = 0;
};

// --- Stream encoder (Sequences 1.3 to 1.5) -----------------------------------------------------------------------------------------

// UNCOMPRESSED_PIXEL_ENCODING: 0 RGB or YCbCr 4:4:4, 1 4:2:2, 2 4:2:0, 3 Y-only.
struct AmdDisplayHpoPixelFormat {
  AmdDisplayDpEncoding encoding = AmdDisplayDpEncoding::Rgb;
  uint32_t bpc = 8;                    // 6, 8, 10, 12
  bool dsc = false;                    // PIXEL_ENCODING_TYPE = 1: a DSC-compressed stream
};
// The nine MSA registers of Sequences 1.4 (lane 0 in [7:0] .. lane 3 in [31:24]).
struct AmdDisplayHpoMsa {
  uint32_t words[9] = {};
};
// BadArgument for an interlaced timing (not supported on this path), totals or porches that do not fit, a value beyond its MSA field
// (16 bits; sync widths 15 bits) or a pixel clock beyond 48 bits.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_msa(const AmdDisplayTiming& timing, uint64_t pixel_clock_hz, uint8_t misc0, uint8_t misc1,
                                                   AmdDisplayHpoMsa* out);
// MISC0 as 12.9.1 (amd_display_dp_misc); MISC1 bit 6 = colorimetry in the VSC SDP, bit 7 = Y-only.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_misc(const AmdDisplayDpStreamAttributes& attributes, uint8_t* misc0, uint8_t* misc1);

// The SDPs of Sequences 1.5: VSC in GSP slot 0, SPD 2, HDR static metadata 3 (unless the firmware owns it), adaptive sync 5 (start-of-
// frame referenced, on `adaptive_sync_line`).
struct AmdDisplayHpoPackets {
  AmdDisplayDpPackets packets;
  uint32_t adaptive_sync_line = 0;
};

class AmdDisplayHpoDpStreamEncoder {
 public:
  AmdDisplayHpoDpStreamEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity);

  [[nodiscard]] bool supported() const { return streams_ != 0; }
  [[nodiscard]] uint32_t stream_encoders() const { return streams_; }
  // The VPG instance that belongs to a stream encoder: the one whose registers lie in the encoder's register block.
  [[nodiscard]] AmdDisplayStatus vpg_instance(uint32_t se, uint32_t* vpg) const;

  // 1.3 enable: the clock; DP_SYM32_ENC_RESET pulse with RESET_DONE waits (1 us x 10); DP_SYM32_ENC_ENABLE = 1; then the stream mapper
  // routes the encoder to HPO link encoder `link`.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t se, uint32_t link);
  // DP_SYM32_ENC_ENABLE = 0, then the clock enable = 0.
  [[nodiscard]] AmdDisplayStatus disable(uint32_t se);
  // 1.3 unblank (after training and the payload): the input mux on the OTG, VID_STREAM_ENABLE, the pixel-to-symbol FIFO reset pulse and
  // enable, the clock-ramp-adjuster FIFO reset pulse, the CRC when asked, the ramp-adjuster FIFO enable. Timeout when a RESET_DONE does
  // not follow (1 us x 10).
  [[nodiscard]] AmdDisplayStatus unblank(uint32_t se, uint32_t otg, bool crc);
  // 1.3 blank: VID_STREAM_ENABLE = 0; wait VID_STREAM_STATUS = 0 (10 us x 5000); SDP_STREAM_ENABLE = 0; both FIFO enables 0. On a
  // Timeout the stream enable stays 0 and the rest is still done.
  [[nodiscard]] AmdDisplayStatus blank(uint32_t se);
  // Pixel format (1.3). `running`: the format of a running stream changes, so the pixel-format and MSA double buffers are enabled first.
  [[nodiscard]] AmdDisplayStatus set_pixel_format(uint32_t se, const AmdDisplayHpoPixelFormat& format, bool running);
  // The MSA (1.4): DP_SYM32_ENC_VID_MSA0..8; on parts with DP_SYM32_ENC_VID_MSA_CONTROL the MSA transmission stays as it is.
  [[nodiscard]] AmdDisplayStatus set_msa(uint32_t se, const AmdDisplayHpoMsa& msa);
  // HBLANK_MINIMUM_SYMBOL_WIDTH (1.3).
  [[nodiscard]] AmdDisplayStatus set_hblank_width(uint32_t se, uint32_t width);
  // 1.5: each valid packet into its GSP slot of the encoder's VPG with continuous transmission; an invalid one stops (its continuous bit
  // cleared); SDP_STREAM_ENABLE = 1 when any packet is sent.
  [[nodiscard]] AmdDisplayStatus set_packets(uint32_t se, const AmdDisplayHpoPackets& packets, bool immediate = true);
  // Stop the info packets only: the continuous bits of GSP slots 0, 2 and 3; SDP_STREAM_ENABLE = 0 unless an audio packet type
  // (ASP/ATP/AIP/ACM) is still enabled.
  [[nodiscard]] AmdDisplayStatus stop_info_packets(uint32_t se);
  // 1.5 DSC PPS: GSP_CONTROL11.GSP_PAYLOAD_SIZE = 3, header 0, 0x10, 127, 0, PPS bytes 0..127 in slots 11..14, line 2, VB-ID bit 6 on
  // line 3, continuous, SDP_STREAM_ENABLE = 1. An empty view turns it off (continuous 0, payload size 0). BadArgument for a PPS that is
  // not 128 bytes.
  [[nodiscard]] AmdDisplayStatus set_pps(uint32_t se, ConstByteView pps, bool immediate = true);
  // 1.5 audio: the input mux on Azalia stream `azalia`, DP_STREAM_ENC_APG_CLOCK_EN where the field exists, ASP/ATP/AIP on,
  // SDP_STREAM_ENABLE = 1. Off: ASP/ATP/AIP off (the rest is left to blank()).
  [[nodiscard]] AmdDisplayStatus set_audio(uint32_t se, uint32_t azalia, bool enable);

  static constexpr uint32_t kPpsBytes = 128;

 private:
  [[nodiscard]] AmdDisplayStatus check(uint32_t se) const;
  [[nodiscard]] AmdDisplayStatus gsp_update(uint32_t se, uint32_t slot, const AmdFieldValue* fields, uint32_t count);
  [[nodiscard]] AmdDisplayStatus fifo_reset(uint32_t se, AmdDisplayField reset, AmdDisplayField done);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  uint32_t streams_ = 0, links_ = 0;
};

// --- SST payload and ACT (Sequences 1.6) --------------------------------------------------------------------------------------------

struct AmdDisplayHpoPayload {
  uint32_t link = 0;                   // HPO link encoder
  uint32_t stream_encoder = 0;         // HPO stream encoder
  uint32_t lanes = 4;                  // the trained lane count (for the link-loss check while waiting for ACT)
  AmdDisplayHpoSlots slots;            // from amd_display_hpo_slots
};
// 1. The sink's payload table: DPCD 0x2C0 = 1, then 0x1C0..0x1C2 = {VC 1, start slot 0, slot count}; poll 0x2C0 bit 0 every 5 ms, 30
//    times. 2. The source table (set_slots, apply at the next ACT). 3. ACT: poll 0x2C0 bit 1 every 5 ms, 30 times, and stop as Failed
//    when clock recovery, channel equalisation or symbol lock of a lane or the interlane alignment is lost (DPCD 0x202..0x204). 4. The
//    VC rate. Failed on an AUX failure or a lost link, Timeout when the sink does not confirm.
[[nodiscard]] AmdDisplayStatus amd_display_hpo_allocate_sst_payload(AmdDisplayHpoDpLinkEncoder& link, IDpcdAux& aux, driver::ITimeSource& time,
                                                                    const AmdDisplayHpoPayload& payload);

inline constexpr uint32_t kAmdDisplayDpcdPayloadAllocateSet = 0x1C0;
inline constexpr uint32_t kAmdDisplayDpcdPayloadTableUpdateStatus = 0x2C0;

}  // namespace hardware::amd_display
