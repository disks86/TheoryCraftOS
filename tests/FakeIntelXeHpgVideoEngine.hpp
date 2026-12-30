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

// A model of a VCS engine running long-format AVC batches (IntelXeHpgVideoSession's IXeHpgVideoEngine), for host tests. It owns the
// memory it hands out (GPU addresses from 0x8000'0000 with an unmapped 64 KiB gap behind every buffer), walks the batch command by
// command and refuses any address outside its buffers, and "decodes" each picture with the system's CPU decoder in DXVA mode
// (H264Decoder::decode_external) from nothing but what the batch says:
//
//  - MFX_PIPE_BUF_ADDR_STATE: the destination surface and the 16 frame-store surfaces;
//  - MFX_SURFACE_STATE: the destination's pitch and chroma row;
//  - MFX_IND_OBJ_BASE_ADDR_STATE: the bitstream; MFD_AVC_BSD_OBJECT: each slice's bytes in it;
//  - MFX_AVC_DIRECTMODE_STATE: the order counts of the frame stores and of the picture;
//  - MFX_AVC_REF_IDX_STATE: which frame stores the slices reference, long-term or not, and as which fields.
//
// What the batch does not say (which fields of a frame store are references, short- or long-term, their FrameNum or LongTermFrameIdx,
// which stores are "non-existing" frames of a frame_num gap) the model takes from its own copy of the reference marking, kept from the
// slice headers of the slices the batch names, matched to the stores by their order counts.
// The CPU decoder builds each slice's reference lists from those references; the model checks them entry by entry against the
// MFX_AVC_REF_IDX_STATE lists of the batch (order count and long-term status), then writes the decoded frame as NV12 into the
// destination and executes the status stores (MI_STORE_DATA_IMM, MI_STORE_REGISTER_MEM with the MFX registers it models). Faults can be
// injected per batch: a failed run, a dead engine, an error flag, a missing end tag, an allocation that fails.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoSession.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

namespace xehpg_video_test {

using namespace hardware;
using namespace hardware::intel_xehpg;

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? aligned_alloc(64, (size + 63) & ~uint64_t{63}) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size == 0) return nullptr;
    const uint64_t a = alignment < 64 ? 64 : alignment;
    return aligned_alloc(a, (size + a - 1) & ~(a - 1));
  }
  void deallocate(void* p) override { free(p); }
};

// The value of a field of the generated tables in a command's dwords (fields up to 64 bits).
inline uint64_t field(const uint32_t* d, Field f) {
  uint64_t raw = d[f.dword];
  if (f.lo + f.width > 32) raw |= uint64_t{d[f.dword + 1]} << 32;
  const uint64_t mask = f.width >= 64 ? ~uint64_t{0} : ((uint64_t{1} << f.width) - 1);
  if (f.kind == FieldKind::InPlace) return raw & (mask << f.lo) & ~((uint64_t{1} << f.lo) - 1);
  return (raw >> f.lo) & mask;
}

class FakeVideoEngine final : public IXeHpgVideoEngine {
 public:
  explicit FakeVideoEngine(allocators::IAllocator& allocator, const XeHpgIdentity& identity)
      : identity_(identity), cpu_(allocator), parser_(allocator) {
    h264::PictureInfo* slots[h264::kMaxPictures];
    for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &mirror_pics_[i];
    mirror_.attach(slots, h264::kMaxPictures);
    cpu_.set_slice_observer([](void* self, const H264Decoder::SliceRefs& refs) { static_cast<FakeVideoEngine*>(self)->observed_.push_back(refs); },
                            this);
  }

  const XeHpgIdentity& identity() const override { return identity_; }
  uint32_t vcs_instance() const override { return instance; }
  bool ggtt_addresses() const override { return false; }
  uint8_t mocs() const override { return 3; }

