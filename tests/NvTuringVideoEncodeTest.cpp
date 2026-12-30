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

// NVENC and NVJPG of docs/Hardware/Nvidia/TuringAndLater.md 13.4 (NvTuringVideoEncode): the magic words of the interface versions and
// the firmware's check of them, the setup structures of the three codecs, every buffer-address method of the five classes resolved per
// class against offsets written here as literals from TuringAndLater.VideoMethods.md (not taken from the generated header), with no two
// buffers of one class on one method, SET_CONTROL_PARAMS field by field, the multi-core methods, the status structures read back from
// literal offsets of TuringAndLater.VideoStructures.md with truncation and single-bit flips, and every refusal leaving the stream as it was.
#include <string.h>
#include <set>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEncode.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushCommand;
using hardware::nv_memfifo::NvMemFifoPushKind;
using hardware::nv_memfifo::NvMemFifoPushReader;
using hardware::nv_memfifo::NvMemFifoPushWriter;
using NB = NvTuringNvencBuffer;
using JB = NvTuringNvjpgBuffer;

namespace {

struct Delivered {
  uint32_t subc, method, value;
  bool operator==(const Delivered& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

std::vector<Delivered> decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words) {
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand cmd;
  std::vector<Delivered> out;
  while (reader.next(&cmd)) {
    if (cmd.kind == NvMemFifoPushKind::Immediate) {
      out.push_back({cmd.subchannel, cmd.method, cmd.value});
      continue;
    }
    for (uint64_t i = 0; i < cmd.data.size(); ++i) {
      const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing      ? cmd.method + 4 * static_cast<uint32_t>(i)
                         : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                                                                        : (i == 0 ? cmd.method : cmd.method + 4);
      out.push_back({cmd.subchannel, m, cmd.data[i]});
    }
  }
  CHECK(reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None);
  return out;
}

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

void expect(const NvMemFifoChip& chip, const NvMemFifoPushWriter& push, const std::vector<Delivered>& want) {
  const std::vector<Delivered> got = decode(chip, push.words());
  CHECK(got.size() == want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i) {
    if (!(got[i] == want[i])) {
      printf("  method %zu: got subc %u 0x%x = 0x%x, want subc %u 0x%x = 0x%x\n", i, got[i].subc, got[i].method, got[i].value,
             want[i].subc, want[i].method, want[i].value);
    }
    CHECK(got[i] == want[i]);
  }
}

constexpr uint16_t kC5b7 = 0xc5b7, kC7b7 = 0xc7b7, kC9b7 = 0xc9b7, kC9d1 = 0xc9d1, kE7d0 = 0xe7d0;
constexpr uint32_t kNone = 0xffffffffu;

uint32_t nvenc_method(uint16_t cls, NB buffer, uint32_t index = 0) {
  uint32_t m = 0;
  return nv_turing_nvenc_buffer_method(cls, buffer, index, &m) ? m : kNone;
}
uint32_t nvjpg_method(uint16_t cls, JB buffer, uint32_t index = 0) {
  uint32_t m = 0;
  return nv_turing_nvjpg_buffer_method(cls, buffer, index, &m) ? m : kNone;
}

void magic() {
  using I = NvTuringNvencInterface;
  CHECK(nv_turing_nvenc_magic(I::V7_0) == 0xc5b70006u && nv_turing_nvenc_magic(I::V7_2) == 0xc4b70006u &&
        nv_turing_nvenc_magic(I::V7_3) == 0xc7b70006u && nv_turing_nvenc_magic(I::V8_0) == 0xc8b70006u &&
        nv_turing_nvenc_magic(I::V8_2) == 0xc9b70006u);
  CHECK(nv_turing_nvenc_magic(static_cast<I>(9)) == 0);
  // The firmware compares the upper 24 bits: a later compatible revision passes, another version or class does not.
  CHECK(nv_turing_nvenc_magic_accepted(0xc9b70006u, I::V8_2) && nv_turing_nvenc_magic_accepted(0xc9b700ffu, I::V8_2));
  CHECK(!nv_turing_nvenc_magic_accepted(0xc9b70106u, I::V8_2) && !nv_turing_nvenc_magic_accepted(0xc8b70006u, I::V8_2));
  CHECK(!nv_turing_nvenc_magic_accepted(0xc5b70006u, I::V7_2) && !nv_turing_nvenc_magic_accepted(0, static_cast<I>(9)));
  CHECK(nv_turing_nvenc_application(NvTuringNvencCodec::H264) == 1 && nv_turing_nvenc_application(NvTuringNvencCodec::H265) == 3 &&
        nv_turing_nvenc_application(NvTuringNvencCodec::Av1) == 7);
  CHECK(nv_turing_nvjpg_application(NvTuringNvjpgOperation::Decode) == 1 && nv_turing_nvjpg_application(NvTuringNvjpgOperation::Encode) == 2);
}

void setup_structures() {
  using C = NvTuringNvencCodec;
  using I = NvTuringNvencInterface;
  struct Case {
    C codec;
    uint32_t bytes, timeout_offset;
  };
  // The sizes of 13.4 and the gpTimer_timeout_val offsets of the structures companion.
  const Case cases[] = {{C::H264, 512, 0x1fc}, {C::H265, 1024, 0x30c}, {C::Av1, 768, 0x2f8}};
  for (const Case& c : cases) {
    CHECK(nv_turing_nvenc_setup_bytes(c.codec) == c.bytes);
    std::vector<uint32_t> w(c.bytes / 4, 0xaaaaaaaau);
    CHECK(nv_turing_nvenc_setup_begin(ArrayView<uint32_t>(w.data(), w.size()), c.codec, I::V8_0, 81000000));
    for (uint32_t i = 0; i < w.size(); ++i) {
      const uint32_t want = i == 0 ? 0xc8b70006u : i == c.timeout_offset / 4 ? 81000000u : 0u;
      CHECK(w[i] == want);
    }
    const ArrayView<const uint32_t> view(w.data(), w.size());
    CHECK(nv_turing_nvenc_setup_accepted(view, c.codec, I::V8_0));
    CHECK(!nv_turing_nvenc_setup_accepted(view, c.codec, I::V8_2));
    // A bit flip in the magic word: the low byte (revision) is accepted, any other bit rejected.
    for (uint32_t bit = 0; bit < 32; ++bit) {
      w[0] ^= 1u << bit;
      CHECK(nv_turing_nvenc_setup_accepted(view, c.codec, I::V8_0) == (bit < 8));
      w[0] ^= 1u << bit;
    }
    // A zero timeout is refused and the structure left zeroed.
    CHECK(!nv_turing_nvenc_setup_begin(ArrayView<uint32_t>(w.data(), w.size()), c.codec, I::V8_0, 0));
    for (const uint32_t x : w) CHECK(x == 0);
    // Another size: refused, untouched.
    std::vector<uint32_t> short_view(c.bytes / 4 - 1, 0x55u);
    CHECK(!nv_turing_nvenc_setup_begin(ArrayView<uint32_t>(short_view.data(), short_view.size()), c.codec, I::V8_0, 1));
    for (const uint32_t x : short_view) CHECK(x == 0x55u);
    CHECK(!nv_turing_nvenc_setup_accepted(ArrayView<const uint32_t>(short_view.data(), short_view.size()), c.codec, I::V8_0));
  }
  // An interface version outside the list.
  std::vector<uint32_t> w(128, 1);
  CHECK(!nv_turing_nvenc_setup_begin(ArrayView<uint32_t>(w.data(), w.size()), C::H264, static_cast<I>(7), 1));
  // NVJPG's picture parameters.
  std::vector<uint32_t> p(4672 / 4, 0x77u);
  CHECK(nv_turing_nvjpg_pic_param_begin(ArrayView<uint32_t>(p.data(), p.size())));
  for (const uint32_t x : p) CHECK(x == 0);
  CHECK(!nv_turing_nvjpg_pic_param_begin(ArrayView<uint32_t>(p.data(), p.size() - 1)));
}

void nvenc_methods() {
  struct Row {
    NB buffer;
    uint32_t index;
    uint32_t c5b7, c7b7, c9b7;   // offsets of the VideoMethods companion, kNone where the class has no such method
  };
  const Row rows[] = {
      {NB::RefLuma, 0, 0x400, 0x400, 0x400},
      {NB::RefLuma, 15, 0x43c, 0x43c, 0x43c},
      {NB::RefLuma, 16, kNone, kNone, kNone},
      {NB::RefChroma, 0, 0x440, 0x440, 0x440},
      {NB::RefChroma, 3, 0x44c, 0x44c, 0x44c},
      {NB::RefChroma, 15, 0x47c, 0x47c, 0x47c},
      {NB::Av1ProbabilityIn, 0, kNone, kNone, 0x480},
      {NB::Av1ProbabilityOut, 0, kNone, kNone, 0x484},
      {NB::EntropyAboveCtx, 0, kNone, kNone, 0x488},
      {NB::EntropyAboveMv, 0, kNone, kNone, 0x48c},
      {NB::DeblockTopRow, 0, kNone, kNone, 0x490},
      {NB::DeblockLeftColumn, 0, kNone, kNone, 0x494},
      {NB::CdefLeftColumn, 0, kNone, kNone, 0x498},
      {NB::LrLeftColumn, 0, kNone, kNone, 0x49c},
      {NB::SsimRdoInputDenorm, 0, kNone, kNone, 0x4a0},
      {NB::SsimRdoOutputDenorm, 0, kNone, kNone, 0x4a4},
      {NB::Vp9Probability, 0, 0x528, 0x528, 0x4a8},
      {NB::Vp9CurTemporal, 0, 0x52c, 0x52c, 0x4ac},
      {NB::Vp9RefTemporal, 0, 0x530, 0x530, 0x4b0},
      {NB::Vp9CombinedLine, 0, 0x534, 0x534, 0x4b4},
      {NB::Vp9FilterLine, 0, 0x538, 0x538, 0x4b8},
      {NB::Vp9FilterColLine, 0, 0x53c, 0x53c, 0x4bc},
      {NB::Vp9MocompLuma, 0, 0x544, 0x544, 0x4c0},
      {NB::Vp9MocompChroma, 0, 0x548, 0x548, 0x4c4},
      {NB::PerCoreBitstream, 0, kNone, kNone, 0x4d0},
      {NB::PerCoreBitstream, 3, kNone, kNone, 0x500},
      {NB::PerCoreBitstream, 4, kNone, kNone, kNone},
      {NB::PerCoreVp9Counter, 1, kNone, kNone, 0x4e4},
      {NB::PerCoreTileData, 2, kNone, kNone, 0x4f8},
      {NB::Vp8RefLastLuma, 0, 0x500, 0x500, kNone},
      {NB::Vp8RefGoldenLuma, 0, 0x504, 0x504, kNone},
      {NB::Vp8RefAltrefLuma, 0, 0x508, 0x508, kNone},
      {NB::Vp8RefLastChroma, 0, 0x518, 0x518, kNone},
      {NB::Vp8RefGoldenChroma, 0, 0x51c, 0x51c, kNone},
      {NB::Vp8RefAltrefChroma, 0, 0x520, 0x520, kNone},
      {NB::Vp8EncStatus, 0, 0x510, 0x510, kNone},
      {NB::BitstreamResidual, 0, 0x514, 0x514, kNone},
      {NB::Vp9CounterData, 0, 0x524, 0x524, kNone},
      {NB::UcodeState, 0, 0x50c, 0x50c, 0x000},
      {NB::UcodeState, 1, kNone, kNone, kNone},
      {NB::EncryptParams, 0, kNone, 0x708, 0x708},
      {NB::RcData, 0, 0x70c, 0x70c, 0x70c},
      {NB::PictureSetup, 0, 0x710, 0x710, 0x710},
      {NB::CeaHints, 0, 0x714, 0x714, 0x714},
      {NB::EncodeStatus, 0, 0x718, 0x718, 0x718},
      {NB::Bitstream, 0, 0x71c, 0x71c, 0x71c},
      {NB::History, 0, 0x720, 0x720, 0x720},
      {NB::RcProcess, 0, 0x724, 0x724, 0x724},
      {NB::ColocIn, 0, 0x728, 0x728, 0x728},
      {NB::ColocOut, 0, 0x72c, 0x72c, 0x72c},
      {NB::OutRefLuma, 0, 0x730, 0x730, 0x730},
      {NB::CurrentPicture, 0, 0x734, 0x734, 0x734},
      {NB::MepredIn, 0, 0x738, 0x738, 0x738},
      {NB::MepredOut, 0, 0x73c, 0x73c, 0x73c},
      {NB::CurrentChromaU, 0, 0x740, 0x740, 0x740},
      {NB::CurrentChromaV, 0, 0x744, 0x744, 0x744},
      {NB::QpMap, 0, 0x748, 0x748, 0x748},
      {NB::OutRefChroma, 0, 0x74c, 0x74c, 0x74c},
      {NB::PartitionBuffer, 0, 0x750, 0x750, 0x750},
      {NB::CurPic1TaskStatus, 0, 0x758, kNone, kNone},
      {NB::CurPic2TaskStatus, 0, 0x75c, kNone, kNone},
      {NB::CurPicTaskStatus, 0, kNone, 0x758, 0x758},
      {NB::RefPicTaskStatus, 0, kNone, 0x75c, 0x75c},
      {NB::OutTaskStatus, 0, 0x760, 0x760, 0x760},
      {NB::MvHintsTaskStatus, 0, 0x764, 0x764, 0x764},
      {NB::OutScaleRefLuma, 0, kNone, 0x768, 0x768},
      {NB::OutScaleRefChroma, 0, kNone, 0x76c, 0x76c},
      {NB::OfsErrorPropagation, 0, kNone, 0x770, 0x770},
      {NB::DebugStatus, 0, kNone, kNone, 0x774},
      {NB::LambdaMap, 0, kNone, kNone, 0x778},
      {NB::HybridResult, 0, kNone, kNone, 0x77c},
      {NB::PictureSetup, 1, kNone, kNone, kNone},
  };
  for (const Row& r : rows) {
    const uint32_t got[3] = {nvenc_method(kC5b7, r.buffer, r.index), nvenc_method(kC7b7, r.buffer, r.index),
                             nvenc_method(kC9b7, r.buffer, r.index)};
    const uint32_t want[3] = {r.c5b7, r.c7b7, r.c9b7};
    for (uint32_t i = 0; i < 3; ++i) {
      if (got[i] != want[i]) printf("  buffer %u index %u class %u: got 0x%x want 0x%x\n", unsigned(r.buffer), r.index, i, got[i], want[i]);
      CHECK(got[i] == want[i]);
    }
  }
  // No two buffers (or elements) of one class share a method.
  for (const uint16_t cls : {kC5b7, kC7b7, kC9b7}) {
    std::set<uint32_t> seen;
    uint32_t total = 0;
    for (uint32_t buffer = 0; buffer <= static_cast<uint32_t>(NB::HybridResult); ++buffer) {
      for (uint32_t index = 0; index < 16; ++index) {
        const uint32_t m = nvenc_method(cls, static_cast<NB>(buffer), index);
        if (m == kNone) continue;
        CHECK(seen.insert(m).second);
        CHECK((m & 3) == 0 && m < 0x800);
        ++total;
      }
    }
    // Buffers per class (counted from the companion's class columns): the 32 reference planes, then 0xc5b7 the eight VP9, six VP8
    // reference, VP8 status, residual, VP9 counter and ucode-state buffers, the twenty 0x07xx buffers and its two task statuses (40);
    // 0xc7b7 the same eighteen and twenty plus encryption, two task statuses, two scaled references and OFS (44); 0xc9b7 ten AV1 and
    // SSIM buffers, eight VP9, 4 x 3 per-core, ucode state, the twenty, the same six as 0xc7b7, debug, lambda and hybrid (60).
    CHECK(total == (cls == kC5b7 ? 32u + 40u : cls == kC7b7 ? 32u + 44u : 32u + 60u));
  }
  // Classes of other engines or outside the companion.
  CHECK(nvenc_method(0xc4b7, NB::PictureSetup) == kNone && nvenc_method(0xc5b0, NB::PictureSetup) == kNone &&
        nvenc_method(kC9d1, NB::PictureSetup) == kNone);
}

void nvenc_builders() {
  const NvMemFifoChip chip = chip_of(0x194);
  uint32_t words[128] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 128));
  CHECK(push.method(1, 0x100, 0x11));   // something before: a refusal must keep it
  const uint64_t before = push.size();

