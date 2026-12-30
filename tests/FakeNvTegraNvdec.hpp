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

// Host tests only: a stand-in for the NVDEC firmware's MPEG-1/2 decoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method
// hook), written from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.4, the C5B0 method table and nvdec_mpeg2_pic_s / nvdec_status_s, with the
// offsets typed here by hand from those tables (it includes none of the unit's NVDEC headers).
//
// It collects METHOD_OFFSET (0x10) / METHOD_DATA (0x11) pairs per channel, and on EXECUTE (0x300) with AWAKEN (bit 8) it runs the picture:
// - checks SET_APPLICATION_ID = 1 (MPEG12), SET_CONTROL_PARAMS codec 1 (MPEG-2) or 0 (MPEG-1) with GPTIMER_ON and ERR_CONCEAL_ON, and that every
//   buffer a method names (address << 8) lies inside a live allocation of the DMA arena, large enough for what is read or written there;
// - reads the picture setup and compares every field the reference decoder knows (sizes, coding parameters, f_codes, both matrices by position,
//   pitches, second field, full-pel flags) with the next picture of `reference` (the pictures a CPU decoder made of the same stream, in decoding order);
// - checks the slice data: slice_count offsets, each at a start code 00 00 01 01..AF, the bytes the reference's slices, then at offset[count] the
//   termination sequence 00 00 01 B7 00 00 00 00 twice, and stream_len = offset[count] + 16;
// - checks the references: surface 1 holds the forward reference (P and B), surface 2 the backward one (B), by which picture the model last wrote into
//   each surface; a picture without a reference must name its own surface there;
// - "decodes" by writing the reference picture as pitch linear NV12 (chroma at luma + pitch x rows) into surface 0, only its field's lines for a field
//   picture, and fills nvdec_status_s (mbs_correctly_decoded = the picture's macroblocks, or the error switches below).
//
// This does not show that the real engine decodes: the setup it checks is what the document and the Tegra programs say the engine is given.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"

namespace drivertest {

// One picture of the reference decoder, as the engine must be told of it.
struct NvdecRefPicture {
  int type = 0, structure = 0, f_code[4] = {0, 0, 0, 0}, intra_dc_precision = 0;
  bool top_field_first = false, frame_pred_frame_dct = false, concealment_motion_vectors = false, q_scale_type = false, intra_vlc_format = false;
  bool alternate_scan = false, second_field = false, mpeg1 = false, full_pel[2] = {false, false};
  uint8_t intra_matrix[64] = {}, non_intra_matrix[64] = {};
  int forward = -1, backward = -1;   // the pictures (indices) it predicts from
  int horizontal = 0, vertical = 0, mb_width = 0, mb_height = 0;
  std::vector<std::vector<uint8_t>> slices;
  std::vector<uint8_t> plane[3];
  uint32_t stride[3] = {0, 0, 0};
};

class NvdecReferenceObserver final : public hardware::mpeg2::IFrameObserver {
 public:
  std::vector<NvdecRefPicture> pictures;
  void picture_decoded(const hardware::mpeg2::OffloadPicture& o) override {
    NvdecRefPicture r;
    r.type = o.pic->type;
    r.structure = o.pic->structure;
    r.f_code[0] = o.pic->f_code[0][0];
    r.f_code[1] = o.pic->f_code[0][1];
    r.f_code[2] = o.pic->f_code[1][0];
    r.f_code[3] = o.pic->f_code[1][1];
    r.intra_dc_precision = o.pic->intra_dc_precision;
    r.top_field_first = o.pic->top_field_first;
    r.frame_pred_frame_dct = o.pic->frame_pred_frame_dct;
    r.concealment_motion_vectors = o.pic->concealment_motion_vectors;
    r.q_scale_type = o.pic->q_scale_type;
    r.intra_vlc_format = o.pic->intra_vlc_format;
    r.alternate_scan = o.pic->alternate_scan;
    r.second_field = o.second_field;
    r.mpeg1 = o.seq->mpeg1;
    r.full_pel[0] = o.pic->full_pel[0];
    r.full_pel[1] = o.pic->full_pel[1];
    memcpy(r.intra_matrix, o.intra_matrix, 64);
    memcpy(r.non_intra_matrix, o.non_intra_matrix, 64);
    r.horizontal = o.seq->horizontal_size;
    r.vertical = o.seq->vertical_size;
    r.mb_width = o.seq->mb_width;
    r.mb_height = o.seq->mb_height;
    if (o.forward_slot >= 0) r.forward = owner_[o.forward_slot];
    if (o.backward_slot >= 0) r.backward = owner_[o.backward_slot];
    for (const ConstByteView& s : o.slices) r.slices.emplace_back(s.data(), s.data() + s.size());
    const uint32_t rows = uint32_t(r.mb_height) * 16;
    for (int c = 0; c < 3; ++c) {
      r.stride[c] = uint32_t(o.stride[c]);
      const uint64_t bytes = uint64_t{r.stride[c]} * (c == 0 ? rows : rows / 2);
      r.plane[c].assign(o.plane[c].data(), o.plane[c].data() + bytes);
    }
    owner_[o.slot] = int(pictures.size());
    pictures.push_back(std::move(r));
  }

