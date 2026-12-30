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

// Host test of HEVC decoding on NVDEC (Tegra.VideoEngines.md 2.4, the C5B0 HEVC methods, nvdec_hevc_pic_s of 5): the generated structure against
// offsets typed from the document; the scaling list and tile tables, the buffer sizes, the surface and the sequences the engine takes; the setup
// writer field by field and its refusals; then the 8-bit HEVC streams of tests/data (intra, P and B pictures, CRA and RASL, the largest reference
// sets, long-term references with list modifications, weighted prediction, scaling lists, slices, dependent slices, wavefronts, tiles, 64x64 blocks, odd sizes) decoded
// through host1x by the firmware stand-in of tests/FakeNvTegraHevc.hpp, which checks every picture setup, the data, the buffers and the reference
// surfaces' content against the CPU decoder's own view of the same picture and writes that decoder's pictures: the session must give back exactly
// the CPU decoder's frames, with every decoded picture hash the streams carry matching. Main 10 and range extension streams are decoded on the CPU.
// Then every failure: a refused configuration, engine power, no channel, memory running out while opening and decoding, a hung engine (and the
// grey stand-in of the references it did not decode), an error status, corrupted streams, the device shut down under a live decoder.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraHevcTest
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "FakeNvTegraHevc.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path, "rb");
  if (!f) return data;
  uint8_t buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

// An Annex B stream cut into access units: a unit ends before the parameter sets, AUD and prefix SEI in front of the next picture's first slice.
std::vector<std::vector<uint8_t>> access_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 <= d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      starts.push_back(i);
      i += 2;
    }
  std::vector<std::vector<uint8_t>> units;
  size_t begin = 0, pending = SIZE_MAX;   // pending: where the non-slice NAL units in front of the next slice begin
  bool slice_seen = false;
  for (size_t at : starts) {
    if (at + 5 > d.size()) break;
    const int type = (d[at + 3] >> 1) & 0x3F;
    if (type < 32) {
      const bool first = (d[at + 5] & 0x80) != 0;
      if (first && slice_seen) {
        const size_t cut = pending != SIZE_MAX ? pending : at;
        size_t from = cut;
        while (from > begin && d[from - 1] == 0) --from;   // (a four-byte start code's leading zero belongs to the next unit)
        units.emplace_back(d.begin() + long(begin), d.begin() + long(from));
        begin = from;
      }
      slice_seen = true;
      pending = SIZE_MAX;
    } else if ((type >= 32 && type <= 35) || type == 39) {
      if (pending == SIZE_MAX) pending = at;
    }
  }
  if (begin < d.size()) units.emplace_back(d.begin() + long(begin), d.end());
  return units;
}

struct Frame {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> bytes;
  int64_t pts = 0;
  bool operator==(const Frame& o) const { return width == o.width && height == o.height && bytes == o.bytes && pts == o.pts; }
};

Frame frame_of(const VideoFrame& f) {
  Frame out;
  out.width = f.format.width;
  out.height = f.format.height;
  out.pts = f.pts_us;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t rows = f.format.plane_height(p), bytes = f.format.plane_stride(p);
    for (uint32_t y = 0; y < rows; ++y) out.bytes.insert(out.bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + bytes);
  }
  return out;
}

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 16 ? 16 : alignment;
    return aligned_alloc(a, (size + a - 1) / a * a);
  }
  void deallocate(void* p) override { free(p); }
};

struct Md5Hasher final : IPlaneHasher {
  void md5(const uint8_t* plane, uint32_t width, uint32_t height, uint32_t stride, uint8_t out[16]) override {
    crypto::Hasher h(crypto::HashKind::Md5);
    for (uint32_t y = 0; y < height; ++y) h.update(ConstByteView(plane + size_t(y) * stride, width));
    h.finish(out);
  }
};
Md5Hasher g_md5;

constexpr int64_t kFrameUs = 40000;

// A stream: its access units, the CPU decoder's frames (I420), and its pictures as the engine must be told of them.
struct Reference {
  std::vector<std::vector<uint8_t>> units;
  std::vector<Frame> frames;
  std::vector<HevcRefPicture> pictures;
  H265Decoder::HashStatistics hash;
  bool offloadable = false;   // 8-bit 4:2:0 Main: the engine is given every picture
  bool cropped = false;
  PixelFormat format = PixelFormat::I420;   // what the CPU decoder gives out (P010 for the deeper streams)
};

