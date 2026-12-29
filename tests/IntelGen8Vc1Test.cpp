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

// The Gen8 VC-1 decode session (IntelGen8Vc1Decoder; docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3, 13.5) on the whole GT of
// FakeIntelGen8Gpu.hpp, with a media model standing in for the MFX engine. For every batch on a video engine the model reads the
// commands as 13.1 orders them and checks them against what a separate CPU decoder reports for the same picture of the same stream:
// the pipe mode (VC-1, the post-deblocking output exactly when the loop filter is on, long format), the Y-tiled NV12 surface, every
// address mapped in the GGTT, the reference surfaces holding the pictures the CPU decoder predicts from (compared byte for byte), the
// picture state's size, profile, loop filter, picture type, quantiser, B fraction, direct-MV validity and bit-plane flag, the bit
// planes themselves in the engine's layout (13.3 rule 2), the intensity compensation, the direct-MV buffers (a B picture reads what its
// backward P picture wrote), and every unit's BSD object (its first row, the next unit's row, where its data ends, and its first
// macroblock counted with the emulation-prevention bytes of the stored header, 13.3 rule 4, worked out here independently). It then
// "decodes" by writing the CPU decoder's picture into the output surface, tiled as the engine tiles it. The session must hand back
// exactly the CPU decoder's output, in order.
//
// Also: the picture-state helpers on made-up headers (every mapping and every refusal), skipped pictures (copied, the engine not
// used), interlaced, range-reduced and range-mapped streams left to the CPU, an engine error report, a hung picture, memory running
// out at every allocation of a session, suspend and resume, and a bad codec configuration.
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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vc1Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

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

uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

// ---------------------------------------------------------------- the streams

// A test stream: its configuration (Simple and Main profile: STRUCT_C and the size of the RCV header) and one packet per frame.
struct Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
  ConstByteView packet(size_t k) const { return ConstByteView(packets[k].data(), packets[k].size()); }
  ConstByteView config() const { return advanced ? ConstByteView() : ConstByteView(struct_c, 4); }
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

// An Advanced profile elementary stream cut before each sequence, entry-point or frame start code that follows a frame.
bool load_advanced(const std::vector<uint8_t>& d, Stream* s) {
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code != 0x0F && code != 0x0E && code != 0x0D && code != 0x0B && code != 0x0C) continue;
    if (code != 0x0B && code != 0x0C && (in_frame || !started)) {
      if (started) s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
    }
    started = true;
    in_frame = code == 0x0D || code == 0x0B || code == 0x0C;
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

struct Output {
  std::vector<std::vector<uint8_t>> frames;
  std::vector<int64_t> pts;
};

void take_frame(const VideoFrame& f, Output* out) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < 3; ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  out->frames.push_back(std::move(bytes));
  out->pts.push_back(f.pts_us);
}

bool same_output(const Output& a, const Output& b) { return a.frames == b.frames && a.pts == b.pts; }

// A picture as the CPU decoder decoded it, with the pictures it predicts from by their index in this list.
struct Expected {
  vc1::SequenceHeader seq;
  vc1::PictureHeader pic;
  int forward = -1, backward = -1;
  uint32_t mb_width = 0, mb_height = 0;
  std::vector<std::vector<uint8_t>> units;   // without their start codes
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
  size_t engine_pictures = 0;   // not skipped
};

bool make_reference(allocators::IAllocator& a, const char* name, Reference* ref) {
  if (!load(name, &ref->stream)) return false;
  Vc1Decoder cpu(a);
  if (!ref->stream.advanced && !cpu.configure(ref->stream.config(), ref->stream.width, ref->stream.height)) return false;
  cpu.set_frame_observer(&ref->observer);
  VideoFrame f;
  for (size_t k = 0; k < ref->stream.packets.size(); ++k) {
    if (!cpu.decode(ref->stream.packet(k), int64_t(k) * 40000)) return false;
    while (cpu.receive(&f)) take_frame(f, &ref->out);
  }
  cpu.flush();
  while (cpu.receive(&f)) take_frame(f, &ref->out);
  for (const Expected& e : ref->observer.pictures) ref->engine_pictures += !e.pic.skipped;
  return !ref->out.frames.empty();
}

void drain(IVideoDecoder& d, Output* out) {
  VideoFrame f;
  while (d.receive(&f)) take_frame(f, out);
}

void feed(IVideoDecoder& d, const Stream& s, size_t first, size_t last, Output* out) {
  for (size_t k = first; k < last; ++k) {
    VideoPacket p;
    p.data = s.packet(k);
    p.pts_us = int64_t(k) * 40000;
    SubmitResult r = d.submit(p);
    if (r == SubmitResult::Full) {
      drain(d, out);
      r = d.submit(p);
    }
    CHECK(r == SubmitResult::Accepted);
    drain(d, out);
  }
}

void decode_all(IVideoDecoder& d, const Stream& s, Output* out) {
  feed(d, s, 0, s.packets.size(), out);
  d.flush();
  drain(d, out);
}

