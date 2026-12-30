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

// The Gen8 H.264 encode session (IntelGen8AvcEncoder) and the CPU decisions it makes in place of the VME kernels
// (IntelGen8AvcEncodeDecide; docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.4, 13.5).
//
//  - The decisions on pictures made here: the neighbours of every macroblock position, the Intra16x16 and chroma modes of vertical,
//    horizontal, flat and planar pictures (each the only mode with a residual of 0, so the choice is forced), the vectors of a picture
//    shifted against its reference by known amounts, intra chosen against an unrelated reference, the lambda, the PAK records of
//    intra and inter decisions (macroblock type, modes, availability, vectors in the VME layout expanded for the PAK), and every
//    refusal (planes truncated by one byte, sizes that differ, too little room, QP 52, positions past 255).
//  - The session on the GPU model with a media model in place of the PAK: every command of each picture checked (13.4's order; pipe
//    mode encode; the source surface holding the converted picture; buffers mapped; the reconstruction and reference surfaces; the
//    IMG state's encode fields and frame_num; flat QM and FQM; the reference list; the slice state; the headers inserted; every
//    macroblock's record, position, QP and vectors read from the motion vector object). The model writes a stream the way the PAK
//    does (the inserted headers, emulation prevention behind the slice header's start code and NAL header, one marker byte per
//    macroblock, the trailing bits and the tail), stores its byte count in MFC_BITSTREAM_BYTECOUNT_FRAME and copies the source into
//    the reconstruction. The test then reads every packet with H264StreamParser (the parameter sets, every slice header field, the
//    markers at the slice data's first bit), checks keyframes, IDR spacing, frame_num and idr_pic_id, and that the P pictures' vectors
//    are the shifts the pictures were made with. Also: the re-PAK of a picture too big for the coded buffer (a higher QP, the non-
//    first-pass bit, the packet from the second pass), a picture too big even at QP 51, a hang, memory running out at every
//    allocation (nothing leaked), suspend and resume (a failed picture makes the next one an IDR picture), shutdown with a live
//    session, GT3's second engine, BGRA and NV12 input at an odd size, the device's refusals.
//
// This does not show that the real PAK takes these records: the model checks the commands the document gives.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncodeDecide.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::FakeIntelGen8Gpu;

static int g_failed = 0;
static allocators::IAllocator* g_allocator = nullptr;   // the current board's arena (the parser's slice lists)
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// ---------------------------------------------------------------- pictures

// A textured picture that has no repeats (a hash of the position, smoothed over 2x2), defined for every position.
uint8_t texture(int x, int y) {
  const auto h = [](int a, int b) {
    uint32_t v = uint32_t(a) * 0x9e3779b1u ^ uint32_t(b) * 0x85ebca77u;
    v ^= v >> 15;
    v *= 0x2c1b3c6du;
    v ^= v >> 12;
    return int(v & 0xff);
  };
  return uint8_t((h(x, y) + h(x + 1, y) + h(x, y + 1) + h(x + 1, y + 1)) / 4);
}

struct Planes {
  std::vector<uint8_t> y, u, v;
  uint32_t wmb = 0, hmb = 0;
  Planes(uint32_t w, uint32_t h) : y(w * h * 256, 0), u(w * h * 64, 128), v(w * h * 64, 128), wmb(w), hmb(h) {}
  Gen8AvcEncPlanes view() const {
    Gen8AvcEncPlanes p;
    p.y = ConstByteView(y.data(), y.size());
    p.u = ConstByteView(u.data(), u.size());
    p.v = ConstByteView(v.data(), v.size());
    p.width_mbs = wmb;
    p.height_mbs = hmb;
    p.y_pitch = wmb * 16;
    p.c_pitch = wmb * 8;
    return p;
  }
  uint8_t& Y(uint32_t x, uint32_t yy) { return y[yy * wmb * 16 + x]; }
  uint8_t& U(uint32_t x, uint32_t yy) { return u[yy * wmb * 8 + x]; }
  uint8_t& V(uint32_t x, uint32_t yy) { return v[yy * wmb * 8 + x]; }
};

// ---------------------------------------------------------------- decision tests

void test_neighbours_and_lambda() {
  CHECK(gen8_avc_neighbours(0, 0, 4) == 0);
  CHECK(gen8_avc_neighbours(1, 0, 4) == kGen8AvcNeighbourLeft);
  CHECK(gen8_avc_neighbours(0, 1, 4) == (kGen8AvcNeighbourTop | kGen8AvcNeighbourTopRight));
  CHECK(gen8_avc_neighbours(2, 3, 4) == (kGen8AvcNeighbourLeft | kGen8AvcNeighbourTop | kGen8AvcNeighbourTopRight | kGen8AvcNeighbourTopLeft));
  CHECK(gen8_avc_neighbours(3, 3, 4) == (kGen8AvcNeighbourLeft | kGen8AvcNeighbourTop | kGen8AvcNeighbourTopLeft));
  CHECK(gen8_avc_neighbours(0, 2, 1) == kGen8AvcNeighbourTop);
  // sqrt(0.85 x 2^((qp - 12) / 3)), at least 1: 1 up to QP 12 (and 13 to 18 below 2), 83 at 51, never decreasing.
  CHECK(gen8_avc_lambda(0) == 1 && gen8_avc_lambda(12) == 1 && gen8_avc_lambda(24) == 4 && gen8_avc_lambda(30) == 7 && gen8_avc_lambda(51) == 83);
  for (uint32_t qp = 1; qp <= 51; ++qp) CHECK(gen8_avc_lambda(qp) >= gen8_avc_lambda(qp - 1));
  CHECK(gen8_avc_lambda(60) == gen8_avc_lambda(51));
  // quality to QP, and the level.
  CHECK(gen8_avc_encode_qp(75) == 24 && gen8_avc_encode_qp(1) == 51 && gen8_avc_encode_qp(100) == 15 && gen8_avc_encode_qp(0) == 51 &&
        gen8_avc_encode_qp(1000) == 15);
  for (uint32_t q = 2; q <= 100; ++q) CHECK(gen8_avc_encode_qp(q) <= gen8_avc_encode_qp(q - 1));
  CHECK(gen8_avc_encode_level(120, 68) == 40 && gen8_avc_encode_level(256, 1) == 40 && gen8_avc_encode_level(128, 68) == 42 &&
        gen8_avc_encode_level(160, 120) == 50 && gen8_avc_encode_level(256, 135) == 51 && gen8_avc_encode_level(256, 256) == 60);
}

// The intra decision of every macroblock of `p`.
std::vector<Gen8AvcMbDecision> intra_all(const Planes& p) {
  std::vector<Gen8AvcMbDecision> d(p.wmb * p.hmb);
  for (uint32_t r = 0; r < p.hmb; ++r)
    for (uint32_t c = 0; c < p.wmb; ++c) CHECK(gen8_avc_decide_intra(p.view(), c, r, &d[r * p.wmb + c]));
  return d;
}

