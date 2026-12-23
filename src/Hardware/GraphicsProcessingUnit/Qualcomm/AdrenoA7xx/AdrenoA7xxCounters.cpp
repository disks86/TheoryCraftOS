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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"

namespace hardware::adreno_a7xx {
namespace {

bool read_split(adreno_gmu::AdrenoGmuRegisterMap& map, uint32_t low, uint32_t high, uint64_t* out) {
  for (uint32_t i = 0; i < kSplitReadTries; ++i) {
    const uint32_t h1 = map.gmu_read(high);
    const uint32_t l = map.gmu_read(low);
    const uint32_t h2 = map.gmu_read(high);
    if (h1 == h2) {
      *out = uint64_t{h1} << 32 | l;
      return true;
    }
  }
  return false;
}

}  // namespace

bool read_time_ticks(adreno_gmu::AdrenoGmuRegisterMap& map, uint64_t* ticks) {
  return read_split(map, map.set().always_on_low, map.set().always_on_high, ticks);
}

bool read_busy_ticks(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, uint64_t* ticks) {
  if (!has_gmu(chip)) [[unlikely]] return false;
  return read_split(map, map.set().xoclk0_low, map.set().xoclk0_high, ticks);
}

void bind_system_cache(adreno_gmu::AdrenoGmuLlc& llc, adreno_gmu::IAdrenoGmuLlcc* llcc, const ChipConfig& chip,
                       const adreno_gmu::ChipInfo& gmu_chip) {
  const adreno_gmu::PowerControl power = has_gmu(chip) ? adreno_gmu::PowerControl::Gmu : adreno_gmu::PowerControl::Wrapper;
  llc.bind(has_gmu(chip) ? llcc : nullptr, gmu_chip, power, false);
}

bool ccu_layout(const ChipConfig& chip, bool gmem_rendering, CcuLayout* out) {
  if (!has_bv_pipe(chip) || chip.ccus == 0) [[unlikely]] return false;
  const uint64_t gmem = chip.gmem_bytes;
  const uint64_t depth = uint64_t{chip.ccus} * kCcuDepthBytesPerCcu, color = uint64_t{chip.ccus} * kCcuColorBytesPerCcu;
  const bool a750 = is_a750(chip);
  CcuLayout l;
  if (!gmem_rendering) {
    const uint64_t attr = a750 ? uint64_t{chip.ccus} * kAttrSysmemBytesPerCcu : 0;
    if (depth + color + attr > gmem) [[unlikely]] return false;
    l.depth_offset = 0;
    l.depth_bytes = static_cast<uint32_t>(depth);
    l.color_offset = static_cast<uint32_t>(depth);
    l.color_bytes = static_cast<uint32_t>(color);
    l.attr_offset = a750 ? static_cast<uint32_t>(depth + color) : 0;
    l.attr_bytes = static_cast<uint32_t>(attr);
  } else {
    const uint64_t attr = a750 ? uint64_t{chip.ccus} * kAttrGmemBytesPerCcu : 0;
    const uint64_t color8 = color / 8, depth8 = a750 ? depth / 8 : 0;
    if (attr + color8 + depth8 > gmem) [[unlikely]] return false;
    l.attr_bytes = static_cast<uint32_t>(attr);
    l.attr_offset = a750 ? static_cast<uint32_t>(gmem - attr) : 0;
    l.color_bytes = static_cast<uint32_t>(color8);
    l.color_offset = static_cast<uint32_t>(gmem - attr - color8);
    l.color_size = CcuCacheSize::Eighth;
    l.depth_bytes = static_cast<uint32_t>(depth8);
    l.depth_offset = a750 ? static_cast<uint32_t>(gmem - attr - color8 - depth8) : 0;
    l.depth_size = a750 ? CcuCacheSize::Eighth : CcuCacheSize::Full;
    l.free_bytes = static_cast<uint32_t>(gmem - attr - color8 - depth8);
  }
  *out = l;
  return true;
}

bool rb_ccu_cache_cntl(const CcuLayout& layout, uint32_t* value) {
  using namespace reg::gpu;
  constexpr uint32_t kLimit = 1u << 22;
  if ((layout.depth_offset & 0xfff) != 0 || (layout.color_offset & 0xfff) != 0 || layout.depth_offset >= kLimit ||
      layout.color_offset >= kLimit) [[unlikely]]
    return false;
  const uint32_t depth = layout.depth_offset >> 12, color = layout.color_offset >> 12;
  *value = kRbCcuCacheCntl_DepthOffsetHi.place(depth >> 9) | kRbCcuCacheCntl_ColorOffsetHi.place(color >> 9) |
           kRbCcuCacheCntl_DepthCacheSize.place(static_cast<uint32_t>(layout.depth_size)) | kRbCcuCacheCntl_DepthOffset.place(depth & 0x1ff) |
           kRbCcuCacheCntl_ColorCacheSize.place(static_cast<uint32_t>(layout.color_size)) | kRbCcuCacheCntl_ColorOffset.place(color & 0x1ff);
  return true;
}

const char* perf_status_name(PerfStatus status) {
  switch (status) {
    case PerfStatus::Ok: return "ok";
    case PerfStatus::BadGroup: return "no such performance-counter group";
    case PerfStatus::BadCounter: return "no such counter in the group";
    case PerfStatus::Reserved: return "counter reserved for the kernel";
    case PerfStatus::NoPipe: return "the chip has no BV pipe";
    case PerfStatus::Unsupported: return "A702 performance counters are not described";
    case PerfStatus::NotPowered: return "GPU powered down";
    case PerfStatus::GxTimeout: return "GMU did not grant GX";
    case PerfStatus::Busy: return "power-up list locked by the CP";
    case PerfStatus::Full: return "no room for another counter";
    case PerfStatus::NotSelected: return "counter not selected";
    case PerfStatus::Unstable: return "counter read never settled";
  }
  return "unknown";
}

PerfStatus perf_registers(const ChipConfig& chip, uint32_t group, uint32_t counter, PerfRegisters* out, bool for_read) {
  // The A702 is an A6xx design (section 1.1): its counter block is the A6xx one, which the A7xx database (and so the table) does not hold.
  if (!has_bv_pipe(chip)) [[unlikely]] return PerfStatus::Unsupported;
  if (group >= tables::kPerfGroupCount) [[unlikely]] return PerfStatus::BadGroup;
  const tables::PerfGroup& g = tables::kPerfGroups[group];
  if (counter >= g.counters) [[unlikely]] return PerfStatus::BadCounter;
  if (!for_read && g.reserved >= 0 && counter == static_cast<uint32_t>(g.reserved)) [[unlikely]] return PerfStatus::Reserved;
  PerfRegisters r;
  r.select = g.select + g.select_stride * counter;
  r.counter = g.counter + g.counter_stride * counter;
  r.pipe = g.pipe == tables::PerfPipe::Br ? Pipe::Br : g.pipe == tables::PerfPipe::Bv ? Pipe::Bv : Pipe::None;
  r.aperture = r.pipe == Pipe::None ? 0 : aperture_value(r.pipe);
  *out = r;
  return PerfStatus::Ok;
}

}  // namespace hardware::adreno_a7xx
