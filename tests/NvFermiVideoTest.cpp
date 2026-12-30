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

// NvFermiVideoCodec and its sessions (status file L2) on a driving NvFermiDevice whose video engines run (FakeFermiEngines), with the
// engines' method interface modelled by FakeNvFermiVp.hpp:
//  - what is offered: VP4 with and without the vuc files (one missing, one refused), VP5 without them, no video engines at all;
//  - MPEG-2 (tests/data streams of frames with I, P and B pictures, and of field pictures in both orders): every picture goes to the
//    engines in order (BSP, host acquire, VP, host acquire, PPP), the reference slots are the anchors the CPU decoder names, and every
//    frame comes out in display order with the pixels the model's PPP wrote (block linear, one field per layer) read back exactly;
//  - H.264 (a CAVLC stream): every access unit decoded on the engines, references named from the decoded picture buffer, frames out;
//  - the engine alone: setup on the right subchannels, bitstream growth, refusals, the session limit, every buffer given back;
//  - failures: a stage that loses its semaphore and a host that never runs (the engine is lost), a firmware error status and a missing
//    BSP status (the picture fails, the engine goes on), a BAR1 window that maps nothing, a detach with sessions open.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "FakeNvFermi3d.hpp"
#include "FakeNvFermiVp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideoSessions.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBar1Window;
using nvfermitest::FakeFermiBoard;
using nvfermitest::FakeFermiVp;

