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

// The AVC encoding session on the Sandy Bridge video ring (Gen6SandyBridge.Video.md 5.2 to 5.6), end to end against the PAK model of
// FakeIntelGen6Pak.hpp: pictures go through IntelGen6AvcEncoder, the model codes the batches into a real CAVLC bitstream, and the
// access units come back out of the session and are decoded by the repository's CPU H.264 decoder. Checked: the decoded pictures
// equal the model's reconstruction (with the in-loop filter off) and are close to the source (PSNR); cropping of sizes that are not
// whole macroblocks; IDR and I pictures with their frame numbers; slices of whole rows; the rate control's re-encodes against the
// model's real sizes and with the hardware's QP suggestion; the commands of a CABAC stream; every failure path (allocations, a hung or
// failed batch, a status block that makes no sense, a bitstream without a start code, a stale or unusable engine, frames of the wrong
// size, a packet not received); the options and the codec device.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen6Pak.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSession.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoCodec.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

using namespace hardware;
using namespace hardware::intel_gen6;
using drivertest::DmaArena;
using drivertest::FakeIntelGen6Mfx;
using drivertest::FakeIntelGen6Pak;

namespace {

int g_failed = 0;
#define CHECK(...)                                              \
  do {                                                          \
    if (!(__VA_ARGS__)) {                                       \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);   \
      ++g_failed;                                               \
    }                                                           \
  } while (0)

constexpr uint64_t MiB = 1024 * 1024;

// An I420 picture: a gradient with a moving bright square and coloured chroma, so that every prediction mode and residual occurs.
struct Picture {
  uint32_t w, h;
  std::vector<uint8_t> y, u, v;
  Picture(uint32_t width, uint32_t height, uint32_t seed) : w(width), h(height) {
    const uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
    y.resize(size_t{w} * h);
    u.resize(size_t{cw} * ch);
    v.resize(size_t{cw} * ch);
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t c = 0; c < w; ++c) {
        uint32_t value = (c * 3 + r * 2 + seed * 7) & 0xFF;
        if (c >= 8 + seed * 4 && c < 24 + seed * 4 && r >= 8 && r < 20) value = 230;
        value ^= ((c * 13 + r * 7 + seed) % 11 == 0) ? 0x20u : 0u;
        y[size_t{r} * w + c] = static_cast<uint8_t>(value);
      }
    for (uint32_t r = 0; r < ch; ++r)
      for (uint32_t c = 0; c < cw; ++c) {
        u[size_t{r} * cw + c] = static_cast<uint8_t>(96 + (c * 5 + seed) % 64);
        v[size_t{r} * cw + c] = static_cast<uint8_t>(160 - (r * 3 + seed) % 48);
      }
  }
  VideoFrame frame(int64_t pts = 0) const {
    VideoFrame f;
    f.format = {w, h, PixelFormat::I420};
    f.plane[0] = y.data();
    f.plane[1] = u.data();
    f.plane[2] = v.data();
    f.stride[0] = w;
    f.stride[1] = f.stride[2] = (w + 1) / 2;
    f.pts_us = pts;
    return f;
  }
};

EncoderConfig config(uint32_t w, uint32_t h) {
  EncoderConfig c;
  c.codec = VideoCodec::H264;
  c.width = w;
  c.height = h;
  c.input = PixelFormat::I420;
  c.fps_numerator = 30;
  c.fps_denominator = 1;
  c.quality = 75;
  return c;
}

Gen6AvcEncoderOptions cqp(uint32_t qp) {
  Gen6AvcEncoderOptions o;
  o.rate.mode = AvcRateMode::Cqp;
  o.rate.qp = qp;
  o.rate.min_qp = 0;
  return o;
}

double psnr(const uint8_t* a, uint32_t a_stride, const uint8_t* b, uint32_t b_stride, uint32_t w, uint32_t h) {
  double se = 0;
  for (uint32_t r = 0; r < h; ++r)
    for (uint32_t c = 0; c < w; ++c) {
      const double d = double(a[size_t{r} * a_stride + c]) - double(b[size_t{r} * b_stride + c]);
      se += d * d;
    }
  if (se == 0) return 99.0;
  return 10.0 * log10(255.0 * 255.0 * w * h / se);
}

