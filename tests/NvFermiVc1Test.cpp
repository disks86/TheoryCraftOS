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

// The VC-1 session of the Fermi video engines (status file L3, NvFermiVc1Decoder) on a driving NvFermiDevice whose video engines run,
// with the engines' method interface modelled by FakeNvFermiVp.hpp:
//  - the picture parameters (nvf_vd_vc1_picture): every sequence and entry-point field in its place of Kepler 5.2 / 6.2, the profiles
//    and PQUANT values the engines refuse;
//  - what is offered: VC-1 with a good vuc-vc1-0 on VP4 (its fw_sizes word), not with a refused one or without it, always on VP5;
//  - Advanced profile streams of tests/data (I, P and B pictures, slices, skipped pictures, a size that is not a multiple of 16), also with
//    every frame start code taken off (the session puts 00 00 01 0D back), and Main profile RCV streams: every picture goes to the
//    engines with the bytes of its units, the right codec numbers and the reference slots of the anchors; a skipped picture runs nothing
//    and shares its anchor's slot; every frame comes out in display order with the pixels the model's PPP wrote;
//  - what the CPU decoder keeps: Simple profile, interlaced and range-reduced streams (the frames equal the CPU decoder's alone);
//  - failures: no vuc, a refused configuration, a firmware error status (the pictures fail, the stream goes on), a lost stage (the
//    engine is lost, nothing falls back mid-stream), a detach while decoding (memory given back).
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "FakeNvFermi3d.hpp"
#include "FakeNvFermiVp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideoSessions.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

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
    const uint32_t w = at < length ? 0x2000 + at : 0xcafef00d;
    for (uint32_t k = 0; k < 4; ++k) f[at + k] = static_cast<uint8_t>(w >> (8 * k));
  }
  return f;
}

struct Firmware {
  explicit Firmware(uint16_t chipset) {
    char prefix[32];
    snprintf(prefix, sizeof prefix, "nouveau/nv%02x_fuc", chipset);
    const char* const suffix[4] = {"084", "085d", "085c", "086"};
    for (uint32_t i = 0; i < 4; ++i) names[i] = std::string(prefix) + suffix[i];
    const std::vector<uint8_t>* bytes[4] = {&vld, &pdec_data, &pdec_code, &ppp};
    for (uint32_t i = 0; i < 4; ++i) images[i] = {StringView(names[i].c_str()), view(*bytes[i])};
    images[4] = {StringView("nouveau/vuc-vc1-0"), view(vc1)};
    refused[0] = images[0];
    refused[1] = images[1];
    refused[2] = images[2];
    refused[3] = images[3];
    refused[4] = {StringView("nouveau/vuc-vc1-0"), view(bad_vc1)};
  }
  Firmware(const Firmware&) = delete;
  std::string names[4];
  std::vector<uint8_t> vld = pattern(0x300, 0x10), pdec_data = pattern(0x80, 0x20), pdec_code = pattern(0x200, 0x30), ppp = pattern(0x180, 0x40);
  // L = 0x4ac ends in VC-1's 0xac and exceeds the split 0x3ac; the refused one ends in 0xb0.
  std::vector<uint8_t> vc1 = vuc(0x600, 0x4ac), bad_vc1 = vuc(0x600, 0x4b0);
  driver::MemoryFirmwareSource::Image images[5];
  driver::MemoryFirmwareSource::Image refused[5];
  driver::MemoryFirmwareSource all{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 5)};
  driver::MemoryFirmwareSource no_vuc{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
  driver::MemoryFirmwareSource bad{ArrayView<const driver::MemoryFirmwareSource::Image>(refused, 5)};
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
  explicit Rig(uint16_t chipset = 0xc0, uint16_t device_id = 0x06c0) : board(chipset, device_id), firmware(chipset) {
    board.with_engines();
    board.host.device = &device;
    config = board.device_config();
    config.firmware = &firmware.all;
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

std::vector<uint8_t> read_file(const std::string& path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) {
    printf("cannot open %s\n", path.c_str());
    return data;
  }
  uint8_t buffer[4096];
  size_t n = 0;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
  return uint32_t{d[at]} | uint32_t{d[at + 1]} << 8 | uint32_t{d[at + 2]} << 16 | uint32_t{d[at + 3]} << 24;
}

// A test stream, one packet per frame: RCV (Simple and Main profile: STRUCT_C, the size, the frames) or an Advanced profile elementary
// stream cut before every frame, with the sequence header and entry point kept in front of the frame that follows them.
struct Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
};

