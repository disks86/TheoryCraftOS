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

// H.264 decoding on NVDEC (NvTuringNvdecH264Decoder, NvTuringVideoCodec; status file item I6) against the engine model of
// tests/FakeNvTuringNvdec.hpp, which checks every method and structure field against the document and its own parse of the stream and
// decodes each picture from the references the session names. Every stream of tests/data that the CPU decoder takes (progressive,
// field pictures, MBAFF, PAFF, long-term references, MMCO, frame_num gaps, POC types 1 and 2, scaling matrices, monochrome, PCM, B
// pyramids) must come out of the session equal, frame for frame and in the same order, to the CPU decoder's output. Then: the output
// formats, an avcC stream, an error status, every engine failure (timeout, RC, no release, a restart under the session), allocation
// failure at every allocation, refused configurations, reset, and the device's info and sessions.
#include <stdio.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringNvdecH264.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoCodec.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware;
using namespace hardware::nv_turing;
using nvturingtest::FakeNvTuringNvdec;
using F = NvTuringFifoStatus;

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

bool start_at(ConstByteView d, uint64_t k) { return k + 3 <= d.size() && d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1; }

// Splits an Annex B stream into access units: a slice with first_mb_in_slice 0, or parameter sets / SEI / a delimiter after a slice,
// starts one.
bool next_access_unit(ConstByteView d, uint64_t* pos, ConstByteView* au) {
  uint64_t i = *pos;
  while (i < d.size() && !start_at(d, i)) ++i;
  if (i >= d.size()) return false;
  const uint64_t begin = i;
  bool has_slice = false;
  while (i < d.size()) {
    const uint64_t hdr = i + 3;
    if (hdr >= d.size()) {
      i = d.size();
      break;
    }
    const int t = d[hdr] & 31;
    const bool slice = t == 1 || t == 5;
    const bool first = slice && hdr + 1 < d.size() && (d[hdr + 1] & 0x80);
    if (i != begin && ((has_slice && (t == 6 || t == 7 || t == 8 || t == 9)) || (slice && first && has_slice))) break;
    has_slice = has_slice || slice;
    uint64_t j = hdr + 1;
    while (j < d.size() && !start_at(d, j)) ++j;
    i = j;
  }
  *au = d.subview(begin, i - begin);
  *pos = i;
  return true;
}

// The NAL units of an access unit (header byte on, trailing zero bytes off).
std::vector<std::vector<uint8_t>> nal_units(ConstByteView au) {
  std::vector<std::vector<uint8_t>> nals;
  for (uint64_t i = 0; i + 3 <= au.size();) {
    if (start_at(au, i)) {
      uint64_t j = i + 3;
      while (j + 3 <= au.size() && !start_at(au, j)) ++j;
      uint64_t end = j + 3 <= au.size() ? j : au.size();
      while (end > i + 3 && au[end - 1] == 0) --end;
      nals.emplace_back(au.data() + i + 3, au.data() + end);
      i = j;
    } else {
      ++i;
    }
  }
  return nals;
}

// NV12 bytes of a frame, row by row (tight).
std::vector<uint8_t> nv12_bytes(const VideoFrame& f) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < f.format.height; ++y) out.insert(out.end(), f.plane[0] + uint64_t{y} * f.stride[0], f.plane[0] + uint64_t{y} * f.stride[0] + f.format.width);
  for (uint32_t y = 0; y < f.format.chroma_height(); ++y)
    out.insert(out.end(), f.plane[1] + uint64_t{y} * f.stride[1], f.plane[1] + uint64_t{y} * f.stride[1] + 2 * f.format.chroma_width());
  return out;
}

