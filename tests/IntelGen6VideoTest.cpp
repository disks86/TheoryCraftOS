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

// The video sessions of the Sandy Bridge unit (IntelGen6VideoDecode, IntelGen6VideoCodec; Gen6SandyBridge.Video.md sections 1 to 3)
// against a model of the MFX engine (FakeIntelGen6Mfx.hpp). The model walks every batch the way the engine reads it: each address
// must lie in a live buffer, the slice data it is pointed at must be the stream's own NAL units, and it paints the order count of the
// picture (H.264) or the batch's number (MPEG-2) into the destination surface, Y-tiled with the swizzle. The H.264 streams are compared
// slice by slice with the CPU decoder (the same slice types, positions, order counts and reference lists), and the pictures handed
// out must be the ones painted, in the CPU decoder's output order. MPEG-2 references must be the surfaces of the right anchors.
// Failures: allocations that run out, a hung or refused batch, the engine going away, a new generation, damaged input.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <climits>
#include <algorithm>
#include <map>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen6Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vc1Decode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

using namespace hardware;
using namespace hardware::intel_gen6;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Swizzle;
using drivertest::DmaArena;
using drivertest::FakeIntelGen6Mfx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024;

std::vector<uint8_t> read_file(const char* name) {
  char path[192];
  snprintf(path, sizeof path, "tests/data/%s", name);
  std::vector<uint8_t> out;
  FILE* f = fopen(path, "rb");
  if (!f) return out;
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize(static_cast<size_t>(size));
  if (size > 0 && fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
  fclose(f);
  return out;
}
ConstByteView view_of(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// ---------------------------------------------------------------- Y tiling

// The offset as the tiling section writes it out (independently of the unit's code): 4 KiB tiles of 128 bytes x 32 rows in row-major
// order, inside a tile columns of 16 bytes x 32 rows; with the bit-9 swizzle bit 6 takes bit 9 into it.
uint64_t reference_y_offset(uint32_t pitch, Swizzle swizzle, uint32_t x, uint32_t y) {
  const uint64_t tile = uint64_t{y / 32} * (pitch / 128) + x / 128;
  uint64_t at = tile * 4096 + ((x % 128) / 16) * 512 + (y % 32) * 16 + x % 16;
  if (swizzle == Swizzle::Bit9) at ^= (at >> 3) & 64;
  return at;
}

void test_y_tiling() {
  for (Swizzle sw : {Swizzle::None, Swizzle::Bit9}) {
    for (uint32_t pitch : {128u, 384u, 2048u}) {
      bool same = true;
      for (uint32_t y = 0; y < 70; y += 3)
        for (uint32_t x = 0; x < pitch; x += 5) same &= y_tiled_offset(pitch, sw, x, y) == reference_y_offset(pitch, sw, x, y);
      CHECK(same);
    }
  }
  // A row written at an odd place reads back the same, and lands where the reference says.
  std::vector<uint8_t> surface(384 * 64, 0);
  const ByteView s(surface.data(), surface.size());
  uint8_t row[200];
  for (int i = 0; i < 200; ++i) row[i] = static_cast<uint8_t>(i * 7 + 1);
  CHECK(write_y_tiled(s, 384, Swizzle::Bit9, 13, 37, ConstByteView(row, 200)));
  uint8_t back[200] = {};
  CHECK(read_y_tiled(ConstByteView(s), 384, Swizzle::Bit9, 13, 37, ByteView(back, 200)));
  CHECK(memcmp(row, back, 200) == 0);
  bool placed = true;
  for (uint32_t i = 0; i < 200; ++i) placed &= surface[reference_y_offset(384, Swizzle::Bit9, 13 + i, 37)] == row[i];
  CHECK(placed);
  // Outside the pitch, outside the surface, a pitch that is no multiple of 128: refused, nothing written.
  std::vector<uint8_t> before = surface;
  CHECK(!write_y_tiled(s, 384, Swizzle::Bit9, 300, 1, ConstByteView(row, 100)));
  CHECK(!write_y_tiled(s, 384, Swizzle::Bit9, 0, 64, ConstByteView(row, 1)));
  CHECK(!write_y_tiled(s, 200, Swizzle::None, 0, 0, ConstByteView(row, 1)));
  CHECK(!read_y_tiled(ConstByteView(s), 384, Swizzle::None, 380, 0, ByteView(back, 8)));
  CHECK(!read_y_tiled(ConstByteView(s.first(384 * 32)), 384, Swizzle::None, 0, 32, ByteView(back, 8)));
  CHECK(surface == before);
}

// ---------------------------------------------------------------- the engine model

uint8_t signature(int poc) { return static_cast<uint8_t>(poc * 3 + 60); }

struct SliceRecord {
  int type = 0, first_mb = 0, current_poc = 0;
  int count[2] = {0, 0};
  int poc[2][32] = {};
  bool long_term[2][32] = {};
};

struct Painting {
  int unit = 0;              // the access unit / packet being submitted
  uint64_t surface = 0;
  uint32_t structure = 0;    // AVC: 0 frame, 1 top, 3 bottom; MPEG-2: 3 frame, 1 top, 2 bottom
  int poc = 0;
  uint8_t value = 0;
  uint8_t top = 0, bottom = 0;   // AVC: what rows 0 and 1 got (a frame paints both)
  uint32_t coding_type = 0;  // MPEG-2; VC-1: the engine's picture type
  uint64_t refs[16] = {};
  // VC-1
  bool bitplane_present = false, dmv_valid = false;
  uint64_t dmv_write = 0, dmv_read = 0;
  std::vector<uint8_t> bitplane;     // the bit-plane buffer's bytes when present
  uint32_t vc1_slices = 0, width_mbs = 0;
};

// Walks a video batch: MI_NOOP, MI_FLUSH_DW, MI_BATCH_BUFFER_END and MFX commands (bits 31:29 = 3, length in bits 11:0).
struct Walk {
  const std::vector<uint32_t>& words;
  size_t at = 0;
  bool ok = true;
  // The next command (offset and length), false at the end or on a word the engine would not take.
  bool next(size_t* offset, uint32_t* opcode, uint32_t* length) {
    while (at < words.size()) {
      const uint32_t h = words[at];
      if (h == 0) { ++at; continue; }
      if (h == 0x05000000u) return false;
      if ((h >> 23) == 0x26) { at += (h & 0x3F) + 2; continue; }
      if ((h >> 29) != 3) { ok = false; return false; }
      *offset = at;
      *opcode = h >> 16;
      *length = (h & 0xFFF) + 2;
      if (at + *length > words.size()) { ok = false; return false; }
      at += *length;
      return true;
    }
    ok = false;   // no MI_BATCH_BUFFER_END
    return false;
  }
};

struct MfxModel {
  explicit MfxModel(FakeIntelGen6Mfx& e) : engine(e) {
    engine.on_batch = [this](const std::vector<uint32_t>& w) { run(w); };
  }
  ~MfxModel() { engine.on_batch = nullptr; }

  void paint(uint64_t surface, uint32_t row, uint8_t value) {
    ByteView whole = engine.rest(surface);
    uint8_t line[16];
    memset(line, value, sizeof line);
    if (whole.size() < 4096 || !write_y_tiled(whole, 128, engine.swizzle, 0, row, ConstByteView(line, 16))) {
      engine.problem("cannot paint the destination");
    }
  }

  void run(const std::vector<uint32_t>& w) {
    Walk walk{w};
    size_t o = 0;
    uint32_t op = 0, len = 0;
    uint64_t output = 0, refs[16] = {}, base = 0;
    uint32_t structure = 0, coding = 0;
    bool avc = false, mpeg2 = false, vc1 = false;
    bool bitplane_present = false, dmv_valid = false;
    uint64_t bitplane = 0, dmv_write = 0, dmv_read = 0;
    uint32_t width_mbs = 0, height_mbs = 0, vc1_count = 0;
    int32_t poc_top[16] = {}, poc_bottom[16] = {}, cur_top = 0, cur_bottom = 0;
    SliceRecord slice;
    uint8_t lists[2][32];
    memset(lists, 0xFF, sizeof lists);
    while (walk.next(&o, &op, &len)) {
      switch (op) {
        case 0x7002:   // MFX_PIPE_BUF_ADDR_STATE
          output = w[o + 1] != 0 ? w[o + 1] : w[o + 2];
          if ((w[o + 1] != 0) == (w[o + 2] != 0)) engine.problem("exactly one destination");
          for (uint32_t i = 0; i < 16; ++i) refs[i] = w[o + 7 + i];
          for (uint32_t i = 0; i < 16; ++i)
            if (refs[i] != 0) (void)engine.bytes(refs[i], 4096, "reference surface");
          (void)engine.bytes(output, 4096, "destination surface");
          for (uint32_t d : {5u, 6u}) if (w[o + d] != 0) (void)engine.bytes(w[o + d], 64, "row store");
          break;
        case 0x7004:   // MFX_BSP_BUF_BASE_ADDR_STATE
          for (uint32_t d : {1u, 2u, 3u}) if (w[o + d] != 0) (void)engine.bytes(w[o + d], 64, "row store / bit plane");
          bitplane = w[o + 3];
          break;
        case 0x7003:   // MFX_IND_OBJ_BASE_ADDR_STATE
          base = w[o + 1] & ~0xFFFu;
          break;
        case 0x7100:   // MFX_AVC_IMG_STATE
          avc = true;
          structure = cmd::mfx_avc_img_state::kImageStructure.take(w[o + 3]);
          break;
        case 0x7102:   // MFX_AVC_DIRECTMODE_STATE
          for (uint32_t i = 0; i < 16; ++i) {
            poc_top[i] = static_cast<int32_t>(w[o + 35 + 2 * i]);
            poc_bottom[i] = static_cast<int32_t>(w[o + 36 + 2 * i]);
            for (uint32_t d : {1u + 2 * i, 2u + 2 * i})
              if (w[o + d] != 0) (void)engine.bytes(w[o + d], 64, "direct-mode buffer");
          }
          for (uint32_t d : {33u, 34u}) (void)engine.bytes(w[o + d], 64, "current direct-mode buffer");
          cur_top = static_cast<int32_t>(w[o + 67]);
          cur_bottom = static_cast<int32_t>(w[o + 68]);
          break;
        case 0x7104: {   // MFX_AVC_REF_IDX_STATE
          const uint32_t list = w[o + 1] & 1u;
          for (uint32_t i = 0; i < 32; ++i) lists[list][i] = static_cast<uint8_t>(w[o + 2 + i / 4] >> (8 * (i % 4)));
          break;
        }
        case 0x7103:   // MFX_AVC_SLICE_STATE
          slice = SliceRecord{};
          slice.type = static_cast<int>(cmd::mfx_avc_slice_state::kSliceType.take(w[o + cmd::mfx_avc_slice_state::kSliceType.dword]));
          slice.first_mb = static_cast<int>(
              cmd::mfx_avc_slice_state::kSliceStartMbNumber.take(w[o + cmd::mfx_avc_slice_state::kSliceStartMbNumber.dword]));
          break;
        case 0x7128: {   // MFD_AVC_BSD_OBJECT
          const uint32_t length = cmd::mfd_avc_bsd_object::kIndirectBsdDataLength.take(w[o + 1]);
          if (length == 0) {   // a phantom slice
            memset(lists, 0xFF, sizeof lists);
            break;
          }
          const uint32_t start = w[o + 2];
          ByteView data = engine.bytes(base + start, length, "slice data");
          blobs.emplace_back(data.data(), data.data() + data.size());
          slice.current_poc = structure == 0 ? (cur_top < cur_bottom ? cur_top : cur_bottom) : structure == 1 ? cur_top : cur_bottom;
          for (uint32_t l = 0; l < 2; ++l) {
            int n = 0;
            const bool used = (slice.type == 0 && l == 0) || slice.type == 1;
            for (uint32_t i = 0; used && i < 32 && lists[l][i] != 0xFF; ++i, ++n) {
              const uint8_t b = lists[l][i];
              const uint32_t slot = (b >> 1) & 15u;
              const bool frame = (b & 0x20) != 0, bottom = (b & 1) != 0;
              slice.long_term[l][i] = (b & 0x40) != 0;
              slice.poc[l][i] = (b & 0x80) != 0 ? INT_MIN
                                : frame        ? (poc_top[slot] < poc_bottom[slot] ? poc_top[slot] : poc_bottom[slot])
                                : bottom       ? poc_bottom[slot]
                                               : poc_top[slot];
              if ((b & 0x80) == 0 && refs[slot] == 0) engine.problem("a list names a slot with no surface");
            }
            slice.count[l] = n;
          }
          slices.push_back(slice);
          memset(lists, 0xFF, sizeof lists);
          break;
        }
        case 0x7300:   // MFX_MPEG2_PIC_STATE
          mpeg2 = true;
          structure = cmd::mfx_mpeg2_pic_state::kPictureStructure.take(w[o + 1]);
          coding = cmd::mfx_mpeg2_pic_state::kPictureCodingType.take(w[o + 2]);
          break;
        case 0x7200:   // MFX_VC1_PIC_STATE
          vc1 = true;
          width_mbs = cmd::mfx_vc1_pic_state::kPictureWidthInMbs.take(w[o + cmd::mfx_vc1_pic_state::kPictureWidthInMbs.dword]);
          height_mbs = cmd::mfx_vc1_pic_state::kPictureHeightInMbs.take(w[o + cmd::mfx_vc1_pic_state::kPictureHeightInMbs.dword]);
          coding = cmd::mfx_vc1_pic_state::kPictureType.take(w[o + cmd::mfx_vc1_pic_state::kPictureType.dword]);
          bitplane_present = cmd::mfx_vc1_pic_state::kBitplaneBufferPresent.take(w[o + cmd::mfx_vc1_pic_state::kBitplaneBufferPresent.dword]) != 0;
          dmv_valid = cmd::mfx_vc1_pic_state::kDmvSurfaceValid.take(w[o + cmd::mfx_vc1_pic_state::kDmvSurfaceValid.dword]) != 0;
          break;
        case 0x7202:   // MFX_VC1_DIRECTMODE_STATE
          dmv_write = w[o + 1];
          dmv_read = w[o + 2];
          if (dmv_write != 0) (void)engine.bytes(dmv_write, 64 * 128, "direct-mode buffer written");
          if (dmv_read != 0) (void)engine.bytes(dmv_read, 64 * 128, "direct-mode buffer read");
          break;
        case 0x7228: {   // MFD_VC1_BSD_OBJECT
          const uint32_t length = cmd::mfd_vc1_bsd_object::kIndirectDataLength.take(w[o + cmd::mfd_vc1_bsd_object::kIndirectDataLength.dword]);
          const uint32_t start = cmd::mfd_vc1_bsd_object::kIndirectDataStartAddress.take(w[o + cmd::mfd_vc1_bsd_object::kIndirectDataStartAddress.dword]);
          ByteView data = engine.bytes(base + start, length, "VC-1 slice data");
          Vc1Read r;
          r.picture = paintings.size();
          r.bit = cmd::mfd_vc1_bsd_object::kFirstMbBitOffset.take(w[o + cmd::mfd_vc1_bsd_object::kFirstMbBitOffset.dword]);
          r.row = cmd::mfd_vc1_bsd_object::kSliceStartVerticalPosition.take(w[o + cmd::mfd_vc1_bsd_object::kSliceStartVerticalPosition.dword]);
          r.next_row = cmd::mfd_vc1_bsd_object::kNextSliceStartVerticalPosition.take(w[o + cmd::mfd_vc1_bsd_object::kNextSliceStartVerticalPosition.dword]);
          if (data.size() == length) r.bytes.assign(data.data(), data.data() + length);
          vc1_reads.push_back(r);
          ++vc1_count;
          break;
        }
        case 0x7328: {   // MFD_MPEG2_BSD_OBJECT
          const uint32_t length = cmd::mfd_mpeg2_bsd_object::kIndirectDataLength.take(w[o + 1]);
          const uint32_t start = cmd::mfd_mpeg2_bsd_object::kIndirectDataStartAddress.take(w[o + 2]);
          (void)engine.bytes(base + start, length, "MPEG-2 slice data");
          ++mpeg2_slices;
          break;
        }
        default:
          break;
      }
    }
    if (!walk.ok) engine.problem("a batch the engine cannot walk");
    if (output == 0 || engine.rest(output).size() == 0) return;
    Painting p;
    p.unit = unit;
    p.surface = output;
    p.structure = structure;
    for (uint32_t i = 0; i < 16; ++i) p.refs[i] = refs[i];
    p.coding_type = coding;
    if (avc) {
      p.poc = structure == 0 ? (cur_top < cur_bottom ? cur_top : cur_bottom) : structure == 1 ? cur_top : cur_bottom;
      p.value = signature(p.poc);
      p.top = signature(cur_top);
      p.bottom = signature(cur_bottom);
      if (structure != 3) paint(output, 0, p.top);
      if (structure != 1) paint(output, 1, p.bottom);
    } else if (mpeg2) {
      p.value = static_cast<uint8_t>(paintings.size() * 5 + 30);
      if (structure != 2) paint(output, 0, p.value);
      if (structure != 1) paint(output, 1, p.value);
    } else if (vc1) {
      p.value = static_cast<uint8_t>(paintings.size() * 7 + 20);
      paint(output, 0, p.value);
      paint(output, 1, p.value);
      p.bitplane_present = bitplane_present;
      p.dmv_valid = dmv_valid;
      p.dmv_write = dmv_write;
      p.dmv_read = dmv_read;
      p.vc1_slices = vc1_count;
      p.width_mbs = width_mbs;
      if (bitplane_present) {
        const uint32_t bytes = vc1_bitplane_bytes(width_mbs, height_mbs);
        if (bitplane == 0) engine.problem("bit plane present without a buffer");
        else {
          ByteView b = engine.bytes(bitplane, bytes, "bit plane");
          p.bitplane.assign(b.data(), b.data() + b.size());
        }
      }
    }
    paintings.push_back(p);
  }

  FakeIntelGen6Mfx& engine;
  int unit = 0;
  std::vector<SliceRecord> slices;
  std::vector<std::vector<uint8_t>> blobs;
  std::vector<Painting> paintings;
  uint32_t mpeg2_slices = 0;
  struct Vc1Read {
    size_t picture = 0;
    uint32_t bit = 0, row = 0, next_row = 0;
    std::vector<uint8_t> bytes;
  };
  std::vector<Vc1Read> vc1_reads;
};

bool clean(FakeIntelGen6Mfx& e) {
  for (const auto& s : e.problems) printf("  model: %s\n", s.c_str());
  return e.problems.empty();
}

// ---------------------------------------------------------------- H.264

// Splits an Annex B stream into access units: a slice with first_mb_in_slice 0, or parameter sets / SEI / a delimiter after a slice, starts one.
bool next_access_unit(ConstByteView d, uint64_t* pos, ConstByteView* au) {
  auto start_at = [&](uint64_t k) { return k + 3 <= d.size() && d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1; };
  uint64_t i = *pos;
  while (i < d.size() && !start_at(i)) ++i;
  if (i >= d.size()) return false;
  const uint64_t begin = i;
  bool has_slice = false;
  while (i < d.size()) {
    const uint64_t hdr = i + 3;
    if (hdr >= d.size()) { i = d.size(); break; }
    const int t = d[hdr] & 31;
    const bool slice = t == 1 || t == 5;
    const bool first = slice && hdr + 1 < d.size() && (d[hdr + 1] & 0x80);
    if (i != begin && ((has_slice && (t == 6 || t == 7 || t == 8 || t == 9)) || (slice && first && has_slice))) break;
    has_slice = has_slice || slice;
    uint64_t j = hdr + 1;
    while (j < d.size() && !start_at(j)) ++j;
    i = j;
  }
  *au = d.subview(begin, i - begin);
  *pos = i;
  return true;
}

std::vector<ConstByteView> split_h264(ConstByteView stream) {
  std::vector<ConstByteView> aus;
  uint64_t pos = 0;
  ConstByteView au;
  while (next_access_unit(stream, &pos, &au)) aus.push_back(au);
  return aus;
}

// The slice NAL units of the stream, as stored (header byte first, emulation prevention kept; trailing zero bytes of the next start code
// taken off).
std::vector<std::vector<uint8_t>> slice_nals(ConstByteView d) {
  std::vector<std::vector<uint8_t>> out;
  auto start_at = [&](uint64_t k) { return k + 3 <= d.size() && d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1; };
  uint64_t i = 0;
  while (i < d.size() && !start_at(i)) ++i;
  while (i < d.size()) {
    const uint64_t begin = i + 3;
    uint64_t j = begin;
    while (j < d.size() && !start_at(j)) ++j;
    uint64_t end = j;
    while (end > begin && d[end - 1] == 0 && j < d.size()) --end;
    const int t = begin < d.size() ? d[begin] & 31 : 0;
    if (t == 1 || t == 5) out.emplace_back(d.data() + begin, d.data() + end);
    i = j;
  }
  return out;
}

struct SoftwareRun {
  std::vector<H264Decoder::SliceRefs> slices;
  std::vector<int64_t> output_pts;
  uint32_t width = 0, height = 0;
};

void observe(void* context, const H264Decoder::SliceRefs& refs) { static_cast<SoftwareRun*>(context)->slices.push_back(refs); }

SoftwareRun run_software(allocators::IAllocator& a, const std::vector<ConstByteView>& aus) {
  SoftwareRun run;
  H264Decoder dec(a);
  dec.set_slice_observer(observe, &run);
  VideoFrame f;
  auto take = [&] {
    while (dec.receive(&f)) {
      run.output_pts.push_back(f.pts_us);
      run.width = f.format.width;
      run.height = f.format.height;
    }
  };
  int64_t pts = 0;
  for (ConstByteView au : aus) {
    take();
    (void)dec.decode(au, pts);
    pts += 1000;
    take();
  }
  dec.flush();
  take();
  return run;
}

struct Output {
  int64_t pts;
  uint8_t row0, row1;
  uint32_t width, height;
};

void drain(IVideoDecoder& dec, std::vector<Output>* out) {
  VideoFrame f;
  while (dec.receive(&f)) out->push_back({f.pts_us, f.plane[0][0], f.format.height > 1 ? f.plane[0][f.stride[0]] : uint8_t{0},
                                          f.format.width, f.format.height});
}

SubmitResult feed(IVideoDecoder& dec, ConstByteView au, int64_t pts, std::vector<Output>* out) {
  VideoPacket p;
  p.data = au;
  p.pts_us = pts;
  SubmitResult r = dec.submit(p);
  if (r == SubmitResult::Full) {
    drain(dec, out);
    r = dec.submit(p);
  }
  drain(dec, out);
  return r;
}

DecoderConfig config_for(VideoCodec codec, PixelFormat output = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = codec;
  c.output = output;
  return c;
}

void compare_h264(const char* name) {
  const std::vector<uint8_t> file = read_file(name);
  CHECK(!file.empty());
  if (file.empty()) return;
  printf("  %s\n", name);
  DmaArena arena(256 * MiB);
  {
    const std::vector<ConstByteView> aus = split_h264(view_of(file));
    const SoftwareRun sw = run_software(arena, aus);
    CHECK(!sw.slices.empty() && !sw.output_pts.empty());
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    std::vector<Output> out;
    {
      IntelGen6AvcDecoder session(arena, engine, config_for(VideoCodec::H264));
      CHECK(session.prepare());
      int64_t pts = 0;
      for (ConstByteView au : aus) {
        model.unit = static_cast<int>(pts / 1000);
        CHECK(feed(session, au, pts, &out) == SubmitResult::Accepted);
        pts += 1000;
      }
      session.flush();
      drain(session, &out);
      CHECK(session.statistics().errors == 0);
      CHECK(clean(engine));
      // The same pictures in the same order and size.
      std::vector<int64_t> pts_out;
      for (const Output& o : out) pts_out.push_back(o.pts);
      CHECK(pts_out == sw.output_pts);
      CHECK(!out.empty() && out[0].width == sw.width && out[0].height == sw.height);
      // Slice by slice: the same kind, place, order count and references.
      CHECK(model.slices.size() == sw.slices.size());
      int differ = 0;
      for (size_t s = 0; s < model.slices.size() && s < sw.slices.size(); ++s) {
        const SliceRecord& hw = model.slices[s];
        const H264Decoder::SliceRefs& sr = sw.slices[s];
        bool same = hw.type == sr.slice_type && hw.current_poc == sr.current_poc && hw.count[0] == sr.count[0] && hw.count[1] == sr.count[1];
        for (int l = 0; l < 2 && same; ++l)
          for (int k = 0; k < hw.count[l]; ++k) same = same && hw.poc[l][k] == sr.poc[l][k] && hw.long_term[l][k] == sr.long_term[l][k];
        if (!same && differ++ < 4) {
          printf("    slice %zu differs (type %d/%d, poc %d/%d, counts %d,%d / %d,%d)\n", s, hw.type, sr.slice_type, hw.current_poc, sr.current_poc,
                 hw.count[0], hw.count[1], sr.count[0], sr.count[1]);
        }
      }
      CHECK(differ == 0);
      // The engine read the stream's own slices, byte for byte.
      const std::vector<std::vector<uint8_t>> nals = slice_nals(view_of(file));
      CHECK(model.blobs.size() == nals.size());
      bool bytes_same = model.blobs.size() == nals.size();
      for (size_t k = 0; k < model.blobs.size() && k < nals.size(); ++k) {
        // The engine is told the NAL's length with the next start code's zero bytes, if any, at most a few more.
        bytes_same &= model.blobs[k].size() >= nals[k].size() && memcmp(model.blobs[k].data(), nals[k].data(), nals[k].size()) == 0;
      }
      CHECK(bytes_same);
      // Each picture handed out shows what was painted for it (row 0 the top field or the frame, row 1 the bottom field).
      std::map<int64_t, std::vector<const Painting*>> by_unit;
      for (const Painting& p : model.paintings) by_unit[p.unit].push_back(&p);
      int wrong = 0;
      for (const Output& o : out) {
        const int unit = static_cast<int>(o.pts / 1000);
        bool found = false;
        for (int u = unit; u <= unit + 1 && !found; ++u) {
          for (const Painting* p : by_unit[u]) {
            if (p->structure == 0 && o.row0 == p->top && o.row1 == p->bottom) found = true;
            if (p->structure == 1 && o.row0 == p->top) found = true;
            if (p->structure == 3 && o.row1 == p->bottom) found = true;
          }
        }
        if (!found && wrong++ < 4) printf("    picture pts %lld: rows %u %u match no painting\n", static_cast<long long>(o.pts), o.row0, o.row1);
      }
      CHECK(wrong == 0);
      CHECK(session.pictures_decoded() > 0);
    }
    CHECK(engine.live() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// Out of memory at every allocation in turn: the session reports errors and never crashes, then frees everything.
void test_h264_out_of_memory() {
  const std::vector<uint8_t> file = read_file("h264_cavlc.h264");
  CHECK(!file.empty());
  if (file.empty()) return;
  const std::vector<ConstByteView> aus = split_h264(view_of(file));
  DmaArena arena(256 * MiB);
  for (int fail_at = 0; fail_at < 24; ++fail_at) {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    engine.fail_allocations_after = fail_at;
    {
      IntelGen6AvcDecoder session(arena, engine, config_for(VideoCodec::H264));
      CHECK(session.prepare());
      std::vector<Output> out;
      int64_t pts = 0;
      bool refused = false;
      for (ConstByteView au : aus) {
        const SubmitResult r = feed(session, au, pts, &out);
        refused |= r != SubmitResult::Accepted;
        pts += 1000;
      }
      session.flush();
      drain(session, &out);
      // Every allocation from `fail_at` on fails. When one did, the pictures it hit are counted as errors (none faked as decoded);
      // when the stream needed fewer, it decoded cleanly.
      if (engine.failed_allocations > 0) {
        CHECK(refused || session.statistics().errors > 0);
        CHECK(session.pictures_decoded() < aus.size());
      } else {
        CHECK(!refused && session.statistics().errors == 0 && session.pictures_decoded() > 0);
      }
      CHECK(clean(engine));
    }
    CHECK(engine.live() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// A hung batch (recovered by the engine path) and a refused one: that picture is grey and counted, the stream goes on.
void test_h264_engine_failures() {
  const std::vector<uint8_t> file = read_file("h264_cavlc.h264");
  if (file.empty()) return;
  const std::vector<ConstByteView> aus = split_h264(view_of(file));
  DmaArena arena(256 * MiB);
  FakeIntelGen6Mfx engine(arena);
  MfxModel model(engine);
  {
    IntelGen6AvcDecoder session(arena, engine, config_for(VideoCodec::H264));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (size_t k = 0; k < aus.size(); ++k) {
      if (k == 2) engine.hang_runs = 1;
      if (k == 4) engine.fail_runs = 1;
      CHECK(feed(session, aus[k], pts, &out) == SubmitResult::Accepted);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(session.statistics().errors == 2);
    CHECK(session.pictures_decoded() + 2 == engine.runs);
    // The pictures of access units 2 and 4 are grey.
    int grey = 0;
    for (const Output& o : out) grey += (o.pts == 2000 || o.pts == 4000) && o.row0 == 128 && o.row1 == 128;
    CHECK(grey == 2);
    CHECK(clean(engine));

    // The engine goes away: refused at once, nothing submitted.
    const uint64_t runs = engine.runs;
    engine.set_usable(false);
    CHECK(feed(session, aus[0], pts, &out) == SubmitResult::Invalid);
    CHECK(engine.runs == runs);
    engine.set_usable(true);
    // A new generation (the instance stopped and started): the session's addresses are void; it refuses.
    engine.new_generation();
    CHECK(feed(session, aus[0], pts, &out) == SubmitResult::Invalid);
    CHECK(engine.runs == runs);
  }
  CHECK(engine.live() == 0);
}

// Damaged streams (truncated access units, flipped bits): never a model problem, never a crash; errors counted, not faked as decoded.
void test_h264_damaged() {
  for (const char* name : {"h264_cavlc.h264", "h264_bframes.h264", "h264_fields_cavlc.h264"}) {
    const std::vector<uint8_t> file = read_file(name);
    if (file.empty()) continue;
    const std::vector<ConstByteView> aus = split_h264(view_of(file));
    DmaArena arena(256 * MiB);
    for (int mode = 0; mode < 3; ++mode) {
      FakeIntelGen6Mfx engine(arena);
      MfxModel model(engine);
      {
        IntelGen6AvcDecoder session(arena, engine, config_for(VideoCodec::H264));
        CHECK(session.prepare());
        std::vector<Output> out;
        uint32_t seed = 12345u + static_cast<uint32_t>(mode);
        int64_t pts = 0;
        for (ConstByteView au : aus) {
          std::vector<uint8_t> copy(au.data(), au.data() + au.size());
          seed = seed * 1103515245u + 12345u;
          if (mode == 0 && copy.size() > 8) copy.resize(copy.size() / 2 + seed % (copy.size() / 2));   // truncated
          if (mode == 1 && copy.size() > 8) copy[5 + seed % (copy.size() - 5)] ^= static_cast<uint8_t>(1u << (seed >> 29));   // a flipped bit
          if (mode == 2 && copy.size() > 6) copy[3 + seed % 3] ^= 0xFF;   // a header byte destroyed
          (void)feed(session, ConstByteView(copy.data(), copy.size()), pts, &out);
          pts += 1000;
        }
        session.flush();
        drain(session, &out);
        CHECK(session.pictures_decoded() <= engine.runs);
        CHECK(clean(engine));
      }
      CHECK(engine.live() == 0);
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
}

// ---------------------------------------------------------------- MPEG-2

// A packet per picture: a picture's packet starts at the first header (sequence, GOP, picture) after the previous picture's slices.
std::vector<ConstByteView> split_mpeg2(ConstByteView d) {
  std::vector<uint64_t> starts;
  auto start_at = [&](uint64_t k) { return k + 4 <= d.size() && d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1; };
  bool after_slice = true;
  for (uint64_t i = 0; i + 4 <= d.size(); ++i) {
    if (!start_at(i)) continue;
    const uint8_t code = d[i + 3];
    const bool slice = code >= 0x01 && code <= 0xAF;
    if (!slice && code != 0xB7 && code != 0xB5 && after_slice) starts.push_back(i);
    if (slice) after_slice = true;
    else if (code != 0xB5 && code != 0xB7) after_slice = false;
    i += 3;
  }
  std::vector<ConstByteView> out;
  for (size_t k = 0; k < starts.size(); ++k) {
    const uint64_t end = k + 1 < starts.size() ? starts[k + 1] : d.size();
    out.push_back(d.subview(starts[k], end - starts[k]));
  }
  return out;
}

void compare_mpeg2(const char* name, bool frames) {
  const std::vector<uint8_t> file = read_file(name);
  CHECK(!file.empty());
  if (file.empty()) return;
  printf("  %s\n", name);
  const std::vector<ConstByteView> packets = split_mpeg2(view_of(file));
  DmaArena arena(256 * MiB);
  {
    // The CPU decoder, fed the same packets: its output order.
    std::vector<int64_t> cpu_pts;
    size_t cpu_pictures = 0;
    {
      Mpeg2Decoder cpu(arena);
      VideoFrame f;
      int64_t pts = 0;
      for (ConstByteView p : packets) {
        (void)cpu.decode(p, pts);
        pts += 1000;
        while (cpu.receive(&f)) cpu_pts.push_back(f.pts_us);
      }
      cpu.flush();
      while (cpu.receive(&f)) cpu_pts.push_back(f.pts_us);
      cpu_pictures = cpu_pts.size();
    }
    CHECK(cpu_pictures > 0);
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    std::vector<Output> out;
    {
      IntelGen6Mpeg2Decoder session(arena, engine, config_for(VideoCodec::Mpeg2));
      CHECK(session.prepare());
      int64_t pts = 0;
      for (ConstByteView p : packets) {
        model.unit = static_cast<int>(pts / 1000);
        CHECK(feed(session, p, pts, &out) == SubmitResult::Accepted);
        pts += 1000;
      }
      session.flush();
      drain(session, &out);
      CHECK(session.engine_stream());
      CHECK(session.statistics().errors == 0 && clean(engine));
      std::vector<int64_t> pts_out;
      for (const Output& o : out) pts_out.push_back(o.pts);
      CHECK(pts_out == cpu_pts);
      CHECK(session.pictures_decoded() == model.paintings.size() && !model.paintings.empty());
      CHECK(model.mpeg2_slices > 0);
      if (frames) {
        // One batch per packet; the picture out with pts n is the n-th batch's painting.
        CHECK(model.paintings.size() == packets.size());
        int wrong = 0;
        for (const Output& o : out) {
          const size_t n = static_cast<size_t>(o.pts / 1000);
          if (n >= model.paintings.size() || o.row0 != model.paintings[n].value || o.row1 != model.paintings[n].value) ++wrong;
        }
        CHECK(wrong == 0);
        // References: a P picture predicts from the last anchor, a B picture from the two last (older first).
        uint64_t older = 0, newer = 0;
        int bad_refs = 0;
        for (const Painting& p : model.paintings) {
          if (p.coding_type == 2 && p.refs[0] != newer) ++bad_refs;
          if (p.coding_type == 3 && (p.refs[0] != older || p.refs[1] != newer)) ++bad_refs;
          if (p.coding_type == 1 || p.coding_type == 2) {
            older = newer;
            newer = p.surface;
          }
          if (p.surface == p.refs[0] && p.coding_type != 1) ++bad_refs;   // a frame never predicts from itself
        }
        CHECK(bad_refs == 0);
      } else {
        // Two field pictures per frame.
        CHECK(model.paintings.size() == 2 * out.size());
      }
    }
    CHECK(engine.live() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// MPEG-2 on an engine that fails: the stream goes on; a picture whose batch failed is grey and counted.
void test_mpeg2_failures() {
  const std::vector<uint8_t> file = read_file("mpeg2_ipp.m2v");
  if (file.empty()) return;
  const std::vector<ConstByteView> packets = split_mpeg2(view_of(file));
  DmaArena arena(256 * MiB);
  {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    IntelGen6Mpeg2Decoder session(arena, engine, config_for(VideoCodec::Mpeg2));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (size_t k = 0; k < packets.size(); ++k) {
      if (k == 1) engine.hang_runs = 1;
      CHECK(feed(session, packets[k], pts, &out) == SubmitResult::Accepted);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(session.statistics().errors >= 1);
    bool grey = false;
    for (const Output& o : out) grey |= o.pts == 1000 && o.row0 == 128;
    CHECK(grey);
    // A stream the engine took cannot go on without it.
    engine.new_generation();
    CHECK(feed(session, packets[0], pts, &out) == SubmitResult::Invalid);
    CHECK(clean(engine));
  }
  // Out of memory at the start: the sequence stays on the CPU decoder (nothing was given to the engine yet), and decodes there.
  {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    engine.fail_allocations_after = 0;
    IntelGen6Mpeg2Decoder session(arena, engine, config_for(VideoCodec::Mpeg2));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (ConstByteView p : packets) {
      (void)feed(session, p, pts, &out);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(!session.engine_stream() && session.pictures_decoded() == 0 && engine.runs == 0);
    CHECK(out.size() == packets.size());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// ---------------------------------------------------------------- VC-1

// A test stream (tests/data/vc1_*.rcv: Simple and Main profile in the RCV container; vc1_*.vc1: Advanced profile elementary stream):
// its configuration and one packet per frame.
struct Vc1Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
};

uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

bool load_vc1(const char* name, Vc1Stream* s) {
  char file[96];
  snprintf(file, sizeof file, "vc1_%s.rcv", name);
  std::vector<uint8_t> d = read_file(file);
  if (!d.empty()) {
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
  snprintf(file, sizeof file, "vc1_%s.vc1", name);
  d = read_file(file);
  if (d.empty()) return false;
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

DecoderConfig vc1_config(const Vc1Stream& s, PixelFormat output = PixelFormat::I420) {
  DecoderConfig c = config_for(VideoCodec::Vc1, output);
  if (!s.advanced) {
    c.codec_config = ConstByteView(s.struct_c, 4);
    c.width = s.width;
    c.height = s.height;
  }
  return c;
}

// What the VC-1 streams exercised on the engine path, summed over every stream (each must have happened at least once).
struct Vc1Coverage {
  int engine_streams = 0, cpu_streams = 0, skipped = 0, multi_unit = 0, bitplanes = 0, dmv_reads = 0, escaped = 0, b = 0;
} g_vc1;

// What the CPU decoder decodes itself, picture by picture (its frame observer): the stream's own description of every picture.
struct Vc1Seen {
  int type = 0;
  bool skipped = false, interlaced_sequence = false, offloadable = false, range_mapped = false;
  int profile = 0, slot = 0, forward = -1, backward = -1;
  std::vector<std::vector<uint8_t>> units;
  std::vector<vc1::UnitInfo> info;
  std::vector<uint8_t> values;   // vc1_bitplane_values of the picture
  bool bitplane_present = false;
};
struct Vc1Observer final : vc1::IFrameObserver {
  void picture_decoded(const vc1::OffloadPicture& o) override {
    Vc1Seen s;
    s.type = o.pic->type;
    s.skipped = o.pic->skipped;
    s.profile = o.seq->profile;
    s.interlaced_sequence = o.seq->interlace;
    // (range mapping is the CPU decoder's, applied to the output after the picture is decoded: an engine may decode such pictures)
    s.offloadable = vc1_engine_accepts(*o.seq) && !o.seq->rangered;
    s.range_mapped = o.seq->range_mapy_flag || o.seq->range_mapuv_flag;
    s.slot = o.slot;
    s.forward = o.forward_slot;
    s.backward = o.backward_slot;
    for (const ConstByteView& u : o.units) s.units.emplace_back(u.data(), u.data() + u.size());
    for (const vc1::UnitInfo& i : o.unit_info) s.info.push_back(i);
    Vc1Picture p;
    if (s.offloadable && vc1_engine_picture(o, false, &p)) {
      s.bitplane_present = p.bitplane_present || p.type == Vc1PictureType::Skipped;
      s.values.resize(static_cast<size_t>(o.seq->mb_width) * static_cast<size_t>(o.seq->mb_height));
      if (!vc1_bitplane_values(o, static_cast<uint32_t>(o.seq->mb_width), static_cast<uint32_t>(o.seq->mb_height),
                               ArrayView<uint8_t>(s.values.data(), s.values.size()))) {
        s.values.clear();
      }
    }
    seen.push_back(std::move(s));
  }
  std::vector<Vc1Seen> seen;
};

struct Vc1CpuRun {
  std::vector<Vc1Seen> seen;
  std::vector<int64_t> pts;
  std::vector<std::vector<uint8_t>> luma;   // every output picture's first plane
};

Vc1CpuRun run_vc1_cpu(allocators::IAllocator& a, const Vc1Stream& s) {
  Vc1CpuRun run;
  Vc1Observer observer;
  Vc1Decoder dec(a);
  if (!s.advanced) CHECK(dec.configure(ConstByteView(s.struct_c, 4), s.width, s.height));
  dec.set_frame_observer(&observer);
  VideoFrame f;
  auto take = [&] {
    while (dec.receive(&f)) {
      run.pts.push_back(f.pts_us);
      std::vector<uint8_t> y;
      for (uint32_t r = 0; r < f.format.height; ++r) y.insert(y.end(), f.plane[0] + uint64_t{r} * f.stride[0], f.plane[0] + uint64_t{r} * f.stride[0] + f.format.width);
      run.luma.push_back(std::move(y));
    }
  };
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : s.packets) {
    (void)dec.decode(ConstByteView(p.data(), p.size()), pts);
    pts += 1000;
    take();
  }
  dec.flush();
  take();
  run.seen = std::move(observer.seen);
  return run;
}

// The engine's picture type for a picture the CPU decoder saw (3.6; the Advanced profile's I pictures as BI).
uint32_t engine_type(const Vc1Seen& s) {
  if (s.skipped) return 1;
  if (s.type == vc1::kPictureI && s.profile == vc1::kAdvanced) return 3;
  return static_cast<uint32_t>(s.type);
}

// Removes the emulation-prevention bytes of a stored unit up to byte `stored_bytes` (the test's own reading of the rule).
size_t unescaped_length(const std::vector<uint8_t>& unit, size_t stored_bytes) {
  size_t n = 0;
  for (size_t i = 0; i < stored_bytes && i < unit.size(); ++i) {
    const bool epb = unit.size() >= 4 && i >= 2 && unit[i] == 3 && unit[i - 1] == 0 && unit[i - 2] == 0 && i + 1 < unit.size() && unit[i + 1] < 4;
    if (!epb) ++n;
  }
  return n;
}

void compare_vc1(const char* name) {
  Vc1Stream stream;
  CHECK(load_vc1(name, &stream));
  if (stream.packets.empty()) return;
  printf("  %s\n", name);
  DmaArena arena(256 * MiB);
  {
    const Vc1CpuRun cpu = run_vc1_cpu(arena, stream);
    CHECK(!cpu.seen.empty() && !cpu.pts.empty());
    if (cpu.seen.empty()) return;
    const bool offloadable = cpu.seen[0].offloadable;
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    std::vector<Output> out;
    {
      IntelGen6Vc1Decoder session(arena, engine, vc1_config(stream));
      CHECK(session.prepare());
      int64_t pts = 0;
      std::vector<std::vector<uint8_t>> luma;
      for (const std::vector<uint8_t>& p : stream.packets) {
        CHECK(feed(session, ConstByteView(p.data(), p.size()), pts, &out) == SubmitResult::Accepted);
        pts += 1000;
      }
      session.flush();
      drain(session, &out);
      CHECK(session.engine_stream() == offloadable);
      CHECK(session.statistics().errors == 0 && clean(engine));
      std::vector<int64_t> pts_out;
      for (const Output& o : out) pts_out.push_back(o.pts);
      CHECK(pts_out == cpu.pts);
      ++(offloadable ? g_vc1.engine_streams : g_vc1.cpu_streams);
      if (!offloadable) {
        // Decoded whole by the CPU decoder: nothing went to the engine.
        CHECK(engine.runs == 0 && session.pictures_decoded() == 0);
      } else {
        // One batch per picture the CPU decoder would have decoded, with its type; the picture out is the one painted for it.
        CHECK(session.pictures_decoded() == cpu.seen.size() && model.paintings.size() == cpu.seen.size());
        const size_t n = model.paintings.size() < cpu.seen.size() ? model.paintings.size() : cpu.seen.size();
        int wrong_type = 0, wrong_refs = 0, wrong_bitplane = 0, wrong_dmv = 0;
        std::map<int, uint64_t> surface_of, dmv_of;   // pool slot -> the surface and direct-mode buffer it was decoded into
        std::map<int, bool> was_p;
        for (size_t k = 0; k < n; ++k) {
          const Vc1Seen& s = cpu.seen[k];
          const Painting& p = model.paintings[k];
          if (p.coding_type != engine_type(s)) ++wrong_type;
          // References: the forward picture in the even frame stores, the backward one in the odd ones.
          const uint64_t fwd = s.forward >= 0 ? surface_of[s.forward] : 0;
          const uint64_t bwd = s.backward >= 0 && s.type == vc1::kPictureB && !s.skipped ? surface_of[s.backward] : 0;
          const bool predicted = s.skipped || s.type == vc1::kPictureP || s.type == vc1::kPictureB;
          for (uint32_t i = 0; i < 16; ++i) {
            const uint64_t want = !predicted ? 0 : (i & 1u) == 0 ? fwd : bwd;
            if (p.refs[i] != want) ++wrong_refs;
          }
          if (predicted && fwd == 0) ++wrong_refs;
          // The bit plane: present exactly when the picture codes one (or is skipped), packed from the CPU decoder's planes.
          if (p.bitplane_present != s.bitplane_present) ++wrong_bitplane;
          if (p.bitplane_present) {
            // Unpack the buffer (rows of (w + 1) / 2 bytes, the even macroblock in the low nibble) and compare.
            const size_t width_mbs = p.width_mbs, total = s.values.size(), pitch = (width_mbs + 1) / 2;
            if (width_mbs == 0 || total == 0 || total % width_mbs != 0 || p.bitplane.size() != pitch * (total / width_mbs)) {
              ++wrong_bitplane;
            } else {
              for (size_t i = 0; i < total; ++i) {
                const size_t x = i % width_mbs, y = i / width_mbs;
                const uint8_t b = p.bitplane[y * pitch + x / 2];
                if (((x & 1) ? b >> 4 : b & 15) != s.values[i]) { ++wrong_bitplane; break; }
              }
            }
          }
          // Direct-mode buffers: P (and skipped) pictures write their own; a B picture reads its backward reference's when that was P.
          const bool writes = s.skipped || s.type == vc1::kPictureP;
          if (writes != (p.dmv_write != 0)) ++wrong_dmv;
          if (s.type == vc1::kPictureB && !s.skipped) {
            const bool backward_p = was_p[s.backward];
            if (p.dmv_valid != backward_p || (backward_p && p.dmv_read != dmv_of[s.backward]) || (!backward_p && p.dmv_read != 0)) ++wrong_dmv;
          } else if (p.dmv_read != 0 || p.dmv_valid) {
            ++wrong_dmv;
          }
          g_vc1.skipped += s.skipped;
          g_vc1.multi_unit += s.units.size() > 1;
          g_vc1.bitplanes += p.bitplane_present && !s.skipped;
          g_vc1.dmv_reads += p.dmv_read != 0;
          g_vc1.b += s.type == vc1::kPictureB && !s.skipped;
          surface_of[s.slot] = p.surface;
          if (p.dmv_write != 0) dmv_of[s.slot] = p.dmv_write;
          was_p[s.slot] = writes;
        }
        CHECK(wrong_type == 0);
        CHECK(wrong_refs == 0);
        CHECK(wrong_bitplane == 0);
        CHECK(wrong_dmv == 0);
        // The slice data the engine reads: per picture its units (frame, then slices) in order, each the stored bytes after the start
        // code from the first macroblock's byte on, and the first macroblock where the CPU decoder found it.
        int wrong_data = 0;
        size_t r = 0;
        for (size_t k = 0; k < n; ++k) {
          const Vc1Seen& s = cpu.seen[k];
          const size_t units = s.skipped ? 1 : s.units.size();
          for (size_t u = 0; u < units; ++u, ++r) {
            if (r >= model.vc1_reads.size() || model.vc1_reads[r].picture != k) { ++wrong_data; continue; }
            const MfxModel::Vc1Read& read = model.vc1_reads[r];
            std::vector<uint8_t> payload = s.units[u];
            if (s.profile == vc1::kAdvanced) payload.erase(payload.begin(), payload.begin() + 4);
            if (read.bytes.size() > payload.size()) { ++wrong_data; continue; }
            const size_t skip = payload.size() - read.bytes.size();
            if (!std::equal(read.bytes.begin(), read.bytes.end(), payload.begin() + long(skip))) ++wrong_data;
            if (s.skipped) {
              if (!read.bytes.empty() || read.row != 0) ++wrong_data;
              continue;
            }
            const uint32_t want_bits = s.info[u].mb_bit_offset;
            const size_t unescaped = s.profile == vc1::kAdvanced ? unescaped_length(payload, skip) : skip;
            if (unescaped * 8 + read.bit != want_bits || read.row != static_cast<uint32_t>(s.info[u].start_row)) ++wrong_data;
            g_vc1.escaped += unescaped != skip;
          }
        }
        CHECK(r == model.vc1_reads.size());
        CHECK(wrong_data == 0);
        int wrong = 0;
        for (const Output& o : out) {
          // The picture out with pts n: the batch of the n-th packet's picture (one picture per packet).
          const size_t k = static_cast<size_t>(o.pts / 1000);
          if (k < cpu.seen.size() && cpu.seen[k].range_mapped) continue;   // the output is the mapped picture
          if (k >= model.paintings.size() || o.row0 != model.paintings[k].value || o.row1 != model.paintings[k].value) ++wrong;
        }
        CHECK(wrong == 0);
      }
    }
    CHECK(engine.live() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// The translation of single pictures (3.6), the bit-plane values and the escaped bit offsets, from made-up headers.
void test_vc1_translation() {
  // Bit offsets over the stored bytes: an 0x03 after two zeros and before a byte below 4 is not counted.
  {
    const uint8_t plain[6] = {0x12, 0x34, 0x00, 0x00, 0x05, 0x66};
    uint32_t at = 0;
    CHECK(vc1_escaped_bit_offset(ConstByteView(plain, 6), 21, &at) && at == 21);
    const uint8_t escaped[8] = {0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x03, 0x00};
    CHECK(vc1_escaped_bit_offset(ConstByteView(escaped, 8), 0, &at) && at == 0);
    CHECK(vc1_escaped_bit_offset(ConstByteView(escaped, 8), 16, &at) && at == 24);   // the 0x01 is the third byte unescaped
    CHECK(vc1_escaped_bit_offset(ConstByteView(escaped, 8), 19, &at) && at == 27);
    CHECK(vc1_escaped_bit_offset(ConstByteView(escaped, 8), 40, &at) && at == 56);   // second escape: the last 0x00
    CHECK(vc1_escaped_bit_offset(ConstByteView(escaped, 8), 48, &at) && at == 64);   // just past the end
    CHECK(!vc1_escaped_bit_offset(ConstByteView(escaped, 8), 49, &at));
    CHECK(!vc1_escaped_bit_offset(ConstByteView(escaped, 8), 56, &at));
    const uint8_t not_escape[5] = {0x00, 0x00, 0x03, 0x04, 0x00};   // 0x03 before a byte of 4 or more stays
    CHECK(vc1_escaped_bit_offset(ConstByteView(not_escape, 5), 24, &at) && at == 24);
    const uint8_t short_unit[3] = {0x00, 0x00, 0x03};   // a unit below 4 bytes has no escapes
    CHECK(vc1_escaped_bit_offset(ConstByteView(short_unit, 3), 16, &at) && at == 16);
    CHECK(vc1_escaped_bit_offset(ConstByteView(), 0, &at) && at == 0);
    CHECK(!vc1_escaped_bit_offset(ConstByteView(), 1, &at));
  }
  vc1::SequenceHeader seq;
  seq.valid = true;
  seq.profile = vc1::kMain;
  seq.mb_width = 3;
  seq.mb_height = 2;
  seq.width = 48;
  seq.height = 32;
  seq.vstransform = true;
  seq.dquant = 1;
  seq.quantizer_mode = vc1::kQuantFrameExplicit;
  vc1::PictureHeader pic;
  pic.type = vc1::kPictureP;
  pic.pq = 7;
  pic.mv_mode = vc1::kMvMixed;
  pic.ttmbf = false;
  pic.ttfrm = vc1::kTt4x8;
  pic.cbptab = 2;
  pic.mv_table_index = 3;
  pic.rnd = 1;
  vc1::OffloadPicture o;
  o.seq = &seq;
  o.pic = &pic;
  o.slot = 2;
  o.forward_slot = 1;
  const uint8_t skip[6] = {1, 0, 0, 1, 1, 0}, mvtype[6] = {0, 1, 0, 1, 0, 0};
  o.skip_plane = ArrayView<const uint8_t>(skip, 6);
  o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 6);
  Vc1Picture p;
  CHECK(vc1_engine_picture(o, false, &p));
  CHECK(p.type == Vc1PictureType::P && p.profile == Vc1Profile::Main && p.width_mbs == 3 && p.height_mbs == 2 && p.pquant == 7);
  CHECK(p.mv_mode == 0 && p.interpolation == 1 && p.bitplane_present && p.raw_bitplanes == 0);
  CHECK(!p.mb_level_transform_type && p.frame_level_transform_type == 2 && p.cbp_table == 2 && p.mv_table == 3 && p.rounding_control);
  CHECK(p.dq_profile == 0 && p.dq_edge_mask == 0 && !p.implicit_quantizer);
  uint8_t values[6] = {};
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)));
  CHECK(values[0] == 2 && values[1] == 4 && values[2] == 0 && values[3] == 6 && values[4] == 2 && values[5] == 0);
  CHECK(!vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 5)));   // short output
  o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 4);                // a plane shorter than the picture
  CHECK(!vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)));
  o.mv_type_plane = ArrayView<const uint8_t>(mvtype, 6);
  // Raw planes: flagged, and not in the buffer; nothing in the buffer leaves it out.
  pic.skip_raw = true;
  pic.mv_type_raw = true;
  CHECK(vc1_engine_picture(o, false, &p) && p.raw_bitplanes == ((1u << 4) | (1u << 5)) && !p.bitplane_present);
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)) && values[0] == 0 && values[3] == 0);
  pic.skip_raw = pic.mv_type_raw = false;
  // One-MV modes: the unified mode and the interpolation; intensity compensation through mv_mode2.
  pic.mv_mode = vc1::kMv1MvHpelBilin;
  CHECK(vc1_engine_picture(o, false, &p) && p.mv_mode == 3 && p.interpolation == 2 && p.raw_bitplanes == 0);
  pic.mv_mode = vc1::kMvIntensityComp;
  pic.mv_mode2 = vc1::kMv1MvHpel;
  o.ic_forward = true;
  o.ic_scale = 40;
  o.ic_shift = 3;
  CHECK(vc1_engine_picture(o, false, &p) && p.mv_mode == 2 && p.interpolation == 0 && p.intensity_compensation && p.luma_scale == 40 && p.luma_shift == 3);
  o.ic_scale = 64;
  CHECK(!vc1_engine_picture(o, false, &p));
  o.ic_forward = false;
  pic.mv_mode = vc1::kMv1Mv;
  // Without VSTRANSFORM: the 8x8 transform signalled at macroblock level.
  seq.vstransform = false;
  CHECK(vc1_engine_picture(o, false, &p) && p.mb_level_transform_type && p.frame_level_transform_type == 0);
  seq.vstransform = true;
  pic.ttfrm = vc1::kTt8x4Top;   // not a frame-level type
  CHECK(!vc1_engine_picture(o, false, &p));
  pic.ttfrm = vc1::kTt8x8;
  // DQUANT: the edges of 8.1.1.7, all macroblocks per macroblock or bi-level, and DQUANT = 2.
  pic.dquantfrm = true;
  pic.altpq = 12;
  struct { int profile, edge; bool bilevel; uint32_t config, mask; } dq[] = {
      {vc1::kDqFourEdges, 0, false, 1, 15}, {vc1::kDqDoubleEdges, 0, false, 1, 3}, {vc1::kDqDoubleEdges, 1, false, 1, 6},
      {vc1::kDqDoubleEdges, 2, false, 1, 12}, {vc1::kDqDoubleEdges, 3, false, 1, 9}, {vc1::kDqSingleEdge, 2, false, 1, 4},
      {vc1::kDqAllMbs, 0, false, 2, 0}, {vc1::kDqAllMbs, 0, true, 3, 0}};
  for (const auto& d : dq) {
    pic.dqprofile = d.profile;
    pic.dqsbedge = d.edge;
    pic.dqbilevel = d.bilevel;
    CHECK(vc1_engine_picture(o, false, &p) && p.dq_profile == d.config && p.dq_edge_mask == d.mask && p.alt_pquant == 12);
  }
  pic.dquantfrm = false;
  CHECK(vc1_engine_picture(o, false, &p) && p.dq_profile == 0 && p.dq_edge_mask == 0 && p.alt_pquant == 0);
  seq.dquant = 2;
  CHECK(vc1_engine_picture(o, false, &p) && p.dq_profile == 1 && p.dq_edge_mask == 15 && p.alt_pquant == 12);
  seq.dquant = 0;
  CHECK(vc1_engine_picture(o, false, &p) && p.dq_profile == 0 && p.alt_pquant == 0);
  // A P picture without its forward reference, an interlaced one, a bad quantizer: refused.
  o.forward_slot = -1;
  CHECK(!vc1_engine_picture(o, false, &p));
  o.forward_slot = 1;
  pic.fcm = vc1::kFcmFrameInterlace;
  CHECK(!vc1_engine_picture(o, false, &p));
  pic.fcm = vc1::kFcmProgressive;
  pic.pq = 0;
  CHECK(!vc1_engine_picture(o, false, &p));
  pic.pq = 7;
  // B pictures: both references, the BFRACTION code, direct and skip planes in bits 0 and 1.
  pic.type = vc1::kPictureB;
  pic.bfraction_index = 3;
  o.backward_slot = 0;
  const uint8_t direct[6] = {1, 1, 0, 0, 0, 1};
  o.direct_plane = ArrayView<const uint8_t>(direct, 6);
  CHECK(vc1_engine_picture(o, true, &p) && p.type == Vc1PictureType::B && p.bfraction == 3 && p.backward_reference_is_p && p.bitplane_present);
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)) && values[0] == 3 && values[1] == 1 && values[3] == 2 && values[5] == 1);
  pic.bfraction_index = 21;
  CHECK(!vc1_engine_picture(o, true, &p));
  pic.bfraction_index = 3;
  o.backward_slot = -1;
  CHECK(!vc1_engine_picture(o, true, &p));
  o.backward_slot = 0;
  // Advanced profile I pictures: given as BI, with AC prediction and overlap flags (OVERLAP, PQUANT <= 8, CONDOVER select).
  seq.profile = vc1::kAdvanced;
  seq.overlap = true;
  pic.type = vc1::kPictureI;
  pic.condover = vc1::kCondOverSelect;
  const uint8_t acpred[6] = {1, 0, 1, 0, 1, 0}, over[6] = {0, 0, 1, 1, 0, 0};
  o.acpred_plane = ArrayView<const uint8_t>(acpred, 6);
  o.overflags_plane = ArrayView<const uint8_t>(over, 6);
  CHECK(vc1_engine_picture(o, false, &p) && p.type == Vc1PictureType::BI && p.profile == Vc1Profile::Advanced && p.conditional_overlap == 3);
  CHECK(p.bitplane_present && vc1_overlap_smoothing(p));
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)) && values[0] == 2 && values[2] == 6 && values[3] == 4 && values[1] == 0);
  pic.condover = vc1::kCondOverAll;
  CHECK(vc1_engine_picture(o, false, &p) && p.conditional_overlap == 2);
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)) && values[2] == 2);   // no overflags plane without "select"
  // A skipped picture: a P picture with every macroblock skipped in the bit plane.
  pic = vc1::PictureHeader();
  pic.type = vc1::kPictureP;
  pic.skipped = true;
  CHECK(vc1_engine_picture(o, false, &p) && p.type == Vc1PictureType::Skipped && vc1_engine_picture_type(p) == 1 && p.bitplane_present && p.pquant == 1);
  CHECK(vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)) && values[0] == 2 && values[5] == 2);
  // Sequences the engine does not take.
  vc1::SequenceHeader s2 = seq;
  CHECK(vc1_engine_accepts(s2));
  s2.interlace = true;
  CHECK(!vc1_engine_accepts(s2));
  s2 = seq;
  s2.multires = true;
  CHECK(!vc1_engine_accepts(s2));
  s2 = seq;
  s2.profile = vc1::kComplex;
  CHECK(!vc1_engine_accepts(s2));
  s2 = seq;
  s2.mb_width = 129;
  CHECK(!vc1_engine_accepts(s2));
  s2.mb_width = 128;
  CHECK(vc1_engine_accepts(s2));
  o.seq = nullptr;
  CHECK(!vc1_engine_picture(o, false, &p) && !vc1_bitplane_values(o, 3, 2, ArrayView<uint8_t>(values, 6)));
}

