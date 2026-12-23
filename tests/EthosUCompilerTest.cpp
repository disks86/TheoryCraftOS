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

// The Ethos-U compiler (K1-K5): scale arithmetic (Formats 5) checked against values worked out by hand from the formulas and against the model's own
// rounding; feature-map addresses and the 9.2 alignment rules; bias/scale records byte by byte; the weight order against the model's walk of
// Formats 2.1/2.2; the MLW encoder against the model's decoder (Formats 3.4, written separately), with truncated and bit-flipped streams for the
// decoder; block configurations and SHRAM layouts; and whole operations compiled, checked by the unit's stream validator in submit(), executed by
// the model (tests/FakeEthosUCompute.hpp) on the board of tests/FakeEthosUBoard.hpp, and compared with hardware::quantized (at most one step apart),
// on the U55, U65 and U85. Then two operations in one stream (BLOCKDEP and KERNEL_WAIT), 2D and 3D DMA, and the failure paths of the planners and
// the builder.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeEthosUBoard.hpp"
#include "FakeEthosUCompute.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUBlock.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUFeatureMap.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUScale.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUWeights.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using Kind = FakeEthosUNpu::Kind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWait = 2'000'000;
DmaArena g_arena;

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

struct Rng {
  uint64_t s;
  uint32_t next() {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return uint32_t(s >> 33);
  }
};

const char* kind_name(Kind k) { return k == Kind::U55 ? "U55" : k == Kind::U65 ? "U65" : "U85"; }
FakeEthosUCompute::Device compute_device(Product p) {
  return p == Product::U55 ? FakeEthosUCompute::Device::U55 : p == Product::U65 ? FakeEthosUCompute::Device::U65 : FakeEthosUCompute::Device::U85;
}

Identity identity_of(Kind kind) {
  Identity id;
  IdentifyError error;
  const uint32_t idr = kind == Kind::U55 ? FakeEthosUNpu::kIdU55 : kind == Kind::U65 ? FakeEthosUNpu::kIdU65 : FakeEthosUNpu::kIdU85;
  const uint32_t cfg = kind == Kind::U55 ? FakeEthosUNpu::kConfigU55_256 : kind == Kind::U65 ? FakeEthosUNpu::kConfigU65_256 : FakeEthosUNpu::kConfigU85_256;
  if (!identify(idr, cfg, &id, &error)) abort();
  return id;
}

// ---------------------------------------------------------------------------------------------------------------------------------- K2 scales

void test_scales() {
  ScalePair p;
  // 5.1: 0.5 = 0.5 * 2^0 -> multiplier 2^30, shift 31.
  CHECK(quantise_ratio(bits_of(1.0f), bits_of(2.0f), false, 32, &p) && p.multiplier == (1u << 30) && p.shift == 31);
  // 3.0 = 0.75 * 2^2 -> round(0.75 * 2^31) = 1610612736, shift 29.
  CHECK(quantise_ratio(bits_of(3.0f), bits_of(1.0f), false, 32, &p) && p.multiplier == 1610612736u && p.shift == 29);
  // Reduced (16-bit): (1610612736 >> 16) + ((1610612736 >> 15) & 1) = 24576, shift 13.
  CHECK(quantise_ratio(bits_of(3.0f), bits_of(1.0f), true, 32, &p) && p.multiplier == 24576u && p.shift == 13);
  // Product ratio 0.5 * 0.25 / 2 = 2^-4: 0.5 * 2^-3 -> 2^30, shift 34.
  CHECK(quantise_product_ratio(bits_of(0.5f), bits_of(0.25f), bits_of(2.0f), false, 32, &p) && p.multiplier == (1u << 30) && p.shift == 34);
  // A tiny scale: shift above 63 shifts the multiplier right (5.1 step 4): 2^-40 = 0.5 * 2^-39 -> shift 70 -> 2^30 >> 7, shift 63.
  CHECK(quantise_ratio(bits_of(1.0f), bits_of(1099511627776.0f), false, 32, &p) && p.multiplier == (1u << 23) && p.shift == 63);
  // A huge one cannot be represented (shift < 0 and the multiplier too wide).
  CHECK(!quantise_ratio(bits_of(1099511627776.0f), bits_of(1.0f), false, 32, &p));

  // 5.2 by hand. r = 1, k = 9: rescale 0, exp(8) = 4; U65 n = 31, shift 35, multiplier floor((2^35 + 16) / 9) = 3817748709.
  CHECK(average_pool_scale(Product::U65, bits_of(0.1f), bits_of(0.1f), 9, &p) && p.shift == 35 && p.multiplier == 3817748709u);
  // U85 (31 bits): n = 30, shift 34, floor((2^34 + 16) / 9) = 1908874355.
  CHECK(average_pool_scale(Product::U85, bits_of(0.1f), bits_of(0.1f), 9, &p) && p.shift == 34 && p.multiplier == 1908874355u);
  // r = 2, k = 4: rescale floor(log2(2)) + 2 = 3; exp(3) = 2; n = 28, shift 30; multiplier 2 * floor((2^30 + 4) / 4) = 536870914.
  CHECK(average_pool_scale(Product::U65, bits_of(1.0f), bits_of(0.5f), 4, &p) && p.shift == 30 && p.multiplier == 536870914u);
  // r = 1/4, k = 1: rescale -floor(log2(4)) = -2, exp 0; n = 33, shift 33; multiplier ceil(0.25 * (2^33 + 1)) = 2147483649 (> 2^31: fits 32 bits).
  CHECK(average_pool_scale(Product::U65, bits_of(0.25f), bits_of(1.0f), 1, &p) && p.shift == 33 && p.multiplier == 2147483649u);
  // ... and the U85 (31 bits): n = 32, multiplier ceil(0.25 * (2^32 + 1)) = 1073741825.
  CHECK(average_pool_scale(Product::U85, bits_of(0.25f), bits_of(1.0f), 1, &p) && p.shift == 32 && p.multiplier == 1073741825u);
  CHECK(!average_pool_scale(Product::U65, bits_of(1.0f), bits_of(1.0f), 0, &p));

  // 5.3: identity ADD.
  AddScales a;
  CHECK(add_scales(Product::U85, bits_of(0.5f), bits_of(0.5f), bits_of(0.5f), &a) && a.identity && a.opa.multiplier == 1 && a.opb.multiplier == 1 &&
        a.ofm.multiplier == 1 && a.opa_dbl_rnd == 20 && a.opb_dbl_rnd == 20);
  CHECK(add_scales(Product::U65, bits_of(0.5f), bits_of(0.5f), bits_of(0.5f), &a) && a.identity && a.scale_mode == 0 && a.opa.multiplier == 1 &&
        a.opb.multiplier == 1);
  // U65 advanced: a 0.25, b 0.5, out 1.0: OPA = 0.25 * 2^20 / 1.0 = 2^18 -> 2^30, shift 12; OFM = 2 * 0.5 / (1.0 * 2^20) = 2^-20 -> 2^30, shift 50; scale_mode 1 (OP A).
  CHECK(add_scales(Product::U65, bits_of(0.25f), bits_of(0.5f), bits_of(1.0f), &a) && !a.identity && a.scale_mode == 1 && a.opa.multiplier == (1u << 30) &&
        a.opa.shift == 12 && a.opb.multiplier == 0 && a.ofm.multiplier == (1u << 30) && a.ofm.shift == 50);
  CHECK(add_scales(Product::U65, bits_of(0.5f), bits_of(0.25f), bits_of(1.0f), &a) && a.scale_mode == 2);
  // U85 simplified: in1 = 0.25 * 2^20 / 1.0 = 2^18, in2 = 2^19 -> shifts 12 and 11.
  CHECK(add_scales(Product::U85, bits_of(0.25f), bits_of(0.5f), bits_of(1.0f), &a) && a.opa.multiplier == (1u << 30) && a.opa.shift == 12 &&
        a.opb.multiplier == (1u << 30) && a.opb.shift == 11 && a.opa_dbl_rnd == 20);

  // 5.4 by hand: 5 * 1 >> 1 and -5 * 1 >> 1.
  CHECK(scale_and_round(5, 1, 1, RoundMode::Natural, 0) == 3 && scale_and_round(-5, 1, 1, RoundMode::Natural, 0) == -2);
  CHECK(scale_and_round(-5, 1, 1, RoundMode::Symmetric, 0) == -3 && scale_and_round(5, 1, 1, RoundMode::Symmetric, 0) == 3);
  CHECK(scale_and_round(-5, 1, 1, RoundMode::TruncateTowardsZero, 0) == -2 && scale_and_round(5, 1, 1, RoundMode::TruncateTowardsZero, 0) == 2);
  CHECK(scale_and_round(-5, 1, 1, RoundMode::TruncateTowardsMinusInfinity, 0) == -3);
  CHECK(scale_and_round(7, 3, 0, RoundMode::Natural, 0) == 21);
  // Double rounding: shift 33 > 31 adds D = 2^30 (dbl_rnd 0). x * m = 3 * 2^31 + ... ; (6442450944 + 2^32 + 2^30) >> 33 = 1.
  CHECK(scale_and_round(3, 1u << 31, 33, RoundMode::DoubleSymmetric, 0) == 1);
  CHECK(scale_and_round(3, 1u << 31, 33, RoundMode::Natural, 0) == 1);
  CHECK(scale_and_round(5, 1u << 30, 33, RoundMode::DoubleSymmetric, 0) == 1 && scale_and_round(5, 1u << 30, 33, RoundMode::Natural, 0) == 1);
  // Against the model's rounding (written from the same table separately), over many values.
  Rng rng{7};
  for (uint32_t n = 0; n < 20000; ++n) {
    const int64_t x = int64_t(int32_t(rng.next())) >> (rng.next() % 24);
    const uint32_t m = rng.next() | 1;
    const uint32_t s = rng.next() % 64, mode = rng.next() % 6, dbl = rng.next() % 31;
    const int64_t mine = scale_and_round(x, m, s, static_cast<RoundMode>(mode), dbl);
    const int64_t model = FakeEthosUCompute::rounded(x, m, s, mode, dbl);
    if (mine != model) {
      printf("  round x=%lld m=%u s=%u mode=%u dbl=%u: %lld vs %lld\n", (long long)x, m, s, mode, dbl, (long long)mine, (long long)model);
      CHECK(mine == model);
      break;
    }
  }
  // Round-mode codes (10.4, Formats 5.4).
  uint8_t code = 9;
  CHECK(u65_round_code(RoundMode::DoubleSymmetric, &code) && code == 0);
  CHECK(u65_round_code(RoundMode::TruncateTowardsZero, &code) && code == 1);
  CHECK(u65_round_code(RoundMode::Natural, &code) && code == 2);
  CHECK(!u65_round_code(RoundMode::Symmetric, &code));
  RoundMode mode;
  CHECK(u65_round_mode(2, &mode) && mode == RoundMode::Natural && !u65_round_mode(3, &mode));
  CHECK(u85_round_mode(3, &mode) && mode == RoundMode::Symmetric && !u85_round_mode(6, &mode));
}

