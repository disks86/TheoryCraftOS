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

// The display object the Intel family units of Gen2 to Gen8 offer upward (docs/Hardware/DriverArchitecture.md 4.2;
// docs/Hardware/Intel/DisplayLegacy.md sections 7, 8, 9, 12, 14, 15.7): a linear XRGB8888 framebuffer in the GGTT shown on one pipe
// (FramebufferGpu) on one or more pipes, and the connectors of the board with their monitors (IMonitorSource).
//
// initialize() is the whole bring-up of section 7.1:
//   steps 3 to 8   IntelDisplayLegacyEngine (power wells, clock gating, CDCLK and raw clock, PCH reference clocks, VGA plane off);
//   step 7         the panel power sequencer (LVDS: the firmware's delays; eDP: the larger of the VBT's and the register's) and the
//                  backlight PWM (VBT frequency and polarity), saved for suspend;
//   step 9         the outputs from the capabilities, fuses, port straps and VBT children (IntelDisplayLegacyOutputs), each with its
//                  DDC bus (GMBUS pin) or AUX channel; the monitors detected (EDID over GMBUS or I2C over AUX, the CRT hotplug detect
//                  where the chip has one, the DPCD of DisplayPort sinks); the firmware's pipes read (section 7.8): the pipe that lights
//                  the chosen connector is kept when its readout matches the plan of the same mode (fastboot), every other pipe the
//                  firmware lit is switched off;
//   step 10        the display interrupts installed and the hotplug pins of the connectors enabled;
//   step 11        the watermarks and the first mode through the platform's mode-set sequence (IntelDisplayLegacyPipes).
//
// The primary connector is the one the firmware lit, else the built-in panel, else the first connected monitor. set_display_mode()
// moves the picture to one other connector alone. apply_layout() shows a picture of several monitors, one pipe each (up to the
// platform's pipes): the picture is one framebuffer of the desktop's size, and each pipe's primary plane scans its rectangle out of
// it (the plane offset of section 9). Outputs bound to a pipe (GMCH LVDS on B, the Valleyview eDP sequencer's pipe, a DSI port's
// pipe) take theirs first, the others the lowest free pipe whose plan accepts the mode; a layout that cannot be lit is undone and the
// heads shown before are lit again.
//
// Outputs driven here: analog VGA (GMCH, PCH, Valleyview/Cherryview, the Lynx Point DAC through FDI), HDMI/DVI (G4x, PCH,
// Valleyview/Cherryview ports, DDI), DisplayPort SST (G4x, PCH, Valleyview/Cherryview ports, DDI), eDP on the CPU port A of Ironlake
// to Ivy Bridge, DDI A of Haswell/Broadwell and port B or C of Valleyview/Cherryview (section 12.16: the panel power sequencer of the
// firmware's pipe, the one it bound, or pipe A's, programmed and kicked before the first AUX use and again after a register loss; the
// panel always runs on that sequencer's pipe), LVDS, and the TMDS (DVI/HDMI), RGB and LVDS outputs of an SDVO chip (section 12.13: the
// chip on the SDVO control pin at the VBT's or the port's address, GET_ATTACHED_DISPLAYS for the monitor, its EDID through the chip's
// DDC switch, the pipe clock inside the chip's input range with the pixel multiplier), the DVO port of i830 to i865 (section 12.13.3:
// the chip of the probe table, kept on bit-banging; a TMDS chip's monitor detected by the chip and its EDID on GMBUS_PIN_DPC, polled;
// an LVDS chip's panel always there, at the mode the firmware drove through the port, or at the modes the chip takes) and the
// integrated TV encoder of the mobile Gen3/Gen4 parts (section 12.13.4: load detection on a free pipe, the standard of the
// configuration or set_tv_standard(), the source sizes the standard's plan scales, each its own pipe mode), the MIPI DSI panel of
// Valleyview/Cherryview (section 12.22: block 52 of DisplayDeviceConfig::vbt_image for its configuration, block 53 for its power
// sequences, the VBT panel mode at the DSI PLL's pipe clock, CDCLK 320000 on Valleyview, the backlight of 12.22.3 through the providers
// of the configuration), and DisplayPort MST on DDI B to D of Haswell/Broadwell (section 12.24: a sink with MSTM_CAP is probed in MST
// mode at its highest link, each output port of the first branch device becomes a connector "DP-n-port" whose monitor's EDID comes
// over REMOTE_I2C_READ, and each lit one is a stream with its own transcoder and payload on the shared link; the port's own connector
// then reports nothing). SDVO TV outputs are listed as connectors but reported disconnected (see the status file). An SDVO
// chip's TMDS outputs that support it signal attach changes on the port's SDVO hotplug pin (SET_ACTIVE_HOT_PLUG, sections 12.13 and
// 12.18; not on i945G/GM); other SDVO outputs, DVO and TV monitors are found by polling (refresh_connectors).
//
// Brightness (backlight()): the panel's backlight as an IBacklight, through the PWM of section 12.17 or, for an eDP panel whose VBT
// names the VESA interface (or an eDP 1.5 sink), the DPCD of section 12.17.1 (in luminance mode with the range of the EDID's HDR static
// metadata). The level is kept across mode sets, suspend and resume; while the panel is dark a new level is kept and applied when it
// lights. A DPCD backlight that fails to enable falls back to the PWM.
//
// Panel self refresh (Haswell/Broadwell eDP on DDI A, section 12.23): enabled after the panel lights when the sink has PSR and the plan
// allows it, disabled (with the link-training workaround around the eDP mode set) before every mode set, suspend and reset recovery
// and enabled again after them. The CPU draws into the front buffer, which the hardware does not track: present() forces an exit
// (CURSURFLIVE) when something was drawn since the last present, so that the panel shows it.
//
// Interrupts: the family unit owns the device's interrupt line (the GT shares it). It calls handle_interrupt() from its fast routine
// and service() from a thread when that returned true; service() re-detects the connectors whose hotplug pin fired. Without an
// interrupt the monitor layer's refresh_connectors() detects by polling.
//
// Locking: a kernel::Mutex around every mode set, connector look, suspend and resume. Drawing (FramebufferGpu) is not locked: its
// callers serialise drawing.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Backlight/IBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBrightness.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpcdBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGmbus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPipes.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPsr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySdvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTv.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint32_t kLegacyEdidBytes = 512;   // the base block and three extensions
inline constexpr uint32_t kLegacyConnectorModes = 24;
inline constexpr uint32_t kLegacyMaxModes = 24;

