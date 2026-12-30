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

// The kernel's UVD decoding sessions of an R600/R700 (R600R700/AmdR600VideoEngine, AmdR600VideoDecoder, AmdR600VideoCodec;
// docs/Hardware/AMD/R600R700.md 13.2) on the made-up board (tests/FakeAmdR600Board.hpp) with the made-up UVD block
// (tests/FakeAmdR600Uvd.hpp), whose "decode" writes a picture made from the message's feedback number into the target:
// - H.264 streams of tests/data (B pictures with reordering, scaling matrices, CAVLC) and VC-1 streams (Main profile in RCV, Advanced
//   profile elementary streams) through the IVideoCodecDevice: the pictures come out in the order the CPU decoder gives them, each
//   holding the engine's picture of that packet (read back through BAR 0, cropped, converted); every decode message is checked field
//   by field against the stream and the buffers; the IB order of 13.2 sequence 2; the feedback size word; create and destroy messages;
//   all memory given back at the end.
// - The stream core: the four-set rotation (a set reused only after its fence), the bitstream buffer grown for a large picture, the
//   ten firmware sessions (an eleventh is refused), the message buffer in the VCPU buffer's segment.
// - Failures: no UVD (no sessions), sizes and codecs the engine does not take, a job that never finishes (the session wedges, its
//   buffers stay quarantined until release_quarantine()), truncated and bit-flipped access units (never a crash).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include "FakeAmdR600Board.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoCodec.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
namespace ud = hardware::amd_r600::uvd_decode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t buffer[4096];
  size_t n = 0;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) bytes.insert(bytes.end(), buffer, buffer + n);
  fclose(f);
  return bytes;
}

uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

// An Annex B stream split into access units: a new one starts at an AUD, SPS, PPS or SEI after a picture's slices, or at a slice with
// first_mb_in_slice 0 (its first payload bit set) after another slice.
std::vector<std::vector<uint8_t>> split_h264(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < d.size(); ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      starts.push_back(i);
      i += 2;
    }
  }
  std::vector<std::vector<uint8_t>> units;
  std::vector<uint8_t> current;
  bool have_slice = false;
  for (size_t k = 0; k < starts.size(); ++k) {
    const size_t begin = starts[k], end = k + 1 < starts.size() ? starts[k + 1] : d.size();
    if (begin + 4 >= d.size()) break;
    const int type = d[begin + 3] & 0x1F;
    const bool vcl = type == 1 || type == 5;
    const bool new_unit = have_slice && (type == 9 || type == 7 || type == 8 || type == 6 || (vcl && (d[begin + 4] & 0x80) != 0));
    if (new_unit) {
      units.push_back(current);
      current.clear();
      have_slice = false;
    }
    current.insert(current.end(), d.begin() + static_cast<long>(begin), d.begin() + static_cast<long>(end));
    have_slice = have_slice || vcl;
  }
  if (!current.empty()) units.push_back(current);
  return units;
}

// A VC-1 test stream (tests/Vc1Test.cpp's forms): RCV (Simple and Main profile) or an Advanced profile elementary stream.
struct Vc1Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> units;
};
bool load_vc1(const char* name, Vc1Stream* s) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/vc1_%s.rcv", name);
  std::vector<uint8_t> d = read_file(path);
  if (!d.empty()) {
    if (d.size() < 36 || (le32(d, 0) >> 24) != 0xC5 || le32(d, 4) != 4) return false;
    memcpy(s->struct_c, &d[8], 4);
    s->height = le32(d, 12);
    s->width = le32(d, 16);
    size_t pos = 36;
    while (pos + 8 <= d.size()) {
      const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
      if (n > d.size() - pos - 8) return false;
      s->units.emplace_back(d.begin() + static_cast<long>(pos + 8), d.begin() + static_cast<long>(pos + 8 + n));
      pos += 8 + n;
    }
    return pos == d.size();
  }
  snprintf(path, sizeof path, "tests/data/vc1_%s.vc1", name);
  d = read_file(path);
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code != 0x0F && code != 0x0E && code != 0x0D && code != 0x0B) continue;
    if (code != 0x0B && (in_frame || !started)) {
      if (started) s->units.emplace_back(d.begin() + static_cast<long>(begin), d.begin() + static_cast<long>(i));
      begin = i;
    }
    started = true;
    in_frame = code == 0x0D || code == 0x0B;
  }
  if (started) s->units.emplace_back(d.begin() + static_cast<long>(begin), d.end());
  return !s->units.empty();
}

class Clocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> guard(mutex);
    calls.push_back({vclk, dclk});
    return true;
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  std::mutex mutex;
};

struct Rig {
  explicit Rig(const AmdR600Chip& c, bool with_uvd = true)
      : chip(c), b(c), model(b.bar, c.radeon().at_least(Family::RV730)), block(make_uvd_engine(b.mmio, b.arena)),
        asic(b.mmio, b.arena, config(with_uvd)) {
    b.asic = &asic;
  }
  ~Rig() {
    codec.reset();
    video.reset();
    asic.fini();
    b.asic = nullptr;
  }
  AmdR600AsicConfig config(bool with_uvd) {
    model.resolve = [this](uint64_t a, uint64_t n) { return b.resolve(a, n); };
    model.on_trap = [this] { if (b.asic) (void)b.asic->service(); };
    if (with_uvd) {
      std::vector<uint8_t> image(0x3000);
      for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 29 + 3);
      b.files.push_back({b.chip.firmware_names().uvd, image});
      b.refresh_source();
    }
    AmdR600AsicConfig cfg = b.config();
    cfg.uvd = block.get();
    cfg.uvd_clocks = &clocks;
    return cfg;
  }
  bool start() {
    if (asic.init() != AmdR600AsicStatus::Ok) return false;
    submissions = make_uvd_submissions(b.arena, chip, *block, clocks, b.time);
    if (!submissions) return false;
    video = std::make_unique<AmdR600VideoEngine>(b.arena, chip, asic, *block, *submissions, b.vram, FakeAmdR600Board::kVramBytes);
    codec = std::make_unique<AmdR600VideoCodec>(b.arena, *video, PciAddress{}, FakeAmdR600Board::kVramBytes);
    return true;
  }

  AmdR600Chip chip;
  FakeAmdR600Board b;
  FakeAmdR600Uvd model;
  UniquePointer<IAmdR600UvdBlock> block;
  Clocks clocks;
  AmdR600Asic asic;
  UniquePointer<IAmdR600UvdSubmissions> submissions;
  std::unique_ptr<AmdR600VideoEngine> video;
  std::unique_ptr<AmdR600VideoCodec> codec;
};

struct Out {
  int64_t pts;
  uint32_t width, height;
  std::vector<uint8_t> y, uv;   // NV12, tightly packed
};

void take(IVideoDecoder& decoder, std::vector<Out>* out) {
  VideoFrame f;
  while (decoder.receive(&f)) {
    Out o{f.pts_us, f.format.width, f.format.height, {}, {}};
    for (uint32_t row = 0; row < f.format.height; ++row) o.y.insert(o.y.end(), f.plane[0] + size_t(row) * f.stride[0], f.plane[0] + size_t(row) * f.stride[0] + f.format.width);
    for (uint32_t row = 0; row < f.format.chroma_height(); ++row) {
      o.uv.insert(o.uv.end(), f.plane[1] + size_t(row) * f.stride[1], f.plane[1] + size_t(row) * f.stride[1] + 2 * f.format.chroma_width());
    }
    out->push_back(std::move(o));
  }
}

// The engine's picture of feedback number n, as the session shows it (crop at the top-left: these streams crop at the bottom only).
bool matches_model(const Out& o, uint32_t n) {
  for (uint32_t y = 0; y < o.height; ++y) {
    for (uint32_t x = 0; x < o.width; ++x) {
      if (o.y[size_t(y) * o.width + x] != FakeAmdR600Uvd::luma(n, x, y)) return false;
    }
  }
  const uint32_t cw = (o.width + 1) / 2, ch = (o.height + 1) / 2;
  for (uint32_t y = 0; y < ch; ++y) {
    for (uint32_t x = 0; x < cw; ++x) {
      if (o.uv[size_t(y) * cw * 2 + 2 * x] != FakeAmdR600Uvd::cb(n, x) || o.uv[size_t(y) * cw * 2 + 2 * x + 1] != FakeAmdR600Uvd::cr(n, y)) return false;
    }
  }
  return true;
}

// --- H.264 through the codec device

