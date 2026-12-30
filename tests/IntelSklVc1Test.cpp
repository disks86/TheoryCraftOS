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

// VC-1 decoding on the video engines of a Gen9 GT (IntelSklVc1Decoder; docs/Hardware/Intel/Gen9Skylake.md 13, the Media companion 2,
// 2.2 and 5, the VC-1 commands of the Commands companion) on the board model of tests/FakeIntelSklBoard.hpp with the video command
// streamer of tests/FakeIntelSklMedia.hpp. A media model plays the MFX engine: for every batch it checks the command order of 2.2, every
// address mapped and large enough, the output path (post-deblocking with the loop filter, pre-deblocking without), the picture state
// against what a separate CPU decoder reports for the same stream (size, profile, type, quantizer, loop filter, bit plane pitch and
// presence), the bit plane buffer nibble by nibble, intensity compensation, the direct motion vector buffers (a P picture writes one,
// a B picture after a P picture reads that one), the references (the surfaces it painted for the pictures the CPU decoder predicted
// from) and every unit: its place in the bitstream buffer, its rows, and its bytes from the first macroblock on (Advanced profile: with
// the emulation prevention bytes taken out, as the engine does, from where it is told to start). Then it "decodes" by writing the CPU
// decoder's picture into the output surface, Y-tiled NV12. The session must hand back exactly the CPU decoder's pictures, in the same
// order. This does not show that the real engine decodes anything.
//
// Also: the helpers (buffer sizes, the stored bit offset with prevention bytes, bit plane packing), skipped pictures (copied surfaces,
// no batch), range mapping (the CPU decoder maps the output), interlaced and range-reduced sequences left to the CPU, configurations refused, VCS1, MFX_ERROR_FLAG, a hung picture and
// the GT reset, suspend and resume, allocation failures, and damaged streams (bit flips, truncation).
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelSklBoard.hpp"
#include "FakeIntelSklMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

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

// A test stream: its configuration (Simple and Main profile: STRUCT_C and the size of the RCV header) and one packet per frame.
struct Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
};

bool load_rcv(const std::vector<uint8_t>& d, Stream* s) {
  if (d.size() < 36 || (le32(d, 0) >> 24) != 0xC5 || le32(d, 4) != 4) return false;
  memcpy(s->struct_c, &d[8], 4);
  s->height = le32(d, 12);
  s->width = le32(d, 16);
  size_t pos = 36;
  while (pos + 8 <= d.size()) {
    const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
    if (n > d.size() - pos - 8) return false;
    s->packets.emplace_back(d.begin() + long(pos + 8), d.begin() + long(pos + 8 + n));
    pos += 8 + n;
  }
  return !s->packets.empty();
}

// An Advanced profile elementary stream cut before each sequence header, entry point or frame that follows a frame.
bool load_advanced(const std::vector<uint8_t>& d, Stream* s) {
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code != 0x0F && code != 0x0E && code != 0x0D && code != 0x0B) continue;
    if (code != 0x0B && (in_frame || !started)) {
      if (started) s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
    }
    started = true;
    in_frame = code == 0x0D || code == 0x0B;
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
  if (d.empty()) {
    // This unit's own streams (tests/data/IntelSkl/make_vc1_slices.py).
    snprintf(path, sizeof path, "tests/data/IntelSkl/vc1_%s.vc1", name);
    d = read_file(path);
  }
  return !d.empty() && load_advanced(d, s);
}

// The bytes of a unit without its emulation prevention bytes (00 00 03 followed by 0-3), counting zeros from the first byte.
std::vector<uint8_t> unescape(const uint8_t* d, size_t n) {
  std::vector<uint8_t> out;
  int zeros = 0;
  for (size_t i = 0; i < n; ++i) {
    if (zeros >= 2 && d[i] == 3 && i + 1 < n && d[i + 1] < 4) {
      zeros = 0;
      continue;
    }
    out.push_back(d[i]);
    zeros = d[i] == 0 ? zeros + 1 : 0;
  }
  return out;
}

struct Output {
  std::vector<std::vector<uint8_t>> frames;
};

void take_frame(const VideoFrame& f, Output* out) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  out->frames.push_back(std::move(bytes));
}

// A picture as the CPU decoder decoded it, with the pictures it predicts from by their index among the decoded (not skipped) ones.
struct Expected {
  vc1::SequenceHeader seq;
  vc1::PictureHeader pic;
  vc1::PictureHeader second;   // a field pair's second field
  int forward = -1, backward = -1;
  // Identities of the pictures in the pool slots (skipped pictures have their own): this one, its references and the newer anchor when
  // it started (the second P field of an I/P frame refers to that one).
  int id = -1, forward_id = -1, backward_id = -1, anchor_id = -1;
  bool backward_is_p = false;
  uint32_t mb_width = 0, mb_height = 0;
  std::vector<std::vector<uint8_t>> units;
  std::vector<vc1::UnitInfo> info;
  std::vector<uint8_t> skip, mv_type, direct, acpred, overflags;
  bool ic = false;
  int ic_scale = 0, ic_shift = 0;
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {};
};

class Observer final : public vc1::IFrameObserver {
 public:
  std::vector<Expected> pictures;
  size_t skipped = 0;
  std::map<int, int> skip_source;   // a skipped picture's identity: the one it repeats
  std::map<int, int> index_of_id;   // an identity: the index of the decoded picture whose samples it holds
  void picture_decoded(const vc1::OffloadPicture& o) override {
    const int id = next_id_++;
    if (o.pic->skipped) {
      ++skipped;
      const int source = o.anchor_slot[1] >= 0 ? id_[o.anchor_slot[1]] : -1;
      owner_[o.slot] = o.anchor_slot[1] >= 0 ? owner_[o.anchor_slot[1]] : -1;
      is_p_[o.slot] = false;
      skip_source[id] = source;
      index_of_id[id] = source >= 0 ? index_of_id[source] : -1;
      id_[o.slot] = id;
      return;
    }
    Expected e;
    e.seq = *o.seq;
    e.pic = *o.pic;
    if (o.second_field) e.second = *o.second_field;
    e.id = id;
    if (o.forward_slot >= 0) e.forward_id = id_[o.forward_slot];
    if (o.backward_slot >= 0) e.backward_id = id_[o.backward_slot];
    if (o.anchor_slot[1] >= 0) e.anchor_id = id_[o.anchor_slot[1]];
    e.mb_width = uint32_t(o.seq->mb_width);
    e.mb_height = uint32_t(o.seq->mb_height);
    if (o.forward_slot >= 0) e.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) {
      e.backward = owner_[o.backward_slot];
      e.backward_is_p = is_p_[o.backward_slot];
    }
    for (const ConstByteView& u : o.units) e.units.emplace_back(u.data(), u.data() + u.size());
    for (const vc1::UnitInfo& i : o.unit_info) e.info.push_back(i);
    auto copy = [](ArrayView<const uint8_t> v) { return std::vector<uint8_t>(v.data(), v.data() + v.size()); };
    e.skip = copy(o.skip_plane);
    e.mv_type = copy(o.mv_type_plane);
    e.direct = copy(o.direct_plane);
    e.acpred = copy(o.acpred_plane);
    e.overflags = copy(o.overflags_plane);
    e.ic = o.ic_forward;
    e.ic_scale = o.ic_scale;
    e.ic_shift = o.ic_shift;
    for (int c = 0; c < 3; ++c) {
      const uint32_t h = c == 0 ? e.mb_height * 16 : e.mb_height * 8;
      e.stride[c] = uint32_t(o.stride[c]);
      e.plane[c].assign(o.plane[c].data(), o.plane[c].data() + uint64_t{e.stride[c]} * h);
    }
    owner_[o.slot] = int(pictures.size());
    is_p_[o.slot] = o.pic->type == vc1::kPictureP;
    index_of_id[id] = int(pictures.size());
    id_[o.slot] = id;
    pictures.push_back(std::move(e));
  }

 private:
  int next_id_ = 0;
  int id_[vc1::kPoolSize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  int owner_[vc1::kPoolSize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  bool is_p_[vc1::kPoolSize] = {};
};

struct Reference {
  Stream stream;
  Observer observer;
  Output out;
  size_t units() const { return stream.packets.size(); }
  ConstByteView unit(size_t k) const { return ConstByteView(stream.packets[k].data(), stream.packets[k].size()); }
  ConstByteView config() const { return stream.advanced ? ConstByteView() : ConstByteView(stream.struct_c, 4); }
};

bool make_reference_from(allocators::IAllocator& a, Reference* ref) {
  Vc1Decoder cpu(a);
  if (!ref->stream.advanced && !cpu.configure(ref->config(), ref->stream.width, ref->stream.height)) return false;
  cpu.set_frame_observer(&ref->observer);
  VideoFrame f;
  for (size_t k = 0; k < ref->units(); ++k) {
    cpu.decode(ref->unit(k), int64_t(k) * 40000);
    while (cpu.receive(&f)) take_frame(f, &ref->out);
  }
  cpu.flush();
  while (cpu.receive(&f)) take_frame(f, &ref->out);
  return !ref->out.frames.empty();
}

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref) { return load(name, &ref->stream) && make_reference_from(a, ref); }

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) take_frame(f, out);
}

void feed(IVideoDecoder& d, const Reference& ref, size_t first, size_t last, Output* out, bool must_accept = true) {
  for (size_t k = first; k < last; ++k) {
    VideoPacket p;
    p.data = ref.unit(k);
    p.pts_us = int64_t(k) * 40000;
    SubmitResult r = d.submit(p);
    if (r == SubmitResult::Full) {
      drain(d, out);
      r = d.submit(p);
    }
    if (must_accept) CHECK(r == SubmitResult::Accepted);
    drain(d, out);
  }
}

