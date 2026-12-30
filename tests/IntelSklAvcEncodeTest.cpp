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

// H.264 encoding in VDEnc mode with a constant quantiser on the video engines of a Gen9 GT (IntelSklAvcEncoder; docs/Hardware/Intel/
// Gen9Skylake.md 13, the Media companion 1, 3.1 and 5, the MFX and VDENC commands of the Commands companion) on the board model of
// tests/FakeIntelSklBoard.hpp with the video command streamer of tests/FakeIntelSklMedia.hpp.
//
// A VDEnc model plays the engine, written from the document: for every batch it checks the command order of 3.1 step 3 without BRC
// (and that no HuC or conditional batch end is in it), each command's length against the Commands companion (with the two lengths
// the companion gets wrong noted below), the pipe mode (AVC, encode, VDEnc), the three MFX surfaces (ids 0, 4, 5) and the VDEnc ones,
// every address mapped and large enough for what the surface states say, the source the same in the MFX and VDEnc buffer states, the
// reference of a P picture the reconstruction of the picture before it (in the MFX frame store the reference list names and the VDEnc
// forward reference), the picture state (size, type, quantiser) and the slice state agreeing, and the inserted headers. Then it encodes:
// a real H.264 access unit made of the inserted headers (SPS and PPS as they are, the slice header with the engine's emulation prevention
// past the skipped bytes) and slice data of its own (I_PCM macroblocks; in a P slice each macroblock equal to the reference is skipped),
// written at the PAK-BSE address with its size in MFC_BITSTREAM_BYTECOUNT_FRAME, and the reconstruction written into the reconstruction
// surface. The packets the session gives out are decoded by the CPU H.264 decoder, and every picture must equal the model's
// reconstruction: so the headers, the frame numbers, the references and the read-back are all right. This does not show that the real
// engine encodes anything.
//
// Companion lengths: VDENC_PIPE_BUF_ADDR_STATE is listed with 38 dwords but its fields end at dword 36 (37 dwords, what the session
// sends); MFX_AVC_SLICE_STATE with 10 dwords but its fields end at dword 10 (11). MFX_PIPE_BUF_ADDR_STATE must be the 65 dwords the
// companion gives.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAvcEncode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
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

// ---------------------------------------------------------------- bits, tiles

struct BitWriter {
  std::vector<uint8_t> bytes;
  uint32_t bit = 0;   // bits used in the last byte (0: none)
  void put(uint32_t value, uint32_t n) {
    for (uint32_t i = n; i-- > 0;) {
      if (bit == 0) bytes.push_back(0);
      if ((value >> i) & 1) bytes.back() |= uint8_t(0x80u >> bit);
      bit = (bit + 1) & 7;
    }
  }
  void ue(uint32_t v) {
    const uint32_t x = v + 1;
    uint32_t len = 0;
    while ((x >> len) > 1) ++len;
    put(0, len);
    put(x, len + 1);
  }
  void align_zero() {
    while (bit != 0) put(0, 1);
  }
  uint64_t bits() const { return bytes.size() * 8 - (bit == 0 ? 0 : 8 - bit); }
};

// 7.4.1: an emulation prevention byte after two zeros before any byte 0..3, from `from` on.
std::vector<uint8_t> emulation_prevent(const std::vector<uint8_t>& in, size_t from) {
  std::vector<uint8_t> out(in.begin(), in.begin() + long(from));
  uint32_t zeros = 0;
  for (size_t i = from; i < in.size(); ++i) {
    if (zeros >= 2 && in[i] <= 3) {
      out.push_back(3);
      zeros = 0;
    }
    out.push_back(in[i]);
    zeros = in[i] == 0 ? zeros + 1 : 0;
  }
  return out;
}

// A Y-major tile (main document 11.2): 128 bytes x 32 rows, sixteen-byte columns of 32 rows each; tiles row after row across the pitch.
uint64_t ytile_offset(uint32_t pitch, uint32_t x, uint32_t y) {
  const uint64_t tile = uint64_t(y / 32) * (pitch / 128) + x / 128;
  return tile * 4096 + ((x % 128) / 16) * 512 + (y % 32) * 16 + x % 16;
}

// An NV12 surface as the commands describe it.
struct SurfaceState {
  bool set = false;
  uint32_t width = 0, height = 0, pitch = 0, cb_row = 0, format = 0;
  bool tiled = false, ymajor = false, interleaved = false;
  uint64_t bytes() const { return uint64_t(pitch) * (cb_row + (height + 1) / 2); }
};

// Planes of the coded size.
struct Planes {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
  bool operator==(const Planes& o) const { return width == o.width && height == o.height && y == o.y && u == o.u && v == o.v; }
};

Planes read_surface(const uint8_t* base, const SurfaceState& s) {
  Planes p;
  p.width = s.width;
  p.height = s.height;
  p.y.resize(size_t(s.width) * s.height);
  p.u.resize(size_t(s.width / 2) * (s.height / 2));
  p.v.resize(p.u.size());
  for (uint32_t y = 0; y < s.height; ++y)
    for (uint32_t x = 0; x < s.width; ++x) p.y[size_t(y) * s.width + x] = base[ytile_offset(s.pitch, x, y)];
  for (uint32_t y = 0; y < s.height / 2; ++y)
    for (uint32_t x = 0; x < s.width / 2; ++x) {
      p.u[size_t(y) * (s.width / 2) + x] = base[ytile_offset(s.pitch, 2 * x, s.cb_row + y)];
      p.v[size_t(y) * (s.width / 2) + x] = base[ytile_offset(s.pitch, 2 * x + 1, s.cb_row + y)];
    }
  return p;
}

void write_surface(uint8_t* base, const SurfaceState& s, const Planes& p) {
  for (uint32_t y = 0; y < s.height; ++y)
    for (uint32_t x = 0; x < s.width; ++x) base[ytile_offset(s.pitch, x, y)] = p.y[size_t(y) * s.width + x];
  for (uint32_t y = 0; y < s.height / 2; ++y)
    for (uint32_t x = 0; x < s.width / 2; ++x) {
      base[ytile_offset(s.pitch, 2 * x, s.cb_row + y)] = p.u[size_t(y) * (s.width / 2) + x];
      base[ytile_offset(s.pitch, 2 * x + 1, s.cb_row + y)] = p.v[size_t(y) * (s.width / 2) + x];
    }
}

uint64_t addr(const uint32_t* d, uint32_t at) { return (d[at] | (uint64_t(d[at + 1]) << 32)) & 0xFFFFFFFFFFC0ull; }

// ---------------------------------------------------------------- the VDEnc model