bool make_reference(const char* name, Reference* ref) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s.h265", name);
  const std::vector<uint8_t> data = read_file(path);
  if (data.empty()) {
    printf("FAILED: stream %s missing\n", name);
    ++g_failed;
    return false;
  }
  ref->units = access_units(data);
  HeapAllocator heap;
  // The pictures as the CPU decoder hands them over, in decoding order.
  HevcRecorder recorder;
  {
    H265Decoder cpu(heap);
    cpu.set_offload(&recorder);
    VideoFrame f;
    for (size_t i = 0; i < ref->units.size(); ++i) {
      (void)cpu.decode(ConstByteView(ref->units[i].data(), ref->units[i].size()), int64_t(i) * kFrameUs);
      while (cpu.receive(&f)) {}
    }
    cpu.flush();
    while (cpu.receive(&f)) {}
  }
  ref->pictures = std::move(recorder.pictures);
  // The frames, by timestamp.
  std::map<int64_t, VideoFrame> by_pts;
  std::map<int64_t, Frame> frames_by_pts;
  {
    H265Decoder cpu(heap);
    cpu.set_plane_hasher(&g_md5);
    VideoFrame f;
    for (size_t i = 0; i < ref->units.size(); ++i) {
      (void)cpu.decode(ConstByteView(ref->units[i].data(), ref->units[i].size()), int64_t(i) * kFrameUs);
      while (cpu.receive(&f)) {
        ref->format = f.format.pixel_format;
        ref->frames.push_back(frame_of(f));
        frames_by_pts[f.pts_us] = ref->frames.back();
      }
    }
    cpu.flush();
    while (cpu.receive(&f)) {
      ref->frames.push_back(frame_of(f));
      frames_by_pts[f.pts_us] = ref->frames.back();
    }
    ref->hash = cpu.hash_statistics();
  }
  // Picture i of decoding order is the one of access unit i: its frame by that unit's timestamp (I420: Y, then U and V).
  ref->offloadable = !ref->pictures.empty() && ref->pictures.size() == ref->units.size();
  for (size_t i = 0; i < ref->pictures.size(); ++i) {
    HevcRefPicture& p = ref->pictures[i];
    p.pts = int64_t(i) * kFrameUs;
    ref->offloadable &= nvdec_hevc_supported(p.sps, p.pps);
    ref->cropped |= p.sps.crop_l || p.sps.crop_r || p.sps.crop_t || p.sps.crop_b;
    auto it = frames_by_pts.find(p.pts);
    if (it == frames_by_pts.end()) continue;
    const Frame& f = it->second;
    p.width = f.width;
    p.height = f.height;
    const size_t luma = size_t(f.width) * f.height, chroma = size_t((f.width + 1) / 2) * ((f.height + 1) / 2);
    if (f.bytes.size() != luma + 2 * chroma) continue;
    p.plane[0].assign(f.bytes.begin(), f.bytes.begin() + long(luma));
    p.plane[1].assign(f.bytes.begin() + long(luma), f.bytes.begin() + long(luma + chroma));
    p.plane[2].assign(f.bytes.begin() + long(luma + chroma), f.bytes.end());
  }
  return !ref->frames.empty();
}

std::vector<Frame> decode_all(IVideoDecoder& decoder, const std::vector<std::vector<uint8_t>>& units) {
  std::vector<Frame> frames;
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& u : units) {
    VideoPacket packet;
    packet.data = ConstByteView(u.data(), u.size());
    packet.pts_us = pts;
    pts += kFrameUs;
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = decoder.submit(packet);
      if (r == SubmitResult::Full) {
        while (decoder.receive(&f)) frames.push_back(frame_of(f));
        continue;
      }
      break;
    }
    while (decoder.receive(&f)) frames.push_back(frame_of(f));
  }
  decoder.flush();
  while (decoder.receive(&f)) frames.push_back(frame_of(f));
  return frames;
}

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++gets;
    if (fail) return -5;
    ++users;
    return 0;
  }
  void put() override { --users; }
  int gets = 0, users = 0;
  bool fail = false;
};

void expect_clean_at(FakeNvTegraHevc& nvdec, FakeNvTegraHost1x& host1x, int line) {
  bool bad = false;
  size_t shown = 0;
  for (const std::string& v : nvdec.violations) {
    if (shown++ < 12) printf("FAILED line %d: NVDEC model: %s\n", line, v.c_str());
    bad = true;
  }
  for (const std::string& v : host1x.violations()) {
    printf("FAILED line %d: host1x model: %s\n", line, v.c_str());
    bad = true;
  }
  if (bad) ++g_failed;
  nvdec.violations.clear();
  host1x.clear_violations();
}
#define expect_clean(rig) expect_clean_at((rig).nvdec, (rig).board.host1x, __LINE__)

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraHevc nvdec;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraVideoDevice device;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), nvdec(board.host1x, board.arena) {
    started = host1x.start(board.config(false)) == NvTegraHost1x::StartError::None && device.start(link_config());
  }
  NvTegraNvdecLink::Config link_config() {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kNvDec;
    c.client.classes[0] = host1x_class::kNvDec;
    c.client.engine = &power;
    c.allocator = &board.arena;
    return c;
  }
  UniquePointer<IVideoDecoder> decoder(PixelFormat output = PixelFormat::I420, ConstByteView hvcc = ConstByteView()) {
    DecoderConfig config;
    config.codec = VideoCodec::Hevc;
    config.output = output;
    config.codec_config = hvcc;
    return device.create_decoder(config);
  }
};

NvTegraHevcDecoder& hevc_of(const UniquePointer<IVideoDecoder>& d) { return static_cast<NvTegraHevcDecoder&>(*d); }

// --- tables and helpers