void decode_all(IVideoDecoder& d, const Reference& ref, Output* out, bool must_accept = true) {
  feed(d, ref, 0, ref.units(), out, must_accept);
  d.flush();
  drain(d, out);
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelSklMedia& engine, const Observer& observer) : engine_(engine), expected_(observer.pictures), observer_(observer) {
    engine_.media = [this](uint32_t base, const uint32_t* d, uint32_t n) { command(base, d, n); };
  }
  ~MediaModel() { engine_.media = nullptr; }

  uint32_t error_flags = 0;   // MFX_ERROR_FLAG for every picture
  uint32_t pictures = 0, vcs1_pictures = 0;
  // What the batches exercised (printed per stream).
  uint32_t multi_unit = 0, with_bitplanes = 0, compensated = 0, direct_read = 0, post_deblocking = 0, split_starts = 0;
  // Interlaced sequences: jobs of field pairs and of interlaced frames, second fields referring to their own frame, references with
  // boundary replication, fields compensated twice, P fields with one reference field.
  uint32_t field_jobs = 0, frame_jobs = 0, own_frame_refs = 0, replicated = 0, double_compensated = 0, one_field_refs = 0;
  uint32_t frames = 0;   // pictures painted (a field pair: after its second field)
  void skip(uint32_t base) {
    ++cursor_[base];
    part_[base] = 0;
  }
  const std::vector<std::string>& problems() const { return problems_; }

 private:
  struct Batch {
    std::vector<uint32_t> order;
    uint32_t mode = 0, pitch = 0, cb_rows = 0, width = 0, height = 0;
    uint64_t pre = 0, post = 0, intra_row = 0, deblock_row = 0, refs[8] = {}, bitstream = 0, bsd_mpc = 0, mpr = 0, bitplane = 0;
    uint32_t pic[6] = {};
    uint32_t pred[6] = {};
    uint64_t dmv_write = 0, dmv_read = 0;
    std::vector<uint32_t> unit[4];   // size, offset, rows, bit offset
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
  static uint64_t addr(const uint32_t* d, uint32_t at) { return d[at] | (uint64_t{d[at + 1]} << 32); }

  void command(uint32_t base, const uint32_t* d, uint32_t n) {
    Batch& b = batches_[base];
    if (d[0] == 0x70000003u) b = Batch{};
    b.order.push_back(d[0]);
    switch (d[0]) {
      case 0x70000003u: b.mode = d[1]; break;   // MFX_PIPE_MODE_SELECT
      case 0x70010004u:                          // MFX_SURFACE_STATE: NV12, Y-major tiled
        b.height = (d[2] >> 18) + 1;
        b.width = ((d[2] >> 4) & 0x3FFF) + 1;
        b.pitch = ((d[3] >> 3) & 0x1FFFF) + 1;
        b.cb_rows = d[4];
        if ((d[3] >> 28) != 4 || !(d[3] & (1u << 27)) || (d[3] & 3u) != 3u) problem("surface " + hex(d[3]));
        break;
      case 0x7002003bu:   // MFX_PIPE_BUF_ADDR_STATE (61 dwords)
        b.pre = addr(d, 1);
        b.post = addr(d, 4);
        if (d[3] != 2u || d[6] != 2u) problem("MOCS of the output");   // index 1 (the page table's caching), 9.4
        b.intra_row = addr(d, 13);
        b.deblock_row = addr(d, 16);
        for (uint32_t r = 0; r < 8; ++r) b.refs[r] = addr(d, 19 + 2 * r);
        break;
      case 0x70040008u:   // MFX_BSP_BUF_BASE_ADDR_STATE
        b.bsd_mpc = addr(d, 1);
        b.mpr = addr(d, 4);
        b.bitplane = addr(d, 7);
        break;
      case 0x72210004u: for (uint32_t i = 0; i < 6; ++i) b.pic[i] = d[i]; break;    // MFD_VC1_LONG_PIC_STATE
      case 0x72010004u: for (uint32_t i = 0; i < 6; ++i) b.pred[i] = d[i]; break;   // MFX_VC1_PRED_PIPE_STATE
      case 0x72020005u:                                                             // MFX_VC1_DIRECTMODE_STATE
        b.dmv_write = addr(d, 1);
        b.dmv_read = addr(d, 4);
        break;
      case 0x70030018u: b.bitstream = addr(d, 1); break;   // MFX_IND_OBJ_BASE_ADDR_STATE
      case 0x72280003u:                                    // MFD_VC1_BSD_OBJECT
        for (uint32_t i = 0; i < 4; ++i) b.unit[i].push_back(d[1 + i]);
        // The unit that reaches the bottom of the picture is the last: the engine decodes the picture (before the status stores run).
        if ((d[3] & 0x1FF) == ((b.pic[1] >> 16) & 0xFF) + 1) end(base);
        break;
      default: problem("unexpected media command " + hex(d[0]) + " length " + std::to_string(n));
    }
  }

  void check_bitplanes(const Batch& b, const Expected& e) {
    const bool present = !e.skip.empty() || !e.mv_type.empty() || !e.direct.empty() || !e.acpred.empty() || !e.overflags.empty();
    if (bool(b.pic[5] >> 31) != present) problem("bit plane presence");
    with_bitplanes += present;
    const uint32_t pitch = ((b.pic[2] >> 24) & 0xFF) + 1;
    if (pitch != (e.mb_width + 1) / 2) problem("bit plane pitch");
    if (!present) return;
    const uint8_t* bytes = engine_.gtt(b.bitplane, uint64_t{pitch} * e.mb_height);
    if (!bytes) {
      problem("bit plane buffer unmapped");
      return;
    }
    const std::vector<uint8_t>* planes[3] = {nullptr, nullptr, nullptr};
    if (e.pic.type == vc1::kPictureP) {
      planes[1] = &e.skip;
      planes[2] = &e.mv_type;
    } else if (e.pic.type == vc1::kPictureB) {
      planes[0] = &e.direct;
      planes[1] = &e.skip;
    } else {
      planes[1] = &e.acpred;
      planes[2] = &e.overflags;
    }
    for (uint32_t y = 0; y < e.mb_height; ++y)
      for (uint32_t x = 0; x < e.mb_width; ++x) {
        const uint32_t nibble = (bytes[uint64_t{y} * pitch + x / 2] >> (4 * (x & 1))) & 0xF;
        uint32_t want = 0;
        for (uint32_t k = 0; k < 3; ++k)
          if (planes[k] && !planes[k]->empty()) want |= uint32_t((*planes[k])[uint64_t{y} * e.mb_width + x] & 1) << k;
        if (nibble != want) {
          problem("bit plane at " + std::to_string(x) + "," + std::to_string(y));
          return;
        }
      }
  }

  // The units of the job: all of the picture's, or (`field_rows` nonzero) those of one field of a field pair, the second field's being
  // those whose first row (counted on from the first field's) is past the first field.
  void check_units(const Batch& b, const Expected& e, uint32_t field_rows = 0, uint32_t part = 0) {
    std::vector<size_t> mine;
    for (size_t k = 0; k < e.units.size() && k < e.info.size(); ++k)
      if (field_rows == 0 || uint32_t(uint32_t(e.info[k].start_row) >= field_rows) == part) mine.push_back(k);
    if (e.info.size() != e.units.size() || b.unit[0].size() != mine.size()) {
      problem("unit count");
      return;
    }
    multi_unit += mine.size() > 1;
    const uint32_t picture_rows = field_rows ? field_rows : e.mb_height;
    const uint32_t row_base = part ? field_rows : 0;
    uint64_t end_of_previous = 0;
    for (size_t j = 0; j < mine.size(); ++j) {
      const size_t k = mine[j];
      const uint32_t size = b.unit[0][j], offset = b.unit[1][j], rows = b.unit[2][j], bits = b.unit[3][j] & 7;
      std::vector<uint8_t> unit = e.units[k];
      if (unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1) unit.erase(unit.begin(), unit.begin() + 4);
      // The units lie one after another, each object running to its unit's end.
      if (offset < end_of_previous || uint64_t{offset} + size != end_of_previous + unit.size()) problem("unit place in the bitstream");
      end_of_previous += unit.size();
      const uint32_t first_row = (rows >> 16) & 0xFF, next_row = rows & 0x1FF;
      const uint32_t want_next = j + 1 < mine.size() ? uint32_t(e.info[mine[j + 1]].start_row) - row_base : picture_rows;
      if (first_row != uint32_t(e.info[k].start_row) - row_base || next_row != want_next) problem("unit rows");
      if (bits != (e.info[k].mb_bit_offset & 7)) problem("first macroblock bit");
      const uint8_t* bytes = engine_.gtt(b.bitstream + offset, size);
      if (!bytes) {
        problem("unit unmapped");
        continue;
      }
      split_starts += size > 0 && bytes[0] == 0 && unit[offset - (end_of_previous - unit.size())] == 3;
      // What the engine reads from its start, prevention bytes removed (Advanced profile), against the unit's own bytes from the
      // first macroblock's byte on.
      std::vector<uint8_t> seen(bytes, bytes + size), want(unit.begin(), unit.end());
      if (e.seq.profile == vc1::kAdvanced) {
        seen = unescape(seen.data(), seen.size());
        want = unescape(want.data(), want.size());
      }
      const size_t first = e.info[k].mb_bit_offset / 8;
      if (first > want.size() || seen.size() != want.size() - first || memcmp(seen.data(), want.data() + first, seen.size()) != 0)
        problem("unit bytes of unit " + std::to_string(k));
    }
  }

  uint64_t surface_of(int picture) const {
    for (const auto& [address, painted] : painted_)
      if (painted == picture) return address;
    return 0;
  }
  // The surface at `address` holds `picture`: the one painted with it, or a copy of that one (the surface of a skipped picture).
  bool holds(uint64_t address, int picture, uint64_t bytes) {
    const uint64_t painted = surface_of(picture);
    if (address == 0 || painted == 0) return false;
    if (address == painted) return true;
    const uint8_t* a = engine_.gtt(address, bytes);
    const uint8_t* b = engine_.gtt(painted, bytes);
    return a && b && memcmp(a, b, bytes) == 0;
  }

  void end(uint32_t base) {
    Batch b = batches_[base];
    batches_[base] = Batch{};
    if (cursor_[base] < expected_.size() && expected_[cursor_[base]].seq.interlace) {
      end_interlaced(base, b);
      return;
    }
    // Media 2.2: the fixed order, the units last.
    const uint32_t order[] = {0x70000003u, 0x70010004u, 0x7002003bu, 0x70040008u, 0x72210004u, 0x72010004u, 0x72020005u, 0x70030018u};
    bool in_order = b.order.size() == 8 + b.unit[0].size();
    for (size_t i = 0; in_order && i < 8; ++i) in_order = b.order[i] == order[i];
    if (!in_order) problem("command order");
    const size_t index = cursor_[base]++;
    ++pictures;
    if (base == kVcs1Base) ++vcs1_pictures;
    if (index >= expected_.size()) {
      problem("more pictures than the CPU decoder made");
      return;
    }
    const Expected& e = expected_[index];
    const bool lf = e.seq.loop_filter;
    // MFX_PIPE_MODE_SELECT: long format, VLD, decode, VC-1; the output path the loop filter picks.
    if (b.mode != ((1u << 17) | (lf ? 1u << 9 : 1u << 8) | 1u)) problem("pipe mode " + hex(b.mode));
    const uint64_t output = lf ? b.post : b.pre;
    if ((lf ? b.pre : b.post) != 0) problem("both outputs set");
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(e.mb_width * 16, e.mb_height * 16, &layout)) {
      problem("layout");
      return;
    }
    if (b.width != e.mb_width * 16 || b.height != e.mb_height * 16 || b.pitch != layout.pitch || b.cb_rows != layout.chroma_offset_rows)
      problem("surface size");
    const SklVc1BufferBytes sizes = vc1_buffer_bytes(e.mb_width, e.mb_height);
    if (!mapped(output, layout.size) || !mapped(b.intra_row, sizes.intra_row_store) || !mapped(b.deblock_row, sizes.deblocking_row_store) ||
        !mapped(b.bsd_mpc, sizes.bsd_mpc_row_store) || !mapped(b.bitstream, 64))
      problem("an address not mapped");
    if (b.mpr != 0) problem("MPR row store set");
    // MFD_VC1_LONG_PIC_STATE.
    if ((b.pic[1] & 0xFF) != e.mb_width - 1 || ((b.pic[1] >> 16) & 0xFF) != e.mb_height - 1) problem("picture size");
    if ((b.pic[2] & 1) != uint32_t(e.seq.profile == vc1::kAdvanced) || bool(b.pic[2] & (1u << 5)) != lf) problem("profile or loop filter");
    if (((b.pic[3] >> 26) & 7) != uint32_t(e.pic.type) || ((b.pic[3] >> 8) & 31) != uint32_t(e.pic.pq)) problem("picture type or quantizer");
    if (((b.pic[3] >> 24) & 3) != 0) problem("frame coding mode");
    check_bitplanes(b, e);
    // Intensity compensation of the forward reference.
    const bool ic = e.ic && (e.pic.type == vc1::kPictureP || e.pic.type == vc1::kPictureB);
    if (bool(b.pred[1] & (1u << 10)) != ic || (ic && b.pred[2] != ((uint32_t(e.ic_shift) << 16) | uint32_t(e.ic_scale)))) problem("intensity compensation");
    // References and direct motion vectors.
    const bool intra = e.pic.type == vc1::kPictureI || e.pic.type == vc1::kPictureBI;
    if (intra && b.refs[0] != 0) problem("intra picture with a reference");
    if (e.pic.type == vc1::kPictureP && (!holds(b.refs[0], e.forward, layout.size) || b.refs[1] != b.refs[0])) problem("P reference");
    if (e.pic.type == vc1::kPictureB &&
        (!holds(b.refs[0], e.forward, layout.size) || !holds(b.refs[1], e.backward, layout.size) || b.refs[2] != b.refs[0]))
      problem("B references");
    if (e.pic.type == vc1::kPictureP) {
      if (!mapped(b.dmv_write, sizes.direct_mv)) problem("P picture without a direct MV buffer");
      dmv_of_[output] = b.dmv_write;
    } else if (b.dmv_write != 0) {
      problem("direct MV write outside a P picture");
    }
    const bool dmv_valid = bool(b.pic[2] & (1u << 15));
    if (e.pic.type == vc1::kPictureB) {
      const uint64_t want = e.backward_is_p ? dmv_of_[b.refs[1]] : 0;
      if (dmv_valid != e.backward_is_p || b.dmv_read != want) problem("B direct MV read");
    } else if (dmv_valid || b.dmv_read != 0) {
      problem("direct MV read outside a B picture");
    }
    compensated += ic;
    direct_read += dmv_valid;
    post_deblocking += lf;
    check_units(b, e);
    // "Decode": the CPU decoder's picture into the output, NV12 Y-tiled.
    uint8_t* out = engine_.gtt(output, layout.size);
    if (!out) return;
    const uint32_t w = e.mb_width * 16, h = e.mb_height * 16;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) out[intel_mfx::y_tile_offset(layout.pitch, x, y)] = e.plane[0][uint64_t{y} * e.stride[0] + x];
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x) {
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x, layout.chroma_offset_rows + y)] = e.plane[1][uint64_t{y} * e.stride[1] + x];
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x + 1, layout.chroma_offset_rows + y)] = e.plane[2][uint64_t{y} * e.stride[2] + x];
      }
    painted_[output] = int(index);
    // Media 5: what the status stores read.
    const uint32_t delta = base == kVcs1Base ? 0xA000u : 0u;
    engine_.registers[0x12800 + delta] = error_flags;
    engine_.registers[0x12850 + delta] = 0xC0DE0000u | uint32_t(index);
    engine_.registers[0x12868 + delta] = e.mb_width * e.mb_height;
  }

  // ---- interlaced sequences

  // What the driver keeps of each picture (by identity, a skipped picture's own): per field the type, whether a P picture wrote its
  // direct motion vectors, the compensations (8.3.8) later pictures applied to it; and whether it was coded interlaced.
  struct FieldModel {
    int type = -1;
    bool dmv = false;
    uint32_t ic = 0, scale[2] = {0, 0}, shift[2] = {0, 0};
  };
  struct PicModel {
    FieldModel f[2];
    bool interlaced = false;
  };
  PicModel& state(int id) {
    auto it = state_.find(id);
    if (it != state_.end()) return it->second;
    PicModel m;
    auto s = observer_.skip_source.find(id);
    if (s != observer_.skip_source.end()) {
      // A skipped picture repeats its anchor: no direct motion vectors, no compensation, coded as its source was.
      m.f[0].type = m.f[1].type = 4;
      if (s->second >= 0) m.interlaced = state(s->second).interlaced;
    }
    return state_[id] = m;
  }
  int index_of(int id) const {
    auto it = observer_.index_of_id.find(id);
    return it == observer_.index_of_id.end() ? -1 : it->second;
  }
  static uint32_t bits(uint32_t v, uint32_t shift, uint32_t n) { return (v >> shift) & ((1u << n) - 1); }

  void end_interlaced(uint32_t base, const Batch& b) {
    const size_t index = cursor_[base];
    const uint32_t part = part_[base];
    const Expected& e = expected_[index];
    const bool field = e.pic.fcm == vc1::kFcmFieldInterlace;
    const bool second = part == 1;
    if (field && !second) {
      part_[base] = 1;
    } else {
      part_[base] = 0;
      ++cursor_[base];
    }
    ++pictures;
    if (base == kVcs1Base) ++vcs1_pictures;
    field_jobs += field;
    frame_jobs += e.pic.fcm == vc1::kFcmFrameInterlace;
    const vc1::PictureHeader& h = second ? e.second : e.pic;
    const uint32_t rows = field ? (e.mb_height + 1) / 2 : e.mb_height;
    const int type = h.type;
    const bool intra = type == vc1::kPictureI || type == vc1::kPictureBI, inter = !intra;
    const uint32_t parity = field ? ((h.tff ? 0u : 1u) ^ (second ? 1u : 0u)) : 0u;
    const bool lf = e.seq.loop_filter;
    const uint32_t order[] = {0x70000003u, 0x70010004u, 0x7002003bu, 0x70040008u, 0x72210004u, 0x72010004u, 0x72020005u, 0x70030018u};
    bool in_order = b.order.size() == 8 + b.unit[0].size();
    for (size_t i = 0; in_order && i < 8; ++i) in_order = b.order[i] == order[i];
    if (!in_order) problem("command order");
    if (b.mode != ((1u << 17) | (lf ? 1u << 9 : 1u << 8) | 1u)) problem("pipe mode " + hex(b.mode));
    const uint64_t output = lf ? b.post : b.pre;
    intel_mfx::Nv12TiledLayout layout;
    if (!intel_mfx::nv12_tiled_layout(e.mb_width * 16, e.mb_height * 16, &layout)) {
      problem("layout");
      return;
    }
    if (b.width != e.mb_width * 16 || b.height != e.mb_height * 16 || b.pitch != layout.pitch) problem("surface size");
    const SklVc1BufferBytes sizes = vc1_buffer_bytes(e.mb_width, e.mb_height);
    if (!mapped(output, layout.size) || !mapped(b.intra_row, sizes.intra_row_store) || !mapped(b.bsd_mpc, sizes.bsd_mpc_row_store)) problem("an address not mapped");

    PicModel& cur = state(e.id);
    if (!second) {
      cur = PicModel{};
      cur.interlaced = h.fcm != vc1::kFcmProgressive;
    }
    if (field) cur.f[parity].type = type;
    else cur.f[0].type = cur.f[1].type = type;

    // MFD_VC1_LONG_PIC_STATE against the CPU decoder's header of this frame or field.
    const uint32_t* pic = b.pic;
    if (bits(pic[1], 0, 8) != e.mb_width - 1 || bits(pic[1], 16, 8) != rows - 1) problem("picture size");
    if (bits(pic[2], 0, 1) != 1 || bits(pic[2], 3, 1) != uint32_t(second) || bits(pic[2], 5, 1) != uint32_t(lf)) problem("profile, second field or loop filter");
    const uint32_t fcm = h.fcm == vc1::kFcmProgressive ? 0u : h.fcm == vc1::kFcmFrameInterlace ? 1u : (h.tff ? 2u : 3u);
    if (bits(pic[3], 24, 2) != fcm) problem("frame coding mode");
    if (bits(pic[3], 26, 3) != (field ? uint32_t(h.fptype) : uint32_t(type))) problem("picture type");
    if (bits(pic[3], 8, 5) != uint32_t(h.pq) || bits(pic[4], 0, 1) != uint32_t(h.pquantizer) || bits(pic[4], 1, 1) != uint32_t(h.halfpq)) problem("quantizer");
    if (bits(pic[2], 13, 1) != uint32_t(h.rnd & 1) || bits(pic[2], 14, 1) != uint32_t(e.seq.quantizer_mode == vc1::kQuantFrameImplicit) ||
        bits(pic[2], 12, 1) != uint32_t(e.seq.resync_marker))
      problem("rounding, implicit quantizer or sync marker");
    if (bits(pic[2], 24, 8) != (e.mb_width + 1) / 2 - 1) problem("bit plane pitch");
    bool overlap = false;
    if (e.seq.overlap) {
      if (type == vc1::kPictureP) overlap = h.pq >= 9;
      if (intra) overlap = h.pq >= 9 || h.condover != vc1::kCondOverNone;
    }
    if (bits(pic[2], 4, 1) != uint32_t(overlap)) problem("overlap");
    const uint32_t condover = h.condover == vc1::kCondOverAll ? 2u : h.condover == vc1::kCondOverSelect ? 3u : 0u;
    if (bits(pic[3], 29, 2) != condover) problem("CONDOVER");
    if (bits(pic[3], 0, 8) != (type == vc1::kPictureB ? uint32_t(h.bfraction) : 0u)) problem("B scale factor");
    // DQUANT (VOPDQUANT): the alternative quantizer, its configuration and edges.
    uint32_t alt_pq = uint32_t(h.altpq), config = 0, mask = 0;
    if (e.seq.dquant == 2) {
      config = 1;
      mask = 15;
    } else if (e.seq.dquant == 1 && h.dquantfrm) {
      if (h.dqprofile == vc1::kDqAllMbs) config = h.dqbilevel ? 3 : 2;
      else {
        config = 1;
        mask = h.dqprofile == vc1::kDqFourEdges ? 15u : h.dqprofile == vc1::kDqDoubleEdges ? (h.dqsbedge == 3 ? 9u : 3u << h.dqsbedge) : 1u << h.dqsbedge;
      }
    } else {
      alt_pq = 0;
    }
    if (bits(pic[3], 16, 5) != (alt_pq & 31) || bits(pic[4], 2, 2) != config || bits(pic[4], 4, 4) != mask) problem("alternative quantizer");
    if (bits(pic[4], 8, 2) != uint32_t(h.mvrange) || bits(pic[4], 10, 2) != uint32_t(h.dmvrange)) problem("MV ranges");
    const bool b_field = field && (type == vc1::kPictureB || type == vc1::kPictureBI);
    const uint32_t frfd = field ? uint32_t(b_field ? h.frfd : h.refdist) : 0u, brfd = b_field ? uint32_t(h.brfd) : 0u;
    if (bits(pic[4], 16, 4) != frfd || bits(pic[4], 20, 4) != brfd) problem("reference distances");
    const uint32_t numref = field && type == vc1::kPictureB ? 1u : field && type == vc1::kPictureP ? uint32_t(h.numref) : 0u;
    if (bits(pic[4], 24, 1) != numref) problem("number of references");
    const bool one_field = field && type == vc1::kPictureP && !h.numref;
    const uint32_t polarity = one_field ? (h.reffield ? parity : parity ^ 1u) : 0u;
    if (bits(pic[4], 25, 1) != polarity) problem("reference field polarity");
    one_field_refs += one_field;
    const bool frame_il = h.fcm == vc1::kFcmFrameInterlace;
    if (bits(pic[4], 27, 1) != uint32_t(frame_il && type == vc1::kPictureP && h.fourmvswitch)) problem("4MVSWITCH");
    const int mode = h.mv_mode == vc1::kMvIntensityComp ? h.mv_mode2 : h.mv_mode;
    const bool unified = inter && !frame_il;
    const uint32_t unified_mode = !unified ? 0u : mode == vc1::kMv1Mv ? 1u : mode == vc1::kMv1MvHpel ? 2u : mode == vc1::kMv1MvHpelBilin ? 3u : 0u;
    if (bits(pic[4], 28, 2) != unified_mode || bits(pic[2], 8, 4) != (unified ? (mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | uint32_t(e.seq.fastuvmc) : 0u) ||
        bits(pic[4], 26, 1) != uint32_t(e.seq.fastuvmc))
      problem("motion vector mode");
    const bool progressive = h.fcm == vc1::kFcmProgressive;
    if (bits(pic[5], 0, 3) != uint32_t(progressive ? h.cbptab : h.icbptab) || bits(pic[5], 20, 3) != uint32_t(progressive ? h.mv_table_index : h.imvtab) ||
        bits(pic[5], 8, 3) != (progressive ? 0u : uint32_t(h.mbmodetab)) || bits(pic[5], 16, 2) != (progressive ? 0u : uint32_t(h.twomvbptab)) ||
        bits(pic[5], 18, 2) != (progressive ? 0u : uint32_t(h.fourmvbptab)))
      problem("tables");
    if (bits(pic[5], 3, 1) != uint32_t(h.dc_table_index) || bits(pic[5], 4, 2) != uint32_t(h.c_ac_table_index) ||
        bits(pic[5], 6, 2) != uint32_t(intra ? h.y_ac_table_index : h.c_ac_table_index))
      problem("coding sets");
    if (inter) {
      const bool ttmbf = e.seq.vstransform ? h.ttmbf : true;
      const int tt = e.seq.vstransform ? h.ttfrm : vc1::kTt8x8;
      const uint32_t want = tt == vc1::kTt8x4 ? 1u : tt == vc1::kTt4x8 ? 2u : tt == vc1::kTt4x4 ? 3u : 0u;
      if (bits(pic[5], 11, 1) != uint32_t(ttmbf) || bits(pic[5], 12, 2) != want) problem("transform type");
    }
    if (bits(pic[5], 24, 1) != uint32_t(h.fieldtx_raw) || bits(pic[5], 25, 1) != uint32_t(h.acpred_raw) || bits(pic[5], 26, 1) != uint32_t(h.overflags_raw) ||
        bits(pic[5], 27, 1) != uint32_t(h.direct_raw) || bits(pic[5], 28, 1) != uint32_t(h.skip_raw) || bits(pic[5], 29, 1) != uint32_t(h.mv_type_raw) ||
        bits(pic[5], 30, 1) != uint32_t(h.forward_raw))
      problem("raw bit plane flags");
    // The bit planes the header codes: present when one is, and only those bits used.
    if (progressive) {
      check_bitplanes(b, e);
    } else {
      const bool select = h.condover == vc1::kCondOverSelect;
      uint32_t allowed = 0;
      if (intra) allowed = (!frame_il || h.fieldtx_raw ? 0u : 1u) | (h.acpred_raw ? 0u : 2u) | (select && !h.overflags_raw ? 4u : 0u);
      else if (type == vc1::kPictureP) allowed = frame_il && !h.skip_raw ? 2u : 0u;
      else allowed = frame_il ? ((h.direct_raw ? 0u : 1u) | (h.skip_raw ? 0u : 2u)) : (h.forward_raw ? 0u : 4u);
      if (bits(pic[5], 31, 1) != uint32_t(allowed != 0)) problem("bit plane presence");
      with_bitplanes += allowed != 0;
      if (allowed) {
        const uint32_t pitch = (e.mb_width + 1) / 2;
        const uint8_t* bytes = engine_.gtt(b.bitplane, uint64_t{pitch} * rows);
        if (!bytes) problem("bit plane buffer unmapped");
        for (uint32_t y = 0; bytes && y < rows; ++y)
          for (uint32_t x = 0; x < e.mb_width; ++x)
            if (((bytes[uint64_t{y} * pitch + x / 2] >> (4 * (x & 1))) & 0xF) & ~allowed) {
              problem("bit plane bit of a plane the header does not code");
              y = rows;
              break;
            }
      }
    }

    // The references: forward top, backward top, forward bottom, backward bottom (repeated); a second field's field of the first field's
    // parity is its own frame.
    int forward = e.forward_id;
    if (second && type == vc1::kPictureP && forward < 0) forward = e.anchor_id;
    const int backward = type == vc1::kPictureB ? e.backward_id : -1;
    int top = forward, bottom = forward;
    if (second) {
      if (h.tff) top = e.id;
      else bottom = e.id;
      if (forward < 0) top = bottom = e.id;
    }
    const int ids[4] = {top, backward >= 0 ? backward : top, bottom, backward >= 0 ? backward : bottom};
    if (intra) {
      for (uint64_t r : b.refs)
        if (r != 0) problem("intra picture with a reference");
    } else {
      for (uint32_t i = 0; i < 8; ++i) {
        const int id = ids[i % 4];
        const bool own = id == e.id;
        own_frame_refs += own && i < 4;
        if (own ? b.refs[i] != output : !holds(b.refs[i], index_of(id), layout.size)) {
          problem("reference " + std::to_string(i));
          break;
        }
      }
    }
    // Intensity compensation of the reference fields, then what MFX_VC1_PRED_PIPE_STATE must say.
    if (type == vc1::kPictureP && h.use_ic) {
      auto add = [&](int id, uint32_t p, int scale, int shift) {
        if (id < 0) return;
        FieldModel& f = state(id).f[p];
        if (!field) {
          f.ic = 1;
          f.scale[0] = uint32_t(scale);
          f.shift[0] = uint32_t(shift);
        } else if (f.ic < 2) {
          f.scale[f.ic] = uint32_t(scale);
          f.shift[f.ic] = uint32_t(shift);
          ++f.ic;
        }
      };
      if (!field) {
        add(ids[0], 0, h.lumscale, h.lumshift);
        add(ids[2], 1, h.lumscale, h.lumshift);
      } else {
        for (uint32_t p = 0; p < 2; ++p)
          if (((h.intcompfield >> p) & 1) && (h.numref || polarity == p)) add(ids[p ? 2 : 0], p, p ? h.lumscale2 : h.lumscale, p ? h.lumshift2 : h.lumshift);
      }
      ++compensated;
    }
    uint32_t want[6] = {0x72010004u, 0, 0, 0, 0, 0};
    if (inter) {
      const bool both = h.fcm != vc1::kFcmProgressive;
      const FieldModel& ft = state(ids[0]).f[0];
      want[1] |= (ft.ic > 0 ? 1u : 0u) << 10 | (ft.ic > 1 ? 1u : 0u) << 14 | (state(ids[0]).interlaced ? 1u : 0u) << 4;
      want[2] |= ft.scale[0] | ft.shift[0] << 16;
      want[3] |= ft.scale[1] | ft.shift[1] << 16;
      if (both) {
        const FieldModel& fb = state(ids[2]).f[1];
        want[1] |= (fb.ic > 0 ? 2u : 0u) << 10 | (fb.ic > 1 ? 2u : 0u) << 14 | (state(ids[2]).interlaced ? 4u : 0u) << 4;
        want[2] |= fb.scale[0] << 8 | fb.shift[0] << 24;
        want[3] |= fb.scale[1] << 8 | fb.shift[1] << 24;
        double_compensated += ft.ic > 1 || fb.ic > 1;
      }
      if (type == vc1::kPictureB) {
        const FieldModel& bt = state(ids[1]).f[0];
        want[1] |= (bt.ic > 0 ? 1u : 0u) << 8 | (state(ids[1]).interlaced ? 2u : 0u) << 4;
        want[4] |= bt.scale[0] | bt.shift[0] << 16;
        if (both) {
          const FieldModel& bb = state(ids[3]).f[1];
          want[1] |= (bb.ic > 0 ? 2u : 0u) << 8 | (state(ids[3]).interlaced ? 8u : 0u) << 4;
          want[4] |= bb.scale[0] << 8 | bb.shift[0] << 24;
        }
      }
      replicated += bits(want[1], 4, 4) != 0;
    }
    for (uint32_t i = 0; i < 6; ++i)
      if (b.pred[i] != want[i]) {
        problem("prediction pipe state DW" + std::to_string(i) + " " + hex(b.pred[i]) + " want " + hex(want[i]));
        break;
      }
    // Direct motion vectors per field: a P picture writes its parity's buffer, a B picture reads its backward anchor's of its parity.
    if (type == vc1::kPictureP) {
      if (!mapped(b.dmv_write, sizes.direct_mv)) problem("P picture without a direct MV buffer");
      if (field_dmv_.count({output, parity ^ 1u}) && field_dmv_[{output, parity ^ 1u}] == b.dmv_write) problem("both fields in one direct MV buffer");
      field_dmv_[{output, parity}] = b.dmv_write;
      cur.f[parity].dmv = true;
    } else if (b.dmv_write != 0) {
      problem("direct MV write outside a P picture");
    }
    const bool dmv_valid = bits(pic[2], 15, 1) != 0;
    if (type == vc1::kPictureB) {
      const PicModel& back = state(backward);
      const bool want_valid = back.f[parity].type == vc1::kPictureP && back.f[parity].dmv;
      const uint64_t back_surface = b.refs[parity ? 3 : 1];
      const uint64_t want_read = want_valid ? field_dmv_[{back_surface, parity}] : 0;
      if (dmv_valid != want_valid || b.dmv_read != want_read) problem("B direct MV read");
      direct_read += dmv_valid;
    } else if (dmv_valid || b.dmv_read != 0) {
      problem("direct MV read outside a B picture");
    }
    post_deblocking += lf;
    check_units(b, e, field ? rows : 0, part);
    if (field && !second) return;
    // "Decode": the CPU decoder's picture into the output, NV12 Y-tiled.
    paint(output, layout, e, index);
    ++frames;
    const uint32_t delta = base == kVcs1Base ? 0xA000u : 0u;
    engine_.registers[0x12800 + delta] = error_flags;
    engine_.registers[0x12850 + delta] = 0xC0DE0000u | uint32_t(index);
    engine_.registers[0x12868 + delta] = e.mb_width * e.mb_height;
  }

  void paint(uint64_t output, const intel_mfx::Nv12TiledLayout& layout, const Expected& e, size_t index) {
    uint8_t* out = engine_.gtt(output, layout.size);
    if (!out) return;
    const uint32_t w = e.mb_width * 16, h = e.mb_height * 16;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) out[intel_mfx::y_tile_offset(layout.pitch, x, y)] = e.plane[0][uint64_t{y} * e.stride[0] + x];
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x) {
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x, layout.chroma_offset_rows + y)] = e.plane[1][uint64_t{y} * e.stride[1] + x];
        out[intel_mfx::y_tile_offset(layout.pitch, 2 * x + 1, layout.chroma_offset_rows + y)] = e.plane[2][uint64_t{y} * e.stride[2] + x];
      }
    painted_[output] = int(index);
  }

  FakeIntelSklMedia& engine_;
  const std::vector<Expected>& expected_;
  const Observer& observer_;
  std::map<uint32_t, Batch> batches_;
  std::map<uint32_t, size_t> cursor_;
  std::map<uint32_t, uint32_t> part_;
  std::map<int, PicModel> state_;
  std::map<std::pair<uint64_t, uint32_t>, uint64_t> field_dmv_;
  std::map<uint64_t, int> painted_;
  std::map<uint64_t, uint64_t> dmv_of_;
  std::vector<std::string> problems_;
};

