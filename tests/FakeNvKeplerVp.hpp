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

// The three VP5 engines as NVIDIA's firmware presents them to a channel (docs/Hardware/Nvidia/NVE0Kepler.Video.md), written from the
// document and not from the unit's code, for FakeNvKeplerHost::other_class. It decodes nothing: it checks what each stage is handed and
// leaves marks the next stage checks, so a test can follow every picture through the pipeline.
//
//   - Every class: the codec select and watchdog (0x0200, 0x0204), the semaphore words (0x0240-0x0248), EXECUTE (0x0300, bit 0: release
//     the payload when done) and the release-only method 0x0304; the methods' last values are kept.
//   - MSVLD (0x95b1, 5): reads the stream parameters (0x0704 << 8: the stream length), the raw stream (0x0708 << 8): counts the slices
//     behind 00 00 01 start codes up to the end sequence and compares that with the command word's slice count (bits 15:4 and bit 20)
//     and the end sequence with the H.264 marker; checks that the bitstream buffer and the intermediate buffer (0x0404 << 8) are mapped
//     with kind 0xfe; writes the BSP half of the status area (0x070c << 8, 7: sequence, length, status 2) and a record into the
//     intermediate buffer (magic, frame sequence number, slices).
//   - MSPDEC (0x95b2, 6): reads the VP picture parameters (0x0710 << 8), the intermediate record (0x0714 << 8; its sequence must be the
//     job's, 0x0704), and each reference entry r of 6.2 with its slot address (0x0730, 0x0734, 0x0400 + (r - 2) * 4): the slot must hold
//     a picture the model painted whose field order counts are the entry's for every field the entry marks as a reference. Then it
//     paints the target slot (0x072c): for each field the picture decodes (a frame: both; a field: bottom_field_flag's) a record
//     (magic, order count, sequence) at the field's luma plane (+0 or + y2 of 0x0c-0x20) and chroma plane; the VP half of the status area.
//   - MSPPP (0x90b3, 8): reads the slot's four planes (0x0708-0x0714) and fills each field's layer of the output surfaces (0x0718-0x0724,
//     block linear with 2-GOB blocks, the layout a mapping with the surface's kind shows the CPU, NVC0Fermi.md 9.8; out_stride of 0x0700 *
//     16 bytes wide, mb(h) of 0x0704 * 8 rows of luma and * 4 of chroma): luma value(order count), chroma value ^ 0x5a / value ^ 0x3c, and the
//     order count itself, little endian, in the first four bytes of the layer's first row. A field without a painted picture is counted.
//   - MPEG-1/2 and VC-1 (codec select 1 and 2): BSP checks the end sequence of the stream type (0xb7010000, 0x0a010000), counts the
//     slices (MPEG: start codes 0x01-0xaf; VC-1: frame, field and slice start codes 0x0d, 0x0c, 0x0b, or one frame without any) and
//     the bit-plane buffer (0x0410, kind 0xfe, 0x0414 = 0x400); VP takes the plane offsets of 6.2 (MPEG at 0x0c, VC-1 at 0x14), the
//     structure (MPEG 0x32; VC-1 a whole frame), reads which picture (frame sequence number) the slots of entries 0 and 1 (0x0730,
//     0x0734) hold in their top field and paints the target with the job's frame sequence number as its "order count" (anchor_jobs
//     records each job); PPP checks the mode against the codec select (0x1412 with select 2) and keeps VC-1's 0x0400 word.
#pragma once
#include <stdint.h>
#include <map>
#include <optional>
#include <vector>
#include "FakeNvKeplerHost.hpp"

namespace nvktest {

class FakeNvKeplerVp {
 public:
  static constexpr uint32_t kMsvld = 0x95b1, kMspdec = 0x95b2, kMsppp = 0x90b3;
  static constexpr uint32_t kPicture = 0x56504631;   // a painted field record
  static constexpr uint32_t kBspRecord = 0x42535030;
  static uint8_t value(int32_t poc) { return static_cast<uint8_t>(poc * 2 + 1); }   // odd: never the grey of a failed picture

  int bsp_jobs = 0, vp_jobs = 0, ppp_jobs = 0, probes = 0;
  int slice_mismatches = 0;   // the command's slice count is not the stream's
  int bad_streams = 0;        // no end sequence, a length past the buffer
  int wrong_kind = 0;         // a decode buffer not mapped with kind 0xfe
  int order_errors = 0;       // VP ran before BSP wrote its record, or for another frame
  int missing_references = 0, bad_references = 0;
  int references_checked = 0;   // reference fields compared with the slot's mark
  int missing_fields = 0;     // PPP met a field VP never painted
  int unknown = 0;            // a method the model does not know
  std::vector<std::pair<int32_t, int32_t>> decoded;   // (field order counts) of each VP job, top and bottom (a field: its own twice)
  // An MPEG-1/2 or VC-1 VP job: its frame sequence number, picture_coding_type (MPEG; VC-1 0), structure, and the frame sequence
  // number of the picture in the top field of the slots of entries 0 and 1 (-1: nothing painted there, the null slot).
  struct AnchorJob {
    uint32_t sequence = 0, coding_type = 0, structure = 3;
    int64_t ref[2] = {-1, -1};
  };
  std::vector<AnchorJob> anchor_jobs;
  std::vector<uint32_t> ppp_pquant;   // VC-1 PPP jobs: method 0x0400

