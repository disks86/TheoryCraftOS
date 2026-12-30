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

// Host tests only: a stand-in for the NVDEC firmware's HEVC decoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook),
// written from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.4, the C5B0 method table, nvdec_hevc_pic_s (with its v1 and v3 parts) and
// nvdec_status_s, with the offsets typed here by hand from those tables (it includes none of the unit's NVDEC headers), and from the conventions the
// status file lists ("NVDEC HEVC details").
//
// The reference is the CPU decoder twice: once with a recording offload (HevcRecorder: every picture in decoding order, with its parameter sets, its
// first slice header, its order count, the pictures kept as references and the current sets by order count, and its slice NAL units; it decodes
// nothing), and once on its own, whose output frames (cropped, I420) give each picture's samples by its timestamp.
//
// On EXECUTE with AWAKEN (application HEVC) it checks, against the next recorded picture:
// - SET_CONTROL_PARAMS (codec 7, GPTIMER_ON, ERR_CONCEAL_ON, ERROR_FRM_IDX 0) and that every buffer a method names lies inside a live DMA allocation of
//   its size;
// - every field of nvdec_hevc_pic_s it can derive from the recorded picture: the SPS and PPS fields, the strides, the references by engine index
//   (num_ref_frames, longtermflag, RefDiffPicOrderCnts: each reference at exactly one index, no index twice, the current index none of theirs), the
//   initial reference lists (RefPicListTemp0/1 repeated to 16), the IDR and IRAP flags, the DXVA fields, the buffer partitions, zero elsewhere;
// - the data: each slice NAL unit behind 00 00 01, one offset per unit and one for the end, stream_len;
// - the scaling factors and the tile table in the documented layouts, the co-located motion buffer (16 regions of colMvBuffersize), the filter
//   buffer with its partitions and the SAO method pointing at its SAO partition;
// - the references by their content: the surface of each reference's index holds that picture (the samples of the CPU decoder's frame of it);
// then "decodes": the picture's frame as NV12 into the surface of curr_pic_idx (at the conformance window's offset), and nvdec_status_s.
//
// This does not show that the real engine decodes: the setup it checks is what the document says the engine is given, completed by the choices the
// status file lists.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/VideoCodec/Software/H265Core.hpp"

namespace drivertest {

// One picture of the stream as the engine must be told of it.
struct HevcRefPicture {
  hardware::h265::Sps sps;
  hardware::h265::Pps pps;
  hardware::h265::SliceHeader first;
  int poc = 0;
  std::vector<std::pair<int, bool>> refs;   // order count, long-term: the pictures kept as references
  std::vector<int> before, after, lt;       // the current sets, by order count
  std::vector<std::vector<uint8_t>> nals;
  int64_t pts = 0;
  // The CPU decoder's output frame of the picture (cropped): Y, U, V; empty when it was not given out.
  std::vector<uint8_t> plane[3];
  uint32_t width = 0, height = 0;
};

// The recording offload: the CPU decoder hands every picture over; nothing is decoded (the pictures stay grey, which nothing looks at).
class HevcRecorder final : public hardware::h265::IOffload {
 public:
  std::vector<HevcRefPicture> pictures;
  bool accepts(const hardware::h265::Sps&, const hardware::h265::Pps&) override { return true; }
  bool decode_picture(const hardware::h265::OffloadPicture& o) override {
    HevcRefPicture r;
    r.sps = *o.sps;
    r.pps = *o.pps;
    r.first = *o.first;
    r.poc = o.poc;
    for (uint32_t k = 0; k < o.ref_count; ++k) r.refs.push_back({o.refs[k].poc, o.refs[k].is_long});
    for (uint32_t i = 0; i < o.st_before_count; ++i) r.before.push_back(o.refs[o.st_before[i]].poc);
    for (uint32_t i = 0; i < o.st_after_count; ++i) r.after.push_back(o.refs[o.st_after[i]].poc);
    for (uint32_t i = 0; i < o.lt_count; ++i) r.lt.push_back(o.refs[o.lt_curr[i]].poc);
    for (const ConstByteView& n : o.slices) r.nals.emplace_back(n.data(), n.data() + n.size());
    pictures.push_back(std::move(r));
    return false;
  }
};

class FakeNvTegraHevc {
 public:
  static constexpr uint32_t kClass = 0xF0;
  // Offsets from Tegra.VideoEngines.md section 3 (class C5B0), typed by hand.
  static constexpr uint32_t kApplicationId = 0x200, kExecute = 0x300, kControlParams = 0x400, kSetup = 0x404, kInBuf = 0x408, kPictureIndex = 0x40c,
                            kSliceOffsets = 0x410, kColoc = 0x414, kStatus = 0x424, kLuma0 = 0x430, kChroma0 = 0x474, kScaling = 0x580, kTiles = 0x584,
                            kFilter = 0x588, kSao = 0x58c;
  static constexpr uint32_t kSetupBytes = 276;

