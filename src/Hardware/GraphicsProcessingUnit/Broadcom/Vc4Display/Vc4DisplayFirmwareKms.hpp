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

// The firmware-driven display ("firmware KMS", docs/Hardware/Broadcom/Vc4Display.FirmwareKms.md): the fallback in which the VideoCore firmware
// programs the HVS, the pixel valves and the encoders, and the OS only hands it planes and modes through mailbox property tags. In this mode no
// display register is touched; the only registers are the SMI block's three, used by the firmware as a vblank doorbell on BCM2835/6/7 and BCM2711.
//
// Every display is named by the firmware's display id (section 3), as the tags take it; the display index (0..count-1) is used only for
// FRAMEBUFFER_GET_DISPLAY_ID and FRAMEBUFFER_SET_DISPLAY_NUM.
//
// Not synchronized: the display device serializes calls (they sleep in the mailbox). handle_interrupt() may run on another core: it touches only the
// SMI registers and atomics.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiMode.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPlane.hpp"
#include "Hardware/Platform/RaspberryPi/VcMailbox.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// --- Section 2: tags
inline constexpr uint32_t kTagFbGetNumDisplays = 0x00040013;
inline constexpr uint32_t kTagFbGetDisplayId = 0x00040016;
inline constexpr uint32_t kTagFbSetDisplayNum = 0x00048013;
inline constexpr uint32_t kTagFbBlank = 0x00040002;
inline constexpr uint32_t kTagGetDisplayCfg = 0x00040018;
inline constexpr uint32_t kTagGetDisplayTiming = 0x00040017;
inline constexpr uint32_t kTagSetTiming = 0x00048017;
inline constexpr uint32_t kTagSetPlane = 0x00048015;
inline constexpr uint32_t kTagSetDisplayPower = 0x00048019;
inline constexpr uint32_t kTagGetEdidBlockDisplay = 0x00030023;

// --- Section 3: display ids
enum class FkmsDisplay : uint8_t { MainLcd = 0, AuxLcd = 1, Hdmi0 = 2, Composite = 3, ForcedLcd = 4, ForcedTv = 5, ForcedOther = 6, Hdmi1 = 7, ForcedTv2 = 8 };
inline constexpr uint32_t kFkmsDisplayIdCount = 9;
inline constexpr uint32_t kFkmsMaxDisplays = 8;           // CRTCs this unit creates (the firmware has never reported more than five)
inline constexpr uint32_t kFkmsPlanesPerDisplay = 8;
inline constexpr uint32_t kFkmsMaxRefreshHz = 85;         // the Raspberry Pi kernel's default limit (a module parameter there)
inline constexpr uint32_t kEdidBlockBytes = 128;

// --- Section 4: structures
inline constexpr uint32_t kSetPlaneWords = 15;    // 60 bytes
inline constexpr uint32_t kSetTimingsWords = 9;   // 36 bytes

// vc_image_type codes.
namespace fkms_image {
inline constexpr uint8_t kRgb565 = 1, kYuv420 = 3, kRgb888 = 5, kRgba32 = 15, kYuvUv = 19, kTfRgba32 = 20, kTfRgbx32 = 21, kTfRgb565 = 25,
                         kBgr888 = 31, kYuv422Planar = 42, kArgb8888 = 43, kXrgb8888 = 44, kRgbx32 = 49, kRgbx8888 = 50, kBgrx8888 = 51,
                         kYuv420Sp = 52, kYuv420S = 58, kYuv10Col = 59;
}
// Colour encoding codes.
namespace fkms_encoding {
inline constexpr uint8_t kBt601Limited = 1, kBt709Limited = 2, kJpeg = 3, kBt2020Limited = 9;
}
// transform bits.
inline constexpr uint32_t kFkmsRotate180 = uint32_t{1} << 1, kFkmsFlipHorizontal = uint32_t{1} << 16, kFkmsFlipVertical = uint32_t{1} << 17;
// Timing flags.
inline constexpr uint32_t kFkmsHsyncPositive = 1u << 0, kFkmsVsyncPositive = 1u << 1, kFkmsInterlaced = 1u << 2, kFkmsLimitedRange = 1u << 8,
                          kFkmsDvi = 1u << 9, kFkmsDoubleClock = 1u << 10;
