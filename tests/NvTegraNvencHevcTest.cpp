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

// Host test of HEVC encoding on NVENC (Tegra.VideoEngines.md 2.1, the C5B7 table; Tegra.Nvenc.md nvenc_h265_drv_pic_setup_s and the H.265
// controls): the generated H.265 structures against offsets typed from the document; the levels of H.265 Table A.8; the sequence and its parameter
// sets (read by the CPU H.265 decoder); the picture set-up at literal offsets for IDR and P pictures and every refusal; the status; then whole
// streams through host1x (tests/FakeNvTegraHost1x.hpp) encoded by the NVENC stand-in of tests/FakeNvTegraNvenc.hpp (its HEVC part) on Tegra210 and
// Tegra234 and decoded by the CPU H.265 decoder, every decoded picture equal to the engine's reconstruction (I420, NV12 and BGRA input, sizes that
// are not whole coding tree blocks, keyframe intervals 1, 3, 4 and 30); the interface revision probed with HEVC pictures and shared with the H.264
// encoder of the same device; then every failure: a hung engine, an engine error, a status describing too much, a full output buffer (each picture
// coded by the CPU into the same stream, the next engine picture referring to the CPU's reconstruction), memory running out at every allocation,
// the device shut down under an encoder, frames that do not match.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraNvencHevcTest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencTables.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t le32(const uint8_t* s) { return uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24; }
uint32_t le16(const uint8_t* s) { return uint32_t(s[0]) | uint32_t(s[1]) << 8; }

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++gets;
    if (fail) return -5;
    ++users;
    return 0;
  }
  void put() override { --users; }
  std::atomic<int> gets{0}, users{0};
  bool fail = false;
};

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraNvenc model;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraNvencDevice device;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), model(board.host1x, board.arena) {
    started = host1x.start(board.config(false)) == NvTegraHost1x::StartError::None && device.start(config());
  }
  NvTegraNvdecLink::Config config() {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kNvEnc;
    c.client.classes[0] = host1x_class::kNvEnc;
    c.client.engine = &power;
    c.allocator = &board.arena;
    c.job_timeout_us = 50'000;
    return c;
  }
  UniquePointer<IVideoEncoder> encoder(uint32_t width, uint32_t height, PixelFormat input = PixelFormat::I420, uint32_t interval = 4,
                                       uint32_t quality = 75, VideoCodec codec = VideoCodec::Hevc) {
    EncoderConfig ec;
    ec.codec = codec;
    ec.width = width;
    ec.height = height;
    ec.input = input;
    ec.keyframe_interval = interval;
    ec.quality = quality;
    return device.create_encoder(ec);
  }
};

void expect_clean_at(Rig& rig, int line) {
  bool bad = false;
  for (const std::string& v : rig.model.violations) {
    printf("FAILED line %d: NVENC model: %s\n", line, v.c_str());
    bad = true;
  }
  for (const std::string& v : rig.board.host1x.violations()) {
    printf("FAILED line %d: host1x model: %s\n", line, v.c_str());
    bad = true;
  }
  if (bad) ++g_failed;
  rig.model.violations.clear();
  rig.board.host1x.clear_violations();
}
#define expect_clean(rig) expect_clean_at((rig), __LINE__)

NvTegraNvencHevcEncoder& hevc(UniquePointer<IVideoEncoder>& e) { return static_cast<NvTegraNvencHevcEncoder&>(*e); }

// --- test pictures: a gradient with a square moving across it.
struct Picture {
  uint32_t width = 0, height = 0;
  PixelFormat format = PixelFormat::I420;
  std::vector<uint8_t> planes[3];
  uint32_t stride[3] = {};
  VideoFrame frame() const {
    VideoFrame f;
    f.format = VideoFormat{width, height, format};
    for (int i = 0; i < 3; ++i) {
      f.plane[i] = planes[i].empty() ? nullptr : planes[i].data();
      f.stride[i] = stride[i];
    }
    return f;
  }
};

uint8_t sample_y(uint32_t x, uint32_t y, uint32_t t) {
  const bool square = x >= 4 + 3 * t && x < 20 + 3 * t && y >= 6 + t && y < 22 + t;
  return uint8_t(square ? 220 : 40 + (x * 3 + y * 2) % 120);
}

Picture make_picture(uint32_t width, uint32_t height, PixelFormat format, uint32_t t) {
  Picture p;
  p.width = width;
  p.height = height;
  p.format = format;
  const uint32_t cw = width / 2, ch = height / 2;
  if (format == PixelFormat::Bgra8888) {
    p.stride[0] = width * 4 + 8;
    p.planes[0].assign(uint64_t{p.stride[0]} * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const uint8_t v = sample_y(x, y, t);
        uint8_t* px = &p.planes[0][y * p.stride[0] + x * 4];
        px[0] = uint8_t(v / 2 + 30);
        px[1] = v;
        px[2] = uint8_t(255 - v / 2);
        px[3] = 255;
      }
    }
    return p;
  }
  p.stride[0] = width + 16;
  p.planes[0].assign(uint64_t{p.stride[0]} * height, 0);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) p.planes[0][y * p.stride[0] + x] = sample_y(x, y, t);
  }
  if (format == PixelFormat::Nv12) {
    p.stride[1] = width + 32;
    p.planes[1].assign(uint64_t{p.stride[1]} * ch, 0);
    for (uint32_t y = 0; y < ch; ++y) {
      for (uint32_t x = 0; x < cw; ++x) {
        p.planes[1][y * p.stride[1] + 2 * x] = uint8_t(100 + (x + t) % 50);
        p.planes[1][y * p.stride[1] + 2 * x + 1] = uint8_t(150 - (y + t) % 40);
      }
    }
  } else {
    p.stride[1] = p.stride[2] = cw + 4;
    p.planes[1].assign(uint64_t{p.stride[1]} * ch, 0);
    p.planes[2].assign(uint64_t{p.stride[2]} * ch, 0);
    for (uint32_t y = 0; y < ch; ++y) {
      for (uint32_t x = 0; x < cw; ++x) {
        p.planes[1][y * p.stride[1] + x] = uint8_t(100 + (x + t) % 50);
        p.planes[2][y * p.stride[2] + x] = uint8_t(150 - (y + t) % 40);
      }
    }
  }
  return p;
}