  const NvTuringNvencBinding bindings[] = {{NB::PictureSetup, 0, 0x12'3456'7800ull},
                                           {NB::EncodeStatus, 0, 0x100},
                                           {NB::Bitstream, 0, 0xff'ffff'ff00ull},
                                           {NB::RefLuma, 2, 0x200},
                                           {NB::UcodeState, 0, 0x300}};
  CHECK(nv_turing_nvenc_bind(push, kC9b7, ArrayView<const NvTuringNvencBinding>(bindings)));
  expect(chip, push, {{1, 0x100, 0x11}, {4, 0x710, 0x12345678}, {4, 0x718, 0x1}, {4, 0x71c, 0xffffffff}, {4, 0x408, 0x2}, {4, 0x000, 0x3}});

  // Refusals, nothing appended: misaligned, at 2^40, a buffer the class lacks, an index past the end, no bindings, another engine.
  const uint64_t after = push.size();
  const NvTuringNvencBinding bad[][2] = {{{NB::PictureSetup, 0, 0x100}, {NB::EncodeStatus, 0, 0x180}},
                                         {{NB::PictureSetup, 0, 0x100}, {NB::Bitstream, 0, uint64_t{1} << 40}},
                                         {{NB::PictureSetup, 0, 0x100}, {NB::Vp8EncStatus, 0, 0x200}},
                                         {{NB::PictureSetup, 0, 0x100}, {NB::RefChroma, 16, 0x200}}};
  for (const auto& b : bad) CHECK(!nv_turing_nvenc_bind(push, kC9b7, ArrayView<const NvTuringNvencBinding>(b)));
  CHECK(!nv_turing_nvenc_bind(push, kC9b7, ArrayView<const NvTuringNvencBinding>()));
  CHECK(!nv_turing_nvenc_bind(push, 0xc5b0, ArrayView<const NvTuringNvencBinding>(bindings)));
  CHECK(push.size() == after && after > before && !push.failed());
  // A full stream: the group is taken back.
  uint32_t small[4] = {};
  NvMemFifoPushWriter tiny(chip, ArrayView<uint32_t>(small, 4));
  CHECK(!nv_turing_nvenc_bind(tiny, kC9b7, ArrayView<const NvTuringNvencBinding>(bindings)));
  CHECK(tiny.size() == 0 && !tiny.failed());

