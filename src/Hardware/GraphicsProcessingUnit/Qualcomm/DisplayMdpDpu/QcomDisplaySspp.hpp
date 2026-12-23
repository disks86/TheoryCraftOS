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

// The source pipes (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.6, 5.6.1, 5.6.2, 5.6.3, 15.2) in both register layouts (DPU < 13, and the
// split common / REC0 / REC1 layout of DPU 13): format and
// unpack pattern, SRC_OP_MODE, FETCH_CONFIG, UBWC_STATIC_CTRL and the UBWC error clear; source and destination rectangles, plane
// addresses and strides for a solo pipe and for each rectangle of a multirect pipe; MULTIRECT_OPMODE and the rules that decide when
// two planes may share one pipe; the software pixel extension with zero extension; and QoS (CREQ LUT by fill level, DANGER/SAFE
// LUTs, QOS_CTRL) and CDP_CNTL.
//
// One Sspp object per pipe; the plane code that owns the pipe serializes its calls (SRC_OP_MODE, the strides of a multirect pipe and
// MULTIRECT_OPMODE are read-modify-written, section 6).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScaler.hpp"

namespace hardware::qcom_display {

namespace sspp_reg {
inline constexpr uint32_t kSrcSize = 0x000, kSrcXy = 0x008, kOutSize = 0x00c, kOutXy = 0x010, kSrc0Addr = 0x014, kYstride0 = 0x024,
                          kYstride1 = 0x028, kSrcFormat = 0x030, kUnpackPattern = 0x034, kOpMode = 0x038, kConstantColor = 0x03c,
                          kUbwcStaticCtrl = 0x044, kFetchConfig = 0x048, kDangerLut = 0x060, kSafeLut = 0x064, kCreqLut = 0x068,
                          kQosCtrl = 0x06c, kCreqLut0 = 0x074, kCreqLut1 = 0x078, kPixExtC0 = 0x100, kPixExtC1C2 = 0x110,
                          kPixExtC3 = 0x120, kCdpCntl = 0x134, kUbwcErrorStatus = 0x138, kCdpCntlRec1 = 0x13c;
inline constexpr uint32_t kOutSizeRec1 = 0x160, kOutXyRec1 = 0x164, kSrcXyRec1 = 0x168, kSrcSizeRec1 = 0x16c, kMultirectOpMode = 0x170,
                          kSrcFormatRec1 = 0x174, kUnpackPatternRec1 = 0x178, kOpModeRec1 = 0x17c, kConstantColorRec1 = 0x180,
                          kUbwcStaticCtrlRec1 = 0x1c0, kUbwcErrorStatusRec1 = 0x1c8;
inline constexpr uint32_t kPixExtLr = 0x0, kPixExtTb = 0x4, kPixExtReqPixels = 0x8;
// SRC_OP_MODE bits that are read-modify-written (5.6).
inline constexpr uint32_t kOpBwcEnable = 1u << 0, kOpFlipLr = 1u << 13, kOpFlipUd = 1u << 14, kOpPeOverride = 1u << 31;
inline constexpr uint32_t kOpModeManaged = kOpBwcEnable | kOpFlipLr | kOpFlipUd | kOpPeOverride;
inline constexpr uint32_t kUbwcErrorClear = 1u << 31;
inline constexpr uint32_t kMultirectRect0 = 1u << 0, kMultirectRect1 = 1u << 1, kMultirectTimeMux = 1u << 2;
inline constexpr uint32_t kQosDangerSafeEnable = 1u << 0;
// DPU 13 (5.6.2): the rectangle blocks and the common QoS registers.
inline constexpr uint32_t kV13Rec0 = 0x1000, kV13Rec1 = 0x3000;
inline constexpr uint32_t kV13DangerLut = 0x2c, kV13SafeLut = 0x30, kV13CreqLut0 = 0x34, kV13CreqLut1 = 0x38;
inline constexpr uint32_t kCdpEnable = 1u << 0, kCdpUbwcMeta = 1u << 1, kCdpTileAmortize = 1u << 2, kCdpPreloadAhead64 = 1u << 3;
}  // namespace sspp_reg

// Which part of a pipe is programmed.
enum class SsppRectIndex : uint8_t { Solo, Rect0, Rect1 };
enum class MultirectMode : uint8_t { None, Parallel, TimeMultiplexed };

struct SsppRect {
  uint32_t src_x, src_y, src_w, src_h;
  uint32_t dst_x, dst_y, dst_w, dst_h;
};

// The UBWC parameters of the SoC (from the MDSS UbwcConfig).
struct SsppUbwc {
  uint32_t version;            // ubwc::k...
  uint32_t swizzle;            // ubwc_swizzle()
  uint32_t highest_bank_bit;
};

struct SsppFormatSetup {
  const PixelFormat* format;
  bool flip_lr = false, flip_ud = false, rotate90 = false;
  bool solid_fill = false;     // SRC_FORMAT bit 22 with SRC_CONSTANT_COLOR
  uint32_t constant_color = 0;
};

// A plane that might share a pipe (5.6.1).
struct MultirectCandidate {
  const PixelFormat* format;
  SsppRect rect;
  bool rotate90;
};
// The rules of 5.6.1 for two planes on `pipe`: Parallel, TimeMultiplexed, or None (separate pipes).
MultirectMode choose_multirect(const Catalog& catalog, const SsppConfig& pipe, const MultirectCandidate& a, const MultirectCandidate& b);

// 15.2: the computed CREQ fill level (Linux rule). `parallel_multirect`: the pipe fetches two rectangles in parallel.
uint32_t creq_fill_level(const PixelFormat& format, uint32_t src_width, bool parallel_multirect, uint32_t pixel_ram_size);
// 15.2: the downstream fill level. `widest_src_width` is the widest source over every rectangle that shares the pipe; `flip_lr` a
// horizontally flipped fetch (it costs a line only for linear formats).
uint32_t downstream_fill_level(const PixelFormat& format, uint32_t widest_src_width, bool flip_lr, bool parallel_multirect, uint32_t pixel_ram_size);
// Which fill-level rule picks the CREQ LUT entry (the resource manager chooses; Linux is the default).
enum class FillLevelRule : uint8_t { Linux, Downstream };
struct SsppQosRequest {
  const PixelFormat* format = nullptr;
  uint32_t src_width = 0;
  uint32_t widest_src_width = 0;   // Downstream: the widest rectangle sharing the pipe (0 = src_width)
  bool real_time = true;
  bool parallel_multirect = false;
  bool flip_lr = false;
  FillLevelRule rule = FillLevelRule::Linux;
};
// The usage class of a pipe's fetch: non-real-time, macrotile (UBWC or tiled), or linear.
QosUsage qos_usage(const PixelFormat& format, bool real_time);
// The first entry whose fill level is >= `level` (fill level 0 matches anything); 0 when the table has none.
uint64_t select_creq_lut(ArrayView<const QosLutEntry> table, uint32_t level);

class Sspp {
 public:
  Sspp(driver::IRegisterSpace& mdp, const Catalog& catalog, const SsppConfig& pipe) : mdp_(mdp), catalog_(catalog), pipe_(pipe) {}