namespace {

std::vector<uint8_t> pattern(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// A vuc image (Video.md 2): `length` bytes of code, then a run of one repeated word up to `size`.
std::vector<uint8_t> vuc(uint32_t size, uint32_t length) {
  std::vector<uint8_t> f(size);
  for (uint32_t at = 0; at < size; at += 4) {
    const uint32_t w = at < length ? 0x1000 + at : 0xdeadbeef;
    for (uint32_t k = 0; k < 4; ++k) f[at + k] = static_cast<uint8_t>(w >> (8 * k));
  }
  return f;
}

struct Firmware {
  // NVIDIA's video images (8.5) are named by chipset (nouveau/nvXX_fuc084...).
  explicit Firmware(uint16_t chipset) {
    char prefix[32];
    snprintf(prefix, sizeof prefix, "nouveau/nv%02x_fuc", chipset);
    const char* const suffix[4] = {"084", "085d", "085c", "086"};
    for (uint32_t i = 0; i < 4; ++i) names[i] = std::string(prefix) + suffix[i];
    const std::vector<uint8_t>* bytes[4] = {&vld, &pdec_data, &pdec_code, &ppp};
    for (uint32_t i = 0; i < 4; ++i) images[i] = {StringView(names[i].c_str()), view(*bytes[i])};
    images[4] = {StringView("nouveau/vuc-mpeg12-0"), view(mpeg)};
    images[5] = {StringView("nouveau/vuc-h264-0"), view(h264)};
    images[6] = {StringView("nouveau/vuc-h264-0"), view(bad_h264)};
    for (uint32_t i = 0; i < 5; ++i) refused[i] = images[i];
    refused[5] = images[6];
  }
  Firmware(const Firmware&) = delete;
  std::string names[4];
  std::vector<uint8_t> vld = pattern(0x300, 0x10), pdec_data = pattern(0x80, 0x20), pdec_code = pattern(0x200, 0x30), ppp = pattern(0x180, 0x40);
  std::vector<uint8_t> mpeg = vuc(0x600, 0x5e0), h264 = vuc(0x600, 0x570), bad_h264 = vuc(0x600, 0x580);
  driver::MemoryFirmwareSource::Image images[7];
  driver::MemoryFirmwareSource::Image refused[6];   // the good engine images, MPEG's vuc, then the refused H.264 one
  driver::MemoryFirmwareSource all{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 6)};
  driver::MemoryFirmwareSource no_vuc{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
  driver::MemoryFirmwareSource mpeg_only{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 5)};
  driver::MemoryFirmwareSource none{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  driver::MemoryFirmwareSource bad{ArrayView<const driver::MemoryFirmwareSource::Image>(refused, 6)};
};

NvFermiVdConfig vd_config(driver::IFirmwareSource* firmware) {
  NvFermiVdConfig c;
  c.bar1_start = kNvfBar1Window + kNvfScanoutBytes;
  c.bar1_bytes = 32ull << 20;
  c.wait_us = 50'000;
  c.firmware = firmware;
  return c;
}

struct Rig {
  explicit Rig(uint16_t chipset = 0xc0, uint16_t device_id = 0x06c0, bool video = true) : board(chipset, device_id), firmware(chipset) {
    board.with_engines();
    board.host.device = &device;
    config = board.device_config();
    config.firmware = video ? &firmware.all : &firmware.none;
    vp.install();
  }
  [[nodiscard]] bool start() {
    if (device.start(config) != NvFermiStatus::Ok) return false;
    vram_before = device.vram_in_use();
    return true;
  }
  FakeFermiBoard board;
  NvFermiDevice device{board.arena, board.bar0, board.time};
  Firmware firmware;
  NvFermiDeviceConfig config;
  FakeFermiVp vp{board};
  FakeFermiBar1Window window{board, device};
  NvFermiVideoCodec codec{board.arena, device, window};
  uint64_t vram_before = 0;
};

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path, "rb");
  if (f == nullptr) {
    printf("cannot open %s\n", path);
    return data;
  }
  uint8_t buffer[4096];
  size_t n = 0;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

// ---- What is offered ----

void offers() {
  {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.device.engines_up().video == 7);
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    CHECK(rig.codec.initialize() && strcmp(rig.codec.status(), "ready") == 0);
    const VideoCodecInfo& info = rig.codec.info();
    CHECK(info.hardware_engine && info.accelerated);
    CHECK(info.decode_codecs == (codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264)));
    CHECK(info.accelerated_decode_codecs == info.decode_codecs && info.encode_codecs == 0);
    CHECK(info.max_width == 2048 && info.max_height == 2048);
    CHECK(rig.codec.generation() == NvFermiVideo::Vp4);
    CHECK(rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2) == (0x2e0u << 16 | 0x300));
    CHECK(rig.codec.ucode_sizes(NvFermiVpCodec::H264) == (0x370u << 16 | 0x200));
    CHECK(rig.codec.ucode(NvFermiVpCodec::H264).size() == 0x600);
    CHECK(!rig.codec.codec_ready(NvFermiVpCodec::Vc1));   // (no vuc-vc1-0 here: NvFermiVc1Test has it)
    DecoderConfig c;
    c.codec = VideoCodec::Vc1;
    CHECK(!rig.codec.create_decoder(c));
    c.codec = VideoCodec::Mpeg2;
    c.output = PixelFormat::P010;
    CHECK(!rig.codec.create_decoder(c));
    c.output = PixelFormat::I420;
    CHECK(rig.codec.create_decoder(c));
    EncoderConfig e;
    e.codec = VideoCodec::H264;
    CHECK(!rig.codec.create_encoder(e));
    CHECK(strcmp(rig.codec.name(), "NVIDIA Fermi video decoder") == 0 && rig.codec.gpu_memory_bytes() == rig.device.vram_bytes());
  }
  {
    // VP4 without the vuc files: nothing to offer.
    Rig rig;
    CHECK(rig.start());
    CHECK(!rig.codec.initialize(vd_config(&rig.firmware.no_vuc)));
    CHECK(rig.codec.info().decode_codecs == 0 && rig.codec.info().hardware_engine && !rig.codec.info().accelerated);
    DecoderConfig c;
    c.codec = VideoCodec::H264;
    CHECK(!rig.codec.create_decoder(c));
    CHECK(!rig.codec.initialize(vd_config(nullptr)));
  }
  {
    // One file missing, one refused by its checks.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.mpeg_only)));
    CHECK(rig.codec.info().decode_codecs == codec_mask(VideoCodec::Mpeg2));
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.bad)));
    CHECK(rig.codec.info().decode_codecs == codec_mask(VideoCodec::Mpeg2) && !rig.codec.codec_ready(NvFermiVpCodec::H264));
  }
  {
    // VP5 (GF119) carries its microcode: no vuc needed, none uploaded.
    Rig rig(0xd9, 0x1040);
    CHECK(rig.start());
    CHECK(rig.device.chip().video == NvFermiVideo::Vp5);
    if (rig.device.engines_up().video == 7) {
      CHECK(rig.codec.initialize(vd_config(nullptr)));
      CHECK(rig.codec.info().decode_codecs == (codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1)));
      CHECK(rig.codec.codec_ready(NvFermiVpCodec::Vc1));
      CHECK(rig.codec.ucode(NvFermiVpCodec::H264).empty() && rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2) == 0);
      CHECK(rig.codec.info().max_width == 4032 && rig.codec.info().max_height == 4080);
    } else {
      printf("GF119 board: video engines not up (%u)\n", rig.device.engines_up().video);
      CHECK(false);
    }
  }
  {
    // No video engines (no NVIDIA video firmware).
    Rig rig(0xc0, 0x06c0, false);
    CHECK(rig.start());
    CHECK(rig.device.engines_up().video == 0);
    CHECK(!rig.codec.initialize(vd_config(&rig.firmware.all)));
    CHECK(rig.codec.info().decode_codecs == 0);
  }
  {
    // A BAR1 range that is not page aligned.
    Rig rig;
    CHECK(rig.start());
    NvFermiVdConfig c = vd_config(&rig.firmware.all);
    c.bar1_start += 100;
    CHECK(!rig.codec.initialize(c));
    c = vd_config(&rig.firmware.all);
    c.wait_us = 0;
    CHECK(!rig.codec.initialize(c));
    c = vd_config(&rig.firmware.all);
    c.max_sessions = kNvfVdMaxSessions + 1;
    CHECK(!rig.codec.initialize(c));
    c.max_sessions = 0;
    CHECK(!rig.codec.initialize(c));
  }
}

