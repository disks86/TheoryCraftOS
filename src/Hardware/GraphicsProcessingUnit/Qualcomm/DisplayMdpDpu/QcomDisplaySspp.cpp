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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplaySspp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace sspp_gen = dpu_reg::sspp;
static_assert(sspp_reg::kSrcSize == sspp_gen::kSsppSrcSize && sspp_reg::kSrcXy == sspp_gen::kSsppSrcXy && sspp_reg::kOutSize == sspp_gen::kSsppOutSize &&
              sspp_reg::kOutXy == sspp_gen::kSsppOutXy && sspp_reg::kSrc0Addr == sspp_gen::kSsppSrc0Addr &&
              sspp_reg::kYstride0 == sspp_gen::kSsppSrcYstride0 && sspp_reg::kYstride1 == sspp_gen::kSsppSrcYstride1 &&
              sspp_reg::kSrcFormat == sspp_gen::kSsppSrcFormat && sspp_reg::kUnpackPattern == sspp_gen::kSsppSrcUnpackPattern &&
              sspp_reg::kOpMode == sspp_gen::kSsppSrcOpMode && sspp_reg::kConstantColor == sspp_gen::kSsppSrcConstantColor);
static_assert(sspp_reg::kUbwcStaticCtrl == sspp_gen::kSsppUbwcStaticCtrl && sspp_reg::kFetchConfig == sspp_gen::kSsppFetchConfig &&
              sspp_reg::kDangerLut == sspp_gen::kSsppDangerLut && sspp_reg::kSafeLut == sspp_gen::kSsppSafeLut &&
              sspp_reg::kCreqLut == sspp_gen::kSsppCreqLut && sspp_reg::kQosCtrl == sspp_gen::kSsppQosCtrl &&
              sspp_reg::kCreqLut0 == sspp_gen::kSsppCreqLut0 && sspp_reg::kCreqLut1 == sspp_gen::kSsppCreqLut1);
static_assert(sspp_reg::kPixExtC0 == sspp_gen::kSsppSwPixExtC0Lr && sspp_reg::kPixExtC1C2 == sspp_gen::kSsppSwPixExtC1c2Lr &&
              sspp_reg::kPixExtC3 == sspp_gen::kSsppSwPixExtC3Lr && sspp_reg::kPixExtC3 + sspp_reg::kPixExtReqPixels == sspp_gen::kSsppSwPixExtC3ReqPixels &&
              sspp_reg::kCdpCntl == sspp_gen::kSsppCdpCntl && sspp_reg::kUbwcErrorStatus == sspp_gen::kSsppUbwcErrorStatus &&
              sspp_reg::kCdpCntlRec1 == sspp_gen::kSsppCdpCntlRec1);
static_assert(sspp_reg::kOutSizeRec1 == sspp_gen::kSsppOutSizeRec1 && sspp_reg::kOutXyRec1 == sspp_gen::kSsppOutXyRec1 &&
              sspp_reg::kSrcXyRec1 == sspp_gen::kSsppSrcXyRec1 && sspp_reg::kSrcSizeRec1 == sspp_gen::kSsppSrcSizeRec1 &&
              sspp_reg::kMultirectOpMode == sspp_gen::kSsppMultirectOpmode && sspp_reg::kSrcFormatRec1 == sspp_gen::kSsppSrcFormatRec1 &&
              sspp_reg::kUnpackPatternRec1 == sspp_gen::kSsppSrcUnpackPatternRec1 && sspp_reg::kOpModeRec1 == sspp_gen::kSsppSrcOpModeRec1 &&
              sspp_reg::kConstantColorRec1 == sspp_gen::kSsppSrcConstantColorRec1 && sspp_reg::kUbwcStaticCtrlRec1 == sspp_gen::kSsppUbwcStaticCtrlRec1 &&
              sspp_reg::kUbwcErrorStatusRec1 == sspp_gen::kSsppUbwcErrorStatusRec1);
static_assert(sspp_reg::kOpBwcEnable == sspp_gen::kMdssMdpOpBwcEn && sspp_reg::kOpFlipLr == sspp_gen::kMdssMdpOpFlipLr &&
              sspp_reg::kOpFlipUd == sspp_gen::kMdssMdpOpFlipUd && sspp_reg::kOpPeOverride == sspp_gen::kMdssMdpOpPeOverride &&
              sspp_reg::kQosDangerSafeEnable == sspp_gen::kSsppQosCtrlDangerSafeEn);