void report(const MediaModel& model, const FakeIntelSklMedia& engine) {
  for (const std::string& p : model.problems()) printf("  media model: %s\n", p.c_str());
  CHECK(model.problems().empty());
  if (engine.errors() != 0) printf("  video streamer: %u errors, first: %s (0x%08X)\n", engine.errors(), engine.first_error(), engine.unknown_header);
  CHECK(engine.errors() == 0);
}

DecoderConfig vc1_config(const Reference& ref) {
  DecoderConfig c;
  c.codec = VideoCodec::Vc1;
  c.output = PixelFormat::I420;
  c.codec_config = ref.config();
  c.width = ref.stream.width;
  c.height = ref.stream.height;
  return c;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

IntelSklVc1Decoder* as_vc1(IVideoDecoder* d) { return static_cast<IntelSklVc1Decoder*>(d); }

bool same_frames(const Output& a, const Output& b) {
  if (a.frames.size() != b.frames.size()) return false;
  for (size_t i = 0; i < a.frames.size(); ++i)
    if (a.frames[i] != b.frames[i]) return false;
  return true;
}

// ---------------------------------------------------------------- tests

void test_helpers() {
  // Sizes (see the header): a 45 x 36 macroblock picture.
  const SklVc1BufferBytes s = vc1_buffer_bytes(45, 36);
  CHECK(s.intra_row_store == 45 * 64 && s.deblocking_row_store == 45 * 64 * 7 && s.bsd_mpc_row_store == 45 * 128);
  CHECK(s.direct_mv == 64 * 36 * 128 && s.bitplane_pitch == 23 && s.bitplane == 23 * 36);
  CHECK(vc1_buffer_bytes(120, 68).direct_mv == 120 * 68 * 128);

  // The stored bit offset: no prevention byte, one before the macroblock byte, the split case, past the end.
  {
    uint8_t u[] = {0x12, 0x34, 0x56, 0x78};
    uint32_t bits = 0;
    CHECK(vc1_stored_bit_offset(ByteView(u, 4), 19, &bits) && bits == 19);
    CHECK(vc1_stored_bit_offset(ByteView(u, 4), 5, &bits) && bits == 5);
    CHECK(!vc1_stored_bit_offset(ByteView(u, 4), 32, &bits));
  }
  {
    // Unescaped 00 00 01 AB: stored 00 00 03 01 AB. Byte 3 (AB) is stored byte 4.
    uint8_t u[] = {0x00, 0x00, 0x03, 0x01, 0xAB};
    uint32_t bits = 0;
    CHECK(vc1_stored_bit_offset(ByteView(u, 5), 3 * 8 + 2, &bits) && bits == 4 * 8 + 2);
    CHECK(vc1_stored_bit_offset(ByteView(u, 5), 2 * 8, &bits) && bits == 3 * 8);
    CHECK(u[2] == 0x03);   // untouched
  }
  {
    // Unescaped 11 00 00 02 22: stored 11 00 00 03 02 22. The macroblock byte is the second zero (stored 2): the engine starts on the
    // 03, made a zero.
    uint8_t u[] = {0x11, 0x00, 0x00, 0x03, 0x02, 0x22};
    uint32_t bits = 0;
    CHECK(vc1_stored_bit_offset(ByteView(u, 6), 2 * 8 + 6, &bits) && bits == 3 * 8 + 6);
    CHECK(u[3] == 0x00);
    const std::vector<uint8_t> seen = unescape(u + 3, 3), want = {0x00, 0x02, 0x22};
    CHECK(seen == want);
  }
  {
    uint8_t u[] = {0x00, 0x00, 0x03};
    uint32_t bits = 0;
    CHECK(vc1_stored_bit_offset(ByteView(u, 3), 2 * 8, &bits) && bits == 2 * 8);   // a 03 at the very end is data
    CHECK(!vc1_stored_bit_offset(ByteView(u, 3), 3 * 8, &bits));
    CHECK(!vc1_stored_bit_offset(ByteView(), 0, &bits));
  }

  // Bit plane packing: a 3 x 2 P picture with skip and motion vector type planes.
  {
    vc1::PictureHeader pic;
    pic.type = vc1::kPictureP;
    const uint8_t skip[6] = {1, 0, 1, 0, 1, 1}, mvtype[6] = {0, 1, 1, 1, 0, 0};
    vc1::OffloadPicture o;
    o.pic = &pic;
    o.skip_plane = ArrayView<const uint8_t>(skip, 6);
    o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 6);
    uint8_t out[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(vc1_pack_bitplanes(o, 3, 2, 2, ByteView(out, 4)));
    CHECK(out[0] == (0x2 | (0x4 << 4)) && out[1] == 0x6 && out[2] == (0x4 | (0x2 << 4)) && out[3] == 0x2);
    CHECK(!vc1_pack_bitplanes(o, 3, 2, 2, ByteView(out, 3)));    // too small
    CHECK(!vc1_pack_bitplanes(o, 3, 2, 1, ByteView(out, 4)));    // pitch below the width
    o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 5);       // shorter than the picture
    CHECK(!vc1_pack_bitplanes(o, 3, 2, 2, ByteView(out, 4)));
    pic.type = vc1::kPictureB;
    o.mv_type_plane = ArrayView<const uint8_t>();
    o.direct_plane = ArrayView<const uint8_t>(mvtype, 6);
    CHECK(vc1_pack_bitplanes(o, 3, 2, 2, ByteView(out, 4)));
    CHECK(out[0] == (0x2 | (0x1 << 4)) && out[1] == 0x3 && out[2] == (0x1 | (0x2 << 4)) && out[3] == 0x2);
    vc1::OffloadPicture none;
    CHECK(!vc1_pack_bitplanes(none, 3, 2, 2, ByteView(out, 4)));
  }
}