  // The hook for FakeNvKeplerHost::other_class.
  bool method(FakeNvKeplerHost& host, uint32_t cls, uint32_t method, uint32_t data) {
    if (cls != kMsvld && cls != kMspdec && cls != kMsppp) return false;
    std::map<uint32_t, uint32_t>& st = state_[cls];
    st[method] = data;
    if (method == 0x0304) {
      release(host, st);
      ++probes;
      return true;
    }
    if (method != 0x0300) return true;
    if (cls == kMsvld) bsp(host, st);
    if (cls == kMspdec) vp(host, st);
    if (cls == kMsppp) ppp(host, st);
    if ((data & 1) != 0) release(host, st);
    return true;
  }

 private:
  static uint32_t get(const std::map<uint32_t, uint32_t>& st, uint32_t m) {
    const auto it = st.find(m);
    return it == st.end() ? 0 : it->second;
  }
  static void release(FakeNvKeplerHost& host, const std::map<uint32_t, uint32_t>& st) {
    host.write_va((uint64_t{get(st, 0x240) & 0xff} << 32) | get(st, 0x244), get(st, 0x248));
  }
  void check_kind(FakeNvKeplerHost& host, uint64_t va) {
    const std::optional<KeplerPte> p = host.pte(va);
    if (!p || p->kind != 0xfe) ++wrong_kind;
  }
  static uint32_t r32(FakeNvKeplerHost& host, uint64_t va) { return host.read_va(va); }
  static void w32(FakeNvKeplerHost& host, uint64_t va, uint32_t v) { host.write_va(va, v); }
  static void w16(FakeNvKeplerHost& host, uint64_t va, uint16_t v) {
    host.write_byte(va, static_cast<uint8_t>(v));
    host.write_byte(va + 1, static_cast<uint8_t>(v >> 8));
  }

  void bsp(FakeNvKeplerHost& host, const std::map<uint32_t, uint32_t>& st) {
    ++bsp_jobs;
    const uint32_t command = get(st, 0x700), sequence = get(st, 0x710);
    const uint64_t params = uint64_t{get(st, 0x704)} << 8, stream = uint64_t{get(st, 0x708)} << 8, status = uint64_t{get(st, 0x70c)} << 8;
    const uint64_t inter = uint64_t{get(st, 0x404)} << 8;
    check_kind(host, stream);
    check_kind(host, inter);
    const uint32_t length = r32(host, params) & 0xffffff;
    std::vector<uint8_t> bytes(length);
    for (uint32_t i = 0; i < length; ++i) bytes[i] = host.read_byte(stream + i);
    // The end sequence: marker, 0, marker, 0 (H.264: 0x0b010000).
    const auto word = [&](uint32_t at) { return bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16 | uint32_t(bytes[at + 3]) << 24; };
    const uint32_t type = command & 0xf, select = get(st, 0x200);
    const uint32_t marker = type <= 1 ? 0xb7010000u : type == 2 ? 0x0a010000u : 0x0b010000u;
    const bool selected = type <= 1 ? select == 1 : type == 2 ? select == 2 : type == 3 && select == 3;
    uint32_t slices = 0;
    if (length < 16 || word(length - 16) != marker || word(length - 12) != 0 || word(length - 8) != marker || word(length - 4) != 0) {
      ++bad_streams;
    } else {
      for (uint32_t i = 0; i + 3 < length - 16; ++i) {
        if (bytes[i] != 0 || bytes[i + 1] != 0 || bytes[i + 2] != 1) continue;
        const uint8_t code = bytes[i + 3];
        slices += type == 3 ? code != 0x0b : type == 2 ? code >= 0x0b && code <= 0x0d : code >= 0x01 && code <= 0xaf;
      }
      if (type == 2 && slices == 0) slices = 1;   // a Main profile frame has no start codes
    }
    if (type != 3) {
      check_kind(host, uint64_t{get(st, 0x410)} << 8);
      if (get(st, 0x414) != 0x400) ++unknown;
    }
    const uint32_t commanded = ((command >> 4) & 0xfff) | (((command >> 20) & 1) << 12);
    if (!selected || commanded != slices) ++slice_mismatches;
    w32(host, inter, kBspRecord);
    w32(host, inter + 4, sequence);
    w32(host, inter + 8, slices);
    w32(host, status, sequence);
    w32(host, status + 4, length);
    w32(host, status + 0x08 + 4 * (sequence & 15), 2);
  }

