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

// The video engine's MPEG-2 sessions of the Gen7 unit (status file I2; docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13 and the
// Video companion sections 1, 2 and 4), through the driver instance on the board model (tests/FakeIntelGen7Board.hpp) on Ivy Bridge,
// Bay Trail and Haswell (both command forms):
//
//  - the Y-tile walk and its bit-6 swizzle, the NV12 layouts and the detile / tile round trip;
//  - the video device: info(), the codecs it serves, the refusals;
//  - a stand-in for the MFX engine (written from the Video and MediaCommands companions, not from the driver) runs every batch the
//    sessions put on the video ring: it walks the batch in the session's PPGTT, checks the flush, the pipe mode, the Y-tiled NV12
//    surface, the buffer addresses (every one mapped), the picture state and both quantiser matrices against what a separate CPU
//    decoder reports for the same picture, every slice object (its bytes in the bitstream buffer, positions, counts, quantiser, the
//    last-slice bits), the reference slots against the surfaces it painted for the CPU decoder's references; then it "decodes" by
//    writing the CPU decoder's picture (its field's lines for a field picture) into the output surface, tiled as the engine does
//    (swizzled when the GT swizzles). The sessions must hand back exactly the CPU decoder's frames, in the same order;
//  - failure paths: a hung batch (the picture is grey and counted, the heartbeat resets the engine, the stream decodes again after
//    reset()), a suspended engine, a session that outlives the instance, every allocation of a session's first picture failing in
//    turn (nothing left behind, the picture counted as failed).
//
// This does not show that the real engine decodes anything: the commands follow the Video companion, as far as it is known.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mpeg2Decoder.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"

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

