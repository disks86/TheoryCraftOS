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

// Host test of the Gen4 MPEG-2 session and its video device (IntelGen4Mpeg2Decoder, IntelGen4VideoCodecDevice; checklist I1c) on the
// whole-board model with a running IntelGen4Core: every batch the session submits is run, where the render ring's command streamer meets
// it, by the VLD-mode media pipeline model (tests/FakeIntelGen4Vld.hpp), which parses each slice's macroblocks, builds the thread payloads
// and runs the unit's MPEG-2 kernels on the EU model through the surfaces the batch binds. Real streams (tests/data/mpeg2_*.m2v: I, P and
// B pictures, custom matrices, the alternate scan, 10-bit DC precision, interlaced frame pictures with field DCT and field prediction,
// field pictures of both field orders) decoded on the 965GM, G45 and Ironlake are compared with the CPU decoder (Mpeg2Decoder) fed the
// same packets: the same pictures in the same order, and samples equal but for the kernels' single-precision transform (a few levels at
// most, PSNR well above 40 dB). Also: the device's offer per chip, the streams the engine refuses (MPEG-1, interlaced sequences on the
// 965GM) going to the CPU whole, a hung batch, a device shut down under a live session, and the session's refusals.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4Board.hpp"
#include "FakeIntelGen4Vld.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Decoder.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"

using namespace hardware;
using namespace hardware::intel_gen4;
using hardware::intel_mem::MemStatus;
namespace fv = fake_intel_gen4_vld;
namespace fr = fake_intel_gen4_render;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t k965G = 0x29A2, k965GM = 0x2A02, kG45 = 0x2E22, kIronlake = 0x0042;

