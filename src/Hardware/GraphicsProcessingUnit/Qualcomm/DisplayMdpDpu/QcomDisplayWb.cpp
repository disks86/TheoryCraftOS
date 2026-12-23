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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayWb.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace wb_gen = dpu_reg::wb;
static_assert(wb_reg::kDstFormat == wb_gen::kWbDstFormat && wb_reg::kDstOpMode == wb_gen::kWbDstOpMode &&
              wb_reg::kDstPackPattern == wb_gen::kWbDstPackPattern && wb_reg::kDst0Addr == wb_gen::kWbDst0Addr &&
              wb_reg::kDstYstride0 == wb_gen::kWbDstYstride0 && wb_reg::kDstYstride1 == wb_gen::kWbDstYstride1 &&
              wb_reg::kDstWriteConfig == wb_gen::kWbDstWriteConfig && wb_reg::kOutSize == wb_gen::kWbOutSize &&
              wb_reg::kAlphaXValue == wb_gen::kWbAlphaXValue && wb_reg::kDangerLut == wb_gen::kWbDangerLut);
static_assert(wb_reg::kSafeLut == wb_gen::kWbSafeLut && wb_reg::kQosCtrl == wb_gen::kWbQosCtrl && wb_reg::kCreqLut0 == wb_gen::kWbCreqLut0 &&
              wb_reg::kCreqLut1 == wb_gen::kWbCreqLut1 && wb_reg::kCreqLut == wb_gen::kWbDangerLut + dpu_reg::util::kQosCreqLut &&
              wb_reg::kUbwcStaticCtrl == wb_gen::kWbUbwcStaticCtrl && wb_reg::kMux == wb_gen::kWbMux && wb_reg::kCropCtrl == wb_gen::kWbCropCtrl &&
              wb_reg::kCropOffset == wb_gen::kWbCropOffset && wb_reg::kClkCtrl == wb_gen::kWbClkCtrl &&
              wb_reg::kDstAddrSwStatus == wb_gen::kWbDstAddrSwStatus && wb_reg::kCdpCntl == wb_gen::kWbCdpCntl &&
              wb_reg::kOutImageSize == wb_gen::kWbOutImageSize && wb_reg::kOutXy == wb_gen::kWbOutXy);
namespace cdm_gen = dpu_reg::cdm;
static_assert(cdm_reg::kCsc10OpMode == cdm_gen::kCdmCsc10Opmode && cdm_reg::kCsc10Matrix == cdm_gen::kCdmCsc10MatrixCoeff0 &&
              cdm_reg::kCdwn2OpMode == cdm_gen::kCdmCdwn2OpMode && cdm_reg::kCdwn2ClampOut == cdm_gen::kCdmCdwn2ClampOut &&
              cdm_reg::kCdwn2CositeH0 == cdm_gen::kCdmCdwn2CoeffCositeH0 && cdm_reg::kCdwn2OffsiteH0 == cdm_gen::kCdmCdwn2CoeffOffsiteH0 &&
              cdm_reg::kCdwn2CositeV == cdm_gen::kCdmCdwn2CoeffCositeV && cdm_reg::kCdwn2OffsiteV == cdm_gen::kCdmCdwn2CoeffOffsiteV &&
              cdm_reg::kCdwn2OutSize == cdm_gen::kCdmCdwn2OutSize && cdm_reg::kHdmiPackOpMode == cdm_gen::kCdmHdmiPackOpMode &&
              cdm_reg::kMux == cdm_gen::kCdmMux);
static_assert(cdm_reg::kCdwnEnable == cdm_gen::kCdmCdwn2OpModeEn && cdm_reg::kCdwnEnableH == cdm_gen::kCdmCdwn2OpModeEnableH &&
              cdm_reg::kCdwnEnableV == cdm_gen::kCdmCdwn2OpModeEnableV && cdm_reg::kCdwnOut8Bit == cdm_gen::kCdmCdwn2OpModeBitsOut8bit &&
              (3u << cdm_reg::kCdwnHMethodShift) == cdm_gen::kCdmCdwn2HPixelMethodMask &&
              (3u << cdm_reg::kCdwnVMethodShift) == cdm_gen::kCdmCdwn2VPixelMethodMask && cdm_reg::kCsc10Enable == cdm_gen::kCdmCsc10OpModeEn &&
              cdm_reg::kCsc10SourceYuv == cdm_gen::kCdmCsc10OpModeSrcFmtYuv && cdm_reg::kCsc10DestinationYuv == cdm_gen::kCdmCsc10OpModeDstFmtYuv &&
              cdm_reg::kHdmiPackEnable == cdm_gen::kCdmHdmiPackOpModeEn);