static_assert(sspp_reg::kCdpEnable == dpu_reg::util::kCdpEnable && sspp_reg::kCdpUbwcMeta == dpu_reg::util::kCdpUbwcMetaEnable &&
              sspp_reg::kCdpTileAmortize == dpu_reg::util::kCdpTileAmortizeEnable && sspp_reg::kCdpPreloadAhead64 == dpu_reg::util::kCdpPreloadAhead64);

namespace {
constexpr bool scaled(const SsppRect& r) { return r.src_w != r.dst_w || r.src_h != r.dst_h; }
constexpr uint32_t tile_lines(const PixelFormat& f) { return f.ubwc() ? f.tile_height : 1; }
}  // namespace

MultirectMode choose_multirect(const Catalog& catalog, const SsppConfig& pipe, const MultirectCandidate& a, const MultirectCandidate& b) {
  // Rule 1: both unscaled, unrotated, RGB, on a SmartDMA pipe.
  const bool smart_dma = (pipe.features & feature::kSsppSmartDmaV2) != 0;
  if (!smart_dma || a.format == nullptr || b.format == nullptr) return MultirectMode::None;
  if (scaled(a.rect) || scaled(b.rect) || a.rotate90 || b.rotate90 || a.format->yuv() || b.format->yuv()) return MultirectMode::None;
  // Rule 2: parallel; UBWC sources at most half the line width; destinations side by side.
  const uint32_t half_line = catalog.caps->max_linewidth / 2;
  const bool width_ok = (!a.format->ubwc() || a.rect.src_w <= half_line) && (!b.format->ubwc() || b.rect.src_w <= half_line);
  const uint64_t a_x2 = uint64_t{a.rect.dst_x} + a.rect.dst_w, b_x2 = uint64_t{b.rect.dst_x} + b.rect.dst_w;
  const bool apart_h = a.rect.dst_x >= b_x2 || b.rect.dst_x >= a_x2;
  if (width_ok && apart_h) return MultirectMode::Parallel;
  // Rule 3: time-multiplexed when separated vertically by twice the tallest tile.
  const uint32_t tile_a = tile_lines(*a.format), tile_b = tile_lines(*b.format);
  const uint64_t gap = 2ull * (tile_a > tile_b ? tile_a : tile_b);
  const uint64_t a_y2 = uint64_t{a.rect.dst_y} + a.rect.dst_h, b_y2 = uint64_t{b.rect.dst_y} + b.rect.dst_h;
  if (a.rect.dst_y >= b_y2 + gap || b.rect.dst_y >= a_y2 + gap) return MultirectMode::TimeMultiplexed;
  return MultirectMode::None;
}

uint32_t creq_fill_level(const PixelFormat& f, uint32_t src_width, bool parallel_multirect, uint32_t pixel_ram_size) {
  const uint64_t per_line = (uint64_t{src_width} + 32) * f.bytes_per_pixel;
  uint64_t buffer;
  if (f.fetch == FetchType::PseudoPlanar) {
    buffer = f.chroma == ChromaSampling::Yuv420 ? pixel_ram_size / 2 : pixel_ram_size;
  } else {
    buffer = parallel_multirect ? pixel_ram_size : 2ull * pixel_ram_size;
  }
  return static_cast<uint32_t>(buffer / per_line);
}

uint32_t downstream_fill_level(const PixelFormat& f, uint32_t widest_src_width, bool flip_lr, bool parallel_multirect, uint32_t pixel_ram_size) {
  const uint64_t per_line = (uint64_t{widest_src_width} + 32) * f.bytes_per_pixel;
  if (per_line == 0) [[unlikely]] return 0;
  const uint64_t flip = flip_lr && f.mode == FetchMode::Linear ? per_line : 0;
  const bool pseudo_planar = f.fetch == FetchType::PseudoPlanar;
  const uint64_t unused = pseudo_planar ? 23u * 128u : 6u * 128u;
  const bool halved = pseudo_planar || parallel_multirect;
  const uint64_t ram = halved ? pixel_ram_size / 2 : pixel_ram_size;
  const uint64_t taken = flip + unused;
  if (ram <= taken) return 0;   // nothing left for the fetch: the lowest level
  const uint64_t left = ram - taken;
  const uint64_t level = pseudo_planar && f.chroma == ChromaSampling::Yuv420 ? left / per_line : left * 2 / per_line;
  return level > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(level);
}

