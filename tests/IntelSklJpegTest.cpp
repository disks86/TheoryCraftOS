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

// JPEG decoding on the video engines of a Gen9 GT (IntelSklJpegDecoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion 1,
// 2.1, 2.2 and 5, the JPEG commands of the Commands companion) on the board model of tests/FakeIntelSklBoard.hpp with the video command
// streamer of tests/FakeIntelSklMedia.hpp. A media model plays the MFX engine. For every batch it checks the order of Media 2.2 (the
// H.264 workaround first: steps 1-10 of 2.1 on a 16 x 16 surface with the built-in slice, then the JPEG commands), every address mapped
// and large enough, the surface state (planar, Y-tiled, the plane offsets), the picture state, the matrices, the Huffman tables, and each
// scan's bitstream object (its bytes, MCU count, components, interleaving, restart interval). Then it puts the commands back together into
// a JPEG file of its own (the frame from the picture state, DQT from the matrices, DHT from the tables, a DRI and an SOS per scan with the
// scan's bytes) and decodes that with the CPU decoder: it must give exactly what the CPU decoder gives for the original file, so the
// commands carry everything the picture needs. It "decodes" by writing the native planes of that picture into the surface. The session
// must hand back exactly the picture made from those planes (the 4:2:0 output rule of IntelSklJpeg.hpp, computed here again). This does
// not show that the real engine decodes anything.
//
// Also: the marker parser on every file and on hand-made segments (each refusal), every truncated prefix and many bit flips of a file;
// the layout and the read-back; the workaround slice decoded by the CPU H.264 decoder (a grey 16 x 16 picture); files the engine cannot
// take (decoded by the CPU decoder, no batch); NV12 and BGRA output; a stream of files of different sizes and kinds in one session; VCS1;
// MFX_ERROR_FLAG; a hung picture and the GT reset; suspend and resume; stop under a live session; allocation failures; damaged files.
#include <stdio.h>
#include <string.h>
#include <array>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"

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
constexpr uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                 41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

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

std::vector<uint8_t> load(const char* name) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/IntelSkl/%s.jpg", name);
  std::vector<uint8_t> d = read_file(path);
  if (d.empty()) printf("  missing %s\n", path);
  return d;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// The sampling factors of each chroma type of MFX_JPEG_PIC_STATE (luma H, V, chroma H, V), as IntelSklJpeg.hpp lists them.
struct Factors {
  uint32_t h0, v0, h1, v1;
};
constexpr Factors kFactors[8] = {{1, 1, 0, 0}, {2, 2, 1, 1}, {2, 1, 1, 1}, {1, 1, 1, 1}, {4, 1, 1, 1}, {1, 2, 1, 1}, {2, 2, 1, 2}, {2, 2, 2, 1}};

// A decoded picture by the CPU decoder, the components as coded (no colour conversion), at the picture's resolution.
struct Components {
  bool ok = false;
  uint32_t width = 0, height = 0, count = 0;
  std::vector<uint8_t> samples;   // width * count bytes a row
  uint8_t at(uint32_t c, uint32_t x, uint32_t y) const { return samples[(size_t(y) * width + x) * count + c]; }
};
Components decode_components(allocators::IAllocator& a, ConstByteView file) {
  Components out;
  JpegDecoder d(a);
  if (!d.decode(file, true)) return out;
  out.width = d.width();
  out.height = d.height();
  out.count = d.component_count();
  out.samples.resize(size_t(out.width) * out.height * out.count);
  for (uint32_t y = 0; y < out.height; ++y)
    if (!d.output_components(y, ByteView(out.samples.data() + size_t(y) * out.width * out.count, size_t(out.width) * out.count))) return out;
  out.ok = true;
  return out;
}
bool same(const Components& a, const Components& b) {
  return a.ok && b.ok && a.width == b.width && a.height == b.height && a.count == b.count && a.samples == b.samples;
}

// The native planes the model writes (a chroma sample: the picture's component at the first pixel of its area) and the I420 picture
// the session must make of them: the luma as it is, each chroma sample the rounded mean of the native samples under its 2 x 2 pixels
// (the last row and column repeated), grey: 128.
struct Expected {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
};
Expected expected_from(const Components& c, const Factors& f) {
  Expected e;
  e.width = c.width;
  e.height = c.height;
  const uint32_t cw = (c.width + 1) / 2, ch = (c.height + 1) / 2;
  e.y.resize(size_t(c.width) * c.height);
  e.u.assign(size_t(cw) * ch, 128);
  e.v.assign(size_t(cw) * ch, 128);
  for (uint32_t y = 0; y < c.height; ++y)
    for (uint32_t x = 0; x < c.width; ++x) e.y[size_t(y) * c.width + x] = c.at(0, x, y);
  if (c.count == 1) return e;
  auto native = [&](uint32_t comp, uint32_t px, uint32_t py) {
    const uint32_t sx = px * f.h1 / f.h0, sy = py * f.v1 / f.v0;
    const uint32_t x = sx * f.h0 / f.h1, y = sy * f.v0 / f.v1;
    return uint32_t(c.at(comp, x < c.width ? x : c.width - 1, y < c.height ? y : c.height - 1));
  };
  for (uint32_t cy = 0; cy < ch; ++cy)
    for (uint32_t cx = 0; cx < cw; ++cx) {
      const uint32_t x0 = 2 * cx, x1 = 2 * cx + 1 < c.width ? 2 * cx + 1 : c.width - 1;
      const uint32_t y0 = 2 * cy, y1 = 2 * cy + 1 < c.height ? 2 * cy + 1 : c.height - 1;
      for (uint32_t comp = 1; comp < 3; ++comp) {
        const uint32_t sum = native(comp, x0, y0) + native(comp, x1, y0) + native(comp, x0, y1) + native(comp, x1, y1);
        (comp == 1 ? e.u : e.v)[size_t(cy) * cw + cx] = uint8_t((sum + 2) / 4);
      }
    }
  return e;
}

