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

// The video builders of docs/Hardware/Nvidia/TuringAndLater.md 13.2 and 13.3: the common video methods and the NVDEC H.264 decode,
// decoded with MemoryAndFifo's pushbuffer reader and compared with method offsets, field positions and structure offsets written
// here as literals from TuringAndLater.VideoMethods.md and TuringAndLater.VideoStructures.md (not taken from the generated header);
// the H.264 structures word by word; the buffer-size formulas against hand-computed values; every refusal, and that a refused or
// short-buffer call leaves the stream and the structure as they were (zeroed for structures).
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoDecode.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushCommand;
using hardware::nv_memfifo::NvMemFifoPushKind;
using hardware::nv_memfifo::NvMemFifoPushReader;
using hardware::nv_memfifo::NvMemFifoPushWriter;

namespace {

struct Delivered {
  uint32_t subc, method, value;
  bool operator==(const Delivered& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

uint32_t decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, Delivered* out, uint32_t max) {
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand cmd;
  uint32_t n = 0;
  while (reader.next(&cmd)) {
    if (cmd.kind == NvMemFifoPushKind::Immediate) {
      if (n < max) out[n] = {cmd.subchannel, cmd.method, cmd.value};
      ++n;
      continue;
    }
    for (uint64_t i = 0; i < cmd.data.size(); ++i) {
      const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing      ? cmd.method + 4 * static_cast<uint32_t>(i)
                         : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                                                                        : (i == 0 ? cmd.method : cmd.method + 4);
      if (n < max) out[n] = {cmd.subchannel, m, cmd.data[i]};
      ++n;
    }
  }
  CHECK(reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None);
  return n;
}

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

void expect_n(const NvMemFifoChip& chip, const NvMemFifoPushWriter& push, const Delivered* want, uint32_t count) {
  Delivered got[128];
  const uint32_t n = decode(chip, push.words(), got, 128);
  CHECK(n == count);
  for (uint32_t i = 0; i < count && i < n; ++i) {
    if (!(got[i] == want[i])) {
      printf("  word %u: got subc %u method 0x%x value 0x%x, want subc %u method 0x%x value 0x%x\n", i, got[i].subc, got[i].method,
             got[i].value, want[i].subc, want[i].method, want[i].value);
    }
    CHECK(got[i] == want[i]);
  }
}

template <uint64_t N>
void expect(const NvMemFifoChip& chip, const NvMemFifoPushWriter& push, const Delivered (&want)[N]) {
  expect_n(chip, push, want, N);
}

void classes() {
  NvTuringVideoClass vc;
  CHECK(nv_turing_video_class(0xc5b0, &vc) && vc.engine == NvTuringVideoEngine::Nvdec && vc.mask_bit == 0);
  CHECK(nv_turing_video_class(0xc9b0, &vc) && vc.engine == NvTuringVideoEngine::Nvdec && vc.mask_bit == 3);
  // Not in the companion: written with the 0xc5b0 set (13.2).
  const uint16_t later[] = {0xc4b0, 0xb8b0, 0xcdb0, 0xcfb0};
  for (const uint16_t cls : later) {
    CHECK(nv_turing_video_class(cls, &vc) && vc.engine == NvTuringVideoEngine::Nvdec && vc.mask_bit == 0);
  }
  CHECK(nv_turing_video_class(0xc7b7, &vc) && vc.engine == NvTuringVideoEngine::Nvenc && vc.mask_bit == 1);
  CHECK(nv_turing_video_class(0xc9d1, &vc) && vc.engine == NvTuringVideoEngine::Nvjpg && vc.mask_bit == 0);
  CHECK(nv_turing_video_class(0xe7d0, &vc) && vc.engine == NvTuringVideoEngine::Nvjpg && vc.mask_bit == 1);
  CHECK(!nv_turing_video_class(0xc4b7, &vc));   // NVENC outside the companion
  CHECK(!nv_turing_video_class(0xcfd1, &vc));
  CHECK(!nv_turing_video_class(0xc597, &vc));   // 3D
  CHECK(!nv_turing_video_class(0xc6fa, &vc));   // OFA: no methods published
}

void common_methods() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t words[64] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 64));

  CHECK(nv_turing_video_set_application(push, 0xc5b0, 3));
  CHECK(nv_turing_video_set_application(push, 0xc9b0, 0x20));
  CHECK(nv_turing_video_set_application(push, 0xc9b7, 7));
  CHECK(nv_turing_video_set_application(push, 0xe7d0, 2));
  CHECK(nv_turing_video_set_watchdog(push, 0xc6b0, 0x12345678));
  expect(chip, push, {Delivered{4, 0x200, 3}, Delivered{4, 0x200, 0x20}, Delivered{4, 0x200, 7}, Delivered{4, 0x200, 2},
                      Delivered{4, 0x204, 0x12345678}});

  const uint64_t used = push.size();
  CHECK(!nv_turing_video_set_application(push, 0xc5b0, 0));
  CHECK(!nv_turing_video_set_application(push, 0xc5b0, 0xb));    // no NVDEC application 0xb
  CHECK(!nv_turing_video_set_application(push, 0xc5b0, 0x14));
  CHECK(!nv_turing_video_set_application(push, 0xc5b0, 0x21));
  CHECK(!nv_turing_video_set_application(push, 0xc7b7, 8));
  CHECK(!nv_turing_video_set_application(push, 0xc9d1, 3));
  CHECK(!nv_turing_video_set_application(push, 0xc597, 3));
  CHECK(!nv_turing_video_set_watchdog(push, 0xc4b7, 1));
  CHECK(push.size() == used && !push.failed());
}

