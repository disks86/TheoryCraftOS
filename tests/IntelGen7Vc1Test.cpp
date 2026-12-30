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

// The VC-1 sessions of the Gen7 unit (status file I2; Video companion sections 1, 2 and 5), through the driver instance on the board
// model (tests/FakeIntelGen7Board.hpp) on Ivy Bridge, Bay Trail and Haswell (both command forms):
//
//  - a stand-in for the MFX engine (written from the Video and MediaCommands companions, not from the driver) runs every batch the
//    session puts on the video ring. It walks the batch in the session's PPGTT and checks the flush, PIPE_MODE_SELECT (VC-1, VLD, long
//    format, the post-deblocking output with the loop filter and the pre-deblocking one without, step 1), the Y-tiled NV12 surface,
//    every buffer address (mapped, the sizes of section 2), MFD_VC1_LONG_PIC_STATE word for word against its own reading of the CPU
//    decoder's headers, the bit plane buffer nibble for nibble against the CPU decoder's planes (step 2), the reference slots against
//    the surfaces it painted for the CPU decoder's references (step 3), the intensity compensation of VC1_PRED_PIPE_STATE against the
//    CPU decoder's (step 4), the direct MV buffers (a B picture reads what its backward P picture wrote), and per unit
//    MFD_VC1_BSD_OBJECT: it reads the unit from the bitstream buffer as the engine does (from the start address, removing the
//    emulation-prevention bytes it finds from there on) and the bytes from the bit offset on must be the CPU decoder's macroblock layer
//    (step 5). Then it
//    "decodes" by writing the CPU decoder's picture into the output surface, tiled as the engine does (swizzled when the GT swizzles).
//    The sessions must hand back exactly the CPU decoder's frames, in the same order;
//  - Simple, Main and Advanced profile progressive streams with B pictures, skipped pictures, bit planes, intensity compensation,
//    quantizer changes, overlap smoothing, the loop filter, odd sizes and range mapping (the CPU decoder maps the engine's
//    reconstruction for output), on every chip and command form; interlaced and range-reduced streams stay on the CPU (the engine sees
//    none of their pictures);
//  - the picture-state derivation on made-up headers (every mapping and every refusal);
//  - failure paths: a hung batch (the picture is grey and counted, the heartbeat resets the engine, the stream decodes again after
//    reset()), a suspended engine, the instance stopping under an open session, every allocation of a session's first pictures
//    failing in turn (nothing left behind), a bad sequence header.
//
// This does not show that the real engine decodes anything: the commands follow the Video companion, as far as it is known.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vc1Decoder.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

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
uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

// A stream: the packets as a container gives them, and for Simple and Main profile the sequence header and the size.
struct Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
  ConstByteView packet(size_t k) const { return ConstByteView(packets[k].data(), packets[k].size()); }
};

// An .rcv file (SMPTE 421M annex L): STRUCT_C at 8, the height and width at 12 and 16, the frames from 36 behind 8-byte headers.
bool load_rcv(const std::vector<uint8_t>& d, Stream* s) {
  if (d.size() < 36 || (le32(d, 0) >> 24) != 0xC5 || le32(d, 4) != 4) return false;
  memcpy(s->struct_c, &d[8], 4);
  s->height = le32(d, 12);
  s->width = le32(d, 16);
  for (size_t pos = 36; pos + 8 <= d.size();) {
    const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
    if (n > d.size() - pos - 8) return false;
    s->packets.emplace_back(d.begin() + long(pos + 8), d.begin() + long(pos + 8 + n));
    pos += 8 + n;
  }
  return !s->packets.empty();
}

// An Advanced profile elementary stream, cut before each sequence header, entry point or frame that follows a frame.
bool load_advanced(const std::vector<uint8_t>& d, Stream* s) {
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code < 0x0B || code > 0x0F) continue;
    if (code >= 0x0D && (in_frame || !started)) {
      if (started) s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
    }
    started = true;
    in_frame = code <= 0x0D;
  }
  if (started) s->packets.emplace_back(d.begin() + long(begin), d.end());
  return !s->packets.empty();
}

bool load(const char* name, Stream* s) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/vc1_%s.rcv", name);
  std::vector<uint8_t> d = read_file(path);
  if (!d.empty()) return load_rcv(d, s);
  snprintf(path, sizeof path, "tests/data/vc1_%s.vc1", name);
  d = read_file(path);
  return !d.empty() && load_advanced(d, s);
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
  for (int k = 0; k < 4 && r == SubmitResult::Full; ++k) {
    drain(dec, out);
    r = dec.submit(p);
  }
  drain(dec, out);
  return r == SubmitResult::Accepted;
}

// What the CPU decoder says of each picture it decodes.
struct Expected {
  vc1::SequenceHeader seq;
  vc1::PictureHeader pic;
  int forward = -1, backward = -1;   // by position in the list
  uint32_t mb_width = 0, mb_height = 0;
  std::vector<std::vector<uint8_t>> units;   // without their start codes
  std::vector<vc1::UnitInfo> info;
  std::vector<uint8_t> skip, mv_type, direct, acpred, overflags;
  bool ic = false;
  int ic_scale = 0, ic_shift = 0;
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {};
  // Given to the session: progressive sequences without range reduction (the CPU decoder asks at the sequence header, before an entry
  // point's range mapping, which it applies to the engine's reconstruction for output).
  bool offloaded() const { return !seq.interlace && !seq.rangered; }
  bool engine() const { return offloaded() && !pic.skipped; }   // a batch on the engine (a skipped picture's surface is a copy)
};