void test_tables() {
  namespace M = nvdec_method;
  namespace L = nvdec_layout::nvdec_hevc_pic_s;
  CHECK(M::kHevcSetScalingListOffset == 0x580 && M::kHevcSetTileSizesOffset == 0x584 && M::kHevcSetFilterBufferOffset == 0x588);
  CHECK(M::kHevcSetSaoBufferOffset == 0x58c && M::kHevcSetSliceInfoBufferOffset == 0x590 && M::kSetColocDataOffset == 0x414);
  CHECK(nvdec_field::kSetApplicationIdIdHevc == 7 && nvdec_field::kSetControlParamsCodecTypeHevc == 7);
  CHECK(nvdec_control_params(7) == (7u | 1u << 4 | 1u << 6));
  // nvdec_hevc_pic_s (section 5).
  CHECK(L::kSize == 276 && L::stream_len.offset == 0x30 && L::gptimer_timeout_value.offset == 0x3c && L::tileformat.offset == 0x40);
  CHECK(L::sw_start_code_e.offset == 0x41 && L::framestride.offset == 0x44 && L::framestride.bytes == 8 && L::colMvBuffersize.offset == 0x4c);
  CHECK(L::HevcSaoBufferOffset.offset == 0x50 && L::HevcBsdCtrlOffset.offset == 0x54 && L::pic_width_in_luma_samples.offset == 0x58);
  // Bit fields: the generator places bit N of the word at 0x5c in byte 0x5c + N / 8.
  CHECK(L::bit_depth_luma.offset == 0x5c && L::bit_depth_luma.shift == 4 && L::log2_max_transform_block_size.offset == 0x5f);
  CHECK(L::init_qp.offset == 0x65 && L::init_qp.shift == 7 && L::init_qp.width == 7 && L::num_tile_rows.offset == 0x6d && L::num_tile_rows.shift == 3);
  CHECK(L::pps_beta_offset.offset == 0x6a && L::num_ref_frames.offset == 0x70 && L::longtermflag.offset == 0x72 && L::initreflistidxl0.offset == 0x74);
  CHECK(L::initreflistidxl1.offset == 0x84 && L::RefDiffPicOrderCnts.offset == 0x94 && L::RefDiffPicOrderCnts.bytes == 32);
  CHECK(L::IDR_picture_flag.offset == 0xb4 && L::curr_pic_idx.offset == 0xb6 && L::sw_hdr_skip_length.offset == 0xb8 && L::ecdma_cfg.offset == 0xbc);
  CHECK(L::num_short_term_ref_pic_sets.offset == 0xd4 && L::num_short_term_ref_pic_sets.shift == 5 && L::num_delta_pocs_of_rps_idx.offset == 0xd6);
  CHECK(L::num_bits_short_term_ref_pics_in_slice.offset == 0xd8 && L::v1.offset == 0xdc && L::v2.offset == 0xfc && L::v3.offset == 0x100);
  CHECK(L::ssm.offset == 0x108 && L::ssm.bytes == 12);
  CHECK(nvdec_layout::nvdec_hevc_main10_444_ext_s::HevcFltAboveOffset.offset == 0x14 && nvdec_layout::nvdec_hevc_pic_v3_s::HevcSliceEdgeOffset.offset == 4);
}

h265::Sps make_sps(int width, int height, int log2_ctb = 4) {
  h265::Sps s;
  s.valid = true;
  s.width = width;
  s.height = height;
  s.log2_ctb = log2_ctb;
  s.log2_min_cb = 3;
  s.log2_min_tb = 2;
  s.log2_max_tb = 5;
  s.ctb_size = 1 << log2_ctb;
  s.pic_w_ctb = (width + s.ctb_size - 1) / s.ctb_size;
  s.pic_h_ctb = (height + s.ctb_size - 1) / s.ctb_size;
  s.scaling.set_default();
  return s;
}

