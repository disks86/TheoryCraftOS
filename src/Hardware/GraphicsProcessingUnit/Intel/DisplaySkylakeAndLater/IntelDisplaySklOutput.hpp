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
//   skl_output_plan       what a mode set needs for a connector and a mode: the transcoder, the protocol (HDMI, DVI, DP SST, eDP), the
//                         link (DP: the lowest rate and lane count of the sink's that carries the mode, 8b/10b), the M/N values, the
//                         port clock, PIPE_MISC; false when the connector cannot carry the mode
//   IntelDisplaySklOutput the commit: IModesetSteps for IntelDisplaySklModeset (pipe DMC, Type-C PHY ownership, the PLL of 12.4 on
//                         versions 9-13 or the PHY's own on 14+, the port's pre-enable through IntelDisplaySklHdmi or
//                         IntelDisplaySklDpPort, watermarks and DBUF, the plane) and IDdiHooks for the port sequences (PLL routing,
//                         DDI IO power, TRANS_CLK_SEL, combo lane power, the transcoder enable, AVI/GCP infoframes, eDP panel power
//                         and backlight)
//
// The framebuffer is linear XRGB8888 in the GGTT (9.1): plane 1 of the pipe shows it 1:1 from (fb_x, fb_y), so that several pipes can
// show parts of one picture; the CD clock is raised first when the mode needs a faster one (12.8). Each pipe's DBUF range is its share
// of the final set of active pipes (12.9.5, weights = horizontal active sizes), the slices that set needs are powered before the
// plane update and the pipe's DBOX credits are written. Single-stream only: MST, DSC, the joiner, 128b/132b, VRR, PSR and HDCP are not used by this
// commit (status file).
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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPps.hpp"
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
};

// The horizontal active size of each pipe of a commit's final set of active pipes (the DBUF weights of 12.9.5); 0 for a pipe outside it.
struct SklPipeWidths {
  uint16_t w[4] = {};
};

// The connector's mode as a plan. `sink` is the DP sink's capabilities (DP and eDP drives); `hdmi` what the EDID says of an HDMI sink.
[[nodiscard]] OutputStatus skl_output_plan(const DisplayInfo& info, const SklConnector& connector, SklOutputKind drive, const ModeTiming& mode,
                                           bool hsync_high, bool vsync_high, const DpSinkCaps* sink, const SklHdmiSink& hdmi, uint8_t pipe,
                                           SklOutputPlan* out);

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
};

// The transports of the sink: the DDC (HDMI SCDC) and the AUX channel (DP). Either may be null when the plan does not use it.
struct SklOutputLinks {
  II2cBus* ddc = nullptr;
  IDpcdAux* aux = nullptr;
};

// 12.8 for a commit of several pipes while none runs: the CD clock and voltage level raised once to what every plan needs (the
// highest pipe minimum, the highest DDI voltage level), with the pipe count of the set. Ok when the clock already suffices.
[[nodiscard]] OutputStatus skl_layout_cdclk(IntelDisplaySklCdclk& cdclk, const DisplayInfo& info, ArrayView<const SklOutputPlan> plans);

class IntelDisplaySklOutput final : public IModesetSteps, public IDdiHooks {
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
  // `plan` describes, as if adopt() had taken it. False when its power domains could not be taken (the pipe then runs on).
  [[nodiscard]] bool retire(const SklOutputPlan& plan, bool tc_held);
  // Points the running plane at another surface of the same size (a flip: PLANE_SURF last arms it).
  [[nodiscard]] PlaneStatus flip(uint64_t surface);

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

  // --- IModesetSteps
  bool pipe_dmc_enable(uint8_t pipe) override;
  void pipe_dmc_disable(uint8_t pipe) override;
  bool port_pre_pll() override;
  void port_post_pll_disable() override;
  bool pll_enable() override;
  void pll_disable() override;
  bool port_pre_enable() override;
  void port_post_disable() override;
  bool dsc_enable() override { return true; }   // the plan never compresses (file comment)
  void dsc_disable() override {}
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
  bool mso_configure() override { return true; }   // the plan never splits an eDP panel (edp_mso is false)
  bool sink_setup() override { return true; }      // no protocol converter or sink-side DSC to set up for an SST stream
  bool alpm_configure() override { return true; }  // ALPM belongs to PSR / Panel Replay, which the commit does not enable
  bool sdp_lines() override;
  bool dsc_pps() override { return true; }         // not compressed
  bool transcoder_enable(uint32_t func_ctl) override;
  void transcoder_disable() override;
  bool vrr(bool on) override { (void)on; return true; }   // the transcoder runs at the fixed refresh rate (no VRR timing generator)
  bool stream_extras(bool on) override;

 private:
  [[nodiscard]] PllOutput pll_output() const;
  [[nodiscard]] bool is_dp() const { return plan_.drive == SklOutputKind::Dp || plan_.drive == SklOutputKind::Edp; }
  [[nodiscard]] bool select_table(BufTransView* out) const;
  [[nodiscard]] bool program_watermarks(uint8_t pipe);
  [[nodiscard]] OutputStatus raise_cdclk(uint8_t running_pipes);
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
  ModesetStatus modeset_status_ = ModesetStatus::Ok;
  PlaneStatus plane_status_ = PlaneStatus::Ok;
  HdmiStatus hdmi_status_ = HdmiStatus::Ok;
  DpPortStatus dp_status_ = DpPortStatus::Ok;
  DpTrainOutcome training_;
  WmPipeResult wm_;
};

}  // namespace hardware::intel_display_skl