// ---- the interlaced header reader and its helpers

// The standard's bit plane codes (IMODE, NORM-2, NORM-6), for the test's own encoder.
namespace tables {
#include "Hardware/VideoCodec/Software/Vc1Tables.inc"
}

class TestBitWriter {
 public:
  void put(uint32_t value, int bits) {
    for (int i = bits - 1; i >= 0; --i) {
      if ((count_ & 7) == 0) bytes.push_back(0);
      if ((value >> i) & 1) bytes.back() |= uint8_t(0x80u >> (count_ & 7));
      ++count_;
    }
  }
  uint64_t count() const { return count_; }
  std::vector<uint8_t> bytes;

 private:
  uint64_t count_ = 0;
};

enum TestImode { kRaw = 0, kNorm2, kDiff2, kNorm6, kDiff6, kRowSkip, kColSkip };

// 8.7: a bit plane of `w` x `h` coded with `imode` and `invert` (the encoder side of the reader).
void encode_bitplane(TestBitWriter& bw, const std::vector<uint8_t>& plane, uint32_t w, uint32_t h, int imode, bool invert) {
  bw.put(invert, 1);
  bw.put(tables::kImodeCode[imode], tables::kImodeBits[imode]);
  if (imode == kRaw) return;
  std::vector<uint8_t> v(plane);
  auto at = [&](uint32_t x, uint32_t y) { return plane[uint64_t{y} * w + x]; };
  if (imode == kDiff2 || imode == kDiff6) {
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint8_t pred;
        if (x == 0 && y == 0) pred = invert;
        else if (y == 0) pred = at(x - 1, 0);
        else if (x == 0) pred = at(0, y - 1);
        else pred = at(x - 1, y) != at(x, y - 1) ? uint8_t(invert) : at(x - 1, y);
        v[uint64_t{y} * w + x] = at(x, y) ^ pred;
      }
  } else if (invert) {
    for (uint8_t& b : v) b ^= 1;
  }
  auto bit = [&](uint32_t x, uint32_t y) { return v[uint64_t{y} * w + x]; };
  auto rowskip = [&](uint32_t x0, uint32_t ww, uint32_t y0, uint32_t hh) {
    for (uint32_t y = y0; y < y0 + hh; ++y) {
      bool any = false;
      for (uint32_t x = x0; x < x0 + ww; ++x) any |= bit(x, y) != 0;
      bw.put(any, 1);
      if (any)
        for (uint32_t x = x0; x < x0 + ww; ++x) bw.put(bit(x, y), 1);
    }
  };
  auto colskip = [&](uint32_t x0, uint32_t ww, uint32_t y0, uint32_t hh) {
    for (uint32_t x = x0; x < x0 + ww; ++x) {
      bool any = false;
      for (uint32_t y = y0; y < y0 + hh; ++y) any |= bit(x, y) != 0;
      bw.put(any, 1);
      if (any)
        for (uint32_t y = y0; y < y0 + hh; ++y) bw.put(bit(x, y), 1);
    }
  };
  if (imode == kNorm2 || imode == kDiff2) {
    const uint64_t n = uint64_t{w} * h;
    uint64_t i = 0;
    if (n & 1) bw.put(v[i++], 1);
    for (; i < n; i += 2) {
      const uint32_t sym = v[i] | uint32_t(v[i + 1]) << 1;
      bw.put(tables::kNorm2Code[sym], tables::kNorm2Bits[sym]);
    }
  } else if (imode == kNorm6 || imode == kDiff6) {
    if (h % 3 == 0 && w % 3 != 0) {
      for (uint32_t y = 0; y < h; y += 3)
        for (uint32_t x = w & 1; x < w; x += 2) {
          uint32_t sym = 0;
          for (uint32_t b = 0; b < 6; ++b) sym |= uint32_t(bit(x + (b & 1), y + b / 2)) << b;
          bw.put(tables::kNorm6Code[sym], tables::kNorm6Bits[sym]);
        }
      if (w & 1) colskip(0, 1, 0, h);
    } else {
      const uint32_t left = w % 3;
      for (uint32_t y = h & 1; y < h; y += 2)
        for (uint32_t x = left; x < w; x += 3) {
          uint32_t sym = 0;
          for (uint32_t b = 0; b < 6; ++b) sym |= uint32_t(bit(x + b % 3, y + b / 3)) << b;
          bw.put(tables::kNorm6Code[sym], tables::kNorm6Bits[sym]);
        }
      if (left) colskip(0, left, 0, h);
      if (h & 1) rowskip(left, w - left, 0, 1);
    }
  } else if (imode == kRowSkip) {
    rowskip(0, w, 0, h);
  } else {
    colskip(0, w, 0, h);
  }
}

