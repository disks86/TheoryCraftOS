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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCompiler.hpp"

namespace hardware::ethos_u {

using namespace cmd;

namespace {

constexpr uint64_t ceil_div(uint64_t v, uint64_t d) { return (v + d - 1) / d; }

// 10.4 limits this compiler keeps (U55.md 3, the TRM's operation limits; applied on every device).
inline constexpr uint32_t kMostKernelElements = 4096, kMostKernelHeight = 64;
inline constexpr uint32_t kMostConvPadBefore = 31, kMostConvPadAfter = 32;
inline constexpr uint32_t kMostAvgPadBefore = 3, kMostAvgPadAfter = 4, kMostAvgPaddedKernel = 8;
inline constexpr uint32_t kMostPoolElements = 65536, kMostPoolHeight = 256;
inline constexpr int64_t kMostWeightSum = int64_t{127} * 65536;
inline constexpr uint32_t kInternalRegion = 8;   // the LUT memory, for the conflict check
inline constexpr uint16_t kLutDestination = 0x103;   // 9.1: internal, region field 3

uint32_t blockdep_max(Product product) { return product == Product::U85 ? 7 : 3; }
uint32_t kernel_wait_max(Product product) { return product == Product::U85 ? 1 : 3; }
uint32_t dma_wait_max(Product product) { return product == Product::U85 ? 3 : product == Product::U65 ? 1 : 0; }

// --- 11.6

struct Box {
  int64_t y0, y1, x0, x1, c0, c1;   // half-open
};
bool boxes_overlap(const Box& a, const Box& b) {
  return a.y0 < b.y1 && b.y0 < a.y1 && a.x0 < b.x1 && b.x0 < a.x1 && a.c0 < b.c1 && b.c0 < a.c1;
}
int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }
int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }

// OFM block n of an operation (depth fastest, then width, then height).
Box ofm_block(const ComputeOp& op, uint64_t n) {
  const uint64_t bh = op.block.ofm_height, bw = op.block.ofm_width, bd = op.block.ofm_depth;
  const uint64_t nw = ceil_div(op.ofm.width, bw), nd = ceil_div(op.ofm.depth, bd);
  const uint64_t yb = n / (nw * nd), xb = (n / nd) % nw, cb = n % nd;
  Box box;
  box.y0 = static_cast<int64_t>(yb * bh);
  box.y1 = min64(box.y0 + static_cast<int64_t>(bh), op.ofm.height);
  box.x0 = static_cast<int64_t>(xb * bw);
  box.x1 = min64(box.x0 + static_cast<int64_t>(bw), op.ofm.width);
  box.c0 = static_cast<int64_t>(cb * bd);
  box.c1 = min64(box.c0 + static_cast<int64_t>(bd), op.ofm.depth);
  return box;
}
uint64_t ofm_block_count(const ComputeOp& op) {
  return ceil_div(op.ofm.height, op.block.ofm_height) * ceil_div(op.ofm.width, op.block.ofm_width) * ceil_div(op.ofm.depth, op.block.ofm_depth);
}
uint64_t ifm_depth_blocks(const ComputeOp& op) {
  if (op.kind != OperationKind::Convolution) return 1;
  const uint64_t d = op.block.ifm_depth ? op.block.ifm_depth : op.ifm.depth;
  return ceil_div(op.ifm.depth, d);
}
// The IFM region of B's block operation m (10.6: a convolution walks the IFM depth for every OFM block).
Box ifm_job(const ComputeOp& op, uint64_t m, const FeatureMap& input) {
  const uint64_t per_block = ifm_depth_blocks(op);
  const Box o = ofm_block(op, m / per_block);
  const bool kernelled = op.kind != OperationKind::Elementwise;
  const int64_t sy = kernelled ? op.stride_y : 1, sx = kernelled ? op.stride_x : 1;
  const int64_t kh = kernelled ? (int64_t{op.kernel_height} - 1) * op.dilation_y + 1 : 1;
  const int64_t kw = kernelled ? (int64_t{op.kernel_width} - 1) * op.dilation_x + 1 : 1;
  const int64_t pt = kernelled ? op.pad_top : 0, pl = kernelled ? op.pad_left : 0;
  Box b;
  b.y0 = max64(0, o.y0 * sy - pt);
  b.y1 = min64(input.height, (o.y1 - 1) * sy - pt + kh);
  b.x0 = max64(0, o.x0 * sx - pl);
  b.x1 = min64(input.width, (o.x1 - 1) * sx - pl + kw);
  if (op.kind == OperationKind::Convolution) {
    const int64_t d = op.block.ifm_depth ? op.block.ifm_depth : input.depth;
    b.c0 = static_cast<int64_t>(m % per_block) * d;
    b.c1 = min64(b.c0 + d, input.depth);
  } else {
    b.c0 = o.c0;
    b.c1 = min64(o.c1, input.depth);
  }
  return b;
}

uint64_t map_low(const FeatureMap& map) {
  uint64_t low = UINT64_MAX;
  for (uint32_t t = 0; t < 4; ++t) {
    if (tile_used(map, t) && map.base[t] < low) low = map.base[t];
  }
  return low == UINT64_MAX ? 0 : low;
}
bool maps_overlap(const FeatureMap& a, const FeatureMap& b) {
  return a.region == b.region && map_low(a) < map_end(b) && map_low(b) < map_end(a);
}
bool same_shape(const FeatureMap& a, const FeatureMap& b) { return a.height == b.height && a.width == b.width && a.depth == b.depth; }

}  // namespace