  XeHpgStatus allocate(uint64_t bytes, XeHpgVideoBuffer* out) override {
    ++allocations;
    if (fail_allocation_at != 0 && allocations == fail_allocation_at) return XeHpgStatus::OutOfMemory;
    if (bytes == 0 || bytes % 4096 != 0) {
      problem("allocation of " + std::to_string(bytes) + " bytes");
      return XeHpgStatus::BadArgument;
    }
    Buffer b;
    b.gpu = next_;
    b.bytes.assign(bytes, 0);
    next_ += bytes + 0x10000;
    b.handle = ++handles_;
    out->cpu = ByteView(b.bytes.data(), b.bytes.size());
    out->gpu = b.gpu;
    out->handle = b.handle;
    buffers_[b.gpu] = std::move(b);
    ++live;
    return XeHpgStatus::Ok;
  }
  void release(XeHpgVideoBuffer* buffer) override {
    auto it = buffers_.find(buffer->gpu);
    if (it == buffers_.end() || it->second.handle != buffer->handle) problem("release of a buffer the engine did not give");
    else {
      buffers_.erase(it);
      --live;
    }
    *buffer = XeHpgVideoBuffer();
  }

  XeHpgStatus run(const XeHpgVideoBuffer& batch, uint64_t dwords) override {
    ++runs;
    if (dead) return XeHpgStatus::Dead;
    if (dead_at != 0 && runs == dead_at) {
      dead = true;
      return XeHpgStatus::Dead;
    }
    if (fail_at != 0 && runs == fail_at) return XeHpgStatus::Invalid;
    if (dwords * 4 > batch.cpu.size()) {
      problem("batch longer than its buffer");
      return XeHpgStatus::Invalid;
    }
    ArrayView<uint32_t> words;
    if (!batch.cpu.try_cast<uint32_t>(&words)) return XeHpgStatus::Invalid;
    return execute(words.first(dwords)) ? XeHpgStatus::Ok : XeHpgStatus::Invalid;
  }

  // Faults (1-based numbers of run() / allocate() calls; 0 = none).
  uint32_t fail_at = 0, dead_at = 0, error_at = 0, no_end_tag_at = 0, fail_allocation_at = 0;
  bool dead = false;
  uint32_t instance = 0;
  uint32_t runs = 0, allocations = 0, live = 0, decoded = 0, lists_checked = 0;
  std::vector<std::string> problems;
  std::vector<uint8_t> parameter_sets;   // Annex B SPS and PPS for length-prefixed input (the bitstream has none)
  std::vector<std::string> notes;   // pictures the CPU decoder could not decode from the batch (an error flag, not a driver fault)

 private:
  struct SliceLists {
    uint8_t entries[2][32];
    bool has[2];
  };
  struct Buffer {
    uint64_t gpu = 0;
    uint64_t handle = 0;
    std::vector<uint8_t> bytes;
  };

  void problem(const std::string& what) { problems.push_back(what); }

  uint8_t* at(uint64_t gpu, uint64_t bytes) {
    auto it = buffers_.upper_bound(gpu);
    if (it == buffers_.begin()) return nullptr;
    --it;
    Buffer& b = it->second;
    if (gpu < b.gpu || gpu - b.gpu > b.bytes.size() || bytes > b.bytes.size() - (gpu - b.gpu)) return nullptr;
    return b.bytes.data() + (gpu - b.gpu);
  }

  static uint32_t length(uint32_t d) {
    const uint32_t type = d >> 29;
    if (type == 0) {
      const uint32_t op = (d >> 23) & 0x3f;
      return op < 0x10 ? 1 : (d & 0xff) + 2;
    }
    if (type == 3 && ((d >> 27) & 3) == 1) return 1;   // MFX_WAIT
    return (d & 0xfff) + 2;
  }

