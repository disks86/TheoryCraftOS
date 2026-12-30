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

// The video engines of a Gen9 GT (IntelSklVideoDevice, IntelSklMpeg2Decoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion
// 2, 2.2 and 5) on the board model of tests/FakeIntelSklBoard.hpp with the video command streamer of tests/FakeIntelSklMedia.hpp. A media
// model plays the MFX engine: for every batch it checks the frame of Media 2 (MI_FLUSH_DW with the video bit first; at the end the flush
// again and MI_STORE_REGISTER_MEM of MFX_ERROR_FLAG, MFX_FRAME_CRC and MFX_MB_COUNT of the batch's own VDBox, in that order), the command
// order of 2.2, every address mapped, the picture state, both matrices and every slice against what a separate CPU decoder reports for the
// same stream, and that the references named are the surfaces it painted for the pictures the CPU decoder predicted from; then it
// "decodes" by writing the CPU decoder's picture into the output surface, Y-tiled NV12. The session must hand back exactly the CPU
// decoder's pictures, in the same order. This does not show that the real engine decodes anything.
//
// Also: the device's announcement (MPEG-2 and VC-1 decode; VC-1 is IntelSklVc1Test), video_codec() on the instance, sessions balanced over VCS0 and VCS1 of a GT3
// (with the second VDBox's status registers), MFX_ERROR_FLAG counted, a hung picture (refused pictures while it owns the memory, the GT
// reset ending it, decoding again after), suspend and resume, the instance stopped under a live session, refused configurations and
// allocation failures.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMpeg2.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware;
using namespace hardware::intel_skl;
using hardware::intel_mem::MemStatus;
using drivertest::FakeIntelSklBoard;
using drivertest::FakeIntelSklMedia;
using hardware::driver::DriverHost;
using hardware::driver::DriverRegistry;

namespace {

constexpr uint32_t kVcs0Base = 0x12000, kVcs1Base = 0x1C000;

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
};

void take_frame(const VideoFrame& f, Output* out) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  out->frames.push_back(std::move(bytes));
}