const char* compile_error_name(CompileError error) {
  switch (error) {
    case CompileError::None: return "none";
    case CompileError::BadDescription: return "bad description";
    case CompileError::Unsupported: return "unsupported";
    case CompileError::BadMap: return "bad feature map";
    case CompileError::Scale: return "scale out of range";
    case CompileError::NoBlock: return "no block fits";
    case CompileError::OutOfMemory: return "out of memory";
    case CompileError::Stream: return "stream writer refused a command";
  }
  return "?";
}

uint32_t block_dependency(Product product, const ComputeOp* previous, const ComputeOp& next) {
  const uint32_t most = blockdep_max(product);
  if (!previous) return 0;
  const ComputeOp& a = *previous;
  const bool next_reads_ifm2 = next.kind == OperationKind::Elementwise && next.ifm2_tensor;
  // Step 2: the input of B that starts at A's OFM.
  const FeatureMap* input = nullptr;
  if (next.ifm.region == a.ofm.region && next.ifm.base[0] == a.ofm.base[0]) {
    input = &next.ifm;
  } else if (next_reads_ifm2 && next.ifm2.region == a.ofm.region && next.ifm2.base[0] == a.ofm.base[0]) {
    input = &next.ifm2;
  }
  if (!input) {
    const bool overlaps = maps_overlap(a.ofm, next.ifm) || (next_reads_ifm2 && maps_overlap(a.ofm, next.ifm2));
    return overlaps ? 0 : most;
  }
  // Step 3: a broadcast (smaller) input, or a shape other than A's OFM.
  if (!same_shape(*input, a.ofm)) return 0;
  if (next_reads_ifm2) {
    const FeatureMap& other = input == &next.ifm ? next.ifm2 : next.ifm;
    const uint64_t mine = uint64_t{input->height} * input->width * input->depth, theirs = uint64_t{other.height} * other.width * other.depth;
    if (mine < theirs) return 0;
  }
  // Steps 4 and 5.
  const uint64_t a_blocks = ofm_block_count(a);
  const uint64_t b_jobs = ofm_block_count(next) * ifm_depth_blocks(next);
  const uint64_t n_a = a_blocks < most ? a_blocks : most, n_b = b_jobs < most ? b_jobs : most;
  Box last_a[8], first_b[8];
  for (uint64_t j = 0; j < n_a; ++j) last_a[j] = ofm_block(a, a_blocks - 1 - j);
  for (uint64_t i = 0; i < n_b; ++i) first_b[i] = ifm_job(next, i, *input);
  for (uint64_t d = 0; d < most; ++d) {
    for (uint64_t i = 0; i <= d && i < n_b; ++i) {
      const uint64_t j = d - i;
      if (j < n_a && boxes_overlap(first_b[i], last_a[j])) return static_cast<uint32_t>(d);
    }
  }
  return static_cast<uint32_t>(n_a < n_b ? n_a : n_b);
}

// ---------------------------------------------------------------------------------------------------------------------------------- builder

EthosUStreamBuilder::EthosUStreamBuilder(const Identity& identity, List<uint32_t>& words) : identity_(identity), writer_(words, identity.product) {}

CompileError EthosUStreamBuilder::result() {
  switch (writer_.error()) {
    case WriterError::None: return CompileError::None;
    case WriterError::OutOfMemory: return CompileError::OutOfMemory;
    default: return CompileError::Stream;
  }
}

EthosUStreamBuilder::Access EthosUStreamBuilder::access_of(const ComputeOp& op) const {
  Access a;
  a.compute = true;
  uint64_t lut = 0;
  if (op.lut_slot != kActivationLutNone && lut_internal_address(identity_, op.lut_slot, &lut)) {
    a.reads[a.read_count++] = Range{static_cast<uint8_t>(kInternalRegion), lut, lut + kLutBytes};
  }
  a.reads[a.read_count++] = Range{op.ifm.region, map_low(op.ifm), map_end(op.ifm)};
  if (op.kind == OperationKind::Elementwise && op.ifm2_tensor) a.reads[a.read_count++] = Range{op.ifm2.region, map_low(op.ifm2), map_end(op.ifm2)};
  if (op.kind == OperationKind::Convolution || op.kind == OperationKind::Depthwise) {
    a.reads[a.read_count++] = Range{op.weight_region, op.weight_base, op.weight_base + op.weight_length};
    a.reads[a.read_count++] = Range{op.scale_region, op.scale_base, op.scale_base + op.scale_length};
  }
  a.writes[a.write_count++] = Range{op.ofm.region, map_low(op.ofm), map_end(op.ofm)};
  // U55-32/64 (16 KiB of SHRAM): an operation without a LUT may put its accumulators over the LUT's banks (U55.md 2), so a later table load must wait
  // for it. (With more SHRAM the top two banks are always kept for the LUT: EthosUBlock.)
  uint64_t area = 0;
  if (op.lut_slot == kActivationLutNone && identity_.product != Product::U85 && lut_internal_address(identity_, 0, &area) &&
      area + kLutAreaBytes <= 16 * 1024) {
    a.writes[a.write_count++] = Range{static_cast<uint8_t>(kInternalRegion), area, area + kLutAreaBytes};
  }
  return a;
}

EthosUStreamBuilder::Access EthosUStreamBuilder::access_of(const DmaOp& op) {
  Access a;
  a.reads[a.read_count++] = Range{op.src_region, op.src, op.src + op.length};
  a.writes[a.write_count++] = Range{op.dst_internal ? static_cast<uint8_t>(kInternalRegion) : op.dst_region, op.dst, op.dst + op.length};
  return a;
}

