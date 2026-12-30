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

// Host test of NVJPG decoding (Tegra.VideoEngines.md 2.1, 2.5, the E7D0 table, section 6): the generated tables against values typed from the
// document; the JPEG parser on every file of tests/data/NvTegra/jpeg_*.jpg (make_jpeg_test_data.py in the unit folder) and on headers changed
// to each case it refuses or leaves to the CPU, every truncation of a file and every bit of its headers flipped; the canonical codes; the output
// surface; nvjpg_drv_pic_param_s read back at literal offsets; then whole pictures through host1x (tests/FakeNvTegraHost1x.hpp) decoded by the
// NVJPG stand-in of tests/FakeNvTegraJpeg.hpp on Tegra210 and Tegra234 and compared with the CPU decoder (4:2:0, 4:2:2, 4:4:4, grey, restart
// markers, optimised tables, Motion JPEG without DHT, a progressive file left to the CPU, BGRA output). Then every failure: engine power, no
// channel, too many sessions, memory running out at every allocation, a hung engine, an engine error status, the engine shut down under a decoder.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraJpegTest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpegTables.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> read_file(const std::string& name) {
  std::vector<uint8_t> data;
  const std::string path = "tests/data/NvTegra/" + name;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    printf("FAILED: cannot open %s\n", path.c_str());
    ++g_failed;
    return data;
  }
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) data.insert(data.end(), chunk, chunk + n);
  fclose(f);
  return data;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

uint32_t le32(const uint8_t* s) { return uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24; }
uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((1u << (hi - lo + 1)) - 1); }

// The offset of the first segment with `marker` (its 0xff byte), or 0.
size_t find_segment(const std::vector<uint8_t>& file, uint8_t marker) {
  size_t i = 2;
  while (i + 4 <= file.size() && file[i] == 0xff) {
    if (file[i + 1] == marker) return i;
    if (file[i + 1] == 0xda) return 0;
    i += 2 + (size_t(file[i + 2]) << 8 | file[i + 3]);
  }
  return 0;
}

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++gets;
    if (fail) return -5;
    ++users;
    return 0;
  }
  void put() override { --users; }
  int gets = 0, users = 0;
  bool fail = false;
};

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraJpeg model;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraJpegDevice device;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), model(board.host1x, board.arena) {
    started = host1x.start(board.config(false)) == NvTegraHost1x::StartError::None && device.start(config());
  }
  NvTegraNvdecLink::Config config() {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kNvJpg;
    c.client.classes[0] = host1x_class::kNvJpg;
    c.client.engine = &power;
    c.allocator = &board.arena;
    c.job_timeout_us = 50'000;
    return c;
  }
  UniquePointer<IVideoDecoder> decoder(PixelFormat output = PixelFormat::I420) {
    DecoderConfig dc;
    dc.codec = VideoCodec::Mjpeg;
    dc.output = output;
    return device.create_decoder(dc);
  }
};

void expect_clean_at(Rig& rig, int line) {
  bool bad = false;
  for (const std::string& v : rig.model.violations) {
    printf("FAILED line %d: NVJPG model: %s\n", line, v.c_str());
    bad = true;
  }
  for (const std::string& v : rig.board.host1x.violations()) {
    printf("FAILED line %d: host1x model: %s\n", line, v.c_str());
    bad = true;
  }
  if (bad) ++g_failed;
  rig.model.violations.clear();
  rig.board.host1x.clear_violations();
}
#define expect_clean(rig) expect_clean_at((rig), __LINE__)

// --- the tables

void test_tables() {
  namespace Mt = nvjpg_method;
  namespace P = nvjpg_layout::nvjpg_drv_pic_param_s;
  CHECK(Mt::kClass == 0xE7D0 && Mt::kSetApplicationId == 0x200 && Mt::kExecute == 0x300 && Mt::kSetControlParams == 0x700);
  CHECK(Mt::kSetPictureIndex == 0x704 && Mt::kSetInDrvPicSetup == 0x708 && Mt::kSetOutStatus == 0x70c && Mt::kSetBitstream == 0x710);
  CHECK(Mt::kSetCurPic == 0x714 && Mt::kSetCurPicChromaU == 0x718 && Mt::kSetCurPicChromaV == 0x71c);
  CHECK(nvjpg_field::kSetApplicationIdIdNvjpgDecoder == 1 && nvjpg_field::kSetApplicationIdIdNvjpgEncoder == 2);
  CHECK(nvjpg_field::kExecuteAwakenShift == 8 && nvjpg_field::kSetControlParamsGptimerOnShift == 0);
  CHECK(P::kSize == 2880 && P::luma_stride.offset == 0x008 && P::chroma_stride.offset == 0x00c && P::bitstream_offset.offset == 0x020);
  CHECK(P::bitstream_size.offset == 0x024 && P::dec_frame_size.offset == 0x040 && P::dec_frame_param.offset == 0x044 && P::dec_block_ctl.offset == 0x048);
  CHECK(P::dec_huff_mincode.offset == 0x060 && P::dec_huff_mincode.bytes == 6 * 16 * 4 && P::dec_huff_symbol.offset == 0x1e0);
  CHECK(P::dec_huff_symbol.bytes == 3 * 174 * 4 && P::dec_output_info.offset == 0xa20 && P::dec_yuv2rgb_param.offset == 0xa24);
  CHECK(P::dec_quant.offset == 0xa40 && P::dec_quant.bytes == 256 && P::dec_quant_kInner == 4);
  namespace Min = nvjpg_layout::DEC_HUFFMAN_MINCODE_s;
  CHECK(Min::val.offset == 1 && Min::val.shift == 7 && Min::val.width == 17 && Min::idx.shift == 7 && Min::idx.width == 8);
  namespace Param = nvjpg_layout::DEC_FRAME_PARAM_s;
  CHECK(Param::restart_interval.offset == 0 && Param::restart_interval.shift == 3 && Param::restart_interval.width == 16);
  CHECK(Param::chroma_subsample.offset == 3 && Param::chroma_subsample.shift == 4);
  CHECK(nvjpg_layout::nvjpg_dec_status::kSize == 32 && nvjpg_layout::nvjpg_dec_status::error_status.offset == 0x10);
  CHECK(kNvjpgErrorCount == 22);
  CHECK(!strcmp(nvjpg_error_name(0x30000002), "ERROR_JPGINVALID_INPUT") && !strcmp(nvjpg_error_name(0x100), "OS_INTERRUPT_EXECUTE_AWAKEN"));
  CHECK(nvjpg_error_name(0x12345) == nullptr);
  CHECK(nvjpg_control_params() == 1);
  CHECK(!strcmp(nvjpg_sampling_name(NvTegraJpegSampling::Yuv422V), "4:2:2 vertical"));
}