bool load(const char* name, Stream* s) {
  std::vector<uint8_t> d = read_file(std::string("tests/data/") + name);
  if (d.empty()) return false;
  if (std::string(name).find(".rcv") != std::string::npos) {
    if (d.size() < 36 || (le32(d, 0) >> 24) != 0xc5 || le32(d, 4) != 4) return false;
    memcpy(s->struct_c, &d[8], 4);
    s->height = le32(d, 12);
    s->width = le32(d, 16);
    size_t pos = 36;
    while (pos + 8 <= d.size()) {
      const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
      if (n > d.size() - pos - 8) return false;
      s->packets.emplace_back(d.begin() + static_cast<long>(pos + 8), d.begin() + static_cast<long>(pos + 8 + n));
      pos += 8 + n;
    }
    return pos == d.size() && !s->packets.empty();
  }
  s->advanced = true;
  size_t begin = 0;
  bool has_frame = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
    const uint8_t code = d[i + 3];
    if (code != 0x0f && code != 0x0e && code != 0x0d) continue;
    if (has_frame) {
      s->packets.emplace_back(d.begin() + static_cast<long>(begin), d.begin() + static_cast<long>(i));
      begin = i;
      has_frame = false;
    }
    if (code == 0x0d) has_frame = true;
  }
  if (has_frame) s->packets.emplace_back(d.begin() + static_cast<long>(begin), d.end());
  return s->packets.size() > 1;
}

// Every frame after the first without its frame start code (decode() takes a frame without one too).
void strip_start_codes(Stream* s) {
  for (size_t k = 1; k < s->packets.size(); ++k) {
    std::vector<uint8_t>& p = s->packets[k];
    if (p.size() > 4 && p[0] == 0 && p[1] == 0 && p[2] == 1 && p[3] == 0x0d) p.erase(p.begin(), p.begin() + 4);
  }
}

// What the CPU decoder alone makes of a stream: each picture in decoding order with its packet, type, pool slots and the tag the model
// computes from the bytes the session must send (the units, and the frame start code an Advanced profile frame without one gets).
struct Picture {
  size_t packet = 0;
  int type = 0;
  bool skipped = false;
  int slot = -1, forward = -1, backward = -1;
  uint32_t tag = 0;
};

class Observer final : public vc1::IFrameObserver {
 public:
  void picture_decoded(const vc1::OffloadPicture& o) override {
    Picture p;
    p.packet = packet;
    p.type = o.pic->type;
    p.skipped = o.pic->skipped;
    p.slot = o.slot;
    p.forward = o.forward_slot;
    p.backward = o.backward_slot;
    uint32_t sum = 0;
    if (o.seq->profile == vc1::kAdvanced && !o.units.empty()) {
      const ConstByteView first = o.units[0];
      if (!(first.size() >= 4 && first[0] == 0 && first[1] == 0 && first[2] == 1)) sum += 1 + 0x0d;
    }
    for (const ConstByteView& u : o.units) {
      for (uint8_t b : u) sum += b;
    }
    p.tag = sum & 0xff;
    pictures.push_back(p);
  }
  size_t packet = 0;
  std::vector<Picture> pictures;
};

struct Frame {
  int64_t pts = 0;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
};

Frame copy_frame(const VideoFrame& f) {
  Frame out;
  out.pts = f.pts_us;
  out.width = f.format.width;
  out.height = f.format.height;
  for (uint32_t row = 0; row < out.height; ++row) out.y.insert(out.y.end(), f.plane[0] + uint64_t{row} * f.stride[0], f.plane[0] + uint64_t{row} * f.stride[0] + out.width);
  for (uint32_t row = 0; row < (out.height + 1) / 2; ++row) {
    out.u.insert(out.u.end(), f.plane[1] + uint64_t{row} * f.stride[1], f.plane[1] + uint64_t{row} * f.stride[1] + (out.width + 1) / 2);
    out.v.insert(out.v.end(), f.plane[2] + uint64_t{row} * f.stride[2], f.plane[2] + uint64_t{row} * f.stride[2] + (out.width + 1) / 2);
  }
  return out;
}

