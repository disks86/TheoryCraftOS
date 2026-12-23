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

// The full mode set of the NV50+ display (docs/Hardware/Nvidia/DisplayEvo.md 10.3, 12.2, 12.3, 12.4 to 12.9, 12.12, 15): lighting a DCB
// output on a head with a raster of the monitor's own timings, changing a lit head's raster, and turning a head off.
//
// The work splits in three parts around the core commit (10.3), which NvEvoDisplayDevice sends:
// - Before the commit (INvEvoOutputEngine::prepare): the OR is chosen (12.4.3: a fixed OR before GM200, the routing and the choice policy
//   from GM200) and powered (12.5, 12.6.1, 12.14.2), an LVDS or eDP panel powered (12.6.4), a DP link trained (12.7.4, 12.7.5) and handed
//   to the supervisor's stage 2.2 (NvEvoSuperStage::set_dp_link) and from GF119 its SST watermark and blanking symbols programmed (12.7.7),
//   and an HDMI sink's infoframes and HDMI control enabled before the protocol is attached (12.4.2, 12.8.2), with the HDMI 2.0 scrambling
//   from GM200 (12.8.2, SCDC through the sink's DDC bus).
// - The commit's core methods (nv_evo_attach_methods / nv_evo_detach_methods): the OR's SET_CONTROL with the owner head and protocol
//   (12.4.1, owner none to detach), the head's raster and clock (12.2.1, 12.2.2 `mode`), the output resource with polarities and depth
//   (907d on), the dither of 12.2.4; an EVO head being turned off also loses its core surface (10.3 step 1). The UPDATE starts the
//   supervisor (12.3.1): its three stages run from the deferred interrupt work (NvEvoIrq, NvEvoSuperSink) while the commit waits for the
//   core notifier, which the engine writes after stage 3; INvEvoOutputEngine::service() runs that work from the wait when the interrupt has
//   no thread of its own.
// - After the commit (finish): HDA audio with the ELD (12.9) and DP audio (12.7.2), the panel's backlight (12.12). After a commit that
//   detached a head (release): audio and HDMI off, the backlight to 0, the DP link off (script 4, 12.7.5), the OR powered down, the panel
//   supply off, the GM200 routing cleared (15 "DPMS").
//
// Under GSP-RM the same three parts go through RM's controls (NvEvoRmOutputEngine in NvEvoGsp.hpp, GspRm.md 12.4).
//
// Monitor timings: nv_evo_edid_timings() decodes the detailed timing descriptors of an EDID (base block and CTA extensions) into full
// modes; the table modes of an EDID (established, standard and CTA video codes) carry no sync values and are offered as scaler sizes only.
//
// Locking: the engine drives shared OR, DP and HDMI registers and sleeps (2 s OR polls, training delays, 300 ms panel power): the display
// device calls it under its mutex, from a context that can sleep, one head at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_evo {

// ---- Monitor timings ----

// One full timing of a monitor: the mode, its refresh and whether the EDID marks it preferred (the first detailed timing).
struct NvEvoTiming {
  NvEvoMode mode;
  uint32_t refresh_millihz = 0;
  bool preferred = false;
};
inline constexpr uint32_t kNvEvoMaxTimings = 32;
// The detailed timing descriptors of `edid` (VESA EDID 1.3/1.4 18-byte descriptors: base block bytes 0x36 to 0x7d, and every CTA-861
// extension block from its DTD offset to byte 126) as modes, in EDID order, up to out.size(). Descriptors with a zero clock (monitor
// descriptors), interlaced or stereo timings and timings the head cannot take (nv_evo_raster fails) are skipped; a timing already listed
// is not listed twice. Sync polarities: flag bits 1 (hsync) and 2 (vsync) set = positive. A truncated EDID gives what its whole blocks
// hold; one whose header or block 0 is missing gives none.
uint32_t nv_evo_edid_timings(ConstByteView edid, ArrayView<NvEvoTiming> out);
// The refresh rate of a mode in millihertz (clock / (htotal * vtotal)); 0 when a total is 0.
uint32_t nv_evo_mode_refresh_millihz(const NvEvoMode& mode);
// Whether two modes have the same raster and clock (a head showing `a` needs no mode set to show `b`).
bool nv_evo_same_timing(const NvEvoMode& a, const NvEvoMode& b);

// The ELD the HDA codec is given (12.9) for the monitor of `edid`, in the HDA ELD version 2 layout (the vendor-neutral layout the codec
// reads; the document says only "ELD"): the 4-byte header with the baseline length in words, CEA revision and name length, the short
// audio descriptor count, connection type (`dp`: DisplayPort, else HDMI), the speaker allocation, the manufacturer and product code, the
// monitor name (display name descriptor, up to 16 characters) and the short audio descriptors of every CTA audio data block (at most 15).
// 0 when the EDID has no CTA extension with an audio data block (no audio), or `out` is shorter than kNvEvoEldMaxBytes.
inline constexpr uint32_t kNvEvoEldMaxBytes = 0x60;
uint32_t nv_evo_eld_from_edid(ConstByteView edid, bool dp, ByteView out);