// --- the parser

struct Expect {
  const char* file;
  NvTegraJpegVerdict verdict;
  NvTegraJpegSampling sampling;
  uint32_t width, height, mcu_width, mcu_height, restart;
};

void test_parse_files() {
  const Expect cases[] = {
      {"jpeg_420.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv420, 100, 75, 7, 5, 0},
      {"jpeg_422.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv422H, 99, 64, 7, 8, 0},
      {"jpeg_444.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv444, 64, 40, 8, 5, 0},
      {"jpeg_grey.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Grey, 77, 50, 10, 7, 0},
      {"jpeg_restart.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv420, 120, 80, 8, 5, 5},
      {"jpeg_optimized.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv420, 48, 48, 3, 3, 0},
      {"jpeg_mjpeg.jpg", NvTegraJpegVerdict::Engine, NvTegraJpegSampling::Yuv420, 64, 48, 4, 3, 0},
      {"jpeg_progressive.jpg", NvTegraJpegVerdict::Cpu, NvTegraJpegSampling::Grey, 0, 0, 0, 0, 0},
  };
  for (const Expect& e : cases) {
    const std::vector<uint8_t> file = read_file(e.file);
    NvTegraJpegPicture p;
    const NvTegraJpegVerdict verdict = nvjpg_parse(view(file), &p);
    CHECK(verdict == e.verdict);
    if (verdict != e.verdict) printf("  %s\n", e.file);
    if (verdict != NvTegraJpegVerdict::Engine) continue;
    CHECK(p.sampling == e.sampling && p.width == e.width && p.height == e.height && p.mcu_width == e.mcu_width && p.mcu_height == e.mcu_height);
    CHECK(p.restart_interval == e.restart && p.component_count == (e.sampling == NvTegraJpegSampling::Grey ? 1u : 3u));
    // The entropy-coded data runs from behind the SOS header to the EOI marker.
    CHECK(p.scan_offset + p.scan_bytes + 2 == file.size() && file[p.scan_offset + p.scan_bytes] == 0xff && file[p.scan_offset + p.scan_bytes + 1] == 0xd9);
    const size_t sos = find_segment(file, 0xda);
    (void)sos;
    for (uint32_t c = 0; c < p.component_count; ++c) {
      NvTegraJpegCodes codes;
      CHECK(nvjpg_codes(p.dc[c], &codes) && nvjpg_codes(p.ac[c], &codes));
      CHECK(p.dc[c].symbol_count >= 1 && p.dc[c].symbol_count <= 12 && p.ac[c].symbol_count <= 162);
    }
  }
  // Motion JPEG: the K.3 tables (12 DC and 162 AC symbols, the luminance AC table starting 01 02 03 00 04 11).
  const std::vector<uint8_t> mjpeg = read_file("jpeg_mjpeg.jpg");
  NvTegraJpegPicture p;
  CHECK(nvjpg_parse(view(mjpeg), &p) == NvTegraJpegVerdict::Engine);
  CHECK(p.dc[0].symbol_count == 12 && p.ac[0].symbol_count == 162 && p.ac[1].symbol_count == 162 && p.ac[0].symbols[3] == 0x00 &&
        p.ac[0].symbols[5] == 0x11 && p.ac[1].symbols[0] == 0x00 && p.ac[0].counts[15] == 0x7d && p.ac[1].counts[15] == 0x77);
  CHECK(find_segment(mjpeg, 0xc4) == 0);
  // The quantisers as coded (zig-zag) in each slot.
  const std::vector<uint8_t> f420 = read_file("jpeg_420.jpg");
  CHECK(nvjpg_parse(view(f420), &p) == NvTegraJpegVerdict::Engine);
  const size_t dqt = find_segment(f420, 0xdb);
  CHECK(dqt != 0 && f420[dqt + 4] == 0x00 && p.quant[0][0] == f420[dqt + 5] && p.quant[0][63] == f420[dqt + 4 + 64]);
  CHECK(p.components[0].quant == 0 && p.components[1].quant == 1 && p.components[1].dc == 1 && p.components[1].ac == 1);
}

// A copy of `file` with `edit` applied, then parsed.
template <typename Edit>
NvTegraJpegVerdict parse_edited(const std::vector<uint8_t>& file, Edit edit) {
  std::vector<uint8_t> copy = file;
  edit(copy);
  NvTegraJpegPicture p;
  return nvjpg_parse(view(copy), &p);
}

void test_parse_refusals() {
  const std::vector<uint8_t> file = read_file("jpeg_420.jpg");
  const std::vector<uint8_t> grey = read_file("jpeg_grey.jpg");
  const size_t sof = find_segment(file, 0xc0), sos = find_segment(file, 0xda), dqt = find_segment(file, 0xdb), dht = find_segment(file, 0xc4);
  CHECK(sof != 0 && sos != 0 && dqt != 0 && dht != 0);
  if (!sof || !sos || !dqt || !dht) return;
  using V = NvTegraJpegVerdict;
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 1] = 0xc2; }) == V::Cpu);    // progressive
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 1] = 0xc9; }) == V::Cpu);    // arithmetic
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 1] = 0xc1; }) == V::Engine); // extended sequential Huffman
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 4] = 12; }) == V::Cpu);      // 12-bit
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 5] = 0; f[sof + 6] = 0; }) == V::Cpu);   // height by DNL
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 7] = 0; f[sof + 8] = 0; }) == V::Invalid);   // no width
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 7] = 0x40; f[sof + 8] = 0x01; }) == V::Cpu);   // 16385 wide
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 11] = 0x41; }) == V::Cpu);   // luma 4x1
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 11] = 0x12; }) == V::Engine);   // luma 1x2: 4:2:2 vertical (the data is then wrong, the header fine)
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 14] = 0x21; }) == V::Cpu);   // chroma 2x1
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 11] = 0x00; }) == V::Invalid);   // sampling 0
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 12] = 4; }) == V::Invalid);   // Tq 4
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 13] = f[sof + 10]; }) == V::Invalid);   // the same id twice
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sos + 4] = 2; }) == V::Invalid);   // length and count disagree
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sos + 5] = 0x77; }) == V::Invalid);   // a component the frame lacks
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sos + 6] = 0x40; }) == V::Invalid);   // DC table 4
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sos + 6] = 0x22; }) == V::Invalid);   // DC/AC table 2: never defined
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sos + 2 + 2 + 1 + 6] = 1; }) == V::Invalid);   // Ss 1 in a sequential scan
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[dqt + 4] = 0x04; }) == V::Invalid);   // Tq 4 in DQT
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[dqt + 4] = 0x20; }) == V::Invalid);   // precision 2
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[sof + 12] = 3; }) == V::Invalid);   // quantiser slot never defined
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[dht + 4] = 0x20; }) == V::Invalid);   // table class 2
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[dht + 5] = 3; }) == V::Invalid);   // three codes of length 1: over-subscribed
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[2] = 0x00; }) == V::Invalid);
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f[1] = 0xd9; }) == V::Invalid);
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f.insert(f.begin() + sos, {0xff, 0xcc, 0x00, 0x04, 0x00, 0x11}); }) == V::Cpu);   // DAC
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f.insert(f.begin() + sos, {0xff, 0xdd, 0x00, 0x05, 0x00, 0x10, 0x00}); }) == V::Invalid);   // DRI of 3 bytes
  // A 16-bit quantisation table in use.
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) {
          std::vector<uint8_t> segment = {0xff, 0xdb, 0x00, 2 + 1 + 128, 0x10};
          for (int i = 0; i < 64; ++i) segment.insert(segment.end(), {0x01, 0x02});
          f.insert(f.begin() + sos, segment.begin(), segment.end());
        }) == V::Cpu);
  // A second scan, tables between scans, or a DNL after the first.
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) {
          std::vector<uint8_t> scan(file.begin() + sos, file.end());
          f.insert(f.end() - 2, scan.begin(), scan.end() - 2);
        }) == V::Cpu);
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f.insert(f.end() - 2, {0xff, 0xdc, 0x00, 0x04, 0x00, 0x4b}); }) == V::Cpu);
  // A grey picture's DC table with more than 12 symbols, and a DC symbol above 11.
  {
    const size_t g_dht = find_segment(grey, 0xc4);
    CHECK(g_dht != 0 && (grey[g_dht + 4] >> 4) == 0);
    if (g_dht) {
      // A DC symbol of 12 (the first symbol of the first DC table).
      CHECK(parse_edited(grey, [&](std::vector<uint8_t>& f) { f[g_dht + 5 + 16] = 12; }) == V::Cpu);
    }
  }
  // An AC table of 163 symbols: a DHT of its own for table 0 with 163 one-byte symbols spread over lengths 8-16.
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) {
          std::vector<uint8_t> segment = {0xff, 0xc4, 0x00, uint8_t(2 + 1 + 16 + 163), 0x10, 0, 0, 0, 0, 0, 0, 0, 100, 63, 0, 0, 0, 0, 0, 0, 0};
          for (int i = 0; i < 163; ++i) segment.push_back(uint8_t(i));
          f.insert(f.begin() + sos, segment.begin(), segment.end());
        }) == V::Cpu);
  // Fill bytes before a marker and a missing EOI are accepted.
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f.insert(f.begin() + sof, {0xff, 0xff}); }) == V::Engine);
  CHECK(parse_edited(file, [&](std::vector<uint8_t>& f) { f.resize(f.size() - 2); }) == V::Engine);
}

