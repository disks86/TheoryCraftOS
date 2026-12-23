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


// One pipe's output, as a display device lights and stops it (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.1.3, 12.2, 12.4,
// 12.5.2, 12.5.6, 12.6.5, 12.6.6, 12.7, 12.8, 12.9, 12.16.4, 12.16.6):
//
//   skl_output_plan       what a mode set needs for a connector and a mode (IntelDisplaySklOutputPlan.cpp): the transcoder, the
//                         protocol (HDMI, DVI, DP SST, eDP), the pipes (one, or two / four joined, 12.1.4 and 12.10.4), the link
//                         (DP: the lowest 8b/10b or 128b/132b rate and lane count of the source's and the sink's that carries the mode
//                         uncompressed; else DSC at the highest compressed bpp the widest link carries, with FEC on an external 8b/10b
//                         link, 12.10), the M/N values, the 128b/132b time slots, the port clock, PIPE_MISC
//   IntelDisplaySklOutput the commit: IModesetSteps for IntelDisplaySklModeset (pipe DMC, Type-C PHY ownership, the PLL of 12.4 on
//                         versions 9-13 or the PHY's own on 14+, the port's pre-enable through IntelDisplaySklHdmi or
//                         IntelDisplaySklDpPort, watermarks and DBUF, the plane) and IDdiHooks for the port sequences (PLL routing,
//                         DDI IO power, TRANS_CLK_SEL, combo lane power, the transcoder enable, AVI/GCP infoframes, eDP panel power
//                         and backlight)
//
// The framebuffer is linear XRGB8888 in the GGTT (9.1): plane 1 of the pipe shows it 1:1 from (fb_x, fb_y), so that several pipes can
// show parts of one picture; an LSPCON port (12.5.7) runs DP to the chip with the AVI infoframe through it; the CD clock is raised
// first when the mode needs a faster one (12.8). Each pipe's DBUF range is its share of the final set of active pipes (12.9.5, weights = horizontal active sizes), the slices that set needs are powered before the
// plane update and the pipe's DBOX credits are written. A joined set lights every pipe of it (each pipe shows its vertical slice of the
// picture, DSC per pipe when compressed); a 128b/132b link gets its payload table, VC payload and ACT (12.5.2). Self refresh (12.11):
// when the plan asks for it (SklPsrPlan), start_psr() chooses Panel Replay (with selective update from 14), PSR2 (selective fetch on
// 12+, hardware tracking below) or PSR1 for the running output, sends the VSC SDP header the mode needs and enables it; present_damage()
// turns the CPU's dirty rectangle into the selective-update area (12.11.4); the AUX-less ALPM port registers are written in the
// link-training step of 12.5.2. Single-stream only: MST, VRR and HDCP are not used by this commit (status file).
//
// Not synchronised: the device's mutex serialises commits. The waits sleep: thread context only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTrans.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklComboPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLspcon.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPsr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSelFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTypeC.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWatermark.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_skl {

// The power domains of 15.1 for a port's DDI IO, an AUX channel, a pipe and a transcoder on this version (the PowerWells companion's
// names). False for an index the part has no domain for (the domain is then always on, e.g. the transcoder EDP in PG1).
[[nodiscard]] bool skl_ddi_io_domain(const DisplayInfo& info, uint8_t port, power::Domain* out);
[[nodiscard]] bool skl_aux_domain(const DisplayInfo& info, uint8_t channel, bool thunderbolt, power::Domain* out);
[[nodiscard]] bool skl_pipe_domain(uint8_t pipe, power::Domain* out);
[[nodiscard]] bool skl_transcoder_domain(uint8_t transcoder, power::Domain* out);