  // SET_CONTROL_PARAMS, every field (bits of the companion: 3:0 CODEC_TYPE, 4 TOPLEVEL, 8 FORCE_OUT_PIC, 9 FORCE_OUT_COL, 10 MEONLY,
  // 11 SLICE_STAT_ON, 12 GPTIMER_ON, 13 STOP_PROB_UPDATE, 14 DUMP_CYCLE_COUNT, 15 MPEC_STAT_ON, 16 DEBUG_MODE, 18:17 SUBFRAME_MODE,
  // 19 RCSTAT_WRITE, 20 RCSTAT_READ, 21 ENCRYPT_ON, 31:24 RCMODE).
  NvTuringNvencControl all;
  all.top_level = all.force_out_picture = all.force_out_coloc = all.motion_estimation_only = all.slice_statistics = true;
  all.gptimer = all.stop_probability_update = all.dump_cycle_count = all.mpec_statistics = all.debug_mode = true;
  all.subframe_mode = 2;
  all.rc_statistics_write = all.rc_statistics_read = all.encrypt = true;
  all.rate_control_mode = 0xa5;
  NvTuringNvencControl plain;   // H.264, GPTIMER_ON
  uint32_t cw[64] = {};
  NvMemFifoPushWriter c(chip, ArrayView<uint32_t>(cw, 64));
  CHECK(nv_turing_nvenc_control(c, kC5b7, all) && nv_turing_nvenc_control(c, kC9b7, plain));
  CHECK(nv_turing_nvenc_picture_index(c, kC7b7, 0x1234));
  expect(chip, c, {{4, 0x700, 0x3u | 0x10u | 0x1ff00u | (2u << 17) | (7u << 19) | (0xa5u << 24)}, {4, 0x700, 0x3u | 0x1000u},
                   {4, 0x704, 0x1234}});
  const uint64_t c_size = c.size();
  NvTuringNvencControl h265 = plain;
  h265.codec = NvTuringNvencCodec::H265;
  NvTuringNvencControl av1 = plain;
  av1.codec = NvTuringNvencCodec::Av1;
  NvTuringNvencControl subframe = plain;
  subframe.subframe_mode = 4;
  NvTuringNvencControl rcmode = plain;
  rcmode.rate_control_mode = 0x100;
  CHECK(!nv_turing_nvenc_control(c, kC9b7, h265) && !nv_turing_nvenc_control(c, kC9b7, av1) && !nv_turing_nvenc_control(c, kC9b7, subframe) &&
        !nv_turing_nvenc_control(c, kC9b7, rcmode) && !nv_turing_nvenc_control(c, kE7d0, plain));
  CHECK(!nv_turing_nvenc_picture_index(c, 0xc5b0, 1));
  CHECK(c.size() == c_size);