void test_parse_truncation_and_flips() {
  for (const char* name : {"jpeg_420.jpg", "jpeg_restart.jpg", "jpeg_grey.jpg", "jpeg_progressive.jpg"}) {
    const std::vector<uint8_t> file = read_file(name);
    NvTegraJpegPicture whole;
    const NvTegraJpegVerdict verdict = nvjpg_parse(view(file), &whole);
    // Every prefix: no prefix ending before the scan is taken; one ending in the scan is (its data then ends early).
    for (size_t n = 0; n < file.size(); ++n) {
      std::vector<uint8_t> cut(file.begin(), file.begin() + n);
      NvTegraJpegPicture p;
      const NvTegraJpegVerdict v = nvjpg_parse(view(cut), &p);
      if (verdict == NvTegraJpegVerdict::Engine && n < whole.scan_offset) CHECK(v != NvTegraJpegVerdict::Engine);
      if (v == NvTegraJpegVerdict::Engine) CHECK(p.scan_offset + p.scan_bytes <= n);
    }
    // Every bit of the headers flipped: whatever the verdict, the parse stays inside the file and an accepted picture is consistent.
    const size_t header = verdict == NvTegraJpegVerdict::Engine ? whole.scan_offset : file.size();
    for (size_t i = 0; i < header; ++i) {
      for (int b = 0; b < 8; ++b) {
        std::vector<uint8_t> flipped = file;
        flipped[i] ^= uint8_t(1u << b);
        NvTegraJpegPicture p;
        if (nvjpg_parse(view(flipped), &p) != NvTegraJpegVerdict::Engine) continue;
        NvTegraJpegCodes codes;
        CHECK(p.scan_offset + p.scan_bytes <= flipped.size() && p.width >= 1 && p.height >= 1 && p.width <= kNvjpgMaxDimension);
        for (uint32_t c = 0; c < p.component_count; ++c) CHECK(nvjpg_codes(p.dc[c], &codes) && nvjpg_codes(p.ac[c], &codes));
        CHECK(nvjpg_surface(p).has_value());
      }
    }
  }
}

