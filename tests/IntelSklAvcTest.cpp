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

// H.264 decoding on the video engines of a Gen9 GT (IntelSklAvcDecoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion 1, 2.1
// and 5) on the board model of tests/FakeIntelSklBoard.hpp with the video command streamer of tests/FakeIntelSklMedia.hpp.
//
// A media model plays the MFX engine. For every batch it checks the frame of Media 2 (MI_FLUSH_DW with the video bit first; at the end the
// flush again and the three MFX status stores of the batch's VDBox), the command order of 2.1 (pipe mode for AVC decode, surface, buffer
// addresses, BSP row stores, the matrices, PICID, the picture state, the bitstream base, then per slice direct mode, reference lists,
// weights, slice state and the bitstream object), the opcodes of the Commands companion, every address mapped and as large as 2.1 says
// (row stores, the frame stores' surfaces and direct motion vector buffers), the post-deblocking output exactly when a slice filters, the
// slices' bytes, and every slice's reference lists - resolved through the frame stores to the order counts they name - against the lists
// a separate CPU decoder builds for the same slice. Then it decodes: the picture is decoded by a CPU decoder in its DXVA mode
// (H264Decoder::decode_external) from the bitstream buffer, with the references the frame stores name (keyed by their surface address,
// with the order counts of MFX_AVC_DIRECTMODE_STATE), and written into the output surface, Y-tiled NV12. A frame store the model never
// decoded into is a "non-existing" frame to it. The session must hand back exactly the pictures of the separate CPU decoder, in the same
// order. This does not show that the real engine decodes anything.
//
// Field pictures, MBAFF frames and monochrome sequences: the picture state's structure, field, MBAFF, frame-only and chroma format fields
// are checked against the slice header and the sequence; a field picture's list entries must be fields (frame bit clear, the parity in
// bit 0) and are resolved to that field's order count; the second field of a pair may have its own frame (the first field) among the
// frame stores, nothing else may name the current surface; the model's references carry the fields decoded into each surface; with
// chroma format 0 the model writes no chroma into the surface (the decoder must give mid-grey).
//
// Model assumptions (not in the document): one picture (a frame or one field) per packet (the bitstream buffer from its start is the
// access unit); a frame's LongTermFrameIdx is the order it first appeared as a long-term reference (enough for the streams here, which
// the list check covers); the engine leaves the other field's lines of the surface alone when it decodes a field, and writes no chroma
// for chroma format 0.
//
// Also: the batch builder against the existing builder for frames, its field forms, refusals and every too-small buffer; the device's
// announcement, the CPU path for what the engine path does not take (a picture wider than 4096) with no batch at all, switching between
// the paths at an IDR picture, an avcC record, two VDBoxes on GT3, MFX_ERROR_FLAG, a hang with the GT reset, suspend and resume, the
// instance stopped under a live session, allocation failures and damaged streams (progressive, interlaced and monochrome).
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Encoder.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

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
constexpr uint16_t kSkl = 0x1912, kSklGt3 = 0x1926, kKbl = 0x5912, kCfl = 0x3E92, kBxt = 0x5A84, kGlk = 0x3184;

uint8_t revision_of(uint16_t id) { return id == kKbl ? 0x2 : id == kBxt ? 0xB : id == kSkl || id == kSklGt3 ? 0x7 : 0x0; }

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

// An Annex B stream cut into access units: before a parameter set, SEI or delimiter that follows a slice, and before a slice whose
// first_mb_in_slice is 0 (its payload's first bit set: ue(v) 0) after another slice.
std::vector<std::vector<uint8_t>> split_access_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;   // of each start code (with the zero of a four-byte one)
  for (size_t i = 0; i + 3 <= d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      starts.push_back(i > 0 && d[i - 1] == 0 ? i - 1 : i);
      i += 2;
    }
  std::vector<std::vector<uint8_t>> units;
  size_t begin = 0;
  bool slices = false;
  for (size_t s : starts) {
    size_t p = s;
    while (d[p] == 0) ++p;
    ++p;   // past the 1
    if (p + 1 >= d.size()) break;
    const int type = d[p] & 31;
    const bool slice = type == 1 || type == 5;
    if (slices && ((type >= 6 && type <= 9) || (slice && (d[p + 1] & 0x80)))) {
      units.emplace_back(d.begin() + long(begin), d.begin() + long(s));
      begin = s;
      slices = false;
    }
    if (slice) slices = true;
  }
  if (begin < d.size()) units.emplace_back(d.begin() + long(begin), d.end());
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

// What the separate CPU decoder made of a stream: its pictures in display order and every slice's reference lists in decoding order.
struct Reference {
  std::vector<std::vector<uint8_t>> units;
  std::vector<uint8_t> avcc;   // when the stream is fed length-prefixed
  std::vector<H264Decoder::SliceRefs> slices;
  Output out;
};

void observe_slice(void* context, const H264Decoder::SliceRefs& refs) { static_cast<Reference*>(context)->slices.push_back(refs); }

bool decode_reference(allocators::IAllocator& a, Reference* ref) {
  H264Decoder cpu(a);
  if (!ref->avcc.empty() && !cpu.configure(ConstByteView(ref->avcc.data(), ref->avcc.size()))) return false;
  cpu.set_slice_observer(&observe_slice, ref);
  VideoFrame f;
  for (size_t k = 0; k < ref->units.size(); ++k) {
    (void)cpu.decode(ConstByteView(ref->units[k].data(), ref->units[k].size()), int64_t(k) * 40000);
    while (cpu.receive(&f)) take_frame(f, &ref->out);
  }
  cpu.flush();
  while (cpu.receive(&f)) take_frame(f, &ref->out);
  return !ref->out.frames.empty();
}

bool make_reference_from(allocators::IAllocator& a, const std::vector<uint8_t>& stream, Reference* ref) {
  if (stream.empty()) return false;
  ref->units = split_access_units(stream);
  return decode_reference(a, ref);
}

bool make_reference(allocators::IAllocator& a, const char* path, Reference* ref) { return make_reference_from(a, read_file(path), ref); }

// A stream the engine path does not take: 4112 x 32 luma samples (257 macroblocks across, past the 4096 of the Media companion 1), four
// pictures from the CPU encoder (Annex B, the first with its parameter sets).
std::vector<uint8_t> wide_stream(allocators::IAllocator& a) {
  std::vector<uint8_t> stream;
  H264Encoder encoder(a);
  if (!encoder.configure(4112, 32, 25, 1, 70, 30)) return stream;
  VideoFrameBuffer picture(a);
  if (!picture.allocate({4112, 32, PixelFormat::I420})) return stream;
  ByteBuffer out(a);
  for (uint32_t n = 0; n < 4; ++n) {
    for (uint32_t p = 0; p < 3; ++p) {
      const ByteView plane = picture.plane(p);
      for (uint64_t i = 0; i < plane.size(); ++i) plane[i] = uint8_t((i * (p + 1) + n * 9) & 0xFF);
    }
    out.clear();
    bool key = false;
    if (!encoder.encode(picture.frame(int64_t(n) * 40000, n == 0), n == 0, &out, &key)) return {};
    const ConstByteView bytes = out.view();
    stream.insert(stream.end(), bytes.data(), bytes.data() + bytes.size());
  }
  return stream;
}

// The stream as an MP4 track carries it: an avcC record with the first SPS and PPS, and every access unit's other NAL units behind
// four-byte lengths.
bool make_length_prefixed(const std::vector<std::vector<uint8_t>>& annexb, Reference* ref) {
  std::vector<uint8_t> sps, pps;
  ref->units.clear();
  for (const std::vector<uint8_t>& au : annexb) {
    std::vector<uint8_t> out;
    h264::for_each_nal(ConstByteView(au.data(), au.size()), 0, [&](const uint8_t* nal, uint64_t size) {
      const int type = nal[0] & 31;
      if (type == 7 && sps.empty()) sps.assign(nal, nal + size);
      if (type == 8 && pps.empty()) pps.assign(nal, nal + size);
      if (type == 7 || type == 8) return;
      for (int i = 3; i >= 0; --i) out.push_back(uint8_t(size >> (8 * i)));
      out.insert(out.end(), nal, nal + size);
    });
    if (!out.empty()) ref->units.push_back(std::move(out));
  }
  if (sps.size() < 4 || pps.empty()) return false;
  ref->avcc = {1, sps[1], sps[2], sps[3], 0xFF, 0xE1, uint8_t(sps.size() >> 8), uint8_t(sps.size())};
  ref->avcc.insert(ref->avcc.end(), sps.begin(), sps.end());
  ref->avcc.push_back(1);
  ref->avcc.push_back(uint8_t(pps.size() >> 8));
  ref->avcc.push_back(uint8_t(pps.size()));
  ref->avcc.insert(ref->avcc.end(), pps.begin(), pps.end());
  return true;
}

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) take_frame(f, out);
}