std::vector<uint8_t> source_luma(const Picture& p, DmaArena& heap) {
  std::vector<uint8_t> y(uint64_t{p.width} * p.height);
  if (p.format == PixelFormat::Bgra8888) {
    VideoFrameBuffer nv12(heap);
    CHECK(nv12.allocate(VideoFormat{p.width, p.height, PixelFormat::Nv12}) && convert_frame(p.frame(), nv12));
    const ConstByteView plane = nv12.plane(0);
    for (uint64_t i = 0; i < y.size(); ++i) y[i] = plane[i];
    return y;
  }
  for (uint32_t r = 0; r < p.height; ++r) memcpy(&y[r * p.width], &p.planes[0][r * p.stride[0]], p.width);
  return y;
}

double psnr(const std::vector<uint8_t>& a, const uint8_t* b, uint32_t width, uint32_t height, uint32_t stride) {
  double error = 0;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const double d = double(a[y * width + x]) - double(b[y * stride + x]);
      error += d * d;
    }
  }
  error /= double(width) * height;
  return error == 0 ? 99.0 : 10 * log10(255.0 * 255.0 / error);
}

// Encodes `count` pictures and decodes the stream with the CPU H.265 decoder: every decoded picture (in output order, which is coding order) equals
// the engine's reconstruction (cropped) when the engine made it, and is close to the source. `hook(t)` runs before picture t is submitted.
struct StreamResult {
  uint32_t packets = 0, keyframes = 0, decoded = 0, engine = 0, matching = 0;
  double worst_psnr = 99;
};
template <typename Hook>
StreamResult run_stream(Rig& rig, IVideoEncoder& encoder, uint32_t width, uint32_t height, PixelFormat format, uint32_t count, uint32_t interval, int line,
                        Hook hook) {
  StreamResult result;
  DmaArena heap(96ull << 20);
  H265Decoder decoder(heap);
  std::vector<int> recon_of;            // per picture: its index in the model's reconstructions, -1 when the CPU coded it
  std::vector<std::vector<uint8_t>> sources;
  auto take = [&](VideoFrame& out) {
    const uint32_t i = result.decoded++;
    if (out.format.width != width || out.format.height != height || i >= recon_of.size()) {
      printf("FAILED line %d: decoded picture %u is %ux%u\n", line, i, out.format.width, out.format.height);
      ++g_failed;
      return;
    }
    const double q = psnr(sources[i], out.plane[0], width, height, out.stride[0]);
    if (q < result.worst_psnr) result.worst_psnr = q;
    if (recon_of[i] >= 0) {
      ++result.engine;
      const std::vector<uint8_t>& recon = rig.model.recons[size_t(recon_of[i])];
      const uint32_t coded_w = rig.model.hevc_coded_width;
      bool same = true;
      for (uint32_t y = 0; y < height && same; ++y) same = memcmp(&recon[y * coded_w], out.plane[0] + y * out.stride[0], width) == 0;
      result.matching += same;
    }
  };
  for (uint32_t t = 0; t < count; ++t) {
    hook(t);
    const Picture p = make_picture(width, height, format, t);
    VideoFrame f = p.frame();
    f.pts_us = int64_t(t) * 33333;
    const uint64_t before = static_cast<NvTegraNvencHevcEncoder&>(encoder).engine_statistics().pictures;
    if (encoder.submit(f) != SubmitResult::Accepted) {
      printf("FAILED line %d: picture %u not accepted\n", line, t);
      ++g_failed;
      return result;
    }
    // (an engine picture is the model's last reconstruction; the model may also have coded one the unit then refused or timed out)
    const bool engine = static_cast<NvTegraNvencHevcEncoder&>(encoder).engine_statistics().pictures == before + 1;
    recon_of.push_back(engine && !rig.model.recons.empty() ? int(rig.model.recons.size() - 1) : -1);
    sources.push_back(source_luma(p, heap));
    VideoPacket packet;
    if (!encoder.receive(&packet)) {
      printf("FAILED line %d: no packet for picture %u\n", line, t);
      ++g_failed;
      return result;
    }
    ++result.packets;
    result.keyframes += packet.keyframe;
    if (packet.keyframe != (t % interval == 0) || packet.pts_us != f.pts_us) {
      printf("FAILED line %d: picture %u keyframe %d\n", line, t, int(packet.keyframe));
      ++g_failed;
    }
    // Annex B with four-byte start codes; a keyframe starts with the VPS (32), then the SPS (33) and the PPS (34).
    if (packet.data.size() < 6 || le32(packet.data.data()) != 0x01000000u || (packet.keyframe && (packet.data[4] >> 1) != 32)) {
      printf("FAILED line %d: picture %u does not start with a start code (or the VPS)\n", line, t);
      ++g_failed;
    }
    if (!decoder.decode(packet.data, packet.pts_us)) {
      printf("FAILED line %d: picture %u does not decode\n", line, t);
      ++g_failed;
      continue;
    }
    VideoFrame out;
    while (decoder.receive(&out)) take(out);
  }
  decoder.flush();
  VideoFrame out;
  while (decoder.receive(&out)) take(out);
  return result;
}
StreamResult run_stream(Rig& rig, IVideoEncoder& encoder, uint32_t width, uint32_t height, PixelFormat format, uint32_t count, uint32_t interval, int line) {
  return run_stream(rig, encoder, width, height, format, count, interval, line, [](uint32_t) {});
}