// Splits an elementary stream before each picture's headers (a sequence, group or picture header after slices starts a unit).
std::vector<std::pair<size_t, size_t>> split_pictures(const std::vector<uint8_t>& d) {
  std::vector<std::pair<size_t, size_t>> units;
  size_t begin = 0;
  bool slices = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if ((code == 0xB3 || code == 0xB8 || code == 0x00) && slices) {
      units.push_back({begin, i});
      begin = i;
      slices = false;
    }
    if (code >= 0x01 && code <= 0xAF) slices = true;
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
bool feed(IVideoDecoder& dec, ConstByteView unit, int64_t pts, Output* out) {
  VideoPacket p;
  p.data = unit;
  p.pts_us = pts;
  SubmitResult r = dec.submit(p);
  if (r == SubmitResult::Full) {
    drain(dec, out);
    r = dec.submit(p);
  }
  drain(dec, out);
  return r == SubmitResult::Accepted;
}

// What the CPU decoder says of each picture it decodes (a field is a picture).
struct RefPicture {
  mpeg2::PictureHeader pic;
  bool second_field = false;
  uint8_t intra[64] = {}, non_intra[64] = {};
  int forward = -1, backward = -1;   // by position in the stream
  uint32_t mb_width = 0, mb_height = 0;
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {};
  std::vector<std::vector<uint8_t>> slices;
  std::vector<mpeg2::SliceInfo> info;
};

class Observer final : public mpeg2::IFrameObserver {
 public:
  std::vector<RefPicture> pictures;
  void picture_decoded(const mpeg2::OffloadPicture& o) override {
    RefPicture r;
    r.pic = *o.pic;
    r.second_field = o.second_field;
    memcpy(r.intra, o.intra_matrix, 64);
    memcpy(r.non_intra, o.non_intra_matrix, 64);
    r.mb_width = uint32_t(o.seq->mb_width);
    r.mb_height = uint32_t(o.seq->mb_height);
    if (o.forward_slot >= 0) r.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) r.backward = owner_[o.backward_slot];
    for (int c = 0; c < 3; ++c) {
      const uint32_t h = c == 0 ? r.mb_height * 16 : r.mb_height * 8;
      r.stride[c] = uint32_t(o.stride[c]);
      r.plane[c].assign(o.plane[c].data(), o.plane[c].data() + uint64_t{r.stride[c]} * h);
    }
    for (const ConstByteView& s : o.slices) r.slices.emplace_back(s.data(), s.data() + s.size());
    for (const mpeg2::SliceInfo& i : o.slice_info) r.info.push_back(i);
    owner_[o.slot] = int(pictures.size());
    pictures.push_back(std::move(r));
  }

 private:
  int owner_[mpeg2::kPoolSize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

struct Reference {
  std::vector<uint8_t> file;
  std::vector<std::pair<size_t, size_t>> units;
  Output out;
  Observer observer;
  ConstByteView unit(size_t k) const { return ConstByteView(file.data() + units[k].first, units[k].second - units[k].first); }
};

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/mpeg2_%s.m2v", name);
  ref->file = read_file(path);
  if (ref->file.empty()) return false;
  ref->units = split_pictures(ref->file);
  Mpeg2Decoder dec(a);
  dec.set_frame_observer(&ref->observer);
  for (size_t k = 0; k < ref->units.size(); ++k) {
    (void)dec.decode(ref->unit(k), int64_t(k) * 1000);
    VideoFrame f;
    while (dec.receive(&f)) keep(f, &ref->out);
  }
  dec.flush();
  VideoFrame f;
  while (dec.receive(&f)) keep(f, &ref->out);
  return !ref->out.frames.empty();
}

// ------------------------------------------------------------------------------------------------- the MFX engine stand-in

// DW0 bits 31:16 of the commands (Video companion section 1: 3 << 29 | pipeline << 27 | opcode << 24 | A << 21 | B << 16).
constexpr uint32_t op(uint32_t pipeline, uint32_t opcode, uint32_t a, uint32_t b) { return (3u << 13) | (pipeline << 11) | (opcode << 8) | (a << 5) | b; }
constexpr uint32_t kPipeModeSelect = op(2, 0, 0, 0), kSurfaceState = op(2, 0, 0, 1), kPipeBufAddr = op(2, 0, 0, 2), kIndObjBase = op(2, 0, 0, 3),
                   kBspBufBase = op(2, 0, 0, 4), kQmState = op(2, 0, 0, 7), kMpeg2PicState = op(2, 3, 0, 0), kMpeg2BsdObject = op(2, 3, 1, 8);

uint32_t bits(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((1u << (high - low + 1)) - 1u); }

struct FakeMfx {
  const Reference* reference = nullptr;
  IntelGen7VideoEngine* engine = nullptr;
  bool haswell = false, long_form = false, swizzle = false;
  bool hang_next = false;   // the next batch hangs the engine
  std::map<uint32_t, int> painted;   // surface address -> the picture (by position in the stream) painted in it
  size_t next = 0;
  int batches = 0, problems = 0;

  void problem(const char* what) {
    ++problems;
    printf("  fake MFX (picture %zu): %s\n", next, what);
  }
  uint8_t* host(uint32_t address, uint64_t bytes) {
    if (engine == nullptr || engine->space() == nullptr) return nullptr;
    const Optional<uint64_t> first = engine->space()->translate(address);
    const Optional<uint64_t> last = engine->space()->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;   // one contiguous buffer
    return reinterpret_cast<uint8_t*>(first.value());   // bus addresses are host pointers (DmaArena)
  }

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
    if (next >= reference->observer.pictures.size()) {
      problem("more pictures than the CPU decoder decoded");
      return true;
    }
    const RefPicture& ref = reference->observer.pictures[next];
    uint32_t pms = 0, surf[6] = {}, out_pre = 0, out_post = 0, refs[16] = {}, bitstream = 0, bsd_mpc = 0, pic[13] = {};
    uint8_t qm[2][64] = {};
    bool have_qm[2] = {false, false}, have_pic = false, flushed = false;
    struct Slice { uint32_t length, offset, w3, w4; };
    std::vector<Slice> slices;
    size_t i = 0;
    for (int guard = 0; guard < 100000; ++guard) {
      const uint32_t h = d[i];
      if (h == 0) { ++i; continue; }
      if (h == 0x05000000u) break;                                  // MI_BATCH_BUFFER_END
      if ((h >> 29) == 0) {                                          // MI_FLUSH_DW
        if (((h >> 23) & 0x3f) == 0x26) flushed = i == 0 && (h & (1u << 7)) != 0;
        i += (h & 0x3f) + 2;
        continue;
      }
      const size_t len = (h & 0xfff) + 2;
      const uint32_t* c = d + i;
      switch (h >> 16) {
        case kPipeModeSelect: pms = c[1]; break;
        case kSurfaceState: for (int k = 0; k < 6; ++k) surf[k] = c[k]; break;
        case kPipeBufAddr:
          if (len != (long_form ? 61u : 24u)) problem("PIPE_BUF_ADDR_STATE length");
          out_pre = c[1];
          out_post = long_form ? c[4] : c[2];
          for (int k = 0; k < 16; ++k) refs[k] = long_form ? c[19 + 2 * k] : c[7 + k];
          break;
        case kBspBufBase:
          if (len != (long_form ? 10u : 4u)) problem("BSP_BUF_BASE_ADDR_STATE length");
          bsd_mpc = c[1];
          break;
        case kIndObjBase:
          if (len != (long_form ? 26u : 11u)) problem("IND_OBJ_BASE_ADDR_STATE length");
          bitstream = c[1];
          if ((long_form ? c[4] : c[2]) != 0x80000000u) problem("bitstream upper bound");
          break;
        case kMpeg2PicState:
          if (len != 13) problem("MPEG2_PIC_STATE length");
          for (int k = 0; k < 13; ++k) pic[k] = c[k];
          have_pic = true;
          break;
        case kQmState: {
          const uint32_t type = c[1];
          if (type > 1) { problem("QM type"); break; }
          for (int k = 0; k < 64; ++k) qm[type][k] = uint8_t(c[2 + k / 4] >> (8 * (k % 4)));
          have_qm[type] = true;
          break;
        }
        case kMpeg2BsdObject:
          if (len != 5) problem("MFD_MPEG2_BSD_OBJECT length");
          slices.push_back({c[1], c[2], c[3], c[4]});
          break;
        default: problem("unexpected command"); break;
      }
      i += len;
    }
    // Rules 2 to 6 and section 4.
    if (!flushed) problem("the batch does not start with the video-cache flush");
    if (bits(pms, 0, 3) != 0 || bits(pms, 4, 4) != 0 || bits(pms, 8, 8) != 1 || bits(pms, 9, 9) != 0 || bits(pms, 15, 16) != 0 || bits(pms, 17, 17) != 1)
      problem("PIPE_MODE_SELECT");
    const uint32_t width = ref.mb_width * 16, height = ref.mb_height * 16;
    const uint32_t pitch = bits(surf[3], 3, 19) + 1, chroma_row = bits(surf[4], 0, 14);
    if (bits(surf[2], 4, 17) + 1 != width || bits(surf[2], 18, 31) + 1 != height || bits(surf[3], 0, 1) != 3 || bits(surf[3], 27, 27) != 1 ||
        bits(surf[3], 28, 31) != 4 || pitch % 128 != 0 || pitch < width || chroma_row < height || chroma_row % 32 != 0 || surf[5] != 0)
      problem("SURFACE_STATE");
    if (out_pre == 0 || out_post != 0 || bitstream == 0 || bsd_mpc == 0 || bitstream % 4096 != 0) problem("buffer addresses");
    if (host(bsd_mpc, ref.mb_width * 96) == nullptr) problem("BSD/MPC row store not mapped");
    // The picture state against the CPU decoder's headers.
    const mpeg2::PictureHeader& p = ref.pic;
    if (!have_pic || bits(pic[1], 6, 6) != uint32_t(p.alternate_scan) || bits(pic[1], 7, 7) != uint32_t(p.intra_vlc_format) ||
        bits(pic[1], 8, 8) != uint32_t(p.q_scale_type) || bits(pic[1], 9, 9) != uint32_t(p.concealment_motion_vectors) ||
        bits(pic[1], 10, 10) != uint32_t(p.frame_pred_frame_dct) || bits(pic[1], 11, 11) != uint32_t(p.top_field_first) ||
        bits(pic[1], 12, 13) != uint32_t(p.structure) || bits(pic[1], 14, 15) != uint32_t(p.intra_dc_precision) ||
        bits(pic[1], 16, 19) != uint32_t(p.f_code[0][0]) || bits(pic[1], 20, 23) != uint32_t(p.f_code[0][1]) ||
        bits(pic[1], 24, 27) != uint32_t(p.f_code[1][0]) || bits(pic[1], 28, 31) != uint32_t(p.f_code[1][1]))
      problem("MPEG2_PIC_STATE DW1");
    if (bits(pic[2], 9, 11) != uint32_t(p.type)) problem("picture coding type");
    if (bits(pic[3], 0, 7) + 1 != ref.mb_width || bits(pic[3], 16, 23) + 1 != ref.mb_height) problem("picture size in macroblocks");
    if (bits(pic[3], 31, 31) != (haswell ? 1u : 0u)) problem("Haswell slice concealment disable");
    if (!have_qm[0] || !have_qm[1] || memcmp(qm[0], ref.intra, 64) != 0 || memcmp(qm[1], ref.non_intra, 64) != 0) problem("quantiser matrices");
    // The references: the surfaces painted with the pictures the CPU decoder predicted from (section 4 step 2).
    const auto picture_in = [&](uint32_t a) {
      const auto f = painted.find(a);
      return f == painted.end() ? -2 : f->second;
    };
    const bool field = p.structure != mpeg2::kFramePicture;
    if (p.type == mpeg2::kPictureI) {
      for (uint32_t r : refs) if (r != 0) problem("an I picture with references");
    } else {
      const int fwd = ref.forward >= 0 ? ref.forward : (ref.second_field ? int(next) - 1 : -1);
      const int bwd = p.type == mpeg2::kPictureB ? ref.backward : fwd;
      if (p.type == mpeg2::kPictureP && ref.second_field) {
        const uint32_t own = p.structure == mpeg2::kBottomField ? 0u : 2u;
        if (refs[own] != out_pre || picture_in(refs[own + 1]) < 0) problem("second field references");
      } else {
        if (picture_in(refs[0]) != fwd || picture_in(refs[1]) != bwd) problem("reference slots 0 and 1");
        if (!p.frame_pred_frame_dct && (picture_in(refs[2]) != fwd || picture_in(refs[3]) != bwd)) problem("reference slots 2 and 3");
      }
      for (int k = 4; k < 16; ++k) if (refs[k] != 0) problem("reference slots 4 to 15");
      if (p.frame_pred_frame_dct && (refs[2] != 0 || refs[3] != 0)) problem("slots 2 and 3 without field prediction");
    }
    // Every slice in the bitstream buffer and in the picture.
    if (slices.size() != ref.slices.size()) problem("slice count");
    const uint32_t rows = field ? ref.mb_height / 2 : ref.mb_height;
    for (size_t k = 0; k < slices.size() && k < ref.slices.size(); ++k) {
      const Slice& s = slices[k];
      const mpeg2::SliceInfo& info = ref.info[k];
      const std::vector<uint8_t>& bytes = ref.slices[k];
      const uint32_t skip = info.mb_bit_offset >> 3;
      const uint8_t* at = host(bitstream + s.offset, s.length);
      if (at == nullptr || s.length == 0 || s.length > bytes.size() - skip || memcmp(at, bytes.data() + skip, s.length) != 0) problem("slice bytes");
      if (!haswell && s.length != bytes.size() - skip) problem("Ivy Bridge slice length (no start code inside a slice)");
      const bool last = k + 1 == slices.size();
      const uint32_t h = haswell ? bits(s.w3, 24, 31) : bits(s.w3, 24, 30), v = haswell ? bits(s.w3, 16, 23) : bits(s.w3, 16, 22);
      const uint32_t count = haswell ? bits(s.w3, 8, 15) : bits(s.w3, 8, 14);
      const uint32_t next_v = last ? rows : uint32_t(ref.info[k + 1].mb_row), next_h = last ? 0u : uint32_t(ref.info[k + 1].mb_col);
      if (h != uint32_t(info.mb_col) || v != uint32_t(info.mb_row) || count != (next_v * ref.mb_width + next_h) - (v * ref.mb_width + h) ||
          bits(s.w3, 0, 2) != (info.mb_bit_offset & 7) || bits(s.w3, 3, 3) != uint32_t(last) || bits(s.w3, 5, 5) != uint32_t(last) ||
          bits(s.w4, 24, 28) != uint32_t(info.quantiser_scale_code))
        problem("slice object");
      if (haswell && (bits(s.w4, 0, 7) != next_h || bits(s.w4, 8, 16) != next_v)) problem("Haswell next slice position");
    }
    // Decode: the CPU decoder's picture into the output surface.
    Gen7Nv12Layout l;
    l.width = width;
    l.height = height;
    l.pitch = pitch;
    l.chroma_row = chroma_row;
    l.chroma_rows = (height / 2 + 31) / 32 * 32;
    l.bytes = uint64_t{pitch} * (chroma_row + l.chroma_rows);
    uint8_t* surface = host(out_pre, l.bytes);
    if (surface == nullptr) {
      problem("output surface not mapped");
    } else {
      const uint32_t first = field && p.structure == mpeg2::kBottomField ? 1 : 0, step = field ? 2 : 1;
      const bool ok = gen7_tile_nv12(ByteView(surface, l.bytes), l, swizzle, ConstByteView(ref.plane[0].data(), ref.plane[0].size()), ref.stride[0],
                                     ConstByteView(ref.plane[1].data(), ref.plane[1].size()), ref.stride[1],
                                     ConstByteView(ref.plane[2].data(), ref.plane[2].size()), ref.stride[2], first, step);
      if (!ok) problem("painting the surface");
    }
    painted[out_pre] = int(next);
    ++next;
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
    mfx.haswell = c.haswell;
    mfx.long_form = c.haswell && c.revision >= 2;
    mfx.swizzle = swizzle;
    if (gen7()->video_part()) mfx.engine = gen7()->video_part()->engine();
    board.on_batch = [this](uint32_t base, uint32_t, uint32_t address) { return base != kVideoBase || mfx.reference == nullptr || mfx.run(address); };
  }
  ~Rig() { board.on_batch = nullptr; }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
  IVideoCodecDevice* video() { return instance ? instance->video_codec() : nullptr; }
};