// ---- MPEG-2 ----

struct Mpeg2Picture {
  uint32_t tag = 0;
  int type = 0, temporal_reference = 0, structure = 3, gop = 0;
  uint64_t start = 0;   // offset of the picture start code
};

// The pictures of an elementary stream in coding order, each with the tag the model computes (the sum of its slices' bytes, start
// codes included, mod 256).
std::vector<Mpeg2Picture> mpeg2_pictures(const std::vector<uint8_t>& s) {
  std::vector<Mpeg2Picture> pictures;
  int gop = 0;
  bool in_picture = false;
  uint32_t sum = 0;
  bool in_slice = false;
  for (uint64_t i = 0; i + 3 < s.size(); ++i) {
    if (!(s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1)) {
      if (in_slice) sum += s[i];
      continue;
    }
    const uint8_t code = s[i + 3];
    const bool slice = code >= 0x01 && code <= 0xaf;
    if (slice) {
      in_slice = true;
      sum += 1;   // (0 + 0 + 1; the code byte is added by the loop)
      i += 2;
      continue;
    }
    in_slice = false;
    if (code == 0x00 || code == 0xb3 || code == 0xb7 || code == 0xb8) {
      if (in_picture) pictures.back().tag = sum & 0xff;
      in_picture = false;
    }
    if (code == 0xb8) ++gop;
    if (code == 0x00) {
      Mpeg2Picture p;
      p.start = i;
      p.temporal_reference = (s[i + 4] << 2) | (s[i + 5] >> 6);
      p.type = (s[i + 5] >> 3) & 7;
      p.gop = gop;
      pictures.push_back(p);
      in_picture = true;
      sum = 0;
    }
    if (code == 0xb5 && in_picture && (s[i + 4] >> 4) == 8) pictures.back().structure = s[i + 6] & 3;   // picture coding extension
    i += 3;
  }
  if (in_picture) {
    uint32_t tail = sum;
    if (in_slice) {
      for (uint64_t k = s.size() - 3; k < s.size(); ++k) tail += s[k];
    }
    pictures.back().tag = tail & 0xff;
  }
  return pictures;
}

struct Frame {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
};

Frame copy_frame(const VideoFrame& f) {
  Frame out;
  out.width = f.format.width;
  out.height = f.format.height;
  for (uint32_t row = 0; row < out.height; ++row) out.y.insert(out.y.end(), f.plane[0] + uint64_t{row} * f.stride[0], f.plane[0] + uint64_t{row} * f.stride[0] + out.width);
  for (uint32_t row = 0; row < (out.height + 1) / 2; ++row) {
    out.u.insert(out.u.end(), f.plane[1] + uint64_t{row} * f.stride[1], f.plane[1] + uint64_t{row} * f.stride[1] + (out.width + 1) / 2);
    out.v.insert(out.v.end(), f.plane[2] + uint64_t{row} * f.stride[2], f.plane[2] + uint64_t{row} * f.stride[2] + (out.width + 1) / 2);
  }
  return out;
}

