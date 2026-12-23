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

// The Ethos-U command stream (EthosUStream): the writer's exact words and its refusals, the validator's bounds worked out by hand for elementwise,
// convolution, pooling and DMA streams on U55, U65 and U85, every rule of the reject list (docs/Hardware/Arm/EthosU.md 10.2, 17), every truncated
// prefix and every single-bit flip of valid streams, and every submit-time region error.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCore.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUStream.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace hardware::ethos_u::cmd;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

StreamTarget target_of(Product product) {
  StreamTarget target;
  target.product = product;
  target.shram_bytes = product == Product::U85 ? 0 : 48 * 1024;
  return target;
}

std::vector<uint32_t> words_of(const List<uint32_t>& list) {
  std::vector<uint32_t> out;
  for (uint32_t w : list) out.push_back(w);
  return out;
}

StreamCheck run(Product product, const std::vector<uint32_t>& words, bool* ok = nullptr) {
  EthosUStreamValidator validator(target_of(product));
  StreamCheck check;
  const bool passed = validator.check(words_as_bytes(ArrayView<const uint32_t>(words.data(), words.size())), &check);
  if (ok) *ok = passed;
  return check;
}

// The feature-map block of one map: region, single tile (9.3: Mesa's form), strides, precision.
struct MapSpec {
  uint32_t region = 1;
  uint64_t base = 0;
  uint64_t sx = 0, sy = 0, sc = 0;
  uint32_t height = 1, width = 1;
  uint16_t precision = 0;
};

void ifm(EthosUStreamWriter& w, const MapSpec& m, uint32_t depth) {
  w.set(kNpuSetIfmRegion, static_cast<uint16_t>(m.region));
  w.address(kNpuSetIfmBase0, m.base);
  w.address(kNpuSetIfmBase1, 0);
  w.address(kNpuSetIfmBase2, 0);
  w.address(kNpuSetIfmBase3, 0);
  w.set(kNpuSetIfmHeight0M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetIfmHeight1M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetIfmWidth0M1, static_cast<uint16_t>(m.width - 1));
  w.set(kNpuSetIfmDepthM1, static_cast<uint16_t>(depth - 1));
  w.address(kNpuSetIfmStrideY, m.sy);
  w.address(kNpuSetIfmStrideX, m.sx);
  w.address(kNpuSetIfmStrideC, m.sc);
  w.set(kNpuSetIfmZeroPoint, 0);
  w.set(kNpuSetIfmPrecision, m.precision);
  w.set(kNpuSetIfmUpscale, 0);
}
void ifm2(EthosUStreamWriter& w, const MapSpec& m) {
  w.set(kNpuSetIfm2Region, static_cast<uint16_t>(m.region));
  w.address(kNpuSetIfm2Base0, m.base);
  w.address(kNpuSetIfm2Base1, 0);
  w.address(kNpuSetIfm2Base2, 0);
  w.address(kNpuSetIfm2Base3, 0);
  w.set(kNpuSetIfm2Height0M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetIfm2Height1M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetIfm2Width0M1, static_cast<uint16_t>(m.width - 1));
  w.address(kNpuSetIfm2StrideY, m.sy);
  w.address(kNpuSetIfm2StrideX, m.sx);
  w.address(kNpuSetIfm2StrideC, m.sc);
  w.set(kNpuSetIfm2ZeroPoint, 0);
  w.set(kNpuSetIfm2Precision, m.precision);
}
void ofm(EthosUStreamWriter& w, const MapSpec& m, uint32_t depth, uint16_t precision) {
  w.set(kNpuSetOfmRegion, static_cast<uint16_t>(m.region));
  w.address(kNpuSetOfmBase0, m.base);
  w.address(kNpuSetOfmBase1, 0);
  w.address(kNpuSetOfmBase2, 0);
  w.address(kNpuSetOfmBase3, 0);
  w.set(kNpuSetOfmHeightM1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetOfmWidthM1, static_cast<uint16_t>(m.width - 1));
  w.set(kNpuSetOfmDepthM1, static_cast<uint16_t>(depth - 1));
  w.set(kNpuSetOfmHeight0M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetOfmHeight1M1, static_cast<uint16_t>(m.height - 1));
  w.set(kNpuSetOfmWidth0M1, static_cast<uint16_t>(m.width - 1));
  w.address(kNpuSetOfmStrideY, m.sy);
  w.address(kNpuSetOfmStrideX, m.sx);
  w.address(kNpuSetOfmStrideC, m.sc);
  w.set(kNpuSetOfmZeroPoint, 0);
  w.set(kNpuSetOfmPrecision, precision);
}

constexpr uint16_t kGlobalScale = 1u << 8;   // OFM_PRECISION.scale_mode = 1