DecoderConfig i420(VideoCodec codec = VideoCodec::Mpeg2) {
  DecoderConfig c;
  c.codec = codec;
  c.output = PixelFormat::I420;
  return c;
}

// ------------------------------------------------------------------------------------------------- tests

void test_tiling() {
  // The Y-tile walk: 16-byte columns of 32 rows, tiles of 128 x 32 bytes left to right.
  CHECK_EQ(gen7_y_tile_offset(256, 0, 0, false), 0);
  CHECK_EQ(gen7_y_tile_offset(256, 15, 0, false), 15);
  CHECK_EQ(gen7_y_tile_offset(256, 16, 0, false), 512);
  CHECK_EQ(gen7_y_tile_offset(256, 0, 1, false), 16);
  CHECK_EQ(gen7_y_tile_offset(256, 127, 31, false), 7 * 512 + 31 * 16 + 15);
  CHECK_EQ(gen7_y_tile_offset(256, 128, 0, false), 4096);
  CHECK_EQ(gen7_y_tile_offset(256, 0, 32, false), 8192);
  // Bit 6 takes bit 6 xor bit 9.
  CHECK_EQ(gen7_y_tile_offset(256, 0, 4, true), 64);           // offset 64: bit 9 clear
  CHECK_EQ(gen7_y_tile_offset(256, 16, 0, true), 512 + 64);    // offset 512: bit 9 set
  CHECK_EQ(gen7_y_tile_offset(256, 16, 4, true), 512);         // 576: both set
  // Layouts.
  Gen7Nv12Layout l;
  CHECK(gen7_nv12_layout(96, 64, &l));
  CHECK_EQ(l.pitch, 128);
  CHECK_EQ(l.chroma_row, 64);
  CHECK_EQ(l.chroma_rows, 32);
  CHECK_EQ(l.bytes, 128 * 96);
  CHECK(gen7_nv12_layout(4096, 4096, &l));
  CHECK(!gen7_nv12_layout(4098, 16, &l));
  CHECK(!gen7_nv12_layout(16, 0, &l));
  CHECK(!gen7_nv12_layout(15, 16, &l));
  CHECK(gen7_nv12_layout(90, 54, &l));
  CHECK_EQ(l.chroma_row, 64);
  const MfxSurface s = gen7_nv12_surface(l, 0x10000);
  CHECK(check_mfx_surface(s) == intel_mem::MemStatus::Ok);
  // Round trip, both swizzles, frame and fields.
  for (bool swizzle : {false, true}) {
    CHECK(gen7_nv12_layout(272, 48, &l));
    std::vector<uint8_t> tiled(l.bytes, 0), y(300 * 48), u(150 * 24), v(150 * 24), y2(300 * 48), u2(150 * 24), v2(150 * 24);
    for (size_t k = 0; k < y.size(); ++k) y[k] = uint8_t(k * 7 + 1);
    for (size_t k = 0; k < u.size(); ++k) u[k] = uint8_t(k * 3 + 5), v[k] = uint8_t(k * 11 + 9);
    CHECK(gen7_tile_nv12(ByteView(tiled.data(), tiled.size()), l, swizzle, ConstByteView(y.data(), y.size()), 300, ConstByteView(u.data(), u.size()), 150,
                         ConstByteView(v.data(), v.size()), 150, 0, 1));
    CHECK(gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, swizzle, Gen7Plane{ByteView(y2.data(), y2.size()), 300},
                           Gen7Plane{ByteView(u2.data(), u2.size()), 150}, Gen7Plane{ByteView(v2.data(), v2.size()), 150}, 0, 1));
    bool same = true;
    for (uint32_t row = 0; row < 48; ++row) same &= memcmp(&y[row * 300], &y2[row * 300], 272) == 0;
    for (uint32_t row = 0; row < 24; ++row) same &= memcmp(&u[row * 150], &u2[row * 150], 136) == 0 && memcmp(&v[row * 150], &v2[row * 150], 136) == 0;
    CHECK(same);
    // The second byte of row 0's chroma is V at the chroma row.
    CHECK_EQ(tiled[gen7_y_tile_offset(l.pitch, 1, l.chroma_row, swizzle)], v[0]);
    // A bottom-field read touches only odd lines.
    std::vector<uint8_t> y3(300 * 48, 0xEE);
    CHECK(gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, swizzle, Gen7Plane{ByteView(y3.data(), y3.size()), 300},
                           Gen7Plane{ByteView(u2.data(), u2.size()), 150}, Gen7Plane{ByteView(v2.data(), v2.size()), 150}, 1, 2));
    CHECK(y3[0] == 0xEE && y3[300] == y[300] && y3[600] == 0xEE);
  }
  // Refusals: a plane too small, a surface too small, a bad walk.
  CHECK(gen7_nv12_layout(64, 32, &l));
  std::vector<uint8_t> tiled(l.bytes), y(64 * 32), u(32 * 16), v(32 * 16);
  const Gen7Plane py{ByteView(y.data(), y.size()), 64}, pu{ByteView(u.data(), u.size()), 32}, pv{ByteView(v.data(), v.size()), 32};
  CHECK(gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, false, py, pu, pv, 0, 1));
  CHECK(!gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size() - 1), l, false, py, pu, pv, 0, 1));
  CHECK(!gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, false, Gen7Plane{ByteView(y.data(), y.size() - 1), 64}, pu, pv, 0, 1));
  CHECK(!gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, false, Gen7Plane{ByteView(y.data(), y.size()), 63}, pu, pv, 0, 1));
  CHECK(!gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, false, py, pu, pv, 2, 2));
  CHECK(!gen7_detile_nv12(ConstByteView(tiled.data(), tiled.size()), l, false, py, pu, pv, 0, 3));
}