class VdencModel {
 public:
  VdencModel(FakeIntelSklMedia& engine, bool zero_byte_part) : engine_(engine), zero_byte_part_(zero_byte_part) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
    engine_.batch_end = [this](uint32_t base) { end(base); };
  }
  ~VdencModel() {
    engine_.media = nullptr;
    engine_.batch_end = nullptr;
  }

  const std::vector<std::string>& problems() const { return problems_; }
  std::vector<Planes> recon;          // the reconstruction of each picture (coded size)
  std::vector<Planes> sources;        // the source as the engine read it
  std::vector<bool> intra;            // per picture
  std::vector<uint32_t> qps;
  uint32_t pictures = 0, vcs1_pictures = 0, skipped = 0, pcm = 0;
  uint32_t report_bytes_over = 0;     // nonzero: the next picture reports this many bytes more than the buffer holds
  uint32_t width_mbs = 0, height_mbs = 0;

 private:
  void problem(const std::string& what) {
    if (problems_.size() < 20) problems_.push_back(what);
  }
  void begin_if_new() {
    if (!in_batch_) {
      in_batch_ = true;
      ops_.clear();
      inserts_.clear();
      for (SurfaceState& s : surfaces_) s = SurfaceState{};
      recon_address_ = source_address_ = vdenc_source_ = vdenc_reference_ = bse_ = bse_bound_ = 0;
      for (uint64_t& r : references_) r = 0;
      reference_store_ = -1;
      vdenc_type_ = slice_type_ = 99;
      vdenc_qp_ = slice_qp_ = 99;
      flushed_ = false;
    }
  }
  void length(const uint32_t* d, uint32_t n, uint32_t want, const char* name) {
    (void)d;
    if (n != want) problem(std::string(name) + " has " + std::to_string(n) + " dwords, not " + std::to_string(want));
  }
  bool mapped(uint64_t address, uint64_t bytes) { return address != 0 && engine_.gtt(address, bytes) != nullptr; }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    begin_if_new();
    base_ = base;
    const uint32_t op = d[0] >> 16;
    ops_.push_back(op);
    switch (op) {
      case 0x7000:   // MFX_PIPE_MODE_SELECT
        length(d, n, 5, "MFX_PIPE_MODE_SELECT");
        if ((d[1] & 0xF) != 2 || ((d[1] >> 4) & 1) != 1 || ((d[1] >> 13) & 1) != 1) problem("pipe mode not AVC VDEnc encode");
        if (((d[1] >> 9) & 1) != 1 || ((d[1] >> 8) & 1) != 0) problem("not the post-deblocking output");
        break;
      case 0x7001: {   // MFX_SURFACE_STATE
        length(d, n, 6, "MFX_SURFACE_STATE");
        const uint32_t id = d[1] & 0xF;
        if (id != 0 && id != 4 && id != 5) {
          problem("surface id " + std::to_string(id));
          break;
        }
        SurfaceState& s = surfaces_[id];
        s.set = true;
        s.width = ((d[2] >> 4) & 0x3FFF) + 1;
        s.height = (d[2] >> 18) + 1;
        s.ymajor = d[3] & 1;
        s.tiled = (d[3] >> 1) & 1;
        s.pitch = ((d[3] >> 3) & 0x1FFFF) + 1;
        s.interleaved = (d[3] >> 27) & 1;
        s.format = d[3] >> 28;
        s.cb_row = d[4] & 0x7FFF;
        if ((d[5] & 0xFFFF) != s.cb_row) problem("Cr offset not the Cb offset");
        if (!s.tiled || !s.ymajor || !s.interleaved || s.format != 4 || s.pitch % 128 != 0 || s.cb_row < s.height) problem("surface not Y-tiled NV12");
        break;
      }
      case 0x7002:   // MFX_PIPE_BUF_ADDR_STATE
        length(d, n, 65, "MFX_PIPE_BUF_ADDR_STATE");
        if (n < 52) break;
        if (addr(d, 1) != 0) problem("a pre-deblocking destination");
        recon_address_ = addr(d, 4);
        source_address_ = addr(d, 7);
        if (!mapped(addr(d, 13), uint64_t(width_mbs) * 64) || !mapped(addr(d, 16), uint64_t(width_mbs) * 256)) problem("row stores");
        for (uint32_t i = 0; i < 16; ++i) references_[i] = addr(d, 19 + 2 * i);
        break;
      case 0x7003:   // MFX_IND_OBJ_BASE_ADDR_STATE
        length(d, n, 26, "MFX_IND_OBJ_BASE_ADDR_STATE");
        if (n < 26) break;
        bse_ = addr(d, 21);
        bse_bound_ = addr(d, 24);
        if (addr(d, 1) != 0) problem("a decode bitstream object in an encode job");
        break;
      case 0x7004:   // MFX_BSP_BUF_BASE_ADDR_STATE
        length(d, n, 10, "MFX_BSP_BUF_BASE_ADDR_STATE");
        if (!mapped(addr(d, 1), uint64_t(width_mbs) * 128)) problem("BSD/MPC row store");
        break;
      case 0x7080:   // VDENC_PIPE_MODE_SELECT
        length(d, n, 2, "VDENC_PIPE_MODE_SELECT");
        if ((d[1] & 0xF) != 2) problem("VDEnc standard not AVC");
        break;
      case 0x7081: case 0x7082: case 0x7083: {   // VDENC_SRC / REF / DS_REF_SURFACE_STATE
        length(d, n, 6, "VDENC surface state");
        if (n < 6) break;
        const uint32_t w = ((d[2] >> 4) & 0x3FFF) + 1, h = (d[2] >> 18) + 1;
        const SurfaceState& full = surfaces_[op == 0x7083 ? 5 : 4];
        if (!full.set || w != full.width || h != full.height || (((d[3] >> 3) & 0x1FFFF) + 1) != full.pitch || (d[3] >> 28) != 4 ||
            (d[3] & 3) != 3)
          problem("VDEnc surface state differs from the MFX one");
        break;
      }
      case 0x7084:   // VDENC_PIPE_BUF_ADDR_STATE
        length(d, n, 37, "VDENC_PIPE_BUF_ADDR_STATE");
        if (n < 37) break;
        vdenc_source_ = addr(d, 10);
        vdenc_reference_ = addr(d, 22);
        vdenc_ds_reference_ = addr(d, 1);
        if (!mapped(addr(d, 16), uint64_t(width_mbs) * 64)) problem("VDEnc row store");
        if ((d[12] & 0x7F) == 0) problem("VDEnc source MOCS zero");
        break;
      case 0x7086: length(d, n, 61, "VDENC_CONST_QPT_STATE"); break;
      case 0x7100:   // MFX_AVC_IMG_STATE
        length(d, n, 21, "MFX_AVC_IMG_STATE");
        if ((d[2] & 0xFF) + 1 != width_mbs || ((d[2] >> 16) & 0xFF) + 1 != height_mbs || (d[1] & 0xFFFF) != std::min(width_mbs * height_mbs, 0xFFFFu))
          problem("AVC picture size");
        if (((d[3] >> 8) & 3) != 0 || ((d[4] >> 2) & 1) != 1) problem("not a progressive frame");
        break;
      case 0x7085:   // VDENC_IMG_STATE
        length(d, n, 35, "VDENC_IMG_STATE");
        if (n < 35) break;
        vdenc_type_ = (d[5] >> 29) & 3;
        vdenc_qp_ = d[14] & 0xFF;
        if ((d[3] >> 16) != width_mbs || (d[5] & 0xFFFF) + 1 != height_mbs) problem("VDEnc picture size");
        break;
      case 0x7007: length(d, n, 18, "MFX_QM_STATE"); break;
      case 0x7008: length(d, n, 34, "MFX_FQM_STATE"); break;
      case 0x7104:   // MFX_AVC_REF_IDX_STATE
        length(d, n, 10, "MFX_AVC_REF_IDX_STATE");
        if (n < 10) break;
        if ((d[1] & 1) != 0) problem("list 1 in a P slice");
        reference_store_ = int((d[2] >> 1) & 0xF);
        if ((d[2] & 0x80) || (((d[2] >> 8) & 0xFF) != 0x80)) problem("reference list not one entry");
        break;
      case 0x7103:   // MFX_AVC_SLICE_STATE
        length(d, n, 11, "MFX_AVC_SLICE_STATE");
        if (n < 7) break;
        slice_type_ = d[1] & 0xF;
        slice_qp_ = (d[3] >> 16) & 0x3F;
        if (((d[5] >> 16) & 0xFF) != height_mbs || ((d[6] >> 19) & 1) != 1) problem("the slice is not the whole picture");
        if (((d[2] >> 16) & 0x3F) != (slice_type_ == 0 ? 1u : 0u)) problem("list 0 size");
        if (((d[6] >> 17) & 1) != 1 || ((d[6] >> 13) & 1) != 1) problem("header insertion or emulation prevention off");
        break;
      case 0x7048: {   // MFX_PAK_INSERT_OBJECT
        if (n < 3) {
          problem("empty insert");
          break;
        }
        Insert in;
        const uint32_t last_bits = (d[1] >> 8) & 0x3F;
        in.emulation = (d[1] >> 3) & 1;
        in.skip = (d[1] >> 4) & 0xF;
        in.last = (d[1] >> 2) & 1;
        in.slice_header = (d[1] >> 14) & 1;
        in.bits = (n - 3) * 32 + (last_bits == 0 ? 32 : last_bits);
        for (uint32_t i = 2; i < n; ++i)
          for (uint32_t k = 0; k < 4; ++k) in.bytes.push_back(uint8_t(d[i] >> (8 * k)));
        in.bytes.resize((in.bits + 7) / 8);
        inserts_.push_back(in);
        break;
      }
      case 0x7087: length(d, n, 4, "VDENC_WALKER_STATE"); if (n >= 3 && ((d[2] & 0x3FF) != height_mbs || (d[1] & 0x1FF01FF) != 0)) problem("walker"); break;
      case 0x7780:   // VD_PIPELINE_FLUSH
        length(d, n, 2, "VD_PIPELINE_FLUSH");
        if (((d[1] >> 1) & 1) != 1 || ((d[1] >> 17) & 1) != 1) problem("flush does not wait for VDEnc");
        encode();
        flushed_ = true;
        break;
      default: problem("unexpected command " + std::to_string(op));
    }
  }

  struct Insert {
    std::vector<uint8_t> bytes;
    uint32_t bits = 0, skip = 0;
    bool emulation = false, last = false, slice_header = false;
  };

  void check_order() {
    const bool p = slice_type_ == 0;
    std::vector<uint32_t> want = {0x7000, 0x7001, 0x7001, 0x7001, 0x7002, 0x7003, 0x7004, 0x7080, 0x7081, 0x7082, 0x7083, 0x7084, 0x7086, 0x7100, 0x7085,
                                  0x7007, 0x7007, 0x7007, 0x7007, 0x7008, 0x7008, 0x7008, 0x7008};
    if (p) want.push_back(0x7104);
    want.push_back(0x7103);
    for (size_t i = 0; i < inserts_.size(); ++i) want.push_back(0x7048);
    want.push_back(0x7087);
    want.push_back(0x7780);
    if (ops_ != want) problem("command order of Media 3.1");
    if (!surfaces_[0].set || !surfaces_[4].set || !surfaces_[5].set) problem("the three MFX surfaces");
  }

  void encode() {
    check_order();
    const SurfaceState& rs = surfaces_[0];
    const SurfaceState& ss = surfaces_[4];
    const SurfaceState& ds = surfaces_[5];
    if (rs.width != width_mbs * 16 || rs.height != height_mbs * 16 || ss.width != rs.width || ss.height != rs.height) problem("surface sizes");
    if (ds.width < rs.width / 4 || ds.height < rs.height / 4) problem("down-scaled surface too small");
    if (source_address_ != vdenc_source_) problem("MFX and VDEnc sources differ");
    const bool p = slice_type_ == 0;
    if (slice_type_ != (p ? 0u : 2u) || vdenc_type_ != (p ? 1u : 0u)) problem("picture and slice types differ");
    if (vdenc_qp_ != slice_qp_) problem("picture and slice quantisers differ");
    qps.push_back(slice_qp_);
    uint8_t* recon_bytes = engine_.gtt(recon_address_, rs.bytes());
    uint8_t* source = engine_.gtt(source_address_, ss.bytes());
    if (!recon_bytes || !source || recon_address_ == source_address_) {
      problem("source or reconstruction not mapped");
      return;
    }
    Planes reference;
    if (p) {
      const uint64_t ref = reference_store_ >= 0 ? references_[reference_store_] : 0;
      if (ref == 0 || ref != vdenc_reference_ || ref == recon_address_) problem("the reference differs between MFX and VDEnc");
      if (ref != previous_recon_) problem("the reference is not the last reconstruction");
      if (vdenc_ds_reference_ == 0 || vdenc_ds_reference_ == ref) problem("down-scaled reference");
      const uint8_t* rp = engine_.gtt(ref, rs.bytes());
      if (!rp) {
        problem("reference unmapped");
        return;
      }
      reference = read_surface(rp, rs);
    }
    const Planes src = read_surface(source, ss);
    sources.push_back(src);

    // The inserted headers: SPS and PPS on an IDR picture, the zero byte on the per-slice parts in front of a lone slice header.
    std::vector<uint8_t> out;
    if (inserts_.empty() || !inserts_.back().slice_header || !inserts_.back().last || !inserts_.back().emulation || inserts_.back().skip != 4) {
      problem("the slice header is not the last insert");
      return;
    }
    for (size_t i = 0; i + 1 < inserts_.size(); ++i) {
      const Insert& in = inserts_[i];
      if (in.emulation || in.bits % 8 != 0 || in.last || in.slice_header) problem("a header insert's flags");
      out.insert(out.end(), in.bytes.begin(), in.bytes.end());
    }
    const size_t lone = p ? 1 : 3;
    if (inserts_.size() != lone + (p && zero_byte_part_ ? 1 : 0)) problem("the number of inserted headers");
    if (p && zero_byte_part_ && (inserts_[0].bits != 8 || inserts_[0].bytes[0] != 0)) problem("the zero byte of 3.1");
    // The slice NAL unit: the header bits, then slice data.
    const Insert& sh = inserts_.back();
    BitWriter bw;
    for (uint32_t i = 0; i < sh.bits; ++i) bw.put((sh.bytes[i / 8] >> (7 - i % 8)) & 1, 1);
    Planes rec = p ? reference : src;
    uint32_t run = 0;
    const uint32_t w = rs.width;
    for (uint32_t my = 0; my < height_mbs; ++my)
      for (uint32_t mx = 0; mx < width_mbs; ++mx) {
        bool same = p;
        for (uint32_t y = 0; same && y < 16; ++y)
          for (uint32_t x = 0; x < 16; ++x) same = same && src.y[size_t(my * 16 + y) * w + mx * 16 + x] == reference.y[size_t(my * 16 + y) * w + mx * 16 + x];
        for (uint32_t y = 0; same && y < 8; ++y)
          for (uint32_t x = 0; x < 8; ++x) {
            const size_t at = size_t(my * 8 + y) * (w / 2) + mx * 8 + x;
            same = same && src.u[at] == reference.u[at] && src.v[at] == reference.v[at];
          }
        if (same) {
          ++run;
          ++skipped;
          continue;
        }
        if (p) {
          bw.ue(run);
          run = 0;
          bw.ue(30);   // I_PCM in a P slice (Table 7-13: 5 + 25)
        } else {
          bw.ue(25);   // I_PCM
        }
        bw.align_zero();
        for (uint32_t y = 0; y < 16; ++y)
          for (uint32_t x = 0; x < 16; ++x) {
            const size_t at = size_t(my * 16 + y) * w + mx * 16 + x;
            bw.put(src.y[at], 8);
            rec.y[at] = src.y[at];
          }
        for (int plane = 0; plane < 2; ++plane)
          for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
              const size_t at = size_t(my * 8 + y) * (w / 2) + mx * 8 + x;
              bw.put(plane ? src.v[at] : src.u[at], 8);
              (plane ? rec.v : rec.u)[at] = plane ? src.v[at] : src.u[at];
            }
        ++pcm;
      }
    if (run) bw.ue(run);
    bw.put(1, 1);   // rbsp_slice_trailing_bits
    bw.align_zero();
    const std::vector<uint8_t> nal = emulation_prevent(bw.bytes, sh.skip);
    out.insert(out.end(), nal.begin(), nal.end());
    if (report_bytes_over) {
      registers_bytes(uint32_t(bse_bound_ - bse_) + report_bytes_over);
      report_bytes_over = 0;
      previous_recon_ = recon_address_;
      ++pictures;
      return;
    }
    uint8_t* bitstream = engine_.gtt(bse_, out.size());
    if (!bitstream || bse_bound_ < bse_ + out.size()) {
      problem("bitstream buffer too small or unmapped");
      return;
    }
    memcpy(bitstream, out.data(), out.size());
    registers_bytes(uint32_t(out.size()));
    write_surface(recon_bytes, rs, rec);
    recon.push_back(rec);
    intra.push_back(!p);
    previous_recon_ = recon_address_;
    ++pictures;
    if (base_ == kVcs1Base) ++vcs1_pictures;
  }
  void registers_bytes(uint32_t bytes) {
    const uint32_t delta = base_ == kVcs1Base ? kSecondVdboxDelta : 0;
    engine_.registers[kMfcBitstreamByteCountFrame + delta] = bytes;
    engine_.registers[kMfcBitstreamSeBitCountFrame + delta] = bytes * 8;
    engine_.registers[kMfcImageStatusCtrl + delta] = 0;
    engine_.registers[kMfcAvcNumSlices + delta] = 1;
  }
  void end(uint32_t base) {
    if (!in_batch_) {
      problem("a video batch without commands");
      return;
    }
    if (!flushed_) problem("no VD_PIPELINE_FLUSH");
    (void)base;
    in_batch_ = false;
  }

  FakeIntelSklMedia& engine_;
  bool zero_byte_part_;
  std::vector<std::string> problems_;
  bool in_batch_ = false, flushed_ = false;
  uint32_t base_ = 0;
  std::vector<uint32_t> ops_;
  std::vector<Insert> inserts_;
  SurfaceState surfaces_[6];
  uint64_t recon_address_ = 0, source_address_ = 0, vdenc_source_ = 0, vdenc_reference_ = 0, vdenc_ds_reference_ = 0, bse_ = 0, bse_bound_ = 0;
  uint64_t references_[16] = {};
  uint64_t previous_recon_ = 0;
  int reference_store_ = -1;
  uint32_t vdenc_type_ = 99, slice_type_ = 99, vdenc_qp_ = 99, slice_qp_ = 99;
};