void test_intra_modes() {
  {   // vertical stripes in luma and in both chroma planes: below the first row only vertical prediction is exact
    Planes p(3, 3);
    for (uint32_t y = 0; y < 48; ++y)
      for (uint32_t x = 0; x < 48; ++x) p.Y(x, y) = uint8_t(20 + (x * 37) % 200);
    for (uint32_t y = 0; y < 24; ++y)
      for (uint32_t x = 0; x < 24; ++x) p.U(x, y) = p.V(x, y) = uint8_t(40 + (x * 53) % 150);
    const std::vector<Gen8AvcMbDecision> d = intra_all(p);
    for (uint32_t r = 1; r < 3; ++r)
      for (uint32_t c = 0; c < 3; ++c) {
        const Gen8AvcMbDecision& m = d[r * 3 + c];
        CHECK(m.intra && m.luma == Gen8AvcIntra16Mode::Vertical && m.intra_sad == 0 && m.chroma == Gen8AvcChromaMode::Vertical);
        CHECK(m.neighbours == gen8_avc_neighbours(c, r, 3));
      }
    CHECK(d[0].luma == Gen8AvcIntra16Mode::Dc && d[0].chroma == Gen8AvcChromaMode::Dc && d[0].neighbours == 0);
  }
  {   // horizontal stripes: right of the first column only horizontal prediction is exact
    Planes p(3, 2);
    for (uint32_t y = 0; y < 32; ++y)
      for (uint32_t x = 0; x < 48; ++x) p.Y(x, y) = uint8_t(30 + (y * 41) % 190);
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 24; ++x) p.U(x, y) = p.V(x, y) = uint8_t(10 + (y * 29) % 200);
    const std::vector<Gen8AvcMbDecision> d = intra_all(p);
    for (uint32_t r = 0; r < 2; ++r)
      for (uint32_t c = 1; c < 3; ++c) {
        const Gen8AvcMbDecision& m = d[r * 3 + c];
        CHECK(m.luma == Gen8AvcIntra16Mode::Horizontal && m.intra_sad == 0 && m.chroma == Gen8AvcChromaMode::Horizontal);
      }
  }
  {   // flat: DC everywhere (the first mode tried; the others are not better)
    Planes p(2, 2);
    std::fill(p.y.begin(), p.y.end(), 77);
    const std::vector<Gen8AvcMbDecision> d = intra_all(p);
    for (uint32_t i = 1; i < 4; ++i) CHECK(d[i].luma == Gen8AvcIntra16Mode::Dc && d[i].intra_sad == 0 && d[i].chroma == Gen8AvcChromaMode::Dc);
    CHECK(d[0].intra_sad == 256 * (128 - 77));   // no neighbours: the prediction is 128
  }
  {   // a plane 2x + 3y + 10 (U: x + 2y + 20): only the plane mode is exact where it may be used
    Planes p(3, 3);
    for (uint32_t y = 0; y < 48; ++y)
      for (uint32_t x = 0; x < 48; ++x) p.Y(x, y) = uint8_t(2 * x + 3 * y + 10);
    for (uint32_t y = 0; y < 24; ++y)
      for (uint32_t x = 0; x < 24; ++x) p.U(x, y) = p.V(x, y) = uint8_t(x + 2 * y + 20);
    const std::vector<Gen8AvcMbDecision> d = intra_all(p);
    for (uint32_t r = 1; r < 3; ++r)
      for (uint32_t c = 1; c < 3; ++c) {
        const Gen8AvcMbDecision& m = d[r * 3 + c];
        CHECK(m.luma == Gen8AvcIntra16Mode::Plane && m.intra_sad == 0 && m.chroma == Gen8AvcChromaMode::Plane);
      }
    // The first row cannot use vertical or plane prediction; the first column neither horizontal nor plane.
    for (uint32_t c = 0; c < 3; ++c) CHECK(d[c].luma != Gen8AvcIntra16Mode::Vertical && d[c].luma != Gen8AvcIntra16Mode::Plane);
    for (uint32_t r = 0; r < 3; ++r) CHECK(d[r * 3].luma != Gen8AvcIntra16Mode::Horizontal && d[r * 3].luma != Gen8AvcIntra16Mode::Plane);
  }
  // Refusals: outside the picture, planes truncated by one byte, pitches too small.
  Planes p(2, 2);
  Gen8AvcMbDecision d;
  CHECK(!gen8_avc_decide_intra(p.view(), 2, 0, &d) && !gen8_avc_decide_intra(p.view(), 0, 2, &d) && !gen8_avc_decide_intra(p.view(), 0, 0, nullptr));
  for (int plane = 0; plane < 3; ++plane) {
    Gen8AvcEncPlanes v = p.view();
    ConstByteView& t = plane == 0 ? v.y : plane == 1 ? v.u : v.v;
    t = t.first(t.size() - 1);
    CHECK(!gen8_avc_planes_ok(v) && !gen8_avc_decide_intra(v, 0, 0, &d));
  }
  Gen8AvcEncPlanes v = p.view();
  v.y_pitch = 31;
  CHECK(!gen8_avc_planes_ok(v));
  v = p.view();
  v.c_pitch = 15;
  CHECK(!gen8_avc_planes_ok(v));
  v = p.view();
  v.width_mbs = 0;
  CHECK(!gen8_avc_planes_ok(v));
  v.width_mbs = 257;
  CHECK(!gen8_avc_planes_ok(v));
}

// A picture of texture() at (x + dx, y + dy).
Planes shifted(uint32_t wmb, uint32_t hmb, int dx, int dy) {
  Planes p(wmb, hmb);
  for (uint32_t y = 0; y < hmb * 16; ++y)
    for (uint32_t x = 0; x < wmb * 16; ++x) p.Y(x, y) = texture(int(x) + dx, int(y) + dy);
  return p;
}

