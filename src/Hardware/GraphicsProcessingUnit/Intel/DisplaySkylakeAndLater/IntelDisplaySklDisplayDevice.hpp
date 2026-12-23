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


// The display object the Intel family units offer upward for display versions 9 to 35 (docs/Hardware/DriverArchitecture.md 4.2; the
// unit document's sections 7, 8, 12, 14 and 15): a linear 32-bit framebuffer in the GGTT shown on one pipe (FramebufferGpu), the
// connectors of the board with their monitors (IMonitorSource), and the built-in panel for a muxed laptop (IPanelOutput).
//
// What it does:
// - start-up (7.3): the VBT (8.6, or the defaults of 8.6.6), core initialisation with the DMC (7.1, 8.4), the memory and watermark
//   latencies (12.9.2, 12.9.4), the raw clock, the panel power sequencers and the backlight (12.16.4, 12.16.5), the Type-C read-out
//   (12.7), the firmware read-out of 7.2 with its PLLs kept (Cx0/LT PLL read-outs on 14+), the interrupts and hot-plug (14.1, 14.3);
// - connectors from the VBT children (one per DDI: eDP, DP (DP++ kept as a TMDS fallback), HDMI, DVI), their EDID over the AUX channel
//   (I2C over AUX) for DP and eDP, over GMBUS for HDMI/DVI and DP++ TMDS sinks, with the shared EDID reader (AMD/I2cEdid); an HDMI
//   connector behind an LSPCON (12.5.7) is probed and switched to PCON mode at detection, driven as DP, and switched back to PCON
//   after a resume;
// - the built-in MIPI DSI panel of a VBT MIPI child (12.15, versions 11-13 and Broxton/Gemini Lake) as connector "DSI-1": its timing
//   from VBT block 42, lit and stopped through IntelDisplaySklDsiPanel (the DSI enable/disable orders, the panel's VBT sequences, DSC
//   from block 56, the backlight over DCS or the PWM) in the same commits as the DDI outputs; a DSI pipe the firmware lit is adopted;
// - the pipe the firmware lit keeps its mode: its plane is pointed at the handed-in surface (IntelDisplaySklOutput::adopt);
// - mode sets at an EDID (or, for eDP, the VBT's) timing through IntelDisplaySklOutput (12.1.3): one display (set_mode,
//   set_display_mode) or a layout of several, one pipe each (apply_layout);
// - suspend and resume through IntelDisplaySklSuspend (15.3) with the outputs saved and restored, and the display's interrupt routine
//   on the family unit's shared line (thread half in service());
// - FBC on the shown plane when the family unit hands in stolen memory (12.16.3): every present() nukes the compressed copy (the CPU
//   draws into the front buffer, which the hardware tracking does not see), and take_over_for_panic() turns it off;
// - self refresh (12.11) on the lit outputs: present() hands the dirty rectangle to each one (selective fetch on 12+, else the
//   front-buffer flush).
//
// Several monitors: apply_layout() puts one rectangle of the picture on each pipe (fb_x/fb_y of the plan), the whole set lit together
// (status file for what the layout commit does not use). Locking: a kernel::Mutex around every
// commit, connector look and suspend/resume step, and around present() (the dirty rectangle, the FBC nuke, the self-refresh damage),
// so a present() on another thread waits for a mode set and the reverse. Drawing (FramebufferGpu) is not locked: its callers
// serialise drawing with mode sets. After take_over_for_panic() present() only tries the lock: the panic path may run while a stopped
// core holds it, and FBC is off by then.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDeviceHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsiPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklGmbus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSuspend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTakeover.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVblank.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWakelock.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuMuxPanel.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kSklEdidBytes = 512;          // the base block and three extensions (what i2c_edid::read takes)
inline constexpr uint32_t kSklConnectorTimings = 32;    // the timings kept per monitor (DTDs, DisplayID, CTA formats)
inline constexpr uint32_t kSklMaxModes = 24;