// The framebuffer the device shows: the CPU view (write-combined or uncached: the display does not snoop, section 9) and the GGTT
// address the primary plane fetches it from.
struct ScanoutMemory {
  ByteView cpu;
  uint32_t ggtt = 0;
};

// What the device needs from the family unit that owns the PCI function, the GGTT and stolen memory.
class IIntelDisplayLegacyHost {
 public:
  // The scan-out buffer. False when there is none.
  [[nodiscard]] virtual bool scanout(ScanoutMemory* out) = 0;

 protected:
  IIntelDisplayLegacyHost() = default;
  ~IIntelDisplayLegacyHost() = default;
};

struct DisplayDeviceConfig {
  allocators::IAllocator* allocator = nullptr;   // the EDID buffers
  driver::IRegisterSpace* registers = nullptr;   // the MMIO BAR (section 4)
  driver::ITimeSource* time = nullptr;
  Chip chip;                                     // identify() and detect_pch() of sections 1.2 and 1.4
  IIntelDisplayLegacyHost* host = nullptr;
  const VbtInfo* vbt = nullptr;                  // section 8 (null: vbt_defaults() of the platform)
  const IPciBus* pci = nullptr;                  // the GMCH CDCLK straps and the combination-mode backlight (LBPC)
  PciAddress device{};                           // the display function (0:2.0)
  IVgaPorts* vga_ports = nullptr;                // section 7.3 screen off (none: skipped)
  ICStateGuard* cstate_guard = nullptr;          // Valleyview/Cherryview Punit requests (section 6.2)
  IGtInterrupts* gt = nullptr;                   // the GT half of the shared interrupt (section 14)
  uint32_t gmch_gt_bits = 0;                     // Gen2 to G4x: the IIR bits the GT owns
  bool asle = false;                             // the OpRegion has the ASLE mailbox
  const tables::PineviewLatency* pineview_latency = nullptr;   // Pineview CxSR (none: off)
  bool vtd = false;                              // an IOMMU translates display reads (the alignment rule of section 9)
  TvStandard tv_standard = TvStandard::NtscM;    // the integrated TV encoder's standard (12.13.4: not detectable; set_tv_standard())
  // The MIPI DSI panel of Valleyview/Cherryview (12.22): the VBT image `vbt` was parsed from, for its blocks 52 (the panel's DSI
  // configuration) and 53 (the panel's power sequences); empty: a DSI output is listed but not driven. Then the providers outside
  // the display engine the sequences and the backlight use, each optional: the SoC I2C controllers (I2C elements), the PMIC
  // (panel power and backlight GPIOs, the PMIC PWM), the SoC GPIO communities (GPIO elements, the SoC board GPIOs) and the LPSS PWM
  // (with `time`). A sequence element whose provider is missing fails alone (NotAvailable; the sequence and the mode set go on, as the
  // reference does); a backlight whose PWM is missing leaves the panel without brightness control. The image and the providers must
  // outlive the device.
  ConstByteView vbt_image;
  IDsiI2c* dsi_i2c = nullptr;
  IDsiPmic* dsi_pmic = nullptr;
  DsiGpioCommunities dsi_gpio;
  driver::IRegisterSpace* lpss_pwm = nullptr;
  const char* name = "Intel display";
};