// 18 item 6: an int8 NHWC elementwise ADD of two 4x4x8 maps into a third, all in region 1.
std::vector<uint32_t> add_stream(DmaArena& arena, Product product) {
  List<uint32_t> list(arena);
  EthosUStreamWriter w(list, product);
  if (product == Product::U65) w.set(kNpuSetParallelMode, 0);
  w.set1(kNpuSetOpaScale, 0, 1);
  if (product != Product::U85) w.set1(kNpuSetOpbScale, 0, 1);
  w.set1(kNpuSetOfmScale, 0, 1);
  ifm(w, {1, 0, 8, 32, 1, 4, 4, 0}, 8);
  ofm(w, {1, 256, 8, 32, 1, 4, 4, 0}, 8, kGlobalScale);
  ifm2(w, {1, 128, 8, 32, 1, 4, 4, 0});
  w.set(kNpuSetIfm2Broadcast, 0);
  if (product == Product::U85) w.set(kNpuSetIfmBroadcast, 0);
  w.set(kNpuSetOfmBlkHeightM1, 3);
  w.set(kNpuSetOfmBlkWidthM1, 3);
  w.set(kNpuSetOfmBlkDepthM1, 7);
  if (product != Product::U85) {
    w.set(kNpuSetIfmIbEnd, 46);
    w.set(kNpuSetAbStart, 46);
    w.set(kNpuSetIfm2IbStart, 10);
  }
  w.set(kNpuSetAccFormat, 0);
  w.set(kNpuSetBlockdep, 0);
  w.op(kNpuOpElementwise, 0x01);
  w.stop();
  if (w.error() != WriterError::None) abort();
  return words_of(list);
}

// A 3x3 convolution 4x4x8 -> 2x2x16 (NHCWB16 OFM in region 1), weights and scales in region 0, preceded by a 1D DMA that copies both to region 2.
std::vector<uint32_t> conv_stream(DmaArena& arena, Product product) {
  List<uint32_t> list(arena);
  EthosUStreamWriter w(list, product);
  w.set(kNpuSetDma0SrcRegion, 0);
  w.address(kNpuSetDma0Src, 0);
  w.set(kNpuSetDma0DstRegion, 2);
  w.address(kNpuSetDma0Dst, 32);
  if (product == Product::U85) w.address(kNpuSetDma0Len, 320);
  else w.set1(kNpuSetDma0Len, 0, 320);
  w.op(kNpuOpDmaStart);
  w.op(kNpuOpDmaWait, 0);
  ifm(w, {1, 0, 8, 32, 1, 4, 4, 0}, 8);
  w.set(kNpuSetIfmPadTop, 0);
  w.set(kNpuSetIfmPadLeft, 0);
  w.set(kNpuSetIfmPadBottom, 0);
  w.set(kNpuSetIfmPadRight, 0);
  ofm(w, {1, 512, 16, 32, 32, 2, 2, 0}, 16, 1u << 6);   // NHCWB16, per-channel scales
  w.set(kNpuSetKernelHeightM1, 2);
  w.set(kNpuSetKernelWidthM1, 2);
  w.set(kNpuSetKernelStride, 0);
  if (product == Product::U85) w.set(kNpuSetWeightFormat, 0);
  w.set(kNpuSetWeightRegion, 2);
  w.address(kNpuSetWeightBase, 32 + 160);
  w.set1(kNpuSetWeightLength, 0, 160);
  w.set(kNpuSetScaleRegion, 2);
  w.address(kNpuSetScaleBase, 32);
  w.set1(kNpuSetScaleLength, 0, 160);
  w.set(kNpuSetActivation, 0);
  w.set(kNpuSetActivationMin, 0xFF80);
  w.set(kNpuSetActivationMax, 0x007F);
  w.set(kNpuSetOfmBlkHeightM1, 1);
  w.set(kNpuSetOfmBlkWidthM1, 1);
  w.set(kNpuSetOfmBlkDepthM1, 15);
  if (product != Product::U85) {
    w.set(kNpuSetIfmIbEnd, 10);
    w.set(kNpuSetAbStart, 30);
  }
  w.set(kNpuSetAccFormat, 0);
  w.set(kNpuSetBlockdep, 0);
  w.op(kNpuOpConv, 0);
  w.stop();
  if (w.error() != WriterError::None) abort();
  return words_of(list);
}