void test_h264(const AmdR600Chip& chip, const char* name) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s", name);
  const std::vector<std::vector<uint8_t>> units = split_h264(read_file(path));
  CHECK(units.size() > 4);
  if (units.size() <= 4) return;

  // The order the CPU decoder gives the pictures in.
  DmaArena arena(64ull << 20);
  allocators::IAllocator& alloc = arena;
  std::vector<int64_t> cpu_order;
  {
    H264Decoder cpu(alloc);
    for (size_t i = 0; i < units.size(); ++i) {
      CHECK(cpu.decode(ConstByteView(units[i].data(), units[i].size()), static_cast<int64_t>(i)));
      VideoFrame f;
      while (cpu.receive(&f)) cpu_order.push_back(f.pts_us);
    }
    cpu.flush();
    VideoFrame f;
    while (cpu.receive(&f)) cpu_order.push_back(f.pts_us);
  }

  Rig r(chip);
  CHECK(r.start() && r.video->usable() && r.codec->initialize());
  CHECK(r.codec->info().decode_codecs == (codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1)) && r.codec->info().accelerated &&
        r.codec->info().max_width == 2048 && r.codec->info().max_height == 1152 && r.codec->info().encode_codecs == 0);
  const uint64_t vram_before = r.asic.vram_usage(), gtt_before = r.asic.gtt_usage();
  const size_t messages_before = r.model.messages().size(), commands_before = r.model.ib_commands().size();
  std::vector<Out> out;
  {
    DecoderConfig config;
    config.codec = VideoCodec::H264;
    config.output = PixelFormat::Nv12;
    UniquePointer<IVideoDecoder> decoder = r.codec->create_decoder(config);
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    for (size_t i = 0; i < units.size(); ++i) {
      VideoPacket packet{ConstByteView(units[i].data(), units[i].size()), static_cast<int64_t>(i), true};
      SubmitResult result = decoder->submit(packet);
      while (result == SubmitResult::Full) {
        take(*decoder, &out);
        result = decoder->submit(packet);
      }
      CHECK(result == SubmitResult::Accepted);
    }
    decoder->flush();
    take(*decoder, &out);
    const VideoCodecStatistics stats = decoder->statistics();
    CHECK(stats.errors == 0 && stats.frames == out.size() && stats.packets == units.size());
    const AmdR600H264Decoder& session = static_cast<const AmdR600H264Decoder&>(*decoder);
    CHECK(session.pictures_decoded() == units.size());
    // The stream holds its sessions' handle while it is open.
    CHECK(r.model.handles().count(session.stream().handle()) == 1);
  }
  // Display order as the CPU decoder's, each picture the engine's of its own packet (the n-th decode message is packet n - 1).
  CHECK(out.size() == cpu_order.size());
  bool order = out.size() == cpu_order.size();
  bool pixels = true;
  for (size_t i = 0; i < out.size() && order; ++i) {
    order = out[i].pts == cpu_order[i];
    pixels = pixels && matches_model(out[i], static_cast<uint32_t>(out[i].pts + 1));
  }
  CHECK(order);
  CHECK(pixels);

  // The messages: one create, one decode per packet, one destroy.
  const std::vector<FakeAmdR600Uvd::Message>& msgs = r.model.messages();
  CHECK(msgs.size() == messages_before + units.size() + 2);
  CHECK(msgs[messages_before].type == 0 && msgs.back().type == 2 && msgs.back().handle == msgs[messages_before].handle);
  CHECK(r.model.handles().empty());
  const std::vector<FakeAmdR600Uvd::Decode>& decodes = r.model.decodes();
  CHECK(decodes.size() == units.size());
  const uint32_t width = out.empty() ? 0 : (out[0].width + 15) / 16 * 16, height = out.empty() ? 0 : (out[0].height + 15) / 16 * 16;
  ud::Target target;
  CHECK(ud::target_layout(width, height, false, r.asic.engine(), &target));
  uint32_t dpb_min = 0;
  CHECK(ud::dpb_bytes(ud::Codec::H264, width, height, 1, &dpb_min));
  bool fields = true;
  std::vector<uint64_t> bitstreams, targets;
  for (size_t i = 0; i < decodes.size(); ++i) {
    const FakeAmdR600Uvd::Decode& d = decodes[i];
    fields = fields && d.word(0) == ud::kMessageBytes && d.word(4) == 1 && d.word(0x0C) == i + 1 && d.word(0x10) == 0 && d.word(0x14) == 1;
    fields = fields && d.word(0x18) == width && d.word(0x1C) == height && d.word(0x24) >= dpb_min && d.word(0x34) == width;
    fields = fields && d.word(0x58) == d.bits.size() && d.bits.size() % 128 == 0 && d.bits.size() >= 4 && d.bits[0] == 0 && d.bits[1] == 0 &&
             d.bits[2] == 1;
    fields = fields && d.word(0x70) == target.luma_pitch && d.word(0x74) == 0 && d.word(0x78) == 0 && d.word(0x7C) == 0 &&
             d.word(0x80) == target.luma_top && d.word(0x84) == target.luma_top && d.word(0x88) == target.chroma_top &&
             d.word(0x90) == ud::surface_tile_config(r.asic.engine()) && d.word(0x44) == d.word(0x90) && d.word(0xCE0) == 1;
    fields = fields && d.word(0xE0) <= 2 && d.word(0xE4) != 0 && d.feedback_word == ud::kFeedbackBytes;
    bitstreams.push_back(d.bitstream);
    targets.push_back(d.target);
  }
  CHECK(fields);
  // The rotation: four sets, in turn.
  bool rotation = true;
  for (size_t i = 4; i < bitstreams.size(); ++i) rotation = rotation && bitstreams[i] == bitstreams[i - 4] && targets[i] == targets[i - 4];
  CHECK(rotation && bitstreams[0] != bitstreams[1] && bitstreams[1] != bitstreams[2] && bitstreams[2] != bitstreams[3]);
  // 13.2 sequence 2, IB by IB: message, DPB, bitstream, target, feedback.
  const std::vector<uint32_t>& commands = r.model.ib_commands();
  bool sequence = commands.size() == commands_before + 1 + 5 * decodes.size() + 1;   // create, the decodes, destroy
  for (size_t i = 0; i < decodes.size() && sequence; ++i) {
    const size_t at = commands_before + 1 + 5 * i;   // (after the create's single message command)
    sequence = commands[at] == 0 && commands[at + 1] == 1 && commands[at + 2] == 0x100 && commands[at + 3] == 2 && commands[at + 4] == 3;
  }
  CHECK(sequence);
  CHECK(r.model.bad_addresses() == 0 && r.model.refused_decodes() == 0 && r.model.engine_starts() == decodes.size());
  // Everything given back.
  CHECK(r.asic.vram_usage() == vram_before && r.asic.gtt_usage() == gtt_before && r.video->quarantined_bytes() == 0);
  printf("  %s %s: %zu pictures, %ux%u\n", chip.family_name(), name, out.size(), width, height);
}