// The highest 8b/10b link rate the source drives on a port (12.5.2): HBR2 on version 9 (HBR3 on Gemini Lake and on version 10),
// HBR3 from 10 on.
[[nodiscard]] uint32_t skl_source_max_dp_rate(const DisplayInfo& info);
// The 128b/132b rates the source drives on `port` (12.4, 12.6.4-12.6.6), as DP_128B132B_SUPPORTED_LINK_RATES bits (dpcd::kUhbr10,
// kUhbr135, kUhbr20): the DG2 Synopsys, C20 and LT PHYs, each rate that has a PLL state; none over Thunderbolt below version 30, only
// UHBR10 and UHBR20 over it from 30 (the TBT clock codes of 12.6.5).
[[nodiscard]] uint8_t skl_source_uhbr_rates(const DisplayInfo& info, uint8_t port, bool thunderbolt);
// Whether the source can run FEC on `port` (12.10.4: version 12+, or version 11 on ports other than A).
[[nodiscard]] bool skl_source_fec(const DisplayInfo& info, uint8_t port);
// The highest TMDS character rate a port drives (12.5.6): 594 MHz from version 10 (and on Gemini Lake), 300 MHz on Skylake class and
// Broxton; DVI (single link) 165 MHz.
[[nodiscard]] uint32_t skl_source_max_tmds_khz(const DisplayInfo& info, bool dvi);

enum class [[nodiscard]] OutputStatus : uint8_t {
  Ok,
  BadMode,           // no timing, interlaced, or the mode does not fit the plane or the transcoder (12.1.1, 12.2.1)
  LinkTooSlow,       // DP: no rate and lane count of the sink's (and the source's) carries the mode; HDMI/DVI: above the TMDS limit
  NoSink,            // DP: the sink's capabilities could not be read
  NoTranscoder,      // the pipe's transcoder (or transcoder EDP for port A) does not exist
  CdClock,           // the CD clock could not be raised for the mode
  Watermarks,        // the plane's watermarks do not fit the pipe's DBUF (12.9)
  ModeSet,           // a step of 12.1.3 failed (modeset() says which)
  Plane,             // the plane did not take the framebuffer (plane() says why)
  PowerWell,         // the pipe's or the transcoder's well did not come on
};
const char* output_status_name(OutputStatus status);

// What self refresh (12.11) may use on an output: the sink's capabilities (read_psr_sink_caps) and the VBT's PSR block (8.6.7).
struct SklPsrPlan {
  bool wanted = false;                 // the sink answered read_psr_sink_caps (eDP: PSR or Panel Replay; DP: Panel Replay)
  PsrSinkCaps sink;
  PsrVbt vbt;                          // present = false: the VBT gives the device no PSR (PSR1/PSR2 off, Panel Replay may run)
};

// The VSC SDP header (HB0-HB3) the source sends with self refresh, from the DisplayPort and eDP standards: PSR1 revision 2 / length
// 8, PSR2 revision 4 / length 14 (stereo + PSR/PSR2 + Y coordinate), Panel Replay revision 6 / length 16. The hardware fills the
// data (VIDEO_DIP_CTL header select 2, 12.16.6). False for mode None.
[[nodiscard]] bool skl_psr_vsc_header(PsrMode mode, uint8_t out[4]);

