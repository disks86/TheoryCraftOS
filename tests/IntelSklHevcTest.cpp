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

// HEVC decoding on the HCP pipeline of a Gen9 GT (IntelSklHevcDecoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion 1,
// 2.3 and 5, the HCP commands of the Commands companion) on the board model of tests/FakeIntelSklBoard.hpp with the video command
// streamer of tests/FakeIntelSklMedia.hpp. A media model plays the HCP unit, written from the companions: for every job it checks the
// command order of 2.3, the length of each command for the part (the Kaby Lake lengths of the Commands companion; the shorter Skylake,
// Broxton and Gemini Lake forms), that it runs on VCS0, the surface (pitch, chroma offset, NV12 or P010), every buffer mapped and as
// large as the sizes of 2.3 computed here, the picture state (size in minimum coding blocks, coding block sizes, bit depths), the slice
// chain (positions, next positions, the last flag), that every bitstream object holds exactly the slice NAL unit of the access unit
// (as stored) and that its header length stays inside it, that every reference list entry names a frame store holding a picture the
// engine decoded before (and its collocated buffer the one that picture wrote). Then it "decodes" by writing the picture a separate
// CPU decoder made for the same access unit into the output surface, Y-tiled NV12 or P010. The session must hand back exactly the CPU
// decoder's pictures, and the stream's own picture hashes (SEI MD5), which the session's CPU half checks against the planes read back
// from the engine, must all match. This does not show that the real engine decodes anything.
//
// Also: the helpers (per-part layouts, buffer sizes, stored offsets, reference entries, the frame store, P010 read-back), the device
// (HEVC announced, VCS0 only even on GT3, bad records and sizes refused), 10-bit content left to the CPU on Skylake, HCP_CABAC_STATUS,
// a hung picture and the GT reset, suspend and resume, a stop under a live session, allocation failures, and damaged streams.
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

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
constexpr uint16_t kSkl = 0x1912, kSklGt3 = 0x1926, kKbl = 0x5912, kCfl = 0x3E92, kBxt = 0x5A84, kGlk = 0x3184;

struct Md5Hasher final : IPlaneHasher {
  void md5(const uint8_t* plane, uint32_t width, uint32_t height, uint32_t stride, uint8_t out[16]) override {
    crypto::Hasher h(crypto::HashKind::Md5);
    for (uint32_t y = 0; y < height; ++y) h.update(ConstByteView(plane + size_t(y) * stride, width));
    h.finish(out);
  }
};
Md5Hasher g_md5;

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

// The NAL units of an Annex B stream (without start codes and trailing zero bytes).
std::vector<std::pair<size_t, size_t>> nal_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 <= d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      starts.push_back(i + 3);
      i += 2;
    }
  std::vector<std::pair<size_t, size_t>> nals;
  for (size_t k = 0; k < starts.size(); ++k) {
    size_t end = k + 1 < starts.size() ? starts[k + 1] - 3 : d.size();
    while (end > starts[k] && d[end - 1] == 0) --end;
    nals.push_back({starts[k], end});
  }
  return nals;
}

bool is_slice(const std::vector<uint8_t>& d, std::pair<size_t, size_t> nal) { return nal.second - nal.first > 2 && ((d[nal.first] >> 1) & 0x3F) < 32; }
bool first_slice(const std::vector<uint8_t>& d, std::pair<size_t, size_t> nal) { return is_slice(d, nal) && (d[nal.first + 2] & 0x80); }

// A stream split into access units (one picture each: the parameter sets in front of a picture belong to it), each with its slice NAL
// units, and the CPU decoder's pictures of it by presentation time (= the unit's index).
struct Reference {
  std::vector<uint8_t> file;
  std::vector<std::pair<size_t, size_t>> units;
  std::vector<std::vector<std::vector<uint8_t>>> slices;
  std::map<int64_t, VideoFrame> frames_by_pts;
  std::vector<std::vector<uint8_t>> frame_bytes;
  std::vector<std::vector<uint8_t>> frame_planes[3];
  std::vector<VideoFormat> formats;
  std::map<int64_t, size_t> index;   // pts -> position among the frames
  std::vector<int64_t> pts;
  bool deep = false;
  ConstByteView unit(size_t k) const { return ConstByteView(file.data() + units[k].first, units[k].second - units[k].first); }
};

std::vector<uint8_t> frame_bytes(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t row = f.format.plane_stride(p);
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row);
  }
  return bytes;
}

bool split(Reference* ref) {
  const std::vector<std::pair<size_t, size_t>> nals = nal_units(ref->file);
  size_t begin = 0;
  bool have_slice = false;
  std::vector<std::vector<uint8_t>> current;
  for (size_t k = 0; k < nals.size(); ++k) {
    if (first_slice(ref->file, nals[k]) && have_slice) {
      // The unit ends before the parameter sets (types 32-39) that lead this picture.
      size_t j = k;
      while (j > 0) {
        const int t = (ref->file[nals[j - 1].first] >> 1) & 0x3F;
        if (t >= 32 && t <= 39) --j;
        else break;
      }
      const size_t cut = nals[j].first - 3;
      ref->units.push_back({begin, cut});
      ref->slices.push_back(current);
      current.clear();
      begin = cut;
      have_slice = false;
    }
    if (is_slice(ref->file, nals[k])) {
      have_slice = true;
      current.emplace_back(ref->file.begin() + nals[k].first, ref->file.begin() + nals[k].second);
    }
  }
  ref->units.push_back({begin, ref->file.size()});
  ref->slices.push_back(current);
  return !ref->units.empty();
}