// --- VC-1 through the codec device

void test_vc1(const AmdR600Chip& chip, const char* name) {
  Vc1Stream s;
  CHECK(load_vc1(name, &s));
  if (s.units.empty()) return;
  DmaArena arena(64ull << 20);
  allocators::IAllocator& alloc = arena;
  std::vector<int64_t> cpu_order;
  {
    Vc1Decoder cpu(alloc);
    if (!s.advanced) CHECK(cpu.configure(ConstByteView(s.struct_c, 4), s.width, s.height));
    for (size_t i = 0; i < s.units.size(); ++i) {
      CHECK(cpu.decode(ConstByteView(s.units[i].data(), s.units[i].size()), static_cast<int64_t>(i)));
      VideoFrame f;
      while (cpu.receive(&f)) cpu_order.push_back(f.pts_us);
    }
    cpu.flush();
    VideoFrame f;
    while (cpu.receive(&f)) cpu_order.push_back(f.pts_us);
  }

  Rig r(chip);
  CHECK(r.start());
  const uint64_t vram_before = r.asic.vram_usage(), gtt_before = r.asic.gtt_usage();
  std::vector<Out> out;
  uint64_t sent = 0;
  {
    DecoderConfig config;
    config.codec = VideoCodec::Vc1;
    config.output = PixelFormat::Nv12;
    config.width = s.width;
    config.height = s.height;
    if (!s.advanced) config.codec_config = ConstByteView(s.struct_c, 4);
    UniquePointer<IVideoDecoder> decoder = r.codec->create_decoder(config);
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    for (size_t i = 0; i < s.units.size(); ++i) {
      VideoPacket packet{ConstByteView(s.units[i].data(), s.units[i].size()), static_cast<int64_t>(i), true};
      SubmitResult result = decoder->submit(packet);
      while (result == SubmitResult::Full) {
        take(*decoder, &out);
        result = decoder->submit(packet);
      }
      CHECK(result == SubmitResult::Accepted);
    }
    decoder->flush();
    take(*decoder, &out);
    const AmdR600Vc1Decoder& session = static_cast<const AmdR600Vc1Decoder&>(*decoder);
    sent = session.stream().pictures_sent();
    CHECK(decoder->statistics().errors == 0 && session.pictures_decoded() == sent);
  }
  CHECK(out.size() == cpu_order.size() && sent == s.units.size());
  bool order = out.size() == cpu_order.size(), pixels = true;
  for (size_t i = 0; i < out.size() && order; ++i) {
    order = out[i].pts == cpu_order[i];
    pixels = pixels && matches_model(out[i], static_cast<uint32_t>(out[i].pts + 1));
  }
  CHECK(order);
  CHECK(pixels);
  const std::vector<FakeAmdR600Uvd::Decode>& decodes = r.model.decodes();
  CHECK(decodes.size() == sent);
  const uint32_t mb_w = (s.width ? s.width : out.empty() ? 0 : out[0].width) + 15, mb_h = (s.height ? s.height : out.empty() ? 0 : out[0].height) + 15;
  bool fields = true;
  for (size_t i = 0; i < decodes.size(); ++i) {
    const FakeAmdR600Uvd::Decode& d = decodes[i];
    const uint32_t profile = d.word(0xE0);
    fields = fields && d.word(4) == 1 && d.word(0x10) == 1 && d.word(0x0C) == i + 1 && d.word(0xE4) == (profile == 0 ? 1u : profile == 1 ? 2u : 4u);
    fields = fields && profile == (s.advanced ? 2u : 1u) && d.word(0xF4) == 1 && d.word(0xF0) == 0;
    // Simple and Main profile: the size in macroblocks; Advanced: in samples, aligned to 16.
    fields = fields && (s.advanced ? d.word(0x18) == mb_w / 16 * 16 && d.word(0x1C) == mb_h / 16 * 16 : d.word(0x18) == mb_w / 16 && d.word(0x1C) == mb_h / 16);
    // Advanced profile: every frame behind its start code.
    fields = fields && (!s.advanced || (d.bits.size() >= 4 && d.bits[0] == 0 && d.bits[1] == 0 && d.bits[2] == 1));
    fields = fields && d.bits.size() % 128 == 0 && d.feedback_word == ud::kFeedbackBytes;
  }
  CHECK(fields);
  CHECK(r.model.handles().empty() && r.model.messages().back().type == 2);
  CHECK(r.asic.vram_usage() == vram_before && r.asic.gtt_usage() == gtt_before);
  printf("  %s vc1 %s: %zu pictures\n", chip.family_name(), name, out.size());
}

