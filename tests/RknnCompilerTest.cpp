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

// Host test of the RKNN compiler (src/Hardware/NeuralProcessingUnit/Rockchip/Rknn: RknnQuant, RknnLayout, RknnRegcmd, RknnCompiler) against values worked
// out by hand from docs/Hardware/Rockchip/RknnNpu.md, and against slow references written here from the same sections.
//   g++ ... tests/RknnCompilerTest.cpp tests/KernelStubs.cpp src/Hardware/NeuralProcessingUnit/Rockchip/Rknn/Rknn{Quant,Layout,Regcmd,Compiler}.cpp
//       src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp src/Emulation/SoftFloat.cpp
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCompiler.hpp"

using namespace hardware;
using namespace hardware::rknn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x9E3779B97F4A7C15ull;
uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}
uint32_t rnd(uint32_t low, uint32_t high) { return low + rnd() % (high - low + 1); }
uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float float_of(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
TensorInfo tensor(uint32_t h, uint32_t w, uint32_t c, uint8_t zp, float scale) { return TensorInfo{h, w, c, zp, bits_of(scale)}; }
ConstByteView view_of(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
ByteView view_of(std::vector<uint8_t>& v) { return ByteView(v.data(), v.size()); }

// The value written to `offset` (the n-th write of it), or a marker.
constexpr uint64_t kAbsent = ~uint64_t{0};
uint64_t value_of(const List<uint64_t>& list, uint16_t offset, uint32_t nth = 0) {
  for (uint64_t i = 0; i + kRegcmdTailWords < list.count(); ++i) {
    const Regcmd c = decode_regcmd(list[i]);
    if (c.offset == offset && nth-- == 0) return c.value;
  }
  return kAbsent;
}
std::vector<uint8_t> list_bytes(const List<uint64_t>& list) {
  std::vector<uint8_t> out(list.count() * 8);
  for (uint64_t i = 0; i < list.count(); ++i)
    for (int b = 0; b < 8; ++b) out[i * 8 + b] = static_cast<uint8_t>(list[i] >> (8 * b));
  return out;
}
bool list_checks(const List<uint64_t>& list, RegcmdCheck* check) {
  const std::vector<uint8_t> bytes = list_bytes(list);
  return check_regcmd_list(view_of(bytes), check);
}

struct Conv {
  ConvolutionSpec spec;
  std::vector<uint8_t> weights;
  std::vector<int32_t> bias;
  void bind() {
    spec.weights = ArrayView<const uint8_t>(weights.data(), weights.size());
    spec.bias = ArrayView<const int32_t>(bias.data(), bias.size());
  }
};
Conv make_conv(TensorInfo in, uint32_t out_channels, uint32_t k, uint32_t stride, uint32_t pad_tl, uint32_t pad_br, bool depthwise, uint8_t out_zp = 128, float out_scale = 0.5f) {
  Conv c;
  c.spec.input = in;
  c.spec.depthwise = depthwise;
  c.spec.kernel_height = c.spec.kernel_width = k;
  c.spec.stride_x = c.spec.stride_y = stride;
  c.spec.pad_top = c.spec.pad_left = pad_tl;
  c.spec.pad_bottom = c.spec.pad_right = pad_br;
  c.spec.output = tensor((in.height + pad_tl + pad_br - k) / stride + 1, (in.width + pad_tl + pad_br - k) / stride + 1, out_channels, out_zp, out_scale);
  c.spec.weights_quantization = {bits_of(0.25f), 128};
  c.weights.resize(size_t{k} * k * in.channels * (depthwise ? 1 : out_channels));
  for (uint8_t& w : c.weights) w = static_cast<uint8_t>(rnd());
  c.bias.resize(out_channels);
  for (int32_t& b : c.bias) b = static_cast<int32_t>(rnd() % 2001) - 1000;
  c.bind();
  return c;
}

// The order of the 126 commands of RknnNpu.md 11.2.
std::vector<uint16_t> convolution_order() {
  using namespace reg;
  std::vector<uint16_t> o = {kCnaCbufCon0, kCnaDcompRegnum, kCnaDcompCtrl, kCnaConvCon1, kDpuSPointer, kDpuRdmaRdmaSPointer, kCnaConvCon1, kCnaConvCon2, kCnaConvCon3, kCnaDataSize0,
                             kCnaDataSize1, kCnaDataSize2, kCnaDataSize3, kCnaWeightSize0, kCnaWeightSize1, kCnaWeightSize2, kCnaCbufCon0, kCnaCbufCon1, kCnaCvtCon0, kCnaCvtCon1,
                             kCnaCvtCon2, kCnaCvtCon3, kCnaCvtCon4, kCnaFcCon0, kCnaFcCon1, kCnaPadCon0, kCnaFeatureDataAddr, kCnaFcCon2, kCnaDmaCon0, kCnaDmaCon1,
                             kCnaDmaCon2, kCnaFcDataSize0, kCnaFcDataSize1, kCnaDcompCtrl, kCnaDcompRegnum, kCnaDcompAddr0};
  for (uint16_t i = 0; i < 16; ++i) o.push_back(static_cast<uint16_t>(0x1140 + 4 * i));
  for (uint16_t x : {kCnaCvtCon5, kCnaPadCon1, kCoreMiscCfg, kCoreDataoutSize0, kCoreDataoutSize1, kCoreClipTruncate, uint16_t{0x3030}, kDpuFeatureModeCfg, kDpuDataFormat, kDpuOffsetPend,
                     kDpuDstBaseAddr, kDpuDstSurfStride, kDpuDataCubeWidth, kDpuDataCubeHeight, kDpuDataCubeNotchAddr, kDpuDataCubeChannel, kDpuBsCfg, kDpuBsAluCfg, kDpuBsMulCfg,
                     kDpuBsReluxCmpValue, kDpuBsOwCfg, kDpuBsOwOp, kDpuWdmaSize0, kDpuWdmaSize1, kDpuBnCfg, kDpuBnAluCfg, kDpuBnMulCfg, kDpuBnReluxCmpValue, kDpuEwCfg,
                     kDpuEwCvtOffsetValue, kDpuEwCvtScaleValue, kDpuEwReluxCmpValue, kDpuOutCvtOffset, kDpuOutCvtScale, kDpuOutCvtShift})
    o.push_back(x);
  for (uint16_t i = 0; i < 8; ++i) o.push_back(static_cast<uint16_t>(0x4090 + 4 * i));
  o.push_back(kDpuSurfaceAdd);
  o.push_back(0x40C4);
  for (uint16_t i = 0; i < 12; ++i) o.push_back(static_cast<uint16_t>(0x4100 + 4 * i));
  for (uint16_t x : {kDpuRdmaRdmaDataCubeWidth, kDpuRdmaRdmaDataCubeHeight, kDpuRdmaRdmaDataCubeChannel, kDpuRdmaRdmaSrcBaseAddr, kDpuRdmaRdmaBrdmaCfg, kDpuRdmaRdmaBsBaseAddr,
                     kDpuRdmaRdmaNrdmaCfg, kDpuRdmaRdmaBnBaseAddr, kDpuRdmaRdmaErdmaCfg, kDpuRdmaRdmaEwBaseAddr, kDpuRdmaRdmaEwSurfStride, kDpuRdmaRdmaFeatureModeCfg, kDpuRdmaRdmaSrcDmaCfg,
                     kDpuRdmaRdmaSurfNotch, kDpuRdmaRdmaPadCfg, kDpuRdmaRdmaWeight, kDpuRdmaRdmaEwSurfNotch})
    o.push_back(x);
  return o;
}
uint16_t target_of_offset(uint16_t offset) {
  return offset < 0x3000 ? 0x0201 : offset < 0x4000 ? 0x0801 : offset < 0x5000 ? 0x1001 : 0x2001;
}

void check_order_and_tail(const List<uint64_t>& list, uint32_t enable) {
  static const std::vector<uint16_t> order = convolution_order();
  CHECK(order.size() == 126 && list.count() == kConvolutionTaskWords);
  if (list.count() != kConvolutionTaskWords) return;
  for (size_t i = 0; i < order.size(); ++i) {
    const Regcmd c = decode_regcmd(list[i]);
    if (c.offset != order[i] || c.target != target_of_offset(order[i])) {
      printf("FAILED: command %zu is target 0x%04x offset 0x%04x, expected 0x%04x 0x%04x\n", i + 1, c.target, c.offset, target_of_offset(order[i]), order[i]);
      ++g_failed;
    }
  }
  CHECK_EQ(list[126], 0);
  CHECK_EQ(list[127], 0x0101000000000014ull);
  CHECK_EQ(list[128], 0x0041000000000000ull);
  CHECK_EQ(list[129], 0x0081000000000008ull | (uint64_t{enable} << 16));
}

const ConvolutionAddresses kAddr{0x10000000, 0x20000000, 0x30000000, 0x40000000, 0x50000000};

// --- command words and the checker

void test_regcmd_words() {
  CHECK_EQ(encode_regcmd(0x1001, 0x4040, 0x00020150), 0x1001000201504040ull);
  const Regcmd c = decode_regcmd(0x0081'0000'007F'0008ull);   // the TRM's "enable everything" word
  CHECK(c.target == 0x0081 && c.offset == 0x0008 && c.value == 0x7F);
  CHECK_EQ(fetch_amount(130), 64);
  CHECK_EQ(fetch_amount(131072), 65535);
  CHECK_EQ(fetch_amount(1), 0);
  CHECK_EQ(fetch_amount(73), 36);
  CHECK_EQ(chained_fetch_amount(130), 64);   // align(63, 2)
  CHECK_EQ(chained_fetch_amount(73), 34);    // align(34, 2)
  CHECK_EQ(chained_fetch_amount(8), 2);
  CHECK(std::string(register_name(0x4040)) == "DPU_BS_CFG" && std::string(register_name(0x3030)) == "CORE_UNNAMED_3030" && register_name(0x4041) == nullptr && register_name(0xFFFF) == nullptr);
  CHECK(block_of_target(0x1001) && block_of_target(0x1001)->block == reg::Block::Dpu && block_of_target(0x1000)->block == reg::Block::Dpu && block_of_target(0x0041) == nullptr &&
        block_of_target(0x0001) == nullptr);
  FixedString<96> text;
  format_regcmd(0x1001000201504040ull, text);
  CHECK(std::string(text.c_str()) == "DPU DPU_BS_CFG = 0x00020150");
  format_regcmd(0x0041000000000000ull, text);
  CHECK(std::string(text.c_str()) == "word 0x0041000000000000");
  format_regcmd(0x1001000000001040ull, text);   // a CNA offset with the DPU target
  CHECK(std::string(text.c_str()) == "word 0x1001000000001040");
  for (int e = 0; e < 6; ++e) CHECK(regcmd_error_name(static_cast<RegcmdError>(e)) != nullptr);
}

bool offset_in_block(uint16_t target, uint16_t offset) {
  const reg::BlockInfo* block = block_of_target(target);
  if (!block) return false;
  for (const reg::RegisterName& r : reg::kRegisterNames)
    if (r.offset == offset && r.block == block->block) return true;
  return false;
}

// Every prefix and every single-bit flip of a good list.
void fuzz_list(const List<uint64_t>& list, const char* what) {
  const std::vector<uint8_t> good = list_bytes(list);
  RegcmdCheck check;
  CHECK(check_regcmd_list(view_of(good), &check) && check.error == RegcmdError::None && check.words == list.count());
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + length);   // (its own allocation: a read past the end is caught)
    CHECK(!check_regcmd_list(view_of(cut), &check) && check.error != RegcmdError::None);
  }
  const size_t words = list.count(), body = words - 4;
  uint64_t accepted = 0, flips = 0;
  for (size_t word = 0; word < words; ++word) {
    const Regcmd original = decode_regcmd(list[word]);
    for (int bit = 0; bit < 64; ++bit) {
      std::vector<uint8_t> flipped = good;
      flipped[word * 8 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const bool ok = check_regcmd_list(view_of(flipped), &check);
      ++flips;
      accepted += ok;
      bool expect;
      if (bit >= 48) {
        expect = false;   // no two targets are one bit apart
      } else if (word < body) {
        expect = bit >= 16 || offset_in_block(original.target, static_cast<uint16_t>(original.offset ^ (1u << bit)));
      } else if (word == words - 1 && bit >= 16) {
        const uint32_t mask = original.value ^ (1u << (bit - 16));
        expect = (mask & ~0x7Du) == 0 && (mask & 8) != 0;
      } else {
        expect = false;   // anything else in the tail of a list that is not chained
      }
      if (ok != expect) {
        printf("FAILED: %s word %zu bit %d: accepted %d, expected %d (%s at %u)\n", what, word, bit, ok, expect, regcmd_error_name(check.error), check.word);
        ++g_failed;
      }
      if (!ok) CHECK(check.error != RegcmdError::None && check.word < words);
    }
  }
  printf("%s: %llu of %llu single-bit flips accepted (value bits, and offsets that name another register of the block)\n", what, (unsigned long long)accepted, (unsigned long long)flips);
}

void test_checker(allocators::IAllocator& allocator) {
  List<uint64_t> list(allocator);
  RegcmdWriter w(list);
  w.emit(reg::kTargetDpu, reg::kDpuSPointer, 0xE);
  w.tail(0x18);
  CHECK(w.ok() && w.words() == 5);
  RegcmdCheck check;
  CHECK(list_checks(list, &check) && check.words == 5 && check.enable_mask == 0x18 && !check.chained && !check.has_destination);
  // Lengths.
  std::vector<uint8_t> bytes = list_bytes(list);
  CHECK(!check_regcmd_list(ConstByteView(), &check) && check.error == RegcmdError::BadLength);
  CHECK(check_regcmd_list(ConstByteView(bytes.data() + 8, 32), &check) && check.words == 4 && check.enable_mask == 0x18);   // a tail alone
  CHECK(!check_regcmd_list(ConstByteView(bytes.data() + 8, 24), &check) && check.error == RegcmdError::BadLength);
  {
    std::vector<uint8_t> huge((size_t{kMostRegcmdWords} + 1) * 8);
    CHECK(!check_regcmd_list(view_of(huge), &check) && check.error == RegcmdError::BadLength);
    // The largest list: all DPU_S_POINTER writes and a tail.
    List<uint64_t> big(allocator);
    RegcmdWriter bw(big);
    for (uint32_t i = 0; i < kMostRegcmdWords - 4; ++i) bw.emit(reg::kTargetDpu, reg::kDpuSPointer, 0xE);
    bw.tail(0x18);
    CHECK(bw.ok() && list_checks(big, &check) && check.words == kMostRegcmdWords);
  }
  // Rules, one at a time.
  auto with = [&](size_t word, uint64_t value) {
    std::vector<uint8_t> b = list_bytes(list);
    for (int i = 0; i < 8; ++i) b[word * 8 + i] = static_cast<uint8_t>(value >> (8 * i));
    const bool ok = check_regcmd_list(view_of(b), &check);
    return ok;
  };
  CHECK(!with(0, encode_regcmd(0x1000, reg::kDpuSPointer, 0xE)) && check.error == RegcmdError::BadTarget && check.word == 0);       // low bit clear
  CHECK(!with(0, encode_regcmd(0x0101, reg::kPcBaseAddress, 0x1000)) && check.error == RegcmdError::BadTarget);                     // the PC before the tail
  CHECK(!with(0, encode_regcmd(0x0041, 0, 0)) && check.error == RegcmdError::BadTarget);                                           // a tail word before the tail
  CHECK(!with(0, encode_regcmd(0x0081, 8, 0x18)) && check.error == RegcmdError::BadTarget);
  CHECK(!with(0, encode_regcmd(0x0301, 0x1004, 0)) && check.error == RegcmdError::BadTarget);
  CHECK(!with(0, encode_regcmd(0x1001, 0x1040, 0)) && check.error == RegcmdError::BadOffset);                                      // another block's register
  CHECK(!with(0, encode_regcmd(0x1001, 0x4018, 0)) && check.error == RegcmdError::BadOffset);                                      // a hole in the block
  CHECK(!with(0, encode_regcmd(0x1001, 0x4130, 0)) && check.error == RegcmdError::BadOffset);                                      // beyond the block
  CHECK(with(0, encode_regcmd(0x0801, 0x3030, 0)) && with(0, encode_regcmd(0x1001, 0x40C4, 0)));                                   // the two unnamed offsets
  CHECK(with(0, encode_regcmd(0x4001, 0x6034, 0x11)) && with(0, encode_regcmd(0x8001, 0x701C, 0x1000)));                           // PPU and PPU_RDMA are blocks too
  CHECK(!with(1, 1) && check.error == RegcmdError::BadTail && check.word == 1);
  CHECK(!with(1, encode_regcmd(0x0101, reg::kPcBaseAddress, 0x1008)) && check.error == RegcmdError::BadTail);                      // not 16-byte aligned
  CHECK(!with(2, encode_regcmd(0x0101, reg::kPcRegisterAmounts, 4)) && check.error == RegcmdError::BadTail && check.word == 2);    // an amount without a next list
  CHECK(!with(2, encode_regcmd(0x0101, reg::kPcTaskCon, 0)) && check.error == RegcmdError::BadTail);
  CHECK(!with(3, encode_regcmd(0x0041, 0, 1)) && check.error == RegcmdError::BadTail && check.word == 3);
  CHECK(!with(4, encode_regcmd(0x0081, 0x10, 0x18)) && check.error == RegcmdError::BadTail && check.word == 4);
  CHECK(!with(4, encode_regcmd(0x0101, 8, 0x18)) && check.error == RegcmdError::BadTail);
  CHECK(!with(4, encode_regcmd(0x0081, 8, 0x05)) && check.error == RegcmdError::BadEnableMask);                                    // no DPU: nothing would interrupt
  CHECK(!with(4, encode_regcmd(0x0081, 8, 0x1A)) && check.error == RegcmdError::BadEnableMask);                                    // the reserved bit
  CHECK(!with(4, encode_regcmd(0x0081, 8, 0x98)) && check.error == RegcmdError::BadEnableMask);
  CHECK(with(4, encode_regcmd(0x0081, 8, 0x7D)) && check.enable_mask == 0x7D);
  // Chaining.
  CHECK(!chain_regcmd_list(list.view(), 0x12345678, 130));   // not aligned
  CHECK(!chain_regcmd_list(list.view(), 0x12345670, 3) && !chain_regcmd_list(list.view(), 0x12345670, kMostRegcmdWords + 1));
  CHECK(!chain_regcmd_list(list.view().first(3), 0x12345670, 130));
  CHECK(chain_regcmd_list(list.view(), 0x12345670, 130));
  CHECK_EQ(list[1], 0x0101'1234'5670'0010ull);
  CHECK_EQ(list[2], 0x0101'0000'0040'0014ull);
  CHECK(list_checks(list, &check) && check.chained && check.next_address == 0x12345670 && check.next_amount == 64);
  CHECK(chain_regcmd_list(list.view(), 0x20, 73) && list_checks(list, &check) && check.next_address == 0x20 && check.next_amount == 34);   // (a chained list can be chained again)
  list[3] = 5;
  CHECK(!chain_regcmd_list(list.view(), 0x40, 130));   // no tail to patch
}

// --- requantization

void test_quant() {
  static const uint32_t kList[] = {0x3A88323F, 0x3C0060DE, 0x3C06022D, 0x3C1642E3, 0x3C1E3F51, 0x3C5C8AA8, 0x3C615E93, 0x3C7326A2,
                                   0x3C783013, 0x3D1748E6, 0x3D282992, 0x3D2E87AE, 0x3D77F5F6, 0x3A9A5956, 0x3CAEBC56};
  for (uint32_t s : kList) CHECK(truncate_bits_for_weight_scale(s) == 1 && truncate_bits_for_weight_scale(s + 1) == 0 && truncate_bits_for_weight_scale(s - 1) == 0);
  CHECK(truncate_bits_for_weight_scale(bits_of(0.25f)) == 0 && truncate_bits_for_weight_scale(0) == 0);
  // The bound rule: |m| may be up to 2^31.
  CHECK(raise_truncate_bits(0, -1000, 1000, 3, 3) == 0);
  CHECK(raise_truncate_bits(1, -1000, 1000, 3, 3) == 1);
  CHECK(raise_truncate_bits(0, 0, (int64_t{1} << 31) - 65025, 1, 1) == 0);         // m = 2^31 exactly
  CHECK(raise_truncate_bits(0, 0, (int64_t{1} << 31) - 65025 + 1, 1, 1) == 1);     // one more
  CHECK(raise_truncate_bits(0, -(int64_t{1} << 33), 0, 1, 1) == 2);
  CHECK(raise_truncate_bits(0, 0, int64_t{1} << 40, 1, 1) == 10);
  CHECK(raise_truncate_bits(0, 0, INT64_MAX / 2, 1, 1) == 31);

  // Hand-worked: ratio 0.25 = 0x3E800000: exponent 125, shift 17, the field 16, scale 0 + 1 with bit 14.
  OutputScale o;
  CHECK(convolution_output_scale(bits_of(0.5f), bits_of(0.25f), {bits_of(0.5f), 128}, 0, &o) == QuantError::None);
  CHECK(o.scale == 0x4001 && o.shift == 16 && o.offset == 0);
  CHECK(convolution_output_scale(bits_of(0.5f), bits_of(0.25f), {bits_of(0.5f), 0}, 1, &o) == QuantError::None && o.shift == 15 && o.offset == 0xFFFFFF80u);
  CHECK(convolution_output_scale(bits_of(0.5f), bits_of(0.25f), {bits_of(0.5f), 255}, 0, &o) == QuantError::None && o.offset == 127);
  // ratio 0.75 = 0x3F400000: mantissa bits 22..9 = 0x2000, exponent bit clear: 0x2001 | 0x4000.
  CHECK(convolution_output_scale(bits_of(1.5f), bits_of(0.5f), {bits_of(1.0f), 128}, 0, &o) == QuantError::None && o.scale == 0x6001 && o.shift == 142 - 126 - 1);
  // Against float32 arithmetic done here, for random scales.
  for (int i = 0; i < 200000; ++i) {
    const volatile float in = ldexpf(1.0f + (rnd() & 0x7FFFFF) / 8388608.0f, static_cast<int>(rnd(0, 12)) - 10);
    const volatile float w = ldexpf(1.0f + (rnd() & 0x7FFFFF) / 8388608.0f, static_cast<int>(rnd(0, 12)) - 10);
    const volatile float out = ldexpf(1.0f + (rnd() & 0x7FFFFF) / 8388608.0f, static_cast<int>(rnd(0, 12)) - 8);
    const volatile float in2 = ldexpf(1.0f + (rnd() & 0x7FFFFF) / 8388608.0f, static_cast<int>(rnd(0, 12)) - 8);
    const uint32_t truncate = rnd() % 2;
    const uint8_t zp = static_cast<uint8_t>(rnd());
    volatile float product = in * w;
    volatile float ratio = product / out;
    const uint32_t b = bits_of(ratio);
    int shift = 142 - static_cast<int>(b >> 23);
    if (truncate > 0) shift -= 1;
    uint32_t scale = ((b >> 9) & 0x7FFF) + 1;
    if (scale < 0x4000) scale |= 0x4000;
    const QuantError e = convolution_output_scale(bits_of(in), bits_of(w), {bits_of(out), zp}, truncate, &o);
    if (shift - 1 < 0 || shift - 1 > 4095) CHECK(e == QuantError::ShiftOutOfRange);
    else CHECK(e == QuantError::None && o.scale == scale && o.shift == static_cast<uint32_t>(shift - 1) && o.offset == static_cast<uint32_t>(int{zp} - 0x80));
    volatile float add_ratio = in2 / product;
    const uint32_t ab = bits_of(add_ratio);
    const int add_shift = 142 - static_cast<int>(ab >> 23);
    uint32_t add_scale = (ab >> 9) & 0x7FFF;
    if (add_scale < 0x4000) add_scale |= 0x4000;
    AddendScale a;
    const QuantError ae = fused_addend_scale(bits_of(in), bits_of(w), {bits_of(in2), zp}, &a);
    if (add_shift - 1 < 0 || add_shift - 1 > 63) CHECK(ae == QuantError::ShiftOutOfRange);
    else CHECK(ae == QuantError::None && a.scale == add_scale && a.shift == static_cast<uint32_t>(add_shift - 1) && a.offset == static_cast<uint32_t>(0x80 - int{zp}));
    // to_fixed against frexp and round.
    int exponent = 0;
    const float f = frexpf(ratio, &exponent);
    int fixed_scale = static_cast<int>(roundf(f * 32768.0f)), fixed_shift = 15 - exponent;
    if (fixed_scale == 32768) {
      fixed_scale = 16384;
      fixed_shift -= 1;
    }
    FixedScale fs;
    CHECK(to_fixed(b, &fs) == QuantError::None && fs.scale == static_cast<uint32_t>(fixed_scale) && fs.shift == fixed_shift);
    // The stand-alone addition.
    volatile float larger = in > in2 ? static_cast<float>(in) : static_cast<float>(in2);
    volatile float r1 = in / larger, r2 = in2 / larger, r3 = larger / out;
    FixedScale f1, f2, f3;
    CHECK(to_fixed(bits_of(r1), &f1) == QuantError::None && to_fixed(bits_of(r2), &f2) == QuantError::None && to_fixed(bits_of(r3), &f3) == QuantError::None);
    AdditionScales s;
    const QuantError se = addition_scales({bits_of(in), 3}, {bits_of(in2), 200}, {bits_of(out), zp}, &s);
    if (f1.shift - 14 > 63 || f2.shift - 14 > 63 || f3.shift + 14 < 0) {
      CHECK(se == QuantError::ShiftOutOfRange);
    } else {
      CHECK(se == QuantError::None && s.bs_scale == f1.scale && s.bs_shift == static_cast<uint32_t>(f1.shift - 14) && s.ew_scale == f2.scale &&
            s.ew_shift == static_cast<uint32_t>(f2.shift - 14) && s.out_scale == f3.scale && s.out_shift == static_cast<uint32_t>(f3.shift + 14));
      CHECK(s.bs_offset == 0x80 - 3 && s.ew_offset == static_cast<uint32_t>(0x80 - 200) && s.out_offset == static_cast<uint32_t>(int{zp} - 0x80));
      CHECK((s.bs_scale == 16384 && s.bs_shift == 0) || (s.ew_scale == 16384 && s.ew_shift == 0));   // the larger input enters as it is, times 2^14
    }
  }
  FixedScale fs;
  CHECK(to_fixed(bits_of(1.0f), &fs) == QuantError::None && fs.scale == 16384 && fs.shift == 14);
  CHECK(to_fixed(bits_of(0.5f), &fs) == QuantError::None && fs.scale == 16384 && fs.shift == 15);
  CHECK(to_fixed(0x3F7FFFFF, &fs) == QuantError::None && fs.scale == 16384 && fs.shift == 14);   // just below 1: rounds to 32768, becomes 16384
  CHECK(to_fixed(0, &fs) == QuantError::BadScale && to_fixed(0x7F800000, &fs) == QuantError::BadScale && to_fixed(bits_of(-1.0f), &fs) == QuantError::BadScale);
  // Refusals.
  CHECK(convolution_output_scale(0, bits_of(1.0f), {bits_of(1.0f), 0}, 0, &o) == QuantError::BadScale);
  CHECK(convolution_output_scale(bits_of(1.0f), 0x7FC00000, {bits_of(1.0f), 0}, 0, &o) == QuantError::BadScale);
  CHECK(convolution_output_scale(bits_of(1.0f), bits_of(1.0f), {bits_of(-1.0f), 0}, 0, &o) == QuantError::BadScale);
  CHECK(convolution_output_scale(bits_of(1e30f), bits_of(1e30f), {bits_of(1.0f), 0}, 0, &o) == QuantError::BadScale);        // the product overflows a single
  CHECK(convolution_output_scale(bits_of(1e-30f), bits_of(1e-30f), {bits_of(1.0f), 0}, 0, &o) == QuantError::BadScale);      // ... or underflows to zero
  CHECK(convolution_output_scale(bits_of(65536.0f), bits_of(1.0f), {bits_of(1.0f), 0}, 0, &o) == QuantError::ShiftOutOfRange);   // ratio 2^16: shift -2
  CHECK(convolution_output_scale(bits_of(32768.0f), bits_of(1.0f), {bits_of(1.0f), 0}, 0, &o) == QuantError::ShiftOutOfRange);
  CHECK(convolution_output_scale(bits_of(16384.0f), bits_of(1.0f), {bits_of(1.0f), 0}, 0, &o) == QuantError::None && o.shift == 0);
  CHECK(convolution_output_scale(bits_of(16384.0f), bits_of(1.0f), {bits_of(1.0f), 0}, 1, &o) == QuantError::ShiftOutOfRange);
  AddendScale a;
  CHECK(fused_addend_scale(bits_of(1.0f), bits_of(1.0f), {0, 0}, &a) == QuantError::BadScale);
  CHECK(fused_addend_scale(bits_of(1.0f), bits_of(1.0f), {bits_of(1e-20f), 0}, &a) == QuantError::ShiftOutOfRange);   // shift above 63
  CHECK(fused_addend_scale(bits_of(1.0f), bits_of(1.0f), {bits_of(1e6f), 0}, &a) == QuantError::ShiftOutOfRange);     // shift below 0
  CHECK(fused_addend_scale(bits_of(0.02f), bits_of(0.005f), {bits_of(0.02f), 128}, &a) == QuantError::None && a.offset == 0);   // ratio 200: shift 141 - 134 = 7
  CHECK(a.shift == 7 && a.scale >= 0x4000 && a.scale < 0x8000);
  AdditionScales s;
  CHECK(addition_scales({0, 0}, {bits_of(1.0f), 0}, {bits_of(1.0f), 0}, &s) == QuantError::BadScale);
  CHECK(addition_scales({bits_of(1.0f), 0}, {bits_of(1.0f), 0}, {0x7F800000, 0}, &s) == QuantError::BadScale);
  CHECK(addition_scales({bits_of(1.0f), 0}, {bits_of(1e-25f), 0}, {bits_of(1.0f), 0}, &s) == QuantError::ShiftOutOfRange);
  CHECK(addition_scales({bits_of(1e12f), 0}, {bits_of(1.0f), 0}, {bits_of(1.0f), 0}, &s) == QuantError::ShiftOutOfRange);   // out shift below 0
  CHECK(addition_scales({bits_of(1.0f), 0}, {bits_of(1.0f), 0}, {bits_of(2.0f), 0}, &s) == QuantError::None && s.bs_scale == 16384 && s.bs_shift == 0 && s.ew_scale == 16384 &&
        s.ew_shift == 0 && s.out_scale == 16384 && s.out_shift == 15 + 14);
  for (int e = 0; e < 3; ++e) CHECK(quant_error_name(static_cast<QuantError>(e)) != nullptr);
}

// --- layouts

void test_layouts() {
  CHECK_EQ(feature_bytes(4, 4, 16), 256);
  CHECK_EQ(feature_bytes(3, 5, 17), 3 * 5 * 16 * 2);
  CHECK_EQ(feature_buffer_bytes(3, 5, 17), 3 * 5 * 16 * 4);
  CHECK_EQ(feature_bytes(0, 5, 3), 0);
  CHECK_EQ(feature_bytes(5, 5, 0), 0);
  CHECK_EQ(feature_bytes(65536, 65536, 16), 0);
  CHECK_EQ(feature_offset(3, 5, 2, 4, 17), (uint64_t{1} * 15 + 2 * 5 + 4) * 16 + 1);
  for (int round = 0; round < 200; ++round) {
    const uint32_t h = rnd(1, 7), w = rnd(1, 9), c = rnd(1, 50);
    const uint8_t zp = static_cast<uint8_t>(rnd());
    std::vector<uint8_t> nhwc(size_t{h} * w * c);
    for (uint8_t& x : nhwc) x = static_cast<uint8_t>(rnd());
    std::vector<uint8_t> hw(feature_bytes(h, w, c) + 8, 0xEE), back(nhwc.size() + 8, 0xEE);
    CHECK(pack_feature(view_of(nhwc), h, w, c, zp, ByteView(hw.data(), hw.size() - 8)));
    for (size_t i = hw.size() - 8; i < hw.size(); ++i) CHECK(hw[i] == 0xEE);
    // Element by element against the formula of 9.4, and the padding channels.
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t col = 0; col < w; ++col)
        for (uint32_t ch = 0; ch < (c + 15) / 16 * 16; ++ch) {
          const size_t at = ((size_t{ch / 16} * h * w) + size_t{r} * w + col) * 16 + ch % 16;
          const uint8_t want = ch < c ? static_cast<uint8_t>(nhwc[(size_t{r} * w + col) * c + ch] - 0x80) : static_cast<uint8_t>(zp - 0x80);
          if (hw[at] != want) {
            CHECK(hw[at] == want);
            r = h;
            col = w;
            break;
          }
        }
    CHECK(unpack_feature(ConstByteView(hw.data(), hw.size() - 8), h, w, c, ByteView(back.data(), back.size() - 8)));
    CHECK(memcmp(back.data(), nhwc.data(), nhwc.size()) == 0 && back[nhwc.size()] == 0xEE);
    // Short views.
    CHECK(!pack_feature(ConstByteView(nhwc.data(), nhwc.size() - 1), h, w, c, zp, view_of(hw)));
    CHECK(!pack_feature(view_of(nhwc), h, w, c, zp, ByteView(hw.data(), feature_bytes(h, w, c) - 1)));
    CHECK(!unpack_feature(ConstByteView(hw.data(), feature_bytes(h, w, c) - 1), h, w, c, view_of(back)));
    CHECK(!unpack_feature(view_of(hw), h, w, c, ByteView(back.data(), nhwc.size() - 1)));
  }
  uint8_t byte = 0;
  CHECK(!pack_feature(ConstByteView(&byte, 1), 0, 1, 1, 0, ByteView(&byte, 1)) && !unpack_feature(ConstByteView(&byte, 1), 1, 1, 0, ByteView(&byte, 1)));

  // The raw one-channel input.
  CHECK(raw_row_bytes(5, false) == 5 && raw_row_bytes(5, true) == 16 && raw_row_bytes(16, true) == 16 && raw_row_bytes(40, true) == 40);
  CHECK_EQ(raw_input_bytes(3, 5, true), 48);
  CHECK_EQ(raw_input_bytes(3, 5, false), 15);
  CHECK_EQ(raw_input_bytes(0, 5, false), 0);
  std::vector<uint8_t> pixels(15);
  for (size_t i = 0; i < 15; ++i) pixels[i] = static_cast<uint8_t>(10 + i);
  std::vector<uint8_t> raw(48 + 1, 0xEE);
  CHECK(pack_raw_input(view_of(pixels), 3, 5, 77, true, ByteView(raw.data(), 48)) && raw[48] == 0xEE);
  for (uint32_t r = 0; r < 3; ++r)
    for (uint32_t col = 0; col < 16; ++col) CHECK(raw[r * 16 + col] == (col < 5 ? pixels[r * 5 + col] : 77));
  std::vector<uint8_t> plain(15 + 1, 0xEE);
  CHECK(pack_raw_input(view_of(pixels), 3, 5, 77, false, ByteView(plain.data(), 15)) && memcmp(plain.data(), pixels.data(), 15) == 0 && plain[15] == 0xEE);
  CHECK(!pack_raw_input(ConstByteView(pixels.data(), 14), 3, 5, 77, false, view_of(plain)) && !pack_raw_input(view_of(pixels), 3, 5, 77, true, ByteView(raw.data(), 47)));

  // Weights against a slow walk written from 11.6.
  for (int round = 0; round < 300; ++round) {
    WeightShape s;
    s.depthwise = round % 3 == 0;
    s.kernel_height = rnd(1, 3);
    s.kernel_width = rnd(1, 3);
    s.input_channels = round % 7 == 0 ? rnd(60, 140) : rnd(1, 70);
    s.output_channels = s.depthwise ? s.input_channels : (round % 5 == 0 ? rnd(30, 70) : rnd(1, 9));
    const uint8_t zp = static_cast<uint8_t>(rnd());
    const uint32_t IC = s.input_channels, OC = s.output_channels, kw = s.kernel_width, kh = s.kernel_height;
    std::vector<uint8_t> w(size_t{kh} * kw * IC * (s.depthwise ? 1 : OC));
    for (uint8_t& x : w) x = static_cast<uint8_t>(rnd());
    const uint32_t ICp = (std::max(IC, 16u) + 15) / 16 * 16, OCp = s.depthwise ? 1 : (OC + 1) / 2 * 2, G = s.depthwise ? 64 : 32;
    const uint32_t real_oc = s.depthwise ? 1 : OC;
    std::vector<uint8_t> want;
    for (uint32_t oc1 = 0; oc1 < (OCp + 31) / 32; ++oc1)
      for (uint32_t ic1 = 0; ic1 < (ICp + G - 1) / G; ++ic1)
        for (uint32_t a = 0; a < kh; ++a)        // the first spatial index of the weight array
          for (uint32_t b = 0; b < kw; ++b)      // the second
            for (uint32_t oc2 = 0; oc2 < std::min(OCp, 32u); ++oc2)
              for (uint32_t ic2 = 0; ic2 < std::min(ICp, G); ++ic2) {
                const uint32_t oc = oc1 * 32 + oc2, ic = ic1 * G + ic2;
                if (real_oc > 2 && oc >= (real_oc + 1) / 2 * 2) continue;
                if (oc >= real_oc) want.push_back(0);
                else if (ic >= IC) {
                  if (ic2 < 16 || IC % 32 > 16) want.push_back(static_cast<uint8_t>(zp - 0x80));
                } else want.push_back(static_cast<uint8_t>(w[((size_t{oc} * kh + a) * kw + b) * IC + ic] - 0x80));
              }
    const uint64_t buffer = weight_buffer_bytes(s);
    CHECK_EQ(buffer, uint64_t{kw} * kh * OCp * ((ICp + 31) / 32 * 32) * 2);
    CHECK(want.size() <= buffer && weight_stream_bytes(s) == want.size());
    std::vector<uint8_t> got(buffer + 4, 0xEE);
    uint64_t written = 0;
    CHECK(pack_weights(view_of(w), s, zp, ByteView(got.data(), buffer), &written) && written == want.size());
    CHECK(memcmp(got.data(), want.data(), want.size()) == 0);
    for (size_t i = want.size(); i < got.size(); ++i)
      if (got[i] != 0xEE) {
        CHECK(got[i] == 0xEE);
        break;
      }
    CHECK(!pack_weights(ConstByteView(w.data(), w.size() - 1), s, zp, ByteView(got.data(), buffer), &written) && written == 0);
    CHECK(!pack_weights(view_of(w), s, zp, ByteView(got.data(), want.size() - 1), &written));

    // The bias table against the definition.
    const uint8_t zp_in = static_cast<uint8_t>(rnd());
    const uint32_t truncate = rnd() % 3;
    std::vector<int32_t> bias(OC);
    for (int32_t& x : bias) x = static_cast<int32_t>(rnd() % 200001) - 100000;
    std::vector<uint8_t> table(OC * 4 + 12, 0xEE);
    CHECK(pack_bias_table(ArrayView<const int32_t>(bias.data(), OC), view_of(w), s, zp, zp_in, truncate, view_of(table)));
    for (uint32_t oc = 0; oc < OC; ++oc) {
      int64_t corr = 0;
      for (uint32_t a = 0; a < kh; ++a)
        for (uint32_t b = 0; b < kw; ++b) {
          if (s.depthwise) corr += (int{w[(size_t{a} * kw + b) * IC + oc]} - zp) * (int{zp_in} - 0x80);
          else
            for (uint32_t ic = 0; ic < IC; ++ic) corr += (int{w[((size_t{oc} * kh + a) * kw + b) * IC + ic]} - zp) * (int{zp_in} - 0x80);
        }
      CHECK(bias_correction(view_of(w), s, zp, zp_in, oc) == corr);
      const int32_t want_entry = static_cast<int32_t>((bias[oc] - corr) / (int64_t{1} << truncate));   // C++ division rounds toward zero
      int32_t got_entry;
      memcpy(&got_entry, &table[oc * 4], 4);
      CHECK(got_entry == want_entry);
    }
    for (size_t i = OC * 4; i < table.size(); ++i) CHECK(table[i] == 0);   // the padded entries are zero
    CHECK(!pack_bias_table(ArrayView<const int32_t>(bias.data(), OC - 1 ? OC - 1 : 0), view_of(w), s, zp, zp_in, truncate, view_of(table)) || OC == 1);
    CHECK(!pack_bias_table(ArrayView<const int32_t>(bias.data(), OC), view_of(w), s, zp, zp_in, truncate, ByteView(table.data(), OC * 4 - 1)));
    CHECK(!pack_bias_table(ArrayView<const int32_t>(bias.data(), OC), ConstByteView(w.data(), w.size() - 1), s, zp, zp_in, truncate, view_of(table)));
    CHECK(!pack_bias_table(ArrayView<const int32_t>(bias.data(), OC), view_of(w), s, zp, zp_in, 32, view_of(table)));
    CHECK(pack_bias_table(ArrayView<const int32_t>(), view_of(w), s, zp, zp_in, truncate, view_of(table)));   // no bias: the corrections alone
  }
  // A table entry that leaves 32 bits is refused: 3x3 kernel over 2048 channels of weight 255 against zero point 0, input zero point 255, bias at the limit.
  {
    WeightShape s{1, 3, 3, 2048, false};
    std::vector<uint8_t> w(9 * 2048, 255);
    const int32_t bias = INT32_MIN;
    std::vector<uint8_t> table(4);
    CHECK(!pack_bias_table(ArrayView<const int32_t>(&bias, 1), view_of(w), s, 0, 255, 0, view_of(table)));
    CHECK(pack_bias_table(ArrayView<const int32_t>(&bias, 1), view_of(w), s, 0, 255, 1, view_of(table)));
  }
  CHECK_EQ(weight_buffer_bytes({0, 1, 1, 1, false}), 0);
  CHECK_EQ(weight_buffer_bytes({4, 1, 1, 8, true}), 0);         // depthwise needs equal channel counts
  CHECK_EQ(weight_buffer_bytes({32, 1, 1, 16, false}), 1 * 1 * 32 * 32 * 2);
  CHECK_EQ(weight_buffer_bytes({16, 3, 3, 16, true}), 3 * 3 * 1 * 32 * 2);
  CHECK_EQ(weight_stream_bytes({32, 1, 1, 16, false}), 512);   // exactly the weights when nothing is padded
  std::vector<uint8_t> pool(3 * 3 * 5 + 1, 0);
  CHECK(fill_average_pool_weights(3, 3, 5, ByteView(pool.data(), 45)) && pool[0] == 0x90 && pool[44] == 0x90 && pool[45] == 0);
  CHECK(!fill_average_pool_weights(3, 3, 5, ByteView(pool.data(), 44)) && !fill_average_pool_weights(0, 3, 5, view_of(pool)));
}

// --- plans and lists

void test_first_task(allocators::IAllocator& allocator) {
  // The checklist's first task: a 1x1 convolution, 4x4 input of 16 channels, 32 output channels.
  Conv c = make_conv(tensor(4, 4, 16, 128, 0.5f), 32, 1, 1, 0, 0, false);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None);
  CHECK(plan.tasks.count() == 1 && !plan.raw_input && !plan.addition && plan.reuse_weights);
  CHECK(plan.input_width == 4 && plan.input_channels == 16 && plan.input_channels_real == 16 && plan.output_channels == 32 && plan.weights_kernels == 32);
  CHECK(plan.input_line_stride == 16 && plan.input_surface_stride == 0 && plan.output_surface_stride == 16 && plan.input_data_entries == 1 && plan.surfaces_per_row == 32);
  CHECK(plan.truncate_bits == 0 && plan.output_scale.scale == 0x4001 && plan.output_scale.shift == 16 && plan.output_scale.offset == 0);
  CHECK_EQ(plan.input_buffer_bytes, 4 * 4 * 16 * 2);
  CHECK_EQ(plan.output_buffer_bytes, 4 * 4 * 32 * 2);
  CHECK_EQ(plan.weight_buffer_bytes, 32 * 32 * 2);
  CHECK_EQ(plan.bias_buffer_bytes, 4096);
  const ConvolutionTask& t = plan.tasks[0];
  CHECK(t.top_row == 0 && t.bottom_row == 3 && t.input_height == 4 && t.output_width == 4 && t.output_height == 4 && t.input_offset == 0 && t.output_offset == 0);
  CHECK(t.input_banks == 1 && t.weight_banks == 11 && !t.weight_reuse && t.retained_rows == 0);
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaCbufCon0), 0xB1);
  CHECK_EQ(value_of(list, kCnaCbufCon0, 1), 0xB1);
  CHECK_EQ(value_of(list, kCnaConvCon1), 0);
  CHECK_EQ(value_of(list, kCnaConvCon1, 1), 0);
  CHECK_EQ(value_of(list, kDpuSPointer), 0xE);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSPointer), 0xE);
  CHECK_EQ(value_of(list, kCnaConvCon2), 52 << 4);
  CHECK_EQ(value_of(list, kCnaConvCon3), 0x9);
  CHECK_EQ(value_of(list, kCnaDataSize0), 0x00040004);
  CHECK_EQ(value_of(list, kCnaDataSize1), 0x000F0010);
  CHECK_EQ(value_of(list, kCnaDataSize2), 4);
  CHECK_EQ(value_of(list, kCnaDataSize3), 16);
  CHECK_EQ(value_of(list, kCnaWeightSize0), 512);
  CHECK_EQ(value_of(list, kCnaWeightSize1), 16);
  CHECK_EQ(value_of(list, kCnaWeightSize2), 0x01010020);
  CHECK_EQ(value_of(list, kCnaCbufCon1), 1);
  CHECK_EQ(value_of(list, kCnaCvtCon0), 0xB);
  for (uint16_t r : {kCnaCvtCon1, kCnaCvtCon2, kCnaCvtCon3, kCnaCvtCon4}) CHECK_EQ(value_of(list, r), 0x00010000);
  CHECK_EQ(value_of(list, kCnaPadCon0), 0);
  CHECK_EQ(value_of(list, kCnaFeatureDataAddr), 0x10000000);
  CHECK_EQ(value_of(list, kCnaDmaCon0), 0x000F000F);
  CHECK_EQ(value_of(list, kCnaDmaCon1), 16);
  CHECK_EQ(value_of(list, kCnaDmaCon2), 0);
  CHECK_EQ(value_of(list, kCnaFcDataSize0), 0x00040004);
  CHECK_EQ(value_of(list, kCnaFcDataSize1), 16);
  CHECK_EQ(value_of(list, kCnaDcompAddr0), 0x30000000);
  CHECK_EQ(value_of(list, kCnaCvtCon5), 0);
  CHECK_EQ(value_of(list, kCnaPadCon1), 0);
  CHECK_EQ(value_of(list, kCoreMiscCfg), 1);
  CHECK_EQ(value_of(list, kCoreDataoutSize0), 0x00030003);
  CHECK_EQ(value_of(list, kCoreDataoutSize1), 31);
  CHECK_EQ(value_of(list, kCoreClipTruncate), 0);
  CHECK_EQ(value_of(list, kDpuFeatureModeCfg), 0x1E4);
  CHECK_EQ(value_of(list, kDpuDstBaseAddr), 0x20000000);
  CHECK_EQ(value_of(list, kDpuDstSurfStride), 0x100);
  CHECK_EQ(value_of(list, kDpuDataCubeWidth), 3);
  CHECK_EQ(value_of(list, kDpuDataCubeHeight), 3);
  CHECK_EQ(value_of(list, kDpuDataCubeChannel), 0x001F001F);
  CHECK_EQ(value_of(list, kDpuBsCfg), 0x00020150);
  CHECK_EQ(value_of(list, kDpuBsOwCfg), 0x124);
  CHECK_EQ(value_of(list, kDpuBsOwOp), 0);
  CHECK_EQ(value_of(list, kDpuWdmaSize0), 31);
  CHECK_EQ(value_of(list, kDpuWdmaSize1), 0x00030003);
  CHECK_EQ(value_of(list, kDpuBnCfg), 0x53);
  CHECK_EQ(value_of(list, kDpuEwCfg), 0x383);
  CHECK_EQ(value_of(list, kDpuEwCvtOffsetValue), 0);
  CHECK_EQ(value_of(list, kDpuEwCvtScaleValue), 1);
  CHECK_EQ(value_of(list, kDpuOutCvtOffset), 0);
  CHECK_EQ(value_of(list, kDpuOutCvtScale), 0x4001);
  CHECK_EQ(value_of(list, kDpuOutCvtShift), 16);
  CHECK_EQ(value_of(list, kDpuSurfaceAdd), 0x200);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeWidth), 3);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeHeight), 3);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeChannel), 31);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSrcBaseAddr), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaBrdmaCfg), 2);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaBsBaseAddr), 0x40000000);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaErdmaCfg), 1);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwBaseAddr), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwSurfStride), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaFeatureModeCfg), 0x7810);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSurfNotch), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaWeight), 0x01010101);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwSurfNotch), 0);
  // Every register not named above is written with zero.
  static const uint16_t kNonZero[] = {kCnaCbufCon0, kDpuSPointer, kDpuRdmaRdmaSPointer, kCnaConvCon2, kCnaConvCon3, kCnaDataSize0, kCnaDataSize1, kCnaDataSize2, kCnaDataSize3, kCnaWeightSize0,
                                      kCnaWeightSize1, kCnaWeightSize2, kCnaCbufCon1, kCnaCvtCon0, kCnaCvtCon1, kCnaCvtCon2, kCnaCvtCon3, kCnaCvtCon4, kCnaFeatureDataAddr, kCnaDmaCon0, kCnaDmaCon1,
                                      kCnaFcDataSize0, kCnaFcDataSize1, kCnaDcompAddr0, kCoreMiscCfg, kCoreDataoutSize0, kCoreDataoutSize1, kDpuFeatureModeCfg, kDpuDstBaseAddr, kDpuDstSurfStride,
                                      kDpuDataCubeWidth, kDpuDataCubeHeight, kDpuDataCubeChannel, kDpuBsCfg, kDpuBsOwCfg, kDpuWdmaSize0, kDpuWdmaSize1, kDpuBnCfg, kDpuEwCfg, kDpuEwCvtScaleValue,
                                      kDpuOutCvtScale, kDpuOutCvtShift, kDpuSurfaceAdd, kDpuRdmaRdmaDataCubeWidth, kDpuRdmaRdmaDataCubeHeight, kDpuRdmaRdmaDataCubeChannel, kDpuRdmaRdmaBrdmaCfg,
                                      kDpuRdmaRdmaBsBaseAddr, kDpuRdmaRdmaErdmaCfg, kDpuRdmaRdmaFeatureModeCfg, kDpuRdmaRdmaWeight};
  for (uint64_t i = 0; i < 126; ++i) {
    const Regcmd cmd = decode_regcmd(list[i]);
    bool named = false;
    for (uint16_t r : kNonZero) named |= r == cmd.offset;
    if (!named) CHECK_EQ(cmd.value, 0);
  }
  RegcmdCheck check;
  CHECK(list_checks(list, &check) && check.enable_mask == 0x1D && check.has_feature && check.feature == 0x10000000 && check.has_weights && check.weights == 0x30000000 &&
        check.has_destination && check.destination == 0x20000000 && check.has_bias && check.bias == 0x40000000 && check.has_element_wise && check.element_wise == 0 &&
        check.has_source && check.has_batch_norm && check.batch_norm == 0);
  fuzz_list(list, "1x1 convolution list");

  // The buffers: weights are exactly the int8 weights (nothing is padded for 16 x 32), the bias table carries no correction for zero point 0x80.
  std::vector<uint8_t> weights(plan.weight_buffer_bytes, 0xEE), bias(plan.bias_buffer_bytes, 0xEE);
  uint64_t written = 0;
  CHECK(fill_convolution_weights(plan, view_of(weights), &written) == CompileError::None && written == 512);
  for (uint32_t oc = 0; oc < 32; ++oc)
    for (uint32_t ic = 0; ic < 16; ++ic) CHECK(weights[oc * 16 + ic] == static_cast<uint8_t>(c.weights[oc * 16 + ic] - 0x80));
  for (size_t i = 512; i < weights.size(); ++i) CHECK(weights[i] == 0);
  CHECK(fill_convolution_bias(plan, view_of(bias)) == CompileError::None);
  for (uint32_t oc = 0; oc < 32; ++oc) {
    int32_t entry;
    memcpy(&entry, &bias[oc * 4], 4);
    CHECK(entry == c.bias[oc]);
  }
  for (size_t i = 128; i < bias.size(); ++i) CHECK(bias[i] == 0);
  CHECK(fill_convolution_weights(plan, ByteView(weights.data(), weights.size() - 1), &written) == CompileError::BadWeights);
  CHECK(fill_convolution_bias(plan, ByteView(bias.data(), bias.size() - 1)) == CompileError::BadBias);
  std::vector<uint8_t> nhwc(4 * 4 * 16, 200), packed(plan.input_buffer_bytes);
  CHECK(pack_convolution_input(plan, view_of(nhwc), view_of(packed)) && packed[0] == 200 - 128 && packed[255] == 200 - 128);
  CHECK(!pack_convolution_input(plan, ConstByteView(nhwc.data(), 255), view_of(packed)));
  // Errors of emit.
  List<uint64_t> other(allocator);
  CHECK(emit_convolution_task(plan, 1, kAddr, other) == CompileError::BadTask);
  ConvolutionPlan empty(allocator);
  CHECK(emit_convolution_task(empty, 0, kAddr, other) == CompileError::BadTask && !pack_convolution_input(empty, view_of(nhwc), view_of(packed)));
  CHECK(fill_convolution_weights(empty, view_of(weights), &written) == CompileError::BadWeights && fill_convolution_bias(empty, view_of(bias)) == CompileError::BadBias);
}