// ---------------------------------------------------------------------------------------------------------------------------- K1 feature maps

void test_feature_maps() {
  // 9.3 NHWC: stride_c = 1, stride_x = depth, stride_y = width * depth.
  FeatureMap m = packed_map(MapFormat::Nhwc, 1, 0x100, 4, 5, 3, ElementType::U8, 7);
  CHECK(m.stride_c == 1 && m.stride_x == 3 && m.stride_y == 15 && m.base[0] == 0x100 && m.zero_point == 7);
  CHECK(m.height0 == 4 && m.height1 == 4 && m.width0 == 5);
  uint32_t tile = 9;
  uint64_t off = 0;
  CHECK(element_address(m, 2, 3, 1, &tile, &off) && tile == 0 && off == 0x100 + 2 * 15 + 3 * 3 + 1);
  CHECK(!element_address(m, 4, 0, 0, &tile, &off) && !element_address(m, 0, 0, 3, &tile, &off));
  CHECK(map_end(m) == 0x100 + 60 && packed_bytes(MapFormat::Nhwc, 4, 5, 3, ElementType::U8) == 60);
  CHECK(check_map(Product::U65, m) == MapError::None);
  // NHCWB16, depth 20, 16-bit: stride_x 32, stride_c = 3 * 16 * 2 = 96, stride_y = 3 * 32 * 2 = 192.
  FeatureMap b = packed_map(MapFormat::Nhcwb16, 1, 0x200, 2, 3, 20, ElementType::S16, 0);
  CHECK(b.stride_x == 32 && b.stride_c == 96 && b.stride_y == 192);
  CHECK(element_address(b, 1, 2, 17, &tile, &off) && off == 0x200 + 192 + 96 + (16 * 2 + 1) * 2);
  CHECK(packed_bytes(MapFormat::Nhcwb16, 2, 3, 20, ElementType::S16) == 2 * 3 * 32 * 2);
  CHECK(check_map(Product::U65, b) == MapError::None);
  // Tiles (TILE2X2): width0 2, height0 1, height1 2 on a 4x4 map.
  FeatureMap t = packed_map(MapFormat::Nhcwb16, 1, 0x1000, 4, 4, 16, ElementType::U8, 0);
  t.width0 = 2;
  t.height0 = 1;
  t.height1 = 2;
  t.base[1] = 0x2000;
  t.base[2] = 0x3000;
  t.base[3] = 0x4000;
  CHECK(element_address(t, 0, 1, 0, &tile, &off) && tile == 0);
  CHECK(element_address(t, 0, 2, 0, &tile, &off) && tile == 1 && off == 0x2000);
  CHECK(element_address(t, 1, 3, 0, &tile, &off) && tile == 1 && off == 0x2000 + t.stride_y + 16);
  CHECK(element_address(t, 1, 0, 0, &tile, &off) && tile == 2 && off == 0x3000);
  CHECK(element_address(t, 2, 2, 0, &tile, &off) && tile == 3 && off == 0x4000);
  CHECK(tile_used(t, 0) && tile_used(t, 1) && tile_used(t, 2) && tile_used(t, 3));
  CHECK(check_map(Product::U65, t) == MapError::None);
  // 9.2: NHWC tiles only on the U85; NHCWB16 bases 16-byte aligned (U85: 16 * element size); NHWC element alignment.
  FeatureMap tn = packed_map(MapFormat::Nhwc, 1, 0x1000, 4, 4, 16, ElementType::U8, 0);
  tn.width0 = 2;
  tn.base[1] = 0x2000;
  CHECK(check_map(Product::U65, tn) == MapError::NhwcTiles && check_map(Product::U85, tn) == MapError::None);
  FeatureMap mis = packed_map(MapFormat::Nhcwb16, 1, 0x108, 2, 2, 16, ElementType::U8, 0);
  CHECK(check_map(Product::U65, mis) == MapError::Misaligned);
  FeatureMap mis85 = packed_map(MapFormat::Nhcwb16, 1, 0x110, 2, 2, 16, ElementType::S16, 0);
  CHECK(check_map(Product::U65, mis85) == MapError::None && check_map(Product::U85, mis85) == MapError::Misaligned);
  FeatureMap odd = packed_map(MapFormat::Nhwc, 1, 0x101, 2, 2, 2, ElementType::S16, 0);
  CHECK(check_map(Product::U65, odd) == MapError::Misaligned);
  FeatureMap zero = packed_map(MapFormat::Nhwc, 1, 0, 0, 2, 2, ElementType::U8, 0);
  CHECK(check_map(Product::U65, zero) == MapError::BadShape);
  FeatureMap big = packed_map(MapFormat::Nhwc, 1, 0xFFFFFF00ull, 16, 16, 16, ElementType::U8, 0);
  CHECK(check_map(Product::U55, big) == MapError::TooWide && check_map(Product::U65, big) == MapError::None);
  CHECK(strcmp(map_error_name(MapError::Misaligned), "?") != 0);
}