class Observer final : public vc1::IFrameObserver {
 public:
  std::vector<Expected> pictures;
  void picture_decoded(const vc1::OffloadPicture& o) override {
    Expected e;
    e.seq = *o.seq;
    e.pic = *o.pic;
    e.mb_width = uint32_t(o.seq->mb_width);
    e.mb_height = uint32_t(o.seq->mb_height);
    for (uint64_t k = 0; k < o.units.size(); ++k) {
      ConstByteView u = o.units[k];
      if (o.seq->profile == vc1::kAdvanced && u.size() >= 4 && u[0] == 0 && u[1] == 0 && u[2] == 1) u = u.subview(4);
      e.units.emplace_back(u.data(), u.data() + u.size());
      e.info.push_back(o.unit_info[k]);
    }
    const auto copy = [](ArrayView<const uint8_t> v, std::vector<uint8_t>* out) { out->assign(v.data(), v.data() + v.size()); };
    copy(o.skip_plane, &e.skip);
    copy(o.mv_type_plane, &e.mv_type);
    copy(o.direct_plane, &e.direct);
    copy(o.acpred_plane, &e.acpred);
    copy(o.overflags_plane, &e.overflags);
    e.ic = o.ic_forward;
    e.ic_scale = o.ic_scale;
    e.ic_shift = o.ic_shift;
    if (o.forward_slot >= 0) e.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) e.backward = owner_[o.backward_slot];
    for (int c = 0; c < 3; ++c) {
      const uint32_t h = c == 0 ? e.mb_height * 16 : e.mb_height * 8;
      e.stride[c] = uint32_t(o.stride[c]);
      e.plane[c].assign(o.plane[c].data(), o.plane[c].data() + uint64_t{e.stride[c]} * h);
    }
    owner_[o.slot] = int(pictures.size());
    pictures.push_back(std::move(e));
  }

 private:
  int owner_[vc1::kPoolSize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

struct Reference {
  Stream stream;
  Observer observer;
  Output out;
  size_t engine_pictures = 0, skipped = 0;
};

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref) {
  if (!load(name, &ref->stream)) return false;
  Vc1Decoder cpu(a);
  if (!ref->stream.advanced && !cpu.configure(ConstByteView(ref->stream.struct_c, 4), ref->stream.width, ref->stream.height)) return false;
  cpu.set_frame_observer(&ref->observer);
  VideoFrame f;
  for (size_t k = 0; k < ref->stream.packets.size(); ++k) {
    if (!cpu.decode(ref->stream.packet(k), int64_t(k) * 40000)) return false;
    while (cpu.receive(&f)) keep(f, &ref->out);
  }
  cpu.flush();
  while (cpu.receive(&f)) keep(f, &ref->out);
  for (const Expected& e : ref->observer.pictures) {
    ref->engine_pictures += e.engine();
    ref->skipped += e.offloaded() && e.pic.skipped;
  }
  return !ref->out.frames.empty();
}

DecoderConfig vc1_config(const Stream& s) {
  DecoderConfig c;
  c.codec = VideoCodec::Vc1;
  c.output = PixelFormat::I420;
  if (!s.advanced) {
    c.codec_config = ConstByteView(s.struct_c, 4);
    c.width = s.width;
    c.height = s.height;
  }
  return c;
}

// ------------------------------------------------------------------------------------------------- the MFX engine stand-in

// DW0 bits 31:16 of the commands (Video companion section 1: 3 << 29 | pipeline << 27 | opcode << 24 | A << 21 | B << 16).
constexpr uint32_t op(uint32_t pipeline, uint32_t opcode, uint32_t a, uint32_t b) { return (3u << 13) | (pipeline << 11) | (opcode << 8) | (a << 5) | b; }
constexpr uint32_t kPipeModeSelect = op(2, 0, 0, 0), kSurfaceState = op(2, 0, 0, 1), kPipeBufAddr = op(2, 0, 0, 2), kIndObjBase = op(2, 0, 0, 3),
                   kBspBufBase = op(2, 0, 0, 4), kVc1PredPipe = op(2, 2, 0, 1), kVc1DirectMode = op(2, 2, 0, 2), kVc1PicState = op(2, 2, 1, 1),
                   kVc1BsdObject = op(2, 2, 1, 8);

uint32_t bits(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((1u << (high - low + 1)) - 1u); }

// The bytes the engine reads from where DW2 points: a 03 after two zeros (counted from there) followed by a byte below 4 is dropped.
std::vector<uint8_t> engine_read(const uint8_t* d, size_t n) {
  std::vector<uint8_t> out;
  for (size_t k = 0; k < n; ++k) {
    if (d[k] == 3 && k >= 2 && d[k - 1] == 0 && d[k - 2] == 0 && k + 1 < n && d[k + 1] < 4) continue;
    out.push_back(d[k]);
  }
  return out;
}
// A stored Advanced profile unit with its prevention bytes removed (SMPTE 421M E.2.1; units below 4 bytes have none).
std::vector<uint8_t> unescape(const std::vector<uint8_t>& in) {
  if (in.size() < 4) return in;
  std::vector<uint8_t> out;
  for (size_t k = 0; k < in.size(); ++k) {
    if (in[k] == 3 && k >= 2 && in[k - 1] == 0 && in[k - 2] == 0 && k + 1 < in.size() && in[k + 1] < 4) {
      out.push_back(in[++k]);
      continue;
    }
    out.push_back(in[k]);
  }
  return out;
}