void test_helpers() {
  // The scaling factors.
  h265::ScalingList list;
  list.set_default();
  for (int size = 0; size < 4; ++size)
    for (int m = 0; m < 6; ++m) {
      for (int i = 0; i < 64; ++i) list.list[size][m][i] = uint8_t(size * 64 + m * 8 + i);
      list.dc[size][m] = uint8_t(200 + size * 6 + m);
    }
  std::vector<uint8_t> out(1024, 0xEE);
  CHECK(nvdec_hevc_scaling_list(list, ByteView(out.data(), out.size())));
  CHECK(out[0] == 0 && out[15] == 15 && out[16] == 8 && out[95] == 40 + 15 && out[96] == 64 && out[96 + 63] == 127 && out[96 + 64] == 72);
  CHECK(out[480] == 128 && out[480 + 5 * 64 + 63] == 128 + 40 + 63 && out[864] == 192 && out[928] == 192 + 24 && out[927] == 192 + 63);
  CHECK(out[992] == 212 && out[997] == 217 && out[998] == 218 && out[999] == 221 && out[1000] == 0xEE);
  CHECK(!nvdec_hevc_scaling_list(list, ByteView(out.data(), 999)));
  // Tiles: none, uniform, explicit; refusals.
  h265::Sps sps = make_sps(1920, 1080, 6);   // 30 x 17 CTBs
  h265::Pps pps;
  uint16_t w[kHevcMaxTileColumns], h[kHevcMaxTileRows];
  uint32_t cols = 0, rows = 0;
  CHECK(nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows) && cols == 1 && rows == 1 && w[0] == 30 && h[0] == 17);
  pps.tiles_enabled = true;
  pps.num_tile_cols = 4;
  pps.num_tile_rows = 3;
  CHECK(nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows) && cols == 4 && rows == 3);
  CHECK(w[0] == 7 && w[1] == 8 && w[2] == 7 && w[3] == 8 && h[0] == 5 && h[1] == 6 && h[2] == 6);
  std::vector<uint8_t> table(kHevcTileTableBytes + 4, 0xEE);
  CHECK(nvdec_hevc_tile_sizes(sps, pps, ByteView(table.data(), table.size())));
  CHECK(table[0] == 7 && table[2] == 5 && table[4] == 8 && table[6] == 5 && table[16] == 7 && table[18] == 6 && table[44] == 8 && table[46] == 6);
  CHECK(table[48] == 0 && table[kHevcTileTableBytes - 1] == 0 && table[kHevcTileTableBytes] == 0xEE);
  CHECK(!nvdec_hevc_tile_sizes(sps, pps, ByteView(table.data(), kHevcTileTableBytes - 1)));
  pps.uniform_spacing = false;
  pps.col_width_minus1[0] = 9;
  pps.col_width_minus1[1] = 0;
  pps.col_width_minus1[2] = 4;
  pps.row_height_minus1[0] = 15;
  pps.row_height_minus1[1] = 0;
  pps.num_tile_rows = 3;
  CHECK(!nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows));   // 16 + 1 rows leave none for the last
  pps.row_height_minus1[0] = 14;
  CHECK(nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows) && w[0] == 10 && w[1] == 1 && w[2] == 5 && w[3] == 14 && h[0] == 15 && h[1] == 1 && h[2] == 1);
  pps.col_width_minus1[2] = 18;   // 10 + 1 + 19 = 30: nothing left for the last column
  CHECK(!nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows));
  pps.col_width_minus1[2] = 4;
  pps.num_tile_cols = 21;
  CHECK(!nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows));
  pps.num_tile_cols = 0;
  CHECK(!nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows));
  pps.uniform_spacing = true;
  pps.num_tile_cols = 31;   // more columns than CTBs
  CHECK(!nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows));
  pps.num_tile_cols = 20;
  pps.num_tile_rows = 17;
  CHECK(nvdec_hevc_tile_grid(sps, pps, w, h, &cols, &rows) && cols == 20 && rows == 17);
  // Buffer sizes and surfaces.
  NvTegraHevcBufferSizes b = nvdec_hevc_buffer_sizes(1920, 1080);   // 30 x 17 columns and rows of 64
  CHECK(b.col_mv_picture == 120u * 68 * 16 && b.col_mv_picture % 256 == 0 && b.col_mv == b.col_mv_picture * 16);
  CHECK(b.filter_part == 30u * 16384 && b.filter == b.filter_part * 6 && b.sao == 30u * 64 && b.bsd_control == 2 * b.sao && b.slice_edge == 5 * b.sao);
  CHECK(b.filter_above == 3 * b.sao && b.sao_above == 4 * b.sao);
  b = nvdec_hevc_buffer_sizes(4096, 4096);
  CHECK(b.col_mv_picture == 256u * 256 * 16);
  CHECK(nvdec_hevc_buffer_sizes(4097, 64).col_mv == 0 && nvdec_hevc_buffer_sizes(64, 0).filter == 0);
  Optional<NvTegraNvdecSurface> s = nvdec_hevc_surface(1920, 1080);
  CHECK(s && s->rows == 1088 && s->pitch == 2048 && s->chroma_offset == uint64_t{2048} * 1088);
  CHECK(!nvdec_hevc_surface(0, 16) && !nvdec_hevc_surface(4100, 16) && nvdec_hevc_surface(4096, 4096));
  // The sequences the engine takes.
  sps = make_sps(416, 240);
  pps = h265::Pps();
  CHECK(nvdec_hevc_supported(sps, pps));
  h265::Sps t = sps;
  t.bit_depth_luma = t.bit_depth_chroma = 10;
  CHECK(!nvdec_hevc_supported(t, pps));
  t = sps;
  t.chroma_format_idc = 3;
  CHECK(!nvdec_hevc_supported(t, pps));
  t = sps;
  t.implicit_rdpcm = true;
  CHECK(!nvdec_hevc_supported(t, pps));
  h265::Pps u = pps;
  u.cross_component_prediction = true;
  CHECK(!nvdec_hevc_supported(sps, u));
  t = make_sps(40, 64);
  CHECK(!nvdec_hevc_supported(t, pps));
  t = make_sps(48, 64);
  CHECK(nvdec_hevc_supported(t, pps));
  t = make_sps(4104, 64);
  CHECK(!nvdec_hevc_supported(t, pps));
  t = make_sps(4096, 2304, 6);
  CHECK(nvdec_hevc_supported(t, pps));
  t = make_sps(416, 240, 3);
  CHECK(!nvdec_hevc_supported(t, pps));
  u = pps;
  u.tiles_enabled = true;
  u.num_tile_cols = 27;   // more than 26 columns of 16
  u.num_tile_rows = 1;
  CHECK(!nvdec_hevc_supported(sps, u));
}

// --- the setup writer