// ------------------------------------------------------------------------------------------------------------------------------- K4 records

void test_records() {
  DmaArena& arena = g_arena;
  ScaleRecord r[2];
  r[0] = ScaleRecord{-2, 0x40000001u, 35};
  r[1] = ScaleRecord{0x123456789ll, 0x7FFFFFFFu, 40};
  ByteBuffer out(arena);
  CHECK(encode_scale_records(Product::U65, ArrayView<const ScaleRecord>(r, 2), out));
  CHECK(out.size() == 32 && scale_table_bytes(Product::U65, 2) == 32);   // align(20, 16)
  const uint8_t u65[20] = {0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x40, 35, 0x89, 0x67, 0x45, 0x23, 0x01, 0xFF, 0xFF, 0xFF, 0x7F, 40};
  bool same = true;
  for (uint32_t i = 0; i < 20; ++i) same &= out.view()[i] == u65[i];
  CHECK(same);
  // U85: 32-bit bias; 0x123456789 does not fit.
  ByteBuffer out85(arena);
  CHECK(!encode_scale_records(Product::U85, ArrayView<const ScaleRecord>(r, 2), out85));
  r[1].bias = -100;
  ByteBuffer ok85(arena);
  CHECK(encode_scale_records(Product::U85, ArrayView<const ScaleRecord>(r, 2), ok85));
  CHECK(ok85.size() == 160 && scale_table_bytes(Product::U85, 2) == 160);   // align(2, 16) records
  const uint8_t u85[18] = {0xFE, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x40, 35, 0x9C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 40};
  same = true;
  for (uint32_t i = 0; i < 9; ++i) same &= ok85.view()[i] == u85[i];
  for (uint32_t i = 0; i < 9; ++i) same &= ok85.view()[10 + i] == u85[9 + i];
  CHECK(same);
  // A U85 multiplier of 2^31 or more and a shift above 63 are refused.
  ScaleRecord wide{0, 0x80000000u, 31};
  ByteBuffer w85(arena);
  CHECK(!encode_scale_records(Product::U85, ArrayView<const ScaleRecord>(&wide, 1), w85));
  ScaleRecord far{0, 1, 64};
  ByteBuffer f65(arena);
  CHECK(!encode_scale_records(Product::U65, ArrayView<const ScaleRecord>(&far, 1), f65));
}

// ----------------------------------------------------------------------------------------------------------------------- K4 weight ordering

void check_order(Product product, Traversal traversal, uint32_t O, uint32_t I, uint32_t kh, uint32_t kw, uint32_t stride, uint32_t obd, uint32_t ub,
                 uint32_t ibd) {
  DmaArena& arena = g_arena;
  const bool dw = traversal == Traversal::Depthwise;
  const uint32_t inputs = dw ? 1 : I;
  List<int16_t> source(arena);
  if (!source.resize(uint64_t{O} * kh * kw * inputs)) abort();
  for (uint64_t n = 0; n < source.count(); ++n) source[n] = int16_t(1 + n % 251);   // never 0
  WeightLayout layout;
  layout.product = product;
  layout.traversal = traversal;
  layout.ofm_block_depth = obd;
  layout.ofm_ublock_depth = ub;
  layout.ifm_block_depth = ibd;
  layout.macs = 256;
  WeightShape shape;
  shape.ofm_depth = O;
  shape.ifm_depth = I;
  shape.kernel_height = kh;
  shape.kernel_width = kw;
  shape.stride_x = shape.stride_y = stride;
  List<int16_t> ordered(arena);
  CHECK(order_weights(layout, shape, source.view(), ordered));
  FakeEthosUCompute::Order o{};
  o.device = compute_device(product);
  o.traversal = traversal == Traversal::DepthFirst ? 0 : traversal == Traversal::PartKernel ? 1 : 2;
  o.ofm_depth = O;
  o.ifm_depth = I;
  o.kh = kh;
  o.kw = kw;
  o.dil_x = o.dil_y = 1;
  o.stride_x = o.stride_y = stride;
  o.ofm_block_depth = obd;
  o.ublock_depth = ub;
  o.ifm_block_depth = ibd;
  o.macs = 256;
  const std::vector<FakeEthosUCompute::Position> walk = FakeEthosUCompute::weight_order(o);
  bool same = walk.size() == ordered.count();
  for (size_t n = 0; same && n < walk.size(); ++n) {
    const FakeEthosUCompute::Position& q = walk[n];
    const int16_t want = q.o < 0 ? 0 : source[((uint64_t(q.o) * kh + q.ky) * kw + q.kx) * inputs + q.i];
    if (ordered[n] != want) {
      printf("  order %s t%d O%u I%u %ux%u: value %zu is %d, the walk wants %d\n", product_name(product), o.traversal, O, I, kh, kw, n, ordered[n], want);
      same = false;
    }
  }
  if (walk.size() != ordered.count()) printf("  order %s t%d: %zu values, the walk %zu\n", product_name(product), o.traversal, size_t(ordered.count()), walk.size());
  CHECK(same);
}

