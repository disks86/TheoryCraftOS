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

// Host tests only: a stand-in for the NVDEC firmware's VC-1 decoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook),
// written from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.4, the C5B0 method table, nvdec_vc1_pic_s, the vc1_* enumerations and
// nvdec_status_s, with the offsets typed here by hand from those tables (it includes none of the unit's NVDEC headers).
//
// The reference is the CPU decoder (Vc1Decoder) with a frame observer: every picture it decodes, with its headers, the pictures it predicts from
// and the decoded planes. Skipped pictures are no job: the model only remembers that the slot repeats an earlier picture.
//
// On EXECUTE with AWAKEN (application VC1) it checks, against the next picture of the reference (in decoding order):
// - SET_CONTROL_PARAMS (codec 2, GPTIMER_ON, ERR_CONCEAL_ON, ERROR_FRM_IDX 0) and that every buffer a method names lies inside a live DMA allocation of
//   its size;
// - every field of nvdec_vc1_pic_s: the sequence layer, the picture layer in the SMPTE 421M coding (MVMODE in vc1_mvmode_e, TTFRM as coded, PQDIFF and
//   ABSPQ, BFRACTION as its code), the intensity compensation of the forward reference, zero in every interlaced field, the sizes and pitches;
// - the data: slice_count offsets, each at its unit (an Advanced profile one at a start code 00 00 01 0D or 0B), the bytes the stream's units, the
//   end-of-sequence code twice after an Advanced profile picture (and in `eos`, explicitEOSPresentFlag 1), stream_len;
// - the history and scratch buffers: present, of the sizes the setup names, and the same buffers as the previous picture of the channel;
// - the references by their content: surface 1 holds the forward reference picture (P, B), surface 2 the backward one (B), each as pitch linear NV12;
//   an intra picture names its own surface for both, a P picture for surface 2;
// then "decodes": the reference picture as NV12 into surface 0 (chroma at luma + pitch x rows), and nvdec_status_s.
//
// This does not show that the real engine decodes: the setup it checks is what the document says the engine is given, completed by the choices the
// status file lists ("NVDEC VC-1 details").
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"

namespace drivertest {

// One picture of the reference decoder, as the engine must be told of it.
struct Vc1RefPicture {
  hardware::vc1::SequenceHeader seq;
  hardware::vc1::PictureHeader pic;
  bool ic_forward = false;
  int ic_scale = 0, ic_shift = 0;
  int forward = -1, backward = -1;   // the pictures (indices among these) it predicts from
  std::vector<std::vector<uint8_t>> units;   // as the engine must have them (an Advanced profile frame unit with its start code)
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {0, 0, 0};
};

class Vc1ReferenceObserver final : public hardware::vc1::IFrameObserver {
 public:
  std::vector<Vc1RefPicture> pictures;
  uint32_t skipped = 0;
  void picture_decoded(const hardware::vc1::OffloadPicture& o) override {
    if (o.pic->skipped) {
      ++skipped;
      owner_[o.slot] = o.anchor_slot[1] >= 0 ? owner_[o.anchor_slot[1]] : -1;
      return;
    }
    Vc1RefPicture r;
    r.seq = *o.seq;
    r.pic = *o.pic;
    r.ic_forward = o.ic_forward;
    r.ic_scale = o.ic_scale;
    r.ic_shift = o.ic_shift;
    if (o.forward_slot >= 0) r.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) r.backward = owner_[o.backward_slot];
    bool first = true;
    for (const ConstByteView& u : o.units) {
      std::vector<uint8_t> unit;
      const bool coded = u.size() >= 4 && u[0] == 0 && u[1] == 0 && u[2] == 1;
      if (first && o.seq->profile == hardware::vc1::kAdvanced && !coded) unit = {0x00, 0x00, 0x01, 0x0D};
      unit.insert(unit.end(), u.data(), u.data() + u.size());
      r.units.push_back(std::move(unit));
      first = false;
    }
    const uint32_t rows = uint32_t(o.seq->mb_height) * 16;
    for (int c = 0; c < 3; ++c) {
      r.stride[c] = uint32_t(o.stride[c]);
      r.plane[c].assign(o.plane[c].data(), o.plane[c].data() + uint64_t{r.stride[c]} * (c == 0 ? rows : rows / 2));
    }
    owner_[o.slot] = int(pictures.size());
    pictures.push_back(std::move(r));
  }