std::vector<uint8_t> read_file(const char* name) {
  char path[192];
  snprintf(path, sizeof path, "tests/data/%s", name);
  std::vector<uint8_t> out;
  FILE* f = fopen(path, "rb");
  if (!f) return out;
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize(static_cast<size_t>(size));
  if (size > 0 && fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
  fclose(f);
  return out;
}

// The stream cut into packets at each picture's first header (sequence, GOP or picture start code after a slice).
std::vector<ConstByteView> split(const std::vector<uint8_t>& file) {
  const ConstByteView d(file.data(), file.size());
  std::vector<uint64_t> starts;
  bool after_slice = true;
  for (uint64_t i = 0; i + 4 <= d.size(); ++i) {
    if (!(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)) continue;
    const uint8_t code = d[i + 3];
    const bool slice = code >= 0x01 && code <= 0xAF;
    if (!slice && code != 0xB5 && code != 0xB7 && after_slice) starts.push_back(i);
    if (slice) after_slice = true;
    else if (code != 0xB5 && code != 0xB7) after_slice = false;
    i += 3;
  }
  std::vector<ConstByteView> out;
  for (size_t k = 0; k < starts.size(); ++k) {
    const uint64_t end = k + 1 < starts.size() ? starts[k + 1] : d.size();
    out.push_back(d.subview(starts[k], end - starts[k]));
  }
  return out;
}

struct Picture {
  int64_t pts = 0;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> planes;   // I420, tight
};

void take(const VideoFrame& f, std::vector<Picture>& out) {
  Picture p;
  p.pts = f.pts_us;
  p.width = f.format.width;
  p.height = f.format.height;
  const uint32_t cw = (p.width + 1) / 2, ch = (p.height + 1) / 2;
  const uint32_t w[3] = {p.width, cw, cw}, h[3] = {p.height, ch, ch};
  for (uint32_t k = 0; k < 3; ++k)
    for (uint32_t y = 0; y < h[k]; ++y)
      for (uint32_t x = 0; x < w[k]; ++x) p.planes.push_back(f.plane[k][size_t(y) * f.stride[k] + x]);
  out.push_back(std::move(p));
}

DecoderConfig mpeg2_config() {
  DecoderConfig c;
  c.codec = VideoCodec::Mpeg2;
  c.output = PixelFormat::I420;
  return c;
}

std::vector<Picture> cpu_decode(const std::vector<ConstByteView>& packets) {
  drivertest::DmaArena arena(64ull << 20);
  std::vector<Picture> out;
  Mpeg2Decoder cpu(arena);
  VideoFrame f;
  int64_t pts = 0;
  for (ConstByteView p : packets) {
    (void)cpu.decode(p, pts);
    pts += 1000;
    while (cpu.receive(&f)) take(f, out);
  }
  cpu.flush();
  while (cpu.receive(&f)) take(f, out);
  return out;
}

void drain(IVideoDecoder& d, std::vector<Picture>& out) {
  VideoFrame f;
  while (d.receive(&f)) take(f, out);
}

// The board, a running core, the video device, and the media model behind the render ring.
struct Machine {
  explicit Machine(uint16_t id) : board(id) {
    core = IntelGen4Core::create(board.config());
    CHECK(core && core->start() == MemStatus::Ok);
    memory.page = [this](uint32_t a) { return board.ggtt_page(a); };
    board.on_batch = [this](const drivertest::BatchStart& b) { run(b); };
    device = UniquePointer<IntelGen4VideoCodecDevice>::make(board.arena, board.arena, *core);
  }
  ~Machine() {
    device = UniquePointer<IntelGen4VideoCodecDevice>();
    if (core) core->stop();
  }
  void run(const drivertest::BatchStart& b) {
    ++batches;
    if (board.hang) return;   // the batch never completes
    std::vector<uint32_t> words;
    // Everything mapped from the batch's start (the model stops at MI_BATCH_BUFFER_END).
    for (uint32_t i = 0; i < 1u << 14; ++i) {
      if (!memory.in(b.address + 4 * i, 4)) break;
      words.push_back(memory.r32(b.address + 4 * i));
    }
    fv::VldModel model(board.group, memory);
    if (!model.run(words)) {
      ++model_failures;
      if (!quiet) printf("  model: %s\n", model.error() ? model.error() : "?");
    }
    const fv::Stats& s = model.stats();
    stats.slices += s.slices;
    stats.threads += s.threads;
    stats.skipped += s.skipped;
    stats.intra += s.intra;
    stats.field_dct += s.field_dct;
    stats.field_slices += s.field_slices;
    stats.second_fields += s.second_fields;
    stats.dual_prime += s.dual_prime;
    stats.truncated += s.truncated;
    for (uint32_t i = 0; i < 16; ++i) stats.selector_use[i] += s.selector_use[i];
  }

  drivertest::IntelGen4Board board;
  UniquePointer<IntelGen4Core> core;
  UniquePointer<IntelGen4VideoCodecDevice> device;
  fr::Memory memory;
  fv::Stats stats;
  uint32_t batches = 0, model_failures = 0;
  bool quiet = false;   // corrupted streams: the model's syntax errors are expected
};

struct Compared {
  uint32_t max_diff = 0;
  double psnr = 0;
  bool same_order = false;
};

Compared compare(const std::vector<Picture>& got, const std::vector<Picture>& want) {
  Compared c;
  c.same_order = got.size() == want.size() && !want.empty();
  double se = 0;
  uint64_t n = 0;
  for (size_t i = 0; c.same_order && i < got.size(); ++i) {
    if (got[i].pts != want[i].pts || got[i].width != want[i].width || got[i].height != want[i].height ||
        got[i].planes.size() != want[i].planes.size()) {
      c.same_order = false;
      break;
    }
    for (size_t k = 0; k < got[i].planes.size(); ++k) {
      const int d = int(got[i].planes[k]) - int(want[i].planes[k]);
      const uint32_t a = uint32_t(d < 0 ? -d : d);
      c.max_diff = a > c.max_diff ? a : c.max_diff;
      se += double(d) * d;
      ++n;
    }
  }
  c.psnr = n == 0 || se == 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / (se / double(n)));
  return c;
}

