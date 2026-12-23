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

// Writeback and the chroma down-sampler (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.13, 10.3, 12.8):
//
// - WB: the destination format (the SRC_FORMAT layout with the writeback meanings of bits 8 and 14, and the downstream bits 21 and 31),
//   pack pattern, strides, output size and the XY region of interest, plane addresses, the non-real-time QoS LUTs, CDP, the PINGPONG
//   or CWB source (WB_MUX), crop, the secure-buffer bit, UBWC output, the DPU >= 9 clock force.
// - CDM: the RGB-to-YUV 10-bit CSC, the horizontal / vertical down-sampler with its coefficient sets, the HDMI/DP packer and the
//   DPU >= 5 source mux, for YUV output on DisplayPort and for YUV writeback.
//
// The WB registers that neither reference driver writes (DITHER_BITDEPTH, MATRIX_ROW0..3, the two downscaler registers, N16_INIT_PHASE,
// the WB CSC) are left at reset: their field layouts are in no public source (section 19).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplaySspp.hpp"

namespace hardware::qcom_display {

namespace wb_reg {
inline constexpr uint32_t kDstFormat = 0x000, kDstOpMode = 0x004, kDstPackPattern = 0x008, kDst0Addr = 0x00c, kDstYstride0 = 0x01c,
                          kDstYstride1 = 0x020, kDstWriteConfig = 0x048, kOutSize = 0x074, kAlphaXValue = 0x078, kDangerLut = 0x084,
                          kSafeLut = 0x088, kCreqLut = 0x08c, kQosCtrl = 0x090, kCreqLut0 = 0x098, kCreqLut1 = 0x09c, kUbwcStaticCtrl = 0x144,
                          kMux = 0x150, kCropCtrl = 0x154, kCropOffset = 0x158, kClkCtrl = 0x178, kDstAddrSwStatus = 0x2b0, kCdpCntl = 0x2b4,
                          kOutImageSize = 0x2c0, kOutXy = 0x2c4;
// DST_FORMAT bits beyond the SRC_FORMAT layout.
inline constexpr uint32_t kDstC3Enable = 1u << 8, kDstAlphaX = 1u << 14, kDstRot90 = 1u << 11, kDstDx = 1u << 21, kDstNonLinear = 1u << 31;
inline constexpr uint32_t kOpUbwc = 1u << 0;
inline constexpr uint32_t kWriteConfigRgb565Ubwc = 0x8;
inline constexpr uint32_t kSecure = 1u << 0;
inline constexpr uint32_t kMuxNone = 0xf, kMuxCwbLow = 0xd, kMuxCwbHigh = 0xb, kMuxMask = 0xf;
}  // namespace wb_reg

struct WbRoi {
  uint32_t x, y, w, h;   // w == 0 or h == 0: the whole destination
};

struct WbOutput {
  const PixelFormat* format;
  uint32_t width, height;   // the destination image
  SurfaceLayout layout;     // from layout_surface()
  WbRoi roi;
  bool secure;              // a protected buffer (DST_ADDR_SW_STATUS bit 0)
};

// DST_FORMAT for a format (`pipe_alpha`: the block has the PIPE_ALPHA feature, so a format's own alpha is written).
uint32_t encode_wb_dst_format(const PixelFormat& format, bool pipe_alpha);

class Wb {
 public:
  Wb(driver::IRegisterSpace& mdp, const Catalog& catalog, const WbConfig& wb) : mdp_(mdp), catalog_(catalog), wb_(wb) {}

  uint8_t id() const { return wb_.id; }
  const WbConfig& config() const { return wb_; }

  // ALPHA_X_VALUE, DST_FORMAT, OP_MODE, PACK_PATTERN, both strides, OUT_SIZE, WRITE_CONFIG, ADDR_SW_STATUS, the four addresses; with
  // the XY-ROI feature OUT_IMAGE_SIZE, OUT_XY and OUT_SIZE; for UBWC 1.0/2.0 UBWC_STATIC_CTRL. BadArgument: no format, a ROI outside
  // the image or wider than the block's line width, a ROI offset without the feature, YUV without YUV support, UBWC without UBWC
  // support or with an unknown encoder version.
  [[nodiscard]] BlockError set_output(const WbOutput& output, const SsppUbwc& ubwc);
  // The non-real-time QoS (15.2 tables, fill level 0), danger/safe enabled: DANGER, SAFE, CREQ (64-bit with QOS_8LVL), QOS_CTRL.
  // Unsupported without the QoS feature, or on DPU 13 (its common QoS block).
  [[nodiscard]] BlockError set_qos();
  // CDP_CNTL (5.6 layout) when the block has CDP; enabled when the catalog's non-real-time write CDP is on.
  [[nodiscard]] BlockError set_cdp(const PixelFormat& format);
  // WB_MUX [3:0] (read-modify-write): PINGPONG `pp & 7`, 0xd for PINGPONG_CWB_0/1, 0xb for CWB_2/3, 0xf for kNoBlock.
  void bind_pingpong(uint8_t pingpong);
  // CROP_CTRL / CROP_OFFSET (downstream).
  void set_crop(bool enable, uint32_t x, uint32_t y);
  // DPU >= 9: CLK_CTRL bit 0. Unsupported before (the TOP clock control of the WB client is used there).
  [[nodiscard]] BlockError force_clock(bool on);

