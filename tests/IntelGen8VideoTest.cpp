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

// The Gen8 video device and its MPEG-2 decode session (IntelGen8VideoDevice, IntelGen8Mpeg2Decoder; docs/Hardware/Intel/Gen8Broadwell.md
// 13.1, 13.3, 13.5) on the whole GT of FakeIntelGen8Gpu.hpp, with a media model standing in for the MFX engine. For every batch on a
// video engine the model reads the commands as 13.1 orders them and checks them against what a separate CPU decoder reports for the
// same picture of the same stream: the pipe mode (MPEG-2, pre-deblocking output only, long format), the Y-tiled NV12 surface, every
// address mapped in the GGTT, the reference slots holding the pictures the CPU decoder predicts from, the picture state, both quantiser
// matrices, and each slice object (contiguous slices, the next start code where the previous one ends, the last flag on the last).
// It then "decodes" by writing the CPU decoder's picture into the output surface, tiled as the engine tiles it. The session must hand
// back exactly the CPU decoder's output, in order.
//
// Also: the device's info and refusals, a GT3's second video engine, an engine error report (MFD_ERROR_STATUS stored by the 13.5
// status store), a hung picture (left grey, the engine reset when the session goes, then a new session decodes the stream), memory
// running out at every allocation of a session, MPEG-1 left to the CPU, suspend and resume, shutdown with live sessions (and a session
// that outlives its device), and two sessions decoding at once on two threads.
//
// This does not show that the real engine decodes anything: the model checks the commands the document gives.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::FakeIntelGen8Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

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

// The stream cut before each sequence, group or picture header that follows slices: one picture (or two fields) per unit.
std::vector<std::pair<size_t, size_t>> split_pictures(const std::vector<uint8_t>& d) {
  std::vector<std::pair<size_t, size_t>> units;
  size_t begin = 0;
  bool slices = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if ((code == 0xB3 || code == 0xB8 || code == 0x00) && slices) {
      units.push_back({begin, i});
      begin = i;
      slices = false;
    }
    if (code >= 0x01 && code <= 0xAF) slices = true;
  }
  units.push_back({begin, d.size()});
  return units;
}

struct Output {
  std::vector<std::vector<uint8_t>> frames;
  std::vector<int64_t> pts;
};

void take_frame(const VideoFrame& f, Output* out) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  out->frames.push_back(std::move(bytes));
  out->pts.push_back(f.pts_us);
}

// A picture as the CPU decoder decoded it (a field is a picture), with the pictures it predicts from by their index in this list.
struct Expected {
  int type = 0, structure = 3;
  bool second_field = false, frame_pred_frame_dct = false;
  int forward = -1, backward = -1;
  uint32_t mb_width = 0, mb_height = 0;
  uint8_t intra[64] = {}, non_intra[64] = {};
  size_t slices = 0;
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {};
};

class Observer final : public mpeg2::IFrameObserver {
 public:
  std::vector<Expected> pictures;
  void picture_decoded(const mpeg2::OffloadPicture& o) override {
    Expected e;
    e.type = o.pic->type;
    e.structure = o.pic->structure;
    e.second_field = o.second_field;
    e.frame_pred_frame_dct = o.pic->frame_pred_frame_dct;
    e.mb_width = uint32_t(o.seq->mb_width);
    e.mb_height = uint32_t(o.seq->mb_height);
    memcpy(e.intra, o.intra_matrix, 64);
    memcpy(e.non_intra, o.non_intra_matrix, 64);
    e.slices = o.slices.size();
    if (o.forward_slot >= 0) e.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) e.backward = owner_[o.backward_slot];
    for (int c = 0; c < 3; ++c) {
      const uint32_t h = c == 0 ? e.mb_height * 16 : e.mb_height * 8;
      e.stride[c] = uint32_t(o.stride[c]);
      e.plane[c].assign(o.plane[c].data(), o.plane[c].data() + uint64_t{e.stride[c]} * h);
    }
    owner_[o.slot] = int(pictures.size());
    pictures.push_back(std::move(e));
  }

 private:
  int owner_[mpeg2::kPoolSize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

struct Reference {
  std::vector<uint8_t> file;
  std::vector<std::pair<size_t, size_t>> units;
  Observer observer;
  Output out;
  ConstByteView unit(size_t k) const { return ConstByteView(file.data() + units[k].first, units[k].second - units[k].first); }
};

bool make_reference(allocators::IAllocator& a, const char* path, Reference* ref) {
  ref->file = read_file(path);
  if (ref->file.empty()) return false;
  ref->units = split_pictures(ref->file);
  Mpeg2Decoder cpu(a);
  cpu.set_frame_observer(&ref->observer);
  VideoFrame f;
  for (size_t k = 0; k < ref->units.size(); ++k) {
    if (!cpu.decode(ref->unit(k), int64_t(k) * 40000)) return false;
    while (cpu.receive(&f)) take_frame(f, &ref->out);
  }
  cpu.flush();
  while (cpu.receive(&f)) take_frame(f, &ref->out);
  return !ref->out.frames.empty();
}

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) take_frame(f, out);
}

