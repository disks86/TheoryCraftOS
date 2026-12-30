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

// The H.264 sessions of the Gen7 unit (status file I2; Video companion sections 1 to 3), through the driver instance on the board
// model (tests/FakeIntelGen7Board.hpp) on Ivy Bridge, Bay Trail and Haswell (both command forms):
//
//  - a stand-in for the MFX engine (written from the Video and MediaCommands companions, not from the driver) runs every batch the
//    session puts on the video ring. It walks the batch in the session's PPGTT and checks the flush, PIPE_MODE_SELECT (AVC, VLD,
//    long format, the output that step 1 asks for), the Y-tiled NV12 surface, every buffer address (mapped, the sizes of section 2),
//    the QM states against the scaling lists in force, AVC_IMG_STATE's flags against the parameter sets, and per slice
//    AVC_DIRECTMODE_STATE, AVC_REF_IDX_STATE, AVC_WEIGHTOFFSET_STATE, AVC_SLICE_STATE and MFD_AVC_BSD_OBJECT against its own parse
//    of the slice bytes it finds in the bitstream buffer. Then it "decodes" the way a DXVA driver drives the CPU decoder: the
//    surfaces are the keys, the frame-store slots of PIPE_BUF_ADDR_STATE with the order counts of AVC_DIRECTMODE_STATE are the
//    references, and the reference lists the CPU decoder builds from them must be the AVC_REF_IDX_STATE lists entry for entry
//    (order count, parity, long-term bit). The decoded field or frame goes into the output surface, tiled (swizzled when the GT
//    swizzles). The session must then hand back exactly the frames the CPU decoder gives for the stream on its own;
//  - progressive CAVLC and CABAC streams with B pictures, scaling matrices, long-term references, weighted prediction, monochrome,
//    field pictures, MBAFF and both, on every chip and command form;
//  - frame-store slots stay with a reference while it is one; a gap in frame_num makes "non-existing" frames;
//  - failure paths: a hung batch (the picture is grey and counted, the heartbeat resets the engine, the stream decodes again after
//    reset()), a suspended engine, the instance stopping under an open session, every allocation of a session's first pictures
//    failing in turn (nothing left behind), bad avcC records and damaged packets.
//
// This does not show that the real engine decodes anything: the commands follow the Video companion, as far as it is known.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Core.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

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

// DW0 bits 31:16 of the commands (Video companion section 1: 3 << 29 | pipeline << 27 | opcode << 24 | A << 21 | B << 16).
constexpr uint32_t op(uint32_t pipeline, uint32_t opcode, uint32_t a, uint32_t b) { return (3u << 13) | (pipeline << 11) | (opcode << 8) | (a << 5) | b; }
constexpr uint32_t kPipeModeSelect = op(2, 0, 0, 0), kSurfaceState = op(2, 0, 0, 1), kPipeBufAddr = op(2, 0, 0, 2), kIndObjBase = op(2, 0, 0, 3),
                   kBspBufBase = op(2, 0, 0, 4), kQmState = op(2, 0, 0, 7), kAvcImgState = op(2, 1, 0, 0), kAvcDirectMode = op(2, 1, 0, 2),
                   kAvcSliceState = op(2, 1, 0, 3), kAvcRefIdx = op(2, 1, 0, 4), kAvcWeightOffset = op(2, 1, 0, 5), kAvcBsdObject = op(2, 1, 1, 8);

uint32_t bits(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((1u << (high - low + 1)) - 1u); }
int32_t sbits(uint32_t word, uint32_t low, uint32_t high) {
  const uint32_t v = bits(word, low, high), width = high - low + 1;
  return (v & (1u << (width - 1))) ? int32_t(v) - int32_t(1u << width) : int32_t(v);
}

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

// Splits an Annex B stream into access units: a slice with first_mb_in_slice 0 (its first payload bit set), or a delimiter, SEI or
// parameter set after slices, starts the next one. (Every field of a field pair is its own access unit.)
std::vector<std::pair<size_t, size_t>> split_access_units(const std::vector<uint8_t>& d) {
  std::vector<std::pair<size_t, size_t>> units;
  size_t begin = 0;
  bool slices = false;
  for (size_t i = 0; i + 4 < d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const size_t start = i > 0 && d[i - 1] == 0 ? i - 1 : i;
    const int type = d[i + 3] & 0x1f;
    const bool slice = type == 1 || type == 5;
    const bool boundary = (slice && (d[i + 4] & 0x80) != 0) || type == 6 || type == 7 || type == 8 || type == 9;
    if (boundary && slices) {
      units.push_back({begin, start});
      begin = start;
      slices = false;
    }
    slices |= slice;
    i += 3;
  }
  if (begin < d.size()) units.push_back({begin, d.size()});
  return units;
}

// The frames a decoder gives out (I420, tight).
struct Output {
  std::vector<std::vector<uint8_t>> frames;
  std::vector<int64_t> pts;
};
void keep(const VideoFrame& f, Output* out) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t w = p == 0 ? f.format.width : f.format.chroma_width(), h = p == 0 ? f.format.height : f.format.chroma_height();
    for (uint32_t y = 0; y < h; ++y) bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + w);
  }
  out->frames.push_back(std::move(bytes));
  out->pts.push_back(f.pts_us);
}
void drain(IVideoDecoder& dec, Output* out) {
  VideoFrame f;
  while (dec.receive(&f)) keep(f, out);
}
SubmitResult feed(IVideoDecoder& dec, ConstByteView unit, int64_t pts, Output* out) {
  VideoPacket p;
  p.data = unit;
  p.pts_us = pts;
  SubmitResult r = dec.submit(p);
  for (int k = 0; k < 4 && r == SubmitResult::Full; ++k) {
    drain(dec, out);
    r = dec.submit(p);
  }
  drain(dec, out);
  return r;
}

// A stream and what the CPU decoder makes of it on its own.
struct Reference {
  std::vector<uint8_t> data;
  std::vector<std::pair<size_t, size_t>> units;
  Output out;
  ConstByteView unit(size_t k) const { return ConstByteView(data.data() + units[k].first, units[k].second - units[k].first); }
};
bool make_reference(allocators::IAllocator& a, const char* path, Reference* ref) {
  ref->data = read_file(path);
  if (ref->data.empty()) return false;
  ref->units = split_access_units(ref->data);
  H264Decoder dec(a);
  VideoFrame f;
  for (size_t k = 0; k < ref->units.size(); ++k) {
    (void)dec.decode(ref->unit(k), int64_t(k) * 1000);
    while (dec.receive(&f)) keep(f, &ref->out);
  }
  dec.flush();
  while (dec.receive(&f)) keep(f, &ref->out);
  return !ref->out.frames.empty();
}