void test_writer() {
  DmaArena arena;
  {
    List<uint32_t> list(arena);
    EthosUStreamWriter w(list, Product::U65);
    w.set(kNpuSetIfmRegion, 1);
    w.set(kNpuSetIfmRegion, 1);                       // sticky: not written again
    w.address(kNpuSetIfmBase0, 0xAB'1234'5678ull);    // bits 39:32 in param 7:0 (10.2)
    w.set1(kNpuSetOfmScale, 0x0005, 0x40000000);
    w.op(kNpuOpConv);
    w.forget();
    w.set(kNpuSetIfmRegion, 1);                       // written again after forget()
    w.stop();
    CHECK(w.error() == WriterError::None);
    CHECK(words_of(list) == (std::vector<uint32_t>{0x0001010F, 0x00AB4000, 0x12345678, 0x00054024, 0x40000000, 0x00000002, 0x0001010F, 0xFFFF0000}));
    CHECK(w.words() == 8);
  }
  auto first_error = [&](Product product, auto&& body) {
    List<uint32_t> list(arena);
    EthosUStreamWriter w(list, product);
    body(w);
    w.stop();
    return w.error();
  };
  // Commands a device does not have.
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.set(kNpuSetParallelMode, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.set(kNpuSetParallelMode, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.set(kNpuSetIfmBroadcast, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.address(kNpuSetDma0Skip0, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.op(0x0004); }) == WriterError::UnknownCommand);
  // The wrong form for a code: a CMD1 through set(), a CMD0 through set1(), a parameter through op().
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.set(kNpuSetIfmBase0, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.set1(kNpuSetIfmRegion, 0, 0); }) == WriterError::UnknownCommand);
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.op(kNpuSetIfmRegion, 0); }) == WriterError::UnknownCommand);
  // Reserved bits of the device's field layout.
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.set(kNpuSetBlockdep, 4); }) == WriterError::ReservedBits);   // 2 bits on U65
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.set(kNpuSetBlockdep, 7); }) == WriterError::None);           // 3 bits on U85
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.set1(kNpuSetOfmScale, 0, 0x80000000); }) == WriterError::ReservedBits);   // 31 bits
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.set1(kNpuSetScaleLength, 0, 1u << 20); }) == WriterError::ReservedBits);
  // Addresses past the device's width.
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.address(kNpuSetIfmBase0, uint64_t{1} << 32); }) == WriterError::AddressTooWide);
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.address(kNpuSetIfmBase0, 0xFFFFFFF0); }) == WriterError::None);
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) { w.address(kNpuSetIfmBase0, uint64_t{1} << 40); }) == WriterError::AddressTooWide);
  // What the validator refuses.
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.op(kNpuOpResize); }) == WriterError::Refused);
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.set1(kNpuOpBranch, 0, 0); }) == WriterError::Refused);
  CHECK(first_error(Product::U85, [](EthosUStreamWriter& w) { w.op(kNpuOpBranch); }) == WriterError::Refused);
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.set1(kNpuSetUserDefined3, 0, 7); }) == WriterError::Refused);
  CHECK(first_error(Product::U55, [](EthosUStreamWriter& w) { w.set(kNpuSetIfmRegion, 0x8001); }) == WriterError::Refused);
  // The first error stays.
  CHECK(first_error(Product::U65, [](EthosUStreamWriter& w) {
          w.set(kNpuSetBlockdep, 4);
          w.address(kNpuSetIfmBase0, uint64_t{1} << 41);
        }) == WriterError::ReservedBits);
  // Out of memory at every allocation of a growing list.
  for (uint32_t n = 0; n < 8; ++n) {
    const uint64_t before = arena.live_heap_allocations();
    {
      List<uint32_t> list(arena);
      EthosUStreamWriter w(list, Product::U65);
      arena.fail_after(n);
      for (uint16_t i = 0; i < 300; ++i) w.set1(kNpuSetOfmScale, 0, i);
      arena.clear_failures();
      CHECK(w.error() == WriterError::OutOfMemory || n >= 7);
    }
    CHECK(arena.live_heap_allocations() == before);
  }
}

void test_bounds() {
  DmaArena arena;
  for (Product product : {Product::U55, Product::U65, Product::U85}) {
    bool ok = false;
    const StreamCheck add = run(product, add_stream(arena, product), &ok);
    CHECK(ok && add.error == StreamError::None);
    // IFM 0 + 3*32 + 3*8 + 7 + 1 = 128; IFM2 from 128 to 256; OFM from 256 to 384.
    CHECK(add.region_end[1] == 384 && add.used == 0x02 && add.written == 0x02 && add.operations == 1 && add.stop_mask == 0xFFFF);

    const StreamCheck conv = run(product, conv_stream(arena, product), &ok);
    CHECK(ok);
    // DMA reads region 0 [0, 320), writes region 2 [32, 352); the convolution reads scales [32, 192) and weights [192, 352) in region 2; the IFM
    // (4x4x8 from 3x3 stride 1 over a 2x2 OFM) to 128 in region 1; the NHCWB16 OFM 512 + 1*32 + 1*16 + 16 = 576.
    CHECK(conv.region_end[0] == 320 && conv.region_end[2] == 352 && conv.region_end[1] == 576);
    CHECK(conv.used == 0x07 && conv.written == 0x06 && conv.operations == 2);
  }
}

// Builds a stream from a base one with the operation's words replaced: a small helper to make variations.
struct Edit {
  uint16_t code;
  uint16_t param;
  uint32_t payload;
};
std::vector<uint32_t> with(const std::vector<uint32_t>& base, std::initializer_list<Edit> edits) {
  std::vector<uint32_t> out;
  // Insert the edits just before the first operation of `base` that is not a DMA (the compute operation).
  size_t i = 0;
  bool inserted = false;
  while (i < base.size()) {
    const uint16_t code = static_cast<uint16_t>(base[i]);
    const bool cmd1 = (code & 0x4000) != 0;
    if (!inserted && (code == kNpuOpConv || code == kNpuOpElementwise || code == kNpuOpPool || code == kNpuOpDepthwise)) {
      for (const Edit& e : edits) {
        out.push_back(command_word(e.code, e.param));
        if (is_cmd1(e.code)) out.push_back(e.payload);
      }
      inserted = true;
    }
    out.push_back(base[i]);
    if (cmd1 && i + 1 < base.size()) out.push_back(base[i + 1]);
    i += cmd1 ? 2 : 1;
  }
  return out;
}