 private:
  int owner_[32] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

class FakeNvTegraVc1 {
 public:
  static constexpr uint32_t kClass = 0xF0;
  // Offsets from Tegra.VideoEngines.md section 3 (class C5B0), typed by hand.
  static constexpr uint32_t kApplicationId = 0x200, kExecute = 0x300, kControlParams = 0x400, kSetup = 0x404, kInBuf = 0x408, kPictureIndex = 0x40c,
                            kSliceOffsets = 0x410, kHistory = 0x418, kStatus = 0x424, kLuma0 = 0x430, kChroma0 = 0x474, kScratch = 0x4b8;
  static constexpr uint32_t kSetupBytes = 404;

  FakeNvTegraVc1(FakeNvTegraHost1x& host1x, DmaArena& arena) : arena_(arena) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  const std::vector<Vc1RefPicture>* reference = nullptr;
  uint32_t error_status = 0;   // written into error_status (and mbs_in_error = 1) of every picture
  bool skip_checks = false;    // decode grey without comparing (a stream the reference cannot predict)

  std::vector<std::string> violations;
  uint32_t executes = 0;
  std::vector<uint32_t> picture_indices;

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
    uint32_t next = 0;
    uint64_t last_history = 0, last_scratch = 0;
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

  void execute(uint32_t ch) {
    Channel& c = channels_[ch];
    ++executes;
    picture_indices.push_back(c.methods.count(kPictureIndex) ? c.methods[kPictureIndex] : ~0u);
    if (c.methods[kApplicationId] != 2) violation(ch, "SET_APPLICATION_ID not VC1");
    const uint32_t control = c.methods[kControlParams];
    if ((control & 0xF) != 2 || !(control & (1u << 4)) || !(control & (1u << 6)) || ((control >> 7) & 0x3F) != 0)
      violation(ch, "SET_CONTROL_PARAMS " + std::to_string(control));
    const uint8_t* s = buffer(ch, kSetup, kSetupBytes, "picture setup");
    if (!s) return;
    const Vc1RefPicture* r = nullptr;
    if (!skip_checks) {
      if (!reference || c.next >= reference->size()) {
        violation(ch, "more pictures than the reference decoder made");
        return;
      }
      r = &(*reference)[c.next];
    }
    const uint32_t coded_w = le(s, 0x160, 2), coded_h = le(s, 0x162, 2), pitch = le(s, 0x140, 4);
    if (coded_w == 0 || coded_h == 0 || coded_w % 16 || coded_h % 16 || coded_w > 4096 || coded_h > 4096 || pitch % 256 || pitch < coded_w ||
        le(s, 0x144, 4) != pitch) {
      violation(ch, "coded size or stride");
      return;
    }
    const uint32_t mbs = coded_w / 16 * (coded_h / 16), rows = coded_h;
    if (r) check_setup(ch, s, *r);
    // The data
    const uint32_t count = le(s, 0x54, 4), stream_len = le(s, 0x50, 4);
    const uint8_t* offsets = buffer(ch, kSliceOffsets, uint64_t{count + 1} * 4, "slice offsets");
    const uint8_t* data = buffer(ch, kInBuf, stream_len, "picture data");
    // The history and scratch buffers: of the sizes the setup names, kept from one picture to the next.
    const uint32_t history_bytes = le(s, 0x13c, 4), scratch_bytes = le(s, 0x58, 4);
    if (history_bytes < mbs * 256 || scratch_bytes < mbs * 64) violation(ch, "history or scratch buffer smaller than the unit's sizes");
    const uint8_t* history = buffer(ch, kHistory, history_bytes, "history buffer");
    const uint8_t* scratch = buffer(ch, kScratch, scratch_bytes, "scratch buffer");
    if (!offsets || !data || !history || !scratch) return;
    if (c.last_history && (address(ch, kHistory) != c.last_history || address(ch, kScratch) != c.last_scratch))
      violation(ch, "history or scratch buffer not the previous picture's");
    c.last_history = address(ch, kHistory);
    c.last_scratch = address(ch, kScratch);
    if (r) check_data(ch, s, offsets, data, count, stream_len, *r);
    // Surfaces
    const uint64_t luma_bytes = uint64_t{pitch} * rows;
    uint8_t* luma[3] = {};
    for (uint32_t i = 0; i < 3; ++i) {
      if (!c.methods.count(kLuma0 + 4 * i) || !c.methods.count(kChroma0 + 4 * i)) {
        violation(ch, "surface " + std::to_string(i) + " not given");
        return;
      }
      const uint64_t l = address(ch, kLuma0 + 4 * i), ch_address = address(ch, kChroma0 + 4 * i);
      if (ch_address != l + luma_bytes) violation(ch, "chroma of surface " + std::to_string(i) + " not behind its luma");
      if (!arena_.device_range_ok(l, luma_bytes + luma_bytes / 2)) {
        violation(ch, "surface " + std::to_string(i) + " outside device memory");
        return;
      }
      luma[i] = reinterpret_cast<uint8_t*>(l);
    }
    if (r) {
      const int type = r->pic.type;
      const bool intra = type == 0 || type == 3;
      if (intra && (luma[1] != luma[0] || luma[2] != luma[0])) violation(ch, "an intra picture names other surfaces");
      if (type == 1 && luma[2] != luma[0]) violation(ch, "a P picture names a backward surface");
      if ((type == 1 || type == 2) && r->forward >= 0 && !holds(luma[1], pitch, (*reference)[size_t(r->forward)]))
        violation(ch, "surface 1 does not hold the forward reference");
      if (type == 2 && r->backward >= 0 && !holds(luma[2], pitch, (*reference)[size_t(r->backward)]))
        violation(ch, "surface 2 does not hold the backward reference");
    }
    // "Decode": the reference picture into surface 0 (grey without one).
    uint8_t* out = luma[0];
    const uint32_t width = coded_w;
    if (r) {
      for (uint32_t y = 0; y < rows; ++y) memcpy(out + uint64_t{y} * pitch, r->plane[0].data() + uint64_t{y} * r->stride[0], width);
      for (uint32_t y = 0; y < rows / 2; ++y) {
        uint8_t* line = out + luma_bytes + uint64_t{y} * pitch;
        for (uint32_t x = 0; x < width / 2; ++x) {
          line[2 * x] = r->plane[1][uint64_t{y} * r->stride[1] + x];
          line[2 * x + 1] = r->plane[2][uint64_t{y} * r->stride[2] + x];
        }
      }
    } else {
      memset(out, 0x80, luma_bytes + luma_bytes / 2);
    }
    uint8_t* status = buffer(ch, kStatus, 56, "status");
    if (status) {
      const uint32_t words[4] = {error_status ? mbs - 1 : mbs, error_status ? 1u : 0u, 1000, error_status};
      memcpy(status, words, sizeof(words));
    }
    ++c.next;
  }