  // Cores (0xc9b7): SET_TOTAL_CORE_NUM 0x4c8, SET_PER_CORE_SET_CORE_INDEX(i) 0x4cc + 0x10 i.
  uint32_t kw[64] = {};
  NvMemFifoPushWriter k(chip, ArrayView<uint32_t>(kw, 64));
  const uint32_t three[] = {2, 0, 1};
  CHECK(nv_turing_nvenc_cores(k, kC9b7, ArrayView<const uint32_t>(three)));
  expect(chip, k, {{4, 0x4c8, 3}, {4, 0x4cc, 2}, {4, 0x4dc, 0}, {4, 0x4ec, 1}});
  const uint32_t five[] = {0, 1, 2, 3, 4};
  CHECK(!nv_turing_nvenc_cores(k, kC9b7, ArrayView<const uint32_t>(five)) && !nv_turing_nvenc_cores(k, kC9b7, ArrayView<const uint32_t>()) &&
        !nv_turing_nvenc_cores(k, kC7b7, ArrayView<const uint32_t>(three)));
  CHECK(decode(chip, k.words()).size() == 4);

  // The parts compose with the common methods of 13.2 (NvTuringVideoDecode): an application, the buffers, the control word, EXECUTE
  // and the completion release in one stream. This is not an encode sequence (none is published, 19): only that the builders agree.
  uint32_t sw[128] = {};
  NvMemFifoPushWriter s(chip, ArrayView<uint32_t>(sw, 128));
  CHECK(nv_turing_video_set_application(s, kC9b7, nv_turing_nvenc_application(NvTuringNvencCodec::H264)));
  CHECK(nv_turing_nvenc_bind(s, kC9b7, ArrayView<const NvTuringNvencBinding>(bindings, 2)));
  CHECK(nv_turing_nvenc_control(s, kC9b7, plain));
  NvTuringVideoExecute ex;
  CHECK(nv_turing_video_execute(s, kC9b7, ex));
  NvTuringVideoSemaphore sem;
  sem.address = 0x1000;
  sem.payload = 7;
  CHECK(nv_turing_video_semaphore(s, kC9b7, sem));
  const std::vector<Delivered> d = decode(chip, s.words());
  CHECK(d.size() == 9 && d[0].method == 0x200 && d[0].value == 1 && d[1].method == 0x710 && d[3].method == 0x700 && d[4].method == 0x300 &&
        d[8].method == 0x304);
}

