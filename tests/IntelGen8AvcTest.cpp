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

// The Gen8 H.264 decode session (IntelGen8AvcDecoder; docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.2, 13.5) on the whole GT of
// FakeIntelGen8Gpu.hpp, with a media model standing in for the MFX engine. For every batch on a video engine the model reads the
// commands in 13.1's order and checks them: the pipe mode (AVC, decode, long format, exactly one output enabled, the post-deblocking
// one when a slice filters), the Y-tiled surface (NV12, or monochrome for a 4:0:0 stream), the two output addresses the same, every
// address mapped in the GGTT, the row stores, the scaling lists (8x8 only with transform_8x8), the picture state, the phantom slice
// when the first slice does not start at macroblock 0, and per slice the direct-mode state, the reference lists, the weight tables,
// the slice state (positions, the next slice, the last flag) and the BSD object (its NAL unit after a start code in the bitstream
// buffer, the first macroblock inside it). Each reference list entry is resolved through the frame-store slots to an order count: the
// lists must be the CPU decoder's (H264Decoder's slice observer), slice for slice. The model "decodes" by painting the output surface
// with a signature of the picture's order counts (the top field's lines with the top count, the bottom field's with the bottom
// count), and checks that each reference surface holds the signature of the counts its slot is given. The session must hand out the
// CPU decoder's pictures, in its order, each with the signature of the picture with that time stamp.
//
// Also: an avcC record and length-prefixed packets, a reset, an engine error report (MFD_ERROR_STATUS stored by the 13.5 status
// store), a hung picture (grey, its dependants grey until the next IDR picture, the engine reset when the session goes), memory running
// out at every allocation, suspend and resume, shutdown with a live session, GT3's second engine and two sessions on two threads.
//
// This does not show that the real engine decodes anything: the model checks the commands the document gives.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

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

// An Annex B stream cut into access units: a slice with first_mb_in_slice 0 (its first header bit set), or parameter sets, SEI or a
// delimiter after a slice, starts one. Each unit then holds one picture (a frame or a field).
std::vector<std::pair<size_t, size_t>> split_access_units(const std::vector<uint8_t>& d) {
  std::vector<std::pair<size_t, size_t>> units;
  const auto start_at = [&](size_t k) { return k + 3 <= d.size() && d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1; };
  size_t begin = SIZE_MAX;
  bool slices = false;
  for (size_t i = 0; i + 3 < d.size(); ++i) {
    if (!start_at(i)) continue;
    const int type = d[i + 3] & 31;
    const bool slice = type == 1 || type == 5;
    const bool first = slice && i + 4 < d.size() && (d[i + 4] & 0x80) != 0;
    if (begin == SIZE_MAX) begin = i;
    if (slices && ((type >= 6 && type <= 9) || first)) {
      units.push_back({begin, i});
      begin = i;
      slices = false;
    }
    slices |= slice;
  }
  if (begin != SIZE_MAX) units.push_back({begin, d.size()});
  return units;
}

// What a picture's order count looks like painted on its surface, and back (3 * 171 = 1 mod 256).
uint8_t signature(int poc) { return static_cast<uint8_t>(poc * 3 + 60); }
int poc_of_signature(uint8_t y) { return static_cast<int8_t>(static_cast<uint8_t>((y - 60) * 171)); }

struct Output {
  std::vector<int64_t> pts;
  std::vector<std::pair<int, int>> signatures;   // the order counts painted in the first line of each field
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> chroma;                   // the first chroma sample of each picture
};

void take_frame(const VideoFrame& f, Output* out) {
  out->pts.push_back(f.pts_us);
  out->signatures.push_back({poc_of_signature(f.plane[0][0]), poc_of_signature(f.plane[0][f.stride[0]])});
  out->chroma.push_back(f.plane[1][0]);
  out->width = f.format.width;
  out->height = f.format.height;
}

void observe(void* context, const H264Decoder::SliceRefs& refs) { static_cast<std::vector<H264Decoder::SliceRefs>*>(context)->push_back(refs); }

// The CPU decoder's view of a stream.
struct Reference {
  std::vector<uint8_t> file;
  std::vector<std::pair<size_t, size_t>> units;
  std::vector<H264Decoder::SliceRefs> slices;
  std::vector<int> unit_poc;                // per access unit: the order count of its picture
  std::vector<int64_t> out_pts;
  uint32_t width = 0, height = 0;
  size_t pictures = 0;
  ConstByteView unit(size_t k) const { return ConstByteView(file.data() + units[k].first, units[k].second - units[k].first); }
};

bool make_reference(allocators::IAllocator& a, const char* path, Reference* ref) {
  ref->file = read_file(path);
  if (ref->file.empty()) return false;
  ref->units = split_access_units(ref->file);
  H264Decoder cpu(a);
  cpu.set_slice_observer(observe, &ref->slices);
  VideoFrame f;
  const auto take = [&] {
    while (cpu.receive(&f)) {
      ref->out_pts.push_back(f.pts_us);
      ref->width = f.format.width;
      ref->height = f.format.height;
    }
  };
  for (size_t k = 0; k < ref->units.size(); ++k) {
    take();
    const size_t before = ref->slices.size();
    if (!cpu.decode(ref->unit(k), int64_t(k) * 1000)) return false;
    ref->unit_poc.push_back(ref->slices.size() > before ? ref->slices[before].current_poc : INT32_MIN);
    take();
  }
  cpu.flush();
  take();
  for (const auto& s : ref->slices) ref->pictures += s.first_mb == 0;
  return !ref->out_pts.empty();
}

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) take_frame(f, out);
}