void test_writer() {
  h265::Sps sps = make_sps(1920, 1080, 6);
  sps.max_th_depth_inter = 3;
  sps.max_th_depth_intra = 2;
  sps.scaling_list_enabled = true;
  sps.amp = sps.sao = sps.pcm = true;
  sps.pcm_bit_depth_luma = 7;
  sps.pcm_bit_depth_chroma = 6;
  sps.log2_min_pcm = 3;
  sps.log2_max_pcm = 5;
  sps.pcm_loop_filter_disabled = true;
  sps.temporal_mvp = true;
  sps.strong_intra_smoothing = true;
  sps.log2_max_poc_lsb = 8;
  sps.num_st_rps = 5;
  sps.long_term_ref_pics_present = true;
  sps.num_lt_sps = 3;
  h265::Pps pps;
  pps.dependent_slice_segments = true;
  pps.num_extra_slice_header_bits = 2;
  pps.sign_data_hiding = true;
  pps.num_ref_idx_default[0] = 4;
  pps.num_ref_idx_default[1] = 2;
  pps.init_qp = 30;
  pps.cu_qp_delta_enabled = true;
  pps.diff_cu_qp_delta_depth = 2;
  pps.cb_qp_offset = -3;
  pps.cr_qp_offset = 5;
  pps.beta_offset_div2 = -2;
  pps.tc_offset_div2 = 3;
  pps.weighted_pred = true;
  pps.tiles_enabled = true;
  pps.num_tile_cols = 3;
  pps.num_tile_rows = 2;
  pps.entropy_coding_sync = true;
  pps.loop_filter_across_slices = true;
  pps.lists_modification_present = true;
  pps.log2_parallel_merge_level = 3;
  h265::SliceHeader sh;
  sh.nal_type = h265::kCra;
  sh.st_rps_bits = 11;
  sh.num_delta_pocs_ref_rps_idx = 3;
  h265::OffloadPicture o;
  o.sps = &sps;
  o.pps = &pps;
  o.first = &sh;
  o.poc = 20;
  o.ref_count = 3;
  o.refs[0] = {4, 16, false};
  o.refs[1] = {7, 24, false};
  o.refs[2] = {9, 2, true};
  o.st_before_count = 1;
  o.st_before[0] = 0;
  o.st_after_count = 1;
  o.st_after[0] = 1;
  o.lt_count = 1;
  o.lt_curr[0] = 2;
  NvTegraHevcPicture p;
  p.picture = &o;
  p.ref_index[0] = 5;
  p.ref_index[1] = 0;
  p.ref_index[2] = 15;
  p.current_index = 3;
  p.surface = *nvdec_hevc_surface(1920, 1080);
  p.stream_bytes = 12345;
  p.buffers = nvdec_hevc_buffer_sizes(1920, 1080);
  std::vector<uint8_t> out(300, 0xEE);
  CHECK(nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  const auto word = [&](uint32_t at) { return le32(out, at); };
  CHECK(word(0x30) == 12345 && word(0x34) == 0 && word(0x38) == 0 && word(0x3c) == 0 && out[0x40] == 0 && out[0x41] == 1 && out[0x42] == 0);
  CHECK(word(0x44) == 2048 && word(0x48) == 2048 && word(0x4c) == p.buffers.col_mv_picture / 256 && word(0x50) == p.buffers.sao);
  CHECK(word(0x54) == p.buffers.bsd_control && word(0x58) == (1920u | 1080u << 16));
  CHECK(word(0x5c) == (1u | 8u << 4 | 8u << 8 | 3u << 12 | 6u << 16 | 2u << 20 | 5u << 24));
  CHECK(word(0x60) == (3u | 2u << 3 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 9 | 7u << 10 | 6u << 14 | 3u << 18 | 5u << 22 | 1u << 26 | 1u << 27 | 1u << 28));
  CHECK(word(0x64) == (1u | 2u << 2 | 1u << 5 | 4u << 7 | 2u << 11 | 30u << 15 | 1u << 24 | 2u << 25));
  CHECK(out[0x68] == 0xFD && out[0x69] == 5 && out[0x6a] == 0xFC && out[0x6b] == 6);
  CHECK(word(0x6c) == (1u << 1 | 1u << 4 | 1u << 5 | 3u << 6 | 2u << 11 | 1u << 16 | 1u << 17 | 1u << 21 | 3u << 22));
  CHECK(out[0x70] == 3 && out[0x71] == 0 && (out[0x72] | out[0x73] << 8) == 0x0001);   // index 15 long-term: bit 0
  // RefPicListTemp0: before (16 -> 5), after (24 -> 0), lt (2 -> 15); temp1: after, before, lt.
  CHECK(out[0x74] == 5 && out[0x75] == 0 && out[0x76] == 15 && out[0x77] == 5 && out[0x83] == 5);
  CHECK(out[0x84] == 0 && out[0x85] == 5 && out[0x86] == 15 && out[0x87] == 0 && out[0x93] == 0);
  const auto diff = [&](uint32_t i) { return int16_t(out[0x94 + 2 * i] | out[0x95 + 2 * i] << 8); };
  CHECK(diff(5) == 4 && diff(0) == -4 && diff(15) == 18 && diff(3) == 0 && diff(1) == 0);
  CHECK(out[0xb4] == 0 && out[0xb5] == 1 && out[0xb6] == 3 && out[0xb7] == 0 && out[0xb8] == 0 && out[0xb9] == 0);
  CHECK(word(0xd4) == (4u << 1 | 5u << 5 | 3u << 12 | 3u << 19 | 1u << 27) && word(0xd8) == 11);
  CHECK(word(0xdc) == 0 && word(0xe0) == 0 && word(0xdc + 0x14) == p.buffers.filter_above && word(0xdc + 0x18) == p.buffers.sao_above);
  CHECK(word(0xf8) == 0 && word(0xfc) == 0 && word(0x100) == 0 && word(0x104) == p.buffers.slice_edge && word(0x108) == 0 && out[276] == 0xEE);
  // An IDR picture with its reference picture set from the SPS: the slice's own set is 0 bits, no predicted set.
  sh.nal_type = h265::kIdrNLp;
  sh.st_rps_sps_flag = true;
  o.ref_count = 0;
  o.st_before_count = o.st_after_count = o.lt_count = 0;
  CHECK(nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  CHECK(out[0xb4] == 1 && out[0xb5] == 1 && word(0xd8) == 0 && ((word(0xd4) >> 19) & 0xFF) == 0 && out[0x70] == 0 && out[0x74] == 0 && out[0x84] == 0);
  // Refusals.
  sh.st_rps_sps_flag = false;
  o.ref_count = 3;
  o.st_before_count = 1;
  o.st_after_count = 1;
  o.lt_count = 1;
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), 275)));
  p.ref_index[1] = 3;   // the current picture's index
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  p.ref_index[1] = 16;
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  p.ref_index[1] = 0;
  p.current_index = 16;
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  p.current_index = 3;
  o.refs[2].poc = 20 - 40000;   // a difference beyond 16 bits
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  o.refs[2].poc = 2;
  o.st_after[0] = 7;   // a set naming no reference
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  o.st_after[0] = 1;
  o.ref_count = 16;
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  o.ref_count = 3;
  pps.cb_qp_offset = 200;   // does not fit its char
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  pps.cb_qp_offset = -3;
  sps.width = 70000;   // does not fit 16 bits
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  sps.width = 1920;
  h265::OffloadPicture empty;
  p.picture = &empty;
  CHECK(!nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
  p.picture = &o;
  CHECK(nvdec_hevc_picture_setup(p, ByteView(out.data(), out.size())));
}