void report(const VdencModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  VDEnc model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

EncoderConfig avc_config(uint32_t w, uint32_t h, PixelFormat input = PixelFormat::I420, uint32_t interval = 8, uint32_t quality = 75) {
  EncoderConfig c;
  c.codec = VideoCodec::H264;
  c.width = w;
  c.height = h;
  c.input = input;
  c.keyframe_interval = interval;
  c.quality = quality;
  return c;
}

// The test pictures: a static gradient, a box moving eight samples a picture and a small noisy patch that changes every fourth picture.
void make_frame(VideoFrameBuffer& out, uint32_t w, uint32_t h, PixelFormat format, uint32_t index) {
  out.allocate({w, h, format});
  const uint32_t bx = (index * 8) % (w > 24 ? w - 24 : 1), by = h / 3;
  auto in_box = [&](uint32_t x, uint32_t y) { return x >= bx && x < bx + 24 && y >= by && y < by + 24; };
  auto luma = [&](uint32_t x, uint32_t y) -> uint8_t {
    if (in_box(x, y)) return 235;
    if (x < 16 && y < 16) return uint8_t((x * 37 + y * 11 + (index / 4) * 53) & 0xFF);
    return uint8_t((x + 2 * y) & 0xFF);
  };
  if (format == PixelFormat::Bgra8888) {
    const ByteView p = out.plane(0);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        const uint8_t l = luma(x, y);
        uint8_t* px = &p[(size_t(y) * w + x) * 4];
        px[0] = uint8_t(l / 2 + 40);
        px[1] = l;
        px[2] = uint8_t(255 - l / 3);
        px[3] = 255;
      }
    return;
  }
  const ByteView yp = out.plane(0);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) yp[size_t(y) * w + x] = luma(x, y);
  const uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
  if (format == PixelFormat::I420) {
    const ByteView u = out.plane(1), v = out.plane(2);
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        u[size_t(y) * cw + x] = in_box(2 * x, 2 * y) ? 90 : uint8_t(64 + (x * 3) % 128);
        v[size_t(y) * cw + x] = uint8_t(200 - (y * 5) % 100);
      }
  } else {
    const ByteView uv = out.plane(1);
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        uv[size_t(y) * cw * 2 + 2 * x] = in_box(2 * x, 2 * y) ? 90 : uint8_t(64 + (x * 3) % 128);
        uv[size_t(y) * cw * 2 + 2 * x + 1] = uint8_t(200 - (y * 5) % 100);
      }
  }
}