void test_rejects() {
  DmaArena arena;
  const std::vector<uint32_t> add = add_stream(arena, Product::U65);
  auto error_of = [&](Product product, const std::vector<uint32_t>& words) { return run(product, words).error; };
  // Length rules.
  CHECK(error_of(Product::U65, {}) == StreamError::BadLength);
  {
    EthosUStreamValidator validator(target_of(Product::U65));
    StreamCheck check;
    const uint8_t odd[6] = {0, 0, 0xFF, 0xFF, 0, 0};
    CHECK(!validator.check(ConstByteView(odd, 6), &check) && check.error == StreamError::BadLength);
  }
  CHECK(error_of(Product::U65, {0xFFFF0000}) == StreamError::None);                  // the minimal stream (18 item 4)
  CHECK(error_of(Product::U65, {0x00000001}) == StreamError::MissingStop);           // NPU_OP_IRQ alone
  CHECK(error_of(Product::U65, {0xFFFF0000, 0xFFFF0000}) == StreamError::EarlyStop);
  CHECK(error_of(Product::U65, {0x00014024}) == StreamError::Truncated);             // a CMD1 without its payload
  CHECK(error_of(Product::U65, {0x00000004, 0xFFFF0000}) == StreamError::UnknownCommand);
  CHECK(error_of(Product::U65, {0x00000400, 0xFFFF0000}) == StreamError::ReservedHeader);   // bit 10
  CHECK(error_of(Product::U65, {0x00008000, 0xFFFF0000}) == StreamError::ReservedHeader);   // control 2
  CHECK(error_of(Product::U85, {0x00000007, 0xFFFF0000}) == StreamError::Refused);          // RESIZE
  CHECK(error_of(Product::U85, {0x00004100, 0x00000008, 0xFFFF0000}) == StreamError::Refused);   // BRANCH
  CHECK(error_of(Product::U65, {0x00004100, 0x00000008, 0xFFFF0000}) == StreamError::Refused);
  CHECK(error_of(Product::U55, {0x000040A0, 0, 0xFFFF0000}) == StreamError::Refused);       // USER_DEFINED0
  CHECK(error_of(Product::U55, {0x8001010F, 0xFFFF0000}) == StreamError::Refused);          // custom_dma_cs
  CHECK(error_of(Product::U65, {0x0004012F, 0xFFFF0000}) == StreamError::ReservedBits);     // BLOCKDEP 4 on U65
  CHECK(error_of(Product::U55, {0x00014000, 0, 0xFFFF0000}) == StreamError::ReservedBits);  // U55: no address bits 39:32
  CHECK(error_of(Product::U65, {0x00014000, 0, 0xFFFF0000}) == StreamError::None);
  CHECK(error_of(Product::U65, {0x00004023, 1u << 20, 0xFFFF0000}) == StreamError::ReservedBits);   // SCALE_LENGTH 20 bits

  // An operation with a parameter it needs not set in this stream.
  {
    std::vector<uint32_t> words = {command_word(kNpuSetOfmWidthM1, 0), command_word(kNpuOpElementwise, 1), 0xFFFF0000};
    const StreamCheck check = run(Product::U65, words);
    CHECK(check.error == StreamError::Unset && check.word == 1 && check.code == kNpuSetOfmHeightM1);
  }
  CHECK(error_of(Product::U65, add) == StreamError::None);
  // Field values the document does not define.
  CHECK(error_of(Product::U65, with(add, {{kNpuSetIfmPrecision, 3u << 2, 0}})) == StreamError::BadField);   // 64-bit
  CHECK(error_of(Product::U65, with(add, {{kNpuSetIfmPrecision, 2u << 6, 0}})) == StreamError::BadField);   // format 2
  {
    std::vector<uint32_t> words = add;
    for (uint32_t& w : words) {
      if (w == command_word(kNpuOpElementwise, 1)) w = command_word(kNpuOpElementwise, 0x0A);   // LSR is U85 only
    }
    CHECK(error_of(Product::U65, words) == StreamError::BadField);
  }
  // Alignment (9.2): an NHWC base or stride not a multiple of the element size; NHCWB16 strides not multiples of 16.
  CHECK(error_of(Product::U65, with(add, {{kNpuSetIfmPrecision, 1u << 2, 0}, {kNpuSetIfmBase0, 0, 1}})) == StreamError::Misaligned);
  CHECK(error_of(Product::U65, with(add, {{kNpuSetIfmPrecision, 1u << 6, 0}, {kNpuSetIfmStrideY, 0, 40}})) == StreamError::Misaligned);
  // U65: NHWC maps use tile 0 only; tiles are allowed with NHCWB16 and on U85.
  {
    const std::vector<Edit> split = {{kNpuSetIfmWidth0M1, 1, 0}, {kNpuSetIfmBase1, 0, 1024}};
    CHECK(error_of(Product::U65, with(add, {split[0], split[1]})) == StreamError::NhwcTiles);
    const std::vector<uint32_t> add85 = add_stream(arena, Product::U85);
    bool ok = false;
    const StreamCheck check = run(Product::U85, with(add85, {split[0], split[1]}), &ok);
    // Tile 0 is 4 rows x 2 columns from 0; tile 1 the other 2 columns from 1024: 1024 + 3*32 + 1*8 + 8 = 1136.
    CHECK(ok && check.region_end[1] == 1136);
  }
  // SHRAM layout: IFM2_IB_START <= IFM_IB_END <= AB_START <= 48.
  CHECK(error_of(Product::U65, with(add, {{kNpuSetAbStart, 40, 0}})) == StreamError::BadLayout);
  CHECK(error_of(Product::U65, with(add, {{kNpuSetIfm2IbStart, 47, 0}})) == StreamError::BadLayout);
  // A map past the 40-bit space (U55: the 32-bit space).
  CHECK(error_of(Product::U65, with(add, {{kNpuSetOfmBase0, 0xFF, 0xFFFFFFC0}})) == StreamError::OutOfRange);
  {
    const std::vector<uint32_t> add55 = add_stream(arena, Product::U55);
    CHECK(error_of(Product::U55, with(add55, {{kNpuSetOfmBase0, 0, 0xFFFFFF90}})) == StreamError::OutOfRange);
  }
  // U85 transpose and reverse, storage "none" on a read map, matmul, chained maps.
  {
    const std::vector<uint32_t> add85 = add_stream(arena, Product::U85);
    CHECK(error_of(Product::U85, with(add85, {{kNpuSetOfmPrecision, kGlobalScale | (1u << 11), 0}})) == StreamError::Unsupported);
    CHECK(error_of(Product::U85, with(add85, {{kNpuSetOfmPrecision, kGlobalScale | (1u << 9), 0}})) == StreamError::Unsupported);
    CHECK(error_of(Product::U85, with(add85, {{kNpuSetIfm2Precision, 3u << 14, 0}})) == StreamError::Unsupported);
    bool ok = false;
    const StreamCheck chained = run(Product::U85, with(add85, {{kNpuSetIfm2Precision, 2u << 14, 0}}), &ok);
    CHECK(ok && chained.region_end[1] == 384);   // IFM2 in the chain buffer: no bytes, IFM and OFM as before
    const StreamCheck scalar = run(Product::U85, with(add85, {{kNpuSetIfm2Broadcast, 8, 0}, {kNpuSetIfmBroadcast, 3, 0}}), &ok);
    // IFM broadcast in H and W: one row of one column of 8 channels (8 bytes); IFM2 a scalar; OFM to 384.
    CHECK(ok && scalar.region_end[1] == 384);
    const std::vector<uint32_t> conv85 = conv_stream(arena, Product::U85);
    std::vector<uint32_t> matmul = conv85;
    for (uint32_t& w : matmul) {
      if (w == command_word(kNpuOpConv, 0)) w = command_word(kNpuOpConv, 1);
    }
    CHECK(error_of(Product::U85, matmul) == StreamError::Unsupported);
  }
  // Kernel and padding: stride 4 is not encodable; padding that leaves no IFM.
  {
    const std::vector<uint32_t> conv = conv_stream(arena, Product::U65);
    CHECK(error_of(Product::U65, with(conv, {{kNpuSetKernelStride, 0x41, 0}})) == StreamError::BadField);   // stride_x - 1 = 3
    CHECK(error_of(Product::U65, with(conv, {{kNpuSetKernelWidthM1, 0, 0}, {kNpuSetIfmPadLeft, 1, 0}, {kNpuSetIfmPadRight, 2, 0}})) ==
          StreamError::NegativeExtent);   // (2-1)*1 + 1 - 3 = -1
    bool ok = false;
    // Stride 2 and padding 1 on each side: IFM width (2-1)*2 + 3 - 2 = 3, height the same: 2*32 + 2*8 + 8 = 88.
    const StreamCheck padded = run(Product::U65, with(conv, {{kNpuSetKernelStride, 0x3, 0}, {kNpuSetIfmPadLeft, 1, 0}, {kNpuSetIfmPadRight, 1, 0},
                                                             {kNpuSetIfmPadTop, 1, 0}, {kNpuSetIfmPadBottom, 1, 0}}),
                                   &ok);
    CHECK(ok && padded.region_end[1] == 576);   // the OFM still reaches furthest in region 1
    // Weights not 16-byte aligned, a scale stream not a multiple of 16.
    CHECK(error_of(Product::U65, with(conv, {{kNpuSetWeightBase, 0, 200}})) == StreamError::Misaligned);
    CHECK(error_of(Product::U65, with(conv, {{kNpuSetScaleLength, 0, 100}})) == StreamError::Misaligned);
    // U65-512 in dual-core mode: the second weight and scale streams are needed and bounded.
    StreamTarget dual = target_of(Product::U65);
    dual.cores = 2;
    EthosUStreamValidator validator(dual);
    StreamCheck check;
    std::vector<uint32_t> parallel = with(conv, {{kNpuSetParallelMode, 1, 0}});
    CHECK(!validator.check(words_as_bytes(ArrayView<const uint32_t>(parallel.data(), parallel.size())), &check) && check.error == StreamError::Unset &&
          check.code == kNpuSetWeight1Base);
    parallel = with(conv, {{kNpuSetParallelMode, 1, 0}, {kNpuSetWeight1Base, 0, 4096}, {kNpuSetWeight1Length, 0, 64}, {kNpuSetScale1Base, 0, 8192},
                           {kNpuSetScale1Length, 0, 32}});
    CHECK(validator.check(words_as_bytes(ArrayView<const uint32_t>(parallel.data(), parallel.size())), &check) && check.region_end[2] == 8224);
  }
  // U85 with several weight decoders: one bounded stream per decoder; a fast-weight stream is never split.
  {
    StreamTarget wide = target_of(Product::U85);
    wide.weight_decoders = 2;
    EthosUStreamValidator validator(wide);
    StreamCheck check;
    const std::vector<uint32_t> conv85 = conv_stream(arena, Product::U85);
    CHECK(!validator.check(words_as_bytes(ArrayView<const uint32_t>(conv85.data(), conv85.size())), &check) && check.code == kNpuSetWeight1Base);
    const std::vector<uint32_t> fast = with(conv85, {{kNpuSetWeightFormat, 1, 0}});
    CHECK(validator.check(words_as_bytes(ArrayView<const uint32_t>(fast.data(), fast.size())), &check));
  }
}