void test_stride_pad_odd_channels(allocators::IAllocator& allocator) {
  // 3x3, stride 2, padding 1 on every side, 9x11 input of 19 channels (zero point 0), 5 output channels.
  Conv c = make_conv(tensor(9, 11, 19, 0, 0.02f), 5, 3, 2, 1, 1, false, 7, 0.1f);
  c.spec.weights_quantization = {0x3C0060DE, 100};   // a scale of the truncation list
  CHECK(c.spec.output.height == 5 && c.spec.output.width == 6);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.tasks.count() == 1);
  CHECK(plan.input_channels == 32 && plan.output_channels == 32 && plan.weights_kernels == 6 && plan.truncate_bits == 1);
  // entries per row: atoms 2, ceil(2 * 11 / 8) = 3; 27 entries: 1 bank. DATA_ENTRIES = ceil(11 * 2 * 2 / 8) = 6.
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaCbufCon0), 0xB1);
  CHECK_EQ(value_of(list, kCnaConvCon2), 53 << 4);
  CHECK_EQ(value_of(list, kCnaConvCon3), 2 | 2 << 3);
  CHECK_EQ(value_of(list, kCnaDataSize0), 11u << 16 | 9);
  CHECK_EQ(value_of(list, kCnaDataSize1), 18u << 16 | 32);
  CHECK_EQ(value_of(list, kCnaDataSize2), 6);
  CHECK_EQ(value_of(list, kCnaDataSize3), 30);
  CHECK_EQ(value_of(list, kCnaWeightSize0), 3 * 3 * 32 * 6);
  CHECK_EQ(value_of(list, kCnaWeightSize1), 3 * 3 * 32);
  CHECK_EQ(value_of(list, kCnaWeightSize2), 3u << 24 | 3u << 16 | 6);
  CHECK_EQ(value_of(list, kCnaCbufCon1), 6);
  CHECK_EQ(value_of(list, kCnaPadCon0), 1 << 4 | 1);
  CHECK_EQ(value_of(list, kCnaDmaCon1), 44);
  CHECK_EQ(value_of(list, kCnaDmaCon2), 11 * (9 - 4));
  CHECK_EQ(value_of(list, kCnaFcDataSize0), 11u << 16 | 9);
  CHECK_EQ(value_of(list, kCnaFcDataSize1), 32);
  CHECK_EQ(value_of(list, kCnaPadCon1), 0xFFFF8080);   // kernel of 3 and zero point 0
  CHECK_EQ(value_of(list, kCoreDataoutSize0), 4u << 16 | 5);
  CHECK_EQ(value_of(list, kCoreClipTruncate), 1);
  CHECK_EQ(value_of(list, kDpuDstSurfStride), 30 << 4);
  CHECK_EQ(value_of(list, kDpuDataCubeChannel), 4u << 16 | 31);
  CHECK_EQ(value_of(list, kDpuBsOwOp), 0x80 - 100);
  CHECK_EQ(value_of(list, kDpuOutCvtOffset), static_cast<uint32_t>(7 - 0x80));
  CHECK_EQ(value_of(list, kDpuSurfaceAdd), 60 << 4);
  // The requantization: computed here in float32, with one off the shift for the truncation.
  volatile float product = 0.02f * float_of(0x3C0060DE);
  volatile float ratio = product / 0.1f;
  const uint32_t b = bits_of(ratio);
  uint32_t scale = ((b >> 9) & 0x7FFF) + 1;
  if (scale < 0x4000) scale |= 0x4000;
  CHECK_EQ(value_of(list, kDpuOutCvtScale), scale);
  CHECK_EQ(value_of(list, kDpuOutCvtShift), 142 - (b >> 23) - 1 - 1);
  // The bias table: corrected for the input zero point 0 (stored -128), halved toward zero.
  std::vector<uint8_t> table(plan.bias_buffer_bytes);
  CHECK(fill_convolution_bias(plan, view_of(table)) == CompileError::None);
  for (uint32_t oc = 0; oc < 5; ++oc) {
    int64_t corr = 0;
    for (size_t i = 0; i < 3 * 3 * 19; ++i) corr += (int{c.weights[oc * 171 + i]} - 100) * (0 - 0x80);
    int32_t entry;
    memcpy(&entry, &table[oc * 4], 4);
    CHECK(entry == static_cast<int32_t>((c.bias[oc] - corr) / 2));
  }
  // A kernel of 1 with zero point 0 pads with the plain value.
  Conv k1 = make_conv(tensor(4, 4, 16, 0, 0.5f), 32, 1, 1, 0, 0, false);
  CHECK(plan_convolution(k1.spec, &plan) == CompileError::None);
  List<uint64_t> list1(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list1) == CompileError::None);
  CHECK_EQ(value_of(list1, kCnaPadCon1), 0xFFFFFF80);
  // The 40 x 40 case of section 16: DATA_ENTRIES is 40 (the formula gives ceil(40 * 2 * 3 / 8) = 30).
  Conv forty = make_conv(tensor(4, 40, 40, 128, 0.5f), 4, 1, 1, 0, 0, false);
  CHECK(plan_convolution(forty.spec, &plan) == CompileError::None && plan.input_data_entries == 40);
  Conv forty_one = make_conv(tensor(4, 40, 41, 128, 0.5f), 4, 1, 1, 0, 0, false);
  CHECK(plan_convolution(forty_one.spec, &plan) == CompileError::None && plan.input_data_entries == 30);
}

