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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePppState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"

namespace hardware::pvr_rogue {

namespace {

using Header = csb::ta::StateHeader;

// The dwords of the block in order; refuses more than the block holds.
class BlockWords {
 public:
  void put(uint32_t word) {
    if (count_ >= kPppStateMaxWords) [[unlikely]] {
      overflow_ = true;
      return;
    }
    words_[count_++] = word;
  }
  uint32_t count() const { return count_; }
  bool overflow() const { return overflow_; }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(words_, count_); }

 private:
  uint32_t words_[kPppStateMaxWords] = {};
  uint32_t count_ = 0;
  bool overflow_ = false;
};

}  // namespace

PppViewportWords ppp_viewport_words(const PppViewport& v) {
  PppViewportWords w;
  w.m0 = f32::half(v.width);
  w.a0 = f32::add(v.x, w.m0);
  w.m1 = f32::half(v.height);
  w.a1 = f32::add(v.y, w.m1);
  w.m2 = f32::sub(v.max_depth, v.min_depth);
  w.a2 = v.min_depth;
  return w;
}

CsStatus encode_ppp_state(const PppState& s, ArrayView<uint32_t> out, uint32_t* words) {
  *words = 0;
  if (s.ispctl_present && !s.ispa_front_present) [[unlikely]] return CsStatus::Invalid;
  if (s.viewport_count > sizeof(s.viewports) / sizeof(s.viewports[0])) [[unlikely]] return CsStatus::Invalid;

  uint32_t header[1] = {};
  ArrayView<uint32_t> h(header);
  const bool viewports = s.viewport_count != 0;
  bool ok = true;
  ok &= csb::set(h, Header::pres_ispctl, uint64_t{s.ispctl_present});
  ok &= csb::set(h, Header::pres_ispctl_fa, uint64_t{s.ispa_front_present});
  ok &= csb::set(h, Header::pres_ispctl_fb, uint64_t{s.ispb_front_present});
  ok &= csb::set(h, Header::pres_ispctl_ba, uint64_t{s.ispa_back_present});
  ok &= csb::set(h, Header::pres_ispctl_bb, uint64_t{s.ispb_back_present});
  ok &= csb::set(h, Header::pres_ispctl_dbsc, uint64_t{s.dbsc_present});
  ok &= csb::set(h, Header::pres_pds_state_ptr0, uint64_t{s.pds_state_ptr0_present});
  ok &= csb::set(h, Header::pres_pds_state_ptr1, uint64_t{s.pds_varyingbase_present});
  ok &= csb::set(h, Header::pres_pds_state_ptr2, uint64_t{s.pds_texturedatabase_present});
  ok &= csb::set(h, Header::pres_pds_state_ptr3, uint64_t{s.pds_uniformdatabase_present});
  ok &= csb::set(h, Header::pres_region_clip, uint64_t{s.region_clip_present});
  ok &= csb::set(h, Header::pres_viewport, uint64_t{viewports});
  // The field holds the count minus one.
  ok &= csb::set(h, Header::view_port_count, viewports ? s.viewport_count - 1 : 0);
  ok &= csb::set(h, Header::pres_wclamp, uint64_t{s.wclamp_present});
  ok &= csb::set(h, Header::pres_outselects, uint64_t{s.output_select_present});
  ok &= csb::set(h, Header::pres_varying_word0, uint64_t{s.varying_present[0]});
  ok &= csb::set(h, Header::pres_varying_word1, uint64_t{s.varying_present[1]});
  ok &= csb::set(h, Header::pres_varying_word2, uint64_t{s.varying_present[2]});
  ok &= csb::set(h, Header::pres_ppp_ctrl, uint64_t{s.ppp_ctrl_present});
  ok &= csb::set(h, Header::pres_stream_out_size, uint64_t{s.stream_out_size_present});
  ok &= csb::set(h, Header::pres_stream_out_program, uint64_t{s.stream_out_program_present});
  if (!ok) [[unlikely]] return CsStatus::Invalid;

  BlockWords b;
  b.put(header[0]);
  if (s.ispctl_present) b.put(s.ispctl);
  if (s.ispa_front_present) b.put(s.ispa_front);
  if (s.ispb_front_present) b.put(s.ispb_front);
  if (s.ispa_back_present) b.put(s.ispa_back);
  if (s.ispb_back_present) b.put(s.ispb_back);
  if (s.dbsc_present) {
    uint32_t dbsc[1] = {};
    ArrayView<uint32_t> d(dbsc);
    // Both indices are 16 bits wide, as are the fields: cannot fail.
    ok &= csb::set(d, csb::ta::StateIspdbsc::dbindex, s.depth_bias_index);
    ok &= csb::set(d, csb::ta::StateIspdbsc::scindex, s.scissor_index);
    b.put(dbsc[0]);
  }
  if (s.pds_state_ptr0_present) {
    b.put(s.pds_shaderbase);
    b.put(s.pds_texunicodebase);
    b.put(s.pds_sizeinfo1);
    b.put(s.pds_sizeinfo2);
  }
  if (s.pds_varyingbase_present) b.put(s.pds_varyingbase);
  if (s.pds_texturedatabase_present) b.put(s.pds_texturedatabase);
  if (s.pds_uniformdatabase_present) b.put(s.pds_uniformdatabase);
  if (s.region_clip_present) {
    b.put(s.region_clip0);
    b.put(s.region_clip1);
  }
  for (uint32_t i = 0; i < s.viewport_count; ++i) {
    const PppViewportWords& v = s.viewports[i];
    b.put(v.a0);
    b.put(v.m0);
    b.put(v.a1);
    b.put(v.m1);
    b.put(v.a2);
    b.put(v.m2);
  }
  if (s.wclamp_present) b.put(s.wclamp);
  if (s.output_select_present) b.put(s.output_select);
  for (uint32_t i = 0; i < 3; ++i)
    if (s.varying_present[i]) b.put(s.varying[i]);
  if (s.ppp_ctrl_present) b.put(s.ppp_ctrl);
  if (s.stream_out_size_present) b.put(s.stream_out0);
  if (s.stream_out_program_present) {
    b.put(s.stream_out1);
    b.put(s.stream_out2);
  }
  if (!ok || b.overflow() || out.size() < b.count()) [[unlikely]] return CsStatus::Invalid;
  (void)out.copy_from(b.view());   // checked above
  *words = b.count();
  return CsStatus::Ok;
}

}  // namespace hardware::pvr_rogue