void test_codes_and_surface() {
  // T.81 K.3 luminance DC: one code of length 2, five of length 3, one each of 4 to 9.
  NvTegraJpegHuffman dc;
  const uint8_t counts[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
  for (int i = 0; i < 16; ++i) dc.counts[i] = counts[i];
  dc.symbol_count = 12;
  NvTegraJpegCodes codes;
  CHECK(nvjpg_codes(dc, &codes));
  CHECK(codes.mincode[0] == 0 && codes.valptr[0] == 0 && codes.mincode[1] == 0 && codes.valptr[1] == 0);
  CHECK(codes.mincode[2] == 2 && codes.valptr[2] == 1 && codes.mincode[3] == 14 && codes.valptr[3] == 6);
  CHECK(codes.mincode[4] == 30 && codes.mincode[8] == 510 && codes.valptr[8] == 11 && codes.mincode[9] == 1022 && codes.valptr[9] == 12);
  NvTegraJpegHuffman bad = dc;
  bad.counts[0] = 3;   // three codes of one bit
  CHECK(!nvjpg_codes(bad, &codes));
  bad = dc;
  bad.symbol_count = 11;   // the counts and the symbols disagree
  CHECK(!nvjpg_codes(bad, &codes));
  // A complete code of 16 bits.
  NvTegraJpegHuffman full;
  full.counts[0] = 1;
  full.counts[15] = 1;
  full.symbol_count = 2;
  CHECK(nvjpg_codes(full, &codes) && codes.mincode[15] == 0x8000);

  NvTegraJpegPicture p;
  CHECK(nvjpg_parse(view(read_file("jpeg_420.jpg")), &p) == NvTegraJpegVerdict::Engine);
  Optional<NvTegraJpegSurface> s = nvjpg_surface(p);
  CHECK(s && s->luma_pitch == 256 && s->luma_rows == 80 && s->chroma_pitch == 256 && s->chroma_rows == 40);
  CHECK(s && s->chroma_u_offset == 256 * 80 && s->chroma_v_offset == 256 * 80 + 256 * 40 && s->bytes == 256 * 80 + 2 * 256 * 40);
  CHECK(nvjpg_parse(view(read_file("jpeg_grey.jpg")), &p) == NvTegraJpegVerdict::Engine);
  s = nvjpg_surface(p);
  CHECK(s && s->luma_pitch == 256 && s->luma_rows == 56 && s->chroma_pitch == 0 && s->bytes == 256 * 56);
  p.mcu_width = 0;
  CHECK(!nvjpg_surface(p));
  p.mcu_width = 1;
  p.max_h = 3;
  CHECK(!nvjpg_surface(p));
  // A picture as wide as the engine is given: the pitch rounds to 256 bytes.
  p.max_h = 2;
  p.mcu_width = kNvjpgMaxDimension / 16;
  s = nvjpg_surface(p);
  CHECK(s && s->luma_pitch == kNvjpgMaxDimension);
}

void test_setup() {
  const std::vector<uint8_t> file = read_file("jpeg_restart.jpg");
  NvTegraJpegPicture p;
  CHECK(nvjpg_parse(view(file), &p) == NvTegraJpegVerdict::Engine);
  const Optional<NvTegraJpegSurface> surface = nvjpg_surface(p);
  CHECK(surface.has_value());
  if (!surface) return;
  std::vector<uint8_t> setup(4096, 0xee);
  CHECK(nvjpg_picture_setup(p, *surface, 1234, ByteView(setup.data(), setup.size())));
  const uint8_t* s = setup.data();
  // PDMA: chroma mode 1, 16 x 10 blocks of 8x8; pitch linear; strides 256.
  CHECK(bits(le32(s), 2, 0) == 0 && bits(le32(s), 5, 3) == 1 && bits(le32(s), 17, 6) == 16 && bits(le32(s), 29, 18) == 10 && bits(le32(s), 31, 30) == 0);
  CHECK(le32(s + 4) == 0 && le32(s + 8) == 256 && le32(s + 0xc) == 256);
  CHECK(bits(le32(s + 0x10), 3, 0) == 15 && bits(le32(s + 0x10), 7, 4) == 7 && bits(le32(s + 0x10), 10, 8) == 4 && bits(le32(s + 0x10), 13, 11) == 2);
  CHECK(le32(s + 0x14) == 0 && le32(s + 0x1c) == 0);   // (alignment words zeroed)
  CHECK(le32(s + 0x20) == 1234 && le32(s + 0x24) == p.scan_bytes);
  CHECK(bits(le32(s + 0x40), 11, 0) == 8 && bits(le32(s + 0x40), 27, 16) == 5);
  const uint32_t param = le32(s + 0x44);
  CHECK(bits(param, 2, 0) == 1 && bits(param, 18, 3) == 5 && bits(param, 21, 19) == 1 && bits(param, 31, 22) == 0);
  // Block control: component c in table slot c, its quantiser slot, its blocks.
  CHECK(le32(s + 0x48) == (0u | 0u << 2 | 0u << 4 | 2u << 8 | 2u << 12));
  CHECK(le32(s + 0x4c) == (1u | 1u << 2 | 1u << 4 | 1u << 8 | 1u << 12));
  CHECK(le32(s + 0x50) == (2u | 2u << 2 | 1u << 4 | 1u << 8 | 1u << 12) && le32(s + 0x54) == 0);
  // MINCODE/VALPTR of each slot's DC and AC table, each entry naming its position.
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t ac = 0; ac < 2; ++ac) {
      NvTegraJpegCodes codes;
      CHECK(nvjpg_codes(ac ? p.ac[c] : p.dc[c], &codes));
      for (uint32_t l = 0; l < 16; ++l) {
        const uint32_t w = le32(s + 0x60 + 4 * ((2 * c + ac) * 16 + l));
        CHECK(bits(w, 0, 0) == ac && bits(w, 2, 1) == c && bits(w, 6, 3) == l && bits(w, 14, 7) == codes.valptr[l] && (w >> 15) == codes.mincode[l]);
      }
      const NvTegraJpegHuffman& t = ac ? p.ac[c] : p.dc[c];
      for (uint32_t i = 0; i < t.symbol_count; ++i) {
        const uint32_t w = le32(s + 0x1e0 + 4 * (c * 174 + (ac ? 12 : 0) + i));
        CHECK(bits(w, 0, 0) == ac && bits(w, 2, 1) == c && bits(w, 10, 3) == i && bits(w, 18, 11) == t.symbols[i] && (w >> 19) == 0);
      }
    }
  }
  const uint32_t out = le32(s + 0xa20);
  CHECK(out == (1u | 1u << 2 | 0u << 4 | 8u << 8 | 8u << 12 | 8u << 16 | 8u << 20 | 0xffu << 24));
  CHECK(le32(s + 0xa24) == 0 && le32(s + 0xa38) == 0);
  for (uint32_t t = 0; t < 4; ++t) {
    for (uint32_t i = 0; i < 64; ++i) CHECK(s[0xa40 + 4 * i + t] == p.quant[t][i]);
  }
  CHECK(setup[2880] == 0xee);   // nothing written behind the structure
  // Refusals: a short buffer, an over-subscribed table, a restart interval beyond 16 bits... (the field takes 16 bits: Ri is 16 bits itself).
  CHECK(!nvjpg_picture_setup(p, *surface, 0, ByteView(setup.data(), 2879)));
  NvTegraJpegPicture broken = p;
  broken.ac[1].counts[0] = 3;
  CHECK(!nvjpg_picture_setup(broken, *surface, 0, ByteView(setup.data(), setup.size())));
  broken = p;
  broken.component_count = 0;
  CHECK(!nvjpg_picture_setup(broken, *surface, 0, ByteView(setup.data(), setup.size())));
  // Grey: one component, no chroma.
  NvTegraJpegPicture g;
  CHECK(nvjpg_parse(view(read_file("jpeg_grey.jpg")), &g) == NvTegraJpegVerdict::Engine);
  const Optional<NvTegraJpegSurface> gs = nvjpg_surface(g);
  CHECK(gs && nvjpg_picture_setup(g, *gs, 0, ByteView(setup.data(), setup.size())));
  CHECK(bits(le32(s + 0x44), 2, 0) == 0 && le32(s + 0xc) == 0 && le32(s + 0x4c) == 0 && bits(le32(s + 0x10), 7, 4) == 0 &&
        bits(le32(s + 0x10), 13, 11) == 0 && bits(le32(s + 0x10), 10, 8) == 1);
  CHECK(le32(s + 0x48) == (0u | 0u << 2 | 0u << 4 | 1u << 8 | 1u << 12));
  CHECK(le32(s + 0x60 + 4 * 32) == 0 && le32(s + 0x1e0 + 4 * 174) == 0);   // slot 1 empty
}