void test_depthwise(allocators::IAllocator& allocator) {
  Conv c = make_conv(tensor(8, 8, 24, 0x8B, 0.5f), 24, 3, 1, 1, 1, true);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.tasks.count() == 1);
  // output channels: align(max(24, 32), 32) = 32, doubled (24 <= 32) = 64, aligned to 64.
  CHECK(plan.input_channels == 32 && plan.output_channels == 64 && plan.weights_kernels == 1 && plan.surfaces_per_row == 8 * 8 * 4);
  CHECK_EQ(plan.output_buffer_bytes, 8 * 8 * 64);   // the four surfaces the DPU is programmed with, more than twice the two real ones
  CHECK_EQ(plan.weight_buffer_bytes, 3 * 3 * 1 * 32 * 2);
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaConvCon1), 3);
  CHECK_EQ(value_of(list, kCnaConvCon1, 1), 3);
  CHECK_EQ(value_of(list, kCnaWeightSize0), 3 * 3 * 32);
  CHECK_EQ(value_of(list, kCnaWeightSize2), 3u << 24 | 3u << 16 | 1);
  CHECK_EQ(value_of(list, kCnaPadCon1), 0x0B0B);   // depthwise with zero point 0x8B
  CHECK_EQ(value_of(list, kCoreMiscCfg), 3);
  CHECK_EQ(value_of(list, kCoreDataoutSize1), 63);
  CHECK_EQ(value_of(list, kDpuFeatureModeCfg), 0x1FC);
  CHECK_EQ(value_of(list, kDpuDataCubeChannel), 23u << 16 | 63);
  CHECK_EQ(value_of(list, kDpuBsOwCfg), 0x36C);
  CHECK_EQ(value_of(list, kDpuWdmaSize0), 63);
  CHECK_EQ(value_of(list, kDpuSurfaceAdd), 256 << 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeChannel), 63);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaFeatureModeCfg), 0x7816);
  // More than 32 channels: not doubled, aligned to 64.
  Conv wide = make_conv(tensor(4, 4, 40, 128, 0.5f), 40, 3, 1, 1, 1, true);
  CHECK(plan_convolution(wide.spec, &plan) == CompileError::None && plan.output_channels == 64 && plan.input_channels == 48);
  Conv wider = make_conv(tensor(4, 4, 70, 128, 0.5f), 70, 3, 1, 1, 1, true);
  CHECK(plan_convolution(wider.spec, &plan) == CompileError::None && plan.output_channels == 128);
  // The weight bank count takes one kernel only: 3 * 3 * 70 bytes = 5 entries: 1 bank + 1.
  CHECK(plan.reuse_weights && plan.tasks[0].weight_banks == 12 - plan.tasks[0].input_banks);
}