// The fields of nvenc_pic_stat_s this file reads, as byte ranges of the companion; a flipped bit must change exactly the one field
// whose range holds it, and a bit of a member not read must change nothing.
struct Range {
  uint32_t lo_bit, bits;
};
const Range kPicStatRanges[] = {{0x00 * 8, 32}, {0x04 * 8, 2},  {0x04 * 8 + 2, 30}, {0x08 * 8, 32}, {0x0c * 8, 32}, {0x10 * 8, 16},
                                {0x12 * 8, 16}, {0x16 * 8, 16}, {0x18 * 8, 32},     {0x1c * 8, 32}, {0x20 * 8, 32}, {0x24 * 8, 32},
                                {0x28 * 8, 16}, {0x2a * 8, 16}, {0x44 * 8, 16},     {0x46 * 8, 16}, {0x58 * 8, 64}};

std::vector<uint64_t> pic_fields(const NvTuringNvencPicStatus& s) {
  return {s.picture_index,     s.error_status,    s.ucode_error_status,       s.total_bit_count,   s.type1_bit_count,   s.picture_type,
          s.slices,            s.average_qp,      s.cycle_count,              uint32_t(s.hrd_fullness), s.bitstream_start, s.last_valid_byte,
          s.intra_macroblocks, s.inter_macroblocks, s.min_qp,                 s.max_qp,            s.distortion_ssd};
}