inline constexpr uint32_t kFkmsAspectShift = 4, kFkmsAspectMask = 0xf0;
enum class FkmsAspect : uint8_t { None = 0, Ratio4x3 = 1, Ratio16x9 = 2, Ratio64x27 = 3, Ratio256x135 = 4 };

struct FkmsPlane {
  uint8_t display = 0;           // display id
  uint8_t plane_id = 0;
  uint8_t image_type = 0;
  int8_t layer = 0;              // -127: the bottom layer
  uint16_t width = 0, height = 0;
  uint16_t pitch = 0;            // bytes per line of plane 0; SAND128: the column height in lines
  uint16_t vpitch = 0;
  uint32_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;   // 16.16
  int16_t dst_x = 0, dst_y = 0;
  uint16_t dst_w = 0, dst_h = 0;
  uint8_t alpha = 0;
  uint8_t num_planes = 0;
  uint8_t is_vu = 0;
  uint8_t color_encoding = 0;
  uint32_t planes[4] = {};
  uint32_t transform = 0;
};
// SET_PLANE's value words. False if `out` is not kSetPlaneWords long.
[[nodiscard]] bool encode_set_plane(const FkmsPlane& plane, ArrayView<uint32_t> out);
[[nodiscard]] bool decode_set_plane(ArrayView<const uint32_t> words, FkmsPlane* out);

struct FkmsTimings {
  uint8_t display = 0;
  uint16_t video_id_code = 0;
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0, hskew = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0, vscan = 0;
  uint16_t vrefresh = 0;
  uint32_t flags = 0;
};
[[nodiscard]] bool encode_timings(const FkmsTimings& timings, ArrayView<uint32_t> out);
// The firmware's answer to GET_DISPLAY_TIMING (untrusted): false if the words are not kSetTimingsWords long.
[[nodiscard]] bool decode_timings(ArrayView<const uint32_t> words, FkmsTimings* out);

// Options of a mode that DisplayMode does not carry (the connector's state).
struct FkmsModeOptions {
  uint16_t video_id_code = 0;
  FkmsAspect aspect = FkmsAspect::None;
  bool limited_range = false;
  bool dvi = false;              // no infoframes, no audio
};

// The refresh rate of a mode is mode_refresh_hz() of Vc4DisplayHdmiMode.hpp (DRM's: rounded, fields for an interlaced mode).
// The SET_TIMING structure of a mode on a display; empty if a value does not fit its 16-bit field.
[[nodiscard]] Optional<FkmsTimings> timings_of_mode(uint8_t display, const DisplayMode& mode, const FkmsModeOptions& options);
// A GET_DISPLAY_TIMING answer as a mode; empty when the clock is 0 (no fixed mode) or the values are out of order.
[[nodiscard]] Optional<DisplayMode> mode_of_timings(const FkmsTimings& timings);

enum class FkmsStatus : uint8_t {
  Ok,
  MailboxFailed,     // the firmware did not answer, refused, or answered malformed
  NoDisplays,        // GET_NUM_DISPLAYS answered 0
  BadDisplay,        // no such display id or index
  BadPlane,          // plane index out of range, or a plane the interface cannot carry (format, layout, encoding, size, address)
  ClockTooHigh,      // the HDMI display's limit from GET_DISPLAY_CFG
  RefreshTooHigh,    // above 85 Hz
  BadMode,           // a value that does not fit, or values out of order
  NotStarted,
  Unsupported,       // asynchronous flips, colour matrices, gamma: not offered by the firmware (section 6)
};
const char* fkms_status_name(FkmsStatus status);

