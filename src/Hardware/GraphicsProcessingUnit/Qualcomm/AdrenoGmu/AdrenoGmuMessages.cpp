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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include <initializer_list>

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kLegacyGxEntries = 16, kLegacyCxEntries = 4;
constexpr uint32_t kAcdDataDwords = 32;   // 16 levels x stride 2
constexpr uint32_t kAcdNoLevel = 0xffffffffu;

uint32_t khz(uint64_t hz) { return static_cast<uint32_t>(hz / 1000); }

// Pushes `values` in order; false as soon as one does not fit.
[[nodiscard]] bool push_all(HfiPayload* out, std::initializer_list<uint32_t> values) {
  for (const uint32_t v : values)
    if (!out->push(v)) [[unlikely]] return false;
  return true;
}

}  // namespace

bool build_init(uint32_t debug_address, uint32_t debug_bytes, BootState state, HfiPayload* out) {
  out->clear();
  return push_all(out, {0, debug_address, debug_bytes, static_cast<uint32_t>(state)});
}

bool build_fw_version(HfiPayload* out) {
  out->clear();
  return out->push(kLegacyHfiVersion);
}

void build_empty(HfiPayload* out) { out->clear(); }

bool build_core_fw_start(HfiPayload* out) {
  out->clear();
  return out->push(0);
}

PerfTableForm perf_table_form(const ChipInfo& chip) {
  if (generation(chip) == Generation::A8xx) return PerfTableForm::A8xx;
  return chip.power == PowerControl::LegacyGmu ? PerfTableForm::V1 : PerfTableForm::V2;
}

bool build_perf_table(PerfTableForm form, const PerfTableInput& input, HfiPayload* out) {
  out->clear();
  if (!input.gpu || !input.gmu) [[unlikely]] return false;
  const uint32_t gpu_levels = input.gpu->count, gmu_levels = input.gmu->count;
  if (gpu_levels == 0 || gmu_levels == 0 || input.gx_votes.size() < gpu_levels || input.cx_votes.size() < gmu_levels) [[unlikely]] return false;
  if (form == PerfTableForm::A8xx) {
    if (input.dependency_votes.size() < gpu_levels) [[unlikely]] return false;
    if (!push_all(out, {0, kTableGpuPerf, gpu_levels, 3})) [[unlikely]] return false;
    for (uint32_t i = 0; i < gpu_levels; ++i)
      if (!push_all(out, {input.gx_votes[i], input.dependency_votes[i], khz(input.gpu->entry[i].hz)})) [[unlikely]] return false;
    if (!push_all(out, {gmu_levels, 2})) [[unlikely]] return false;
    for (uint32_t i = 0; i < gmu_levels; ++i)
      if (!push_all(out, {input.cx_votes[i], khz(input.gmu->entry[i].hz)})) [[unlikely]] return false;
    return true;
  }
  if (gpu_levels > kLegacyGxEntries || gmu_levels > kLegacyCxEntries) [[unlikely]] return false;
  if (!push_all(out, {gpu_levels, gmu_levels})) [[unlikely]] return false;
  for (uint32_t i = 0; i < kLegacyGxEntries; ++i) {
    const bool used = i < gpu_levels;
    const uint32_t vote = used ? input.gx_votes[i] : 0, freq = used ? khz(input.gpu->entry[i].hz) : 0;
    const bool ok = form == PerfTableForm::V2 ? push_all(out, {vote, 0xffffffffu, freq}) : push_all(out, {vote, freq});
    if (!ok) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < kLegacyCxEntries; ++i) {
    const bool used = i < gmu_levels;
    if (!push_all(out, {used ? input.cx_votes[i] : 0, used ? khz(input.gmu->entry[i].hz) : 0})) [[unlikely]] return false;
  }
  return true;
}

bool build_bw_table(const BandwidthTable& table, HfiPayload* out) {
  out->clear();
  if (table.levels == 0 || table.levels > BandwidthTable::kMaxDdrLevels || table.ddr_commands > BandwidthTable::kMaxDdrCommands ||
      table.cnoc_commands > BandwidthTable::kMaxCnocCommands) [[unlikely]] {
    return false;
  }
  if (!push_all(out, {table.levels, table.cnoc_commands, table.ddr_commands, table.cnoc_wait, table.ddr_wait})) [[unlikely]] return false;
  for (const uint32_t address : table.cnoc_address)
    if (!out->push(address)) [[unlikely]] return false;
  for (const auto& level : table.cnoc_data)
    for (const uint32_t data : level)
      if (!out->push(data)) [[unlikely]] return false;
  for (const uint32_t address : table.ddr_address)
    if (!out->push(address)) [[unlikely]] return false;
  for (const auto& level : table.ddr_data)
    for (const uint32_t data : level)
      if (!out->push(data)) [[unlikely]] return false;
  return true;
}

bool has_acd(const FrequencyTable& gpu) {
  for (uint32_t i = 1; i < gpu.count; ++i) {
    const uint32_t value = gpu.entry[i].acd_level;
    if (value != 0 && value != kAcdNoLevel) return true;
  }
  return false;
}

