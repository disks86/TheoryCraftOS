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

// Host test of VP9 decoding on NVDEC (Tegra.VideoEngines.md 2.4, the C5B0 VP9 methods, nvdec_vp9_pic_s and the entropy structures of 5): the generated
// tables against offsets typed from the document; the header parser, the compressed-header reader and the tile parser on truncated and bit-flipped
// input; the layout writers' refusals; then the VP9 streams of tests/data decoded through host1x by the firmware stand-in of tests/FakeNvTegraVp9.hpp,
// which checks every picture setup, probability table, tile table, buffer pair and reference surface against the CPU decoder's own view of the same
// frame and writes that decoder's pictures and symbol counts: the session must give back exactly the CPU decoder's frames, which it only does when its
// own compressed-header reading, context handling and backward adaptation match the CPU decoder's frame after frame. Then the streams the engine is
// not given (10-bit, 4:4:4), and every failure: engine power, memory running out while opening and decoding, a hung engine, an error status, corrupted
// streams, the device shut down under a live decoder.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVp9Test
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraVp9.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9Probs.hpp"
#include "Hardware/VideoCodec/Software/Vp9.hpp"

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

// The frames of an IVF file: a 32-byte file header (its own length at bytes 6-7), then each frame behind a 12-byte header (size, time).
std::vector<std::vector<uint8_t>> ivf_packets(const std::vector<uint8_t>& file) {
  std::vector<std::vector<uint8_t>> packets;
  if (file.size() < 32 || memcmp(file.data(), "DKIF", 4) != 0) return packets;
  size_t at = file[6] | size_t{file[7]} << 8;
  while (at + 12 <= file.size()) {
    const size_t size = file[at] | size_t{file[at + 1]} << 8 | size_t{file[at + 2]} << 16 | size_t{file[at + 3]} << 24;
    at += 12;
    if (size > file.size() - at) break;
    packets.emplace_back(file.begin() + long(at), file.begin() + long(at + size));
    at += size;
  }
  return packets;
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

// A stream: its packets, the CPU decoder's frames, and the CPU decoder's frames as the engine must be told of them.
struct Reference {
  std::vector<std::vector<uint8_t>> packets;
  std::vector<Frame> frames;
  std::vector<Vp9RefFrame> engine;
};

bool make_reference(const char* name, Reference* ref) {
  char path[128];
  snprintf(path, sizeof path, "tests/data/%s.ivf", name);
  ref->packets = ivf_packets(read_file(path));
  if (ref->packets.empty()) {
    printf("FAILED: %s missing\n", path);
    ++g_failed;
    return false;
  }
  HeapAllocator heap;
  Vp9Decoder cpu(heap);
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : ref->packets) {
    (void)cpu.decode(ConstByteView(p.data(), p.size()), pts);
    pts += 40000;
    while (cpu.receive(&f)) ref->frames.push_back(frame_of(f));
  }
  vp9_reference_frames(heap, ref->packets, &ref->engine);
  return !ref->frames.empty();
}