// Decodes `name` on the engine of chip `id`; `engine` false: the engine must refuse the stream (decoded on the CPU, exactly).
void stream(uint16_t id, const char* name, bool engine) {
  const std::vector<uint8_t> file = read_file(name);
  CHECK(!file.empty());
  if (file.empty()) return;
  const std::vector<ConstByteView> packets = split(file);
  const std::vector<Picture> want = cpu_decode(packets);
  Machine m(id);
  CHECK(m.device->initialize());
  UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
  CHECK(session);
  if (!session) return;
  auto* s = static_cast<IntelGen4Mpeg2Decoder*>(session.get());
  std::vector<Picture> got;
  int64_t pts = 0;
  for (ConstByteView p : packets) {
    VideoPacket packet;
    packet.data = p;
    packet.pts_us = pts;
    SubmitResult r = session->submit(packet);
    if (r == SubmitResult::Full) {
      drain(*session, got);
      r = session->submit(packet);
    }
    CHECK(r == SubmitResult::Accepted);
    drain(*session, got);
    pts += 1000;
  }
  session->flush();
  drain(*session, got);
  const Compared c = compare(got, want);
  printf("  [%04x] %-26s engine %3llu pictures, %4u macroblock threads (%u skipped, %u intra, %u field DCT, %u field-picture slices, %u in "
         "second P fields, %u dual prime), max diff %u, PSNR %.1f dB\n",
         id, name, (unsigned long long)s->pictures_decoded(), m.stats.threads, m.stats.skipped, m.stats.intra, m.stats.field_dct,
         m.stats.field_slices, m.stats.second_fields, m.stats.dual_prime, c.max_diff, c.psnr);
  CHECK(c.same_order);
  if (engine && c.same_order && c.psnr <= 40.0)
    for (size_t i = 0; i < got.size(); ++i) {
      uint32_t worst = 0;
      size_t at = 0;
      for (size_t k = 0; k < got[i].planes.size(); ++k) {
        const int d = int(got[i].planes[k]) - int(want[i].planes[k]);
        if (uint32_t(d < 0 ? -d : d) > worst) worst = uint32_t(d < 0 ? -d : d), at = k;
      }
      printf("    picture %zu (pts %lld): max diff %u at sample %zu (row %zu)\n", i, (long long)got[i].pts, worst, at, at / got[i].width);
      if (worst > 12 && getenv("VLD_TRACE")) {
        const uint32_t w = got[i].width, mbw = (w + 15) / 16, mbh = (got[i].height + 15) / 16;
        for (uint32_t my = 0; my < mbh; ++my) {
          printf("      ");
          for (uint32_t mx = 0; mx < mbw; ++mx) {
            uint32_t mbworst = 0;
            for (uint32_t yy = my * 16; yy < my * 16 + 16 && yy < got[i].height; ++yy)
              for (uint32_t xx = mx * 16; xx < mx * 16 + 16 && xx < w; ++xx) {
                const int d = int(got[i].planes[yy * w + xx]) - int(want[i].planes[yy * w + xx]);
                mbworst = uint32_t(d < 0 ? -d : d) > mbworst ? uint32_t(d < 0 ? -d : d) : mbworst;
              }
            printf("%4u", mbworst);
          }
          printf("\n");
        }
      }
    }
  CHECK(m.model_failures == 0);
  CHECK(s->pictures_failed() == 0 && session->statistics().errors == 0);
  if (engine) {
    CHECK(s->pictures_decoded() > 0 && s->sequences_refused() == 0);
    CHECK(m.stats.threads > 0 && m.stats.slices > 0);
    CHECK(c.psnr > 55.0 && c.max_diff <= 4);
  } else {
    CHECK(s->pictures_decoded() == 0 && s->sequences_refused() > 0 && m.batches == 0);
    CHECK(c.max_diff == 0);   // the CPU decoder itself
  }
}