  FakeNvTegraHevc(FakeNvTegraHost1x& host1x, DmaArena& arena) : arena_(arena) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  const std::vector<HevcRefPicture>* reference = nullptr;
  uint32_t error_status = 0;   // written into error_status (and mbs_in_error = 1) of every picture
  bool skip_checks = false;    // decode grey without comparing (a stream the reference cannot predict)

  std::vector<std::string> violations;
  uint32_t executes = 0;
  uint32_t references_checked = 0, long_term_seen = 0, tiled = 0, scaled = 0;
  std::vector<uint32_t> picture_indices;

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
    uint32_t next = 0;
  };

  void violation(uint32_t ch, const std::string& what) { violations.push_back("ch" + std::to_string(ch) + " picture " + std::to_string(channels_[ch].next) + ": " + what); }

  uint64_t address(uint32_t ch, uint32_t method) {
    Channel& c = channels_[ch];
    auto it = c.methods.find(method);
    return it == c.methods.end() ? 0 : uint64_t{it->second} << 8;
  }
  uint8_t* buffer(uint32_t ch, uint32_t method, uint64_t bytes, const char* what) {
    Channel& c = channels_[ch];
    if (!c.methods.count(method)) {
      violation(ch, std::string("no ") + what);
      return nullptr;
    }
    const uint64_t a = address(ch, method);
    if (!arena_.device_range_ok(a, bytes ? bytes : 1)) {
      violation(ch, std::string(what) + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(a);
  }
  static uint32_t le(const uint8_t* p, uint32_t offset, uint32_t bytes) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint32_t(p[offset + i]) << (8 * i);
    return v;
  }
  // Bits hi:lo of the 32-bit word at `offset` (the document's notation).
  static uint32_t bits(const uint8_t* p, uint32_t offset, uint32_t hi, uint32_t lo) {
    const uint32_t w = le(p, offset, 4);
    return (w >> lo) & (hi - lo == 31 ? 0xFFFFFFFFu : ((1u << (hi - lo + 1)) - 1));
  }

  void method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    if (cls != kClass) return;
    Channel& c = channels_[ch];
    if (offset == 0x10) {
      c.pending = value << 2;
    } else if (offset == 0x11) {
      if (c.pending == ~0u) {
        violation(ch, "METHOD_DATA without METHOD_OFFSET");
        return;
      }
      c.methods[c.pending] = value;
      if (c.pending == kExecute) {
        if (!(value & (1u << 8))) violation(ch, "EXECUTE without AWAKEN");
        execute(ch);
        c.methods.clear();
      }
    }
  }

  // The column widths and row heights (H.265 6.5.1), as the fake derives them.
  static void tile_grid(const hardware::h265::Sps& s, const hardware::h265::Pps& p, std::vector<int>* w, std::vector<int>* h) {
    const int cols = p.tiles_enabled ? p.num_tile_cols : 1, rows = p.tiles_enabled ? p.num_tile_rows : 1;
    w->clear();
    h->clear();
    int used = 0;
    for (int i = 0; i < cols; ++i) {
      const int v = (!p.tiles_enabled || p.uniform_spacing) ? ((i + 1) * s.pic_w_ctb) / cols - (i * s.pic_w_ctb) / cols
                                                            : (i == cols - 1 ? s.pic_w_ctb - used : p.col_width_minus1[i] + 1);
      used += v;
      w->push_back(v);
    }
    used = 0;
    for (int j = 0; j < rows; ++j) {
      const int v = (!p.tiles_enabled || p.uniform_spacing) ? ((j + 1) * s.pic_h_ctb) / rows - (j * s.pic_h_ctb) / rows
                                                            : (j == rows - 1 ? s.pic_h_ctb - used : p.row_height_minus1[j] + 1);
      used += v;
      h->push_back(v);
    }
  }