std::vector<Frame> decode_all(IVideoDecoder& decoder, const std::vector<std::vector<uint8_t>>& packets) {
  std::vector<Frame> frames;
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : packets) {
    VideoPacket packet;
    packet.data = ConstByteView(p.data(), p.size());
    packet.pts_us = pts;
    pts += 40000;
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

void expect_clean_at(FakeNvTegraVp9& nvdec, FakeNvTegraHost1x& host1x, int line) {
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
  FakeNvTegraVp9 nvdec;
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
  UniquePointer<IVideoDecoder> decoder(PixelFormat output = PixelFormat::I420) {
    DecoderConfig config;
    config.codec = VideoCodec::Vp9;
    config.output = output;
    return device.create_decoder(config);
  }
};

const NvTegraVp9Decoder& vp9_of(const UniquePointer<IVideoDecoder>& d) { return static_cast<const NvTegraVp9Decoder&>(*d); }

// --- tables

void test_tables() {
  namespace M = nvdec_method;
  namespace L = nvdec_layout::nvdec_vp9_pic_s;
  namespace P = nvdec_layout::nvdec_vp9EntropyProbs_t;
  namespace A = nvdec_layout::nvdec_vp9AdaptiveEntropyProbs_t;
  namespace C = nvdec_layout::nvdec_vp9EntropyCounts_t;
  // The C5B0 VP9 methods (section 3).
  CHECK(M::kVp9SetProbTabBufOffset == 0x5c0 && M::kVp9SetCtxCounterBufOffset == 0x5c4 && M::kVp9SetSegmentReadBufOffset == 0x5c8);
  CHECK(M::kVp9SetSegmentWriteBufOffset == 0x5cc && M::kVp9SetTileSizeBufOffset == 0x5d0 && M::kVp9SetColMvwriteBufOffset == 0x5d4);
  CHECK(M::kVp9SetColMvreadBufOffset == 0x5d8 && M::kVp9SetFilterBufferOffset == 0x5dc && M::kSetPictureLumaOffset3 == 0x43c && M::kSetPictureChromaOffset3 == 0x480);
  CHECK(nvdec_field::kSetApplicationIdIdVp9 == 9 && nvdec_field::kSetControlParamsCodecTypeVp9 == 9);
  // nvdec_vp9_pic_s (section 5).
  CHECK(L::kSize == 256 && L::stream_len.offset == 0x30 && L::sw_hdr_skip_length.offset == 0x39 && L::sw_hdr_skip_length.shift == 2 && L::sw_hdr_skip_length.width == 14);
  CHECK(L::ref0_width.offset == 0x48 && L::ref2_stride.offset == 0x5c && L::width.offset == 0x60 && L::framestride.offset == 0x64);
  CHECK(L::keyFrame.offset == 0x68 && L::keyFrame.width == 1 && L::intraOnly.shift == 5 && L::refFrameSignBias.offset == 0x6c);
  CHECK(L::transform_mode.offset == 0x77 && L::comp_var_ref.offset == 0x7c && L::segmentFeatureData.offset == 0xa4 && L::segmentFeatureData.bytes == 64);
  CHECK(L::mbRefLfDelta.offset == 0xe5 && L::v1.offset == 0xec && nvdec_layout::nvdec_vp9_pic_v1_s::bit_depth.offset == 4 &&
        nvdec_layout::nvdec_vp9_pic_v1_s::bit_depth.shift == 1 && nvdec_layout::nvdec_vp9_pic_v1_s::bit_depth.width == 4);
  CHECK(P::kSize == 3744 && P::kf_bmode_probB.offset == 0x320 && P::mb_segment_tree_probs.offset == 0x387 && P::kf_uv_mode_prob.offset == 0x3a0 && P::a.offset == 0x400);
  CHECK(A::kSize == 2720 && A::sb_ymode_probB.offset == 0x7c && A::partition_prob.offset == 0xa0 && A::nmvc.offset == 0x13b && A::probCoeffs32x32.offset == 0x860);
  CHECK(C::kSize == 13264 && C::nmvcount.offset == 0x528 && C::countCoeffs.offset == 0x6d0 && C::countEobs.offset == 0x2ad0);
  CHECK(nvdec_layout::nvdec_nmv_context::bits.offset == 0x31 && nvdec_layout::nvdec_nmv_context_counts::hp.offset == 0x198);
}

// --- the parsers on damaged input

void test_header_parser() {
  Reference ref;
  if (!make_reference("vp9_segments", &ref)) return;
  // Every frame: what the parser reads agrees with what the CPU decoder read.
  NvTegraVp9Header h;
  uint32_t parsed = 0;
  for (const std::vector<uint8_t>& p : ref.packets) {
    if (!nv_vp9_parse_header(ConstByteView(p.data(), p.size()), &h)) continue;
    ++parsed;
  }
  CHECK(parsed == ref.packets.size());   // (a superframe: its first frame)
  const std::vector<uint8_t>& key = ref.packets[0];
  CHECK(nv_vp9_parse_header(ConstByteView(key.data(), key.size()), &h) && h.intra && !h.show_existing_frame && h.frame_context_idx == 0);
  CHECK(h.filter_level == ref.engine[0].filter_level && h.sharpness_level == ref.engine[0].sharpness);
  // Truncated: a key frame's uncompressed header cut anywhere before its loop filter fields is refused.
  for (size_t n = 0; n < 10; ++n) CHECK(!nv_vp9_parse_header(ConstByteView(key.data(), n), &h));
  // Not a frame: the frame marker, the sync code.
  std::vector<uint8_t> bad = key;
  bad[0] ^= 0x80;
  CHECK(!nv_vp9_parse_header(ConstByteView(bad.data(), bad.size()), &h));
  bad = key;
  bad[1] ^= 0x10;   // inside the sync code
  CHECK(!nv_vp9_parse_header(ConstByteView(bad.data(), bad.size()), &h));
  // Bit flips everywhere in the first bytes: refused or parsed, never past the data (ASan).
  for (size_t bit = 0; bit < 32 * 8; ++bit) {
    std::vector<uint8_t> f(key.begin(), key.begin() + long(key.size() < 32 ? key.size() : 32));
    if (bit / 8 >= f.size()) break;
    f[bit / 8] ^= uint8_t(1u << (bit % 8));
    (void)nv_vp9_parse_header(ConstByteView(f.data(), f.size()), &h);
  }
  // The loop filter deltas a header updates.
  NvTegraVp9LoopFilterDeltas d;
  CHECK(d.ref[0] == 1 && d.ref[1] == 0 && d.ref[2] == -1 && d.ref[3] == -1 && d.mode[0] == 0 && d.mode[1] == 0);
  NvTegraVp9Header u;
  u.mode_ref_delta_update = true;
  u.ref_delta_present[2] = true;
  u.ref_delta[2] = 5;
  u.mode_delta_present[1] = true;
  u.mode_delta[1] = -7;
  d.apply(u);
  CHECK(d.ref[2] == 5 && d.ref[0] == 1 && d.mode[1] == -7 && d.mode[0] == 0);
  d.reset();
  CHECK(d.ref[2] == -1 && d.mode[1] == 0);
}

void test_compressed_header() {
  vp9::FrameContext fc;
  nv_vp9_default_context(&fc);
  CHECK(fc.initialized && fc.skip_probs[0] == 192 && fc.coef_probs[0][0][0][0][0][0] == 195);
  vp9::OffloadFrame o;
  o.info.key_frame = true;
  o.base_qindex = 60;
  NvTegraVp9Compressed c;
  // Empty: refused (the boolean decoder has nothing to start from); a set marker bit: refused.
  CHECK(!nv_vp9_read_compressed_header(ConstByteView(), o, &fc, &c));
  const uint8_t marker[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(!nv_vp9_read_compressed_header(ConstByteView(marker, 4), o, &fc, &c));
  // A real compressed header, then the same cut short and with bits flipped: never past the data.
  Reference ref;
  if (!make_reference("vp9_inter", &ref)) return;
  const std::vector<uint8_t>& p = ref.packets[1];
  for (size_t n = 1; n < 24 && n < p.size(); ++n) {
    vp9::FrameContext f;
    nv_vp9_default_context(&f);
    (void)nv_vp9_read_compressed_header(ConstByteView(p.data() + p.size() - n, n), o, &f, &c);
  }
  // Lossless: the transform mode is not coded (only 4x4).
  vp9::OffloadFrame lossless;
  lossless.info.key_frame = true;
  const uint8_t zeros[16] = {};
  vp9::FrameContext f;
  nv_vp9_default_context(&f);
  CHECK(nv_vp9_read_compressed_header(ConstByteView(zeros, 16), lossless, &f, &c) && c.tx_mode == vp9::ONLY_4X4 && c.reference_mode == 0);
}

void test_tiles() {
  NvTegraVp9Tile tiles[kNvVp9MaxTiles];
  ArrayView<NvTegraVp9Tile> out(tiles, kNvVp9MaxTiles);
  uint32_t count = 0;
  // Two columns: a 4-byte size, 3 bytes, then the last tile (the rest).
  const uint8_t two[] = {0, 0, 0, 3, 0xA, 0xB, 0xC, 0xD, 0xE};
  CHECK(nv_vp9_tiles(ConstByteView(two, sizeof two), 1, 0, out, &count) && count == 2);
  CHECK(tiles[0].offset == 4 && tiles[0].bytes == 3 && tiles[1].offset == 7 && tiles[1].bytes == 2);
  CHECK(nv_vp9_tiles(ConstByteView(two, sizeof two), 0, 0, out, &count) && count == 1 && tiles[0].offset == 0 && tiles[0].bytes == sizeof two);
  // Truncated marker, a size past the end, an empty tile, the limits.
  CHECK(!nv_vp9_tiles(ConstByteView(two, 3), 1, 0, out, &count));
  const uint8_t past[] = {0, 0, 1, 0, 1, 2};
  CHECK(!nv_vp9_tiles(ConstByteView(past, sizeof past), 1, 0, out, &count));
  const uint8_t empty_last[] = {0, 0, 0, 2, 1, 2};
  CHECK(!nv_vp9_tiles(ConstByteView(empty_last, sizeof empty_last), 1, 0, out, &count));
  const uint8_t empty_first[] = {0, 0, 0, 0, 1, 2};
  CHECK(!nv_vp9_tiles(ConstByteView(empty_first, sizeof empty_first), 1, 0, out, &count));
  CHECK(!nv_vp9_tiles(ConstByteView(two, sizeof two), 7, 0, out, &count) && !nv_vp9_tiles(ConstByteView(two, sizeof two), 0, 3, out, &count));
  CHECK(!nv_vp9_tiles(ConstByteView(two, sizeof two), 1, 0, ArrayView<NvTegraVp9Tile>(tiles, 1), &count));
  CHECK(!nv_vp9_tiles(ConstByteView(), 0, 0, out, &count));
}

uint32_t le16(const std::vector<uint8_t>& s, size_t at) { return uint32_t(s[at]) | uint32_t(s[at + 1]) << 8; }

void test_writers() {
  vp9::FrameContext fc;
  nv_vp9_default_context(&fc);
  vp9::Segmentation seg;
  for (int i = 0; i < 7; ++i) seg.tree_probs[i] = uint8_t(10 + i);
  for (int i = 0; i < 3; ++i) seg.pred_probs[i] = uint8_t(20 + i);
  std::vector<uint8_t> probs(3744, 0xEE), mine;
  CHECK(!nv_vp9_write_probabilities(fc, seg, ByteView(probs.data(), 3743)));
  CHECK(nv_vp9_write_probabilities(fc, seg, ByteView(probs.data(), probs.size())));
  vp9_put_probs(fc, seg, &mine);
  CHECK(probs == mine);
  // The counts: read back what the layout of section 5 holds.
  vp9::FrameCounts counts = {};
  unsigned v = 1;
  for (auto& a : counts.inter_mode)
    for (unsigned& x : a) x = v++;
  for (auto& a : counts.coef[2][1][0][3][4]) a = v++;
  counts.eob_branch[3][1][1][5][5] = 777;
  counts.mv_comps[1].bits[9][1] = 31;
  counts.mv_comps[0].class0_fp[1][3] = 41;
  counts.tx.p16x16[1][2] = 51;
  counts.single_ref[4][1][0] = 61;
  std::vector<uint8_t> layout;
  vp9_put_counts(counts, &layout);
  vp9::FrameCounts back = {};
  CHECK(!nv_vp9_read_counts(ConstByteView(layout.data(), layout.size() - 1), &back));
  CHECK(nv_vp9_read_counts(ConstByteView(layout.data(), layout.size()), &back));
  CHECK(memcmp(&back, &counts, sizeof counts) == 0);
  // The picture setup: too small a structure, and a value that does not fit its field.
  vp9::OffloadFrame o;
  o.info.width = 64;
  o.info.height = 64;
  NvTegraVp9Picture p;
  p.frame = &o;
  p.current.width = 64;
  p.current.height = 64;
  p.current.layout.pitch = 256;
  std::vector<uint8_t> setup(256, 0xAA);
  CHECK(!nvdec_vp9_picture_setup(p, ByteView(setup.data(), 255)));
  CHECK(nvdec_vp9_picture_setup(p, ByteView(setup.data(), setup.size())) && setup[0x60] == 64 && le16(setup, 0x64) == 256 && le16(setup, 0x66) == 256);
  CHECK(setup[0x76] == 1 && setup[0xe5] == 1 && setup[0xe7] == 0xFF);   // lossless (all quantizers 0); the default deltas
  o.y_dc_delta_q = 200;
  CHECK(!nvdec_vp9_picture_setup(p, ByteView(setup.data(), setup.size())));
  o.y_dc_delta_q = -15;
  CHECK(nvdec_vp9_picture_setup(p, ByteView(setup.data(), setup.size())) && setup[0x73] == 0xF1);
  p.current.layout.pitch = 0x10000;
  CHECK(!nvdec_vp9_picture_setup(p, ByteView(setup.data(), setup.size())));
  p.frame = nullptr;
  CHECK(!nvdec_vp9_picture_setup(p, ByteView(setup.data(), setup.size())));
  // Buffer sizes.
  const NvTegraVp9BufferSizes s = nvdec_vp9_buffer_sizes(65, 64);
  CHECK(s.segment_map == 256 && s.motion == 128 * 16 && s.filter_above == 32 * 1024 && s.filter == 64 * 1024);
}

// --- streams

void check_stream(NvTegraSoc soc, const char* name) {
  Reference ref;
  if (!make_reference(name, &ref)) return;
  Rig rig(soc);
  CHECK(rig.started);
  rig.nvdec.reference = &ref.engine;
  uint32_t adapted = 0, compound = 0, hidden = 0, segmented = 0;
  for (const Vp9RefFrame& f : ref.engine) {
    adapted += f.adapted;
    compound += f.reference_mode != 0;
    hidden += !f.shown;
    segmented += f.seg.enabled;
  }
  printf("  %s: %zu frames, %u adapted, %u compound, %u hidden, %u segmented\n", name, ref.engine.size(), adapted, compound, hidden, segmented);
  {
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    CHECK(rig.power.users == 1 && rig.device.sessions() == 1 && decoder->codec() == VideoCodec::Vp9);
    const std::vector<Frame> frames = decode_all(*decoder, ref.packets);
    const NvTegraVp9Decoder& d = vp9_of(decoder);
    const bool same = frames == ref.frames;
    if (!same) printf("  %s on %s: %zu frames, the CPU decoder %zu\n", name, soc_info(soc)->name, frames.size(), ref.frames.size());
    CHECK(same);
    CHECK(d.engine_statistics().pictures == ref.engine.size() && d.engine_statistics().failed == 0 && d.engine_statistics().damaged == 0);
    if (d.engine_statistics().failed) printf("  %s: %llu failed\n", name, (unsigned long long)d.engine_statistics().failed);
    CHECK(d.engine_statistics().missing_references == 0 && d.engine_statistics().cpu_sequences == 0);
    CHECK(rig.nvdec.executes == ref.engine.size() && decoder->statistics().errors == 0 && decoder->statistics().frames == frames.size());
    bool counted = true;
    for (uint32_t i = 0; i < rig.nvdec.picture_indices.size(); ++i) counted &= rig.nvdec.picture_indices[i] == i;
    CHECK(counted);
    expect_clean(rig);
  }
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
}

void test_streams() {
  for (const char* s : {"vp9_intra", "vp9_inter", "vp9_altref", "vp9_segments", "vp9_tiles", "vp9_lossless", "vp9_scaled", "NvTegra/vp9_adaptive",
                        "NvTegra/vp9_adaptive_tiles"})
    check_stream(NvTegraSoc::Tegra210, s);
  check_stream(NvTegraSoc::Tegra234, "NvTegra/vp9_adaptive");
  check_stream(NvTegraSoc::Tegra186, "vp9_inter");
  check_stream(NvTegraSoc::Tegra194, "vp9_altref");
  check_stream(NvTegraSoc::Tegra234, "vp9_segments");
}

// Streams the engine is not given: decoded on the CPU, whole.
void test_cpu_streams() {
  for (const char* name : {"vp9_10bit", "vp9_444"}) {
    Reference ref;
    if (!make_reference(name, &ref)) continue;
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    CHECK(decoder.get() != nullptr);
    if (!decoder) continue;
    const std::vector<Frame> frames = decode_all(*decoder, ref.packets);
    CHECK(frames == ref.frames && rig.nvdec.executes == 0);
    CHECK(vp9_of(decoder).engine_statistics().cpu_sequences >= 1 && vp9_of(decoder).engine_statistics().pictures == 0);
    expect_clean(rig);
  }
}

// BGRA out: the same pictures, converted.
void test_bgra_output() {
  Reference ref;
  if (!make_reference("vp9_inter", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.engine;
  UniquePointer<IVideoDecoder> decoder = rig.decoder(PixelFormat::Bgra8888);
  CHECK(decoder.get() != nullptr);
  if (!decoder) return;
  const std::vector<Frame> frames = decode_all(*decoder, ref.packets);
  CHECK(frames.size() == ref.frames.size() && !frames.empty() && frames[0].bytes.size() == uint64_t{frames[0].width} * frames[0].height * 4);
  CHECK(decoder->output_format().pixel_format == PixelFormat::Bgra8888);
  expect_clean(rig);
}

// --- failures

void test_open_failures() {
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.device.can_decode(VideoCodec::Vp9));
  rig.power.fail = true;
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0);
  rig.power.fail = false;
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "no channel"));
  for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
  const uint64_t before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 40 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoDecoder> d = rig.decoder();
    rig.board.arena.clear_failures();
    opened = d.get() != nullptr;
    if (!opened) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == before);
  }
  CHECK(opened && rig.board.arena.live_device_allocations() == before);
}

