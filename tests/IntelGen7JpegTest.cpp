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

// The Motion JPEG session of the Gen7 unit (status file I2; docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13, the Video
// companion sections 1 and 6), through the driver instance on the board model (tests/FakeIntelGen7Board.hpp) on Ivy Bridge, Bay
// Trail and Haswell (both command forms):
//
//  - the file reader: every test picture (tests/data/IntelGen7/, written by make_jpeg.py there) classified, the engine's tables and
//    scan; spliced files for each refusal and each malformed segment; every truncation and 3000 bit flips (never a crash, never Ok
//    for a cut file, the scan always inside the file); the planar layouts;
//  - a stand-in for the MFX engine (written from the Video and MediaCommands companions) runs every batch on the video ring: it checks
//    the flush, the AVC workaround picture (its surface, row stores and the fixed slice in its buffer), the JPEG pipe mode, the planar
//    surface, PIC_STATE against the file, one QM_STATE per component, the Huffman slots, the scan object (offset, size, components,
//    MCU count, restart interval); then it decodes the scan itself from what the commands say (its own baseline decoder: the
//    Huffman tables of JPEG_HUFF_TABLE_STATE, luma slot for Y and chroma slot for Cb / Cr, the raster QM tables, a float IDCT) and
//    writes the planes into the surface tiled (swizzled when the GT swizzles);
//  - the session's pictures must equal the stand-in's planes converted by the session's documented chroma rule, exactly, and be
//    within the inverse-transform tolerance of the CPU decoder (JpegDecoder): the picture really is the file's;
//  - files the engine is not given come from the CPU decoder (identical to it); a hung batch (the CPU's picture, the heartbeat's
//    reset, then the engine again), a suspended engine, a session outliving the instance, every allocation of the first picture
//    failing in turn.
//
// This does not show that the real engine decodes anything: the commands follow the Video companion, as far as it is known.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7JpegDecoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen7Board;
using drivertest::FakeInterruptLines;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVideoBase = 0x12000;

std::vector<uint8_t> read_file(const char* name) {
  char path[200];
  snprintf(path, sizeof path, "tests/data/IntelGen7/%s", name);
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) {
    printf("FAILED: cannot read %s\n", path);
    ++g_failed;
    return bytes;
  }
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// The position of the first segment with `marker` (at its 0xFF), or the size.
size_t find_marker(const std::vector<uint8_t>& f, uint8_t marker) {
  size_t at = 2;
  while (at + 4 <= f.size()) {
    const uint8_t m = f[at + 1];
    if (m == marker) return at;
    if (m == 0xDA) break;
    at += 2 + (size_t(f[at + 2]) << 8 | f[at + 3]);
  }
  return f.size();
}
// `f` with the segment at `at` replaced by `segment` (marker, length and body).
std::vector<uint8_t> splice(const std::vector<uint8_t>& f, size_t at, const std::vector<uint8_t>& segment) {
  const size_t length = 2 + (size_t(f[at + 2]) << 8 | f[at + 3]);
  std::vector<uint8_t> out(f.begin(), f.begin() + long(at));
  out.insert(out.end(), segment.begin(), segment.end());
  out.insert(out.end(), f.begin() + long(at + length), f.end());
  return out;
}
std::vector<uint8_t> insert_before(const std::vector<uint8_t>& f, size_t at, const std::vector<uint8_t>& segment) {
  std::vector<uint8_t> out(f.begin(), f.begin() + long(at));
  out.insert(out.end(), segment.begin(), segment.end());
  out.insert(out.end(), f.begin() + long(at), f.end());
  return out;
}
std::vector<uint8_t> segment_of(const std::vector<uint8_t>& f, size_t at) {
  const size_t length = 2 + (size_t(f[at + 2]) << 8 | f[at + 3]);
  return std::vector<uint8_t>(f.begin() + long(at), f.begin() + long(at + length));
}

// ------------------------------------------------------------------------------------------------- the test pictures