void semaphores() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t words[64] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 64));

  NvTuringVideoSemaphore s;
  s.address = 0x12'3456'7890;
  s.payload = 0xcafe;
  CHECK(nv_turing_video_semaphore(push, 0xc5b0, s));
  // A = address bits 39:32 in 7:0, B = bits 31:0, C = payload, D = STRUCTURE_SIZE ONE, OPERATION RELEASE.
  expect(chip, push, {Delivered{4, 0x240, 0x12}, Delivered{4, 0x244, 0x34567890}, Delivered{4, 0x248, 0xcafe}, Delivered{4, 0x304, 0}});

  push.reset();
  s.address = 0xff'0000'0010;
  s.four_words = true;
  s.trap = true;
  s.awaken = true;
  s.flush_disable = true;
  CHECK(nv_turing_video_semaphore(push, 0xc9d1, s));   // NVJPG: same bits for these fields
  // STRUCTURE_SIZE FOUR (bit 0), AWAKEN_ENABLE (bit 8), OPERATION TRAP (17:16 = 3), FLUSH_DISABLE (bit 21).
  const uint32_t d = 1u | 1u << 8 | 3u << 16 | 1u << 21;
  expect(chip, push, {Delivered{4, 0x240, 0xff}, Delivered{4, 0x244, 0x10}, Delivered{4, 0x248, 0xcafe}, Delivered{4, 0x304, d}});
  push.reset();
  CHECK(nv_turing_video_semaphore(push, 0xc7b7, s));   // NVENC
  expect(chip, push, {Delivered{4, 0x240, 0xff}, Delivered{4, 0x244, 0x10}, Delivered{4, 0x248, 0xcafe}, Delivered{4, 0x304, d}});

  push.reset();
  NvTuringVideoSemaphore bad = s;
  bad.address = 0x1004;                                // four words need 16-byte alignment
  CHECK(!nv_turing_video_semaphore(push, 0xc5b0, bad));
  bad.four_words = false;
  bad.address = 0x1002;
  CHECK(!nv_turing_video_semaphore(push, 0xc5b0, bad));
  bad.address = uint64_t{1} << 40;
  CHECK(!nv_turing_video_semaphore(push, 0xc5b0, bad));
  CHECK(!nv_turing_video_semaphore(push, 0xc5c0, s));  // compute class
  CHECK(push.size() == 0 && !push.failed());

  // Room for the A-C run only: nothing appended.
  uint32_t small[4] = {};
  NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(small, 4));
  CHECK(!nv_turing_video_semaphore(short_push, 0xc5b0, s));
  CHECK(short_push.size() == 0 && !short_push.failed());
}