// --- whole pictures

// The PSNR of two planes (100 when equal).
double psnr(const VideoFrame& a, const VideoFrameBuffer& b, uint32_t plane) {
  const VideoFormat& f = b.format();
  const uint32_t w = f.plane_width(plane), h = f.plane_height(plane);
  double se = 0;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const double d = double(a.plane[plane][uint64_t{y} * a.stride[plane] + x]) - double(b.plane(plane)[uint64_t{y} * f.plane_stride(plane) + x]);
      se += d * d;
    }
  }
  if (se == 0) return 100;
  return 10 * log10(255.0 * 255.0 / (se / (double(w) * h)));
}

// Decodes `name` through the engine and compares the picture with the CPU decoder's.
void decode_and_compare(Rig& rig, IVideoDecoder& decoder, const char* name, int line, double min_psnr = 34) {
  const std::vector<uint8_t> file = read_file(name);
  VideoPacket packet;
  packet.data = view(file);
  packet.pts_us = 4242;
  const SubmitResult r = decoder.submit(packet);
  if (r != SubmitResult::Accepted) {
    printf("FAILED line %d: %s not accepted\n", line, name);
    ++g_failed;
    return;
  }
  VideoFrame frame;
  if (!decoder.receive(&frame)) {
    printf("FAILED line %d: %s gave no frame\n", line, name);
    ++g_failed;
    return;
  }
  JpegDecoder cpu(rig.board.arena);
  VideoFrameBuffer reference(rig.board.arena);
  if (!cpu.decode(packet.data) || !reference.allocate({cpu.width(), cpu.height(), PixelFormat::I420}) || !cpu.output(reference)) {
    printf("FAILED line %d: %s: the CPU decoder\n", line, name);
    ++g_failed;
    return;
  }
  CHECK(frame.format == reference.format() && frame.pts_us == 4242 && !frame.limited_range);
  if (frame.format != reference.format()) return;
  // The CPU decoder brings subsampled chroma up with a triangle filter before it averages 2 x 2 samples, which comes to a [1 6 1] / 8 filter
  // (edges repeated) along each subsampled direction; the engine path averages the coded samples. The same filter is put on the engine's chroma
  // before the two are compared.
  NvTegraJpegPicture parsed;
  const bool engine_file = nvjpg_parse(packet.data, &parsed) == NvTegraJpegVerdict::Engine && parsed.component_count == 3;
  VideoFrameBuffer filtered(rig.board.arena);
  VideoFrame compared = frame;
  if (engine_file && (parsed.max_h == 2 || parsed.max_v == 2) && filtered.allocate(frame.format)) {
    const uint32_t cw = frame.format.chroma_width(), ch = frame.format.chroma_height();
    for (uint32_t plane = 0; plane < 3; ++plane) {
      const uint32_t w = frame.format.plane_width(plane), h = frame.format.plane_height(plane);
      for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
          auto at = [&](int32_t px, int32_t py) {
            px = px < 0 ? 0 : px >= int32_t(cw) ? int32_t(cw) - 1 : px;
            py = py < 0 ? 0 : py >= int32_t(ch) ? int32_t(ch) - 1 : py;
            return int32_t(frame.plane[plane][uint64_t(py) * frame.stride[plane] + uint32_t(px)]);
          };
          int32_t value = frame.plane[plane][uint64_t{y} * frame.stride[plane] + x];
          if (plane != 0) {
            const int32_t X = int32_t(x), Y = int32_t(y);
            const bool fx = parsed.max_h == 2, fy = parsed.max_v == 2;
            int32_t sum = 0, weight = 0;
            for (int32_t dy = -1; dy <= 1; ++dy) {
              for (int32_t dx = -1; dx <= 1; ++dx) {
                const int32_t wx = fx ? (dx == 0 ? 6 : 1) : (dx == 0 ? 1 : 0), wy = fy ? (dy == 0 ? 6 : 1) : (dy == 0 ? 1 : 0);
                sum += wx * wy * at(X + dx, Y + dy);
                weight += wx * wy;
              }
            }
            value = (sum + weight / 2) / weight;
          }
          filtered.plane(plane)[uint64_t{y} * filtered.format().plane_stride(plane) + x] = uint8_t(value);
        }
      }
    }
    compared = filtered.frame(frame.pts_us);
  }
  for (uint32_t plane = 0; plane < 3; ++plane) {
    const double q = psnr(compared, reference, plane);
    if (q < min_psnr) {
      printf("FAILED line %d: %s plane %u: PSNR %.1f dB against the CPU decoder\n", line, name, plane, q);
      ++g_failed;
    }
  }
}