void test_raw_input(allocators::IAllocator& allocator) {
  // A grayscale first layer: 20x12 input of one channel, 3x3 stride 2, 8 output channels.
  Conv c = make_conv(tensor(20, 12, 1, 128, 1.0f / 128), 8, 3, 2, 1, 0, false);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None);
  CHECK(plan.raw_input && plan.raw_widened && plan.input_width == 16 && plan.input_channels == 16 && plan.input_channels_real == 1);
  CHECK(plan.input_line_stride == 16 && plan.input_surface_stride == 16 * 19 && plan.input_data_entries == 16 * 20);
  CHECK_EQ(plan.input_buffer_bytes, 20 * 16);
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaConvCon1), 0x60008000);
  CHECK_EQ(value_of(list, kCnaDataSize0), 16u << 16 | 20);
  CHECK_EQ(value_of(list, kCnaDataSize1), 0u << 16 | 16);
  CHECK_EQ(value_of(list, kCnaCvtCon0), 14u << 4 | 14u << 10 | 14u << 16 | 14u << 22);
  for (uint16_t r : {kCnaCvtCon1, kCnaCvtCon2, kCnaCvtCon3, kCnaCvtCon4}) CHECK_EQ(value_of(list, r), 16384u << 16 | 65408);
  CHECK_EQ(value_of(list, kCnaCvtCon5), 0xFFFF);
  CHECK_EQ(value_of(list, kCnaDmaCon1), 16);
  CHECK_EQ(value_of(list, kCnaDmaCon2), 304);
  CHECK_EQ(value_of(list, kCnaFcDataSize0), 12u << 16 | 20);   // the tensor's own width
  CHECK_EQ(value_of(list, kCnaCbufCon1), 320);
  std::vector<uint8_t> pixels(20 * 12, 9), packed(plan.input_buffer_bytes, 0xEE);
  CHECK(pack_convolution_input(plan, view_of(pixels), view_of(packed)) && packed[0] == 9 && packed[11] == 9 && packed[12] == 128 && packed[15] == 128 && packed[16] == 9);
  // With an addition involved the converter's values change.
  c.spec.feeds_addition = true;
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.addition);
  List<uint64_t> list2(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list2) == CompileError::None);
  CHECK_EQ(value_of(list2, kCnaCvtCon0), 15u << 4 | 15u << 10 | 15u << 16 | 15u << 22);
  CHECK_EQ(value_of(list2, kCnaCvtCon1), 32388u << 16 | 65408);
  CHECK_EQ(value_of(list2, kCnaPadCon1), 0xFFFFFF80);
  // One channel in, one channel out, no addition: the tensor is copied as it is.
  Conv one = make_conv(tensor(6, 5, 1, 128, 0.5f), 1, 1, 1, 0, 0, false);
  CHECK(plan_convolution(one.spec, &plan) == CompileError::None && plan.raw_input && !plan.raw_widened && plan.input_width == 5 && plan.input_line_stride == 20 &&
        plan.input_surface_stride == 5 * 2 && plan.input_data_entries == 30);
  CHECK_EQ(plan.input_buffer_bytes, 30);
  CHECK(plan.weights_kernels == 2 && plan.output_channels == 32);
  // Fewer than four rows: the stride field holds the two's complement of width * (height - 4), 28 bits.
  Conv low = make_conv(tensor(2, 5, 1, 128, 0.5f), 1, 1, 1, 0, 0, false);
  CHECK(plan_convolution(low.spec, &plan) == CompileError::None && plan.input_surface_stride == (static_cast<uint32_t>(-10) & 0x0FFFFFFF));
}