 private:
  uint32_t reg(uint32_t offset) const { return wb_.base + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const WbConfig& wb_;
};

// --- CDM
namespace cdm_reg {
inline constexpr uint32_t kCsc10OpMode = 0x000, kCsc10Matrix = 0x004, kCdwn2OpMode = 0x100, kCdwn2ClampOut = 0x104, kCdwn2CositeH0 = 0x110,
                          kCdwn2OffsiteH0 = 0x11c, kCdwn2CositeV = 0x128, kCdwn2OffsiteV = 0x12c, kCdwn2OutSize = 0x130, kHdmiPackOpMode = 0x200,
                          kMux = 0x224;
inline constexpr uint32_t kCdwnEnable = 1u << 0, kCdwnEnableH = 1u << 1, kCdwnEnableV = 1u << 2, kCdwnOut8Bit = 1u << 7;
inline constexpr uint32_t kCdwnHMethodShift = 3, kCdwnVMethodShift = 5;
inline constexpr uint32_t kCsc10Enable = 1u << 0, kCsc10SourceYuv = 1u << 1, kCsc10DestinationYuv = 1u << 2;
inline constexpr uint32_t kHdmiPackEnable = 1u << 0;
inline constexpr uint32_t kClampOut10Bit = 0x3ffu << 16;
inline constexpr uint32_t kCositeH[3] = {0x00000016, 0x000001cc, 0x0100009e};
inline constexpr uint32_t kOffsiteH[3] = {0x000b0005, 0x01db01eb, 0x00e40046};
inline constexpr uint32_t kCositeV = 0x00080004, kOffsiteV = 0x00060002;
inline constexpr uint32_t kMuxNone = 0xf, kMuxCwb = 0xd;
}  // namespace cdm_reg

enum class CdwnMethod : uint8_t { Disabled = 0xff, PixelDrop = 0, Average = 1, Cosite = 2, Offsite = 3 };
enum class CdmOutput : uint8_t { Writeback, Hdmi };   // Hdmi: the HDMI/DP packer is used

struct CdmSetup {
  const PixelFormat* format;   // the YUV output format
  uint32_t width, height;      // the active size
  CdmOutput output;
  uint8_t pingpong;            // the source PINGPONG (DPU >= 5), kNoBlock for none
};

// Linux's choice of down-sampling for an output chroma sampling: none for 4:4:4, horizontal co-sited for 4:2:2 (H2V1), plus vertical
// off-site for 4:2:0. False for H1V2 (refused).
[[nodiscard]] bool cdm_methods(ChromaSampling sampling, CdwnMethod* horizontal, CdwnMethod* vertical);

class Cdm {
 public:
  Cdm(driver::IRegisterSpace& mdp, const Catalog& catalog) : mdp_(mdp), catalog_(catalog) {}

  // The CSC (RGB -> YUV 10-bit table), the down-sampler (the coefficients of the methods in use, OUT_SIZE, OP_MODE, CLAMP_OUT), the
  // source mux (DPU >= 5), CSC_10_OPMODE (enable, destination YUV) and HDMI_PACK_OP_MODE. NoSuchBlock without a CDM; BadArgument for
  // an RGB or H1V2 format or an empty or oversized output.
  [[nodiscard]] BlockError enable(const CdmSetup& setup);
  // Down-sampler with explicit methods (both Disabled: the module is off).
  [[nodiscard]] BlockError setup_cdwn(CdwnMethod horizontal, CdwnMethod vertical, bool ten_bit_output, uint32_t width, uint32_t height);
  // CSC, packer and down-sampler off; the mux released (DPU >= 5).
  [[nodiscard]] BlockError disable();
  // CDM_MUX [3:0] (DPU >= 5; read-modify-write).
  [[nodiscard]] BlockError bind_pingpong(uint8_t pingpong);

 private:
  uint32_t reg(uint32_t offset) const { return catalog_.cdm.base + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
};

}  // namespace hardware::qcom_display