void test_picture_decisions() {
  const Planes reference = shifted(6, 4, 0, 0);
  const Gen8AvcEncPlanes ref = reference.view();
  for (const auto& shift : std::vector<std::pair<int, int>>{{3, -2}, {-4, 5}, {0, 0}, {7, 1}}) {
    const Planes current = shifted(6, 4, shift.first, shift.second);
    std::vector<MotionBlockResult> motion(24);
    std::vector<Gen8AvcMbDecision> d(24);
    CHECK(gen8_avc_decide_picture(current.view(), &ref, 24, ArrayView<MotionBlockResult>(motion.data(), motion.size()),
                                  ArrayView<Gen8AvcMbDecision>(d.data(), d.size())) == MemStatus::Ok);
    // Block (x, y) of the current picture is block (x + dx, y + dy) of the reference wherever that lies inside it.
    for (uint32_t r = 0; r < 4; ++r)
      for (uint32_t c = 0; c < 6; ++c) {
        const int x = int(c) * 16 + shift.first, y = int(r) * 16 + shift.second;
        if (x < 0 || y < 0 || x + 16 > 96 || y + 16 > 64) continue;
        const Gen8AvcMbDecision& m = d[r * 6 + c];
        CHECK(!m.intra && m.mv.x == shift.first * 4 && m.mv.y == shift.second * 4 && m.inter_sad == 0);
      }
  }
  // An I picture: every macroblock intra, the same decisions as one by one.
  std::vector<Gen8AvcMbDecision> d(24);
  std::vector<MotionBlockResult> none;
  CHECK(gen8_avc_decide_picture(reference.view(), nullptr, 30, ArrayView<MotionBlockResult>(), ArrayView<Gen8AvcMbDecision>(d.data(), d.size())) ==
        MemStatus::Ok);
  const std::vector<Gen8AvcMbDecision> one = intra_all(reference);
  for (uint32_t i = 0; i < 24; ++i) CHECK(d[i].intra && d[i].luma == one[i].luma && d[i].chroma == one[i].chroma && d[i].intra_sad == one[i].intra_sad);
  // A flat picture against an unrelated textured reference: intra (DC is exact) wins.
  Planes flat(6, 4);
  std::fill(flat.y.begin(), flat.y.end(), 128);
  std::vector<MotionBlockResult> motion(24);
  CHECK(gen8_avc_decide_picture(flat.view(), &ref, 24, ArrayView<MotionBlockResult>(motion.data(), 24), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) ==
        MemStatus::Ok);
  for (const Gen8AvcMbDecision& m : d) CHECK(m.intra && m.luma == Gen8AvcIntra16Mode::Dc);
  // Refusals.
  const Planes small(5, 4);
  const Gen8AvcEncPlanes small_view = small.view();
  CHECK(gen8_avc_decide_picture(flat.view(), &small_view, 24, ArrayView<MotionBlockResult>(motion.data(), 24), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) ==
        MemStatus::BadArgument);
  CHECK(gen8_avc_decide_picture(flat.view(), &ref, 52, ArrayView<MotionBlockResult>(motion.data(), 24), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) ==
        MemStatus::BadArgument);
  CHECK(gen8_avc_decide_picture(flat.view(), &ref, 24, ArrayView<MotionBlockResult>(motion.data(), 23), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) ==
        MemStatus::BadArgument);
  CHECK(gen8_avc_decide_picture(flat.view(), nullptr, 24, ArrayView<MotionBlockResult>(), ArrayView<Gen8AvcMbDecision>(d.data(), 23)) == MemStatus::BadArgument);
  Gen8AvcEncPlanes truncated = reference.view();
  truncated.y = truncated.y.first(truncated.y.size() - 1);
  CHECK(gen8_avc_decide_picture(flat.view(), &truncated, 24, ArrayView<MotionBlockResult>(motion.data(), 24), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) ==
        MemStatus::BadArgument);
  CHECK(gen8_avc_decide_picture(truncated, nullptr, 24, ArrayView<MotionBlockResult>(), ArrayView<Gen8AvcMbDecision>(d.data(), 24)) == MemStatus::BadArgument);
  (void)none;
}

void test_pak_records() {
  uint32_t block[32];
  for (uint32_t& v : block) v = 0xdeadbeef;
  Gen8AvcMbDecision intra;
  intra.intra = true;
  intra.luma = Gen8AvcIntra16Mode::Plane;
  intra.chroma = Gen8AvcChromaMode::Vertical;
  intra.neighbours = gen8_avc_neighbours(3, 2, 10);
  Gen8AvcPakMacroblock m;
  CHECK(gen8_avc_pak_from_decision(intra, 3, 2, 30, 0, ArrayView<uint32_t>(), &m));
  CHECK(m.intra && m.mv_count == 0 && m.vme_type == (4u << 8) && m.column == 3 && m.row == 2 && m.qp == 30);
  CHECK(m.modes[0] == 0x33333333u && m.modes[1] == 0x33333333u && m.modes[2] == (2u | 0x60u | 0x10u | 0x08u | 0x04u));
  CHECK(m.force_dc_y && m.force_dc_cb && m.force_dc_cr && m.max_size == 0 && m.target_size == 0);

  Gen8AvcMbDecision inter;
  inter.intra = false;
  inter.mv = MotionVector{-13, 6};
  CHECK(gen8_avc_pak_from_decision(inter, 255, 255, 51, 0x1fffff80u, ArrayView<uint32_t>(block, 32), &m));
  CHECK(!m.intra && m.mv_count == 8 && m.mv_offset == 0x1fffff80u && m.vme_type == (1u << 8) && m.qp == 51);
  CHECK(m.modes[0] == 0 && m.modes[1] == 0 && m.modes[2] == 0);
  const uint32_t packed = 0xfff3u | (6u << 16);
  for (uint32_t k = 0; k < 8; ++k) CHECK(block[k] == ((k & 1) ? 0u : packed));
  // The record goes into a PAK object as the builder takes it.
  uint32_t space[12];
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(gen8_mfc_avc_pak_object(w, m, true) == MemStatus::Ok);
  CHECK(space[1] == 32 && space[2] == 0x1fffff80u && space[3] == ((1u << 8) | (4u << 20) | (7u << 17)) && space[4] == ((0xffffu << 16) | (255u << 8) | 255u) &&
        space[6] == ((1u << 26) | 51u));
  // Refusals.
  CHECK(!gen8_avc_pak_from_decision(inter, 256, 0, 26, 0, ArrayView<uint32_t>(block, 32), &m));
  CHECK(!gen8_avc_pak_from_decision(inter, 0, 256, 26, 0, ArrayView<uint32_t>(block, 32), &m));
  CHECK(!gen8_avc_pak_from_decision(inter, 0, 0, 52, 0, ArrayView<uint32_t>(block, 32), &m));
  CHECK(!gen8_avc_pak_from_decision(inter, 0, 0, 26, 1u << 29, ArrayView<uint32_t>(block, 32), &m));
  CHECK(!gen8_avc_pak_from_decision(inter, 0, 0, 26, 0, ArrayView<uint32_t>(block, 31), &m));
  CHECK(!gen8_avc_pak_from_decision(inter, 0, 0, 26, 0, ArrayView<uint32_t>(block, 32), nullptr));
}

// ---------------------------------------------------------------- the media model

struct MbRecord {
  bool intra = false;
  uint32_t mode = 0, chroma = 0;
  int mvx = 0, mvy = 0;
};