void put(std::vector<uint32_t>& w, uint32_t byte, uint32_t bytes, uint64_t value) {
  for (uint32_t i = 0; i < bytes; ++i) {
    const uint32_t at = byte + i;
    w[at / 4] = (w[at / 4] & ~(0xffu << (8 * (at % 4)))) | (uint32_t((value >> (8 * i)) & 0xff) << (8 * (at % 4)));
  }
}

void nvenc_status() {
  std::vector<uint32_t> w(32, 0);
  put(w, 0x00, 4, 41);
  put(w, 0x04, 4, 2u | (5u << 2));
  put(w, 0x08, 4, 123456);
  put(w, 0x0c, 4, 777);
  put(w, 0x10, 2, 2);
  put(w, 0x12, 2, 4);
  put(w, 0x14, 2, 0xdead);   // ave_activity: not read
  put(w, 0x16, 2, 27);
  put(w, 0x18, 4, 99999);
  put(w, 0x1c, 4, uint32_t(-5));
  put(w, 0x20, 4, 0x40);
  put(w, 0x24, 4, 0x1234);
  put(w, 0x28, 2, 300);
  put(w, 0x2a, 2, 900);
  put(w, 0x44, 2, 20);
  put(w, 0x46, 2, 35);
  put(w, 0x58, 8, 0x1122334455667788ull);
  NvTuringNvencPicStatus s;
  CHECK(nv_turing_nvenc_read_pic_status(ArrayView<const uint32_t>(w.data(), w.size()), &s));
  CHECK(s.picture_index == 41 && s.error_status == 2 && s.ucode_error_status == 5 && s.total_bit_count == 123456 && s.type1_bit_count == 777);
  CHECK(s.picture_type == 2 && s.slices == 4 && s.average_qp == 27 && s.cycle_count == 99999 && s.hrd_fullness == -5);
  CHECK(s.bitstream_start == 0x40 && s.last_valid_byte == 0x1234 && s.intra_macroblocks == 300 && s.inter_macroblocks == 900);
  CHECK(s.min_qp == 20 && s.max_qp == 35 && s.distortion_ssd == 0x1122334455667788ull);
  CHECK(!s.ok() && s.known_error());
  NvTuringNvencPicStatus k;
  k.ucode_error_status = 28;
  CHECK(k.known_error());
  k.ucode_error_status = 29;   // TOTAL_ERR_CODES
  CHECK(!k.known_error());
  CHECK(NvTuringNvencPicStatus{}.ok());
  // Truncated: refused.
  CHECK(!nv_turing_nvenc_read_pic_status(ArrayView<const uint32_t>(w.data(), 31), &s));
  // Every bit of the structure flipped once.
  const std::vector<uint64_t> base = pic_fields(s);
  for (uint32_t bit = 0; bit < 128 * 8; ++bit) {
    w[bit / 32] ^= 1u << (bit % 32);
    NvTuringNvencPicStatus f;
    CHECK(nv_turing_nvenc_read_pic_status(ArrayView<const uint32_t>(w.data(), w.size()), &f));
    const std::vector<uint64_t> got = pic_fields(f);
    uint32_t changed = 0, expected = 0;
    for (size_t i = 0; i < got.size(); ++i) changed += got[i] != base[i];
    for (const Range& r : kPicStatRanges) expected += bit >= r.lo_bit && bit < r.lo_bit + r.bits;
    CHECK(changed == expected);
    w[bit / 32] ^= 1u << (bit % 32);
  }
}