// --- the tables

void test_tables() {
  namespace S = nvenc_layout::nvenc_h265_drv_pic_setup_s;
  CHECK(S::kSize == 1024 && S::magic.offset == 0 && S::refpic_cfg.offset == 0x004 && S::input_cfg.offset == 0x024 && S::outputpic_cfg.offset == 0x044);
  CHECK(S::sps_data.offset == 0x064 && S::pps_data.offset == 0x06c && S::rate_control.offset == 0x074 && S::pic_control.offset == 0x0d4);
  CHECK(S::pic_control.bytes == 536 && S::half_scaled_outputpic_cfg.offset == 0x2ec && S::gpTimer_timeout_val.offset == 0x30c);
  namespace C = nvenc_layout::nvenc_h265_pic_control_s;
  CHECK(C::pic_order_cnt_lsb.offset == 0xb2 && C::slice_control_offset.offset == 0xb8 && C::bitstream_start_pos.offset == 0xd0);
  CHECK(C::pic_type.offset == 0xd4 && C::pic_type.width == 2 && C::ceil_log2_pic_size_in_ctbs.offset == 0xd5 && C::ceil_log2_pic_size_in_ctbs.width == 6);
  CHECK(C::nal_unit_type.offset == 0xe9 && C::nal_unit_type.width == 6 && C::nuh_temporal_id_plus1.offset == 0xea && C::nuh_temporal_id_plus1.shift == 4);
  CHECK(C::e4byteStartCode.offset == 0xe8 && C::e4byteStartCode.shift == 7 && C::short_term_rps.offset == 0xec && C::short_term_rps.bytes == 80);
  CHECK(C::ref_pic_list_modification.offset == 0x1b4 && C::poc_entry_l0.offset == 0x1f8 && C::stats_fifo_offset.offset == 0x214);
  namespace R = nvenc_layout::nvenc_h265_strps_s;
  CHECK(R::num_negative_pics.offset == 8 && R::delta_poc_s0_minus1.offset == 0xc && R::delta_poc_s0_minus1_kStride == 2 && R::used_by_curr_pic_s0_flag.offset == 0x2c);
  namespace Q = nvenc_layout::nvenc_h265_sps_data_s;
  CHECK(Q::kSize == 8 && Q::min_cu_size.offset == 0 && Q::min_cu_size.shift == 7 && Q::max_tu_size.offset == 1 && Q::max_tu_size.shift == 5);
  CHECK(Q::num_short_term_ref_pic_sets.offset == 3 && Q::num_short_term_ref_pic_sets.shift == 1 && Q::sps_temporal_mvp_enabled_flag.offset == 5);
  namespace Sl = nvenc_layout::nvenc_h265_slice_control_s;
  CHECK(Sl::kSize == 64 && Sl::num_ctus.width == 19 && Sl::qp_avr.offset == 2 && Sl::qp_avr.shift == 3 && Sl::slice_type.offset == 4 && Sl::slice_type.shift == 1);
  CHECK(Sl::force_intra.offset == 7 && Sl::force_intra.shift == 2 && Sl::num_ref_idx_active_override_flag.offset == 0xc);
  CHECK(nvenc_layout::nvenc_h265_md_control_s::kSize == 128 && nvenc_layout::nvenc_h265_quant_control_s::kSize == 16);
  namespace St = nvenc_layout::nvenc_h265_pic_stat_s;
  CHECK(St::kSize == 128 && St::total_bit_count.offset == 8 && St::last_valid_byte_offset.offset == 0x24 && St::intra_cu32x32_count.offset == 0x28);
  CHECK(St::inter_cu8x8_count.offset == 0x3c && St::avgQP.offset == 0x16);
  CHECK(kNvencHevcSetupBytes == 1424 && kNvencHevcMeControlOffset == 1088 && kNvencHevcMdControlOffset == 1280 && kNvencHevcQuantControlOffset == 1408);
  CHECK(nvenc_h265_control_params() == 7 && nvenc_field::kSetApplicationIdIdNvencH265 == 3);
}

// --- levels and the sequence