class MediaModel {
 public:
  explicit MediaModel(FakeIntelGen8Gpu& gpu) : gpu_(gpu) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  // What the next picture is: its size, kind, the source surface's expected bytes (empty: not checked), and how many of its PAK
  // passes report a byte count beyond any buffer.
  void begin(uint32_t wmb, uint32_t hmb, bool idr, std::vector<uint8_t> source = {}, uint32_t overflow_passes = 0) {
    std::lock_guard<std::mutex> g(m_);
    wmb_ = wmb;
    hmb_ = hmb;
    idr_ = idr;
    source_ = std::move(source);
    overflow_passes_ = overflow_passes;
    passes_ = 0;
    last_recon_ = written_recon_;   // a picture's passes all read the previous picture's reconstruction
  }
  std::atomic<bool> hang{false};
  std::atomic<uint32_t> pictures{0}, vcs1_pictures{0};
  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }
  std::vector<MbRecord> macroblocks() {
    std::lock_guard<std::mutex> g(m_);
    return mbs_;
  }
  std::vector<uint8_t> output() {
    std::lock_guard<std::mutex> g(m_);
    return output_;
  }
  uint32_t passes() {
    std::lock_guard<std::mutex> g(m_);
    return passes_;
  }
  uint32_t slice_qp() {
    std::lock_guard<std::mutex> g(m_);
    return b_.qp;
  }

 private:
  void problem(const std::string& text) {
    if (problems_.size() < 30) problems_.push_back(text);
  }
  uint32_t dword(uint64_t at, uint32_t i) {
    uint32_t v = 0;
    if (!gpu_.read32(at + 4 * i, &v)) problem("command not mapped");
    return v;
  }
  uint64_t address(uint64_t at, uint32_t i) { return dword(at, i) | (uint64_t{dword(at, i + 1)} << 32); }
  bool mapped(uint64_t a) const { return a != 0 && gpu_.gtt.host(a) != nullptr; }
  uint8_t byte(uint64_t a) {
    const uint8_t* p = gpu_.gtt.host(a);
    if (!p) {
      problem("read of unmapped memory");
      return 0;
    }
    return *p;
  }
  void put(uint64_t a, uint8_t v) {
    uint8_t* p = gpu_.gtt.host(a);
    if (!p) {
      problem("write to unmapped memory");
      return;
    }
    *p = v;
  }

  struct Insert {
    std::vector<uint8_t> data;
    uint32_t bits = 0, skip = 0;
    bool emulation = false, last_header = false, end_of_slice = false;
  };
  struct Batch {
    std::string order;
    uint64_t input = 0, recon = 0, ref0 = 0, mv = 0, mv_end = 0, coded = 0, coded_end = 0;
    uint32_t pitch = 0, chroma_rows = 0, qp = 0, type = 0, frame_num = 0, lists = 0, next_mb = 0;
    bool non_first = false;
    std::vector<Insert> inserts;
    std::vector<MbRecord> mbs;
  };

  bool command(uint32_t engine, uint64_t at, uint32_t n) {
    std::lock_guard<std::mutex> g(m_);
    const uint32_t dw0 = dword(at, 0);
    if (wmb_ == 0) {
      problem("a picture nobody expected");
      return true;
    }
    const uint32_t mbs = wmb_ * hmb_;
    if ((dw0 & 0xfffff000u) == 0x70480000u) return insert(engine, at, n);
    switch (dw0) {
      case 0x70000003u:   // MFX_PIPE_MODE_SELECT: AVC encode, post-deblocking output, long format
        b_ = Batch{};
        if (dword(at, 1) != (2u | (1u << 4) | (1u << 9) | (1u << 17))) problem("pipe mode " + FakeIntelGen8Gpu::hex(dword(at, 1)));
        if (hang.load()) return false;
        b_.order += "P";
        return true;
      case 0x70010004u: {   // MFX_SURFACE_STATE: the source (ID 4), NV12, Y-tiled, coded size
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b_.pitch = ((dw3 >> 3) & 0x1ffff) + 1;
        b_.chroma_rows = dword(at, 4);
        if (dword(at, 1) != 4 || (dw2 >> 18) + 1 != hmb_ * 16 || ((dw2 >> 4) & 0x3fff) + 1 != wmb_ * 16 || (dw3 & 3u) != 3u ||
            (dw3 & (1u << 27)) == 0 || (dw3 >> 28) != 4u || b_.pitch % 128 != 0)
          problem("surface state");
        b_.order += "S";
        return true;
      }
      case 0x70030018u:   // MFX_IND_OBJ_BASE_ADDR_STATE: the motion vector object and the PAK-BSE object
        b_.mv = address(at, 6);
        b_.mv_end = address(at, 9);
        b_.coded = address(at, 21);
        b_.coded_end = address(at, 24);
        if (address(at, 1) != 0 || !mapped(b_.mv) || b_.mv_end < b_.mv + uint64_t{mbs} * 32 || !mapped(b_.coded) || b_.coded_end <= b_.coded)
          problem("indirect objects");
        b_.order += "I";
        return true;
      case 0x7002003bu:   // MFX_PIPE_BUF_ADDR_STATE
        b_.recon = address(at, 1);
        b_.input = address(at, 7);
        b_.ref0 = address(at, 19);
        if (address(at, 4) != b_.recon || !mapped(b_.recon) || !mapped(b_.input) || b_.recon == b_.input || !mapped(address(at, 13)) ||
            !mapped(address(at, 16)) || !mapped(address(at, 52)) || !mapped(b_.ref0))
          problem("buffers");
        for (uint32_t r = 1; r < 16; ++r)
          if (address(at, 19 + 2 * r) != b_.ref0) problem("an unused reference slot that is not the first");
        if (idr_ ? b_.ref0 != b_.recon : (b_.ref0 == b_.recon || b_.ref0 != last_recon_)) problem("reference picture " + FakeIntelGen8Gpu::hex(uint32_t(b_.ref0)) + " recon " + FakeIntelGen8Gpu::hex(uint32_t(b_.recon)) + " last " + FakeIntelGen8Gpu::hex(uint32_t(last_recon_)));
        b_.order += "B";
        return true;
      case 0x70040008u:
        if (!mapped(address(at, 1)) || !mapped(address(at, 4)) || address(at, 7) != 0) problem("BSP buffers");
        b_.order += "X";
        return true;
      case 0x7100000fu: {   // MFX_AVC_IMG_STATE with the encode fields
        const uint32_t dw4 = dword(at, 4), dw5 = dword(at, 5);
        if (dword(at, 1) != mbs - 1 || dword(at, 2) != (((hmb_ - 1) << 16) | (wmb_ - 1))) problem("picture size");
        if (dw4 != ((1u << 12) | (1u << 10) | (1u << 4) | (1u << 2))) problem("IMG DW4 " + FakeIntelGen8Gpu::hex(dw4));
        b_.non_first = (dw5 >> 16) & 1u;
        if (b_.non_first != (passes_ > 0)) problem("non-first pass bit");
        if (dword(at, 6) != ((0xbb8u << 16) | 0xee8u)) problem("conformance limits");
        if (((dword(at, 13) >> 24) & 0x1f) != 1 || ((dword(at, 13) >> 8) & 0x3f) != (idr_ ? 0u : 1u) || (dword(at, 13) & 0xff) != 26)
          problem("IMG DW13");
        b_.frame_num = dword(at, 15) >> 16;
        b_.order += "M";
        return true;
      }
      case 0x70070010u:   // MFX_QM_STATE: flat
        if (dword(at, 1) > 1) problem("QM type");
        for (uint32_t i = 0; i < 16; ++i)
          if (dword(at, 2 + i) != (i < 12 ? 0x10101010u : 0u) && dword(at, 2 + i) != 0x10101010u) problem("QM values");
        b_.order += "Q";
        return true;
      case 0x70080020u: {   // MFX_FQM_STATE: 65536 / 16
        const uint32_t type = dword(at, 1), used = type < 2 ? 24u : 32u;
        if (type > 3) problem("FQM type");
        for (uint32_t i = 0; i < 32; ++i)
          if (dword(at, 2 + i) != (i < used ? 0x10001000u : 0u)) problem("FQM values");
        b_.order += "F";
        return true;
      }
      case 0x71020045u:
        if (!mapped(address(at, 34)) || !mapped(address(at, 1))) problem("direct-MV buffer");   // DW1-32 the references, DW34 the current
        b_.order += "D";
        return true;
      case 0x71040008u:   // MFX_AVC_REF_IDX_STATE: list 0, entry 0 the reference frame in slot 0
        if (dword(at, 1) != 0 || dword(at, 2) != 0xffffff20u) problem("reference list");
        for (uint32_t i = 3; i < 10; ++i)
          if (dword(at, i) != 0xffffffffu) problem("reference list tail");
        ++b_.lists;
        b_.order += "R";
        return true;
      case 0x71030009u: {   // MFX_AVC_SLICE_STATE: the one slice of the picture
        b_.type = dword(at, 1);
        b_.qp = (dword(at, 3) >> 16) & 0x3f;
        if (b_.type != (idr_ ? 2u : 0u) || dword(at, 2) != (idr_ ? 0u : (1u << 16)) || dword(at, 4) != 0 || dword(at, 5) != (hmb_ << 16))
          problem("slice state");
        const uint32_t dw6 = dword(at, 6);
        if ((dw6 & ((1u << 19) | (1u << 17) | (1u << 16) | (1u << 15) | (1u << 13))) != ((1u << 19) | (1u << 17) | (1u << 16) | (1u << 15) | (1u << 13)) ||
            (dw6 & (1u << 31)) != 0 || dword(at, 7) != 0)
          problem("slice state DW6 " + FakeIntelGen8Gpu::hex(dw6));
        if ((dword(at, 3) >> 27) != 0) problem("deblocking");
        b_.order += "L";
        return true;
      }
      case 0x7149000au: return macroblock(at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  bool macroblock(uint64_t at) {
    const uint32_t index = b_.next_mb++;
    const uint32_t dw3 = dword(at, 3), dw4 = dword(at, 4), dw6 = dword(at, 6);
    MbRecord r;
    r.intra = (dw3 >> 13) & 1u;
    if ((dw4 & 0xffff) != (((index / wmb_) << 8) | (index % wmb_)) || (dw4 >> 16) != 0xffffu || dword(at, 5) != 0x000f000fu) problem("macroblock position");
    if ((dw6 & 0x3f) != b_.qp || ((dw6 >> 26) & 1u) != (index + 1 == wmb_ * hmb_ ? 1u : 0u)) problem("macroblock QP or last flag");
    if (((dw3 >> 17) & 7u) != 7u || (dw3 & 0x33u) != 0) problem("macroblock flags");
    if (r.intra) {
      r.mode = dword(at, 7) & 0xf;
      r.chroma = dword(at, 9) & 3u;
      if (dword(at, 1) != 0 || ((dw3 >> 8) & 0x1f) != 1 + r.mode || ((dw3 >> 20) & 7u) != 0 || r.mode > 3 || dword(at, 7) != r.mode * 0x11111111u ||
          dword(at, 8) != dword(at, 7) || (dword(at, 9) & ~0x7fu) != 0 || (dword(at, 9) & 0x7cu) != gen8_avc_neighbours(index % wmb_, index / wmb_, wmb_))
        problem("intra macroblock");
    } else {
      if (idr_) problem("an inter macroblock in an I picture");
      if (dword(at, 1) != 32 || ((dw3 >> 8) & 0x1f) != 1 || ((dw3 >> 20) & 7u) != 4 || dword(at, 7) != 0 || dword(at, 8) != 0 || dword(at, 9) != 0)
        problem("inter macroblock");
      const uint64_t vectors = b_.mv + dword(at, 2);
      if (dword(at, 2) != index * 128u) problem("vector offset");
      uint32_t first = 0;
      for (uint32_t k = 0; k < 8; ++k) {
        uint32_t v = 0;
        if (!gpu_.read32(vectors + 4 * k, &v)) problem("vectors not mapped");
        if (k == 0) first = v;
        if (v != ((k & 1) ? 0u : first)) problem("vector layout");
      }
      r.mvx = int16_t(first & 0xffff);
      r.mvy = int16_t(first >> 16);
    }
    b_.mbs.push_back(r);
    b_.order += r.intra ? "i" : "p";
    return true;
  }

  bool insert(uint32_t engine, uint64_t at, uint32_t n) {
    const uint32_t payload = dword(at, 0) & 0xfff, dw1 = dword(at, 1);
    if (n != payload + 2 || payload == 0) problem("insert length");
    Insert in;
    const uint32_t last = (dw1 >> 8) & 0x3f;
    in.bits = 32 * (payload - 1) + last;
    in.skip = (dw1 >> 4) & 0xf;
    in.emulation = (dw1 >> 3) & 1u;
    in.last_header = (dw1 >> 2) & 1u;
    in.end_of_slice = (dw1 >> 1) & 1u;
    if (last == 0 || last > 32 || (dw1 & ((3u << 16) | (1u << 15) | (1u << 14) | 1u)) != 0) problem("insert flags");
    for (uint32_t i = 0; i < payload; ++i) {
      const uint32_t v = dword(at, 2 + i);
      for (uint32_t k = 0; k < 4; ++k) in.data.push_back(uint8_t(v >> (8 * k)));
    }
    b_.inserts.push_back(in);
    b_.order += "H";
    if (in.end_of_slice) finish(engine);
    return true;
  }

  // The end of the slice: the stream as the PAK writes it, the byte count, and the reconstruction.
  void finish(uint32_t engine) {
    const std::string body = std::string(wmb_ * hmb_, 'x');
    std::string mb_kinds;
    for (const MbRecord& r : b_.mbs) mb_kinds += r.intra ? "i" : "p";
    const std::string want = "PSIBXMQQFFFFD" + std::string(idr_ ? "" : "R") + "L" + std::string(idr_ ? "HHH" : "H") + mb_kinds + "H";
    if (b_.order != want) problem("order " + b_.order + " instead of " + want);
    if (b_.mbs.size() != wmb_ * hmb_) problem("macroblock count");
    if (b_.inserts.size() != (idr_ ? 4u : 2u)) {
      problem("insert count");
      return;
    }
    std::vector<uint8_t> out;
    // The parameter sets: whole bytes, with their emulation prevention already in.
    const size_t headers = b_.inserts.size() - 2;
    for (size_t i = 0; i < headers; ++i) {
      const Insert& in = b_.inserts[i];
      if (in.bits % 8 != 0 || in.emulation || in.last_header || in.end_of_slice || in.skip != 5) problem("parameter set insert");
      out.insert(out.end(), in.data.begin(), in.data.begin() + in.bits / 8);
    }
    // The slice: header bits, one marker byte per macroblock, the stop bit and alignment; emulation prevention behind the skipped bytes.
    const Insert& header = b_.inserts[headers];
    if (!header.emulation || !header.last_header || header.end_of_slice || header.skip != 5) problem("slice header insert");
    std::vector<bool> bits;
    for (uint32_t i = 0; i < header.bits; ++i) bits.push_back((header.data[i / 8] >> (7 - i % 8)) & 1u);
    for (uint32_t m = 0; m < b_.mbs.size(); ++m)
      for (int k = 7; k >= 0; --k) bits.push_back(((0x80u | (m & 0x7fu)) >> k) & 1u);
    bits.push_back(true);
    while (bits.size() % 8) bits.push_back(false);
    std::vector<uint8_t> raw(bits.size() / 8, 0);
    for (size_t i = 0; i < bits.size(); ++i)
      if (bits[i]) raw[i / 8] |= uint8_t(0x80u >> (i % 8));
    uint32_t zeros = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
      if (i >= header.skip && zeros >= 2 && raw[i] <= 3) {
        out.push_back(3);
        zeros = 0;
      }
      out.push_back(raw[i]);
      zeros = raw[i] == 0 ? zeros + 1 : 0;
    }
    const Insert& tail = b_.inserts.back();
    if (tail.bits != 40 || tail.emulation || !tail.last_header || tail.skip != 2) problem("tail insert");
    for (uint32_t i = 0; i < tail.bits / 8; ++i) out.push_back(tail.data[i]);
    if (out.size() > b_.coded_end - b_.coded) problem("coded buffer too small");
    for (size_t i = 0; i < out.size(); ++i) put(b_.coded + i, out[i]);
    const uint32_t count = passes_ < overflow_passes_ ? 0x7ffffff0u : uint32_t(out.size());
    gpu_.regs.poke(gen8_engine_info(static_cast<Gen8Engine>(engine)).base + 0x8a0, count);
    ++passes_;
    // The source surface holds the picture the test made; the reconstruction becomes a copy of it.
    for (size_t i = 0; i < source_.size(); ++i)
      if (byte(b_.input + i) != source_[i]) {
        problem("source surface byte " + std::to_string(i));
        break;
      }
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(wmb_ * 16, hmb_ * 16, &layout) || layout.pitch != b_.pitch || layout.chroma_offset_rows != b_.chroma_rows)
      problem("source layout");
    for (uint64_t i = 0; i < layout.size; ++i) put(b_.recon + i, byte(b_.input + i));
    written_recon_ = b_.recon;
    output_ = out;
    mbs_ = b_.mbs;
    ++pictures;
    if (engine == 2) ++vcs1_pictures;
  }

  FakeIntelGen8Gpu& gpu_;
  std::mutex m_;
  std::vector<std::string> problems_;
  uint32_t wmb_ = 0, hmb_ = 0, overflow_passes_ = 0, passes_ = 0;
  bool idr_ = false;
  std::vector<uint8_t> source_, output_;
  std::vector<MbRecord> mbs_;
  uint64_t last_recon_ = 0, written_recon_ = 0;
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
    g_allocator = &arena;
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

EncoderConfig h264_config(uint32_t width, uint32_t height, uint32_t interval = 3, PixelFormat input = PixelFormat::I420) {
  EncoderConfig c;
  c.codec = VideoCodec::H264;
  c.width = width;
  c.height = height;
  c.input = input;
  c.quality = 75;
  c.keyframe_interval = interval;
  return c;
}

IntelGen8AvcEncoder* as_avc(UniquePointer<IVideoEncoder>& e) { return static_cast<IntelGen8AvcEncoder*>(e.get()); }

// A full-range I420 picture of texture() shifted by (dx, dy), `width` x `height`.
struct Frame {
  VideoFrameBuffer buffer;
  explicit Frame(allocators::IAllocator& a) : buffer(a) {}
};
void make_frame(VideoFrameBuffer& f, uint32_t width, uint32_t height, int dx, int dy) {
  CHECK(f.allocate({width, height, PixelFormat::I420}));
  ByteView y = f.plane(0), u = f.plane(1), v = f.plane(2);
  for (uint32_t r = 0; r < height; ++r)
    for (uint32_t c = 0; c < width; ++c) y[uint64_t{r} * width + c] = texture(int(c) + dx, int(r) + dy);
  u.fill(128);
  v.fill(128);
}

// What the source surface must hold for `frame`: the converted picture, tiled (the engine reads it).
std::vector<uint8_t> expected_source(allocators::IAllocator& a, const VideoFrame& frame, uint32_t wmb, uint32_t hmb) {
  VideoFrameBuffer i420(a);
  intel_mfx::Nv12TiledLayout layout;
  if (!i420.allocate({frame.format.width, frame.format.height, PixelFormat::I420}) || !convert_frame(frame, i420) ||
      !intel_mfx::nv12_tiled_layout(wmb * 16, hmb * 16, &layout))
    return {};
  std::vector<uint8_t> tiled(layout.size, 0);
  if (!intel_mfx::tile_i420_to_nv12(i420, wmb * 16, hmb * 16, layout, ByteView(tiled.data(), tiled.size()))) return {};
  return tiled;
}

// The NAL unit types of an Annex B packet, in order.
std::vector<int> nal_types(const std::vector<uint8_t>& p) {
  std::vector<int> types;
  for (size_t i = 0; i + 4 < p.size(); ++i)
    if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) types.push_back(p[i + 4] & 0x1f);
  return types;
}

