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

// HVS planes (docs/Hardware/Broadcom/Vc4Display.md sections 9, 10.1 to 10.4 and 15; Vc4Display.Downstream.md section 4): from a plane's state (format,
// layout, source and destination rectangles, alpha, reflection, colour encoding) to a plan (clipping, TV margins, the scaling mode of every channel and axis,
// source offsets and pitch words, LBM and UPM sizes) and from a plan to the display-list words of one plane entry for GEN4, GEN5 and GEN6. Also the GEN4
// load check and the BCM2711 core-clock requirement (section 15). Pure functions: nothing here touches a register or an allocator.
//
// Two rule sets: Mainline is the Linux driver the main document describes; Downstream adds the Raspberry Pi kernel's corrections (fractional-start PPF,
// chroma siting and the half-pixel phase, source span, vertical decimation, the TPZ up-scale words, the GEN6 P030 offset and YVU pointer swap, the
// nearest-neighbour filter). The display device uses Downstream; Mainline is kept so that the two readings stay testable side by side.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// --- P1 formats

struct FormatInfo {
  table::Format format;
  table::HvsFormat hvs;
  uint8_t order;        // the CTL0 ORDER / ORDERRGBA code for the generation asked for
  uint8_t planes;       // 1 (RGB), 2 (semi-planar) or 3 (planar)
  uint8_t hsub, vsub;   // chroma subsampling (1 or 2)
  uint8_t cpp[3];       // bytes per pixel of each plane; 0 for P030, whose pixels are packed three to 32 bits (DRM gives it no cpp)
  bool has_alpha;       // per-pixel alpha
  bool yuv;
};
// Empty if the format is unknown or the generation's HVS cannot fetch it (GEN4: P030 and the 10-bit RGB formats, Vc4Display.Tables.md; GEN4 and GEN5:
// the 16-bit-container YUV formats P010/P012/P016/S010/S012/S016, Vc4Display.Downstream.md section 1).
[[nodiscard]] Optional<FormatInfo> format_info(table::Format format, Generation generation);
inline bool is_yuv444(table::Format format) { return format == table::Format::Yuv444 || format == table::Format::Yvu444; }

// --- Plane state

enum class Layout : uint8_t { Linear, TFormat, Sand64, Sand128, Sand256, Uif };
enum class BlendMode : uint8_t { None, Premultiplied, Coverage };
enum class ColorEncoding : uint8_t { Bt601, Bt709, Bt2020 };
enum class ColorRange : uint8_t { Limited, Full };
enum class ScalingFilter : uint8_t { Default, Nearest };
enum class PlaneRules : uint8_t { Mainline, Downstream };

inline constexpr uint16_t kOpaque = 0xffff;
inline constexpr uint32_t kMaxFbPlanes = 3;

struct PlaneState {
  table::Format format = table::Format::Xrgb8888;
  Layout layout = Layout::Linear;
  uint32_t sand_height = 0;              // the SAND modifier's parameter: column height in lines
  uint32_t fb_width = 0, fb_height = 0;  // pixels
  uint64_t address[kMaxFbPlanes] = {};   // bus address (as the HVS sees it) of each framebuffer plane's first byte
  uint32_t pitch[kMaxFbPlanes] = {};     // bytes per line of each plane
  uint32_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;   // 16.16 source rectangle, in luma pixels
  int32_t crtc_x = 0, crtc_y = 0;        // destination, may lie partly off screen
  uint32_t crtc_w = 0, crtc_h = 0;
  uint16_t alpha = kOpaque;              // plane alpha
  BlendMode blend = BlendMode::Premultiplied;
  bool reflect_x = false, reflect_y = false;
  ColorEncoding encoding = ColorEncoding::Bt601;
  ColorRange range = ColorRange::Limited;
  uint32_t chroma_siting_h = 0, chroma_siting_v = 0x8000;   // 16.16 luma pixels (Downstream only)
  ScalingFilter filter = ScalingFilter::Default;            // Nearest: Downstream only
};

// The CRTC the plane is shown on.
struct CrtcGeometry {
  uint32_t hdisplay = 0, vdisplay = 0;
  uint32_t margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;   // TV margins of the connector (10.4)
};