void test_levels() {
  CHECK(nvenc_h265_level(64, 48, 30, 1) == 30);
  CHECK(nvenc_h265_level(176, 144, 15, 1) == 30);       // 380160 samples a second
  CHECK(nvenc_h265_level(176, 144, 30, 1) == 60);
  CHECK(nvenc_h265_level(720, 576, 25, 1) == 90);
  CHECK(nvenc_h265_level(1280, 720, 30, 1) == 93);
  CHECK(nvenc_h265_level(1920, 1080, 30, 1) == 120);
  CHECK(nvenc_h265_level(1920, 1080, 60, 1) == 123);
  CHECK(nvenc_h265_level(3840, 2160, 30, 1) == 150);
  CHECK(nvenc_h265_level(3840, 2160, 60, 1) == 153);
  CHECK(nvenc_h265_level(4096, 4096, 30, 1) == 180);    // beyond 5.x's picture size
  CHECK(nvenc_h265_level(16, 4096, 30, 1) == 120);      // a side longer than sqrt(8 x MaxLumaPs) needs a larger level
  CHECK(nvenc_h265_level(0, 16, 30, 1) == 0 && nvenc_h265_level(16, 16, 0, 1) == 0 && nvenc_h265_level(16, 16, 30, 0) == 0);
  CHECK(nvenc_h265_level(8192, 8192, 30, 1) == 0 && nvenc_h265_level(4096, 4096, 1000, 1) == 0);
  CHECK(nvenc_h265_ceil_log2(1) == 0 && nvenc_h265_ceil_log2(2) == 1 && nvenc_h265_ceil_log2(3) == 2 && nvenc_h265_ceil_log2(4) == 2);
  CHECK(nvenc_h265_ceil_log2(5) == 3 && nvenc_h265_ceil_log2(128) == 7 && nvenc_h265_ceil_log2(129) == 8 && nvenc_h265_ceil_log2(0) == 0);

  Optional<NvTegraNvencHevcSequence> q = nvenc_h265_sequence(70, 38, 30, 1);
  CHECK(q && q->coded_width == 72 && q->coded_height == 40 && q->ctb_width == 3 && q->ctb_height == 2 && q->ctbs() == 6 && q->level_idc == 30);
  q = nvenc_h265_sequence(2, 2, 30, 1);
  CHECK(q && q->coded_width == 16 && q->coded_height == 16 && q->ctbs() == 1);
  q = nvenc_h265_sequence(4096, 2160, 30000, 1001);
  CHECK(q && q->coded_width == 4096 && q->coded_height == 2160 && q->ctb_width == 128 && q->ctb_height == 68 && q->level_idc == 150);
  CHECK(!nvenc_h265_sequence(71, 38, 30, 1) && !nvenc_h265_sequence(70, 37, 30, 1) && !nvenc_h265_sequence(0, 38, 30, 1));
  CHECK(!nvenc_h265_sequence(4098, 32, 30, 1) && !nvenc_h265_sequence(32, 4098, 30, 1) && !nvenc_h265_sequence(32, 32, 0, 1));
  CHECK(!nvenc_h265_sequence(32, 32, 30, 0) && !nvenc_h265_sequence(32, 32, 0x80000000u, 1) && !nvenc_h265_sequence(4096, 4096, 1000, 1));

  // The encoder's sequence and the parameter sets: three NAL units the CPU decoder takes, with the visible size.
  q = nvenc_h265_sequence(70, 38, 30, 1);
  const H265EncSequence s = nvenc_h265_encoder_sequence(*q);
  CHECK(H265PictureEncoder::sequence_valid(s) && s.width == 72 && s.height == 40 && s.log2_ctb == 5 && s.log2_min_cb == 3 && s.log2_min_tb == 2);
  CHECK(s.log2_max_tb == 5 && s.max_th_depth_inter == 1 && s.max_th_depth_intra == 1 && s.log2_max_poc_lsb == 8 && !s.amp && !s.sao && !s.long_term_refs);
  DmaArena heap(16ull << 20);
  ByteBuffer ps(heap);
  CHECK(nvenc_h265_headers(*q, &ps));
  const ConstByteView v = ps.view();
  std::vector<uint32_t> types;
  for (uint64_t i = 0; i + 4 < v.size(); ++i) {
    if (v[i] == 0 && v[i + 1] == 0 && v[i + 2] == 0 && v[i + 3] == 1) types.push_back(v[i + 4] >> 1);
  }
  CHECK(types.size() == 3 && types[0] == 32 && types[1] == 33 && types[2] == 34);
  // (The decoder reads them in every stream below, which decodes to the visible size.)
  NvTegraNvencHevcSequence none = *q;
  none.level_idc = 0;
  ByteBuffer refused(heap);
  CHECK(!nvenc_h265_headers(none, &refused) && !nvenc_h265_headers(*q, nullptr));
}

// --- the picture setup at literal offsets

NvTegraNvencHevcPicture picture(NvTegraNvencPictureType type, uint32_t poc) {
  NvTegraNvencHevcPicture p;
  p.magic = 0xC1B70006;
  p.sequence = *nvenc_h265_sequence(70, 38, 30, 1);
  p.surface = *nvdec_surface(p.sequence.ctb_width * 2, p.sequence.ctb_height * 2);
  p.type = type;
  p.poc = poc;
  p.qp_i = 20;
  p.qp_p = 22;
  p.gop_length = 30;
  p.bitstream_bytes = 0x4000;
  p.bitstream_start = 0x60;
  p.history_bytes = 0x1800;
  return p;
}