std::vector<std::vector<uint8_t>> encode_all(IntelGen6AvcEncoder& enc, const std::vector<Picture>& pictures, std::vector<bool>* keys) {
  std::vector<std::vector<uint8_t>> out;
  for (size_t i = 0; i < pictures.size(); ++i) {
    CHECK(enc.submit(pictures[i].frame(int64_t(i) * 33333)) == SubmitResult::Accepted);
    VideoPacket p;
    CHECK(enc.receive(&p));
    CHECK(p.pts_us == int64_t(i) * 33333);
    out.emplace_back(p.data.data(), p.data.data() + p.data.size());
    if (keys) keys->push_back(p.keyframe);
    CHECK(!enc.receive(&p));
  }
  return out;
}

// The NAL unit types of an access unit, in order.
std::vector<int> nal_types(const std::vector<uint8_t>& au) {
  std::vector<int> types;
  for (size_t i = 0; i + 4 < au.size(); ++i)
    if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) {
      types.push_back(au[i + 3] & 0x1F);
      i += 3;
    }
  return types;
}

// ---------------------------------------------------------------- end to end, filter off: decoded == the model's reconstruction

void test_exact_reconstruction() {
  DmaArena arena(256 * MiB);
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  for (const uint32_t qp : {4u, 22u, 30u, 40u, 51u}) {
    Gen6AvcEncoderOptions o = cqp(qp);
    o.disable_deblocking_filter_idc = 1;
    o.rows_per_slice = 1;
    o.keyframe_interval = 2;
    IntelGen6AvcEncoder enc(arena, engine, config(64, 48), o);
    CHECK(enc.prepare());
    H264Decoder dec(arena);
    std::vector<Picture> pics;
    for (uint32_t s = 0; s < 3; ++s) pics.emplace_back(64, 48, s);
    for (size_t i = 0; i < pics.size(); ++i) {
      const SubmitResult r = enc.submit(pics[i].frame(int64_t(i)));
      CHECK(r == SubmitResult::Accepted);
      if (r != SubmitResult::Accepted) printf("  qp %u picture %zu: failure %d\n", qp, i, static_cast<int>(enc.last_failure()));
      CHECK(enc.submit(pics[i].frame(int64_t(i))) == SubmitResult::Full);   // the packet was not taken yet
      VideoPacket p;
      CHECK(enc.receive(&p));
      CHECK(p.keyframe == (i % 2 == 0));
      std::vector<uint8_t> au(p.data.data(), p.data.data() + p.data.size());
      const std::vector<int> types = nal_types(au);
      if (i % 2 == 0) CHECK((types == std::vector<int>{7, 8, 5, 5, 5}));
      else CHECK((types == std::vector<int>{1, 1, 1}));
      CHECK(pak.slices.size() == 3 && enc.slice_count() == 3);
      for (const FakeIntelGen6Pak::Slice& s : pak.slices) CHECK(s.qp == qp && s.idc == 1 && s.emulation && s.mbs == 4);
      for (uint32_t q : pak.mb_qps) CHECK(q == qp);
      CHECK(engine.problems.empty());
      CHECK(dec.decode(ConstByteView(au.data(), au.size()), int64_t(i)));
      VideoFrame f;
      dec.flush();
      const bool got = dec.receive(&f);
      CHECK(got);
      if (!got) continue;
      CHECK(f.format.width == 64 && f.format.height == 48);
      // Luma and both chroma planes equal the model's reconstruction.
      bool same = true;
      for (uint32_t r = 0; r < 48; ++r)
        for (uint32_t c = 0; c < 64; ++c) same &= f.plane[0][size_t{r} * f.stride[0] + c] == pak.recon_y[size_t{r} * 64 + c];
      for (uint32_t r = 0; r < 24; ++r)
        for (uint32_t c = 0; c < 32; ++c) {
          same &= f.plane[1][size_t{r} * f.stride[1] + c] == pak.recon_c[size_t{r} * 64 + 2 * c];
          same &= f.plane[2][size_t{r} * f.stride[2] + c] == pak.recon_c[size_t{r} * 64 + 2 * c + 1];
        }
      CHECK(same);
      const double db = psnr(f.plane[0], f.stride[0], pics[i].y.data(), 64, 64, 48);
      if (qp <= 30) CHECK(db > 30.0);
      if (qp == 4) CHECK(db > 45.0);
      CHECK(db > 12.0);
    }
    CHECK(enc.statistics().frames == 3 && enc.statistics().packets == 3 && enc.statistics().errors == 0);
    CHECK(enc.encodes() == 3 && enc.reencodes() == 0 && enc.last_qp() == qp);
    for (const std::string& p : engine.problems) printf("  model: %s\n", p.c_str());
    engine.problems.clear();
  }
  CHECK(pak.nonzero_blocks > 0);
}