bool EthosUStreamBuilder::conflict(const Access& a, const Access& b) {
  auto hit = [](const Range& x, const Range& y) { return x.region == y.region && x.low < y.high && y.low < x.high; };
  for (uint32_t w = 0; w < a.write_count; ++w) {
    for (uint32_t r = 0; r < b.read_count; ++r) {
      if (hit(a.writes[w], b.reads[r])) return true;
    }
    for (uint32_t v = 0; v < b.write_count; ++v) {
      if (hit(a.writes[w], b.writes[v])) return true;
    }
  }
  for (uint32_t w = 0; w < b.write_count; ++w) {
    for (uint32_t r = 0; r < a.read_count; ++r) {
      if (hit(b.writes[w], a.reads[r])) return true;
    }
  }
  return false;
}

void EthosUStreamBuilder::waits_for(const Access& next, bool skip_producer_read) {
  last_kernel_wait_ = -1;
  last_dma_wait_ = -1;
  // KERNEL_WAIT: the newest conflicting compute operation; n = compute operations issued after it. The direct producer's OFM read by this
  // operation is BLOCKDEP's to order (10.6), so for the newest compute operation only the other conflicts count.
  uint32_t later = 0;
  bool newest = true;
  for (uint32_t k = history_count_; k-- > 0;) {
    const Access& h = history_[k];
    if (!h.compute) continue;
    bool hit = false;
    if (newest && skip_producer_read) {
      Access reduced = next;
      reduced.read_count = 0;           // drop the reads: what is left is this operation's writes against the producer's reads and writes
      Access producer = h;
      hit = conflict(producer, reduced);
    } else {
      hit = conflict(h, next);
    }
    newest = false;
    if (hit) {
      const uint32_t n = later < kernel_wait_max(identity_.product) ? later : kernel_wait_max(identity_.product);
      writer_.op(kNpuOpKernelWait, static_cast<uint16_t>(n));
      last_kernel_wait_ = static_cast<int32_t>(n);
      break;
    }
    ++later;
  }
  later = 0;
  for (uint32_t k = history_count_; k-- > 0;) {
    const Access& h = history_[k];
    if (h.compute) continue;
    if (conflict(h, next)) {
      const uint32_t n = later < dma_wait_max(identity_.product) ? later : dma_wait_max(identity_.product);
      writer_.op(kNpuOpDmaWait, static_cast<uint16_t>(n));
      last_dma_wait_ = static_cast<int32_t>(n);
      break;
    }
    ++later;
  }
}

void EthosUStreamBuilder::remember(const Access& access) {
  if (history_count_ == kHistory) {
    for (uint32_t k = 1; k < kHistory; ++k) history_[k - 1] = history_[k];
    --history_count_;
  }
  history_[history_count_++] = access;
}

namespace {

// IFM_PRECISION / IFM2_PRECISION (10.4): activation bit 0, precision 3:2, format 7:6 (U85 storage 15:14 = 0, TILE2X2).
uint16_t input_precision(const FeatureMap& map) {
  return static_cast<uint16_t>((element_signed(map.type) ? 1u : 0u) | (precision_code(map.type) << 2) | (static_cast<uint32_t>(map.format) << 6));
}
// OFM_PRECISION: activation bit 0, precision 2:1, format 7:6, scale_mode bit 8.
uint16_t output_precision(const FeatureMap& map, bool global_scale) {
  return static_cast<uint16_t>((element_signed(map.type) ? 1u : 0u) | (precision_code(map.type) << 1) | (static_cast<uint32_t>(map.format) << 6) |
                               (global_scale ? 1u << 8 : 0u));
}
uint16_t low16(int32_t v) { return static_cast<uint16_t>(static_cast<uint32_t>(v) & 0xFFFF); }

}  // namespace