void test_setup() {
  std::vector<uint8_t> s(kNvencHevcSetupBytes + 16, 0xcc);
  const uint8_t* d = s.data();
  // A P picture.
  CHECK(nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::P, 5), ByteView(s.data(), s.size())));
  CHECK(le32(d) == 0xC1B70006);
  for (uint32_t at : {0x004u, 0x024u, 0x044u}) {
    CHECK(le16(d + at) == 71 && le16(d + at + 2) == 39 && le16(d + at + 4) == 256 && le16(d + at + 6) == 256 && le16(d + at + 8) == 0);
    CHECK(le32(d + at + 0xc) == 0 && le32(d + at + 0x1c) == 0);
  }
  CHECK(le32(d + 0x064) == 0x56421 && le32(d + 0x068) == 0);          // 4:2:0, POC LSB 8 bits, CU 8..32, TU 4..32, depths 1, nothing else
  CHECK(le32(d + 0x06c) == 0x01C00000 && le32(d + 0x070) == 0);       // loop filter across slices, CU QP deltas, lists modification
  CHECK(d[0x075] == 22 && d[0x076] == 22 && d[0x077] == 20 && d[0x078] == 0 && d[0x07b] == 51 && d[0x07d] == 51);
  CHECK(le32(d + 0x08c) == 30 && le32(d + 0x0a4) == 30 && d[0x0c7] == 51);
  CHECK(d[0x0d4] == 0 && d[0x0d5] == 0xff && d[0x0db] == 0xff && d[0x0dc] == 0xff && d[0x0e3] == 0xff && d[0x0e4] == 1 && d[0x0e5] == 0);
  CHECK(le16(d + 0x184) == 2 && le16(d + 0x186) == 5 && le32(d + 0x188) == 0);                   // pic_output_flag; POC LSB; one control each
  CHECK(le32(d + 0x18c) == 1024 && le32(d + 0x190) == 1088 && le32(d + 0x194) == 1280 && le32(d + 0x198) == 1408);
  CHECK(le32(d + 0x19c) == 0x1800 && le32(d + 0x1a0) == 0x4000 && le32(d + 0x1a4) == 0x60);
  CHECK(le32(d + 0x1a8) == 0x304);          // P, ref_pic_flag, ceil(log2(6 CTBs)) = 3
  CHECK(le32(d + 0x1bc) == 0x100180);       // explicit set, four-byte start codes, TRAIL_R, layer 0, temporal id 0
  CHECK(d[0x1c0] == 0 && le16(d + 0x1c8) == 1 && le16(d + 0x1ca) == 0 && le16(d + 0x1cc) == 0 && le16(d + 0x1ec) == 1);
  CHECK(le32(d + 0x288) == 1 && le32(d + 0x2c8) == 0 && d[0x2cc] == 4 && le32(d + 0x30c) == 0);
  CHECK(le32(d + 1024) == (6u | 22u << 19) && le32(d + 1028) == (2u | 1u << 9 | 51u << 18) && le32(d + 1032) == 0 && le32(d + 1036) == 1);
  for (uint32_t i = 1088; i < 1280; ++i) CHECK(d[i] == 0);
  CHECK(le32(d + 1284) == 0xFFFFFFFFu && le32(d + 1300) == 0 && le32(d + 1304) == 0x3FFFFFFFu);
  CHECK(d[1308] == 7 && d[1309] == 7 && d[1310] == 0 && d[1311] == 0x0f && d[1312] == 0x1f && d[1313] == 0x78 && d[1314] == 1);
  for (uint32_t i = 1408; i < kNvencHevcSetupBytes; ++i) CHECK(d[i] == 0);
  CHECK(d[kNvencHevcSetupBytes] == 0xcc);   // nothing behind the set-up

  // An IDR picture.
  CHECK(nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::Idr, 0), ByteView(s.data(), s.size())));
  CHECK(d[0x0d4] == 0xff && d[0x0e4] == 0 && le16(d + 0x186) == 0 && le32(d + 0x1a8) == 0x307 && le32(d + 0x1bc) == 0x101380);
  CHECK(le16(d + 0x1c8) == 0 && le16(d + 0x1ec) == 0 && le32(d + 0x288) == 0 && d[0x2cc] == 0);
  CHECK(le32(d + 1024) == (6u | 20u << 19) && le32(d + 1028) == (4u | 1u << 9 | 51u << 18 | 1u << 26) && le32(d + 1036) == 0 && d[1314] == 0);

  // Refusals.
  NvTegraNvencHevcPicture p = picture(NvTegraNvencPictureType::P, 5);
  CHECK(!nvenc_h265_picture_setup(p, ByteView(s.data(), kNvencHevcSetupBytes - 1)));
  CHECK(!nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::I, 0), ByteView(s.data(), s.size())));
  CHECK(!nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::B, 3), ByteView(s.data(), s.size())));
  CHECK(!nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::Idr, 1), ByteView(s.data(), s.size())));
  CHECK(!nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::P, 0), ByteView(s.data(), s.size())));
  p.qp_p = 52;
  CHECK(!nvenc_h265_picture_setup(p, ByteView(s.data(), s.size())));
  p = picture(NvTegraNvencPictureType::P, 5);
  p.surface = *nvdec_surface(1, 1);
  CHECK(!nvenc_h265_picture_setup(p, ByteView(s.data(), s.size())));
  p = picture(NvTegraNvencPictureType::P, 5);
  p.sequence.level_idc = 0;
  CHECK(!nvenc_h265_picture_setup(p, ByteView(s.data(), s.size())));
  p = picture(NvTegraNvencPictureType::P, 5);
  p.sequence.coded_width = 8;
  CHECK(!nvenc_h265_picture_setup(p, ByteView(s.data(), s.size())));
  // A POC beyond the LSB: only its low 8 bits go in.
  CHECK(nvenc_h265_picture_setup(picture(NvTegraNvencPictureType::P, 0x1234), ByteView(s.data(), s.size())) && le16(d + 0x186) == 0x34 && d[0x2cc] == 0x33);
}