struct Picture {
  const char* name;
  bool engine;                 // given to the engine
  JpegSampling sampling;
  Gen7JpegRefusal refusal;     // when not
  uint32_t restart;
};
constexpr Picture kPictures[] = {
    {"jpeg420.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 0},
    {"jpeg420_odd.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 0},
    {"jpeg422.jpg", true, JpegSampling::Yuv422H2Y, Gen7JpegRefusal::None, 0},
    {"jpeg422_4y.jpg", true, JpegSampling::Yuv422H4Y, Gen7JpegRefusal::None, 0},
    {"jpeg411.jpg", true, JpegSampling::Yuv411, Gen7JpegRefusal::None, 0},
    {"jpeg_grey.jpg", true, JpegSampling::Yuv400, Gen7JpegRefusal::None, 0},
    {"jpeg420_restart.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 5},
    {"jpeg_optimized.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 0},
    {"jpeg_rows.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 4},
    {"jpeg_large.jpg", true, JpegSampling::Yuv420, Gen7JpegRefusal::None, 0},
    {"mjpeg_no_dht.jpg", true, JpegSampling::Yuv422H2Y, Gen7JpegRefusal::None, 0},
    {"jpeg444.jpg", false, JpegSampling::Yuv444, Gen7JpegRefusal::Sampling, 0},
    {"jpeg422_vertical.jpg", false, JpegSampling::Yuv422V2Y, Gen7JpegRefusal::Sampling, 0},
    {"jpeg_progressive.jpg", false, JpegSampling::Yuv420, Gen7JpegRefusal::NotBaseline, 0},
};

// The CPU decoder's I420 picture.
std::vector<uint8_t> cpu_i420(allocators::IAllocator& a, const std::vector<uint8_t>& file, uint32_t* w, uint32_t* h) {
  JpegDecoder dec(a);
  if (!dec.decode(view(file))) return {};
  VideoFrameBuffer out(a);
  if (!out.allocate({dec.width(), dec.height(), PixelFormat::I420}) || !dec.output(out)) return {};
  *w = dec.width();
  *h = dec.height();
  std::vector<uint8_t> bytes;
  const VideoFormat& f = out.format();
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t pw = p == 0 ? f.width : f.chroma_width(), ph = p == 0 ? f.height : f.chroma_height();
    for (uint32_t y = 0; y < ph; ++y) {
      const ByteView row = out.plane(p).subview(uint64_t(y) * f.plane_stride(p), pw);
      bytes.insert(bytes.end(), row.begin(), row.end());
    }
  }
  return bytes;
}

std::vector<uint8_t> tight(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t w = p == 0 ? f.format.width : f.format.chroma_width(), h = p == 0 ? f.format.height : f.format.chroma_height();
    for (uint32_t y = 0; y < h; ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + w);
  }
  return bytes;
}

// ------------------------------------------------------------------------------------------------- the file reader

void test_parse_pictures(allocators::IAllocator& a) {
  printf("parse pictures\n");
  for (const Picture& p : kPictures) {
    const std::vector<uint8_t> f = read_file(p.name);
    Gen7JpegPicture pic;
    const Gen7JpegParse r = gen7_parse_jpeg(view(f), &pic);
    if (p.engine) {
      if (r != Gen7JpegParse::Ok) printf("  %s: %s (%s)\n", p.name, gen7_jpeg_parse_name(r), gen7_jpeg_refusal_name(pic.refusal));
      CHECK(r == Gen7JpegParse::Ok);
      CHECK(pic.sampling == p.sampling);
      CHECK_EQ(pic.restart_interval, p.restart);
      CHECK(pic.scan_size > 0 && uint64_t(pic.scan_offset) + pic.scan_size <= f.size());
      // The scan's bytes end at the EOI marker (one scan per file).
      CHECK(f[pic.scan_offset + pic.scan_size] == 0xFF && f[pic.scan_offset + pic.scan_size + 1] == 0xD9);
      uint32_t w = 0, h = 0;
      if (p.sampling != JpegSampling::Yuv411) {   // the CPU decoder takes sampling factors up to 2
        CHECK(!cpu_i420(a, f, &w, &h).empty());
        CHECK(pic.width == w && pic.height == h);
      }
      CHECK_EQ(pic.component_count, p.sampling == JpegSampling::Yuv400 ? 1 : 3);
      Gen7JpegLayout l;
      CHECK(gen7_jpeg_layout(pic, &l));
      CHECK(check_mfx_surface(gen7_jpeg_surface(l, 0x10000)) == intel_mem::MemStatus::Ok);
    } else {
      CHECK(r == Gen7JpegParse::Unsupported);
      CHECK(pic.refusal == p.refusal);
    }
  }
  // The default tables: a file without DHT takes Annex K.3's (luma DC: 1 code of 2 bits, 5 of 3 bits ...; 162 AC values each).
  {
    const std::vector<uint8_t> f = read_file("mjpeg_no_dht.jpg");
    Gen7JpegPicture pic;
    CHECK(gen7_parse_jpeg(view(f), &pic) == Gen7JpegParse::Ok);
    CHECK(pic.huffman[0].dc_bits[0] == 0 && pic.huffman[0].dc_bits[1] == 1 && pic.huffman[0].dc_bits[2] == 5 && pic.huffman[0].dc_values[11] == 11);
    CHECK(pic.huffman[1].dc_bits[1] == 3 && pic.huffman[0].ac_bits[15] == 0x7D && pic.huffman[1].ac_bits[15] == 0x77);
    CHECK(pic.huffman[0].ac_values[0] == 0x01 && pic.huffman[0].ac_values[161] == 0xFA && pic.huffman[1].ac_values[0] == 0x00 &&
          pic.huffman[1].ac_values[161] == 0xFA);
  }
  // The engine's grid and the tables of jpeg420.jpg (64 x 48: 4 x 3 MCUs; quantiser tables 0 for Y, 1 for Cb and Cr).
  {
    const std::vector<uint8_t> f = read_file("jpeg420.jpg");
    Gen7JpegPicture pic;
    CHECK(gen7_parse_jpeg(view(f), &pic) == Gen7JpegParse::Ok);
    CHECK(pic.mcus_x == 4 && pic.mcus_y == 3 && pic.mcu_count() == 12);
    const size_t dqt = find_marker(f, 0xDB);
    CHECK(dqt < f.size());
    CHECK(memcmp(pic.quant[0], &f[dqt + 5], 64) == 0);
    CHECK(memcmp(pic.quant[1], pic.quant[2], 64) == 0 && memcmp(pic.quant[0], pic.quant[1], 64) != 0);
  }
}

void test_parse_refusals() {
  printf("parse refusals\n");
  const std::vector<uint8_t> base = read_file("jpeg420.jpg");
  Gen7JpegPicture pic;
  const auto parse = [&pic](const std::vector<uint8_t>& f) { return gen7_parse_jpeg(view(f), &pic); };
  CHECK(parse(base) == Gen7JpegParse::Ok);
  const size_t sof = find_marker(base, 0xC0), dht = find_marker(base, 0xC4), dqt = find_marker(base, 0xDB), sos = find_marker(base, 0xDA);
  CHECK(sof < base.size() && dht < base.size() && dqt < base.size() && sos < base.size());
  std::vector<uint8_t> f;
  // Frame headers.
  std::vector<uint8_t> s = segment_of(base, sof);
  s[1] = 0xC2;
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::NotBaseline);
  s[1] = 0xC9;
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::NotBaseline);
  s = segment_of(base, sof);
  s[4] = 12;
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Precision);
  s = segment_of(base, sof);
  s[5] = s[6] = 0;
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::NumberOfLines);
  s = segment_of(base, sof);
  s[7] = s[8] = 0;
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Malformed);   // zero width
  s = segment_of(base, sof);
  s[7] = 0x10, s[8] = 0x01;                                           // 4097 wide
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Size);
  s = segment_of(base, sof);
  s[11] = 0x52;                                                       // Y 5x2
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, sof);
  s[12] = 4;                                                          // quantiser table 4
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, sof);
  s[13] = s[10];                                                      // two components with one ID
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, sof);
  s[14] = 0x21;                                                       // Cb 2x1, Cr 1x1
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Sampling);
  s = segment_of(base, sof);
  s[11] = 0x12;                                                       // Y 1x2: 4:2:2 vertical
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Sampling);
  s = segment_of(base, sof);
  s[2] = 0, s[3] = 8 + 3 * 4, s[9] = 4;                              // four components (length matches)
  s.insert(s.end(), {4, 0x11, 1});
  CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Components);
  s = segment_of(base, sof);
  s[3] = 0x10;                                                        // a length that does not match
  CHECK(parse(splice(base, sof, s)) != Gen7JpegParse::Ok);
  // A second frame header.
  CHECK(parse(insert_before(base, sos, segment_of(base, sof))) == Gen7JpegParse::Malformed);
  // Quantiser tables.
  s = segment_of(base, dqt);
  s[4] = 0x10;                                                        // 16-bit entries (the length then is too short)
  CHECK(parse(splice(base, dqt, s)) == Gen7JpegParse::Malformed);
  {
    std::vector<uint8_t> q = {0xFF, 0xDB, 0, 131, 0x12};
    for (int k = 0; k < 64; ++k) q.push_back(0), q.push_back(uint8_t(k + 1));
    CHECK(parse(insert_before(base, sos, q)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::QuantPrecision);
  }
  s = segment_of(base, dqt);
  s[4] = 0x04;                                                        // table 4
  CHECK(parse(splice(base, dqt, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, dqt);
  s[10] = 0;                                                          // a zero quantiser
  CHECK(parse(splice(base, dqt, s)) == Gen7JpegParse::Malformed);
  // A component naming a table never defined (the frame's Cb uses table 1; jpeg420 defines it in the second DQT).
  {
    s = segment_of(base, sof);
    s[15] = 3;
    CHECK(parse(splice(base, sof, s)) == Gen7JpegParse::Malformed);
  }
  // Huffman tables.
  s = segment_of(base, dht);
  s[5] = 3;                                                           // three codes of one bit
  CHECK(parse(splice(base, dht, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, dht);
  s[4] = 0x24;                                                        // class 2
  CHECK(parse(splice(base, dht, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, dht);
  s[21] = 12;                                                         // a DC value of 12 bits
  CHECK(parse(splice(base, dht, s)) == Gen7JpegParse::Malformed);
  {
    // A luma DC table with a 13-bit code: valid JPEG, but JPEG_HUFF_TABLE_STATE holds codes of up to 12 bits.
    std::vector<uint8_t> t = {0xFF, 0xC4, 0, 0, 0x00};
    const uint8_t bits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0};
    t.insert(t.end(), bits, bits + 16);
    for (int k = 0; k < 12; ++k) t.push_back(uint8_t(k));
    t[3] = uint8_t(t.size() - 2);
    CHECK(parse(insert_before(base, sos, t)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::TableSlots);
  }
  {
    // Cr with its own tables (2 and 3 do not exist in baseline: Malformed), and Cr with table 0 while Cb uses 1 (not the same).
    s = segment_of(base, sos);
    s[10] = 0x22;
    CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Malformed);
    s[10] = 0x00;
    CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::TableSlots);
    // Both chroma components on the luma tables are fine (the chroma slot then holds them).
    s[8] = 0x00;
    CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Ok);
  }
  // Scans.
  s = segment_of(base, sos);
  s[s.size() - 2] = 1;                                                // spectral end 1: not sequential
  CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Malformed);
  s = segment_of(base, sos);
  s[5] = 2;                                                           // components out of frame order
  s[7] = 1;
  CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Scans);
  s = segment_of(base, sos);
  s[7] = 9;                                                           // an ID the frame does not have
  CHECK(parse(splice(base, sos, s)) == Gen7JpegParse::Malformed);
  {
    // A scan of the luma alone (non-interleaved).
    std::vector<uint8_t> one = {0xFF, 0xDA, 0, 8, 1, 1, 0x00, 0, 63, 0};
    std::vector<uint8_t> g = splice(base, sos, one);
    CHECK(parse(g) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Scans);
    // Two scans.
    std::vector<uint8_t> two(base.begin(), base.end() - 2);
    two.insert(two.end(), {0xFF, 0xDA, 0, 8, 1, 1, 0x00, 0, 63, 0, 0x12, 0x34, 0xFF, 0xD9});
    CHECK(parse(two) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::Scans);
  }
  // A DNL segment, an arithmetic-coding table.
  CHECK(parse(insert_before(base, sos, {0xFF, 0xDC, 0, 4, 0, 48})) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::NumberOfLines);
  CHECK(parse(insert_before(base, sos, {0xFF, 0xCC, 0, 4, 0, 0x11})) == Gen7JpegParse::Unsupported && pic.refusal == Gen7JpegRefusal::NotBaseline);
  // Comments, fill bytes, TEM and APPn are skipped.
  CHECK(parse(insert_before(base, sos, {0xFF, 0xFE, 0, 5, 'a', 'b', 'c', 0xFF, 0xFF, 0xFF, 0x01, 0xFF, 0xE5, 0, 2})) == Gen7JpegParse::Ok);
  // The restart interval.
  CHECK(parse(insert_before(base, sos, {0xFF, 0xDD, 0, 4, 0, 7})) == Gen7JpegParse::Ok && pic.restart_interval == 7);
  CHECK(parse(insert_before(base, sos, {0xFF, 0xDD, 0, 5, 0, 7, 0})) == Gen7JpegParse::Malformed);
  // Structure: no SOI, a scan before the frame, no EOI, EOI before a scan, a restart marker between segments, a segment length below 2.
  f = base;
  f[1] = 0xD9;
  CHECK(parse(f) == Gen7JpegParse::Malformed);
  CHECK(parse(insert_before(base, sof, segment_of(base, sos))) == Gen7JpegParse::Malformed);
  f.assign(base.begin(), base.end() - 2);
  CHECK(parse(f) == Gen7JpegParse::Truncated);
  CHECK(parse({0xFF, 0xD8, 0xFF, 0xD9}) == Gen7JpegParse::Malformed);
  CHECK(parse(insert_before(base, sos, {0xFF, 0xD3})) == Gen7JpegParse::Malformed);
  CHECK(parse(insert_before(base, sos, {0xFF, 0xE1, 0, 1})) == Gen7JpegParse::Malformed);
  CHECK(parse({0xFF, 0xD8}) == Gen7JpegParse::Truncated);
  CHECK(parse({}) == Gen7JpegParse::Truncated);
}

// Every truncation of every picture: never Ok, never out of the view. 3000 random bit flips: whatever is Ok is consistent.
void test_parse_damage() {
  printf("parse damage\n");
  uint32_t seed = 12345;
  const auto next = [&seed]() { return seed = seed * 1103515245u + 12345u, seed >> 8; };
  uint32_t ok_flips = 0;
  for (const Picture& p : kPictures) {
    const std::vector<uint8_t> f = read_file(p.name);
    Gen7JpegPicture pic;
    for (size_t n = 0; n + 1 < f.size(); ++n) {
      std::vector<uint8_t> cut(f.begin(), f.begin() + long(n));   // a view of its own, so ASan sees any read past it
      const Gen7JpegParse r = gen7_parse_jpeg(view(cut), &pic);
      if (r == Gen7JpegParse::Ok) {
        printf("FAILED: %s cut at %zu parses\n", p.name, n);
        ++g_failed;
        break;
      }
    }
    for (int k = 0; k < 3000 / int(sizeof kPictures / sizeof kPictures[0]); ++k) {
      std::vector<uint8_t> g = f;
      const int flips = 1 + int(next() % 3);
      for (int i = 0; i < flips; ++i) g[next() % g.size()] ^= uint8_t(1u << (next() % 8));
      if (gen7_parse_jpeg(view(g), &pic) != Gen7JpegParse::Ok) continue;
      ++ok_flips;
      Gen7JpegLayout l;
      bool consistent = pic.scan_size > 0 && uint64_t(pic.scan_offset) + pic.scan_size <= g.size() && gen7_jpeg_layout(pic, &l) &&
                        check_mfx_surface(gen7_jpeg_surface(l, 0x10000)) == intel_mem::MemStatus::Ok && pic.mcu_count() > 0;
      for (const JpegHuffmanTable& t : pic.huffman) {
        uint32_t dc = 0, ac = 0;
        for (uint8_t b : t.dc_bits) dc += b;
        for (uint8_t b : t.ac_bits) ac += b;
        consistent &= dc <= 12 && ac <= 162;
      }
      if (!consistent) {
        printf("FAILED: %s flipped parses inconsistently\n", p.name);
        ++g_failed;
        break;
      }
    }
  }
  CHECK(ok_flips > 0);   // most flips land in the entropy-coded data
}

void test_layouts() {
  printf("layouts\n");
  Gen7JpegPicture p;
  Gen7JpegLayout l;
  // 4:2:0, 75 x 37: 5 x 3 MCUs of 16 x 16; PIC_STATE's 2 x ceil(n / 16) blocks agree.
  p.width = 75, p.height = 37, p.component_count = 3, p.sampling = JpegSampling::Yuv420, p.max_h = 2, p.max_v = 2;
  p.components[0] = {1, 2, 2, 0}, p.components[1] = {2, 1, 1, 1}, p.components[2] = {3, 1, 1, 1};
  p.mcus_x = 5, p.mcus_y = 3;
  CHECK(gen7_jpeg_layout(p, &l));
  CHECK(l.width == 80 && l.height == 48 && l.chroma_width == 40 && l.chroma_height == 24 && l.pitch == 128);
  CHECK(l.cb_row == 64 && l.cr_row == 96 && l.bytes == 128u * 128u && l.format == mfx::kFormatPlanar420);
  MfxSurface s = gen7_jpeg_surface(l, 0x20000);
  CHECK(!s.interleave_chroma && s.cb_row == 64 && s.cr_row == 96 && check_mfx_surface(s) == intel_mem::MemStatus::Ok);
  // 4:1:1, 100 x 24: MCUs of 32 x 8 (4 x 3), but PIC_STATE counts 4 x ceil(24 / 32) = 4 block rows: the plane is 32 lines.
  p.width = 100, p.height = 24, p.sampling = JpegSampling::Yuv411, p.max_h = 4, p.max_v = 1;
  p.components[0] = {1, 4, 1, 0};
  p.mcus_x = 4, p.mcus_y = 3;
  CHECK(gen7_jpeg_layout(p, &l));
  CHECK(l.width == 128 && l.height == 32 && l.chroma_width == 32 && l.chroma_height == 32 && l.format == mfx::kFormatPlanar411);
  CHECK(l.cb_row == 32 && l.cr_row == 64 && l.bytes == 128u * 96u);
  // 4:2:2 with two luma blocks, 72 x 40: MCUs 16 x 8 (5 rows), PIC_STATE 2 x ceil(40 / 16) = 6 block rows: 48 lines.
  p.width = 72, p.height = 40, p.sampling = JpegSampling::Yuv422H2Y, p.max_h = 2, p.max_v = 1;
  p.components[0] = {1, 2, 1, 0};
  p.mcus_x = 5, p.mcus_y = 5;
  CHECK(gen7_jpeg_layout(p, &l));
  CHECK(l.width == 80 && l.height == 48 && l.chroma_width == 40 && l.chroma_height == 48 && l.format == mfx::kFormatPlanar422);
  // 4:2:2 with four luma blocks: chroma half across, whole height.
  p.width = 48, p.height = 40, p.sampling = JpegSampling::Yuv422H4Y, p.max_h = 2, p.max_v = 2;
  p.components[0] = {1, 2, 2, 0}, p.components[1] = {2, 1, 2, 1}, p.components[2] = {3, 1, 2, 1};
  p.mcus_x = 3, p.mcus_y = 3;
  CHECK(gen7_jpeg_layout(p, &l));
  CHECK(l.width == 48 && l.height == 48 && l.chroma_width == 24 && l.chroma_height == 48 && l.format == mfx::kFormatPlanar422);
  CHECK(check_mfx_surface(gen7_jpeg_surface(l, 0x20000)) == intel_mem::MemStatus::Ok);
  // 4:0:0: one plane.
  p.width = 50, p.height = 30, p.component_count = 1, p.sampling = JpegSampling::Yuv400, p.max_h = p.max_v = 1;
  p.mcus_x = 7, p.mcus_y = 4;
  CHECK(gen7_jpeg_layout(p, &l));
  CHECK(l.width == 56 && l.height == 32 && l.cb_row == 0 && l.cr_row == 0 && l.format == mfx::kFormatMonochrome && l.bytes == 128u * 32u);
  CHECK(check_mfx_surface(gen7_jpeg_surface(l, 0x20000)) == intel_mem::MemStatus::Ok);
  // 4096 x 4096 fits; a two-component picture does not.
  p.width = p.height = 4096, p.mcus_x = p.mcus_y = 512;
  CHECK(gen7_jpeg_layout(p, &l));
  p.component_count = 2;
  CHECK(!gen7_jpeg_layout(p, &l));
}

// ------------------------------------------------------------------------------------------------- the MFX engine stand-in

constexpr uint32_t op(uint32_t pipeline, uint32_t opcode, uint32_t a, uint32_t b) { return (3u << 13) | (pipeline << 11) | (opcode << 8) | (a << 5) | b; }
constexpr uint32_t kPipeModeSelect = op(2, 0, 0, 0), kSurfaceState = op(2, 0, 0, 1), kPipeBufAddr = op(2, 0, 0, 2), kIndObjBase = op(2, 0, 0, 3),
                   kBspBufBase = op(2, 0, 0, 4), kQmState = op(2, 0, 0, 7), kAvcImgState = op(2, 1, 0, 0), kAvcDirectMode = op(2, 1, 0, 2),
                   kAvcSliceState = op(2, 1, 0, 3), kAvcBsdObject = op(2, 1, 1, 8), kJpegPicState = op(2, 7, 0, 0), kJpegHuffTable = op(2, 7, 0, 2),
                   kJpegBsdObject = op(2, 7, 1, 8);

uint32_t bits(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((1u << (high - low + 1)) - 1u); }

constexpr uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                 41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// A Huffman table from its counts and values (canonical codes, T.81 Annex C).
struct Huff {
  int32_t max_code[17] = {}, value_index[17] = {}, min_code[17] = {};
  std::vector<uint8_t> values;
  void build(const uint8_t* counts, uint32_t lengths, const uint8_t* vals) {
    int32_t code = 0, k = 0;
    for (uint32_t l = 1; l <= 16; ++l) {
      const uint32_t n = l <= lengths ? counts[l - 1] : 0;
      value_index[l] = k;
      min_code[l] = code;
      code += int32_t(n);
      k += int32_t(n);
      max_code[l] = n ? code - 1 : -1;
      code <<= 1;
    }
    values.assign(vals, vals + k);
  }
};

struct BitReader {
  const uint8_t* data;
  size_t size, at = 0;
  uint32_t acc = 0, count = 0;
  bool marker = false;   // a marker was met: zeros from here
  uint32_t bit() {
    if (count == 0) {
      uint32_t b = 0;
      if (!marker && at < size) {
        b = data[at];
        if (b == 0xFF) {
          if (at + 1 < size && data[at + 1] == 0) {
            at += 2;
          } else {
            marker = true;
            b = 0;
          }
        } else {
          ++at;
        }
      }
      acc = b;
      count = 8;
    }
    --count;
    return (acc >> count) & 1u;
  }
  uint32_t get(uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = (v << 1) | bit();
    return v;
  }
  int decode(const Huff& h) {
    int32_t code = 0;
    for (uint32_t l = 1; l <= 16; ++l) {
      code = (code << 1) | int32_t(bit());
      if (h.max_code[l] >= code && code >= h.min_code[l] && h.max_code[l] >= 0) return h.values[size_t(h.value_index[l] + code - h.min_code[l])];
    }
    return -1;
  }
  // At a restart boundary: the next bytes are RSTn.
  bool restart(uint32_t n) {
    count = 0;
    if (at + 1 < size && data[at] == 0xFF && data[at + 1] == 0xD0 + (n & 7)) {
      at += 2;
      marker = false;
      return true;
    }
    return false;
  }
};

int32_t extend(uint32_t v, uint32_t n) { return n == 0 ? 0 : (v < (1u << (n - 1)) ? int32_t(v) - int32_t((1u << n) - 1) : int32_t(v)); }

struct FakeMfx {
  IntelGen7VideoEngine* engine = nullptr;
  bool long_form = false, swizzle = false;
  bool hang_next = false;
  const std::vector<uint8_t>* file = nullptr;   // the file the session is decoding
  const Picture* expect = nullptr;
  int batches = 0, problems = 0;
  // What the last batch decoded: the planes at the surface's sizes.
  std::vector<uint8_t> plane[3];
  uint32_t plane_w[3] = {}, plane_h[3] = {};
  uint32_t hmax = 1, vmax = 1, ch = 1, cv = 1, components = 1;

  void problem(const char* what) {
    ++problems;
    printf("  fake MFX (%s): %s\n", expect ? expect->name : "?", what);
  }
  uint8_t* host(uint32_t address, uint64_t bytes) {
    if (engine == nullptr || engine->space() == nullptr || bytes == 0) return nullptr;
    const Optional<uint64_t> first = engine->space()->translate(address);
    const Optional<uint64_t> last = engine->space()->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(first.value());
  }

  bool run(uint32_t address) {
    ++batches;
    if (hang_next) {
      hang_next = false;
      return false;
    }
    const uint32_t* d = reinterpret_cast<const uint32_t*>(host(address, 4096));
    if (d == nullptr || file == nullptr || expect == nullptr) {
      problem("batch not mapped, or no picture expected");
      return true;
    }
    // Phase 0: before any pipe mode; 1: the AVC workaround picture; 2: the JPEG picture.
    int phase = 0, flushes = 0;
    bool first_flush = false, wa_done = false;
    uint32_t surf[6] = {}, out_pre = 0, bitstream = 0, pic[3] = {}, scan[6] = {};
    uint32_t wa_surface = 0, wa_intra = 0, wa_bsd = 0, wa_mpr = 0, wa_slice = 0, wa_avc_bsd[2] = {};
    bool have_pic = false, have_scan = false;
    int scans = 0;
    uint8_t qm[4][64] = {};
    bool have_qm[4] = {};
    Huff dc[2], ac[2];
    bool have_huff[2] = {};
    size_t i = 0;
    for (int guard = 0; guard < 100000; ++guard) {
      const uint32_t h = d[i];
      if (h == 0) { ++i; continue; }
      if (h == 0x05000000u) break;
      if ((h >> 29) == 0) {
        if (((h >> 23) & 0x3f) == 0x26) {
          if (i == 0) first_flush = (h & (1u << 7)) != 0;
          if ((h & (1u << 7)) == 0) problem("a flush without the video-cache invalidate");
          ++flushes;
          if (flushes == 2 && phase != 1) problem("the second flush is not after the workaround");
        }
        i += (h & 0x3f) + 2;
        continue;
      }
      const size_t len = (h & 0xfff) + 2;
      const uint32_t* c = d + i;
      switch (h >> 16) {
        case kPipeModeSelect:
          if (bits(c[1], 0, 3) == mfx::kStandardAvc && phase == 0) {
            phase = 1;
            if (bits(c[1], 8, 8) != 1 || bits(c[1], 9, 9) != 0 || bits(c[1], 4, 4) != 0) problem("workaround PIPE_MODE_SELECT");
          } else if (bits(c[1], 0, 3) == mfx::kStandardJpeg && phase == 1) {
            phase = 2;
            if (bits(c[1], 4, 4) != 0 || bits(c[1], 8, 8) != 1 || bits(c[1], 9, 9) != 0 || bits(c[1], 15, 16) != 0 || bits(c[1], 17, 17) != 1)
              problem("JPEG PIPE_MODE_SELECT");
          } else {
            problem("PIPE_MODE_SELECT order (the workaround picture must come first)");
          }
          break;
        case kSurfaceState:
          if (phase == 1) {
            wa_surface = 1;
            if (bits(c[2], 4, 17) != 15 || bits(c[2], 18, 31) != 15 || bits(c[3], 27, 27) != 1 || bits(c[3], 28, 31) != mfx::kFormatPlanar420)
              problem("workaround SURFACE_STATE (16 x 16 NV12)");
          } else {
            for (int k = 0; k < 6; ++k) surf[k] = c[k];
          }
          break;
        case kPipeBufAddr:
          if (len != (long_form ? 61u : 24u)) problem("PIPE_BUF_ADDR_STATE length");
          if (phase == 1) {
            wa_surface = c[1];
            wa_intra = long_form ? c[13] : c[5];
            if (wa_intra == 0 || host(wa_intra, kJpegWorkaroundIntraRowBytes) == nullptr) problem("workaround intra row store");
          } else {
            out_pre = c[1];
            const uint32_t others = long_form ? (c[4] | c[13] | c[16]) : (c[2] | c[5] | c[6]);
            if (others != 0) problem("JPEG PIPE_BUF_ADDR_STATE: only the pre-deblocking output");
            for (int k = 0; k < 16; ++k)
              if ((long_form ? c[19 + 2 * k] : c[7 + k]) != 0) problem("JPEG with a reference");
          }
          break;
        case kBspBufBase:
          if (phase != 1) { problem("BSP_BUF_BASE_ADDR_STATE outside the workaround"); break; }
          wa_bsd = c[1];
          wa_mpr = long_form ? c[4] : c[2];
          if (host(wa_bsd, kJpegWorkaroundBsdMpcBytes) == nullptr || host(wa_mpr, kJpegWorkaroundMprBytes) == nullptr) problem("workaround row stores");
          break;
        case kIndObjBase:
          if (len != (long_form ? 26u : 11u)) problem("IND_OBJ_BASE_ADDR_STATE length");
          if ((long_form ? c[4] : c[2]) != 0x80000000u) problem("bitstream upper bound");
          if (phase == 1) wa_slice = c[1];
          else bitstream = c[1];
          break;
        case kQmState:
          if (phase == 1) break;   // the workaround's flat AVC matrices
          if (c[1] > 3) { problem("QM type"); break; }
          for (int k = 0; k < 64; ++k) qm[c[1]][k] = uint8_t(c[2 + k / 4] >> (8 * (k % 4)));
          have_qm[c[1]] = true;
          break;
        case kAvcImgState:
        case kAvcDirectMode:
        case kAvcSliceState:
          if (phase != 1) problem("an AVC command outside the workaround");
          break;
        case kAvcBsdObject:
          if (phase != 1) problem("an AVC object outside the workaround");
          wa_avc_bsd[0] = c[1];
          wa_avc_bsd[1] = c[2];
          wa_done = true;
          break;
        case kJpegPicState:
          if (phase != 2 || len != 3) problem("JPEG_PIC_STATE");
          for (int k = 0; k < 3; ++k) pic[k] = c[k];
          have_pic = true;
          break;
        case kJpegHuffTable: {
          if (phase != 2 || len != 53) { problem("JPEG_HUFF_TABLE_STATE length"); break; }
          const uint32_t id = c[1] & 1u;
          const auto byte = [c](uint32_t dw, uint32_t k) { return uint8_t(c[dw + k / 4] >> (8 * (k % 4))); };
          uint8_t dc_bits[12], dc_vals[12], ac_bits[16], ac_vals[162];
          for (uint32_t k = 0; k < 12; ++k) dc_bits[k] = byte(2, k), dc_vals[k] = byte(5, k);
          for (uint32_t k = 0; k < 16; ++k) ac_bits[k] = byte(8, k);
          for (uint32_t k = 0; k < 162; ++k) ac_vals[k] = byte(12, k);
          if ((c[52] >> 16) != 0) problem("JPEG_HUFF_TABLE_STATE padding");
          dc[id].build(dc_bits, 12, dc_vals);
          ac[id].build(ac_bits, 16, ac_vals);
          have_huff[id] = true;
          break;
        }
        case kJpegBsdObject:
          if (phase != 2 || len != 6) problem("MFD_JPEG_BSD_OBJECT");
          for (int k = 0; k < 6; ++k) scan[k] = c[k];
          have_scan = true;
          ++scans;
          break;
        default: problem("unexpected command"); break;
      }
      i += len;
    }
    if (!first_flush || flushes != 2) problem("the flushes of rule 2 and step 3");
    if (!wa_done || wa_surface == 0 || wa_slice == 0) problem("no workaround picture");
    const uint8_t* slice = host(wa_slice, kJpegWorkaroundSliceBytes);
    if (slice == nullptr || memcmp(slice, kJpegWorkaroundSlice, kJpegWorkaroundSliceBytes) != 0) problem("the workaround slice");
    if (wa_avc_bsd[0] != kJpegWorkaroundSliceBytes || wa_avc_bsd[1] != 0) problem("the workaround slice object");
    if (host(wa_surface, 16 * 128) == nullptr) problem("the workaround surface");
    if (!have_pic || !have_scan || scans != 1) {
      problem("no picture state or scan");
      return true;
    }
    // The picture state and surface against the file.
    Gen7JpegPicture p;
    if (gen7_parse_jpeg(ConstByteView(file->data(), file->size()), &p) != Gen7JpegParse::Ok) {
      problem("the engine was given a file the reader refuses");
      return true;
    }
    const JpegSampling sampling = JpegSampling(bits(pic[1], 0, 2));
    if (sampling != expect->sampling || bits(pic[1], 4, 5) != 0) problem("JPEG_PIC_STATE DW1");
    uint32_t wb = 0, hb = 0;
    if (!jpeg_blocks(sampling, p.width, p.height, &wb, &hb) || bits(pic[2], 0, 12) + 1 != wb || bits(pic[2], 16, 28) + 1 != hb)
      problem("JPEG_PIC_STATE frame size in blocks");
    components = sampling == JpegSampling::Yuv400 ? 1 : 3;
    hmax = 1, vmax = 1, ch = 1, cv = 1;
    uint32_t format = mfx::kFormatMonochrome;
    switch (sampling) {
      case JpegSampling::Yuv420: hmax = vmax = 2, format = mfx::kFormatPlanar420; break;
      case JpegSampling::Yuv422H2Y: hmax = 2, format = mfx::kFormatPlanar422; break;
      case JpegSampling::Yuv422H4Y: hmax = vmax = 2, cv = 2, format = mfx::kFormatPlanar422; break;
      case JpegSampling::Yuv411: hmax = 4, format = mfx::kFormatPlanar411; break;
      case JpegSampling::Yuv400: break;
      default: problem("a sampling the engine is not given"); return true;
    }
    const uint32_t width = bits(surf[2], 4, 17) + 1, height = bits(surf[2], 18, 31) + 1, pitch = bits(surf[3], 3, 19) + 1;
    const uint32_t cb_row = bits(surf[4], 0, 15), cr_row = bits(surf[5], 0, 16);
    if (bits(surf[3], 0, 1) != 3 || bits(surf[3], 27, 27) != 0 || bits(surf[3], 28, 31) != format || pitch % 128 != 0 || pitch < width)
      problem("JPEG SURFACE_STATE");
    if (width < wb * 8 || height < hb * 8) problem("the surface is smaller than PIC_STATE's frame");
    const uint32_t mcus_x = wb / hmax;
    const uint32_t mcu_count = bits(scan[4], 0, 25), mask = bits(scan[4], 27, 29), interleaved = bits(scan[4], 30, 30);
    if (mcus_x == 0 || mcu_count == 0 || mcu_count % mcus_x != 0) {
      problem("MCU count");
      return true;
    }
    const uint32_t mcus_y = mcu_count / mcus_x;
    if (mcu_count != p.mcu_count() || mask != (components == 1 ? 1u : 7u) || interleaved != (components == 1 ? 0u : 1u) ||
        bits(scan[3], 0, 12) != 0 || bits(scan[3], 16, 28) != 0 || scan[5] != expect->restart)
      problem("MFD_JPEG_BSD_OBJECT DW3 to DW5");
    if (scan[1] != p.scan_size || scan[2] != p.scan_offset) problem("the scan's bytes");
    for (uint32_t k = 0; k < 4; ++k)
      if (have_qm[k] != (k < components)) problem("QM_STATE per component");
    for (uint32_t k = 0; k < components; ++k) {
      // The table in raster order is the DQT's in zigzag order.
      for (uint32_t z = 0; z < 64; ++z)
        if (qm[k][kZigzag[z]] != p.quant[k][z]) { problem("QM_STATE entries"); break; }
    }
    if (!have_huff[0] || have_huff[1] != (components == 3)) problem("Huffman slots");
    // The planes: luma at row 0, Cb and Cr at their rows; each must fit before the next.
    plane_w[0] = width, plane_h[0] = components == 1 ? height : cb_row;
    plane_w[1] = plane_w[2] = width / hmax * ch;
    plane_h[1] = plane_h[2] = height / vmax * cv;
    if (components == 3 && (cb_row < height || cr_row < cb_row + plane_h[1])) problem("plane rows");
    if (components == 1 && (cb_row != 0 || cr_row != 0)) problem("monochrome plane rows");
    const uint64_t rows = components == 1 ? height : uint64_t(cr_row) + plane_h[2];
    uint8_t* surface = host(out_pre, uint64_t(pitch) * ((rows + 31) / 32 * 32));
    const uint8_t* bitstream_bytes = host(bitstream + scan[2], scan[1]);
    if (surface == nullptr || bitstream_bytes == nullptr || bitstream % 4096 != 0) {
      problem("surface or bitstream not mapped");
      return true;
    }
    if (memcmp(bitstream_bytes, file->data() + p.scan_offset, p.scan_size) != 0) problem("the bitstream buffer does not hold the scan");
    // Decode.
    for (uint32_t k = 0; k < 3; ++k) plane[k].assign(size_t(plane_w[k]) * plane_h[k], 0);
    BitReader br{bitstream_bytes, scan[1]};
    int32_t pred[3] = {};
    uint32_t restarts = 0;
    float cosine[8][8];
    for (int x = 0; x < 8; ++x)
      for (int u = 0; u < 8; ++u) cosine[x][u] = float(cos((2 * x + 1) * u * M_PI / 16.0) * (u == 0 ? M_SQRT1_2 : 1.0));
    bool broken = false;
    for (uint32_t m = 0; m < mcu_count && !broken; ++m) {
      if (scan[5] != 0 && m != 0 && m % scan[5] == 0) {
        if (!br.restart(restarts++)) { problem("restart marker missing"); broken = true; break; }
        pred[0] = pred[1] = pred[2] = 0;
      }
      const uint32_t mx = m % mcus_x, my = m / mcus_x;
      for (uint32_t c = 0; c < components && !broken; ++c) {
        const uint32_t bh = components == 1 ? 1 : (c == 0 ? hmax : ch), bv = components == 1 ? 1 : (c == 0 ? vmax : cv);
        const uint32_t slot = c == 0 ? 0 : 1;
        for (uint32_t by = 0; by < bv && !broken; ++by)
          for (uint32_t bx = 0; bx < bh && !broken; ++bx) {
            int32_t coef[64] = {};
            const int s = br.decode(dc[slot]);
            if (s < 0 || s > 11) { problem("bad DC code"); broken = true; break; }
            pred[c] += extend(br.get(uint32_t(s)), uint32_t(s));
            coef[0] = pred[c] * qm[c][0];
            for (uint32_t k = 1; k < 64;) {
              const int rs = br.decode(ac[slot]);
              if (rs < 0) { problem("bad AC code"); broken = true; break; }
              const uint32_t r = uint32_t(rs) >> 4, sz = uint32_t(rs) & 15;
              if (sz == 0) {
                if (r != 15) break;
                k += 16;
                continue;
              }
              k += r;
              if (k > 63) { problem("AC run past the block"); broken = true; break; }
              coef[kZigzag[k]] = extend(br.get(sz), sz) * qm[c][kZigzag[k]];
              ++k;
            }
            const uint32_t x0 = (mx * bh + bx) * 8, y0 = (my * bv + by) * 8;
            for (int y = 0; y < 8; ++y)
              for (int x = 0; x < 8; ++x) {
                float sum = 0;
                for (int v = 0; v < 8; ++v)
                  for (int u = 0; u < 8; ++u) sum += cosine[x][u] * cosine[y][v] * float(coef[v * 8 + u]);
                const long value = lroundf(sum / 4.0f) + 128;
                const uint32_t px = x0 + uint32_t(x), py = y0 + uint32_t(y);
                if (px >= plane_w[c] || py >= plane_h[c]) { problem("a block outside its plane"); broken = true; break; }
                plane[c][size_t(py) * plane_w[c] + px] = uint8_t(value < 0 ? 0 : value > 255 ? 255 : value);
              }
          }
      }
    }
    (void)mcus_y;
    // Into the surface, tiled.
    const uint32_t first_row[3] = {0, cb_row, cr_row};
    for (uint32_t c = 0; c < components; ++c)
      for (uint32_t y = 0; y < plane_h[c]; ++y)
        for (uint32_t x = 0; x < plane_w[c]; ++x) surface[gen7_y_tile_offset(pitch, x, first_row[c] + y, swizzle)] = plane[c][size_t(y) * plane_w[c] + x];
    return true;
  }

  // The session's documented conversion of these planes to I420 at the picture's size.
  std::vector<uint8_t> expected_i420(uint32_t w, uint32_t h) const {
    std::vector<uint8_t> out;
    for (uint32_t y = 0; y < h; ++y) out.insert(out.end(), plane[0].begin() + long(size_t(y) * plane_w[0]), plane[0].begin() + long(size_t(y) * plane_w[0] + w));
    const uint32_t cw = (w + 1) / 2, chh = (h + 1) / 2;
    for (uint32_t k = 1; k < 3; ++k)
      for (uint32_t cy = 0; cy < chh; ++cy)
        for (uint32_t cx = 0; cx < cw; ++cx) {
          if (components == 1) {
            out.push_back(128);
            continue;
          }
          const uint32_t rx = hmax / ch, ry = vmax / cv;
          const uint32_t xs[2] = {2 * cx, std::min(2 * cx + 1, w - 1)}, ys[2] = {2 * cy, std::min(2 * cy + 1, h - 1)};
          uint32_t sum = 0;
          for (uint32_t yy : ys)
            for (uint32_t xx : xs) sum += plane[k][size_t(yy / ry) * plane_w[k] + xx / rx];
          out.push_back(uint8_t((sum + 2) / 4));
        }
    return out;
  }
};

// ------------------------------------------------------------------------------------------------- the rig

uint32_t fixed_mhz() { return 3400; }

struct VideoChip {
  uint16_t device;
  bool haswell, bay_trail;
  uint8_t revision;
  const char* name;
};
constexpr VideoChip kIvb{0x0162, false, false, 9, "Ivy Bridge"};
constexpr VideoChip kByt{0x0155, false, true, 9, "Bay Trail"};
constexpr VideoChip kHsw{0x0412, true, false, 9, "Haswell B0+"};
constexpr VideoChip kHswA{0x0412, true, false, 1, "Haswell before B0"};

struct Rig {
  DmaArena arena{256ull << 20};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeIntelGen7Board board;
  driver::DriverRegistry registry;
  VideoChip chip;
  UniquePointer<driver::IDriverInstance> instance;
  FakeMfx mfx;

  explicit Rig(const VideoChip& c, bool swizzle = false) : board(c.device, c.haswell, c.bay_trail), chip(c) {
    board.pci.set32(0x08, 0x03000000u | c.revision);
    register_intel_gen7(registry);
    IntelGen7Instance::set_cpu_frequency_source(&fixed_mhz);
    const PciDeviceInfo device{{0, 2, 0}, 0x8086, chip.device, 0x03, 0x00, 0x00};
    const driver::DriverRegistry::Match match = registry.match_pci(device, 0);
    if (!match) return;
    driver::DriverBindContext context;
    context.services.allocator = &arena;
    context.services.register_spaces = &board;
    context.services.time = &time;
    context.services.interrupts = &lines;
    context.services.pci = &board.pci;
    context.pci_device = device;
    context.match_index = match.match_index;
    instance = match.description->create(context);
    if (!instance) return;
    gen7()->set_ticker(false);
    gen7()->set_graphics(false);
    gen7()->set_display(false);
    gen7()->gt_options().bit6_swizzle = swizzle;
    if (!instance->start()) printf("start failed: %s\n", instance->status());
    mfx.long_form = c.haswell && c.revision >= 2;
    mfx.swizzle = swizzle;
    if (gen7()->video_part()) mfx.engine = gen7()->video_part()->engine();
    board.on_batch = [this](uint32_t base, uint32_t, uint32_t address) { return base != kVideoBase || mfx.file == nullptr || mfx.run(address); };
  }
  ~Rig() { board.on_batch = nullptr; }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
  IVideoCodecDevice* video() { return instance ? instance->video_codec() : nullptr; }
  uint32_t video_batches() {
    uint32_t n = 0;
    for (const FakeIntelGen7Board::BatchStart& b : board.batches()) n += b.engine_base == kVideoBase;
    return n;
  }
};

DecoderConfig mjpeg(PixelFormat output = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = VideoCodec::Mjpeg;
  c.output = output;
  return c;
}

// One packet through a session; the frame it gives out (tight I420, or the raw first plane for BGRA).
bool decode_one(IVideoDecoder& d, const std::vector<uint8_t>& file, int64_t pts, std::vector<uint8_t>* out, VideoFormat* format) {
  VideoPacket p;
  p.data = view(file);
  p.pts_us = pts;
  if (d.submit(p) != SubmitResult::Accepted) return false;
  if (d.submit(p) != SubmitResult::Full) return false;   // one picture held until it is read
  VideoFrame f;
  if (!d.receive(&f)) return false;
  if (f.pts_us != pts || !f.keyframe || f.limited_range) return false;
  *format = f.format;
  if (f.format.pixel_format == PixelFormat::I420) {
    *out = tight(f);
  } else {
    out->clear();
    for (uint32_t y = 0; y < f.format.height; ++y) out->insert(out->end(), f.plane[0] + uint64_t{y} * f.stride[0], f.plane[0] + uint64_t{y} * f.stride[0] + f.format.width * 4u);
  }
  VideoFrame again;
  return !d.receive(&again);
}

// ------------------------------------------------------------------------------------------------- the session tests

void test_device(const VideoChip& chip) {
  printf("device %s\n", chip.name);
  Rig rig(chip);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  CHECK((video->info().decode_codecs & codec_mask(VideoCodec::Mjpeg)) != 0);
  CHECK((video->info().accelerated_decode_codecs & codec_mask(VideoCodec::Mjpeg)) != 0);
  CHECK(video->can_decode(VideoCodec::Mjpeg) && !video->can_encode(VideoCodec::Mjpeg));
  CHECK(strstr(video->engine_summary(), "JPEG") != nullptr);
  UniquePointer<IVideoDecoder> d = video->create_decoder(mjpeg());
  CHECK(d);
  if (d) {
    CHECK(d->codec() == VideoCodec::Mjpeg);
    CHECK(d->output_format().width == 0);
  }
  DecoderConfig with_config = mjpeg();
  const uint8_t record[2] = {1, 2};
  with_config.codec_config = ConstByteView(record, 2);
  CHECK(!video->create_decoder(with_config));
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// Every picture through a session on `chip`: engine pictures equal the stand-in's planes and are within tolerance of the CPU decoder;
// the others are the CPU decoder's.
void compare_pictures(const VideoChip& chip, bool swizzle) {
  printf("pictures %s%s\n", chip.name, swizzle ? " swizzled" : "");
  Rig rig(chip, swizzle);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  UniquePointer<IVideoDecoder> d = video->create_decoder(mjpeg());
  CHECK(d);
  if (!d) return;
  IntelGen7JpegDecoder* s = static_cast<IntelGen7JpegDecoder*>(d.get());
  uint64_t engine = 0, cpu = 0;
  int64_t pts = 0;
  for (const Picture& p : kPictures) {
    const std::vector<uint8_t> file = read_file(p.name);
    rig.mfx.file = &file;
    rig.mfx.expect = &p;
    const int batches = rig.mfx.batches, problems = rig.mfx.problems;
    std::vector<uint8_t> out;
    VideoFormat format;
    pts += 40000;
    const bool ok = decode_one(*d, file, pts, &out, &format);
    CHECK(ok);
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> reference = cpu_i420(rig.arena, file, &w, &h);
    if (reference.empty() && p.sampling == JpegSampling::Yuv411) {
      // The CPU decoder refuses 4:1:1: libjpeg's luma (make_jpeg.py) is the reference, the chroma is not compared.
      Gen7JpegPicture pic;
      CHECK(gen7_parse_jpeg(view(file), &pic) == Gen7JpegParse::Ok);
      w = pic.width, h = pic.height;
      reference = read_file("jpeg411.y");
      CHECK_EQ(reference.size(), size_t(w) * h);
      reference.resize(out.size(), 0);
      std::copy(out.begin() + long(size_t(w) * h), out.end(), reference.begin() + long(size_t(w) * h));
    }
    CHECK(format.width == w && format.height == h && format.pixel_format == PixelFormat::I420);
    CHECK(d->output_format().width == w && d->output_format().height == h);
    if (p.engine) {
      engine += 1;
      CHECK_EQ(rig.mfx.batches, batches + 1);
      CHECK_EQ(rig.mfx.problems, problems);
      CHECK(s->last_parse() == Gen7JpegParse::Ok && s->last_failure() == Gen7VideoFailure::None);
      // Exactly the stand-in's planes, converted.
      const std::vector<uint8_t> expected = rig.mfx.expected_i420(w, h);
      if (out != expected) printf("FAILED %s %s: the session's picture is not the engine's planes\n", chip.name, p.name);
      CHECK(out == expected);
      // Within the inverse-transform tolerance of the CPU decoder (float against integer IDCT: the peak error of 1 that IEEE 1180
      // allows; the CPU's chroma is fancy upsampled then averaged, a different filter: its mean difference is below 1, its largest
      // bounded by the pictures' slopes).
      uint32_t luma_max = 0, chroma_max = 0;
      uint64_t chroma_sum = 0;
      const size_t luma = size_t(w) * h;
      for (size_t k = 0; k < out.size() && k < reference.size(); ++k) {
        const uint32_t diff = uint32_t(abs(int(out[k]) - int(reference[k])));
        if (k < luma) {
          luma_max = std::max(luma_max, diff);
        } else {
          chroma_max = std::max(chroma_max, diff);
          chroma_sum += diff;
        }
      }
      const double chroma_mean = double(chroma_sum) / double(out.size() - luma);
      if (luma_max > 1 || chroma_mean > 1.0 || chroma_max > 8)
        printf("FAILED %s: luma max %u, chroma max %u mean %.2f against the CPU decoder\n", p.name, luma_max, chroma_max, chroma_mean);
      CHECK(out.size() == reference.size() && luma_max <= 1 && chroma_mean <= 1.0 && chroma_max <= 8);
    } else {
      cpu += 1;
      CHECK_EQ(rig.mfx.batches, batches);
      CHECK(s->last_parse() == Gen7JpegParse::Unsupported && s->last_refusal() == p.refusal);
      CHECK(out == reference);
    }
  }
  CHECK_EQ(s->pictures_decoded(), engine);
  CHECK_EQ(s->cpu_pictures(), cpu);
  CHECK_EQ(s->pictures_failed(), 0);
  CHECK_EQ(d->statistics().frames, engine + cpu);
  CHECK_EQ(d->statistics().packets, engine + cpu);
  CHECK_EQ(d->statistics().errors, 0);
  CHECK_EQ(rig.video_batches(), engine);
  // Every batch is a non-privileged PPGTT batch on the video ring.
  for (const FakeIntelGen7Board::BatchStart& b : rig.board.batches())
    if (b.engine_base == kVideoBase) CHECK((b.dw0 & (1u << 8)) != 0);
  // A damaged file neither can decode is Invalid and counted; the session goes on.
  std::vector<uint8_t> junk = {0xFF, 0xD8, 0xFF, 0xC0, 0, 2, 0xFF, 0xD9};
  VideoPacket bad;
  bad.data = view(junk);
  CHECK(d->submit(bad) == SubmitResult::Invalid);
  CHECK_EQ(d->statistics().errors, 1);
  const std::vector<uint8_t> file = read_file("jpeg420.jpg");
  rig.mfx.file = &file;
  rig.mfx.expect = &kPictures[0];
  std::vector<uint8_t> out;
  VideoFormat format;
  CHECK(decode_one(*d, file, 1, &out, &format));
  // reset() drops a picture not read.
  VideoPacket good;
  good.data = view(file);
  CHECK(d->submit(good) == SubmitResult::Accepted);
  d->reset();
  VideoFrame f;
  CHECK(!d->receive(&f));
  rig.mfx.file = nullptr;
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// The BGRA session gives the I420 picture converted (full range, BT.601).
void test_bgra() {
  printf("bgra\n");
  Rig rig(kHsw);
  if (!rig.video()) {
    ++g_failed;
    return;
  }
  UniquePointer<IVideoDecoder> i420 = rig.video()->create_decoder(mjpeg());
  UniquePointer<IVideoDecoder> bgra = rig.video()->create_decoder(mjpeg(PixelFormat::Bgra8888));
  CHECK(i420 && bgra);
  if (!i420 || !bgra) return;
  for (const char* name : {"jpeg422.jpg", "jpeg_grey.jpg", "jpeg444.jpg"}) {
    const std::vector<uint8_t> file = read_file(name);
    const Picture* p = nullptr;
    for (const Picture& q : kPictures)
      if (strcmp(q.name, name) == 0) p = &q;
    rig.mfx.file = &file;
    rig.mfx.expect = p;
    std::vector<uint8_t> a, b;
    VideoFormat fa, fb;
    CHECK(decode_one(*i420, file, 5, &a, &fa));
    CHECK(decode_one(*bgra, file, 5, &b, &fb));
    CHECK(fb.pixel_format == PixelFormat::Bgra8888 && fb.width == fa.width && fb.height == fa.height);
    VideoFrame in;
    in.format = fa;
    in.plane[0] = a.data();
    in.plane[1] = a.data() + size_t(fa.width) * fa.height;
    in.plane[2] = in.plane[1] + size_t(fa.chroma_width()) * fa.chroma_height();
    in.stride[0] = fa.width;
    in.stride[1] = in.stride[2] = fa.chroma_width();
    in.limited_range = false;
    VideoFrameBuffer expect(rig.arena);
    CHECK(expect.allocate({fa.width, fa.height, PixelFormat::Bgra8888}) && convert_frame(in, expect));
    std::vector<uint8_t> e;
    for (uint32_t y = 0; y < fa.height; ++y) {
      const ByteView row = expect.plane(0).subview(uint64_t(y) * expect.format().plane_stride(0), fa.width * 4u);
      e.insert(e.end(), row.begin(), row.end());
    }
    CHECK(b == e);
  }
  rig.mfx.file = nullptr;
  i420 = UniquePointer<IVideoDecoder>();
  bgra = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// A hung batch: the picture comes from the CPU and is counted; the heartbeat resets the engine, and the next picture is the engine's.
void test_hang(const VideoChip& chip) {
  printf("hang %s\n", chip.name);
  Rig rig(chip);
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(mjpeg()) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7JpegDecoder* s = static_cast<IntelGen7JpegDecoder*>(d.get());
  const std::vector<uint8_t> file = read_file("jpeg420_odd.jpg");
  rig.mfx.file = &file;
  rig.mfx.expect = &kPictures[1];
  uint32_t w = 0, h = 0;
  const std::vector<uint8_t> reference = cpu_i420(rig.arena, file, &w, &h);
  rig.mfx.hang_next = true;
  std::vector<uint8_t> out;
  VideoFormat format;
  CHECK(decode_one(*d, file, 1, &out, &format));
  CHECK(out == reference);
  CHECK_EQ(s->pictures_failed(), 1);
  CHECK_EQ(s->cpu_pictures(), 1);
  CHECK(s->last_failure() == Gen7VideoFailure::JobFailed || s->last_failure() == Gen7VideoFailure::SubmitRefused);
  CHECK_EQ(d->statistics().errors, 0);
  for (int i = 0; i < 8 && rig.board.hung(kVideoBase); ++i) {
    rig.time.advance(kDefaultHeartbeatMs * 1000 + 1000);
    rig.gen7()->tick_once();
  }
  CHECK(!rig.board.hung(kVideoBase));
  CHECK(decode_one(*d, file, 2, &out, &format));
  CHECK(out == rig.mfx.expected_i420(w, h));
  CHECK_EQ(s->pictures_decoded(), 1);
  CHECK_EQ(rig.mfx.problems, 0);
  rig.mfx.file = nullptr;
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// A suspended engine is not tried (the CPU's picture, nothing counted as failed); after resume the engine again; the instance stops
// under an open session: the CPU from then on.
void test_suspend_and_lifetime(const VideoChip& chip) {
  printf("suspend %s\n", chip.name);
  Rig rig(chip);
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(mjpeg()) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7JpegDecoder* s = static_cast<IntelGen7JpegDecoder*>(d.get());
  const std::vector<uint8_t> file = read_file("jpeg422.jpg");
  rig.mfx.file = &file;
  rig.mfx.expect = &kPictures[2];
  uint32_t w = 0, h = 0;
  const std::vector<uint8_t> reference = cpu_i420(rig.arena, file, &w, &h);
  std::vector<uint8_t> out;
  VideoFormat format;
  CHECK(rig.instance->suspend());
  CHECK(decode_one(*d, file, 1, &out, &format));
  CHECK(out == reference);
  CHECK_EQ(s->pictures_failed(), 0);
  CHECK_EQ(s->cpu_pictures(), 1);
  CHECK_EQ(rig.mfx.batches, 0);
  CHECK(rig.instance->resume());
  CHECK(decode_one(*d, file, 2, &out, &format));
  CHECK(out == rig.mfx.expected_i420(w, h));
  CHECK_EQ(s->pictures_decoded(), 1);
  CHECK_EQ(rig.mfx.problems, 0);
  rig.instance->stop();
  const int batches = rig.mfx.batches;
  CHECK(decode_one(*d, file, 3, &out, &format));
  CHECK(out == reference);
  CHECK_EQ(rig.mfx.batches, batches);
  CHECK_EQ(s->cpu_pictures(), 2);
  rig.mfx.file = nullptr;
  d = UniquePointer<IVideoDecoder>();
}

// Every allocation of a session's first picture failing in turn: the picture comes from the CPU (or is Invalid when the CPU's memory
// fails too); nothing is left behind; the engine decodes once memory is back.
void test_allocation_failures() {
  printf("allocation failures\n");
  Rig rig(kIvb);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const std::vector<uint8_t> file = read_file("jpeg420_restart.jpg");
  rig.mfx.file = &file;
  rig.mfx.expect = &kPictures[6];
  uint32_t w = 0, h = 0;
  const std::vector<uint8_t> reference = cpu_i420(rig.arena, file, &w, &h);
  const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
  const uint64_t tables_before = rig.gen7()->video_part()->engine()->space()->page_tables();
  bool reached_success = false;
  uint32_t cpu_pictures = 0, invalid = 0;
  for (uint32_t n = 0; n < 300 && !reached_success; ++n) {
    {
      UniquePointer<IVideoDecoder> d = video->create_decoder(mjpeg());
      if (!d) continue;
      IntelGen7JpegDecoder* s = static_cast<IntelGen7JpegDecoder*>(d.get());
      rig.arena.fail_after(n, true);
      VideoPacket p;
      p.data = view(file);
      const SubmitResult r = d->submit(p);
      rig.arena.clear_failures();
      VideoFrame f;
      if (r == SubmitResult::Accepted) {
        CHECK(d->receive(&f));
        const std::vector<uint8_t> got = tight(f);
        if (s->pictures_decoded() == 1) {
          reached_success = true;
          CHECK(got == rig.mfx.expected_i420(w, h));
        } else {
          ++cpu_pictures;
          CHECK(got == reference);
          CHECK(s->pictures_failed() == 1 && s->last_failure() == Gen7VideoFailure::OutOfMemory);
        }
      } else {
        ++invalid;
        CHECK(r == SubmitResult::Invalid && d->statistics().errors == 1);
      }
    }
    const uint64_t tables = rig.gen7()->video_part()->engine()->space()->page_tables() - tables_before;
    CHECK_EQ(rig.arena.live_device_allocations(), device_before + tables);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
  }
  CHECK(reached_success);
  CHECK(cpu_pictures > 0);
  CHECK_EQ(rig.mfx.problems, 0);
  (void)invalid;
  rig.mfx.file = nullptr;
  rig.instance->stop();
}

}  // namespace

int main() {
  DmaArena arena{64ull << 20};
  test_parse_pictures(arena);
  test_parse_refusals();
  test_parse_damage();
  test_layouts();
  for (const VideoChip& chip : {kIvb, kByt, kHsw, kHswA}) test_device(chip);
  for (const VideoChip& chip : {kIvb, kByt, kHsw, kHswA}) compare_pictures(chip, false);
  compare_pictures(kIvb, true);
  compare_pictures(kHsw, true);
  test_bgra();
  test_hang(kIvb);
  test_hang(kHsw);
  test_suspend_and_lifetime(kByt);
  test_allocation_failures();
  if (g_failed) {
    printf("%d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen7JpegTest: all checks passed\n");
  return 0;
}
