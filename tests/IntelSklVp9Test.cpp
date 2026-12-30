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

// VP9 decoding on the HCP pipeline of a Gen9 GT (IntelSklVp9Decoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion 1,
// 2.4 and 5, the HCP commands of the Commands companion) on the board model of tests/FakeIntelSklBoard.hpp with the video command
// streamer of tests/FakeIntelSklMedia.hpp. A media model plays the HCP unit, written from the companions. A separate CPU decoder decodes
// the same stream first, and tells (through its frame observer) every frame it decodes, hidden ones included, with its header fields
// and its picture in 16-bit samples. For every job the model checks:
//  - the command order of 2.4 (pipe mode, four surface states, buffer addresses, indirect object, eight segment states or one, the
//    picture state, one bitstream object), the lengths for the part, VCS0, VP9 decode in the pipe mode;
//  - the surface states: ids 0, 2, 3, 4, NV12 or P010, pitch and chroma offset of a surface of the frame's size (rounded up to 8), each
//    reference's of its own frame's size, a missing one (key and intra-only frames) repeating the destination;
//  - every buffer mapped and as large as the table of 2.4 (computed here), and distinct; the references the surfaces the engine decoded
//    the frames in the slots the header names into (the model keeps the eight slots from the refresh flags); the previous frame's motion
//    vectors the buffer the job before wrote;
//  - the picture state against the frame: size, type, flags, the "use previous frame MVs" rule of 2.4 from the frames before, the scale
//    factors and sizes of the references, the header lengths; the segment states against the frame's quantizers and filter levels;
//  - the bitstream object: the whole frame in the buffer, the object from the end of the uncompressed header to the end of the frame;
//  - the probability buffer: the engine model leaves a mark (the job number) in its padding bytes 12-15 as "adapted" probabilities; the
//    buffer a job starts from must carry the mark of the last frame that refreshed the context it uses, or none after a reset (2.4
//    rules 1 and 2, with frame_context_idx 0 for key, intra-only and error-resilient frames), the key frame defaults in bytes 1667-2009
//    on key and intra-only frames and the inter defaults otherwise (rule 4), and the frame's segment probabilities (rule 3);
//  - the segment ID buffer: the model marks it after each job; it must be cleared on key, intra-only and error-resilient frames and on
//    a size change, and kept otherwise.
// Then it "decodes" by writing the CPU decoder's picture of that frame into the output surface. The session must hand back exactly the
// CPU decoder's pictures. This does not show that the real engine decodes anything.
//
// Also: the helpers, the device (VP9 announced where the part has it, VCS0 only on GT3), streams the part cannot decode left to the
// CPU, a hung frame and the GT reset, suspend and resume, a stop under a live session, allocation failures, and damaged streams.
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVp9.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Vp9.hpp"
#include "Hardware/VideoCodec/Software/Vp9Core.hpp"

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

constexpr uint32_t kVcs0Base = 0x12000;
constexpr uint16_t kSkl = 0x1912, kKbl = 0x5912, kKblGt3 = 0x5926, kCfl = 0x3E92, kBxt = 0x5A84, kGlk = 0x3184;

uint8_t revision_of(uint16_t id) { return id == kKbl || id == kKblGt3 ? 0x2 : id == kBxt ? 0xB : id == kSkl ? 0x7 : 0x0; }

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

// The frames of an IVF file: a 32-byte file header (its own length at bytes 6-7), then each frame behind a 12-byte header (size, time).
std::vector<std::vector<uint8_t>> ivf_packets(const std::vector<uint8_t>& file) {
  std::vector<std::vector<uint8_t>> packets;
  if (file.size() < 32 || memcmp(file.data(), "DKIF", 4) != 0) return packets;
  size_t at = file[6] | size_t{file[7]} << 8;
  while (at + 12 <= file.size()) {
    const size_t size = file[at] | size_t{file[at + 1]} << 8 | size_t{file[at + 2]} << 16 | size_t{file[at + 3]} << 24;
    at += 12;
    if (size > file.size() - at) break;
    packets.emplace_back(file.begin() + at, file.begin() + at + size);
    at += size;
  }
  return packets;
}

// One frame the CPU decoder decoded: its header fields (as the offload gets them) and its picture.
struct Observed {
  std::vector<uint8_t> data;
  bool key = false, intra_only = false, shown = false, error_resilient = false, frame_parallel = false, refresh_context = false, hp_mv = false;
  int reset_context = 0, context_idx = 0, refresh_flags = 0, interp_filter = 0, filter_level = 0, sharpness = 0;
  int log2_cols = 0, log2_rows = 0, bit_depth = 8;
  uint32_t width = 0, height = 0, header = 0, compressed = 0;
  bool lossless = false;
  int ref_slot[3] = {0, 0, 0}, sign_bias[3] = {0, 0, 0};
  vp9::Segmentation seg;
  int16_t dequant[8][4] = {};
  uint8_t lf[8][4][2] = {};
  std::vector<uint16_t> plane[3];
  int plane_width[3] = {0, 0, 0}, plane_height[3] = {0, 0, 0};
};

struct Recorder final : vp9::IFrameObserver {
  std::vector<Observed> frames;
  void frame_decoded(const vp9::OffloadFrame& o) override {
    Observed f;
    f.data.assign(o.data.data(), o.data.data() + o.data.size());
    f.key = o.info.key_frame;
    f.intra_only = o.info.intra_only;
    f.shown = o.info.show_frame;
    f.error_resilient = o.error_resilient;
    f.frame_parallel = o.frame_parallel;
    f.refresh_context = o.refresh_frame_context;
    f.hp_mv = o.hp_mv;
    f.reset_context = o.reset_frame_context;
    f.context_idx = o.frame_context_idx;
    f.refresh_flags = o.refresh_frame_flags;
    f.interp_filter = o.interp_filter;
    f.filter_level = o.filter_level;
    f.sharpness = o.sharpness_level;
    f.log2_cols = o.log2_tile_cols;
    f.log2_rows = o.log2_tile_rows;
    f.bit_depth = o.info.bit_depth;
    f.width = uint32_t(o.info.width);
    f.height = uint32_t(o.info.height);
    f.header = o.uncompressed_header_bytes;
    f.compressed = o.compressed_header_bytes;
    f.lossless = o.base_qindex == 0 && o.y_dc_delta_q == 0 && o.uv_dc_delta_q == 0 && o.uv_ac_delta_q == 0;
    for (int i = 0; i < 3; ++i) {
      f.ref_slot[i] = o.ref_slot[i];
      f.sign_bias[i] = o.sign_bias[i];
    }
    f.seg = o.seg;
    memcpy(f.dequant, o.dequant, sizeof f.dequant);
    for (int s = 0; s < 8; ++s)
      for (int r = 0; r < 4; ++r)
        for (int m = 0; m < 2; ++m) f.lf[s][r][m] = o.lf_adj_level[s][r][m];
    for (int p = 0; p < 3; ++p) {
      f.plane_width[p] = o.plane_width[p];
      f.plane_height[p] = o.plane_height[p];
      for (int y = 0; y < o.plane_height[p]; ++y)
        for (int x = 0; x < o.plane_width[p]; ++x) f.plane[p].push_back(o.plane[p][uint64_t(y) * o.stride[p] + uint64_t(x)]);
    }
    frames.push_back(std::move(f));
  }
};