// The same picture from the CPU decoder's I420.
std::vector<uint8_t> i420_as_nv12(const VideoFrame& f) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < f.format.height; ++y) out.insert(out.end(), f.plane[0] + uint64_t{y} * f.stride[0], f.plane[0] + uint64_t{y} * f.stride[0] + f.format.width);
  for (uint32_t y = 0; y < f.format.chroma_height(); ++y)
    for (uint32_t x = 0; x < f.format.chroma_width(); ++x) {
      out.push_back(f.plane[1][uint64_t{y} * f.stride[1] + x]);
      out.push_back(f.plane[2][uint64_t{y} * f.stride[2] + x]);
    }
  return out;
}

struct Reference {
  std::map<int64_t, std::vector<uint8_t>> nv12;
  std::vector<int64_t> order;
  std::vector<ConstByteView> aus;
  uint32_t width = 0, height = 0;
};

Reference run_software(allocators::IAllocator& a, ConstByteView stream) {
  Reference r;
  H264Decoder dec(a);
  auto take = [&]() {
    VideoFrame f;
    while (dec.receive(&f)) {
      r.nv12[f.pts_us] = i420_as_nv12(f);
      r.order.push_back(f.pts_us);
      r.width = f.format.width;
      r.height = f.format.height;
    }
  };
  uint64_t pos = 0;
  ConstByteView au;
  int64_t pts = 0;
  while (next_access_unit(stream, &pos, &au)) {
    r.aus.push_back(au);
    take();
    dec.decode(au, pts);
    pts += 1000;
    take();
  }
  dec.flush();
  take();
  return r;
}

// The session's output.
struct Output {
  std::map<int64_t, std::vector<uint8_t>> nv12;
  std::vector<int64_t> order;
  uint32_t submits_invalid = 0;
};

void drain(NvTuringNvdecH264Decoder& dec, Output* out) {
  VideoFrame f;
  while (dec.receive(&f)) {
    CHECK(f.format.pixel_format == PixelFormat::Nv12);
    out->nv12[f.pts_us] = nv12_bytes(f);
    out->order.push_back(f.pts_us);
  }
}

// Feeds the access units, the engine told the parameter sets seen so far before each.
void feed(NvTuringNvdecH264Decoder& dec, FakeNvTuringNvdec& engine, const std::vector<ConstByteView>& aus, Output* out, int64_t first_pts = 0,
          uint32_t limit = 0xffffffffu) {
  int64_t pts = first_pts;
  uint32_t n = 0;
  for (ConstByteView au : aus) {
    if (n++ >= limit) break;
    for (const auto& nal : nal_units(au)) {
      const int t = nal[0] & 31;
      if (t == 7 || t == 8) {
        engine.parameter_sets.insert(engine.parameter_sets.end(), {0, 0, 1});
        engine.parameter_sets.insert(engine.parameter_sets.end(), nal.begin(), nal.end());
      }
    }
    VideoPacket packet;
    packet.data = au;
    packet.pts_us = pts;
    SubmitResult r = dec.submit(packet);
    while (r == SubmitResult::Full) {
      drain(dec, out);
      r = dec.submit(packet);
    }
    if (r == SubmitResult::Invalid) ++out->submits_invalid;
    drain(dec, out);
    pts += 1000;
  }
}

DecoderConfig h264_config(PixelFormat output = PixelFormat::Nv12) {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = output;
  return c;
}

void print_violations(const FakeNvTuringNvdec& engine) {
  for (const auto& v : engine.violations) printf("    engine: %s\n", v.c_str());
}

