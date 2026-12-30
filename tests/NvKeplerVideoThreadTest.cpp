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

// The decode core's locking with real threads (HostThreads, NvKeplerVideoDecode.hpp "Locking"): the core lock, then the owner's device
// lock, never the other way round. On the board of FakeNvKeplerVdRig.hpp, one core whose device lock is a real kernel::Mutex:
//   - a thread decoding an H.264 stream and another decoding an MPEG-2 stream, each on its own session, several times over;
//   - a thread closing and reopening the core under them (as NvKeplerInstance does at stop and start: without the device lock);
//   - a thread taking the device lock again and again and looking at the device meanwhile (the owner's own calls).
// Checked: no deadlock, every frame is either grey (its picture fell into a closed core: counted in the session's errors) or carries the
// marks of the jobs that decoded it in every row; the engines' model saw no protocol error; after the threads, both sessions decode a
// whole round again on the reopened core, and everything is given back.
// The core lock is fair, so the closing thread is not held off for long. How many pictures fall into a closed core depends on the scheduling: after a close the H.264 session waits for the next IDR picture
// and the MPEG-2 session for the next sequence header, so a round may also end with fewer frames.
// Run under ASan/UBSan by the unit check.
#include <atomic>
#include <thread>
#include "FakeNvKeplerVdRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoSessions.hpp"

using namespace nvkvd;
using hardware::DecoderConfig;
using hardware::PixelFormat;
using hardware::SubmitResult;
using hardware::VideoCodec;
using hardware::VideoFrame;
using hardware::VideoPacket;

namespace {

std::vector<std::vector<uint8_t>> h264_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) starts.push_back(i);
  std::vector<std::vector<uint8_t>> out;
  size_t begin = starts.empty() ? d.size() : starts[0];
  bool has_slice = false;
  for (const size_t at : starts) {
    const int type = d[at + 3] & 31;
    const bool slice = type == 1 || type == 5;
    const bool first = slice && at + 4 < d.size() && (d[at + 4] & 0x80) != 0;
    if (at != begin && has_slice && (first || type == 6 || type == 7 || type == 8 || type == 9)) {
      out.emplace_back(d.begin() + static_cast<long>(begin), d.begin() + static_cast<long>(at));
      begin = at;
      has_slice = false;
    }
    has_slice = has_slice || slice;
  }
  if (begin < d.size()) out.emplace_back(d.begin() + static_cast<long>(begin), d.end());
  return out;
}

std::vector<std::vector<uint8_t>> mpeg_pictures(const std::vector<uint8_t>& d) {
  std::vector<std::vector<uint8_t>> out;
  size_t begin = 0;
  bool slices = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if ((code == 0xb3 || code == 0xb8 || code == 0x00) && slices) {
      out.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
      slices = false;
    }
    if (code >= 0x01 && code <= 0xaf) slices = true;
  }
  out.emplace_back(d.begin() + long(begin), d.end());
  return out;
}

struct Tally {
  uint32_t frames = 0, grey = 0, unmarked = 0;
};

// FakeNvKeplerVp's marks: the first four luma bytes of rows 0 and 1 name what decoded each field, every other byte of the rows of that
// parity is FakeNvKeplerVp::value of it, the chroma pairs value ^ 0x5a, value ^ 0x3c.
void take(hardware::IVideoDecoder& dec, Tally* t) {
  VideoFrame f;
  while (dec.receive(&f)) {
    ++t->frames;
    if (f.plane[0][4] == 128 && f.plane[0][f.stride[0] + 4] == 128) {
      ++t->grey;
      continue;
    }
    auto at = [&](uint32_t row) {
      const uint8_t* p = f.plane[0] + uint64_t{row} * f.stride[0];
      return static_cast<int32_t>(p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24);
    };
    const int32_t mark[2] = {at(0), at(1)};
    bool marked = true;
    for (uint32_t y = 0; y < f.format.height; ++y) {
      const uint8_t v = FakeNvKeplerVp::value(mark[y & 1]);
      const uint8_t* row = f.plane[0] + uint64_t{y} * f.stride[0];
      for (uint32_t x = (y < 2 ? 4 : 0); x < f.format.width; ++x) marked = marked && row[x] == v;
    }
    for (uint32_t y = 0; y < f.format.height / 2; ++y) {
      const uint8_t v = FakeNvKeplerVp::value(mark[y & 1]);
      const uint8_t* row = f.plane[1] + uint64_t{y} * f.stride[1];
      marked = marked && row[0] == static_cast<uint8_t>(v ^ 0x5a) && row[1] == static_cast<uint8_t>(v ^ 0x3c);
    }
    t->unmarked += !marked;
  }
}