// The decoded pictures, cropped, as planes.
struct Decoded {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
  bool limited = false;
};

bool same_cropped(const Decoded& d, const Planes& p) {
  if (d.width > p.width || d.height > p.height) return false;
  for (uint32_t y = 0; y < d.height; ++y)
    for (uint32_t x = 0; x < d.width; ++x)
      if (d.y[size_t(y) * d.width + x] != p.y[size_t(y) * p.width + x]) return false;
  const uint32_t cw = (d.width + 1) / 2, ch = (d.height + 1) / 2;
  for (uint32_t y = 0; y < ch; ++y)
    for (uint32_t x = 0; x < cw; ++x)
      if (d.u[size_t(y) * cw + x] != p.u[size_t(y) * (p.width / 2) + x] || d.v[size_t(y) * cw + x] != p.v[size_t(y) * (p.width / 2) + x]) return false;
  return true;
}

void collect(H264Decoder& cpu, std::vector<Decoded>* out) {
  VideoFrame f;
  while (cpu.receive(&f)) {
    Decoded d;
    d.width = f.format.width;
    d.height = f.format.height;
    d.limited = f.limited_range;
    const uint32_t cw = (d.width + 1) / 2, ch = (d.height + 1) / 2;
    for (uint32_t y = 0; y < d.height; ++y) d.y.insert(d.y.end(), f.plane[0] + size_t(y) * f.stride[0], f.plane[0] + size_t(y) * f.stride[0] + d.width);
    for (uint32_t y = 0; y < ch; ++y) {
      d.u.insert(d.u.end(), f.plane[1] + size_t(y) * f.stride[1], f.plane[1] + size_t(y) * f.stride[1] + cw);
      d.v.insert(d.v.end(), f.plane[2] + size_t(y) * f.stride[2], f.plane[2] + size_t(y) * f.stride[2] + cw);
    }
    out->push_back(d);
  }
}

