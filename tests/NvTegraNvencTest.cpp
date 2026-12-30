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

// Host test of H.264 encoding on NVENC (Tegra.VideoEngines.md 2.1, the C5B7 table; Tegra.Nvenc.md): the generated tables against values typed
// from the documents; the levels of Table A-1; the parameter sets read back bit by bit and every output size too small; the picture set-up at
// literal offsets for IDR and P pictures; the status and every way it can fail to describe the output; then whole streams through host1x
// (tests/FakeNvTegraHost1x.hpp) encoded by the NVENC stand-in of tests/FakeNvTegraNvenc.hpp on Tegra210 and Tegra234 and decoded by the CPU
// H.264 decoder, every decoded picture equal to the engine's reconstruction (I420, NV12 and BGRA input, sizes that are not whole macroblocks,
// keyframe intervals 1, 4 and 30). The interface revision: settled on the first encoder by probing the magic values in turn, kept for every
// later one, every value refused, a probe that cannot run asked again, a firmware that checks nothing, several threads creating encoders at
// once. Then every failure: engine power, no channel, too many sessions, memory running out at every allocation, a hung engine, an engine error,
// a status that does not describe the output, a full output buffer, the engine shut down under an encoder, frames that do not match.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraNvencTest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencTables.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t le32(const uint8_t* s) { return uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24; }
uint32_t le16(const uint8_t* s) { return uint32_t(s[0]) | uint32_t(s[1]) << 8; }
uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((hi - lo == 31) ? ~0u : ((1u << (hi - lo + 1)) - 1)); }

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
  UniquePointer<IVideoEncoder> encoder(uint32_t width, uint32_t height, PixelFormat input = PixelFormat::I420, uint32_t interval = 4, uint32_t quality = 75) {
    EncoderConfig ec;
    ec.codec = VideoCodec::H264;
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
    p.stride[0] = width * 4 + 8;   // (a padded stride)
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

// The luma of a picture as the encoder sees it (a converted BGRA picture: through ColorConvert).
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

// Encodes `count` pictures and decodes the stream as it comes: each decoded picture equals the engine's reconstruction (cropped) when the engine
// made it, and is close to the source.
struct StreamResult {
  uint32_t packets = 0, keyframes = 0, decoded = 0, matching = 0;
  double worst_psnr = 99;
};
StreamResult run_stream(Rig& rig, IVideoEncoder& encoder, uint32_t width, uint32_t height, PixelFormat format, uint32_t count, uint32_t interval,
                        int line, bool engine_recon = true) {
  StreamResult result;
  DmaArena heap(64ull << 20);
  H264Decoder decoder(heap);
  for (uint32_t t = 0; t < count; ++t) {
    const Picture p = make_picture(width, height, format, t);
    VideoFrame f = p.frame();
    f.pts_us = int64_t(t) * 33333;
    const uint32_t encoded_before = rig.model.encoded;
    if (encoder.submit(f) != SubmitResult::Accepted) {
      printf("FAILED line %d: picture %u not accepted\n", line, t);
      ++g_failed;
      return result;
    }
    VideoPacket packet;
    if (!encoder.receive(&packet)) {
      printf("FAILED line %d: no packet for picture %u\n", line, t);
      ++g_failed;
      return result;
    }
    ++result.packets;
    result.keyframes += packet.keyframe;
    if (packet.keyframe != (t % interval == 0) || packet.pts_us != f.pts_us) {
      printf("FAILED line %d: picture %u keyframe %d pts %lld\n", line, t, int(packet.keyframe), (long long)packet.pts_us);
      ++g_failed;
    }
    // Annex B with four-byte start codes; a keyframe starts with the SPS (7) and the PPS (8).
    if (packet.data.size() < 5 || packet.data[0] != 0 || packet.data[1] != 0 || packet.data[2] != 0 || packet.data[3] != 1 ||
        (packet.keyframe && (packet.data[4] & 0x1f) != 7)) {
      printf("FAILED line %d: picture %u does not start with a start code (or the SPS)\n", line, t);
      ++g_failed;
    }
    if (!decoder.decode(packet.data, packet.pts_us)) {
      printf("FAILED line %d: picture %u does not decode\n", line, t);
      ++g_failed;
      continue;
    }
    VideoFrame out;
    if (!decoder.receive(&out)) continue;   // (held back; compared below as it comes)
    ++result.decoded;
    if (out.format.width != width || out.format.height != height) {
      printf("FAILED line %d: decoded %ux%u\n", line, out.format.width, out.format.height);
      ++g_failed;
      continue;
    }
    const std::vector<uint8_t> source = source_luma(p, heap);
    const double q = psnr(source, out.plane[0], width, height, out.stride[0]);
    if (q < result.worst_psnr) result.worst_psnr = q;
    if (engine_recon && rig.model.encoded == encoded_before + 1) {
      const uint32_t coded_w = (width + 15) / 16 * 16;
      bool same = true;
      for (uint32_t y = 0; y < height && same; ++y) same = memcmp(&rig.model.last_recon_y[y * coded_w], out.plane[0] + y * out.stride[0], width) == 0;
      result.matching += same;
    }
  }
  return result;
}

// --- the tables

void test_tables() {
  namespace Mt = nvenc_method;
  CHECK(Mt::kClass == 0xC5B7 && Mt::kSetApplicationId == 0x200 && Mt::kExecute == 0x300 && Mt::kSetControlParams == 0x700);
  CHECK(Mt::kSetInRefPic0Luma == 0x400 && Mt::kSetInRefPic15Luma == 0x43c && Mt::kSetInRefPic0Chroma == 0x440 && Mt::kSetInRefPic15Chroma == 0x47c);
  CHECK(Mt::kSetPictureIndex == 0x704 && Mt::kSetInRcdata == 0x70c && Mt::kSetInDrvPicSetup == 0x710 && Mt::kSetOutEncStatus == 0x718);
  CHECK(Mt::kSetOutBitstream == 0x71c && Mt::kSetIohistory == 0x720 && Mt::kSetIoRcProcess == 0x724 && Mt::kSetOutRefPicLuma == 0x730);
  CHECK(Mt::kSetInCurPic == 0x734 && Mt::kSetInCurPicChromaU == 0x740 && Mt::kSetInCurPicChromaV == 0x744 && Mt::kSetOutRefPicChroma == 0x74c);
  CHECK(Mt::kSetInMvHintsTaskStatus == 0x764 && Mt::kSetInVp9MocompPicChroma == 0x548);
  namespace Fd = nvenc_field;
  CHECK(Fd::kSetApplicationIdIdNvencH264 == 1 && Fd::kSetApplicationIdIdNvencH265 == 3 && Fd::kSetApplicationIdIdNvencOfs == 6);
  CHECK(Fd::kSetControlParamsCodecTypeH264 == 3 && Fd::kSetControlParamsGptimerOnShift == 12 && Fd::kSetControlParamsRcmodeShift == 24);
  CHECK(Fd::kSetControlParamsSubframeModeShift == 17 && Fd::kSetControlParamsSubframeModeWidth == 2 && Fd::kExecuteAwakenShift == 8);
  CHECK(kNvencClassErrorCount == 22 && kNvencDriverErrorCount == 30 && kNvencMagicCount == 14);
  CHECK(kNvencMagics[0].value == 0xC9B70006 && !strcmp(kNvencMagics[0].name, "NVENC 8.2") && kNvencMagics[9].value == 0xC1B70006);
  CHECK(!strcmp(kNvencMagics[9].name, "NVENC 6.0") && kNvencMagics[13].value == 0x90B70006 && kNvencMagics[10].value == 0xD0B70006);
  CHECK(nvenc_error::kEMagicNumberMismatch == 2 && nvenc_error::kEInsufficientWrdmaBuf == 6 && nvenc_error::kTotalErrCodes == 29);
  CHECK(!strcmp(nvenc_error_name(2), "E_MAGIC_NUMBER_MISMATCH") && !strcmp(nvenc_error_name(0x30000004), "ENC_ERROR_H264_BAD_MAGIC"));
  CHECK(!strcmp(nvenc_error_name(28), "E_RECON_OVERFLOW") && nvenc_error_name(0x12345) == nullptr);

  namespace S = nvenc_layout::nvenc_h264_drv_pic_setup_s;
  CHECK(S::kSize == 512 && S::magic.offset == 0 && S::refpic_cfg.offset == 0x004 && S::input_cfg.offset == 0x024 && S::outputpic_cfg.offset == 0x044);
  CHECK(S::sps_data.offset == 0x064 && S::pps_data.offset == 0x068 && S::rate_control.offset == 0x070 && S::pic_control.offset == 0x0c8);
  CHECK(S::half_scaled_outputpic_cfg.offset == 0x1dc && S::gpTimer_timeout_val.offset == 0x1fc && S::pic_control.bytes == 276);
  namespace C = nvenc_layout::nvenc_h264_pic_control_s;
  CHECK(C::frame_num.offset == 0xb4 && C::idr_pic_id.offset == 0xb8 && C::slice_control_offset.offset == 0xc4 && C::bitstream_start_pos.offset == 0xdc);
  CHECK(C::pic_type.offset == 0xe0 && C::pic_type.shift == 2 && C::pic_type.width == 2 && C::codec.offset == 0xe6 && C::codec.shift == 0);
  CHECK(C::e4byteStartCode.offset == 0xe6 && C::e4byteStartCode.shift == 3 && C::bit_depth_minus_8.offset == 0xf9 && C::bit_depth_minus_8.shift == 4);
  CHECK(C::dist_scale_factor.bytes == 128 && C::dist_scale_factor_kInner == 8 && C::stats_fifo_offset.offset == 0x110);
  namespace Sl = nvenc_layout::nvenc_h264_slice_control_s;
  CHECK(Sl::num_mb.offset == 0 && Sl::num_mb.width == 19 && Sl::qp_avr.offset == 2 && Sl::qp_avr.shift == 3 && Sl::qp_slice_max.offset == 0xa);
  CHECK(Sl::force_intra.offset == 0xb && Sl::force_intra.shift == 0 && Sl::cabac_init_idc.shift == 3 && Sl::q_control_idx.offset == 0xf);
  CHECK(Sl::ref_pic_list_reorder_cmd.offset == 0x1c && Sl::ref_pic_list_reorder_cmd.bytes == 64 && Sl::ref_pic_list_reorder_cmd_kInner == 8);
  namespace St = nvenc_layout::nvenc_pic_stat_s;
  CHECK(St::kSize == 128 && St::error_status.offset == 4 && St::error_status.width == 2 && St::ucode_error_status.shift == 2);
  CHECK(St::ucode_error_status.width == 30 && St::total_bit_count.offset == 8 && St::num_slices.offset == 0x12 && St::last_valid_byte_offset.offset == 0x24);
  CHECK(St::total_dist_ssd.offset == 0x58 && St::total_dist_ssd.bytes == 8);
  CHECK(nvenc_layout::nvenc_h265_drv_pic_setup_s::kSize == 1024 && nvenc_layout::nvenc_av1_drv_pic_setup_s::kSize == 768);
  CHECK(nvenc_layout::nvenc_av1_drv_pic_setup_s::me_control.offset == 0x238);
  CHECK(nvenc_layout::nvenc_stat_data_s::kSize == 6816184 && nvenc_layout::nvenc_stat_data_s::stats_fifo.offset == 0x6001a0);
  CHECK(nvenc_layout::hdcp_encrypt_param_s::pesPriv.bytes == 16 && nvenc_layout::nvenc_vp8_picture_data_s::kSize == 28);
  CHECK(kNvencSetupBytes == 1152 && kNvencMeControlOffset == 640 && kNvencMdControlOffset == 832 && kNvencQuantControlOffset == 960);
  CHECK(nvenc_control_params() == 3);
}

// --- levels and parameter sets

void test_levels() {
  CHECK(nvenc_h264_level(11, 9, 15, 1) == 10);       // QCIF at 15: 1485 macroblocks a second
  CHECK(nvenc_h264_level(11, 9, 30, 1) == 11);
  CHECK(nvenc_h264_level(22, 18, 30, 1) == 13);      // CIF
  CHECK(nvenc_h264_level(45, 36, 25, 1) == 30);      // 720x576
  CHECK(nvenc_h264_level(80, 45, 30, 1) == 31);      // 720p30: 108000
  CHECK(nvenc_h264_level(80, 45, 60, 1) == 32);
  CHECK(nvenc_h264_level(120, 68, 30, 1) == 40);     // 1080p30
  CHECK(nvenc_h264_level(120, 68, 30000, 1001) == 40);
  CHECK(nvenc_h264_level(120, 68, 60, 1) == 42);
  CHECK(nvenc_h264_level(240, 135, 30, 1) == 51);    // 2160p30
  CHECK(nvenc_h264_level(256, 256, 30, 1) == 60);    // 4096x4096: beyond 5.2's frame size
  CHECK(nvenc_h264_level(1, 99, 15, 1) == 22);       // a side longer than sqrt(8 x MaxFS) needs a larger level: 99 x 99 <= 8 x 1620
  CHECK(nvenc_h264_level(0, 9, 15, 1) == 0 && nvenc_h264_level(11, 9, 0, 1) == 0 && nvenc_h264_level(11, 9, 15, 0) == 0);
  CHECK(nvenc_h264_level(1024, 1024, 30, 1) == 0);
  CHECK(nvenc_h264_vertical_range(10) == 64 && nvenc_h264_vertical_range(13) == 128 && nvenc_h264_vertical_range(30) == 256);
  CHECK(nvenc_h264_vertical_range(31) == 512 && nvenc_h264_vertical_range(62) == 8192 && nvenc_h264_vertical_range(9) == 0);
}

// Bits MSB first from an RBSP (emulation prevention removed).
struct BitReader {
  std::vector<uint8_t> data;
  size_t position = 0;
  uint32_t u(uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i, ++position) v = v << 1 | ((data[position / 8] >> (7 - position % 8)) & 1);
    return v;
  }
  uint32_t ue() {
    uint32_t zeros = 0;
    while (u(1) == 0) ++zeros;
    return (1u << zeros) - 1 + u(zeros);
  }
  int32_t se() {
    const uint32_t v = ue();
    return (v & 1) ? int32_t((v + 1) / 2) : -int32_t(v / 2);
  }
};
std::vector<std::vector<uint8_t>> nal_units(const uint8_t* data, size_t size) {
  std::vector<std::vector<uint8_t>> units;
  size_t i = 0;
  while (i + 4 <= size) {
    if (!(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1)) {
      ++i;
      continue;
    }
    i += 4;
    std::vector<uint8_t> unit;
    uint32_t zeros = 0;
    while (i < size && !(i + 3 < size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1)) {
      if (zeros >= 2 && data[i] == 3) {
        zeros = 0;
        ++i;
        continue;
      }
      zeros = data[i] == 0 ? zeros + 1 : 0;
      unit.push_back(data[i++]);
    }
    units.push_back(unit);
  }
  return units;
}