std::vector<uint8_t> frame_bytes(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t row = f.format.plane_stride(p);
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row);
  }
  return bytes;
}

// A stream, the CPU decoder's pictures of it (by packet) and the frames it decoded.
struct Reference {
  std::vector<std::vector<uint8_t>> packets;
  std::vector<std::vector<uint8_t>> pictures;
  std::vector<int64_t> pts;
  std::vector<Observed> frames;
  uint32_t width = 0, height = 0;
};

bool make_reference_from(allocators::IAllocator& a, Reference* ref) {
  if (ref->packets.empty()) return false;
  Vp9Decoder dec(a);
  Recorder rec;
  dec.set_frame_observer(&rec);
  VideoFrame f;
  for (size_t k = 0; k < ref->packets.size(); ++k) {
    dec.decode(ConstByteView(ref->packets[k].data(), ref->packets[k].size()), int64_t(k));
    while (dec.receive(&f)) {
      ref->pictures.push_back(frame_bytes(f));
      ref->pts.push_back(f.pts_us);
      if (ref->width == 0) {
        ref->width = f.format.width;
        ref->height = f.format.height;
      }
    }
  }
  ref->frames = std::move(rec.frames);
  return !ref->pictures.empty();
}

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s.ivf", name);
  ref->packets = ivf_packets(read_file(path));
  return make_reference_from(a, ref);
}

struct Output {
  std::vector<std::vector<uint8_t>> frames;
  std::vector<int64_t> pts;
};

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) {
    out->frames.push_back(frame_bytes(f));
    out->pts.push_back(f.pts_us);
  }
}

void feed(IVideoDecoder& d, const Reference& ref, size_t first, size_t last, Output* out, bool must_accept = true) {
  for (size_t k = first; k < last && k < ref.packets.size(); ++k) {
    VideoPacket p;
    p.data = ConstByteView(ref.packets[k].data(), ref.packets[k].size());
    p.pts_us = int64_t(k);
    SubmitResult r = d.submit(p);
    if (r == SubmitResult::Full) {
      drain(d, out);
      r = d.submit(p);
    }
    if (must_accept) CHECK(r == SubmitResult::Accepted);
    drain(d, out);
  }
}

void decode_all(IVideoDecoder& d, const Reference& ref, Output* out, bool must_accept = true) {
  feed(d, ref, 0, ref.packets.size(), out, must_accept);
  d.flush();
  drain(d, out);
}

bool same_frames(const Output& out, const Reference& ref) {
  if (out.frames.size() != ref.pictures.size()) return false;
  for (size_t i = 0; i < out.frames.size(); ++i)
    if (out.frames[i] != ref.pictures[i] || out.pts[i] != ref.pts[i]) return false;
  return true;
}

// The table of 2.4, computed here (64-byte lines).
struct Sizes {
  uint64_t scratch[8];
  uint64_t probability, segment, mv;
};
Sizes sizes_of(uint64_t w, uint64_t h, bool deep) {
  const uint64_t wsb = (w + 63) / 64, hsb = (h + 63) / 64, d = deep ? 2 : 1;
  Sizes s;
  s.scratch[0] = wsb * 18 * d * 64;
  s.scratch[1] = s.scratch[0];
  s.scratch[2] = hsb * 17 * d * 64;
  s.scratch[3] = wsb * 5 * 64;
  s.scratch[4] = wsb * 5 * 64;
  s.scratch[5] = hsb * 5 * 64;
  s.scratch[6] = wsb * 64;
  s.scratch[7] = wsb * 64;
  s.probability = 2048;
  s.segment = wsb * hsb * 64;
  s.mv = wsb * hsb * 9 * 64;
  return s;
}

struct Lengths {
  uint32_t mode, buf;
};
Lengths lengths_for(uint16_t device) {
  if (device == kKbl || device == kKblGt3 || device == kCfl) return {6, 104};
  if (device == kGlk) return {6, 95};
  return {4, 95};
}

uint32_t a8(uint32_t v) { return (v + 7) & ~7u; }