void keep(Reference* ref, const VideoFrame& f) {
  ref->index[f.pts_us] = ref->formats.size();
  ref->pts.push_back(f.pts_us);
  ref->formats.push_back(f.format);
  ref->frame_bytes.push_back(frame_bytes(f));
  for (uint32_t p = 0; p < 3; ++p) {
    std::vector<uint8_t> plane;
    if (p < f.format.plane_count()) {
      const uint32_t row = f.format.plane_stride(p);
      for (uint32_t y = 0; y < f.format.plane_height(p); ++y) plane.insert(plane.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row);
    }
    ref->frame_planes[p].push_back(plane);
  }
  ref->deep = f.format.pixel_format == PixelFormat::P010;
}

// `hashes`: the stream's picture hashes must all be there and match (false for damaged streams).
bool make_reference_from(allocators::IAllocator& a, Reference* ref, bool hashes = true) {
  if (ref->file.empty() || !split(ref)) return false;
  H265Decoder dec(a);
  dec.set_plane_hasher(&g_md5);
  VideoFrame f;
  for (size_t k = 0; k < ref->units.size(); ++k) {
    dec.decode(ref->unit(k), int64_t(k));
    while (dec.receive(&f)) keep(ref, f);
  }
  dec.flush();
  while (dec.receive(&f)) keep(ref, f);
  const H265Decoder::HashStatistics s = dec.hash_statistics();
  return !ref->formats.empty() && (!hashes || (s.checked == ref->formats.size() && s.mismatched == 0));
}

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref, bool hashes = true) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/%s.h265", name);
  ref->file = read_file(path);
  return make_reference_from(a, ref, hashes);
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
  for (size_t k = first; k < last; ++k) {
    VideoPacket p;
    p.data = ref.unit(k);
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
  feed(d, ref, 0, ref.units.size(), out, must_accept);
  d.flush();
  drain(d, out);
}

bool same_frames(const Output& out, const Reference& ref) {
  if (out.frames.size() != ref.frame_bytes.size()) return false;
  for (size_t i = 0; i < out.frames.size(); ++i)
    if (out.frames[i] != ref.frame_bytes[i] || out.pts[i] != ref.pts[i]) return false;
  return true;
}