// The units of `ref` from `first` to `last` (exclusive) through the session.
void feed(IVideoDecoder& d, const Reference& ref, size_t first, size_t last, Output* out) {
  for (size_t k = first; k < last; ++k) {
    VideoPacket p;
    p.data = ref.unit(k);
    p.pts_us = int64_t(k) * 40000;
    SubmitResult r = d.submit(p);
    if (r == SubmitResult::Full) {
      drain(d, out);
      r = d.submit(p);
    }
    CHECK(r == SubmitResult::Accepted);
    drain(d, out);
  }
}

void decode_all(IVideoDecoder& d, const Reference& ref, Output* out) {
  feed(d, ref, 0, ref.units.size(), out);
  d.flush();
  drain(d, out);
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelGen8Gpu& gpu, const std::vector<Expected>& expected) : gpu_(gpu), expected_(expected) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  std::atomic<int> hang_at{-1};          // the n-th picture of a context does not end
  std::atomic<int> error_at{-1};         // the n-th picture reports MFD_ERROR_STATUS 0x10
  std::atomic<uint32_t> pictures{0};
  std::atomic<uint32_t> vcs1_pictures{0};
  // A new session (whose context may reuse an earlier one's GGTT address) starts at the stream's first picture.
  void rewind() {
    std::lock_guard<std::mutex> g(state_m_);
    cursor_.clear();
  }
  // A picture of the stream that did not reach the engine.
  void skip() {
    std::lock_guard<std::mutex> g(state_m_);
    for (auto& [lrca, cursor] : cursor_) ++cursor;
  }
  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }

 private:
  struct Batch {
    bool mode_ok = false, have_surface = false;
    uint32_t pitch = 0, cb_rows = 0, width = 0, height = 0;
    uint64_t output = 0, refs[16] = {}, bitstream = 0, bitstream_end = 0, row_store = 0;
    uint32_t pic_dw1 = 0, pic_dw2 = 0, pic_dw3 = 0;
    uint8_t qm[2][64] = {};
    bool qm_seen[2] = {false, false};
    size_t slices = 0;
    uint64_t next_start = 0;   // where the previous slice's data ended (from the bitstream base)
    bool ended = false;
  };

  void problem(const std::string& text) {
    std::lock_guard<std::mutex> g(m_);
    if (problems_.size() < 20) problems_.push_back(text);
  }
  uint32_t dword(uint64_t at, uint32_t i) {
    uint32_t v = 0;
    if (!gpu_.read32(at + 4 * i, &v)) problem("command not mapped");
    return v;
  }
  uint64_t address(uint64_t at, uint32_t i) { return dword(at, i) | (uint64_t{dword(at, i + 1)} << 32); }
  bool mapped(uint64_t a) const { return a != 0 && gpu_.gtt.host(a) != nullptr; }

  bool command(uint32_t engine, uint64_t at, uint32_t n) {
    if (engine != 1 && engine != 2) {
      problem("MFX command on a non-video engine");
      return true;
    }
    const uint64_t lrca = gpu_.engine(static_cast<Gen8Engine>(engine))->lrcas.back();
    std::lock_guard<std::mutex> g(state_m_);
    Batch& b = batches_[lrca];
    const uint32_t dw0 = dword(at, 0);
    switch (dw0) {
      case 0x70000003u: {   // MFX_PIPE_MODE_SELECT
        b = Batch{};
        const uint32_t dw1 = dword(at, 1);
        b.mode_ok = dw1 == ((1u << 17) | (1u << 8));
        if (!b.mode_ok) problem("pipe mode " + FakeIntelGen8Gpu::hex(dw1));
        const int index = expected_.empty() ? 0 : int(cursor_[lrca] % expected_.size());
        if (index == hang_at.load()) return false;
        return true;
      }
      case 0x70010004u: {   // MFX_SURFACE_STATE
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b.height = (dw2 >> 18) + 1;
        b.width = ((dw2 >> 4) & 0x3FFF) + 1;
        b.pitch = ((dw3 >> 3) & 0x1FFFF) + 1;
        b.cb_rows = dword(at, 4);
        b.have_surface = (dw3 >> 28) == 4 && (dw3 & (1u << 27)) && (dw3 & 3u) == 3u && b.pitch % 128 == 0 && b.cb_rows % 32 == 0;
        if (!b.have_surface) problem("surface " + FakeIntelGen8Gpu::hex(dw3));
        return true;
      }
      case 0x7002003bu: {   // MFX_PIPE_BUF_ADDR_STATE
        b.output = address(at, 1);
        if (address(at, 4) != b.output) problem("the two outputs differ");
        for (uint32_t r = 0; r < 16; ++r) b.refs[r] = address(at, 19 + 2 * r);
        return true;
      }
      case 0x70030018u: b.bitstream = address(at, 1); b.bitstream_end = address(at, 4); return true;
      case 0x70040008u: b.row_store = address(at, 1); return true;
      case 0x7300000bu: b.pic_dw1 = dword(at, 1); b.pic_dw2 = dword(at, 2); b.pic_dw3 = dword(at, 3); return true;
      case 0x70070010u: {   // MFX_QM_STATE
        const uint32_t type = dword(at, 1);
        if (type > 1) {
          problem("QM type");
          return true;
        }
        for (uint32_t i = 0; i < 16; ++i) {
          const uint32_t v = dword(at, 2 + i);
          for (uint32_t k = 0; k < 4; ++k) b.qm[type][4 * i + k] = uint8_t(v >> (8 * k));
        }
        b.qm_seen[type] = true;
        return true;
      }
      case 0x73280003u: return slice(engine, lrca, b, at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  bool slice(uint32_t engine, uint64_t lrca, Batch& b, uint64_t at) {
    const uint32_t size = dword(at, 1), offset = dword(at, 2), dw3 = dword(at, 3);
    if (b.slices > 0) {
      // The previous slice ended where this one's start code begins.
      uint8_t* p = gpu_.gtt.host(b.bitstream + b.next_start);
      if (!p || p[0] != 0 || p[1] != 0 || p[2] != 1) problem("slices not contiguous");
    }
    if (b.bitstream + offset + size > b.bitstream_end) problem("slice beyond the bitstream bound");
    b.next_start = uint64_t{offset} + size;
    ++b.slices;
    const bool last = (dw3 & ((1u << 5) | (1u << 3))) != 0;
    if (!last) return true;
    // The picture: check it against the CPU decoder's, then write the CPU decoder's frame into the output surface.
    const size_t index = expected_.empty() ? 0 : cursor_[lrca]++ % expected_.size();   // a session that decodes the stream again
    ++pictures;
    if (engine == 2) ++vcs1_pictures;
    if (index >= expected_.size()) {
      problem("more pictures than the CPU decoder made");
      return true;
    }
    const Expected& e = expected_[index];
    if (!b.mode_ok || !b.have_surface || !mapped(b.output) || !mapped(b.bitstream) || !mapped(b.row_store)) problem("picture state incomplete");
    if (b.width != e.mb_width * 16 || b.height != e.mb_height * 16) problem("surface size");
    if (int((b.pic_dw2 >> 9) & 3) != e.type || int((b.pic_dw1 >> 12) & 3) != e.structure) problem("picture type or structure");
    if (b.pic_dw3 != (((e.mb_height - 1) << 16) | (e.mb_width - 1))) problem("picture size");
    if (!b.qm_seen[0] || !b.qm_seen[1] || memcmp(b.qm[0], e.intra, 64) != 0 || memcmp(b.qm[1], e.non_intra, 64) != 0) problem("matrices");
    if (b.slices != e.slices) problem("slice count " + std::to_string(b.slices) + " of " + std::to_string(e.slices));
    for (uint32_t r = 0; r < 16; ++r)
      if (b.refs[r] != 0 && !mapped(b.refs[r])) problem("reference slot not mapped");
    const auto holds = [&](uint64_t a, int picture) {
      const auto found = content_.find(a);
      return found != content_.end() && found->second == picture;
    };
    // content_ holds, per surface, the latest picture written there, as the CPU decoder's pool slot does (a frame of two fields:
    // its second field).
    if (e.type == 3) {
      if (!holds(b.refs[0], e.forward) || !holds(b.refs[1], e.backward)) problem("B references");
    } else if (e.type == 2 && !e.second_field) {
      if (!holds(b.refs[0], e.forward)) problem("P reference");
    } else if (e.type == 2) {
      // Its own frame's first field: through the top-field selects (slots 0, 1) when that field is the top one, else the bottom ones.
      const uint32_t own = e.structure == 2 ? 0 : 2;
      if (b.refs[own] != b.output && b.refs[own + 1] != b.output) problem("second field does not refer to its own frame");
    }
    write_picture(b, e);
    content_[b.output] = int(index);
    // 13.5: the decode status the batch stores next.
    gpu_.regs.poke(0x12000 + 0x800, int(index) == error_at.load() ? 0x10u : 0u);
    gpu_.regs.poke(0x1c000 + 0x800, 0u);
    return true;
  }

  void write_picture(const Batch& b, const Expected& e) {
    const uint32_t width = e.mb_width * 16, height = e.mb_height * 16;
    for (uint32_t row = 0; row < height; ++row)
      for (uint32_t x = 0; x < width; x += 16) {
        uint8_t* p = gpu_.gtt.host(b.output + intel_mfx::y_tile_offset(b.pitch, x, row));
        if (!p) {
          problem("surface not mapped");
          return;
        }
        memcpy(p, e.plane[0].data() + uint64_t{row} * e.stride[0] + x, 16);
      }
    for (uint32_t row = 0; row < height / 2; ++row)
      for (uint32_t x = 0; x < width / 2; x += 8) {
        uint8_t* p = gpu_.gtt.host(b.output + intel_mfx::y_tile_offset(b.pitch, 2 * x, b.cb_rows + row));
        if (!p) {
          problem("chroma not mapped");
          return;
        }
        for (uint32_t k = 0; k < 8; ++k) {
          p[2 * k] = e.plane[1][uint64_t{row} * e.stride[1] + x + k];
          p[2 * k + 1] = e.plane[2][uint64_t{row} * e.stride[2] + x + k];
        }
      }
  }

  FakeIntelGen8Gpu& gpu_;
  const std::vector<Expected>& expected_;
  std::mutex m_, state_m_;
  std::vector<std::string> problems_;
  std::map<uint64_t, Batch> batches_;     // per context
  std::map<uint64_t, size_t> cursor_;     // per context: the next expected picture
  std::map<uint64_t, int> content_;       // surface address -> the expected picture last written there
};

// ---------------------------------------------------------------- the board

struct Board {
  explicit Board(uint16_t id) : arena(512ull << 20), gpu(id), config(gpu.pci, PciAddress{0, 2, 0}) {
    platform.registers = &gpu.regs;
    platform.gtt = &gpu.gtt;
    platform.config = &config;
    platform.time = &gpu.rig.time;
    platform.allocator = &arena;
    platform.aperture_bytes = 256ull << 20;
    gt = IntelGen8Gt::create(*gen8_find_device(id), 0, platform, Gen8GtOptions{});
    ok = gt && gt->initialize() == MemStatus::Ok;
  }
  ~Board() {
    if (gt && gt->running()) (void)gt->stop();
  }
  drivertest::DmaArena arena;
  FakeIntelGen8Gpu gpu;
  IntelGen8PciConfig config;
  Gen8GtPlatform platform;
  UniquePointer<IntelGen8Gt> gt;
  bool ok = false;
};

DecoderConfig mpeg2_config() {
  DecoderConfig c;
  c.codec = VideoCodec::Mpeg2;
  c.output = PixelFormat::I420;
  return c;
}

IntelGen8Mpeg2Decoder* as_mpeg2(UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen8Mpeg2Decoder*>(d.get()); }

bool same_output(const Output& a, const Output& b) { return a.frames == b.frames && a.pts == b.pts; }

// ---------------------------------------------------------------- tests

void test_device(uint16_t id) {
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(!device.open() && !device.create_decoder(mpeg2_config()));
  CHECK(device.initialize() && device.open() && device.initialize());
  const VideoCodecInfo& info = device.info();
  CHECK(info.hardware_engine && info.accelerated &&
        info.decode_codecs == (codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1) |
                               codec_mask(VideoCodec::Mjpeg) | codec_mask(VideoCodec::Vp8)));
  CHECK(info.accelerated_decode_codecs == info.decode_codecs && info.encode_codecs == codec_mask(VideoCodec::H264) &&
        info.accelerated_encode_codecs == info.encode_codecs);
  CHECK(info.max_width == 4096 && info.max_height == 4096);
  CHECK(device.can_decode(VideoCodec::Mpeg2) && device.can_decode(VideoCodec::H264) && device.can_decode(VideoCodec::Vc1) &&
        device.can_decode(VideoCodec::Mjpeg) && device.can_decode(VideoCodec::Vp8));
  CHECK(!device.can_decode(VideoCodec::Vp9) && !device.can_decode(VideoCodec::Hevc));
  CHECK(device.can_encode(VideoCodec::H264) && !device.can_encode(VideoCodec::Mjpeg) && !device.can_encode(VideoCodec::Vp8));
  CHECK(strlen(device.engine_summary()) > 0);
  // Refusals: codecs this device does not serve, a codec configuration (MPEG-2 has none), sizes beyond the engine (MPEG-2: 255
  // macroblocks wide), an encoder without a size (IntelGen8AvcEncodeTest tests the encoder).
  DecoderConfig vp9 = mpeg2_config();
  vp9.codec = VideoCodec::Vp9;
  CHECK(!device.create_decoder(vp9));
  DecoderConfig with_config = mpeg2_config();
  const uint8_t record[4] = {1, 2, 3, 4};
  with_config.codec_config = ConstByteView(record, 4);
  CHECK(!device.create_decoder(with_config));
  DecoderConfig wide = mpeg2_config();
  wide.width = 4096;
  CHECK(!device.create_decoder(wide));
  wide.width = 4112;
  wide.codec = VideoCodec::H264;
  CHECK(!device.create_decoder(wide));
  EncoderConfig encode;
  encode.codec = VideoCodec::H264;
  CHECK(!device.create_encoder(encode));
  CHECK(device.live_sessions() == 0);
  {
    UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
    CHECK(d && d->codec() == VideoCodec::Mpeg2 && device.live_sessions() == 1 && as_mpeg2(d)->engine() == Gen8Engine::Vcs0);
    CHECK(d->output_format().width == 0);
  }
  CHECK(device.live_sessions() == 0);
  device.shutdown();
  CHECK(!device.open() && !device.create_decoder(mpeg2_config()) && device.info().decode_codecs == 0);
  device.shutdown();   // twice: nothing
  CHECK(b.gpu.violations_copy().empty());
}

// A whole stream through the session matches the CPU decoder picture for picture; the memory is given back at the end.
void test_stream(uint16_t id, const char* path, bool fields) {
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, path, &ref));
  if (ref.out.frames.empty()) return;
  bool any_field = false;
  for (const Expected& e : ref.observer.pictures) any_field |= e.structure != 3;
  CHECK(any_field == fields);
  MediaModel model(b.gpu, ref.observer.pictures);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    IntelGen8Mpeg2Decoder* s = as_mpeg2(d);
    CHECK(same_output(out, ref.out));
    CHECK(s->pictures_decoded() == ref.observer.pictures.size() && s->pictures_failed() == 0 && s->error_reports() == 0);
    CHECK(model.pictures.load() == ref.observer.pictures.size());
    const VideoCodecStatistics st = d->statistics();
    CHECK(st.frames == ref.out.frames.size() && st.packets == ref.units.size() && st.errors == 0);
    CHECK(d->output_format().width != 0 && d->output_format().pixel_format == PixelFormat::I420);
    for (const std::string& p : model.problems()) printf("  model (%s): %s\n", path, p.c_str());
    CHECK(model.problems().empty());
    // A reset (a seek) and the stream again: the same pictures.
    d->reset();
    Output again;
    decode_all(*d, ref, &again);
    CHECK(same_output(again, ref.out));
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
}