// --- streams

uint32_t g_offloaded = 0, g_references = 0, g_long_term = 0, g_tiled = 0, g_scaled = 0;

void check_stream(NvTegraSoc soc, const char* name) {
  Reference ref;
  if (!make_reference(name, &ref)) return;
  Rig rig(soc);
  CHECK(rig.started);
  rig.nvdec.reference = &ref.pictures;
  printf("  %s: %zu pictures, %zu frames, %llu hashes, %s\n", name, ref.pictures.size(), ref.frames.size(), (unsigned long long)ref.hash.checked,
         ref.offloadable ? "engine" : "CPU");
  {
    UniquePointer<IVideoDecoder> decoder = rig.decoder(ref.format);
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    hevc_of(decoder).set_plane_hasher(&g_md5);
    CHECK(rig.power.users == 1 && rig.device.sessions() == 1 && decoder->codec() == VideoCodec::Hevc);
    const std::vector<Frame> frames = decode_all(*decoder, ref.units);
    const NvTegraHevcDecoder& d = hevc_of(decoder);
    const bool same = frames == ref.frames;
    if (!same) printf("  %s: %zu frames, the CPU decoder %zu\n", name, frames.size(), ref.frames.size());
    CHECK(same);
    const H265Decoder::HashStatistics hash = d.hash_statistics();
    CHECK(hash.checked == ref.hash.checked && ref.hash.mismatched == 0);
    // A cropped stream's hash covers the samples outside the window, which the stand-in does not write.
    if (!ref.cropped) CHECK(hash.mismatched == 0);
    if (ref.offloadable) {
      CHECK(d.engine_statistics().pictures == ref.pictures.size() && d.engine_statistics().failed == 0 && d.engine_statistics().damaged == 0);
      CHECK(d.engine_statistics().missing_references == 0 && d.engine_statistics().cpu_sequences == 0);
      CHECK(rig.nvdec.executes == ref.pictures.size() && decoder->statistics().errors == 0 && decoder->statistics().frames == frames.size());
      bool counted = true;
      for (uint32_t i = 0; i < rig.nvdec.picture_indices.size(); ++i) counted &= rig.nvdec.picture_indices[i] == i;
      CHECK(counted);
      ++g_offloaded;
      g_references += rig.nvdec.references_checked;
      g_long_term += rig.nvdec.long_term_seen;
      g_tiled += rig.nvdec.tiled;
      g_scaled += rig.nvdec.scaled;
    } else {
      CHECK(rig.nvdec.executes == 0 && d.engine_statistics().pictures == 0 && d.engine_statistics().failed == 0);
      CHECK(d.engine_statistics().cpu_sequences >= 1);
    }
    expect_clean(rig);
  }
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
}