// The CPU decoder alone, with the observer.
std::vector<Frame> reference(const Stream& s, Observer* observer) {
  drivertest::DmaArena arena(1ull << 20);
  Vc1Decoder dec(arena);
  if (observer != nullptr) dec.set_frame_observer(observer);
  std::vector<Frame> frames;
  if (!s.advanced && !dec.configure(ConstByteView(s.struct_c, 4), s.width, s.height)) return frames;
  for (size_t k = 0; k < s.packets.size(); ++k) {
    if (observer != nullptr) observer->packet = k;
    (void)dec.decode(view(s.packets[k]), static_cast<int64_t>(k));
    VideoFrame f;
    while (dec.receive(&f)) frames.push_back(copy_frame(f));
  }
  dec.flush();
  VideoFrame f;
  while (dec.receive(&f)) frames.push_back(copy_frame(f));
  return frames;
}

DecoderConfig vc1_config(const Stream& s) {
  DecoderConfig c;
  c.codec = VideoCodec::Vc1;
  c.output = PixelFormat::I420;
  if (!s.advanced) {
    c.codec_config = ConstByteView(s.struct_c, 4);
    c.width = s.width;
    c.height = s.height;
  }
  return c;
}

std::vector<Frame> feed(IVideoDecoder& d, const Stream& s, uint32_t* refused) {
  std::vector<Frame> frames;
  for (size_t k = 0; k < s.packets.size(); ++k) {
    VideoPacket p;
    p.data = view(s.packets[k]);
    p.pts_us = static_cast<int64_t>(k);
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = d.submit(p);
      if (r == SubmitResult::Accepted) break;
      if (r == SubmitResult::Invalid) {
        ++*refused;
        break;
      }
      VideoFrame f;
      while (d.receive(&f)) frames.push_back(copy_frame(f));
    }
    VideoFrame f;
    while (d.receive(&f)) frames.push_back(copy_frame(f));
  }
  d.flush();
  VideoFrame f;
  while (d.receive(&f)) frames.push_back(copy_frame(f));
  return frames;
}

bool frame_has_tag(const Frame& f, uint32_t tag) {
  for (uint32_t y = 0; y < f.height; ++y) {
    for (uint32_t x = 0; x < f.width; ++x) {
      if (f.y[uint64_t{y} * f.width + x] != static_cast<uint8_t>(tag + x + 3 * y)) return false;
    }
  }
  const uint32_t cw = (f.width + 1) / 2;
  for (uint32_t y = 0; y < (f.height + 1) / 2; ++y) {
    for (uint32_t x = 0; x < cw; ++x) {
      if (f.u[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 2 + x) || f.v[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 3 + y)) return false;
    }
  }
  return true;
}

bool same_frames(const std::vector<Frame>& a, const std::vector<Frame>& b) {
  if (a.size() != b.size()) return false;
  for (size_t k = 0; k < a.size(); ++k) {
    if (a[k].pts != b[k].pts || a[k].width != b[k].width || a[k].height != b[k].height || a[k].y != b[k].y || a[k].u != b[k].u || a[k].v != b[k].v) {
      return false;
    }
  }
  return true;
}

uint32_t null_slot_address(const NvFermiVdEngine& e) {
  return static_cast<uint32_t>((e.ref_va() + e.layout().slot_offset(e.layout().null_slot())) >> 8);
}

uint8_t gpu_byte(FakeFermiBoard& board, uint32_t channel, uint64_t va) {
  NvFermiVm* vm = board.host.channel_vm(channel);
  const uint8_t* b = vm == nullptr ? nullptr : board.host.byte_pointer(*vm, va);
  return b == nullptr ? 0xee : *b;
}

// ---- Picture parameters ----