// Memory runs out at every allocation of the first frames: those frames fail (grey), nothing breaks, nothing leaks; the next key frame decodes again.
void test_out_of_memory() {
  Reference ref;
  if (!make_reference("vp9_inter", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t before = rig.board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 11; ++n) {   // (the first frame alone allocates 11 buffers: a surface, eight of its own, the slice data and offsets)
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) continue;
    rig.board.arena.fail_after(n, /*device_only=*/true);
    const std::vector<Frame> frames = decode_all(*d, ref.packets);
    rig.board.arena.clear_failures();
    CHECK(vp9_of(d).engine_statistics().failed > 0 && d->statistics().errors >= vp9_of(d).engine_statistics().failed);
    CHECK(frames.size() == ref.frames.size());
    // After a reset the stream decodes in full again.
    d->reset();
    rig.nvdec.violations.clear();
    const uint64_t pictures = vp9_of(d).engine_statistics().pictures;
    (void)decode_all(*d, ref.packets);
    CHECK(vp9_of(d).engine_statistics().pictures == pictures + ref.engine.size());
    d.reset();
    CHECK(rig.board.arena.live_device_allocations() == before);
  }
  rig.nvdec.violations.clear();
}

void test_hang_and_errors() {
  Reference ref;
  if (!make_reference("vp9_intra", &ref)) return;
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    rig.board.host1x.hang(FakeNvTegraVp9::kClass);
    std::vector<std::vector<uint8_t>> first(ref.packets.begin(), ref.packets.begin() + 2);
    const std::vector<Frame> grey = decode_all(*d, first);
    CHECK(vp9_of(d).engine_statistics().failed == 2 && vp9_of(d).engine_statistics().pictures == 0 && grey.size() == 2);
    rig.board.host1x.hang(FakeNvTegraVp9::kClass, false);
    d->reset();
    (void)decode_all(*d, ref.packets);
    CHECK(vp9_of(d).engine_statistics().pictures == ref.engine.size() && vp9_of(d).engine_statistics().failed == 2);
    rig.nvdec.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    Rig rig(NvTegraSoc::Tegra186);
    rig.nvdec.reference = &ref.engine;
    rig.nvdec.error_status = 0xdec90001;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    const std::vector<Frame> frames = decode_all(*d, ref.packets);
    CHECK(frames == ref.frames && vp9_of(d).engine_statistics().damaged == ref.engine.size());
    CHECK(vp9_of(d).last_status().error_status == 0xdec90001 && d->statistics().errors == ref.engine.size());
    expect_clean(rig);
  }
}

