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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwKvDpm.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

namespace {

enum Media : uint32_t { kUvd = 0, kVce = 1, kSamu = 2, kAcp = 3, kMediaCount = 4 };

struct BypassCode {
  uint32_t clock;
  uint8_t code;
};
// 15.3.3 step 3: graphics levels, and UVD/VCE/SAMU levels.
constexpr BypassCode kGraphicsBypass[] = {{40000, 3}, {30000, 2}, {26600, 7}, {20000, 6}, {10000, 8}};
constexpr BypassCode kMediaBypass[] = {{40000, 3}, {30000, 2}, {20000, 7}, {15000, 6}, {10000, 8}};
constexpr uint32_t kBypassWindow = 200;   // 2 MHz

uint8_t bypass_code(ArrayView<const BypassCode> table, uint32_t clock) {
  for (const BypassCode& entry : table) {
    // |clock - entry.clock| <= 200, as one unsigned range check.
    if (clock - (entry.clock - kBypassWindow) <= 2 * kBypassWindow) return entry.code;
  }
  return 0;
}

KvStatus from_smc(SmcStatus status) { return status == SmcStatus::Ok ? KvStatus::Ok : KvStatus::SmcAccess; }

// The DIDT CTRL0 register of each ramping capability.
struct DidtBlock {
  bool KvCaps::*cap;
  uint32_t reg;
};
constexpr DidtBlock kDidtBlocks[] = {
    {&KvCaps::sq_ramping, kDidtSqCtrl0}, {&KvCaps::db_ramping, kDidtDbCtrl0},
    {&KvCaps::td_ramping, kDidtTdCtrl0}, {&KvCaps::tcp_ramping, kDidtTcpCtrl0}};

int32_t clamp_temperature(int32_t t) { return t < 0 ? 0 : (t > 255 ? 255 : t); }

}  // namespace

const char* kv_status_name(KvStatus status) {
  switch (status) {
    case KvStatus::Ok: return "ok";
    case KvStatus::BadPlatform: return "bad IntegratedSystemInfo";
    case KvStatus::BadTable: return "bad dependency table";
    case KvStatus::NoDivider: return "no engine-PLL post divider";
    case KvStatus::SmcAccess: return "SMC RAM access refused";
    case KvStatus::MessageFailed: return "SMU message failed";
    case KvStatus::HookFailed: return "hook failed";
    case KvStatus::NotEnabled: return "DPM not enabled";
    case KvStatus::BadState: return "bad power state";
  }
  return "?";
}

uint32_t kv_vid_to_mv(uint32_t vid) {
  constexpr uint32_t kTop = 6200, kStep = 25;
  return vid > kTop / kStep ? 0 : kTop - kStep * vid;
}

uint8_t kv_graphics_bypass_code(uint32_t sclk) { return bypass_code(ArrayView<const BypassCode>(kGraphicsBypass, 5), sclk); }
uint8_t kv_media_bypass_code(uint32_t clock) { return bypass_code(ArrayView<const BypassCode>(kMediaBypass, 5), clock); }

uint8_t kv_deep_sleep_divider_id(uint32_t sclk, bool deep_sleep) {
  if (!deep_sleep || sclk < kKvMinSclk) return 0;
  uint8_t id = kKvMaxDeepSleepDivId;
  while (id > 0 && (sclk >> id) < kKvMinSclk) --id;
  return id;
}

bool kv_nb_dpm_allowed(uint16_t subsystem_vendor) { return subsystem_vendor != kKvNoNbDpmSubsystemVendor; }

KvCaps kv_default_caps(Chip chip, uint16_t subsystem_vendor) {
  KvCaps caps;
  caps.nb_dpm_allowed = kv_nb_dpm_allowed(subsystem_vendor);
  caps.bapm = chip == Chip::Kabini || chip == Chip::Mullins;
  return caps;
}

KvStatus kv_parse_platform(const KvSystemInfoValues& values, KvPlatform* out) {
  if (values.content_revision != kKvSystemInfoRevision) [[unlikely]] return KvStatus::BadPlatform;
  KvPlatform p;
  p.boot_sclk = values.boot_sclk;
  p.boot_uma_clock = values.boot_uma_clock;
  p.boot_nb_voltage_index = values.boot_nb_voltage_index;
  p.htc_temperature_limit = values.htc_temperature_limit == 0 ? kKvHtcLimitDefault : values.htc_temperature_limit;
  p.htc_hysteresis = values.htc_hysteresis == 0 ? kKvHtcHysteresisDefault : values.htc_hysteresis;
  if (p.htc_temperature_limit <= p.htc_hysteresis) [[unlikely]] return KvStatus::BadPlatform;
  p.nb_dpm_present = (values.system_config & (1u << 3)) != 0;
  p.dfs_bypass_allowed = (values.gpu_cap_info & 0x10u) != 0;
  for (uint32_t i = 0; i < kKvNbPstates; ++i) {
    p.nb_pstate_memory_clock[i] = values.nb_pstate_memory_clock[i];
    p.nb_pstate_nclk[i] = values.nb_pstate_nclk[i];
  }
  // The SCLK/voltage mapping: entries with strictly increasing clocks (zero clocks and repeats left out).
  uint32_t previous = 0;
  bool used[kKvMaxVidEntries] = {};
  KvVidMapping vid[kKvMaxVidEntries] = {};
  for (const KvAvailableSclk& entry : values.available_sclk) {
    if (entry.sclk == 0) continue;
    if (entry.voltage_index >= kKvMaxVidEntries || entry.voltage_id > 0xFF) [[unlikely]] return KvStatus::BadPlatform;
    if (entry.sclk > previous) {
      p.sclk_map[p.sclk_map_count++] = KvSclkVoltage{entry.sclk, static_cast<uint8_t>(entry.voltage_index)};
      previous = entry.sclk;
    }
    // The 2-bit to 7-bit VID mapping: each listed index maps to its 7-bit VID (a later entry with the same index wins).
    vid[entry.voltage_index] = KvVidMapping{static_cast<uint8_t>(entry.voltage_index), static_cast<uint8_t>(entry.voltage_id)};
    used[entry.voltage_index] = true;
  }
  // Compacted: the indices that have a non-zero 7-bit VID, in index order, without holes.
  for (uint32_t i = 0; i < kKvMaxVidEntries; ++i) {
    if (used[i] && vid[i].vid_7bit != 0) p.vid_map[p.vid_map_count++] = vid[i];
  }
  *out = p;
  return KvStatus::Ok;
}

