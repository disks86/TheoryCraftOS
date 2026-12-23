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

// One stream, lit and put out (docs/Hardware/AMD/DisplayCore.md 7.3 and 15.6). `light` runs the fifteen steps of 7.3 in the document's
// order over the blocks of this unit: clocks up (the caller's clock manager), the pixel-rate divider, ODM routing, OPTC/OTG clocks, the
// pixel clock (DP DTO, DTBCLK DTO or the VBIOS SetPixelClock), the OTG timing and global sync, MPC output rate control, OPP pipe clocks
// and formatting, the DPG black, OTG enable and one frame, DRR and the static-screen mask, the link (DIG back end, transmitter ENABLE,
// training through the caller, the DIO stream encoder or the HPO DP encoders for 128b/132b, DSC), the planes under the OTG lock (HUBP,
// DPP, MPC), unblank (DPG to video, the stream encoder), clocks down. `put_out` is the suspend half of 15.6 for one stream: blank (DPG
// black and the stream encoder), OTG off, PHY off (transmitter DISABLE), eDP panel power off, planes out of the MPC tree with their
// HUBP/DPP clocks off and their power domains gated, then the OTG, OPP and DSC clocks off.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFrlTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoFrl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayMpc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOpp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"

namespace hardware::amd_display {

inline constexpr uint32_t kAmdDisplayMaxOdm = 4;
inline constexpr uint32_t kAmdDisplayMaxStreamPlanes = 6;

// One plane of the stream: its pipe (HUBP, DPP and MPCC share the number) and what is programmed into it.
struct AmdDisplayStreamPlane {
  uint8_t pipe = 0;
  uint8_t opp_index = 0;              // which of the stream's OPPs (ODM slice) the plane blends into
  AmdDisplaySurface surface;
  AmdDisplayPlaneAddress address;
  AmdDisplayScaler scaler;
  AmdDisplayBlend blend;
  bool zero_fill_expansion = false, alpha = false;
  uint32_t dppclk_khz = 0, dppclk_reference_khz = 0;   // the DPP DTO (DCN 2+); 0: leave the DTO alone
};

// DSC on the stream (12.6): the engine, its stream and rate control, and the OTG's DSC fields (12.2.4).
struct AmdDisplayStreamDsc {
  uint8_t dsc = 0;
  AmdDscStream stream;
  AmdDscRateControl rate_control;
  uint32_t otg_mode = 1, bytes_per_pixel_u3_28 = 0, slice_width = 0;
};

// The link side of the stream.
struct AmdDisplayStreamLink {
  uint8_t dig = 0;                    // DIO: DIG back end (link encoder) and DP instance; HPO: the HPO DP link encoder
  uint8_t stream_encoder = 0;         // DIO DIG front end, or the HPO DP stream encoder
  uint8_t transmitter = 0;            // the PHY (UNIPHY A..G = 0..6)
  uint8_t hpd = 0;
  uint8_t lanes = 4;
  uint8_t link_rate_code = 0;         // DP: the DPCD link-rate code (8b/10b M/N)
  uint32_t link_rate_kbps = 0;        // 128b/132b: the link bandwidth for the slot count
  uint16_t connector_object_id = 0;
  AmdDisplayDpPanelMode panel_mode = AmdDisplayDpPanelMode::Default;
  AmdDisplayDpStreamAttributes dp;    // DP / eDP stream attributes (timing taken from the stream)
  AmdDisplayHdmiAttributes hdmi;
};

// HDMI FRL on the stream (12.13, Sequences 2.3 to 2.6), DCN 3.0 and later except DCN 3.0.1. The link side is AmdDisplayFrlLink (PHY,
// link encoder, training with its retries and rate fallback, the DTBCLK DTO after training, the output, FRL start, HDMISTREAMCLK); the
// stream side the HPO FRL stream encoder (2.5) with its info packets and, with DSC, the CVTEM PPS packets (2.6).
struct AmdDisplayStreamFrl {
  IAmdDisplayFrlPhy* phy = nullptr;       // the VBIOS transmitter calls of FRL (non-owning; required)
  II2cBus* ddc = nullptr;                 // the sink's DDC bus for SCDC (non-owning; required)
  // phy (transmitter, HPO engine), rate (the first to try; put_out: the rate the link trained at), ips_v2, rc_compress_disable,
  // attempts and training. The otg, pixel clock, depth, encoding, DPREFCLK and DTBCLK request are the stream's and are filled in here.
  AmdDisplayFrlLinkConfig link;
  // The borrow mode, packets per line and tribyte widths of the caller's FRL capacity computation, and the DSC mode (Off without DSC,
  // not Off with it). The encoding, depth, ODM segments and the active and blank widths are the stream's and are filled in here.
  AmdDisplayFrlStreamAttributes attributes;
  const AmdDisplayFrlPackets* packets = nullptr;   // the info packets (none: left alone)
  ConstByteView pps;                      // with DSC: the 128-byte PPS for the CVTEM packets
  AmdDisplayFrlCvtemTiming cvtem;         // with DSC: slices, slice width and target rate (the horizontal timing is the stream's)
};

struct AmdDisplayStreamConfig {
  uint8_t otg = 0;
  uint8_t opps[kAmdDisplayMaxOdm] = {};
  uint8_t opp_count = 1;
  AmdDisplayTiming timing;
  AmdDisplayGlobalSync sync;
  AmdDisplayClockSignal clock_signal = AmdDisplayClockSignal::DisplayPort;
  uint32_t pixel_clock_100hz = 0;
  uint32_t bpc = 8;
  uint32_t dprefclk_khz = 0;
  AmdDtbclkDtoRequest dtbclk;         // 128b/132b DP and HDMI FRL
  uint8_t pll = 0;                    // the PLL a VBIOS SetPixelClock programs
  uint32_t pixel_rate_k1 = 1, pixel_rate_k2 = 1;      // DCN 3.2+ OTG_PIXEL_RATE_DIV
  bool drr = false;
  AmdDisplayDrr drr_range;
  uint32_t static_screen_events = 0;  // other events of OTG_STATIC_SCREEN_EVENT_MASK; 0x80 is added when DRR is on
  uint32_t static_screen_frames = 2;
  AmdDisplayFmtFormat format;
  uint32_t mpc_output_bits = 10;
  AmdDisplayBlackSpace black = AmdDisplayBlackSpace::RgbFull;
  AmdDisplayStreamLink link;
  const AmdDisplayStreamDsc* dsc = nullptr;
  const AmdDisplayStreamFrl* frl = nullptr;   // HDMI FRL (clock_signal and timing.signal HdmiFrl)
  ArrayView<const AmdDisplayStreamPlane> planes;
};

// The steps the caller owns: the clock manager of 15.1 (what to raise and lower is the bandwidth model's decision) and the sink side of
// link training (DPCD through the AUX channel, the trainers of 12.12).
class IAmdDisplayStreamHooks {
 public:
  virtual AmdDisplayStatus raise_clocks() = 0;   // 7.3 step 1
  virtual AmdDisplayStatus train_link() = 0;     // 7.3 step 12, DP only, after the transmitter is enabled (FRL trains over SCDC here)
  virtual AmdDisplayStatus lower_clocks() = 0;   // 7.3 step 15