enum class SklDisplayError : uint8_t {
  None,
  Core,              // core initialisation (7.1) failed (core_status())
  Takeover,          // the firmware read-out failed (the device does not answer)
  NoScanout,         // the host has no scan-out memory, or it is too small or misaligned for the picture
  NoDisplay,         // nothing is lit and no connected monitor has a usable timing
  NoMode,            // the size is not one the monitor has
  Output,            // the mode set failed (output_status())
  Suspend,           // suspend/resume failed (suspend_status())
};
const char* skl_display_error_name(SklDisplayError error);

class IntelDisplaySklDisplayDevice final : public FramebufferGpu,
                                           public IMonitorSource,
                                           public IPanelOutput,
                                           private IPowerWellHooks,
                                           private IDcStateHooks,
                                           private ICdclkHooks,
                                           private IntelDisplaySklAuxHooks,
                                           private IntelDisplaySklGmbusHooks,
                                           private ICx0PhyHooks,
                                           private ISuspendHooks,
                                           private IDisplayInterruptSink,
                                           private IIntelDisplaySklInterruptRoutine {
 public:
  // `config.allocator`, `registers`, `time` and `host` must not be null; everything given must outlive the device.
  explicit IntelDisplaySklDisplayDevice(const IntelDisplaySklDeviceConfig& config);
  IntelDisplaySklDisplayDevice(const IntelDisplaySklDisplayDevice&) = delete;
  IntelDisplaySklDisplayDevice& operator=(const IntelDisplaySklDisplayDevice&) = delete;
  ~IntelDisplaySklDisplayDevice();

  // --- IHardware
  const char* name() const override { return config_.name; }
  // The start-up of the file comment. False when nothing can be shown (last_error()).
  bool initialize() override;
  // Detaches the interrupt routine; the picture stays as it is (the firmware's console takes over at the next boot).
  void shutdown() override;

  // --- IGraphicsProcessingUnit: the sizes the primary monitor can show.
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_mode_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }
  void present() override;
  void take_over_for_panic() override;
  // The DSI panel, for tests and the user interface (null when the VBT names none).
  IntelDisplaySklDsiPanel* dsi_panel() { return dsi_.has_value() ? &*dsi_ : nullptr; }

  // --- IMonitorSource
  uint32_t connector_count() const override { return connector_count_; }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool can_set_refresh(uint32_t connector) const override;
  bool set_refresh(uint32_t connector, uint32_t refresh_millihz) override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  // Several monitors (12.1.3 per pipe, 12.9.5 for the set): every pipe the part has can show its own rectangle of one picture.
  bool supports_multiple_displays() const override;
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- IPanelOutput
  bool has_panel_output() const override;
  bool panel_lit() const override;
  bool can_light_panel() const override;
  [[nodiscard]] PanelLightStatus light_panel() override;
  void release_panel() override;
  const char* panel_status() const override;

  // --- For the family unit
  // Suspend / resume (15.3) and runtime PM with DC9 where the part has it.
  [[nodiscard]] SuspendStatus suspend();
  [[nodiscard]] SuspendStatus resume();
  // The thread half of the interrupts (hot-plug detection, AUX/GMBUS completion is polled by those layers): run after request_service().
  void service();

  // --- For the family unit and the tests
  SklDisplayError last_error() const { return error_; }
  CoreStatus core_status() const { return core_status_; }
  OutputStatus output_status() const { return output_status_; }
  SuspendStatus suspend_status() const { return suspend_status_; }
  TakeoverStatus takeover_status() const { return takeover_status_; }
  const FirmwareState& firmware_state() const { return firmware_; }
  bool taken_over() const { return taken_over_; }
  uint32_t primary_connector() const { return primary_; }
  // The connector pipe `pipe` shows, or ~0u.
  uint32_t pipe_connector(uint8_t pipe) const;
  const IntelDisplaySklOutput* output(uint8_t pipe) const { return pipe < 4 && outputs_[pipe].has_value() ? &*outputs_[pipe] : nullptr; }
  const SklConnector* connector(uint32_t index) const { return index < connector_count_ ? &connectors_[index].c : nullptr; }
  const IntelDisplaySklVbt& vbt() const { return vbt_; }
  bool fbc_enabled() const { return fbc_on_; }
  // FIFO underruns reported on a pipe (15.6: at most one per mode set; reporting is masked after the first).
  uint32_t underruns(uint8_t pipe) const { return suspend_.underruns(pipe); }
  bool hotplug_polling() const { return polling_; }
  // The connector's self-refresh data as detection read it.
  const SklPsrPlan* psr_plan(uint32_t index) const { return index < connector_count_ ? &connectors_[index].psr : nullptr; }
  // The LSPCON of a connector (12.5.7): the last probe or resume, and the chip (null: none, or not found yet).
  LspconStatus lspcon_status(uint32_t index) const {
    return index < connector_count_ ? connectors_[index].lspcon_status : LspconStatus::NotLspcon;
  }
  const IntelDisplaySklLspcon* lspcon(uint32_t index) const {
    return index < connector_count_ && connectors_[index].lspcon.has_value() ? &*connectors_[index].lspcon : nullptr;
  }
  uint32_t hotplug_events() const { return hotplug_events_; }

 private:
  struct Connector {
    SklConnector c;
    bool connected = false;
    uint8_t edid[kSklEdidBytes] = {};
    uint32_t edid_bytes = 0;
    SklEdidTiming timings[kSklConnectorTimings];
    uint32_t timing_count = 0;
    uint32_t preferred = 0xFFFFFFFFu;
    SklHdmiSink hdmi;
    DpSinkCaps sink;
    bool sink_valid = false;
    SklPlanExtras extras;                      // the DP sink's FEC and DSC (read with the receiver capabilities)
    SklPsrPlan psr;                            // the sink's PSR / Panel Replay capabilities and the VBT's PSR data (12.11)
    SklOutputKind drive = SklOutputKind::Dp;   // what a mode set sends (a DP++ port with a TMDS sink: HDMI or DVI)
    Optional<IntelDisplaySklAuxChannel> aux;
    Optional<IntelDisplaySklGmbusBus> ddc;
    Optional<IntelDisplaySklLspcon> lspcon;    // the LSPCON of the port (12.5.7), probed at the first detection that reaches it
    LspconStatus lspcon_status = LspconStatus::NotProbed;
  };
  // What suspend saved of an output, for the restore.
  struct Saved {
    bool active = false;
    uint32_t connector = 0;
    SklOutputPlan plan;
  };

  // --- IPowerWellHooks
  void pipe_interrupts_restore(uint8_t pipe_mask) override { irq_.pipe_power_on(pipe_mask); }
  void pipe_interrupts_reset(uint8_t pipe_mask) override { irq_.pipe_power_off(pipe_mask); }
  void vga_disable() override;
  [[nodiscard]] bool dpio_common_power(uint8_t phy, bool on) override;
  bool dpio_common_enabled(uint8_t phy) override;
  bool aux_drives_edp(uint8_t aux_ch) override;
  bool tc_port_legacy(uint8_t tc_port) override { return typec_.legacy(tc_port); }
  // --- IDcStateHooks
  bool verify_after_dc_exit() override;
  // The idle frames of 12.11.3 are at least 6 whatever DC state is allowed, and DC3CO (idle frames 0) is never selected by this
  // device (15.2): nothing in a running PSR session depends on the change.
  void psr_dc_possible(bool possible) override { (void)possible; }
  void pps_reset_all() override;
  void pps_unlock() override;
  // --- ICdclkHooks
  void wait_vblank(uint8_t pipe) override;
  // --- IntelDisplaySklAuxHooks
  [[nodiscard]] bool aux_begin(uint8_t channel, bool block_dc) override;
  void aux_end(uint8_t channel, bool block_dc) override;
  // --- IntelDisplaySklGmbusHooks
  [[nodiscard]] bool gmbus_power(bool on) override;
  // --- ICx0PhyHooks
  bool transaction_begin(uint8_t port) override;
  void transaction_end(uint8_t port) override;
  bool clock_change(uint8_t port, uint32_t port_clock, bool before) override;
  // --- ISuspendHooks
  void disable_outputs() override;
  void flush_work() override;
  void interrupts_off() override;
  void interrupts_on() override;
  void type_c_early_disconnect() override;
  [[nodiscard]] bool restore_outputs() override;
  void hotplug_polling(bool on) override { polling_ = on; }
  void opregion_adapter_state(bool runtime_suspended) override;
  [[nodiscard]] bool c10_pll_sanitize() override;
  // --- IDisplayInterruptSink (what the device does not act on goes to config_.events)
  void vblank(uint8_t pipe) override {
    if (config_.events != nullptr) config_.events->vblank(pipe);
  }
  void flip_done(uint8_t pipe) override {
    if (config_.events != nullptr) config_.events->flip_done(pipe);
  }
  void dsb_done(uint8_t pipe, uint8_t dsb) override {
    if (config_.events != nullptr) config_.events->dsb_done(pipe, dsb);
  }
  void crc(uint8_t pipe, bool error) override {
    if (config_.events != nullptr) config_.events->crc(pipe, error);
  }
  void fifo_underrun(uint8_t pipe, const UnderrunDebug& debug) override;
  void plane_fault(uint8_t pipe, uint32_t fault_bits) override {
    if (config_.events != nullptr) config_.events->plane_fault(pipe, fault_bits);
  }
  void pipe_dmc(uint8_t pipe, uint32_t interrupt, uint8_t vector) override {
    if (config_.events != nullptr) config_.events->pipe_dmc(pipe, interrupt, vector);
  }
  void aux_done(uint32_t aux_channels) override {   // the AUX layer polls its completion
    if (config_.events != nullptr) config_.events->aux_done(aux_channels);
  }
  void gmbus() override {   // GMBUS is polled too
    if (config_.events != nullptr) config_.events->gmbus();
  }
  // Kept for service(), which hands it to the output on that transcoder under the device's lock (an error ends its self refresh).
  void psr(uint8_t transcoder, uint32_t iir) override {
    if (transcoder < 8) __atomic_fetch_or(&psr_pending_[transcoder], iir, __ATOMIC_RELAXED);
    if (config_.events != nullptr) config_.events->psr(transcoder, iir);
  }
  void opregion_request() override {
    if (config_.events != nullptr) config_.events->opregion_request();
  }
  void pm_demand(bool timeout) override {   // PM demand polls its response (15.4)
    if (config_.events != nullptr) config_.events->pm_demand(timeout);
  }
  void register_timeout(uint32_t offset) override {
    if (config_.events != nullptr) config_.events->register_timeout(offset);
  }
  void dbuf_overlap() override {
    if (config_.events != nullptr) config_.events->dbuf_overlap();
  }
  void hotplug(uint32_t long_pins, uint32_t short_pins, uint32_t storm_pins) override;
  // --- IIntelDisplaySklInterruptRoutine
  [[nodiscard]] bool display_interrupt() override;

  [[nodiscard]] bool fail(SklDisplayError error) {
    error_ = error;
    return false;
  }
  void start_panels();
  void find_connectors();
  [[nodiscard]] bool detect(uint32_t index);   // true when anything changed
  void build_modes();
  [[nodiscard]] bool take_over_firmware();
  // What a firmware pipe runs (7.2), for the choice between keeping and switching it off.
  struct FirmwareKind {
    bool adoptable = false;      // kept with its mode (adopt()); otherwise switched off (retire())
    bool mst = false;            // an MST stream (12.5.5)
    uint8_t master = 0;          // its master transcoder
    bool keep_port = false;      // another MST stream of its port is switched off after it
  };
  // The plan of a lit firmware pipe (a joined set's primary for the whole set). False when the pipe is not one this device can
  // switch off either (a joined set's secondary, DSI, a reserved mode).
  [[nodiscard]] bool plan_from_firmware(uint8_t pipe, uint32_t* connector, SklOutputPlan* out, FirmwareKind* kind);
  [[nodiscard]] bool scanout_for(uint32_t width, uint32_t height, uint32_t* pitch);
  // Whether the timing has a plan on this device (from pipe A; a joined set takes the pipes after it).
  [[nodiscard]] bool drivable(const Connector& k, const SklEdidTiming& t) const;
  [[nodiscard]] bool choose_timing(uint32_t index, uint32_t width, uint32_t height, uint32_t refresh_millihz, SklEdidTiming* out) const;
  [[nodiscard]] bool show(uint32_t index, const SklEdidTiming& timing);
  void stop_all();
  // Lights `count` outputs (plans with their pipes, the connector of each) as one set: the CD clock and the DBUF split for all of them
  // first. `all_or_nothing`: a failing pipe switches off the others too; otherwise the rest stay lit. False when any failed.
  [[nodiscard]] bool light(const uint32_t* connectors, SklOutputPlan* plans, uint32_t count, bool all_or_nothing);
  // Self refresh (12.11) on every lit output that can have it, once the whole set runs; the count present() looks at.
  void start_psr_all();
  void psr_count();
  // 15.6: FIFO underrun reporting on for `pipes` after their mode set (the debug registers cleared first), off for pipes about to
  // stop (a pipe being switched off must not report the underrun its shutdown causes).
  void underruns_on(uint8_t pipes);
  void underruns_off(uint8_t pipes);
  void dbuf_settled();
  void mbus_unjoin(uint8_t running_pipe);
  // 12.9.5 with no pipe running: the MBUS joined when the set to light is one pipe A or B (13+ except DG2), un-joined otherwise, and on
  // 20+ the MDCLK/CDCLK ratio fields for the new state. Returns the joined state the commit's DBUF ranges use.
  [[nodiscard]] bool mbus_for(uint8_t set);
  void mdclk_ratio(bool joined);
  [[nodiscard]] SklOutputLinks links_of(Connector& k);
  [[nodiscard]] SklPlanExtras extras_of(const Connector& k) const;
  void detect_mso(Connector& k);
  // The plan of `k` for `t` on the first pipe at or after `first` that carries it (version 11 has no DSC engine for transcoder A, so a
  // compressed stream starts on pipe B; a joined set needs the pipes after its own). The first pipe's status when none does.
  [[nodiscard]] OutputStatus plan_on(const Connector& k, const SklEdidTiming& t, uint8_t first, SklOutputPlan* out) const;
  void update_fbc();
  void fbc_off();
  [[nodiscard]] uint8_t active_pipes() const;
  // A pipe lit by a DDI output or by the DSI panel, the plan it runs, and switching it off whichever drives it.
  [[nodiscard]] bool lit(uint8_t pipe) const;
  [[nodiscard]] const SklOutputPlan& lit_plan(uint8_t pipe) const;
  void stop_pipe(uint8_t pipe);
  [[nodiscard]] OutputStatus enable_on(const SklOutputPlan& plan, Connector& k, uint8_t others, const SklPipeWidths& widths);
  // The DSI panel of 12.15 (VBT MIPI child), built at start-up when the VBT names one the part can drive.
  void start_dsi_panel();
  // The firmware's DSI pipe (7.2) adopted with the panel's own plan; false when it cannot be.
  [[nodiscard]] bool adopt_firmware_dsi(uint8_t remaining, uint32_t width, uint32_t height, uint32_t pitch, const SklPipeWidths& widths);
  // present() with the device's lock held: the dirty rectangle, the FBC nuke, the self-refresh damage.
  void present_locked();
  [[nodiscard]] uint32_t edp_connector() const;
  // The built-in panel: eDP, else the DSI panel.
  [[nodiscard]] uint32_t panel_connector() const;
  [[nodiscard]] IntelDisplaySklPps* pps_of(const SklConnector& c);
  [[nodiscard]] InterruptConfig interrupt_config() const;
  [[nodiscard]] uint32_t hotplug_pins() const;

  IntelDisplaySklDeviceConfig config_;
  driver::IRegisterSpace& raw_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  PchType pch_;
  IIntelDisplaySklHost& host_;
  IntelDisplaySklWakelock wakelock_;
  IntelDisplaySklWakelockedRegisters r_;
  IntelDisplaySklPcode pcode_;
  IntelDisplaySklDekel dekel_;
  IntelDisplaySklMsgBus msgbus_;
  IntelDisplaySklDcStates dc_;
  IntelDisplaySklPowerWells wells_;
  IntelDisplaySklDbuf dbuf_;
  IntelDisplaySklPmDemand pm_demand_;
  IntelDisplaySklCdclk cdclk_;
  IntelDisplaySklComboPhy combo_;
  IntelDisplaySklClockGating gating_;
  IntelDisplaySklDmc dmc_;
  IntelDisplaySklCore core_;
  IntelDisplaySklSuspend suspend_;
  IntelDisplaySklBxtPhy bxt_phy_;
  IntelDisplaySklHotplug hotplug_;
  IntelDisplaySklInterrupts irq_;
  IntelDisplaySklAux aux_;
  IntelDisplaySklGmbus gmbus_;
  IntelDisplaySklVbt vbt_;
  IntelDisplaySklTranscoder transcoder_;
  IntelDisplaySklPlane planes_;
  IntelDisplaySklPll pll_;
  IntelDisplaySklDdi ddi_;
  IntelDisplaySklSignalLevels levels_;
  IntelDisplaySklHdmi hdmi_;
  IntelDisplaySklDip dip_;
  IntelDisplaySklDsc dsc_;
  IntelDisplaySklCx0Phy cx0_;
  IntelDisplaySklLtPhy lt_;
  IntelDisplaySklTypeCPowerWells tc_power_;
  IntelDisplaySklTypeC typec_;
  IntelDisplaySklMemory memory_;
  IntelDisplaySklPps pps0_, pps1_;
  IntelDisplaySklVblank vblank_;
  Optional<IntelDisplaySklBacklight> backlight_;
  Optional<IntelDisplaySklFbc> fbc_;
  Optional<IntelDisplaySklDsiPanel> dsi_;
  uint32_t dsi_connector_ = ~0u;
  WmContext wm_;
  kernel::Mutex mutex_;
  Optional<IntelDisplaySklOutput> outputs_[4];
  uint32_t output_connector_[4] = {~0u, ~0u, ~0u, ~0u};
  Connector connectors_[kSklMaxConnectors];
  uint32_t connector_count_ = 0;
  uint32_t primary_ = 0;
  DisplayMode modes_[kSklMaxModes] = {};
  SklEdidTiming mode_timings_[kSklMaxModes];
  uint32_t mode_count_ = 0;
  uint32_t current_mode_ = 0;
  IntelDisplaySklScanout scanout_;
  FirmwareState firmware_;
  VbtPanel panel_;
  bool panel_valid_ = false;
  uint32_t rawclk_khz_ = 0;
  CdclkConfig cdclk_expected_;     // what the CD clock was last programmed to (checked after a DC5/DC6 exit)
  uint8_t dbuf_expected_ = 0;
  bool mbus_joined_ = false;       // 12.9.5: the device joined the MBUS for the one pipe A or B it lit
  Saved saved_[4];
  bool started_ = false, taken_over_ = false, irq_attached_ = false, polling_ = false, fbc_on_ = false;
  uint32_t aux_dc_blocks_ = 0;
  uint32_t hotplug_pending_ = 0;   // pins seen by hotplug() and not yet looked at (atomic)
  uint32_t hotplug_short_ = 0;     // of those, the short pulses (IRQ_HPD; atomic)
  uint32_t psr_pending_[8] = {};   // PSR interrupt bits per transcoder not yet handed to the output (atomic)
  uint32_t psr_outputs_ = 0;       // outputs running self refresh (under the lock)
  bool panic_ = false;             // take_over_for_panic() ran (atomic): present() only tries the lock from then on
  uint32_t hotplug_events_ = 0;
  uint8_t fbc_pipe_ = 0xFF;
  const char* panel_word_ = "not lit";
  SklDisplayError error_ = SklDisplayError::None;
  CoreStatus core_status_ = CoreStatus::Ok;
  OutputStatus output_status_ = OutputStatus::Ok;
  SuspendStatus suspend_status_ = SuspendStatus::Ok;
  TakeoverStatus takeover_status_ = TakeoverStatus::Ok;
};

}  // namespace hardware::intel_display_skl