  // Whether an NV12 surface holds the picture.
  static bool holds(const uint8_t* surface, uint32_t pitch, const Vc1RefPicture& p) {
    const uint32_t width = uint32_t(p.seq.mb_width) * 16, rows = uint32_t(p.seq.mb_height) * 16;
    for (uint32_t y = 0; y < rows; ++y)
      if (memcmp(surface + uint64_t{y} * pitch, p.plane[0].data() + uint64_t{y} * p.stride[0], width) != 0) return false;
    const uint8_t* chroma = surface + uint64_t{pitch} * rows;
    for (uint32_t y = 0; y < rows / 2; ++y)
      for (uint32_t x = 0; x < width / 2; ++x)
        if (chroma[uint64_t{y} * pitch + 2 * x] != p.plane[1][uint64_t{y} * p.stride[1] + x] ||
            chroma[uint64_t{y} * pitch + 2 * x + 1] != p.plane[2][uint64_t{y} * p.stride[2] + x])
          return false;
    return true;
  }

  void check_data(uint32_t ch, const uint8_t* s, const uint8_t* offsets, const uint8_t* data, uint32_t count, uint32_t stream_len, const Vc1RefPicture& r) {
    const bool advanced = r.seq.profile == 3;
    if (count != r.units.size()) {
      violation(ch, "slice_count " + std::to_string(count) + " not " + std::to_string(r.units.size()));
      return;
    }
    uint32_t want_at = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t at = le(offsets, i * 4, 4);
      const std::vector<uint8_t>& unit = r.units[i];
      if (at != want_at || uint64_t{at} + unit.size() > stream_len || memcmp(data + at, unit.data(), unit.size()) != 0) {
        violation(ch, "unit " + std::to_string(i) + " not the stream's");
        return;
      }
      if (advanced && (data[at] != 0 || data[at + 1] != 0 || data[at + 2] != 1 || (data[at + 3] != 0x0D && data[at + 3] != 0x0B)))
        violation(ch, "unit " + std::to_string(i) + " without its start code");
      want_at += uint32_t(unit.size());
    }
    const uint32_t end = le(offsets, count * 4, 4);
    static const uint8_t kEnd[16] = {0, 0, 1, 0x0A, 0, 0, 0, 0, 0, 0, 1, 0x0A, 0, 0, 0, 0};
    if (end != want_at) violation(ch, "end offset");
    if (advanced) {
      if (uint64_t{end} + 16 != stream_len || memcmp(data + end, kEnd, 16) != 0) violation(ch, "no end-of-sequence code behind the picture");
      if (memcmp(s + 0x34, kEnd, 16) != 0 || s[0x4c] != 1) violation(ch, "eos or explicitEOSPresentFlag");
    } else {
      if (end != stream_len) violation(ch, "stream_len of a Simple/Main frame");
      for (uint32_t o = 0x34; o < 0x50; ++o)
        if (s[o]) {
          violation(ch, "eos set for a Simple/Main frame");
          break;
        }
    }
  }