QosUsage qos_usage(const PixelFormat& f, bool real_time) {
  if (!real_time) return QosUsage::NonRealTime;
  return f.mode == FetchMode::Linear ? QosUsage::Linear : QosUsage::Macrotile;
}

uint64_t select_creq_lut(ArrayView<const QosLutEntry> table, uint32_t level) {
  for (const QosLutEntry& entry : table)
    if (entry.fill_level == 0 || entry.fill_level >= level) return entry.lut;
  return 0;
}

Sspp::RectRegisters Sspp::rect_registers(SsppRectIndex rect) const {
  RectRegisters r{};
  if (catalog_.sspp_v13()) {
    // 5.6.2: solo and rectangle 0 use REC0, rectangle 1 REC1; each has its own UBWC and CDP registers.
    namespace v13 = dpu_reg::sspp_v13;
    const uint32_t b = pipe_.base + (rect == SsppRectIndex::Rect1 ? sspp_reg::kV13Rec1 : sspp_reg::kV13Rec0);
    r.format = b + v13::kSsppRecSrcFormat, r.unpack = b + v13::kSsppRecSrcUnpackPattern, r.op_mode = b + v13::kSsppRecSrcOpMode;
    r.constant_color = b + v13::kSsppRecSrcConstantColor, r.src_size = b + v13::kSsppRecSrcSize, r.src_xy = b + v13::kSsppRecSrcXy;
    r.out_size = b + v13::kSsppRecOutSize, r.out_xy = b + v13::kSsppRecOutXy, r.ubwc_static = b + v13::kSsppRecUbwcStaticCtrl;
    r.ubwc_error = b + v13::kSsppRecUbwcErrorStatus, r.cdp = b + v13::kSsppRecCdpCntl, r.address = b + v13::kSsppRecSrc0Addr;
    r.ystride0 = b + v13::kSsppRecSrcYstride0, r.ystride1 = b + v13::kSsppRecSrcYstride1;
    return r;
  }
  const bool rec1 = rect == SsppRectIndex::Rect1;
  const bool own_rec1_ubwc = rec1 && catalog_.separate_rec1_ubwc();
  r.format = reg(rec1 ? sspp_reg::kSrcFormatRec1 : sspp_reg::kSrcFormat);
  r.unpack = reg(rec1 ? sspp_reg::kUnpackPatternRec1 : sspp_reg::kUnpackPattern);
  r.op_mode = reg(rec1 ? sspp_reg::kOpModeRec1 : sspp_reg::kOpMode);
  r.constant_color = reg(rec1 ? sspp_reg::kConstantColorRec1 : sspp_reg::kConstantColor);
  r.src_size = reg(rec1 ? sspp_reg::kSrcSizeRec1 : sspp_reg::kSrcSize);
  r.src_xy = reg(rec1 ? sspp_reg::kSrcXyRec1 : sspp_reg::kSrcXy);
  r.out_size = reg(rec1 ? sspp_reg::kOutSizeRec1 : sspp_reg::kOutSize);
  r.out_xy = reg(rec1 ? sspp_reg::kOutXyRec1 : sspp_reg::kOutXy);
  r.ubwc_static = reg(own_rec1_ubwc ? sspp_reg::kUbwcStaticCtrlRec1 : sspp_reg::kUbwcStaticCtrl);
  r.ubwc_error = reg(own_rec1_ubwc ? sspp_reg::kUbwcErrorStatusRec1 : sspp_reg::kUbwcErrorStatus);
  r.cdp = reg(rec1 ? sspp_reg::kCdpCntlRec1 : sspp_reg::kCdpCntl);
  r.address = reg(sspp_reg::kSrc0Addr), r.ystride0 = reg(sspp_reg::kYstride0), r.ystride1 = reg(sspp_reg::kYstride1);
  return r;
}

Sspp::CommonRegisters Sspp::common_registers() const {
  if (catalog_.sspp_v13()) {
    namespace v13 = dpu_reg::sspp_v13;
    return CommonRegisters{reg(v13::kSsppCmnMultiRecOpMode), reg(v13::kSsppCmnQosCtrl), reg(sspp_reg::kV13DangerLut), reg(sspp_reg::kV13SafeLut),
                           reg(sspp_reg::kV13CreqLut0), reg(sspp_reg::kV13CreqLut1)};
  }
  return CommonRegisters{reg(sspp_reg::kMultirectOpMode), reg(sspp_reg::kQosCtrl), reg(sspp_reg::kDangerLut), reg(sspp_reg::kSafeLut),
                         reg(sspp_reg::kCreqLut0), reg(sspp_reg::kCreqLut1)};
}