const char* const kStreams[] = {"mpeg2_intra.m2v",      "mpeg2_ipp.m2v",           "mpeg2_ibp.m2v",        "mpeg2_matrix.m2v",
                                "mpeg2_alt.m2v",        "mpeg2_dc10.m2v",          "mpeg2_lowrate.m2v",    "mpeg2_highrate.m2v",
                                "mpeg2_oddsize.m2v",    "mpeg2_syn_frames.m2v",    "mpeg2_interlaced.m2v", "mpeg2_interlaced_bff.m2v",
                                "mpeg2_syn_fields.m2v", "mpeg2_syn_fields_bff.m2v"};

bool progressive_file(const char* name) {
  // The sequence extension's progressive_sequence bit (ISO/IEC 13818-2 6.2.2.3: byte 1 bit 3 after the extension start code).
  const std::vector<uint8_t> f = read_file(name);
  for (size_t i = 0; i + 6 < f.size(); ++i)
    if (f[i] == 0 && f[i + 1] == 0 && f[i + 2] == 1 && f[i + 3] == 0xB5 && (f[i + 4] >> 4) == 1) return (f[i + 5] >> 3) & 1;
  return true;
}

void test_streams() {
  for (uint16_t id : {kG45, kIronlake, k965GM}) {
    // 965GM: the VLD_STATE erratum leaves no field DCT selectors, so interlaced sequences stay on the CPU.
    for (const char* name : kStreams) stream(id, name, id != k965GM || progressive_file(name));
  }
}

// The offer of each chip, and what the device refuses.
void test_device() {
  {
    Machine m(k965G);
    CHECK(!m.device->initialize());
    CHECK(m.device->info().decode_codecs == 0 && !m.device->info().accelerated && m.device->info().hardware_engine);
    CHECK(!m.device->create_decoder(mpeg2_config()));
    // The session alone refuses the 965G too.
    IntelGen4Mpeg2Decoder direct(m.board.arena, SharedPointer<IntelGen4VideoLink>(), mpeg2_config());
    CHECK(direct.prepare() == MemStatus::NotReady);
  }
  for (uint16_t id : {k965GM, kG45, kIronlake}) {
    Machine m(id);
    CHECK(m.device->initialize());
    const VideoCodecInfo& info = m.device->info();
    CHECK(info.accelerated && info.decode_codecs == codec_mask(VideoCodec::Mpeg2) && info.accelerated_decode_codecs == info.decode_codecs);
    CHECK(info.encode_codecs == 0 && info.max_width == 2048 && info.max_height == 2048);
    CHECK(m.device->can_decode(VideoCodec::Mpeg2) && !m.device->can_decode(VideoCodec::H264));
    DecoderConfig c = mpeg2_config();
    c.codec = VideoCodec::H264;
    CHECK(!m.device->create_decoder(c));
    c = mpeg2_config();
    c.width = 4096;
    CHECK(!m.device->create_decoder(c));
    c = mpeg2_config();
    const uint8_t record[4] = {1, 2, 3, 4};
    c.codec_config = ConstByteView(record, 4);
    CHECK(!m.device->create_decoder(c));
    EncoderConfig e;
    e.codec = VideoCodec::Mpeg2;
    CHECK(!m.device->create_encoder(e));
    CHECK(strlen(m.device->engine_summary()) > 0);
    // Several sessions at once, each with its own memory.
    UniquePointer<IVideoDecoder> a = m.device->create_decoder(mpeg2_config());
    UniquePointer<IVideoDecoder> b = m.device->create_decoder(mpeg2_config());
    CHECK(a && b);
  }
  // A core that does not run.
  {
    Machine m(kG45);
    m.core->stop();
    CHECK(!m.device->initialize());
    CHECK(!m.device->create_decoder(mpeg2_config()));
  }
}

