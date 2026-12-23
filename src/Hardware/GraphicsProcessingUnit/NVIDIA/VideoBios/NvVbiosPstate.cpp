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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPstate.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

// Clamps `khz` of `domain` with the boost table when the domain is a core domain. Absent: no boost entry for the P-state (unchanged).
NvVbiosTableStatus clamp_core(const NvVbiosRom& rom, const NvVbiosPstateInputs& in, uint8_t pstate, uint32_t domain, uint32_t khz,
                              uint32_t* out) {
  *out = khz;
  if (in.boost == nullptr || domain >= 32 || ((in.core_domains >> domain) & 1) == 0) return NvVbiosTableStatus::Absent;
  // Building P-states does not scale by the sub-entry's percentage (only an "adjust" does).
  return boost_clamp(rom, *in.boost, pstate, static_cast<uint8_t>(domain), khz, false, out);
}

}  // namespace

NvVbiosTableStatus build_pstate(const NvVbiosRom& rom, const NvVbiosPstateInputs& in, uint32_t index, NvVbiosPstate* out) {
  if (in.perf == nullptr) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosPstate p;
  p.perf_index = index;
  NvVbiosTableStatus status = read_perf_entry(rom, *in.perf, index, in.chipset, &p.entry);
  if (status != NvVbiosTableStatus::Ok) return status;
  const bool domains = !in.perf->bmp_form && in.perf->version == 0x40;
  if (domains) {
    p.domain_count = p.entry.domain_count;
    for (uint32_t d = 0; d < p.domain_count; ++d) {
      status = clamp_core(rom, in, p.entry.pstate, d, p.entry.domain_khz[d], &p.domain_khz[d]);
      if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
      p.boost_applied |= status == NvVbiosTableStatus::Ok;
    }
  }
  if (in.cstep != nullptr) {
    uint32_t cstep_index = 0;
    NvVbiosCstepEntry cstep;
    status = find_cstep_entry(rom, *in.cstep, p.entry.pstate, &cstep_index, &cstep);
    if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
    if (status == NvVbiosTableStatus::Ok) {
      p.has_cstep = true;
      p.cstep_highest = cstep.highest_extra;
    }
  }
  *out = p;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus build_clock_states(const NvVbiosRom& rom, const NvVbiosPstateInputs& in, const NvVbiosPstate& p,
                                      ArrayView<NvVbiosClockState> storage, NvVbiosClockStateList* out) {
  NvVbiosClockStateList list;
  *out = list;
  if (in.cstep == nullptr || !p.has_cstep || p.domain_count == 0) return NvVbiosTableStatus::Absent;
  if (p.cstep_highest >= in.cstep->extra_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  for (int32_t x = p.cstep_highest; x >= 0; --x) {
    NvVbiosCstepExtra extra;
    NvVbiosTableStatus status = read_cstep_extra(rom, *in.cstep, static_cast<uint32_t>(x), &extra);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status == NvVbiosTableStatus::Truncated ? status : NvVbiosTableStatus::Invalid;
    uint32_t min_uv = 0;
    status = vmap_min_voltage(rom, in.vmap, extra.voltage_id, &min_uv);
    if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
    if (status != NvVbiosTableStatus::Ok) {
      ++list.dropped_unknown_voltage;
      continue;
    }
    if (in.regulator_max_uv != 0 && min_uv > in.regulator_max_uv) {
      ++list.dropped_unreachable;
      continue;
    }
    if (list.count >= storage.size()) [[unlikely]] return NvVbiosTableStatus::Invalid;
    NvVbiosClockState& s = storage[list.count];
    s = NvVbiosClockState{};
    s.cstep_index = static_cast<uint8_t>(x);
    s.voltage_id = extra.voltage_id;
    s.min_uv = min_uv;
    s.cstep_khz = extra.khz;
    for (uint32_t d = 0; d < p.domain_count; ++d) {
      const bool core = d < 32 && ((in.core_domains >> d) & 1) != 0;
      if (!core) {
        s.domain_khz[d] = p.domain_khz[d];
        continue;
      }
      status = clamp_core(rom, in, p.entry.pstate, d, extra.khz, &s.domain_khz[d]);
      if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
    }
    ++list.count;
  }
  *out = list;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus graphics_clock_limits(const NvVbiosRom& rom, const NvVbiosVpstateHeader& h, NvVbiosGraphicsClockLimits* out) {
  NvVbiosGraphicsClockLimits limits;
  NvVbiosTableStatus status = vpstate_clock(rom, h, h.base_index, &limits.base_khz);
  if (status != NvVbiosTableStatus::Ok && status != NvVbiosTableStatus::Absent) [[unlikely]] return status;
  limits.has_base = status == NvVbiosTableStatus::Ok;
  status = vpstate_clock(rom, h, h.boost_index, &limits.boost_khz);
  if (status != NvVbiosTableStatus::Ok && status != NvVbiosTableStatus::Absent) [[unlikely]] return status;
  limits.has_boost = status == NvVbiosTableStatus::Ok;
  *out = limits;
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