// Checks one packet against what the stream must say; `markers`: the macroblock count whose marker bytes follow the slice header.
void check_packet(H264StreamParser& parser, const std::vector<uint8_t>& packet, bool idr, uint32_t frame_num, uint32_t idr_pic_id, uint32_t qp,
                  uint32_t markers, uint32_t width, uint32_t height) {
  const std::vector<int> types = nal_types(packet);
  CHECK(idr ? types == std::vector<int>({7, 8, 5}) : types == std::vector<int>({1}));
  List<H264Slice> slices(*g_allocator);
  CHECK(parser.parse(ConstByteView(packet.data(), packet.size()), &slices));
  CHECK(slices.count() == 1);
  if (slices.count() != 1) return;
  const H264Slice& s = slices[0];
  const h264::SliceHeader& h = s.header;
  CHECK(h.idr() == idr && h.nal_ref_idc == 3 && h.first_mb == 0 && s.starts_picture);
  CHECK(h.type == (idr ? h264::kSliceI : h264::kSliceP) && h.frame_num == int(frame_num));
  if (h.slice_qp != int(qp) || h.disable_deblocking != 0 || (!idr && h.num_ref_idx[0] != 1))
    printf("  slice: qp %d (want %u) deblocking %d refs %d override %d\n", h.slice_qp, qp, h.disable_deblocking, h.num_ref_idx[0], int(h.num_ref_override));
  CHECK(h.slice_qp == int(qp) && h.disable_deblocking == 0 && (idr || h.num_ref_idx[0] == 1));
  if (idr) CHECK(h.idr_pic_id == int(idr_pic_id));
  const h264::Sps* sps = parser.sps_for(h);
  const h264::Pps* pps = parser.pps_for(h);
  CHECK(sps && pps);
  if (sps) {
    CHECK(sps->profile_idc == 66 && sps->poc_type == 2 && sps->log2_max_frame_num == 8 && sps->max_num_ref_frames == 1 && sps->frame_mbs_only &&
          sps->mb_w == int((width + 15) / 16) && sps->mb_h == int((height + 15) / 16));
    CHECK(sps->mb_w * 16 - sps->crop_l - sps->crop_r == int(width) && sps->mb_h * 16 - sps->crop_t - sps->crop_b == int(height));
  }
  if (pps) CHECK(!pps->cabac && pps->pic_init_qp == 26 && pps->deblocking_control && pps->num_slice_groups == 1);
  // The marker bytes start at the slice data's first bit.
  std::vector<uint8_t> rbsp;
  uint32_t zeros = 0;
  for (uint64_t i = s.nal_offset; i < s.nal_offset + s.nal_size && i < packet.size(); ++i) {
    if (zeros >= 2 && packet[i] == 3) {
      zeros = 0;
      continue;
    }
    rbsp.push_back(packet[i]);
    zeros = packet[i] == 0 ? zeros + 1 : 0;
  }
  for (uint32_t m = 0; m < markers; ++m) {
    uint32_t value = 0;
    for (uint32_t k = 0; k < 8; ++k) {
      const uint64_t bit = s.header_bits + uint64_t{m} * 8 + k;
      value = (value << 1) | (bit / 8 < rbsp.size() ? (rbsp[bit / 8] >> (7 - bit % 8)) & 1u : 0u);
    }
    if (value != (0x80u | (m & 0x7fu))) {
      CHECK(!"marker byte");
      break;
    }
  }
}