namespace {
// An encoder version as SsppUbwc carries it (`major << 28 | minor << 16`).
constexpr uint32_t encoder_version(uint32_t major, uint32_t minor) { return (major << 28) | (minor << 16); }

// The WB_MUX / CDM_MUX source code of a PINGPONG.
constexpr uint32_t wb_mux_code(uint8_t pp) {
  if (pp == kNoBlock) return wb_reg::kMuxNone;
  if (pp >= kPingpongCwbFirst) return pp < kPingpongCwbFirst + 2 ? wb_reg::kMuxCwbLow : wb_reg::kMuxCwbHigh;
  return pp & 7u;
}
}  // namespace

uint32_t encode_wb_dst_format(const PixelFormat& f, bool pipe_alpha) {
  uint32_t value = (f.bpc_g & 3u) | (f.bpc_b & 3u) << 2 | (f.bpc_r & 3u) << 4 | (f.bpc_a & 3u) << 6;
  if (f.bpc_a != 0 || f.alpha) {
    value |= wb_reg::kDstC3Enable;
    if (!f.alpha || !pipe_alpha) value |= wb_reg::kDstAlphaX;   // alpha from ALPHA_X_VALUE
  }
  if (f.yuv()) value |= src_format::kYuv;
  if (f.flags & kFormatUnpackAlignMsb) value |= src_format::kUnpackAlignMsb;
  if (f.flags & kFormatUnpackTight) value |= src_format::kUnpackTight;
  value |= field(uint32_t{f.unpack_count} - 1, 12, 2);
  value |= field(uint32_t{f.bytes_per_pixel} - 1, 9, 2);
  value |= field(static_cast<uint32_t>(f.fetch), 19, 2);
  value |= field(static_cast<uint32_t>(f.chroma), 23, 3);
  if (f.dx()) value |= wb_reg::kDstDx;
  if (f.mode != FetchMode::Linear) value |= wb_reg::kDstNonLinear;
  return value;
}

BlockError Wb::set_output(const WbOutput& o, const SsppUbwc& ubwc) {
  if (o.format == nullptr) [[unlikely]] return BlockError::BadArgument;
  const PixelFormat& f = *o.format;
  if (o.width == 0 || o.height == 0 || o.width > 0xffff || o.height > 0xffff) [[unlikely]] return BlockError::BadArgument;
  const bool full = o.roi.w == 0 || o.roi.h == 0;
  const uint32_t roi_x = full ? 0 : o.roi.x, roi_y = full ? 0 : o.roi.y;
  const uint32_t roi_w = full ? o.width : o.roi.w, roi_h = full ? o.height : o.roi.h;
  const bool inside = roi_x <= o.width && o.width - roi_x >= roi_w && roi_y <= o.height && o.height - roi_y >= roi_h;
  if (!inside || roi_w > wb_.max_linewidth) [[unlikely]] return BlockError::BadArgument;
  const bool xy_roi = (wb_.features & feature::kWbXyRoiOffset) != 0;
  if ((roi_x != 0 || roi_y != 0) && !xy_roi) [[unlikely]] return BlockError::BadArgument;
  if (f.yuv() && (wb_.features & feature::kWbYuvConfig) == 0) [[unlikely]] return BlockError::BadArgument;
  uint32_t op_mode = 0, write_config = 0, ubwc_static = 0;
  bool write_static = false;
  if (f.ubwc()) {
    if ((wb_.features & feature::kWbUbwc) == 0) [[unlikely]] return BlockError::BadArgument;
    if (ubwc.highest_bank_bit < 13 || ubwc.highest_bank_bit > 20) [[unlikely]] return BlockError::BadArgument;
    const uint32_t hbb = ubwc.highest_bank_bit - 13;
    op_mode = wb_reg::kOpUbwc;
    write_config = hbb << 8 | (f.id == FormatId::Rgb565 ? wb_reg::kWriteConfigRgb565Ubwc : 0u);
    if (ubwc.version == encoder_version(1, 0)) {
      ubwc_static = (ubwc.swizzle & 7u) | hbb << 4 | 1u << 8;
      write_static = true;
    } else if (ubwc.version == encoder_version(2, 0)) {
      ubwc_static = (ubwc.swizzle & 7u) | hbb << 4;
      write_static = true;
    } else if (ubwc.version < encoder_version(3, 0)) [[unlikely]] {
      return BlockError::BadArgument;   // no UBWC on this SoC, or an unknown version
    }
  }
  mdp_.write32(reg(wb_reg::kAlphaXValue), 0xff);
  mdp_.write32(reg(wb_reg::kDstFormat), encode_wb_dst_format(f, (wb_.features & feature::kWbPipeAlpha) != 0));
  mdp_.write32(reg(wb_reg::kDstOpMode), op_mode);
  mdp_.write32(reg(wb_reg::kDstPackPattern), encode_unpack_pattern(f));
  mdp_.write32(reg(wb_reg::kDstYstride0), o.layout.ystride0());
  mdp_.write32(reg(wb_reg::kDstYstride1), o.layout.ystride1());
  mdp_.write32(reg(wb_reg::kOutSize), roi_h << 16 | roi_w);
  mdp_.write32(reg(wb_reg::kDstWriteConfig), write_config);
  mdp_.write32(reg(wb_reg::kDstAddrSwStatus), o.secure ? wb_reg::kSecure : 0u);
  for (uint32_t i = 0; i < kMaxPlanes; ++i) mdp_.write32(reg(wb_reg::kDst0Addr + 4 * i), o.layout.plane_address[i]);
  if (xy_roi) {
    mdp_.write32(reg(wb_reg::kOutImageSize), o.height << 16 | o.width);
    mdp_.write32(reg(wb_reg::kOutXy), roi_y << 16 | roi_x);
    mdp_.write32(reg(wb_reg::kOutSize), roi_h << 16 | roi_w);
  }
  if (write_static) mdp_.write32(reg(wb_reg::kUbwcStaticCtrl), ubwc_static);
  return BlockError::None;
}