// The sizes of 2.3, computed here from the Media companion's table (in 64-byte lines).
struct Sizes {
  uint64_t scratch[9];
  uint64_t mv;
};
uint64_t al(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
Sizes sizes_of(uint64_t w, uint64_t h, uint32_t log2_ctb, bool deep) {
  const uint64_t ctb = uint64_t{1} << log2_ctb, wctb = (w + ctb - 1) / ctb, hctb = (h + ctb - 1) / ctb;
  const uint32_t shift = deep ? 2 : 3;
  Sizes s;
  s.scratch[0] = (al(w, 32) >> shift) * 64;
  s.scratch[1] = s.scratch[0];
  s.scratch[2] = (al(h + 6 * hctb, 32) >> shift) * 64;
  s.scratch[3] = ((((w + 15) >> 4) * 188 + 9 * wctb + 1023) >> 9) * 64;
  s.scratch[4] = ((((w + 15) >> 4) * 172 + 9 * wctb + 1023) >> 9) * 64;
  s.scratch[5] = (log2_ctb == 4 ? ((((h + 15) >> 4) * 256 + 9 * hctb + 1023) >> 9) : ((((h + 15) >> 4) * 176 + 89 * hctb + 1023) >> 9)) * 64;
  s.scratch[6] = (al(w / 2 + 3 * wctb, 16) >> shift) * 64;
  s.scratch[7] = (al(w / 2 + 6 * wctb, 16) >> shift) * 64;
  s.scratch[8] = (al(h / 2 + 6 * hctb, 16) >> shift) * 64;
  s.mv = (log2_ctb == 4 ? ((w + 63) >> 6) * ((h + 15) >> 4) : ((w + 31) >> 5) * ((h + 31) >> 5)) * 64;
  return s;
}

// The lengths the part's commands must have.
struct Lengths {
  uint32_t mode, buf, pic, slice;
};
Lengths lengths_for(uint16_t device) {
  if (device == kKbl || device == kCfl) return {6, 104, 32, 11};
  if (device == kGlk) return {6, 95, 19, 11};
  return {4, 95, 19, 9};
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelSklMedia& engine, const Reference& ref, uint16_t device) : engine_(engine), ref_(ref), lengths_(lengths_for(device)) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
  }
  ~MediaModel() { engine_.media = nullptr; }

  uint32_t cabac_status = 0;
  uint32_t pictures = 0, multi_slice = 0, weighted = 0, tiled = 0, deep = 0, b_lists = 0, grey_refs = 0;
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Slice {
    uint32_t pos = 0, next = 0, flags = 0, flags2 = 0, header = 0;
    uint32_t lists = 0, weight_tables = 0;
    std::vector<uint32_t> entries[2];
    uint32_t size = 0, offset = 0;
  };
  struct Job {
    std::vector<uint32_t> order;
    uint32_t mode = 0, pitch = 0, format = 0, cb_rows = 0;
    uint64_t current = 0, motion = 0, scratch[9] = {}, refs[8] = {}, colloc[8] = {}, bitstream = 0, upper = 0;
    uint32_t pic[6] = {};
    uint32_t qm = 0;
    bool tiles = false;
    std::vector<Slice> slices;
  };

  void problem(const std::string& text) {
    if (problems_.size() < 20) problems_.push_back(text);
  }
  static std::string hex(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%08X", v);
    return b;
  }
  static uint64_t addr(const uint32_t* d, uint32_t at) { return d[at] | (uint64_t{d[at + 1]} << 32); }
  bool mapped(uint64_t a, uint64_t bytes) { return a != 0 && engine_.gtt(a, bytes) != nullptr; }

  void length(uint32_t n, uint32_t want, const char* what) {
    if (n != want) problem(std::string(what) + " of " + std::to_string(n) + " dwords, the part's is " + std::to_string(want));
  }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    if (base != kVcs0Base) problem("HCP command on a VDBox other than VCS0");
    Job& j = jobs_[base];
    const uint32_t op = d[0] & 0xFFFF0000u;
    if (op == 0x73800000u) j = Job{};
    j.order.push_back(op);
    switch (op) {
      case 0x73800000u: length(n, lengths_.mode, "HCP_PIPE_MODE_SELECT"); j.mode = d[1]; break;
      case 0x73810000u:
        length(n, 3, "HCP_SURFACE_STATE");
        j.pitch = (d[1] & 0x1FFFF) + 1;
        if ((d[1] >> 28) != 0) problem("surface id");
        j.cb_rows = d[2] & 0x7FFF;
        j.format = d[2] >> 28;
        break;
      case 0x73820000u:
        length(n, lengths_.buf, "HCP_PIPE_BUF_ADDR_STATE");
        if (n < 95) return;
        j.current = addr(d, 1);
        for (uint32_t i = 0; i < 9; ++i) j.scratch[i] = addr(d, 4 + 3 * i);
        j.motion = addr(d, 31);
        for (uint32_t i = 0; i < 8; ++i) j.refs[i] = addr(d, 37 + 2 * i);
        for (uint32_t i = 0; i < 8; ++i) j.colloc[i] = addr(d, 66 + 2 * i);
        if (d[3] != 2 || d[33] != 2 || d[53] != 2 || d[82] != 2) problem("MOCS of the pictures");   // index 1: the page table's caching
        break;
      case 0x73830000u: length(n, 14, "HCP_IND_OBJ_BASE_ADDR_STATE"); j.bitstream = addr(d, 1); j.upper = addr(d, 4); break;
      case 0x73840000u: length(n, 18, "HCP_QM_STATE"); ++j.qm; break;
      case 0x73900000u: length(n, lengths_.pic, "HCP_PIC_STATE"); for (uint32_t i = 0; i < 6; ++i) j.pic[i] = d[i]; break;
      case 0x73910000u: length(n, 13, "HCP_TILE_STATE"); j.tiles = true; break;
      case 0x73940000u: {
        length(n, lengths_.slice, "HCP_SLICE_STATE");
        Slice s;
        s.pos = d[1];
        s.next = d[2];
        s.flags = d[3];
        s.flags2 = d[4];
        s.header = d[5] & 0xFFFF;
        j.slices.push_back(s);
        break;
      }
      case 0x73920000u: {
        length(n, 18, "HCP_REF_IDX_STATE");
        if (j.slices.empty()) { problem("reference list before a slice state"); return; }
        Slice& s = j.slices.back();
        const uint32_t list = d[1] & 1, count = ((d[1] >> 1) & 0xF) + 1;
        if (list != s.lists) problem("reference lists out of order");
        ++s.lists;
        for (uint32_t i = 0; i < count; ++i) s.entries[list].push_back(d[2 + i]);
        break;
      }
      case 0x73930000u: {
        length(n, 34, "HCP_WEIGHTOFFSET_STATE");
        if (j.slices.empty()) { problem("weights before a slice state"); return; }
        Slice& s = j.slices.back();
        if ((d[1] & 1) != s.weight_tables) problem("weight tables out of order");
        ++s.weight_tables;
        break;
      }
      case 0x73a00000u: {
        length(n, 3, "HCP_BSD_OBJECT");
        if (j.slices.empty()) { problem("bitstream object before a slice state"); return; }
        Slice& s = j.slices.back();
        s.size = d[1];
        s.offset = d[2] & 0x1FFFFFFF;
        if (s.flags & (1u << 2)) end(base);   // the last slice segment: the engine decodes the picture (before the status stores)
        break;
      }
      default: problem("unexpected media command " + hex(d[0]) + " length " + std::to_string(n));
    }
  }

  void paint(const Job& j, uint64_t bytes, size_t frame, uint32_t width, uint32_t height) {
    uint8_t* out = engine_.gtt(j.current, bytes);
    if (!out) return;
    const VideoFormat& f = ref_.formats[frame];
    if (f.width > width || f.height > height) {
      problem("CPU picture larger than the surface");
      return;
    }
    const std::vector<uint8_t>& y = ref_.frame_planes[0][frame];
    const std::vector<uint8_t>& c1 = ref_.frame_planes[1][frame];
    if (f.pixel_format == PixelFormat::P010) {
      // P010 as the CPU decoder gives it: luma words, then interleaved chroma words (each a row of the output).
      const uint32_t ys = f.plane_stride(0), cs = f.plane_stride(1);
      for (uint32_t r = 0; r < f.height; ++r)
        for (uint32_t x = 0; x < f.width * 2; ++x) out[intel_mfx::y_tile_offset(j.pitch, x, r)] = y[uint64_t{r} * ys + x];
      for (uint32_t r = 0; r < f.chroma_height(); ++r)
        for (uint32_t x = 0; x < f.chroma_width() * 4; ++x) out[intel_mfx::y_tile_offset(j.pitch, x, j.cb_rows + r)] = c1[uint64_t{r} * cs + x];
      return;
    }
    const std::vector<uint8_t>& c2 = ref_.frame_planes[2][frame];
    const uint32_t ys = f.plane_stride(0), us = f.plane_stride(1), vs = f.plane_stride(2);
    for (uint32_t r = 0; r < f.height; ++r)
      for (uint32_t x = 0; x < f.width; ++x) out[intel_mfx::y_tile_offset(j.pitch, x, r)] = y[uint64_t{r} * ys + x];
    for (uint32_t r = 0; r < f.chroma_height(); ++r)
      for (uint32_t x = 0; x < f.chroma_width(); ++x) {
        out[intel_mfx::y_tile_offset(j.pitch, 2 * x, j.cb_rows + r)] = c1[uint64_t{r} * us + x];
        out[intel_mfx::y_tile_offset(j.pitch, 2 * x + 1, j.cb_rows + r)] = c2[uint64_t{r} * vs + x];
      }
  }

  void end(uint32_t base) {
    const Job j = jobs_[base];
    jobs_[base] = Job{};
    ++pictures;
    // 2.3: the fixed order, then each slice segment's commands.
    std::vector<uint32_t> want = {0x73800000u, 0x73810000u, 0x73820000u, 0x73830000u};
    for (int i = 0; i < 20; ++i) want.push_back(0x73840000u);
    want.push_back(0x73900000u);
    if (j.tiles) want.push_back(0x73910000u);
    for (const Slice& s : j.slices) {
      want.push_back(0x73940000u);
      for (uint32_t l = 0; l < s.lists; ++l) want.push_back(0x73920000u);
      for (uint32_t l = 0; l < s.weight_tables; ++l) want.push_back(0x73930000u);
      want.push_back(0x73a00000u);
    }
    if (j.order != want || j.qm != 20) problem("command order");
    if (j.mode != 0) problem("pipe mode " + hex(j.mode));   // decode, HEVC
    // Which access unit: the one whose first slice NAL unit the first bitstream object holds.
    const uint8_t* first = j.slices.empty() ? nullptr : engine_.gtt(j.bitstream + j.slices[0].offset, j.slices[0].size);
    size_t unit = ref_.units.size();
    for (size_t k = 0; first && k < ref_.slices.size(); ++k)
      if (!ref_.slices[k].empty() && ref_.slices[k][0].size() == j.slices[0].size && memcmp(ref_.slices[k][0].data(), first, j.slices[0].size) == 0) {
        unit = k;
        break;
      }
    if (unit == ref_.units.size()) {
      problem("a job that is no access unit's first slice");
      return;
    }
    // The picture state against the surface.
    const uint32_t min_cb = 8u << (j.pic[2] & 3), log2_ctb = ((j.pic[2] >> 2) & 3) + 3;
    const uint32_t width = ((j.pic[1] & 0x3FF) + 1) * min_cb, height = (((j.pic[1] >> 16) & 0x3FF) + 1) * min_cb;
    const uint32_t luma_depth = ((j.pic[5] >> 27) & 7) + 8, chroma_depth = ((j.pic[5] >> 24) & 7) + 8;
    const bool p010 = luma_depth == 10;
    if (luma_depth != chroma_depth || (luma_depth != 8 && luma_depth != 10) || p010 != ref_.deep) problem("bit depths");
    if (!(j.pic[4] & (1u << 21)) || (j.pic[4] & (1u << 20))) problem("not a frame");
    if (j.format != (p010 ? 13u : 4u)) problem("surface format");
    deep += p010;
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(p010 ? width * 2 : width, height, &layout)) {
      problem("layout");
      return;
    }
    if (j.pitch != layout.pitch || j.cb_rows != layout.chroma_offset_rows) problem("surface pitch or chroma offset");
    const Sizes sizes = sizes_of(width, height, log2_ctb, p010);
    if (!mapped(j.current, layout.size) || !mapped(j.motion, sizes.mv)) problem("output unmapped");
    for (uint32_t i = 0; i < 9; ++i)
      if (!mapped(j.scratch[i], sizes.scratch[i])) problem("scratch buffer " + std::to_string(i) + " unmapped or too small");
    std::set<uint64_t> distinct(j.scratch, j.scratch + 9);
    distinct.insert(j.current);
    distinct.insert(j.motion);
    if (distinct.size() != 11) problem("buffers shared");
    // The slices: the NAL units of the access unit in order, the chain of positions, the last flag, the header inside the unit.
    const std::vector<std::vector<uint8_t>>& nals = ref_.slices[unit];
    if (j.slices.size() != nals.size()) problem("slice count of unit " + std::to_string(unit));
    multi_slice += j.slices.size() > 1;
    tiled += j.tiles;
    for (size_t k = 0; k < j.slices.size() && k < nals.size(); ++k) {
      const Slice& s = j.slices[k];
      const uint8_t* bytes = engine_.gtt(j.bitstream + s.offset, s.size);
      if (!bytes || s.size != nals[k].size() || memcmp(bytes, nals[k].data(), s.size) != 0) problem("slice bytes of unit " + std::to_string(unit));
      if (j.bitstream + s.offset + s.size > j.upper) problem("slice past the upper bound");
      if (s.header < 3 || s.header >= s.size) problem("slice header length");
      const bool last = k + 1 == j.slices.size();
      if (bool(s.flags & (1u << 2)) != last) problem("last slice flag");
      if (k == 0 && s.pos != 0) problem("first slice not at 0, 0");
      if (!last && s.next != j.slices[k + 1].pos) problem("next slice position");
      if (last && s.next != 0) problem("next position of the last slice");
      const uint32_t type = s.flags & 3;
      const uint32_t lists = type == 0 ? 2 : type == 1 ? 1 : 0;
      if (s.lists != lists) problem("reference lists of a slice type");
      if (s.weight_tables != 0 && s.weight_tables != lists) problem("weight tables");
      weighted += s.weight_tables != 0;
      b_lists += lists == 2;
      for (uint32_t l = 0; l < lists; ++l)
        for (uint32_t e : s.entries[l]) {
          const uint32_t store = (e >> 8) & 7;
          const uint64_t r = j.refs[store];
          if (!(e & (1u << 15)) || (e & (1u << 14))) problem("reference entry not a frame");
          if (r == 0 || r == j.current) problem("reference frame store empty or the picture itself");
          else if (!painted_.count(r)) ++grey_refs;   // a reference the engine never held (given grey)
          else if (mv_of_[r] != j.colloc[store]) problem("collocated buffer of a frame store");
        }
      const uint32_t colloc = (s.flags2 >> 26) & 7;
      if (type != 2 && j.refs[colloc] == 0) problem("collocated frame store empty");
    }
    // "Decode": the CPU decoder's picture of this unit into the output.
    const auto it = ref_.index.find(int64_t(unit));
    if (it != ref_.index.end()) paint(j, layout.size, it->second, width, height);
    painted_.insert(j.current);
    mv_of_[j.current] = j.motion;
    // Media 5: what the status stores read (HCP registers, VCS0 only).
    engine_.registers[0x1E904] = cabac_status;
    engine_.registers[0x1E900] = 0xC0DE0000u | uint32_t(unit);
  }

  FakeIntelSklMedia& engine_;
  const Reference& ref_;
  Lengths lengths_;
  std::map<uint32_t, Job> jobs_;
  std::set<uint64_t> painted_;
  std::map<uint64_t, uint64_t> mv_of_;
  std::vector<std::string> problems_;
};