// GT3: the second session goes to VCS1 (13: either engine), the third back to VCS0; both decode.
void test_second_engine() {
  Board b(0x162b);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_ipp.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize() && strstr(device.engine_summary(), "VCS1") != nullptr);
  UniquePointer<IVideoDecoder> first = device.create_decoder(mpeg2_config());
  UniquePointer<IVideoDecoder> second = device.create_decoder(mpeg2_config());
  UniquePointer<IVideoDecoder> third = device.create_decoder(mpeg2_config());
  CHECK(first && second && third);
  if (!first || !second || !third) return;
  CHECK(as_mpeg2(first)->engine() == Gen8Engine::Vcs0 && as_mpeg2(second)->engine() == Gen8Engine::Vcs1 &&
        as_mpeg2(third)->engine() == Gen8Engine::Vcs0);
  Output a, c;
  decode_all(*second, ref, &a);
  decode_all(*first, ref, &c);
  CHECK(same_output(a, ref.out) && same_output(c, ref.out));
  CHECK(model.vcs1_pictures.load() == ref.observer.pictures.size());
  CHECK(model.problems().empty());
  CHECK(b.gpu.violations_copy().empty());
}

// MFD_ERROR_STATUS not 0 after a picture: counted as an error, the (concealed) picture kept.
void test_error_report() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_ibp.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  model.error_at = 2;
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref, &out);
  CHECK(same_output(out, ref.out));
  CHECK(as_mpeg2(d)->error_reports() == 1 && as_mpeg2(d)->last_error_status() == 0x10 && d->statistics().errors == 1);
  CHECK(as_mpeg2(d)->pictures_failed() == 0);
}