BlockError Sspp::check_rect(SsppRectIndex rect) const {
  const bool multirect = (pipe_.features & feature::kSsppSmartDmaV2) != 0 || pipe_.rec0_rec1;
  if (rect == SsppRectIndex::Rect1 && !multirect) [[unlikely]] return BlockError::Unsupported;
  return BlockError::None;
}

BlockError Sspp::set_format(SsppRectIndex rect, const SsppFormatSetup& setup, const SsppUbwc& ubwc) {
  BlockError error = check_rect(rect);
  if (error != BlockError::None) [[unlikely]] return error;
  if (setup.format == nullptr) [[unlikely]] return BlockError::BadArgument;
  const PixelFormat& f = *setup.format;
  if (f.yuv() && (pipe_.features & (feature::kSsppCsc | feature::kSsppCsc10Bit)) == 0) [[unlikely]] return BlockError::BadArgument;   // no CSC
  uint32_t ubwc_static = 0;
  if (f.ubwc()) {
    error = encode_ubwc_static_ctrl(f, ubwc.version, ubwc.swizzle, ubwc.highest_bank_bit, &ubwc_static);
    if (error != BlockError::None) [[unlikely]] return error;
  }
  const RectRegisters r = rect_registers(rect);
  uint32_t format = encode_src_format(f, setup.rotate90);
  if (setup.solid_fill) format |= src_format::kSolidFill;
  uint32_t op = sspp_reg::kOpPeOverride;
  if (f.ubwc()) op |= sspp_reg::kOpBwcEnable;
  if (setup.flip_lr) op |= sspp_reg::kOpFlipLr;
  if (setup.flip_ud) op |= sspp_reg::kOpFlipUd;

  mdp_.write32(r.format, format);
  mdp_.write32(r.unpack, encode_unpack_pattern(f));
  mdp_.update32(r.op_mode, sspp_reg::kOpModeManaged, op);
  if (setup.solid_fill) mdp_.write32(r.constant_color, setup.constant_color);
  if (f.ubwc()) {
    // DPU 13 has no FETCH_CONFIG in its layout (5.6.2); see the status file.
    if (!catalog_.sspp_v13()) mdp_.write32(reg(sspp_reg::kFetchConfig), encode_fetch_config(ubwc.highest_bank_bit));
    mdp_.write32(r.ubwc_static, ubwc_static);
  }
  mdp_.write32(r.ubwc_error, sspp_reg::kUbwcErrorClear);
  return BlockError::None;
}

BlockError Sspp::set_rect(SsppRectIndex rect, const SsppRect& r) {
  const BlockError error = check_rect(rect);
  if (error != BlockError::None) [[unlikely]] return error;
  const bool fits = r.src_w != 0 && r.src_h != 0 && r.dst_w != 0 && r.dst_h != 0 && r.src_w <= 0xffff && r.src_h <= 0xffff && r.dst_w <= 0xffff &&
                    r.dst_h <= 0xffff && r.src_x <= 0xffff && r.src_y <= 0xffff && r.dst_x <= 0xffff && r.dst_y <= 0xffff;
  if (!fits) [[unlikely]] return BlockError::BadArgument;
  if (scaled(r) && (pipe_.scaler == ScalerKind::None || rect == SsppRectIndex::Rect1)) [[unlikely]] return BlockError::BadArgument;
  if (r.src_w > catalog_.caps->max_linewidth) [[unlikely]] return BlockError::BadArgument;
  const RectRegisters regs = rect_registers(rect);
  mdp_.write32(regs.src_size, r.src_h << 16 | r.src_w);
  mdp_.write32(regs.src_xy, r.src_y << 16 | r.src_x);
  mdp_.write32(regs.out_size, r.dst_h << 16 | r.dst_w);
  mdp_.write32(regs.out_xy, r.dst_y << 16 | r.dst_x);
  return BlockError::None;
}

