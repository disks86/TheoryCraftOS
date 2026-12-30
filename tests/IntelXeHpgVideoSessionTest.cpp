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

// Host test of the H.264 decode session over the video engine (IntelXeHpgVideoSession.cpp) and of the stream-to-command translation
// under it (IntelXeHpgVideoAvcStream.cpp):
//
//  - the translation by hand: SPS / PPS / slice header fields, the scaling lists in bitstream order, the frame stores in slot order with
//    the second-field rule, the slices' offsets, first-macroblock bit (CABAC byte-aligned), reference lists, weights; every refusal;
//  - whole streams of tests/data (I, P, B, pyramid, CAVLC and CABAC, custom matrices, field pictures, PAFF, MBAFF, monochrome, POC types
//    1 and 2, long-term references, frame_num gaps) through the session on a model engine (FakeIntelXeHpgVideoEngine.hpp) that decodes
//    each batch with the CPU decoder from nothing but the batch's addresses, order counts and reference lists, and checks those lists
//    against the CPU decoder's: every output picture equal to the CPU decoder's, byte for byte, on DG2 and on the Meteor Lake media GT;
//  - length-prefixed input after an avcC record; cropping; the output formats;
//  - the failure paths: a failed batch (mid-grey, counted, the stream goes on), an error flag (kept, counted), a missing end tag, a dead
//    engine (the session refuses everything after), allocations that fail at every point, packets before the first IDR, truncated and
//    bit-flipped packets (no fault, no address outside the engine's memory), Full while output waits, reset and flush;
//  - the codec device: info, sessions only for H.264 within 4096 pixels, the engine closed with the session, no encoder.
#include <stdio.h>
#include <string.h>
#include <set>
#include <string>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "FakeIntelXeHpgVideoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvcStream.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

using namespace xehpg_video_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

MallocAllocator g_alloc;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path, "rb");
  if (!f) return data;
  uint8_t buffer[65536];
  size_t n;
  while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

// Annex B access units: the stream's parser says which slices start a picture; parameter sets, SEI and delimiters after a slice
// start the next unit.
std::vector<std::vector<uint8_t>> split_access_units(const std::vector<uint8_t>& stream) {
  std::vector<std::vector<uint8_t>> units;
  H264StreamParser parser(g_alloc);
  List<H264Slice> slices(g_alloc);
  const ConstByteView whole(stream.data(), stream.size());
  if (!parser.parse(whole, &slices)) return units;
  std::set<uint64_t> starts;
  for (const H264Slice& s : slices.view())
    if (s.starts_picture) starts.insert(s.nal_offset);
  std::vector<uint8_t> current;
  bool have_slice = false;
  h264::for_each_nal(whole, 0, [&](const uint8_t* nal, uint64_t size) {
    const int type = nal[0] & 31;
    const uint64_t offset = static_cast<uint64_t>(nal - stream.data());
    const bool vcl = type == 1 || type == 5;
    if (have_slice && ((!vcl && (type == 6 || type == 7 || type == 8 || type == 9)) || (vcl && starts.count(offset)))) {
      units.push_back(current);
      current.clear();
      have_slice = false;
    }
    current.insert(current.end(), {0, 0, 0, 1});
    current.insert(current.end(), nal, nal + size);
    if (vcl) have_slice = true;
  });
  if (!current.empty()) units.push_back(current);
  return units;
}

struct Frames {
  std::vector<std::vector<uint8_t>> pictures;
  uint32_t width = 0, height = 0;
};

void take(const VideoFrame& f, Frames* out) {
  std::vector<uint8_t> bytes;
  out->width = f.format.width;
  out->height = f.format.height;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t rows = f.format.plane_height(p), row_bytes = f.format.plane_width(p) * (f.format.pixel_format == PixelFormat::Bgra8888 ? 4 : 1) *
                                                                    (f.format.pixel_format == PixelFormat::Nv12 && p == 1 ? 2 : 1);
    for (uint32_t y = 0; y < rows; ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row_bytes);
  }
  out->pictures.push_back(std::move(bytes));
}

// The CPU decoder's pictures, in display order, converted to `format`.
Frames cpu_decode(const std::vector<std::vector<uint8_t>>& units, PixelFormat format) {
  Frames out;
  H264Decoder cpu(g_alloc);
  VideoFrameBuffer converted(g_alloc);
  VideoFrame f;
  auto drain = [&] {
    while (cpu.receive(&f)) {
      if (format == PixelFormat::I420) {
        take(f, &out);
      } else if (converted.allocate({f.format.width, f.format.height, format}) && convert_frame(f, converted)) {
        VideoFrame c = converted.frame(f.pts_us, f.keyframe);
        take(c, &out);
      }
    }
  };
  for (size_t k = 0; k < units.size(); ++k) {
    (void)cpu.decode(ConstByteView(units[k].data(), units[k].size()), int64_t(k) * 40000);
    drain();
  }
  cpu.flush();
  drain();
  return out;
}

