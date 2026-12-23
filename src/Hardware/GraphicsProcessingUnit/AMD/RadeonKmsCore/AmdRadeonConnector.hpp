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

// Connector detection of the radeon driver (docs/Hardware/AMD/RadeonKmsCore.Platform.md section 5): the hot-plug trust rule, the decision
// for each connector type (VGA and DVI-A, DVI-I/DVI-D/HDMI, LVDS and eDP panels, DisplayPort with its bridges, TV), the analogue
// encoder conflict, the load-detection defaults, the polling mode, the hard-coded BIOS EDID fallback, and the maximum bits per colour
// sent to a sink.
//
// The decisions are made here; the hardware steps they need (reading an HPD pin, a DDC or AUX probe, reading an EDID, DAC load
// detection, the DPCD and sink type, eDP panel power, bridge DDC setup, the delayed re-probe and the BIOS scratch update) go through
// IAmdRadeonConnectorProbe, which the display code implements with the units that own those steps (AmdRadeonIrq for the HPD pins,
// AmdRadeonI2c/AmdRadeonAtomI2c, AmdRadeonAtomEncoder and AmdRadeonLegacyEncoders for load detection, AmdRadeonDp, AmdRadeonScratch).
//
// The sink facts are taken from the EDID the way the Linux DRM core fills its display information (header fix-up, checksums, CTA
// extensions of revision 3 and later): digital or analogue, HDMI, audio, colour depth, deep colour 30-bit and the maximum TMDS clock.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

enum class ConnectorKind : uint8_t {
  Vga, DviA, DviI, DviD, HdmiA, HdmiB, Lvds, Edp, DisplayPort, Svideo, Composite, Component, NinePinDin,
};
const char* connector_kind_name(ConnectorKind kind);
bool connector_is_tv(ConnectorKind kind);

enum class ConnectorStatus : uint8_t { Disconnected, Connected, Unknown };
const char* connector_status_name(ConnectorStatus status);

// The sink behind a DisplayPort connector, as the DP code reads it (the DDC/AUX "sink type").
enum class DpSinkType : uint8_t { None, DisplayPort, Edp, Passive };

// External DisplayPort bridges (ATOM encoder objects TRAVIS and NUTMEG, DP to VGA or LVDS).
enum class DpBridge : uint8_t { None, Travis, Nutmeg };

enum class EdidBus : uint8_t { Ddc, Aux };

enum class PollMode : uint8_t { None, Hpd, ConnectDisconnect };

// 5: DAC load detection is on by default for VGA, DVI-A, DVI-I and TV connectors, except TV on RS400 and RS480 (false positives).
bool connector_default_load_detect(const AmdRadeonChip& chip, ConnectorKind kind);

// What a probe of the sink learned from its EDID (the DRM display information this code relies on).
struct ConnectorSink {
  bool present = false;           // a valid EDID was read (or the BIOS one used)
  bool digital = false;
  bool hdmi = false;              // an HDMI vendor block
  bool audio = false;             // CTA basic audio or an audio data block
  bool deep_color_30 = false;     // the HDMI block's DC_30bit
  uint8_t bpc = 0;                // 0: not said
  uint32_t max_tmds_khz = 0;      // 0: not said
};

enum class EdidRead : uint8_t { Valid, Zero, Invalid };

// Reads the sink facts from an EDID blob (the base block and the extensions present in it). Zero: the base block is all zero (the
// RS690/RS740 floating-bus symptom); Invalid: too short, a bad header (fewer than 6 of its 8 bytes right), a bad checksum or a version
// other than 1. Extension blocks with a bad checksum, or beyond the blob, are skipped.
[[nodiscard]] EdidRead parse_connector_edid(ConstByteView edid, ConnectorSink& out);

class IAmdRadeonConnectorProbe {
 public:
  virtual ~IAmdRadeonConnectorProbe() = default;
  virtual bool hpd_sense(uint8_t pin) = 0;
  virtual bool ddc_probe(uint32_t connector, bool aux) = 0;
  // Reads the sink's EDID into out; returns the number of bytes read (0: nothing answered).
  virtual uint32_t read_edid(uint32_t connector, EdidBus bus, ByteView out) = 0;
  virtual ConnectorStatus load_detect(uint32_t connector, uint8_t encoder) = 0;
  virtual bool read_dpcd(uint32_t connector) = 0;
  virtual DpSinkType dp_sink_type(uint32_t connector) = 0;
  virtual void edp_panel_power(uint32_t connector, bool on) = 0;
  virtual void bridge_ddc_setup(uint32_t connector) = 0;
  virtual void schedule_reprobe(uint32_t delay_ms) = 0;
  // A detection result to put in the BIOS scratch registers.
  virtual void report_status(uint32_t connector, ConnectorStatus status, bool digital) = 0;
};