// Where the first macroblock of a unit is in its stored bytes, given its position with the emulation-prevention bytes taken out
// (0x03 after two zero bytes, before a byte of 0 to 3 or the end): every such byte before the position, and one standing right at it,
// moves it a byte on.
uint64_t stored_bit_position(const std::vector<uint8_t>& unit, uint32_t bits) {
  const auto prevention = [&](size_t i, int zeros) { return zeros >= 2 && unit[i] == 3 && (i + 1 >= unit.size() || unit[i + 1] <= 3); };
  size_t i = 0;
  int zeros = 0;
  uint64_t taken = 0;   // de-escaped bits passed
  while (taken + 8 <= bits && i < unit.size()) {
    if (prevention(i, zeros)) {
      ++i;
      zeros = 0;
      continue;
    }
    zeros = unit[i] == 0 ? zeros + 1 : 0;
    ++i;
    taken += 8;
  }
  if (i < unit.size() && prevention(i, zeros)) ++i;   // (the byte holding the position, or starting at it, comes after one)
  return uint64_t{i} * 8 + bits % 8;
}

// ---------------------------------------------------------------- the media model

class MediaModel {
 public:
  MediaModel(FakeIntelGen8Gpu& gpu, const std::vector<Expected>& expected) : gpu_(gpu), expected_(expected) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  std::atomic<int> hang_at{-1};    // the picture of this index does not end
  std::atomic<int> error_at{-1};   // the picture of this index reports MFD_ERROR_STATUS 0x10
  std::atomic<uint32_t> pictures{0};
  void rewind() {
    std::lock_guard<std::mutex> g(state_m_);
    cursor_.clear();
  }
  // Pictures of the stream that did not reach the engine.
  void skip(size_t n) {
    std::lock_guard<std::mutex> g(state_m_);
    for (auto& [lrca, cursor] : cursor_) cursor += n;
  }
  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }

 private:
  struct Batch {
    uint32_t mode = 0;
    bool have_surface = false;
    uint32_t pitch = 0, cb_rows = 0, width = 0, height = 0;
    uint64_t output = 0, refs[16] = {}, bitstream = 0, bitstream_end = 0, bsd_row = 0, bitplane = 0, intra_row = 0, deblock_row = 0;
    uint32_t pic[6] = {}, pred[6] = {};
    bool have_pic = false, have_pred = false, have_dmv = false;
    uint64_t dmv_write = 0, dmv_read = 0;
    size_t index = 0;
    size_t units = 0;
  };

  void problem(const std::string& text) {
    std::lock_guard<std::mutex> g(m_);
    if (problems_.size() < 20) problems_.push_back(text);
  }
  uint32_t dword(uint64_t at, uint32_t i) {
    uint32_t v = 0;
    if (!gpu_.read32(at + 4 * i, &v)) problem("command not mapped");
    return v;
  }
  uint64_t address(uint64_t at, uint32_t i) { return dword(at, i) | (uint64_t{dword(at, i + 1)} << 32); }
  bool mapped(uint64_t a) const { return a != 0 && gpu_.gtt.host(a) != nullptr; }

  // The next picture the engine should see: skipped pictures never reach it.
  size_t next_index(uint64_t lrca) {
    size_t& c = cursor_[lrca];
    if (c >= expected_.size()) c = 0;   // a session that decodes the stream again
    while (c < expected_.size() && expected_[c].pic.skipped) ++c;
    return c;
  }

  bool command(uint32_t engine, uint64_t at, uint32_t n) {
    if (engine != 1 && engine != 2) {
      problem("MFX command on a non-video engine");
      return true;
    }
    const uint64_t lrca = gpu_.engine(static_cast<Gen8Engine>(engine))->lrcas.back();
    std::lock_guard<std::mutex> g(state_m_);
    Batch& b = batches_[lrca];
    const uint32_t dw0 = dword(at, 0);
    switch (dw0) {
      case 0x70000003u:   // MFX_PIPE_MODE_SELECT
        b = Batch{};
        b.mode = dword(at, 1);
        b.index = next_index(lrca);
        return int(b.index) != hang_at.load();
      case 0x70010004u: {   // MFX_SURFACE_STATE
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b.height = (dw2 >> 18) + 1;
        b.width = ((dw2 >> 4) & 0x3FFF) + 1;
        b.pitch = ((dw3 >> 3) & 0x1FFFF) + 1;
        b.cb_rows = dword(at, 4);
        b.have_surface = (dw3 >> 28) == 4 && (dw3 & (1u << 27)) && (dw3 & 3u) == 3u && b.pitch % 128 == 0 && b.cb_rows % 32 == 0;
        if (!b.have_surface) problem("surface " + FakeIntelGen8Gpu::hex(dw3));
        return true;
      }
      case 0x7002003bu:   // MFX_PIPE_BUF_ADDR_STATE
        b.output = address(at, 1);
        if (address(at, 4) != b.output) problem("the two outputs differ");
        b.intra_row = address(at, 13);
        b.deblock_row = address(at, 16);
        for (uint32_t r = 0; r < 16; ++r) b.refs[r] = address(at, 19 + 2 * r);
        return true;
      case 0x70030018u: b.bitstream = address(at, 1); b.bitstream_end = address(at, 4); return true;
      case 0x70040008u: b.bsd_row = address(at, 1); b.bitplane = address(at, 7); return true;
      case 0x72210004u:   // MFD_VC1_LONG_PIC_STATE
        for (uint32_t i = 0; i < 6; ++i) b.pic[i] = dword(at, i);
        b.have_pic = true;
        return true;
      case 0x72010004u:   // MFX_VC1_PRED_PIPE_STATE
        for (uint32_t i = 0; i < 6; ++i) b.pred[i] = dword(at, i);
        b.have_pred = true;
        return true;
      case 0x72020005u:   // MFX_VC1_DIRECTMODE_STATE
        b.dmv_write = address(at, 1);
        b.dmv_read = address(at, 4);
        b.have_dmv = true;
        return true;
      case 0x72280003u: return unit(engine, lrca, b, at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  // The units the session should send: those whose first row is past the previous unit's (a later one replaces an empty one).
  struct Unit {
    uint64_t base = 0, size = 0, bits = 0;
    uint32_t row = 0;
    const std::vector<uint8_t>* bytes = nullptr;
  };
  bool bytes_match(uint64_t a, const std::vector<uint8_t>& bytes) {
    for (size_t i = 0; i < bytes.size(); ++i) {
      const uint8_t* p = gpu_.gtt.host(a + i);
      if (!p || *p != bytes[i]) return false;
    }
    return true;
  }
  static std::vector<Unit> units_of(const Expected& e) {
    std::vector<Unit> out;
    uint64_t base = 0;
    for (size_t k = 0; k < e.units.size(); ++k) {
      Unit u{base, e.units[k].size(), stored_bit_position(e.units[k], e.info[k].mb_bit_offset), uint32_t(e.info[k].start_row), &e.units[k]};
      if (!out.empty() && u.row == out.back().row) out.back() = u;
      else out.push_back(u);
      base += e.units[k].size();
    }
    return out;
  }

  bool unit(uint32_t engine, uint64_t lrca, Batch& b, uint64_t at) {
    if (b.index >= expected_.size()) {
      problem("more pictures than the CPU decoder made");
      return true;
    }
    const Expected& e = expected_[b.index];
    const std::vector<Unit> units = units_of(e);
    const uint32_t size = dword(at, 1), offset = dword(at, 2), dw3 = dword(at, 3), dw4 = dword(at, 4);
    if (b.units >= units.size()) {
      problem("more units than the picture has");
      return true;
    }
    const Unit& u = units[b.units];
    const uint32_t next = b.units + 1 < units.size() ? units[b.units + 1].row : e.mb_height;
    if ((dw3 >> 16) != u.row || (dw3 & 0x1FF) != next) problem("unit rows " + FakeIntelGen8Gpu::hex(dw3));
    if (uint64_t{offset} + size != u.base + u.size) problem("unit end");
    if (uint64_t{offset} * 8 + (dw4 & 7) != u.base * 8 + u.bits || (dw4 >> 3) != 0) problem("first macroblock " + std::to_string(offset));
    if (b.bitstream + offset + size > b.bitstream_end) problem("unit beyond the bitstream bound");
    // The unit's bytes as stored (the session sends exactly what the stream holds behind the start code).
    if (!bytes_match(b.bitstream + u.base, *u.bytes)) problem("unit bytes");
    ++b.units;
    if (next != e.mb_height) return true;
    if (b.units != units.size()) problem("unit count");
    picture(engine, lrca, b, e);
    return true;
  }

  // Whether the surface at `a` holds picture `index` (its luma, compared byte for byte).
  bool holds(const Batch& b, uint64_t a, int index) {
    if (index < 0 || size_t(index) >= expected_.size() || !mapped(a)) return false;
    const Expected& r = expected_[size_t(index)];
    for (uint32_t row = 0; row < r.mb_height * 16; ++row)
      for (uint32_t x = 0; x < r.mb_width * 16; x += 16) {
        const uint8_t* p = gpu_.gtt.host(a + intel_mfx::y_tile_offset(b.pitch, x, row));
        if (!p || memcmp(p, r.plane[0].data() + uint64_t{row} * r.stride[0] + x, 16) != 0) return false;
      }
    return true;
  }

  void check_bitplane(const Batch& b, const Expected& e) {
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
    bool any = false;
    for (const auto* p : planes) any |= p && !p->empty();
    const bool flagged = (b.pic[5] >> 31) != 0;
    if (any != flagged) problem("bit plane flag");
    if (!any) return;
    if (!mapped(b.bitplane)) {
      problem("bit plane buffer not mapped");
      return;
    }
    const uint32_t pitch = (e.mb_width + 1) / 2;
    for (uint32_t y = 0; y < e.mb_height; ++y)
      for (uint32_t x = 0; x < e.mb_width; ++x) {
        const uint8_t* p = gpu_.gtt.host(b.bitplane + uint64_t{y} * pitch + x / 2);
        if (!p) {
          problem("bit plane not mapped");
          return;
        }
        const uint32_t nibble = (*p >> ((x & 1) ? 4 : 0)) & 0xF;
        uint32_t want = 0;
        for (uint32_t k = 0; k < 3; ++k)
          if (planes[k] && !planes[k]->empty()) want |= uint32_t{(*planes[k])[uint64_t{y} * e.mb_width + x] & 1u} << k;
        if (nibble != want) {
          problem("bit plane at " + std::to_string(x) + "," + std::to_string(y));
          return;
        }
      }
  }

  void picture(uint32_t engine, uint64_t lrca, Batch& b, const Expected& e) {
    ++pictures;
    (void)engine;
    cursor_[lrca] = b.index + 1;
    const vc1::PictureHeader& pic = e.pic;
    const bool advanced = e.seq.profile == vc1::kAdvanced;
    const uint32_t want_mode = 1u | (1u << 17) | (e.seq.loop_filter ? 1u << 9 : 1u << 8);
    if (b.mode != want_mode) problem("pipe mode " + FakeIntelGen8Gpu::hex(b.mode));
    if (!b.have_surface || !b.have_pic || !b.have_pred || !b.have_dmv || !mapped(b.output) || !mapped(b.bitstream) || !mapped(b.bsd_row) ||
        !mapped(b.intra_row) || !mapped(b.deblock_row))
      problem("picture state incomplete");
    if (b.width != e.mb_width * 16 || b.height != e.mb_height * 16) problem("surface size");
    // The picture state against the headers.
    if (b.pic[1] != (((e.mb_height - 1) << 16) | (e.mb_width - 1))) problem("picture size");
    if ((b.pic[2] >> 24) != (e.mb_width + 1) / 2 - 1 || (b.pic[2] & 1) != uint32_t{advanced} || ((b.pic[2] >> 5) & 1) != uint32_t{e.seq.loop_filter})
      problem("picture DW2 " + FakeIntelGen8Gpu::hex(b.pic[2]));
    if (((b.pic[3] >> 26) & 7) != uint32_t(pic.type) || ((b.pic[3] >> 8) & 31) != uint32_t(pic.pq) ||
        (b.pic[3] & 0xFF) != (pic.type == vc1::kPictureB ? uint32_t(pic.bfraction) : 0u))
      problem("picture DW3 " + FakeIntelGen8Gpu::hex(b.pic[3]));
    if ((b.pic[4] & 1) != uint32_t{pic.pquantizer} || ((b.pic[4] >> 1) & 1) != uint32_t{pic.halfpq} || ((b.pic[4] >> 8) & 3) != uint32_t(pic.mvrange))
      problem("picture DW4 " + FakeIntelGen8Gpu::hex(b.pic[4]));
    if (((b.pic[5] >> 28) & 1) != uint32_t{pic.skip_raw} || ((b.pic[5] >> 29) & 1) != uint32_t{pic.mv_type_raw} || (b.pic[5] & 7) != uint32_t(pic.cbptab))
      problem("picture DW5 " + FakeIntelGen8Gpu::hex(b.pic[5]));
    check_bitplane(b, e);
    // The intensity compensation of the forward reference.
    const bool ic = e.ic && (pic.type == vc1::kPictureP || pic.type == vc1::kPictureB);
    if (b.pred[1] != (ic ? 1u << 10 : 0u) || b.pred[2] != (ic ? (uint32_t(e.ic_shift) << 16) | uint32_t(e.ic_scale) : 0u))
      problem("prediction pipe " + FakeIntelGen8Gpu::hex(b.pred[1]));
    // Direct mode: a P picture writes, a B picture reads what its backward P picture wrote.
    if ((pic.type == vc1::kPictureP) != (b.dmv_write != 0) || (b.dmv_write != 0 && !mapped(b.dmv_write))) problem("direct-MV write buffer");
    bool dmv_valid = false;
    if (pic.type == vc1::kPictureB && e.backward >= 0) {
      const Expected& back = expected_[size_t(e.backward)];
      dmv_valid = back.pic.type == vc1::kPictureP && !back.pic.skipped;
      const auto w = dmv_written_.find(e.backward);
      if (dmv_valid && (w == dmv_written_.end() || w->second != b.dmv_read)) problem("direct-MV read buffer");
    }
    if (!dmv_valid && b.dmv_read != 0) problem("direct-MV read buffer given");
    if (((b.pic[2] >> 15) & 1) != uint32_t{dmv_valid}) problem("direct-MV valid flag");
    if (pic.type == vc1::kPictureP) dmv_written_[int(b.index)] = b.dmv_write;
    // The references hold the pictures the CPU decoder predicts from.
    if (pic.type == vc1::kPictureP && !holds(b, b.refs[0], e.forward)) problem("P reference");
    if (pic.type == vc1::kPictureB && (!holds(b, b.refs[0], e.forward) || !holds(b, b.refs[1], e.backward))) problem("B references");
    for (uint32_t r = 0; r < 16; ++r)
      if (!mapped(b.refs[r])) problem("reference slot not mapped");
    write_picture(b, e);
    gpu_.regs.poke(0x12000 + 0x800, int(b.index) == error_at.load() ? 0x10u : 0u);
    gpu_.regs.poke(0x1c000 + 0x800, 0u);
  }

  void write_picture(const Batch& b, const Expected& e) {
    const uint32_t width = e.mb_width * 16, height = e.mb_height * 16;
    for (uint32_t row = 0; row < height; ++row)
      for (uint32_t x = 0; x < width; x += 16) {
        uint8_t* p = gpu_.gtt.host(b.output + intel_mfx::y_tile_offset(b.pitch, x, row));
        if (!p) {
          problem("surface not mapped");
          return;
        }
        memcpy(p, e.plane[0].data() + uint64_t{row} * e.stride[0] + x, 16);
      }
    for (uint32_t row = 0; row < height / 2; ++row)
      for (uint32_t x = 0; x < width / 2; x += 8) {
        uint8_t* p = gpu_.gtt.host(b.output + intel_mfx::y_tile_offset(b.pitch, 2 * x, b.cb_rows + row));
        if (!p) {
          problem("chroma not mapped");
          return;
        }
        for (uint32_t k = 0; k < 8; ++k) {
          p[2 * k] = e.plane[1][uint64_t{row} * e.stride[1] + x + k];
          p[2 * k + 1] = e.plane[2][uint64_t{row} * e.stride[2] + x + k];
        }
      }
  }

  FakeIntelGen8Gpu& gpu_;
  const std::vector<Expected>& expected_;
  std::mutex m_, state_m_;
  std::vector<std::string> problems_;
  std::map<uint64_t, Batch> batches_;   // per context
  std::map<uint64_t, size_t> cursor_;   // per context: the next expected picture
  std::map<int, uint64_t> dmv_written_; // P picture index -> its direct-MV buffer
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

DecoderConfig vc1_config(const Stream& s) {
  DecoderConfig c;
  c.codec = VideoCodec::Vc1;
  c.output = PixelFormat::I420;
  c.width = s.width;
  c.height = s.height;
  c.codec_config = s.config();
  return c;
}

IntelGen8Vc1Decoder* as_vc1(UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen8Vc1Decoder*>(d.get()); }

// ---------------------------------------------------------------- the helpers

void test_picture_state() {
  vc1::SequenceHeader seq;
  seq.profile = vc1::kMain;
  seq.loop_filter = true;
  seq.fastuvmc = true;
  seq.resync_marker = true;
  seq.quantizer_mode = vc1::kQuantFrameImplicit;
  seq.vstransform = true;
  seq.overlap = true;
  seq.dquant = 1;
  vc1::PictureHeader pic;
  pic.type = vc1::kPictureP;
  pic.pq = 12;
  pic.halfpq = true;
  pic.pquantizer = true;
  pic.rnd = 1;
  pic.mvrange = 2;
  pic.mv_mode = vc1::kMvIntensityComp;
  pic.mv_mode2 = vc1::kMv1MvHpelBilin;
  pic.dquantfrm = true;
  pic.dqprofile = vc1::kDqDoubleEdges;
  pic.dqsbedge = 1;
  pic.altpq = 7;
  pic.skip_raw = true;
  pic.mv_table_index = 3;
  pic.cbptab = 2;
  pic.dc_table_index = 1;
  pic.c_ac_table_index = 2;
  pic.y_ac_table_index = 1;
  pic.ttmbf = false;
  pic.ttfrm = vc1::kTt4x8;
  Gen8Vc1Picture p;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p));
  CHECK(p.implicit_quantizer && p.interpolation_rounder && p.syncmarker && p.loop_filter && !p.advanced_profile);
  CHECK(p.picture_type == 1 && p.pquant == 12 && p.half_qp && p.pquant_uniform && p.fast_uvmc && p.extended_mv_range == 2);
  CHECK(p.unified_mv_mode == 3 && p.mv_mode == 9);   // the second mode under intensity compensation: bilinear, fast chroma
  CHECK(p.overlap_smoothing && p.condover == 0);      // Main profile, PQUANT 12, not B
  CHECK(p.altpquant == 7 && p.altpquant_config == 1 && p.altpquant_edge_mask == 0x6);
  CHECK(p.raw_coded == (1u << 4) && p.mv_table == 3 && p.cbp_table == 2 && p.transform_dc_table);
  CHECK(p.transform_ac_uv == 2 && p.transform_ac_y == 2);   // inter: the chroma table for both
  CHECK(!p.transform_type_mb && p.transform_type == 2 && p.bscale_factor == 0);
  // Without variable-sized transforms: 8x8, said at picture level.
  seq.vstransform = false;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.transform_type_mb && p.transform_type == 0);
  // Every DQPROFILE.
  pic.dqprofile = vc1::kDqDoubleEdges;
  pic.dqsbedge = 3;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant_edge_mask == 0x9);
  pic.dqprofile = vc1::kDqSingleEdge;
  pic.dqsbedge = 2;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant_edge_mask == 0x4 && p.altpquant_config == 1);
  pic.dqprofile = vc1::kDqFourEdges;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant_edge_mask == 0xF);
  pic.dqprofile = vc1::kDqAllMbs;
  pic.dqbilevel = true;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant_config == 3 && p.altpquant_edge_mask == 0);
  pic.dqbilevel = false;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant_config == 2);
  pic.dquantfrm = false;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant == 0 && p.altpquant_config == 0);
  seq.dquant = 2;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.altpquant == 7 && p.altpquant_config == 1 && p.altpquant_edge_mask == 0xF);
  // The motion-vector modes.
  pic.mv_mode = vc1::kMv1Mv;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.unified_mv_mode == 1 && p.mv_mode == 1);
  pic.mv_mode = vc1::kMv1MvHpel;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.unified_mv_mode == 2);
  pic.mv_mode = vc1::kMvMixed;
  seq.fastuvmc = false;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.unified_mv_mode == 0 && p.mv_mode == 0);
  // B: the fraction's scale factor; no overlap in Simple and Main profile.
  pic.type = vc1::kPictureB;
  pic.bfraction = 170;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.bscale_factor == 170 && p.picture_type == 2 && !p.overlap_smoothing);
  pic.bfraction = 300;
  CHECK(!gen8_vc1_picture_from_headers(seq, pic, &p));
  pic.bfraction = 128;
  // Intra pictures of the Advanced profile: the luma table, CONDOVER, overlap from the condition.
  seq.profile = vc1::kAdvanced;
  pic.type = vc1::kPictureI;
  pic.pq = 5;
  pic.condover = vc1::kCondOverSelect;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.advanced_profile && p.overlap_smoothing && p.condover == 3);
  CHECK(p.transform_ac_y == 1 && p.unified_mv_mode == 0 && p.mv_mode == 0 && p.transform_type == 0 && !p.transform_type_mb);
  pic.condover = vc1::kCondOverAll;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.condover == 2 && p.overlap_smoothing);
  pic.condover = vc1::kCondOverNone;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.condover == 0 && !p.overlap_smoothing);
  pic.type = vc1::kPictureP;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && !p.overlap_smoothing);   // P under PQUANT 9
  pic.pq = 9;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && p.overlap_smoothing);
  seq.overlap = false;
  CHECK(gen8_vc1_picture_from_headers(seq, pic, &p) && !p.overlap_smoothing);
  // Refusals: interlaced pictures, fields out of range, no output.
  vc1::PictureHeader bad = pic;
  bad.fcm = vc1::kFcmFieldInterlace;
  CHECK(!gen8_vc1_picture_from_headers(seq, bad, &p));
  bad = pic;
  bad.pq = 32;
  CHECK(!gen8_vc1_picture_from_headers(seq, bad, &p));
  bad = pic;
  bad.mvrange = 4;
  CHECK(!gen8_vc1_picture_from_headers(seq, bad, &p));
  bad = pic;
  bad.type = 5;
  CHECK(!gen8_vc1_picture_from_headers(seq, bad, &p));
  bad = pic;
  bad.c_ac_table_index = 4;
  CHECK(!gen8_vc1_picture_from_headers(seq, bad, &p));
  CHECK(!gen8_vc1_picture_from_headers(seq, pic, nullptr));
  // What the helper gives is what the command builder takes.
  p.width_mbs = 45;
  p.height_mbs = 36;
  IntelMemCommandWriter w;
  uint32_t dwords[6] = {};
  w = IntelMemCommandWriter(ArrayView<uint32_t>(dwords, 6));
  CHECK(gen8_mfd_vc1_long_pic_state(w, p) == MemStatus::Ok && dwords[1] == ((35u << 16) | 44u) && (dwords[2] >> 24) == 22);
}