void report(const MediaModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  media model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

DecoderConfig hevc_config(const Reference& ref) {
  DecoderConfig c;
  c.codec = VideoCodec::Hevc;
  c.output = ref.deep ? PixelFormat::P010 : PixelFormat::I420;
  if (!ref.formats.empty()) {
    c.width = ref.formats[0].width;
    c.height = ref.formats[0].height;
  }
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklHevcDecoder* as_hevc(IVideoDecoder* d) { return static_cast<IntelSklHevcDecoder*>(d); }

// ---------------------------------------------------------------- tests

void test_helpers() {
  // The per-part layouts.
  IntelSklIdentity id;
  CHECK(identify(kSkl, 7, &id));
  SklHcpLayout l = hcp_layout(id);
  CHECK(l.pipe_mode_select == 4 && l.pipe_buf_addr == 95 && l.pic_state == 19 && l.slice_state == 9 && !l.main10);
  CHECK(identify(kBxt, 0xB, &id));
  l = hcp_layout(id);
  CHECK(l.pipe_mode_select == 4 && l.pipe_buf_addr == 95 && l.pic_state == 19 && l.slice_state == 9 && l.main10);
  CHECK(identify(kKbl, 2, &id));
  l = hcp_layout(id);
  CHECK(l.pipe_mode_select == 6 && l.pipe_buf_addr == 104 && l.pic_state == 32 && l.slice_state == 11 && l.main10);
  CHECK(identify(kCfl, 0, &id));
  l = hcp_layout(id);
  CHECK(l.pipe_mode_select == 6 && l.pipe_buf_addr == 104 && l.pic_state == 32 && l.slice_state == 11 && l.main10);
  CHECK(identify(kGlk, 0, &id));
  l = hcp_layout(id);
  CHECK(l.pipe_mode_select == 6 && l.pipe_buf_addr == 95 && l.pic_state == 19 && l.slice_state == 11 && l.main10);
  // The sizes of 2.3 (worked by hand for 1920 x 1080 with 64-sample blocks, 8-bit: wctb 30, hctb 17).
  SklHevcBufferBytes b = hevc_buffer_bytes(1920, 1080, 6, false);
  CHECK(b.deblocking_line == (1920 >> 3) * 64 && b.deblocking_tile_column == (((1080 + 102 + 31) / 32 * 32) >> 3) * 64);
  CHECK(b.metadata_line == ((120 * 188 + 270 + 1023) >> 9) * 64 && b.metadata_tile_column == ((68 * 176 + 89 * 17 + 1023) >> 9) * 64);
  CHECK(b.sao_line == (((960 + 90 + 15) / 16 * 16) >> 3) * 64 && b.motion_vector == 60 * 34 * 64);
  // 10-bit: the line stores are twice as large; the motion vectors are not.
  const SklHevcBufferBytes deep = hevc_buffer_bytes(1920, 1080, 6, true);
  CHECK(deep.deblocking_line == 2 * b.deblocking_line && deep.sao_tile_column == 2 * b.sao_tile_column && deep.motion_vector == b.motion_vector);
  // 16-sample blocks: the other collocated and metadata column formulas.
  b = hevc_buffer_bytes(352, 288, 4, false);
  CHECK(b.motion_vector == 6 * 18 * 64 && b.metadata_tile_column == ((18 * 256 + 9 * 18 + 1023) >> 9) * 64);
  for (uint32_t ctb = 4; ctb <= 6; ++ctb) {
    const SklHevcBufferBytes x = hevc_buffer_bytes(4096, 4096, ctb, true);
    const Sizes y = sizes_of(4096, 4096, ctb, true);
    CHECK(x.deblocking_line == y.scratch[0] && x.metadata_tile_line == y.scratch[4] && x.sao_tile_column == y.scratch[8] && x.motion_vector == y.mv);
  }
  // Stored offsets past emulation prevention bytes.
  const uint8_t nal[] = {0x26, 0x01, 0x00, 0x00, 0x03, 0x01, 0xAA, 0x00, 0x00, 0x03, 0x00, 0xBB};
  uint32_t at = 0;
  CHECK(hevc_stored_offset(ConstByteView(nal, sizeof nal), 0, &at) && at == 0);
  CHECK(hevc_stored_offset(ConstByteView(nal, sizeof nal), 4, &at) && at == 5);   // the 01 behind the first 00 00 03
  CHECK(hevc_stored_offset(ConstByteView(nal, sizeof nal), 7, &at) && at == 8);
  CHECK(hevc_stored_offset(ConstByteView(nal, sizeof nal), 8, &at) && at == 10);   // (skips the second 03)
  CHECK(hevc_stored_offset(ConstByteView(nal, sizeof nal), 9, &at) && at == 11);
  CHECK(!hevc_stored_offset(ConstByteView(nal, sizeof nal), 10, &at));
  CHECK(!hevc_stored_offset(ConstByteView(), 0, &at));
  // HCP_REF_LIST_ENTRY.
  CHECK(hevc_ref_list_entry(3, false, 2) == ((1u << 15) | (3u << 8) | 2u));
  CHECK(hevc_ref_list_entry(7, true, -1) == ((1u << 15) | (1u << 13) | (7u << 8) | 0xFFu));
  CHECK(hevc_ref_list_entry(1, false, 300) == ((1u << 15) | (1u << 8) | 127u) && (hevc_ref_list_entry(1, false, -300) & 0xFF) == 0x80);
  // The frame store: each picture once, in set order; more than eight, or a bad index, refused.
  h265::OffloadPicture p;
  p.ref_count = 10;
  for (uint32_t i = 0; i < 10; ++i) p.refs[i] = {int(i), int(i), false};
  p.st_before_count = 3;
  p.st_before[0] = 4; p.st_before[1] = 2; p.st_before[2] = 4;
  p.st_after_count = 1;
  p.st_after[0] = 7;
  SklHevcFrameStore store;
  CHECK(hevc_frame_store(p, &store) && store.count == 3 && store.of[4] == 0 && store.of[2] == 1 && store.of[7] == 2 && store.of[0] == -1);
  p.st_before_count = 9;
  for (uint32_t i = 0; i < 9; ++i) p.st_before[i] = uint8_t(i);
  CHECK(!hevc_frame_store(p, &store));
  p.st_before_count = 1;
  p.st_before[0] = 12;   // beyond ref_count
  CHECK(!hevc_frame_store(p, &store));
  // P010 read-back: the top ten bits come down into the low ten.
  intel_mfx::Nv12TiledLayout layout;
  CHECK(intel_mfx::nv12_tiled_layout(2 * 20, 6, &layout));
  std::vector<uint8_t> tiled(layout.size, 0);
  for (uint32_t r = 0; r < 6; ++r)
    for (uint32_t x = 0; x < 20; ++x) {
      const uint32_t word = ((r * 20 + x) & 0x3FF) << 6;
      tiled[intel_mfx::y_tile_offset(layout.pitch, 2 * x, r)] = uint8_t(word);
      tiled[intel_mfx::y_tile_offset(layout.pitch, 2 * x + 1, r)] = uint8_t(word >> 8);
    }
  for (uint32_t r = 0; r < 3; ++r)
    for (uint32_t x = 0; x < 10; ++x) {
      const uint32_t cb = (0x200 + r * 10 + x) << 6, cr = (0x100 + r * 10 + x) << 6;
      const uint32_t row = layout.chroma_offset_rows + r;
      tiled[intel_mfx::y_tile_offset(layout.pitch, 4 * x, row)] = uint8_t(cb);
      tiled[intel_mfx::y_tile_offset(layout.pitch, 4 * x + 1, row)] = uint8_t(cb >> 8);
      tiled[intel_mfx::y_tile_offset(layout.pitch, 4 * x + 2, row)] = uint8_t(cr);
      tiled[intel_mfx::y_tile_offset(layout.pitch, 4 * x + 3, row)] = uint8_t(cr >> 8);
    }
  std::vector<uint8_t> y(6 * 48), u(3 * 24), v(3 * 24);
  CHECK(detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size()), layout, 20, 6, ByteView(y.data(), y.size()), 48, ByteView(u.data(), u.size()), 24,
                              ByteView(v.data(), v.size()), 24));
  bool ok = true;
  for (uint32_t r = 0; r < 6; ++r)
    for (uint32_t x = 0; x < 20; ++x) ok = ok && (y[r * 48 + 2 * x] | y[r * 48 + 2 * x + 1] << 8) == int((r * 20 + x) & 0x3FF);
  for (uint32_t r = 0; r < 3; ++r)
    for (uint32_t x = 0; x < 10; ++x) {
      ok = ok && (u[r * 24 + 2 * x] | u[r * 24 + 2 * x + 1] << 8) == int(0x200 + r * 10 + x);
      ok = ok && (v[r * 24 + 2 * x] | v[r * 24 + 2 * x + 1] << 8) == int(0x100 + r * 10 + x);
    }
  CHECK(ok);
  // Too small: a plane, the stride, the surface; odd sizes.
  CHECK(!detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size()), layout, 20, 6, ByteView(y.data(), 5 * 48 + 39), 48, ByteView(u.data(), u.size()), 24,
                               ByteView(v.data(), v.size()), 24));
  CHECK(!detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size()), layout, 20, 6, ByteView(y.data(), y.size()), 38, ByteView(u.data(), u.size()), 24,
                               ByteView(v.data(), v.size()), 24));
  CHECK(!detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size() - 1), layout, 20, 6, ByteView(y.data(), y.size()), 48, ByteView(u.data(), u.size()), 24,
                               ByteView(v.data(), v.size()), 24));
  CHECK(!detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size()), layout, 19, 6, ByteView(y.data(), y.size()), 48, ByteView(u.data(), u.size()), 24,
                               ByteView(v.data(), v.size()), 24));
  CHECK(!detile_p010_to_planes(ConstByteView(tiled.data(), tiled.size()), layout, 80, 6, ByteView(y.data(), y.size()), 48, ByteView(u.data(), u.size()), 24,
                               ByteView(v.data(), v.size()), 24));
}