// ---------------------------------------------------------------- sizes that are not whole macroblocks, filter on

void test_cropped_and_filtered() {
  DmaArena arena(256 * MiB);
  FakeIntelGen6Mfx engine(arena);
  engine.swizzle = intel_mem::Swizzle::None;
  FakeIntelGen6Pak pak(engine);
  IntelGen6AvcEncoder enc(arena, engine, config(50, 34), cqp(24));
  CHECK(enc.prepare());
  std::vector<Picture> pics;
  for (uint32_t s = 0; s < 4; ++s) pics.emplace_back(50, 34, s);
  std::vector<bool> keys;
  const auto aus = encode_all(enc, pics, &keys);
  CHECK((keys == std::vector<bool>{true, true, true, true}));   // keyframe_interval 1: every picture IDR
  CHECK(pak.width_mbs == 4 && pak.height_mbs == 3 && pak.slices.size() == 1);
  H264Decoder dec(arena);
  for (size_t i = 0; i < aus.size(); ++i) {
    CHECK(dec.decode(ConstByteView(aus[i].data(), aus[i].size()), int64_t(i)));
    dec.flush();
    VideoFrame f;
    const bool got = dec.receive(&f);
    CHECK(got);
    if (!got) continue;
    CHECK(f.format.width == 50 && f.format.height == 34);
    CHECK(psnr(f.plane[0], f.stride[0], pics[i].y.data(), 50, 50, 34) > 30.0);
    CHECK(psnr(f.plane[1], f.stride[1], pics[i].u.data(), 25, 25, 17) > 30.0);
  }
  // The padding: the source surface's last column and row repeat the picture's.
  uint8_t row[64];
  CHECK(read_y_tiled(engine.rest(pak.source), pak.pitch, engine.swizzle, 0, 40, ByteView(row, 64)));
  CHECK(row[49] == pics.back().y[33 * 50 + 49] && row[63] == row[49] && row[0] == pics.back().y[33 * 50]);
  CHECK(engine.problems.empty());
  // The parameter sets parsed back (Constrained Baseline, cropping to 50 x 34); parameter_sets() holds them for a container.
  H264StreamParser parser(arena);
  List<H264Slice> slices(arena);
  CHECK(parser.parse(ConstByteView(aus[0].data(), aus[0].size()), &slices) && slices.count() == 1);
  if (slices.count() == 1) {
    const h264::Sps* sps = parser.sps_for(slices[0].header);
    // (the parser keeps the cropping in luma samples: 64 - 50 and 48 - 34)
    CHECK(sps != nullptr && sps->profile_idc == 66 && sps->mb_w == 4 && sps->mb_h == 3 && sps->crop_r == 14 && sps->crop_b == 14);
  }
  const ConstByteView sets = enc.parameter_sets();
  CHECK(sets.size() > 10 && sets[0] == 0 && sets[1] == 0 && sets[2] == 0 && sets[3] == 1 && (sets[4] & 0x1F) == 7);
  CHECK(aus[0].size() > sets.size() && memcmp(aus[0].data(), sets.data(), sets.size()) == 0);
}

// ---------------------------------------------------------------- input formats and the codec device