// ---------------------------------------------------------------- session tests

void test_stream(uint16_t id) {
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize() && device.can_encode(VideoCodec::H264) && strstr(device.engine_summary(), "H.264 encode") != nullptr);
    CHECK((device.info().accelerated_encode_codecs & codec_mask(VideoCodec::H264)) != 0);
    // Refusals: another codec, sizes outside 16 to 4096, an input format the session does not take.
    EncoderConfig bad = h264_config(96, 64);
    bad.codec = VideoCodec::Mjpeg;
    CHECK(!device.create_encoder(bad));
    for (const auto& size : std::vector<std::pair<uint32_t, uint32_t>>{{15, 64}, {96, 8}, {4112, 64}, {96, 4097}, {0, 0}})
      CHECK(!device.create_encoder(h264_config(size.first, size.second)));
    CHECK(!device.create_encoder(h264_config(96, 64, 3, PixelFormat::P010)));
    CHECK(device.live_sessions() == 0);

    UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64, 3));
    CHECK(e && e->codec() == VideoCodec::H264 && device.live_sessions() == 1);
    if (!e) return;
    CHECK(as_avc(e)->engine() == Gen8Engine::Vcs0);
    H264StreamParser parser(b.arena);
    VideoFrameBuffer frame(b.arena);
    // Seven pictures, each the texture moved on by a known step: I P P I P P I with a keyframe interval of 3.
    const int steps[7][2] = {{0, 0}, {3, -2}, {-4, 5}, {1, 1}, {7, 1}, {0, 0}, {-2, -3}};
    int x = 0, y = 0;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < 7; ++i) {
      const int px = x, py = y;
      x += steps[i][0];
      y += steps[i][1];
      make_frame(frame, 96, 64, x, y);
      const bool idr = i % 3 == 0;
      model.begin(6, 4, idr, expected_source(b.arena, frame.frame(), 6, 4));
      VideoFrame f = frame.frame(int64_t(i) * 33333);
      CHECK(e->submit(f) == SubmitResult::Accepted);
      CHECK(e->submit(f) == SubmitResult::Full);
      VideoPacket p;
      CHECK(e->receive(&p) && !e->receive(&p));
      const std::vector<uint8_t> packet(p.data.data(), p.data.data() + p.data.size());
      CHECK(packet == model.output() && p.keyframe == idr && p.pts_us == int64_t(i) * 33333);
      bytes += packet.size();
      check_packet(parser, packet, idr, i % 3, i / 3, 24, 24, 96, 64);
      CHECK(model.slice_qp() == 24 && as_avc(e)->last_qp() == 24);
      // A P picture's vectors are the step from the previous picture wherever the block moved stays inside it.
      const std::vector<MbRecord> mbs = model.macroblocks();
      CHECK(mbs.size() == 24);
      if (mbs.size() != 24) continue;
      uint32_t inter = 0;
      for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t c = 0; c < 6; ++c) {
          const MbRecord& m = mbs[r * 6 + c];
          if (idr) {
            CHECK(m.intra);
            continue;
          }
          const int dx = x - px, dy = y - py, bx = int(c) * 16 + dx, by = int(r) * 16 + dy;
          if (bx < 0 || by < 0 || bx + 16 > 96 || by + 16 > 64) continue;
          CHECK(!m.intra && m.mvx == dx * 4 && m.mvy == dy * 4);
          ++inter;
        }
      if (!idr) CHECK(inter >= 8);
    }
    CHECK(model.pictures.load() == 7);
    CHECK(as_avc(e)->pictures_encoded() == 7 && as_avc(e)->pictures_failed() == 0 && as_avc(e)->repaks() == 0);
    const VideoCodecStatistics st = e->statistics();
    CHECK(st.frames == 7 && st.packets == 7 && st.errors == 0 && st.bytes == bytes);
    // A picture of the wrong size or format: refused, counted.
    VideoFrameBuffer other(b.arena);
    make_frame(other, 80, 64, 0, 0);
    CHECK(e->submit(other.frame()) == SubmitResult::Invalid && e->statistics().errors == 1);
    e->flush();
    VideoPacket p;
    CHECK(!e->receive(&p));
    for (const std::string& problem : model.problems()) printf("  model: %s\n", problem.c_str());
    CHECK(model.problems().empty());
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
}