void test_dma() {
  auto dma = [](Product product, uint16_t src_region, uint16_t dst_region, uint64_t src, uint64_t dst, uint64_t length, std::initializer_list<Edit> extra) {
    std::vector<uint32_t> words;
    auto put = [&](uint16_t code, uint16_t param, uint32_t payload) {
      words.push_back(command_word(code, param));
      if (is_cmd1(code)) words.push_back(payload);
    };
    put(kNpuSetDma0SrcRegion, src_region, 0);
    put(kNpuSetDma0DstRegion, dst_region, 0);
    put(kNpuSetDma0Src, static_cast<uint16_t>(src >> 32), static_cast<uint32_t>(src));
    put(kNpuSetDma0Dst, static_cast<uint16_t>(dst >> 32), static_cast<uint32_t>(dst));
    put(kNpuSetDma0Len, product == Product::U85 ? static_cast<uint16_t>(length >> 32) : 0, static_cast<uint32_t>(length));
    for (const Edit& e : extra) put(e.code, e.param, e.payload);
    put(kNpuOpDmaStart, 0, 0);
    put(kNpuOpDmaWait, 0, 0);
    put(kNpuOpStop, 0xFFFF, 0);
    return words;
  };
  bool ok = false;
  // 1D, U65: region 0 [16, 80) to region 3 [0, 64).
  StreamCheck c = run(Product::U65, dma(Product::U65, 0, 3, 16, 0, 64, {}), &ok);
  CHECK(ok && c.region_end[0] == 80 && c.region_end[3] == 64 && c.used == 0x09 && c.written == 0x08);
  // U65 allows unaligned external DMA (9.2); U55 and U85 want 16-byte alignment.
  CHECK(run(Product::U65, dma(Product::U65, 0, 3, 3, 5, 7, {})).error == StreamError::None);
  CHECK(run(Product::U55, dma(Product::U55, 0, 3, 3, 5, 7, {})).error == StreamError::Misaligned);
  CHECK(run(Product::U85, dma(Product::U85, 0, 3, 16, 32, 24, {})).error == StreamError::Misaligned);
  // The LUT upload (internal destination 0x103, 11.5): bounded by the LUT / SHRAM, no region written.
  c = run(Product::U85, dma(Product::U85, 0, 0x103, 0, 0, 2048, {}), &ok);
  CHECK(ok && c.used == 0x01 && c.written == 0 && c.region_end[0] == 2048);
  CHECK(run(Product::U85, dma(Product::U85, 0, 0x103, 0, 1024, 2048, {})).error == StreamError::OutOfRange);
  CHECK(run(Product::U65, dma(Product::U65, 0, 0x103, 0, 47104, 256, {})).error == StreamError::None);
  CHECK(run(Product::U65, dma(Product::U65, 0, 0x103, 0, 47104, 2048, {})).error == StreamError::None);   // the whole 2 KiB LUT area
  CHECK(run(Product::U65, dma(Product::U65, 0, 0x103, 0, 47104, 2064, {})).error == StreamError::OutOfRange);
  CHECK(run(Product::U65, dma(Product::U65, 0, 0x103, 0, 47100, 256, {})).error == StreamError::Misaligned);
  CHECK(run(Product::U65, dma(Product::U65, 0x100, 1, 0, 0, 16, {})).error == StreamError::Unsupported);   // internal source
  // 2D on U85 with a negative source stride: rows of 16 at 1024, 4 rows -32 apart (or, as a skip, -16): from 928 to 1040.
  c = run(Product::U85, dma(Product::U85, 1u << 9, 1, 1024, 0, 16, {{kNpuSetDma0Size0, 4, 0}, {kNpuSetDma0SrcStride0, 0xFF, 0xFFFFFFE0},
                                                                     {kNpuSetDma0DstStride0, 0, 16}}),
          &ok);
  // Destination: 4 rows 16 apart from 0, or 32 apart as a skip: to 3*32 + 16 = 112.
  CHECK(ok && c.region_end[0] == 1040 && c.region_end[1] == 112);
  // A negative stride that reaches below the start of the region.
  CHECK(run(Product::U85, dma(Product::U85, 1u << 9, 1, 32, 0, 16, {{kNpuSetDma0Size0, 4, 0}, {kNpuSetDma0SrcStride0, 0xFF, 0xFFFFFFE0},
                                                                    {kNpuSetDma0DstStride0, 0, 16}}))
            .error == StreamError::OutOfRange);
  // 3D on U65 (one pair of skips for both sides): 2 planes of 3 rows of 16 with skips 16 and 32. Row step 32 (skip reading) or 16 (stride reading);
  // plane step 3*32 + 32 = 128: [0, 128 + 64 + 16) = 208.
  c = run(Product::U65, dma(Product::U65, 2u << 9, (2u << 9) | 1, 0, 0, 16, {{kNpuSetDma0Size0, 3, 0}, {kNpuSetDma0Size1, 2, 0},
                                                                              {kNpuSetDma0Skip0, 0, 16}, {kNpuSetDma0Skip1, 0, 32}}),
          &ok);
  CHECK(ok && c.region_end[0] == 208 && c.region_end[1] == 208);
  // U65: the two stride modes must agree; U55: 1D only; mode 3 undefined.
  CHECK(run(Product::U65, dma(Product::U65, 1u << 9, 1, 0, 0, 16, {{kNpuSetDma0Size0, 3, 0}, {kNpuSetDma0Skip0, 0, 16}})).error == StreamError::BadField);
  CHECK(run(Product::U55, dma(Product::U55, 1u << 9, 1u << 9, 0, 0, 16, {})).error == StreamError::BadField);
  CHECK(run(Product::U85, dma(Product::U85, 3u << 9, 1, 0, 0, 16, {})).error == StreamError::BadField);
  // 2D without its repeat count set.
  c = run(Product::U85, dma(Product::U85, 1u << 9, 1, 0, 0, 16, {}));
  CHECK(c.error == StreamError::Unset && c.code == kNpuSetDma0Size0);
  // U85 indexed mode is not boundable.
  CHECK(run(Product::U85, dma(Product::U85, 1u << 11, 1, 0, 0, 16, {})).error == StreamError::Unsupported);
  // A zero-length transfer touches nothing.
  c = run(Product::U65, dma(Product::U65, 0, 3, 0, 0, 0, {}), &ok);
  CHECK(ok && c.used == 0);
}