void test_prediction_and_planes() {
  vc1::PictureHeader pic;
  pic.type = vc1::kPictureP;
  vc1::OffloadPicture o;
  o.pic = &pic;
  o.ic_forward = true;
  o.ic_scale = 40;
  o.ic_shift = 63;
  Gen8Vc1PredPipe pred;
  CHECK(gen8_vc1_pred_from_offload(o, &pred) && pred.single_forward == 1 && pred.single_fwd.scale1 == 40 && pred.single_fwd.shift1 == 63);
  CHECK(pred.double_forward == 0 && pred.single_backward == 0 && pred.single_fwd.scale2 == 0);
  pic.type = vc1::kPictureI;   // intra: nothing to compensate
  CHECK(gen8_vc1_pred_from_offload(o, &pred) && pred.single_forward == 0 && pred.single_fwd.scale1 == 0);
  pic.type = vc1::kPictureB;
  o.ic_scale = 64;
  CHECK(!gen8_vc1_pred_from_offload(o, &pred));
  o.ic_forward = false;
  CHECK(gen8_vc1_pred_from_offload(o, &pred) && pred.single_forward == 0);
  CHECK(!gen8_vc1_pred_from_offload(o, nullptr));

  // The VA-API nibbles: P skip in bit 1, motion-vector type in bit 2; B direct in bit 0, skip in bit 1; I AC prediction in bit 1,
  // overlap flags in bit 2. The even macroblock in the high nibble.
  drivertest::DmaArena arena(1u << 20);
  ByteBuffer buffer(arena);
  const uint8_t skip[6] = {1, 0, 1, 1, 0, 0}, mvtype[6] = {0, 1, 1, 0, 0, 1};
  pic.type = vc1::kPictureP;
  o.skip_plane = ArrayView<const uint8_t>(skip, 6);
  o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 6);
  bool present = false;
  CHECK(gen8_vc1_va_bitplane(o, 3, 2, buffer, &present) && present && buffer.size() == 3);
  CHECK(buffer.view()[0] == 0x24 && buffer.view()[1] == 0x62 && buffer.view()[2] == 0x04);
  // Packed into the engine's rows of ceil(3 / 2) bytes, the even macroblock low.
  uint8_t engine[4] = {};
  CHECK(gen8_vc1_pack_bitplane(buffer.view(), 3, 2, false, ByteView(engine, 4)));
  CHECK(engine[0] == 0x42 && engine[1] == 0x06 && engine[2] == 0x02 && engine[3] == 0x04);
  pic.type = vc1::kPictureB;
  o.mv_type_plane = ArrayView<const uint8_t>();
  o.direct_plane = ArrayView<const uint8_t>(mvtype, 6);
  CHECK(gen8_vc1_va_bitplane(o, 3, 2, buffer, &present) && present && buffer.view()[0] == 0x21 && buffer.view()[1] == 0x32 && buffer.view()[2] == 0x01);
  pic.type = vc1::kPictureI;
  o.skip_plane = o.direct_plane = ArrayView<const uint8_t>();
  o.acpred_plane = ArrayView<const uint8_t>(skip, 6);
  o.overflags_plane = ArrayView<const uint8_t>(mvtype, 6);
  CHECK(gen8_vc1_va_bitplane(o, 3, 2, buffer, &present) && present && buffer.view()[0] == 0x24 && buffer.view()[1] == 0x62);
  // No plane coded as a plane: nothing to send. A plane shorter than the picture: refused.
  o.acpred_plane = o.overflags_plane = ArrayView<const uint8_t>();
  CHECK(gen8_vc1_va_bitplane(o, 3, 2, buffer, &present) && !present && buffer.size() == 0);
  o.acpred_plane = ArrayView<const uint8_t>(skip, 5);
  CHECK(!gen8_vc1_va_bitplane(o, 3, 2, buffer, &present));
  o.pic = nullptr;
  CHECK(!gen8_vc1_va_bitplane(o, 3, 2, buffer, &present));
}

