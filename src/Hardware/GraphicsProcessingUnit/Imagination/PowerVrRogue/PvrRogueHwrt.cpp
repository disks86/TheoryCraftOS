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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueHwrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace hardware::pvr_rogue {
namespace {

using Common = fwif::RogueFwifHwrtdataCommon;
using Data = fwif::RogueFwifHwrtdata;
using Rta = fwif::RogueFwifRtaCtl;

// Sample positions in 1/16 pixel (section 10), for 1, 2, 4 and 8 samples.
struct SamplePositions {
  uint8_t x[8];
  uint8_t y[8];
};
constexpr SamplePositions kPositions[4] = {
    {{8, 0, 0, 0, 0, 0, 0, 0}, {8, 0, 0, 0, 0, 0, 0, 0}},
    {{12, 4, 0, 0, 0, 0, 0, 0}, {12, 4, 0, 0, 0, 0, 0, 0}},
    {{6, 14, 2, 10, 0, 0, 0, 0}, {2, 6, 10, 14, 0, 0, 0, 0}},
    {{9, 7, 13, 5, 3, 1, 11, 15}, {5, 11, 9, 3, 13, 7, 15, 1}},
};

constexpr bool fits(reg::Field field, uint64_t value) { return value <= (field.mask() >> field.shift); }
constexpr uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr uint32_t round_up(uint32_t a, uint32_t b) { return div_up(a, b) * b; }

}  // namespace

bool multisample_control(uint32_t samples, bool y_flip, uint64_t* out) {
  if (samples == 0 || samples > 15) [[unlikely]] return false;
  const uint32_t set = 31 - static_cast<uint32_t>(__builtin_clz(samples));   // floor(log2(samples)): 3 uses the 2-sample set, 5..7 the 4-sample set, ...
  const SamplePositions& positions = kPositions[set];
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    const uint64_t y = y_flip ? ((16u - positions.y[i]) & 0xFu) : positions.y[i];
    value |= uint64_t{positions.x[i]} << (i * 8) | y << (i * 8 + 4);
  }
  *out = value;
  return true;
}

bool hwrt_layout(const PvrRogueDeviceInfo& info, const HwrtLayoutArgs& args, HwrtLayout* out) {
  HwrtLayout l;
  const uint64_t tile_x = info.value(Feature::TileSizeX), tile_y = info.value(Feature::TileSizeY);
  if (tile_x == 0 || tile_y == 0 || tile_x > 256 || tile_y > 256) [[unlikely]] return false;
  if (args.width == 0 || args.height == 0 || args.layers == 0) [[unlikely]] return false;
  if (!fits(reg::kPppScreen_Pixxmax, args.width - 1) || !fits(reg::kPppScreen_Pixymax, args.height - 1)) [[unlikely]] return false;
  if (!multisample_control(args.samples, false, &l.multi_sample_ctl) || !multisample_control(args.samples, true, &l.flipped_multi_sample_ctl)) [[unlikely]]
    return false;
  l.tiles_x = div_up(args.width, static_cast<uint32_t>(tile_x));
  l.tiles_y = div_up(args.height, static_cast<uint32_t>(tile_y));
  if (info.has(Feature::SimpleParameterFormatVersion)) {
    if (info.value(Feature::SimpleParameterFormatVersion) != 2) [[unlikely]] return false;
    l.mtile_x[0] = div_up(l.tiles_x, 8) * 2;
    l.mtile_y[0] = div_up(l.tiles_y, 8) * 2;
    l.tile_max_x = round_up(l.tiles_x, 2) - 1;
    l.tile_max_y = round_up(l.tiles_y, 2) - 1;
  } else {
    l.mtile_x[0] = round_up(div_up(l.tiles_x, 4), 4);
    l.mtile_y[0] = round_up(div_up(l.tiles_y, 4), 4);
    l.mtile_x[1] = 2 * l.mtile_x[0];
    l.mtile_y[1] = 2 * l.mtile_y[0];
    l.mtile_x[2] = 3 * l.mtile_x[0];
    l.mtile_y[2] = 3 * l.mtile_y[0];
    l.tile_max_x = l.tiles_x - 1;
    l.tile_max_y = l.tiles_y - 1;
  }
  l.screen_pixel_max = static_cast<uint32_t>(reg::kPppScreen_Pixxmax.place(args.width - 1) | reg::kPppScreen_Pixymax.place(args.height - 1));
  if (!fits(reg::kTeScreen_Xmax, l.tile_max_x) || !fits(reg::kTeScreen_Ymax, l.tile_max_y)) [[unlikely]] return false;
  l.te_screen = static_cast<uint32_t>(reg::kTeScreen_Xmax.place(l.tile_max_x) | reg::kTeScreen_Ymax.place(l.tile_max_y));
  for (uint32_t i = 0; i < 3; ++i) {
    if (!fits(reg::kTeMtile1_X1, l.mtile_x[i]) || !fits(reg::kTeMtile2_Y1, l.mtile_y[i])) [[unlikely]] return false;
  }
  l.te_mtile1 = static_cast<uint32_t>(reg::kTeMtile1_X1.place(l.mtile_x[0]) | reg::kTeMtile1_X2.place(l.mtile_x[1]) | reg::kTeMtile1_X3.place(l.mtile_x[2]));
  l.te_mtile2 = static_cast<uint32_t>(reg::kTeMtile2_Y1.place(l.mtile_y[0]) | reg::kTeMtile2_Y2.place(l.mtile_y[1]) | reg::kTeMtile2_Y3.place(l.mtile_y[2]));
  l.mtile_stride = l.mtile_x[0] * l.mtile_y[0];
  // ISP_MTILE_SIZE and TE_AA by ISP_SAMPLES_PER_PIXEL (1, 2 or 4).
  uint32_t x = l.mtile_x[0], y = l.mtile_y[0];
  const uint32_t s = args.samples;
  uint64_t aa = 0;
  switch (info.value(Feature::IspSamplesPerPixel)) {
    case 1:
      x <<= s >= 4;
      y <<= s >= 2;
      aa = (s >= 2 ? reg::kTeAa_Y.bit() : 0) | (s >= 4 ? reg::kTeAa_X.bit() : 0);
      break;
    case 2:
      x <<= s >= 8;
      y <<= s >= 4;
      aa = (s >= 2 ? reg::kTeAa_X2.bit() : 0) | (s >= 4 ? reg::kTeAa_Y.bit() : 0) | (s >= 8 ? reg::kTeAa_X.bit() : 0);
      break;
    case 4:
      y <<= s >= 8;
      aa = (s >= 2 ? reg::kTeAa_X2.bit() : 0) | (s >= 4 ? reg::kTeAa_Y2.bit() : 0) | (s >= 8 ? reg::kTeAa_Y.bit() : 0);
      break;
    default:
      return false;   // absent, or a value the document does not list
  }
  if (!fits(reg::kIspMtileSize_X, x) || !fits(reg::kIspMtileSize_Y, y)) [[unlikely]] return false;
  l.isp_mtile_size = static_cast<uint32_t>(reg::kIspMtileSize_X.place(x) | reg::kIspMtileSize_Y.place(y));
  l.teaa = static_cast<uint32_t>(aa);
  *out = l;
  return true;
}