void nvjpg_methods() {
  struct Row {
    JB buffer;
    uint32_t index;
    uint32_t c9d1, e7d0;
  };
  const Row rows[] = {
      {JB::PictureSetup, 0, 0x708, 0x708}, {JB::Status, 0, 0x70c, 0x70c},   {JB::Bitstream, 0, 0x714, 0x710}, {JB::Bitstream, 4, 0x794, kNone},
      {JB::Bitstream, 5, kNone, kNone},    {JB::Picture, 0, 0x718, 0x714},  {JB::Picture, 1, 0x738, kNone},   {JB::ChromaU, 0, 0x71c, 0x718},
      {JB::ChromaU, 2, 0x75c, kNone},      {JB::ChromaV, 0, 0x720, 0x71c},  {JB::ChromaV, 3, 0x780, kNone},   {JB::GpTimer, 0, 0x7b0, kNone},
      {JB::Status, 1, kNone, kNone},
  };
  for (const Row& r : rows) {
    CHECK(nvjpg_method(kC9d1, r.buffer, r.index) == r.c9d1);
    CHECK(nvjpg_method(kE7d0, r.buffer, r.index) == r.e7d0);
  }
  for (const uint16_t cls : {kC9d1, kE7d0}) {
    std::set<uint32_t> seen;
    for (uint32_t buffer = 0; buffer <= static_cast<uint32_t>(JB::GpTimer); ++buffer) {
      for (uint32_t index = 0; index < 8; ++index) {
        const uint32_t m = nvjpg_method(cls, static_cast<JB>(buffer), index);
        if (m != kNone) CHECK(seen.insert(m).second);
      }
    }
    // The core indices (0x710 + 0x20 i on 0xc9d1) and SET_PICTURE_INDEX / SET_TOTAL_CORE_NUM (0x704) are not buffers.
    CHECK(seen.count(0x704) == 0 && (cls == kE7d0 || seen.count(0x710) == 0));
    CHECK(seen.size() == (cls == kC9d1 ? 2u + 4u * 5u + 1u : 6u));
  }
  CHECK(nvjpg_method(kC9b7, JB::Status) == kNone && nvjpg_method(0xcfd1, JB::Status) == kNone);
}