bool source_converted(const Planes& s, const VideoFrameBuffer& in, uint32_t w, uint32_t h, allocators::IAllocator& a) {
  // The engine's source is limited-range BT.601 4:2:0 (IntelTiling): the full-range samples scaled to 16..235 and 16..240, give or take
  // one for rounding.
  VideoFrameBuffer i420(a);
  if (!i420.allocate({w, h, PixelFormat::I420}) || !convert_frame(in.frame(), i420)) return false;
  const ConstByteView y = i420.plane(0), u = i420.plane(1);
  for (uint32_t r = 0; r < h; ++r)
    for (uint32_t x = 0; x < w; ++x) {
      const int want = 16 + (int(y[size_t(r) * w + x]) * 219 + 127) / 255, got = s.y[size_t(r) * s.width + x];
      if (got - want > 1 || want - got > 1) return false;
    }
  const uint32_t cw = (w + 1) / 2;
  for (uint32_t r = 0; r < h / 2; ++r)
    for (uint32_t x = 0; x < w / 2; ++x) {
      const int want = 16 + (int(u[size_t(r) * cw + x]) * 224 + 127) / 255, got = s.u[size_t(r) * (s.width / 2) + x];
      if (got - want > 1 || want - got > 1) return false;
    }
  return true;
}

bool encode_one(IVideoEncoder& e, const VideoFrameBuffer& frame, int64_t pts, std::vector<uint8_t>* packet, bool* key) {
  if (e.submit(frame.frame(pts)) != SubmitResult::Accepted) return false;
  VideoPacket p;
  if (!e.receive(&p) || p.pts_us != pts) return false;
  packet->assign(p.data.data(), p.data.data() + p.data.size());
  *key = p.keyframe;
  return !e.receive(&p);
}

IntelSklAvcEncoder* as_avc(IVideoEncoder* e) { return static_cast<IntelSklAvcEncoder*>(e); }

// ---------------------------------------------------------------- helpers