// 10.5 common block.
void EthosUStreamBuilder::common_block(const ComputeOp& op) {
  const bool u85 = identity_.product == Product::U85;
  const bool ew = op.kind == OperationKind::Elementwise;
  uint16_t ifm_precision = input_precision(op.ifm);
  if (!u85) {
    uint8_t round = 0;
    (void)u65_round_code(op.input_round, &round);
    const uint32_t scale_mode = ew && (op.elementwise_mode == ElementwiseMode::Add || op.elementwise_mode == ElementwiseMode::Sub) ? op.add.scale_mode : 0;
    ifm_precision = static_cast<uint16_t>(ifm_precision | (scale_mode << 8) | (uint32_t{round} << 14));
  }
  if (u85) writer_.set(kNpuSetIfmPrecision, ifm_precision);
  writer_.set(kNpuSetIfmRegion, op.ifm.region);
  writer_.address(kNpuSetIfmBase0, op.ifm.base[0]);
  writer_.address(kNpuSetIfmBase1, op.ifm.base[1]);
  writer_.address(kNpuSetIfmBase2, op.ifm.base[2]);
  writer_.address(kNpuSetIfmBase3, op.ifm.base[3]);
  writer_.set(kNpuSetIfmHeight0M1, static_cast<uint16_t>(op.ifm.height0 - 1));
  writer_.set(kNpuSetIfmHeight1M1, static_cast<uint16_t>(op.ifm.height1 - 1));
  writer_.set(kNpuSetIfmWidth0M1, static_cast<uint16_t>(op.ifm.width0 - 1));
  writer_.set(kNpuSetIfmDepthM1, static_cast<uint16_t>(op.ifm.depth - 1));
  writer_.address(kNpuSetIfmStrideY, op.ifm.stride_y);
  writer_.address(kNpuSetIfmStrideX, op.ifm.stride_x);
  writer_.address(kNpuSetIfmStrideC, op.ifm.stride_c);
  writer_.set(kNpuSetIfmZeroPoint, low16(op.ifm.zero_point));
  if (!u85) writer_.set(kNpuSetIfmPrecision, ifm_precision);
  writer_.set(kNpuSetIfmUpscale, 0);
  if (!ew) {
    writer_.set(kNpuSetIfmPadTop, static_cast<uint16_t>(op.pad_top));
    writer_.set(kNpuSetIfmPadLeft, static_cast<uint16_t>(op.pad_left));
    writer_.set(kNpuSetIfmPadBottom, static_cast<uint16_t>(op.pad_bottom));
    writer_.set(kNpuSetIfmPadRight, static_cast<uint16_t>(op.pad_right));
  }
  const bool global = op.kind == OperationKind::Pooling || ew;
  uint16_t ofm_precision = output_precision(op.ofm, global);
  if (!u85) {
    uint8_t round = 0;
    (void)u65_round_code(op.round, &round);
    ofm_precision = static_cast<uint16_t>(ofm_precision | (uint32_t{round} << 14));
  }
  if (u85) writer_.set(kNpuSetOfmPrecision, ofm_precision);
  writer_.set(kNpuSetOfmRegion, op.ofm.region);
  writer_.address(kNpuSetOfmBase0, op.ofm.base[0]);
  writer_.address(kNpuSetOfmBase1, op.ofm.base[1]);
  writer_.address(kNpuSetOfmBase2, op.ofm.base[2]);
  writer_.address(kNpuSetOfmBase3, op.ofm.base[3]);
  writer_.set(kNpuSetOfmHeightM1, static_cast<uint16_t>(op.ofm.height - 1));
  writer_.set(kNpuSetOfmWidthM1, static_cast<uint16_t>(op.ofm.width - 1));
  if (u85) writer_.set(kNpuSetOfmDepthM1, static_cast<uint16_t>(op.ofm.depth - 1));
  writer_.set(kNpuSetOfmHeight0M1, static_cast<uint16_t>(op.ofm.height0 - 1));
  writer_.set(kNpuSetOfmHeight1M1, static_cast<uint16_t>(op.ofm.height1 - 1));
  writer_.set(kNpuSetOfmWidth0M1, static_cast<uint16_t>(op.ofm.width0 - 1));
  if (!u85) writer_.set(kNpuSetOfmDepthM1, static_cast<uint16_t>(op.ofm.depth - 1));
  writer_.address(kNpuSetOfmStrideY, op.ofm.stride_y);
  writer_.address(kNpuSetOfmStrideX, op.ofm.stride_x);
  writer_.address(kNpuSetOfmStrideC, op.ofm.stride_c);
  writer_.set(kNpuSetOfmZeroPoint, low16(op.ofm.zero_point));
  if (!u85) writer_.set(kNpuSetOfmPrecision, ofm_precision);
  if (!ew) {
    const uint32_t kh = (op.kernel_height - 1) * op.dilation_y + 1, kw = (op.kernel_width - 1) * op.dilation_x + 1;
    writer_.set(kNpuSetKernelHeightM1, static_cast<uint16_t>(kh - 1));
    writer_.set(kNpuSetKernelWidthM1, static_cast<uint16_t>(kw - 1));
    // KERNEL_STRIDE (10.4): stride LSBs in bits 0/1, MSBs in 6/9, weight order bit 2, dilations bits 3/4.
    const uint32_t sx = op.stride_x - 1, sy = op.stride_y - 1;
    const uint32_t value = (sx & 1) | ((sy & 1) << 1) | (op.traversal == Traversal::PartKernel ? 1u << 2 : 0u) | ((op.dilation_x - 1) << 3) |
                           ((op.dilation_y - 1) << 4) | ((sx >> 1) << 6) | ((sy >> 1) << 9);
    writer_.set(kNpuSetKernelStride, static_cast<uint16_t>(value));
  }
  if (op.kind == OperationKind::Convolution || op.kind == OperationKind::Depthwise) {
    if (u85) writer_.set(kNpuSetWeightFormat, 0);   // standard weight stream, not sparse
    writer_.set(kNpuSetWeightRegion, op.weight_region);
    writer_.address(kNpuSetWeightBase, op.weight_base);
    writer_.address(kNpuSetWeightLength, op.weight_length);
    writer_.set(kNpuSetScaleRegion, op.scale_region);
    writer_.address(kNpuSetScaleBase, op.scale_base);
    writer_.address(kNpuSetScaleLength, op.scale_length);
  }
  // ACTIVATION (10.4): no function, or an 8-bit table (U55/U65 0x10 + slot; U85 LUT u8->u8 (1) or s8->s8 (4) with the table number in bits 7:5).
  uint16_t activation = 0;
  if (op.lut_slot != kActivationLutNone) {
    if (u85) {
      activation = static_cast<uint16_t>((element_signed(op.ofm.type) ? 4u : 1u) | (uint32_t{op.lut_slot} << 5));
    } else {
      activation = static_cast<uint16_t>(0x10u + op.lut_slot);
    }
  }
  writer_.set(kNpuSetActivation, activation);
  writer_.set(kNpuSetActivationMin, low16(op.activation_min));
  writer_.set(kNpuSetActivationMax, low16(op.activation_max));
}