void test_bgra_input_and_device() {
  DmaArena arena(128 * MiB);
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  IntelGen6VideoCodec codec(arena, engine, PciAddress{0, 2, 0});
  EncoderConfig c = config(32, 32);
  c.input = PixelFormat::Bgra8888;
  UniquePointer<IVideoEncoder> enc = codec.create_encoder(c);
  CHECK(enc && enc->codec() == VideoCodec::H264);
  std::vector<uint32_t> pixels(32 * 32);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | (i * 0x010203u & 0xFFFFFFu);
  VideoFrame f;
  f.format = {32, 32, PixelFormat::Bgra8888};
  f.plane[0] = reinterpret_cast<const uint8_t*>(pixels.data());
  f.stride[0] = 32 * 4;
  CHECK(enc->submit(f) == SubmitResult::Accepted);
  VideoPacket p;
  CHECK(enc->receive(&p) && p.keyframe && p.data.size() > 16);
  // Quality 75 maps to QP 17 (the CPU encoder's mapping).
  CHECK(!pak.slices.empty() && pak.slices[0].qp == 17);
  // Options through the device; a codec it does not encode; options against the document.
  Gen6AvcEncoderOptions o = cqp(30);
  o.rows_per_slice = 2;
  UniquePointer<IVideoEncoder> sliced = codec.create_avc_encoder(config(32, 64), o);
  CHECK(sliced);
  EncoderConfig mjpeg = config(32, 32);
  mjpeg.codec = VideoCodec::Mjpeg;
  CHECK(!codec.create_avc_encoder(mjpeg, o));
  o.disable_deblocking_filter_idc = 3;
  CHECK(!codec.create_avc_encoder(config(32, 32), o));
  o = cqp(30);
  o.slice_beta_offset_div2 = 7;
  CHECK(!codec.create_avc_encoder(config(32, 32), o));
  o = cqp(30);
  o.rows_per_slice = 129;
  CHECK(!codec.create_avc_encoder(config(32, 32), o));
  CHECK(!codec.create_encoder(config(2050, 32)));
  CHECK(!codec.create_encoder(config(33, 32)));   // odd width
  EncoderConfig no_rate = config(32, 32);
  no_rate.fps_numerator = 0;
  CHECK(!codec.create_encoder(no_rate));
  CHECK(engine.problems.empty());
}

void test_options() {
  EncoderConfig c = config(64, 64);
  c.quality = 100;
  CHECK(avc_encoder_options(c).rate.qp == 6);
  c.quality = 1;
  CHECK(avc_encoder_options(c).rate.qp == 51);
  c.quality = 0;   // taken as 1
  CHECK(avc_encoder_options(c).rate.qp == 51);
  c.quality = 75;
  CHECK(avc_encoder_options(c).rate.qp == 17 && avc_encoder_options(c).rate.mode == AvcRateMode::Cqp);
  c.keyframe_interval = 0;
  CHECK(avc_encoder_options(c).keyframe_interval == 1);
  c.keyframe_interval = 12;
  CHECK(avc_encoder_options(c).keyframe_interval == 12);
  Gen6AvcEncoderOptions o;
  CHECK(avc_encoder_options_valid(o));
  o.slice_alpha_c0_offset_div2 = -7;
  CHECK(!avc_encoder_options_valid(o));
  o.slice_alpha_c0_offset_div2 = -6;
  o.slice_beta_offset_div2 = 6;
  CHECK(avc_encoder_options_valid(o));
  // 400 bytes per macroblock, the header and 64 KiB, in pages.
  CHECK(avc_coded_buffer_bytes(1, 1) == 4096 + 69632);
  CHECK(avc_coded_buffer_bytes(128, 128) % 4096 == 0 && avc_coded_buffer_bytes(128, 128) >= 4096 + 128ull * 128 * 400 + 65536);
}

// ---------------------------------------------------------------- frame numbers, IDR ids, slices