struct Frame {
  uint32_t width = 0, height = 0;
  PixelFormat format = PixelFormat::I420;
  std::vector<uint8_t> bytes;   // the planes one after the other, tight
};
Frame take(const VideoFrame& f) {
  Frame out;
  out.width = f.format.width;
  out.height = f.format.height;
  out.format = f.format.pixel_format;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t row = f.format.plane_stride(p), rows = f.format.plane_height(p);
    for (uint32_t y = 0; y < rows; ++y) out.bytes.insert(out.bytes.end(), f.plane[p] + size_t(y) * f.stride[p], f.plane[p] + size_t(y) * f.stride[p] + row);
  }
  return out;
}
bool matches(const Frame& f, const Expected& e) {
  if (f.format != PixelFormat::I420 || f.width != e.width || f.height != e.height) return false;
  std::vector<uint8_t> want = e.y;
  want.insert(want.end(), e.u.begin(), e.u.end());
  want.insert(want.end(), e.v.begin(), e.v.end());
  return f.bytes == want;
}
// What the CPU decoder (the software MJPEG path: JpegDecoder::output) makes of a file in `format`.
bool cpu_frame(allocators::IAllocator& a, ConstByteView file, PixelFormat format, Frame* out) {
  JpegDecoder d(a);
  VideoFrameBuffer buffer(a);
  if (!d.decode(file) || !buffer.allocate({d.width(), d.height(), format}) || !d.output(buffer)) return false;
  *out = take(buffer.frame());
  return true;
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelSklMedia& engine, allocators::IAllocator& allocator) : engine_(engine), allocator_(allocator) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
    engine_.batch_end = [this](uint32_t base) { end(base); };
  }
  ~MediaModel() {
    engine_.media = nullptr;
    engine_.batch_end = nullptr;
  }

  // The original files in the order the engine is to get them (the model checks its rebuilt file against each).
  std::vector<std::vector<uint8_t>> files;
  uint32_t error_flags = 0;
  bool lenient = false;   // damaged files: a rebuilt file the CPU decoder refuses leaves the surface as it is
  uint32_t pictures = 0, vcs1_pictures = 0, scans = 0, restarts = 0, interleaved = 0, single = 0;
  std::vector<Expected> outputs;   // per picture: what the session must hand back
  void skip() { ++cursor_; }
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Batch {
    std::vector<std::vector<uint32_t>> commands;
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
  static uint64_t addr(const std::vector<uint32_t>& d, uint32_t at) { return d[at] | (uint64_t{d[at + 1]} << 32); }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    Batch& b = batches_[base];
    if (b.commands.empty()) {
      // Media 5: what the status stores at the end of this batch read.
      const uint32_t delta = base == kVcs1Base ? 0xA000u : 0u;
      engine_.registers[0x12800 + delta] = error_flags;
      engine_.registers[0x12850 + delta] = 0xC0DE0000u | uint32_t(cursor_);
      engine_.registers[0x12868 + delta] = 0;
    }
    b.commands.emplace_back(d, d + n);
  }

  static uint32_t op(const std::vector<uint32_t>& c) { return c[0] >> 16; }

  void end(uint32_t base) {
    Batch b = batches_[base];
    batches_[base] = Batch{};
    if (b.commands.empty()) return;
    const size_t index = cursor_++;
    ++pictures;
    if (base == kVcs1Base) ++vcs1_pictures;
    // The workaround: steps 1-10 of Media 2.1 with no reference lists or weights.
    const uint32_t wa_order[] = {0x7000, 0x7001, 0x7002, 0x7003, 0x7004, 0x7125, 0x7100, 0x7007, 0x7007, 0x7007, 0x7007, 0x7102, 0x7103, 0x7128};
    const size_t wa = sizeof(wa_order) / 4;
    bool in_order = b.commands.size() > wa;
    for (size_t i = 0; in_order && i < wa; ++i) in_order = op(b.commands[i]) == wa_order[i];
    if (!in_order) {
      problem("workaround order");
      return;
    }
    check_workaround(b);
    // The JPEG commands (2.2): pipe mode, surface, buffers, indirect object, BSP, picture state, matrices, tables, scans.
    const uint32_t jpeg_order[] = {0x7000, 0x7001, 0x7002, 0x7003, 0x7004, 0x7700};
    size_t at = wa;
    for (uint32_t o : jpeg_order) {
      if (at >= b.commands.size() || op(b.commands[at]) != o) {
        problem("JPEG order at " + std::to_string(at));
        return;
      }
      ++at;
    }
    const std::vector<uint32_t>& mode = b.commands[wa];
    const std::vector<uint32_t>& surface = b.commands[wa + 1];
    const std::vector<uint32_t>& buffers = b.commands[wa + 2];
    const std::vector<uint32_t>& indirect = b.commands[wa + 3];
    const std::vector<uint32_t>& bsp = b.commands[wa + 4];
    const std::vector<uint32_t>& pic = b.commands[wa + 5];
    std::vector<std::vector<uint32_t>> qm, huff, bsd;
    for (; at < b.commands.size() && op(b.commands[at]) == 0x7007; ++at) qm.push_back(b.commands[at]);
    for (; at < b.commands.size() && op(b.commands[at]) == 0x7702; ++at) huff.push_back(b.commands[at]);
    for (; at < b.commands.size() && op(b.commands[at]) == 0x7728; ++at) bsd.push_back(b.commands[at]);
    if (at != b.commands.size()) problem("command after the scans: " + hex(b.commands[at][0]));
    // MFX_PIPE_MODE_SELECT: long format, VLD, decode, the pre-deblocking output, JPEG.
    if (mode.size() != 5 || mode[1] != ((1u << 17) | (1u << 8) | 3u)) problem("pipe mode " + hex(mode[1]));
    // MFX_JPEG_PIC_STATE.
    const uint32_t chroma = pic[1] & 7;
    if (pic.size() != 3 || ((pic[1] >> 4) & 3) != 0) problem("picture state " + hex(pic[1]));
    const Factors f = kFactors[chroma];
    const uint32_t components = chroma == 0 ? 1 : 3;
    const uint32_t wblocks = (pic[2] & 0x1FFF) + 1, hblocks = ((pic[2] >> 16) & 0x1FFF) + 1;
    // MFX_SURFACE_STATE: Y-tiled, planar (Y8 for grey), the picture's size, the plane offsets.
    if (surface.size() != 6) {
      problem("surface length");
      return;
    }
    const uint32_t width = ((surface[2] >> 4) & 0x3FFF) + 1, height = (surface[2] >> 18) + 1;
    const uint32_t pitch = ((surface[3] >> 3) & 0x1FFFF) + 1, format = surface[3] >> 28;
    const uint32_t cb_rows = surface[4] & 0x7FFF, cr_rows = surface[5] & 0xFFFF;
    if ((surface[3] & 3u) != 3u || (surface[3] & (1u << 27)) || format != (components == 1 ? 12u : 4u) || (pitch % 128) != 0 ||
        (surface[4] >> 16) != 0 || (surface[5] >> 16) != 0)
      problem("surface " + hex(surface[3]));
    // The engine's block counts (the reference driver's rule).
    uint32_t want_w = 0, want_h = 0;
    if (chroma == 0 || chroma == 3 || chroma == 5) {
      want_w = (width + 7) / 8;
      want_h = (height + 7) / 8;
    } else if (chroma == 4) {
      want_w = (width + 31) / 32 * 4;
      want_h = (height + 31) / 32 * 4;
    } else {
      want_w = (width + 15) / 16 * 2;
      want_h = (height + 15) / 16 * 2;
    }
    if (wblocks != want_w || hblocks != want_h) problem("blocks " + std::to_string(wblocks) + " x " + std::to_string(hblocks));
    // The planes: each padded to MCUs, no plane over the next.
    const uint32_t mcu_w = components == 1 ? 8 : 8 * f.h0, mcu_h = components == 1 ? 8 : 8 * f.v0;
    const uint32_t padded_w = (width + mcu_w - 1) / mcu_w * mcu_w, padded_h = (height + mcu_h - 1) / mcu_h * mcu_h;
    const uint32_t chroma_rows = components == 1 ? 0 : padded_h * f.v1 / f.v0;
    if (pitch < padded_w || (components == 3 && (cb_rows < padded_h || cr_rows < cb_rows + chroma_rows || cb_rows % 32 || cr_rows % 32)))
      problem("plane offsets");
    const uint64_t surface_bytes = uint64_t{pitch} * (components == 1 ? padded_h : cr_rows + chroma_rows);
    // MFX_PIPE_BUF_ADDR_STATE: the picture through the pre-deblocking output, nothing else.
    const uint64_t output = addr(buffers, 1);
    if (buffers.size() != 61 || addr(buffers, 4) != 0 || buffers[3] != 2u || addr(buffers, 13) != 0 || addr(buffers, 16) != 0)
      problem("buffer addresses");
    if (!mapped(output, surface_bytes)) {
      problem("picture not mapped");
      return;
    }
    if (bsp.size() != 10 || addr(bsp, 1) != 0 || addr(bsp, 4) != 0 || addr(bsp, 7) != 0) problem("BSP addresses set");
    const uint64_t bitstream = addr(indirect, 1);
    // The matrices: one per component, in component order.
    if (qm.size() != components) problem("matrices");
    for (size_t i = 0; i < qm.size(); ++i)
      if (qm[i].size() != 18 || qm[i][1] != i) problem("matrix " + std::to_string(i));
    // The Huffman tables: slot 0, then slot 1 for colour.
    if (huff.size() != (components == 1 ? 1u : 2u)) problem("Huffman tables");
    for (size_t i = 0; i < huff.size(); ++i)
      if (huff[i].size() != 53 || huff[i][1] != i) problem("Huffman table " + std::to_string(i));
    // Rebuild the file.
    std::vector<uint8_t> j = {0xFF, 0xD8};
    auto seg = [&](uint8_t code, const std::vector<uint8_t>& body) {
      j.push_back(0xFF);
      j.push_back(code);
      j.push_back(uint8_t((body.size() + 2) >> 8));
      j.push_back(uint8_t(body.size() + 2));
      j.insert(j.end(), body.begin(), body.end());
    };
    auto byte = [](const std::vector<uint32_t>& c, uint32_t first_dword, uint32_t i) { return uint8_t(c[first_dword + i / 4] >> ((i % 4) * 8)); };
    for (size_t i = 0; i < qm.size() && i < 3; ++i) {
      std::vector<uint8_t> body = {uint8_t(i)};
      for (uint32_t k = 0; k < 64; ++k) {
        const uint8_t q = byte(qm[i], 2, kZigzag[k]);
        if (q == 0) problem("a zero quantizer");
        body.push_back(q);
      }
      seg(0xDB, body);
    }
    std::vector<uint8_t> sof = {8, uint8_t(height >> 8), uint8_t(height), uint8_t(width >> 8), uint8_t(width), uint8_t(components)};
    for (uint32_t c = 0; c < components; ++c) {
      const uint32_t h = c == 0 ? (components == 1 ? 1 : f.h0) : f.h1, v = c == 0 ? (components == 1 ? 1 : f.v0) : f.v1;
      sof.insert(sof.end(), {uint8_t(c + 1), uint8_t(h << 4 | v), uint8_t(c)});
    }
    seg(0xC0, sof);
    for (size_t i = 0; i < huff.size() && i < 2; ++i) {
      std::vector<uint8_t> dc = {uint8_t(i)}, ac = {uint8_t(0x10 | i)};
      uint32_t dc_count = 0, ac_count = 0;
      for (uint32_t k = 0; k < 16; ++k) {
        const uint8_t bits = k < 12 ? byte(huff[i], 2, k) : 0;
        dc.push_back(bits);
        dc_count += bits;
        const uint8_t abits = byte(huff[i], 8, k);
        ac.push_back(abits);
        ac_count += abits;
      }
      if (dc_count > 12 || ac_count > 162) {
        problem("table sizes");
        continue;
      }
      for (uint32_t k = 0; k < dc_count; ++k) dc.push_back(byte(huff[i], 5, k));
      for (uint32_t k = 0; k < ac_count; ++k) ac.push_back(byte(huff[i], 12, k));
      for (uint32_t k = ac_count; k < 162; ++k)
        if (byte(huff[i], 12, k) != 0) problem("bytes past the AC symbols");
      seg(0xC4, dc);
      seg(0xC4, ac);
    }
    if (bsd.empty() || bsd.size() > components) problem("scans");
    uint32_t coded = 0;
    for (const std::vector<uint32_t>& s : bsd) {
      if (s.size() != 6) {
        problem("scan length");
        continue;
      }
      const uint32_t length = s[1], offset = s[2] & 0x1FFFFFFF, mask = (s[4] >> 27) & 7, count = __builtin_popcount(mask);
      const bool inter = (s[4] >> 30) & 1;
      const uint32_t mcus = s[4] & 0x3FFFFFF, restart = s[5] & 0xFFFF;
      if (s[3] != 0) problem("scan position");
      if (mask == 0 || (mask & coded) || (mask >> components) || inter != (count > 1)) problem("scan components " + hex(s[4]));
      coded |= mask;
      // MCUs: an interleaved scan's of the frame, a single component's blocks.
      uint32_t want_mcus = 0;
      if (count > 1) {
        want_mcus = ((width + 8 * f.h0 - 1) / (8 * f.h0)) * ((height + 8 * f.v0 - 1) / (8 * f.v0));
      } else {
        const uint32_t c = __builtin_ctz(mask);
        const uint32_t h = components == 1 ? 1 : c == 0 ? f.h0 : f.h1, v = components == 1 ? 1 : c == 0 ? f.v0 : f.v1;
        const uint32_t hm = components == 1 ? 1 : f.h0, vm = components == 1 ? 1 : f.v0;
        want_mcus = (((width * h + hm - 1) / hm + 7) / 8) * (((height * v + vm - 1) / vm + 7) / 8);
      }
      if (mcus != want_mcus) problem("MCU count " + std::to_string(mcus) + " want " + std::to_string(want_mcus));
      const uint8_t* data = engine_.gtt(bitstream + offset, uint64_t{length} + 1);
      if (!data || length == 0) {
        problem("scan data not mapped");
        continue;
      }
      ++scans;
      restarts += restart != 0;
      interleaved += inter;
      single += !inter;
      seg(0xDD, {uint8_t(restart >> 8), uint8_t(restart)});
      std::vector<uint8_t> sos = {uint8_t(count)};
      for (uint32_t c = 0; c < 3; ++c)
        if (mask & (1u << c)) sos.insert(sos.end(), {uint8_t(c + 1), uint8_t(c == 0 ? 0x00 : 0x11)});
      sos.insert(sos.end(), {0, 63, 0});
      seg(0xDA, sos);
      j.insert(j.end(), data, data + length);
    }
    if (coded != (1u << components) - 1) problem("a component in no scan");
    j.push_back(0xFF);
    j.push_back(0xD9);
    // The rebuilt file decodes to what the original does.
    const Components rebuilt = decode_components(allocator_, ConstByteView(j.data(), j.size()));
    if (index < files.size() && !lenient) {
      const Components original = decode_components(allocator_, view(files[index]));
      if (!same(rebuilt, original)) problem("the commands do not describe the file (picture " + std::to_string(index) + ")");
    }
    if (!rebuilt.ok) {
      if (!lenient) problem("rebuilt file not decodable");
      outputs.emplace_back();
      return;
    }
    // "Decode": the native planes into the surface.
    uint8_t* out = engine_.gtt(output, surface_bytes);
    const uint32_t rows[3] = {0, cb_rows, cr_rows};
    for (uint32_t c = 0; c < components; ++c) {
      const uint32_t h = c == 0 ? 1 : f.h1, v = c == 0 ? 1 : f.v1, hm = c == 0 ? 1 : f.h0, vm = c == 0 ? 1 : f.v0;
      const uint32_t pw = (width * h + hm - 1) / hm, ph = (height * v + vm - 1) / vm;
      for (uint32_t sy = 0; sy < ph; ++sy)
        for (uint32_t sx = 0; sx < pw; ++sx) {
          const uint32_t x = sx * hm / h, y = sy * vm / v;
          out[intel_mfx::y_tile_offset(pitch, sx, rows[c] + sy)] = rebuilt.at(c, x < width ? x : width - 1, y < height ? y : height - 1);
        }
    }
    outputs.push_back(expected_from(rebuilt, f));
  }

  void check_workaround(const Batch& b) {
    // MFX_PIPE_MODE_SELECT: AVC, the pre-deblocking output; MFX_SURFACE_STATE: 16 x 16 NV12, Y-tiled.
    const std::vector<uint32_t>& mode = b.commands[0];
    if (mode[1] != ((1u << 17) | (1u << 8) | 2u)) problem("workaround pipe mode " + hex(mode[1]));
    const std::vector<uint32_t>& surface = b.commands[1];
    if (surface[2] != ((15u << 18) | (15u << 4)) || (surface[3] >> 28) != 4 || !(surface[3] & (1u << 27)) || (surface[3] & 3u) != 3u)
      problem("workaround surface");
    const uint32_t pitch = ((surface[3] >> 3) & 0x1FFFF) + 1;
    const std::vector<uint32_t>& buffers = b.commands[2];
    if (!mapped(addr(buffers, 1), uint64_t{pitch} * 48) || addr(buffers, 4) != 0) problem("workaround picture");
    if (!mapped(addr(buffers, 13), 64) || !mapped(addr(buffers, 16), 256)) problem("workaround row stores");
    const std::vector<uint32_t>& bsp = b.commands[4];
    if (!mapped(addr(bsp, 1), 128) || !mapped(addr(bsp, 4), 128)) problem("workaround BSD/MPC and MPR row stores");
    // The slice: the built-in bytes at the indirect object base; the bitstream object starts at bit 32.
    const uint64_t bits = addr(b.commands[3], 1);
    const uint8_t* slice = engine_.gtt(bits, sizeof(kJpegWorkaroundSlice));
    if (!slice || memcmp(slice, kJpegWorkaroundSlice, sizeof(kJpegWorkaroundSlice)) != 0) problem("workaround slice bytes");
    const std::vector<uint32_t>& img = b.commands[6];
    // One macroblock: the count and the size in macroblocks, each minus one.
    if (img.size() != 17 || img[1] != 0 || img[2] != 0) problem("workaround picture size " + hex(img[1]) + " " + hex(img[2]));
    for (uint32_t i = 7; i < 11; ++i)
      for (uint32_t k = 2; k < 18; ++k)
        if (b.commands[i][k] != 0x10101010u && !(i < 9 && k >= 14)) problem("workaround matrix " + std::to_string(i));
    const std::vector<uint32_t>& sl = b.commands[12];
    if ((sl[1] & 0xF) != 2) problem("workaround slice type");
    const std::vector<uint32_t>& bsd = b.commands[13];
    if (bsd[1] != sizeof(kJpegWorkaroundSlice) || bsd[2] != 0) problem("workaround bitstream object " + hex(bsd[1]));
  }

  FakeIntelSklMedia& engine_;
  allocators::IAllocator& allocator_;
  std::map<uint32_t, Batch> batches_;
  size_t cursor_ = 0;
  std::vector<std::string> problems_;
};