// Feeds a stream picture by picture, taking out what is ready.
template <class Decoder>
void feed(Decoder& d, const std::vector<uint8_t>& s, const std::vector<uint64_t>& cuts, std::vector<Frame>* frames, uint32_t* refused) {
  for (size_t k = 0; k < cuts.size(); ++k) {
    const uint64_t a = cuts[k], b = k + 1 < cuts.size() ? cuts[k + 1] : s.size();
    VideoPacket p;
    p.data = ConstByteView(s.data() + a, b - a);
    p.pts_us = static_cast<int64_t>(k);
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = d.submit(p);
      if (r == SubmitResult::Accepted) break;
      if (r == SubmitResult::Invalid) {
        ++*refused;
        break;
      }
      VideoFrame f;
      while (d.receive(&f)) frames->push_back(copy_frame(f));
    }
    VideoFrame f;
    while (d.receive(&f)) frames->push_back(copy_frame(f));
  }
  d.flush();
  VideoFrame f;
  while (d.receive(&f)) frames->push_back(copy_frame(f));
}

bool frame_has_tag(const Frame& f, uint32_t tag, int parity = -1) {
  for (uint32_t y = 0; y < f.height; ++y) {
    if (parity >= 0 && static_cast<int>(y & 1) != parity) continue;
    for (uint32_t x = 0; x < f.width; ++x) {
      if (f.y[uint64_t{y} * f.width + x] != static_cast<uint8_t>(tag + x + 3 * y)) return false;
    }
  }
  const uint32_t cw = (f.width + 1) / 2;
  for (uint32_t y = 0; y < (f.height + 1) / 2; ++y) {
    if (parity >= 0 && static_cast<int>(y & 1) != parity) continue;
    for (uint32_t x = 0; x < cw; ++x) {
      if (f.u[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 2 + x) || f.v[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 3 + y)) return false;
    }
  }
  return true;
}

uint32_t null_slot_address(const NvFermiVdEngine& e) {
  return static_cast<uint32_t>((e.ref_va() + e.layout().slot_offset(e.layout().null_slot())) >> 8);
}

void mpeg2_frames() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  const std::vector<uint8_t> s = read_file("tests/data/mpeg2_ibp.m2v");
  CHECK(!s.empty());
  const std::vector<Mpeg2Picture> pictures = mpeg2_pictures(s);
  CHECK(pictures.size() >= 6);
  std::vector<uint64_t> cuts{0};
  for (size_t k = 1; k < pictures.size(); ++k) cuts.push_back(pictures[k].start);
  DecoderConfig c;
  c.codec = VideoCodec::Mpeg2;
  c.output = PixelFormat::I420;
  UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
  CHECK(d && d->codec() == VideoCodec::Mpeg2);
  if (!d) return;
  NvFermiMpeg12Decoder& m = static_cast<NvFermiMpeg12Decoder&>(*d);
  std::vector<Frame> frames;
  uint32_t refused = 0;
  feed(m, s, cuts, &frames, &refused);
  CHECK(refused == 0);
  CHECK(m.pictures_decoded() == pictures.size() && m.pictures_failed() == 0);
  CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0);
  CHECK(rig.vp.bsp_runs == pictures.size() && rig.vp.vp_runs == pictures.size() && rig.vp.ppp_runs == pictures.size());
  CHECK(rig.vp.acquires == 2 * pictures.size());
  CHECK(rig.vp.runs.size() == pictures.size());
  // Setup (Video.md 3): the three objects and the MPEG codec numbers.
  const uint32_t ch = m.engine().channel();
  CHECK(rig.vp.bound(ch, 5) == kNvfObjectBsp && rig.vp.bound(ch, 6) == kNvfObjectVp && rig.vp.bound(ch, 7) == kNvfObjectPpp);
  CHECK(rig.vp.codec(ch, 5) == 1 && rig.vp.codec(ch, 6) == 1 && rig.vp.codec(ch, 7) == 3);
  // The references of every picture: an I picture none, a P picture the anchor before it, a B picture both anchors.
  const uint32_t null_slot = null_slot_address(m.engine());
  uint32_t older = null_slot, newer = null_slot;
  for (size_t k = 0; k < pictures.size() && k < rig.vp.runs.size(); ++k) {
    const nvfermitest::FakeFermiVpRun& r = rig.vp.runs[k];
    CHECK(r.tag == pictures[k].tag && r.sequence == k + 1);
    if (pictures[k].type == 1) CHECK(r.refs[0] == null_slot && r.refs[1] == null_slot);
    if (pictures[k].type == 2) CHECK(r.refs[0] == newer && r.refs[1] == newer);
    if (pictures[k].type == 3) CHECK(r.refs[0] == older && r.refs[1] == newer);
    CHECK(r.target != null_slot && r.target != older && r.target != newer);
    if (pictures[k].type != 3) {
      older = newer;
      newer = r.target;
    }
  }
  // Display order: by GOP, then temporal reference.
  std::vector<Mpeg2Picture> display = pictures;
  std::stable_sort(display.begin(), display.end(), [](const Mpeg2Picture& a, const Mpeg2Picture& b) {
    return a.gop != b.gop ? a.gop < b.gop : a.temporal_reference < b.temporal_reference;
  });
  CHECK(frames.size() == pictures.size());
  for (size_t k = 0; k < frames.size() && k < display.size(); ++k) {
    CHECK(frames[k].width == 96 && frames[k].height == 64);
    CHECK(frame_has_tag(frames[k], display[k].tag));
  }
  CHECK(d->statistics().frames == frames.size() && d->statistics().errors == 0 && d->statistics().packets == cuts.size());
  CHECK(d->output_format().width == 96 && d->output_format().pixel_format == PixelFormat::I420);
  d.reset();
  CHECK(rig.device.vram_in_use() == rig.vram_before);
}