  void execute(uint32_t ch) {
    Channel& c = channels_[ch];
    ++executes;
    picture_indices.push_back(c.methods.count(kPictureIndex) ? c.methods[kPictureIndex] : ~0u);
    if (c.methods[kApplicationId] != 7) violation(ch, "SET_APPLICATION_ID not HEVC");
    const uint32_t control = c.methods[kControlParams];
    if ((control & 0xF) != 7 || !(control & (1u << 4)) || !(control & (1u << 6)) || ((control >> 7) & 0x3F) != 0)
      violation(ch, "SET_CONTROL_PARAMS " + std::to_string(control));
    const uint8_t* s = buffer(ch, kSetup, kSetupBytes, "picture setup");
    if (!s) return;
    const HevcRefPicture* r = nullptr;
    if (!skip_checks) {
      if (!reference || c.next >= reference->size()) {
        violation(ch, "more pictures than the reference decoder made");
        return;
      }
      r = &(*reference)[c.next];
    }
    const uint32_t width = le(s, 0x58, 2), height = le(s, 0x5a, 2), pitch = le(s, 0x44, 4);
    if (width == 0 || height == 0 || width > 4096 || height > 4096 || pitch % 256 || pitch < width || le(s, 0x48, 4) != pitch) {
      violation(ch, "picture size or stride");
      return;
    }
    // The unit's surfaces: rows rounded to 64, chroma behind the luma.
    const uint32_t rows = (height + 63) / 64 * 64;
    const uint64_t luma_bytes = uint64_t{pitch} * rows, surface_bytes = luma_bytes + luma_bytes / 2;
    if (r) check_setup(ch, s, *r);
    // The data
    const uint32_t stream_len = le(s, 0x30, 4);
    const uint8_t* data = buffer(ch, kInBuf, stream_len, "picture data");
    const uint32_t count = r ? uint32_t(r->nals.size()) : 1;
    const uint8_t* offsets = buffer(ch, kSliceOffsets, uint64_t{count + 1} * 4, "slice offsets");
    if (!data || !offsets) return;
    if (r) check_data(ch, offsets, data, stream_len, *r);
    // The buffers
    const uint32_t col_size = le(s, 0x4c, 4) * 256;
    const uint64_t col_need = (uint64_t{(width + 63) / 64} * 4) * ((height + 63) / 64 * 4) * 16;
    if (col_size < col_need) violation(ch, "colMvBuffersize smaller than the unit's size");
    if (!buffer(ch, kColoc, uint64_t{col_size} * 16, "co-located motion buffer")) return;
    const uint8_t* ext = s + 0xdc;
    const uint32_t part_units = (width + 63) / 64 * 64;   // 16 KiB per 64-sample column, in 256-byte units
    const uint32_t sao = le(s, 0x50, 4), bsd = le(s, 0x54, 4), flt_above = le(ext, 0x14, 4), sao_above = le(ext, 0x18, 4), edge = le(s, 0x104, 4);
    if (sao != part_units || bsd != 2 * part_units || flt_above != 3 * part_units || sao_above != 4 * part_units || edge != 5 * part_units)
      violation(ch, "filter buffer partitions");
    const uint8_t* filter = buffer(ch, kFilter, uint64_t{part_units} * 256 * 6, "filter buffer");
    if (!filter) return;
    if (address(ch, kSao) != address(ch, kFilter) + uint64_t{sao} * 256) violation(ch, "SAO buffer not the filter buffer's SAO partition");
    const uint8_t* scaling = buffer(ch, kScaling, 1000, "scaling list");
    const uint8_t* tiles = buffer(ch, kTiles, 1760, "tile sizes");
    if (!scaling || !tiles) return;
    if (r) check_tables(ch, scaling, tiles, *r);
    // Surfaces
    uint8_t* luma[16] = {};
    for (uint32_t i = 0; i < 16; ++i) {
      if (!c.methods.count(kLuma0 + 4 * i) || !c.methods.count(kChroma0 + 4 * i)) {
        violation(ch, "surface " + std::to_string(i) + " not given");
        return;
      }
      const uint64_t l = address(ch, kLuma0 + 4 * i), chroma = address(ch, kChroma0 + 4 * i);
      if (chroma != l + luma_bytes) violation(ch, "chroma of surface " + std::to_string(i) + " not behind its luma");
      if (!arena_.device_range_ok(l, surface_bytes)) {
        violation(ch, "surface " + std::to_string(i) + " outside device memory");
        return;
      }
      luma[i] = reinterpret_cast<uint8_t*>(l);
    }
    const uint32_t current = s[0xb6];
    if (current >= 16) {
      violation(ch, "curr_pic_idx");
      return;
    }
    if (r) check_references(ch, s, luma, pitch, rows, current, *r);
    // "Decode": the picture's frame into the current surface (grey without one).
    uint8_t* out = luma[current];
    if (r && !r->plane[0].empty()) {
      const uint32_t x0 = uint32_t(r->sps.crop_l), y0 = uint32_t(r->sps.crop_t);
      for (uint32_t y = 0; y < r->height; ++y) memcpy(out + uint64_t{y + y0} * pitch + x0, r->plane[0].data() + uint64_t{y} * r->width, r->width);
      const uint32_t cw = (r->width + 1) / 2, chh = (r->height + 1) / 2;
      for (uint32_t y = 0; y < chh; ++y) {
        uint8_t* line = out + luma_bytes + uint64_t{y + y0 / 2} * pitch + x0;
        for (uint32_t x = 0; x < cw; ++x) {
          line[2 * x] = r->plane[1][uint64_t{y} * cw + x];
          line[2 * x + 1] = r->plane[2][uint64_t{y} * cw + x];
        }
      }
    } else {
      memset(out, 0x80, surface_bytes);
    }
    uint8_t* status = buffer(ch, kStatus, 56, "status");
    if (status) {
      const uint32_t ctbs = ((width + 15) / 16) * ((height + 15) / 16);
      const uint32_t words[4] = {error_status ? ctbs - 1 : ctbs, error_status ? 1u : 0u, 1000, error_status};
      memcpy(status, words, sizeof(words));
    }
    ++c.next;
  }