void compare_stream(const char* name) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s", name);
  const std::vector<uint8_t> file = read_file(path);
  CHECK(!file.empty());
  if (file.empty()) return;
  drivertest::DmaArena arena(256ull << 20);
  const Reference ref = run_software(arena, ConstByteView(file.data(), file.size()));
  CHECK(!ref.order.empty());
  FakeNvTuringNvdec engine(arena);
  Output out;
  uint32_t errors = 0;
  {
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
    CHECK(dec.prepare());
    feed(dec, engine, ref.aus, &out);
    dec.flush();
    drain(dec, &out);
    CHECK(!dec.broken());
    errors = uint32_t(dec.statistics().errors);
    CHECK(dec.statistics().frames == out.order.size());
  }
  printf("  %s: %zu access units, %zu pictures (CPU %zu), %u executes, %u field pictures, %u most references, %u non-existing entries, %u self references%s\n",
         name, ref.aus.size(), out.order.size(), ref.order.size(), engine.executes, engine.field_pictures, engine.max_references, engine.non_existing_entries,
         engine.self_references, engine.saw_scaling_lists ? ", scaling lists" : "");
  CHECK(engine.clean());
  print_violations(engine);
  CHECK(errors == 0);
  CHECK(out.order == ref.order);
  uint32_t differ = 0;
  for (int64_t pts : ref.order) {
    const auto it = out.nv12.find(pts);
    if (it == out.nv12.end() || it->second != ref.nv12.at(pts)) ++differ;
  }
  if (differ) printf("    %u pictures differ from the CPU decoder\n", differ);
  CHECK(differ == 0);
  CHECK(engine.live_blocks == 0);   // the session gave every block back
  CHECK(engine.releases_written == engine.executes);
}

// The first stream with B pictures, for the cases below.
struct Stream {
  std::vector<uint8_t> file;
  Reference ref;
};
Stream load(allocators::IAllocator& a, const char* name) {
  Stream s;
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s", name);
  s.file = read_file(path);
  CHECK(!s.file.empty());
  s.ref = run_software(a, ConstByteView(s.file.data(), s.file.size()));
  return s;
}

void output_formats() {
  drivertest::DmaArena arena(256ull << 20);
  const Stream s = load(arena, "h264_bframes.h264");
  for (PixelFormat format : {PixelFormat::I420, PixelFormat::Bgra8888}) {
    FakeNvTuringNvdec engine(arena);
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config(format));
    CHECK(dec.prepare());
    uint32_t frames = 0, checked = 0;
    int64_t pts = 0;
    for (ConstByteView au : s.ref.aus) {
      for (const auto& nal : nal_units(au)) {
        const int t = nal[0] & 31;
        if (t == 7 || t == 8) {
          engine.parameter_sets.insert(engine.parameter_sets.end(), {0, 0, 1});
          engine.parameter_sets.insert(engine.parameter_sets.end(), nal.begin(), nal.end());
        }
      }
      VideoPacket p;
      p.data = au;
      p.pts_us = pts;
      pts += 1000;
      SubmitResult r;
      do {
        r = dec.submit(p);
        VideoFrame f;
        while (dec.receive(&f)) {
          ++frames;
          CHECK(f.format.pixel_format == format && f.format.width == s.ref.width && f.format.height == s.ref.height);
          // The conversion of the reference picture to the same format.
          VideoFrameBuffer nv12(arena), want(arena);
          CHECK(nv12.allocate({s.ref.width, s.ref.height, PixelFormat::Nv12}));
          const std::vector<uint8_t>& bytes = s.ref.nv12.at(f.pts_us);
          CHECK(nv12.plane(0).copy_from(ConstByteView(bytes.data(), uint64_t{s.ref.width} * s.ref.height)));
          CHECK(nv12.plane(1).copy_from(ConstByteView(bytes.data() + uint64_t{s.ref.width} * s.ref.height, bytes.size() - uint64_t{s.ref.width} * s.ref.height)));
          VideoFrame in = nv12.frame(f.pts_us);
          in.limited_range = true;
          CHECK(want.allocate({s.ref.width, s.ref.height, format}));
          CHECK(convert_frame(in, want));
          const VideoFrame w = want.frame();
          bool same = true;
          for (uint32_t p2 = 0; p2 < w.format.plane_count(); ++p2)
            for (uint32_t y = 0; y < w.format.plane_height(p2); ++y)
              same = same && memcmp(w.plane[p2] + uint64_t{y} * w.stride[p2], f.plane[p2] + uint64_t{y} * f.stride[p2], w.format.plane_stride(p2)) == 0;
          CHECK(same);
          ++checked;
        }
      } while (r == SubmitResult::Full);
    }
    dec.flush();
    VideoFrame f;
    while (dec.receive(&f)) ++frames;
    CHECK(frames == s.ref.order.size() && checked > 0);
    CHECK(dec.output_format().pixel_format == format && dec.output_format().width == s.ref.width);
  }
}