void EthosUStreamBuilder::block_and_layout(const ComputeOp& op) {
  const bool u85 = identity_.product == Product::U85;
  writer_.set(kNpuSetOfmBlkHeightM1, static_cast<uint16_t>(op.block.ofm_height - 1));
  writer_.set(kNpuSetOfmBlkWidthM1, static_cast<uint16_t>(op.block.ofm_width - 1));
  writer_.set(kNpuSetOfmBlkDepthM1, static_cast<uint16_t>(op.block.ofm_depth - 1));
  if (u85) {
    writer_.set(kNpuSetAccFormat, static_cast<uint16_t>(uint32_t{op.block.microblock} << 8));
    return;
  }
  writer_.set(kNpuSetIfmIbEnd, static_cast<uint16_t>(op.block.ib_end));
  writer_.set(kNpuSetAbStart, static_cast<uint16_t>(op.block.ab_start));
  if (op.kind == OperationKind::Elementwise && op.ifm2_tensor) writer_.set(kNpuSetIfm2IbStart, static_cast<uint16_t>(op.block.ifm2_ib_start));
  writer_.set(kNpuSetAccFormat, op.block.acc_format);
}

CompileError EthosUStreamBuilder::compute(const ComputeOp& op) {
  if (finished_) [[unlikely]] return CompileError::Stream;
  const Product product = identity_.product;
  const bool u85 = product == Product::U85;
  if (check_map(product, op.ifm) != MapError::None || check_map(product, op.ofm) != MapError::None ||
      (op.kind == OperationKind::Elementwise && op.ifm2_tensor && check_map(product, op.ifm2) != MapError::None)) [[unlikely]] {
    return CompileError::BadMap;
  }
  if (op.kind == OperationKind::Elementwise && !op.ifm2_tensor) [[unlikely]] return CompileError::Unsupported;   // scalars: not emitted here
  if (!prologue_done_) {
    if (product == Product::U65) writer_.set(kNpuSetParallelMode, 0);   // 10.5 prologue (U55: no such command)
    prologue_done_ = true;
  }
  // U85 rounding is carried by the scale commands (OFM_SCALE bits 15:13, OPA/OPB bit 13).
  uint8_t round_code = static_cast<uint8_t>(op.round);
  const uint16_t ofm_scale_param =
      static_cast<uint16_t>(op.ofm_scale.shift | (u85 ? (uint32_t{op.dbl_rnd} << 6) | (uint32_t{round_code} << 13) : 0u));
  const bool add_sub = op.kind == OperationKind::Elementwise && (op.elementwise_mode == ElementwiseMode::Add || op.elementwise_mode == ElementwiseMode::Sub);
  switch (op.kind) {
    case OperationKind::Convolution:
    case OperationKind::Depthwise:
      if (u85) writer_.set1(kNpuSetOfmScale, ofm_scale_param, op.ofm_scale.multiplier);
      common_block(op);
      break;
    case OperationKind::Pooling:
      common_block(op);
      writer_.set1(kNpuSetOfmScale, ofm_scale_param, op.ofm_scale.multiplier);
      break;
    case OperationKind::Elementwise: {
      if (add_sub) {
        if (u85) {
          const uint32_t input_round = op.input_round == RoundMode::Natural ? 1u : 0u;
          writer_.set1(kNpuSetOpaScale, static_cast<uint16_t>(op.add.opa.shift | (uint32_t{op.add.opa_dbl_rnd} << 6) | (input_round << 13)), op.add.opa.multiplier);
          writer_.set1(kNpuSetOpbScale, static_cast<uint16_t>(op.add.opb.shift | (uint32_t{op.add.opb_dbl_rnd} << 6) | (input_round << 13)), op.add.opb.multiplier);
        } else {
          // scale_mode 0: two 16-bit multipliers, no shift; 1 or 2: OPA a 32-bit multiplier and a shift, OPB unused (10.4).
          writer_.set1(kNpuSetOpaScale, op.add.scale_mode == 0 ? 0 : op.add.opa.shift, op.add.opa.multiplier);
          writer_.set1(kNpuSetOpbScale, 0, op.add.opb.multiplier);
        }
        writer_.set1(kNpuSetOfmScale, ofm_scale_param, op.add.ofm.multiplier);
      } else {
        if (u85) {
          writer_.set1(kNpuSetOpaScale, 0, 1);
          writer_.set1(kNpuSetOpbScale, 0, 1);
        }
        writer_.set1(kNpuSetOfmScale, ofm_scale_param, op.ofm_scale.multiplier);
      }
      common_block(op);
      if (u85) writer_.set(kNpuSetIfm2Precision, input_precision(op.ifm2));
      writer_.set(kNpuSetIfm2Region, op.ifm2.region);
      writer_.address(kNpuSetIfm2Base0, op.ifm2.base[0]);
      writer_.address(kNpuSetIfm2Base1, op.ifm2.base[1]);
      writer_.address(kNpuSetIfm2Base2, op.ifm2.base[2]);
      writer_.address(kNpuSetIfm2Base3, op.ifm2.base[3]);
      writer_.set(kNpuSetIfm2Height0M1, static_cast<uint16_t>(op.ifm2.height0 - 1));
      writer_.set(kNpuSetIfm2Height1M1, static_cast<uint16_t>(op.ifm2.height1 - 1));
      writer_.set(kNpuSetIfm2Width0M1, static_cast<uint16_t>(op.ifm2.width0 - 1));
      writer_.address(kNpuSetIfm2StrideY, op.ifm2.stride_y);
      writer_.address(kNpuSetIfm2StrideX, op.ifm2.stride_x);
      writer_.address(kNpuSetIfm2StrideC, op.ifm2.stride_c);
      writer_.set(kNpuSetIfm2ZeroPoint, low16(op.ifm2.zero_point));
      if (!u85) writer_.set(kNpuSetIfm2Precision, input_precision(op.ifm2));
      if (u85) writer_.set(kNpuSetIfmBroadcast, 0);
      writer_.set(kNpuSetIfm2Broadcast, 0);   // a tensor of the OFM shape
      break;
    }
  }
  block_and_layout(op);
  const uint32_t dep = block_dependency(product, has_previous_ ? &previous_ : nullptr, op);
  writer_.set(kNpuSetBlockdep, static_cast<uint16_t>(dep));
  last_blockdep_ = dep;
  const Access access = access_of(op);
  // The direct producer: the previous compute operation whose OFM is this one's input (11.6 step 2).
  const bool producer = has_previous_ && ((op.ifm.region == previous_.ofm.region && op.ifm.base[0] == previous_.ofm.base[0]) ||
                                          (op.kind == OperationKind::Elementwise && op.ifm2.region == previous_.ofm.region &&
                                           op.ifm2.base[0] == previous_.ofm.base[0]));
  waits_for(access, producer);
  switch (op.kind) {
    case OperationKind::Convolution: writer_.op(kNpuOpConv, 0); break;
    case OperationKind::Depthwise: writer_.op(kNpuOpDepthwise, 0); break;
    case OperationKind::Pooling: writer_.op(kNpuOpPool, static_cast<uint16_t>(op.pool_mode)); break;
    case OperationKind::Elementwise: writer_.op(kNpuOpElementwise, static_cast<uint16_t>(op.elementwise_mode)); break;
  }
  remember(access);
  previous_ = op;
  has_previous_ = true;
  return result();
}