  SsppId id() const { return pipe_.id; }
  const SsppConfig& config() const { return pipe_; }

  // SRC_FORMAT, UNPACK_PATTERN, SRC_OP_MODE (bits 0, 13, 14, 31; PE_OVERRIDE always set), SRC_CONSTANT_COLOR for a solid fill; for UBWC
  // formats FETCH_CONFIG (not on DPU 13, whose layout has none) and UBWC_STATIC_CTRL; then UBWC_ERROR_STATUS cleared. Rect 1 uses the
  // REC1 copies (and on DPU >= 8 its own UBWC registers); on DPU 13 solo and rect 0 use REC0, rect 1 REC1. Unsupported for rect 1 of a
  // pipe without multirect.
  [[nodiscard]] BlockError set_format(SsppRectIndex rect, const SsppFormatSetup& setup, const SsppUbwc& ubwc);
  // SRC_SIZE, SRC_XY, OUT_SIZE, OUT_XY (or the REC1 copies). A source or destination larger than 0xffff or empty is BadArgument;
  // so is scaling on a pipe without a scaler.
  [[nodiscard]] BlockError set_rect(SsppRectIndex rect, const SsppRect& r);
  // Plane addresses and strides (5.6.1): solo SRC0..3 and both strides; rect 0 SRC0/SRC2 and the low stride halves; rect 1 SRC1/SRC3
  // and the high halves. DPU 13: each rectangle's own ADDR0..3, YSTRIDE0 = pitch0 | pitch2 << 16, YSTRIDE1 = pitch1 | pitch3 << 16.
  [[nodiscard]] BlockError set_addresses(SsppRectIndex rect, const SurfaceLayout& layout);
  // MULTIRECT_OPMODE: Solo writes 0; a rectangle ORs its in-use bit in and sets or clears the time-multiplex bit.
  [[nodiscard]] BlockError set_multirect(SsppRectIndex rect, MultirectMode mode);
  // The software pixel extension with zero extension (5.6.3): LR = TB = 0 for C0, C1C2 and C3; REQ_PIXELS the source size, divided by
  // the chroma subsampling for C1C2. DPU 13: LR and TB of C0 and of the C1/C2 "ODX" pair in REC0 (no REQ_PIXELS, no C3).
  [[nodiscard]] BlockError set_zero_pixel_extension(const PixelFormat& format, uint32_t src_w, uint32_t src_h);
  // A computed extension (QSEED2 pipes, compute_qseed2_pixel_extension): LR, TB and REQ_PIXELS of C0, C1C2 and C3. C3's TB register gets
  // the C3 top/bottom values (the drivers write C3's LR value there; see the status file). Unsupported on DPU 13 (no QSEED2 pipes).
  [[nodiscard]] BlockError set_pixel_extension(const PixelExtension& extension);
  // QoS (15.2): CREQ LUT (64-bit on DPU >= 4), DANGER/SAFE LUT, QOS_CTRL (danger/safe for real-time non-cursor pipes); CDP_CNTL when the
  // pipe has CDP. DPU 13 writes the common QoS block (DANGER, SAFE, CREQ_LUT_0/1, QOS_CTRL) and the rectangle's CDP_CNTL.
  [[nodiscard]] BlockError set_qos(SsppRectIndex rect, const SsppQosRequest& request);
  // The Linux fill-level rule.
  [[nodiscard]] BlockError set_qos(SsppRectIndex rect, const PixelFormat& format, uint32_t src_width, bool real_time, bool parallel_multirect);

 private:
  // The absolute offsets of one rectangle's registers, and of the registers the pipe has once, in this DPU's layout.
  struct RectRegisters {
    uint32_t format, unpack, op_mode, constant_color, src_size, src_xy, out_size, out_xy, ubwc_static, ubwc_error, cdp;
    uint32_t address, ystride0, ystride1;
  };
  struct CommonRegisters {
    uint32_t multirect, qos_ctrl, danger, safe, creq0, creq1;
  };
  RectRegisters rect_registers(SsppRectIndex rect) const;
  CommonRegisters common_registers() const;
  [[nodiscard]] BlockError check_rect(SsppRectIndex rect) const;
  uint32_t reg(uint32_t offset) const { return pipe_.base + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const SsppConfig& pipe_;
};

}  // namespace hardware::qcom_display
