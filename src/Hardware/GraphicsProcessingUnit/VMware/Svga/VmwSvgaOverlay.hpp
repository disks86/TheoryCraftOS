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
// The video overlay of a VMware SVGA II device (Svga.md 13.1): up to SVGA_NUM_OVERLAY_UNITS (32) streams, each programmed with two
// SVGA_CMD_ESCAPE commands in one submission, SVGA_ESCAPE_VMWARE_VIDEO_SET_REGS {cmdType, streamId} + {registerId, value}[n] and then
// SVGA_ESCAPE_VMWARE_VIDEO_FLUSH {cmdType, streamId}, both in the namespace SVGA_ESCAPE_NSID_VMWARE.
//
// Offered only when the FIFO has both SVGA_FIFO_CAP_VIDEO and SVGA_FIFO_CAP_ESCAPE (never on SVGA3, which has no FIFO).
//
// The plane layout is the host's (overlay_planes): w rounded up to even (and h too for YV12); YV12 has three planes with pitches w, w/2, w/2 at
// offsets 0, w*h, w*h + (w/2)*(h/2) and SIZE = w*h + 2*(w/2)*(h/2); YUY2 and UYVY one plane of pitch 2*w and SIZE 2*w*h. The unit computes
// SIZE and the pitches itself, so a caller cannot hand the host a layout that runs past its buffer; Linux takes them from user space as they are.
//
// With screen objects all 21 registers are sent (DATA_GMRID and DST_SCREEN_ID, SVGA_ID_INVALID meaning global coordinates); on the legacy unit
// only up to PITCH_3, and the source must then be in VRAM (SVGA_GMR_FRAMEBUFFER). A stream is stopped with SET_REGS {ENABLED = 0} and FLUSH.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::vmw_svga {

inline constexpr uint32_t kOverlayStreams = 32;   // SVGA_NUM_OVERLAY_UNITS

enum class OverlayStatus : uint8_t {
  Ok,
  NotSupported,   // the FIFO lacks SVGA_FIFO_CAP_VIDEO or SVGA_FIFO_CAP_ESCAPE, or the unit is stopped
  BadStream,      // a stream id of 32 or more
  BadFormat,      // not YV12, YUY2 or UYVY
  BadSize,        // a zero or oversized stream, an empty source or destination, a source rectangle outside the stream
  BadBuffer,      // the planes run past the buffer: past VRAM for SVGA_GMR_FRAMEBUFFER, or a GMR on the legacy unit (VRAM only there)
  SubmitFailed,   // the command path refused the escapes
};
const char* overlay_status_name(OverlayStatus status);

struct OverlayPlanes {
  uint32_t planes = 0;
  uint32_t width = 0, height = 0;   // after rounding
  uint32_t pitches[3] = {};
  uint32_t offsets[3] = {};         // from DATA_OFFSET
  uint32_t size = 0;                // SVGA_VIDEO_SIZE
};
// The layout the host reads for a stream of `format` and `width` x `height` (Svga.md 13.1). BadSize for a zero size or one whose SIZE does not fit
// 32 bits.
[[nodiscard]] OverlayStatus overlay_planes(uint32_t format, uint32_t width, uint32_t height, OverlayPlanes* out);

struct OverlayStream {
  uint32_t format = 0;                    // reg::kOverlayFormat*
  uint32_t width = 0, height = 0;         // the source buffer's picture size (SVGA_VIDEO_WIDTH / HEIGHT)
  uint32_t data_gmr = 0xFFFFFFFEu;        // SVGA_GMR_FRAMEBUFFER (VRAM) or a GMR id
  uint32_t data_offset = 0;               // from the start of VRAM or the GMR
  uint64_t gmr_bytes = 0;                 // the GMR's size when data_gmr is a GMR (the planes must fit it)
  uint32_t src_x = 0, src_y = 0, src_width = 0, src_height = 0;   // within the picture
  int32_t dst_x = 0, dst_y = 0;           // signed (the registers take them as signed)
  uint32_t dst_width = 0, dst_height = 0;
  bool color_key = false;                 // SVGA_VIDEO_FLAG_COLORKEY: the video shows only where the destination equals `color_key_value`
  uint32_t color_key_value = 0;           // low 24 bits
  uint32_t dst_screen = 0xFFFFFFFFu;      // a screen object id, or SVGA_ID_INVALID for global coordinates (screen objects only)
};

class VmwSvgaOverlay {
 public:
  // `sink` carries the escapes (the FIFO, or command buffers on a device that has both). `info` is the identified device, `fifo_capabilities`
  // what the configured FIFO reports (0 for no FIFO).
  VmwSvgaOverlay(IVmwSvgaCommandSink& sink, const VmwSvgaDeviceInfo& info, uint32_t fifo_capabilities);

  bool supported() const { return supported_; }
  // Programs `stream` and shows it (a second call moves or changes it).
  [[nodiscard]] OverlayStatus show(uint32_t stream, const OverlayStream& settings);
  // Stops `stream`; Ok also for one that is not shown (nothing is sent then).
  [[nodiscard]] OverlayStatus stop(uint32_t stream);
  // Stops every shown stream (before the device is disabled); false if one could not be stopped. Later calls are refused until start().
  [[nodiscard]] bool stop_all();
  // Accepts calls again after stop_all() (resume).
  void start();
  bool shown(uint32_t stream) const;
  uint32_t shown_count() const;

 private:
  OverlayStatus check_locked(const OverlayStream& s, OverlayPlanes* planes) const;
  [[nodiscard]] bool send_locked(uint32_t stream, ArrayView<const uint32_t> items);
  IVmwSvgaCommandSink& sink_;
  bool supported_ = false;
  bool all_registers_ = false;   // screen objects: DATA_GMRID and DST_SCREEN_ID too
  bool accepting_ = true;
  uint32_t vram_bytes_ = 0;
  uint32_t shown_ = 0;           // a bit per stream
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::vmw_svga