void test_status() {
  std::vector<uint8_t> st(128, 0);
  auto put = [&](uint32_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) st[at + i] = uint8_t(v >> (8 * i));
  };
  put(0x00, 7);
  put(0x04, 0);
  put(0x08, 800);
  st[0x10] = 3;
  st[0x12] = 1;
  st[0x16] = 21;
  put(0x18, 999);
  put(0x20, 0x60);
  put(0x24, 0x60 + 99);
  put(0x28, 1);
  put(0x2c, 2);
  put(0x30, 3);
  put(0x34, 4);
  put(0x38, 5);
  put(0x3c, 6);
  Optional<NvTegraNvencStatus> s = nvenc_h265_read_status(ConstByteView(st.data(), st.size()));
  CHECK(s && s->picture_index == 7 && s->clean() && s->total_bit_count == 800 && s->pic_type == 3 && s->num_slices == 1 && s->avg_qp == 21);
  CHECK(s && s->cycle_count == 999 && s->bitstream_start_pos == 0x60 && s->last_valid_byte_offset == 0x60 + 99 && s->intra_mb_count == 9 && s->inter_mb_count == 12);
  CHECK(!nvenc_h265_read_status(ConstByteView(st.data(), 127)));
  put(0x04, 2u << 2);
  s = nvenc_h265_read_status(ConstByteView(st.data(), st.size()));
  CHECK(s && !s->clean() && s->magic_mismatch());
  put(0x04, 1);
  s = nvenc_h265_read_status(ConstByteView(st.data(), st.size()));
  CHECK(s && !s->clean() && !s->magic_mismatch());
  put(0x28, 0xFFFFFFFFu);
  put(0x30, 0xFFFFFFFFu);
  s = nvenc_h265_read_status(ConstByteView(st.data(), st.size()));
  CHECK(s && s->intra_mb_count == 0xFFFFFFFFu);   // (saturated)
}

// --- streams

void test_streams(NvTegraSoc soc) {
  struct Case {
    uint32_t width, height;
    PixelFormat format;
    uint32_t interval, count;
  };
  const Case cases[] = {
      {64, 48, PixelFormat::I420, 4, 9},
      {70, 38, PixelFormat::Nv12, 1, 3},         // cropped on both sides; every picture IDR
      {96, 64, PixelFormat::Bgra8888, 3, 5},
      {176, 144, PixelFormat::I420, 30, 4},
      {10, 6, PixelFormat::Nv12, 2, 3},          // smaller than the smallest coded picture (16x16)
  };
  Rig rig(soc);
  CHECK(rig.started && rig.device.can_encode(VideoCodec::Hevc));
  for (const Case& k : cases) {
    UniquePointer<IVideoEncoder> encoder = rig.encoder(k.width, k.height, k.format, k.interval);
    CHECK(encoder.get() != nullptr);
    if (!encoder) {
      printf("  %s\n", rig.device.last_error());
      continue;
    }
    NvTegraNvencHevcEncoder& e = hevc(encoder);
    CHECK(encoder->codec() == VideoCodec::Hevc && e.magic() == 0xC1B70006 && e.qp_i() == 20 && e.qp_p() == 22 && rig.power.users == 1);
    const StreamResult r = run_stream(rig, *encoder, k.width, k.height, k.format, k.count, k.interval, __LINE__);
    CHECK(r.packets == k.count && r.keyframes == (k.count + k.interval - 1) / k.interval);
    CHECK(r.decoded == k.count && r.engine == k.count && r.matching == k.count && r.worst_psnr > 32);
    if (r.matching != k.count || r.worst_psnr <= 32) printf("  %ux%u: %u of %u match, %.1f dB\n", k.width, k.height, r.matching, k.count, r.worst_psnr);
    CHECK(e.engine_statistics().pictures == k.count && e.engine_statistics().cpu_pictures == 0 && e.last_status().clean());
    CHECK(encoder->statistics().frames == k.count && encoder->statistics().packets == k.count && encoder->statistics().errors == 0);
    expect_clean(rig);
  }
  // The probe ran once, for the first encoder, with HEVC pictures through every magic before NVENC 6.0; an H.264 encoder of the same device
  // uses what it learnt.
  CHECK(rig.device.revision()->known() && !strcmp(rig.device.revision()->name(), "NVENC 6.0") && rig.model.mismatches == 9);
  UniquePointer<IVideoEncoder> avc = rig.encoder(32, 32, PixelFormat::I420, 4, 75, VideoCodec::H264);
  CHECK(avc && avc->codec() == VideoCodec::H264 && static_cast<NvTegraNvencH264Encoder&>(*avc).engine_statistics().probes == 0 && rig.model.mismatches == 9);
  if (avc) {
    const Picture p = make_picture(32, 32, PixelFormat::I420, 0);
    VideoPacket packet;
    CHECK(avc->submit(p.frame()) == SubmitResult::Accepted && avc->receive(&packet) && (packet.data[4] & 0x1f) == 7);
  }
  avc.reset();
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
  // Quality: a low quality gives a high QP and a smaller stream.
  UniquePointer<IVideoEncoder> low = rig.encoder(64, 48, PixelFormat::I420, 4, 1);
  UniquePointer<IVideoEncoder> high = rig.encoder(64, 48, PixelFormat::I420, 4, 100);
  CHECK(low && hevc(low).qp_i() == 51 && hevc(low).qp_p() == 51 && high && hevc(high).qp_i() == 10 && hevc(high).qp_p() == 12);
  if (low && high) {
    const Picture p = make_picture(64, 48, PixelFormat::I420, 0);
    VideoPacket a, b;
    CHECK(low->submit(p.frame()) == SubmitResult::Accepted && low->receive(&a));
    const uint64_t small = a.data.size();
    CHECK(high->submit(p.frame()) == SubmitResult::Accepted && high->receive(&b) && b.data.size() > small);
  }
  expect_clean(rig);
}

