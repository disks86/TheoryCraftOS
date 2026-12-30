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

// The Gen8 Motion JPEG decode session (IntelGen8JpegDecoder; docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3 "JPEG", 13.5).
//
//  - gen8_jpeg_parse on files this test writes itself (every sampling layout of the engine, interleaved and per-component scans,
//    restart markers, tables given or left to T.81 K.3, table selectors 2 and 3) and on the files of tests/data/IntelGen8 (written
//    by libjpeg through make_jpeg_fixtures.py): the verdict, the picture state, both Huffman tables, the quantisers in raster order and
//    every scan, all computed here from the file independently of the unit. The files the engine cannot take (progressive, 12-bit,
//    16-bit tables, arithmetic coding, two or four components, other sampling, Cb and Cr on different tables, tables changed between
//    scans, DC codes longer than 12 bits, too large, DNL) go to the CPU; truncations at every length and every bit flipped of a file
//    never crash and never give an engine picture whose scans leave the file.
//  - the surface layout and the conversion of the planes to I420 against a reference written here.
//  - the session on the GPU model with a media model in place of the engine: every command of the picture checked against the file
//    (pipe mode, three-plane surface, buffers mapped, picture state, tables, each scan's data in the bitstream buffer), then planes
//    written with a known pattern, which the session must hand back converted exactly. Also: a file the engine cannot take decoded
//    by the CPU (the same picture as JpegDecoder gives), a hang and memory running out at every allocation (each picture still
//    decoded, by the CPU; nothing leaked), an error report, suspend, GT3's second engine.
//
// This does not show that the real engine decodes anything: the model checks the commands the document gives.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8JpegDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"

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

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// ---------------------------------------------------------------- the test's own reading of a JPEG file

const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                             41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                             30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

struct HTable {
  std::vector<uint8_t> bits, values;   // 16 counts, the values
};

struct ExpectedScan {
  uint32_t offset = 0, size = 0, mcus = 0, mask = 0, restart = 0;
  bool interleaved = false;
};

struct Expected {
  uint32_t width = 0, height = 0, count = 0;
  int h[3] = {}, v[3] = {}, tq[3] = {};
  uint32_t format = 0, wb = 0, hb = 0, dx = 1, dy = 1;
  HTable dc[2], ac[2];        // per engine table ID
  uint8_t raster[3][64] = {};
  std::vector<ExpectedScan> scans;
};