// What the commit drives.
struct SklOutputPlan {
  SklConnector connector;
  SklOutputKind drive = SklOutputKind::Hdmi;   // what is sent: HDMI, DVI (an HDMI connector's DVI sink, a DP++ TMDS sink), DP, eDP
  uint8_t pipe = 0, transcoder = 0;
  ModesetConfig modeset;
  uint32_t port_clock = 0;             // kHz: the TMDS character rate, or the DP link rate
  uint8_t lanes = 4;                   // DP lanes
  uint8_t bpc = 8;
  bool hsync_high = false, vsync_high = false;
  bool hdmi_scrambling = false;        // above 340 MHz (the sink has SCDC)
  bool hdmi_infoframes = false;        // the sink is HDMI (not DVI): AVI and GCP are sent
  DpSinkCaps sink;                     // DP
  // The framebuffer the plane shows.
  uint64_t surface = 0;
  uint32_t fb_width = 0, fb_height = 0, pitch = 0;
  uint32_t fb_x = 0, fb_y = 0;         // the pipe's top-left corner in the framebuffer
  // DP link coding and compression.
  bool uhbr = false;                   // 128b/132b
  bool fec = false;                    // FEC on an 8b/10b link (DSC on an external port, 12.10.4)
  bool dsc = false;
  uint32_t link_bpp_x16 = 24 * 16;     // the bpp on the link (the compressed bpp with DSC), 1/16 units
  uint8_t uhbr_slots = 64;             // 128b/132b: the stream's time slots
  uint32_t dsc_min_cdclk_khz = 0;      // the CD clock the compressed pipes need (12.10.1)
  DscConfig dsc_config;
  SklPsrPlan psr;                      // self refresh (12.11)
  // The pipes of the set (modeset.joiner): `pipe` and the ones after it.
  uint8_t pipes() const { return modeset.joiner.pipes > 1 ? modeset.joiner.pipes : uint8_t(1); }
  uint8_t pipe_mask() const { return uint8_t(((1u << pipes()) - 1u) << pipe); }
};

// What a plan may use besides the sink's receiver capabilities.
struct SklPlanExtras {
  bool sink_fec = false;               // DP: DPCD 0x090 FEC_CAPABLE
  DscSinkCaps dsc;                     // DP / eDP: the sink's DSC capabilities (supported = false: none)
  bool thunderbolt = false;            // the Type-C port runs in Thunderbolt-alt mode
  bool edp_dsc_allowed = true;         // VBT block 27: edp_dsc_disable clear
  bool edp_joiner_allowed = false;     // VBT block 27: pipe_joiner
  // eDP MSO (12.5.2): the panel's links (2 or 4, from DPCD 0x7A4; 0 = not split) and its pixel overlap (the EDID's VESA DisplayID
  // block). The mode given to the plan is then the whole picture (skl_mso_full_timing of the EDID's segment timing).
  uint8_t edp_mso_links = 0, edp_mso_overlap = 0;
};
// eDP 1.4 MSO link capabilities (DPCD 0x7A4 [2:0], the number of SST links; eDP standard).
inline constexpr uint32_t kDpcdEdpMsoLinkCaps = 0x7A4;
inline constexpr uint8_t kDpcdEdpMsoLinksMask = 0x07;
// DPCD 0x700 (eDP revision): 3 is eDP 1.4, the first with MSO.
inline constexpr uint32_t kDpcdEdpRevision = 0x700;
inline constexpr uint8_t kEdpRevision14 = 3;
// DPCD FEC capability (DisplayPort standard): 0x090 bit 0.
inline constexpr uint32_t kDpcdFecCapability = 0x090;
inline constexpr uint8_t kDpcdFecCapable = 0x01;
// Reads the FEC capability and the DSC capabilities of a DP sink into `out` (a failed read leaves the feature off).
void skl_read_plan_extras(IDpcdAux& aux, SklPlanExtras* out);

// The horizontal active size of each pipe of a commit's final set of active pipes (the DBUF weights of 12.9.5); 0 for a pipe outside it.
struct SklPipeWidths {
  uint16_t w[4] = {};
  bool mbus_joined = false;   // 12.9.5: the commit runs with the MBUS joined (one pipe A or B on 13+): the joined slice table
};

// The connector's mode as a plan. `sink` is the DP sink's capabilities (DP and eDP drives); `hdmi` what the EDID says of an HDMI sink;
// `extras` the sink's FEC and DSC and the VBT's permissions.
[[nodiscard]] OutputStatus skl_output_plan(const DisplayInfo& info, const SklConnector& connector, SklOutputKind drive, const ModeTiming& mode,
                                           bool hsync_high, bool vsync_high, const DpSinkCaps* sink, const SklHdmiSink& hdmi, uint8_t pipe,
                                           SklOutputPlan* out, const SklPlanExtras& extras = SklPlanExtras{});