// The units of a stored Advanced profile packet (each with its start code).
std::vector<std::vector<uint8_t>> split_units(const std::vector<uint8_t>& p) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < p.size(); ++i)
    if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) starts.push_back(i);
  std::vector<std::vector<uint8_t>> units;
  for (size_t k = 0; k < starts.size(); ++k) units.emplace_back(p.begin() + starts[k], p.begin() + (k + 1 < starts.size() ? starts[k + 1] : p.size()));
  return units;
}

void test_header_helpers() {
  drivertest::DmaArena arena;
  // FPTYPE (9.1.1.4): I/I, I/P, P/I, P/P, B/B, B/BI, BI/B, BI/BI.
  static_assert(vc1_field_type(0, false) == vc1::kPictureI && vc1_field_type(0, true) == vc1::kPictureI);
  static_assert(vc1_field_type(1, false) == vc1::kPictureI && vc1_field_type(1, true) == vc1::kPictureP);
  static_assert(vc1_field_type(2, false) == vc1::kPictureP && vc1_field_type(2, true) == vc1::kPictureI);
  static_assert(vc1_field_type(3, false) == vc1::kPictureP && vc1_field_type(3, true) == vc1::kPictureP);
  static_assert(vc1_field_type(4, false) == vc1::kPictureB && vc1_field_type(5, true) == vc1::kPictureBI);
  static_assert(vc1_field_type(6, false) == vc1::kPictureBI && vc1_field_type(6, true) == vc1::kPictureB);
  static_assert(vc1_field_type(7, false) == vc1::kPictureBI && vc1_field_type(7, true) == vc1::kPictureBI);

  // Emulation prevention: 00 00 03 0x (x < 4) loses the 03; 00 00 03 04 keeps it; a short unit is copied.
  {
    ByteBuffer out(arena);
    const uint8_t a[] = {0x11, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x03, 0x04, 0x00, 0x00, 0x03};
    CHECK(vc1_unescape(ConstByteView(a, sizeof a), &out));
    const std::vector<uint8_t> want = {0x11, 0x00, 0x00, 0x01, 0x00, 0x00, 0x03, 0x04, 0x00, 0x00, 0x03};
    CHECK(std::vector<uint8_t>(out.view().data(), out.view().data() + out.size()) == want);
    const uint8_t b[] = {0x00, 0x03};
    CHECK(vc1_unescape(ConstByteView(b, 2), &out) && out.size() == 2);
    CHECK(vc1_unescape(ConstByteView(), &out) && out.size() == 0);
  }

  // The reference fields: forward top / backward top / forward bottom / backward bottom.
  {
    SklVc1RefFields r = vc1_reference_fields(5, 2, -1, false, true);
    CHECK(r.slot[0] == 2 && r.slot[1] == 2 && r.slot[2] == 2 && r.slot[3] == 2);
    r = vc1_reference_fields(5, 2, -1, true, true);   // second (bottom) field: the top field is its own frame's
    CHECK(r.slot[0] == 5 && r.slot[1] == 5 && r.slot[2] == 2 && r.slot[3] == 2);
    r = vc1_reference_fields(5, 2, -1, true, false);  // bottom field first: the second (top) field refers to its own bottom field
    CHECK(r.slot[0] == 2 && r.slot[2] == 5 && r.slot[3] == 5);
    r = vc1_reference_fields(5, -1, -1, true, true);  // a second P field of an I field: both its own
    CHECK(r.slot[0] == 5 && r.slot[2] == 5);
    r = vc1_reference_fields(5, 2, 3, false, true);   // B: both anchors
    CHECK(r.slot[0] == 2 && r.slot[1] == 3 && r.slot[2] == 2 && r.slot[3] == 3);
  }

  // Packing three planes: bit k of each nibble is plane k, the even macroblock in the low nibble; a missing plane is zero.
  {
    const uint8_t p0[6] = {1, 0, 0, 1, 1, 0}, p2[6] = {0, 0, 1, 1, 0, 1};
    const ArrayView<const uint8_t> planes[3] = {ArrayView<const uint8_t>(p0, 6), ArrayView<const uint8_t>(), ArrayView<const uint8_t>(p2, 6)};
    uint8_t out[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(vc1_pack_planes(planes, 3, 2, 3, ByteView(out, 6)));
    CHECK(out[0] == 0x01 && out[1] == 0x04 && out[2] == 0 && out[3] == (0x5 | 0x1 << 4) && out[4] == 0x4 && out[5] == 0);
    CHECK(!vc1_pack_planes(planes, 3, 2, 1, ByteView(out, 6)));   // pitch below the width
    CHECK(!vc1_pack_planes(planes, 3, 2, 3, ByteView(out, 5)));   // buffer too small
    const ArrayView<const uint8_t> short_planes[3] = {ArrayView<const uint8_t>(p0, 5), ArrayView<const uint8_t>(), ArrayView<const uint8_t>()};
    CHECK(!vc1_pack_planes(short_planes, 3, 2, 3, ByteView(out, 6)));
  }

  // Bit planes in every mode, inverted and not, on shapes that take each tiling path (2x3, 3x2, the left columns, the top row).
  SklVc1HeaderReader reader(arena);
  CHECK(reader.init() && reader.ready());
  {
    const uint32_t shapes[][2] = {{1, 1}, {2, 3}, {4, 6}, {5, 6}, {3, 2}, {6, 4}, {7, 5}, {8, 3}, {11, 9}, {45, 18}};
    uint32_t seed = 7;
    int cases = 0;
    for (const auto& shape : shapes) {
      const uint32_t w = shape[0], h = shape[1];
      for (int density = 0; density < 3; ++density) {
        std::vector<uint8_t> plane(uint64_t{w} * h);
        for (uint8_t& b : plane) {
          seed = seed * 1103515245u + 12345u;
          b = density == 0 ? 0 : density == 1 ? uint8_t(((seed >> 16) & 7) == 0) : uint8_t((seed >> 16) & 1);
        }
        for (int imode = kRaw; imode <= kColSkip; ++imode)
          for (int invert = 0; invert < 2; ++invert) {
            TestBitWriter bw;
            encode_bitplane(bw, plane, w, h, imode, invert);
            const uint64_t used = bw.count();
            bw.put(0x5A, 8);   // what follows the plane
            vc1::BitReader br(ConstByteView(bw.bytes.data(), bw.bytes.size()));
            ByteBuffer out(arena);
            bool raw = false;
            const bool ok = reader.read_bitplane(br, w, h, &out, &raw);
            CHECK(ok && raw == (imode == kRaw) && br.position() == used);
            if (imode != kRaw) CHECK(out.size() == plane.size() && std::vector<uint8_t>(out.view().data(), out.view().data() + out.size()) == plane);
            // Truncated anywhere inside the plane: refused.
            if (imode != kRaw && used > 8) {
              const uint64_t keep = (used - 1) / 8;
              vc1::BitReader cut(ConstByteView(bw.bytes.data(), keep));
              CHECK(!reader.read_bitplane(cut, w, h, &out, &raw));
            }
            ++cases;
          }
      }
    }
    CHECK(cases == 10 * 3 * 14);
    // A plane of no macroblocks, and an IMODE that is no code (0000 is raw, 0001 diff-6: every 4 bit prefix is one; out of bits).
    vc1::BitReader empty((ConstByteView()));
    ByteBuffer out(arena);
    bool raw = false;
    CHECK(!reader.read_bitplane(empty, 3, 3, &out, &raw));
    CHECK(!reader.read_bitplane(empty, 0, 3, &out, &raw));
  }

  // The reader on the frames of real interlaced streams: each frame and field unit reads (its header agrees with what the CPU decoder
  // read), a unit cut before its first macroblock is refused, and any bit flipped is either read or refused (the sanitizers watch).
  for (const char* name : {"adv_fi_b", "adv_fr_b", "adv_fr_p", "adv_rmap_il", "adv_fi_slices", "adv_fi_mv"}) {
    Reference ref;
    CHECK(make_reference(arena, name, &ref));
    if (ref.observer.pictures.empty()) continue;
    const vc1::SequenceHeader seq = ref.observer.pictures.front().seq;
    size_t picture = 0;
    int read = 0, refdist = 0;
    uint32_t seed = 11;
    for (const std::vector<uint8_t>& packet : ref.stream.packets) {
      vc1::PictureHeader first;
      bool have_first = false;
      for (const std::vector<uint8_t>& unit : split_units(packet)) {
        if (unit.size() < 5) continue;
        const uint8_t code = unit[3];
        if (code != 0x0D && code != 0x0C) continue;
        const ConstByteView body(unit.data() + 4, unit.size() - 4);
        vc1::PictureHeader h;
        SklVc1Planes planes(arena);
        uint32_t mb_bits = 0;
        bool ok;
        if (code == 0x0D) {
          ok = reader.read_frame(seq, body, refdist, &h, &planes, &mb_bits);
          if (!ok || h.skipped) continue;   // a progressive frame or a skipped one (the CPU decoder's own)
          // Find the observer's picture of this frame.
          while (picture < ref.observer.pictures.size() && ref.observer.pictures[picture].pic.fcm != h.fcm) ++picture;
          if (picture < ref.observer.pictures.size()) {
            const vc1::PictureHeader& want = ref.observer.pictures[picture].pic;
            const bool agree = want.type == h.type && want.pq == h.pq && want.tff == h.tff && want.mv_mode == h.mv_mode && want.refdist == h.refdist;
            if (!agree)
              printf("  %s picture %zu: type %d/%d pq %d/%d tff %d/%d mv %d/%d refdist %d/%d\n", name, picture, want.type, h.type, want.pq, h.pq,
                     want.tff, h.tff, want.mv_mode, h.mv_mode, want.refdist, h.refdist);
            CHECK(agree);
            ++picture;
          }
          if (h.fcm == vc1::kFcmFieldInterlace) refdist = h.refdist;
          first = h;
          have_first = h.fcm == vc1::kFcmFieldInterlace;
        } else {
          if (!have_first) continue;
          ok = reader.read_second_field(seq, first, body, &h, &planes, &mb_bits);
          CHECK(ok);
          if (!ok) continue;
        }
        ++read;
        // Cut before the first macroblock: refused.
        for (uint64_t keep = 0; keep * 8 < mb_bits && keep < body.size(); ++keep) {
          vc1::PictureHeader t;
          SklVc1Planes tp(arena);
          uint32_t tb = 0;
          const bool cut_ok = code == 0x0D ? reader.read_frame(seq, body.first(keep), refdist, &t, &tp, &tb)
                                           : reader.read_second_field(seq, first, body.first(keep), &t, &tp, &tb);
          if (cut_ok) {
            CHECK(!cut_ok);
            break;
          }
        }
        // Bit flips in the header bytes.
        for (int k = 0; k < 16; ++k) {
          std::vector<uint8_t> damaged(body.data(), body.data() + body.size());
          seed = seed * 1103515245u + 12345u;
          const uint64_t at = (seed >> 8) % std::max<uint64_t>(1, std::min<uint64_t>(damaged.size(), mb_bits / 8 + 1));
          damaged[at] ^= uint8_t(1u << ((seed >> 4) & 7));
          vc1::PictureHeader t;
          SklVc1Planes tp(arena);
          uint32_t tb = 0;
          const bool flipped_ok = code == 0x0D ? reader.read_frame(seq, ConstByteView(damaged.data(), damaged.size()), refdist, &t, &tp, &tb)
                                               : reader.read_second_field(seq, first, ConstByteView(damaged.data(), damaged.size()), &t, &tp, &tb);
          if (flipped_ok) CHECK(tb <= damaged.size() * 8 && tp.rows <= uint32_t(seq.mb_height));
        }
      }
    }
    printf("  %s: %d interlaced headers read\n", name, read);
    CHECK(read > 0);
  }
  // A progressive sequence is not this reader's.
  {
    vc1::SequenceHeader progressive;
    progressive.profile = vc1::kAdvanced;
    progressive.mb_width = 4;
    progressive.mb_height = 4;
    const uint8_t unit[] = {0xC0, 0x00, 0x00, 0x00};
    vc1::PictureHeader h;
    SklVc1Planes planes(arena);
    uint32_t mb_bits = 0;
    CHECK(!reader.read_frame(progressive, ConstByteView(unit, 4), 0, &h, &planes, &mb_bits));
  }
}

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
  CHECK(device->can_decode(VideoCodec::Vc1));
  Reference ref;
  CHECK(make_reference(board.arena(), "sm_intra", &ref));
  CHECK(as_vc1(device->create_decoder(vc1_config(ref)).get()) != nullptr);
  // STRUCT_C of the Complex profile (2 in bits 31:30): the CPU decoder refuses it, so the session is not made.
  DecoderConfig complex = vc1_config(ref);
  const uint8_t bad[4] = {0x80, 0x00, 0x00, 0x00};
  complex.codec_config = ConstByteView(bad, 4);
  CHECK(!device->create_decoder(complex));
  DecoderConfig big = vc1_config(ref);
  big.width = 4096;
  CHECK(!device->create_decoder(big));
  CHECK(instance->video_unit()->live_sessions() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// `on_engine`: the stream's pictures go to the engine (false: the CPU decoder keeps the sequence, no batch is sent).
// `sliced`: the stream must have pictures in slices on the engine.
void test_stream(uint16_t device_id, const char* name, bool sliced = false) {
  FakeIntelSklBoard board(device_id, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), name, &ref));
  // What the CPU decoder offloads (Vc1Core: no range reduction; range mapping of the entry point is applied to its output pictures,
  // whoever decoded them) and the session takes (progressive and interlaced sequences). A field pair is two jobs.
  const vc1::SequenceHeader& seq = ref.observer.pictures.front().seq;
  const bool on_engine = !seq.rangered;
  size_t jobs = 0;
  for (const Expected& e : ref.observer.pictures) jobs += e.pic.fcm == vc1::kFcmFieldInterlace ? 2 : 1;
  MediaModel model(engine, ref.observer);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    const bool same = same_frames(out, ref.out);
    if (!same) printf("  %s: %zu frames, the CPU decoder %zu\n", name, out.frames.size(), ref.out.frames.size());
    CHECK(same);
    IntelSklVc1Decoder* v = as_vc1(d.get());
    printf("  %s: %zu pictures (%zu skipped), %llu on the engine, %llu failed, %u batches (%u with slices, %u bit planes, %u IC, %u direct MV reads, "
           "%u loop filtered, %u split starts)\n",
           name, ref.observer.pictures.size(), ref.observer.skipped, (unsigned long long)v->pictures_decoded(), (unsigned long long)v->pictures_failed(),
           model.pictures, model.multi_unit, model.with_bitplanes, model.compensated, model.direct_read, model.post_deblocking, model.split_starts);
    if (seq.interlace)
      printf("  %s: %u field jobs, %u interlaced frame jobs, %u own-frame references, %u replicated, %u double IC, %u one-field P\n", name,
             model.field_jobs, model.frame_jobs, model.own_frame_refs, model.replicated, model.double_compensated, model.one_field_refs);
    CHECK(v->pictures_failed() == 0 && v->pictures_flagged() == 0);
    CHECK(d->statistics().errors == 0 && d->statistics().frames == out.frames.size());
    const std::vector<FakeIntelSklMedia::Batch> batches = engine.batches();
    if (on_engine) {
      CHECK(v->pictures_decoded() == ref.observer.pictures.size() + ref.observer.skipped);
      CHECK(v->pictures_skipped() == ref.observer.skipped);
      CHECK(model.pictures == jobs && batches.size() == jobs && model.frames + (seq.interlace ? 0 : model.pictures) >= ref.observer.pictures.size());
      if (sliced) CHECK(model.multi_unit >= 3);
      CHECK((v->last_status().frame_crc >> 16) == 0xC0DEu && (v->last_status().frame_crc & 0xFFFF) == ref.observer.pictures.size() - 1);
      bool on_vcs0 = true;
      for (const FakeIntelSklMedia::Batch& b : batches) on_vcs0 = on_vcs0 && b.base == kVcs0Base;
      CHECK(on_vcs0);
    } else {
      CHECK(v->pictures_decoded() == 0 && batches.empty() && model.pictures == 0);
    }
  }
  report(model, engine);
  CHECK(instance->video_unit()->live_sessions() == 0);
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
  Reference ref;
  CHECK(make_reference(board.arena(), "adv_ipb", &ref));
  MediaModel model(engine, ref.observer);
  {
    UniquePointer<IVideoDecoder> a = instance->video_codec()->create_decoder(vc1_config(ref));
    UniquePointer<IVideoDecoder> b = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(as_vc1(a.get())->engine() == Engine::Vcs0 && as_vc1(b.get())->engine() == Engine::Vcs1);
    Output out;
    decode_all(*b, ref, &out);
    CHECK(same_frames(out, ref.out));
    CHECK(model.vcs1_pictures == ref.observer.pictures.size());
    CHECK((as_vc1(b.get())->last_status().frame_crc >> 16) == 0xC0DEu);
    bool on_vcs1 = true;
    for (const FakeIntelSklMedia::Batch& batch : engine.batches()) on_vcs1 = on_vcs1 && batch.base == kVcs1Base;
    CHECK(on_vcs1);
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_error_flag() {
  FakeIntelSklBoard board(0x5912, 0x2);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "sm_ipp", &ref));
  MediaModel model(engine, ref.observer);
  model.error_flags = 0x4;
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out);
    CHECK(same_frames(out, ref.out));
    IntelSklVc1Decoder* v = as_vc1(d.get());
    CHECK(v->pictures_flagged() == ref.observer.pictures.size() && v->last_status().error_flags == 0x4);
    CHECK(d->statistics().errors == ref.observer.pictures.size());
  }
  report(model, engine);
  instance->stop();
}