void mpeg2_fields() {
  for (const char* name : {"tests/data/mpeg2_syn_fields.m2v", "tests/data/mpeg2_syn_fields_bff.m2v"}) {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    const std::vector<uint8_t> s = read_file(name);
    const std::vector<Mpeg2Picture> pictures = mpeg2_pictures(s);
    CHECK(pictures.size() >= 4 && pictures[0].structure != 3);
    std::vector<uint64_t> cuts{0};
    for (size_t k = 1; k < pictures.size(); ++k) cuts.push_back(pictures[k].start);
    DecoderConfig c;
    c.codec = VideoCodec::Mpeg2;
    c.output = PixelFormat::I420;
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
    if (!d) {
      CHECK(false);
      continue;
    }
    NvFermiMpeg12Decoder& m = static_cast<NvFermiMpeg12Decoder&>(*d);
    std::vector<Frame> frames;
    uint32_t refused = 0;
    feed(m, s, cuts, &frames, &refused);
    CHECK(refused == 0 && m.pictures_failed() == 0 && m.pictures_decoded() == pictures.size());
    CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0);
    // Each second field goes into its first field's slot.
    for (size_t k = 1; k < rig.vp.runs.size(); k += 2) CHECK(rig.vp.runs[k].target == rig.vp.runs[k - 1].target);
    // Every frame has the first field's lines from the first field's picture and the second's from the second (by display order of
    // the frames: the field pairs sorted as the stream's frames).
    CHECK(frames.size() * 2 == pictures.size());
    std::vector<std::pair<Mpeg2Picture, Mpeg2Picture>> pairs;
    for (size_t k = 0; k + 1 < pictures.size(); k += 2) pairs.push_back({pictures[k], pictures[k + 1]});
    std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) {
      return a.first.gop != b.first.gop ? a.first.gop < b.first.gop : a.first.temporal_reference < b.first.temporal_reference;
    });
    for (size_t k = 0; k < frames.size() && k < pairs.size(); ++k) {
      const Mpeg2Picture& first = pairs[k].first;
      const Mpeg2Picture& second = pairs[k].second;
      const int first_parity = first.structure == 1 ? 0 : 1;
      CHECK(frame_has_tag(frames[k], first.tag, first_parity));
      CHECK(frame_has_tag(frames[k], second.tag, 1 - first_parity));
    }
  }
}

// ---- H.264 ----

// Splits an Annex B stream into access units: a new one at a slice whose first_mb_in_slice is 0 (its first bit set) or at a parameter
// set after a slice.
std::vector<uint64_t> h264_units(const std::vector<uint8_t>& s, std::vector<uint32_t>* tags) {
  std::vector<uint64_t> cuts;
  std::vector<uint64_t> starts;   // start code positions (first 0 of 00 00 01)
  for (uint64_t i = 0; i + 3 < s.size(); ++i) {
    if (s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1) {
      starts.push_back(i);
      i += 2;
    }
  }
  bool have_slice = false;
  uint32_t tag = 0;
  for (size_t k = 0; k < starts.size(); ++k) {
    const uint64_t nal = starts[k] + 3;
    const uint64_t end = k + 1 < starts.size() ? starts[k + 1] : s.size();
    const uint8_t type = s[nal] & 0x1f;
    const bool slice = type == 1 || type == 5;
    uint64_t cut = starts[k];
    if (cut > 0 && s[cut - 1] == 0) --cut;   // (a four-byte start code)
    if ((slice && (s[nal + 1] & 0x80) != 0 && have_slice) || (!slice && have_slice)) {
      tags->push_back(tag & 0xff);
      cuts.push_back(cut);
      have_slice = false;
      tag = 0;
    }
    if (cuts.empty()) cuts.push_back(0);
    if (slice) {
      have_slice = true;
      tag += 1;   // the start code the session adds
      for (uint64_t i = nal; i < end; ++i) tag += s[i];
    }
  }
  if (have_slice) tags->push_back(tag & 0xff);
  return cuts;
}