// ---- What lights a head ----

// The output to light on a head, with the mode and what the sink said about itself.
struct NvEvoOutputConfig {
  uint32_t head = 0;
  uint32_t dcb_index = 0;
  NvEvoDcbOutput output;
  NvEvoMode mode;
  uint32_t sink_max_bpc = 8;    // EDID bits per colour (DP: the bpc choice of 12.7.5 starts there; 0 is taken as 8)
  bool hdmi_sink = false;       // an HDMI vendor block: HDMI infoframes, no dual-link TMDS
  bool audio = false;           // the sink takes audio (CTA basic audio): HDA plug with the ELD
  ConstByteView eld;            // the ELD to upload (at most 0x60 bytes; may be empty); only read during prepare() and finish()
  uint32_t sors_in_use = 0;     // SORs other heads drive (the GM200 choice must not take them; before GM200 the DCB's SOR must be free)
};

// The OR and link a prepare() chose, carried to the methods, finish() and release().
struct NvEvoOutputRoute {
  bool valid = false;
  NvEvoOrType type = NvEvoOrType::Sor;
  uint32_t index = 0;
  uint8_t protocol = 0;          // the OR protocol code (12.3.6)
  uint8_t link = 0;              // the SOR sublinks
  uint8_t depth = 0;             // EVO depth code (12.14.3); 0 default (24 bpp)
  bool double_clock = false;     // PIOR: the head runs at twice the pixel clock
  uint32_t bpc = 8;
  NvEvoDpLinkConfig dp;          // DP: the trained link (lanes 0 otherwise)
  bool hdmi = false;             // HDMI infoframes and control were enabled
  bool audio = false;            // HDA audio was plugged (finish)
  bool panel = false;            // an LVDS or eDP panel (power and backlight)
  bool routed = false;           // GM200+: prepare() wrote the routing (release clears it)
};

// The route a lit head of the boot state already has (12.3.6): its OR, protocol, link, depth and DP link. The audio, HDMI and routing
// flags are false: release() of a boot head leaves the VBIOS's HDMI and routing alone. BadArgument for a boot head without an OR.
[[nodiscard]] NvEvoStatus nv_evo_route_from_boot(const NvEvoChip& chip, const NvEvoBootHead& boot, NvEvoOutputRoute& out);

// The core methods that attach `route` to `head` with `mode` (10.3 steps 4 and 5): the OR's SET_CONTROL (owner = the head; 507d to 887d
// also the polarities and, from 837d, the depth), the head's raster and clock (doubled for a PIOR), from 907d the output resource with
// the polarities and depth, and the dither of 12.2.4 for a 24-bit picture at the route's bpc. BadArgument for a mode the head cannot
// take or an invalid route; failures of the method builders pass up.
[[nodiscard]] NvEvoStatus nv_evo_attach_methods(const NvEvoChip& chip, uint32_t head, const NvEvoOutputRoute& route, const NvEvoMode& mode,
                                                NvEvoMethodList& out);
// The core methods that turn `head` off (10.3 steps 1 and 2): on EVO the core surface disabled (CONTEXT_DMA_ISO 0), then the OR's
// SET_CONTROL with owner none. An NVDisplay head's window is disabled by the window channel (the device's commit).
[[nodiscard]] NvEvoStatus nv_evo_detach_methods(const NvEvoChip& chip, uint32_t head, const NvEvoOutputRoute& route, NvEvoMethodList& out);

// The work around the commit, by whoever owns the OR registers: the host (NvEvoOutputEngine) or GSP-RM (NvEvoRmOutputEngine).
class INvEvoOutputEngine {
 public:
  // The heads that exist (NvEvoResources::head_mask, or RM's head mask).
  virtual uint32_t head_mask() const = 0;
  // Before the commit that attaches `config`: OR, power, link, HDMI. On failure everything prepare() did is undone and `route` is invalid.
  [[nodiscard]] virtual NvEvoStatus prepare(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) = 0;
  // After that commit: audio and backlight. `route.audio` is set when audio was plugged.
  [[nodiscard]] virtual NvEvoStatus finish(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) = 0;
  // After the commit that detached the head (or instead of it when prepare() succeeded but the commit failed): every step runs, the
  // first failure is returned; `route` is invalid afterwards.
  [[nodiscard]] virtual NvEvoStatus release(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) = 0;
  // Called while the commit waits for the core notifier: runs the deferred interrupt work (the supervisor) when nothing else does.
  virtual void service() = 0;