void test_fused_addition(allocators::IAllocator& allocator) {
  Conv c = make_conv(tensor(8, 8, 16, 0, 0.02f), 32, 3, 1, 1, 1, false, 128, 0.05f);
  c.spec.weights_quantization = {bits_of(0.005f), 128};
  c.spec.has_addend = true;
  c.spec.addend = tensor(8, 8, 32, 100, 0.02f);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.addition && plan.input_width == 16);   // the width-8 doubling
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaDataSize0), 16u << 16 | 8);
  CHECK_EQ(value_of(list, kCnaFcDataSize0), 8u << 16 | 8);
  CHECK_EQ(value_of(list, kCnaDataSize2), 8);
  CHECK_EQ(value_of(list, kCnaPadCon1), 0xFFFFFF80);
  CHECK_EQ(value_of(list, kDpuEwCfg), 0x904202C0);
  CHECK_EQ(value_of(list, kDpuEwCvtOffsetValue), 0x80 - 100);
  volatile float product = 0.02f * 0.005f;
  volatile float add_ratio = 0.02f / product;
  const uint32_t b = bits_of(add_ratio);
  uint32_t add_scale = (b >> 9) & 0x7FFF;
  if (add_scale < 0x4000) add_scale |= 0x4000;
  CHECK_EQ(value_of(list, kDpuEwCvtScaleValue), (142 - (b >> 23) - 1) << 16 | add_scale);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSrcBaseAddr), 0x50000000);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaErdmaCfg), 0x40000004);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwBaseAddr), 0x50000000 + 8 * 8 * 16);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwSurfStride), 64 << 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaFeatureModeCfg), 0x7D00);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSurfNotch), 64 << 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwSurfNotch), 64 << 4);
  RegcmdCheck check;
  CHECK(list_checks(list, &check) && check.source == 0x50000000 && check.element_wise == 0x50000400);
  // A small plane: the stride and the notch are at least 12; an input three wide: the notch is 15.
  Conv small = make_conv(tensor(3, 3, 16, 128, 0.02f), 32, 1, 1, 0, 0, false, 128, 0.05f);
  small.spec.weights_quantization = {bits_of(0.005f), 128};
  small.spec.has_addend = true;
  small.spec.addend = tensor(3, 3, 32, 100, 0.02f);
  CHECK(plan_convolution(small.spec, &plan) == CompileError::None);
  List<uint64_t> list2(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list2) == CompileError::None);
  CHECK_EQ(value_of(list2, kDpuRdmaRdmaEwSurfStride), 12 << 4);
  CHECK_EQ(value_of(list2, kDpuRdmaRdmaSurfNotch), 15 << 4);
  CHECK_EQ(value_of(list2, kDpuRdmaRdmaEwBaseAddr), 0x50000000 + 9 * 16);
  // Refusals of the addend.
  small.spec.addend.channels = 31;
  CHECK(plan_convolution(small.spec, &plan) == CompileError::AddendShape);
  small.spec.addend = tensor(3, 3, 32, 100, 1e-20f);
  CHECK(plan_convolution(small.spec, &plan) == CompileError::ScaleOutOfRange);
  small.spec.addend.scale_bits = 0;
  CHECK(plan_convolution(small.spec, &plan) == CompileError::BadScale);
  // The fusion rule of 11.1.
  FusionQuery q;
  q.other_produced_earlier = true;
  CHECK(can_fuse_addition(q));
  FusionQuery n = q;
  n.convolution_has_addend = true;
  CHECK(!can_fuse_addition(n));
  n = q;
  n.operand_read_elsewhere = true;
  CHECK(!can_fuse_addition(n));
  n = q;
  n.operand_is_network_output = true;
  CHECK(!can_fuse_addition(n));
  n = q;
  n.other_is_convolution_input = true;
  CHECK(!can_fuse_addition(n));
  n = q;
  n.other_produced_earlier = false;
  CHECK(!can_fuse_addition(n));
}