// The slice data of a picture with a frame unit and two slices (Advanced profile, emulation-prevention bytes in the headers), of a
// Simple/Main frame and of a skipped picture; and the refusals.
void test_vc1_slices() {
  DmaArena arena(16 * MiB);
  {
    vc1::SequenceHeader seq;
    seq.valid = true;
    seq.profile = vc1::kAdvanced;
    seq.mb_width = 4;
    seq.mb_height = 8;
    vc1::PictureHeader pic;
    pic.type = vc1::kPictureI;
    pic.pq = 9;
    const uint8_t frame[] = {0, 0, 1, 0x0D, 0xAA, 0x00, 0x00, 0x03, 0x01, 0x55, 0x66};
    const uint8_t slice1[] = {0, 0, 1, 0x0B, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x03, 0x02, 0x77};
    const uint8_t slice2[] = {0, 0, 1, 0x0B, 0x12, 0x34, 0x56};
    const ConstByteView units[3] = {ConstByteView(frame, sizeof frame), ConstByteView(slice1, sizeof slice1), ConstByteView(slice2, sizeof slice2)};
    vc1::UnitInfo info[3];
    info[0].start_row = 0;
    info[0].mb_bit_offset = 3 * 8 + 5;    // the byte 0x01 (stored at 4), bit 5
    info[1].start_row = 2;
    info[1].mb_bit_offset = 5 * 8 + 1;    // unescaped 00 00 00 00 00 02: the 0x02 (stored at 7)
    info[2].start_row = 5;
    info[2].mb_bit_offset = 11;           // no escapes
    vc1::OffloadPicture o;
    o.seq = &seq;
    o.pic = &pic;
    o.units = ArrayView<const ConstByteView>(units, 3);
    o.unit_info = ArrayView<const vc1::UnitInfo>(info, 3);
    List<ConstByteView> pieces(arena);
    List<Vc1Slice> slices(arena);
    CHECK(vc1_unit_payloads(o, &pieces) && pieces.count() == 3);
    CHECK(pieces[0].data() == frame + 4 && pieces[0].size() == sizeof frame - 4 && pieces[2].size() == 3);
    const uint32_t offsets[3] = {0, 7, 16};
    CHECK(vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 3), &slices) && slices.count() == 3);
    CHECK(slices[0].data_offset == 0 && slices[0].data_size == 7 && slices[0].vertical_position == 0 && slices[0].mb_bit_offset == 4 * 8 + 5);
    CHECK(slices[1].data_offset == 7 && slices[1].data_size == 9 && slices[1].vertical_position == 2 && slices[1].mb_bit_offset == 7 * 8 + 1);
    CHECK(slices[2].data_offset == 16 && slices[2].vertical_position == 5 && slices[2].mb_bit_offset == 11);
    // ...and the batch the builder makes of them: one BSD object per unit, each up to the next unit's row.
    Vc1DecodeJob job;
    CHECK(vc1_engine_picture(o, false, &job.picture));
    job.target.surface.address = 0x100000;
    job.target.surface.width = 64;
    job.target.surface.height = 128;
    MfxSurfaceLayout layout;
    CHECK(mfx_surface_layout(64, 128, &layout));
    job.target.surface.pitch = layout.pitch;
    job.target.surface.chroma_row = layout.luma_rows;
    job.target.bsd_mpc_row_store = 0x200000;
    job.target.deblocking_row_store = 0x210000;
    job.bitplane = 0x220000;
    Vc1SliceBuffer buffer;
    buffer.address = 0x300000;
    buffer.slices = slices.view();
    job.buffers = ArrayView<const Vc1SliceBuffer>(&buffer, 1);
    std::vector<uint32_t> space(512);
    uint32_t dwords = 0;
    CHECK(build_vc1_decode_batch(job, ArrayView<uint32_t>(space.data(), space.size()), &dwords) == MemStatus::Ok && dwords > 0);
    std::vector<uint32_t> words(space.begin(), space.begin() + dwords);
    Walk walk{words};
    size_t at = 0;
    uint32_t op = 0, len = 0;
    std::vector<uint32_t> rows;
    while (walk.next(&at, &op, &len))
      if (op == 0x7228) {
        rows.push_back(words[at + 3]);
        if (rows.size() == 2) CHECK(words[at + 1] == 9 - 7 && words[at + 2] == 7 + 7 && (words[at + 3] & 7) == 1);
      }
    CHECK(walk.ok && rows.size() == 3);
    if (rows.size() == 3) CHECK(rows[0] == (0u << 24 | 2u << 16 | 5u) && rows[1] == (2u << 24 | 5u << 16 | 1u) && rows[2] == (5u << 24 | 8u << 16 | 3u));
    // Refusals: rows out of order, the frame unit not at row 0, an offset beyond its unit, a missing start code, positions missing.
    info[2].start_row = 2;
    CHECK(!vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 3), &slices));
    info[2].start_row = 5;
    info[0].start_row = 1;
    CHECK(!vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 3), &slices));
    info[0].start_row = 0;
    info[2].mb_bit_offset = 3 * 8 + 1;
    CHECK(!vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 3), &slices));
    info[2].mb_bit_offset = 11;
    CHECK(!vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 2), &slices));
    o.unit_info = ArrayView<const vc1::UnitInfo>(info, 2);
    CHECK(!vc1_unit_payloads(o, &pieces));
    o.unit_info = ArrayView<const vc1::UnitInfo>(info, 3);
    const ConstByteView no_code[1] = {ConstByteView(frame + 1, sizeof frame - 1)};
    o.units = ArrayView<const ConstByteView>(no_code, 1);
    o.unit_info = ArrayView<const vc1::UnitInfo>(info, 1);
    CHECK(!vc1_unit_payloads(o, &pieces));
    o.units = ArrayView<const ConstByteView>();
    o.unit_info = ArrayView<const vc1::UnitInfo>();
    CHECK(!vc1_unit_payloads(o, &pieces));
    std::vector<ConstByteView> many(IntelGen6Vc1Decoder::kMaxUnits + 1, units[2]);
    std::vector<vc1::UnitInfo> many_info(many.size());
    o.units = ArrayView<const ConstByteView>(many.data(), many.size());
    o.unit_info = ArrayView<const vc1::UnitInfo>(many_info.data(), many_info.size());
    CHECK(!vc1_unit_payloads(o, &pieces));
    // Simple and Main profile: the frame as stored, the offset as the CPU decoder counted it (no escapes in these profiles).
    seq.profile = vc1::kMain;
    const ConstByteView raw[1] = {ConstByteView(slice1, sizeof slice1)};
    info[0].mb_bit_offset = 6 * 8 + 2;
    o.units = ArrayView<const ConstByteView>(raw, 1);
    o.unit_info = ArrayView<const vc1::UnitInfo>(info, 1);
    CHECK(vc1_unit_payloads(o, &pieces) && pieces.count() == 1 && pieces[0].data() == slice1 && pieces[0].size() == sizeof slice1);
    CHECK(vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 1), &slices) && slices[0].mb_bit_offset == 6 * 8 + 2);
    info[0].mb_bit_offset = sizeof slice1 * 8 + 1;
    CHECK(!vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 1), &slices));
    // A skipped picture: its frame alone, pointed at its end (no positions needed).
    pic.type = vc1::kPictureP;
    pic.skipped = true;
    o.unit_info = ArrayView<const vc1::UnitInfo>();
    CHECK(vc1_unit_payloads(o, &pieces) && pieces.count() == 1);
    CHECK(vc1_unit_slices(o, pieces.view(), ArrayView<const uint32_t>(offsets, 1), &slices) && slices[0].mb_bit_offset == sizeof slice1 * 8 &&
          slices[0].vertical_position == 0);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