  bool execute(ArrayView<uint32_t> w) {
    uint64_t dest = 0, bitstream = 0, refs[16] = {};
    uint32_t pitch = 0, uv_row = 0;
    int32_t pocs[34] = {};
    bool have_pocs = false;
    std::vector<SliceLists> lists;
    SliceLists pending = {};
    uint64_t data_end = 0;
    std::vector<std::pair<uint64_t, uint64_t>> ranges;   // the slices' bytes in the bitstream (MFD_AVC_BSD_OBJECT)
    struct Store {
      uint64_t address;
      uint32_t value;
      bool error_register;
    };
    std::vector<Store> stores;   // MI_STORE_DATA_IMM and MI_STORE_REGISTER_MEM, in order
    bool ended = false, decoded_here = false;
    uint64_t i = 0;
    uint32_t error_register = 0;
    if (!vdbox_register(instance, video_frame_plan(intel_xehpg::VideoCodec::Avc).status[0], &error_register)) return false;
    while (i < w.size()) {
      const uint32_t* d = w.data() + i;
      const uint32_t len = length(d[0]);
      if (len > w.size() - i) {
        problem("command runs past the batch");
        return false;
      }
      const uint32_t header16 = d[0] >> 16;
      if (d[0] == 0x05000000u) {
        ended = true;
        break;
      }
      if ((d[0] >> 29) == 0) {
        const uint32_t op = (d[0] >> 23) & 0x3f;
        if (op == 0x20) stores.push_back({uint64_t{d[1]} | (uint64_t{d[2]} << 32), d[3], false});
        // MFX_ERROR_FLAG, MFX_FRAME_CRC and MFX_MB_COUNT read 0, the error flag 1 for a picture that did not decode.
        if (op == 0x24) stores.push_back({uint64_t{d[2]} | (uint64_t{d[3]} << 32), 0u, d[1] == error_register});
      } else if (header16 == (vcmd::mfx_pipe_buf_addr_state::kHeader >> 16)) {
        namespace pb = vcmd::mfx_pipe_buf_addr_state;
        dest = field(d, pb::kPostDeblockingDestinationAddress);
        for (uint32_t k = 0; k < 16; ++k) {
          const uint32_t dw = pb::element0::kStartBit / 32 + 2 * k;
          refs[k] = (uint64_t{d[dw]} | (uint64_t{d[dw + 1]} << 32)) & 0xffff'ffff'ffc0ull;
        }
      } else if (header16 == (vcmd::mfx_surface_state::kHeader >> 16)) {
        pitch = static_cast<uint32_t>(field(d, vcmd::mfx_surface_state::kSurfacePitch)) + 1;
        uv_row = static_cast<uint32_t>(field(d, vcmd::mfx_surface_state::kYOffsetForUCb));
      } else if (header16 == (vcmd::mfx_ind_obj_base_addr_state::kHeader >> 16)) {
        bitstream = field(d, vcmd::mfx_ind_obj_base_addr_state::kMfxIndirectBitstreamObjectAddress);
      } else if (header16 == (vcmd::mfx_avc_directmode_state::kHeader >> 16)) {
        const uint32_t first = vcmd::mfx_avc_directmode_state::element1::kStartBit / 32;
        for (uint32_t k = 0; k < 34; ++k) pocs[k] = static_cast<int32_t>(d[first + k]);
        have_pocs = true;
      } else if (header16 == (vcmd::mfx_avc_ref_idx_state::kHeader >> 16)) {
        const uint32_t list = d[1] & 1;
        for (uint32_t k = 0; k < 32; ++k) pending.entries[list][k] = static_cast<uint8_t>(d[2 + k / 4] >> (8 * (k % 4)));
        pending.has[list] = true;
      } else if (header16 == (vcmd::mfd_avc_bsd_object::kHeader >> 16)) {
        const uint64_t bytes = field(d, vcmd::mfd_avc_bsd_object::kIndirectBsdDataLength);
        const uint64_t start = field(d, vcmd::mfd_avc_bsd_object::kIndirectBsdDataStartAddress);
        if (bytes != 0) {
          lists.push_back(pending);
          ranges.push_back({start, bytes});
          if (start + bytes > data_end) data_end = start + bytes;
        }
        pending = {};
      }
      i += len;
    }
    if (!ended) {
      problem("no MI_BATCH_BUFFER_END");
      return false;
    }
    // The picture.
    if (dest != 0) {
      if (!have_pocs || bitstream == 0 || pitch == 0 || uv_row == 0 || data_end == 0) {
        problem("picture state missing");
        return false;
      }
      const uint8_t* stream = at(bitstream, data_end);
      if (!stream) {
        problem("bitstream outside the engine's memory");
        return false;
      }
      // What the engine reads: the slices the BSD objects name, each a NAL unit. (The CPU decoder takes Annex B with the parameter sets:
      // those the test gave the engine, else the bytes of the bitstream before the first slice, where an Annex B packet has them.)
      std::vector<uint8_t> annexb;
      if (!parameter_sets.empty()) annexb = parameter_sets;
      else if (ranges[0].first <= data_end) annexb.assign(stream, stream + ranges[0].first);
      for (const auto& r : ranges) {
        annexb.insert(annexb.end(), {0, 0, 0, 1});
        annexb.insert(annexb.end(), stream + r.first, stream + r.first + r.second);
      }
      decoded_here = decode(ConstByteView(annexb.data(), annexb.size()), dest, refs, pocs, lists, pitch, uv_row);
    }
    // The stores, in order; the end tag (the last store) left out on request.
    for (size_t k = 0; k < stores.size(); ++k) {
      if (no_end_tag_at == runs && k + 1 == stores.size()) break;
      uint8_t* p = at(stores[k].address, 4);
      if (!p) {
        problem("store outside the engine's memory");
        return false;
      }
      uint32_t v = stores[k].value;
      if (stores[k].error_register && dest != 0 && (!decoded_here || error_at == runs)) v = 1;
      memcpy(p, &v, 4);
    }
    return true;
  }