// --- the stream core

ud::H264Picture sample_picture() {
  ud::H264Picture p;
  p.profile_idc = 77;
  p.level_idc = 30;
  p.frame_mbs_only = true;
  p.num_ref_frames = 1;
  for (auto& list : p.scaling_list_4x4) for (uint8_t& v : list) v = 16;
  for (auto& list : p.scaling_list_8x8) for (uint8_t& v : list) v = 16;
  return p;
}

void test_stream(const AmdR600Chip& chip) {
  Rig r(chip);
  CHECK(r.start());
  const uint64_t vram_before = r.asic.vram_usage(), gtt_before = r.asic.gtt_usage();
  {
    AmdR600UvdStream stream(r.b.arena, *r.video);
    CHECK(!stream.open(ud::Codec::H264, 4096, 144, 1) && !stream.is_open());   // 13.2: at most 2048 x 1152
    CHECK(!stream.open(ud::Codec::H264, 176, 0, 1));
    CHECK(stream.open(ud::Codec::H264, 176, 144, 1) && stream.is_open() && stream.handle() != 0);
    CHECK(r.model.handles().count(stream.handle()) == 1);
    // A picture larger than the first bitstream buffer (width x height x 2): the set's buffer grows.
    const int set = stream.next_set();
    CHECK(set == 0 && stream.bitstream_bytes(0) == ((ud::initial_bitstream_bytes(176, 144) + 4095) & ~uint64_t{4095}));
    std::vector<uint8_t> big(120 * 1024, 0x5A);
    big[0] = 0;
    big[1] = 0;
    big[2] = 1;
    CHECK(ud::h264_decode_message(stream.message(), stream.common(big.size()), sample_picture()) == ud::Status::Ok);
    CHECK(stream.send(set, ConstByteView(big.data(), big.size())) && stream.pending(0));
    CHECK(stream.bitstream_bytes(0) >= big.size() && stream.finish(0) && !stream.pending(0));
    CHECK(r.model.decodes().size() == 1 && r.model.decodes().back().bits == big);
    // The message and feedback buffer lies in the VCPU buffer's 256 MiB segment.
    CHECK((r.model.decodes().back().feedback >> 28) == (r.block->buffer_mc() >> 28));
    // Sets in turn; a set is waited for before it is reused.
    for (int i = 1; i <= 4; ++i) {
      const int next = stream.next_set();
      CHECK(next == i % 4);
      CHECK(ud::h264_decode_message(stream.message(), stream.common(128), sample_picture()) == ud::Status::Ok);
      CHECK(stream.send(next, ConstByteView(big.data(), 128)) && stream.pending(next));
    }
    CHECK(!stream.pending(0) || stream.finish(0));
    CHECK(stream.pictures_sent() == 5);
    // A refused picture (the message names another stream's handle): not sent, the session goes on.
    const int next = stream.next_set();
    ud::DecodeCommon common = stream.common(128);
    common.handle ^= 0x40000000u;
    CHECK(ud::h264_decode_message(stream.message(), common, sample_picture()) == ud::Status::Ok);
    CHECK(!stream.send(next, ConstByteView(big.data(), 128)) && !stream.wedged() && !stream.pending(next));
    stream.close();
    CHECK(!stream.is_open() && r.model.handles().empty());
  }
  CHECK(r.asic.vram_usage() == vram_before && r.asic.gtt_usage() == gtt_before);

  // Ten firmware sessions (13.1): an eleventh stream is refused, and opens once one closed.
  {
    std::vector<std::unique_ptr<AmdR600UvdStream>> streams;
    for (int i = 0; i < 10; ++i) {
      streams.push_back(std::make_unique<AmdR600UvdStream>(r.b.arena, *r.video));
      CHECK(streams.back()->open(ud::Codec::Vc1, 64, 64, 2));
    }
    AmdR600UvdStream eleventh(r.b.arena, *r.video);
    CHECK(!eleventh.open(ud::Codec::Vc1, 64, 64, 2) && !eleventh.wedged());
    streams[3]->close();
    CHECK(eleventh.open(ud::Codec::Vc1, 64, 64, 2));
  }
  CHECK(r.asic.vram_usage() == vram_before && r.asic.gtt_usage() == gtt_before && r.model.handles().empty());
}