BlockError Sspp::set_addresses(SsppRectIndex rect, const SurfaceLayout& layout) {
  const BlockError error = check_rect(rect);
  if (error != BlockError::None) [[unlikely]] return error;
  const RectRegisters r = rect_registers(rect);
  if (catalog_.sspp_v13()) {
    // Every rectangle has its four addresses; the strides pair planes 0/2 and 1/3 (5.6.2).
    for (uint32_t i = 0; i < kMaxPlanes; ++i) mdp_.write32(r.address + 4 * i, layout.plane_address[i]);
    mdp_.write32(r.ystride0, (layout.pitch[0] & 0xffffu) | (layout.pitch[2] & 0xffffu) << 16);
    mdp_.write32(r.ystride1, (layout.pitch[1] & 0xffffu) | (layout.pitch[3] & 0xffffu) << 16);
    return BlockError::None;
  }
  if (rect == SsppRectIndex::Solo) {
    for (uint32_t i = 0; i < kMaxPlanes; ++i) mdp_.write32(r.address + 4 * i, layout.plane_address[i]);
    mdp_.write32(r.ystride0, layout.ystride0());
    mdp_.write32(r.ystride1, layout.ystride1());
    return BlockError::None;
  }
  // A multirect rectangle carries an RGB surface: its pixel plane (layout plane 0) and metadata plane (layout plane 2).
  const bool rec1 = rect == SsppRectIndex::Rect1;
  mdp_.write32(r.address + (rec1 ? 4u : 0u), layout.plane_address[0]);
  mdp_.write32(r.address + (rec1 ? 12u : 8u), layout.plane_address[2]);
  const uint32_t mask = rec1 ? 0xffff0000u : 0x0000ffffu;
  const uint32_t shift = rec1 ? 16 : 0;
  mdp_.update32(r.ystride0, mask, (layout.pitch[0] & 0xffffu) << shift);
  mdp_.update32(r.ystride1, mask, (layout.pitch[2] & 0xffffu) << shift);
  return BlockError::None;
}

BlockError Sspp::set_multirect(SsppRectIndex rect, MultirectMode mode) {
  const BlockError error = check_rect(rect);
  if (error != BlockError::None) [[unlikely]] return error;
  const uint32_t opmode = common_registers().multirect;
  if (rect == SsppRectIndex::Solo) {
    if (mode != MultirectMode::None) [[unlikely]] return BlockError::BadArgument;
    if ((pipe_.features & feature::kSsppSmartDmaV2) != 0 || pipe_.rec0_rec1) mdp_.write32(opmode, 0);
    return BlockError::None;
  }
  if (mode == MultirectMode::None) [[unlikely]] return BlockError::BadArgument;
  const uint32_t in_use = rect == SsppRectIndex::Rect0 ? sspp_reg::kMultirectRect0 : sspp_reg::kMultirectRect1;
  const uint32_t mux = mode == MultirectMode::TimeMultiplexed ? sspp_reg::kMultirectTimeMux : 0;
  mdp_.update32(opmode, in_use | sspp_reg::kMultirectTimeMux, in_use | mux);
  return BlockError::None;
}

BlockError Sspp::set_zero_pixel_extension(const PixelFormat& f, uint32_t src_w, uint32_t src_h) {
  if (src_w == 0 || src_h == 0 || src_w > 0xffff || src_h > 0xffff) [[unlikely]] return BlockError::BadArgument;
  if (catalog_.sspp_v13()) {
    // 5.6.2: LR and TB of C0 and of C1/C2 (the ODX pair) in REC0; no REQ_PIXELS and no C3 registers.
    const uint32_t b = pipe_.base + sspp_reg::kV13Rec0;
    mdp_.write32(b + dpu_reg::sspp_v13::kSsppRecSwPixExtLr, 0);
    mdp_.write32(b + dpu_reg::sspp_v13::kSsppRecSwPixExtTb, 0);
    mdp_.write32(b + dpu_reg::sspp_v13::kSsppRecSwPixExtLrOdx, 0);
    mdp_.write32(b + dpu_reg::sspp_v13::kSsppRecSwPixExtTbOdx, 0);
    return BlockError::None;
  }
  const uint32_t chroma_w = src_w / chroma_h_sub(f.chroma), chroma_h = src_h / chroma_v_sub(f.chroma);
  const uint32_t groups[3] = {sspp_reg::kPixExtC0, sspp_reg::kPixExtC1C2, sspp_reg::kPixExtC3};
  const uint32_t request[3] = {src_h << 16 | src_w, chroma_h << 16 | chroma_w, src_h << 16 | src_w};
  for (uint32_t g = 0; g < 3; ++g) {
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtLr), 0);
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtTb), 0);
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtReqPixels), request[g]);
  }
  return BlockError::None;
}