void play(hardware::IVideoDecoder& dec, const std::vector<std::vector<uint8_t>>& packets, Tally* t) {
  int64_t pts = 0;
  for (const auto& p : packets) {
    VideoPacket packet;
    packet.data = ConstByteView(p.data(), p.size());
    packet.pts_us = pts;
    pts += 1000;
    for (int tries = 0; tries < 64 && dec.submit(packet) == SubmitResult::Full; ++tries) take(dec, t);
    take(dec, t);
  }
  dec.flush();
  take(dec, t);
  dec.reset();
}

void threaded() {
  const std::vector<std::vector<uint8_t>> h264 = h264_units(read_file("tests/data/h264_bframes.h264"));
  const std::vector<std::vector<uint8_t>> mpeg = mpeg_pictures(read_file("tests/data/mpeg2_ibp.m2v"));
  CHECK(h264.size() > 4 && mpeg.size() > 4);
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  // The core with a real device lock (the instance's mutex in the driver).
  kernel::Mutex device_lock;
  rig.gpu.core = nullptr;
  rig.core = SharedPointer<NvKeplerVdCore>::make(rig.board.arena, rig.board.arena, rig.board.time, &device_lock);
  CHECK(static_cast<bool>(rig.core));
  if (!rig.core) return;
  rig.gpu.core = rig.core.get();
  CHECK(rig.core->open(rig.device, vd_config()));
  std::optional<NvKeplerVideoCodec> codec;
  codec.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  DecoderConfig dc;
  dc.output = PixelFormat::Nv12;
  dc.codec = VideoCodec::H264;
  UniquePointer<hardware::IVideoDecoder> avc = codec->create_decoder(dc);
  dc.codec = VideoCodec::Mpeg2;
  UniquePointer<hardware::IVideoDecoder> m2v = codec->create_decoder(dc);
  CHECK(static_cast<bool>(avc) && static_cast<bool>(m2v));
  if (!avc || !m2v) return;

  constexpr int kRounds = 3;
  std::atomic<int> playing{2};
  std::atomic<uint32_t> reopened{0}, failed_opens{0}, device_looks{0}, device_bad{0};
  Tally t_avc, t_m2v;
  std::thread a([&] {
    for (int i = 0; i < kRounds; ++i) {
      const Tally before = t_avc;
      play(*avc, h264, &t_avc);
      printf("    H.264 round %d: %u frames, %u grey\n", i, t_avc.frames - before.frames, t_avc.grey - before.grey);
    }
    playing.fetch_sub(1);
  });
  std::thread b([&] {
    for (int i = 0; i < kRounds; ++i) play(*m2v, mpeg, &t_m2v);
    playing.fetch_sub(1);
  });
  std::thread c([&] {
    // Close and reopen while the sessions run (without the device lock, as the owner does).
    while (playing.load() > 0 && reopened.load() < 6) {
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      rig.core->close();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (rig.core->open(rig.device, vd_config())) reopened.fetch_add(1);
      else failed_opens.fetch_add(1);
    }
  });
  std::thread d([&] {
    while (playing.load() > 0) {
      device_lock.lock();
      device_looks.fetch_add(1);
      if (!rig.device.running() || rig.device.fifo() == nullptr) device_bad.fetch_add(1);
      device_lock.unlock();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });
  a.join();
  b.join();
  c.join();
  d.join();
  printf("  H.264: %u frames (%u grey), MPEG-2: %u frames (%u grey), %u reopens, %u device looks, core: %s\n", t_avc.frames, t_avc.grey,
         t_m2v.frames, t_m2v.grey, reopened.load(), device_looks.load(), rig.core->status());
  CHECK(t_avc.frames > 0 && t_m2v.frames > 0 && t_avc.unmarked == 0 && t_m2v.unmarked == 0);
  CHECK(failed_opens.load() == 0 && device_bad.load() == 0 && device_looks.load() > 0);
  CHECK(avc->statistics().errors >= t_avc.grey && m2v->statistics().errors >= t_m2v.grey);
  // With the core open again and nobody else on it, both sessions decode a whole round on the engines.
  CHECK(rig.core->is_open());
  Tally after_avc, after_m2v;
  play(*avc, h264, &after_avc);
  play(*m2v, mpeg, &after_m2v);
  CHECK(after_avc.frames > 0 && after_avc.grey == 0 && after_avc.unmarked == 0);
  CHECK(after_m2v.frames > 0 && after_m2v.grey == 0 && after_m2v.unmarked == 0);
  const FakeNvKeplerVp& vp = rig.gpu.vp;
  CHECK(vp.order_errors == 0 && vp.slice_mismatches == 0 && vp.bad_streams == 0 && vp.wrong_kind == 0 && vp.unknown == 0);
  CHECK(vp.missing_references == 0 && vp.bad_references == 0 && rig.gpu.errors() == 0);
  printf("  model: %d missing, %d bad references, %d host errors, %d order\n", vp.missing_references, vp.bad_references, rig.gpu.errors(), vp.order_errors);
  avc.reset();
  m2v.reset();
  rig.core->close();
  codec.reset();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

}  // namespace

int main() {
  threaded();
  return nvktest::report("NvKeplerVideoThreadTest");
}