void test_headers() {
  NvTegraNvencSequence q;
  q.width = 1918;   // (not whole macroblocks: cropped)
  q.height = 1080;
  q.mb_width = 120;
  q.mb_height = 68;
  q.level_idc = 40;
  q.fps_numerator = 30000;
  q.fps_denominator = 1001;
  q.full_range = false;
  uint8_t out[256] = {};
  const uint32_t n = nvenc_h264_headers(q, ByteView(out, sizeof out));
  CHECK(n > 10);
  const std::vector<std::vector<uint8_t>> units = nal_units(out, n);
  CHECK(units.size() == 2);
  if (units.size() != 2) return;
  CHECK(units[0][0] == 0x67 && units[1][0] == 0x68);
  BitReader sps{std::vector<uint8_t>(units[0].begin() + 1, units[0].end())};
  CHECK(sps.u(8) == 100 && sps.u(8) == 0 && sps.u(8) == 40 && sps.ue() == 0 && sps.ue() == 1 && sps.ue() == 0 && sps.ue() == 0);
  CHECK(sps.u(1) == 0 && sps.u(1) == 0 && sps.ue() == 4 && sps.ue() == 2 && sps.ue() == 1 && sps.u(1) == 0);
  CHECK(sps.ue() == 119 && sps.ue() == 67 && sps.u(1) == 1 && sps.u(1) == 1);
  CHECK(sps.u(1) == 1 && sps.ue() == 0 && sps.ue() == 1 && sps.ue() == 0 && sps.ue() == 4);   // crop right 1 (2 samples), bottom 4 (8 rows)
  CHECK(sps.u(1) == 1 && sps.u(1) == 0 && sps.u(1) == 0 && sps.u(1) == 1 && sps.u(3) == 5 && sps.u(1) == 0 && sps.u(1) == 1);
  CHECK(sps.u(8) == 6 && sps.u(8) == 6 && sps.u(8) == 6 && sps.u(1) == 0 && sps.u(1) == 1);
  CHECK(sps.u(32) == 1001 && sps.u(32) == 60000 && sps.u(1) == 1 && sps.u(1) == 0 && sps.u(1) == 0 && sps.u(1) == 0);
  CHECK(sps.u(1) == 1 && sps.u(1) == 1 && sps.ue() == 2 && sps.ue() == 1 && sps.ue() == 15 && sps.ue() == 15 && sps.ue() == 0 && sps.ue() == 1);
  CHECK(sps.u(1) == 1);   // rbsp_stop_one_bit
  while (sps.position % 8) CHECK(sps.u(1) == 0);
  CHECK(sps.position == sps.data.size() * 8);
  BitReader pps{std::vector<uint8_t>(units[1].begin() + 1, units[1].end())};
  CHECK(pps.ue() == 0 && pps.ue() == 0 && pps.u(1) == 1 && pps.u(1) == 0 && pps.ue() == 0 && pps.ue() == 0 && pps.ue() == 0);
  CHECK(pps.u(1) == 0 && pps.u(2) == 0 && pps.se() == 0 && pps.se() == 0 && pps.se() == 0 && pps.u(1) == 1 && pps.u(1) == 0 && pps.u(1) == 0);
  CHECK(pps.u(1) == 1 && pps.u(1) == 0 && pps.se() == 0 && pps.u(1) == 1);
  // A frame rate whose ticks hold 00 00 0x (num_units_in_tick 1: 31 zero bits): the emulation prevention byte is there, and the units read
  // back.
  q.fps_numerator = 1;
  q.fps_denominator = 1;
  q.width = 1920;
  q.height = 1088;
  q.level_idc = 40;
  const uint32_t m = nvenc_h264_headers(q, ByteView(out, sizeof out));
  bool emulation = false;
  for (uint32_t i = 4; i + 2 < m; ++i) emulation |= out[i] == 0 && out[i + 1] == 0 && out[i + 2] == 3;
  CHECK(m > 10 && emulation);
  for (uint32_t i = 4; i + 2 < m; ++i) {
    if (out[i] == 0 && out[i + 1] == 0) CHECK(out[i + 2] >= 3 || (out[i + 2] == 0 && i + 3 < m && out[i + 3] == 1) || out[i + 2] == 1);
  }
  const std::vector<std::vector<uint8_t>> again = nal_units(out, m);
  CHECK(again.size() == 2);
  if (again.size() == 2) {
    BitReader s{std::vector<uint8_t>(again[0].begin() + 1, again[0].end())};
    s.u(24);
    for (int i = 0; i < 4; ++i) s.ue();
    s.u(2);
    for (int i = 0; i < 3; ++i) s.ue();
    s.u(1);
    s.ue();
    s.ue();
    s.u(2);
    CHECK(s.u(1) == 0);   // no cropping
    s.u(9);    // vui_parameters_present_flag .. colour_description_present_flag
    s.u(24);
    s.u(2);
    CHECK(s.u(32) == 1 && s.u(32) == 2);
  }
  // Every size of the output too small; and sequences out of range.
  for (uint32_t size = 0; size < m; ++size) CHECK(nvenc_h264_headers(q, ByteView(out, size)) == 0);
  NvTegraNvencSequence bad = q;
  bad.width = 1919;
  CHECK(nvenc_h264_headers(bad, ByteView(out, sizeof out)) == 0);
  bad = q;
  bad.height = 1060;   // more than a macroblock row of cropping
  CHECK(nvenc_h264_headers(bad, ByteView(out, sizeof out)) == 0);
  bad = q;
  bad.level_idc = 0;
  CHECK(nvenc_h264_headers(bad, ByteView(out, sizeof out)) == 0);
  bad = q;
  bad.fps_numerator = 0x80000000u;
  CHECK(nvenc_h264_headers(bad, ByteView(out, sizeof out)) == 0);
  bad = q;
  bad.width = 1936;
  CHECK(nvenc_h264_headers(bad, ByteView(out, sizeof out)) == 0);
}