// The session's pictures for the same units.
Frames session_decode(XeHpgAvcDecoder& d, const std::vector<std::vector<uint8_t>>& units) {
  Frames out;
  VideoFrame f;
  for (size_t k = 0; k < units.size(); ++k) {
    VideoPacket p;
    p.data = ConstByteView(units[k].data(), units[k].size());
    p.pts_us = int64_t(k) * 40000;
    for (int tries = 0; tries < 4; ++tries) {
      const SubmitResult r = d.submit(p);
      if (r != SubmitResult::Full) break;
      while (d.receive(&f)) take(f, &out);
    }
    while (d.receive(&f)) take(f, &out);
  }
  d.flush();
  while (d.receive(&f)) take(f, &out);
  return out;
}

// --- The translation by hand.

void parse_all(H264StreamParser& parser, const std::vector<uint8_t>& unit, List<H264Slice>* slices) {
  CHECK(parser.parse(ConstByteView(unit.data(), unit.size()), slices));
}

void test_translation_picture() {
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_cqm.h264"));
  CHECK(units.size() >= 2);
  if (units.size() < 2) return;
  H264StreamParser parser(g_alloc);
  List<H264Slice> slices(g_alloc);
  parse_all(parser, units[0], &slices);
  CHECK(!slices.empty());
  if (slices.empty()) return;
  const h264::Sps& sps = *parser.sps_for(slices[0].header);
  const h264::Pps& pps = *parser.pps_for(slices[0].header);
  AvcPictureParams p;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::Ok);
  CHECK(p.width_mbs == sps.mb_w && p.height_mbs == sps.mb_h);
  CHECK(p.log2_max_frame_num_minus4 == sps.log2_max_frame_num - 4 && p.pic_order_cnt_type == sps.poc_type);
  CHECK(p.entropy_coding_mode == pps.cabac && p.transform_8x8_mode == pps.transform_8x8);
  CHECK(p.pic_init_qp_minus26 == pps.pic_init_qp - 26);
  CHECK(p.chroma_qp_index_offset == pps.chroma_qp_offset[0] && p.second_chroma_qp_index_offset == pps.chroma_qp_offset[1]);
  CHECK(p.structure == AvcPictureStructure::Frame && p.reference && p.frame_num == 0);
  // The custom matrices: back to raster order they are the effective lists.
  uint8_t raster4[6][16], raster8[2][64];
  parser.parameter_sets()->effective_scaling(sps, pps, raster4, raster8);
  bool same = true, custom = false;
  for (int l = 0; l < 6; ++l)
    for (int i = 0; i < 16; ++i) {
      same = same && p.scaling.list4x4[l][i] == raster4[l][kAvcZigzag4x4[i]];
      custom = custom || p.scaling.list4x4[l][i] != 16;
    }
  for (int l = 0; l < 2; ++l)
    for (int i = 0; i < 64; ++i) same = same && p.scaling.list8x8[l][i] == raster8[l][kAvcZigzag8x8[i]];
  CHECK(same && custom);

  // Refusals.
  h264::Sps s2 = sps;
  s2.chroma_format_idc = 2;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::Unsupported);
  s2 = sps;
  s2.qpprime_bypass = true;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::Unsupported);
  h264::Pps p2 = pps;
  p2.num_slice_groups = 2;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, p2, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::Unsupported);
  s2 = sps;
  s2.valid = false;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  s2 = sps;
  s2.mb_w = 0;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  s2 = sps;
  s2.log2_max_frame_num = 17;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  s2 = sps;
  s2.poc_type = 3;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), s2, pps, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  p2 = pps;
  p2.pic_init_qp = 52;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, p2, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  p2 = pps;
  p2.chroma_qp_offset[1] = 13;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, p2, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  p2 = pps;
  p2.num_ref_idx_default[0] = 33;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, p2, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  p2 = pps;
  p2.weighted_bipred_idc = 3;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, p2, slices[0].header, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  // The structure must be the slice's.
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, slices[0].header, 1, 0, 0, &p) == XeHpgStatus::BadArgument);
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, slices[0].header, 0, 0, 0, &p) == XeHpgStatus::BadArgument);
  h264::SliceHeader field = slices[0].header;
  field.field_pic = true;
  field.bottom_field = true;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, field, 1, 0, 0, &p) == XeHpgStatus::BadArgument);
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, field, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  field.bottom_field = false;
  h264::Sps interlaced = sps;
  interlaced.frame_mbs_only = false;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), interlaced, pps, field, 1, 4, 5, &p) == XeHpgStatus::Ok);
  CHECK(p.structure == AvcPictureStructure::TopField && p.top_poc == 4 && p.bottom_poc == 5);
  h264::SliceHeader numbered = slices[0].header;
  numbered.frame_num = 1 << sps.log2_max_frame_num;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, numbered, 3, 0, 0, &p) == XeHpgStatus::BadArgument);
  numbered.nal_ref_idc = 0;
  numbered.frame_num = 0;
  CHECK(avc_picture_from_stream(*parser.parameter_sets(), sps, pps, numbered, 3, 0, 0, &p) == XeHpgStatus::Ok && !p.reference);
}