void report(const MediaModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  media model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

DecoderConfig jpeg_config(PixelFormat output = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = VideoCodec::Mjpeg;
  c.output = output;
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklJpegDecoder* as_jpeg(IVideoDecoder* d) { return static_cast<IntelSklJpegDecoder*>(d); }

bool decode_one(IVideoDecoder& d, const std::vector<uint8_t>& file, Frame* out, int64_t pts = 0) {
  VideoPacket p;
  p.data = view(file);
  p.pts_us = pts;
  if (d.submit(p) != SubmitResult::Accepted) return false;
  VideoFrame f;
  if (!d.receive(&f)) return false;
  *out = take(f);
  return f.pts_us == pts;
}

// ---------------------------------------------------------------- the parser and the helpers

// A small JPEG file by hand: SOI, DQT, SOF, DHT (a DC and an AC table per slot), SOS per component group, a few data bytes, EOI.
struct Mini {
  uint8_t sof = 0xC0, precision = 8;
  uint16_t width = 16, height = 16;
  std::vector<std::array<uint8_t, 4>> comps = {{1, 0x22, 0, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}};   // id, HV, Tq, table selector
  std::vector<std::vector<uint8_t>> scans = {{0, 1, 2}};
  std::vector<uint8_t> dc_bits = std::vector<uint8_t>{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
  uint32_t dc_symbols = 12;
  std::vector<uint8_t> ac_bits = std::vector<uint8_t>{0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D};
  uint8_t quant_value = 1;
  bool quant16 = false;
  uint16_t quant16_value = 1;
  uint8_t ss = 0, se = 63, ahal = 0;
  bool dht = true, dqt = true, eoi = true;
  std::vector<uint8_t> extra;   // segments right after SOI
  std::vector<uint8_t> build() const {
    std::vector<uint8_t> j = {0xFF, 0xD8};
    j.insert(j.end(), extra.begin(), extra.end());
    auto seg = [&](uint8_t code, const std::vector<uint8_t>& body) {
      j.insert(j.end(), {0xFF, code, uint8_t((body.size() + 2) >> 8), uint8_t(body.size() + 2)});
      j.insert(j.end(), body.begin(), body.end());
    };
    if (dqt) {
      for (uint8_t t = 0; t < 2; ++t) {
        std::vector<uint8_t> body = {uint8_t((quant16 ? 0x10 : 0) | t)};
        for (int k = 0; k < 64; ++k) {
          if (quant16) body.insert(body.end(), {uint8_t(quant16_value >> 8), uint8_t(quant16_value)});
          else body.push_back(quant_value);
        }
        seg(0xDB, body);
      }
    }
    std::vector<uint8_t> f = {precision, uint8_t(height >> 8), uint8_t(height), uint8_t(width >> 8), uint8_t(width), uint8_t(comps.size())};
    for (const auto& c : comps) f.insert(f.end(), {c[0], c[1], c[2]});
    seg(sof, f);
    if (dht) {
      for (uint8_t t = 0; t < 2; ++t) {
        std::vector<uint8_t> dc = {t};
        dc.insert(dc.end(), dc_bits.begin(), dc_bits.end());
        for (uint32_t s = 0; s < dc_symbols; ++s) dc.push_back(uint8_t(s % 12));
        seg(0xC4, dc);
        std::vector<uint8_t> ac = {uint8_t(0x10 | t)};
        ac.insert(ac.end(), ac_bits.begin(), ac_bits.end());
        uint32_t n = 0;
        for (uint8_t b : ac_bits) n += b;
        for (uint32_t s = 0; s < n; ++s) ac.push_back(uint8_t(s));
        seg(0xC4, ac);
      }
    }
    for (const auto& s : scans) {
      std::vector<uint8_t> body = {uint8_t(s.size())};
      for (uint8_t c : s) body.insert(body.end(), {comps[c][0], uint8_t(comps[c][3] << 4 | comps[c][3])});
      body.insert(body.end(), {ss, se, ahal});
      seg(0xDA, body);
      j.insert(j.end(), {0x12, 0x34, 0xFF, 0x00, 0x56, 0xFF, 0xD0, 0x78});
    }
    if (eoi) j.insert(j.end(), {0xFF, 0xD9});
    return j;
  }
};

SklJpegVerdict verdict_of(const std::vector<uint8_t>& file, SklJpegFrame* frame = nullptr) {
  SklJpegFrame f;
  const SklJpegVerdict v = jpeg_parse(view(file), &f);
  if (frame) *frame = f;
  return v;
}

void test_parser() {
  // The hand-made file is one the engine takes: 4:2:0, one interleaved scan of 1 x 1 MCU, the data up to EOI (a stuffed byte and a
  // restart marker inside).
  Mini m;
  SklJpegFrame f;
  CHECK(verdict_of(m.build(), &f) == SklJpegVerdict::Engine);
  CHECK(f.width == 16 && f.height == 16 && f.component_count == 3 && f.chroma == SklJpegChroma::Yuv420 && f.slots == 2);
  CHECK(f.width_blocks == 2 && f.height_blocks == 2 && f.scan_count == 1 && f.scans[0].mcus == 1 && f.scans[0].components == 7 &&
        f.scans[0].count == 3 && f.scans[0].length == 8);
  CHECK(f.dc[0].count == 12 && f.ac[0].count == 162 && f.quant[0][0] == 1);
  // Each refusal.
  {
    Mini x = m;
    x.sof = 0xC2;   // progressive
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.sof = 0xC9;   // arithmetic
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.sof = 0xC3;   // lossless
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
  }
  {
    Mini x = m;
    x.sof = 0xC1;
    x.precision = 12;   // extended, 12-bit
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.sof = 0xC0;   // baseline has 8-bit samples only
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.precision = 7;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
  }
  {
    Mini x = m;
    x.height = 0;   // DNL
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x = m;
    x.width = 0;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.width = 8193;   // beyond Media 1's limit
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.width = 8192;
    x.height = 8192;
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.width_blocks == 1024 && f.height_blocks == 1024);
  }
  {
    Mini x = m;
    x.comps = {{1, 0x11, 0, 0}, {2, 0x11, 1, 1}};   // two components
    x.scans = {{0, 1}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.comps = {{1, 0x11, 0, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}, {4, 0x11, 1, 1}};   // CMYK
    x.scans = {{0, 1, 2, 3}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.comps = {{1, 0x21, 0, 0}, {2, 0x21, 1, 1}, {3, 0x21, 1, 1}};   // factors outside the engine's list
    x.scans = {{0, 1, 2}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.comps = {{1, 0x22, 0, 0}, {2, 0x11, 1, 1}, {3, 0x21, 1, 1}};   // Cb and Cr sampled differently
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    // Twelve blocks in an MCU (T.81 B.2.3 allows ten): factors the engine has not, so the CPU decoder judges the file.
    x.comps = {{1, 0x22, 0, 0}, {2, 0x22, 1, 1}, {3, 0x22, 1, 1}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.comps = {{1, 0x52, 0, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}};   // a factor of 5
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.comps = {{1, 0x22, 0, 0}, {1, 0x11, 1, 1}, {3, 0x11, 1, 1}};   // the same ID twice
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.comps = {{1, 0x22, 4, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}};   // quantization table 4
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.comps = {{1, 0x22, 2, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}};   // table 2 never defined
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
  }
  {
    // Every chroma type, and grey with any factors.
    struct Row {
      uint8_t hv0, hv1;
      SklJpegChroma chroma;
      uint32_t wb, hb;
    } rows[] = {{0x22, 0x11, SklJpegChroma::Yuv420, 2, 2},    {0x21, 0x11, SklJpegChroma::Yuv422H2Y, 2, 2},
                {0x11, 0x11, SklJpegChroma::Yuv444, 2, 2},    {0x41, 0x11, SklJpegChroma::Yuv411, 4, 4},
                {0x12, 0x11, SklJpegChroma::Yuv422V2Y, 2, 2}, {0x22, 0x12, SklJpegChroma::Yuv422H4Y, 2, 2},
                {0x22, 0x21, SklJpegChroma::Yuv422V4Y, 2, 2}};
    for (const Row& r : rows) {
      Mini x = m;
      x.comps = {{1, r.hv0, 0, 0}, {2, r.hv1, 1, 1}, {3, r.hv1, 1, 1}};
      CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.chroma == r.chroma && f.width_blocks == r.wb && f.height_blocks == r.hb);
    }
    Mini g = m;
    g.width = 17;
    g.height = 9;
    g.comps = {{7, 0x22, 1, 1}};
    g.scans = {{0}};
    CHECK(verdict_of(g.build(), &f) == SklJpegVerdict::Engine && f.chroma == SklJpegChroma::Yuv400 && f.slots == 1);
    CHECK(f.components[0].h == 1 && f.components[0].v == 1 && f.scans[0].mcus == 3 * 2 && f.scans[0].count == 1 && f.width_blocks == 3 &&
          f.height_blocks == 2);
    // The luma's tables in slot 0 whatever their selectors.
    CHECK(f.dc[0].count == 12);
  }
  {
    // Scans: one per component (MCUs: each component's blocks), a component in two scans, a scan before the frame, the spectral range,
    // more components than the frame has, an unknown component.
    Mini x = m;
    x.width = 33;
    x.height = 17;
    x.scans = {{0}, {1}, {2}};
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.scan_count == 3);
    CHECK(f.scans[0].mcus == 5 * 3 && f.scans[1].mcus == 3 * 2 && f.scans[2].mcus == 3 * 2 && f.scans[1].components == 2 && f.scans[2].components == 4);
    x.scans = {{0}, {1, 2}};
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.scans[1].mcus == 3 * 2 && f.scans[1].count == 2);
    x.scans = {{0, 1}, {1, 2}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.scans = {{0}, {1}};   // Cr in no scan
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.scans = {{0, 0}};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.ss = 1;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.ahal = 0x01;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.comps[1][3] = 2;   // Cb's tables: selector 2, never defined
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.comps[2][3] = 0;   // Cr with the luma's tables: slot 1 would need two different pairs
    // (here tables 0 and 1 hold the same codes and symbols, so they match)
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Engine);
  }
  {
    // Tables.
    Mini x = m;
    x.dc_bits = {0, 1, 5, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0};   // a 13-bit DC code
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x = m;
    x.dc_bits = {0, 1, 5, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0};   // 13 DC symbols
    x.dc_symbols = 13;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x = m;
    x.dc_bits = {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};   // three 1-bit codes
    x.dc_symbols = 3;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.ac_bits = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7E};   // 163 AC symbols
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x = m;
    x.dht = false;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.dqt = false;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.quant_value = 0;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.quant16 = true;
    x.sof = 0xC1;
    x.quant16_value = 255;
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.quant[2][63] == 255);
    x.quant16_value = 256;
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
  }
  {
    // Markers and segments.
    Mini x = m;
    x.extra = {0xFF, 0xE1, 0x00, 0x04, 0xAA, 0xBB, 0xFF, 0xFE, 0x00, 0x02, 0xFF, 0xFF, 0xFF, 0x01};   // APP1, an empty COM, fill, TEM
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Engine);
    x.extra = {0xFF, 0xDD, 0x00, 0x04, 0x00, 0x07};   // DRI
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.scans[0].restart_interval == 7);
    x.extra = {0xFF, 0xDD, 0x00, 0x05, 0x00, 0x07, 0x00};
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.extra = {0xFF, 0xDC, 0x00, 0x04, 0x00, 0x10};   // DNL
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.extra = {0xFF, 0xCC, 0x00, 0x04, 0x00, 0x10};   // DAC
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Cpu);
    x.extra = {0xFF, 0xD8};   // a second SOI
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.extra = {0xFF, 0xD3};   // a restart marker outside a scan
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.extra = {0x00};   // not a marker
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.extra = {0xFF, 0xE0, 0x00, 0x01};   // a length below 2
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x.extra = {0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00};   // a scan before the frame
    CHECK(verdict_of(x.build()) == SklJpegVerdict::Invalid);
    x = m;
    x.eoi = false;   // no EOI: the data runs to the end
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && f.scans[0].length == 8);
    std::vector<uint8_t> twice = m.build();
    twice.resize(twice.size() - 2);
    twice.insert(twice.end(), {0xFF, 0xC0, 0x00, 0x08, 8, 0, 16, 0, 16, 0});   // a second frame
    CHECK(verdict_of(twice) == SklJpegVerdict::Invalid);
    CHECK(verdict_of({}) == SklJpegVerdict::Invalid && verdict_of({0xFF, 0xD8}) == SklJpegVerdict::Invalid);
    CHECK(jpeg_parse(view(m.build()), nullptr) == SklJpegVerdict::Invalid);
  }
  // Every truncated prefix and bit flips of real files: nothing read out of bounds (the sanitizers), a verdict for each.
  for (const char* name : {"jpeg_pil_420", "jpeg_own_scans", "jpeg_own_ids"}) {
    const std::vector<uint8_t> file = load(name);
    CHECK(!file.empty());
    uint32_t engine = 0;
    for (size_t n = 0; n <= file.size(); ++n) {
      std::vector<uint8_t> cut(file.begin(), file.begin() + long(n));
      engine += verdict_of(cut) == SklJpegVerdict::Engine;
    }
    CHECK(engine > 0);
    uint32_t x = 7;
    for (int i = 0; i < 3000; ++i) {
      std::vector<uint8_t> flipped = file;
      x = x * 1103515245u + 12345u;
      const size_t at = (x >> 8) % (flipped.size() < 700 ? flipped.size() : 700);
      flipped[at] ^= uint8_t(1u << ((x >> 4) & 7));
      SklJpegFrame g;
      const SklJpegVerdict v = jpeg_parse(view(flipped), &g);
      if (v == SklJpegVerdict::Engine) {
        SklJpegLayout l;
        CHECK(g.scan_count >= 1 && g.scan_count <= 3 && jpeg_layout(g, &l));
        for (uint32_t k = 0; k < g.scan_count; ++k) CHECK(uint64_t{g.scans[k].offset} + g.scans[k].length <= flipped.size());
      }
    }
  }
}