BlockError Wb::set_qos() {
  if ((wb_.features & feature::kWbQos) == 0 || catalog_.sspp_v13()) [[unlikely]] return BlockError::Unsupported;
  const PerfConfig& perf = *catalog_.perf;
  const uint32_t nrt = static_cast<uint32_t>(QosUsage::NonRealTime);
  const uint64_t creq = select_creq_lut(perf.qos_lut[nrt], 0);
  mdp_.write32(reg(wb_reg::kDangerLut), perf.danger_lut[nrt]);
  mdp_.write32(reg(wb_reg::kSafeLut), perf.safe_lut[nrt]);
  if ((wb_.features & feature::kWbQos8Lvl) != 0) {
    mdp_.write32(reg(wb_reg::kCreqLut0), static_cast<uint32_t>(creq));
    mdp_.write32(reg(wb_reg::kCreqLut1), static_cast<uint32_t>(creq >> 32));
  } else {
    mdp_.write32(reg(wb_reg::kCreqLut), static_cast<uint32_t>(creq));
  }
  mdp_.write32(reg(wb_reg::kQosCtrl), sspp_reg::kQosDangerSafeEnable);
  return BlockError::None;
}

BlockError Wb::set_cdp(const PixelFormat& f) {
  if ((wb_.features & feature::kWbCdp) == 0) [[unlikely]] return BlockError::Unsupported;
  uint32_t cdp = sspp_reg::kCdpPreloadAhead64;
  if (catalog_.perf->cdp_write[1]) cdp |= sspp_reg::kCdpEnable;
  if (f.ubwc()) cdp |= sspp_reg::kCdpUbwcMeta;
  if (f.mode != FetchMode::Linear) cdp |= sspp_reg::kCdpTileAmortize;
  mdp_.write32(reg(wb_reg::kCdpCntl), cdp);
  return BlockError::None;
}

void Wb::bind_pingpong(uint8_t pingpong) { mdp_.update32(reg(wb_reg::kMux), wb_reg::kMuxMask, wb_mux_code(pingpong)); }

void Wb::set_crop(bool enable, uint32_t x, uint32_t y) {
  if (enable) mdp_.write32(reg(wb_reg::kCropOffset), (y & 0xffffu) << 16 | (x & 0xffffu));
  mdp_.write32(reg(wb_reg::kCropCtrl), enable ? 1u : 0u);
}

BlockError Wb::force_clock(bool on) {
  if (!catalog_.per_pipe_clock()) [[unlikely]] return BlockError::Unsupported;
  mdp_.update32(reg(wb_reg::kClkCtrl), 1u, on ? 1u : 0u);
  return BlockError::None;
}

// --- CDM

bool cdm_methods(ChromaSampling sampling, CdwnMethod* horizontal, CdwnMethod* vertical) {
  switch (sampling) {
    case ChromaSampling::Full:
      *horizontal = CdwnMethod::Disabled;
      *vertical = CdwnMethod::Disabled;
      return true;
    case ChromaSampling::H2v1:
      *horizontal = CdwnMethod::Cosite;
      *vertical = CdwnMethod::Disabled;
      return true;
    case ChromaSampling::Yuv420:
      *horizontal = CdwnMethod::Cosite;
      *vertical = CdwnMethod::Offsite;
      return true;
    case ChromaSampling::H1v2:
      break;
  }
  return false;
}