void test_device(const VideoChip& chip) {
  printf("device %s\n", chip.name);
  Rig rig(chip);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const VideoCodecInfo& info = video->info();
  CHECK(info.hardware_engine && info.accelerated);
  const uint32_t codecs = codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1) | codec_mask(VideoCodec::Mjpeg);
  CHECK_EQ(info.decode_codecs, codecs);
  CHECK_EQ(info.accelerated_decode_codecs, codecs);
  CHECK_EQ(info.encode_codecs, codec_mask(VideoCodec::H264));   // the encoder session (IntelGen7AvcEncodeTest)
  CHECK_EQ(info.accelerated_encode_codecs, codec_mask(VideoCodec::H264));
  CHECK_EQ(info.max_width, 4096);
  CHECK(video->can_decode(VideoCodec::Mpeg2) && video->can_decode(VideoCodec::H264) && video->can_decode(VideoCodec::Vc1) &&
        !video->can_decode(VideoCodec::Vp9) && video->can_encode(VideoCodec::H264) && !video->can_encode(VideoCodec::Mpeg2));
  CHECK(strstr(video->name(), chip.haswell ? "Haswell" : chip.bay_trail ? "Bay Trail" : "Ivy Bridge") != nullptr);
  CHECK(strstr(video->engine_summary(), "MPEG-2") != nullptr);
  // Refusals: another codec, a size past the engine's, a codec configuration, an encoder of no size or of another codec.
  CHECK(!video->create_decoder(i420(VideoCodec::Vp9)));
  CHECK(!video->create_decoder(i420(VideoCodec::Hevc)));
  DecoderConfig big = i420();
  big.width = 4112;
  CHECK(!video->create_decoder(big));
  DecoderConfig with_config = i420();
  const uint8_t record[4] = {1, 2, 3, 4};
  with_config.codec_config = ConstByteView(record, 4);
  CHECK(!video->create_decoder(with_config));
  EncoderConfig e;
  e.codec = VideoCodec::H264;
  CHECK(!video->create_encoder(e));
  e.codec = VideoCodec::Mpeg2;
  e.width = 64;
  e.height = 48;
  CHECK(!video->create_encoder(e));
  UniquePointer<IVideoDecoder> d = video->create_decoder(i420());
  CHECK(d);
  if (d) {
    CHECK(d->codec() == VideoCodec::Mpeg2);
    CHECK(d->output_format().width == 0);
    IntelGen7Mpeg2Decoder* m = static_cast<IntelGen7Mpeg2Decoder*>(d.get());
    CHECK_EQ(m->max_mbs(), chip.haswell ? 255 : 127);
  }
  // Two sessions at once share the engine.
  UniquePointer<IVideoDecoder> d2 = video->create_decoder(i420());
  CHECK(d2);
  // The space is the engine's own and the instance gives the device only while it runs.
  CHECK(rig.gen7()->video_part()->engine()->space() != nullptr);
  d = UniquePointer<IVideoDecoder>();
  d2 = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
  CHECK(rig.video() == nullptr);
  // Not wanted: not made.
  Rig off(chip);
  off.instance->stop();
  off.gen7()->set_video(false);
  CHECK(off.instance->start());
  CHECK(off.video() == nullptr);
  off.instance->stop();
}