void test_weight_order() {
  // A hand case (Formats 2.1, depth-first, 1x1, O = 2, I = 3): one OFM block, one IFM block of 32, one micro-block of 8 x 8 positions:
  // o-major groups of 8 inputs: w[0][0..2], 5 zeros, w[1][0..2], 5 zeros, then 6 x 8 zeros. 32 IFM / 8 = 4 inner steps: 4 * 64 values.
  DmaArena& arena = g_arena;
  const int16_t src[6] = {1, 2, 3, 4, 5, 6};
  WeightLayout layout;
  layout.product = Product::U65;
  layout.traversal = Traversal::DepthFirst;
  layout.ofm_block_depth = 8;
  layout.ofm_ublock_depth = 8;
  WeightShape shape;
  shape.ofm_depth = 2;
  shape.ifm_depth = 3;
  shape.kernel_height = shape.kernel_width = 1;
  List<int16_t> out(arena);
  CHECK(order_weights(layout, shape, ArrayView<const int16_t>(src, 6), out));
  CHECK(out.count() == 256);
  CHECK(out.count() >= 16 && out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 0 && out[8] == 4 && out[10] == 6 && out[11] == 0 && out[16] == 0);
  // Against the model's walk, every traversal, both orders.
  for (Product p : {Product::U65, Product::U55}) {
    check_order(p, Traversal::DepthFirst, 13, 40, 3, 3, 1, 16, 8, 0);
    check_order(p, Traversal::PartKernel, 9, 5, 3, 3, 1, 8, 8, 0);
    check_order(p, Traversal::PartKernel, 20, 19, 9, 2, 1, 16, 8, 0);   // sub-kernels of 8 rows
    check_order(p, Traversal::Depthwise, 21, 21, 3, 5, 1, 16, 8, 0);
  }
  check_order(Product::U55, Traversal::DepthFirst, 6, 9, 2, 2, 1, 8, 4, 0);   // U55-32 micro-block of 4
  check_order(Product::U85, Traversal::DepthFirst, 40, 70, 3, 3, 1, 16, 16, 32);   // backwards IFM walk in the second OFM block
  check_order(Product::U85, Traversal::DepthFirst, 24, 130, 1, 1, 1, 8, 8, 64);
  check_order(Product::U85, Traversal::PartKernel, 9, 5, 3, 3, 2, 8, 8, 16);       // stride phases
  check_order(Product::U85, Traversal::PartKernel, 17, 3, 5, 4, 1, 16, 16, 16);
  check_order(Product::U85, Traversal::Depthwise, 19, 19, 3, 3, 1, 16, 8, 16);
  check_order(Product::U85, Traversal::Depthwise, 40, 40, 5, 5, 1, 32, 16, 32);
  // Wrong source size: refused.
  List<int16_t> again(arena);
  CHECK(!order_weights(layout, shape, ArrayView<const int16_t>(src, 5), again));
}

// ------------------------------------------------------------------------------------------------------------------------------ K4 MLW

bool round_trip(const std::vector<int16_t>& values, const char* what) {
  DmaArena& arena = g_arena;
  ByteBuffer stream(arena);
  if (!mlw_encode(ArrayView<const int16_t>(values.data(), values.size()), stream)) {
    printf("  mlw %s: encode failed\n", what);
    return false;
  }
  if (stream.size() % 16 != 0) {
    printf("  mlw %s: %llu bytes, not a multiple of 16\n", what, (unsigned long long)stream.size());
    return false;
  }
  FakeEthosUCompute model;
  std::vector<int16_t> back;
  if (!model.mlw_decode(stream.view().data(), stream.size(), &back)) {
    printf("  mlw %s: decode failed (%s)\n", what, model.notes.empty() ? "?" : model.notes.back().c_str());
    return false;
  }
  if (back != values) {
    size_t first = 0;
    while (first < back.size() && first < values.size() && back[first] == values[first]) ++first;
    printf("  mlw %s: %zu values back of %zu, first difference at %zu\n", what, back.size(), values.size(), first);
    return false;
  }
  return true;
}