void test_helpers() {
  CHECK(avc_encode_qp(75) == 24 && avc_encode_qp(1) == 51 && avc_encode_qp(0) == 51 && avc_encode_qp(100) == 15 && avc_encode_qp(500) == 15);
  CHECK(avc_encode_level(11, 9, 15) == 10);           // QCIF at 15
  CHECK(avc_encode_level(11, 9, 30) == 11);
  CHECK(avc_encode_level(22, 18, 30) == 13);          // CIF at 30 (11880 macroblocks a second)
  CHECK(avc_encode_level(22, 18, 31) == 21);
  CHECK(avc_encode_level(80, 45, 30) == 31);          // 1280 x 720
  CHECK(avc_encode_level(120, 68, 30) == 40);         // 1920 x 1088
  CHECK(avc_encode_level(120, 68, 60) == 42);
  CHECK(avc_encode_level(240, 135, 30) == 51);        // 3840 x 2160
  CHECK(avc_encode_level(256, 256, 30) == 60);        // 4096 x 4096
  CHECK(avc_encode_level(256, 256, 1000) == 0);
  CHECK(avc_encode_level(0, 4, 30) == 0);
  CHECK(avc_encode_level(1, 99, 15) == 22);           // a tall strip: 99 macroblocks, but taller than sqrt(8 x MaxFS) below level 2.2
  IntelSklIdentity id;
  const struct { uint16_t device; bool zero; } parts[] = {{0x1912, false}, {0x1926, false}, {0x5A84, false}, {0x5912, true}, {0x591E, true}, {0x3E92, true},
                                                         {0x9BC5, true}, {0x3185, true}};
  for (const auto& part : parts) CHECK(identify(part.device, 0, &id) && avc_encode_zero_byte(id) == part.zero);

  // avc_vdenc_job: MFX_PIPE_BUF_ADDR_STATE cut from 68 to 65 dwords, the rest unchanged.
  std::vector<uint32_t> pic = {0x13000002u, 1, 2, 3};   // MI_FLUSH_DW
  pic.push_back(0x70000003u);
  for (int i = 0; i < 4; ++i) pic.push_back(10 + i);
  pic.push_back(0x70020000u | 66u);
  for (uint32_t i = 1; i < 68; ++i) pic.push_back(i < 65 ? 100 + i : 0);
  pic.push_back(0x71000013u);
  for (int i = 0; i < 20; ++i) pic.push_back(7);
  const std::vector<uint32_t> slice = {0x77800000u, 0x22};
  std::vector<uint32_t> out(200, 0xDEAD);
  uint64_t n = 0;
  CHECK(avc_vdenc_job(ArrayView<const uint32_t>(pic.data(), pic.size()), ArrayView<const uint32_t>(slice.data(), slice.size()),
                      ArrayView<uint32_t>(out.data(), out.size()), &n));
  CHECK(n == 4 + 5 + 65 + 21 + 2);
  CHECK(out[9] == (0x70020000u | 63u) && out[10] == 101 && out[9 + 64] == 164 && out[9 + 65] == 0x71000013u && out[n - 1] == 0x22 && out[n] == 0xDEAD);
  // Every output too small: refused, nothing past it.
  for (uint64_t size = 0; size < n; ++size) {
    std::vector<uint32_t> small(size + 1, 0xBEEF);
    uint64_t m = 0;
    CHECK(!avc_vdenc_job(ArrayView<const uint32_t>(pic.data(), pic.size()), ArrayView<const uint32_t>(slice.data(), slice.size()),
                         ArrayView<uint32_t>(small.data(), size), &m));
    CHECK(small[size] == 0xBEEF);
  }
  // A dropped dword that is not zero; a command past the input; an unknown command type.
  std::vector<uint32_t> bad = pic;
  bad[9 + 66] = 5;
  CHECK(!avc_vdenc_job(ArrayView<const uint32_t>(bad.data(), bad.size()), ArrayView<const uint32_t>(), ArrayView<uint32_t>(out.data(), out.size()), &n));
  for (uint64_t cut = 1; cut < pic.size(); ++cut) {
    uint64_t m = 0;
    const bool whole = cut == 4 || cut == 9 || cut == 9 + 68;
    CHECK(avc_vdenc_job(ArrayView<const uint32_t>(pic.data(), cut), ArrayView<const uint32_t>(), ArrayView<uint32_t>(out.data(), out.size()), &m) == whole);
  }
  const uint32_t render[] = {0x7A000004u, 0, 0, 0, 0, 0};
  CHECK(!avc_vdenc_job(ArrayView<const uint32_t>(render, 6), ArrayView<const uint32_t>(), ArrayView<uint32_t>(out.data(), out.size()), &n));
  // A shorter (Gen9) pipe buffer command passes unchanged.
  std::vector<uint32_t> short_form = {0x70020000u | 63u};
  for (uint32_t i = 1; i < 65; ++i) short_form.push_back(i);
  CHECK(avc_vdenc_job(ArrayView<const uint32_t>(short_form.data(), short_form.size()), ArrayView<const uint32_t>(), ArrayView<uint32_t>(out.data(), out.size()), &n) &&
        n == 65 && out[64] == 64);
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
  CHECK(device->can_encode(VideoCodec::H264) && !device->can_encode(VideoCodec::Mpeg2) && !device->can_encode(VideoCodec::Mjpeg));
  CHECK(strstr(device->engine_summary(), "H.264 encode") != nullptr);
  CHECK(device->create_encoder(avc_config(64, 48)));
  CHECK(device->create_encoder(avc_config(4096, 4096)));
  CHECK(device->create_encoder(avc_config(16, 16, PixelFormat::Nv12)));
  CHECK(device->create_encoder(avc_config(32, 32, PixelFormat::Bgra8888)));
  CHECK(!device->create_encoder(avc_config(4112, 64)));
  CHECK(!device->create_encoder(avc_config(64, 4098)));
  CHECK(!device->create_encoder(avc_config(8, 64)));
  CHECK(!device->create_encoder(avc_config(65, 64)));
  CHECK(!device->create_encoder(avc_config(64, 33)));
  EncoderConfig c = avc_config(64, 64);
  c.codec = VideoCodec::Hevc;
  CHECK(!device->create_encoder(c));
  c = avc_config(64, 64);
  c.fps_denominator = 0;
  CHECK(!device->create_encoder(c));
  c = avc_config(4096, 4096);
  c.fps_numerator = 1000;
  CHECK(!device->create_encoder(c));   // no level takes 65536 macroblocks at 1000 pictures a second
  {
    UniquePointer<IVideoEncoder> e = device->create_encoder(avc_config(1920, 1080));
    CHECK(e && as_avc(e.get())->level_idc() == 40 && as_avc(e.get())->quantiser() == 24 && e->codec() == VideoCodec::H264);
    CHECK(instance->video_unit()->live_sessions() == 1);
  }
  CHECK(instance->video_unit()->live_sessions() == 0 && engine.batches().empty());
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// ---------------------------------------------------------------- streams

struct StreamResult {
  uint32_t pictures = 0, keyframes = 0;
};

// `count` pictures through the engine on `device_id`, the packets decoded by the CPU decoder and compared with the model's pictures.
void test_stream(uint16_t device_id, uint32_t w, uint32_t h, PixelFormat input, uint32_t interval, uint32_t quality, uint32_t count) {
  FakeIntelSklBoard board(device_id, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklIdentity id;
  CHECK(identify(device_id, 0, &id));
  const bool zero = avc_encode_zero_byte(id);
  VdencModel model(engine, zero);
  model.width_mbs = (w + 15) / 16;
  model.height_mbs = (h + 15) / 16;
  H264Decoder cpu(board.arena());
  std::vector<Decoded> decoded;
  uint32_t keys = 0;
  {
    UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(w, h, input, interval, quality));
    CHECK(e);
    if (!e) return;
    IntelSklAvcEncoder* enc = as_avc(e.get());
    VideoFrameBuffer frame(board.arena());
    for (uint32_t i = 0; i < count; ++i) {
      make_frame(frame, w, h, input, i);
      std::vector<uint8_t> packet;
      bool key = false;
      const bool ok = encode_one(*e, frame, 1000 * i, &packet, &key);
      CHECK(ok);
      if (!ok) break;
      const bool want_key = i % (interval < 1 ? 1 : interval) == 0;
      CHECK(key == want_key);
      keys += key;
      // Annex B: an IDR access unit starts with its SPS; a P one with the slice (after the zero byte on the per-slice parts).
      const uint8_t sps[5] = {0, 0, 0, 1, 0x67};
      const uint8_t slice_zero[5] = {0, 0, 0, 0, 1};
      if (key) CHECK(packet.size() > 5 && memcmp(packet.data(), sps, 5) == 0);
      else if (zero) CHECK(packet.size() > 5 && memcmp(packet.data(), slice_zero, 5) == 0);
      else CHECK(packet.size() > 5 && memcmp(packet.data(), sps, 4) == 0 && (packet[4] & 0x1F) == 1);
      CHECK(enc->last_status().encoded_bytes == packet.size() && enc->last_status().slices == 1 && enc->last_status().se_bits == packet.size() * 8);
      CHECK(model.sources.size() == i + 1 && source_converted(model.sources.back(), frame, w, h, board.arena()));
      CHECK(cpu.decode(ConstByteView(packet.data(), packet.size()), 1000 * i));
      collect(cpu, &decoded);
    }
    cpu.flush();
    collect(cpu, &decoded);
    CHECK(enc->pictures_encoded() == count && enc->pictures_failed() == 0 && e->statistics().frames == count && e->statistics().packets == count &&
          e->statistics().errors == 0);
    CHECK(enc->quantiser() == avc_encode_qp(quality) && enc->engine() == Engine::Vcs0);
  }
  CHECK(decoded.size() == count && model.recon.size() == count);
  bool all = decoded.size() == count && model.recon.size() == count;
  for (uint32_t i = 0; all && i < count; ++i) {
    const bool same = decoded[i].width == w && decoded[i].height == h && same_cropped(decoded[i], model.recon[i]);
    if (!same) printf("  picture %u differs from the model's\n", i);
    all = all && same && decoded[i].limited;
  }
  CHECK(all);
  for (uint32_t q : model.qps) CHECK(q == avc_encode_qp(quality));
  CHECK(model.skipped > 0 || count == 1 || interval == 1);
  printf("  %04X %ux%u %s: %u pictures (%u keyframes), %u PCM and %u skipped macroblocks\n", device_id, w, h,
         input == PixelFormat::I420 ? "I420" : input == PixelFormat::Nv12 ? "NV12" : "BGRA", count, keys, model.pcm, model.skipped);
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// Two sessions on SKL GT3: the second on VCS1, its status read from the second VDBox's registers.
void test_vcs1() {
  FakeIntelSklBoard board(0x1926, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  VdencModel model(engine, false);
  model.width_mbs = 4;
  model.height_mbs = 3;
  {
    UniquePointer<IVideoEncoder> a = instance->video_codec()->create_encoder(avc_config(64, 48));
    UniquePointer<IVideoEncoder> b = instance->video_codec()->create_encoder(avc_config(64, 48));
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(as_avc(a.get())->engine() == Engine::Vcs0 && as_avc(b.get())->engine() == Engine::Vcs1);
    VideoFrameBuffer frame(board.arena());
    H264Decoder cpu(board.arena());
    std::vector<Decoded> decoded;
    for (uint32_t i = 0; i < 3; ++i) {
      make_frame(frame, 64, 48, PixelFormat::I420, i);
      std::vector<uint8_t> packet;
      bool key = false;
      CHECK(encode_one(*b, frame, i, &packet, &key));
      CHECK(as_avc(b.get())->last_status().encoded_bytes == packet.size());
      CHECK(cpu.decode(ConstByteView(packet.data(), packet.size()), i));
      collect(cpu, &decoded);
    }
    cpu.flush();
    collect(cpu, &decoded);
    CHECK(model.vcs1_pictures == 3 && decoded.size() == 3);
    for (size_t i = 0; i < decoded.size() && i < model.recon.size(); ++i) CHECK(same_cropped(decoded[i], model.recon[i]));
    bool on_vcs1 = !engine.batches().empty();
    for (const FakeIntelSklMedia::Batch& batch : engine.batches()) on_vcs1 = on_vcs1 && batch.base == kVcs1Base;
    CHECK(on_vcs1);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// What submit() refuses: a picture while one is still to be received (Full), a picture of another size or format, a session not
// prepared; and a byte count beyond the bitstream buffer (the picture refused, the next an IDR picture).
void test_refusals() {
  FakeIntelSklBoard board(0x5912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  VdencModel model(engine, true);
  model.width_mbs = 4;
  model.height_mbs = 2;
  {
    UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(64, 32, PixelFormat::I420, 30));
    CHECK(e);
    if (!e) return;
    VideoFrameBuffer frame(board.arena()), other(board.arena());
    make_frame(frame, 64, 32, PixelFormat::I420, 0);
    CHECK(e->submit(frame.frame(0)) == SubmitResult::Accepted);
    CHECK(e->submit(frame.frame(1)) == SubmitResult::Full);
    VideoPacket p;
    CHECK(e->receive(&p) && p.keyframe && !e->receive(&p));
    make_frame(other, 64, 48, PixelFormat::I420, 0);
    CHECK(e->submit(other.frame(2)) == SubmitResult::Invalid);
    make_frame(other, 64, 32, PixelFormat::Nv12, 0);
    CHECK(e->submit(other.frame(2)) == SubmitResult::Invalid);
    CHECK(e->statistics().errors == 2 && e->statistics().frames == 1);
    std::vector<uint8_t> packet;
    bool key = false;
    make_frame(frame, 64, 32, PixelFormat::I420, 1);
    CHECK(encode_one(*e, frame, 3, &packet, &key) && !key);
    // The engine reports more bytes than the buffer holds.
    model.report_bytes_over = 1;
    make_frame(frame, 64, 32, PixelFormat::I420, 2);
    CHECK(e->submit(frame.frame(4)) == SubmitResult::Invalid && !e->receive(&p));
    CHECK(as_avc(e.get())->pictures_failed() == 1);
    CHECK(encode_one(*e, frame, 5, &packet, &key) && key);
    make_frame(frame, 64, 32, PixelFormat::I420, 3);
    CHECK(encode_one(*e, frame, 6, &packet, &key) && !key);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// A picture that does not end: refused; the next one too, without a batch (the memory is still the engine's); after the GT reset an IDR
// picture on the engine.
void test_hang() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  VdencModel model(engine, false);
  model.width_mbs = 2;
  model.height_mbs = 2;
  {
    UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(32, 32, PixelFormat::I420, 30));
    CHECK(e);
    if (!e) return;
    IntelSklAvcEncoder* enc = as_avc(e.get());
    VideoFrameBuffer frame(board.arena());
    std::vector<uint8_t> packet;
    bool key = false;
    make_frame(frame, 32, 32, PixelFormat::I420, 0);
    CHECK(encode_one(*e, frame, 0, &packet, &key) && key);
    board.hang(kVcs0Base);
    CHECK(e->submit(frame.frame(1)) == SubmitResult::Invalid);
    CHECK(enc->pictures_failed() == 1 && enc->session().pictures_run() == 2);
    const size_t runs = engine.batches().size();
    CHECK(e->submit(frame.frame(2)) == SubmitResult::Invalid);
    CHECK(enc->pictures_failed() == 2 && enc->session().pictures_run() == 2 && engine.batches().size() == runs);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    H264Decoder cpu(board.arena());
    std::vector<Decoded> decoded;
    for (uint32_t i = 0; i < 2; ++i) {
      make_frame(frame, 32, 32, PixelFormat::I420, 3 + i);
      CHECK(encode_one(*e, frame, 3 + i, &packet, &key) && key == (i == 0));
      CHECK(cpu.decode(ConstByteView(packet.data(), packet.size()), i));
      collect(cpu, &decoded);
    }
    cpu.flush();
    collect(cpu, &decoded);
    CHECK(decoded.size() == 2 && model.recon.size() == 3);
    if (decoded.size() == 2 && model.recon.size() == 3) CHECK(same_cropped(decoded[0], model.recon[1]) && same_cropped(decoded[1], model.recon[2]));
    CHECK(e->statistics().errors == 2 && e->statistics().frames == 3);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_suspend_resume() {
  FakeIntelSklBoard board(0x3E92, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  VdencModel model(engine, true);
  model.width_mbs = 2;
  model.height_mbs = 2;
  {
    UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(32, 32, PixelFormat::I420, 30));
    CHECK(e);
    if (!e) return;
    VideoFrameBuffer frame(board.arena());
    std::vector<uint8_t> packet;
    bool key = false;
    make_frame(frame, 32, 32, PixelFormat::I420, 0);
    CHECK(encode_one(*e, frame, 0, &packet, &key) && key);
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    CHECK(e->submit(frame.frame(1)) == SubmitResult::Invalid && engine.batches().size() == runs);
    CHECK(instance->resume());
    make_frame(frame, 32, 32, PixelFormat::I420, 1);
    CHECK(encode_one(*e, frame, 2, &packet, &key) && key);   // a new group after the refused picture
    make_frame(frame, 32, 32, PixelFormat::I420, 2);
    CHECK(encode_one(*e, frame, 3, &packet, &key) && !key);
    CHECK(model.pictures == 3);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// The instance stopped under a live session: every later picture is refused and the session's memory is already back.
void test_stop_under_session() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  VdencModel model(engine, false);
  model.width_mbs = 2;
  model.height_mbs = 2;
  UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(32, 32));
  CHECK(e);
  if (!e) return;
  VideoFrameBuffer frame(board.arena());
  make_frame(frame, 32, 32, PixelFormat::I420, 0);
  std::vector<uint8_t> packet;
  bool key = false;
  CHECK(encode_one(*e, frame, 0, &packet, &key));
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  CHECK(e->submit(frame.frame(1)) == SubmitResult::Invalid && e->statistics().errors == 1);
  e.reset();
  report(model, engine);
}

// Device memory failing at each allocation of the first picture: that picture is refused, nothing leaks, and the next one is an IDR
// picture from the engine that the CPU decoder decodes to the model's picture.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 20; ++fail_at) {
    FakeIntelSklBoard board(0x1912, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    VdencModel model(engine, false);
    model.width_mbs = 3;
    model.height_mbs = 2;
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoEncoder> e = instance->video_codec()->create_encoder(avc_config(48, 32, PixelFormat::I420, 30));
      CHECK(e);
      if (!e) return;
      VideoFrameBuffer frame(board.arena());
      make_frame(frame, 48, 32, PixelFormat::I420, 0);
      board.arena().fail_after(fail_at, true);
      const SubmitResult first = e->submit(frame.frame(0));
      board.arena().clear_failures();
      VideoPacket p;
      if (first == SubmitResult::Accepted) CHECK(e->receive(&p));
      else CHECK(first == SubmitResult::Invalid && as_avc(e.get())->pictures_failed() == 1);
      make_frame(frame, 48, 32, PixelFormat::I420, 1);
      std::vector<uint8_t> packet;
      bool key = false;
      CHECK(encode_one(*e, frame, 1, &packet, &key) && key == (first != SubmitResult::Accepted));
      H264Decoder cpu(board.arena());
      std::vector<Decoded> decoded;
      if (key) {
        CHECK(cpu.decode(ConstByteView(packet.data(), packet.size()), 1));
        cpu.flush();
        collect(cpu, &decoded);
        CHECK(decoded.size() == 1 && !model.recon.empty() && same_cropped(decoded[0], model.recon.back()));
      }
    }
    CHECK(board.arena().live_device_allocations() == live);
    report(model, engine);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_helpers();
  test_device();
  test_stream(0x1912, 64, 48, PixelFormat::I420, 4, 75, 9);      // SKL GT2: per-frame VDEnc, no zero byte
  test_stream(0x5A84, 200, 120, PixelFormat::I420, 8, 90, 10);   // Broxton: cropped size
  test_stream(0x5912, 96, 64, PixelFormat::Nv12, 5, 60, 11);     // Kaby Lake: the zero byte
  test_stream(0x3E92, 80, 48, PixelFormat::Bgra8888, 3, 75, 7);  // Coffee Lake: BGRA input
  test_stream(0x3185, 48, 48, PixelFormat::I420, 1, 100, 4);     // Gemini Lake: every picture a keyframe
  test_stream(0x9BC5, 32, 32, PixelFormat::I420, 30, 70, 12);    // Comet Lake: a long group
  test_stream(0x1926, 320, 240, PixelFormat::I420, 6, 75, 6);    // SKL GT3 on VCS0
  test_vcs1();
  test_refusals();
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  if (g_failed) {
    printf("IntelSklAvcEncodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklAvcEncodeTest: all passed\n");
  return 0;
}
