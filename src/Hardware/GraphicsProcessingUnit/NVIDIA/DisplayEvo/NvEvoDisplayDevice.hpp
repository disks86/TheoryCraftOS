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

// The display object the NVIDIA family units offer upward (docs/Hardware/DriverArchitecture.md 4.2): a linear 32-bit framebuffer in VRAM
// (FramebufferGpu) shown on the heads of the display, and the connectors of the board with their monitors (IMonitorSource).
//
// What it does (DisplayEvo.md 7.5, 9.1, 10.3, 10.4, 12.2, 12.3, 12.3.6, 12.10, 12.11):
// - Connectors come from the DCB outputs (VideoBios.md, through INvEvoBios and NvEvoBiosOutputList; under GSP-RM from RM's display IDs,
//   NvEvoRmDisplay), one per connector index: a DVI-I connector with a CRT and a TMDS entry is one connector. Its EDID is read over the
//   CCB port of the first entry with one: over the AUX channel (I2C over AUX, NvEvoAux) for DP, over the bit-banged DDC pins
//   (NvEvoI2cBus) otherwise, with the shared EDID reader (AMD/I2cEdid). A connector is connected when a monitor answers with an EDID or
//   when a head drives it (an LVDS panel often has none).
// - The heads the VBIOS lit (nv_evo_read_boot_state, given by the owner) keep their raster, clock and OR: the first commit restates them
//   (nv_evo_takeover_methods), so nothing blanks.
// - A picture size the head's raster can hold is shown through the scaler (VIEWPORT_SIZE_IN = the picture, _OUT = the raster's active
//   size, aspect kept): a surface and viewport commit, no supervisor, no blank.
// - With an output engine (INvEvoOutputEngine: NvEvoOutputEngine when the host owns the display, NvEvoRmOutputEngine under GSP-RM) the
//   device also does full mode sets: a size the monitor has a detailed timing for is shown at that timing (its raster and refresh), a
//   connector no head drives is lit on a free head, a refresh rate is changed to another timing of the same size, and a connector left out
//   of a layout is turned off. Such a commit follows 10.3: the heads that change or go off are detached first (their planes and the OR's
//   owner cleared, one commit, the supervisor's stages 1 to 3 run from the deferred interrupt work while the commit waits for the core
//   notifier) and their outputs released (audio, link, OR power, panel); then each output is prepared (OR choice and power, DP training,
//   HDMI), the second commit attaches the ORs and programs the rasters, surfaces and viewports, and audio and backlight follow.
// - The surface is the core channel's own (EVO, 9.1: shown while no base is enabled) or window 2h of head h (NVDisplay, with the window
//   owned by its head and the window interlocked with the core). One commit: plane lists first, the core with its notifier, 10.3.
// - Layouts: each monitor shows its rectangle of one picture (VIEWPORT_POINT_IN / the window's POINT_IN), scaled to its raster.
//
// Without an output engine the device only takes over what the VBIOS lit and scales on those rasters. GB202 scans out by physical address
// (6.5) and is always under GSP-RM; under GSP-RM the connectors and EDID come from RM (NvEvoGsp) and the I2C/AUX path answers GspOwned.
//
// Locking: a kernel::Mutex is held around every commit and connector look (both may sleep: notifier waits, I2C, AUX, link training).
// Drawing (FramebufferGpu) is not locked: its callers serialize drawing, and a mode change runs on the desktop's thread like the drawing.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoModeset.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_evo {

inline constexpr uint32_t kNvEvoMaxConnectors = 16;
inline constexpr uint32_t kNvEvoEdidBytes = 512;      // the base block and the three extensions the reader takes
inline constexpr uint32_t kNvEvoMaxDeviceModes = 24;
inline constexpr uint32_t kNvEvoConnectorTimings = 8;   // the detailed timings kept per monitor
inline constexpr uint32_t kNvEvoSurfacePitchAlign = 256;   // EVO core surface pitch unit (9.1); a multiple of NVDisplay's 64

// The VRAM the owner set aside for the framebuffer: its CPU mapping (BAR1, write-combined) and how the planes name it (the ISO ctxdma
// covering it, 0xfb000000 | kind or the VRAM ctxdma, and the byte offset in it). The offset must be 256-byte aligned.
struct NvEvoScanoutMemory {
  ByteView cpu;
  NvEvoSurfaceRef image;
};

// The outputs of the board, DCB-shaped: the VBIOS's DCB when the host owns the display (NvEvoBiosOutputList), the display IDs of RM under
// GSP-RM (NvEvoRmDisplay). An output's index is what the EDID source and the boot state (NvEvoHeadOr::dcb_index) call it.
class INvEvoOutputList {
 public:
  virtual uint32_t output_count() const = 0;
  virtual bool output(uint32_t index, NvEvoDcbOutput& out) const = 0;

 protected:
  INvEvoOutputList() = default;
  ~INvEvoOutputList() = default;
};

class NvEvoBiosOutputList final : public INvEvoOutputList {
 public:
  explicit NvEvoBiosOutputList(const INvEvoBios& bios) : bios_(bios) {}
  uint32_t output_count() const override { return bios_.dcb_output_count(); }
  bool output(uint32_t index, NvEvoDcbOutput& out) const override { return bios_.dcb_output(index, out); }