void test_streams() {
  for (const char* s : {"hevc_intra", "hevc_intra_filt", "hevc_ipp", "hevc_ipp_filt", "hevc_bframes", "hevc_cra", "hevc_maxref", "hevc_weighted",
                        "hevc_scaling", "hevc_slices", "hevc_wpp", "hevc_ctu64", "hevc_qcif", "hevc_oddsize", "hevc_tools", "hevc_cip", "hevc_still",
                        "hevc_lowrate", "hevc_cutree_off"})
    check_stream(NvTegraSoc::Tegra210, s);
  // Long-term references, list modifications, a POC LSB of 4 bits that wraps, temporal layers, three slices (tests/data/NvTegra/make_hevc_longterm.sh).
  check_stream(NvTegraSoc::Tegra210, "NvTegra/hevc_longterm");
  check_stream(NvTegraSoc::Tegra186, "NvTegra/hevc_longterm");
  check_stream(NvTegraSoc::Tegra186, "hevc_bframes");
  check_stream(NvTegraSoc::Tegra194, "hevc_cra");
  check_stream(NvTegraSoc::Tegra234, "hevc_maxref");
  // Streams the engine is not given: Main 10, the range extensions.
  for (const char* s : {"hevc10_intra_raw", "hevc10_slices", "hevcrext_444_8", "hevcrext_400_8", "hevcrext_422_10"}) check_stream(NvTegraSoc::Tegra210, s);
  CHECK(g_offloaded >= 20 && g_references > 0 && g_scaled > 0 && g_long_term > 0);
  printf("  %u streams on the engine, %u references checked by content, %u long-term, %u tiled and %u scaled pictures\n", g_offloaded, g_references,
         g_long_term, g_tiled, g_scaled);
}

// BGRA out: the same pictures, converted.
void test_bgra_output() {
  Reference ref;
  if (!make_reference("hevc_bframes", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.pictures;
  UniquePointer<IVideoDecoder> decoder = rig.decoder(PixelFormat::Bgra8888);
  CHECK(decoder.get() != nullptr);
  if (!decoder) return;
  const std::vector<Frame> frames = decode_all(*decoder, ref.units);
  CHECK(frames.size() == ref.frames.size() && !frames.empty() && frames[0].bytes.size() == uint64_t{frames[0].width} * frames[0].height * 4);
  CHECK(decoder->output_format().pixel_format == PixelFormat::Bgra8888);
  expect_clean(rig);
}

// --- failures

void test_open_failures() {
  Reference ref;
  if (!make_reference("hevc_ipp", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.device.can_decode(VideoCodec::Hevc));
  // An hvcC record the CPU decoder refuses: nothing is kept.
  const uint8_t junk[3] = {7, 7, 7};
  CHECK(rig.decoder(PixelFormat::I420, ConstByteView(junk, 3)).get() == nullptr && !strcmp(rig.device.last_error(), "closed"));
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
  rig.power.fail = true;
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0);
  rig.power.fail = false;
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "no channel"));
  for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
  const uint64_t before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 400 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoDecoder> d = rig.decoder();
    rig.board.arena.clear_failures();
    opened = d.get() != nullptr;
    if (!opened) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == before);
  }
  CHECK(opened && rig.board.arena.live_device_allocations() == before);
}

// Memory runs out at every device allocation of the first pictures: those pictures fail (grey), nothing breaks or leaks; after a reset the stream
// decodes in full.
void test_out_of_memory() {
  Reference ref;
  if (!make_reference("hevc_bframes", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t before = rig.board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 10; ++n) {   // (the first pictures allocates its buffers, the surfaces, the data and the offsets)
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) continue;
    rig.board.arena.fail_after(n, /*device_only=*/true);
    const std::vector<Frame> frames = decode_all(*d, ref.units);
    rig.board.arena.clear_failures();
    CHECK(hevc_of(d).engine_statistics().failed > 0 && d->statistics().errors >= hevc_of(d).engine_statistics().failed);
    CHECK(frames.size() == ref.frames.size());
    d->reset();
    const uint64_t pictures = hevc_of(d).engine_statistics().pictures;
    (void)decode_all(*d, ref.units);
    CHECK(hevc_of(d).engine_statistics().pictures == pictures + ref.pictures.size());
    d.reset();
    CHECK(rig.board.arena.live_device_allocations() == before);
  }
  rig.nvdec.violations.clear();
}

void test_hang_and_errors() {
  Reference ref;
  if (!make_reference("hevc_ipp", &ref)) return;
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    rig.board.host1x.hang(FakeNvTegraHevc::kClass);
    std::vector<std::vector<uint8_t>> first(ref.units.begin(), ref.units.begin() + 2);
    const std::vector<Frame> grey = decode_all(*d, first);
    CHECK(hevc_of(d).engine_statistics().failed == 2 && hevc_of(d).engine_statistics().pictures == 0 && grey.size() == 2);
    rig.board.host1x.hang(FakeNvTegraHevc::kClass, false);
    d->reset();
    (void)decode_all(*d, ref.units);
    CHECK(hevc_of(d).engine_statistics().pictures == ref.pictures.size() && hevc_of(d).engine_statistics().failed == 2);
    rig.nvdec.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    Rig rig(NvTegraSoc::Tegra186);
    rig.nvdec.reference = &ref.pictures;
    rig.nvdec.error_status = 0xdec20006;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    const std::vector<Frame> frames = decode_all(*d, ref.units);
    CHECK(frames == ref.frames && hevc_of(d).engine_statistics().damaged == ref.pictures.size());
    CHECK(hevc_of(d).last_status().error_status == 0xdec20006 && d->statistics().errors == ref.pictures.size());
    expect_clean(rig);
  }
}