 private:
  int owner_[32] = {};
};

class FakeNvTegraNvdec {
 public:
  static constexpr uint32_t kClass = 0xF0;
  // Offsets from Tegra.VideoEngines.md section 3 (class C5B0) and 5 (nvdec_mpeg2_pic_s, nvdec_status_s), typed by hand.
  static constexpr uint32_t kApplicationId = 0x200, kExecute = 0x300, kControlParams = 0x400, kSetup = 0x404, kInBuf = 0x408, kPictureIndex = 0x40c,
                            kSliceOffsets = 0x410, kStatus = 0x424, kLuma0 = 0x430, kChroma0 = 0x474;

  FakeNvTegraNvdec(FakeNvTegraHost1x& host1x, DmaArena& arena) : arena_(arena) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  // The pictures each channel is expected to decode, in order (shared by every channel: each session decodes the same stream from its start).
  const std::vector<NvdecRefPicture>* reference = nullptr;
  // Switches.
  uint32_t error_status = 0;   // written into error_status (and mbs_in_error = 1) of every picture
  bool skip_checks = false;    // decode without comparing (a corrupted stream whose pictures the reference cannot predict)

  std::vector<std::string> violations;
  uint32_t executes = 0;
  std::vector<uint32_t> picture_indices;
  std::map<uint32_t, uint32_t> last_methods;   // (offset, value) of the last EXECUTE

  uint32_t pictures_on(uint32_t channel) const {
    auto it = channels_.find(channel);
    return it == channels_.end() ? 0 : it->second.next;
  }

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
    uint32_t next = 0;                     // the reference picture the next EXECUTE decodes
    std::map<uint64_t, int> holds;         // surface address -> the picture last written there
  };

  void violation(uint32_t ch, const std::string& what) { violations.push_back("ch" + std::to_string(ch) + " picture " + std::to_string(channels_[ch].next) + ": " + what); }