// A picture that never ends: the wait gives up (kPictureTimeoutUs), the picture stays grey and later pictures that predict from it
// are refused; destroying the session resets the engine; a new session decodes the stream.
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_ipp.m2v", &ref));
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  {
    MediaModel model(b.gpu, ref.observer.pictures);
    model.hang_at = 1;
    UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    Output out;
    feed(*d, ref, 0, 3, &out);
    CHECK(as_mpeg2(d)->pictures_failed() >= 1 && d->statistics().errors >= 1);
    CHECK(as_mpeg2(d)->pictures_decoded() == 1);
  }
  const uint32_t resets = b.gpu.engine_resets;
  CHECK(resets >= 1);   // the hung context's destruction reset VCS0
  MediaModel model(b.gpu, ref.observer.pictures);
  UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref, &out);
  CHECK(same_output(out, ref.out) && as_mpeg2(d)->pictures_failed() == 0);
  CHECK(model.problems().empty());
}

// Memory running out at the n-th allocation of a session (its context, surfaces, row store, bitstream, batch, status page, the CPU
// decoder's own): the session either cannot be made or its pictures fail without leaking anything; with memory back the next session
// decodes the stream.
void test_out_of_memory() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_intra.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 400 && !completed; ++n) {
    model.rewind();
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
      if (d) {
        Output out;
        for (size_t k = 0; k < ref.units.size(); ++k) {
          VideoPacket p;
          p.data = ref.unit(k);
          p.pts_us = int64_t(k) * 40000;
          if (d->submit(p) == SubmitResult::Full) {
            drain(*d, &out);
            (void)d->submit(p);
          }
          drain(*d, &out);
        }
        d->flush();
        drain(*d, &out);
        completed = as_mpeg2(d)->pictures_failed() == 0 && same_output(out, ref.out);
        if (completed) printf("  memory: the stream decodes from allocation %u on\n", n);
      }
    }
    b.arena.clear_failures();
    const bool back = b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before;
    CHECK(back);
    if (!back)
      printf("  allocation %u: device %llu of %llu, heap %llu of %llu\n", n, (unsigned long long)b.arena.live_device_allocations(),
             (unsigned long long)device_before, (unsigned long long)b.arena.live_heap_allocations(), (unsigned long long)heap_before);
  }
  CHECK(completed);
  CHECK(b.gpu.violations_copy().empty());
}

