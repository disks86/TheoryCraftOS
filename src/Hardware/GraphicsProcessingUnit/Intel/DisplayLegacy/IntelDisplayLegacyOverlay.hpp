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

// The video overlay of i830 to i965GM (docs/Hardware/Intel/DisplayLegacy.md section 5.3.1, companion DisplayLegacy.Overlay.md).
//
// The overlay reads its state from a register image in graphics memory and is switched by MI_OVERLAY_FLIP on the render ring, which
// the family unit owns. This class therefore does not submit anything: it writes the image page it is given and hands back the ring
// commands (MI_OVERLAY_FLIP, MI_WAIT_FOR_EVENT, padded to an even dword count with MI_NOOP) that the caller submits in order. A step
// that needs the ring to finish before the next one (switching on, the two-step switch-off, waiting for a flip that is still pending)
// is reported with `retry` set: the caller submits the commands, waits until the ring has executed them, calls completed(), and then
// repeats its request.
//
// Pure parts are free functions so that host tests can check them alone: the scale factors, the colour key per primary format, the
// coefficient word encoder and the computed polyphase filters (section 5.3.1 step 5; fixed tables of the companion otherwise).
//
// Locking: one overlay per device; the owner serialises calls (the image page and the ring are shared state of the device).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_legacy {

// Source formats (section 5.3.1 OCMD): packed YUV 4:2:2 in its four byte orders, and the planar formats with separate U and V planes.
// Packed 4:1:1 and the RGB codes are not offered (see the status file: no driver for these parts programs them).
enum class OverlayFormat : uint8_t {
  Yuyv,
  Yvyu,
  Uyvy,
  Vyuy,
  Yuv422Planar,   // U and V at half width, full height
  Yuv420Planar,   // half width, half height (YV12/I420)
  Yuv411Planar,   // quarter width, full height (OCMD code 14)
  Yuv410Planar,   // quarter width, half height (OCMD code 14)
};
[[nodiscard]] bool overlay_format_is_planar(OverlayFormat format);
[[nodiscard]] uint8_t overlay_uv_horizontal_subsampling(OverlayFormat format);
[[nodiscard]] uint8_t overlay_uv_vertical_subsampling(OverlayFormat format);

// The 12.12 fixed-point steps of section 5.3.1 "Scaling" steps 1 and 2, and the three image words of step 3.
struct OverlayScale {
  uint32_t x = 0, y = 0;         // Y steps (4096 = 1.0), multiples of the UV steps times the subsampling
  uint32_t x_uv = 0, y_uv = 0;
  uint32_t yrgbscale = 0, uvscale = 0, uvscalev = 0;
};
[[nodiscard]] OverlayScale overlay_scale(uint16_t src_w, uint16_t src_h, uint16_t dst_w, uint16_t dst_h, uint8_t uv_hsub, uint8_t uv_vsub);

// SWIDTHSW for one plane: (round_up((address & (a - 1)) + width_bytes, a) - 32) >> 3 with a = 32 on Gen2 and 64 on Gen3/i965 (0 for
// an empty line).
[[nodiscard]] uint32_t overlay_swidthsw(bool gen2, uint32_t address, uint32_t width_bytes);

// The destination colour key (DCLRKV, and the mask of DCLRKM without the enable bit) for a key colour `c` and the format of the primary
// plane the key is compared with.
struct OverlayColorKey {
  uint32_t value = 0;
  uint32_t mask = 0;
};
[[nodiscard]] OverlayColorKey overlay_color_key(PixelFormat primary, uint32_t c);

// A polyphase filter coefficient word (bit 15 sign, 14:12 exponent, 11:0 mantissa with `significant` used bits): the largest exponent
// whose mantissa still fits; magnitudes of 2.0 and above are clamped to the largest word. decode gives the value the hardware uses.
[[nodiscard]] uint16_t encode_overlay_coefficient(double value, uint8_t significant);
[[nodiscard]] double decode_overlay_coefficient(uint16_t word);
// Section 5.3.1 step 5: a Hamming-windowed sinc filter for a scale step (4096 = 1.0; the cutoff is the step clamped to 1.0 .. 3.0),
// 17 phases of `taps` (3 or 5) words, phase-major; every phase decodes to a sum of exactly 1.0. `horizontal` and `y` choose the
// significant bits (horizontal: 9 for the centre tap, 7 for the others; vertical: Y centre 8, the rest 6). `out` must hold 17 * taps.
// False (nothing written) for another tap count or a short output.
[[nodiscard]] bool compute_overlay_filter(uint32_t scale, uint8_t taps, bool horizontal, bool y, ArrayView<uint16_t> out);