void test_device() {
  FakeIntelSklBoard board(kSklGt3, 0x7);   // GT3: two VDBoxes, HCP on the first only
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IVideoCodecDevice* device = instance->video_codec();
  CHECK(device && device->can_decode(VideoCodec::Hevc));
  if (!device) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "hevc_intra", &ref));
  {
    UniquePointer<IVideoDecoder> a = device->create_decoder(hevc_config(ref));
    UniquePointer<IVideoDecoder> b = device->create_decoder(hevc_config(ref));
    UniquePointer<IVideoDecoder> c = device->create_decoder(hevc_config(ref));
    CHECK(a && b && c);
    if (!a || !b || !c) return;
    CHECK(a->codec() == VideoCodec::Hevc);
    CHECK(as_hevc(a.get())->engine() == Engine::Vcs0 && as_hevc(b.get())->engine() == Engine::Vcs0 && as_hevc(c.get())->engine() == Engine::Vcs0);
    CHECK(instance->video_unit()->sessions_on(Engine::Vcs0) == 3 && instance->video_unit()->sessions_on(Engine::Vcs1) == 0);
  }
  // An hvcC record the CPU decoder cannot read: no session.
  DecoderConfig bad = hevc_config(ref);
  const uint8_t record[4] = {1, 2, 3, 4};
  bad.codec_config = ConstByteView(record, 4);
  CHECK(!device->create_decoder(bad));
  DecoderConfig big = hevc_config(ref);
  big.width = 4096;
  big.height = 4096;
  UniquePointer<IVideoDecoder> fits = device->create_decoder(big);
  CHECK(fits);
  fits.reset();
  big.width = 4097;
  CHECK(!device->create_decoder(big));
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// `on_engine`: whether the stream's pictures go to the engine on this part. `hashed`: the stream carries a picture hash for each picture
// (hevc10_pcm has none: there only the CPU decoder's pictures are compared).
void test_stream(uint16_t device_id, const char* name, bool on_engine = true, bool hashed = true) {
  FakeIntelSklBoard board(device_id, device_id == kKbl ? 0x2 : device_id == kBxt ? 0xB : device_id == kSkl || device_id == kSklGt3 ? 0x7 : 0x0);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  const bool loaded = make_reference(board.arena(), name, &ref, hashed);
  CHECK(loaded);
  if (!loaded) {
    printf("  %s: no reference\n", name);
    instance->stop();
    return;
  }
  MediaModel model(engine, ref, device_id);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklHevcDecoder* h = as_hevc(d.get());
    h->set_plane_hasher(&g_md5);
    Output out;
    decode_all(*d, ref, &out);
    const bool same = same_frames(out, ref);
    const H265Decoder::HashStatistics hashes = h->hash_statistics();
    printf("  %s on %04X: %zu units, %zu frames, %llu on the engine, %llu failed, %u jobs (%u multi-slice, %u tiled, %u weighted, %u B, %u 10-bit, "
           "%u grey refs), hashes %llu/%llu\n",
           name, device_id, ref.units.size(), out.frames.size(), (unsigned long long)h->pictures_decoded(), (unsigned long long)h->pictures_failed(),
           model.pictures, model.multi_slice, model.tiled, model.weighted, model.b_lists, model.deep, model.grey_refs,
           (unsigned long long)(hashes.checked - hashes.mismatched), (unsigned long long)hashes.checked);
    CHECK(same);
    CHECK((!hashed || hashes.checked == ref.formats.size()) && hashes.mismatched == 0);
    CHECK(h->pictures_failed() == 0 && h->pictures_flagged() == 0);
    CHECK(d->statistics().errors == 0 && d->statistics().frames == out.frames.size());
    const std::vector<FakeIntelSklMedia::Batch> batches = engine.batches();
    if (on_engine) {
      CHECK(h->pictures_decoded() >= ref.formats.size() && model.pictures == h->pictures_decoded() && batches.size() == model.pictures);
      CHECK((h->last_status().dec_status >> 16) == 0xC0DEu && h->last_status().error_flags == 0);
      bool on_vcs0 = true;
      for (const FakeIntelSklMedia::Batch& b : batches) on_vcs0 = on_vcs0 && b.base == kVcs0Base;
      CHECK(on_vcs0);
    } else {
      CHECK(h->pictures_decoded() == 0 && batches.empty() && model.pictures == 0);
    }
  }
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_cabac_status() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "hevc_ipp", &ref));
  MediaModel model(engine, ref, kKbl);
  model.cabac_status = 0x10;
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(same_frames(out, ref));
    IntelSklHevcDecoder* h = as_hevc(d.get());
    CHECK(h->pictures_flagged() == h->pictures_decoded() && h->last_status().error_flags == 0x10);
    CHECK(d->statistics().errors == h->pictures_decoded());
  }
  report(model, engine);
  instance->stop();
}