void test_mlw() {
  Rng rng{11};
  std::vector<int16_t> v;
  v = {5};
  CHECK(round_trip(v, "one"));
  v = {0};
  CHECK(round_trip(v, "one zero"));
  v.assign(1000, 0);
  CHECK(round_trip(v, "zeros"));
  v.clear();
  for (int i = -255; i <= 255; ++i) v.push_back(int16_t(i));
  CHECK(round_trip(v, "every value"));
  v.clear();
  for (int i = 0; i < 5000; ++i) v.push_back(int16_t((rng.next() % 3) - 1));
  CHECK(round_trip(v, "ternary"));
  v.clear();
  for (int i = 0; i < 5000; ++i) v.push_back(rng.next() % 4 ? 0 : int16_t(int(rng.next() % 511) - 255));
  CHECK(round_trip(v, "sparse wide"));
  v.clear();
  for (int i = 0; i < 3000; ++i) v.push_back(int16_t(int(rng.next() % 31) - 15));
  CHECK(round_trip(v, "narrow"));
  v.clear();
  for (int i = 0; i < 70000; ++i) v.push_back(int16_t(int(rng.next() % 200) - 100));   // three slices
  CHECK(round_trip(v, "several slices"));
  v.clear();
  for (int i = 0; i < 40000; ++i) v.push_back(i < 33000 ? 0 : int16_t(i % 7));
  CHECK(round_trip(v, "zeros then values"));
  v.clear();
  for (int i = 0; i < 4000; ++i) v.push_back(int16_t(int(rng.next() % 16) * 32 - 255));   // a few distinct values: a palette
  CHECK(round_trip(v, "palette"));
  // Out of range values are refused.
  DmaArena& arena = g_arena;
  const int16_t bad[2] = {1, 256};
  ByteBuffer refused(arena);
  CHECK(!mlw_encode(ArrayView<const int16_t>(bad, 2), refused));
  const int16_t none[1] = {0};
  ByteBuffer empty(arena);   // no values: only the end marker, padded (3.5)
  CHECK(mlw_encode(ArrayView<const int16_t>(none, 0), empty) && empty.size() == 16);
  FakeEthosUCompute nothing;
  std::vector<int16_t> no_values;
  CHECK(nothing.mlw_decode(empty.view().data(), empty.size(), &no_values) && no_values.empty());

  // The decoder on damaged streams: truncation and single bit flips must end in a refusal or a different result, never in a crash or overrun
  // (the host build runs with ASan and UBSan).
  v.clear();
  for (int i = 0; i < 600; ++i) v.push_back(rng.next() % 3 ? 0 : int16_t(int(rng.next() % 100) - 50));
  ByteBuffer stream(arena);
  CHECK(mlw_encode(ArrayView<const int16_t>(v.data(), v.size()), stream));
  uint32_t refusals = 0, differences = 0;
  for (uint64_t cut = 1; cut < stream.size(); cut += 3) {
    std::vector<uint8_t> part(stream.view().data(), stream.view().data() + cut);
    FakeEthosUCompute model;
    std::vector<int16_t> back;
    const bool ok = model.mlw_decode(part.data(), part.size(), &back);
    refusals += !ok;
    differences += ok && back != v;
  }
  CHECK(refusals > 0);
  for (uint64_t bit = 0; bit < stream.size() * 8; bit += 5) {
    std::vector<uint8_t> flipped(stream.view().data(), stream.view().data() + stream.size());
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    FakeEthosUCompute model;
    std::vector<int16_t> back;
    const bool ok = model.mlw_decode(flipped.data(), flipped.size(), &back);
    refusals += !ok;
    differences += ok && back != v;
  }
  CHECK(differences + refusals > 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------- K3 blocks

void test_blocks() {
  for (Kind kind : {Kind::U55, Kind::U65, Kind::U85}) {
    const Identity id = identity_of(kind);
    const uint32_t banks = id.product == Product::U85 ? 0 : id.shram_kib / id.cores;   // 1 KiB banks (11.3)
    struct Case {
      OperationKind kind;
      uint32_t oh, ow, od, id, k, s;
    } cases[] = {{OperationKind::Convolution, 16, 16, 32, 16, 3, 1}, {OperationKind::Convolution, 7, 7, 200, 300, 1, 1},
                 {OperationKind::Convolution, 1, 1, 8, 8, 1, 1},     {OperationKind::Depthwise, 32, 32, 64, 64, 3, 2},
                 {OperationKind::Pooling, 8, 8, 16, 16, 3, 1},       {OperationKind::Elementwise, 20, 20, 48, 48, 1, 1}};
    for (const Case& c : cases) {
      BlockProblem p;
      p.kind = c.kind;
      p.ofm_height = c.oh;
      p.ofm_width = c.ow;
      p.ofm_depth = c.od;
      p.ifm_depth = c.id;
      p.kernel_height = p.kernel_width = c.k;
      p.stride_x = p.stride_y = c.s;
      p.ifm2_tensor = c.kind == OperationKind::Elementwise;
      BlockConfig b;
      const BlockError e = choose_block(id, p, &b);
      CHECK(e == BlockError::None);
      if (e != BlockError::None) {
        printf("  block %s kind %d: %s\n", kind_name(kind), int(c.kind), block_error_name(e));
        continue;
      }
      CHECK(b.ofm_width > 0 && b.ofm_height > 0 && b.ofm_depth > 0);
      if (id.product != Product::U85) {
        // 11.3: IFM2_IB_START <= IFM_IB_END <= AB_START <= banks.
        CHECK(b.ib_end <= b.ab_start && b.ab_start <= banks);
        if (p.ifm2_tensor) CHECK(b.ifm2_ib_start <= b.ib_end && b.ifm2_ib_start > 0);
      } else {
        CHECK(b.ublock_depth == 8 || b.ublock_depth == 16);
        CHECK(b.ofm_depth % b.ublock_depth == 0 && b.ofm_width % b.ublock_width == 0 && b.ofm_height % b.ublock_height == 0);
        if (c.kind == OperationKind::Convolution) CHECK(b.ifm_block_depth == 16 || b.ifm_block_depth == 32 || b.ifm_block_depth == 64);
      }
    }
  }
  CHECK(ifm_rows_needed(4, 2, 3, false) == 9 && ifm_rows_needed(1, 1, 1, false) == 1);
  CHECK(choose_part_kernel(3, 9) && !choose_part_kernel(256, 1));
}

// ---------------------------------------------------------------------------------------------------------------------- end to end on the board

struct Rig {
  explicit Rig(Kind kind) : board(kind) {
    board.npu.compute = &model;
    if (device.start(board.config()) != EthosUDevice::StartError::None) abort();
    board.npu.compute_macs = device.identity().macs();
    board.npu.compute_shram_bytes = uint32_t{device.identity().shram_kib} * 1024 / device.identity().cores;
  }
  ~Rig() { device.stop(); }
  driver::DmaBuffer buffer(uint64_t bytes) {
    driver::DmaBuffer b;
    if (allocate_region_buffer(board.arena, board.product(), bytes < 64 ? 64 : bytes, b) != MemoryError::None) abort();
    return b;
  }
  bool run(const List<uint32_t>& words, const driver::DmaBuffer* r0, const driver::DmaBuffer* r1) {
    const std::vector<uint8_t> bytes = FakeEthosUBoard::bytes_of(words);
    EthosUJob job;
    job.stream = ConstByteView(bytes.data(), bytes.size());
    job.regions[0] = r0;
    job.regions[1] = r1;
    EthosUJobHandle handle;
    EthosUSubmitDetail detail;
    const JobError error = device.submit(job, &handle, &detail);
    if (error != JobError::None) {
      printf("  submit: %s (%s at word %u code 0x%x, %s)\n", job_error_name(error), stream_error_name(detail.check.error), detail.check.word,
             detail.check.code, submit_error_name(detail.regions));
      return false;
    }
    if (device.wait(handle, kWait) != driver::FenceStatus::Done) return false;
    return device.job_failure(handle) == JobFailure::None;
  }
  FakeEthosUBoard board;
  FakeEthosUCompute model;
  EthosUDevice device;
};

bool compare(const char* what, ArrayView<const uint8_t> got, const std::vector<uint8_t>& want) {
  uint32_t worst = 0, at = 0;
  for (uint64_t i = 0; i < want.size(); ++i) {
    const uint32_t d = got[i] > want[i] ? got[i] - want[i] : want[i] - got[i];
    if (d > worst) {
      worst = d;
      at = uint32_t(i);
    }
  }
  if (worst > 1) printf("  %s: element %u is %u, the reference %u\n", what, at, got[at], want[at]);
  return worst <= 1;
}

struct ConvCase {
  const char* name;
  NpuConvolutionKind kind;
  uint32_t ih, iw, ic, oc, kh, kw, sy, sx, pt, pb, pl, pr;
};

void run_convolution(Kind kind, const ConvCase& cc, uint64_t seed) {
  Rig rig(kind);
  const Identity& id = rig.device.identity();
  NpuConvolution c;
  c.kind = cc.kind;
  c.input_height = cc.ih;
  c.input_width = cc.iw;
  c.input_channels = cc.ic;
  c.output_channels = cc.kind == NpuConvolutionKind::Standard ? cc.oc : cc.ic;
  c.kernel_height = cc.kh;
  c.kernel_width = cc.kw;
  c.stride_y = cc.sy;
  c.stride_x = cc.sx;
  c.pad_top = cc.pt;
  c.pad_bottom = cc.pb;
  c.pad_left = cc.pl;
  c.pad_right = cc.pr;
  c.output_height = (cc.ih + cc.pt + cc.pb - cc.kh) / cc.sy + 1;
  c.output_width = (cc.iw + cc.pl + cc.pr - cc.kw) / cc.sx + 1;
  c.input = NpuQuantization{bits_of(0.05f), 118};
  c.weights_quantization = NpuQuantization{bits_of(0.004f), 131};
  c.output = NpuQuantization{cc.kind == NpuConvolutionKind::AveragePool ? bits_of(0.04f) : bits_of(0.07f), 97};
  Rng rng{seed};
  std::vector<uint8_t> input(uint64_t{cc.ih} * cc.iw * cc.ic), weights, output;
  for (uint8_t& b : input) b = uint8_t(rng.next());
  std::vector<int32_t> bias;
  if (cc.kind != NpuConvolutionKind::AveragePool) {
    weights.resize(uint64_t{c.output_channels} * cc.kh * cc.kw * (cc.kind == NpuConvolutionKind::Standard ? cc.ic : 1));
    for (uint8_t& b : weights) b = uint8_t(rng.next());
    for (uint32_t o = 0; o < c.output_channels; ++o) bias.push_back(int32_t(rng.next() % 4001) - 2000);
    c.weights = ArrayView<const uint8_t>(weights.data(), weights.size());
    c.bias = ArrayView<const int32_t>(bias.data(), bias.size());
  }
  output.resize(uint64_t{c.output_height} * c.output_width * c.output_channels);
  CHECK(quantized::convolve(c, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(output.data(), output.size())));

  ConvolutionPlan plan(rig.board.arena);
  Placement placement;
  placement.ifm_base = 0;
  placement.ofm_base = (input.size() + 63) / 64 * 64;
  const CompileError e = plan_convolution(id, c, placement, &plan);
  if (e != CompileError::None) {
    printf("  %s %s: plan: %s\n", kind_name(kind), cc.name, compile_error_name(e));
    CHECK(e == CompileError::None);
    return;
  }
  driver::DmaBuffer coefficients = rig.buffer(plan.coefficients.size());
  driver::DmaBuffer io = rig.buffer(placement.ofm_base + plan.ofm_bytes);
  for (uint64_t i = 0; i < plan.coefficients.size(); ++i) coefficients.view()[i] = plan.coefficients.view()[i];
  for (uint64_t i = 0; i < input.size(); ++i) io.view()[i] = input[i];
  List<uint32_t> words(rig.board.arena);
  EthosUStreamBuilder builder(id, words);
  CHECK(builder.compute(plan.op) == CompileError::None);
  CHECK(builder.finish() == CompileError::None);
  const uint32_t computed = rig.board.npu.computed();
  const bool ran = rig.run(words, plan.coefficients.size() ? &coefficients : nullptr, &io);
  CHECK(ran);
  CHECK(rig.board.npu.computed() == computed + 1);
  for (const std::string& n : rig.model.notes) printf("  %s %s: model: %s\n", kind_name(kind), cc.name, n.c_str());
  CHECK(rig.model.notes.empty());
  char what[96];
  snprintf(what, sizeof(what), "%s %s", kind_name(kind), cc.name);
  CHECK(compare(what, ArrayView<const uint8_t>(io.view().data() + placement.ofm_base, output.size()), output));
  CHECK(rig.board.npu.violations().empty());
}

void test_convolutions() {
  const ConvCase cases[] = {
      {"conv 3x3 pad 1", NpuConvolutionKind::Standard, 8, 8, 16, 24, 3, 3, 1, 1, 1, 1, 1, 1},
      {"conv 1x1", NpuConvolutionKind::Standard, 5, 7, 40, 9, 1, 1, 1, 1, 0, 0, 0, 0},
      {"conv 3x3 stride 2", NpuConvolutionKind::Standard, 9, 9, 8, 16, 3, 3, 2, 2, 1, 1, 1, 1},
      {"conv 5x5 rgb (part-kernel)", NpuConvolutionKind::Standard, 12, 12, 3, 8, 5, 5, 1, 1, 2, 2, 2, 2},
      {"conv 3x3 stride 2 leftover", NpuConvolutionKind::Standard, 6, 6, 4, 4, 3, 3, 2, 2, 0, 1, 0, 1},
      {"conv 2x3 asymmetric", NpuConvolutionKind::Standard, 7, 6, 20, 33, 2, 3, 1, 2, 1, 0, 0, 1},
      {"depthwise 3x3", NpuConvolutionKind::Depthwise, 10, 10, 24, 0, 3, 3, 1, 1, 1, 1, 1, 1},
      {"depthwise 5x5 stride 2", NpuConvolutionKind::Depthwise, 11, 11, 17, 0, 5, 5, 2, 2, 2, 2, 2, 2},
      {"average 3x3 (pool)", NpuConvolutionKind::AveragePool, 8, 8, 16, 0, 3, 3, 1, 1, 1, 1, 1, 1},
      {"average 2x2 stride 2 (pool)", NpuConvolutionKind::AveragePool, 8, 8, 5, 0, 2, 2, 2, 2, 0, 0, 0, 0},
      {"average 9x9 padded (depthwise)", NpuConvolutionKind::AveragePool, 9, 9, 8, 0, 9, 9, 1, 1, 4, 4, 4, 4},
  };
  uint64_t seed = 100;
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    for (const ConvCase& c : cases) run_convolution(kind, c, ++seed);
  }
}

void test_addition() {
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    struct Q {
      float a, b, out;
      uint8_t za, zb, zo;
    } qs[] = {{0.02f, 0.05f, 0.06f, 128, 100, 120}, {0.05f, 0.02f, 0.03f, 10, 200, 128}, {0.04f, 0.04f, 0.04f, 128, 128, 128}};
    for (const Q& q : qs) {
      Rig rig(kind);
      const Identity& id = rig.device.identity();
      const uint32_t h = 5, w = 6, d = 19, n = h * w * d;
      std::vector<uint8_t> a(n), b(n), want(n);
      Rng rng{uint64_t(q.za) * 7 + uint64_t(kind)};
      for (uint32_t i = 0; i < n; ++i) {
        a[i] = uint8_t(rng.next());
        b[i] = uint8_t(rng.next());
      }
      const NpuQuantization qa{bits_of(q.a), q.za}, qb{bits_of(q.b), q.zb}, qo{bits_of(q.out), q.zo};
      CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(want.data(), n), qo));
      Placement placement;
      placement.ifm_base = 0;
      placement.ifm2_base = 640;
      placement.ofm_base = 1280;
      ComputeOp op;
      CHECK(plan_addition(id, h, w, d, qa, qb, qo, placement, &op) == CompileError::None);
      driver::DmaBuffer io = rig.buffer(2048);
      for (uint32_t i = 0; i < n; ++i) {
        io.view()[i] = a[i];
        io.view()[640 + i] = b[i];
      }
      List<uint32_t> words(rig.board.arena);
      EthosUStreamBuilder builder(id, words);
      CHECK(builder.compute(op) == CompileError::None && builder.finish() == CompileError::None);
      CHECK(rig.run(words, nullptr, &io));
      CHECK(rig.board.npu.computed() == 1);
      char what[64];
      snprintf(what, sizeof(what), "%s add %.2f+%.2f", kind_name(kind), double(q.a), double(q.b));
      CHECK(compare(what, ArrayView<const uint8_t>(io.view().data() + 1280, n), want));
      for (const std::string& note : rig.model.notes) printf("  %s: model: %s\n", what, note.c_str());
    }
  }
}