void picture_parameters() {
  vc1::SequenceHeader seq;
  seq.profile = vc1::kAdvanced;
  seq.postprocflag = true;
  seq.broadcast = true;
  seq.interlace = true;
  seq.tfcntrflag = true;
  seq.finterpflag = true;
  seq.psf = true;
  seq.multires = false;
  seq.resync_marker = true;
  seq.rangered = false;
  seq.panscanflag = true;
  seq.refdist_flag = true;
  seq.extended_mv = true;
  seq.extended_dmv = false;
  seq.overlap = true;
  seq.vstransform = false;
  seq.loop_filter = true;
  seq.fastuvmc = true;
  seq.max_b_frames = 5;
  seq.dquant = 2;
  seq.quantizer_mode = 3;
  vc1::PictureHeader pic;
  pic.pq = 17;
  NvFermiVpVc1Picture p;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::Ok);
  CHECK(p.profile == 2 && p.postprocflag && p.pulldown && p.interlace && p.tfcntrflag && p.finterpflag && p.psf);
  CHECK(!p.multires && p.syncmarker && !p.rangered && p.panscan_flag && p.refdist_flag && p.extended_mv && !p.extended_dmv);
  CHECK(p.overlap && !p.vstransform && p.loopfilter && p.fastuvmc && p.maxbframes == 5 && p.dquant == 2 && p.quantizer == 3);
  CHECK(p.pquant == 17);
  // Into the parameter blocks (Kepler 5.2 and 6.2) of a 96 x 64 layout.
  NvFermiVpLayout layout;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 96, 64, 2, &layout) == NvFermiStatus::Ok);
  std::vector<uint8_t> buffer(0x800, 0x5a);
  CHECK(nvf_vp_bsp_vc1(layout, p, ByteView(buffer.data(), buffer.size())) == NvFermiStatus::Ok);
  CHECK(buffer[0x00] == 96 && buffer[0x01] == 0 && buffer[0x02] == 64 && buffer[0x04] == 2 && buffer[0x05] == 1 && buffer[0x06] == 1);
  CHECK(buffer[0x0b] == 0 && buffer[0x0d] == 1 && buffer[0x0e] == 0 && buffer[0x0f] == 5 && buffer[0x10] == 2 && buffer[0x11] == 1);
  CHECK(buffer[0x13] == 3 && buffer[0x14] == 1 && buffer[0x15] == 0 && buffer[0x16] == 1 && buffer[0x17] == 0);
  // Main profile.
  seq = vc1::SequenceHeader{};
  seq.profile = vc1::kMain;
  seq.multires = true;
  seq.rangered = true;
  seq.vstransform = true;
  pic.pq = 31;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::Ok);
  CHECK(p.profile == 1 && p.multires && p.rangered && p.vstransform && !p.interlace && !p.pulldown && p.pquant == 31);
  // Refused: Simple profile (Kepler 6.1), the Complex profile, PQUANT 0 or above 31.
  pic.pq = 1;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::Ok);
  seq.profile = vc1::kSimple;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::BadArgument);
  seq.profile = vc1::kComplex;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::BadArgument);
  seq.profile = vc1::kMain;
  pic.pq = 0;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::BadArgument);
  pic.pq = 32;
  CHECK(nvf_vd_vc1_picture(seq, pic, &p) == NvFermiStatus::BadArgument);
}

// ---- What is offered ----