// VC-1 on an engine that fails, memory that runs out and damaged input.
void test_vc1_failures() {
  Vc1Stream stream;
  if (!load_vc1("adv_ipb", &stream)) return;
  DmaArena arena(256 * MiB);
  {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    IntelGen6Vc1Decoder session(arena, engine, vc1_config(stream));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (size_t k = 0; k < stream.packets.size(); ++k) {
      if (k == 1) engine.hang_runs = 1;
      if (k == 2) engine.fail_runs = 1;
      CHECK(feed(session, ConstByteView(stream.packets[k].data(), stream.packets[k].size()), pts, &out) == SubmitResult::Accepted);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(session.statistics().errors >= 2 && session.engine_stream());
    bool grey = false;
    for (const Output& o : out) grey |= o.pts == 1000 && o.row0 == 128;
    CHECK(grey);
    engine.new_generation();
    CHECK(feed(session, ConstByteView(stream.packets[0].data(), stream.packets[0].size()), pts, &out) == SubmitResult::Invalid);
    CHECK(clean(engine));
  }
  // No memory at the sequence header: the stream stays on the CPU decoder and decodes there.
  {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    engine.fail_allocations_after = 0;
    IntelGen6Vc1Decoder session(arena, engine, vc1_config(stream));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (const std::vector<uint8_t>& p : stream.packets) {
      (void)feed(session, ConstByteView(p.data(), p.size()), pts, &out);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(!session.engine_stream() && session.pictures_decoded() == 0 && engine.runs == 0 && !out.empty());
  }
  // Memory that runs out at every later allocation (surfaces, slice data, the batch): pictures greyed, nothing leaks.
  for (int after = 1; after < 12; ++after) {
    FakeIntelGen6Mfx engine(arena);
    MfxModel model(engine);
    engine.fail_allocations_after = after;
    IntelGen6Vc1Decoder session(arena, engine, vc1_config(stream));
    CHECK(session.prepare());
    std::vector<Output> out;
    int64_t pts = 0;
    for (const std::vector<uint8_t>& p : stream.packets) {
      (void)feed(session, ConstByteView(p.data(), p.size()), pts, &out);
      pts += 1000;
    }
    session.flush();
    drain(session, &out);
    CHECK(clean(engine));
  }
  // Truncated and bit-flipped packets: every batch stays inside the live buffers.
  for (const char* name : {"adv_ipb", "sm_ipb", "adv_mix_a"}) {
    Vc1Stream s;
    if (!load_vc1(name, &s)) continue;
    for (uint32_t seed = 1; seed <= 6; ++seed) {
      FakeIntelGen6Mfx engine(arena);
      MfxModel model(engine);
      IntelGen6Vc1Decoder session(arena, engine, vc1_config(s));
      CHECK(session.prepare());
      std::vector<Output> out;
      int64_t pts = 0;
      uint32_t state = seed * 2654435761u;
      for (size_t k = 0; k < s.packets.size(); ++k) {
        std::vector<uint8_t> p = s.packets[k];
        state = state * 1664525u + 1013904223u;
        if (k > 0 && (state >> 28) < 6 && !p.empty()) {
          if (seed & 1) p.resize(p.size() * ((state >> 8) % 100) / 100);
          else for (int f = 0; f < 4; ++f) { state = state * 1664525u + 1013904223u; p[(state >> 8) % p.size()] ^= static_cast<uint8_t>(1u << (state % 8)); }
        }
        (void)feed(session, ConstByteView(p.data(), p.size()), pts, &out);
        pts += 1000;
      }
      session.flush();
      drain(session, &out);
      CHECK(clean(engine));
    }
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// ---------------------------------------------------------------- the codec device

void test_codec_device() {
  DmaArena arena(64 * MiB);
  FakeIntelGen6Mfx engine(arena);
  {
    IntelGen6VideoCodec codec(arena, engine, PciAddress{0, 2, 0});
    const VideoCodecInfo& info = codec.info();
    CHECK(info.hardware_engine && info.accelerated);
    CHECK(info.decode_codecs == (codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1)));
    CHECK(info.encode_codecs == codec_mask(VideoCodec::H264) && info.accelerated_encode_codecs == codec_mask(VideoCodec::H264));
    CHECK(info.max_width == 2048 && info.max_height == 2048);
    CHECK(codec.initialize());
    PciAddress where{};
    CHECK(codec.gpu_location(&where) && where.device == 2 && where.function == 0);
    UniquePointer<IVideoDecoder> h264 = codec.create_decoder(config_for(VideoCodec::H264));
    CHECK(h264 && h264->codec() == VideoCodec::H264);
    UniquePointer<IVideoDecoder> mpeg2 = codec.create_decoder(config_for(VideoCodec::Mpeg2));
    CHECK(mpeg2 && mpeg2->codec() == VideoCodec::Mpeg2);
    UniquePointer<IVideoDecoder> vc1 = codec.create_decoder(config_for(VideoCodec::Vc1));
    CHECK(vc1 && vc1->codec() == VideoCodec::Vc1);
    DecoderConfig bad_vc1 = config_for(VideoCodec::Vc1);   // a Simple/Main sequence header the CPU decoder refuses (no size)
    const uint8_t struct_c[4] = {0x40, 0x00, 0x00, 0x01};
    bad_vc1.codec_config = ConstByteView(struct_c, 4);
    CHECK(!codec.create_decoder(bad_vc1));
    CHECK(!codec.create_decoder(config_for(VideoCodec::Hevc)));
    DecoderConfig big = config_for(VideoCodec::H264);
    big.width = 4096;
    big.height = 2160;
    CHECK(!codec.create_decoder(big));
    DecoderConfig bad_avcc = config_for(VideoCodec::H264);
    const uint8_t junk[4] = {7, 7, 7, 7};
    bad_avcc.codec_config = ConstByteView(junk, 4);
    CHECK(!codec.create_decoder(bad_avcc));
    DecoderConfig mpeg2_config = config_for(VideoCodec::Mpeg2);
    mpeg2_config.codec_config = ConstByteView(junk, 4);
    CHECK(!codec.create_decoder(mpeg2_config));
    EncoderConfig ec;   // MJPEG: not an encode codec of this engine
    CHECK(!codec.create_encoder(ec));
    ec.codec = VideoCodec::H264;
    ec.width = 64;
    ec.height = 48;
    UniquePointer<IVideoEncoder> h264_encoder = codec.create_encoder(ec);
    CHECK(h264_encoder && h264_encoder->codec() == VideoCodec::H264);
    ec.width = 4096;
    CHECK(!codec.create_encoder(ec));
    // No engine: no sessions.
    engine.set_usable(false);
    CHECK(!codec.initialize());
    CHECK(!codec.create_decoder(config_for(VideoCodec::H264)));
    engine.set_usable(true);
    // No memory for the session object.
    arena.fail_after(0);
    CHECK(!codec.create_decoder(config_for(VideoCodec::H264)));
    arena.clear_failures();
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// ---------------------------------------------------------------- the buffers

void test_buffers() {
  DmaArena arena(256 * MiB);
  {
    FakeIntelGen6Mfx engine(arena);
    IntelGen6VideoBuffers b(engine, arena);
    MfxSurface s;
    CHECK(!b.surface(0, &s));                       // nothing open
    CHECK(!b.open(MfxCodec::Avc, 0, 10));           // sizes the engine does not take
    CHECK(!b.open(MfxCodec::Avc, 129, 10));
    CHECK(b.open(MfxCodec::Avc, 10, 8));
    CHECK(b.surface(0, &s) && s.address == b.surface_address(0) && b.direct_mv(0) != 0);
    CHECK(!b.surface(IntelGen6VideoBuffers::kSlots, &s));
    MfxDecodeTarget t;
    CHECK(b.target(0, &t) && t.surface.address == s.address && t.intra_row_store != 0 && t.mpr_row_store != 0);
    // Upload: each piece at a page with its address, zero padding behind the last.
    const uint8_t a[5] = {1, 2, 3, 4, 5}, c[3] = {9, 8, 7};
    const ConstByteView pieces[2] = {ConstByteView(a, 5), ConstByteView(c, 3)};
    uint64_t addresses[2] = {};
    uint32_t offsets[2] = {};
    CHECK(b.upload(ArrayView<const ConstByteView>(pieces, 2), true, ArrayView<uint64_t>(addresses, 2), ArrayView<uint32_t>(offsets, 2)));
    CHECK(addresses[1] == addresses[0] + 4096 && offsets[0] == 0 && offsets[1] == 0);
    ByteView first = engine.bytes(addresses[0], 4096, "test");
    CHECK(first.size() == 4096 && first[0] == 1 && first[4] == 5 && first[5] == 0 && first[4095] == 0);
    ByteView second = engine.bytes(addresses[1], 3 + 64, "test");
    CHECK(second.size() == 67 && second[0] == 9 && second[66] == 0);
    CHECK(b.upload(ArrayView<const ConstByteView>(pieces, 2), false, ArrayView<uint64_t>(addresses, 2), ArrayView<uint32_t>(offsets, 2)));
    CHECK(addresses[0] == addresses[1] && offsets[0] == 0 && offsets[1] == 5);
    CHECK(!b.upload(ArrayView<const ConstByteView>(pieces, 2), true, ArrayView<uint64_t>(addresses, 1), ArrayView<uint32_t>(offsets, 2)));
    // Read back: luma rows and the chroma pairs (NV12 to I420), a field takes every second row.
    CHECK(b.surface(1, &s));
    ByteView surface = engine.rest(s.address);
    const MfxSurfaceLayout& layout = b.layout();
    for (uint32_t y = 0; y < layout.luma_rows + 64; ++y) {
      uint8_t row[160];
      for (uint32_t x = 0; x < 160; ++x) row[x] = static_cast<uint8_t>(x + y);
      CHECK(write_y_tiled(surface, layout.pitch, engine.swizzle, 0, y, ConstByteView(row, 160)));
    }
    std::vector<uint8_t> y_plane(160 * 128), u(80 * 64), v(80 * 64);
    Gen6PlanarTarget pt;
    pt.plane[0] = ByteView(y_plane.data(), y_plane.size());
    pt.plane[1] = ByteView(u.data(), u.size());
    pt.plane[2] = ByteView(v.data(), v.size());
    pt.stride[0] = 160;
    pt.stride[1] = pt.stride[2] = 80;
    pt.width = 160;
    pt.height = 128;
    CHECK(b.read_back(1, pt));
    CHECK(y_plane[0] == 0 && y_plane[161] == 2 && y_plane[160 * 127 + 159] == static_cast<uint8_t>(159 + 127));
    // Chroma starts at the luma's aligned height: row y_offset + k holds U V pairs.
    const uint32_t cy = layout.luma_rows;
    CHECK(u[0] == static_cast<uint8_t>(cy) && v[0] == static_cast<uint8_t>(1 + cy) && u[1] == static_cast<uint8_t>(2 + cy));
    Gen6PlanarTarget small = pt;
    small.plane[0] = ByteView(y_plane.data(), 100);
    CHECK(!b.read_back(1, small));
    CHECK(!b.read_back(5, pt));   // no surface there
    b.grey(1);
    CHECK(b.read_back(1, pt) && y_plane[0] == 128 && y_plane[160 * 127] == 128 && u[0] == 128 && v[80 * 63 + 79] == 128);
    // Batches grow.
    ArrayView<uint32_t> w = b.batch(64);
    CHECK(w.size() >= 64);
    ArrayView<uint32_t> big = b.batch(100000);
    CHECK(big.size() >= 100000);
    // A new size frees the old surfaces.
    const size_t live = engine.live();
    CHECK(b.open(MfxCodec::Mpeg2, 20, 15));
    CHECK(!b.has_surface(0) && engine.live() < live);
    // Out of memory while opening: nothing open.
    engine.fail_allocations_after = 1;
    CHECK(!b.open(MfxCodec::Avc, 40, 30) && !b.is_open());
    engine.fail_allocations_after = -1;
    b.close();
    CHECK(!b.is_open());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_y_tiling();
  test_buffers();
  test_codec_device();
  printf("H.264 against the CPU decoder\n");
  for (const char* name : {"h264_cavlc.h264", "h264_bframes.h264", "h264_cqm.h264", "h264_intra.h264", "h264_ltr.h264", "h264_fields_cavlc.h264",
                           "h264_fields_mmco.h264", "h264_mbaff_cavlc.h264", "h264_mbaff_cabac.h264", "h264_paff_mbaff_cabac.h264",
                           "h264_picaff_cabac.h264", "h264_mono_cavlc.h264", "h264_mono_cabac.h264", "h264_pcm_cabac.h264",
                           "h264_dxva_gaps.h264", "h264_dxva_pyramid.h264", "h264_dxva_poc1.h264", "h264_dxva_poc2.h264"}) {
    compare_h264(name);
  }
  test_h264_out_of_memory();
  test_h264_engine_failures();
  test_h264_damaged();
  printf("MPEG-2\n");
  for (const char* name : {"mpeg2_intra.m2v", "mpeg2_ipp.m2v", "mpeg2_ibp.m2v", "mpeg2_matrix.m2v", "mpeg2_oddsize.m2v", "mpeg2_syn_frames.m2v"}) {
    compare_mpeg2(name, true);
  }
  for (const char* name : {"mpeg2_syn_fields.m2v", "mpeg2_syn_fields_bff.m2v"}) compare_mpeg2(name, false);
  test_mpeg2_failures();
  printf("VC-1\n");
  test_vc1_translation();
  test_vc1_slices();
  for (const char* name : {"simple_intra", "sp_ipp", "sm_intra", "sm_intra_lf", "sm_intra_nu", "sm_intra_q", "sm_ipp", "sm_ipp_nu", "sm_ipp_q",
                           "sm_ipb", "sm_ipb_f", "main_rr_ipp", "main_rr_ipb", "adv_intra", "adv_intra_lf", "adv_intra_odd", "adv_ipp",
                           "adv_ipp_odd", "adv_ipb", "adv_skip", "adv_mix_a", "adv_mix_b", "adv_mix_odd", "adv_fr_i", "adv_fr_p", "adv_fr_b",
                           "adv_fr_slices", "adv_fr_narrow", "adv_fi_ipp", "adv_il_ipb", "adv_rmap_p"}) {
    compare_vc1(name);
  }
  printf("  engine streams %d, CPU streams %d; skipped %d, several units %d, bit planes %d, B %d, direct-mode reads %d, escaped offsets %d\n",
         g_vc1.engine_streams, g_vc1.cpu_streams, g_vc1.skipped, g_vc1.multi_unit, g_vc1.bitplanes, g_vc1.b, g_vc1.dmv_reads, g_vc1.escaped);
  // (no progressive test stream has slices or an emulation-prevention byte before a first macroblock: test_vc1_slices covers them)
  CHECK(g_vc1.engine_streams > 0 && g_vc1.cpu_streams > 0 && g_vc1.skipped > 0 && g_vc1.bitplanes > 0 && g_vc1.b > 0 && g_vc1.dmv_reads > 0);
  test_vc1_failures();
  if (g_failed) {
    printf("IntelGen6VideoTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6VideoTest: all passed\n");
  return 0;
}
