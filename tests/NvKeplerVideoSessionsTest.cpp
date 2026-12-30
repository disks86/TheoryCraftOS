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

// MPEG-1/2 and VC-1 decode on the VP5 engines (status file L3c) on the board of FakeNvKeplerVdRig.hpp. Each stream also runs through the
// CPU decoder alone with a frame observer, which says for every picture (in decoding order) which pool entry it goes into and which ones it
// predicts from. Checked against that: the session's frames come out in the CPU decoder's order (the same timestamps); every picture is one
// BSP, VP and PPP job in that order (host acquires), with the stream type's end sequence, the real unit count, the bit-plane buffer, every
// buffer of kind 0xfe; the slots of VP's entries 0 and 1 hold the pictures the CPU decoder predicts from (forward, backward; a P picture's
// forward one twice; nothing for an I picture); every row of a frame carries the mark of the job that decoded its field (luma, and Cb and
// Cr split from MSPPP's interleaved chroma); VC-1's PQUANT reaches MSPPP. Streams: MPEG-1, MPEG-2 frames with B pictures, MPEG-2 field
// pictures top and bottom first, VC-1 Main profile, VC-1 Advanced profile progressive, with slices, skipped pictures, interlaced frames and
// field pairs. Then: a VC-1 Simple profile stream (the engines refuse it: the CPU decoder decodes it, bit for bit its own pictures), closing
// and reopening the core under a session (grey and counted, then decoding again from the next sequence header), engines that stop
// answering (the core lost, grey pictures), refusals; nothing left allocated.
#include "FakeNvKeplerVdRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoSessions.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

using namespace nvkvd;
using hardware::DecoderConfig;
using hardware::PixelFormat;
using hardware::SubmitResult;
using hardware::VideoCodec;
using hardware::VideoFrame;
using hardware::VideoPacket;

namespace {

uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
  return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24;
}

// A test stream: one packet per picture (MPEG) or frame (VC-1), and the VC-1 Simple/Main configuration.
struct Stream {
  VideoCodec codec = VideoCodec::Mpeg2;
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
};

bool load_mpeg(const char* name, Stream* s) {
  const std::vector<uint8_t> d = read_file((std::string("tests/data/") + name).c_str());
  if (d.empty()) return false;
  s->codec = VideoCodec::Mpeg2;
  size_t begin = 0;
  bool slices = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if ((code == 0xb3 || code == 0xb8 || code == 0x00) && slices) {
      s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
      slices = false;
    }
    if (code >= 0x01 && code <= 0xaf) slices = true;
  }
  s->packets.emplace_back(d.begin() + long(begin), d.end());
  return true;
}

bool load_vc1(const char* name, Stream* s) {
  const std::vector<uint8_t> d = read_file((std::string("tests/data/") + name).c_str());
  if (d.empty()) return false;
  s->codec = VideoCodec::Vc1;
  if (std::string(name).find(".rcv") != std::string::npos) {
    if (d.size() < 36 || (le32(d, 0) >> 24) != 0xc5 || le32(d, 4) != 4) return false;
    memcpy(s->struct_c, &d[8], 4);
    s->height = le32(d, 12);
    s->width = le32(d, 16);
    size_t pos = 36;
    while (pos + 8 <= d.size()) {
      const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
      if (n > d.size() - pos - 8) return false;
      s->packets.emplace_back(d.begin() + long(pos + 8), d.begin() + long(pos + 8 + n));
      pos += 8 + n;
    }
    return !s->packets.empty();
  }
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code != 0x0f && code != 0x0e && code != 0x0d && code != 0x0b) continue;
    if (code != 0x0b && (in_frame || !started)) {
      if (started) s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
    }
    started = true;
    in_frame = code == 0x0d || code == 0x0b;
  }
  if (started) s->packets.emplace_back(d.begin() + long(begin), d.end());
  return !s->packets.empty();
}

// What the CPU decoder says of one picture.
struct Seen {
  int slot = 0, forward = -1, backward = -1;
  int structure = 3;   // MPEG: 1 top field, 2 bottom field, 3 frame (VC-1: 3)
  bool skipped = false;
  int type = 0;
  int pq = -1;   // VC-1 progressive pictures: PQUANT (interlaced ones leave it to the engine)
};