 protected:
  IAmdDisplayStreamHooks() = default;
  ~IAmdDisplayStreamHooks() = default;
};

// One frame of the timing in microseconds, rounded up (v_total x h_total / pixel clock); 0 for a zero clock.
[[nodiscard]] uint64_t amd_display_frame_us(const AmdDisplayTiming& timing, uint32_t pixel_clock_100hz);

class AmdDisplayStream {
 public:
  AmdDisplayStream(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity, IAmdDisplayVbios& vbios)
      : registers_(registers), time_(time), identity_(identity), group_(amd_dcn_group(identity.version)), vbios_(vbios),
        otg_(registers, time, identity.version), opp_(registers, time, identity.version), mpc_(registers, time, identity.version),
        hubp_(registers, time, identity.version), dpp_(registers, time, identity.version), dsc_(registers, time, identity.version),
        clocks_(registers, time, identity.version), pixel_clock_(registers, time, identity.version),
        link_encoder_(registers, time, identity.version), stream_encoder_(registers, time, identity.version),
        hpo_link_(registers, time, identity), hpo_stream_(registers, time, identity), frl_link_(registers, time, identity),
        frl_stream_(registers, time, identity) {}

  // 7.3. Stops at the first failure and returns it (the stream is left as far as it got; put_out takes it down again).
  // HDMI FRL: step 5 selects the FRL pixel clock source (12.7); step 12 routes the OTG to the HPO FRL encoders (OTG_OUT_MUX), brings the
  // link up (Sequences 2.3 steps 1 to 7, training over SCDC instead of the train_link hook), then enables the stream encoder, sets its
  // attributes, the info packets and, with DSC, the CVTEM PPS (2.3 step 8, 2.5, 2.6); step 14 unblanks the FRL stream encoder. A sink
  // without FRL (SCDC sink version 0) is NotSupported with the link off and the OTG back on the DIO (the caller lights it as TMDS);
  // frl_result() tells what the training found.
  [[nodiscard]] AmdDisplayStatus light(const AmdDisplayStreamConfig& config, IAmdDisplayStreamHooks& hooks);
  // 15.6, one stream. HDMI FRL: the FRL stream encoder blanked, the OTG off, the link down (HDMISTREAMCLK, link encoder, PHY at
  // frl->link.rate), the OTG back on the DIO, the stream's DTO off.
  [[nodiscard]] AmdDisplayStatus put_out(const AmdDisplayStreamConfig& config);
  // The outcome of the last FRL link bring-up.
  [[nodiscard]] const AmdDisplayFrlLinkResult& frl_result() const { return frl_result_; }