// The picture state the stand-in expects (Video companion section 5, from the CPU decoder's headers).
void expected_pic_state(const Expected& e, bool dmv_valid, uint32_t w[6]) {
  const vc1::SequenceHeader& s = e.seq;
  const vc1::PictureHeader& p = e.pic;
  for (int k = 0; k < 6; ++k) w[k] = 0;
  const bool adv = s.profile == vc1::kAdvanced;
  w[1] = (e.mb_width - 1) | (e.mb_height - 1) << 16;
  const uint32_t pitch = (e.mb_width + 1) / 2;
  w[2] = uint32_t(adv) | uint32_t(s.resync_marker) << 12 | uint32_t(p.rnd & 1) << 13 | uint32_t(s.quantizer_mode == 0) << 14 |
         uint32_t(dmv_valid) << 15 | (pitch - 1) << 24;
  if (p.skipped) {
    w[3] = 1u << 26;
    w[4] = uint32_t(s.fastuvmc) << 26;
    w[5] = 1u << 11 | 1u << 31;
    return;
  }
  const bool intra = p.type == vc1::kPictureI || p.type == vc1::kPictureBI, inter = !intra;
  bool overlap = false;
  if (s.overlap) {
    if (adv) overlap = (p.type == vc1::kPictureP && p.pq >= 9) || (intra && (p.pq >= 9 || p.condover != vc1::kCondOverNone));
    else overlap = p.pq >= 9 && p.type != vc1::kPictureB;
  }
  const int mode = p.mv_mode == vc1::kMvIntensityComp ? p.mv_mode2 : p.mv_mode;
  const uint32_t interp = inter ? (mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | uint32_t(s.fastuvmc) : 0u;
  w[2] |= uint32_t(overlap) << 4 | uint32_t(s.loop_filter) << 5 | interp << 8;
  // The quantizer within the picture.
  uint32_t alt = 0, config = 0, mask = 0;
  if (s.dquant == 2) {
    alt = uint32_t(p.altpq), config = 1, mask = 15;
  } else if (s.dquant == 1 && p.dquantfrm) {
    alt = uint32_t(p.altpq);
    if (p.dqprofile == vc1::kDqAllMbs) config = p.dqbilevel ? 3 : 2;
    else config = 1, mask = p.dqprofile == vc1::kDqFourEdges ? 15u : p.dqprofile == vc1::kDqSingleEdge ? 1u << p.dqsbedge
                                                                    : p.dqsbedge == 3                 ? 9u : 3u << p.dqsbedge;
  }
  const uint32_t condover = p.condover == vc1::kCondOverAll ? 2 : p.condover == vc1::kCondOverSelect ? 3 : 0;
  const uint32_t bscale = p.type == vc1::kPictureB ? uint32_t(p.bfraction) : 0u;
  w[3] = bscale | uint32_t(p.pq) << 8 | alt << 16 | uint32_t(p.type) << 26 | condover << 29;
  const uint32_t unified = !inter ? 0 : mode == vc1::kMv1Mv ? 1 : mode == vc1::kMv1MvHpel ? 2 : mode == vc1::kMv1MvHpelBilin ? 3 : 0;
  w[4] = uint32_t(p.pquantizer) | uint32_t(p.halfpq) << 1 | config << 2 | mask << 4 | uint32_t(p.mvrange) << 8 | uint32_t(p.dmvrange) << 10 |
         uint32_t(s.fastuvmc) << 26 | unified << 28;
  const bool vst = s.vstransform && inter;
  const uint32_t tt = !vst ? 0 : p.ttfrm == vc1::kTt8x4 ? 1 : p.ttfrm == vc1::kTt4x8 ? 2 : p.ttfrm == vc1::kTt4x4 ? 3 : 0;
  const bool present = (p.type == vc1::kPictureP && (!e.skip.empty() || !e.mv_type.empty())) ||
                       (p.type == vc1::kPictureB && (!e.skip.empty() || !e.direct.empty())) || (intra && (!e.acpred.empty() || !e.overflags.empty()));
  w[5] = uint32_t(p.cbptab) | uint32_t(p.dc_table_index) << 3 | uint32_t(p.c_ac_table_index) << 4 |
         uint32_t(intra ? p.y_ac_table_index : p.c_ac_table_index) << 6 | uint32_t(vst ? p.ttmbf : true) << 11 | tt << 12 |
         uint32_t(p.mv_table_index) << 20 | uint32_t(p.fieldtx_raw) << 24 | uint32_t(p.acpred_raw) << 25 | uint32_t(p.overflags_raw) << 26 |
         uint32_t(p.direct_raw) << 27 | uint32_t(p.skip_raw) << 28 | uint32_t(p.mv_type_raw) << 29 | uint32_t(p.forward_raw) << 30 |
         uint32_t(present) << 31;
}

struct FakeVc1Mfx {
  const Reference* reference = nullptr;
  IntelGen7VideoEngine* engine = nullptr;
  bool long_form = false, swizzle = false;
  bool hang_next = false;
  std::map<uint32_t, int> dmv_written;   // direct MV buffer -> the picture that wrote it
  size_t next = 0;                        // the next picture of the reference (among those the engine gets)
  int batches = 0, problems = 0, with_planes = 0, with_ic = 0, with_dmv = 0, b_pictures = 0, units = 0;

  void problem(const char* what) {
    ++problems;
    if (problems < 40) printf("  fake MFX (picture %zu): %s\n", next, what);
  }
  uint8_t* host(uint32_t address, uint64_t bytes) {
    if (engine == nullptr || engine->space() == nullptr || address == 0 || bytes == 0) return nullptr;
    const Optional<uint64_t> first = engine->space()->translate(address);
    const Optional<uint64_t> last = engine->space()->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(first.value());   // bus addresses are host pointers (DmaArena)
  }
  void restart() {
    next = 0;
    dmv_written.clear();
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
    const std::vector<Expected>& all = reference->observer.pictures;
    while (next < all.size() && !all[next].engine()) ++next;
    if (next >= all.size()) {
      problem("more pictures than the CPU decoder decoded");
      return true;
    }
    const Expected& e = all[next];
    uint32_t pms = 0, surf[6] = {}, out_pre = 0, out_post = 0, intra_row = 0, deblock = 0, refs[16] = {}, bitstream = 0, bsd_mpc = 0, mpr = 0,
             bitplane = 0, pic[6] = {}, pred[6] = {}, dmv_write = 0, dmv_read = 0;
    bool flushed = false, have_pic = false, have_pred = false, have_dmv = false;
    std::vector<std::vector<uint32_t>> objects;
    std::vector<uint32_t> order;
    size_t i = 0;
    for (int guard = 0; guard < 100000; ++guard) {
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
      order.push_back(h >> 16);
      switch (h >> 16) {
        case kPipeModeSelect: pms = c[1]; break;
        case kSurfaceState: for (int k = 0; k < 6; ++k) surf[k] = c[k]; break;
        case kPipeBufAddr:
          if (len != (long_form ? 61u : 24u)) problem("PIPE_BUF_ADDR_STATE length");
          out_pre = c[1];
          out_post = long_form ? c[4] : c[2];
          intra_row = long_form ? c[13] : c[5];
          deblock = long_form ? c[16] : c[6];
          for (int k = 0; k < 16; ++k) refs[k] = long_form ? c[19 + 2 * k] : c[7 + k];
          break;
        case kBspBufBase:
          if (len != (long_form ? 10u : 4u)) problem("BSP_BUF_BASE_ADDR_STATE length");
          bsd_mpc = c[1];
          mpr = long_form ? c[4] : c[2];
          bitplane = long_form ? c[7] : c[3];
          break;
        case kIndObjBase:
          if (len != (long_form ? 26u : 11u)) problem("IND_OBJ_BASE_ADDR_STATE length");
          bitstream = c[1];
          if ((long_form ? c[4] : c[2]) != 0x80000000u) problem("bitstream upper bound");
          break;
        case kVc1PicState:
          if (len != 6) problem("MFD_VC1_LONG_PIC_STATE length");
          for (int k = 0; k < 6; ++k) pic[k] = c[k];
          have_pic = true;
          break;
        case kVc1PredPipe:
          if (len != 6) problem("VC1_PRED_PIPE_STATE length");
          for (int k = 0; k < 6; ++k) pred[k] = c[k];
          have_pred = true;
          break;
        case kVc1DirectMode:
          if (len != (long_form ? 7u : 3u)) problem("VC1_DIRECTMODE_STATE length");
          dmv_write = c[1];
          dmv_read = long_form ? c[4] : c[2];
          have_dmv = true;
          break;
        case kVc1BsdObject:
          if (len != 5) problem("MFD_VC1_BSD_OBJECT length");
          objects.emplace_back(c, c + 5);
          break;
        default: problem("unexpected command"); break;
      }
      i += len;
    }
    // The order of section 5.
    const std::vector<uint32_t> head = {kPipeModeSelect, kSurfaceState, kPipeBufAddr, kBspBufBase, kVc1PicState, kVc1PredPipe, kVc1DirectMode, kIndObjBase};
    if (order.size() < head.size() || !std::equal(head.begin(), head.end(), order.begin())) problem("command order");
    if (!flushed) problem("the batch does not start with the video-cache flush");
    const vc1::PictureHeader& p = e.pic;
    const bool post = e.seq.loop_filter && !p.skipped;
    if (bits(pms, 0, 3) != 1 || bits(pms, 4, 4) != 0 || bits(pms, 8, 8) != uint32_t(!post) || bits(pms, 9, 9) != uint32_t(post) ||
        bits(pms, 15, 16) != 0 || bits(pms, 17, 17) != 1)
      problem("PIPE_MODE_SELECT");
    const uint32_t width = e.mb_width * 16, height = e.mb_height * 16;
    const uint32_t pitch = bits(surf[3], 3, 19) + 1, chroma_row = bits(surf[4], 0, 14);
    if (bits(surf[2], 4, 17) + 1 != width || bits(surf[2], 18, 31) + 1 != height || bits(surf[3], 0, 1) != 3 || bits(surf[3], 27, 27) != 1 ||
        bits(surf[3], 28, 31) != 4 || pitch % 128 != 0 || pitch < width || chroma_row < height || chroma_row % 32 != 0 || surf[5] != 0)
      problem("SURFACE_STATE");
    const uint32_t out = post ? out_post : out_pre;
    if (out == 0 || (post ? out_pre : out_post) != 0 || bitstream == 0 || bitstream % 4096 != 0 || mpr != 0) problem("buffer addresses");
    // Section 2's scratch sizes.
    if (host(intra_row, e.mb_width * 64) == nullptr || host(deblock, e.mb_width * 448) == nullptr || host(bsd_mpc, e.mb_width * 96) == nullptr)
      problem("row stores not mapped");
    // The references (step 3): each slot's surface holds the picture the CPU decoder predicted from (a skipped picture's surface is the
    // session's copy, so the surfaces are compared by their contents).
    Gen7Nv12Layout l;
    l.width = width;
    l.height = height;
    l.pitch = pitch;
    l.chroma_row = chroma_row;
    l.chroma_rows = (height / 2 + 31) / 32 * 32;
    l.bytes = uint64_t{pitch} * (chroma_row + l.chroma_rows);
    const auto holds = [&](uint32_t a, int picture) {
      if (picture < 0) return false;
      const Expected& x = all[size_t(picture)];
      const uint8_t* surface = host(a, l.bytes);
      if (surface == nullptr) return false;
      std::vector<uint8_t> y(uint64_t{width} * height), u(uint64_t{width / 2} * (height / 2)), v(u.size());
      if (!gen7_detile_nv12(ConstByteView(surface, l.bytes), l, swizzle, Gen7Plane{ByteView(y.data(), y.size()), width},
                            Gen7Plane{ByteView(u.data(), u.size()), width / 2}, Gen7Plane{ByteView(v.data(), v.size()), width / 2}, 0, 1))
        return false;
      bool same = true;
      for (uint32_t r = 0; r < height; ++r) same &= memcmp(&y[uint64_t{r} * width], &x.plane[0][uint64_t{r} * x.stride[0]], width) == 0;
      for (uint32_t r = 0; r < height / 2; ++r)
        same &= memcmp(&u[uint64_t{r} * (width / 2)], &x.plane[1][uint64_t{r} * x.stride[1]], width / 2) == 0 &&
                memcmp(&v[uint64_t{r} * (width / 2)], &x.plane[2][uint64_t{r} * x.stride[2]], width / 2) == 0;
      return same;
    };
    const bool intra = p.type == vc1::kPictureI || p.type == vc1::kPictureBI;
    if (intra) {
      for (uint32_t r : refs) if (r != 0) problem("an intra picture with references");
    } else {
      const bool bp = p.type == vc1::kPictureB;
      for (int k = 2; k < 16; ++k)
        if (refs[k] != refs[k & 1]) problem("reference slots 2 to 15 repeat slots 0 and 1");
      if (!holds(refs[0], e.forward)) problem("forward reference contents");
      if (!holds(refs[1], bp ? e.backward : e.forward)) problem("backward reference contents");
    }
    // The picture state.
    const bool b = !p.skipped && p.type == vc1::kPictureB;
    const bool backward_p = b && e.backward >= 0 && all[size_t(e.backward)].pic.type == vc1::kPictureP && !all[size_t(e.backward)].pic.skipped;
    uint32_t want[6];
    expected_pic_state(e, backward_p, want);
    if (!have_pic) problem("no picture state");
    for (int k = 1; k < 6; ++k)
      if (pic[k] != want[k]) {
        printf("  picture %zu (type %d%s) DW%d 0x%08x, expected 0x%08x\n", next, p.type, p.skipped ? " skipped" : "", k, pic[k], want[k]);
        problem("MFD_VC1_LONG_PIC_STATE");
      }
    // The bit plane buffer (step 2).
    const bool present = bits(pic[5], 31, 31) != 0;
    if (present != (bitplane != 0)) problem("bit plane buffer presence");
    if (present) {
      ++with_planes;
      const uint8_t* plane = host(bitplane, uint64_t{(e.mb_width + 1) / 2} * e.mb_height);
      if (plane == nullptr) {
        problem("bit plane buffer not mapped");
      } else {
        const std::vector<uint8_t>* planes[3] = {nullptr, nullptr, nullptr};
        if (p.type == vc1::kPictureP) planes[1] = &e.skip, planes[2] = &e.mv_type;
        else if (p.type == vc1::kPictureB) planes[0] = &e.direct, planes[1] = &e.skip;
        else planes[1] = &e.acpred, planes[2] = &e.overflags;
        bool same = true;
        for (uint32_t y = 0; y < e.mb_height; ++y)
          for (uint32_t x = 0; x < e.mb_width; ++x) {
            uint32_t v = 0;
            if (p.skipped) {
              v = 2;
            } else {
              for (int k = 0; k < 3; ++k)
                if (planes[k] != nullptr && !planes[k]->empty()) v |= uint32_t((*planes[k])[y * e.mb_width + x] & 1) << k;
            }
            same &= ((plane[y * ((e.mb_width + 1) / 2) + x / 2] >> (4 * (x & 1))) & 15u) == v;
          }
        if (!same) problem("bit plane contents");
      }
    }
    // Intensity compensation (step 4): the forward reference's, single, in the top field's place.
    if (!have_pred) problem("no prediction state");
    const bool ic = e.ic && !p.skipped && (p.type == vc1::kPictureP || p.type == vc1::kPictureB);
    with_ic += ic;
    const uint32_t want_pred1 = ic ? 1u << 10 : 0u;
    const uint32_t want_pred2 = ic ? uint32_t(e.ic_scale) | uint32_t(e.ic_shift) << 16 : 0u;
    if (pred[1] != want_pred1 || pred[2] != want_pred2 || pred[3] != 0 || pred[4] != 0 || pred[5] != 0) problem("VC1_PRED_PIPE_STATE");
    // Direct motion vectors: a P picture writes, a B picture reads what its backward reference wrote.
    if (!have_dmv) problem("no direct-mode state");
    const bool writes = p.type == vc1::kPictureP;
    if (writes != (dmv_write != 0) || (writes && host(dmv_write, uint64_t{e.mb_height} * 8192) == nullptr)) problem("direct MV write buffer");
    if (backward_p) {
      ++with_dmv;
      const auto f = dmv_written.find(dmv_read);
      if (f == dmv_written.end() || f->second != e.backward) problem("direct MV read buffer");
    } else if (dmv_read != 0) {
      problem("a direct MV read buffer without valid vectors");
    }
    b_pictures += b;
    // The units (step 5).
    if (objects.size() != e.units.size()) problem("unit count");
    for (size_t k = 0; k < objects.size() && k < e.units.size(); ++k) {
      ++units;
      const std::vector<uint32_t>& o = objects[k];
      const vc1::UnitInfo& info = e.info[k];
      const uint32_t next_row = k + 1 < e.info.size() ? uint32_t(e.info[k + 1].start_row) : e.mb_height;
      if (bits(o[3], 16, 23) != uint32_t(info.start_row) || bits(o[3], 0, 8) != next_row || bits(o[4], 3, 31) != 0) problem("unit rows");
      const uint32_t length = bits(o[1], 0, 23), start = bits(o[2], 0, 28);
      const uint8_t* at = host(bitstream + start, uint64_t{length} + 64);
      if (at == nullptr || length == 0) {
        problem("unit not mapped");
        continue;
      }
      // What the engine reads from there, against the CPU decoder's macroblock layer.
      const std::vector<uint8_t>& stored = e.units[k];
      const bool adv = e.seq.profile == vc1::kAdvanced;
      const std::vector<uint8_t> unescaped = adv ? unescape(stored) : stored;
      const std::vector<uint8_t> engine = adv ? engine_read(at, length) : std::vector<uint8_t>(at, at + length);
      const uint32_t shift = bits(o[4], 0, 2), first = info.mb_bit_offset >> 3;
      if (shift != (info.mb_bit_offset & 7) || first >= unescaped.size() || engine.size() != unescaped.size() - first) {
        problem("unit length or bit offset");
        continue;
      }
      if (!std::equal(engine.begin(), engine.end(), unescaped.begin() + first)) problem("unit bits");
      // The bytes behind the unit are zero (the engine reads ahead).
      if (k + 1 == objects.size())
        for (int z = 0; z < 64; ++z) if (at[length + z] != 0) { problem("padding"); break; }
    }
    // Decode: the CPU decoder's picture into the output surface.
    uint8_t* surface = host(out, l.bytes);
    if (surface == nullptr) {
      problem("output surface not mapped");
    } else if (!gen7_tile_nv12(ByteView(surface, l.bytes), l, swizzle, ConstByteView(e.plane[0].data(), e.plane[0].size()), e.stride[0],
                               ConstByteView(e.plane[1].data(), e.plane[1].size()), e.stride[1], ConstByteView(e.plane[2].data(), e.plane[2].size()),
                               e.stride[2], 0, 1)) {
      problem("painting the surface");
    }
    if (dmv_write != 0) dmv_written[dmv_write] = int(next);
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
  FakeVc1Mfx mfx;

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
    board.on_batch = [this](uint32_t base, uint32_t, uint32_t address) { return base != kVideoBase || mfx.reference == nullptr || mfx.run(address); };
  }
  ~Rig() { board.on_batch = nullptr; }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
  IVideoCodecDevice* video() { return instance ? instance->video_codec() : nullptr; }
};

IntelGen7Vc1Decoder* as_vc1(const UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen7Vc1Decoder*>(d.get()); }

void feed_all(IVideoDecoder& d, const Stream& s, size_t first, size_t last, Output* out) {
  for (size_t k = first; k < last && k < s.packets.size(); ++k) (void)feed(d, s.packet(k), int64_t(k) * 40000, out);
}

// ------------------------------------------------------------------------------------------------- tests

// The picture state from made-up headers.
void test_picture_state() {
  printf("picture state\n");
  vc1::SequenceHeader seq;
  seq.profile = vc1::kAdvanced;
  seq.mb_width = 45;
  seq.mb_height = 36;
  seq.loop_filter = true;
  seq.overlap = true;
  seq.vstransform = true;
  seq.fastuvmc = true;
  seq.quantizer_mode = vc1::kQuantFrameExplicit;
  seq.dquant = 1;
  vc1::PictureHeader pic;
  pic.type = vc1::kPictureP;
  pic.pq = 12;
  pic.pquantizer = true;
  pic.halfpq = true;
  pic.mv_mode = vc1::kMvIntensityComp;
  pic.mv_mode2 = vc1::kMv1MvHpelBilin;
  pic.mvrange = 2;
  pic.dquantfrm = true;
  pic.dqprofile = vc1::kDqDoubleEdges;
  pic.dqsbedge = 3;
  pic.altpq = 17;
  pic.ttmbf = false;
  pic.ttfrm = vc1::kTt4x8;
  pic.cbptab = 3;
  pic.c_ac_table_index = 2;
  pic.y_ac_table_index = 1;
  pic.dc_table_index = 1;
  pic.mv_table_index = 3;
  pic.skip_raw = true;
  pic.rnd = 1;
  Vc1Picture p;
  CHECK(gen7_vc1_picture(seq, pic, true, &p));
  CHECK(p.width_mbs == 45 && p.height_mbs == 36 && p.advanced && p.type == Vc1PictureType::P && p.fcm == Vc1Fcm::Progressive);
  CHECK(p.overlap && p.loop_filter && p.rounding && !p.implicit_quantizer && p.fast_uvmc);
  CHECK(p.interpolation == 9 && p.unified_mv_mode == 3);
  CHECK(p.pq == 12 && p.pq_uniform && p.half_qp && p.alt_pq == 17 && p.alt_pq_config == 1 && p.alt_pq_edge_mask == 9);
  CHECK(p.extended_mv_range == 2 && p.condover == 0 && p.b_scale_factor == 0);
  CHECK(!p.mb_transform_type && p.picture_transform_type == 2);
  CHECK(p.cbp_table == 3 && p.chroma_ac_set == 2 && p.luma_ac_set == 2 && p.intra_dc_table == 1 && p.mv_table == 3);
  CHECK(p.raw_skip && !p.raw_mvtype && p.bitplane_present);
  // The MV modes.
  const int modes[4][2] = {{vc1::kMv1Mv, 1}, {vc1::kMv1MvHpel, 2}, {vc1::kMv1MvHpelBilin, 3}, {vc1::kMvMixed, 0}};
  for (const auto& m : modes) {
    pic.mv_mode = m[0];
    CHECK(gen7_vc1_picture(seq, pic, true, &p) && p.unified_mv_mode == uint32_t(m[1]) && p.interpolation == (m[0] == vc1::kMv1MvHpelBilin ? 9u : 1u));
  }
  // The edges of DQPROFILE.
  struct Dq { int dquant, profile, edge; bool frm, bilevel; uint32_t config, mask, alt; };
  const Dq dqs[] = {{0, 0, 0, true, false, 0, 0, 0},  {2, 0, 0, false, false, 1, 15, 17}, {1, 0, 0, false, false, 0, 0, 0},
                    {1, vc1::kDqFourEdges, 0, true, false, 1, 15, 17}, {1, vc1::kDqSingleEdge, 2, true, false, 1, 4, 17},
                    {1, vc1::kDqDoubleEdges, 0, true, false, 1, 3, 17},  {1, vc1::kDqDoubleEdges, 2, true, false, 1, 12, 17},
                    {1, vc1::kDqAllMbs, 0, true, false, 2, 0, 17},   {1, vc1::kDqAllMbs, 0, true, true, 3, 0, 17}};
  for (const Dq& q : dqs) {
    seq.dquant = q.dquant;
    pic.dqprofile = q.profile;
    pic.dqsbedge = q.edge;
    pic.dquantfrm = q.frm;
    pic.dqbilevel = q.bilevel;
    CHECK(gen7_vc1_picture(seq, pic, true, &p) && p.alt_pq_config == q.config && p.alt_pq_edge_mask == q.mask && p.alt_pq == q.alt);
  }
  // Overlap smoothing and CONDOVER: Advanced I pictures at a low PQUANT only with CONDOVER; Simple and Main never for B.
  pic.type = vc1::kPictureI;
  pic.pq = 5;
  pic.condover = vc1::kCondOverNone;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && !p.overlap && p.condover == 0 && p.unified_mv_mode == 0 && p.interpolation == 0);
  CHECK(p.mb_transform_type && p.picture_transform_type == 0 && p.luma_ac_set == 1);   // intra: 8x8 throughout
  pic.condover = vc1::kCondOverSelect;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.overlap && p.condover == 3 && !p.bitplane_present);
  pic.condover = vc1::kCondOverAll;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.overlap && p.condover == 2);
  pic.type = vc1::kPictureP;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && !p.overlap);
  seq.profile = vc1::kMain;
  pic.pq = 9;
  pic.type = vc1::kPictureB;
  pic.bfraction = 170;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && !p.overlap && !p.advanced && p.b_scale_factor == 170);
  pic.type = vc1::kPictureP;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.overlap && p.b_scale_factor == 0);
  // Without variable-sized transforms: one 8x8 transform for the picture.
  seq.vstransform = false;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.mb_transform_type && p.picture_transform_type == 0);
  seq.quantizer_mode = vc1::kQuantFrameImplicit;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.implicit_quantizer);
  // A skipped picture.
  pic.skipped = true;
  CHECK(gen7_vc1_picture(seq, pic, false, &p) && p.type == Vc1PictureType::Skipped && p.bitplane_present && !p.loop_filter && !p.overlap &&
        p.unified_mv_mode == 0 && p.pq == 0 && !p.raw_skip);
  pic.skipped = false;
  // Refusals: interlaced pictures, range reduction, a picture type, a size, a transform type that is not a frame one.
  vc1::PictureHeader bad = pic;
  bad.fcm = vc1::kFcmFrameInterlace;
  CHECK(!gen7_vc1_picture(seq, bad, false, &p));
  bad = pic;
  bad.rangeredfrm = true;
  CHECK(!gen7_vc1_picture(seq, bad, false, &p));
  bad = pic;
  bad.type = 4;
  CHECK(!gen7_vc1_picture(seq, bad, false, &p));
  vc1::SequenceHeader big = seq;
  big.mb_width = 257;
  CHECK(!gen7_vc1_picture(big, pic, false, &p));
  big = seq;
  big.rangered = true;
  CHECK(!gen7_vc1_picture(big, pic, false, &p));
  big = seq;
  big.vstransform = true;
  bad = pic;
  bad.ttfrm = vc1::kTt8x4Top;
  CHECK(!gen7_vc1_picture(big, bad, false, &p));
}