void test_split(allocators::IAllocator& allocator) {
  using namespace reg;
  {
    // 128 x 64 input of 64 channels, 3x3 with padding 1: 32 entries a row, 16 banks needed; the weights take 3 banks (36864 bytes: 2 + 1), so 9 are
    // left for the input: 72 rows a task. Rows 0..71 and 70..127.
    Conv c = make_conv(tensor(128, 64, 64, 128, 0.5f), 64, 3, 1, 1, 1, false);
    ConvolutionPlan plan(allocator);
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.reuse_weights && plan.tasks.count() == 2);
    if (plan.tasks.count() != 2) return;
    const ConvolutionTask& a = plan.tasks[0];
    const ConvolutionTask& b = plan.tasks[1];
    CHECK(a.top_row == 0 && a.bottom_row == 71 && a.input_height == 72 && a.pad_top == 1 && a.pad_bottom == 0 && a.pad_left == 1 && a.pad_right == 1 && a.output_height == 71 &&
          a.output_row == 0 && a.input_offset == 0 && a.output_offset == 0 && a.retained_rows == 0 && !a.weight_reuse && a.input_banks == 9 && a.weight_banks == 3);
    CHECK(b.top_row == 70 && b.bottom_row == 127 && b.input_height == 58 && b.pad_top == 0 && b.pad_bottom == 1 && b.output_height == 57 && b.output_row == 71 &&
          b.input_offset == 64 * 16 * 70 && b.output_offset == 64 * 16 * 71 && b.retained_rows == 2 && b.weight_reuse && b.input_banks == 9 && b.weight_banks == 3 && b.output_width == 64);
    List<uint64_t> first(allocator), second(allocator);
    CHECK(emit_convolution_task(plan, 0, kAddr, first) == CompileError::None && emit_convolution_task(plan, 1, kAddr, second) == CompileError::None);
    check_order_and_tail(first, 0x1D);
    check_order_and_tail(second, 0x1D);
    CHECK_EQ(value_of(first, kCnaCbufCon0), 0x39);
    CHECK_EQ(value_of(second, kCnaCbufCon0), 0x2039);
    CHECK_EQ(value_of(second, kCnaCbufCon0, 1), 0x2039);
    CHECK_EQ(value_of(first, kCnaDataSize0), 64u << 16 | 72);
    CHECK_EQ(value_of(second, kCnaDataSize0), 64u << 16 | 58);
    CHECK_EQ(value_of(first, kCnaDataSize3), 64 * 71);
    CHECK_EQ(value_of(second, kCnaDataSize3), 64 * 57);
    CHECK_EQ(value_of(first, kCnaPadCon0), 0x11);
    CHECK_EQ(value_of(second, kCnaPadCon0), 0x10);
    CHECK_EQ(value_of(second, kCnaFeatureDataAddr), 0x10000000 + 71680);
    CHECK_EQ(value_of(second, kDpuDstBaseAddr), 0x20000000 + 72704);
    CHECK_EQ(value_of(first, kCoreDataoutSize0), 70u << 16 | 63);
    CHECK_EQ(value_of(second, kCoreDataoutSize0), 56u << 16 | 63);
    CHECK_EQ(value_of(second, kDpuDataCubeHeight), 56);
    CHECK_EQ(value_of(second, kDpuWdmaSize1), 56u << 16 | 63);
    // The strides describe the whole tensor in both tasks.
    CHECK_EQ(value_of(first, kCnaDmaCon2), 64 * 124);
    CHECK_EQ(value_of(second, kCnaDmaCon2), 64 * 124);
    CHECK_EQ(value_of(second, kDpuDstSurfStride), (64 * 128) << 4);
    CHECK_EQ(value_of(second, kCnaFcDataSize0), 64u << 16 | 58);
    // The chain the vendor stream carries.
    CHECK(chain_regcmd_list(first.view(), 0x60000040, static_cast<uint32_t>(second.count())));
    CHECK_EQ(first[126], 0x0101'6000'0040'0010ull);
    CHECK_EQ(first[127], 0x0101'0000'0040'0014ull);
    RegcmdCheck check;
    CHECK(list_checks(first, &check) && check.chained && check.next_address == 0x60000040 && check.next_amount == 64 && list_checks(second, &check) && !check.chained);
    // An address near the top of the 32-bit space: the offset would wrap.
    List<uint64_t> wrap(allocator);
    ConvolutionAddresses high = kAddr;
    high.input = 0xFFFFF000;
    CHECK(emit_convolution_task(plan, 0, high, wrap) == CompileError::None);   // (task 0 has no offset)
    CHECK(emit_convolution_task(plan, 1, high, wrap) == CompileError::AddressRange);
    high = kAddr;
    high.output = 0xFFFFF000;
    CHECK(emit_convolution_task(plan, 1, high, wrap) == CompileError::AddressRange);
  }
  {
    // Three tasks: the same with 200 rows. 0..71, 70..141, 140..199.
    Conv c = make_conv(tensor(200, 64, 64, 128, 0.5f), 64, 3, 1, 1, 1, false);
    ConvolutionPlan plan(allocator);
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.tasks.count() == 3);
    if (plan.tasks.count() != 3) return;
    CHECK(plan.tasks[1].top_row == 70 && plan.tasks[1].bottom_row == 141 && plan.tasks[1].output_height == 70 && plan.tasks[1].pad_top == 0 && plan.tasks[1].pad_bottom == 0 &&
          plan.tasks[1].weight_reuse && plan.tasks[1].retained_rows == 2);
    CHECK(plan.tasks[2].top_row == 140 && plan.tasks[2].bottom_row == 199 && plan.tasks[2].output_height == 59 && plan.tasks[2].output_row == 141 && plan.tasks[2].pad_bottom == 1 &&
          plan.tasks[2].output_offset == 64 * 16 * 141 && plan.tasks[2].retained_rows == 2);
    // With a fused addition the notch counts the rows the task does not write.
    c.spec.has_addend = true;
    c.spec.addend = tensor(200, 64, 64, 128, 0.5f);
    c.spec.weights_quantization = {bits_of(0.5f), 128};
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.tasks.count() == 3);
    List<uint64_t> list(allocator);
    CHECK(emit_convolution_task(plan, 2, kAddr, list) == CompileError::None);
    CHECK_EQ(value_of(list, kDpuRdmaRdmaSurfNotch), (64 * 200 + 64 * (200 - 59)) << 4);
    CHECK_EQ(value_of(list, kDpuRdmaRdmaSrcBaseAddr), 0x50000000 + 64 * 16 * 141);
    CHECK_EQ(value_of(list, kDpuRdmaRdmaEwBaseAddr), 0x50000000 + 64 * 16 * 141 + 64 * 200 * 16);
  }
  {
    // Weights too large to stay: 3x3 over 256 channels for 256 kernels is 19 banks. The split is then 7 banks of input and 5 of weights, no reuse.
    // 32x32 input: 64 entries a row, 8 banks needed; 28 rows a task. Stride 2, padding 1 at the top and left: rows 0..27 and 27..31.
    Conv c = make_conv(tensor(32, 32, 256, 128, 0.5f), 256, 3, 2, 1, 0, false);
    CHECK(c.spec.output.height == 16);
    ConvolutionPlan plan(allocator);
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None && !plan.reuse_weights && plan.tasks.count() == 2);
    if (plan.tasks.count() != 2) return;
    CHECK(plan.tasks[0].bottom_row == 27 && plan.tasks[0].output_height == 14 && plan.tasks[0].input_banks == 7 && plan.tasks[0].weight_banks == 5);
    CHECK(plan.tasks[1].top_row == 27 && plan.tasks[1].bottom_row == 31 && plan.tasks[1].output_height == 2 && plan.tasks[1].retained_rows == 1 && !plan.tasks[1].weight_reuse &&
          plan.tasks[1].output_offset == 16 * 16 * 14);
    List<uint64_t> list(allocator);
    CHECK(emit_convolution_task(plan, 1, kAddr, list) == CompileError::None);
    CHECK_EQ(value_of(list, kCnaCbufCon0), 0x57);
    // The same input in one piece when it fits the 7 banks: 28 rows.
    Conv fits = make_conv(tensor(28, 32, 256, 128, 0.5f), 256, 3, 1, 1, 1, false);
    CHECK(plan_convolution(fits.spec, &plan) == CompileError::None && plan.tasks.count() == 1 && plan.tasks[0].input_banks == 7 && plan.tasks[0].weight_banks == 5);
  }
  {
    // Random splits: the tasks cover every output row once, in order, each within the buffer, with consistent offsets.
    for (int round = 0; round < 300; ++round) {
      const uint32_t k = rnd(1, 5), stride = rnd(1, 3), channels = 16 * rnd(4, 40), width = rnd(8, 64), height = rnd(40, 400);
      const uint32_t pad_a = rnd(0, k - 1), pad_b = rnd(0, k - 1);
      Conv c;
      c.spec.input = tensor(height, width, channels, 128, 0.5f);
      c.spec.kernel_height = c.spec.kernel_width = k;
      c.spec.stride_x = c.spec.stride_y = stride;
      c.spec.pad_top = c.spec.pad_left = pad_a;
      c.spec.pad_bottom = c.spec.pad_right = pad_b;
      if (width + pad_a + pad_b < k) continue;
      c.spec.output = tensor((height + pad_a + pad_b - k) / stride + 1, (width + pad_a + pad_b - k) / stride + 1, 16, 128, 0.5f);
      c.spec.weights_quantization = {bits_of(0.25f), 128};
      c.weights.assign(size_t{k} * k * channels * 16, 130);
      c.bind();
      ConvolutionPlan plan(allocator);
      const CompileError e = plan_convolution(c.spec, &plan);
      if (e == CompileError::BufferTooSmall) continue;
      CHECK(e == CompileError::None);
      if (e != CompileError::None) continue;
      const uint32_t atoms = channels / 16, entries = (atoms / 8) * width + (atoms % 8 == 3 ? width : (atoms % 8 * width + 7) / 8);
      uint32_t rows = 0, previous_bottom = 0;
      for (uint64_t i = 0; i < plan.tasks.count(); ++i) {
        const ConvolutionTask& t = plan.tasks[i];
        CHECK(t.output_row == rows && t.output_offset == rows * c.spec.output.width * 16 && t.input_offset == t.top_row * width * 16);
        CHECK(t.input_height == t.bottom_row - t.top_row + 1 && t.bottom_row < height);
        CHECK(t.input_banks + t.weight_banks <= 12 && t.input_height * entries <= t.input_banks * 256);
        CHECK((t.pad_top != 0) == (i == 0 && pad_a != 0) && (t.pad_bottom != 0) == (i + 1 == plan.tasks.count() && pad_b != 0));
        // The first output row of the task reads input rows starting at rows * stride - pad_top: that must be the task's top row.
        CHECK(static_cast<int64_t>(t.top_row) == (i == 0 ? 0 : static_cast<int64_t>(rows) * stride - pad_a));
        if (i > 0) CHECK(t.top_row > plan.tasks[i - 1].top_row && t.retained_rows == (previous_bottom >= t.top_row ? previous_bottom - t.top_row + 1 : 0));
        CHECK(t.weight_reuse == (i > 0 && plan.reuse_weights));
        previous_bottom = t.bottom_row;
        rows += t.output_height;
      }
      CHECK(rows == c.spec.output.height);
    }
  }
}