void test_numbering() {
  DmaArena arena(128 * MiB);
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  Gen6AvcEncoderOptions o = cqp(28);
  o.keyframe_interval = 20;
  o.rows_per_slice = 3;   // 4 rows: slices of 3 and 1
  IntelGen6AvcEncoder enc(arena, engine, config(32, 64), o);
  CHECK(enc.prepare());
  std::vector<Picture> pics;
  for (uint32_t s = 0; s < 21; ++s) pics.emplace_back(32, 64, s % 3);
  std::vector<bool> keys;
  const auto aus = encode_all(enc, pics, &keys);
  CHECK(keys[0] && keys[20]);
  for (size_t i = 1; i < 20; ++i) CHECK(!keys[i]);
  CHECK(pak.slices.size() == 2 && pak.slices[0].mbs == 6 && pak.slices[1].mbs == 2 && pak.slices[1].last && !pak.slices[0].last);
  // Every access unit decodes, in order (frame_num wraps at 16 without a gap).
  H264Decoder dec(arena);
  uint32_t got = 0;
  for (size_t i = 0; i < aus.size(); ++i) {
    CHECK(dec.decode(ConstByteView(aus[i].data(), aus[i].size()), int64_t(i)));
    VideoFrame f;
    while (dec.receive(&f)) ++got;
  }
  dec.flush();
  VideoFrame f;
  while (dec.receive(&f)) ++got;
  CHECK(got == 21);
  // The slice headers read back: frame numbers, IDR ids, first macroblocks, QP.
  H264StreamParser parser(arena);
  for (size_t i = 0; i < aus.size(); ++i) {
    List<H264Slice> slices(arena);
    CHECK(parser.parse(ConstByteView(aus[i].data(), aus[i].size()), &slices));
    CHECK(slices.count() == 2);
    if (slices.count() != 2) continue;
    CHECK(slices[0].header.first_mb == 0 && slices[1].header.first_mb == 6);
    CHECK(slices[0].header.frame_num == static_cast<int>((i % 20) % 16));
    CHECK(slices[0].header.idr() == (i % 20 == 0));
    CHECK(slices[0].header.slice_qp == 28);
    if (i == 0) CHECK(slices[0].header.idr_pic_id == 0);
    if (i == 20) CHECK(slices[0].header.idr_pic_id == 1);
  }
  CHECK(engine.problems.empty());
}

// ---------------------------------------------------------------- rate control against the model's sizes

void test_rate_control() {
  DmaArena arena(128 * MiB);
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  // CBR at a rate far below what QP 10 makes: the first picture is too big and is encoded again at a higher QP.
  Gen6AvcEncoderOptions o;
  o.rate.mode = AvcRateMode::Cbr;
  o.rate.qp = 10;
  o.rate.min_qp = 10;
  o.rate.max_qp = 51;
  o.rate.bitrate = 30 * 2000;   // 2000 bits a picture
  o.rate.buffer_bits = 4000;
  o.rate.initial_fullness = 2000;
  o.rate.max_attempts = 8;
  IntelGen6AvcEncoder enc(arena, engine, config(64, 64), o);
  CHECK(enc.prepare());
  Picture pic(64, 64, 1);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted);
  VideoPacket p;
  CHECK(enc.receive(&p));
  CHECK(enc.reencodes() > 0 && enc.encodes() == enc.reencodes() + 1);
  CHECK(enc.last_qp() > 10 && pak.slices[0].qp == enc.last_qp());
  CHECK(engine.runs == enc.encodes());
  // The packet is the last encode (its slice QP).
  H264StreamParser parser(arena);
  List<H264Slice> slices(arena);
  CHECK(parser.parse(p.data, &slices) && slices.count() == 1 && slices[0].header.slice_qp == static_cast<int>(enc.last_qp()));
  // The hardware's suggestion is the step: one re-encode at QP + 9.
  FakeIntelGen6Mfx engine2(arena);
  FakeIntelGen6Pak pak2(engine2);
  pak2.suggest_qp = 9;
  IntelGen6AvcEncoder enc2(arena, engine2, config(64, 64), o);
  CHECK(enc2.prepare());
  CHECK(enc2.submit(pic.frame()) == SubmitResult::Accepted);
  CHECK(enc2.receive(&p));
  CHECK(enc2.encodes() >= 2 && pak2.slices[0].qp >= 19);
  CHECK(engine2.batches.size() == enc2.encodes());
  // VBR with room to spare: never re-encoded.
  FakeIntelGen6Mfx engine3(arena);
  FakeIntelGen6Pak pak3(engine3);
  o.rate.mode = AvcRateMode::Vbr;
  o.rate.bitrate = 30 * 1000000;
  o.rate.buffer_bits = 0;
  o.rate.initial_fullness = 0;
  IntelGen6AvcEncoder enc3(arena, engine3, config(64, 64), o);
  CHECK(enc3.prepare());
  for (int i = 0; i < 3; ++i) {
    CHECK(enc3.submit(pic.frame()) == SubmitResult::Accepted);
    CHECK(enc3.receive(&p));
  }
  CHECK(enc3.reencodes() == 0 && enc3.encodes() == 3);
  // A bitrate beyond every level: no session.
  o.rate.bitrate = 300000000;
  IntelGen6AvcEncoder too_fast(arena, engine3, config(64, 64), o);
  CHECK(!too_fast.prepare());
  CHECK(engine.problems.empty() && engine2.problems.empty() && engine3.problems.empty());
}