void executes() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t words[64] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 64));

  CHECK(nv_turing_video_execute(push, 0xc5b0, NvTuringVideoExecute{}));
  NvTuringVideoExecute e;
  e.notify = true;
  e.notify_on_begin = true;
  e.awaken = true;
  CHECK(nv_turing_video_execute(push, 0xc9d1, e));
  // NOTIFY bit 0, NOTIFY_ON bit 1, AWAKEN bit 8.
  expect(chip, push, {Delivered{4, 0x300, 0}, Delivered{4, 0x300, 0x103}});

  push.reset();
  NvTuringVideoExecute p;
  p.predicated = true;
  p.run_when_not_zero = true;
  p.predicate_address = 0xab'0000'1000;
  CHECK(nv_turing_video_execute(push, 0xc7b0, p));
  // SET_PREDICATION_OFFSET_UPPER 0x308 (7:0), _LOWER 0x30c, EXECUTE PREDICATION (bit 2) with PREDICATION_OP NOT_EQUAL_ZERO (bit 3).
  expect(chip, push, {Delivered{4, 0x308, 0xab}, Delivered{4, 0x30c, 0x1000}, Delivered{4, 0x300, 0xc}});
  push.reset();
  p.run_when_not_zero = false;
  CHECK(nv_turing_video_execute(push, 0xc9b7, p));
  expect(chip, push, {Delivered{4, 0x308, 0xab}, Delivered{4, 0x30c, 0x1000}, Delivered{4, 0x300, 0x4}});

  push.reset();
  CHECK(!nv_turing_video_execute(push, 0xc5b0, p));   // C5B0 has no predication methods
  CHECK(!nv_turing_video_execute(push, 0xc4b0, p));   // nor the classes written with its set
  CHECK(!nv_turing_video_execute(push, 0xc5b7, p));
  CHECK(!nv_turing_video_execute(push, 0xc9d1, p));   // NVJPG
  p.predicate_address = 0x1002;
  CHECK(!nv_turing_video_execute(push, 0xc7b0, p));
  p.predicate_address = uint64_t{1} << 40;
  CHECK(!nv_turing_video_execute(push, 0xc7b0, p));
  CHECK(push.size() == 0 && !push.failed());
}

void session_sizes() {
  NvTuringH264SessionSizes s;
  // 1920x1088: 120 x 68 macroblocks, 4 reference frames.
  CHECK(nv_turing_h264_session_sizes(120, 68, 4, &s));
  // coloc: align(68 * 120 * 64 - 63, 256) = 522240, times 5; mbhist align(12480, 256); history align(92160, 512).
  CHECK(s.coloc == 522240ull * 5 && s.mbhist == 12544 && s.history == 92160);
  // Odd map-unit height is rounded to 2 first: align(46 * 45 * 64 - 63, 256) = align(132417, 256) = 132608.
  CHECK(nv_turing_h264_session_sizes(45, 45, 0, &s));
  CHECK(s.coloc == 132608 && s.mbhist == 4864 && s.history == 34816);
  CHECK(nv_turing_h264_session_sizes(1, 1, 16, &s));
  CHECK(s.coloc == 256ull * 17 && s.mbhist == 256 && s.history == 1024);
  CHECK(!nv_turing_h264_session_sizes(0, 68, 4, &s));
  CHECK(!nv_turing_h264_session_sizes(120, 0, 4, &s));
  CHECK(!nv_turing_h264_session_sizes(1056, 68, 4, &s));
  CHECK(!nv_turing_h264_session_sizes(120, 1056, 4, &s));
  CHECK(!nv_turing_h264_session_sizes(120, 68, 17, &s));
}

void dpb_entries() {
  uint32_t w[4] = {0xaaaaaaaa, 0xaaaaaaaa, 0xaaaaaaaa, 0xaaaaaaaa};
  NvTuringH264Reference r;
  r.slot = 5;
  r.field_order_count[0] = 40;
  r.field_order_count[1] = 41;
  r.frame_index = 7;
  CHECK(nv_turing_h264_dpb_entry(ArrayView<uint32_t>(w), r));
  // index 6:0, col_idx 11:7, state 13:12 (3 frame), top_field_marking 20:17, bottom_field_marking 24:21 (1 short-term each).
  CHECK(w[0] == (5u | 5u << 7 | 3u << 12 | 1u << 17 | 1u << 21) && w[1] == 40 && w[2] == 41 && w[3] == 7);

  NvTuringH264Reference l;
  l.slot = 16;
  l.top_field = false;
  l.long_term = true;
  l.non_existing = true;
  l.is_field = true;
  l.frame_index = -1;
  CHECK(nv_turing_h264_dpb_entry(ArrayView<uint32_t>(w), l));
  // state 2 bottom field, is_long_term bit 14, not_existing 15, is_field 16, bottom marking 2 long-term.
  CHECK(w[0] == (16u | 16u << 7 | 2u << 12 | 1u << 14 | 1u << 15 | 1u << 16 | 2u << 21) && w[1] == 0 && w[2] == 0 &&
        w[3] == 0xffffffffu);

  NvTuringH264Reference bad = r;
  bad.slot = 17;
  CHECK(!nv_turing_h264_dpb_entry(ArrayView<uint32_t>(w), bad));
  CHECK(w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0);
  bad = r;
  bad.top_field = bad.bottom_field = false;
  CHECK(!nv_turing_h264_dpb_entry(ArrayView<uint32_t>(w), bad));
  CHECK(!nv_turing_h264_dpb_entry(ArrayView<uint32_t>(w, 3), r));
}

