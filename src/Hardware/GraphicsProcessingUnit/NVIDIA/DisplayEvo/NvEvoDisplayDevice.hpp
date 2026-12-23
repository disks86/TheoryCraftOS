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
// (FramebufferGpu) shown on the heads the VBIOS lit, and the connectors of the board with their monitors (IMonitorSource).
//
// What it does (DisplayEvo.md 7.5, 9.1, 10.3, 10.4, 12.2, 12.3.6, 12.10, 12.11):
// - Connectors come from the DCB outputs (VideoBios.md, through INvEvoBios and NvEvoBiosOutputList; under GSP-RM from RM's display IDs,
//   NvEvoRmDisplay), one per connector index: a DVI-I connector with a CRT and a
//   TMDS entry is one connector. Its EDID is read over the CCB port of the first entry with one: over the AUX channel (I2C over AUX,
//   NvEvoAux) for DP, over the bit-banged DDC pins (NvEvoI2cBus) otherwise, with the shared EDID reader (AMD/I2cEdid). A connector is
//   connected when a monitor answers with an EDID or when the VBIOS lit it (an LVDS panel often has none).
// - The heads the VBIOS lit (nv_evo_read_boot_state, given by the owner) keep their raster, clock and OR: the first commit restates them
//   (nv_evo_takeover_methods), so nothing blanks. Every mode the device offers is a framebuffer size that the head's scaler shows on that
//   raster (VIEWPORT_SIZE_IN = the picture, _OUT = the raster's active size): the monitor's native mode first, then the EDID timings and
//   the common sizes that fit inside it. A mode change is a surface and viewport commit (no supervisor, no blank).
// - The surface is the core channel's own (EVO, 9.1: shown while no base is enabled) or window 2h of head h (NVDisplay, with the window
//   owned by its head and the window interlocked with the core). One commit: plane lists first, the core with its notifier, 10.3.
// - Layouts: each lit monitor shows its rectangle of one picture (VIEWPORT_POINT_IN / the window's POINT_IN), scaled to its raster.
//
// What it does not: light an output the VBIOS left dark, or change a raster or refresh rate (a full modeset through the supervisor, DP
// training and the VBIOS scripts; see the status file, W6). GB202 scans out by physical address (6.5) and is always under GSP-RM; under
// GSP-RM the connectors and EDID come from RM (NvEvoGsp, W5) and the I2C/AUX path answers GspOwned.
//
// Locking: a kernel::Mutex is held around every commit and connector look (both may sleep: notifier waits, I2C, AUX). Drawing
// (FramebufferGpu) is not locked: its callers serialize drawing, and a mode change runs on the desktop's thread like the drawing.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_evo {

inline constexpr uint32_t kNvEvoMaxConnectors = 16;
inline constexpr uint32_t kNvEvoEdidBytes = 512;      // the base block and the three extensions the reader takes
inline constexpr uint32_t kNvEvoMaxDeviceModes = 24;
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
  NoLitHead,        // the VBIOS lit no head: nothing can be shown without a full modeset (W6)
  NoMode,           // the size is larger than the raster, zero, or not offered
  NoMemory,         // the framebuffer memory is too small for the picture
  BadLayout,        // a placement outside the picture, on a connector that is not lit, or two on one connector
  CommitFailed,     // a method builder, the push buffer or a notifier wait failed (last_status())
};
const char* nv_evo_display_error_name(NvEvoDisplayError error);

class NvEvoDisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  // `windows[n]`: NVDisplay window channel n (null where not created; EVO: empty). `sync`: the 4 KiB sync buffer (9.4) with the core
  // notifier at offset 0. Everything given must outlive the device; `boot` is copied.
  NvEvoDisplayDevice(driver::ITimeSource& time, const NvEvoChip& chip, const INvEvoOutputList& outputs, INvEvoEdidSource& edid,
                     NvEvoPushBuffer& core, ArrayView<NvEvoPushBuffer* const> windows, ArrayView<uint32_t> sync, const NvEvoScanoutMemory& memory,
                     const NvEvoBootState& boot, const char* name);
  NvEvoDisplayDevice(const NvEvoDisplayDevice&) = delete;
  NvEvoDisplayDevice& operator=(const NvEvoDisplayDevice&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Finds the connectors, reads their EDIDs, and shows a cleared framebuffer of the primary monitor's native size on every lit head
  // (the takeover commit). False when no head is lit or the commit failed (last_error()).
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
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  bool supports_multiple_displays() const override { return boot_.count > 1; }
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- For the owner and the tests
  NvEvoDisplayError last_error() const { return error_; }
  NvEvoStatus last_status() const { return status_; }
  uint32_t primary_connector() const { return primary_; }
  // The connector a lit head drives, or ~0u.
  uint32_t head_connector(uint32_t head) const;
  bool taken_over() const { return taken_over_; }

 private:
  struct Connector {
    ConnectorType type = ConnectorType::Unknown;
    char name[16] = {};
    uint8_t dcb_index = 0;          // the entry the EDID is read through
    NvEvoDcbOutput output;
    uint32_t dcb_mask = 0;          // every DCB entry of the connector
    uint32_t lit_head = ~0u;        // the head the VBIOS drives it with
    bool connected = false;
    uint8_t edid[kNvEvoEdidBytes] = {};
    uint32_t edid_bytes = 0;
  };
  // One head's part of what is shown.
  struct Shown {
    uint32_t head = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;   // its rectangle of the picture
  };

  void find_connectors();
  bool detect(uint32_t connector);   // true when anything changed
  void build_modes();
  // Shows `shown` on the heads in one commit with a picture of fb_width x fb_height; on failure the previous configuration stays recorded.
  [[nodiscard]] bool show(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height);
  [[nodiscard]] NvEvoStatus commit(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height, uint32_t pitch);
  [[nodiscard]] bool fail(NvEvoDisplayError error) {
    error_ = error;
    return false;
  }
  const NvEvoBootHead* boot_head(uint32_t connector) const;
  bool fits_raster(const NvEvoBootHead& head, uint32_t width, uint32_t height) const;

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
  kernel::Mutex mutex_;
  Connector connectors_[kNvEvoMaxConnectors];
  uint32_t connector_count_ = 0;
  uint32_t primary_ = 0;
  DisplayMode modes_[kNvEvoMaxDeviceModes] = {};
  uint32_t mode_count_ = 0;
  uint32_t current_ = 0;
  Shown shown_[kNvEvoMaxBootHeads];
  uint32_t shown_count_ = 0;
  bool taken_over_ = false;
  // The method lists of a commit (2 KiB each: kept here rather than on the stack; used under mutex_).
  NvEvoMethodList core_list_;
  NvEvoMethodList window_lists_[kNvEvoMaxBootHeads];
  NvEvoDisplayError error_ = NvEvoDisplayError::None;
  NvEvoStatus status_ = NvEvoStatus::Ok;
};

}  // namespace hardware::nv_evo