// An MP4/AVI-style stream: the avcC record from the first SPS and PPS, then length-prefixed NAL units without parameter sets. The
// session's buffers exist after prepare().
void avcc_stream() {
  drivertest::DmaArena arena(256ull << 20);
  const Stream s = load(arena, "h264_bframes.h264");
  std::vector<uint8_t> sps, pps;
  std::vector<std::vector<uint8_t>> packets;
  for (ConstByteView au : s.ref.aus) {
    std::vector<uint8_t> out;
    for (const auto& nal : nal_units(au)) {
      const int t = nal[0] & 31;
      if (t == 7 && sps.empty()) sps = nal;
      if (t == 8 && pps.empty()) pps = nal;
      if (t == 7 || t == 8) continue;
      const uint32_t n = uint32_t(nal.size());
      out.insert(out.end(), {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)});
      out.insert(out.end(), nal.begin(), nal.end());
    }
    packets.push_back(out);
  }
  std::vector<uint8_t> avcc = {1, sps[1], sps[2], sps[3], 0xff, 0xe1, uint8_t(sps.size() >> 8), uint8_t(sps.size())};
  avcc.insert(avcc.end(), sps.begin(), sps.end());
  avcc.insert(avcc.end(), {1, uint8_t(pps.size() >> 8), uint8_t(pps.size())});
  avcc.insert(avcc.end(), pps.begin(), pps.end());
  FakeNvTuringNvdec engine(arena);
  engine.parameter_sets = {0, 0, 1};
  engine.parameter_sets.insert(engine.parameter_sets.end(), sps.begin(), sps.end());
  engine.parameter_sets.insert(engine.parameter_sets.end(), {0, 0, 1});
  engine.parameter_sets.insert(engine.parameter_sets.end(), pps.begin(), pps.end());
  DecoderConfig c = h264_config();
  c.codec_config = ConstByteView(avcc.data(), avcc.size());
  NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, c);
  CHECK(dec.prepare());
  CHECK(engine.live_blocks == 8);   // the session buffers before any packet
  CHECK(dec.output_format().width == s.ref.width && dec.output_format().height == s.ref.height);
  Output out;
  int64_t pts = 0;
  for (const auto& p : packets) {
    VideoPacket packet;
    packet.data = ConstByteView(p.data(), p.size());
    packet.pts_us = pts;
    pts += 1000;
    SubmitResult r = dec.submit(packet);
    while (r == SubmitResult::Full) {
      drain(dec, &out);
      r = dec.submit(packet);
    }
    CHECK(r == SubmitResult::Accepted);
    drain(dec, &out);
  }
  dec.flush();
  drain(dec, &out);
  CHECK(out.order == s.ref.order);
  for (int64_t t : s.ref.order) CHECK(out.nv12[t] == s.ref.nv12.at(t));
  CHECK(engine.clean());
  print_violations(engine);
}

// Errors the engine reports (concealed) are counted; the pictures are output as written.
void error_status() {
  drivertest::DmaArena arena(256ull << 20);
  const Stream s = load(arena, "h264_bframes.h264");
  FakeNvTuringNvdec engine(arena);
  engine.error_status = 0x2;
  engine.mbs_in_error = 3;
  NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
  CHECK(dec.prepare());
  Output out;
  feed(dec, engine, s.ref.aus, &out);
  dec.flush();
  drain(dec, &out);
  CHECK(!dec.broken());
  CHECK(dec.statistics().errors == engine.executes);
  CHECK(dec.last_status().error_status == 0x2 && dec.last_status().mbs_in_error == 3 && !dec.last_status().ok());
  CHECK(out.order == s.ref.order);
  for (int64_t t : s.ref.order) CHECK(out.nv12[t] == s.ref.nv12.at(t));
}