NvTuringH264Reference g_refs[2];

NvTuringH264Picture sample_picture() {
  NvTuringH264Picture p;
  p.bitstream_bytes = 1000;
  p.slice_count = 2;
  p.log2_max_pic_order_cnt_lsb_minus4 = 2;
  p.frame_mbs_only_flag = true;
  p.width_in_mbs = 120;
  p.height_in_map_units = 68;
  p.direct_8x8_inference_flag = true;
  p.log2_max_frame_num_minus4 = 4;
  p.chroma_format_idc = 1;
  p.max_num_ref_frames = 4;
  p.entropy_coding_mode_flag = true;
  p.bottom_field_pic_order_in_frame_present_flag = true;
  p.num_ref_idx_l0_default_active_minus1 = 2;
  p.num_ref_idx_l1_default_active_minus1 = 1;
  p.weighted_pred_flag = true;
  p.weighted_bipred_idc = 2;
  p.pic_init_qp_minus26 = -3;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 5;
  p.deblocking_filter_control_present_flag = true;
  p.transform_8x8_mode_flag = true;
  p.ref_pic_flag = true;
  p.frame_num = 200;
  p.field_order_count[0] = 10;
  p.field_order_count[1] = 11;
  p.current_slot = 3;
  p.luma_pitch = 1920;
  p.chroma_pitch = 1920;
  p.gob_height_log2 = 1;
  g_refs[0] = NvTuringH264Reference{};
  g_refs[0].slot = 0;
  g_refs[0].field_order_count[0] = 4;
  g_refs[0].field_order_count[1] = 5;
  g_refs[0].frame_index = 199;
  g_refs[1] = NvTuringH264Reference{};
  g_refs[1].slot = 1;
  g_refs[1].bottom_field = false;
  g_refs[1].long_term = true;
  g_refs[1].is_field = true;
  g_refs[1].field_order_count[0] = 2;
  g_refs[1].frame_index = 0;
  p.references = ArrayView<const NvTuringH264Reference>(g_refs, 2);
  return p;
}

bool all_zero(const uint32_t* w, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) {
    if (w[i] != 0) return false;
  }
  return true;
}