void h264_stream() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  const std::vector<uint8_t> s = read_file("tests/data/h264_cavlc.h264");
  std::vector<uint32_t> tags;
  const std::vector<uint64_t> cuts = h264_units(s, &tags);
  CHECK(tags.size() >= 2);
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
  CHECK(d && d->codec() == VideoCodec::H264);
  if (!d) return;
  NvFermiH264Decoder& h = static_cast<NvFermiH264Decoder&>(*d);
  std::vector<Frame> frames;
  uint32_t refused = 0;
  feed(h, s, cuts, &frames, &refused);
  CHECK(refused == 0);
  CHECK(h.pictures_decoded() == tags.size());
  CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0 && rig.vp.runs.size() == tags.size());
  const uint32_t ch = h.engine().channel();
  CHECK(rig.vp.codec(ch, 5) == 3 && rig.vp.codec(ch, 6) == 3 && rig.vp.codec(ch, 7) == 3);
  // The tags in decoding order (the zero bytes between units are not slice data, so the tags must match exactly).
  std::vector<uint32_t> decoded;
  for (const auto& r : rig.vp.runs) decoded.push_back(r.tag);
  CHECK(decoded == tags);
  // References: the first picture (IDR) none; every later one names, first, a slot decoded before it.
  const uint32_t null_slot = null_slot_address(h.engine());
  for (size_t k = 0; k < rig.vp.runs.size(); ++k) {
    const auto& r = rig.vp.runs[k];
    CHECK(r.slices >= 1);
    if (k == 0) {
      CHECK(r.refs[0] == null_slot);
      continue;
    }
    bool earlier = false;
    for (size_t j = 0; j < k; ++j) earlier |= rig.vp.runs[j].target == r.refs[0];
    CHECK(earlier || r.refs[0] == null_slot);
  }
  // Every frame came out with its picture's pixels (a baseline stream: display order is decoding order).
  CHECK(frames.size() == tags.size());
  const VideoFormat f = d->output_format();
  CHECK(f.width > 0 && f.height > 0);
  for (size_t k = 0; k < frames.size() && k < tags.size(); ++k) CHECK(frame_has_tag(frames[k], tags[k]));
  d.reset();
  CHECK(rig.device.vram_in_use() == rig.vram_before);
}

// ---- The engine alone ----