// ------------------------------------------------------------------------------------------------- the MFX stand-in

struct FakeAvcMfx {
  FakeAvcMfx() { reset_decoder(); }

  DmaArena heap{256ull << 20};          // the stand-in's own memory (the session's is counted in the rig's arena)
  allocators::IAllocator& allocator = heap;
  IntelGen7VideoEngine* engine = nullptr;
  bool active = false;
  bool haswell = false, long_form = false, swizzle = false;
  bool hang_next = false;
  bool allow_missing = false;   // a stream with gaps: references the stand-in never decoded are "non-existing"
  int batches = 0, problems = 0, pictures = 0;
  uint32_t max_stores_used = 0;
  // What the stand-in knows of each surface it decoded into.
  struct Key {
    int frame_num = 0;
    uint8_t ref_fields = 0;     // fields decoded as reference pictures
    bool long_term = false;
    int long_term_idx = 0;
    uint32_t alias = 0;         // an inferred "non-existing" frame: the surface whose samples it has
    uint8_t decoded = 0;        // fields decoded into the surface
    int32_t poc[2] = {0, 0};    // their order counts
  };
  bool have_last_ref = false, tracking = false;
  std::set<uint32_t> previous_refs;
  uint32_t previous_out = 0;
  uint32_t last_ref_key = 0;
  int last_ref_frame_num = 0;
  int inferred_frames = 0;
  std::map<uint32_t, Key> keys;
  std::unique_ptr<H264Decoder> decoder;
  std::unique_ptr<H264StreamParser> parser;
  std::vector<H264Decoder::SliceRefs> observed;

  void reset_decoder() {
    decoder.reset(new H264Decoder(allocator));
    parser.reset(new H264StreamParser(allocator));
    decoder->set_slice_observer(&FakeAvcMfx::observe, this);
    keys.clear();
    have_last_ref = false;
    tracking = false;
    previous_refs.clear();
  }
  static void observe(void* context, const H264Decoder::SliceRefs& refs) { static_cast<FakeAvcMfx*>(context)->observed.push_back(refs); }

  void problem(const char* what) {
    ++problems;
    if (problems < 40) printf("  fake MFX (picture %d): %s\n", pictures, what);
  }
  uint8_t* host(uint32_t address, uint64_t bytes) {
    if (engine == nullptr || engine->space() == nullptr || address == 0 || bytes == 0) return nullptr;
    const Optional<uint64_t> first = engine->space()->translate(address);
    const Optional<uint64_t> last = engine->space()->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(first.value());   // bus addresses are host pointers (DmaArena)
  }

  struct SliceCommands {
    std::vector<uint32_t> direct, slice, bsd;
    std::vector<uint32_t> ref_idx[2], weights[2];
    bool phantom = false;
  };