BlockError Sspp::set_pixel_extension(const PixelExtension& extension) {
  if (catalog_.sspp_v13()) {
    // The computed extension belongs to QSEED2 pipes (MDP5 / DPU 1.x); DPU 13 pipes have QSEED3-family scalers and zero extension.
    return BlockError::Unsupported;
  }
  const uint32_t groups[3] = {sspp_reg::kPixExtC0, sspp_reg::kPixExtC1C2, sspp_reg::kPixExtC3};
  for (uint32_t g = 0; g < 3; ++g) {
    const PixelExtensionGroup& e = extension.group[g];
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtLr), e.lr());
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtTb), e.tb());
    mdp_.write32(reg(groups[g] + sspp_reg::kPixExtReqPixels), e.req_pixels());
  }
  return BlockError::None;
}

BlockError Sspp::set_qos(SsppRectIndex rect, const PixelFormat& f, uint32_t src_width, bool real_time, bool parallel_multirect) {
  SsppQosRequest request;
  request.format = &f;
  request.src_width = src_width;
  request.real_time = real_time;
  request.parallel_multirect = parallel_multirect;
  return set_qos(rect, request);
}

BlockError Sspp::set_qos(SsppRectIndex rect, const SsppQosRequest& request) {
  const BlockError error = check_rect(rect);
  if (error != BlockError::None) [[unlikely]] return error;
  if ((pipe_.features & feature::kSsppQos) == 0) [[unlikely]] return BlockError::Unsupported;
  if (request.format == nullptr || request.src_width == 0) [[unlikely]] return BlockError::BadArgument;
  const PixelFormat& f = *request.format;
  const PerfConfig& perf = *catalog_.perf;
  const QosUsage usage = qos_usage(f, request.real_time);
  const uint32_t index = static_cast<uint32_t>(usage);
  uint32_t level = 0;
  if (request.real_time) {
    const uint32_t ram = catalog_.caps->pixel_ram_size;
    if (request.rule == FillLevelRule::Downstream) {
      const uint32_t widest = request.widest_src_width > request.src_width ? request.widest_src_width : request.src_width;
      level = downstream_fill_level(f, widest, request.flip_lr, request.parallel_multirect, ram);
    } else {
      level = creq_fill_level(f, request.src_width, request.parallel_multirect, ram);
    }
  }
  const uint64_t creq = select_creq_lut(perf.qos_lut[index], level);
  const CommonRegisters common = common_registers();
  const bool cursor = (pipe_.features & feature::kSsppCursor) != 0;
  const uint32_t qos_ctrl = request.real_time && !cursor ? sspp_reg::kQosDangerSafeEnable : 0;
  if (catalog_.sspp_v13()) {
    // The v13 common QoS block: DANGER, SAFE, CREQ_LUT_0/1, then QOS_CTRL.
    mdp_.write32(common.danger, perf.danger_lut[index]);
    mdp_.write32(common.safe, perf.safe_lut[index]);
    mdp_.write32(common.creq0, static_cast<uint32_t>(creq));
    mdp_.write32(common.creq1, static_cast<uint32_t>(creq >> 32));
    mdp_.write32(common.qos_ctrl, qos_ctrl);
  } else {
    if (catalog_.at_least(4)) {
      mdp_.write32(common.creq0, static_cast<uint32_t>(creq));
      mdp_.write32(common.creq1, static_cast<uint32_t>(creq >> 32));
    } else {
      mdp_.write32(reg(sspp_reg::kCreqLut), static_cast<uint32_t>(creq));
    }
    mdp_.write32(common.danger, perf.danger_lut[index]);
    mdp_.write32(common.safe, perf.safe_lut[index]);
    mdp_.write32(common.qos_ctrl, qos_ctrl);
  }
  if ((pipe_.features & feature::kSsppCdp) != 0) {
    uint32_t cdp = sspp_reg::kCdpPreloadAhead64;
    if (request.real_time && perf.cdp_read[0]) cdp |= sspp_reg::kCdpEnable;
    if (f.ubwc()) cdp |= sspp_reg::kCdpUbwcMeta;
    if (f.mode != FetchMode::Linear) cdp |= sspp_reg::kCdpTileAmortize;
    mdp_.write32(rect_registers(rect).cdp, cdp);
  }
  return BlockError::None;
}

}  // namespace hardware::qcom_display