void test_files_parse() {
  struct Row {
    const char* name;
    SklJpegVerdict verdict;
    SklJpegChroma chroma;
    uint32_t scans;
  } rows[] = {
      {"jpeg_pil_420", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},       {"jpeg_pil_422", SklJpegVerdict::Engine, SklJpegChroma::Yuv422H2Y, 1},
      {"jpeg_pil_444", SklJpegVerdict::Engine, SklJpegChroma::Yuv444, 1},       {"jpeg_pil_411", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},
      {"jpeg_pil_grey", SklJpegVerdict::Engine, SklJpegChroma::Yuv400, 1},      {"jpeg_pil_rst", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},
      {"jpeg_pil_opt", SklJpegVerdict::Engine, SklJpegChroma::Yuv444, 1},       {"jpeg_pil_q100", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},
      {"jpeg_pil_big", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},       {"jpeg_own_422v", SklJpegVerdict::Engine, SklJpegChroma::Yuv422V2Y, 1},
      {"jpeg_own_422h4y", SklJpegVerdict::Engine, SklJpegChroma::Yuv422H4Y, 1}, {"jpeg_own_422v4y", SklJpegVerdict::Engine, SklJpegChroma::Yuv422V4Y, 1},
      {"jpeg_own_411", SklJpegVerdict::Engine, SklJpegChroma::Yuv411, 1},       {"jpeg_own_scans", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 3},
      {"jpeg_own_mixed", SklJpegVerdict::Engine, SklJpegChroma::Yuv422H2Y, 2},  {"jpeg_own_chroma_first", SklJpegVerdict::Engine, SklJpegChroma::Yuv444, 2},
      {"jpeg_own_grey_h2", SklJpegVerdict::Engine, SklJpegChroma::Yuv400, 1},   {"jpeg_own_dqt16", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},
      {"jpeg_own_ids", SklJpegVerdict::Engine, SklJpegChroma::Yuv420, 1},       {"jpeg_own_8192", SklJpegVerdict::Engine, SklJpegChroma::Yuv400, 1},
      {"jpeg_pil_prog", SklJpegVerdict::Cpu, SklJpegChroma::Yuv400, 0},         {"jpeg_own_split", SklJpegVerdict::Cpu, SklJpegChroma::Yuv400, 0},
      {"jpeg_own_bigq", SklJpegVerdict::Cpu, SklJpegChroma::Yuv400, 0},         {"jpeg_own_21_21", SklJpegVerdict::Cpu, SklJpegChroma::Yuv400, 0},
      {"jpeg_own_wide", SklJpegVerdict::Cpu, SklJpegChroma::Yuv400, 0},
  };
  for (const Row& r : rows) {
    SklJpegFrame f;
    const SklJpegVerdict v = verdict_of(load(r.name), &f);
    if (v != r.verdict) printf("  %s: verdict %d\n", r.name, int(v));
    CHECK(v == r.verdict);
    if (r.verdict == SklJpegVerdict::Engine) CHECK(f.chroma == r.chroma && f.scan_count == r.scans);
  }
  // The restart intervals the files have.
  SklJpegFrame f;
  CHECK(verdict_of(load("jpeg_own_scans"), &f) == SklJpegVerdict::Engine && f.scans[0].restart_interval == 4 && f.scans[2].restart_interval == 4);
  CHECK(verdict_of(load("jpeg_pil_rst"), &f) == SklJpegVerdict::Engine && f.scans[0].restart_interval != 0);
  CHECK(verdict_of(load("jpeg_own_ids"), &f) == SklJpegVerdict::Engine && f.components[0].dc_table == 1 && f.components[0].ac_table == 0 &&
        f.components[1].dc_table == 0);
}