  bool run(uint32_t address) {
    ++batches;
    if (hang_next) {
      hang_next = false;
      return false;
    }
    const uint32_t* d = reinterpret_cast<const uint32_t*>(host(address, 4096));
    if (d == nullptr) {
      problem("batch not mapped");
      return true;
    }
    uint32_t pms = 0, surf[6] = {}, out_pre = 0, out_post = 0, intra = 0, deblock = 0, refs[16] = {}, bitstream = 0, bsd_mpc = 0, mpr = 0;
    std::vector<uint32_t> img;
    uint8_t qm[4][64] = {};
    bool have_qm[4] = {}, flushed = false;
    std::vector<SliceCommands> slices;
    SliceCommands cur;
    size_t i = 0;
    for (int guard = 0; guard < 200000; ++guard) {
      const uint32_t h = d[i];
      if (h == 0) { ++i; continue; }
      if (h == 0x05000000u) break;   // MI_BATCH_BUFFER_END
      if ((h >> 29) == 0) {           // MI_FLUSH_DW
        if (((h >> 23) & 0x3f) == 0x26) flushed = i == 0 && (h & (1u << 7)) != 0;
        i += (h & 0x3f) + 2;
        continue;
      }
      const size_t len = (h & 0xfff) + 2;
      const uint32_t* c = d + i;
      const std::vector<uint32_t> words(c, c + len);
      switch (h >> 16) {
        case kPipeModeSelect: pms = c[1]; break;
        case kSurfaceState: for (int k = 0; k < 6; ++k) surf[k] = c[k]; break;
        case kPipeBufAddr:
          if (len != (long_form ? 61u : 24u)) problem("PIPE_BUF_ADDR_STATE length");
          out_pre = c[1];
          out_post = long_form ? c[4] : c[2];
          intra = long_form ? c[13] : c[5];
          deblock = long_form ? c[16] : c[6];
          for (int k = 0; k < 16; ++k) refs[k] = long_form ? c[19 + 2 * k] : c[7 + k];
          break;
        case kBspBufBase:
          if (len != (long_form ? 10u : 4u)) problem("BSP_BUF_BASE_ADDR_STATE length");
          bsd_mpc = c[1];
          mpr = long_form ? c[4] : c[2];
          break;
        case kIndObjBase:
          if (len != (long_form ? 26u : 11u)) problem("IND_OBJ_BASE_ADDR_STATE length");
          bitstream = c[1];
          if ((long_form ? c[4] : c[2]) != 0x80000000u) problem("bitstream upper bound");
          break;
        case kQmState: {
          if (len != 18 || c[1] > 3) { problem("QM_STATE"); break; }
          for (int k = 0; k < 64; ++k) qm[c[1]][k] = uint8_t(c[2 + k / 4] >> (8 * (k % 4)));
          have_qm[c[1]] = true;
          break;
        }
        case kAvcImgState:
          if (len != (haswell ? 17u : 16u)) problem("AVC_IMG_STATE length");
          img = words;
          break;
        case kAvcDirectMode:
          if (len != (long_form ? 71u : 69u)) problem("AVC_DIRECTMODE_STATE length");
          cur.direct = words;
          break;
        case kAvcRefIdx:
          if (len != 10 || c[1] > 1) { problem("AVC_REF_IDX_STATE"); break; }
          cur.ref_idx[c[1]] = words;
          break;
        case kAvcWeightOffset:
          if (len != 98 || c[1] > 1) { problem("AVC_WEIGHTOFFSET_STATE"); break; }
          cur.weights[c[1]] = words;
          break;
        case kAvcSliceState:
          if (len != 11) problem("AVC_SLICE_STATE length");
          cur.slice = words;
          break;
        case kAvcBsdObject:
          if (len != 6) problem("MFD_AVC_BSD_OBJECT length");
          cur.bsd = words;
          cur.phantom = cur.bsd[1] == 0 && cur.bsd[2] == 0 && cur.bsd[4] == 0;
          slices.push_back(cur);
          cur = SliceCommands();
          break;
        default: problem("unexpected command"); break;
      }
      i += len;
    }
    ++pictures;

    // Rules 2 to 6, section 3 step 3.
    if (!flushed) problem("the batch does not start with the video-cache flush");
    if (bits(pms, 0, 3) != 2 || bits(pms, 4, 4) != 0 || bits(pms, 15, 16) != 0 || bits(pms, 17, 17) != 1 || bits(pms, 8, 8) == bits(pms, 9, 9))
      problem("PIPE_MODE_SELECT");
    const uint32_t width = bits(surf[2], 4, 17) + 1, height = bits(surf[2], 18, 31) + 1;
    const uint32_t pitch = bits(surf[3], 3, 19) + 1, chroma_row = bits(surf[4], 0, 14);
    if (bits(surf[3], 0, 1) != 3 || bits(surf[3], 27, 27) != 1 || bits(surf[3], 28, 31) != 4 || pitch % 128 != 0 || pitch < width ||
        chroma_row < height || chroma_row % 32 != 0 || surf[5] != 0 || width % 16 != 0 || height % 16 != 0)
      problem("SURFACE_STATE");
    const uint32_t w_mbs = width / 16, h_mbs = height / 16;
    if (out_pre == 0 || out_pre != out_post || bitstream == 0 || bitstream % 4096 != 0) problem("buffer addresses");
    if (host(intra, w_mbs * 64) == nullptr || host(deblock, w_mbs * 256) == nullptr || host(bsd_mpc, w_mbs * 128) == nullptr ||
        host(mpr, w_mbs * 128) == nullptr)
      problem("a row store is not mapped or too small");
    if (img.empty() || slices.empty()) {
      problem("no picture state or no slices");
      return true;
    }

    // The access unit as the slice objects name it: the parameter sets in front of the first slice, then the slices.
    std::vector<SliceCommands> real;
    for (const SliceCommands& s : slices)
      if (!s.phantom) real.push_back(s);
    if (real.empty()) { problem("only phantom slices"); return true; }
    const uint32_t first_offset = real[0].bsd[2];
    std::vector<uint8_t> au;
    const uint8_t* buf = host(bitstream, first_offset + 4);
    if (buf == nullptr) { problem("bitstream buffer not mapped"); return true; }
    for (uint32_t k = 0; k + 4 < first_offset; ++k) {
      if (buf[k] || buf[k + 1] || buf[k + 2] != 1) continue;
      const int type = buf[k + 3] & 0x1f;
      uint32_t end = k + 3;
      while (end + 3 <= first_offset && !(buf[end] == 0 && buf[end + 1] == 0 && (buf[end + 2] == 1 || buf[end + 2] == 0))) ++end;
      if (end + 3 > first_offset) end = first_offset;
      if (type == 7 || type == 8) {
        static const uint8_t sc[4] = {0, 0, 0, 1};
        au.insert(au.end(), sc, sc + 4);
        au.insert(au.end(), buf + k + 3, buf + end);
      }
      k = end - 1;
    }
    for (const SliceCommands& s : real) {
      const uint8_t* nal = host(bitstream + s.bsd[2], s.bsd[1]);
      if (nal == nullptr) { problem("slice outside the bitstream buffer"); return true; }
      static const uint8_t sc[4] = {0, 0, 0, 1};
      au.insert(au.end(), sc, sc + 4);
      au.insert(au.end(), nal, nal + s.bsd[1]);
    }
    List<H264Slice> parsed(allocator);
    if (!parser->parse(ConstByteView(au.data(), au.size()), &parsed) || parsed.view().size() != real.size()) {
      problem("the slices do not parse");
      return true;
    }
    const h264::SliceHeader& head = parsed[0].header;
    const h264::Sps* sps = parser->sps_for(head);
    const h264::Pps* pps = parser->pps_for(head);
    if (sps == nullptr || pps == nullptr) { problem("no parameter sets"); return true; }
    if (uint32_t(sps->mb_w) != w_mbs || uint32_t(sps->mb_h) != h_mbs) problem("surface size");
    const bool field = head.field_pic, mbaff = sps->mbaff && !field;
    const uint32_t rows = field ? h_mbs / 2 : h_mbs;

    // Step 1: the deblocked output when any slice filters.
    bool filter = false;
    for (const H264Slice& s : parsed.view()) filter |= s.header.disable_deblocking != 1;
    if (bits(pms, 9, 9) != uint32_t(filter)) problem("output choice (step 1)");
    // AVC_IMG_STATE flags (DW3, DW4 of the MediaCommands companion).
    if (bits(img[3], 8, 9) != (field ? (head.bottom_field ? 3u : 1u) : 0u) || bits(img[3], 10, 11) != uint32_t(pps->weighted_bipred_idc) ||
        bits(img[3], 12, 12) != uint32_t(pps->weighted_pred) || sbits(img[3], 16, 20) != pps->chroma_qp_offset[0] ||
        sbits(img[3], 24, 28) != pps->chroma_qp_offset[1])
      problem("AVC_IMG_STATE DW3");
    if (bits(img[4], 0, 0) != uint32_t(field) || bits(img[4], 1, 1) != uint32_t(mbaff) || bits(img[4], 2, 2) != uint32_t(sps->frame_mbs_only) ||
        bits(img[4], 3, 3) != uint32_t(pps->transform_8x8) || bits(img[4], 4, 4) != uint32_t(sps->direct_8x8_inference) ||
        bits(img[4], 5, 5) != uint32_t(pps->constrained_intra_pred) || bits(img[4], 6, 6) != uint32_t(head.nal_ref_idc == 0) ||
        bits(img[4], 7, 7) != uint32_t(pps->cabac) || bits(img[4], 10, 11) != uint32_t(sps->chroma_format_idc))
      problem("AVC_IMG_STATE DW4");
    // Step 4: the scaling lists in force, raster order.
    uint8_t w4[6][16], w8[2][64];
    parser->parameter_sets()->effective_scaling(*sps, *pps, w4, w8);
    if (!have_qm[0] || !have_qm[1] || have_qm[2] != pps->transform_8x8 || have_qm[3] != pps->transform_8x8) problem("QM states present");
    for (int k = 0; k < 48; ++k)
      if (qm[0][k] != w4[k / 16][k % 16] || qm[1][k] != w4[3 + k / 16][k % 16]) { problem("4x4 matrices"); break; }
    if (pps->transform_8x8 && (memcmp(qm[2], w8[0], 64) != 0 || memcmp(qm[3], w8[1], 64) != 0)) problem("8x8 matrices");

    // AVC_DIRECTMODE_STATE (the same for every slice): the slots' order counts and buffers.
    const std::vector<uint32_t>& dm = real[0].direct;
    if (dm.empty()) { problem("no AVC_DIRECTMODE_STATE"); return true; }
    const auto slot_poc = [&](uint32_t slot, uint32_t bottom) -> int32_t { return int32_t(long_form ? dm[37 + 2 * slot + bottom] : dm[35 + 2 * slot + bottom]); };
    const uint32_t current_mv = long_form ? dm[34] : dm[33];
    const int32_t current_top = int32_t(long_form ? dm[37 + 32] : dm[67]), current_bottom = int32_t(long_form ? dm[37 + 33] : dm[68]);
    const uint64_t mv_bytes = haswell ? uint64_t(w_mbs) * h_mbs * 128 : uint64_t(w_mbs) * (h_mbs + 1) * 64;
    if (host(current_mv, mv_bytes) == nullptr) problem("current direct MV buffer");
    uint32_t used = 0;
    for (uint32_t k = 0; k < 16; ++k) {
      const uint32_t mv = long_form ? dm[1 + 2 * k] : dm[1 + 2 * k];
      if ((refs[k] != 0) != (mv != 0)) problem("a frame store with a surface but no direct MV buffer, or the reverse");
      if (refs[k] != 0) {
        ++used;
        if (mv == current_mv && refs[k] != out_pre) problem("a reference shares the current direct MV buffer");
        if (host(refs[k], uint64_t(pitch) * chroma_row) == nullptr || host(mv, mv_bytes) == nullptr) problem("reference buffers not mapped");
        if (!long_form && dm[2 + 2 * k] == 0) problem("no bottom direct MV buffer in a used slot");
      }
    }
    for (const SliceCommands& s : real)
      if (s.direct != dm) problem("AVC_DIRECTMODE_STATE changes between slices");
    if (used > max_stores_used) max_stores_used = used;

    // The slices against the stand-in's own parse.
    for (size_t k = 0; k < real.size(); ++k) {
      const SliceCommands& s = real[k];
      const H264Slice& p = parsed[k];
      const h264::SliceHeader& sh = p.header;
      if (s.slice.empty()) { problem("no AVC_SLICE_STATE"); continue; }
      const std::vector<uint32_t>& ss = s.slice;
      const uint32_t type = uint32_t(sh.type);
      const uint32_t l0 = type == 2 ? 0u : uint32_t(sh.num_ref_idx[0]), l1 = type == 1 ? uint32_t(sh.num_ref_idx[1]) : 0u;
      const bool bound = used != 0;
      if (bits(ss[1], 0, 3) != type) problem("slice type");
      if (bits(ss[2], 16, 21) != (bound ? l0 : 0u) || bits(ss[2], 24, 29) != (bound ? l1 : 0u) || bits(ss[2], 0, 2) != uint32_t(sh.luma_log2_denom) ||
          bits(ss[2], 8, 10) != uint32_t(sh.chroma_log2_denom))
        problem("AVC_SLICE_STATE DW2");
      if (bits(ss[3], 29, 29) != uint32_t(type == 1 && sh.direct_spatial_mv_pred) || bits(ss[3], 27, 28) != uint32_t(sh.disable_deblocking) ||
          bits(ss[3], 24, 25) != uint32_t(pps->cabac ? sh.cabac_init_idc : 0) || bits(ss[3], 16, 21) != uint32_t(sh.slice_qp) ||
          sbits(ss[3], 8, 11) != sh.beta_off / 2 || sbits(ss[3], 0, 3) != sh.alpha_off / 2)
        problem("AVC_SLICE_STATE DW3");
      const uint32_t first = uint32_t(sh.first_mb);
      if (bits(ss[4], 0, 15) != first || bits(ss[4], 16, 23) != first % w_mbs || bits(ss[4], 24, 31) != (first / w_mbs) * (mbaff ? 2 : 1))
        problem("AVC_SLICE_STATE DW4");
      const bool last = k + 1 == real.size();
      const uint32_t next = last ? 0 : uint32_t(parsed[k + 1].header.first_mb);
      const uint32_t next_v = last ? rows : (next / w_mbs) * (mbaff ? 2 : 1), next_h = last ? 0 : next % w_mbs;
      if (bits(ss[5], 0, 15) != next_h || bits(ss[5], 16, 31) != next_v) problem("AVC_SLICE_STATE DW5");
      if (bits(ss[6], 19, 19) != uint32_t(last)) problem("last-slice bit");
      // MFD_AVC_BSD_OBJECT: the NAL unit's size, and where the macroblock data starts (CABAC: on a byte).
      const uint64_t start = pps->cabac ? (p.data_bit_offset + 7) / 8 * 8 : p.data_bit_offset;
      if (s.bsd[1] != p.nal_size || bits(s.bsd[4], 16, 31) != uint32_t(start >> 3) || bits(s.bsd[4], 0, 2) != uint32_t(start & 7) ||
          bits(s.bsd[4], 7, 7) != 1 || bits(s.bsd[4], 3, 3) != uint32_t(last) || bits(s.bsd[4], 4, 4) != 0 || s.bsd[3] != 0 || s.bsd[5] != 0)
        problem("MFD_AVC_BSD_OBJECT");
      // Which lists and weights (step 6).
      if (s.ref_idx[0].empty() != (type == 2) || s.ref_idx[1].empty() != (type != 1)) problem("AVC_REF_IDX_STATE lists");
      const bool weighted0 = (type == 0 && pps->weighted_pred) || (type == 1 && pps->weighted_bipred_idc == 1);
      const bool weighted1 = type == 1 && pps->weighted_bipred_idc == 1;
      if (s.weights[0].empty() == weighted0 || s.weights[1].empty() == weighted1) problem("AVC_WEIGHTOFFSET_STATE lists");
      for (int l = 0; l < 2; ++l) {
        if (s.weights[l].empty()) continue;
        const uint32_t n = l == 0 ? l0 : l1;
        for (uint32_t e = 0; e < n; ++e) {
          const int16_t* v = reinterpret_cast<const int16_t*>(&s.weights[l][2 + e * 3]);
          if (v[0] != sh.luma_weight[l][e] || v[1] != sh.luma_offset[l][e] || v[2] != sh.chroma_weight[l][e][0] || v[3] != sh.chroma_offset[l][e][0] ||
              v[4] != sh.chroma_weight[l][e][1] || v[5] != sh.chroma_offset[l][e][1]) {
            problem("weights");
            break;
          }
        }
      }
    }

    // A gap in frame_num (8.2.5.2): the frames the stand-in never decoded are the "non-existing" frames of the gap before this picture.
    // They take the last frame_num values of the gap in the order of their order counts, and the samples of the reference picture
    // decoded before the gap (the CPU decoder copies that one), which the DXVA way names by giving its surface a second time.
    const int max_frame_num = 1 << sps->log2_max_frame_num;
    {
      std::vector<std::pair<int32_t, uint32_t>> unknown;   // (order count, frame store)
      // (A reference is either one of the last batch's or the last batch's picture: any other surface is a frame the stand-in did
      // not decode, even if it decoded an older picture into it.)
      for (uint32_t k = 0; k < 16; ++k) {
        if (refs[k] == 0) continue;
        const auto found = keys.find(refs[k]);
        bool known = found != keys.end() && (!tracking || previous_refs.count(refs[k]) != 0 || refs[k] == previous_out);
        // (A slot the sliding window freed and gave to an inferred frame at once: its order counts are no longer the picture's.)
        for (int f = 0; known && f < 2; ++f)
          if ((found->second.decoded & (1 << f)) && found->second.alias == 0 && slot_poc(k, uint32_t(f)) != found->second.poc[f]) known = false;
        if (!known) {
          keys.erase(refs[k]);
          unknown.push_back({slot_poc(k, 0), k});
        }
      }
      const int expected = (last_ref_frame_num + 1) % max_frame_num;
      if (!unknown.empty() && have_last_ref && !head.idr() && head.frame_num != last_ref_frame_num && head.frame_num != expected) {
        std::sort(unknown.begin(), unknown.end());
        const int gap = (head.frame_num - expected + max_frame_num) % max_frame_num;
        if (int(unknown.size()) <= gap) {
          for (size_t u = 0; u < unknown.size(); ++u) {
            Key inferred;
            inferred.frame_num = (head.frame_num - int(unknown.size() - u) + max_frame_num) % max_frame_num;
            inferred.ref_fields = 3;
            inferred.alias = last_ref_key;
            keys[refs[unknown[u].second]] = inferred;
            ++inferred_frames;
          }
        }
      }
    }
    // Decode as a DXVA driver drives the CPU decoder: the surface is the key, the frame stores the references.
    std::vector<H264Decoder::ExternalReference> references;
    std::vector<int> store_of_reference;
    for (uint32_t k = 0; k < 16; ++k) {
      if (refs[k] == 0) continue;
      H264Decoder::ExternalReference r;
      r.key = refs[k];
      r.top_poc = slot_poc(k, 0);
      r.bottom_poc = slot_poc(k, 1);
      const auto found = keys.find(refs[k]);
      if (found == keys.end()) {
        if (!allow_missing) problem("a reference the stand-in never decoded");
        r.non_existing = true;
        r.frame_num = 0;
      } else {
        bool long_entry = false;
        for (const SliceCommands& s : real)
          for (int l = 0; l < 2; ++l)
            for (size_t e = 2; e < s.ref_idx[l].size(); ++e)
              for (int b = 0; b < 4; ++b) {
                const uint8_t v = uint8_t(s.ref_idx[l][e] >> (8 * b));
                if (v != 0xFF && (v & 0x80) == 0 && ((v >> 1) & 15) == k && (v & 0x40)) long_entry = true;
              }
        Key& key = found->second;
        if (long_entry) key.long_term = true;
        r.long_term = key.long_term;
        r.frame_num = key.long_term ? key.long_term_idx : key.frame_num;
        r.fields = refs[k] == out_pre ? key.ref_fields : (key.ref_fields ? key.ref_fields : 3);
        if (key.alias != 0) r.key = key.alias;
      }
      references.push_back(r);
      store_of_reference.push_back(int(k));
    }
    H264Decoder::ExternalPicture picture;
    picture.key = out_pre;
    picture.top_poc = current_top;
    picture.bottom_poc = current_bottom;
    picture.references = ArrayView<const H264Decoder::ExternalReference>(references.data(), references.size());
    VideoFrame decoded;
    int structure = 0;
    observed.clear();
    const H264Decoder::ExternalStatus status = decoder->decode_external(ConstByteView(au.data(), au.size()), picture, &decoded, &structure);
    if (status != H264Decoder::ExternalStatus::Decoded && !(allow_missing && status == H264Decoder::ExternalStatus::MissingReference)) {
      problem("the CPU decoder did not decode the picture");
      return true;
    }
    // The reference lists: the CPU decoder's against AVC_REF_IDX_STATE, entry for entry.
    if (observed.size() != real.size()) problem("slice count of the CPU decoder");
    for (size_t k = 0; k < observed.size() && k < real.size(); ++k) {
      const H264Decoder::SliceRefs& o = observed[k];
      // (A list naming a frame the stand-in never decoded - a "non-existing" frame of a gap - has no frame_num the stand-in knows, so the
      // CPU decoder's order of that list is not comparable.)
      bool unknown = false;
      for (int l = 0; l < 2; ++l)
        for (size_t e = 2; e < real[k].ref_idx[l].size(); ++e)
          for (int b = 0; b < 4; ++b) {
            const uint8_t v = uint8_t(real[k].ref_idx[l][e] >> (8 * b));
            if (v != 0xFF && (v & 0x80) == 0 && keys.find(refs[(v >> 1) & 15]) == keys.end()) unknown = true;
          }
      if (unknown) continue;
      for (int l = 0; l < 2; ++l) {
        const std::vector<uint32_t>& list = real[k].ref_idx[l];
        if (list.empty()) continue;
        for (int e = 0; e < 32; ++e) {
          const uint8_t v = uint8_t(list[2 + e / 4] >> (8 * (e % 4)));
          if (e >= o.count[l]) {
            if (v != 0xFF) problem("an entry past the list");
            continue;
          }
          if (v == 0xFF || (v & 0x80)) { problem("a missing entry"); continue; }
          const uint32_t slot = (v >> 1) & 15;
          const bool frame = (v & 0x20) != 0, bottom = (v & 1) != 0;
          if (frame == field || (frame && bottom) || refs[slot] == 0) { problem("entry parity or slot"); continue; }
          const int32_t top = slot_poc(slot, 0), bot = slot_poc(slot, 1);
          const int32_t poc = frame ? (top < bot ? top : bot) : bottom ? bot : top;
          if (poc != o.poc[l][e] || ((v & 0x40) != 0) != o.long_term[l][e]) {
            printf("  slice %zu list %d entry %d: engine poc %d long %d, CPU poc %d long %d\n", k, l, e, poc, (v & 0x40) != 0, o.poc[l][e], o.long_term[l][e]);
            problem("reference list entry");
          }
        }
      }
    }
    // Paint the decoded picture (its own field's lines for a field) into the output surface, tiled as the engine does.
    Gen7Nv12Layout layout;
    layout.width = width;
    layout.height = height;
    layout.pitch = pitch;
    layout.chroma_row = chroma_row;
    layout.chroma_rows = (height / 2 + 31) / 32 * 32;
    layout.bytes = uint64_t{pitch} * (chroma_row + layout.chroma_rows);
    uint8_t* surface = host(out_pre, layout.bytes);
    if (surface == nullptr || decoded.format.width != width || decoded.format.height != height) {
      problem("output surface");
    } else {
      const uint32_t first = structure == 2 ? 1 : 0, step = structure == 3 ? 1 : 2;
      const uint64_t ysize = uint64_t(decoded.stride[0]) * height, csize = uint64_t(decoded.stride[1]) * (height / 2);
      if (!gen7_tile_nv12(ByteView(surface, layout.bytes), layout, swizzle, ConstByteView(decoded.plane[0], ysize), decoded.stride[0],
                          ConstByteView(decoded.plane[1], csize), decoded.stride[1], ConstByteView(decoded.plane[2], csize), decoded.stride[2], first,
                          step))
        problem("painting the surface");
    }
    // What the surface holds now.
    Key& key = keys[out_pre];
    const uint8_t own = structure == 3 ? 3 : structure == 1 ? 1 : 2;
    const bool second = structure != 3 && key.ref_fields != 0 && !(key.ref_fields & own) && key.frame_num == head.frame_num;
    if (!second) key = Key();
    key.frame_num = head.frame_num;
    if (head.nal_ref_idc != 0) key.ref_fields = uint8_t(key.ref_fields | own);
    key.decoded = uint8_t(key.decoded | own);
    if (own & 1) key.poc[0] = current_top;
    if (own & 2) key.poc[1] = current_bottom;
    if (head.idr()) {
      key.long_term = head.long_term_reference;
      key.long_term_idx = 0;
    }
    tracking = true;
    previous_refs.clear();
    for (uint32_t r : refs)
      if (r != 0) previous_refs.insert(r);
    previous_out = out_pre;
    if (head.nal_ref_idc != 0) {
      have_last_ref = true;
      last_ref_key = out_pre;
      last_ref_frame_num = head.frame_num;
    }
    // Long-term marking (8.2.5.4): MMCO 3 gives a short-term reference (named by picNumX) a LongTermFrameIdx, MMCO 6 the current picture.
    const int current_pic_num = field ? 2 * head.frame_num + 1 : head.frame_num;
    for (int m = 0; m < head.num_mmco; ++m) {
      const h264::Mmco& mm = head.mmco[m];
      if (mm.op == 6) {
        key.long_term = true;
        key.long_term_idx = int(mm.b);
      } else if (mm.op == 3) {
        const int pic_num_x = current_pic_num - (int(mm.a) + 1);
        for (uint32_t k = 0; k < 16; ++k) {
          const auto found = keys.find(refs[k]);
          if (refs[k] == 0 || found == keys.end() || found->second.long_term) continue;
          const int wrap = found->second.frame_num > head.frame_num ? found->second.frame_num - max_frame_num : found->second.frame_num;
          const bool hit = field ? (2 * wrap + 1 == pic_num_x || 2 * wrap == pic_num_x) : wrap == pic_num_x;
          if (hit) {
            found->second.long_term = true;
            found->second.long_term_idx = int(mm.b);
          }
        }
      } else if (mm.op == 5) {
        for (auto& k : keys) k.second.long_term = false;
      }
    }
    (void)store_of_reference;
    return true;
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
  DmaArena arena{512ull << 20};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeIntelGen7Board board;
  driver::DriverRegistry registry;
  VideoChip chip;
  UniquePointer<driver::IDriverInstance> instance;
  FakeAvcMfx mfx;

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
    mfx.haswell = c.haswell;
    mfx.long_form = c.haswell && c.revision >= 2;
    mfx.swizzle = swizzle;
    if (gen7()->video_part()) mfx.engine = gen7()->video_part()->engine();
    mfx.active = true;
    board.on_batch = [this](uint32_t base, uint32_t, uint32_t address) { return base != kVideoBase || !mfx.active || mfx.run(address); };
  }
  ~Rig() { board.on_batch = nullptr; }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
  IVideoCodecDevice* video() { return instance ? instance->video_codec() : nullptr; }
};