 private:
  [[nodiscard]] AmdDisplayStatus validate(const AmdDisplayStreamConfig& config) const;
  [[nodiscard]] AmdDisplayDpgSlice slice(const AmdDisplayStreamConfig& config, uint32_t index) const;
  [[nodiscard]] AmdDisplayStatus program_pixel_clock(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus program_opps(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus blank_opps(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus enable_link(const AmdDisplayStreamConfig& config, IAmdDisplayStreamHooks& hooks);
  [[nodiscard]] AmdDisplayStatus enable_hpo_dp(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus enable_frl(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus disable_frl(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus enable_dsc(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus connect_planes(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus unblank(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdDisplayStatus blank_encoder(const AmdDisplayStreamConfig& config);
  [[nodiscard]] AmdVbiosTransmitter transmitter(const AmdDisplayStreamConfig& config) const;

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayIdentity identity_;
  AmdDcnGroup group_;
  IAmdDisplayVbios& vbios_;
  AmdDisplayOtg otg_;
  AmdDisplayOpp opp_;
  AmdDisplayMpc mpc_;
  AmdDisplayHubp hubp_;
  AmdDisplayDpp dpp_;
  AmdDisplayDsc dsc_;
  AmdDisplayClocks clocks_;
  AmdDisplayPixelClock pixel_clock_;
  AmdDisplayLinkEncoder link_encoder_;
  AmdDisplayStreamEncoder stream_encoder_;
  AmdDisplayHpoDpLinkEncoder hpo_link_;
  AmdDisplayHpoDpStreamEncoder hpo_stream_;
  AmdDisplayHpoFrlLinkEncoder frl_link_;
  AmdDisplayHpoFrlStreamEncoder frl_stream_;
  AmdDisplayFrlLinkResult frl_result_;
};

}  // namespace hardware::amd_display