// Every truncated prefix of a valid stream is refused; every single-bit flip is either refused or still bounded inside the address space, and a flip
// into a reserved bit of a header is always refused.
void test_truncation_and_flips() {
  DmaArena arena;
  for (Product product : {Product::U55, Product::U65, Product::U85}) {
    for (int which = 0; which < 2; ++which) {
      const std::vector<uint32_t> base = which == 0 ? add_stream(arena, product) : conv_stream(arena, product);
      const std::vector<uint8_t> bytes(reinterpret_cast<const uint8_t*>(base.data()), reinterpret_cast<const uint8_t*>(base.data()) + base.size() * 4);
      EthosUStreamValidator validator(target_of(product));
      StreamCheck check;
      CHECK(validator.check(ConstByteView(bytes.data(), bytes.size()), &check));
      for (size_t n = 0; n < bytes.size(); ++n) {
        std::vector<uint8_t> prefix(bytes.begin(), bytes.begin() + static_cast<long>(n));
        CHECK(!validator.check(ConstByteView(prefix.data(), prefix.size()), &check));
      }
      // Which words are headers.
      std::vector<bool> header(base.size(), false);
      for (size_t i = 0; i < base.size();) {
        header[i] = true;
        i += is_cmd1(static_cast<uint16_t>(base[i])) ? 2 : 1;
      }
      const uint64_t limit = uint64_t{1} << (product == Product::U55 ? 32 : 40);
      for (size_t bit = 0; bit < bytes.size() * 8; ++bit) {
        std::vector<uint8_t> flipped = bytes;
        flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        const bool ok = validator.check(ConstByteView(flipped.data(), flipped.size()), &check);
        if (ok) {
          for (uint64_t end : check.region_end) CHECK(end <= limit);
        }
        const size_t word = bit / 32;
        const uint32_t in_word = bit % 32;
        // Header bits 13:10 are reserved and bit 15 makes the control field 2 or 3; bit 14 turns the code into another one (CMD0 <-> CMD1).
        if (header[word] && ((in_word >= 10 && in_word <= 13) || in_word == 15)) CHECK(!ok);
        if (header[word] && in_word >= 16) {
          const cmd::CommandInfo* info = command_info(product, static_cast<uint16_t>(base[word]));
          if (info && ((info->param_mask >> (in_word - 16)) & 1u) == 0) CHECK(!ok);   // a reserved parameter bit
        }
        if (!header[word]) {   // a payload: its reserved bits
          const cmd::CommandInfo* info = command_info(product, static_cast<uint16_t>(base[word - 1]));
          if (info && ((info->payload_mask >> in_word) & 1u) == 0) CHECK(!ok);
        }
      }
    }
  }
}