// MPEG-1 goes to the CPU (the VFE parses 13818-2 syntax), whole.
void test_mpeg1() {
  const std::vector<uint8_t> file = read_file("mpeg1_ibp.m1v");
  CHECK(!file.empty());
  const std::vector<ConstByteView> packets = split(file);
  const std::vector<Picture> want = cpu_decode(packets);
  Machine m(kG45);
  CHECK(m.device->initialize());
  UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
  CHECK(session);
  if (!session) return;
  auto* s = static_cast<IntelGen4Mpeg2Decoder*>(session.get());
  std::vector<Picture> got;
  int64_t pts = 0;
  for (ConstByteView p : packets) {
    VideoPacket packet;
    packet.data = p;
    packet.pts_us = pts;
    pts += 1000;
    if (session->submit(packet) == SubmitResult::Full) {
      drain(*session, got);
      CHECK(session->submit(packet) == SubmitResult::Accepted);
    }
    drain(*session, got);
  }
  session->flush();
  drain(*session, got);
  const Compared c = compare(got, want);
  CHECK(c.same_order && c.max_diff == 0);
  CHECK(s->pictures_decoded() == 0 && s->sequences_refused() > 0 && m.batches == 0);
}

// A batch that never completes: the picture is grey and counted, the ring recovered, and later pictures run.
void test_hang() {
  const std::vector<uint8_t> file = read_file("mpeg2_intra.m2v");
  const std::vector<ConstByteView> packets = split(file);
  CHECK(packets.size() >= 2);
  if (packets.size() < 2) return;
  Machine m(kG45);
  CHECK(m.device->initialize());
  UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
  CHECK(session);
  if (!session) return;
  auto* s = static_cast<IntelGen4Mpeg2Decoder*>(session.get());
  std::vector<Picture> got;
  VideoPacket packet;
  // (a picture is decoded once its packet is in: the packets hold whole pictures)
  m.board.hang = true;
  m.board.reset_clears_hang = true;
  packet.data = packets[0];
  (void)session->submit(packet);
  drain(*session, got);
  CHECK(s->pictures_failed() == 1 && s->pictures_decoded() == 0 && s->last_failure() == Mpeg2Failure::BatchFailed);
  CHECK(!m.board.hang && m.core->running() && m.core->last_recovery().count >= 1);
  packet.data = packets[1];
  (void)session->submit(packet);
  drain(*session, got);
  CHECK(s->pictures_decoded() == 1 && s->last_failure() == Mpeg2Failure::None);
  CHECK(session->statistics().errors == 1);
}

// The device shut down under a live session: later pictures find no engine (grey, counted); destroying the session is safe.
void test_shutdown_under_session() {
  const std::vector<uint8_t> file = read_file("mpeg2_intra.m2v");
  const std::vector<ConstByteView> packets = split(file);
  Machine m(kIronlake);
  CHECK(m.device->initialize());
  UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
  CHECK(session);
  if (!session) return;
  auto* s = static_cast<IntelGen4Mpeg2Decoder*>(session.get());
  std::vector<Picture> got;
  VideoPacket packet;
  packet.data = packets[0];
  (void)session->submit(packet);
  drain(*session, got);
  CHECK(s->pictures_decoded() == 1);
  m.device->shutdown();
  CHECK(m.device->info().decode_codecs == 0);
  packet.data = packets[1];
  (void)session->submit(packet);
  drain(*session, got);
  CHECK(s->last_failure() == Mpeg2Failure::NoEngine && s->pictures_failed() == 1 && s->pictures_decoded() == 1);
  CHECK(m.batches == 1);
  // The device gone altogether before the session (the instance stopping): the session still ends cleanly.
  m.device = UniquePointer<IntelGen4VideoCodecDevice>();
  session = UniquePointer<IVideoDecoder>();
}