// --- failures

void test_refusals(const AmdR600Chip& chip) {
  {
    Rig r(chip, false);   // no UVD firmware: UVD stays off
    CHECK(r.start() && !r.asic.uvd_running() && !r.video->usable() && !r.codec->initialize());
    DecoderConfig config;
    config.codec = VideoCodec::H264;
    CHECK(r.codec->create_decoder(config).get() == nullptr);
    AmdR600UvdStream stream(r.b.arena, *r.video);
    CHECK(!stream.open(ud::Codec::H264, 176, 144, 1));
  }
  Rig r(chip);
  CHECK(r.start());
  DecoderConfig config;
  config.codec = VideoCodec::Hevc;
  CHECK(r.codec->create_decoder(config).get() == nullptr);
  config.codec = VideoCodec::Mpeg2;   // (offered only from Palm on, 13.2)
  CHECK(r.codec->create_decoder(config).get() == nullptr);
  config.codec = VideoCodec::H264;
  config.width = 4096;
  CHECK(r.codec->create_decoder(config).get() == nullptr);
  EncoderConfig encode;
  encode.codec = VideoCodec::H264;
  CHECK(r.codec->create_encoder(encode).get() == nullptr);
  // The sequences the engine takes.
  h264::Sps sps;
  sps.valid = true;
  sps.profile_idc = 100;
  sps.mb_w = 120;
  sps.mb_h = 68;
  CHECK(AmdR600H264Decoder::takes(sps));
  sps.profile_idc = 88;   // extended: Mesa maps no code for it
  CHECK(!AmdR600H264Decoder::takes(sps));
  sps.profile_idc = 66;
  sps.mb_w = 129;         // 2064 wide
  CHECK(!AmdR600H264Decoder::takes(sps));
  sps.mb_w = 128;
  sps.mb_h = 73;          // 1168 high
  CHECK(!AmdR600H264Decoder::takes(sps));
  sps.mb_h = 72;
  CHECK(AmdR600H264Decoder::takes(sps));
  sps.frame_mbs_only = false;
  CHECK(!AmdR600H264Decoder::takes(sps));
  sps.frame_mbs_only = true;
  sps.chroma_format_idc = 0;
  CHECK(!AmdR600H264Decoder::takes(sps));
  sps.chroma_format_idc = 1;
  sps.crop_b = 16 * 72;
  CHECK(!AmdR600H264Decoder::takes(sps));
  vc1::SequenceHeader seq;
  seq.profile = vc1::kAdvanced;
  seq.mb_width = 128;
  seq.mb_height = 72;
  CHECK(AmdR600Vc1Decoder::takes(seq));
  seq.interlace = true;
  CHECK(!AmdR600Vc1Decoder::takes(seq));
  seq.interlace = false;
  seq.mb_height = 73;
  CHECK(!AmdR600Vc1Decoder::takes(seq));
  // The VC-1 block's flags from a sequence (13.2).
  seq.mb_height = 72;
  seq.postprocflag = seq.broadcast = seq.tfcntrflag = seq.psf = true;
  seq.max_b_frames = 3;
  seq.quantizer_mode = 2;
  seq.dquant = 1;
  seq.loop_filter = seq.overlap = true;
  ud::Vc1Picture state;
  AmdR600Vc1Decoder::fill_picture(seq, &state);
  CHECK(state.profile == ud::Vc1Profile::Advanced && state.postprocflag && state.pulldown && state.tfcntrflag && state.psf &&
        state.maxbframes == 3 && state.quantizer == 2 && state.dquant == 1 && state.loopfilter && state.overlap && !state.interlace);
}

