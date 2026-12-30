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

// Host tests only: a stand-in for the NVENC firmware's H.264 encoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook),
// written from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, the C5B7 table and docs/Hardware/Nvidia/Tegra.Nvenc.md, with the unit's readings of
// what the documents leave open (status file, "NVENC H.264 details"). Every offset and bit position here is typed from the documents, not taken
// from the generated header.
//
// It collects METHOD_OFFSET (0x10) / METHOD_DATA (0x11) pairs per channel, and on EXECUTE (0x300) with AWAKEN (bit 8):
// - checks the magic of nvenc_h264_drv_pic_setup_s against the revision it implements (`magic`; a mismatch is reported as E_MAGIC_NUMBER_MISMATCH
//   in nvenc_pic_stat_s.ucode_error_status and nothing is written; with `check_magic` false any value passes);
// - checks SET_APPLICATION_ID NVENC_H264, SET_CONTROL_PARAMS CODEC_TYPE H264 with RCMODE CONSTQP, that every buffer lies in live DMA memory, the
//   surface configurations (sizes, pitches, pitch linear), the SPS/PPS data the unit sends (High, 4:2:0, pic_order_cnt_type 2, frame_mbs_only,
//   CABAC, the 8x8 transform), the picture control (frame/IDR numbers, the list entries, the control offsets, four-byte start codes), the slice
//   control (one slice of all macroblocks, its QP equal to the CONSTQP value of the picture type in P, B, I order, intra forced for I), the
//   motion-vector limits of the level and the mode-decision enables;
// - encodes the picture with the CPU picture encoder (H264PictureEncoder) from the input and reference surfaces as the set-up describes it,
//   writes the slices at bitstream_start_pos (E_INSUFFICIENT_WRDMA_BUF when they do not fit bitstream_buf_size), the reconstruction to the output
//   reference surface, and nvenc_pic_stat_s (or `error_code` when a test sets it; `bad_count` makes total_bit_count describe one byte more than the last valid
// byte offset; `buffer_limit` makes the buffer seem smaller).
// With SET_APPLICATION_ID NVENC_H265 (3) it is the HEVC encoder instead (execute_h265 below): nvenc_h265_drv_pic_setup_s (1024 bytes) with
// SET_CONTROL_PARAMS CODEC_TYPE 7 (the unit's reading, status file "NVENC HEVC details"), the surface configurations, the SPS/PPS data the unit
// sends (4:2:0, 8-bit, the size codes, no AMP/SAO/PCM/temporal MVP, CU QP deltas, lists modification), the picture control (POC LSB, the NAL unit
// type, list 0, the short-term set of the slice header, NumPocTotalCurr, the control offsets, four-byte start codes), the slice control (one slice
// of all coding tree blocks, the CONSTQP value, slice_type in H.265 order) and the mode-decision enables; the picture is encoded by H265PictureEncoder
// from the surfaces as the set-up describes it and nvenc_h265_pic_stat_s is written. Every reconstruction is kept in `recons` (luma, coded size).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/VideoCodec/Software/H264PictureEncoder.hpp"
#include "Hardware/VideoCodec/Software/H265PictureEncoder.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace drivertest {

class FakeNvTegraNvenc {
 public:
  static constexpr uint32_t kClass = 0x21;
  static constexpr uint32_t kMagicMismatch = 2, kInsufficientBuffer = 6;