// K.3 as a DHT body (the same tables the unit uses for a file without DHT, written out here from T.81 again).
std::vector<uint8_t> k3_tables() {
  std::vector<uint8_t> d = {0x00, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
                            0x01, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
  const uint8_t ac0[] = {0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D};
  const uint8_t ac0v[] = {
      0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
      0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
      0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
      0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
      0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
      0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
      0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};
  const uint8_t ac1[] = {0x11, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
  const uint8_t ac1v[] = {
      0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
      0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
      0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
      0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
      0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
      0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
      0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};
  d.insert(d.end(), ac0, ac0 + 17);
  d.insert(d.end(), ac0v, ac0v + 162);
  d.insert(d.end(), ac1, ac1 + 17);
  d.insert(d.end(), ac1v, ac1v + 162);
  return d;
}

// The expectation for an engine-decodable file: its markers read by this test (only the forms this test's files and libjpeg's use).
bool expect(const std::vector<uint8_t>& f, Expected* e) {
  HTable dc[4], ac[4];
  uint8_t quant[4][64] = {};
  const std::vector<uint8_t> k3 = k3_tables();
  auto load_dht = [&](const uint8_t* p, size_t n) {
    size_t at = 0;
    while (at < n) {
      const int tc = p[at] >> 4, th = p[at] & 15;
      HTable t;
      t.bits.assign(p + at + 1, p + at + 17);
      int total = 0;
      for (uint8_t b : t.bits) total += b;
      t.values.assign(p + at + 17, p + at + 17 + total);
      (tc ? ac : dc)[th] = t;
      at += 17 + total;
    }
  };
  load_dht(k3.data(), k3.size());
  uint32_t restart = 0;
  int hmax = 1, vmax = 1;
  bool set[2] = {false, false};
  size_t at = 2;
  while (at + 4 <= f.size()) {
    const int m = f[at + 1];
    if (m == 0xD9) break;
    const size_t len = (size_t(f[at + 2]) << 8) | f[at + 3];
    const uint8_t* s = f.data() + at + 4;
    if (m == 0xC4) load_dht(s, len - 2);
    if (m == 0xDB)
      for (size_t k = 0; k < len - 2; k += 65) memcpy(quant[s[k] & 15], s + k + 1, 64);
    if (m == 0xDD) restart = (uint32_t(s[0]) << 8) | s[1];
    if (m == 0xC0 || m == 0xC1) {
      e->height = (uint32_t(s[1]) << 8) | s[2];
      e->width = (uint32_t(s[3]) << 8) | s[4];
      e->count = s[5];
      for (uint32_t k = 0; k < e->count; ++k) {
        e->h[k] = s[7 + 3 * k] >> 4;
        e->v[k] = s[7 + 3 * k] & 15;
        e->tq[k] = s[8 + 3 * k];
        hmax = std::max(hmax, e->h[k]);
        vmax = std::max(vmax, e->v[k]);
      }
    }
    if (m == 0xDA) {
      const int ns = s[0];
      ExpectedScan scan;
      scan.offset = uint32_t(at + 2 + len);
      size_t end = scan.offset;
      while (!(f[end] == 0xFF && f[end + 1] != 0 && (f[end + 1] < 0xD0 || f[end + 1] > 0xD7))) ++end;
      scan.size = uint32_t(end - scan.offset);
      scan.interleaved = ns != 1;
      scan.restart = restart;
      int single = 0;
      for (int i = 0; i < ns; ++i) {
        int k = 0;
        while (s[1 + 2 * i] != f[0] && false) ++k;   // (the component ids of this test's files are 1, 2, 3 in frame order)
        for (k = 0; k < 3; ++k) {
          // The frame header's component k has the id at its position in the SOF; find it again here.
          size_t sof = 2;
          while (!(f[sof] == 0xFF && (f[sof + 1] == 0xC0 || f[sof + 1] == 0xC1))) sof += 2 + ((size_t(f[sof + 2]) << 8) | f[sof + 3]);
          if (f[sof + 10 + 3 * k] == s[1 + 2 * i]) break;
        }
        scan.mask |= 1u << k;
        single = k;
        const int id = k == 0 ? 0 : 1;
        if (!set[id]) {
          e->dc[id] = dc[s[2 + 2 * i] >> 4];
          e->ac[id] = ac[s[2 + 2 * i] & 15];
          set[id] = true;
        }
        for (int j = 0; j < 64; ++j) e->raster[k][kZigzag[j]] = quant[e->tq[k]][j];
      }
      auto cd = [](uint32_t a, uint32_t b) { return (a + b - 1) / b; };
      scan.mcus = ns != 1 ? cd(e->width, 8 * hmax) * cd(e->height, 8 * vmax)
                          : cd(cd(e->width * e->h[single], hmax), 8) * cd(cd(e->height * e->v[single], vmax), 8);
      e->scans.push_back(scan);
      at = end;
      continue;
    }
    at += 2 + len;
  }
  // The engine's format and size in blocks (13.3; the codes as the status file gives them).
  auto cd = [](uint32_t a, uint32_t b) { return (a + b - 1) / b; };
  if (e->count == 1) {
    e->format = 0;
  } else {
    const int key[4] = {e->h[0], e->v[0], e->h[1], e->v[1]};
    const struct { int k[4]; uint32_t format, dx, dy; } rows[] = {
        {{2, 2, 1, 1}, 1, 2, 2}, {{2, 1, 1, 1}, 2, 2, 1}, {{1, 1, 1, 1}, 3, 1, 1}, {{4, 1, 1, 1}, 4, 4, 1},
        {{1, 2, 1, 1}, 5, 1, 2}, {{2, 2, 1, 2}, 6, 2, 1}, {{2, 2, 2, 1}, 7, 1, 2}};
    bool found = false;
    for (const auto& r : rows)
      if (memcmp(r.k, key, sizeof key) == 0) {
        e->format = r.format;
        e->dx = r.dx;
        e->dy = r.dy;
        found = true;
      }
    if (!found) return false;
  }
  if (e->format == 0 || e->format == 3 || e->format == 5) {
    e->wb = cd(e->width, 8);
    e->hb = cd(e->height, 8);
  } else if (e->format == 4) {
    e->wb = cd(e->width, 32) * 4;
    e->hb = cd(e->height, 32) * 4;
  } else {
    e->wb = cd(e->width, 16) * 2;
    e->hb = cd(e->height, 16) * 2;
  }
  return true;
}

// ---------------------------------------------------------------- files written by the test

struct SynthScan {
  std::vector<int> components;   // indices into the frame's components
  int td = 0, ta = 0;            // selectors of every component of the scan; chroma uses td_chroma when set
  int td_chroma = -1, ta_chroma = -1;
};
struct Synth {
  uint32_t width = 48, height = 32;
  std::vector<std::array<int, 2>> sampling = {{2, 2}, {1, 1}, {1, 1}};
  int sof = 0xC0, precision = 8;
  bool dht = true, wide_quant = false, dnl = false;
  uint32_t restart = 0;
  std::vector<SynthScan> scans = {SynthScan{{0, 1, 2}}};
  std::vector<std::vector<uint8_t>> extra_dht;   // DHT bodies written before scan n (index), empty: none
  uint32_t seed = 1;
  int progressive = 0;   // Ss/Se for the first scan (0: sequential 0..63)
};

void put16(std::vector<uint8_t>& d, uint32_t v) {
  d.push_back(uint8_t(v >> 8));
  d.push_back(uint8_t(v));
}

std::vector<uint8_t> synth(const Synth& s) {
  std::vector<uint8_t> d = {0xFF, 0xD8, 0xFF, 0xE0};
  put16(d, 6);
  d.insert(d.end(), {'J', 'F', 'I', 'F'});
  // Quantisers 0 and 1 (zig-zag order), 8- or 16-bit.
  for (int t = 0; t < 2; ++t) {
    d.insert(d.end(), {0xFF, 0xDB});
    put16(d, 2 + 1 + (s.wide_quant ? 128 : 64));
    d.push_back(uint8_t((s.wide_quant ? 0x10 : 0) | t));
    for (int i = 0; i < 64; ++i) {
      if (s.wide_quant) d.push_back(0);
      d.push_back(uint8_t(1 + i * (t + 1) % 97));
    }
  }
  if (s.dht) {   // the K.3 tables with two DC values swapped, so that they differ from what the unit would take by default
    std::vector<uint8_t> t = k3_tables();
    std::swap(t[17], t[18]);
    std::swap(t[29 + 17], t[29 + 19]);
    d.insert(d.end(), {0xFF, 0xC4});
    put16(d, uint32_t(2 + t.size()));
    d.insert(d.end(), t.begin(), t.end());
  }
  if (s.restart) {
    d.insert(d.end(), {0xFF, 0xDD});
    put16(d, 4);
    put16(d, s.restart);
  }
  d.insert(d.end(), {0xFF, uint8_t(s.sof)});
  put16(d, uint32_t(8 + 3 * s.sampling.size()));
  d.push_back(uint8_t(s.precision));
  put16(d, s.dnl ? 0 : s.height);
  put16(d, s.width);
  d.push_back(uint8_t(s.sampling.size()));
  for (size_t k = 0; k < s.sampling.size(); ++k) {
    d.push_back(uint8_t(k + 1));
    d.push_back(uint8_t((s.sampling[k][0] << 4) | s.sampling[k][1]));
    d.push_back(k == 0 ? 0 : 1);
  }
  uint32_t rnd = s.seed * 2654435761u + 7;
  for (size_t n = 0; n < s.scans.size(); ++n) {
    if (n < s.extra_dht.size() && !s.extra_dht[n].empty()) {
      d.insert(d.end(), {0xFF, 0xC4});
      put16(d, uint32_t(2 + s.extra_dht[n].size()));
      d.insert(d.end(), s.extra_dht[n].begin(), s.extra_dht[n].end());
    }
    const SynthScan& sc = s.scans[n];
    d.insert(d.end(), {0xFF, 0xDA});
    put16(d, uint32_t(6 + 2 * sc.components.size()));
    d.push_back(uint8_t(sc.components.size()));
    for (int k : sc.components) {
      d.push_back(uint8_t(k + 1));
      const int td = k != 0 && sc.td_chroma >= 0 ? sc.td_chroma : sc.td, ta = k != 0 && sc.ta_chroma >= 0 ? sc.ta_chroma : sc.ta;
      d.push_back(uint8_t((td << 4) | ta));
    }
    d.push_back(n == 0 && s.progressive ? 0 : 0);
    d.push_back(n == 0 && s.progressive ? uint8_t(s.progressive) : 63);
    d.push_back(0);
    // Entropy-coded bytes: every 0xFF stuffed with 0x00, a restart marker every 40 bytes when restarts are on.
    for (int i = 0; i < 200 + int(n) * 17; ++i) {
      rnd = rnd * 1103515245u + 12345u;
      const uint8_t b = uint8_t(rnd >> 16);
      d.push_back(b);
      if (b == 0xFF) d.push_back(0x00);
      if (s.restart && i % 40 == 39) d.insert(d.end(), {0xFF, uint8_t(0xD0 + (i / 40) % 8)});
    }
  }
  if (s.dnl) {
    d.insert(d.end(), {0xFF, 0xDC});
    put16(d, 4);
    put16(d, s.height);
  }
  d.insert(d.end(), {0xFF, 0xD9});
  return d;
}

// The unit's parse of `file` against this test's own reading.
void check_engine_parse(const std::vector<uint8_t>& file, const char* what) {
  Gen8JpegStream st;
  const Gen8JpegVerdict v = gen8_jpeg_parse(view(file), &st);
  CHECK(v == Gen8JpegVerdict::Engine);
  if (v != Gen8JpegVerdict::Engine) {
    printf("  %s: not for the engine\n", what);
    return;
  }
  Expected e;
  CHECK(expect(file, &e));
  CHECK(st.width == e.width && st.height == e.height && st.component_count == e.count);
  CHECK(st.picture.input_format == e.format && st.picture.width_blocks == e.wb && st.picture.height_blocks == e.hb);
  CHECK(st.picture.rotation == 0 && st.picture.output_format == 0);
  CHECK(st.luma_width == e.wb * 8 && st.luma_height == e.hb * 8);
  CHECK(st.huffman_count == (e.count == 3 ? 2u : 1u) && st.quant_count == e.count);
  for (uint32_t id = 0; id < st.huffman_count; ++id) {
    const Gen8JpegHuffman& h = st.huffman[id];
    CHECK(h.id == id);
    CHECK(memcmp(h.dc_bits, e.dc[id].bits.data(), 12) == 0 && memcmp(h.ac_bits, e.ac[id].bits.data(), 16) == 0);
    CHECK(e.dc[id].values.size() <= 12 && memcmp(h.dc_values, e.dc[id].values.data(), e.dc[id].values.size()) == 0);
    CHECK(e.ac[id].values.size() <= 162 && memcmp(h.ac_values, e.ac[id].values.data(), e.ac[id].values.size()) == 0);
  }
  for (uint32_t k = 0; k < st.quant_count; ++k) CHECK(st.quant[k].type == k && memcmp(st.quant[k].raster, e.raster[k], 64) == 0);
  CHECK(st.scan_count == e.scans.size());
  for (uint32_t n = 0; n < st.scan_count && n < e.scans.size(); ++n) {
    const Gen8JpegScan& s = st.scans[n];
    const ExpectedScan& x = e.scans[n];
    CHECK(s.offset == x.offset && s.size == x.size && s.mcu_count == x.mcus && s.components == x.mask && s.interleaved == x.interleaved);
    CHECK(s.mcu_column == 0 && s.mcu_row == 0 && s.restart_interval == x.restart);
  }
}

void test_parse_engine_files() {
  // Every sampling layout of the engine.
  const std::vector<std::array<int, 2>> layouts[] = {
      {{2, 2}, {1, 1}, {1, 1}}, {{2, 1}, {1, 1}, {1, 1}}, {{1, 1}, {1, 1}, {1, 1}}, {{4, 1}, {1, 1}, {1, 1}},
      {{1, 2}, {1, 1}, {1, 1}}, {{2, 2}, {1, 2}, {1, 2}}, {{2, 2}, {2, 1}, {2, 1}}, {{1, 1}}, {{2, 2}}};
  const uint32_t sizes[][2] = {{48, 32}, {33, 17}, {1, 1}, {4096, 8}, {100, 4096}};
  for (const auto& l : layouts)
    for (const auto& size : sizes) {
      Synth s;
      s.sampling = l;
      s.width = size[0];
      s.height = size[1];
      if (l.size() == 1) s.scans = {SynthScan{{0}}};
      check_engine_parse(synth(s), "layout");
    }
  // One scan per component, restart markers, K.3 tables (no DHT), tables 2 and 3 named by the scans.
  Synth s;
  s.scans = {SynthScan{{0}}, SynthScan{{1}}, SynthScan{{2}}};
  s.restart = 3;
  check_engine_parse(synth(s), "three scans");
  s.scans = {SynthScan{{0}}, SynthScan{{1, 2}, 1, 1}};
  s.dht = false;
  check_engine_parse(synth(s), "two scans, K.3");
  {
    Synth t;
    std::vector<uint8_t> dht = k3_tables();   // redefine tables 2 and 3 as copies of 0 and 1, and name them
    for (size_t i = 0; i < dht.size();) {
      const int total = [&] { int n = 0; for (int k = 1; k <= 16; ++k) n += dht[i + k]; return n; }();
      dht[i] = uint8_t(dht[i] + 2);
      i += 17 + total;
    }
    t.extra_dht = {dht};
    t.scans = {SynthScan{{0, 1, 2}, 2, 2, 3, 3}};
    check_engine_parse(synth(t), "selectors 2 and 3");
  }
  // SOF1 (extended sequential) is the same for the engine.
  Synth ext;
  ext.sof = 0xC1;
  check_engine_parse(synth(ext), "SOF1");
  // libjpeg's files.
  for (const char* name : {"jpeg420", "jpeg422", "jpeg444", "jpeg_grey", "jpeg_odd", "jpeg_restart", "jpeg_optimized"}) {
    const std::string path = std::string("tests/data/IntelGen8/") + name + ".jpg";
    const std::vector<uint8_t> f = read_file(path.c_str());
    CHECK(!f.empty());
    if (!f.empty()) check_engine_parse(f, name);
  }
  const std::vector<uint8_t> mjpeg = read_file("tests/data/mjpeg_standard_tables.jpg");   // no DHT: K.3
  CHECK(!mjpeg.empty());
  if (!mjpeg.empty()) check_engine_parse(mjpeg, "mjpeg without DHT");
}

void test_parse_cpu_files() {
  auto verdict = [](const std::vector<uint8_t>& f) {
    Gen8JpegStream st;
    return gen8_jpeg_parse(view(f), &st);
  };
  const auto cpu = [&](const Synth& s, const char* what) {
    const Gen8JpegVerdict v = verdict(synth(s));
    if (v != Gen8JpegVerdict::Cpu) printf("  %s: verdict %d\n", what, int(v));
    CHECK(v == Gen8JpegVerdict::Cpu);
  };
  Synth s;
  s.sof = 0xC2;
  s.progressive = 5;
  cpu(s, "progressive");
  s = Synth{};
  s.sof = 0xC9;
  cpu(s, "arithmetic");
  s = Synth{};
  s.sof = 0xC3;
  cpu(s, "lossless");
  s = Synth{};
  s.precision = 12;
  cpu(s, "12-bit");
  s = Synth{};
  s.wide_quant = true;
  cpu(s, "16-bit quantisers");
  s = Synth{};
  s.sampling = {{1, 1}, {1, 1}};
  s.scans = {SynthScan{{0, 1}}};
  cpu(s, "two components");
  s = Synth{};
  s.sampling = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
  s.scans = {SynthScan{{0, 1, 2, 3}}};
  cpu(s, "four components");
  s = Synth{};
  s.sampling = {{2, 2}, {2, 1}, {1, 1}};
  cpu(s, "Cb and Cr sampled differently");
  s = Synth{};
  s.sampling = {{3, 1}, {1, 1}, {1, 1}};
  cpu(s, "3x1 luma");
  s = Synth{};
  s.sampling = {{2, 2}, {2, 2}, {2, 2}};
  cpu(s, "2x2 everywhere");
  s = Synth{};
  s.width = 4097;
  cpu(s, "too wide");
  s = Synth{};
  s.height = 4100;
  cpu(s, "too tall");
  s = Synth{};
  s.dnl = true;
  cpu(s, "DNL");
  {   // Cb and Cr on different tables (with different contents): the engine has one chroma table.
    Synth t;
    t.dht = false;
    t.scans = {SynthScan{{0}}, SynthScan{{1}, 1, 1}, SynthScan{{2}, 0, 0}};
    cpu(t, "Cb and Cr on different tables");
  }
  {   // A table changed between two scans of the same engine table.
    Synth t;
    t.scans = {SynthScan{{0}}, SynthScan{{1}, 1, 1}, SynthScan{{2}, 1, 1}};
    std::vector<uint8_t> dht = k3_tables();
    dht.resize(29 * 2);   // the DC tables only
    std::swap(dht[29 + 20], dht[29 + 21]);
    t.extra_dht = {{}, {}, dht};
    cpu(t, "a table changed between scans");
  }
  {   // A DC table with a 13-bit code (the command holds lengths 1 to 12).
    Synth t;
    t.dht = false;
    std::vector<uint8_t> dht = {0x00, 0, 1, 5, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    t.extra_dht = {dht};
    cpu(t, "13-bit DC code");
  }
  {   // A DAC segment (arithmetic conditioning).
    std::vector<uint8_t> f = synth(Synth{});
    const uint8_t dac[] = {0xFF, 0xCC, 0x00, 0x04, 0x00, 0x11};
    f.insert(f.begin() + 2, dac, dac + 6);
    CHECK(verdict(f) == Gen8JpegVerdict::Cpu);
  }
  const std::vector<uint8_t> progressive = read_file("tests/data/IntelGen8/jpeg_progressive.jpg");
  CHECK(!progressive.empty() && verdict(progressive) == Gen8JpegVerdict::Cpu);
}

void test_parse_damaged() {
  auto verdict = [](const std::vector<uint8_t>& f, Gen8JpegStream* st) { return gen8_jpeg_parse(view(f), st); };
  Gen8JpegStream st;
  // Not a JPEG, no frame, a scan before the frame, a component never coded, a scan without data, a second frame.
  CHECK(verdict({}, &st) == Gen8JpegVerdict::Invalid);
  CHECK(verdict({0xFF, 0xD8, 0xFF, 0xD9}, &st) == Gen8JpegVerdict::Invalid);
  CHECK(verdict({0x89, 'P', 'N', 'G'}, &st) == Gen8JpegVerdict::Invalid);
  Synth s;
  s.scans = {SynthScan{{0}}, SynthScan{{1}}};
  CHECK(verdict(synth(s), &st) == Gen8JpegVerdict::Invalid);
  s.scans = {SynthScan{{0, 1, 2}}, SynthScan{{1}}};   // Cb twice
  CHECK(verdict(synth(s), &st) == Gen8JpegVerdict::Invalid);
  {
    std::vector<uint8_t> f = synth(Synth{});
    // A selector of an undefined table (2): rewrite the first scan's Td/Ta of component 1.
    for (size_t i = 0; i + 6 < f.size(); ++i)
      if (f[i] == 0xFF && f[i + 1] == 0xDA) {
        f[i + 7] = 0x22;
        break;
      }
    CHECK(verdict(f, &st) == Gen8JpegVerdict::Invalid);
  }
  // Every truncation of every file: nothing read beyond the end; an engine verdict keeps every scan inside the file.
  std::vector<std::vector<uint8_t>> files = {synth(Synth{}), read_file("tests/data/IntelGen8/jpeg_restart.jpg"),
                                             read_file("tests/data/IntelGen8/jpeg_grey.jpg")};
  Synth three;
  three.scans = {SynthScan{{0}}, SynthScan{{1}}, SynthScan{{2}}};
  files.push_back(synth(three));
  uint32_t engine = 0, total = 0;
  for (const std::vector<uint8_t>& f : files) {
    for (size_t n = 0; n < f.size(); ++n) {
      std::vector<uint8_t> cut(f.begin(), f.begin() + long(n));   // its own allocation: ASan sees a read past it
      const Gen8JpegVerdict v = verdict(cut, &st);
      ++total;
      if (v != Gen8JpegVerdict::Engine) continue;
      ++engine;
      for (uint32_t k = 0; k < st.scan_count; ++k) CHECK(uint64_t{st.scans[k].offset} + st.scans[k].size < cut.size());
    }
    // Every bit of the file flipped.
    for (size_t i = 0; i < f.size(); ++i)
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> g = f;
        g[i] ^= uint8_t(1u << bit);
        const Gen8JpegVerdict v = verdict(g, &st);
        ++total;
        if (v != Gen8JpegVerdict::Engine) continue;
        ++engine;
        for (uint32_t k = 0; k < st.scan_count; ++k) CHECK(uint64_t{st.scans[k].offset} + st.scans[k].size < g.size());
        CHECK(st.width >= 1 && st.width <= 4096 && st.height >= 1 && st.height <= 4096 && st.scan_count >= 1);
        CHECK(st.huffman_count >= 1 && st.huffman_count <= 2 && st.quant_count == st.component_count);
      }
  }
  // A truncated file stops at the end of its last whole scan: it is still the engine's when every scan ended at a marker.
  CHECK(engine > 0 && total > 1000);
}

// ---------------------------------------------------------------- layout and conversion

uint8_t pattern(uint32_t plane, uint32_t x, uint32_t y, uint32_t seed) { return uint8_t(x * 3 + y * 5 + plane * 70 + seed * 11 + (x * y) % 7); }

// The I420 picture the session must give for a stream whose planes hold pattern(): computed here from the definition.
std::vector<uint8_t> expected_i420(const Expected& e, uint32_t seed) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < e.height; ++y)
    for (uint32_t x = 0; x < e.width; ++x) out.push_back(pattern(0, x, y, seed));
  const uint32_t cw = (e.width + 1) / 2, ch = (e.height + 1) / 2;
  for (uint32_t p = 1; p <= 2; ++p)
    for (uint32_t cy = 0; cy < ch; ++cy)
      for (uint32_t cx = 0; cx < cw; ++cx) {
        if (e.count == 1) {
          out.push_back(128);
          continue;
        }
        uint32_t sum = 0;
        for (uint32_t dy = 0; dy < 2; ++dy)
          for (uint32_t dx = 0; dx < 2; ++dx) {
            const uint32_t px = std::min(2 * cx + dx, e.width - 1), py = std::min(2 * cy + dy, e.height - 1);
            sum += pattern(p, px / e.dx, py / e.dy, seed);
          }
        out.push_back(uint8_t((sum + 2) / 4));
      }
  return out;
}