enum class LegacyDisplayError : uint8_t {
  None,
  BadConfig,     // a required pointer is missing, or the chip has no mode-set sequence
  Engine,        // section 7.1 steps 3 to 8 failed (engine_status())
  NoScanout,     // the host has no scan-out memory, or it is too small or misaligned for the picture
  NoDisplay,     // no connector has a monitor with a mode the hardware can drive
  NoMode,        // the size is not one the monitor has
  ModeSet,       // the mode-set sequence failed (mode_set_status(), plan_check())
  Suspend,       // suspend or resume failed (engine_status())
};
[[nodiscard]] const char* legacy_display_error_name(LegacyDisplayError error);

class IntelDisplayLegacyDisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  // The pointers of `config` must outlive the device.
  explicit IntelDisplayLegacyDisplayDevice(const DisplayDeviceConfig& config);
  IntelDisplayLegacyDisplayDevice(const IntelDisplayLegacyDisplayDevice&) = delete;
  IntelDisplayLegacyDisplayDevice& operator=(const IntelDisplayLegacyDisplayDevice&) = delete;
  ~IntelDisplayLegacyDisplayDevice();

  // --- IHardware
  const char* name() const override { return config_.name; }
  // Section 7.1 as in the file comment. False when nothing can be shown (last_error()); the interrupts are uninstalled again then.
  bool initialize() override;
  // Uninstalls the interrupts; the picture stays (the firmware console takes over at the next boot).
  void shutdown() override;

  // --- IGraphicsProcessingUnit: the sizes the primary monitor can show.
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, hardware::DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_mode_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }
  // The front-buffer flush of PSR (see the file comment); nothing else needs it on a direct framebuffer.
  void present() override;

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
  // Several monitors (one per pipe) showing rectangles of one picture: each primary plane fetches the shared scan-out at the
  // rectangle's offset with the picture's stride. True on chips with more than one pipe.
  bool supports_multiple_displays() const override { return pipes_.pipe_count() > 1; }
  // Every placement is checked first (a connected monitor, each connector once, a rectangle inside the picture at a size the monitor
  // has, no more monitors than pipes, scan-out memory for the picture); then every pipe goes dark and the monitors are lit, the ones
  // that must run on a given pipe (an LVDS panel on GMCH, the Valleyview/Cherryview eDP panel, a DSI port) first, each other one on
  // the lowest free pipe whose plan accepts it. When one cannot be lit the pipes that were lit before are lit again as they were
  // (nothing changes) and false is returned (last_error()). The first placement becomes the primary.
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- For the family unit
  // Section 15.7. The picture comes back on resume with the mode it had.
  [[nodiscard]] DisplayStatus suspend();
  [[nodiscard]] DisplayStatus resume();
  // Sections 14.1 and 15.6, after the reset happened.
  [[nodiscard]] DisplayStatus recover_after_reset(DisplayReset reset);
  // The fast routine (section 14): true when the interrupt was the display's (or the GT's, handed to config.gt).
  [[nodiscard]] bool handle_interrupt();
  // The thread half: re-detects the connectors whose hotplug pin fired (long pulse) and checks the DisplayPort link of a short pulse.
  // Returns whether a connector changed.
  bool service();

  // --- For the family unit and the tests
  [[nodiscard]] LegacyDisplayError last_error() const { return error_; }
  [[nodiscard]] DisplayStatus engine_status() const { return engine_status_; }
  // Valleyview/Cherryview: the result of binding a panel power sequencer to the eDP port (section 12.16), and the sequencer's pipe.
  [[nodiscard]] DisplayStatus panel_status() const { return panel_status_; }
  [[nodiscard]] Optional<uint8_t> edp_pps_pipe() const { return vlv_pps_pipe_; }
  [[nodiscard]] DisplayStatus mode_set_status() const { return mode_set_status_; }
  [[nodiscard]] PipePlanCheck plan_check() const { return plan_check_; }
  [[nodiscard]] const OutputList& outputs() const { return outputs_; }
  [[nodiscard]] uint32_t primary_connector() const { return primary_; }
  [[nodiscard]] uint8_t primary_pipe() const { return pipe_; }
  // Whether initialize() kept the firmware's pipe as it was (fastboot), and the mismatch bits when it did not.
  [[nodiscard]] bool taken_over() const { return taken_over_; }
  [[nodiscard]] uint32_t takeover_mismatch() const { return takeover_mismatch_; }
  // The mode on the primary output (the timing the pipe runs).
  [[nodiscard]] const intel_display_legacy::DisplayMode& output_mode() const { return output_mode_; }
  // The engine object (nullptr before initialize()).
  [[nodiscard]] const IntelDisplayLegacyEngine* engine() const { return engine_.has_value() ? &engine_.value() : nullptr; }
  [[nodiscard]] IntelDisplayLegacyPipes& pipes() { return pipes_; }
  [[nodiscard]] DisplayInterrupts& interrupts() { return irq_; }
  [[nodiscard]] bool connected(uint32_t connector) const { return connector < connector_count_ && connectors_[connector].connected; }
  // The connector `pipe` shows (empty: the pipe is dark), and the corner of the picture's rectangle it shows.
  [[nodiscard]] Optional<uint32_t> pipe_connector(uint8_t pipe) const {
    return pipe < kMaxPipes && heads_[pipe].lit ? Optional<uint32_t>(heads_[pipe].connector) : Optional<uint32_t>{};
  }
  [[nodiscard]] uint32_t pipe_x(uint8_t pipe) const { return pipe < kMaxPipes ? heads_[pipe].x : 0; }
  [[nodiscard]] uint32_t pipe_y(uint8_t pipe) const { return pipe < kMaxPipes ? heads_[pipe].y : 0; }
  [[nodiscard]] uint32_t displays_lit() const { return lit_heads(); }
  // The panel's brightness (see the file comment); nullptr before initialize() and when the board has no panel backlight to adjust.
  [[nodiscard]] hardware::IBacklight* backlight();
  // Whether the panel's brightness goes through the DPCD (12.17.1) rather than the PWM, and the level range and level in use.
  [[nodiscard]] bool brightness_through_dpcd() const { return dpcd_backlight_.has_value(); }
  [[nodiscard]] BrightnessRange brightness_range() const;
  [[nodiscard]] uint32_t current_brightness_level() const { return brightness_level_; }
  // The TV encoder's standard (12.13.4). Changing it re-plans the TV connector's modes; a TV on the screen is lit again in the new
  // standard at the same size when the standard offers it, else at its preferred size. False for a standard the platform does not
  // offer (the old one stays), or when lighting the TV again failed (last_error()).
  [[nodiscard]] TvStandard tv_standard() const { return tv_standard_; }
  bool set_tv_standard(TvStandard standard);
  // Whether PSR is enabled on the panel now, and how often present() forced an exit.
  [[nodiscard]] bool psr_enabled() const { return psr_.has_value() && psr_->enabled(); }
  [[nodiscard]] uint32_t psr_forced_exits() const { return psr_exits_; }
  // The DVO chip the probe found (nullptr: none, or not a DVO platform).
  [[nodiscard]] const DvoDeviceSpec* dvo_spec() const { return dvo_devices_.has_value() ? dvo_devices_->spec() : nullptr; }
  // DSI (12.22): how block 52 and block 53 parsed (NoDsiChild / NoBlock without a DSI panel), the configuration in use, the backlight
  // control the VBT names and whether its PWM provider is there.
  [[nodiscard]] DsiConfigStatus dsi_config_status() const { return dsi_config_status_; }
  [[nodiscard]] DsiSequencesStatus dsi_sequences_status() const { return dsi_sequences_status_; }
  [[nodiscard]] const DsiConfig* dsi_config() const { return dsi_ready_ ? &dsi_config_ : nullptr; }
  [[nodiscard]] Optional<DsiBacklightKind> dsi_backlight_kind_in_use() const {
    return dsi_backlight_.has_value() ? Optional<DsiBacklightKind>(dsi_backlight_kind_) : Optional<DsiBacklightKind>{};
  }

 private:
  // The IBacklight face of the device (a separate object: IBacklight is an IHardware of its own).
  class Brightness final : public hardware::IBacklight {
   public:
    explicit Brightness(IntelDisplayLegacyDisplayDevice& device) : device_(device) {}
    const char* name() const override { return "Intel panel backlight"; }
    bool initialize() override { return device_.brightness_available(); }
    void shutdown() override {}
    uint32_t steps() const override { return device_.brightness_range().steps(); }
    bool percent(uint8_t* out) override { return device_.brightness_percent_of(out); }
    bool set_percent(uint8_t percent) override { return device_.set_brightness_percent(percent); }

   private:
    IntelDisplayLegacyDisplayDevice& device_;
  };

  struct Connector {
    OutputInfo info;
    ConnectorType type = ConnectorType::Unknown;
    char name[16] = {};
    bool driven = false;                 // this device can light the output (see the file comment)
    bool connected = false;
    bool hdmi_sink = false;              // the EDID has the HDMI vendor block (else DVI)
    uint8_t edid[kLegacyEdidBytes] = {};
    uint32_t edid_bytes = 0;
    intel_display_legacy::DisplayMode modes[kLegacyConnectorModes];
    uint32_t mode_count = 0;
    uint32_t preferred = 0;              // index into modes
    Dpcd::Capabilities caps;
    Optional<IntelDisplayLegacyGmbus> ddc;
    Optional<IntelDisplayLegacyAux> aux;
    Optional<IntelDisplayLegacyHdmiPort> hdmi_port;
    Optional<IntelDisplayLegacyDpPort> dp_port;
    Optional<IntelDisplayLegacyDdiDp> ddi_dp;
    // The encoder of the last mode set (one engaged at a time).
    Optional<IntelDisplayLegacyCrtEncoder> crt;
    Optional<IntelDisplayLegacyHswCrtEncoder> hsw_crt;
    Optional<IntelDisplayLegacyHdmiEncoder> hdmi;
    Optional<IntelDisplayLegacyDdiHdmiEncoder> ddi_hdmi;
    Optional<IntelDisplayLegacyDpEncoder> dp;
    Optional<IntelDisplayLegacyDdiDpEncoder> ddi_dp_encoder;
    Optional<IntelDisplayLegacyLvdsEncoder> lvds;
    Optional<IntelDisplayLegacySdvoEncoder> sdvo;
    Optional<IntelDisplayLegacyDvoEncoder> dvo;
    Optional<IntelDisplayLegacyTvEncoder> tv;
    Optional<IntelDisplayLegacyDsi> dsi;
    // DVO (section 12.13.3): the chip the probe found on this port, and the panel mode an LVDS chip's firmware drove.
    IDvoChip* dvo_chip = nullptr;
    Optional<intel_display_legacy::DisplayMode> dvo_fixed;
    // TV (section 12.13.4): the connector load detection found, and for each mode the source mode its plan was made from.
    TvConnector tv_connector = TvConnector::Composite;
    intel_display_legacy::DisplayMode tv_requested[kLegacyConnectorModes];
    // SDVO (section 12.13): the control bus, the chip, the port, the monitor's DDC behind the chip; the output bit driven and the
    // chip's input clock range.
    Optional<IntelDisplayLegacyGmbus> sdvo_control;
    Optional<IntelDisplayLegacySdvoChip> sdvo_chip;
    Optional<IntelDisplayLegacySdvoPort> sdvo_port;
    Optional<IntelDisplayLegacySdvoDdc> sdvo_ddc;
    uint16_t sdvo_outputs = 0;           // GET_DEVICE_CAPS output flags
    uint16_t sdvo_output = 0;            // the attached output this connector drives
    uint16_t sdvo_hotplug = 0;           // the outputs set to signal attach changes (SET_ACTIVE_HOT_PLUG); 0: polled
    uint32_t sdvo_clock_min_khz = 0, sdvo_clock_max_khz = 0;
    uint8_t avi[17] = {};
    InfoframeSet frames;
    // MST (12.24): a stream connector's parent (the DisplayPort connector of the port) and the branch device's output port it shows;
    // its encoder and the I2C bus behind the branch port (its EDID).
    uint32_t mst_parent = kNoParent;
    uint8_t branch_port = 0;
    Optional<IntelDisplayLegacyDdiMstEncoder> mst_encoder;
    Optional<IntelDisplayLegacyMstRemoteI2c> remote_ddc;
    // The parent: its port in MST mode, and the branch device's ports from the last LINK_ADDRESS.
    Optional<IntelDisplayLegacyDdiMst> mst;
    MstLinkAddress topology;
  };
  static constexpr uint32_t kNoParent = 0xFFFFFFFFu;

  // A mode the pipe should run for a connector, with the plane on the scan-out buffer.
  struct Request {
    uint32_t connector = 0;
    uint8_t pipe = 0;
    intel_display_legacy::DisplayMode mode;
    uint32_t bpc = 8;
  };

  // A pipe that shows a monitor: the connector, the mode it runs and the top-left corner of the rectangle of the picture it shows.
  struct Head {
    bool lit = false;
    uint32_t connector = 0;
    intel_display_legacy::DisplayMode mode;
    uint32_t bpc = 8;
    uint16_t x = 0, y = 0;
  };

  void build_connectors();
  void build_sdvo(Connector& c);
  void detect_sdvo(Connector& c);
  // Section 12.13 and 12.18: the chip's TMDS outputs that can signal a hotplug set active (on the platforms whose SDVO pin works).
  void setup_sdvo_hotplug(Connector& c);
  // After a resume or reset: SET_ACTIVE_HOT_PLUG again (the chip lost its state with the power).
  void restore_sdvo_hotplug();
  // Section 12.18: the hotplug pins of every connector that has one, enabled (step 10, and when a pin is added later).
  void apply_hotplug_pins();
  void build_dvo(Connector& c);
  void detect_dvo(Connector& c);
  [[nodiscard]] bool dvo_lvds(const Connector& c) const;
  void detect_tv(Connector& c);
  void collect_tv_modes(Connector& c);
  // The TV plan of a TV connector's mode (empty when the mode is not one of its modes or the standard refuses it).
  [[nodiscard]] Optional<TvPlan> tv_plan_for(const Connector& c, const intel_display_legacy::DisplayMode& mode) const;
  // The AVI infoframe of `mode` for an HDMI sink into the connector (CEA-861).
  void build_avi(Connector& c, const intel_display_legacy::DisplayMode& mode);
  [[nodiscard]] DisplayStatus setup_panel();
  // Section 12.16, Valleyview/Cherryview: the sequencer for the eDP port (choose_vlv_pps), programmed and kicked (kick_vlv_pps); its
  // pipe into `pipe`. On failure the eDP connector is not driven. rebind_vlv_pps() kicks it again after a resume or reset.
  [[nodiscard]] DisplayStatus setup_vlv_edp_pps(uint8_t* pipe);
  [[nodiscard]] uint8_t choose_vlv_pps(uint8_t port) const;
  [[nodiscard]] DisplayStatus kick_vlv_pps();
  [[nodiscard]] DisplayStatus rebind_vlv_pps();
  [[nodiscard]] bool is_panel(const Connector& c) const;
  // Detection of one connector; true if what it reports changed.
  bool detect(Connector& c);
  void read_edid_over(Connector& c, II2cBus& bus);
  void collect_modes(Connector& c);
  void add_mode(Connector& c, const intel_display_legacy::DisplayMode& mode, bool preferred);
  [[nodiscard]] bool mode_drivable(const Connector& c, uint8_t pipe, const intel_display_legacy::DisplayMode& mode) const;
  [[nodiscard]] uint8_t pipe_for(const Connector& c) const;
  [[nodiscard]] uint32_t bpc_for(const Connector& c) const;
  [[nodiscard]] Optional<DpLinkConfig> link_for(const Connector& c, const intel_display_legacy::DisplayMode& mode, uint32_t bpc) const;
  [[nodiscard]] uint8_t hotplug_pin(const Connector& c) const;
  // The encoder for `request` (built in the connector's slot); nullptr when the output is not driven or the mode needs a link the
  // sink cannot carry.
  IModeSetEncoder* make_encoder(Connector& c, const Request& request);
  [[nodiscard]] PipeTarget target_of(const Request& request, const ScanoutMemory& scanout, uint32_t stride) const;
  [[nodiscard]] ReadoutClocks readout_clocks() const;
  [[nodiscard]] bool scanout_for(uint32_t width, uint32_t height, ScanoutMemory* out, uint32_t* stride);
  // Lights `request` alone (taking over the firmware's pipe when `take_over`): every other pipe goes dark, the scan-out holds the mode's
  // size and the framebuffer is pointed at it. Records the errors.
  [[nodiscard]] bool light(const Request& request, bool take_over);
  // One pipe of the picture in scanout_ / stride_ at (x, y); the other pipes are left as they are. Records the head and the errors.
  [[nodiscard]] bool light_head(const Request& request, bool take_over, uint16_t x, uint16_t y);
  // The head of `pipe` off (the DPCD backlight first when it shows the panel). The caller turns PSR off before.
  void dark_head(uint8_t pipe);
  void dark_all();
  // The head of `pipe` again at `mode` (the same size: a refresh change or a retrain), at the same place of the picture.
  [[nodiscard]] bool relight_head(uint8_t pipe, const intel_display_legacy::DisplayMode& mode);
  // The pipe an output must run on (12.16 eDP sequencer, GMCH LVDS, DSI port), empty when any pipe will do.
  [[nodiscard]] Optional<uint8_t> required_pipe(const Connector& c) const;
  // The pipe whose head shows `connector` (empty: not lit).
  [[nodiscard]] Optional<uint8_t> head_of(uint32_t connector) const;
  [[nodiscard]] bool primary_lit() const { return heads_[pipe_].lit && heads_[pipe_].connector == primary_; }
  [[nodiscard]] uint32_t lit_heads() const;
  void build_desktop_modes();
  [[nodiscard]] Optional<uint32_t> choose_primary(const PipeReadout* firmware, uint8_t firmware_count, uint8_t* firmware_pipe) const;
  [[nodiscard]] int32_t find_mode(const Connector& c, uint32_t width, uint32_t height, uint32_t refresh_millihz) const;
  [[nodiscard]] static uint32_t refresh_of(const intel_display_legacy::DisplayMode& mode);
  // Brightness (12.17, 12.17.1).
  void setup_dpcd_backlight(Connector& c);
  [[nodiscard]] bool brightness_available() const;
  [[nodiscard]] bool panel_lit() const;
  [[nodiscard]] bool brightness_percent_of(uint8_t* out);
  [[nodiscard]] bool set_brightness_percent(uint8_t percent);
  // After a mode set, resume or reset that lit the panel: the DPCD backlight enabled at the kept level (the PWM fallback when it
  // fails), or the PWM moved to the kept level.
  void restore_brightness();
  // Before the panel goes dark: the DPCD backlight off (the PWM goes off with the encoder).
  void dpcd_backlight_off();
  // PSR (12.23): off before a mode set, suspend or reset (the maximum-sleep workaround armed for an eDP training), on again after the
  // panel lit.
  void psr_off();
  void psr_on();
  // The pipe that shows the eDP panel of DDI A (empty: none lit).
  [[nodiscard]] Optional<uint8_t> psr_head() const;
  // MST (12.24): whether the connector is a stream of a branch device's port.
  [[nodiscard]] static bool is_mst_stream(const Connector& c) { return c.mst_parent != kNoParent; }
  // A DisplayPort connector of DDI B to D whose sink has MSTM_CAP: the port in MST mode (probe, or LINK_ADDRESS again while streams
  // run), a stream connector for each output port of the branch (kept once made, so the indices stay). False when the sink is not
  // an MST branch or the probe failed (the port is then driven as SST).
  [[nodiscard]] bool detect_mst_port(Connector& c);
  void add_mst_streams(uint32_t parent);
  void detect_mst_stream(Connector& c);
  // Short pulse on an MST port whose link lost lock: every stream of the port dark, then lit again (the first retrains the link).
  void retrain_mst_port(uint32_t parent);
  // DSI (12.22): the pipe the panel's port runs on (port A: pipe A, port C: pipe B; a dual link either, empty).
  [[nodiscard]] Optional<uint8_t> dsi_required_pipe(const Connector& c) const;
  // Block 52 and block 53 of config.vbt_image for the DSI output, the sequence runner and the backlight providers (before
  // setup_panel(), whose display PWM a DSI panel may use).
  void setup_dsi();
  // After setup_panel(): the panel's backlight by the VBT's control type (12.22.3), when its provider is there.
  void setup_dsi_backlight();
  // The DSI plan of `mode` on `pipe` (empty when the device has no DSI configuration or the plan refuses it).
  [[nodiscard]] Optional<DsiPlan> dsi_plan_for(const intel_display_legacy::DisplayMode& mode, uint8_t pipe) const;
  // The pipe the firmware shows the DSI panel on (a port of it device-ready); empty: the firmware left it dark.
  [[nodiscard]] Optional<uint8_t> dsi_firmware_pipe(const PipeReadout* firmware, uint8_t firmware_count) const;
  // Valleyview with a DSI panel lit: CDCLK at least 320000 (7.5), raised before the panel's mode set.
  [[nodiscard]] DisplayStatus raise_cdclk_for_dsi(uint8_t pipe, const intel_display_legacy::DisplayMode& pipe_mode);

  DisplayDeviceConfig config_;
  VbtInfo vbt_;
  RegisterMap map_;
  Sideband sideband_;
  DisplayIo io_;
  ChvPhyControl chv_phy_;
  ChvDpllMdShadow chv_dpll_md_;
  DisplayInterrupts irq_;
  IntelDisplayLegacyPipes pipes_;
  Optional<IntelDisplayLegacyEngine> engine_;   // built in initialize(): its configuration needs the outputs
  Optional<IntelDisplayLegacyPps> pps_;
  // Valleyview/Cherryview eDP (12.16): the port and the sequencer (= pipe) bound to it; the status of the binding at bring-up.
  uint8_t vlv_pps_port_ = 0;
  Optional<uint8_t> vlv_pps_pipe_;
  DisplayStatus panel_status_ = DisplayStatus::Ok;
  Optional<IntelDisplayLegacyBacklight> backlight_;
  Optional<IntelDisplayLegacyLvds> lvds_;
  Optional<IntelDisplayLegacyDpcdBacklight> dpcd_backlight_;
  // PSR of the Haswell/Broadwell eDP panel (built at the first panel mode set whose sink has PSR).
  Optional<IntelDisplayLegacyPsr> psr_;
  uint32_t psr_exits_ = 0;
  // DVO (i830 to i865): the chips' control buses (GMBUS_PIN_DPB, GMBUS_PIN_SSC) and the probe.
  Optional<IntelDisplayLegacyGmbus> dvo_dpb_, dvo_ssc_;
  Optional<IntelDisplayLegacyGmbusDvoBus> dvo_dpb_bus_, dvo_ssc_bus_;
  Optional<IntelDisplayLegacyDvoDevices> dvo_devices_;
  bool dvo_probed_ = false;
  // DSI (12.22): the configuration of block 52, the sequences of block 53 (views into config.vbt_image) and their runner; the
  // backlight with its PWM provider or DCS packets.
  DsiConfig dsi_config_;
  bool dsi_ready_ = false;
  DsiConfigStatus dsi_config_status_ = DsiConfigStatus::NoDsiChild;
  DsiSequences dsi_sequences_;
  DsiSequencesStatus dsi_sequences_status_ = DsiSequencesStatus::NoBlock;
  Optional<DsiSequenceRunner> dsi_runner_;
  Optional<DsiPacketFifo> dsi_fifo_;
  Optional<DsiPmicPwm> dsi_pmic_pwm_;
  Optional<DsiLpssPwm> dsi_lpss_pwm_;
  Optional<DsiDcsBacklight> dsi_dcs_;
  Optional<DsiPanelBacklight> dsi_backlight_;
  DsiBacklightKind dsi_backlight_kind_ = DsiBacklightKind::DisplayPwm;
  // The integrated TV encoder (one per chip) and its standard.
  Optional<IntelDisplayLegacyTv> tv_;
  TvStandard tv_standard_ = TvStandard::NtscM;
  bool backlight_ready_ = false;
  bool dpcd_backlight_tried_ = false;
  bool encoder_without_pwm_ = false;   // the eDP encoder of the last mode set left the PWM to the DPCD backlight
  uint32_t brightness_level_ = 0;
  Brightness brightness_{*this};
  OutputList outputs_;
  Connector connectors_[kMaxOutputs];
  uint32_t connector_count_ = 0;
  mutable kernel::Mutex mutex_;        // every public entry point, the const readers included

  bool initialized_ = false;
  bool installed_ = false;
  LegacyDisplayError error_ = LegacyDisplayError::None;
  DisplayStatus engine_status_ = DisplayStatus::Ok;
  DisplayStatus mode_set_status_ = DisplayStatus::Ok;
  PipePlanCheck plan_check_ = PipePlanCheck::Ok;
  uint32_t primary_ = 0;
  uint8_t pipe_ = 0;                    // the primary's pipe
  Head heads_[kMaxPipes];               // index: the pipe
  ScanoutMemory scanout_;               // what the heads show, at stride_
  uint32_t stride_ = 0;
  bool layout_ = false;                 // apply_layout() set the picture
  bool taken_over_ = false;
  uint32_t takeover_mismatch_ = 0;
  intel_display_legacy::DisplayMode output_mode_;
  hardware::DisplayMode desktop_modes_[kLegacyMaxModes] = {};
  uint32_t desktop_refresh_[kLegacyMaxModes] = {};
  uint32_t mode_count_ = 0;
  uint32_t current_mode_ = 0;
};

}  // namespace hardware::intel_display_legacy