void test_layout_and_read_back(allocators::IAllocator& a) {
  // 97 x 61 at 4:2:0: MCUs of 16 x 16, so 112 x 64 padded; the pitch a whole tile; Cb and Cr 56 x 32 each on 32-row tiles.
  SklJpegFrame f;
  CHECK(verdict_of(load("jpeg_pil_420"), &f) == SklJpegVerdict::Engine);
  SklJpegLayout l;
  CHECK(jpeg_layout(f, &l));
  CHECK(l.pitch == 128 && l.planes == 3 && l.plane_width[0] == 112 && l.plane_rows[0] == 64 && l.plane_width[1] == 56 && l.plane_rows[1] == 32);
  CHECK(l.plane_offset_rows[1] == 64 && l.plane_offset_rows[2] == 96 && l.size == 128u * 128u);
  // 4:1:1 83 x 29: the engine's blocks (32 x 32 areas) are more than the MCUs (32 x 8).
  CHECK(verdict_of(load("jpeg_own_411"), &f) == SklJpegVerdict::Engine && jpeg_layout(f, &l));
  CHECK(f.width_blocks == 12 && f.height_blocks == 4 && l.plane_width[0] == 96 && l.plane_rows[0] == 32 && l.plane_width[1] == 24);
  // 8192 x 8192 4:4:4: the offsets still fit their fields.
  Mini big;
  big.width = 8192;
  big.height = 8192;
  big.comps = {{1, 0x11, 0, 0}, {2, 0x11, 1, 1}, {3, 0x11, 1, 1}};
  CHECK(verdict_of(big.build(), &f) == SklJpegVerdict::Engine && jpeg_layout(f, &l));
  CHECK(l.pitch == 8192 && l.plane_offset_rows[1] == 8192 && l.plane_offset_rows[2] == 16384 && l.size == 8192ull * 8192 * 3);
  SklJpegFrame none;
  CHECK(!jpeg_layout(none, &l) && !jpeg_layout(f, nullptr));

  // Read-back of each chroma type from a surface written by hand, against the rule computed here.
  for (uint32_t chroma = 0; chroma < 8; ++chroma) {
    const Factors fa = kFactors[chroma];
    Mini x;
    x.width = 37;
    x.height = 23;
    if (chroma == 0) {
      x.comps = {{1, 0x11, 0, 0}};
      x.scans = {{0}};
    } else {
      x.comps = {{1, uint8_t(fa.h0 << 4 | fa.v0), 0, 0}, {2, uint8_t(fa.h1 << 4 | fa.v1), 1, 1}, {3, uint8_t(fa.h1 << 4 | fa.v1), 1, 1}};
    }
    CHECK(verdict_of(x.build(), &f) == SklJpegVerdict::Engine && uint32_t(f.chroma) == chroma && jpeg_layout(f, &l));
    std::vector<uint8_t> tiled(l.size);
    Components c;
    c.width = 37;
    c.height = 23;
    c.count = chroma == 0 ? 1 : 3;
    c.samples.resize(size_t(37) * 23 * c.count);
    for (uint32_t p = 0; p < l.planes; ++p)
      for (uint32_t y = 0; y < l.plane_rows[p]; ++y)
        for (uint32_t xx = 0; xx < l.plane_width[p]; ++xx)
          tiled[intel_mfx::y_tile_offset(l.pitch, xx, l.plane_offset_rows[p] + y)] = uint8_t(p * 70 + xx * 3 + y * 7);
    // The picture the native planes stand for (a chroma sample covers its area).
    for (uint32_t y = 0; y < 23; ++y)
      for (uint32_t xx = 0; xx < 37; ++xx)
        for (uint32_t p = 0; p < c.count; ++p) {
          const uint32_t sx = p == 0 ? xx : xx * fa.h1 / fa.h0, sy = p == 0 ? y : y * fa.v1 / fa.v0;
          c.samples[(size_t(y) * 37 + xx) * c.count + p] = uint8_t(p * 70 + sx * 3 + sy * 7);
        }
    const Expected e = expected_from(c, fa);
    VideoFrameBuffer out(a);
    CHECK(out.allocate({37, 23, PixelFormat::I420}));
    CHECK(jpeg_to_i420(ConstByteView(tiled.data(), tiled.size()), l, f, out));
    if (!matches(take(out.frame()), e)) printf("  read-back of chroma type %u differs\n", chroma);
    CHECK(matches(take(out.frame()), e));
    CHECK(!jpeg_to_i420(ConstByteView(tiled.data(), tiled.size() - 1), l, f, out));   // a surface too small
    VideoFrameBuffer nv12(a), small(a);
    CHECK(nv12.allocate({37, 23, PixelFormat::Nv12}) && !jpeg_to_i420(ConstByteView(tiled.data(), tiled.size()), l, f, nv12));
    CHECK(small.allocate({36, 23, PixelFormat::I420}) && !jpeg_to_i420(ConstByteView(tiled.data(), tiled.size()), l, f, small));
  }
}