enum class PlaneError : uint8_t {
  Ok,
  BadFormat,          // unknown, or not fetchable by this generation
  BadLayout,          // the layout is not supported for this format on this generation (T-format: 16/32-bit RGB on GEN4/GEN5; SAND: NV12/NV21/P030)
  BadSandHeight,      // SAND column height 0 or above the 16-bit SCALER_TILE_HEIGHT field
  BadFramebuffer,     // framebuffer above the generation's maximum, a plane without a pitch, or a source outside the framebuffer
  BadPitch,           // a pitch word does not fit its field
  BadMargins,         // the TV margins leave no picture, or squeeze the plane to nothing
  SourceTooSmall,     // smaller than one chroma sample (Downstream)
  ScaleTooLarge,      // a TPZ ratio above the SCALE field
  BadPosition,        // a start, size or address does not fit its field
  BadCrtc,            // the CRTC has no size
};
const char* plane_error_name(PlaneError error);

// --- P2 scaling

// Per channel and axis (10.4): NONE when dst == src >> 16, PPF when 3 dst >= 2 (src >> 16), else TPZ. src is 16.16, dst integer.
Filter scaling_mode(uint32_t src, uint32_t dst);
// The CTL0 SCL code of one channel (H, V). NONE on both axes has no code in the document: 0 is written then, with UNITY set (status file).
uint32_t scl_code(Filter h, Filter v);

// --- P3 scaling words

// The PPF word of one channel and axis. `xy` is the 16.16 luma source start on that axis, `src` the channel's 16.16 source size, `dst` the destination
// size; `chroma` is channel 1. Mainline: 10.4; Downstream: Vc4Display.Downstream.md section 4 with `siting` (16.16 luma pixels) on a subsampled axis
// (`subsampled`) and NOINTERP for the nearest-neighbour filter.
uint32_t ppf_word(PlaneRules rules, uint32_t src, uint32_t dst, uint32_t xy, bool chroma, bool subsampled, uint32_t siting, bool nearest);
// The two TPZ words: SCALE and IPHASE 0, then RECIP. Empty when the ratio is above the SCALE field. Downstream writes 0x10001 / 0xffff for an up-scale.
struct TpzWords {
  uint32_t scale_word;
  uint32_t recip_word;
};
[[nodiscard]] Optional<TpzWords> tpz_words(PlaneRules rules, uint32_t src, uint32_t dst);

// --- The plan of one plane

struct PlanePlan {
  bool visible = false;           // false: fully clipped or empty, no words, no LBM, no UPM (10.4 "empty planes")
  FormatInfo format{};
  PlaneRules rules = PlaneRules::Downstream;
  Layout layout = Layout::Linear;
  // After clipping and TV margins.
  uint32_t crtc_x = 0, crtc_y = 0, crtc_w = 0, crtc_h = 0;
  uint32_t src_x = 0, src_y = 0, src_w[2] = {}, src_h[2] = {};   // 16.16; channel 1 is the chroma size (luma / subsampling)
  // Fetched size in pixels (edge adjustment or source span; with vertical decimation the height is divided), and POS2's width (doubled for YUV444).
  uint32_t width = 0, height = 0, pos2_width = 0;
  Filter x[2] = {Filter::None, Filter::None}, y[2] = {Filter::None, Filter::None};
  bool unity = false;
  uint32_t vds = 1;                                // vertical decimation (Downstream)
  uint64_t pointer[kMaxFbPlanes] = {};              // bus address of the first fetched byte of each plane
  uint32_t source_offset = 0;                      // pointer[0] - the framebuffer's plane 0 address (kept by an asynchronous flip)
  uint32_t pitch_word[kMaxFbPlanes] = {};           // GEN4/GEN5 pitch words; GEN6 PTR2 words
  uint32_t tiling = 0;                             // GEN4/GEN5 CTL0 TILING; GEN6 CTL0 ADDR_MODE
  uint32_t ppf[2][2] = {};                         // [channel][axis 0 = h, 1 = v]
  TpzWords tpz[2][2] = {};
  uint32_t lbm_size = 0;                           // LBM words (GEN4/GEN5) or units (GEN6); 0 when no channel scales vertically
  uint32_t upm_bytes[kMaxFbPlanes] = {};            // GEN6
  // Copied from the state for the entry builder.
  uint16_t alpha = kOpaque;
  BlendMode blend = BlendMode::Premultiplied;
  bool reflect_x = false, reflect_y = false;
  ColorEncoding encoding = ColorEncoding::Bt601;
  ColorRange range = ColorRange::Limited;
  bool nearest = false;
  bool fixed_kernel_needed = false;                 // GEN6 YUV444 at unity (Downstream): channel 0 runs PPF with NOINTERP, default kernel
};