// Every picture an IDR picture (interval 0 and 1); BGRA and NV12 input at a size that is not whole macroblocks (cropped in the SPS).
void test_inputs_and_intervals() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  for (PixelFormat format : {PixelFormat::Bgra8888, PixelFormat::Nv12}) {
    for (uint32_t interval : {0u, 1u}) {
      UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(100, 50, interval, format));
      CHECK(e);
      if (!e) continue;
      H264StreamParser parser(b.arena);
      VideoFrameBuffer i420(b.arena), input(b.arena);
      for (uint32_t k = 0; k < 2; ++k) {
        make_frame(i420, 100, 50, int(k) * 2, 0);
        CHECK(input.allocate({100, 50, format}) && convert_frame(i420.frame(), input));
        const VideoFrame f = input.frame(k);
        model.begin(7, 4, true, expected_source(b.arena, f, 7, 4));
        CHECK(e->submit(f) == SubmitResult::Accepted);
        VideoPacket p;
        CHECK(e->receive(&p) && p.keyframe);
        const std::vector<uint8_t> packet(p.data.data(), p.data.data() + p.data.size());
        check_packet(parser, packet, true, 0, k, 24, 28, 100, 50);
      }
    }
  }
  for (const std::string& problem : model.problems()) printf("  model: %s\n", problem.c_str());
  CHECK(model.problems().empty());
}