void test_average_pool(allocators::IAllocator& allocator) {
  ByteBuffer weights(allocator);
  ConvolutionSpec spec;
  const TensorInfo in = tensor(7, 7, 24, 3, 0.5f), out = tensor(1, 1, 24, 3, 0.5f);
  CHECK(average_pool_spec(in, out, 7, 7, 1, 1, weights, &spec) == CompileError::None);
  CHECK(spec.depthwise && spec.kernel_height == 7 && spec.kernel_width == 7 && spec.weights.size() == 7 * 7 * 24 && spec.weights[0] == 0x90 && spec.weights[7 * 7 * 24 - 1] == 0x90);
  CHECK(spec.weights_quantization.zero_point == 0x80 && spec.weights_quantization.scale_bits == bits_of(1.0f / (7 * 7 * 16)) && spec.bias.empty());
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(spec, &plan) == CompileError::None && plan.tasks.count() == 1 && plan.output_channels == 64);
  List<uint64_t> list(allocator);
  CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
  check_order_and_tail(list, 0x1D);
  using namespace reg;
  CHECK_EQ(value_of(list, kCnaConvCon1), 3);
  CHECK_EQ(value_of(list, kDpuBsOwOp), 0);
  CHECK_EQ(value_of(list, kCnaWeightSize2), 7u << 24 | 7u << 16 | 1);
  // Equal input and output scales: the ratio is the weight scale, 1 / 784 (mean of 49 values of weight 16).
  volatile float ratio = 0.5f * (1.0f / 784) / 0.5f;
  const uint32_t b = bits_of(ratio);
  CHECK_EQ(value_of(list, kDpuOutCvtShift), 142 - (b >> 23) - 1);
  // The bias table holds the correction alone: 49 * 16 * (3 - 128), negated.
  std::vector<uint8_t> table(plan.bias_buffer_bytes);
  CHECK(fill_convolution_bias(plan, view_of(table)) == CompileError::None);
  int32_t entry;
  memcpy(&entry, table.data(), 4);
  CHECK(entry == 49 * 16 * 125);
  // What the hardware path does not take.
  CHECK(average_pool_spec(in, out, 7, 5, 1, 1, weights, &spec) == CompileError::PoolShape);
  CHECK(average_pool_spec(tensor(8, 8, 24, 3, 0.5f), tensor(4, 4, 24, 3, 0.5f), 2, 2, 2, 2, weights, &spec) == CompileError::PoolShape);   // even
  CHECK(average_pool_spec(tensor(40, 40, 24, 3, 0.5f), tensor(8, 8, 24, 3, 0.5f), 33, 33, 1, 1, weights, &spec) == CompileError::PoolShape);
  CHECK(average_pool_spec(in, out, 7, 7, 1, 2, weights, &spec) == CompileError::PoolShape);
  CHECK(average_pool_spec(in, out, 7, 7, 0, 0, weights, &spec) == CompileError::PoolShape);
  CHECK(average_pool_spec(in, tensor(1, 1, 25, 3, 0.5f), 7, 7, 1, 1, weights, &spec) == CompileError::PoolShape);
  CHECK(average_pool_spec(tensor(7, 7, 1, 3, 0.5f), tensor(1, 1, 1, 3, 0.5f), 7, 7, 1, 1, weights, &spec) == CompileError::PoolShape);
  // An output shape that does not follow (a pool with padding would give it) is refused by the plan.
  CHECK(average_pool_spec(in, tensor(3, 3, 24, 3, 0.5f), 7, 7, 1, 1, weights, &spec) == CompileError::None && plan_convolution(spec, &plan) == CompileError::ShapeMismatch);
  CHECK(average_pool_spec(tensor(9, 9, 24, 3, 0.5f), tensor(4, 4, 24, 3, 0.5f), 3, 3, 2, 2, weights, &spec) == CompileError::None && plan_convolution(spec, &plan) == CompileError::None);
}

void test_addition(allocators::IAllocator& allocator) {
  AdditionSpec spec{tensor(6, 5, 20, 10, 0.5f), tensor(6, 5, 20, 200, 0.25f), tensor(6, 5, 20, 128, 1.0f)};
  AdditionPlan plan;
  CHECK(plan_addition(spec, &plan) == CompileError::None && plan.channels == 32 && plan.output_surface_stride == 30);
  CHECK_EQ(plan.buffer_bytes, 6 * 5 * 32 * 2);
  // first / m = 1: (16384, 14 - 14 = 0); second / m = 0.5: (16384, 15 - 14 = 1); m / out = 0.5: (16384, 15 + 14 = 29).
  CHECK(plan.scales.bs_scale == 16384 && plan.scales.bs_shift == 0 && plan.scales.ew_scale == 16384 && plan.scales.ew_shift == 1 && plan.scales.out_scale == 16384 && plan.scales.out_shift == 29);
  List<uint64_t> list(allocator);
  const AdditionAddresses addresses{0x11000000, 0x22000000, 0x33000000};
  CHECK(emit_addition_task(plan, addresses, list) == CompileError::None && list.count() == kAdditionTaskWords);
  using namespace reg;
  // The order of the table of 11.7.
  std::vector<uint16_t> order = {kDpuSPointer, kDpuRdmaRdmaSPointer, kDpuFeatureModeCfg, kDpuDataFormat, kDpuOffsetPend, kDpuDstBaseAddr, kDpuDstSurfStride, kDpuDataCubeWidth, kDpuDataCubeHeight,
                                 kDpuDataCubeNotchAddr, kDpuDataCubeChannel, kDpuBsCfg, kDpuBsAluCfg, kDpuBsMulCfg, kDpuBsReluxCmpValue, kDpuBsOwCfg, kDpuBsOwOp, kDpuWdmaSize0, kDpuWdmaSize1,
                                 kDpuBnCfg, kDpuBnAluCfg, kDpuBnMulCfg, kDpuBnReluxCmpValue, kDpuEwCfg, kDpuEwCvtOffsetValue, kDpuEwCvtScaleValue, kDpuEwReluxCmpValue, kDpuOutCvtOffset,
                                 kDpuOutCvtScale, kDpuOutCvtShift};
  for (uint16_t i = 0; i < 8; ++i) order.push_back(static_cast<uint16_t>(0x4090 + 4 * i));
  order.push_back(kDpuSurfaceAdd);
  order.push_back(0x40C4);
  for (uint16_t i = 0; i < 12; ++i) order.push_back(static_cast<uint16_t>(0x4100 + 4 * i));
  for (uint16_t x : {kDpuRdmaRdmaDataCubeWidth, kDpuRdmaRdmaDataCubeHeight, kDpuRdmaRdmaDataCubeChannel, kDpuRdmaRdmaSrcBaseAddr, kDpuRdmaRdmaBrdmaCfg, kDpuRdmaRdmaBsBaseAddr,
                     kDpuRdmaRdmaNrdmaCfg, kDpuRdmaRdmaBnBaseAddr, kDpuRdmaRdmaErdmaCfg, kDpuRdmaRdmaEwBaseAddr, kDpuRdmaRdmaEwSurfStride, kDpuRdmaRdmaFeatureModeCfg, kDpuRdmaRdmaSrcDmaCfg,
                     kDpuRdmaRdmaSurfNotch, kDpuRdmaRdmaPadCfg, kDpuRdmaRdmaWeight, kDpuRdmaRdmaEwSurfNotch})
    order.push_back(x);
  CHECK(order.size() + 4 == kAdditionTaskWords);
  for (size_t i = 0; i < order.size() && i < list.count(); ++i) {
    const Regcmd c = decode_regcmd(list[i]);
    CHECK(c.offset == order[i] && c.target == target_of_offset(order[i]));
  }
  CHECK_EQ(list[69], 0);
  CHECK_EQ(list[70], 0x0101000000000014ull);
  CHECK_EQ(list[71], 0x0041000000000000ull);
  CHECK_EQ(list[72], 0x0081000000180008ull);
  CHECK_EQ(value_of(list, kDpuFeatureModeCfg), 0x1E5);
  CHECK_EQ(value_of(list, kDpuDataFormat), 0 << 4);
  CHECK_EQ(value_of(list, kDpuDstBaseAddr), 0x33000000);
  CHECK_EQ(value_of(list, kDpuDstSurfStride), 30 << 4);
  CHECK_EQ(value_of(list, kDpuDataCubeWidth), 4);
  CHECK_EQ(value_of(list, kDpuDataCubeHeight), 5);
  CHECK_EQ(value_of(list, kDpuDataCubeChannel), 31u << 16 | 31);
  CHECK_EQ(value_of(list, kDpuBsCfg), 0x20040);
  CHECK_EQ(value_of(list, kDpuBsAluCfg), 0x80 - 10);
  CHECK_EQ(value_of(list, kDpuBsMulCfg), 16384u << 16 | 0 << 8);
  CHECK_EQ(value_of(list, kDpuBsOwCfg), 2);
  CHECK_EQ(value_of(list, kDpuWdmaSize0), 31);
  CHECK_EQ(value_of(list, kDpuWdmaSize1), 5u << 16 | 4);
  CHECK_EQ(value_of(list, kDpuBnCfg), 0x53);
  CHECK_EQ(value_of(list, kDpuEwCfg), 0x904202C0);
  CHECK_EQ(value_of(list, kDpuEwCvtOffsetValue), static_cast<uint32_t>(0x80 - 200));
  CHECK_EQ(value_of(list, kDpuEwCvtScaleValue), 1u << 16 | 16384);
  CHECK_EQ(value_of(list, kDpuOutCvtOffset), 0);
  CHECK_EQ(value_of(list, kDpuOutCvtScale), 16384);
  CHECK_EQ(value_of(list, kDpuOutCvtShift), 29);
  CHECK_EQ(value_of(list, kDpuSurfaceAdd), 30 << 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeWidth), 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeHeight), 5);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaDataCubeChannel), 31);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaSrcBaseAddr), 0x11000000);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaBrdmaCfg), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaBsBaseAddr), 0);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaErdmaCfg), 0x40000004);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwBaseAddr), 0x22000000);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaEwSurfStride), 30 << 4);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaFeatureModeCfg), 0x7801);
  CHECK_EQ(value_of(list, kDpuRdmaRdmaWeight), 0x01010101);
  RegcmdCheck check;
  CHECK(list_checks(list, &check) && check.enable_mask == 0x18 && !check.has_feature && !check.has_weights && check.source == 0x11000000 && check.element_wise == 0x22000000 &&
        check.destination == 0x33000000);
  fuzz_list(list, "addition list");
  // A shift on the first input shows in both of its fields.
  AdditionSpec other{tensor(6, 5, 20, 10, 0.125f), tensor(6, 5, 20, 200, 0.5f), tensor(6, 5, 20, 128, 1.0f)};
  CHECK(plan_addition(other, &plan) == CompileError::None && plan.scales.bs_shift == 2);
  List<uint64_t> list2(allocator);
  CHECK(emit_addition_task(plan, addresses, list2) == CompileError::None);
  CHECK_EQ(value_of(list2, kDpuDataFormat), 2 << 4);
  CHECK_EQ(value_of(list2, kDpuBsMulCfg), 16384u << 16 | 2 << 8);
  // Refusals.
  AdditionSpec bad = spec;
  bad.second.width = 6;
  CHECK(plan_addition(bad, &plan) == CompileError::AddendShape);
  bad = spec;
  bad.first.channels = 21;
  CHECK(plan_addition(bad, &plan) == CompileError::AddendShape);
  bad = spec;
  bad.first.height = bad.second.height = bad.output.height = 0;
  CHECK(plan_addition(bad, &plan) == CompileError::ZeroDimension);
  bad = spec;
  bad.first.width = bad.second.width = bad.output.width = 8193;
  CHECK(plan_addition(bad, &plan) == CompileError::DimensionTooLarge);
  bad = spec;
  bad.first.channels = bad.second.channels = bad.output.channels = 8193;
  CHECK(plan_addition(bad, &plan) == CompileError::ChannelsTooLarge);
  bad = spec;
  bad.first.height = bad.second.height = bad.output.height = 8192;
  bad.first.width = bad.second.width = bad.output.width = 8192;
  bad.first.channels = bad.second.channels = bad.output.channels = 64;
  CHECK(plan_addition(bad, &plan) == CompileError::DimensionTooLarge);   // the buffers pass 4 GiB
  bad = spec;
  bad.output.scale_bits = 0;
  CHECK(plan_addition(bad, &plan) == CompileError::BadScale);
  bad = spec;
  bad.second.scale_bits = bits_of(1e-25f);
  CHECK(plan_addition(bad, &plan) == CompileError::ScaleOutOfRange);
  AdditionPlan unplanned;
  CHECK(emit_addition_task(unplanned, addresses, list2) == CompileError::BadTask);
}