// libvpx's defaults the probability buffer must start from (rule 4): the first partition context and the first UV mode context.
constexpr uint8_t kKfPartition[3] = {158, 97, 94}, kInterPartition[3] = {199, 122, 141};
constexpr uint8_t kKfUv[9] = {144, 11, 54, 157, 195, 130, 46, 58, 108}, kInterUv[9] = {120, 7, 76, 176, 208, 126, 28, 54, 103};
constexpr uint8_t kTx8[2] = {100, 66};

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelSklMedia& engine, const Reference& ref, uint16_t device) : engine_(engine), ref_(ref), lengths_(lengths_for(device)) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
    for (int& s : slot_frame_) s = -1;
  }
  ~MediaModel() { engine_.media = nullptr; }

  uint32_t jobs = 0, inter = 0, scaled = 0, segmented = 0, tiled = 0, deep = 0, hidden = 0, previous_mvs = 0, grey_refs = 0, lossless = 0;
  uint32_t context_marks = 0;   // jobs that found another job's mark in the probabilities
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Surface {
    uint32_t id = 0, pitch = 0, cb_rows = 0, format = 0;
  };
  struct Job {
    std::vector<uint32_t> order;
    uint32_t mode = 0;
    std::vector<Surface> surfaces;
    uint64_t current = 0, scratch[8] = {}, mv = 0, refs[3] = {}, colloc = 0, probability = 0, segment = 0, bitstream = 0, upper = 0;
    uint32_t pic[12] = {};
    std::vector<std::vector<uint32_t>> segments;
    uint32_t bsd_size = 0, bsd_offset = 0;
  };

  void problem(const std::string& text) {
    if (problems_.size() < 20) problems_.push_back("job " + std::to_string(jobs) + ": " + text);
  }
  static uint64_t addr(const uint32_t* d, uint32_t at) { return d[at] | (uint64_t{d[at + 1]} << 32); }
  bool mapped(uint64_t a, uint64_t bytes) { return a != 0 && engine_.gtt(a, bytes) != nullptr; }
  void length(uint32_t n, uint32_t want, const char* what) {
    if (n != want) problem(std::string(what) + " of " + std::to_string(n) + " dwords, the part's is " + std::to_string(want));
  }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    if (base != kVcs0Base) problem("HCP command on a VDBox other than VCS0");
    Job& j = job_;
    const uint32_t op = d[0] & 0xFFFF0000u;
    if (op == 0x73800000u) j = Job{};
    j.order.push_back(op);
    switch (op) {
      case 0x73800000u: length(n, lengths_.mode, "HCP_PIPE_MODE_SELECT"); j.mode = d[1]; break;
      case 0x73810000u: {
        length(n, 3, "HCP_SURFACE_STATE");
        Surface s;
        s.id = d[1] >> 28;
        s.pitch = (d[1] & 0x1FFFF) + 1;
        s.cb_rows = d[2] & 0x7FFF;
        s.format = d[2] >> 28;
        j.surfaces.push_back(s);
        break;
      }
      case 0x73820000u:
        length(n, lengths_.buf, "HCP_PIPE_BUF_ADDR_STATE");
        if (n < 95) return;
        j.current = addr(d, 1);
        for (uint32_t i = 0; i < 6; ++i) j.scratch[i] = addr(d, 4 + 3 * i);
        for (uint32_t i = 22; i < 31; ++i)
          if (d[i] != 0 && (i - 22) % 3 != 2) problem("an SAO buffer for VP9");
        j.mv = addr(d, 31);
        for (uint32_t i = 0; i < 3; ++i) j.refs[i] = addr(d, 37 + 2 * i);
        for (uint32_t i = 3; i < 8; ++i)
          if (addr(d, 37 + 2 * i) != 0) problem("a fourth reference");
        j.colloc = addr(d, 66);
        j.probability = addr(d, 83);
        j.segment = addr(d, 86);
        j.scratch[6] = addr(d, 89);
        j.scratch[7] = addr(d, 92);
        if (d[3] != 2 || d[33] != 2 || d[53] != 2 || d[82] != 2 || d[85] != 2 || d[88] != 2) problem("MOCS of the buffers");
        break;
      case 0x73830000u: length(n, 14, "HCP_IND_OBJ_BASE_ADDR_STATE"); j.bitstream = addr(d, 1); j.upper = addr(d, 4); break;
      case 0x73b20000u: length(n, 7, "HCP_VP9_SEGMENT_STATE"); j.segments.emplace_back(d, d + n); break;
      case 0x73b00000u: length(n, 12, "HCP_VP9_PIC_STATE"); for (uint32_t i = 0; i < 12 && i < n; ++i) j.pic[i] = d[i]; break;
      case 0x73a00000u:
        length(n, 3, "HCP_BSD_OBJECT");
        j.bsd_size = d[1];
        j.bsd_offset = d[2] & 0x1FFFFFFF;
        end();
        break;
      default: problem("unexpected media command " + std::to_string(d[0]));
    }
  }

  static intel_mfx::Nv12TiledLayout layout_of(uint32_t w, uint32_t h, bool deep) {
    intel_mfx::Nv12TiledLayout l;
    intel_mfx::nv12_tiled_layout(deep ? a8(w) * 2 : a8(w), a8(h), &l);
    return l;
  }

  void paint(const Job& j, const Observed& f, const intel_mfx::Nv12TiledLayout& l) {
    uint8_t* out = engine_.gtt(j.current, l.size);
    if (!out) return;
    const bool d = f.bit_depth > 8;
    const uint32_t bytes = d ? 2 : 1;
    auto put = [&](uint64_t at, uint16_t v) {
      if (d) {
        const uint16_t w = uint16_t(v << 6);
        out[at] = uint8_t(w);
        out[at + 1] = uint8_t(w >> 8);
      } else {
        out[at] = uint8_t(v);
      }
    };
    for (int r = 0; r < f.plane_height[0]; ++r)
      for (int x = 0; x < f.plane_width[0]; ++x) put(intel_mfx::y_tile_offset(l.pitch, uint32_t(x) * bytes, uint32_t(r)), f.plane[0][size_t(r) * f.plane_width[0] + x]);
    for (int r = 0; r < f.plane_height[1]; ++r)
      for (int x = 0; x < f.plane_width[1]; ++x) {
        put(intel_mfx::y_tile_offset(l.pitch, uint32_t(x) * 2 * bytes, l.chroma_offset_rows + uint32_t(r)), f.plane[1][size_t(r) * f.plane_width[1] + x]);
        put(intel_mfx::y_tile_offset(l.pitch, uint32_t(x) * 2 * bytes + bytes, l.chroma_offset_rows + uint32_t(r)), f.plane[2][size_t(r) * f.plane_width[2] + x]);
      }
  }

  void check_surface(const Surface& s, uint32_t id, const intel_mfx::Nv12TiledLayout& l, bool d, const char* what) {
    if (s.id != id || s.pitch != l.pitch || s.cb_rows != l.chroma_offset_rows || s.format != (d ? 13u : 4u))
      problem(std::string("surface state of the ") + what);
  }

  void end() {
    const Job j = job_;
    job_ = Job{};
    ++jobs;
    // 2.4: the fixed order.
    std::vector<uint32_t> want = {0x73800000u, 0x73810000u, 0x73810000u, 0x73810000u, 0x73810000u, 0x73820000u, 0x73830000u};
    const size_t segments = j.segments.size();
    for (size_t i = 0; i < segments; ++i) want.push_back(0x73b20000u);
    want.push_back(0x73b00000u);
    want.push_back(0x73a00000u);
    if (j.order != want) problem("command order");
    if ((j.mode & 1) != 0 || ((j.mode >> 5) & 7) != 1) problem("pipe mode (VP9 decode)");
    // Which frame: the next one whose bytes the bitstream buffer holds.
    size_t k = cursor_;
    for (; k < ref_.frames.size(); ++k) {
      const std::vector<uint8_t>& data = ref_.frames[k].data;
      const uint8_t* bytes = engine_.gtt(j.bitstream, data.size());
      if (bytes && memcmp(bytes, data.data(), data.size()) == 0) break;
    }
    if (k == ref_.frames.size()) {
      problem("a job that is no frame of the stream");
      return;
    }
    // A frame skipped (it failed before reaching the engine): what the model knows of the frames before no longer holds.
    if (k != cursor_) have_last_ = false;
    cursor_ = k + 1;
    const Observed& f = ref_.frames[k];
    const bool intra = f.key || f.intra_only, d = f.bit_depth > 8;
    deep += d;
    hidden += !f.shown;
    inter += !intra;
    tiled += f.log2_cols > 0 || f.log2_rows > 0;
    segmented += f.seg.enabled;
    lossless += f.lossless;
    // The bitstream object: everything behind the uncompressed header.
    if (j.bsd_offset != f.header || j.bsd_size != f.data.size() - f.header) problem("bitstream object");
    if (j.bitstream + f.data.size() > j.upper) problem("frame past the upper bound");
    // The destination and the references.
    const intel_mfx::Nv12TiledLayout l = layout_of(f.width, f.height, d);
    if (j.surfaces.size() != 4) return;
    check_surface(j.surfaces[0], 0, l, d, "destination");
    const Sizes sz = sizes_of(f.width, f.height, d);
    if (!mapped(j.current, l.size)) problem("destination unmapped or too small");
    for (uint32_t i = 0; i < 8; ++i)
      if (!mapped(j.scratch[i], sz.scratch[i])) problem("scratch buffer " + std::to_string(i) + " unmapped or too small");
    if (!mapped(j.probability, sz.probability) || !mapped(j.segment, sz.segment) || !mapped(j.mv, sz.mv) || !mapped(j.colloc, sz.mv))
      problem("probability, segment or motion vector buffer");
    std::set<uint64_t> distinct(j.scratch, j.scratch + 8);
    for (uint64_t a : {j.current, j.mv, j.colloc, j.probability, j.segment}) distinct.insert(a);
    if (distinct.size() != 13) problem("buffers shared");
    if (have_last_ && j.colloc != last_mv_) problem("previous motion vectors not the last job's");
    // The picture state.
    const uint32_t* p = j.pic;
    if ((p[1] & 0x3FFF) != a8(f.width) - 1 || ((p[1] >> 16) & 0x3FFF) != a8(f.height) - 1) problem("frame size");
    const uint32_t d2 = p[2];
    const bool use_prev = !intra && !f.error_resilient && have_last_ && last_w_ == f.width && last_h_ == f.height && last_shown_ && !last_intra_;
    previous_mvs += use_prev;
    const bool adapt = !f.error_resilient && !f.frame_parallel;
    const bool in = intra || f.error_resilient || (f.seg.enabled && (!f.seg.update_map || f.seg.temporal_update));
    const uint32_t expect2 = uint32_t(!f.key) | uint32_t(adapt) << 1 | uint32_t(f.intra_only) << 2 | uint32_t(f.hp_mv) << 3 | uint32_t(f.interp_filter) << 4 |
                             uint32_t(f.sign_bias[0] != 0) << 7 | uint32_t(f.sign_bias[1] != 0) << 8 | uint32_t(f.sign_bias[2] != 0) << 9 | uint32_t(use_prev) << 10 |
                             uint32_t(have_last_ && !last_key_) << 13 | uint32_t(f.refresh_context) << 14 | uint32_t(f.error_resilient) << 15 |
                             uint32_t(f.frame_parallel) << 16 | uint32_t(f.filter_level) << 17 | uint32_t(f.sharpness) << 23 | uint32_t(f.seg.enabled) << 26 |
                             uint32_t(f.seg.enabled && f.seg.update_map) << 27 | uint32_t(!intra && f.seg.temporal_update) << 28 | uint32_t(f.lossless) << 29 |
                             uint32_t(f.seg.enabled && f.seg.update_map) << 30 | uint32_t(in) << 31;
    if (d2 != expect2) problem("picture state dword 2 " + std::to_string(d2) + ", the frame's " + std::to_string(expect2));
    if (p[3] != (uint32_t(f.log2_cols) | uint32_t(f.log2_rows) << 8 | (d ? 2u << 24 | 2u << 28 : 0u))) problem("picture state dword 3");
    if (p[10] != (f.header | f.compressed << 16)) problem("header lengths");
    if (!(p[11] & 2)) problem("motion compensation scaling off");
    // The references (inter frames): the surfaces holding the frames in the slots named, each with its own surface state and scale.
    for (uint32_t i = 0; i < 3; ++i) {
      const Surface& s = j.surfaces[1 + i];
      if (intra) {
        check_surface(s, 2 + i, l, d, "missing reference");
        if (j.refs[i] != j.current || p[4 + i] != 0 || p[7 + i] != 0) problem("a key or intra-only frame's references");
        continue;
      }
      const int held = slot_frame_[f.ref_slot[i]];
      if (held < 0 || !painted_.count(j.refs[i]) || painted_[j.refs[i]] != held) {
        ++grey_refs;   // a slot whose frame the engine does not hold: any surface of the right shape
        if (!mapped(j.refs[i], l.size)) problem("grey reference unmapped");
        continue;
      }
      const Observed& r = ref_.frames[size_t(held)];
      if (r.width > 2 * f.width || r.height > 2 * f.height || f.width > 16 * r.width || f.height > 16 * r.height) {
        check_surface(s, 2 + i, l, d, "unusable reference");
        continue;
      }
      check_surface(s, 2 + i, layout_of(r.width, r.height, d), d, "reference");
      const uint32_t sx = (r.width << 14) / f.width, sy = (r.height << 14) / f.height;
      scaled += sx != (1u << 14) || sy != (1u << 14);
      if (p[4 + i] != (sx << 16 | sy) || p[7 + i] != ((r.height - 1) << 16 | (r.width - 1))) problem("scale factors or reference size");
    }
    // The segment states.
    if (segments != (f.seg.enabled ? 8u : 1u)) problem("segment state count");
    for (size_t s = 0; s < segments; ++s) {
      const std::vector<uint32_t>& g = j.segments[s];
      if (g.size() < 7) continue;
      const bool refe = f.seg.enabled && (f.seg.feature_mask[s] >> 2 & 1), skip = f.seg.enabled && (f.seg.feature_mask[s] >> 3 & 1);
      const uint32_t refv = refe && !intra ? uint32_t(f.seg.feature_data[s][2]) & 3 : 0;
      if (g[1] != s || g[2] != (uint32_t(skip) | refv << 1 | uint32_t(refe) << 3)) problem("segment features");
      const uint32_t l3 = uint32_t(f.lf[s][0][0]) | uint32_t(f.lf[s][0][1]) << 8 | uint32_t(f.lf[s][1][0]) << 16 | uint32_t(f.lf[s][1][1]) << 24;
      const uint32_t l4 = uint32_t(f.lf[s][2][0]) | uint32_t(f.lf[s][2][1]) << 8 | uint32_t(f.lf[s][3][0]) << 16 | uint32_t(f.lf[s][3][1]) << 24;
      if (g[3] != l3 || g[4] != l4) problem("segment filter levels");
      if (g[5] != (uint32_t(uint16_t(f.dequant[s][0])) | uint32_t(uint16_t(f.dequant[s][1])) << 16) ||
          g[6] != (uint32_t(uint16_t(f.dequant[s][2])) | uint32_t(uint16_t(f.dequant[s][3])) << 16))
        problem("segment quantizers");
    }
    // The probabilities (rules 1 to 4), with the model's marks standing in for the engine's adaptation.
    uint8_t* prob = engine_.gtt(j.probability, 2048);
    if (prob) {
      if (have_last_ && last_refresh_) mark_[last_idx_] = last_mark_;
      if (intra || f.error_resilient) {
        if (f.key || f.error_resilient || f.reset_context == 3)
          for (uint32_t& m : mark_) m = 0;
        else if (f.reset_context == 2 && f.intra_only)
          mark_[f.context_idx & 3] = 0;
      }
      const uint32_t idx = intra || f.error_resilient ? 0u : uint32_t(f.context_idx & 3);
      uint32_t found;
      memcpy(&found, prob + 12, 4);
      if (have_last_ && found != mark_[idx]) problem("probabilities from the wrong context: mark " + std::to_string(found) + ", want " + std::to_string(mark_[idx]));
      context_marks += found != 0;
      if (memcmp(prob, kTx8, 2) != 0) problem("transform size probabilities");
      if (memcmp(prob + 1756, intra ? kKfPartition : kInterPartition, 3) != 0 || memcmp(prob + 1920, intra ? kKfUv : kInterUv, 9) != 0)
        problem("key frame or inter defaults");
      if (f.seg.enabled && f.seg.update_map && (memcmp(prob + 2010, f.seg.tree_probs, 7) != 0 || memcmp(prob + 2017, f.seg.pred_probs, 3) != 0))
        problem("segment probabilities");
      last_mark_ = jobs;
      memcpy(prob + 12, &last_mark_, 4);
      last_idx_ = idx;
      last_refresh_ = f.refresh_context;
    }
    // The segment IDs: cleared where 2.4 says, kept otherwise; marked again for the next job.
    uint8_t* seg = engine_.gtt(j.segment, 1);
    if (seg) {
      const bool clear = intra || f.error_resilient || !have_last_ || last_w_ != f.width || last_h_ != f.height;
      if (clear ? *seg != 0 : (have_last_ && *seg != 0xA5)) problem(clear ? "segment IDs not cleared" : "segment IDs lost");
      *seg = 0xA5;
    }
    // "Decode".
    paint(j, f, l);
    painted_[j.current] = int(k);
    for (int i = 0; i < 8; ++i)
      if (f.refresh_flags & (1 << i)) slot_frame_[i] = int(k);
    have_last_ = true;
    last_mv_ = j.mv;
    last_w_ = f.width;
    last_h_ = f.height;
    last_shown_ = f.shown;
    last_intra_ = intra;
    last_key_ = f.key;
    // Media 5: what the status stores read.
    engine_.registers[0x1E900] = 0xC0DE0000u | uint32_t(k);
    engine_.registers[0x1E904] = 0;
  }

  FakeIntelSklMedia& engine_;
  const Reference& ref_;
  Lengths lengths_;
  Job job_;
  size_t cursor_ = 0;
  int slot_frame_[8];
  std::map<uint64_t, int> painted_;
  bool have_last_ = false, last_shown_ = false, last_intra_ = false, last_key_ = false, last_refresh_ = false;
  uint64_t last_mv_ = 0;
  uint32_t last_w_ = 0, last_h_ = 0, last_idx_ = 0, last_mark_ = 0;
  uint32_t mark_[4] = {0, 0, 0, 0};
  std::vector<std::string> problems_;
};