// --- the picture set-up at literal offsets

void test_setup() {
  NvTegraNvencH264Picture p;
  p.magic = 0xC1B70006;
  p.sequence.width = 176;
  p.sequence.height = 144;
  p.sequence.mb_width = 11;
  p.sequence.mb_height = 9;
  p.sequence.level_idc = 11;
  p.sequence.fps_numerator = 30;
  p.surface = *nvdec_surface(11, 9);
  p.type = NvTegraNvencPictureType::Idr;
  p.frame_num = 0;
  p.idr_pic_id = 7;
  p.qp_i = 20;
  p.qp_p = 22;
  p.gop_length = 30;
  p.bitstream_bytes = 0x10000;
  p.bitstream_start = 0x1d;
  p.history_bytes = 0x6300;
  std::vector<uint8_t> s(kNvencSetupBytes, 0xcc);
  CHECK(nvenc_h264_picture_setup(p, ByteView(s.data(), s.size())));
  const uint8_t* d = s.data();
  CHECK(le32(d) == 0xC1B70006);
  for (uint32_t at : {0x004u, 0x024u, 0x044u}) {
    CHECK(le16(d + at) == 175 && le16(d + at + 2) == 143 && le16(d + at + 4) == 256 && le16(d + at + 6) == 256 && le32(d + at + 0x1c) == 0);
  }
  const uint32_t sps = le32(d + 0x064);
  CHECK(bits(sps, 7, 0) == 100 && bits(sps, 15, 8) == 11 && bits(sps, 17, 16) == 1 && bits(sps, 19, 18) == 2 && bits(sps, 23, 20) == 4 && bits(sps, 28, 28) == 1);
  CHECK(le32(d + 0x068) == 0x100 && le32(d + 0x06c) == 0xc0);   // CABAC; deblocking control and the 8x8 transform
  CHECK(d[0x071] == 22 && d[0x072] == 22 && d[0x073] == 20 && d[0x074] == 0 && d[0x077] == 51 && d[0x079] == 51);   // QP in P, B, I order
  CHECK(le32(d + 0x070 + 0x18) == 30 && le32(d + 0x070 + 0x30) == 30 && d[0x070 + 0x55] == 51);
  const uint8_t* c = d + 0x0c8;
  for (int i = 0; i < 16; ++i) CHECK(c[i] == 0xff);
  CHECK(le16(c + 0xb4) == 0 && le16(c + 0xb8) == 7 && le32(c + 0xc4) == 512 && le32(c + 0xc8) == 640 && le32(c + 0xcc) == 832 && le32(c + 0xd0) == 960);
  CHECK(le32(c + 0xd4) == 0x6300 && le32(c + 0xd8) == 0x10000 && le32(c + 0xdc) == 0x1d);
  CHECK(le32(c + 0xe0) == (3u << 2 | 1u << 4 | 1u << 8) && le32(c + 0xe4) == 1u << 19 && le32(d + 0x1fc) == 0);
  const uint8_t* sl = d + 512;
  CHECK(bits(le32(sl), 18, 0) == 99 && bits(le32(sl), 26, 19) == 20 && le32(sl + 4) == 0);
  CHECK(le32(sl + 8) == (51u << 16 | 1u << 24) && le32(sl + 0xc) == 0 && le32(sl + 0x18) == 0);
  const uint8_t* me = d + 640;
  CHECK(le32(me) == 0 && le32(me + 4) == (1u | (0x800u << 3) | (0x380u << 18)) && le32(me + 8) == (3u | (0x7ffu << 2) | (3u << 16) | (127u << 18)));
  const uint8_t* md = d + 832;
  CHECK(le32(md + 4) == 0x3ffffff && le32(md + 8) == 0x7f);
  for (uint32_t i = 960; i < kNvencSetupBytes; ++i) CHECK(d[i] == 0);
  // A P picture: list 0 entry 0, the QP of P, intra not forced, the reference count overridden, P_Skip on; level 3.1's vertical range.
  p.type = NvTegraNvencPictureType::P;
  p.frame_num = 5;
  p.sequence.level_idc = 31;
  CHECK(nvenc_h264_picture_setup(p, ByteView(s.data(), s.size())));
  CHECK(c[0] == 0 && c[1] == 0xff && c[8] == 0xff && le16(c + 0xb4) == 5 && bits(le32(c + 0xe0), 3, 2) == 0);
  CHECK(bits(le32(sl), 26, 19) == 22 && bits(le32(sl + 8), 24, 24) == 0 && le32(sl + 0xc) == 1);
  CHECK(bits(le32(md + 8), 27, 27) == 1 && le32(me + 4) == (1u | (0x800u << 3) | (0x200u << 18)) && bits(le32(me + 8), 27, 18) == 511);
  // Refusals.
  CHECK(!nvenc_h264_picture_setup(p, ByteView(s.data(), kNvencSetupBytes - 1)));
  NvTegraNvencH264Picture bad = p;
  bad.qp_p = 52;
  CHECK(!nvenc_h264_picture_setup(bad, ByteView(s.data(), s.size())));
  bad = p;
  bad.sequence.level_idc = 9;
  CHECK(!nvenc_h264_picture_setup(bad, ByteView(s.data(), s.size())));
  bad = p;
  bad.sequence.mb_width = 257;
  CHECK(!nvenc_h264_picture_setup(bad, ByteView(s.data(), s.size())));
  bad = p;
  bad.frame_num = 0x10000;   // (an unsigned short)
  CHECK(!nvenc_h264_picture_setup(bad, ByteView(s.data(), s.size())));
}