// The workaround slice of 2.2 with parameter sets as IntelSklJpeg.hpp describes them: the CPU H.264 decoder makes a 16 x 16 mid-grey
// picture of it.
struct BitWriter {
  std::vector<uint8_t> bytes;
  uint32_t acc = 0, n = 0;
  void put(uint32_t v, uint32_t bits) {
    for (uint32_t i = bits; i-- > 0;) {
      acc = acc << 1 | ((v >> i) & 1);
      if (++n == 8) {
        bytes.push_back(uint8_t(acc));
        acc = n = 0;
      }
    }
  }
  void ue(uint32_t v) {
    const uint32_t x = v + 1;
    const uint32_t len = 32 - __builtin_clz(x);
    put(0, len - 1);
    put(x, len);
  }
  void trailing() {
    put(1, 1);
    while (n) put(0, 1);
  }
};
void test_workaround_slice(allocators::IAllocator& a) {
  BitWriter sps;
  sps.put(0x67, 8);
  sps.put(66, 8);   // Baseline
  sps.put(0, 8);
  sps.put(10, 8);   // level 1.0
  sps.ue(0);        // seq_parameter_set_id
  sps.ue(0);        // log2_max_frame_num_minus4
  sps.ue(0);        // pic_order_cnt_type
  sps.ue(0);        // log2_max_pic_order_cnt_lsb_minus4
  sps.ue(1);        // max_num_ref_frames
  sps.put(0, 1);    // gaps_in_frame_num_value_allowed_flag
  sps.ue(0);        // pic_width_in_mbs_minus1
  sps.ue(0);        // pic_height_in_map_units_minus1
  sps.put(1, 1);    // frame_mbs_only_flag
  sps.put(1, 1);    // direct_8x8_inference_flag
  sps.put(0, 1);    // frame_cropping_flag
  sps.put(0, 1);    // vui_parameters_present_flag
  sps.trailing();
  BitWriter pps;
  pps.put(0x68, 8);
  pps.ue(0);
  pps.ue(0);
  pps.put(0, 1);   // CAVLC
  pps.put(0, 1);   // bottom_field_pic_order_in_frame_present_flag
  pps.ue(0);       // num_slice_groups_minus1
  pps.ue(0);
  pps.ue(0);
  pps.put(0, 1);   // weighted_pred_flag
  pps.put(0, 2);   // weighted_bipred_idc
  pps.ue(0);       // pic_init_qp_minus26 (se 0)
  pps.ue(0);       // pic_init_qs_minus26
  pps.ue(0);       // chroma_qp_index_offset
  pps.put(1, 1);   // deblocking_filter_control_present_flag
  pps.put(0, 1);   // constrained_intra_pred_flag
  pps.put(0, 1);   // redundant_pic_cnt_present_flag
  pps.trailing();
  std::vector<uint8_t> au;
  for (const std::vector<uint8_t>* nal : {&sps.bytes, &pps.bytes}) {
    au.insert(au.end(), {0, 0, 0, 1});
    au.insert(au.end(), nal->begin(), nal->end());
  }
  au.insert(au.end(), {0, 0, 0, 1});
  au.insert(au.end(), kJpegWorkaroundSlice, kJpegWorkaroundSlice + sizeof(kJpegWorkaroundSlice));
  H264Decoder d(a);
  CHECK(d.decode(ConstByteView(au.data(), au.size()), 0));
  d.flush();
  VideoFrame f;
  CHECK(d.receive(&f));
  CHECK(f.format.width == 16 && f.format.height == 16 && f.format.pixel_format == PixelFormat::I420);
  bool grey = f.format.width == 16;
  for (uint32_t p = 0; grey && p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      for (uint32_t x = 0; x < f.format.plane_width(p); ++x) grey = grey && f.plane[p][size_t(y) * f.stride[p] + x] == 128;
  CHECK(grey);
  // The first macroblock bit: past the NAL header (8 bits) and the 24 bits of the slice header.
  CHECK(kJpegWorkaroundMbBit == 32 && sizeof(kJpegWorkaroundSlice) == 6 && kJpegWorkaroundSlice[0] == 0x65);
}

// ---------------------------------------------------------------- the device

void test_device() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IVideoCodecDevice* device = instance->video_codec();
  CHECK(device != nullptr);
  if (!device) return;
  CHECK(device->can_decode(VideoCodec::Mjpeg) && device->info().max_width == 8192 && device->info().max_height == 8192);
  CHECK(strstr(device->engine_summary(), "JPEG") != nullptr);
  DecoderConfig c = jpeg_config();
  CHECK(as_jpeg(device->create_decoder(c).get()) != nullptr);
  c.width = 8192;
  c.height = 8192;
  CHECK(device->create_decoder(c));
  c.width = 8193;
  CHECK(!device->create_decoder(c));
  DecoderConfig with_config = jpeg_config();
  const uint8_t junk[2] = {1, 2};
  with_config.codec_config = ConstByteView(junk, 2);
  CHECK(!device->create_decoder(with_config));
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// A file through the engine (or, `on_engine` false, the CPU decoder), checked against the model's picture or the CPU decoder's.
void test_file(uint16_t device_id, const char* name, bool on_engine) {
  FakeIntelSklBoard board(device_id, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load(name);
  MediaModel model(engine, board.arena());
  model.files = {file};
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    Frame out;
    CHECK(decode_one(*d, file, &out, 1234));
    if (on_engine) {
      CHECK(j->pictures_decoded() == 1 && j->pictures_on_cpu() == 0 && j->pictures_failed() == 0 && model.pictures == 1);
      CHECK(model.outputs.size() == 1);
      const bool ok = model.outputs.size() == 1 && matches(out, model.outputs[0]);
      if (!ok) printf("  %s: the picture differs from the model's\n", name);
      CHECK(ok);
      // The luma is the CPU decoder's (only the chroma is brought to 4:2:0 another way).
      const Components ref = decode_components(board.arena(), view(file));
      bool luma = ref.ok && out.width == ref.width && out.height == ref.height;
      for (uint32_t y = 0; luma && y < ref.height; ++y)
        for (uint32_t x = 0; x < ref.width; ++x) luma = luma && out.bytes[size_t(y) * ref.width + x] == ref.at(0, x, y);
      CHECK(luma);
      CHECK((j->last_status().frame_crc >> 16) == 0xC0DEu && j->engine() == Engine::Vcs0);
      printf("  %s: %ux%u chroma type %u, %u scans (%u interleaved, %u restart intervals)\n", name, out.width, out.height,
             unsigned(j->last_frame().chroma), model.scans, model.interleaved, model.restarts);
    } else {
      CHECK(j->pictures_decoded() == 0 && j->pictures_on_cpu() == 1 && model.pictures == 0 && engine.batches().empty());
      Frame want;
      CHECK(cpu_frame(board.arena(), view(file), PixelFormat::I420, &want) && want.bytes == out.bytes);
    }
    CHECK(d->statistics().errors == 0 && d->statistics().frames == 1 && d->statistics().packets == 1);
  }
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// NV12 and BGRA output: the session's I420 picture converted.
void test_output_formats() {
  FakeIntelSklBoard board(0x5912, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load("jpeg_pil_422");
  MediaModel model(engine, board.arena());
  model.files = {file, file};
  for (PixelFormat format : {PixelFormat::Nv12, PixelFormat::Bgra8888}) {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config(format));
    CHECK(d);
    if (!d) return;
    Frame out;
    CHECK(decode_one(*d, file, &out));
    CHECK(d->output_format().pixel_format == format && out.format == format);
    CHECK(!model.outputs.empty());
    if (model.outputs.empty()) return;
    const Expected& e = model.outputs.back();
    VideoFrameBuffer i420(board.arena()), want(board.arena());
    CHECK(i420.allocate({e.width, e.height, PixelFormat::I420}) && want.allocate({e.width, e.height, format}));
    std::vector<uint8_t> planes = e.y;
    planes.insert(planes.end(), e.u.begin(), e.u.end());
    planes.insert(planes.end(), e.v.begin(), e.v.end());
    CHECK(i420.plane(0).copy_from(ConstByteView(e.y.data(), e.y.size())) && i420.plane(1).copy_from(ConstByteView(e.u.data(), e.u.size())) &&
          i420.plane(2).copy_from(ConstByteView(e.v.data(), e.v.size())));
    CHECK(convert_frame(i420.frame(), want));
    CHECK(take(want.frame()).bytes == out.bytes);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// One session, many files: sizes and kinds change from packet to packet; a file the engine cannot take in the middle.
void test_stream() {
  FakeIntelSklBoard board(0x3E92, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const char* names[] = {"jpeg_pil_grey", "jpeg_pil_big", "jpeg_own_411", "jpeg_pil_prog", "jpeg_own_scans", "jpeg_pil_420", "jpeg_own_split", "jpeg_pil_444"};
  MediaModel model(engine, board.arena());
  std::vector<std::vector<uint8_t>> files;
  for (const char* n : names) {
    files.push_back(load(n));
    if (verdict_of(files.back()) == SklJpegVerdict::Engine) model.files.push_back(files.back());
  }
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    size_t engine_index = 0;
    for (size_t i = 0; i < files.size(); ++i) {
      Frame out;
      CHECK(decode_one(*d, files[i], &out, int64_t(i) * 40000));
      if (verdict_of(files[i]) == SklJpegVerdict::Engine) {
        CHECK(engine_index < model.outputs.size() && matches(out, model.outputs[engine_index]));
        ++engine_index;
      } else {
        Frame want;
        CHECK(cpu_frame(board.arena(), view(files[i]), PixelFormat::I420, &want) && want.bytes == out.bytes);
      }
    }
    CHECK(j->pictures_decoded() == 6 && j->pictures_on_cpu() == 2 && model.pictures == 6);
    // A second submit before receive is refused as full; reset() drops the picture.
    model.files.push_back(files[0]);
    VideoPacket p;
    p.data = view(files[0]);
    CHECK(d->submit(p) == SubmitResult::Accepted && d->submit(p) == SubmitResult::Full);
    d->reset();
    VideoFrame f;
    CHECK(!d->receive(&f));
    CHECK(d->statistics().frames == files.size() && d->statistics().errors == 0 && d->statistics().packets == files.size() + 1);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// GT3: the second session goes to VCS1, whose batches store VCS1's status registers.
void test_vcs1() {
  FakeIntelSklBoard board(0x1926, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load("jpeg_own_mixed");
  MediaModel model(engine, board.arena());
  model.files = {file};
  {
    UniquePointer<IVideoDecoder> a = instance->video_codec()->create_decoder(jpeg_config());
    UniquePointer<IVideoDecoder> b = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(as_jpeg(a.get())->engine() == Engine::Vcs0 && as_jpeg(b.get())->engine() == Engine::Vcs1);
    Frame out;
    CHECK(decode_one(*b, file, &out));
    CHECK(model.vcs1_pictures == 1 && model.outputs.size() == 1 && matches(out, model.outputs[0]));
    CHECK((as_jpeg(b.get())->last_status().frame_crc >> 16) == 0xC0DEu);
    bool on_vcs1 = !engine.batches().empty();
    for (const FakeIntelSklMedia::Batch& batch : engine.batches()) on_vcs1 = on_vcs1 && batch.base == kVcs1Base;
    CHECK(on_vcs1);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_error_flag() {
  FakeIntelSklBoard board(0x5A84, 0x7);   // Broxton: LP, no LLC
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load("jpeg_pil_rst");
  MediaModel model(engine, board.arena());
  model.files = {file};
  model.error_flags = 0x10;
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    Frame out;
    CHECK(decode_one(*d, file, &out));
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    CHECK(j->pictures_flagged() == 1 && j->last_status().error_flags == 0x10 && d->statistics().errors == 1);
    CHECK(model.outputs.size() == 1 && matches(out, model.outputs[0]));
  }
  report(model, engine);
  instance->stop();
}

// A picture that does not end: it and the next are decoded by the CPU decoder (the second without a batch, the session's memory still
// the engine's); after the GT reset the engine again.
void test_hang() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  const std::vector<uint8_t> file = load("jpeg_pil_444");
  MediaModel model(engine, board.arena());
  model.files = {file, file, file, file};
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    Frame want, out;
    CHECK(cpu_frame(board.arena(), view(file), PixelFormat::I420, &want));
    CHECK(decode_one(*d, file, &out) && j->pictures_decoded() == 1);
    board.hang(kVcs0Base);
    CHECK(decode_one(*d, file, &out) && out.bytes == want.bytes);
    CHECK(j->pictures_failed() == 1 && j->session().pictures_run() == 2);
    model.skip();
    const size_t runs = engine.batches().size();
    CHECK(decode_one(*d, file, &out) && out.bytes == want.bytes);
    CHECK(j->pictures_failed() == 2 && j->session().pictures_run() == 2 && engine.batches().size() == runs);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    CHECK(decode_one(*d, file, &out) && j->pictures_decoded() == 2);
    CHECK(!model.outputs.empty() && matches(out, model.outputs.back()));
    CHECK(d->statistics().errors == 0 && d->statistics().frames == 4);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_suspend_resume() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load("jpeg_own_422v");
  MediaModel model(engine, board.arena());
  model.files = {file, file};
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    Frame out, want;
    CHECK(decode_one(*d, file, &out));
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    // While suspended: the CPU decoder (this file it decodes too, 1 x 2 sampling is within its 2 x 2).
    CHECK(decode_one(*d, file, &out) && j->pictures_failed() == 1 && engine.batches().size() == runs);
    CHECK(cpu_frame(board.arena(), view(file), PixelFormat::I420, &want) && want.bytes == out.bytes);
    CHECK(instance->resume());
    CHECK(decode_one(*d, file, &out) && j->pictures_decoded() == 2 && model.outputs.size() == 2 && matches(out, model.outputs[1]));
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// The instance stopped under a live session: later files go to the CPU decoder; a file only the engine can take (4:1:1) fails.
void test_stop_under_session() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load("jpeg_pil_420"), only_engine = load("jpeg_own_411");
  MediaModel model(engine, board.arena());
  model.files = {file};
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
  CHECK(d);
  if (!d) return;
  Frame out, want;
  CHECK(decode_one(*d, file, &out) && as_jpeg(d.get())->pictures_decoded() == 1);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  CHECK(decode_one(*d, file, &out) && as_jpeg(d.get())->pictures_failed() == 1);
  CHECK(cpu_frame(board.arena(), view(file), PixelFormat::I420, &want) && want.bytes == out.bytes);
  VideoPacket p;
  p.data = view(only_engine);
  CHECK(d->submit(p) == SubmitResult::Invalid && d->statistics().errors == 1);
  d.reset();
  report(model, engine);
}

// Device memory failing at each allocation of the first picture: that picture goes to the CPU decoder, nothing leaks, and the next
// picture is the engine's.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 12; ++fail_at) {
    FakeIntelSklBoard board(0x1912, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    const std::vector<uint8_t> file = load("jpeg_pil_420");
    MediaModel model(engine, board.arena());
    model.files = {file, file};
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
      CHECK(d);
      if (!d) return;
      IntelSklJpegDecoder* j = as_jpeg(d.get());
      Frame out, want;
      board.arena().fail_after(fail_at, true);
      CHECK(decode_one(*d, file, &out));
      board.arena().clear_failures();
      if (j->pictures_failed() == 1) {
        CHECK(cpu_frame(board.arena(), view(file), PixelFormat::I420, &want) && want.bytes == out.bytes);
        if (model.pictures == 1) model.skip();   // (not reached: a failure before the batch ran)
      } else {
        CHECK(j->pictures_decoded() == 1);
      }
      CHECK(decode_one(*d, file, &out) && j->pictures_decoded() >= 1);
      CHECK(!model.outputs.empty() && matches(out, model.outputs.back()));
    }
    CHECK(board.arena().live_device_allocations() == live);
    report(model, engine);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged files: every file either is decoded (by the engine or the CPU decoder) or refused, nothing is read or written out of bounds
// (the sanitizers), and the streamer sees only well-formed batches.
void test_damaged(const char* name, uint32_t seed) {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::vector<uint8_t> file = load(name);
  MediaModel model(engine, board.arena());
  model.lenient = true;
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    uint32_t x = seed, accepted = 0, refused = 0;
    for (int i = 0; i < 40; ++i) {
      std::vector<uint8_t> bad = file;
      for (int k = 0; k < 1 + i % 3; ++k) {
        x = x * 1103515245u + 12345u;
        bad[(x >> 8) % bad.size()] ^= uint8_t(1u << ((x >> 4) & 7));
      }
      if (i % 5 == 4) bad.resize(bad.size() * (i % 7 + 1) / 8);
      VideoPacket p;
      p.data = view(bad);
      if (d->submit(p) == SubmitResult::Accepted) {
        VideoFrame f;
        CHECK(d->receive(&f));
        ++accepted;
      } else {
        ++refused;
      }
    }
    IntelSklJpegDecoder* j = as_jpeg(d.get());
    CHECK(accepted + refused == 40 && j->pictures_decoded() == model.pictures);
    printf("  %s damaged: %u decoded (%llu on the engine), %u refused\n", name, accepted, (unsigned long long)j->pictures_decoded(), refused);
  }
  CHECK(engine.errors() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    test_parser();
    test_files_parse();
    test_layout_and_read_back(board.arena());
    test_workaround_slice(board.arena());
  }
  test_device();
  // libjpeg's files.
  test_file(0x1912, "jpeg_pil_420", true);
  test_file(0x5912, "jpeg_pil_422", true);
  test_file(0x3E92, "jpeg_pil_444", true);
  test_file(0x1912, "jpeg_pil_411", true);
  test_file(0x5A84, "jpeg_pil_grey", true);
  test_file(0x1912, "jpeg_pil_rst", true);
  test_file(0x5912, "jpeg_pil_opt", true);
  test_file(0x1912, "jpeg_pil_q100", true);
  test_file(0x1912, "jpeg_pil_big", true);
  // This unit's files.
  test_file(0x1912, "jpeg_own_422v", true);
  test_file(0x5912, "jpeg_own_422h4y", true);
  test_file(0x1912, "jpeg_own_422v4y", true);
  test_file(0x5A84, "jpeg_own_411", true);
  test_file(0x1912, "jpeg_own_scans", true);
  test_file(0x3E92, "jpeg_own_mixed", true);
  test_file(0x1912, "jpeg_own_chroma_first", true);
  test_file(0x1912, "jpeg_own_grey_h2", true);
  test_file(0x1912, "jpeg_own_dqt16", true);
  test_file(0x1912, "jpeg_own_ids", true);
  test_file(0x1912, "jpeg_own_8192", true);
  // The CPU decoder's.
  test_file(0x1912, "jpeg_pil_prog", false);
  test_file(0x1912, "jpeg_own_split", false);
  test_file(0x1912, "jpeg_own_bigq", false);
  test_file(0x1912, "jpeg_own_21_21", false);
  test_file(0x1912, "jpeg_own_wide", false);
  test_output_formats();
  test_stream();
  test_vcs1();
  test_error_flag();
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  test_damaged("jpeg_pil_420", 1);
  test_damaged("jpeg_own_scans", 2);
  test_damaged("jpeg_own_411", 3);
  if (g_failed) {
    printf("IntelSklJpegTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklJpegTest: all passed\n");
  return 0;
}