CompileError EthosUStreamBuilder::dma(const DmaOp& op) {
  if (finished_) [[unlikely]] return CompileError::Stream;
  if (!prologue_done_) {
    if (identity_.product == Product::U65) writer_.set(kNpuSetParallelMode, 0);
    prologue_done_ = true;
  }
  writer_.set(kNpuSetDma0SrcRegion, op.src_region);   // external, 1D (stride_mode 0)
  writer_.address(kNpuSetDma0Src, op.src);
  writer_.set(kNpuSetDma0DstRegion, op.dst_internal ? kLutDestination : op.dst_region);
  writer_.address(kNpuSetDma0Dst, op.dst);
  writer_.address(kNpuSetDma0Len, op.length);
  const Access access = access_of(op);
  waits_for(access, false);
  writer_.op(kNpuOpDmaStart, 0);
  remember(access);
  return result();
}

CompileError EthosUStreamBuilder::finish() {
  if (finished_) [[unlikely]] return CompileError::Stream;
  writer_.stop();
  finished_ = true;
  return result();
}

// ---------------------------------------------------------------------------------------------------------------------------------- planning

namespace {

bool pool_as_average(const ComputeOp& c) {
  const bool padded = (c.pad_top | c.pad_left | c.pad_bottom | c.pad_right) != 0;
  if (padded) {
    return c.kernel_width <= kMostAvgPaddedKernel && c.kernel_height <= kMostAvgPaddedKernel && c.pad_top <= kMostAvgPadBefore &&
           c.pad_left <= kMostAvgPadBefore && c.pad_bottom <= kMostAvgPadAfter && c.pad_right <= kMostAvgPadAfter;
  }
  return uint64_t{c.kernel_width} * c.kernel_height <= kMostPoolElements && c.kernel_height <= kMostPoolHeight;
}

bool convolution_limits(const ComputeOp& c) {
  return uint64_t{c.kernel_width} * c.kernel_height <= kMostKernelElements && c.kernel_height <= kMostKernelHeight && c.pad_top <= kMostConvPadBefore &&
         c.pad_left <= kMostConvPadBefore && c.pad_bottom <= kMostConvPadAfter && c.pad_right <= kMostConvPadAfter;
}

BlockProblem problem_of(const ComputeOp& op) {
  BlockProblem p;
  p.kind = op.kind;
  p.ofm_height = op.ofm.height;
  p.ofm_width = op.ofm.width;
  p.ofm_depth = op.ofm.depth;
  p.ifm_depth = op.ifm.depth;
  p.kernel_height = (op.kernel_height - 1) * op.dilation_y + 1;
  p.kernel_width = (op.kernel_width - 1) * op.dilation_x + 1;
  p.stride_x = op.stride_x;
  p.stride_y = op.stride_y;
  p.pad_top = op.pad_top;
  p.pad_bottom = op.pad_bottom;
  p.pad_left = op.pad_left;
  p.pad_right = op.pad_right;
  p.ifm_type = op.ifm.type;
  p.part_kernel = op.traversal == Traversal::PartKernel;
  p.ifm2_tensor = op.ifm2_tensor;
  p.lut_bytes = op.lut_slot != kActivationLutNone ? kLutAreaBytes : 0;   // (the whole 2 KiB area: two banks, 11.5)
  return p;
}

CompileError block_error(BlockError e) { return e == BlockError::NoFit ? CompileError::NoBlock : CompileError::Unsupported; }

}  // namespace