void test_stored_offsets() {
  // The test's own emulation-prevention walk agrees with the unit's on a header with prevention bytes before and at the macroblocks.
  const uint8_t data[] = {0x12, 0x00, 0x00, 0x03, 0x01, 0x55, 0x00, 0x00, 0x03, 0x00, 0x80, 0xFF};
  const std::vector<uint8_t> unit(data, data + sizeof data);
  for (uint32_t bits = 0; bits < 64; ++bits) {
    uint32_t out = 0;
    CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(data, sizeof data), bits, true, &out));
    CHECK(out == stored_bit_position(unit, bits));
  }
}

// ---------------------------------------------------------------- the device

// A whole stream through the session matches the CPU decoder picture for picture; the memory is given back at the end.
// Returns the skipped pictures and the B pictures of the stream, so the caller can check that a stream covers what it is there for.
struct Covered {
  size_t skipped = 0, b = 0, bitplanes = 0, ic = 0;
};
Covered test_stream(uint16_t id, const char* name) {
  Covered c;
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return c;
  Reference ref;
  CHECK(make_reference(b.arena, name, &ref));
  if (ref.out.frames.empty()) return c;
  for (const Expected& e : ref.observer.pictures) {
    c.skipped += e.pic.skipped;
    c.b += e.pic.type == vc1::kPictureB;
    c.bitplanes += !e.skip.empty() || !e.mv_type.empty() || !e.direct.empty() || !e.acpred.empty() || !e.overflags.empty();
    c.ic += e.ic;
  }
  MediaModel model(b.gpu, ref.observer.pictures);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize() && device.can_decode(VideoCodec::Vc1));
    UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
    CHECK(d && d->codec() == VideoCodec::Vc1);
    if (!d) return c;
    Output out;
    decode_all(*d, ref.stream, &out);
    IntelGen8Vc1Decoder* s = as_vc1(d);
    CHECK(same_output(out, ref.out));
    if (s->pictures_decoded() != ref.engine_pictures || s->pictures_failed() != 0)
      printf("  %s: %llu decoded, %llu copied, %llu failed of %zu pictures (%zu for the engine)\n", name, (unsigned long long)s->pictures_decoded(),
             (unsigned long long)s->pictures_copied(), (unsigned long long)s->pictures_failed(), ref.observer.pictures.size(), ref.engine_pictures);
    CHECK(s->pictures_decoded() == ref.engine_pictures && s->pictures_copied() == ref.observer.pictures.size() - ref.engine_pictures);
    CHECK(s->pictures_failed() == 0 && s->error_reports() == 0 && model.pictures.load() == ref.engine_pictures);
    const VideoCodecStatistics st = d->statistics();
    CHECK(st.frames == ref.out.frames.size() && st.packets == ref.stream.packets.size() && st.errors == 0);
    CHECK(d->output_format().width != 0 && d->output_format().pixel_format == PixelFormat::I420);
    for (const std::string& p : model.problems()) printf("  model (%s): %s\n", name, p.c_str());
    CHECK(model.problems().empty());
    // A reset (a seek) and the stream again: the same pictures.
    d->reset();
    Output again;
    decode_all(*d, ref.stream, &again);
    CHECK(same_output(again, ref.out));
    for (const std::string& p : model.problems()) printf("  model again (%s): %s\n", name, p.c_str());
    CHECK(model.problems().empty());
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
  return c;
}