void report(const MediaModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  media model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

DecoderConfig vp9_config(const Reference& ref) {
  DecoderConfig c;
  c.codec = VideoCodec::Vp9;
  c.output = PixelFormat::I420;
  c.width = ref.width;
  c.height = ref.height;
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklVp9Decoder* as_vp9(IVideoDecoder* d) { return static_cast<IntelSklVp9Decoder*>(d); }

// ---------------------------------------------------------------- tests

void test_helpers() {
  IntelSklIdentity id;
  CHECK(identify(kSkl, 7, &id));
  CHECK(!vp9_support(id).profile0 && !vp9_support(id).profile2);
  CHECK(identify(kBxt, 0xB, &id));
  CHECK(vp9_support(id).profile0 && !vp9_support(id).profile2);
  for (uint16_t dev : {kKbl, kCfl, kGlk}) {
    CHECK(identify(dev, revision_of(dev), &id));
    CHECK(vp9_support(id).profile0 && vp9_support(id).profile2);
  }
  // 2.4's table: 1920 x 1080 is 30 x 17 superblocks.
  SklVp9BufferBytes b = vp9_scratch_bytes(1920, 1080, false);
  CHECK(b.deblocking_line == 30 * 18 * 64 && b.deblocking_tile_line == b.deblocking_line && b.deblocking_tile_column == 17 * 17 * 64);
  CHECK(b.metadata_line == 30 * 5 * 64 && b.metadata_tile_line == 30 * 5 * 64 && b.metadata_tile_column == 17 * 5 * 64);
  CHECK(b.hvd_line == 30 * 64 && b.hvd_tile == 30 * 64 && b.probability == 2048 && b.segment_id == 30 * 17 * 64 && b.motion_vector == 30 * 17 * 9 * 64);
  SklVp9BufferBytes deep = vp9_scratch_bytes(1920, 1080, true);
  CHECK(deep.deblocking_line == 2 * b.deblocking_line && deep.deblocking_tile_column == 2 * b.deblocking_tile_column && deep.metadata_line == b.metadata_line &&
        deep.motion_vector == b.motion_vector);
  for (uint32_t w : {1u, 63u, 64u, 65u, 4096u})
    for (uint32_t h : {1u, 64u, 100u}) {
      const Sizes s = sizes_of(w, h, false);
      const SklVp9BufferBytes x = vp9_scratch_bytes(w, h, false);
      CHECK(x.deblocking_line == s.scratch[0] && x.deblocking_tile_column == s.scratch[2] && x.metadata_tile_column == s.scratch[5] && x.hvd_tile == s.scratch[7] &&
            x.segment_id == s.segment && x.motion_vector == s.mv);
    }
  // Scale factors: 2.14 fixed point, within twice larger and sixteen times smaller.
  uint32_t f = 0;
  CHECK(vp9_scale_factor(640, 640, &f) && f == 1u << 14);
  CHECK(vp9_scale_factor(320, 640, &f) && f == 1u << 13);
  CHECK(vp9_scale_factor(1280, 640, &f) && f == 1u << 15);
  CHECK(vp9_scale_factor(40, 640, &f) && f == (40u << 14) / 640);
  CHECK(!vp9_scale_factor(1281, 640, &f) && !vp9_scale_factor(39, 640, &f) && !vp9_scale_factor(0, 640, &f) && !vp9_scale_factor(64, 0, &f));
  // The flags of 2.4.
  vp9::OffloadFrame fr;
  fr.info.width = 64;
  fr.info.height = 48;
  SklVp9LastFrame last;
  SklVp9FrameFlags fl = vp9_frame_flags(fr, last);
  CHECK(!fl.use_previous_mvs && fl.clear_segment_ids && fl.last_was_key && fl.adapt_probabilities && fl.lossless);
  last.valid = true;
  last.shown = true;
  last.width = 64;
  last.height = 48;
  fr.base_qindex = 40;
  fl = vp9_frame_flags(fr, last);
  CHECK(fl.use_previous_mvs && !fl.clear_segment_ids && !fl.last_was_key && !fl.lossless && !fl.segment_ids_in && !fl.segment_ids_out);
  last.shown = false;
  CHECK(!vp9_frame_flags(fr, last).use_previous_mvs);
  last.shown = true;
  last.key = true;
  CHECK(!vp9_frame_flags(fr, last).use_previous_mvs && vp9_frame_flags(fr, last).last_was_key);
  last.key = false;
  last.intra_only = true;
  CHECK(!vp9_frame_flags(fr, last).use_previous_mvs);
  last.intra_only = false;
  last.width = 32;
  fl = vp9_frame_flags(fr, last);
  CHECK(!fl.use_previous_mvs && fl.clear_segment_ids);
  last.width = 64;
  fr.error_resilient = true;
  fl = vp9_frame_flags(fr, last);
  CHECK(!fl.use_previous_mvs && fl.clear_segment_ids && fl.segment_ids_in && !fl.adapt_probabilities);
  fr.error_resilient = false;
  fr.frame_parallel = true;
  CHECK(!vp9_frame_flags(fr, last).adapt_probabilities);
  fr.frame_parallel = false;
  fr.info.intra_only = true;
  fr.seg.enabled = true;
  fr.seg.update_map = true;
  fr.seg.temporal_update = true;
  fl = vp9_frame_flags(fr, last);
  CHECK(!fl.use_previous_mvs && fl.clear_segment_ids && fl.segment_ids_in && fl.segment_ids_out && !fl.temporal_update);
  fr.info.intra_only = false;
  fl = vp9_frame_flags(fr, last);
  CHECK(fl.segment_ids_in && fl.segment_ids_out && fl.temporal_update);
  fr.seg.temporal_update = false;
  fl = vp9_frame_flags(fr, last);
  CHECK(!fl.segment_ids_in && fl.segment_ids_out);
  fr.seg.update_map = false;
  fl = vp9_frame_flags(fr, last);
  CHECK(fl.segment_ids_in && !fl.segment_ids_out);

  // Read-back of NV12 and P010 into 16-bit planes, and the refusals.
  for (bool d : {false, true}) {
    const uint32_t w = 20, h = 6, bytes = d ? 2 : 1;
    intel_mfx::Nv12TiledLayout layout;
    CHECK(intel_mfx::nv12_tiled_layout(a8(w) * bytes, a8(h), &layout));
    std::vector<uint8_t> tiled(layout.size, 0);
    auto put = [&](uint64_t at, uint32_t v) {
      if (d) {
        tiled[at] = uint8_t(v << 6);
        tiled[at + 1] = uint8_t((v << 6) >> 8);
      } else {
        tiled[at] = uint8_t(v);
      }
    };
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t x = 0; x < w; ++x) put(intel_mfx::y_tile_offset(layout.pitch, x * bytes, r), (r * 37 + x * 11) % (d ? 1024 : 256));
    for (uint32_t r = 0; r < h / 2; ++r)
      for (uint32_t x = 0; x < w / 2; ++x) {
        put(intel_mfx::y_tile_offset(layout.pitch, 2 * x * bytes, layout.chroma_offset_rows + r), (r * 5 + x * 3 + 1) % (d ? 1024 : 256));
        put(intel_mfx::y_tile_offset(layout.pitch, 2 * x * bytes + bytes, layout.chroma_offset_rows + r), (r * 7 + x + 2) % (d ? 1024 : 256));
      }
    std::vector<uint16_t> y(24 * h), u(12 * h / 2), v(12 * h / 2);
    const ArrayView<uint16_t> planes[3] = {ArrayView<uint16_t>(y.data(), y.size()), ArrayView<uint16_t>(u.data(), u.size()), ArrayView<uint16_t>(v.data(), v.size())};
    const uint32_t strides[3] = {24, 12, 12};
    const int widths[3] = {int(w), int(w / 2), int(w / 2)}, heights[3] = {int(h), int(h / 2), int(h / 2)};
    const ConstByteView view(tiled.data(), tiled.size());
    CHECK(vp9_detile_to_samples(view, layout, d, planes, strides, widths, heights));
    bool same = true;
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t x = 0; x < w; ++x) same = same && y[r * 24 + x] == (r * 37 + x * 11) % (d ? 1024 : 256);
    for (uint32_t r = 0; r < h / 2; ++r)
      for (uint32_t x = 0; x < w / 2; ++x)
        same = same && u[r * 12 + x] == (r * 5 + x * 3 + 1) % (d ? 1024 : 256) && v[r * 12 + x] == (r * 7 + x + 2) % (d ? 1024 : 256);
    CHECK(same);
    // A plane too small, a stride narrower than the row, a picture wider than the surface, a short surface, chroma sizes that differ.
    const ArrayView<uint16_t> small[3] = {ArrayView<uint16_t>(y.data(), 24 * (h - 1) + w - 1), planes[1], planes[2]};
    CHECK(!vp9_detile_to_samples(view, layout, d, small, strides, widths, heights));
    const uint32_t narrow[3] = {19, 12, 12};
    CHECK(!vp9_detile_to_samples(view, layout, d, planes, narrow, widths, heights));
    const int wide[3] = {int(layout.pitch / bytes) + 1, int(w / 2), int(w / 2)};
    std::vector<uint16_t> big(size_t(layout.pitch) * h + 4);
    const ArrayView<uint16_t> big_planes[3] = {ArrayView<uint16_t>(big.data(), big.size()), planes[1], planes[2]};
    const uint32_t big_strides[3] = {layout.pitch + 1, 12, 12};
    CHECK(!vp9_detile_to_samples(view, layout, d, big_planes, big_strides, wide, heights));
    CHECK(!vp9_detile_to_samples(ConstByteView(tiled.data(), tiled.size() - 1), layout, d, planes, strides, widths, heights));
    const int odd[3] = {int(w), int(w / 2), int(w / 2) - 1};
    CHECK(!vp9_detile_to_samples(view, layout, d, planes, strides, odd, heights));
    const int zero[3] = {0, int(w / 2), int(w / 2)};
    CHECK(!vp9_detile_to_samples(view, layout, d, planes, strides, zero, heights));
  }
}