void feed_unit(IVideoDecoder& d, ConstByteView data, int64_t pts, Output* out) {
  VideoPacket p;
  p.data = data;
  p.pts_us = pts;
  SubmitResult r = d.submit(p);
  if (r == SubmitResult::Full) {
    drain(d, out);
    r = d.submit(p);
  }
  CHECK(r == SubmitResult::Accepted);
  drain(d, out);
}

void feed(IVideoDecoder& d, const Reference& ref, size_t first, size_t last, Output* out) {
  for (size_t k = first; k < last; ++k) feed_unit(d, ref.unit(k), int64_t(k) * 1000, out);
}

void decode_all(IVideoDecoder& d, const Reference& ref, Output* out) {
  feed(d, ref, 0, ref.units.size(), out);
  d.flush();
  drain(d, out);
}

// The session handed out the CPU decoder's pictures in its order, each painted for the picture of its access unit.
bool same_pictures(const Output& out, const Reference& ref) {
  if (out.pts != ref.out_pts || out.width != ref.width || out.height != ref.height) return false;
  for (size_t k = 0; k < out.pts.size(); ++k) {
    const size_t unit = static_cast<size_t>(out.pts[k] / 1000);
    if (unit >= ref.unit_poc.size()) return false;
    const int poc = ref.unit_poc[unit];
    // A frame: its smaller count is the picture's; a field pair: the field of the unit is one of the two.
    const auto [top, bottom] = out.signatures[k];
    if (poc != top && poc != bottom) {
      printf("  picture %zu (unit %zu): counts %d/%d painted, %d expected\n", k, unit, top, bottom, poc);
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------- the media model

struct SliceRecord {
  int type = 0, first_mb = 0, current_poc = 0;
  int count[2] = {0, 0};
  int poc[2][32] = {};
  bool long_term[2][32] = {};
};

class MediaModel {
 public:
  explicit MediaModel(FakeIntelGen8Gpu& gpu) : gpu_(gpu) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  std::atomic<int> hang_at{-1};          // the n-th picture of a context does not end
  std::atomic<int> error_at{-1};         // the n-th picture reports MFD_ERROR_STATUS 0x10
  std::atomic<uint32_t> pictures{0}, vcs1_pictures{0}, phantoms{0}, weight_tables{0}, qm_8x8{0}, mono{0}, fields{0}, mbaff{0};
  std::atomic<uint32_t> post_deblocking{0};
  bool check_content = true;             // the reference surfaces hold their slots' signatures (not for copied gap frames)
  bool flat_lists = true;                // every scaling list is flat (16)

  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }
  // The slices of the contexts that ran, in the order they were decoded, the newest context last.
  std::vector<SliceRecord> slices(size_t context_from_end = 0) {
    std::lock_guard<std::mutex> g(state_m_);
    if (order_.size() <= context_from_end) return {};
    return records_[order_[order_.size() - 1 - context_from_end]];
  }

 private:
  struct Batch {
    bool mode_ok = false, surface_ok = false, post = false, mono_surface = false;
    uint32_t pitch = 0, cb_rows = 0, width = 0, height = 0;
    uint64_t output = 0, refs[16] = {}, bitstream = 0, bitstream_end = 0;
    bool row_stores = false;
    bool qm[4] = {};
    bool flat = true;
    uint32_t img_dw2 = 0, img_dw3 = 0, img_dw4 = 0;
    uint64_t dmv_refs[16] = {}, dmv_current = 0;
    int32_t poc[16][2] = {}, current_poc[2] = {};
    bool direct_seen = false;
    uint8_t entries[2][32];
    bool list_seen[2] = {};
    bool weights_seen[2] = {};
    uint32_t slice_dw[11] = {};
    bool slice_seen = false;
    uint32_t real_slices = 0;
    bool phantom = false, any_filter = false;
    uint32_t index = 0;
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
  uint8_t* pixel(const Batch& b, uint64_t surface, uint32_t x, uint32_t row) {
    return gpu_.gtt.host(surface + intel_mfx::y_tile_offset(b.pitch, x, row));
  }

  bool command(uint32_t engine, uint64_t at, uint32_t n) {
    if (engine != 1 && engine != 2) {
      problem("MFX command on a non-video engine");
      return true;
    }
    const uint64_t lrca = gpu_.engine(static_cast<Gen8Engine>(engine))->lrcas.back();
    std::lock_guard<std::mutex> g(state_m_);
    if (records_.find(lrca) == records_.end()) order_.push_back(lrca);
    std::vector<SliceRecord>& records = records_[lrca];
    Batch& b = batches_[lrca];
    const uint32_t dw0 = dword(at, 0);
    switch (dw0) {
      case intel_gen8::cmd::kMfxPipeModeSelect: {
        const uint32_t index = cursor_[lrca];
        b = Batch{};
        memset(b.entries, 0xff, sizeof b.entries);
        b.index = index;
        const uint32_t dw1 = dword(at, 1);
        const bool pre = (dw1 >> 8) & 1, post = (dw1 >> 9) & 1;
        b.mode_ok = (dw1 & 0x1fu) == 2 && (dw1 & (1u << 17)) && ((dw1 >> 15) & 3) == 0 && pre != post;
        b.post = post;
        if (!b.mode_ok) problem("pipe mode " + FakeIntelGen8Gpu::hex(dw1));
        if (int(index) == hang_at.load()) return false;
        return true;
      }
      case intel_gen8::cmd::kMfxSurfaceState: {
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b.height = (dw2 >> 18) + 1;
        b.width = ((dw2 >> 4) & 0x3FFF) + 1;
        b.pitch = ((dw3 >> 3) & 0x1FFFF) + 1;
        b.cb_rows = dword(at, 4);
        const uint32_t format = dw3 >> 28;
        b.mono_surface = format == 12;
        b.surface_ok = (format == 4 || format == 12) && (dw3 & (1u << 27)) && (dw3 & 3u) == 3u && b.pitch % 128 == 0 && b.cb_rows % 32 == 0;
        if (!b.surface_ok) problem("surface " + FakeIntelGen8Gpu::hex(dw3));
        return true;
      }
      case intel_gen8::cmd::kMfxPipeBufAddrState: {
        b.output = address(at, 1);
        if (address(at, 4) != b.output) problem("the two outputs differ");
        b.row_stores = mapped(address(at, 13)) && mapped(address(at, 16));
        for (uint32_t r = 0; r < 16; ++r) b.refs[r] = address(at, 19 + 2 * r);
        return true;
      }
      case intel_gen8::cmd::kMfxIndObjBaseAddrState: b.bitstream = address(at, 1); b.bitstream_end = address(at, 4); return true;
      case intel_gen8::cmd::kMfxBspBufBaseAddrState: b.row_stores = b.row_stores && mapped(address(at, 1)) && mapped(address(at, 4)); return true;
      case intel_gen8::cmd::kMfxQmState: {
        const uint32_t type = dword(at, 1);
        if (type > 3) {
          problem("QM type");
          return true;
        }
        b.qm[type] = true;
        const uint32_t bytes = type < 2 ? 48 : 64;
        for (uint32_t i = 0; i < bytes; ++i) b.flat &= ((dword(at, 2 + i / 4) >> (8 * (i % 4))) & 0xff) == 16;
        return true;
      }
      case intel_gen8::cmd::kMfdAvcPicidState:
        if (dword(at, 1) != 0) problem("picture ID remapping off");
        return true;
      case intel_gen8::cmd::kMfxAvcImgState: b.img_dw2 = dword(at, 2); b.img_dw3 = dword(at, 3); b.img_dw4 = dword(at, 4); return true;
      case intel_gen8::cmd::kMfxAvcDirectmodeState:
        for (uint32_t k = 0; k < 16; ++k) {
          b.dmv_refs[k] = address(at, 1 + 2 * k);
          b.poc[k][0] = int32_t(dword(at, 37 + 2 * k));
          b.poc[k][1] = int32_t(dword(at, 38 + 2 * k));
        }
        b.dmv_current = address(at, 34);
        b.current_poc[0] = int32_t(dword(at, 69));
        b.current_poc[1] = int32_t(dword(at, 70));
        b.direct_seen = true;
        return true;
      case intel_gen8::cmd::kMfxAvcRefIdxState: {
        const uint32_t list = dword(at, 1);
        if (list > 1) {
          problem("reference list number");
          return true;
        }
        for (uint32_t k = 0; k < 32; ++k) b.entries[list][k] = uint8_t(dword(at, 2 + k / 4) >> (8 * (k % 4)));
        b.list_seen[list] = true;
        return true;
      }
      case intel_gen8::cmd::kMfxAvcWeightoffsetState: {
        const uint32_t list = dword(at, 1);
        if (list > 1) problem("weight table number");
        else b.weights_seen[list] = true;
        ++weight_tables;
        return true;
      }
      case intel_gen8::cmd::kMfxAvcSliceState:
        for (uint32_t i = 0; i < 11; ++i) b.slice_dw[i] = dword(at, i);
        b.slice_seen = true;
        return true;
      case intel_gen8::cmd::kMfdAvcBsdObject: return slice(engine, lrca, b, records, at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  bool slice(uint32_t engine, uint64_t lrca, Batch& b, std::vector<SliceRecord>& records, uint64_t at) {
    const uint32_t size = dword(at, 1), offset = dword(at, 2), dw4 = dword(at, 4);
    const uint32_t width_mbs = (b.img_dw2 & 0xffff) + 1, rows = (b.img_dw2 >> 16) + 1;
    const uint32_t structure = (b.img_dw3 >> 8) & 3;
    const bool field = (b.img_dw4 & 1) != 0, mbaff_frame = (b.img_dw4 & 2) != 0;
    if (!b.slice_seen) problem("BSD object without a slice state");
    b.slice_seen = false;
    if (size == 0) {
      // The phantom slice (13.2): before any real slice, covering macroblock 0 up to the first slice.
      if (b.real_slices != 0 || b.phantom || (b.slice_dw[4] & 0xffff) != 0 || b.slice_dw[5] == 0) problem("phantom slice");
      b.phantom = true;
      ++phantoms;
      return true;
    }
    if (!b.direct_seen) problem("slice without direct-mode state");
    SliceRecord r;
    r.type = int(b.slice_dw[1]);
    r.count[0] = int((b.slice_dw[2] >> 16) & 0xff);
    r.count[1] = int((b.slice_dw[2] >> 24) & 0xff);
    r.first_mb = int(b.slice_dw[4] & 0xffff);
    const uint32_t first_row = b.slice_dw[4] >> 24, first_column = (b.slice_dw[4] >> 16) & 0xff;
    const uint32_t units_per_row = width_mbs;
    if (first_column != uint32_t(r.first_mb) % units_per_row || first_row != (uint32_t(r.first_mb) / units_per_row) << (mbaff_frame ? 1 : 0))
      problem("slice position");
    if (b.real_slices == 0 && r.first_mb != 0 && !b.phantom) problem("no phantom slice before a picture that starts late");
    // Structure: 0 frame, 1 top field, 3 bottom field; the field flag and the field's rows with it.
    if ((structure == 0) == field || structure == 2) problem("picture structure");
    r.current_poc = structure == 1 ? b.current_poc[0] : structure == 3 ? b.current_poc[1] : std::min(b.current_poc[0], b.current_poc[1]);
    const bool last = (dw4 & (1u << 3)) != 0;
    const bool next_is_end = (b.slice_dw[5] >> 16) == rows && (b.slice_dw[5] & 0xffff) == 0;
    if (last != next_is_end || last != ((b.slice_dw[6] >> 19) & 1)) problem("last slice flags");
    if (r.type < 0 || r.type > 2) problem("slice type");
    const bool uses[2] = {r.type != 2, r.type == 1};
    for (int l = 0; l < 2; ++l) {
      if (uses[l] != b.list_seen[l]) problem("reference lists sent for the slice type");
      if (!uses[l]) {
        r.count[l] = 0;
        continue;
      }
      for (int k = 0; k < r.count[l]; ++k) {
        const uint8_t e = b.entries[l][k];
        if (e == 0xff) {
          problem("empty entry in a used reference list");
          continue;
        }
        const uint32_t fs = (e >> 1) & 15;
        const bool frame = (e >> 5) & 1, bottom = e & 1;
        if (frame == field) problem("frame entry in a field picture or field entry in a frame");
        r.long_term[l][k] = (e >> 6) & 1;
        r.poc[l][k] = frame ? std::min(b.poc[fs][0], b.poc[fs][1]) : b.poc[fs][bottom];
        if (!mapped(b.refs[fs]) || !mapped(b.dmv_refs[fs])) problem("reference slot not mapped");
        else if (check_content) {
          // The slot's surface holds the picture whose counts the slot carries (the fields it refers to).
          for (uint32_t parity = 0; parity < 2; ++parity) {
            if (!frame && parity != uint32_t(bottom)) continue;
            const uint8_t* p = pixel(b, b.refs[fs], 0, parity);
            if (!p || poc_of_signature(*p) != b.poc[fs][parity]) problem("reference surface holds another picture");
          }
        }
      }
    }
    // The explicit weight tables go with weighted prediction of the picture (13.2 step 3).
    const bool weighted_pred = (b.img_dw3 >> 12) & 1;
    const uint32_t bipred = (b.img_dw3 >> 10) & 3;
    const bool want0 = (r.type == 0 && weighted_pred) || (r.type == 1 && bipred == 1), want1 = r.type == 1 && bipred == 1;
    if (b.weights_seen[0] != want0 || b.weights_seen[1] != want1) problem("weight tables");
    // The slice's NAL unit in the bitstream buffer: after a start code, a slice NAL header, the first macroblock inside it.
    const uint8_t* nal = gpu_.gtt.host(b.bitstream + offset);
    const uint8_t* sc = offset >= 3 ? gpu_.gtt.host(b.bitstream + offset - 3) : nullptr;
    // Before it: a start code (Annex B), or its 4-byte length (length-prefixed packets after an avcC record).
    const uint8_t* len = offset >= 4 ? gpu_.gtt.host(b.bitstream + offset - 4) : nullptr;
    const bool start_code = sc && sc[0] == 0 && sc[1] == 0 && sc[2] == 1;
    const bool length = len && ((uint32_t{len[0]} << 24) | (uint32_t{len[1]} << 16) | (uint32_t{len[2]} << 8) | len[3]) == size;
    if (!nal || !(start_code || length) || ((nal[0] & 31) != 1 && (nal[0] & 31) != 5)) problem("slice NAL unit");
    if (b.bitstream + offset + size > b.bitstream_end) problem("slice beyond the bitstream bound");
    const uint32_t mb_byte = dw4 >> 16, mb_bit = dw4 & 7;
    if (mb_byte * 8 + mb_bit <= 8 || mb_byte >= size || !(dw4 & (1u << 7))) problem("first macroblock offset");
    if ((b.img_dw4 >> 7) & 1 && mb_bit != 0) problem("CABAC slice data not on a byte");
    b.any_filter |= ((b.slice_dw[3] >> 27) & 3) != 1;
    memset(b.entries, 0xff, sizeof b.entries);
    b.list_seen[0] = b.list_seen[1] = false;
    b.weights_seen[0] = b.weights_seen[1] = false;
    b.direct_seen = false;
    ++b.real_slices;
    records.push_back(r);
    if (!last) return true;
    return picture_end(engine, lrca, b, width_mbs, rows, structure);
  }

  bool picture_end(uint32_t engine, uint64_t lrca, Batch& b, uint32_t width_mbs, uint32_t rows, uint32_t structure) {
    ++cursor_[lrca];
    ++pictures;
    if (engine == 2) ++vcs1_pictures;
    if (structure != 0) ++fields;
    if (b.img_dw4 & 2) ++mbaff;
    if (b.qm[2] || b.qm[3]) ++qm_8x8;
    const bool transform_8x8 = (b.img_dw4 >> 3) & 1;
    if (!b.qm[0] || !b.qm[1] || b.qm[2] != transform_8x8 || b.qm[3] != transform_8x8) problem("scaling lists sent");
    if (b.flat != flat_lists) problem(flat_lists ? "scaling lists not flat" : "flat scaling lists in a stream that codes some");
    if (b.post != b.any_filter) problem("output choice (pre or post deblocking)");
    const uint32_t chroma_format = (b.img_dw4 >> 10) & 3;
    if (b.mono_surface != (chroma_format == 0)) problem("surface format and chroma format");
    if (b.mono_surface) ++mono;
    const uint32_t frame_rows = structure == 0 ? rows : rows * 2;
    if (!b.mode_ok || !b.surface_ok || !mapped(b.output) || !mapped(b.dmv_current) || !mapped(b.bitstream) || !b.row_stores)
      problem("picture state incomplete");
    if (b.width != width_mbs * 16 || b.height != frame_rows * 16) problem("surface size");
    if (((b.img_dw2 & 0xffff) + 1) * ((b.img_dw2 >> 16) + 1) != 0 && structure != 0 && !(b.img_dw4 & 1)) problem("field flag");
    for (uint32_t r = 0; r < 16; ++r)
      if (!mapped(b.refs[r]) || !mapped(b.dmv_refs[r])) problem("reference slot not mapped");
    // "Decode": the lines of the picture's fields get their order counts' signatures; the chroma lines mid-grey (none for monochrome).
    const uint32_t height = frame_rows * 16, width = width_mbs * 16;
    for (uint32_t row = 0; row < height; ++row) {
      const uint32_t parity = row & 1;
      if ((structure == 1 && parity != 0) || (structure == 3 && parity != 1)) continue;
      const uint8_t value = signature(b.current_poc[parity]);
      for (uint32_t x = 0; x < width; x += 16) {
        uint8_t* p = pixel(b, b.output, x, row);
        if (!p) {
          problem("surface not mapped");
          return true;
        }
        memset(p, value, 16);
      }
    }
    if (!b.mono_surface)
      for (uint32_t row = 0; row < height / 2; ++row)
        for (uint32_t x = 0; x < width; x += 16) {
          uint8_t* p = pixel(b, b.output, x, b.cb_rows + row);
          if (!p) {
            problem("chroma not mapped");
            return true;
          }
          memset(p, 128, 16);
        }
    // 13.5: the decode status the batch stores next.
    gpu_.regs.poke(0x12000 + 0x800, int(b.index) == error_at.load() ? 0x10u : 0u);
    gpu_.regs.poke(0x1c000 + 0x800, 0u);
    return true;
  }

  FakeIntelGen8Gpu& gpu_;
  std::mutex m_, state_m_;
  std::vector<std::string> problems_;
  std::map<uint64_t, Batch> batches_;                       // per context
  std::map<uint64_t, uint32_t> cursor_;                     // per context: pictures decoded
  std::map<uint64_t, std::vector<SliceRecord>> records_;    // per context
  std::vector<uint64_t> order_;
};

bool same_slices(const std::vector<SliceRecord>& hw, const std::vector<H264Decoder::SliceRefs>& sw) {
  if (hw.size() != sw.size()) {
    printf("  %zu slices on the engine, %zu in the CPU decoder\n", hw.size(), sw.size());
    return false;
  }
  for (size_t s = 0; s < hw.size(); ++s) {
    const SliceRecord& h = hw[s];
    const H264Decoder::SliceRefs& c = sw[s];
    bool same = h.type == c.slice_type && h.first_mb == c.first_mb && h.current_poc == c.current_poc && h.count[0] == c.count[0] &&
                h.count[1] == c.count[1];
    for (int l = 0; l < 2 && same; ++l)
      for (int k = 0; k < h.count[l]; ++k) same = same && h.poc[l][k] == c.poc[l][k] && h.long_term[l][k] == c.long_term[l][k];
    if (!same) {
      printf("  slice %zu differs (type %d/%d, mb %d/%d, poc %d/%d, counts %d,%d/%d,%d)\n", s, h.type, c.slice_type, h.first_mb, c.first_mb,
             h.current_poc, c.current_poc, h.count[0], h.count[1], c.count[0], c.count[1]);
      return false;
    }
  }
  return true;
}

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

DecoderConfig avc_config() {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  return c;
}

IntelGen8AvcDecoder* as_avc(UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen8AvcDecoder*>(d.get()); }

// ---------------------------------------------------------------- tests

struct StreamExpect {
  bool fields = false, mbaff = false, mono = false, lists = false, content = true;
};

// A whole stream through the session matches the CPU decoder slice for slice and picture for picture; memory is given back.
void test_stream(uint16_t id, const char* path, StreamExpect expect) {
  printf("  %s\n", path);
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, path, &ref));
  if (ref.out_pts.empty()) return;
  MediaModel model(b.gpu);
  model.check_content = expect.content;
  model.flat_lists = !expect.lists;
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    IntelGen8AvcDecoder* s = as_avc(d);
    CHECK(same_pictures(out, ref));
    CHECK(same_slices(model.slices(), ref.slices));
    CHECK(s->pictures_decoded() == ref.pictures && s->pictures_failed() == 0 && s->error_reports() == 0);
    CHECK(model.pictures.load() == ref.pictures);
    CHECK((model.fields.load() != 0) == expect.fields && (model.mbaff.load() != 0) == expect.mbaff);
    CHECK((model.mono.load() != 0) == expect.mono);
    for (uint8_t c : out.chroma) CHECK(c == 128);
    const VideoCodecStatistics st = d->statistics();
    CHECK(st.frames == ref.out_pts.size() && st.packets == ref.units.size() && st.errors == 0);
    CHECK(d->output_format().width == ref.width && d->output_format().height == ref.height && d->output_format().pixel_format == PixelFormat::I420);
    for (const std::string& p : model.problems()) printf("  model (%s): %s\n", path, p.c_str());
    CHECK(model.problems().empty());
    printf("    %zu pictures, %u phantom slices, %u weight tables, %u with 8x8 lists\n", ref.pictures, model.phantoms.load(),
           model.weight_tables.load(), model.qm_8x8.load());
    // A reset (a seek) and the stream again: the same pictures.
    d->reset();
    Output again;
    decode_all(*d, ref, &again);
    CHECK(same_pictures(again, ref));
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
}

// The parameter sets out of an avcC record (ISO 14496-15) and the packets length-prefixed: the same pictures. A bad record is refused.
void test_avcc() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_cavlc.h264", &ref));
  MediaModel model(b.gpu);
  // The NAL units of the stream; SPS and PPS go into the record, the rest into length-prefixed packets.
  std::vector<uint8_t> sps, pps;
  std::vector<std::vector<uint8_t>> packets;
  for (size_t k = 0; k < ref.units.size(); ++k) {
    const ConstByteView u = ref.unit(k);
    std::vector<uint8_t> packet;
    size_t i = 0;
    while (i + 3 <= u.size()) {
      if (!(u[i] == 0 && u[i + 1] == 0 && u[i + 2] == 1)) {
        ++i;
        continue;
      }
      size_t j = i + 3;
      while (j + 3 <= u.size() && !(u[j] == 0 && u[j + 1] == 0 && (u[j + 2] == 1 || (u[j + 2] == 0 && j + 3 < u.size() && u[j + 3] == 1)))) ++j;
      if (j + 3 > u.size()) j = u.size();
      const std::vector<uint8_t> nal(u.data() + i + 3, u.data() + j);
      const int type = nal.empty() ? 0 : nal[0] & 31;
      if (type == 7 && sps.empty()) sps = nal;
      else if (type == 8 && pps.empty()) pps = nal;
      else if (type != 7 && type != 8) {
        const uint32_t n = uint32_t(nal.size());
        const uint8_t length[4] = {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)};
        packet.insert(packet.end(), length, length + 4);
        packet.insert(packet.end(), nal.begin(), nal.end());
      }
      i = j;
    }
    packets.push_back(packet);
  }
  CHECK(sps.size() > 3 && !pps.empty());
  std::vector<uint8_t> record = {1, sps[1], sps[2], sps[3], 0xff, 0xe1, uint8_t(sps.size() >> 8), uint8_t(sps.size())};
  record.insert(record.end(), sps.begin(), sps.end());
  record.push_back(1);
  record.push_back(uint8_t(pps.size() >> 8));
  record.push_back(uint8_t(pps.size()));
  record.insert(record.end(), pps.begin(), pps.end());
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  DecoderConfig config = avc_config();
  config.codec_config = ConstByteView(record.data(), record.size());
  UniquePointer<IVideoDecoder> d = device.create_decoder(config);
  CHECK(d);
  if (!d) return;
  Output out;
  for (size_t k = 0; k < packets.size(); ++k) feed_unit(*d, ConstByteView(packets[k].data(), packets[k].size()), int64_t(k) * 1000, &out);
  d->flush();
  drain(*d, &out);
  CHECK(same_pictures(out, ref) && d->statistics().errors == 0);
  for (const std::string& p : model.problems()) printf("  model (avcC): %s\n", p.c_str());
  CHECK(model.problems().empty());
  // A record that is not one.
  const uint8_t junk[8] = {9, 9, 9, 9, 9, 9, 9, 9};
  DecoderConfig bad = avc_config();
  bad.codec_config = ConstByteView(junk, sizeof junk);
  CHECK(!device.create_decoder(bad) && device.live_sessions() == 1);
  // An output format that does not exist.
  DecoderConfig odd = avc_config();
  odd.output = static_cast<PixelFormat>(0xee);
  CHECK(!device.create_decoder(odd));
}

// A picture whose first slice is lost: the engine gets the phantom slice of 13.2 for the macroblocks up to the first slice it has, and
// the picture decodes.
void test_phantom_slice() {
  const char* candidates[] = {"tests/data/h264_cavlc.h264", "tests/data/h264_bframes.h264", "tests/data/h264_noise.h264",
                              "tests/data/h264_ltr.h264", "tests/data/h264_dxva_pyramid.h264", "tests/data/h264_mbaff_cabac.h264",
                              "tests/data/h264_fields_mmco.h264"};
  for (const char* path : candidates) {
    std::vector<uint8_t> file = read_file(path);
    const auto units = split_access_units(file);
    // A unit after the first with two slices or more: its first slice NAL unit cut out.
    for (size_t k = 1; k < units.size(); ++k) {
      std::vector<std::pair<size_t, size_t>> nals;
      for (size_t i = units[k].first; i + 3 < units[k].second; ++i)
        if (file[i] == 0 && file[i + 1] == 0 && file[i + 2] == 1) {
          if (!nals.empty()) nals.back().second = i;
          nals.push_back({i, units[k].second});
        }
      std::vector<size_t> slice_nals;
      for (size_t n = 0; n < nals.size(); ++n) {
        const int type = file[nals[n].first + 3] & 31;
        if (type == 1 || type == 5) slice_nals.push_back(n);
      }
      if (slice_nals.size() < 2) continue;
      printf("  %s: unit %zu loses its first slice\n", path, k);
      std::vector<uint8_t> cut(file.begin(), file.begin() + long(nals[slice_nals[0]].first));
      cut.insert(cut.end(), file.begin() + long(nals[slice_nals[0]].second), file.end());
      Board b(0x1616);
      CHECK(b.ok);
      if (!b.ok) return;
      MediaModel model(b.gpu);
      IntelGen8VideoDevice device(b.arena, *b.gt);
      CHECK(device.initialize());
      UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
      CHECK(d);
      if (!d) return;
      Output out;
      // The same units, the damaged one shorter.
      const size_t removed = nals[slice_nals[0]].second - nals[slice_nals[0]].first;
      for (size_t u = 0; u < units.size(); ++u) {
        const size_t begin = units[u].first - (u > k ? removed : 0);
        const size_t end = units[u].second - (u >= k ? removed : 0);
        feed_unit(*d, ConstByteView(cut.data() + begin, end - begin), int64_t(u) * 1000, &out);
      }
      d->flush();
      drain(*d, &out);
      CHECK(model.phantoms.load() == 1);
      CHECK(as_avc(d)->pictures_failed() == 0 && as_avc(d)->pictures_decoded() == model.pictures.load());
      for (const std::string& p : model.problems()) printf("  model (phantom): %s\n", p.c_str());
      CHECK(model.problems().empty());
      return;
    }
  }
  printf("  no stream with several slices in a picture\n");
  CHECK(false);
}

// Two streams of different sizes one after the other: the pictures of the first all come out before the buffers of the second size are
// made (submit says Full until they have), then the second's.
void test_size_change() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference first, second;
  CHECK(make_reference(b.arena, "tests/data/h264_bframes.h264", &first));
  CHECK(make_reference(b.arena, "tests/data/h264_mbaff_cavlc.h264", &second));
  CHECK(first.width != second.width || first.height != second.height);
  MediaModel model(b.gpu);
  model.check_content = false;   // (the first stream's surfaces are gone)
  const uint64_t device_before = b.arena.live_device_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    Output out;
    feed(*d, first, 0, first.units.size(), &out);
    const int64_t offset = int64_t(first.units.size()) * 1000;
    for (size_t k = 0; k < second.units.size(); ++k) feed_unit(*d, second.unit(k), offset + int64_t(k) * 1000, &out);
    d->flush();
    drain(*d, &out);
    Output a, c;
    for (size_t k = 0; k < out.pts.size(); ++k) {
      Output& part = out.pts[k] < offset ? a : c;
      part.pts.push_back(out.pts[k] < offset ? out.pts[k] : out.pts[k] - offset);
      part.signatures.push_back(out.signatures[k]);
    }
    a.width = first.width;
    a.height = first.height;
    c.width = out.width;
    c.height = out.height;
    CHECK(same_pictures(a, first) && same_pictures(c, second));
    CHECK(d->output_format().width == second.width && as_avc(d)->pictures_failed() == 0 && d->statistics().errors == 0);
    CHECK(model.problems().empty());
  }
  CHECK(b.arena.live_device_allocations() == device_before);
}