// --- the status

void test_status() {
  uint8_t st[128] = {};
  auto put = [&](uint32_t at, uint32_t v, uint32_t n = 4) {
    for (uint32_t i = 0; i < n; ++i) st[at + i] = uint8_t(v >> (8 * i));
  };
  put(0x00, 9);
  put(0x08, 800);
  put(0x12, 1, 2);
  put(0x16, 24, 2);
  put(0x20, 0x20);
  put(0x24, 0x20 + 99);
  put(0x28, 40, 2);
  put(0x2a, 59, 2);
  Optional<NvTegraNvencStatus> s = nvenc_read_status(ConstByteView(st, 128));
  CHECK(s && s->picture_index == 9 && s->clean() && s->total_bit_count == 800 && s->num_slices == 1 && s->avg_qp == 24);
  CHECK(s && s->bitstream_start_pos == 0x20 && s->last_valid_byte_offset == 0x83 && s->intra_mb_count == 40 && s->inter_mb_count == 59);
  CHECK(!nvenc_read_status(ConstByteView(st, 127)));
  std::vector<uint8_t> buffer(0x200, 0);
  buffer[0x23] = 1;
  CHECK(s && nvenc_output(*s, 0x20, ConstByteView(buffer.data(), buffer.size())) && nvenc_output(*s, 0x20, ConstByteView(buffer.data(), buffer.size()))->bytes == 100);
  // Every way it fails to describe the output.
  NvTegraNvencStatus b = *s;
  b.total_bit_count = 801;
  CHECK(!nvenc_output(b, 0x20, ConstByteView(buffer.data(), buffer.size())));
  CHECK(!nvenc_output(*s, 0x1f, ConstByteView(buffer.data(), buffer.size())));
  b = *s;
  b.num_slices = 0;
  CHECK(!nvenc_output(b, 0x20, ConstByteView(buffer.data(), buffer.size())));
  b = *s;
  b.last_valid_byte_offset = 0x84;
  CHECK(!nvenc_output(b, 0x20, ConstByteView(buffer.data(), buffer.size())));
  CHECK(!nvenc_output(*s, 0x20, ConstByteView(buffer.data(), 0x20 + 99)));
  b = *s;
  b.total_bit_count = 0xFFFFFFF8u;
  CHECK(!nvenc_output(b, 0x20, ConstByteView(buffer.data(), buffer.size())));
  b = *s;
  b.total_bit_count = 32;
  b.last_valid_byte_offset = 0x23;
  CHECK(!nvenc_output(b, 0x20, ConstByteView(buffer.data(), buffer.size())));   // (shorter than a start code and a NAL header)
  buffer[0x22] = 1;
  CHECK(!nvenc_output(*s, 0x20, ConstByteView(buffer.data(), buffer.size())));   // no start code there
  // The magic refused, both ways.
  put(0x04, 2u << 2);
  s = nvenc_read_status(ConstByteView(st, 128));
  CHECK(s && !s->clean() && s->ucode_error_status == 2 && s->magic_mismatch());
  put(0x04, 0x30000004);
  s = nvenc_read_status(ConstByteView(st, 128));
  CHECK(s && s->magic_mismatch() && s->error_status == 0 && s->ucode_error_status == 0x0C000001);
  put(0x04, 6u << 2);
  s = nvenc_read_status(ConstByteView(st, 128));
  CHECK(s && !s->magic_mismatch() && !s->clean());
}

