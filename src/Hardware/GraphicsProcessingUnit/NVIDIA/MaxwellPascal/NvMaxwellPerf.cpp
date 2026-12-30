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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPerf.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

namespace vb = nv_vbios;

void nvmaxwell_perf_map_domains(const uint32_t* position_khz, uint32_t count, uint32_t (&khz)[kNvMaxwellClockIndices], uint32_t* mem_khz) {
  for (uint32_t& k : khz) k = 0;
  if (mem_khz) *mem_khz = 0;
  if (!position_khz) [[unlikely]] return;
  for (const NvMaxwellClockDomainInfo& d : kNvMaxwellClockDomainTable) {
    if (d.position >= count) continue;
    const uint32_t value = position_khz[d.position];
    if (d.index == kNvMaxwellMemIndex) {
      if (mem_khz) *mem_khz = value;
    } else {
      khz[d.index] = value;
    }
  }
}

NvMaxwellStatus NvMaxwellPerf::init(const NvMaxwellPerfInputs& inputs) {
  ready_ = false;
  level_count_ = 0;
  cstate_count_ = 0;
  current_ = -1;
  report_ = NvMaxwellPerfReport{};
  inputs_ = inputs;
  if (!inputs.rom || inputs.crystal_khz == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const vb::NvVbiosRom& rom = *inputs.rom;

  vb::NvVbiosPerfHeader perf;
  const vb::NvVbiosTableStatus ps = vb::parse_perf_header(rom, inputs.pointers.perf, inputs.pointers.perf_is_bmp, &perf);
  if (ps == vb::NvVbiosTableStatus::Absent) return NvMaxwellStatus::NoFirmware;
  if (ps != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  if (perf.bmp_form || perf.version != 0x40) [[unlikely]] return NvMaxwellStatus::Unsupported;

  vb::NvVbiosBoostHeader boost;
  vb::NvVbiosCstepHeader cstep;
  const bool has_boost = vb::parse_boost_header(rom, inputs.pointers.boost, &boost) == vb::NvVbiosTableStatus::Ok;
  const bool has_cstep = vb::parse_cstep_header(rom, inputs.pointers.cstep, &cstep) == vb::NvVbiosTableStatus::Ok;
  has_vmap_ = vb::parse_vmap_table(rom, inputs.pointers.vmap, &vmap_) == vb::NvVbiosTableStatus::Ok;

  vb::NvVbiosPstateInputs pin;
  pin.perf = &perf;
  pin.chipset = inputs.chipset;
  pin.core_domains = vb::core_domain_mask(inputs.chipset);
  pin.boost = has_boost ? &boost : nullptr;
  pin.cstep = has_cstep ? &cstep : nullptr;
  pin.vmap = has_vmap_ ? &vmap_ : nullptr;
  pin.regulator_max_uv = volt_.max_uv();

  for (uint32_t i = 0; i < perf.entry_count && level_count_ < kNvMaxwellMaxPstates; ++i) {
    vb::NvVbiosPstate pstate;
    const vb::NvVbiosTableStatus s = vb::build_pstate(rom, pin, i, &pstate);
    if (s == vb::NvVbiosTableStatus::Absent) continue;   // an unused entry
    if (s != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    if (pstate.domain_count == 0) continue;               // a P-state without clocks has nothing to set
    NvMaxwellPerfLevel& level = levels_[level_count_];
    level = NvMaxwellPerfLevel{};
    level.pstate = pstate.entry.pstate;
    level.voltage_id = pstate.entry.voltage_id;
    nvmaxwell_perf_map_domains(pstate.domain_khz, pstate.domain_count, level.khz, &level.mem_khz);
    level.first_cstate = static_cast<uint8_t>(cstate_count_);
    if (pstate.has_cstep) {
      vb::NvVbiosClockStateList list;
      const uint32_t room = kNvMaxwellMaxClockStates - cstate_count_;
      const vb::NvVbiosTableStatus c =
          vb::build_clock_states(rom, pin, pstate, ArrayView<vb::NvVbiosClockState>(scratch_, room), &list);
      if (c == vb::NvVbiosTableStatus::Ok) {
        for (uint32_t k = 0; k < list.count; ++k) {
          NvMaxwellClockState& state = cstates_[cstate_count_ + k];
          state = NvMaxwellClockState{};
          state.voltage_id = scratch_[k].voltage_id;
          state.min_uv = scratch_[k].min_uv;
          nvmaxwell_perf_map_domains(scratch_[k].domain_khz, pstate.domain_count, state.khz, nullptr);
        }
        cstate_count_ += list.count;
        level.cstate_count = static_cast<uint8_t>(list.count);
      }
      // Another status (a cstep entry past the extra entries, a truncated entry, more states than fit) leaves the P-state without
      // clock states: its own clocks still work.
    }
    ++level_count_;
  }
  if (level_count_ == 0) [[unlikely]] return NvMaxwellStatus::BadFirmware;

  // The boot state: clocks of every documented domain, the memory clock and the voltage.
  for (const NvMaxwellClockDomainInfo& d : kNvMaxwellClockDomainTable) {
    const NvMaxwellStatus s = d.index == kNvMaxwellMemIndex ? nvmaxwell_clk_read_mem(bar0_, inputs.crystal_khz, &boot_mem_khz_)
                                                            : nvmaxwell_clk_read_index(bar0_, inputs.crystal_khz, d.index, &boot_khz_[d.index]);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  uint32_t uv = 0;
  const NvMaxwellStatus v = volt_.get(&uv);
  if (v == NvMaxwellStatus::DeviceLost || v == NvMaxwellStatus::PrivError) [[unlikely]] return v;
  boot_uv_known_ = v == NvMaxwellStatus::Ok;
  boot_uv_ = boot_uv_known_ ? uv : 0;
  ready_ = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPerf::voltage_for(uint8_t voltage_id, int32_t celsius, uint32_t* uv) const {
  if (!uv || !inputs_.rom) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (vb::vmap_voltage(*inputs_.rom, has_vmap_ ? &vmap_ : nullptr, voltage_id, inputs_.speedo, celsius, uv) != vb::NvVbiosTableStatus::Ok)
      [[unlikely]]
    return NvMaxwellStatus::BadFirmware;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPerf::set_level(uint32_t index, int32_t cstate, int32_t celsius) {
  NvMaxwellPerfReport r;
  r.level = index;
  r.cstate = cstate;
  const auto done = [&](NvMaxwellStatus status) {
    r.status = status;
    report_ = r;
    return status;
  };
  if (!ready_) [[unlikely]] return done(NvMaxwellStatus::Unsupported);
  if (index >= level_count_) [[unlikely]] return done(NvMaxwellStatus::BadArgument);
  const NvMaxwellPerfLevel& level = levels_[index];
  if (cstate >= static_cast<int32_t>(level.cstate_count) || cstate < -1) [[unlikely]] return done(NvMaxwellStatus::BadArgument);
  if (!voltage_scaling()) [[unlikely]] return done(NvMaxwellStatus::Unsupported);

  const NvMaxwellClockState* state = cstate >= 0 ? &cstates_[level.first_cstate + static_cast<uint32_t>(cstate)] : nullptr;
  const uint32_t(&khz)[kNvMaxwellClockIndices] = state ? state->khz : level.khz;
  const uint8_t voltage_id = state ? state->voltage_id : level.voltage_id;
  r.memory_kept = level.mem_khz != 0 && level.mem_khz != boot_mem_khz_;

  // Everything that can fail without touching the hardware first: the clock settings and the voltage.
  NvMaxwellClockLevel settings;
  NvMaxwellStatus s = nvmaxwell_clk_calc_level(bar0_, inputs_.crystal_khz, khz, inputs_.limits, &settings);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return done(s);
  s = voltage_for(voltage_id, celsius, &r.level_uv);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return done(s);
  r.floored = r.level_uv < boot_uv_;
  r.target_uv = r.floored ? boot_uv_ : r.level_uv;
  s = volt_.get(&r.uv_before);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return done(s);
  r.uv_after = r.uv_before;

  // 15.1: raise the voltage if needed, the domain clocks, lower the voltage if possible.
  if (r.target_uv > r.uv_before) {
    s = volt_.set(r.target_uv, &r.uv_after);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return done(s);
    r.raised = true;
  }
  s = nvmaxwell_clk_program(bar0_, time_, settings);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    current_ = -1;   // partly switched: no level describes the clocks now
    return done(s);
  }
  current_ = static_cast<int32_t>(index);
  if (r.target_uv < r.uv_before) {
    s = volt_.set(r.target_uv, &r.uv_after);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return done(s);   // the voltage stays at the old, higher value: safe for the new clocks
    r.lowered = true;
  }
  return done(NvMaxwellStatus::Ok);
}

}  // namespace hardware::nv_maxwell