void test_translation_frame_stores() {
  h264::PictureInfo infos[h264::kMaxPictures];
  const h264::PictureInfo* slots[h264::kMaxPictures];
  AvcSlotMemory memory[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    infos[i].slot = i;
    slots[i] = &infos[i];
    memory[i] = AvcSlotMemory{0x100000ull * (i + 1), 0x8000000ull + 0x10000ull * i};
  }
  // Slot 2: a short-term frame; slot 5: long-term bottom field only; slot 7: the current picture (a first field); slot 9: waiting
  // for output only (not a reference).
  infos[2].in_use = true;
  infos[2].field_ref[0] = infos[2].field_ref[1] = 1;
  infos[2].top_poc = 8;
  infos[2].bottom_poc = 9;
  infos[5].in_use = true;
  infos[5].field_ref[1] = 2;
  infos[5].top_poc = 2;
  infos[5].bottom_poc = 3;
  infos[7].in_use = true;
  infos[9].in_use = true;
  infos[9].needed_for_output = true;
  AvcReference stores[kAvcFrameStores];
  AvcFrameStoreMap map;
  const ArrayView<const h264::PictureInfo* const> sv(slots, h264::kMaxPictures);
  const ArrayView<const AvcSlotMemory> mv(memory, h264::kMaxPictures);
  CHECK(avc_frame_stores(sv, infos[7], false, mv, ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::Ok);
  CHECK(map.store[2] == 0 && map.store[5] == 1 && map.store[7] == kAvcNoFrameStore && map.store[9] == kAvcNoFrameStore);
  CHECK(stores[0].present && stores[0].surface == 0x300000 && stores[0].mv_buffer == 0x8020000 && !stores[0].long_term &&
        stores[0].top_used && stores[0].bottom_used && stores[0].top_poc == 8 && stores[0].bottom_poc == 9);
  CHECK(stores[1].present && stores[1].long_term && !stores[1].top_used && stores[1].bottom_used && stores[1].surface == 0x600000);
  CHECK(!stores[2].present);
  // The second field of a pair whose first field is a reference: its own slot is a frame store.
  infos[7].field_ref[0] = 1;
  CHECK(avc_frame_stores(sv, infos[7], false, mv, ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::Ok &&
        map.store[7] == kAvcNoFrameStore);
  CHECK(avc_frame_stores(sv, infos[7], true, mv, ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::Ok &&
        map.store[7] == 2 && stores[2].top_used && !stores[2].bottom_used);
  // A reference without memory, more than 16 references, the wrong sizes.
  AvcSlotMemory none[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) none[i] = memory[i];
  none[5].mv_buffer = 0;
  CHECK(avc_frame_stores(sv, infos[7], false, ArrayView<const AvcSlotMemory>(none, h264::kMaxPictures),
                         ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::BadArgument);
  h264::PictureInfo many[h264::kMaxPictures];
  const h264::PictureInfo* many_slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    many[i].slot = i;
    many[i].in_use = true;
    many[i].field_ref[0] = many[i].field_ref[1] = 1;
    many_slots[i] = &many[i];
  }
  h264::PictureInfo current;
  CHECK(avc_frame_stores(ArrayView<const h264::PictureInfo* const>(many_slots, h264::kMaxPictures), current, false, mv,
                         ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::NoSpace);
  CHECK(avc_frame_stores(sv, infos[7], false, mv, ArrayView<AvcReference>(stores, kAvcFrameStores - 1), &map) == XeHpgStatus::BadArgument);
  CHECK(avc_frame_stores(sv, infos[7], false, mv.first(4), ArrayView<AvcReference>(stores, kAvcFrameStores), &map) == XeHpgStatus::BadArgument);
}

// A P slice of a stream through the parser and the DPB, then by hand.
void test_translation_slices() {
  for (const char* path : {"tests/data/h264_cavlc.h264", "tests/data/h264_bframes.h264"}) {
    const std::vector<std::vector<uint8_t>> units = split_access_units(read_file(path));
    H264StreamParser parser(g_alloc);
    h264::Dpb dpb;
    h264::PictureInfo infos[h264::kMaxPictures];
    h264::PictureInfo* slots[h264::kMaxPictures];
    for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos[i];
    dpb.attach(slots, h264::kMaxPictures);
    List<H264Slice> slices(g_alloc);
    uint32_t p_or_b = 0;
    for (size_t u = 0; u < units.size() && u < 12; ++u) {
      if (!parser.parse(ConstByteView(units[u].data(), units[u].size()), &slices) || slices.empty()) continue;
      const h264::Sps* sps = parser.sps_for(slices[0].header);
      const h264::Pps* pps = parser.pps_for(slices[0].header);
      dpb.set_sps(sps);
      h264::PictureInfo* cur = dpb.begin_picture(slices[0].header, 0);
      CHECK(cur != nullptr);
      if (!cur) break;
      cur->has_memory = true;
      AvcSlotMemory memory[h264::kMaxPictures];
      const h264::PictureInfo* cslots[h264::kMaxPictures];
      for (int i = 0; i < h264::kMaxPictures; ++i) {
        memory[i] = AvcSlotMemory{0x100000ull * (i + 1), 0x8000000ull + 0x10000ull * i};
        cslots[i] = &infos[i];
      }
      AvcReference stores[kAvcFrameStores];
      AvcFrameStoreMap map;
      CHECK(avc_frame_stores(ArrayView<const h264::PictureInfo* const>(cslots, h264::kMaxPictures), *cur, dpb.second_field(),
                             ArrayView<const AvcSlotMemory>(memory, h264::kMaxPictures), ArrayView<AvcReference>(stores, kAvcFrameStores),
                             &map) == XeHpgStatus::Ok);
      for (const H264Slice& slice : slices) {
        dpb.build_ref_lists(slice.header);
        AvcSliceParams s;
        CHECK(avc_slice_from_stream(*pps, slice, dpb, map, 0x40, &s) == XeHpgStatus::Ok);
        const h264::SliceHeader& h = slice.header;
        CHECK(s.slice_type == h.type && s.first_mb_in_slice == uint32_t(h.first_mb));
        CHECK(s.data_offset == 0x40 + slice.nal_offset && s.data_bytes == slice.nal_size);
        const uint64_t bits = pps->cabac ? (slice.data_bit_offset + 7) / 8 * 8 : slice.data_bit_offset;
        CHECK(s.header_bits == bits);
        CHECK(s.slice_qp_delta == h.slice_qp - pps->pic_init_qp && s.disable_deblocking_filter_idc == h.disable_deblocking);
        CHECK(s.slice_alpha_c0_offset_div2 * 2 == h.alpha_off && s.slice_beta_offset_div2 * 2 == h.beta_off);
        const int lists = h.type == h264::kSliceB ? 2 : h.type == h264::kSliceP ? 1 : 0;
        if (lists > 0) ++p_or_b;
        for (int l = 0; l < lists; ++l) {
          CHECK((l == 0 ? s.num_ref_idx_l0_active_minus1 : s.num_ref_idx_l1_active_minus1) == h.num_ref_idx[l] - 1);
          for (int k = 0; k < h.num_ref_idx[l]; ++k) {
            const h264::PictureInfo* r = dpb.ref(l, k);
            CHECK(r && s.ref_list[l][k].slot == uint8_t(map.store[r->slot]) && !s.ref_list[l][k].field);
            // The frame store's order counts are the reference's.
            CHECK(stores[s.ref_list[l][k].slot].top_poc == r->top_poc);
          }
        }
        // Refusals: a frame store missing for a reference, offsets past 32 bits, header values outside H.264.
        if (lists > 0) {
          AvcFrameStoreMap broken = map;
          broken.store[dpb.ref(0, 0)->slot] = kAvcNoFrameStore;
          CHECK(avc_slice_from_stream(*pps, slice, dpb, broken, 0, &s) == XeHpgStatus::BadArgument);
        }
        CHECK(avc_slice_from_stream(*pps, slice, dpb, map, 0xffff'ffffull, &s) == XeHpgStatus::BadArgument);
        CHECK(avc_slice_from_stream(*pps, slice, dpb, map, ~uint64_t{0}, &s) == XeHpgStatus::BadArgument);
        H264Slice bad = slice;
        bad.data_bit_offset = bad.nal_size * 8;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        bad = slice;
        bad.nal_size = 0;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        bad = slice;
        bad.header.slice_qp = 52;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        bad = slice;
        bad.header.alpha_off = 3;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        bad = slice;
        bad.header.type = 3;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        bad = slice;
        bad.header.cabac_init_idc = 3;
        CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
        if (lists > 0) {
          bad = slice;
          bad.header.num_ref_idx[0] = 33;
          CHECK(avc_slice_from_stream(*pps, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
          // Explicit weights out of range.
          h264::Pps weighted = *pps;
          weighted.weighted_pred = true;
          weighted.weighted_bipred_idc = 1;
          bad = slice;
          bad.header.luma_weight_flag[0][0] = true;
          bad.header.luma_weight[0][0] = 128;
          CHECK(avc_slice_from_stream(weighted, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
          bad.header.luma_weight_flag[0][0] = false;   // the inferred 2^7
          bad.header.luma_log2_denom = 7;
          CHECK(avc_slice_from_stream(weighted, bad, dpb, map, 0, &s) == XeHpgStatus::Ok && s.weights[0][0][0][0] == 128);
          bad.header.luma_weight[0][0] = 129;
          CHECK(avc_slice_from_stream(weighted, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
          bad = slice;
          bad.header.luma_weight[0][0] = -3;
          bad.header.luma_offset[0][0] = 7;
          bad.header.chroma_weight[0][0][1] = 5;
          bad.header.chroma_offset[0][0][1] = -128;
          bad.header.luma_log2_denom = 5;
          bad.header.chroma_log2_denom = 2;
          CHECK(avc_slice_from_stream(weighted, bad, dpb, map, 0, &s) == XeHpgStatus::Ok);
          CHECK(s.luma_log2_weight_denom == 5 && s.chroma_log2_weight_denom == 2 && s.weights[0][0][0][0] == -3 &&
                s.weights[0][0][0][1] == 7 && s.weights[0][0][2][0] == 5 && s.weights[0][0][2][1] == -128);
          bad.header.luma_log2_denom = 8;
          CHECK(avc_slice_from_stream(weighted, bad, dpb, map, 0, &s) == XeHpgStatus::BadArgument);
          // Without explicit weighting the weights stay zero.
          const bool explicit_weights = (pps->weighted_pred && h.type == h264::kSliceP) || (pps->weighted_bipred_idc == 1 && h.type == h264::kSliceB);
          CHECK(avc_slice_from_stream(*pps, slice, dpb, map, 0, &s) == XeHpgStatus::Ok);
          if (explicit_weights) CHECK(s.weights[0][0][0][0] == h.luma_weight[0][0] && s.luma_log2_weight_denom == h.luma_log2_denom);
          else CHECK(s.luma_log2_weight_denom == 0 && s.weights[0][0][0][0] == 0);
        }
      }
      dpb.finish_picture(slices[slices.count() - 1].header);
      while (dpb.output_ready()) (void)dpb.take_output();
      dpb.release_returned();
    }
    CHECK(p_or_b > 0);
  }
}

// --- Whole streams.

void check_stream(const char* path, const XeHpgIdentity& id, PixelFormat format, uint32_t instance) {
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file(path));
  CHECK(!units.empty());
  const Frames want = cpu_decode(units, format);
  FakeVideoEngine engine(g_alloc, id);
  engine.instance = instance;
  DecoderConfig config;
  config.codec = hardware::VideoCodec::H264;
  config.output = format;
  Frames got;
  {
    XeHpgAvcDecoder d(g_alloc, engine, config);
    CHECK(d.prepare());
    got = session_decode(d, units);
    CHECK(!d.failed());
    if (d.statistics().errors != 0) printf("  %s: %llu errors, last %s, runs %u\n", path, (unsigned long long)d.statistics().errors, xehpg_status_name(d.last_error()), engine.runs);
    CHECK(d.statistics().errors == 0);
    CHECK(d.statistics().frames == got.pictures.size());
    CHECK(d.pictures_run() == engine.runs && engine.runs >= got.pictures.size());
  }
  CHECK(engine.live == 0);   // everything given back
  for (size_t k = 0; k < engine.problems.size() && k < 5; ++k) printf("  %s: %s\n", path, engine.problems[k].c_str());
  for (size_t k = 0; k < engine.notes.size() && k < 5; ++k) printf("  %s: note %s\n", path, engine.notes[k].c_str());
  CHECK(engine.problems.empty());
  CHECK(got.width == want.width && got.height == want.height);
  CHECK(got.pictures.size() == want.pictures.size());
  size_t differ = 0;
  for (size_t k = 0; k < got.pictures.size() && k < want.pictures.size(); ++k) differ += got.pictures[k] != want.pictures[k];
  if (differ) printf("  %s: %zu of %zu pictures differ\n", path, differ, got.pictures.size());
  CHECK(differ == 0);
  const bool intra_only = strstr(path, "intra") != nullptr || strstr(path, "pcm") != nullptr;
  CHECK(engine.lists_checked > 0 || intra_only);
}

void test_streams() {
  const XeHpgIdentity d = dg2();
  const char* streams[] = {
      "tests/data/h264_intra.h264",       "tests/data/h264_cavlc.h264",        "tests/data/h264_bframes.h264",
      "tests/data/h264_cqm.h264",         "tests/data/h264_dxva_pyramid.h264", "tests/data/h264_dxva_poc1.h264",
      "tests/data/h264_dxva_poc2.h264",   "tests/data/h264_fields_cavlc.h264", "tests/data/h264_picaff_cabac.h264",
      "tests/data/h264_mbaff_cavlc.h264", "tests/data/h264_mbaff_cabac.h264",  "tests/data/h264_mono_cavlc.h264",
      "tests/data/h264_ltr.h264",         "tests/data/h264_noise.h264",        "tests/data/h264_pcm_cabac.h264",
      "tests/data/h264_pcm_cavlc.h264",   "tests/data/h264_mono_cabac.h264",   "tests/data/h264_dxva_gaps.h264",
      "tests/data/h264_dxva_gaps_p.h264", "tests/data/h264_fields_mmco.h264",  "tests/data/h264_mbaff_ci.h264",
      "tests/data/h264_paff_mbaff_cabac.h264",
  };
  for (const char* s : streams) check_stream(s, d, PixelFormat::I420, 0);
  // Another output format, another VCS.
  check_stream("tests/data/h264_bframes.h264", d, PixelFormat::Nv12, 1);
  check_stream("tests/data/h264_cavlc.h264", d, PixelFormat::Bgra8888, 0);
}

void test_meteor_lake() {
  // The media GT of Meteor Lake H: the same commands (no aux table for an uncompressed linear target), the media GT's own VCS.
  const XeHpgIdentity m = mtl();
  CHECK(m.mtl_class());
  check_stream("tests/data/h264_bframes.h264", m, PixelFormat::I420, 0);
  check_stream("tests/data/h264_fields_cavlc.h264", m, PixelFormat::I420, 1);
}

DecoderConfig avc_config(PixelFormat format = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = hardware::VideoCodec::H264;
  c.output = format;
  return c;
}

bool grey(const std::vector<uint8_t>& picture) {
  for (uint8_t b : picture)
    if (b != 128) return false;
  return !picture.empty();
}

// A failed batch: that picture is mid-grey, counted, and the stream goes on (the pictures that reference it differ, the next IDR
// picture is right again). An error flag: the engine's picture kept, counted. A missing end tag: mid-grey, counted.
void test_picture_failures() {
  const XeHpgIdentity d = dg2();
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_intra.h264"));
  CHECK(units.size() >= 3);
  const Frames want = cpu_decode(units, PixelFormat::I420);
  for (int mode = 0; mode < 3; ++mode) {
    FakeVideoEngine engine(g_alloc, d);
    if (mode == 0) engine.fail_at = 2;
    if (mode == 1) engine.error_at = 2;
    if (mode == 2) engine.no_end_tag_at = 2;
    Frames got;
    {
      XeHpgAvcDecoder dec(g_alloc, engine, avc_config());
      CHECK(dec.prepare());
      got = session_decode(dec, units);
      CHECK(!dec.failed());
      CHECK(dec.statistics().errors == 1);
      if (mode == 1) CHECK(dec.last_status().error == false);   // the last picture was fine again
    }
    CHECK(got.pictures.size() == want.pictures.size());
    // Intra pictures only: every other picture is right; the second picture (decode order = display order here) is grey or kept.
    for (size_t k = 0; k < got.pictures.size() && k < want.pictures.size(); ++k) {
      if (k == 1) {
        if (mode == 1) CHECK(got.pictures[k] == want.pictures[k]);
        else CHECK(grey(got.pictures[k]));
      } else {
        CHECK(got.pictures[k] == want.pictures[k]);
      }
    }
    CHECK(engine.live == 0);
  }
}

// A dead engine fails the session: the picture is not touched, and every later packet is Invalid.
void test_dead_engine() {
  const XeHpgIdentity d = dg2();
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_cavlc.h264"));
  FakeVideoEngine engine(g_alloc, d);
  engine.dead_at = 3;
  XeHpgAvcDecoder dec(g_alloc, engine, avc_config());
  CHECK(dec.prepare());
  VideoFrame f;
  uint32_t invalid = 0;
  for (size_t k = 0; k < units.size(); ++k) {
    VideoPacket p;
    p.data = ConstByteView(units[k].data(), units[k].size());
    const SubmitResult r = dec.submit(p);
    if (r == SubmitResult::Invalid) ++invalid;
    while (dec.receive(&f)) {
    }
  }
  CHECK(dec.failed() && dec.last_error() == XeHpgStatus::Dead);
  CHECK(engine.runs == 3);
  CHECK(invalid == units.size() - 3);
}

// Allocations failing at every point of a stream: the session refuses what it cannot do, frees what it took, never faults.
void test_allocation_failures() {
  const XeHpgIdentity d = dg2();
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_bframes.h264"));
  FakeVideoEngine counting(g_alloc, d);
  {
    XeHpgAvcDecoder dec(g_alloc, counting, avc_config());
    CHECK(dec.prepare());
    (void)session_decode(dec, units);
  }
  const uint32_t total = counting.allocations;
  CHECK(total > 8);
  for (uint32_t n = 1; n <= total; ++n) {
    FakeVideoEngine engine(g_alloc, d);
    engine.fail_allocation_at = n;
    {
      XeHpgAvcDecoder dec(g_alloc, engine, avc_config());
      if (dec.prepare()) {
        (void)session_decode(dec, units);
        CHECK(dec.statistics().errors > 0);
      } else {
        CHECK(n == 1);   // the status slot
      }
    }
    // (A picture the session could not run is a reference in its marking but not in the engine's copy, so later lists may differ:
    // only addressing problems count here.)
    bool addressing = false;
    for (const std::string& s : engine.problems) addressing = addressing || s.find("outside") != std::string::npos || s.find("past") != std::string::npos;
    CHECK(engine.live == 0 && !addressing);
  }
}

// Packets before the first IDR are taken and skipped; Full while output waits; reset and flush; output_format.
void test_stream_control() {
  const XeHpgIdentity d = dg2();
  const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_cavlc.h264"));
  CHECK(units.size() > 4);
  FakeVideoEngine engine(g_alloc, d);
  XeHpgAvcDecoder dec(g_alloc, engine, avc_config());
  CHECK(dec.codec() == hardware::VideoCodec::H264);
  CHECK(dec.output_format().width == 0);
  VideoPacket p;
  // A submit before prepare() is refused.
  p.data = ConstByteView(units[0].data(), units[0].size());
  CHECK(dec.submit(p) == SubmitResult::Invalid);
  CHECK(dec.prepare());
  // Garbage that holds no NAL unit.
  const uint8_t junk[3] = {1, 2, 3};
  p.data = ConstByteView(junk, 3);
  CHECK(dec.submit(p) == SubmitResult::Invalid);
  CHECK(dec.submit(p) == SubmitResult::Invalid);
  const uint64_t errors = dec.statistics().errors;
  CHECK(errors == 3);
  // The whole stream; the CPU decoder's frame count.
  const Frames want = cpu_decode(units, PixelFormat::I420);
  Frames got = session_decode(dec, units);
  CHECK(got.pictures == want.pictures);
  CHECK(dec.output_format().width == want.width && dec.output_format().height == want.height &&
        dec.output_format().pixel_format == PixelFormat::I420);
  // After reset(), the P pictures before the next IDR are skipped (accepted, nothing decoded).
  dec.reset();
  const uint32_t runs = engine.runs;
  p.data = ConstByteView(units[1].data(), units[1].size());
  CHECK(dec.submit(p) == SubmitResult::Accepted);
  CHECK(engine.runs == runs);
  VideoFrame f;
  CHECK(!dec.receive(&f));
  // From the IDR again: the same pictures.
  got = session_decode(dec, units);
  CHECK(got.pictures == want.pictures);
  CHECK(dec.statistics().errors == errors);
}

// Every packet cut short at many lengths and with bits flipped: no fault, nothing outside the engine's memory, the session goes on.
void test_damaged_packets() {
  const XeHpgIdentity d = dg2();
  for (const char* path : {"tests/data/h264_cavlc.h264", "tests/data/h264_mbaff_cabac.h264"}) {
    const std::vector<std::vector<uint8_t>> units = split_access_units(read_file(path));
    FakeVideoEngine engine(g_alloc, d);
    XeHpgAvcDecoder dec(g_alloc, engine, avc_config());
    CHECK(dec.prepare());
    VideoFrame f;
    uint32_t seed = 12345;
    for (int round = 0; round < 3; ++round) {
      for (size_t k = 0; k < units.size(); ++k) {
        std::vector<uint8_t> unit = units[k];
        if (round == 1 && unit.size() > 8) unit.resize(8 + (seed = seed * 1103515245 + 12345) % (unit.size() - 8));
        if (round == 2)
          for (int flips = 0; flips < 4; ++flips) {
            seed = seed * 1103515245 + 12345;
            const size_t at = 5 + (seed >> 8) % (unit.size() > 5 ? unit.size() - 5 : 1);
            if (at < unit.size()) unit[at] ^= uint8_t(1u << ((seed >> 4) & 7));
          }
        VideoPacket p;
        p.data = ConstByteView(unit.data(), unit.size());
        for (int tries = 0; tries < 4 && dec.submit(p) == SubmitResult::Full; ++tries)
          while (dec.receive(&f)) {
          }
        while (dec.receive(&f)) {
        }
      }
    }
    dec.flush();
    while (dec.receive(&f)) {
    }
    CHECK(!dec.failed());
    // A damaged slice may make the CPU decoder build other lists than the batch's: only addressing problems count here.
    bool addressing = false;
    for (const std::string& s : engine.problems) addressing = addressing || s.find("outside") != std::string::npos || s.find("past") != std::string::npos;
    if (addressing) printf("  damaged %s: %s\n", path, engine.problems[0].c_str());
    CHECK(!addressing);
  }
}

// Length-prefixed packets after an avcC record, and a bad record.
void test_avcc() {
  const XeHpgIdentity d = dg2();
  const std::vector<std::vector<uint8_t>> annexb = split_access_units(read_file("tests/data/h264_bframes.h264"));
  std::vector<uint8_t> sps, pps;
  std::vector<std::vector<uint8_t>> units;
  for (const std::vector<uint8_t>& au : annexb) {
    std::vector<uint8_t> out;
    h264::for_each_nal(ConstByteView(au.data(), au.size()), 0, [&](const uint8_t* nal, uint64_t size) {
      const int type = nal[0] & 31;
      if (type == 7 && sps.empty()) sps.assign(nal, nal + size);
      if (type == 8 && pps.empty()) pps.assign(nal, nal + size);
      if (type == 7 || type == 8) return;
      for (int i = 3; i >= 0; --i) out.push_back(uint8_t(size >> (8 * i)));
      out.insert(out.end(), nal, nal + size);
    });
    if (!out.empty()) units.push_back(out);
  }
  CHECK(sps.size() >= 4 && !pps.empty());
  if (sps.size() < 4) return;
  std::vector<uint8_t> avcc = {1, sps[1], sps[2], sps[3], 0xFF, 0xE1, uint8_t(sps.size() >> 8), uint8_t(sps.size())};
  avcc.insert(avcc.end(), sps.begin(), sps.end());
  avcc.push_back(1);
  avcc.push_back(uint8_t(pps.size() >> 8));
  avcc.push_back(uint8_t(pps.size()));
  avcc.insert(avcc.end(), pps.begin(), pps.end());
  const Frames want = cpu_decode(annexb, PixelFormat::I420);
  FakeVideoEngine engine(g_alloc, d);
  engine.parameter_sets = {0, 0, 0, 1};
  engine.parameter_sets.insert(engine.parameter_sets.end(), sps.begin(), sps.end());
  engine.parameter_sets.insert(engine.parameter_sets.end(), {0, 0, 0, 1});
  engine.parameter_sets.insert(engine.parameter_sets.end(), pps.begin(), pps.end());
  DecoderConfig config = avc_config();
  config.codec_config = ConstByteView(avcc.data(), avcc.size());
  {
    XeHpgAvcDecoder dec(g_alloc, engine, config);
    CHECK(dec.prepare());
    const Frames got = session_decode(dec, units);
    CHECK(got.pictures == want.pictures);
    CHECK(dec.statistics().errors == 0);
  }
  CHECK(engine.problems.empty());
  const uint8_t bad[3] = {1, 2, 3};
  config.codec_config = ConstByteView(bad, 3);
  XeHpgAvcDecoder broken(g_alloc, engine, config);
  CHECK(!broken.prepare());
}

// The codec device over a source of engines.
class FakeEngines final : public IXeHpgVideoEngines {
 public:
  explicit FakeEngines(const XeHpgIdentity& id) : id_(id) {}
  const XeHpgIdentity& identity() const override { return id_; }
  IXeHpgVideoEngine* open(hardware::VideoCodec codec) override {
    ++opened;
    last_codec = codec;
    if (refuse) return nullptr;
    engines_.push_back(std::make_unique<FakeVideoEngine>(g_alloc, id_));
    if (fail_first_allocation) engines_.back()->fail_allocation_at = 1;
    return engines_.back().get();
  }
  void close(IXeHpgVideoEngine* engine) override {
    ++closed;
    for (auto& e : engines_)
      if (e.get() == engine) live_after_close += e->live;
  }
  uint32_t opened = 0, closed = 0, live_after_close = 0;
  bool refuse = false, fail_first_allocation = false;
  hardware::VideoCodec last_codec = hardware::VideoCodec::Raw;

 private:
  XeHpgIdentity id_;
  std::vector<std::unique_ptr<FakeVideoEngine>> engines_;
};

void test_device() {
  const XeHpgIdentity d = dg2();
  FakeEngines engines(d);
  XeHpgVideoCodecDevice device(g_alloc, engines);
  CHECK(!device.create_decoder(avc_config()));   // before initialize()
  CHECK(device.initialize());
  const VideoCodecInfo& info = device.info();
  CHECK(info.hardware_engine && info.accelerated);
  CHECK(info.decode_codecs == codec_mask(hardware::VideoCodec::H264) && info.accelerated_decode_codecs == info.decode_codecs);
  CHECK(info.encode_codecs == 0 && info.max_width == 4096 && info.max_height == 4096);
  CHECK(device.can_decode(hardware::VideoCodec::H264) && !device.can_decode(hardware::VideoCodec::Hevc));
  CHECK(strstr(device.engine_summary(), "DG2") != nullptr);
  {
    UniquePointer<IVideoDecoder> session = device.create_decoder(avc_config());
    CHECK(session);
    CHECK(engines.opened == 1 && engines.last_codec == hardware::VideoCodec::H264);
    if (session) {
      const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_intra.h264"));
      VideoPacket p;
      p.data = ConstByteView(units[0].data(), units[0].size());
      CHECK(session->submit(p) == SubmitResult::Accepted);
      VideoFrame f;
      CHECK(session->receive(&f) || (session->flush(), session->receive(&f)));
    }
  }
  CHECK(engines.closed == 1 && engines.live_after_close == 0);   // the session gave its memory back before the engine was closed
  // Other codecs, sizes over 4096, no engine, no memory for the status slot: no session (and the engine closed again).
  DecoderConfig hevc = avc_config();
  hevc.codec = hardware::VideoCodec::Hevc;
  CHECK(!device.create_decoder(hevc));
  DecoderConfig wide = avc_config();
  wide.width = 4112;
  CHECK(!device.create_decoder(wide));
  CHECK(engines.opened == 1);
  engines.refuse = true;
  CHECK(!device.create_decoder(avc_config()));
  CHECK(engines.opened == 2 && engines.closed == 1);
  engines.refuse = false;
  engines.fail_first_allocation = true;
  CHECK(!device.create_decoder(avc_config()));
  CHECK(engines.opened == 3 && engines.closed == 2);
  EncoderConfig enc;
  CHECK(!device.create_encoder(enc));
  device.shutdown();
  CHECK(!device.create_decoder(avc_config()));
  FakeEngines media(mtl());
  XeHpgVideoCodecDevice mtl_device(g_alloc, media);
  CHECK(mtl_device.initialize() && strstr(mtl_device.engine_summary(), "Meteor Lake") != nullptr);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) {   // one stream, for looking into a failure
    check_stream(argv[1], dg2(), PixelFormat::I420, 0);
    printf("%s: %d checks failed\n", argv[1], g_failed);
    return g_failed ? 1 : 0;
  }
  test_translation_picture();
  test_translation_frame_stores();
  test_translation_slices();
  test_streams();
  test_meteor_lake();
  test_picture_failures();
  test_dead_engine();
  test_allocation_failures();
  test_stream_control();
  test_damaged_packets();
  test_avcc();
  test_device();
  if (g_failed) {
    printf("IntelXeHpgVideoSessionTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoSessionTest: all passed\n");
  return 0;
}