void picture() {
  static_assert(kNvTuringH264PictureWords == 191);   // 764 bytes
  uint32_t w[191];
  for (uint32_t& x : w) x = 0xaaaaaaaa;
  NvTuringH264Picture p = sample_picture();
  CHECK(nv_turing_h264_picture(ArrayView<uint32_t>(w), p));

  CHECK(all_zero(w, 13));                                         // encryption_params
  CHECK(w[0x34 / 4] == 0x0b010000 && w[0x38 / 4] == 0x0b010000);  // eos: 00 00 01 0b, twice
  CHECK(w[0x3c / 4] == 0 && w[0x40 / 4] == 0);
  CHECK(w[0x44 / 4] == 1);                                        // explicitEOSPresentFlag, hint_dump_en 0
  CHECK(w[0x48 / 4] == 1016);                                     // stream_len: bitstream + 16
  CHECK(w[0x4c / 4] == 2);                                        // slice_count
  CHECK(w[0x50 / 4] == 12544);                                    // mbhist_buffer_size
  CHECK(w[0x54 / 4] == 81000000);                                 // gptimer_timeout_value
  CHECK(w[0x58 / 4] == 2 && w[0x5c / 4] == 0 && w[0x60 / 4] == 1);
  CHECK(w[0x64 / 4] == 120 && w[0x68 / 4] == 68);
  CHECK(w[0x6c / 4] == 1);                                        // tileFormat 1, gob_height 0
  CHECK(w[0x70 / 4] == 1 && w[0x74 / 4] == 1 && w[0x78 / 4] == 2 && w[0x7c / 4] == 1);
  CHECK(w[0x80 / 4] == 1 && w[0x84 / 4] == 0 && w[0x88 / 4] == 1);
  CHECK(w[0x8c / 4] == 1920 && w[0x90 / 4] == 1920);
  CHECK(w[0x94 / 4] == 0 && w[0x98 / 4] == 1920 && w[0x9c / 4] == 0);     // luma_bot_offset = width in MBs * 16
  CHECK(w[0xa0 / 4] == 0 && w[0xa4 / 4] == 960 && w[0xa8 / 4] == 0);      // chroma_bot_offset = chroma pitch / 2
  CHECK(w[0xac / 4] == 360);                                      // HistBufferSize: 92160 / 256
  CHECK(w[0xb0 / 4] == (1u << 1 | 1u << 2 | 1u << 4 | 4u << 8 | 1u << 12 | 0x3du << 16 | 0x1eu << 22 | 5u << 27));
  CHECK(w[0xb4 / 4] == (2u | 3u << 2 | 3u << 9 | 200u << 14));
  CHECK(w[0xb8 / 4] == 10 && w[0xbc / 4] == 11);
  CHECK(w[0xc0 / 4] == (3u << 12 | 1u << 17 | 1u << 21) && w[0xc4 / 4] == 4 && w[0xc8 / 4] == 5 && w[0xcc / 4] == 199);
  CHECK(w[0xd0 / 4] == (1u | 1u << 7 | 1u << 12 | 1u << 14 | 1u << 16 | 2u << 17) && w[0xd4 / 4] == 2 && w[0xd8 / 4] == 0 &&
        w[0xdc / 4] == 0);
  CHECK(all_zero(w + 0xe0 / 4, (0x1c0 - 0xe0) / 4));               // unused dpb entries
  for (uint32_t i = 0x1c0 / 4; i < 0x2a0 / 4; ++i) CHECK(w[i] == 0x10101010);   // flat weight scales
  CHECK(all_zero(w + 0x2a0 / 4, (764 - 0x2a0) / 4));

  // Field coding: FrameHeightInMbs doubles; MBAFF on a frame; GOB height 16 rows (y_log2 4: gob_height 3); scaling lists.
  p.frame_mbs_only_flag = false;
  p.mb_adaptive_frame_field_flag = true;
  p.height_in_map_units = 34;
  p.gob_height_log2 = 4;
  p.has_scaling_lists = true;
  for (uint32_t l = 0; l < 6; ++l) {
    for (uint32_t i = 0; i < 16; ++i) p.weight_scale_4x4[l][i] = static_cast<uint8_t>(l * 16 + i);
  }
  for (uint32_t l = 0; l < 2; ++l) {
    for (uint32_t i = 0; i < 64; ++i) p.weight_scale_8x8[l][i] = static_cast<uint8_t>(0x80 + l * 64 + i);
  }
  p.lossless_ipred8x8_filter_enable = true;
  p.qpprime_y_zero_transform_bypass_flag = true;
  p.frame_surfaces = true;
  p.output_memory_layout = true;
  CHECK(nv_turing_h264_picture(ArrayView<uint32_t>(w), p));
  CHECK(w[0x60 / 4] == 0 && w[0x68 / 4] == 68);
  CHECK(w[0x6c / 4] == (1u | 3u << 2));
  CHECK((w[0xb0 / 4] & 1u) == 1);                                 // MbaffFrameFlag
  CHECK((w[0xb4 / 4] >> 30) == 3);                                // frame_surfaces, output_memory_layout
  CHECK(w[0x1c0 / 4] == 0x03020100 && w[0x1c0 / 4 + 23] == 0x5f5e5d5c);   // WeightScale[0] bytes 0-3, [5] bytes 12-15
  CHECK(w[0x220 / 4] == 0x83828180 && w[0x220 / 4 + 31] == 0xfffefdfc);
  CHECK(w[0x2d0 / 4] == 3);
  // A field picture: MbaffFrameFlag is 0 (MBAFF applies to frames only); bottom field and second field bits.
  p.field_pic_flag = true;
  p.bottom_field_flag = true;
  p.second_field = true;
  CHECK(nv_turing_h264_picture(ArrayView<uint32_t>(w), p));
  CHECK((w[0xb0 / 4] & 0xffu) == (1u << 1 | 1u << 2 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7));

  // Refusals leave the structure zeroed.
  struct Bad {
    void (*apply)(NvTuringH264Picture&);
  };
  const Bad bad[] = {
      {[](NvTuringH264Picture& q) { q.slice_count = 0; }},
      {[](NvTuringH264Picture& q) { q.width_in_mbs = 0; }},
      {[](NvTuringH264Picture& q) { q.height_in_map_units = 1056; }},
      {[](NvTuringH264Picture& q) { q.frame_num = 256; }},                       // MaxFrameNum 2^8
      {[](NvTuringH264Picture& q) { q.field_pic_flag = true; }},                 // with frame_mbs_only_flag
      {[](NvTuringH264Picture& q) { q.mb_adaptive_frame_field_flag = true; }},  // likewise
      {[](NvTuringH264Picture& q) { q.bottom_field_flag = true; }},              // without field_pic_flag
      {[](NvTuringH264Picture& q) { q.pic_init_qp_minus26 = -27; }},
      {[](NvTuringH264Picture& q) { q.pic_init_qp_minus26 = 26; }},
      {[](NvTuringH264Picture& q) { q.chroma_qp_index_offset = 13; }},
      {[](NvTuringH264Picture& q) { q.second_chroma_qp_index_offset = -13; }},
      {[](NvTuringH264Picture& q) { q.weighted_bipred_idc = 3; }},
      {[](NvTuringH264Picture& q) { q.num_ref_idx_l0_default_active_minus1 = 32; }},
      {[](NvTuringH264Picture& q) { q.log2_max_frame_num_minus4 = 13; }},
      {[](NvTuringH264Picture& q) { q.log2_max_pic_order_cnt_lsb_minus4 = 13; }},
      {[](NvTuringH264Picture& q) { q.pic_order_cnt_type = 3; }},
      {[](NvTuringH264Picture& q) { q.max_num_ref_frames = 17; }},
      {[](NvTuringH264Picture& q) { q.current_slot = 17; }},
      {[](NvTuringH264Picture& q) { q.chroma_pitch = 1921; }},
      {[](NvTuringH264Picture& q) { q.luma_pitch = 0; }},
      {[](NvTuringH264Picture& q) { q.gob_height_log2 = 0; }},
      {[](NvTuringH264Picture& q) { q.gob_height_log2 = 9; }},
      {[](NvTuringH264Picture& q) { q.bitstream_bytes = 0xfffffff0u; }},          // stream length overflows
  };
  for (const Bad& b : bad) {
    NvTuringH264Picture q = sample_picture();
    b.apply(q);
    for (uint32_t& x : w) x = 0xaaaaaaaa;
    CHECK(!nv_turing_h264_picture(ArrayView<uint32_t>(w), q));
    CHECK(all_zero(w, 191));
  }
  // A reference that cannot be written, and too many references.
  NvTuringH264Picture q = sample_picture();
  g_refs[1].slot = 20;
  for (uint32_t& x : w) x = 0xaaaaaaaa;
  CHECK(!nv_turing_h264_picture(ArrayView<uint32_t>(w), q));
  CHECK(all_zero(w, 191));
  NvTuringH264Reference many[17] = {};
  q = sample_picture();
  q.references = ArrayView<const NvTuringH264Reference>(many, 17);
  CHECK(!nv_turing_h264_picture(ArrayView<uint32_t>(w), q));
  q.references = ArrayView<const NvTuringH264Reference>(many, 16);
  CHECK(nv_turing_h264_picture(ArrayView<uint32_t>(w), q));
  CHECK(!nv_turing_h264_picture(ArrayView<uint32_t>(w, 190), sample_picture()));
}