void test_revision() {
  {
    // The first encoder of a device is an HEVC one; the firmware takes only the oldest value.
    Rig rig(NvTegraSoc::Tegra234);
    rig.model.magic = 0x90B70006;
    UniquePointer<IVideoEncoder> e = rig.encoder(32, 32);
    CHECK(e && hevc(e).magic() == 0x90B70006 && hevc(e).engine_statistics().probes == 14 && !strcmp(rig.device.revision()->name(), "older MSENC"));
    UniquePointer<IVideoEncoder> second = rig.encoder(32, 32);
    CHECK(second && hevc(second).engine_statistics().probes == 0);
    expect_clean(rig);
  }
  {
    // Every value refused: no encoder of either codec.
    Rig rig(NvTegraSoc::Tegra210);
    rig.model.magic = 0x12345678;
    CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "the firmware refuses every interface revision"));
    CHECK(rig.device.revision()->refused_all() && rig.model.executes == 14 && rig.power.users == 0 && rig.device.sessions() == 0);
    CHECK(!rig.encoder(32, 32, PixelFormat::I420, 4, 75, VideoCodec::H264) && rig.model.executes == 14);
    expect_clean(rig);
  }
  {
    // A probe that cannot run: asked again by the next encoder.
    Rig rig(NvTegraSoc::Tegra210);
    rig.board.host1x.hang(FakeNvTegraNvenc::kClass);
    CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "the interface revision could not be asked"));
    CHECK(!rig.device.revision()->known() && !rig.device.revision()->refused_all() && rig.power.users == 0);
    rig.board.host1x.hang(FakeNvTegraNvenc::kClass, false);
    rig.board.host1x.clear_violations();
    UniquePointer<IVideoEncoder> e = rig.encoder(32, 32);
    CHECK(e && rig.device.revision()->known());
    rig.model.violations.clear();
  }
}

void test_refusals() {
  Rig rig(NvTegraSoc::Tegra210);
  struct Bad {
    uint32_t width, height;
    PixelFormat format;
    uint32_t fps;
  };
  const Bad bad[] = {
      {33, 32, PixelFormat::I420, 30}, {32, 31, PixelFormat::I420, 30},    {0, 32, PixelFormat::I420, 30},
      {4098, 32, PixelFormat::I420, 30}, {32, 32, PixelFormat::P010, 30}, {32, 32, PixelFormat::I420, 0},
      {4096, 4096, PixelFormat::I420, 1000},
  };
  for (const Bad& b : bad) {
    EncoderConfig ec;
    ec.codec = VideoCodec::Hevc;
    ec.width = b.width;
    ec.height = b.height;
    ec.input = b.format;
    ec.fps_numerator = b.fps;
    CHECK(!rig.device.create_encoder(ec) && !strcmp(rig.device.last_error(), "configuration not offered"));
  }
  CHECK(rig.model.executes == 0 && rig.power.users == 0);
  UniquePointer<IVideoEncoder> e = rig.encoder(32, 32);
  CHECK(e.get() != nullptr);
  if (!e) return;
  const Picture wrong_size = make_picture(48, 32, PixelFormat::I420, 0), wrong_format = make_picture(32, 32, PixelFormat::Nv12, 0);
  CHECK(e->submit(wrong_size.frame()) == SubmitResult::Invalid && e->submit(wrong_format.frame()) == SubmitResult::Invalid);
  Picture missing = make_picture(32, 32, PixelFormat::I420, 0);
  missing.planes[2].clear();
  CHECK(e->submit(missing.frame()) == SubmitResult::Invalid && e->statistics().errors == 3);
  const Picture p = make_picture(32, 32, PixelFormat::I420, 0);
  VideoPacket packet;
  CHECK(!e->receive(&packet) && !e->receive(nullptr));
  CHECK(e->submit(p.frame()) == SubmitResult::Accepted && e->submit(p.frame()) == SubmitResult::Full);
  CHECK(e->receive(&packet) && packet.keyframe && !e->receive(&packet));
  // An encoder that was never prepared refuses.
  EncoderConfig ec;
  ec.codec = VideoCodec::Hevc;
  ec.width = ec.height = 32;
  NvTegraNvencHevcEncoder unprepared(rig.board.arena, SharedPointer<NvTegraNvdecLink>(), SharedPointer<NvTegraNvencRevision>(), ec);
  CHECK(unprepared.submit(p.frame()) == SubmitResult::Invalid && !unprepared.prepare() && unprepared.error() == NvTegraNvencHevcEncoder::Error::Config);
  expect_clean(rig);
}

void test_out_of_memory() {
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 60 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoEncoder> e = rig.encoder(64, 48);
    rig.board.arena.clear_failures();
    if (!e) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == before);
    opened = e.get() != nullptr;
  }
  CHECK(opened);
  UniquePointer<IVideoEncoder> encoder = rig.encoder(64, 48, PixelFormat::Bgra8888, 3);
  CHECK(encoder.get() != nullptr);
  if (!encoder) return;
  NvTegraNvencHevcEncoder& e = hevc(encoder);
  // Every allocation failing during a picture: it is encoded (on the engine or the CPU) or refused, and the stream goes on decodable.
  DmaArena heap(64ull << 20);
  H265Decoder decoder(heap);
  uint32_t t = 0, accepted = 0, refused = 0;
  for (uint32_t n = 0; n < 16; ++n, ++t) {
    const Picture p = make_picture(64, 48, PixelFormat::Bgra8888, t);
    rig.board.arena.fail_after(n);
    const SubmitResult r = encoder->submit(p.frame());
    rig.board.arena.clear_failures();
    VideoPacket packet;
    if (r == SubmitResult::Accepted) {
      ++accepted;
      CHECK(encoder->receive(&packet) && decoder.decode(packet.data, 0));
    } else {
      ++refused;
      CHECK(r == SubmitResult::Invalid);
    }
  }
  CHECK(accepted >= 1 && refused >= 1 && encoder->statistics().errors == refused);
  const Picture p = make_picture(64, 48, PixelFormat::Bgra8888, t);
  VideoPacket packet;
  const uint64_t pictures = e.engine_statistics().pictures;
  CHECK(encoder->submit(p.frame()) == SubmitResult::Accepted && encoder->receive(&packet) && decoder.decode(packet.data, 0));
  CHECK(e.engine_statistics().pictures == pictures + 1);
  encoder.reset();
  CHECK(rig.board.arena.live_device_allocations() == before && rig.power.users == 0);
  rig.model.violations.clear();
}