GpuStatus PvrRogueHwrtSet::create(PvrRogueFirmwareHeap& heap, const PvrRogueDeviceInfo& info, const HwrtArgs& args) {
  if (common_.valid()) [[unlikely]] return GpuStatus::Invalid;
  if (!args.free_lists[0] || !args.free_lists[0]->ready() || (args.free_lists[1] && !args.free_lists[1]->ready())) [[unlikely]] return GpuStatus::Invalid;
  PvrRogueFreeList& local = *args.free_lists[0];
  if (local.current_pages() + local.ready_pages() < free_list_min_pages(info)) [[unlikely]] return GpuStatus::Invalid;
  if (!hwrt_layout(info, args.layout, &layout_)) [[unlikely]] return GpuStatus::Invalid;
  args_ = args;
  args_.free_lists[0].reset();
  args_.free_lists[1].reset();
  free_lists_[0] = args.free_lists[0];
  free_lists_[1] = args.free_lists[1];

  FwMemoryError error = heap.allocate(Common::kSize, false, common_);
  for (uint32_t i = 0; i < kRtData && error == FwMemoryError::None; ++i) {
    RtData& rt = data_[i];
    rt.args = args.rt[i];
    rt.cleaned = false;
    error = heap.allocate(Data::kSize, false, rt.object);
    if (error == FwMemoryError::None && args.layout.layers > 1) {
      const uint64_t bytes = uint64_t{args.layout.layers} * 4;
      error = heap.allocate(bytes, false, rt.valid_render_targets);
      if (error == FwMemoryError::None) error = heap.allocate(bytes, false, rt.partial_renders);
    }
    if (error == FwMemoryError::None) {
      rt.registered = local.add_hwrt(&rt.object);
      if (!rt.registered) [[unlikely]] error = FwMemoryError::OutOfMemory;
    }
  }
  if (error != FwMemoryError::None) [[unlikely]] {
    release();
    return error == FwMemoryError::NotReady || error == FwMemoryError::BadRange ? GpuStatus::Invalid : GpuStatus::NoMemory;
  }
  write_objects();
  return GpuStatus::Ok;
}