// A picture that does not end: later pictures are refused without touching the session's memory until the GT reset ends it.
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
  CHECK(make_reference(board.arena(), "hevc_intra", &ref));
  CHECK(ref.units.size() >= 4);
  MediaModel model(engine, ref, kSkl);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklHevcDecoder* h = as_hevc(d.get());
    Output out;
    feed(*d, ref, 0, 2, &out);   // (the first picture ends when the second begins)
    const uint64_t before = h->pictures_decoded();
    CHECK(before >= 1);
    board.hang(kVcs0Base);
    feed(*d, ref, 2, 3, &out);
    CHECK(h->pictures_failed() == 1);
    const size_t runs = engine.batches().size();
    const uint64_t run = h->session().pictures_run();
    feed(*d, ref, 3, 4, &out);
    CHECK(h->pictures_failed() == 2 && h->session().pictures_run() == run && engine.batches().size() == runs);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    feed(*d, ref, 4, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(h->pictures_decoded() + h->pictures_failed() == ref.formats.size() && h->pictures_failed() == 2);
    CHECK(out.frames.size() == ref.frame_bytes.size());
    // Intra pictures: the ones after the hung two are the CPU decoder's again.
    bool tail_same = out.frames.size() == ref.frame_bytes.size();
    for (size_t i = 4; tail_same && i < out.frames.size(); ++i) tail_same = out.frames[i] == ref.frame_bytes[i];
    CHECK(tail_same);
  }
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_suspend_resume() {
  FakeIntelSklBoard board(kKbl, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "hevc_intra", &ref));
  MediaModel model(engine, ref, kKbl);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklHevcDecoder* h = as_hevc(d.get());
    Output out;
    feed(*d, ref, 0, 2, &out);
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    feed(*d, ref, 2, 3, &out);
    CHECK(h->pictures_failed() == 1 && engine.batches().size() == runs);
    CHECK(instance->resume());
    feed(*d, ref, 3, ref.units.size(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(h->pictures_decoded() == ref.formats.size() - 1);
    CHECK(out.frames.size() == ref.frame_bytes.size());
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_stop_under_session() {
  FakeIntelSklBoard board(kSkl, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "hevc_ipp", &ref));
  MediaModel model(engine, ref, kSkl);
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 3, &out);
  CHECK(as_hevc(d.get())->pictures_decoded() >= 2);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  const uint64_t failed = as_hevc(d.get())->pictures_failed();
  feed(*d, ref, 3, 4, &out);
  CHECK(as_hevc(d.get())->pictures_failed() == failed + 1);
  d.reset();
  report(model, engine);
}

