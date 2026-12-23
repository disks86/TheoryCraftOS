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
// The DCN hubbed plane fetcher (HUBP, docs/Hardware/AMD/DisplayCore.md sections 5.2, 9.1 to 9.4 and 12.4): surface format and channel
// crossbar, tiling per generation, DCC, pitch, rotation and mirror, viewport, VMID and the DCN 1.0 per-HUBP VM copy, surface addresses
// and flips, the flip interrupt, blanking (7.2 step 8.4), underflow, MALL use, and the cursor with its DPP mirror. No per-pipe state is
// kept; each pipe must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// The scan-out formats of 5.2. The ABGR orders share the ARGB code with the crossbar swapped.
enum class AmdDisplaySurfaceFormat : uint8_t {
  Argb1555, Rgb565, Argb8888, Abgr8888, Rgba8888, Argb2101010, Abgr2101010, Abgr2101010XrBias, Aycrcb8888, Argb16161616Float,
  Abgr16161616Float, Argb16161616, Abgr16161616, Nv21, Nv12, P010CrCb, P010, Rgb111110Fixed, Bgr101111Fixed, Acrycb2101010, Rgbe,
  RgbeAlpha, Rgb111110Float, Bgr101111Float, Count,
};
struct AmdDisplayFormatInfo {
  uint8_t code;           // SURFACE_PIXEL_FORMAT / CNVC_SURFACE_PIXEL_FORMAT
  bool abgr;              // crossbar CB_B = 3, CR_R = 2 (else 2 / 3)
  bool video;             // a two-plane 4:2:0 format (luma and chroma addresses, pitches and viewports)
  bool alpha_plane;       // ALPHA_PLANE_EN (RGBE with a separate alpha plane)
  bool floating;          // FP16 surfaces: DPP OUTPUT_FP
  uint8_t bytes_per_pixel;  // of the (luma) plane
};
[[nodiscard]] AmdDisplayFormatInfo amd_display_format_info(AmdDisplaySurfaceFormat format);

// 9.3 tiling. Every value is the GFX block's (swizzle mode number; log2 counts).
struct AmdDisplayTiling {
  uint32_t sw_mode = 0;                 // 0: linear
  bool meta_linear = false, rb_aligned = false, pipe_aligned = false;
  uint32_t num_pipes = 0, num_banks = 0, pipe_interleave = 0, num_se = 0, num_rb_per_se = 0, max_compressed_frags = 0, num_pkrs = 0;
};
// 9.3 DCC and 5.2 independent blocks.
struct AmdDisplayDcc {
  bool enable = false;
  bool independent_64b = false;   // DCN 1/2: PRIMARY_SURFACE_DCC_IND_64B_BLK
  uint32_t ind_blk = 0, ind_blk_c = 0;   // DCN 3+: 0 unconstrained, 1 64 B, 2 128 B, 3 64 B without 128 B compressed lines
  // How the GFX block compressed the surface (9.3's scan-out rules on DCN 1/2): independent 128-byte blocks and the largest compressed
  // block in bytes (64, 128 or 256), and the surface size (0: the viewport's).
  bool independent_128b = false;
  uint32_t max_compressed_block = 64;
  uint32_t surface_width = 0, surface_height = 0;
};
struct AmdDisplayRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
// One plane's surface (12.4 step 3 and 4).
struct AmdDisplaySurface {
  AmdDisplaySurfaceFormat format = AmdDisplaySurfaceFormat::Argb8888;
  uint32_t rotation = 0;          // 0..3 = 0, 90, 180, 270 degrees
  bool h_mirror = false;
  uint32_t pitch = 0, meta_pitch = 0;       // pixels (written - 1); meta_pitch 0: no meta surface
  uint32_t pitch_c = 0, meta_pitch_c = 0;   // chroma, video formats
  AmdDisplayRect viewport, viewport_c;
  AmdDisplayTiling tiling;
  AmdDisplayDcc dcc;
  uint32_t vmid = 0;              // DCN 2+ (HUBP_VMID_SETTINGS_0.VMID)
};
// The addresses of one flip (GPU addresses, 256-byte aligned). Zero chroma/meta addresses are written as zero.
struct AmdDisplayPlaneAddress {
  uint64_t luma = 0, chroma = 0, meta = 0, meta_c = 0;
};
// The DCN 1.0 per-HUBP VM copy (9.1). Every value is a 4 KiB page number (address >> 12), copied from the MMHUB's own registers.
struct AmdDisplayHubpVm {
  uint64_t aperture_default = 0, aperture_low = 0, aperture_high = 0;
  bool aperture_default_system = true;
  uint64_t context0_base = 0, context0_start = 0, context0_end = 0, context0_fault_default = 0;
  bool context0_fault_system = false;
};