void slice_offsets() {
  uint32_t out[4] = {9, 9, 9, 9};
  const uint32_t starts[3] = {0, 100, 250};
  CHECK(nv_turing_h264_slice_offsets(ArrayView<uint32_t>(out), ArrayView<const uint32_t>(starts), 400));
  CHECK(out[0] == 0 && out[1] == 100 && out[2] == 250 && out[3] == 400);
  const uint32_t down[3] = {0, 300, 250};
  uint32_t keep[4] = {9, 9, 9, 9};
  CHECK(!nv_turing_h264_slice_offsets(ArrayView<uint32_t>(keep), ArrayView<const uint32_t>(down), 400));
  CHECK(!nv_turing_h264_slice_offsets(ArrayView<uint32_t>(keep), ArrayView<const uint32_t>(starts), 249));
  CHECK(!nv_turing_h264_slice_offsets(ArrayView<uint32_t>(keep, 3), ArrayView<const uint32_t>(starts), 400));
  CHECK(!nv_turing_h264_slice_offsets(ArrayView<uint32_t>(keep, 1), ArrayView<const uint32_t>(), 400));
  CHECK(keep[0] == 9 && keep[1] == 9 && keep[2] == 9 && keep[3] == 9);
}

NvTuringH264Decode sample_decode() {
  NvTuringH264Decode d;
  d.picture_setup = 0x10'0000'0000;
  d.bitstream = 0x10'0000'1000;
  d.slice_offsets = 0x10'0000'2000;
  d.coloc = 0x10'0001'0000;
  d.history = 0x10'0010'0000;
  d.status = 0x10'0020'0000;
  d.mbhist = 0x10'0030'0000;
  for (uint32_t i = 0; i < 16; ++i) {
    d.luma[i] = 0x20'0000'0000 + uint64_t{i} * 0x100000;
    d.chroma[i] = d.luma[i] + 0x80000;
  }
  d.frame_counter = 6;
  d.max_num_ref_frames = 4;
  d.completion.address = 0x30'0000'0000;
  d.completion.payload = 7;
  return d;
}