CompileError plan_convolution(const Identity& identity, const NpuConvolution& c, const Placement& placement, ConvolutionPlan* out) {
  if (!quantized::convolution_valid(c)) [[unlikely]] return CompileError::BadDescription;
  const Product product = identity.product;
  if (c.stride_x > 3 || c.stride_y > 3) [[unlikely]] return CompileError::Unsupported;
  out->coefficients.clear();
  out->as_depthwise_pool = false;
  ComputeOp& op = out->op;
  op = ComputeOp{};
  op.ifm = packed_map(MapFormat::Nhwc, placement.ifm_region, placement.ifm_base, c.input_height, c.input_width, c.input_channels, ElementType::U8,
                      c.input.zero_point);
  op.ofm = packed_map(MapFormat::Nhwc, placement.ofm_region, placement.ofm_base, c.output_height, c.output_width, c.output_channels, ElementType::U8,
                      c.output.zero_point);
  if (check_map(product, op.ifm) != MapError::None || check_map(product, op.ofm) != MapError::None) [[unlikely]] return CompileError::BadMap;
  out->ifm_bytes = packed_bytes(MapFormat::Nhwc, c.input_height, c.input_width, c.input_channels, ElementType::U8);
  out->ofm_bytes = packed_bytes(MapFormat::Nhwc, c.output_height, c.output_width, c.output_channels, ElementType::U8);
  op.kernel_height = c.kernel_height;
  op.kernel_width = c.kernel_width;
  op.stride_x = c.stride_x;
  op.stride_y = c.stride_y;
  // The NPU has no IFM width or height register: it takes the input to end where the last window ends minus the bottom/right padding (10.4).
  // Input past the last window is never read; padding past the input's end is what the last window needs beyond it, no more.
  op.pad_top = c.pad_top;
  op.pad_left = c.pad_left;
  {
    const int64_t reach_y = int64_t{c.output_height - 1} * c.stride_y + c.kernel_height - c.pad_top;
    const int64_t reach_x = int64_t{c.output_width - 1} * c.stride_x + c.kernel_width - c.pad_left;
    op.pad_bottom = reach_y > int64_t{c.input_height} ? static_cast<uint32_t>(reach_y - c.input_height) : 0;
    op.pad_right = reach_x > int64_t{c.input_width} ? static_cast<uint32_t>(reach_x - c.input_width) : 0;
  }
  op.round = output_rounding(product);
  op.activation_min = 0;
  op.activation_max = 255;
  const uint32_t kernel_elements = c.kernel_width * c.kernel_height;

  if (c.kind == NpuConvolutionKind::AveragePool && pool_as_average(op)) {
    op.kind = OperationKind::Pooling;
    op.pool_mode = PoolMode::Average;
    if (!average_pool_scale(product, c.input.scale_bits, c.output.scale_bits, kernel_elements, &op.ofm_scale)) [[unlikely]] return CompileError::Scale;
    if (BlockError e = choose_block(identity, problem_of(op), &op.block); e != BlockError::None) [[unlikely]] return block_error(e);
    return CompileError::None;
  }
  if (!convolution_limits(op)) [[unlikely]] return CompileError::Unsupported;

  const bool depthwise = c.kind != NpuConvolutionKind::Standard;
  const bool pool = c.kind == NpuConvolutionKind::AveragePool;
  out->as_depthwise_pool = pool;
  op.kind = depthwise ? OperationKind::Depthwise : OperationKind::Convolution;
  op.traversal = depthwise ? Traversal::Depthwise : choose_part_kernel(c.input_channels, kernel_elements) ? Traversal::PartKernel : Traversal::DepthFirst;
  if (BlockError e = choose_block(identity, problem_of(op), &op.block); e != BlockError::None) [[unlikely]] return block_error(e);

  // Weights minus their zero point, OHWI (depthwise: one input per channel). An average pool: every weight 16 (quantized::kAveragePoolWeight - zero point).
  const uint32_t inputs = depthwise ? 1 : c.input_channels;
  const uint64_t count = uint64_t{c.output_channels} * kernel_elements * inputs;
  List<int16_t> source(out->coefficients.allocator());
  if (!source.resize(count)) [[unlikely]] return CompileError::OutOfMemory;
  const int32_t wzp = pool ? quantized::kAveragePoolWeightZeroPoint : c.weights_quantization.zero_point;
  for (uint32_t o = 0; o < c.output_channels; ++o) {
    int64_t sum = 0;
    for (uint32_t k = 0; k < kernel_elements; ++k) {
      for (uint32_t i = 0; i < inputs; ++i) {
        // The interface: Standard [o][ky][kx][i]; Depthwise [ky][kx][c].
        const uint64_t from = depthwise ? uint64_t{k} * c.output_channels + o : (uint64_t{o} * kernel_elements + k) * inputs + i;
        const int32_t w = pool ? quantized::kAveragePoolWeight : c.weights[from];
        const int16_t v = static_cast<int16_t>(w - wzp);
        source[(uint64_t{o} * kernel_elements + k) * inputs + i] = v;
        sum += v < 0 ? -v : v;
      }
    }
    if (sum > kMostWeightSum) [[unlikely]] return CompileError::Unsupported;   // U55.md 3: keeps the 32-bit accumulator from overflowing
  }
  // The bias/scale table: one record per output channel, the same scale for every channel (per-tensor quantization).
  const uint32_t weight_scale = pool ? quantized::average_pool_weight_scale_bits(c.kernel_width, c.kernel_height) : c.weights_quantization.scale_bits;
  ScalePair scale;
  if (!quantise_product_ratio(c.input.scale_bits, weight_scale, c.output.scale_bits, false, multiplier_bits(product), &scale)) [[unlikely]] {
    return CompileError::Scale;
  }
  List<ScaleRecord> records(out->coefficients.allocator());
  if (!records.resize(c.output_channels)) [[unlikely]] return CompileError::OutOfMemory;
  for (uint32_t o = 0; o < c.output_channels; ++o) {
    records[o].bias = (!pool && !c.bias.empty()) ? c.bias[o] : 0;
    records[o].multiplier = scale.multiplier;
    records[o].shift = scale.shift;
  }
  if (!encode_scale_records(product, records.view(), out->coefficients)) [[unlikely]] return CompileError::OutOfMemory;
  const uint64_t scale_length = out->coefficients.size();
  // The weight stream after the table, 16-byte aligned (the table length already is a multiple of 16).
  WeightLayout layout;
  layout.product = product;
  layout.traversal = op.traversal;
  layout.ofm_block_depth = op.block.ofm_depth;
  layout.ofm_ublock_depth = op.block.weight_ublock_depth;
  layout.ifm_block_depth = op.block.ifm_block_depth;
  layout.macs = identity.macs();
  WeightShape shape;
  shape.ofm_depth = c.output_channels;
  shape.ifm_depth = c.input_channels;
  shape.kernel_height = c.kernel_height;
  shape.kernel_width = c.kernel_width;
  shape.stride_x = c.stride_x;
  shape.stride_y = c.stride_y;
  List<int16_t> ordered(out->coefficients.allocator());
  if (!order_weights(layout, shape, source.view(), ordered)) [[unlikely]] return CompileError::OutOfMemory;
  if (!mlw_encode(ordered.view(), out->coefficients)) [[unlikely]] return CompileError::OutOfMemory;
  op.scale_region = op.weight_region = placement.coefficient_region;
  op.scale_base = placement.coefficient_base;
  op.scale_length = scale_length;
  op.weight_base = placement.coefficient_base + scale_length;
  op.weight_length = out->coefficients.size() - scale_length;
  if (placement.coefficient_base % kWeightStreamAlignment != 0) [[unlikely]] return CompileError::BadMap;
  op.ofm_scale = scale;   // U85: OFM_SCALE carries the first channel's (10.5 step 1)
  return CompileError::None;
}