// GT3: the second session goes to VCS1, the third back to VCS0; both decode.
void test_second_engine() {
  Board b(0x162b);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_bframes.h264", &ref));
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize() && strstr(device.engine_summary(), "H.264") != nullptr);
  UniquePointer<IVideoDecoder> first = device.create_decoder(avc_config());
  UniquePointer<IVideoDecoder> second = device.create_decoder(avc_config());
  UniquePointer<IVideoDecoder> third = device.create_decoder(avc_config());
  CHECK(first && second && third);
  if (!first || !second || !third) return;
  CHECK(as_avc(first)->engine() == Gen8Engine::Vcs0 && as_avc(second)->engine() == Gen8Engine::Vcs1 && as_avc(third)->engine() == Gen8Engine::Vcs0);
  Output a, c;
  decode_all(*second, ref, &a);
  CHECK(same_slices(model.slices(), ref.slices));
  decode_all(*first, ref, &c);
  CHECK(same_slices(model.slices(), ref.slices));
  CHECK(same_pictures(a, ref) && same_pictures(c, ref));
  CHECK(model.vcs1_pictures.load() == ref.pictures);
  CHECK(model.problems().empty());
  CHECK(b.gpu.violations_copy().empty());
}

// MFD_ERROR_STATUS not 0 after a picture: counted as an error, the (concealed) picture kept.
void test_error_report() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_bframes.h264", &ref));
  MediaModel model(b.gpu);
  model.error_at = 2;
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref, &out);
  CHECK(same_pictures(out, ref));
  CHECK(as_avc(d)->error_reports() == 1 && as_avc(d)->last_error_status() == 0x10 && d->statistics().errors == 1);
  CHECK(as_avc(d)->pictures_failed() == 0);
}