// MPEG-1 (no sequence extension): the CPU decodes it; nothing reaches the engine.
void test_mpeg1_on_cpu() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg1_ibp.m1v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref, &out);
  CHECK(same_output(out, ref.out));
  CHECK(as_mpeg2(d)->pictures_decoded() == 0 && b.gpu.engine(Gen8Engine::Vcs0)->media_commands == 0);
}

// Suspended: pictures are refused (left grey, counted); after resume the stream decodes again from its next intra picture.
void test_suspend() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_intra.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 2, &out);
  CHECK(as_mpeg2(d)->pictures_failed() == 0);
  device.suspend();
  CHECK(!device.open() && b.gt->suspend() == MemStatus::Ok);
  const uint64_t decoded = as_mpeg2(d)->pictures_decoded();
  const uint32_t engine_pictures = model.pictures.load();
  feed(*d, ref, 2, 3, &out);   // refused by the engine (grey), or decoded by the CPU when it starts a new sequence
  CHECK(as_mpeg2(d)->pictures_decoded() == decoded && model.pictures.load() == engine_pictures);
  model.skip();
  const uint64_t refused = as_mpeg2(d)->pictures_failed();
  CHECK(refused <= 1);
  CHECK(b.gt->resume() == MemStatus::Ok);
  device.resume();
  CHECK(device.open());
  feed(*d, ref, 3, ref.units.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(as_mpeg2(d)->pictures_decoded() == decoded + (ref.observer.pictures.size() - 3) && as_mpeg2(d)->pictures_failed() == refused);
  CHECK(out.frames.size() == ref.out.frames.size());
  for (size_t k = 0; k < out.frames.size() && k < ref.out.frames.size(); ++k)
    if (k != 2 || refused == 0) CHECK(out.frames[k] == ref.out.frames[k] && out.pts[k] == ref.out.pts[k]);
}