DecoderConfig i420() {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  return c;
}

UniquePointer<IVideoDecoder> session(Rig& rig, const DecoderConfig& config = i420()) {
  IVideoCodecDevice* video = rig.video();
  return video ? video->create_decoder(config) : UniquePointer<IVideoDecoder>();
}

// ------------------------------------------------------------------------------------------------- tests

// One stream through a session; compares every frame with the CPU decoder's.
void compare_stream(const VideoChip& chip, const char* path, bool swizzle, bool gaps = false) {
  Rig rig(chip, swizzle);
  Reference ref;
  if (!make_reference(rig.arena, path, &ref)) {
    printf("FAILED: no reference for %s\n", path);
    ++g_failed;
    return;
  }
  rig.mfx.allow_missing = gaps;
  UniquePointer<IVideoDecoder> d = session(rig);
  CHECK(d);
  if (!d) return;
  Output out;
  for (size_t k = 0; k < ref.units.size(); ++k) CHECK(feed(*d, ref.unit(k), int64_t(k) * 1000, &out) == SubmitResult::Accepted);
  d->flush();
  drain(*d, &out);
  IntelGen7AvcDecoder* m = static_cast<IntelGen7AvcDecoder*>(d.get());
  const bool same = out.frames == ref.out.frames && out.pts == ref.out.pts;
  if (!same || rig.mfx.problems != 0 || m->pictures_failed() != 0) {
    size_t differ = 0;
    for (size_t k = 0; k < out.frames.size() && k < ref.out.frames.size(); ++k) differ += out.frames[k] != ref.out.frames[k];
    printf("FAILED %s %s%s: %zu/%zu frames (%zu differ), %d problems, %llu decoded, %llu failed (%s)\n", chip.name, path, swizzle ? " swizzled" : "",
           out.frames.size(), ref.out.frames.size(), differ, rig.mfx.problems, (unsigned long long)m->pictures_decoded(),
           (unsigned long long)m->pictures_failed(), gen7_video_failure_name(m->last_failure()));
  }
  CHECK(same);
  CHECK_EQ(rig.mfx.problems, 0);
  CHECK_EQ(m->pictures_failed(), 0);
  CHECK_EQ(m->pictures_decoded(), uint64_t(rig.mfx.pictures));
  CHECK_EQ(d->statistics().errors, 0);
  CHECK_EQ(d->statistics().frames, ref.out.frames.size());
  CHECK(gaps == (m->non_existing_frames() > 0));
  CHECK(gaps == (rig.mfx.inferred_frames > 0));
  CHECK(d->output_format().width > 0 && d->output_format().pixel_format == PixelFormat::I420);
  // Every batch went to the video ring as a non-privileged PPGTT batch (MI_BATCH_BUFFER_START bit 8).
  uint32_t video_batches = 0;
  for (const FakeIntelGen7Board::BatchStart& b : rig.board.batches())
    if (b.engine_base == kVideoBase) {
      ++video_batches;
      CHECK((b.dw0 & (1u << 8)) != 0);
    }
  CHECK_EQ(video_batches, uint64_t(rig.mfx.batches));
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// Frame-store slots (section 3 step 2): a reference keeps its slot from picture to picture while it stays one; no two references share
// one; a slot is reused only after its picture left the DPB.
void test_frame_stores() {
  printf("frame stores\n");
  Rig rig(kIvb);
  Reference ref;
  if (!make_reference(rig.arena, "tests/data/h264_dxva_pyramid.h264", &ref)) {
    ++g_failed;
    return;
  }
  UniquePointer<IVideoDecoder> d = session(rig);
  CHECK(d);
  if (!d) return;
  IntelGen7AvcDecoder* m = static_cast<IntelGen7AvcDecoder*>(d.get());
  Output out;
  int previous[h264::kMaxPictures];
  for (int& p : previous) p = IntelGen7AvcDecoder::kNoStore;
  int kept = 0;
  for (size_t k = 0; k < ref.units.size(); ++k) {
    (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &out);
    uint32_t seen = 0;
    for (int s = 0; s < h264::kMaxPictures; ++s) {
      const int store = m->frame_store_of(s);
      if (store == IntelGen7AvcDecoder::kNoStore) {
        previous[s] = store;
        continue;
      }
      CHECK(store >= 0 && store < 16);
      CHECK((seen & (1u << store)) == 0);
      seen |= 1u << store;
      if (previous[s] != IntelGen7AvcDecoder::kNoStore) {
        CHECK_EQ(store, previous[s]);
        ++kept;
      }
      previous[s] = store;
    }
  }
  CHECK(kept > 10);
  CHECK(rig.mfx.max_stores_used >= 2);
  CHECK_EQ(rig.mfx.problems, 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// A hung batch: the picture is grey and counted; after the heartbeat's reset and reset() the stream decodes again.
void test_hang(const VideoChip& chip) {
  printf("hang %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "tests/data/h264_cavlc.h264", &ref)) {
    ++g_failed;
    return;
  }
  UniquePointer<IVideoDecoder> d = session(rig);
  CHECK(d);
  if (!d) return;
  IntelGen7AvcDecoder* m = static_cast<IntelGen7AvcDecoder*>(d.get());
  Output out;
  rig.mfx.hang_next = true;
  (void)feed(*d, ref.unit(0), 0, &out);
  CHECK_EQ(m->pictures_failed(), 1);
  CHECK(m->last_failure() == Gen7VideoFailure::JobFailed || m->last_failure() == Gen7VideoFailure::SubmitRefused);
  CHECK(d->statistics().errors >= 1);
  d->flush();
  drain(*d, &out);
  CHECK(!out.frames.empty());
  if (!out.frames.empty()) {   // mid-grey
    bool grey = true;
    for (uint8_t b : out.frames[0]) grey &= b == 128;
    CHECK(grey);
  }
  for (int i = 0; i < 8 && rig.board.hung(kVideoBase); ++i) {
    rig.time.advance(kDefaultHeartbeatMs * 1000 + 1000);
    rig.gen7()->tick_once();
  }
  CHECK(!rig.board.hung(kVideoBase));
  // The stream again from the start.
  d->reset();
  drain(*d, &out);
  rig.mfx.reset_decoder();
  rig.mfx.problems = 0;
  const uint64_t failed = m->pictures_failed();
  Output again;
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(m->pictures_failed(), failed);
  CHECK_EQ(rig.mfx.problems, 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// Suspended: every picture fails (grey, counted, the order kept); after resume and reset() the stream decodes. The instance stopping
// under an open session: pictures fail, nothing reaches the engine, the session goes away cleanly.
void test_suspend_and_lifetime(const VideoChip& chip) {
  printf("suspend %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "tests/data/h264_bframes.h264", &ref)) {
    ++g_failed;
    return;
  }
  UniquePointer<IVideoDecoder> d = session(rig);
  CHECK(d);
  if (!d) return;
  IntelGen7AvcDecoder* m = static_cast<IntelGen7AvcDecoder*>(d.get());
  Output out;
  CHECK(rig.instance->suspend());
  CHECK(!rig.gen7()->video_part()->engine()->usable());
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &out);
  d->flush();
  drain(*d, &out);
  CHECK_EQ(out.frames.size(), ref.out.frames.size());
  CHECK_EQ(m->pictures_decoded(), 0);
  CHECK(m->pictures_failed() > 0);
  CHECK(m->last_failure() == Gen7VideoFailure::NotReady);
  CHECK_EQ(rig.mfx.batches, 0);
  CHECK(rig.instance->resume());
  CHECK(rig.gen7()->video_part()->engine()->usable());
  d->reset();
  drain(*d, &out);
  Output again;
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(rig.mfx.problems, 0);
  rig.instance->stop();
  const int batches = rig.mfx.batches;
  const uint64_t failed = m->pictures_failed();
  d->reset();
  Output after;
  for (size_t k = 0; k < 4 && k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &after);
  CHECK_EQ(rig.mfx.batches, batches);
  CHECK(m->pictures_failed() > failed);
  d = UniquePointer<IVideoDecoder>();
}

// Every allocation of a session's first pictures failing in turn: the pictures are counted as failed, nothing is left behind, and the
// session decodes once memory is back.
void test_allocation_failures() {
  printf("allocation failures\n");
  Rig rig(kIvb);
  Reference ref;
  if (!make_reference(rig.arena, "tests/data/h264_cavlc.h264", &ref)) {
    ++g_failed;
    return;
  }
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
  const uint64_t tables_before = rig.gen7()->video_part()->engine()->space()->page_tables();
  bool reached_success = false;
  for (uint32_t n = 0; n < 300 && !reached_success; ++n) {
    {
      UniquePointer<IVideoDecoder> d = video->create_decoder(i420());
      if (!d) continue;
      IntelGen7AvcDecoder* m = static_cast<IntelGen7AvcDecoder*>(d.get());
      rig.mfx.reset_decoder();
      rig.mfx.problems = 0;
      rig.arena.fail_after(n, true);
      Output out;
      for (size_t k = 0; k < 3; ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &out);
      rig.arena.clear_failures();
      reached_success = m->pictures_failed() == 0 && m->pictures_decoded() == 3 && d->statistics().errors == 0;
      if (!reached_success) CHECK(m->pictures_failed() > 0 || d->statistics().errors > 0);
    }
    const uint64_t tables = rig.gen7()->video_part()->engine()->space()->page_tables() - tables_before;
    CHECK_EQ(rig.arena.live_device_allocations(), device_before + tables);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
  }
  CHECK(reached_success);
  rig.instance->stop();
}

// Packets that are not H.264, truncated or bit-flipped access units, and bad avcC records: refused or decoded without harm.
void test_damaged_input() {
  printf("damaged input\n");
  Rig rig(kHsw);
  Reference ref;
  if (!make_reference(rig.arena, "tests/data/h264_bframes.h264", &ref)) {
    ++g_failed;
    return;
  }
  // An avcC record that is not one.
  DecoderConfig bad = i420();
  const uint8_t record[4] = {1, 2, 3, 4};
  bad.codec_config = ConstByteView(record, 4);
  CHECK(!session(rig, bad));
  UniquePointer<IVideoDecoder> d = session(rig);
  CHECK(d);
  if (!d) return;
  Output out;
  // Nothing decodes before an IDR picture: a P picture first is refused.
  CHECK(feed(*d, ref.unit(ref.units.size() - 1), 0, &out) == SubmitResult::Invalid);
  const uint8_t noise[16] = {0, 0, 1, 0x65, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0};
  (void)feed(*d, ConstByteView(noise, sizeof noise), 0, &out);
  rig.mfx.allow_missing = true;
  // Truncations and bit flips of every access unit: whatever happens, no problem in the commands' structure that would hang an engine
  // (the stand-in tolerates what the parser refuses) and no sanitizer report.
  uint32_t seed = 12345;
  for (size_t k = 0; k < ref.units.size(); ++k) {
    std::vector<uint8_t> unit(ref.unit(k).data(), ref.unit(k).data() + ref.unit(k).size());
    for (int trial = 0; trial < 3; ++trial) {
      std::vector<uint8_t> broken = unit;
      seed = seed * 1103515245u + 12345u;
      if (trial == 0) broken.resize(broken.size() * ((seed >> 8) % 100) / 100);
      else for (int f = 0; f < 4 && !broken.empty(); ++f) {
        seed = seed * 1103515245u + 12345u;
        broken[(seed >> 4) % broken.size()] ^= uint8_t(1u << ((seed >> 24) % 8));
      }
      if (broken.empty()) continue;
      (void)feed(*d, ConstByteView(broken.data(), broken.size()), int64_t(k), &out);
    }
  }
  d->flush();
  drain(*d, &out);
  // Afterwards the stream from the start decodes as before.
  d->reset();
  drain(*d, &out);
  rig.mfx.reset_decoder();
  rig.mfx.allow_missing = false;
  rig.mfx.problems = 0;
  Output again;
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(rig.mfx.problems, 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

}  // namespace

int main() {
  const char* streams[] = {"tests/data/h264_cavlc.h264",        "tests/data/h264_bframes.h264",       "tests/data/h264_intra.h264",
                           "tests/data/h264_cqm.h264",          "tests/data/h264_ltr.h264",           "tests/data/h264_noise.h264",
                           "tests/data/h264_dxva_pyramid.h264", "tests/data/h264_dxva_poc1.h264",     "tests/data/h264_dxva_poc2.h264",
                           "tests/data/h264_fields_cavlc.h264", "tests/data/h264_fields_mmco.h264",   "tests/data/h264_picaff_cabac.h264",
                           "tests/data/h264_mbaff_cabac.h264",  "tests/data/h264_mbaff_cavlc.h264",   "tests/data/h264_paff_mbaff_cabac.h264",
                           "tests/data/h264_mono_cabac.h264",   "tests/data/h264_mono_cavlc.h264",    "tests/data/h264_pcm_cabac.h264",
                           "tests/data/h264_pcm_cavlc.h264",    "tests/data/h264_mbaff_ci.h264"};
  for (const VideoChip& chip : {kIvb, kByt, kHsw, kHswA}) {
    printf("streams %s\n", chip.name);
    for (const char* s : streams) compare_stream(chip, s, false);
  }
  printf("streams swizzled\n");
  compare_stream(kIvb, "tests/data/h264_bframes.h264", true);
  compare_stream(kHsw, "tests/data/h264_paff_mbaff_cabac.h264", true);
  printf("gaps in frame_num\n");
  compare_stream(kIvb, "tests/data/h264_dxva_gaps.h264", false, true);
  compare_stream(kHsw, "tests/data/h264_dxva_gaps_p.h264", false, true);
  test_frame_stores();
  test_hang(kIvb);
  test_hang(kHsw);
  test_suspend_and_lifetime(kByt);
  test_allocation_failures();
  test_damaged_input();
  if (g_failed != 0) {
    printf("IntelGen7AvcTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7AvcTest: all checks passed\n");
  return 0;
}