[[nodiscard]] PlaneError plan_plane(const ChipInfo& chip, PlaneRules rules, const PlaneState& state, const CrtcGeometry& crtc, PlanePlan& out);

// Whether any channel scales on any axis, vertically, or with PPF.
bool plan_scales(const PlanePlan& plan);
bool plan_scales_vertically(const PlanePlan& plan);
bool plan_uses_ppf(const PlanePlan& plan);

// --- P5..P7 plane entries

// GEN4: 33 words at most (CTL0, POS0..3, 3 pointers, 3 contexts, 3 pitches, 3 CSC, LBM, 10 scaling, 4 kernel); GEN5 one more (CTL2); GEN6 32.
inline constexpr uint32_t kMaxEntryWords = 40;
inline constexpr uint32_t kContextWord = 0xc0c0c0c0;
inline constexpr uint32_t kNoWord = 0xff;

struct PlaneEntry {
  uint32_t words[kMaxEntryWords] = {};
  uint8_t count = 0;
  // Word indices inside the entry; kNoWord when absent.
  uint8_t pos0 = kNoWord, pos2 = kNoWord, ptr0 = kNoWord, lbm = kNoWord;
  uint8_t pointer[kMaxFbPlanes] = {kNoWord, kNoWord, kNoWord};   // GEN4/GEN5 PTRi; GEN6 PTR0 of plane i (PTR1 follows, PTR2 after that)
  uint8_t pointers = 0;
  uint32_t lbm_size = 0;
  uint32_t upm_bytes[kMaxFbPlanes] = {};
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(words, count); }
};

// The filter kernels in display-list memory (Hvs::default_kernel / nearest_kernel).
struct KernelWords {
  uint32_t default_kernel = 0;
  Optional<uint32_t> nearest_kernel;
};

// Builds the entry of a visible plan for the chip's generation (10.1, 10.2, 10.3). The LBM word is 0 and the GEN6 UPM fields are empty until
// fill_lbm / fill_upm. False only for an invisible plan.
[[nodiscard]] bool build_entry(const ChipInfo& chip, const KernelWords& kernels, const PlanePlan& plan, PlaneEntry& out);
// The LBM start into the LBM word (GEN6: in LBM units; GEN4/GEN5: in words). False if the entry has none.
[[nodiscard]] bool fill_lbm(PlaneEntry& entry, uint32_t start);
// GEN6: UPM_BASE (256-byte units), UPM_HANDLE (handle - 1) and BUFF_SIZE into PTR0 of framebuffer plane `index`. False if out of range.
[[nodiscard]] bool fill_upm(PlaneEntry& entry, uint32_t index, uint32_t base_units, uint32_t handle, uint32_t buffer_size_code);

// --- P10 load and core clock (section 15)

struct PlaneLoad {
  uint64_t membus = 0;   // bytes per second
  uint64_t hvs = 0;      // HVS cycles per second
};
PlaneLoad plane_load(const PlanePlan& plan, uint32_t vrefresh);
inline constexpr uint64_t kMaxMembusLoad = 0x60000000;      // 1.5 GiB/s
inline constexpr uint64_t kMaxHvsLoad = 240'000'000;
// GEN4 only: the summed load of every plane on every CRTC within the limits.
inline bool load_acceptable(const PlaneLoad& total) { return total.membus <= kMaxMembusLoad && total.hvs <= kMaxHvsLoad; }

// The load of one FIFO in Hz: HDMI0 max(clock * hdisplay / htotal + 8000, clock * 9 / 10) * 1000, any other output clock * 1000; 0 when off.
uint64_t fifo_load_hz(bool hdmi0, uint32_t clock_khz, uint32_t hdisplay, uint32_t htotal);
// BCM2711: max(the largest FIFO load, the summed planes' hvs load * 40 / 100 with more than one FIFO in use, else * 60 / 100).
uint64_t required_core_clock(ArrayView<const uint64_t> fifo_loads, uint64_t planes_hvs_load);
// The minimum HVS clock rate during a commit (clamp(max(old, new), 500 MHz, firmware maximum)) and after it (min(firmware maximum, new)).
inline constexpr uint64_t kCommitMinimumCoreClock = 500'000'000;
uint64_t commit_core_clock(uint64_t old_required, uint64_t new_required, uint64_t firmware_max);
uint64_t settled_core_clock(uint64_t new_required, uint64_t firmware_max);

}  // namespace hardware::vc4_display