// A picture that does not end: later pictures are refused without touching the session's memory until the GT reset ends it.
void test_hang() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt& gt = *instance->gt();
  Reference ref;
  CHECK(make_reference(board.arena(), "sm_intra_q", &ref));
  CHECK(ref.units() >= 4 && ref.observer.skipped == 0);
  MediaModel model(engine, ref.observer);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklVc1Decoder* v = as_vc1(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(v->pictures_decoded() == 1);
    board.hang(kVcs0Base);
    feed(*d, ref, 1, 2, &out);
    CHECK(v->pictures_failed() == 1 && v->session().pictures_run() == 2);
    model.skip(kVcs0Base);
    const size_t runs = engine.batches().size();
    feed(*d, ref, 2, 3, &out);
    CHECK(v->pictures_failed() == 2 && v->session().pictures_run() == 2 && engine.batches().size() == runs);
    model.skip(kVcs0Base);
    board.unhang(kVcs0Base);
    CHECK(gt.reset_gt() == MemStatus::Ok);
    feed(*d, ref, 3, ref.units(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(v->pictures_decoded() == ref.observer.pictures.size() - 2 && v->pictures_failed() == 2);
    CHECK(out.frames.size() == ref.out.frames.size());
    bool tail_same = out.frames.size() == ref.out.frames.size();
    for (size_t i = 3; tail_same && i < out.frames.size(); ++i) tail_same = out.frames[i] == ref.out.frames[i];
    CHECK(tail_same);
    CHECK(d->statistics().errors == 2);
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
  Reference ref;
  CHECK(make_reference(board.arena(), "adv_intra", &ref));
  MediaModel model(engine, ref.observer);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(d);
    if (!d) return;
    IntelSklVc1Decoder* v = as_vc1(d.get());
    Output out;
    feed(*d, ref, 0, 1, &out);
    CHECK(instance->suspend());
    const size_t runs = engine.batches().size();
    feed(*d, ref, 1, 2, &out);
    CHECK(v->pictures_failed() == 1 && engine.batches().size() == runs);
    model.skip(kVcs0Base);
    CHECK(instance->resume());
    feed(*d, ref, 2, ref.units(), &out);
    d->flush();
    drain(*d, &out);
    CHECK(v->pictures_decoded() == ref.observer.pictures.size() - 1);
    CHECK(out.frames.size() == ref.out.frames.size());
  }
  report(model, engine);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

// The instance stopped under a live session: the session refuses pictures and is destroyed later without touching the GT.
void test_stop_under_session() {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(make_reference(board.arena(), "sm_ipp", &ref));
  MediaModel model(engine, ref.observer);
  UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref, 0, 2, &out);
  CHECK(as_vc1(d.get())->pictures_decoded() == 2);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
  feed(*d, ref, 2, 3, &out);
  CHECK(as_vc1(d.get())->pictures_failed() == 1);
  d.reset();
  report(model, engine);
}

// Device memory failing at each allocation of the first picture: that picture fails (grey), nothing leaks, and the stream goes on.
void test_allocation_failures() {
  for (uint32_t fail_at = 0; fail_at < 24; ++fail_at) {
    FakeIntelSklBoard board(0x1912, 0x7);
    FakeIntelSklMedia engine(board);
    DriverRegistry registry;
    DriverHost host(registry, board.services());
    IntelSklInstance* instance = start_on(board, registry, host);
    CHECK(instance != nullptr);
    if (!instance) return;
    Reference ref;
    CHECK(make_reference(board.arena(), "adv_ipp", &ref));
    MediaModel model(engine, ref.observer);
    const uint64_t live = board.arena().live_device_allocations();
    {
      UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
      CHECK(d);
      if (!d) return;
      IntelSklVc1Decoder* v = as_vc1(d.get());
      Output out;
      board.arena().fail_after(fail_at, true);
      feed(*d, ref, 0, 1, &out);
      board.arena().clear_failures();
      if (v->pictures_failed() == 1) model.skip(kVcs0Base);
      else CHECK(v->pictures_decoded() == 1);
      feed(*d, ref, 1, 2, &out);
      CHECK(v->pictures_decoded() >= 1);
    }
    CHECK(board.arena().live_device_allocations() == live);
    // A failed first picture makes the later ones predict from grey on both sides; the model's references are what it painted, so
    // only a stream that decoded from the start is checked against it.
    if (model.pictures == 2) report(model, engine);
    CHECK(engine.errors() == 0);
    instance->stop();
    CHECK(board.arena().live_device_allocations() == 0);
  }
}

// Damaged streams: every picture either reaches the engine or fails, nothing is read or written out of bounds (the sanitizers), and as
// many frames come out as from the CPU decoder given the same bytes.
void test_damaged(const char* name, uint32_t seed) {
  FakeIntelSklBoard board(0x1912, 0x7);
  FakeIntelSklMedia engine(board);
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  Reference ref;
  CHECK(load(name, &ref.stream));
  // Flip one bit in every packet past its first bytes (the headers survive more often), and cut the last packet in half.
  uint32_t x = seed;
  for (std::vector<uint8_t>& p : ref.stream.packets) {
    x = x * 1103515245u + 12345u;
    if (p.size() > 8) p[8 + (x >> 8) % (p.size() - 8)] ^= uint8_t(1u << ((x >> 4) & 7));
  }
  ref.stream.packets.back().resize(ref.stream.packets.back().size() / 2);
  make_reference_from(board.arena(), &ref);
  MediaModel model(engine, ref.observer);
  {
    UniquePointer<IVideoDecoder> d = instance->video_codec()->create_decoder(vc1_config(ref));
    CHECK(d);
    if (!d) return;
    Output out;
    decode_all(*d, ref, &out, /*must_accept=*/false);
    CHECK(out.frames.size() == ref.out.frames.size());
    IntelSklVc1Decoder* v = as_vc1(d.get());
    CHECK(v->pictures_decoded() + v->pictures_failed() <= ref.observer.pictures.size() + ref.observer.skipped);
  }
  CHECK(engine.errors() == 0);
  instance->stop();
  CHECK(board.arena().live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_header_helpers();
  test_device();
  // Simple and Main profile.
  test_stream(0x1912, "simple_intra");
  test_stream(0x1912, "sp_ipp");
  test_stream(0x1912, "sm_intra");
  test_stream(0x5912, "sm_intra_lf");
  test_stream(0x5912, "sm_intra_q");
  test_stream(0x1912, "sm_intra_nu");
  test_stream(0x1912, "sm_ipp");
  test_stream(0x3E92, "sm_ipp_q");
  test_stream(0x1912, "sm_ipp_nu");
  test_stream(0x1912, "sm_ipb");
  test_stream(0x5A84, "sm_ipb_f");   // Broxton/Apollo Lake: LP, no LLC
  test_stream(0x1912, "main_rr_ipp");   // range reduction: the CPU decoder keeps it
  test_stream(0x1912, "main_rr_ipb");
  // Advanced profile, progressive.
  test_stream(0x1912, "adv_intra");
  test_stream(0x1912, "adv_intra_lf");
  test_stream(0x5912, "adv_intra_odd");
  test_stream(0x1912, "adv_ipp");
  test_stream(0x3E92, "adv_ipp_odd");
  test_stream(0x1912, "adv_ipb");
  test_stream(0x1912, "adv_fr_slices");
  test_stream(0x1912, "adv_fr_narrow");
  test_stream(0x1912, "adv_skip");
  test_stream(0x1912, "adv_mix_a");
  test_stream(0x5912, "adv_mix_b");
  test_stream(0x1912, "adv_mix_odd");
  // Progressive pictures in slices (this unit's streams).
  test_stream(0x1912, "skl_slices", true);
  test_stream(0x5912, "skl_slices_odd", true);
  // Interlaced sequences (the CPU decoder's) and range mapping.
  test_stream(0x1912, "adv_il_ipp");
  test_stream(0x1912, "adv_fi_ipp");
  test_stream(0x1912, "adv_rmap_p");
  test_stream(0x1912, "adv_rmap_il");
  test_stream(0x1912, "adv_il_ipb");
  test_stream(0x1912, "adv_il_skip");
  test_stream(0x1912, "adv_fi_b");
  test_stream(0x1912, "adv_fi_slices");
  test_stream(0x1912, "adv_fr_i");
  test_stream(0x1912, "adv_fr_p");
  test_stream(0x1912, "adv_fr_b");
  test_stream(0x5912, "adv_fi_mv");
  test_vcs1();
  test_error_flag();
  test_hang();
  test_suspend_resume();
  test_stop_under_session();
  test_allocation_failures();
  test_damaged("sm_ipb", 1);
  test_damaged("adv_ipb", 2);
  test_damaged("skl_slices", 3);
  test_damaged("skl_slices_odd", 4);
  test_damaged("adv_fi_b", 5);
  test_damaged("adv_il_ipb", 6);
  test_damaged("adv_fi_slices", 7);
  test_damaged("adv_fr_b", 8);
  if (g_failed) {
    printf("IntelSklVc1Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklVc1Test: all passed\n");
  return 0;
}