// A picture as the CPU decoder decoded it (a field is a picture), with the pictures it predicts from by their index in this list.
struct Expected {
  int type = 0, structure = 3;
  bool second_field = false;
  int forward = -1, backward = -1;
  uint32_t mb_width = 0, mb_height = 0;
  uint8_t intra[64] = {}, non_intra[64] = {};
  std::vector<std::vector<uint8_t>> slices;
  std::vector<mpeg2::SliceInfo> info;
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
    e.mb_width = uint32_t(o.seq->mb_width);
    e.mb_height = uint32_t(o.seq->mb_height);
    memcpy(e.intra, o.intra_matrix, 64);
    memcpy(e.non_intra, o.non_intra_matrix, 64);
    for (uint64_t k = 0; k < o.slices.size(); ++k) {
      e.slices.emplace_back(o.slices[k].data(), o.slices[k].data() + o.slices[k].size());
      e.info.push_back(o.slice_info[k]);
    }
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
  MediaModel(FakeIntelSklMedia& engine, const std::vector<Expected>& expected) : engine_(engine), expected_(expected) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
  }
  ~MediaModel() { engine_.media = nullptr; }

  uint32_t error_flags = 0;   // MFX_ERROR_FLAG for every picture
  uint32_t pictures = 0, vcs1_pictures = 0;
  // A picture of the stream that did not reach the engine (the cursor of every engine moves on).
  void skip(uint32_t base) { ++cursor_[base]; }
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Batch {
    std::vector<uint32_t> order;   // the media commands' headers
    uint32_t mode = 0, pitch = 0, cb_rows = 0, width = 0, height = 0;
    uint64_t output = 0, refs[4] = {}, bitstream = 0, row_store = 0;
    uint32_t pic_dw1 = 0, pic_dw2 = 0, pic_dw3 = 0;
    uint8_t qm[2][64] = {};
    bool qm_seen[2] = {false, false};
    std::vector<uint32_t> slice[5];   // per slice: size, offset, dw3, dw4
    size_t slices = 0;
    uint32_t mbs = 0;
  };

  void problem(const std::string& text) {
    if (problems_.size() < 20) problems_.push_back(text);
  }
  static std::string hex(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%08X", v);
    return b;
  }
  bool mapped(uint64_t a, uint64_t bytes) { return a != 0 && engine_.gtt(a, bytes) != nullptr; }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    Batch& b = batches_[base];
    if (d[0] == 0x70000003u) b = Batch{};
    b.order.push_back(d[0]);
    switch (d[0]) {
      case 0x70000003u:   // MFX_PIPE_MODE_SELECT: long format, VLD, pre-deblocking output, decode, MPEG-2
        b.mode = d[1];
        if (d[1] != ((1u << 17) | (1u << 8))) problem("pipe mode " + hex(d[1]));
        break;
      case 0x70010004u:   // MFX_SURFACE_STATE: NV12 (planar 4:2:0 8-bit), Y-major tiled
        b.height = (d[2] >> 18) + 1;
        b.width = ((d[2] >> 4) & 0x3FFF) + 1;
        b.pitch = ((d[3] >> 3) & 0x1FFFF) + 1;
        b.cb_rows = d[4];
        if ((d[3] >> 28) != 4 || !(d[3] & (1u << 27)) || (d[3] & 3u) != 3u || b.pitch % 128 != 0 || b.cb_rows % 32 != 0) problem("surface " + hex(d[3]));
        break;
      case 0x7002003bu:   // MFX_PIPE_BUF_ADDR_STATE (61 dwords): pre-deblocking output, no post-deblocking one
        b.output = d[1] | (uint64_t{d[2]} << 32);
        if (d[4] != 0 || d[5] != 0) problem("post-deblocking output set");
        if (d[3] != 2u) problem("MOCS of the output " + hex(d[3]));   // index 1 (the page table's caching), 9.4
        for (uint32_t r = 0; r < 4; ++r) b.refs[r] = d[19 + 2 * r] | (uint64_t{d[20 + 2 * r]} << 32);
        break;
      case 0x70040008u: b.row_store = d[1] | (uint64_t{d[2]} << 32); break;   // MFX_BSP_BUF_BASE_ADDR_STATE
      case 0x7300000bu: b.pic_dw1 = d[1]; b.pic_dw2 = d[2]; b.pic_dw3 = d[3]; break;   // MFX_MPEG2_PIC_STATE (13)
      case 0x70070010u: {   // MFX_QM_STATE
        if (d[1] > 1) {
          problem("QM type");
          break;
        }
        for (uint32_t i = 0; i < 16; ++i)
          for (uint32_t k = 0; k < 4; ++k) b.qm[d[1]][4 * i + k] = uint8_t(d[2 + i] >> (8 * k));
        b.qm_seen[d[1]] = true;
        break;
      }
      case 0x70030018u: b.bitstream = d[1] | (uint64_t{d[2]} << 32); break;   // MFX_IND_OBJ_BASE_ADDR_STATE
      case 0x73280003u:   // MFD_MPEG2_BSD_OBJECT
        for (int i = 0; i < 4; ++i) b.slice[i].push_back(d[1 + i]);
        b.mbs += (d[3] >> 8) & 0xFF;
        ++b.slices;
        if (d[3] & (1u << 5)) end(base);   // the last slice of the picture: the engine decodes it (before the status stores run)
        break;
      default:
        problem("unexpected media command " + hex(d[0]) + " length " + std::to_string(n));
    }
  }

  void end(uint32_t base) {
    Batch b = batches_[base];
    batches_[base] = Batch{};
    // Media 2.2: the fixed order, the slices last.
    const uint32_t order[] = {0x70000003u, 0x70010004u, 0x7002003bu, 0x70040008u, 0x7300000bu, 0x70070010u, 0x70070010u, 0x70030018u};
    bool in_order = b.order.size() == 8 + b.slices;
    for (size_t i = 0; in_order && i < 8; ++i) in_order = b.order[i] == order[i];
    if (!in_order) problem("command order");
    const size_t index = cursor_[base]++;
    ++pictures;
    if (base == kVcs1Base) ++vcs1_pictures;
    if (index >= expected_.size()) {
      problem("more pictures than the CPU decoder made");
      return;
    }
    const Expected& e = expected_[index];
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(e.mb_width * 16, e.mb_height * 16, &layout)) {
      problem("layout");
      return;
    }
    if (b.width != e.mb_width * 16 || b.height != e.mb_height * 16 || b.pitch != layout.pitch || b.cb_rows != layout.chroma_offset_rows) problem("surface size");
    if (!mapped(b.output, layout.size) || !mapped(b.row_store, e.mb_width * 128) || !mapped(b.bitstream, 64)) problem("an address not mapped");
    // MFX_MPEG2_PIC_STATE: the picture coding type, the structure, the size.
    if (((b.pic_dw2 >> 9) & 3) != uint32_t(e.type) || ((b.pic_dw1 >> 12) & 3) != uint32_t(e.structure)) problem("picture type or structure");
    if ((b.pic_dw3 & 0xFF) != e.mb_width - 1 || ((b.pic_dw3 >> 16) & 0xFF) != e.mb_height - 1) problem("picture size");
    if (!b.qm_seen[0] || !b.qm_seen[1] || memcmp(b.qm[0], e.intra, 64) != 0 || memcmp(b.qm[1], e.non_intra, 64) != 0) problem("matrices");
    // The slices: count, the bytes the engine is pointed at, the position, the quantiser, the last flags.
    if (b.slices != e.slices.size()) problem("slice count");
    uint64_t base_offset = 0;
    for (size_t k = 0; k < b.slices && k < e.slices.size(); ++k) {
      const uint32_t size = b.slice[0][k], offset = b.slice[1][k], dw3 = b.slice[2][k], dw4 = b.slice[3][k];
      const uint64_t skip = e.info[k].mb_bit_offset >> 3;
      if (offset != base_offset + skip || size != e.slices[k].size() - skip) problem("slice place in the bitstream");
      const uint8_t* bytes = engine_.gtt(b.bitstream + offset, size);
      if (!bytes || memcmp(bytes, e.slices[k].data() + skip, size) != 0) problem("slice bytes");
      if ((dw3 & 7) != (e.info[k].mb_bit_offset & 7) || (dw3 >> 24) != uint32_t(e.info[k].mb_col) || ((dw3 >> 16) & 0xFF) != uint32_t(e.info[k].mb_row))
        problem("slice position");
      if ((dw4 >> 24) != uint32_t(e.info[k].quantiser_scale_code)) problem("slice quantiser");
      const bool last = k + 1 == b.slices;
      if (bool(dw3 & (1u << 3)) != last || bool(dw3 & (1u << 5)) != last) problem("last slice flags");
      base_offset += e.slices[k].size();
    }
    // References of frame pictures: the surfaces painted with the CPU decoder's reference pictures.
    if (e.structure == 3) {
      auto surface_of = [&](int picture) -> uint64_t {
        for (const auto& [address, painted] : painted_)
          if (painted == picture) return address;
        return 0;
      };
      if (e.type == 2 && e.forward >= 0 && b.refs[0] != surface_of(e.forward)) problem("P reference");
      if (e.type == 3 && ((e.forward >= 0 && b.refs[0] != surface_of(e.forward)) || (e.backward >= 0 && b.refs[1] != surface_of(e.backward))))
        problem("B references");
    }
    // "Decode": the CPU decoder's picture into the output, NV12 Y-tiled.
    uint8_t* out = engine_.gtt(b.output, layout.size);
    if (!out) return;
    const uint32_t w = e.mb_width * 16, h = e.mb_height * 16;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) out[intel_mfx::y_tile_offset(layout.pitch, x, y)] = e.plane[0][uint64_t{y} * e.stride[0] + x];
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x) {
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x, layout.chroma_offset_rows + y)] = e.plane[1][uint64_t{y} * e.stride[1] + x];
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x + 1, layout.chroma_offset_rows + y)] = e.plane[2][uint64_t{y} * e.stride[2] + x];
      }
    // A frame's surface: the frame picture, or the frame of the second field.
    painted_[b.output] = int(index);
    // Media 5: what the status stores read.
    const uint32_t delta = base == kVcs1Base ? 0xA000u : 0u;
    engine_.registers[0x12800 + delta] = error_flags;
    engine_.registers[0x12850 + delta] = 0xC0DE0000u | uint32_t(index);
    engine_.registers[0x12868 + delta] = b.mbs;
  }

  FakeIntelSklMedia& engine_;
  const std::vector<Expected>& expected_;
  std::map<uint32_t, Batch> batches_;
  std::map<uint32_t, size_t> cursor_;
  std::map<uint64_t, int> painted_;
  std::vector<std::string> problems_;
};