// A reference the engine never decoded (its job failed): it gets an index of its own with a mid-grey surface, and is counted. The CPU decoder's
// picture of it is grey too (a failed offload), so the pictures that predict from it come out as the CPU decoder would make them from grey.
void test_missing_reference() {
  Reference ref;
  if (!make_reference("hevc_ipp", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.skip_checks = true;
  UniquePointer<IVideoDecoder> d = rig.decoder();
  CHECK(d.get() != nullptr);
  if (!d) return;
  rig.board.host1x.hang(FakeNvTegraHevc::kClass);
  std::vector<std::vector<uint8_t>> first(ref.units.begin(), ref.units.begin() + 1);
  (void)decode_all(*d, first);
  rig.board.host1x.hang(FakeNvTegraHevc::kClass, false);
  // (flush() above ended the stream: start again at the same IDR picture, which the CPU decoder keeps as a failed reference this time.)
  d->reset();
  rig.board.host1x.hang(FakeNvTegraHevc::kClass);
  VideoPacket packet;
  packet.data = ConstByteView(ref.units[0].data(), ref.units[0].size());
  CHECK(d->submit(packet) == SubmitResult::Accepted);
  packet.data = ConstByteView(ref.units[1].data(), ref.units[1].size());
  packet.pts_us = kFrameUs;
  (void)d->submit(packet);   // (the IDR picture is finished, and fails, when its successor's first slice arrives)
  rig.board.host1x.hang(FakeNvTegraHevc::kClass, false);
  std::vector<std::vector<uint8_t>> rest(ref.units.begin() + 2, ref.units.begin() + 4);
  (void)decode_all(*d, rest);
  CHECK(hevc_of(d).engine_statistics().failed >= 2 && hevc_of(d).engine_statistics().missing_references >= 1);
  CHECK(hevc_of(d).engine_statistics().pictures >= 2);
  rig.nvdec.violations.clear();
  rig.board.host1x.clear_violations();
}

// A stream that switches from 8-bit Main to Main 10: the first part goes to the engine, the second to the CPU, counted once.
void test_switch_to_cpu() {
  Reference main8, main10;
  if (!make_reference("hevc_ipp", &main8) || !make_reference("hevc10_intra_raw", &main10)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.skip_checks = true;
  UniquePointer<IVideoDecoder> d = rig.decoder();
  CHECK(d.get() != nullptr);
  if (!d) return;
  std::vector<std::vector<uint8_t>> both = main8.units;
  both.insert(both.end(), main10.units.begin(), main10.units.end());
  (void)decode_all(*d, both);
  CHECK(hevc_of(d).engine_statistics().pictures == main8.pictures.size() && hevc_of(d).engine_statistics().cpu_sequences == 1);
  CHECK(rig.nvdec.executes == main8.pictures.size());
  rig.nvdec.violations.clear();
}

// Corrupted streams: nothing may reach outside its buffers, the decoder goes on.
void test_corrupted() {
  for (const char* name : {"hevc_bframes", "hevc_slices", "hevc_wpp"}) {
    Reference ref;
    if (!make_reference(name, &ref)) continue;
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    for (int seed = 1; seed <= 6; ++seed) {
      std::vector<std::vector<uint8_t>> bad = ref.units;
      uint32_t x = 0x9E3779B9u * uint32_t(seed);
      for (std::vector<uint8_t>& p : bad) {
        for (size_t i = 6 + seed % 3; i < p.size(); i += 29 + size_t(seed)) {
          x = x * 1664525u + 1013904223u;
          p[i] ^= uint8_t(1u << (x >> 29));
        }
        if (seed >= 5) p.resize(p.size() * size_t(seed - 3) / 4);
      }
      UniquePointer<IVideoDecoder> d = rig.decoder();
      CHECK(d.get() != nullptr);
      if (!d) continue;
      (void)decode_all(*d, bad);
      for (const std::string& v : rig.nvdec.violations) {
        if (v.find("outside device memory") != std::string::npos) {
          printf("FAILED: corrupted %s %d: %s\n", name, seed, v.c_str());
          ++g_failed;
        }
      }
      rig.nvdec.violations.clear();
    }
    CHECK(rig.board.host1x.violations().empty());
  }
}

void test_shutdown_under_decoder() {
  Reference ref;
  if (!make_reference("hevc_bframes", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.pictures;
  const uint64_t before = rig.board.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d = rig.decoder();
  CHECK(d.get() != nullptr);
  if (!d) return;
  for (size_t i = 0; i < 4; ++i) {
    VideoPacket p;
    p.data = ConstByteView(ref.units[i].data(), ref.units[i].size());
    p.pts_us = int64_t(i) * kFrameUs;
    (void)d->submit(p);
    VideoFrame f;
    while (d->receive(&f)) {}
  }
  CHECK(rig.power.users == 1 && hevc_of(d).engine_statistics().pictures >= 2);
  rig.device.shutdown();
  CHECK(!rig.device.running() && rig.power.users == 0 && rig.board.arena.live_device_allocations() == before);
  VideoPacket p;
  p.data = ConstByteView(ref.units[4].data(), ref.units[4].size());
  CHECK(d->submit(p) == SubmitResult::Invalid);
  VideoFrame f;
  CHECK(!d->receive(&f));
  d.reset();
  CHECK(rig.power.users == 0);
  expect_clean(rig);
}

}  // namespace

int main() {
  test_tables();
  test_helpers();
  test_writer();
  test_streams();
  test_bgra_output();
  test_open_failures();
  test_out_of_memory();
  test_hang_and_errors();
  test_missing_reference();
  test_switch_to_cpu();
  test_corrupted();
  test_shutdown_under_decoder();
  if (g_failed) {
    printf("NvTegraHevcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraHevcTest: all passed\n");
  return 0;
}