  // Whether an NV12 surface holds the samples of a picture's frame.
  static bool holds(const uint8_t* surface, uint32_t pitch, uint32_t rows, const HevcRefPicture& p) {
    if (p.plane[0].empty()) return true;   // (not given out: nothing to compare)
    const uint32_t x0 = uint32_t(p.sps.crop_l), y0 = uint32_t(p.sps.crop_t);
    for (uint32_t y = 0; y < p.height; ++y)
      if (memcmp(surface + uint64_t{y + y0} * pitch + x0, p.plane[0].data() + uint64_t{y} * p.width, p.width) != 0) return false;
    const uint8_t* chroma = surface + uint64_t{pitch} * rows;
    const uint32_t cw = (p.width + 1) / 2, chh = (p.height + 1) / 2;
    for (uint32_t y = 0; y < chh; ++y)
      for (uint32_t x = 0; x < cw; ++x)
        if (chroma[uint64_t{y + y0 / 2} * pitch + x0 + 2 * x] != p.plane[1][uint64_t{y} * cw + x] ||
            chroma[uint64_t{y + y0 / 2} * pitch + x0 + 2 * x + 1] != p.plane[2][uint64_t{y} * cw + x])
          return false;
    return true;
  }

  void check_data(uint32_t ch, const uint8_t* offsets, const uint8_t* data, uint32_t stream_len, const HevcRefPicture& r) {
    uint32_t want_at = 0;
    for (uint32_t i = 0; i < r.nals.size(); ++i) {
      const uint32_t at = le(offsets, i * 4, 4);
      const std::vector<uint8_t>& nal = r.nals[i];
      if (at != want_at || uint64_t{at} + 3 + nal.size() > stream_len || data[at] != 0 || data[at + 1] != 0 || data[at + 2] != 1 ||
          memcmp(data + at + 3, nal.data(), nal.size()) != 0) {
        violation(ch, "slice NAL unit " + std::to_string(i) + " not the stream's behind a start code");
        return;
      }
      want_at += 3 + uint32_t(nal.size());
    }
    if (le(offsets, uint32_t(r.nals.size()) * 4, 4) != want_at) violation(ch, "end offset");
    if (stream_len != want_at) violation(ch, "stream_len");
  }