struct Covered {
  int skipped = 0, b = 0, planes = 0, ic = 0, dmv = 0, units = 0;
};

// One stream through a session; compares every frame with the CPU decoder's.
Covered compare_stream(const VideoChip& chip, const char* name, bool swizzle = false) {
  Covered covered;
  Rig rig(chip, swizzle);
  Reference ref;
  if (!make_reference(rig.arena, name, &ref)) {
    printf("FAILED: no reference for %s\n", name);
    ++g_failed;
    return covered;
  }
  rig.mfx.reference = &ref;
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return covered;
  UniquePointer<IVideoDecoder> d = video->create_decoder(vc1_config(ref.stream));
  CHECK(d);
  if (!d) return covered;
  Output out;
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &out);
  d->flush();
  drain(*d, &out);
  IntelGen7Vc1Decoder* m = as_vc1(d);
  const bool same = out.frames == ref.out.frames && out.pts == ref.out.pts;
  if (!same || rig.mfx.problems != 0 || m->pictures_failed() != 0 || m->pictures_decoded() != ref.engine_pictures)
    printf("FAILED %s %s%s: %zu/%zu frames, %d problems, %llu/%zu decoded, %llu failed (%s)\n", chip.name, name, swizzle ? " swizzled" : "",
           out.frames.size(), ref.out.frames.size(), rig.mfx.problems, (unsigned long long)m->pictures_decoded(), ref.engine_pictures,
           (unsigned long long)m->pictures_failed(), gen7_video_failure_name(m->last_failure()));
  CHECK(same);
  CHECK_EQ(rig.mfx.problems, 0);
  CHECK_EQ(m->pictures_failed(), 0);
  CHECK_EQ(m->pictures_decoded(), ref.engine_pictures);
  CHECK_EQ(uint64_t(rig.mfx.batches), ref.engine_pictures);
  CHECK_EQ(m->skipped_pictures(), ref.skipped);
  CHECK_EQ(d->statistics().errors, 0);
  CHECK_EQ(d->statistics().frames, ref.out.frames.size());
  CHECK(d->output_format().width > 0 && d->output_format().pixel_format == PixelFormat::I420);
  for (const FakeIntelGen7Board::BatchStart& b : rig.board.batches())
    if (b.engine_base == kVideoBase) CHECK((b.dw0 & (1u << 8)) != 0);   // a non-privileged PPGTT batch
  covered.skipped = int(ref.skipped);
  covered.b = rig.mfx.b_pictures;
  covered.planes = rig.mfx.with_planes;
  covered.ic = rig.mfx.with_ic;
  covered.dmv = rig.mfx.with_dmv;
  covered.units = rig.mfx.units;
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
  return covered;
}