void test_decode(NvTegraSoc soc) {
  Rig rig(soc);
  CHECK(rig.started && rig.device.running() && rig.device.can_decode(VideoCodec::Mjpeg) && !rig.device.can_decode(VideoCodec::H264));
  CHECK(rig.device.info().hardware_engine && rig.device.info().accelerated && rig.device.info().max_width == 16384 && !rig.device.can_encode(VideoCodec::Mjpeg));
  CHECK(!strcmp(rig.device.name(), "nv-tegra-nvjpg"));
  CHECK(std::string(rig.device.engine_summary()).rfind("NVJPG on tegra", 0) == 0);
  UniquePointer<IVideoDecoder> decoder = rig.decoder();
  CHECK(decoder.get() != nullptr && rig.power.users == 1 && rig.device.sessions() == 1);
  if (!decoder) return;
  NvTegraJpegDecoder& d = static_cast<NvTegraJpegDecoder&>(*decoder);
  const char* engine_files[] = {"jpeg_420.jpg", "jpeg_422.jpg", "jpeg_444.jpg", "jpeg_grey.jpg", "jpeg_restart.jpg", "jpeg_optimized.jpg", "jpeg_mjpeg.jpg"};
  uint32_t n = 0;
  for (const char* name : engine_files) {
    decode_and_compare(rig, *decoder, name, __LINE__);
    ++n;
    CHECK(d.engine_statistics().pictures == n && rig.model.decoded_clean == n && d.last_status().clean());
    if (d.engine_statistics().pictures != n) printf("  after %s\n", name);
  }
  CHECK(rig.model.executes == n && d.session().jobs() == n);
  // The methods of the last (4:2:0) job.
  const std::map<uint32_t, uint32_t>& m = rig.model.last_methods;
  CHECK(m.count(0x200) && m.at(0x200) == 1 && m.count(0x700) && m.count(0x708) && m.count(0x70c) && m.count(0x710) && m.count(0x714));
  CHECK(m.count(0x718) && m.count(0x71c) && m.count(0x704) && m.at(0x704) == n - 1 && m.at(0x300) == 1u << 8);
  // A progressive file: the CPU, no job.
  decode_and_compare(rig, *decoder, "jpeg_progressive.jpg", __LINE__, 99);
  CHECK(d.engine_statistics().cpu_pictures == 1 && rig.model.executes == n);
  // A packet that is no JPEG.
  const uint8_t junk[] = {1, 2, 3, 4, 5};
  VideoPacket bad;
  bad.data = ConstByteView(junk, sizeof junk);
  CHECK(decoder->submit(bad) == SubmitResult::Invalid && decoder->statistics().errors == 1);
  // Full until received.
  const std::vector<uint8_t> f420 = read_file("jpeg_420.jpg");
  VideoPacket good;
  good.data = view(f420);
  CHECK(decoder->submit(good) == SubmitResult::Accepted && decoder->submit(good) == SubmitResult::Full);
  CHECK(decoder->output_format().width == 100 && decoder->output_format().height == 75);
  decoder->reset();
  VideoFrame frame;
  CHECK(!decoder->receive(&frame));
  const VideoCodecStatistics st = decoder->statistics();
  CHECK(st.packets == n + 2 && st.frames == n + 1 && decoder->codec() == VideoCodec::Mjpeg);
  expect_clean(rig);
  // BGRA output: the same picture converted.
  UniquePointer<IVideoDecoder> bgra = rig.decoder(PixelFormat::Bgra8888);
  CHECK(bgra.get() != nullptr && rig.device.sessions() == 2);
  if (bgra) {
    CHECK(bgra->submit(good) == SubmitResult::Accepted && bgra->receive(&frame));
    CHECK(frame.format.pixel_format == PixelFormat::Bgra8888 && frame.format.width == 100 && frame.plane[0] != nullptr);
  }
  decoder.reset();
  bgra.reset();
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
  expect_clean(rig);
}