  void check_tables(uint32_t ch, const uint8_t* scaling, const uint8_t* tiles, const HevcRefPicture& r) {
    const hardware::h265::ScalingList& l = r.pps.scaling_list_present ? r.pps.scaling : r.sps.scaling;
    bool same = true;
    for (int m = 0; m < 6; ++m) {
      same &= memcmp(scaling + m * 16, l.list[0][m], 16) == 0;
      same &= memcmp(scaling + 96 + m * 64, l.list[1][m], 64) == 0;
      same &= memcmp(scaling + 480 + m * 64, l.list[2][m], 64) == 0;
      same &= scaling[992 + m] == l.dc[2][m];
    }
    same &= memcmp(scaling + 864, l.list[3][0], 64) == 0 && memcmp(scaling + 928, l.list[3][3], 64) == 0;
    same &= scaling[998] == l.dc[3][0] && scaling[999] == l.dc[3][3];
    if (!same) violation(ch, "scaling list");
    if (r.sps.scaling_list_enabled) ++scaled;
    std::vector<int> w, h;
    tile_grid(r.sps, r.pps, &w, &h);
    uint32_t at = 0;
    bool tiles_ok = true;
    for (size_t j = 0; j < h.size(); ++j)
      for (size_t i = 0; i < w.size(); ++i) {
        tiles_ok &= le(tiles, at, 2) == uint32_t(w[i]) && le(tiles, at + 2, 2) == uint32_t(h[j]);
        at += 4;
      }
    for (; at < 1760; ++at) tiles_ok &= tiles[at] == 0;
    if (!tiles_ok) violation(ch, "tile sizes");
    if (r.pps.tiles_enabled) ++tiled;
  }

  void check_references(uint32_t ch, const uint8_t* s, uint8_t* const* luma, uint32_t pitch, uint32_t rows, uint32_t current, const HevcRefPicture& r) {
    const uint32_t long_term = le(s, 0x72, 2);
    if (s[0x70] != r.refs.size()) violation(ch, "num_ref_frames " + std::to_string(s[0x70]) + " not " + std::to_string(r.refs.size()));
    // Each reference at the one index whose order count difference is its own (no two references share a difference: their order counts differ).
    std::map<int, uint32_t> index_of;
    bool used[16] = {};
    for (const std::pair<int, bool>& ref : r.refs) {
      const int diff = r.poc - ref.first;
      int found = -1;
      for (uint32_t i = 0; i < 16; ++i) {
        if (int16_t(le(s, 0x94 + 2 * i, 2)) == diff && !used[i] && i != current) {
          found = int(i);
          break;
        }
      }
      if (found < 0) {
        violation(ch, "no index for the reference of order count " + std::to_string(ref.first));
        continue;
      }
      used[found] = true;
      index_of[ref.first] = uint32_t(found);
      if (((long_term >> (15 - found)) & 1) != uint32_t(ref.second)) violation(ch, "longtermflag of index " + std::to_string(found));
      long_term_seen += ref.second;
      // The surface holds the picture: the most recent recorded picture of that order count before this one.
      const HevcRefPicture* p = nullptr;
      for (const HevcRefPicture* q = &r; q != reference->data();) {
        --q;
        if (q->poc == ref.first) {
          p = q;
          break;
        }
      }
      if (p && !holds(luma[found], pitch, rows, *p)) violation(ch, "surface " + std::to_string(found) + " does not hold the picture of order count " + std::to_string(ref.first));
      ++references_checked;
    }
    for (uint32_t i = 0; i < 16; ++i) {
      if (used[i]) continue;
      if (le(s, 0x94 + 2 * i, 2) != 0) violation(ch, "RefDiffPicOrderCnts of an unused index");
      if ((long_term >> (15 - i)) & 1) violation(ch, "longtermflag of an unused index");
      if (luma[i] != luma[current]) violation(ch, "index " + std::to_string(i) + " holds no picture but names another surface");
    }
    for (uint32_t i = 0; i < 16; ++i)
      if (used[i] && luma[i] == luma[current]) violation(ch, "a reference shares the current picture's surface");
    // RefPicListTemp0/1 repeated to 16 entries.
    std::vector<uint32_t> l0, l1;
    for (int poc : r.before) l0.push_back(index_of[poc]);
    for (int poc : r.after) l0.push_back(index_of[poc]);
    for (int poc : r.lt) l0.push_back(index_of[poc]);
    for (int poc : r.after) l1.push_back(index_of[poc]);
    for (int poc : r.before) l1.push_back(index_of[poc]);
    for (int poc : r.lt) l1.push_back(index_of[poc]);
    for (uint32_t i = 0; i < 16; ++i) {
      const uint32_t w0 = l0.empty() ? 0 : l0[i % l0.size()], w1 = l1.empty() ? 0 : l1[i % l1.size()];
      if (s[0x74 + i] != w0 || s[0x84 + i] != w1) {
        violation(ch, "initreflistidx entry " + std::to_string(i));
        break;
      }
    }
  }