void kv_encode_graphics_level(const KvGraphicsLevel& l, ByteView out) {
  ByteWriter w(out);
  w.be32(l.min_vdd_nb);
  w.be32(l.sclk);
  w.u8(l.vid);
  w.u8(l.vid_offset);
  w.be16(l.activity_target);
  w.u8(l.power_throttle);
  w.u8(l.gnb_slow);
  w.u8(l.force_nb_ps1);
  w.u8(l.sclk_did);
  w.u8(l.display_watermark);
  w.u8(l.enabled_for_activity);
  w.u8(l.enabled_for_throttle);
  w.u8(l.up_h);
  w.u8(l.down_h);
  w.u8(l.voltage_down_h);
  w.u8(l.deep_sleep_div_id);
  w.u8(l.clk_bypass_cntl);
  w.be32(0);   // reserved
}

// ------------------------------------------------------------------------------------------------------------------------------------------ AmdFwKvDpm

AmdFwKvDpm::AmdFwKvDpm(AmdFwSmc& smc, LegacyMailbox& mailbox, IKvDpmHooks& hooks, Chip chip, const KvPlatform& platform, const KvCaps& caps)
    : smc_(smc), mailbox_(mailbox), hooks_(hooks), chip_(chip), platform_(platform), caps_(caps) {}

KvStatus AmdFwKvDpm::set_tables(const KvTables& tables) {
  if (tables.vddc_on_sclk.size() > kKvMaxLevels || tables.uvd.size() > kKvMaxLevels || tables.vce.size() > kKvMaxLevels ||
      tables.samu.size() > kKvMaxLevels || tables.acp.size() > kKvMaxLevels) [[unlikely]] {
    return KvStatus::BadTable;
  }
  kernel::ScopedMutex guard(mutex_);
  sclk_table_ = SourceTable{};
  for (const KvClockVoltage& e : tables.vddc_on_sclk) {
    sclk_table_.entries[sclk_table_.count++] = SourceEntry{e.clock, 0, kv_vid_to_mv(e.vid), e.vid};
  }
  has_sclk_table_ = sclk_table_.count != 0;
  // The multimedia voltages are VID codes: converted to mV once.
  for (SourceTable& t : media_source_) t = SourceTable{};
  for (const KvUvdClockVoltage& e : tables.uvd) {
    SourceTable& t = media_source_[kUvd];
    t.entries[t.count++] = SourceEntry{e.vclk, e.dclk, kv_vid_to_mv(e.vid), e.vid};
  }
  for (const KvVceClockVoltage& e : tables.vce) {
    SourceTable& t = media_source_[kVce];
    t.entries[t.count++] = SourceEntry{e.evclk, e.ecclk, kv_vid_to_mv(e.vid), e.vid};
  }
  for (const KvClockVoltage& e : tables.samu) {
    SourceTable& t = media_source_[kSamu];
    t.entries[t.count++] = SourceEntry{e.clock, 0, kv_vid_to_mv(e.vid), e.vid};
  }
  for (const KvClockVoltage& e : tables.acp) {
    SourceTable& t = media_source_[kAcp];
    t.entries[t.count++] = SourceEntry{e.clock, 0, kv_vid_to_mv(e.vid), e.vid};
  }
  return KvStatus::Ok;
}

uint32_t AmdFwKvDpm::vid2_to_mv(uint8_t vid_2bit) const {
  if (has_sclk_table_) {
    const uint32_t index = vid_2bit < sclk_table_.count ? vid_2bit : sclk_table_.count - 1u;
    return sclk_table_.entries[index].mv;
  }
  if (platform_.vid_map_count == 0) [[unlikely]] return kv_vid_to_mv(0);
  uint8_t vid7 = platform_.vid_map[platform_.vid_map_count - 1].vid_7bit;
  for (uint32_t i = 0; i < platform_.vid_map_count; ++i) {
    if (platform_.vid_map[i].vid_2bit == vid_2bit) {
      vid7 = platform_.vid_map[i].vid_7bit;
      break;
    }
  }
  return kv_vid_to_mv(vid7);
}

uint8_t AmdFwKvDpm::vid7_to_vid2(uint32_t vid_7bit) const {
  if (platform_.vid_map_count == 0) [[unlikely]] return 0;
  for (uint32_t i = 0; i < platform_.vid_map_count; ++i) {
    if (platform_.vid_map[i].vid_7bit == vid_7bit) return platform_.vid_map[i].vid_2bit;
  }
  return platform_.vid_map[platform_.vid_map_count - 1].vid_2bit;
}

const KvMediaLevel& AmdFwKvDpm::media_level(uint32_t table, uint32_t index) const {
  const MediaTable& t = media_[table < kMediaCount ? table : 0];
  return t.levels[index < kKvMaxLevels ? index : 0];
}