void h264_decode() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t words[128] = {};
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words, 128));
  const NvTuringH264Decode d = sample_decode();
  CHECK(nv_turing_nvdec_h264_decode(push, 0xc4b0, d));   // TU104's NVDEC class, written with the 0xc5b0 set

  Delivered want[49];
  uint32_t n = 0;
  want[n++] = {4, 0x200, 3};   // SET_APPLICATION_ID H264
  // SET_CONTROL_PARAMS: CODEC_TYPE 3:0 = 3, GPTIMER_ON bit 4, ERR_CONCEAL_ON bit 6, ERROR_FRM_IDX 12:7 = 6 % 4, MBTIMER_ON bit 13.
  want[n++] = {4, 0x400, 3u | 1u << 4 | 1u << 6 | 2u << 7 | 1u << 13};
  want[n++] = {4, 0x404, 0x10000000};   // SET_DRV_PIC_SETUP_OFFSET
  want[n++] = {4, 0x408, 0x10000010};   // SET_IN_BUF_BASE_OFFSET
  want[n++] = {4, 0x40c, 6};            // SET_PICTURE_INDEX
  want[n++] = {4, 0x410, 0x10000020};   // SET_SLICE_OFFSETS_BUF_OFFSET
  want[n++] = {4, 0x414, 0x10000100};   // SET_COLOC_DATA_OFFSET
  want[n++] = {4, 0x418, 0x10001000};   // SET_HISTORY_OFFSET
  want[n++] = {4, 0x424, 0x10002000};   // SET_NVDEC_STATUS_OFFSET
  for (uint32_t i = 0; i < 17; ++i) want[n++] = {4, 0x430 + 4 * i, i < 16 ? 0x20000000 + i * 0x1000 : 0};      // luma 0-16
  for (uint32_t i = 0; i < 17; ++i) want[n++] = {4, 0x474 + 4 * i, i < 16 ? 0x20000800 + i * 0x1000 : 0};      // chroma 0-16
  want[n++] = {4, 0x500, 0x10003000};   // H264_SET_MBHIST_BUF_OFFSET
  want[n++] = {4, 0x300, 0};            // EXECUTE {NOTIFY 0, NOTIFY_ON END, AWAKEN 0}
  want[n++] = {4, 0x240, 0x30};
  want[n++] = {4, 0x244, 0};
  want[n++] = {4, 0x248, 7};
  want[n++] = {4, 0x304, 0};
  CHECK(n == 49);
  expect(chip, push, want);

  // ERROR_FRM_IDX is 0 without reference frames.
  push.reset();
  NvTuringH264Decode z = sample_decode();
  z.max_num_ref_frames = 0;
  CHECK(nv_turing_nvdec_h264_decode(push, 0xc9b0, z));
  Delivered got[64];
  CHECK(decode(chip, push.words(), got, 64) == 49 && got[1].value == (3u | 1u << 4 | 1u << 6 | 1u << 13));

  // Refusals append nothing.
  push.reset();
  NvTuringH264Decode b = sample_decode();
  b.bitstream += 0x10;
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc5b0, b));
  b = sample_decode();
  b.chroma[16] = uint64_t{1} << 40;
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc5b0, b));
  b = sample_decode();
  b.max_num_ref_frames = 17;
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc5b0, b));
  b = sample_decode();
  b.completion.address = 0x30'0000'0002;
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc5b0, b));
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc7b7, sample_decode()));   // NVENC
  CHECK(!nv_turing_nvdec_h264_decode(push, 0xc9d1, sample_decode()));   // NVJPG
  CHECK(push.size() == 0 && !push.failed());
  // A buffer one word short of the whole group: nothing appended.
  uint32_t small[128] = {};
  NvMemFifoPushWriter full(chip, ArrayView<uint32_t>(small, 128));
  CHECK(nv_turing_nvdec_h264_decode(full, 0xc5b0, sample_decode()));
  const uint64_t needed = full.size();
  NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(small, needed - 1));
  CHECK(!nv_turing_nvdec_h264_decode(short_push, 0xc5b0, sample_decode()));
  CHECK(short_push.size() == 0 && !short_push.failed());
}