void PvrRogueHwrtSet::write_objects() {
  if (!common_.valid()) return;
  common_.zero();
  common_.write(Common::geom_caches_need_zeroing, 0);
  common_.write(Common::screen_pixel_max, layout_.screen_pixel_max);
  common_.write(Common::multi_sample_ctl, layout_.multi_sample_ctl);
  common_.write(Common::flipped_multi_sample_ctl, layout_.flipped_multi_sample_ctl);
  common_.write(Common::tpc_stride, args_.geom.tpc_stride);
  common_.write(Common::tpc_size, args_.geom.tpc_size);
  common_.write(Common::te_screen, layout_.te_screen);
  common_.write(Common::mtile_stride, layout_.mtile_stride);
  common_.write(Common::teaa, layout_.teaa);
  common_.write(Common::te_mtile1, layout_.te_mtile1);
  common_.write(Common::te_mtile2, layout_.te_mtile2);
  common_.write(Common::isp_merge_lower_x, args_.isp_merge_lower_x);
  common_.write(Common::isp_merge_lower_y, args_.isp_merge_lower_y);
  common_.write(Common::isp_merge_upper_x, args_.isp_merge_upper_x);
  common_.write(Common::isp_merge_upper_y, args_.isp_merge_upper_y);
  common_.write(Common::isp_merge_scale_x, args_.isp_merge_scale_x);
  common_.write(Common::isp_merge_scale_y, args_.isp_merge_scale_y);
  common_.write(Common::rgn_header_size, args_.region_header_size);
  common_.write(Common::isp_mtile_size, layout_.isp_mtile_size);
  for (RtData& rt : data_) {
    if (!rt.object.valid()) continue;
    const PvrRogueFwObject& o = rt.object;
    o.zero();
    o.write(Data::hwrt_data_common_fw_addr, common_.fw_address());
    o.write32(Data::freelists_fw_addr.offset, free_lists_[0] ? free_lists_[0]->fw_address() : 0);
    o.write32(Data::freelists_fw_addr.offset + 4, free_lists_[1] ? free_lists_[1]->fw_address() : 0);
    o.write(Data::tail_ptrs_dev_addr, args_.geom.tpc_dev_addr);
    o.write(Data::vheap_table_dev_addr, args_.geom.vheap_table_dev_addr);
    o.write(Data::rtc_dev_addr, args_.geom.rtc_dev_addr);
    o.write(Data::pm_mlist_dev_addr, rt.args.pm_mlist_dev_addr);
    o.write(Data::macrotile_array_dev_addr, rt.args.macrotile_array_dev_addr);
    o.write(Data::rgn_header_dev_addr, rt.args.region_header_dev_addr);
    const uint32_t rta = Data::rta_ctl.offset;
    o.write32(rta + Rta::render_target_index.offset, 0);
    o.write32(rta + Rta::active_render_targets.offset, 0);
    o.write32(rta + Rta::max_rts.offset, args_.layout.layers);
    o.write32(rta + Rta::valid_render_targets_fw_addr.offset, rt.valid_render_targets.valid() ? rt.valid_render_targets.fw_address() : 0);
    o.write32(rta + Rta::rta_num_partial_renders_fw_addr.offset, rt.partial_renders.valid() ? rt.partial_renders.fw_address() : 0);
    if (rt.valid_render_targets.valid()) rt.valid_render_targets.zero();
    if (rt.partial_renders.valid()) rt.partial_renders.zero();
  }
}

uint32_t PvrRogueHwrtSet::cleanup_state_fw_address(uint32_t index) const {
  return index < kRtData && data_[index].object.valid() ? data_[index].object.fw_address_at(Data::cleanup_state.offset) : 0;
}

GpuStatus PvrRogueHwrtSet::cleanup(PvrRogueFwRuntime& runtime) {
  bool busy = false;
  for (RtData& rt : data_) {
    if (rt.cleaned || !rt.object.valid()) continue;
    uint32_t word = 0;
    switch (runtime.send_and_wait(make_cleanup_command(CleanupType::HwrtData, rt.object.fw_address()), kCommandTimeoutUs, &word)) {
      case FwStatus::Ok: break;
      case FwStatus::Busy:
      case FwStatus::NotRunning: busy = true; continue;
      case FwStatus::TimedOut: return GpuStatus::TimedOut;
      case FwStatus::BadSlot:
      case FwStatus::NotCreated: return GpuStatus::Invalid;
    }
    if ((word & kccb::kRtnCleanupBusy) != 0) {
      busy = true;
      continue;
    }
    rt.cleaned = true;
  }
  return busy ? GpuStatus::Busy : GpuStatus::Ok;
}

void PvrRogueHwrtSet::release() {
  for (RtData& rt : data_) {
    if (rt.registered && free_lists_[0]) free_lists_[0]->remove_hwrt(&rt.object);
    rt.registered = false;
    rt.cleaned = false;
    rt.partial_renders.release();
    rt.valid_render_targets.release();
    rt.object.release();
  }
  common_.release();
  free_lists_[0].reset();
  free_lists_[1].reset();
}

}  // namespace hardware::pvr_rogue