// A picture too big for the coded buffer: the PAK again at a higher QP with the non-first-pass bit; too big even at QP 51: no packet,
// and the next picture is an IDR picture.
void test_repak() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64, 30));
  CHECK(e);
  if (!e) return;
  H264StreamParser parser(b.arena);
  VideoFrameBuffer frame(b.arena);
  make_frame(frame, 96, 64, 0, 0);
  model.begin(6, 4, true, {}, 1);
  CHECK(e->submit(frame.frame(1)) == SubmitResult::Accepted);
  VideoPacket p;
  CHECK(e->receive(&p));
  std::vector<uint8_t> packet(p.data.data(), p.data.data() + p.data.size());
  const uint32_t qp = as_avc(e)->last_qp();
  CHECK(model.passes() == 2 && as_avc(e)->repaks() == 1 && qp > 24 && qp <= 51 && model.slice_qp() == qp && packet == model.output());
  check_packet(parser, packet, true, 0, 0, qp, 24, 96, 64);
  // The next picture is a P picture at the session's QP again.
  make_frame(frame, 96, 64, 1, 0);
  model.begin(6, 4, false);
  CHECK(e->submit(frame.frame(2)) == SubmitResult::Accepted && e->receive(&p) && !p.keyframe);
  packet.assign(p.data.data(), p.data.data() + p.data.size());
  check_packet(parser, packet, false, 1, 0, 24, 24, 96, 64);
  // Never fits: every pass up to QP 51 or the retry limit, then refused.
  model.begin(6, 4, false, {}, 100);
  CHECK(e->submit(frame.frame(3)) == SubmitResult::Invalid && !e->receive(&p));
  CHECK(model.passes() >= 2 && model.passes() <= kRateControlMaxRetries + 1 && as_avc(e)->pictures_failed() == 1 && e->statistics().errors == 1);
  model.begin(6, 4, true);
  CHECK(e->submit(frame.frame(4)) == SubmitResult::Accepted && e->receive(&p) && p.keyframe);
  packet.assign(p.data.data(), p.data.data() + p.data.size());
  check_packet(parser, packet, true, 0, 1, 24, 24, 96, 64);
  for (const std::string& problem : model.problems()) printf("  model: %s\n", problem.c_str());
  CHECK(model.problems().empty());
}

// A hang: no packet, the engine reset when the session goes; a new session encodes.
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  VideoFrameBuffer frame(b.arena);
  make_frame(frame, 96, 64, 0, 0);
  {
    UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64));
    CHECK(e);
    if (!e) return;
    model.begin(6, 4, true);
    model.hang = true;
    VideoPacket p;
    CHECK(e->submit(frame.frame(1)) == SubmitResult::Invalid && !e->receive(&p) && as_avc(e)->pictures_failed() == 1);
    model.hang = false;
  }
  CHECK(b.gpu.engine_resets >= 1);
  UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64));
  CHECK(e);
  if (!e) return;
  model.begin(6, 4, true);
  VideoPacket p;
  CHECK(e->submit(frame.frame(2)) == SubmitResult::Accepted && e->receive(&p) && p.keyframe && as_avc(e)->pictures_encoded() == 1);
  CHECK(model.problems().empty());
}

// Memory running out at the n-th allocation: the session is not made, or each picture is encoded or refused; nothing is left.
void test_out_of_memory() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  VideoFrameBuffer frame(b.arena);
  make_frame(frame, 96, 64, 0, 0);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 400 && !completed; ++n) {
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64, 30));
      if (e) {
        bool idr = true;
        uint32_t good = 0;
        for (int k = 0; k < 2; ++k) {
          model.begin(6, 4, idr);
          const SubmitResult r = e->submit(frame.frame(k));
          VideoPacket p;
          const bool got = e->receive(&p);
          CHECK((r == SubmitResult::Accepted && got && p.keyframe == idr) || (r == SubmitResult::Invalid && !got));
          if (r == SubmitResult::Accepted) ++good;
          idr = r != SubmitResult::Accepted;   // a failed picture makes the next one an IDR picture
        }
        completed = good == 2;
        if (completed) printf("  memory: both pictures encoded from allocation %u on\n", n);
      }
    }
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(completed);
  CHECK(b.gpu.violations_copy().empty());
  CHECK(model.problems().empty());
}

// Suspended: refused (the next picture an IDR picture); resumed: encoded. Shutdown with a live session. GT3: the second session on VCS1.
void test_suspend_shutdown_second_engine() {
  {
    Board b(0x1616);
    CHECK(b.ok);
    if (!b.ok) return;
    MediaModel model(b.gpu);
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoEncoder> e = device.create_encoder(h264_config(96, 64, 30));
    CHECK(e);
    if (!e) return;
    VideoFrameBuffer frame(b.arena);
    make_frame(frame, 96, 64, 0, 0);
    VideoPacket p;
    model.begin(6, 4, true);
    CHECK(e->submit(frame.frame(1)) == SubmitResult::Accepted && e->receive(&p) && p.keyframe);
    device.suspend();
    CHECK(b.gt->suspend() == MemStatus::Ok);
    CHECK(e->submit(frame.frame(2)) == SubmitResult::Invalid && model.pictures.load() == 1);
    CHECK(b.gt->resume() == MemStatus::Ok);
    device.resume();
    model.begin(6, 4, true);
    CHECK(e->submit(frame.frame(3)) == SubmitResult::Accepted && e->receive(&p) && p.keyframe);
    model.begin(6, 4, false);
    CHECK(e->submit(frame.frame(4)) == SubmitResult::Accepted && e->receive(&p) && !p.keyframe);
    device.shutdown();
    CHECK(e->submit(frame.frame(5)) == SubmitResult::Invalid);
    CHECK(model.problems().empty());
  }
  Board b(0x162b);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoEncoder> first = device.create_encoder(h264_config(96, 64)), second = device.create_encoder(h264_config(96, 64));
  CHECK(first && second);
  if (!first || !second) return;
  CHECK(as_avc(first)->engine() == Gen8Engine::Vcs0 && as_avc(second)->engine() == Gen8Engine::Vcs1);
  VideoFrameBuffer frame(b.arena);
  make_frame(frame, 96, 64, 0, 0);
  model.begin(6, 4, true);
  VideoPacket p;
  CHECK(second->submit(frame.frame(1)) == SubmitResult::Accepted && second->receive(&p) && model.vcs1_pictures.load() == 1);
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_neighbours_and_lambda();
  test_intra_modes();
  test_picture_decisions();
  test_pak_records();
  test_stream(0x1616);
  test_stream(0x22b0);
  test_inputs_and_intervals();
  test_repak();
  test_hang();
  test_out_of_memory();
  test_suspend_shutdown_second_engine();
  if (g_failed) {
    printf("IntelGen8AvcEncodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8AvcEncodeTest: all passed\n");
  return 0;
}