  bool decode(ConstByteView stream, uint64_t dest, const uint64_t* refs, const int32_t* pocs, const std::vector<SliceLists>& lists,
              uint32_t pitch, uint32_t uv_row) {
    // The engine's own copy of the reference marking (8.2.5), from the slice headers of the bitstream: which fields of each frame store
    // are references, short- or long-term, with which FrameNum or LongTermFrameIdx (the batch says none of this, the CPU decoder needs
    // it to build the lists the batch is checked against), and which frames are "non-existing" frames of a frame_num gap.
    List<H264Slice> slices(allocator_ref());
    h264::PictureInfo* cur = nullptr;
    const h264::SliceHeader* last = nullptr;
    int structure_hint = 3;
    if (parser_.parse(stream, &slices) && !slices.empty()) {
      const h264::SliceHeader& h = slices[0].header;
      structure_hint = h.field_pic ? (h.bottom_field ? 2 : 1) : 3;
      if (const h264::Sps* sps = parser_.sps_for(h)) {
        mirror_.set_sps(sps);
        if (mirror_.fill_frame_num_gap(h, [](void*, h264::PictureInfo* f, const h264::PictureInfo*) { return f->has_memory = true; }, nullptr))
          cur = mirror_.begin_picture(h, 0);
        if (cur) {
          cur->has_memory = true;
          last = &slices[slices.count() - 1].header;
        }
      }
    }
    struct FinishMirror {
      h264::Dpb& dpb;
      const h264::SliceHeader* last;
      ~FinishMirror() {
        if (!last) return;
        dpb.finish_picture(*last);
        while (dpb.output_ready()) (void)dpb.take_output();
        dpb.release_returned();
      }
    } finish{mirror_, last};
    const uint64_t surface_bytes = uint64_t{pitch} * (uv_row + uv_row / 2);
    // The references: every frame store (an empty one repeats the address of another).
    bool used[16] = {};
    for (const SliceLists& sl : lists)
      for (int l = 0; l < 2; ++l)
        if (sl.has[l])
          for (uint8_t e : sl.entries[l])
            if (e != 0x80) used[(e >> 1) & 15] = true;
    H264Decoder::ExternalReference ext[16];
    uint32_t count = 0;
    uint64_t seen[16];
    const h264::PictureInfo* matched[16] = {};
    for (uint32_t k = 0; k < 16; ++k) {
      if (refs[k] == 0) continue;
      bool duplicate = false;
      for (uint32_t j = 0; j < count; ++j) duplicate = duplicate || seen[j] == refs[k];
      // The destination is a reference only for the second field of a frame (its first field); else it fills empty stores.
      if (duplicate || (refs[k] == dest && !(cur && mirror_.second_field()))) continue;
      if (!at(refs[k], surface_bytes)) {
        problem("reference surface outside the engine's memory");
        return false;
      }
      H264Decoder::ExternalReference r;
      r.key = key(refs[k]);
      r.top_poc = pocs[2 * k];
      r.bottom_poc = pocs[2 * k + 1];
      // The other field of the current frame (a second field's reference to its first) is the only half-used frame.
      r.fields = refs[k] == dest ? (structure_hint == 1 ? 2 : 1) : 3;
      // The marking's pictures with the store's order counts. Several (pic_order_cnt_type 0: the frames of a frame_num gap keep the
      // counts of the picture before them): the store that still holds what this engine decoded into it is that picture, the others
      // are the gap's frames, taken in turn.
      const h264::PictureInfo* candidates[h264::kMaxPictures];
      uint32_t matches = 0;
      for (const h264::PictureInfo& m : mirror_pics_) {
        if (!m.in_use || (&m == cur ? refs[k] != dest : !m.is_ref)) continue;
        // (the current frame: only its first field, the other one, has a count yet)
        const bool top_same = m.top_poc == r.top_poc, bottom_same = m.bottom_poc == r.bottom_poc;
        if (&m == cur ? !(structure_hint == 2 ? top_same : bottom_same) : !(top_same && bottom_same)) continue;
        bool taken = false;
        for (uint32_t j = 0; j < count; ++j) taken = taken || matched[j] == &m;
        if (!taken) candidates[matches++] = &m;
      }
      const h264::PictureInfo* match = matches > 0 ? candidates[0] : nullptr;
      if (matches > 1) {
        auto it = decoded_sum_.find(r.key);
        const bool holds_decoded = it != decoded_sum_.end() && it->second == checksum(at(refs[k], surface_bytes), surface_bytes);
        for (uint32_t j = matches; j-- > 0;)
          if (candidates[j]->non_existing != holds_decoded) match = candidates[j];
        matches = 1;
      }
      if (matches == 1) {
        const uint8_t marked = uint8_t((match->field_ref[0] ? 1u : 0u) | (match->field_ref[1] ? 2u : 0u));
        if (match != cur) r.fields = marked;
        r.long_term = match->field_ref[0] == 2 || match->field_ref[1] == 2;
        r.frame_num = r.long_term ? match->long_term_idx : match->frame_num;
        if (match == cur) r.frame_num = slices[0].header.frame_num;   // (the marking numbers the current frame when it is finished)
        if (match->non_existing) {
          // A frame of a gap: the program gave it the samples of a reference decoded before it (any samples are allowed; these are
          // the CPU decoder's own); the CPU decoder takes it as a copy of that surface.
          r.non_existing = true;
          for (uint32_t other : decoded_keys_) {
            const uint8_t* a = at(uint64_t{other} << 12, surface_bytes);
            if (other != r.key && a && memcmp(a, at(refs[k], surface_bytes), surface_bytes) == 0) {
              r.key = other;
              r.non_existing = false;
              break;
            }
          }
        }
      }
      if (r.fields == 0 || (matches != 1 && !used[k])) continue;   // not a reference (an empty store repeats another's address)
      seen[count] = refs[k];
      matched[count] = matches == 1 ? match : nullptr;
      ext[count++] = r;
    }
    H264Decoder::ExternalPicture picture;
    picture.key = key(dest);
    picture.top_poc = pocs[32];
    picture.bottom_poc = pocs[33];
    picture.references = ArrayView<const H264Decoder::ExternalReference>(ext, count);
    observed_.clear();
    VideoFrame frame;
    int structure = 0;
    const H264Decoder::ExternalStatus st = cpu_.decode_external(stream, picture, &frame, &structure);
    (void)structure;
    if (st != H264Decoder::ExternalStatus::Decoded) {
      notes.push_back("run " + std::to_string(runs) + ": decode_external " + std::to_string(int(st)) + " refs " + std::to_string(count));
      return false;
    }
    decoded_keys_.insert(picture.key);
    pending_sum_key_ = picture.key;
    ++decoded;
    // The lists the CPU decoder built against those of the batch.
    if (observed_.size() == lists.size()) {
      for (size_t s = 0; s < lists.size(); ++s) {
        const H264Decoder::SliceRefs& o = observed_[s];
        for (int l = 0; l < 2; ++l) {
          for (int k = 0; k < o.count[l] && k < 32; ++k) {
            const uint8_t e = lists[s].has[l] ? lists[s].entries[l][k] : 0x80;
            if (e == 0x80) {
              problem("slice " + std::to_string(s) + " list " + std::to_string(l) + " entry " + std::to_string(k) + " missing");
              continue;
            }
            const uint32_t store = (e >> 1) & 15;
            const bool fieldref = (e & 0x20) != 0, bottom = (e & 1) != 0;
            const int32_t poc = fieldref ? pocs[2 * store + (bottom ? 1 : 0)]
                                         : (pocs[2 * store] < pocs[2 * store + 1] ? pocs[2 * store] : pocs[2 * store + 1]);
            if (poc != o.poc[l][k] || ((e & 0x40) != 0) != o.long_term[l][k])
              problem("slice " + std::to_string(s) + " list " + std::to_string(l) + " entry " + std::to_string(k) + ": order count " +
                      std::to_string(poc) + " / " + std::to_string(o.poc[l][k]));
            ++lists_checked;
          }
        }
      }
    } else {
      problem("slices: batch " + std::to_string(lists.size()) + ", decoder " + std::to_string(observed_.size()));
    }
    // NV12 into the destination.
    const uint32_t w = frame.format.width, h = frame.format.height;
    uint8_t* surface = at(dest, uint64_t{pitch} * (uv_row + h / 2));
    if (!surface || pitch < w || uv_row < h) {
      problem("destination surface too small");
      return false;
    }
    for (uint32_t y = 0; y < h; ++y) memcpy(surface + uint64_t{y} * pitch, frame.plane[0] + uint64_t{y} * frame.stride[0], w);
    for (uint32_t y = 0; y < h / 2; ++y) {
      uint8_t* row = surface + uint64_t{uv_row + y} * pitch;
      for (uint32_t x = 0; x < w / 2; ++x) {
        row[2 * x] = frame.plane[1][uint64_t{y} * frame.stride[1] + x];
        row[2 * x + 1] = frame.plane[2][uint64_t{y} * frame.stride[2] + x];
      }
    }
    decoded_sum_[pending_sum_key_] = checksum(at(dest, surface_bytes), surface_bytes);
    return true;
  }

  static uint32_t key(uint64_t gpu) { return static_cast<uint32_t>(gpu >> 12); }
  allocators::IAllocator& allocator_ref() { return alloc_; }

  XeHpgIdentity identity_;
  MallocAllocator alloc_;
  H264Decoder cpu_;
  H264StreamParser parser_;
  std::vector<H264Decoder::SliceRefs> observed_;
  std::set<uint32_t> decoded_keys_;
  std::map<uint32_t, uint64_t> decoded_sum_;   // what this engine wrote into each surface (FNV-1a of the surface)
  uint32_t pending_sum_key_ = 0;
  static uint64_t checksum(const uint8_t* p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0; p && i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
  }
  h264::Dpb mirror_;
  h264::PictureInfo mirror_pics_[h264::kMaxPictures];
  std::map<uint64_t, Buffer> buffers_;
  uint64_t next_ = 0x8000'0000ull;
  uint64_t handles_ = 0;
};

}  // namespace xehpg_video_test