void engine_alone() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  const ConstByteView ucode = rig.codec.ucode(NvFermiVpCodec::H264);
  const uint32_t sizes = rig.codec.ucode_sizes(NvFermiVpCodec::H264);
  {
    NvFermiVdEngine e(rig.codec.shared());
    CHECK(!e.is_open());
    // Refusals before anything is made: a size beyond VP4, no microcode on VP4.
    CHECK(!e.open(NvFermiVpCodec::H264, 4096, 2048, 4, ucode, sizes) && e.failure() == NvFermiVdFailure::Unsupported);
    CHECK(!e.open(NvFermiVpCodec::H264, 64, 64, 4, ConstByteView(), 0) && e.failure() == NvFermiVdFailure::Unsupported);
    CHECK(rig.device.vram_in_use() == rig.vram_before);
    CHECK(e.open(NvFermiVpCodec::H264, 64, 64, 2, ucode, sizes));
    CHECK(e.is_open() && e.layout().max_references == 2 && e.bitstream_bytes() == (1u << 20));
    // A picture without its parameters is refused, the engine stays usable.
    NvFermiVdPicture bad;
    std::vector<uint8_t> slice = pattern(100, 3);
    const ConstByteView one[1] = {view(slice)};
    bad.slices = ArrayView<const ConstByteView>(one, 1);
    CHECK(!e.decode(bad) && e.failure() == NvFermiVdFailure::BadArgument && !e.lost());
    uint8_t row[64];
    CHECK(!e.read_row(0, 0, 0, ByteView(row, 64)));   // nothing decoded yet
    // A slice of 1.5 MiB grows the bitstream buffers to 2 MiB and is decoded.
    std::vector<uint8_t> big = pattern(3u << 19, 9);
    const ConstByteView large[1] = {view(big)};
    NvFermiVpH264Picture p;
    NvFermiVdPicture job;
    job.slices = ArrayView<const ConstByteView>(large, 1);
    job.add_start_codes = true;
    job.h264 = &p;
    job.target_slot = 1;
    CHECK(e.decode(job));
    CHECK(e.bitstream_bytes() == (2u << 20) && e.sequence() == 1 && e.last_status().vp_done && e.last_status().bsp_done);
    uint32_t sum = 1;
    for (uint8_t b : big) sum += b;
    CHECK(rig.vp.runs.size() == 1 && rig.vp.runs[0].tag == (sum & 0xff));
    // The model's VP4 microcode words (Video.md 2).
    CHECK(e.read_row(0, 5, 3, ByteView(row, 10)) && row[0] == static_cast<uint8_t>(sum + 3 + 15) && row[9] == static_cast<uint8_t>(sum + 12 + 15));
    CHECK(e.read_row(1, 3, 2, ByteView(row, 4)) && row[0] == static_cast<uint8_t>(sum * 2 + 1) && row[1] == static_cast<uint8_t>(sum * 3 + 3));
    // Rows and columns outside the picture.
    CHECK(!e.read_row(0, 64, 0, ByteView(row, 1)) && !e.read_row(1, 32, 0, ByteView(row, 1)) && !e.read_row(0, 0, 60, ByteView(row, 8)));
    CHECK(!e.read_row(2, 0, 0, ByteView(row, 1)));
    // A target beyond the slots is refused by the builders.
    job.target_slot = 5;
    CHECK(!e.decode(job) && e.failure() == NvFermiVdFailure::BadArgument && !e.lost());
    e.close();
    CHECK(!e.is_open() && rig.device.vram_in_use() == rig.vram_before);
    CHECK(!e.decode(job) && e.failure() == NvFermiVdFailure::NotOpen);
  }
  {
    // At most `max_sessions` engines open at once (two here: the model's 64 MiB of VRAM holds four).
    NvFermiVdConfig two = vd_config(&rig.firmware.all);
    two.max_sessions = 2;
    CHECK(rig.codec.initialize(two));
    std::vector<UniquePointer<NvFermiVdEngine>> engines;
    for (uint32_t i = 0; i < 2; ++i) {
      engines.push_back(UniquePointer<NvFermiVdEngine>::make(rig.board.arena, rig.codec.shared()));
      CHECK(engines.back()->open(NvFermiVpCodec::Mpeg2, 32, 32, 2, rig.codec.ucode(NvFermiVpCodec::Mpeg2), rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2)));
    }
    NvFermiVdEngine extra(rig.codec.shared());
    CHECK(!extra.open(NvFermiVpCodec::Mpeg2, 32, 32, 2, rig.codec.ucode(NvFermiVpCodec::Mpeg2), rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2)));
    CHECK(extra.failure() == NvFermiVdFailure::OutOfMemory);
    engines.pop_back();
    CHECK(extra.open(NvFermiVpCodec::Mpeg2, 32, 32, 2, rig.codec.ucode(NvFermiVpCodec::Mpeg2), rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2)));
    extra.close();
    engines.clear();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
}

// ---- Failures ----

NvFermiVdPicture h264_job(const NvFermiVpH264Picture* p, const ConstByteView* slice) {
  NvFermiVdPicture job;
  job.slices = ArrayView<const ConstByteView>(slice, 1);
  job.add_start_codes = true;
  job.h264 = p;
  return job;
}