// A plane as SET_PLANE carries it; empty with the reason in `status` for what the interface cannot express. `zpos` 0 is the bottom layer (-127).
[[nodiscard]] Optional<FkmsPlane> fkms_plane_of(uint8_t display, uint8_t plane_id, const PlaneState& state, uint32_t zpos, FkmsStatus* status);

// The SMI doorbell registers (section 5).
inline constexpr uint32_t kSmiCs = 0x00, kSmiDsw0 = 0x14, kSmiDsw1 = 0x1c;
inline constexpr uint32_t kSmiCsInterrupts = 0x7u << 9;   // bits 9, 10, 11
inline constexpr uint32_t kSmiDswMagic = 0xabcd0000;

class FirmwareKms {
 public:
  // `smi`: the node's register window on BCM2835/6/7 and BCM2711; null on BCM2712 (a plain interrupt line).
  FirmwareKms(VcMailbox& mailbox, driver::IRegisterSpace* smi) : mailbox_(mailbox), smi_(smi) {}

  // Section 6 start-up steps 1 to 3, and the SMICS = 0 of section 5 step 1 (before the caller attaches the interrupt).
  [[nodiscard]] FkmsStatus start();
  bool started() const { return started_; }

  uint32_t display_count() const { return count_; }
  // The id of display index `index`; empty past the count.
  Optional<uint8_t> display_id(uint32_t index) const;
  // The index of a display id; empty if there is no such display.
  Optional<uint32_t> index_of(uint8_t display) const;
  // GET_DISPLAY_CFG: the pixel clock limit of HDMI0 (entry 0) and HDMI1 (entry 1) in Hz; 0 means none, and other displays have none.
  uint32_t max_pixel_clock_hz(uint8_t display) const;

  // Section 5 (the fast routine). False if the interrupt was not the firmware's (no SMICS interrupt bit). Otherwise bit n of `*displays` is set for
  // every display index n that had a vblank (and whose flips completed).
  bool handle_interrupt(uint32_t* displays);
  uint32_t vblank_count(uint32_t index) const { return index < kFkmsMaxDisplays ? __atomic_load_n(&vblanks_[index], __ATOMIC_ACQUIRE) : 0; }

  // Mode setting step 1: the display's fixed mode, or empty when the firmware has none (then read the EDID).
  [[nodiscard]] FkmsStatus fixed_mode(uint8_t display, Optional<DisplayMode>* mode);
  // One 128-byte EDID block.
  [[nodiscard]] FkmsStatus read_edid_block(uint8_t display, uint32_t block, ByteView out);
  // The mode check (mode_valid): the HDMI clock limits and the refresh limit.
  [[nodiscard]] FkmsStatus check_mode(uint8_t display, const DisplayMode& mode) const;
  // Mode setting step 2: SET_TIMING, then SET_DISPLAY_POWER(1).
  [[nodiscard]] FkmsStatus enable(uint8_t display, const DisplayMode& mode, const FkmsModeOptions& options);
  // SET_DISPLAY_POWER(0), then every plane blanked. Runs to the end; returns the first failure.
  FkmsStatus disable(uint8_t display);
  // One SET_PLANE: `state` null disables the plane.
  [[nodiscard]] FkmsStatus set_plane(uint8_t display, uint8_t plane_id, const PlaneState* state, uint32_t zpos);
  // Asynchronous (tearing) flips are refused by the interface (section 6).
  [[nodiscard]] FkmsStatus async_flip() const { return FkmsStatus::Unsupported; }

 private:
  [[nodiscard]] bool blank(uint32_t index, bool on);
  [[nodiscard]] bool power(uint8_t display, bool on);

  VcMailbox& mailbox_;
  driver::IRegisterSpace* smi_;
  uint32_t count_ = 0;
  uint8_t ids_[kFkmsMaxDisplays] = {};
  uint32_t max_clock_hz_[2] = {};
  uint32_t vblanks_[kFkmsMaxDisplays] = {};
  bool started_ = false;
};

}  // namespace hardware::vc4_display