void test_device_refusals() {
  Rig rig(NvTegraSoc::Tegra210);
  NvTegraJpegDevice other;
  NvTegraNvdecLink::Config c = rig.config();
  c.client.host1x_class = host1x_class::kVic;
  CHECK(!other.start(c) && !other.running());
  c = rig.config();
  c.host1x = nullptr;
  CHECK(!other.start(c));
  c = rig.config();
  c.allocator = nullptr;
  CHECK(!other.start(c));
  c = rig.config();
  c.client.shared_domain = true;
  CHECK(!other.start(c));
  c = rig.config();
  c.client.host1x_class = host1x_class::kNvJpg1;
  CHECK(other.start(c) && std::string(other.engine_summary()).rfind("NVJPG1 on ", 0) == 0);
  DecoderConfig dc;
  dc.codec = VideoCodec::H264;
  CHECK(!rig.device.create_decoder(dc) && !strcmp(rig.device.last_error(), "codec not offered"));
  EncoderConfig ec;
  CHECK(!rig.device.create_encoder(ec) && !strcmp(rig.device.last_error(), "encoding not offered"));
  NvTegraJpegDevice stopped;
  dc.codec = VideoCodec::Mjpeg;
  CHECK(!stopped.create_decoder(dc) && !strcmp(stopped.last_error(), "not running"));
  // A decoder for another codec refuses to prepare.
  dc.codec = VideoCodec::Mpeg2;
  NvTegraJpegDecoder wrong(rig.board.arena, SharedPointer<NvTegraNvdecLink>(), dc);
  CHECK(!wrong.prepare());
  VideoPacket p;
  CHECK(wrong.submit(p) == SubmitResult::Invalid);
}

void test_power_channels_sessions() {
  Rig rig(NvTegraSoc::Tegra234);
  rig.power.fail = true;
  CHECK(!rig.decoder() && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0 && rig.device.sessions() == 0);
  rig.power.fail = false;
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* ch = rig.host1x.acquire_channel()) taken.push_back(ch);
  CHECK(!rig.decoder() && !strcmp(rig.device.last_error(), "no channel") && rig.power.users == 0);
  for (NvTegraChannel* ch : taken) rig.host1x.release_channel(ch);
  std::vector<UniquePointer<IVideoDecoder>> decoders;
  for (int i = 0; i < 8; ++i) {
    decoders.push_back(rig.decoder());
    CHECK(decoders.back().get() != nullptr);
  }
  CHECK(!rig.decoder() && !strcmp(rig.device.last_error(), "too many sessions"));
  decoders.pop_back();
  CHECK(rig.decoder().get() != nullptr);
}