  void check_setup(uint32_t ch, const uint8_t* s, const Vc1RefPicture& r) {
    using namespace hardware::vc1;
    const SequenceHeader& q = r.seq;
    const PictureHeader& p = r.pic;
    auto expect = [&](const char* name, uint32_t got, uint32_t want) {
      if (got != want) violation(ch, std::string(name) + " " + std::to_string(got) + " not " + std::to_string(want));
    };
    auto word = [&](uint32_t o) { return le(s, o, 4); };
    for (uint32_t o = 0; o < 0x34; ++o)
      if (s[o]) {
        violation(ch, "encryption parameters not zero");
        break;
      }
    for (uint32_t o = 0x44; o < 0x4c; ++o)
      if (s[o]) {
        violation(ch, "prefixStartCode or bitstream_offset not zero");
        break;
      }
    expect("gptimer_timeout_value", word(0x5c), 0);
    expect("FrameWidth", le(s, 0x60, 2), uint32_t(q.width));
    expect("FrameHeight", le(s, 0x62, 2), uint32_t(q.height));
    expect("CodedWidth", le(s, 0x160, 2), uint32_t(q.mb_width) * 16);
    expect("CodedHeight", le(s, 0x162, 2), uint32_t(q.mb_height) * 16);
    expect("profile", s[0x64], uint32_t(q.profile));
    expect("postprocflag", s[0x65], q.postprocflag);
    expect("pulldown", s[0x66], q.broadcast);
    expect("interlace", s[0x67], q.interlace);
    expect("tfcntrflag", s[0x68], q.tfcntrflag);
    expect("finterpflag", s[0x69], q.finterpflag);
    expect("psf", s[0x6a], q.psf);
    expect("tileFormat/gob_height", s[0x6b], 0);
    expect("multires", s[0x6c], q.multires);
    expect("syncmarker", s[0x6d], q.resync_marker);
    expect("rangered", s[0x6e], q.rangered);
    expect("maxbframes", s[0x6f], uint32_t(q.max_b_frames));
    expect("dquant", s[0x70], uint32_t(q.dquant));
    expect("panscan_flag", s[0x71], q.panscanflag);
    expect("refdist_flag", s[0x72], q.refdist_flag);
    expect("quantizer", s[0x73], uint32_t(q.quantizer_mode));
    expect("extended_mv", s[0x74], q.extended_mv);
    expect("extended_dmv", s[0x75], q.extended_dmv);
    expect("overlap", s[0x76], q.overlap);
    expect("vstransform", s[0x77], q.vstransform);
    expect("refdist", s[0x78], 0);
    expect("loopfilter", s[0x164], q.loop_filter);
    expect("fastuvmc", s[0x165], q.fastuvmc);
    expect("output_memory_layout", s[0x166], 0);
    expect("ref_memory_layout", le(s, 0x167, 2), 0);
    // The picture layer.
    expect("fcm", word(0x7c), 0);
    expect("ptype", word(0x80), uint32_t(p.type));
    expect("tfcntr", word(0x84), 0);
    expect("rptfrm", word(0x88), uint32_t(p.rptfrm));
    expect("tff", word(0x8c), p.tff);
    expect("rndctrl", word(0x90), uint32_t(p.rnd));
    expect("pqindex", word(0x94), uint32_t(p.pqindex));
    expect("halfqp", word(0x98), p.halfpq);
    expect("pquantizer", word(0x9c), p.pquantizer);
    expect("postproc", word(0xa0), uint32_t(p.postproc));
    expect("condover", word(0xa4), uint32_t(p.condover));
    expect("transacfrm", word(0xa8), uint32_t(p.c_ac_table_index));
    expect("transacfrm2", word(0xac), uint32_t(p.y_ac_table_index));
    expect("transdctab", word(0xb0), uint32_t(p.dc_table_index));
    uint32_t pqdiff = 0, abspq = 0;
    if (q.dquant == 2 || p.dquantfrm) {
      const int d = p.altpq - p.pq - 1;
      if (d >= 0 && d <= 6) {
        pqdiff = uint32_t(d);
      } else {
        pqdiff = 7;
        abspq = uint32_t(p.altpq);
      }
    }
    expect("pqdiff", word(0xb4), pqdiff);
    expect("abspq", word(0xb8), abspq);
    expect("dquantfrm", word(0xbc), p.dquantfrm);
    expect("dqprofile", word(0xc0), p.dquantfrm ? uint32_t(p.dqprofile) : 0);
    expect("dqsbedge", word(0xc4), p.dquantfrm && p.dqprofile == 2 ? uint32_t(p.dqsbedge) : 0);
    expect("dqdbedge", word(0xc8), p.dquantfrm && p.dqprofile == 1 ? uint32_t(p.dqsbedge) : 0);
    expect("dqbilevel", word(0xcc), p.dquantfrm && p.dqprofile == 3 && p.dqbilevel);
    expect("mvrange", word(0xd0), uint32_t(p.mvrange));
    // vc1_mvmode_e: MIXEDMV 0, 1MV 1, 1MV_HALFPEL 2, 1MV_HALFPEL_BILINEAR 3, INTENSITY_COMPENSATION 4; the CPU decoder's MvMode in its own order.
    static const uint32_t kMode[5] = {3, 1, 2, 0, 4};
    expect("mvmode", word(0xd4), kMode[p.mv_mode]);
    expect("mvmode2", word(0xd8), kMode[p.mv_mode == kMvIntensityComp ? p.mv_mode2 : p.mv_mode]);
    expect("intcomp", word(0x130), r.ic_forward);
    expect("lumscale", word(0xdc), r.ic_forward ? uint32_t(r.ic_scale) : 0);
    expect("lumshift", word(0xe0), r.ic_forward ? uint32_t(r.ic_shift) : 0);
    expect("mvtab", word(0xe4), uint32_t(p.mv_table_index));
    expect("cbptab", word(0xe8), uint32_t(p.cbptab));
    expect("ttmbf", word(0xec), p.ttmbf);
    // TTFRM as coded: 8x8 0, 8x4 1, 4x8 2, 4x4 3 (the CPU decoder keeps the transform type 0, 3, 6, 7).
    uint32_t ttfrm = 0;
    if (p.ttmbf) ttfrm = p.ttfrm == kTt8x4 ? 1 : p.ttfrm == kTt4x8 ? 2 : p.ttfrm == kTt4x4 ? 3 : 0;
    expect("ttfrm", word(0xf0), ttfrm);
    expect("bfraction", word(0xf4), p.type == kPictureB || p.type == kPictureBI ? uint32_t(p.bfraction_index) : 0);
    for (uint32_t o = 0xf8; o < 0x130; o += 4) expect("interlaced field", word(o), 0);
    expect("twomvbptab", word(0x134), 0);
    expect("rangeredfrm", word(0x138), p.rangeredfrm);
    for (uint32_t o = 0x148; o < 0x160; o += 4) expect("field or frame offset", word(o), 0);
    for (uint32_t o = 0x169; o < kSetupBytes; ++o)
      if (s[o]) {
        violation(ch, "display parameters or SSM not zero");
        break;
      }
  }

  DmaArena& arena_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