// 12.8.4: the CD clock one plan needs (its planes at the per-pipe pixel rate, DSC) and the voltage level of its port clock.
void skl_plan_cdclk_need(const DisplayInfo& info, const SklOutputPlan& plan, uint32_t* need_khz, uint8_t* voltage);

// The layers a commit drives. All references outlive the output; null pointers are parts the device lacks.
struct SklOutputParts {
  driver::IRegisterSpace& r;
  driver::ITimeSource& time;
  const DisplayInfo& info;
  IntelDisplaySklPowerWells& wells;
  IntelDisplaySklTranscoder& transcoder;
  IntelDisplaySklPlane& planes;
  IntelDisplaySklPll& pll;
  IntelDisplaySklDdi& ddi;
  IntelDisplaySklSignalLevels& levels;
  IntelDisplaySklHdmi& hdmi;
  IntelDisplaySklComboPhy& combo;
  IntelDisplaySklDip& dip;
  IntelDisplaySklCdclk& cdclk;
  IntelDisplaySklDbuf& dbuf;
  IntelDisplaySklPmDemand& pm_demand;
  IntelDisplaySklVbt& vbt;
  const WmContext& wm;
  IntelDisplaySklCx0Phy* cx0 = nullptr;       // 14-30
  IntelDisplaySklLtPhy* lt = nullptr;         // 35
  IntelDisplaySklDmc* dmc = nullptr;
  IntelDisplaySklTypeC* typec = nullptr;      // 11+
  IntelDisplaySklPps* pps = nullptr;          // the eDP panel's sequencer
  IntelDisplaySklBacklight* backlight = nullptr;
  IntelDisplaySklDsc* dsc = nullptr;          // 11+ (null: no plan compresses)
};

// The transports of the sink: the DDC (HDMI SCDC) and the AUX channel (DP). Either may be null when the plan does not use it.
struct SklOutputLinks {
  II2cBus* ddc = nullptr;
  IDpcdAux* aux = nullptr;
  IntelDisplaySklLspcon* lspcon = nullptr;   // the probed LSPCON of the port (12.5.7): the AVI infoframe goes through it
};

// 12.8 for a commit of several pipes while none runs: the CD clock and voltage level raised once to what every plan needs (the
// highest pipe minimum, the highest DDI voltage level), with the pipe count of the set. Ok when the clock already suffices.
[[nodiscard]] OutputStatus skl_layout_cdclk(IntelDisplaySklCdclk& cdclk, const DisplayInfo& info, ArrayView<const SklOutputPlan> plans,
                                            bool mbus_joined = false);

// What IntelDisplaySklOutput::retire() switches off besides the plan: an MST stream (12.5.5) of the firmware.
struct SklFirmwareStream {
  bool mst = false;
  uint8_t master = 0;          // MST: the master transcoder (DP_TP_CTL)
  bool keep_port = false;      // MST: another stream of the port is retired after this one
};

class IntelDisplaySklOutput final : public IModesetSteps, public IDdiHooks, private IPsrPhyHooks {
 public:
  explicit IntelDisplaySklOutput(const SklOutputParts& parts) : p_(parts), modeset_(parts.transcoder, *this) {}
  IntelDisplaySklOutput(const IntelDisplaySklOutput&) = delete;
  IntelDisplaySklOutput& operator=(const IntelDisplaySklOutput&) = delete;