void offers() {
  {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    CHECK(rig.codec.info().decode_codecs == codec_mask(VideoCodec::Vc1) && rig.codec.codec_ready(NvFermiVpCodec::Vc1));
    CHECK(rig.codec.ucode_sizes(NvFermiVpCodec::Vc1) == (0x3acu << 16 | 0x100));
    CHECK(rig.codec.ucode(NvFermiVpCodec::Vc1).size() == 0x600);
    CHECK(rig.codec.info().max_width == 2048 && rig.codec.info().max_height == 2048);
    DecoderConfig c;
    c.codec = VideoCodec::Vc1;
    c.output = PixelFormat::Nv12;
    CHECK(rig.codec.create_decoder(c));   // Advanced profile: the headers come in the stream
    c.codec = VideoCodec::H264;
    CHECK(!rig.codec.create_decoder(c));
    // A STRUCT_C the CPU decoder refuses (Main profile with no size).
    c.codec = VideoCodec::Vc1;
    const uint8_t struct_c[4] = {0x40, 0x00, 0x00, 0x01};
    c.codec_config = ConstByteView(struct_c, 4);
    CHECK(!rig.codec.create_decoder(c));
  }
  {
    // Without the file, or with one its checks refuse: no VC-1.
    Rig rig;
    CHECK(rig.start());
    CHECK(!rig.codec.initialize(vd_config(&rig.firmware.no_vuc)));
    CHECK(!rig.codec.initialize(vd_config(&rig.firmware.bad)) && !rig.codec.codec_ready(NvFermiVpCodec::Vc1));
    DecoderConfig c;
    c.codec = VideoCodec::Vc1;
    CHECK(!rig.codec.create_decoder(c));
    // A session made while the codec was ready that then lost its microcode is refused at prepare(): made by hand here.
    NvFermiVc1Decoder session(rig.board.arena, rig.codec, c);
    CHECK(!session.prepare());
  }
  {
    // VP5 (GF119): no vuc needed; VC-1's limits stay 2048 x 2048 (Video.md 5).
    Rig rig(0xd9, 0x1040);
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(nullptr)));
    CHECK((rig.codec.info().decode_codecs & codec_mask(VideoCodec::Vc1)) != 0 && rig.codec.ucode_sizes(NvFermiVpCodec::Vc1) == 0);
    CHECK(nvf_vp_limits(NvFermiVideo::Vp5, NvFermiVpCodec::Vc1).max_width == 2048);
  }
}

// ---- Streams on the engines ----

void engine_stream(const char* name, bool strip, uint16_t chipset = 0xc0, uint16_t device_id = 0x06c0) {
  Stream s;
  CHECK(load(name, &s));
  if (strip) strip_start_codes(&s);
  Observer observer;
  const std::vector<Frame> cpu = reference(s, &observer);
  CHECK(!observer.pictures.empty() && !cpu.empty());
  Rig rig(chipset, device_id);
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
  CHECK(d && d->codec() == VideoCodec::Vc1);
  if (!d) return;
  NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
  uint32_t refused = 0;
  const std::vector<Frame> frames = feed(*d, s, &refused);
  CHECK(refused == 0);
  size_t coded = 0, repeated = 0;
  for (const Picture& p : observer.pictures) (p.skipped ? repeated : coded) += 1;
  CHECK(session.pictures_decoded() == coded && session.pictures_repeated() == repeated && session.pictures_failed() == 0);
  CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0);
  CHECK(rig.vp.bsp_runs == coded && rig.vp.vp_runs == coded && rig.vp.ppp_runs == coded && rig.vp.acquires == 2 * coded);
  CHECK(rig.vp.runs.size() == coded);
  // Setup (Video.md 3): the three objects and VC-1's codec numbers (BSP and VP 2, PPP 2).
  const uint32_t ch = session.engine().channel();
  CHECK(rig.vp.bound(ch, 5) == kNvfObjectBsp && rig.vp.bound(ch, 6) == kNvfObjectVp && rig.vp.bound(ch, 7) == kNvfObjectPpp);
  CHECK(rig.vp.codec(ch, 5) == 2 && rig.vp.codec(ch, 6) == 2 && rig.vp.codec(ch, 7) == 2);
  // Every engine run: its bytes and its references (the hardware slot of each pool entry, a skipped picture sharing its anchor's).
  const uint32_t null_slot = null_slot_address(session.engine());
  std::map<int, uint32_t> address;   // pool slot -> hardware slot address
  std::map<size_t, uint32_t> tag_of_packet;
  uint32_t last_anchor_tag = 0;
  size_t r = 0;
  for (const Picture& p : observer.pictures) {
    if (p.skipped) {
      CHECK(address.count(p.forward) != 0);
      address[p.slot] = address[p.forward];
      tag_of_packet[p.packet] = last_anchor_tag;
      continue;
    }
    if (r >= rig.vp.runs.size()) break;
    const nvfermitest::FakeFermiVpRun& run = rig.vp.runs[r++];
    CHECK(run.tag == p.tag && run.sequence == r && run.codec == 2);
    const uint32_t forward = p.forward >= 0 && address.count(p.forward) ? address[p.forward] : null_slot;
    const uint32_t backward = p.backward >= 0 && address.count(p.backward) ? address[p.backward] : forward;
    if (p.type == vc1::kPictureI) CHECK(run.refs[0] == null_slot && run.refs[1] == null_slot);
    if (p.type == vc1::kPictureP) CHECK(run.refs[0] == forward && run.refs[1] == forward && forward != null_slot);
    if (p.type == vc1::kPictureB) CHECK(run.refs[0] == forward && run.refs[1] == backward && backward != null_slot);
    CHECK(run.target != null_slot && run.target != run.refs[0] && run.target != run.refs[1]);
    address[p.slot] = run.target;
    tag_of_packet[p.packet] = p.tag;
    if (p.type == vc1::kPictureI || p.type == vc1::kPictureP) last_anchor_tag = p.tag;
  }
  // The frames, in the CPU decoder's display order, with the pixels the model's PPP wrote.
  CHECK(frames.size() == cpu.size());
  for (size_t k = 0; k < frames.size() && k < cpu.size(); ++k) {
    CHECK(frames[k].pts == cpu[k].pts && frames[k].width == cpu[k].width && frames[k].height == cpu[k].height);
    CHECK(tag_of_packet.count(static_cast<size_t>(frames[k].pts)) != 0);
    if (!frame_has_tag(frames[k], tag_of_packet[static_cast<size_t>(frames[k].pts)])) {
      printf("frame %zu pts %lld tag %u y0 %u\n", k, (long long)frames[k].pts, tag_of_packet[static_cast<size_t>(frames[k].pts)], frames[k].y[0]);
      CHECK(false);
    }
  }
  // The last frame's parameter blocks in its bitstream buffer: BSP's size and profile, VP's profile.
  const uint32_t parity = session.engine().sequence() & 1;
  const uint64_t bits = session.engine().bitstream_va(parity);
  CHECK(gpu_byte(rig.board, ch, bits + 0x00) == (s.advanced ? cpu[0].width : s.width) % 256);
  CHECK(gpu_byte(rig.board, ch, bits + 0x04) == (s.advanced ? 2 : 1));
  CHECK(gpu_byte(rig.board, ch, bits + 0x200 + 0x30) == (s.advanced ? 2 : 1));
  CHECK(d->statistics().errors == 0 && d->statistics().frames == frames.size() && d->statistics().packets == s.packets.size());
  CHECK(d->output_format().width == cpu[0].width && d->output_format().pixel_format == PixelFormat::I420);
  d.reset();
  CHECK(rig.device.vram_in_use() == rig.vram_before);
}