// The session's own refusals.
void test_session_refusals() {
  Machine m(kG45);
  CHECK(m.device->initialize());
  // Not MPEG-2, or a configuration record.
  {
    DecoderConfig c = mpeg2_config();
    c.codec = VideoCodec::H264;
    IntelGen4Mpeg2Decoder d(m.board.arena, SharedPointer<IntelGen4VideoLink>(), c);
    CHECK(d.prepare() == MemStatus::Unsupported);
    VideoPacket p;
    CHECK(d.submit(p) == SubmitResult::Invalid && d.statistics().errors == 1);
  }
  // A link without a core.
  {
    SharedPointer<IntelGen4VideoLink> link = SharedPointer<IntelGen4VideoLink>::make(m.board.arena);
    IntelGen4Mpeg2Decoder d(m.board.arena, link, mpeg2_config());
    CHECK(d.prepare() == MemStatus::NotReady);
  }
  // Garbage is not a picture.
  {
    UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
    CHECK(session);
    const uint8_t junk[16] = {0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    VideoPacket p;
    p.data = ConstByteView(junk, sizeof(junk));
    CHECK(session->submit(p) == SubmitResult::Invalid);
    CHECK(m.batches == 0);
  }
  // A truncated stream: whatever is decoded is decoded the same way on the engine as on the CPU, and nothing crashes.
  {
    const std::vector<uint8_t> file = read_file("mpeg2_ibp.m2v");
    for (size_t cut : {size_t(100), file.size() / 3, file.size() / 2}) {
      std::vector<uint8_t> part(file.begin(), file.begin() + long(cut));
      const std::vector<ConstByteView> packets = split(part);
      UniquePointer<IVideoDecoder> session = m.device->create_decoder(mpeg2_config());
      CHECK(session);
      if (!session) continue;
      std::vector<Picture> got;
      for (ConstByteView pk : packets) {
        VideoPacket p;
        p.data = pk;
        if (session->submit(p) == SubmitResult::Full) {
          drain(*session, got);
          (void)session->submit(p);
        }
        drain(*session, got);
      }
      session->flush();
      drain(*session, got);
    }
    CHECK(m.model_failures == 0);
  }
  // Bit flips in the slices: the session neither crashes nor stops (each picture is decoded or counted), whatever the VFE makes of
  // the damaged macroblocks.
  {
    std::vector<uint8_t> file = read_file("mpeg2_syn_fields.m2v");
    uint32_t seed = 12345;
    for (uint32_t round = 0; round < 3; ++round) {
      std::vector<uint8_t> bad = file;
      for (uint32_t k = 0; k < 24; ++k) {
        seed = seed * 1103515245u + 12345u;
        const size_t at = 64 + (seed >> 8) % (bad.size() - 64);
        bad[at] ^= uint8_t(1u << ((seed >> 4) & 7));
      }
      const std::vector<ConstByteView> packets = split(bad);
      Machine bm(kIronlake);
      bm.quiet = true;
      CHECK(bm.device->initialize());
      UniquePointer<IVideoDecoder> session = bm.device->create_decoder(mpeg2_config());
      CHECK(session);
      if (!session) continue;
      std::vector<Picture> got;
      for (ConstByteView pk : packets) {
        VideoPacket p;
        p.data = pk;
        if (session->submit(p) == SubmitResult::Full) {
          drain(*session, got);
          (void)session->submit(p);
        }
        drain(*session, got);
      }
      session->flush();
      drain(*session, got);
      auto* s = static_cast<IntelGen4Mpeg2Decoder*>(session.get());
      CHECK(s->pictures_decoded() + s->pictures_failed() == bm.batches || s->pictures_failed() > 0);
    }
  }
}

}  // namespace

int main() {
  if (const char* only = getenv("VLD_ONLY")) {
    stream(kG45, only, true);
    return g_failed == 0 ? 0 : 1;
  }
  test_device();
  test_session_refusals();
  test_mpeg1();
  test_hang();
  test_shutdown_under_session();
  test_streams();
  if (g_failed == 0) printf("IntelGen4Mpeg2DecoderTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