  // The whole enable of 12.1.3 and the plane (step 7). `active_pipes`: the other pipes of the commit's final set (running already or
  // lit after this one), `widths` the weights of every pipe of that set (this one's is taken from the plan): the DBUF range is this
  // pipe's share of the final split, so that pipes lit one after the other never overlap. The CD clock for pipes lit after this one
  // is the caller's (skl_layout_cdclk before the first). On a failure everything this call did is undone.
  [[nodiscard]] OutputStatus enable(const SklOutputPlan& plan, const SklOutputLinks& links, uint8_t active_pipes, const SklPipeWidths& widths);
  // Takes over a pipe the firmware lit (7.2): `plan` describes what runs. Its PLL was adopted by IntelDisplaySklTakeover::keep() (on 14+
  // the PHY's own runs on), and the Type-C port's references were taken by IntelDisplaySklTypeC::readout() when `tc_held`. The power
  // domains are counted, plane 1's watermarks and DBUF range are written for the linear framebuffer and the plane is pointed at it;
  // nothing of the mode changes. On a failure nothing is held and the pipe runs on as the firmware left it.
  [[nodiscard]] OutputStatus adopt(const SklOutputPlan& plan, const SklOutputLinks& links, bool tc_held, uint8_t active_pipes, const SklPipeWidths& widths);
  // The disable of 12.1.3 for what enable() lit or adopt() took over.
  void disable();
  // Switches off a pipe the firmware lit that is not kept (7.2: a full mode set follows), with the disable order of 12.1.3 for what
  // `plan` describes, as if adopt() had taken it: every pipe of a joined set with their DSC engines (`plan.dsc`), a 128b/132b
  // stream's VC payload (`plan.uhbr`), and for an MST stream (`firmware.mst`) its VC payload with ACT on the master's DP_TP_CTL
  // (12.5.5). The port itself (link, PLL, Type-C PHY) goes down with the last stream on it: `firmware.keep_port` for the others. The
  // sink is told through `links` when there are any (D3, the payload table, MST off); without an AUX channel only the source side is
  // switched off. False when its power domains could not be taken (the pipe then runs on).
  [[nodiscard]] bool retire(const SklOutputPlan& plan, bool tc_held, const SklOutputLinks& links = SklOutputLinks{},
                            const SklFirmwareStream& firmware = SklFirmwareStream{});
  // Points the running plane at another surface of the same size (a flip: PLANE_SURF last arms it; with self refresh the update
  // waits for the PSR state first, 12.11.3).
  [[nodiscard]] PlaneStatus flip(uint64_t surface);