// A stream the engines do not take: the CPU decoder decodes it, frame for frame as it does alone, and nothing runs on the engines.
void cpu_stream(const char* name) {
  Stream s;
  CHECK(load(name, &s));
  const std::vector<Frame> cpu = reference(s, nullptr);
  CHECK(!cpu.empty());
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
  CHECK(d);
  if (!d) return;
  NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
  uint32_t refused = 0;
  const std::vector<Frame> frames = feed(*d, s, &refused);
  CHECK(refused == 0 && session.pictures_decoded() == 0 && session.pictures_failed() == 0 && !session.engine().is_open());
  CHECK(rig.vp.bsp_runs == 0 && rig.vp.vp_runs == 0 && rig.vp.ppp_runs == 0);
  CHECK(same_frames(frames, cpu));
  CHECK(rig.device.vram_in_use() == rig.vram_before);
}

void streams() {
  engine_stream("vc1_adv_ipb.vc1", false);
  engine_stream("vc1_adv_ipp.vc1", false);
  engine_stream("vc1_adv_skip.vc1", false);
  engine_stream("vc1_adv_ipb.vc1", true);
  engine_stream("vc1_adv_skip.vc1", true);
  engine_stream("vc1_sm_ipb.rcv", false);
  engine_stream("vc1_sm_ipp.rcv", false);
  engine_stream("vc1_sm_intra.rcv", false);
  engine_stream("vc1_adv_ipb.vc1", false, 0xd9, 0x1040);   // VP5: no microcode words
  cpu_stream("vc1_sp_ipp.rcv");                             // Simple profile (Kepler 6.1)
  cpu_stream("vc1_adv_il_ipb.vc1");                         // interlaced
  cpu_stream("vc1_adv_fi_b.vc1");                           // field pictures
  cpu_stream("vc1_main_rr_ipb.rcv");                        // range reduction (never offloaded by Vc1Decoder)
  cpu_stream("vc1_adv_fr_slices.vc1");                      // interlaced frames with slices
  cpu_stream("vc1_adv_ipp_odd.vc1");                        // POSTPROCFLAG, and 90 x 54 (not whole macroblocks)
  cpu_stream("vc1_adv_intra_odd.vc1");
}

