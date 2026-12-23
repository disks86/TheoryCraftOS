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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDoorbells.hpp"

namespace hardware::amd_core {

namespace {

constexpr DoorbellAssignment make_none() {
  DoorbellAssignment a;
  a.is_64bit = false;
  return a;
}

constexpr DoorbellAssignment make_legacy() {
  DoorbellAssignment a;
  a.is_64bit = false;
  a.kiq = 0x000, a.hiq = 0x001, a.diq = 0x002;
  a.compute_first = 0x010;
  a.gfx_ring0 = 0x020;
  a.sdma_first = 0x1E0, a.sdma_last = 0x1E1, a.sdma_step = 1, a.sdma_engines = 2;
  a.ih_ring0 = 0x1E8, a.ih_rings = 1;
  a.highest = 0x3FF;
  return a;
}

constexpr DoorbellAssignment make_vega10() {
  DoorbellAssignment a;
  a.kiq = 0x00, a.hiq = 0x01, a.diq = 0x02;
  a.compute_first = 0x03;
  a.user_first = 0x0B, a.user_last = 0x8A;
  a.gfx_ring0 = 0x8B;
  a.sdma_first = 0xF0, a.sdma_last = 0xF3, a.sdma_step = 2, a.sdma_engines = 2, a.sdma_high_priority_offset = 1;
  a.ih_ring0 = 0xF4, a.ih_rings = 3;
  a.vcn_first = 0xF8, a.vcn_last = 0xFB;
  a.vce_first = 0xFC, a.vce_last = 0xFF;
  a.highest = 0xFF;
  return a;
}

constexpr DoorbellAssignment make_vega20() {
  DoorbellAssignment a;
  a.kiq = 0x000, a.hiq = 0x001, a.diq = 0x002;
  a.compute_first = 0x003;
  a.user_first = 0x00B, a.user_last = 0x08A;
  a.gfx_ring0 = 0x08B;
  a.sdma_first = 0x100, a.sdma_last = 0x100 + 0x0A * 7, a.sdma_step = 0x0A, a.sdma_engines = 8;
  a.ih_ring0 = 0x178, a.ih_rings = 3;
  a.vcn_first = 0x188, a.vcn_last = 0x18B;
  a.vce_first = 0x18C, a.vce_last = 0x18F;
  a.second_xcc_kiq = 0x190, a.second_xcc_compute = 0x197, a.second_aid_sdma = 0x1D0;
  a.highest = 0x1F7;
  return a;
}

constexpr DoorbellAssignment make_navi10() {
  DoorbellAssignment a;
  a.kiq = 0x000, a.hiq = 0x001, a.diq = 0x002;
  a.compute_first = 0x003;
  a.mes_ring0 = 0x00B, a.mes_ring1 = 0x00C;
  a.user_first = 0x00D, a.user_last = 0x08A;
  a.gfx_ring0 = 0x08B, a.gfx_ring1 = 0x08C;
  a.gfx_user_first = 0x08D, a.gfx_user_last = 0x0FF;
  a.sdma_first = 0x100, a.sdma_last = 0x11E, a.sdma_step = 0x0A, a.sdma_engines = 4;
  a.ih_ring0 = 0x178, a.ih_rings = 3;
  a.vcn_first = 0x188, a.vcn_last = 0x18F;
  a.vpe = 0x190;
  a.highest = 0x190;
  return a;
}

constexpr DoorbellAssignment make_layout1() {
  DoorbellAssignment a;
  a.kiq = 0x000, a.hiq = 0x001, a.diq = 0x002;
  a.compute_first = 0x008;
  a.user_first = 0x010, a.user_last = 0x01F;
  a.xcc_range = 0x020;
  a.sdma_first = 0x100, a.sdma_last = 0x19F;
  a.ih_ring0 = 0x1A0, a.ih_rings = 1;
  a.vcn_first = 0x1B0, a.vcn_last = 0x1E8;
  a.highest = 0x1E8;
  return a;
}

constexpr DoorbellAssignment make_soc_v1() {
  DoorbellAssignment a;
  a.kiq = 0x000, a.hiq = 0x001, a.diq = 0x002;
  a.compute_first = 0x003;
  a.mes_ring0 = 0x00B, a.mes_ring1 = 0x00C;
  a.user_first = 0x00D, a.user_last = 0x01F;
  a.xcc_range = 0x020;
  a.sdma_first = 0x100, a.sdma_last = 0x19F;
  a.ih_ring0 = 0x1A0, a.ih_rings = 1;
  a.vcn_first = 0x1B0, a.vcn_last = 0x1EF;
  a.highest = 0x1EF;
  return a;
}

constexpr DoorbellAssignment kAssignments[] = {make_none(), make_legacy(), make_vega10(), make_vega20(), make_navi10(), make_layout1(), make_soc_v1()};
static_assert(sizeof(kAssignments) / sizeof(kAssignments[0]) == static_cast<uint32_t>(DoorbellLayout::kSocV1) + 1);

}  // namespace

DoorbellLayout doorbell_layout_for(Family family, IpVersion gc) {
  if (family == Family::kSi) return DoorbellLayout::kNone;
  if (family == Family::kCik || family == Family::kVi) return DoorbellLayout::kLegacy;
  const uint32_t v = gc.base();
  if (v >= ip_version(12, 1, 0) && v < ip_version(13, 0, 0)) return DoorbellLayout::kSocV1;
  if (v >= ip_version(10, 0, 0)) return DoorbellLayout::kNavi10;
  if (v >= ip_version(9, 4, 3)) return DoorbellLayout::kLayout1;
  if (v >= ip_version(9, 4, 0)) return DoorbellLayout::kVega20;
  if (v >= ip_version(9, 0, 0)) return DoorbellLayout::kVega10;
  return DoorbellLayout::kNone;
}

const DoorbellAssignment& doorbell_assignment(DoorbellLayout layout) {
  const uint32_t index = static_cast<uint32_t>(layout);
  return kAssignments[index < sizeof(kAssignments) / sizeof(kAssignments[0]) ? index : 0];
}

bool sdma_doorbell(DoorbellLayout layout, uint32_t engine, uint16_t* value) {
  const DoorbellAssignment& a = doorbell_assignment(layout);
  if (a.sdma_step == 0 || engine >= a.sdma_engines) [[unlikely]] return false;
  *value = static_cast<uint16_t>(a.sdma_first + a.sdma_step * engine);
  return true;
}

uint32_t doorbell_slot(DoorbellLayout layout, uint32_t value) { return doorbell_assignment(layout).is_64bit ? value * 2 : value; }

bool doorbell_area(DoorbellLayout layout, uint64_t bar_bytes, uint32_t cpu_page_bytes, DoorbellArea* area) {
  if (layout == DoorbellLayout::kNone || cpu_page_bytes < 4 || (cpu_page_bytes & 3) != 0) [[unlikely]] return false;
  const DoorbellAssignment& a = doorbell_assignment(layout);
  const uint64_t bar_slots = bar_bytes / 4;
  const uint64_t assigned = a.is_64bit ? 2 * uint64_t{a.highest} + 1 : uint64_t{a.highest} + 1;
  uint64_t kernel = bar_slots < assigned ? bar_slots : assigned;
  if (layout != DoorbellLayout::kLegacy) kernel += 0x400;   // Vega 10 and later: the SDMA page-queue doorbells of the second page
  const uint64_t page_slots = cpu_page_bytes / 4;
  kernel = (kernel + page_slots - 1) / page_slots * page_slots;
  const uint64_t user_first = kernel + page_slots;   // one page for the MES's own kernel use
  if (user_first > bar_slots || bar_slots > UINT32_MAX) [[unlikely]] return false;
  area->kernel_slots = static_cast<uint32_t>(kernel);
  area->mes_first_slot = static_cast<uint32_t>(kernel);
  area->user_first_slot = static_cast<uint32_t>(user_first);
  area->total_slots = static_cast<uint32_t>(bar_slots);
  return true;
}

IhDoorbells ih_doorbells(DoorbellLayout layout) {
  const DoorbellAssignment& a = doorbell_assignment(layout);
  IhDoorbells d;
  if (!a.is_64bit) {
    d.ring0 = a.ih_ring0;
    d.ring1 = d.retry_cam = 0xFFFFFFFFu;   // one ring, no retry CAM before SOC15
    return d;
  }
  d.ring0 = uint32_t{a.ih_ring0} << 1;
  d.ring1 = (uint32_t{a.ih_ring0} + 1) << 1;
  d.retry_cam = (uint32_t{a.ih_ring0} + 2) << 1;
  return d;
}

}  // namespace hardware::amd_core