struct ConnectorDescription {
  static constexpr uint8_t kNoHpd = 0xff, kNoDdc = 0xff, kNoEncoder = 0xff;
  ConnectorKind kind = ConnectorKind::Vga;
  uint8_t hpd = kNoHpd;
  uint8_t ddc = kNoDdc;                 // the DDC line (i2c id)
  bool shared_ddc = false;              // the DDC line is shared with another connector
  bool load_detect = false;             // set from connector_default_load_detect when the BIOS does not say
  uint8_t analog_encoder = kNoEncoder;  // the DAC (or the bridge's encoder) used for load detection and the analogue conflict
  bool tmds_encoder = false;            // the connector's best encoder is a TMDS one (audio)
  DpBridge bridge = DpBridge::None;
  bool aux = false;                     // the DDC line has an AUX channel
  uint16_t native_width = 0, native_height = 0;   // a panel's native mode
  bool lcd_6bit = false, lcd_8bit = false;        // ATOM LCD info misc flags (DCE4.1 and DCE5 panels)
};

struct ConnectorPlatform {
  bool atom = true;               // an ATOM BIOS (else COMBIOS)
  bool px_runtime_pm = false;     // PowerXpress with runtime power management: the discrete GPU's panel is not this GPU's
  bool deep_color = true;         // allow more than 8 bits per colour on HDMI (radeon's deep_color option)
  ConstByteView bios_edid;        // the BIOS's hard-coded EDID (Combios 12, ATOM LCD record), empty if none
};

enum class ConnectorError : uint8_t { Ok, Full, BadDescription, BadIndex };

class AmdRadeonConnectors {
 public:
  static constexpr uint32_t kMaxConnectors = 16;
  static constexpr uint32_t kEdidBufferBytes = 512;   // the base block and three extensions
  static constexpr uint32_t kReprobeDelayMs = 1000;

  AmdRadeonConnectors(const AmdRadeonChip& chip, const ConnectorPlatform& platform, IAmdRadeonConnectorProbe& probe);

  [[nodiscard]] ConnectorError add(const ConnectorDescription& description, uint32_t* index);
  uint32_t count() const;

  // Runs detection on one connector (force: a user-requested probe, which may do destructive load detection).
  ConnectorStatus detect(uint32_t index, bool force);

  ConnectorStatus status(uint32_t index) const;
  bool use_digital(uint32_t index) const;
  ConnectorSink sink(uint32_t index) const;
  DpSinkType dp_sink(uint32_t index) const;
  PollMode poll_mode(uint32_t index) const;
  bool ddc_ignored(uint32_t index) const;      // the RS690/RS740 floating bus was seen
  bool detected_by_load(uint32_t index) const;
  // Audio after detection: the encoder gets an audio pin when this is true (radeon_audio_detect).
  bool audio_sink(uint32_t index) const;
  // DisplayPort audio (a DP sink) rather than HDMI audio, for a DisplayPort connector.
  bool audio_over_dp(uint32_t index) const;
  void set_edp_powered(uint32_t index, bool on);

  // 5: the bits per colour to send at a mode of mode_clock_khz.
  uint32_t monitor_bpc(uint32_t index, uint32_t mode_clock_khz) const;

 private:
  struct Connector {
    ConnectorDescription description;
    ConnectorSink sink;
    ConnectorStatus status = ConnectorStatus::Disconnected;
    DpSinkType dp_sink = DpSinkType::None;
    bool use_digital = false;
    bool detected_by_load = false;
    bool hpd_without_ddc = false;
    bool ddc_ignored = false;
    bool zero_edid_seen = false;
    bool edid_cached = false;
    bool edp_on = false;
  };

  bool has_ddc(const Connector& c) const { return c.description.ddc != ConnectorDescription::kNoDdc && !c.ddc_ignored; }
  bool hpd_sense(const Connector& c);
  bool hpd_unchanged(const Connector& c);
  void get_edid(uint32_t index);
  void drop_edid(Connector& c);
  ConnectorStatus conflict(uint32_t index, ConnectorStatus current, bool priority);
  ConnectorStatus hardcoded_fallback(Connector& c, ConnectorStatus status, bool set_digital) const;
  ConnectorStatus detect_vga(uint32_t index, bool force);
  ConnectorStatus detect_dvi(uint32_t index, bool force);
  ConnectorStatus detect_panel(uint32_t index);
  ConnectorStatus detect_dp(uint32_t index, bool force);
  ConnectorStatus detect_tv(uint32_t index);

  AmdRadeonChip chip_;
  ConnectorPlatform platform_;
  IAmdRadeonConnectorProbe& probe_;
  mutable kernel::Mutex lock_;   // one detection at a time: the conflict check and shared DDC lines look at the other connectors
  Connector connectors_[kMaxConnectors];
  uint32_t count_ = 0;
};

}  // namespace hardware::amd_radeon
