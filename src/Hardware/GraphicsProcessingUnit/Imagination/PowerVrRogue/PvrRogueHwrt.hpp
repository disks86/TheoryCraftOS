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

// An HWRT data set of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 10, "HWRT data sets"; section 17 CREATE_HWRT_DATASET):
// the parameter-buffer state for one framebuffer size, sample count and layer count. One rogue_fwif_hwrtdata_common and two rogue_fwif_hwrtdata
// (double-buffered, chosen per job by index), each with its render-target arrays when there is more than one layer, all firmware objects (uncached).
//
//   hwrt_layout()     the tile and macrotile arithmetic and the register values (PPP_SCREEN, TE_SCREEN, TE_MTILE1/2, ISP_MTILE_SIZE, TE_AA,
//                     PPP_MULTISAMPLECTL and its flipped form), from TILE_SIZE_X/Y, SIMPLE_PARAMETER_FORMAT_VERSION and ISP_SAMPLES_PER_PIXEL.
//   PvrRogueHwrtSet   the objects; the local free list must hold at least the minimum page count; the set registers its two RT data with the local
//                     list (a reconstruction resets them); cleanup sends CLEANUP (HWRTDATA) for each RT data.
//
// Locking: creation, cleanup and release are the owner's, one thread at a time; a set holds references to its free lists.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeList.hpp"

namespace hardware::pvr_rogue {

struct HwrtLayoutArgs {
  uint32_t width = 0, height = 0, samples = 0, layers = 0;
};

struct HwrtLayout {
  uint32_t tiles_x = 0, tiles_y = 0;
  uint32_t mtile_x[3] = {}, mtile_y[3] = {};
  uint32_t tile_max_x = 0, tile_max_y = 0;
  uint32_t screen_pixel_max = 0;     // PPP_SCREEN
  uint32_t te_screen = 0;
  uint32_t te_mtile1 = 0, te_mtile2 = 0;
  uint32_t mtile_stride = 0;
  uint32_t isp_mtile_size = 0;
  uint32_t teaa = 0;
  uint64_t multi_sample_ctl = 0, flipped_multi_sample_ctl = 0;
};

// The PPP_MULTISAMPLECTL value for a sample count (section 10): Invalid for 0 and counts above 15.
[[nodiscard]] bool multisample_control(uint32_t samples, bool y_flip, uint64_t* out);
// Section 10. False when a feature value it needs is missing or not one the document lists, or when a value does not fit its register field.
[[nodiscard]] bool hwrt_layout(const PvrRogueDeviceInfo& info, const HwrtLayoutArgs& args, HwrtLayout* out);

struct HwrtGeomData {
  uint64_t tpc_dev_addr = 0;
  uint32_t tpc_size = 0, tpc_stride = 0;
  uint64_t vheap_table_dev_addr = 0, rtc_dev_addr = 0;
};
struct HwrtRtData {
  uint64_t pm_mlist_dev_addr = 0, macrotile_array_dev_addr = 0, region_header_dev_addr = 0;
};
struct HwrtArgs {
  HwrtGeomData geom;
  HwrtRtData rt[2];
  SharedPointer<PvrRogueFreeList> free_lists[2];   // local, global (the global one may be absent)
  HwrtLayoutArgs layout;
  uint32_t isp_merge_lower_x = 0, isp_merge_lower_y = 0, isp_merge_scale_x = 0, isp_merge_scale_y = 0, isp_merge_upper_x = 0, isp_merge_upper_y = 0;
  uint32_t region_header_size = 0;
};

class PvrRogueHwrtSet {
 public:
  static constexpr uint32_t kRtData = 2;

  PvrRogueHwrtSet() = default;
  ~PvrRogueHwrtSet() { release(); }
  PvrRogueHwrtSet(const PvrRogueHwrtSet&) = delete;
  PvrRogueHwrtSet& operator=(const PvrRogueHwrtSet&) = delete;

  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap, const PvrRogueDeviceInfo& info, const HwrtArgs& args);
  // CLEANUP (HWRTDATA) for each RT data not yet cleaned: Ok, Busy (try later), TimedOut.
  [[nodiscard]] GpuStatus cleanup(PvrRogueFwRuntime& runtime);
  void release();
  bool ready() const { return common_.valid(); }

  const HwrtLayout& layout() const { return layout_; }
  const PvrRogueFwObject& common() const { return common_; }
  const PvrRogueFwObject& rt_data(uint32_t index) const { return data_[index < kRtData ? index : 0].object; }
  uint32_t rt_data_fw_address(uint32_t index) const { return index < kRtData ? data_[index].object.fw_address() : 0; }
  // The firmware address of an RT data's cleanup_state (the KICK's cleanup control).
  uint32_t cleanup_state_fw_address(uint32_t index) const;
  PvrRogueFreeList* free_list(uint32_t index) const { return index < 2 ? free_lists_[index].get() : nullptr; }

  // Section 15, hard reset step 4.
  void write_objects();

 private:
  struct RtData {
    PvrRogueFwObject object;
    PvrRogueFwObject valid_render_targets;   // layers u32 (layers > 1)
    PvrRogueFwObject partial_renders;        // layers u32 (layers > 1)
    HwrtRtData args;
    bool registered = false;
    bool cleaned = false;
  };

  HwrtLayout layout_;
  HwrtArgs args_;
  SharedPointer<PvrRogueFreeList> free_lists_[2];
  PvrRogueFwObject common_;
  RtData data_[kRtData];
};

}  // namespace hardware::pvr_rogue