void test_engine_failures() {
  {
    // A hung engine: the job times out, the CPU encodes the picture into the same stream; the engine's next P picture refers to the CPU's
    // reconstruction and still decodes to exactly what the engine made.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(64, 48, PixelFormat::I420, 4);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    NvTegraNvencHevcEncoder& e = hevc(encoder);
    const StreamResult r = run_stream(rig, *encoder, 64, 48, PixelFormat::I420, 8, 4, __LINE__, [&rig](uint32_t t) {
      rig.board.host1x.hang(FakeNvTegraNvenc::kClass, t == 1 || t == 4);
    });
    rig.board.host1x.hang(FakeNvTegraNvenc::kClass, false);
    CHECK(r.decoded == 8 && r.engine == 6 && r.matching == 6 && r.worst_psnr > 32);
    CHECK(e.engine_statistics().failed == 2 && e.engine_statistics().cpu_pictures == 2 && e.engine_statistics().pictures == 6);
    rig.model.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    // An engine error, a status that describes one byte too many, a full output buffer: each picture encoded on the CPU, counted.
    Rig rig(NvTegraSoc::Tegra234);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(64, 48, PixelFormat::Nv12, 30);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    NvTegraNvencHevcEncoder& e = hevc(encoder);
    uint32_t error_seen = 0, insufficient_seen = 0;
    const StreamResult r = run_stream(rig, *encoder, 64, 48, PixelFormat::Nv12, 7, 30, __LINE__, [&](uint32_t t) {
      if (t == 2) error_seen = e.last_status().ucode_error_status;
      if (t == 4) insufficient_seen = e.last_status().ucode_error_status;
      rig.model.error_code = t == 1 ? 7 : 0;   // E_MDP_ERROR
      rig.model.bad_count = t == 2;
      rig.model.buffer_limit = t == 3 ? 10 : 0;
    });
    rig.model.error_code = 0;
    rig.model.bad_count = false;
    rig.model.buffer_limit = 0;
    CHECK(error_seen == 7 && insufficient_seen == nvenc_error::kEInsufficientWrdmaBuf);
    CHECK(r.decoded == 7 && r.engine == 4 && r.matching == 4 && r.worst_psnr > 32);
    CHECK(e.engine_statistics().refused == 3 && e.engine_statistics().cpu_pictures == 3 && e.engine_statistics().pictures == 4);
    CHECK(encoder->statistics().errors == 0);
    expect_clean(rig);
  }
  {
    // The engine fails the IDR picture: the CPU writes the parameter sets in front of its own slices.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(96, 64, PixelFormat::I420, 2);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    const StreamResult r = run_stream(rig, *encoder, 96, 64, PixelFormat::I420, 4, 2, __LINE__, [&rig](uint32_t t) { rig.model.error_code = t == 0 || t == 2 ? 7 : 0; });
    rig.model.error_code = 0;
    CHECK(r.decoded == 4 && r.keyframes == 2 && r.engine == 2 && r.matching == 2 && r.worst_psnr > 32);
    expect_clean(rig);
  }
  {
    // The engine shut down under an encoder: it refuses, its hardware is back; the device starts again.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(32, 32);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    const Picture p = make_picture(32, 32, PixelFormat::I420, 0);
    VideoPacket packet;
    CHECK(encoder->submit(p.frame()) == SubmitResult::Accepted && encoder->receive(&packet));
    rig.device.shutdown();
    CHECK(!rig.device.running() && rig.power.users == 0 && !rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "not running"));
    CHECK(encoder->submit(p.frame()) == SubmitResult::Invalid);
    encoder.reset();
    CHECK(rig.device.start(rig.config()) && rig.encoder(32, 32).get() != nullptr);
    expect_clean(rig);
  }
  {
    // Engine power and the session limit, shared with the H.264 encoders.
    Rig rig(NvTegraSoc::Tegra234);
    rig.power.fail = true;
    CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0 && rig.device.sessions() == 0);
    rig.power.fail = false;
    std::vector<UniquePointer<IVideoEncoder>> encoders;
    for (int i = 0; i < 8; ++i) {
      encoders.push_back(rig.encoder(32, 32, PixelFormat::I420, 4, 75, i % 2 ? VideoCodec::H264 : VideoCodec::Hevc));
      CHECK(encoders.back().get() != nullptr);
    }
    CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "too many sessions"));
    encoders.pop_back();
    CHECK(rig.encoder(32, 32).get() != nullptr);
    expect_clean(rig);
  }
}

}  // namespace

int main() {
  test_tables();
  test_levels();
  test_setup();
  test_status();
  test_streams(NvTegraSoc::Tegra210);
  test_streams(NvTegraSoc::Tegra234);
  test_revision();
  test_refusals();
  test_out_of_memory();
  test_engine_failures();
  if (g_failed) {
    printf("NvTegraNvencHevcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraNvencHevcTest: all passed\n");
  return 0;
}