void status() {
  uint32_t w[14] = {};
  w[0] = 8160;          // mbs_correctly_decoded (0x00)
  w[1] = 0;             // mbs_in_error (0x04)
  w[2] = 123456;        // cycle_count (0x08)
  w[3] = 0;             // error_status (0x0c)
  w[0x34 / 4] = 0;      // slice_header_error_code
  NvTuringNvdecStatus s;
  CHECK(nv_turing_nvdec_read_status(ArrayView<const uint32_t>(w), &s));
  CHECK(s.mbs_correctly_decoded == 8160 && s.mbs_in_error == 0 && s.cycle_count == 123456 && s.ok());
  // Every single bit flip in the error words is reported as a failure; flips in the counters are read back as they are.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t error_words[] = {1, 3, 13};
    for (const uint32_t word : error_words) {
      uint32_t f[14];
      for (uint32_t i = 0; i < 14; ++i) f[i] = w[i];
      f[word] ^= 1u << bit;
      CHECK(nv_turing_nvdec_read_status(ArrayView<const uint32_t>(f), &s) && !s.ok());
    }
    uint32_t c[14];
    for (uint32_t i = 0; i < 14; ++i) c[i] = w[i];
    c[2] ^= 1u << bit;
    CHECK(nv_turing_nvdec_read_status(ArrayView<const uint32_t>(c), &s) && s.ok() && s.cycle_count == (123456u ^ (1u << bit)));
  }
  w[3] = 0xdec30100;    // DEC_ERROR_H264_PICTURE_INIT
  CHECK(nv_turing_nvdec_read_status(ArrayView<const uint32_t>(w), &s) && s.error_status == 0xdec30100 && !s.ok());
  // Truncated views are refused.
  for (uint32_t len = 0; len < 14; ++len) CHECK(!nv_turing_nvdec_read_status(ArrayView<const uint32_t>(w, len), &s));
}

void other_codecs() {
  NvTuringHevcBufferSizes h;
  CHECK(nv_turing_hevc_buffer_sizes(1920, 1080, &h));
  // (120 + 2) * 640, (68 + 2) * 512, (68 + 2) * 768, each already a multiple of 256.
  CHECK(h.deblock_top == 78080 && h.deblock_left == 35840 && h.sao_left == 53760);
  CHECK(nv_turing_hevc_buffer_sizes(1, 1, &h));
  CHECK(h.deblock_top == 2048 && h.deblock_left == 1536 && h.sao_left == 2304);   // 3 * 640 = 1920 -> 2048
  NvTuringVp9BufferSizes v;
  CHECK(nv_turing_vp9_buffer_sizes(1920, 1080, &v));
  // (30 + 2) * 2048; (17 + 2) * 1664 = 31616 -> 31744; 2048 * 30 * 17; 32 * 510.
  CHECK(v.deblock_top == 65536 && v.deblock_left == 31744 && v.hint_dump == 1044480 && v.segment_map == 16320);
  CHECK(nv_turing_vp9_buffer_sizes(65536, 65536, &v));
  CHECK(v.hint_dump == 2048ull * 1024 * 1024 && v.segment_map == 32ull * 1024 * 1024);
  CHECK(!nv_turing_hevc_buffer_sizes(0, 1080, &h) && !nv_turing_hevc_buffer_sizes(1920, 65537, &h));
  CHECK(!nv_turing_vp9_buffer_sizes(65537, 1080, &v) && !nv_turing_vp9_buffer_sizes(1920, 0, &v));
}

}  // namespace

int main() {
  classes();
  common_methods();
  semaphores();
  executes();
  session_sizes();
  dpb_entries();
  picture();
  slice_offsets();
  h264_decode();
  status();
  other_codecs();
  return nvturingtest::report("NvTuringVideoDecodeTest");
}