void test_device() {
  // Skylake: no VP9.
  {
    FakeIntelSklBoard board(kSkl, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    IVideoCodecDevice* device = instance->video_codec();
    CHECK(device && !device->can_decode(VideoCodec::Vp9) && device->can_decode(VideoCodec::Hevc));
    if (!device) return;
    DecoderConfig c;
    c.codec = VideoCodec::Vp9;
    c.width = 64;
    c.height = 48;
    CHECK(!device->create_decoder(c));
    CHECK(strstr(device->engine_summary(), "VP9") == nullptr);
    instance->stop();
  }
  // Broxton: profile 0 only.
  {
    FakeIntelSklBoard board(kBxt, 0xB);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    CHECK(instance->video_codec()->can_decode(VideoCodec::Vp9));
    CHECK(strstr(instance->video_codec()->engine_summary(), "VP9 profile 0 decode") != nullptr);
    instance->stop();
  }
  // Kaby Lake GT3: two VDBoxes, HCP on the first only.
  FakeIntelSklBoard board(kKblGt3, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IVideoCodecDevice* device = instance->video_codec();
  CHECK(device && device->can_decode(VideoCodec::Vp9));
  if (!device) return;
  CHECK(strstr(device->engine_summary(), "VP9 profiles 0 and 2") != nullptr);
  DecoderConfig c;
  c.codec = VideoCodec::Vp9;
  c.output = PixelFormat::I420;
  c.width = 64;
  c.height = 48;
  {
    UniquePointer<IVideoDecoder> a = device->create_decoder(c);
    UniquePointer<IVideoDecoder> b = device->create_decoder(c);
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(a->codec() == VideoCodec::Vp9);
    CHECK(as_vp9(a.get())->engine() == Engine::Vcs0 && as_vp9(b.get())->engine() == Engine::Vcs0);
    CHECK(instance->video_unit()->sessions_on(Engine::Vcs0) == 2 && instance->video_unit()->sessions_on(Engine::Vcs1) == 0);
  }
  c.width = 4096;
  c.height = 4096;
  UniquePointer<IVideoDecoder> fits = device->create_decoder(c);
  CHECK(fits);
  fits.reset();
  c.height = 4097;
  CHECK(!device->create_decoder(c));
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// `on_engine`: whether the stream's frames go to the engine on this part.
void test_stream(uint16_t device_id, const char* name, bool on_engine = true) {
  FakeIntelSklBoard board(device_id, revision_of(device_id));
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  const bool loaded = make_reference(board.arena(), name, &ref);
  CHECK(loaded);
  if (!loaded) {
    printf("  %s: no reference\n", name);
    instance->stop();
    return;
  }
  MediaModel model(engine, ref, device_id);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklVp9Decoder* v = as_vp9(d.get());
    Output out;
    decode_all(*d, ref, &out);
    const bool same = same_frames(out, ref);
    printf("  %s on %04X: %zu packets, %zu frames coded, %zu shown, %llu on the engine, %llu failed, %u jobs (%u inter, %u hidden, %u scaled refs, "
           "%u segmented, %u tiled, %u lossless, %u 10-bit, %u with previous MVs, %u context marks, %u grey refs)\n",
           name, device_id, ref.packets.size(), ref.frames.size(), out.frames.size(), (unsigned long long)v->frames_decoded(),
           (unsigned long long)v->frames_failed(), model.jobs, model.inter, model.hidden, model.scaled, model.segmented, model.tiled, model.lossless, model.deep,
           model.previous_mvs, model.context_marks, model.grey_refs);
    CHECK(same);
    CHECK(v->frames_failed() == 0);
    CHECK(d->statistics().errors == 0 && d->statistics().frames == out.frames.size());
    const std::vector<FakeIntelSklMedia::Batch> batches = engine.batches();
    if (on_engine) {
      CHECK(v->frames_decoded() == ref.frames.size() && model.jobs == v->frames_decoded() && batches.size() == model.jobs);
      CHECK(model.grey_refs == 0);
      CHECK((v->last_status().dec_status >> 16) == 0xC0DEu);
      bool on_vcs0 = true;
      for (const FakeIntelSklMedia::Batch& b : batches) on_vcs0 = on_vcs0 && b.base == kVcs0Base;
      CHECK(on_vcs0);
    } else {
      CHECK(v->frames_decoded() == 0 && batches.empty() && model.jobs == 0);
    }
  }
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// A frame that does not end: later frames are refused without touching the session's memory until the GT reset ends it; then the stream
// goes on (the frames that predict from the lost ones get grey references) and the next key frame brings it back to the CPU's pictures.
void test_hang() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  Reference ref;
  CHECK(make_reference(board.arena(), "vp9_intra", &ref));
  CHECK(ref.packets.size() >= 3);
  MediaModel model(engine, ref, kKbl);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklVp9Decoder* v = as_vp9(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(v->frames_decoded() == 1);
    board.hang(kVcs0Base);
    feed(*d, ref, 1, 2, &out);
    CHECK(v->frames_failed() == 1);
    const size_t runs = engine.batches().size();
    const uint64_t run = v->session().pictures_run();
    feed(*d, ref, 2, 3, &out);
    CHECK(v->frames_failed() == 2 && v->session().pictures_run() == run && engine.batches().size() == runs);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    feed(*d, ref, 3, ref.packets.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(v->frames_decoded() + v->frames_failed() == ref.frames.size() && v->frames_failed() == 2);
    CHECK(out.frames.size() == ref.pictures.size());
    // Key frames only: the frames after the hung two are the CPU decoder's again.
    bool tail_same = out.frames.size() == ref.pictures.size();
    for (size_t i = 3; tail_same && i < out.frames.size(); ++i) tail_same = out.frames[i] == ref.pictures[i];
    CHECK(tail_same);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// Inter frames after a frame that could not run predict from a grey stand-in, as the CPU decoder's picture of the lost frame is grey.
void test_suspend_resume() {
  FakeIntelSklBoard board(kGlk, 0x0);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "vp9_inter", &ref));
  MediaModel model(engine, ref, kGlk);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklVp9Decoder* v = as_vp9(d.get());
    Output out;
    feed(*d, ref, 0, 2, &out);
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    feed(*d, ref, 2, 3, &out);
    CHECK(v->frames_failed() >= 1 && engine.batches().size() == runs);
    CHECK(instance->resume());
    feed(*d, ref, 3, ref.packets.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(v->frames_decoded() + v->frames_failed() == ref.frames.size());
    CHECK(out.frames.size() == ref.pictures.size());
    CHECK(model.grey_refs >= 1 && v->grey_references() >= 1);
    // The frames before the suspension are the CPU decoder's.
    CHECK(out.frames.size() >= 2 && out.frames[0] == ref.pictures[0] && out.frames[1] == ref.pictures[1]);
  }
  CHECK(engine.errors() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_stop_under_session() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "vp9_inter", &ref));
  MediaModel model(engine, ref, kKbl);
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 3, &out);
  CHECK(as_vp9(d.get())->frames_decoded() >= 2);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  const uint64_t failed = as_vp9(d.get())->frames_failed();
  feed(*d, ref, 3, 4, &out);
  CHECK(as_vp9(d.get())->frames_failed() >= failed + 1);
  d.reset();
  report(model, engine);
}

// Device memory failing at each allocation of the first frames: that frame fails (grey), nothing leaks, and the stream goes on.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 30; ++fail_at) {
    FakeIntelSklBoard board(kKbl, 0x2);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    Reference ref;
    CHECK(make_reference(board.arena(), "vp9_inter", &ref));
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
      CHECK(d);
      if (!d) return;
      IntelSklVp9Decoder* v = as_vp9(d.get());
      Output out;
      board.arena().fail_after(fail_at, true);
      feed(*d, ref, 0, 2, &out);
      board.arena().clear_failures();
      feed(*d, ref, 2, ref.packets.size(), &out);
      d->flush();
      drain(*d, &out);
      CHECK(v->frames_decoded() >= 1 && v->frames_decoded() + v->frames_failed() == ref.frames.size());
      CHECK(out.frames.size() == ref.pictures.size());
    }
    CHECK(board.arena().live_device_allocations() == live);
    CHECK(engine.errors() == 0);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged streams: every frame either reaches the engine or fails, nothing is read or written out of bounds (the sanitizers), and at