 protected:
  INvEvoOutputEngine() = default;
  ~INvEvoOutputEngine() = default;
};

// Where the engine talks to a sink: the DPCD over the output's AUX channel, and the DDC bus (SCDC).
class INvEvoLinkProvider {
 public:
  // The sink's DPCD, or null when the output has no AUX channel. The pointer is valid until the next call.
  virtual IDpcdAux* dpcd(uint32_t dcb_index, const NvEvoDcbOutput& output) = 0;
  // The sink's DDC bus, or null when the output has none. The pointer is valid until the next call.
  virtual II2cBus* ddc(uint32_t dcb_index, const NvEvoDcbOutput& output) = 0;

 protected:
  INvEvoLinkProvider() = default;
  ~INvEvoLinkProvider() = default;
};

// The provider when the host owns the display: the CCB entry of the output's i2c_index (12.10.1), its AUX channel (NvEvoAux) and its
// bit-banged pins (NvEvoI2cBus, initialised).
class NvEvoCcbLinks final : public INvEvoLinkProvider {
 public:
  NvEvoCcbLinks(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, const INvEvoBios& bios)
      : bar0_(bar0), time_(time), chip_(chip), bios_(bios) {}
  IDpcdAux* dpcd(uint32_t dcb_index, const NvEvoDcbOutput& output) override;
  II2cBus* ddc(uint32_t dcb_index, const NvEvoDcbOutput& output) override;

 private:
  [[nodiscard]] bool port(const NvEvoDcbOutput& output, NvEvoI2cPort& out) const;

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  const INvEvoBios& bios_;
  Optional<NvEvoAux> aux_;
  Optional<NvEvoI2cBus> bus_;
};

// The host's engine (DisplayEvo.md 12.4 to 12.9, 12.12, 15) over the unit's register-level parts.
struct NvEvoOutputEngineParts {
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  NvEvoResources resources;           // NvEvoEngine::resources()
  INvEvoBios* bios = nullptr;
  NvEvoOutputs* outputs = nullptr;
  NvEvoSuperStage* stage = nullptr;   // the supervisor's stage work (its DP links are set here)
  INvEvoLinkProvider* links = nullptr;
  NvEvoGpio* gpio = nullptr;          // PANEL_POWER (null: no panel power sequencing)
  NvEvoIrq* irq = nullptr;            // polled from service() (null: the interrupt thread does the work)
};

class NvEvoOutputEngine final : public INvEvoOutputEngine {
 public:
  // Every pointer of `parts` but gpio and irq must be set (BadArgument from prepare() otherwise) and outlive the engine.
  NvEvoOutputEngine(const NvEvoChip& chip, const NvEvoOutputEngineParts& parts);

  uint32_t head_mask() const override { return parts_.resources.head_mask; }
  // The OR (12.4.2, 12.4.3): CRT a DAC, an external TMDS output a PIOR (EVO1), the rest a SOR; before GM200 the DCB's OR, from GM200 the
  // routing policy (LVDS and eDP the pad's own SOR, else the armed one, then a free one matching the audio need) and the routing written.
  // Then the OR's power, the panel supply (LVDS, eDP), DP training with the SST values (GF119+), and HDMI with scrambling (GM200+).
  // BadArgument for an output with no OR protocol (TV, SDI) or a head it may not use; Unsupported for a DAC on NVDisplay, external DP (an
  // ANX9805 output is trained through NvEvoAnx9805, not here) and a PIOR after EVO1; NoSpace when the OR is taken; DP failures (NoSpace,
  // TrainingFailed, BusError) and register failures pass up.
  [[nodiscard]] NvEvoStatus prepare(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  [[nodiscard]] NvEvoStatus finish(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  [[nodiscard]] NvEvoStatus release(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  void service() override;

  // The backlight level release() saved for `head` (0 when none).
  uint32_t saved_backlight(uint32_t head) const { return head < kNvEvoMaxBootHeads ? backlight_[head] : 0; }

 private:
  [[nodiscard]] NvEvoStatus choose_or(const NvEvoOutputConfig& config, NvEvoOutputRoute& route);
  [[nodiscard]] NvEvoStatus attach_link(const NvEvoOutputConfig& config, NvEvoOutputRoute& route);
  NvEvoDpOutputKey dp_key(const NvEvoOutputConfig& config, const NvEvoOutputRoute& route) const;
  NvEvoPanelPower* panel(uint32_t head);

  NvEvoChip chip_;
  NvEvoOutputEngineParts parts_;
  Optional<NvEvoPanelPower> panels_[kNvEvoMaxBootHeads];
  uint32_t backlight_[kNvEvoMaxBootHeads] = {};
};

}  // namespace hardware::nv_evo