// The engine fails at the fourth picture in each way: that picture is mid-grey, the session is broken and refuses the rest, the pictures
// before it are still there.
void engine_failures() {
  drivertest::DmaArena arena(256ull << 20);
  const Stream s = load(arena, "h264_bframes.h264");
  enum Way { Timeout, Killed, NoRelease, Restart, Stopped };
  for (Way way : {Timeout, Killed, NoRelease, Restart, Stopped}) {
    FakeNvTuringNvdec engine(arena);
    {
      NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
      CHECK(dec.prepare());
      Output out;
      feed(dec, engine, s.ref.aus, &out, 0, 3);
      CHECK(!dec.broken() && engine.executes == 3);
      switch (way) {
        case Timeout: engine.run_result = F::Timeout; break;
        case Killed: engine.run_result = F::Killed; break;
        case NoRelease: engine.skip_release = true; break;
        case Restart: ++engine.generation; break;
        case Stopped: engine.running = false; break;
      }
      std::vector<ConstByteView> rest(s.ref.aus.begin() + 3, s.ref.aus.end());
      const uint64_t errors = dec.statistics().errors;
      feed(dec, engine, rest, &out, 3000);
      CHECK(dec.broken());
      CHECK(dec.statistics().errors > errors);
      CHECK(out.submits_invalid == rest.size() - 1);   // the picture that failed was accepted, everything after refused
      dec.flush();
      drain(dec, &out);
      // The pictures decoded before the failure come out right; the failed one is grey.
      uint32_t grey = 0, right = 0;
      for (const auto& [pts, bytes] : out.nv12) {
        bool all_grey = true;
        for (uint8_t b : bytes) all_grey = all_grey && b == 128;
        grey += all_grey;
        right += bytes == s.ref.nv12.at(pts);
      }
      // (A stopped or restarted engine is noticed before the picture starts: nothing of it is output.)
      CHECK(grey == (way == Restart || way == Stopped ? 0u : 1u) && right + grey == out.nv12.size());
      if (way == Restart || way == Stopped) CHECK(engine.executes == 3);   // nothing reached the engine
    }
    engine.running = true;
    CHECK(engine.live_blocks == 0);
  }
}

// Memory running out at every allocation of the stream's start and of its pictures: the packet is refused or the picture counted as an
// error, and everything is given back.
void allocation_failures() {
  drivertest::DmaArena arena(256ull << 20);
  const Stream s = load(arena, "h264_bframes.h264");
  int at = 0;
  for (;; ++at) {
    FakeNvTuringNvdec engine(arena);
    bool failed = true;
    {
      NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
      CHECK(dec.prepare());
      engine.fail_allocation = at;
      Output out;
      feed(dec, engine, s.ref.aus, &out);
      failed = dec.statistics().errors > 0 || out.submits_invalid > 0;
      CHECK(failed || engine.fail_allocation >= 0);   // a failure that happened is seen; past the last allocation nothing fails
      CHECK(engine.clean());
    }
    CHECK(engine.live_blocks == 0);
    if (!failed) break;
  }
  CHECK(at >= 12);   // 8 session buffers and the surfaces of the references and the current picture
}