void test_refusals(allocators::IAllocator& allocator) {
  const Conv good = make_conv(tensor(8, 8, 16, 128, 0.5f), 32, 3, 1, 1, 1, false);
  ConvolutionPlan plan(allocator);
  CHECK(plan_convolution(good.spec, &plan) == CompileError::None);
  auto error_of = [&](auto change) {
    Conv c = good;
    c.bind();
    change(c.spec);
    const CompileError e = plan_convolution(c.spec, &plan);
    if (e != CompileError::None) CHECK(plan.tasks.count() == 0);   // nothing half-made is left to emit from
    return e;
  };
  CHECK(error_of([](ConvolutionSpec& s) { s.input.height = 0; }) == CompileError::ZeroDimension);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.channels = 0; }) == CompileError::ZeroDimension);
  CHECK(error_of([](ConvolutionSpec& s) { s.output.width = 0; }) == CompileError::ZeroDimension);
  CHECK(error_of([](ConvolutionSpec& s) { s.kernel_width = 0; }) == CompileError::ZeroDimension);
  CHECK(error_of([](ConvolutionSpec& s) { s.stride_y = 0; }) == CompileError::ZeroDimension);
  CHECK(error_of([](ConvolutionSpec& s) { s.stride_y = 2; }) == CompileError::UnequalStrides);
  CHECK(error_of([](ConvolutionSpec& s) { s.stride_x = s.stride_y = 8; }) == CompileError::StrideTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.kernel_height = 32; }) == CompileError::KernelTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.pad_top = 3; }) == CompileError::PadTooLarge);       // not below the kernel
  CHECK(error_of([](ConvolutionSpec& s) { s.pad_right = 16; }) == CompileError::PadTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.height = 2048; }) == CompileError::DimensionTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.width = 1024; }) == CompileError::DimensionTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.channels = 8193; }) == CompileError::ChannelsTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.output.channels = 4097; }) == CompileError::ChannelsTooLarge);
  CHECK(error_of([](ConvolutionSpec& s) { s.output.height = 7; }) == CompileError::ShapeMismatch);
  CHECK(error_of([](ConvolutionSpec& s) { s.output.width = 9; }) == CompileError::ShapeMismatch);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.height = 1; s.pad_top = s.pad_bottom = 0; }) == CompileError::ShapeMismatch);   // the kernel is taller than the input
  CHECK(error_of([](ConvolutionSpec& s) { s.depthwise = true; }) == CompileError::ShapeMismatch);                                // 16 in, 32 out
  CHECK(error_of([](ConvolutionSpec& s) { s.weights = s.weights.first(s.weights.size() - 1); }) == CompileError::BadWeights);
  CHECK(error_of([](ConvolutionSpec& s) { s.bias = s.bias.first(31); }) == CompileError::BadBias);
  CHECK(error_of([](ConvolutionSpec& s) { s.bias = ArrayView<const int32_t>(); }) == CompileError::None);
  CHECK(error_of([](ConvolutionSpec& s) { s.input.scale_bits = 0; }) == CompileError::BadScale);
  CHECK(error_of([](ConvolutionSpec& s) { s.weights_quantization.scale_bits = 0x7F800000; }) == CompileError::BadScale);
  CHECK(error_of([](ConvolutionSpec& s) { s.output.scale_bits = bits_of(1e-12f); }) == CompileError::ScaleOutOfRange);
  // Depthwise over one channel is the raw-input case of a plain convolution, not a depthwise one.
  Conv dw1 = make_conv(tensor(8, 8, 1, 128, 0.5f), 1, 3, 1, 1, 1, true);
  CHECK(plan_convolution(dw1.spec, &plan) == CompileError::ShapeMismatch);
  // A row too wide for the buffer: 1023 columns of 8192 channels is 64 * 1023 entries a row, above the 7 banks.
  {
    Conv c;
    c.spec.input = tensor(4, 1023, 8192, 128, 0.5f);
    c.spec.output = tensor(4, 1023, 2, 128, 0.5f);
    c.spec.kernel_height = c.spec.kernel_width = 1;
    c.spec.weights_quantization = {bits_of(0.25f), 128};
    c.weights.assign(8192 * 2, 130);
    c.bind();
    const CompileError e = plan_convolution(c.spec, &plan);
    CHECK(e == CompileError::DimensionTooLarge || e == CompileError::BufferTooSmall);   // (DATA_ENTRIES has 14 bits: that is hit first)
    c.spec.input = tensor(40, 200, 2048, 128, 0.5f);   // 16 * 200 = 3200 entries a row: above 256 * 10
    c.spec.output = tensor(40, 200, 2, 128, 0.5f);
    c.weights.assign(2048 * 2, 130);
    c.bind();
    CHECK(plan_convolution(c.spec, &plan) == CompileError::BufferTooSmall && plan.tasks.count() == 0);
  }
  // A bias the 32-bit table cannot hold even after the truncation rule... the rule raises the truncation instead, and the plan says so.
  {
    Conv c = make_conv(tensor(4, 4, 16, 128, 0.5f), 32, 1, 1, 0, 0, false);
    c.bias[5] = INT32_MAX;
    c.spec.input.zero_point = 0;   // corrections of up to 16 * 127 * 128 on top
    for (size_t i = 5 * 16; i < 6 * 16; ++i) c.weights[i] = 255;   // (w - 128) * (0 - 128) < 0: taking the correction off raises the value
    c.bind();
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None && plan.truncate_bits == 1);
    List<uint64_t> list(allocator);
    CHECK(emit_convolution_task(plan, 0, kAddr, list) == CompileError::None);
    CHECK_EQ(value_of(list, reg::kCoreClipTruncate), 1);
    CHECK_EQ(value_of(list, reg::kDpuOutCvtShift), 15);   // one less than without the truncation
    std::vector<uint8_t> table(plan.bias_buffer_bytes);
    CHECK(fill_convolution_bias(plan, view_of(table)) == CompileError::None);
    int32_t entry;
    memcpy(&entry, &table[20], 4);
    CHECK(entry == static_cast<int32_t>((int64_t{INT32_MAX} + 16 * 127 * 128) / 2));
  }
  for (int e = 0; e < 20; ++e) CHECK(compile_error_name(static_cast<CompileError>(e)) != nullptr && compile_error_name(static_cast<CompileError>(e))[0] != 0);
  CHECK(std::string(compile_error_name(CompileError::OutOfMemory)) == "out of memory" && std::string(compile_error_name(CompileError::PoolShape)) == "pool shape");
}

void test_out_of_memory() {
  drivertest::DmaArena arena;
  Conv c = make_conv(tensor(200, 64, 64, 128, 0.5f), 64, 3, 1, 1, 1, false);
  // The plan's task list.
  bool planned = false;
  for (uint32_t fail = 0; fail < 16 && !planned; ++fail) {
    ConvolutionPlan plan(arena);
    arena.fail_after(fail);
    const CompileError e = plan_convolution(c.spec, &plan);
    arena.clear_failures();
    CHECK(e == CompileError::None || e == CompileError::OutOfMemory);
    planned = e == CompileError::None;
    if (planned) CHECK(fail > 0 && plan.tasks.count() == 3);
  }
  CHECK(planned && arena.live_heap_allocations() == 0);
  ConvolutionPlan plan(arena);
  CHECK(plan_convolution(c.spec, &plan) == CompileError::None);
  bool emitted = false;
  for (uint32_t fail = 0; fail < 32 && !emitted; ++fail) {
    List<uint64_t> list(arena);
    arena.fail_after(fail);
    const CompileError e = emit_convolution_task(plan, 1, kAddr, list);
    arena.clear_failures();
    CHECK(e == CompileError::None || e == CompileError::OutOfMemory);
    emitted = e == CompileError::None;
    if (emitted) CHECK(fail > 0 && list.count() == kConvolutionTaskWords);
  }
  CHECK(emitted);
  AdditionSpec spec{tensor(6, 5, 20, 10, 0.5f), tensor(6, 5, 20, 200, 0.25f), tensor(6, 5, 20, 128, 1.0f)};
  AdditionPlan addition;
  CHECK(plan_addition(spec, &addition) == CompileError::None);
  emitted = false;
  for (uint32_t fail = 0; fail < 32 && !emitted; ++fail) {
    List<uint64_t> list(arena);
    arena.fail_after(fail);
    const CompileError e = emit_addition_task(addition, AdditionAddresses{0x1000, 0x2000, 0x3000}, list);
    arena.clear_failures();
    CHECK(e == CompileError::None || e == CompileError::OutOfMemory);
    emitted = e == CompileError::None;
    if (emitted) CHECK(fail > 0);
  }
  CHECK(emitted);
  // The average pool's weights.
  ByteBuffer weights(arena);
  ConvolutionSpec pool;
  arena.fail_after(0);
  CHECK(average_pool_spec(tensor(7, 7, 24, 3, 0.5f), tensor(1, 1, 24, 3, 0.5f), 7, 7, 1, 1, weights, &pool) == CompileError::OutOfMemory);
  arena.clear_failures();
  // A writer on a list that cannot grow.
  List<uint64_t> list(arena);
  arena.fail_after(0);
  RegcmdWriter w(list);
  w.emit(reg::kTargetDpu, reg::kDpuSPointer, 0xE);
  w.tail(0x18);
  CHECK(!w.ok() && w.words() == 0);
  arena.clear_failures();
}

// The plan's values agree with the CPU reference for one case computed here with the documented hardware arithmetic: sum of stored inputs times
// (stored weight + OW_OP), plus the table's bias, times the scale, shifted, plus the offset.
void test_arithmetic_against_reference(allocators::IAllocator& allocator) {
  uint64_t compared = 0, off_by_one = 0;
  for (int round = 0; round < 60; ++round) {
    const uint32_t ic = rnd(2, 24), oc = rnd(1, 12), k = rnd(1, 3), stride = rnd(1, 2), size = rnd(k, 9);
    const uint32_t pad_a = rnd(0, k - 1), pad_b = rnd(0, k - 1);
    Conv c = make_conv(tensor(size, size + rnd(0, 3), ic, static_cast<uint8_t>(rnd()), ldexpf(1.0f + (rnd() % 1000) / 1000.0f, -7)), oc, k, stride, pad_a, pad_b, false,
                       static_cast<uint8_t>(rnd()), ldexpf(1.0f + (rnd() % 1000) / 1000.0f, -4));
    c.spec.weights_quantization = {bits_of(ldexpf(1.0f + (rnd() % 1000) / 1000.0f, -8)), static_cast<uint8_t>(rnd())};
    ConvolutionPlan plan(allocator);
    CHECK(plan_convolution(c.spec, &plan) == CompileError::None);
    if (plan.tasks.count() != 1) continue;
    const TensorInfo& in = c.spec.input;
    const TensorInfo& out = c.spec.output;
    std::vector<uint8_t> input(size_t{in.height} * in.width * ic), reference(size_t{out.height} * out.width * oc), table(plan.bias_buffer_bytes);
    for (uint8_t& x : input) x = static_cast<uint8_t>(rnd());
    NpuConvolution n;
    n.input_height = in.height, n.input_width = in.width, n.input_channels = ic;
    n.output_height = out.height, n.output_width = out.width, n.output_channels = oc;
    n.kernel_height = n.kernel_width = k;
    n.stride_x = n.stride_y = stride;
    n.pad_top = n.pad_left = pad_a;
    n.pad_bottom = n.pad_right = pad_b;
    n.input = in.quantization();
    n.weights_quantization = c.spec.weights_quantization;
    n.output = out.quantization();
    n.weights = c.spec.weights;
    n.bias = c.spec.bias;
    CHECK(quantized::convolve(n, view_of(input), view_of(reference)));
    CHECK(fill_convolution_bias(plan, view_of(table)) == CompileError::None);
    const int ow_op = 0x80 - int{c.spec.weights_quantization.zero_point};
    const int pad = static_cast<int8_t>(in.zero_point - 0x80);   // (the plain padding rule; the empirical values of 11.3.3 are not modelled here)
    for (uint32_t oy = 0; oy < out.height; ++oy)
      for (uint32_t ox = 0; ox < out.width; ++ox)
        for (uint32_t o = 0; o < oc; ++o) {
          int64_t sum = 0;
          for (uint32_t ky = 0; ky < k; ++ky)
            for (uint32_t kx = 0; kx < k; ++kx) {
              const int64_t y = int64_t{oy} * stride + ky - pad_a, x = int64_t{ox} * stride + kx - pad_a;
              const bool inside = y >= 0 && x >= 0 && y < in.height && x < in.width;
              for (uint32_t i = 0; i < ic; ++i) {
                const int stored = inside ? static_cast<int8_t>(input[(y * in.width + x) * ic + i] - 0x80) : pad;
                const int weight = static_cast<int8_t>(c.weights[((size_t{o} * k + ky) * k + kx) * ic + i] - 0x80);
                sum += stored * (weight + ow_op);
              }
            }
          sum /= int64_t{1} << plan.truncate_bits;
          int32_t bias;
          memcpy(&bias, &table[o * 4], 4);
          sum += bias;
          const int64_t scaled = sum * plan.output_scale.scale;
          const uint32_t shift = plan.output_scale.shift;
          int64_t value = shift == 0 ? scaled : (scaled + (int64_t{1} << (shift - 1))) >> shift;   // rounded to nearest
          value += static_cast<int32_t>(plan.output_scale.offset);
          value = value < -128 ? -128 : (value > 127 ? 127 : value);
          const int hardware = static_cast<int>(value) + 0x80;
          const int want = reference[(size_t{oy} * out.width + ox) * oc + o];
          ++compared;
          off_by_one += hardware != want;
          if (abs(hardware - want) > 1) {
            printf("FAILED: round %d (%u,%u,%u): hardware arithmetic %d, reference %d\n", round, oy, ox, o, hardware, want);
            ++g_failed;
            oy = out.height;
            ox = out.width;
            break;
          }
        }
  }
  printf("documented arithmetic against the CPU reference: %llu values, %llu one step apart, none further\n", (unsigned long long)compared, (unsigned long long)off_by_one);
  CHECK(compared > 1000);
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_regcmd_words();
  test_checker(arena);
  test_quant();
  test_layouts();
  test_first_task(arena);
  test_stride_pad_odd_channels(arena);
  test_depthwise(arena);
  test_raw_input(arena);
  test_fused_addition(arena);
  test_split(arena);
  test_average_pool(arena);
  test_addition(arena);
  test_refusals(arena);
  test_out_of_memory();
  test_arithmetic_against_reference(arena);
  CHECK(arena.live_heap_allocations() == 0);
  if (g_failed) {
    printf("RknnCompilerTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("RknnCompilerTest: all passed\n");
  return 0;
}