BlockError Cdm::setup_cdwn(CdwnMethod horizontal, CdwnMethod vertical, bool ten_bit_output, uint32_t width, uint32_t height) {
  if (catalog_.cdm.len == 0) [[unlikely]] return BlockError::NoSuchBlock;
  if (width == 0 || height == 0 || width > 0xffff || height > 0xffff) [[unlikely]] return BlockError::BadArgument;
  uint32_t op = 0;
  if (horizontal != CdwnMethod::Disabled) {
    op |= cdm_reg::kCdwnEnableH | static_cast<uint32_t>(horizontal) << cdm_reg::kCdwnHMethodShift;
    const uint32_t* coefficients = horizontal == CdwnMethod::Cosite ? cdm_reg::kCositeH : horizontal == CdwnMethod::Offsite ? cdm_reg::kOffsiteH : nullptr;
    const uint32_t first = horizontal == CdwnMethod::Cosite ? cdm_reg::kCdwn2CositeH0 : cdm_reg::kCdwn2OffsiteH0;
    if (coefficients != nullptr)
      for (uint32_t i = 0; i < 3; ++i) mdp_.write32(reg(first + 4 * i), coefficients[i]);
  }
  if (vertical != CdwnMethod::Disabled) {
    op |= cdm_reg::kCdwnEnableV | static_cast<uint32_t>(vertical) << cdm_reg::kCdwnVMethodShift;
    if (vertical == CdwnMethod::Cosite) mdp_.write32(reg(cdm_reg::kCdwn2CositeV), cdm_reg::kCositeV);
    if (vertical == CdwnMethod::Offsite) mdp_.write32(reg(cdm_reg::kCdwn2OffsiteV), cdm_reg::kOffsiteV);
  }
  if (!ten_bit_output) op |= cdm_reg::kCdwnOut8Bit;
  if (horizontal != CdwnMethod::Disabled || vertical != CdwnMethod::Disabled) op |= cdm_reg::kCdwnEnable;
  mdp_.write32(reg(cdm_reg::kCdwn2OutSize), (height & 0xffffu) << 16 | (width & 0xffffu));
  mdp_.write32(reg(cdm_reg::kCdwn2OpMode), op);
  mdp_.write32(reg(cdm_reg::kCdwn2ClampOut), cdm_reg::kClampOut10Bit);
  return BlockError::None;
}

BlockError Cdm::bind_pingpong(uint8_t pingpong) {
  if (catalog_.cdm.len == 0) [[unlikely]] return BlockError::NoSuchBlock;
  if (!catalog_.at_least(5)) [[unlikely]] return BlockError::Unsupported;
  const uint32_t code = pingpong == kNoBlock ? cdm_reg::kMuxNone : pingpong >= kPingpongCwbFirst ? cdm_reg::kMuxCwb : (pingpong & 7u);
  mdp_.update32(reg(cdm_reg::kMux), 0xfu, code);
  return BlockError::None;
}

BlockError Cdm::enable(const CdmSetup& setup) {
  if (catalog_.cdm.len == 0) [[unlikely]] return BlockError::NoSuchBlock;
  if (setup.format == nullptr || !setup.format->yuv()) [[unlikely]] return BlockError::BadArgument;
  CdwnMethod horizontal, vertical;
  if (!cdm_methods(setup.format->chroma, &horizontal, &vertical)) [[unlikely]] return BlockError::BadArgument;
  if (setup.width == 0 || setup.height == 0 || setup.width > 0xffff || setup.height > 0xffff) [[unlikely]] return BlockError::BadArgument;
  write_csc(mdp_, reg(cdm_reg::kCsc10Matrix), csc_rgb_to_yuv_10bit(), CscPrecision::Bits10);
  const BlockError error = setup_cdwn(horizontal, vertical, setup.format->dx(), setup.width, setup.height);
  if (error != BlockError::None) [[unlikely]] return error;
  if (catalog_.at_least(5)) {
    const BlockError mux = bind_pingpong(setup.pingpong);
    if (mux != BlockError::None) [[unlikely]] return mux;
  }
  const uint32_t pack = setup.output == CdmOutput::Hdmi ? cdm_reg::kHdmiPackEnable | static_cast<uint32_t>(setup.format->chroma) << 1 : 0u;
  mdp_.write32(reg(cdm_reg::kCsc10OpMode), cdm_reg::kCsc10Enable | cdm_reg::kCsc10DestinationYuv);
  mdp_.write32(reg(cdm_reg::kHdmiPackOpMode), pack);
  return BlockError::None;
}

BlockError Cdm::disable() {
  if (catalog_.cdm.len == 0) [[unlikely]] return BlockError::NoSuchBlock;
  mdp_.write32(reg(cdm_reg::kCsc10OpMode), 0);
  mdp_.write32(reg(cdm_reg::kHdmiPackOpMode), 0);
  mdp_.write32(reg(cdm_reg::kCdwn2OpMode), 0);
  if (catalog_.at_least(5)) mdp_.update32(reg(cdm_reg::kMux), 0xfu, cdm_reg::kMuxNone);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