std::vector<uint8_t> frame_bytes(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t row = f.format.pixel_format == PixelFormat::Bgra8888 ? f.format.width * 4 : f.format.plane_width(p);
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row);
  }
  return bytes;
}

void test_layout_and_conversion() {
  const std::vector<std::array<int, 2>> layouts[] = {
      {{2, 2}, {1, 1}, {1, 1}}, {{2, 1}, {1, 1}, {1, 1}}, {{1, 1}, {1, 1}, {1, 1}}, {{4, 1}, {1, 1}, {1, 1}},
      {{1, 2}, {1, 1}, {1, 1}}, {{2, 2}, {1, 2}, {1, 2}}, {{2, 2}, {2, 1}, {2, 1}}, {{1, 1}}};
  const uint32_t sizes[][2] = {{48, 32}, {33, 17}, {1, 1}, {130, 70}};
  drivertest::DmaArena arena(64ull << 20);
  for (const auto& l : layouts)
    for (const auto& size : sizes) {
      Synth s;
      s.sampling = l;
      s.width = size[0];
      s.height = size[1];
      if (l.size() == 1) s.scans = {SynthScan{{0}}};
      const std::vector<uint8_t> file = synth(s);
      Gen8JpegStream st;
      Expected e;
      CHECK(gen8_jpeg_parse(view(file), &st) == Gen8JpegVerdict::Engine && expect(file, &e));
      Gen8JpegLayout layout;
      CHECK(gen8_jpeg_layout(st, &layout));
      const uint32_t lw = e.wb * 8, lh = e.hb * 8;
      const uint32_t cw = e.count == 3 ? (lw + e.dx - 1) / e.dx : 0, ch = e.count == 3 ? (lh + e.dy - 1) / e.dy : 0;
      auto a32 = [](uint32_t v) { return (v + 31) / 32 * 32; };
      CHECK(layout.pitch == (lw + 127) / 128 * 128 && layout.luma_width == lw && layout.luma_height == lh);
      CHECK(layout.chroma_width == cw && layout.chroma_height == ch);
      CHECK(layout.cb_row == (e.count == 3 ? a32(lh) : 0) && layout.cr_row == (e.count == 3 ? a32(lh) + a32(ch) : 0));
      CHECK(layout.bytes == uint64_t{layout.pitch} * (a32(lh) + 2 * a32(ch)));
      // The planes filled with the pattern, tiled, and converted.
      std::vector<uint8_t> tiled(layout.bytes, 0xEE);
      for (uint32_t y = 0; y < lh; ++y)
        for (uint32_t x = 0; x < lw; ++x) tiled[intel_mfx::y_tile_offset(layout.pitch, x, y)] = pattern(0, x, y, 3);
      for (uint32_t p = 1; p <= 2 && e.count == 3; ++p)
        for (uint32_t y = 0; y < ch; ++y)
          for (uint32_t x = 0; x < cw; ++x)
            tiled[intel_mfx::y_tile_offset(layout.pitch, x, (p == 1 ? layout.cb_row : layout.cr_row) + y)] = pattern(p, x, y, 3);
      VideoFrameBuffer out(arena);
      CHECK(out.allocate({e.width, e.height, PixelFormat::I420}));
      std::vector<uint8_t> scratch(4 * size_t(cw) + 1);
      CHECK(gen8_jpeg_planes_to_i420(view(tiled), layout, st, ByteView(scratch.data(), scratch.size()), out));
      CHECK(frame_bytes(out.frame()) == expected_i420(e, 3));
      // Refusals: the wrong output size or format, a surface too small, scratch too small.
      if (e.count == 3) CHECK(!gen8_jpeg_planes_to_i420(view(tiled), layout, st, ByteView(scratch.data(), 4 * size_t(cw) - 1), out));
      CHECK(!gen8_jpeg_planes_to_i420(ConstByteView(tiled.data(), uint64_t{layout.pitch} * lh - 1), layout, st, ByteView(scratch.data(), scratch.size()), out));
      VideoFrameBuffer wrong(arena);
      CHECK(wrong.allocate({e.width + 1, e.height, PixelFormat::I420}));
      CHECK(!gen8_jpeg_planes_to_i420(view(tiled), layout, st, ByteView(scratch.data(), scratch.size()), wrong));
      CHECK(wrong.allocate({e.width, e.height, PixelFormat::Nv12}));
      CHECK(!gen8_jpeg_planes_to_i420(view(tiled), layout, st, ByteView(scratch.data(), scratch.size()), wrong));
    }
  Gen8JpegStream empty;
  Gen8JpegLayout layout;
  CHECK(!gen8_jpeg_layout(empty, &layout));
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  explicit MediaModel(FakeIntelGen8Gpu& gpu) : gpu_(gpu) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  // The file the next picture comes from (set by the test before each submit).
  void expect_file(const std::vector<uint8_t>* file, const Expected* e, uint32_t seed) {
    std::lock_guard<std::mutex> g(m_);
    file_ = file;
    expected_ = e;
    seed_ = seed;
  }
  std::atomic<bool> hang{false};
  std::atomic<uint32_t> error_status{0};
  std::atomic<uint32_t> pictures{0}, vcs1_pictures{0};
  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }

 private:
  void problem(const std::string& text) {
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
    std::lock_guard<std::mutex> g(m_);
    const uint32_t dw0 = dword(at, 0);
    if (!expected_ || !file_) {
      problem("a picture nobody expected");
      return true;
    }
    const Expected& e = *expected_;
    switch (dw0) {
      case 0x70000003u: {   // MFX_PIPE_MODE_SELECT: JPEG, decode, pre-deblocking output only, long format
        b_ = Batch{};
        if (dword(at, 1) != (3u | (1u << 8) | (1u << 17))) problem("pipe mode " + FakeIntelGen8Gpu::hex(dword(at, 1)));
        if (hang.load()) return false;
        b_.order += "P";
        return true;
      }
      case 0x70010004u: {   // MFX_SURFACE_STATE: three planes (or monochrome), not interleaved, Y-tiled
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b_.height = (dw2 >> 18) + 1;
        b_.width = ((dw2 >> 4) & 0x3FFF) + 1;
        b_.pitch = ((dw3 >> 3) & 0x1FFFF) + 1;
        b_.cb = dword(at, 4);
        b_.cr = dword(at, 5);
        const uint32_t format = e.count == 1 ? 12u : 4u;
        if ((dw3 >> 28) != format || (dw3 & (1u << 27)) != 0 || (dw3 & 3u) != 3u || b_.pitch % 128 != 0 || b_.cb % 32 != 0 || b_.cr % 32 != 0)
          problem("surface " + FakeIntelGen8Gpu::hex(dw3));
        if (b_.width != e.width || b_.height != e.height) problem("surface size");
        b_.order += "S";
        return true;
      }
      case 0x70030018u:
        b_.bitstream = address(at, 1);
        b_.bitstream_end = address(at, 4);
        b_.order += "I";
        return true;
      case 0x7002003bu:
        b_.output = address(at, 1);
        if (address(at, 4) != b_.output) problem("the two outputs differ");
        for (uint32_t i = 7; i < 61; ++i)
          if (i != 19 && dword(at, i) != 0 && (i < 19 || i > 50)) problem("a buffer JPEG does not use");
        b_.order += "B";
        return true;
      case 0x77000001u: {   // MFX_JPEG_PIC_STATE
        if (dword(at, 1) != e.format || dword(at, 2) != (((e.hb - 1) << 16) | (e.wb - 1))) problem("picture state");
        b_.order += "J";
        return true;
      }
      case 0x77020033u: {   // MFX_JPEG_HUFF_TABLE_STATE
        const uint32_t id = dword(at, 1);
        if (id > 1 || (e.count == 1 && id != 0)) {
          problem("table ID");
          return true;
        }
        uint8_t bytes[51 * 4];
        for (uint32_t i = 0; i < 51; ++i)
          for (uint32_t k = 0; k < 4; ++k) bytes[4 * i + k] = uint8_t(dword(at, 2 + i) >> (8 * k));
        // DW2-4 DC counts (12), DW5-7 DC values, DW8-11 AC counts (16), DW12-52 AC values (162).
        std::vector<uint8_t> dc_values(e.dc[id].values), ac_values(e.ac[id].values);
        dc_values.resize(12);
        ac_values.resize(162);
        if (memcmp(bytes, e.dc[id].bits.data(), 12) != 0 || memcmp(bytes + 12, dc_values.data(), 12) != 0 ||
            memcmp(bytes + 24, e.ac[id].bits.data(), 16) != 0 || memcmp(bytes + 40, ac_values.data(), 162) != 0)
          problem("Huffman table " + std::to_string(id));
        b_.tables |= 1u << id;
        b_.order += "H";
        return true;
      }
      case 0x70070010u: {   // MFX_QM_STATE: type = component
        const uint32_t type = dword(at, 1);
        if (type >= e.count) {
          problem("QM type");
          return true;
        }
        uint8_t q[64];
        for (uint32_t i = 0; i < 16; ++i)
          for (uint32_t k = 0; k < 4; ++k) q[4 * i + k] = uint8_t(dword(at, 2 + i) >> (8 * k));
        if (memcmp(q, e.raster[type], 64) != 0) problem("quantiser " + std::to_string(type));
        b_.quants |= 1u << type;
        b_.order += "Q";
        return true;
      }
      case 0x77280004u: return scan(engine, at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  bool scan(uint32_t engine, uint64_t at) {
    const Expected& e = *expected_;
    const std::vector<uint8_t>& f = *file_;
    const uint32_t size = dword(at, 1), offset = dword(at, 2), dw3 = dword(at, 3), dw4 = dword(at, 4), dw5 = dword(at, 5);
    if (b_.scans >= e.scans.size()) {
      problem("more scans than the file has");
      return true;
    }
    const ExpectedScan& x = e.scans[b_.scans++];
    b_.order += "D";
    if (size != x.size || offset != x.offset || dw3 != 0 || dw5 != x.restart ||
        dw4 != ((uint32_t(x.interleaved) << 30) | (x.mask << 27) | x.mcus))
      problem("scan object");
    // The bitstream buffer holds the file: the scan's bytes are where the object says, and end at a marker.
    if (uint64_t{offset} + size + 2 > b_.bitstream_end - b_.bitstream || !mapped(b_.bitstream)) {
      problem("scan beyond the bitstream bound");
    } else {
      for (uint32_t i = 0; i < size + 2 && i < 4096; ++i) {
        uint8_t* p = gpu_.gtt.host(b_.bitstream + offset + i);
        if (!p || *p != f[offset + i]) {
          problem("scan data");
          break;
        }
      }
    }
    if (b_.scans != e.scans.size()) return true;
    // The picture: complete, in the PRM order of 13.3, then the planes written.
    const std::string order = "PSIBJ" + std::string(e.count == 3 ? "HH" : "H") + std::string(e.count, 'Q') + std::string(e.scans.size(), 'D');
    if (b_.order != order) problem("order " + b_.order + " instead of " + order);
    if (!mapped(b_.output) || b_.tables != (e.count == 3 ? 3u : 1u) || b_.quants != (1u << e.count) - 1) problem("picture state incomplete");
    ++pictures;
    if (engine == 2) ++vcs1_pictures;
    const uint32_t lw = e.wb * 8, lh = e.hb * 8;
    const uint32_t cw = (lw + e.dx - 1) / e.dx, ch = (lh + e.dy - 1) / e.dy;
    for (uint32_t y = 0; y < lh; ++y)
      for (uint32_t xx = 0; xx < lw; ++xx) put(xx, y, pattern(0, xx, y, seed_));
    for (uint32_t p = 1; p <= 2 && e.count == 3; ++p)
      for (uint32_t y = 0; y < ch; ++y)
        for (uint32_t xx = 0; xx < cw; ++xx) put(xx, (p == 1 ? b_.cb : b_.cr) + y, pattern(p, xx, y, seed_));
    gpu_.regs.poke(0x12000 + 0x800, error_status.load());
    gpu_.regs.poke(0x1c000 + 0x800, error_status.load());
    return true;
  }
  void put(uint32_t x, uint32_t row, uint8_t value) {
    uint8_t* p = gpu_.gtt.host(b_.output + intel_mfx::y_tile_offset(b_.pitch, x, row));
    if (!p) {
      problem("surface not mapped");
      return;
    }
    *p = value;
  }

  struct Batch {
    std::string order;
    uint32_t width = 0, height = 0, pitch = 0, cb = 0, cr = 0, tables = 0, quants = 0;
    uint64_t output = 0, bitstream = 0, bitstream_end = 0;
    size_t scans = 0;
  };
  FakeIntelGen8Gpu& gpu_;
  std::mutex m_;
  std::vector<std::string> problems_;
  const std::vector<uint8_t>* file_ = nullptr;
  const Expected* expected_ = nullptr;
  uint32_t seed_ = 0;
  Batch b_;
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

DecoderConfig jpeg_config(PixelFormat output = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = VideoCodec::Mjpeg;
  c.output = output;
  return c;
}

IntelGen8JpegDecoder* as_jpeg(UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen8JpegDecoder*>(d.get()); }

// One packet through the session; the picture's bytes (empty when none came out).
std::vector<uint8_t> decode(IVideoDecoder& d, const std::vector<uint8_t>& file, int64_t pts, SubmitResult* result = nullptr) {
  VideoPacket p;
  p.data = view(file);
  p.pts_us = pts;
  const SubmitResult r = d.submit(p);
  if (result) *result = r;
  VideoFrame f;
  std::vector<uint8_t> bytes;
  if (d.receive(&f)) {
    CHECK(f.pts_us == pts && f.keyframe && !f.limited_range);
    bytes = frame_bytes(f);
  }
  return bytes;
}

// The CPU decoder's picture of a file as I420, then as `output`.
std::vector<uint8_t> cpu_picture(allocators::IAllocator& a, const std::vector<uint8_t>& file, PixelFormat output = PixelFormat::I420) {
  JpegDecoder cpu(a);
  if (!cpu.decode(view(file))) return {};
  VideoFrameBuffer i420(a), out(a);
  if (!i420.allocate({cpu.width(), cpu.height(), PixelFormat::I420}) || !cpu.output(i420)) return {};
  if (!out.allocate({cpu.width(), cpu.height(), output}) || !convert_frame(i420.frame(), out)) return {};
  return frame_bytes(out.frame());
}

// ---------------------------------------------------------------- session tests

void test_device_and_files(uint16_t id) {
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize() && device.can_decode(VideoCodec::Mjpeg) && strstr(device.engine_summary(), "JPEG") != nullptr);
    CHECK((device.info().accelerated_decode_codecs & codec_mask(VideoCodec::Mjpeg)) != 0);
    DecoderConfig with_config = jpeg_config();
    const uint8_t record[2] = {1, 2};
    with_config.codec_config = ConstByteView(record, 2);
    CHECK(!device.create_decoder(with_config));
    UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
    CHECK(d && d->codec() == VideoCodec::Mjpeg && d->output_format().width == 0);
    if (!d) return;
    // Files of every kind the engine takes, one after another in one session (pictures of different sizes and layouts).
    std::vector<std::vector<uint8_t>> files;
    for (const char* name : {"jpeg420", "jpeg422", "jpeg444", "jpeg_grey", "jpeg_odd", "jpeg_restart", "jpeg_optimized"})
      files.push_back(read_file((std::string("tests/data/IntelGen8/") + name + ".jpg").c_str()));
    files.push_back(read_file("tests/data/mjpeg_standard_tables.jpg"));
    const std::vector<std::array<int, 2>> layouts[] = {{{4, 1}, {1, 1}, {1, 1}}, {{1, 2}, {1, 1}, {1, 1}}, {{2, 2}, {1, 2}, {1, 2}},
                                                       {{2, 2}, {2, 1}, {2, 1}}};
    for (const auto& l : layouts) {
      Synth s;
      s.sampling = l;
      s.width = 70;
      s.height = 38;
      files.push_back(synth(s));
    }
    Synth three;
    three.scans = {SynthScan{{0}}, SynthScan{{1}}, SynthScan{{2}}};
    three.restart = 2;
    files.push_back(synth(three));
    uint32_t seed = 0;
    for (const std::vector<uint8_t>& f : files) {
      CHECK(!f.empty());
      Expected e;
      CHECK(expect(f, &e));
      model.expect_file(&f, &e, ++seed);
      const std::vector<uint8_t> got = decode(*d, f, seed * 1000);
      CHECK(got == expected_i420(e, seed));
      CHECK(d->output_format().width == e.width && d->output_format().height == e.height);
    }
    CHECK(as_jpeg(d)->pictures_decoded() == files.size() && as_jpeg(d)->pictures_on_cpu() == 0 && as_jpeg(d)->pictures_failed() == 0);
    CHECK(model.pictures.load() == files.size());
    const VideoCodecStatistics st = d->statistics();
    CHECK(st.packets == files.size() && st.frames == files.size() && st.errors == 0);
    // The other outputs: the same I420 picture converted.
    for (PixelFormat format : {PixelFormat::Bgra8888, PixelFormat::Nv12, PixelFormat::P010}) {
      UniquePointer<IVideoDecoder> other = device.create_decoder(jpeg_config(format));
      CHECK(other);
      if (!other) continue;
      Expected e;
      CHECK(expect(files[0], &e));
      model.expect_file(&files[0], &e, 9);
      const std::vector<uint8_t> want_i420 = expected_i420(e, 9);
      VideoFrameBuffer i420(b.arena), out(b.arena);
      CHECK(i420.allocate({e.width, e.height, PixelFormat::I420}) && out.allocate({e.width, e.height, format}));
      memcpy(i420.plane(0).data(), want_i420.data(), uint64_t{e.width} * e.height);
      const uint64_t c = uint64_t{(e.width + 1) / 2} * ((e.height + 1) / 2);
      memcpy(i420.plane(1).data(), want_i420.data() + uint64_t{e.width} * e.height, c);
      memcpy(i420.plane(2).data(), want_i420.data() + uint64_t{e.width} * e.height + c, c);
      CHECK(convert_frame(i420.frame(), out));
      CHECK(decode(*other, files[0], 5) == frame_bytes(out.frame()));
    }
    // A packet held until it is received: Full.
    model.expect_file(&files[0], nullptr, 0);
    Expected e0;
    CHECK(expect(files[0], &e0));
    model.expect_file(&files[0], &e0, 1);
    VideoPacket p;
    p.data = view(files[0]);
    CHECK(d->submit(p) == SubmitResult::Accepted && d->submit(p) == SubmitResult::Full);
    VideoFrame f;
    CHECK(d->receive(&f) && !d->receive(&f));
    d->reset();
    // Not a JPEG: refused, counted.
    const std::vector<uint8_t> junk = {1, 2, 3, 4, 5, 6};
    SubmitResult r;
    CHECK(decode(*d, junk, 0, &r).empty() && r == SubmitResult::Invalid && d->statistics().errors == 1);
    for (const std::string& problem : model.problems()) printf("  model: %s\n", problem.c_str());
    CHECK(model.problems().empty());
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
}

// Files the engine cannot take: the CPU decodes them, nothing reaches the engine, the pictures are JpegDecoder's.
void test_cpu_files() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
  CHECK(d);
  if (!d) return;
  for (const char* path : {"tests/data/IntelGen8/jpeg_progressive.jpg", "tests/data/progressive.jpg"}) {
    const std::vector<uint8_t> f = read_file(path);
    CHECK(!f.empty());
    const std::vector<uint8_t> want = cpu_picture(b.arena, f);
    CHECK(!want.empty() && decode(*d, f, 1) == want);
  }
  CHECK(as_jpeg(d)->pictures_on_cpu() == 2 && as_jpeg(d)->pictures_decoded() == 0 && b.gpu.engine(Gen8Engine::Vcs0)->media_commands == 0);
  CHECK(d->statistics().errors == 0 && d->statistics().frames == 2);
}

// A hung picture: the wait gives up, the CPU decodes the file instead; the next picture runs on the engine again (the engine is reset
// by the hang check or when the session goes).
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const std::vector<uint8_t> f = read_file("tests/data/IntelGen8/jpeg420.jpg");
  Expected e;
  CHECK(expect(f, &e));
  {
    UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    model.expect_file(&f, &e, 4);
    model.hang = true;
    CHECK(decode(*d, f, 1) == cpu_picture(b.arena, f));
    CHECK(as_jpeg(d)->pictures_failed() == 1 && as_jpeg(d)->pictures_decoded() == 0 && d->statistics().errors == 0);
    model.hang = false;
  }
  CHECK(b.gpu.engine_resets >= 1);
  UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
  CHECK(d);
  if (!d) return;
  CHECK(decode(*d, f, 2) == expected_i420(e, 4) && as_jpeg(d)->pictures_decoded() == 1);
  CHECK(model.problems().empty());
}