void report(const MediaModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  media model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

// Media 2 and 5 around every batch: MI_FLUSH_DW with bit 7 first; at the end MI_FLUSH_DW with bit 7, the three status stores, the end.
bool framed(const FakeIntelSklMedia::Batch& batch) {
  const std::vector<uint32_t>& h = batch.headers;
  if (h.size() < 6 || h.front() != (0x13000000u | (1u << 7) | 2u) || h.back() != 0x05000000u) return false;
  size_t i = h.size() - 1;
  if (h[i - 1] == 0) --i;   // the padding MI_NOOP
  return h[i - 1] == 0x12000002u && h[i - 2] == 0x12000002u && h[i - 3] == 0x12000002u && (h[i - 4] & 0xFFFFFF80u) == 0x13000080u;
}

DecoderConfig mpeg2_config() {
  DecoderConfig c;
  c.codec = VideoCodec::Mpeg2;
  c.output = PixelFormat::I420;
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklMpeg2Decoder* as_mpeg2(IVideoDecoder* d) { return static_cast<IntelSklMpeg2Decoder*>(d); }

// ---------------------------------------------------------------- tests

void test_device() {
  FakeIntelSklBoard board(0x1912, 0x7);   // SKL GT2: VCS0 only
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IVideoCodecDevice* device = instance->video_codec();
  CHECK(device != nullptr && device == instance->video_unit());
  CHECK(host.video_codec(0) == device);
  if (!device) return;
  const VideoCodecInfo& info = device->info();
  CHECK(info.hardware_engine && info.accelerated);
  CHECK(info.decode_codecs == (codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1) |
                                codec_mask(VideoCodec::Hevc) | codec_mask(VideoCodec::Mjpeg)) &&
        info.accelerated_decode_codecs == info.decode_codecs);
  CHECK(info.encode_codecs == codec_mask(VideoCodec::H264) && info.accelerated_encode_codecs == info.encode_codecs &&
        info.max_width == 8192 && info.max_height == 8192);
  CHECK(strcmp(device->engine_summary(), "Gen9 MFX and HCP on VCS0: H.264, MPEG-2, VC-1, JPEG and HEVC Main decode, H.264 encode") == 0);
  // What the device does not serve.
  DecoderConfig vp8 = mpeg2_config();
  vp8.codec = VideoCodec::Vp8;
  CHECK(!device->create_decoder(vp8));
  EncoderConfig enc;
  enc.codec = VideoCodec::Mpeg2;
  CHECK(!device->create_encoder(enc));
  DecoderConfig big = mpeg2_config();
  big.width = 4096;
  CHECK(!device->create_decoder(big));
  DecoderConfig with_record = mpeg2_config();
  const uint8_t record[4] = {1, 2, 3, 4};
  with_record.codec_config = ConstByteView(record, 4);
  CHECK(!device->create_decoder(with_record));
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(instance->video_codec() == nullptr);
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_stream(uint16_t device_id, const char* path) {
  FakeIntelSklBoard board(device_id, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), path, &ref));
  MediaModel model(engine, ref.observer.pictures);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(out.frames.size() == ref.out.frames.size());
    bool same = out.frames.size() == ref.out.frames.size();
    for (size_t i = 0; same && i < out.frames.size(); ++i) same = out.frames[i] == ref.out.frames[i];
    CHECK(same);
    IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
    CHECK(m->pictures_decoded() == ref.observer.pictures.size() && m->pictures_failed() == 0 && m->pictures_flagged() == 0);
    CHECK(model.pictures == ref.observer.pictures.size());
    // Media 5: the last picture's registers read back (the CRC the model left, the macroblocks of its slices).
    CHECK((m->last_status().frame_crc >> 16) == 0xC0DEu && (m->last_status().frame_crc & 0xFFFF) == ref.observer.pictures.size() - 1);
    const Expected& last = ref.observer.pictures.back();
    const uint32_t mbs = last.mb_width * last.mb_height / (last.structure == 3 ? 1 : 2);
    CHECK(m->last_status().mb_count == mbs);
    CHECK(d->statistics().errors == 0 && d->statistics().frames == out.frames.size());
    // Every batch framed by Media 2 and 5, with VCS0's status registers.
    const std::vector<FakeIntelSklMedia::Batch> batches = engine.batches();
    CHECK(batches.size() == ref.observer.pictures.size());
    bool all_framed = true;
    for (const FakeIntelSklMedia::Batch& b : batches) all_framed = all_framed && framed(b) && b.base == kVcs0Base;
    CHECK(all_framed);
  }
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// GT3: two VDBoxes. Sessions alternate between them (the one with fewer sessions), and VCS1's batches store VCS1's registers.
void test_two_vdboxes() {
  FakeIntelSklBoard board(0x1926, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklVideoDevice* device = instance->video_unit();
  CHECK(device->open() && strcmp(device->engine_summary(), "Gen9 MFX on VCS0 and VCS1, HCP on VCS0: H.264, MPEG-2, VC-1, JPEG and HEVC Main decode, H.264 encode") == 0);
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/mpeg2_intra.m2v", &ref));
  MediaModel model(engine, ref.observer.pictures);
  {
    UniquePointer<IVideoDecoder> a = device->create_decoder(mpeg2_config());
    UniquePointer<IVideoDecoder> b = device->create_decoder(mpeg2_config());
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(as_mpeg2(a.get())->engine() == Engine::Vcs0 && as_mpeg2(b.get())->engine() == Engine::Vcs1);
    CHECK(device->sessions_on(Engine::Vcs0) == 1 && device->sessions_on(Engine::Vcs1) == 1 && device->live_sessions() == 2);
    Output out;
    decode_all(*b, ref, &out);
    bool same = out.frames.size() == ref.out.frames.size();
    for (size_t i = 0; same && i < out.frames.size(); ++i) same = out.frames[i] == ref.out.frames[i];
    CHECK(same);
    CHECK(model.vcs1_pictures == ref.observer.pictures.size());
    bool on_vcs1 = true;
    for (const FakeIntelSklMedia::Batch& batch : engine.batches()) on_vcs1 = on_vcs1 && batch.base == kVcs1Base && framed(batch);
    CHECK(on_vcs1);
    // A third session goes to the first VDBox again (a tie).
    UniquePointer<IVideoDecoder> c = device->create_decoder(mpeg2_config());
    CHECK(c && as_mpeg2(c.get())->engine() == Engine::Vcs0);
    a.reset();
    CHECK(device->sessions_on(Engine::Vcs0) == 1);
  }
  CHECK(device->live_sessions() == 0);
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// MFX_ERROR_FLAG set: counted; the concealed picture is kept.
void test_error_flag() {
  FakeIntelSklBoard board(0x5912, 0x2);   // KBL GT2
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/mpeg2_ipp.m2v", &ref));
  MediaModel model(engine, ref.observer.pictures);
  model.error_flags = 0x10;
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(out.frames.size() == ref.out.frames.size());
    IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
    CHECK(m->pictures_flagged() == ref.observer.pictures.size() && m->last_status().error_flags == 0x10);
    CHECK(d->statistics().errors == ref.observer.pictures.size());
  }
  report(model, engine);
  instance->stop();
}

// A picture that does not end: the later pictures are refused without touching the session's memory (no batch reaches the engine)
// until the GT reset ends it; then decoding goes on.
void test_hang() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/mpeg2_intra.m2v", &ref));
  CHECK(ref.units.size() >= 4);
  MediaModel model(engine, ref.observer.pictures);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(m->pictures_decoded() == 1);
    board.hang(kVcs0Base);
    feed(*d, ref, 1, 2, &out);   // submitted, never ends: times out
    CHECK(m->pictures_failed() == 1 && m->session().pictures_run() == 2);
    model.skip(kVcs0Base);
    const size_t runs = engine.batches().size();
    feed(*d, ref, 2, 3, &out);   // refused: the hung picture still owns the memory
    CHECK(m->pictures_failed() == 2 && m->session().pictures_run() == 2 && engine.batches().size() == runs);
    model.skip(kVcs0Base);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    feed(*d, ref, 3, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(m->pictures_decoded() == ref.observer.pictures.size() - 2 && m->pictures_failed() == 2);
    CHECK(out.frames.size() == ref.out.frames.size());
    // The pictures after the reset are the CPU decoder's (intra pictures need no references).
    bool tail_same = out.frames.size() == ref.out.frames.size();
    for (size_t i = 3; tail_same && i < out.frames.size(); ++i) tail_same = out.frames[i] == ref.out.frames[i];
    CHECK(tail_same);
    CHECK(d->statistics().errors == 2);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// 7.5: pictures refused while suspended (no batch), decoding again after resume; video_codec() gone meanwhile.
void test_suspend_resume() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/mpeg2_intra.m2v", &ref));
  MediaModel model(engine, ref.observer.pictures);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
    IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(instance->suspend());
    CHECK(instance->video_codec() == nullptr && !instance->video_unit()->open());
    CHECK(!instance->video_unit()->create_decoder(mpeg2_config()));
    const size_t runs = engine.batches().size();
    feed(*d, ref, 1, 2, &out);
    CHECK(m->pictures_failed() == 1 && engine.batches().size() == runs);
    model.skip(kVcs0Base);
    CHECK(instance->resume());
    CHECK(instance->video_codec() != nullptr);
    feed(*d, ref, 2, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(m->pictures_decoded() == ref.observer.pictures.size() - 1);
    CHECK(out.frames.size() == ref.out.frames.size());
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// The instance stopped under a live session: its memory goes back with the device; the session goes on refusing pictures and is
// destroyed later without touching the GT.
void test_stop_under_session() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/mpeg2_intra.m2v", &ref));
  MediaModel model(engine, ref.observer.pictures);
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 2, &out);
  CHECK(as_mpeg2(d.get())->pictures_decoded() == 2);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  feed(*d, ref, 2, 3, &out);
  CHECK(as_mpeg2(d.get())->pictures_failed() == 1);
  d.reset();
  report(model, engine);
}

// Device memory failing at every allocation of the first picture: the picture fails (grey), nothing leaks, and the next one works.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 20; ++fail_at) {
    FakeIntelSklBoard board(0x1912, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    Reference ref;
    CHECK(make_reference(board.arena(), "tests/data/mpeg2_intra.m2v", &ref));
    MediaModel model(engine, ref.observer.pictures);
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
      CHECK(d);
      if (!d) return;
      IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
      Output out;
      board.arena().fail_after(fail_at, true);
      feed(*d, ref, 0, 1, &out);
      board.arena().clear_failures();
      if (m->pictures_failed() == 1) model.skip(kVcs0Base);
      else CHECK(m->pictures_decoded() == 1);
      feed(*d, ref, 1, 2, &out);
      CHECK(m->pictures_decoded() >= 1);
    }
    CHECK(board.arena().live_device_allocations() == live);
    report(model, engine);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged streams: one bit flipped in every picture unit past its first bytes and the last unit cut in half. The CPU decoder given the
// same bytes is the reference: every picture either reaches the engine or fails, nothing is read or written out of bounds (the
// sanitizers), as many frames come out, and no device memory is left behind.
void test_damaged(uint16_t device_id, const char* path, uint32_t seed) {
  FakeIntelSklBoard board(device_id, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  ref.file = read_file(path);
  CHECK(!ref.file.empty());
  if (ref.file.empty()) return;
  ref.units = split_pictures(ref.file);
  uint32_t x = seed;
  for (const std::pair<size_t, size_t>& u : ref.units) {
    x = x * 1103515245u + 12345u;
    const size_t bytes = u.second - u.first;
    if (bytes > 16) ref.file[u.first + 16 + (x >> 8) % (bytes - 16)] ^= uint8_t(1u << ((x >> 4) & 7));
  }
  ref.units.back().second = ref.units.back().first + (ref.units.back().second - ref.units.back().first) / 2;
  {
    Mpeg2Decoder cpu(board.arena());
    cpu.set_frame_observer(&ref.observer);
    VideoFrame f;
    for (size_t k = 0; k < ref.units.size(); ++k) {
      (void)cpu.decode(ref.unit(k), int64_t(k) * 40000);
      while (cpu.receive(&f)) take_frame(f, &ref.out);
    }
    cpu.flush();
    while (cpu.receive(&f)) take_frame(f, &ref.out);
  }
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(mpeg2_config());
    CHECK(d);
    if (!d) return;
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
    CHECK(out.frames.size() == ref.out.frames.size());
    IntelSklMpeg2Decoder* m = as_mpeg2(d.get());
    CHECK(m->pictures_decoded() + m->pictures_failed() <= ref.observer.pictures.size());
  }
  CHECK(engine.errors() == 0);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_device();
  test_stream(0x1912, "tests/data/mpeg2_intra.m2v");
  test_stream(0x1912, "tests/data/mpeg2_ipp.m2v");
  test_stream(0x1912, "tests/data/mpeg2_ibp.m2v");
  test_stream(0x5912, "tests/data/mpeg2_matrix.m2v");
  test_stream(0x5912, "tests/data/mpeg2_alt.m2v");
  test_stream(0x3E92, "tests/data/mpeg2_interlaced.m2v");
  test_stream(0x1912, "tests/data/mpeg2_syn_fields.m2v");
  test_stream(0x5A84, "tests/data/mpeg2_syn_fields_bff.m2v");   // Broxton/Apollo Lake: LP, no LLC
  test_stream(0x1912, "tests/data/mpeg2_oddsize.m2v");
  test_two_vdboxes();
  test_error_flag();
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  for (uint32_t seed = 1; seed <= 6; ++seed) {
    test_damaged(0x1912, "tests/data/mpeg2_ibp.m2v", seed);
    test_damaged(0x3E92, "tests/data/mpeg2_interlaced.m2v", seed * 7919u);
  }
  if (g_failed) {
    printf("IntelSklVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklVideoTest: all passed\n");
  return 0;
}