// Device memory failing at each allocation of the first pictures: that picture fails (grey), nothing leaks, and the stream goes on.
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
    CHECK(make_reference(board.arena(), "hevc_ipp", &ref));
    MediaModel model(engine, ref, kKbl);
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
      CHECK(d);
      if (!d) return;
      IntelSklHevcDecoder* h = as_hevc(d.get());
      Output out;
      board.arena().fail_after(fail_at, true);
      feed(*d, ref, 0, 2, &out);
      board.arena().clear_failures();
      feed(*d, ref, 2, 4, &out);
      CHECK(h->pictures_decoded() >= 1 && h->pictures_decoded() + h->pictures_failed() >= 2);
    }
    CHECK(board.arena().live_device_allocations() == live);
    CHECK(engine.errors() == 0);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged streams: every picture either reaches the engine or fails, nothing is read or written out of bounds (the sanitizers), and as
// many frames come out as from the CPU decoder given the same bytes.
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
  snprintf(path, sizeof path, "tests/data/%s.h265", name);
  ref.file = read_file(path);
  CHECK(!ref.file.empty());
  // Flip one bit in every slice NAL unit past its first bytes, and cut the stream short in its last picture.
  const std::vector<std::pair<size_t, size_t>> nals = nal_units(ref.file);
  uint32_t x = seed;
  for (const auto& n : nals) {
    if (!is_slice(ref.file, n) || n.second - n.first <= 12) continue;
    x = x * 1103515245u + 12345u;
    ref.file[n.first + 12 + (x >> 8) % (n.second - n.first - 12)] ^= uint8_t(1u << ((x >> 4) & 7));
  }
  ref.file.resize(ref.file.size() - (ref.file.size() - nals.back().first) / 2);
  make_reference_from(board.arena(), &ref, /*hashes=*/false);
  {
    MediaModel model(engine, ref, kKbl);
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(hevc_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out, /*must_accept=*/false);
    CHECK(out.frames.size() == ref.frame_bytes.size());
    IntelSklHevcDecoder* h = as_hevc(d.get());
    CHECK(h->pictures_decoded() + h->pictures_failed() <= ref.units.size());
    printf("  %s damaged: %llu on the engine, %llu failed, %zu frames\n", name, (unsigned long long)h->pictures_decoded(),
           (unsigned long long)h->pictures_failed(), out.frames.size());
  }
  CHECK(engine.errors() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_device();
  // Main: every part.
  test_stream(kSkl, "hevc_intra");
  test_stream(kSkl, "hevc_ipp");
  test_stream(kSkl, "hevc_bframes");
  test_stream(kKbl, "hevc_bframes");
  test_stream(kBxt, "hevc_bframes");
  test_stream(kGlk, "hevc_bframes");
  test_stream(kCfl, "hevc_ipp");
  test_stream(kSkl, "hevc_ctu64");
  test_stream(kKbl, "hevc_scaling");
  test_stream(kSkl, "hevc_oddsize");
  test_stream(kKbl, "hevc_wpp");
  test_stream(kSkl, "hevc_weighted");
  test_stream(kGlk, "hevc_weighted");
  test_stream(kSkl, "hevc_slices");
  test_stream(kBxt, "hevc_slices");
  test_stream(kKbl, "hevc_tools");
  test_stream(kSkl, "hevc_maxref");
  test_stream(kSkl, "hevc_qcif");
  test_stream(kKbl, "hevc_cra");
  test_stream(kSkl, "hevc_cip");
  test_stream(kKbl, "hevc_lossless");
  test_stream(kSklGt3, "hevc_highrate");
  // Main 10: every part but Skylake; on Skylake the CPU decoder keeps the stream.
  test_stream(kKbl, "hevc10_ipp");
  test_stream(kBxt, "hevc10_bframes");
  test_stream(kGlk, "hevc10_weighted");
  test_stream(kCfl, "hevc10_slices");
  test_stream(kKbl, "hevc10_intra");
  test_stream(kKbl, "hevc10_sao");
  test_stream(kBxt, "hevc10_pcm", true, /*hashed=*/false);
  test_stream(kKbl, "hevc10_scaling");
  test_stream(kGlk, "hevc10_wpp");
  test_stream(kKbl, "hevc10_oddsize");
  test_stream(kCfl, "hevc10_chromaqp");
  test_stream(kKbl, "hevc10_culossless");
  test_stream(kSkl, "hevc_still");
  test_stream(kSkl, "hevc_intra_filt");
  test_stream(kKbl, "hevc_cutree_off");
  test_stream(kSkl, "hevc10_ipp", /*on_engine=*/false);
  // Range extensions: always the CPU decoder's.
  test_stream(kKbl, "hevcrext_422_8", /*on_engine=*/false);
  test_stream(kKbl, "hevcrext_400_8", /*on_engine=*/false);
  test_stream(kKbl, "hevcrext_420_12", /*on_engine=*/false);
  test_stream(kKbl, "hevcrexttool_420_8", /*on_engine=*/false);
  test_cabac_status();
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  test_damaged("hevc_bframes", 1);
  test_damaged("hevc_slices", 2);
  test_damaged("hevc10_ipp", 3);
  if (g_failed) {
    printf("IntelSklHevcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklHevcTest: all passed\n");
  return 0;
}