// --- streams

void test_streams(NvTegraSoc soc) {
  struct Case {
    uint32_t width, height;
    PixelFormat format;
    uint32_t interval, count;
  };
  const Case cases[] = {
      {64, 48, PixelFormat::I420, 4, 10},
      {176, 144, PixelFormat::Nv12, 30, 8},
      {70, 38, PixelFormat::I420, 1, 4},        // cropped on both sides
      {96, 64, PixelFormat::Bgra8888, 3, 7},
      {48, 32, PixelFormat::Nv12, 2, 6},
  };
  Rig rig(soc);
  CHECK(rig.started && rig.device.info().encode_codecs == (codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Hevc)) && rig.device.info().decode_codecs == 0);
  CHECK(rig.device.can_encode(VideoCodec::H264) && rig.device.can_encode(VideoCodec::Hevc) && !rig.device.can_encode(VideoCodec::Av1) && !rig.device.create_decoder(DecoderConfig()));
  for (const Case& k : cases) {
    UniquePointer<IVideoEncoder> encoder = rig.encoder(k.width, k.height, k.format, k.interval);
    CHECK(encoder.get() != nullptr);
    if (!encoder) {
      printf("  %s\n", rig.device.last_error());
      continue;
    }
    NvTegraNvencH264Encoder& e = static_cast<NvTegraNvencH264Encoder&>(*encoder);
    CHECK(e.magic() == 0xC1B70006 && e.qp_i() == 20 && e.qp_p() == 22 && rig.power.users == 1);
    const StreamResult r = run_stream(rig, *encoder, k.width, k.height, k.format, k.count, k.interval, __LINE__);
    CHECK(r.packets == k.count && r.keyframes == (k.count + k.interval - 1) / k.interval);
    CHECK(r.decoded == k.count && r.matching == k.count && r.worst_psnr > 32);
    if (r.matching != k.count || r.worst_psnr <= 32) printf("  %ux%u: %u of %u match, %.1f dB\n", k.width, k.height, r.matching, k.count, r.worst_psnr);
    CHECK(e.engine_statistics().pictures == k.count && e.engine_statistics().cpu_pictures == 0 && e.last_status().clean());
    CHECK(encoder->statistics().frames == k.count && encoder->statistics().packets == k.count && encoder->statistics().errors == 0);
    // The rate control state persists for the session (the model counts in its first byte).
    expect_clean(rig);
  }
  // The probe ran once, for the first encoder, through every magic before NVENC 6.0.
  CHECK(rig.device.revision()->known() && !strcmp(rig.device.revision()->name(), "NVENC 6.0"));
  CHECK(rig.model.mismatches == 9 && rig.model.magics_seen.size() >= 10 && rig.model.magics_seen[0] == 0xC9B70006);
  for (size_t i = 10; i < rig.model.magics_seen.size(); ++i) CHECK(rig.model.magics_seen[i] == 0xC1B70006);
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
  // Quality: a low quality gives a high QP and a smaller stream.
  UniquePointer<IVideoEncoder> low = rig.encoder(64, 48, PixelFormat::I420, 4, 1);
  CHECK(low && static_cast<NvTegraNvencH264Encoder&>(*low).qp_i() == 51 && static_cast<NvTegraNvencH264Encoder&>(*low).qp_p() == 51);
  UniquePointer<IVideoEncoder> high = rig.encoder(64, 48, PixelFormat::I420, 4, 100);
  CHECK(high && static_cast<NvTegraNvencH264Encoder&>(*high).qp_i() == 10 && static_cast<NvTegraNvencH264Encoder&>(*high).qp_p() == 12);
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
    // A firmware that checks nothing takes the first value, NVENC 8.2.
    Rig rig(NvTegraSoc::Tegra210);
    rig.model.check_magic = false;
    UniquePointer<IVideoEncoder> e = rig.encoder(32, 32);
    CHECK(e && static_cast<NvTegraNvencH264Encoder&>(*e).magic() == 0xC9B70006 && static_cast<NvTegraNvencH264Encoder&>(*e).engine_statistics().probes == 1);
    expect_clean(rig);
  }
  {
    // The oldest value: every other one is tried first.
    Rig rig(NvTegraSoc::Tegra234);
    rig.model.magic = 0x90B70006;
    UniquePointer<IVideoEncoder> e = rig.encoder(32, 32);
    CHECK(e && static_cast<NvTegraNvencH264Encoder&>(*e).magic() == 0x90B70006 && static_cast<NvTegraNvencH264Encoder&>(*e).engine_statistics().probes == 14);
    CHECK(!strcmp(rig.device.revision()->name(), "older MSENC"));
    UniquePointer<IVideoEncoder> second = rig.encoder(32, 32);
    CHECK(second && static_cast<NvTegraNvencH264Encoder&>(*second).engine_statistics().probes == 0);
    expect_clean(rig);
  }
  {
    // Every value refused: no encoder, now or later; nothing held.
    Rig rig(NvTegraSoc::Tegra210);
    rig.model.magic = 0x12345678;
    CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "the firmware refuses every interface revision"));
    CHECK(rig.device.revision()->refused_all() && rig.model.executes == 14 && rig.power.users == 0 && rig.device.sessions() == 0);
    CHECK(!rig.encoder(32, 32) && rig.model.executes == 14);
    expect_clean(rig);
  }
  {
    // A probe that cannot run (the engine hangs): nothing learnt, asked again by the next encoder.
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
  {
    // Several threads create encoders at once: one probe sequence; every encoder works.
    Rig rig(NvTegraSoc::Tegra234);
    rig.model.magic = 0xC4B70006;   // NVENC 7.2, the fourth
    std::vector<std::thread> threads;
    std::atomic<int> made{0}, encoded{0};
    for (int i = 0; i < 6; ++i) {
      threads.emplace_back([&rig, &made, &encoded, i] {
        UniquePointer<IVideoEncoder> e = rig.encoder(32 + 16 * (i % 2), 32);
        if (!e) return;
        ++made;
        for (uint32_t t = 0; t < 3; ++t) {
          const Picture p = make_picture(32 + 16 * (i % 2), 32, PixelFormat::I420, t);
          VideoPacket packet;
          if (e->submit(p.frame()) == SubmitResult::Accepted && e->receive(&packet) && packet.data.size() > 8) ++encoded;
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(made == 6 && encoded == 18 && rig.model.mismatches == 3 && !strcmp(rig.device.revision()->name(), "NVENC 7.2"));
    CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
    expect_clean(rig);
  }
}

void test_refusals() {
  Rig rig(NvTegraSoc::Tegra210);
  struct Bad {
    uint32_t width, height;
    PixelFormat format;
    VideoCodec codec;
    uint32_t fps;
  };
  const Bad bad[] = {
      {33, 32, PixelFormat::I420, VideoCodec::H264, 30},   {32, 31, PixelFormat::I420, VideoCodec::H264, 30},
      {0, 32, PixelFormat::I420, VideoCodec::H264, 30},    {4098, 32, PixelFormat::I420, VideoCodec::H264, 30},
      {32, 32, PixelFormat::P010, VideoCodec::H264, 30},   {32, 32, PixelFormat::I420, VideoCodec::H264, 0},
      {4096, 4096, PixelFormat::I420, VideoCodec::H264, 1000},   // no level takes that rate
  };
  for (const Bad& b : bad) {
    EncoderConfig ec;
    ec.codec = b.codec;
    ec.width = b.width;
    ec.height = b.height;
    ec.input = b.format;
    ec.fps_numerator = b.fps;
    CHECK(!rig.device.create_encoder(ec) && !strcmp(rig.device.last_error(), "configuration not offered"));
  }
  EncoderConfig av1;
  av1.codec = VideoCodec::Av1;
  av1.width = av1.height = 32;
  CHECK(!rig.device.create_encoder(av1) && !strcmp(rig.device.last_error(), "codec not offered"));
  CHECK(rig.model.executes == 0 && rig.power.users == 0);
  // Frames that do not match, and a second frame before the packet was taken.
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
  CHECK(!e->receive(&packet));
  CHECK(e->submit(p.frame()) == SubmitResult::Accepted && e->submit(p.frame()) == SubmitResult::Full);
  CHECK(e->receive(&packet) && packet.keyframe && !e->receive(&packet));
  expect_clean(rig);
}

void test_power_channels_sessions() {
  Rig rig(NvTegraSoc::Tegra234);
  rig.power.fail = true;
  CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0 && rig.device.sessions() == 0);
  rig.power.fail = false;
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* ch = rig.host1x.acquire_channel()) taken.push_back(ch);
  CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "no channel") && rig.power.users == 0);
  for (NvTegraChannel* ch : taken) rig.host1x.release_channel(ch);
  std::vector<UniquePointer<IVideoEncoder>> encoders;
  for (int i = 0; i < 8; ++i) {
    encoders.push_back(rig.encoder(32, 32));
    CHECK(encoders.back().get() != nullptr);
  }
  CHECK(!rig.encoder(32, 32) && !strcmp(rig.device.last_error(), "too many sessions"));
  encoders.pop_back();
  CHECK(rig.encoder(32, 32).get() != nullptr);
  expect_clean(rig);
}