// least the pictures the CPU decoder makes of the same bytes come out.
void test_damaged(const char* name, uint32_t seed) {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s.ivf", name);
  ref.packets = ivf_packets(read_file(path));
  CHECK(!ref.packets.empty());
  // Flip one bit in every packet past its first bytes, and cut the last packet in half.
  uint32_t x = seed;
  for (std::vector<uint8_t>& p : ref.packets) {
    if (p.size() <= 8) continue;
    x = x * 1103515245u + 12345u;
    p[4 + (x >> 8) % (p.size() - 4)] ^= uint8_t(1u << ((x >> 4) & 7));
  }
  ref.packets.back().resize(ref.packets.back().size() / 2);
  make_reference_from(board.arena(), &ref);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vp9_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out, /*must_accept=*/false);
    // The CPU decoder refuses a frame whose compressed header it cannot read; with the engine that header is the engine's, so such a
    // frame still comes out (concealed). Every frame the CPU decoder showed comes out, and no more than one picture per packet.
    CHECK(out.frames.size() >= ref.pictures.size() && out.frames.size() <= ref.packets.size());
    IntelSklVp9Decoder* v = as_vp9(d.get());
    printf("  %s damaged: %llu on the engine, %llu failed, %zu pictures\n", name, (unsigned long long)v->frames_decoded(),
           (unsigned long long)v->frames_failed(), out.frames.size());
  }
  CHECK(engine.errors() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_device();
  // Profile 0: every part but Skylake.
  test_stream(kKbl, "vp9_intra");
  test_stream(kBxt, "vp9_inter");
  test_stream(kKbl, "vp9_inter");
  test_stream(kGlk, "vp9_tiles");
  test_stream(kCfl, "vp9_lossless");
  test_stream(kKbl, "vp9_segments");
  test_stream(kBxt, "vp9_altref");
  test_stream(kKblGt3, "vp9_scaled");
  // Profile 2: Kaby Lake, Coffee Lake, Gemini Lake; Broxton leaves it to the CPU.
  test_stream(kKbl, "vp9_10bit");
  test_stream(kGlk, "vp9_altref_10bit");
  test_stream(kCfl, "vp9_10bit");
  test_stream(kBxt, "vp9_10bit", /*on_engine=*/false);
  // Profiles 1 and 3, 12-bit: always the CPU decoder's.
  test_stream(kKbl, "vp9_444", /*on_engine=*/false);
  test_stream(kKbl, "vp9_422", /*on_engine=*/false);
  test_stream(kKbl, "vp9_440", /*on_engine=*/false);
  test_stream(kKbl, "vp9_12bit_444", /*on_engine=*/false);
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  test_damaged("vp9_inter", 1);
  test_damaged("vp9_segments", 2);
  test_damaged("vp9_10bit", 3);
  test_damaged("vp9_scaled", 4);
  if (g_failed) {
    printf("IntelSklVp9Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklVp9Test: all passed\n");
  return 0;
}