enum class OverlayFilter : uint8_t {
  Fixed,      // the tables of DisplayLegacy.Overlay.md (what Linux loads)
  Computed,   // compute_overlay_filter() for the current scale
};

// What the overlay shows: a source rectangle of a buffer, scaled into a destination rectangle of a pipe.
struct OverlayImage {
  uint8_t pipe = 0;
  OverlayFormat format = OverlayFormat::Yuyv;
  uint32_t buffer = 0;             // graphics address of the buffer (GGTT, or the bus address where the overlay reads physically)
  uint32_t buffer_size = 0;        // bytes
  uint32_t offset_y = 0, offset_u = 0, offset_v = 0;   // plane offsets in the buffer (U and V: planar formats only)
  uint32_t stride_y = 0, stride_uv = 0;                 // bytes (stride_uv: planar formats only)
  uint16_t src_w = 0, src_h = 0;
  int32_t dst_x = 0, dst_y = 0;    // on the pipe
  uint16_t dst_w = 0, dst_h = 0;
  bool tiled = false;              // refused: the overlay is only used with linear surfaces
};

// What the overlay needs to know of the pipe it is shown on.
struct OverlayPipe {
  bool active = false;
  uint16_t width = 0, height = 0;  // PIPESRC
  bool double_wide = false;
  bool gamma_enabled = false;      // the pipe gamma is on: OCONFIG gamma 2 enable
  bool gamma_8bit = true;          // the pipe gamma runs the 8-bit palette: OCONFIG colour-correction output 8 bit
  PixelFormat primary = PixelFormat::Xrgb8888;   // format of the plane the colour key is compared with
  bool panel_fitter = false;       // the GMCH panel fitter scales this pipe
};

// The overlay's colour controls and key (section 5.3.1 defaults).
struct OverlayAttributes {
  int16_t brightness = -19;        // -128 .. 127
  uint16_t contrast = 75;          // 0 .. 255
  uint16_t saturation = 146;       // 0 .. 1023
  uint32_t color_key = 0x0101FE;
  bool key_enabled = true;
  OverlayFilter filter = OverlayFilter::Fixed;
};

enum class OverlayCheck : uint8_t {
  Ok,
  NoOverlay,           // the platform has no overlay
  NoSuchPipe,
  PipeInactive,
  DoubleWide,
  Tiled,
  SourceTooLarge,      // above 2048 x 2046 (i830, i845G: 1024 x 1088)
  SourceTooSmall,      // below 20 x 12
  WidthNotSubsampled,  // the source width is not a multiple of the horizontal chroma subsampling
  PackedOffset,        // a packed plane offset that is not a multiple of 4 bytes (one Y0 U Y1 V group)
  StrideMisaligned,    // not a multiple of 64 bytes (256 on i830/i845G)
  StrideOutOfRange,    // i965 Y stride below 512, Y above 4096 (planar) or 8192 (packed), UV above 2048, or a line wider than its stride
  BufferTooSmall,      // a plane runs past the end of the buffer
  OutsidePipe,         // empty destination, or one leaving the pipe
  DownscaleTooLarge,   // 8 times or more in a direction
};
[[nodiscard]] const char* overlay_check_name(OverlayCheck check);
[[nodiscard]] OverlayCheck check_overlay_image(const Chip& chip, const OverlayImage& image, const OverlayPipe& pipe);

enum class OverlayAction : uint8_t {
  None,
  SwitchOn,          // MI_OVERLAY_FLIP on (with the filter update), then a wait for the flip
  Continue,          // MI_OVERLAY_FLIP continue (filter update only when the scale changed)
  WaitPendingFlip,   // the previous flip is still pending: wait for it, then repeat
  SwitchOff,         // continue with the filter update and wait, then off with the filter update and wait
};