AossAcdStatus notify_aoss_acd(IAdrenoGmuAoss* aoss, const FrequencyTable& gpu) {
  const bool acd = has_acd(gpu);
  if (!aoss) return acd ? AossAcdStatus::NoMailbox : AossAcdStatus::Ok;
  const bool sent = aoss->send(acd ? kAossAcdOn : kAossAcdOff);
  if (!sent && acd) [[unlikely]] return AossAcdStatus::Failed;
  return AossAcdStatus::Ok;
}

bool build_acd_table(const FrequencyTable& gpu, HfiPayload* out) {
  out->clear();
  if (gpu.count > kAcdDataDwords) [[unlikely]] return false;
  uint32_t enable = 0, levels = 0;
  uint32_t data[kAcdDataDwords] = {};
  for (uint32_t i = 1; i < gpu.count; ++i) {
    const uint32_t value = gpu.entry[i].acd_level;
    if (value == 0 || value == kAcdNoLevel) continue;
    enable |= 1u << i;
    data[levels++] = value;
  }
  if (enable == 0) return false;   // no level has ACD: the message is not sent
  if (!push_all(out, {1, enable, 1, levels})) [[unlikely]] return false;
  for (const uint32_t value : data)
    if (!out->push(value)) [[unlikely]] return false;
  return true;
}

bool build_clx_table(const ClxTable& clx, HfiPayload* out) {
  out->clear();
  if (!out->push(kClxTableVersion)) [[unlikely]] return false;
  for (const ClxDomain& d : clx.domains)
    if (!push_all(out, {d.data, d.clxt, d.clxh, d.urgent_mode, d.leakage_enable, d.budget})) [[unlikely]] return false;
  return true;
}

bool build_limits_table(const ClxTable& clx, HfiPayload* out) {
  out->clear();
  if (clx.limit_count == 0 || clx.limit_count > 4) [[unlikely]] return false;
  if (!push_all(out, {0, kTableLimitsMit, clx.limit_count, 8})) [[unlikely]] return false;
  for (uint32_t i = 0; i < clx.limit_count; ++i) {
    const LimitsEntry& e = clx.limits[i];
    // Byte 0 feature, byte 1 domain, bytes 2-3 feature revision (0); then enable, message path (0), leakage enable (0), mode (0), sid,
    // mitigation time, current limit.
    const uint32_t id = uint32_t{e.feature} | (uint32_t{e.domain} << 8);
    if (!push_all(out, {id, e.enable, 0, 0, 0, e.sid, e.mitigation_time_us, e.limit_ma})) [[unlikely]] return false;
  }
  return true;
}

bool build_feature_ctrl(uint32_t feature, uint32_t enable, uint32_t data, HfiPayload* out) {
  out->clear();
  return push_all(out, {feature, enable, data});
}

bool build_gx_bw_perf_vote(uint32_t perf_index, uint32_t bandwidth_word, HfiPayload* out) {
  out->clear();
  return push_all(out, {kAckTypeBlocking, perf_index, bandwidth_word});
}

bool build_prepare_slumber(HfiPayload* out) {
  out->clear();
  return push_all(out, {0, 0});
}

bool build_cp_me_init(const ChipInfo& chip, uint64_t power_up_list, CpPayload* out) {
  *out = CpPayload{};
  const uint32_t low = static_cast<uint32_t>(power_up_list), high = static_cast<uint32_t>(power_up_list >> 32);
  const auto set = [out](std::initializer_list<uint32_t> words) {
    for (const uint32_t w : words) out->word[out->count++] = w;
  };
  if (generation(chip) == Generation::A6xx) {
    if (power_up_list == 0) {
      // Linux: contexts, error detection, header dump (two zeros), workaround (0), and two trailing zeros.
      set({kMeInitMultipleContexts | kMeInitErrorDetection | kMeInitHeaderDump | kMeInitDefaultReset | kMeInitUcodeWorkaround, 3, 0x20000000, 0, 0,
           0, 0, 0});
    } else {
      // KGSL: as above plus the operation mode and the power-up list with flags 0.
      set({kMeInitMultipleContexts | kMeInitErrorDetection | kMeInitHeaderDump | kMeInitDefaultReset | kMeInitUcodeWorkaround |
               kMeInitOperationMode | kMeInitRegisterListLocked,
           3, 0x20000000, 0, 0, 0, 2, low, high, 0});
    }
    return true;
  }
  if (power_up_list == 0) [[unlikely]] return false;
  set({kMeInitMultipleContexts | kMeInitErrorDetection | kMeInitDefaultReset | kMeInitOperationMode | kMeInitRegisterListLocked, 3, 0x20000000, 2,
       low, high, 0x80000000u});
  return true;
}

bool build_cp_thread_control_for_init(const ChipInfo& chip, CpPayload* out) {
  *out = CpPayload{};
  if (generation(chip) == Generation::A6xx) return false;
  out->word[0] = 1u << 27;
  out->count = 1;
  return true;
}

}  // namespace hardware::adreno_gmu