void nvjpg_builders() {
  const NvMemFifoChip chip = chip_of(0x194);
  uint32_t words[128] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 128));
  const NvTuringNvjpgBinding single[] = {{JB::PictureSetup, 0, 0x10000}, {JB::Status, 0, 0x20000}, {JB::Bitstream, 0, 0x30000},
                                         {JB::Picture, 0, 0x40000},      {JB::ChromaU, 0, 0x50000}, {JB::ChromaV, 0, 0x60000}};
  CHECK(nv_turing_nvjpg_bind(push, kE7d0, ArrayView<const NvTuringNvjpgBinding>(single)));
  CHECK(nv_turing_nvjpg_picture_index(push, kE7d0, 9));
  NvTuringNvjpgControl ctl;
  ctl.dump_cycle_count = ctl.debug_mode = true;
  CHECK(nv_turing_nvjpg_control(push, kE7d0, ctl));
  expect(chip, push, {{4, 0x708, 0x100}, {4, 0x70c, 0x200}, {4, 0x710, 0x300}, {4, 0x714, 0x400}, {4, 0x718, 0x500}, {4, 0x71c, 0x600},
                      {4, 0x704, 9}, {4, 0x700, 7}});
  const uint64_t size = push.size();
  // 0xe7d0 has no cores, 0xc9d1 no SET_PICTURE_INDEX; per-core buffers past the single one are refused on 0xe7d0.
  const uint32_t two[] = {0, 1};
  CHECK(!nv_turing_nvjpg_cores(push, kE7d0, ArrayView<const uint32_t>(two)) && !nv_turing_nvjpg_picture_index(push, kC9d1, 1));
  const NvTuringNvjpgBinding second_core[] = {{JB::Picture, 1, 0x1000}};
  CHECK(!nv_turing_nvjpg_bind(push, kE7d0, ArrayView<const NvTuringNvjpgBinding>(second_core)));
  const NvTuringNvjpgBinding misaligned[] = {{JB::Status, 0, 0x1010}};
  CHECK(!nv_turing_nvjpg_bind(push, kC9d1, ArrayView<const NvTuringNvjpgBinding>(misaligned)));
  CHECK(!nv_turing_nvjpg_control(push, kC9b7, ctl));
  CHECK(push.size() == size);

  // 0xc9d1: two cores, each with its own bitstream and picture.
  uint32_t mw[128] = {};
  NvMemFifoPushWriter m(chip, ArrayView<uint32_t>(mw, 128));
  CHECK(nv_turing_nvjpg_cores(m, kC9d1, ArrayView<const uint32_t>(two)));
  const NvTuringNvjpgBinding cores[] = {{JB::Bitstream, 0, 0x100}, {JB::Picture, 0, 0x200}, {JB::Bitstream, 1, 0x300}, {JB::Picture, 1, 0x400},
                                        {JB::GpTimer, 0, 0x500}};
  CHECK(nv_turing_nvjpg_bind(m, kC9d1, ArrayView<const NvTuringNvjpgBinding>(cores)));
  NvTuringNvjpgControl plain;
  CHECK(nv_turing_nvjpg_control(m, kC9d1, plain));
  expect(chip, m, {{4, 0x704, 2}, {4, 0x710, 0}, {4, 0x730, 1}, {4, 0x714, 1}, {4, 0x718, 2}, {4, 0x734, 3}, {4, 0x738, 4}, {4, 0x7b0, 5},
                   {4, 0x700, 1}});
  const uint32_t six[] = {0, 1, 2, 3, 4, 5};
  CHECK(!nv_turing_nvjpg_cores(m, kC9d1, ArrayView<const uint32_t>(six)));
  const uint32_t five[] = {0, 1, 2, 3, 4};
  CHECK(nv_turing_nvjpg_cores(m, kC9d1, ArrayView<const uint32_t>(five)));
}

void nvjpg_status() {
  for (const NvTuringNvjpgOperation op : {NvTuringNvjpgOperation::Decode, NvTuringNvjpgOperation::Encode}) {
    // Both layouts: 0x00 bytes_offset / bitstream_size, 0x04 mcu_x, 0x08 mcu_y, 0x0c cycle_count, 0x10 error_status, 0x14 reserved.
    std::vector<uint32_t> w = {5000, 40, 30, 123, 0, 0xffffffffu, 0xffffffffu, 0xffffffffu};
    NvTuringNvjpgStatus s;
    CHECK(nv_turing_nvjpg_read_status(ArrayView<const uint32_t>(w.data(), w.size()), op, &s));
    CHECK(s.bytes == 5000 && s.mcu_x == 40 && s.mcu_y == 30 && s.cycle_count == 123 && s.error_status == 0 && s.ok());
    CHECK(!nv_turing_nvjpg_read_status(ArrayView<const uint32_t>(w.data(), 7), op, &s));
    for (uint32_t bit = 0; bit < 256; ++bit) {
      w[bit / 32] ^= 1u << (bit % 32);
      NvTuringNvjpgStatus f;
      CHECK(nv_turing_nvjpg_read_status(ArrayView<const uint32_t>(w.data(), w.size()), op, &f));
      const uint32_t word = bit / 32, mask = 1u << (bit % 32);
      CHECK(f.bytes == (word == 0 ? 5000 ^ mask : 5000u) && f.mcu_x == (word == 1 ? 40 ^ mask : 40u) &&
            f.mcu_y == (word == 2 ? 30 ^ mask : 30u) && f.cycle_count == (word == 3 ? 123 ^ mask : 123u) &&
            f.error_status == (word == 4 ? mask : 0u));
      CHECK(f.ok() == (word != 4));
      w[bit / 32] ^= 1u << (bit % 32);
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  magic();
  setup_structures();
  nvenc_methods();
  nvenc_builders();
  nvenc_status();
  nvjpg_methods();
  nvjpg_builders();
  nvjpg_status();
  return nvturingtest::report("NvTuringVideoEncodeTest");
}