// The cursor (5.2, 9.2).
enum class AmdDisplayCursorMode : uint8_t {
  Monochrome = 0, Colour1BitAnd = 1, PremultipliedAlpha = 2, UnpremultipliedAlpha = 3, Fp64Premultiplied = 4, Fp64Unpremultiplied = 5,
};
struct AmdDisplayCursor {
  AmdDisplayCursorMode mode = AmdDisplayCursorMode::PremultipliedAlpha;
  uint32_t width = 0, height = 0;     // 1..256
  uint32_t pitch = 64;                // 64, 128 or 256 pixels
  uint64_t address = 0;               // 256-byte aligned
  bool magnify = false;               // CURSOR_2X_MAGNIFY
  uint32_t colour0 = 0, colour1 = 0xFFFFFF;   // monochrome colours (DPP CURSOR0_COLOR0/1, 24-bit RGB)
};
// CURSOR_LINES_PER_CHUNK for a cursor (16 lines: 4, 8: 3, 4: 2, 2: 1).
[[nodiscard]] uint32_t amd_display_cursor_lines_per_chunk(const AmdDisplayCursor& cursor);
// 9.4: a cursor bigger than 16 KiB is cached in MALL.
[[nodiscard]] bool amd_display_cursor_uses_mall(const AmdDisplayCursor& cursor);
// 9.4 MALL use of one pipe.
enum class AmdDisplayMallUse : uint8_t { None = 0, SubViewport = 1, StaticScreen = 2 };

// 9.3 / section 16: whether a DCC surface can be scanned out as it is (otherwise the GFX block makes a displayable copy). Every DCN:
// 32 bits per pixel only. DCN 1.x and DCN 2.1 (GFX9 parts): independent 64-byte blocks and a 64-byte largest compressed block. DCN 2.0,
// 2.0.1 and DCN 3.0 and later (GFX10 and later): the same above 2560 pixels in either direction (independent 64-byte blocks: IND_64B_BLK
// on DCN 2, IND_BLK 1 or 3 from DCN 3); Navi 1x (DCN 2.0, 2.0.1) never with independent 128-byte blocks. NotSupported when the rules
// refuse it, Ok without DCC.
[[nodiscard]] AmdDisplayStatus amd_display_dcc_displayable(AmdDisplayVersion version, const AmdDisplaySurface& surface);

class AmdDisplayHubp {
 public:
  AmdDisplayHubp(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version), group_(amd_dcn_group(version)) {}

  // 12.4 step 1 (the HUBP's part): HUBP_CLOCK_ENABLE.
  [[nodiscard]] AmdDisplayStatus set_clock(uint32_t pipe, bool on);
  // 12.4 steps 2 to 4: VTG_SEL, format and crossbar, tiling, DCC, pitch, rotation and mirror, viewport, VMID. BadArgument for a value
  // outside its field, a zero pitch or viewport, or a rotation above 3; NotSupported for a DCC setting the generation does not have.
  [[nodiscard]] AmdDisplayStatus program(uint32_t pipe, uint32_t otg, const AmdDisplaySurface& surface);
  // 9.3 alone (also used by program()).
  [[nodiscard]] AmdDisplayStatus set_tiling(uint32_t pipe, const AmdDisplayTiling& tiling);
  // 9.1 DCN 1.0: the per-HUBP system aperture and context 0, then L1 TLB on with SYSTEM_ACCESS_MODE 3. NotSupported on other versions.
  [[nodiscard]] AmdDisplayStatus set_vm_dcn1(uint32_t pipe, const AmdDisplayHubpVm& vm);
  // 12.4 step 5: flip type, then the meta, chroma and luma addresses with the low luma address last (it latches the flip). `right`, when
  // given, is the stereo right eye (DCSURF_SECONDARY_*), written before the primary. BadArgument for an address that is not 256-byte
  // aligned or does not fit.
  [[nodiscard]] AmdDisplayStatus flip(uint32_t pipe, const AmdDisplayPlaneAddress& address, bool immediate,
                                      const AmdDisplayPlaneAddress* right = nullptr);
  [[nodiscard]] AmdDisplayStatus flip_pending(uint32_t pipe, bool* pending);
  // The address the hardware is reading (DCSURF_SURFACE_EARLIEST_INUSE).
  [[nodiscard]] AmdDisplayStatus earliest_in_use(uint32_t pipe, uint64_t* address);
  [[nodiscard]] AmdDisplayStatus set_flip_interrupt(uint32_t pipe, bool enable);
  [[nodiscard]] AmdDisplayStatus acknowledge_flip(uint32_t pipe);