// Shutdown with a live session: its memory goes back at once; the session (which outlives the device) refuses the engine afterwards
// and decodes nothing more on it. Then the GT stops with nothing of the session left in the GGTT.
void test_shutdown_with_sessions() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_ipp.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  const uint64_t device_before = b.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d;
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    d = device.create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    Output out;
    feed(*d, ref, 0, 3, &out);
    CHECK(as_mpeg2(d)->pictures_decoded() == 3);
    CHECK(b.arena.live_device_allocations() > device_before);
    device.shutdown();
    CHECK(b.arena.live_device_allocations() == device_before && device.live_sessions() == 1);
  }   // the device goes; the session keeps the shared state
  Output rest;
  feed(*d, ref, 3, ref.units.size(), &rest);
  d->flush();
  drain(*d, &rest);
  CHECK(as_mpeg2(d)->pictures_decoded() == 3 && as_mpeg2(d)->pictures_failed() >= 1);   // (a new sequence would go to the CPU)
  d = UniquePointer<IVideoDecoder>();
  CHECK(b.arena.live_device_allocations() == device_before);
}

// Two sessions decoding at once on two threads (one engine: the pictures take turns on its lock), and sessions made and dropped by a
// third thread meanwhile.
void test_threads() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/mpeg2_ibp.m2v", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  Output outputs[2];
  std::atomic<bool> done{false};
  std::atomic<int> made{0};
  auto worker = [&](int k) {
    UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
    if (!d) return;
    for (int round = 0; round < 2; ++round) {
      Output out;
      decode_all(*d, ref, &out);
      d->reset();
      if (round == 1) outputs[k] = std::move(out);
    }
  };
  std::thread churn([&] {
    while (!done.load()) {
      UniquePointer<IVideoDecoder> d = device.create_decoder(mpeg2_config());
      if (d) ++made;
      std::this_thread::yield();
    }
  });
  std::thread a(worker, 0), c(worker, 1);
  a.join();
  c.join();
  done = true;
  churn.join();
  CHECK(same_output(outputs[0], ref.out) && same_output(outputs[1], ref.out));
  CHECK(made.load() > 0 && device.live_sessions() == 0);
  CHECK(model.pictures.load() == 4 * ref.observer.pictures.size());
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_device(0x1616);
  test_device(0x22b0);
  test_stream(0x1616, "tests/data/mpeg2_ibp.m2v", false);
  test_stream(0x1616, "tests/data/mpeg2_matrix.m2v", false);
  test_stream(0x1616, "tests/data/mpeg2_syn_fields.m2v", true);
  test_stream(0x1616, "tests/data/mpeg2_syn_fields_bff.m2v", true);
  test_stream(0x22b0, "tests/data/mpeg2_interlaced.m2v", false);   // interlaced frame pictures
  test_stream(0x22b0, "tests/data/mpeg2_oddsize.m2v", false);
  test_second_engine();
  test_error_report();
  test_hang();
  test_out_of_memory();
  test_mpeg1_on_cpu();
  test_suspend();
  test_shutdown_with_sessions();
  test_threads();
  if (g_failed) {
    printf("IntelGen8VideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8VideoTest: all passed\n");
  return 0;
}