// Streams the engine is not given: decoded on the CPU, the same pictures, nothing on the engine.
void test_on_cpu(const char* name) {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, name, &ref));
  if (ref.out.frames.empty()) return;
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref.stream, &out);
  CHECK(same_output(out, ref.out));
  if (as_vc1(d)->pictures_decoded() != 0) printf("  %s: %llu pictures on the engine\n", name, (unsigned long long)as_vc1(d)->pictures_decoded());
  CHECK(as_vc1(d)->pictures_decoded() == 0 && as_vc1(d)->pictures_copied() == 0 && model.pictures.load() == 0);
  CHECK(b.gpu.engine(Gen8Engine::Vcs0)->media_commands == 0);
}

// The device's refusals for VC-1: a configuration the CPU decoder refuses, an output format that does not exist, too large a picture.
void test_refusals() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  Stream s;
  CHECK(load("sm_ipb", &s));
  DecoderConfig c = vc1_config(s);
  const uint8_t junk[2] = {0xFF, 0xFF};
  c.codec_config = ConstByteView(junk, 2);
  CHECK(!device.create_decoder(c));
  c = vc1_config(s);
  c.output = static_cast<PixelFormat>(17);
  CHECK(!device.create_decoder(c));
  c = vc1_config(s);
  c.width = 4112;
  CHECK(!device.create_decoder(c));
  CHECK(device.live_sessions() == 0);
  c = vc1_config(s);
  UniquePointer<IVideoDecoder> d = device.create_decoder(c);
  CHECK(d && device.live_sessions() == 1 && as_vc1(d)->engine() == Gen8Engine::Vcs0);
}