// Corrupted streams: nothing may reach outside its buffers, the decoder goes on.
void test_corrupted() {
  Reference ref;
  if (!make_reference("vp9_tiles", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.skip_checks = true;
  for (int seed = 1; seed <= 6; ++seed) {
    std::vector<std::vector<uint8_t>> bad = ref.packets;
    uint32_t x = 0x9E3779B9u * uint32_t(seed);
    for (std::vector<uint8_t>& p : bad) {
      for (size_t i = seed % 3; i < p.size(); i += 37 + size_t(seed)) {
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
        printf("FAILED: corrupted stream %d: %s\n", seed, v.c_str());
        ++g_failed;
      }
    }
    rig.nvdec.violations.clear();
  }
  CHECK(rig.board.host1x.violations().empty());
}

void test_shutdown_under_decoder() {
  Reference ref;
  if (!make_reference("vp9_inter", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.engine;
  const uint64_t before = rig.board.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d = rig.decoder();
  CHECK(d.get() != nullptr);
  if (!d) return;
  std::vector<std::vector<uint8_t>> first(ref.packets.begin(), ref.packets.begin() + 3);
  (void)decode_all(*d, first);
  CHECK(rig.power.users == 1 && vp9_of(d).engine_statistics().pictures >= 3);
  rig.device.shutdown();
  CHECK(!rig.device.running() && rig.power.users == 0 && rig.board.arena.live_device_allocations() == before);
  VideoPacket p;
  p.data = ConstByteView(ref.packets[3].data(), ref.packets[3].size());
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
  test_header_parser();
  test_compressed_header();
  test_tiles();
  test_writers();
  test_streams();
  test_cpu_streams();
  test_bgra_output();
  test_open_failures();
  test_out_of_memory();
  test_hang_and_errors();
  test_corrupted();
  test_shutdown_under_decoder();
  if (g_failed) {
    printf("NvTegraVp9Test: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraVp9Test: all passed\n");
  return 0;
}