// Pooling modes the planners do not use on their own: MAX (multiplier 1, shift 0, Formats 5.2) and a copy (a 1x1 average with copy_scale), by hand.
void test_pool_modes() {
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    for (int copy = 0; copy < 2; ++copy) {
      Rig rig(kind);
      const Identity& id = rig.device.identity();
      const uint32_t h = 6, w = 7, d = 16, k = copy ? 1 : 3, oh = h - k + 1, ow = w - k + 1;
      ComputeOp op;
      op.kind = OperationKind::Pooling;
      op.pool_mode = copy ? PoolMode::Average : PoolMode::Max;
      op.ifm = packed_map(MapFormat::Nhwc, 1, 0, h, w, d, ElementType::U8, 77);
      op.ofm = packed_map(MapFormat::Nhwc, 1, 1024, oh, ow, d, ElementType::U8, 77);
      op.kernel_height = op.kernel_width = k;
      op.round = id.product == Product::U85 ? RoundMode::Symmetric : RoundMode::Natural;
      if (copy) {
        CHECK(copy_scale(id.product, bits_of(0.3f), bits_of(0.3f), &op.ofm_scale));
      } else {
        op.ofm_scale = ScalePair{1, 0};
      }
      BlockProblem p;
      p.kind = OperationKind::Pooling;
      p.ofm_height = oh;
      p.ofm_width = ow;
      p.ofm_depth = d;
      p.ifm_depth = d;
      p.kernel_height = p.kernel_width = k;
      CHECK(choose_block(id, p, &op.block) == BlockError::None);
      driver::DmaBuffer io = rig.buffer(2048);
      Rng rng{uint64_t(kind) * 3 + uint64_t(copy)};
      for (uint32_t i = 0; i < h * w * d; ++i) io.view()[i] = uint8_t(rng.next());
      List<uint32_t> words(rig.board.arena);
      EthosUStreamBuilder builder(id, words);
      CHECK(builder.compute(op) == CompileError::None && builder.finish() == CompileError::None);
      CHECK(rig.run(words, nullptr, &io));
      bool same = true;
      for (uint32_t y = 0; y < oh; ++y)
        for (uint32_t x = 0; x < ow; ++x)
          for (uint32_t c = 0; c < d; ++c) {
            uint32_t best = 0;
            for (uint32_t ky = 0; ky < k; ++ky)
              for (uint32_t kx = 0; kx < k; ++kx) {
                const uint32_t v = io.view()[((y + ky) * w + x + kx) * d + c];
                best = v > best ? v : best;
              }
            same &= io.view()[1024 + (y * ow + x) * d + c] == best;
          }
      if (!same) printf("  %s %s: wrong\n", kind_name(kind), copy ? "copy" : "max pool");
      CHECK(same);
    }
  }
}