struct OverlayFlip {
  OverlayAction action = OverlayAction::None;
  bool retry = false;            // submit, wait for the commands to complete, call completed(), then repeat the request
  uint8_t count = 0;
  uint32_t dwords[8] = {};
  // A source buffer the overlay no longer reads and the caller may release now (0: none).
  uint32_t released_buffer = 0;
};

struct OverlayReleased {
  uint8_t count = 0;
  uint32_t buffers[2] = {};
};

class IntelDisplayLegacyOverlay {
 public:
  // `page` is the CPU mapping of the image page (at least DisplayLegacy.Overlay.md table 1 long, normally 4 KiB, zero-filled by the
  // caller), `page_address` the address the hardware reads it at (physical on i830 to i945GM, GGTT on G33, Pineview, i965; 4 KiB
  // aligned). `pci` is needed on i830 only (the host bridge clock-gate bit of section 5.3.1).
  IntelDisplayLegacyOverlay(const DisplayIo& io, ByteView page, uint32_t page_address, const IPciBus* pci = nullptr);

  // InvalidArgument for a page that is too short or misaligned, WrongPlatform without an overlay; Ok when the object can be used.
  [[nodiscard]] DisplayStatus status() const { return status_; }
  [[nodiscard]] bool on() const { return on_; }
  [[nodiscard]] uint8_t pipe() const { return pipe_; }

  // Shows `image` on its pipe. Writes the image page and returns the commands in `flip`. InvalidArgument (with *why) for an image the
  // overlay cannot show; WrongState when the object is unusable.
  [[nodiscard]] DisplayStatus put_image(const OverlayImage& image, const OverlayPipe& pipe, OverlayFlip* flip, OverlayCheck* why = nullptr);
  // Switches the overlay off (a no-op flip with action None when it is already off).
  [[nodiscard]] DisplayStatus switch_off(OverlayFlip* flip);
  // Section 5.3.1 "tied to the pipe": called at the start of every plane-disable pass of `pipe`; switches the overlay off if it shows on
  // that pipe.
  [[nodiscard]] DisplayStatus pipe_disabling(uint8_t pipe, OverlayFlip* flip);
  // The commands of `flip` have executed (call it for every flip with commands). Returns the source buffers the overlay no longer
  // reads, which the caller may release.
  OverlayReleased completed(const OverlayFlip& flip);

  // Brightness, contrast, saturation, key and filter; InvalidArgument outside the ranges. Written to the image at once and seen by the
  // hardware at the next flip.
  [[nodiscard]] DisplayStatus set_attributes(const OverlayAttributes& attributes);
  const OverlayAttributes& attributes() const { return attributes_; }
  // OGAMC0..5 (Gen3 and i965 only: WrongPlatform on Gen2). Each colour byte must rise strictly 0 < g0 < ... < g5 < 0xFF and no byte of
  // g5 may be 0x80 (InvalidArgument); only while the overlay is off (WrongState).
  [[nodiscard]] DisplayStatus set_gamma(const uint32_t (&gamma)[6]);
  // DOVSTA bit 17.
  [[nodiscard]] bool underrun() const;

 private:
  void store32(uint16_t offset, uint32_t value);
  void store16(uint16_t offset, uint16_t value);
  void write_attributes();
  void load_filters(const OverlayScale& scale);
  void emit_flip(OverlayFlip* flip, uint32_t mode, bool filter_update) const;
  void i830_clock_gating(bool overlay_on);
  [[nodiscard]] uint32_t pfit_vertical_ratio() const;

  DisplayIo io_;   // a bundle of references; the owner keeps what it refers to alive
  ByteView page_;
  uint32_t page_address_;
  const IPciBus* pci_;
  DisplayStatus status_ = DisplayStatus::Ok;
  OverlayAttributes attributes_;
  bool on_ = false;
  uint8_t pipe_ = 0;
  bool have_scale_ = false;
  uint32_t last_x_scale_ = 0, last_y_scale_ = 0;
  uint32_t current_buffer_ = 0;   // read by the last flip
  uint32_t old_buffer_ = 0;       // read before the last flip, until it completes
};

}  // namespace hardware::intel_display_legacy
