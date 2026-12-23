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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUStream.hpp"

namespace hardware::ethos_u {

namespace {

namespace c65 = cmd::u65;
namespace c85 = cmd::u85;
using namespace cmd;

constexpr uint32_t kMostStreamBytes = 16u << 20;   // 9.2: QSIZE at most 16 MiB

template <class List>
constexpr bool sorted(const List& list) {
  for (uint64_t i = 1; i < sizeof(list) / sizeof(list[0]); ++i) {
    if (list[i - 1].code >= list[i].code) return false;
  }
  return true;
}
static_assert(sorted(cmd::u55::kCommands) && sorted(cmd::u65::kCommands) && sorted(cmd::u85::kCommands), "command tables must be sorted for the search");

template <class List>
const CommandInfo* find(const List& list, uint16_t code) {
  uint64_t low = 0, high = sizeof(list) / sizeof(list[0]);
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (list[middle].code < code) low = middle + 1;
    else high = middle;
  }
  return (low < sizeof(list) / sizeof(list[0]) && list[low].code == code) ? &list[low] : nullptr;
}

// Parameter slots: CMD0 parameters 0x100-0x1ff at 0-255, CMD1 0x4000-0x40ff at 256-511; operations have none.
constexpr int32_t slot_of(uint16_t code) {
  if (code >= 0x0100 && code <= 0x01FF) return code - 0x0100;
  if (code >= 0x4000 && code <= 0x40FF) return 256 + (code - 0x4000);
  return -1;
}

constexpr bool refused_code(Product product, uint16_t code) {
  return code == kNpuOpResize || code == kNpuOpBranch || (product == Product::U55 && code >= kNpuSetUserDefined0 && code <= kNpuSetUserDefined7);
}

// U55 region commands carry custom_dma_cs in bit 15 (11.9): refused, the custom DMA's interface is not public (19).
constexpr bool custom_dma_bit(Product product, uint16_t code, uint16_t param) {
  if (product != Product::U55 || (param & 0x8000) == 0) return false;
  return code == kNpuSetIfmRegion || code == kNpuSetOfmRegion || code == kNpuSetWeightRegion || code == kNpuSetScaleRegion || code == kNpuSetDma0SrcRegion ||
         code == kNpuSetDma0DstRegion;
}

[[nodiscard]] constexpr bool add_ok(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_add_overflow(a, b, out); }
[[nodiscard]] constexpr bool mul_ok(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

constexpr int64_t sign_extend40(uint64_t value) {
  const uint64_t v = value & ((uint64_t{1} << 40) - 1);
  return (v & (uint64_t{1} << 39)) ? static_cast<int64_t>(v | ~((uint64_t{1} << 40) - 1)) : static_cast<int64_t>(v);
}

constexpr uint64_t align_up(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

// The walk: one object per check() call, holding the state and the result.
class Walk {
 public:
  Walk(const StreamTarget& target, EthosUStreamValidator::State& state, StreamCheck& out) : target_(target), state_(state), out_(out) {
    for (uint64_t& word : state_.set) word = 0;
  }

  void assign(uint16_t code, uint16_t param, uint32_t payload) {
    const int32_t at = slot_of(code);
    if (at < 0) return;
    state_.value[at] = is_cmd1(code) ? (uint64_t{param} << 32) | payload : param;
    state_.set[at / 64] |= uint64_t{1} << (at % 64);
  }

  StreamError operation(uint16_t code, uint16_t param) {
    switch (code) {
      case kNpuOpConv: return compute(Kind::Conv, param);
      case kNpuOpDepthwise: return compute(Kind::Depthwise, param);
      case kNpuOpPool: return compute(Kind::Pool, param);
      case kNpuOpElementwise: return compute(Kind::Elementwise, param);
      case kNpuOpDmaStart: return dma();
      default: return StreamError::None;   // STOP, IRQ, waits, PMU mask: no memory access of their own
    }
  }

 private:
  enum class Kind : uint8_t { Conv, Depthwise, Pool, Elementwise };

  bool has(uint16_t code) const {
    const int32_t at = slot_of(code);
    return at >= 0 && ((state_.set[at / 64] >> (at % 64)) & 1u);
  }
  uint32_t p(uint16_t code) const { return static_cast<uint32_t>(state_.value[slot_of(code)] >> (is_cmd1(code) ? 32 : 0)) & 0xFFFF; }
  uint32_t payload(uint16_t code) const { return static_cast<uint32_t>(state_.value[slot_of(code)]); }
  uint64_t wide(uint16_t code) const { return (uint64_t{p(code) & 0xFF} << 32) | payload(code); }   // 10.2: bits 39:32 in param 7:0
  bool u85() const { return target_.product == Product::U85; }
  uint64_t address_limit() const { return uint64_t{1} << (target_.product == Product::U55 ? 32 : 40); }

  template <class... Codes>
  StreamError need(Codes... list) {
    const uint16_t codes[] = {static_cast<uint16_t>(list)...};
    for (uint16_t code : codes) {
      if (!has(code)) [[unlikely]] {
        out_.code = code;
        return StreamError::Unset;
      }
    }
    return StreamError::None;
  }

  StreamError touch(uint32_t region, uint64_t end, bool write) {
    if (end > address_limit()) [[unlikely]] return StreamError::OutOfRange;
    region &= kStreamRegions - 1;
    if (end > out_.region_end[region]) out_.region_end[region] = end;
    out_.used |= static_cast<uint8_t>(1u << region);
    if (write) out_.written |= static_cast<uint8_t>(1u << region);
    return StreamError::None;
  }

  struct Map {
    uint16_t region, base0, stride_x, stride_y, stride_c, width0, height0, height1, precision;
    bool ofm;
  };
  static constexpr Map kIfm{kNpuSetIfmRegion, kNpuSetIfmBase0, kNpuSetIfmStrideX, kNpuSetIfmStrideY, kNpuSetIfmStrideC, kNpuSetIfmWidth0M1,
                            kNpuSetIfmHeight0M1, kNpuSetIfmHeight1M1, kNpuSetIfmPrecision, false};
  static constexpr Map kIfm2{kNpuSetIfm2Region, kNpuSetIfm2Base0, kNpuSetIfm2StrideX, kNpuSetIfm2StrideY, kNpuSetIfm2StrideC, kNpuSetIfm2Width0M1,
                             kNpuSetIfm2Height0M1, kNpuSetIfm2Height1M1, kNpuSetIfm2Precision, false};
  static constexpr Map kOfm{kNpuSetOfmRegion, kNpuSetOfmBase0, kNpuSetOfmStrideX, kNpuSetOfmStrideY, kNpuSetOfmStrideC, kNpuSetOfmWidth0M1,
                            kNpuSetOfmHeight0M1, kNpuSetOfmHeight1M1, kNpuSetOfmPrecision, true};

  // The storage mode of a map (U85 only; U55/U65 maps are always TILE2X2).
  uint32_t storage(const Map& map) const {
    if (!u85()) return 0;
    return map.ofm ? c85::kNpuSetOfmPrecision_ActivationStorage.take(p(map.precision)) : c85::kNpuSetIfmPrecision_ActivationStorage.take(p(map.precision));
  }

  // One tile of a map: rows [0, rows), columns [0, columns) from its base.
  StreamError tile(const Map& map, uint32_t index, uint64_t rows, uint64_t columns, uint64_t channel_span, uint64_t element, bool brick, uint64_t sx,
                   uint64_t sy, bool write) {
    if (rows == 0 || columns == 0) return StreamError::None;
    const uint16_t base_code = static_cast<uint16_t>(map.base0 + index);
    if (!has(base_code)) [[unlikely]] {
      out_.code = base_code;
      return StreamError::Unset;
    }
    const uint64_t base = wide(base_code);
    const uint64_t alignment = brick ? (u85() ? 16 * element : 16) : element;
    if (base % alignment != 0) [[unlikely]] return StreamError::Misaligned;
    uint64_t y_part = 0, x_part = 0, end = 0;
    if (!mul_ok(rows - 1, sy, &y_part) || !mul_ok(columns - 1, sx, &x_part) || !add_ok(base, y_part, &end) || !add_ok(end, x_part, &end) ||
        !add_ok(end, channel_span, &end)) [[unlikely]] {
      return StreamError::OutOfRange;
    }
    return touch(p(map.region) & 7, end, write);
  }

  // A feature map of `height` x `width` x `depth` elements (9.3): every tile it uses, each from its base with the map's strides.
  StreamError feature_map(const Map& map, uint64_t height, uint64_t width, uint64_t depth, bool write) {
    if (StreamError e = need(map.precision); e != StreamError::None) [[unlikely]] return e;
    const uint32_t mode = storage(map);
    if (mode == 2) return StreamError::None;              // chained: the chain buffer, no memory (9.3)
    if (mode == 3) [[unlikely]] return StreamError::Unsupported;   // storage "none" on a map that is used
    const uint32_t precision_bits = p(map.precision);
    const uint32_t precision = map.ofm ? c65::kNpuSetOfmPrecision_ActivationPrecision.take(precision_bits)
                                       : c65::kNpuSetIfmPrecision_ActivationPrecision.take(precision_bits);
    const uint32_t format = c65::kNpuSetIfmPrecision_ActivationFormat.take(precision_bits);   // bits 7:6 on every map
    if (precision > 2 || format > 1) [[unlikely]] return StreamError::BadField;
    if (map.ofm && u85() &&
        (c85::kNpuSetOfmPrecision_ActivationReverse.take(precision_bits) != 0 || c85::kNpuSetOfmPrecision_ActivationTranspose.take(precision_bits) != 0))
        [[unlikely]] {
      return StreamError::Unsupported;
    }
    if (StreamError e = need(map.region, map.stride_x, map.stride_y, map.stride_c, map.width0, map.height0, map.height1); e != StreamError::None)
        [[unlikely]] {
      return e;
    }
    const uint64_t element = uint64_t{1} << precision;
    const bool brick = format == 1;
    const uint64_t sx = wide(map.stride_x), sy = wide(map.stride_y), sc = wide(map.stride_c);
    if (brick) {
      const uint64_t alignment = u85() ? 16 * element : 16;
      if (sy % alignment != 0 || sc % alignment != 0) [[unlikely]] return StreamError::Misaligned;
    } else if (sy % element != 0 || sx % element != 0) [[unlikely]] {
      return StreamError::Misaligned;
    }
    // The bytes the channels of one (y, x) reach past its address. NHWC: c * element (9.3; a larger stride_c is taken if programmed). NHCWB16: whole
    // bricks of 16 channels, stride_c apart.
    uint64_t span = 0;
    if (brick) {
      const uint64_t bricks = align_up(depth, 16) / 16;
      if (!mul_ok(bricks - 1, sc, &span) || !add_ok(span, 16 * element, &span)) [[unlikely]] return StreamError::OutOfRange;
    } else {
      const uint64_t step = sc > element ? sc : element;
      if (!mul_ok(depth - 1, step, &span) || !add_ok(span, element, &span)) [[unlikely]] return StreamError::OutOfRange;
    }
    const uint64_t w0 = uint64_t{p(map.width0)} + 1, h0 = uint64_t{p(map.height0)} + 1, h1 = uint64_t{p(map.height1)} + 1;
    StreamError e = StreamError::None;
    if (mode == 1) {
      // TILE3X1 (U85): three full-width tiles stacked; the Linux validator's reading of HEIGHT0_M1/HEIGHT1_M1 as row indexes (9.3, 19).
      const uint64_t t1_end = height < h1 ? height : h1;
      const uint64_t t0_end = t1_end < h0 ? t1_end : h0;
      const uint64_t t0 = t0_end, t1 = t1_end > h0 ? t1_end - h0 : 0, t2 = height > h1 ? height - h1 : 0;
      if ((e = tile(map, 0, t0, width, span, element, brick, sx, sy, write)) != StreamError::None) [[unlikely]] return e;
      if ((e = tile(map, 1, t1, width, span, element, brick, sx, sy, write)) != StreamError::None) [[unlikely]] return e;
      return tile(map, 2, t2, width, span, element, brick, sx, sy, write);
    }
    // TILE2X2 (9.3): two columns split at WIDTH0; the left one split at HEIGHT0 (tiles 0, 2), the right one at HEIGHT1 (tiles 1, 3).
    const uint64_t left = width < w0 ? width : w0, right = width - left;
    const uint64_t top_left = height < h0 ? height : h0, top_right = height < h1 ? height : h1;
    const uint64_t rows[4] = {top_left, right ? top_right : 0, height - top_left, right ? height - top_right : 0};
    const uint64_t columns[4] = {left, right, left, right};
    if (!u85() && !brick && (rows[1] | rows[2] | rows[3]) != 0) [[unlikely]] return StreamError::NhwcTiles;   // U65 TRM 3.1.1
    for (uint32_t t = 0; t < 4; ++t) {
      if ((e = tile(map, t, rows[t], columns[t], span, element, brick, sx, sy, write)) != StreamError::None) [[unlikely]] return e;
    }
    return StreamError::None;
  }

  // A weight or scale stream: base and length (9.2: weights 16-byte aligned base and a multiple of 16; scales a multiple of 16).
  StreamError stream_bounds(uint16_t region_code, uint16_t base_code, uint16_t length_code, bool weights) {
    if (StreamError e = need(region_code, base_code, length_code); e != StreamError::None) [[unlikely]] return e;
    const uint64_t base = wide(base_code);
    const uint64_t length = is_cmd1(length_code) ? payload(length_code) : 0;
    if ((weights && base % 16 != 0) || length % 16 != 0) [[unlikely]] return StreamError::Misaligned;
    uint64_t end = 0;
    if (!add_ok(base, length, &end)) [[unlikely]] return StreamError::OutOfRange;
    return touch(p(region_code) & 7, end, false);
  }

  StreamError shram_layout(Kind kind) {
    if (u85()) return StreamError::None;
    if (StreamError e = need(kNpuSetIfmIbEnd, kNpuSetAbStart); e != StreamError::None) [[unlikely]] return e;
    const uint32_t banks = target_.shram_bytes / 1024;
    const uint32_t ib_end = p(kNpuSetIfmIbEnd), ab_start = p(kNpuSetAbStart);
    uint32_t ifm2_start = 2;
    if (kind == Kind::Elementwise && has(kNpuSetIfm2IbStart)) ifm2_start = p(kNpuSetIfm2IbStart);
    if (ifm2_start < 2 || ifm2_start > ib_end || ib_end > ab_start || ab_start > banks) [[unlikely]] return StreamError::BadLayout;
    return StreamError::None;
  }

  StreamError compute(Kind kind, uint16_t param) {
    ++out_.operations;
    if (kind == Kind::Conv && u85() && c85::kNpuOpConv_WeightsIfm2.take(param) != 0) [[unlikely]] return StreamError::Unsupported;   // matmul (17)
    if (kind == Kind::Pool) {
      const uint32_t mode = c65::kNpuOpPool_PoolingMode.take(param);
      if (!u85() && mode > 2) [[unlikely]] return StreamError::BadField;   // 10.3: modes 3-7 are U85 only
    }
    bool ifm2_read = false, ifm_read = true;
    if (kind == Kind::Elementwise) {
      const uint32_t mode = c65::kNpuOpElementwise_ElementwiseMode.take(param);
      const bool unary = mode == 0x05 || mode == 0x06 || mode == 0x07 || mode == 0x24;
      const bool defined = u85() ? (mode <= 0x0B || (mode >= 0x10 && mode <= 0x13) || (mode >= 0x21 && mode <= 0x24) || mode == 0x2A) : mode <= 0x09;
      if (!defined) [[unlikely]] return StreamError::BadField;
      ifm2_read = !unary;
    }
    if (kind == Kind::Pool && u85() && c85::kNpuOpPool_PoolingMode.take(param) == 4) ifm_read = false;   // NONE: no IFM (10.3)

    if (StreamError e = need(kNpuSetOfmWidthM1, kNpuSetOfmHeightM1, kNpuSetOfmDepthM1, kNpuSetOfmPrecision); e != StreamError::None) [[unlikely]] {
      return e;
    }
    const uint64_t ofm_w = uint64_t{p(kNpuSetOfmWidthM1)} + 1, ofm_h = uint64_t{p(kNpuSetOfmHeightM1)} + 1, ofm_d = uint64_t{p(kNpuSetOfmDepthM1)} + 1;
    if (StreamError e = shram_layout(kind); e != StreamError::None) [[unlikely]] return e;

    if (kind == Kind::Elementwise) {
      uint32_t ifm_broadcast = 0, ifm2_broadcast = 0;
      if (u85()) {
        if (StreamError e = need(kNpuSetIfmBroadcast); e != StreamError::None) [[unlikely]] return e;
        ifm_broadcast = c85::kNpuSetIfmBroadcast_BroadcastMode.take(p(kNpuSetIfmBroadcast));
        if (ifm_broadcast > 8) [[unlikely]] return StreamError::BadField;
        if (ifm_broadcast == 8) ifm_read = false;   // a scalar from NPU_SET_OP_SCALAR
      }
      if (ifm2_read) {
        if (StreamError e = need(kNpuSetIfm2Broadcast); e != StreamError::None) [[unlikely]] return e;
        const uint32_t value = p(kNpuSetIfm2Broadcast);
        if (u85()) {
          ifm2_broadcast = c85::kNpuSetIfm2Broadcast_BroadcastMode.take(value);
          if (ifm2_broadcast > 8) [[unlikely]] return StreamError::BadField;
          if (ifm2_broadcast == 8) ifm2_read = false;
        } else {
          // U55/U65 bits: 0 height, 1 width, 2 depth (as the U85's H, W, C bits); bit 7 the scalar.
          ifm2_broadcast = value & 7;
          if (c65::kNpuSetIfm2Broadcast_BroadcastConstant.take(value)) ifm2_read = false;
        }
      }
      // 17: the inputs have the OFM shape, a broadcast axis collapsed to 1 (mode bits: 1 = H, 2 = W, 4 = C).
      if (ifm_read) {
        if (StreamError e = feature_map(kIfm, (ifm_broadcast & 1) ? 1 : ofm_h, (ifm_broadcast & 2) ? 1 : ofm_w, (ifm_broadcast & 4) ? 1 : ofm_d, false);
            e != StreamError::None) [[unlikely]] {
          return e;
        }
      }
      if (ifm2_read) {
        if (StreamError e = feature_map(kIfm2, (ifm2_broadcast & 1) ? 1 : ofm_h, (ifm2_broadcast & 2) ? 1 : ofm_w, (ifm2_broadcast & 4) ? 1 : ofm_d,
                                        false);
            e != StreamError::None) [[unlikely]] {
          return e;
        }
      }
    } else if (ifm_read) {
      if (StreamError e = need(kNpuSetKernelWidthM1, kNpuSetKernelHeightM1, kNpuSetKernelStride, kNpuSetIfmDepthM1, kNpuSetIfmUpscale);
          e != StreamError::None) [[unlikely]] {
        return e;
      }
      const uint32_t stride = p(kNpuSetKernelStride);
      const uint32_t sx = 1 + (c65::kNpuSetKernelStride_StrideXLsb.take(stride) | (c65::kNpuSetKernelStride_StrideXMsb.take(stride) << 1));
      const uint32_t sy = 1 + (c65::kNpuSetKernelStride_StrideYLsb.take(stride) | (c65::kNpuSetKernelStride_StrideYMsb.take(stride) << 1));
      if (sx > 3 || sy > 3) [[unlikely]] return StreamError::BadField;   // 10.4: strides 1-3 only
      if (c65::kNpuSetIfmUpscale_Mode.take(p(kNpuSetIfmUpscale)) == 3) [[unlikely]] return StreamError::BadField;
      // Unset padding counts as 0: the largest extent, so the bound only grows. Upscaling (an IFM half as large) is bounded as if there were none.
      const int64_t pad_l = has(kNpuSetIfmPadLeft) ? p(kNpuSetIfmPadLeft) : 0, pad_r = has(kNpuSetIfmPadRight) ? p(kNpuSetIfmPadRight) : 0;
      const int64_t pad_t = has(kNpuSetIfmPadTop) ? p(kNpuSetIfmPadTop) : 0, pad_b = has(kNpuSetIfmPadBottom) ? p(kNpuSetIfmPadBottom) : 0;
      const int64_t kw = int64_t{p(kNpuSetKernelWidthM1)} + 1, kh = int64_t{p(kNpuSetKernelHeightM1)} + 1;
      const int64_t ifm_w = static_cast<int64_t>(ofm_w - 1) * sx + kw - pad_l - pad_r;
      const int64_t ifm_h = static_cast<int64_t>(ofm_h - 1) * sy + kh - pad_t - pad_b;
      if (ifm_w <= 0 || ifm_h <= 0) [[unlikely]] return StreamError::NegativeExtent;
      uint64_t ifm_d = uint64_t{p(kNpuSetIfmDepthM1)} + 1;
      if (kind != Kind::Conv && ofm_d > ifm_d) ifm_d = ofm_d;   // depthwise and pooling step through IFM and OFM depth together (10.6)
      if (StreamError e = feature_map(kIfm, static_cast<uint64_t>(ifm_h), static_cast<uint64_t>(ifm_w), ifm_d, false); e != StreamError::None)
          [[unlikely]] {
        return e;
      }
    }

    if (kind == Kind::Conv || kind == Kind::Depthwise) {
      if (StreamError e = weights(); e != StreamError::None) [[unlikely]] return e;
    }
    if (c65::kNpuSetOfmPrecision_ScaleMode.take(p(kNpuSetOfmPrecision)) == 0) {   // per-channel records from the scale stream (10.4)
      if (StreamError e = stream_bounds(kNpuSetScaleRegion, kNpuSetScaleBase, kNpuSetScaleLength, false); e != StreamError::None) [[unlikely]] return e;
      if (!u85() && target_.cores > 1 && has(kNpuSetParallelMode) && p(kNpuSetParallelMode) == 1) {
        if (StreamError e = stream_bounds(kNpuSetScaleRegion, kNpuSetScale1Base, kNpuSetScale1Length, false); e != StreamError::None) [[unlikely]] {
          return e;
        }
      }
    }
    return feature_map(kOfm, ofm_h, ofm_w, ofm_d, true);
  }

  // Every weight stream the device reads: stream 0; U65-512 in dual-core mode stream 1 too (11.8); U85 one per standard weight decoder, unless the
  // stream is a fast-weight one, which is never split (10.4).
  StreamError weights() {
    if (StreamError e = stream_bounds(kNpuSetWeightRegion, kNpuSetWeightBase, kNpuSetWeightLength, true); e != StreamError::None) [[unlikely]] return e;
    if (u85()) {
      const bool fast = has(kNpuSetWeightFormat) && c85::kNpuSetWeightFormat_WeightFormat.take(p(kNpuSetWeightFormat)) == 1;
      static constexpr uint16_t kBases[] = {kNpuSetWeight1Base, kNpuSetWeight2Base, kNpuSetWeight3Base};
      static constexpr uint16_t kLengths[] = {kNpuSetWeight1Length, kNpuSetWeight2Length, kNpuSetWeight3Length};
      for (uint32_t n = 1; !fast && n < target_.weight_decoders && n < 4; ++n) {
        if (StreamError e = stream_bounds(kNpuSetWeightRegion, kBases[n - 1], kLengths[n - 1], true); e != StreamError::None) [[unlikely]] return e;
      }
    } else if (target_.cores > 1 && has(kNpuSetParallelMode) && p(kNpuSetParallelMode) == 1) {
      if (StreamError e = stream_bounds(kNpuSetWeightRegion, kNpuSetWeight1Base, kNpuSetWeight1Length, true); e != StreamError::None) [[unlikely]] {
        return e;
      }
    }
    return StreamError::None;
  }

  // The extent [low, high) of one side of a DMA from `offset`: rows of `length` bytes, `rows` rows `step0` apart, `planes` planes `step1` apart. The
  // U85 strides are read both as a step between row starts and as a skip after a row (the U65 meaning), and the bound covers both (see the header).
  static bool extent(uint64_t offset, uint64_t length, uint64_t rows, uint64_t planes, int64_t stride0, int64_t stride1, uint64_t* low, uint64_t* high) {
    __int128 lo = static_cast<__int128>(offset), hi = static_cast<__int128>(offset) + length;
    for (int reading = 0; reading < 2; ++reading) {
      const __int128 row_step = reading == 0 ? __int128{stride0} : __int128{stride0} + length;
      const __int128 plane_step = reading == 0 ? __int128{stride1} : row_step * rows + stride1;
      const __int128 r = row_step * static_cast<__int128>(rows - 1), q = plane_step * static_cast<__int128>(planes - 1);
      const __int128 first = static_cast<__int128>(offset) + (r < 0 ? r : 0) + (q < 0 ? q : 0);
      const __int128 last = static_cast<__int128>(offset) + (r > 0 ? r : 0) + (q > 0 ? q : 0) + length;
      if (first < lo) lo = first;
      if (last > hi) hi = last;
    }
    if (lo < 0 || hi > (static_cast<__int128>(1) << 64) - 1) return false;
    *low = static_cast<uint64_t>(lo);
    *high = static_cast<uint64_t>(hi);
    return true;
  }

  StreamError dma() {
    ++out_.operations;
    if (StreamError e = need(kNpuSetDma0SrcRegion, kNpuSetDma0DstRegion, kNpuSetDma0Src, kNpuSetDma0Dst, kNpuSetDma0Len); e != StreamError::None)
        [[unlikely]] {
      return e;
    }
    const uint32_t src_region = p(kNpuSetDma0SrcRegion), dst_region = p(kNpuSetDma0DstRegion);
    if (u85() && (c85::kNpuSetDma0SrcRegion_IdxMode.take(src_region) | c85::kNpuSetDma0DstRegion_IdxMode.take(dst_region))) [[unlikely]] {
      return StreamError::Unsupported;   // indexed: the rows are wherever the index list in memory says (19)
    }
    if (c65::kNpuSetDma0SrcRegion_RegionMode.take(src_region)) [[unlikely]] return StreamError::Unsupported;   // 10.4: the source is external
    const uint32_t mode = c65::kNpuSetDma0SrcRegion_StrideMode.take(src_region);
    if (mode == 3 || (target_.product == Product::U55 && mode != 0)) [[unlikely]] return StreamError::BadField;   // U55: 1D only (11.9)
    if (!u85() && c65::kNpuSetDma0DstRegion_StrideMode.take(dst_region) != mode) [[unlikely]] return StreamError::BadField;
    const bool internal = c65::kNpuSetDma0DstRegion_RegionMode.take(dst_region) != 0;
    const uint64_t src = wide(kNpuSetDma0Src), dst = wide(kNpuSetDma0Dst), length = wide(kNpuSetDma0Len);
    if (length == 0) return StreamError::None;   // nothing moves
    // 9.2 alignment.
    if (target_.product == Product::U65) {
      if (internal && (dst % 16 != 0 || length % 16 != 0)) [[unlikely]] return StreamError::Misaligned;
    } else if (src % 16 != 0 || dst % 16 != 0 || length % 16 != 0) [[unlikely]] {
      return StreamError::Misaligned;
    }
    uint64_t rows = 1, planes = 1;
    int64_t src0 = 0, src1 = 0, dst0 = 0, dst1 = 0;
    if (mode >= 1) {
      const uint16_t src_stride0 = kNpuSetDma0SrcStride0, dst_stride0 = u85() ? kNpuSetDma0DstStride0 : kNpuSetDma0Skip0;
      if (StreamError e = need(kNpuSetDma0Size0, src_stride0, dst_stride0); e != StreamError::None) [[unlikely]] return e;
      rows = p(kNpuSetDma0Size0);
      src0 = sign_extend40(wide(src_stride0));
      dst0 = sign_extend40(wide(dst_stride0));
    }
    if (mode == 2) {
      const uint16_t src_stride1 = kNpuSetDma0SrcStride1, dst_stride1 = u85() ? kNpuSetDma0DstStride1 : kNpuSetDma0Skip1;
      if (StreamError e = need(kNpuSetDma0Size1, src_stride1, dst_stride1); e != StreamError::None) [[unlikely]] return e;
      planes = p(kNpuSetDma0Size1);
      src1 = sign_extend40(wide(src_stride1));
      dst1 = sign_extend40(wide(dst_stride1));
    }
    if (rows == 0 || planes == 0) return StreamError::None;   // a repeat count of 0 moves nothing
    uint64_t low = 0, high = 0;
    if (!extent(src, length, rows, planes, src0, src1, &low, &high)) [[unlikely]] return StreamError::OutOfRange;
    if (StreamError e = touch(src_region & 7, high, false); e != StreamError::None) [[unlikely]] return e;
    if (!extent(dst, length, rows, planes, dst0, dst1, &low, &high)) [[unlikely]] return StreamError::OutOfRange;
    if (internal) {
      // The LUT upload (11.5): inside the U85 LUT or the U55/U65 SHRAM of one core; no region is touched.
      const uint64_t limit = u85() ? kU85LutBytes : target_.shram_bytes;
      if (high > limit) [[unlikely]] return StreamError::OutOfRange;
      return StreamError::None;
    }
    return touch(dst_region & 7, high, true);
  }

  const StreamTarget& target_;
  EthosUStreamValidator::State& state_;
  StreamCheck& out_;
};

}  // namespace

const cmd::CommandInfo* command_info(Product product, uint16_t code) {
  switch (product) {
    case Product::U55: return find(cmd::u55::kCommands, code);
    case Product::U65: return find(cmd::u65::kCommands, code);
    case Product::U85: return find(cmd::u85::kCommands, code);
  }
  return nullptr;
}

const char* writer_error_name(WriterError error) {
  switch (error) {
    case WriterError::None: return "ok";
    case WriterError::OutOfMemory: return "out of memory";
    case WriterError::UnknownCommand: return "command not defined for the device";
    case WriterError::ReservedBits: return "reserved bits set";
    case WriterError::AddressTooWide: return "address wider than the device's";
    case WriterError::Refused: return "command refused by the validator";
  }
  return "?";
}

const char* stream_error_name(StreamError error) {
  switch (error) {
    case StreamError::None: return "ok";
    case StreamError::BadLength: return "bad stream length";
    case StreamError::ReservedHeader: return "reserved header bits";
    case StreamError::UnknownCommand: return "unknown command";
    case StreamError::ReservedBits: return "reserved parameter or payload bits";
    case StreamError::Truncated: return "CMD1 past the end";
    case StreamError::MissingStop: return "no final NPU_OP_STOP";
    case StreamError::EarlyStop: return "NPU_OP_STOP before the end";
    case StreamError::Refused: return "refused command";
    case StreamError::Unset: return "parameter not set";
    case StreamError::BadField: return "undefined field value";
    case StreamError::Unsupported: return "not boundable";
    case StreamError::NegativeExtent: return "empty IFM";
    case StreamError::Misaligned: return "misaligned";
    case StreamError::OutOfRange: return "access out of range";
    case StreamError::BadLayout: return "bad SHRAM layout";
    case StreamError::NhwcTiles: return "NHWC map with several tiles";
  }
  return "?";
}

const char* submit_error_name(SubmitError error) {
  switch (error) {
    case SubmitError::None: return "ok";
    case SubmitError::SramTooLarge: return "more SRAM than the device has";
    case SubmitError::SramAndBuffer: return "region 2 bound while SRAM is used";
    case SubmitError::MissingBuffer: return "region used without a buffer";
    case SubmitError::UnusedBuffer: return "buffer bound to an unused region";
    case SubmitError::BufferTooSmall: return "buffer smaller than the stream reaches";
    case SubmitError::StreamAsRegion: return "command stream bound to a region";
    case SubmitError::WriteOnReadPort: return "written region on the read-only port";
  }
  return "?";
}

StreamTarget stream_target(const Identity& identity) {
  StreamTarget target;
  target.product = identity.product;
  target.cores = identity.cores ? identity.cores : 1;
  target.shram_bytes = identity.product == Product::U85 ? 0 : uint32_t{identity.shram_kib} * 1024 / target.cores;
  target.weight_decoders = identity.product == Product::U85 ? identity.weight_decoders : 1;
  return target;
}

// ------------------------------------------------------------------------------------------------------------------------------------ writer

EthosUStreamWriter::EthosUStreamWriter(List<uint32_t>& words, Product product) : words_(words), product_(product), start_(words.count()) {}

int32_t EthosUStreamWriter::slot(uint16_t code) { return slot_of(code); }

void EthosUStreamWriter::forget() {
  for (uint64_t& word : cached_) word = 0;
}

void EthosUStreamWriter::put(uint32_t word) {
  if (!words_.push_back(word)) [[unlikely]] error_ = WriterError::OutOfMemory;
}

bool EthosUStreamWriter::admit(uint16_t code, uint16_t param, uint32_t payload, bool cmd1) {
  if (error_ != WriterError::None) [[unlikely]] return false;
  if (refused_code(product_, code) || custom_dma_bit(product_, code, param)) [[unlikely]] {
    error_ = WriterError::Refused;
    return false;
  }
  const CommandInfo* info = command_info(product_, code);
  if (!info || is_cmd1(code) != cmd1) [[unlikely]] {
    error_ = WriterError::UnknownCommand;
    return false;
  }
  if ((param & ~info->param_mask) != 0 || (payload & ~info->payload_mask) != 0) [[unlikely]] {
    error_ = WriterError::ReservedBits;
    return false;
  }
  return true;
}

void EthosUStreamWriter::op(uint16_t code, uint16_t param) {
  if (slot(code) >= 0 || is_cmd1(code)) [[unlikely]] {   // parameters go through set(); CMD1 operations (BRANCH) are refused
    if (error_ == WriterError::None) error_ = refused_code(product_, code) ? WriterError::Refused : WriterError::UnknownCommand;
    return;
  }
  if (!admit(code, param, 0, false)) [[unlikely]] return;
  put(command_word(code, param));
}

void EthosUStreamWriter::set(uint16_t code, uint16_t param) {
  const int32_t at = slot(code);
  if (at < 0 || is_cmd1(code)) [[unlikely]] {
    if (error_ == WriterError::None) error_ = WriterError::UnknownCommand;
    return;
  }
  if (!admit(code, param, 0, false)) [[unlikely]] return;
  const uint64_t bit = uint64_t{1} << (at % 64);
  if ((cached_[at / 64] & bit) && cache_[at] == param) return;   // the hardware holds it already
  put(command_word(code, param));
  cache_[at] = param;
  cached_[at / 64] |= bit;
}

void EthosUStreamWriter::set1(uint16_t code, uint16_t param, uint32_t payload) {
  const int32_t at = slot(code);
  if (at < 0) [[unlikely]] {
    if (error_ == WriterError::None) error_ = refused_code(product_, code) ? WriterError::Refused : WriterError::UnknownCommand;
    return;
  }
  if (!admit(code, param, payload, true)) [[unlikely]] return;
  const uint64_t value = (uint64_t{param} << 32) | payload;
  const uint64_t bit = uint64_t{1} << (at % 64);
  if ((cached_[at / 64] & bit) && cache_[at] == value) return;
  put(command_word(code, param));
  put(payload);
  cache_[at] = value;
  cached_[at / 64] |= bit;
}

void EthosUStreamWriter::address(uint16_t code, uint64_t value) {
  const uint64_t limit = uint64_t{1} << (product_ == Product::U55 ? 32 : 40);
  if (value >= limit) [[unlikely]] {
    if (error_ == WriterError::None) error_ = WriterError::AddressTooWide;
    return;
  }
  set1(code, static_cast<uint16_t>(value >> 32), static_cast<uint32_t>(value));
}

// --------------------------------------------------------------------------------------------------------------------------------- validator

bool EthosUStreamValidator::check(ConstByteView stream, StreamCheck* out) {
  StreamCheck result;
  auto finish = [&](StreamError error, uint32_t word) {
    result.error = error;
    if (error != StreamError::None) result.word = word;
    *out = result;
    return error == StreamError::None;
  };
  const uint64_t bytes = stream.size();
  if (bytes == 0 || bytes % 4 != 0 || bytes > kMostStreamBytes) [[unlikely]] return finish(StreamError::BadLength, 0);
  const uint32_t count = static_cast<uint32_t>(bytes / 4);
  auto word_at = [&](uint32_t i) {
    const ConstByteView w = stream.subview(uint64_t{i} * 4, 4);
    return uint32_t{w[0]} | (uint32_t{w[1]} << 8) | (uint32_t{w[2]} << 16) | (uint32_t{w[3]} << 24);
  };
  Walk walk(target_, state_, result);
  uint32_t i = 0;
  while (i < count) {
    const uint32_t header = word_at(i);
    const uint16_t code = static_cast<uint16_t>(header);
    const uint16_t param = static_cast<uint16_t>(header >> 16);
    result.code = code;
    if ((header & 0x3C00) != 0 || ((header >> 14) & 3) > 1) [[unlikely]] return finish(StreamError::ReservedHeader, i);
    if (refused_code(target_.product, code) || custom_dma_bit(target_.product, code, param)) [[unlikely]] return finish(StreamError::Refused, i);
    const CommandInfo* info = command_info(target_.product, code);
    if (!info) [[unlikely]] return finish(StreamError::UnknownCommand, i);
    uint32_t payload = 0;
    if (is_cmd1(code)) {
      if (i + 1 >= count) [[unlikely]] return finish(StreamError::Truncated, i);
      payload = word_at(i + 1);
    }
    if ((param & ~info->param_mask) != 0 || (payload & ~info->payload_mask) != 0) [[unlikely]] return finish(StreamError::ReservedBits, i);
    ++result.commands;
    const uint32_t next = i + (is_cmd1(code) ? 2 : 1);
    if (code == kNpuOpStop) {
      if (next != count) [[unlikely]] return finish(StreamError::EarlyStop, i);
      result.stop_mask = param;
      return finish(StreamError::None, i);
    }
    walk.assign(code, param, payload);
    const StreamError error = walk.operation(code, param);
    if (error != StreamError::None) [[unlikely]] {
      if (error != StreamError::Unset) result.code = code;
      return finish(error, i);
    }
    i = next;
  }
  return finish(StreamError::MissingStop, count - 1);
}

// ------------------------------------------------------------------------------------------------------------------------------ submit check

SubmitError check_submit(const StreamCheck& stream, const RegionBinding& job, uint64_t device_sram, Product product, uint32_t region_config,
                         uint32_t* region) {
  auto fail = [&](SubmitError error, uint32_t n) {
    if (region) *region = n;
    return error;
  };
  if (job.sram_bytes > device_sram) [[unlikely]] return fail(SubmitError::SramTooLarge, 2);
  if (job.sram_bytes > 0 && (job.bound & (1u << 2))) [[unlikely]] return fail(SubmitError::SramAndBuffer, 2);
  for (uint32_t n = 0; n < kStreamRegions; ++n) {
    const bool bound = (job.bound >> n) & 1u, used = (stream.used >> n) & 1u;
    if (bound && ((job.stream_buffer >> n) & 1u)) [[unlikely]] return fail(SubmitError::StreamAsRegion, n);
    if (bound && !used) [[unlikely]] return fail(SubmitError::UnusedBuffer, n);
    if (!used) continue;
    const uint64_t needed = stream.region_end[n];
    if (n == 2 && !bound) {
      if (needed > job.sram_bytes) [[unlikely]] return fail(SubmitError::MissingBuffer, n);
    } else if (!bound) [[unlikely]] {
      return fail(SubmitError::MissingBuffer, n);
    } else if (job.bytes[n] < needed) [[unlikely]] {
      return fail(SubmitError::BufferTooSmall, n);
    }
    // 11.9: the U55's port M1 (configurations 2 and 3) has no write channels.
    if (product == Product::U55 && ((stream.written >> n) & 1u) && ((region_config >> (2 * n)) & 3u) >= 2) [[unlikely]] {
      return fail(SubmitError::WriteOnReadPort, n);
    }
  }
  return SubmitError::None;
}

}  // namespace hardware::ethos_u