  // Self refresh (12.11) on the running output, after its planes run: compute_psr with what the commit knows (the mode, the link,
  // DSC, the watermark levels, the guard band and set-context latency), the VSC SDP header, then IntelDisplaySklPsr::enable. Ok with
  // nothing enabled when the plan does not ask for it or nothing is possible (psr_reason() says why). A failure leaves it off and the
  // output lit. disable() stops it first.
  [[nodiscard]] PsrStatus start_psr();
  void stop_psr();
  // The CPU wrote the scanned-out buffer (12.11.3 front-buffer flush): force an update, re-activate.
  void psr_flush();
  // A present() of the framebuffer rectangle (x, y, w, h) the CPU drew into (framebuffer coordinates; FramebufferGpu's dirty
  // rectangle). With PSR2 or Panel Replay selective fetch (12.11.4) only the lines of this pipe it covers are sent: the SU area
  // (compute_su_area), the SEL_FETCH and PSR2_MAN_TRK_CTL writes, armed by the plane's surface write (and on 20+ the TRANS_PUSH
  // frame change); a rectangle outside the pipe changes nothing. Otherwise (PSR1, hardware tracking, or an area that cannot be
  // computed) the front-buffer flush of psr_flush(). Nothing without self refresh.
  void present_damage(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  // Selective fetch is programmed for the running self refresh, and the area of its last commit.
  bool selective_fetch() const { return sf_on_; }
  const SuArea& last_su_area() const { return su_area_; }
  // Around PHY transactions and CD clock changes (6.3, 12.8.5): the first pause exits and waits, the last resume re-activates.
  void psr_pause();
  void psr_resume();
  // The PSR interrupt of this output's transcoder (14), and an IRQ_HPD short pulse of its sink (12.11.3). True when it was this
  // output's and self refresh was switched off for good by it.
  bool psr_interrupt(uint32_t iir);
  bool psr_short_pulse();
  bool psr_enabled() const { return psr_.has_value() && psr_->enabled(); }
  PsrMode psr_mode() const { return psr_.has_value() ? psr_->mode() : PsrMode::None; }
  PsrReason psr_reason() const { return psr_reason_; }
  PsrStatus psr_status() const { return psr_status_; }
  const PsrConfig& psr_config() const { return psr_config_; }

  // The self-refresh data of the connector, for a pipe adopted before the sink was read (the take-over runs before detection).
  void set_psr_plan(const SklPsrPlan& psr) { plan_.psr = psr; }

  // The eDP panel's sequencer and backlight this output switches (null: none). Set before enable() / adopt().
  void set_panel(IntelDisplaySklPps* pps, IntelDisplaySklBacklight* backlight) {
    p_.pps = pps;
    p_.backlight = backlight;
  }

  bool active() const { return active_; }
  const SklOutputPlan& plan() const { return plan_; }
  ModesetStatus modeset_status() const { return modeset_status_; }
  PlaneStatus plane_status() const { return plane_status_; }
  HdmiStatus hdmi_status() const { return hdmi_status_; }
  DpPortStatus dp_status() const { return dp_status_; }
  const DpTrainOutcome& training() const { return training_; }
  LspconStatus lspcon_status() const { return lspcon_status_; }   // the last AVI write through an LSPCON

  // --- IModesetSteps
  bool pipe_dmc_enable(uint8_t pipe) override;
  void pipe_dmc_disable(uint8_t pipe) override;
  bool port_pre_pll() override;
  void port_post_pll_disable() override;
  bool pll_enable() override;
  void pll_disable() override;
  bool port_pre_enable() override;
  void port_post_disable() override;
  bool dsc_enable() override;
  void dsc_disable() override;
  bool pipe_setup(uint8_t pipe) override;
  void pipe_teardown(uint8_t pipe) override;
  bool port_enable() override;
  void port_disable() override;
  void planes_disable(uint8_t pipe) override;

  // --- IDdiHooks
  bool panel_power(bool on) override;
  bool route_clock(bool on) override;
  bool io_power(bool on) override;
  bool trans_clock(bool on) override;
  bool lane_power_up() override;
  bool mso_configure() override;                   // eDP MSO: ICL_PIPE_DSS_CTL1 splitter, segments and overlap (12.5.2, 12.10.4)
  void mso_clear();                                // the splitter fields off again (link down, a failed enable)
  bool sink_setup() override;                      // the sink's DSC decompression (an LSPCON was set to PCON mode at detection)
  bool alpm_configure() override;                  // AUX-less ALPM of eDP Panel Replay (20+): PORT_ALPM_CTL / PORT_ALPM_LFPS_CTL
  bool sdp_lines() override;
  bool dsc_pps() override;
  bool transcoder_enable(uint32_t func_ctl) override;
  void transcoder_disable() override;
  bool vrr(bool on) override { (void)on; return true; }   // the transcoder runs at the fixed refresh rate (no VRR timing generator)
  bool stream_extras(bool on) override;

 private:
  // --- IPsrPhyHooks: DG2's Synopsys PHY lane power state under PSR (12.6.4).
  void psr_lane_power(uint8_t port, bool may_power_down) override;

  // The part of the framebuffer pipe `index` of the set shows.
  struct Slice {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    uint32_t pipe_width = 0;   // the pipe's source width (PIPESRC)
  };
  [[nodiscard]] Slice slice(uint8_t index) const;
  [[nodiscard]] PllOutput pll_output() const;
  [[nodiscard]] bool is_dp() const { return plan_.drive == SklOutputKind::Dp || plan_.drive == SklOutputKind::Edp; }
  [[nodiscard]] bool select_table(BufTransView* out) const;
  [[nodiscard]] bool program_watermarks(uint8_t pipe);
  [[nodiscard]] bool dsc_domain(power::Domain* out) const;
  [[nodiscard]] bool uhbr_payload(bool on);
  [[nodiscard]] OutputStatus raise_cdclk(uint8_t running_pipes);
  // The request of 12.11 for the plan; `wm_known`: the watermark result of the pipe is in wm_ (after pipe_setup).
  [[nodiscard]] PsrRequest psr_request(bool wm_known) const;
  void alpm_port_off();
  void psr_kept_off();
  // Selective fetch (12.11.4) of plane 1 on the single pipe: the context and the plane from the plan and the PSR configuration;
  // sf_commit programs `damage` (pipe coordinates; null: a full update) and, when `arm`, arms it. False when the area could not be
  // computed or programmed (nothing armed).
  [[nodiscard]] SfContext sf_context() const;
  [[nodiscard]] SfPlane sf_plane(const SfRect& damage) const;
  [[nodiscard]] bool sf_commit(const SfRect* damage, bool arm);
  void sf_off();
  void frame_change();
  void fill_port_configs();
  void start(const SklOutputPlan& plan, const SklOutputLinks& links, uint8_t active_pipes, const SklPipeWidths& widths);
  [[nodiscard]] PlaneStatus show_plane();
  [[nodiscard]] bool power_get(bool (*domain_of)(const DisplayInfo&, uint8_t, power::Domain*), uint8_t index, uint32_t bit);
  void power_put(bool (*domain_of)(const DisplayInfo&, uint8_t, power::Domain*), uint8_t index, uint32_t bit);

  SklOutputParts p_;
  IntelDisplaySklModeset modeset_;
  SklOutputPlan plan_;
  SklOutputLinks links_;
  HdmiPortConfig hdmi_;
  DpPortConfig dp_;
  Cx0PortConfig phy_;
  BufTransView table_;
  Optional<IntelDisplaySklScdc> scdc_;
  uint8_t other_pipes_ = 0;
  SklPipeWidths widths_;
  uint32_t held_ = 0;            // the power domains this output holds (kHold*)
  bool tc_connected_ = false;
  bool pll_on_ = false;
  bool active_ = false;
  bool cdclk_raised_ = false;
  bool dsc_power_ = false;       // the VDSC PW2 domain is held for the compressed transcoder
  bool sink_dsc_ = false;        // the sink's decompression is on
  uint8_t dsc_pipes_ = 0;        // the pipes whose engines are on
  ModesetStatus modeset_status_ = ModesetStatus::Ok;
  PlaneStatus plane_status_ = PlaneStatus::Ok;
  HdmiStatus hdmi_status_ = HdmiStatus::Ok;
  DpPortStatus dp_status_ = DpPortStatus::Ok;
  LspconStatus lspcon_status_ = LspconStatus::Ok;
  DpTrainOutcome training_;
  WmPipeResult wm_;
  Optional<IntelDisplaySklPsr> psr_;
  PsrConfig psr_config_;
  PsrReason psr_reason_ = PsrReason::None;
  PsrStatus psr_status_ = PsrStatus::Ok;
  bool psr_vsc_ = false;         // the VSC SDP of self refresh is written
  bool alpm_port_ = false;       // PORT_ALPM_CTL / PORT_ALPM_LFPS_CTL hold the AUX-less values of alpm_configure()
  bool sf_on_ = false;           // selective fetch is programmed (SEL_FETCH_PLANE_CTL of plane 1 may be set)
  SuArea su_area_;               // the area of the last selective-fetch commit
  SklFirmwareStream retiring_;      // what retire() switches off (all false outside it)
  // The sink of a retired firmware port without an AUX channel: every transfer fails, the source side is still switched off.
  class NoAux final : public IDpcdAux {
   public:
    bool dpcd_read(uint32_t, ByteView) override { return false; }
    bool dpcd_write(uint32_t, ConstByteView) override { return false; }
  } no_aux_;
};

}  // namespace hardware::intel_display_skl