// One stream through a session; compares every frame with the CPU decoder's.
void compare_stream(const VideoChip& chip, const char* name, bool swizzle) {
  Rig rig(chip, swizzle);
  Reference ref;
  if (!make_reference(rig.arena, name, &ref)) {
    printf("FAILED: no reference for %s\n", name);
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  UniquePointer<IVideoDecoder> d = video->create_decoder(i420());
  CHECK(d);
  if (!d) return;
  Output out;
  for (size_t k = 0; k < ref.units.size(); ++k) CHECK(feed(*d, ref.unit(k), int64_t(k) * 1000, &out));
  d->flush();
  drain(*d, &out);
  IntelGen7Mpeg2Decoder* m = static_cast<IntelGen7Mpeg2Decoder*>(d.get());
  const bool same = out.frames == ref.out.frames && out.pts == ref.out.pts;
  if (!same || rig.mfx.problems != 0 || m->pictures_failed() != 0)
    printf("FAILED %s %s%s: %zu/%zu frames, %d problems, %llu decoded, %llu failed (%s)\n", chip.name, name, swizzle ? " swizzled" : "", out.frames.size(),
           ref.out.frames.size(), rig.mfx.problems, (unsigned long long)m->pictures_decoded(), (unsigned long long)m->pictures_failed(),
           gen7_video_failure_name(m->last_failure()));
  CHECK(same);
  CHECK_EQ(rig.mfx.problems, 0);
  CHECK_EQ(m->pictures_failed(), 0);
  CHECK_EQ(m->pictures_decoded(), ref.observer.pictures.size());
  CHECK_EQ(rig.mfx.next, ref.observer.pictures.size());
  CHECK_EQ(d->statistics().errors, 0);
  CHECK_EQ(d->statistics().frames, ref.out.frames.size());
  CHECK(d->output_format().width > 0 && d->output_format().pixel_format == PixelFormat::I420);
  // Every batch went to the video ring as a non-privileged PPGTT batch (MI_BATCH_BUFFER_START bit 8).
  uint32_t video_batches = 0;
  for (const FakeIntelGen7Board::BatchStart& b : rig.board.batches())
    if (b.engine_base == kVideoBase) {
      ++video_batches;
      CHECK((b.dw0 & (1u << 8)) != 0);
    }
  CHECK_EQ(video_batches, ref.observer.pictures.size());
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// A hung batch: the picture is grey and counted; after the heartbeat's reset and reset() the stream decodes again.
void test_hang(const VideoChip& chip) {
  printf("hang %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "ibp", &ref)) {
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(i420()) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7Mpeg2Decoder* m = static_cast<IntelGen7Mpeg2Decoder*>(d.get());
  Output out;
  rig.mfx.hang_next = true;
  (void)feed(*d, ref.unit(0), 0, &out);
  (void)feed(*d, ref.unit(1), 1000, &out);   // the first picture completes when the second starts
  CHECK(m->pictures_failed() >= 1);
  CHECK(m->last_failure() == Gen7VideoFailure::JobFailed || m->last_failure() == Gen7VideoFailure::SubmitRefused ||
        m->last_failure() == Gen7VideoFailure::Refused);
  CHECK(d->statistics().errors >= 1);
  for (int i = 0; i < 8 && rig.board.hung(kVideoBase); ++i) {
    rig.time.advance(kDefaultHeartbeatMs * 1000 + 1000);
    rig.gen7()->tick_once();
  }
  CHECK(!rig.board.hung(kVideoBase));
  // The stream again from the start.
  d->reset();
  drain(*d, &out);
  rig.mfx.next = 0;
  rig.mfx.painted.clear();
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

// Suspended: pictures are refused (grey, counted); after resume they decode. A session that outlives the instance is refused.
void test_suspend_and_lifetime(const VideoChip& chip) {
  printf("suspend %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "intra", &ref)) {
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(i420()) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7Mpeg2Decoder* m = static_cast<IntelGen7Mpeg2Decoder*>(d.get());
  Output out;
  // A suspended engine refuses the sequence: the CPU decoder decodes it (whole sequences at a time), and the engine sees nothing.
  rig.gen7()->video_part()->suspend();
  CHECK(!rig.gen7()->video_part()->engine()->usable());
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &out);
  d->flush();
  drain(*d, &out);
  CHECK(out.frames == ref.out.frames);
  CHECK_EQ(m->pictures_decoded(), 0);
  CHECK_EQ(m->pictures_failed(), 0);
  CHECK_EQ(rig.mfx.batches, 0);
  rig.gen7()->video_part()->resume();
  // Through the instance's power path.
  CHECK(rig.instance->suspend());
  CHECK(!rig.gen7()->video_part()->engine()->usable());
  CHECK(rig.instance->resume());
  CHECK(rig.gen7()->video_part()->engine()->usable());
  d->reset();
  drain(*d, &out);
  rig.mfx.next = 0;
  rig.mfx.painted.clear();
  Output again;
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(rig.mfx.problems, 0);
  CHECK(m->pictures_decoded() > 0);
  // The instance stops with the session open: the engine is gone, the next sequence goes to the CPU, and the session goes away
  // cleanly afterwards.
  rig.instance->stop();
  const uint64_t decoded = m->pictures_decoded();
  const int batches = rig.mfx.batches;
  d->reset();
  Output after;
  for (size_t k = 0; k < ref.units.size(); ++k) (void)feed(*d, ref.unit(k), int64_t(k) * 1000, &after);
  d->flush();
  drain(*d, &after);
  CHECK(after.frames == ref.out.frames);
  CHECK_EQ(m->pictures_decoded(), decoded);
  CHECK_EQ(rig.mfx.batches, batches);
  d = UniquePointer<IVideoDecoder>();
}

// Every allocation of a session's first picture failing in turn: the picture is counted as failed, nothing is left behind, and the
// session decodes the next stream start once memory is back.
void test_allocation_failures() {
  printf("allocation failures\n");
  Rig rig(kIvb);
  Reference ref;
  if (!make_reference(rig.arena, "intra", &ref)) {
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
  const uint64_t tables_before = rig.gen7()->video_part()->engine()->space()->page_tables();
  bool reached_success = false;
  for (uint32_t n = 0; n < 200 && !reached_success; ++n) {
    {
      UniquePointer<IVideoDecoder> d = video->create_decoder(i420());
      if (!d) continue;
      IntelGen7Mpeg2Decoder* m = static_cast<IntelGen7Mpeg2Decoder*>(d.get());
      rig.mfx.next = 0;
      rig.mfx.painted.clear();
      rig.arena.fail_after(n, true);
      Output out;
      (void)feed(*d, ref.unit(0), 0, &out);
      (void)feed(*d, ref.unit(1), 1000, &out);
      rig.arena.clear_failures();
      reached_success = m->pictures_failed() == 0 && m->pictures_decoded() > 0;
      if (!reached_success) CHECK(m->last_failure() == Gen7VideoFailure::OutOfMemory || m->last_failure() == Gen7VideoFailure::Refused);
    }
    // (The page tables the mappings needed stay with the space.)
    const uint64_t tables = rig.gen7()->video_part()->engine()->space()->page_tables() - tables_before;
    CHECK_EQ(rig.arena.live_device_allocations(), device_before + tables);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
  }
  CHECK(reached_success);
  rig.instance->stop();
}

// The device's own allocations (the engine object, the scratch page and table, the directory, the tables): any one failing leaves
// nothing behind, and the device is made once memory is back.
void test_device_allocation_failures() {
  printf("device allocation failures\n");
  Rig rig(kHsw);
  IntelGen7Device* gt = rig.gen7()->device();
  CHECK(gt != nullptr);
  if (!gt) return;
  bool made = false;
  for (uint32_t n = 0; n < 64 && !made; ++n) {
    const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
    {
      IntelGen7VideoDevice vd(rig.arena, *gt, false);
      rig.arena.fail_after(n);
      made = vd.initialize();
      rig.arena.clear_failures();
      if (made) {
        CHECK(vd.ready());
        CHECK(vd.create_decoder(i420()));
      } else {
        CHECK(vd.failure() == Gen7VideoFailure::OutOfMemory);
        CHECK(!vd.ready());
        CHECK(!vd.create_decoder(i420()));
      }
      vd.shutdown();
    }
    CHECK_EQ(rig.arena.live_device_allocations(), device_before);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
  }
  CHECK(made);
  rig.instance->stop();
}

}  // namespace

int main() {
  test_tiling();
  for (const VideoChip& chip : {kIvb, kByt, kHsw, kHswA}) test_device(chip);
  const char* streams[] = {"intra", "ipp", "ibp", "matrix", "alt", "dc10", "oddsize", "interlaced", "interlaced_bff", "syn_frames", "syn_fields",
                           "syn_fields_bff", "highrate", "lowrate"};
  for (const VideoChip& chip : {kIvb, kByt, kHsw, kHswA}) {
    printf("streams %s\n", chip.name);
    for (const char* s : streams) compare_stream(chip, s, false);
  }
  printf("streams swizzled\n");
  compare_stream(kIvb, "ibp", true);
  compare_stream(kHsw, "interlaced", true);
  test_hang(kIvb);
  test_hang(kHsw);
  test_suspend_and_lifetime(kByt);
  test_allocation_failures();
  test_device_allocation_failures();
  if (g_failed) {
    printf("%d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen7VideoTest: all checks passed\n");
  return 0;
}