  uint8_t* buffer(uint32_t ch, uint32_t method, uint64_t bytes, const char* what) {
    Channel& c = channels_[ch];
    auto it = c.methods.find(method);
    if (it == c.methods.end()) {
      violation(ch, std::string("no ") + what);
      return nullptr;
    }
    const uint64_t address = uint64_t{it->second} << 8;
    if (!arena_.device_range_ok(address, bytes)) {
      violation(ch, std::string(what) + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(address);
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
    last_methods = c.methods;
    picture_indices.push_back(c.methods.count(kPictureIndex) ? c.methods[kPictureIndex] : ~0u);
    if (c.methods[kApplicationId] != 1) violation(ch, "SET_APPLICATION_ID not MPEG12");
    if (!reference || c.next >= reference->size()) {
      violation(ch, "more pictures than the reference decoder made");
      return;
    }
    const NvdecRefPicture& r = (*reference)[c.next];
    const uint32_t control = c.methods[kControlParams];
    if ((control & 0xF) != (r.mpeg1 ? 0u : 1u) || !(control & (1u << 4)) || !(control & (1u << 6)) || ((control >> 7) & 0x3F) != 0)
      violation(ch, "SET_CONTROL_PARAMS " + std::to_string(control));
    const uint8_t* s = buffer(ch, kSetup, 344, "picture setup");
    if (!s) return;
    const uint32_t pitch = le(s, 0x68, 4), rows = uint32_t(r.mb_height) * 16;
    if (!skip_checks) check_setup(ch, s, r, pitch);
    // Slices
    const uint32_t count = le(s, 0x4c, 4), stream_len = le(s, 0x48, 4);
    const uint8_t* offsets = buffer(ch, kSliceOffsets, uint64_t{count + 1} * 4, "slice offsets");
    const uint8_t* data = buffer(ch, kInBuf, stream_len, "slice data");
    if (!offsets || !data) return;
    if (!skip_checks) {
      if (count != r.slices.size()) violation(ch, "slice_count " + std::to_string(count) + " not " + std::to_string(r.slices.size()));
      for (uint32_t i = 0; i < count && i < r.slices.size(); ++i) {
        const uint32_t at = le(offsets, i * 4, 4);
        const std::vector<uint8_t>& want = r.slices[i];
        if (uint64_t{at} + want.size() > stream_len || memcmp(data + at, want.data(), want.size()) != 0 || data[at] != 0 || data[at + 1] != 0 ||
            data[at + 2] != 1 || data[at + 3] < 0x01 || data[at + 3] > 0xAF)
          violation(ch, "slice " + std::to_string(i) + " not the stream's");
      }
      const uint32_t end = le(offsets, count * 4, 4);
      static const uint8_t kEnd[16] = {0, 0, 1, 0xB7, 0, 0, 0, 0, 0, 0, 1, 0xB7, 0, 0, 0, 0};
      if (uint64_t{end} + 16 != stream_len || memcmp(data + end, kEnd, 16) != 0) violation(ch, "no termination sequence at the end of the slice data");
    }
    // Surfaces
    const uint64_t luma_bytes = uint64_t{pitch} * rows;
    uint64_t luma[3], chroma[3];
    for (uint32_t i = 0; i < 3; ++i) {
      if (!c.methods.count(kLuma0 + 4 * i) || !c.methods.count(kChroma0 + 4 * i)) {
        violation(ch, "surface " + std::to_string(i) + " not given");
        return;
      }
      luma[i] = uint64_t{c.methods[kLuma0 + 4 * i]} << 8;
      chroma[i] = uint64_t{c.methods[kChroma0 + 4 * i]} << 8;
      if (chroma[i] != luma[i] + luma_bytes) violation(ch, "chroma of surface " + std::to_string(i) + " not behind its luma");
      if (!arena_.device_range_ok(luma[i], luma_bytes + luma_bytes / 2)) {
        violation(ch, "surface " + std::to_string(i) + " outside device memory");
        return;
      }
    }
    if (!skip_checks) {
      auto held = [&](uint64_t address) {
        auto it = c.holds.find(address);
        return it == c.holds.end() ? -2 : it->second;
      };
      const bool needs_forward = r.type == 2 || r.type == 3, needs_backward = r.type == 3;
      if (needs_forward && r.forward >= 0 && held(luma[1]) != r.forward) violation(ch, "surface 1 does not hold the forward reference");
      if (needs_backward && r.backward >= 0 && held(luma[2]) != r.backward) violation(ch, "surface 2 does not hold the backward reference");
      if (r.type == 1 && (luma[1] != luma[0] || luma[2] != luma[0])) violation(ch, "an intra picture names other surfaces");
      if (r.type == 2 && luma[2] != luma[0]) violation(ch, "a P picture names a backward surface");
    }
    // "Decode": the reference picture into surface 0.
    uint8_t* out = reinterpret_cast<uint8_t*>(luma[0]);
    const uint32_t first = r.structure == 2 ? 1 : 0, step = r.structure == 3 ? 1 : 2, width = uint32_t(r.mb_width) * 16;
    for (uint32_t y = first; y < rows; y += step) memcpy(out + uint64_t{y} * pitch, r.plane[0].data() + uint64_t{y} * r.stride[0], width);
    for (uint32_t y = first; y < rows / 2; y += step) {
      uint8_t* line = out + luma_bytes + uint64_t{y} * pitch;
      for (uint32_t x = 0; x < width / 2; ++x) {
        line[2 * x] = r.plane[1][uint64_t{y} * r.stride[1] + x];
        line[2 * x + 1] = r.plane[2][uint64_t{y} * r.stride[2] + x];
      }
    }
    c.holds[luma[0]] = int(c.next);
    // Status
    uint8_t* status = buffer(ch, kStatus, 56, "status");
    if (status) {
      const uint32_t mbs = uint32_t(r.mb_width) * uint32_t(r.mb_height) / (r.structure == 3 ? 1 : 2);
      const uint32_t words[4] = {error_status ? mbs - 1 : mbs, error_status ? 1u : 0u, 1000, error_status};
      memcpy(status, words, sizeof(words));
    }
    ++c.next;
  }

  void check_setup(uint32_t ch, const uint8_t* s, const NvdecRefPicture& r, uint32_t pitch) {
    auto expect = [&](const char* name, uint32_t got, uint32_t want) {
      if (got != want) violation(ch, std::string(name) + " " + std::to_string(got) + " not " + std::to_string(want));
    };
    expect("FrameWidth", le(s, 0x54, 2), uint32_t(r.horizontal));
    expect("FrameHeight", le(s, 0x56, 2), uint32_t(r.vertical));
    expect("picture_structure", s[0x58], uint32_t(r.structure));
    expect("picture_coding_type", s[0x59], uint32_t(r.type));
    expect("intra_dc_precision", s[0x5a], uint32_t(r.intra_dc_precision));
    expect("frame_pred_frame_dct", s[0x5b], r.frame_pred_frame_dct);
    expect("concealment_motion_vectors", s[0x5c], r.concealment_motion_vectors);
    expect("intra_vlc_format", s[0x5d], r.intra_vlc_format);
    expect("tileFormat/gob_height", s[0x5e], 0);
    for (int i = 0; i < 4; ++i) expect("f_code", s[0x60 + i], uint32_t(r.f_code[i]));
    expect("PicWidthInMbs", le(s, 0x64, 2), uint32_t(r.mb_width));
    expect("FrameHeightInMbs", le(s, 0x66, 2), uint32_t(r.mb_height));
    expect("pitch_chroma", le(s, 0x6c, 4), pitch);
    if (pitch % 256 != 0 || pitch < uint32_t(r.mb_width) * 16) violation(ch, "pitch " + std::to_string(pitch));
    for (uint32_t o = 0x70; o < 0x88; o += 4) expect("plane offset", le(s, o, 4), 0);
    expect("output_memory_layout", le(s, 0x8c, 2), 0);
    expect("alternate_scan", le(s, 0x8e, 2), r.alternate_scan);
    expect("secondfield", le(s, 0x90, 2), r.second_field);
    expect("q_scale_type", le(s, 0x98, 4), r.q_scale_type);
    expect("top_field_first", le(s, 0x9c, 4), r.top_field_first);
    expect("full_pel_fwd_vector", le(s, 0xa0, 4), r.full_pel[0]);
    expect("full_pel_bwd_vector", le(s, 0xa4, 4), r.full_pel[1]);
    if (memcmp(s + 0xa8, r.intra_matrix, 64) != 0) violation(ch, "quant_mat_8x8intra");
    if (memcmp(s + 0xe8, r.non_intra_matrix, 64) != 0) violation(ch, "quant_mat_8x8nonintra");
    for (uint32_t o = 0; o < 0x48; ++o)
      if (s[o]) {
        violation(ch, "encryption parameters or EOS not zero");
        break;
      }
  }

  DmaArena& arena_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