// MFD_ERROR_STATUS not 0: counted, the picture kept.
void test_error_report() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
  CHECK(d);
  if (!d) return;
  const std::vector<uint8_t> f = read_file("tests/data/IntelGen8/jpeg444.jpg");
  Expected e;
  CHECK(expect(f, &e));
  model.expect_file(&f, &e, 2);
  model.error_status = 0x40;
  CHECK(decode(*d, f, 1) == expected_i420(e, 2));
  CHECK(as_jpeg(d)->error_reports() == 1 && as_jpeg(d)->last_error_status() == 0x40 && d->statistics().errors == 1);
}

// Memory running out at the n-th allocation: the session is not made, or every picture still comes out (from the engine or, when its
// memory failed, from the CPU) or the packet is refused when even the CPU decoder has none; nothing is left allocated.
void test_out_of_memory() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const std::vector<uint8_t> f = read_file("tests/data/IntelGen8/jpeg422.jpg");
  Expected e;
  CHECK(expect(f, &e));
  model.expect_file(&f, &e, 6);
  const std::vector<uint8_t> engine = expected_i420(e, 6), cpu = cpu_picture(b.arena, f);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 200 && !completed; ++n) {
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
      if (d) {
        for (int k = 0; k < 2; ++k) {
          SubmitResult r;
          const std::vector<uint8_t> got = decode(*d, f, k, &r);
          CHECK((r == SubmitResult::Accepted && (got == engine || got == cpu)) || (r == SubmitResult::Invalid && got.empty()));
        }
        completed = as_jpeg(d)->pictures_decoded() == 2;
        if (completed) printf("  memory: both pictures on the engine from allocation %u on\n", n);
      }
    }
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(completed);
  CHECK(b.gpu.violations_copy().empty());
}