void test_hang_and_damage(const AmdR600Chip& chip) {
  const std::vector<std::vector<uint8_t>> units = split_h264(read_file("tests/data/h264_cavlc.h264"));
  CHECK(units.size() > 6);
  if (units.size() <= 6) return;
  Rig r(chip);
  CHECK(r.start());
  const uint64_t vram_before = r.asic.vram_usage(), gtt_before = r.asic.gtt_usage();
  DecoderConfig config;
  config.codec = VideoCodec::H264;
  config.output = PixelFormat::Nv12;
  // Damaged access units: every truncation of the first one, and single-bit flips of the first three, never crash; nothing is left
  // behind when the session ends.
  {
    UniquePointer<IVideoDecoder> decoder = r.codec->create_decoder(config);
    CHECK(decoder.get() != nullptr);
    std::vector<Out> out;
    for (size_t n = 0; n < units[0].size(); n += 7) {
      VideoPacket packet{ConstByteView(units[0].data(), n), 0, true};
      const SubmitResult result = decoder->submit(packet);
      if (result == SubmitResult::Full) take(*decoder, &out);
      decoder->reset();
    }
    uint32_t flips = 0;
    for (size_t u = 0; u < 3; ++u) {
      for (size_t byte = 0; byte < units[u].size(); byte += 3) {
        std::vector<uint8_t> damaged = units[u];
        damaged[byte] ^= static_cast<uint8_t>(1u << (byte % 8));
        VideoPacket packet{ConstByteView(damaged.data(), damaged.size()), static_cast<int64_t>(u), true};
        SubmitResult result = decoder->submit(packet);
        if (result == SubmitResult::Full) {
          take(*decoder, &out);
          result = decoder->submit(packet);
        }
        ++flips;
        if ((flips & 15) == 0) {
          decoder->flush();
          take(*decoder, &out);
          decoder->reset();
        }
      }
    }
    decoder->flush();
    take(*decoder, &out);
    CHECK(flips > 0);
  }
  CHECK(r.asic.vram_usage() == vram_before && r.asic.gtt_usage() == gtt_before && r.model.handles().empty());

  // A job that never finishes: the session wedges at that picture, later packets are Invalid, the buffers stay quarantined.
  {
    UniquePointer<IVideoDecoder> decoder = r.codec->create_decoder(config);
    CHECK(decoder.get() != nullptr);
    std::vector<Out> out;
    for (size_t i = 0; i < 2; ++i) {
      VideoPacket packet{ConstByteView(units[i].data(), units[i].size()), static_cast<int64_t>(i), true};
      CHECK(decoder->submit(packet) == SubmitResult::Accepted);
      take(*decoder, &out);
    }
    r.model.hang_on_decode = true;
    SubmitResult result = SubmitResult::Accepted;
    for (size_t i = 2; i < units.size() && result != SubmitResult::Invalid; ++i) {
      VideoPacket packet{ConstByteView(units[i].data(), units[i].size()), static_cast<int64_t>(i), true};
      result = decoder->submit(packet);
      if (result == SubmitResult::Full) take(*decoder, &out);
    }
    decoder->flush();
    take(*decoder, &out);
    const AmdR600H264Decoder& session = static_cast<const AmdR600H264Decoder&>(*decoder);
    CHECK(session.stream().wedged() && result == SubmitResult::Invalid && decoder->statistics().errors > 0);
  }
  CHECK(r.video->quarantined_bytes() > 0);
  r.model.revive();
  r.video->release_quarantine();
  CHECK(r.video->quarantined_bytes() == 0 && r.asic.gtt_usage() == gtt_before && r.asic.vram_usage() == vram_before);
}