void failures() {
  std::vector<uint8_t> slice = pattern(200, 1);
  const ConstByteView one[1] = {view(slice)};
  NvFermiVpH264Picture p;
  {
    // A stage that loses its semaphore: the engine is lost and refuses everything after.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    NvFermiVdEngine e(rig.codec.shared());
    CHECK(e.open(NvFermiVpCodec::H264, 64, 64, 2, rig.codec.ucode(NvFermiVpCodec::H264), rig.codec.ucode_sizes(NvFermiVpCodec::H264)));
    rig.vp.drop_ppp_semaphore = true;
    CHECK(!e.decode(h264_job(&p, one)) && e.lost() && e.failure() == NvFermiVdFailure::GpuFailed);
    rig.vp.drop_ppp_semaphore = false;
    CHECK(!e.decode(h264_job(&p, one)) && e.failure() == NvFermiVdFailure::GpuFailed);
    uint8_t row[8];
    CHECK(!e.read_row(0, 0, 0, ByteView(row, 8)));
    e.close();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
  {
    // A firmware error status, then a BSP that wrote no status: the picture fails, the engine goes on.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    NvFermiVdEngine e(rig.codec.shared());
    CHECK(e.open(NvFermiVpCodec::H264, 64, 64, 2, rig.codec.ucode(NvFermiVpCodec::H264), rig.codec.ucode_sizes(NvFermiVpCodec::H264)));
    rig.vp.vp_status = 3;
    CHECK(!e.decode(h264_job(&p, one)) && e.failure() == NvFermiVdFailure::DecodeError && !e.lost() && e.last_status().vp_error);
    rig.vp.vp_status = 1;
    rig.vp.skip_bsp_status = true;
    CHECK(!e.decode(h264_job(&p, one)) && e.failure() == NvFermiVdFailure::DecodeError && !e.last_status().bsp_done);
    rig.vp.skip_bsp_status = false;
    CHECK(e.decode(h264_job(&p, one)) && e.failure() == NvFermiVdFailure::None && e.sequence() == 3);
  }
  {
    // A host that never runs: the fence does not come, the engine is lost (at open: nothing is kept).
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    NvFermiVdEngine e(rig.codec.shared());
    rig.board.host.halted = true;
    CHECK(!e.open(NvFermiVpCodec::H264, 64, 64, 2, rig.codec.ucode(NvFermiVpCodec::H264), rig.codec.ucode_sizes(NvFermiVpCodec::H264)));
    CHECK(e.failure() == NvFermiVdFailure::GpuFailed && !e.is_open());
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
  {
    // A BAR1 window that maps nothing: no session can open; the MPEG-2 session's pictures fail and come out grey.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    rig.window.refuse = true;
    NvFermiVdEngine e(rig.codec.shared());
    CHECK(!e.open(NvFermiVpCodec::Mpeg2, 64, 64, 2, rig.codec.ucode(NvFermiVpCodec::Mpeg2), rig.codec.ucode_sizes(NvFermiVpCodec::Mpeg2)));
    CHECK(e.failure() == NvFermiVdFailure::OutOfMemory && rig.device.vram_in_use() == rig.vram_before);
    const std::vector<uint8_t> s = read_file("tests/data/mpeg2_ibp.m2v");
    DecoderConfig c;
    c.codec = VideoCodec::Mpeg2;
    c.output = PixelFormat::I420;
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
    CHECK(d);
    if (d) {
      NvFermiMpeg12Decoder& m = static_cast<NvFermiMpeg12Decoder&>(*d);
      std::vector<Frame> frames;
      uint32_t refused = 0;
      feed(m, s, std::vector<uint64_t>{0}, &frames, &refused);
      CHECK(m.pictures_decoded() == 0 && m.pictures_failed() > 0 && !frames.empty());
      CHECK(d->statistics().errors == m.pictures_failed());
      for (const Frame& f : frames) CHECK(f.y[0] == 128 && f.u[0] == 128);
    }
  }
  {
    // Detach with sessions open: their memory goes back while the device drives; they fail afterwards.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    const std::vector<uint8_t> s = read_file("tests/data/h264_cavlc.h264");
    std::vector<uint32_t> tags;
    const std::vector<uint64_t> cuts = h264_units(s, &tags);
    DecoderConfig c;
    c.codec = VideoCodec::H264;
    c.output = PixelFormat::Nv12;
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
    CHECK(d);
    if (!d || cuts.size() < 3) return;
    VideoPacket packet;
    packet.data = ConstByteView(s.data(), cuts[2]);
    CHECK(d->submit(packet) == SubmitResult::Accepted);
    CHECK(rig.device.vram_in_use() > rig.vram_before);
    rig.codec.detach();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
    CHECK(strcmp(rig.codec.status(), "detached") == 0 && rig.codec.info().decode_codecs == 0 && !rig.codec.initialize());
    packet.data = ConstByteView(s.data() + cuts[2], s.size() - cuts[2]);
    CHECK(d->submit(packet) == SubmitResult::Invalid);
    CHECK(!rig.codec.create_decoder(c));
    CHECK(!rig.codec.initialize(vd_config(&rig.firmware.all)));
    d.reset();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
}

}  // namespace

int main() {
  offers();
  mpeg2_frames();
  mpeg2_fields();
  h264_stream();
  engine_alone();
  failures();
  return nvfermitest::report("NvFermiVideoTest");
}