// Two operations in one stream: a convolution, then an addition of its output and another tensor; then an operation that overwrites the
// first one's input (KERNEL_WAIT).
void test_chain() {
  for (Kind kind : {Kind::U65, Kind::U85}) {
    Rig rig(kind);
    const Identity& id = rig.device.identity();
    NpuConvolution c;
    c.input_height = c.input_width = 6;
    c.input_channels = 8;
    c.output_height = c.output_width = 6;
    c.output_channels = 16;
    c.kernel_height = c.kernel_width = 1;
    c.input = NpuQuantization{bits_of(0.05f), 120};
    c.weights_quantization = NpuQuantization{bits_of(0.01f), 128};
    c.output = NpuQuantization{bits_of(0.08f), 110};
    std::vector<uint8_t> input(6 * 6 * 8), weights(16 * 8), other(6 * 6 * 16), conv_out(6 * 6 * 16), want(6 * 6 * 16);
    Rng rng{55};
    for (uint8_t& v : input) v = uint8_t(rng.next());
    for (uint8_t& v : weights) v = uint8_t(rng.next());
    for (uint8_t& v : other) v = uint8_t(rng.next());
    c.weights = ArrayView<const uint8_t>(weights.data(), weights.size());
    CHECK(quantized::convolve(c, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(conv_out.data(), conv_out.size())));
    const NpuQuantization qo{bits_of(0.1f), 128};
    CHECK(quantized::add(ArrayView<const uint8_t>(conv_out.data(), conv_out.size()), c.output, ArrayView<const uint8_t>(other.data(), other.size()),
                         NpuQuantization{bits_of(0.03f), 90}, ArrayView<uint8_t>(want.data(), want.size()), qo));
    // IO: input at 0, conv output at 512, other at 1152, sum at 1792.
    Placement p1;
    p1.ifm_base = 0;
    p1.ofm_base = 512;
    ConvolutionPlan plan(rig.board.arena);
    CHECK(plan_convolution(id, c, p1, &plan) == CompileError::None);
    Placement p2;
    p2.ifm_base = 512;
    p2.ifm2_base = 1152;
    p2.ofm_base = 1792;
    ComputeOp add;
    CHECK(plan_addition(id, 6, 6, 16, c.output, NpuQuantization{bits_of(0.03f), 90}, qo, p2, &add) == CompileError::None);
    driver::DmaBuffer coefficients = rig.buffer(plan.coefficients.size());
    for (uint64_t i = 0; i < plan.coefficients.size(); ++i) coefficients.view()[i] = plan.coefficients.view()[i];
    driver::DmaBuffer io = rig.buffer(4096);
    for (uint64_t i = 0; i < input.size(); ++i) io.view()[i] = input[i];
    for (uint64_t i = 0; i < other.size(); ++i) io.view()[1152 + i] = other[i];
    List<uint32_t> words(rig.board.arena);
    EthosUStreamBuilder builder(id, words);
    CHECK(builder.compute(plan.op) == CompileError::None);
    CHECK(builder.last_blockdep() == 0);   // nothing before it
    CHECK(builder.compute(add) == CompileError::None);
    // The addition reads the convolution's output block by block: BLOCKDEP from 11.6 with the same shapes; never more than the device allows.
    const uint32_t expected = block_dependency(id.product, &plan.op, add);
    CHECK(builder.last_blockdep() == expected && expected <= (id.product == Product::U85 ? 7u : 3u));
    CHECK(builder.last_kernel_wait() < 0);   // the producer's OFM is BLOCKDEP's to order
    // A third operation that overwrites the convolution's input: it must wait for the convolution (one operation after it: KERNEL_WAIT 1, clamped).
    Placement p3;
    p3.ifm_base = 1792;
    p3.ifm2_base = 1152;
    p3.ofm_base = 0;
    ComputeOp third;
    CHECK(plan_addition(id, 6, 6, 8, qo, NpuQuantization{bits_of(0.03f), 90}, qo, p3, &third) == CompileError::None);
    CHECK(builder.compute(third) == CompileError::None);
    CHECK(builder.last_kernel_wait() >= 0);
    CHECK(builder.finish() == CompileError::None);
    CHECK(builder.finish() == CompileError::Stream);   // only once
    CHECK(builder.compute(add) == CompileError::Stream);
    CHECK(rig.run(words, &coefficients, &io));
    CHECK(rig.board.npu.computed() == 3);
    char what[48];
    snprintf(what, sizeof(what), "%s chain", kind_name(kind));
    // The third operation overwrote [0, 288): compare the sum it read before.
    CHECK(compare(what, ArrayView<const uint8_t>(io.view().data() + 1792, want.size()), want));
  }
  // BLOCKDEP by hand (11.6): independent maps -> the maximum; overlapping but at a different start -> 0; a differently shaped consumer -> 0.
  ComputeOp a, b;
  a.kind = b.kind = OperationKind::Elementwise;
  a.ifm2_tensor = b.ifm2_tensor = true;
  a.ofm = packed_map(MapFormat::Nhwc, 1, 0, 4, 4, 16, ElementType::U8, 0);
  a.block.ofm_height = a.block.ofm_width = 2;
  a.block.ofm_depth = 16;
  b.block = a.block;
  b.ifm = packed_map(MapFormat::Nhwc, 1, 4096, 4, 4, 16, ElementType::U8, 0);
  b.ifm2 = packed_map(MapFormat::Nhwc, 1, 8192, 4, 4, 16, ElementType::U8, 0);
  b.ofm = packed_map(MapFormat::Nhwc, 1, 12288, 4, 4, 16, ElementType::U8, 0);
  CHECK(block_dependency(Product::U65, &a, b) == 3 && block_dependency(Product::U85, &a, b) == 7);
  CHECK(block_dependency(Product::U65, nullptr, b) == 0);
  b.ifm.base[0] = 16;
  CHECK(block_dependency(Product::U65, &a, b) == 0);
  b.ifm = packed_map(MapFormat::Nhwc, 1, 0, 4, 4, 16, ElementType::U8, 0);
  // Same shape and blocks: B's first block reads A's first block, which is 3 blocks before A's last of 4: BLOCKDEP 3.
  CHECK(block_dependency(Product::U65, &a, b) == 3);
  b.ifm = packed_map(MapFormat::Nhwc, 1, 0, 4, 2, 16, ElementType::U8, 0);
  CHECK(block_dependency(Product::U65, &a, b) == 0);
}