// An interlaced VC-1 sequence (here one whose frames are progressive) stays on the CPU: the same pictures as the CPU decoder's, and no
// decode message reaches the engine.
void test_vc1_on_cpu(const AmdR600Chip& chip) {
  Vc1Stream s;
  CHECK(load_vc1("adv_il_ipb", &s));
  if (s.units.empty()) return;
  DmaArena arena(64ull << 20);
  std::vector<Out> cpu_out;
  {
    Vc1Decoder cpu(arena);
    VideoFrame f;
    for (size_t i = 0; i < s.units.size(); ++i) {
      CHECK(cpu.decode(ConstByteView(s.units[i].data(), s.units[i].size()), static_cast<int64_t>(i)));
      while (cpu.receive(&f)) {
        Out o{f.pts_us, f.format.width, f.format.height, {}, {}};
        for (uint32_t row = 0; row < f.format.height; ++row) o.y.insert(o.y.end(), f.plane[0] + size_t(row) * f.stride[0], f.plane[0] + size_t(row) * f.stride[0] + f.format.width);
        cpu_out.push_back(std::move(o));
      }
    }
    cpu.flush();
    while (cpu.receive(&f)) {
      Out o{f.pts_us, f.format.width, f.format.height, {}, {}};
      for (uint32_t row = 0; row < f.format.height; ++row) o.y.insert(o.y.end(), f.plane[0] + size_t(row) * f.stride[0], f.plane[0] + size_t(row) * f.stride[0] + f.format.width);
      cpu_out.push_back(std::move(o));
    }
  }
  Rig r(chip);
  CHECK(r.start());
  std::vector<Out> out;
  {
    DecoderConfig config;
    config.codec = VideoCodec::Vc1;
    config.output = PixelFormat::Nv12;
    UniquePointer<IVideoDecoder> decoder = r.codec->create_decoder(config);
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    for (size_t i = 0; i < s.units.size(); ++i) {
      VideoPacket packet{ConstByteView(s.units[i].data(), s.units[i].size()), static_cast<int64_t>(i), true};
      SubmitResult result = decoder->submit(packet);
      while (result == SubmitResult::Full) {
        take(*decoder, &out);
        result = decoder->submit(packet);
      }
      CHECK(result == SubmitResult::Accepted);
    }
    decoder->flush();
    take(*decoder, &out);
  }
  CHECK(r.model.decodes().empty());
  CHECK(out.size() == cpu_out.size());
  bool same = out.size() == cpu_out.size();
  for (size_t i = 0; i < out.size() && same; ++i) same = out[i].pts == cpu_out[i].pts && out[i].y == cpu_out[i].y;
  CHECK(same);
  printf("  %s vc1 adv_il_ipb on the CPU: %zu pictures\n", chip.family_name(), out.size());
}

}  // namespace

int main() {
  const AmdR600Chip rv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);   // UVD 1.0
  const AmdR600Chip rv730 = AmdR600Chip::for_tests(Family::RV730, 0x9490);   // UVD 2.2
  for (const AmdR600Chip* chip : {&rv670, &rv730}) {
    test_stream(*chip);
    test_refusals(*chip);
    test_h264(*chip, "h264_bframes.h264");
    test_vc1(*chip, "sm_ipb");
    test_vc1(*chip, "adv_ipb");
    test_hang_and_damage(*chip);
  }
  test_vc1_on_cpu(rv730);
  test_h264(rv730, "h264_cqm.h264");
  test_h264(rv670, "h264_cavlc.h264");
  if (g_failed) {
    printf("AmdR600VideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600VideoTest: all passed\n");
  return 0;
}