// Suspended: the CPU decodes; resumed: the engine again. GT3: the second session on VCS1.
void test_suspend_and_second_engine() {
  {
    Board b(0x1616);
    CHECK(b.ok);
    if (!b.ok) return;
    MediaModel model(b.gpu);
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoDecoder> d = device.create_decoder(jpeg_config());
    CHECK(d);
    if (!d) return;
    const std::vector<uint8_t> f = read_file("tests/data/IntelGen8/jpeg_odd.jpg");
    Expected e;
    CHECK(expect(f, &e));
    model.expect_file(&f, &e, 8);
    device.suspend();
    CHECK(b.gt->suspend() == MemStatus::Ok);
    CHECK(decode(*d, f, 1) == cpu_picture(b.arena, f) && as_jpeg(d)->pictures_decoded() == 0 && model.pictures.load() == 0);
    CHECK(b.gt->resume() == MemStatus::Ok);
    device.resume();
    CHECK(decode(*d, f, 2) == expected_i420(e, 8) && as_jpeg(d)->pictures_decoded() == 1);
  }
  Board b(0x162b);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> first = device.create_decoder(jpeg_config()), second = device.create_decoder(jpeg_config());
  CHECK(first && second);
  if (!first || !second) return;
  CHECK(as_jpeg(first)->engine() == Gen8Engine::Vcs0 && as_jpeg(second)->engine() == Gen8Engine::Vcs1);
  const std::vector<uint8_t> f = read_file("tests/data/IntelGen8/jpeg420.jpg");
  Expected e;
  CHECK(expect(f, &e));
  model.expect_file(&f, &e, 3);
  CHECK(decode(*second, f, 1) == expected_i420(e, 3) && model.vcs1_pictures.load() == 1);
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_parse_engine_files();
  test_parse_cpu_files();
  test_parse_damaged();
  test_layout_and_conversion();
  test_device_and_files(0x1616);
  test_device_and_files(0x22b0);
  test_cpu_files();
  test_hang();
  test_error_report();
  test_out_of_memory();
  test_suspend_and_second_engine();
  if (g_failed) {
    printf("IntelGen8JpegTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8JpegTest: all passed\n");
  return 0;
}