// ---------------------------------------------------------------- CABAC: the commands (the model writes the headers only)

void test_cabac_commands() {
  DmaArena arena(128 * MiB);
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  pak.headers_only = true;
  Gen6AvcEncoderOptions o = cqp(26);
  o.cabac = true;
  IntelGen6AvcEncoder enc(arena, engine, config(32, 32), o);
  CHECK(enc.prepare());
  Picture pic(32, 32, 0);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted);
  VideoPacket p;
  CHECK(enc.receive(&p));
  CHECK(pak.cabac);
  // The 5.2 order of the first-level batch.
  const std::vector<uint32_t> want = {0x1300,
                                      mfx::kPipeModeSelect >> 16,
                                      mfx::kSurfaceState >> 16,
                                      mfx::kPipeBufAddrState >> 16,
                                      mfx::kIndObjBaseAddrState >> 16,
                                      mfx::kBspBufBaseAddrState >> 16,
                                      mfx::kAvcImgState >> 16,
                                      mfx::kAvcQmState >> 16,
                                      mfx::kAvcFqmState >> 16,
                                      mfx::kAvcDirectModeState >> 16,
                                      0x1880};
  CHECK(pak.first_level_opcodes == want);
  H264StreamParser parser(arena);
  List<H264Slice> slices(arena);
  std::vector<uint8_t> au(p.data.data(), p.data.data() + p.data.size());
  CHECK(parser.parse(ConstByteView(au.data(), au.size()), &slices) && slices.count() == 1);
  if (slices.count() == 1) {
    const h264::Sps* sps = parser.sps_for(slices[0].header);
    const h264::Pps* pps = parser.pps_for(slices[0].header);
    CHECK(sps != nullptr && sps->profile_idc == 77);
    CHECK(pps != nullptr && pps->cabac);
  }
  CHECK(engine.problems.empty());
}

// ---------------------------------------------------------------- failures

void test_failures() {
  DmaArena arena(128 * MiB);
  // Every allocation of prepare() failing in turn: no session, and nothing left bound.
  {
    FakeIntelGen6Mfx engine(arena);
    int n = 0;
    for (;; ++n) {
      engine.fail_allocations_after = n;
      IntelGen6AvcEncoder enc(arena, engine, config(32, 32), cqp(26));
      const bool ok = enc.prepare();
      engine.fail_allocations_after = -1;
      if (ok) break;
      CHECK(engine.live() == 0);
    }
    CHECK(n >= 10);
    CHECK(engine.live() == 0);
  }
  // Heap allocations failing in prepare(): no session.
  {
    FakeIntelGen6Mfx engine(arena);
    for (uint32_t n = 0; n < 6; ++n) {
      arena.fail_after(n);
      IntelGen6AvcEncoder enc(arena, engine, config(32, 32), cqp(26));
      CHECK(!enc.prepare());
      arena.clear_failures();
    }
  }
  FakeIntelGen6Mfx engine(arena);
  FakeIntelGen6Pak pak(engine);
  Gen6AvcEncoderOptions o = cqp(26);
  o.keyframe_interval = 10;
  IntelGen6AvcEncoder enc(arena, engine, config(32, 32), o);
  // Before prepare(): refused.
  Picture pic(32, 32, 0);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::NotPrepared);
  CHECK(enc.prepare());
  VideoPacket p;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p) && p.keyframe);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p) && !p.keyframe);
  // A hung batch (the engine path recovered it), then a failed request: refused, and the next picture is an IDR picture again.
  engine.hang_runs = 1;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Run);
  CHECK(!enc.receive(&p));
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p) && p.keyframe);
  engine.fail_runs = 1;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Run);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p) && p.keyframe);
  CHECK(nal_types(std::vector<uint8_t>(p.data.data(), p.data.data() + p.data.size()))[0] == 7);
  // A status block that says nothing was written, or more than the buffer holds; a bitstream without a start code.
  pak.frame_bytes_override = 0;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Status);
  pak.frame_bytes_override = int64_t{1} << 30;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Status);
  pak.frame_bytes_override = -1;
  pak.break_start_code = true;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Bitstream);
  pak.break_start_code = false;
  // A batch the model never ran: the status block stays zero.
  engine.on_batch = nullptr;
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::Status);
  engine.on_batch = [&](const std::vector<uint32_t>& w) { pak.run(w); };
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p));
  // A frame of another size, or with a missing plane.
  Picture other(32, 48, 0);
  CHECK(enc.submit(other.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::BadFrame);
  VideoFrame broken = pic.frame();
  broken.plane[2] = nullptr;
  CHECK(enc.submit(broken) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::BadFrame);
  // No memory for the I420 copy of a BGRA frame is not reached: the copy is allocated in prepare(). The engine unusable, then stale.
  engine.set_usable(false);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::EngineGone);
  engine.set_usable(true);
  CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted && enc.receive(&p));
  engine.new_generation();
  CHECK(enc.submit(pic.frame()) == SubmitResult::Invalid && enc.last_failure() == Gen6AvcEncodeFailure::EngineGone);
  const VideoCodecStatistics st = enc.statistics();
  CHECK(st.errors == 11 && st.packets == 6 && st.frames == 12);
  CHECK(enc.last_failure() == Gen6AvcEncodeFailure::EngineGone);
  // A session on an unusable engine does not start.
  engine.set_usable(false);
  IntelGen6AvcEncoder late(arena, engine, config(32, 32), cqp(26));
  CHECK(!late.prepare());
  engine.set_usable(true);
  // A configuration that is not H.264, or not a frame rate.
  EncoderConfig c = config(32, 32);
  c.codec = VideoCodec::Mjpeg;
  IntelGen6AvcEncoder mjpeg(arena, engine, c, cqp(26));
  CHECK(!mjpeg.prepare());
  c = config(32, 32);
  c.fps_denominator = 0;
  IntelGen6AvcEncoder no_fps(arena, engine, c, cqp(26));
  CHECK(!no_fps.prepare());
  // CBR without a bitrate.
  Gen6AvcEncoderOptions cbr;
  cbr.rate.mode = AvcRateMode::Cbr;
  IntelGen6AvcEncoder no_rate(arena, engine, config(32, 32), cbr);
  CHECK(!no_rate.prepare());
  for (const std::string& s : engine.problems) printf("  model: %s\n", s.c_str());
}