// A stream the engine is not given (interlaced, range-reduced): the CPU decoder decodes it and the engine sees nothing.
void test_on_cpu(const char* name) {
  Rig rig(kIvb);
  Reference ref;
  if (!make_reference(rig.arena, name, &ref)) {
    printf("FAILED: no reference for %s\n", name);
    ++g_failed;
    return;
  }
  CHECK_EQ(ref.engine_pictures, 0);
  rig.mfx.reference = &ref;
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(vc1_config(ref.stream)) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  Output out;
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(out.frames == ref.out.frames);
  CHECK_EQ(as_vc1(d)->pictures_decoded(), 0);
  CHECK_EQ(rig.mfx.batches, 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

void test_refusals() {
  printf("refusals\n");
  Rig rig(kHsw);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  DecoderConfig c;
  c.codec = VideoCodec::Vc1;
  c.output = PixelFormat::I420;
  UniquePointer<IVideoDecoder> d = video->create_decoder(c);   // Advanced profile: the headers come in the stream
  CHECK(d && d->codec() == VideoCodec::Vc1 && d->output_format().width == 0);
  // A sequence header the CPU decoder refuses.
  const uint8_t short_config[3] = {0x4E, 0x29, 0x1A};
  c.codec_config = ConstByteView(short_config, 3);
  c.width = 176;
  c.height = 144;
  CHECK(!video->create_decoder(c));
  // Packets before the stream: refused, counted.
  VideoPacket junk;
  const uint8_t bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  junk.data = ConstByteView(bytes, 8);
  Output out;
  (void)d->submit(junk);
  drain(*d, &out);
  CHECK(out.frames.empty() && as_vc1(d)->pictures_decoded() == 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// A hung batch: the picture is grey and counted; after the heartbeat's reset and reset() the stream decodes again.
void test_hang(const VideoChip& chip) {
  printf("hang %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "adv_ipb", &ref)) {
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(vc1_config(ref.stream)) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7Vc1Decoder* m = as_vc1(d);
  Output out;
  rig.mfx.hang_next = true;
  feed_all(*d, ref.stream, 0, 2, &out);
  CHECK(m->pictures_failed() >= 1);
  CHECK(m->last_failure() == Gen7VideoFailure::JobFailed || m->last_failure() == Gen7VideoFailure::SubmitRefused ||
        m->last_failure() == Gen7VideoFailure::Refused);
  CHECK(d->statistics().errors >= 1);
  for (int i = 0; i < 8 && rig.board.hung(kVideoBase); ++i) {
    rig.time.advance(kDefaultHeartbeatMs * 1000 + 1000);
    rig.gen7()->tick_once();
  }
  CHECK(!rig.board.hung(kVideoBase));
  d->reset();
  drain(*d, &out);
  rig.mfx.restart();
  rig.mfx.problems = 0;
  const uint64_t failed = m->pictures_failed();
  Output again;
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(m->pictures_failed(), failed);
  CHECK_EQ(rig.mfx.problems, 0);
  d = UniquePointer<IVideoDecoder>();
  rig.instance->stop();
}

// Suspended: the sequence goes to the CPU; after resume it decodes on the engine. A session that outlives the instance is refused.
void test_suspend_and_lifetime(const VideoChip& chip) {
  printf("suspend %s\n", chip.name);
  Rig rig(chip);
  Reference ref;
  if (!make_reference(rig.arena, "adv_skip", &ref)) {
    ++g_failed;
    return;
  }
  rig.mfx.reference = &ref;
  UniquePointer<IVideoDecoder> d = rig.video() ? rig.video()->create_decoder(vc1_config(ref.stream)) : UniquePointer<IVideoDecoder>();
  CHECK(d);
  if (!d) return;
  IntelGen7Vc1Decoder* m = as_vc1(d);
  Output out;
  rig.gen7()->video_part()->suspend();
  CHECK(!rig.gen7()->video_part()->engine()->usable());
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(out.frames == ref.out.frames);
  CHECK_EQ(m->pictures_decoded(), 0);
  CHECK_EQ(m->pictures_failed(), 0);
  CHECK_EQ(rig.mfx.batches, 0);
  rig.gen7()->video_part()->resume();
  CHECK(rig.instance->suspend());
  CHECK(rig.instance->resume());
  CHECK(rig.gen7()->video_part()->engine()->usable());
  d->reset();
  drain(*d, &out);
  rig.mfx.restart();
  Output again;
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &again);
  d->flush();
  drain(*d, &again);
  CHECK(again.frames == ref.out.frames);
  CHECK_EQ(rig.mfx.problems, 0);
  CHECK_EQ(m->pictures_decoded(), ref.engine_pictures);
  // The instance stops under the open session: the next sequence goes to the CPU, and the session goes away cleanly.
  rig.instance->stop();
  const uint64_t decoded = m->pictures_decoded();
  const int batches = rig.mfx.batches;
  d->reset();
  Output after;
  feed_all(*d, ref.stream, 0, ref.stream.packets.size(), &after);
  d->flush();
  drain(*d, &after);
  CHECK(after.frames == ref.out.frames);
  CHECK_EQ(m->pictures_decoded(), decoded);
  CHECK_EQ(rig.mfx.batches, batches);
  d = UniquePointer<IVideoDecoder>();
}

// Every allocation of a session's first pictures failing in turn: the pictures are counted as failed, nothing is left behind, and the
// session decodes once memory is back.
void test_allocation_failures() {
  printf("allocation failures\n");
  Rig rig(kIvb);
  Reference ref;
  if (!make_reference(rig.arena, "sm_ipb", &ref)) {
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
  for (uint32_t n = 0; n < 300 && !reached_success; ++n) {
    {
      UniquePointer<IVideoDecoder> d = video->create_decoder(vc1_config(ref.stream));
      if (!d) continue;
      IntelGen7Vc1Decoder* m = as_vc1(d);
      rig.mfx.restart();
      rig.arena.fail_after(n, true);
      Output out;
      feed_all(*d, ref.stream, 0, 3, &out);
      rig.arena.clear_failures();
      reached_success = m->pictures_failed() == 0 && m->pictures_decoded() >= 2;
      if (!reached_success && m->pictures_failed() != 0)
        CHECK(m->last_failure() == Gen7VideoFailure::OutOfMemory || m->last_failure() == Gen7VideoFailure::Refused);
    }
    const uint64_t tables = rig.gen7()->video_part()->engine()->space()->page_tables() - tables_before;
    CHECK_EQ(rig.arena.live_device_allocations(), device_before + tables);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
  }
  CHECK(reached_success);
  rig.instance->stop();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_picture_state();
  const char* streams[] = {"sp_ipp",   "simple_intra", "sm_intra", "sm_intra_lf", "sm_intra_nu", "sm_intra_q", "sm_ipb",        "sm_ipb_f",
                           "sm_ipp",   "sm_ipp_nu",    "sm_ipp_q", "adv_intra",   "adv_intra_lf", "adv_intra_odd", "adv_ipb",   "adv_ipp",
                           "adv_ipp_odd", "adv_skip",  "adv_rmap_p"};
  Covered total;
  for (const VideoChip& chip : {kIvb, kHsw}) {
    printf("streams %s\n", chip.name);
    for (const char* s : streams) {
      const Covered c = compare_stream(chip, s);
      total.skipped += c.skipped;
      total.b += c.b;
      total.planes += c.planes;
      total.ic += c.ic;
      total.dmv += c.dmv;
      total.units += c.units;
    }
  }
  printf("  covered: %d skipped, %d B (%d with direct MVs), %d with bit planes, %d with intensity compensation, %d units\n", total.skipped, total.b,
         total.dmv, total.planes, total.ic, total.units);
  CHECK(total.skipped > 0 && total.b > 0 && total.dmv > 0 && total.planes > 0);
  for (const VideoChip& chip : {kByt, kHswA}) {
    printf("streams %s\n", chip.name);
    for (const char* s : {"sm_ipb", "adv_ipb", "adv_skip", "adv_intra_odd"}) compare_stream(chip, s);
  }
  printf("streams swizzled\n");
  compare_stream(kIvb, "adv_ipb", true);
  compare_stream(kHsw, "sm_ipb_f", true);
  printf("streams on the CPU\n");
  for (const char* s : {"adv_il_ipb", "adv_fi_b", "adv_fr_slices", "adv_mix_a", "main_rr_ipb"}) test_on_cpu(s);
  test_refusals();
  test_hang(kIvb);
  test_hang(kHsw);
  test_suspend_and_lifetime(kByt);
  test_allocation_failures();
  if (g_failed) {
    printf("%d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen7Vc1Test: all passed\n");
  return 0;
}