// A picture that never ends: the wait gives up, the picture comes out grey and so do the pictures that refer to it; destroying the
// session resets the engine; a new session decodes the stream.
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_cavlc.h264", &ref));
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  {
    MediaModel model(b.gpu);
    model.hang_at = 1;
    UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(as_avc(d)->pictures_failed() >= 1 && d->statistics().errors >= 1);
    CHECK(as_avc(d)->pictures_decoded() >= 1);
    // The CPU decoder's pictures in its order all the same; the ones that failed mid-grey.
    CHECK(out.pts == ref.out_pts);
    size_t grey = 0;
    for (const auto& s : out.signatures) grey += s.first == poc_of_signature(128) && s.second == poc_of_signature(128);
    CHECK(grey >= 1);
  }
  CHECK(b.gpu.engine_resets >= 1);   // the hung context's destruction reset VCS0
  MediaModel model(b.gpu);
  UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref, &out);
  CHECK(same_pictures(out, ref) && as_avc(d)->pictures_failed() == 0);
  CHECK(model.problems().empty());
}

// Memory running out at the n-th allocation of a session: the session either cannot be made or its pictures fail without leaking
// anything; with memory back a session decodes the stream.
void test_out_of_memory() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_intra.h264", &ref));
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 400 && !completed; ++n) {
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
      if (d) {
        Output out;
        for (size_t k = 0; k < ref.units.size(); ++k) {
          VideoPacket p;
          p.data = ref.unit(k);
          p.pts_us = int64_t(k) * 1000;
          if (d->submit(p) == SubmitResult::Full) {
            drain(*d, &out);
            (void)d->submit(p);
          }
          drain(*d, &out);
        }
        d->flush();
        drain(*d, &out);
        completed = as_avc(d)->pictures_failed() == 0 && d->statistics().errors == 0 && same_pictures(out, ref);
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

// Suspended: pictures are refused (grey, counted); after resume the stream decodes again, its pictures grey only while they refer to
// one that was refused.
void test_suspend() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_intra.h264", &ref));
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 2, &out);
  CHECK(as_avc(d)->pictures_failed() == 0);
  device.suspend();
  CHECK(!device.open() && b.gt->suspend() == MemStatus::Ok);
  const uint64_t decoded = as_avc(d)->pictures_decoded();
  const uint32_t engine_pictures = model.pictures.load();
  feed(*d, ref, 2, 3, &out);
  CHECK(as_avc(d)->pictures_decoded() == decoded && model.pictures.load() == engine_pictures && as_avc(d)->pictures_failed() == 1);
  CHECK(b.gt->resume() == MemStatus::Ok);
  device.resume();
  CHECK(device.open());
  feed(*d, ref, 3, ref.units.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(as_avc(d)->pictures_decoded() == decoded + (ref.pictures - 3) && as_avc(d)->pictures_failed() == 1);
  CHECK(out.pts == ref.out_pts);
}

// Shutdown with a live session: its memory goes back at once; the session (which outlives the device) decodes nothing more on the
// engine and hands out grey pictures.
void test_shutdown_with_sessions() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "tests/data/h264_bframes.h264", &ref));
  MediaModel model(b.gpu);
  const uint64_t device_before = b.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d;
  Output out;
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    d = device.create_decoder(avc_config());
    CHECK(d);
    if (!d) return;
    feed(*d, ref, 0, 3, &out);
    CHECK(as_avc(d)->pictures_decoded() == 3);
    CHECK(b.arena.live_device_allocations() > device_before);
    device.shutdown();
    CHECK(b.arena.live_device_allocations() == device_before && device.live_sessions() == 1);
  }
  feed(*d, ref, 3, ref.units.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(as_avc(d)->pictures_decoded() == 3 && as_avc(d)->pictures_failed() == ref.pictures - 3);
  CHECK(out.pts == ref.out_pts);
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
  CHECK(make_reference(b.arena, "tests/data/h264_bframes.h264", &ref));
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  Output outputs[2];
  std::atomic<bool> done{false};
  std::atomic<int> made{0};
  auto worker = [&](int k) {
    UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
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
      UniquePointer<IVideoDecoder> d = device.create_decoder(avc_config());
      if (d) ++made;
      std::this_thread::yield();
    }
  });
  std::thread a(worker, 0), c(worker, 1);
  a.join();
  c.join();
  done = true;
  churn.join();
  CHECK(same_pictures(outputs[0], ref) && same_pictures(outputs[1], ref));
  CHECK(made.load() > 0 && device.live_sessions() == 0);
  CHECK(model.pictures.load() == 4 * ref.pictures);
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_stream(0x1616, "tests/data/h264_cavlc.h264", {});
  test_stream(0x1616, "tests/data/h264_bframes.h264", {});
  test_stream(0x22b0, "tests/data/h264_intra.h264", {});
  test_stream(0x1616, "tests/data/h264_cqm.h264", {false, false, false, true, true});
  test_stream(0x1616, "tests/data/h264_ltr.h264", {});
  test_stream(0x1616, "tests/data/h264_dxva_pyramid.h264", {});
  test_stream(0x1616, "tests/data/h264_dxva_poc1.h264", {});
  test_stream(0x22b0, "tests/data/h264_dxva_poc2.h264", {});
  test_stream(0x1616, "tests/data/h264_dxva_gaps.h264", {false, false, false, false, false});
  test_stream(0x1616, "tests/data/h264_fields_cavlc.h264", {true, false, false, false, true});
  test_stream(0x1616, "tests/data/h264_fields_mmco.h264", {true, false, false, false, true});
  test_stream(0x22b0, "tests/data/h264_picaff_cabac.h264", {true, false, false, false, true});
  test_stream(0x1616, "tests/data/h264_mbaff_cabac.h264", {false, true, false, false, true});
  test_stream(0x1616, "tests/data/h264_mbaff_cavlc.h264", {false, true, false, false, true});
  test_stream(0x1616, "tests/data/h264_paff_mbaff_cabac.h264", {true, true, false, false, true});
  test_stream(0x1616, "tests/data/h264_mono_cabac.h264", {false, false, true, true, true});
  test_stream(0x22b0, "tests/data/h264_mono_cavlc.h264", {false, false, true, true, true});
  test_stream(0x1616, "tests/data/h264_pcm_cabac.h264", {});
  test_stream(0x1616, "tests/data/h264_noise.h264", {});
  test_avcc();
  test_phantom_slice();
  test_size_change();
  test_second_engine();
  test_error_report();
  test_hang();
  test_out_of_memory();
  test_suspend();
  test_shutdown_with_sessions();
  test_threads();
  if (g_failed) {
    printf("IntelGen8AvcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8AvcTest: all passed\n");
  return 0;
}