// MFD_ERROR_STATUS not 0 after a picture: counted as an error, the (concealed) picture kept.
void test_error_report() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "sm_ipb", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  model.error_at = 2;
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref.stream, &out);
  CHECK(same_output(out, ref.out));
  CHECK(as_vc1(d)->error_reports() == 1 && as_vc1(d)->last_error_status() == 0x10 && d->statistics().errors == 1);
  CHECK(as_vc1(d)->pictures_failed() == 0);
}

// A picture that never ends: the wait gives up, the picture stays grey and the pictures that predict from it are refused; destroying
// the session resets the engine; a new session decodes the stream.
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "sm_ipp", &ref));
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  {
    MediaModel model(b.gpu, ref.observer.pictures);
    model.hang_at = 1;
    UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
    CHECK(d);
    if (!d) return;
    Output out;
    feed(*d, ref.stream, 0, 3, &out);
    CHECK(as_vc1(d)->pictures_failed() >= 1 && d->statistics().errors >= 1);
    CHECK(as_vc1(d)->pictures_decoded() == 1);
  }
  CHECK(b.gpu.engine_resets >= 1);
  MediaModel model(b.gpu, ref.observer.pictures);
  UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
  CHECK(d);
  if (!d) return;
  Output out;
  decode_all(*d, ref.stream, &out);
  CHECK(same_output(out, ref.out) && as_vc1(d)->pictures_failed() == 0);
  CHECK(model.problems().empty());
}