  // The slot address of reference entry r (6.3 steps 3 and 4).
  uint64_t reference_slot(const std::map<uint32_t, uint32_t>& st, uint32_t r) const {
    const uint32_t m = r == 0 ? 0x730 : r == 1 ? 0x734 : 0x400 + (r - 2) * 4;
    return uint64_t{get(st, m)} << 8;
  }

  // MPEG-1/2 (codec select 1) and VC-1 (2): the jobs whose pictures are named by their frame sequence numbers.
  void vp_anchor(FakeNvKeplerHost& host, const std::map<uint32_t, uint32_t>& st, uint32_t codec) {
    const uint32_t sequence = get(st, 0x704), command = get(st, 0x700);
    const uint64_t pic = uint64_t{get(st, 0x710)} << 8, inter = uint64_t{get(st, 0x714)} << 8, status = uint64_t{get(st, 0x724)} << 8;
    const uint64_t target = uint64_t{get(st, 0x72c)} << 8;
    check_kind(host, target);
    if (codec == 1 ? command != 0x1010 && command != 0x1011 : command != 0x12) ++unknown;
    if (r32(host, inter) != kBspRecord || r32(host, inter + 4) != sequence) ++order_errors;
    const uint32_t base = codec == 1 ? 0x0c : 0x14;
    const uint64_t luma_f1 = uint64_t{r32(host, pic + base + 4)} << 8, chroma_f0 = uint64_t{r32(host, pic + base + 12)} << 8,
                   chroma_f1 = uint64_t{r32(host, pic + base + 16)} << 8;
    const uint32_t mb_h = codec == 1 ? r32(host, pic) >> 16 : (r32(host, pic + 0x2c) >> 16) / 16;
    AnchorJob job;
    job.sequence = sequence;
    job.structure = codec == 1 ? r32(host, pic + 0x30) >> 16 : 3;
    job.coding_type = codec == 1 ? r32(host, pic + 0x4c) : 0;
    for (uint32_t r = 0; r < 2; ++r) {
      const uint64_t slot = reference_slot(st, r);
      ++references_checked;
      if (r32(host, slot) == kPicture) job.ref[r] = r32(host, slot + 8);
    }
    anchor_jobs.push_back(job);
    for (uint32_t f = 0; f < 2; ++f) {
      if (job.structure != 3 && f != job.structure - 1) continue;
      for (const uint64_t plane : {target + (f == 0 ? 0 : luma_f1), target + (f == 0 ? chroma_f0 : chroma_f1)}) {
        w32(host, plane, kPicture);
        w32(host, plane + 4, sequence);
        w32(host, plane + 8, sequence);
      }
    }
    decoded.emplace_back(static_cast<int32_t>(sequence), static_cast<int32_t>(sequence));
    w32(host, status + 0x100, sequence);
    w32(host, status + 0x108 + 4 * (sequence & 15), 1);
    w16(host, status + 0x148 + 2 * (sequence & 15), static_cast<uint16_t>(mb_h));
    w32(host, status + 0x168, 0xff);
  }