class Observer final : public hardware::mpeg2::IFrameObserver, public hardware::vc1::IFrameObserver {
 public:
  std::vector<Seen> seen;
  void picture_decoded(const hardware::mpeg2::OffloadPicture& o) override {
    Seen s;
    s.slot = o.slot;
    s.forward = o.forward_slot;
    s.backward = o.backward_slot;
    s.structure = o.seq->mpeg1 ? 3 : o.pic->structure;
    s.type = o.pic->type;
    seen.push_back(s);
  }
  void picture_decoded(const hardware::vc1::OffloadPicture& o) override {
    Seen s;
    s.slot = o.slot;
    s.forward = o.forward_slot;
    s.backward = o.backward_slot;
    s.skipped = o.pic->skipped;
    s.type = o.pic->type;
    if (o.pic->fcm == hardware::vc1::kFcmProgressive) s.pq = o.pic->pq;
    seen.push_back(s);
  }
};

struct Output {
  std::vector<int64_t> pts;
  std::vector<std::vector<uint8_t>> frames;   // I420 bytes (the CPU run) or nothing
  std::vector<std::pair<int32_t, int32_t>> marks;
  int grey = 0, unmarked = 0;
};

std::vector<uint8_t> frame_bytes(const VideoFrame& f) {
  std::vector<uint8_t> out;
  for (uint32_t p = 0; p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      out.insert(out.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  return out;
}

// The CPU decoder alone, with the observer.
template <typename Decoder>
Output software(Decoder& dec, const Stream& s, Observer& observer) {
  Output out;
  dec.set_frame_observer(&observer);
  auto take = [&] {
    VideoFrame f;
    while (dec.receive(&f)) {
      out.pts.push_back(f.pts_us);
      out.frames.push_back(frame_bytes(f));
    }
  };
  int64_t pts = 0;
  for (const auto& p : s.packets) {
    take();
    (void)dec.decode(ConstByteView(p.data(), p.size()), pts);
    pts += 1000;
    take();
  }
  dec.flush();
  take();
  return out;
}

Output software_run(DmaArena& arena, const Stream& s, Observer& observer) {
  if (s.codec == VideoCodec::Mpeg2) {
    hardware::Mpeg2Decoder dec(arena);
    return software(dec, s, observer);
  }
  hardware::Vc1Decoder dec(arena);
  if (!s.advanced && !dec.configure(ConstByteView(s.struct_c, 4), s.width, s.height)) return {};
  return software(dec, s, observer);
}

// The session's frames (NV12): every row carries the mark of the job that decoded its field: the job's frame sequence number in the first
// four luma bytes of rows 0 and 1, FakeNvKeplerVp::value of it in every other luma byte of the rows of that parity, and value ^ 0x5a,
// value ^ 0x3c in the Cb and Cr bytes of the chroma rows of that parity.
void take(hardware::IVideoDecoder& dec, Output* out, bool check_marks) {
  VideoFrame f;
  while (dec.receive(&f)) {
    out->pts.push_back(f.pts_us);
    if (!check_marks) {
      out->frames.push_back({});
      continue;
    }
    if (f.plane[0][4] == 128 && f.plane[0][f.stride[0] + 4] == 128) {
      ++out->grey;
      out->marks.emplace_back(-1, -1);
      continue;
    }
    auto at = [&](uint32_t row) {
      const uint8_t* p = f.plane[0] + uint64_t{row} * f.stride[0];
      return static_cast<int32_t>(p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24);
    };
    const std::pair<int32_t, int32_t> mark{at(0), at(f.format.height > 1 ? 1 : 0)};
    out->marks.push_back(mark);
    bool marked = true;
    for (uint32_t y = 0; y < f.format.height; ++y) {
      const uint8_t v = FakeNvKeplerVp::value((y & 1) ? mark.second : mark.first);
      const uint8_t* row = f.plane[0] + uint64_t{y} * f.stride[0];
      for (uint32_t x = (y < 2 ? 4 : 0); x < f.format.width; ++x) marked = marked && row[x] == v;
    }
    for (uint32_t y = 0; y < (f.format.height + 1) / 2; ++y) {
      const uint8_t v = FakeNvKeplerVp::value((y & 1) ? mark.second : mark.first);
      const uint8_t* row = f.plane[1] + uint64_t{y} * f.stride[1];
      for (uint32_t x = 0; x + 1 < ((f.format.width + 1) / 2) * 2; x += 2)
        marked = marked && row[x] == static_cast<uint8_t>(v ^ 0x5a) && row[x + 1] == static_cast<uint8_t>(v ^ 0x3c);
    }
    if (!marked) ++out->unmarked;
  }
}

Output run_session(hardware::IVideoDecoder& dec, const Stream& s, bool check_marks = true, size_t first = 0, size_t count = SIZE_MAX) {
  Output out;
  int64_t pts = static_cast<int64_t>(first) * 1000;
  for (size_t i = first; i < s.packets.size() && i - first < count; ++i) {
    VideoPacket packet;
    packet.data = ConstByteView(s.packets[i].data(), s.packets[i].size());
    packet.pts_us = pts;
    for (int tries = 0; tries < 64; ++tries) {
      if (dec.submit(packet) != SubmitResult::Full) break;
      take(dec, &out, check_marks);
    }
    pts += 1000;
    take(dec, &out, check_marks);
  }
  dec.flush();
  take(dec, &out, check_marks);
  return out;
}

DecoderConfig config_of(const Stream& s, PixelFormat output = PixelFormat::Nv12) {
  DecoderConfig c;
  c.codec = s.codec;
  c.output = output;
  c.width = s.width;
  c.height = s.height;
  if (s.codec == VideoCodec::Vc1 && !s.advanced) c.codec_config = ConstByteView(s.struct_c, 4);
  return c;
}

struct Session {
  explicit Session(Rig& r) : rig(r) {}
  bool open() {
    if (!rig.start() || !rig.core->open(rig.device, vd_config())) return false;
    codec.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
    return true;
  }
  void finish() {
    rig.core->close();
    codec.reset();
    rig.gpu.core = nullptr;
    rig.core.reset();
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
  }
  Rig& rig;
  std::optional<NvKeplerVideoCodec> codec;
};

uint64_t decoded_of(const hardware::IVideoDecoder& dec) {
  if (dec.codec() == VideoCodec::Mpeg2) return static_cast<const NvKeplerMpeg12Decoder&>(dec).pictures_decoded();
  return static_cast<const NvKeplerVc1Decoder&>(dec).pictures_decoded();
}
uint64_t failed_of(const hardware::IVideoDecoder& dec) {
  if (dec.codec() == VideoCodec::Mpeg2) return static_cast<const NvKeplerMpeg12Decoder&>(dec).pictures_failed();
  return static_cast<const NvKeplerVc1Decoder&>(dec).pictures_failed();
}
uint64_t cpu_of(const hardware::IVideoDecoder& dec) {
  if (dec.codec() == VideoCodec::Mpeg2) return static_cast<const NvKeplerMpeg12Decoder&>(dec).cpu_sequences();
  return static_cast<const NvKeplerVc1Decoder&>(dec).cpu_sequences();
}

void decode_stream(const char* name) {
  Stream s;
  const bool vc1 = std::string(name).rfind("vc1_", 0) == 0;
  CHECK(vc1 ? load_vc1(name, &s) : load_mpeg(name, &s));
  if (s.packets.empty()) return;
  Rig rig;
  Session session(rig);
  if (!session.open()) {
    CHECK(false);
    return;
  }
  Observer observer;
  const Output reference = software_run(rig.board.arena, s, observer);
  CHECK(!reference.pts.empty() && !observer.seen.empty());
  {
    UniquePointer<hardware::IVideoDecoder> dec = session.codec->create_decoder(config_of(s));
    CHECK(static_cast<bool>(dec));
    if (!dec) return;
    const Output got = run_session(*dec, s);
    const FakeNvKeplerVp& vp = rig.gpu.vp;
    size_t engine = 0, fields = 0;
    for (const Seen& p : observer.seen) {
      engine += !p.skipped;
      fields += p.structure != 3;
    }
    printf("  %s: %zu frames, %zu pictures (%zu fields), %d VP jobs, grey %d, unmarked %d\n", name, reference.pts.size(), observer.seen.size(),
           fields, vp.vp_jobs, got.grey, got.unmarked);
    CHECK(got.pts == reference.pts);
    CHECK(got.grey == 0 && got.unmarked == 0);
    if (vp.order_errors || vp.slice_mismatches || vp.bad_streams || vp.wrong_kind || vp.unknown || rig.gpu.errors())
      printf("  %s: order %d, slices %d, streams %d, kind %d, unknown %d, host %d\n", name, vp.order_errors, vp.slice_mismatches, vp.bad_streams,
             vp.wrong_kind, vp.unknown, rig.gpu.errors());
    CHECK(vp.order_errors == 0 && vp.slice_mismatches == 0 && vp.bad_streams == 0 && vp.wrong_kind == 0 && vp.unknown == 0 && rig.gpu.errors() == 0);
    CHECK(vp.bsp_jobs == static_cast<int>(engine) && vp.vp_jobs == static_cast<int>(engine) && vp.ppp_jobs == static_cast<int>(engine));
    CHECK(vp.anchor_jobs.size() == engine && decoded_of(*dec) == engine && failed_of(*dec) == 0 && cpu_of(*dec) == 0);
    CHECK(dec->statistics().errors == 0 && dec->statistics().frames == reference.pts.size());
    CHECK(dec->output_format().width != 0 && dec->output_format().pixel_format == PixelFormat::Nv12);
    // The references, from the CPU decoder's account: the picture (frame sequence number) last painted into the top field of each
    // pool entry's frame.
    std::map<int, int64_t> top;
    auto picture = [&](int pool) -> int64_t {
      const auto it = top.find(pool);
      return pool < 0 || it == top.end() ? -1 : it->second;
    };
    size_t k = 0;
    int mismatches = 0;
    for (const Seen& p : observer.seen) {
      if (p.skipped) {
        top[p.slot] = picture(p.forward);
        continue;
      }
      if (k >= vp.anchor_jobs.size()) break;
      const FakeNvKeplerVp::AnchorJob& job = vp.anchor_jobs[k];
      const int64_t f = picture(p.forward), b = picture(p.backward);
      const int64_t want0 = f >= 0 ? f : b, want1 = b >= 0 ? b : want0;
      if (job.sequence != k || job.ref[0] != want0 || job.ref[1] != want1 || int(job.structure) != p.structure) {
        if (mismatches++ < 4)
          printf("    job %zu (seq %u, type %d, structure %u): refs %lld %lld, wanted %lld %lld\n", k, job.sequence, p.type, job.structure,
                 static_cast<long long>(job.ref[0]), static_cast<long long>(job.ref[1]), static_cast<long long>(want0),
                 static_cast<long long>(want1));
      }
      if (p.structure != 2) top[p.slot] = static_cast<int64_t>(k);
      ++k;
    }
    CHECK(mismatches == 0);
    // P and B pictures were among them (the check above saw references).
    bool predicted = false;
    for (const FakeNvKeplerVp::AnchorJob& job : vp.anchor_jobs) predicted = predicted || job.ref[0] >= 0;
    CHECK(predicted);
    if (vc1) {
      // PQUANT << 11 at MSPPP's 0x0400 (an interlaced picture's PQUANT is read by the engine, not the CPU decoder: 0 there).
      CHECK(vp.ppp_pquant.size() == engine);
      size_t j = 0;
      int wrong = 0;
      for (const Seen& p : observer.seen) {
        if (p.skipped || j >= vp.ppp_pquant.size()) continue;
        wrong += vp.ppp_pquant[j++] != (p.pq >= 0 ? uint32_t(p.pq) << 11 : 0u);
      }
      CHECK(wrong == 0);
    } else {
      CHECK(vp.ppp_pquant.empty());
    }
    if (fields != 0) {
      // A field pair: two marks in one frame.
      bool pair = false;
      for (const auto& m : got.marks) pair = pair || m.first != m.second;
      CHECK(pair);
    }
  }
  session.finish();
}

// VC-1 Simple profile: the firmware's VP command refuses it, so the CPU decoder decodes the stream itself.
void simple_profile_on_the_cpu() {
  Stream s;
  CHECK(load_vc1("vc1_sp_ipp.rcv", &s));
  if (s.packets.empty()) return;
  Rig rig;
  Session session(rig);
  if (!session.open()) {
    CHECK(false);
    return;
  }
  Observer observer;
  const Output reference = software_run(rig.board.arena, s, observer);
  {
    UniquePointer<hardware::IVideoDecoder> dec = session.codec->create_decoder(config_of(s, PixelFormat::I420));
    CHECK(static_cast<bool>(dec));
    if (!dec) return;
    Output got;
    int64_t pts = 0;
    for (const auto& p : s.packets) {
      VideoPacket packet;
      packet.data = ConstByteView(p.data(), p.size());
      packet.pts_us = pts;
      pts += 1000;
      while (dec->submit(packet) == SubmitResult::Full) {
        VideoFrame f;
        while (dec->receive(&f)) got.frames.push_back(frame_bytes(f));
      }
      VideoFrame f;
      while (dec->receive(&f)) got.frames.push_back(frame_bytes(f));
    }
    dec->flush();
    VideoFrame f;
    while (dec->receive(&f)) got.frames.push_back(frame_bytes(f));
    CHECK(!reference.frames.empty() && got.frames == reference.frames);
    CHECK(rig.gpu.vp.vp_jobs == 0 && cpu_of(*dec) >= 1 && decoded_of(*dec) == 0 && dec->statistics().errors == 0);
  }
  session.finish();
}

// Closed under a session: what comes before the reopen is grey (and counted); after it the session decodes again from the stream's next
// sequence header.
void close_and_reopen() {
  Stream s;
  CHECK(load_mpeg("mpeg2_ibp.m2v", &s));
  if (s.packets.size() < 6) {
    CHECK(false);
    return;
  }
  Rig rig;
  Session session(rig);
  if (!session.open()) {
    CHECK(false);
    return;
  }
  UniquePointer<hardware::IVideoDecoder> dec = session.codec->create_decoder(config_of(s));
  CHECK(static_cast<bool>(dec));
  if (!dec) return;
  const Output first = run_session(*dec, s, true, 0, 4);
  CHECK(!first.pts.empty() && first.grey == 0 && first.unmarked == 0);
  const int jobs = rig.gpu.vp.vp_jobs;
  session.codec->shutdown();
  CHECK(!rig.core->is_open());
  // Closed: the CPU decoder starts again; the pictures it gives the engines come out grey and are counted.
  const Output closed = run_session(*dec, s, true, 0, 4);
  CHECK(!closed.pts.empty() && closed.grey == static_cast<int>(closed.pts.size()) && rig.gpu.vp.vp_jobs == jobs);
  const uint64_t errors = dec->statistics().errors;
  CHECK(errors >= closed.pts.size() && failed_of(*dec) >= closed.pts.size());
  // Reopened in the middle of the sequence: the CPU decoder's anchors were decoded while the core was closed, so a picture predicting
  // from them is not sent (the engines would read a slot nothing wrote) and comes out grey. The rest of mpeg2_ibp.m2v is P and B
  // pictures, so nothing reaches the engines until the next start.
  CHECK(rig.core->open(rig.device, vd_config()) && rig.core->generation() == 2);
  const int vp_before = rig.gpu.vp.vp_jobs;
  const uint64_t failed_before = failed_of(*dec);
  const Output middle = run_session(*dec, s, true, 4);
  CHECK(!middle.pts.empty() && middle.grey == static_cast<int>(middle.pts.size()) && rig.gpu.vp.vp_jobs == vp_before);
  CHECK(failed_of(*dec) >= failed_before + middle.pts.size());
  session.codec->shutdown();
  // Reopened: decoding again from the start.
  CHECK(rig.core->open(rig.device, vd_config()) && rig.core->generation() == 3);
  dec->reset();
  const Output again = run_session(*dec, s);
  CHECK(!again.pts.empty() && again.grey == 0 && again.unmarked == 0);
  CHECK(rig.gpu.vp.vp_jobs > jobs);
  dec.reset();
  session.finish();
}

// The engines stop answering: the first fence times out, the core is lost, the rest is grey.
void hang() {
  Stream s;
  CHECK(load_vc1("vc1_adv_ipb.vc1", &s));
  if (s.packets.empty()) return;
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  NvKeplerVdConfig c = vd_config();
  c.wait_us = 5000;
  CHECK(rig.core->open(rig.device, c));
  std::optional<NvKeplerVideoCodec> codec;
  codec.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  {
    UniquePointer<hardware::IVideoDecoder> dec = codec->create_decoder(config_of(s, PixelFormat::Bgra8888));
    CHECK(static_cast<bool>(dec));
    if (!dec) return;
    rig.gpu.hang = true;
    const Output got = run_session(*dec, s, false);
    CHECK(!got.pts.empty() && std::string(rig.core->status()).find("fence did not arrive") != std::string::npos);
    CHECK(dec->statistics().errors >= got.pts.size() && decoded_of(*dec) == 0 && rig.core->is_open());
    rig.gpu.hang = false;
  }
  rig.core->close();
  codec.reset();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

void refusals() {
  Rig rig;
  Session session(rig);
  if (!session.open()) {
    CHECK(false);
    return;
  }
  DecoderConfig c;
  c.codec = VideoCodec::Mpeg2;
  c.output = PixelFormat::P010;
  CHECK(!session.codec->create_decoder(c));   // no such output
  c.output = PixelFormat::Nv12;
  const uint8_t junk[4] = {1, 2, 3, 4};
  c.codec_config = ConstByteView(junk, 4);
  CHECK(!session.codec->create_decoder(c));   // MPEG has no configuration record
  c.codec_config = ConstByteView();
  UniquePointer<hardware::IVideoDecoder> mpeg = session.codec->create_decoder(c);
  CHECK(static_cast<bool>(mpeg) && mpeg->codec() == VideoCodec::Mpeg2 && mpeg->output_format().width == 0);
  c.codec = VideoCodec::Vc1;
  const uint8_t complex_profile[4] = {0x80, 0, 0, 0};   // PROFILE 2 (Complex): the CPU decoder refuses it
  c.codec_config = ConstByteView(complex_profile, 4);
  c.width = c.height = 64;
  CHECK(!session.codec->create_decoder(c));
  c.codec_config = ConstByteView();
  UniquePointer<hardware::IVideoDecoder> vc1 = session.codec->create_decoder(c);   // Advanced profile: the headers come in the stream
  CHECK(static_cast<bool>(vc1) && vc1->codec() == VideoCodec::Vc1);
  // A packet with nothing the CPU decoder takes.
  VideoPacket packet;
  packet.data = ConstByteView(junk, 4);
  CHECK(vc1->submit(packet) == SubmitResult::Invalid && vc1->statistics().errors == 1);
  CHECK(mpeg->submit(packet) == SubmitResult::Invalid);
  mpeg.reset();
  vc1.reset();
  session.codec->shutdown();
  c.codec = VideoCodec::Mpeg2;
  CHECK(!session.codec->create_decoder(c));   // closed
  // The engines' limits (Video.md 9).
  CHECK(NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Vc1, 2048, 1008) && !NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Vc1, 2064, 64));
  CHECK(!NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Vc1, 2048, 2048));   // 16384 macroblocks: above 8190
  CHECK(NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Mpeg2, 4032, 1024) && !NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Mpeg2, 4048, 64));
  CHECK(!NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Mpeg1, 720, 4064));
  session.finish();
}

}  // namespace

int main() {
  decode_stream("mpeg1_ibp.m1v");
  decode_stream("mpeg2_ibp.m2v");
  decode_stream("mpeg2_syn_fields.m2v");
  decode_stream("mpeg2_syn_fields_bff.m2v");
  decode_stream("mpeg2_interlaced.m2v");
  decode_stream("vc1_sm_ipb.rcv");
  decode_stream("vc1_adv_ipb.vc1");
  decode_stream("vc1_adv_fr_slices.vc1");
  decode_stream("vc1_adv_skip.vc1");
  decode_stream("vc1_adv_il_ipb.vc1");
  decode_stream("vc1_adv_fi_b.vc1");
  simple_profile_on_the_cpu();
  close_and_reopen();
  hang();
  refusals();
  return nvktest::report("NvKeplerVideoSessionsTest");
}