  void check_setup(uint32_t ch, const uint8_t* s, const HevcRefPicture& r) {
    using namespace hardware::h265;
    const Sps& q = r.sps;
    const Pps& p = r.pps;
    auto expect = [&](const char* name, uint32_t got, uint32_t want) {
      if (got != want) violation(ch, std::string(name) + " " + std::to_string(got) + " not " + std::to_string(want));
    };
    for (uint32_t o = 0; o < 0x30; ++o)
      if (s[o]) {
        violation(ch, "keys or initialization vector not zero");
        break;
      }
    expect("enable_encryption", le(s, 0x34, 4), 0);
    expect("encryption, histogram and substream bits", le(s, 0x38, 4), 0);
    expect("gptimer_timeout_value", le(s, 0x3c, 4), 0);
    expect("tileformat/gob_height", s[0x40], 0);
    expect("sw_start_code_e", s[0x41], 1);
    expect("disp_output_mode", s[0x42], 0);
    expect("pic_width_in_luma_samples", le(s, 0x58, 2), uint32_t(q.width));
    expect("pic_height_in_luma_samples", le(s, 0x5a, 2), uint32_t(q.height));
    expect("chroma_format_idc", bits(s, 0x5c, 3, 0), uint32_t(q.chroma_format_idc));
    expect("bit_depth_luma", bits(s, 0x5c, 7, 4), uint32_t(q.bit_depth_luma));
    expect("bit_depth_chroma", bits(s, 0x5c, 11, 8), uint32_t(q.bit_depth_chroma));
    expect("log2_min_luma_coding_block_size", bits(s, 0x5c, 15, 12), uint32_t(q.log2_min_cb));
    expect("log2_max_luma_coding_block_size", bits(s, 0x5c, 19, 16), uint32_t(q.log2_ctb));
    expect("log2_min_transform_block_size", bits(s, 0x5c, 23, 20), uint32_t(q.log2_min_tb));
    expect("log2_max_transform_block_size", bits(s, 0x5c, 27, 24), uint32_t(q.log2_max_tb));
    expect("reserved2", bits(s, 0x5c, 31, 28), 0);
    expect("max_transform_hierarchy_depth_inter", bits(s, 0x60, 2, 0), uint32_t(q.max_th_depth_inter));
    expect("max_transform_hierarchy_depth_intra", bits(s, 0x60, 5, 3), uint32_t(q.max_th_depth_intra));
    expect("scalingListEnable", bits(s, 0x60, 6, 6), q.scaling_list_enabled);
    expect("amp_enable_flag", bits(s, 0x60, 7, 7), q.amp);
    expect("sample_adaptive_offset_enabled_flag", bits(s, 0x60, 8, 8), q.sao);
    expect("pcm_enabled_flag", bits(s, 0x60, 9, 9), q.pcm);
    expect("pcm_sample_bit_depth_luma", bits(s, 0x60, 13, 10), q.pcm ? uint32_t(q.pcm_bit_depth_luma) : 0);
    expect("pcm_sample_bit_depth_chroma", bits(s, 0x60, 17, 14), q.pcm ? uint32_t(q.pcm_bit_depth_chroma) : 0);
    expect("log2_min_pcm_luma_coding_block_size", bits(s, 0x60, 21, 18), q.pcm ? uint32_t(q.log2_min_pcm) : 0);
    expect("log2_max_pcm_luma_coding_block_size", bits(s, 0x60, 25, 22), q.pcm ? uint32_t(q.log2_max_pcm) : 0);
    expect("pcm_loop_filter_disabled_flag", bits(s, 0x60, 26, 26), q.pcm && q.pcm_loop_filter_disabled);
    expect("sps_temporal_mvp_enabled_flag", bits(s, 0x60, 27, 27), q.temporal_mvp);
    expect("strong_intra_smoothing_enabled_flag", bits(s, 0x60, 28, 28), q.strong_intra_smoothing);
    expect("reserved3", bits(s, 0x60, 31, 29), 0);
    expect("dependent_slice_segments_enabled_flag", bits(s, 0x64, 0, 0), p.dependent_slice_segments);
    expect("output_flag_present_flag", bits(s, 0x64, 1, 1), p.output_flag_present);
    expect("num_extra_slice_header_bits", bits(s, 0x64, 4, 2), uint32_t(p.num_extra_slice_header_bits));
    expect("sign_data_hiding_enabled_flag", bits(s, 0x64, 5, 5), p.sign_data_hiding);
    expect("cabac_init_present_flag", bits(s, 0x64, 6, 6), p.cabac_init_present);
    expect("num_ref_idx_l0_default_active", bits(s, 0x64, 10, 7), uint32_t(p.num_ref_idx_default[0]));
    expect("num_ref_idx_l1_default_active", bits(s, 0x64, 14, 11), uint32_t(p.num_ref_idx_default[1]));
    expect("init_qp", bits(s, 0x64, 21, 15), uint32_t(p.init_qp));
    expect("constrained_intra_pred_flag", bits(s, 0x64, 22, 22), p.constrained_intra_pred);
    expect("transform_skip_enabled_flag", bits(s, 0x64, 23, 23), p.transform_skip);
    expect("cu_qp_delta_enabled_flag", bits(s, 0x64, 24, 24), p.cu_qp_delta_enabled);
    expect("diff_cu_qp_delta_depth", bits(s, 0x64, 26, 25), uint32_t(p.diff_cu_qp_delta_depth));
    expect("reserved4", bits(s, 0x64, 31, 27), 0);
    expect("pps_cb_qp_offset", uint32_t(int8_t(s[0x68]) + 128), uint32_t(p.cb_qp_offset + 128));
    expect("pps_cr_qp_offset", uint32_t(int8_t(s[0x69]) + 128), uint32_t(p.cr_qp_offset + 128));
    expect("pps_beta_offset", uint32_t(int8_t(s[0x6a]) + 128), uint32_t(p.beta_offset_div2 * 2 + 128));
    expect("pps_tc_offset", uint32_t(int8_t(s[0x6b]) + 128), uint32_t(p.tc_offset_div2 * 2 + 128));
    expect("pps_slice_chroma_qp_offsets_present_flag", bits(s, 0x6c, 0, 0), p.slice_chroma_qp_offsets_present);
    expect("weighted_pred_flag", bits(s, 0x6c, 1, 1), p.weighted_pred);
    expect("weighted_bipred_flag", bits(s, 0x6c, 2, 2), p.weighted_bipred);
    expect("transquant_bypass_enabled_flag", bits(s, 0x6c, 3, 3), p.transquant_bypass);
    expect("tiles_enabled_flag", bits(s, 0x6c, 4, 4), p.tiles_enabled);
    expect("entropy_coding_sync_enabled_flag", bits(s, 0x6c, 5, 5), p.entropy_coding_sync);
    expect("num_tile_columns", bits(s, 0x6c, 10, 6), p.tiles_enabled ? uint32_t(p.num_tile_cols) : 1);
    expect("num_tile_rows", bits(s, 0x6c, 15, 11), p.tiles_enabled ? uint32_t(p.num_tile_rows) : 1);
    expect("loop_filter_across_tiles_enabled_flag", bits(s, 0x6c, 16, 16), p.loop_filter_across_tiles);
    expect("loop_filter_across_slices_enabled_flag", bits(s, 0x6c, 17, 17), p.loop_filter_across_slices);
    expect("deblocking_filter_control_present_flag", bits(s, 0x6c, 18, 18), p.deblocking_control_present);
    expect("deblocking_filter_override_enabled_flag", bits(s, 0x6c, 19, 19), p.deblocking_override_enabled);
    expect("pps_deblocking_filter_disabled_flag", bits(s, 0x6c, 20, 20), p.deblocking_disabled);
    expect("lists_modification_present_flag", bits(s, 0x6c, 21, 21), p.lists_modification_present);
    expect("log2_parallel_merge_level", bits(s, 0x6c, 24, 22), uint32_t(p.log2_parallel_merge_level));
    expect("slice_segment_header_extension_present_flag", bits(s, 0x6c, 25, 25), p.slice_header_extension_present);
    expect("reserved5", bits(s, 0x6c, 31, 26), 0);
    expect("reserved6", s[0x71], 0);
    expect("IDR_picture_flag", s[0xb4], is_idr(r.first.nal_type));
    expect("RAP_picture_flag", s[0xb5], is_irap(r.first.nal_type));
    expect("pattern_id", s[0xb7], 0);
    expect("sw_hdr_skip_length", le(s, 0xb8, 2), 0);
    expect("reserved7", le(s, 0xba, 2), 0);
    for (uint32_t o = 0xbc; o < 0xd4; ++o)
      if (s[o]) {
        violation(ch, "ecdma_cfg not zero");
        break;
      }
    expect("separate_colour_plane_flag", bits(s, 0xd4, 0, 0), 0);
    expect("log2_max_pic_order_cnt_lsb_minus4", bits(s, 0xd4, 4, 1), uint32_t(q.log2_max_poc_lsb - 4));
    expect("num_short_term_ref_pic_sets", bits(s, 0xd4, 11, 5), uint32_t(q.num_st_rps));
    expect("num_long_term_ref_pics_sps", bits(s, 0xd4, 17, 12), q.long_term_ref_pics_present ? uint32_t(q.num_lt_sps) : 0);
    expect("bBitParsingDisable", bits(s, 0xd4, 18, 18), 0);
    expect("num_delta_pocs_of_rps_idx", bits(s, 0xd4, 26, 19), r.first.st_rps_sps_flag ? 0 : uint32_t(r.first.num_delta_pocs_ref_rps_idx));
    expect("long_term_ref_pics_present_flag", bits(s, 0xd4, 27, 27), q.long_term_ref_pics_present);
    expect("reserved_dxva", bits(s, 0xd4, 31, 28), 0);
    expect("num_bits_short_term_ref_pics_in_slice", le(s, 0xd8, 4), r.first.st_rps_sps_flag ? 0 : uint32_t(r.first.st_rps_bits));
    // v1: nvdec_hevc_main10_444_ext_s at 0xdc (no range extension tool: the flags 0, log2MaxTransformSkipSize as minus 2), the skip word at 0xf8.
    expect("sps range extension flags", le(s, 0xdc, 4), 0);
    expect("pps range extension fields", le(s, 0xe0, 4), 0);
    for (uint32_t o = 0xe4; o < 0xf0; ++o)
      if (s[o]) {
        violation(ch, "chroma QP adjustment tables not zero");
        break;
      }
    expect("v1 skip and recovery word", le(s, 0xf8, 4), 0);
    expect("v2 (multilayer)", le(s, 0xfc, 4), 0);
    expect("v3 slice decoding bits", le(s, 0x100, 4), 0);
    for (uint32_t o = 0x108; o < kSetupBytes; ++o)
      if (s[o]) {
        violation(ch, "SSM not zero");
        break;
      }
  }

  DmaArena& arena_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