// Configurations the session refuses at prepare(), and a stream after reset().
void refusals_and_reset() {
  drivertest::DmaArena arena(256ull << 20);
  FakeNvTuringNvdec engine(arena);
  {
    DecoderConfig c = h264_config();
    c.codec = VideoCodec::Hevc;
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, c);
    CHECK(!dec.prepare());
  }
  {
    DecoderConfig c = h264_config();
    c.width = 8192;
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, c);
    CHECK(!dec.prepare());
  }
  {
    const uint8_t bad[] = {1, 2, 3};
    DecoderConfig c = h264_config();
    c.codec_config = ConstByteView(bad, sizeof bad);
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, c);
    CHECK(!dec.prepare());
  }
  {
    engine.cls = 0xc5b7;   // an NVENC class is no decoder
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
    CHECK(!dec.prepare());
    engine.cls = 0xc5b0;
  }
  {
    engine.running = false;
    NvTuringNvdecH264Decoder dec(arena, engine, engine.chip, h264_config());
    CHECK(!dec.prepare());
    VideoPacket p;
    CHECK(dec.submit(p) == SubmitResult::Invalid);
    engine.running = true;
  }
  // reset(): pictures after it are dropped until an IDR picture; the stream then decodes from there as the CPU decoder decodes it.
  const Stream s = load(arena, "h264_bframes.h264");
  FakeNvTuringNvdec engine2(arena);
  NvTuringNvdecH264Decoder dec(arena, engine2, engine2.chip, h264_config());
  CHECK(dec.prepare());
  Output out;
  feed(dec, engine2, s.ref.aus, &out, 0, 5);
  dec.reset();
  out = Output();
  std::vector<ConstByteView> rest(s.ref.aus.begin() + 5, s.ref.aus.end());
  feed(dec, engine2, rest, &out, 5000);
  dec.flush();
  drain(dec, &out);
  CHECK(!dec.broken());
  for (const auto& [pts, bytes] : out.nv12) CHECK(pts >= 5000);
  CHECK(engine2.clean());
}

// The device: what it offers with the engine up and down, its sessions.
void device() {
  drivertest::DmaArena arena(256ull << 20);
  FakeNvTuringNvdec engine(arena);
  NvTuringVideoCodec codec(arena, engine, engine.chip, PciAddress{3, 0, 0}, 8ull << 30);
  CHECK(codec.initialize());
  CHECK(codec.info().hardware_engine && codec.info().accelerated);
  CHECK(codec.can_decode(VideoCodec::H264) && !codec.can_decode(VideoCodec::Hevc) && !codec.can_encode(VideoCodec::H264));
  CHECK(codec.info().accelerated_decode_codecs == codec_mask(VideoCodec::H264) && codec.info().max_width == 4096);
  PciAddress where{};
  CHECK(codec.gpu_location(&where) && where.bus == 3 && codec.gpu_memory_bytes() == (8ull << 30));
  {
    UniquePointer<IVideoDecoder> d = codec.create_decoder(h264_config());
    CHECK(d && d->codec() == VideoCodec::H264);
    DecoderConfig hevc = h264_config();
    hevc.codec = VideoCodec::Hevc;
    CHECK(!codec.create_decoder(hevc));
    EncoderConfig e;
    e.codec = VideoCodec::H264;
    CHECK(!codec.create_encoder(e));
  }
  engine.running = false;
  CHECK(codec.info().hardware_engine && !codec.info().accelerated && codec.info().decode_codecs == 0);
  CHECK(!codec.create_decoder(h264_config()));
  codec.shutdown();
  CHECK(engine.live_blocks == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const char* streams[] = {"h264_bframes.h264", "h264_cavlc.h264", "h264_cqm.h264", "h264_intra.h264", "h264_ltr.h264", "h264_noise.h264",
                           "h264_dxva_gaps.h264", "h264_dxva_gaps_p.h264", "h264_dxva_poc1.h264", "h264_dxva_poc2.h264", "h264_dxva_pyramid.h264",
                           "h264_fields_cavlc.h264", "h264_fields_mmco.h264", "h264_mbaff_cabac.h264", "h264_mbaff_cavlc.h264", "h264_mbaff_ci.h264",
                           "h264_paff_mbaff_cabac.h264", "h264_picaff_cabac.h264", "h264_mono_cabac.h264", "h264_mono_cavlc.h264",
                           "h264_pcm_cabac.h264", "h264_pcm_cavlc.h264"};
  for (const char* name : streams) compare_stream(name);
  output_formats();
  avcc_stream();
  error_status();
  engine_failures();
  allocation_failures();
  refusals_and_reset();
  device();
  return nvturingtest::report("NvTuringNvdecTest");
}