  void vp(FakeNvKeplerHost& host, const std::map<uint32_t, uint32_t>& st) {
    ++vp_jobs;
    const uint32_t codec = get(st, 0x200);
    if (codec == 1 || codec == 2) {
      vp_anchor(host, st, codec);
      return;
    }
    const uint32_t sequence = get(st, 0x704);
    const uint64_t pic = uint64_t{get(st, 0x710)} << 8, inter = uint64_t{get(st, 0x714)} << 8, status = uint64_t{get(st, 0x724)} << 8;
    const uint64_t target = uint64_t{get(st, 0x72c)} << 8;
    check_kind(host, target);
    if (r32(host, inter) != kBspRecord || r32(host, inter + 4) != sequence) ++order_errors;
    const uint64_t luma_f1 = uint64_t{r32(host, pic + 0x10)} << 8, chroma_f0 = uint64_t{r32(host, pic + 0x18)} << 8,
                   chroma_f1 = uint64_t{r32(host, pic + 0x1c)} << 8;
    const uint32_t mb_h = r32(host, pic) >> 16;
    for (uint32_t r = 0; r < 16; ++r) {
      const uint64_t e = pic + 0x40 + r * 16;
      const uint32_t w = r32(host, e);
      if (w == 0) continue;
      const int32_t poc[2] = {static_cast<int32_t>(r32(host, e + 4)), static_cast<int32_t>(r32(host, e + 8))};
      const bool fields = (w >> 16) & 1;
      const bool used[2] = {fields ? ((w >> 17) & 0xf) != 0 : ((w >> 12) & 1) != 0, fields ? ((w >> 21) & 0xf) != 0 : ((w >> 13) & 1) != 0};
      const uint64_t slot = reference_slot(st, r);
      for (uint32_t f = 0; f < 2; ++f) {
        if (!used[f]) continue;
        const uint64_t at = slot + (f == 0 ? 0 : luma_f1);
        ++references_checked;
        if (r32(host, at) != kPicture) ++missing_references;
        else if (static_cast<int32_t>(r32(host, at + 4)) != poc[f]) ++bad_references;
      }
    }
    const uint32_t flags = r32(host, pic + 0x30);
    const bool field_pic = (flags >> 5) & 1, bottom = (flags >> 6) & 1;
    const int32_t top_poc = static_cast<int32_t>(r32(host, pic + 0x38)), bottom_poc = static_cast<int32_t>(r32(host, pic + 0x3c));
    for (uint32_t f = 0; f < 2; ++f) {
      if (field_pic && f != (bottom ? 1u : 0u)) continue;
      const int32_t poc = f == 0 ? top_poc : bottom_poc;
      for (const uint64_t plane : {target + (f == 0 ? 0 : luma_f1), target + (f == 0 ? chroma_f0 : chroma_f1)}) {
        w32(host, plane, kPicture);
        w32(host, plane + 4, static_cast<uint32_t>(poc));
        w32(host, plane + 8, sequence);
      }
    }
    decoded.emplace_back(field_pic && bottom ? bottom_poc : top_poc, field_pic && !bottom ? top_poc : bottom_poc);
    w32(host, status + 0x100, sequence);
    w32(host, status + 0x108 + 4 * (sequence & 15), 1);
    w16(host, status + 0x148 + 2 * (sequence & 15), static_cast<uint16_t>(mb_h));
    w32(host, status + 0x168, 0xff);
  }

  // Fills `rows` x `width` bytes of a block-linear layer (2-GOB blocks) with `fill(x)`, page by page.
  template <typename Fill>
  void paint(FakeNvKeplerHost& host, uint64_t layer, uint32_t width, uint32_t rows, Fill&& fill) {
    check_kind(host, layer);
    uint8_t* vram = host.vram().data();
    for (uint32_t y = 0; y < rows; ++y) {
      for (uint32_t x = 0; x < width; x += 64) {
        const uint64_t va = layer + FakeNvKeplerHost::blocklinear_byte_offset(width, 1, x, y);   // 64 bytes of one GOB row
        const std::optional<uint64_t> p = host.physical(va, true);
        if (!p) {
          ++host.errors;
          return;
        }
        for (uint32_t k = 0; k < 64 && x + k < width; ++k) vram[*p + k] = fill(x + k);
      }
    }
  }

  void ppp(FakeNvKeplerHost& host, const std::map<uint32_t, uint32_t>& st) {
    ++ppp_jobs;
    const uint32_t mode = get(st, 0x700), in = get(st, 0x704);
    const uint32_t m = mode & 0xffff, select = get(st, 0x200);
    if (m < 0x1410 || m > 0x1413 || (select == 2) != (m == 0x1412) || (select != 2 && select != 3) || get(st, 0x738) != 0x10) ++unknown;
    if (m == 0x1412) ppp_pquant.push_back(get(st, 0x400));
    const uint32_t width = (mode >> 24) * 16, mb_h = (in >> 8) & 0xff;
    const uint64_t luma_in[2] = {uint64_t{get(st, 0x708)} << 8, uint64_t{get(st, 0x70c)} << 8};
    const uint64_t luma_out[2] = {uint64_t{get(st, 0x718)} << 8, uint64_t{get(st, 0x71c)} << 8};
    const uint64_t chroma_out[2] = {uint64_t{get(st, 0x720)} << 8, uint64_t{get(st, 0x724)} << 8};
    for (uint32_t f = 0; f < 2; ++f) {
      if (r32(host, luma_in[f]) != kPicture) {
        ++missing_fields;
        continue;
      }
      const int32_t poc = static_cast<int32_t>(r32(host, luma_in[f] + 4));
      const uint8_t v = value(poc);
      paint(host, luma_out[f], width, mb_h * 8, [&](uint32_t) { return v; });
      paint(host, chroma_out[f], width, mb_h * 4, [&](uint32_t x) { return static_cast<uint8_t>((x & 1) == 0 ? v ^ 0x5a : v ^ 0x3c); });
      for (uint32_t k = 0; k < 4; ++k) host.write_byte(luma_out[f] + k, static_cast<uint8_t>(static_cast<uint32_t>(poc) >> (8 * k)));
    }
  }

  std::map<uint32_t, std::map<uint32_t, uint32_t>> state_;
};

}  // namespace nvktest