 private:
  const INvEvoBios& bios_;
};

// Where a connector's EDID comes from: the VBIOS's DCB entries and CCB ports (owner's reads), or GSP-RM.
class INvEvoEdidSource {
 public:
  // The EDID of DCB output `dcb_index` into `out`; the number of bytes (0: none, or no monitor).
  virtual uint32_t read_edid(uint32_t dcb_index, const NvEvoDcbOutput& output, ByteView out) = 0;

 protected:
  INvEvoEdidSource() = default;
  ~INvEvoEdidSource() = default;
};

// The source the device uses when the host owns the display: the CCB entry of the output's i2c_index; DP over its AUX channel, the
// others over their bit-banged pins.
class NvEvoDdcEdidSource final : public INvEvoEdidSource {
 public:
  NvEvoDdcEdidSource(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip,
                     const INvEvoBios& bios);
  uint32_t read_edid(uint32_t dcb_index, const NvEvoDcbOutput& output, ByteView out) override;
  // What the last read_edid() ran into (Ok when it found an EDID or nothing answered).
  NvEvoStatus last_status() const { return status_; }

 private:
  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  const INvEvoBios& bios_;
  NvEvoStatus status_ = NvEvoStatus::Ok;
};

// The connector type and name stem of a DCB output type (CRT "VGA", TMDS "HDMI" when the entry allows it else "DVI", LVDS "LVDS", DP
// "DP", TV "TV").
ConnectorType nv_evo_connector_type(const NvEvoDcbOutput& output);
const char* nv_evo_connector_stem(const NvEvoDcbOutput& output);
// The pitch of a framebuffer line: 4 bytes per pixel rounded up to 256 bytes; 0 when it would not fit the 15-bit size fields.
uint32_t nv_evo_framebuffer_pitch(uint32_t width);

enum class NvEvoDisplayError : uint8_t {
  None,
  NoLitHead,        // no head is lit and none can be (no output engine, or no connected monitor with a timing)
  NoMode,           // the size is zero, larger than any raster the monitor has, or not offered
  NoMemory,         // the framebuffer memory is too small for the picture
  BadLayout,        // a placement outside the picture, on a connector that cannot show it, or two on one connector
  CommitFailed,     // a method builder, the push buffer or a notifier wait failed (last_status())
  NoHead,           // every head the output may use is taken
  OutputFailed,     // the output engine could not prepare the output (OR, link training, HDMI: last_status())
};
const char* nv_evo_display_error_name(NvEvoDisplayError error);

// The time source of a commit's waits: each delay also runs the output engine's service() (the supervisor's deferred work when no
// interrupt thread does it). Not reentrant: a service() that waits does not run service() again.
class NvEvoServiceTime final : public driver::ITimeSource {
 public:
  NvEvoServiceTime(driver::ITimeSource& base, INvEvoOutputEngine* engine) : base_(base), engine_(engine) {}
  uint64_t now_us() const override { return base_.now_us(); }
  void delay_us(uint64_t us) override;

 private:
  driver::ITimeSource& base_;
  INvEvoOutputEngine* engine_;
  bool in_service_ = false;
};

class NvEvoDisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  // `windows[n]`: NVDisplay window channel n (null where not created; EVO: empty). `sync`: the 4 KiB sync buffer (9.4) with the core
  // notifier at offset 0. `engine`: the output engine for full mode sets (null: takeover and scaling only). Everything given must outlive
  // the device; `boot` is copied.
  NvEvoDisplayDevice(driver::ITimeSource& time, const NvEvoChip& chip, const INvEvoOutputList& outputs, INvEvoEdidSource& edid,
                     NvEvoPushBuffer& core, ArrayView<NvEvoPushBuffer* const> windows, ArrayView<uint32_t> sync, const NvEvoScanoutMemory& memory,
                     const NvEvoBootState& boot, const char* name, INvEvoOutputEngine* engine = nullptr);
  NvEvoDisplayDevice(const NvEvoDisplayDevice&) = delete;
  NvEvoDisplayDevice& operator=(const NvEvoDisplayDevice&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Finds the connectors, reads their EDIDs, and shows a cleared framebuffer of the primary monitor's size on every lit head (the
  // takeover commit). With an output engine and no lit head, the first connected monitor with a detailed timing is lit at its preferred
  // timing. False when nothing can be shown or the commit failed (last_error()).
  bool initialize() override;
  // Leaves the picture as it is: the VBIOS's console takes over again after the owner's engine fini (7.4).
  void shutdown() override {}

  // --- IGraphicsProcessingUnit: the sizes the primary monitor can show.
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }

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
  bool supports_multiple_displays() const override;
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- For the owner and the tests
  NvEvoDisplayError last_error() const { return error_; }
  NvEvoStatus last_status() const { return status_; }
  uint32_t primary_connector() const { return primary_; }
  // The connector a head drives, or ~0u.
  uint32_t head_connector(uint32_t head) const;
  bool taken_over() const { return taken_over_; }
  // The raster head `head` runs (false when it is off).
  bool head_mode(uint32_t head, NvEvoMode& out) const;
  // The route of a lit head (its OR, protocol, link).
  bool head_route(uint32_t head, NvEvoOutputRoute& out) const;

 private:
  struct Connector {
    ConnectorType type = ConnectorType::Unknown;
    char name[16] = {};
    uint8_t dcb_index = 0;          // the entry the EDID is read through, and the one a mode set lights
    NvEvoDcbOutput output;
    uint32_t dcb_mask = 0;          // every DCB entry of the connector
    uint8_t crt_index = 0xff;       // DVI-I: the CRT entry beside the digital one (lit for an analog monitor)
    NvEvoDcbOutput crt_output;
    uint32_t head = ~0u;            // the head that drives it
    bool connected = false;
    uint8_t edid[kNvEvoEdidBytes] = {};
    uint32_t edid_bytes = 0;
    // From the EDID: its detailed timings, bits per colour, HDMI and audio, and the ELD.
    NvEvoTiming timings[kNvEvoConnectorTimings];
    uint32_t timing_count = 0;
    uint32_t bpc = 8;
    bool hdmi = false, audio = false;
    bool analog = false;            // the EDID says the monitor has an analog input
    uint8_t eld[kNvEvoEldMaxBytes] = {};
    uint32_t eld_bytes = 0;
  };
  // What a head does.
  struct Head {
    bool active = false;
    uint32_t connector = ~0u;
    NvEvoMode mode;
    uint32_t refresh_millihz = 0;
    NvEvoOutputConfig config;   // (its eld view is not kept)
    NvEvoOutputRoute route;
    bool from_boot = false;     // lit by the VBIOS (its configuration is restated by the takeover)
  };
  // One head's part of what is shown.
  struct Shown {
    uint32_t head = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;   // its rectangle of the picture
  };
  // One monitor of a request: where it shows what, and the raster it needs.
  struct Target {
    uint32_t connector = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    NvEvoMode mode;
    bool modeset = false;
    uint32_t head = ~0u;
  };

  void find_connectors();
  bool detect(uint32_t connector);   // true when anything changed
  void build_modes();
  // The raster connector `c` shows a w x h picture on: an EDID timing of exactly that size (preferred, then the current refresh, then the
  // highest), the head's raster when it holds the picture, else the preferred or largest timing holding it. False when none does.
  [[nodiscard]] bool choose_raster(uint32_t c, uint32_t width, uint32_t height, NvEvoMode& out) const;
  // Shows `targets` (a picture of fb_width x fb_height) with the mode sets they need; `others_off` turns off every lit head not in them
  // (with an engine). On failure the previous configuration stays recorded, except heads already detached, which stay off.
  [[nodiscard]] bool apply(Target* targets, uint32_t count, uint32_t fb_width, uint32_t fb_height, bool others_off);
  [[nodiscard]] NvEvoStatus commit(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height, uint32_t pitch, uint32_t attach,
                                   uint32_t detach);
  [[nodiscard]] bool fail(NvEvoDisplayError error) {
    error_ = error;
    return false;
  }
  [[nodiscard]] bool fail(NvEvoDisplayError error, NvEvoStatus status) {
    status_ = status;
    error_ = error;
    return false;
  }
  const Head* head_of(uint32_t connector) const;
  static bool fits(const NvEvoMode& mode, uint32_t width, uint32_t height);
  void release_head(uint32_t head);
  uint32_t sors_in_use(uint32_t except_head) const;
  uint32_t active_heads() const;

  driver::ITimeSource& time_;
  NvEvoChip chip_;
  const INvEvoOutputList& outputs_;
  INvEvoEdidSource& edid_;
  NvEvoPushBuffer& core_;
  ArrayView<NvEvoPushBuffer* const> windows_;
  ArrayView<uint32_t> sync_;
  NvEvoScanoutMemory memory_;
  NvEvoBootState boot_;
  const char* name_;
  INvEvoOutputEngine* engine_;
  NvEvoServiceTime service_time_;
  kernel::Mutex mutex_;
  Connector connectors_[kNvEvoMaxConnectors];
  uint32_t connector_count_ = 0;
  uint32_t primary_ = 0;
  DisplayMode modes_[kNvEvoMaxDeviceModes] = {};
  uint32_t mode_count_ = 0;
  uint32_t current_ = 0;
  Head heads_[kNvEvoMaxBootHeads];
  Head pending_[kNvEvoMaxBootHeads];   // the heads a commit attaches (prepared, not yet committed)
  Shown shown_[kNvEvoMaxBootHeads];
  uint32_t shown_count_ = 0;
  bool taken_over_ = false;   // a picture was shown
  bool restated_ = false;     // a commit went through (the boot configuration was restated in it)
  // The method lists of a commit (2 KiB each: kept here rather than on the stack; used under mutex_).
  NvEvoMethodList core_list_;
  NvEvoMethodList window_lists_[kNvEvoMaxBootHeads];
  NvEvoDisplayError error_ = NvEvoDisplayError::None;
  NvEvoStatus status_ = NvEvoStatus::Ok;
};

}  // namespace hardware::nv_evo