void skipped_pictures_seen() {
  // The skip stream really has skipped pictures (else engine_stream would not test them).
  Stream s;
  CHECK(load("vc1_adv_skip.vc1", &s));
  Observer observer;
  (void)reference(s, &observer);
  size_t skipped = 0;
  for (const Picture& p : observer.pictures) skipped += p.skipped;
  CHECK(skipped > 0);
}

// ---- Failures ----

void failures() {
  Stream s;
  CHECK(load("vc1_adv_ipb.vc1", &s));
  {
    // A firmware error status: every picture fails (grey), the engine goes on, the stream is not refused.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
    CHECK(d);
    if (d) {
      NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
      rig.vp.vp_status = 3;
      uint32_t refused = 0;
      const std::vector<Frame> frames = feed(*d, s, &refused);
      CHECK(refused == 0 && session.pictures_decoded() == 0 && session.pictures_failed() > 0 && !session.engine().lost());
      CHECK(!frames.empty() && d->statistics().errors == session.pictures_failed());
      rig.vp.vp_status = 1;
    }
    d.reset();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
  {
    // A stage that loses its semaphore: the engine is lost; the session keeps the stream (its pictures fail) and gives the memory back.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
    CHECK(d);
    if (d) {
      NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
      rig.vp.drop_ppp_semaphore = true;
      uint32_t refused = 0;
      (void)feed(*d, s, &refused);
      CHECK(session.engine().lost() && session.pictures_decoded() == 0 && session.pictures_failed() > 0);
      CHECK(rig.vp.ppp_runs == 1);   // (nothing more goes to the engines once it is lost)
    }
    d.reset();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
  {
    // A detach while decoding: the session's memory goes back at once; its later pictures fail, the session can be destroyed.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
    CHECK(d);
    if (d) {
      NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
      for (size_t k = 0; k < 3; ++k) {
        VideoPacket p;
        p.data = view(s.packets[k]);
        p.pts_us = static_cast<int64_t>(k);
        CHECK(d->submit(p) == SubmitResult::Accepted);
        VideoFrame f;
        while (d->receive(&f)) {
        }
      }
      CHECK(session.pictures_decoded() == 3 && rig.device.vram_in_use() > rig.vram_before);
      rig.codec.detach();
      CHECK(rig.device.vram_in_use() == rig.vram_before);
      for (size_t k = 3; k < s.packets.size(); ++k) {
        VideoPacket p;
        p.data = view(s.packets[k]);
        p.pts_us = static_cast<int64_t>(k);
        (void)d->submit(p);
        VideoFrame f;
        while (d->receive(&f)) {
        }
      }
      CHECK(session.pictures_decoded() == 3 && session.pictures_failed() > 0);
      DecoderConfig c = vc1_config(s);
      CHECK(!rig.codec.create_decoder(c));
    }
    d.reset();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
  {
    // A BAR1 window that maps nothing: the engine cannot open, every picture fails, nothing is kept.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
    rig.window.refuse = true;
    UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(vc1_config(s));
    CHECK(d);
    if (d) {
      NvFermiVc1Decoder& session = static_cast<NvFermiVc1Decoder&>(*d);
      uint32_t refused = 0;
      const std::vector<Frame> frames = feed(*d, s, &refused);
      CHECK(session.pictures_decoded() == 0 && session.pictures_failed() > 0 && !session.engine().is_open() && !frames.empty());
      CHECK(rig.vp.bsp_runs == 0);
    }
    d.reset();
    CHECK(rig.device.vram_in_use() == rig.vram_before);
  }
}

}  // namespace

int main() {
  picture_parameters();
  offers();
  skipped_pictures_seen();
  streams();
  failures();
  return nvfermitest::report("NvFermiVc1Test");
}