CompileError plan_addition(const Identity& identity, uint32_t height, uint32_t width, uint32_t depth, NpuQuantization qa, NpuQuantization qb,
                           NpuQuantization qout, const Placement& placement, ComputeOp* out) {
  if (height - 1 >= kMaxMapDimension || width - 1 >= kMaxMapDimension || depth - 1 >= kMaxMapDimension) [[unlikely]] return CompileError::BadDescription;
  const Product product = identity.product;
  ComputeOp op;
  op.kind = OperationKind::Elementwise;
  op.elementwise_mode = ElementwiseMode::Add;
  op.ifm = packed_map(MapFormat::Nhwc, placement.ifm_region, placement.ifm_base, height, width, depth, ElementType::U8, qa.zero_point);
  op.ifm2 = packed_map(MapFormat::Nhwc, placement.ifm2_region, placement.ifm2_base, height, width, depth, ElementType::U8, qb.zero_point);
  op.ofm = packed_map(MapFormat::Nhwc, placement.ofm_region, placement.ofm_base, height, width, depth, ElementType::U8, qout.zero_point);
  op.ifm2_tensor = true;
  if (check_map(product, op.ifm) != MapError::None || check_map(product, op.ifm2) != MapError::None || check_map(product, op.ofm) != MapError::None)
      [[unlikely]] {
    return CompileError::BadMap;
  }
  if (!add_scales(product, qa.scale_bits, qb.scale_bits, qout.scale_bits, &op.add)) [[unlikely]] return CompileError::Scale;
  op.ofm_scale = op.add.ofm;
  op.round = output_rounding(product);
  op.input_round = RoundMode::Natural;
  op.activation_min = 0;
  op.activation_max = 255;
  if (BlockError e = choose_block(identity, problem_of(op), &op.block); e != BlockError::None) [[unlikely]] return block_error(e);
  *out = op;
  return CompileError::None;
}

CompileError attach_lut(const Identity& identity, uint32_t slot, uint8_t table_region, uint64_t table_offset, ComputeOp* op, DmaOp* load) {
  if (element_bytes(op->ofm.type) != 1) [[unlikely]] return CompileError::Unsupported;   // (16-bit and wide tables: EthosULut.hpp)
  if (table_region >= kInternalRegion || (table_offset & 15) != 0) [[unlikely]] return CompileError::BadMap;
  uint64_t address = 0;
  if (!lut_internal_address(identity, slot, &address)) [[unlikely]] return CompileError::Unsupported;
  ComputeOp changed = *op;
  changed.lut_slot = static_cast<uint8_t>(slot);
  const bool is_signed = element_signed(changed.ofm.type);
  changed.activation_min = is_signed ? -128 : 0;
  changed.activation_max = is_signed ? 127 : 255;
  if (BlockError e = choose_block(identity, problem_of(changed), &changed.block); e != BlockError::None) [[unlikely]] return block_error(e);
  DmaOp dma;
  dma.src_region = table_region;
  dma.src = table_offset;
  dma.dst_internal = true;
  dma.dst = address;
  dma.length = kLutBytes;
  *op = changed;
  *load = dma;
  return CompileError::None;
}

}  // namespace hardware::ethos_u