// 2D/3D DMA through the model, and a LUT load to internal memory.
void test_dma_modes() {
  for (Kind kind : {Kind::U65, Kind::U85}) {
    Rig rig(kind);
    driver::DmaBuffer src = rig.buffer(4096), dst = rig.buffer(4096);
    for (uint32_t i = 0; i < 4096; ++i) src.view()[i] = uint8_t(i * 13 + 5);
    List<uint32_t> words(rig.board.arena);
    EthosUStreamWriter w(words, rig.board.product());
    const bool u85 = kind == Kind::U85;
    // 3 planes of 4 rows of 16 bytes: source rows 32 apart, planes 256 apart; U85 destination packed (rows 16, planes 64).
    w.set(cmd::kNpuSetDma0SrcRegion, uint16_t(0 | (2u << 9)));
    w.address(cmd::kNpuSetDma0Src, 16);
    w.set(cmd::kNpuSetDma0DstRegion, uint16_t(1 | (u85 ? 0u : 2u << 9)));
    w.address(cmd::kNpuSetDma0Dst, 64);
    w.set(cmd::kNpuSetDma0Size0, 4);
    w.set(cmd::kNpuSetDma0Size1, 3);
    w.address(cmd::kNpuSetDma0Len, 16);
    if (u85) {
      w.address(cmd::kNpuSetDma0SrcStride0, 32);
      w.address(cmd::kNpuSetDma0SrcStride1, 256);
      w.address(cmd::kNpuSetDma0DstStride0, 16);
      w.address(cmd::kNpuSetDma0DstStride1, 64);
    } else {
      // U65: skip0 after each row, skip1 after each plane, on both sides (stride_mode 2 on both): the destination gets the same gaps.
      w.address(cmd::kNpuSetDma0Skip0, 16);
      w.address(cmd::kNpuSetDma0Skip1, 128);
    }
    w.op(cmd::kNpuOpDmaStart, 0);
    w.op(cmd::kNpuOpDmaWait, 0);
    w.stop();
    CHECK(w.error() == WriterError::None);
    CHECK(rig.run(words, &src, &dst));
    CHECK(rig.board.npu.computed() == 1 && rig.board.npu.unmodelled_dma() == 0);
    bool same = true;
    for (uint32_t p = 0; p < 3; ++p)
      for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t k = 0; k < 16; ++k) {
          const uint64_t from = 16 + p * (u85 ? 256 : 4 * 32 + 128) + r * 32 + k;
          const uint64_t to = 64 + (u85 ? p * 64 + r * 16 : p * (4 * 32 + 128) + r * 32) + k;
          same &= dst.view()[to] == src.view()[from];
        }
    CHECK(same);
    CHECK(dst.view()[63] == 0);
  }
  // A LUT load (internal destination, 11.5): through the builder.
  for (Kind kind : {Kind::U65, Kind::U85}) {
    Rig rig(kind);
    const Identity& id = rig.device.identity();
    driver::DmaBuffer table = rig.buffer(256);
    for (uint32_t i = 0; i < 256; ++i) table.view()[i] = uint8_t(255 - i);
    List<uint32_t> words(rig.board.arena);
    EthosUStreamBuilder builder(id, words);
    DmaOp d;
    d.src_region = 0;
    d.src = 0;
    d.dst_internal = true;
    d.dst = kind == Kind::U85 ? 0 : rig.board.npu.compute_shram_bytes - 2048;
    d.length = 256;
    CHECK(builder.dma(d) == CompileError::None && builder.finish() == CompileError::None);
    CHECK(rig.run(words, &table, nullptr));
    CHECK(rig.model.lut[0] == 255 && rig.model.lut[255] == 0);
  }
}

void test_failures() {
  const Identity id = identity_of(Kind::U65);
  DmaArena& arena = g_arena;
  NpuConvolution c;
  c.input_height = c.input_width = 4;
  c.input_channels = 4;
  c.output_height = c.output_width = 4;
  c.output_channels = 4;
  c.kernel_height = c.kernel_width = 1;
  c.input = c.weights_quantization = c.output = NpuQuantization{bits_of(0.1f), 0};
  std::vector<uint8_t> w(16, 1);
  c.weights = ArrayView<const uint8_t>(w.data(), w.size());
  ConvolutionPlan plan(arena);
  Placement placement;
  CHECK(plan_convolution(id, c, placement, &plan) == CompileError::None);
  NpuConvolution bad = c;
  bad.output_width = 3;   // does not match the shape
  CHECK(plan_convolution(id, bad, placement, &plan) == CompileError::BadDescription);
  NpuConvolution wide = c;
  wide.stride_x = 4;
  wide.output_width = 1;
  CHECK(plan_convolution(id, wide, placement, &plan) == CompileError::Unsupported);
  NpuConvolution tall = c;
  tall.input_height = 70;
  tall.kernel_height = 65;
  tall.output_height = 6;
  std::vector<uint8_t> tw(4 * 65 * 4, 1);
  tall.weights = ArrayView<const uint8_t>(tw.data(), tw.size());
  CHECK(plan_convolution(id, tall, placement, &plan) == CompileError::Unsupported);   // kernel height above 64
  Placement misaligned;
  misaligned.coefficient_base = 8;
  CHECK(plan_convolution(id, c, misaligned, &plan) == CompileError::BadMap);
  NpuConvolution tiny = c;
  tiny.output = NpuQuantization{bits_of(1e-30f), 0};   // a scale far too large to represent
  CHECK(plan_convolution(id, tiny, placement, &plan) == CompileError::Scale);
  ComputeOp op;
  CHECK(plan_addition(id, 0, 4, 4, c.input, c.input, c.input, placement, &op) == CompileError::BadDescription);
  CHECK(plan_addition(id, 4, 4, 4, NpuQuantization{bits_of(1e30f), 0}, c.input, NpuQuantization{bits_of(1e-30f), 0}, placement, &op) == CompileError::Scale);
  Placement odd;
  odd.ifm2_base = 3;
  CHECK(plan_addition(id, 4, 4, 4, c.input, c.input, c.input, odd, &op) == CompileError::None);   // NHWC 8-bit: any byte
  // The builder: a map the device cannot address; an elementwise operation without a tensor second operand.
  List<uint32_t> words(arena);
  EthosUStreamBuilder builder(id, words);
  ComputeOp broken = plan.op;
  broken.ifm.depth = 0;
  CHECK(builder.compute(broken) == CompileError::BadMap);
  ComputeOp scalar = op;
  scalar.ifm2_tensor = false;
  CHECK(builder.compute(scalar) == CompileError::Unsupported);
  CHECK(strcmp(compile_error_name(CompileError::NoBlock), "?") != 0);
}

}  // namespace

int main() {
  test_scales();
  test_feature_maps();
  test_records();
  test_weight_order();
  test_mlw();
  test_blocks();
  test_convolutions();
  test_addition();
  test_pool_modes();
  test_chain();
  test_dma_modes();
  test_failures();
  if (g_failed) {
    printf("EthosUCompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosUCompilerTest: all passed\n");
  return 0;
}