// Memory running out at the n-th allocation of a session: the session either cannot be made or its pictures fail without leaking
// anything; with memory back the next session decodes the stream.
void test_out_of_memory() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "sm_ipb", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 600 && !completed; ++n) {
    model.rewind();
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
      if (d) {
        Output out;
        for (size_t k = 0; k < ref.stream.packets.size(); ++k) {
          VideoPacket p;
          p.data = ref.stream.packet(k);
          p.pts_us = int64_t(k) * 40000;
          if (d->submit(p) == SubmitResult::Full) {
            drain(*d, &out);
            (void)d->submit(p);
          }
          drain(*d, &out);
        }
        d->flush();
        drain(*d, &out);
        completed = as_vc1(d)->pictures_failed() == 0 && same_output(out, ref.out);
        if (completed) printf("  memory: the stream decodes from allocation %u on\n", n);
      }
    }
    b.arena.clear_failures();
    const bool back = b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before;
    CHECK(back);
    if (!back) printf("  allocation %u: memory left behind\n", n);
  }
  CHECK(completed);
  CHECK(b.gpu.violations_copy().empty());
}

// Suspended: pictures are refused (left grey, counted, the engine not used); after resume the stream decodes again.
void test_suspend() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  Reference ref;
  CHECK(make_reference(b.arena, "sm_intra", &ref));
  MediaModel model(b.gpu, ref.observer.pictures);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(vc1_config(ref.stream));
  CHECK(d);
  if (!d) return;
  Output out;
  feed(*d, ref.stream, 0, 2, &out);
  CHECK(as_vc1(d)->pictures_failed() == 0 && as_vc1(d)->pictures_decoded() == 2);
  device.suspend();
  CHECK(!device.open() && b.gt->suspend() == MemStatus::Ok);
  const uint32_t engine_pictures = model.pictures.load();
  feed(*d, ref.stream, 2, 3, &out);
  CHECK(as_vc1(d)->pictures_decoded() == 2 && as_vc1(d)->pictures_failed() == 1 && model.pictures.load() == engine_pictures);
  model.skip(1);
  CHECK(b.gt->resume() == MemStatus::Ok);
  device.resume();
  CHECK(device.open());
  feed(*d, ref.stream, 3, ref.stream.packets.size(), &out);
  d->flush();
  drain(*d, &out);
  CHECK(as_vc1(d)->pictures_decoded() == ref.engine_pictures - 1 && as_vc1(d)->pictures_failed() == 1);
  CHECK(out.frames.size() == ref.out.frames.size());
  for (size_t k = 0; k < out.frames.size() && k < ref.out.frames.size(); ++k)
    if (k != 2) CHECK(out.frames[k] == ref.out.frames[k]);
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_picture_state();
  test_prediction_and_planes();
  test_stored_offsets();
  test_stream(0x1616, "sp_ipp");
  const Covered sm_ipb = test_stream(0x1616, "sm_ipb");
  CHECK(sm_ipb.b > 0);
  test_stream(0x1616, "sm_ipp_q");
  test_stream(0x22b0, "sm_intra_lf");
  test_stream(0x22b0, "sm_ipb_f");
  const Covered adv_ipb = test_stream(0x1616, "adv_ipb");
  CHECK(adv_ipb.b > 0);
  test_stream(0x1616, "adv_ipp");
  const Covered adv_skip = test_stream(0x1616, "adv_skip");
  CHECK(adv_skip.skipped > 0);
  printf("  covered: %zu skipped, %zu B, %zu with bit planes, %zu with intensity compensation\n", adv_skip.skipped, sm_ipb.b + adv_ipb.b,
         sm_ipb.bitplanes + adv_ipb.bitplanes, sm_ipb.ic + adv_ipb.ic);
  test_stream(0x22b0, "adv_intra");
  test_stream(0x22b0, "adv_intra_odd");
  test_stream(0x22b0, "adv_ipp_odd");
  test_stream(0x22b0, "adv_intra_lf");
  test_stream(0x1616, "adv_rmap_p");   // range mapping: the CPU decoder maps the engine's reconstruction for output
  test_on_cpu("adv_il_ipb");      // interlaced frames
  test_on_cpu("adv_fi_b");        // interlaced fields
  test_on_cpu("adv_fr_slices");   // an interlaced sequence (progressive frames with slices among interlaced ones)
  test_on_cpu("adv_mix_a");       // an interlaced sequence of mixed frame coding modes
  test_on_cpu("main_rr_ipb");     // range reduction
  test_refusals();
  test_error_report();
  test_hang();
  test_out_of_memory();
  test_suspend();
  if (g_failed) {
    printf("IntelGen8Vc1Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8Vc1Test: all passed\n");
  return 0;
}