void test_out_of_memory() {
  Rig rig(NvTegraSoc::Tegra210);
  const std::vector<uint8_t> file = read_file("jpeg_420.jpg");
  VideoPacket packet;
  packet.data = view(file);
  const uint64_t before = rig.board.arena.live_device_allocations();
  // Opening at every allocation failing.
  for (uint32_t n = 0; n < 20; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoDecoder> d = rig.decoder();
    rig.board.arena.clear_failures();
    if (!d) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == before);
    if (d) break;
  }
  UniquePointer<IVideoDecoder> decoder = rig.decoder();
  CHECK(decoder.get() != nullptr);
  if (!decoder) return;
  NvTegraJpegDecoder& d = static_cast<NvTegraJpegDecoder&>(*decoder);
  // A picture with device memory running out at every allocation: the CPU decodes it; nothing leaks.
  for (uint32_t n = 0; n < 6; ++n) {
    rig.board.arena.fail_after(n, true);
    const SubmitResult r = decoder->submit(packet);
    rig.board.arena.clear_failures();
    VideoFrame frame;
    CHECK(r == SubmitResult::Accepted && decoder->receive(&frame) && frame.format.width == 100);
  }
  CHECK(d.engine_statistics().failed >= 1);
  // Every allocation failing: the packet is refused, the decoder goes on afterwards.
  for (uint32_t n = 0; n < 8; ++n) {
    rig.board.arena.fail_after(n);
    const SubmitResult r = decoder->submit(packet);
    rig.board.arena.clear_failures();
    VideoFrame frame;
    if (r == SubmitResult::Accepted) CHECK(decoder->receive(&frame));
    else CHECK(r == SubmitResult::Invalid);
  }
  const uint64_t pictures = d.engine_statistics().pictures;
  decode_and_compare(rig, *decoder, "jpeg_420.jpg", __LINE__);
  CHECK(d.engine_statistics().pictures == pictures + 1);
  decoder.reset();
  CHECK(rig.board.arena.live_device_allocations() == before && rig.power.users == 0);
  rig.model.violations.clear();
}

void test_hang_error_shutdown() {
  {
    // A hung engine: the job times out, the CPU decodes the picture, the next one goes to the engine again.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    if (!decoder) {
      CHECK(false);
      return;
    }
    NvTegraJpegDecoder& d = static_cast<NvTegraJpegDecoder&>(*decoder);
    rig.board.host1x.hang(FakeNvTegraJpeg::kClass);
    decode_and_compare(rig, *decoder, "jpeg_444.jpg", __LINE__, 99);
    rig.board.host1x.hang(FakeNvTegraJpeg::kClass, false);
    CHECK(d.engine_statistics().failed == 1 && d.engine_statistics().pictures == 0);
    rig.model.violations.clear();
    rig.board.host1x.clear_violations();
    decode_and_compare(rig, *decoder, "jpeg_444.jpg", __LINE__);
    CHECK(d.engine_statistics().pictures == 1);
    expect_clean(rig);
  }
  {
    // An engine error: counted, the CPU's picture given out.
    Rig rig(NvTegraSoc::Tegra234);
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    if (!decoder) {
      CHECK(false);
      return;
    }
    NvTegraJpegDecoder& d = static_cast<NvTegraJpegDecoder&>(*decoder);
    rig.model.error_status = 0x30000003;   // ERROR_JPGHWERR_INTERRUPT
    decode_and_compare(rig, *decoder, "jpeg_grey.jpg", __LINE__, 99);
    CHECK(d.engine_statistics().damaged == 1 && d.last_status().error_status == 0x30000003 && decoder->statistics().errors == 1);
    rig.model.error_status = 0;
    // Damaged data the engine conceals: the scan cut short (the CPU decodes what it can too); a picture comes out either way.
    std::vector<uint8_t> file = read_file("jpeg_420.jpg");
    NvTegraJpegPicture p;
    CHECK(nvjpg_parse(view(file), &p) == NvTegraJpegVerdict::Engine);
    file.resize(p.scan_offset + p.scan_bytes / 2);
    VideoPacket packet;
    packet.data = view(file);
    VideoFrame frame;
    CHECK(decoder->submit(packet) == SubmitResult::Accepted && decoder->receive(&frame) && frame.format.width == 100);
    CHECK(d.engine_statistics().damaged == 2 && d.last_status().error_status == FakeNvTegraJpeg::kInvalidInput);
    expect_clean(rig);
  }
  {
    // The engine shut down under a decoder: it refuses, its hardware is back.
    Rig rig(NvTegraSoc::Tegra210);
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    if (!decoder) {
      CHECK(false);
      return;
    }
    decode_and_compare(rig, *decoder, "jpeg_420.jpg", __LINE__);
    rig.device.shutdown();
    CHECK(!rig.device.running() && rig.power.users == 0 && !rig.device.create_decoder(DecoderConfig()));
    const std::vector<uint8_t> file = read_file("jpeg_420.jpg");
    VideoPacket packet;
    packet.data = view(file);
    CHECK(decoder->submit(packet) == SubmitResult::Invalid);
    decoder.reset();
    CHECK(rig.device.start(rig.config()) && rig.decoder().get() != nullptr);
    expect_clean(rig);
  }
}

}  // namespace

int main() {
  test_tables();
  test_parse_files();
  test_parse_refusals();
  test_parse_truncation_and_flips();
  test_codes_and_surface();
  test_setup();
  test_decode(NvTegraSoc::Tegra210);
  test_decode(NvTegraSoc::Tegra234);
  test_device_refusals();
  test_power_channels_sessions();
  test_out_of_memory();
  test_hang_error_shutdown();
  if (g_failed) {
    printf("NvTegraJpegTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraJpegTest: all passed\n");
  return 0;
}