void test_submit() {
  DmaArena arena;
  bool ok = false;
  const StreamCheck conv = run(Product::U65, conv_stream(arena, Product::U65), &ok);   // regions 0 (320), 1 (576), 2 (352, written)
  CHECK(ok);
  const uint32_t config = region_configuration(Product::U65);
  RegionBinding job;
  job.bound = 0x07;
  job.bytes[0] = 320;
  job.bytes[1] = 4096;
  job.bytes[2] = 352;
  uint32_t region = 99;
  CHECK(check_submit(conv, job, 0, Product::U65, config, &region) == SubmitError::None);
  // Region 2 from the SRAM instead of a buffer.
  RegionBinding sram = job;
  sram.bound = 0x03;
  sram.sram_bytes = 4096;
  CHECK(check_submit(conv, sram, 96 * 1024, Product::U65, config) == SubmitError::None);
  CHECK(check_submit(conv, sram, 2048, Product::U65, config, &region) == SubmitError::SramTooLarge && region == 2);
  sram.sram_bytes = 256;
  CHECK(check_submit(conv, sram, 96 * 1024, Product::U65, config, &region) == SubmitError::MissingBuffer && region == 2);
  sram.sram_bytes = 4096;
  sram.bound = 0x07;
  CHECK(check_submit(conv, sram, 96 * 1024, Product::U65, config) == SubmitError::SramAndBuffer);
  // A buffer too small, a used region without one, a buffer on an unused region, the stream as a region.
  RegionBinding bad = job;
  bad.bytes[1] = 575;
  CHECK(check_submit(conv, bad, 0, Product::U65, config, &region) == SubmitError::BufferTooSmall && region == 1);
  bad = job;
  bad.bound = 0x05;
  CHECK(check_submit(conv, bad, 0, Product::U65, config, &region) == SubmitError::MissingBuffer && region == 1);
  bad = job;
  bad.bound = 0x0F;
  bad.bytes[3] = 64;
  CHECK(check_submit(conv, bad, 0, Product::U65, config, &region) == SubmitError::UnusedBuffer && region == 3);
  bad = job;
  bad.stream_buffer = 0x01;
  CHECK(check_submit(conv, bad, 0, Product::U65, config, &region) == SubmitError::StreamAsRegion && region == 0);
  // U55: region 0 is on configuration 3 (port M1, read only, 7.4): a stream that writes it is refused; regions 1-7 are on port M0.
  std::vector<uint32_t> words = {command_word(kNpuSetDma0SrcRegion, 1), command_word(kNpuSetDma0DstRegion, 0), command_word(kNpuSetDma0Src, 0), 0,
                                 command_word(kNpuSetDma0Dst, 0), 0, command_word(kNpuSetDma0Len, 0), 16, command_word(kNpuOpDmaStart, 0), 0xFFFF0000};
  const StreamCheck to_zero = run(Product::U55, words, &ok);
  CHECK(ok && to_zero.written == 0x01);
  RegionBinding u55;
  u55.bound = 0x03;
  u55.bytes[0] = u55.bytes[1] = 16;
  CHECK(check_submit(to_zero, u55, 0, Product::U55, region_configuration(Product::U55), &region) == SubmitError::WriteOnReadPort && region == 0);
  words[1] = command_word(kNpuSetDma0DstRegion, 1);
  words[0] = command_word(kNpuSetDma0SrcRegion, 0);
  const StreamCheck to_one = run(Product::U55, words, &ok);
  CHECK(ok && check_submit(to_one, u55, 0, Product::U55, region_configuration(Product::U55)) == SubmitError::None);
  // The names exist.
  for (uint32_t e = 0; e <= static_cast<uint32_t>(SubmitError::WriteOnReadPort); ++e) CHECK(submit_error_name(static_cast<SubmitError>(e))[0] != '?');
  for (uint32_t e = 0; e <= static_cast<uint32_t>(StreamError::NhwcTiles); ++e) CHECK(stream_error_name(static_cast<StreamError>(e))[0] != '?');
  for (uint32_t e = 0; e <= static_cast<uint32_t>(WriterError::Refused); ++e) CHECK(writer_error_name(static_cast<WriterError>(e))[0] != '?');
}

}  // namespace

int main() {
  test_writer();
  test_bounds();
  test_rejects();
  test_dma();
  test_truncation_and_flips();
  test_submit();
  if (g_failed) {
    printf("EthosUStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosUStreamTest: all passed\n");
  return 0;
}