  FakeNvTegraNvenc(FakeNvTegraHost1x& host1x, DmaArena& arena, uint32_t engine_class = kClass)
      : arena_(arena), class_(engine_class), heap_(64ull << 20), encoder_(heap_), hevc_encoder_(heap_) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  uint32_t magic = 0xC1B70006;   // NVENC 6.0
  bool check_magic = true;
  uint32_t error_code = 0;       // when not 0: reported in ucode_error_status, nothing written
  bool bad_count = false;        // total_bit_count describes one byte more than last_valid_byte_offset
  uint32_t buffer_limit = 0;     // when not 0: slices longer than this do not fit (E_INSUFFICIENT_WRDMA_BUF), whatever the buffer holds
  std::vector<std::string> violations;
  uint32_t executes = 0, encoded = 0, mismatches = 0;
  std::vector<uint32_t> magics_seen;
  std::map<uint32_t, uint32_t> last_methods;
  std::vector<uint8_t> last_setup;
  std::vector<uint8_t> last_recon_y;   // the reconstruction of the last picture, coded size, rows of luma
  std::vector<std::vector<uint8_t>> recons;   // every picture's (HEVC only)
  uint32_t hevc_coded_width = 0;

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
  };

  void violation(const std::string& what) { violations.push_back("job " + std::to_string(executes) + ": " + what); }

  static uint32_t word(const uint8_t* s, uint32_t offset) {
    return uint32_t(s[offset]) | uint32_t(s[offset + 1]) << 8 | uint32_t(s[offset + 2]) << 16 | uint32_t(s[offset + 3]) << 24;
  }
  static uint32_t half(const uint8_t* s, uint32_t offset) { return uint32_t(s[offset]) | uint32_t(s[offset + 1]) << 8; }
  static uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((hi - lo == 31) ? ~0u : ((1u << (hi - lo + 1)) - 1)); }
  static int32_t sbits(uint32_t w, uint32_t hi, uint32_t lo) {
    const uint32_t width = hi - lo + 1, v = bits(w, hi, lo);
    return (v >> (width - 1)) ? int32_t(v) - int32_t(1u << width) : int32_t(v);
  }

  uint8_t* buffer(const Channel& c, uint32_t method, uint64_t bytes, const std::string& what) {
    auto it = c.methods.find(method);
    if (it == c.methods.end()) {
      violation("no " + what);
      return nullptr;
    }
    const uint64_t address = uint64_t{it->second} << 8;
    if (!arena_.device_range_ok(address, bytes ? bytes : 1)) {
      violation(what + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(address);
  }

  void method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    if (cls != class_) return;
    Channel& c = channels_[ch];
    if (offset == 0x10) {
      c.pending = value << 2;
    } else if (offset == 0x11) {
      if (c.pending == ~0u) {
        violation("METHOD_DATA without METHOD_OFFSET");
        return;
      }
      c.methods[c.pending] = value;
      if (c.pending == 0x300) {
        if (!(value & (1u << 8))) violation("EXECUTE without AWAKEN");
        ++executes;
        last_methods = c.methods;
        execute(c);
        c.methods.clear();
      }
    }
  }

  void put(uint8_t* status, uint32_t offset, uint32_t value, uint32_t bytes = 4) {
    for (uint32_t i = 0; i < bytes; ++i) status[offset + i] = uint8_t(value >> (8 * i));
  }

  // A surface configuration (nvenc_h264_surface_cfg_s, 32 bytes) against the coded size.
  void check_surface(const uint8_t* s, uint32_t at, uint32_t width, uint32_t height, const char* name, uint32_t* pitch) {
    if (half(s, at) + 1 != width || half(s, at + 2) + 1 != height) violation(std::string(name) + " size");
    *pitch = half(s, at + 4);
    if (*pitch < width || half(s, at + 6) != *pitch || half(s, at + 8) != 0) violation(std::string(name) + " pitches");
    if (word(s, at + 0xc) != 0 || word(s, at + 0x10) != 0 || word(s, at + 0x14) != 0 || word(s, at + 0x18) != 0) violation(std::string(name) + " offsets");
    if (word(s, at + 0x1c) != 0) violation(std::string(name) + " not pitch linear NV12");
  }

  void execute(const Channel& c) {
    auto value_of = [&](uint32_t m, uint32_t* v) {
      auto it = c.methods.find(m);
      if (it == c.methods.end()) return false;
      *v = it->second;
      return true;
    };
    uint32_t v = 0;
    if (value_of(0x200, &v) && v == 3) {
      execute_h265(c);
      return;
    }
    if (!value_of(0x200, &v) || v != 1) violation("SET_APPLICATION_ID is not NVENC_H264");
    if (!value_of(0x700, &v) || bits(v, 3, 0) != 3 || bits(v, 31, 24) != 0) violation("SET_CONTROL_PARAMS is not H264 with CONSTQP");
    uint8_t* status = buffer(c, 0x718, 128, "status");
    const uint8_t* setup = buffer(c, 0x710, 512, "picture setup");
    if (!status || !setup) return;
    last_setup.assign(setup, setup + 512);
    uint32_t index = 0;
    (void)value_of(0x704, &index);
    put(status, 0x00, index);
    const uint32_t m = word(setup, 0x000);
    magics_seen.push_back(m);
    if (check_magic && m != magic) {
      ++mismatches;
      put(status, 0x04, kMagicMismatch << 2);
      return;
    }
    if (error_code != 0) {
      put(status, 0x04, error_code << 2);
      return;
    }

    const uint32_t width = half(setup, 0x024) + 1, height = half(setup, 0x026) + 1;
    if (width % 16 || height % 16) {
      violation("the coded size is not whole macroblocks");
      return;
    }
    const uint32_t mbw = width / 16, mbh = height / 16;
    uint32_t pitch = 0, ref_pitch = 0, out_pitch = 0;
    check_surface(setup, 0x004, width, height, "refpic_cfg", &ref_pitch);
    check_surface(setup, 0x024, width, height, "input_cfg", &pitch);
    check_surface(setup, 0x044, width, height, "outputpic_cfg", &out_pitch);
    const uint32_t sps = word(setup, 0x064), pps0 = word(setup, 0x068), pps1 = word(setup, 0x06c);
    if (bits(sps, 7, 0) != 100 || bits(sps, 15, 8) == 0 || bits(sps, 17, 16) != 1 || bits(sps, 19, 18) != 2 || bits(sps, 28, 28) != 1) {
      violation("sps_data");
    }
    const uint32_t log2_max_frame_num = bits(sps, 23, 20) + 4;
    if (bits(pps0, 8, 8) != 1 || bits(pps0, 13, 9) != 0 || bits(pps0, 26, 21) != 0 || bits(pps0, 31, 27) != 0 || bits(pps1, 4, 0) != 0 ||
        bits(pps1, 6, 6) != 1 || bits(pps1, 7, 7) != 1 || bits(pps1, 9, 9) != 0) {
      violation("pps_data");
    }
    // rate control: QP[3] at 0x071 in P, B, I order
    const uint8_t qp_p = setup[0x071], qp_i = setup[0x073];
    // picture control at 0x0c8
    const uint32_t pc = 0x0c8;
    const uint32_t frame_num = half(setup, pc + 0xb4), idr_pic_id = half(setup, pc + 0xb8);
    const uint32_t slice_off = word(setup, pc + 0xc4), me_off = word(setup, pc + 0xc8), md_off = word(setup, pc + 0xcc), q_off = word(setup, pc + 0xd0);
    const uint32_t hist_size = word(setup, pc + 0xd4), bs_size = word(setup, pc + 0xd8), bs_start = word(setup, pc + 0xdc);
    const uint32_t flags = word(setup, pc + 0xe0), flags2 = word(setup, pc + 0xe4);
    const uint32_t pic_type = bits(flags, 3, 2);
    if (bits(flags, 1, 0) != 0 || bits(flags, 4, 4) != 1 || bits(flags, 5, 5) != 0) violation("pic_struct, ref_pic_flag or slice_mode");
    if (bits(flags2, 19, 19) != 1) violation("not four-byte start codes");
    if (pic_type == 1) {
      violation("a B picture");
      return;
    }
    const bool inter = pic_type == 0;
    if (setup[pc + 0] != (inter ? 0 : 0xff)) violation("l0[0]");
    for (uint32_t i = 1; i < 8; ++i) {
      if (setup[pc + i] != 0xff) violation("l0 entry beyond the first");
    }
    for (uint32_t i = 0; i < 8; ++i) {
      if (setup[pc + 8 + i] != 0xff) violation("an l1 entry");
    }
    if (setup[pc + 0xc0] != 0 || setup[pc + 0xc1] != 0 || setup[pc + 0xc2] != 0 || setup[pc + 0xc3] != 0) violation("more than one control");
    const uint8_t* base = setup;
    if (!arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + slice_off, 128) || !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + me_off, 192) ||
        !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + md_off, 128) || !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + q_off, 192) ||
        slice_off < 512 || me_off < slice_off + 128 || md_off < me_off + 192 || q_off < md_off + 128) {
      violation("control offsets");
      return;
    }
    const uint8_t* slice = base + slice_off;
    const uint32_t s0 = word(slice, 0), s2 = word(slice, 8), s3 = word(slice, 0xc);
    const uint32_t qp = bits(s0, 26, 19);
    if (bits(s0, 18, 0) != mbw * mbh) violation("slice num_mb");
    if (qp != (inter ? qp_p : qp_i) || qp > 51) violation("slice QP is not the CONSTQP value");
    if (bits(s2, 24, 24) != (inter ? 0u : 1u) || bits(s2, 26, 25) != 0 || bits(s2, 28, 27) != 0 || bits(s2, 29, 29) != 0) violation("slice flags");
    if (bits(s3, 0, 0) != (inter ? 1u : 0u) || bits(s3, 5, 1) != 0 || word(slice, 0x18) != 0) violation("slice reference counts or commands");
    const uint8_t* me = base + me_off;
    const uint32_t lim0 = word(me, 4), lim1 = word(me, 8);
    const uint32_t level = bits(sps, 15, 8);
    const int32_t vrange = level <= 10 ? 64 : level <= 20 ? 128 : level <= 30 ? 256 : 512;
    if (bits(lim0, 0, 0) != 1 || sbits(lim0, 14, 3) != -2048 || sbits(lim1, 13, 2) != 2047 || bits(lim1, 1, 0) != 3 || sbits(lim0, 27, 18) != -vrange ||
        sbits(lim1, 27, 18) != vrange - 1 || bits(lim1, 17, 16) != 3) {
      violation("motion vector limits");
    }
    const uint8_t* md = base + md_off;
    if (bits(word(md, 4), 25, 0) != 0x3ffffff || bits(word(md, 8), 6, 0) != 0x7f || bits(word(md, 8), 27, 27) != (inter ? 1u : 0u)) violation("mode decision enables");

    // The buffers.
    const uint64_t luma = uint64_t{pitch} * height, chroma = uint64_t{pitch} * height / 2;
    uint8_t* in_y = buffer(c, 0x734, luma, "input luma");
    uint8_t* in_c = buffer(c, 0x740, chroma, "input chroma");
    uint8_t* out_y = buffer(c, 0x730, luma, "reconstruction luma");
    uint8_t* out_c = buffer(c, 0x74c, chroma, "reconstruction chroma");
    uint8_t* bs = buffer(c, 0x71c, bs_size, "bitstream");
    uint8_t* hist = buffer(c, 0x720, hist_size, "history");
    uint8_t* rc = buffer(c, 0x724, 256, "rate control state");
    uint8_t* ref_y = nullptr;
    uint8_t* ref_c = nullptr;
    if (inter) {
      ref_y = buffer(c, 0x400, luma, "reference luma");
      ref_c = buffer(c, 0x440, chroma, "reference chroma");
    } else if (c.methods.count(0x400) || c.methods.count(0x440)) {
      violation("a reference for an intra picture");
    }
    if (!in_y || !in_c || !out_y || !out_c || !bs || !hist || !rc || (inter && (!ref_y || !ref_c))) return;
    if (bs_start >= bs_size) {
      violation("bitstream_start_pos beyond the buffer");
      return;
    }
    rc[0] = uint8_t(rc[0] + 1);   // (the firmware's own state: touched so a test sees it persist)

    // The CPU encoder as the engine.
    const uint32_t w = width, cw = w / 2;
    std::vector<uint8_t> src(w * height * 3 / 2), rec(w * height * 3 / 2), ref(w * height * 3 / 2);
    auto split = [&](const uint8_t* y, const uint8_t* uv, uint32_t p, std::vector<uint8_t>& out) {
      for (uint32_t r = 0; r < height; ++r) memcpy(&out[r * w], y + uint64_t{r} * p, w);
      for (uint32_t r = 0; r < height / 2; ++r) {
        for (uint32_t x = 0; x < cw; ++x) {
          out[w * height + r * cw + x] = uv[uint64_t{r} * p + 2 * x];
          out[w * height * 5 / 4 + r * cw + x] = uv[uint64_t{r} * p + 2 * x + 1];
        }
      }
    };
    split(in_y, in_c, pitch, src);
    hardware::H264EncReference reference;
    auto planes = [&](std::vector<uint8_t>& p) {
      return hardware::H264EncPlanes{ConstByteView(p.data(), w * height), ConstByteView(p.data() + w * height, cw * height / 2),
                                     ConstByteView(p.data() + w * height * 5 / 4, cw * height / 2), w, height};
    };
    if (inter) {
      split(ref_y, ref_c, ref_pitch, ref);
      reference.picture = planes(ref);
      reference.identity = 1;
    }
    hardware::H264EncPicture pic;
    pic.mb_width = mbw;
    pic.mb_height = mbh;
    pic.entropy = hardware::H264EncEntropy::Cabac;
    pic.transform_8x8 = true;
    pic.log2_max_frame_num = uint8_t(log2_max_frame_num);
    pic.pic_order_cnt_type = 2;
    pic.type = pic_type == 3 ? hardware::H264EncFrameType::Idr : pic_type == 2 ? hardware::H264EncFrameType::I : hardware::H264EncFrameType::P;
    pic.idr_pic_id = idr_pic_id;
    pic.frame_num = frame_num;
    pic.poc = 2 * frame_num;
    pic.reference = true;
    if (inter) pic.list[0] = ArrayView<const hardware::H264EncReference>(&reference, 1);
    pic.qp = uint8_t(qp);
    ByteBuffer out(heap_);
    List<hardware::H264EncSlice> slices(heap_);
    hardware::H264EncStatistics stats;
    const hardware::H264EncWritablePlanes recon{ByteView(rec.data(), w * height), ByteView(rec.data() + w * height, cw * height / 2),
                                                ByteView(rec.data() + w * height * 5 / 4, cw * height / 2), w, height};
    if (encoder_.encode(pic, planes(src), recon, &out, &slices, &stats) != hardware::H264EncResult::Ok) {
      violation("the picture could not be coded");
      return;
    }
    if (out.size() > bs_size - bs_start || (buffer_limit != 0 && out.size() > buffer_limit)) {
      put(status, 0x04, kInsufficientBuffer << 2);
      return;
    }
    memcpy(bs + bs_start, out.view().data(), out.size());
    for (uint32_t r = 0; r < height; ++r) memcpy(out_y + uint64_t{r} * out_pitch, &rec[r * w], w);
    for (uint32_t r = 0; r < height / 2; ++r) {
      for (uint32_t x = 0; x < cw; ++x) {
        out_c[uint64_t{r} * out_pitch + 2 * x] = rec[w * height + r * cw + x];
        out_c[uint64_t{r} * out_pitch + 2 * x + 1] = rec[w * height * 5 / 4 + r * cw + x];
      }
    }
    last_recon_y.assign(rec.begin(), rec.begin() + w * height);
    ++encoded;
    const uint32_t bytes = uint32_t(out.size());
    put(status, 0x04, 0);
    put(status, 0x08, (bytes + (bad_count ? 1 : 0)) * 8);
    put(status, 0x10, pic_type, 2);
    put(status, 0x12, uint32_t(slices.count()), 2);
    put(status, 0x16, uint32_t(stats.qp_sum / (mbw * mbh)), 2);
    put(status, 0x18, 5000 + mbw * mbh);
    put(status, 0x20, bs_start);
    put(status, 0x24, bs_start + bytes - 1);
    put(status, 0x28, uint32_t(stats.intra), 2);
    put(status, 0x2a, uint32_t(stats.inter + stats.skipped), 2);
  }

  // --- HEVC
  void execute_h265(const Channel& c) {
    auto value_of = [&](uint32_t m, uint32_t* v) {
      auto it = c.methods.find(m);
      if (it == c.methods.end()) return false;
      *v = it->second;
      return true;
    };
    uint32_t v = 0;
    if (!value_of(0x700, &v) || bits(v, 3, 0) != 7 || bits(v, 31, 24) != 0) violation("SET_CONTROL_PARAMS is not HEVC with CONSTQP");
    uint8_t* status = buffer(c, 0x718, 128, "status");
    const uint8_t* setup = buffer(c, 0x710, 1024, "picture setup");
    if (!status || !setup) return;
    last_setup.assign(setup, setup + 1024);
    uint32_t index = 0;
    (void)value_of(0x704, &index);
    put(status, 0x00, index);
    const uint32_t m = word(setup, 0x000);
    magics_seen.push_back(m);
    if (check_magic && m != magic) {
      ++mismatches;
      put(status, 0x04, kMagicMismatch << 2);
      return;
    }
    if (error_code != 0) {
      put(status, 0x04, error_code << 2);
      return;
    }
    const uint32_t width = half(setup, 0x024) + 1, height = half(setup, 0x026) + 1;
    if (width % 8 || height % 8 || width < 16 || height < 16) {
      violation("the coded size is not whole 8x8 coding blocks");
      return;
    }
    uint32_t pitch = 0, ref_pitch = 0, out_pitch = 0;
    check_surface(setup, 0x004, width, height, "refpic_cfg", &ref_pitch);
    check_surface(setup, 0x024, width, height, "input_cfg", &pitch);
    check_surface(setup, 0x044, width, height, "outputpic_cfg", &out_pitch);
    // sps_data at 0x064 (two words), pps_data at 0x06c (two words).
    const uint32_t sps0 = word(setup, 0x064), sps1 = word(setup, 0x068), pps0 = word(setup, 0x06c), pps1 = word(setup, 0x070);
    const uint32_t log2_poc = bits(sps0, 6, 3) + 4, log2_min_cb = bits(sps0, 8, 7) + 3, log2_ctb = bits(sps0, 10, 9) + 3;
    const uint32_t log2_min_tb = bits(sps0, 12, 11) + 2, log2_max_tb = bits(sps0, 14, 13) + 2;
    if (bits(sps0, 2, 0) != 1 || bits(sps0, 25, 20) != 0 || bits(sps0, 31, 25) != 0 || bits(sps1, 10, 0) != 0) violation("sps_data");
    if (bits(pps0, 7, 0) != 0 || bits(pps0, 9, 8) != 0 || bits(pps0, 17, 10) != 0 || bits(pps0, 18, 18) != 0 || bits(pps0, 20, 19) != 0 ||
        bits(pps0, 21, 21) != 0 || bits(pps0, 22, 22) != 1 || bits(pps0, 23, 23) != 1 || bits(pps0, 24, 24) != 1 || bits(pps0, 29, 25) != 0 ||
        bits(pps1, 25, 0) != 0) {
      violation("pps_data");
    }
    // rate control at 0x074: QP[3] at +1 in P, B, I order.
    const uint8_t qp_p = setup[0x075], qp_i = setup[0x077];
    // picture control at 0x0d4
    const uint32_t pc = 0x0d4;
    const uint32_t poc_lsb = half(setup, pc + 0xb2);
    const uint32_t slice_off = word(setup, pc + 0xb8), me_off = word(setup, pc + 0xbc), md_off = word(setup, pc + 0xc0), q_off = word(setup, pc + 0xc4);
    const uint32_t hist_size = word(setup, pc + 0xc8), bs_size = word(setup, pc + 0xcc), bs_start = word(setup, pc + 0xd0);
    const uint32_t flags = word(setup, pc + 0xd4), nal = word(setup, pc + 0xe8);
    const uint32_t pic_type = bits(flags, 1, 0);
    const uint32_t ctb = 1u << log2_ctb, ctbw = (width + ctb - 1) / ctb, ctbh = (height + ctb - 1) / ctb, ctbs = ctbw * ctbh;
    uint32_t ceil_log2 = 0;
    while ((1u << ceil_log2) < ctbs) ++ceil_log2;
    if (bits(flags, 2, 2) != 1 || bits(flags, 3, 3) != 0 || bits(flags, 13, 8) != ceil_log2 || bits(flags, 23, 14) != 0) violation("picture flags");
    if (bits(setup[pc + 0xb0], 1, 1) != 1) violation("pic_output_flag");
    if (pic_type != 3 && pic_type != 0) {
      violation("neither an IDR nor a P picture");
      return;
    }
    const bool inter = pic_type == 0;
    if (bits(nal, 0, 0) != 0 || bits(nal, 7, 7) != 1 || bits(nal, 13, 8) != (inter ? 1u : 19u) || bits(nal, 19, 14) != 0 || bits(nal, 22, 20) != 1) {
      violation("NAL unit fields or not four-byte start codes");
    }
    if (setup[pc + 0] != (inter ? 0 : 0xff)) violation("l0[0]");
    for (uint32_t i = 1; i < 8; ++i) {
      if (setup[pc + i] != 0xff) violation("l0 entry beyond the first");
    }
    for (uint32_t i = 0; i < 8; ++i) {
      if (setup[pc + 8 + i] != 0xff) violation("an l1 entry");
    }
    if (inter && (setup[pc + 0x10] != 1 || setup[pc + 0x1f8] != uint8_t(poc_lsb - 1))) violation("temp_dist_l0 / poc_entry_l0");
    const uint32_t rps = pc + 0xec;
    const uint32_t negative = half(setup, rps + 8), positive = half(setup, rps + 0xa), delta = half(setup, rps + 0xc) + 1, used = half(setup, rps + 0x2c);
    if (bits(setup[rps], 0, 0) != 0 || negative != (inter ? 1u : 0u) || positive != 0 || (inter && (delta != 1 || used != 1))) violation("short_term_rps");
    if (bits(word(setup, pc + 0x1b4), 6, 0) != (inter ? 1u : 0u)) violation("ref_pic_list_modification");
    if (setup[pc + 0xb4] != 0 || setup[pc + 0xb5] != 0 || setup[pc + 0xb6] != 0 || setup[pc + 0xb7] != 0) violation("more than one control");
    const uint8_t* base = setup;
    if (!arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + slice_off, 64) || !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + me_off, 192) ||
        !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + md_off, 128) || !arena_.device_range_ok(reinterpret_cast<uint64_t>(base) + q_off, 16) ||
        slice_off < 1024 || me_off < slice_off + 64 || md_off < me_off + 192 || q_off < md_off + 128) {
      violation("control offsets");
      return;
    }
    const uint8_t* slice = base + slice_off;
    const uint32_t s0 = word(slice, 0), s1 = word(slice, 4), s2 = word(slice, 8), s3 = word(slice, 0xc);
    const uint32_t qp = bits(s0, 26, 19);
    if (bits(s0, 18, 0) != ctbs) violation("slice num_ctus");
    if (qp != (inter ? qp_p : qp_i) || qp > 51) violation("slice QP is not the CONSTQP value");
    if (bits(s1, 0, 0) != 0 || bits(s1, 2, 1) != (inter ? 1u : 2u) || bits(s1, 8, 3) != 0 || bits(s1, 9, 9) != 1 || bits(s1, 17, 10) != 0 ||
        bits(s1, 25, 18) != 51 || bits(s1, 26, 26) != (inter ? 0u : 1u) || bits(s1, 28, 27) != 0) {
      violation("slice flags");
    }
    if (bits(s2, 18, 0) != 0 || bits(s3, 0, 0) != (inter ? 1u : 0u) || bits(s3, 10, 1) != 0 || bits(s3, 26, 11) != 0) violation("slice offsets or reference counts");
    for (uint32_t i = 0; i < 192; ++i) {
      if (base[me_off + i] != 0) {
        violation("motion control not zero");
        break;
      }
    }
    const uint8_t* md = base + md_off;
    if (bits(md[0x1c], 7, 3) != 0 || bits(md[0x1d], 7, 3) != 0 || md[0x1e] != 0) violation("a partition the SPS does not allow");
    if (bits(md[0x1c], 2, 0) != 7 || bits(md[0x1d], 2, 0) != 7 || bits(md[0x1f], 4, 0) != 0xf || bits(md[0x20], 4, 0) != 0x1f ||
        bits(md[0x21], 6, 3) != 0xf || bits(md[0x22], 0, 0) != (inter ? 1u : 0u)) {
      violation("mode decision enables");
    }

    // The buffers.
    const uint64_t luma = uint64_t{pitch} * height, chroma = uint64_t{pitch} * height / 2;
    uint8_t* in_y = buffer(c, 0x734, luma, "input luma");
    uint8_t* in_c = buffer(c, 0x740, chroma, "input chroma");
    uint8_t* out_y = buffer(c, 0x730, luma, "reconstruction luma");
    uint8_t* out_c = buffer(c, 0x74c, chroma, "reconstruction chroma");
    uint8_t* bs = buffer(c, 0x71c, bs_size, "bitstream");
    uint8_t* hist = buffer(c, 0x720, hist_size, "history");
    uint8_t* rc = buffer(c, 0x724, 256, "rate control state");
    uint8_t* ref_y = nullptr;
    uint8_t* ref_c = nullptr;
    if (inter) {
      ref_y = buffer(c, 0x400, luma, "reference luma");
      ref_c = buffer(c, 0x440, chroma, "reference chroma");
    } else if (c.methods.count(0x400) || c.methods.count(0x440)) {
      violation("a reference for an intra picture");
    }
    if (!in_y || !in_c || !out_y || !out_c || !bs || !hist || !rc || (inter && (!ref_y || !ref_c))) return;
    if (bs_start >= bs_size) {
      violation("bitstream_start_pos beyond the buffer");
      return;
    }
    rc[0] = uint8_t(rc[0] + 1);

    // The picture order count: only its LSB and the set's deltas reach the stream, so any count with that LSB will do (one above the
    // references' so that they stay at or above 0).
    const int32_t poc = inter ? int32_t(poc_lsb) + (int32_t(1) << log2_poc) : 0;
    if (!inter && poc_lsb != 0) violation("an IDR picture's POC LSB");

    const uint32_t w = width, cw = w / 2;
    auto split = [&](const uint8_t* y, const uint8_t* uv, uint32_t p, std::vector<uint16_t>& out) {
      out.assign(uint64_t{w} * height * 3 / 2, 0);
      for (uint32_t r = 0; r < height; ++r) {
        for (uint32_t x = 0; x < w; ++x) out[r * w + x] = y[uint64_t{r} * p + x];
      }
      for (uint32_t r = 0; r < height / 2; ++r) {
        for (uint32_t x = 0; x < cw; ++x) {
          out[w * height + r * cw + x] = uv[uint64_t{r} * p + 2 * x];
          out[w * height * 5 / 4 + r * cw + x] = uv[uint64_t{r} * p + 2 * x + 1];
        }
      }
    };
    auto planes = [&](std::vector<uint16_t>& p) {
      return hardware::EncPlanes16{ArrayView<const uint16_t>(p.data(), w * height), ArrayView<const uint16_t>(p.data() + w * height, cw * height / 2),
                                   ArrayView<const uint16_t>(p.data() + w * height * 5 / 4, cw * height / 2), w, height};
    };
    std::vector<uint16_t> src, ref, rec(uint64_t{w} * height * 3 / 2);
    split(in_y, in_c, pitch, src);
    hardware::H265EncReference reference;
    const uint8_t list0[1] = {0};
    hardware::H265EncPicture pic;
    pic.seq.width = w;
    pic.seq.height = height;
    pic.seq.bit_depth = 8;
    pic.seq.log2_ctb = uint8_t(log2_ctb);
    pic.seq.log2_min_cb = uint8_t(log2_min_cb);
    pic.seq.log2_min_tb = uint8_t(log2_min_tb);
    pic.seq.log2_max_tb = uint8_t(log2_max_tb);
    pic.seq.max_th_depth_inter = uint8_t(bits(sps0, 17, 16));
    pic.seq.max_th_depth_intra = uint8_t(bits(sps0, 19, 18));
    pic.seq.log2_max_poc_lsb = uint8_t(log2_poc);
    pic.seq.loop_filter_across_slices = true;
    pic.type = inter ? hardware::H265EncFrameType::P : hardware::H265EncFrameType::Idr;
    pic.poc = poc;
    pic.reference = true;
    if (inter) {
      split(ref_y, ref_c, ref_pitch, ref);
      reference.picture = planes(ref);
      reference.poc = poc - int32_t(delta);
      pic.dpb = ArrayView<const hardware::H265EncReference>(&reference, 1);
      pic.list[0] = ArrayView<const uint8_t>(list0, 1);
    }
    pic.qp = int8_t(qp);
    ByteBuffer out(heap_);
    List<hardware::H265EncSlice> slices(heap_);
    hardware::EncStatistics stats;
    const hardware::EncWritablePlanes16 recon{ArrayView<uint16_t>(rec.data(), w * height), ArrayView<uint16_t>(rec.data() + w * height, cw * height / 2),
                                              ArrayView<uint16_t>(rec.data() + w * height * 5 / 4, cw * height / 2), w, height};
    if (hevc_encoder_.encode(pic, planes(src), recon, &out, &slices, &stats) != hardware::H265EncResult::Ok) {
      violation("the picture could not be coded");
      return;
    }
    if (out.size() > bs_size - bs_start || (buffer_limit != 0 && out.size() > buffer_limit)) {
      put(status, 0x04, kInsufficientBuffer << 2);
      return;
    }
    memcpy(bs + bs_start, out.view().data(), out.size());
    for (uint32_t r = 0; r < height; ++r) {
      for (uint32_t x = 0; x < w; ++x) out_y[uint64_t{r} * out_pitch + x] = uint8_t(rec[r * w + x]);
    }
    for (uint32_t r = 0; r < height / 2; ++r) {
      for (uint32_t x = 0; x < cw; ++x) {
        out_c[uint64_t{r} * out_pitch + 2 * x] = uint8_t(rec[w * height + r * cw + x]);
        out_c[uint64_t{r} * out_pitch + 2 * x + 1] = uint8_t(rec[w * height * 5 / 4 + r * cw + x]);
      }
    }
    last_recon_y.assign(uint64_t{w} * height, 0);
    for (uint64_t i = 0; i < last_recon_y.size(); ++i) last_recon_y[i] = uint8_t(rec[i]);
    recons.push_back(last_recon_y);
    hevc_coded_width = w;
    ++encoded;
    const uint32_t bytes = uint32_t(out.size());
    put(status, 0x04, 0);
    put(status, 0x08, (bytes + (bad_count ? 1 : 0)) * 8);
    put(status, 0x10, pic_type, 2);
    put(status, 0x12, uint32_t(slices.count()), 2);
    put(status, 0x16, uint32_t(stats.units ? stats.qp_sum / stats.units : qp), 2);
    put(status, 0x18, 5000 + ctbs);
    put(status, 0x20, bs_start);
    put(status, 0x24, bs_start + bytes - 1);
    put(status, 0x38, uint32_t(stats.intra));                   // intra_cu8x8_count
    put(status, 0x3c, uint32_t(stats.inter + stats.skipped));   // inter_cu8x8_count
  }


  DmaArena& arena_;
  uint32_t class_;
  DmaArena heap_;   // (the model's own memory: the unit's allocation failures are not the model's)
  hardware::H264PictureEncoder encoder_;
  hardware::H265PictureEncoder hevc_encoder_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