void feed(IVideoDecoder& d, const Reference& ref, size_t first, size_t last, Output* out) {
  for (size_t k = first; k < last; ++k) {
    VideoPacket p;
    p.data = ConstByteView(ref.units[k].data(), ref.units[k].size());
    p.pts_us = int64_t(k) * 40000;
    SubmitResult r = d.submit(p);
    for (int tries = 0; r == SubmitResult::Full && tries < 32; ++tries) {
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

bool same_frames(const Output& a, const Output& b) {
  if (a.frames.size() != b.frames.size()) {
    printf("  %zu frames, want %zu\n", a.frames.size(), b.frames.size());
    return false;
  }
  for (size_t i = 0; i < a.frames.size(); ++i)
    if (a.frames[i] != b.frames[i] || a.pts[i] != b.pts[i]) {
      size_t diff = 0;
      for (size_t k = 0; k < a.frames[i].size() && k < b.frames[i].size(); ++k) diff += a.frames[i][k] != b.frames[i][k];
      printf("  frame %zu differs: pts %lld / %lld, %zu bytes\n", i, (long long)a.pts[i], (long long)b.pts[i], diff);
      return false;
    }
  return true;
}

// ---------------------------------------------------------------- the media model

// The Commands companion's opcodes (bits 31:16) and the lengths the Gen9 decode sends (see the status file for the difference between the
// companion's lengths and the decode forms: MFX_PIPE_BUF_ADDR_STATE 61, MFX_AVC_IMG_STATE 17, MFX_AVC_SLICE_STATE 11).
constexpr uint32_t kPipeModeSelect = 0x7000, kSurfaceState = 0x7001, kPipeBufAddr = 0x7002, kIndObjBase = 0x7003, kBspBufBase = 0x7004,
                   kQmState = 0x7007, kAvcImgState = 0x7100, kAvcDirectMode = 0x7102, kAvcSliceState = 0x7103, kAvcRefIdx = 0x7104,
                   kAvcWeightOffset = 0x7105, kAvcPicId = 0x7125, kAvcBsdObject = 0x7128;
uint32_t length_of(uint32_t op) {
  switch (op) {
    case kPipeModeSelect: return 5;
    case kSurfaceState: return 6;
    case kPipeBufAddr: return 61;
    case kIndObjBase: return 26;
    case kBspBufBase: return 10;
    case kQmState: return 18;
    case kAvcImgState: return 17;
    case kAvcDirectMode: return 71;
    case kAvcSliceState: return 11;
    case kAvcRefIdx: return 10;
    case kAvcWeightOffset: return 98;
    case kAvcPicId: return 10;
    case kAvcBsdObject: return 6;
    default: return 0;
  }
}

class AvcModel {
 public:
  AvcModel(FakeIntelSklMedia& engine, allocators::IAllocator& a, const Reference& ref)
      : engine_(engine), ref_(ref), decoder_(a), parser_(a), parsed_(a) {
    if (!ref.avcc.empty()) {
      // The model's decoder takes Annex B: the record's parameter sets go in front of every access unit (see decode()).
      nal_length_size_ = (ref.avcc[4] & 3) + 1;
      const ConstByteView record(ref.avcc.data(), ref.avcc.size());
      if (!parser_.configure(record)) problem("avcC");
      size_t pos = 6;
      for (int pass = 0; pass < 2 && pos < ref.avcc.size(); ++pass) {
        const int count = pass == 0 ? (ref.avcc[5] & 31) : ref.avcc[pos++];
        for (int i = 0; i < count && pos + 2 <= ref.avcc.size(); ++i) {
          const size_t len = (size_t(ref.avcc[pos]) << 8) | ref.avcc[pos + 1];
          pos += 2;
          sets_.insert(sets_.end(), {0, 0, 0, 1});
          sets_.insert(sets_.end(), ref.avcc.begin() + long(pos), ref.avcc.begin() + long(pos + len));
          pos += len;
        }
      }
    }
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
    decoder_.set_slice_observer([](void* self, const H264Decoder::SliceRefs& refs) { static_cast<AvcModel*>(self)->decoded_slices_.push_back(refs); }, this);
    h264::PictureInfo* slots[h264::kMaxPictures];
    for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &marked_[i];
    marking_.attach(slots, h264::kMaxPictures);
    marking_.set_decode_order(true);
  }
  ~AvcModel() { engine_.media = nullptr; }

  uint32_t error_flags = 0;
  uint32_t pictures = 0, vcs1_pictures = 0, post_deblocking = 0, field_pictures = 0, mbaff_pictures = 0, mono_pictures = 0;
  uint32_t own_frame_pictures = 0;   // second fields whose own frame (the first field) is a frame store
  bool check_lists = true;   // off where pictures are skipped (the slice cursor would not follow)
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Slice {
    uint32_t type = 0, first_mb = 0, size = 0, offset = 0;
    uint8_t lists[2][32];
    bool has_list[2] = {false, false};
    uint32_t weights = 0;
  };
  struct Batch {
    std::vector<uint32_t> order;
    uint32_t mode = 0, width = 0, height = 0, pitch = 0, cb_rows = 0, mb_width = 0, mb_height = 0, img_dw3 = 0, img_dw4 = 0;
    uint64_t pre = 0, post = 0, intra = 0, deblock = 0, bsd = 0, mpr = 0, refs[16] = {}, bitstream = 0;
    uint64_t dmv[16] = {}, dmv_current = 0;
    int32_t poc[16][2] = {}, current_poc[2] = {};
    uint32_t qms = 0;
    std::vector<Slice> slices;
    Slice pending;
    bool directmode_seen = false;
  };

  void problem(const std::string& text) {
    if (problems_.size() < 20) problems_.push_back(text);
  }
  static std::string hex(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
  }
  bool mapped(uint64_t a, uint64_t bytes) { return a != 0 && engine_.gtt(a, bytes) != nullptr; }
  static uint64_t address(const uint32_t* d, uint32_t i) { return d[i] | (uint64_t{d[i + 1]} << 32); }
  static uint32_t key_of(uint64_t surface) { return uint32_t(surface >> 12); }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    const uint32_t op = d[0] >> 16;
    Batch& b = batches_[base];
    if (op == kPipeModeSelect) b = Batch{};
    b.order.push_back(op);
    const uint32_t want = length_of(op);
    if (want == 0 || n != want || (d[0] & 0xFFF) != want - 2) {
      problem("command " + hex(d[0]) + " of " + std::to_string(n) + " dwords");
      return;
    }
    switch (op) {
      case kPipeModeSelect:   // long format, VLD, decode, AVC (format 2), one of the two outputs
        b.mode = d[1];
        if ((d[1] & 0xF) != 2 || !(d[1] & (1u << 17)) || (d[1] & (3u << 15)) || (d[1] & (1u << 4)) || bool(d[1] & (1u << 8)) == bool(d[1] & (1u << 9)))
          problem("pipe mode " + hex(d[1]));
        break;
      case kSurfaceState:   // NV12 (planar 4:2:0 8-bit, interleaved chroma), Y-major tiled
        b.height = (d[2] >> 18) + 1;
        b.width = ((d[2] >> 4) & 0x3FFF) + 1;
        b.pitch = ((d[3] >> 3) & 0x1FFFF) + 1;
        b.cb_rows = d[4];
        if ((d[3] >> 28) != 4 || !(d[3] & (1u << 27)) || (d[3] & 3u) != 3u || b.pitch % 128 != 0 || b.cb_rows % 32 != 0) problem("surface " + hex(d[3]));
        break;
      case kPipeBufAddr:
        b.pre = address(d, 1);
        b.post = address(d, 4);
        b.intra = address(d, 13);
        b.deblock = address(d, 16);
        for (uint32_t r = 0; r < 16; ++r) b.refs[r] = address(d, 19 + 2 * r);
        if (d[3] != 2u || d[6] != 2u || d[15] != 2u || d[18] != 2u || d[51] != 2u) problem("MOCS of the buffers");   // 9.4: index 1
        break;
      case kBspBufBase:
        b.bsd = address(d, 1);
        b.mpr = address(d, 4);
        break;
      case kQmState: ++b.qms; break;
      case kAvcPicId: break;
      case kAvcImgState:
        b.mb_width = (d[2] & 0xFF) + 1;
        b.mb_height = ((d[2] >> 16) & 0xFF) + 1;
        b.img_dw3 = d[3];
        b.img_dw4 = d[4];
        if (d[1] != b.mb_width * b.mb_height - 1) problem("frame size in macroblocks");   // (the frame's, also for a field)
        break;
      case kIndObjBase: b.bitstream = address(d, 1); break;
      case kAvcDirectMode: {
        for (uint32_t r = 0; r < 16; ++r) b.dmv[r] = address(d, 1 + 2 * r);
        b.dmv_current = address(d, 34);
        for (uint32_t r = 0; r < 16; ++r) {
          b.poc[r][0] = int32_t(d[37 + 2 * r]);
          b.poc[r][1] = int32_t(d[38 + 2 * r]);
        }
        b.current_poc[0] = int32_t(d[69]);
        b.current_poc[1] = int32_t(d[70]);
        b.directmode_seen = true;
        b.pending = Slice{};
        memset(b.pending.lists, 0xFF, sizeof b.pending.lists);
        break;
      }
      case kAvcRefIdx: {
        const uint32_t list = d[1] & 1;
        for (uint32_t k = 0; k < 32; ++k) b.pending.lists[list][k] = uint8_t(d[2 + k / 4] >> (8 * (k % 4)));
        b.pending.has_list[list] = true;
        break;
      }
      case kAvcWeightOffset: ++b.pending.weights; break;
      case kAvcSliceState:
        b.pending.type = d[1] & 0xF;
        b.pending.first_mb = d[4] & 0x7FFF;
        break;
      case kAvcBsdObject:
        b.pending.size = d[1];
        b.pending.offset = d[2];
        if (b.pending.size != 0) b.slices.push_back(b.pending);   // (a phantom slice has no data)
        if (d[4] & (1u << 3)) end(base);
        break;
      default: break;
    }
  }

  void end(uint32_t base) {
    Batch b = batches_[base];
    batches_[base] = Batch{};
    ++pictures;
    if (base == kVcs1Base) ++vcs1_pictures;
    // Media 2.1: the fixed order, then the slices' commands.
    const uint32_t head[] = {kPipeModeSelect, kSurfaceState, kPipeBufAddr, kBspBufBase, kQmState, kQmState};
    bool in_order = b.order.size() > 10;
    for (size_t i = 0; in_order && i < 6; ++i) in_order = b.order[i] == head[i];
    size_t at = 6;
    while (in_order && at < b.order.size() && b.order[at] == kQmState) ++at;
    in_order = in_order && at + 3 < b.order.size() && b.order[at] == kAvcPicId && b.order[at + 1] == kAvcImgState && b.order[at + 2] == kIndObjBase;
    if (!in_order || (b.qms != 2 && b.qms != 4)) problem("command order");
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(b.mb_width * 16, b.mb_height * 16, &layout)) {
      problem("layout");
      return;
    }
    if (b.width != b.mb_width * 16 || b.height != b.mb_height * 16 || b.pitch != layout.pitch || b.cb_rows != layout.chroma_offset_rows) problem("surface size");
    const uint64_t output = b.post ? b.post : b.pre;
    if (b.post) ++post_deblocking;
    const uint64_t w = b.mb_width, dmv_bytes = w * b.mb_height * 128;
    if (!mapped(output, layout.size) || !mapped(b.intra, w * 64) || !mapped(b.deblock, w * 256) || !mapped(b.bsd, w * 128) || !mapped(b.mpr, w * 128) ||
        !mapped(b.dmv_current, dmv_bytes) || !mapped(b.bitstream, 64))
      problem("a buffer not mapped or too small");
    if (!b.directmode_seen) problem("no direct mode state");
    for (uint32_t r = 0; r < 16; ++r) {
      if (bool(b.refs[r]) != bool(b.dmv[r])) problem("frame store without its direct motion vectors");
      if (b.refs[r] && (!mapped(b.refs[r], layout.size) || !mapped(b.dmv[r], dmv_bytes))) problem("frame store not mapped");
      if (b.refs[r] && (b.refs[r] == output) != (b.dmv[r] == b.dmv_current)) problem("frame store with the current picture's surface or motion vectors only");
    }
    const bool output_is_store = std::find(std::begin(b.refs), std::end(b.refs), output) != std::end(b.refs);
    // The bitstream: each slice's bytes a NAL unit of the packet.
    uint64_t au_end = 0;
    for (const Slice& s : b.slices) {
      const uint8_t* bytes = engine_.gtt(b.bitstream + s.offset, s.size);
      if (!bytes) problem("slice past the bitstream");
      else if ((bytes[0] & 31) != 1 && (bytes[0] & 31) != 5) problem("slice data is not a slice NAL unit");
      au_end = std::max<uint64_t>(au_end, uint64_t{s.offset} + s.size);
    }
    // The picture's own headers: what the picture state must say (MFX_AVC_IMG_STATE's structure, field, MBAFF, frame-only and chroma
    // format fields against the slice header and the sequence).
    const uint8_t* au = engine_.gtt(b.bitstream, au_end);
    if (!au || au_end == 0) return;
    const ConstByteView unit(au, au_end);
    int frame_num = 0, max_frame_num = 16;
    bool idr = false, reference = false, field = false, bottom = false, mono = false;
    if (parser_.parse(unit, &parsed_) && !parsed_.empty()) {
      const h264::SliceHeader& h = parsed_[0].header;
      frame_num = h.frame_num;
      idr = h.idr();
      reference = h.nal_ref_idc != 0;
      field = h.field_pic;
      bottom = h.field_pic && h.bottom_field;
      if (const h264::Sps* sps = parser_.sps_for(h)) {
        max_frame_num = 1 << sps->log2_max_frame_num;
        mono = sps->chroma_format_idc == 0;
        const uint32_t structure = !field ? 0u : bottom ? 3u : 1u;
        const bool mbaff = sps->mbaff && !field;
        if (((b.img_dw3 >> 8) & 3u) != structure || bool(b.img_dw4 & 1u) != field || bool(b.img_dw4 & 2u) != mbaff ||
            bool(b.img_dw4 & 4u) != sps->frame_mbs_only || ((b.img_dw4 >> 10) & 3u) != uint32_t(sps->chroma_format_idc) ||
            b.mb_width != uint32_t(sps->mb_w) || b.mb_height != uint32_t(sps->mb_h))
          problem("picture state " + hex(b.img_dw3) + " " + hex(b.img_dw4));
        if (mbaff) ++mbaff_pictures;
        if (field) ++field_pictures;
        if (mono) ++mono_pictures;
        // The model's own record of which fields are references (the marking rules of 8.2.5, MMCO on fields included), for the
        // references it gives its decoder.
        marking_.set_sps(sps);
        (void)marking_.fill_frame_num_gap(h, &AvcModel::no_memory, nullptr);
        marked_cur_ = marking_.begin_picture(h, 0);
        if (marked_cur_) marked_cur_->has_memory = true;
      }
    } else {
      problem("the bitstream does not parse");
    }
    // A second field: the field after a first field of the other parity decoded into the same surface (the model's own pairing). Its frame
    // may be a frame store (the first field is a reference).
    const uint32_t out_key = key_of(output);
    const bool second_field = field && pending_first_ && pending_key_ == out_key && pending_bottom_ != bottom;
    // The lists, by the order counts of the frames or fields they name, against the CPU decoder's.
    std::map<uint32_t, bool> long_term;
    for (const Slice& s : b.slices) {
      for (uint32_t l = 0; l < 2; ++l)
        for (uint32_t k = 0; k < 32; ++k) {
          const uint8_t e = s.lists[l][k];
          if (e == 0xFF) continue;
          const uint32_t store = (e >> 1) & 0xF;
          // A frame picture's entries are frames (bit 5, bit 0 clear), a field picture's fields (bit 5 clear, bit 0 the parity).
          if (bool(e & (1u << 5)) == field || (!field && (e & 1u)) || (e & 0x80u) || !b.refs[store]) problem("list entry " + hex(e));
          if (b.refs[store] == output && !second_field) problem("the current picture in a list");
          if (e & (1u << 6)) long_term[store] = true;
        }
      if (!check_lists) continue;
      if (slice_cursor_ >= ref_.slices.size()) {
        problem("more slices than the CPU decoder decoded");
        continue;
      }
      const H264Decoder::SliceRefs& want = ref_.slices[slice_cursor_++];
      const uint32_t type = uint32_t(want.slice_type);
      if (s.type != type || s.first_mb != uint32_t(want.first_mb)) problem("slice type or first macroblock");
      for (uint32_t l = 0; l < 2; ++l) {
        const bool used = (l == 0 && type != 2) || (l == 1 && type == 1);
        if (used != s.has_list[l]) problem("reference list sent or not");
        if (!used) continue;
        for (int k = 0; k < 32; ++k) {
          const uint8_t e = s.lists[l][k];
          if (k >= want.count[l]) {
            if (e != 0xFF) problem("an entry past the list");
            continue;
          }
          if (e == 0xFF) {
            problem("a missing entry");
            continue;
          }
          const uint32_t store = (e >> 1) & 0xF;
          // A frame's count is the smaller of its fields' (8.2.1), a field's its own.
          const int poc = field ? b.poc[store][e & 1u] : std::min(b.poc[store][0], b.poc[store][1]);
          if (poc != want.poc[l][k] || bool(e & (1u << 6)) != want.long_term[l][k])
            problem("list " + std::to_string(l) + " entry " + std::to_string(k) + ": poc " + std::to_string(poc) + " want " + std::to_string(want.poc[l][k]));
        }
      }
    }
    if (output_is_store && !second_field) problem("the current picture is a frame store");
    if (output_is_store) ++own_frame_pictures;
    // Decode: the access unit (the packet: the bitstream buffer from its start) with the frame stores as references.
    // 8.2.5.2: the frame_num values of a gap, the latest first (the ones the driver's frames for it can be: those kept by the sliding
    // window). Its frames are copies of the reference before the gap (the driver's surfaces are checked to be).
    std::vector<int> gap;
    if (check_lists && !idr && !second_field && have_prev_ref_ && frame_num != prev_ref_frame_num_ && frame_num != (prev_ref_frame_num_ + 1) % max_frame_num) {
      for (int f = (frame_num + max_frame_num - 1) % max_frame_num; f != prev_ref_frame_num_; f = (f + max_frame_num - 1) % max_frame_num) gap.push_back(f);
    }
    size_t next_gap = 0;
    H264Decoder::ExternalReference refs[16];
    uint32_t count = 0;
    for (uint32_t r = 0; r < 16; ++r) {
      if (!b.refs[r]) continue;
      H264Decoder::ExternalReference& x = refs[count++];
      x.key = key_of(b.refs[r]);
      x.top_poc = b.poc[r][0];
      x.bottom_poc = b.poc[r][1];
      // The fields of it that hold a picture (the model's record of what it decoded there): the first field alone for the second field's
      // own frame, both for a decoded frame or field pair.
      auto decoded_fields = fields_.find(x.key);
      x.fields = decoded_fields == fields_.end() ? uint8_t{3} : decoded_fields->second;
      // Of those, the ones marked for reference (a field unmarked by an MMCO stays out of the lists the decoder builds), found by the
      // frame's order counts when they name one picture of the marking alone.
      const h264::PictureInfo* match = nullptr;
      uint32_t matches = 0;
      for (const h264::PictureInfo& m : marked_) {
        if (!m.in_use || (&m != marked_cur_ && !m.is_ref) || m.top_poc != x.top_poc || m.bottom_poc != x.bottom_poc) continue;
        match = &m;
        ++matches;
      }
      if (matches == 1) {
        const uint8_t marked = uint8_t((match->field_ref[0] ? 1u : 0u) | (match->field_ref[1] ? 2u : 0u));
        if (marked != 0) x.fields = uint8_t(x.fields & marked);
      }
      auto known = frame_nums_.find(x.key);
      if (known == frame_nums_.end() && next_gap < gap.size() && have_prev_ref_) {
        // A frame of this picture's gap: the samples of the reference before it, under that reference's key.
        const uint8_t* copy = engine_.gtt(b.refs[r], layout.size);
        const uint8_t* original = engine_.gtt(prev_ref_surface_, layout.size);
        if (!copy || !original || memcmp(copy, original, layout.size) != 0) problem("a non-existing frame is not the reference before it");
        alias_[x.key] = key_of(prev_ref_surface_);
        known = frame_nums_.emplace(x.key, gap[next_gap++]).first;
      }
      x.non_existing = known == frame_nums_.end();
      x.frame_num = x.non_existing ? 0 : known->second;
      if (alias_.count(x.key)) x.key = alias_[x.key];
      if (long_term.count(r)) {
        x.long_term = true;
        auto idx = long_term_idx_.find(x.key);
        if (idx == long_term_idx_.end()) idx = long_term_idx_.emplace(x.key, int(long_term_idx_.size())).first;
        x.frame_num = idx->second;
      }
      // The marking knows it exactly: long-term (with its LongTermFrameIdx) or short-term (with its frame_num), also when no list of the
      // picture names it.
      if (matches == 1) {
        const bool lt = match->field_ref[0] == 2 || match->field_ref[1] == 2;
        x.long_term = lt;
        if (lt) x.frame_num = match->long_term_idx;
        else if (!x.non_existing) x.frame_num = match->frame_num;
      }
    }
    H264Decoder::ExternalPicture picture;
    picture.key = key_of(output);
    picture.top_poc = b.current_poc[0];
    picture.bottom_poc = b.current_poc[1];
    picture.references = ArrayView<const H264Decoder::ExternalReference>(refs, count);
    VideoFrame decoded;
    std::vector<uint8_t> annexb;
    ConstByteView input = unit;
    if (nal_length_size_ != 0) {
      annexb = sets_;
      h264::for_each_nal(unit, nal_length_size_, [&](const uint8_t* nal, uint64_t size) {
        annexb.insert(annexb.end(), {0, 0, 0, 1});
        annexb.insert(annexb.end(), nal, nal + size);
      });
      input = ConstByteView(annexb.data(), annexb.size());
    }
    decoded_slices_.clear();
    const H264Decoder::ExternalStatus st = decoder_.decode_external(input, picture, &decoded);
    // The model's own decode used the lists the batch names (its references describe the frame stores rightly; only where it saw every
    // picture of the stream).
    if (check_lists && decoded_slices_.size() != b.slices.size()) problem("the model decoded " + std::to_string(decoded_slices_.size()) + " slices of " + std::to_string(b.slices.size()));
    for (size_t k = 0; check_lists && k < decoded_slices_.size() && k < b.slices.size(); ++k) {
      const Slice& sl = b.slices[k];
      for (uint32_t l = 0; l < 2; ++l) {
        if (!sl.has_list[l]) continue;
        for (int e = 0; e < decoded_slices_[k].count[l] && e < 32; ++e) {
          const uint8_t entry = sl.lists[l][e];
          if (entry == 0xFF) break;
          const uint32_t store = (entry >> 1) & 0xF;
          const int poc = field ? b.poc[store][entry & 1u] : std::min(b.poc[store][0], b.poc[store][1]);
          if (poc != decoded_slices_[k].poc[l][e])
            problem("the model's decode: list " + std::to_string(l) + " entry " + std::to_string(e) + " poc " + std::to_string(decoded_slices_[k].poc[l][e]) +
                    " where the batch names " + std::to_string(poc) + " (picture " + std::to_string(pictures) + ")");
        }
      }
    }
    if (marked_cur_) marking_.finish_picture(parsed_[parsed_.count() - 1].header);
    marked_cur_ = nullptr;
    if (st != H264Decoder::ExternalStatus::Decoded) problem("the model's decode: " + std::to_string(int(st)));
    frame_nums_[picture.key] = frame_num;
    const uint8_t own = !field ? uint8_t{3} : bottom ? uint8_t{2} : uint8_t{1};
    if (second_field) {
      fields_[picture.key] = uint8_t(fields_[picture.key] | own);
      pending_first_ = false;
    } else {
      fields_[picture.key] = own;
      long_term_idx_.erase(picture.key);
      pending_first_ = field;
      pending_key_ = picture.key;
      pending_bottom_ = bottom;
    }
    alias_.erase(picture.key);
    for (auto it = alias_.begin(); it != alias_.end();) it = it->second == picture.key ? alias_.erase(it) : std::next(it);
    if (idr) have_prev_ref_ = false;
    if (reference) {
      have_prev_ref_ = true;
      prev_ref_frame_num_ = frame_num;
      prev_ref_surface_ = output;
    } else if (!gap.empty()) {
      prev_ref_frame_num_ = gap.front();   // (7.4.3: PrevRefFrameNum is the last inferred frame_num)
    }
    if (st == H264Decoder::ExternalStatus::Decoded || st == H264Decoder::ExternalStatus::MissingReference) {
      uint8_t* out = engine_.gtt(output, layout.size);
      const uint32_t pw = b.mb_width * 16, ph = b.mb_height * 16;
      if (out && decoded.format.width >= pw && decoded.format.height >= ph) {
        for (uint32_t y = 0; y < ph; ++y)
          for (uint32_t x = 0; x < pw; ++x) out[intel_mfx::y_tile_offset(layout.pitch, x, y)] = decoded.plane[0][uint64_t{y} * decoded.stride[0] + x];
        // Chroma format 0: the engine writes no chroma (what the surface held stays).
        for (uint32_t y = 0; !mono && y < ph / 2; ++y)
          for (uint32_t x = 0; x < pw / 2; ++x) {
            out[intel_mfx::y_tile_offset(layout.pitch, 2 * x, layout.chroma_offset_rows + y)] = decoded.plane[1][uint64_t{y} * decoded.stride[1] + x];
            out[intel_mfx::y_tile_offset(layout.pitch, 2 * x + 1, layout.chroma_offset_rows + y)] = decoded.plane[2][uint64_t{y} * decoded.stride[2] + x];
          }
      }
    }
    // Media 5: what the status stores read.
    const uint32_t delta = base == kVcs1Base ? 0xA000u : 0u;
    engine_.registers[0x12800 + delta] = error_flags;
    engine_.registers[0x12850 + delta] = 0xC0DE0000u | (pictures - 1);
    engine_.registers[0x12868 + delta] = b.mb_width * b.mb_height;
  }

  FakeIntelSklMedia& engine_;
  const Reference& ref_;
  H264Decoder decoder_;
  std::vector<H264Decoder::SliceRefs> decoded_slices_;   // what the model's decoder built for the picture
  H264StreamParser parser_;
  List<H264Slice> parsed_;
  int nal_length_size_ = 0;
  std::map<uint32_t, Batch> batches_;
  std::map<uint32_t, int> frame_nums_, long_term_idx_;
  std::map<uint32_t, uint32_t> alias_;   // a non-existing frame's surface -> the reference it copies
  std::vector<uint8_t> sets_;            // the avcC record's parameter sets, Annex B
  std::map<uint32_t, uint8_t> fields_;   // surface -> the fields decoded into it (bit 0 top, bit 1 bottom)
  static bool no_memory(void*, h264::PictureInfo* frame, const h264::PictureInfo*) {
    frame->has_memory = true;
    return true;
  }
  h264::Dpb marking_;
  h264::PictureInfo marked_[h264::kMaxPictures];
  h264::PictureInfo* marked_cur_ = nullptr;
  bool pending_first_ = false, pending_bottom_ = false;
  uint32_t pending_key_ = 0;
  bool have_prev_ref_ = false;
  int prev_ref_frame_num_ = 0;
  uint64_t prev_ref_surface_ = 0;
  size_t slice_cursor_ = 0;
  std::vector<std::string> problems_;
};

void report(const AvcModel& model, const FakeIntelSklMedia& engine) {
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

DecoderConfig avc_config(const Reference* ref = nullptr) {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  if (ref && !ref->avcc.empty()) c.codec_config = ConstByteView(ref->avcc.data(), ref->avcc.size());
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklAvcDecoder* as_avc(IVideoDecoder* d) { return static_cast<IntelSklAvcDecoder*>(d); }

// ---------------------------------------------------------------- tests

void test_helpers() {
  FakeIntelSklBoard board(kSkl, 0x7);
  allocators::IAllocator& a = board.arena();
  h264::Sps s;
  s.valid = true;
  s.mb_w = 120;
  s.mb_h = 68;
  CHECK(avc_engine_takes(s));
  h264::Sps big = s;
  big.mb_w = 257;
  CHECK(!avc_engine_takes(big));
  big = s;
  big.mb_h = 256;
  big.mb_w = 256;
  CHECK(avc_engine_takes(big));
  h264::Sps other = s;
  other.frame_mbs_only = false;
  CHECK(avc_engine_takes(other));
  other.mbaff = true;
  CHECK(avc_engine_takes(other));
  other = s;
  other.chroma_format_idc = 0;
  CHECK(avc_engine_takes(other));
  other.chroma_format_idc = 2;   // 4:2:2 "not supported" (MFX_AVC_IMG_STATE)
  CHECK(!avc_engine_takes(other));
  other.chroma_format_idc = 3;
  CHECK(!avc_engine_takes(other));
  // The picture parameters: structure, MBAFF, chroma format, and the refusals.
  {
    h264::Pps pps;
    pps.chroma_qp_offset[0] = -3;
    pps.chroma_qp_offset[1] = 2;
    pps.cabac = true;
    h264::SliceHeader h;
    h.nal_ref_idc = 1;
    intel_mfx::AvcPicture pic;
    CHECK(avc_picture_params(s, pps, h, &pic) && !pic.field_pic && !pic.mbaff_frame && pic.frame_mbs_only && pic.chroma_format_idc == 1 &&
          pic.width_in_mbs == 120 && pic.height_in_mbs == 68 && pic.entropy_coding_cabac && pic.reference_picture && pic.chroma_qp_index_offset == -3);
    h264::Sps inter = s;
    inter.frame_mbs_only = false;
    inter.mbaff = true;
    CHECK(avc_picture_params(inter, pps, h, &pic) && pic.mbaff_frame && !pic.field_pic && !pic.frame_mbs_only);
    h.field_pic = true;
    h.bottom_field = true;
    CHECK(avc_picture_params(inter, pps, h, &pic) && !pic.mbaff_frame && pic.field_pic && pic.bottom_field && pic.height_in_mbs == 68);
    h.bottom_field = false;
    CHECK(avc_picture_params(inter, pps, h, &pic) && pic.field_pic && !pic.bottom_field);
    CHECK(!avc_picture_params(s, pps, h, &pic));          // a field in a frame-only sequence
    inter.mb_h = 67;
    CHECK(!avc_picture_params(inter, pps, h, &pic));      // an odd frame height in macroblocks cannot hold field pairs
    h.field_pic = false;
    CHECK(!avc_picture_params(inter, pps, h, &pic));      // nor MBAFF pairs
    h264::Sps mono = s;
    mono.chroma_format_idc = 0;
    CHECK(avc_picture_params(mono, pps, h, &pic) && pic.chroma_format_idc == 0);
    h264::Sps bad = s;
    bad.chroma_format_idc = 2;
    CHECK(!avc_picture_params(bad, pps, h, &pic));
  }
  // The reference entries: frames with bit 5, fields without it and with their parity in bit 0.
  static_assert(avc_field_ref_entry(0, false, false) == 0x00 && avc_field_ref_entry(3, false, true) == 0x07 &&
                avc_field_ref_entry(15, true, true) == 0x5F && avc_field_ref_entry(15, true, false) == 0x5E, "field entries");
  static_assert(intel_mfx::avc_ref_idx_entry(3, false) == 0x26 && intel_mfx::avc_ref_idx_entry(15, true) == 0x7E, "frame entries");
  other = s;
  other = s;
  other.qpprime_bypass = true;
  CHECK(!avc_engine_takes(other));
  other = s;
  other.valid = false;
  CHECK(!avc_engine_takes(other));
  CHECK(avc_job_dwords(kAvcMaxSlices) + 16 <= SklVideoSession::kMaxBatchDwords);
  // The parameter sets of an access unit, in its own framing.
  const uint8_t annexb[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 9, 9, 0, 0, 1, 0x06, 5};
  ByteBuffer out(a);
  CHECK(avc_parameter_set_units(ConstByteView(annexb, sizeof annexb), 0, out));
  const uint8_t want[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3};
  CHECK(out.size() == sizeof want && memcmp(out.view().data(), want, sizeof want) == 0);
  const uint8_t prefixed[] = {0, 3, 0x67, 1, 2, 0, 2, 0x65, 7, 0, 1, 0x68};
  ByteBuffer out2(a);
  CHECK(avc_parameter_set_units(ConstByteView(prefixed, sizeof prefixed), 2, out2));
  const uint8_t want2[] = {0, 3, 0x67, 1, 2, 0, 1, 0x68};
  CHECK(out2.size() == sizeof want2 && memcmp(out2.view().data(), want2, sizeof want2) == 0);
  // Truncated input: what is whole is taken, nothing is read past the end (the sanitizers).
  for (size_t cut = 0; cut < sizeof prefixed; ++cut) {
    ByteBuffer o(a);
    CHECK(avc_parameter_set_units(ConstByteView(prefixed, cut), 2, o));
    CHECK(o.size() <= sizeof want2);
  }
  for (size_t cut = 0; cut < sizeof annexb; ++cut) {
    ByteBuffer o(a);
    CHECK(avc_parameter_set_units(ConstByteView(annexb, cut), 0, o));
  }
}

// avc_build_batch: for frames exactly the commands of the existing builder (without its MI_BATCH_BUFFER_END), for fields the field forms
// (picture structure, field entries passed through), and every refusal and every too-small buffer.
void test_builder() {
  FakeIntelSklBoard board(kSkl, 0x7);
  allocators::IAllocator& a = board.arena();
  for (const char* path : {"tests/data/h264_bframes.h264", "tests/data/h264_cqm.h264", "tests/data/h264_fields_cavlc.h264"}) {
    const std::vector<std::vector<uint8_t>> units = split_access_units(read_file(path));
    CHECK(units.size() > 3);
    H264StreamParser parser(a);
    List<H264Slice> slices(a);
    uint32_t built = 0, fields = 0;
    for (size_t u = 0; u < units.size() && u < 8; ++u) {
      const ConstByteView au(units[u].data(), units[u].size());
      if (!parser.parse(au, &slices) || slices.empty()) continue;
      const h264::Sps* sps = parser.sps_for(slices[0].header);
      const h264::Pps* pps = parser.pps_for(slices[0].header);
      CHECK(sps && pps);
      if (!sps || !pps) continue;
      const bool field = slices[0].header.field_pic;
      // Two frame stores and lists naming them (the entries as the decoder makes them).
      SklAvcJob job;
      intel_mfx::AvcPictureJob old;
      struct Row {
        uint8_t e[32];
        void fill(uint8_t v) { memset(e, v, sizeof e); }
        uint8_t& operator[](size_t i) { return e[i]; }
      };
      static_assert(sizeof(Row) == 32, "rows of entries are packed, as the job's row pointers walk them");
      std::vector<Row> rows0(slices.count()), rows1(slices.count()), idx0(slices.count()), idx1(slices.count());
      for (uint32_t f = 0; f < 2; ++f) {
        intel_mfx::AvcFrameStore& fs = job.frames[f];
        fs.used = true;
        fs.picture = 0x100000 + 0x100000 * f;
        fs.direct_mv = 0x800000 + 0x10000 * f;
        fs.poc[0] = int32_t(4 * f);
        fs.poc[1] = int32_t(4 * f + 1);
        old.frames[f] = fs;
      }
      for (size_t k = 0; k < slices.count(); ++k) {
        rows0[k].fill(0xFF);
        rows1[k].fill(0xFF);
        idx0[k].fill(0xFF);
        idx1[k].fill(0xFF);
        for (int e = 0; e < slices[k].header.num_ref_idx[0] && e < 32; ++e) {
          rows0[k][size_t(e)] = field ? avc_field_ref_entry(uint32_t(e & 1), false, (e & 2) != 0) : intel_mfx::avc_ref_idx_entry(uint32_t(e & 1), false);
          idx0[k][size_t(e)] = uint8_t(e & 1);
        }
        for (int e = 0; e < slices[k].header.num_ref_idx[1] && e < 32; ++e) {
          rows1[k][size_t(e)] = field ? avc_field_ref_entry(uint32_t((e + 1) & 1), false, false) : intel_mfx::avc_ref_idx_entry(uint32_t((e + 1) & 1), false);
          idx1[k][size_t(e)] = uint8_t((e + 1) & 1);
        }
      }
      job.sets = old.sets = parser.parameter_sets();
      job.sps = old.sps = sps;
      job.pps = old.pps = pps;
      job.slices = old.slices = slices.view();
      job.access_unit = old.access_unit = au;
      job.bitstream_address = old.bitstream_address = 0x4000000;
      job.entries0 = &rows0[0].e;
      job.entries1 = &rows1[0].e;
      old.ref_list0 = &idx0[0].e;
      old.ref_list1 = &idx1[0].e;
      intel_mfx::AvcBuffers& b = job.buffers;
      b.mocs = 2;
      b.current_picture = 0x2000000;
      b.direct_mv_current = 0x2800000;
      b.intra_row_store = 0x3000000;
      b.deblocking_row_store = 0x3100000;
      b.bsd_mpc_row_store = 0x3200000;
      b.mpr_row_store = 0x3300000;
      old.buffers = b;
      job.current_poc[0] = old.current_poc[0] = 8;
      job.current_poc[1] = old.current_poc[1] = 9;
      std::vector<uint32_t> mine(avc_job_dwords(slices.count())), theirs(avc_job_dwords(slices.count()) + 2);
      uint64_t n_mine = 0, n_theirs = 0;
      CHECK(avc_build_batch(job, ArrayView<uint32_t>(mine.data(), mine.size()), &n_mine) == intel_mfx::AvcBatchError::None);
      ++built;
      if (!field) {
        CHECK(intel_mfx::build_avc_decode_batch(old, ArrayView<uint32_t>(theirs.data(), theirs.size()), &n_theirs) == intel_mfx::AvcBatchError::None);
        // The existing builder's batch end (an MI_NOOP in front of it when needed) is the only difference.
        uint64_t end = n_theirs;
        if (end > 0 && theirs[end - 1] == intel_mfx::kMiBatchBufferEnd) --end;
        if (end > n_mine && theirs[end - 1] == 0) --end;
        CHECK(end == n_mine && std::equal(mine.begin(), mine.begin() + long(n_mine), theirs.begin()));
      } else {
        ++fields;
        // MFX_AVC_IMG_STATE: structure 1 or 3, the field bit, not frame-only; the field entries as given.
        bool img = false, entries = true;
        for (uint64_t i = 0; i + 4 < n_mine; ++i) {
          if ((mine[i] >> 16) == kAvcImgState) {
            const uint32_t structure = (mine[i + 3] >> 8) & 3;
            img = structure == (slices[0].header.bottom_field ? 3u : 1u) && (mine[i + 4] & 1u) && !(mine[i + 4] & 4u);
          }
          if ((mine[i] >> 16) == kAvcRefIdx)
            for (uint32_t k = 0; k < 32; ++k) {
              const uint8_t e = uint8_t(mine[i + 2 + k / 4] >> (8 * (k % 4)));
              entries = entries && (e == 0xFF || !(e & (1u << 5)));
            }
        }
        CHECK(img && entries);
      }
      // Every too-small buffer: NoRoom, nothing past it written.
      for (uint64_t room = 0; room < n_mine; room += (room < 64 ? 1 : 37)) {
        std::vector<uint32_t> small(room + 1, 0xDEADBEEFu);
        uint64_t n = 0;
        CHECK(avc_build_batch(job, ArrayView<uint32_t>(small.data(), room), &n) == intel_mfx::AvcBatchError::NoRoom && n == 0 && small[room] == 0xDEADBEEFu);
      }
      // The refusals.
      uint64_t n = 0;
      const ArrayView<uint32_t> space(mine.data(), mine.size());
      SklAvcJob bad = job;
      bad.sets = nullptr;
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      bad = job;
      bad.slices = ArrayView<const H264Slice>();
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      bad = job;
      bad.buffers.direct_mv_current = 0;
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      bad = job;
      bad.access_unit = au.first(au.size() / 2);
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      bad = job;
      bad.frames[1].direct_mv = 0;
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      if (slices[0].header.type != h264::kSliceI) {
        bad = job;
        bad.frames[0].used = false;   // the first entry of list 0 names it
        CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
        bad = job;
        bad.entries0 = nullptr;
        CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      }
      // A slice past the picture (a field has half the frame's macroblocks).
      List<H264Slice> moved(a);
      CHECK(moved.reserve(slices.count()));
      for (const H264Slice& sl : slices) CHECK(moved.push_back(sl));
      moved[0].header.first_mb = sps->mb_w * sps->mb_h / (field || sps->mbaff ? 2 : 1);
      bad = job;
      bad.slices = moved.view();
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::BadInput);
      // A field in a frame-only sequence, 4:2:2: not what the engine path takes.
      h264::Sps other = *sps;
      other.chroma_format_idc = 2;
      bad = job;
      bad.sps = &other;
      CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::Unsupported);
      if (field) {
        other = *sps;
        other.frame_mbs_only = true;
        bad.sps = &other;
        CHECK(avc_build_batch(bad, space, &n) == intel_mfx::AvcBatchError::Unsupported);
      }
    }
    CHECK(built > 3);
    if (strstr(path, "fields")) CHECK(fields == built);
  }
}

void test_device() {
  FakeIntelSklBoard board(kSkl, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IVideoCodecDevice* device = instance->video_codec();
  CHECK(device != nullptr);
  if (!device) return;
  CHECK(device->can_decode(VideoCodec::H264) && (device->info().accelerated_decode_codecs & codec_mask(VideoCodec::H264)));
  CHECK(strstr(device->engine_summary(), "H.264") != nullptr);
  UniquePointer<IVideoDecoder> d = device->create_decoder(avc_config());
  CHECK(d && d->codec() == VideoCodec::H264 && as_avc(d.get())->path() == IntelSklAvcDecoder::Path::None);
  CHECK(d && d->output_format().width == 0);
  DecoderConfig big = avc_config();
  big.width = 4097;
  CHECK(!device->create_decoder(big));
  big.width = 4096;
  big.height = 4096;
  CHECK(device->create_decoder(big));
  // A bad avcC record.
  const uint8_t bad[] = {1, 0x64, 0, 0x1F, 0xFF, 0xE1, 0, 9, 0x67};
  DecoderConfig with_bad = avc_config();
  with_bad.codec_config = ConstByteView(bad, sizeof bad);
  CHECK(!device->create_decoder(with_bad));
  const uint8_t short_record[] = {1, 2, 3};
  with_bad.codec_config = ConstByteView(short_record, sizeof short_record);
  CHECK(!device->create_decoder(with_bad));
  // A packet with no slice and no parameter set, before anything.
  if (d) {
    const uint8_t sei[] = {0, 0, 1, 0x06, 5, 1, 0, 0x80};
    VideoPacket p;
    p.data = ConstByteView(sei, sizeof sei);
    CHECK(d->submit(p) == SubmitResult::Invalid);
    // A P picture before any IDR picture: nothing to decode yet (its parameter sets are known, the path is not chosen).
    const std::vector<std::vector<uint8_t>> units = split_access_units(read_file("tests/data/h264_cavlc.h264"));
    CHECK(units.size() > 2);
    std::vector<uint8_t> sets;
    h264::for_each_nal(ConstByteView(units[0].data(), units[0].size()), 0, [&](const uint8_t* nal, uint64_t size) {
      if ((nal[0] & 31) != 7 && (nal[0] & 31) != 8) return;
      sets.insert(sets.end(), {0, 0, 0, 1});
      sets.insert(sets.end(), nal, nal + size);
    });
    p.data = ConstByteView(sets.data(), sets.size());
    CHECK(!sets.empty() && d->submit(p) == SubmitResult::Accepted);
    p.data = ConstByteView(units[2].data(), units[2].size());
    CHECK(d->submit(p) == SubmitResult::Invalid && as_avc(d.get())->path() == IntelSklAvcDecoder::Path::None);
    CHECK(engine.batches().empty());
  }
  d.reset();
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// What the model saw of a stream's pictures.
struct StreamCounts {
  uint32_t pictures = 0, fields = 0, mbaff = 0, mono = 0, own_frame = 0;
};

StreamCounts test_stream(uint16_t device_id, const char* path, bool length_prefixed = false) {
  StreamCounts counts;
  FakeIntelSklBoard board(device_id, revision_of(device_id));
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return counts;
  Reference ref;
  if (length_prefixed) {
    const std::vector<uint8_t> file = read_file(path);
    CHECK(make_length_prefixed(split_access_units(file), &ref) && decode_reference(board.arena(), &ref));
  } else {
    CHECK(make_reference(board.arena(), path, &ref));
  }
  size_t pictures = 0;
  for (const H264Decoder::SliceRefs& s : ref.slices) pictures += s.first_mb == 0;
  {
    AvcModel model(engine, board.arena(), ref);
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config(&ref));
    CHECK(d);
    if (!d) return counts;
    Output out;
    decode_all(*d, ref, &out);
    const bool same = same_frames(out, ref.out);
    if (!same) printf("  %s on 0x%04X: %zu frames, the CPU decoder %zu\n", path, device_id, out.frames.size(), ref.out.frames.size());
    CHECK(same);
    IntelSklAvcDecoder* m = as_avc(d.get());
    CHECK(m->path() == IntelSklAvcDecoder::Path::Engine);
    CHECK(m->pictures_decoded() == pictures && m->pictures_failed() == 0 && m->pictures_flagged() == 0);
    CHECK(model.pictures == pictures);
    CHECK((m->last_status().frame_crc >> 16) == 0xC0DEu && (m->last_status().frame_crc & 0xFFFF) == pictures - 1);
    CHECK(d->statistics().errors == 0 && d->statistics().frames == out.frames.size() && d->statistics().packets == ref.units.size());
    CHECK(ref.out.frames.empty() || d->output_format().width > 0);
    const std::vector<FakeIntelSklMedia::Batch> batches = engine.batches();
    CHECK(batches.size() == pictures);
    bool all_framed = true;
    for (const FakeIntelSklMedia::Batch& b : batches) all_framed = all_framed && framed(b) && b.base == kVcs0Base;
    CHECK(all_framed);
    report(model, engine);
    counts.pictures = model.pictures;
    counts.fields = model.field_pictures;
    counts.mbaff = model.mbaff_pictures;
    counts.mono = model.mono_pictures;
    counts.own_frame = model.own_frame_pictures;
  }
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  return counts;
}

// What the engine path does not take is the CPU decoder's: no batch, the same pictures.
void test_cpu_stream(const std::vector<uint8_t>& stream) {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference_from(board.arena(), stream, &ref));
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(!ref.out.frames.empty() && same_frames(out, ref.out));
    CHECK(as_avc(d.get())->path() == IntelSklAvcDecoder::Path::Cpu && as_avc(d.get())->pictures_decoded() == 0);
    CHECK(engine.batches().empty());
    CHECK(ref.out.frames.empty() || d->output_format().width > 0);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// One stream after the other: the path changes at the second one's IDR picture, after everything of the first is out.
void test_switch(const std::vector<uint8_t>& first, const std::vector<uint8_t>& second, IntelSklAvcDecoder::Path first_path,
                 IntelSklAvcDecoder::Path second_path) {
  FakeIntelSklBoard board(kCfl, 0x0);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  std::vector<uint8_t> a = first, b = second;
  CHECK(!a.empty() && !b.empty());
  a.insert(a.end(), b.begin(), b.end());
  ref.units = split_access_units(a);
  CHECK(decode_reference(board.arena(), &ref));
  const size_t first_units = split_access_units(first).size();
  // What comes out: each stream's pictures as the CPU decoder makes them alone (an IDR picture outputs every earlier picture, 8.2.5.1
  // with no_output_of_prior_pics_flag 0; the CPU decoder given the two streams joined loses the last ones of the first, a difference
  // of the shared CPU decoder recorded in the status file).
  Output want;
  {
    Reference r1, r2;
    CHECK(make_reference_from(board.arena(), first, &r1) && make_reference_from(board.arena(), second, &r2));
    want = r1.out;
    for (size_t i = 0; i < r2.out.frames.size(); ++i) {
      want.frames.push_back(r2.out.frames[i]);
      want.pts.push_back(r2.out.pts[i] + int64_t(first_units) * 40000);
    }
  }
  {
    AvcModel model(engine, board.arena(), ref);
    model.check_lists = false;   // (the CPU decoder's slices of the other stream are in the list too)
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    IntelSklAvcDecoder* m = as_avc(d.get());
    Output out;
    feed(*d, ref, 0, first_units, &out);
    CHECK(m->path() == first_path);
    feed(*d, ref, first_units, ref.units.size(), &out);
    CHECK(m->path() == second_path);
    d->flush();
    drain(*d, &out);
    CHECK(same_frames(out, want));
    CHECK(m->pictures_failed() == 0);
    report(model, engine);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// GT3: MFX work balanced over the two VDBoxes; VCS1's batches store VCS1's registers.
void test_two_vdboxes() {
  FakeIntelSklBoard board(kSklGt3, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklVideoDevice* device = instance->video_unit();
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_bframes.h264", &ref));
  {
    AvcModel model(engine, board.arena(), ref);
    UniquePointer<IVideoDecoder> a = device->create_decoder(avc_config());
    UniquePointer<IVideoDecoder> b = device->create_decoder(avc_config());
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(as_avc(a.get())->engine() == Engine::Vcs0 && as_avc(b.get())->engine() == Engine::Vcs1);
    Output out;
    decode_all(*b, ref, &out);
    CHECK(same_frames(out, ref.out));
    CHECK(model.vcs1_pictures == model.pictures && model.pictures > 0);
    bool on_vcs1 = true;
    for (const FakeIntelSklMedia::Batch& batch : engine.batches()) on_vcs1 = on_vcs1 && batch.base == kVcs1Base && framed(batch);
    CHECK(on_vcs1);
    CHECK((as_avc(b.get())->last_status().frame_crc >> 16) == 0xC0DEu);
    report(model, engine);
  }
  CHECK(device->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// MFX_ERROR_FLAG set: counted; the concealed picture is kept.
void test_error_flag() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_cavlc.h264", &ref));
  {
    AvcModel model(engine, board.arena(), ref);
    model.error_flags = 0x4;
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(same_frames(out, ref.out));
    IntelSklAvcDecoder* m = as_avc(d.get());
    CHECK(m->pictures_flagged() == model.pictures && m->last_status().error_flags == 0x4);
    CHECK(d->statistics().errors == model.pictures);
    report(model, engine);
  }
  instance->stop();
}

// A picture that does not end: the later pictures are refused without touching the session's memory until the GT reset ends it; the
// failed pictures come out grey in their place; then decoding goes on (an intra-only stream: nothing predicts from the grey ones).
void test_hang() {
  FakeIntelSklBoard board(kSkl, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_dxva_poc1.h264", &ref));   // IDR pictures at units 0 and 8
  CHECK(ref.units.size() == 12);
  {
    AvcModel model(engine, board.arena(), ref);
    model.check_lists = false;
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    IntelSklAvcDecoder* m = as_avc(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(m->pictures_decoded() == 1);
    board.hang(kVcs0Base);
    feed(*d, ref, 1, 2, &out);   // submitted, never ends: times out
    CHECK(m->pictures_failed() == 1 && m->session().pictures_run() == 2);
    const size_t runs = engine.batches().size();
    feed(*d, ref, 2, 3, &out);   // refused: the hung picture still owns the memory
    CHECK(m->pictures_failed() == 2 && m->session().pictures_run() == 2 && engine.batches().size() == runs);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    feed(*d, ref, 3, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(m->pictures_decoded() == ref.units.size() - 2 && m->pictures_failed() == 2);
    CHECK(out.frames.size() == ref.out.frames.size());
    // The two lost pictures grey; from the second IDR picture on the CPU decoder's pictures again.
    bool grey = out.frames.size() == ref.out.frames.size(), tail_same = grey;
    for (size_t i = 0; grey && i < out.frames.size(); ++i) {
      if (out.pts[i] != 40000 && out.pts[i] != 80000) continue;
      for (uint8_t v : out.frames[i]) grey = grey && v == 0x80;
    }
    CHECK(grey);
    for (size_t i = 0; tail_same && i < out.frames.size(); ++i)
      if (out.pts[i] >= 8 * 40000) tail_same = out.frames[i] == ref.out.frames[i] && out.pts[i] == ref.out.pts[i];
    CHECK(tail_same);
    CHECK(d->statistics().errors == 2);
    report(model, engine);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// 7.5: pictures refused while suspended (no batch, grey), decoding again after resume.
void test_suspend_resume() {
  FakeIntelSklBoard board(kSkl, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_dxva_poc1.h264", &ref));
  {
    AvcModel model(engine, board.arena(), ref);
    model.check_lists = false;
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    IntelSklAvcDecoder* m = as_avc(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    feed(*d, ref, 1, 2, &out);
    CHECK(m->pictures_failed() == 1 && engine.batches().size() == runs);
    CHECK(instance->resume());
    feed(*d, ref, 2, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(m->pictures_decoded() == ref.units.size() - 1 && m->path() == IntelSklAvcDecoder::Path::Engine);
    CHECK(out.frames.size() == ref.out.frames.size());
    bool tail_same = out.frames.size() == ref.out.frames.size();
    for (size_t i = 0; tail_same && i < out.frames.size(); ++i)
      if (out.pts[i] >= 8 * 40000 || out.pts[i] == 0) tail_same = out.frames[i] == ref.out.frames[i];
    CHECK(tail_same);
    report(model, engine);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// A sequence that starts while the device is suspended is the CPU decoder's, whole.
void test_start_while_suspended() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_bframes.h264", &ref));
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    CHECK(instance->suspend());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(instance->resume());
    feed(*d, ref, 1, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(as_avc(d.get())->path() == IntelSklAvcDecoder::Path::Cpu && engine.batches().empty());
    CHECK(same_frames(out, ref.out));
    // reset(): the next IDR picture chooses again, and the device is open now.
    d->reset();
    AvcModel model(engine, board.arena(), ref);
    Output again;
    decode_all(*d, ref, &again);
    CHECK(as_avc(d.get())->path() == IntelSklAvcDecoder::Path::Engine && !engine.batches().empty());
    CHECK(same_frames(again, ref.out));
    report(model, engine);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// The instance stopped under a live session: its memory goes back with the device; the session goes on with grey pictures and is
// destroyed later without touching the GT.
void test_stop_under_session() {
  FakeIntelSklBoard board(kSkl, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "tests/data/h264_bframes.h264", &ref));
  AvcModel model(engine, board.arena(), ref);
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 3, &out);
  CHECK(as_avc(d.get())->pictures_decoded() == 3);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  feed(*d, ref, 3, ref.units.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(as_avc(d.get())->pictures_failed() == ref.units.size() - 3);
  CHECK(out.frames.size() == ref.out.frames.size());
  d.reset();
  report(model, engine);
}

// Device memory failing at every allocation of the first pictures: those pictures fail (grey), nothing leaks, and a later IDR works.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 24; ++fail_at) {
    FakeIntelSklBoard board(kSkl, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    Reference ref;
    CHECK(make_reference(board.arena(), "tests/data/h264_intra.h264", &ref));
    const uint64_t live = board.arena().live_device_allocations();
    {
      AvcModel model(engine, board.arena(), ref);
      model.check_lists = false;
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
      CHECK(d);
      if (!d) return;
      IntelSklAvcDecoder* m = as_avc(d.get());
      Output out;
      board.arena().fail_after(fail_at, true);
      feed(*d, ref, 0, 2, &out);
      board.arena().clear_failures();
      feed(*d, ref, 2, ref.units.size(), &out);
      d->flush();
      drain(*d, &out);
      CHECK(m->pictures_decoded() + m->pictures_failed() == ref.units.size());
      CHECK(m->pictures_decoded() >= ref.units.size() - 2);
      CHECK(out.frames.size() == ref.out.frames.size());
      report(model, engine);
    }
    CHECK(board.arena().live_device_allocations() == live);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged streams: one bit flipped in every access unit past its first bytes and the last one cut in half. Every picture reaches the
// engine or fails, nothing is read or written out of bounds (the sanitizers), and no device memory is left behind.
void test_damaged(uint16_t device_id, const char* path, uint32_t seed) {
  FakeIntelSklBoard board(device_id, revision_of(device_id));
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  const std::vector<uint8_t> file = read_file(path);
  CHECK(!file.empty());
  if (file.empty()) return;
  ref.units = split_access_units(file);
  uint32_t x = seed;
  for (std::vector<uint8_t>& u : ref.units) {
    x = x * 1103515245u + 12345u;
    if (u.size() > 12) u[12 + (x >> 8) % (u.size() - 12)] ^= uint8_t(1u << ((x >> 4) & 7));
  }
  ref.units.back().resize(ref.units.back().size() / 2);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    // The engine "decodes" nothing here (no model): every batch is walked, the pictures stay as the engine found them.
    Output out;
    for (size_t k = 0; k < ref.units.size(); ++k) {
      VideoPacket p;
      p.data = ConstByteView(ref.units[k].data(), ref.units[k].size());
      p.pts_us = int64_t(k) * 40000;
      if (d->submit(p) == SubmitResult::Full) {
        drain(*d, &out);
        (void)d->submit(p);
      }
      drain(*d, &out);
    }
    d->flush();
    drain(*d, &out);
    IntelSklAvcDecoder* m = as_avc(d.get());
    CHECK(m->pictures_decoded() + m->pictures_failed() <= ref.units.size() + 64);
  }
  CHECK(engine.errors() == 0);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_device();
  const char* engine_streams[] = {"tests/data/h264_intra.h264",       "tests/data/h264_cavlc.h264",       "tests/data/h264_bframes.h264",
                                  "tests/data/h264_cqm.h264",         "tests/data/h264_noise.h264",       "tests/data/h264_pcm_cavlc.h264",
                                  "tests/data/h264_pcm_cabac.h264",   "tests/data/h264_ltr.h264",         "tests/data/h264_dxva_poc1.h264",
                                  "tests/data/h264_dxva_poc2.h264",   "tests/data/h264_dxva_pyramid.h264", "tests/data/h264_dxva_gaps.h264",
                                  "tests/data/h264_dxva_gaps_p.h264"};
  const uint16_t parts[] = {kSkl, kKbl, kCfl, kBxt, kGlk};
  for (size_t i = 0; i < sizeof engine_streams / sizeof engine_streams[0]; ++i) test_stream(parts[i % 5], engine_streams[i]);
  test_stream(kKbl, "tests/data/h264_bframes.h264", true);
  test_stream(kBxt, "tests/data/h264_cavlc.h264", true);
  // Interlaced and monochrome sequences on the engine: field pairs (CAVLC, MMCO on fields), MBAFF frames (CAVLC, CABAC, constrained
  // intra), picture-adaptive frame/field coding, both together, monochrome (CAVLC, CABAC).
  const char* interlaced_streams[] = {"tests/data/h264_fields_cavlc.h264", "tests/data/h264_fields_mmco.h264",  "tests/data/h264_mbaff_cavlc.h264",
                                      "tests/data/h264_mbaff_cabac.h264",  "tests/data/h264_mbaff_ci.h264",     "tests/data/h264_picaff_cabac.h264",
                                      "tests/data/h264_paff_mbaff_cabac.h264", "tests/data/h264_mono_cavlc.h264", "tests/data/h264_mono_cabac.h264"};
  StreamCounts seen[sizeof interlaced_streams / sizeof interlaced_streams[0]];
  for (size_t i = 0; i < sizeof interlaced_streams / sizeof interlaced_streams[0]; ++i) seen[i] = test_stream(parts[(i + 2) % 5], interlaced_streams[i]);
  // What each stream is made of reached the engine as such: field pictures (with second fields predicting from their first field), MBAFF
  // frames, both in one stream, monochrome pictures.
  CHECK(seen[0].fields == seen[0].pictures && seen[0].pictures > 0 && seen[0].own_frame > 0 && seen[0].mbaff == 0);
  CHECK(seen[1].fields > 0 && seen[1].own_frame > 0);
  CHECK(seen[2].mbaff == seen[2].pictures && seen[2].pictures > 0 && seen[2].fields == 0);
  CHECK(seen[3].mbaff == seen[3].pictures && seen[4].mbaff == seen[4].pictures && seen[4].pictures > 0);
  CHECK(seen[5].fields > 0 && seen[5].fields < seen[5].pictures);
  CHECK(seen[6].fields > 0 && seen[6].mbaff > 0);
  CHECK(seen[7].mono == seen[7].pictures && seen[7].pictures > 0 && seen[8].mono == seen[8].pictures && seen[8].pictures > 0);
  test_stream(kSklGt3, "tests/data/h264_picaff_cabac.h264");
  test_stream(kKbl, "tests/data/h264_mbaff_cabac.h264", true);
  test_builder();
  {
    FakeIntelSklBoard board(kKbl, 0x2);
    const std::vector<uint8_t> wide = wide_stream(board.arena());
    CHECK(!wide.empty());
    test_cpu_stream(wide);
    test_switch(read_file("tests/data/h264_bframes.h264"), wide, IntelSklAvcDecoder::Path::Engine, IntelSklAvcDecoder::Path::Cpu);
    test_switch(wide, read_file("tests/data/h264_cavlc.h264"), IntelSklAvcDecoder::Path::Cpu, IntelSklAvcDecoder::Path::Engine);
    test_switch(read_file("tests/data/h264_cavlc.h264"), read_file("tests/data/h264_fields_cavlc.h264"), IntelSklAvcDecoder::Path::Engine,
                IntelSklAvcDecoder::Path::Engine);
  }
  test_two_vdboxes();
  test_error_flag();
  test_hang();
  test_suspend_resume();
  test_start_while_suspended();
  test_stop_under_session();
  test_allocation_failures();
  for (uint32_t seed = 1; seed <= 4; ++seed) {
    test_damaged(kSkl, "tests/data/h264_bframes.h264", seed);
    test_damaged(kKbl, "tests/data/h264_cavlc.h264", seed * 7);
    test_damaged(kCfl, "tests/data/h264_pcm_cabac.h264", seed * 13);
    test_damaged(kGlk, "tests/data/h264_fields_cavlc.h264", seed * 17);
    test_damaged(kBxt, "tests/data/h264_paff_mbaff_cabac.h264", seed * 19);
    test_damaged(kKbl, "tests/data/h264_mono_cabac.h264", seed * 23);
  }
  if (g_failed == 0) printf("IntelSklAvcTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