void test_out_of_memory() {
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t before = rig.board.arena.live_device_allocations();
  // Opening at every allocation failing.
  bool opened = false;
  for (uint32_t n = 0; n < 40 && !opened; ++n) {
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
  NvTegraNvencH264Encoder& e = static_cast<NvTegraNvencH264Encoder&>(*encoder);
  // Every allocation failing during a picture: it is encoded (on the engine or the CPU) or refused, and the stream goes on decodable.
  DmaArena heap(32ull << 20);
  H264Decoder decoder(heap);
  uint32_t t = 0, accepted = 0, refused = 0;
  for (uint32_t n = 0; n < 12; ++n, ++t) {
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
  // Afterwards it encodes on the engine again; a refusal made the next picture a keyframe.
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
    // A hung engine: the job times out, the CPU encodes the picture into the same stream; the next one goes to the engine again.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(64, 48, PixelFormat::I420, 4);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    NvTegraNvencH264Encoder& e = static_cast<NvTegraNvencH264Encoder&>(*encoder);
    DmaArena heap(32ull << 20);
    H264Decoder decoder(heap);
    for (uint32_t t = 0; t < 6; ++t) {
      if (t == 1 || t == 4) rig.board.host1x.hang(FakeNvTegraNvenc::kClass);
      const Picture p = make_picture(64, 48, PixelFormat::I420, t);
      VideoPacket packet;
      CHECK(encoder->submit(p.frame()) == SubmitResult::Accepted && encoder->receive(&packet) && packet.keyframe == (t % 4 == 0));
      rig.board.host1x.hang(FakeNvTegraNvenc::kClass, false);
      CHECK(decoder.decode(packet.data, 0));
      VideoFrame out;
      CHECK(decoder.receive(&out) && psnr(source_luma(p, heap), out.plane[0], 64, 48, out.stride[0]) > 32);
    }
    CHECK(e.engine_statistics().failed == 2 && e.engine_statistics().cpu_pictures == 2 && e.engine_statistics().pictures == 4);
    rig.model.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    // An engine error, a status that describes one byte too many, a full output buffer: each picture encoded on the CPU, counted.
    Rig rig(NvTegraSoc::Tegra234);
    UniquePointer<IVideoEncoder> encoder = rig.encoder(64, 48, PixelFormat::Nv12, 30);
    CHECK(encoder.get() != nullptr);
    if (!encoder) return;
    NvTegraNvencH264Encoder& e = static_cast<NvTegraNvencH264Encoder&>(*encoder);
    DmaArena heap(32ull << 20);
    H264Decoder decoder(heap);
    for (uint32_t t = 0; t < 6; ++t) {
      rig.model.error_code = t == 1 ? 7 : 0;   // E_MDP_ERROR
      rig.model.bad_count = t == 2;
      rig.model.buffer_limit = t == 3 ? 10 : 0;
      const Picture p = make_picture(64, 48, PixelFormat::Nv12, t);
      VideoPacket packet;
      CHECK(encoder->submit(p.frame()) == SubmitResult::Accepted && encoder->receive(&packet));
      CHECK(decoder.decode(packet.data, 0));
      VideoFrame out;
      CHECK(decoder.receive(&out) && psnr(source_luma(p, heap), out.plane[0], 64, 48, out.stride[0]) > 32);
      if (t == 1) CHECK(e.last_status().ucode_error_status == 7 && !strcmp(nvenc_error_name(7), "E_MDP_ERROR"));
      if (t == 3) CHECK(e.last_status().ucode_error_status == nvenc_error::kEInsufficientWrdmaBuf);
    }
    rig.model.error_code = 0;
    rig.model.bad_count = false;
    rig.model.buffer_limit = 0;
    CHECK(e.engine_statistics().refused == 3 && e.engine_statistics().cpu_pictures == 3 && e.engine_statistics().pictures == 3);
    CHECK(encoder->statistics().errors == 0);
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
    // The device refuses configurations without host1x, an allocator or an NVENC class.
    Rig rig(NvTegraSoc::Tegra210);   // (before the device: the device's link lives in the rig's memory)
    NvTegraNvencDevice device;
    NvTegraNvdecLink::Config c;
    CHECK(!device.start(c) && !device.running());
    c = rig.config();
    c.client.host1x_class = host1x_class::kNvDec;
    CHECK(!device.start(c));
    c = rig.config();
    c.client.host1x_class = host1x_class::kNvEnc1;
    CHECK(device.start(c) && !strcmp(device.engine_summary(), "NVENC1 on tegra210: H.264 and HEVC encode"));
    CHECK(!strcmp(rig.device.engine_summary(), "NVENC on tegra210: H.264 and HEVC encode"));
  }
}

}  // namespace

int main() {
  test_tables();
  test_levels();
  test_headers();
  test_setup();
  test_status();
  test_streams(NvTegraSoc::Tegra210);
  test_streams(NvTegraSoc::Tegra234);
  test_revision();
  test_refusals();
  test_power_channels_sessions();
  test_out_of_memory();
  test_engine_failures();
  if (g_failed) {
    printf("NvTegraNvencTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraNvencTest: all passed\n");
  return 0;
}