// Sessions share nothing: two of them on two threads, each on its own engine model, at once.
void test_two_threads() {
  bool ok[2] = {false, false};
  auto work = [&](int index) {
    DmaArena arena(128 * MiB);
    FakeIntelGen6Mfx engine(arena);
    FakeIntelGen6Pak pak(engine);
    Gen6AvcEncoderOptions o = cqp(20 + 6 * static_cast<uint32_t>(index));
    o.rows_per_slice = 1;
    IntelGen6AvcEncoder enc(arena, engine, config(48, 32), o);
    bool good = enc.prepare();
    H264Decoder dec(arena);
    for (uint32_t i = 0; i < 4 && good; ++i) {
      Picture pic(48, 32, i);
      VideoPacket p;
      good = enc.submit(pic.frame(i)) == SubmitResult::Accepted && enc.receive(&p) && dec.decode(p.data, i);
      VideoFrame f;
      dec.flush();
      good = good && dec.receive(&f) && psnr(f.plane[0], f.stride[0], pic.y.data(), 48, 48, 32) > 28.0;
    }
    ok[index] = good && engine.problems.empty();
  };
  std::thread a(work, 0), b(work, 1);
  a.join();
  b.join();
  CHECK(ok[0] && ok[1]);
}

void test_no_leaks() {
  DmaArena arena(64 * MiB);
  {
    FakeIntelGen6Mfx engine(arena);
    FakeIntelGen6Pak pak(engine);
    IntelGen6AvcEncoder enc(arena, engine, config(48, 32), cqp(30));
    CHECK(enc.prepare());
    Picture pic(48, 32, 2);
    CHECK(enc.submit(pic.frame()) == SubmitResult::Accepted);
    CHECK(engine.live() > 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_options();
  test_exact_reconstruction();
  test_cropped_and_filtered();
  test_bgra_input_and_device();
  test_numbering();
  test_rate_control();
  test_cabac_commands();
  test_failures();
  test_two_threads();
  test_no_leaks();
  if (g_failed != 0) {
    printf("IntelGen6EncodeSessionTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6EncodeSessionTest: all passed\n");
  return 0;
}