  // 7.2 step 8.4 blanking: DCN 1.0 BLANK_EN = 1 and TTU_DISABLE = 1, then (if DCHUBP_CNTL reads non-zero) wait NO_OUTSTANDING_REQ
  // (1 us x 200); DCN 2+ wait first (1 us x 100000, if non-zero), then BLANK_EN = 1 with TTU_DISABLE = 0.
  [[nodiscard]] AmdDisplayStatus blank(uint32_t pipe);
  // 12.4 step 6.
  [[nodiscard]] AmdDisplayStatus unblank(uint32_t pipe);
  [[nodiscard]] AmdDisplayStatus blanked(uint32_t pipe, bool* in_blank);
  [[nodiscard]] AmdDisplayStatus underflow(uint32_t pipe, bool* occurred);
  [[nodiscard]] AmdDisplayStatus clear_underflow(uint32_t pipe);

  // 9.4 (DCN 3.2+): USE_MALL_SEL and USE_MALL_FOR_CURSOR; SubViewport also sets FORCE_ONE_ROW_FOR_FRAME and CURSOR_REQ_MODE and never
  // caches the cursor. NotSupported before DCN 3.2.
  [[nodiscard]] AmdDisplayStatus set_mall(uint32_t pipe, AmdDisplayMallUse use, bool cursor_in_mall);

  // 5.2 cursor attributes: surface address, size, mode, pitch, lines per chunk, CURSOR_SETTINGS and the DPP mirror (mode and colours).
  // The enable bits are left as they are. BadArgument for a size outside 1..256, a size wider than the pitch, an unknown pitch or an
  // unaligned address; NotSupported for the FP64 modes before DCN 2.
  [[nodiscard]] AmdDisplayStatus set_cursor(uint32_t pipe, uint32_t dpp, const AmdDisplayCursor& cursor);
  // Position and hot spot in the pipe's coordinates (register values; translating a stream position for viewport, rotation and
  // negative coordinates is the caller's), and the enable in the HUBP and the DPP.
  [[nodiscard]] AmdDisplayStatus set_cursor_position(uint32_t pipe, uint32_t dpp, uint32_t x, uint32_t y, uint32_t hot_x, uint32_t hot_y,
                                                     uint32_t dst_x_offset, bool enable);

 private:
  static constexpr uint32_t kTilingAddrFields = 7;
  struct TilingPlan {
    AmdFieldValue addr[kTilingAddrFields];
    AmdFieldValue tiling[4];
    uint32_t addr_count = 0, tiling_count = 0;
  };
  // 9.3 validation (no write): the fields this generation takes, or NotSupported / BadArgument / MissingRegister.
  [[nodiscard]] AmdDisplayStatus plan_tiling(const AmdDisplayTiling& tiling, TilingPlan* plan) const;
  [[nodiscard]] AmdDisplayStatus write_tiling(uint32_t pipe, const TilingPlan& plan);
  [[nodiscard]] AmdDisplayStatus write_address(AmdDisplayReg low, AmdDisplayReg high, uint32_t pipe, uint64_t address);
  [[nodiscard]] AmdDisplayStatus write_pages(AmdDisplayReg msb, AmdDisplayField msb_field, AmdDisplayReg lsb, uint32_t pipe, uint64_t page,
                                             const AmdFieldValue* extra);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  AmdDcnGroup group_;
};

}  // namespace hardware::amd_display