uint32_t AmdFwKvDpm::media_level_count(uint32_t table) const { return media_[table < kMediaCount ? table : 0].count; }

// ------------------------------------------------------------------------------------------------------------------------------------------ helpers

KvStatus AmdFwKvDpm::send(uint32_t message) {
  const SmuStatus status = mailbox_.send(static_cast<uint16_t>(message));
  if (status != SmuStatus::Ok) [[unlikely]] {
    failed_message_ = static_cast<uint16_t>(message);
    failed_status_ = status;
    return KvStatus::MessageFailed;
  }
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::send(uint32_t message, uint32_t argument) {
  const SmuStatus status = mailbox_.send(static_cast<uint16_t>(message), argument, true);
  if (status != SmuStatus::Ok) [[unlikely]] {
    failed_message_ = static_cast<uint16_t>(message);
    failed_status_ = status;
    return KvStatus::MessageFailed;
  }
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::query(uint32_t message, uint32_t* result) {
  const SmuStatus status = kv_query(mailbox_, smc_, static_cast<uint16_t>(message), result);
  if (status != SmuStatus::Ok) [[unlikely]] {
    failed_message_ = static_cast<uint16_t>(message);
    failed_status_ = status;
    return KvStatus::MessageFailed;
  }
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::write_bytes(uint32_t offset, ConstByteView bytes) {
  if (offset > kKvDpmTableBytes || bytes.size() > kKvDpmTableBytes - offset) [[unlikely]] return KvStatus::SmcAccess;
  return from_smc(smc_.copy_to_smc(dpm_table_ + offset, bytes, smc_.layout().ram_limit));
}

KvStatus AmdFwKvDpm::write_u8(uint32_t offset, uint8_t value) { return write_bytes(offset, ConstByteView(&value, 1)); }

KvStatus AmdFwKvDpm::write_be16(uint32_t offset, uint16_t value) {
  const uint8_t bytes[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  return write_bytes(offset, ConstByteView(bytes, 2));
}

KvStatus AmdFwKvDpm::write_be32(uint32_t offset, uint32_t value) {
  const uint8_t bytes[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8),
                            static_cast<uint8_t>(value)};
  return write_bytes(offset, ConstByteView(bytes, 4));
}

uint32_t AmdFwKvDpm::valid_mask() const {
  uint32_t mask = 0;
  for (uint32_t i = lowest_valid_; i <= highest_valid_ && i < kKvMaxLevels; ++i) mask |= 1u << i;
  return mask;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ levels

KvStatus AmdFwKvDpm::init_graphics_levels() {
  const uint32_t sources = has_sclk_table_ ? sclk_table_.count : platform_.sclk_map_count;
  uint32_t count = 0;
  for (KvGraphicsLevel& l : levels_) l = KvGraphicsLevel{};
  for (uint32_t i = 0; i < sources && i < kKvMaxLevels; ++i) {
    uint32_t clock, mv;
    if (has_sclk_table_) {
      clock = sclk_table_.entries[i].clock;
      // The table's VID goes back to its 2-bit index, whose voltage is then taken (15.3.3 "Platform data").
      mv = vid2_to_mv(vid7_to_vid2(sclk_table_.entries[i].vid));
    } else {
      clock = platform_.sclk_map[i].sclk;
      mv = vid2_to_mv(platform_.sclk_map[i].vid_2bit);
    }
    if (caps_.high_voltage_limit_mv != 0 && mv > caps_.high_voltage_limit_mv) break;
    const Optional<uint8_t> divider = hooks_.engine_post_divider(clock);
    if (!divider.has_value()) [[unlikely]] return KvStatus::NoDivider;
    KvGraphicsLevel& l = levels_[count++];
    l.sclk = clock;
    l.sclk_did = *divider;
    l.min_vdd_nb = mv;
    l.activity_target = kKvActivityTarget;
    l.voltage_down_h = 0;
    l.enabled_for_throttle = 1;
    l.clk_bypass_cntl = platform_.dfs_bypass_allowed ? kv_graphics_bypass_code(clock) : 0;
  }
  if (count == 0) [[unlikely]] return KvStatus::BadTable;
  level_count_ = count;
  // The boot level: the highest level at the VBIOS boot SCLK, else level 0. Only it is enabled for activity.
  boot_level_ = 0;
  for (uint32_t i = count; i-- > 0;) {
    if (levels_[i].sclk == platform_.boot_sclk) {
      boot_level_ = i;
      break;
    }
  }
  for (KvGraphicsLevel& l : levels_) l.enabled_for_activity = 0;
  levels_[boot_level_].enabled_for_activity = 1;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::upload_graphics_levels() {
  uint8_t image[kKvMaxLevels * kKvGraphicsLevelBytes];
  for (uint32_t i = 0; i < kKvMaxLevels; ++i) {
    kv_encode_graphics_level(levels_[i], ByteView(image + i * kKvGraphicsLevelBytes, kKvGraphicsLevelBytes));
  }
  KvStatus status = write_bytes(kvdpm::kGraphicsLevel, ConstByteView(image, sizeof(image)));
  if (status != KvStatus::Ok) [[unlikely]] return status;
  return write_u8(kvdpm::kGraphicsDpmLevelCount, static_cast<uint8_t>(level_count_));
}

KvStatus AmdFwKvDpm::populate_media(uint32_t which) {
  const SourceTable& source = media_source_[which];
  MediaTable& table = media_[which];
  table = MediaTable{};
  if (source.count == 0) return KvStatus::Ok;   // nothing for an empty table
  const bool bypass = platform_.dfs_bypass_allowed && which != kAcp;
  for (uint32_t i = 0; i < source.count; ++i) {
    const SourceEntry& e = source.entries[i];
    if (which != kAcp && caps_.high_voltage_limit_mv != 0 && e.mv > caps_.high_voltage_limit_mv) break;
    KvMediaLevel& l = table.levels[table.count];
    l.clock = e.clock;
    l.min_voltage = static_cast<uint16_t>(e.mv);
    const Optional<uint8_t> divider = hooks_.engine_post_divider(e.clock);
    if (!divider.has_value()) [[unlikely]] return KvStatus::NoDivider;
    l.divider = *divider;
    l.bypass = bypass ? kv_media_bypass_code(e.clock) : 0;
    if (which == kUvd) {
      l.clock2 = e.clock2;
      const Optional<uint8_t> divider2 = hooks_.engine_post_divider(e.clock2);
      if (!divider2.has_value()) [[unlikely]] return KvStatus::NoDivider;
      l.divider2 = *divider2;
      l.bypass2 = bypass ? kv_media_bypass_code(e.clock2) : 0;
    }
    ++table.count;
  }
  // All eight slots are written whatever the count.
  constexpr uint32_t kOffsets[kMediaCount] = {kvdpm::kUvdLevel, kvdpm::kVceLevel, kvdpm::kSamuLevel, kvdpm::kAcpLevel};
  constexpr uint32_t kCounts[kMediaCount] = {kvdpm::kUvdLevelCount, kvdpm::kVceLevelCount, kvdpm::kSamuLevelCount, kvdpm::kAcpLevelCount};
  constexpr uint32_t kIntervals[kMediaCount] = {kvdpm::kUvdInterval, kvdpm::kVceInterval, kvdpm::kSamuInterval, kvdpm::kAcpInterval};
  uint8_t image[kKvMaxLevels * kKvUvdLevelBytes] = {};
  ByteWriter w{ByteView(image, sizeof(image))};
  for (const KvMediaLevel& l : table.levels) {
    if (which == kUvd) {
      w.be32(l.clock);
      w.be32(l.clock2);
      w.be16(l.min_voltage);
      w.u8(l.divider);
      w.u8(l.divider2);
      w.u8(l.bypass);
      w.u8(l.bypass2);
      w.zeros(2);
    } else {
      w.be32(l.clock);
      w.be16(l.min_voltage);
      w.u8(l.divider);
      w.u8(l.bypass);   // ACP: 0 (no bypass field in use)
      w.be32(0);
    }
  }
  const uint32_t bytes = kKvMaxLevels * (which == kUvd ? kKvUvdLevelBytes : kKvExtClkLevelBytes);
  KvStatus status = write_bytes(kOffsets[which], ConstByteView(image, bytes));
  if (status != KvStatus::Ok) [[unlikely]] return status;
  status = write_u8(kCounts[which], table.count);
  if (status != KvStatus::Ok) [[unlikely]] return status;
  return write_u8(kIntervals[which], 1);
}

KvStatus AmdFwKvDpm::set_didt(bool enable) {
  for (const DidtBlock& block : kDidtBlocks) {
    if (!(caps_.*block.cap)) continue;
    if (!hooks_.didt_update(block.reg, kDidtCtrlEn, enable)) [[unlikely]] return KvStatus::HookFailed;
  }
  return KvStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ enable

KvStatus AmdFwKvDpm::enable() {
  kernel::ScopedMutex guard(mutex_);
  // 1. The firmware header.
  Smu7FirmwareHeader header;
  if (smu7_read_header(smc_, &header) != SmcStatus::Ok) [[unlikely]] return KvStatus::SmcAccess;
  if (header.dpm_table > smc_.layout().ram_limit || smc_.layout().ram_limit - header.dpm_table < kKvDpmTableBytes) [[unlikely]] {
    return KvStatus::SmcAccess;
  }
  dpm_table_ = header.dpm_table;
  KvStatus status;
  if (caps_.fps_cap) {
    if ((status = write_be16(kvdpm::kFpsHighT, kKvFpsHigh)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = write_be16(kvdpm::kFpsLowT, kKvFpsLow)) != KvStatus::Ok) [[unlikely]] return status;
  }
  // 2, 3. Graphics levels with their bypass codes.
  if ((status = init_graphics_levels()) != KvStatus::Ok) [[unlikely]] return status;
  if ((status = upload_graphics_levels()) != KvStatus::Ok) [[unlikely]] return status;
  // 4. UVD, VCE, SAMU, ACP.
  for (uint32_t which = 0; which < kMediaCount; ++which) {
    if ((status = populate_media(which)) != KvStatus::Ok) [[unlikely]] return status;
  }
  // 5, 6. Voting clients, activity monitor.
  smc_.write(kvsmc::kCgFreqTranVoting0, kvsmc::kFreqTranVotingEnable);
  smc_.update(kvsmc::kSclkPwrmgtCntl, kvsmc::kResetSclkCnt | kvsmc::kResetBusyCnt | kvsmc::kDynamicPmEn, kvsmc::kDynamicPmEn);
  // 7. GraphicsBootLevel, GraphicsInterval, GraphicsThermThrottleEnable, GraphicsVoltageChangeEnable (one dword at 0x2F0).
  const uint8_t graphics[4] = {static_cast<uint8_t>(boot_level_), 1, static_cast<uint8_t>(caps_.auto_thermal_throttling ? 1 : 0), 1};
  if ((status = write_bytes(kvdpm::kGraphicsBootLevel, ConstByteView(graphics, 4))) != KvStatus::Ok) [[unlikely]] return status;
  // 8, 9.
  if ((status = send(kv::kMsgEnableULV)) != KvStatus::Ok) [[unlikely]] return status;
  smc_.update(kvsmc::kGeneralPwrmgt, kvsmc::kGlobalPwrmgtEn, kvsmc::kGlobalPwrmgtEn);
  if ((status = send(kv::kMsgDPMEnable)) != KvStatus::Ok) [[unlikely]] return status;
  // 10. DIDT for the ramping capabilities present, then CAC.
  if ((status = set_didt(true)) != KvStatus::Ok) [[unlikely]] return status;
  if (caps_.cac && (status = send(kv::kMsgEnableCac)) != KvStatus::Ok) [[unlikely]] return status;
  // 11.
  acp_boot_level_ = kKvAcpBootLevelUnset;
  if ((status = send(kv::kMsgDisableBAPM)) != KvStatus::Ok) [[unlikely]] return status;
  lowest_valid_ = 0;
  highest_valid_ = level_count_ - 1;
  current_evclk_ = 0;
  vce_dpm_on_ = false;
  enabled_ = true;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::late_enable(int32_t low, int32_t high) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  set_thermal_range_locked(low, high);
  set_thermal_interrupt_locked(true);
  KvStatus status;
  if ((status = set_acp_gated_locked(true)) != KvStatus::Ok) [[unlikely]] return status;
  if ((status = set_samu_gated_locked(true)) != KvStatus::Ok) [[unlikely]] return status;
  if ((status = set_vce_gated_locked(true)) != KvStatus::Ok) [[unlikely]] return status;
  return set_uvd_gated_locked(true);
}

KvStatus AmdFwKvDpm::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  // Every step is tried even when one fails (the device is going down); the first failure is returned.
  KvStatus first = KvStatus::Ok;
  auto keep = [&first](KvStatus s) {
    if (s != KvStatus::Ok && first == KvStatus::Ok) [[unlikely]] first = s;
  };
  keep(send(kv::kMsgDisableBAPM));
  if (chip_ == Chip::Mullins && caps_.nb_dpm_allowed && nb_dpm_on_) {
    keep(send(kv::kMsgNBDPMDisable));
    nb_dpm_on_ = false;
  }
  keep(set_acp_gated_locked(false));
  keep(set_samu_gated_locked(false));
  keep(set_vce_gated_locked(false));
  keep(set_uvd_gated_locked(false));
  if (caps_.cac) keep(send(kv::kMsgDisableCac));
  keep(set_didt(false));
  smc_.write(kvsmc::kCgFreqTranVoting0, 0);
  keep(send(kv::kMsgDPMDisable));
  keep(send(kv::kMsgDisableULV));
  smc_.update(kvsmc::kSclkPwrmgtCntl, kvsmc::kResetSclkCnt | kvsmc::kResetBusyCnt, kvsmc::kResetSclkCnt | kvsmc::kResetBusyCnt);
  set_thermal_interrupt_locked(false);
  enabled_ = false;
  return first;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ state change

uint32_t AmdFwKvDpm::snap_down(uint32_t sclk) const {
  // The highest dependency entry (or mapping entry without the table) at or below `sclk`; entry 0 when none is.
  const uint32_t count = has_sclk_table_ ? sclk_table_.count : platform_.sclk_map_count;
  auto clock_of = [this](uint32_t i) { return has_sclk_table_ ? sclk_table_.entries[i].clock : platform_.sclk_map[i].sclk; };
  if (count == 0) [[unlikely]] return sclk;
  uint32_t result = clock_of(0);
  for (uint32_t i = 0; i < count; ++i) {
    if (clock_of(i) <= sclk) result = clock_of(i);
  }
  return result;
}

void AmdFwKvDpm::adjust_state(const KvPowerState& in, const KvContext& context, uint32_t* low, uint32_t* high) const {
  uint32_t floor = kKvMinSclk;
  if (caps_.stable_pstate) {
    // 75 % of the AC maximum (the last mapping entry), rounded down to a table entry.
    const uint32_t ac_max = platform_.sclk_map_count != 0 ? platform_.sclk_map[platform_.sclk_map_count - 1].sclk
                                                          : (has_sclk_table_ ? sclk_table_.entries[sclk_table_.count - 1].clock : 0);
    floor = snap_down(static_cast<uint32_t>(uint64_t{ac_max} * 75 / 100));
  }
  if (context.vce_active && context.vce_sclk > floor) floor = context.vce_sclk;
  // The clock cap of the high-voltage limit: the highest level within it.
  uint32_t cap = 0xFFFFFFFFu;
  if (caps_.high_voltage_limit_mv != 0 && level_count_ != 0) cap = levels_[level_count_ - 1].sclk;
  uint32_t lo = 0, hi = 0;
  for (uint32_t i = 0; i < in.level_count; ++i) {
    uint32_t clock = in.sclk[i] < floor ? floor : in.sclk[i];
    clock = clock > cap ? cap : clock;
    if (i == 0) lo = clock;
    hi = clock;
  }
  *low = lo;
  *high = hi;
}

void AmdFwKvDpm::valid_range(uint32_t low, uint32_t high) {
  const uint32_t n = level_count_;
  uint32_t lowest = n - 1;
  for (uint32_t i = 0; i < n; ++i) {
    if (levels_[i].sclk >= low) {
      lowest = i;
      break;
    }
  }
  uint32_t highest = 0;
  for (uint32_t i = n; i-- > 0;) {
    if (levels_[i].sclk <= high) {
      highest = i;
      break;
    }
  }
  if (lowest > highest) {
    const int64_t below = int64_t{low} - int64_t{levels_[highest].sclk};
    const int64_t above = int64_t{levels_[lowest].sclk} - int64_t{high};
    if (below > above) {
      highest = lowest;
    } else {
      lowest = highest;
    }
  }
  lowest_valid_ = lowest;
  highest_valid_ = highest;
}

void AmdFwKvDpm::nb_settings(const KvPowerState& state, const KvContext& context) {
  for (uint32_t i = lowest_valid_; i <= highest_valid_; ++i) {
    levels_[i].gnb_slow = 1;
    levels_[i].force_nb_ps1 = 0;
    levels_[i].up_h = 0;
  }
  const uint32_t mclk = platform_.nb_pstate_memory_clock[0];   // the AC maximum memory clock
  const bool video = state.vclk != 0 || state.dclk != 0 || (context.vce_active && (context.evclk != 0 || context.ecclk != 0));
  const bool high = mclk >= platform_.nb_pstate_memory_clock[3] || context.active_displays >= 3 || video;
  if (kabini_class()) {
    nb_config_ = 1u | (0u << 8) | (1u << 16) | (0u << 24);   // computed, never written
    if (!platform_.nb_dpm_present) return;
    force_high_ = high;
    if (high) {
      for (uint32_t i = lowest_valid_; i <= highest_valid_; ++i) levels_[i].gnb_slow = 0;
    } else {
      if (state.battery) levels_[0].force_nb_ps1 = 1;
      for (uint32_t i = 1; i <= 4 && i < kKvMaxLevels; ++i) levels_[i].gnb_slow = 0;
    }
    return;
  }
  // Kaveri.
  if (platform_.nb_dpm_present && state.battery) {
    levels_[lowest_valid_].up_h = 0x28;
    levels_[lowest_valid_].gnb_slow = 0;
    if (lowest_valid_ != highest_valid_) levels_[lowest_valid_].force_nb_ps1 = 1;
  }
  uint32_t lo = 3, hi = 0;
  force_high_ = high || caps_.disable_nb_ps3_on_battery;
  if (platform_.nb_dpm_present) {
    lo = force_high_ ? 2 : 3;
    hi = 2;
  }
  nb_config_ = lo | (hi << 8) | (lo << 16) | (hi << 24);
}

KvStatus AmdFwKvDpm::update_dfs_bypass() {
  if (!platform_.dfs_bypass_allowed) return KvStatus::Ok;
  // The state always needs the bypass: the boot level's code goes into that level in SMC RAM.
  return write_u8(kvdpm::kGraphicsLevel + boot_level_ * kKvGraphicsLevelBytes + kvdpm::kLevelClkBypassCntl, levels_[boot_level_].clk_bypass_cntl);
}

KvStatus AmdFwKvDpm::force_lowest_or_highest(bool highest) {
  uint32_t mask = 0;
  KvStatus status = query(kv::kMsgSCLKDPMGetEnabledMask, &mask);
  if (status != KvStatus::Ok) [[unlikely]] return status;
  mask &= (1u << kKvMaxLevels) - 1;
  // An empty mask forces level 0 (the old driver would force the out-of-range level 8).
  uint32_t level = 0;
  if (mask != 0) level = highest ? 31u - static_cast<uint32_t>(__builtin_clz(mask)) : static_cast<uint32_t>(__builtin_ctz(mask));
  if (kabini_class()) return send(kv::kMsgDPMForceState, level);
  return send(kv::kMsgSCLKDPMSetEnabledMask, 1u << level);
}

KvStatus AmdFwKvDpm::update_vce(const KvContext& context) {
  const uint32_t evclk = context.vce_active ? context.evclk : 0;
  if (evclk == current_evclk_) return KvStatus::Ok;
  KvStatus status = KvStatus::Ok;
  if (evclk != 0 && current_evclk_ == 0) {
    if ((status = set_vce_gated_locked(false)) != KvStatus::Ok) [[unlikely]] return status;
    hooks_.vce_clock_gating(false);
    const MediaTable& vce = media_[kVce];
    uint8_t boot = 0;
    if (vce.count != 0) {
      boot = static_cast<uint8_t>(vce.count - 1);
      if (!caps_.stable_pstate) {
        for (uint32_t i = 0; i < vce.count; ++i) {
          if (vce.levels[i].clock >= evclk) {
            boot = static_cast<uint8_t>(i);
            break;
          }
        }
      }
    }
    media_[kVce].boot = boot;
    if ((status = write_u8(kvdpm::kVceBootLevel, boot)) != KvStatus::Ok) [[unlikely]] return status;
    if (caps_.stable_pstate && (status = send(kv::kMsgVCEDPMSetEnabledMask, 1u << boot)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = send(kv::kMsgVCEDPMEnable)) != KvStatus::Ok) [[unlikely]] return status;
    vce_dpm_on_ = true;
  } else if (evclk == 0) {
    if ((status = send(kv::kMsgVCEDPMDisable)) != KvStatus::Ok) [[unlikely]] return status;
    vce_dpm_on_ = false;
    hooks_.vce_clock_gating(true);
    if ((status = set_vce_gated_locked(true)) != KvStatus::Ok) [[unlikely]] return status;
  }
  current_evclk_ = evclk;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::update_acp_boot_level() {
  if (caps_.stable_pstate) return KvStatus::Ok;
  constexpr uint8_t kLevel = 0;   // the first entry with a clock >= 0
  if (kLevel == acp_boot_level_) return KvStatus::Ok;
  acp_boot_level_ = kLevel;
  return send(kv::kMsgACPDPMSetEnabledMask, 1u << kLevel);
}

KvStatus AmdFwKvDpm::enable_nb_dpm() {
  if (!caps_.nb_dpm_allowed || nb_dpm_on_) return KvStatus::Ok;
  const KvStatus status = send(kv::kMsgNBDPMEnable);
  if (status == KvStatus::Ok) nb_dpm_on_ = true;
  return status;
}

KvStatus AmdFwKvDpm::set_power_state(const KvPowerState& state, const KvContext& context) {
  if (state.level_count == 0 || state.level_count > kKvMaxStateLevels) [[unlikely]] return KvStatus::BadState;
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  KvStatus status;
  // 1. BAPM by power source.
  if (caps_.bapm && (status = send(context.ac_power ? kv::kMsgEnableBAPM : kv::kMsgDisableBAPM)) != KvStatus::Ok) [[unlikely]] return status;
  // 2, 3. Adjusted range, valid levels, DFS bypass.
  uint32_t low = 0, high = 0;
  adjust_state(state, context, &low, &high);
  valid_range(low, high);
  if ((status = update_dfs_bypass()) != KvStatus::Ok) [[unlikely]] return status;
  // 4. Deep-sleep dividers. 5, 6. NB p-state settings. Watermark on the highest valid level.
  for (uint32_t i = lowest_valid_; i <= highest_valid_; ++i) {
    levels_[i].deep_sleep_div_id = kv_deep_sleep_divider_id(levels_[i].sclk, caps_.sclk_deep_sleep);
  }
  nb_settings(state, context);
  for (uint32_t i = lowest_valid_; i <= highest_valid_; ++i) levels_[i].display_watermark = i == highest_valid_ ? 1 : 0;

  if (kabini_class()) {
    // 7.
    if ((status = force_lowest_or_highest(false)) != KvStatus::Ok) [[unlikely]] return status;
    for (uint32_t i = 0; i < kKvMaxLevels; ++i) levels_[i].enabled_for_activity = (i >= lowest_valid_ && i <= highest_valid_) ? 1 : 0;
    if ((status = upload_graphics_levels()) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = send(kv::kMsgNoForcedLevel)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = send(kv::kMsgSCLKDPMSetEnabledMask, valid_mask())) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = force_lowest_or_highest(false)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = send(kv::kMsgNoForcedLevel)) != KvStatus::Ok) [[unlikely]] return status;
  } else {
    // 8.
    if ((status = send(kv::kMsgSCLKDPMFreezeLevel)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = upload_graphics_levels()) != KvStatus::Ok) [[unlikely]] return status;
    if (platform_.nb_dpm_present) smc_.write(kvsmc::kNbDpmConfig1, nb_config_);
    if ((status = send(kv::kMsgSCLKDPMUnfreezeLevel)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = send(kv::kMsgSCLKDPMSetEnabledMask, valid_mask())) != KvStatus::Ok) [[unlikely]] return status;
  }
  // 9. VCE. 10. Kaveri ACP boot level. 11. LowSclkInterruptT. 12. NB DPM on (Kaveri, Mullins).
  if ((status = update_vce(context)) != KvStatus::Ok) [[unlikely]] return status;
  if (chip_ == Chip::Kaveri && (status = update_acp_boot_level()) != KvStatus::Ok) [[unlikely]] return status;
  if (caps_.low_sclk_interrupt && (status = write_be32(kvdpm::kLowSclkInterruptT, context.low_sclk_interrupt_t)) != KvStatus::Ok) [[unlikely]] {
    return status;
  }
  if (chip_ != Chip::Kabini && (status = enable_nb_dpm()) != KvStatus::Ok) [[unlikely]] return status;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::force_level(KvForcedLevel level) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  switch (level) {
    case KvForcedLevel::High: return force_lowest_or_highest(true);
    case KvForcedLevel::Low: return force_lowest_or_highest(false);
    case KvForcedLevel::Auto: break;
  }
  if (kabini_class()) return send(kv::kMsgNoForcedLevel);
  return send(kv::kMsgSCLKDPMSetEnabledMask, valid_mask());
}

// ------------------------------------------------------------------------------------------------------------------------------------------ gating

KvStatus AmdFwKvDpm::uvd_dpm(bool gate) {
  if (gate) return send(kv::kMsgUVDDPMDisable);
  MediaTable& uvd = media_[kUvd];
  uvd.boot = uvd.count != 0 ? static_cast<uint8_t>(uvd.count - 1) : 0;
  KvStatus status = write_u8(kvdpm::kUvdBootLevel, uvd.boot);
  if (status != KvStatus::Ok) [[unlikely]] return status;
  const uint32_t mask = (!caps_.uvd_dpm || caps_.stable_pstate) ? 1u << uvd.boot : 0x1Fu;
  if ((status = send(kv::kMsgUVDDPMSetEnabledMask, mask)) != KvStatus::Ok) [[unlikely]] return status;
  return send(kv::kMsgUVDDPMEnable);
}

KvStatus AmdFwKvDpm::ext_dpm(uint32_t which, bool gate) {
  const bool samu = which == kSamu;
  if (gate) return send(samu ? kv::kMsgSAMUDPMDisable : kv::kMsgACPDPMDisable);
  MediaTable& table = media_[which];
  table.boot = (caps_.stable_pstate && table.count != 0) ? static_cast<uint8_t>(table.count - 1) : 0;
  KvStatus status = write_u8(samu ? kvdpm::kSamuBootLevel : kvdpm::kAcpBootLevel, table.boot);
  if (status != KvStatus::Ok) [[unlikely]] return status;
  if (caps_.stable_pstate &&
      (status = send(samu ? kv::kMsgSAMUDPMSetEnabledMask : kv::kMsgACPDPMSetEnabledMask, 1u << table.boot)) != KvStatus::Ok) [[unlikely]] {
    return status;
  }
  return send(samu ? kv::kMsgSAMUDPMEnable : kv::kMsgACPDPMEnable);
}

KvStatus AmdFwKvDpm::set_uvd_gated_locked(bool gate) {
  if (gated_[kUvd] == gate) return KvStatus::Ok;
  KvStatus status;
  if (gate) {
    if ((status = uvd_dpm(true)) != KvStatus::Ok) [[unlikely]] return status;
    if (caps_.uvd_power_gating && (status = send(kv::kMsgUVDPowerOFF)) != KvStatus::Ok) [[unlikely]] return status;
  } else {
    if (caps_.uvd_power_gating && (status = send(kv::kMsgUVDPowerON)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = uvd_dpm(false)) != KvStatus::Ok) [[unlikely]] return status;
  }
  gated_[kUvd] = gate;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::set_vce_gated_locked(bool gate) {
  if (gated_[kVce] == gate) return KvStatus::Ok;
  if (caps_.vce_power_gating) {
    const KvStatus status = send(gate ? kv::kMsgVCEPowerOFF : kv::kMsgVCEPowerON);
    if (status != KvStatus::Ok) [[unlikely]] return status;
  }
  gated_[kVce] = gate;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::set_samu_gated_locked(bool gate) {
  if (gated_[kSamu] == gate) return KvStatus::Ok;
  KvStatus status;
  if (gate) {
    if ((status = ext_dpm(kSamu, true)) != KvStatus::Ok) [[unlikely]] return status;
    if (caps_.samu_power_gating && (status = send(kv::kMsgSAMPowerOFF)) != KvStatus::Ok) [[unlikely]] return status;
  } else {
    if (caps_.samu_power_gating && (status = send(kv::kMsgSAMPowerON)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = ext_dpm(kSamu, false)) != KvStatus::Ok) [[unlikely]] return status;
  }
  gated_[kSamu] = gate;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::set_acp_gated_locked(bool gate) {
  if (kabini_class()) return KvStatus::Ok;   // no ACP gating on Kabini and Mullins
  if (gated_[kAcp] == gate) return KvStatus::Ok;
  KvStatus status;
  if (gate) {
    if ((status = ext_dpm(kAcp, true)) != KvStatus::Ok) [[unlikely]] return status;
    if (caps_.acp_power_gating && (status = send(kv::kMsgACPPowerOFF)) != KvStatus::Ok) [[unlikely]] return status;
  } else {
    if (caps_.acp_power_gating && (status = send(kv::kMsgACPPowerON)) != KvStatus::Ok) [[unlikely]] return status;
    if ((status = ext_dpm(kAcp, false)) != KvStatus::Ok) [[unlikely]] return status;
  }
  gated_[kAcp] = gate;
  return KvStatus::Ok;
}

KvStatus AmdFwKvDpm::set_uvd_gated(bool gate) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  return set_uvd_gated_locked(gate);
}

KvStatus AmdFwKvDpm::set_vce_gated(bool gate) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  return set_vce_gated_locked(gate);
}

KvStatus AmdFwKvDpm::set_samu_gated(bool gate) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  return set_samu_gated_locked(gate);
}

KvStatus AmdFwKvDpm::set_acp_gated(bool gate) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return KvStatus::NotEnabled;
  return set_acp_gated_locked(gate);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ thermal and read-backs

void AmdFwKvDpm::set_thermal_range_locked(int32_t low, int32_t high) {
  // 49 + degrees, each clamped to 0..255 degrees and the 8-bit field saturated.
  auto field = [](int32_t t) {
    const int32_t v = 49 + clamp_temperature(t);
    return static_cast<uint32_t>(v > 255 ? 255 : v);
  };
  smc_.update(kvsmc::kCgThermalIntCtrl, kvsmc::kDigThermIntHMask | kvsmc::kDigThermIntLMask,
              field(high) | (field(low) << kvsmc::kDigThermIntLShift));
}

void AmdFwKvDpm::set_thermal_interrupt_locked(bool enable) {
  const uint32_t bits = kvsmc::kThermIntHMask | kvsmc::kThermIntLMask;
  smc_.update(kvsmc::kCgThermalIntCtrl, bits, enable ? bits : 0);
}

void AmdFwKvDpm::set_thermal_range(int32_t low, int32_t high) {
  kernel::ScopedMutex guard(mutex_);
  set_thermal_range_locked(low, high);
}

void AmdFwKvDpm::set_thermal_interrupt(bool enable) {
  kernel::ScopedMutex guard(mutex_);
  set_thermal_interrupt_locked(enable);
}

int32_t AmdFwKvDpm::temperature() {
  kernel::ScopedMutex guard(mutex_);
  return kv_temperature(smc_);
}

bool AmdFwKvDpm::current_sclk(uint32_t* level, uint32_t* sclk) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return false;
  const uint32_t index = (smc_.read(kvsmc::kTargetAndCurrentProfileIndex) & kvsmc::kCurrSclkIndexMask) >> kvsmc::kCurrSclkIndexShift;
  if (index >= kKvMaxLevels) [[unlikely]] return false;
  uint32_t value = 0;
  // SclkFrequency is the second dword of the level, read back from SMC RAM.
  if (smc_.read_dword(dpm_table_ + kvdpm::kGraphicsLevel + index * kKvGraphicsLevelBytes + 4, &value, smc_.layout().ram_limit) != SmcStatus::Ok)
      [[unlikely]] {
    return false;
  }
  *level = index;
  *sclk = value;
  return true;
}

uint32_t AmdFwKvDpm::current_voltage_mv() {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t vid = (smc_.read(kvsmc::kSmuVoltageStatus) & kvsmc::kCurrVoltageMask) >> kvsmc::kCurrVoltageShift;
  return kv_vid_to_mv(vid);
}

}  // namespace hardware::amd_fw
